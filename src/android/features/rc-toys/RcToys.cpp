#include "features/rc-toys/RcToys.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <strings.h>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::rctoys {

bool (*missionSending)() = nullptr;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

enum : uint8_t { OP_PHASE = 1, OP_TOY = 2 };
constexpr uint32_t kSystem = 0xFFC8C8C8;
constexpr int kBaron = 464, kGoblin = 501;
constexpr int kMinigun = 362, kGun = 38;  // a phase of the minigun's model: a turret (WEAPONTYPE_MINIGUN)
constexpr int kTurretBase = 1485;         // what CJ is fixed to, out of sight
const CVector kRoof{-2205.44f, 128.99f, 57.33f};  // Zero's roof, where "Supply Lines..." gives its player the RC Baron
constexpr float kRoofHeading = 40.09f;
const CVector kTable{-973.759f, 1077.152f, 1350.399f};  // "New Model Army": the host's RC Goblin on the war table
const CVector kParked{-1006.5f, 1000.8f, 1349.7f};      // where our CJ waits in area 10 meanwhile
const CVector kTableView{-982.635f, 1055.88f, 1348.926f};  // a camera of zero4's own over the table
const CVector kDoor{-2244.55f, 134.5f, 34.32f};             // the street at the shop's door
constexpr float kNearShop = 300.0f;
constexpr uint64_t kAgainMs = 8000;  // a new toy after ours was blown up
// CPed: m_pAttachedTo 0x150, m_fHealth 0x6AC, bInVehicle (0x585 bit 0), the active weapon slot 0x8DC, weapons 0x730 by
// 0x20 (the type, its ammo at 0xC); CEntity's area 0x4B, model 0x32
constexpr int kAttachedTo = 0x150, kHealth = 0x6AC, kPedFlags = 0x585, kSlot = 0x8DC, kWeapons = 0x730, kWeaponSize = 0x20;
constexpr int kWeaponAmmo = 0x0C, kArea = 0x4B, kModel = 0x32;

uint8_t* g_players = nullptr;      // CWorld::Players: CPlayerInfo 0x1D8 each, m_pRemoteVehicle at +0xE0
uint8_t* g_camera = nullptr;       // TheCamera: its target at +0x938 (CCamera::TakeControl)
const uint8_t* g_cutscene = nullptr;  // CCutsceneMgr::ms_running
const uint8_t* g_minigame = nullptr;  // CTheScripts::bMiniGameInProgress
void* const* g_active = nullptr;
void* (*FindPlayerPed)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
void* (*GetObject)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
int (*GetVehicleRef)(void*) = nullptr;
float (*FindGroundZ)(float, float, float, bool*, void**) = nullptr;
void* (*TestSphere)(CVector, float, void*, bool, bool, bool, bool, bool, bool) = nullptr;
void (*TakeControl)(void*, void*, int16_t, int16_t, int) = nullptr;

void* Toy() { return Field<void*>(g_players, 0xE0); }
CVector Pos(void* e) {
    uint8_t* m = Field<uint8_t*>(e, 0x18);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}
float Dist2D(const CVector& a, const CVector& b) { return std::hypot(a.x - b.x, a.y - b.y); }
bool Named(void* s, const char* name) { return s && !strncasecmp((const char*)s + 0x10, name, 8); }
void* OwnMission() {
    for (void* s = g_active ? *g_active : nullptr; s; s = Field<void*>(s, 0x00))
        if (Field<uint8_t>(s, 0x12C)) return s;  // m_bIsMission
    return nullptr;
}
int Rank() {  // the PC's PartnerRank: the partners before us by number
    auto& s = net::Net();
    int rank = 0;
    for (auto& [id, peer] : s.Peers()) rank += id != s.HostId() && id != s.MyId() && id < s.MyId();
    return rank;
}

// the toy given up: REMOVE_RC_BUGGY only takes it from the player, and a plane left in the air fell and blew up
void DropToy() {
    void* t = Toy();
    int h = t ? GetVehicleRef(t) : -1;
    Cmd(0x04DB).Run();  // REMOVE_RC_BUGGY
    if (h >= 0 && GetVehicle(h)) Cmd(0x00A6).I(h).Run();  // DELETE_CAR
}

struct Phase {
    bool on = false;
    uint16_t model = 0;
    CVector at{};
    float heading = 0;
    int8_t area = 0;
    bool operator==(const Phase& o) const { return on == o.on && model == o.model && area == o.area; }
};
Phase g_sent;   // host: what the partners were told
Phase g_phase;  // partner: the host's

struct Own {
    bool out = false, turret = false, table = false, camera = false, declined = false, cameOver = false;
    int base = -1;
    int heavy = 0, heavyAmmo = 0;  // what the minigun's slot held before
    uint64_t waitUntil = 0, cameraMs = 0, goneMs = 0, floorUntil = 0;
    int weapon = 0;
    CVector stood{};
} g_own;
uint16_t g_toyTold = 0;

void SendPhase(const Phase& p) {
    Writer w(proto::G_RC);
    w.U8(OP_PHASE), w.U8(p.on ? 1 : 0), w.U16(p.model), w.Vec({p.at.x, p.at.y, p.at.z}), w.F32(p.heading), w.I8(p.area);
    net::Net().Send(proto::CH_RELIABLE, w);
}

// host: our Zero mission's part with the turret or a toy
Phase HostPhase() {
    void* s = OwnMission();
    void* me = FindPlayerPed(-1);
    if (!s || !me || !missionSending || !missionSending()) return {};
    void* on = Field<void*>(me, kAttachedTo);
    void* toy = Toy();
    if (Named(s, "zero1") && on && (Field<uint8_t>(on, 0x5A) & 7) == 4) {  // its turret: the object CJ is fixed to
        uint8_t* m = Field<uint8_t*>(on, 0x18);
        float heading = m ? std::atan2(-*(float*)(m + 0x10), *(float*)(m + 0x14)) * 57.29578f : 90.0f;
        return {true, kMinigun, Pos(on), heading, 0};
    }
    if (Named(s, "zero2") && toy) return {true, kBaron, kRoof, kRoofHeading, 0};
    if (Named(s, "zero4") && toy && Field<int16_t>(toy, kModel) == kGoblin) return {true, kGoblin, kTable, 0.0f, 10};
    return {};
}

void Back(void* me) {
    int h = GetPedRef(me);
    if (g_own.turret) {
        Cmd(0x0465).I(h).Run();  // DETACH_CHAR_FROM_CAR, from an object too
        if (g_own.base >= 0 && GetObject(g_own.base)) Cmd(0x0108).I(g_own.base).Run();  // DELETE_OBJECT
        Cmd(0x0555).I(h).I(kGun).Run();                                                   // REMOVE_WEAPON_FROM_CHAR
        if (g_own.heavy > 0 && g_own.heavyAmmo > 0) Cmd(0x01B2).I(h).I(g_own.heavy).I(g_own.heavyAmmo).Run();  // his own back
        Cmd(0x02AB).I(h).I(0).I(0).I(0).I(0).I(0).Run();  // SET_CHAR_PROOFS off
        Cmd(0x00A1).I(h).F(g_own.stood.x).F(g_own.stood.y).F(g_own.stood.z - 1.0f).Run();  // SET_CHAR_COORDINATES (feet)
        g_own.base = -1;
        g_own.turret = false;
    } else if (g_own.table) {
        g_own.stood = kDoor;  // to Zero's door, by the host's war room
        Cmd(0x0860).I(h).I(0).Run();  // SET_CHAR_AREA_VISIBLE
        Cmd(0x04BB).I(0).Run();       // SET_AREA_VISIBLE
        Cmd(0x03CB).F(kDoor.x).F(kDoor.y).F(kDoor.z).Run();  // LOAD_SCENE
        Cmd(0x00A1).I(h).F(kDoor.x).F(kDoor.y).F(kDoor.z - 1.0f).Run();  // SET_CHAR_COORDINATES (feet)
        g_own.floorUntil = NowMs() + 5000;
    } else {
        Cmd(0x04D7).I(h).I(0).Run();  // FREEZE_CHAR_POSITION off
    }
    if (g_own.camera) Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
    if (g_own.weapon) Cmd(0x01B9).I(h).I(g_own.weapon).Run();  // SET_CURRENT_CHAR_WEAPON
    g_own.out = g_own.table = g_own.camera = false;
    g_own.waitUntil = 0;
    g_own.weapon = 0;
    g_own.goneMs = NowMs();
}

void TakeAway(void* me) {
    g_own.declined = g_own.cameOver = false;  // the host's next part gives one again
    if (!g_own.out && !g_own.waitUntil) return;
    if (Toy()) DropToy();
    Back(me);
    LOGI("Zero's mission: our toy or turret taken away (the host's part is over)");
}

bool Clear(const CVector& body, float r) {
    return !TestSphere || !TestSphere(body, r, nullptr, true, true, false, true, false, false);
}

// beside the host's turret: the roof's floor as high as the turret's, room for CJ
bool TurretSpot(CVector& out) {
    int first = Rank() * 4;
    for (float r : {2.5f, 3.5f, 1.8f})
        for (int k = 0; k < 12; ++k) {
            float a = (float)(k + first) * 0.5235988f;
            CVector p{g_phase.at.x + std::cos(a) * r, g_phase.at.y + std::sin(a) * r, g_phase.at.z};
            bool found = false;
            float z = FindGroundZ(p.x, p.y, g_phase.at.z + 1.5f, &found, nullptr);
            if (!found || std::fabs(z - g_phase.at.z) > 0.6f || !Clear({p.x, p.y, z + 1.0f}, 0.4f)) continue;
            out = {p.x, p.y, z};
            return true;
        }
    return false;
}

// "Air Raid": a minigun as the mission makes the host's, an object out of sight with no collision and CJ fixed to it
void GiveTurret(void* me) {
    CVector at;
    if (!TurretSpot(at)) {
        g_own.goneMs = NowMs();  // again in a while
        LOGW("Zero's mission: no room for our turret by the host's");
        return;
    }
    int h = GetPedRef(me);
    Cmd(0x0107).I(kTurretBase).F(at.x).F(at.y).F(at.z).Out(&g_own.base).Run();  // CREATE_OBJECT
    if (g_own.base < 0) return;
    g_own.stood = Pos(me);
    int8_t active = Field<int8_t>(me, kSlot);
    g_own.weapon = active >= 0 && active < 13 ? Field<int32_t>(me, kWeapons + active * kWeaponSize) : 0;
    int slot = -1;
    Cmd(0x0782).I(kGun).Out(&slot).Run();  // GET_WEAPONTYPE_SLOT
    if (slot >= 0 && slot < 13)
        g_own.heavy = Field<int32_t>(me, kWeapons + slot * kWeaponSize), g_own.heavyAmmo = Field<int32_t>(me, kWeapons + slot * kWeaponSize + kWeaponAmmo);
    Cmd(0x0382).I(g_own.base).I(0).Run();                // SET_OBJECT_COLLISION
    Cmd(0x0750).I(g_own.base).I(0).Run();                // SET_OBJECT_VISIBLE
    Cmd(0x0177).I(g_own.base).F(g_phase.heading).Run();  // SET_OBJECT_HEADING
    Cmd(0x04F4).I(h).I(g_own.base).F(-0.25f).F(-0.5f).F(1.25f).I(2).F(360.0f).I(kGun).Run();  // ATTACH_CHAR_TO_OBJECT, as zero1
    Cmd(0x01B9).I(h).I(kGun).Run();                   // SET_CURRENT_CHAR_WEAPON
    Cmd(0x0858).I(0).F(270.0f).F(300.0f).Run();       // SET_HEADING_FOR_ATTACHED_PLAYER, as zero1
    Cmd(0x02AB).I(h).I(1).I(1).I(1).I(1).I(1).Run();  // SET_CHAR_PROOFS: Berkley's planes bomb the roof
    g_own.out = g_own.turret = true;
    chat::Add(TR("У вас свой пулемёт рядом с хостом. Сбивайте самолёты вместе. Нажмите кнопку с человечком, чтобы вернуться.",
                 "You have your own minigun next to the host. Shoot down the planes together. Press the button with the little man to go "
                 "back."),
              kSystem);
    LOGI("Zero's mission: our turret at %.1f,%.1f,%.1f", at.x, at.y, at.z);
}

// beside the host's toy, on the floor it starts from, with room around: CRemote puts the toy on the ground under the point
bool ToyPlace(CVector& out) {
    float below = g_phase.area ? 7.0f : 1.5f;
    int first = Rank() * 4;
    for (float r : {6.0f, 4.0f, 8.0f})
        for (int k = 0; k < 12; ++k) {
            float a = g_phase.heading * 0.0174533f + (float)(k + first) * 0.5235988f;
            CVector p{g_phase.at.x + std::cos(a) * r, g_phase.at.y + std::sin(a) * r, g_phase.at.z};
            bool found = false;
            float z = FindGroundZ(p.x, p.y, g_phase.at.z + 1.0f, &found, nullptr);
            if (!found || z < g_phase.at.z - below || z > g_phase.at.z + 1.0f || !Clear({p.x, p.y, z + 1.2f}, 1.0f)) continue;
            out = {p.x, p.y, z + 0.5f};
            return true;
        }
    return false;
}

void Launch(const CVector& at) {
    Cmd(0x046E).I(0).F(at.x).F(at.y).F(at.z).F(g_phase.heading).I(g_phase.model).Run();  // GIVE_REMOTE_CONTROLLED_MODEL_TO_PLAYER
    if (void* t = g_phase.area ? Toy() : nullptr) Cmd(0x0840).I(GetVehicleRef(t)).I(g_phase.area).Run();  // SET_VEHICLE_AREA_VISIBLE
    Cmd(0x048A).I(0).Run();  // SET_ENABLE_RC_DETONATE: the fire button shoots rather than blows the toy up
    Cmd(0x04D6).I(0).Run();  // SET_ENABLE_RC_DETONATE_ON_CONTACT
    g_own.out = true;
    chat::Add(g_phase.model == kGoblin
                  ? TR("У вас свой вертолёт на радиоуправлении с магнитом. Кнопка с магнитом поднимает и сбрасывает бочки и доски. Нажмите "
                       "кнопку с человечком, чтобы вернуться к CJ.",
                       "You have your own RC helicopter with a magnet. The magnet button picks up and drops barrels and planks. Press the "
                       "button with the little man to return to CJ.")
                  : TR("У вас свой самолёт на радиоуправлении. Помогайте хосту сбивать цели. Нажмите кнопку с человечком, чтобы вернуться "
                       "к CJ.",
                       "You have your own RC plane. Help the host shoot the targets. Press the button with the little man to return to CJ."),
              kSystem);
    LOGI("Zero's mission: our toy (model %d, area %d) at %.1f,%.1f,%.1f", g_phase.model, g_phase.area, at.x, at.y, at.z);
}

void ToyWait(void* me) {
    if (!g_phase.on) return Back(me);
    CVector at;
    if (ToyPlace(at)) {
        g_own.waitUntil = 0;
        g_own.camera = false;  // CRemote puts the camera on the toy
        return Launch(at);
    }
    if (NowMs() < g_own.waitUntil) return;
    LOGW("Zero's mission: no floor for our toy in 8 s, none in this part");
    Back(me);
    g_own.declined = true;
}

void GiveToy(void* me) {
    int h = GetPedRef(me);
    g_own.stood = Pos(me);
    int8_t active = Field<int8_t>(me, kSlot);
    g_own.weapon = active >= 0 && active < 13 ? Field<int32_t>(me, kWeapons + active * kWeaponSize) : 0;
    Cmd(0x01B9).I(h).I(0).Run();  // SET_CURRENT_CHAR_WEAPON: bare hands, the fire button fires the toy's gun
    Cmd(0x04D7).I(h).I(1).Run();  // FREEZE_CHAR_POSITION: the controls drive the toy, not CJ
    if (g_phase.area) {  // collision streams by where our CJ is: he waits in area 10 by the host's parked one
        CVector at = g_phase.at;
        Cmd(0x0860).I(h).I(g_phase.area).Run();                          // SET_CHAR_AREA_VISIBLE
        Cmd(0x04BB).I(g_phase.area).Run();                               // SET_AREA_VISIBLE
        Cmd(0x00A1).I(h).F(kParked.x).F(kParked.y).F(kParked.z).Run();  // SET_CHAR_COORDINATES
        Cmd(0x03CB).F(at.x).F(at.y).F(at.z).Run();                       // LOAD_SCENE
        Cmd(0x04E4).F(at.x).F(at.y).Run();                               // REQUEST_COLLISION
        Cmd(0x015F).F(kTableView.x).F(kTableView.y).F(kTableView.z).F(0.0f).F(0.0f).F(0.0f).Run();  // SET_FIXED_CAMERA_POSITION
        Cmd(0x0160).F(at.x).F(at.y).F(at.z).I(2).Run();                  // POINT_CAMERA_AT_POINT
        g_own.table = g_own.camera = true;
    }
    g_own.waitUntil = NowMs() + 8000;
    ToyWait(me);
}

// the host's mission moved the host to Zero's shop: a partner far from it is brought to its door once
void ComeOver(void* me) {
    g_own.cameOver = true;
    if (OwnMission() || (g_minigame && *g_minigame) || Field<float>(me, kHealth) <= 0.0f) return;
    int h = GetPedRef(me);
    void* v = (Field<uint8_t>(me, kPedFlags) & 1) ? Field<void*>(me, 0x708) : nullptr;
    if (v && (Field<int8_t>(me, kArea) != 0 || Field<void*>(v, 0x5A0) != me))
        Cmd(0x0362).I(h).F(kDoor.x).F(kDoor.y).F(kDoor.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    Cmd(0x04BB).I(0).Run();                                           // SET_AREA_VISIBLE
    Cmd(0x0860).I(h).I(0).Run();                                      // SET_CHAR_AREA_VISIBLE
    Cmd(0x03CB).F(kDoor.x).F(kDoor.y).F(kDoor.z).Run();               // LOAD_SCENE
    Cmd(0x00A1).I(h).F(kDoor.x).F(kDoor.y).F(kDoor.z - 1.0f).Run();  // SET_CHAR_COORDINATES (feet)
    LOGI("Zero's mission: brought to the shop's door");
}

// back in the street from the war table: frozen until its floor is under CJ
bool FloorWait(void* me) {
    if (!g_own.floorUntil) return false;
    bool found = false;
    float z = FindGroundZ(g_own.stood.x, g_own.stood.y, g_own.stood.z + 1.0f, &found, nullptr);
    if ((!found || z < g_own.stood.z - 2.5f) && NowMs() < g_own.floorUntil) return true;
    Cmd(0x04D7).I(GetPedRef(me)).I(0).Run();  // FREEZE_CHAR_POSITION off
    g_own.floorUntil = 0;
    return false;
}

void PartnerUpdate(void* me) {
    if (g_own.waitUntil) return ToyWait(me);
    if (g_own.out && (g_own.turret ? !Field<void*>(me, kAttachedTo) : !Toy())) {  // shot down, or taken off the turret
        LOGI("Zero's mission: our %s is gone", g_own.turret ? "turret" : "toy");
        Back(me);
        return;
    }
    if (!g_phase.on) return TakeAway(me);
    bool cutscene = g_cutscene && *g_cutscene;
    // the camera on our toy (CRemote gives it so): a scene took it to CJ
    if (g_own.out && !g_own.turret && Toy() && !cutscene && TakeControl && Field<void*>(g_camera, 0x938) != Toy() &&
        NowMs() - g_own.cameraMs > 1000) {
        g_own.cameraMs = NowMs();
        TakeControl(g_camera, Toy(), 0x12, 1, 1);  // MODE_BEHINDCAR, as CRemote
    }
    if (g_own.out || g_own.declined || Toy() || cutscene || NowMs() - g_own.goneMs < kAgainMs) return;
    bool turret = g_phase.model == kMinigun;
    if (Dist2D(Pos(me), kRoof) > kNearShop) {
        if (!turret && !g_own.cameOver) ComeOver(me);
        return;
    }
    if ((Field<uint8_t>(me, kPedFlags) & 1) || Field<int8_t>(me, kArea) != 0) return;
    bool ready = game::ModelReady(turret ? kTurretBase : g_phase.model);
    if (turret) ready = game::ModelReady(kMinigun) && ready;
    if (!ready) return;  // asked: a frame or two
    if (turret) GiveTurret(me);
    else GiveToy(me);
}

// each game: the toy its player drives, for the other one's guns to spare
std::map<uint8_t, uint16_t> g_toys;  // the others' toys (OP_TOY): their net ids
void TellToy() {
    void* toy = Toy();
    uint16_t id = toy ? vehicles::NetIdOf(toy) : 0;
    if (id == g_toyTold || (toy && !id)) return;
    g_toyTold = id;
    Writer w(proto::G_RC);
    w.U8(OP_TOY), w.U16(id);
    net::Net().Send(proto::CH_RELIABLE, w);
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    auto& s = net::Net();
    if (op == OP_TOY) {  // another's toy (the PC's RemotePlayer::toyNetId): a magnet under it in "New Model Army"
        uint16_t id = r.U16();
        if (r.Ok() && from != s.MyId()) g_toys[from] = id;
        return;
    }
    Phase p;
    p.on = r.U8() != 0;
    p.model = r.U16();
    Vec3 a = r.Vec();
    p.heading = r.F32();
    p.area = r.I8();
    if (!r.Ok() || op != OP_PHASE || from != s.HostId() || s.IsHost() || (p.on && p.model != kBaron && p.model != kGoblin && p.model != kMinigun) ||
        !std::isfinite(a.x + a.y + a.z + p.heading) || (p.area != 0 && p.area != 10))
        return;
    p.at = {a.x, a.y, a.z};
    if (p.on != g_phase.on) LOGI("The host's Zero mission: its turret or toy %s", p.on ? "on" : "off");
    g_phase = p;
}

}  // namespace

void Install() {
    using game::Fn;
    g_players = (uint8_t*)game::Addr("_ZN6CWorld7PlayersE");
    g_camera = (uint8_t*)game::Addr("TheCamera");
    g_cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    g_minigame = (const uint8_t*)game::Addr("_ZN11CTheScripts19bMiniGameInProgressE");
    g_active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetVehicle = Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetObject = Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetVehicleRef = Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    FindGroundZ = Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    TestSphere = Fn<decltype(TestSphere)>("_ZN6CWorld22TestSphereAgainstWorldE7CVectorfP7CEntitybbbbbb");
    TakeControl = Fn<decltype(TakeControl)>("_ZN7CCamera11TakeControlEP7CEntityssi");
    if (!g_players || !g_camera || !g_active || !FindPlayerPed || !GetVehicle || !GetObject || !GetPedRef || !GetVehicleRef || !FindGroundZ) {
        LOGE("Zero's missions: a part of the game is missing, they stay the host's");
        FindPlayerPed = nullptr;
        return;
    }
    net::Net().SetHandler(proto::G_RC, Handle);
}

void Update() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || FloorWait(me) || !net::Net().Online()) return;
    if (net::Net().IsHost()) {
        if (Phase p = HostPhase(); !(p == g_sent)) {
            g_sent = p;
            SendPhase(p);
            LOGI("Zero's mission: our turret or toy %s (the partners get model %d)", p.on ? "on" : "off", p.model);
        }
    } else {
        PartnerUpdate(me);
    }
    TellToy();
}

// The world goes: the toy with it (the PC's OnGameShutdown)
void OnWorldGone() {
    g_own = {};
    g_phase = g_sent = {};
    g_toyTold = 0;
}

void Clear() {
    if (void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr) TakeAway(me);
    g_phase = g_sent = {};
    g_toyTold = 0;
    g_toys.clear();
}

void OnPeerLeave(uint8_t id) { g_toys.erase(id); }

void* ToyOf(uint8_t player) {
    auto it = g_toys.find(player);
    return it != g_toys.end() && it->second ? vehicles::VehicleOf(it->second) : nullptr;
}

void OnPeerJoin() { g_sent = {}, g_toyTold = 0; }

bool OffShown() { return g_own.out; }

void Off() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || !g_own.out) return;
    LOGI("Zero's mission: we leave our %s for the rest of the host's part", g_own.turret ? "turret" : "toy");
    if (Toy()) DropToy();
    Back(me);
    g_own.declined = true;
}

}  // namespace coop::rctoys

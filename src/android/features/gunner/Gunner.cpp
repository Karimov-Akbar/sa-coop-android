#include "features/gunner/Gunner.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <strings.h>
#include <utility>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::gunner {

bool (*hostOnMission)() = nullptr;
const char* (*hostMission)() = nullptr;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

constexpr uint16_t kOnTrain = 0xFFFF;  // a train is no shared vehicle: each game has its own
constexpr int kGunCarModel = 492;      // Sweet's Greenwood: the partners' car of the PC's GunCar
constexpr uint32_t kSystem = 0xFFC8C8C8;
// the mobile CPed: m_pAttachedTo 0x150, m_ePedState 0x54C (54 dying, 55 dead), m_fHealth 0x6AC, bInVehicle bit 0 of
// 0x585 with m_pVehicle 0x708, weapons 0x730 by 0x20 (type, ammo 0xC), m_nActiveWeaponSlot 0x8DC; CVehicle's driver 0x5A0,
// its kind 0x738 (6 a train), model 0x32; CEntity's area 0x4B
constexpr int kAttachedTo = 0x150, kPedState = 0x54C, kHealth = 0x6AC, kFlags1 = 0x585, kPedVehicle = 0x708;
constexpr int kWeapons = 0x730, kWeaponSize = 0x20, kWeaponAmmo = 0x0C, kSlot = 0x8DC, kDriver = 0x5A0, kSubclass = 0x738;
constexpr int kArea = 0x4B, kModel = 0x32;

struct State {
    bool want = false;  // the host is a gunner on that vehicle
    uint16_t car = 0;
    CVector offset{};
    int side = 0, weapon = 0;
    float range = 0.0f;
    bool on = false;        // our CJ on it
    bool onGunCar = false;  // ... on the partners' car, not the host's vehicle
    bool declined = false;  // taken off by the button: not again in this part
    int slotType = 0, slotAmmo = 0, held = 0;
    CVector stood{};
    uint64_t triedMs = 0;
    float power = 0.0f;  // the throw held so far
    bool throwDown = false;
} g;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
int (*GetVehicleRef)(void*) = nullptr;
void (*Dettach)(void*) = nullptr;  // CPed::DettachPedFromEntity
const uint8_t* g_camera = nullptr;  // TheCamera: its matrix's forward 0x980, place 0x9A0 (CopyCameraMatrixToRWCam)
const uint8_t* g_cutscene = nullptr;  // CCutsceneMgr::ms_running
float (*FindGroundZ)(float, float, float, bool*, void**) = nullptr;  // CWorld::FindGroundZFor3DCoord
// CWorld::TestSphereAgainstWorld: the first thing in the sphere (buildings, vehicles, peds, objects, dummies, camera)
void* (*TestSphere)(CVector, float, void*, bool, bool, bool, bool, bool, bool) = nullptr;

// "Reuniting the Families" for three or four, as its first partner (the PC's GunCar): a car like Sweet's on Sweet's way
// behind it (where its copy drove lately), made as each part of the chase begins or when it falls behind, us at its
// wheel; the others' games put their CJs on its copy. Let go at the host's mission's end.
struct GunCar {
    int handle = -1;
    bool declined = false;  // its driver left its wheel: not put back in this part
    bool driving = false;   // at its wheel last frame
    bool told = false;
    uint64_t triedMs = 0;
    std::deque<std::pair<CVector, CVector>> trail;  // where Sweet's car was lately, and its forward
} gc;

CVector Pos(void* e) {
    uint8_t* m = Field<uint8_t*>(e, 0x18);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}
bool InCar(void* ped) { return (Field<uint8_t>(ped, kFlags1) & 1) && Field<void*>(ped, kPedVehicle); }
bool Named(const char* name) { return hostMission && !strcasecmp(hostMission(), name); }
bool HostMissionRuns() { return hostOnMission && hostOnMission(); }

// the PC's PartnerRank: the partners before us by number
int Rank() {
    auto& s = net::Net();
    int rank = 0;
    for (auto& [id, peer] : s.Peers()) rank += id != s.HostId() && id != s.MyId() && id < s.MyId();
    return rank;
}
int Partners() {  // in the game, ours counted
    auto& s = net::Net();
    int n = 0;
    for (auto& [id, peer] : s.Peers()) n += id != s.HostId();
    return n;
}
bool GunCarMission() { return g.want && Named("drugs4") && Partners() >= 2; }

void Send(bool on, void* car, const CVector& o, int side, float range, int weapon) {
    uint16_t id = 0;
    if (on && !(car && Field<int32_t>(car, kSubclass) == 6) && !(id = vehicles::NetIdOf(car))) return;
    Writer w(proto::G_PED_ATTACH);
    w.U8(on ? 1 : 0);
    w.U8(3);  // a player
    w.U16(net::Net().MyId());
    w.U16(on ? (id ? id : kOnTrain) : 0);
    w.Vec({o.x, o.y, o.z});
    w.I32(side);
    w.F32(range);
    w.I32(weapon);
    w.U8(0);
    net::Net().Send(proto::CH_RELIABLE, w);
}

// a vehicle's gun: the attachment gives it with its model in memory or not, and the model brings the gun's animations
// (the PC's 05.11: a crash 25 ms after going on the helicopter of "The Da Nang Thang")
bool GunModelReady(int weapon) {
    int model = -1;
    if (weapon > 0) Cmd(0x0781).I(weapon).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
    return model <= 0 || game::ModelReady(model);
}

void GunnerOff(void* me, bool back) {
    int h = GetPedRef(me);
    Cmd(0x02AB).I(h).I(0).I(0).I(0).I(0).I(0).Run();  // SET_CHAR_PROOFS
    if (!g.weapon) Cmd(0x09A3).I(0).Run();           // DRAW_CROSSHAIR
    if (Field<void*>(me, kAttachedTo)) {
        Cmd(0x0465).I(h).Run();  // DETACH_CHAR_FROM_CAR: the gun he held before back in hand
    } else if (int st = Field<int32_t>(me, kPedState); st != 54 && st != 55 && Dettach) {
        // the vehicle deleted under him clears the attachment alone: with no detach he stayed in the gunner's state with
        // his collision off, in the air (the PC's)
        Dettach(me);
    }
    if (g.weapon) Cmd(0x0555).I(h).I(g.weapon).Run();  // REMOVE_WEAPON_FROM_CHAR: the vehicle's
    if (g.slotType > 0 && g.slotAmmo > 0) Cmd(0x01B2).I(h).I(g.slotType).I(g.slotAmmo).Run();  // GIVE_WEAPON_TO_CHAR: ours back
    if (g.held) Cmd(0x01B9).I(h).I(g.held).Run();  // SET_CURRENT_CHAR_WEAPON
    if (back) Cmd(0x00A1).I(h).F(g.stood.x).F(g.stood.y).F(g.stood.z - 1.0f).Run();  // SET_CHAR_COORDINATES
    Send(false, nullptr, {}, 0, 0.0f, 0);
    LOGI("Second gunner: off the %s%s", g.onGunCar ? "partners' car" : "host's vehicle", back ? ", back where we stood" : "");
    g.on = g.onGunCar = false;
    g.power = 0.0f;
}

// off the partners' car while it drives on: into a seat of it, the second partner's first, rather than a fall
void SeatIn(void* me, void* car) {
    if (!car || (Field<uint8_t>(car, 0x5A) >> 3) == 5) return;  // STATUS_WRECKED
    for (int i = 0; i < 3; ++i) {  // the Greenwood's three
        int seat = (std::max(Rank() - 1, 0) + i) % 3;
        if (Field<void*>(car, 0x5A8 + seat * 8)) continue;  // CVehicle::m_apPassengers
        Cmd(0x0430).I(GetPedRef(me)).I(GetVehicleRef(car)).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
        LOGI("Partners' car: off its roof into its seat %d", seat);
        return;
    }
}

// off, and off the partners' car into a seat of it when the part ends or the button is tapped
void GunnerDown(void* me, bool leave) {
    bool own = g.onGunCar;
    void* car = Field<void*>(me, kAttachedTo);
    GunnerOff(me, leave && !own);
    if (own && Field<float>(me, kHealth) > 0.0f && (leave || !g.want || !HostMissionRuns())) SeatIn(me, car);
}

void GunnerOn(void* me, int car, bool ownCar) {
    int h = GetPedRef(me);
    if (InCar(me)) {  // out first, on it at the next try (a ped in a vehicle is not attached)
        CVector p = Pos(me);
        Cmd(0x0362).I(h).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        return;
    }
    if (!GunModelReady(g.weapon)) return;
    CVector o = g.offset;
    int side = g.side;
    if (ownCar) {
        if (Partners() >= 3) o.x += Rank() == 1 ? -0.35f : 0.35f;
    } else {
        if (std::fabs(o.x) > 0.3f) o.x = -o.x;
        else o.x += 0.7f;
        if (int rank = Rank(); rank > 0) o.y += rank == 1 ? -0.8f : 0.8f;  // beside the first partner
        side = side == 1 || side == 3 ? 4 - side : side;
    }
    if (!g.weapon) Cmd(0x09A3).I(1).Run();  // DRAW_CROSSHAIR: the box goes where the camera looks
    g.stood = Pos(me);
    int8_t active = Field<int8_t>(me, kSlot);
    g.held = active >= 0 && active < 13 ? Field<int32_t>(me, kWeapons + active * kWeaponSize) : 0;
    int slot = -1;
    if (g.weapon > 0) Cmd(0x0782).I(g.weapon).Out(&slot).Run();  // GET_WEAPONTYPE_SLOT
    g.slotType = g.slotAmmo = 0;
    if (slot >= 0 && slot < 13) {  // one like the vehicle's too: its count back after
        g.slotType = Field<int32_t>(me, kWeapons + slot * kWeaponSize);
        g.slotAmmo = Field<int32_t>(me, kWeapons + slot * kWeaponSize + kWeaponAmmo);
    }
    if (Field<int8_t>(me, kArea) != 0) Cmd(0x0860).I(h).I(0).Run(), Cmd(0x04BB).I(0).Run();  // SET_CHAR_AREA_VISIBLE, SET_AREA_VISIBLE
    Cmd(0x0464).I(h).I(car).F(o.x).F(o.y).F(o.z).I(side).F(g.range).I(g.weapon).Run();  // ATTACH_CHAR_TO_CAR
    void* v = GetVehicle(car);
    if (!Field<void*>(me, kAttachedTo)) return;
    if (g.weapon) Cmd(0x01B9).I(h).I(g.weapon).Run();  // SET_CURRENT_CHAR_WEAPON
    Cmd(0x02AB).I(h).I(1).I(1).I(1).I(1).I(1).Run();    // SET_CHAR_PROOFS: the missions make their gunner so
    g.on = true;
    g.onGunCar = ownCar;
    Send(true, v, o, side, g.range, g.weapon);
    // "Catalyst" (no gun): the box to throw, as the PC says it (10.12: "second gunner" told the partner nothing of it)
    chat::Add(ownCar        ? TR("Вы стрелок на машине напарников. Нажмите кнопку с человечком, чтобы сесть внутрь.",
                                 "You are the gunner on your partners' car. Press the button with the little man to get inside.")
              : !g.weapon   ? TR("Вы на поезде рядом с хостом. Зажмите и отпустите кнопку броска, чтобы бросить ящик Райдеру. Нажмите "
                                 "кнопку с человечком, чтобы сойти.",
                                 "You are on the train next to the host. Hold and release the throw button to throw a box to Ryder. Press "
                                 "the button with the little man to leave.")
                            : TR("Вы второй стрелок рядом с хостом. Нажмите кнопку с человечком, чтобы сойти.",
                                 "You are the second gunner next to the host. Press the button with the little man to leave."),
              kSystem);
    LOGI("Second gunner: on the %s at %.2f,%.2f,%.2f side %d, weapon %d", ownCar ? "partners' car" : "host's vehicle", o.x, o.y, o.z,
         side, g.weapon);
}

// the carriage of our train nearest the host's copy (40 m)
int TrainByHost() {
    int hh = players::HandleOf(net::Net().HostId());
    void* host = hh >= 0 ? GetPed(hh) : nullptr;
    if (!host) return -1;
    CVector at = Pos(host);
    void* best = nullptr;
    float bestD = 40.0f;
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = GetVehicle(h);
        if (!v || Field<int32_t>(v, kSubclass) != 6) continue;
        CVector p = Pos(v);
        float d = std::sqrt((p.x - at.x) * (p.x - at.x) + (p.y - at.y) * (p.y - at.y) + (p.z - at.z) * (p.z - at.z));
        if (d < bestD) best = v, bestD = d;
    }
    return best ? GetVehicleRef(best) : -1;
}

void ReleaseGunCar() {
    if (gc.handle >= 0 && GetVehicle(gc.handle)) {
        Cmd(0x02AC).I(gc.handle).I(0).I(0).I(0).I(0).I(0).Run();  // SET_CAR_PROOFS off
        Cmd(0x01C3).I(gc.handle).Run();  // MARK_CAR_AS_NO_LONGER_NEEDED: an ordinary car of ours now
        LOGI("Partners' car: an ordinary car now");
    }
    gc = {};
}

// a spot on Sweet's way behind it, clear of cars, people and things: where its copy drove 11-30 m back, or straight
// behind it while it stands
bool SpotBehind(void* sweet, CVector& at, float& heading) {
    auto clear = [](const CVector& p) {
        return !TestSphere || !TestSphere(CVector{p.x, p.y, p.z + 0.5f}, 2.6f, nullptr, false, true, true, true, false, false);
    };
    CVector now = Pos(sweet);
    for (auto it = gc.trail.rbegin(); it != gc.trail.rend(); ++it) {
        float d = std::hypot(it->first.x - now.x, it->first.y - now.y);
        if (d < 11.0f) continue;
        if (d > 30.0f) break;
        if (!clear(it->first)) continue;
        at = it->first, heading = std::atan2(-it->second.x, it->second.y) * 57.29578f;
        return true;
    }
    uint8_t* m = Field<uint8_t*>(sweet, 0x18);
    CVector v = Field<CVector>(sweet, 0x68);  // CPhysical::m_vecMoveSpeed
    if (!m || std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) * 50.0f > 3.0f) return false;  // on its way: the trail gives it soon
    CVector f = *(CVector*)(m + 0x10);
    CVector p{now.x - f.x * 11.0f, now.y - f.y * 11.0f, now.z - f.z * 11.0f};
    if (!clear(p)) return false;
    at = p, heading = std::atan2(-f.x, f.y) * 57.29578f;
    return true;
}

void GunCarDriver(void* me) {
    int sh = vehicles::HandleOf(g.car);
    void* sweet = sh >= 0 ? GetVehicle(sh) : nullptr;
    uint8_t* sm = sweet ? Field<uint8_t*>(sweet, 0x18) : nullptr;
    if (!sm) return;
    CVector s = Pos(sweet);
    if (gc.trail.empty() || std::hypot(s.x - gc.trail.back().first.x, s.y - gc.trail.back().first.y) > 1.5f) {
        gc.trail.emplace_back(s, *(CVector*)(sm + 0x10));
        if (gc.trail.size() > 40) gc.trail.pop_front();
    }
    void* car = gc.handle >= 0 ? GetVehicle(gc.handle) : nullptr;
    if (car && (Field<uint8_t>(car, 0x5A) >> 3) == 5) {  // STATUS_WRECKED: a new one, the wreck the game's to clear away
        Cmd(0x01C3).I(gc.handle).Run();  // MARK_CAR_AS_NO_LONGER_NEEDED
        car = nullptr, gc.handle = -1;
    }
    bool driving = car && InCar(me) && Field<void*>(me, kPedVehicle) == car && Field<void*>(car, kDriver) == me;
    if (gc.driving && !driving && car && InCar(me) == false) {  // out of it by its own button: its own way
        gc.declined = true;
        LOGI("Partners' car: its driver left it, not put back in this part");
    }
    gc.driving = driving;
    if (gc.declined || !HostMissionRuns() || Field<float>(me, kHealth) <= 0.0f || Field<void*>(me, kAttachedTo) ||
        (g_cutscene && *g_cutscene) || NowMs() - gc.triedMs < 1000)
        return;
    CVector c = car ? Pos(car) : Pos(me);
    if (driving && std::hypot(c.x - s.x, c.y - s.y) < 80.0f && std::fabs(c.z - s.z) < 8.0f) return;  // on its tail
    gc.triedMs = NowMs();
    CVector at;
    float heading = 0.0f;
    if (!SpotBehind(sweet, at, heading)) return;
    bool found = false;
    float ground = FindGroundZ ? FindGroundZ(at.x, at.y, at.z + 1.0f, &found, nullptr) : 0.0f;
    float z = found && std::fabs(ground - at.z) < 3.0f ? ground : at.z - 0.6f;  // the commands add the car's height above it
    int h = GetPedRef(me);
    bool made = !car;
    if (made) {
        if (!game::ModelReady(kGunCarModel) || !game::PoolRoom("_ZN6CPools15ms_pVehiclePoolE", game::kKeepVehicles)) return;
        int handle = -1;
        Cmd(0x00A5).I(kGunCarModel).F(at.x).F(at.y).F(z).Out(&handle).Run();  // CREATE_CAR
        if (handle < 0 || !GetVehicle(handle)) return;
        gc.handle = handle;
        Cmd(0x0229).I(handle).I(59).I(34).Run();               // CHANGE_CAR_COLOUR: Sweet's
        Cmd(0x02AC).I(handle).I(1).I(1).I(1).I(1).I(1).Run();  // SET_CAR_PROOFS: the chase's fire is at Sweet's car
        Cmd(0x053F).I(handle).I(0).Run();                      // SET_CAN_BURST_CAR_TYRES off, as Sweet's
        game::ModelNotNeeded(kGunCarModel);
    } else {
        Cmd(0x00AB).I(gc.handle).F(at.x).F(at.y).F(z).Run();  // SET_CAR_COORDINATES
    }
    Cmd(0x0175).I(gc.handle).F(heading).Run();  // SET_CAR_HEADING
    if (Field<int8_t>(me, kArea) != 0) Cmd(0x0860).I(h).I(0).Run(), Cmd(0x04BB).I(0).Run();  // SET_CHAR_AREA_VISIBLE, SET_AREA_VISIBLE
    if (!driving) Cmd(0x036A).I(h).I(gc.handle).Run();  // WARP_CHAR_INTO_CAR
    // its pace: SET_CAR_FORWARD_SPEED sets the move speed to a 60th of its value (the PC's)
    CVector v = Field<CVector>(sweet, 0x68);
    Cmd(0x04BA).I(gc.handle).F(std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) * 60.0f).Run();
    if (!std::exchange(gc.told, true))
        chat::Add(TR("Вы за рулём машины напарников. Держитесь за машиной Свита, чтобы другие напарники могли стрелять.",
                     "You are driving your partners' car. Stay behind Sweet's car so the other partners can shoot."),
                  kSystem);
    LOGI("Partners' car: %s behind Sweet's at %.1f,%.1f,%.1f", made ? "made" : "brought back", at.x, at.y, at.z);
}

// the first partner's car of "Reuniting the Families" for three or four: the copy it drives here
int FirstPartnersCar() {
    auto& s = net::Net();
    for (auto& [id, peer] : s.Peers()) {
        if (id == s.HostId() || id == s.MyId()) continue;
        int rank = 0;
        for (auto& [other, p2] : s.Peers()) rank += other != s.HostId() && other != id && other < id;
        if (rank != 0) continue;
        int h = players::HandleOf(id);
        void* copy = h >= 0 ? GetPed(h) : nullptr;
        void* car = copy && InCar(copy) ? Field<void*>(copy, kPedVehicle) : nullptr;
        if (car && Field<void*>(car, kDriver) == copy && Field<int16_t>(car, kModel) == kGunCarModel && (Field<uint8_t>(car, 0x5A) >> 3) != 5)
            return GetVehicleRef(car);
    }
    return -1;
}

void Throw(float power) {
    if (!g_camera) return;
    CVector from = Field<CVector>(g_camera, 0x9A0), front = Field<CVector>(g_camera, 0x980);
    CVector to{from.x + front.x, from.y + front.y, from.z + front.z};
    Writer w(proto::G_PLAYER_AIM);
    w.U8(3);  // AIM_THROW
    w.U16(0);
    w.Vec({from.x, from.y, from.z});
    w.Vec({to.x, to.y, to.z});
    w.F32(power);
    net::Net().Send(proto::CH_RELIABLE, w);
}

}  // namespace

void OnHostAttached(bool on, uint16_t car, float x, float y, float z, int side, float range, int weapon) {
    auto& s = net::Net();
    if (s.IsHost() || !FindPlayerPed) return;
    // on the train of "Catalyst" with no gun: the partner throws the boxes too (the PC's players' choice, 04.11)
    bool was = g.want;
    g.want = on && (weapon > 0 || Named("ryder3"));
    if (g.want) {
        g.car = car, g.offset = {x, y, z}, g.side = side, g.range = range, g.weapon = weapon;
        if (!was) gc.trail.clear();  // Sweet's car is elsewhere in the next part
    } else {
        g.declined = gc.declined = false;  // its next turn as a gunner is ours too
    }
    void* me = FindPlayerPed(-1);
    if (!g.want && g.on && me) GunnerDown(me, false);  // off at once: the host's move after it finds us off the vehicle
}

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetVehicle = Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetVehicleRef = Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    Dettach = Fn<void (*)(void*)>("_ZN4CPed20DettachPedFromEntityEv");
    g_camera = (const uint8_t*)game::Addr("TheCamera");
    FindGroundZ = Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    TestSphere = Fn<decltype(TestSphere)>("_ZN6CWorld22TestSphereAgainstWorldE7CVectorfP7CEntitybbbbbb");
    g_cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    if (!FindPlayerPed || !GetPed || !GetVehicle || !GetPedRef || !GetVehicleRef) {
        LOGE("gunner: a part of the game is missing, no second gunner");
        FindPlayerPed = nullptr;
    }
}

void Update() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    auto& s = net::Net();
    if (!me || !s.Online() || s.IsHost()) return;
    if (gc.handle >= 0 && !HostMissionRuns()) ReleaseGunCar();  // the host's mission is over
    bool alive = Field<float>(me, kHealth) > 0.0f;
    if (g.on) {
        void* on = Field<void*>(me, kAttachedTo);
        bool wreck = g.onGunCar && on && (Field<uint8_t>(on, 0x5A) >> 3) == 5;  // STATUS_WRECKED: a new one comes
        if (!on || wreck || !alive || !g.want || !HostMissionRuns()) return GunnerDown(me, false);
        // "Catalyst": held powers the throw up, the release throws over 20, as the mission does for the host: RYDER3 adds
        // 124@ = 5 a frame (the PC's 10.12, #191: at 2 a short press threw nothing)
        if (!g.weapon) {
            if (g.throwDown) {
                g.power = std::min(g.power + 5.0f, 100.0f);
            } else {
                if (g.power > 20.0f) Throw(g.power);
                g.power = 0.0f;
            }
        }
        return;
    }
    if (GunCarMission() && Rank() == 0) return GunCarDriver(me);  // the first partner drives the partners' car
    if (!g.want || g.declined || !HostMissionRuns() || !alive || (g_cutscene && *g_cutscene) || NowMs() - g.triedMs < 1000) return;
    g.triedMs = NowMs();
    if (g.car == kOnTrain) {
        if (int train = TrainByHost(); train >= 0) GunnerOn(me, train, false);
    } else if (GunCarMission() && Rank() > 0) {  // the first partner's car, once it drives it
        if (int car = FirstPartnersCar(); car >= 0) GunnerOn(me, car, true);
    } else if (int car = vehicles::HandleOf(g.car); car >= 0 && GetVehicle(car)) {
        GunnerOn(me, car, false);
    }
}

// The world goes: the gunner's seat and its car with it
void OnWorldGone() {
    g = {};
    gc = {};
}

void Clear() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (g.on && me) GunnerOff(me, false);
    g = {};
    if (me) ReleaseGunCar();
    gc = {};
}

bool OffShown() { return g.on; }

bool IsPartnersCar(void* v) {
    if (!v || !GunCarMission() || !GetVehicle || !GetVehicleRef) return false;
    if (gc.handle >= 0 && GetVehicle(gc.handle) == v) return true;
    int first = FirstPartnersCar();
    return first >= 0 && GetVehicle(first) == v;
}

void Off() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!g.on || !me) return;
    g.declined = true;
    GunnerDown(me, true);
}

bool ThrowShown() { return g.on && !g.weapon; }
void ThrowHeld(bool down) { g.throwDown = down; }

}  // namespace coop::gunner

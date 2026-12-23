#include "features/mission-objects/MissionObjects.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Quat.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/game/Gxt.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"

namespace coop::missionobjects {

void (*ownerHold)(uint8_t, uint8_t, uint16_t, Reader&) = nullptr;
bool (*ownedHere)(void*) = nullptr;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;
using proto::WireQuat;

enum : uint8_t { REMOVE_GONE = 0, REMOVE_BROKE = 1 };
// the PC's flags: liftable, in the host's hands, no collision, a target, one of main.scm's own, one a car knocks away
enum : uint8_t { OBJ_LIFTABLE = 1, OBJ_HELD_HOST = 2, OBJ_NO_COLLISION = 4, OBJ_TARGET = 8, OBJ_SCM = 16, OBJ_LOOSE = 32 };
constexpr int kMatrix = 0x18, kArea = 0x4B, kModelInfos = 20000;  // CModelInfo::ms_modelInfoPtrs: 20000 pointers
// CObject::m_nObjectFlags of this build at 0x1A4 (CObject::CanBeTargetted, CPlayerInfo::FindObjectToSteal), the PC's bits:
// 0x2000 bIsLiftable (the game's own enter button takes it up), 0x200 bIsTargetable; its type at 0x1A0 (6 OBJECT_MISSION2:
// out of our saves, as the PC's copies); CEntity's flags 0x28 (1 bUsesCollision, 0x80 bIsVisible)
constexpr int kObjectFlags = 0x1A4, kObjectType = 0x1A0, kEntityFlags = 0x28, kAttachedTo = 0x150;
constexpr uint32_t kLiftable = 0x2000, kTargetable = 0x200;
enum : uint8_t { HOLD = 1, RELEASE = 2, HOLD_ENTER = 3, HOLD_DENY = 4, MAGNET = 5, HOLD_PUT = 6, PUSH = 7 };  // G_OBJ_HOLD
constexpr int kIntelligence = 0x538;  // CPed::m_pIntelligence, its task manager at +8
// CPhysical: m_vecMoveSpeed, m_vecTurnSpeed (ApplyMoveSpeed, ApplyTurnSpeed), m_fDamageIntensity and m_pDamageEntity
// (SetDamagedPieceRecord: what hit it last, in the same frame's physics)
constexpr int kMoveSpeed = 0x68, kTurnSpeed = 0x74, kDamage = 0x124, kDamagedBy = 0x128;

void* (*GetObject)(int) = nullptr;
void* (*FindPlayerPed)(int) = nullptr;
void (*UpdateRwMatrix)(void*) = nullptr;
void (*UpdateRwFrame)(void*) = nullptr;
void (*WorldRemove)(void*) = nullptr;
void (*WorldAdd)(void*) = nullptr;
void (*SetIsStatic)(void*, bool) = nullptr;     // CObject's
void* (*FindActiveTask)(void*, int) = nullptr;  // CTaskManager::FindActiveTaskByType
int (*GetPedRef)(void*) = nullptr;
int (*GetVehicleRef)(void*) = nullptr;
void** g_modelInfos = nullptr;
uint8_t* g_players = nullptr;  // CWorld::Players: CPlayerInfo 0x1D8 each, m_pRemoteVehicle at +0xE0

struct Copy {
    uint16_t model = 0;
    Vec3 pos;
    WireQuat rot;
    int8_t area = 0;
    uint8_t flags = 0;
    float scale = 1.0f;
    bool attached = false;  // the host's rides a vehicle: this one goes through it (the PC's 04.11: a van floated on a solid one)
    int handle = -1;        // -1: waiting for its model
    void* obj = nullptr;
    bool held = false;      // on the host's copy's chest
    bool broken = false;    // broke in the host's game
    bool adopted = false;   // this game had it already (one of main.scm's own, the host's world brought it): never deleted
    void* rides = nullptr;  // the vehicle here the copy is attached to, as the host's rides its own (Ride)
    // OBJ_LOOSE (PushLoose, Slide); pos and rot are the host's last word then
    bool unfrozen = false;  // our own car is near: the game's physics may knock it away
    bool pushed = false;    // and did: ours to move until it lies still
    uint64_t sentMs = 0, pushedMs = 0;  // its last PUSH; when it lay down here
    uint64_t slideMs = 0;   // between two of the host's states, since then
    Vec3 slideFrom;
    WireQuat slideRot;
};
std::map<uint16_t, Copy> g_copies;
uint16_t g_holding = 0;  // the copy our player carries (taken up with the game's enter button), 0: none
uint16_t g_magnet = 0;   // the copy our toy's magnet carries, 0: none
int g_magnetObj = -1;    // the magnet under our toy
bool g_hintShown = false;

bool Alive(const Copy& c) { return c.handle >= 0 && GetObject(c.handle) == c.obj && c.obj; }
CVector PosOf(void* e) {
    uint8_t* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}
WireQuat RotationOf(void* e) {
    uint8_t* m = Field<uint8_t*>(e, kMatrix);
    return m ? vehicles::FromAxes({*(CVector*)m, *(CVector*)(m + 0x10), *(CVector*)(m + 0x20)}) : WireQuat{};
}
float Dist(const CVector& a, const Vec3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}
void* TaskOf(void* ped, int type) {
    void* intel = ped ? Field<void*>(ped, kIntelligence) : nullptr;
    return intel && FindActiveTask ? FindActiveTask((uint8_t*)intel + 8, type) : nullptr;
}

// a model this game has as an object: not a person, not a vehicle (CREATE_OBJECT of one of those breaks the game)
bool ObjectModel(int model) {
    int type = game::ModelType(model);  // a person's (7) or a vehicle's (6) by another player's mods too
    return model >= 300 && model < kModelInfos && !(model >= 400 && model <= 611) && g_modelInfos && g_modelInfos[model] &&
           type != 0 && type != 6 && type != 7;
}

// where the host has it, out of the world's lists and back (as the game moves an entity)
void Place(Copy& c, const Vec3& at, const WireQuat& rot) {
    uint8_t* m = Field<uint8_t*>(c.obj, kMatrix);
    if (!m) return;
    if (WorldRemove) WorldRemove(c.obj);
    vehicles::Axes a = vehicles::ToAxes(rot);
    *(CVector*)m = a.right, *(CVector*)(m + 0x10) = a.forward, *(CVector*)(m + 0x20) = a.up;
    *(CVector*)(m + 0x30) = {at.x, at.y, at.z};
    UpdateRwMatrix(c.obj);
    UpdateRwFrame(c.obj);
    if (WorldAdd) WorldAdd(c.obj);
    Field<int8_t>(c.obj, kArea) = c.area;
}
bool Moving(void* o) { return !(Field<uint8_t>(o, kEntityFlags) & 4); }  // CEntity::m_bIsStatic off
// the same, lying still there (CWorld::Remove takes it off the moving list, Add puts only a moving one on it)
void PlaceStill(Copy& c, const Vec3& at, const WireQuat& rot) {
    if (Moving(c.obj)) SetIsStatic(c.obj, true);
    Place(c, at, rot);
    Field<CVector>(c.obj, kMoveSpeed) = Field<CVector>(c.obj, kTurnSpeed) = CVector{};
    Field<float>(c.obj, kDamage) = 0.0f;  // a still one keeps its last, and a weaker hit is not recorded
}

// The copy can be taken up here while the host's object can be and nobody carries it, and locked onto where the host's
// can (an ATM of "Small Town Bank"); one to take up is not frozen (the carry's attachment moves it)
void ApplyFlags(Copy& c) {
    if (!Alive(c)) return;
    uint32_t& f = Field<uint32_t>(c.obj, kObjectFlags);
    bool lift = (c.flags & OBJ_LIFTABLE) && !(c.flags & OBJ_HELD_HOST) && !c.adopted;
    f = lift ? f | kLiftable : f & ~kLiftable;
    f = (c.flags & OBJ_TARGET) ? f | kTargetable : f & ~kTargetable;
}
// as the host's: no collision while it rides a vehicle there or has none, its size (the PC's ApplyRide)
void ApplyRide(Copy& c) {
    if (!Alive(c) || c.broken) return;
    Cmd(0x0382).I(c.handle).I(c.attached || (c.flags & OBJ_NO_COLLISION) ? 0 : 1).Run();  // SET_OBJECT_COLLISION
    Cmd(0x08D2).I(c.handle).F(c.scale).Run();                                               // SET_OBJECT_SCALE
}

// The host's object attached to a vehicle (the crates on the train's flat cars in "Catalyst", on the forklift in "Robbing
// Uncle Sam"): the vehicle's model and place, and the attachment as the game keeps it (CPhysical of this build, read off
// both of AttachEntityToEntity: the offset 0x158, the angles 0x164, the quaternion 0x170, which goes first when it is
// set). The copy was put where the host's object was at each state, ten a second, while the copy of the vehicle moved on
// in between: crates and train went back and forth (the PC's 29.11). Attached here to the copy of that vehicle, the copy
// rides it as the host's object rides its own. G_OBJ_SYNC carries it after its fields: a build without it sends none.
constexpr int kAttachOffset = 0x158, kAttachAngles = 0x164, kAttachQuat = 0x170;
struct Ride {
    uint16_t model = 0;
    CVector at{}, offset{}, angles{};
    float quat[4] = {};
};
bool ReadRide(Reader& r, Ride& ride) {
    if (r.Remaining() < 2 + 3 * 12 + 16) return false;
    uint16_t model = r.U16();
    Vec3 at = r.Vec(), off = r.Vec(), ang = r.Vec();
    float q[4];
    for (float& f : q) f = r.F32();
    auto ok = [](float f, float most) { return std::isfinite(f) && std::fabs(f) <= most; };
    // from the network, into the game's matrices: the offset within a vehicle's length, angles and quaternion as they come
    if (!r.Ok() || game::ModelType(model) != 6 || !ok(at.x, 1e5f) || !ok(at.y, 1e5f) || !ok(at.z, 1e5f) || !ok(off.x, 50.0f) ||
        !ok(off.y, 50.0f) || !ok(off.z, 50.0f) || !ok(ang.x, 10.0f) || !ok(ang.y, 10.0f) || !ok(ang.z, 10.0f) ||
        !ok(q[0], 1.01f) || !ok(q[1], 1.01f) || !ok(q[2], 1.01f) || !ok(q[3], 1.01f))
        return false;
    ride.model = model;
    ride.at = {at.x, at.y, at.z}, ride.offset = {off.x, off.y, off.z}, ride.angles = {ang.x, ang.y, ang.z};
    for (int i = 0; i < 4; ++i) ride.quat[i] = q[i];
    return true;
}
// the copy of that vehicle: of its model, the nearest to where the host has it (a copy is a moment behind its owner, a
// train's carriages are some 18 m apart)
void* RideVehicle(const Ride& ride) {
    static auto getVehicle = game::Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    void* best = nullptr;
    float bestDist = 12.0f;
    if (!getVehicle) return nullptr;
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = getVehicle(h);
        if (!v || Field<uint16_t>(v, 0x32) != ride.model) continue;
        auto* m = Field<uint8_t*>(v, kMatrix);
        CVector p = m ? *(CVector*)(m + 0x30) : Field<CVector>(v, 0x08);
        float d = std::sqrt((p.x - ride.at.x) * (p.x - ride.at.x) + (p.y - ride.at.y) * (p.y - ride.at.y) + (p.z - ride.at.z) * (p.z - ride.at.z));
        if (d < bestDist) best = v, bestDist = d;
    }
    return best;
}
bool RideAlong(uint16_t id, Copy& c, const Ride& ride) {
    static auto attach = game::Fn<void (*)(void*, void*, CVector*, float*)>("_ZN9CPhysical20AttachEntityToEntityEP7CEntityP7CVectorP6RtQuat");
    void* v = attach ? RideVehicle(ride) : nullptr;
    if (!v) return false;
    CVector off = Field<CVector>(c.obj, kAttachOffset), ang = Field<CVector>(c.obj, kAttachAngles);
    float differs = std::fabs(off.x - ride.offset.x) + std::fabs(off.y - ride.offset.y) + std::fabs(off.z - ride.offset.z) +
                    std::fabs(ang.x - ride.angles.x) + std::fabs(ang.y - ride.angles.y) + std::fabs(ang.z - ride.angles.z);
    for (int i = 0; i < 4; ++i) differs += std::fabs(Field<float>(c.obj, kAttachQuat + 4 * i) - ride.quat[i]);
    if (c.rides == v && Field<void*>(c.obj, kAttachedTo) == v && differs < 0.01f) return true;
    Cmd(0x0550).I(c.handle).I(0).Run();              // FREEZE_OBJECT_POSITION off: it rides the vehicle (as on a toy's magnet)
    Field<CVector>(c.obj, kAttachAngles) = ride.angles;  // taken when the quaternion is not set
    CVector o = ride.offset;
    float quat[4] = {ride.quat[0], ride.quat[1], ride.quat[2], ride.quat[3]};
    attach(c.obj, v, &o, quat);
    if (c.rides != v) LOGI("Mission object %04X rides vehicle %d (model %d) here as the host's", id, GetVehicleRef ? GetVehicleRef(v) : -1, (int)ride.model);
    c.rides = v;
    return true;
}
void StopRiding(Copy& c) {
    if (!c.rides) return;
    if (Field<void*>(c.obj, kAttachedTo) == c.rides) {
        Cmd(0x0682).I(c.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
        Cmd(0x0550).I(c.handle).I(1).Run();                          // FREEZE_OBJECT_POSITION: moved by the host's states
    }
    c.rides = nullptr;
}

void SendHold(uint8_t op, uint16_t id, const Copy* c = nullptr) {
    Writer w(proto::G_OBJ_HOLD);
    w.U8(op);
    w.U16(id);
    if (op == RELEASE && c && Alive(*c)) {  // where it was put down: the host's goes there
        uint8_t* m = Field<uint8_t*>(c->obj, kMatrix);
        CVector p = m ? *(CVector*)(m + 0x30) : CVector{c->pos.x, c->pos.y, c->pos.z};
        w.Vec({p.x, p.y, p.z});
        WireQuat q = m ? vehicles::FromAxes({*(CVector*)m, *(CVector*)(m + 0x10), *(CVector*)(m + 0x20)}) : c->rot;
        q.Write(w);
    }
    net::Net().Send(proto::CH_RELIABLE, w);
}

// "Home Invasion" shows its player GUNS118 ("... to pick the box up") by a crate, once: the partner gets its own
void CrateHint(void* me, bool holding) {
    if (g_hintShown || holding || ((Field<uint8_t>(me, 0x585) & 1) && Field<void*>(me, 0x708))) return;  // in a vehicle
    CVector at = PosOf(me);
    for (auto& [id, c] : g_copies) {
        if (!Alive(c) || !(c.flags & OBJ_LIFTABLE) || (c.flags & OBJ_HELD_HOST)) continue;
        CVector p = PosOf(c.obj);
        if (std::fabs(p.x - at.x) > 1.5f || std::fabs(p.y - at.y) > 1.5f || std::fabs(p.z - at.z) > 1.5f) continue;
        if (game::GxtByKey("GUNS118", "")) Cmd(0x03E5).S("GUNS118").Run();  // PRINT_HELP
        g_hintShown = true;
        return;
    }
}

// Our player carries a copy (IS_CHAR_HOLDING_OBJECT): the host's player takes up its crate there, and its mission counts
// ours as its player's (the PC's host does both). Its put down beginning (CTaskSimplePutDownEntity, 309) goes as
// HOLD_PUT: the host's copy of our player puts it down with us (our touch button reaches no replayed pad). A PC host's
// "Home Invasion" loads a crate at the truck on its carrier's enter button (IS_BUTTON_PRESSED 0 15: HOLD_ENTER there);
// this build's guns1 loads it there with none, so a carrier here holds it pressed for a PC host (every 500 ms: the PC
// takes a press of the last second).
uint64_t g_enterSentMs = 0;
bool g_putDownSent = false;
void WatchHold() {
    void* me = FindPlayerPed(-1);
    uint16_t now = 0;
    for (auto& [id, c] : g_copies)
        if (Alive(c) && (c.flags & OBJ_LIFTABLE) && Cmd(0x0737).I(GetPedRef(me)).I(c.handle).Run()) now = id;
    CrateHint(me, now != 0);
    if (now && now == g_holding) {
        bool down = TaskOf(me, 309) != nullptr;
        if (down && !g_putDownSent) SendHold(HOLD_PUT, now);
        g_putDownSent = down;
        if (!net::Net().PhoneHost() && NowMs() - g_enterSentMs >= 500) {
            g_enterSentMs = NowMs();
            SendHold(HOLD_ENTER, now);
        }
    }
    if (now == g_holding) return;
    g_putDownSent = false;
    if (g_holding) {
        auto it = g_copies.find(g_holding);
        SendHold(RELEASE, g_holding, it != g_copies.end() ? &it->second : nullptr);
        if (it != g_copies.end() && Alive(it->second) && !(it->second.flags & OBJ_LIFTABLE)) Cmd(0x0550).I(it->second.handle).I(1).Run();
        LOGI("Mission object %04X: put down", g_holding);
    }
    g_holding = now;
    if (now) {
        SendHold(HOLD, now);
        LOGI("Mission object %04X: taken up", now);
    }
}

// "New Model Army" for two (the PC's 02.11 rule, the PC's PartnerMagnet): our RC Goblin over the war table carries a
// magnet as the host's does. zero4's own is its script (GET_OFFSET_FROM_CAR_IN_WORLD_COORDS 0,0,-1, LOCATE_OBJECT_3D of
// 1 m, ATTACH_OBJECT_TO_CAR, on this build's touch button 67 where the PC's is the fire button): ours takes up the copies
// of the table's barrels and planks the same way, on the button "Magnet" by SA:COOP's (or button 67, when the game shows
// it), and drops them; the host's game carries the real ones under its copy of our toy.
void* OurToy() { return g_players ? Field<void*>(g_players, 0xE0) : nullptr; }
bool TableToy(void* v) { return v && Field<int16_t>(v, 0x32) == 501 && Field<int8_t>(v, kArea) == 10; }
float MagnetTurn(uint16_t model) { return model == game::UsedObjectModel("BARREL2") ? 90.0f : 0.0f; }  // as zero4 hangs them
int HangMagnet(void* toy) {  // a MINI_MAGNET under the toy, as zero4 hangs its own (no collision: it only shows)
    int model = game::UsedObjectModel("MINI_MAGNET");
    if (model <= 0 || !GetVehicleRef || !game::ModelReady(model) || !game::PoolRoom("_ZN6CPools14ms_pObjectPoolE", game::kKeepObjects))
        return -1;
    CVector p = PosOf(toy);
    int h = -1;
    Cmd(0x0107).I(model).F(p.x).F(p.y).F(p.z - 0.2f).Out(&h).Run();  // CREATE_OBJECT
    void* o = h >= 0 ? GetObject(h) : nullptr;
    if (!o) return -1;
    Field<uint8_t>(o, kObjectType) = 6;
    Cmd(0x0382).I(h).I(0).Run();                                                                     // SET_OBJECT_COLLISION
    Cmd(0x0681).I(h).I(GetVehicleRef(toy)).F(0.0f).F(0.0f).F(-0.2f).F(0.0f).F(0.0f).F(0.0f).Run();  // ATTACH_OBJECT_TO_CAR
    Field<int8_t>(o, kArea) = Field<int8_t>(toy, kArea);
    return h;
}
void TakeDownMagnet() {
    if (g_magnetObj >= 0 && GetObject(g_magnetObj)) Cmd(0x0108).I(g_magnetObj).Run();  // DELETE_OBJECT
    g_magnetObj = -1;
}
// the copy off our magnet, where it hangs now: the host's game drops the real one there
void DropMagnet() {
    if (!g_magnet) return;
    auto it = g_copies.find(g_magnet);
    if (it != g_copies.end() && Alive(it->second)) {
        Copy& c = it->second;
        if (Field<void*>(c.obj, kAttachedTo)) Cmd(0x0682).I(c.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
        SendHold(RELEASE, g_magnet, &c);
        Cmd(0x0550).I(c.handle).I(1).Run();  // FREEZE_OBJECT_POSITION: a copy again, moved by the host's falls
        ApplyRide(c);
    } else {
        SendHold(RELEASE, g_magnet);
    }
    LOGI("Mission object %04X: off our magnet", g_magnet);
    g_magnet = 0;
}
// "End of the Line" drops car wrecks on the streets, and a car at speed knocks them away (the PC's PushLoose, 20.12). The
// copies are frozen: a wall that stopped our car dead, while the host's wreck flew off from that car's copy there. By our
// own car a copy is let go of, so the same hit moves it here; its way goes to the host's, which lies down where ours does.
// One that anything else moves here (a copy of another player's car) goes back to the host's word at once.
bool OtherGames(void* e);
void PushLoose() {
    if (!SetIsStatic) return;
    void* me = FindPlayerPed(-1);
    void* car = (Field<uint8_t>(me, 0x585) & 1) ? Field<void*>(me, 0x708) : nullptr;
    if (car && OtherGames(car)) car = nullptr;
    CVector mine = PosOf(me);
    for (auto& [id, c] : g_copies) {
        if ((!(c.flags & OBJ_LOOSE) && !c.unfrozen) || !Alive(c) || c.broken) continue;
        CVector p = PosOf(c.obj);
        Vec3 at{p.x, p.y, p.z};
        float away = Dist(mine, at);
        if (c.pushed) {
            bool over = !Moving(c.obj) || away > 150.0f;  // far away the ground under it is not loaded
            if (!over && NowMs() - c.sentMs < 100) continue;
            c.sentMs = NowMs();
            c.pos = at, c.rot = RotationOf(c.obj);
            CVector v = Field<CVector>(c.obj, kMoveSpeed), t = Field<CVector>(c.obj, kTurnSpeed);
            Writer w(proto::G_OBJ_HOLD);
            w.U8(PUSH);
            w.U16(id);
            w.Vec(c.pos);
            c.rot.Write(w);
            w.Vec({v.x, v.y, v.z});
            w.Vec({t.x, t.y, t.z});
            w.U8(Moving(c.obj));  // too far from us and still flying: the host's physics lands it
            net::Net().Send(over ? proto::CH_RELIABLE : proto::CH_STATE, w);
            if (!over) continue;
            c.pushed = false, c.pushedMs = NowMs();
            PlaceStill(c, c.pos, c.rot);
        } else if (c.unfrozen && Moving(c.obj)) {
            void* by = Field<void*>(c.obj, kDamagedBy);
            if (car && !(by && OtherGames(by)) && away < 12.0f) {
                c.pushed = true, c.sentMs = c.slideMs = 0;
                LOGI("Mission object %04X: our car knocks it away", id);
                continue;
            }
            if (!c.slideMs) PlaceStill(c, c.pos, c.rot);  // else Slide has it: the host's car pushes it, its copy touches it here
        }
        bool want = car && (c.flags & OBJ_LOOSE) && !c.attached && !(c.flags & OBJ_NO_COLLISION) &&
                    away < (c.unfrozen ? 35.0f : 25.0f);
        if (want == c.unfrozen) continue;
        if (want) PlaceStill(c, at, RotationOf(c.obj));
        Cmd(0x0550).I(c.handle).I(want ? 0 : 1).Run();  // FREEZE_OBJECT_POSITION
        c.unfrozen = want;
    }
}

// a wreck the host's game moves, between its states (ten a second: behind a fast car it jumped by 2 m)
void SlideTo(Copy& c) {
    CVector p = PosOf(c.obj);
    c.slideFrom = {p.x, p.y, p.z}, c.slideRot = RotationOf(c.obj), c.slideMs = 0;
    float far = Dist(p, c.pos);
    float same = std::fabs(c.rot.x * c.slideRot.x + c.rot.y * c.slideRot.y + c.rot.z * c.slideRot.z + c.rot.w * c.slideRot.w);
    if (far > 8.0f) PlaceStill(c, c.pos, c.rot);
    else if (far > 0.01f || same < 0.9999f) c.slideMs = NowMs();
}
void Slide() {
    for (auto& [id, c] : g_copies) {
        if (!c.slideMs || !Alive(c) || c.broken) continue;
        float t = std::min(1.0f, (NowMs() - c.slideMs) / 100.0f);
        Vec3 at{c.slideFrom.x + (c.pos.x - c.slideFrom.x) * t, c.slideFrom.y + (c.pos.y - c.slideFrom.y) * t,
                c.slideFrom.z + (c.pos.z - c.slideFrom.z) * t};
        PlaceStill(c, at, vehicles::Slerp(c.slideRot, c.rot, t));
        if (t >= 1.0f) c.slideMs = 0;
    }
}

bool g_magnetPressed = false;  // the button "Magnet" (the UI thread sets it; read here)
void PartnerMagnet() {
    void* toy = OurToy();
    if (!TableToy(toy) || net::Net().IsHost()) {
        g_magnetPressed = false;
        DropMagnet();
        TakeDownMagnet();
        return;
    }
    if (g_magnetObj < 0 || !GetObject(g_magnetObj)) g_magnetObj = HangMagnet(toy);
    bool pressed = std::exchange(g_magnetPressed, false) || Cmd(0x0A52).I(67).Run();  // IS_WIDGET_RELEASED 67
    if (!pressed) return;
    if (g_magnet) return DropMagnet();
    uint8_t* m = Field<uint8_t*>(toy, kMatrix);
    CVector at = PosOf(toy);
    if (m) at = {at.x - ((CVector*)(m + 0x20))->x, at.y - ((CVector*)(m + 0x20))->y, at.z - ((CVector*)(m + 0x20))->z};  // 0,0,-1
    int barrel = game::UsedObjectModel("BARREL2"), plank = game::UsedObjectModel("KMB_PLANK");
    uint16_t best = 0;
    float bestD = 0.0f;
    for (auto& [id, c] : g_copies) {
        if (!Alive(c) || c.broken || c.attached || (c.model != barrel && c.model != plank)) continue;
        CVector p = PosOf(c.obj);
        float dx = p.x - at.x, dy = p.y - at.y, dz = p.z - at.z;
        if (std::fabs(dx) > 1.0f || std::fabs(dy) > 1.0f || std::fabs(dz) > 1.0f) continue;  // LOCATE_OBJECT_3D 1 m
        float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!best || d < bestD) best = id, bestD = d;
    }
    if (!best || !GetVehicleRef) return;
    Copy& c = g_copies[best];
    g_magnet = best;
    Cmd(0x0550).I(c.handle).I(0).Run();  // FREEZE_OBJECT_POSITION off: it rides the toy
    Cmd(0x0382).I(c.handle).I(0).Run();  // SET_OBJECT_COLLISION
    Cmd(0x0681).I(c.handle).I(GetVehicleRef(toy)).F(0.0f).F(0.0f).F(-1.2f).F(0.0f).F(MagnetTurn(c.model)).F(0.0f).Run();  // ATTACH_OBJECT_TO_CAR
    SendHold(MAGNET, best);
    LOGI("Mission object %04X: on our magnet", best);
}

void HandleHold(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    uint16_t id = r.U16();
    if (r.Ok() && op != HOLD_DENY && net::Net().IsHost()) {  // a partner's hold of our object (story-sender owns them)
        if (ownerHold) ownerHold(from, op, id, r);
        return;
    }
    if (!r.Ok() || op != HOLD_DENY || from != net::Net().HostId() || !FindPlayerPed(-1)) return;
    if (id && id == g_magnet) {  // another magnet has it (the host's, Berkley's): ours lets go
        if (auto it = g_copies.find(id); it != g_copies.end() && Alive(it->second)) {
            if (Field<void*>(it->second.obj, kAttachedTo)) Cmd(0x0682).I(it->second.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();
            Cmd(0x0550).I(it->second.handle).I(1).Run();  // FREEZE_OBJECT_POSITION
            ApplyRide(it->second);
        }
        g_magnet = 0;
        LOGI("Mission object %04X: another magnet took it from ours", id);
        return;
    }
    if (id != g_holding) return;
    Cmd(0x070B).I(GetPedRef(FindPlayerPed(-1))).I(0).Run();  // DROP_OBJECT: the host's player took it first
    LOGI("Mission object %04X: the host has it, ours dropped", id);
}

// The same object in the same place, not a copy yet: the host's world, loaded here, brought it along. One of main.scm's
// own is this game's wherever it stands near (15 m: this world not the host's yet, an older mission moved it): a copy
// beside it left it as it was, and the PC's partner ran into an invisible wall at the open shutter of "You've Had Your
// Chips" (31.10)
bool IsCopyObject(void* o) {
    for (auto& [id, c] : g_copies)
        if (c.obj == o && Alive(c)) return true;
    return false;
}
int FindTwin(const Copy& c) {
    float bestD = (c.flags & OBJ_SCM) ? 15.0f : 0.25f;
    int best = -1;
    for (int h : game::PoolHandles("_ZN6CPools14ms_pObjectPoolE")) {
        void* o = GetObject(h);
        if (!o || Field<uint16_t>(o, 0x32) != c.model || IsCopyObject(o) || h == g_magnetObj) continue;
        CVector p = PosOf(o);
        float d = std::sqrt((p.x - c.pos.x) * (p.x - c.pos.x) + (p.y - c.pos.y) * (p.y - c.pos.y) + (p.z - c.pos.z) * (p.z - c.pos.z));
        if (d <= bestD) best = h, bestD = d;
    }
    return best;
}

void Delete(Copy& c) {
    if (Alive(c) && !c.adopted) Cmd(0x0108).I(c.handle).Run();  // DELETE_OBJECT
    c.handle = -1, c.obj = nullptr;
}

void Make(uint16_t id, Copy& c) {
    int twin = FindTwin(c);
    if (twin >= 0) {
        c.handle = twin, c.adopted = true;
    } else {
        if (!game::ModelReady(c.model) || !game::PoolRoom("_ZN6CPools14ms_pObjectPoolE", game::kKeepObjects)) return;  // a later frame
        Cmd(0x0107).I(c.model).F(c.pos.x).F(c.pos.y).F(c.pos.z).Out(&c.handle).Run();  // CREATE_OBJECT
        game::ModelNotNeeded(c.model);
        c.adopted = false;
    }
    c.obj = c.handle >= 0 ? GetObject(c.handle) : nullptr;
    if (!c.obj) {
        c.handle = -1;
        return;
    }
    if (!c.adopted) Field<uint8_t>(c.obj, kObjectType) = 6;  // OBJECT_MISSION2: kept out of our saves
    // FREEZE_OBJECT_POSITION: the host's moves move it; one to take up stays loose for the carry
    Cmd(0x0550).I(c.handle).I((c.flags & OBJ_LIFTABLE) && !c.adopted ? 0 : 1).Run();
    ApplyFlags(c);
    ApplyRide(c);
    Place(c, c.pos, c.rot);
    if (c.adopted) LOGI("Mission object %04X (model %d) of the host found here", id, c.model);
    else LOGD("Mission object %04X (model %d) of the host made here", id, c.model);
}

void HandleCreate(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    Copy c;
    c.model = r.U16();
    c.pos = r.Vec();
    c.rot.Read(r);
    c.area = r.I8();
    bool broken = r.U8() != 0;
    c.attached = r.U8() != 0;
    c.scale = r.F32();
    c.flags = r.U8();
    if (!std::isfinite(c.scale) || c.scale <= 0.0f || c.scale > 50.0f) c.scale = 1.0f;
    if (!r.Ok() || from != net::Net().HostId() || net::Net().IsHost() || broken) return;
    if (!std::isfinite(c.pos.x) || !std::isfinite(c.pos.y) || !std::isfinite(c.pos.z)) return;
    if (!ObjectModel(c.model)) {
        LOGW("Mission object %04X has a model %d this game has no object of", id, c.model);
        return;
    }
    if (auto it = g_copies.find(id); it != g_copies.end()) {
        // announced again for another partner whose game started over: ours stays (made again it dropped from our hands)
        if (it->second.model == c.model && Alive(it->second)) return;
        Delete(it->second);
    }
    g_copies[id] = c;
}

void HandleSync(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    Vec3 p = r.Vec();
    WireQuat q;
    q.Read(r);
    bool attached = r.U8() != 0;
    float scale = r.F32();
    uint8_t flags = r.U8();
    int8_t area = r.I8();
    if (!r.Ok() || from != net::Net().HostId() || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return;
    Ride vehicle;
    bool rides = attached && ReadRide(r, vehicle);
    if (!std::isfinite(scale) || scale <= 0.0f || scale > 50.0f) scale = 1.0f;
    auto it = g_copies.find(id);
    if (it == g_copies.end()) return;
    Copy& c = it->second;
    bool ride = c.attached != attached || c.scale != scale || ((c.flags ^ flags) & OBJ_NO_COLLISION);
    c.attached = attached, c.scale = scale, c.flags = flags;
    if (!Alive(c)) {  // not made yet: it comes where the host has it
        c.pos = p, c.rot = q, c.area = area;
        return;
    }
    ApplyFlags(c);
    if (ride) ApplyRide(c);
    if (id == g_holding || id == g_magnet) return;  // in our player's hands or on our magnet: moved here
    bool loose = (flags & OBJ_LOOSE) && !attached && SetIsStatic;
    if (loose && (c.pushed || NowMs() - c.pushedMs < 1500)) return;  // ours to move, or the host lacks our last word yet
    c.pos = p, c.rot = q, c.area = area;
    int host = players::HandleOf(net::Net().HostId());
    if ((flags & OBJ_HELD_HOST) && host >= 0) {  // in the host's hands: on its copy's chest, through the doors with it
        if (!c.held) Cmd(0x069B).I(c.handle).I(host).F(0.0f).F(0.45f).F(0.25f).F(0.0f).F(0.0f).F(0.0f).Run();  // ATTACH_OBJECT_TO_CHAR
        c.held = true;
        c.rides = nullptr;  // on the host's copy's chest instead
        return;
    }
    if (c.held) {
        Cmd(0x0682).I(c.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
        Cmd(0x0550).I(c.handle).I(1).Run();                          // frozen again
        c.held = false;
        ApplyRide(c);
    }
    if (!rides || !RideAlong(id, c, vehicle)) {
        StopRiding(c);
        if (loose) SlideTo(c);
        else Place(c, c.pos, c.rot);
    }
}

// CObject::ObjectDamage(damage, at, direction, by, weapon): a copy is hurt only in the host's game
void (*o_objectDamage)(void*, float, CVector*, CVector*, void*, int) = nullptr;

// the host's object broke: ours breaks the same way (CObject::ObjectDamage: the same shards), one with nothing to smash
// is hidden (the PC's BreakCopy); a broken copy is not made again
void Break(Copy& c, uint8_t weapon) {
    c.broken = true;
    if (!Alive(c)) return;
    CVector at = PosOf(c.obj), dir{0.0f, 0.0f, 1.0f};
    if (o_objectDamage) o_objectDamage(c.obj, 10000.0f, &at, &dir, nullptr, weapon);
    if (Field<uint8_t>(c.obj, kEntityFlags) & 0x81) {  // CEntity: bUsesCollision 1, bIsVisible 0x80
        Cmd(0x0750).I(c.handle).I(0).Run();  // SET_OBJECT_VISIBLE
        Cmd(0x0382).I(c.handle).I(0).Run();  // SET_OBJECT_COLLISION
    }
}

void HandleRemove(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    uint8_t kind = r.U8(), weapon = r.U8();
    if (!r.Ok() || from != net::Net().HostId()) return;
    auto it = g_copies.find(id);
    if (it == g_copies.end()) return;
    if (kind == REMOVE_BROKE) return Break(it->second, weapon);
    if (id == g_magnet) g_magnet = 0;
    Delete(it->second);
    g_copies.erase(it);
}

// the other game's car or person, as this game's copy of it (the PC's OtherGames)
bool OtherGames(void* e) {
    if (!e) return false;
    if (uint16_t id = vehicles::KnownId(e)) return !vehicles::OwnedByUs(id);  // first: CopyOf takes ours with a partner in it
    if (players::CopyOf(e) >= 0) return true;  // a player's copy, or a car one sits in
    if (uint16_t id = peds::NetIdOf(e)) return !peds::OwnedByUs(id);
    return false;
}
void HookObjectDamage(void* obj, float damage, CVector* at, CVector* dir, void* by, int weapon) {
    // our own mission's (story-sender's): another game's hit comes as G_OBJ_DAMAGE, and the replayed shots and rams of
    // its copy here counted it twice (the PC's)
    if (net::Net().Online() && by && ownedHere && ownedHere(obj) && OtherGames(by)) return;
    uint16_t id = 0;
    for (auto& [cid, c] : g_copies)
        if (c.obj == obj && Alive(c)) id = cid;
    if (!id || !net::Net().Online()) return o_objectDamage(obj, damage, at, dir, by, weapon);
    void* me = FindPlayerPed(-1);
    bool byUs = by && me && (by == me || ((Field<uint8_t>(me, 0x585) & 1) && by == Field<void*>(me, 0x708)));
    if (byUs && damage > 0.0f && damage < 10000.0f) {
        Writer w(proto::G_OBJ_DAMAGE);
        w.U16(id);
        w.F32(damage);
        w.U8((uint8_t)weapon);
        net::Net().Send(proto::CH_RELIABLE, w);
    }
}

// ---- photos (G_PHOTO, the PC's Objects.cpp): the host's mission asks whether its people and objects were photographed
// ("Badlands", "Photo Opportunity", "Architectural Espionage"), and our camera marks only their copies here: we tell the
// host which. CWeapon::TakePhotograph marks the people (CPed's second flags at 0x588, bit 18, as the PC's); the objects
// (0x1A4, 0x1000 bIsPhotographed) the game marks in the frames after it (CWeapon::m_nTakePhotoFrames 2): looked at for
// 300 ms. Another player's camera takes no photo here: its own game does.
constexpr int kPedFlags2 = 0x588;
constexpr uint32_t kPedPhotographed = 1u << 18, kObjectPhotographed = 0x1000;
void* (*GetPed)(int) = nullptr;
bool (*o_photo)(void*, void*, CVector*) = nullptr;
uint64_t g_photoUntil = 0;
bool HookPhoto(void* weapon, void* owner, CVector* point) {
    void* me = FindPlayerPed(-1);
    if (owner && owner != me && players::CopyOf(owner) >= 0) return false;
    bool taken = o_photo(weapon, owner, point);
    if (owner == me && net::Net().Online() && !net::Net().IsHost()) g_photoUntil = NowMs() + 300;
    return taken;
}
void SendPhotographed() {
    std::vector<uint16_t> peds, objects;
    for (uint16_t id : peds::OwnedBy(net::Net().HostId())) {
        int h = peds::HandleOf(id);
        void* p = h >= 0 && GetPed ? GetPed(h) : nullptr;
        if (!p || !(Field<uint32_t>(p, kPedFlags2) & kPedPhotographed) || peds.size() >= 100) continue;
        Field<uint32_t>(p, kPedFlags2) &= ~kPedPhotographed;  // told once
        peds.push_back(id);
    }
    for (auto& [id, c] : g_copies)
        if (Alive(c) && (Field<uint32_t>(c.obj, kObjectFlags) & kObjectPhotographed) && objects.size() < 100) {
            Field<uint32_t>(c.obj, kObjectFlags) &= ~kObjectPhotographed;
            objects.push_back(id);
        }
    if (peds.empty() && objects.empty()) return;
    Writer w(proto::G_PHOTO);
    w.U8((uint8_t)peds.size());
    for (uint16_t id : peds) w.U16(id);
    w.U8((uint8_t)objects.size());
    for (uint16_t id : objects) w.U16(id);
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI("Our photo holds %d of the host's people and %d of its objects", (int)peds.size(), (int)objects.size());
}

}  // namespace

void Install() {
    GetObject = game::Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetVehicleRef = game::Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    UpdateRwMatrix = game::Fn<void (*)(void*)>("_ZN7CEntity14UpdateRwMatrixEv");
    UpdateRwFrame = game::Fn<void (*)(void*)>("_ZN7CEntity13UpdateRwFrameEv");
    WorldRemove = game::Fn<void (*)(void*)>("_ZN6CWorld6RemoveEP7CEntity");
    WorldAdd = game::Fn<void (*)(void*)>("_ZN6CWorld3AddEP7CEntity");
    SetIsStatic = game::Fn<void (*)(void*, bool)>("_ZN7CObject11SetIsStaticEb");
    FindActiveTask = game::Fn<void* (*)(void*, int)>("_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    g_modelInfos = (void**)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    g_players = (uint8_t*)game::Addr("_ZN6CWorld7PlayersE");
    if (!GetObject || !UpdateRwMatrix || !UpdateRwFrame) return;
    game::Hook("_ZN7CObject12ObjectDamageEfP7CVectorS1_P7CEntity11eWeaponType", (void*)HookObjectDamage, (void**)&o_objectDamage);
    auto& session = net::Net();
    session.SetHandler(proto::G_OBJ_CREATE, HandleCreate);
    session.SetHandler(proto::G_OBJ_SYNC, HandleSync);
    session.SetHandler(proto::G_OBJ_REMOVE, HandleRemove);
    session.SetHandler(proto::G_OBJ_HOLD, HandleHold);
    game::Hook("_ZN7CWeapon14TakePhotographEP7CEntityP7CVector", (void*)HookPhoto, (void**)&o_photo);
}

void Update() {
    if (!FindPlayerPed || !FindPlayerPed(-1)) return;
    if (g_photoUntil) {
        if (net::Net().Online()) SendPhotographed();
        if (NowMs() > g_photoUntil) g_photoUntil = 0;
    }
    if (!net::Net().Online()) return;
    PartnerMagnet();
    if (g_copies.empty()) return;
    for (auto& [id, c] : g_copies) {
        if (c.handle >= 0 && !Alive(c)) {  // the game took it: made again
            c.handle = -1, c.obj = nullptr, c.held = false, c.rides = nullptr;
            c.unfrozen = c.pushed = false, c.slideMs = 0;
        }
        if (c.handle < 0 && !c.broken) Make(id, c);
    }
    WatchHold();
    PushLoose();  // before Slide, which lays it still: a hit of our car in this frame would go unseen
    Slide();
}

// The world goes: the copies of the host's objects with it (the PC's OnGameStarted); the host's announce them again
void OnWorldGone() {
    g_copies.clear();
    g_holding = g_magnet = 0;
    g_magnetObj = -1;
    g_hintShown = g_putDownSent = g_magnetPressed = false;
}

void Clear() {
    if (FindPlayerPed && FindPlayerPed(-1)) {
        TakeDownMagnet();
        for (auto& [id, c] : g_copies) Delete(c);
    }
    g_copies.clear();
    g_holding = g_magnet = 0;
    g_magnetObj = -1;
    g_hintShown = g_putDownSent = g_magnetPressed = false;
}

void OnPeerResync(uint8_t id) {  // the host's game started over: the objects of its old world are gone
    if (!net::Net().IsHost() && id == net::Net().HostId()) Clear();
}

bool MagnetShown() { return g_magnetObj >= 0 && !net::Net().IsHost() && TableToy(OurToy()); }
void Magnet() { g_magnetPressed = true; }

bool IsCopy(void* object) {
    for (auto& [id, c] : g_copies)
        if (object && c.obj == object && Alive(c)) return true;
    return false;
}

int HandleOf(uint16_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && Alive(it->second) ? it->second.handle : -1;
}

}  // namespace coop::missionobjects

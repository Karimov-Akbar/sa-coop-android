#include "entities/vehicle/Vehicles.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Quat.h"
#include "entities/vehicle/StateAge.h"
#include "shared/game/Game.h"
#include "shared/game/Ropes.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"

namespace coop::vehicles {

void (*onResync)(uint8_t from) = nullptr;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;
using namespace proto;

// fields of the mobile CVehicle (aml-psdk 2.10 compiled for arm64; 2.11.311's CVehicle::SetDriver stores 0x5A0 and tests
// bit 7 of 0x568, 22.11.2026). CEntity: model 0x32, area 0x4B, type and status 0x5A (status in the upper five bits).
constexpr int kMatrix = 0x18, kModel = 0x32, kArea = 0x4B, kTypeStatus = 0x5A, kMoveSpeed = 0x68, kTurnSpeed = 0x74;
// +0: bIsLocked 8, bEngineOn 0x10, bIsHandbrakeOn 0x20, bLightsOn 0x40; +2: bHasBeenOwnedByPlayer 2; +5: bSirenOrAlarm 0x80
constexpr int kFlags = 0x568;
constexpr int kColors = 0x574, kExtras = 0x578, kDriver = 0x5A0;
constexpr int kSteer = 0x600, kGas = 0x608, kBrake = 0x60C, kCreatedBy = 0x610, kHealth = 0x634, kDoorLock = 0x684;
constexpr int kHorn = 0x6A4;
constexpr int kPedVehicle = 0x708, kPedFlags1 = 0x585;  // CPed::m_pVehicle, bInVehicle (bit 0)
constexpr int kAttachedTo = 0x150;                    // CPhysical::m_pAttachedTo
constexpr int STATUS_PHYSICS = 3, STATUS_WRECKED = 5, CREATED_RANDOM = 1, CREATED_MISSION = 2, CREATED_PARKED = 3;
constexpr int kPedType = 0x720;  // CPed::m_nPedType (CPlayerPed::GetPadFromPlayer): 0 and 1 the players
constexpr int kSubclass = 0x738, SUBCLASS_TRAIN = 6;
// The look of a car (G_VEH_STATUS, the PC's VehicleLook): CAutomobile's damage manager at 0x758 (CAutomobile::Fix resets
// it there), its 20 bytes after its first float as the PC sends them; a bike's two tyres at 0x84C (CBike::BurstTyre)
constexpr int kDamageManager = 0x758, kBikeTyres = 0x84C, SUBCLASS_BIKE = 9;
// The parts a driver moves (the PC's VehicleState::Capture and ApplyParts): nozzles, hoists and forks
// (CAutomobile::m_wMiscComponentAngle 0xA88: GetMovingCollisionOffset), a plane's gear and throttle (CPlane 0xC0C: SetGearUp,
// SetGearDown; 0xBD4: ProcessControlInputs), a tank's or a fire truck's turret (0xB80, 0xB84: TankControl), a bike's lean
// (CRideAnimData at 0x830, CBike::GetRideAnimData: LeanAngle +8, DesiredLeanAngle +0xC, LeanFwd +0x10) and a BMX rider's
// taps on the pedals (CBmx 0xA1C, the PC's 0x818: its fields from 0xA18, CBmx::CBmx), a helicopter's searchlight (CHeli:
// its target 0xC34, power 0xC40, on 0xC59: ProcessControl), the tow (CVehicle::m_pTowingVehicle 0x638 and
// m_pVehicleBeingTowed 0x640: CAutomobile::SetTowLink). The subclasses are the PC's eVehicleType.
constexpr int kMisc = 0xA88, kGear = 0xC0C, kPlaneThrottle = 0xBD4, kTurretYaw = 0xB80, kTurretPitch = 0xB84, kRide = 0x830,
              kBmxTaps = 0xA1C, kLightTarget = 0xC34, kLightPower = 0xC40, kLightOn = 0xC59, kTowedBy = 0x638, kTowing = 0x640;
constexpr int SUBCLASS_HELI = 3, SUBCLASS_PLANE = 4, SUBCLASS_BMX = 10, SUBCLASS_TRAILER = 11;
// The mod shop's parts as the game keeps them (CVehicle::m_anUpgrades, the PC's 0x43A): 15 model numbers in the order
// they went on, -1 for none (CVehicle::SetupUpgradesAfterLoad and RemoveVehicleUpgrade walk 0x57A-0x596, REA). The
// handling's flags (m_nHandlingFlagsIntValue 0x4B8, bNosInst 0x80000: CAutomobile::NitrousControl sets it, its
// ProcessControl tests it at 0x6A7FD4) and the nitro's timer (CAutomobile 0xAC0, the PC's 0x8A4: below 0 while it burns).
// CAutomobile, the monster truck and the quad are subclasses 0-2.
constexpr int kUpgrades = 0x57A, kHandlingFlags = 0x4B8, kNitroTimer = 0xAC0, SUBCLASS_QUAD = 2;
constexpr uint32_t NOS_INST = 0x80000;
bool Turret(int model) { return model == 432 || model == 601 || model == 407; }  // Rhino, SWAT, fire truck
bool HasDamageManager(void* v) {  // CAutomobile and its kinds: car, monster truck, quad, helicopter, plane, trailer
    int t = Field<int32_t>(v, kSubclass);
    return t == 0 || t == 1 || t == 2 || t == 3 || t == 4 || t == 11;
}
struct Look {
    uint8_t colors[4] = {};
    int16_t upgrades[15];
    int8_t paintjob = -1;
    uint8_t damage[20] = {};
    uint8_t tyres[2] = {};
    uint8_t lock = 0;
    Look() {
        for (int16_t& u : upgrades) u = -1;
    }
    bool operator==(const Look& o) const {
        return !memcmp(colors, o.colors, 4) && !memcmp(upgrades, o.upgrades, sizeof upgrades) && paintjob == o.paintjob &&
               !memcmp(damage, o.damage, sizeof damage) && !memcmp(tyres, o.tyres, 2) && lock == o.lock;
    }
};
// copies within this of our player (the PC: 170 m; the phone draws less far and has a smaller pool), dropped beyond the
// second; ours go out to the others within the first of another player and are let go beyond the second
constexpr float kTrafficIn = 120.0f, kTrafficOut = 160.0f;
// an aircraft is seen from much farther: a police helicopter over the other player, 60-100 m up, came and went for a
// player a little way off (the PC's kAirIn, 26.10)
constexpr float kAirIn = 350.0f, kAirOut = 420.0f;
bool AircraftModel(int model) {
    static const int kAir[] = {417, 425, 447, 469, 487, 488, 497, 548, 563, 460, 476, 511, 512, 513, 519, 520, 553, 577, 592, 593};
    for (int m : kAir)
        if (m == model) return true;
    return false;
}
constexpr uint64_t kRiddenMs = 3000;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
int (*GetVehicleRef)(void*) = nullptr;
int (*GetPedRef)(void*) = nullptr;
void (*UpdateRwMatrix)(void*) = nullptr;
void (*UpdateRwFrame)(void*) = nullptr;
void (*g_steerAI)(void*) = nullptr;

struct NetVehicle {
    uint16_t netId = 0, model = 0;
    uint8_t owner = 0;
    void* veh = nullptr;
    int handle = -1;
    bool createdByUs = false;  // a copy CREATE_CAR made here: it goes with its record
    bool gaveWay = false;      // ours, cleared off its spot by a copy's CREATE_CAR (CreateMirror): nobody keeps it
    bool script = false;       // a script's car in its owner's game: shown wherever it is (a mission's blips go by it)
    WireVehicleState state;
    bool hasState = false, exploded = false;
    Look look, lookShown;  // a copy: its owner's look and the one put on here; ours: the one sent
    bool hasLook = false, lookOn = false;
    uint64_t lookMs = 0;
    uint32_t lastTime = 0;
    uint64_t recvMs = 0, sentMs = 0;
    stateage::Clock clock;  // a copy: its owner's clock against ours (the age of its states, ApplyMirror)
    uint64_t handedUntil = 0;  // its owner gave it to a third game: that one announces it in a moment
    bool heldHere = false;     // a script of this game held it when it became a copy here
    bool noCollision = false;  // a copy: its owner's has its collision off (its change alone is put on here)
    bool apart = false;        // a copy not here for our player's school or mod shop (SetApart)
    uint64_t bumpMs = 0, groundCheckMs = 0;  // a copy: our car's last touch; its ground's last look
    bool groundless = false;                 // a copy where this game has no ground: it stands where its owner has it
    bool nosForced = false;  // a copy: given nitro (bNosInst) here only while its owner's burns, no bottle in it
};

std::map<uint16_t, NetVehicle> g_byId;
std::map<void*, uint16_t> g_byPtr;
std::map<uint16_t, WireVehicleSpawn> g_pending;  // announced, not made here yet: far, or its model is on the way
std::map<uint16_t, uint64_t> g_ridden;           // the last state of a player riding in it
std::map<uint16_t, uint8_t> g_hitBy;             // our car: the player whose hit reached it last
uint16_t g_nextId = 1;
uint64_t g_lastFrameMs = 0;

uint8_t MyId() { return net::Net().MyId(); }
bool IsMirror(const NetVehicle& nv) { return nv.owner != MyId(); }

NetVehicle* Find(uint16_t id) {
    auto it = g_byId.find(id);
    return it == g_byId.end() ? nullptr : &it->second;
}

uint8_t* Mat(void* e) { return Field<uint8_t*>(e, kMatrix); }
CVector Pos(void* e) { return Mat(e) ? *(CVector*)(Mat(e) + 0x30) : Field<CVector>(e, 0x08); }
float Dist2D(const CVector& a, const Vec3& b) { return std::hypot(a.x - b.x, a.y - b.y); }
int Status(void* v) { return Field<uint8_t>(v, kTypeStatus) >> 3; }
bool HasNitroBottle(void* v) {
    for (int slot = 0; slot < 15; ++slot)
        if (int16_t m = Field<int16_t>(v, kUpgrades + 2 * slot); m >= 1008 && m <= 1010) return true;  // nto_b_l, _s, _tw
    return false;
}
float OthersDistance(void* v) {
    CVector p = Pos(v);
    return players::OthersDistance(p.x, p.y, p.z, game::TrueArea(v));
}
float InRange(void* v) { return AircraftModel(Field<int16_t>(v, kModel)) ? kAirIn : kTrafficIn; }
float OutRange(void* v) { return AircraftModel(Field<int16_t>(v, kModel)) ? kAirOut : kTrafficOut; }
bool Empty(void* v) {
    if (Field<void*>(v, kDriver)) return false;
    for (int i = 0; i < 8; ++i)
        if (Field<void*>(v, 0x5A8 + i * 8)) return false;  // CVehicle::m_apPassengers
    return true;
}
void SetStatus(void* v, int s) {
    auto& b = Field<uint8_t>(v, kTypeStatus);
    b = (uint8_t)((b & 7) | (s << 3));
}

Axes GetAxes(void* v) {
    uint8_t* m = Mat(v);
    return {*(CVector*)m, *(CVector*)(m + 0x10), *(CVector*)(m + 0x20)};
}

void SetAxes(void* v, const Axes& a) {
    uint8_t* m = Mat(v);
    *(CVector*)m = a.right, *(CVector*)(m + 0x10) = a.forward, *(CVector*)(m + 0x20) = a.up;
}

void SetMatrix(void* v, const Vec3& pos, const WireQuat& q) {
    if (!Mat(v)) return;
    SetAxes(v, ToAxes(q));
    *(CVector*)(Mat(v) + 0x30) = {pos.x, pos.y, pos.z};
    UpdateRwMatrix(v);
    UpdateRwFrame(v);
}

bool Alive(const NetVehicle& nv) {
    return nv.veh && nv.handle >= 0 && GetVehicle(nv.handle) == nv.veh && Field<int16_t>(nv.veh, kModel) == nv.model;
}

// A script of this game holds the car (the PC's ScriptHolds): its mission's list (CTheScripts::MissionCleanUp, 75 x {u8
// type, i32 handle}, 1 a car, as the PC's: CMissionCleanup::AddEntityToList and Process) or the car STORE_CAR_CHAR_IS_IN
// stored (CTheScripts::StoreVehicleIndex)
const uint8_t* g_cleanup = nullptr;
const int32_t* g_storedCar = nullptr;
bool ScriptHolds(void* v) {
    int h = GetVehicleRef(v);
    if (g_storedCar && h == *g_storedCar) return true;
    for (int i = 0; g_cleanup && i < 75; ++i)
        if (g_cleanup[i * 8] == 1 && *(const int32_t*)(g_cleanup + i * 8 + 4) == h) return true;
    return false;
}

bool OurPlayerIn(void* v) {
    void* me = FindPlayerPed(-1);
    return me && (Field<uint8_t>(me, kPedFlags1) & 1) && Field<void*>(me, kPedVehicle) == v;
}

bool RiddenNow(uint16_t id) {
    auto it = g_ridden.find(id);
    return it != g_ridden.end() && NowMs() - it->second < kRiddenMs;
}

void SetProofs(int handle, bool on) {
    int p = on ? 1 : 0;
    Cmd(0x02AC).I(handle).I(p).I(p).I(p).I(p).I(p).Run();  // SET_CAR_PROOFS: a copy's damage is its owner's business
}

WireVehicleSpawn SpawnOf(const NetVehicle& nv) {
    void* v = nv.veh;
    WireVehicleSpawn sp;
    sp.netId = nv.netId, sp.model = nv.model, sp.owner = nv.owner;
    CVector p = Pos(v);
    sp.pos = {p.x, p.y, p.z};
    sp.rot = FromAxes(GetAxes(v));
    memcpy(sp.colors, (uint8_t*)v + kColors, 4);
    sp.health = Field<float>(v, kHealth);
    sp.area = game::TrueArea(v);
    sp.lockState = (uint8_t)Field<int32_t>(v, kDoorLock);
    // a copy made here is a mission's car by CREATE_CAR: a script's car only if its owner's was (the PC's)
    sp.script = nv.createdByUs ? nv.script : Field<uint8_t>(v, kCreatedBy) == CREATED_MISSION;
    sp.owned = (Field<uint8_t>(v, kFlags + 2) & 2) != 0;
    sp.extras[0] = Field<int8_t>(v, kExtras), sp.extras[1] = Field<int8_t>(v, kExtras + 1);
    return sp;
}

void Announce(NetVehicle& nv) {
    Writer w(G_VEH_CREATE);
    SpawnOf(nv).Write(w);
    net::Net().Send(CH_RELIABLE, w);
    nv.hasLook = false, nv.lookMs = 0;  // its look follows with the next state
}

void SendRemove(uint16_t id, bool gaveWay = false) {
    Writer w(G_VEH_REMOVE);
    w.U16(id);
    w.U8(gaveWay ? 1 : 0);
    net::Net().Send(CH_RELIABLE, w);
}

// The vehicle pool's band between the game's own reserve (CCarCtrl::RemoveCarsIfThePoolGetsFull) and ours held a copy
// back for good (a mission's cars among the last announced): it takes the place of our own empty random car the other
// game has no copy of, out of view, the farthest (the PC's FreeRandomCar). CVehicle::m_nNumPassengers 0x5E8
// (CVehicle::AddPassenger of this build).
bool FreeRandomCar(void* me) {
    static auto onScreen = game::Fn<bool (*)(void*)>("_ZN7CEntity13GetIsOnScreenEv");
    if (!onScreen || !GetVehicle) return false;
    CVector mine = Pos(me);
    void* far = nullptr;
    int farHandle = -1;
    float farD = 0.0f;
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = GetVehicle(h);
        if (!v || Field<uint8_t>(v, kCreatedBy) != CREATED_RANDOM || Field<void*>(v, kDriver) || Field<uint8_t>(v, 0x5E8) ||
            g_byPtr.count(v) || Field<int32_t>(v, kSubclass) == SUBCLASS_TRAIN || onScreen(v))
            continue;
        CVector at = Pos(v);
        if (float d = std::hypot(at.x - mine.x, at.y - mine.y, at.z - mine.z); d > farD) farD = d, far = v, farHandle = h;
    }
    if (!far) return false;
    LOGD("Vehicle pool full: our empty car %.0f m away makes room for a copy", farD);
    Cmd(0x00A6).I(farHandle).Run();  // DELETE_CAR
    return true;
}

bool CreateMirror(const WireVehicleSpawn& sp) {
    if (g_byId.count(sp.netId)) return true;
    void* me = FindPlayerPed(-1);
    if (!me) return false;
    if (!RiddenNow(sp.netId) && !sp.script && Dist2D(Pos(me), sp.pos) > (AircraftModel(sp.model) ? kAirIn : kTrafficIn)) return false;
    if (!game::ModelReady(sp.model)) return false;  // tried again next frame (not REQUEST_MODEL: Streaming.h)
    if (!game::PoolRoom("_ZN6CPools15ms_pVehiclePoolE", game::kKeepVehicles) && !FreeRandomCar(me)) return false;
    // CREATE_CAR clears the copy's spot of this game's own cars (ClearSpaceForMissionEntity). One of ours it clears gave
    // way to the copy and no other game keeps it (G_VEH_REMOVE's byte): two games had their own cars on the same spots of
    // a car park, each one's copy cleared the other's, and every game around kept the cleared ones and announced them
    // again, a hundred cars in 15 s with four players (the PC's 08.11)
    std::vector<uint16_t> ours;
    for (auto& [id, nv] : g_byId)
        if (!IsMirror(nv) && Alive(nv)) ours.push_back(id);
    // its owner's components (a Picador's surfboard, a convertible's roof up or down): picked as its clump is made, at
    // random unless asked for (CVehicleModelInfo::ms_compsToUse, -2 at random): they differed between the games (the
    // PC's, 27.10)
    static auto* comps = (int8_t*)game::Addr("_ZN17CVehicleModelInfo13ms_compsToUseE");
    if (comps)
        for (int i = 0; i < 2; ++i) comps[i] = sp.extras[i] >= -1 && sp.extras[i] <= 5 ? sp.extras[i] : -2;
    int handle = -1;
    Cmd(0x00A5).I(sp.model).F(sp.pos.x).F(sp.pos.y).F(sp.pos.z).Out(&handle).Run();  // CREATE_CAR
    if (comps) comps[0] = comps[1] = -2;  // a model with no components takes none: not left for the next car
    for (uint16_t id : ours)
        if (NetVehicle* nv = Find(id); nv && !Alive(*nv)) nv->gaveWay = true;
    game::ModelNotNeeded(sp.model);
    void* v = handle >= 0 ? GetVehicle(handle) : nullptr;
    if (!v) return false;
    SetMatrix(v, sp.pos, sp.rot);
    memcpy((uint8_t*)v + kColors, sp.colors, 4);
    Field<float>(v, kHealth) = sp.health;
    Field<int8_t>(v, kArea) = sp.area;
    // a random car locked there does not lock our player out; a mission's locked car stays shut (the PC's rule)
    Field<int32_t>(v, kDoorLock) = sp.lockState == 2 && !sp.script ? 1 : sp.lockState;
    if (!sp.script) {
        Field<uint8_t>(v, kFlags) &= ~8u;  // bIsLocked of CREATE_CAR: a tow truck hooks it as any car
        if (!sp.owned) Field<uint8_t>(v, kFlags + 2) &= ~2u;  // its theft is a crime here as there (#92 of the PC)
    }
    SetProofs(handle, true);
    NetVehicle& nv = g_byId[sp.netId];
    nv.netId = sp.netId, nv.model = sp.model, nv.owner = sp.owner;
    nv.veh = v, nv.handle = handle, nv.createdByUs = true, nv.script = sp.script;
    g_byPtr[v] = sp.netId;
    LOGI("Vehicle %04X (model %d) created for player %d", sp.netId, sp.model, sp.owner);
    return true;
}

void (*SetCreatedBy)(void*, int, bool) = nullptr;  // CVehicle::SetVehicleCreatedBy: false counts it anew (CCarCtrl::UpdateCarCount)

// Both players at one school: each game's script puts its lesson's car on one spot, and the copy of the other game's stood
// inside it: the two threw each other about, burnt or blew up, or the lesson failed. While our player is at a school (our
// game's DSKOOL, BSKOOL, BOAT, DESERT5) a car the other game's script holds is not here: not drawn and touched by nothing
// (with no collision it has no gravity either: the states carry it). Two players who drove into a mod shop together: each
// game moves its own car to the one spot of the shop's room (CARMOD1-3, an interior's area), and the copy of the other's
// stood inside ours; while our player drives in that room (our CARMOD script on, our car inside), a car of the other game
// within 12 m in it is not here either. The PC's SetApart and InShopWithUs (CEntity's flags 0x28: bUsesCollision 1,
// bIsVisible 0x80; CRunningScript: the next 0, the name 0x10).
bool OurScript(std::initializer_list<const char*> names) {
    static auto* active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    for (void* s = active ? *active : nullptr; s; s = Field<void*>(s, 0x00))
        for (const char* n : names)
            if (!strncasecmp((const char*)s + 0x10, n, 8)) return true;
    return false;
}
bool InShopWithUs(void* v, void* me, bool shop) {
    void* ours = shop && (Field<uint8_t>(me, kPedFlags1) & 1) ? Field<void*>(me, kPedVehicle) : nullptr;
    if (!ours || ours == v || Field<void*>(ours, kDriver) != me || Field<int8_t>(ours, kArea) == 0) return false;
    CVector a = Pos(v), b = Pos(ours);
    return Field<int8_t>(v, kArea) == Field<int8_t>(ours, kArea) &&
           (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z) < 12.0f * 12.0f;
}
void SetApart(NetVehicle& nv, bool on) {
    if (on == nv.apart || !nv.veh) return;
    nv.apart = on;
    uint8_t& flags = Field<uint8_t>(nv.veh, 0x28);
    if (on) flags &= (uint8_t)~0x81u;
    else flags |= nv.noCollision ? 0x80u : 0x81u;
    LOGI("Vehicle %04X (model %d) of another game: %s", nv.netId, nv.model, on ? "not here (our school or mod shop)" : "back");
}

void TakeOver(NetVehicle& nv) {
    SetApart(nv, false);  // ours now: here again
    nv.owner = MyId();
    nv.hasState = false;
    SetProofs(nv.handle, false);
    // a copy made by CREATE_CAR stayed a mission's car in our game for good once ours: left far away, it never went (the
    // PC's Release); a script's car of the other game stays one, dropping it would drop it in the middle of its mission
    if (nv.createdByUs && !nv.script && SetCreatedBy && Field<uint8_t>(nv.veh, kCreatedBy) == CREATED_MISSION && !ScriptHolds(nv.veh))
        SetCreatedBy(nv.veh, CREATED_RANDOM, false);
    Writer w(G_VEH_OWNER);
    w.U16(nv.netId);
    w.U8(nv.owner);
    net::Net().Send(CH_RELIABLE, w);
    LOGI("Took ownership of vehicle %04X", nv.netId);
}

// del: a copy made here goes from the game too; with our player inside it stays, ours from now on
void Forget(uint16_t id, bool del) {
    NetVehicle* nv = Find(id);
    if (!nv) return;
    if (del && nv->createdByUs && Alive(*nv)) {
        if (OurPlayerIn(nv->veh)) {
            TakeOver(*nv);
            Announce(*nv);
            return;
        }
        Cmd(0x00A6).I(nv->handle).Run();  // DELETE_CAR
    }
    g_byPtr.erase(nv->veh);
    g_byId.erase(id);
}

// CVehicle::SetTowLink(tractor, placeMeOnRoadProperly) of its kind: a car's and its kinds' (0-4), a trailer's
bool (*CarTowLink)(void*, void*, bool) = nullptr;
bool (*TrailerTowLink)(void*, void*, bool) = nullptr;
bool HookTo(void* v, void* tower) {
    int type = Field<int32_t>(v, kSubclass);
    auto link = type == SUBCLASS_TRAILER ? TrailerTowLink : type >= 0 && type <= SUBCLASS_PLANE ? CarTowLink : nullptr;
    return link && link(v, tower, false);
}

bool PlayerInside(void* v);

void ApplyMirror(NetVehicle& nv, float dt) {
    if (!nv.hasState) return;
    void* v = nv.veh;
    const WireVehicleState& st = nv.state;
    if (Status(v) == STATUS_WRECKED) return;
    if (st.flags & WireVehicleState::F_WRECKED) {  // it blew up in its owner's game
        if (!nv.exploded) {
            nv.exploded = true;
            SetProofs(nv.handle, false);
            Cmd(0x020B).I(nv.handle).Run();  // EXPLODE_CAR
        }
        return;
    }
    // "Robbing Uncle Sam" loads its van through a hollow object, the van's collision off and the van frozen (FAKE_MULE_COL):
    // a solid copy pushed the object's copy away (the PC's 04.11)
    if (bool off = (st.flags & WireVehicleState::F_NO_COLLISION) != 0; off != nv.noCollision) {
        nv.noCollision = off;
        Field<uint8_t>(v, 0x28) = off ? Field<uint8_t>(v, 0x28) & ~1u : Field<uint8_t>(v, 0x28) | 1u;  // CEntity::bUsesCollision
    }
    void* me = FindPlayerPed(-1);
    // towed in its owner's game: hooked here to the copy of its tower too (a tow truck or a tractor hooks a car only by its
    // driver's pad, CAutomobile::TowTruckControl); a towed one keeps STATUS_IS_TOWED, any other breaks the link
    void* tower = nullptr;
    if (st.extras & WireVehicleState::X_TOW)
        if (NetVehicle* tn = Find(st.tower); tn && tn->veh != v && Alive(*tn)) tower = tn->veh;
    if (tower && !Field<void*>(v, kTowedBy) && !Field<void*>(tower, kTowing) && HookTo(v, tower))
        LOGD("Vehicle %04X hooked to %04X here", nv.netId, st.tower);
    // no pad of this game drives a copy (with our player in the driver's seat it is ours already, TakeOwnership); a
    // trailer keeps its own status (an abandoned one looks for a cab to hitch, CTrailer::ScanForTowLink)
    int type = Field<int32_t>(v, kSubclass);
    if ((!me || Field<void*>(v, kDriver) != me) && !tower && type != SUBCLASS_TRAILER) SetStatus(v, STATUS_PHYSICS);
    uint64_t now = NowMs();
    // Struck by our player's car: driven to its owner's place each frame, the copy stood like a wall in the car's way and
    // stopped it, its owner's game learning of the hit only from its copy of our car (the PC's 27.10). For a moment after
    // a touch it goes by the hit here as a car of this game would, then eases back to where its owner has it.
    static auto collided = game::Fn<bool (*)(void*, void*)>("_ZN9CPhysical18GetHasCollidedWithEP7CEntity");
    void* mine = me && (Field<uint8_t>(me, 0x585) & 1) ? Field<void*>(me, 0x708) : nullptr;  // bInVehicle, m_pVehicle
    if (mine && mine != v && Field<void*>(mine, kDriver) == me && collided && !PlayerInside(v) && type != SUBCLASS_HELI &&
        type != SUBCLASS_PLANE && (collided(v, mine) || collided(mine, v)))
        nv.bumpMs = now;
    uint64_t sinceBump = now - nv.bumpMs;
    // Our player rides in it: its camera is on this copy, and the age counted from each state's arrival shook the copy
    // with every state that came late (the PC's #84). The age by the state's own clock there (StateAge.h); every other
    // copy as before.
    float age = mine == v ? stateage::Age(nv.clock, st.time, now, 0.3f) : std::min(0.3f, (float)(now - nv.recvMs) / 1000.0f);
    Vec3 target{st.pos.x + st.vel.x * age, st.pos.y + st.vel.y * age, st.pos.z + st.vel.z * age};
    WireQuat targetRot = Turned(st.rot, st.turn, age);
    CVector cur = Pos(v);
    Vec3 err{target.x - cur.x, target.y - cur.y, target.z - cur.z};
    float dist = std::sqrt(err.x * err.x + err.y * err.y + err.z * err.z);
    float speed = std::sqrt(st.vel.x * st.vel.x + st.vel.y * st.vel.y + st.vel.z * st.vel.z);
    auto& move = Field<CVector>(v, kMoveSpeed);
    auto& turn = Field<CVector>(v, kTurnSpeed);
    // no ground under it in this game (its collision is not loaded here): physics would drop it through the map, so it
    // stands exactly where its owner has it (the PC's)
    static auto groundZ = game::Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    if (groundZ && now - nv.groundCheckMs > 250) {
        nv.groundCheckMs = now;
        bool found = false;
        groundZ(target.x, target.y, target.z + 2.0f, &found, nullptr);
        nv.groundless = !found;
    }
    if (Field<uint32_t>(v, game::ropes::PHYSICAL_FLAGS) & game::ropes::CARRIED_BY_ROPE) {
        // on the magnet of our player's helicopter (the PC's #202): its hook carries the copy as it flies, and its own
        // game hangs the car on that game's rope of our helicopter
    } else if (nv.groundless) {
        SetMatrix(v, target, targetRot);
        move = CVector{};
        turn = CVector{};
    } else if (dist > 10.0f) {
        SetMatrix(v, target, targetRot);
        move = {st.vel.x / 50.0f, st.vel.y / 50.0f, st.vel.z / 50.0f};
        turn = {st.turn.x / 50.0f, st.turn.y / 50.0f, st.turn.z / 50.0f};
    } else if (sinceBump < 600) {
        // the hit's own motion, this game's physics
    } else if (speed >= 0.05f || dist >= 0.15f) {
        // the owner's speed and a pull towards its place, converging in a quarter of a second (the PC's ApplyMirror);
        // back from a hit slowly
        bool easing = sinceBump < 2000;
        float pull = easing ? 1.5f : 4.0f;
        move = {(st.vel.x + err.x * pull) / 50.0f, (st.vel.y + err.y * pull) / 50.0f, (st.vel.z + err.z * pull) / 50.0f};
        turn = {st.turn.x / 50.0f, st.turn.y / 50.0f, st.turn.z / 50.0f};
        SetAxes(v, ToAxes(Slerp(FromAxes(GetAxes(v)), targetRot, std::min(1.0f, dt * (easing ? 3.0f : 12.0f)))));
        UpdateRwMatrix(v);
    }
    // Under 250 health a car burns and blows up 5 s later by its own timer: the copy went up apart from its owner's car
    // (often still driving) and stayed a wreck (the PC's). It burns and smokes here as there and blows up with it
    // (F_WRECKED): its timer stays under 5000 ms. CAutomobile's at 0xB00 (ProcessCarOnFireAndExplode), CBike's at 0x9AC
    // (CBike::ProcessControl), both read off 2.11.311's code (REA).
    if (type == SUBCLASS_BIKE || type == SUBCLASS_BMX) Field<float>(v, 0x9AC) = std::min(Field<float>(v, 0x9AC), 4000.0f);
    else if (type != 5 && type != SUBCLASS_TRAIN) Field<float>(v, 0xB00) = std::min(Field<float>(v, 0xB00), 4000.0f);  // 5: a boat
    Field<float>(v, kSteer) = st.steer;
    Field<float>(v, kGas) = st.gas;
    Field<float>(v, kBrake) = st.brake;
    Field<float>(v, kHealth) = st.health;
    // its nitro burns in its owner's game: NitrousControl (H_nitrous shows the flames) runs only for a car with nitro in it
    // (bNosInst), and a copy may have no bottle (its look still on the way, or a game that sends none): it has the flag
    // meanwhile (the PC's, 09.12)
    if (type <= SUBCLASS_QUAD) {
        uint32_t& handling = Field<uint32_t>(v, kHandlingFlags);
        bool burns = (st.extras & WireVehicleState::X_NITRO) != 0;
        if (burns && !(handling & NOS_INST)) {
            handling |= NOS_INST;
            nv.nosForced = true;
        } else if (!burns && nv.nosForced) {
            nv.nosForced = false;
            if (!HasNitroBottle(v)) handling &= ~NOS_INST;  // CAutomobile::ProcessControl puts its flames out then
        }
    }
    auto& f0 = Field<uint8_t>(v, kFlags);
    auto& f5 = Field<uint8_t>(v, kFlags + 5);
    f0 = (uint8_t)((f0 & ~0x10u) | ((st.flags & WireVehicleState::F_ENGINE) ? 0x10u : 0u));
    f5 = (uint8_t)((f5 & ~0x80u) | ((st.flags & WireVehicleState::F_SIREN) ? 0x80u : 0u));
    // The horn sounds while its counter is up only in the player's own car (STATUS_PLAYER); any other car plays a random
    // pattern of its table (CAEVehicleAudioEntity::GetHornState, read off 2.11.311's code: row 0x6A8, step 44 - counter).
    // A copy honks while its owner's horn does, as the owner hears it (the PC's HookGetHornState): row 2 holds its sound
    // from step 25 to 41, counter 14 is step 30.
    // A car alarm keeps its time in the horn counter (CVehicle::m_nAlarmState 0x59C, 0 or -1 when none): left alone then.
    if (int16_t alarm = Field<int16_t>(v, 0x59C); alarm == 0 || alarm == -1) {
        if (st.flags & WireVehicleState::F_HORN) Field<uint32_t>(v, kHorn) = 14, Field<uint8_t>(v, kHorn + 4) = 2;
        else if (Field<uint32_t>(v, kHorn) <= 14) Field<uint32_t>(v, kHorn) = 0;  // ours (the game may count it down meanwhile)
    }
    // the handbrake on the move only from a player at the wheel: a traffic driver's late one locked a copy's wheels
    bool still = speed < 1.0f;
    bool handbrake = (st.flags & WireVehicleState::F_HANDBRAKE) && (still || RiddenNow(nv.netId));
    f0 = (uint8_t)((f0 & ~0x20u) | (handbrake ? 0x20u : 0u));
}

// Hydraulics of a car another player drives (the PC's ApplyHydraulics): its game keeps the wheel heights only while it
// computes them from the right stick, so they are computed here from that stick the same way (all up while the jump is
// held). The copy (STATUS_PHYSICS, a mission's car here) takes them from CVehicle::m_aSpecialHydraulicData of its special
// slot (CAutomobile::HydraulicControl of this build: the slot's index 0x5EF, 4 slots of 0x28, the wheels' heights from
// +0x18; the handling's HYDRAULIC_INST 0x20000 at 0x4B8).
void ApplyHydraulics(void* v, const WireVehicleState& st) {
    static auto* data = (uint8_t*)game::Addr("_ZN8CVehicle23m_aSpecialHydraulicDataE");
    static auto specialCol = game::Fn<bool (*)(void*)>("_ZN8CVehicle18GetSpecialColModelEv");
    proto::WirePad pad;
    if (!data || !specialCol || Field<int32_t>(v, kSubclass) != 0 || !(Field<uint32_t>(v, 0x4B8) & 0x20000) ||
        !players::PadOfDriver(v, pad))
        return;
    float wheel[4] = {1.0f, 1.0f, 1.0f, 1.0f};  // front left, rear left, front right, rear right
    if (!(pad.buttons & (1u << 9))) {           // the PC's B_SHOCKR: the jump
        float lr = pad.rx, ud = pad.ry;
        float jump = std::sqrt(ud * ud + lr * lr) * 1.5f / 128.0f, a = std::atan2(lr, ud) - 0.7853982f;
        float rr = std::cos(a) * jump, fr = std::sin(a) * jump;
        wheel[0] = std::max(0.0f, -rr);
        wheel[1] = std::max(0.0f, -fr);
        wheel[2] = std::max(0.0f, fr);
        wheel[3] = std::max(0.0f, rr);
    }
    bool active = st.misc != 0 || wheel[0] + wheel[1] + wheel[2] + wheel[3] > 0.0f;
    int8_t slot = Field<int8_t>(v, 0x5EF);
    if (active && slot < 0 && specialCol(v)) slot = Field<int8_t>(v, 0x5EF);
    if (slot >= 0 && slot < 4) memcpy(data + slot * 0x28 + 0x18, wheel, sizeof wheel);
}

// the owner's parts on a copy, after the frame's physics (CWorld::Process): its own step leaned a bike by its speed
// change and put a helicopter's light out (no police AI, no player here); only what this vehicle has as well (a net id
// that meant another vehicle wrote a plane's gear into a bike)
void (*SetGearUp)(void*) = nullptr;
void (*SetGearDown)(void*) = nullptr;
void ApplyParts(void* v, const WireVehicleState& st) {
    int type = Field<int32_t>(v, kSubclass);
    if ((st.extras & WireVehicleState::X_BIKE) && (type == SUBCLASS_BIKE || type == SUBCLASS_BMX)) {
        Field<float>(v, kRide + 8) = Field<float>(v, kRide + 0xC) = st.lean;
        Field<float>(v, kRide + 0x10) = st.leanFwd;
        if (type == SUBCLASS_BMX) Field<float>(v, kBmxTaps) = (st.flags & WireVehicleState::F_SPRINT) ? 10.0f : 0.0f;
    }
    if ((st.extras & WireVehicleState::X_MISC) && (type <= SUBCLASS_PLANE || type == SUBCLASS_TRAILER)) Field<uint16_t>(v, kMisc) = st.misc;
    if ((st.extras & WireVehicleState::X_GEAR) && type == SUBCLASS_PLANE) {
        float& gear = Field<float>(v, kGear);
        if (st.gear >= 1.0f && gear < 1.0f && SetGearUp) SetGearUp(v);  // no wheels
        else if (st.gear == 0.0f && gear != 0.0f && SetGearDown) SetGearDown(v);
        gear = st.gear;
        Field<float>(v, kPlaneThrottle) = std::clamp(st.gas - st.brake, -1.0f, 1.0f);
    }
    if ((st.extras & WireVehicleState::X_TURRET) && Turret(Field<int16_t>(v, kModel)))
        Field<float>(v, kTurretYaw) = st.turretYaw, Field<float>(v, kTurretPitch) = st.turretPitch;
    if (type == SUBCLASS_HELI) {
        Field<uint8_t>(v, kLightOn) = (st.extras & WireVehicleState::X_LIGHT) != 0;
        Field<CVector>(v, kLightTarget) = {st.lightTarget.x, st.lightTarget.y, st.lightTarget.z};
        Field<float>(v, kLightPower) = st.lightPower;
    }
    ApplyHydraulics(v, st);
}
void (*o_worldProcess)() = nullptr;
void HookWorldProcess() {
    o_worldProcess();
    if (!net::Net().Online()) return;
    for (auto& [id, nv] : g_byId)
        if (IsMirror(nv) && nv.hasState && Alive(nv) && Status(nv.veh) != STATUS_WRECKED) ApplyParts(nv.veh, nv.state);
}

// GET_CURRENT_CAR_MOD of a slot a part replaces (bumpers, spoiler, roof: nodes 2, 12, 13, 19, 20 in
// ProcessCommands2400To2499) looks for the part under the car's node of that slot (CVehicle::GetReplacementUpgrade:
// CClumpModelInfo::GetFrameFromId, then RwFrameForAllObjects with no test): a vehicle without such a node crashed the
// game (23.11: the intro's BMX in its scene on the engine). The mod shop takes cars alone.
bool PartsReadable(void* v) {
    static auto frameFromId = game::Fn<void* (*)(void*, int)>("_ZN15CClumpModelInfo14GetFrameFromIdEP7RpClumpi");
    void* clump = Field<void*>(v, 0x20);  // CEntity::m_pRwObject
    if (!clump || !frameFromId || Field<int32_t>(v, kSubclass) != 0) return false;  // VEHICLE_TYPE_AUTOMOBILE
    for (int node : {2, 12, 13, 19, 20})
        if (!frameFromId(clump, node)) return false;
    return true;
}

Look CaptureLook(const NetVehicle& nv) {
    void* v = nv.veh;
    Look l;
    if (HasDamageManager(v)) memcpy(l.damage, (uint8_t*)v + kDamageManager + 4, sizeof l.damage);
    if (Field<int32_t>(v, kSubclass) == SUBCLASS_BIKE) memcpy(l.tyres, (uint8_t*)v + kBikeTyres, 2);
    memcpy(l.colors, (uint8_t*)v + kColors, 4);
    l.lock = (uint8_t)Field<int32_t>(v, kDoorLock);
    // The mod shop's parts as the game keeps them, the PC's way: the list in the order they went on. By the places on the
    // car (GET_CURRENT_CAR_MOD) they came in another order than the PC's list, a pair (the side skirts, one model on the
    // list) came twice, and nitro, hydraulics and the stereo (places 15-17) never went (09.12, the PC's ApplyLook takes
    // them as a set now)
    memcpy(l.upgrades, (uint8_t*)v + kUpgrades, sizeof l.upgrades);
    // the paintjob: only a car a player had can have one (bHasBeenOwnedByPlayer)
    if ((Field<uint8_t>(v, kFlags + 2) & 2) && PartsReadable(v)) {
        int pj = -1;
        Cmd(0x0988).I(nv.handle).Out(&pj).Run();  // GET_CURRENT_VEHICLE_PAINTJOB
        l.paintjob = (int8_t)pj;
    }
    return l;
}

void SendLook(NetVehicle& nv) {
    Writer w(G_VEH_STATUS);
    w.U16(nv.netId);
    w.Raw(nv.look.colors, 4);
    for (int16_t u : nv.look.upgrades) w.I16(u);
    w.I8(nv.look.paintjob);
    w.Raw(nv.look.damage, sizeof nv.look.damage);
    w.Raw(nv.look.tyres, 2);
    w.U8(nv.look.lock);
    net::Net().Send(CH_RELIABLE, w);
}

// ours: its look when it changes (looked at twice a second)
void KeepLookSent(NetVehicle& nv, uint64_t now) {
    if (now - nv.lookMs < 500) return;
    nv.lookMs = now;
    Look l = CaptureLook(nv);
    if (nv.hasLook && l == nv.look) return;
    nv.look = l, nv.hasLook = true;
    SendLook(nv);
}

void (*FixCar)(void*) = nullptr;             // CAutomobile::Fix
void (*SetupDamageAfterLoad)(void*) = nullptr;  // CAutomobile::SetupDamageAfterLoad
bool (*ValidMod)(uint32_t, void*) = nullptr;    // IsValidModForVehicle: what a mod shop here offers it
uint16_t* g_noTempObjects = nullptr;            // CObject::nNoTempObjects

// The owner's damage as the PC's ApplyDamage: the car fixed, then broken to that state (parts that fell off stay off),
// against the last state shown here (the rebuild rewrites some of it, and rebuilt every time parts fell each time)
void ApplyDamage(void* v, const uint8_t (&damage)[20]) {
    uint8_t* dm = (uint8_t*)v + kDamageManager + 4;
    if (!memcmp(dm, damage, sizeof damage) || !FixCar || !SetupDamageAfterLoad) return;
    uint8_t fresh[20];
    memcpy(fresh, damage, sizeof fresh);
    for (int d = 0; d < 6; ++d)  // bonnet, boot, the four doors
        if (dm[5 + d] == 4) fresh[5 + d] = 0;  // DAMSTATE_NOTPRESENT: gone already
    uint32_t had, panels;
    memcpy(&had, dm + 16, 4);
    memcpy(&panels, fresh + 16, 4);
    for (int p : {0, 1, 5, 6})  // the wings, the bumpers
        if (((had >> 4 * p) & 0xF) == 3) panels &= ~(0xFu << 4 * p);  // DAMSTATE_OPENED_DAMAGED
    memcpy(fresh + 16, &panels, 4);
    FixCar(v);
    memcpy(dm, fresh, sizeof fresh);
    SetupDamageAfterLoad(v);
    memcpy(dm, damage, sizeof damage);
    uint16_t kept = g_noTempObjects ? *g_noTempObjects : 0;
    if (g_noTempObjects) *g_noTempObjects = 150;  // the parts that fall now are made (temporary objects' room)
    SetupDamageAfterLoad(v);
    if (g_noTempObjects) *g_noTempObjects = kept;
}

// the owner's look on its copy: colours, the mod shop's parts (their models streamed in first: tried again next frame),
// the paintjob, the damage, a bike's tyres, the lock (a random car locked there does not lock our player out)
void ApplyLook(NetVehicle& nv) {
    void* v = nv.veh;
    const Look& l = nv.look;
    memcpy((uint8_t*)v + kColors, l.colors, 4);
    bool pending = false;
    auto anyPart = [](const int16_t* l15) { return std::any_of(l15, l15 + 15, [](int16_t u) { return u >= 0; }); };
    // the copy's own parts too: the owner took its last one off
    bool parts = Field<uint8_t>(v, kFlags + 2) & 2 || l.paintjob >= 0 || anyPart(l.upgrades) ||
                 anyPart(&Field<int16_t>(v, kUpgrades));
    if (parts && !Field<void*>(v, 0x20)) pending = true, parts = false;  // no clump yet to look in: next frame
    if (parts && PartsReadable(v)) {
        // The parts as a set, in whatever order they come (the PC's ApplyLook, 09.12): m_anUpgrades is a list in the order
        // they went on (AddVehicleUpgrade: where the part it replaces was, else the first free place), and compared place
        // by place with the other game's list the copy had its parts taken off and others put on at every look
        int16_t* list = &Field<int16_t>(v, kUpgrades);
        auto in = [](const int16_t* l15, int16_t m) { return std::find(l15, l15 + 15, m) != l15 + 15; };
        int16_t had[15];
        memcpy(had, list, sizeof had);
        for (int16_t have : had) {
            if (have < 0 || in(l.upgrades, have)) continue;
            Cmd(0x06E8).I(nv.handle).I(have).Run();  // REMOVE_VEHICLE_MOD
            // nitro, hydraulics and the stereo stay on the list there: RemoveVehicleUpgrade leaves it when
            // ClearVehicleUpgradeFlags takes the part (REA 0x6E4C8C, the PC's 0x6DF930 the same)
            for (int slot = 0; slot < 15; ++slot)
                if (list[slot] == have) list[slot] = -1;
        }
        for (int16_t want : l.upgrades) {
            if (want < 0 || in(list, want)) continue;
            // a part of a mod this game lacks crashes the streamer; not REQUEST_VEHICLE_MOD: the script's resource list
            if (want < 1000 || want > 1193 || !game::ModelExists(want) || (ValidMod && !ValidMod((uint32_t)want, v))) continue;
            if (!game::ModelReady(want)) {
                pending = true;
                continue;
            }
            int handle = 0;
            Cmd(0x06E7).I(nv.handle).I(want).Out(&handle).Run();  // ADD_VEHICLE_MOD
        }
        int pj = -1;
        Cmd(0x0988).I(nv.handle).Out(&pj).Run();  // GET_CURRENT_VEHICLE_PAINTJOB
        if (l.paintjob >= 0 && l.paintjob < 4 && pj != l.paintjob) Cmd(0x06ED).I(nv.handle).I(l.paintjob).Run();  // GIVE_VEHICLE_PAINTJOB
    }
    if (HasDamageManager(v) && (!nv.lookOn || memcmp(nv.lookShown.damage, l.damage, sizeof l.damage))) ApplyDamage(v, l.damage);
    else if (Field<int32_t>(v, kSubclass) == SUBCLASS_BIKE) memcpy((uint8_t*)v + kBikeTyres, l.tyres, 2);
    Field<int32_t>(v, kDoorLock) = l.lock == 2 && !nv.script ? 1 : l.lock;
    if (!pending) nv.lookShown = l, nv.lookOn = true;
}

void HandleStatus(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    Look l;
    r.Raw(l.colors, 4);
    for (int16_t& u : l.upgrades) u = r.I16();
    l.paintjob = r.I8();
    r.Raw(l.damage, sizeof l.damage);
    r.Raw(l.tyres, 2);
    l.lock = r.U8();
    NetVehicle* nv = Find(id);
    if (!r.Ok() || !nv || nv->owner != from || !IsMirror(*nv)) return;
    nv->look = l, nv->hasLook = true, nv->lookOn = false;
}

void SendOwned(NetVehicle& nv, uint64_t now) {
    KeepLookSent(nv, now);
    void* me = FindPlayerPed(-1);
    if (me && Field<void*>(nv.veh, kDriver) == me) return;  // its state goes with our player's (G_PLAYER_DRIVER)
    CVector mv = Field<CVector>(nv.veh, kMoveSpeed);
    bool moving = std::sqrt(mv.x * mv.x + mv.y * mv.y + mv.z * mv.z) * 50.0f > 0.1f;
    if (now - nv.sentMs < (moving ? 100u : 1000u)) return;
    nv.sentMs = now;
    WireVehicleState st;
    Capture(nv.veh, st);
    st.time = (uint32_t)now;
    Writer w(G_VEH_SYNC);
    w.U16(nv.netId);
    st.Write(w);
    net::Net().Send(CH_STATE, w);
}

void HandleCreate(uint8_t from, Reader& r) {
    WireVehicleSpawn sp;
    // a car is announced by its own game alone: one naming another owner is no car of the sender's
    if (!sp.Read(r) || from == MyId() || sp.owner != from) return;
    if (NetVehicle* nv = Find(sp.netId)) {
        if (IsMirror(*nv) && nv->model == sp.model && nv->owner != sp.owner)
            nv->owner = sp.owner, nv->hasState = false, nv->handedUntil = 0;
        return;
    }
    if (sp.model < 400 || sp.model > 611 || game::ModelType(sp.model) != 6) {  // a vehicle's model info here
        LOGW("Vehicle %04X has an unknown model %d", sp.netId, sp.model);
        return;
    }
    if (CreateMirror(sp)) g_pending.erase(sp.netId);
    else g_pending[sp.netId] = sp;
}

// A car its owner deleted next to our player (its game dropped it far from its own player): kept here as this game's
// traffic by one game, the host's if its player is by it, between the others the lowest number's; the rest get its
// announcement. Not one that gave way to another game's copy (each game kept it and announced it again: the PC's pile of
// cars of 08.11), a script's, a wreck, an aircraft or a train, one in a safe house's garage (its store holds it there,
// CGarages::IsPointWithinHideOutGarage) nor one while the host's mission runs (its CLEAR_AREA: a car kept came back into
// its scene as ours). The PC's KeepsWhenDeleted.
constexpr int SUBCLASS_FHELI = 7, SUBCLASS_FPLANE = 8;
void Release(NetVehicle& nv);
bool KeepsWhenDeleted(const NetVehicle& nv, bool gaveWay) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    void* v = nv.veh;
    if (gaveWay || !me || !IsMirror(nv) || !Alive(nv) || nv.script || Status(v) == STATUS_WRECKED || ScriptHolds(v)) return false;
    auto& s = net::Net();
    if (!s.IsHost() && hostOnMission && hostOnMission()) return false;
    int type = Field<int32_t>(v, kSubclass);
    if (type == SUBCLASS_HELI || type == SUBCLASS_PLANE || type == SUBCLASS_FHELI || type == SUBCLASS_FPLANE || type == SUBCLASS_TRAIN)
        return false;
    CVector p = Pos(v), mine = Pos(me);
    static auto inGarage = game::Fn<bool (*)(CVector&)>("_ZN8CGarages26IsPointWithinHideOutGarageER7CVector");
    if (inGarage && inGarage(p)) return false;
    constexpr float kNear = 80.0f;
    int8_t area = Field<int8_t>(v, kArea);
    if (area != Field<int8_t>(me, kArea) || std::hypot(p.x - mine.x, p.y - mine.y, p.z - mine.z) >= kNear) return false;
    for (auto& [id, peer] : s.Peers()) {
        if (id == s.MyId() || id == nv.owner || s.IsHost() || (id != s.HostId() && id > s.MyId())) continue;
        float x, y, z;
        int8_t a;
        int mode;
        if (players::StateOf(id, x, y, z, a, mode) && NowMs() - players::StateMs(id) < 1500 && a == area &&
            std::hypot(p.x - x, p.y - y, p.z - z) < kNear)
            return false;  // that game keeps it
    }
    return true;
}

// kept as this game's own traffic, out of the network: our scan announces it under our number near the others (the PC's
// TakeOver from its owner)
void KeepAsOurs(NetVehicle& nv, uint8_t from) {
    void* v = nv.veh;
    int h = nv.handle;
    uint16_t id = nv.netId, model = nv.model;
    Release(nv);
    if (!ScriptHolds(v) && SetCreatedBy) SetCreatedBy(v, CREATED_RANDOM, false);  // this game's traffic now
    void* driver = Field<void*>(v, kDriver);
    if (driver && driver != FindPlayerPed(-1) && players::CopyOf(driver) < 0) {  // a person at its wheel drives on
        Cmd(0x00A8).I(h).Run();           // CAR_WANDER_RANDOMLY
        Cmd(0x00AD).I(h).F(12.0f).Run();  // SET_CAR_CRUISE_SPEED
        Cmd(0x00AE).I(h).I(0).Run();      // SET_CAR_DRIVING_STYLE: stops for cars and lights
    }
    Forget(id, false);
    LOGI("Vehicle %04X (model %d): its owner (player %d) deleted it by us: kept", id, model, from);
}

void HandleRemove(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    bool gaveWay = r.U8() != 0;  // the copy of another game's car took its spot there: that car stands here
    if (!r.Ok()) return;
    auto pending = g_pending.find(id);
    if (pending != g_pending.end() && pending->second.owner == from) g_pending.erase(pending);
    NetVehicle* nv = Find(id);
    if (!nv || nv->owner != from) return;
    if (KeepsWhenDeleted(*nv, gaveWay)) return KeepAsOurs(*nv, from);
    // Its owner deleted it with our player riding inside ("Home Invasion" deletes the van at the lockup): kept as ours, it
    // stood jammed in a garage door shut here and fell through the floor. Out next to its owner's player, whom the mission
    // put where the scene goes on, or where it stands (the PC's HandleRemove); at its wheel ours keeps it (Forget)
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (me && Alive(*nv) && OurPlayerIn(nv->veh) && Field<void*>(nv->veh, kDriver) != me && GetPedRef) {
        CVector p = Pos(nv->veh);
        float x, y, z;
        int8_t area;
        int mode;
        if (players::StateOf(from, x, y, z, area, mode) && std::hypot(p.x - x, p.y - y, p.z - z) < 100.0f) p = {x + 1.0f, y, z};
        Cmd(0x0362).I(GetPedRef(me)).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD (feet)
        LOGI("Vehicle %04X: its owner deleted it with us inside: out by its player", id);
    }
    Forget(id, true);
}

void HandleSync(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    WireVehicleState st;
    if (st.Read(r)) ApplyDriverState(from, id, st);
}

void HandleOwner(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    uint8_t owner = r.U8();
    if (!r.Ok()) return;
    NetVehicle* nv = Find(id);
    auto pending = nv ? g_pending.end() : g_pending.find(id);
    // its owner gives it to whoever it names, any other game only takes it for itself (the PC's HandleOwner)
    uint8_t was = nv ? nv->owner : pending != g_pending.end() ? pending->second.owner : from;
    if (owner != from && was != from) return;
    if (pending != g_pending.end()) pending->second.owner = owner;
    if (!nv) return;
    void* me = FindPlayerPed(-1);
    if (me && owner != MyId() && Field<void*>(nv->veh, kDriver) == me) {
        // both at its wheel: the host keeps it, between others the lower number
        auto& session = net::Net();
        bool theyKeep = from == owner && !session.IsHost() && (owner == session.HostId() || owner < MyId());
        if (!theyKeep) {
            Writer w(G_VEH_OWNER);
            w.U16(id);
            w.U8(MyId());
            session.Send(CH_RELIABLE, w);
            return;
        }
        CVector p = Pos(me);
        Cmd(0x0362).I(GetPedRef(me)).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        LOGI("Vehicle %04X: player %d drives it as well, ours gives way", id, owner);
    }
    bool wasMine = nv->owner == MyId();
    nv->owner = owner;
    nv->hasState = false;
    if (owner == MyId()) {
        SetProofs(nv->handle, false);
    } else if (wasMine) {
        SetProofs(nv->handle, true);
        nv->heldHere = ScriptHolds(nv->veh);
    }
}

// G_VEH_SCRIPT_FREE: the script that held our car in the other game let go (its mission ended). Our copy of a script's
// car of that game, kept a mission's car for it, is an ordinary car again (else it never went away, the PC's
// HandleScriptFree).
void HandleScriptFree(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    NetVehicle* nv = r.Ok() ? Find(id) : nullptr;
    if (!nv || IsMirror(*nv) || !Alive(*nv)) return;
    nv->script = false;
    if (nv->createdByUs && SetCreatedBy && Field<uint8_t>(nv->veh, kCreatedBy) == CREATED_MISSION && !ScriptHolds(nv->veh))
        SetCreatedBy(nv->veh, CREATED_RANDOM, false);
}

// G_VEH_HANDOVER: its owner gives the car away (the PC hands its traffic to the player near it and looking at it, its
// people first by G_PED_OWNER, Population.cpp there). Not handled here, the copy stood where its owner had left it, held
// by its last state, its driver ours and stuck. Ours: this game's own traffic from now on, its driver drives on
// (the PC's Vehicles::TakeOver). Given to a third game: that one announces it as its own in a moment (HandleCreate takes
// the new owner); none in 1.5 s, gone as it went there.
void HandleHandover(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    uint8_t to = r.U8();
    if (!r.Ok() || from == MyId()) return;
    auto pending = g_pending.find(id);
    if (pending != g_pending.end() && pending->second.owner == from) g_pending.erase(pending);
    NetVehicle* nv = Find(id);
    if (!nv) return;
    if (nv->owner != from) {  // this game took it just before: the giver deleted its own and gets ours back
        if (!IsMirror(*nv) && Alive(*nv)) Announce(*nv);
        return;
    }
    if (to != MyId() || !Alive(*nv)) {
        if (to != MyId() && Alive(*nv) && net::Net().Peers().count(to)) {
            nv->handedUntil = NowMs() + 1500;
            return;
        }
        return Forget(id, true);  // with our player inside it stays, ours
    }
    void* v = nv->veh;
    int h = nv->handle;
    SetProofs(h, false);
    // a copy made by CREATE_CAR is a mission's car: as one of the traffic the game deletes it when it is far
    if (nv->createdByUs && !nv->script && SetCreatedBy && Field<uint8_t>(v, kCreatedBy) == CREATED_MISSION)
        SetCreatedBy(v, CREATED_RANDOM, false);
    void* driver = Field<void*>(v, kDriver);
    if (driver && Field<uint32_t>(driver, kPedType) > 1 && players::CopyOf(driver) < 0) {
        Cmd(0x00A8).I(h).Run();           // CAR_WANDER_RANDOMLY
        Cmd(0x00AD).I(h).F(12.0f).Run();  // SET_CAR_CRUISE_SPEED
        Cmd(0x00AE).I(h).I(0).Run();      // SET_CAR_DRIVING_STYLE: stops for cars and lights
    }
    LOGI("Vehicle %04X (model %d) taken over from player %d", id, nv->model, from);
    Forget(id, false);
}

// ---- our traffic to another game (the PC's CanGiveAway and GiveAway): a car of the traffic or of a car park, no player
// in it, each of its people ours to give (they go first: the car's message drives them on), not wrecked. Ours is deleted
// once told: that game has it.
std::vector<std::pair<int, uint8_t>> g_giveAway;  // handle, to
constexpr int kCarPassengers = 0x5A8;

bool Givable(NetVehicle& nv) {
    void* v = nv.veh;
    int by = Field<uint8_t>(v, kCreatedBy);
    if (IsMirror(nv) || !Alive(nv) || Status(v) == STATUS_WRECKED || (by != CREATED_RANDOM && by != CREATED_PARKED) ||
        OurPlayerIn(v) || players::CopyOf(v) >= 0)
        return false;
    if (void* d = Field<void*>(v, kDriver); d && !peds::CanGiveWithCar(d)) return false;
    for (int i = 0; i < 8; ++i)
        if (void* p = Field<void*>(v, kCarPassengers + i * 8); p && !peds::CanGiveWithCar(p)) return false;
    return true;
}

void GiveAway(NetVehicle& nv, uint8_t to) {
    void* v = nv.veh;
    if (void* d = Field<void*>(v, kDriver)) peds::GiveWithCar(d, to);
    for (int i = 0; i < 8; ++i)
        if (void* p = Field<void*>(v, kCarPassengers + i * 8)) peds::GiveWithCar(p, to);
    Writer w(G_VEH_HANDOVER);
    w.U16(nv.netId);
    w.U8(to);
    net::Net().Send(CH_RELIABLE, w);
    LOGI("Vehicle %04X (model %d) handed over to player %d", nv.netId, nv.model, to);
    uint16_t id = nv.netId;
    Cmd(0x00A6).I(nv.handle).Run();  // DELETE_CAR
    g_byPtr.erase(v);
    g_byId.erase(id);
}

void HandleResync(uint8_t from, Reader&) {
    // its game started over: what it owned is gone there, and it knows nothing of ours
    std::vector<uint16_t> theirs;
    for (auto& [id, nv] : g_byId)
        if (nv.owner == from) theirs.push_back(id);
    for (uint16_t id : theirs) Forget(id, true);
    for (auto it = g_pending.begin(); it != g_pending.end();) it = it->second.owner == from ? g_pending.erase(it) : std::next(it);
    for (auto& [id, nv] : g_byId)
        if (!IsMirror(nv) && Alive(nv)) Announce(nv);
    peds::OnResync(from);  // after the cars: people sit in them
    if (onResync) onResync(from);
}

// Without friendly fire a vehicle a player other than the shooter is in or on takes no hit from the shooter (the PC's
// Damage.cpp, 30.10). The phone sent such hits and dropped none (14.12): the sender spares it now, the owner drops it too.
// `except` is the shooter's id; our own player counts as ours (net's MyId).
bool CarriesPlayerBut(void* v, int except) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    int self = net::Net().MyId();
    auto other = [&](void* p) {
        if (!p) return false;
        int id = p == me ? self : players::CopyOf(p);
        return id >= 0 && id != except;
    };
    if (other(Field<void*>(v, kDriver))) return true;
    for (int i = 0; i < 8; ++i)
        if (other(Field<void*>(v, kCarPassengers + i * 8))) return true;
    if (me && self != except && Field<void*>(me, kAttachedTo) == v) return true;  // aboard it (CPhysical::m_pAttachedTo)
    static auto getPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    for (auto& [id, peer] : net::Net().Peers()) {
        int h = id != except && id != self && getPed ? players::HandleOf(id) : -1;
        if (void* p = h >= 0 ? getPed(h) : nullptr; p && Field<void*>(p, kAttachedTo) == v) return true;
    }
    static auto* infos = (uint8_t*)game::Addr("_ZN6CWorld7PlayersE");  // our RC toy: CPlayerInfo::m_pRemoteVehicle +0xE0
    return self != except && infos && Field<void*>(infos, 0xE0) == v;
}

// The petrol cap: a player's bullet within 0.25 m of the model's dummy 8 blows the car up (REA 14.12, CVehicle::
// InflictDamage 0x6DB884: ms_modelInfoPtrs[model] +0x90 m_pVehicleStruct, the cap at +0x60, the matrix at +0x18, min(health,
// 1100)). The hit went to the owner as a world point, and its car stood as far off as its lag there (14.12: a shot into the
// cap of a car with a player in it never blew it up). The shooter's copy tells whether it hit the cap (the hit's piece,
// unused for a vehicle: older builds read none), and the owner's game puts the hit on its own cap (the PC's the same).
constexpr uint8_t kPetrolCapHit = 1;
bool PetrolCapAt(void* v, CVector& at) {
    static auto** infos = (void**)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    int model = Field<int16_t>(v, 0x32);
    void* info = infos && model >= 0 && model < 20000 ? infos[model] : nullptr;
    auto* parts = info ? Field<const uint8_t*>(info, 0x90) : nullptr;
    auto* m = Field<const uint8_t*>(v, 0x18);
    if (!parts || !m) return false;
    const auto& c = *(const CVector*)(parts + 0x60);
    if (c.x == 0.0f && c.y == 0.0f && c.z == 0.0f) return false;
    const auto& r = *(const CVector*)m;
    const auto& f = *(const CVector*)(m + 0x10);
    const auto& u = *(const CVector*)(m + 0x20);
    const auto& p = *(const CVector*)(m + 0x30);
    at = {p.x + r.x * c.x + f.x * c.y + u.x * c.z, p.y + r.y * c.x + f.y * c.y + u.y * c.z, p.z + r.z * c.x + f.z * c.y + u.z * c.z};
    return true;
}

// A copy's damage is its owner's: our player's hit on it goes there (the PC's Damage.cpp), a collision its owner
// simulates anyway, the rest is dropped (a copy has every proof too)
void (*o_inflict)(void*, void*, int, float, CVector) = nullptr;
void HookInflict(void* car, void* by, int weapon, float damage, CVector at) {
    auto it = g_byPtr.find(car);
    NetVehicle* nv = it != g_byPtr.end() ? Find(it->second) : nullptr;
    if (!nv || !IsMirror(*nv) || !net::Net().Online()) return o_inflict(car, by, weapon, damage, at);
    void* me = FindPlayerPed(-1);
    bool byUs = by && me && (by == me || ((Field<uint8_t>(me, kPedFlags1) & 1) && by == Field<void*>(me, kPedVehicle)));
    if (byUs && weapon != 49 && weapon != 50 && damage > 0.0f && damage < 10000.0f &&  // not WEAPON_RAMMEDBYCAR, RUNOVERBYCAR
        (net::Net().FriendlyFire() || !CarriesPlayerBut(car, net::Net().MyId()))) {
        CVector cap{};
        bool onCap = by == me && PetrolCapAt(car, cap) &&
                     std::sqrt((at.x - cap.x) * (at.x - cap.x) + (at.y - cap.y) * (at.y - cap.y) + (at.z - cap.z) * (at.z - cap.z)) < 0.25f;
        Writer w(G_DAMAGE);
        w.U8(2);  // TARGET_VEHICLE
        w.U8(nv->owner);
        w.U16(nv->netId);
        w.U8((uint8_t)weapon);
        w.F32(damage);
        w.U8(onCap ? kPetrolCapHit : 0);
        w.U8(0);
        w.Vec({at.x, at.y, at.z});
        if (weapon <= 15) w.U8(0xFF), w.U8(0xFF);  // a blow's move: none told from the phone
        net::Net().Send(CH_RELIABLE, w);
    }
}

// CHeli::HeliSearchLights has 4 places, and this build's CHeli::PreRender adds one with no look at the count (as the PC's
// CHeli::AddHeliSearchLight does): with the other game's helicopters copied here, their searchlights shown (ApplyParts), a
// night chase can light more, and a 5th wrote over what follows the array (the PC's HookAddSearchLight). With all 4 taken
// this one's light stays off for the frame (its switch, kLightOn: PreRender tests it, its power and the hour).
void (*o_heliPreRender)(void*) = nullptr;
constexpr float kScriptLight = 254.0f / 255.0f;
void H_heliPreRender(void* heli) {
    static auto* count = (const int32_t*)game::Addr("_ZN5CHeli20NumberOfSearchLightsE");
    uint8_t& on = Field<uint8_t>(heli, kLightOn);
    uint8_t was = on;
    int before = count ? *count : 0;
    if (before >= 4) on = 0;
    o_heliPreRender(heli);
    on = was;
    // a script's light is as wide as a script makes it (3 to 5 m), the police's 20 m: CHeli::HeliSearchLights' records of
    // 0x4C bytes, the radius at the target at 0x18
    static auto* lights = (uint8_t*)game::Addr("_ZN5CHeli16HeliSearchLightsE");
    if (lights && count && *count > before && std::fabs(Field<float>(heli, kLightPower) - kScriptLight) < 0.001f)
        Field<float>(lights + before * 0x4C, 0x18) = 5.0f;
}

// The light a mission's script hangs on a helicopter (CREATE_SEARCHLIGHT_ON_VEHICLE, "Los Desperados") is the script's,
// drawn in its game alone: the partners saw none (23.12). It goes as the helicopter's own light, at a power of its own
// (254 of 255) that tells the width to the copy. CTheScripts::ScriptSearchLightArray: 8 of 0x98 bytes, used 0x00, where
// it shines 0x14, what it hangs on 0x48.
bool ScriptLight(void* heli, CVector& at) {
    static auto* lights = (uint8_t*)game::Addr("_ZN11CTheScripts22ScriptSearchLightArrayE");
    for (int i = 0; lights && i < 8; ++i)
        if (uint8_t* l = lights + i * 0x98; *l && Field<void*>(l, 0x48) == heli) return at = Field<CVector>(l, 0x14), true;
    return false;
}

// A copy is moved by the network: the AI steering of a car with no mission brakes it every physics step, and the next
// state pushed it on (the PC hooks the same call, 0x502530 there)
void HookSteerAI(void* v) {
    if (auto it = g_byPtr.find(v); it != g_byPtr.end())
        if (NetVehicle* nv = Find(it->second); nv && IsMirror(*nv)) return;
    g_steerAI(v);
}

// Our traffic near another player goes out as the PC's ScanTraffic sends its own. An empty parked car is left out: a car
// generator makes it in both games at the same spot, and the copy of ours (CREATE_CAR) cleared theirs there. As the host
// it goes out once it has stood 5 s (CVehicle::m_nCreationTime, 0x570 here), as the PC host's: a partner near the host
// makes no parked cars of its own (features/population, the PC's g_covered), and saw none near a phone host.
constexpr int kCreationTime = 0x570;
uint32_t* g_timeMs = nullptr;  // CTimer::m_snTimeInMilliseconds

// The police impound's cars (each game's IMPND makes them as its player comes near) and another mod's script's (CLEO
// scripts that park cars at fixed spots and send trucks out: their code outside main.scm's space, and no streamed
// script) are made by each game for itself: the copies of the other game's stood inside them and blew up. They stay this
// game's, unless a player sits in one (the PC's KeepLocal). A car a script makes of a model it does not check is still in
// memory gets it first (OG Loc's chase: CVehicleModelInfo::CreateInstance crashed, the PC's HookCreateCarForScript).
// CRunningScript here: the name 0x10, the current IP 0x20, m_bIsExternal 0x117.
std::set<int> g_localCars;  // by handle
bool PlayerInside(void* v) {
    auto player = [](void* p) { return p && (Field<uint32_t>(p, kPedType) <= 1 || players::CopyOf(p) >= 0); };
    if (player(Field<void*>(v, kDriver))) return true;
    for (int i = 0; i < 8; ++i)
        if (player(Field<void*>(v, 0x5A8 + i * 8))) return true;
    return false;
}
void* (*o_createForScript)(int, CVector, uint8_t) = nullptr;
void* H_createForScript(int model, CVector pos, uint8_t cleanup) {
    static auto request = game::Fn<void (*)(int, int)>("_ZN10CStreaming12RequestModelEii");
    static auto loadAll = game::Fn<void (*)(bool)>("_ZN10CStreaming22LoadAllRequestedModelsEb");
    if (!game::ModelLoaded(model) && game::ModelType(model) == 6 && request && loadAll) {  // a vehicle's model info
        LOGW("A script creates a car of model %d that is not in memory: loading it first", model);
        request(model, 0x10);  // PRIORITY_REQUEST: the car holds it, nothing keeps it after
        loadAll(false);
    }
    void* v = o_createForScript(model, pos, cleanup);
    void* s = v && net::Net().Online() && !game::OwnCommandRunning() ? game::CurrentScript() : nullptr;
    static auto* space = (const uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");  // 339000 bytes here
    if (s && GetVehicleRef) {
        const uint8_t* ip = Field<const uint8_t*>(s, 0x20);
        bool impound = !strncasecmp((const char*)s + 0x10, "impnd", 8);
        bool mods = space && !Field<uint8_t>(s, 0x117) && (ip < space || ip >= space + 339000);
        if ((impound || mods) && g_localCars.insert(GetVehicleRef(v)).second)
            LOGD("Vehicle %d (model %d) of the police impound or another mod's script stays this game's", GetVehicleRef(v), model);
    }
    return v;
}

void ScanTraffic() {
    if (!g_timeMs) g_timeMs = (uint32_t*)game::Addr("_ZN6CTimer22m_snTimeInMillisecondsE");
    bool host = net::Net().IsHost();
    for (auto it = g_localCars.begin(); it != g_localCars.end();) it = GetVehicle(*it) ? std::next(it) : g_localCars.erase(it);
    for (int handle : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = GetVehicle(handle);
        if (!v || g_byPtr.count(v) || Status(v) == STATUS_WRECKED || Field<int32_t>(v, kSubclass) == SUBCLASS_TRAIN) continue;
        if (g_localCars.count(handle) && !PlayerInside(v)) continue;
        int model = Field<int16_t>(v, kModel);
        if (model < 400 || model > 611) continue;
        if (Field<uint8_t>(v, kCreatedBy) == CREATED_PARKED && Empty(v) &&
            (!host || !g_timeMs || *g_timeMs - Field<uint32_t>(v, kCreationTime) < 5000))
            continue;
        if (OthersDistance(v) < InRange(v)) NetIdOf(v);
    }
}

// The car our player came in waits outside while our player is in an interior (the PC's KeepCarWhileInside). An interior
// lies kilometres from its door (CCarCtrl::PossiblyRemoveVehicle measures on the map), so the game dropped the car, or
// handed it to another game as an ordinary car that went as soon as that player got far too: both found nothing outside.
int g_lastDriven = -1, g_kept = -1, g_keptBy = 0, g_lastArea = 0;
void ReleaseKeptCar() {
    void* v = g_kept >= 0 ? GetVehicle(g_kept) : nullptr;
    if (v && SetCreatedBy && Field<uint8_t>(v, kCreatedBy) == CREATED_MISSION && !ScriptHolds(v)) SetCreatedBy(v, g_keptBy, false);
    g_kept = -1;
}
void KeepCarWhileInside(void* me) {
    if (void* v = (Field<uint8_t>(me, kPedFlags1) & 1) ? Field<void*>(me, kPedVehicle) : nullptr; v && Field<void*>(v, kDriver) == me)
        g_lastDriven = GetVehicleRef(v);
    int area = Field<int8_t>(me, kArea);
    if (area != 0 && g_lastArea == 0 && g_kept < 0) {
        void* v = g_lastDriven >= 0 ? GetVehicle(g_lastDriven) : nullptr;
        int by = v ? Field<uint8_t>(v, kCreatedBy) : 0;
        if (v && SetCreatedBy && Field<int8_t>(v, kArea) == 0 && (by == CREATED_RANDOM || by == CREATED_PARKED)) {
            g_kept = g_lastDriven, g_keptBy = by;
            SetCreatedBy(v, CREATED_MISSION, false);
            LOGI("Our car (model %d) is kept outside while our player is in interior %d", (int)Field<int16_t>(v, kModel), area);
        }
    } else if (area == 0 && g_lastArea != 0) {
        ReleaseKeptCar();
    }
    g_lastArea = area;
}

// An empty car of ours where this game has no ground: our player went far or into an interior while another player stays
// by the car. Touched (that player's copy opening its door here, a bump) it woke and fell through the map, and the other
// game's copy went down with it (the PC's HoldCarsWithoutGround). Held still (FREEZE_CAR_POSITION: CPhysical's flags 0x64
// here, bDontApplySpeed 0x2000) till the ground is back, our player sits in it or it is not ours any more: whoever takes
// the wheel drives it in its own game, which has the ground. A car with somebody else of ours in it is the game's own.
std::set<int> g_heldNoGround;
uint64_t g_groundCheckMs = 0;
bool Frozen(void* v) { return (Field<uint32_t>(v, 0x64) & 0x2000) != 0; }
bool PeopleInside(void* v) {  // anyone but the players and their copies
    auto someone = [](void* p) { return p && Field<int32_t>(p, kPedType) > 1 && players::CopyOf(p) < 0; };
    if (someone(Field<void*>(v, kDriver))) return true;
    for (int i = 0; i < 8; ++i)
        if (someone(Field<void*>(v, 0x5A8 + i * 8))) return true;
    return false;
}
bool GroundUnder(void* v) {
    static auto loaded = game::Fn<bool (*)(const CVector*, int)>("_ZN9CColStore18HasCollisionLoadedERK7CVectori");
    CVector p = Pos(v);
    return !loaded || loaded(&p, game::TrueArea(v));
}
void HoldCarsWithoutGround() {
    for (auto it = g_heldNoGround.begin(); it != g_heldNoGround.end();) {  // let go at once (our player just got in)
        void* v = GetVehicle(*it);
        NetVehicle* nv = v ? Find(KnownId(v)) : nullptr;
        if (nv && !IsMirror(*nv) && !OurPlayerIn(v) && !PeopleInside(v) && !GroundUnder(v)) {
            ++it;
            continue;
        }
        if (v && Frozen(v)) Cmd(0x0519).I(*it).I(0).Run();  // FREEZE_CAR_POSITION off
        LOGI("Vehicle %d: the ground is here again or the car is not ours: it moves again", *it);
        it = g_heldNoGround.erase(it);
    }
    if (NowMs() - g_groundCheckMs < 500) return;
    g_groundCheckMs = NowMs();
    for (auto& [id, nv] : g_byId) {
        void* v = nv.veh;
        if (IsMirror(nv) || !Alive(nv) || OurPlayerIn(v) || PeopleInside(v) || ScriptHolds(v) || Frozen(v) ||
            Status(v) == STATUS_WRECKED || Field<void*>(v, kTowedBy) || Field<void*>(v, kTowing) || GroundUnder(v))
            continue;
        Cmd(0x0519).I(nv.handle).I(1).Run();  // FREEZE_CAR_POSITION
        g_heldNoGround.insert(nv.handle);
        LOGI("Vehicle %04X (model %d): no ground under it in this game, held still", id, nv.model);
    }
}

// A car of another game our player took, left by the door that player went in at: that game keeps its own for its
// player's way out (KeepCarWhileInside). Let go here it was two cars: that game announced its own on top of ours as soon
// as we stood by it (the PC's ByTheirDoor).
// Ours again (the PC's Release): here again, its collision as the game's, hurt here, a copy made by CREATE_CAR an ordinary
// car (it is no script's any more: its game left)
// A copy's status is the AI's (STATUS_PHYSICS), and for it CAutomobile::NitrousControl (REA 0x6AA3E0: status 3 fires as
// soon as the nitro is ready, no pad asked) burned the nitro by itself: the copy of a car with a bottle used its charges
// up and dropped the bottle, while its owner's burn was not shown (the PC's 08.12, "nitrous is not synced"). A copy burns
// it while its owner's does (X_NITRO), its own charges and timer untouched; installing and removing (boost not 0:
// SetVehicleUpgradeFlags, ClearVehicleUpgradeFlags) go on as ever. The flames' size as NitrousControl gives it.
void (*o_nitrous)(void*, int8_t) = nullptr;
void (*DoNitroEffect)(void*, float) = nullptr;
void (*StopNitroEffect)(void*) = nullptr;
void H_nitrous(void* v, int8_t boost) {
    if (boost == 0 && net::Net().Online() && DoNitroEffect && StopNitroEffect)
        if (auto it = g_byPtr.find(v); it != g_byPtr.end())
            if (NetVehicle* nv = Find(it->second); nv && IsMirror(*nv)) {
                if (nv->hasState && (nv->state.extras & WireVehicleState::X_NITRO)) {
                    float gas = Field<float>(v, kGas);  // its owner's (ApplyMirror)
                    DoNitroEffect(v, gas <= 0.0f ? 0.5f : gas * 0.5f + 0.5f);
                } else {
                    StopNitroEffect(v);
                }
                return;
            }
    o_nitrous(v, boost);
}

void Release(NetVehicle& nv) {
    if (!Alive(nv)) return;
    SetApart(nv, false);
    if (nv.noCollision) Field<uint8_t>(nv.veh, 0x28) |= 1u;  // CEntity::bUsesCollision
    nv.noCollision = false;
    // ours now: with the nitro flag and no bottle its own NitrousControl would show flames that never go out
    if (nv.nosForced && !HasNitroBottle(nv.veh)) {
        Field<uint32_t>(nv.veh, kHandlingFlags) &= ~NOS_INST;
        if (StopNitroEffect) StopNitroEffect(nv.veh);
    }
    nv.nosForced = false;
    SetProofs(nv.handle, false);
    if (nv.createdByUs && SetCreatedBy && Field<uint8_t>(nv.veh, kCreatedBy) == CREATED_MISSION && !ScriptHolds(nv.veh))
        SetCreatedBy(nv.veh, CREATED_RANDOM, false);
}

// The one our player sits in is ours. Of the rest the heir's game (players::WeInherit) keeps all but those another player
// who stays sits in: that player's game keeps them, as ours keeps ours (the PC's KeptOnLeave, 10.11 audit)
bool KeptOnLeave(const NetVehicle& nv, uint8_t leaver) {
    if (Alive(nv) && OurPlayerIn(nv.veh)) return true;
    if (!players::WeInherit(leaver)) return false;
    return !Alive(nv) || !players::OtherRidesIn(nv.netId, nv.veh, leaver);
}
std::set<void*> g_keptOfLeaver;  // what our OnPeerLeave kept a moment ago, for the people in it (OccupantKept)
uint8_t g_keptLeaver = 0xFF;
uint64_t g_keptMs = 0;

bool ByTheirDoor(void* v) {
    CVector p = Pos(v);
    return game::TrueArea(v) == 0 && players::NearTheirDoor(p.x, p.y, kTrafficOut);
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetVehicle = game::Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetVehicleRef = game::Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    UpdateRwMatrix = game::Fn<void (*)(void*)>("_ZN7CEntity14UpdateRwMatrixEv");
    UpdateRwFrame = game::Fn<void (*)(void*)>("_ZN7CEntity13UpdateRwFrameEv");
    game::Hook("_ZN8CCarCtrl21SteerAICarWithPhysicsEP8CVehicle", (void*)HookSteerAI, (void**)&g_steerAI);
    game::Hook("_ZN5CHeli9PreRenderEv", (void*)H_heliPreRender, (void**)&o_heliPreRender);  // its vtable's slot
    game::Hook("_ZN8CVehicle13InflictDamageEP7CEntity11eWeaponTypef7CVector", (void*)HookInflict, (void**)&o_inflict);
    auto& session = net::Net();
    session.SetHandler(G_VEH_CREATE, HandleCreate);
    session.SetHandler(G_VEH_REMOVE, HandleRemove);
    session.SetHandler(G_VEH_SYNC, HandleSync);
    session.SetHandler(G_VEH_OWNER, HandleOwner);
    session.SetHandler(G_VEH_STATUS, HandleStatus);
    FixCar = game::Fn<void (*)(void*)>("_ZN11CAutomobile3FixEv");
    SetupDamageAfterLoad = game::Fn<void (*)(void*)>("_ZN11CAutomobile20SetupDamageAfterLoadEv");
    ValidMod = game::Fn<bool (*)(uint32_t, void*)>("_Z20IsValidModForVehiclejP8CVehicle");
    g_noTempObjects = (uint16_t*)game::Addr("_ZN7CObject14nNoTempObjectsE");
    session.SetHandler(G_RESYNC, HandleResync);
    SetCreatedBy = game::Fn<void (*)(void*, int, bool)>("_ZN8CVehicle19SetVehicleCreatedByEib");
    session.SetHandler(G_VEH_HANDOVER, HandleHandover);
    session.SetHandler(G_VEH_SCRIPT_FREE, HandleScriptFree);
    g_cleanup = (const uint8_t*)game::Addr("_ZN11CTheScripts14MissionCleanUpE");
    g_storedCar = (const int32_t*)game::Addr("_ZN11CTheScripts17StoreVehicleIndexE");
    SetGearUp = game::Fn<void (*)(void*)>("_ZN6CPlane9SetGearUpEv");
    SetGearDown = game::Fn<void (*)(void*)>("_ZN6CPlane11SetGearDownEv");
    CarTowLink = game::Fn<bool (*)(void*, void*, bool)>("_ZN11CAutomobile10SetTowLinkEP8CVehicleb");
    TrailerTowLink = game::Fn<bool (*)(void*, void*, bool)>("_ZN8CTrailer10SetTowLinkEP8CVehicleb");
    game::Hook("_ZN6CWorld7ProcessEv", (void*)HookWorldProcess, (void**)&o_worldProcess);
    game::Hook("_ZN8CCarCtrl18CreateCarForScriptEi7CVectorh", (void*)H_createForScript, (void**)&o_createForScript);
    DoNitroEffect = game::Fn<void (*)(void*, float)>("_ZN11CAutomobile13DoNitroEffectEf");
    StopNitroEffect = game::Fn<void (*)(void*)>("_ZN11CAutomobile15StopNitroEffectEv");
    game::Hook("_ZN11CAutomobile14NitrousControlEa", (void*)H_nitrous, (void**)&o_nitrous);
}

// Two slips of this build's carcols.dat against the PC's, by which the same car had another colour in the two games.
// Colour 98 is written "77.93,96": CVehicleModelInfo::LoadVehicleColours (REA 0x555FC8) turns the commas into spaces and
// reads "%d %d %d", which stops at the dot, so green and blue stay those of the line before, and the PC's dark blue-grey
// (77, 93, 96) is a bright (77, 132, 149) here (a Buffalo, a Coach, a Nevada, a Vortex, the Hotrings come with it). The
// Moonbeam's second pair is "117,227" for the PC's 117,117: colour 227 is past the table's 128, a colour of whatever lies
// after it, and it went to the PC as 227 too. Put right only where the game has exactly these slips (the palette's
// neighbours as the game ships them; the Moonbeam's pair as written), so a player's own carcols.dat is left alone. The
// colours are loaded once at the game's start; looked at once a second for a reload. CVehicleModelInfo's lists of this
// build: the first colours 0x638, the second 0x640 (the same function).
void MatchPcColours() {
    static auto* table = (uint8_t*)game::Addr("_ZN17CVehicleModelInfo21ms_vehicleColourTableE");
    static auto* models = (void* const*)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    static uint64_t lookedMs = 0;
    if (NowMs() - lookedMs < 1000) return;
    lookedMs = NowMs();
    static const uint8_t before[4] = {108, 132, 149, 255}, right[4] = {77, 93, 96, 255}, after[4] = {174, 155, 127, 255};
    if (table && !memcmp(table + 97 * 4, before, 4) && !memcmp(table + 99 * 4, after, 4) && memcmp(table + 98 * 4, right, 4)) {
        LOGI("Car colour 98 was %d,%d,%d here (a slip in this build's carcols.dat): 77,93,96 as the PC's", table[98 * 4],
             table[98 * 4 + 1], table[98 * 4 + 2]);
        memcpy(table + 98 * 4, right, 4);
    }
    constexpr int kMoonbeam = 418;
    if (uint8_t* info = models ? (uint8_t*)models[kMoonbeam] : nullptr; info && info[0x639] == 117 && info[0x641] == 227) {
        info[0x641] = 117;
        LOGI("The Moonbeam's second colour pair was 117,227 here (a slip in this build's carcols.dat): 117,117 as the PC's");
    }
}

void Update() {
    uint64_t now = NowMs();
    float dt = g_lastFrameMs ? std::min(0.1f, (float)(now - g_lastFrameMs) / 1000.0f) : 0.033f;
    g_lastFrameMs = now;
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!net::Net().Online() || !me || !GetVehicle) return;
    MatchPcColours();
    for (auto it = g_pending.begin(); it != g_pending.end();) it = CreateMirror(it->second) ? g_pending.erase(it) : std::next(it);
    KeepCarWhileInside(me);
    HoldCarsWithoutGround();
    CVector mine = Pos(me);
    // our player tows another's car (a tow truck, a tractor, a cab and its trailer): ours from now on, as the PC's (a copy's
    // status breaks the link at once)
    if (void* t = (Field<uint8_t>(me, kPedFlags1) & 1) ? Field<void*>(me, kPedVehicle) : nullptr; t && Field<void*>(t, kDriver) == me)
        for (int n = 0; n < 4 && (t = Field<void*>(t, kTowing)); ++n)
            if (NetVehicle* tn = Find(KnownId(t)); tn && IsMirror(*tn) && Alive(*tn)) TakeOver(*tn);
    std::vector<uint16_t> dead, far, letGo;
    bool school = OurScript({"dskool", "bskool", "boat", "desert5"}), shop = OurScript({"carmod1", "carmod2", "carmod3"});
    for (auto& [id, nv] : g_byId) {
        if (!Alive(nv)) {
            dead.push_back(id);
            continue;
        }
        bool inside = OurPlayerIn(nv.veh);
        CVector at = Pos(nv.veh);
        float d = std::hypot(at.x - mine.x, at.y - mine.y);
        if (IsMirror(nv)) {
            if (nv.handedUntil && NowMs() > nv.handedUntil) {  // given to a third game that never said it has it
                far.push_back(id);
                continue;
            }
            if (nv.heldHere && !ScriptHolds(nv.veh)) {  // the script here let go of it: its owner may drop it
                nv.heldHere = false;
                Writer w(G_VEH_SCRIPT_FREE);
                w.U16(id);
                net::Net().Send(CH_RELIABLE, w);
            }
            SetApart(nv, !inside && ((school && nv.script) || InShopWithUs(nv.veh, me, shop)));
            ApplyMirror(nv, dt);
            if (nv.hasLook && !nv.lookOn) ApplyLook(nv);
            // the rule CreateMirror makes it by: dropped by another, a script's car was made and dropped every frame
            if (nv.createdByUs && !nv.script && !inside && !RiddenNow(id) && d > OutRange(nv.veh)) far.push_back(id);
        } else if (!inside && !RiddenNow(id) && OthersDistance(nv.veh) > OutRange(nv.veh) && !(nv.createdByUs && ByTheirDoor(nv.veh))) {
            letGo.push_back(id);
        } else {
            // Another player's copy at the wheel of a car that is still ours (it got in a moment before its game took
            // the car over): seating a player's ped makes the car STATUS_PLAYER, and CAutomobile::ProcessAI then drives
            // it by the pad of the driver's type (REA 0x6AB68C), this phone's touch screen: its questions show the car's
            // buttons over ours on foot and our fingers would steer the other player's car (by the code, 29.11; no such
            // case is known). No pad of this game drives it (ApplyMirror does the same for a copy of a car).
            if (void* driver = Field<void*>(nv.veh, kDriver); driver && Status(nv.veh) == 0 && players::CopyOf(driver) >= 0)
                SetStatus(nv.veh, STATUS_PHYSICS);
            SendOwned(nv, now);
        }
    }
    for (uint16_t id : dead) {
        NetVehicle* nv = Find(id);
        if (!IsMirror(*nv)) SendRemove(id, nv->gaveWay);
        g_byPtr.erase(nv->veh);
        g_byId.erase(id);
    }
    for (uint16_t id : far) {  // back to waiting: made again with the first state that is near
        NetVehicle* nv = Find(id);
        bool handed = nv->handedUntil != 0;
        WireVehicleSpawn sp = SpawnOf(*nv);
        Forget(id, true);
        if (!handed) g_pending[id] = sp;
    }
    for (uint16_t id : letGo) {  // ours, far from the others: their copies go, the car stays in our game as any
        SendRemove(id);
        Forget(id, false);
    }
    for (auto [handle, to] : g_giveAway) {  // still ours and still free to go
        void* v = GetVehicle(handle);
        uint16_t id = v ? KnownId(v) : 0;
        if (NetVehicle* nv = id ? Find(id) : nullptr; nv && Givable(*nv) && net::Net().Peers().count(to)) GiveAway(*nv, to);
    }
    g_giveAway.clear();
    ScanTraffic();
}

// The world goes (a save loaded, a new game): its cars go with it, ours and the copies; the records are forgotten untouched
// (the PC's OnGameStarted and OnGameShutdown): a new car at an old one's address was taken for it. The others forget ours
// and announce theirs again on our G_RESYNC in the next world (players).
void OnWorldGone() {
    g_byId.clear();
    g_byPtr.clear();
    g_pending.clear();
    g_ridden.clear();
    g_giveAway.clear();
    g_hitBy.clear();
    g_localCars.clear();
    g_heldNoGround.clear();
    g_keptOfLeaver.clear();
    g_keptLeaver = 0xFF;
    g_lastDriven = g_kept = -1, g_keptBy = 0, g_lastArea = 0;  // a new world: the old handles mean other cars
}

void Clear() {
    ReleaseKeptCar();
    // held still for want of ground (let go only in a session): one left frozen would not drive in the game played alone
    for (int h : g_heldNoGround)
        if (void* v = GetVehicle(h); v && Frozen(v)) Cmd(0x0519).I(h).I(0).Run();  // FREEZE_CAR_POSITION off
    g_heldNoGround.clear();
    // the copies stay in the world as this game's cars (the PC's OnSessionEnd: the other game's scripts hold nothing here
    // any more); deleted, the cars about our player vanished at a disconnect
    std::vector<uint16_t> all;
    for (auto& [id, nv] : g_byId) all.push_back(id);
    for (uint16_t id : all) {
        NetVehicle* nv = Find(id);
        if (nv && IsMirror(*nv) && Alive(*nv)) {
            nv->script = false;
            Release(*nv);
        }
        Forget(id, false);
    }
    g_byId.clear();
    g_byPtr.clear();
    g_pending.clear();
    g_ridden.clear();
    g_giveAway.clear();
    g_hitBy.clear();
}

void OnReady() {
    g_lastDriven = g_kept = -1, g_lastArea = 0;  // a new world: the old handles mean other cars
    g_heldNoGround.clear();
    g_localCars.clear();
    Writer w(G_RESYNC);
    net::Net().Send(CH_RELIABLE, w);
}

// The vehicles of the leaving player stay in the world as ours (its scripts are gone with it): deleted, they vanished in
// front of our player with whoever sat in them. One game keeps them (KeptOnLeave); kept, they leave the network, and our
// traffic's scan announces them again under our ids near the others (its ids came again from its game when it rejoined).
void OnPeerLeave(uint8_t id) {
    for (auto it = g_pending.begin(); it != g_pending.end();) it = it->second.owner == id ? g_pending.erase(it) : std::next(it);
    g_keptOfLeaver.clear();
    g_keptLeaver = id, g_keptMs = NowMs();
    std::vector<uint16_t> kept, gone;
    for (auto& [vid, nv] : g_byId)
        if (nv.owner == id) (KeptOnLeave(nv, id) ? kept : gone).push_back(vid);
    for (uint16_t vid : kept) {
        NetVehicle* nv = Find(vid);
        if (Alive(*nv)) {
            g_keptOfLeaver.insert(nv->veh);
            nv->owner = MyId();
            nv->script = false;
            Release(*nv);
            LOGI("Vehicle %04X (model %d) of player %d stays in our game", vid, nv->model, id);
        }
        Forget(vid, false);
    }
    for (uint16_t vid : gone) Forget(vid, true);
}

bool OccupantKept(void* vehicle, uint8_t leaver, bool heir) {
    uint16_t id = KnownId(vehicle);
    if (NetVehicle* nv = id ? Find(id) : nullptr; nv && nv->owner == leaver) return KeptOnLeave(*nv, leaver);
    if (g_keptLeaver == leaver && NowMs() - g_keptMs < 200 && g_keptOfLeaver.count(vehicle)) return true;
    return heir;
}

uint16_t NetIdOf(void* vehicle) {
    if (!vehicle || !net::Net().Online()) return 0;
    if (auto it = g_byPtr.find(vehicle); it != g_byPtr.end())
        if (NetVehicle* nv = Find(it->second); nv && Alive(*nv)) return nv->netId;
    int model = Field<int16_t>(vehicle, kModel);
    if (model < 400 || model > 611 || Field<int32_t>(vehicle, 0x738) == 6) return 0;  // a train is no car (subclass 6)
    uint16_t id;
    do {
        id = (uint16_t)(((MyId() + 1) << 12) | (g_nextId++ & 0x0FFF));
    } while (g_byId.count(id));
    NetVehicle& nv = g_byId[id];
    nv.netId = id, nv.model = (uint16_t)model, nv.owner = MyId();
    nv.veh = vehicle, nv.handle = GetVehicleRef(vehicle);
    g_byPtr[vehicle] = id;
    Announce(nv);
    LOGD("Vehicle %04X (model %d) is now networked", id, model);
    return id;
}

bool Apart(void* vehicle) {
    NetVehicle* nv = Find(KnownId(vehicle));
    return nv && nv->apart;
}

bool (*hostOnMission)() = nullptr;

bool KeptWhenDeleted(void* vehicle) {
    NetVehicle* nv = vehicle ? Find(KnownId(vehicle)) : nullptr;
    return !nv || !IsMirror(*nv) || KeepsWhenDeleted(*nv, false);
}

uint16_t KnownId(void* vehicle) {
    auto it = vehicle ? g_byPtr.find(vehicle) : g_byPtr.end();
    return it != g_byPtr.end() ? it->second : 0;
}

uint8_t OwnerOf(uint16_t netId) {
    NetVehicle* nv = Find(netId);
    return nv ? nv->owner : 0xFF;
}

uint8_t LastHitBy(void* vehicle) {
    auto it = g_hitBy.find(KnownId(vehicle));
    return it != g_hitBy.end() ? it->second : 0xFF;
}

void ForgetHit(void* vehicle) { g_hitBy.erase(KnownId(vehicle)); }

bool QueueGiveAway(void* vehicle, uint8_t to) {
    uint16_t id = KnownId(vehicle);
    NetVehicle* nv = id ? Find(id) : nullptr;
    if (!nv || !Givable(*nv)) return false;
    g_giveAway.emplace_back(nv->handle, to);
    return true;
}

void* VehicleOf(uint16_t netId) {
    NetVehicle* nv = Find(netId);
    return nv && Alive(*nv) ? nv->veh : nullptr;
}

int HandleOf(uint16_t netId) {
    NetVehicle* nv = Find(netId);
    return nv && Alive(*nv) ? nv->handle : -1;
}

bool ScriptCar(uint16_t netId) {
    NetVehicle* nv = Find(netId);
    return nv && nv->script;
}

bool OwnedByUs(uint16_t netId) {
    NetVehicle* nv = Find(netId);
    return nv && !IsMirror(*nv);
}

std::vector<int> MirrorHandles() {
    std::vector<int> out;
    for (auto& [id, nv] : g_byId)
        if (IsMirror(nv) && Alive(nv) && nv.handle >= 0) out.push_back(nv.handle);
    return out;
}

void TakeOwnership(uint16_t netId) {
    if (NetVehicle* nv = Find(netId); nv && IsMirror(*nv) && Alive(*nv)) TakeOver(*nv);
}

void Capture(void* v, WireVehicleState& st) {
    CVector p = Pos(v);
    st.pos = {p.x, p.y, p.z};
    st.rot = FromAxes(GetAxes(v));
    CVector mv = Field<CVector>(v, kMoveSpeed), tv = Field<CVector>(v, kTurnSpeed);
    st.vel = {mv.x * 50.0f, mv.y * 50.0f, mv.z * 50.0f};
    st.turn = {tv.x * 50.0f, tv.y * 50.0f, tv.z * 50.0f};
    st.steer = Field<float>(v, kSteer);
    st.gas = Field<float>(v, kGas);
    st.brake = Field<float>(v, kBrake);
    st.health = Field<float>(v, kHealth);
    uint8_t f0 = Field<uint8_t>(v, kFlags), f5 = Field<uint8_t>(v, kFlags + 5);
    st.flags = ((f0 & 0x10) ? WireVehicleState::F_ENGINE : 0) | ((f0 & 0x40) ? WireVehicleState::F_LIGHTS : 0) |
               ((f5 & 0x80) ? WireVehicleState::F_SIREN : 0) | (Field<uint32_t>(v, kHorn) ? WireVehicleState::F_HORN : 0) |
               (Status(v) == STATUS_WRECKED ? WireVehicleState::F_WRECKED : 0) | ((f0 & 0x20) ? WireVehicleState::F_HANDBRAKE : 0) |
               ((Field<uint8_t>(v, 0x28) & 1) ? 0 : WireVehicleState::F_NO_COLLISION);  // CEntity::bUsesCollision
    int type = Field<int32_t>(v, kSubclass);
    st.extras = 0;
    if (type <= SUBCLASS_PLANE || type == SUBCLASS_TRAILER) st.extras |= WireVehicleState::X_MISC, st.misc = Field<uint16_t>(v, kMisc);
    if (type == SUBCLASS_PLANE) st.extras |= WireVehicleState::X_GEAR, st.gear = Field<float>(v, kGear);
    if (Turret(Field<int16_t>(v, kModel))) {
        st.extras |= WireVehicleState::X_TURRET;
        st.turretYaw = Field<float>(v, kTurretYaw), st.turretPitch = Field<float>(v, kTurretPitch);
    }
    if (type == SUBCLASS_BIKE || type == SUBCLASS_BMX) {
        st.extras |= WireVehicleState::X_BIKE;
        st.lean = Field<float>(v, kRide + 8), st.leanFwd = Field<float>(v, kRide + 0x10);
        if (type == SUBCLASS_BMX && Field<float>(v, kBmxTaps) > 5.0f) st.flags |= WireVehicleState::F_SPRINT;
    }
    if (type == SUBCLASS_HELI && Field<uint8_t>(v, kLightOn) && Field<float>(v, kLightPower) > 0.0f) {
        st.extras |= WireVehicleState::X_LIGHT;
        CVector t = Field<CVector>(v, kLightTarget);
        st.lightTarget = {t.x, t.y, t.z}, st.lightPower = Field<float>(v, kLightPower);
    } else if (CVector t; type == SUBCLASS_HELI && ScriptLight(v, t)) {
        st.extras |= WireVehicleState::X_LIGHT;
        st.lightTarget = {t.x, t.y, t.z}, st.lightPower = kScriptLight;
    }
    if (uint16_t tower = KnownId(Field<void*>(v, kTowedBy))) st.extras |= WireVehicleState::X_TOW, st.tower = tower;  // hooked
    // nitro in it (bNosInst) and burning: CAutomobile::NitrousControl keeps its timer below 0 then (the PC's, 09.12)
    if (type <= SUBCLASS_QUAD && (Field<uint32_t>(v, kHandlingFlags) & NOS_INST) && Field<float>(v, kNitroTimer) < 0.0f)
        st.extras |= WireVehicleState::X_NITRO;
}


void ApplyDriverState(uint8_t from, uint16_t netId, const WireVehicleState& st) {
    NetVehicle* nv = Find(netId);
    if (!nv) {
        // held back (far): it comes where it is then
        if (auto it = g_pending.find(netId); it != g_pending.end() && it->second.owner == from)
            it->second.pos = st.pos, it->second.rot = st.rot;
        return;
    }
    if (nv->owner != from) return;
    if (nv->hasState && (int32_t)(st.time - nv->lastTime) < 0) return;
    nv->lastTime = st.time;
    nv->state = st;
    nv->hasState = true;
    nv->recvMs = NowMs();
    stateage::Arrived(nv->clock, st.time, nv->recvMs);
}

void Ridden(uint16_t netId) { g_ridden[netId] = NowMs(); }

// The copies our story mission's CLEAR_AREA should take (the PC's ClearMirrors): empty, not a script's car of either game,
// within the radius but 60 m at most (a clear of 500 m took the cars parked across the town and out of the safe houses'
// garages, the PC's #69), not in a safe house's garage. Ours go (their owners delete theirs: G_VEH_CLEAR).
std::vector<uint16_t> ClearMirrors(const CVector& at, float radius) {
    static auto inHideout = game::Fn<bool (*)(CVector*)>("_ZN8CGarages26IsPointWithinHideOutGarageER7CVector");
    std::vector<uint16_t> ids;
    radius = std::min(radius, 60.0f);
    for (auto& [id, nv] : g_byId) {
        if (!IsMirror(nv) || nv.script || !Alive(nv) || !Empty(nv.veh) || ScriptHolds(nv.veh)) continue;
        CVector p = Pos(nv.veh);
        float dx = p.x - at.x, dy = p.y - at.y;
        if (dx * dx + dy * dy < radius * radius && !(inHideout && inHideout(&p))) ids.push_back(id);
    }
    for (uint16_t id : ids) Forget(id, true);
    return ids;
}

void ApplyHit(uint8_t from, uint16_t netId, int weapon, float damage, float x, float y, float z, int piece) {
    NetVehicle* nv = Find(netId);
    if (!nv || IsMirror(*nv) || !Alive(*nv) || !o_inflict) return;
    if (!net::Net().FriendlyFire() && CarriesPlayerBut(nv->veh, from)) return;
    CVector at{x, y, z};
    bool onCap = piece == kPetrolCapHit && PetrolCapAt(nv->veh, at);
    // The other player's copy is the damager (a mission's car only damaged by a player, a vigilante's target car, took no
    // hit of none; CPhysical's bInvulnerable 0x64 bit 22 off for it), its crime is its own game's (our wanted level kept),
    // as the PC's
    int h = players::HandleOf(from);
    static auto getPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    void* attacker = h >= 0 && getPed ? getPed(h) : nullptr;
    uint32_t& flags = Field<uint32_t>(nv->veh, 0x64);
    bool only = flags & (1u << 22);
    flags &= ~(1u << 22);
    {
        game::KeepWanted keep;
        o_inflict(nv->veh, attacker, weapon, damage, at);
    }
    if (only) flags |= 1u << 22;
    g_hitBy[netId] = from;
    LOGD("Our vehicle %04X hit by player %d: weapon %d, damage %.0f%s", netId, from, weapon, damage, onCap ? ", on its petrol cap" : "");
}

}  // namespace coop::vehicles

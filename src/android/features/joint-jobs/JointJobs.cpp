#include "features/joint-jobs/JointJobs.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <strings.h>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/game/Game.h"
#include "shared/game/Gxt.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"

namespace coop::jointjobs {

std::function<std::vector<uint8_t>()> helpers;
std::function<bool(uint8_t)> rangeJoinedTo;
std::function<uint8_t()> jobOwner;
std::function<void(float, float, float)> sendAlarm;
std::function<bool(const char*)> joined;
std::function<void(uint8_t, int32_t, float, float, float)> sendBurglary;
std::function<void(uint8_t, int32_t)> sendRepair;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

constexpr uint32_t kSystem = 0xFFC8C8C8;
// mainv1.scm's locals of the jobs (the PC's 8 earlier, PIMP's 7): AMBULAN's patient 77@ and its player's ambulance 34@;
// KICKSTA's 3-2-1 257@; QUARRY's stage 34@, its bomb 59@..61@ and rock 62@..64@; PIMP's car 40@, girls 35@ on and the
// girl 37@; BURGJB's things in the van 48@, its noise heap 41@ (a float), its player in a house 92@, the residents woke 98@
constexpr int kPatient = 85, kOwnAmbulance = 42, kKickCount = 265, kQuarryStage = 42, kBomb = 67, kRock = 70;
constexpr int kPimpCar = 47, kPimpGirls = 42, kPimpGirl = 44;
constexpr int kVanThings = 56, kNoiseHeap = 49, kInHouse = 100, kWoke = 106;
// the globals (byte offsets, VarMap's pairs): BURGJB's resident up ($7172); SHRANGE's target parts ($32388: 8 a lane, a
// frame and its 7 parts), its stage ($32280), its room ($32296), the range on ($7452) and SHOOT's latch ($104); the
// valet's shift ($7480) and its guest's car ($43736)
constexpr uint32_t kResidentUp = 12716, kRangeParts = 37856, kRangeStage = 37748, kRangeArea = 37764, kRangeOn = 13000,
                   kShootLatch = 100, kValetShift = 13028, kValetCar = 49140;
constexpr int kAmbulance = 416, kSanchez = 468;
// CPed: m_pVehicle 0x708 with bInVehicle (0x585 bit 0), weapons 0x730 by 0x20 (the type, its ammo at 0xC);
// CEntity: area 0x4B, flags 0x28 (bIsVisible 0x80), model 0x32; CPhysical's speed 0x68
constexpr int kPedFlags = 0x585, kPedVehicle = 0x708, kArea = 0x4B, kEntFlags = 0x28, kModel = 0x32;
constexpr int kWeapons = 0x730, kWeaponSize = 0x20, kWeaponAmmo = 0x0C;
// G_SIDE's words of a joint burglary (the PC's Missions.cpp)
enum : uint8_t { SIDE_LOOT = 9, SIDE_TAKEN = 10, SIDE_ALARM = 11 };
// BURGJB's noise meter ($21172, its brains wake at 100), the residents' brains (BURG_BRAINS, streamed script 23 in both
// lists), its van (BOXBURG)
constexpr uint32_t kNoiseMeter = 26708;
constexpr int kBrains = 23, kBurglarVan = 609;
// g_interiorMan's stealable things (InteriorManager_c::FindStealableObjectId, SetStealableObjectStolen): 32 records of
// 0x20 at +0x4F10 (the thing, its model +8, its interior +0xC, its place +0x10, stolen +0x1C), their count at +0x4F0C;
// CObject's flags 0x1A4 (bIsLiftable 0x2000)
constexpr int kThings = 0x4F10, kThingCount = 0x4F0C, kObjFlags = 0x1A4;

uint8_t* g_space = nullptr;
const int32_t* g_params = nullptr;  // ScriptParams: what the command read
void* const* g_active = nullptr;
void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
int (*GetVehicleRef)(void*) = nullptr;
int (*GetObjectRef)(void*) = nullptr;
int32_t* (*LocalVar)(void*, uint32_t) = nullptr;

int32_t Int(int i) { return g_params[i]; }
float Float(int i) {
    float f;
    memcpy(&f, g_params + i, 4);
    return f;
}
int32_t& Global(uint32_t off) { return Field<int32_t>(g_space, (int)off); }
int32_t& Local(void* script, int n) { return *LocalVar(script, n); }
float LocalF(void* script, int n) {
    float f;
    memcpy(&f, LocalVar(script, n), 4);
    return f;
}
CVector Pos(void* e) {
    uint8_t* m = Field<uint8_t*>(e, 0x18);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}
void* CarOf(void* ped) { return (Field<uint8_t>(ped, kPedFlags) & 1) ? Field<void*>(ped, kPedVehicle) : nullptr; }
bool Named(void* script, const char* name) { return script && !strncasecmp((const char*)script + 0x10, name, 8); }
// as the LOCATE commands measure: each axis apart, no z for the 2D ones
bool Within(const CVector& a, const CVector& b, float x, float y, float z) {
    return std::fabs(a.x - b.x) < x && std::fabs(a.y - b.y) < y && (z <= 0.0f || std::fabs(a.z - b.z) < z);
}
float Dist(const CVector& a, const CVector& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

// the copies of who joined our job
std::vector<void*> Helpers() {
    std::vector<void*> out;
    for (uint8_t id : helpers ? helpers() : std::vector<uint8_t>{}) {
        int h = players::HandleOf(id);
        if (void* p = h >= 0 ? GetPed(h) : nullptr) out.push_back(p);
    }
    return out;
}

// our own running mission: the joint job's script
void* OwnMission() {
    for (void* s = g_active ? *g_active : nullptr; s; s = Field<void*>(s, 0x00))
        if (Field<uint8_t>(s, 0x12C)) return s;  // m_bIsMission
    return nullptr;
}

// ---- AMBULAN: the patients another's ambulance came for (the patient, its ambulance's copy here)
std::map<int, int> g_taken;
bool g_seatsOfTheirs = false;  // a patient was just called to theirs: the seat count the script asks next is of that one

int Ambulance(void* script, uint16_t op, void* me, void* helper) {
    int my = GetPedRef(me), patient = Local(script, kPatient);
    void* theirs = CarOf(helper);
    if (op == 0x0106 && Int(0) == my) {  // LOCATE_CHAR_IN_CAR_CHAR_3D $PLAYER patient: 50 m wakes it, 10 m calls it in
        g_seatsOfTheirs = false;
        void* who = GetPed(Int(1));
        if (!who) return -1;
        float x = Float(2), y = Float(3), z = Float(4);
        bool near = CarOf(me) && Within(Pos(me), Pos(who), x, y, z);
        bool nearTheirs = theirs && Within(Pos(theirs), Pos(who), x, y, z);
        if (x > 20.0f) return near || nearTheirs ? 1 : 0;  // far from our player a patient stands frozen: by the other too it moves
        if (Int(1) != patient) return -1;
        if (near) {
            g_taken.erase(patient);  // our ambulance comes first
            return -1;
        }
        if (!nearTheirs || Field<int16_t>(theirs, kModel) != kAmbulance) return -1;
        if (!g_taken.count(patient)) LOGI("Joint ambulance: patient %d goes to the other player's ambulance", patient);
        g_taken[patient] = GetVehicleRef(theirs);
        g_seatsOfTheirs = true;
        return 1;
    }
    auto it = g_taken.find(patient);
    void* car = it != g_taken.end() ? GetVehicle(it->second) : nullptr;
    void* who = GetPed(patient);
    if (!car || !who || car != theirs) return -1;
    if (op == 0x00F4 && Int(0) == my && Int(1) == patient)  // NOT LOCATE_CHAR_IN_CAR_CHAR_2D $PLAYER patient 20: it drove off
        return Within(Pos(car), Pos(who), Float(2), Float(3), 0.0f) ? 1 : 0;
    // LOCATE_STOPPED_CHAR_IN_CAR_3D $PLAYER at the hospital (not the one drawing its corona): delivered by its car
    if (op == 0x0103 && Int(0) == my && Int(7) == 0 && CarOf(who) == car) {
        CVector v = Field<CVector>(car, 0x68);
        return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) < 0.02f && Within(Pos(car), {Float(1), Float(2), Float(3)}, Float(4), Float(5), Float(6))
                   ? 1
                   : 0;
    }
    return -1;
}

// the ambulance variable (34@ there) of GET_(MAXIMUM_)NUMBER_OF_PASSENGERS right after the patient was called and of that
// patient's TASK_ENTER_CAR_AS_PASSENGER: theirs for that command
int32_t* AmbulanceBefore(void* script, uint16_t op, const uint8_t* ip, void* helper) {
    bool seats = op == 0x01E9 || op == 0x01EA;
    if (!seats && op != 0x05CA) return nullptr;
    int patient = Local(script, kPatient);
    auto it = g_taken.find(patient);
    void* car = it != g_taken.end() ? GetVehicle(it->second) : nullptr;
    const uint8_t* arg = ip;
    if (seats) {
        bool asked = g_seatsOfTheirs;
        if (op == 0x01EA) g_seatsOfTheirs = false;  // the second of the pair
        if (!asked) return nullptr;
    } else {
        int32_t who = -1;
        if (!game::ArgValue(script, arg, who) || who != patient) return nullptr;
        arg = game::NextArg(arg);
    }
    int32_t* var = game::ArgVar(script, arg);
    if (!car || car != CarOf(helper) || var != LocalVar(script, kOwnAmbulance)) return nullptr;
    return var;
}

// COPCAR: LOCATE_CHAR_ANY_MEANS_CHAR_2D $PLAYER criminal and LOCATE_CHAR_ANY_MEANS_CAR_2D $PLAYER its car: either player
int Police(uint16_t op, void* me, void* helper) {
    if ((op != 0x00F2 && op != 0x0202) || Int(0) != GetPedRef(me)) return -1;
    void* e = op == 0x00F2 ? GetPed(Int(1)) : GetVehicle(Int(1));
    if (!e) return -1;
    CVector at = Pos(e);
    return Within(Pos(me), at, Float(2), Float(3), 0.0f) || Within(Pos(helper), at, Float(2), Float(3), 0.0f) ? 1 : 0;
}

// TASK_KILL_CHAR_ON_FOOT criminal $PLAYER: its player variable the other player when that one is nearer
int32_t* PoliceBefore(void* script, uint16_t op, const uint8_t* ip, void* me, void* helper) {
    if (op != 0x05E2) return nullptr;
    int32_t criminal = -1;
    if (!game::ArgValue(script, ip, criminal)) return nullptr;
    int32_t* var = game::ArgVar(script, game::NextArg(ip));
    void* who = GetPed(criminal);
    if (!var || *var != GetPedRef(me) || !who) return nullptr;
    return Dist(Pos(helper), Pos(who)) < Dist(Pos(me), Pos(who)) ? var : nullptr;
}

// FIRETRU: LOCATE_CHAR_ANY_MEANS_CAR_3D $PLAYER burning car 50: far from our player it stands frozen with no collision
int Fire(uint16_t op, void* me, void* helper) {
    if (op != 0x0205 || Int(0) != GetPedRef(me)) return -1;
    void* v = GetVehicle(Int(1));
    if (!v) return -1;
    CVector at = Pos(v);
    return Within(Pos(me), at, Float(2), Float(3), Float(4)) || Within(Pos(helper), at, Float(2), Float(3), Float(4)) ? 1 : 0;
}

// STUNT's rings (LOCATE_CHAR_IN_CAR_3D), BLOOD's checkpoint (LOCATE_CHAR_ANY_MEANS_3D), BURGJB's lockup (both): its
// vehicle there takes it too
int Through(uint16_t op, uint16_t want, void* me, void* helper, bool inCar) {
    if (op != want || Int(0) != GetPedRef(me) || (inCar && !CarOf(helper))) return -1;
    return Within(Pos(helper), {Float(1), Float(2), Float(3)}, Float(4), Float(5), Float(6)) ? 1 : -1;
}

// BLOOD: its one LOCATE_CHAR_ANY_MEANS_3D $PLAYER, the checkpoint (+15 s on the clock, +300 health to its player's car):
// the other player's car through it takes it too. So does it the repair (LOCATE_CHAR_ANY_MEANS_OBJECT_2D $PLAYER, the
// spanner, 5 m: +500), which only our player's took (the PC's 29.11). The health the script adds right after
// (GET_CAR_HEALTH and SET_CAR_HEALTH of its player's car, 34@ on the PC and 42@ in mainv1.scm, lined up command by
// command) is the other car's then (BloodBefore), and goes to its game (sendRepair: G_SIDE's repair).
constexpr int kBloodCar = 42;
void* g_bloodBy = nullptr;  // the copy of the player whose car took the last one, this command run
uint8_t g_bloodTo = 0xFF;
uint64_t g_bloodMs = 0;
int BloodRing(uint16_t op, void* me, void* helper) {
    if ((op != 0x00FE && op != 0x0471) || Int(0) != GetPedRef(me) || !CarOf(helper)) return -1;
    CVector at = {Float(1), Float(2), Float(3)}, box = {Float(4), Float(5), Float(6)};
    if (op == 0x0471) {
        static auto getObject = game::Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
        void* spanner = getObject ? getObject(Int(1)) : nullptr;
        if (!spanner) return -1;
        at = Pos(spanner), box = {Float(2), Float(3), 0.0f};
    }
    if (!Within(Pos(helper), at, box.x, box.y, box.z)) return -1;
    int id = players::CopyOf(helper);
    if (id >= 0 && !Within(Pos(me), at, box.x, box.y, box.z))  // ours there as well: its own, as before
        g_bloodBy = helper, g_bloodTo = (uint8_t)id, g_bloodMs = NowMs();
    return 1;
}
// its car variable of GET_CAR_HEALTH and SET_CAR_HEALTH set to the copy of the car that took it, the same moment
int32_t* BloodBefore(void* script, uint16_t op, const uint8_t* ip, int32_t& now) {
    if ((op != 0x0227 && op != 0x0224) || !g_bloodBy) return nullptr;
    bool here = false;
    for (void* helper : Helpers()) here = here || helper == g_bloodBy;
    void* car = NowMs() - g_bloodMs < 200 && here ? CarOf(g_bloodBy) : nullptr;
    int32_t* var = game::ArgVar(script, ip);
    if (!car || !var || var != LocalVar(script, kBloodCar)) {
        if (!car) g_bloodBy = nullptr;
        return nullptr;
    }
    if (op == 0x0224) {  // its health: the last one of the pair
        int32_t health = -1;
        if (game::ArgValue(script, game::NextArg(ip), health) && sendRepair) sendRepair(g_bloodTo, health);
        g_bloodBy = nullptr;
    }
    now = GetVehicleRef(car);
    return var;
}

// KICKSTA: a corona (LOCATE_CHAR_ANY_MEANS_3D $PLAYER 1.5, then IS_CHAR_IN_MODEL $PLAYER 468): its Sanchez there after the GO
bool g_kickByHelper = false;
int Kickstart(void* script, uint16_t op, void* me, void* helper) {
    if (Int(0) != GetPedRef(me)) return -1;
    if (op == 0x00DD) {
        bool by = g_kickByHelper;
        g_kickByHelper = false;
        return by && Int(1) == kSanchez ? 1 : -1;
    }
    if (op != 0x00FE) return -1;
    void* bike = CarOf(helper);
    g_kickByHelper = Local(script, kKickCount) == 10 && bike && Field<int16_t>(bike, kModel) == kSanchez &&
                     Within(Pos(helper), {Float(1), Float(2), Float(3)}, Float(4), Float(5), Float(6));
    return g_kickByHelper ? 1 : -1;
}

// QUARRY: "Rockfall" (stage 5) takes a rock into its pit within 30 m of its player (50 for two): of the other too;
// "Sabotage" (stage 7) blows a bomb once its player and its dozer are 21 m off: not while the other is that near
int Quarry(void* script, uint16_t op, void* helper) {
    int stage = Local(script, kQuarryStage);
    if (op == 0x0023 && stage == 5 && (Float(0) == 30.0f || Float(0) == 50.0f))
        return Dist(Pos(helper), {LocalF(script, kRock), LocalF(script, kRock + 1), LocalF(script, kRock + 2)}) < Float(0) ? 1 : -1;
    if (op == 0x0021 && stage == 7 && Float(0) == 21.0f)
        return Dist(Pos(helper), {LocalF(script, kBomb), LocalF(script, kBomb + 1), LocalF(script, kBomb + 2)}) < 21.0f ? 0 : -1;
    return -1;
}

// PIMP: a girl is picked up by its player's car (40@ there); the other player's car at her first is that car for her run
int g_pimpOwn = -1;  // our player's own car of the job: 40@ as it began
int Pimp(void* script, uint16_t op, void* me, void* helper) {
    if (Int(0) != GetPedRef(me)) return -1;
    int32_t& car = Local(script, kPimpCar);
    void* ours = CarOf(me);
    if (g_pimpOwn < 0 && ours && GetVehicleRef(ours) == car) g_pimpOwn = car;
    void* theirs = CarOf(helper);
    if (theirs && Field<void*>(theirs, 0x5A0) != helper) theirs = nullptr;  // its own wheel only
    bool swapped = theirs && car == GetVehicleRef(theirs);
    if (op == 0x00F4) {  // LOCATE_CHAR_IN_CAR_CHAR_2D $PLAYER who x y
        void* who = GetPed(Int(1));
        if (!who) return -1;
        CVector at = Pos(who);
        bool girl = Float(2) == 7.0f && Int(1) == Local(script, kPimpGirls + Local(script, kPimpGirl));
        bool oursNear = ours && Within(Pos(ours), at, Float(2), Float(3), 0.0f);
        bool theirsNear = theirs && Within(Pos(theirs), at, Float(2), Float(3), 0.0f);
        if (girl) {  // whose car takes her: ours first
            if (oursNear && g_pimpOwn >= 0 && ours == GetVehicle(g_pimpOwn) && car != g_pimpOwn) {
                car = g_pimpOwn;
            } else if (!oursNear && theirsNear && !swapped) {
                car = GetVehicleRef(theirs);
                LOGI("Joint pimp job: the other player's car picks the girl up");
                return 1;
            }
        }
        if (car == g_pimpOwn || !swapped) return -1;
        return theirsNear ? 1 : 0;
    }
    if (!swapped) return -1;
    if (op == 0x00DB && Int(1) == car) return 1;  // IS_CHAR_IN_CAR $PLAYER 40@
    if (op == 0x00F2 || op == 0x0104) {          // LOCATE_CHAR_ANY_MEANS_CHAR_2D/3D $PLAYER who: by its player
        void* who = GetPed(Int(1));
        if (!who) return -1;
        return Within(Pos(theirs), Pos(who), Float(2), Float(3), op == 0x0104 ? Float(4) : 0.0f) ? 1 : 0;
    }
    return -1;
}

// SHRANGE's round 3 asks IS_CHAR_SHOOTING for a frame's new broken parts of the middle lane: one the other player just
// broke (PartnerHit) is our player's, not a rival's that fired meanwhile
uint64_t g_rangeHitMs = 0;
int RangeShooting(void* me) {
    if (!g_rangeHitMs || NowMs() - g_rangeHitMs > 250) return -1;
    if (Int(0) != GetPedRef(me)) return 0;
    g_rangeHitMs = 0;
    return 1;
}
int RangeLane(void* o) {  // a target part of our joint round: its lane, -1 none
    void* s = OwnMission();
    if (!Named(s, "shrange") || Helpers().empty()) return -1;
    int h = GetObjectRef(o);
    for (int i = 0; i < 24; ++i)
        if (Global(kRangeParts + (uint32_t)i * 4) == h) return i / 8;
    return -1;
}

int AnswerFor(void* script, uint16_t op, void* me, void* helper) {
    if (Named(script, "ambulan")) return Ambulance(script, op, me, helper);
    if (Named(script, "copcar")) return Police(op, me, helper);
    if (Named(script, "firetru")) return Fire(op, me, helper);
    if (Named(script, "stunt")) return Through(op, 0x0100, me, helper, true);
    if (Named(script, "burgjb")) return op == 0x0100 ? Through(op, 0x0100, me, helper, true) : Through(op, 0x00FE, me, helper, false);
    if (Named(script, "kicksta")) return Kickstart(script, op, me, helper);
    if (Named(script, "blood")) return BloodRing(op, me, helper);
    if (Named(script, "quarry")) return Quarry(script, op, helper);
    if (Named(script, "shrange")) return op == 0x02E0 ? RangeShooting(me) : -1;
    if (Named(script, "pimp")) return Pimp(script, op, me, helper);
    return -1;
}

// ---- joined to a PC's range: ours off, the owner's gun ours meanwhile (the PC's RangeJoined)
bool g_rangeJoined = false;
int g_rangeGun = 0;
std::pair<int, int> g_rangeOwn;  // ours of that slot before it (type, ammo)

void RangeGun(void* me, int gun) {
    if (gun == g_rangeGun) return;
    int h = GetPedRef(me);
    int model = -1;
    if (gun) {
        Cmd(0x0781).I(gun).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
        if (model > 0 && !game::ModelReady(model)) return;  // asked: again next frame
    }
    if (g_rangeGun) {
        Cmd(0x0555).I(h).I(g_rangeGun).Run();  // REMOVE_WEAPON_FROM_CHAR
        if (g_rangeOwn.first > 0) Cmd(0x01B2).I(h).I(g_rangeOwn.first).I(std::max(g_rangeOwn.second, 1)).Run();  // GIVE_WEAPON_TO_CHAR
    }
    g_rangeOwn = {0, 0};
    if (gun) {
        int slot = -1;
        Cmd(0x0782).I(gun).Out(&slot).Run();  // GET_WEAPONTYPE_SLOT
        if (slot >= 0 && slot < 13)
            g_rangeOwn = {Field<int32_t>(me, kWeapons + slot * kWeaponSize), Field<int32_t>(me, kWeapons + slot * kWeaponSize + kWeaponAmmo)};
        Cmd(0x01B2).I(h).I(gun).I(9999).Run();  // GIVE_WEAPON_TO_CHAR
        Cmd(0x01B9).I(h).I(gun).Run();          // SET_CURRENT_CHAR_WEAPON
        if (model > 0) game::ModelNotNeeded(model);
    }
    g_rangeGun = gun;
    LOGI("Joint range: gun %d", gun);
}

void RangeJoined(void* me) {
    uint8_t owner = jobOwner ? jobOwner() : 0xFF;
    bool on = owner != 0xFF && rangeJoinedTo && rangeJoinedTo(owner);
    if (!on && !g_rangeJoined) return;
    if (!on) {
        g_rangeJoined = false;
        Global(kRangeOn) = 0;
        RangeGun(me, 0);
        return;
    }
    g_rangeJoined = true;
    Global(kRangeOn) = 1;     // the clerk lets our shots be, and SHOOT starts no range of ours
    Global(kShootLatch) = 1;  // nor as our waiting one's clean-up lowers the range's flag
    if (void* s = OwnMission(); Named(s, "shrange") && Global(kRangeStage) == 0) Global(kRangeArea) = -1;  // ours waiting ends
    // the owner's gun while we are in its range's room: pistol, shotgun, Uzi, AK-47 by its level
    float x, y, z;
    int8_t area;
    int mode;
    bool there = players::StateOf(owner, x, y, z, area, mode) && area && Field<int8_t>(me, kArea) == area;
    int gun = there ? players::WeaponOf(owner) : 0;
    if (!there) RangeGun(me, 0);
    else if (gun == 22 || gun == 25 || gun == 28 || gun == 30) RangeGun(me, gun);
}

// ---- the burglary for two (the PC's Jobs.cpp): both carry things out of the houses into the one van. Who joined is let
// into the houses, keeps its own noise meter (the owner's on its screen is its own) and puts a thing down at the van's
// back with the button "Put it in" (the owner's BURGJB counts it, SIDE_LOOT). A thing either one lifts goes from the
// other's house too (SIDE_TAKEN), the residents woken in one game wake in the same house of the other (SIDE_ALARM). The
// burglary houses each game shuts by chance at its start are open in both while it is joint.
bool g_ownerWoke = false;
bool OwnBurglary(void*& s) {
    s = OwnMission();
    return Named(s, "burgjb") && !Helpers().empty();
}

uint8_t* g_interior = nullptr;  // g_interiorMan
void* (*HeldBy)(void*) = nullptr;  // CPed::GetEntityThatThisPedIsHolding
void* (*GetObject)(int) = nullptr;
bool g_houses = false;  // the burglary houses are open here for a joint burglary we joined
bool g_atVan = false;   // a thing in hand at the van's back
bool g_putAsked = false;
int g_stashed = -1;     // the thing put down there: into the van once let go
uint64_t g_stashedMs = 0;
struct Gone {
    int model;
    CVector at;
};
std::vector<Gone> g_gone;     // what the other player lifted: out of our houses too, as they are furnished
void* g_liftTold = nullptr;   // the last thing of ours told about

bool IsObject(void* e) { return e && (Field<uint8_t>(e, 0x5A) & 7) == 4; }
bool ObjectAlive(void* o) { return o && GetObjectRef && GetObject(GetObjectRef(o)) == o; }
uint8_t* Thing(int i) { return g_interior + kThings + i * 0x20; }
int ThingCount() { return g_interior ? std::clamp(Field<int32_t>(g_interior, kThingCount), 0, 32) : 0; }
int ThingModel(int i) { return Field<int32_t>(Thing(i), 8); }
CVector ThingPlace(int i) { return Field<CVector>(Thing(i), 0x10); }
void* ThingObject(int i) {  // its object while it is there: the record keeps the pointer of a house left
    void* o = Field<void*>(Thing(i), 0);
    return ObjectAlive(o) && Field<int16_t>(o, kModel) == ThingModel(i) ? o : nullptr;
}
bool Liftable(void* o) { return (Field<uint32_t>(o, kObjFlags) & 0x2000) != 0; }

void HideGone(void* me) {
    void* mine = HeldBy ? HeldBy(me) : nullptr;
    for (const Gone& g : g_gone)
        for (int i = 0; i < ThingCount(); ++i) {
            if (ThingModel(i) != g.model || Dist(ThingPlace(i), g.at) > 0.05f) continue;
            Thing(i)[0x1C] = 1;  // stolen: a house furnished again leaves it out
            void* o = ThingObject(i);
            if (!o || o == mine || !Liftable(o)) continue;
            Field<uint32_t>(o, kEntFlags) &= ~(0x80u | 1u);  // CEntity: bIsVisible, bUsesCollision
            Field<uint32_t>(o, kObjFlags) &= ~0x2000u;       // bIsLiftable
            LOGI("Joint burglary: a thing (model %d) the other player lifted is gone here too", g.model);
        }
}

// a thing of a house we hold, up from its place (not only walked to)
bool Lifted(void* me, int& model, CVector& at) {
    void* held = HeldBy ? HeldBy(me) : nullptr;
    if (!held) g_liftTold = nullptr;  // its place may hold the next thing
    if (!held || held == g_liftTold) return false;
    for (int i = 0; i < ThingCount(); ++i) {
        if (ThingObject(i) != held) continue;
        at = ThingPlace(i);
        if (Dist(Pos(held), at) < 0.3f) return false;
        g_liftTold = held;
        model = ThingModel(i);
        return true;
    }
    return false;
}

void* VanNear(const CVector& at) {
    void* best = nullptr;
    float bestDist = 20.0f;
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = GetVehicle(h);
        if (v && Field<int16_t>(v, kModel) == kBurglarVan && Dist(Pos(v), at) < bestDist) bestDist = Dist(Pos(v), at), best = v;
    }
    return best;
}

// who joined: a thing in hand at the van's back (6 m behind it, as BURGJB takes it of its player); true: put in now
bool StashAtVan(void* me) {
    void* held = HeldBy ? HeldBy(me) : nullptr;
    if (CarOf(me) || !IsObject(held) || !Liftable(held)) return false;
    void* van = VanNear(Pos(me));
    uint8_t* m = van ? Field<uint8_t*>(van, 0x18) : nullptr;
    if (!m) return false;
    CVector f = *(CVector*)(m + 0x10), back{Pos(van).x - f.x * 6.0f, Pos(van).y - f.y * 6.0f, Pos(van).z - f.z * 6.0f};
    if (!Within(Pos(me), back, 3.5f, 3.5f, 2.0f)) return false;
    g_atVan = true;
    if (g_stashed != -1 || !g_putAsked) return false;
    g_putAsked = false;
    g_stashed = GetObjectRef(held);
    g_stashedMs = NowMs();
    LOGI("Joint burglary: our thing (model %d) into the van", Field<int16_t>(held, kModel));
    return true;
}

// The residents wake at a full meter or when one is shot at or hurt. Who joined keeps BURGJB's meter of its own player:
// the sound level where it stands, x1.6, what is over 20 heaps up, 1% fades a frame. Full for 0.2 s or a resident up:
// woken, 10 s to get out of the house, then 3 stars. The owner's own is BURGJB's.
float g_noise = 0.0f;
uint64_t g_fullMs = 0, g_wokeMs = 0;
int g_left = -1;
bool g_noiseOn = false;  // our meter in place of the owner's on the screen

bool HasText(const char* key) {  // the BURGLAR table's lines: there with the owner's texts (mission-text), else none
    const int16_t* t = game::GxtByKey(key, std::string());
    return t && t[0];
}
void Print(const char* key, int ms) {
    if (HasText(key)) Cmd(0x00BB).S(key).I(ms).I(1).Run();  // PRINT
}
void QuietDown() {
    if (g_noise > 0.0f || g_wokeMs || g_fullMs) Global(kNoiseMeter) = 0, Global(kResidentUp) = 0;
    g_noise = 0.0f, g_fullMs = 0, g_wokeMs = 0, g_left = -1;
    g_noiseOn = false;
}

bool Noise(void* me) {
    int residents = 0;
    Cmd(0x0926).I(kBrains).Out(&residents).Run();  // GET_NUMBER_OF_INSTANCES_OF_STREAMED_SCRIPT: the residents' brains
    if (Field<int8_t>(me, kArea) == 0 || residents <= 0 || !Cmd(0x0867).I(0).Run()) {  // IS_PROCEDURAL_INTERIOR_ACTIVE
        QuietDown();
        return false;
    }
    uint64_t now = NowMs();
    if (g_wokeMs) {
        int left = 10 - (int)((now - g_wokeMs) / 1000);
        if (left == g_left || left < 0) return false;
        g_left = left;
        if (left == 0) {
            if (!Cmd(0x010F).I(0).I(4).Run()) Cmd(0x010E).I(0).I(3).Run();  // IS_WANTED_LEVEL_GREATER, ALTER_WANTED_LEVEL_NO_DROP
            Print("BURG60", 5000);
        } else {
            if (const char* key = left > 1 ? "BURG58" : "BURG59"; HasText(key)) Cmd(0x01E4).S(key).I(left).I(1000).I(1).Run();  // PRINT_WITH_NUMBER
        }
        return false;
    }
    g_noiseOn = true;
    float level = 0.0f;
    CVector p = Pos(me);
    Cmd(0x0855).I(-1).F(p.x).F(p.y).F(p.z).Out((int32_t*)&level).Run();  // GET_SOUND_LEVEL_AT_COORDS
    level = std::isfinite(level) ? level * 1.6f : 0.0f;
    if (level > 20.0f) g_noise += level - 20.0f;
    g_noise = std::min(g_noise * 0.99f, 1000.0f);
    int32_t& meter = Global(kNoiseMeter);
    meter = std::clamp((int)g_noise, 0, 100);
    g_fullMs = meter >= 100 ? (g_fullMs ? g_fullMs : now) : 0;
    if ((!g_fullMs || now - g_fullMs <= 200) && Global(kResidentUp) != 1) return false;
    g_wokeMs = now, g_left = -1;  // the brains heard it
    g_noise = 0.0f, meter = 0;
    g_noiseOn = false;
    Print("BURG55", 5000);
    LOGI("Joint burglary: the residents woke for us");
    return true;
}

// A burglary house with the game's second burglary bit (0x1000 of its flags) is shut for good at each game's start half
// the time: its hours come out as none, in each game its own. While a burglary is joint those houses are open in both;
// their hours come back after it. CEntryExit of this build: 0x40 bytes, its flags 0x30, its hours 0x34 and 0x35, its
// door's rectangle 0x08 (the PC's with a 64-bit link at 0x38).
struct Opened {
    int slot;
    float x, y;
};
std::vector<Opened> g_opened;
bool g_allOpen = false;
uint64_t g_openScanMs = 0;
void OpenAllHouses(bool on) {
    auto** slotOf = (uint8_t**)game::Address(game::Unexported::ENEX_POOL);
    uint8_t* pool = slotOf ? *slotOf : nullptr;
    if (!pool) return;
    uint8_t* objects = Field<uint8_t*>(pool, 0);
    const int8_t* byteMap = Field<const int8_t*>(pool, 8);
    int size = std::min(Field<int32_t>(pool, 0x10), 4096);
    if (!objects || !byteMap) return;
    auto middle = [&](int i, float& x, float& y) {
        const float* r = (const float*)(objects + i * 0x40 + 0x08);
        x = (r[0] + r[2]) * 0.5f, y = (r[1] + r[3]) * 0.5f;
    };
    if (!on) {
        if (!g_allOpen) return;
        g_allOpen = false;
        for (const Opened& o : g_opened) {
            float x, y;
            uint8_t* h = objects + o.slot * 0x40 + 0x34;
            if (o.slot >= size || byteMap[o.slot] < 0 || h[1] != 24) continue;
            middle(o.slot, x, y);
            if (std::fabs(x - o.x) < 1.0f && std::fabs(y - o.y) < 1.0f) h[1] = 0;
        }
        g_opened.clear();
        return;
    }
    if (g_allOpen && NowMs() - g_openScanMs < 500) return;  // a door comes and goes with its house's building, rolled anew
    g_allOpen = true;
    g_openScanMs = NowMs();
    for (int i = 0; i < size; ++i) {
        uint8_t* e = objects + i * 0x40;
        uint8_t* h = e + 0x34;
        if (byteMap[i] < 0 || !(Field<uint16_t>(e, 0x30) & 0x1000) || h[0] != 0 || h[1] != 0) continue;
        h[1] = 24;
        Opened o{i, 0.0f, 0.0f};
        middle(i, o.x, o.y);
        g_opened.push_back(o);
    }
}

void BurglaryUpdate(void* me) {
    void* own = nullptr;
    bool burglary = joined && joined("burgjb"), owning = OwnBurglary(own);
    if (burglary != g_houses) {
        if (burglary || !Named(OwnMission(), "burgjb")) Cmd(0x09E6).I(burglary ? 1 : 0).Run();  // ENABLE_BURGLARY_HOUSES
        g_houses = burglary;
        LOGI("Burglary houses %s here for the joint burglary", burglary ? "open" : "shut");
    }
    OpenAllHouses(burglary || owning);
    if (g_stashed != -1) {
        void* o = GetObject(g_stashed);
        if (!o || HeldBy(me) != o || NowMs() - g_stashedMs > 5000) {
            if (o) Cmd(0x0108).I(g_stashed).Run();  // DELETE_OBJECT: into the van
            g_stashed = -1;
        }
    }
    g_atVan = false;
    if (!burglary && !owning) {
        if (!burglary) QuietDown();
        g_gone.clear(), g_liftTold = nullptr, g_putAsked = false;
        return;
    }
    HideGone(me);
    int model = 0;
    CVector at;
    if (Lifted(me, model, at) && sendBurglary) sendBurglary(SIDE_TAKEN, model, at.x, at.y, at.z);
    if (burglary && Noise(me) && sendBurglary) {
        CVector p = Pos(me);
        sendBurglary(SIDE_ALARM, 0, p.x, p.y, p.z);
    }
    if (burglary && StashAtVan(me) && sendBurglary) sendBurglary(SIDE_LOOT, 0, 0.0f, 0.0f, 0.0f);
    if (!g_atVan) g_putAsked = false;
}

}  // namespace

// Big Smoke's Cash (the PC's Courier.cpp): BCESAR2 and BCESAR3, streamed scripts of the host's game only. Their checks of
// its player near a place, the courier or a bag take a partner there too, and what they pay their player goes to the
// partners within 300 m as well (G_MONEY's share).
bool CourierThread(void* s) { return Named(s, "bcesar2") || Named(s, "bcesar3"); }

int CourierAnswer(uint16_t op, void* me) {
    if (op != 0x00EC && op != 0x00FE && op != 0x00F2 && op != 0x0104 && op != 0x0205 && op != 0x0474) return -1;
    if (Int(0) != GetPedRef(me)) return -1;
    CVector at;
    float x, y, z = 0.0f;
    if (op == 0x00EC) {  // LOCATE_CHAR_ANY_MEANS_2D: a place
        at = {Float(1), Float(2), 0.0f}, x = Float(3), y = Float(4);
    } else if (op == 0x00FE) {  // ..._3D
        at = {Float(1), Float(2), Float(3)}, x = Float(4), y = Float(5), z = Float(6);
    } else {  // ..._CHAR_2D, _CHAR_3D, _CAR_3D, _OBJECT_3D: the courier, his car, a bag
        static auto getObject = game::Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
        void* e = op == 0x00F2 || op == 0x0104 ? GetPed(Int(1)) : op == 0x0205 ? GetVehicle(Int(1)) : getObject ? getObject(Int(1)) : nullptr;
        if (!e) return -1;
        at = Pos(e), x = Float(2), y = Float(3);
        if (op != 0x00F2) z = Float(4);
    }
    for (auto& [id, peer] : net::Net().Peers()) {
        int h = id != net::Net().MyId() ? players::HandleOf(id) : -1;
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        if (ped && !players::Dead(id) && Within(Pos(ped), at, x, y, z)) return 1;
    }
    return -1;
}

void CourierAfter(uint16_t op, void* me) {
    if (op != 0x0109) return;  // ADD_SCORE $PLAYER money
    int32_t paid = Int(1);
    if (paid <= 0) return;
    for (auto& [id, peer] : net::Net().Peers()) {
        int h = id != net::Net().MyId() ? players::HandleOf(id) : -1;
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        if (!ped || Dist(Pos(ped), Pos(me)) > 300.0f) continue;
        Writer w(proto::G_MONEY);
        w.U8(4);  // OP_SHARE
        w.U8(id);
        w.I32(paid);
        net::Net().Send(proto::CH_RELIABLE, w);
        LOGI("Big Smoke's courier paid $%d: the same to player %d", paid, id);
    }
}

// Its vehicles and QUARRY's "Destroy" dumper take damage from the player only (SET_CAR_ONLY_DAMAGED_BY_PLAYER: CPhysical's
// bInvulnerable, bit 6 of +0x66 here, read by CVehicle::CanVehicleBeDamaged): another player's car ramming it or its
// bullets count as our player's. The courier's Patriot is BCESAR2's 26@ and its Sanchez BCESAR3's 17@ (the streamed
// scripts keep their locals here); the dumper is QUARRY's 91@ (99@ here) while 34@ (42@) is 16.
void* Thread(const char* name) {
    for (void* s = g_active ? *g_active : nullptr; s; s = Field<void*>(s, 0x00))
        if (Named(s, name)) return s;
    return nullptr;
}
bool CourierVehicle(void* v) {
    if (void* s = Thread("bcesar2"); s && GetVehicle(Local(s, 26)) == v) return true;
    if (void* s = Thread("bcesar3"); s && GetVehicle(Local(s, 17)) == v) return true;
    return false;
}
bool QuarryTarget(void* v) {
    void* s = OwnMission();
    return Named(s, "quarry") && !Helpers().empty() && Local(s, kQuarryStage) == 16 && GetVehicle(Local(s, 99)) == v;
}
bool (*o_canBeDamaged)(void*, void*, int, uint8_t*) = nullptr;
bool HookCanBeDamaged(void* v, void* damager, int weapon, uint8_t* fire) {
    uint8_t& flags = Field<uint8_t>(v, 0x66);
    bool asPlayers = damager && (flags & 0x40) && FindPlayerPed && net::Net().Online() && players::CopyOf(damager) >= 0 &&
                     ((net::Net().IsHost() && CourierVehicle(v)) || QuarryTarget(v));
    if (!asPlayers) return o_canBeDamaged(v, damager, weapon, fire);
    flags &= ~0x40;
    bool r = o_canBeDamaged(v, damager, weapon, fire);
    flags |= 0x40;
    return r;
}

bool Watched(void* script) {
    if (script && net::Net().IsHost() && CourierThread(script)) return true;
    if (!helpers || helpers().empty() || !script) return false;
    return Field<uint8_t>(script, 0x12C) || (Named(script, "valet") && Global(kValetShift) == 1);
}

int32_t* Before(void* script, uint16_t op, const uint8_t* ip, int32_t& was) {
    if (op != 0x01E9 && op != 0x01EA && op != 0x05CA && op != 0x05E2 && op != 0x0227 && op != 0x0224) return nullptr;
    void* me = FindPlayerPed(-1);
    if (!me) return nullptr;
    if (Named(script, "blood")) {
        int32_t now = 0;
        int32_t* var = BloodBefore(script, op, ip, now);
        if (var) was = *var, *var = now;
        return var;
    }
    for (void* helper : Helpers()) {
        int32_t* var = nullptr;
        int32_t now = 0;
        if (Named(script, "ambulan") && (var = AmbulanceBefore(script, op, ip, helper))) now = g_taken[Local(script, kPatient)];
        else if (Named(script, "copcar") && (var = PoliceBefore(script, op, ip, me, helper))) now = GetPedRef(helper);
        if (!var) continue;
        was = *var;
        *var = now;
        return var;
    }
    return nullptr;
}

int Answer(void* script, uint16_t op) {
    void* me = FindPlayerPed(-1);
    if (!me) return -1;
    if (CourierThread(script)) return CourierAnswer(op, me);
    if (Named(script, "valet")) {  // IS_CHAR_IN_CAR and LOCATE_CHAR_ANY_MEANS_CAR_3D of its player: its clean-up spares theirs
        if (op != 0x00DB && op != 0x0205) return -1;
        void* v = GetVehicle(Int(1));
        if (!v || Int(0) != GetPedRef(me)) return -1;
        for (void* helper : Helpers())
            if (op == 0x00DB ? CarOf(helper) == v : Within(Pos(helper), Pos(v), Float(2), Float(3), Float(4))) return 1;
        return -1;
    }
    if (op != 0x0106 && op != 0x00F4 && op != 0x0103 && op != 0x00F2 && op != 0x0202 && op != 0x0205 && op != 0x0100 && op != 0x00FE &&
        op != 0x00DD && op != 0x0021 && op != 0x0023 && op != 0x02E0 && op != 0x00DB && op != 0x0104 && op != 0x0471)
        return -1;
    int answer = -1;  // yes from any of them, else no from any
    for (void* helper : Helpers()) {
        int a = AnswerFor(script, op, me, helper);
        if (a > 0) return a;
        if (a == 0) answer = 0;
    }
    return answer;
}

// GET_DRIVER_OF_CAR of the guest's car: the other player drives it for us (a "stolen" car otherwise, dropped);
// GET_CAR_CHAR_IS_USING $PLAYER_ACTOR: its valets keep off the car the other player takes too
void After(void* script, uint16_t op, const uint8_t* ip) {
    void* me = FindPlayerPed(-1);
    if (me && CourierThread(script)) return CourierAfter(op, me);
    if (!Named(script, "valet") || (op != 0x046C && op != 0x0811)) return;
    int32_t first = 0;
    int32_t* out = game::ArgVar(script, game::NextArg(ip));
    if (!me || !out || !game::ArgValue(script, ip, first)) return;
    for (void* helper : Helpers()) {
        if (op == 0x046C && first == Global(kValetCar) && *out == GetPedRef(helper)) *out = GetPedRef(me);
        else if (op == 0x0811 && first == GetPedRef(me) && *out == -1) Cmd(0x0811).I(GetPedRef(helper)).Out(out).Run();
    }
}

void PartnerHit(void* object, bool wasVisible) {
    if (wasVisible && !(Field<uint32_t>(object, kEntFlags) & 0x80) && RangeLane(object) == 1) g_rangeHitMs = NowMs();  // broken
}

void Stashed(uint8_t from) {
    void* s = nullptr;
    if (!OwnBurglary(s)) return;
    int32_t& things = Local(s, kVanThings);
    things += 1;
    Cmd(0x097A).F(-1000.0f).F(-1000.0f).F(-1000.0f).I(1058).Run();  // REPORT_MISSION_AUDIO_EVENT_AT_POSITION: as BURGJB's
    chat::Add(Format(TR("%s кладёт вещь в фургон. Вещей в фургоне: %d.", "%s puts a thing into the van. Things in it: %d."),
                     net::Net().PeerName(from).c_str(), things),
              kSystem);
    LOGI("Joint burglary: the other player's thing into our van (%d)", things);
}

void Alarm(float x, float y, float z) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    void* s = nullptr;
    if (!me || !std::isfinite(x + y + z) || Dist(Pos(me), {x, y, z}) > 50.0f) return;  // another house
    if (OwnBurglary(s)) {  // its heap full: BURGJB's meter and the residents' brains do the rest
        if (Local(s, kInHouse) != 1 || Local(s, kWoke) == 1 || Global(kResidentUp) == 1) return;
        float full = 150.0f;
        memcpy(LocalVar(s, kNoiseHeap), &full, 4);
    } else if (g_houses && !g_wokeMs) {  // who joined: ours full
        g_noise = 150.0f;
    } else {
        return;
    }
    LOGI("Joint burglary: the residents woke for the other player in our house too");
}

void Taken(int model, float x, float y, float z) {
    if (!std::isfinite(x + y + z) || g_gone.size() >= 256) return;
    g_gone.push_back({model, {x, y, z}});
}

bool PutShown() { return g_atVan && g_stashed == -1; }
void Put() { g_putAsked = true; }

int OwnNoise() { return g_noiseOn ? std::clamp((int)g_noise, 0, 100) : -1; }

void Install() {
    using game::Fn;
    g_space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_params = (const int32_t*)game::Addr("ScriptParams");
    g_active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetVehicle = Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetVehicleRef = Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    GetObjectRef = Fn<int (*)(void*)>("_ZN6CPools12GetObjectRefEP7CObject");
    LocalVar = Fn<int32_t* (*)(void*, uint32_t)>("_ZN14CRunningScript25GetPointerToLocalVariableEj");
    g_interior = (uint8_t*)game::Addr("g_interiorMan");
    game::Hook("_ZN8CVehicle19CanVehicleBeDamagedEP7CEntity11eWeaponTypePh", (void*)HookCanBeDamaged, (void**)&o_canBeDamaged);
    HeldBy = Fn<void* (*)(void*)>("_ZN4CPed29GetEntityThatThisPedIsHoldingEv");
    GetObject = Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    if (!g_interior || !HeldBy || !GetObject || !g_space || !g_params || !g_active || !FindPlayerPed || !GetPed || !GetVehicle || !GetPedRef || !GetVehicleRef || !GetObjectRef ||
        !LocalVar) {
        LOGE("joint jobs: a part of the game is missing, who joins ours only rides along");
        FindPlayerPed = nullptr;
    }
}

void Update() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || !net::Net().Online()) return;
    RangeJoined(me);
    BurglaryUpdate(me);
    if (OwnMission() == nullptr || !Named(OwnMission(), "pimp")) g_pimpOwn = -1;  // a pimp job of ours with others no more
    // our residents woke while our player is in a house: told once, those of the same house there wake too
    void* s = nullptr;
    bool woke = OwnBurglary(s) && Local(s, kInHouse) == 1 && (Local(s, kWoke) == 1 || Global(kResidentUp) == 1);
    if (woke && !g_ownerWoke && sendAlarm) {
        CVector p = Pos(me);
        sendAlarm(p.x, p.y, p.z);
    }
    g_ownerWoke = woke;
    if (g_taken.size() > 32) g_taken.clear();
}

// The world goes: its entrances are made anew with their own hours, the range's gun goes with its weapons (the PC's
// jobs::WorldLoaded); the houses open again for a joint burglary still on (BurglaryUpdate), its things' handles are the
// old world's
void OnWorldGone() {
    g_allOpen = false;
    g_opened.clear();
    g_rangeJoined = false, g_rangeGun = 0, g_rangeOwn = {0, 0};
    g_taken.clear();
    g_stashed = -1;
    g_liftTold = nullptr;
    g_houses = false, g_atVan = false, g_putAsked = false;
    g_pimpOwn = -1;
}

void Clear() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (me && g_rangeJoined) {
        Global(kRangeOn) = 0;
        RangeGun(me, 0);
    }
    g_rangeJoined = false, g_rangeGun = 0, g_rangeOwn = {0, 0};
    g_taken.clear();
    g_seatsOfTheirs = g_kickByHelper = g_ownerWoke = false;
    g_pimpOwn = -1;
    g_rangeHitMs = 0;
    if (me) {
        if (g_houses && !Named(OwnMission(), "burgjb")) Cmd(0x09E6).I(0).Run();  // ENABLE_BURGLARY_HOUSES off
        OpenAllHouses(false);
        QuietDown();
    }
    g_houses = false, g_atVan = false, g_putAsked = false, g_stashed = -1;
    g_gone.clear(), g_liftTold = nullptr;
}

}  // namespace coop::jointjobs

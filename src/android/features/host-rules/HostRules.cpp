#include "features/host-rules/HostRules.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <strings.h>
#include <utility>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/game/Radar.h"
#include "shared/game/Streaming.h"
#include "shared/game/Ropes.h"
#include "shared/game/Script.h"
#include "shared/net/Session.h"

namespace coop::hostrules {

bool (*missionSending)() = nullptr;
int (*objectiveAnswer)(uint16_t, const int32_t*) = nullptr;
void (*afterCommand)(void*, uint16_t, const uint8_t*) = nullptr;
bool (*jointWatched)(void*) = nullptr;
int32_t* (*jointBefore)(void*, uint16_t, const uint8_t*, int32_t&) = nullptr;
int (*jointAnswer)(void*, uint16_t) = nullptr;
void (*jointAfter)(void*, uint16_t, const uint8_t*) = nullptr;
bool (*tableBusy)() = nullptr;
bool (*partnerHolds)(void*, game::CVector*) = nullptr;
void (*scmObjectMoves)(int) = nullptr;
void (*craneMoves)(int) = nullptr;
void (*missionWanted)(bool, uint8_t) = nullptr;
void (*missionTune)(uint16_t) = nullptr;
void (*cameraTaken)() = nullptr;
void (*credits)(bool) = nullptr;
bool (*missionThread)(void*) = nullptr;
bool (*joinedValet)() = nullptr;
bool (*ownStoryStart)(void* script) = nullptr;
void (*noteThread)() = nullptr;
void* (*storyMission)() = nullptr;
uint16_t (*objectId)(void*) = nullptr;

namespace {

using game::CVector;
using game::Field;

// CRunningScript of this build (CRunningScript::Init, UpdateCompareFlag, CollectParameters, GetPointerToLocalVariable):
// the current command's place 0x20 (the parameters, once the command's number is read), the condition 0x115, the
// and/or state 0x120, NOT 0x122, a mission 0x12C
constexpr int kIp = 0x20, kCond = 0x115, kAndOr = 0x120, kNot = 0x122, kIsMission = 0x12C;
constexpr uint32_t kActor = 12;      // $PLAYER_ACTOR: 12 in mainv1.scm too (tools/scm_map.py)
constexpr uint32_t kNoiseVar = 32288;  // "Home Invasion"'s noise meter: the PC's $26820 in mainv1.scm
enum : uint8_t { ENV_AREA51 = 1, ENV_CARRIER = 2, ENV_DARK = 3, ENV_FIRE = 4, ENV_ALARM = 5, ENV_ROPE = 6 };
constexpr int32_t kAlarmStart = 1161, kAlarmStop = 1162;
enum : uint8_t { FX_MAKE = 1, FX_PLAY = 2, FX_STOP = 3, FX_PLAY_KILL = 4, FX_KILL = 5 };
enum : uint8_t { AIM_PED = 1, AIM_ENTER = 2, AIM_THROW = 3 };

using Handler = int8_t (*)(void*, int);
constexpr const char* kRanges[] = {
    "_ZN14CRunningScript20ProcessCommands0To99Ei",       "_ZN14CRunningScript23ProcessCommands100To199Ei",
    "_ZN14CRunningScript23ProcessCommands200To299Ei",    "_ZN14CRunningScript23ProcessCommands300To399Ei",
    "_ZN14CRunningScript23ProcessCommands400To499Ei",    "_ZN14CRunningScript23ProcessCommands500To599Ei",
    "_ZN14CRunningScript23ProcessCommands600To699Ei",    "_ZN14CRunningScript23ProcessCommands700To799Ei",
    "_ZN14CRunningScript23ProcessCommands800To899Ei",    "_ZN14CRunningScript23ProcessCommands900To999Ei",
    "_ZN14CRunningScript25ProcessCommands1000To1099Ei",  "_ZN14CRunningScript25ProcessCommands1100To1199Ei",
    "_ZN14CRunningScript25ProcessCommands1200To1299Ei",  "_ZN14CRunningScript25ProcessCommands1300To1399Ei",
    "_ZN14CRunningScript25ProcessCommands1400To1499Ei",  "_ZN14CRunningScript25ProcessCommands1500To1599Ei",
    "_ZN14CRunningScript25ProcessCommands1600To1699Ei",  "_ZN14CRunningScript25ProcessCommands1700To1799Ei",
    "_ZN14CRunningScript25ProcessCommands1800To1899Ei",  "_ZN14CRunningScript25ProcessCommands1900To1999Ei",
    "_ZN14CRunningScript25ProcessCommands2000To2099Ei",  "_ZN14CRunningScript25ProcessCommands2100To2199Ei",
    "_ZN14CRunningScript25ProcessCommands2200To2299Ei",  "_ZN14CRunningScript25ProcessCommands2300To2399Ei",
    "_ZN14CRunningScript25ProcessCommands2400To2499Ei",  "_ZN14CRunningScript25ProcessCommands2500To2599Ei",
    "_ZN14CRunningScript23ProcessCommands2600ToExEi",  // this build's own commands too (its touch buttons, 0x0A51-0x0A53)
};
constexpr size_t kRangeCount = sizeof kRanges / sizeof kRanges[0];
Handler g_orig[kRangeCount] = {};

uint8_t* g_space = nullptr;            // CTheScripts::ScriptSpace
void* const* g_active = nullptr;       // CTheScripts::pActiveScripts
int32_t* g_params = nullptr;           // ScriptParams: what the command just read
void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
int32_t* (*LocalVar)(void*, uint32_t) = nullptr;  // CRunningScript::GetPointerToLocalVariable
void (*UpdateCompareFlag)(void*, uint8_t) = nullptr;
void (*CollectParameters)(void*, int16_t) = nullptr;
void (*StoreParameters)(void*, int16_t) = nullptr;
void (*ReadTextLabel)(void*, char*, uint8_t) = nullptr;  // CRunningScript::ReadTextLabelFromScript
void* (*GetObject)(int) = nullptr;
std::map<uint8_t, uint16_t> g_aims;  // a partner: the person its player aims at
std::map<uint8_t, uint64_t> g_enterMs;  // a partner: when its player pressed its enter key last
uint64_t g_partnerLoudMs = 0;

int32_t& Actor() { return *(int32_t*)(g_space + kActor); }

using game::ArgValue;
using game::NextArg;
float ArgFloat(void* script, const uint8_t* a) {
    int32_t v = 0;
    float f = 0.0f;
    if (ArgValue(script, a, v)) memcpy(&f, &v, 4);
    return f;
}
std::string StringAt(const uint8_t* a) {
    if (a[0] == 0x0E) return std::string((const char*)a + 2, a[1]);
    if (a[0] == 0x09) return std::string((const char*)a + 1, strnlen((const char*)a + 1, 8));
    if (a[0] == 0x0F) return std::string((const char*)a + 1, strnlen((const char*)a + 1, 16));
    return {};
}

// a person by its kind: 3 our player, 2 a person of the network
bool PersonRef(int handle, uint8_t& kind, uint16_t& id) {
    void* p = GetPed(handle);
    if (!p) return false;
    if (p == FindPlayerPed(-1)) kind = 3, id = net::Net().MyId();
    else if (uint16_t n = peds::NetIdOf(p)) kind = 2, id = n;
    else return false;
    return true;
}

// ---- what the partners repeat
void SendFace(bool talk, int handle, int ms) {
    uint8_t kind;
    uint16_t id;
    if (!PersonRef(handle, kind, id)) return;
    Writer w(proto::G_MISSION_FACE);
    w.U8(kind);
    w.U16(id);
    w.I32(talk ? std::max(ms, 1) : 0);
    net::Net().Send(proto::CH_RELIABLE, w);
}

void SendLookAt(const int32_t* p) {
    uint8_t kind, tkind;
    uint16_t id, tid;
    if (!PersonRef(p[0], kind, id) || !PersonRef(p[1], tkind, tid)) return;
    Writer w(proto::G_MISSION_LOOK_AT);
    w.U8(kind);
    w.U16(id);
    w.U8(tkind);
    w.U16(tid);
    w.I32(p[2]);
    net::Net().Send(proto::CH_RELIABLE, w);
}

// the doors of its cars (the van's back doors of "Home Invasion"): each car's last word per door, again for a copy that
// came back under another id
struct DoorCommand {
    uint16_t op;
    int32_t door, more;
};
struct CarDoors {
    std::vector<DoorCommand> commands;
    uint16_t sentTo = 0;
};
std::map<int, CarDoors> g_carDoors;
void SendCarDoors(int handle, CarDoors& cd) {
    void* v = GetVehicle(handle);
    uint16_t id = v ? vehicles::KnownId(v) : 0;
    if (!id) return;
    for (const DoorCommand& c : cd.commands) {
        Writer w(proto::G_CAR_DOOR);
        w.U16(id);
        w.U16(c.op);
        w.I32(c.door);
        w.I32(c.more);
        net::Net().Send(proto::CH_RELIABLE, w);
    }
    cd.sentTo = id;
}
void SendCarDoor(uint16_t op, const int32_t* p) {
    CarDoors& cd = g_carDoors[p[0]];
    DoorCommand c{op, op == 0x0508 ? 0 : p[1], op == 0x0689 || op == 0x08A6 ? p[2] : 0};
    if (op == 0x0508) cd.commands.clear();
    else
        cd.commands.erase(std::remove_if(cd.commands.begin(), cd.commands.end(), [&](const DoorCommand& o) { return o.door == c.door; }),
                          cd.commands.end());
    cd.commands.push_back(c);
    SendCarDoors(p[0], cd);
}

void SendIfp(bool on, const std::string& name) {
    if (name.empty()) return;
    Writer w(proto::G_MISSION_IFP);
    w.U8(on ? 1 : 0);
    w.Str(name, 32);
    net::Net().Send(proto::CH_RELIABLE, w);
}

int32_t ResolvedModel(int32_t m) {  // a script's object model below 0: an index into CTheScripts::UsedObjectArray (0x1C each)
    static auto* used = (const uint8_t*)game::Addr("_ZN11CTheScripts15UsedObjectArrayE");
    return m < 0 && m > -395 && used ? *(const int32_t*)(used + (size_t)(-m) * 0x1C + 0x18) : m;
}
void SendNoCollide(const int32_t* p) {
    uint8_t kind;
    uint16_t id;
    if (!PersonRef(p[6], kind, id)) return;
    const auto* f = (const float*)p;
    Writer w(proto::G_PED_NO_COLLIDE);
    w.U8(kind);
    w.U16(id);
    w.Vec({f[0], f[1], f[2]});
    w.F32(f[3]);
    w.I32(ResolvedModel(p[4]));
    w.U8(p[5] ? 1 : 0);
    net::Net().Send(proto::CH_RELIABLE, w);
}

// its command on a car a partner drives (the car is that game's): there it runs
void SendCarCommand(uint16_t op, const int32_t* p) {
    void* v = GetVehicle(p[0]);
    uint16_t id = v ? vehicles::KnownId(v) : 0;
    if (!id || vehicles::OwnedByUs(id)) return;
    Writer w(proto::G_VEH_SCRIPT);
    w.U16(id);
    w.U8(vehicles::OwnerOf(id));
    w.U16(op);
    if (op == 0x0683) {  // ATTACH_CAR_TO_CAR: the car it goes on by its net id, its place, the angles after them
        void* on = GetVehicle(p[1]);
        uint16_t carrier = on ? vehicles::KnownId(on) : 0;
        if (!carrier) return;
        w.I32(carrier);
        for (int i = 2; i < 8; ++i) w.I32(p[i]);
    } else {
        for (int i = 1; i < 4; ++i) w.I32(p[i]);
    }
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI("The mission's command %04X on car %04X goes to its driver's game", op, id);
}

void SendEnv(uint8_t kind, int32_t a, int32_t b) {
    Writer w(proto::G_MISSION_ENV);
    w.U8(kind);
    w.I32(a);
    w.I32(b);
    net::Net().Send(proto::CH_RELIABLE, w);
}

void SendFxMade(void* script, uint16_t op, const uint8_t* ip) {
    int32_t handle = g_params[0];  // the command stored it here last
    const uint8_t* a = ip;
    std::string name = StringAt(a);
    if (name.empty()) return;
    a = NextArg(a);
    uint8_t kind = 0;
    uint16_t id = 0;
    if (op != 0x064B) {
        int32_t e = -1;
        if (!ArgValue(script, a, e)) return;
        a = NextArg(a);
        if (op == 0x066B || op == 0x066C) {
            if (void* v = GetVehicle(e)) kind = 1, id = vehicles::KnownId(v);
        } else if (op == 0x0669 || op == 0x066A) {
            void* ped = GetPed(e);
            if (ped && ped == FindPlayerPed(-1)) kind = 3;
            else if (uint16_t n = ped ? peds::NetIdOf(ped) : 0) kind = 2, id = n;
        }
        if (!kind || (kind != 3 && !id)) return;  // not shared (an object's: not here yet)
    }
    bool direction = op == 0x066A || op == 0x066C || op == 0x066E;
    float v[6] = {};
    for (int i = 0; i < (direction ? 6 : 3); ++i) v[i] = ArgFloat(script, a), a = NextArg(a);
    int32_t flag = 0;
    ArgValue(script, a, flag);
    Writer w(proto::G_MISSION_FX);
    w.U8(FX_MAKE);
    w.I32(handle);
    w.U16(op);
    w.Str(name, 32);
    w.U8(kind);
    w.U16(id);
    for (float f : v) w.F32(f);
    w.U8(flag ? 1 : 0);
    net::Net().Send(proto::CH_RELIABLE, w);
}
void SendFx(uint8_t what) {
    Writer w(proto::G_MISSION_FX);
    w.U8(what);
    w.I32(g_params[0]);
    net::Net().Send(proto::CH_RELIABLE, w);
}

void After(void* script, uint16_t op, const uint8_t* ip, const std::string& text) {
    const int32_t* p = g_params;
    switch (op) {
        case 0x0967: case 0x0968: SendFace(op == 0x0967, p[0], p[1]); break;  // START_, STOP_CHAR_FACIAL_TALK
        case 0x05BF: SendLookAt(p); break;                                     // TASK_LOOK_AT_CHAR
        case 0x0657: case 0x0508: case 0x0689: case 0x068A: case 0x08A6: SendCarDoor(op, p); break;
        case 0x04ED: case 0x04EF: SendIfp(op == 0x04ED, text); break;          // REQUEST_, REMOVE_ANIMATION
        case 0x0985: SendNoCollide(p); break;  // SET_CHAR_USES_COLLISION_CLOSEST_OBJECT_OF_TYPE
        case 0x00AB: case 0x0175: case 0x0519: case 0x0683: SendCarCommand(op, p); break;
        case 0x07A8: SendEnv(ENV_AREA51, p[0], 0); break;   // SET_AREA51_SAM_SITE
        case 0x09E4: SendEnv(ENV_CARRIER, p[0], 0); break;  // SET_AIRCRAFT_CARRIER_SAM_SITE
        case 0x0924: SendEnv(ENV_DARK, p[0], p[1]); break;  // SET_DARKNESS_EFFECT
        case 0x093E: if (p[0] == Actor()) SendEnv(ENV_FIRE, p[1], 0); break;  // SET_CHAR_FIRE_DAMAGE_MULTIPLIER
        case 0x097A: if (p[3] == kAlarmStart || p[3] == kAlarmStop) SendEnv(ENV_ALARM, p[3], 0); break;
        case 0x064B: case 0x0669: case 0x066A: case 0x066B: case 0x066C: case 0x066D: case 0x066E: SendFxMade(script, op, ip); break;
        case 0x064C: SendFx(FX_PLAY); break;
        case 0x064E: SendFx(FX_STOP); break;
        case 0x064F: SendFx(FX_PLAY_KILL); break;
        case 0x0650: case 0x0976: SendFx(FX_KILL); break;
        case 0x0394: if (missionTune) missionTune((uint16_t)p[0]); break;  // PLAY_MISSION_PASSED_TUNE
        case 0x0434: case 0x0435: if (credits) credits(op == 0x0434); break;  // START_CREDITS, STOP_CREDITS
        // POINT_CAMERA_AT_CAR, _CHAR, _POINT, ATTACH_CAMERA_TO_*, SET_CAMERA_IN_FRONT_OF_CHAR and BEHIND (the PC's
        // CameraTake): doors, stunt jumps and RC toys take the camera too, but not by a mission's command
        case 0x0158: case 0x0159: case 0x0160: case 0x0679: case 0x067A: case 0x067B: case 0x067C: case 0x067D:
        case 0x067E: case 0x0943: case 0x0944:
            if (cameraTaken) cameraTaken();
            break;
        case 0x0110: if (p[0] == 0 && missionWanted) missionWanted(true, 0xFF); break;  // CLEAR_WANTED_LEVEL
        case 0x010D: case 0x010E:  // ALTER_WANTED_LEVEL, _NO_DROP
            if (p[0] == 0 && missionWanted) missionWanted(false, (uint8_t)(std::clamp(p[1], 0, 6) | (op == 0x010E ? 0x80 : 0)));
            break;
        case 0x054E: peds::ForgetHit(GetPed(p[0])); break;          // CLEAR_CHAR_LAST_DAMAGE_ENTITY
        case 0x054F: vehicles::ForgetHit(GetVehicle(p[0])); break;  // CLEAR_CAR_LAST_DAMAGE_ENTITY
        case 0x0090: {  // CSET_VAR_INT_TO_LVAR_FLOAT $32288: "Home Invasion" just set its noise meter
            uint16_t var;
            memcpy(&var, ip + 1, 2);
            if (ip[0] == 0x02 && var == kNoiseVar && NowMs() - g_partnerLoudMs < 1500) *(int32_t*)(g_space + kNoiseVar) = 100;
            break;
        }
        default: break;
    }
}

// ---- its questions about its player, for the partners too
bool g_asking = false;
// the answer of the command at ip for that person, its handler again with $PLAYER_ACTOR standing for it (NOT off, or
// as written: the line as it stands)
bool Ask(void* script, Handler handler, int op, const uint8_t* ip, int32_t who, bool written = false) {
    uint8_t*& cur = Field<uint8_t*>(script, kIp);
    uint8_t& cond = Field<uint8_t>(script, kCond);
    uint16_t& andOr = Field<uint16_t>(script, kAndOr);
    uint8_t& notFlag = Field<uint8_t>(script, kNot);
    uint8_t* after = cur;
    uint8_t c = cond, n = notFlag;
    uint16_t a = andOr;
    int32_t own = Actor();
    Actor() = who;
    andOr = 0, cur = const_cast<uint8_t*>(ip);
    if (!written) notFlag = 0;
    g_asking = true;
    handler(script, op);
    g_asking = false;
    bool yes = cond != 0;
    Actor() = own;
    cur = after, cond = c, andOr = a, notFlag = n;
    return yes;
}

bool PartnerOf(uint8_t id) { return id != 0xFF && id != net::Net().MyId() && net::Net().Peers().count(id); }

// ---- single lines of missions (the PC's kSpots, MissionRules.cpp): the PC's places lined up in mainv1.scm command by
// command (tools/scm_map.py's way with the locals' numbers left out, 23.11.2026), as offsets from the mission's start
// (CRunningScript +0x18, the mission block at ScriptSpace + 270000; the command's own place, 2 before its parameters).
// Only lines whose sequel is safe for a player who is somewhere else. until: from a yes of another player on, the lines
// up to there go for that player. written: the line as it stands, NOT included, holds for some player. button: the
// button of that stretch (IS_BUTTON_PRESSED, or this build's IS_WIDGET_RELEASED of a touch button), answered by that
// player's enter key (G_PLAYER_AIM AIM_ENTER; anyKey: yes at once); hint: the help of that place, for it.
struct Spot {
    const char* mission;
    uint32_t at;
    uint16_t op;
    uint32_t until;
    bool written;
    uint32_t button = 0;
    bool anyKey = false;
    const char* hint = nullptr;
};
constexpr Spot kSpots[] = {
    // "Ice Cold Killa": the phone is taken by walking into it, by a player on foot
    {"synd4", 0x2B72, 0x00FE, 0, false},  // LOCATE_CHAR_ANY_MEANS_3D $PLAYER at the phone
    {"synd4", 0x2B98, 0x00DF, 0, true},   // NOT IS_CHAR_IN_ANY_CAR $PLAYER
    // "Interdiction": the contraband, "Green Goo": the jar, both taken by coming to them
    {"des3", 0x3713, 0x00FF, 0, false},  // LOCATE_CHAR_ON_FOOT_3D
    {"des10", 0xDE4, 0x00FE, 0, false},  // LOCATE_CHAR_ANY_MEANS_3D
    // "Black Project": the switch of the blast doors, and the panels of the SAM sites and the launch bay's door
    {"maf4", 0x373F, 0x0102, 0, false},  // LOCATE_STOPPED_CHAR_ON_FOOT_3D
    {"maf4", 0x593C, 0x0102, 0x599F, false},
    {"maf4", 0x5CA8, 0x0102, 0x5D1D, false},
    // "T-Bone Mendez": a package on the ground goes to who comes to it, its grabbing too (its touch button here)
    {"driv2", 0x12D8, 0x0474, 0x15E7, false, 0x131C, true},  // LOCATE_CHAR_ANY_MEANS_OBJECT_3D
    // "Dam and Blast": a charge on a generator, the host keeps its controls
    {"heist2", 0x348F, 0x00FF, 0x382C, false, 0x34F0, false, "HEI2_6"},  // LOCATE_CHAR_ON_FOOT_3D
    // "Amphibious Assault": the bug on the tanker (its touch button here)
    {"wuzi2", 0x1EE6, 0x00FF, 0x1F3E, false, 0x1F33},  // LOCATE_CHAR_ON_FOOT_3D
    // "Cop Wheels": a bike taken up the Packer's ramp by who rides it
    {"heist4", 0x16F2, 0x00DB, 0x191A, false},  // IS_CHAR_IN_CAR $PLAYER bike
    // "Vertical Bird": a guard who sees the player on the carrier goes for the alarm
    {"mansio2", 0x5CE1, 0x09ED, 0x5D40, false},  // HAS_CHAR_SPOTTED_CHAR_IN_FRONT $PLAYER
    {"mansio2", 0x5F52, 0x09ED, 0, false},
    {"mansio2", 0x9221, 0x09ED, 0x9280, false},
    {"mansio2", 0x95FC, 0x09ED, 0, false},
    // its two lifts go up to the deck under the Hydra on them once its player sits in it, a partner's too (#203 of the PC mod)
    {"mansio2", 0x38C1, 0x00DB, 0, false},  // IS_CHAR_IN_CAR $PLAYER
    {"mansio2", 0x39BB, 0x00DB, 0, false},
};
// "Deconstruction" (garag2 here, decon on the PC) breaks a cabin by the car of its player only: the players with a car
// take the mission's check in turns, a pass each (the PC's DeconTurn)
constexpr uint32_t kDeconFrom = 0x41E7, kDeconTo = 0x489A;

bool Named(void* script, const char* name);

uint32_t Rel(void* script, const uint8_t* ip) { return (uint32_t)(ip - 2 - Field<const uint8_t*>(script, 0x18)); }

struct Stretch {  // a stretch of script going for another player
    void* script = nullptr;
    int32_t actor = -1;
    uint32_t from = 0, to = 0;
    const Spot* spot = nullptr;
    uint8_t who = 0xFF;
} g_stretch;

// a partner whose copy is here and alive
bool CopyReady(uint8_t id, int& handle) {
    handle = PartnerOf(id) && !players::Dead(id) ? players::HandleOf(id) : -1;
    return handle >= 0 && GetPed(handle);
}

void DeconTurn(void* script) {
    static unsigned turn = 0;
    std::vector<int32_t> cars;
    for (auto& [id, peer] : net::Net().Peers()) {
        int h;
        if (CopyReady(id, h) && (Field<uint8_t>(GetPed(h), 0x585) & 1)) cars.push_back(h);  // bInVehicle
    }
    if (cars.empty()) return;
    unsigned k = turn++ % (unsigned)(cars.size() + 1);
    if (k < cars.size()) g_stretch = {script, cars[k], kDeconFrom, kDeconTo, nullptr, 0xFF};
}

const Spot* SpotAt(void* script, uint16_t op, const uint8_t* ip) {
    uint32_t rel = Rel(script, ip);
    for (const Spot& s : kSpots)
        if (s.op == op && rel == s.at && Named(script, s.mission)) return &s;
    return nullptr;
}

// "Catalyst": the box another player throws from the train, as the mission makes its own from the camera: in its next
// free place of the thrown boxes, so it catches and counts it as its player's. mainv1.scm's ryder3 keeps them 8 further on
// than the PC's: the next place 117@, the boxes from 118@, the model 135@, the train 171@, the boxes' models from 174@.
constexpr int kNextBox = 117, kBoxes = 118, kBoxModel = 135, kTrain = 171, kBoxModels = 174;
void HostThrow(const CVector& from, const CVector& to, float power) {
    void* mission = nullptr;
    for (void* s = g_active ? *g_active : nullptr; s; s = Field<void*>(s, 0x00))
        if (Field<uint8_t>(s, kIsMission) && Named(s, "ryder3")) mission = s;
    void* me = FindPlayerPed(-1);
    if (!mission || !me || !Field<void*>(me, 0x150) || !std::isfinite(power)) return;  // our player on the train
    auto local = [&](int n) -> int32_t& { return *LocalVar(mission, n); };
    int i = local(kNextBox);
    if (i < 0 || i > 9) return;
    if (GetObject(local(kBoxes + i))) game::Cmd(0x0108).I(local(kBoxes + i)).Run();  // DELETE_OBJECT
    int32_t box = -1;
    game::Cmd(0x029B).I(local(kBoxModel)).F(to.x).F(to.y).F(to.z).Out(&box).Run();  // CREATE_OBJECT_NO_OFFSET
    if (box == -1) return;
    game::ForgetMadeObject(box);  // the mission's box from now on, kept by its save as its own
    game::Cmd(0x04D9).I(box).I(1).Run();  // SET_OBJECT_RECORDS_COLLISIONS
    game::Cmd(0x0392).I(box).I(1).Run();  // SET_OBJECT_DYNAMIC
    game::Cmd(0x0382).I(box).I(1).Run();  // SET_OBJECT_COLLISION
    float k = std::clamp(power * 0.5f, 10.0f, 50.0f);
    CVector v{(to.x - from.x) * k, (to.y - from.y) * k, (to.z - from.z) * k};
    if (void* train = GetVehicle(local(kTrain))) {
        CVector t = Field<CVector>(train, 0x68);  // CPhysical::m_vecMoveSpeed
        v = {v.x + t.x * 50.0f, v.y + t.y * 50.0f, v.z + t.z * 50.0f};
    }
    game::Cmd(0x0381).I(box).F(v.x).F(v.y).F(v.z).Run();  // SET_OBJECT_VELOCITY
    local(kBoxes + i) = box;
    local(kBoxModels + i) = local(kBoxModel);
    local(kNextBox) = (i + 1) % 10;
    LOGI("Catalyst: a partner's box thrown");  // the mission's object, story-sender's scan shares it
}

// A crate a partner's copy carries (story-sender: G_OBJ_HOLD) is our player's (the PC's CrateAnswer): IS_CHAR_HOLDING_OBJECT
// and LOCATE_CHAR_ON_FOOT_OBJECT_3D of our player say yes for it, and the truck of "Home Invasion" (guns1) answers for its
// carrier alone: LOCATE_CHAR_ON_FOOT_3D $PLAYER_ACTOR 162@ 163@ 24.0 1.5 1.5 2.0 0 (the command's bytes from its number
// on). There mainv1.scm loads the crate with no button (the PC's waits for IS_BUTTON_PRESSED 0 15), and lets it go within
// 500 ms of no answer. Its locals are the PC's + 8: the crate carried 44@, one is 68@, the crates from 125@.
const uint8_t kGunsTruck[] = {0xFF, 0x00, 0x02, 0x0C, 0x00, 0x03, 0xA2, 0x00, 0x03, 0xA3, 0x00, 0x06, 0x00, 0x00, 0xC0, 0x41, 0x06,
                              0x00, 0x00, 0xC0, 0x3F, 0x06, 0x00, 0x00, 0xC0, 0x3F, 0x06, 0x00, 0x00, 0x00, 0x40, 0x04, 0x00};
int CrateAnswer(void* script, uint16_t op, const uint8_t* ip) {
    const int32_t* p = g_params;
    if (!partnerHolds || p[0] != Actor()) return -1;
    if (op == 0x0737 || op == 0x0475) return partnerHolds(GetObject(p[1]), nullptr) ? 1 : -1;
    if (op != 0x00FF || !Named(script, "guns1") || memcmp(ip - 2, kGunsTruck, sizeof kGunsTruck)) return -1;
    int32_t crate = *LocalVar(script, 44);
    CVector at{};
    if (*LocalVar(script, 68) != 1 || crate < 0 || crate > 6 || !partnerHolds(GetObject(*LocalVar(script, 125 + crate)), &at))
        return -1;
    const auto* f = (const float*)p;  // x, y, z, the box's half sizes
    return std::fabs(at.x - f[1]) <= f[4] && std::fabs(at.y - f[2]) <= f[5] && std::fabs(at.z - f[3]) <= f[6];
}

// -1: the game's own answer stands; 1: yes for a partner (UpdateCompareFlag puts the NOT on)
int Answer(void* script, Handler handler, uint16_t op, const uint8_t* ip) {
    const int32_t* p = g_params;
    if (int a = CrateAnswer(script, op, ip); a >= 0) return a;
    if (((op >= 0x00EC && op <= 0x00F1) || (op >= 0x00FE && op <= 0x0103)) && objectiveAnswer) {  // LOCATE_CHAR_..._2D/3D
        if (int a = objectiveAnswer(op, p); a >= 0) return a;
    }
    if (op == 0x0457 || op == 0x068C) {  // IS_PLAYER_TARGETTING_CHAR, _ANYTHING: player 0, the mission's
        if (p[0] != 0) return -1;
        void* target = op == 0x0457 ? GetPed(p[1]) : nullptr;
        uint16_t netId = target ? peds::NetIdOf(target) : 0;
        for (auto& [id, ped] : g_aims)
            if (ped && PartnerOf(id) && (op == 0x068C || ped == netId)) return 1;
        return -1;
    }
    // the button of that stretch, pressed in the game of who stands there
    if ((op == 0x00E1 || op == 0x0A52) && g_stretch.script == script && g_stretch.spot && g_stretch.spot->button &&
        Rel(script, ip) == g_stretch.spot->button) {
        if (g_stretch.spot->anyKey) return 1;
        auto press = g_enterMs.find(g_stretch.who);
        return press != g_enterMs.end() && NowMs() - press->second < 1000 ? 1 : 0;
    }
    int32_t own = Actor();
    if (const Spot* spot = SpotAt(script, op, ip)) {
        if (Ask(script, handler, op, ip, own, spot->written)) return -1;  // ours does: the game's own answer
        for (auto& [id, peer] : net::Net().Peers()) {
            int h;
            if (!CopyReady(id, h) || !Ask(script, handler, op, ip, h, spot->written)) continue;
            if (spot->until) g_stretch = {script, h, spot->at, spot->until, spot, id};
            LOGD("%.8s: the line at %04X goes for player %d", (const char*)script + 0x10, spot->at, id);
            if (spot->hint) {  // the mission shows it to its own player alone
                Writer w(proto::G_MISSION_HINT);
                w.U8(1);
                w.Str(spot->hint, 8);
                net::Net().Send(proto::CH_RELIABLE, w);
            }
            return spot->written ? !Field<uint8_t>(script, kNot) : 1;  // UpdateCompareFlag puts the NOT on again
        }
        return -1;
    }
    if (op == 0x051A && p[1] == own) return PartnerOf(peds::LastHitBy(GetPed(p[0]))) ? 1 : -1;         // HAS_CHAR_BEEN_DAMAGED_BY_CHAR
    if (op == 0x051C && p[1] == own) return PartnerOf(vehicles::LastHitBy(GetVehicle(p[0]))) ? 1 : -1;  // HAS_CAR_BEEN_DAMAGED_BY_CHAR
    if ((op == 0x02E0 || op == 0x02D6) && p[0] == own) {  // IS_CHAR_SHOOTING, IS_CHAR_SHOOTING_IN_AREA
        if (Ask(script, handler, op, ip, own)) return -1;  // ours does: the game's own answer
        for (auto& [id, peer] : net::Net().Peers()) {
            int h = PartnerOf(id) ? players::HandleOf(id) : -1;
            if (h >= 0 && Ask(script, handler, op, ip, h)) return 1;
        }
    }
    return -1;
}

// ---- guards for every script, as the PC's command watch has them: commands that crash the game or let a player go
void Told(void* script, int op, const char* what) {
    static int told = 0;
    if (told++ < 8) LOGW("%.8s: %04X %s", (const char*)script + 0x10, op, what);
}
int32_t PeekFirst(void* script) {  // the first parameter, the command's place kept
    uint8_t*& ip = Field<uint8_t*>(script, kIp);
    uint8_t* at = ip;
    CollectParameters(script, 1);
    ip = at;
    return g_params[0];
}
bool Named(void* script, const char* name) { return !strncasecmp((const char*)script + 0x10, name, 8); }

// The cranes (#159, #162, the PC's 25.11): the docks' of "Customs Fast Track" (CRANE2), the building site's and Las
// Venturas' (CRANE1) and the quarry's (CRANE3) are turned by their object brain in the game of the player at their
// controls, and the others' stood still. The parts a brain moves while our player works a crane
// (CRopes::PlayerControlsCrane) are main.scm's own, the same in their worlds: told as such after SET_OBJECT_HEADING,
// SET_OBJECT_ROTATION, SET_OBJECT_COORDINATES and SET_OBJECT_COORDINATES_AND_VELOCITY (the object read first), and
// their own then follow them. mainv1.scm's brains name themselves CRANE1-CRANE3 too (scriptv1.img).
bool CraneMove(void* script, int op) {
    if ((op != 0x0177 && op != 0x0453 && op != 0x01BC && op != 0x0815) || !net::Net().IsHost() || !game::ropes::CraneWorked())
        return false;
    const char* name = (const char*)script + 0x10;
    return !strncasecmp(name, "crane", 5) && name[5] >= '1' && name[5] <= '3';
}

// Our ropes for the others (ENV_ROPE, the PC's SendRopes): each on a vehicle with a winch (a helicopter's, ours or a
// copy: where our mission put a winch, whoever flies it, the PC's #202) or on an object of ours they follow (a crane's
// part), with its length: at once on a change, again every 2 s at rest. a: u16 the holder's net id, bit 16 a vehicle,
// the type in bits 20-22; b: the length's float. Another game takes the length only from the vehicle's owner, its pilot
// (host-commands; the pilot's own game says it there).
constexpr int32_t kRopeVehicle = 1 << 16;
struct RopeSeen {
    float length = -1.0f;
    uint64_t ms = 0;
};
std::map<int32_t, RopeSeen> g_ropesSent;
void HostRopes() {
    static uint64_t scanMs = 0;
    if (NowMs() - scanMs < 150) return;
    scanMs = NowMs();
    for (int i = 0; i < game::ropes::kCount; ++i) {
        uint8_t* rope = game::ropes::At(i);
        if (!rope) return;
        uint8_t type = rope[game::ropes::TYPE];
        void* holder = Field<void*>(rope, game::ropes::HOLDER);
        if (!type || type > 7 || !holder) continue;  // free, or a SWAT officer's (none holds it)
        int32_t key = 0;
        uint8_t kind = Field<uint8_t>(holder, 0x5A) & 7;  // CEntity's type: 2 a vehicle, 4 an object
        if (kind == 2) {
            uint16_t id = vehicles::KnownId(holder);
            if (!id || type > 3) continue;  // not networked, or a winch past its two bits
            key = id | kRopeVehicle;
        } else if (uint16_t id = kind == 4 && objectId ? objectId(holder) : 0) {
            key = id;
        } else {
            continue;
        }
        key |= (int32_t)type << 20;
        float length = Field<float>(rope, game::ropes::LENGTH);
        RopeSeen& seen = g_ropesSent[key];
        if (std::fabs(length - seen.length) < 0.005f && NowMs() - seen.ms < 2000) continue;
        seen = {length, NowMs()};
        int32_t bits;
        memcpy(&bits, &length, 4);
        SendEnv(ENV_ROPE, key, bits);
    }
}

// The commands that ask where a person is, of a person who is not there (the PC's LocateOfNobody: #96, #97, a saved
// script holding a dead handle). Their five handlers take the person from the pool and read it unchecked, and the other
// person, the car or the object it is asked against the same way (REA: CRunningScript::LocateCharCommand 0x41FCE4,
// LocateCharCharCommand 0x4204F8, LocateCharCarCommand 0x420918, LocateCharObjectCommand 0x420D0C,
// CharInAreaCheckCommand 0x4227D8; the parameters' numbers as they count them, the PC's). The answer is no.
bool LocateOfNobody(void* script, int op) {
    enum : int8_t { NONE, PERSON, CAR, OBJECT };
    struct Kind {
        uint16_t first, last;
        int8_t params, other;  // other: what the second parameter is a handle of
    };
    static constexpr Kind kKinds[] = {
        {0x00A3, 0x00A3, 6, NONE},   {0x00A4, 0x00A4, 8, NONE},    // IS_CHAR_IN_AREA_2D, _3D
        {0x00EC, 0x00F1, 6, NONE},   {0x00F2, 0x00F4, 5, PERSON},  // LOCATE_CHAR_..._2D, LOCATE_CHAR_..._CHAR_2D
        {0x00FE, 0x0103, 8, NONE},   {0x0104, 0x0106, 6, PERSON},  // their 3D ones
        {0x01A1, 0x01A5, 6, NONE},   {0x01A6, 0x01AA, 8, NONE},    // IS_CHAR_(STOPPED_)IN_AREA_..._2D, _3D
        {0x0202, 0x0204, 5, CAR},    {0x0205, 0x0207, 6, CAR},     // LOCATE_CHAR_..._CAR_2D, _3D
        {0x0471, 0x0473, 5, OBJECT}, {0x0474, 0x0476, 6, OBJECT},  // LOCATE_CHAR_..._OBJECT_2D, _3D
    };
    if (op < 0x00A3 || op > 0x0476) return false;
    const Kind* kind = nullptr;
    for (const Kind& k : kKinds)
        if (op >= k.first && op <= k.last) kind = &k;
    if (!kind) return false;
    uint8_t*& ip = Field<uint8_t*>(script, kIp);
    uint8_t* at = ip;
    CollectParameters(script, kind->other ? 2 : 1);
    int handle = g_params[0], other = g_params[1];
    ip = at;
    bool person = GetPed(handle) != nullptr;
    bool against = kind->other == NONE || (kind->other == PERSON ? GetPed(other) != nullptr
                                           : kind->other == CAR ? GetVehicle(other) != nullptr : GetObject(other) != nullptr);
    if (person && against) return false;
    CollectParameters(script, kind->params);
    UpdateCompareFlag(script, 0);
    Told(script, op, !person ? "of a person who is not there: not there" : "against a person, a car or an object that is not there: not there");
    return true;
}

bool Guard(void* script, int op) {
    if (LocateOfNobody(script, op)) return true;
    // GET_CHAR_IN_CAR_PASSENGER_SEAT of a seat nobody sits in: the handle of none read far below the pool (the PC's #99);
    // the answer is -1, as GET_DRIVER_OF_CAR's for a car with nobody at the wheel
    if (op == 0x0432) {
        uint8_t*& ip = Field<uint8_t*>(script, kIp);
        uint8_t* at = ip;
        CollectParameters(script, 2);
        void* v = GetVehicle(g_params[0]);
        int seat = g_params[1];
        if (v && seat >= 0 && seat < 8 && Field<void*>(v, 0x5A8 + seat * 8)) {  // CVehicle::m_apPassengers
            ip = at;
            return false;
        }
        g_params[0] = -1;
        StoreParameters(script, 1);
        Told(script, op, "of a seat with nobody in it: -1");
        return true;
    }
    // PLAY_OBJECT_ANIM of an object that is not there: the handler reads the clump of none (a gym's lost object, the PC's
    // 02.11); its parameters taken, nothing played
    if (op == 0x075A && ReadTextLabel) {
        uint8_t*& ip = Field<uint8_t*>(script, kIp);
        uint8_t* at = ip;
        CollectParameters(script, 1);
        if (GetObject(g_params[0])) {
            ip = at;
            return false;
        }
        char anim[24], block[16];
        ReadTextLabel(script, anim, sizeof anim);
        ReadTextLabel(script, block, sizeof block);
        CollectParameters(script, 3);
        Told(script, op, "of an object that is not there: not played");
        return true;
    }
    if (!net::Net().Online()) return false;
    void* me = FindPlayerPed(-1);
    // R3 starts a vehicle job by its button for a player who only rides in the car (the PC's 02.11: AMBULAN threw the
    // people beside its player out, and the player was one of them): riding beside the driver, IS_CHAR_IN_ANY_CAR is no
    if (op == 0x00DF && Named(script, "r3") && me && (Field<uint8_t>(me, 0x585) & 1)) {
        void* car = Field<void*>(me, 0x708);
        if (!car || Field<void*>(car, 0x5A0) == me || PeekFirst(script) != GetPedRef(me)) return false;
        CollectParameters(script, 1);
        UpdateCompareFlag(script, 0);
        return true;
    }
    // COPCAR's criminals die in their seats (SET_CHAR_FORCE_DIE_IN_CAR): the car of a dead driver drove on (the PC's 08.11,
    // the user's choice: as any killed driver); the flag not set
    if (op == 0x0982 && Named(script, "copcar")) {
        CollectParameters(script, 2);
        return true;
    }
    // a script lets a player go (MARK_CHAR_AS_NO_LONGER_NEEDED) or takes another player's copy out of its car
    // (TASK_LEAVE_CAR_IMMEDIATELY): AMBULAN does both to whoever sits beside its player. Players are nobody's to let go.
    if (op == 0x01C2 || op == 0x0622) {
        void* ped = GetPed(PeekFirst(script));
        bool copy = ped && ped != me && players::CopyOf(ped) >= 0 && (Field<uint8_t>(ped, 0x5A) & 7) == 3;
        if (!copy && !(op == 0x01C2 && ped && ped == me)) return false;
        CollectParameters(script, op == 0x0622 ? 2 : 1);
        Told(script, op, copy ? "of another player's copy: not done" : "of our player: not done");
        return true;
    }
    return false;
}

// APGATE slides an airport gate open for its own player alone: within 10 m of it, or at its inner side (4.5 m), shut once
// that player is 20 m off (the PC's AirportGateAnswer, 29.10: open for one player, shut for the other). These checks
// take the other players too; the outer side's (3 m, the licence's help) stays our player's.
int GateAnswer(uint16_t op) {
    const int32_t* p = g_params;
    const auto* f = (const float*)p;
    void* me = FindPlayerPed(-1);
    if (!me || p[0] != GetPedRef(me) || (op == 0x00FE && f[4] != 4.5f)) return -1;
    void* gate = op == 0x0471 ? GetObject(p[1]) : nullptr;  // LOCATE_CHAR_ANY_MEANS_OBJECT_2D $PLAYER gate
    if (op == 0x0471 && !gate) return -1;
    float gx = f[1], gy = f[2], gz = f[3];
    if (gate) {
        auto* m = Field<uint8_t*>(gate, 0x18);
        const auto* at = m ? (const float*)(m + 0x30) : (const float*)((uint8_t*)gate + 0x08);
        gx = at[0], gy = at[1], gz = at[2];
    }
    float rx = gate ? f[2] : f[4], ry = gate ? f[3] : f[5], rz = gate ? 0.0f : f[6];
    for (auto& [id, peer] : net::Net().Peers()) {
        float x, y, z;
        int8_t area;
        int mode;
        if (id == net::Net().MyId() || !players::StateOf(id, x, y, z, area, mode) || area != 0) continue;
        if (std::fabs(x - gx) < rx && std::fabs(y - gy) < ry && (rz <= 0.0f || std::fabs(z - gz) < rz)) return 1;
    }
    return -1;
}

// PRINT and PRINT_NOW of a subtitle line (~z~) show nothing with the subtitles off (MobileSettings::settings +0x3D0, read
// off this build's handler: the line never reaches CMessages::AddMessage), and our story mission's dialogue never reached
// the partners (the PC's forward-only, FrontEndMenuManager.m_bShowSubtitles there). For our mission's PRINT the setting
// is on for the one command: the line goes to the partners and is not shown here (story-sender).
bool g_forwardOnly = false;

int8_t Watch(void* script, int op, Handler orig) {
    if (CollectParameters && Guard(script, op)) return 0;
    // a story trigger's CAN_PLAYER_START_MISSION decided by the command, its thread known here (the PC's, 09.12)
    if ((op & 0x7FFF) == 0x03EE && ownStoryStart && ownStoryStart(script)) {
        CollectParameters(script, 1);  // the player, as the handler takes it
        UpdateCompareFlag(script, 0);
        return 0;
    }
    auto& s = net::Net();
    if (g_asking || !s.Online()) return orig(script, op);
    bool gate = (op == 0x0471 || op == 0x00FE) && Named(script, "apgate");
    bool watched = s.IsHost() && Field<uint8_t>(script, kIsMission) && missionSending && missionSending();
    bool joint = jointWatched && jointWatched(script);  // our side job with others in it (joint-jobs)
    // LOCATE_CHAR_ON_FOOT_CHAR_3D of a pool table's attractor (POOL): at another player's table, or waiting for its bet, our
    // bar's own opponent offers no game of its own (the PC's Pool Answer: a second POOL2 over the owner's)
    bool attractor = op == 0x0105 && tableBusy && Named(script, "pool") && tableBusy();
    // in another's valet shift ours stays off: VALET_L and VALET take our player for out of the hotel's grounds (the PC's)
    attractor = attractor || (op == 0x00A3 && joinedValet && !strncasecmp((const char*)script + 0x10, "valet", 5) && joinedValet());
    // A basketball court's script (BBALL, basketb.scm here) makes its ball only while the ball's spot is off the screen
    // (NOT IS_POINT_ON_SCREEN), not to show it pop up: a player watching the other one play at the same hoop had no ball
    // until he looked away (the PC's 03.11). In a session the spot counts as off the screen.
    attractor = attractor || (op == 0x00C2 && !Field<uint8_t>(script, kIsMission) && Named(script, "bball"));
    // a thread our story mission started (START_NEW_SCRIPT): its faces, animation blocks and its own threads are the
    // mission's (story-sender's MissionThread, the PC's)
    bool thread = !watched && s.IsHost() && missionThread && missionThread(script);
    if (!gate && !watched && !joint && !attractor) {
        const uint8_t* at = Field<const uint8_t*>(script, kIp);
        std::string ifp = thread && (op == 0x04ED || op == 0x04EF) ? StringAt(at) : std::string();
        int8_t r = orig(script, op);
        if (thread) {
            if (op == 0x004F && noteThread) noteThread();  // START_NEW_SCRIPT
            else if (op == 0x0967 || op == 0x0968) SendFace(op == 0x0967, g_params[0], g_params[1]);
            else if (op == 0x04ED || op == 0x04EF) SendIfp(op == 0x04ED, ifp);
        }
        if (craneMoves && CraneMove(script, op)) craneMoves(g_params[0]);  // the object, as the command read it
        if (afterCommand) afterCommand(script, (uint16_t)op, at);
        return r;
    }
    const uint8_t* ip = Field<const uint8_t*>(script, kIp);
    uint8_t cond = Field<uint8_t>(script, kCond);
    uint16_t andOr = Field<uint16_t>(script, kAndOr);
    // read before the handler moves on: the names of the files and of the effects
    std::string text = watched && (op == 0x04ED || op == 0x04EF) ? StringAt(ip) : std::string();
    int32_t* actor = nullptr;
    int32_t ownActor = 0;
    if (watched) {
        uint32_t rel = Rel(script, ip);
        if (rel == kDeconFrom && !g_stretch.script && Named(script, "garag2")) DeconTurn(script);
        if (g_stretch.script == script) {
            if (rel < g_stretch.from || rel >= g_stretch.to || !GetPed(g_stretch.actor)) {
                g_stretch = {};
            } else {
                ownActor = Actor(), actor = &Actor();
                *actor = g_stretch.actor;
                if (op == 0x01B4 && g_stretch.spot) {  // SET_PLAYER_CONTROL in a partner's stretch: the host keeps its controls
                    CollectParameters(script, 2);
                    *actor = ownActor;
                    return 0;
                }
            }
        }
    }
    // our story mission moves one of the objects there before it (main.scm's own: the garage door of "Fender Ketchup", the
    // shutter of "You've Had Your Chips", Area 69's blast doors, the doors ROTATE_OBJECT turns), the object in a global
    // variable: it goes to the partners before the move, where their own ones stand (the PC's AnnounceScmObject).
    // SLIDE_OBJECT, SET_OBJECT_COORDINATES, ROTATE_OBJECT, SET_OBJECT_HEADING, SET_OBJECT_ROTATION
    if (watched && scmObjectMoves && (op == 0x034E || op == 0x01BC || op == 0x034D || op == 0x0177 || op == 0x0453) && ip[0] == 0x02)
        scmObjectMoves(*(const int32_t*)(g_space + *(const uint16_t*)(ip + 1)));
    int32_t jointWas = 0;
    int32_t* jointVar = joint && jointBefore ? jointBefore(script, (uint16_t)op, ip, jointWas) : nullptr;
    static auto* settings = (uint8_t*)game::Addr("_ZN14MobileSettings8settingsE");
    bool forward = watched && (op == 0x00BB || op == 0x00BC) && settings && Field<int32_t>(settings, 0x3D0) == 0;
    if (forward) Field<int32_t>(settings, 0x3D0) = 1, g_forwardOnly = true;
    int8_t r = orig(script, op);
    if (forward) Field<int32_t>(settings, 0x3D0) = 0, g_forwardOnly = false;
    if (jointVar) *jointVar = jointWas;  // the variable as the script had it, right after its one command
    if (joint && jointAfter) jointAfter(script, (uint16_t)op, ip);
    int answer = -1;
    if (watched) {
        if (op == 0x004F && noteThread) noteThread();  // START_NEW_SCRIPT: a helper thread of the mission
        After(script, (uint16_t)op, ip, text);
        answer = Answer(script, orig, (uint16_t)op, ip);
    }
    if (answer < 0 && gate) answer = GateAnswer((uint16_t)op);
    if (answer < 0 && joint && jointAnswer) answer = jointAnswer(script, (uint16_t)op);
    if (answer < 0 && attractor) answer = 0;
    if (answer >= 0) {
        Field<uint8_t>(script, kCond) = cond;
        Field<uint16_t>(script, kAndOr) = andOr;
        UpdateCompareFlag(script, (uint8_t)answer);
    }
    if (actor) *actor = ownActor;
    if (afterCommand) afterCommand(script, (uint16_t)op, ip);
    return r;
}

// A command's variable that is no variable: CRunningScript::GetPointerToScriptVariable gives null for a parameter of
// another type (its default case, read off this build with REA), and the command writes through it: the script's place
// stands in something that is not a script (the PC's 0x465F3F, 16.11, a host's first scripts after its save loaded). The
// command gets a place of no use, and its script ends after it, as the PC's.
alignas(16) uint8_t g_noVariable[64];
void* g_noVariableOf = nullptr;  // the script whose command asked for one
void* (*o_scriptVar)(void*, uint8_t) = nullptr;
void* H_scriptVar(void* script, uint8_t type) {
    if (void* v = o_scriptVar(script, type)) return v;
    g_noVariableOf = script;
    memset(g_noVariable, 0, sizeof g_noVariable);
    return g_noVariable;
}

// A mission that waits for a model which never loads stands still for good (the PC's NoteModelWait, 01.11: "Architectural
// Espionage" asked for its cops after the photo of the blueprints and looped on HAS_MODEL_LOADED). After 10 s the model
// is asked for again, its texture dictionary too (a model never loads without it), before all others
// (STREAMING_MISSION_REQUIRED | STREAMING_PRIORITY_REQUEST): a request lost on the way goes in again, one kept behind
// others goes first. After 15 s it is said in the log. CBaseModelInfo::m_nTxdIndex is at 0x24 here (SetTexDictionary),
// the texture dictionaries' streaming numbers from 20000 as the PC's.
struct ModelWait {
    uint64_t since = 0, last = 0;
    bool again = false, told = false;
};
std::map<int, ModelWait> g_modelWaits;
void NoteModelWait(void* script) {
    static auto request = game::Fn<void (*)(int, int)>("_ZN10CStreaming12RequestModelEii");
    static auto** infos = (uint8_t**)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    int model = ResolvedModel(g_params[0]);
    if (model < 0 || model >= 20000 || game::ModelLoaded(model)) {
        g_modelWaits.erase(model);
        return;
    }
    uint64_t now = NowMs();
    ModelWait& w = g_modelWaits[model];
    if (now - w.last > 1000) w = {now, now, false, false};  // asked for anew
    w.last = now;
    uint8_t* mi = infos ? infos[model] : nullptr;
    int txd = mi && Field<int16_t>(mi, 0x24) >= 0 ? 20000 + Field<int16_t>(mi, 0x24) : -1;
    if (!w.again && now - w.since >= 10000 && request) {
        w.again = true;
        if (txd >= 0) request(txd, 0x4 | 0x10);
        request(model, 0x4 | 0x10);
        LOGW("%.8s has waited 10 s for model %d (its txd %d): asked for again, first", (const char*)script + 0x10, model, txd);
    }
    if (w.told || now - w.since < 15000) return;
    w.told = true;
    LOGW("%.8s has waited 15 s for model %d (its txd %d loaded %d)", (const char*)script + 0x10, model, txd,
         txd >= 0 && game::ModelLoaded(txd));
}

// TRUCK's ADD_BLIP_FOR_COORD of the drop into 84@ (the PC's 76@): with the trailer off the cab as its player got in, its
// second stage starts with the trailer lost and hooking it up adds the blip once more. The first one stayed on both maps
// for good (the PC's 27.10: two players knock the trailer loose). Taken first. mainv1.scm's TRUCK as main.scm's: the same
// two ADD_BLIP_FOR_COORD 110@ 111@ 112@ 84@ at +0x584 and +0x1488.
void TruckBlipAgain(void* script) {
    static auto clearBlip = game::Fn<void (*)(int)>("_ZN6CRadar9ClearBlipEi");
    int32_t* var = LocalVar ? LocalVar(script, 84) : nullptr;
    const uint8_t* t = var ? game::radar::Of(*var) : nullptr;
    if (!t || game::radar::Type(t) != game::radar::TYPE_COORD || !clearBlip) return;
    clearBlip(*var);
    LOGI("Trucking: its drop's blip was set again over a live one: the old one removed");
}

// The gym machines (GYMBIKE, GYMBENC, GYMDUMB, GYMTREA of scriptv1.img) let their player go when their touch button is
// down and their menu has been up more than 20 frames ($40324 here, the PC's $34856: one more at each WAIT 0), 0.67 s at
// the 30 frames a second the game is made for. At hundreds of frames the button that got the player on was still down
// and he got off at once, the menu never seen (the PC's #191, 13.12; a phone at 90-120 frames makes it 0.2 s). The count
// follows the time since the menu came up, as at 30 frames a second, never more than the frames themselves.
constexpr uint16_t kGymMenuFrames = 40324;
void GymMenuFrames(void* script, int op, const uint8_t* at) {
    static auto* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    static auto* timeMs = (const uint32_t*)game::Addr("_ZN6CTimer22m_snTimeInMillisecondsE");
    static uint32_t since = 0;
    op &= 0x7FFF;
    if ((op != 0x0004 && op != 0x0008) || !at || at[0] != 0x02 || at[1] != (kGymMenuFrames & 0xFF) ||
        at[2] != (kGymMenuFrames >> 8) || !space || !timeMs || strncasecmp((const char*)script + 0x10, "gym", 3))
        return;
    if (op == 0x0004) {  // SET_VAR_INT $40324 0: the menu comes up
        since = *timeMs;
        return;
    }
    int32_t& frames = Field<int32_t>(space, kGymMenuFrames);  // ADD_VAL_TO_INT_VAR $40324 1
    frames = std::min(frames, (int32_t)((*timeMs - since) * 30 / 1000));
}

void* g_running = nullptr;  // the script whose command runs now
// "Mike Toreno" (DRIV3): out of the airport the mission gives its player three stars, waits till it sees one and sends
// him on to the Pleasure Domes once they are gone. With the game's "never wanted" cheat on no star comes
// (CWanted::SetWantedLevel) and it stood there for good, in a game of one's own as well: the red marker gone, its mark
// left on the map (16.12). That IS_WANTED_LEVEL_GREATER 0 is answered yes until the next stop is given (116@, the PC's
// 108@): the lines after it find no stars and give it.
constexpr uint32_t kTorenoStars = 0x1B2284 - 0x1AEDC6;
void TorenoStars(void* script, int op, const uint8_t* at) {
    if (op != 0x010F || !at || !Field<uint8_t>(script, kIsMission) || Rel(script, at) != kTorenoStars || !Named(script, "driv3"))
        return;
    uint8_t& yes = Field<uint8_t>(script, kCond);  // of an IF with this one condition
    const int32_t* given = LocalVar ? LocalVar(script, 116) : nullptr;
    if (yes || !given || *given) return;
    yes = 1;
    LOGI("Mike Toreno gave its stars and none came (the \"never wanted\" cheat?): it goes on without them");
}

int8_t OnCommand(void* script, int op, Handler orig) {
    void* outer = g_running;
    g_running = script;
    g_noVariableOf = nullptr;
    if ((op & 0x7FFF) == 0x018A && Field<uint8_t>(script, kIsMission) && Named(script, "truck")) TruckBlipAgain(script);
    const uint8_t* params = Field<const uint8_t*>(script, kIp);
    int8_t r = Watch(script, op, orig);
    GymMenuFrames(script, op, params);
    TorenoStars(script, op, params);
    g_running = outer;
    if (std::exchange(g_noVariableOf, nullptr) == script && g_orig[0]) {
        LOGW("Script %.8s reads command %04X with no variable where it needs one: ended", (const char*)script + 0x10, op & 0x7FFF);
        if (game::IsOutside(script)) return -1;  // features/cleo ends its thread itself
        return g_orig[0](script, 0x004E);  // TERMINATE_THIS_SCRIPT
    }
    if ((op & 0x7FFF) == 0x0248 && Field<uint8_t>(script, kIsMission) && g_params) NoteModelWait(script);  // HAS_MODEL_LOADED
    return r;
}

// HAS_CHAR_SPOTTED_CHAR and HAS_CHAR_SPOTTED_CHAR_IN_FRONT (CPed::OurPedCanSeeThisEntity) ask about the mission's player
// alone: the guards, the dealers and the targets of our story mission never noticed a partner walking past them (the
// PC's HookSpottedChar). A partner's copy in the same area counts as our other half. Not while Ask puts a partner in
// our player's place: its question is about that one alone.
bool (*o_canSee)(void*, void*, bool) = nullptr;
bool H_canSee(void* ped, void* target, bool spotted) {
    bool seen = o_canSee(ped, target, spotted);
    auto& s = net::Net();
    if (seen || g_asking || !g_running || !storyMission || !s.Online() || !s.IsHost() || target != FindPlayerPed(-1) ||
        g_running != storyMission())
        return seen;
    for (auto& [id, peer] : s.Peers()) {
        int h = id == s.MyId() ? -1 : players::HandleOf(id);
        void* copy = h >= 0 ? GetPed(h) : nullptr;
        if (copy && Field<int8_t>(copy, 0x4B) == Field<int8_t>(ped, 0x4B) && o_canSee(ped, copy, spotted)) {
            LOGD("The mission's person saw player %d, not us: spotted all the same", id);
            return true;
        }
    }
    return false;
}

template <size_t N>
int8_t Range(void* script, int op) { return OnCommand(script, op, g_orig[N]); }

template <size_t... I>
bool HookAll(std::index_sequence<I...>) {
    return ((int)game::Hook(kRanges[I], (void*)&Range<I>, (void**)&g_orig[I]) & ...) != 0;  // each one tried
}

void HandleAim(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    uint16_t ped = r.U16();
    if (!r.Ok() || !net::Net().IsHost() || from == net::Net().MyId()) return;
    if (op == AIM_PED) g_aims[from] = ped;
    else if (op == AIM_ENTER) g_enterMs[from] = NowMs();
    else if (op == AIM_THROW) {
        Vec3 a = r.Vec(), b = r.Vec();
        float power = r.F32();
        if (r.Ok() && std::isfinite(a.x + a.y + a.z + b.x + b.y + b.z) && missionSending && missionSending())
            HostThrow({a.x, a.y, a.z}, {b.x, b.y, b.z}, power);
    }
}

void HandleNoise(uint8_t from, Reader&) {
    if (net::Net().IsHost() && from != net::Net().MyId()) g_partnerLoudMs = NowMs();
}

}  // namespace

void Install() {
    using game::Fn;
    g_space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    g_params = (int32_t*)game::Addr("ScriptParams");
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetVehicle = Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    LocalVar = Fn<int32_t* (*)(void*, uint32_t)>("_ZN14CRunningScript25GetPointerToLocalVariableEj");
    UpdateCompareFlag = Fn<void (*)(void*, uint8_t)>("_ZN14CRunningScript17UpdateCompareFlagEh");
    CollectParameters = Fn<void (*)(void*, int16_t)>("_ZN14CRunningScript17CollectParametersEs");
    StoreParameters = Fn<void (*)(void*, int16_t)>("_ZN14CRunningScript15StoreParametersEs");
    ReadTextLabel = Fn<void (*)(void*, char*, uint8_t)>("_ZN14CRunningScript23ReadTextLabelFromScriptEPch");
    GetObject = Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    if (!g_space || !g_params || !FindPlayerPed || !GetPed || !GetVehicle || !GetPedRef || !LocalVar || !UpdateCompareFlag ||
        !CollectParameters || !StoreParameters || !GetObject) {
        LOGE("The phone as the host: the script's parts are missing, its mission's commands are not watched");
        return;
    }
    if (!HookAll(std::make_index_sequence<kRangeCount>{})) LOGW("The phone as the host: some command handlers are not watched");
    for (Handler h : g_orig)
        if (!h) {  // a range not redirected would call nothing: leave all as the game has them
            LOGE("The phone as the host: a command handler was not found");
            break;
        }
    net::Net().SetHandler(proto::G_PLAYER_AIM, HandleAim);
    net::Net().SetHandler(proto::G_NOISE, HandleNoise);
    game::Hook("_ZN4CPed22OurPedCanSeeThisEntityEP7CEntityb", (void*)H_canSee, (void**)&o_canSee);
    game::Hook("_ZN14CRunningScript26GetPointerToScriptVariableEh", (void*)H_scriptVar, (void**)&o_scriptVar);
}

void* RunningScript() { return g_running; }
bool ForwardOnly() { return g_forwardOnly; }

void Update() {
    if (net::Net().Online() && net::Net().IsHost()) HostRopes();
    if (!net::Net().Online() || !net::Net().IsHost() || g_carDoors.empty() || !GetVehicle) return;
    static uint64_t lastMs = 0;
    if (NowMs() - lastMs < 1000) return;
    lastMs = NowMs();
    for (auto it = g_carDoors.begin(); it != g_carDoors.end();) {
        void* v = GetVehicle(it->first);
        if (!v) {
            it = g_carDoors.erase(it);
            continue;
        }
        uint16_t id = vehicles::KnownId(v);
        if (id && id != it->second.sentTo) SendCarDoors(it->first, it->second);
        ++it;
    }
}

void OnPeerLeave(uint8_t id) {
    g_aims.erase(id);
    g_enterMs.erase(id);
    if (g_stretch.who == id) g_stretch = {};
}

// The world goes: the cars and the ropes with it (their handles are other things' in the next world)
void OnWorldGone() {
    g_carDoors.clear();
    g_ropesSent.clear();
    g_modelWaits.clear();
}

void Clear() {
    g_aims.clear();
    g_enterMs.clear();
    g_carDoors.clear();
    g_partnerLoudMs = 0;
    g_stretch = {};
    g_ropesSent.clear();
}

}  // namespace coop::hostrules

#include "features/host-commands/HostCommands.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <strings.h>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/game/Gxt.h"
#include "shared/game/Ropes.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"

namespace coop::hostcommands {

namespace {

using game::Cmd;
using game::Field;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
int (*AnimBlockIndex)(const char*) = nullptr;     // CAnimManager::GetAnimationBlockIndex
void (*RequestModel)(int, int) = nullptr;           // CStreaming::RequestModel
void (*MissionDoesntRequire)(int) = nullptr;        // CStreaming::SetMissionDoesntRequireModel
constexpr int kIfpBase = 25575;                     // the animation files' streaming numbers (REQUEST_ANIMATION here too)
constexpr int kDriver = 0x5A0, kFlags1 = 0x585, kPedVehicle = 0x708;

bool FromHost(uint8_t from) {
    auto& s = net::Net();
    return from == s.HostId() && !s.IsHost() && FindPlayerPed && FindPlayerPed(-1);
}

// a person of the host's mission here: 2 a person by its net id, 3 a player (ours too)
int PersonHandle(uint8_t kind, uint16_t id) {
    if (kind == 2) return peds::HandleOf(id);
    if (kind == 3 && id == net::Net().MyId()) return GetPedRef(FindPlayerPed(-1));
    return kind == 3 && id < 256 ? players::HandleOf((uint8_t)id) : -1;
}

// ---- G_VEH_SCRIPT
void HandleCarCommand(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    uint8_t owner = r.U8();
    uint16_t op = r.U16();
    int32_t p[7] = {};
    for (int i = 0; i < (op == 0x0683 ? 7 : 3); ++i) p[i] = r.I32();
    if (!r.Ok() || !FromHost(from) || owner != net::Net().MyId() || !vehicles::OwnedByUs(id)) return;
    int car = vehicles::HandleOf(id);
    if (car < 0) return;
    float f[7];
    memcpy(f, p, sizeof f);
    if (op == 0x0683) {
        int on = vehicles::HandleOf((uint16_t)p[0]);
        if (on < 0 || !std::isfinite(f[1] + f[2] + f[3] + f[4] + f[5] + f[6])) return;
        Cmd(0x0683).I(car).I(on).F(f[1]).F(f[2]).F(f[3]).F(f[4]).F(f[5]).F(f[6]).Run();  // ATTACH_CAR_TO_CAR
    } else if (op == 0x00AB && std::isfinite(f[0]) && std::isfinite(f[1]) && std::isfinite(f[2])) {
        Cmd(0x00AB).I(car).F(f[0]).F(f[1]).F(f[2]).Run();  // SET_CAR_COORDINATES
    } else if (op == 0x0175 && std::isfinite(f[0])) {
        Cmd(0x0175).I(car).F(f[0]).Run();  // SET_CAR_HEADING
    } else if (op == 0x0519) {
        Cmd(0x0519).I(car).I(p[0] ? 1 : 0).Run();  // FREEZE_CAR_POSITION
    } else {
        return;
    }
    LOGI("The host's mission ran %04X on our car %04X", op, id);
}

// ---- G_VEH_CLEAR
void HandleClear(uint8_t from, Reader& r) {
    uint8_t n = r.U8();
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    void* mine = me && (Field<uint8_t>(me, kFlags1) & 1) ? Field<void*>(me, kPedVehicle) : nullptr;
    for (uint8_t i = 0; i < n && r.Ok() && FromHost(from); ++i) {
        uint16_t id = r.U16();
        if (!r.Ok() || !vehicles::OwnedByUs(id)) continue;
        int car = vehicles::HandleOf(id);
        void* v = car >= 0 ? GetVehicle(car) : nullptr;
        if (!v || v == mine || Field<void*>(v, kDriver)) continue;  // got in meanwhile: it stays
        Cmd(0x00A6).I(car).Run();  // DELETE_CAR: its removal goes out with the other vanished ones
        LOGI("Our car %04X cleared away by the host's mission", id);
    }
}

// ---- G_CAR_DOOR
struct Door {
    uint16_t car, op;
    int32_t door, more;
    uint64_t until;
    std::set<int> doneOn;  // the copies it ran on
};
std::vector<Door> g_doors;
bool DoorCommand(uint16_t op) { return op == 0x0657 || op == 0x0508 || op == 0x0689 || op == 0x068A || op == 0x08A6; }

void RunDoor(const Door& d, int handle) {
    float f;
    memcpy(&f, &d.more, 4);
    if (d.op == 0x0508) Cmd(d.op).I(handle).Run();  // CLOSE_ALL_CAR_DOORS
    else if (d.op == 0x0689) Cmd(d.op).I(handle).I(d.door).I(d.more).Run();
    else if (d.op == 0x08A6) Cmd(d.op).I(handle).I(d.door).F(std::isfinite(f) ? f : 1.0f).Run();  // OPEN_CAR_DOOR_A_BIT
    else Cmd(d.op).I(handle).I(d.door).Run();
}

void HandleCarDoor(uint8_t from, Reader& r) {
    uint16_t id = r.U16(), op = r.U16();
    int32_t door = r.I32(), more = r.I32();
    if (!r.Ok() || !FromHost(from) || !DoorCommand(op) || door < 0 || door > 5) return;
    g_doors.push_back({id, op, door, more, NowMs() + 10000, {}});
}

// ---- G_PED_NO_COLLIDE
struct NoCollide {
    uint8_t kind;
    uint16_t id;
    float x, y, z, radius;
    int32_t model;
    uint8_t state;
    uint64_t until;
};
std::vector<NoCollide> g_noCollide;

void HandleNoCollide(uint8_t from, Reader& r) {
    NoCollide n{};
    n.kind = r.U8();
    n.id = r.U16();
    Vec3 v = r.Vec();
    n.radius = r.F32();
    n.model = r.I32();
    n.state = r.U8();
    if (!r.Ok() || !FromHost(from) || !std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) ||
        !(n.radius > 0.0f && n.radius < 50.0f) || !game::ModelExists(n.model))
        return;
    n.x = v.x, n.y = v.y, n.z = v.z, n.until = NowMs() + 10000;
    g_noCollide.push_back(n);
}

// ---- G_MISSION_IFP
std::set<int> g_ifps;  // the blocks the host's mission keeps, kept here too

void HandleIfp(uint8_t from, Reader& r) {
    bool on = r.U8() != 0;
    std::string name = r.Str(32);
    if (!r.Ok() || !FromHost(from) || name.empty() || !AnimBlockIndex || !RequestModel || !MissionDoesntRequire) return;
    int idx = AnimBlockIndex(name.c_str());
    if (idx < 0 || idx >= 180) return;
    if (on && g_ifps.insert(idx).second) {
        RequestModel(kIfpBase + idx, 0x0C);  // STREAMING_MISSION_REQUIRED | KEEP_IN_MEMORY, as REQUEST_ANIMATION
        LOGD("The host's mission's animations %s: loading here too", name.c_str());
    } else if (!on && g_ifps.erase(idx)) {
        MissionDoesntRequire(kIfpBase + idx);
    }
}

// ---- G_MISSION_HINT
uint64_t g_actionUntil = 0;  // the hint is up: the button "Action" with it (our enter key for the host's mission)

void HandleHint(uint8_t from, Reader& r) {
    bool on = r.U8() != 0;
    std::string key = r.Str(8);
    if (!r.Ok() || !FromHost(from) || key.empty()) return;
    for (char c : key)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return;
    const int16_t* text = on ? game::GxtByKey(key.c_str(), std::string()) : nullptr;
    if (on && text && text[0]) {
        Cmd(0x03E5).S(key.c_str()).Run();  // PRINT_HELP: sent again while it holds
        g_actionUntil = NowMs() + 20000;
    } else if (!on) {
        Cmd(0x03E6).Run();  // CLEAR_HELP
        g_actionUntil = 0;
    }
}

// ---- G_MISSION_ENV: what the mission changed in the host's game (the PC's MissionRules): the SAM sites of Area 69 and
// of the carrier ("Vertical Bird", "Dam and Blast"), the darkness of the Crack Palace and the casino's vault, the fire's
// harm to its player ("Burning Desire"), the carrier's siren. The dark and the siren where the host is (300 m, the same
// area). Its end puts them back.
enum : uint8_t { ENV_AREA51 = 1, ENV_CARRIER = 2, ENV_DARK = 3, ENV_FIRE = 4, ENV_ALARM = 5, ENV_ROPE = 6, ENV_WINCH = 7 };
constexpr int32_t kAlarmStart = 1161, kAlarmStop = 1162;  // AE_SCRIPT_VERTICAL_BIRD_ALARM_START, _STOP
bool g_changed[6] = {};

// The ropes (ENV_ROPE, ENV_WINCH, the PC's MissionRules: #159, #162, 25.11; #202, 13.12): each game hangs its own rope
// from a crane's part or a helicopter given a winch, and CRope::Update lets it out by pad 0 (and the touch buttons 46 and
// 47 when our player flies a helicopter) whoever holds it. Who says what:
//  * where a winch is: the host's game, for its mission's helicopters wherever their pilot is (host-rules' HostRopes). A
//    partner flew the PC host's Leviathan of "Up, Up and Away!" and its own had no rope at all: the mission had put the
//    winch on the host's copy;
//  * the rope's length: the game of the helicopter's pilot, its owner, whose buttons work it (a crane's: the host's);
//  * what the magnet holds: the owner's rope picks it up as its pilot flies; the game of the car hangs the real car on its
//    own rope of the copy, where its mission asks for it (GRAB_ENTITY_ON_WINCH); a game that lets it go there (its
//    mission's RELEASE_ENTITY_FROM_WINCH, a car it may not pick up) asks the owner to let go.
// A copy's rope never picks up on its own and answers none of this game's buttons (H_ropeUpdate). a: u16 the holder's net
// id, bit 16 a vehicle, the type in bits 20-22; ENV_ROPE's b: the length's float, ENV_WINCH's: the net id of the car the
// magnet holds, -1 none.
constexpr int32_t kRopeVehicle = 1 << 16;
constexpr uint16_t kNothing = 0xFFFF;
struct RopeWanted {
    float length = 0.0f;
    uint64_t ms = 0, lengthMs = 0;  // the last word of it, the last of its length (its owner's)
    bool winchGiven = false;        // we gave this helicopter its winch
    uint16_t hold = kNothing;       // a car of ours the owner's magnet holds: ours hangs on our rope of the copy
    bool hung = false;
};
std::map<int32_t, RopeWanted> g_ropesWanted;
struct RopeSaid {
    float length = -1.0f;
    uint16_t held = kNothing;
    uint64_t lengthMs = 0, heldMs = 0;
};
std::map<int32_t, RopeSaid> g_ropesSaid;  // owner: what each rope of ours said last
struct Unwanted {
    void* thing = nullptr;
    uint64_t until = 0;
};
std::map<int32_t, Unwanted> g_winchLetGo;  // owner: a car another game asked our magnet to let go, not taken again a while
void* (*GetObject)(int) = nullptr;

void SendEnv(uint8_t kind, int32_t a, int32_t b) {
    Writer w(proto::G_MISSION_ENV);
    w.U8(kind);
    w.I32(a);
    w.I32(b);
    net::Net().Send(proto::CH_RELIABLE, w);
}
uint8_t* RopeOf(void* holder) {
    for (int i = 0; holder && i < game::ropes::kCount; ++i)
        if (uint8_t* rope = game::ropes::At(i); rope && rope[game::ropes::TYPE] && Field<void*>(rope, game::ropes::HOLDER) == holder)
            return rope;
    return nullptr;
}
void LetGo(uint8_t* rope) {  // ReleasePickedUpObject turns its hook's collision back on unchecked
    if (Field<void*>(rope, game::ropes::CARRIED) && Field<void*>(rope, game::ropes::HOOK)) game::ropes::Release(rope);
}
bool IsVehicle(void* e) { return e && (Field<uint8_t>(e, 0x5A) & 7) == 2; }  // CEntity's type

void TakeRope(uint8_t from, int32_t key, int32_t bits) {
    float length;
    memcpy(&length, &bits, 4);
    int type = (key >> 20) & 7;
    bool vehicle = (key & kRopeVehicle) != 0;
    if (!std::isfinite(length) || type < 1 || (vehicle && type > 3) || (key & ~(0xFFFF | kRopeVehicle | (7 << 20))))
        return;
    auto& s = net::Net();
    bool owner = vehicle ? vehicles::OwnerOf((uint16_t)(key & 0xFFFF)) == from : from == s.HostId();
    if (!owner && from != s.HostId()) return;
    if (!g_ropesWanted.count(key) && g_ropesWanted.size() >= 16) return;
    RopeWanted& want = g_ropesWanted[key];
    want.ms = NowMs();
    if (owner) want.length = std::clamp(length, 0.01f, 0.9f), want.lengthMs = NowMs();  // CRope::Update holds it there
}

void TakeWinch(uint8_t from, int32_t key, int32_t id) {
    if (!(key & kRopeVehicle) || (key & ~(0xFFFF | kRopeVehicle | (7 << 20))) || id < -1 || id > 0xFFFE) return;
    uint16_t heli = (uint16_t)(key & 0xFFFF);
    void* v = vehicles::VehicleOf(heli);
    if (!v) return;
    if (vehicles::OwnerOf(heli) == from) {  // its pilot's magnet holds this car, or nothing
        if (!g_ropesWanted.count(key) && g_ropesWanted.size() >= 16) return;
        RopeWanted& want = g_ropesWanted[key];
        want.ms = NowMs();
        uint16_t hold = id < 0 ? kNothing : (uint16_t)id;
        if (hold == want.hold) return;
        if (want.hung) {
            if (uint8_t* rope = RopeOf(v)) LetGo(rope);
            want.hung = false;
        }
        // a car of ours hangs here; another game's copy follows its own game
        want.hold = hold != kNothing && vehicles::OwnedByUs(hold) && vehicles::VehicleOf(hold) ? hold : kNothing;
    } else if (id < 0 && vehicles::OwnedByUs(heli)) {  // ours: another game let go of the car our magnet holds
        uint8_t* rope = RopeOf(v);
        void* carried = rope ? Field<void*>(rope, game::ropes::CARRIED) : nullptr;
        if (!carried) return;
        LetGo(rope);
        g_winchLetGo[key] = {carried, NowMs() + 3000};
        LOGI("Our magnet (vehicle %04X) lets go: player %d's game asked", heli, from);
    }
}

// every frame: the winch where the host's mission has one; on a copy the rope's length is its owner's and it picks up
// nothing but the car of ours the owner's magnet holds. One nobody said a word of for 6 s is gone there (out of reach,
// the mission dropped it): the winch we gave goes too.
void ApplyRopes() {
    for (auto it = g_ropesWanted.begin(); it != g_ropesWanted.end();) {
        int32_t key = it->first;
        RopeWanted& want = it->second;
        uint16_t id = (uint16_t)(key & 0xFFFF);
        void* holder = nullptr;
        bool copy = true;
        if (key & kRopeVehicle) holder = vehicles::VehicleOf(id), copy = !vehicles::OwnedByUs(id);
        else if (int h = objectHandleOf ? objectHandleOf(id) : -1; h >= 0 && GetObject) holder = GetObject(h);
        bool gone = NowMs() - want.ms > 6000;
        if (holder && (key & kRopeVehicle)) {
            if (!gone && !game::ropes::WinchOf(holder)) {
                game::ropes::SetWinch(holder, (key >> 20) & 7);
                want.winchGiven = true;
                LOGI("Vehicle %04X: a winch (type %d) as the host's has", id, (key >> 20) & 7);
            } else if (gone && want.winchGiven) {
                game::ropes::SetWinch(holder, 0);
                for (int i = 0; i < game::ropes::kCount; ++i)
                    if (uint8_t* rope = game::ropes::At(i); rope && rope[game::ropes::TYPE] && Field<void*>(rope, game::ropes::HOLDER) == holder)
                        game::ropes::Remove(rope);
                LOGI("Vehicle %04X: its winch off, as the host's is", id);
            }
        }
        if (gone) {
            it = g_ropesWanted.erase(it);
            continue;
        }
        if (uint8_t* rope = holder && copy ? RopeOf(holder) : nullptr) {
            if (NowMs() - want.lengthMs < 6000) Field<float>(rope, game::ropes::LENGTH) = want.length;
            void* carried = Field<void*>(rope, game::ropes::CARRIED);
            void* ours = want.hold != kNothing && vehicles::OwnedByUs(want.hold) ? vehicles::VehicleOf(want.hold) : nullptr;
            if (want.hold != kNothing && !want.hung) {
                if (ours && game::ropes::MayPickUp(ours)) {
                    game::ropes::PickUp(rope, ours);
                    want.hung = true;
                    carried = ours;
                    LOGI("Vehicle %04X hangs on the magnet of vehicle %04X, as its pilot's game has it", want.hold, id);
                } else {
                    SendEnv(ENV_WINCH, key, -1);
                    LOGI("Vehicle %04X: the magnet of vehicle %04X may not take it here, its pilot lets go", want.hold, id);
                    want.hold = kNothing;
                }
            } else if (want.hung && (!ours || carried != ours)) {
                // let go here (the mission's RELEASE_ENTITY_FROM_WINCH, the car gone): the pilot lets go too
                SendEnv(ENV_WINCH, key, -1);
                LOGI("Vehicle %04X: off the magnet of vehicle %04X here, its pilot lets go too", want.hold, id);
                want.hold = kNothing, want.hung = false;
            }
            if (carried && (!want.hung || carried != ours)) LetGo(rope);
            rope[game::ropes::PICKUP_WAIT] = 60;  // what ReleasePickedUpObject leaves: no pick up for 60 frames
        }
        ++it;
    }
}

// every frame: what each winch of a helicopter of ours holds, for the games of the cars it can hold; its length too where
// we are not the host (the host's host-rules says its own lengths)
void OwnerRopes() {
    auto& s = net::Net();
    for (int i = 0; i < game::ropes::kCount; ++i) {
        uint8_t* rope = game::ropes::At(i);
        if (!rope) return;
        uint8_t type = rope[game::ropes::TYPE];
        void* holder = Field<void*>(rope, game::ropes::HOLDER);
        if (!type || type > 3 || !IsVehicle(holder)) continue;
        uint16_t id = vehicles::KnownId(holder);
        if (!id || !vehicles::OwnedByUs(id)) continue;
        int32_t key = id | kRopeVehicle | (int32_t)type << 20;
        RopeSaid& said = g_ropesSaid[key];
        float length = Field<float>(rope, game::ropes::LENGTH);
        if (!s.IsHost() && NowMs() - said.lengthMs >= 150 &&
            (std::fabs(length - said.length) >= 0.005f || NowMs() - said.lengthMs >= 2000)) {
            said.length = length, said.lengthMs = NowMs();
            int32_t bits;
            memcpy(&bits, &length, 4);
            SendEnv(ENV_ROPE, key, bits);
        }
        void* carried = Field<void*>(rope, game::ropes::CARRIED);
        if (auto no = g_winchLetGo.find(key); no != g_winchLetGo.end()) {
            if (NowMs() >= no->second.until) {
                g_winchLetGo.erase(no);
            } else {
                if (carried == no->second.thing) LetGo(rope), carried = nullptr;
                rope[game::ropes::PICKUP_WAIT] = 60;  // nothing picked up meanwhile: the hook still hangs by it
            }
        }
        uint16_t held = IsVehicle(carried) ? vehicles::KnownId(carried) : 0;
        if (!held) held = kNothing;
        if (held != said.held || (held != kNothing && NowMs() - said.heldMs >= 2000)) {  // again every 2 s: a game loaded meanwhile
            if (held != said.held) LOGI("Our magnet (vehicle %04X) %s", id, held == kNothing ? "lets go" : Format("holds vehicle %04X", held).c_str());
            said.held = held, said.heldMs = NowMs();
            SendEnv(ENV_WINCH, key, held == kNothing ? -1 : held);
        }
    }
}

// A copy's rope (another game's pilot works it) answers none of this game's buttons: let out, taken in and dropped by
// CTheScripts::bEnableCraneRaise, bEnableCraneLower and bEnableCraneRelease, which gate pad 0 and the touch buttons for
// every winch (REA 13.12: CRope::Update 0x4B85EC, 0x4B881C, 0x4B8834). A player beside the pilot dropped the mission's car.
void (*o_ropeUpdate)(void*) = nullptr;
void H_ropeUpdate(void* rope) {
    static auto* raise = (uint8_t*)game::Addr("_ZN11CTheScripts17bEnableCraneRaiseE");
    static auto* lower = (uint8_t*)game::Addr("_ZN11CTheScripts17bEnableCraneLowerE");
    static auto* release = (uint8_t*)game::Addr("_ZN11CTheScripts19bEnableCraneReleaseE");
    void* holder = Field<void*>(rope, game::ropes::HOLDER);
    uint16_t id = net::Net().Online() && IsVehicle(holder) ? vehicles::KnownId(holder) : 0;
    if (!id || vehicles::OwnedByUs(id) || !raise || !lower || !release) return o_ropeUpdate(rope);
    uint8_t was[3] = {*raise, *lower, *release};
    *raise = *lower = *release = 0;
    o_ropeUpdate(rope);
    *raise = was[0], *lower = was[1], *release = was[2];
}

void ApplyEnv(uint8_t kind, int32_t a, int32_t b) {
    void* me = FindPlayerPed(-1);
    if (kind == ENV_AREA51) Cmd(0x07A8).I(a).Run();                                      // SET_AREA51_SAM_SITE
    else if (kind == ENV_CARRIER) Cmd(0x09E4).I(a).Run();                                // SET_AIRCRAFT_CARRIER_SAM_SITE
    else if (kind == ENV_DARK) Cmd(0x0924).I(a).I(b).Run();                              // SET_DARKNESS_EFFECT
    else if (kind == ENV_ALARM) Cmd(0x097A).F(0.0f).F(0.0f).F(0.0f).I(a).Run();          // REPORT_MISSION_AUDIO_EVENT_AT_POSITION
    else if (kind == ENV_FIRE && me) {
        float f;
        memcpy(&f, &a, 4);
        if (f > 0.0f && f <= 1.0f) Cmd(0x093E).I(GetPedRef(me)).F(f).Run();  // SET_CHAR_FIRE_DAMAGE_MULTIPLIER
    }
}

bool NearHost(float range) {
    void* me = FindPlayerPed(-1);
    float x, y, z;
    int8_t area;
    int mode;
    if (!me || !players::StateOf(net::Net().HostId(), x, y, z, area, mode) || area != game::PlayerArea(me)) return false;
    auto* m = Field<uint8_t*>(me, 0x18);
    game::CVector p = m ? *(game::CVector*)(m + 0x30) : Field<game::CVector>(me, 0x08);
    return std::sqrt((p.x - x) * (p.x - x) + (p.y - y) * (p.y - y) + (p.z - z) * (p.z - z)) < range;
}

void HandleEnv(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    int32_t a = r.I32(), b = r.I32();
    if (r.Ok() && (kind == ENV_ROPE || kind == ENV_WINCH) && from != net::Net().MyId() && FindPlayerPed && FindPlayerPed(-1))
        return kind == ENV_ROPE ? TakeRope(from, a, b) : TakeWinch(from, a, b);
    if (!r.Ok() || !FromHost(from) || kind < ENV_AREA51 || kind > ENV_ALARM || (kind == ENV_ALARM && a != kAlarmStart && a != kAlarmStop))
        return;
    bool here = kind == ENV_DARK ? a != 0 : kind == ENV_ALARM && a == kAlarmStart;
    if (here && !NearHost(300.0f)) return;  // a partner off in another part of the city keeps its daylight and its quiet
    ApplyEnv(kind, a, b);
    g_changed[kind] = kind != ENV_ALARM || a == kAlarmStart;
    LOGI("The host's mission changed the world here too (%u: %d %d)", kind, a, b);
}

// ---- G_MISSION_FX: its effects (CREATE_FX_SYSTEM and kin: the smoke of the burning house, the searchlights' beams of
// "Black Project", the sparks of the finale) made here by the same commands on the same things; a script keeps 32 of
// them (CTheScripts::ScriptEffectSystemArray): ours stay under 24
enum : uint8_t { FX_MAKE = 1, FX_PLAY = 2, FX_STOP = 3, FX_PLAY_KILL = 4, FX_KILL = 5 };
std::map<int32_t, int32_t> g_fx;  // the host's handle, ours

int FxOn(uint8_t kind, uint16_t id) {
    if (kind == 1) return vehicles::HandleOf(id);
    if (kind == 2) return peds::HandleOf(id);
    if (kind == 4) return objectHandleOf ? objectHandleOf(id) : -1;
    return players::HandleOf(net::Net().HostId());
}

void HandleFx(uint8_t from, Reader& r) {
    uint8_t what = r.U8();
    int32_t handle = r.I32();
    if (!FromHost(from)) return;
    if (what == FX_MAKE) {
        uint16_t op = r.U16();
        std::string name = r.Str(32);
        uint8_t kind = r.U8();
        uint16_t id = r.U16();
        float v[6];
        for (float& f : v) f = r.F32();
        bool flag = r.U8() != 0;
        if (!r.Ok() || g_fx.size() >= 24 || name.empty()) return;
        for (char c : name)
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return;
        for (float f : v)
            if (!std::isfinite(f)) return;
        bool plain = op == 0x064B, direction = op == 0x066A || op == 0x066C || op == 0x066E;
        if (!plain && op != 0x0669 && op != 0x066B && op != 0x066D && !direction) return;
        // an effect this game has not (a mod's, or a crafted name) made an empty system, which the next command on it took
        // for a real one (the PC's security check of 09.12): only the names of our own effects
        static auto findBp = game::Fn<void* (*)(void*, const char*)>("_ZN11FxManager_c14FindFxSystemBPEPc");
        static void* fxMan = (void*)game::Addr("g_fxMan");
        if (!findBp || !fxMan || !findBp(fxMan, name.c_str())) {
            static int told = 0;
            if (told++ < 5) LOGW("The host's effect %s: this game has none such, left out", name.c_str());
            return;
        }
        int on = plain ? 0 : FxOn(kind, id);
        if (on < 0) return;
        Cmd c(op);
        c.S(name.c_str());
        if (!plain) c.I(on);
        for (int i = 0; i < (direction ? 6 : 3); ++i) c.F(v[i]);
        int32_t ours = -1;
        c.I(flag ? 1 : 0).Out(&ours).Run();
        if (ours != -1) g_fx[handle] = ours;
        return;
    }
    auto it = g_fx.find(handle);
    if (!r.Ok() || it == g_fx.end()) return;
    if (what == FX_PLAY) Cmd(0x064C).I(it->second).Run();       // PLAY_FX_SYSTEM
    else if (what == FX_STOP) Cmd(0x064E).I(it->second).Run();  // STOP_FX_SYSTEM
    else if (what == FX_PLAY_KILL || what == FX_KILL) {
        Cmd(what == FX_KILL ? 0x0650 : 0x064F).I(it->second).Run();  // KILL_FX_SYSTEM, PLAY_AND_KILL_FX_SYSTEM
        g_fx.erase(it);
    }
}

void MissionOver() {
    if (FindPlayerPed && FindPlayerPed(-1)) {
        float one = 1.0f;
        int32_t fire;
        memcpy(&fire, &one, 4);
        if (g_changed[ENV_AREA51]) ApplyEnv(ENV_AREA51, 1, 0);
        if (g_changed[ENV_CARRIER]) ApplyEnv(ENV_CARRIER, 1, 0);
        if (g_changed[ENV_DARK]) ApplyEnv(ENV_DARK, 0, -1);
        if (g_changed[ENV_FIRE]) ApplyEnv(ENV_FIRE, fire, 0);
        if (g_changed[ENV_ALARM]) ApplyEnv(ENV_ALARM, kAlarmStop, 0);
        for (auto& [host, ours] : g_fx) Cmd(0x0650).I(ours).Run();  // KILL_FX_SYSTEM
    }
    memset(g_changed, 0, sizeof g_changed);
    g_fx.clear();
}

}  // namespace

int (*objectHandleOf)(uint16_t) = nullptr;
std::function<std::string()> hostMission;

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetVehicle = Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetObject = Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    AnimBlockIndex = Fn<int (*)(const char*)>("_ZN12CAnimManager22GetAnimationBlockIndexEPKc");
    RequestModel = Fn<void (*)(int, int)>("_ZN10CStreaming12RequestModelEii");
    MissionDoesntRequire = Fn<void (*)(int)>("_ZN10CStreaming28SetMissionDoesntRequireModelEi");
    if (!FindPlayerPed || !GetVehicle || !GetPedRef) return;
    auto& s = net::Net();
    s.SetHandler(proto::G_VEH_SCRIPT, HandleCarCommand);
    s.SetHandler(proto::G_VEH_CLEAR, HandleClear);
    s.SetHandler(proto::G_CAR_DOOR, HandleCarDoor);
    s.SetHandler(proto::G_PED_NO_COLLIDE, HandleNoCollide);
    s.SetHandler(proto::G_MISSION_IFP, HandleIfp);
    s.SetHandler(proto::G_MISSION_HINT, HandleHint);
    s.SetHandler(proto::G_MISSION_ENV, HandleEnv);
    s.SetHandler(proto::G_MISSION_FX, HandleFx);
    game::Hook("_ZN5CRope6UpdateEv", (void*)H_ropeUpdate, (void**)&o_ropeUpdate);
}

void Update() {
    if (FindPlayerPed && FindPlayerPed(-1) && net::Net().Online()) {
        OwnerRopes();
        if (!g_ropesWanted.empty()) ApplyRopes();
    }
    if (!FindPlayerPed || !FindPlayerPed(-1) || (g_doors.empty() && g_noCollide.empty())) return;
    for (auto it = g_doors.begin(); it != g_doors.end();) {  // on the copy here, and on a new one in the next 10 s
        int handle = vehicles::HandleOf(it->car);
        if (handle >= 0 && it->doneOn.insert(handle).second) RunDoor(*it, handle);
        if (NowMs() > it->until) it = g_doors.erase(it);
        else ++it;
    }
    int me = GetPedRef(FindPlayerPed(-1));
    for (auto it = g_noCollide.begin(); it != g_noCollide.end();) {
        int handle = PersonHandle(it->kind, it->id);
        if (handle >= 0 && handle != me)  // SET_CHAR_USES_COLLISION_CLOSEST_OBJECT_OF_TYPE
            Cmd(0x0985).F(it->x).F(it->y).F(it->z).F(it->radius).I(it->model).I(it->state).I(handle).Run();
        if (handle >= 0 || NowMs() > it->until) it = g_noCollide.erase(it);
        else ++it;
    }
}

// A place of the host's mission where its line waits for our enter key with no help shown (the PC's kSpots with a
// button): "Amphibious Assault"'s bug on the tanker (wuzi2: LOCATE_CHAR_ON_FOOT_3D $PLAYER -1372.733 1495.55 0.858,
// 1.2 1.2 2 at 0x16ED89 of main.scm)
struct ActionSpot {
    const char* mission;
    float x, y, z, rx, ry, rz;
};
constexpr ActionSpot kActionSpots[] = {{"wuzi2", -1372.733f, 1495.55f, 0.858f, 1.2f, 1.2f, 2.0f}};
bool AtActionSpot() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || !hostMission || (game::Field<uint8_t>(me, 0x585) & 1)) return false;  // on foot only (bInVehicle)
    std::string name = hostMission();
    uint8_t* m = game::Field<uint8_t*>(me, 0x18);
    if (name.empty() || !m) return false;
    const auto* p = (const float*)(m + 0x30);
    for (const ActionSpot& a : kActionSpots)
        if (!strcasecmp(name.c_str(), a.mission) && std::fabs(p[0] - a.x) < a.rx && std::fabs(p[1] - a.y) < a.ry &&
            std::fabs(p[2] - a.z) < a.rz)
            return true;
    return false;
}

bool ActionShown() {
    auto& s = net::Net();
    return s.Online() && !s.IsHost() && ((g_actionUntil && NowMs() < g_actionUntil) || AtActionSpot());
}

void Act() {
    Writer w(proto::G_PLAYER_AIM);
    w.U8(2);  // AIM_ENTER: the enter key of the host's mission, pressed by our player (the PC's partner sends its own)
    w.U16(0);
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI("Our action for the host's mission: sent");
}

// not at the host's mission's end: a rope is no mission's (a crane, a winch kept), and one the host stops telling of goes
// in 6 s with its winch
void ClearRopes() {  // the copies go with the session, their winches with them
    g_ropesWanted.clear();
    g_ropesSaid.clear();
    g_winchLetGo.clear();
}

// The world goes: the effects (Fx_c::Reset) and the ropes (CRopes::Init) with it; an old handle could be a new effect's,
// which ours killed (the PC's MissionRules OnGameStarted)
void OnWorldGone() {
    g_fx.clear();
    g_ropesWanted.clear();
    g_ropesSaid.clear();
    g_winchLetGo.clear();
}

void Clear() {
    g_actionUntil = 0;
    MissionOver();
    if (MissionDoesntRequire)
        for (int idx : g_ifps) MissionDoesntRequire(kIfpBase + idx);
    g_ifps.clear();
    g_doors.clear();
    g_noCollide.clear();
}

}  // namespace coop::hostcommands

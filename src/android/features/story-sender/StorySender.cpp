#include "features/story-sender/StorySender.h"
#include "features/story-sender/HostLife.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <strings.h>
#include <unordered_map>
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
#include "shared/game/Ipl.h"
#include "shared/game/Overlay.h"
#include "shared/game/Radar.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/game/VarMap.h"
#include "shared/net/Session.h"

namespace coop::storysender {

const int16_t* (*shownText)(const int16_t*, bool) = nullptr;
void (*prepareCutscene)(const char*) = nullptr;

bool (*ownsJoint)() = nullptr;
void (*partnerHit)(void*, bool) = nullptr;
bool (*partnerJudges)(void*) = nullptr;
bool (*forwardOnly)() = nullptr;
void (*ownSceneLine)(const int16_t*) = nullptr;
bool (*hostMinigame)() = nullptr;
void* (*toyOf)(uint8_t) = nullptr;

std::function<bool()> sideOwning;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

enum : uint8_t { TXT_MSG = 1, TXT_MSG_Q, TXT_BIG, TXT_BIG_Q, TXT_HELP, TXT_CLEAR, TXT_CLEAR_SMALL, TXT_CS_LINE, TXT_TUNE };
enum : uint8_t { BLIP_SET = 1, BLIP_REMOVE = 2, BLIP_CLEAR = 3 };
enum : uint8_t { FADE_ACTIVE = 1, FADE_WIDE = 2, FADE_BLACK = 4 };
enum : uint8_t { CS_LOAD = 1, CS_START = 2, CS_END = 3, CS_FOLLOW = 7 };
enum : uint8_t { VARS_ASK = 1, VARS_VALUES = 2 };
enum : uint8_t { AREA_LOCATE = 0, AREA_SPHERE = 1, AREA_CORONA = 2 };
enum : uint8_t { WEAPON_GIVE = 1, WEAPON_TAKE = 2, WEAPON_TAKE_ALL = 3 };  // G_MISSION_WEAPON
enum : uint8_t { AUDIO_LOAD = 1, AUDIO_ATTACH = 2, AUDIO_POSITION = 3, AUDIO_PLAY = 4, AUDIO_CLEAR = 5 };  // G_MISSION_AUDIO
enum : uint8_t { TO_NOBODY = 0, TO_HOST = 1, TO_PARTNER = 2, TO_PED = 3, TO_VEHICLE = 4 };
// eBlipType
enum : uint8_t { TYPE_CAR = 1, TYPE_CHAR = 2, TYPE_OBJECT = 3, TYPE_COORD = 4, TYPE_CONTACT = 5, TYPE_SPOTLIGHT = 6 };

// CRadar::ms_RadarTrace of this build: 250 traces of 0x30 bytes (CRadar::SetCoordBlip): colour 0, entity handle 4,
// position 8, counter 0x14, scale 0x1C, entrance 0x20 (a pointer), sprite 0x28, the PC's flags byte 0x25 at 0x29 (bit 1
// in use) and its type and display byte 0x26 at 0x2A (display bits 0-1, type bits 2-5)
constexpr int kTraces = 250, kTraceSize = 0x30;
constexpr int kOnscreenSize = 0x154;  // COnscreenTimer: as the PC's (the clock at 0, 4 counters of 0x44 from 0x40)
constexpr int kScriptSpaceSize = 339000;
constexpr int kMatrix = 0x18, kArea = 0x4B, kRotation = 0x6C4;
constexpr uint64_t kVarsAfterJoinMs = 3000, kVarsAfterMissionMs = 5000, kVarsCheckMs = 60000;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
void* (*GetObject)(int) = nullptr;
uint32_t (*CutsceneTimeMs)() = nullptr;
void* (*FindPlayerWanted)(int) = nullptr;
uint8_t* g_space = nullptr;
const int32_t* g_mainSize = nullptr;
void* const* g_active = nullptr;
const int32_t* g_missionFlag = nullptr;
const uint8_t* g_traces = nullptr;
const uint8_t* g_onscreen = nullptr;
const bool* g_csRunning = nullptr;
const char* g_lastPassed = nullptr;  // CStats::LastMissionPassedName (8)
const uint8_t* g_scriptCheckpoints = nullptr;  // CTheScripts::ScriptCheckpointArray: 20 x {u8 used, CCheckpoint* at 8}
const uint8_t* g_scriptSpheres = nullptr;      // CTheScripts::ScriptSphereArray: 16 x 0x18 {used, place 8, radius 0x14}
const int32_t* g_maxWanted = nullptr;           // CWanted::MaximumWantedLevel
const float* g_pedDensity = nullptr;            // CPopulation::PedDensityMultiplier
const float* g_carDensity = nullptr;            // CCarCtrl::CarDensityMultiplier
std::vector<uint8_t> g_lastPolicy;
const uint8_t* g_noMilitary = nullptr;  // CCullZones::bMilitaryZonesDisabled (SET_DISABLE_MILITARY_ZONES)
std::unordered_map<uint16_t, uint16_t> g_toPc;  // our main.scm's variables (offsets) -> the PC's

// ---- what runs
struct Mission {
    bool active = false;
    std::string name;
    std::set<uint32_t> baseline;  // the traces there before it (the world's own blips)
    int32_t moneyAtStart = 0;
    bool passed = false;          // its "MISSION PASSED" came
    std::string passedBefore;     // CStats::LastMissionPassedName at its start
    bool credits = false;         // the story's credits roll (Credits)
} g_m;
bool g_scriptBlack = false, g_wide = false;
float g_fadeSec = 0.5f;
uint8_t g_sentScreen = 0xFF;
uint64_t g_sentScreenMs = 0;
bool g_cutscene = false;
uint64_t g_cutsceneEndMs = 0, g_cutsceneStartMs = 0;
const int32_t* g_csPlayStatus = nullptr;  // CCutsceneMgr::ms_cutscenePlayStatus
const int32_t* g_currArea = nullptr;      // CGame::currArea: the interior being drawn
CVector g_lastPos{};
int8_t g_lastArea = 0;
bool g_hasLast = false;
struct Moved {
    bool pending = false;
    CVector from{};
    int8_t fromArea = 0;
} g_moved;
uint64_t g_varsAt = 0, g_varsCheckMs = 0;
uint32_t g_varsSum = 0;
// The frames the game's scripts ran in (CTheScripts::Process), and their count when our world last began (the menu, a
// save loaded): a new game's script space holds the file's zeros till its MAIN thread ran, and the player is there
// already on its loading screen, where no script runs
uint32_t g_scriptFrames = 0, g_worldFrame = 0;
bool g_scriptsCounted = false;  // the hook is in: without it the values go as before
constexpr uint32_t kVarsAfterFrames = 30;
void (*o_scriptsProcess)() = nullptr;
void H_scriptsProcess() {
    o_scriptsProcess();
    ++g_scriptFrames;
}
struct Area {
    uint32_t id;
    uint8_t kind;
    float x1, y1, x2, y2, z;
    uint64_t seenMs;
};
std::map<uint32_t, Area> g_areas;
std::vector<uint8_t> g_lastAreasMsg, g_lastMarkedMsg, g_lastOnscreen, g_lastContacts;
uint64_t g_areasRepeatMs = 0, g_contactsMs = 0, g_scanMs = 0;

struct Record {  // the PC's BlipRecord
    uint8_t index = 0, type = 0, entKind = 0;
    uint16_t entId = 0;
    CVector pos{};
    uint32_t colour = 0;
    uint16_t size = 0;
    uint8_t sprite = 0, flags = 0, display = 0;
    // the entrance whose street door shows it (inside an interior), by our index: the receiver checks it against its own
    // entrances (game::radar::EnexFor), as the indices come from each game's map files
    int16_t enex = -1;
    bool onEntity = false;  // a car's, a person's or an object's: its place moves with it
    void Write(Writer& w) const {
        w.U8(index), w.U8(type), w.U8(entKind), w.U16(entId);
        w.Vec({pos.x, pos.y, pos.z});
        w.U32(colour), w.U16(size), w.U8(sprite), w.U8(flags), w.U8(display);
        w.I16(enex);
    }
    bool Same(const Record& o) const {
        float d = std::hypot(pos.x - o.pos.x, pos.y - o.pos.y);
        // an entity's blip goes with the partner's copy of it; one of a thing the partner has not, every 20 m
        return type == o.type && entKind == o.entKind && entId == o.entId && d < (onEntity ? 20.0f : 0.5f) && colour == o.colour &&
               size == o.size && sprite == o.sprite && flags == o.flags && display == o.display && enex == o.enex;
    }
};
std::map<uint8_t, Record> g_sentBlips;

CVector Pos(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : CVector{};
}
float Dist(const CVector& a, const CVector& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }
int32_t At(uint32_t off) { return Field<int32_t>(g_space, (int)off); }
int32_t Money() {
    int32_t m = 0;
    Cmd(0x010B).I(0).Out(&m).Run();  // STORE_SCORE
    return m;
}
bool Named(void* s, const char* name) { return s && !strncasecmp((const char*)s + 0x10, name, 8); }
std::string NameOf(void* s) { return std::string((const char*)s + 0x10, strnlen((const char*)s + 0x10, 8)); }
std::string MissionTable() {
    static auto* text = (const char*)game::Addr("TheText");
    return text ? std::string(text + 0x44, strnlen(text + 0x44, 8)) : std::string();
}
bool Partners() { return net::Net().Peers().size() > 1; }  // ours is in the list too

// our own mission's script (its code in the mission block past main.scm), with the mission flag up
void* OwnMission() {
    if (!g_space || !g_mainSize || !g_missionFlag || !g_active || *g_missionFlag <= 0 || *g_missionFlag >= kScriptSpaceSize ||
        !At((uint32_t)*g_missionFlag))
        return nullptr;
    for (void* s = *g_active; s; s = Field<void*>(s, 0)) {
        uint8_t* ip = Field<uint8_t*>(s, 0x20);
        if (ip >= g_space + *g_mainSize && ip < g_space + kScriptSpaceSize) return s;
    }
    return nullptr;
}
// the side activities' missions are each player's own (the PC's SideMission), a property purchase only shows the house,
// and a mission's first frame is "noname" before its SCRIPT_NAME
void* StoryMission() {
    static const char* const kSide[] = {"none",    "dual",    "shtr",    "grav",   "otb",    "pool2",  "lowr",    "zero5",
                                        "shrange", "gymls",   "gymsf",   "gymlv",  "truck",  "quarry", "boat",    "bskool",
                                        "taxiodd", "ambulan", "firetru", "copcar", "burgjb", "freight", "pimp",   "blood",
                                        "kicksta", "tria",    "bcour",   "mtbiker", "stunt", "noname", "buypro1"};
    void* s = OwnMission();
    for (const char* side : kSide)
        if (Named(s, side)) return nullptr;
    return s;
}
bool Hosting() { return net::Net().Online() && net::Net().IsHost() && Partners(); }
void MissionStarted(void* script);
// our story mission (the host's alone), from its first command on: Update finds it after the scripts' frame, and INTRO1
// loads its cutscene in its first frame (the partners never got INTRO1A, 24.11)
bool Replicating() {
    if (!Hosting()) return false;
    if (!g_m.active)
        if (void* mission = StoryMission()) MissionStarted(mission);
    return g_m.active;
}
bool g_owning = false;  // our own side job with others in it
bool Sending() { return Replicating() || (g_owning && net::Net().Online() && Partners()); }  // either: its texts, marks...
// a command of main.scm or the mission's (not a streamed script's: a shop, a gym; not another mod's)
bool StoryScript() {
    void* s = game::CurrentScript();
    uint8_t* ip = s ? Field<uint8_t*>(s, 0x20) : nullptr;
    return ip && g_space && ip >= g_space && ip < g_space + kScriptSpaceSize;
}
bool InMissionScript() {
    void* s = game::CurrentScript();
    uint8_t* ip = s ? Field<uint8_t*>(s, 0x20) : nullptr;
    return ip && g_space && g_mainSize && ip >= g_space + *g_mainSize && ip < g_space + kScriptSpaceSize;
}
bool OnMission() { return g_space && g_missionFlag && *g_missionFlag > 0 && *g_missionFlag < kScriptSpaceSize && At((uint32_t)*g_missionFlag); }
void* Thread(const char* name) {
    for (void* s = g_active ? *g_active : nullptr; s; s = Field<void*>(s, 0))
        if (Named(s, name)) return s;
    return nullptr;
}
// Big Smoke's courier (BCESAR2 by day, BCESAR3 by night, the PC's Courier.cpp): streamed scripts of our game alone,
// outside any mission. Its lines, its blips and the cash bags off its car go to the partners as a mission's do.
bool CourierThread(void* s) { return Named(s, "bcesar2") || Named(s, "bcesar3"); }
bool g_courier = false;
int g_bagModel = 0;                       // BCESAR2's bags: CM_BOX, as on the PC
constexpr uint32_t kCourierBags = 38732;  // their six handles ($38732..$38752; the PC's $33264)
constexpr int kAttachedTo = 0x150;        // CPhysical::m_pAttachedTo (DettachAutoAttachedEntity)

// Big Smoke's courier's vehicles and a quarry job's dumper to destroy take damage from the player only
// (SET_CAR_ONLY_DAMAGED_BY_PLAYER: CPhysical's flags 0x64 bit 22; CVehicle::CanVehicleBeDamaged of this build lets
// through only FindPlayerPed and FindPlayerVehicle then): another player's car ramming one counts as the player's (the
// PC's HookCanBeDamaged), as its bullets count everywhere (vehicles::ApplyHit). The courier's: BCESAR2's Patriot and
// BCESAR3's Sanchez on the host; the dumper (406) of a quarry job running here.
bool (*o_canBeDamaged)(void*, void*, int, uint8_t*) = nullptr;
bool H_canBeDamaged(void* v, void* damager, int weapon, uint8_t* fireOrBullet) {
    uint32_t& flags = Field<uint32_t>(v, 0x64);
    if (!damager || !net::Net().Online() || !(flags & (1u << 22)) || players::CopyOf(damager) < 0)
        return o_canBeDamaged(v, damager, weapon, fireOrBullet);
    int model = Field<int16_t>(v, 0x32);
    bool courier = net::Net().IsHost() && ((model == 470 && Thread("bcesar2")) || (model == 468 && Thread("bcesar3")));
    if (!courier && !(model == 406 && Thread("quarry"))) return o_canBeDamaged(v, damager, weapon, fireOrBullet);
    flags &= ~(1u << 22);
    bool r = o_canBeDamaged(v, damager, weapon, fireOrBullet);
    flags |= 1u << 22;
    return r;
}

// ---- texts
// the PC's text when it has not the key (another translation): its letters past ASCII are its font's; lost: ours had some
std::string Latin(const int16_t* t, bool& lost) {
    std::string out;
    for (int i = 0; t && t[i] && i < 399; ++i) {
        bool ascii = t[i] > 0 && t[i] < 128;
        lost = lost || !ascii;
        out.push_back(ascii ? (char)t[i] : '?');
    }
    return out;
}

void SendText(uint8_t kind, const int16_t* text, uint32_t time, uint16_t flag, const int* nums, uint8_t bools) {
    bool csLine = g_csRunning && *g_csRunning && !game::CurrentScript();  // the cutscene prints its own subtitles
    int at[6] = {};
    if (csLine) {
        if (kind != TXT_MSG_Q) return;
        if (ownSceneLine && text) ownSceneLine(text);
        kind = TXT_CS_LINE;
        at[0] = CutsceneTimeMs ? (int)CutsceneTimeMs() : 0;
        nums = at;
    }
    bool courier = g_courier && CourierThread(game::CurrentScript());
    if (!courier && (!Sending() || (!csLine && !StoryScript()))) return;
    if (partnerJudges && partnerJudges(game::CurrentScript())) return;
    std::string table;
    uint32_t hash = text ? game::GxtHashOf(text, table) : 0;
    bool lost = false;
    std::string latin = Latin(text, lost);
    // A key the PC's texts have not: its game shows what we send instead, and that is readable only where our text is
    // plain ASCII. The phone's "Checkpoint Save" notice in Russian came out there as a help box of question marks
    // (27.11). A help of such a key is a tip about the touch screen: not sent at all.
    if (hash && game::PhoneOnlyKey(hash) && (kind == TXT_HELP || lost)) return;
    Writer w(proto::G_TEXT);
    w.U8(kind);
    w.Str(latin, 399);
    w.U32(time);
    w.U16(flag);
    w.U8(nums ? 1 : 0);
    if (nums)
        for (int i = 0; i < 6; ++i) w.I32(nums[i]);
    w.U8(bools);
    w.U32(hash);
    w.Str(table, 8);
    net::Net().Send(proto::CH_RELIABLE, w);
}

using Text = int16_t*;
void (*o_msg)(const char*, Text, uint32_t, uint16_t, bool) = nullptr;
void (*o_msgQ)(const char*, Text, uint32_t, uint16_t, bool) = nullptr;
void (*o_msgNum)(const char*, Text, uint32_t, uint16_t, int, int, int, int, int, int, bool) = nullptr;
void (*o_msgQNum)(Text, uint32_t, uint16_t, int, int, int, int, int, int, bool) = nullptr;
void (*o_big)(Text, uint32_t, uint16_t) = nullptr;
void (*o_bigQ)(Text, uint32_t, uint16_t) = nullptr;
void (*o_bigNum)(Text, uint32_t, uint16_t, int, int, int, int, int, int) = nullptr;
void (*o_clear)(uint8_t) = nullptr;
void (*o_clearSmall)() = nullptr;
void (*o_help)(const char*, Text, bool, bool, bool, uint32_t) = nullptr;

// the line sent is the game's own: each game shows it its own way (shownText: features/skins, without CJ's name)
void HookMsg(const char* key, Text t, uint32_t time, uint16_t flag, bool brief) {
    SendText(TXT_MSG, t, time, flag, nullptr, brief);
    if (forwardOnly && forwardOnly()) return;  // a line our subtitles off keep from us: the partners' alone
    if (shownText && !(t = (Text)shownText(t, false))) return;
    o_msg(key, t, time, flag, brief);
}
void HookMsgQ(const char* key, Text t, uint32_t time, uint16_t flag, bool brief) {
    SendText(TXT_MSG_Q, t, time, flag, nullptr, brief);
    if (forwardOnly && forwardOnly()) return;
    if (shownText && !(t = (Text)shownText(t, false))) return;
    o_msgQ(key, t, time, flag, brief);
}
void HookMsgNum(const char* key, Text t, uint32_t time, uint16_t flag, int a, int b, int c, int d, int e, int f, bool brief) {
    int n[6] = {a, b, c, d, e, f};
    SendText(TXT_MSG, t, time, flag, n, brief);
    o_msgNum(key, t, time, flag, a, b, c, d, e, f, brief);
}
void HookMsgQNum(Text t, uint32_t time, uint16_t flag, int a, int b, int c, int d, int e, int f, bool brief) {
    int n[6] = {a, b, c, d, e, f};
    SendText(TXT_MSG_Q, t, time, flag, n, brief);
    o_msgQNum(t, time, flag, a, b, c, d, e, f, brief);
}
// our own WASTED and BUSTED are not the mission's: the partner's HUD kept them till its own respawn (the PC's)
bool DeathText(Text t) { return t && (t == game::GxtByKey("DEAD", "") || t == game::GxtByKey("BUSTED", "")); }
void HookBig(Text t, uint32_t time, uint16_t style) {
    if (!DeathText(t)) SendText(TXT_BIG, t, time, style, nullptr, 0);
    o_big(t, time, style);
}
void HookBigQ(Text t, uint32_t time, uint16_t style) {
    SendText(TXT_BIG_Q, t, time, style, nullptr, 0);
    o_bigQ(t, time, style);
}
void HookBigNum(Text t, uint32_t time, uint16_t style, int a, int b, int c, int d, int e, int f) {
    int n[6] = {a, b, c, d, e, f};
    if (g_m.active && t && t == game::GxtByKey("M_PASS", "")) g_m.passed = true;  // "MISSION PASSED! $%d"
    SendText(TXT_BIG, t, time, style, n, 0);
    o_bigNum(t, time, style, a, b, c, d, e, f);
}
// CMessages::AddBigMessageWithNumberQ is not followed: nothing in this build calls it (no slot, no call; 26.11)
void HookClear(uint8_t flag) {
    SendText(TXT_CLEAR, nullptr, 0, flag, nullptr, 0);
    o_clear(flag);
}
void HookClearSmall() {
    SendText(TXT_CLEAR_SMALL, nullptr, 0, 0, nullptr, 0);
    o_clearSmall();
}

// ---- the screen
void SendScreen(bool active, bool changesOnly) {
    uint8_t flags = (active ? FADE_ACTIVE : 0) | (g_wide ? FADE_WIDE : 0) | (active && g_scriptBlack ? FADE_BLACK : 0);
    if (changesOnly && flags == g_sentScreen && NowMs() - g_sentScreenMs < 2000) return;  // a change at once, the same every 2 s
    g_sentScreen = flags, g_sentScreenMs = NowMs();
    Writer w(proto::G_FADE);
    w.U8(flags);
    w.F32(g_fadeSec);
    net::Net().Send(proto::CH_RELIABLE, w);
}
void (*o_fade)(void*, float, int16_t) = nullptr;
void HookFade(void* camera, float seconds, int16_t direction) {
    o_fade(camera, seconds, direction);
    if (!Sending() || !StoryScript()) return;  // the game's own (a door, a death) are not the mission's
    g_scriptBlack = direction == 0;
    g_fadeSec = std::clamp(seconds, 0.1f, 5.0f);
    SendScreen(true, false);
}
void (*o_wideOn)(void*) = nullptr;
void (*o_wideOff)(void*) = nullptr;
void HookWideOn(void* camera) {
    o_wideOn(camera);
    g_wide = true;
}
void HookWideOff(void* camera) {
    o_wideOff(camera);
    g_wide = false;
}

// ---- cutscenes
void SendCutscene(uint8_t op, const char* name, int32_t area) {
    Writer w(proto::G_CUTSCENE);
    w.U8(op);
    w.Str(name ? name : "", 32);
    w.I32(area);
    if (op == CS_LOAD) w.Str(MissionTable(), 8);  // its subtitles are keys of the mission's table
    net::Net().Send(proto::CH_RELIABLE, w);
}
void (*o_loadCutscene)(const char*) = nullptr;
void (*o_startCutscene)() = nullptr;
std::string g_sceneName;                 // our story's cutscene loaded last (its CS_LOAD), for a partner that comes in
const int32_t* g_csLoadStatus = nullptr;  // CCutsceneMgr::ms_cutsceneLoadStatus
// A cutscene of our story loaded or playing goes to a partner that came in or started over (the PC's MissionsResync):
// its start came alone and was ignored. Sent to all: the others play it already and keep it (host-scenes).
void ResendScene() {
    void* me = FindPlayerPed(-1);
    bool loaded = g_csLoadStatus && *g_csLoadStatus != 0;
    if (!g_m.active || g_sceneName.empty() || (!g_cutscene && !loaded) || !me) return;
    SendCutscene(CS_LOAD, g_sceneName.c_str(), 0);
    if (g_cutscene) SendCutscene(CS_START, "", g_currArea ? *g_currArea : Field<int8_t>(me, kArea));
    LOGI("Cutscene %s: again for a partner that came in", g_sceneName.c_str());
}
void HookLoadCutscene(const char* name) {
    if (prepareCutscene && name) prepareCutscene(name);  // its blocks: no IFP is streamed while a cutscene runs
    o_loadCutscene(name);
    // the one before ended in this frame (its end goes out from Update): its end first, or the partner took it for the
    // end of this one and never played it (23.11, PROLOG3 right after PROLOG1)
    if (g_cutscene) {
        g_cutscene = false;
        g_cutsceneEndMs = NowMs();
        if (g_m.active) SendCutscene(CS_END, "", 0);
    }
    if (Replicating() && name) {
        g_sceneName = name;
        SendCutscene(CS_LOAD, name, 0);
        LOGI("Cutscene %s: the partners load it", name);
    }
}
void HookStartCutscene() {
    o_startCutscene();
    void* me = FindPlayerPed(-1);
    if (Replicating() && me) {
        // the interior being drawn, as the PC's host sends it: the scene's script shows its interior (SET_AREA_VISIBLE)
        // with our player left outside it (23.11: PROLOG1's airport, area 14, came white and empty on the PC)
        SendCutscene(CS_START, "", g_currArea ? *g_currArea : Field<int8_t>(me, kArea));
        g_cutscene = true;
        g_cutsceneStartMs = NowMs();
    }
}

// ---- destination markers
void (*o_highlight)(uint64_t, float, float, float, float, float) = nullptr;
void HookHighlight(uint64_t id, float x1, float y1, float x2, float y2, float z) {
    o_highlight(id, x1, y1, x2, y2, z);
    if (!Sending() || !InMissionScript()) return;  // a shop's or a gym's marker (a streamed script) is no mission's
    uint32_t key = (uint32_t)(id ^ (id >> 32));
    g_areas[key] = {key, AREA_LOCATE, x1, y1, x2, y2, z, NowMs()};
}

// DRAW_SPHERE: C3dMarkers::PlaceMarkerSet of type 1 from ProcessCommands900To999, a red circle a mission draws in the
// frames it wants it (OG Loc's at Freddy's door). The radar's contact points and the shadows place markers too: a script's
// command alone counts, as the PC's host takes the command's call.
void (*o_markerSet)(uint64_t, uint16_t, CVector&, float, uint8_t, uint8_t, uint8_t, uint8_t, uint16_t, float, int16_t) = nullptr;
void HookMarkerSet(uint64_t id, uint16_t type, CVector& at, float size, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint16_t pulse,
                   float fraction, int16_t rotate) {
    o_markerSet(id, type, at, size, r, g, b, a, pulse, fraction, rotate);
    if (type != 1 || !Sending() || !InMissionScript()) return;
    uint32_t key = (uint32_t)(id ^ (id >> 32));
    g_areas[key] = {key, AREA_SPHERE, at.x, at.y, size, 0.0f, at.z, NowMs()};
}

// DRAW_CORONA: CCoronas::RegisterCorona from ProcessCommands500To599 and 1200To1299, the coronas a mission or a side
// job draws each frame (Kickstart's 33), keyed by their place as the PC's NoteCorona does (the command's own id is its
// place in the script, one for all of them). The cars' lights and the pickups register theirs outside the scripts.
using CoronaFn = void (*)(uint64_t, void*, uint8_t, uint8_t, uint8_t, uint8_t, const CVector&, float, float, uint8_t, uint8_t, uint8_t,
                          uint8_t, uint8_t, float, bool, float, bool, float, bool, bool);
CoronaFn o_corona = nullptr;
void HookCorona(uint64_t id, void* ent, uint8_t r, uint8_t g, uint8_t b, uint8_t a, const CVector& at, float size, float far,
                uint8_t type, uint8_t flare, uint8_t reflection, uint8_t obstacles, uint8_t unused, float angle, bool longDistance,
                float near, bool fade, float fadeSpeed, bool below, bool delay) {
    o_corona(id, ent, r, g, b, a, at, size, far, type, flare, reflection, obstacles, unused, angle, longDistance, near, fade,
             fadeSpeed, below, delay);
    if (ent || !game::CurrentScript() || !Sending() || !InMissionScript()) return;
    uint32_t key = 0x20000000u | ((uint32_t)(int)(at.x * 4.0f) & 0x3FFFu) << 14 | ((uint32_t)(int)(at.y * 4.0f) & 0x3FFFu);
    g_areas[key] = {key, AREA_CORONA, at.x, at.y, size, (float)((uint32_t)r << 16 | (uint32_t)g << 8 | b), at.z, NowMs()};
}

// ---- scenes on the engine (G_SCENE_CAM, as the PC's HostSceneUpdate): our story mission's scene with no cutscene file,
// its script holding the camera (a command of it took the camera, host-rules) with the bars up or our control off, or
// the bars and the control off together; not the fly-by camera (mode 17). The camera drawn goes to the partners (20
// times a second while it moves, at once on a cut, 4 times a second while it stands, the end reliably), who watch it
// through their engine's scripted camera. CCamera::m_mCameraMatrix of this build at 0x970 (CopyCameraMatrixToRWCam:
// forward 0x980, pos 0x9A0; the PC's 0x984 and 0x9A4), the drawn field of view CDraw::ms_fFOV, the area
// CGame::currArea. The flags of CCamera this build has 6 bytes further than the PC (CCamera::Restore writes
// m_bLookingAtPlayer and m_bLookingAtVector at 0x31, CCamera::Process clears m_bJust_Switched at 0x30, CCam::Process
// m_bPlayerIsInGarage at 0x2C), the active cam at 0x5F, the cams from 0x178 by 0x228, a cam's mode at +0x0E.
enum : uint8_t { SCENE_SAMPLE = 1, SCENE_END = 2, SCENE_CREDITS = 3 };
enum : uint8_t { SCENE_WIDE = 1, SCENE_CONTROL_OFF = 2 };
constexpr int kJustSwitched = 0x30, kLookingAtPlayer = 0x31, kActiveCam = 0x5F, kCams = 0x178, kCamSize = 0x228, kCamMode = 0x0E;
constexpr uint16_t kModeFlyby = 17;
bool g_scriptCam = false;  // our story mission took the camera, till it looks at our player again
const uint8_t* g_theCamera = nullptr;
const float* g_drawFov = nullptr;
bool g_scene = false;
uint8_t g_sceneId = 0, g_shot = 0;
uint64_t g_sceneSentMs = 0;
CVector g_sceneLastSrc{}, g_sceneSentSrc{}, g_sceneSentFront{};
float g_sceneSentFov = 0.0f;

// SET_PLAYER_CONTROL off (CPlayerInfo::MakePlayerSafe: bit 0x20 of CPad::DisablePlayerControls 0x110), not a door or a
// call
bool ControlOff() {
    static auto getPad = game::Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
    void* pad = getPad ? getPad(0) : nullptr;
    return pad && (Field<uint16_t>(pad, 0x110) & 0x20);
}

bool HostScene() {
    if (Field<uint8_t>(g_theCamera, kLookingAtPlayer) || g_cutscene || !Replicating()) g_scriptCam = false;
    uint16_t mode = Field<uint16_t>(g_theCamera, kCams + g_theCamera[kActiveCam] % 3 * kCamSize + kCamMode);
    if (!Replicating() || g_cutscene || mode == kModeFlyby) return false;
    bool off = ControlOff();
    return (g_scriptCam && (g_wide || off)) || (g_wide && off);
}

void SceneUpdate() {
    if (!g_theCamera || !g_drawFov || !g_currArea) return;
    if (!HostScene()) {
        if (g_scene) {
            Writer w(proto::G_SCENE_CAM);
            w.U8(SCENE_END);
            w.U8(g_sceneId);
            net::Net().Send(proto::CH_RELIABLE, w);
            LOGI("Scene %u on the engine: over", g_sceneId);
        }
        g_scene = false;
        return;
    }
    CVector src = Field<CVector>(g_theCamera, 0x9A0), front = Field<CVector>(g_theCamera, 0x980);
    float fov = *g_drawFov;
    bool cut = !g_scene || Field<uint8_t>(g_theCamera, kJustSwitched) || Dist(src, g_sceneLastSrc) > 3.0f;  // a jump: a new shot
    if (!g_scene) {
        ++g_sceneId, g_shot = 0;
        LOGI("Scene %u on the engine: the partners see it", g_sceneId);
    }
    if (cut) ++g_shot;
    g_scene = true, g_sceneLastSrc = src;
    bool moved = Dist(src, g_sceneSentSrc) > 0.01f || Dist(front, g_sceneSentFront) > 0.001f || std::fabs(fov - g_sceneSentFov) > 0.05f;
    if (!cut && NowMs() - g_sceneSentMs < (moved ? 50u : 250u)) return;
    g_sceneSentMs = NowMs(), g_sceneSentSrc = src, g_sceneSentFront = front, g_sceneSentFov = fov;
    Writer w(proto::G_SCENE_CAM);
    w.U8(SCENE_SAMPLE);
    w.U8(g_sceneId);
    w.U8(g_shot);
    w.U32((uint32_t)g_sceneSentMs);
    w.Vec({src.x, src.y, src.z});
    w.Vec({front.x, front.y, front.z});
    w.F32(fov);
    w.I8((int8_t)*g_currArea);
    w.U8((g_wide ? SCENE_WIDE : 0) | (ControlOff() ? SCENE_CONTROL_OFF : 0));
    net::Net().Send(proto::CH_STATE, w);
}

void SendAreas(uint64_t now) {
    Writer w(proto::G_MARKER);
    std::vector<Area> live;
    for (auto it = g_areas.begin(); it != g_areas.end();) {
        if (now - it->second.seenMs > 300) {
            it = g_areas.erase(it);
            continue;
        }
        live.push_back(it->second);
        ++it;
    }
    // the spheres a script adds (ADD_SPHERE, CTheScripts::ScriptSphereArray) go as G_CHECKPOINTS; DRAW_SPHERE's here
    w.U8((uint8_t)std::min<size_t>(live.size(), 40));
    for (size_t i = 0; i < live.size() && i < 40; ++i) {
        const Area& a = live[i];
        w.U32(a.id), w.U8(a.kind), w.F32(a.x1), w.F32(a.y1), w.F32(a.x2), w.F32(a.y2), w.F32(a.z);
    }
    if (w.Buffer() != g_lastAreasMsg) {
        g_lastAreasMsg = w.Buffer();
        g_areasRepeatMs = now;
        net::Net().Send(proto::CH_RELIABLE, w);
    } else if (!live.empty() && now - g_areasRepeatMs >= 500) {  // the partner draws them within 1 s of the latest list
        g_areasRepeatMs = now;
        net::Net().Send(proto::CH_STATE, w);
    }
}

// the script's checkpoints (CREATE_CHECKPOINT) and spheres: CCheckpoint of this build as the PC's (0x38 bytes: type 0,
// place 0x10, direction 0x1C, size 0x2C; CCheckpoints::PlaceMarker)
void SendMarked(bool force) {
    Writer w(proto::G_CHECKPOINTS);
    uint8_t n = 0;
    Writer body;  // no message id: its fields go after the count
    bool on = g_m.active || g_owning;
    for (int i = 0; on && g_scriptCheckpoints && i < 20; ++i) {
        const uint8_t* e = g_scriptCheckpoints + i * 16;
        const uint8_t* cp = Field<const uint8_t*>(e, 8);
        uint16_t type = cp ? Field<uint16_t>(cp, 0) : 0xFFFF;
        if (!e[0] || !cp || type > 8) continue;
        CVector p = Field<CVector>(cp, 0x10), d = Field<CVector>(cp, 0x1C);
        body.U8((uint8_t)i), body.U16(type), body.Vec({p.x, p.y, p.z}), body.Vec({d.x, d.y, d.z}), body.F32(Field<float>(cp, 0x2C));
        ++n;
    }
    for (int i = 0; on && g_scriptSpheres && i < 16; ++i) {
        const uint8_t* s = g_scriptSpheres + i * 0x18;
        if (!s[0]) continue;
        CVector p = Field<CVector>(s, 8);
        body.U8((uint8_t)(32 + i)), body.U16(0), body.Vec({p.x, p.y, p.z}), body.Vec({0, 0, 0}), body.F32(Field<float>(s, 0x14));
        ++n;
    }
    w.U8(n);
    w.Raw(body.Buffer().data(), body.Buffer().size());
    if (!force && w.Buffer() == g_lastMarkedMsg) return;
    g_lastMarkedMsg = w.Buffer();
    net::Net().Send(proto::CH_RELIABLE, w);
}

// ---- the mission's weapons for our player: the partners get them too (CPed::GiveWeapon, ClearWeapons, ClearWeapon from
// the mission's commands; a pickup's, a shop's or a gift's come from no mission's command)
// They go out once the frame's script commands are done (SendWeapons from Update), in the order the mission made them:
// only then is it known whether the mission put the weapon in its player's hand (SET_CURRENT_CHAR_WEAPON follows the
// give), and the partner gets it in hand too, as the PC's host tells (the spray can of "Tagging Up Turf", a camera).
struct WeaponChange {
    uint8_t op;
    int weapon, ammo;
    CVector at;  // where our player was: only those by it lose theirs to a WEAPON_TAKE_ALL (a prison, a search)
};
std::vector<WeaponChange> g_weaponChanges;
void SendWeapon(uint8_t op, int weapon, int ammo) {
    if (g_weaponChanges.size() < 64) g_weaponChanges.push_back({op, weapon, ammo, Pos(FindPlayerPed(-1))});
}
void SendWeapons() {
    if (g_weaponChanges.empty()) return;
    void* me = FindPlayerPed(-1);
    int slot = me ? Field<int8_t>(me, 0x8DC) : -1;  // CPed's active weapon slot, the weapons at 0x730 (0x20 each)
    int inHand = slot >= 0 && slot < 13 ? Field<int32_t>(me, 0x730 + slot * 0x20) : -1;
    for (const WeaponChange& c : g_weaponChanges) {
        // the count as it is now, not what was added (the PC's SendWeaponChanges: the partner's is set to the host's)
        int ammo = c.ammo;
        for (int s = 0; me && c.op == WEAPON_GIVE && s < 13; ++s)
            if (Field<int32_t>(me, 0x730 + s * 0x20) == c.weapon) ammo = std::clamp(Field<int32_t>(me, 0x730 + s * 0x20 + 0x0C), 0, 99999);
        Writer w(proto::G_MISSION_WEAPON);
        w.U8(c.op);
        w.U8((uint8_t)c.weapon);
        w.I32(ammo);
        w.U8(c.op == WEAPON_GIVE && c.weapon == inHand);
        if (c.op == WEAPON_TAKE_ALL) w.Vec({c.at.x, c.at.y, c.at.z});
        net::Net().Send(proto::CH_RELIABLE, w);
    }
    g_weaponChanges.clear();
}
int (*o_giveWeapon)(void*, int, uint32_t, bool) = nullptr;  // eWeaponType CPed::GiveWeapon: the slot it went into
void (*o_clearWeapons)(void*) = nullptr;
void (*o_clearWeapon)(void*, int) = nullptr;
bool OursByMission(void* ped) { return ped && Replicating() && ped == FindPlayerPed(-1) && InMissionScript(); }
// A turret's gun is the vehicle's or the object's: ATTACH_CHAR_TO_CAR, _OBJECT, _BIKE give it through
// CPed::AttachPedToEntity with the ped attached already, and the detach takes it back. Not one the mission gives to keep:
// the PC's partner walked about with the host's minigun (28.10) and kept one with no end of ammo after "Air Raid" (#102).
int HookGiveWeapon(void* ped, int weapon, uint32_t ammo, bool unused) {
    int slot = o_giveWeapon(ped, weapon, ammo, unused);
    if (OursByMission(ped) && weapon > 0 && weapon <= 46 && !Field<void*>(ped, kAttachedTo))
        SendWeapon(WEAPON_GIVE, weapon, (int)std::min<uint32_t>(ammo, 99999));
    return slot;
}
void HookClearWeapons(void* ped) {
    if (OursByMission(ped)) SendWeapon(WEAPON_TAKE_ALL, 0, 0);
    o_clearWeapons(ped);
}
void HookClearWeapon(void* ped, int weapon) {
    if (OursByMission(ped) && weapon > 0 && weapon <= 46) SendWeapon(WEAPON_TAKE, weapon, 0);
    o_clearWeapon(ped, weapon);
}

// ---- the mission's rules near our player: the most stars, whether the police and everybody ignore it and the wanted
// multiplier (CWanted of this build as the PC's: the multiplier at 0x14, the back-off bits at 0x1E, CWanted::Initialise),
// the densities of people and cars, the cities our story opened (STAT_CITY_UNLOCKED)
// clearWanted: the mission wiped its player's stars (CLEAR_WANTED_LEVEL), the partners' go too; stars: the level it set
// (bit 7 no drop), 0xFF none; cityOnly: outside our mission, the last byte 1 (10.12, #190, with the PC's build 23): the
// partners take the cities alone, their own rules stand (an old receiver reads no further than the military byte)
void SendPolicy(bool force, bool clearWanted = false, uint8_t stars = 0xFF, bool cityOnly = false) {
    int32_t city = 0;
    Cmd(0x0652).I(181).Out(&city).Run();  // GET_INT_STAT STAT_CITY_UNLOCKED
    const uint8_t* wanted = FindPlayerWanted ? (const uint8_t*)FindPlayerWanted(-1) : nullptr;
    float mult = wanted ? Field<float>(wanted, 0x14) : 1.0f;
    Writer w(proto::G_MISSION_POLICY);
    w.U8((uint8_t)std::clamp(g_maxWanted ? *g_maxWanted : 6, 0, 6));
    w.U8(wanted ? (uint8_t)(wanted[0x1E] & 5) : 0);  // 1 the police ignore our player, 4 everybody does
    w.F32(std::isfinite(mult) ? std::clamp(mult, 0.0f, 10.0f) : 1.0f);
    w.U8((uint8_t)std::clamp(city, 0, 4));
    w.U8(clearWanted ? 1 : 0);
    w.F32(std::clamp(g_pedDensity ? *g_pedDensity : 1.0f, 0.0f, 10.0f));
    w.F32(std::clamp(g_carDensity ? *g_carDensity : 1.0f, 0.0f, 10.0f));
    w.U8(stars);
    w.U8(g_noMilitary && *g_noMilitary ? 1 : 0);  // Area 69's military zones off ("Black Project")
    if (cityOnly) w.U8(1);
    if (!force && w.Buffer() == g_lastPolicy) return;
    g_lastPolicy = w.Buffer();
    net::Net().Send(proto::CH_RELIABLE, w);
}

// Outside our story mission the cities our story opened go to the partners all the same: their own world's level gave
// them 4 stars out of Los Santos past our missions (#190). With our variables (a partner's ask, a join, a change), on a
// partner's new world (G_RESYNC) and when the level changes; in our mission its own policy carries it.
int g_citySent = -1;
uint64_t g_cityCheckMs = 0;
void SendCity(bool force) {
    auto& s = net::Net();
    if (!s.Online() || !s.IsHost() || g_m.active) return;
    int32_t city = -1;
    Cmd(0x0652).I(181).Out(&city).Run();  // GET_INT_STAT STAT_CITY_UNLOCKED
    if (city < 0 || (!force && city == g_citySent)) return;
    g_citySent = city;
    SendPolicy(true, false, 0xFF, true);
    LOGI("Our city level %d to the partners (no mission of ours)", city);
}

// ---- the mission's lines (CAudioEngine's mission audio slots, from the mission's commands): the partners load the same
// sample, hear it where it is said or from whom, and play it as ours does
void SendAudio(uint8_t op, uint8_t slot, const std::function<void(Writer&)>& rest = nullptr) {
    Writer w(proto::G_MISSION_AUDIO);
    w.U8(op);
    w.U8(slot);
    if (rest) rest(w);
    net::Net().Send(proto::CH_RELIABLE, w);
}
void (*o_preload)(void*, uint8_t, int) = nullptr;
void (*o_play)(void*, uint8_t) = nullptr;
void (*o_clearAudio)(void*, uint8_t) = nullptr;
void (*o_audioAt)(void*, uint8_t, CVector&) = nullptr;
void (*o_audioOnPed)(void*, uint8_t, void*) = nullptr;
void (*o_audioOnObject)(void*, uint8_t, void*) = nullptr;
void (*o_audioOnPhysical)(void*, uint8_t, void*) = nullptr;
// The threads our story mission starts (START_NEW_SCRIPT, host-rules) and theirs: its helpers, as its own (the PC's
// NoteMissionThread). "Cesar Vialpando" says its lines in AUDIOL (a main.scm thread loads, attaches and plays each one,
// its face talks): the scenes on the engine had subtitles and no voices for the partners. Each by its CRunningScript and
// the code it began at (+0x18), as one ended and its slot taken by another thread is no more the mission's.
std::vector<std::pair<void*, const uint8_t*>> g_missionThreads;
bool ThreadOfMission(void* s) {
    if (!s || !g_m.active) return false;
    if (Field<uint8_t>(s, 0x12C)) return true;  // the mission itself (m_bIsMission)
    for (auto& t : g_missionThreads)
        if (t.first == s && Field<const uint8_t*>(s, 0x18) == t.second) return true;
    return false;
}
bool AudioToSend() { return Replicating() && (InMissionScript() || ThreadOfMission(game::CurrentScript())); }
void HookPreload(void* engine, uint8_t slot, int sample) {
    o_preload(engine, slot, sample);
    if (AudioToSend()) SendAudio(AUDIO_LOAD, slot, [&](Writer& w) { w.I32(sample); });
}
void HookPlay(void* engine, uint8_t slot) {
    o_play(engine, slot);
    if (AudioToSend()) SendAudio(AUDIO_PLAY, slot);
}
void HookClearAudio(void* engine, uint8_t slot) {
    o_clearAudio(engine, slot);
    if (AudioToSend()) SendAudio(AUDIO_CLEAR, slot);
}
void HookAudioAt(void* engine, uint8_t slot, CVector& at) {
    o_audioAt(engine, slot, at);
    if (AudioToSend()) SendAudio(AUDIO_POSITION, slot, [&](Writer& w) { w.Vec({at.x, at.y, at.z}); });
}
void HookAudioOnPed(void* engine, uint8_t slot, void* ped) {
    o_audioOnPed(engine, slot, ped);
    if (!AudioToSend() || !ped) return;
    uint8_t to = TO_NOBODY;
    uint16_t id = 0;
    if (ped == FindPlayerPed(-1)) to = TO_HOST;
    else if (int player = players::CopyOf(ped); player >= 0) to = TO_PARTNER, id = (uint16_t)player;
    else if (uint16_t pid = peds::NetIdOf(ped)) to = TO_PED, id = pid;
    if (to == TO_NOBODY) return;  // one of ours the partners have not: they hear it by our player (near it)
    SendAudio(AUDIO_ATTACH, slot, [&](Writer& w) { w.U8(to), w.U16(id); });
}
// On a car (ATTACH_MISSION_AUDIO_TO_CAR: CPhysical) its copy says it; on an object, not shared: heard near the host
// (the PC's HookAttachPhysical, HookAttachObject)
void HookAudioOnPhysical(void* engine, uint8_t slot, void* e) {
    o_audioOnPhysical(engine, slot, e);
    if (!AudioToSend() || !e) return;
    uint16_t id = (Field<uint8_t>(e, 0x5A) & 7) == 2 ? vehicles::KnownId(e) : 0;  // CEntity::m_nType: 2 a vehicle
    if (id) SendAudio(AUDIO_ATTACH, slot, [&](Writer& w) { w.U8(TO_VEHICLE), w.U16(id); });
}
void HookAudioOnObject(void* engine, uint8_t slot, void* e) {
    o_audioOnObject(engine, slot, e);
    if (AudioToSend()) SendAudio(AUDIO_ATTACH, slot, [&](Writer& w) { w.U8(TO_NOBODY), w.U16(0); });
}

// ---- the mission's objects (the PC's features/mission-objects, host side): the partners keep a frozen copy of each
// object of the mission's type (CObject::m_nObjectType 2 at 0x1A0 here, CObject::CanBeDeleted) made since its start,
// moved as ours moves (every 100 ms while it moves, every 2 s at rest), broken when ours broke and gone when ours is, and
// of the objects there before it (main.scm's own) the ones our mission moves (AnnounceScm: the partner's game takes its
// own one there). A partner's hit on its copy comes back as G_OBJ_DAMAGE and is ours. A crate our mission lets its
// player carry (liftable) a partner takes up as its own (G_OBJ_HOLD): its copy here takes ours up with the game's own
// pick up, carries it and puts it down with its owner, and our mission counts it as our player's (host-rules:
// PartnerHolds). In "New Model Army" a partner's RC Goblin carries barrels and planks on a magnet as ours does (MAGNET).
enum : uint8_t { REMOVE_GONE = 0, REMOVE_BROKE = 1 };
// the PC's flags: liftable, in our player's hands, no collision, one our player's gun locks onto, one of main.scm's own,
// one a car knocks away (Loose)
enum : uint8_t { OBJ_LIFTABLE = 1, OBJ_HELD_HOST = 2, OBJ_NO_COLLISION = 4, OBJ_TARGET = 8, OBJ_SCM = 16, OBJ_LOOSE = 32 };
// G_OBJ_HOLD: 3 its enter pressed (a PC's: its put down), 5 it is on that player's magnet, 6 its put down began, 7 that
// player's car knocked its copy away: where that is, until it lies still
enum : uint8_t { HOLD = 1, RELEASE = 2, HOLD_ENTER = 3, HOLD_DENY = 4, MAGNET = 5, HOLD_PUT = 6, PUSH = 7 };
// CObject of this build (the PC's + 0x64): m_nObjectFlags 0x1A4 (0x2000 bIsLiftable, 0x200 bIsTargetable),
// m_nLastWeaponDamage 0x1AC (CObject::ObjectDamage writes it), m_fScale 0x1C0; CEntity's flags 0x28 (1 bUsesCollision,
// 0x80 bIsVisible)
constexpr int kObjectFlags = 0x1A4, kLastWeapon = 0x1AC, kScale = 0x1C0, kEntityFlags = 0x28, kObjectType = 0x1A0;
constexpr uint32_t kLiftable = 0x2000, kTargetable = 0x200;
// CPhysical: m_nPhysicalFlags (4 bDisableCollisionForce, with 0x2000 FREEZE_OBJECT_POSITION), m_vecMoveSpeed,
// m_vecTurnSpeed, m_fDamageIntensity; CObject::m_pObjectInfo (CObjectData::SetObjectData, 4 bytes off its alignment)
constexpr int kPhysicalFlags = 0x64, kMoveSpeed = 0x68, kTurnSpeed = 0x74, kDamage = 0x124, kObjectInfo = 0x1C4;
struct NetObj {
    int handle = -1;
    void* obj = nullptr;
    uint16_t model = 0;
    CVector pos{};
    proto::WireQuat rot;
    int8_t area = 0;
    uint8_t flags = 0;
    float scale = 1.0f;
    bool attached = false, broken = false;
    uint64_t sentMs = 0;
    uint8_t heldBy = 0xFF;    // the player whose copy carries it
    uint64_t heldMs = 0;      // since then
    uint64_t putDownMs = 0;   // its copy was told to put it down, as its owner did
    uint8_t magnetBy = 0xFF;  // the player whose toy's magnet carries it
    uint64_t pushedMs = 0;    // the last PUSH of it
};
std::map<uint16_t, NetObj> g_objs;
uint16_t g_nextObj = 1;
std::set<int> g_objBaseline;  // the objects there before the mission
void (*ObjectDamage)(void*, float, CVector*, CVector*, void*, int) = nullptr;
void (*UpdateRwMatrix)(void*) = nullptr;
void (*UpdateRwFrame)(void*) = nullptr;
void (*WorldRemove)(void*) = nullptr;
void (*WorldAdd)(void*) = nullptr;
void (*SetIsStatic)(void*, bool) = nullptr;  // CObject's
int (*GetVehicleRef)(void*) = nullptr;

// What a ped carries: its hold task's, or its pick up's or put down's (TASK_SIMPLE_HOLD_ENTITY 307, _PICKUP_ENTITY 308,
// _PUTDOWN_ENTITY 309: the entity at 0x10), as the PC's Held. CPed::GetEntityThatThisPedIsHolding of this build counts
// the walk to it (TASK_COMPLEX_GO_PICKUP_ENTITY 310) too.
constexpr int kIntelligence = 0x538, kEventGroup = 0xC8;  // CPed::m_pIntelligence, its CEventGroup (CPlayerInfo::Process)
void* (*FindActiveTask)(void*, int) = nullptr;           // CTaskManager::FindActiveTaskByType (the manager at +8)
void* TaskOf(void* ped, int type) {
    void* intel = ped ? Field<void*>(ped, kIntelligence) : nullptr;
    return intel && FindActiveTask ? FindActiveTask((uint8_t*)intel + 8, type) : nullptr;
}
void* Held(void* ped) {
    for (int type : {307, 308, 309})
        if (void* t = TaskOf(ped, type)) return Field<void*>(t, 0x10);
    return nullptr;
}

// The game's own pick up and put down, given to the copy as CPlayerInfo::Process and CTaskSimpleHoldEntity::ProcessPed
// give them their player (the PC's TakeUp): CTaskComplexGoPickUpEntity with the carry animations (ANIM_GROUP_CARRY 81,
// 0x48 bytes) or CTaskSimplePutDownEntity (0x60), each in a script command event (CEventScriptCommand(TASK_PRIMARY_PRIMARY,
// task, false) into the ped's event group: the group keeps a copy, the event's own task goes with the event). A copy of a
// player puts down nothing by its pad here (CopyPed: DropItemJustDown is no): its owner's put down comes as HOLD_PUT
// (a PC's enter, HOLD_ENTER, as well).
void* (*TaskNew)(size_t) = nullptr;                    // CTask::operator new
void (*GoPickUpTask)(void*, void*, int) = nullptr;     // CTaskComplexGoPickUpEntity(entity, AssocGroupId)
void (*PutDownTask)(void*) = nullptr;                  // CTaskSimplePutDownEntity()
void (*ScriptEvent)(void*, int, void*, bool) = nullptr;
void (*ScriptEventGone)(void*) = nullptr;               // ~CEventScriptCommand
void* (*AddEvent)(void*, void*, bool) = nullptr;       // CEventGroup::Add
bool GiveTask(void* ped, size_t size, const std::function<void(void*)>& make) {
    if (!ped || !Field<void*>(ped, kIntelligence) || !TaskNew || !ScriptEvent || !ScriptEventGone || !AddEvent) return false;
    void* task = TaskNew(size);
    if (!task) return false;
    make(task);
    alignas(16) uint8_t ev[0x40] = {};
    ScriptEvent(ev, 3, task, false);
    AddEvent((uint8_t*)Field<void*>(ped, kIntelligence) + kEventGroup, ev, false);
    ScriptEventGone(ev);
    return true;
}
void TakeUp(void* ped, void* obj) {
    if (GoPickUpTask) GiveTask(ped, 0x48, [obj](void* t) { GoPickUpTask(t, obj, 81); });
}
void PutDown(void* ped) {
    if (PutDownTask) GiveTask(ped, 0x60, [](void* t) { PutDownTask(t); });
}

proto::WireQuat RotationOf(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    if (!m) return {};
    return vehicles::FromAxes({*(CVector*)(m + 0x00), *(CVector*)(m + 0x10), *(CVector*)(m + 0x20)});
}
// where another game put it (the rotation comes normalized off the wire, WireQuat::Read): out of the world's lists and
// back, as the game moves an entity
void Place(void* o, const Vec3& at, const proto::WireQuat& rot) {
    uint8_t* m = Field<uint8_t*>(o, kMatrix);
    if (!m || !WorldRemove || !WorldAdd || !UpdateRwMatrix || !UpdateRwFrame) return;
    WorldRemove(o);
    vehicles::Axes a = vehicles::ToAxes(rot);
    *(CVector*)m = a.right, *(CVector*)(m + 0x10) = a.forward, *(CVector*)(m + 0x20) = a.up;
    *(CVector*)(m + 0x30) = {at.x, at.y, at.z};
    UpdateRwMatrix(o);
    UpdateRwFrame(o);
    WorldAdd(o);
}
// What only a car moves (the PC's Loose): heavy (the panes of glass have a mass of 9999), not smashed by a hit, not frozen
// by the script, its uproot limit one a car gets over. Of the missions' objects these are the wrecks on the streets of "End
// of the Line" (la_fuckcar1, la_fuckcar2) and nothing else: this build's object.dat has the PC's numbers.
bool Loose(void* o) {
    void* info = Field<void*>(o, kObjectInfo);  // +0x00 mass, +0x14 uproot limit, +0x1C collision damage effect
    if (!info || !SetIsStatic || (Field<uint32_t>(o, kPhysicalFlags) & 4)) return false;
    float mass = Field<float>(info, 0x00), uproot = Field<float>(info, 0x14);
    return mass >= 1000.0f && mass < 9000.0f && uproot > 0.0f && uproot <= 200.0f && !Field<uint8_t>(info, 0x1C);
}
void TakeObjectBaseline() {
    g_objBaseline.clear();
    for (int h : game::PoolHandles("_ZN6CPools14ms_pObjectPoolE")) g_objBaseline.insert(h);
}
bool Broken(void* o) { return !(Field<uint8_t>(o, kEntityFlags) & 0x81); }  // smashed: no rendering, no collision
float ScaleOf(void* o) {
    float s = Field<float>(o, kScale);
    return std::isfinite(s) && s > 0.0f && s <= 50.0f ? s : 1.0f;
}
uint8_t FlagsOf(void* o) {
    uint32_t f = Field<uint32_t>(o, kObjectFlags);
    uint8_t r = (f & kLiftable) ? OBJ_LIFTABLE : 0;
    if (Held(FindPlayerPed(-1)) == o) r |= OBJ_HELD_HOST;
    if (!(Field<uint8_t>(o, kEntityFlags) & 1)) r |= OBJ_NO_COLLISION;
    if (f & kTargetable) r |= OBJ_TARGET;
    if (Loose(o)) r |= OBJ_LOOSE;
    return r;
}
// What an object of ours rides, after its state's fields (the PC's WriteRide, 29.11): the vehicle's model and place, and
// CPhysical's attachment as the game keeps it (this build's, read off both of CPhysical::AttachEntityToEntity: the
// offset at 0x158, the angles at 0x164, the quaternion at 0x170). The copies ride their copy of that vehicle by it: put
// where ours was at each state, ten a second, the crates of "Catalyst" went back and forth on the train's copy.
void WriteRide(Writer& w, void* o) {
    void* to = o ? Field<void*>(o, kAttachedTo) : nullptr;
    if (!to || (Field<uint8_t>(to, 0x5A) & 7) != 2) return;  // CEntity's type: a vehicle
    CVector at = Pos(to), off = Field<CVector>(o, 0x158), ang = Field<CVector>(o, 0x164);
    w.U16(Field<uint16_t>(to, 0x32));
    w.Vec({at.x, at.y, at.z});
    w.Vec({off.x, off.y, off.z});
    w.Vec({ang.x, ang.y, ang.z});
    for (int i = 0; i < 4; ++i) w.F32(Field<float>(o, 0x170 + 4 * i));
}
void SendObject(uint8_t msg, uint16_t id, const NetObj& o) {
    Writer w(msg);
    w.U16(id);
    if (msg == proto::G_OBJ_CREATE) w.U16(o.model);
    w.Vec({o.pos.x, o.pos.y, o.pos.z});
    o.rot.Write(w);
    if (msg == proto::G_OBJ_CREATE) w.I8(o.area), w.U8(o.broken), w.U8(o.attached), w.F32(o.scale), w.U8(o.flags);
    else w.U8(o.attached), w.F32(o.scale), w.U8(o.flags), w.I8(o.area), WriteRide(w, o.obj);
    net::Net().Send(msg == proto::G_OBJ_CREATE ? proto::CH_RELIABLE : proto::CH_STATE, w);
}
void SendDeny(uint16_t id) {
    Writer w(proto::G_OBJ_HOLD);
    w.U8(HOLD_DENY), w.U16(id);
    net::Net().Send(proto::CH_RELIABLE, w);
}
bool Announced(void* o) {
    for (auto& [id, no] : g_objs)
        if (no.obj == o) return true;
    return false;
}
void Announce(int h, void* o, bool scm = false) {
    if (g_objs.size() >= 64) return;
    NetObj no;
    no.handle = h, no.obj = o, no.model = Field<uint16_t>(o, 0x32);
    no.pos = Pos(o), no.rot = RotationOf(o), no.area = Field<int8_t>(o, kArea), no.sentMs = NowMs();
    no.flags = FlagsOf(o) | (scm ? OBJ_SCM : 0), no.scale = ScaleOf(o), no.attached = Field<void*>(o, kAttachedTo) != nullptr;
    no.broken = Broken(o);
    uint16_t id = g_nextObj++;
    g_objs[id] = no;
    SendObject(proto::G_OBJ_CREATE, id, no);
    LOGI("Mission object %04X (model %d) announced%s", id, no.model, scm ? " (main.scm's own)" : "");
}

// a partner's copy carries it: taken up by the game's task, through the house's door with its carrier. A copy that did
// not take it within 2 s (busy with something else) holds it on its chest (ATTACH_OBJECT_TO_CHAR, the PC's 0, 0.45,
// 0.25); one that put it down as its owner did waits 3 s for its owner's release (where it really lies)
void* HolderOf(const NetObj& no) {
    int h = no.heldBy != 0xFF ? players::HandleOf(no.heldBy) : -1;
    return h >= 0 ? GetPed(h) : nullptr;
}
void FollowHolder(NetObj& no) {
    void* ped = HolderOf(no);
    if (!ped) return;
    Field<int8_t>(no.obj, kArea) = Field<int8_t>(ped, kArea);
    if (Held(ped) == no.obj || NowMs() - no.heldMs < 2000 || NowMs() - no.putDownMs < 3000) return;
    if (Field<void*>(no.obj, kAttachedTo) != ped)
        Cmd(0x069B).I(no.handle).I(players::HandleOf(no.heldBy)).F(0.0f).F(0.45f).F(0.25f).F(0.0f).F(0.0f).F(0.0f).Run();
}
// put down by its carrier (where its game put it) or let go (its carrier left, the session or the mission ended: where
// it is). The copy lets go of it (DROP_OBJECT: CTaskSimpleHoldEntity::DropEntity without the put down's move).
void ReleaseHeld(NetObj& no, const Vec3* at, const proto::WireQuat* rot) {
    void* ped = HolderOf(no);
    int pedHandle = no.heldBy != 0xFF ? players::HandleOf(no.heldBy) : -1;
    no.heldBy = 0xFF;
    if (GetObject(no.handle) != no.obj) return;
    if (ped && Held(ped) == no.obj) Cmd(0x070B).I(pedHandle).I(0).Run();  // DROP_OBJECT
    if (Field<void*>(no.obj, kAttachedTo)) Cmd(0x0682).I(no.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
    if (at && rot) Place(no.obj, *at, *rot);
    Cmd(0x0382).I(no.handle).I(1).Run();  // SET_OBJECT_COLLISION
    if (no.flags & OBJ_LIFTABLE) Field<uint32_t>(no.obj, kObjectFlags) |= kLiftable;
}

// "New Model Army" for the others (the PC's 02.11 rule): a partner's RC Goblin over the war table (area 10) carries a
// magnet as ours does (zero4: GET_OFFSET_FROM_CAR_IN_WORLD_COORDS 0,0,-1, LOCATE_OBJECT_3D of 1 m, its button,
// ATTACH_OBJECT_TO_CAR): its game takes up the copies of the table's barrels and planks and drops them, and ours carries
// the real ones under its toy's copy (OP_TOY, rc-toys). The bomb stays ours: the script blows up only what its own magnet
// dropped. Our magnets are of type 6 (OBJECT_MISSION2): out of our saves and of this scan.
std::map<uint8_t, int> g_theirMagnets;  // the magnet under each other player's toy
bool TableToy(void* v) { return v && Field<int16_t>(v, 0x32) == 501 && Field<int8_t>(v, kArea) == 10; }
float MagnetTurn(uint16_t model) { return model == game::UsedObjectModel("BARREL2") ? 90.0f : 0.0f; }  // as zero4 hangs them
int HangMagnet(void* toy) {  // a MINI_MAGNET under the toy, as zero4 hangs its own (no collision: it only shows)
    int model = game::UsedObjectModel("MINI_MAGNET");
    if (model <= 0 || !GetVehicleRef || !game::ModelReady(model) || !game::PoolRoom("_ZN6CPools14ms_pObjectPoolE", game::kKeepObjects))
        return -1;
    CVector p = Pos(toy);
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
void TakeDownMagnet(int& h) {
    if (h >= 0 && GetObject(h)) Cmd(0x0108).I(h).Run();  // DELETE_OBJECT
    h = -1;
}
// the real one off the other player's magnet, where that player's copy hung (it falls from there)
void ReleaseMagnet(NetObj& no, const Vec3* at, const proto::WireQuat* rot) {
    no.magnetBy = 0xFF;
    if (GetObject(no.handle) != no.obj) return;
    if (Field<void*>(no.obj, kAttachedTo)) Cmd(0x0682).I(no.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
    if (at && rot) Place(no.obj, *at, *rot);
}
void* ToyOf(uint8_t id) { return toyOf ? toyOf(id) : nullptr; }
// the magnets under the other players' toys, and what they carry: let go when the toy is gone, or when another magnet
// took it (the mission's own, ours, attaches it to its toy): that player's game is told
void HostMagnets() {
    for (auto& [id, peer] : net::Net().Peers()) {
        if (id == net::Net().MyId()) continue;
        void* toy = ToyOf(id);
        auto it = g_theirMagnets.find(id);
        int h = it != g_theirMagnets.end() ? it->second : -1;
        if (TableToy(toy) && (h < 0 || !GetObject(h))) h = HangMagnet(toy);
        else if (!TableToy(toy)) TakeDownMagnet(h);
        g_theirMagnets[id] = h;
    }
    for (auto& [netId, no] : g_objs) {
        if (no.magnetBy == 0xFF) continue;
        void* toy = ToyOf(no.magnetBy);
        if (!toy || GetObject(no.handle) != no.obj) {
            ReleaseMagnet(no, nullptr, nullptr);
        } else if (Field<void*>(no.obj, kAttachedTo) != toy) {
            SendDeny(netId);
            LOGI("Mission object %04X: taken off player %d's magnet", netId, no.magnetBy);
            no.magnetBy = 0xFF;
        }
    }
}

// a crate in a partner's hands or on its magnet is ours again (solid, to take up): the session or the mission ended
void LetAllGo() {
    for (auto& [id, no] : g_objs) {
        if (no.heldBy != 0xFF) ReleaseHeld(no, nullptr, nullptr);
        if (no.magnetBy != 0xFF) ReleaseMagnet(no, nullptr, nullptr);
    }
}
// G_OBJ_HOLD from a partner (mission-objects passes it on): its player took up its copy of our crate, put it down, began
// to put it down, or took it up on its toy's magnet
void PartnerHold(uint8_t from, uint8_t op, uint16_t id, Reader& r) {
    auto it = g_objs.find(id);
    if (from == net::Net().MyId() || it == g_objs.end() || GetObject(it->second.handle) != it->second.obj) return;
    NetObj& no = it->second;
    if (op == MAGNET) {
        void* toy = ToyOf(from);
        // on a magnet already (ours, Berkley's), or carried
        if (!toy || !GetVehicleRef || Field<void*>(no.obj, kAttachedTo) || no.heldBy != 0xFF || (no.magnetBy != 0xFF && no.magnetBy != from))
            return SendDeny(id);
        no.magnetBy = from;
        int th = GetVehicleRef(toy);
        Cmd(0x0681).I(no.handle).I(th).F(0.0f).F(0.0f).F(-1.2f).F(0.0f).F(MagnetTurn(no.model)).F(0.0f).Run();  // ATTACH_OBJECT_TO_CAR
        Cmd(0x050E).I(no.handle).I(th).Run();  // SORT_OUT_OBJECT_COLLISION_WITH_CAR, as zero4
        LOGI("Mission object %04X: on player %d's magnet", id, from);
        return;
    }
    if (op == PUSH) {
        Vec3 p = r.Vec();
        proto::WireQuat q;
        q.Read(r);
        Vec3 v = r.Vec(), t = r.Vec();
        bool moving = r.U8() != 0;
        auto ok = [](const Vec3& a, float most) {
            return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z) && std::fabs(a.x) <= most &&
                   std::fabs(a.y) <= most && std::fabs(a.z) <= most;
        };
        if (!r.Ok() || !ok(p, 1e5f) || !ok(v, 5.0f) || !ok(t, 5.0f) || !Loose(no.obj) || Broken(no.obj) ||
            Field<void*>(no.obj, kAttachedTo) || Dist(Pos(no.obj), {p.x, p.y, p.z}) > 100.0f)
            return;
        if (NowMs() - no.pushedMs > 2000) LOGI("Mission object %04X: knocked away by player %d's car", id, from);
        no.pushedMs = NowMs();
        bool isStatic = (Field<uint8_t>(no.obj, kEntityFlags) & 4) != 0;  // CEntity::m_bIsStatic
        if (isStatic == moving) SetIsStatic(no.obj, !moving);
        Place(no.obj, p, q);  // on the moving list, or off it, by that
        Field<CVector>(no.obj, kMoveSpeed) = moving ? CVector{v.x, v.y, v.z} : CVector{};
        Field<CVector>(no.obj, kTurnSpeed) = moving ? CVector{t.x, t.y, t.z} : CVector{};
        if (!moving) Field<float>(no.obj, kDamage) = 0.0f;  // a still one keeps its last, and a weaker hit is not recorded
        return;
    }
    if (op == RELEASE || op == HOLD_ENTER || op == HOLD_PUT) {
        Vec3 p{};
        proto::WireQuat q;
        if (op == RELEASE) p = r.Vec(), q.Read(r);
        bool placed = op == RELEASE && r.Ok() && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        if (op == RELEASE && no.magnetBy == from) {
            ReleaseMagnet(no, placed ? &p : nullptr, placed ? &q : nullptr);
            LOGI("Mission object %04X: dropped by player %d's magnet", id, from);
        } else if (op == RELEASE && no.heldBy == from) {
            ReleaseHeld(no, placed ? &p : nullptr, placed ? &q : nullptr);
            LOGI("Mission object %04X: put down by player %d", id, from);
        } else if (op != RELEASE && no.heldBy == from) {  // its put down began (a PC's enter): its copy's too, if it holds it
            void* ped = HolderOf(no);
            void* hold = TaskOf(ped, 307);
            if (hold && Field<void*>(hold, 0x10) == no.obj && !TaskOf(ped, 309) && NowMs() - no.putDownMs > 1000) {
                PutDown(ped);
                no.putDownMs = NowMs();
            }
        }
        return;
    }
    if (op != HOLD) return;
    if (Held(FindPlayerPed(-1)) == no.obj || (no.heldBy != 0xFF && no.heldBy != from) || no.magnetBy != 0xFF ||
        !(no.flags & OBJ_LIFTABLE))
        return SendDeny(id);  // ours has it (or another's): its player drops its copy
    no.heldBy = from, no.heldMs = NowMs(), no.putDownMs = 0;
    Cmd(0x0382).I(no.handle).I(0).Run();                  // SET_OBJECT_COLLISION: carried
    Field<uint32_t>(no.obj, kObjectFlags) &= ~kLiftable;  // our player cannot take it from the partner's hands
    if (Field<void*>(no.obj, kAttachedTo)) Cmd(0x0682).I(no.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run();  // DETACH_OBJECT
    TakeUp(HolderOf(no), no.obj);
    LOGI("Mission object %04X: carried by player %d", id, from);
}
void ScanObjects() {
    if (g_m.active)
        for (int h : game::PoolHandles("_ZN6CPools14ms_pObjectPoolE")) {
            void* o = g_objBaseline.count(h) ? nullptr : GetObject(h);
            if (o && Field<uint8_t>(o, kObjectType) == 2 && !Announced(o)) Announce(h, o);  // OBJECT_MISSION
        }
    // the courier's bags once off its car (on it they are its load, not shown). A handle not yet written can name another
    // object (CPools::GetObject checks no bounds but the sign): the bag's model and type besides.
    for (int i = 0; g_courier && g_bagModel > 0 && Thread("bcesar2") && i < 6; ++i) {
        int h = At(kCourierBags + (uint32_t)i * 4);
        void* o = GetObject(h);
        if (o && Field<uint16_t>(o, 0x32) == g_bagModel && Field<uint8_t>(o, 0x1A0) == 2 && !Field<void*>(o, kAttachedTo) && !Announced(o))
            Announce(h, o);
    }
    for (auto it = g_objs.begin(); it != g_objs.end();) {
        NetObj& no = it->second;
        void* o = GetObject(no.handle);
        if (o != no.obj || Field<uint16_t>(o, 0x32) != no.model) {  // gone (its slot may hold another one now)
            Writer w(proto::G_OBJ_REMOVE);
            w.U16(it->first), w.U8(REMOVE_GONE), w.U8(0);
            net::Net().Send(proto::CH_RELIABLE, w);
            it = g_objs.erase(it);
            continue;
        }
        if (Broken(o)) {  // the copies break as ours did (the same damage path shows the same shards there)
            if (!no.broken) {
                no.broken = true;
                Writer w(proto::G_OBJ_REMOVE);
                w.U16(it->first), w.U8(REMOVE_BROKE), w.U8(Field<uint8_t>(o, kLastWeapon));
                net::Net().Send(proto::CH_RELIABLE, w);
                LOGI("Mission object %04X broke", it->first);
            }
            ++it;
            continue;
        }
        no.broken = false;
        if (no.heldBy != 0xFF) FollowHolder(no);
        CVector p = Pos(o);
        proto::WireQuat q = RotationOf(o);
        int8_t area = Field<int8_t>(o, kArea);
        uint8_t flags = no.heldBy != 0xFF ? no.flags : FlagsOf(o) | (no.flags & OBJ_SCM);  // carried by a partner: as it was
        bool attached = Field<void*>(o, kAttachedTo) != nullptr;
        float scale = ScaleOf(o);
        float turn = std::fabs(q.x - no.rot.x) + std::fabs(q.y - no.rot.y) + std::fabs(q.z - no.rot.z) + std::fabs(q.w - no.rot.w);
        bool moved = Dist(p, no.pos) > 0.02f || turn > 0.01f || area != no.area || flags != no.flags || attached != no.attached ||
                     scale != no.scale;
        if ((moved && NowMs() - no.sentMs >= 100) || NowMs() - no.sentMs >= 2000) {
            no.pos = p, no.rot = q, no.area = area, no.flags = flags, no.attached = attached, no.scale = scale, no.sentMs = NowMs();
            SendObject(proto::G_OBJ_SYNC, it->first, no);
        }
        ++it;
    }
}
// CLEAR_AREA of our story mission (the PC's HookScriptClearArea, CWorld::ClearExcitingStuffFromArea): alone the game
// removes the empty ordinary cars where the mission puts its own next, but a partner's car left there stayed (its copy is
// a mission's car here): "Ryder" put Ryder's car on one at the pizza place and failed. Those copies go, their owners
// delete them.
void (*o_clearArea)(const CVector&, float, uint8_t) = nullptr;
void HookClearArea(const CVector& at, float radius, uint8_t flag) {
    o_clearArea(at, radius, flag);
    void* s = game::CurrentScript();
    if (!s || !Field<uint8_t>(s, 0x12C) || !Replicating() || !std::isfinite(radius)) return;  // CRunningScript: a mission
    std::vector<uint16_t> ids = vehicles::ClearMirrors(at, radius);
    if (ids.empty()) return;
    if (ids.size() > 255) ids.resize(255);
    Writer w(proto::G_VEH_CLEAR);
    w.U8((uint8_t)ids.size());
    for (uint16_t id : ids) w.U16(id);
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI("CLEAR_AREA at %.0f %.0f, radius %.0f: %zu cars of the other players cleared", at.x, at.y, radius, ids.size());
}

// a partner hit its copy of ours: ours takes it (CObject::ObjectDamage at its own place, by our player)
void HandleObjectDamage(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    float damage = r.F32();
    int weapon = r.U8();
    // the host's story mission, or our side job with others in it (a joint range's targets)
    bool ours = net::Net().IsHost() || (ownsJoint && ownsJoint());
    if (!r.Ok() || !ours || from == net::Net().MyId() || !ObjectDamage || !std::isfinite(damage) || damage <= 0.0f || damage >= 10000.0f)
        return;
    auto it = g_objs.find(id);
    if (it == g_objs.end() || GetObject(it->second.handle) != it->second.obj) return;
    CVector at = Pos(it->second.obj), dir{0.0f, 0.0f, 1.0f};
    bool shown = (Field<uint32_t>(it->second.obj, 0x28) & 0x80) != 0;  // CEntity::bIsVisible
    // the mission counts its player's hits: the partner's count as ours (the PC's host does so)
    ObjectDamage(it->second.obj, damage, &at, &dir, FindPlayerPed(-1), weapon);
    if (partnerHit) partnerHit(it->second.obj, shown);
}

// a partner's photo holds our people and objects (G_PHOTO): marked as our camera marks them, for our mission's checks
void HandlePhoto(uint8_t from, Reader& r) {
    if (!net::Net().IsHost() || from == net::Net().MyId() || !FindPlayerPed(-1)) return;
    static auto getPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    int peds = 0, objects = 0;
    for (int n = r.U8(); n > 0 && r.Ok(); --n) {
        uint16_t id = r.U16();
        int h = r.Ok() && peds::OwnedByUs(id) ? peds::HandleOf(id) : -1;
        if (void* p = h >= 0 && getPed ? getPed(h) : nullptr) Field<uint32_t>(p, 0x588) |= 1u << 18, ++peds;  // bHasBeenPhotographed
    }
    for (int n = r.U8(); n > 0 && r.Ok(); --n) {
        auto it = g_objs.find(r.U16());
        if (r.Ok() && it != g_objs.end() && GetObject(it->second.handle) == it->second.obj)
            Field<uint32_t>(it->second.obj, 0x1A4) |= 0x1000, ++objects;  // bIsPhotographed
    }
    LOGI("Player %d photographed %d of our people and %d of our objects", from, peds, objects);
}

// ---- blips
void ScanBlips(bool force) {
    std::set<uint8_t> present;
    void* me = FindPlayerPed(-1);
    for (int i = 0; g_traces && i < kTraces; ++i) {
        const uint8_t* t = g_traces + i * kTraceSize;
        uint8_t flags = t[0x29], td = t[0x2A];
        if (!(flags & 2)) continue;
        if (g_m.baseline.count(((uint32_t)Field<uint16_t>(t, 0x14) << 8) | (uint32_t)i)) continue;
        Record b;
        b.index = (uint8_t)i;
        b.type = (td >> 2) & 0xF;
        b.display = td & 3;
        b.colour = Field<uint32_t>(t, 0);
        b.size = Field<uint16_t>(t, 0x1C);
        b.sprite = t[0x28];
        b.flags = flags;
        b.pos = Field<CVector>(t, 0x08);
        b.enex = (int16_t)game::radar::EnexIndex(Field<void*>(t, 0x20));
        int handle = Field<int32_t>(t, 0x04);
        if (t == game::radar::Of(game::radar::MapTarget())) continue;  // the map's waypoint: the partners have it as ours
        if (game::radar::IsMine(i)) continue;  // another game's blip shown here
        if (b.type == TYPE_CAR) {
            void* v = GetVehicle(handle);
            if (!v) continue;
            b.pos = Pos(v), b.onEntity = true;
            if (uint16_t id = vehicles::NetIdOf(v)) b.entKind = 1, b.entId = id;
        } else if (b.type == TYPE_CHAR) {
            void* p = GetPed(handle);
            if (!p) continue;
            if (players::CopyOf(p) >= 0) continue;  // a copy's mark of another player: each game draws its own
            b.pos = Pos(p), b.onEntity = true;
            if (p == me) b.entKind = 3, b.entId = net::Net().MyId();
            else if (uint16_t id = peds::NetIdOf(p)) b.entKind = 2, b.entId = id;
        } else if (b.type == TYPE_OBJECT) {
            void* o = GetObject(handle);
            if (!o) continue;
            b.pos = Pos(o), b.onEntity = true;
            for (auto& [id, no] : g_objs)  // announced (a mission's object, a courier's bag): on its copy, as the PC's host
                if (no.obj == o) b.entKind = 4, b.entId = id;
        } else if (b.type != TYPE_COORD && b.type != TYPE_CONTACT && b.type != TYPE_SPOTLIGHT) {
            continue;  // pickups, airstrips
        }
        present.insert(b.index);
        auto it = g_sentBlips.find(b.index);
        if (!force && it != g_sentBlips.end() && it->second.Same(b)) continue;
        g_sentBlips[b.index] = b;
        Writer w(proto::G_BLIP);
        w.U8(BLIP_SET);
        b.Write(w);
        net::Net().Send(proto::CH_RELIABLE, w);
    }
    for (auto it = g_sentBlips.begin(); it != g_sentBlips.end();) {
        if (present.count(it->first)) {
            ++it;
            continue;
        }
        Writer w(proto::G_BLIP);
        w.U8(BLIP_REMOVE);
        w.U8(it->first);
        net::Net().Send(proto::CH_RELIABLE, w);
        it = g_sentBlips.erase(it);
    }
}

// the story's start points (contact points, not the properties', the save disks' or the gyms'), at any time
void SendContacts(bool force) {
    Writer w(proto::G_CONTACTS);
    Writer body;  // no message id: its fields go after the count
    uint8_t n = 0;
    for (int i = 0; g_traces && i < kTraces && n < 64; ++i) {
        const uint8_t* t = g_traces + i * kTraceSize;
        uint8_t sprite = t[0x28];
        if (!(t[0x29] & 2) || ((t[0x2A] >> 2) & 0xF) != TYPE_CONTACT || sprite == 31 || sprite == 32 || sprite == 35 || sprite == 54)
            continue;
        CVector p = Field<CVector>(t, 0x08);
        body.Vec({p.x, p.y, p.z}), body.U8(sprite), body.U8(t[0x29]), body.U8(t[0x2A] & 3), body.U32(Field<uint32_t>(t, 0));
        body.U16(Field<uint16_t>(t, 0x1C)), body.I16((int16_t)game::radar::EnexIndex(Field<void*>(t, 0x20)));
        ++n;
    }
    w.U8(n);
    w.Raw(body.Buffer().data(), body.Buffer().size());
    if (!force && w.Buffer() == g_lastContacts && NowMs() - g_contactsMs < 5000) return;  // a newcomer gets them within 5 s
    g_lastContacts = w.Buffer(), g_contactsMs = NowMs();
    net::Net().Send(proto::CH_RELIABLE, w);
}

// ---- timers and counters: their variables by the PC's offsets (the partner writes the values there); one of ours the
// PC has not goes out of the block
void SendOnscreen(bool force) {
    if (!g_onscreen) return;
    uint8_t block[kOnscreenSize];
    memcpy(block, g_onscreen, kOnscreenSize);
    bool any = block[0x38] != 0;  // the clock enabled
    for (int i = 0; i < 4; ++i) any |= block[0x40 + i * 0x44 + 0x3E] != 0;
    int32_t values[9] = {};
    auto put = [&](uint8_t* at, int32_t& value) {  // false: no such variable on the PC
        uint32_t off;
        memcpy(&off, at, 4);
        if (!off) return true;
        auto it = g_toPc.find((uint16_t)off);
        if (off >= (uint32_t)*g_mainSize || it == g_toPc.end()) return false;
        value = At(off);
        uint32_t pc = it->second;
        memcpy(at, &pc, 4);
        return true;
    };
    if (!put(block, values[0])) memset(block, 0, 0x40), values[0] = 0;
    for (int i = 0; i < 4; ++i) {
        uint8_t* c = block + 0x40 + i * 0x44;
        if (!put(c, values[1 + i * 2]) || !put(c + 4, values[2 + i * 2])) memset(c, 0, 0x44), values[1 + i * 2] = values[2 + i * 2] = 0;
    }
    Writer w(proto::G_ONSCREEN);
    w.Bytes(block, kOnscreenSize);
    for (int32_t v : values) w.I32(v);
    w.Str(MissionTable(), 8);
    if (!force && !any && w.Buffer() == g_lastOnscreen) return;  // nothing shown and nothing changed
    g_lastOnscreen = w.Buffer();
    // nothing shown any more goes once, so reliably
    net::Net().Send(any ? proto::CH_STATE : proto::CH_RELIABLE, w);
}

// ---- our story's variables for the PC's partners: theirs by the PC's offsets, the mission flag's left out
void SendVars() {
    Writer w(proto::G_HOST_VARS);
    w.U8(VARS_VALUES);
    Writer body;  // no message id: its fields go after the count
    uint16_t n = 0;
    uint32_t sum = 0;
    for (size_t i = 0; i < game::kVarMapCount; ++i) {
        uint16_t pc = game::kVarMap[i][0], ph = game::kVarMap[i][1];
        if ((int32_t)ph == *g_missionFlag) continue;
        int32_t v = At(ph);
        body.U16(pc), body.I32(v);
        sum = sum * 31 + (uint32_t)v;
        ++n;
    }
    w.U16(n);
    w.Raw(body.Buffer().data(), body.Buffer().size());
    net::Net().Send(proto::CH_BULK, w);
    g_varsSum = sum;
    LOGI("Our story's %u variables to the partners", n);
    SendCity(true);
}
uint32_t VarsSum() {
    uint32_t sum = 0;
    for (size_t i = 0; i < game::kVarMapCount; ++i)
        if ((int32_t)game::kVarMap[i][1] != *g_missionFlag) sum = sum * 31 + (uint32_t)At(game::kVarMap[i][1]);
    return sum;
}

// the partners away from our player come to it (the PC's start now: they are named)
void BringPartners() {
    auto& s = net::Net();
    void* me = FindPlayerPed(-1);
    if (!me) return;
    CVector p = Pos(me);
    int8_t area = game::PlayerArea(me);
    std::vector<uint8_t> away;
    for (auto& [id, peer] : s.Peers()) {
        if (id == s.MyId()) continue;
        int h = players::HandleOf(id);
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        if (!ped || Field<int8_t>(ped, kArea) != area || Dist(Pos(ped), p) > 30.0f) away.push_back(id);
    }
    if (away.empty()) return;
    Writer w(proto::G_CUTSCENE);
    w.U8(CS_FOLLOW);
    w.Str("", 32);
    w.I32(area);
    w.Vec({p.x, p.y, p.z});
    w.Vec({p.x, p.y, p.z});
    w.I8(area);
    w.F32(Field<float>(me, kRotation));
    w.U8((uint8_t)away.size());
    for (uint8_t id : away) w.U8(id);
    s.Send(proto::CH_RELIABLE, w);
    LOGI("Our mission starts: %zu partners away from it brought over", away.size());
}

void SendFollow(const Moved& m) {
    void* me = FindPlayerPed(-1);
    CVector p = Pos(me);
    Writer w(proto::G_CUTSCENE);
    w.U8(CS_FOLLOW);
    w.Str("", 32);
    w.I32(game::PlayerArea(me));
    w.Vec({p.x, p.y, p.z});
    w.Vec({m.from.x, m.from.y, m.from.z});
    w.I8(m.fromArea);
    w.F32(Field<float>(me, kRotation));
    w.U8(0);  // to everyone
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI("The mission moved us %.0f m (area %d to %d): the partners come along", Dist(p, m.from), m.fromArea, game::PlayerArea(me));
}

void TakeBaseline() {  // the blips there now are not the mission's or the job's
    g_m.baseline.clear();
    for (int i = 0; g_traces && i < kTraces; ++i) {
        const uint8_t* t = g_traces + i * kTraceSize;
        if (t[0x29] & 2) g_m.baseline.insert(((uint32_t)Field<uint16_t>(t, 0x14) << 8) | (uint32_t)i);
    }
}

void ForgetSent() {
    g_sentBlips.clear();
    g_lastOnscreen.clear(), g_lastMarkedMsg.clear(), g_lastAreasMsg.clear();
}

// ---- the map: the parts a story mission brings in or takes out (REQUEST_IPL, REMOVE_IPL, REMOVE_IPL_DISCREETLY: the
// commands' calls of CIplStore, ProcessCommands1900To1999; CIplStore::Load makes them too, out of the scripts) by name,
// the objects it hides and the buildings it swaps (CTheScripts::AddToInvisibilitySwapArray from SET_VISIBILITY_OF_
// CLOSEST_OBJECT_OF_TYPE, AddToBuildingSwapArray from SWAP_NEAREST_BUILDING_MODEL: called by those commands alone) as the
// command again at the thing's own place. The PC's host sends them so (G_IPL, G_MAP_EDIT); SET_USES_COLLISION_OF_CLOSEST_
// OBJECT_OF_TYPE leaves no call to follow and is not sent. A newcomer gets the state of every part by name first (op 3).
enum : uint8_t { IPL_IN = 0, IPL_OUT = 1, IPL_OUT_FAR = 2, IPL_STATE = 3 };
struct MapEdit {
    uint16_t op;
    CVector at;
    int32_t a, b;
};
std::vector<MapEdit> g_mapEdits;                          // this mission's, for a newcomer
std::vector<std::pair<uint8_t, std::string>> g_iplEdits;  // this mission's, for a newcomer
uint32_t g_restarts = 0;

void SendMapEdit(const MapEdit& e) {
    Writer w(proto::G_MAP_EDIT);
    w.U16(e.op);
    w.Vec({e.at.x, e.at.y, e.at.z});
    w.F32(5.0f);  // the thing's own place: the nearest of its model there
    w.I32(e.a);
    w.I32(e.b);
    net::Net().Send(proto::CH_RELIABLE, w);
}

void SendIpl(uint8_t op, const std::string& name) {
    Writer w(proto::G_IPL);
    w.U8(op);
    w.Str(name, 32);
    net::Net().Send(proto::CH_RELIABLE, w);
}

void SendIplState() {
    std::vector<std::pair<std::string, bool>> parts;
    for (int slot = 1; slot < game::ipl::Count(); ++slot)
        if (const uint8_t* def = game::ipl::Def(slot); def && !game::ipl::Name(slot).empty())
            parts.push_back({game::ipl::Name(slot), game::ipl::Held(def)});
    if (parts.empty()) return;
    Writer w(proto::G_IPL);
    w.U8(IPL_STATE);
    w.U16((uint16_t)parts.size());
    for (auto& [name, in] : parts) w.Str(name, 18), w.U8(in);
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGD("The map parts' state by name sent (%zu parts)", parts.size());
}

void NoteIpl(uint8_t op, int slot) {
    if (!Replicating() || !InMissionScript()) return;
    std::string name = game::ipl::Name(slot);
    if (name.empty()) return;
    g_iplEdits.push_back({op, name});
    SendIpl(op, name);
    LOGI("The mission's map part %s %s: sent", name.c_str(), op == IPL_IN ? "comes in" : "goes");
}
void (*o_iplIn)(int) = nullptr;
void (*o_iplOut)(int) = nullptr;
void (*o_iplOutFar)(int) = nullptr;
void HookIplIn(int slot) {
    o_iplIn(slot);
    NoteIpl(IPL_IN, slot);
}
void HookIplOut(int slot) {
    o_iplOut(slot);
    NoteIpl(IPL_OUT, slot);
}
void HookIplOutFar(int slot) {
    o_iplOutFar(slot);
    NoteIpl(IPL_OUT_FAR, slot);
}

CVector PlaceOf(void* e) {  // the matrix's position, or the placement's of one with none (a building)
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}

void NoteMapEdit(uint16_t op, void* e, int32_t a, int32_t b) {
    if (!e || !Replicating() || !InMissionScript()) return;
    MapEdit m{op, PlaceOf(e), a, b};
    // the same thing at the same spot again replaces the older (the gate shut again)
    for (auto it = g_mapEdits.begin(); it != g_mapEdits.end();)
        it = it->op == op && it->a == a && Dist(it->at, m.at) < 1.0f ? g_mapEdits.erase(it) : std::next(it);
    g_mapEdits.push_back(m);
    SendMapEdit(m);
    LOGI("The mission's map edit %04X at %.1f,%.1f (model %d, %d) goes to the partners", op, m.at.x, m.at.y, a, b);
}
void (*o_hide)(void*, bool) = nullptr;
void HookHide(void* entity, bool visible) {
    o_hide(entity, visible);
    if (entity) NoteMapEdit(0x0363, entity, Field<int16_t>(entity, 0x32), visible ? 1 : 0);  // CEntity's model +0x32
}
void (*o_swap)(void*, int, int) = nullptr;
void HookSwap(void* building, int from, int to) {
    o_swap(building, from, to);
    NoteMapEdit(0x03B6, building, from, to);
}

// ---- what the mission puts on our player (G_MISSION_LOOK, as the PC's SendMissionLook): CClothes::RebuildPlayer from
// BUILD_PLAYER_MODEL (ProcessCommands1800To1899, through the PLT; the cheats, the game logic and the loads call it too,
// out of the scripts), its keys against those at the mission's start (CPed::m_pPlayerData +0x540, its CPedClothesDesc
// +0x08: 10 model keys, 18 texture keys). The partners take theirs back at the mission's end.
constexpr int kClothesKeys = 28;
uint32_t g_lookBase[kClothesKeys];
bool g_lookBaseSet = false;
const uint32_t* OurClothes() {
    void* me = FindPlayerPed(-1);
    void* data = me ? Field<void*>(me, 0x540) : nullptr;
    return data ? Field<const uint32_t*>(data, 0x08) : nullptr;
}
void SendMissionLook() {
    const uint32_t* now = OurClothes();
    if (!now || !g_lookBaseSet) return;
    std::vector<std::pair<uint8_t, uint32_t>> changed;
    for (int i = 0; i < kClothesKeys; ++i)
        if (now[i] != g_lookBase[i]) changed.push_back({(uint8_t)i, now[i]});
    Writer w(proto::G_MISSION_LOOK);
    w.U8((uint8_t)changed.size());
    for (auto [i, key] : changed) w.U8(i), w.U32(key);
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI("The mission's clothes: %zu keys changed, sent", changed.size());
}
void (*o_rebuild)(void*, bool) = nullptr;
void HookRebuild(void* player, bool keepBody) {
    o_rebuild(player, keepBody);
    if (player == FindPlayerPed(-1) && Replicating() && InMissionScript()) SendMissionLook();
}

// The story's missions mainv1.scm names otherwise than main.scm (their code lined up, 98-99.7% alike, 23.11.2026): the
// others know a mission by the PC's name of its script (the PC's per-mission rules: "drugs4"'s car for the partners)
const char* PcName(const std::string& ours) {
    static const char* const kNames[][2] = {
        {"sweet5", "hoods5"}, {"crash3", "drugs3"}, {"smoke1", "twar7"},  {"smoke4", "drugs1"},  {"strap1", "music1"},
        {"strap2", "music2"}, {"strap3", "music3"}, {"la1fin1", "drugs4"}, {"garag2", "decon"},  {"scrash1", "scrash3"},
        {"farlie5", "driv6"}, {"wuzi4", "wuzi5"},  {"vcrash2", "vcr2"},
    };
    for (auto& n : kNames)
        if (!strcasecmp(ours.c_str(), n[0])) return n[1];
    return ours.c_str();
}

void MissionStarted(void* script) {
    g_m = {};
    g_mapEdits.clear();
    g_iplEdits.clear();
    if (const uint32_t* keys = OurClothes()) memcpy(g_lookBase, keys, sizeof g_lookBase), g_lookBaseSet = true;
    g_m.active = true;
    TakeBaseline();
    TakeObjectBaseline();  // the objects of an earlier mission still there stay announced, as the PC's
    g_m.moneyAtStart = Money();
    if (g_lastPassed) g_m.passedBefore.assign(g_lastPassed, strnlen(g_lastPassed, 8));
    g_sentBlips.clear();
    g_areas.clear();
    g_lastOnscreen.clear(), g_lastMarkedMsg.clear(), g_lastAreasMsg.clear(), g_lastPolicy.clear();
    g_scriptBlack = false;
    g_moved = {};
    g_m.name = NameOf(script);
    Writer w(proto::G_MISSION_START);
    w.Str(PcName(g_m.name), 16);
    net::Net().Send(proto::CH_RELIABLE, w);
    BringPartners();
    LOGI("Our story mission started (%s): it goes to the partners", g_m.name.c_str());
}

void MissionEnded() {
    auto& s = net::Net();
    Writer bw(proto::G_BLIP);
    bw.U8(BLIP_CLEAR);
    s.Send(proto::CH_RELIABLE, bw);
    std::string passed = g_lastPassed ? std::string(g_lastPassed, strnlen(g_lastPassed, 8)) : std::string();
    Writer end(proto::G_MISSION_END);
    if (passed != g_m.passedBefore) end.Str(passed, 8);  // passed: the partners' stats name it too (the PC's)
    s.Send(proto::CH_RELIABLE, end);
    // a failed attempt pays the partner nothing: the money our player picked up in it was no reward (the PC's)
    if (int32_t earned = Money() - g_m.moneyAtStart; earned > 0 && (g_m.passed || passed != g_m.passedBefore)) {
        Writer rw(proto::G_MISSION_REWARD);
        rw.I32(earned);
        s.Send(proto::CH_RELIABLE, rw);
    }
    g_m.active = false;
    SendScreen(false, false);
    SendOnscreen(true);  // the timers gone
    SendMarked(true);
    g_sentBlips.clear();
    g_areas.clear();
    LetAllGo();  // its objects stay followed till they are gone (G_OBJ_REMOVE): the mission's end leaves some, as the PC's
    g_mapEdits.clear();  // its gates and buildings stay as it left them, in both games
    g_iplEdits.clear();
    g_lookBaseSet = false;
    g_varsAt = NowMs() + kVarsAfterMissionMs;  // its progress
    LOGI("Our story mission ended (%s)%s", g_m.name.c_str(), g_m.passed ? ": passed" : "");
}

void Hook(const char* symbol, void* hook, void** original) {
    if (!game::Hook(symbol, hook, original)) LOGW("The phone as the host: %s is not followed", symbol);
}

}  // namespace

bool SharedCutscene() { return g_cutscene; }

namespace {
// CHud::SetHelpMessage (PRINT_HELP and the rest; the PC's HookHelp): a story mission's help is about its player's own
// doing ("press ... to pick the box up" by our crate, the noise): the partners' games show their own; our side job's with
// others in it, a minigame's (it tells all how to play) and one during a scene on the engine (part of what the partners
// watch: the barber's tips after the haircut) go to them.
void HookHelp(const char* key, Text t, bool quick, bool permanent, bool brief, uint32_t extra) {
    if (!Replicating() || (hostMinigame && hostMinigame()) || g_scene)
        SendText(TXT_HELP, t, 0, 0, nullptr, (quick ? 1 : 0) | (permanent ? 2 : 0) | (brief ? 4 : 0));
    o_help(key, t, quick, permanent, brief, extra);
}
}  // namespace

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetVehicle = Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetObject = Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    CutsceneTimeMs = Fn<uint32_t (*)()>("_ZN12CCutsceneMgr29GetCutsceneTimeInMillesecondsEv");
    FindPlayerWanted = Fn<void* (*)(int)>("_Z16FindPlayerWantedi");
    ObjectDamage = Fn<decltype(ObjectDamage)>("_ZN7CObject12ObjectDamageEfP7CVectorS1_P7CEntity11eWeaponType");
    FindActiveTask = Fn<void* (*)(void*, int)>("_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    TaskNew = Fn<void* (*)(size_t)>("_ZN5CTasknwEm");
    game::Hook("_ZN8CVehicle19CanVehicleBeDamagedEP7CEntity11eWeaponTypePh", (void*)H_canBeDamaged, (void**)&o_canBeDamaged);
    GoPickUpTask = Fn<void (*)(void*, void*, int)>("_ZN26CTaskComplexGoPickUpEntityC1EP7CEntity12AssocGroupId");
    PutDownTask = Fn<void (*)(void*)>("_ZN24CTaskSimplePutDownEntityC1Ev");
    ScriptEvent = Fn<void (*)(void*, int, void*, bool)>("_ZN19CEventScriptCommandC1EiP5CTaskb");
    ScriptEventGone = Fn<void (*)(void*)>("_ZN19CEventScriptCommandD1Ev");
    AddEvent = Fn<void* (*)(void*, void*, bool)>("_ZN11CEventGroup3AddER6CEventb");
    SetIsStatic = Fn<void (*)(void*, bool)>("_ZN7CObject11SetIsStaticEb");
    GetVehicleRef = Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    UpdateRwMatrix = Fn<void (*)(void*)>("_ZN7CEntity14UpdateRwMatrixEv");
    UpdateRwFrame = Fn<void (*)(void*)>("_ZN7CEntity13UpdateRwFrameEv");
    WorldRemove = Fn<void (*)(void*)>("_ZN6CWorld6RemoveEP7CEntity");
    WorldAdd = Fn<void (*)(void*)>("_ZN6CWorld3AddEP7CEntity");
    g_space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_mainSize = (const int32_t*)game::Addr("_ZN11CTheScripts14MainScriptSizeE");
    g_active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    g_missionFlag = (const int32_t*)game::Addr("_ZN11CTheScripts14OnAMissionFlagE");
    g_traces = (const uint8_t*)game::Addr("_ZN6CRadar13ms_RadarTraceE");
    g_onscreen = (const uint8_t*)game::Addr("_ZN12CUserDisplay10OnscnTimerE");
    g_csRunning = (const bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    g_csPlayStatus = (const int32_t*)game::Addr("_ZN12CCutsceneMgr21ms_cutscenePlayStatusE");
    g_csLoadStatus = (const int32_t*)game::Addr("_ZN12CCutsceneMgr21ms_cutsceneLoadStatusE");
    g_lastPassed = (const char*)game::Addr("_ZN6CStats21LastMissionPassedNameE");
    g_scriptCheckpoints = (const uint8_t*)game::Addr("_ZN11CTheScripts21ScriptCheckpointArrayE");
    g_scriptSpheres = (const uint8_t*)game::Addr("_ZN11CTheScripts17ScriptSphereArrayE");
    g_maxWanted = (const int32_t*)game::Addr("_ZN7CWanted18MaximumWantedLevelE");
    g_noMilitary = (const uint8_t*)game::Addr("_ZN10CCullZones22bMilitaryZonesDisabledE");
    g_pedDensity = (const float*)game::Addr("_ZN11CPopulation20PedDensityMultiplierE");
    g_carDensity = (const float*)game::Addr("_ZN8CCarCtrl20CarDensityMultiplierE");
    if (!FindPlayerPed || !GetPed || !GetVehicle || !GetObject || !g_space || !g_mainSize || !g_active || !g_missionFlag) {
        LOGE("The phone as the host: the game's scripts were not found, its story stays its own");
        return;
    }
    for (size_t i = 0; i < game::kVarMapCount; ++i) g_toPc[game::kVarMap[i][1]] = game::kVarMap[i][0];
    net::Net().SetHandler(proto::G_OBJ_DAMAGE, HandleObjectDamage);
    net::Net().SetHandler(proto::G_PHOTO, HandlePhoto);
    g_scriptsCounted = game::Hook("_ZN11CTheScripts7ProcessEv", (void*)H_scriptsProcess, (void**)&o_scriptsProcess);
    Hook("_ZN9CMessages10AddMessageEPKcPsjtb", (void*)HookMsg, (void**)&o_msg);
    Hook("_ZN9CMessages15AddMessageJumpQEPKcPsjtb", (void*)HookMsgQ, (void**)&o_msgQ);
    Hook("_ZN9CMessages20AddMessageWithNumberEPKcPsjtiiiiiib", (void*)HookMsgNum, (void**)&o_msgNum);
    Hook("_ZN9CMessages25AddMessageJumpQWithNumberEPsjtiiiiiib", (void*)HookMsgQNum, (void**)&o_msgQNum);
    Hook("_ZN9CMessages13AddBigMessageEPsjt", (void*)HookBig, (void**)&o_big);
    Hook("_ZN9CMessages14AddBigMessageQEPsjt", (void*)HookBigQ, (void**)&o_bigQ);
    Hook("_ZN9CMessages23AddBigMessageWithNumberEPsjtiiiiii", (void*)HookBigNum, (void**)&o_bigNum);
    Hook("_ZN9CMessages13ClearMessagesEh", (void*)HookClear, (void**)&o_clear);
    Hook("_ZN9CMessages22ClearSmallMessagesOnlyEv", (void*)HookClearSmall, (void**)&o_clearSmall);
    Hook("_ZN4CHud14SetHelpMessageEPKcPsbbbj", (void*)HookHelp, (void**)&o_help);
    Hook("_ZN7CCamera4FadeEfs", (void*)HookFade, (void**)&o_fade);
    Hook("_ZN7CCamera15SetWideScreenOnEv", (void*)HookWideOn, (void**)&o_wideOn);
    Hook("_ZN7CCamera16SetWideScreenOffEv", (void*)HookWideOff, (void**)&o_wideOff);
    Hook("_ZN12CCutsceneMgr16LoadCutsceneDataEPKc", (void*)HookLoadCutscene, (void**)&o_loadCutscene);
    Hook("_ZN12CCutsceneMgr13StartCutsceneEv", (void*)HookStartCutscene, (void**)&o_startCutscene);
    Hook("_ZN11CTheScripts22HighlightImportantAreaEyfffff", (void*)HookHighlight, (void**)&o_highlight);
    g_theCamera = (const uint8_t*)game::Addr("TheCamera");
    g_drawFov = (const float*)game::Addr("_ZN5CDraw7ms_fFOVE");
    g_currArea = (const int32_t*)game::Addr("_ZN5CGame8currAreaE");
    Hook("_ZN9CIplStore19RequestIplAndIgnoreEi", (void*)HookIplIn, (void**)&o_iplIn);
    Hook("_ZN9CIplStore18RemoveIplAndIgnoreEi", (void*)HookIplOut, (void**)&o_iplOut);
    Hook("_ZN9CIplStore20RemoveIplWhenFarAwayEi", (void*)HookIplOutFar, (void**)&o_iplOutFar);
    Hook("_ZN11CTheScripts26AddToInvisibilitySwapArrayEP7CEntityb", (void*)HookHide, (void**)&o_hide);
    Hook("_ZN8CClothes13RebuildPlayerEP10CPlayerPedb", (void*)HookRebuild, (void**)&o_rebuild);
    Hook("_ZN11CTheScripts22AddToBuildingSwapArrayEP9CBuildingii", (void*)HookSwap, (void**)&o_swap);
    Hook("_ZN10C3dMarkers14PlaceMarkerSetEytR7CVectorfhhhhtfs", (void*)HookMarkerSet, (void**)&o_markerSet);
    Hook("_ZN8CCoronas14RegisterCoronaEyP7CEntityhhhhRK7CVectorffhhhhhfbfbfbb", (void*)HookCorona, (void**)&o_corona);
    Hook("_ZN4CPed10GiveWeaponE11eWeaponTypejb", (void*)HookGiveWeapon, (void**)&o_giveWeapon);
    Hook("_ZN4CPed12ClearWeaponsEv", (void*)HookClearWeapons, (void**)&o_clearWeapons);
    Hook("_ZN4CPed11ClearWeaponE11eWeaponType", (void*)HookClearWeapon, (void**)&o_clearWeapon);
    Hook("_ZN12CAudioEngine19PreloadMissionAudioEhi", (void*)HookPreload, (void**)&o_preload);
    Hook("_ZN12CAudioEngine22PlayLoadedMissionAudioEh", (void*)HookPlay, (void**)&o_play);
    Hook("_ZN12CAudioEngine17ClearMissionAudioEh", (void*)HookClearAudio, (void**)&o_clearAudio);
    Hook("_ZN12CAudioEngine23SetMissionAudioPositionEhR7CVector", (void*)HookAudioAt, (void**)&o_audioAt);
    Hook("_ZN12CAudioEngine23AttachMissionAudioToPedEhP4CPed", (void*)HookAudioOnPed, (void**)&o_audioOnPed);
    Hook("_ZN12CAudioEngine26AttachMissionAudioToObjectEhP7CObject", (void*)HookAudioOnObject, (void**)&o_audioOnObject);
    Hook("_ZN12CAudioEngine28AttachMissionAudioToPhysicalEhP9CPhysical", (void*)HookAudioOnPhysical, (void**)&o_audioOnPhysical);
    Hook("_ZN6CWorld26ClearExcitingStuffFromAreaERK7CVectorfh", (void*)HookClearArea, (void**)&o_clearArea);
    life::Install();
}

void Update() {
    auto& s = net::Net();
    life::Update();
    // nobody to tell (the last partner left): forgotten unsaid, a newcomer gets the mission as it runs then
    if (g_m.active && !Hosting()) g_m = {};
    if (!s.Online()) g_owning = g_courier = false, g_weaponChanges.clear();
    if (!g_space || !s.Online() || !FindPlayerPed(-1)) return;
    SendWeapons();
    // Big Smoke's courier outside missions: the blips there before it are not its own
    bool courier = Hosting() && !OnMission() && (Thread("bcesar2") || Thread("bcesar3"));
    if (courier != g_courier) {
        g_courier = courier;
        g_sentBlips.clear();
        if (courier) {
            TakeBaseline();
            g_bagModel = game::UsedObjectModel("CM_BOX");
            LOGI("Big Smoke's courier runs: its lines, marks and bags go to the partners");
        } else {
            Writer w(proto::G_BLIP);
            w.U8(BLIP_CLEAR);
            s.Send(proto::CH_RELIABLE, w);
            for (auto it = g_objs.begin(); it != g_objs.end();) {  // its bags: no mission's end takes their copies
                if (it->second.model != g_bagModel) {
                    ++it;
                    continue;
                }
                Writer rw(proto::G_OBJ_REMOVE);
                rw.U16(it->first), rw.U8(REMOVE_GONE), rw.U8(0);
                s.Send(proto::CH_RELIABLE, rw);
                it = g_objs.erase(it);
            }
        }
    }
    if (g_restarts != game::overlay::Restarts()) {  // our world loaded anew: the partners get its parts of the map
        g_restarts = game::overlay::Restarts();
        g_worldFrame = g_scriptFrames;
        if (Hosting()) SendIplState();
    }
    uint64_t now = NowMs();
    void* me = FindPlayerPed(-1);
    if (!me) g_worldFrame = g_scriptFrames;  // the menu
    void* mission = Hosting() ? StoryMission() : nullptr;
    if (mission && !g_m.active) MissionStarted(mission);
    else if (!mission && g_m.active) MissionEnded();
    bool owning = sideOwning && sideOwning() && Partners();
    if (owning != g_owning) {
        g_owning = owning;
        if (owning && !g_m.active) TakeBaseline();
        if (!owning) {  // its marks go with it; who joined is told its end by side-jobs (SIDE_END)
            Writer w(proto::G_BLIP);
            w.U8(BLIP_CLEAR);
            s.Send(proto::CH_RELIABLE, w);
            g_areas.clear();
            SendOnscreen(true);
            SendMarked(true);
        }
        ForgetSent();
    }
    // START_CUTSCENE only sets the play status 1; CCutsceneMgr::Update_overlay raises ms_running at it a frame later
    // (SetupCutsceneToStart) and counts it on to 4 and 0. Till then the cutscene is starting, not over: the end went
    // right after the start, the PC partner's scene ended with it, and its camera went out as a scene on the engine (23.11)
    bool starting = g_cutscene && g_csPlayStatus && *g_csPlayStatus >= 1 && *g_csPlayStatus <= 4 && now - g_cutsceneStartMs < 3000;
    bool cs = (g_csRunning && *g_csRunning) || starting;
    if (g_cutscene && !cs) {
        g_cutscene = false;
        g_cutsceneEndMs = now;
        if (g_m.active) SendCutscene(CS_END, "", 0);
    }
    if (g_m.active) {
        // moved by the mission: a jump behind its fade or a cutscene (a door's jump is the game's own, unfaded by a script)
        CVector p = Pos(me);
        int8_t area = game::PlayerArea(me);
        if (g_hasLast && (Dist(p, g_lastPos) > 30.0f || area != g_lastArea) && (g_scriptBlack || cs || now - g_cutsceneEndMs < 3000) &&
            !g_moved.pending)
            g_moved = {true, g_lastPos, g_lastArea};
        g_lastPos = p, g_lastArea = area, g_hasLast = true;
        // Parked in a frozen vehicle out of the world (ZERO4's RC part: a BMX in the air of area 10): the partner sent there
        // fell into the bay with 4 stars (the PC's 31.10). It waits until the mission puts CJ back on the street
        // (CPhysical's bDontApplySpeed, 0x2000 of +0x64, set by FREEZE_CAR_POSITION alone).
        void* car = (Field<uint8_t>(me, 0x585) & 1) ? Field<void*>(me, 0x708) : nullptr;  // bInVehicle, m_pVehicle
        bool frozenCar = car && (Field<uint32_t>(car, 0x64) & 0x2000);
        // Nor while the credits roll: CJ hangs frozen 45 m over the street, then over the map. After them he is by his house.
        if (g_moved.pending && !cs && !g_scriptBlack && !frozenCar && !g_m.credits) {
            g_moved.pending = false;
            SendFollow(g_moved);
        }
        SendScreen(true, true);
    } else {
        g_hasLast = false;
        // never during a mission of ours (a side job's too): its state mid-way; nor before our scripts ran a while in
        // this world: a new game's loading screen sent the script file's zeros, and the minigame's number $707 there (0,
        // not MAIN's -1) started the PC partner's first arcade game, which kept it out of the host's cutscenes (23.11)
        bool quiet = Hosting() && !OwnMission() && (!g_scriptsCounted || g_scriptFrames - g_worldFrame >= kVarsAfterFrames);
        if (quiet && g_varsAt && now >= g_varsAt) g_varsAt = 0, SendVars();
        if (Hosting() && now - g_cityCheckMs >= 1000) g_cityCheckMs = now, SendCity(false);
        if (quiet && now - g_varsCheckMs >= kVarsCheckMs) {  // a save loaded, a side job's progress: when they change
            g_varsCheckMs = now;
            if (VarsSum() != g_varsSum) SendVars();
        }
    }
    if ((g_m.active || g_owning) && now - g_scanMs >= 250) {
        g_scanMs = now;
        ScanBlips(false);
        SendOnscreen(false);
        SendMarked(false);
        SendAreas(now);
        if (g_m.active) SendPolicy(false);
    } else if (g_courier && now - g_scanMs >= 250) {  // the courier shows no timers, markers or areas: its blips alone
        g_scanMs = now;
        ScanBlips(false);
    }
    if (g_m.active || g_courier || !g_objs.empty()) ScanObjects();
    if (Hosting()) HostMagnets();
    SceneUpdate();
    if (Hosting() && now - g_contactsMs >= 1000) SendContacts(false);
}

// The world goes (our save loaded, a new game): our story mission and its cutscene end for the partners now, as the PC's
// OnGameShutdown has it. No reward: the money and the last passed mission of the loaded save are no mission's, and the
// end found in the next world's first frame paid the partners the difference. What was kept of the old world's objects,
// threads and blips is forgotten untouched (their pointers and handles are the next world's things'): the partners' copies
// of our objects go with our G_RESYNC.
void OnWorldGone() {
    auto& s = net::Net();
    if (Hosting() && g_m.active) {
        if (g_cutscene) SendCutscene(CS_END, "", 0);
        Writer w(proto::G_BLIP);
        w.U8(BLIP_CLEAR);
        s.Send(proto::CH_RELIABLE, w);
        s.Send(proto::CH_RELIABLE, Writer(proto::G_MISSION_END));
        LOGI("Our story mission (%s): over with its world", g_m.name.c_str());
    }
    g_m = {};
    g_cutscene = g_hasLast = false;
    g_objs.clear();
    g_objBaseline.clear();
    g_theirMagnets.clear();
    g_missionThreads.clear();
    g_sentBlips.clear();
    g_areas.clear();
    g_lastAreasMsg.clear(), g_lastMarkedMsg.clear(), g_lastOnscreen.clear(), g_lastContacts.clear();
    g_mapEdits.clear();
    g_iplEdits.clear();
    g_lookBaseSet = false;
    if (Hosting()) g_varsAt = NowMs() + kVarsAfterMissionMs;  // the loaded world's story to the PC partners
    life::OnWorldGone();
}

void Clear() {
    life::Clear();
    g_missionThreads.clear();
    g_m = {};
    g_owning = g_courier = false;
    g_scene = false;
    LetAllGo();
    for (auto& [id, mh] : g_theirMagnets) TakeDownMagnet(mh);
    g_theirMagnets.clear();
    g_objs.clear();
    g_sentBlips.clear();
    g_areas.clear();
    g_lastAreasMsg.clear(), g_lastMarkedMsg.clear(), g_lastOnscreen.clear(), g_lastContacts.clear();
    g_scriptBlack = g_cutscene = g_hasLast = false;
    g_moved = {};
    g_varsAt = 0, g_varsSum = 0;
    g_sentScreen = 0xFF;
    g_citySent = -1;
    g_cityCheckMs = 0;
}

void OnPeerJoin(uint8_t) {
    if (!net::Net().IsHost()) return;
    g_varsAt = NowMs() + kVarsAfterJoinMs;
    g_contactsMs = 0;  // our start points at once
    SendIplState();  // before this mission's own edits below
    if (g_courier) ScanBlips(true);
    if (!g_m.active) return;
    for (const MapEdit& e : g_mapEdits) SendMapEdit(e);
    for (auto& [op, name] : g_iplEdits) SendIpl(op, name);
    SendMissionLook();  // a newcomer wears what the mission put on ours
    Writer w(proto::G_MISSION_START);  // what runs now: a newcomer has seen none of it
    w.Str(PcName(g_m.name), 16);
    net::Net().Send(proto::CH_RELIABLE, w);
    ScanBlips(true);
    SendMarked(true);
    SendPolicy(true);
    SendScreen(true, false);
    ResendScene();
}

void ResendAll() { ForgetSent(); }

bool OwnsObject(void* object) {
    for (auto& [id, no] : g_objs)
        if (object && no.obj == object) return true;
    return false;
}

void HoldFrom(uint8_t from, uint8_t op, uint16_t id, Reader& rest) {
    if (net::Net().IsHost() && FindPlayerPed && FindPlayerPed(-1)) PartnerHold(from, op, id, rest);
}

bool PartnerHolds(void* object, CVector* at) {
    for (auto& [id, no] : g_objs) {
        if (!object || no.obj != object || no.heldBy == 0xFF || GetObject(no.handle) != object) continue;
        void* ped = HolderOf(no);
        if (ped && at) *at = Pos(ped);
        return ped != nullptr;
    }
    return false;
}

void OnPeerLeave(uint8_t id) {
    for (auto& [oid, no] : g_objs) {
        if (no.heldBy == id) ReleaseHeld(no, nullptr, nullptr);  // it falls where its carrier left it
        if (no.magnetBy == id) ReleaseMagnet(no, nullptr, nullptr);
    }
    if (auto it = g_theirMagnets.find(id); it != g_theirMagnets.end()) {
        if (FindPlayerPed && FindPlayerPed(-1)) TakeDownMagnet(it->second);
        g_theirMagnets.erase(it);
    }
}


void AnnounceScm(int handle) {
    void* o = GetObject ? GetObject(handle) : nullptr;
    // only one there before our mission (its own the scan announces): a twin of another of its own near it would be taken
    if (o && Replicating() && g_objBaseline.count(handle) && !Announced(o)) Announce(handle, o, true);
}

void AnnounceCrane(int handle) {
    void* o = GetObject ? GetObject(handle) : nullptr;
    // our story mission's own (made since its start: ScanObjects announces it as such) is not taken for a twin
    if (!o || !Hosting() || Announced(o) || (g_m.active && !g_objBaseline.count(handle) && Field<uint8_t>(o, kObjectType) == 2)) return;
    Announce(handle, o, true);
}

uint16_t ObjectId(void* object) {
    for (auto& [id, no] : g_objs)
        if (object && no.obj == object && GetObject && GetObject(no.handle) == object) return id;
    return 0;
}

void OnPeerResync(uint8_t) {  // its game started over: our objects again (its copies of the old ones are gone)
    if (!Hosting() || !FindPlayerPed(-1)) return;
    SendCity(true);
    for (auto& [id, no] : g_objs)
        if (GetObject(no.handle) == no.obj) SendObject(proto::G_OBJ_CREATE, id, no);
    ResendScene();
}

void CameraTaken() { g_scriptCam = Replicating(); }

void Credits(bool on) {
    if (!Replicating()) return;
    g_m.credits = on;
    Writer w(proto::G_SCENE_CAM);
    w.U8(SCENE_CREDITS);
    w.U8(on ? 1 : 0);
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI(on ? "The credits roll: the partners' too" : "The credits are over");
}

bool MissionSending() { return Sending(); }
bool MissionThread(void* script) { return Hosting() && ThreadOfMission(script); }
void NoteMissionThread() {
    void* s = g_active ? *g_active : nullptr;  // the new thread heads the list
    if (!s) return;
    const uint8_t* base = Field<const uint8_t*>(s, 0x18);
    for (auto& t : g_missionThreads)
        if (t.first == s) return void(t.second = base);  // a slot of the pool used again: one line each
    g_missionThreads.push_back({s, base});
}

// PLAY_MISSION_PASSED_TUNE of our mission (host-rules): the passed mission's jingle played here alone, the partners saw
// the text in silence (the PC's)
void MissionTune(uint16_t tune) { SendText(TXT_TUNE, nullptr, 0, tune, nullptr, 0); }

// "Are You Going To San Fierro?" clears the wanted level every frame while the weed burns, "The Da Nang Thang" sets the
// stars every frame: once a second each, or a reliable message a frame (the PC's 18.11 and 04.11)
void MissionWanted(bool clear, uint8_t stars) {
    if (!g_m.active || !Hosting()) return;
    static uint64_t clearMs = 0, starsMs = 0;
    static uint8_t lastStars = 0xFF;
    uint64_t now = NowMs();
    if (clear) {
        if (now - clearMs < 1000) return;
        clearMs = now;
    } else {
        if (stars == lastStars && now - starsMs < 1000) return;
        lastStars = stars, starsMs = now;
    }
    SendPolicy(true, clear, stars);
}

void* OurStoryMission() { return Hosting() && g_m.active ? StoryMission() : nullptr; }

void VarsAsked() {
    if (net::Net().IsHost() && !g_m.active) g_varsAt = NowMs() + 500;  // during our mission: at its end anyway
}

}  // namespace coop::storysender

#include "features/mission-wait/MissionWait.h"

#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Radar.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Dialogs.h"
#include "shared/ui/Ui.h"

namespace coop::missionwait {

bool (*hostOnMission)() = nullptr;
bool (*sideThread)(const char* name) = nullptr;
bool (*sideJoined)() = nullptr;

namespace {

using game::CVector;
using game::Field;
namespace radar = game::radar;

enum : uint8_t { PW_AT = 1 };
constexpr int kFlags1 = 0x585, kHealth = 0x6AC, kArea = 0x4B, kMatrix = 0x18;  // CPed: bInVehicle bit 0 of 0x585
constexpr int kIntelligence = 0x538;  // CPed::m_pIntelligence
struct Area {
    float x1 = 0, y1 = 0, x2 = 0, y2 = 0, z = 0;
};
bool g_hostWaits = false, g_hostWaitsGoal = false;
Area g_area{};
uint8_t g_atSent = 0;
uint64_t g_sentMs = 0;
CVector g_sentAt{};

void* (*FindPlayerPed)(int) = nullptr;
bool (*OnOwnMission)() = nullptr;                                          // CTheScripts::IsPlayerOnAMission
void (*Highlight)(uint64_t, float, float, float, float, float) = nullptr;  // CTheScripts::HighlightImportantArea

bool Finite(const Area& a) {
    return std::isfinite(a.x1) && std::isfinite(a.y1) && std::isfinite(a.x2) && std::isfinite(a.y2) && std::isfinite(a.z);
}

// ---- the phone hosting (the PC's PartnersAtMarker, SendWait, StartNow): our story mission's trigger waits until every
// partner stands in the same start point; the button "start now" brings the ones away over (CS_FOLLOW to them alone)
enum : uint8_t { CS_FOLLOW = 7 };
std::vector<uint8_t> g_waitFor, g_waitAway;
uint64_t g_waitMs = 0, g_goUntil = 0;
Area g_waitArea{}, g_goArea{}, g_goalArea{};  // the start point waited at, "start now"'s, the mission's marker
bool g_waitSent = false;
constexpr int kRotation = 0x6C4;

bool InArea(const Area& a, const CVector& p, float pad) {
    return p.x >= a.x1 - pad && p.x <= a.x2 + pad && p.y >= a.y1 - pad && p.y <= a.y2 + pad && std::fabs(p.z - a.z) < 3.0f;
}

// The phone hosting, a partner standing in a start point first (the PC's PartnerCalling): its call, till it leaves
struct PartnerAt {
    uint8_t flags = 0;
    Area marker{};
    int8_t area = 0;
    uint64_t ms = 0;  // when it said so last
};
std::map<uint8_t, PartnerAt> g_partnersAt;
std::set<uint8_t> g_callDeclined;  // no to these partners' calls, each till it leaves its point
uint8_t g_callAsked = 0xFF;        // the question about this partner's call waits or shows

void Handle(uint8_t from, Reader& r) {
    auto& s = net::Net();
    if (s.IsHost()) {  // a partner's: where it stands (on foot in a start point of ours: it calls us)
        PartnerAt p;
        p.flags = r.U8();
        p.marker.x1 = r.F32(), p.marker.y1 = r.F32(), p.marker.x2 = r.F32(), p.marker.y2 = r.F32(), p.marker.z = r.F32();
        p.area = r.I8();
        if (!r.Ok() || from == s.MyId() || !Finite(p.marker)) return;
        p.ms = NowMs();
        if (!(p.flags & PW_AT)) g_callDeclined.erase(from);
        g_partnersAt[from] = p;
        return;
    }
    bool on = r.U8() != 0;
    Area a;
    if (on) a.x1 = r.F32(), a.y1 = r.F32(), a.x2 = r.F32(), a.y2 = r.F32(), a.z = r.F32();
    bool goal = r.U8() == 1;  // at a marker of its mission, not at a mission's start
    if (!r.Ok() || from != s.HostId() || !Finite(a)) return;
    if (goal) {
        if (on != g_hostWaitsGoal) LOGI(on ? "The host waits at its mission's marker" : "The host does not wait at its mission's marker any more");
        g_hostWaitsGoal = on;
        return;
    }
    if (on != g_hostWaits) LOGI(on ? "The host waits at a mission marker" : "The host does not wait at the marker any more");
    g_hostWaits = on;
    g_area = a;
}

CVector PosOf(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}

// on foot in one of the host's start points (ours dressed as the host's or added, game::radar: a contact point shown;
// our own story's are hidden beside a host), no mission here or at the host's
bool AtStartPoint(void* me, Area& out) {
    if ((Field<uint8_t>(me, kFlags1) & 1) || Field<float>(me, kHealth) <= 0.0f || (OnOwnMission && OnOwnMission()) ||
        (hostOnMission && hostOnMission()))
        return false;
    if (sideJoined && sideJoined()) return false;  // in another's side activity (by RS Haul's marker in joint trucking, 01.12)
    CVector p = PosOf(me);
    for (int i = 0; i < radar::kTraces; ++i) {
        const uint8_t* t = radar::At(i);
        if (!radar::InUse(t) || radar::Type(t) != radar::TYPE_CONTACT || !(t[radar::KIND] & 3)) continue;
        uint8_t sprite = t[radar::SPRITE];
        if (sprite == 31 || sprite == 32 || sprite == 35 || sprite == 54) continue;  // properties, save disks, gyms
        const CVector& c = Field<CVector>(t, radar::POS);
        if (std::hypot(c.x - p.x, c.y - p.y) < 2.5f && std::fabs(c.z - p.z) < 3.0f) {
            out = {c.x - 1.5f, c.y - 1.5f, c.x + 1.5f, c.y + 1.5f, c.z};
            return true;
        }
    }
    return false;
}

// our start point within 2 m (the PC's ContactMarkerAt): the radar's story contact points, which the trigger only checks
bool ContactAt(const CVector& p, Area& out) {
    for (int i = 0; i < radar::kTraces; ++i) {
        const uint8_t* t = radar::At(i);
        if (!radar::InUse(t) || radar::Type(t) != radar::TYPE_CONTACT || !(t[radar::KIND] & 3)) continue;
        uint8_t sprite = t[radar::SPRITE];
        if (sprite == 31 || sprite == 32 || sprite == 35 || sprite == 54) continue;  // properties, save disks, gyms
        const CVector& c = Field<CVector>(t, radar::POS);
        if (std::hypot(c.x - p.x, c.y - p.y) < 2.0f && std::fabs(c.z - p.z) < 3.0f) {
            out = {c.x - 1.5f, c.y - 1.5f, c.x + 1.5f, c.y + 1.5f, c.z};
            return true;
        }
    }
    return false;
}

// in a trigger: the start point we stand in holds every partner as well. Without one (a phone call, a story event) the
// mission starts as usual; a partner whose game sends nothing (paused, loading) cannot come and is not waited for.
bool PartnersAtMarker(void* host) {
    Area marker;
    if (!ContactAt(PosOf(host), marker)) return true;
    auto& s = net::Net();
    std::vector<uint8_t> waitFor, away;
    float pad = 0.5f + 0.5f * (float)s.Peers().size();  // two can not stand on one spot, four still less
    for (auto& [id, peer] : s.Peers()) {
        float x, y, z;
        int8_t area;
        int mode;
        if (id == s.MyId() || !players::StateOf(id, x, y, z, area, mode)) continue;
        if (area != 0 || !InArea(marker, CVector{x, y, z}, pad)) waitFor.push_back(id), away.push_back(id);
    }
    bool go = NowMs() < g_goUntil && InArea(g_goArea, PosOf(host), 1.0f);  // "start now" here a moment ago
    if (waitFor.empty() || go) return true;
    g_waitMs = NowMs();
    g_waitArea = marker;
    g_waitFor = std::move(waitFor), g_waitAway = std::move(away);
    return false;
}

bool (*o_canStart)(void*) = nullptr;
bool HookCanStart(void* player) {
    bool ok = o_canStart(player);
    auto& s = net::Net();
    void* script = game::CurrentScript();
    if (!ok || !s.Online() || !s.IsHost() || !script || !player) return ok;
    if (sideThread && sideThread((const char*)script + 0x10)) return ok;  // a gym, a school: no mission of the story
    static uint8_t* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    static int32_t* mainSize = (int32_t*)game::Addr("_ZN11CTheScripts14MainScriptSizeE");
    uint8_t* ip = Field<uint8_t*>(script, 0x20);
    if (!space || !mainSize || ip < space || ip >= space + *mainSize) return ok;  // not main.scm's: its own business
    return PartnersAtMarker(player);
}

// A thread of main.scm's main part, where the story's mission triggers run (the PC's StoryThread): not a mission (0x12C)
// nor an external script (0x117), its command in the main part; with the command outside the script space altogether
// (a guess: something that moved it) by the thread itself, one of the game's own (CTheScripts::ScriptsArray, 96 of 0x130:
// the symbol's size). CTheScripts::ScriptSpace is 339000 bytes here (its symbol's size).
constexpr uint32_t kScriptSpaceSize = 339000, kThreadSize = 0x130;
bool StoryThread(void* script) {
    if (Field<uint8_t>(script, 0x12C) || Field<uint8_t>(script, 0x117)) return false;  // a mission, an external script
    static uint8_t* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    static int32_t* mainSize = (int32_t*)game::Addr("_ZN11CTheScripts14MainScriptSizeE");
    static uint8_t* threads = (uint8_t*)game::Addr("_ZN11CTheScripts12ScriptsArrayE");
    if (!space || !mainSize) return false;
    uint8_t* ip = Field<uint8_t*>(script, 0x20);
    if (ip >= space && ip < space + kScriptSpaceSize) return ip < space + *mainSize;
    return threads && (uint8_t*)script >= threads && (uint8_t*)script < threads + 96 * kThreadSize;
}

void SendWait(bool waiting, bool goal = false) {
    Writer w(proto::G_MISSION_WAIT);
    w.U8(waiting ? 1 : 0);
    const Area& a = goal ? g_goalArea : g_waitArea;
    if (waiting)
        for (float f : {a.x1, a.y1, a.x2, a.y2, a.z}) w.F32(f);
    w.U8(goal ? 1 : 0);  // 1: at a marker of the mission itself
    net::Net().Send(proto::CH_RELIABLE, w);
}

// ---- as the host, at a marker of our mission itself (the PC's ObjectiveAnswer): the partner should not arrive after
// what happened there
constexpr float kGoalNear = 30.0f, kGoalFar = 300.0f;
constexpr uint64_t kGoalMaxMs = 45000;
struct GoalWait {
    CVector at{};
    uint64_t since = 0, seenMs = 0, heldMs = 0;
    bool skipped = false;
    std::vector<uint8_t> who;
} g_goal;
bool g_goalSent = false;
int (*GetPedRef)(void*) = nullptr;
const uint32_t* g_clock = nullptr;  // CUserDisplay::OnscnTimer: its clock's variable, 0 for none

// a partner who waits for us in a start point outdoors, or 0xFF: none while we are busy (our mission, a cutscene, the
// game's control, dead), wait at a start point ourselves or stand in one (our trigger has it)
uint8_t PartnerCalling(void* me) {
    static auto* cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    static auto getPad = game::Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
    void* pad = getPad ? getPad(0) : nullptr;
    if (!me || (OnOwnMission && OnOwnMission()) || (cutscene && *cutscene) || Field<float>(me, kHealth) <= 0.0f ||
        (pad && Field<uint16_t>(pad, 0x110)) || NowMs() - g_waitMs < 1500)  // CPad::DisablePlayerControls
        return 0xFF;
    Area mine;
    if (ContactAt(PosOf(me), mine)) return 0xFF;
    auto& s = net::Net();
    for (auto& [id, at] : g_partnersAt)
        if (at.flags == PW_AT && at.area == 0 && !g_callDeclined.count(id) && NowMs() - at.ms < 2500 && s.Peers().count(id))
            return id;
    return 0xFF;
}

// yes to the call: into the point beside the partner (its middle, or 0.9 m past it from a partner standing there), on
// foot, facing it: our trigger starts the mission (the PC's GoToPartnerMarker)
void GoToPartnerMarker(void* me, uint8_t id) {
    const PartnerAt& at = g_partnersAt[id];
    CVector c{(at.marker.x1 + at.marker.x2) * 0.5f, (at.marker.y1 + at.marker.y2) * 0.5f, at.marker.z};
    float x, y, z;
    int8_t area;
    int mode;
    CVector partner = players::StateOf(id, x, y, z, area, mode) ? CVector{x, y, z} : CVector{c.x, c.y, c.z + 1.0f};
    float dx = c.x - partner.x, dy = c.y - partner.y, d = std::hypot(dx, dy);
    CVector to = c;
    if (d < 0.9f) {
        to.x = c.x + (d > 0.05f ? dx / d : 1.0f) * 0.9f;
        to.y = c.y + (d > 0.05f ? dy / d : 0.0f) * 0.9f;
    }
    to.z = partner.z;
    int h = GetPedRef(me);
    if ((Field<uint8_t>(me, kFlags1) & 1) && Field<void*>(me, 0x708))
        game::Cmd(0x0362).I(h).F(to.x).F(to.y).F(to.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    game::Cmd(0x04BB).I(0).Run();                               // SET_AREA_VISIBLE
    game::Cmd(0x0860).I(h).I(0).Run();                          // SET_CHAR_AREA_VISIBLE
    game::Cmd(0x00A1).I(h).F(to.x).F(to.y).F(to.z - 1.0f).Run();  // SET_CHAR_COORDINATES
    game::Cmd(0x0173).I(h).F(std::atan2(to.x - partner.x, partner.y - to.y) * 57.29578f).Run();  // SET_CHAR_HEADING
    radar::LightArea(0, to.x, to.y);
    LOGI("Went over to %s's mission start point at %.1f,%.1f", net::Net().PeerName(id).c_str(), c.x, c.y);
}

// the call as a question (the PC's line with Y and N): yes goes there, no is kept till the partner leaves its point;
// the question goes by itself once the call is over
void AskAboutCall(void* me) {
    uint8_t id = PartnerCalling(me);
    if (id == 0xFF || g_callAsked != 0xFF || !ui::DialogsAvailable() || !GetPedRef) return;
    g_callAsked = id;
    LOGI("%s calls us to a mission start point", net::Net().PeerName(id).c_str());
    ui::AskYesNo(Format(TR("%s ждёт вас у маркера миссии", "%s is waiting for you at the mission marker"),
                        net::Net().PeerName(id).c_str()),
                 "", TR("Переместиться", "Teleport"), TR("Нет", "No"),
                 [id](bool yes) {
                     g_callAsked = 0xFF;
                     void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
                     if (!yes) g_callDeclined.insert(id);
                     else if (net::Net().Online() && net::Net().IsHost() && PartnerCalling(me) == id) GoToPartnerMarker(me, id);
                 },
                 [id] {
                     void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
                     bool calls = net::Net().Online() && net::Net().IsHost() && PartnerCalling(me) == id;
                     if (!calls) g_callAsked = 0xFF;
                     return calls;
                 });
}

void SendAt(void* me) {
    Area a;
    bool at = AtStartPoint(me, a);
    uint8_t flags = at ? PW_AT : 0;
    CVector c{(a.x1 + a.x2) * 0.5f, (a.y1 + a.y2) * 0.5f, a.z};
    bool other = at && std::hypot(c.x - g_sentAt.x, c.y - g_sentAt.y) > 1.0f;
    if (flags == g_atSent && !other && (!flags || NowMs() - g_sentMs < 1000)) return;  // a change at once, the same every second
    if (at && (g_atSent != PW_AT || other)) LOGI("At a mission start point (%.1f,%.1f): the host is called", c.x, c.y);
    g_atSent = flags, g_sentMs = NowMs(), g_sentAt = c;
    Writer w(proto::G_MISSION_WAIT);
    w.U8(flags);
    for (float f : {a.x1, a.y1, a.x2, a.y2, a.z}) w.F32(f);
    w.I8(Field<int8_t>(me, kArea));
    net::Net().Send(proto::CH_RELIABLE, w);
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    g_clock = (const uint32_t*)game::Addr("_ZN12CUserDisplay10OnscnTimerE");
    OnOwnMission = game::Fn<bool (*)()>("_ZN11CTheScripts18IsPlayerOnAMissionEv");
    Highlight = game::Fn<decltype(Highlight)>("_ZN11CTheScripts22HighlightImportantAreaEyfffff");
    if (!FindPlayerPed) return;
    net::Net().SetHandler(proto::G_MISSION_WAIT, Handle);
    game::Hook("_ZN10CPlayerPed21CanPlayerStartMissionEv", (void*)HookCanStart, (void**)&o_canStart);
}

// CAN_PLAYER_START_MISSION (03EE) of a story trigger, decided by the command, whose thread is known there (the PC's
// StartOfOwnStory, 09.12). HookCanStart takes the thread from the script hook (game::CurrentScript) and its command's
// place in the script space, and on the PC in one partner's game that check did not hold: his own game started the story
// mission every time he stood in a start point (08.12, three times of three). Another plugin running the scripts past
// the hook or a moved script space were the guesses there; the log here tells both. The host: the game's own no stays
// its own, as does a yes with every partner at the marker, the rest waits for them. A partner: the host's game starts the
// story, never its own.
bool OwnStoryStart(void* script) {
    auto& s = net::Net();
    if (!script || !s.Online() || (sideThread && sideThread((const char*)script + 0x10)) || !StoryThread(script)) return false;
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me) return false;
    std::string name((const char*)script + 0x10, strnlen((const char*)script + 0x10, 8));
    static bool hookTold = false, spaceTold = false;
    if (game::CurrentScript() != script && !hookTold) {
        hookTold = true;
        LOGW("Start point: thread %s runs past the mod's script hook: its trigger is decided by the command", name.c_str());
    }
    static uint8_t* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    if (uint8_t* ip = Field<uint8_t*>(script, 0x20); !spaceTold && space && (ip < space || ip >= space + kScriptSpaceSize)) {
        spaceTold = true;
        LOGW("Start point: thread %s runs at %p, outside the game's script space", name.c_str(), (void*)ip);
    }
    if (s.IsHost()) {
        if (!o_canStart || !o_canStart(me) || PartnersAtMarker(me)) return false;  // the handler asks the game as ever
    } else {
        static std::string toldName;
        static uint64_t toldMs = 0;
        if (name != toldName || NowMs() - toldMs > 60000) {
            toldName = name, toldMs = NowMs();
            LOGI("Start point: our own trigger (%s) does not start the mission, the host's game does", name.c_str());
        }
    }
    return true;
}

int ObjectiveAnswer(uint16_t op, const int32_t* p) {
    bool d3 = op >= 0x00FE && op <= 0x0103, d2 = op >= 0x00EC && op <= 0x00F1;
    auto& s = net::Net();
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if ((!d2 && !d3) || !s.Online() || !s.IsHost() || !me || !GetPedRef || p[0] != GetPedRef(me) || !p[d3 ? 7 : 5] ||
        (g_clock && *g_clock))
        return -1;
    const auto* f = (const float*)p;
    CVector at{f[1], f[2], d3 ? f[3] : 0.0f};
    void* car = (Field<uint8_t>(me, kFlags1) & 1) ? Field<void*>(me, 0x708) : nullptr;
    CVector pos = PosOf(car ? car : me);
    if (std::fabs(pos.x - at.x) >= f[d3 ? 4 : 3] || std::fabs(pos.y - at.y) >= f[d3 ? 5 : 4] || (d3 && std::fabs(pos.z - at.z) >= f[6]))
        return -1;  // not there: the game's own answer
    // A swimmer cannot stand and wait: under water his breath is shorter than the wait. "Amphibious Assault" shows the next
    // checkpoint of its tunnel only once he has passed a marker there (the PC's #208).
    static auto swimTask = game::Fn<void* (*)(const void*)>("_ZNK16CPedIntelligence11GetTaskSwimEv");
    void* mind = Field<void*>(me, kIntelligence);
    if (mind && swimTask && swimTask(mind)) return -1;
    std::vector<uint8_t> coming;
    int8_t mine = game::PlayerArea(me);
    for (auto& [id, peer] : s.Peers()) {
        float x, y, z;
        int8_t area;
        int mode;
        // one in another interior is not on its way (a shop above the marker held the host, the PC's 18.11 audit)
        if (id == s.MyId() || !players::StateOf(id, x, y, z, area, mode) || players::Dead(id) || area != mine) continue;
        float dist = std::hypot(x - at.x, y - at.y);
        if (dist > kGoalNear && dist < kGoalFar) coming.push_back(id);
    }
    uint64_t now = NowMs();
    float moved = std::sqrt((g_goal.at.x - at.x) * (g_goal.at.x - at.x) + (g_goal.at.y - at.y) * (g_goal.at.y - at.y) +
                            (g_goal.at.z - at.z) * (g_goal.at.z - at.z));
    if (moved > 1.0f || now - g_goal.seenMs > 3000) g_goal = GoalWait{at, now, now, 0, false, {}};  // another one
    g_goal.seenMs = now;
    g_goal.who = coming;
    if (coming.empty() || g_goal.skipped || now - g_goal.since > kGoalMaxMs) return -1;
    if (!g_goal.heldMs) LOGI("At the mission's marker %.0f,%.0f: waiting for the partners", at.x, at.y);
    g_goal.heldMs = now;
    g_goalArea = {at.x - f[d3 ? 4 : 3], at.y - f[d3 ? 5 : 4], at.x + f[d3 ? 4 : 3], at.y + f[d3 ? 5 : 4], at.z};
    return 0;  // not there yet
}

bool CanSkipGoal() { return net::Net().Online() && net::Net().IsHost() && g_goalSent && !g_goal.skipped; }

void SkipGoal() {
    if (!CanSkipGoal()) return;
    g_goal.skipped = true;
    g_goal.heldMs = 0;
    LOGI("The mission's marker: the host does not wait");
}

bool CanStartNow() { return net::Net().Online() && net::Net().IsHost() && g_waitSent && !g_waitAway.empty(); }

void StartNow() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!CanStartNow() || !me || !InArea(g_waitArea, PosOf(me), 0.5f)) return;
    // long enough for one brought over to get there (the PC's 30 s)
    g_goArea = g_waitArea, g_goUntil = NowMs() + 30000;
    CVector p = PosOf(me);
    int8_t area = game::PlayerArea(me);
    Writer w(proto::G_CUTSCENE);
    w.U8(CS_FOLLOW);
    w.Str("", 32);
    w.I32(area);
    w.Vec({p.x, p.y, p.z});
    w.Vec({p.x, p.y, p.z});
    w.I8(area);
    w.F32(Field<float>(me, kRotation));
    w.U8((uint8_t)g_waitAway.size());
    for (uint8_t id : g_waitAway) w.U8(id);
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI("Mission start point: started now, %zu partners brought over", g_waitAway.size());
}

void OnPeerJoin() {
    if (g_waitSent) SendWait(true);  // sent only on a change: one new here has not seen it
    if (g_goalSent) SendWait(true, true);
}

void Update() {
    auto& s = net::Net();
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (s.Online() && s.IsHost() && me) {  // the partners' screens show where we wait
        bool waiting = NowMs() - g_waitMs < 1500 && !(OnOwnMission && OnOwnMission());
        if (waiting != g_waitSent) {
            g_waitSent = waiting;
            float x = (g_waitArea.x1 + g_waitArea.x2) * 0.5f, y = (g_waitArea.y1 + g_waitArea.y2) * 0.5f;
            LOGI(waiting ? "Mission start point at %.1f,%.1f: waiting for the partners" : "Mission start point at %.1f,%.1f: not waiting any more", x, y);
            SendWait(waiting);
        }
        // the same at a marker of the mission itself
        bool goalWaiting = g_goal.heldMs && NowMs() - g_goal.heldMs < 1000;
        if (goalWaiting != g_goalSent) {
            g_goalSent = goalWaiting;
            if (!goalWaiting) LOGI("The mission's marker: not waiting any more");
            SendWait(goalWaiting, true);
        }
        AskAboutCall(me);
        return;
    }
    if (!s.Online() || s.IsHost() || !me) return;
    if (g_hostWaits && Highlight) Highlight(0x40000001u, g_area.x1, g_area.y1, g_area.x2, g_area.y2, g_area.z);
    SendAt(me);
}

void Draw() {
    auto& s = net::Net();
    if (s.Online() && s.IsHost() && (g_waitSent || g_goalSent)) {  // ours: whom we wait for
        std::string names;
        for (uint8_t id : g_waitSent ? g_waitFor : g_goal.who)
            if (s.Peers().count(id)) names += (names.empty() ? "" : ", ") + s.PeerName(id);
        std::string line;
        if (g_waitSent) {
            line = names.empty() ? std::string(TR("Ждём напарников", "Waiting for your partners"))
                                 : Format(TR("Ждём %s", "Waiting for %s"), names.c_str());
            if (!g_waitAway.empty()) line += TR(". Чтобы начать сразу, нажмите кнопку справа",
                                                ". To start now, press the button on the right");
        } else {
            line = names.empty() ? std::string(TR("Ждём напарников у цели", "Waiting for your partners at the objective"))
                                 : Format(TR("Ждём %s у цели", "Waiting for %s at the objective"), names.c_str());
            line += TR(". Чтобы не ждать, нажмите кнопку справа", ". To stop waiting, press the button on the right");
        }
        float W = ui::ScreenW(), H = ui::ScreenH(), size = ui::Within(line, 0.032f, W * 0.6f), lh = ui::LineHeight(size);
        float w = ui::TextWidth(line, size) + lh, y = H * 0.18f;
        ui::Rect(W * 0.5f - w * 0.5f, y - lh * 0.3f, W * 0.5f + w * 0.5f, y + lh * 1.2f, 0xB0000000);
        ui::Reserve(W * 0.5f - w * 0.5f, y - lh * 0.3f, W * 0.5f + w * 0.5f, y + lh * 1.2f);
        ui::Text(W * 0.5f, y, line, size, 0xFFFFFFFF, ui::CENTER);
        return;
    }
    if (!s.Online() || s.IsHost()) return;
    std::string host = s.PeerName(s.HostId()), line;
    if (g_hostWaits) line = Format(TR("%s ждёт вас у маркера миссии", "%s is waiting for you at the mission marker"), host.c_str());
    else if (g_hostWaitsGoal) line = Format(TR("%s ждёт вас у цели", "%s is waiting for you at the objective"), host.c_str());
    else if (g_atSent == PW_AT) line = Format(TR("Ждём %s у маркера миссии", "Waiting for %s at the mission marker"), host.c_str());
    if (line.empty()) return;
    float W = ui::ScreenW(), H = ui::ScreenH(), size = 0.032f, lh = ui::LineHeight(size);
    float w = ui::TextWidth(line, size) + lh, y = H * 0.18f;
    ui::Rect(W * 0.5f - w * 0.5f, y - lh * 0.3f, W * 0.5f + w * 0.5f, y + lh * 1.2f, 0xB0000000);
    ui::Reserve(W * 0.5f - w * 0.5f, y - lh * 0.3f, W * 0.5f + w * 0.5f, y + lh * 1.2f);
    ui::Text(W * 0.5f, y, line, size, 0xFFFFFFFF, ui::CENTER);
}

void Clear() {
    g_partnersAt.clear();
    g_callDeclined.clear();
    g_callAsked = 0xFF;  // a question still up is over with the session (its check says so)
    g_goal = GoalWait{};
    g_goalSent = false;
    g_waitFor.clear(), g_waitAway.clear();
    g_waitMs = g_goUntil = 0;
    g_waitSent = false;
    g_hostWaits = g_hostWaitsGoal = false;
    g_atSent = 0;
    g_sentMs = 0;
}

}  // namespace coop::missionwait

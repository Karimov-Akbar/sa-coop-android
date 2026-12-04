#include "features/gang-wars/GangWars.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/game/Game.h"
#include "shared/game/Gxt.h"
#include "shared/game/Overlay.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Ui.h"
#include "shared/ui/chat/Chat.h"

namespace coop::gangwars {

bool (*hostOnMission)() = nullptr;

namespace {

using game::CVector;
using game::Field;

enum : uint8_t { WAR_ALLOWED = 1, WAR_STORY = 2, WAR_MISSION = 4, WAR_DEFENCE = 8 };  // G_GANG_WAR's flags, host only
enum : uint8_t { TURF_START = 1, TURF_ZONE = 2, TURF_END = 3, TURF_STOP = 4 };  // G_TURF_WAR
enum : uint8_t { TURF_WON = 0, TURF_LEFT = 1 };
constexpr uint32_t kSystem = 0xFFC8C8C8;
constexpr int kMatrix = 0x18, kZoneInfoSize = 0x11, kZones = 380;

void* (*FindPlayerPed)(int) = nullptr;
void* (*FindPlayerWanted)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
uint8_t* g_warsActive = nullptr;         // CGangWars::bGangWarsActive
const int32_t* g_state = nullptr;        // CGangWars::State: an offensive war fought
const int32_t* g_state2 = nullptr;       // CGangWars::State2: a defence
uint8_t* const* g_zoneFought = nullptr;  // CGangWars::pZoneInfoToFightOver
uint8_t* const* g_navFought = nullptr;   // CGangWars::pZoneToFightOver (a navigation zone, 0x20 bytes each)
const int32_t* g_gang = nullptr;         // CGangWars::Gang1: the gang fought
float* g_provocation = nullptr;          // CGangWars::Provocation
const uint8_t* g_navZones = nullptr;     // CTheZones::NavigationZoneArray
void (*EndWar)(bool) = nullptr;          // CGangWars::EndGangWar
void (*FillColours)(bool) = nullptr;     // CTheZones::FillZonesWithGangColours: what every war's end does
const uint8_t* g_infos = nullptr;        // CTheZones::ZoneInfoArray
const int32_t* g_missionFlag = nullptr;
const uint8_t* g_space = nullptr;

std::map<uint8_t, uint64_t> g_otherWars;  // each other player whose war is fought, until then
uint8_t g_hostWarFlags = WAR_ALLOWED;     // partner: what the host's world allows
struct ZoneBytes {
    uint8_t b[16];
    bool operator==(const ZoneBytes& o) const { return !memcmp(b, o.b, 16); }
};
struct TurfWar {  // host: a war a partner fights, held for its zone; partner: our own
    uint8_t owner = 0xFF;
    int zone = -1;
    ZoneBytes sent{};
};
TurfWar g_partnerWar, g_ownWar;
bool g_hostWarShown = false;
bool g_sentWar = false;
uint8_t g_sentFlags = 0xFF;
uint64_t g_sentMs = 0;

ZoneBytes ReadZone(int zone) {
    ZoneBytes z;
    memcpy(z.b, g_infos + zone * kZoneInfoSize, 16);
    return z;
}
void WriteZone(int zone, const ZoneBytes& z) { memcpy((uint8_t*)g_infos + zone * kZoneInfoSize, z.b, 16); }

// The district's name as the map shows it (the PC's ZoneName): the navigation zone of that zone info
// (CTheZones::GetZoneInfo of this build: CZone 0x20 bytes, its zone info's index +0x1C, the text key +8 as the PC's), its
// game text; empty for none
std::string ZoneName(int zone) {
    static auto* total = (const uint16_t*)game::Addr("_ZN9CTheZones28TotalNumberOfNavigationZonesE");
    if (!g_navZones || !total || zone < 0) return std::string();
    for (int i = 0, n = std::min<int>(*total, kZones); i < n; ++i) {
        const uint8_t* z = g_navZones + (size_t)i * 0x20;
        if (*(const uint16_t*)(z + 0x1C) != zone) continue;
        char label[9] = {};
        memcpy(label, z + 8, 8);
        if (!label[0]) return std::string();
        const int16_t* text = game::GxtByKey(label, "");
        return text ? ui::FromGame(text, ui::RussianFont()) : std::string();
    }
    return std::string();
}

void SendTurf(uint8_t op, int zone, const ZoneBytes* bytes = nullptr, int nav = -1, int gang = 0, int result = -1) {
    Writer w(proto::G_TURF_WAR);
    w.U8(op);
    w.U16((uint16_t)zone);
    if (op == TURF_START) w.U16((uint16_t)nav), w.U8((uint8_t)gang);
    if (op == TURF_ZONE && bytes) w.Raw(bytes->b, 16);
    if (op == TURF_END) w.U8((uint8_t)result);
    net::Net().Send(proto::CH_RELIABLE, w);
}

CVector Pos(void* e) {
    auto* m = Field<uint8_t*>(e, kMatrix);
    return m ? *(CVector*)(m + 0x30) : CVector{};
}
bool Fought() { return (g_state && *g_state) || (g_state2 && *g_state2); }

bool OtherWarHere() {
    void* me = FindPlayerPed(-1);
    if (!me) return false;
    CVector p = Pos(me);
    for (auto& [id, until] : g_otherWars) {
        int h = NowMs() < until ? players::HandleOf(id) : -1;
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        if (ped && std::hypot(Pos(ped).x - p.x, Pos(ped).y - p.y) < 300.0f) return true;
    }
    return false;
}

// CWanted::ReportCrimeNow: none of our crimes counts beside another player's war (the engine's own rule for its wars)
void (*o_report)(void*, int, const CVector&, bool) = nullptr;
void HookReport(void* wanted, int crime, const CVector& at, bool policeDontCare) {
    if (net::Net().Online() && FindPlayerWanted && wanted == FindPlayerWanted(-1) && OtherWarHere()) return;
    o_report(wanted, crime, at, policeDontCare);
}

bool OtherWarOn() {
    for (auto& [id, until] : g_otherWars)
        if (NowMs() < until) return true;
    return false;
}
bool HostWithin(float range) {
    auto& s = net::Net();
    int h = players::HandleOf(s.HostId());
    void* host = h >= 0 ? GetPed(h) : nullptr;
    void* me = FindPlayerPed(-1);
    return host && me && std::hypot(Pos(host).x - Pos(me).x, Pos(host).y - Pos(me).y) < range;
}
int ZoneIndex() {
    const uint8_t* info = g_zoneFought ? *g_zoneFought : nullptr;
    return info && info >= g_infos && info < g_infos + kZones * kZoneInfoSize ? (int)((info - g_infos) / kZoneInfoSize) : -1;
}

// CGangWars::StartOffensiveGangWar, from the provocation: the host's own unless a partner's is fought; the partner's own
// when the host is not near, on no story mission and with no war of the host's going on
void (*o_offensive)() = nullptr;
void HookOffensive() {
    auto& s = net::Net();
    if (!s.Online()) return o_offensive();
    if (s.IsHost()) {
        if (g_partnerWar.owner == 0xFF) return o_offensive();
        if (g_provocation) *g_provocation = 0.0f;  // one war at a time: the partner's is fought
        return;
    }
    if (!(g_hostWarFlags & WAR_ALLOWED) || (g_hostWarFlags & (WAR_STORY | WAR_MISSION)) || OtherWarOn() || HostWithin(100.0f) ||
        (hostOnMission && hostOnMission())) {
        if (g_provocation) *g_provocation = 0.0f;  // what the engine does where no war can start
        return;
    }
    o_offensive();
    int zone = ZoneIndex();
    if (!g_state || !*g_state || zone < 0) return;  // not a district to fight for
    g_ownWar = {};
    g_ownWar.owner = s.MyId(), g_ownWar.zone = zone, g_ownWar.sent = ReadZone(zone);
    const uint8_t* nav = g_navFought ? *g_navFought : nullptr;
    int navIndex = nav && g_navZones && nav >= g_navZones && nav < g_navZones + kZones * 0x20 ? (int)((nav - g_navZones) / 0x20) : 0;
    SendTurf(TURF_START, zone, nullptr, navIndex, g_gang ? *g_gang : 0);
    LOGI("Our gang war for zone %d starts here", zone);
}
// the host's district under attack waits while the partner's war is fought
void (*o_defensive)() = nullptr;
void HookDefensive() {
    if (!net::Net().Online() || !net::Net().IsHost() || g_partnerWar.owner == 0xFF) o_defensive();
}

// what an offensive war can do to a district: Grove (gang 1) only up, the enemies only down, no more in all
bool WarChange(const ZoneBytes& was, const ZoneBytes& now) {
    int sumWas = 0, sumNow = 0;
    for (int g = 0; g < 10; ++g) {
        sumWas += was.b[g], sumNow += now.b[g];
        if (g == 1 ? now.b[g] < was.b[g] : now.b[g] > was.b[g]) return false;
    }
    return sumNow <= sumWas;
}

void EndPartnerWar(const char* why) {
    if (g_partnerWar.owner == 0xFF) return;
    LOGI("The partner's gang war for zone %d: %s", g_partnerWar.zone, why);
    g_partnerWar = {};
    if (FillColours) FillColours(false);
}

void HandleTurf(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    int zone = r.U16();
    auto& s = net::Net();
    if (!r.Ok() || from == s.MyId() || !FindPlayerPed(-1) || zone >= kZones) return;
    std::string who = s.PeerName(from);
    if (op == TURF_STOP) {  // to the partner: its war is called off
        if (s.IsHost() || from != s.HostId() || g_ownWar.zone != zone || !g_state || !*g_state || !EndWar) return;
        EndWar(true);
        LOGI("Our gang war for zone %d: called off by the host", zone);
        return;
    }
    if (!s.IsHost()) return;
    if (op == TURF_START) {
        r.U16(), r.U8();
        bool mission = g_missionFlag && g_space && *g_missionFlag > 0 && Field<int32_t>(g_space, *g_missionFlag) != 0;
        if (Fought() || !g_warsActive || !*g_warsActive || mission || g_partnerWar.owner != 0xFF) {
            SendTurf(TURF_STOP, zone);
            LOGI("%s's gang war for zone %d: not now", who.c_str(), zone);
            return;
        }
        g_partnerWar.owner = from, g_partnerWar.zone = zone, g_partnerWar.sent = ReadZone(zone);
        std::string name = ZoneName(zone);
        chat::Add(name.empty() ? Format(TR("%s начинает войну банд за район.", "%s starts a gang war for a district."), who.c_str())
                               : Format(TR("%s начинает войну банд за район %s.", "%s starts a gang war for %s."), who.c_str(), name.c_str()),
                  kSystem);
    } else if (op == TURF_ZONE) {
        ZoneBytes z;
        r.Raw(z.b, 16);
        if (!r.Ok() || from != g_partnerWar.owner || zone != g_partnerWar.zone) return;
        ZoneBytes now = ReadZone(zone);
        if (!WarChange(now, z)) return LOGW("%s's gang war for zone %d: a change it cannot make, not taken", who.c_str(), zone);
        memcpy(now.b, z.b, 14);  // the gangs and the colour; of the next the radar mode (flashing) only
        now.b[14] = (uint8_t)((now.b[14] & ~0x60) | (z.b[14] & 0x60));
        WriteZone(zone, now);
    } else if (op == TURF_END) {
        uint8_t result = r.U8();
        if (!r.Ok() || from != g_partnerWar.owner || zone != g_partnerWar.zone) return;
        std::string name = ZoneName(zone);
        if (result == TURF_WON)
            chat::Add(name.empty() ? Format(TR("%s отбивает район у врагов.", "%s takes the district from the enemy."), who.c_str())
                                   : Format(TR("%s отбивает у врагов район %s.", "%s takes %s from the enemy."), who.c_str(), name.c_str()),
                      kSystem);
        EndPartnerWar(result == TURF_WON ? "won" : "over");
    }
}

// partner: the war of its own game (its district to the host as it changes, its end)
void WatchOwnWar() {
    if (g_ownWar.owner == 0xFF) return;
    bool fought = g_state && *g_state;
    if (fought && ((hostOnMission && hostOnMission()) || !net::Net().Online()) && EndWar) {  // a story mission ends a war
        EndWar(true);
        fought = g_state && *g_state;
    }
    ZoneBytes z = ReadZone(g_ownWar.zone);
    if (!(z == g_ownWar.sent)) {
        g_ownWar.sent = z;
        SendTurf(TURF_ZONE, g_ownWar.zone, &z);
    }
    if (fought) return;
    bool won = true;
    for (int g = 0; g < 10; ++g) won = won && (g == 1 || z.b[g] == 0);
    SendTurf(TURF_END, g_ownWar.zone, nullptr, -1, 0, won ? TURF_WON : TURF_LEFT);
    LOGI("Our gang war for zone %d: %s", g_ownWar.zone, won ? "won" : "over");
    g_ownWar = {};
}

void Handle(uint8_t from, Reader& r) {
    bool fought = r.U8() != 0;
    uint8_t flags = r.U8();
    int zone = r.U16();
    auto& s = net::Net();
    if (!r.Ok() || from == s.MyId()) return;
    g_otherWars[from] = fought ? NowMs() + 6000 : 0;
    if (from != s.HostId() || s.IsHost() || !FindPlayerPed(-1)) return;
    g_hostWarFlags = flags;
    if (fought != g_hostWarShown) {
        g_hostWarShown = fought;
        std::string who = s.PeerName(from), name = zone < kZones ? ZoneName(zone) : std::string();
        if (!fought)
            chat::Add(Format(TR("Война банд у игрока %s закончилась.", "%s's gang war is over."), who.c_str()), kSystem);
        else if (flags & WAR_DEFENCE)
            chat::Add(name.empty() ? Format(TR("%s отбивает нападение банд на свой район.", "%s fights off a gang attack."), who.c_str())
                                   : Format(TR("%s отбивает нападение банд на район %s.", "%s fights off a gang attack on %s."),
                                            who.c_str(), name.c_str()),
                      kSystem);
        else
            chat::Add(name.empty() ? Format(TR("%s начинает войну банд за район.", "%s starts a gang war for a district."), who.c_str())
                                   : Format(TR("%s начинает войну банд за район %s.", "%s starts a gang war for %s."), who.c_str(),
                                            name.c_str()),
                      kSystem);
    }
    // the host's world says whether wars are on yet ("Doberman"): ours follows it, our story's variables may be older.
    // CGangWars::Save writes it: ours goes into our saves and comes back at the session's end (game::overlay)
    if (g_warsActive) {
        game::overlay::Keep(g_warsActive, 1);
        *g_warsActive = (flags & WAR_ALLOWED) ? 1 : 0;
    }
}

void Send() {
    bool war = Fought();
    auto& s = net::Net();
    uint8_t flags = 0;
    if (s.IsHost()) {
        bool mission = g_missionFlag && g_space && *g_missionFlag > 0 && Field<int32_t>(g_space, *g_missionFlag) != 0;
        flags = (g_warsActive && *g_warsActive ? WAR_ALLOWED : 0) | (mission ? WAR_MISSION : 0) |
                (war && g_state2 && *g_state2 && !(g_state && *g_state) ? WAR_DEFENCE : 0);
    }
    if (war == g_sentWar && flags == g_sentFlags && !(war && NowMs() - g_sentMs > 3000)) return;
    g_sentWar = war, g_sentFlags = flags, g_sentMs = NowMs();
    const uint8_t* info = g_zoneFought ? *g_zoneFought : nullptr;
    int zone = war && info && g_infos && info >= g_infos && info < g_infos + kZones * kZoneInfoSize ? (int)((info - g_infos) / kZoneInfoSize)
                                                                                                    : 0xFFFF;
    Writer w(proto::G_GANG_WAR);
    w.U8(war ? 1 : 0);
    w.U8(flags);
    w.U16((uint16_t)zone);
    s.Send(proto::CH_RELIABLE, w);
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    FindPlayerWanted = game::Fn<void* (*)(int)>("_Z16FindPlayerWantedi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    g_warsActive = (uint8_t*)game::Addr("_ZN9CGangWars15bGangWarsActiveE");
    g_state = (const int32_t*)game::Addr("_ZN9CGangWars5StateE");
    g_state2 = (const int32_t*)game::Addr("_ZN9CGangWars6State2E");
    g_zoneFought = (uint8_t* const*)game::Addr("_ZN9CGangWars20pZoneInfoToFightOverE");
    g_infos = (const uint8_t*)game::Addr("_ZN9CTheZones13ZoneInfoArrayE");
    g_navFought = (uint8_t* const*)game::Addr("_ZN9CGangWars16pZoneToFightOverE");
    g_gang = (const int32_t*)game::Addr("_ZN9CGangWars5Gang1E");
    g_provocation = (float*)game::Addr("_ZN9CGangWars11ProvocationE");
    g_navZones = (const uint8_t*)game::Addr("_ZN9CTheZones19NavigationZoneArrayE");
    EndWar = game::Fn<void (*)(bool)>("_ZN9CGangWars10EndGangWarEb");
    FillColours = game::Fn<void (*)(bool)>("_ZN9CTheZones24FillZonesWithGangColoursEb");
    g_missionFlag = (const int32_t*)game::Addr("_ZN11CTheScripts14OnAMissionFlagE");
    g_space = (const uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    if (!FindPlayerPed || !GetPed || !g_state) return;
    game::Hook("_ZN7CWanted14ReportCrimeNowE10eCrimeTypeRK7CVectorb", (void*)HookReport, (void**)&o_report);
    if (g_infos) {
        game::Hook("_ZN9CGangWars21StartOffensiveGangWarEv", (void*)HookOffensive, (void**)&o_offensive);
        game::Hook("_ZN9CGangWars21StartDefensiveGangWarEv", (void*)HookDefensive, (void**)&o_defensive);
        net::Net().SetHandler(proto::G_TURF_WAR, HandleTurf);
    }
    net::Net().SetHandler(proto::G_GANG_WAR, Handle);
}

void Update() {
    if (!g_state || !net::Net().Online() || !FindPlayerPed || !FindPlayerPed(-1)) return;
    Send();
    if (g_infos) WatchOwnWar();
}

// a newcomer hears of a war going on, and a host's word on what its world allows (sent on a change only)
void OnPeerJoin() { g_sentWar = false, g_sentFlags = 0xFF; }

void OnPeerLeave(uint8_t id) {
    g_otherWars.erase(id);
    // the war it fought would stay ours for good: the host would start none of its own (one at a time)
    if (net::Net().IsHost() && id == g_partnerWar.owner) EndPartnerWar("its player left");
}

void OnPeerResync(uint8_t id) {
    // its world started over (a load after our progress) and its war went with it, unsaid
    if (net::Net().IsHost() && id == g_partnerWar.owner) EndPartnerWar("its game started over");
}

// The world goes with its war (the PC's OnGameStarted); a host's world goes with a partner's war in it: called off there
void OnWorldGone() {
    g_ownWar = {};
    if (net::Net().Online() && net::Net().IsHost() && g_partnerWar.owner != 0xFF) {
        SendTurf(TURF_STOP, g_partnerWar.zone);
        g_partnerWar = {};
    }
    g_sentFlags = 0xFF;
}

void Clear() {
    g_otherWars.clear();
    g_partnerWar = {};
    g_ownWar = {};
    g_hostWarFlags = WAR_ALLOWED;
    g_hostWarShown = g_sentWar = false;
    g_sentFlags = 0xFF;
}

}  // namespace coop::gangwars

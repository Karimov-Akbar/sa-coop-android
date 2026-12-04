#include "features/side-done/SideDone.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/VarMap.h"
#include "shared/net/Session.h"

namespace coop::sidedone {

namespace {

using game::Cmd;
using game::Field;

enum Reward : uint8_t { RW_NONE, RW_PARAMEDIC, RW_VIGILANTE, RW_FIREFIGHTER, RW_BURGLARY, RW_TAXI, RW_PIMP, RW_ASSET, RW_STAMINA, RW_BLOOD_BOWL };
struct DoneFlag {
    uint16_t global;  // the PC's main.scm global (its number, as the message has it)
    Reward reward;
    bool progress, oddJob;  // PLAYER_MADE_PROGRESS 1, REGISTER_ODDJOB_MISSION_PASSED: the host's world
};
// the PC's kDoneFlags: the jobs, then Kickstart, Blood Bowl, the triathlons, the BMX and NRG-500 challenges, the Chiliad's
constexpr DoneFlag kDone[] = {
    {1487, RW_PARAMEDIC, true, true}, {1488, RW_VIGILANTE, true, true}, {1489, RW_FIREFIGHTER, true, true},
    {1490, RW_BURGLARY, false, false}, {1491, RW_TAXI, true, true},      {1492, RW_ASSET, true, true},
    {1493, RW_ASSET, true, true},      {1991, RW_PIMP, true, true},      {1992, RW_ASSET, true, true},
    {1993, RW_ASSET, true, true},      {1994, RW_ASSET, true, true},     {8240, RW_NONE, false, true},
    {8239, RW_NONE, true, true},       {1900, RW_ASSET, false, false},   {90, RW_NONE, true, true},
    {1941, RW_BLOOD_BOWL, true, true}, {1806, RW_STAMINA, false, true},  {2795, RW_NONE, true, false},
    {2796, RW_NONE, true, false},      {1801, RW_NONE, true, true},
};
constexpr uint16_t kSharedCounters[] = {8159, 8171};  // the passes of trucking and of the quarry

uint8_t* g_space = nullptr;
uint8_t* g_cheats = nullptr;  // CCheat::m_aCheatsActive (its first 92 as the PC's: the pimp's 90, the taxis' nitro 91)
void* (*FindPlayerPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
std::map<uint16_t, uint16_t> g_phoneOf;  // the PC's global number -> our byte offset
std::map<uint16_t, int32_t> g_seen;      // as we last saw them
bool g_based = false;
uint64_t g_watchMs = 0;

int32_t* Global(uint16_t pcGlobal) {
    auto it = g_phoneOf.find(pcGlobal);
    return it != g_phoneOf.end() && g_space ? &Field<int32_t>(g_space, it->second) : nullptr;
}

float FloatStat(int stat) {
    float v = 0.0f;
    Cmd(0x0653).I(stat).Out(&v).Run();  // GET_FLOAT_STAT
    return v;
}

void TakeDone(const DoneFlag& d, int32_t value) {
    int32_t* g = Global(d.global);
    if (!g || *g) return;  // done here already: the reward came then
    *g = value;
    g_seen[d.global] = value;
    void* me = FindPlayerPed(-1);
    switch (d.reward) {
    case RW_PARAMEDIC: Cmd(0x062A).I(24).F(FloatStat(24) * 1.5f).Run(); break;  // SET_FLOAT_STAT: max health x2.5 over all
    case RW_VIGILANTE: Cmd(0x055F).I(0).I(50).Run(), Cmd(0x035F).I(GetPedRef(me)).I(150).Run(); break;  // max armour, armour
    case RW_FIREFIGHTER: Cmd(0x055D).I(0).I(1).Run(); break;  // MAKE_PLAYER_FIRE_PROOF
    case RW_BURGLARY: Cmd(0x0330).I(0).I(1).Run(); break;     // SET_PLAYER_NEVER_GETS_TIRED
    case RW_TAXI: if (g_cheats) g_cheats[91] = 1; break;       // taxis with nitro (as the PC's: not toggled)
    case RW_PIMP: if (g_cheats) g_cheats[90] = 1; break;
    case RW_STAMINA: Cmd(0x062A).I(22).F(std::max(FloatStat(22), 1000.0f)).Run(); break;
    default: break;  // the assets' pickups and Blood Bowl's car: not here
    }
    if (net::Net().IsHost()) {  // the world's progress and its odd jobs (the partners follow the host's story)
        if (d.progress) Cmd(0x030C).I(1).Run();  // PLAYER_MADE_PROGRESS
        if (d.oddJob) Cmd(0x0595).Run();        // REGISTER_ODDJOB_MISSION_PASSED
    }
    LOGI("The other player's completion %u: here too (reward %u)", d.global, d.reward);
}

void Handle(uint8_t from, Reader& r) {
    std::vector<std::pair<uint16_t, int32_t>> done(r.U8());
    for (auto& [g, v] : done) g = r.U16(), v = r.I32();
    if (!r.Ok() || from == net::Net().MyId() || !FindPlayerPed(-1)) return;
    for (auto [g, v] : done) {
        for (const DoneFlag& d : kDone)
            if (d.global == g && v > 0 && v < 256) TakeDone(d, v);
        if ((g == kSharedCounters[0] || g == kSharedCounters[1]) && v > 0 && v < 20)
            if (int32_t* c = Global(g)) {  // the passes the other player's game added
                *c += v;
                g_seen[g] += v;
                LOGI("The other player's side job passes: global %u +%d (now %d)", g, v, *c);
            }
    }
}

// ours newly up (or a pass more) go out; a rebase takes what is there as seen (a world loaded, a session started)
void Watch(bool rebase) {
    std::vector<std::pair<uint16_t, int32_t>> up;
    for (const DoneFlag& d : kDone) {
        int32_t* g = Global(d.global);
        if (!g) continue;
        int32_t& seen = g_seen[d.global];
        if (!rebase && *g > 0 && seen == 0) up.push_back({d.global, *g});
        seen = *g;
    }
    for (uint16_t c : kSharedCounters) {
        int32_t* g = Global(c);
        if (!g) continue;
        int32_t& seen = g_seen[c];
        if (!rebase && *g > seen) up.push_back({c, *g - seen});
        seen = *g;
    }
    if (up.empty()) return;
    Writer w(proto::G_SIDE_DONE);
    w.U8((uint8_t)up.size());
    for (auto [g, v] : up) w.U16(g), w.I32(v);
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI("Our side jobs done: %zu to the others", up.size());
}

}  // namespace

void Install() {
    g_space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    g_cheats = (uint8_t*)game::Addr("_ZN6CCheat15m_aCheatsActiveE");
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    if (!g_space || !FindPlayerPed || !GetPedRef) return;
    for (size_t i = 0; i < game::kVarMapCount; ++i)
        if (game::kVarMap[i][0] % 4 == 0) g_phoneOf[(uint16_t)(game::kVarMap[i][0] / 4)] = game::kVarMap[i][1];
    net::Net().SetHandler(proto::G_SIDE_DONE, Handle);
}

void Update() {
    if (!g_space || !net::Net().Online() || !FindPlayerPed || !FindPlayerPed(-1) || NowMs() - g_watchMs < 1000) return;
    g_watchMs = NowMs();
    Watch(!g_based);
    g_based = true;
}

void Clear() {
    g_based = false;
    g_seen.clear();
}

}  // namespace coop::sidedone

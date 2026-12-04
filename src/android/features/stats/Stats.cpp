#include "features/stats/Stats.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/net/Session.h"

namespace coop::stats {

namespace {

using game::Field;

enum : uint8_t { R_ADD = 1, R_MAX = 2, R_MIN = 3, R_SET = 4 };
struct StatRange {
    uint16_t first, last;
    uint8_t rule;
};
// the PC's kSharedStats
constexpr StatRange kShared[] = {
    {3, 9, R_ADD},     {26, 27, R_ADD},   {36, 36, R_ADD},   {41, 41, R_ADD},   {121, 132, R_ADD},  // distances, kills
    {138, 138, R_ADD}, {149, 155, R_ADD}, {161, 163, R_ADD}, {166, 169, R_ADD}, {171, 171, R_ADD},  // jobs, gangs
    {173, 173, R_ADD}, {177, 179, R_ADD}, {182, 183, R_ADD}, {191, 192, R_ADD}, {194, 197, R_ADD},
    {201, 201, R_ADD}, {217, 218, R_ADD}, {234, 235, R_ADD}, {238, 240, R_ADD},
    {2, 2, R_MAX},     {10, 12, R_MAX},   {17, 19, R_MAX},   {40, 40, R_MAX},   {51, 51, R_MAX},    // records
    {81, 81, R_MAX},   {139, 143, R_MAX}, {157, 160, R_MAX}, {174, 175, R_MAX}, {205, 211, R_MAX},  // and skills
    {215, 215, R_MAX}, {223, 223, R_MAX}, {229, 230, R_MAX},
    {48, 49, R_MIN},   {172, 172, R_MIN}, {202, 202, R_MIN}, {212, 212, R_MIN}, {219, 222, R_MIN},  // best times
    {246, 250, R_MIN}, {258, 301, R_MIN},
    {0, 1, R_SET},     {146, 148, R_SET}, {180, 181, R_SET}, {302, 342, R_SET},  // the world's, host -> partner
    {213, 213, R_SET}, {231, 231, R_SET}, {241, 241, R_SET}, {243, 243, R_SET},  // its exports and collectibles
};
struct Entry {
    uint16_t id;
    uint8_t rule;
    uint32_t bits;
};

uint8_t* g_floats = nullptr;  // CStats::StatTypesFloat
uint8_t* g_ints = nullptr;    // CStats::StatTypesInt
void* (*FindPlayerPed)(int) = nullptr;
uint32_t g_base[343];  // as last seen: what changed since goes out
bool g_based = false;
bool g_answer = false;
uint64_t g_tickMs = 0;

uint32_t& Bits(uint16_t id) { return Field<uint32_t>(id < 82 ? g_floats : g_ints, id < 82 ? id * 4 : (id - 120) * 4); }
double Num(uint16_t id, uint32_t bits) {
    if (id >= 82) return (double)(int32_t)bits;
    float f;
    memcpy(&f, &bits, 4);
    return f;
}
uint32_t BitsOf(uint16_t id, double v) {
    if (id >= 82) return (uint32_t)(int32_t)std::llround(v);
    float f = (float)v;
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
}
template <typename F>
void ForShared(F f) {
    for (const StatRange& r : kShared)
        for (uint16_t id = r.first; id <= r.last; ++id) f(id, r.rule);
}

void Send(uint8_t full, const std::vector<Entry>& out) {
    for (size_t at = 0; at < out.size(); at += 200) {
        size_t n = std::min<size_t>(200, out.size() - at);
        Writer w(proto::G_STAT_SYNC);
        w.U8(full);
        w.U8((uint8_t)n);
        for (size_t i = at; i < at + n; ++i) w.U16(out[i].id), w.U8(out[i].rule), w.U32(out[i].bits);
        net::Net().Send(proto::CH_RELIABLE, w);
    }
}

void SendFull(uint8_t full) {  // our records, skills and (the host) world stats: a newcomer takes the better ones
    std::vector<Entry> out;
    ForShared([&](uint16_t id, uint8_t rule) {
        if (rule == R_ADD || (rule == R_SET && !net::Net().IsHost())) return;
        out.push_back({id, rule, Bits(id)});
    });
    Send(full, out);
}

// theirs are not taken: the phone plays its own world and writes its own save, which the other games' kills, records and
// collectibles would stay in for good. A newcomer's full set is answered with ours.
void Handle(uint8_t from, Reader& r) {
    uint8_t full = r.U8();
    if (r.Ok() && from != net::Net().MyId() && full == 1) g_answer = true;
}

void Tick() {
    if (!g_based) {  // what is there now is taken as it is, then our records go out
        ForShared([](uint16_t id, uint8_t) { g_base[id] = Bits(id); });
        g_based = true;
        SendFull(1);
    }
    if (g_answer) g_answer = false, SendFull(2);
    std::vector<Entry> out;
    ForShared([&](uint16_t id, uint8_t rule) {
        uint32_t cur = Bits(id), &base = g_base[id];
        if (cur == base || (rule == R_SET && !net::Net().IsHost())) return;
        if (rule != R_ADD) out.push_back({id, rule, cur});
        else if (double d = Num(id, cur) - Num(id, base); d > 0) out.push_back({id, rule, BitsOf(id, d)});
        base = cur;  // a counter that went down only moves the base
    });
    if (out.size() > 40) LOGI("Shared stats: %zu changed at once, taken as they are", out.size());  // a world loaded
    else Send(0, out);
}

}  // namespace

void Install() {
    g_floats = (uint8_t*)game::Addr("_ZN6CStats14StatTypesFloatE");
    g_ints = (uint8_t*)game::Addr("_ZN6CStats12StatTypesIntE");
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    if (!g_floats || !g_ints || !FindPlayerPed) return;
    net::Net().SetHandler(proto::G_STAT_SYNC, Handle);
}

void Update() {
    if (!g_floats || !net::Net().Online() || !FindPlayerPed(-1) || NowMs() - g_tickMs < 1000) return;
    g_tickMs = NowMs();
    Tick();
}

void Clear() {
    g_based = false;
    g_answer = false;
}

}  // namespace coop::stats

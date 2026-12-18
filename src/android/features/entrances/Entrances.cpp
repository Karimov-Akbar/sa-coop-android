#include "features/entrances/Entrances.h"

#include <algorithm>
#include <map>
#include <cmath>
#include <strings.h>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Overlay.h"
#include "shared/net/Session.h"

namespace coop::entrances {

bool (*hostOnMission)() = nullptr;

namespace {

using game::Field;

// CEntryExit of this build: the name 0, the entrance's rectangle 0x08 (x1, y1, x2, y2), the flags 0x30, the area 0x32;
// 0x40 bytes (CEntryExitManager::EnableBurglaryHouses, GetEntryExitIndex)
constexpr int kEntrySize = 0x40, kFlags = 0x30, kAreaAt = 0x32;
// ENTERED_WITHOUT_EXIT, USED_REWARD_ENTRANCE, DELETE_ENEX: this player's history (the PC's kOwnBits)
constexpr uint16_t kOwnBits = 0x8000 | 0x2000 | 0x10;
constexpr uint16_t kEnableAccess = 0x4000;
constexpr int kArea = 0x4B;

void* (*FindPlayerPed)(int) = nullptr;
std::vector<int32_t> g_sent;  // host: what the partners have, -1 for a free slot
std::map<int, uint16_t> g_host;  // partner: the host's flags by our entrance, shown again after our game restarts
uint32_t g_restarts = 0;
uint64_t g_scanMs = 0;

struct Pool {
    uint8_t* objects = nullptr;
    const int8_t* byteMap = nullptr;
    int size = 0;
};
bool GetPool(Pool& p) {
    auto** slot = (uint8_t**)game::Address(game::Unexported::ENEX_POOL);
    uint8_t* pool = slot ? *slot : nullptr;
    if (!pool) return false;
    p.objects = Field<uint8_t*>(pool, 0);
    p.byteMap = Field<const int8_t*>(pool, 8);
    p.size = Field<int32_t>(pool, 0x10);
    return p.objects && p.byteMap && p.size > 0 && p.size < 4096;
}
uint8_t* Entry(const Pool& p, int i) { return p.objects + (size_t)i * kEntrySize; }
void Center(const uint8_t* e, float& x, float& y) {
    const float* r = (const float*)(e + 0x08);
    x = (r[0] + r[2]) * 0.5f, y = (r[1] + r[3]) * 0.5f;
}

void Handle(uint8_t from, Reader& r) {
    int n = r.U16();
    auto& s = net::Net();
    Pool pool;
    if (from != s.HostId() || s.IsHost() || !FindPlayerPed(-1) || !GetPool(pool)) return;
    for (int k = 0; k < n; ++k) {
        char name[8];
        r.Raw(name, 8);
        float x = r.F32(), y = r.F32();
        uint16_t flags = r.U16();
        if (!r.Ok()) return;
        // the nearest of that name (a house's way in and out share one, 1.8 m apart: the PC's 18.11)
        int at = -1;
        float best = 2.0f;
        for (int i = 0; i < pool.size; ++i) {
            if (pool.byteMap[i] < 0 || strncasecmp(name, (const char*)Entry(pool, i), 8)) continue;
            float ex, ey;
            Center(Entry(pool, i), ex, ey);
            float d = std::max(std::fabs(ex - x), std::fabs(ey - y));
            if (d <= best) best = d, at = i;
        }
        if (at < 0) continue;
        g_host[at] = flags;
        uint16_t& f = Field<uint16_t>(Entry(pool, at), kFlags);
        game::overlay::Keep(&f, 2);  // CEntryExitManager::Save writes them: ours go into our saves, back at the end
        // a gym's door, which the host's GYM thread shuts on any mission of its outdoors: ours stays open but in the
        // host's story mission (the PC's #34)
        if (!strncasecmp(name, "GYM", 3) && !(flags & kEnableAccess) && !(hostOnMission && hostOnMission())) flags |= f & kEnableAccess;
        f = (uint16_t)((f & kOwnBits) | (flags & ~kOwnBits));
    }
    LOGD("Entrances: %d from the host", n);
}

// the host's mission can shut an interior behind its own player: the ways out of the one we stand in stay open here
void KeepWayOut(const Pool& pool) {
    void* me = FindPlayerPed(-1);
    int8_t area = me ? Field<int8_t>(me, kArea) : 0;
    if (area == 0) return;
    for (int i = 0; i < pool.size; ++i) {
        if (pool.byteMap[i] < 0 || Field<int8_t>(Entry(pool, i), kAreaAt) != area) continue;
        uint16_t& f = Field<uint16_t>(Entry(pool, i), kFlags);
        if (f & kEnableAccess) continue;
        game::overlay::Keep(&f, 2);
        f |= kEnableAccess;
    }
}

// A house with no way out, off any mission, in a game of one's own too (the PC's OpenLockedHouse: Verdant Meadows, 10.11,
// 17.11, #195). A save keeps every entrance's flags and link (CEntryExit::m_pLink +0x38 here, REA 13.12:
// CEntryExitManager::LinkEntryExit), and a co-op save made with the host's flags of a house's door on its way out (the two
// have one name) kept it shut for good: a guess, no such save was seen. The game's scripts shut no house their player
// stands in but in a mission, so with no way out open and linked within 60 m the shut one is opened, and one that lost its
// link gets the door of its name back (CEntryExitManager::Update shows and takes only a linked one).
void OpenLockedHouse(const Pool& pool) {
    static auto* flag = (const int32_t*)game::Addr("_ZN11CTheScripts14OnAMissionFlagE");
    static auto* space = (const uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    static auto* cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    static auto* doorState = (const int32_t*)game::Addr("_ZN17CEntryExitManager17ms_exitEnterStateE");
    static auto getPad = game::Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
    static uint64_t since = 0;
    void* me = FindPlayerPed(-1);
    int8_t area = me ? Field<int8_t>(me, kArea) : 0;
    bool mission = flag && space && *flag > 0 && *flag < 339000 && *(const int32_t*)(space + *flag);
    void* pad = getPad ? getPad(0) : nullptr;
    if (area == 0 || mission || (cutscene && *cutscene) || (doorState && *doorState) || (pad && Field<int16_t>(pad, 0x110))) {
        since = 0;  // CPad::DisablePlayerControls 0x110: a script holds the player
        return;
    }
    if (!since) since = NowMs();
    if (NowMs() - since < 3000) return;
    since = NowMs();
    auto* m = Field<uint8_t*>(me, 0x18);
    game::CVector p = m ? *(game::CVector*)(m + 0x30) : Field<game::CVector>(me, 0x08);
    auto link = [&](int i) -> uint8_t*& { return Field<uint8_t*>(Entry(pool, i), 0x38); };
    std::vector<int> closed;
    for (int i = 0; i < pool.size; ++i) {
        if (pool.byteMap[i] < 0 || Field<int8_t>(Entry(pool, i), kAreaAt) != area) continue;
        float x, y;
        Center(Entry(pool, i), x, y);
        if (std::fabs(x - p.x) > 60.0f || std::fabs(y - p.y) > 60.0f) continue;  // another house of this interior's number
        if ((Field<uint16_t>(Entry(pool, i), kFlags) & kEnableAccess) && link(i)) return;  // a way out
        closed.push_back(i);
    }
    for (int i : closed) {
        int door = -1, doors = 0;
        for (int k = 0; k < pool.size; ++k)
            if (pool.byteMap[k] >= 0 && k != i && Field<int8_t>(Entry(pool, k), kAreaAt) == 0 &&
                !strncasecmp((const char*)Entry(pool, i), (const char*)Entry(pool, k), 8))
                door = k, ++doors;
        bool relink = !link(i) && doors == 1 && *(const char*)Entry(pool, i);
        if (!link(i) && !relink) continue;
        uint16_t& f = Field<uint16_t>(Entry(pool, i), kFlags);
        LOGW("Interior %d has no way out: entrance %d (%.8s) %s%s, opened again", area, i, (const char*)Entry(pool, i),
             (f & kEnableAccess) ? "open" : "shut", relink ? " and without its door" : "");
        f |= kEnableAccess;
        if (!relink) continue;
        link(i) = Entry(pool, door);
        if (!link(door)) link(door) = Entry(pool, i);
    }
}

void SendChanged() {
    Pool pool;
    if (!GetPool(pool)) return;
    bool all = g_sent.size() != (size_t)pool.size;
    g_sent.resize(pool.size, -1);
    std::vector<std::pair<uint16_t, uint16_t>> changed;
    for (int i = 0; i < pool.size; ++i) {
        int32_t now = pool.byteMap[i] < 0 ? -1 : (Field<uint16_t>(Entry(pool, i), kFlags) & ~kOwnBits);
        if (!all && now == g_sent[i]) continue;
        g_sent[i] = now;
        if (now >= 0) changed.emplace_back((uint16_t)i, (uint16_t)now);
    }
    if (changed.empty() || net::Net().Peers().size() < 2) return;
    for (size_t at = 0; at < changed.size(); at += 200) {
        size_t n = std::min<size_t>(200, changed.size() - at);
        Writer w(proto::G_ENEX);
        w.U16((uint16_t)n);
        for (size_t k = at; k < at + n; ++k) {
            const uint8_t* e = Entry(pool, changed[k].first);
            float x, y;
            Center(e, x, y);
            w.Raw(e, 8);
            w.F32(x), w.F32(y);
            w.U16(changed[k].second);
        }
        net::Net().Send(proto::CH_RELIABLE, w);
    }
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    if (!FindPlayerPed || !game::Address(game::Unexported::ENEX_POOL)) {
        LOGW("Entrances: their pool is not known in this build, they stay this game's own");
        return;
    }
    net::Net().SetHandler(proto::G_ENEX, Handle);
}

void Update() {
    auto& s = net::Net();
    Pool pool;
    if (!FindPlayerPed || !FindPlayerPed(-1) || !GetPool(pool)) return;
    if (!s.Online() || s.IsHost()) OpenLockedHouse(pool);  // a partner's: KeepWayOut
    if (!s.Online()) return;
    if (!s.IsHost() && g_restarts != game::overlay::Restarts()) {  // a save loaded: the host's flags over ours again
        g_restarts = game::overlay::Restarts();
        for (auto& [i, flags] : g_host) {
            if (i >= pool.size || pool.byteMap[i] < 0) continue;
            uint16_t& f = Field<uint16_t>(Entry(pool, i), kFlags);
            game::overlay::Keep(&f, 2);
            f = (uint16_t)((f & kOwnBits) | (flags & ~kOwnBits));
        }
    }
    if (!s.IsHost()) return KeepWayOut(pool);
    if (NowMs() - g_scanMs < 500) return;
    g_scanMs = NowMs();
    SendChanged();
}

void Clear() {
    g_sent.clear();
    g_host.clear();
}

void OnPeerJoin() { g_sent.clear(); }

}  // namespace coop::entrances

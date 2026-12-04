#include "features/zones/Zones.h"

#include <array>
#include <cstring>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Overlay.h"
#include "shared/net/Session.h"

namespace coop::zones {

namespace {

constexpr int kMaxZones = 380, kZoneInfoSize = 0x11;
uint8_t* g_infos = nullptr;   // CTheZones::ZoneInfoArray
int16_t* g_count = nullptr;   // CTheZones::TotalNumberOfZoneInfos
void* (*FindPlayerPed)(int) = nullptr;

std::map<int, std::array<uint8_t, 16>> g_host;  // partner: the host's zone infos, shown over ours
uint32_t g_restarts = 0;

// over ours for the session (game::overlay: our own territories go into our saves and come back at its end)
void Put(int i, const uint8_t* b) {
    uint8_t* z = g_infos + i * kZoneInfoSize;
    game::overlay::Keep(z, kZoneInfoSize);
    memcpy(z, b, 10);
    memcpy(z + 0x0B, b + 10, 6);
}

// a zone info without its drug dealers' counter (+0x0A, each game bumps it at random): gang densities (+0..9), colour
// (+0x0B..0x0E), population type and radar mode (+0x0F), races (+0x10), as the PC sends it
void Handle(uint8_t from, Reader& r) {
    int n = r.U16();
    auto& session = net::Net();
    if (from != session.HostId() || session.IsHost() || !FindPlayerPed(-1)) return;
    int count = *g_count < 0 ? 0 : *g_count > kMaxZones ? kMaxZones : *g_count;
    for (int k = 0; k < n; ++k) {
        int i = r.U16();
        uint8_t b[16];
        r.Raw(b, 16);
        if (!r.Ok() || i >= count) return;
        Put(i, b);
        memcpy(g_host[i].data(), b, 16);
    }
    LOGD("Territories: %d zone infos from the host", n);
}

std::vector<std::array<uint8_t, 16>> g_sent;  // host: what the partners have
uint64_t g_scanMs = 0;

std::array<uint8_t, 16> ReadZone(int i) {  // without the drug dealers' counter, as the PC sends it
    std::array<uint8_t, 16> b;
    const uint8_t* z = g_infos + i * kZoneInfoSize;
    memcpy(b.data(), z, 10);
    memcpy(b.data() + 10, z + 0x0B, 6);
    return b;
}

}  // namespace

void Update() {
    auto& s = net::Net();
    if (g_infos && s.Online() && !s.IsHost() && g_restarts != game::overlay::Restarts() && FindPlayerPed && FindPlayerPed(-1)) {
        g_restarts = game::overlay::Restarts();  // a save loaded: ours again under the host's
        int count = *g_count < 0 ? 0 : *g_count > kMaxZones ? kMaxZones : *g_count;
        for (auto& [i, b] : g_host)
            if (i < count) Put(i, b.data());
    }
    if (!g_infos || !s.Online() || !s.IsHost() || !FindPlayerPed || !FindPlayerPed(-1) || NowMs() - g_scanMs < 500) return;
    g_scanMs = NowMs();
    int n = *g_count < 0 ? 0 : *g_count > kMaxZones ? kMaxZones : *g_count;
    bool all = g_sent.size() != (size_t)n;
    g_sent.resize(n);
    std::vector<int> changed;
    for (int i = 0; i < n; ++i) {
        auto z = ReadZone(i);
        if (all || z != g_sent[i]) g_sent[i] = z, changed.push_back(i);
    }
    if (changed.empty() || s.Peers().size() < 2) return;
    for (size_t at = 0; at < changed.size(); at += 100) {
        size_t k = std::min<size_t>(100, changed.size() - at);
        Writer w(proto::G_ZONE);
        w.U16((uint16_t)k);
        for (size_t j = at; j < at + k; ++j) {
            w.U16((uint16_t)changed[j]);
            w.Raw(g_sent[changed[j]].data(), 16);
        }
        s.Send(proto::CH_RELIABLE, w);
    }
    if (!all) LOGI("Territories: %zu zone infos changed", changed.size());
}

void OnPeerJoin() { g_sent.clear(); }

void Clear() {
    g_sent.clear();
    g_host.clear();
}

void Install() {
    g_infos = (uint8_t*)game::Addr("_ZN9CTheZones13ZoneInfoArrayE");
    g_count = (int16_t*)game::Addr("_ZN9CTheZones22TotalNumberOfZoneInfosE");
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    if (g_infos && g_count && FindPlayerPed) net::Net().SetHandler(proto::G_ZONE, Handle);
}

}  // namespace coop::zones

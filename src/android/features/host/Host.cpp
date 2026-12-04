#include "features/host/Host.h"

#include <random>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "server/app/embed/Embed.h"
#include "shared/config/Config.h"
#include "shared/net/Session.h"

namespace coop::host {

namespace {
bool g_hosting = false;
uint64_t g_sinceMs = 0;  // when the server started
}

bool Start(int maxPlayers) {
    Stop();
    namespace embed = server::embed;
    embed::Options o;
    o.dataDir = Cfg().dir + "/server/";
    o.name = Cfg().nick;
    o.password = Cfg().password;
    o.hostName = Cfg().nick;
    // the server's word for its host: 64 bits of the system's generator, new with every server (as the PC's)
    std::random_device rd;
    o.hostToken = Format("%08x%08x", (unsigned)rd(), (unsigned)rd());
    o.port = Cfg().port;
    o.maxPlayers = maxPlayers;
    o.friendlyFire = Cfg().friendlyFire;
    o.sharedLife = Cfg().sharedLife;
    o.partnerTeleport = Cfg().partnerTeleport;
    o.partnerCheats = Cfg().partnerCheats;
    o.turn = Cfg().turn;
    if (!embed::Start(o)) return false;
    g_hosting = true;
    g_sinceMs = NowMs();
    net::Net().Connect("127.0.0.1", o.port, Cfg().nick, Cfg().password, o.hostToken);
    return true;
}

void Stop() {
    if (!g_hosting) return;
    g_hosting = false;  // first: the session's end comes back here (OnOffline)
    net::Net().Disconnect();
    server::embed::Stop();
}

bool Hosting() { return g_hosting; }

void OnOffline() {
    if (!g_hosting) return;
    g_hosting = false;
    server::embed::Stop();
}

std::vector<localnet::Address> LanAddresses() { return localnet::HostAddresses(Cfg().port); }

uint64_t HostingSinceMs() { return g_hosting ? g_sinceMs : 0; }

}  // namespace coop::host

#include "app/embed/Embed.h"

#include <memory>
#include <thread>

#include "app/server/Server.h"
#include "common/lib/util/Util.h"

namespace coop::server::embed {

namespace {
std::unique_ptr<Server> g_server;
std::thread g_thread;
}  // namespace

bool Start(const Options& options) {
    Stop();
    Config cfg;
    cfg.name = options.name;
    cfg.password = options.password;
    cfg.hostName = options.hostName;
    cfg.hostToken = options.hostToken;
    cfg.port = options.port;
    cfg.maxPlayers = options.maxPlayers;
    cfg.internet = options.internet;
    cfg.friendlyFire = options.friendlyFire;
    cfg.sharedLife = options.sharedLife;
    cfg.partnerTeleport = options.partnerTeleport;
    cfg.partnerCheats = options.partnerCheats;
    cfg.turn = options.turn;
    cfg.phoneHost = true;  // the server runs inside the phone's game: its player is the host, its world no PC save
    cfg.dataDir = Utf8ToWide(options.dataDir);
    auto server = std::make_unique<Server>();
    if (!server->Start(cfg)) return false;
    g_server = std::move(server);
    g_thread = std::thread([] { g_server->Run(); });
    return true;
}

void Stop() {
    if (!g_server) return;
    g_server->Stop();
    if (g_thread.joinable()) g_thread.join();
    g_server.reset();
}

bool Running() { return g_server != nullptr; }

}  // namespace coop::server::embed

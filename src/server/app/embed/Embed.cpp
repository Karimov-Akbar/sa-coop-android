#include "app/embed/Embed.h"

#include <atomic>
#include <memory>
#include <thread>

#include "app/server/Server.h"
#include "features/internet/BuiltInRelay.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::server::embed {

namespace {
struct Run {
    Server server;
    std::atomic<bool> over{false};  // the thread's last word: it touches nothing of this after it
};
Run* g_run = nullptr;  // deleted once it is over, never at the process's exit under its thread

// The game's thread waits here: a frame of 5 s and Android offers to close the game. The server's end may take longer
// (a name asked of a network with no internet, a router that does not answer), and goes on by itself then.
bool Over(uint64_t waitMs) {
    for (uint64_t until = NowMs() + waitMs; g_run && !g_run->over; Sleep(10))
        if (NowMs() >= until) return false;
    delete g_run;
    g_run = nullptr;
    return true;
}
}  // namespace

bool Start(const Options& options) {
    Stop();
    if (!Over(2500)) {  // its port is not free yet
        LOGW("Server: the last one is still ending");
        return false;
    }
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
    // the build's own relay when coop.ini names none ("off" takes none), as the PC's server.ini
    cfg.turn = options.turn.empty() ? std::string(server::kBuiltInTurn) : options.turn == "off" ? std::string() : options.turn;
    cfg.phoneHost = true;  // the server runs inside the phone's game: its player is the host, its world no PC save
    cfg.dataDir = Utf8ToWide(options.dataDir);
    auto run = std::make_unique<Run>();
    if (!run->server.Start(cfg)) return false;
    g_run = run.release();
    std::thread([run = g_run] {
        run->server.Run();
        run->over = true;
    }).detach();
    return true;
}

void Stop() {
    if (!g_run) return;
    g_run->server.Stop();
    if (!Over(1500)) LOGI("Server: it ends by itself, the game goes on");
}

}  // namespace coop::server::embed

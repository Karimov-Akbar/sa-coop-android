#pragma once
// The server inside the phone's mod: the phone hosts and the others (phones or PCs) join it. It runs on a thread of its
// own, so a game that stands (a loading screen, the app in the background) does not drop its players. Only standard
// headers here: the phone's client includes this as "server/app/embed/Embed.h".
#include <cstdint>
#include <string>

namespace coop::server::embed {

struct Options {
    std::string dataDir;  // ends with '/': profiles/, world/
    std::string name, password;
    std::string hostName;   // the phone's nickname: the host role is its, as on the PC (--host)
    std::string hostToken;  // the phone's client shows it in its hello and is the host
    uint16_t port = 7788;
    int maxPlayers = 2;
    bool internet = true;  // UPnP, STUN, the invite code
    bool friendlyFire = false, sharedLife = false, partnerTeleport = true, partnerCheats = true;  // the host's choices
    // a TURN relay for friends behind any NAT (a phone on mobile data is behind its operator's): coop.ini [server] turn,
    // as the PC server's ("metered:<app>:<api key>" or "turn:<host>:<port>:<user>:<password>"), empty for none
    std::string turn;
};

bool Start(const Options& options);  // false: the port is taken or the network is down (the log says which)
void Stop();                         // returns when the server has ended and its profiles are on the disk
bool Running();

}  // namespace coop::server::embed

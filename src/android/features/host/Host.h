#pragma once
// The phone creates a game: the server runs inside the mod (server/app/embed) and the phone joins it as the host, as
// the PC's F9 does with coop-server.exe. Game thread.
#include <cstdint>
#include <string>
#include <vector>

#include "shared/platform/localnet/LocalNet.h"

namespace coop::host {

bool Start(int maxPlayers);  // false: the server did not start (the port is taken), the chat says so
void Stop();                 // the phone leaves its game and the server ends
bool Hosting();
void OnOffline();            // the session ended: the server ends with it
// where friends nearby reach our server: our hotspot's addresses and our Wi-Fi's (localnet::HostAddresses)
std::vector<localnet::Address> LanAddresses();
uint64_t HostingSinceMs();  // when our server started, 0 when none runs

}  // namespace coop::host

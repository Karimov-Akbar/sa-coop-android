#pragma once
// The list of open games on the phone (common/api/lobby, as the PC's features/lobby and its F9 window): a hosting phone
// puts its game in the list while [lobby] public is on and answers who asks to join; a joining phone sees the list in
// the SA:COOP window and asks a host, whose yes brings its code and password sealed for this request alone.
#include <string>
#include <vector>

#include "common/api/lobby/Lobby.h"

namespace coop::lobbyhost {
void Update();  // once a frame: the game in the list while it should be, the requests asked on screen one at a time
void Leave();   // the game closes: its end goes to the list's servers now, a second and a half at most
// «Поделиться»: requests taken until this server ends, the game listed or not; the invite link of the session (its id
// and key alone), empty when there is no server with a code
std::string ShareLink();
}  // namespace coop::lobbyhost

namespace coop::opengames {
enum class State { Idle, Loading, Ready, Failed };
void Refresh();  // the list asked of the signalling servers (8 s at most), on threads
State Status();
std::vector<lobby::Listed> List();

enum class Answer { None, Waiting, Yes, No, Silent };
void Ask(const lobby::Listed& game, const std::string& nickname);
Answer Asked();
std::string Code();       // the invite code of the host that said yes
std::string Password();   // and its game's password
std::string AskedHost();  // the host's nickname
void Forget();            // the request is over
}  // namespace coop::opengames

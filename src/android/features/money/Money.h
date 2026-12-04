#pragma once
// The players' money (the PC's features/money, G_MONEY): ours goes out when it changes (at most twice a second, again
// every 10 s) for the PC's players list (F2); a gift of another player and the host's share of Big Smoke's courier
// come into ours, a gift answered (OP_GOT) so its giver's game knows it came. Ours to another (the SA:COOP menu) leaves
// our money at once; one that never came (that player left first) comes back. Game thread.
#include <cstdint>
#include <string>

namespace coop::money {

void Install();
void Update();  // once a frame
void Clear();   // the session ended
void OnPeerLeave(uint8_t id);
void OnPeerJoin();
bool Give(uint8_t to, int32_t amount, std::string& error);  // false: error says why
// that player's money: ours from the game, another's as its game said last (the players' list); false: not known yet
bool Of(uint8_t id, int32_t& money);

}  // namespace coop::money

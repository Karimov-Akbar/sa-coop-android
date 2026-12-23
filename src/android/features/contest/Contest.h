#pragma once
// A side activity played as a contest of two players (the PC's features/story/contest, G_CONTEST): who starts one may
// challenge the others in its first 20 seconds (the phone: a button in the SA:COOP menu); who says yes (the phone: a
// dialog) plays the same in its own game within 3 minutes, and with both done each game tells who won. Each plays its
// own game as ever: the contest only reads the result. On the phone: basketball's points challenge, the casino's
// blackjack, roulette and wheel of fortune, dancing in a club, the lowrider meet, Kickstart, Blood Ring and the races
// (8-Track, Dirt Track among them) and the triathlon (its line seen in a command of TRIA: host-rules' watch, 23.11.2026).
// The phone's main.scm numbers its variables otherwise: the PC's globals and the missions' locals it reads are the
// phone's by tools/scm_map.py (globals) and their pairing in the missions' code (locals, 22.11.2026). Pool (for two at
// one table): the phone plays second at another's table, and at its own table it calls one (features/pool).
// Game thread.
#include <cstdint>
#include <functional>
#include <string>

namespace coop::contest {

void Install();
void AfterCommand(void* script, uint16_t op, const uint8_t* ip);  // a command a script ran (host-rules' watch): TRIA's end
void Update();  // once a frame
void Draw();    // the contest's board on top of the screen while one is on, its result a while after
void Clear();   // the session ended
void OnPeerLeave(uint8_t id);
void OnPeerResync(uint8_t id);  // that player's game started over: our contest with it is off
bool CanCall();             // our activity may be a contest now: the menu's button
std::string CallText();     // the button's text ("Вызвать: баскетбол")
void Call();                // the button: the others are challenged
// a story mission of the host's runs, we joined another's side job: no contest meanwhile (set by the app)
extern std::function<bool()> hostOnMission, sideJoined;
// pool: a PC's challenge taken (pool::Expect), off before its game began (pool::Forget), at a table for two (pool::Playing)
extern std::function<void(uint8_t owner)> poolExpect;
extern std::function<void()> poolForget;
extern std::function<bool()> poolPlaying;
extern std::function<bool()> poolLeaves;  // our own table is being left for the caller's (pool::Leaves)
// our own table: the other player took our call (pool::Ask), our bet still to come (pool::Betting)
extern std::function<bool(uint8_t partner)> poolAsk;
extern std::function<bool()> poolBetting;
void Drop();  // the pool contest is played as the game for two now (pool's onStart)
// someone joined our Kickstart or Blood Ring (side-jobs): one score for both, the contest is off (the PC's Drop)
void PlayedTogether();
void JointCalled();  // our activity was offered as a joint one (side-jobs): no contest of it then (the PC's)
bool Active();  // an activity of ours that may be a contest runs, or a contest is on (the PC's ContestActivity)

}  // namespace coop::contest

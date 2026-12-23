#pragma once
// Pool for two at a PC player's table, the phone as its second player (the PC's features/story/pool, G_POOL): the
// owner's POOL2 plays both players, the second one's turns from the second one's input. A PC player at its table calls
// a pool contest, we say yes (contest: Expect) and leave the bet screen of a table of our own, its bet starts the game
// (OP_START). Here then: the owner's camera
// (OP_VIEW, every 50 ms, glided), our CJ in the opponent's place playing its animation at its time, the opponent's cue in
// our hand with its own animation, the owner's copy and its cue at theirs (from 0.3.6.1 on), the corner's cue ball with the
// point the cue strikes (a finger on it moves the point: the second pad's left stick), the owner's balls, cues and aiming line as mirrors (OP_OBJECTS), our own bar's
// opponent hidden. Our input goes out every frame as the PC's second pad and mouse (OP_INPUT): a finger dragged sideways
// is the mouse's x (aiming: POOL2 turns the cue ball 0.4 degrees a unit), dragged down and pushed up its y (the cue
// pulled back and struck: 128 units a full pull), the buttons CROSS (to strike), SELECT (the view) and TRIANGLE (held
// 1 s: leave). A table moved by a PC's POOL2 (10 cm lower for a game) is moved here too (OP_TABLE), back once that
// stops. Our own table for two (a PC player second at the phone's POOL2): its START joins our bet screen (the second
// pad's), our camera, the opponent's place and animation, the balls go to it as the PC's owner sends them, its copy
// stands in the bar opponent's place (players::SetAvatar) with the opponent's cue, and in its turns its pad and mouse
// play as our touch widgets (POOL2 has one for each step): CROSS let go is 90 (go on, take the shot), SELECT 18 (the
// view), TRIANGLE 74 (back from the shot; held a second: leave), its mouse or stick the drag 175 (the aim; the cue's
// pull, struck by its push as a lift here) and the spin and the cue ball's place by its stick (35, 36). The pad's and
// the controller's ways of POOL2 answer no meanwhile.
// Game thread, but Touch (Android's UI thread).
#include <cstdint>
#include <functional>

namespace coop::pool {

void Install();
void Update();  // once a frame
void Draw();    // our turn's buttons
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void OnPeerLeave(uint8_t id);
bool Touch(int type, int id, float x, float y);  // true: ours (at a table for two)
void Expect(uint8_t owner);  // we said yes to that player's pool contest: its bet starts a game for two
void Forget();               // the contest is off before its game began: neither side waits for it any more
bool Leaves();               // our own POOL2 at its bet screen is left for that game: it is no game of the contest's
bool Playing();              // at a table for two (ours or another's), or waiting for its bet
bool AtOthersTable();        // our player in the opponent's place at another player's table: its animations are that one's
// Our own table for two (the PC's owner side): we called a pool contest at our table and that player took it; our bet
// on the bet screen starts the game for two (false: no table of ours to offer, it is told)
bool Ask(uint8_t partner);
bool Betting();  // asked, our bet not made yet
// host-rules' watch of our POOL2 while a game for two is asked or on: its second player plays by our touch widgets
bool OwnerWatched(void* script);
void OwnerBefore(void* script, uint16_t op, const uint8_t* ip);
int OwnerAnswer(void* script, uint16_t op);  // the answer in place of POOL2's own, -1 none
void OwnerAfter(void* script, uint16_t op, const uint8_t* ip);
extern std::function<void()> onStart;  // our game for two began: the contest is played by it (contest::Drop)
extern void* (*heldCopy)(uint8_t player);  // the copy of what that player holds in its hand (props::HeldCopy)

}  // namespace coop::pool

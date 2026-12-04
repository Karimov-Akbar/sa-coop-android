#pragma once
// Animations of the players (the PC's features/anims):
//  * ours from the U window (EmoteList.h, the PC's list): its "in" once, its main one (looped or held till we stop it),
//    its "out" as we stop it; a move of the stick stops it too. The others see it: G_PLAYER_ANIM OP_ACTIVITY with the
//    names of its IFP block and its own as keys (the block's FNV of its lower case name, the animation's
//    CKeyGen::GetUppercaseKey), as the PC sends its emotes and activities;
//  * pairs (G_EMOTE): the nearest other player within 4 m is asked, says yes or no in 20 s (a dialog on the phone),
//    steps in front of the one who asked and plays its side;
//  * the other players' activities and emotes (a barber's chair, a dance, the gym, their U window) on their copies here:
//    the animation of those keys blended on the copy's clump at its owner's time and pace;
//  * the game's own animations that go by their group and number both ways (OP_PLAY, OP_STOP_IDLE: the idle
//    variations, the phone, a gun's reload, a hit's flinch); a copy plays no idle of its own.
// Game thread.
#include <string>

#include "features/anims/EmoteList.h"

namespace coop::anims {

void Install();
void Update();  // once a frame
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void OnPeerLeave(uint8_t id);  // its activity and its pair with us are over
// that player's blow at one lying on the ground plays on its copy as its activity: the copy strikes none of its own
bool GroundBlowOf(uint8_t id);

std::string WhyNot();  // empty: our CJ can play one now
bool Play(const Emote& e, std::string& why);
void Stop();
const Emote* Playing();  // ours now, null for none
// our line went to the chat: an upper-body talk gesture, played once, CJ walks on (the PC's ChatGesture, as on SA-MP
// servers); nothing of ours that plays is cut for it, and a CJ the game or a script holds is left alone
void ChatGesture();
// that emote's thing in the hand (the preview's too): its model, the hand's bone (BONE_L_HAND 34, BONE_R_HAND 24) and the
// offset in its axes; -1: none
int EmoteThing(uint16_t emote, int& bone, float offset[3]);
// app: a contest or a pool game of ours runs, or the host's scene is watched here: the game holds CJ (the PC's Scripted)
extern bool (*busyElsewhere)();
// our player in the opponent's place at another player's pool table (features/pool): its animations are not sent
extern bool (*atOthersTable)();

}  // namespace coop::anims

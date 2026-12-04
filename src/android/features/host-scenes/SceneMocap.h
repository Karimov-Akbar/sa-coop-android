#pragma once
// The second CJ's clips in the host's cutscenes (the PC's features/story/cutscene-clips, SceneMocap there): CJ standing
// and listening, and two steps of his walk that loop, cut from the game's own cutscene animations (assets/anim/cuts.img of
// the APK: VER2 with ANPK files, as the PC's) into an animation block of ours, COOPCS, with the PC's names: the PC's
// partners' clips (their activities) play on their copies here too. Made on a thread of ours, loaded by the game between
// cutscenes. Game thread.
#include <cstddef>

namespace coop::hostscenes::mocap {

constexpr const char* kBlock = "COOPCS";
void Update();                 // once a frame
size_t Count();                // the standing clips in the block (0 until it is loaded, or when it could not be)
const char* Clip(size_t i);
size_t WalkCount();            // the walks
const char* Walk(size_t i);
float WalkSpeed(size_t i);     // m/s: how fast the person went

}  // namespace coop::hostscenes::mocap

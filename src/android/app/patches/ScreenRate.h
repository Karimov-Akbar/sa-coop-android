#pragma once
// The game's frame rate: a screen's refresh rate its 60 frames a second fit, its own limit of 30, what a drawn frame
// waits for: see ScreenRate.cpp.
#include <cstdint>

namespace coop::patches {

void UpdateScreenRate();  // the game's thread, each frame
bool InstallFrameLimit();
// 30 or 60 as the game counts now (RsGlobal.maxFPS), 0 unknown
int FrameLimit();
// The frames handed to the screen since the last call and the milliseconds spent on it, the wait for a free picture in them
struct Shown {
    uint32_t frames;
    double ms;
};
Shown TakeShown();

}  // namespace coop::patches

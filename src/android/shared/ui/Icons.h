#pragma once
// Round buttons with a sign and no words, as the game's own touch buttons (and the mobile SA-MP and CRMP clients'): the
// game's own textures of its "mobile" database where it has the sign (a black ring, a white sign), else ours drawn in its
// empty ring the same way.
#include <cstdint>

namespace coop::ui {

enum class Icon { SEAT, HAND, OFF, PUT, WATCH, BOARD, THROW, MAGNET, CAMERA, TROPHY, INVITE, SHOOT };

void DrawIcon(Icon icon, float cx, float cy, float r, uint32_t argb);  // the sign alone in a circle of radius r
void IconButton(float cx, float cy, float r, Icon icon, bool down);    // the disc, its rim and the sign
bool InCircle(float x, float y, float cx, float cy, float r);          // a touch on it (a little round it too)

}  // namespace coop::ui

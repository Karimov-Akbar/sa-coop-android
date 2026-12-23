#pragma once
// The mod's own text: the game's font shows Russian letters only when the game is in Russian, and the PC's mod draws its
// text in a font of its own for the same reason. The glyphs (Latin, Cyrillic, «» — … №) are drawn at the start by Android's
// bold system font (Paint, Canvas, through JNI) into a texture of the game's (RwRaster, RwTexture), and each letter is a
// quad of CSprite2d::Draw. Game thread, inside the frame's 2D drawing.
#include <cstdint>
#include <string>

namespace coop::ui::font {

bool Ready();  // built on the first call (false: the game's CFont is used)
// px: the line's height in pixels; align 0 left, 1 centre, 2 right
void Text(float x, float y, const std::string& utf8, float px, uint32_t argb, int align);
float Width(const std::string& utf8, float px);

}  // namespace coop::ui::font

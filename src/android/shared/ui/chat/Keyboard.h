#pragma once
// The chat's own keyboard, as the mobile SA-MP and CRMP clients draw theirs: a dark panel over the lower 55% of the
// screen, the line typed on its top row over a blue rule, four rows of keys under it (English, Russian, digits and signs;
// shift, delete, the layout, space, send) with the pressed key lit blue, ▲ ▼ through our earlier lines and ✕ at the
// line's right. A tap above the panel (off the chat) closes it. No window of Android's: the game keeps its focus and its
// touches. The touches of Android's UI thread, the drawing of the game's.
#include <string>
#include <vector>

namespace coop::chat::kb {

void Open(const std::vector<std::string>& history, const std::string& hint);  // history: ours, the newest last
void Close();
bool Shown();
float Top();  // the panel's upper edge in screen pixels, 0 while closed
// game thread, the HUD's frame: draws it, and gives the lines sent since the last call (sending closes it)
std::vector<std::string> Draw();
// Android's UI thread: true when the touch is the keyboard's (a finger put down while it is up, until it lifts)
bool Touch(int type, int id, float x, float y);

}  // namespace coop::chat::kb

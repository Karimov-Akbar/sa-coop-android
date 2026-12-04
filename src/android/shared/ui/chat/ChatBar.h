#pragma once
// The chat's input line at the top of the screen, typed on the phone's own keyboard as in the mobile SA-MP chats: an
// EditText with ▲ ▼ (our earlier lines), → (send) and ✕ (close) put into the game's own window (a window of its own takes
// the focus, and the game stands still while it is up: GameActivity pauses on a lost focus, 23.11), built through JNI on
// Java's UI thread with no Java class of ours. The keyboard's Enter sends: the field is multi-line with no Enter action,
// its line break is the send. The keyboard hidden (Back) closes it.
#include <string>
#include <vector>

namespace coop::chat::bar {

// x, width: where it stands at the top of the screen, in screen pixels; history: our sent lines, the newest last
bool Open(float x, float width, const std::vector<std::string>& history, const std::string& hint);
void Close();
bool Shown();  // asked for or up

struct Events {
    std::vector<std::string> sent;  // lines to send (Enter or →), as typed
    bool closed = false;            // it went (✕, the keyboard hidden, a line sent)
    float bottom = 0;               // its lower edge in screen pixels, 0 while not laid out
    float keyboardTop = 0;          // the keyboard's upper edge as a part of the screen's height, 0 while not known
};
Events Take();  // game thread, every frame: also has Java's UI thread look at the line again while it is up

}  // namespace coop::chat::bar

#pragma once
// The chat on the phone as the mobile SA-MP chats have it: the lines at the top left, right of the radar, in the players'
// mark colours ({RRGGBB} in a line as the PC's), fading 30 s after they came as the PC's, the last 100 kept. A tap on the
// chat's place opens the mod's own keyboard at the bottom (Keyboard, as the SA-MP and CRMP clients'; [chat] keyboard = 0:
// the phone's own under an input line at the top, ChatBar); a finger up and down on the lines pages through the earlier
// ones, a bar at their left shows where. [chat] lines, size and keyboard in coop.ini.
#include <cstdint>
#include <functional>
#include <string>

namespace coop::chat {

void Add(const std::string& text, uint32_t argb);
void AddPlayer(const std::string& name, uint32_t nameArgb, const std::string& text);
void Draw();   // game thread, the HUD's frame
void DrawKeyboard();  // game thread, after the game's own touch buttons (CHud::DrawAfterFade): the keyboard over them
void Type();   // opens the input line (online)
bool Typing(); // the keyboard or the input line is up
void Clear();  // the session ended: the input line goes
// a touch of Android's UI thread on the chat (the HUD's, before the game's): true when it is the chat's
bool Touch(int type, int id, float x, float y);
// app: a line of ours to send, a command (/tp, /tphere) or the chat's; empty: straight to the chat
extern std::function<void(const std::string&)> onSend;

}  // namespace coop::chat

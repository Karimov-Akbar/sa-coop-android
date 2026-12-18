#pragma once
// Immediate-mode widgets of the phone's windows, as the PC's (src/client/shared/ui/widgets there): drawn in the style of
// the game's own menus (black panels, light blue for the lit item, slate blue for the rest), worked by touches instead of
// the mouse. Drawn by the game (CFont, CSprite2d) inside CHud::Draw; the touches come on Android's UI thread and wait
// for the next frame. A text box opens Android's keyboard dialog (AML) and takes its answer.
#include <cstdint>
#include <string>

namespace coop::ui::w {

// the game's frontend palette (the PC's Widgets.h)
constexpr uint32_t kSaBlue = 0xFFACCBF1;   // lit item, titles
constexpr uint32_t kSaSlate = 0xFF4A5A6B;  // other items
constexpr uint32_t kSaMuted = 0xFF8D9CAD;  // captions and hints
constexpr uint32_t kSaGreen = 0xFF5FA04E;
constexpr uint32_t kSaRed = 0xFFC8282D;
constexpr uint32_t kSaLine = 0xFF26303B;   // separators, field borders
constexpr uint32_t kText = 0xFFE6E9EF;
constexpr uint32_t kGold = 0xFFE2C063;     // the game's mission-title cream

// Android's UI thread: true when the touch is a window's (one is open: every touch is then)
bool Touch(int type, int id, float x, float y);
void SetCapture(bool on);  // a window is open
bool Capturing();
void InstallHooks();  // the game's own touch controls are not drawn over an open window

void BeginFrame();  // the touches that came since the last frame (none for a window while a dialog is over it: Hold)
void EndFrame();
void Hold(bool on);       // a dialog is over the windows: their frames get no touch, the dialog's does (BeginDialogFrame)
void BeginDialogFrame();  // the dialog's frame: the touches whatever Hold says
bool Tapped(float x, float y, float w, float h);  // a tap of this frame inside (taken: one tap works one widget)
bool Pressed(float x, float y, float w, float h);  // a finger is down inside now
float DragX(float x, float y, float w, float h);  // how far to the right a finger that went down inside moved this frame

// sizes are parts of the screen's height, as ui::Text's
float Panel(float x, float y, float w, float h, const char* title);  // the y where its content starts
void Label(float x, float y, const std::string& text, float size, uint32_t argb);
// a menu item: its text, lit when chosen; true when tapped
bool Item(float x, float y, float w, float h, const std::string& label, bool enabled = true, bool lit = false, float size = 0.042f);
bool Tab(float x, float y, float w, float h, const std::string& label, bool active, float size = 0.042f);
// a small square with an icon, as the PC's F2 buttons: a pistol (a weapon to give), the HUD's money sign (money to give),
// an arrow to the right (over to that player) or to the left (that player over to us), a speaker (that player's voice;
// crossed out: not heard); true when tapped
enum Icon { ICON_GUN, ICON_MONEY, ICON_GO, ICON_CALL, ICON_VOICE, ICON_MUTED };
bool IconButton(float x, float y, float size, Icon icon, bool enabled);
// a row of a list: the chosen one on a lighter ground in light blue, a marked one (worn, playing) green; true when tapped
bool Choice(float x, float y, float w, float h, const std::string& label, bool chosen, bool marked, float size = 0.032f);
// a text box: a tap opens the keyboard's dialog, its answer goes into value
void TextBox(float x, float y, float w, float h, std::string* value, const std::string& title, bool digits = false,
             bool password = false, const std::string& placeholder = "");
int Selector(float x, float y, float w, float h, const std::string& text);  // -1 or +1 when an arrow was tapped
// A slider for a finger: a finger put down anywhere in the box puts the knob under it and drags it while it stays down,
// wherever it slides (the box may be taller than the track: a target a finger finds). value in lo..hi by step; true while
// a finger holds it. dim: drawn grey (its value is not in use now); mark: a value lo..hi with a short line across the track
bool Slider(float x, float y, float w, float h, float& value, float lo, float hi, float step, bool dim = false, float mark = -1.0f);
bool Checkbox(float x, float y, float w, float h, const std::string& label, bool& value);

}  // namespace coop::ui::w

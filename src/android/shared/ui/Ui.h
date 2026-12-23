#pragma once
// Drawing with the game's own 2D: CFont text and CSprite2d rectangles, in screen pixels (touches come in the same).
#include <cstdint>
#include <string>
#include <vector>

namespace coop::ui {

bool Init();  // resolves the game's functions; false: some are missing (logged)
float ScreenW();
float ScreenH();
// The game's font shows Cyrillic only with its Russian texture (the game's language is Russian)
bool RussianFont();

enum Align { LEFT, CENTER, RIGHT };
// the game's font styles (CFont::SetFontStyle): the subtitles' has the Russian letters, the menu's is for Latin labels;
// the HUD money's pricedown is 3, 5 when the game shows a language out of EFIGS (CWidgetPlayerInfo::Draw)
enum Font { FONT_TEXT = 1, FONT_MENU = 2, FONT_PRICEDOWN = 3 };
// size: the letters' height as a part of the screen's height (0.03 is 3%)
void Text(float x, float y, const std::string& utf8, float size, uint32_t argb, Align align = LEFT, Font font = FONT_TEXT);
float TextWidth(const std::string& utf8, float size, Font font = FONT_TEXT);
// in lines no wider than `width`, broken between words, in Chinese between characters (19.12: a join's failure ran off both
// sides of the screen)
std::vector<std::string> Lines(const std::string& utf8, float width, float size);
// that size, or the smaller one the text stays in that width at: a long one ran over what is beside it
float Within(const std::string& utf8, float size, float room);
float LineHeight(float size);  // of a text line of that size in pixels (to centre a line in a box)
void Rect(float x0, float y0, float x1, float y1, uint32_t argb);
// an RwTexture laid out as a texture read from a file (its first row on top), filtered smooth, its colours times argb
void Image(float x0, float y0, float x1, float y1, void* texture, uint32_t argb = 0xFFFFFFFF);
// round shapes of the mobile SA-MP clients' buttons, smooth edged (a texture of ours, made once): a filled circle, a
// circle's rim (as thick as a tenth of its radius) and a pill (a box with round ends, as tall as its ends are wide)
void Disc(float cx, float cy, float r, uint32_t argb);
void Ring(float cx, float cy, float r, uint32_t argb);
void Pill(float x0, float y0, float x1, float y1, uint32_t argb);
// a microphone of boxes and discs, s tall (its head, the holder round it, the stand): the voice button's sign
void Mic(float cx, float cy, float s, uint32_t argb);
// "talking" before a name as the PC's tag shows it, the microphone (the game's font has no "•": "((•))" came out as
// "((.))", 04.12.2026) on a text line of that size whose top is y; the width it takes with the gap after it
float TalkMark(float x, float y, float size, uint32_t argb);
float TalkMarkWidth(float size);
// a texture of the game's databases by its name (the touch buttons' "mobile": hud_car, enterandexit...), null when it
// has none: the game's own button signs, drawn with Image
void* GameTexture(const char* name);
// any four corners in their order round it (a triangle: the last twice), a line of that width between two points
void Quad(float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy, uint32_t argb);
void Line(float x0, float y0, float x1, float y1, float width, uint32_t argb);
// that many of the HUD's wanted stars (CWidgetPlayerInfo::DrawWanted: "]" of the game's font, the HUD's gold), their right
// edge at x, their top at y; size as Text's
void Stars(float x, float y, int count, float size, uint8_t alpha);

// The game's own touch widget of that number (CTouchInterface::m_pWidgets: 161 the radar, 176 the mission timers): its
// rectangle on the screen as the HUD's layout puts it (fields 0x2C-0x38), shown: its fade (0x58) not 0. False: none.
bool GameWidget(int index, float& x0, float& y0, float& x1, float& y1, bool* shown = nullptr);
constexpr int kRadarWidget = 161, kTimersWidget = 176;
// the help box right of the radar (CWidgetHelpText) and a race's board in the timers' place (the layout of 2.11.311 as
// its widgets say their names: "Help", "Race")
constexpr int kHelpWidget = 162, kRaceWidget = 177;
// A button of the game's on the screen now (enabled 0x59, not faded out 0x58, a button by its GetName) under that box, or
// under that circle when r > 0. Our buttons are never laid over the game's (26.11: in a vehicle the game's second column
// holds the hydraulics, a driver's gun, a rocket's, and an arcade machine's quit and reset sit at the top middle). Game
// thread: the touch takes the place its frame chose.
bool GameButtonIn(float x0, float y0, float x1, float y1, float cx = 0, float cy = 0, float r = 0);
inline bool GameButtonAt(float cx, float cy, float r) { return GameButtonIn(0, 0, 0, 0, cx, cy, r); }
// the game's widget of that number is on the screen now (enabled this frame and not faded out)
bool GameWidgetOn(int index);

// The bands at the top middle under the SA:COOP button (the host's mission timers, a race we ride in), in the place of
// the game's own timers: each part starts where the one before it ended this frame. BandsTop: the y to start at (not
// above `least`); BandsUsed: down to there is taken.
float BandsTop(float least);
void BandsUsed(float bottom);

// A box another part draws at the top this frame (the contest's board, the mission wait's line): the chat, drawn after
// them, wraps its lines left of the boxes beside its rows. TakeReservedLeft: their left edge (0: none), the list emptied.
void Reserve(float x0, float y0, float x1, float y1);
float TakeReservedLeft(float y0, float y1);

// Ours are on the screen: drawn within the last 0.4 s over the game (the hook of CHud::Draw) or over its main menu
// (MobileMenu::Render with no game). Under the game's own menu over a game (the pause menu, the map), a screen faded out
// and a loading screen the game draws no HUD, ours with it: Idle skips Render2dStuff there (REA 0x498E90: gMobileMenu
// + 0x24 or + 0x30 set, or the fade's status 2). The chat's keyboard is not of this layer (CHud::DrawAfterFade, every
// frame). NoteDrawn: the game's thread; Shown: any.
void NoteDrawn();
bool Shown();

// AND_TouchEvent gives 2 for a finger put down and for one moved alike: NoteTouch (the touch hook, before any of ours) keeps
// which fingers are down, TouchDown says whether this touch puts one down. Ours take a finger only as it goes down: a
// finger of the game's (the stick, the camera) slid over a button of ours stays the game's, its lift too. UI thread.
void NoteTouch(int type, int id);
bool TouchDown();

// UTF-8 to the game's 16-bit text: Cyrillic as the Russian texture lays it out (А-Я 0x80-0x9F, а-я 0xA0-0xBF, as
// russian.gxt of 2.11.311), or in Latin letters when the game shows another language. Self-checked in Ui.cpp.
void ToGame(const std::string& utf8, int16_t* out, size_t max, bool russian);
// The game's 16-bit text (a GXT entry) back to UTF-8, its colour tokens (~r~, ~1~) left out
std::string FromGame(const int16_t* text, bool russian);

}  // namespace coop::ui

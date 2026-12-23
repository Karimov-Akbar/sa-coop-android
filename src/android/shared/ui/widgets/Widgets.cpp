#include "shared/ui/widgets/Widgets.h"

#include <atomic>
#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <vector>

#include "shared/game/Game.h"
#include "shared/ui/Dialogs.h"
#include "shared/ui/Ui.h"

namespace coop::ui::w {

namespace {

struct Finger {
    bool down = false;
    float x0 = 0, y0 = 0, x = 0, y = 0;  // where it went down, where it is
    float seenX = 0;                     // where the last frame saw it
};
struct Drag {
    float x0, y0, dx, x;  // where it went down, how far it went across since the last frame, where it is
};
struct Tap {
    float x, y;
    bool used;
};

std::mutex g_mutex;
std::map<int, Finger> g_fingers;          // Android's UI thread
std::vector<Tap> g_queued;                // taps waiting for the next frame
std::atomic<bool> g_capture{false};
std::vector<Tap> g_taps;                  // this frame's (game thread)
std::vector<std::pair<float, float>> g_downs;  // the fingers down now
std::vector<Drag> g_drags;                     // their moves since the last frame

float H() { return ScreenH(); }
bool Inside(float px, float py, float x, float y, float w, float h) { return px >= x && px < x + w && py >= y && py < y + h; }

}  // namespace

bool Touch(int type, int id, float x, float y) {
    if (!g_capture) return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    Finger& f = g_fingers[id];
    if (type == 2) {  // down or moved
        if (!f.down) f = Finger{true, x, y, x, y, x};
        else f.x = x, f.y = y;
    } else if (type == 1) {  // up: a tap when it did not slide away
        if (f.down && std::hypot(x - f.x0, y - f.y0) < H() * 0.05f) g_queued.push_back({x, y, false});
        f.down = false;
    }
    return true;
}

void SetCapture(bool on) {
    g_capture = on;
    if (on) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_fingers.clear(), g_queued.clear();
}

bool Capturing() { return g_capture; }

namespace {
void (*o_drawControls)(bool) = nullptr;
void H_drawControls(bool arg) {
    // under a window of ours that is on the screen: the game's own menu over the game draws no window (ui::Shown), and
    // what it draws of its buttons there is its own
    if (!g_capture || !Shown()) o_drawControls(arg);
}
// The game's help box, drawn after the HUD and our window with it (CHud::DrawAfterFade): it lay over the window's top
// (12.12.2026). Its Process draws and counts its time in one: under the window it waits, and shows once that closes.
void (*o_helpText)(void*) = nullptr;
void H_helpText(void* widget) {
    if (!g_capture || !Shown()) o_helpText(widget);
}
}  // namespace

void InstallHooks() {
    game::Hook("_ZN15CTouchInterface7DrawAllEb", (void*)H_drawControls, (void**)&o_drawControls);  // logs a miss itself
    game::Hook("_ZN15CWidgetHelpText7ProcessEv", (void*)H_helpText, (void**)&o_helpText);
}

std::atomic<bool> g_hold{false};
void Hold(bool on) { g_hold = on; }

void BeginFrame() {
    if (g_hold) {  // the dialog's frame later in this one takes them
        g_taps.clear(), g_downs.clear(), g_drags.clear();
        return;
    }
    BeginDialogFrame();
}

void BeginDialogFrame() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_taps.swap(g_queued);
    g_queued.clear();
    g_downs.clear();
    g_drags.clear();
    for (auto& [id, f] : g_fingers)
        if (f.down) {
            g_downs.push_back({f.x, f.y});
            g_drags.push_back({f.x0, f.y0, f.x - f.seenX, f.x});
            f.seenX = f.x;
        }
}

void EndFrame() { g_taps.clear(); }

bool Tapped(float x, float y, float w, float h) {
    for (Tap& t : g_taps)
        if (!t.used && Inside(t.x, t.y, x, y, w, h)) return t.used = true;
    return false;
}

bool Pressed(float x, float y, float w, float h) {
    for (auto& [px, py] : g_downs)
        if (Inside(px, py, x, y, w, h)) return true;
    return false;
}

float DragX(float x, float y, float w, float h) {
    float dx = 0;
    for (const Drag& d : g_drags)
        if (Inside(d.x0, d.y0, x, y, w, h)) dx += d.dx;
    return dx;
}

float Panel(float x, float y, float w, float h, const char* title) {
    Rect(x, y, x + w, y + h, 0xF2000000);
    float pad = H() * 0.035f;
    Text(x + pad, y + pad * 0.6f, title, 0.06f, kSaBlue, LEFT, FONT_MENU);
    return y + pad * 0.6f + H() * 0.085f;
}

void Label(float x, float y, const std::string& text, float size, uint32_t argb) { Text(x, y, text, size, argb); }

bool Item(float x, float y, float w, float h, const std::string& label, bool enabled, bool lit, float size) {
    size = Within(label, size, w * 0.98f);
    bool down = enabled && Pressed(x, y, w, h);
    uint32_t colour = !enabled ? kSaSlate : lit || down ? kSaBlue : kText;
    Text(x + w * 0.5f, y + (h - LineHeight(size)) * 0.5f, label, size, colour, CENTER);
    return enabled && Tapped(x, y, w, h);
}

bool IconButton(float x, float y, float size, Icon icon, bool enabled) {
    bool down = enabled && Pressed(x, y, size, size);
    float t = std::max(1.0f, H() * 0.002f);
    Rect(x, y, x + size, y + size, down ? kSaBlue : kSaLine);
    Rect(x + t, y + t, x + size - t, y + size - t, down ? 0xFF16202A : 0xFF0C1117);
    uint32_t c = !enabled ? 0xFF3A4450 : down ? 0xFFFFFFFF : 0xFFC8D0DA;
    float u = size / 16.0f;
    // a bar in the PC's 16 by 16 grid, mirrored for the arrow to the left
    auto bar = [&](float bx, float by, float bw, float bh, bool mirror = false) {
        float left = x + (mirror ? 16 - bx - bw : bx) * u;
        Rect(left, y + by * u, left + bw * u, y + (by + bh) * u, c);
    };
    switch (icon) {
    case ICON_GUN:
        bar(3, 5, 10, 3);       // the barrel
        bar(3.5f, 8, 3, 4.5f);  // the grip
        bar(6.5f, 8, 2, 1.5f);  // the trigger
        break;
    case ICON_MONEY: {
        // the sign 0.6 of the square tall, as the PC's: pricedown's "$" is 0.62 of the size Text takes (seen on the phone)
        Text(x + size * 0.5f, y + size * 0.17f, "$", size * 0.97f / H(), !enabled ? 0xFF2E4A28 : down ? 0xFF8CD47A : kSaGreen,
             CENTER, FONT_PRICEDOWN);
        break;
    }
    case ICON_GO:
    case ICON_CALL: {
        bool left = icon == ICON_CALL;
        bar(3, 7, 7, 2, left);  // the shaft
        bar(9, 4, 2, 8, left);  // the head, narrowing
        bar(11, 5.5f, 1.5f, 5, left);
        bar(12.5f, 7, 1.5f, 2, left);
        break;
    }
    case ICON_VOICE:
    case ICON_MUTED:
        bar(2, 6, 3, 4);         // the speaker's back
        bar(5, 5, 1.5f, 6);      // its cone, widening
        bar(6.5f, 4, 1.5f, 8);
        if (icon == ICON_VOICE) {
            bar(10, 6.5f, 1.2f, 3);  // two waves
            bar(12.5f, 5, 1.2f, 6);
        } else {
            Line(x + 9.5f * u, y + 5.5f * u, x + 14 * u, y + 10.5f * u, 1.4f * u, c);  // a cross
            Line(x + 14 * u, y + 5.5f * u, x + 9.5f * u, y + 10.5f * u, 1.4f * u, c);
        }
        break;
    }
    return enabled && Tapped(x, y, size, size);
}

bool Slider(float x, float y, float w, float h, float& value, float lo, float hi, float step, bool dim, float mark) {
    float r = std::min(h * 0.3f, H() * 0.04f), x0 = x + r, x1 = x + w - r, cy = y + h * 0.5f;
    bool held = false;
    for (const Drag& d : g_drags)  // a finger that went down on it: wherever it slides now, the knob follows its x
        if (Inside(d.x0, d.y0, x, y, w, h)) {
            float t = std::clamp((d.x - x0) / std::max(1.0f, x1 - x0), 0.0f, 1.0f);
            value = std::clamp(lo + std::round(t * (hi - lo) / step) * step, lo, hi);
            held = true;
        }
    float t = (value - lo) / (hi - lo), kx = x0 + (x1 - x0) * t, th = std::max(2.0f, h * 0.1f);
    Rect(x0, cy - th * 0.5f, x1, cy + th * 0.5f, kSaLine);
    Rect(x0, cy - th * 0.5f, kx, cy + th * 0.5f, dim ? kSaSlate : kSaBlue);
    if (mark >= lo && mark <= hi) {
        float mx = x0 + (x1 - x0) * (mark - lo) / (hi - lo);
        Rect(mx - th * 0.4f, cy - th * 2.5f, mx + th * 0.4f, cy + th * 2.5f, kSaMuted);
    }
    Disc(kx, cy, r, held ? 0xFFFFFFFF : dim ? kSaSlate : kSaBlue);
    return held;
}

bool Tab(float x, float y, float w, float h, const std::string& label, bool active, float size) {
    size = Within(label, size, w * 0.94f);
    bool down = Pressed(x, y, w, h);
    Text(x + w * 0.5f, y + (h - LineHeight(size)) * 0.5f, label, size, active || down ? kSaBlue : kSaSlate, CENTER);
    if (active) Rect(x + w * 0.15f, y + h - H() * 0.006f, x + w * 0.85f, y + h, kSaBlue);
    return Tapped(x, y, w, h);
}

bool Choice(float x, float y, float w, float h, const std::string& label, bool chosen, bool marked, float size) {
    bool down = Pressed(x, y, w, h);
    if (chosen || down) Rect(x, y, x + w, y + h, chosen ? 0xFF16202A : 0xFF10161D);  // the PC's chosen and hovered rows
    uint32_t colour = marked ? kSaGreen : chosen ? kSaBlue : kText;
    size = Within(label, size, w * 0.94f);
    Text(x + w * 0.5f, y + (h - LineHeight(size)) * 0.5f, label, size, colour, CENTER);
    return Tapped(x, y, w, h);
}

void TextBox(float x, float y, float w, float h, std::string* value, const std::string& title, bool digits, bool password,
             const std::string& placeholder) {
    bool down = Pressed(x, y, w, h);
    float t = std::max(1.0f, H() * 0.002f);
    Rect(x, y, x + w, y + h, down ? kSaBlue : kSaLine);
    Rect(x + t, y + t, x + w - t, y + h - t, 0xFF0C1117);
    float size = Within(value->empty() ? placeholder : password ? std::string(value->size(), '*') : *value, 0.036f, w - H() * 0.04f);
    float ty = y + (h - LineHeight(size)) * 0.5f;
    if (value->empty()) Text(x + H() * 0.02f, ty, placeholder, size, kSaSlate);
    else Text(x + H() * 0.02f, ty, password ? std::string(value->size(), '*') : *value, size, 0xFFFFFFFF);
    if (!Tapped(x, y, w, h) || (!digits && !DialogsAvailable())) return;  // a number has the game's own keypad dialog
    // the fields are a window's own (static): there yet when the answer comes, a frame or more later
    AskText(title, *value, placeholder, digits, [value](const std::string* text) {
        if (text) *value = *text;
    });
}

int Selector(float x, float y, float w, float h, const std::string& text) {
    float arrow = std::min(w * 0.25f, h * 1.4f);
    float t = std::max(1.0f, H() * 0.002f);
    Rect(x, y, x + w, y + h, kSaLine);
    Rect(x + t, y + t, x + w - t, y + h - t, 0xFF0C1117);
    float size = 0.04f, ty = y + (h - LineHeight(size)) * 0.5f;
    bool left = Pressed(x, y, arrow, h), right = Pressed(x + w - arrow, y, arrow, h);
    Text(x + arrow * 0.5f, ty, "<", size, left ? kSaBlue : kText, CENTER);
    Text(x + w - arrow * 0.5f, ty, ">", size, right ? kSaBlue : kText, CENTER);
    size = Within(text, 0.036f, w - 2.0f * arrow);
    Text(x + w * 0.5f, y + (h - LineHeight(size)) * 0.5f, text, size, 0xFFFFFFFF, CENTER);
    if (Tapped(x, y, arrow, h)) return -1;
    if (Tapped(x + w - arrow, y, arrow, h)) return 1;
    return 0;
}

bool Checkbox(float x, float y, float w, float h, const std::string& label, bool& value) {
    float box = h * 0.62f, by = y + (h - box) * 0.5f, t = std::max(1.0f, H() * 0.002f);
    bool down = Pressed(x, y, w, h);
    Rect(x, by, x + box, by + box, down ? kSaBlue : kSaLine);
    Rect(x + t, by + t, x + box - t, by + box - t, 0xFF0C1117);
    if (value) Rect(x + box * 0.25f, by + box * 0.25f, x + box * 0.75f, by + box * 0.75f, kSaBlue);
    float size = Within(label, 0.028f, w - box - H() * 0.02f);  // the PC's long labels fit a half of the window this way
    Text(x + box + H() * 0.02f, y + (h - LineHeight(size)) * 0.5f, label, size, kText);
    if (!Tapped(x, y, w, h)) return false;
    value = !value;
    return true;
}

}  // namespace coop::ui::w

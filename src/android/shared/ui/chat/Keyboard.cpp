#include "shared/ui/chat/Keyboard.h"

#include <algorithm>
#include <cmath>
#include <mutex>

#include "common/api/protocol/Protocol.h"
#include "common/lib/util/Util.h"
#include "shared/ui/Ui.h"

namespace coop::chat::kb {

namespace {

enum Kind { CHAR, GAP, SHIFT, BACK, LANG, DIGITS, SPACE, SEND };
struct Key {
    Kind kind;
    wchar_t c = 0;
    float weight = 1.0f;
};
using Row = std::vector<Key>;
enum Layout { EN, RU, NUM };

// The mobile SA-MP and CRMP keyboards' rows (CKeyBoard::InitENG, InitRU, InitNUM): the letters as a phone's, the digits
// and signs on a layout of their own, the layout and send keys in the last row
std::vector<Row> Rows(Layout l) {
    auto chars = [](const wchar_t* s) {
        Row r;
        for (; *s; ++s) r.push_back({CHAR, *s});
        return r;
    };
    auto join = [](std::initializer_list<Row> parts) {
        Row r;
        for (const Row& p : parts) r.insert(r.end(), p.begin(), p.end());
        return r;
    };
    Row last = l == NUM ? Row{{DIGITS, 0, 1.4f}, {CHAR, L',', 1}, {SPACE, 0, 4.6f}, {CHAR, L'.', 1}, {CHAR, L'/', 1}, {SEND, 0, 1.8f}}
                        : Row{{DIGITS, 0, 1.4f}, {LANG, 0, 1.4f}, {CHAR, L',', 1}, {SPACE, 0, 3.2f}, {CHAR, L'.', 1}, {CHAR, L'/', 1},
                              {SEND, 0, 1.8f}};
    switch (l) {
        case EN:
            return {chars(L"qwertyuiop"), join({{{GAP, 0, 0.5f}}, chars(L"asdfghjkl"), {{GAP, 0, 0.5f}}}),
                    join({{{SHIFT, 0, 1.5f}}, chars(L"zxcvbnm"), {{BACK, 0, 1.5f}}}), last};
        case RU:
            return {chars(L"йцукенгшщзх"), chars(L"фывапролджэ"), join({{{SHIFT, 0, 1.25f}}, chars(L"ячсмитьъбю"), {{BACK, 0, 1.25f}}}),
                    last};
        case NUM:
            return {chars(L"1234567890"), chars(L"@#$%&*()-_"), join({chars(L"!?\"':;+=<>"), {{BACK, 0, 1.5f}}}), last};
    }
    return {};
}

// the colours of the CRMP keyboard (CKeyBoard::Render): its ground, the keys' signs, the pressed key and the rule
constexpr uint32_t kGround = 0xE6000000, kSign = 0xFF8A8886, kBlue = 0xFF3291F5, kWhite = 0xFFFFFFFF;
constexpr uint64_t kRepeatAfterMs = 450, kRepeatEveryMs = 70, kTapMs = 400;

struct Finger {
    int id = -1;
    int row = -1, col = -1;  // the key under it (row -1: the line's row, col 0 ▲, 1 ▼, 2 ✕; row -2: above the panel)
    uint64_t downMs = 0, repeatMs = 0;
    float x0 = 0, y0 = 0;
    bool moved = false;
};

// all of it under g_m: the touches come on Android's UI thread, the drawing on the game's
std::mutex g_m;
bool g_shown = false;
std::wstring g_text, g_draft;
std::string g_hint;
std::vector<std::string> g_history, g_out;
int g_historyAt = -1;  // which of g_history is in the line, -1 none (our own typing, kept in g_draft while paging)
Layout g_layout = EN, g_letters = EN;
bool g_upper = false, g_caps = false;
uint64_t g_shiftMs = 0;
Finger g_fingers[4];
std::vector<Row> g_rows;
float g_W = 0, g_H = 0, g_top = 0, g_keyH = 0;  // laid out by the last Draw
uint64_t g_drawnMs = 0;  // not drawn for a while (the pause menu, a loading screen): it takes no new finger

void SetLayout(Layout l) {
    g_layout = l;
    if (l != NUM) g_letters = l;
    g_rows = Rows(l);
}

// the keys' capitals by hand (towupper of the C locale leaves Cyrillic as it is)
wchar_t Upper(wchar_t c) {
    if (c >= L'a' && c <= L'z') return c - 32;
    if (c >= 0x430 && c <= 0x44F) return c - 0x20;  // а-я
    if (c == 0x451) return 0x401;                    // ё
    return c;
}

void Put(wchar_t c) {
    if (g_text.size() >= proto::kMaxChatLen) return;
    if (g_upper || g_caps) c = Upper(c);
    g_text += c;
    g_historyAt = -1;
    if (!g_caps) g_upper = false;  // shift is for one letter, twice quickly holds it
}

void Back() {
    if (!g_text.empty()) g_text.pop_back();
    g_historyAt = -1;
}

void FromHistory(int step) {  // step -1 older (▲), +1 newer (▼)
    if (g_history.empty()) return;
    int n = (int)g_history.size();
    if (g_historyAt < 0) {
        if (step > 0) return;
        g_draft = g_text;
        g_historyAt = n - 1;
    } else {
        g_historyAt += step;
        if (g_historyAt >= n) {  // past the newest: our own line again
            g_historyAt = -1;
            g_text = g_draft;
            return;
        }
        g_historyAt = std::max(0, g_historyAt);
    }
    g_text = Utf8ToWide(g_history[(size_t)g_historyAt]).substr(0, proto::kMaxChatLen);
}

void CloseLocked() {
    g_shown = false;
    g_text.clear(), g_draft.clear();
    g_historyAt = -1;
    g_upper = g_caps = false;  // the fingers stay till they lift: their lifts are ours, the game never had them down
}

// what lies under a point: the keys' row and column, the line's buttons (row -1) or above the panel (row -2)
void Hit(float x, float y, int& row, int& col) {
    row = col = -1;
    if (g_keyH <= 0) return;
    if (y < g_top) {
        row = -2;
        return;
    }
    if (y < g_top + g_keyH) {
        float right = g_W - x;
        if (right < g_keyH * 3) col = 2 - (int)(right / g_keyH);
        return;
    }
    int r = std::min((int)((y - g_top - g_keyH) / g_keyH), (int)g_rows.size() - 1);
    float total = 0;
    for (const Key& k : g_rows[(size_t)r]) total += k.weight;
    float at = 0;
    for (size_t i = 0; i < g_rows[(size_t)r].size(); ++i) {
        at += g_rows[(size_t)r][i].weight * g_W / total;
        if (x < at || i + 1 == g_rows[(size_t)r].size()) {
            if (g_rows[(size_t)r][i].kind != GAP) row = r, col = (int)i;
            return;
        }
    }
}

// a key let go of: what it does (delete works as it is put down, and while it is held)
void Act(int row, int col) {
    if (row == -1) {
        if (col == 0) FromHistory(-1);
        if (col == 1) FromHistory(+1);
        if (col == 2) CloseLocked();
        return;
    }
    if (row < 0 || row >= (int)g_rows.size() || col < 0 || col >= (int)g_rows[(size_t)row].size()) return;
    const Key& k = g_rows[(size_t)row][(size_t)col];
    switch (k.kind) {
        case CHAR: Put(k.c); break;
        case SPACE: Put(L' '); break;
        case SHIFT: {
            uint64_t now = NowMs();
            if (g_caps) g_caps = g_upper = false;
            else if (g_upper && now - g_shiftMs < 350) g_caps = true;
            else g_upper = !g_upper;
            g_shiftMs = now;
            break;
        }
        case LANG: SetLayout(g_layout == RU ? EN : RU); break;
        case DIGITS: SetLayout(g_layout == NUM ? g_letters : NUM); break;
        case SEND: {
            std::string line = Trim(WideToUtf8(g_text));
            if (!line.empty()) g_out.push_back(line);
            CloseLocked();
            break;
        }
        case BACK:
        case GAP: break;
    }
}

bool Pressed(int row, int col) {
    for (const Finger& f : g_fingers)
        if (f.id >= 0 && f.row == row && f.col == col) return true;
    return false;
}

std::string KeyText(const Key& k) {
    wchar_t c = g_upper || g_caps ? Upper(k.c) : k.c;
    return WideToUtf8(std::wstring(1, c));
}

void Triangle(float ax, float ay, float bx, float by, float cx, float cy, uint32_t argb) {
    ui::Quad(ax, ay, bx, by, cx, cy, cx, cy, argb);
}

void DrawKey(const Key& k, float x, float y, float w, float h, bool down) {
    float size = h / g_H * 0.42f;
    float ty = y + (h - ui::LineHeight(size)) * 0.5f;
    switch (k.kind) {
        case CHAR: ui::Text(x + w * 0.5f, ty, KeyText(k), size, kWhite, ui::CENTER); break;
        case LANG: ui::Text(x + w * 0.5f, ty, g_layout == RU ? "EN" : "RU", size * 0.8f, kWhite, ui::CENTER); break;
        case DIGITS:
            ui::Text(x + w * 0.5f, ty, g_layout != NUM ? "123" : g_letters == RU ? "АБВ" : "ABC", size * 0.8f, kWhite, ui::CENTER);
            break;
        case SHIFT: {  // an arrow up: grey, white for a letter, blue held
            uint32_t c = g_caps ? kBlue : g_upper ? kWhite : kSign;
            if (down) c = kWhite;
            Triangle(x + w * 0.36f, y + h * 0.52f, x + w * 0.5f, y + h * 0.24f, x + w * 0.64f, y + h * 0.52f, c);
            ui::Rect(x + w * 0.44f, y + h * 0.5f, x + w * 0.56f, y + h * 0.72f, c);
            break;
        }
        case BACK: {  // a key pointing left
            uint32_t c = down ? kWhite : kSign;
            Triangle(x + w * 0.30f, y + h * 0.5f, x + w * 0.42f, y + h * 0.3f, x + w * 0.42f, y + h * 0.7f, c);
            ui::Rect(x + w * 0.42f, y + h * 0.3f, x + w * 0.70f, y + h * 0.7f, c);
            float s = h * 0.08f, cx = x + w * 0.56f, cy = y + h * 0.5f;
            ui::Line(cx - s, cy - s, cx + s, cy + s, std::max(2.0f, h * 0.035f), 0xFF000000);
            ui::Line(cx - s, cy + s, cx + s, cy - s, std::max(2.0f, h * 0.035f), 0xFF000000);
            break;
        }
        case SPACE: ui::Rect(x + w * 0.07f, y + h * 0.36f, x + w * 0.93f, y + h * 0.64f, down ? kWhite : kSign); break;
        case SEND:  // a triangle to the right
            Triangle(x + w * 0.36f, y + h * 0.26f, x + w * 0.66f, y + h * 0.5f, x + w * 0.36f, y + h * 0.74f, down ? kWhite : kSign);
            break;
        case GAP: break;
    }
}

}  // namespace

void Open(const std::vector<std::string>& history, const std::string& hint) {
    std::lock_guard<std::mutex> lock(g_m);
    if (g_shown) return;
    CloseLocked();
    g_shown = true;
    g_history = history;
    g_hint = hint;
    if (g_rows.empty()) SetLayout(ui::RussianFont() ? RU : EN);  // the game's language first, then the one last used
    else if (g_layout == NUM) SetLayout(g_letters);
}

void Close() {
    std::lock_guard<std::mutex> lock(g_m);
    CloseLocked();
}

bool Shown() {
    std::lock_guard<std::mutex> lock(g_m);
    return g_shown;
}

float Top() {
    std::lock_guard<std::mutex> lock(g_m);
    return g_shown ? g_top : 0.0f;
}

std::vector<std::string> Draw() {
    std::lock_guard<std::mutex> lock(g_m);
    std::vector<std::string> out;
    out.swap(g_out);
    if (!g_shown) return out;
    uint64_t now = NowMs();
    if (now - g_drawnMs < 4) return out;  // drawn already this frame (the menu's and the HUD's both)
    g_drawnMs = now;
    g_W = ui::ScreenW(), g_H = ui::ScreenH();
    g_top = g_H * 0.45f, g_keyH = (g_H - g_top) / 5.0f;
    // delete held: one more every 70 ms after the first 450 ms
    for (Finger& f : g_fingers)
        if (f.id >= 0 && f.row >= 0 && f.row < (int)g_rows.size() && f.col >= 0 && f.col < (int)g_rows[(size_t)f.row].size() &&
            g_rows[(size_t)f.row][(size_t)f.col].kind == BACK && now - f.downMs > kRepeatAfterMs)
            while (now - f.repeatMs >= kRepeatEveryMs) Back(), f.repeatMs += kRepeatEveryMs;

    float W = g_W, H = g_H, h = g_keyH;
    ui::Rect(0, g_top, W, H, kGround);
    // the line: the end of what is typed in sight, the caret blinking after it; the hint while it is empty
    float size = h / H * 0.40f, pad = W * 0.02f, room = W - h * 3 - pad * 2;
    float ty = g_top + (h - ui::LineHeight(size)) * 0.5f;
    std::wstring shown = g_text;
    while (!shown.empty() && ui::TextWidth(WideToUtf8(shown), size) > room) shown.erase(0, std::max<size_t>(1, shown.size() / 16));
    std::string line = WideToUtf8(shown);
    if (line.empty()) ui::Text(pad, ty, g_hint, size, kSign);
    else ui::Text(pad, ty, line, size, kWhite);
    if (now / 500 % 2 == 0) {
        float cx = pad + ui::TextWidth(line, size) + 2;
        ui::Rect(cx, g_top + h * 0.22f, cx + std::max(2.0f, H * 0.003f), g_top + h * 0.78f, kWhite);
    }
    // ▲ ▼ through our earlier lines, ✕ closes
    for (int i = 0; i < 3; ++i) {
        float x0 = W - h * (float)(3 - i), cx = x0 + h * 0.5f, cy = g_top + h * 0.5f, s = h * 0.2f;
        bool down = Pressed(-1, i);
        if (down) ui::Rect(x0, g_top, x0 + h, g_top + h, kBlue);
        bool can = i == 2 || (i == 0 ? !g_history.empty() && g_historyAt != 0 : g_historyAt >= 0);
        uint32_t c = down ? kWhite : can ? kSign : 0x608A8886;
        if (i == 0) Triangle(cx - s, cy + s * 0.6f, cx, cy - s * 0.7f, cx + s, cy + s * 0.6f, c);
        if (i == 1) Triangle(cx - s, cy - s * 0.6f, cx + s, cy - s * 0.6f, cx, cy + s * 0.7f, c);
        if (i == 2) {
            float wl = std::max(2.0f, h * 0.05f);
            ui::Line(cx - s * 0.8f, cy - s * 0.8f, cx + s * 0.8f, cy + s * 0.8f, wl, c);
            ui::Line(cx - s * 0.8f, cy + s * 0.8f, cx + s * 0.8f, cy - s * 0.8f, wl, c);
        }
    }
    ui::Rect(0, g_top + h - std::max(1.0f, H * 0.0015f), W, g_top + h + std::max(1.0f, H * 0.0015f), kBlue);
    // the keys: the pressed one lit blue, its sign over it
    for (size_t r = 0; r < g_rows.size(); ++r) {
        float total = 0;
        for (const Key& k : g_rows[r]) total += k.weight;
        float x = 0, y = g_top + h * (float)(r + 1);
        for (size_t c = 0; c < g_rows[r].size(); ++c) {
            const Key& k = g_rows[r][c];
            float w = k.weight * W / total;
            bool down = Pressed((int)r, (int)c);
            if (down && k.kind != SPACE && k.kind != GAP) ui::Rect(x, y, x + w, y + h, kBlue);
            DrawKey(k, x, y, w, h, down);
            x += w;
        }
    }
    return out;
}

bool Touch(int type, int id, float x, float y) {
    std::lock_guard<std::mutex> lock(g_m);
    Finger* f = nullptr;
    for (Finger& g : g_fingers)
        if (g.id == id) f = &g;
    if (f && type == 2 && ui::TouchDown()) *f = Finger{}, f = nullptr;  // its lift went elsewhere: a new finger now
    if (!f) {
        // a finger put down while it is up is ours until it lifts; one put down before (the stick held) stays the game's
        if (type != 2 || !g_shown || !ui::TouchDown() || NowMs() - g_drawnMs > 300) return false;
        for (Finger& g : g_fingers)
            if (g.id < 0) f = &g;
        if (!f) return true;
        *f = Finger{id};
        f->downMs = NowMs(), f->x0 = x, f->y0 = y;
        Hit(x, y, f->row, f->col);
        f->repeatMs = f->downMs + kRepeatAfterMs;
        if (f->row >= 0 && g_rows[(size_t)f->row][(size_t)f->col].kind == BACK) Back();  // delete as it goes down
        return true;
    }
    if (type == 2) {  // moved: the key under it now (a slide to the next key), the place above the panel stays
        if (std::hypot(x - f->x0, y - f->y0) > g_keyH * 0.5f) f->moved = true;
        if (f->row == -2) return true;
        int row, col;
        Hit(x, y, row, col);
        if (row != f->row || col != f->col) f->row = row, f->col = col, f->downMs = NowMs(), f->repeatMs = f->downMs + kRepeatAfterMs;
        return true;
    }
    if (type == 1) {  // lifted: the key under it acts, a short tap above the panel closes it
        Finger done = *f;
        *f = Finger{};
        if (!g_shown) return true;
        if (done.row == -2) {
            if (!done.moved && NowMs() - done.downMs < kTapMs) CloseLocked();
            return true;
        }
        if (done.row >= 0 && g_rows[(size_t)done.row][(size_t)done.col].kind == BACK) return true;
        Act(done.row, done.col);
    }
    return true;
}

}  // namespace coop::chat::kb

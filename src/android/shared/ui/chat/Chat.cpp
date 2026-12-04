#include "shared/ui/chat/Chat.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <vector>

#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Ui.h"
#include "shared/ui/chat/ChatBar.h"
#include "shared/ui/chat/Keyboard.h"

namespace coop::chat {

std::function<void(const std::string&)> onSend;

namespace {

struct Seg {
    std::string text;
    uint32_t argb = 0xFFFFFFFF;
};
using Row = std::vector<Seg>;  // one line on the screen
struct Line {
    std::vector<Seg> segs;
    uint64_t at = 0;
    std::vector<Row> rows;  // wrapped at rowsWidth and rowsSize (made again when they change)
    float rowsWidth = -1, rowsSize = -1;
};

constexpr size_t kKeep = 100;                         // the lines kept to page through
constexpr uint64_t kShowMs = 30000, kFadeMs = 2000;   // the PC's: shown 30 s after it came, then 2 s of fading
constexpr size_t kSentKept = 50;                      // our own lines for the input line's ▲ (the PC keeps 50)
std::deque<Line> g_lines;                             // game thread
std::vector<std::string> g_sent;                      // ours, the newest last
int g_scroll = 0;                                     // screen rows paged back from the newest
float g_barBottom = 0;                                // the input line's lower edge, 0 while not up

// the chat's place this frame, for the touches of Android's UI thread
struct Area {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0, step = 1;
    bool shown = false, typing = false, online = false;
    uint64_t at = 0;  // drawn then (in a menu or paused the game draws no chat: no tap opens it there)
};
std::mutex g_areaMutex;
Area g_area;
std::atomic<int> g_scrollAsked{0};
std::atomic<bool> g_openAsked{false};

bool Hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

// "{RRGGBB}" changes the colour from there on (the PC's lines carry them: "{78DC78}Phone{FFFFFF}: ...")
std::vector<Seg> Parse(const std::string& text, uint32_t argb) {
    std::vector<Seg> out;
    std::string cur;
    uint32_t colour = argb;
    for (size_t i = 0; i < text.size();) {
        if (text[i] == '{' && i + 7 < text.size() && text[i + 7] == '}' &&
            std::all_of(text.begin() + (long)i + 1, text.begin() + (long)i + 7, Hex)) {
            if (!cur.empty()) out.push_back({cur, colour}), cur.clear();
            colour = 0xFF000000u | (uint32_t)strtoul(text.substr(i + 1, 6).c_str(), nullptr, 16);
            i += 8;
            continue;
        }
        cur += text[i++];
    }
    if (!cur.empty()) out.push_back({cur, colour});
    return out;
}

size_t CharLen(unsigned char c) { return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1; }

// a line into screen rows of that width: at its spaces, a word longer than a row by its letters
std::vector<Row> Wrap(const std::vector<Seg>& segs, float width, float size) {
    std::vector<Row> rows(1);
    float x = 0;
    auto put = [&](const std::string& piece, uint32_t argb, float w) {
        if (x + w > width && x > 0) rows.emplace_back(), x = 0;
        Row& row = rows.back();
        if (!row.empty() && row.back().argb == argb) row.back().text += piece;
        else row.push_back({piece, argb});
        x += w;
    };
    for (const Seg& s : segs)
        for (size_t i = 0; i < s.text.size();) {
            size_t j = s.text.find(' ', i);
            j = j == std::string::npos ? s.text.size() : j + 1;  // a word with the space after it
            std::string word = s.text.substr(i, j - i);
            i = j;
            float w = ui::TextWidth(word, size);
            if (w <= width) {
                put(word, s.argb, w);
                continue;
            }
            for (size_t k = 0; k < word.size();) {
                size_t n = std::min(CharLen((unsigned char)word[k]), word.size() - k);
                std::string ch = word.substr(k, n);
                k += n;
                put(ch, s.argb, ui::TextWidth(ch, size));
            }
        }
    return rows;
}

void Push(Line l) {
    l.at = NowMs();
    g_lines.push_back(std::move(l));
    while (g_lines.size() > kKeep) g_lines.pop_front();
}

// the radar's widget (CTouchInterface::m_pWidgets[161], as CRadar::DrawRadarSprite takes its size: its rectangle's x at
// 0x2C and 0x34, screen pixels): the chat starts right of it
float ChatLeft(float W) {
    static auto* widgets = (void* const*)game::Addr("_ZN15CTouchInterface10m_pWidgetsE");
    if (const void* radar = widgets ? widgets[161] : nullptr) {
        float a = game::Field<float>(radar, 0x2C), b = game::Field<float>(radar, 0x34);
        float right = std::max(a, b);
        if (right > W * 0.03f && right < W * 0.5f) return right + W * 0.012f;
    }
    return W * 0.16f;
}

void Send(const std::string& typed) {
    std::string text = Trim(typed);
    if (text.empty()) return;
    if (g_sent.empty() || g_sent.back() != text) g_sent.push_back(text);
    if (g_sent.size() > kSentKept) g_sent.erase(g_sent.begin());
    if (onSend) onSend(text);
    else if (net::Net().Online()) net::Net().SendChat(text);
}

uint32_t Faded(uint32_t argb, float a) { return (argb & 0xFFFFFF) | ((uint32_t)((float)(argb >> 24) * a) << 24); }

}  // namespace

void Add(const std::string& text, uint32_t argb) { Push(Line{Parse(text, argb)}); }

void AddPlayer(const std::string& name, uint32_t nameArgb, const std::string& text) {
    Line l;
    l.segs.push_back({name, nameArgb});
    l.segs.push_back({": ", 0xFFFFFFFF});
    for (Seg& s : Parse(text, 0xFFFFFFFF)) l.segs.push_back(std::move(s));
    Push(std::move(l));
}

void Type() {
    if (!net::Net().Online() || Typing()) return;
    if (Cfg().chatKeyboard) return kb::Open(g_sent, TR("Сообщение", "Message"));
    float W = ui::ScreenW(), x0 = ChatLeft(W);
    bar::Open(x0 - W * 0.006f, std::max(W * 0.42f, W * 0.5f - x0), g_sent, TR("Сообщение", "Message"));
}

bool Typing() { return bar::Shown() || kb::Shown(); }

void Clear() {
    bar::Close();
    kb::Close();
    g_scroll = 0;
    g_scrollAsked = 0;
    g_openAsked = false;
}

void Draw() {
    // the input line's news, every frame: the look that finds Enter or the send button closes the line in the same go, so
    // the line typed comes when the input line is gone already (23.11: nothing typed was ever sent)
    bar::Events e = bar::Take();
    for (const std::string& s : e.sent) Send(s);
    if (g_openAsked.exchange(false)) Type();
    bool keys = kb::Shown(), typing = keys || bar::Shown();
    g_barBottom = typing && !keys ? e.bottom : 0;

    float W = ui::ScreenW(), H = ui::ScreenH();
    float size = 0.026f * Cfg().chatSize, step = ui::LineHeight(size) * 1.1f;
    int rows = Cfg().chatLines;
    float x0 = ChatLeft(W), width = std::max(W * 0.30f, W * 0.52f - x0);
    // under the HUD's buttons at the top middle; while typing on the phone's keyboard, under its input line
    float y0 = typing && !keys ? std::max(g_barBottom, H * 0.1f) + H * 0.012f : H * 0.075f;
    // The game's help box stands right of the radar too, where the chat's first rows are, and is drawn after ours
    // (CWidgetHelpText::Process in CHud::DrawAfterFade): it covered them. Under its place while it shows.
    float hx0 = 0, hy0 = 0, hx1 = 0, hy1 = 0;
    bool help = false;
    if (!typing && ui::GameWidget(ui::kHelpWidget, hx0, hy0, hx1, hy1, &help) && help && hx1 > x0 && hy1 > y0 && hy1 < H * 0.4f)
        y0 = hy1 + H * 0.012f;
    // while typing, the newest rows that fit over the keyboard, as the mobile SA-MP chats (it covered the newest)
    float keyboardTop = keys ? (kb::Top() > 0 ? kb::Top() : H * 0.45f) : e.keyboardTop * H;
    if (typing && keyboardTop > 0) rows = std::clamp((int)((keyboardTop - y0 - H * 0.016f) / step), 1, rows);
    // a board beside the rows (the contest's, the mission wait's): the lines wrap before it, when that leaves a column
    float pad0 = H * 0.008f;
    if (float limit = ui::TakeReservedLeft(y0 - pad0, y0 + (float)rows * step + pad0); limit > x0 + W * 0.15f)
        width = std::min(width, limit - x0 - pad0 * 3);

    // the screen rows from the newest back: paged back by g_scroll, each with its line's fading
    struct Shown {
        const Row* row;
        float alpha;
    };
    std::vector<Shown> shown;
    int total = 0, skip = 0;
    for (Line& l : g_lines) {
        if (l.rowsWidth != width || l.rowsSize != size) l.rows = Wrap(l.segs, width, size), l.rowsWidth = width, l.rowsSize = size;
        total += (int)l.rows.size();
    }
    g_scroll = std::clamp(g_scroll + g_scrollAsked.exchange(0), 0, std::max(0, total - rows));
    skip = g_scroll;
    uint64_t now = NowMs();
    bool all = typing || g_scroll > 0;  // every line in sight while the player reads or writes
    for (auto it = g_lines.rbegin(); it != g_lines.rend() && (int)shown.size() < rows; ++it) {
        float alpha = 1.0f;
        if (!all) {
            uint64_t age = now - it->at;
            if (age > kShowMs + kFadeMs) break;
            if (age > kShowMs) alpha = 1.0f - (float)(age - kShowMs) / (float)kFadeMs;
        }
        for (auto r = it->rows.rbegin(); r != it->rows.rend() && (int)shown.size() < rows; ++r) {
            if (skip > 0) {
                --skip;
                continue;
            }
            shown.push_back({&*r, alpha});
        }
    }

    float pad = H * 0.008f;
    int drawn = all ? rows : (int)shown.size();
    float y = y0 + (float)(drawn - 1) * step;
    for (const Shown& s : shown) {  // the newest at the bottom
        float x = x0;
        for (const Seg& seg : *s.row) {
            ui::Text(x, y, seg.text, size, Faded(seg.argb, s.alpha));
            x += ui::TextWidth(seg.text, size);
        }
        y -= step;
    }
    if (all) {  // while it is read or written: where in the 100 lines the page is, a bar at its left as the SA-MP chats'
        float trackH = rows * step, thumbH = total > rows ? std::max(step, trackH * (float)rows / (float)total) : trackH;
        float thumbY = y0 + (trackH - thumbH) * (1.0f - (float)g_scroll / (float)std::max(1, total - rows));
        float bx1 = x0 - pad * 0.5f, bx0 = bx1 - std::max(4.0f, H * 0.008f);
        ui::Rect(bx0, y0, bx1, y0 + trackH, 0xB0000000);
        ui::Rect(bx0, thumbY, bx1, thumbY + thumbH, 0xFF3291F5);
    }

    std::lock_guard<std::mutex> lock(g_areaMutex);
    // three rows at least: the place a tap opens the chat at while no line is in sight
    g_area = Area{x0 - pad, y0 - pad, x0 + width + pad, y0 + std::max(3, drawn) * step + pad, step, drawn > 0 || typing, typing,
                  net::Net().Online(), NowMs()};
}

void DrawKeyboard() {
    for (const std::string& s : kb::Draw()) Send(s);
}

bool Touch(int type, int id, float x, float y) {
    static int finger = -1;
    static float startY = 0, lastY = 0;
    static bool dragged = false;
    Area a;
    {
        std::lock_guard<std::mutex> lock(g_areaMutex);
        a = g_area;
    }
    // No lines in sight: a short tap where they would be opens the input too (the mobile SA-MP and CRMP chats, which have
    // no chat button), the game keeps the touch meanwhile: a drag from there turns its camera as before
    static int watched = -1;
    static uint64_t watchedMs = 0;
    static float wx = 0, wy = 0;
    if (id == watched) {
        if (type == 2 && std::hypot(x - wx, y - wy) > a.step) watched = -1;
        if (type == 1) {
            if (NowMs() - watchedMs < 350 && !a.typing) g_openAsked = true;
            watched = -1;
        }
        return false;
    }
    bool inArea = x >= a.x0 - a.step && x <= a.x1 && y >= a.y0 && y <= a.y1;
    // the keyboard: its own fingers, and while it is up every finger put down off the chat's lines (they page)
    if (id != finger && !(type == 2 && ui::TouchDown() && finger < 0 && inArea && kb::Shown()) && kb::Touch(type, id, x, y))
        return true;
    if (type == 2 && finger < 0 && ui::TouchDown()) {  // a finger put down
        if (!inArea) return false;
        if (!a.shown) {
            if (watched < 0 && a.online && NowMs() - a.at < 300) watched = id, watchedMs = NowMs(), wx = x, wy = y;
            return false;
        }
        finger = id, startY = lastY = y, dragged = false;
        return true;
    }
    if (id != finger) return false;
    if (type == 2) {  // up and down pages: down shows the earlier lines
        if (std::fabs(y - startY) > a.step * 0.5f) dragged = true;
        if (int rows = dragged ? (int)((y - lastY) / a.step) : 0) {
            g_scrollAsked += rows;
            lastY += (float)rows * a.step;
        }
        return true;
    }
    if (type == 1) {  // lifted: a tap opens the input line
        finger = -1;
        if (!dragged && !a.typing) g_openAsked = true;
    }
    return true;
}

}  // namespace coop::chat

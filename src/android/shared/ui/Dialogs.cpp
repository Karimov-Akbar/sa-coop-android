#include "shared/ui/Dialogs.h"

#include <mod/amlmod.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>

#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/lang/Lang.h"
#include "shared/ui/Ui.h"
#include "shared/ui/chat/Keyboard.h"
#include "shared/ui/widgets/Widgets.h"

namespace coop::ui {

namespace {

struct Pending {
    std::function<void(const std::string*)> text;
    std::function<void(int)> choice;
    std::function<void(bool)> confirm;
    bool yes = false;
    bool cancelled = false;
    std::string answer;
    int index = -1;
};

std::mutex g_mutex;
std::vector<std::unique_ptr<Pending>> g_answered;  // filled on Java's UI thread, run on the game's
std::atomic<bool> g_dialog{false};  // one of ours is on the screen: from its show to its answer

// A dialog on top takes the window's focus, and the game's view pauses on that as when the app goes away
// (OS_ApplicationEvent 8): it saved the game to its resume slot and opened its pause menu at every tap of our menu
// (22.11.2026). With our dialog up the pause stops the timer and the sound as the game's own does, no save, no menu;
// the resume (9) is the game's.
void (*o_appEvent)(int, void*) = nullptr;
void H_appEvent(int event, void* data) {
    if (event == 8 && g_dialog) {
        static auto startPause = game::Fn<void (*)()>("_ZN6CTimer14StartUserPauseEv");
        static auto clearInput = game::Fn<void (*)()>("_Z24LIB_ClearInputNextUpdatev");
        static auto pauseAl = game::Fn<void (*)(void*, int)>("_ZN16CAEAudioHardware11PauseOpenALEi");
        static void* audio = (void*)game::Addr("AEAudioHardware");
        if (startPause) startPause();
        if (clearInput) clearInput();
        if (pauseAl && audio) pauseAl(audio, 1);
        return;
    }
    o_appEvent(event, data);
}

void OnText(const char* text, void* data) {
    g_dialog = false;
    std::unique_ptr<Pending> p((Pending*)data);
    p->cancelled = !text;
    if (text) p->answer = text;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_answered.push_back(std::move(p));
}

}  // namespace

// ---- the dialogs drawn in the game (the mobile SA-MP clients'): the game's thread, but for the question's buttons'
// touches, which come on Android's UI thread
namespace {

namespace w = ui::w;

struct Question {
    std::string title, message, yes, no;
    std::function<void(bool)> done;
    uint64_t shownMs = 0;  // 0 while it waits behind another
    std::function<bool()> still;
};
std::deque<Question> g_questions;
constexpr uint64_t kQuestionMs = 20000;

std::mutex g_rects;                         // the question's buttons as last drawn (game thread) for the touches (UI thread)
float g_yes[4] = {}, g_no[4] = {};
bool g_asking = false;
std::atomic<int> g_yesFinger{-1}, g_noFinger{-1}, g_answer{0};  // the answer: 1 yes, 2 no
std::atomic<bool> g_modalUp{false};

struct Modal {
    enum Kind { NONE, LIST, NUMBER } kind = NONE;
    std::string title, hint, value;
    std::vector<std::string> items;
    std::function<void(int)> choice;
    std::function<void(const std::string*)> text;
    int page = 0;
    bool wasCapturing = false;
};
Modal g_modal;
std::deque<Modal> g_waiting;

void OpenModal(Modal m) {
    if (g_modal.kind != Modal::NONE) return g_waiting.push_back(std::move(m));
    m.wasCapturing = w::Capturing();
    g_modal = std::move(m);
    w::SetCapture(true);  // the game's own buttons go, every touch is the dialog's
    w::Hold(true);
    g_modalUp = true;
}

// the answer goes after the dialog is closed: it may open the next one (the weapon's rounds after the weapon)
void CloseModal() {
    bool was = g_modal.wasCapturing;
    g_modal = Modal{};
    if (!g_waiting.empty()) {
        Modal next = std::move(g_waiting.front());
        g_waiting.pop_front();
        next.wasCapturing = was;
        g_modal = std::move(next);
        return;
    }
    g_modalUp = false;
    w::Hold(false);
    w::SetCapture(was);
}

// words into lines that fit that width (split at spaces)
std::vector<std::string> Wrap(const std::string& text, float width, float size) {
    std::vector<std::string> lines;
    std::string line;
    size_t at = 0;
    while (at <= text.size()) {
        size_t sp = text.find(' ', at);
        std::string word = text.substr(at, sp == std::string::npos ? std::string::npos : sp - at);
        std::string longer = line.empty() ? word : line + " " + word;
        if (!line.empty() && TextWidth(longer, size) > width) {
            lines.push_back(line);
            line = word;
        } else {
            line = longer;
        }
        if (sp == std::string::npos) break;
        at = sp + 1;
    }
    if (!line.empty()) lines.push_back(line);
    return lines;
}

// a pill with a rim and its word; colour of its rim (its ground darkens it)
void Button(float x0, float y0, float x1, float y1, const std::string& label, uint32_t rim, bool down) {
    float t = std::max(2.0f, ScreenH() * 0.003f);
    Pill(x0, y0, x1, y1, down ? 0xFFFFFFFF : rim);
    Pill(x0 + t, y0 + t, x1 - t, y1 - t, down ? 0xF0304050 : 0xF0101418);
    float size = 0.034f;
    Text((x0 + x1) * 0.5f, y0 + (y1 - y0 - LineHeight(size)) * 0.5f, label, size, 0xFFFFFFFF, CENTER);
}

void DrawQuestion() {
    if (g_questions.empty()) return;
    Question& q = g_questions.front();
    if (q.still && !q.still()) {  // what it asked is over: gone with no answer
        g_questions.pop_front();
        std::lock_guard<std::mutex> lock(g_rects);
        g_asking = false;
        return;
    }
    uint64_t now = NowMs();
    if (!q.shownMs) q.shownMs = now, g_answer = 0;
    int answer = g_answer.exchange(0);
    if (answer || now - q.shownMs > kQuestionMs) {
        auto done = std::move(q.done);
        g_questions.pop_front();
        {
            std::lock_guard<std::mutex> lock(g_rects);
            g_asking = false;
        }
        if (done) done(answer == 1);
        return;
    }
    float SW = ScreenW(), SH = ScreenH(), s = SH / 1080.0f;
    // over the chat's keyboard while it is up (its panel takes the lower 55%)
    float bw = std::min(SW * 0.5f, 1100.0f * s), x0 = (SW - bw) * 0.5f, x1 = x0 + bw, pad = 24 * s;
    float y0 = chat::kb::Shown() ? SH * 0.06f : SH * 0.3f;
    float title = 0.034f, body = 0.028f;
    std::vector<std::string> titleLines = Wrap(q.title, bw - pad * 2, title), lines;
    if (!q.message.empty()) lines = Wrap(q.message, bw - pad * 2, body);
    float btnH = SH * 0.075f;
    float h = pad + titleLines.size() * LineHeight(title) + lines.size() * LineHeight(body) + pad * 0.8f + btnH + pad;
    Rect(x0, y0, x1, y0 + h, 0xE6000000);
    Rect(x0, y0, x1, y0 + 4 * s, 0xFFACCBF1);  // the game's light blue on top, and the time left under it
    float left = 1.0f - (float)(now - q.shownMs) / (float)kQuestionMs;
    Rect(x0, y0 + 4 * s, x0 + bw * left, y0 + 8 * s, 0xFF5A6A7B);
    float ty = y0 + pad;
    for (const std::string& l : titleLines) Text(SW * 0.5f, ty, l, title, 0xFFFFFFFF, CENTER), ty += LineHeight(title);
    for (const std::string& l : lines) Text(SW * 0.5f, ty, l, body, 0xFFB4BEC8, CENTER), ty += LineHeight(body);
    ty += pad * 0.8f;
    float gap = 24 * s, half = (bw - pad * 2 - gap) * 0.5f;
    float yes[4] = {x0 + pad, ty, x0 + pad + half, ty + btnH}, no[4] = {yes[2] + gap, ty, x1 - pad, ty + btnH};
    Button(yes[0], yes[1], yes[2], yes[3], q.yes, 0xFF5FA04E, g_yesFinger >= 0);
    Button(no[0], no[1], no[2], no[3], q.no, 0xFFC8282D, g_noFinger >= 0);
    std::lock_guard<std::mutex> lock(g_rects);
    memcpy(g_yes, yes, sizeof yes), memcpy(g_no, no, sizeof no);
    g_asking = true;
}

void DrawList() {
    float SW = ScreenW(), SH = ScreenH(), s = SH / 1080.0f;
    Rect(0, 0, SW, SH, 0x99000000);
    float W = std::min(SW * 0.6f, 1200.0f * s), H = SH * 0.86f, x = (SW - W) * 0.5f, y = (SH - H) * 0.5f;
    float pad = 40 * s, cx = x + pad, cw = W - pad * 2, rowH = 80 * s;
    float cy = w::Panel(x, y, W, H, "");
    std::vector<std::string> titleLines = Wrap(g_modal.title, cw, 0.036f);
    cy = y + pad * 0.6f;
    for (const std::string& l : titleLines) Text(cx, cy, l, 0.036f, w::kSaBlue), cy += LineHeight(0.036f);
    cy += 12 * s;
    float footY = y + H - rowH - 16 * s;
    int perPage = std::max(1, (int)((footY - cy - 10 * s) / (rowH + 8 * s)));
    int n = (int)g_modal.items.size(), pages = std::max(1, (n + perPage - 1) / perPage);
    g_modal.page = std::clamp(g_modal.page, 0, pages - 1);
    int chosen = -1;
    for (int i = 0; i < perPage; ++i) {
        int at = g_modal.page * perPage + i;
        if (at >= n) break;
        float ry = cy + i * (rowH + 8 * s);
        Rect(cx, ry, cx + cw, ry + rowH, 0xFF090C10);
        if (w::Choice(cx, ry, cw, rowH, g_modal.items[at], false, false, 0.034f)) chosen = at;
    }
    float fw = cw * 0.3f;
    if (pages > 1) {
        int step = w::Selector(cx + cw * 0.5f - fw * 0.6f, footY, fw * 1.2f, rowH,
                               Format(TR("Стр. %d из %d", "Page %d of %d"), g_modal.page + 1, pages));
        g_modal.page = std::clamp(g_modal.page + step, 0, pages - 1);
    }
    bool cancel = w::Item(cx + cw - fw, footY, fw, rowH, TR("Отмена", "Cancel"));
    if (chosen < 0 && !cancel) return;
    auto done = std::move(g_modal.choice);
    CloseModal();
    if (done) done(cancel ? -1 : chosen);
}

void DrawNumber() {
    float SW = ScreenW(), SH = ScreenH(), s = SH / 1080.0f;
    Rect(0, 0, SW, SH, 0x99000000);
    float W = std::min(SW * 0.42f, 860.0f * s), H = SH * 0.9f, x = (SW - W) * 0.5f, y = (SH - H) * 0.5f;
    float pad = 36 * s, cx = x + pad, cw = W - pad * 2;
    w::Panel(x, y, W, H, "");
    float cy = y + pad * 0.6f;
    for (const std::string& l : Wrap(g_modal.title, cw, 0.034f)) Text(cx, cy, l, 0.034f, w::kSaBlue), cy += LineHeight(0.034f);
    cy += 10 * s;
    // the number as typed, in its box
    float boxH = 90 * s, t = std::max(1.0f, s * 2);
    Rect(cx, cy, cx + cw, cy + boxH, w::kSaLine);
    Rect(cx + t, cy + t, cx + cw - t, cy + boxH - t, 0xFF0C1117);
    std::string shown = g_modal.hint + g_modal.value;
    Text(cx + cw * 0.5f, cy + (boxH - LineHeight(0.05f)) * 0.5f, shown.empty() ? "0" : shown, 0.05f,
         g_modal.value.empty() ? w::kSaSlate : 0xFFFFFFFF, CENTER);
    cy += boxH + 16 * s;
    // the keypad: 1-9, then erase, 0, done
    float gap = 12 * s, footH = 80 * s, keyW = (cw - gap * 2) / 3, keyH = (y + H - pad - footH - 12 * s - cy - gap * 3) / 4;
    const char* keys[12] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "<", "0", "OK"};
    int pressed = -1;
    for (int k = 0; k < 12; ++k) {
        float kx = cx + (k % 3) * (keyW + gap), ky = cy + (k / 3) * (keyH + gap);
        bool down = w::Pressed(kx, ky, keyW, keyH);
        Rect(kx, ky, kx + keyW, ky + keyH, down ? 0xFF304050 : 0xFF141A21);
        uint32_t c = k == 11 ? w::kSaGreen : k == 9 ? 0xFFE6A050 : 0xFFFFFFFF;
        Text(kx + keyW * 0.5f, ky + (keyH - LineHeight(0.05f)) * 0.5f, keys[k], 0.05f, c, CENTER);
        if (w::Tapped(kx, ky, keyW, keyH)) pressed = k;
    }
    float fy = y + H - pad - footH;
    bool cancel = w::Item(cx, fy, cw, footH, TR("Отмена", "Cancel"));
    if (pressed >= 0 && pressed != 9 && pressed != 11 && g_modal.value.size() < 9) {
        if (!(g_modal.value == "0")) g_modal.value += keys[pressed];
        else g_modal.value = keys[pressed];
    } else if (pressed == 9 && !g_modal.value.empty()) {
        g_modal.value.pop_back();
    }
    if (pressed != 11 && !cancel) return;
    auto done = std::move(g_modal.text);
    std::string value = g_modal.value;
    CloseModal();
    if (done) done(cancel ? nullptr : &value);
}

}  // namespace

void DrawDialogs() {
    if (g_modal.kind != Modal::NONE) {
        w::BeginDialogFrame();
        if (g_modal.kind == Modal::LIST) DrawList();
        else DrawNumber();
        w::EndFrame();
    }
    DrawQuestion();  // over everything: another player waits for it
}

bool DialogTouch(int type, int id, int x, int y) {
    if (g_modalUp) {  // over the windows and the top buttons alike
        w::Touch(type, id, (float)x, (float)y);
        return true;
    }
    float yes[4], no[4];
    {
        std::lock_guard<std::mutex> lock(g_rects);
        if (!g_asking) return false;
        memcpy(yes, g_yes, sizeof yes), memcpy(no, g_no, sizeof no);
    }
    auto inside = [&](const float* r) { return x >= r[0] && x <= r[2] && y >= r[1] && y <= r[3]; };
    auto button = [&](const float* rect, std::atomic<int>& finger, int answer) {
        if (type == 2 && TouchDown() && finger < 0 && inside(rect)) {  // down on it: the touch is ours until it lifts
            finger = id;
            return true;
        }
        if (id != finger) return false;
        if (type == 1) {
            finger = -1;
            if (inside(rect)) g_answer = answer;
        }
        return true;
    };
    return button(yes, g_yesFinger, 1) || button(no, g_noFinger, 2);
}

bool AnswerShown(bool yes) {
    std::lock_guard<std::mutex> lock(g_rects);
    if (!g_asking) return false;
    g_answer = yes ? 1 : 2;
    return true;
}

void InstallPauseGuard() {
    game::Hook("_Z19OS_ApplicationEvent11OSEventTypePv", (void*)H_appEvent, (void**)&o_appEvent);  // logs a miss itself
}

bool DialogsAvailable() {
    static int available = -1;  // AML's version does not change while the game runs
    if (available < 0) available = aml && aml->HasModOfBiggerVersion("net.rusjj.aml", "1.4.99") ? 1 : 0;
    return available == 1;
}

void AskText(const std::string& title, const std::string& text, const std::string& hint, bool digits,
             std::function<void(const std::string*)> done) {
    if (digits) {  // the game's own keypad
        Modal m;
        m.kind = Modal::NUMBER, m.title = title, m.hint = hint, m.text = std::move(done);
        for (char c : text)
            if (c >= '0' && c <= '9' && m.value.size() < 9) m.value += c;
        return OpenModal(std::move(m));
    }
    if (!DialogsAvailable()) return;
    auto* p = new Pending;
    p->text = std::move(done);
    g_dialog = true;
    aml->ShowInputDialog(title.c_str(), text.c_str(), OnText, p, hint.empty() ? nullptr : hint.c_str(), digits ? 2 : 0);
}

void AskChoice(const std::string& title, const std::vector<std::string>& items, std::function<void(int)> done) {
    Modal m;
    m.kind = Modal::LIST, m.title = title, m.items = items, m.choice = std::move(done);
    OpenModal(std::move(m));
}

void AskYesNo(const std::string& title, const std::string& message, const std::string& yes, const std::string& no,
              std::function<void(bool)> done, std::function<bool()> still) {
    g_questions.push_back({title, message, yes, no, std::move(done), 0, std::move(still)});
}

void Toast(const std::string& text) {
    if (aml) aml->ShowToast(false, "%s", text.c_str());
}

bool CopyText(const std::string& text) {
    if (!DialogsAvailable()) return false;  // the clipboard came with the dialogs, in AML 1.5.0
    aml->SetClipboardText(text.c_str());
    return true;
}

void RunAnswers() {
    std::vector<std::unique_ptr<Pending>> ready;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        ready.swap(g_answered);
    }
    for (auto& p : ready) {
        if (p->text) p->text(p->cancelled ? nullptr : &p->answer);
        if (p->choice) p->choice(p->index);
        if (p->confirm) p->confirm(p->yes);
    }
}

}  // namespace coop::ui

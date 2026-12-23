#include "pages/cleo-menu/CleoMenu.h"

#include <algorithm>
#include <string>
#include <vector>

#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/lang/Lang.h"
#include "shared/ui/Dialogs.h"
#include "shared/ui/Ui.h"
#include "shared/ui/widgets/Widgets.h"

namespace coop::cleomenu {

namespace {

using namespace ui::w;

constexpr int kColumns = 2, kLines = 7;

bool g_open = false;
int g_page = 0;
std::vector<cleo::Item> g_items;  // the folder as it was at the window's opening and after a tap

void Close() {
    g_open = false;
    SetCapture(false);
}

bool Swiped() {  // asked every frame: a swipe over a window or in a scene opens nothing after it
    static const auto* cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    static const auto* camera = (const uint8_t*)game::Addr("TheCamera");
    return cleo::Swiped() && !Capturing() && cutscene && !*cutscene && camera && !camera[0x43];  // m_WideScreenOn
}

}  // namespace

void Ended(const std::string& script, cleo::Why why, int command) {
    using enum cleo::Why;
    const char* text = why == COMMAND   ? TR("Скрипт %s остановлен. Он использует команду %04X, которой здесь нет.", "Script %s has stopped. It uses command %04X, which is not available here.")
                       : why == MISTAKE ? TR("Скрипт %s остановлен. В его файле ошибка.", "Script %s has stopped. There is an error in its file.")
                                        : TR("Скрипт %s остановлен. Игра с ним зависала.", "Script %s has stopped. It made the game freeze.");
    ui::Toast(Format(text, script.c_str(), command));
}

void Open() {
    g_open = true;
    g_items = cleo::Menu();
    SetCapture(true);
}

void Draw() {
    if (Swiped() && !cleo::Menu().empty()) Open();
    if (!g_open) return;
    BeginFrame();
    float SW = ui::ScreenW(), SH = ui::ScreenH(), s = SH / 1080.0f;
    float W = std::min(SW * 0.94f, 1560.0f * s), H = SH * 0.9f;
    float x = (SW - W) * 0.5f, y = SH * 0.07f, pad = 50.0f * s, cx = x + pad, cw = W - pad * 2;
    float rowH = 80.0f * s;
    ui::Rect(0, 0, SW, SH, 0x99000000);
    float cy = Panel(x, y, W, H, TR("Скрипты CLEO", "CLEO scripts"));
    float footY = y + H - rowH - 16 * s, lineY = footY - rowH * 0.6f;
    int n = (int)g_items.size(), perPage = kColumns * kLines, pages = std::max(1, (n + perPage - 1) / perPage);
    g_page = std::clamp(g_page, 0, pages - 1);
    float gap = 10 * s, iw = (cw - (kColumns - 1) * 16 * s) / kColumns, ih = std::min(rowH, (lineY - 10 * s - cy) / kLines - gap);
    const cleo::Item* tapped = nullptr;
    bool broke = false;
    for (int i = 0; i < perPage && g_page * perPage + i < n; ++i) {
        const cleo::Item& item = g_items[g_page * perPage + i];
        float ix = cx + (i / kLines) * (iw + 16 * s), iy = cy + (i % kLines) * (ih + gap);
        broke |= item.broke;
        std::string label = item.broke ? "! " + item.name : item.name;
        float size = 0.034f, wide = ui::TextWidth(label, size), room = iw - 40 * s;
        if (Choice(ix, iy, iw, ih, label, false, item.running, wide > room ? size * room / wide : size)) tapped = &item;
    }
    if (broke)
        ui::Text(cx + cw * 0.5f, lineY,
                 TR("Знак «!»: в прошлый раз скрипт не сработал, причина в coop.log.",
                    "\"!\" means the script did not work last time. See coop.log for the reason."), 0.03f,
                 kSaMuted, ui::CENTER);
    float fw = cw * 0.18f;
    if (pages > 1) {
        int step = Selector(cx + cw * 0.5f - fw * 0.75f, footY, fw * 1.5f, rowH, Format(TR("Стр. %d из %d", "Page %d of %d"), g_page + 1, pages));
        g_page = std::clamp(g_page + step, 0, pages - 1);
    }
    bool closing = Item(cx + cw - fw, footY, fw, rowH, TR("Закрыть", "Close"));
    EndFrame();
    if (tapped) {
        closing = !tapped->running;
        cleo::Toggle(tapped->name);
        g_items = cleo::Menu();
    }
    if (closing) Close();
}

}  // namespace coop::cleomenu

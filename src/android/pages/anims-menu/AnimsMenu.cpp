#include "pages/anims-menu/AnimsMenu.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "common/lib/util/Util.h"
#include "features/anims/Anims.h"
#include "features/anims/Packs.h"
#include "features/anims/Preview.h"
#include "shared/lang/Lang.h"
#include "shared/ui/Ui.h"
#include "shared/ui/widgets/Widgets.h"

namespace coop::animsmenu {

namespace {

using namespace ui::w;

bool g_open = false;
int g_kind = 0, g_page = 0;
int g_sel[anims::KINDS] = {};  // each tab's chosen row
int g_tapRow = -1;             // the row tapped last and when: a second tap on it soon plays it
uint64_t g_tapMs = 0;
std::string g_why;
constexpr int kColumns = 2, kRows = 6;

const char* KindName(int k) {
    switch (k) {
    case anims::EMOTION: return TR("Эмоции", "Emotions");
    case anims::POSE: return TR("Позы", "Poses");
    case anims::ACTION: return TR("Действия", "Actions");
    case anims::DANCE: return TR("Танцы", "Dances");
    case anims::PACKS: return TR("Паки", "Packs");
    default: return TR("Вдвоём", "Together");
    }
}

void Close() {
    g_open = false;
    SetCapture(false);
    anims::PreviewHide();
}

}  // namespace

void Open() {
    g_open = true;
    g_why.clear();
    g_tapRow = -1;
    SetCapture(true);
}

void Draw() {
    if (!g_open) return;
    BeginFrame();
    float SW = ui::ScreenW(), SH = ui::ScreenH(), s = SH / 1080.0f;
    float W = std::min(SW * 0.94f, 1560.0f * s), H = SH * 0.9f;
    float x = (SW - W) * 0.5f, y = SH * 0.07f, pad = 50.0f * s, cx = x + pad, cw = W - pad * 2;
    float rowH = 80.0f * s;
    ui::Rect(0, 0, SW, SH, 0x99000000);
    float cy = Panel(x, y, W, H, TR("Анимации", "Animations"));
    float tw = (cw - (float)(anims::KINDS - 1) * 20 * s) / (float)anims::KINDS;
    for (int k = 0; k < anims::KINDS; ++k)
        if (Tab(cx + k * (tw + 20 * s), cy, tw, rowH, KindName(k), g_kind == k, 0.036f)) g_kind = k, g_page = g_sel[k] / (kColumns * kRows), g_tapRow = -1;
    cy += rowH + 20 * s;
    float footY = y + H - rowH - 16 * s;
    // the preview on the right: as tall as the list's room, the list beside it
    float pv = std::min(footY - rowH - 10 * s - cy, cw * 0.36f), px = cx + cw - pv, listW = cw - pv - 30 * s;
    std::vector<const anims::Emote*> list;
    for (const auto& e : anims::kEmotes)  // a pack's rows while its file is loaded (none without the APK's packs)
        if (e.kind == g_kind && (e.kind != anims::PACKS || anims::packs::Ready(e.block))) list.push_back(&e);
    int n = (int)list.size(), perPage = kColumns * kRows, pages = std::max(1, (n + perPage - 1) / perPage);
    g_page = std::clamp(g_page, 0, pages - 1);
    int& sel = g_sel[g_kind];
    sel = n ? std::clamp(sel, 0, n - 1) : 0;
    const anims::Emote* playing = anims::Playing();
    bool play = false;
    float iw = (listW - (kColumns - 1) * 16 * s) / kColumns, ih = rowH * 0.8f;
    for (int i = 0; i < perPage; ++i) {
        int at = g_page * perPage + i;
        if (at >= n) break;
        const anims::Emote* e = list[at];
        float ix = cx + (i % kColumns) * (iw + 16 * s), iy = cy + (i / kColumns) * (ih + 10 * s);
        if (!Choice(ix, iy, iw, ih, English() ? e->en : e->ru, at == sel, playing == e)) continue;
        int row = g_kind * 1000 + at;
        if (at == sel && g_tapRow == row && NowMs() - g_tapMs < 450) play = true;  // tapped twice: played
        sel = at, g_tapRow = row, g_tapMs = NowMs();
    }
    const anims::Emote* chosen = n ? list[sel] : nullptr;
    if (g_kind == anims::PACKS && !n)
        ui::Text(cx + listW * 0.5f, cy + rowH, TR("Паки анимаций не загрузились.", "The animation packs did not load."), 0.032f,
                 kSaMuted, ui::CENTER);
    if (chosen && chosen->pack)  // its pack's title and author under the list, as the PC's window shows them
        for (const auto& p : anims::kPacks)
            if (!strcmp(p.file, chosen->pack))
                ui::Text(cx, cy + kRows * (rowH * 0.8f + 10 * s) + 6 * s, Format("%s · %s", English() ? p.en : p.ru, p.author),
                         0.03f, kSaMuted);

    // the preview: a copy of CJ playing the chosen one (a pair with the nearest other player's), turned by a finger across it
    float t = std::max(1.0f, s * 2);
    ui::Rect(px, cy, px + pv, cy + pv, 0xFF0C1117);
    if (void* tex = anims::PreviewTexture()) ui::Image(px, cy, px + pv, cy + pv, tex);
    ui::Rect(px, cy, px + pv, cy + t, kSaLine), ui::Rect(px, cy + pv - t, px + pv, cy + pv, kSaLine);
    ui::Rect(px, cy, px + t, cy + pv, kSaLine), ui::Rect(px + pv - t, cy, px + pv, cy + pv, kSaLine);
    if (float dx = DragX(px, cy, pv, pv)) anims::PreviewTurn(dx / s * 0.01f);
    anims::PreviewEmote(chosen, pv);

    if (!g_why.empty()) ui::Text(cx + cw * 0.5f, footY - rowH * 0.6f, g_why, 0.03f, kSaRed, ui::CENTER);
    float fw = cw * 0.18f;
    if (Item(cx, footY, fw, rowH, TR("Включить", "Play"), chosen != nullptr)) play = true;
    if (Item(cx + fw + 16 * s, footY, fw * 0.7f, rowH, TR("Стоп", "Stop"), playing != nullptr)) anims::Stop();
    int step = Selector(cx + cw * 0.5f - fw * 0.75f, footY, fw * 1.5f, rowH, Format(TR("Стр. %d из %d", "Page %d of %d"), g_page + 1, pages));
    g_page = std::clamp(g_page + step, 0, pages - 1);
    bool closing = Item(cx + cw - fw, footY, fw, rowH, TR("Закрыть", "Close"));
    EndFrame();
    // the player sees CJ play it (a pair: the other player is asked first)
    if (play && chosen && anims::Play(*chosen, g_why)) g_why.clear(), closing = true;
    if (closing) Close();
}

}  // namespace coop::animsmenu

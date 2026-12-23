#include "pages/skins-menu/SkinsMenu.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "common/lib/util/Util.h"
#include "entities/skin/OwnSkins.h"
#include "features/anims/Preview.h"
#include "features/skins/SkinList.h"
#include "features/skins/Skins.h"
#include "shared/config/Config.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/ui/Ui.h"
#include "shared/ui/widgets/Widgets.h"

namespace coop::skinsmenu {

namespace {

using namespace ui::w;

constexpr int PACKS = skins::GROUPS, OWN = skins::GROUPS + 1, TABS = skins::GROUPS + 2;
bool g_open = false;
int g_group = 0, g_page = 0, g_pack = 0;
int g_sel[TABS] = {};       // each tab's chosen row (the packs' tab: in the pack shown)
int g_tapRow = -1;          // the row tapped last and when: a second tap on it soon puts it on
uint64_t g_tapMs = 0;
std::string g_note;         // why a skin was not put on, for a while
uint64_t g_noteUntil = 0;
std::string g_failKey, g_failWhy;  // a skin of the files that would not load (not tried again while it stays chosen)
int g_shown = -1;           // the model the preview shows
constexpr int kColumns = 2, kRows = 6;

const char* GroupName(int g) {
    switch (g) {
    case skins::MEN: return TR("Мужчины", "Men");
    case skins::WOMEN: return TR("Женщины", "Women");
    case skins::GANGS: return TR("Банды", "Gangs");
    case skins::SERVICE: return TR("Службы", "Services");
    case PACKS: return TR("Паки", "Packs");
    case OWN:
    default: return TR("Свои", "My own");
    }
}

struct Row {
    std::string label, key;  // key: a pack's or own skin's, empty for the game's
    int model = 0;
};

std::vector<Row> RowsOf(int g, const std::vector<std::string>& packs, int pack) {
    std::vector<Row> out;
    if (g < skins::GROUPS) {
        for (const auto& s : skins::kStandard)
            if (s.group == g && game::ModelExists(s.model)) out.push_back({Format("%s (%d)", s.name, s.model), "", s.model});
        return out;
    }
    if (g == PACKS && packs.empty()) return out;
    for (const std::string& key : skins::SkinsOf(g == PACKS ? packs[pack] : ""))
        out.push_back({skins::ShownName(key), key, 0});
    return out;
}

bool IsWorn(const Row& r, int worn, const std::string& wornKey) { return r.key.empty() ? worn == r.model && wornKey.empty() : wornKey == r.key; }

// the coop folder as the player finds it on the phone: from Android/ on, or the open folder the launcher copies from
std::string FolderShown(const char* sub) {
    std::string dir = Cfg().dir;
    size_t at = dir.find("Android/");
    if (at != std::string::npos) dir = dir.substr(at);
    if (at != std::string::npos && Cfg().openFolder) dir.insert(strlen("Android"), "_unprotected");
    return dir + "/" + sub;
}

// the worn skin chosen in its tab (and its pack) as the window opens
void ChooseWorn() {
    int worn = skins::Worn();
    std::string wornKey = skins::WornKey();
    if (worn <= 0) return;
    std::vector<std::string> packs = skins::Packs();
    for (int g = 0; g < TABS; ++g)
        for (int p = 0; p < (g == PACKS ? (int)packs.size() : 1); ++p) {
            auto rows = RowsOf(g, packs, p);
            for (int i = 0; i < (int)rows.size(); ++i)
                if (IsWorn(rows[i], worn, wornKey)) {
                    g_group = g, g_sel[g] = i, g_page = i / (kColumns * (g == PACKS ? kRows - 1 : kRows));
                    if (g == PACKS) g_pack = p;
                    return;
                }
        }
}

void Close() {
    g_open = false;
    SetCapture(false);
    anims::PreviewHide();  // its body first: then the skins tried on and taken off go out of memory
    g_shown = -1;
    skins::LetUnusedGo();
}

void PutOn(const Row& r) {
    if (r.key.empty()) {
        skins::Wear(r.model);
    } else if (std::string no = skins::WearKey(r.key); !no.empty()) {
        g_note = no, g_noteUntil = NowMs() + 6000;
    }
}

}  // namespace

void Open() {
    g_open = true;
    g_noteUntil = 0;
    g_tapRow = -1;
    g_failKey.clear();
    skins::Rescan();  // files put into the folders meanwhile
    ChooseWorn();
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
    float cy = Panel(x, y, W, H, TR("Скины", "Skins"));
    float tw = (cw - (TABS - 1) * 12 * s) / TABS;
    for (int g = 0; g < TABS; ++g)
        if (Tab(cx + g * (tw + 12 * s), cy, tw, rowH, GroupName(g), g_group == g, 0.032f)) g_group = g, g_page = g_sel[g] / (kColumns * kRows), g_tapRow = -1;
    cy += rowH + 20 * s;
    float footY = y + H - rowH - 16 * s, markY = footY - rowH * 1.9f;
    // the preview on the right: as tall as the list's room, the list beside it
    float pv = std::min(markY - 10 * s - cy, cw * 0.36f), px = cx + cw - pv, listW = cw - pv - 30 * s;
    std::vector<std::string> packs = g_group == PACKS ? skins::Packs() : std::vector<std::string>();
    g_pack = packs.empty() ? 0 : std::clamp(g_pack, 0, (int)packs.size() - 1);
    float ly = cy;
    int rows = kRows;
    if (g_group == PACKS && !packs.empty()) {  // the pack chosen with the arrows, its skins below
        int turn = Selector(cx, ly, listW, rowH * 0.85f, skins::PackTitle(packs[g_pack]));
        if (turn) g_pack = (g_pack + turn + (int)packs.size()) % (int)packs.size(), g_page = 0, g_sel[PACKS] = 0, g_tapRow = -1;
        ly += rowH + 10 * s;
        rows = kRows - 1;
    }
    auto list = RowsOf(g_group, packs, g_pack);
    int n = (int)list.size(), perPage = kColumns * rows, pages = std::max(1, (n + perPage - 1) / perPage);
    g_page = std::clamp(g_page, 0, pages - 1);
    int& sel = g_sel[g_group];
    sel = n ? std::clamp(sel, 0, n - 1) : 0;
    std::string why = skins::WhyNot();
    int worn = skins::Worn();
    std::string wornKey = skins::WornKey();
    bool wear = false;
    float iw = (listW - (kColumns - 1) * 16 * s) / kColumns, ih = rowH * 0.8f;
    for (int i = 0; i < perPage; ++i) {
        int at = g_page * perPage + i;
        if (at >= n) break;
        const Row& r = list[at];
        float ix = cx + (i % kColumns) * (iw + 16 * s), iy = ly + (i / kColumns) * (ih + 10 * s);
        if (!Choice(ix, iy, iw, ih, r.label, at == sel, IsWorn(r, worn, wornKey))) continue;
        int row = g_group * 100000 + g_pack * 1000 + at;
        if (at == sel && g_tapRow == row && NowMs() - g_tapMs < 450) wear = true;  // tapped twice: put on
        sel = at, g_tapRow = row, g_tapMs = NowMs();
    }
    if (list.empty() && g_group >= PACKS) {
        std::vector<std::string> hint = {TR("В этой сборке нет паков скинов.", "This build has no skin packs.")};
        if (g_group != PACKS) {
            hint = {TR("Положите файлы .dff и .txd с одинаковым именем в папку",
                       "Put a .dff and a .txd with the same name into the folder"), FolderShown("skins")};
            if (Cfg().openFolder) hint.push_back(TR("и перезапустите игру.", "and restart the game."));
        }
        float size = 0.03f, hy = ly + rowH;
        for (const auto& line : hint)
            while (size > 0.018f && ui::TextWidth(line, size) > listW) size -= 0.001f;
        for (const auto& line : hint) ui::Text(cx + listW * 0.5f, hy, line, size, kSaMuted, ui::CENTER), hy += ui::LineHeight(size);
    }

    // the preview: the chosen model standing, turned by a finger across it; a skin of the files is loaded to be shown
    const Row* chosen = n ? &list[sel] : nullptr;
    std::string broken;
    int model = -1;
    if (chosen && chosen->key.empty()) {
        model = chosen->model;
    } else if (chosen && chosen->key == g_failKey) {
        broken = g_failWhy;
    } else if (chosen) {
        model = skin::OwnModel(chosen->key, &broken);
        if (model <= 0) g_failKey = chosen->key, g_failWhy = broken;
    }
    float t = std::max(1.0f, s * 2);
    ui::Rect(px, cy, px + pv, cy + pv, 0xFF0C1117);
    if (void* tex = model > 0 ? anims::PreviewTexture() : nullptr) ui::Image(px, cy, px + pv, cy + pv, tex);
    else if (!broken.empty()) ui::Text(px + pv * 0.5f, cy + pv * 0.45f, broken, 0.028f, kSaRed, ui::CENTER);
    ui::Rect(px, cy, px + pv, cy + t, kSaLine), ui::Rect(px, cy + pv - t, px + pv, cy + pv, kSaLine);
    ui::Rect(px, cy, px + t, cy + pv, kSaLine), ui::Rect(px + pv - t, cy, px + pv, cy + pv, kSaLine);
    if (float dx = DragX(px, cy, pv, pv)) anims::PreviewTurn(dx / s * 0.01f);
    if (model > 0) anims::PreviewModel(model, pv);
    // the skin shown before goes out of memory now that its body is freed (the PC's: the packs' list took 200 MB more)
    if (model > 0 && model != std::exchange(g_shown, model)) skins::LetUnusedGo(chosen ? chosen->key : "");

    std::string note = NowMs() < g_noteUntil ? g_note : why;
    if (!note.empty()) ui::Text(cx + cw * 0.5f, footY - rowH * 0.6f, note, 0.03f, kSaRed, ui::CENTER);
    // our mark on the others' radar and our nickname over CJ there: in this colour (the PC's F9 choice)
    static const char* const kColours[] = {"", "red", "green", "blue", "white", "yellow"};
    static const char* const kRu[] = {"обычный (синий)", "красный", "зелёный", "синий", "белый", "жёлтый"};
    static const char* const kEn[] = {"default (blue)", "red", "green", "blue", "white", "yellow"};
    int now = 0;
    for (int i = 0; i < 6; ++i)
        if (Cfg().markColour == kColours[i]) now = i;
    int turn = Selector(cx + cw * 0.5f - cw * 0.25f, markY, cw * 0.5f, rowH * 0.85f,
                        Format(TR("Цвет метки: %s", "Marker colour: %s"), TR(kRu[now], kEn[now])));
    if (turn) {
        Cfg().markColour = kColours[(now + turn + 6) % 6];
        Cfg().Save();
    }
    float fw = cw * 0.18f;
    if (Item(cx, footY, fw, rowH, TR("Надеть", "Wear"), why.empty() && model > 0)) wear = true;
    if (Item(cx + fw + 16 * s, footY, fw * 0.7f, rowH, "CJ", why.empty() && worn != 0, worn == 0)) skins::Wear(0);
    int step = Selector(cx + cw * 0.5f - fw * 0.75f, footY, fw * 1.5f, rowH, Format(TR("Стр. %d из %d", "Page %d of %d"), g_page + 1, pages));
    g_page = std::clamp(g_page + step, 0, pages - 1);
    bool closing = Item(cx + cw - fw, footY, fw, rowH, TR("Закрыть", "Close"));
    if (wear && chosen && model > 0 && why.empty()) PutOn(*chosen);
    EndFrame();
    if (closing) Close();
}

}  // namespace coop::skinsmenu

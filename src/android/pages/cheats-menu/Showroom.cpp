#include "pages/cheats-menu/Showroom.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "common/lib/util/Util.h"
#include "features/anims/Preview.h"
#include "features/cheats/Cheats.h"
#include "pages/cheats-menu/VehicleList.h"
#include "shared/game/Game.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/ui/Ui.h"
#include "shared/ui/widgets/Widgets.h"

namespace coop::cheatsmenu {

namespace {

using namespace ui::w;

// the studio's greys and the showroom's own colours over them (ARGB)
constexpr uint32_t kGround = 0xFFB3B9C0;   // as the studio's wall's foot (features/anims/Preview)
constexpr uint32_t kInk = 0xFF242A31;      // dark text on the light studio
constexpr uint32_t kGlass = 0xB81A2027;    // the dark round buttons
constexpr uint32_t kChosen = 0xFF2F6DB5;   // the chosen kind, the chosen picture's frame
constexpr uint32_t kGo = 0xFF2E7D32, kOff = 0xFF4A5058, kBad = 0xFFC62828;

// The list by the kind its model is of (CVehicleModelInfo +0x6C: 0 a car, 1 a monster truck, 2 a quad, 3 a helicopter,
// 4 a plane, 5 a boat, 9 a bike, 10 a bicycle), each kind by name
enum Group { CARS, BIKES, BOATS, PLANES, HELIS, GROUPS };
const char* GroupName(int g) {
    switch (g) {
    case CARS: return TR("Машины", "Cars");
    case BIKES: return TR("Мотоциклы", "Bikes");
    case BOATS: return TR("Лодки", "Boats");
    case PLANES: return TR("Самолёты", "Planes");
    default: return TR("Вертолёты", "Helicopters");
    }
}
void* InfoOf(int model) {
    static auto* infos = (void* const*)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    return infos && game::ModelExists(model) ? infos[model] : nullptr;
}
int GroupOf(int model) {
    void* info = InfoOf(model);
    switch (info ? game::Field<int32_t>(info, 0x6C) : -1) {
    case 0: case 1: return CARS;
    case 2: case 9: case 10: return BIKES;
    case 5: return BOATS;
    case 4: return PLANES;
    case 3: return HELIS;
    default: return -1;  // a train or a trailer by a mod's data, or no such model
    }
}
const std::vector<const VehicleName*>& ListOf(int g) {
    static std::vector<const VehicleName*> lists[GROUPS];
    static bool made = false;
    if (!made) {
        made = true;
        for (const VehicleName& v : kVehicles)
            if (int k = GroupOf(v.model); k >= 0) lists[k].push_back(&v);
        for (auto& l : lists) std::sort(l.begin(), l.end(), [](const VehicleName* a, const VehicleName* b) { return std::string(a->name) < b->name; });
    }
    return lists[g];
}
const char* NameOfModel(int model) {
    for (const VehicleName& v : kVehicles)
        if (v.model == model) return v.name;
    return "";
}

// "5 передач": the Russian count's form
const char* Gears(int n) {
    if (English()) return n == 1 ? "gear" : "gears";
    int t = n % 100, u = n % 10;
    return (t >= 11 && t <= 14) || u == 0 || u >= 5 ? "передач" : u == 1 ? "передача" : "передачи";
}

// Its handling as the game has it (mod_HandlingManager +0x14, 0xE0 each, by the byte at CVehicleModelInfo +0x7A:
// CAutomobile's constructor of this build; tHandlingData: the mass +0x04, the drive +0x74 '4', 'F' or 'R', the gears
// +0x76, the top speed +0x88 in the game's units of 180 km/h, as cHandlingDataMgr::ConvertDataToGameUnits worked it out
// from the file's, the drag against the engine). The manager's 50724 bytes are the PC's cHandlingDataMgr's.
std::string HandlingLine(int model, int group) {
    static auto* manager = (const uint8_t*)game::Addr("mod_HandlingManager");
    void* info = InfoOf(model);
    int id = info ? game::Field<uint8_t>(info, 0x7A) : 255;
    if (!manager || id >= 210) return {};
    const uint8_t* h = manager + 0x14 + id * 0xE0;
    float mass = *(const float*)(h + 0x04), top = *(const float*)(h + 0x88) * 180.0f;
    char drive = (char)h[0x74];
    int gears = h[0x76];
    std::string line;
    if (group == CARS || group == BIKES) {
        line = drive == '4'   ? TR("Полный привод", "All-wheel drive")
               : drive == 'F' ? TR("Передний привод", "Front-wheel drive")
                              : TR("Задний привод", "Rear-wheel drive");
    }
    auto add = [&line](const std::string& part) { line += (line.empty() ? "" : "   ·   ") + part; };
    if (mass > 0.0f && mass < 1e6f) add(Format(TR("%d кг", "%d kg"), (int)std::lround(mass)));
    // a boat's, a plane's or a helicopter's top speed there is no speed of its (the file's 190 and 200 for each, worked
    // out against a car's engine: the Dodo "up to 47 km/h", 01.12)
    if ((group == CARS || group == BIKES) && top > 1.0f && top < 2000.0f)
        add(Format(TR("до %d км/ч", "up to %d km/h"), (int)std::lround(top)));
    if ((group == CARS || group == BIKES) && gears > 0 && gears <= 6) add(Format("%d %s", gears, Gears(gears)));
    return line;
}

uint32_t PaletteColour(int index) {  // CVehicleModelInfo::ms_vehicleColourTable: 128 RwRGBA
    static auto* table = (const uint8_t*)game::Addr("_ZN17CVehicleModelInfo21ms_vehicleColourTableE");
    if (!table || index < 0 || index >= 128) return 0xFF000000;
    const uint8_t* c = table + index * 4;
    return 0xFF000000u | (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
}

int g_group = CARS, g_sel[GROUPS] = {};
int g_colour = 0, g_colourFor = -1;  // the chosen colour variation, of that model
float g_strip = 0, g_stripSpeed = 0;  // the strip's scroll (pixels of its content left of its left edge) and its glide
bool g_follow = true;                 // the strip goes to the chosen one (after an arrow, a kind, a tap)
uint64_t g_lastMs = 0;

// a round dark button with an arrow (dir -1 left, +1 right) or a cross (dir 0); true when tapped
bool RoundButton(float cx, float cy, float r, int dir, float s) {
    bool down = Pressed(cx - r, cy - r, r * 2, r * 2);
    ui::Disc(cx, cy, r, down ? 0xE02F3A46 : kGlass);
    float a = r * 0.36f, t = std::max(2.0f, 5.0f * s);
    if (dir == 0) {
        ui::Line(cx - a, cy - a, cx + a, cy + a, t, kText);
        ui::Line(cx - a, cy + a, cx + a, cy - a, t, kText);
    } else {
        float tip = cx + dir * a * 0.7f, tail = cx - dir * a * 0.5f;
        ui::Line(tail, cy - a, tip, cy, t, kText);
        ui::Line(tip, cy, tail, cy + a, t, kText);
    }
    return Tapped(cx - r * 1.2f, cy - r * 1.2f, r * 2.4f, r * 2.4f);
}

}  // namespace

bool DrawShowroom(const std::string& why) {
    float W = ui::ScreenW(), H = ui::ScreenH(), s = H / 1080.0f;
    float dt = std::clamp((float)(NowMs() - g_lastMs) / 1000.0f, 0.0f, 0.1f);
    g_lastMs = NowMs();
    const auto& list = ListOf(g_group);
    int n = (int)list.size();
    int& sel = g_sel[g_group];
    sel = n ? std::clamp(sel, 0, n - 1) : 0;

    // its name large at the top right, right of the kinds or under them where it does not fit there (01.12 it lay over
    // "Helicopters"). In the mod's own font: the game's menu font has a black edge, dark letters on the light studio ran
    // into a blot (01.12)
    const VehicleName* chosen = n ? list[sel] : nullptr;
    float pillH = 64 * s, kindsEnd = 28 * s;
    for (int g = 0; g < GROUPS; ++g) kindsEnd += ui::TextWidth(Format("%s  %d", GroupName(g), (int)ListOf(g).size()), 0.03f) + 56 * s;
    float nameRight = W - 124 * s, nameY = 22 * s, nameSize = 0.06f, nameRoom = nameRight - kindsEnd - 24 * s;
    float nameWide = chosen ? ui::TextWidth(chosen->name, nameSize) : 0.0f;
    bool nameUnder = nameWide > nameRoom;
    if (nameUnder) nameY = 28 * s + pillH + 12 * s, nameRoom = W * 0.45f;
    if (nameWide > nameRoom) nameSize *= nameRoom / nameWide, nameWide = nameRoom;

    // the layout: the black line at the foot, the strip over it, the vehicle's room between the top's buttons (and the
    // name under them) and the strip's status line
    float band = 96 * s, tileH = 104 * s, tileW = tileH * 2, gap = 14 * s;
    float top = nameUnder ? nameY + ui::LineHeight(nameSize) + 14 * s : 150 * s;
    float stripY = H - band - tileH - 24 * s, bottom = stripY - 66 * s, side = 132 * s;
    float cy = (top + bottom) * 0.5f;
    // the picture centred on the vehicle's room and as tall as reaches the line at the foot (its top past the screen's)
    float hy = std::max(cy, H - band - cy), hx = W * 0.5f;

    ui::Rect(0, 0, W, H, kGround);
    if (void* tex = n ? anims::PreviewTexture() : nullptr) ui::Image(W * 0.5f - hx, cy - hy, W * 0.5f + hx, cy + hy, tex);
    int model = chosen ? chosen->model : -1;
    if (model != g_colourFor) g_colourFor = model, g_colour = 0;
    uint8_t colour[4] = {};
    anims::CarVariation(model, g_colour, colour);
    if (chosen) anims::PreviewVehicle(model, colour, hx * 2, hy * 2, (W * 0.5f - side) / hx, (bottom - top) * 0.5f / hy);
    // a finger across the vehicle turns it
    if (float dx = DragX(side, top, W - side * 2, bottom - top)) anims::PreviewTurn(dx / s * 0.008f);

    // the kinds at the top left
    float px = 28 * s;
    for (int g = 0; g < GROUPS; ++g) {
        std::string label = Format("%s  %d", GroupName(g), (int)ListOf(g).size());
        float w = ui::TextWidth(label, 0.03f) + 44 * s;
        bool on = g == g_group, down = Pressed(px, 28 * s, w, pillH);
        ui::Pill(px, 28 * s, px + w, 28 * s + pillH, on ? kChosen : down ? 0xE02F3A46 : kGlass);
        ui::Text(px + w * 0.5f, 28 * s + (pillH - ui::LineHeight(0.03f)) * 0.5f, label, 0.03f, on ? 0xFFFFFFFF : kText, ui::CENTER);
        if (Tapped(px, 28 * s, w, pillH) && g != g_group) g_group = g, g_follow = true, g_stripSpeed = 0;
        px += w + 12 * s;
    }
    bool closing = RoundButton(W - 62 * s, 60 * s, 38 * s, 0, s);

    // the name; its colours under it, or on its line left of it when it is under the kinds
    if (chosen) {
        ui::Text(nameRight, nameY, chosen->name, nameSize, kInk, ui::RIGHT);
        int variations = anims::CarVariations(model);
        float r = 22 * s, step = 60 * s, sy = nameY + ui::LineHeight(nameSize) + 34 * s, sx = nameRight - r;
        if (nameUnder) sy = nameY + ui::LineHeight(nameSize) * 0.5f, sx = nameRight - nameWide - 36 * s - r;
        for (int i = variations - 1; i >= 0 && sx > r * 2; --i, sx -= step) {
            uint8_t c[4];
            anims::CarVariation(model, i, c);
            if (i == g_colour) ui::Disc(sx, sy, r * 1.32f, kInk);
            ui::Disc(sx, sy, r, PaletteColour(c[0]));
            ui::Disc(sx, sy, r * 0.42f, PaletteColour(c[1]));
            if (Tapped(sx - step * 0.5f, sy - step * 0.5f, step, step)) g_colour = i;
        }
    }

    // the arrows for the one before and after
    int step = 0;
    if (n > 1 && RoundButton(64 * s, cy, 46 * s, -1, s)) step = -1;
    if (n > 1 && RoundButton(W - 64 * s, cy, 46 * s, 1, s)) step = 1;
    if (step) sel = (sel + step + n) % n, g_follow = true, g_stripSpeed = 0;

    // the strip: the kind's vehicles' pictures, slid by a finger (gliding on after it), a tap choosing one
    float x0 = 24 * s, x1 = W - 24 * s, pitch = tileW + gap, content = n * pitch - gap;
    float most = std::max(0.0f, content - (x1 - x0));
    float slide = DragX(x0, stripY, x1 - x0, tileH);
    bool held = Pressed(x0, stripY, x1 - x0, tileH);
    if (held) {
        g_strip -= slide, g_follow = false;
        if (dt > 0) g_stripSpeed = g_stripSpeed * 0.5f + (-slide / dt) * 0.5f;
    } else if (g_follow) {
        float goal = std::clamp(sel * pitch + tileW * 0.5f - (x1 - x0) * 0.5f, 0.0f, most);
        g_strip += (goal - g_strip) * (1.0f - std::exp(-dt * 10.0f));
    } else if (g_stripSpeed != 0.0f) {
        g_strip += g_stripSpeed * dt;
        g_stripSpeed *= std::exp(-dt * 4.0f);
        if (std::fabs(g_stripSpeed) < 5.0f) g_stripSpeed = 0.0f;
    }
    g_strip = std::clamp(g_strip, 0.0f, most);
    int first = std::max(0, (int)(g_strip / pitch)), last = std::min(n - 1, (int)((g_strip + x1 - x0) / pitch));
    if (chosen) anims::PreviewThumb(model);  // the chosen one's picture first, then from it outward, a few past the edges
    for (int d = 1; n && d < n; ++d)
        for (int i : {sel - d, sel + d})
            if (i >= std::max(0, first - 2) && i <= std::min(n - 1, last + 2)) anims::PreviewThumb(list[i]->model);
    for (int i = first; i <= last; ++i) {
        float tx = x0 + i * pitch - g_strip;
        float a = std::max(tx, x0), b = std::min(tx + tileW, x1);
        if (b <= a) continue;
        void* tex = anims::PreviewThumb(list[i]->model);
        ui::Rect(a, stripY, b, stripY + tileH, 0x40000000);
        if (tex && a == tx && b == tx + tileW) ui::Image(tx, stripY, tx + tileW, stripY + tileH, tex);
        if (!tex || a != tx || b != tx + tileW) {  // loading, or cut by the strip's edge: its name
            float size = std::min(0.026f, 0.026f * (tileW * 0.9f) / std::max(1.0f, ui::TextWidth(list[i]->name, 0.026f)));
            ui::Text((a + b) * 0.5f, stripY + (tileH - ui::LineHeight(size)) * 0.5f, list[i]->name, size, kInk, ui::CENTER);
        }
        if (i == sel) {
            float t = std::max(2.0f, 4 * s);
            ui::Rect(a, stripY - t, b, stripY, kChosen), ui::Rect(a, stripY + tileH, b, stripY + tileH + t, kChosen);
            if (a == tx) ui::Rect(a - t, stripY - t, a, stripY + tileH + t, kChosen);
            if (b == tx + tileW) ui::Rect(b, stripY - t, b + t, stripY + tileH + t, kChosen);
        }
        if (Tapped(a, stripY, b - a, tileH)) sel = i, g_follow = true, g_stripSpeed = 0;
    }

    // what became of the last one put down (for 6 s), else why none can be
    static cheats::Spawned seen = cheats::Spawned::NONE;
    static uint64_t seenMs = 0;
    int put = -1;
    cheats::Spawned done = cheats::LastSpawn(put);
    if (done != seen) seen = done, seenMs = NowMs();
    if (NowMs() - seenMs > 6000) done = cheats::Spawned::NONE;
    std::string note = why;
    uint32_t noteColour = kBad;
    if (note.empty() && done == cheats::Spawned::PUT) note = Format(TR("Поставлено: %s", "Put down: %s"), NameOfModel(put)), noteColour = kGo;
    if (note.empty() && done == cheats::Spawned::INDOORS) note = TR("В помещении транспорт не ставится.", "No vehicle can be put down indoors.");
    if (note.empty() && done == cheats::Spawned::FAILED) note = Format(TR("Не удалось поставить %s.", "%s could not be put down."), NameOfModel(put));
    if (!note.empty()) ui::Text(W * 0.5f, stripY - 52 * s, note, 0.03f, noteColour, ui::CENTER);

    // the black line at the foot: its handling, where it is in the list, "Put down"
    ui::Rect(0, H - band, W, H, 0xF00E1216);
    float lineY = H - band + (band - ui::LineHeight(0.032f)) * 0.5f;
    if (chosen) ui::Text(36 * s, lineY, HandlingLine(model, g_group), 0.032f, kText);
    float bw = 330 * s, bx = W - bw - 24 * s, by = H - band + 14 * s, bh = band - 28 * s;
    if (n) ui::Text(bx - 30 * s, lineY, Format("%d / %d", sel + 1, n), 0.032f, kSaMuted, ui::RIGHT);
    bool can = why.empty() && chosen;
    bool down = can && Pressed(bx, by, bw, bh);
    ui::Pill(bx, by, bx + bw, by + bh, !can ? kOff : down ? 0xFF3C9A40 : kGo);
    ui::Text(bx + bw * 0.5f, by + (bh - ui::LineHeight(0.034f)) * 0.5f, TR("Поставить", "Put down"), 0.034f, 0xFFFFFFFF, ui::CENTER);
    if (can && Tapped(bx, by, bw, bh)) cheats::SpawnVehicle(model, colour), seen = cheats::Spawned::NONE;  // its line again
    return closing;
}

}  // namespace coop::cheatsmenu

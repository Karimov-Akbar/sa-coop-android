#include "pages/cheats-menu/CheatsMenu.h"

#include <algorithm>
#include <string>
#include <vector>

#include "common/lib/util/Util.h"
#include "features/anims/Preview.h"
#include "features/cheats/Cheats.h"
#include "pages/cheats-menu/Showroom.h"
#include "shared/lang/Lang.h"
#include "shared/ui/Ui.h"
#include "shared/ui/widgets/Widgets.h"

namespace coop::cheatsmenu {

namespace {

using namespace ui::w;

enum Kind { PLAYER, WEAPONS, VEHICLES, ALL_VEHICLES, TRAFFIC, WEATHER, PEOPLE, KINDS };

struct Row {
    Kind kind;
    int here;  // this build's number (features/cheats), its CheatLabel beside it
    const char* ru;
    const char* en;
};

// The PC's cheats and the phone's own fourth weapon set and gambler. Not the phone's debug ones (4-9, 100-110), the
// empty Predator (67), nor the pimping's and the taxis' switches (98, 99): rewards of side jobs that the save keeps.
const Row kRows[] = {
    {PLAYER, 10, "Здоровье, броня и 250 000 $", "Health, armour and $250,000"},  // MONEYARMOURHEALTH
    {PLAYER, 69, "Бесконечное здоровье", "Infinite health"},                     // BULLETPROOF
    {PLAYER, 70, "Бесконечный кислород", "Infinite oxygen"},                     // SCUBA
    {PLAYER, 76, "Никогда не голоден", "Never hungry"},                          // NOFOOD
    {PLAYER, 68, "Высокий прыжок", "Mega jump"},                                 // HIGHJUMP
    {PLAYER, 75, "Мега-удар", "Mega punch"},                                     // SUPERPUNCH
    {PLAYER, 79, "Адреналин", "Adrenaline"},                                     // ADRENALINE
    {PLAYER, 89, "Максимум выносливости", "Max stamina"},                        // STAMINA
    {PLAYER, 44, "Максимум мышц", "Max muscle"},                                 // MUSCLE
    {PLAYER, 43, "Толстый", "Fat"},                                              // FAT
    {PLAYER, 46, "Худой", "Skinny"},                                             // SKINNY
    {PLAYER, 87, "Максимум уважения", "Max respect"},                            // RESPECT
    {PLAYER, 88, "Максимум привлекательности", "Max sex appeal"},                // SEXAPPEAL
    {PLAYER, 91, "Максимум навыков вождения", "Max driving skills"},             // VEHICLESKILLS
    {PLAYER, 45, "Максимум навыка в казино", "Max gambling skill"},              // THEGAMBLER
    {PLAYER, 11, "Розыск: +2 звезды", "Wanted level: +2 stars"},                 // WANTEDLEVELUP
    {PLAYER, 12, "Снять розыск", "Clear the wanted level"},                      // WANTEDLEVELDOWN
    {PLAYER, 74, "Шесть звёзд розыска", "Six wanted stars"},                     // WANTED
    {PLAYER, 73, "Никогда не разыскивают", "Never wanted"},                      // NOTWANTED
    {PLAYER, 36, "Самоубийство", "Suicide"},                                     // SUICIDE

    {WEAPONS, 0, "Оружие: набор 1", "Weapon set 1"},                             // WEAPON1
    {WEAPONS, 1, "Оружие: набор 2", "Weapon set 2"},                             // WEAPON2
    {WEAPONS, 2, "Оружие: набор 3", "Weapon set 3"},                             // WEAPON3
    {WEAPONS, 3, "Оружие: набор 4", "Weapon set 4"},                             // WEAPON4
    {WEAPONS, 80, "Бесконечные патроны", "Infinite ammo"},                       // AMMO
    {WEAPONS, 90, "Максимум навыков оружия", "Max weapon skills"},               // WEAPONSKILLS
    {WEAPONS, 81, "Прицел из машины", "Full aiming while driving"},              // DRIVEBY
    {WEAPONS, 71, "Парашют", "Parachute"},                                       // PARACHUTE
    {WEAPONS, 72, "Реактивный ранец", "Jetpack"},                                // JETPACK

    {VEHICLES, 24, "Танк Rhino", "Rhino tank"},                                  // TANK
    {VEHICLES, 25, "Bloodring Banger", "Bloodring Banger"},                      // STOCKCAR
    {VEHICLES, 26, "Rancher", "Rancher"},                                        // STOCKCAR2
    {VEHICLES, 27, "Hotring Racer A", "Hotring Racer A"},                        // STOCKCAR3
    {VEHICLES, 28, "Hotring Racer B", "Hotring Racer B"},                        // STOCKCAR4
    {VEHICLES, 29, "Катафалк Romero", "Romero hearse"},                          // HEARSE
    {VEHICLES, 30, "Лимузин Stretch", "Stretch limo"},                           // LOVEFIST
    {VEHICLES, 31, "Мусоровоз Trashmaster", "Trashmaster"},                      // TRASHMASTER
    {VEHICLES, 32, "Гольфкар Caddy", "Caddy"},                                   // GOLFCART
    {VEHICLES, 93, "Квадроцикл", "Quad"},                                        // QUAD
    {VEHICLES, 97, "Монстр-трак", "Monster truck"},                              // MONSTERTRUCK
    {VEHICLES, 94, "Бензовоз с цистерной", "Tanker with a trailer"},             // TANKER
    {VEHICLES, 95, "Бульдозер Dozer", "Dozer"},                                  // DOZER
    {VEHICLES, 59, "Ховеркрафт Vortex", "Vortex hovercraft"},                    // VORTEX
    {VEHICLES, 92, "Вертолёт Hunter", "Hunter helicopter"},                      // APACHE
    {VEHICLES, 58, "Самолёт Hydra", "Hydra jet"},                                // FLYBOY
    {VEHICLES, 96, "Самолёт Stuntplane", "Stuntplane"},                          // STUNTPLANE

    {TRAFFIC, 33, "Взорвать все машины", "Blow up all cars"},                    // BLOWUPCARS
    {TRAFFIC, 34, "Невидимые машины", "Invisible cars"},                         // ONLYRENDERWHEELS
    {TRAFFIC, 35, "Идеальное управление", "Perfect handling"},                   // STRONGGRIP
    {TRAFFIC, 61, "Нитро у всех машин", "All cars have nitro"},                  // NITRO
    {TRAFFIC, 56, "Машины летают", "Cars fly"},                                  // FLYINGCARS
    {TRAFFIC, 42, "Лодки летают", "Boats fly"},                                  // FLYINGFISH
    {TRAFFIC, 41, "Машины ездят по воде", "Cars drive on water"},                // BACKTOTHEFUTURE
    {TRAFFIC, 57, "Высокий прыжок на велосипеде", "Huge bunny hop"},             // CJPHONEHOME
    {TRAFFIC, 60, "Таран взрывает машины", "Cars you hit explode"},              // VEHICLEOFDEATH
    {TRAFFIC, 62, "Машины отлетают от удара", "Cars float away when hit"},       // SUPERPOWERCAR
    {TRAFFIC, 37, "Всегда зелёный свет", "Green traffic lights"},                // TRAFFICLIGHTS
    {TRAFFIC, 38, "Агрессивные водители", "Aggressive drivers"},                 // MADDRIVERS
    {TRAFFIC, 39, "Розовые машины", "Pink traffic"},                             // PINKCARS
    {TRAFFIC, 40, "Чёрные машины", "Black traffic"},                             // BLACKCARS
    {TRAFFIC, 54, "Дешёвые машины на дорогах", "Cheap traffic"},                 // ALLCARSARESHIT
    {TRAFFIC, 55, "Спортивные машины на дорогах", "Fast traffic"},               // ALLCARSAREGREAT
    {TRAFFIC, 82, "Меньше машин на дорогах", "Less traffic"},                    // WASTELAND

    {WEATHER, 13, "Солнечно", "Sunny"},                                          // SUNNYWEATHER
    {WEATHER, 14, "Очень солнечно", "Very sunny"},                               // EXTRASUNNYWEATHER
    {WEATHER, 15, "Пасмурно", "Overcast"},                                       // CLOUDYWEATHER
    {WEATHER, 16, "Дождь", "Rain"},                                              // RAINYWEATHER
    {WEATHER, 17, "Туман", "Fog"},                                               // FOGGYWEATHER
    {WEATHER, 65, "Гроза", "Thunderstorm"},                                      // STORM
    {WEATHER, 66, "Песчаная буря", "Sandstorm"},                                 // SANDSTORM
    {WEATHER, 63, "Всегда полночь", "Always midnight"},                          // MIDNIGHT
    {WEATHER, 64, "Оранжевое небо, время стоит", "Orange sky, time stands still"},  // DUSK
    {WEATHER, 18, "Часы идут быстрее", "Faster clock"},                          // FASTWEATHER
    {WEATHER, 19, "Ускорить игру", "Faster gameplay"},                           // FASTTIME
    {WEATHER, 20, "Замедлить игру", "Slower gameplay"},                          // SLOWTIME

    {PEOPLE, 22, "Люди нападают на вас", "A bounty on your head"},               // EVERYBODYATTACKSPLAYER
    {PEOPLE, 48, "Люди стреляют в вас ракетами", "People attack you with rockets"},  // VILLAGEPEOPLE
    {PEOPLE, 23, "У всех людей оружие", "Everyone is armed"},                    // WEAPONSFORALL
    {PEOPLE, 21, "Люди дерутся клюшками", "People riot with golf clubs"},        // MAYHEM
    {PEOPLE, 77, "Беспорядки", "Riot"},                                          // RIOT
    {PEOPLE, 50, "Банды повсюду", "Gang members everywhere"},                    // GANGS
    {PEOPLE, 51, "Банды правят улицами", "Gangs rule the streets"},              // GANGLAND
    {PEOPLE, 84, "В банду любого: пистолет", "Recruit anyone: pistol"},          // RECRUITME
    {PEOPLE, 85, "В банду любого: АК-47", "Recruit anyone: AK-47"},              // RECRUITME_AK47
    {PEOPLE, 86, "В банду любого: ракетница", "Recruit anyone: rockets"},        // RECRUITME_ROCKET
    {PEOPLE, 53, "Магнит для девушек", "Women follow you"},                      // LOVECONQUERSALL
    {PEOPLE, 47, "Элвисы повсюду", "Elvis is everywhere"},                       // ELVISLIVES
    {PEOPLE, 49, "Пляжная вечеринка", "Beach party"},                            // BEACHPARTY
    {PEOPLE, 52, "Ниндзя", "Ninja theme"},                                       // NINJA
    {PEOPLE, 78, "Карнавал", "Funhouse theme"},                                  // FUNHOUSE
    {PEOPLE, 83, "Деревенские повсюду", "Countryside invasion"},                 // COUNTRYSIDEINVASION
};

constexpr int kColumns = 3, kLines = 7;

bool g_open = false;
int g_kind = PLAYER, g_page = 0, g_before = VEHICLES;  // g_before: the tab the showroom goes back to
const Row* g_applied = nullptr;  // tapped, its line once the game's update applied it
bool g_was = false;              // its switch before
std::string g_line;
uint32_t g_lineColour = kSaGreen;

const char* KindName(int k) {
    switch (k) {
    case PLAYER: return TR("Игрок", "Player");
    case WEAPONS: return TR("Оружие", "Weapons");
    case VEHICLES: return TR("Транспорт", "Vehicles");
    case ALL_VEHICLES: return TR("Весь транспорт", "All vehicles");
    case TRAFFIC: return TR("Дороги", "Traffic");
    case WEATHER: return TR("Погода", "Weather");
    default: return TR("Люди", "People");
    }
}

const char* Name(const Row& r) { return English() ? r.en : r.ru; }

void Close() {
    g_open = false;
    SetCapture(false);
    anims::PreviewHide();  // the vehicle on the stand goes out of memory with it
}

}  // namespace

void Open() {
    g_open = true;
    g_line.clear();
    g_applied = nullptr;
    SetCapture(true);
}

void Draw() {
    if (!g_open) return;
    if (g_applied && !cheats::Pending()) {
        bool now = cheats::On(g_applied->here);
        g_line = now == g_was  ? Format(TR("Готово: %s", "Done: %s"), Name(*g_applied))
                 : now         ? Format(TR("Включено: %s", "On: %s"), Name(*g_applied))
                               : Format(TR("Выключено: %s", "Off: %s"), Name(*g_applied));
        g_lineColour = now || now == g_was ? kSaGreen : kSaMuted;
        g_applied = nullptr;
    }
    BeginFrame();
    if (g_kind == ALL_VEHICLES) {  // over the whole screen, its own way back
        bool back = DrawShowroom(cheats::Blocked());
        EndFrame();
        if (back) anims::PreviewHide(), g_kind = g_before;  // the vehicle goes out of memory with it (the pictures stay: KeptPicture)
        return;
    }
    float SW = ui::ScreenW(), SH = ui::ScreenH(), s = SH / 1080.0f;
    float W = std::min(SW * 0.94f, 1560.0f * s), H = SH * 0.9f;
    float x = (SW - W) * 0.5f, y = SH * 0.07f, pad = 50.0f * s, cx = x + pad, cw = W - pad * 2;
    float rowH = 80.0f * s;
    ui::Rect(0, 0, SW, SH, 0x99000000);
    float cy = Panel(x, y, W, H, TR("Чит-коды", "Cheats"));
    // each tab as wide as its name, the row filling the panel, the names smaller when they do not fit (30.11: "All
    // vehicles" in an equal share ran over its neighbours)
    float tabGap = 14 * s, tabPad = 28 * s, size = 0.032f, names = 0;
    for (int k = 0; k < KINDS; ++k) names += ui::TextWidth(KindName(k), size) + tabPad;
    float room = cw - (KINDS - 1) * tabGap, fill = names > 0 ? room / names : 1.0f;
    if (fill < 1.0f) size *= fill;
    float tx = 0;
    for (int k = 0; k < KINDS; ++k) {
        float tw = (ui::TextWidth(KindName(k), 0.032f) + tabPad) * fill;
        if (Tab(cx + tx, cy, tw, rowH, KindName(k), g_kind == k, size) && k != g_kind) {
            if (k == ALL_VEHICLES) g_before = g_kind;
            g_kind = k, g_page = 0;
        }
        tx += tw + tabGap;
    }
    cy += rowH + 20 * s;
    float footY = y + H - rowH - 16 * s;
    std::vector<const Row*> list;
    for (const Row& r : kRows)
        if (r.kind == g_kind) list.push_back(&r);
    int n = (int)list.size(), perPage = kColumns * kLines, pages = std::max(1, (n + perPage - 1) / perPage);
    g_page = std::clamp(g_page, 0, pages - 1);
    std::string why = cheats::Blocked();
    // the rows as tall as the room between the tabs and the line over the footer lets, at most the windows' own
    float gap = 10 * s, lineY = footY - rowH * 0.6f;
    float iw = (cw - (kColumns - 1) * 16 * s) / kColumns, ih = std::min(rowH * 0.8f, (lineY - 10 * s - cy) / kLines - gap);
    const Row* tapped = nullptr;
    for (int i = 0; i < perPage; ++i) {
        int at = g_page * perPage + i;
        if (at >= n) break;
        const Row* r = list[at];
        float ix = cx + (i / kLines) * (iw + 16 * s), iy = cy + (i % kLines) * (ih + gap);
        if (Choice(ix, iy, iw, ih, Name(*r), false, cheats::On(r->here))) tapped = r;
    }
    const std::string& line = why.empty() ? g_line : why;
    if (!line.empty()) ui::Text(cx + cw * 0.5f, lineY, line, 0.03f, why.empty() ? g_lineColour : kSaRed, ui::CENTER);
    float fw = cw * 0.18f;
    if (pages > 1) {
        int step = Selector(cx + cw * 0.5f - fw * 0.75f, footY, fw * 1.5f, rowH, Format(TR("Стр. %d из %d", "Page %d of %d"), g_page + 1, pages));
        g_page = std::clamp(g_page + step, 0, pages - 1);
    }
    bool closing = Item(cx + cw - fw, footY, fw, rowH, TR("Закрыть", "Close"));
    EndFrame();
    // applied by the game's update after this frame, as the game applies a typed code between its frames
    if (tapped && why.empty() && !cheats::Pending()) {
        g_was = cheats::On(tapped->here);
        g_applied = tapped;
        cheats::Apply(tapped->here);
    }
    if (closing) Close();
}

}  // namespace coop::cheatsmenu

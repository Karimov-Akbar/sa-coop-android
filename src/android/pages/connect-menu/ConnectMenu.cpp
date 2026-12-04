#include "pages/connect-menu/ConnectMenu.h"

#include <mod/amlmod.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "features/aboard/Aboard.h"
#include "features/contest/Contest.h"
#include "features/driveby/DriveBy.h"
#include "features/host/Host.h"
#include "features/gunner/Gunner.h"
#include "features/joint-jobs/JointJobs.h"
#include "features/mission-objects/MissionObjects.h"
#include "features/rc-toys/RcToys.h"
#include "features/pool/Pool.h"
#include "features/host-commands/HostCommands.h"
#include "features/host-scenes/HostScenes.h"
#include "features/mission-wait/MissionWait.h"
#include "features/side-jobs/SideJobs.h"
#include "features/skygfx/SkyGfx.h"
#include "features/money/Money.h"
#include "features/teleport/Teleport.h"
#include "features/voice/Voice.h"
#include "features/weapon-gift/WeaponGift.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Saves.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Dialogs.h"
#include "shared/ui/Icons.h"
#include "shared/ui/Ui.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/widgets/Widgets.h"

namespace coop::connect {

std::function<void()> onSkins, onAnims, onCheats;

namespace {

using namespace ui::w;
using ui::CENTER;
using ui::LEFT;
using ui::RIGHT;

std::atomic<bool> g_visible{false};
std::atomic<bool> g_openAsked{false};  // Open(): shown on the next frame
std::atomic<int> g_buttonFinger{-1};  // the touch that pressed the button, until it lifts
std::atomic<int> g_callFinger{-1};    // the same for the call to our contest or side job
std::atomic<bool> g_callAsked{false}, g_callShown{false};
int g_tab = 0;                        // 0 join, 1 host
int g_failTab = 0;                    // the tab whose join or server the session's failure is
// The game's own start, as the PC's flow does it from its window: in the game's main menu a host picks a save or a new
// game, which loads once its server is up; a partner's game starts once it has joined (its last save, else a new game:
// the host's story comes into it). -2 none asked, -1 a new game, else that slot.
std::vector<game::saves::Slot> g_saves;
int g_saveIndex = 0;
int g_startAfterHost = -2;
bool g_startAfterJoin = false;
// when the button was last drawn: a touch there opens the window only while it is in sight (on a loading screen or the
// game's own screens before its menu a touch there opened a window nobody saw, which then took every touch)
std::atomic<uint64_t> g_buttonDrawnMs{0};
bool g_inMenu = false;  // this frame's window is over the game's main menu
std::string g_note;     // why a gift failed, under the players a while (the PC's F2 note): the chat is behind the window
uint64_t g_noteUntil = 0;
std::string g_nick, g_addr, g_port, g_password, g_error;
uint64_t g_copiedMs = 0;

float SW() { return ui::ScreenW(); }
float SH() { return ui::ScreenH(); }

// top centre: the mobile HUD has the radar and help in the top left, time, money and weapon in the top right
// The game's own mission timers and a race's board stand at the top middle too (their widgets' place starts at 0.05 of
// the height), drawn after ours: their first band lay over the pill's lower third in every timed mission of our own.
// While one of them shows the pill stands right of its place (PlacePill, the game's frame; the touch takes it there).
std::atomic<float> g_pillShift{0.0f};
void ButtonRect(float& x0, float& y0, float& x1, float& y1) {
    // 12% of the width, and wide enough for its word on a screen less wide than a phone's (16:9 and squarer: the
    // letters are sized by the height, and "SA:COOP  3" ran over the pill's ends there)
    float half = std::max(SW() * 0.06f, SH() * 0.12f), mid = SW() * 0.5f + g_pillShift;
    x0 = mid - half, x1 = mid + half, y0 = SH() * 0.01f, y1 = SH() * 0.075f;
}
void PlacePill() {
    float half = std::max(SW() * 0.06f, SH() * 0.12f), mid = SW() * 0.5f, gap = SW() * 0.008f, shift = 0.0f, left = 0.0f;
    float wx0 = 0, wy0 = 0, wx1 = 0, wy1 = 0;
    bool shown = false;
    for (int widget : {ui::kTimersWidget, ui::kRaceWidget})
        if (ui::GameWidget(widget, wx0, wy0, wx1, wy1, &shown) && shown && wy0 < SH() * 0.075f && wx1 > mid - half && wx0 < mid + half)
            shift = std::max(shift, wx1 + gap - (mid - half)), left = std::min(left, wx0 - gap - (mid + half));
    // No room before the HUD's own corner (a screen less wide than a phone's, 16:9): left of the timers then, clear of
    // the radar and of a help box while one shows; with no room there either it stays where it was.
    if (mid + shift + half > SW() * 0.74f) {
        shift = left;
        bool radar = ui::GameWidget(ui::kRadarWidget, wx0, wy0, wx1, wy1) && wx1 + gap > mid + shift - half;
        bool help = ui::GameWidget(ui::kHelpWidget, wx0, wy0, wx1, wy1, &shown) && shown && wy0 < SH() * 0.075f && wx1 > mid + shift - half;
        if (radar || help) shift = 0.0f;
    }
    g_pillShift = shift;
}

// The buttons of the moment where the mobile SA-MP and CRMP clients put theirs, by the right thumb: round, a sign each
// and no words, left of the game's own column (its car button at 0.55 of the height and its fire button at 0.69 by
// default, both 0.067 of it in radius 0.11 of it off the right edge), at those two heights. Get off (the second gunner),
// as passenger (G by another player's car), the host's mission's action...; under it throw (the train of "Catalyst",
// held), the courier's package, the magnet, the view aboard; over them the call to our contest or side job, as the
// SA:COOP window's button. No chat button: a tap where the chat is opens it (chat::Touch).
float ButtonR() { return SH() * 0.055f; }
float ButtonX() { return SW() - SH() * 0.30f; }
float ActionY() { return SH() * 0.548f; }
float ThrowY() { return SH() * 0.69f; }
float CallY() { return SH() * 0.41f; }
// That column is the game's second one in a vehicle (its hydraulics at the action's height, a driver's gun and a rocket's
// at the throw's): a button of ours goes left of a button of the game's there, never over it (26.11). Chosen in the game's
// frame, where the touch then takes it.
std::atomic<float> g_callX{0.0f}, g_actionX{0.0f}, g_throwX{0.0f};
std::atomic<bool> g_pillOff{false};  // a button of the game's under the pill (an arcade machine's quit and reset)
float FreeX(float cy) {
    float x = ButtonX();
    for (int k = 0; k < 3 && ui::GameButtonAt(x, cy, ButtonR() * 1.05f); ++k) x -= ButtonR() * 2.4f;
    return x;
}
// a pill with a light rim, its word in the middle
void PillButton(float x0, float y0, float x1, float y1, const std::string& label, bool down, uint32_t text = 0xFFFFFFFF) {
    float t = std::max(2.0f, SH() * 0.003f);
    ui::Pill(x0, y0, x1, y1, down ? 0xFFACCBF1 : 0xD0DCE1E6);
    ui::Pill(x0 + t, y0 + t, x1 - t, y1 - t, down ? 0xF0304050 : 0xE0101418);
    float size = 0.032f;
    ui::Text((x0 + x1) * 0.5f, y0 + (y1 - y0 - ui::LineHeight(size)) * 0.5f, label, size, text, CENTER);
}
enum : int { ACT_NONE = 0, ACT_ACTION = 1, ACT_OFF = 2, ACT_PUT = 3, ACT_WATCH = 4, ACT_BOARD = 5, ACT_PASSENGER = 6 };  // ACT_WATCH: against a
// cutscene skip; ACT_BOARD: on a vehicle with no seat for us (features/aboard)
enum : int { THROW_NONE = 0, THROW_HOLD = 1, THROW_TAP = 2, THROW_MAGNET = 3, THROW_VIEW = 4, THROW_DRIVEBY = 5 };  // DRIVEBY: a tap or a hold  // the train's box (held), the courier's
// package (a tap), our RC Goblin's magnet over the host's war table (a tap)
std::atomic<int> g_actionFinger{-1}, g_throwFinger{-1}, g_actionKind{ACT_NONE}, g_throwKind{THROW_NONE};
std::atomic<bool> g_actAsked{false}, g_throwTapped{false};

void LoadFields() {
    auto& cfg = Cfg();
    g_nick = cfg.nick;
    g_addr = cfg.host;
    g_port = std::to_string(cfg.port);
    g_password = cfg.password;
    g_error.clear();
}

bool ApplyFields() {
    std::string nick = SanitizeNickname(g_nick);
    if (nick.size() < 2) {
        g_error = TR("В нике должно быть от 2 до 20 символов (буквы, цифры, знаки _-.[]).",
                     "A nickname needs 2 to 20 characters (letters, digits, _-.[]).");
        return false;
    }
    long port = strtol(g_port.c_str(), nullptr, 10);
    auto& cfg = Cfg();
    cfg.nick = g_nick = nick;
    cfg.port = (uint16_t)(port > 0 && port <= 65535 ? port : kDefaultPort);
    cfg.host = Trim(g_addr);
    // "address:port", as the host's window shows the one of its own network (30.11.2026): the port goes with it
    if (size_t colon = cfg.host.rfind(':'); colon != std::string::npos && colon > 0 && cfg.host.find(':') == colon &&
                                            colon + 1 < cfg.host.size() &&
                                            cfg.host.find_first_not_of("0123456789", colon + 1) == std::string::npos) {
        long typed = strtol(cfg.host.c_str() + colon + 1, nullptr, 10);
        if (typed > 0 && typed <= 65535) {
            cfg.port = (uint16_t)typed;
            cfg.host.resize(colon);
            g_addr = cfg.host, g_port = std::to_string(typed);
        }
    }
    cfg.password = g_password;
    cfg.Save();
    g_error.clear();
    return true;
}

void GiftFailed(const std::string& error) {  // the game's thread (the dialogs' answers run there too)
    if (error.empty()) return;
    chat::Add(error, 0xFFFF6464);
    g_note = error, g_noteUntil = NowMs() + 6000;
}

// The PC's F2 gifts: money, or a weapon of ours with all or some of its rounds (dialogs: what, then how much)
// $1 234 567 (ru), $1,234,567 (en), as the PC's players list
std::string MoneyText(int32_t m) {
    std::string digits = std::to_string(m < 0 ? -(int64_t)m : (int64_t)m), out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i && (digits.size() - i) % 3 == 0) out += TR(" ", ",");
        out += digits[i];
    }
    return (m < 0 ? "-$" : "$") + out;
}

// the text cut to that width, its end marked
std::string Fit(std::string text, float width, float size) {
    if (ui::TextWidth(text, size) <= width) return text;
    while (!text.empty() && ui::TextWidth(text + "\u2026", size) > width) {
        text.pop_back();
        while (!text.empty() && ((uint8_t)text.back() & 0xC0) == 0x80) text.pop_back();  // a whole UTF-8 letter
    }
    return text + "\u2026";
}

// the PC's F2 money button: how much of ours to give that player
void AskMoney(uint8_t to) {
    ui::AskText(TR("Сколько денег передать?", "How much money?"), "", "$", true, [to](const std::string* text) {
        std::string error;
        if (text && !money::Give(to, std::atoi(text->c_str()), error)) GiftFailed(error);
    });
}

// the PC's F2 weapon button: which weapon of ours, then how many of its rounds
void AskGun(uint8_t to) {
    std::vector<weapongift::Owned> guns = weapongift::Ours();
    if (guns.empty()) return GiftFailed(TR("У вас нет оружия, которое можно передать.", "You have no weapon to give."));
    std::vector<std::string> items;
    for (const auto& g : guns)
        items.push_back(g.whole ? std::string(weapongift::Name(g.type))
                                : Format(TR("%s (патроны: %d)", "%s (ammo: %d)"), weapongift::Name(g.type), g.ammo));
    std::string who = net::Net().PeerName(to);
    ui::AskChoice(Format(TR("Что передать игроку %s", "What to give %s"), who.c_str()), items, [to, guns](int i) {
        if (i < 0 || i >= (int)guns.size()) return;
        std::string error;
        const weapongift::Owned g = guns[i];
        if (g.whole) {
            if (!weapongift::Give(to, g.type, g.ammo, error)) GiftFailed(error);
            return;
        }
        ui::AskText(Format(TR("Сколько патронов передать? У вас %d.", "How many rounds? You have %d."), g.ammo), std::to_string(g.ammo), "",
                    true, [to, g](const std::string* text) {
                        std::string error;
                        if (text && !weapongift::Give(to, g.type, std::atoi(text->c_str()), error)) GiftFailed(error);
                    });
    });
}

void Show(bool on) {
    if (on == g_visible) return;
    if (on) {
        LoadFields();
        // the saves there are, then a new game; the latest save first picked, as the PC's window
        g_saves.clear();
        for (const auto& slot : game::saves::List(Cfg().dir.substr(0, Cfg().dir.rfind('/'))))
            if (slot.exists) g_saves.push_back(slot);
        game::saves::Slot fresh;
        fresh.slot = -1;
        fresh.exists = true;
        fresh.title = TR("Новая игра", "New game");
        g_saves.push_back(fresh);
        g_saveIndex = std::clamp(g_saveIndex, 0, (int)g_saves.size() - 1);
    }
    g_visible = on;
    SetCapture(on);
}

}  // namespace

bool Touch(int type, int id, int x, int y) {
    float x0, y0, x1, y1;
    ButtonRect(x0, y0, x1, y1);
    // A finger lands round the pill, and often under it: the chat's lines start right there, under its left half, and a
    // touch a little low opened the chat, the menu only by the right half (25.11). The pill takes a margin round it first.
    float mx = SW() * 0.012f, my = SH() * 0.035f;
    bool inside = x >= x0 - mx && x <= x1 + mx && y >= 0 && y <= y1 + my;
    // Another window of ours (the cheats, the skins, a question) takes every touch: the pill under the cheats' showroom
    // took the tap meant for its "Planes", opened this window over it and gave the game the touches as it closed (01.12)
    bool drawn = NowMs() - g_buttonDrawnMs < 500 && !g_pillOff && !ui::w::Capturing();
    if (type == 2 && ui::TouchDown() && g_buttonFinger < 0 && inside && !g_visible && drawn) {  // the button: its touch stays ours until it lifts
        g_buttonFinger = id;
        return true;
    }
    if (id == g_buttonFinger) {
        if (type == 1) {
            g_buttonFinger = -1;
            if (inside) Show(true);
        }
        return true;
    }
    float br = ButtonR();
    bool onAction = ui::InCircle((float)x, (float)y, g_actionX, ActionY(), br) && g_actionKind != ACT_NONE && !ui::w::Capturing();
    if (type == 2 && ui::TouchDown() && g_actionFinger < 0 && onAction) {
        g_actionFinger = id;
        return true;
    }
    if (id == g_actionFinger) {
        if (type == 1) {
            g_actionFinger = -1;
            if (onAction) g_actAsked = true;  // done on the game's thread
        }
        return true;
    }
    bool onThrow = ui::InCircle((float)x, (float)y, g_throwX, ThrowY(), br);
    if (type == 2 && ui::TouchDown() && g_throwFinger < 0 && g_throwKind != THROW_NONE && !ui::w::Capturing() && onThrow) {
        g_throwFinger = id;
        if (g_throwKind == THROW_DRIVEBY) driveby::OwnButton(id, true);  // a tap or a hold, the game's thread tells them
        return true;
    }
    if (id == g_throwFinger) {
        if (type == 1) {
            g_throwFinger = -1;
            driveby::OwnButton(id, false);
            if (onThrow && (g_throwKind == THROW_TAP || g_throwKind == THROW_MAGNET || g_throwKind == THROW_VIEW)) g_throwTapped = true;
        }
        return true;
    }
    bool onCall = ui::InCircle((float)x, (float)y, g_callX, CallY(), br) && g_callShown && !ui::w::Capturing();
    if (type == 2 && ui::TouchDown() && g_callFinger < 0 && onCall) {
        g_callFinger = id;
        return true;
    }
    if (id == g_callFinger) {
        if (type == 1) {
            g_callFinger = -1;
            if (onCall) g_callAsked = true;  // done on the game's thread
        }
        return true;
    }
    if (!g_visible && pool::Touch(type, id, (float)x, (float)y)) return true;  // at a table for two: the cue's
    return ui::w::Touch(type, id, (float)x, (float)y);  // an open window takes every touch
}

// in the main menu once our server is up or we have joined: the game asked for, by the menu's own start (shared/game
// Saves); the window closes on it. Out of the menu (a game running) or the session gone, nothing is left to start.
void StartGameAsked(bool inMenu, bool online, bool host) {
    if (!inMenu || net::Net().GetState() == net::Session::State::Failed || (!online && net::Net().GetState() != net::Session::State::Connecting)) {
        g_startAfterHost = -2, g_startAfterJoin = false;
        return;
    }
    if (!online) return;
    bool started = false;
    if (host && g_startAfterHost != -2) {
        started = g_startAfterHost >= 0 ? game::saves::Load(g_startAfterHost) : game::saves::StartNew();
        if (!started) chat::Add(TR("Не удалось загрузить это сохранение. Выберите его в меню игры.", "That save could not be loaded. Pick it in the game's menu."),
                                0xFFC8C8C8);
        g_startAfterHost = -2;
    } else if (!host && g_startAfterJoin) {
        int own = game::saves::NewestOwn(Cfg().dir.substr(0, Cfg().dir.rfind('/')));  // as the PC's partner: its last save
        started = (own >= 0 && game::saves::Load(own)) || game::saves::Resume() || game::saves::StartNew();
        g_startAfterJoin = false;
    }
    if (started) Show(false);
}

void Open() { g_openAsked = true; }

namespace {

// Our tile in the game's own main menu, after Resume, Start game and Settings: the game's way into co-op beside its own
// modes. MainMenuScreen::AddAllItems (0x70E8A4) fills the screen by FlowScreen::AddItem(texture, GXT key, void (*)())
// (0x710598: the texture by its name, with no check for none, so it is one of the menu's own; an item is 0x18 bytes of
// the array at the screen's 0x60), FlowScreen::Render names an item by CText::Get of its key and FlowScreen::Update
// calls its function on a tap. The key is ours, and the game's texts have none for it: CText::Get answers it here. The
// title's menu only (the screen's 0x15 is 1 in the pause menu: under that one our window is not drawn). The way SAUtils
// adds its buttons there (its MainMenuAddItems), which itself is built for 2.00 and 2.10 alone.
constexpr const char* kTileKey = "SACOOP";
const int16_t kTileName[] = {'S', 'A', ':', 'C', 'O', 'O', 'P', 0};  // the game's texts are 16-bit, Latin as ASCII
int16_t* (*o_textGet)(void*, const char*) = nullptr;
int16_t* H_textGet(void* text, const char* key) {
    if (key && !strcmp(key, kTileKey)) return const_cast<int16_t*>(kTileName);
    return o_textGet(text, key);
}
void (*AddMenuItem)(void*, const char*, const char*, void (*)()) = nullptr;
void (*o_mainMenuItems)(void*) = nullptr;
bool g_tile = false;  // the title's menu has our tile
void H_mainMenuItems(void* screen) {
    o_mainMenuItems(screen);
    if (screen && game::Field<uint8_t>(screen, 0x15) != 1) AddMenuItem(screen, "menu_mainplay", kTileKey, Open);
}

}  // namespace

void Install() {
    AddMenuItem = game::Fn<decltype(AddMenuItem)>("_ZN10FlowScreen7AddItemEPKcS1_PFvvE");
    // without its name the tile would read as a missing text: none then, the button at the top is there either way
    if (!AddMenuItem || !game::Hook("_ZN5CText3GetEPKc", (void*)H_textGet, (void**)&o_textGet)) {
        LOGW("Main menu: the game's menu functions are not found, no SA:COOP tile there");
        return;
    }
    if (game::Hook("_ZN14MainMenuScreen11AddAllItemsEv", (void*)H_mainMenuItems, (void**)&o_mainMenuItems)) {
        g_tile = true;
        LOGI("Main menu: an SA:COOP tile after the game's own");
    }
}

void Draw(bool inMenu) {
    g_inMenu = inMenu;
    if (g_openAsked.exchange(false)) Show(true);
    auto& session = net::Net();
    bool online = session.Online(), busy = session.GetState() == net::Session::State::Connecting;
    StartGameAsked(inMenu, online, host::Hosting());
    if (inMenu) g_pillShift = 0.0f;
    else if (g_buttonFinger < 0) PlacePill();  // held: it stays where the finger put it down
    float x0, y0, x1, y1;
    ButtonRect(x0, y0, x1, y1);
    if (!g_visible && ui::w::Capturing()) {  // another window of ours is over the game: none of ours under it
        g_actionKind = ACT_NONE, g_throwKind = THROW_NONE, g_callShown = false;
        gunner::ThrowHeld(false);
        return;
    }
    if (!g_visible) {
        std::string label = online ? Format("SA:COOP  %zu", session.Peers().size()) : busy ? std::string("SA:COOP ...") : "SA:COOP";
        // In the title's menu the way in is the menu's own tile (Install), and the pill over it said the same twice:
        // there it shows only once we are in a network game or on the way into one (its players, the way back out).
        // Without the tile it stays.
        bool tileOnly = inMenu && g_tile && !online && !busy && g_buttonFinger < 0;
        // its place with the margin its touch takes (Touch): not over a button of the game's, which keeps its touch
        g_pillOff = tileOnly ||
                    (!inMenu && g_buttonFinger < 0 && ui::GameButtonIn(x0 - SW() * 0.012f, 0, x1 + SW() * 0.012f, y1 + SH() * 0.035f));
        if (!g_pillOff) PillButton(x0, y0, x1, y1, label, g_buttonFinger >= 0, online ? 0xFF78DC78 : 0xFFFFFFFF);
        g_buttonDrawnMs = NowMs();
        if (inMenu) {  // the game's main menu: no actions of a CJ (there is none), nor their touches from the game left
            g_actionKind = ACT_NONE, g_throwKind = THROW_NONE, g_callShown = false;
            return;
        }
        // our contest or side job to call the others to (the window's button): at once from the screen
        bool canContest = online && contest::CanCall(), canJob = online && !canContest && sidejobs::CanCall();
        if (g_callAsked.exchange(false)) {
            if (canContest) contest::Call();
            else if (canJob) sidejobs::Call();
        }
        g_callShown = canContest || canJob;
        if (g_callShown && g_callFinger < 0) g_callX = FreeX(CallY());  // held: it stays where the finger put it down
        if (g_callShown) ui::IconButton(g_callX, CallY(), ButtonR(), canContest ? ui::Icon::TROPHY : ui::Icon::INVITE, g_callFinger >= 0);
        auto kindNow = [] {
            return hostscenes::SkipAsked()                  ? ACT_WATCH
                   : gunner::OffShown() || rctoys::OffShown() || aboard::OffShown() ? ACT_OFF
                   : aboard::BoardShown()                   ? ACT_BOARD
                   : jointjobs::PutShown()                  ? ACT_PUT
                   : hostcommands::ActionShown()            ? ACT_ACTION
                   : players::PassengerShown()              ? ACT_PASSENGER
                                                            : ACT_NONE;
        };
        int kind = kindNow();
        if (g_actAsked.exchange(false) && kind == g_actionKind) {
            if (kind == ACT_OFF) {
                if (gunner::OffShown()) gunner::Off();
                else if (aboard::OffShown()) aboard::Off();
                else rctoys::Off();
            } else if (kind == ACT_BOARD) {
                aboard::Board();
            } else if (kind == ACT_PUT) {
                jointjobs::Put();
            } else if (kind == ACT_ACTION) {
                hostcommands::Act();
            } else if (kind == ACT_WATCH) {
                hostscenes::KeepWatching();
            } else if (kind == ACT_PASSENGER) {
                players::EnterAsPassenger();
            }
            kind = kindNow();
        }
        g_actionKind = kind;
        if (kind != ACT_NONE && g_actionFinger < 0) g_actionX = FreeX(ActionY());
        if (kind != ACT_NONE)
            ui::IconButton(g_actionX, ActionY(), ButtonR(),
                           kind == ACT_OFF         ? ui::Icon::OFF
                           : kind == ACT_PUT       ? ui::Icon::PUT
                           : kind == ACT_WATCH     ? ui::Icon::WATCH
                           : kind == ACT_BOARD     ? ui::Icon::BOARD
                           : kind == ACT_PASSENGER ? ui::Icon::SEAT
                                                   : ui::Icon::HAND,
                           g_actionFinger >= 0);
        int throwKind = gunner::ThrowShown()                ? THROW_HOLD
                        : sidejobs::CourierThrowShown()     ? THROW_TAP
                        : missionobjects::MagnetShown()     ? THROW_MAGNET
                        : aboard::ViewShown()               ? THROW_VIEW
                        : driveby::ButtonShown()            ? THROW_DRIVEBY
                                                            : THROW_NONE;
        g_throwKind = throwKind;
        gunner::ThrowHeld(throwKind == THROW_HOLD && g_throwFinger >= 0);
        if (g_throwTapped.exchange(false)) {
            if (throwKind == THROW_TAP) sidejobs::CourierThrow();
            else if (throwKind == THROW_MAGNET) missionobjects::Magnet();
            else if (throwKind == THROW_VIEW) aboard::ToggleView();
        }
        if (throwKind != THROW_NONE && g_throwFinger < 0) g_throwX = FreeX(ThrowY());
        if (throwKind != THROW_NONE)
            ui::IconButton(g_throwX, ThrowY(), ButtonR(),
                           throwKind == THROW_MAGNET    ? ui::Icon::MAGNET
                           : throwKind == THROW_VIEW    ? ui::Icon::CAMERA
                           : throwKind == THROW_DRIVEBY ? ui::Icon::SHOOT
                                                        : ui::Icon::THROW,
                           g_throwFinger >= 0 || (throwKind == THROW_DRIVEBY && driveby::Active()));
        return;
    }

    BeginFrame();
    float s = SH() / 1080.0f;
    float W = std::min(SW() * 0.94f, 1560.0f * s), H = SH() * 0.9f;
    float x = (SW() - W) * 0.5f, y = SH() * 0.07f;
    float pad = 60.0f * s, cx = x + pad, cw = W - pad * 2;
    float rowH = 86.0f * s, capH = SH() * 0.034f * 1.3f;
    ui::Rect(0, 0, SW(), SH(), 0x99000000);
    float cy = Panel(x, y, W, H, "SA:COOP");
    float footY = y + H - rowH - 16 * s;

    // the version and the language, top right as on the PC
    ui::Text(x + W - pad, y + 34 * s, "v" COOP_VERSION_STR, 0.03f, kSaSlate, RIGHT, ui::FONT_MENU);
    float lw = 110 * s, lx = x + W - pad - 190 * s - lw * 2;
    for (int en = 0; en < 2; ++en)
        if (Tab(lx + en * lw, y + 18 * s, lw, rowH * 0.8f, en ? "EN" : "RU", Cfg().english == (en == 1), 0.034f)) {
            Cfg().english = en == 1;
            SetEnglish(Cfg().english);
            Cfg().Save();
        }

    auto caption = [&](float px, const std::string& text) { ui::Text(px, cy, text, 0.03f, kSaMuted); };

    if (online) {
        bool host = session.IsHost();
        ui::Text(cx, cy, host ? TR("Сервер запущен", "Server running") : TR("Вы в игре", "Connected"), 0.05f, kSaBlue);
        cy += SH() * 0.07f;
        if (!host) {
            ui::Text(cx, cy, Format(TR("Сервер «%s»", "Server \"%s\""), session.ServerName().c_str()), 0.032f, kSaMuted);
            cy += capH + 10 * s;
        }
        const std::string& code = session.Invite();
        if (host) {
            caption(cx, TR("Код для друга", "Code for your friend"));
            cy += capH;
            if (code.empty()) {
                // a server with no internet gives no code (its STUN asks give up within 15 s): its friends come in by
                // its hotspot, as said below
                bool none = host::HostingSinceMs() && NowMs() - host::HostingSinceMs() > 20000;
                ui::Text(cx, cy + 14 * s,
                         none ? TR("Без интернета кода нет. Друзья входят через вашу точку доступа.",
                                   "No code without internet. Friends join through your hotspot.")
                              : TR("Узнаём внешний адрес...", "Finding out the external address..."),
                         0.034f, kSaMuted);
            } else {
                ui::Text(cx, cy + 8 * s, code, 0.05f, kGold);
                bool copied = NowMs() - g_copiedMs < 1500;
                float bw = 340 * s;
                if (Item(cx + cw - bw, cy, bw, rowH, copied ? TR("Скопировано", "Copied") : TR("Скопировать", "Copy"), true, copied) &&
                    ui::CopyText(code))
                    g_copiedMs = NowMs();
            }
            cy += rowH;
            // our hotspot's address and our Wi-Fi's: a friend connected to either finds us with an empty field
            for (const localnet::Address& a : host::LanAddresses()) {
                ui::Text(cx, cy,
                         a.hotspot ? Format(TR("Точка доступа: %s", "Hotspot: %s"), a.text.c_str())
                                   : Format(TR("В той же сети: %s", "In the same network: %s"), a.text.c_str()),
                         0.03f, kSaMuted);
                cy += capH + 6 * s;
            }
        }
        caption(cx, host ? Format(TR("Игроки: %zu из %d", "Players: %zu of %d"), session.Peers().size(), Cfg().maxPlayers)
                         : Format(TR("Игроки: %zu", "Players: %zu"), session.Peers().size()));
        cy += capH + 4 * s;
        // the columns from the right as the PC's F2: the buttons, the ping, the money, the role; the nickname has the rest
        float gap = 28 * s, rh = rowH * 0.9f, bs = rh - 12 * s, bgap = 8 * s, actW = 4 * bs + 3 * bgap;
        float colPing = cx + cw - actW - gap, colMoney = colPing - ui::TextWidth(TR("999 мс", "999 ms"), 0.03f) - gap;
        float roleW = std::max(ui::TextWidth(TR("напарник", "partner"), 0.032f), ui::TextWidth(TR("хост", "host"), 0.032f));
        float colRole = colMoney - ui::TextWidth(MoneyText(-99999999), 0.032f) - gap - roleW;
        for (const auto& [id, p] : session.Peers()) {
            bool me = id == session.MyId();
            ui::Rect(cx, cy, cx + cw, cy + rh, 0xFF090C10);
            float ty = cy + (rh - ui::LineHeight(0.036f)) * 0.5f, nx = cx + 20 * s;
            if (me ? voice::Transmitting() : voice::Speaking(id)) nx += ui::TalkMark(nx, ty, 0.036f, 0xFFFFDC50);  // talking now
            ui::Text(nx, ty, Fit(me ? p.name + TR(" (вы)", " (you)") : p.name, colRole - gap - nx, 0.036f), 0.036f, me ? 0xFFFFFFFF : kText);
            ui::Text(colRole, ty, p.isHost ? TR("хост", "host") : TR("напарник", "partner"), 0.032f, p.isHost ? kSaBlue : kSaGreen);
            if (int32_t m = 0; money::Of(id, m)) ui::Text(colMoney, ty, MoneyText(m), 0.032f, kSaGreen, RIGHT);
            ui::Text(colPing, ty, Format(TR("%u мс", "%u ms"), me ? session.Rtt() : p.ping), 0.03f, kSaMuted, RIGHT);
            if (!me) {  // the PC's F2 buttons: the gifts, then /tp and /tphere (requests the other player answers)
                float bx = cx + cw - actW, by = cy + (rh - bs) * 0.5f;
                bool gifts = !g_inMenu, tp = !g_inMenu && session.TeleportAllowed();  // no CJ in the menu
                if (IconButton(bx, by, bs, ICON_GUN, gifts)) AskGun(id);
                if (IconButton(bx + bs + bgap, by, bs, ICON_MONEY, gifts)) AskMoney(id);
                if (IconButton(bx + 2 * (bs + bgap), by, bs, ICON_GO, tp)) teleport::Ask(id, false);
                if (IconButton(bx + 3 * (bs + bgap), by, bs, ICON_CALL, tp)) teleport::Ask(id, true);
            }
            cy += rh + 6 * s;
        }
        cy += 10 * s;
        if (NowMs() < g_noteUntil) {
            ui::Text(cx, cy, g_note, 0.032f, 0xFFFF6464);
            cy += capH + 10 * s;
        }
        if (g_inMenu) {  // connected from the game's main menu: a world of ours comes next, the host's story into it
            ui::Text(cx, cy, host ? TR("Начните новую игру или продолжите сохранение: напарники войдут к вам.",
                                       "Start a new game or continue a save: your partners join you.")
                                  : TR("Начните новую игру или продолжите сохранение: сюжет хоста придёт в неё.",
                                       "Start a new game or continue a save: the host's story comes into it."),
                     0.032f, kSaMuted);
            cy += capH + 10 * s;
        }
        if (Item(cx, cy, cw * 0.4f, rowH, TR("Написать в чат", "Write to the chat"))) {
            Show(false);  // the input line at the top, over the game
            chat::Type();
        }
        if (contest::CanCall() && Item(cx + cw * 0.44f, cy, cw * 0.56f, rowH, contest::CallText(), true, false, 0.034f)) {
            contest::Call();  // the others are challenged: the window closes on the game
            Show(false);
        } else if (sidejobs::CanCall() && Item(cx + cw * 0.44f, cy, cw * 0.56f, rowH, sidejobs::CallText(), true, false, 0.034f)) {
            sidejobs::Call();  // the others are invited to our job
            Show(false);
        } else if (missionwait::CanStartNow() &&
                   Item(cx + cw * 0.44f, cy, cw * 0.56f, rowH, TR("Начать миссию сразу", "Start the mission now"), true, false, 0.034f)) {
            missionwait::StartNow();  // the partners away from our start point come over
            Show(false);
        } else if (missionwait::CanSkipGoal() &&
                   Item(cx + cw * 0.44f, cy, cw * 0.56f, rowH, TR("Не ждать у цели", "Do not wait at the objective"), true, false, 0.034f)) {
            missionwait::SkipGoal();  // the mission's marker counts at once
            Show(false);
        }
    } else if (busy) {
        cy += SH() * 0.2f;
        ui::Text(cx + cw * 0.5f, cy, TR("Подключение...", "Connecting..."), 0.05f, kSaBlue, CENTER);
        cy += SH() * 0.09f;
        float barH = 8 * s, bw = cw * 0.25f, t = (float)(NowMs() % 1600) / 800.0f;
        ui::Rect(cx, cy, cx + cw, cy + barH, 0xFF141A21);
        float bx = cx + (cw - bw) * (t < 1 ? t : 2 - t);
        ui::Rect(bx, cy, bx + bw, cy + barH, kSaBlue);
        cy += SH() * 0.05f;
        nat::Endpoint ep;
        uint64_t secret = 0;
        if (nat::ParseInviteCode(Trim(g_addr), ep, secret))
            ui::Text(cx + cw * 0.5f, cy, TR("Подключение по коду может занять до 20 секунд.", "Connecting by code can take up to 20 seconds."),
                     0.03f, kSaMuted, CENTER);
        else if (Trim(g_addr).empty() && g_failTab == 0)
            ui::Text(cx + cw * 0.5f, cy, TR("Ищем игру в вашей сети Wi-Fi.", "Looking for a game in your Wi-Fi network."), 0.03f,
                     kSaMuted, CENTER);
    } else {
        // ---- the form: the tabs, then the fields, the main action, an error
        float tw = cw * 0.3f;
        for (int t = 0; t < 2; ++t)
            if (Tab(cx + t * (tw + 30 * s), cy, tw, rowH, t ? TR("Создать игру", "Host a game") : TR("Подключиться", "Join a game"), g_tab == t)) {
                g_tab = t;
                g_error.clear();
            }
        cy += rowH + 4 * s;
        ui::Rect(cx, cy, cx + cw, cy + std::max(1.0f, 2 * s), kSaLine);
        cy += 18 * s;

        caption(cx, TR("Ник", "Nickname"));
        if (g_tab == 0) caption(cx + cw * 0.36f, TR("Код приглашения или IP-адрес", "Invite code or IP address"));
        else caption(cx + cw * 0.36f, TR("Сохранение", "Save"));
        cy += capH;
        TextBox(cx, cy, cw * 0.33f, rowH, &g_nick, TR("Ник", "Nickname"));
        if (g_tab == 0) {
            float pw = cw * 0.17f;
            TextBox(cx + cw * 0.36f, cy, cw * 0.64f - pw - 16 * s, rowH, &g_addr, TR("Код приглашения или IP-адрес", "Invite code or IP address"),
                    false, false, "4QMY7-KAPJR-8Y2TD-N6WXZ");
            if (Item(cx + cw - pw, cy, pw, rowH, TR("Вставить", "Paste"), ui::DialogsAvailable())) {
                char clip[128] = {};
                if (aml && aml->GetClipboardText(clip, sizeof clip, true) && clip[0]) g_addr = Trim(clip).substr(0, 64);
            }
        } else if (g_inMenu && !g_saves.empty()) {  // which game the server comes up with, as the PC's F9 window
            if (int d = Selector(cx + cw * 0.36f, cy, cw * 0.64f, rowH, g_saves[g_saveIndex].title))
                g_saveIndex = (g_saveIndex + d + (int)g_saves.size()) % (int)g_saves.size();
        } else {
            ui::Rect(cx + cw * 0.36f, cy, cx + cw, cy + rowH, 0xFF090C10);
            ui::Text(cx + cw * 0.36f + 20 * s, cy + (rowH - ui::LineHeight(0.036f)) * 0.5f, TR("Текущая игра", "Current game"), 0.036f,
                     kText);
        }
        cy += rowH + 16 * s;

        caption(cx, TR("Порт", "Port"));
        caption(cx + cw * 0.24f, TR("Пароль", "Password"));
        if (g_tab == 1) caption(cx + cw * 0.76f, TR("Игроков", "Players"));
        cy += capH;
        TextBox(cx, cy, cw * 0.2f, rowH, &g_port, TR("Порт", "Port"), true);
        TextBox(cx + cw * 0.24f, cy, g_tab == 1 ? cw * 0.48f : cw * 0.76f, rowH, &g_password, TR("Пароль", "Password"), false, true,
                TR("необязательно", "optional"));
        if (g_tab == 1)
            if (int d = Selector(cx + cw * 0.76f, cy, cw * 0.24f, rowH, std::to_string(Cfg().maxPlayers)))
                Cfg().maxPlayers = 2 + (Cfg().maxPlayers - 2 + d + 3) % 3;
        cy += rowH + 16 * s;

        if (g_tab == 1) {  // the host's choices for the whole game
            auto& cfg = Cfg();
            float ch = rowH * 0.75f;
            Checkbox(cx, cy, cw * 0.48f, ch, TR("Урон по напарнику", "Friendly fire"), cfg.friendlyFire);
            Checkbox(cx + cw * 0.52f, cy, cw * 0.48f, ch, TR("Общая жизнь", "Shared life"), cfg.sharedLife);
            cy += ch + 6 * s;
            bool noTeleport = !cfg.partnerTeleport, noCheats = !cfg.partnerCheats;
            if (Checkbox(cx, cy, cw * 0.48f, ch, TR("Запретить напарникам /tp и /tphere", "No /tp and /tphere for partners"), noTeleport))
                cfg.partnerTeleport = !noTeleport;
            if (Checkbox(cx + cw * 0.52f, cy, cw * 0.48f, ch, TR("Запретить напарникам чит-коды", "No cheat codes for partners"), noCheats))
                cfg.partnerCheats = !noCheats;
            cy += ch + 10 * s;
        }

        // an empty field on the join tab: the server is looked for nearby (a friend's hotspot we are connected to, our
        // own Wi-Fi), for phones that play through one's hotspot with no internet and so no code
        bool nearby = g_tab == 0 && Trim(g_addr).empty();
        const char* action = g_tab == 1 ? TR("Создать сервер", "Start the server")
                             : nearby   ? TR("Найти игру рядом", "Find a game nearby")
                                        : TR("Подключиться", "Connect");
        if (Item(cx, cy, cw, rowH * 1.1f, action, true, true, 0.055f) &&
            ApplyFields()) {
            g_failTab = g_tab;
            if (g_tab == 0) {
                session.Connect(Cfg().host, Cfg().port, Cfg().nick, Cfg().password);
                g_startAfterJoin = g_inMenu;
            } else if (!host::Start(Cfg().maxPlayers)) {
                g_error = Format(TR("Не удалось создать игру: порт %u занят.", "Could not host: port %u is taken."), Cfg().port);
            } else if (g_inMenu && !g_saves.empty()) {
                g_startAfterHost = g_saves[g_saveIndex].slot;
            }
        }
        cy += rowH * 1.1f + 8 * s;
        // a join's failure on the join tab only, the server's on the host tab (23.11: "the server does not answer" under
        // "Start the server")
        bool failedHere = session.GetState() == net::Session::State::Failed && g_failTab == g_tab;
        std::string error = !g_error.empty() ? g_error : failedHere ? session.FailReason() : "";
        if (!error.empty()) ui::Text(cx + cw * 0.5f, cy, error, 0.032f, kSaRed, CENTER);
    }

    // ---- the footer: leave or cancel on the left, close on the right
    ui::Rect(cx, footY - 10 * s, cx + cw, footY - 10 * s + std::max(1.0f, 2 * s), kSaLine);
    // a label as large as it was, smaller when its button is too narrow for it (the three in the middle since 25.11)
    auto fit = [](const char* label, float width, float size) {
        float wide = ui::TextWidth(label, size);
        return wide > width * 0.9f ? size * width * 0.9f / wide : size;
    };
    float fw = cw * 0.26f;
    if (online || busy) {
        const char* leave = !online ? TR("Отмена", "Cancel") : host::Hosting() ? TR("Закончить игру", "End the game") : TR("Отключиться", "Disconnect");
        if (Item(cx, footY, fw, rowH, leave, true, false, fit(leave, fw, 0.042f))) {
            if (host::Hosting()) host::Stop();
            else session.Disconnect();
        }
    }
    // the skins, the animations and the cheats in the middle
    struct Opens {
        const char* label;
        const std::function<void()>* open;
    } const middle[] = {{TR("Скины", "Skins"), &onSkins}, {TR("Анимации", "Animations"), &onAnims}, {TR("Чит-коды", "Cheats"), &onCheats}};
    float mw = cw * 0.14f, mg = 16 * s, mx = cx + cw * 0.5f - mw * 1.5f - mg;
    for (int i = 0; !g_inMenu && i < 3; ++i)
        if (Item(mx + i * (mw + mg), footY, mw, rowH, middle[i].label, true, false, fit(middle[i].label, mw, 0.036f)) && *middle[i].open) {
            Show(false);
            (*middle[i].open)();
            EndFrame();
            return;
        }
    // SkyGFX of the APK on or off, in the title's menu (it comes or goes with the next start of the game)
    if (g_inMenu && skygfx::Bundled()) {
        bool on = skygfx::Enabled();
        const char* label = on ? TR("SkyGFX: вкл", "SkyGFX: on") : TR("SkyGFX: выкл", "SkyGFX: off");
        float sw = cw * 0.3f;
        if (Item(cx + (cw - sw) * 0.5f, footY, sw, rowH, label, true, on, fit(label, sw, 0.04f))) {
            skygfx::SetEnabled(!on);
            ui::Toast(on ? TR("SkyGFX выключится после перезапуска игры", "SkyGFX goes off after the game restarts")
                         : TR("SkyGFX включится после перезапуска игры", "SkyGFX comes on after the game restarts"));
        }
    }
    const char* close = TR("Закрыть", "Close");
    if (Item(cx + cw - fw, footY, fw, rowH, close, true, false, fit(close, fw, 0.042f)) || Tapped(x0, y0, x1 - x0, y1 - y0)) Show(false);
    EndFrame();
}

}  // namespace coop::connect

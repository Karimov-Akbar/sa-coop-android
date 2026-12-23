// libcoop.so: SA:COOP for GTA SA on Android, an AML (AndroidModLoader) mod. AML loads it from
// Android/data/<package>/mods after the game's library has started (JNI_OnLoad and GameNative.implOnInitialSetup done),
// started by our loader (src/android-loader) in the APK of 2.11.311 the patcher makes.
#include <mod/amlmod.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <string>
#include <vector>

#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "app/patches/Patches.h"
#include "app/patches/ScreenRate.h"
#include "entities/ped/Peds.h"
#include "entities/player/CopyPed.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/ui/chat/Chat.h"
#include "features/aboard/Aboard.h"
#include "features/aml-compat/AmlCompat.h"
#include "features/aml-compat/ModGuard.h"
#include "features/anims/Anims.h"
#include "features/anims/Preview.h"
#include "features/cheats/Cheats.h"
#include "features/cheats/MapTeleport.h"
#include "features/cleo/Cleo.h"
#include "features/cleo/CleoGuard.h"
#include "features/contest/Contest.h"
#include "features/driveby/DriveBy.h"
#include "features/entrances/Entrances.h"
#include "features/exports/Exports.h"
#include "features/fire/Fire.h"
#include "features/gang-wars/GangWars.h"
#include "features/garages/Garages.h"
#include "features/gunner/Gunner.h"
#include "features/host-commands/HostCommands.h"
#include "features/host-mission/HostMission.h"
#include "features/host-rules/HostRules.h"
#include "features/host-world/HostWorld.h"
#include "features/joint-jobs/JointJobs.h"
#include "features/map-edits/MapEdits.h"
#include "features/minigames/Minigames.h"
#include "features/host-scenes/HostScenes.h"
#include "features/host/Host.h"
#include "features/mission-blips/MissionBlips.h"
#include "features/mission-markers/MissionMarkers.h"
#include "features/mission-objects/MissionObjects.h"
#include "features/mission-wait/MissionWait.h"
#include "features/mission-speech/MissionSpeech.h"
#include "features/mission-text/MissionText.h"
#include "features/mission-timers/MissionTimers.h"
#include "features/money/Money.h"
#include "features/on-cars/OnCars.h"
#include "features/ped-speech/PedSpeech.h"
#include "features/pool/Pool.h"
#include "features/population/Population.h"
#include "features/pickups/Pickups.h"
#include "features/props/Props.h"
#include "features/quit/Quit.h"
#include "features/race/Race.h"
#include "features/radio/Radio.h"
#include "features/rc-toys/RcToys.h"
#include "features/side-done/SideDone.h"
#include "features/property/Property.h"
#include "features/shots/Shots.h"
#include "features/side-jobs/SideJobs.h"
#include "features/lobby/Lobby.h"
#include "features/skygfx/SkyGfx.h"
#include "features/skins/Skins.h"
#include "features/stats/Stats.h"
#include "features/story-sender/StorySender.h"
#include "features/teleport/Teleport.h"
#include "features/trains/Trains.h"
#include "features/voice/Voice.h"
#include "features/waypoint/Gps.h"
#include "features/waypoint/Waypoint.h"
#include "features/weapon-gift/WeaponGift.h"
#include "features/zones/Zones.h"
#include "features/world/World.h"
#include "features/world-objects/WorldObjects.h"
#include "pages/anims-menu/AnimsMenu.h"
#include "pages/cheats-menu/CheatsMenu.h"
#include "pages/cleo-menu/CleoMenu.h"
#include "pages/connect-menu/ConnectMenu.h"
#include "pages/skins-menu/SkinsMenu.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Streaming.h"
#include "shared/platform/intents/Intents.h"
#include "shared/game/Overlay.h"
#include "shared/game/Radar.h"
#include "shared/game/Script.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/platform/elf/Elf.h"
#include "shared/platform/exits/Exits.h"
#include "shared/platform/http/Http.h"
#include "shared/ui/Dialogs.h"
#include "shared/ui/Ui.h"
#include "shared/ui/widgets/Widgets.h"

// AML's MYMOD written out: the macro takes its version as a bare word, and the one typed there stayed behind Version.h's
static ModInfo modinfoLocal("net.sacoop.coop", COOP_NAME, COOP_VERSION_STR, COOP_NAME);
ModInfo* modinfo = &modinfoLocal;
extern "C" JNIEXPORT ModInfo* __GetModInfo() { return modinfo; }
IAML* aml = nullptr;
struct AMLInitStub {
    AMLInitStub() { aml = (IAML*)GetInterface("AMLInterface"); }
};
AMLInitStub amlStub __attribute__((init_priority(101)));
NEEDGAME(com.rockstargames.gtasa)

// the test build's chat commands and its frame (tools/build.py --with): null in the build players get
extern "C" __attribute__((weak, visibility("hidden"))) bool CoopTestCommand(const char* line);
extern "C" __attribute__((weak, visibility("hidden"))) void CoopTestTick();
extern "C" __attribute__((weak, visibility("hidden"))) void CoopTestDraw();  // the test build's pictures over the HUD

namespace {

using namespace coop;

// host-rules' watch of a script of ours with others in it: our joint side job's (joint-jobs), our POOL2 with a second
// player (pool)
bool WatchedJoint(void* s) { return pool::OwnerWatched(s) || jointjobs::Watched(s); }
int32_t* JointBefore(void* s, uint16_t op, const uint8_t* ip, int32_t& was) {
    if (!pool::OwnerWatched(s)) return jointjobs::Before(s, op, ip, was);
    pool::OwnerBefore(s, op, ip);
    return nullptr;
}
int JointAnswer(void* s, uint16_t op) { return pool::OwnerWatched(s) ? pool::OwnerAnswer(s, op) : jointjobs::Answer(s, op); }
void JointAfter(void* s, uint16_t op, const uint8_t* ip) {
    if (pool::OwnerWatched(s)) pool::OwnerAfter(s, op, ip);
    else jointjobs::After(s, op, ip);
}

// a command any script ran (host-rules' watch): the contests' and the music minigames' looks at it
// The world goes (CGame::ShutDownForRestart: a save loaded, a new game, the menu): each part forgets what it kept of it,
// untouched, as the PC's OnGameShutdown and OnGameStarted (the game takes the things away itself, and a new thing at an
// old one's address or handle was taken for it). In the next world our "in game" and G_RESYNC go out again (players): the
// others forget what we announced in the old one and announce theirs anew.
void WorldGone() {
    LOGI("The world goes: what was kept of it is forgotten");
    game::ModelHoldsForgotten();
    players::OnWorldGone();
    vehicles::OnWorldGone();
    peds::OnWorldGone();
    trains::OnWorldGone();
    fire::OnWorldGone();
    props::OnWorldGone();
    missionobjects::OnWorldGone();
    missionblips::OnWorldGone();
    missionmarkers::OnWorldGone();
    storysender::OnWorldGone();
    hostscenes::OnWorldGone();
    anims::OnWorldGone();
    contest::Clear();
    minigames::OnWorldGone();
    pool::OnWorldGone();
    race::OnWorldGone();
    rctoys::OnWorldGone();
    garages::OnWorldGone();
    hostcommands::OnWorldGone();
    hostrules::OnWorldGone();
    jointjobs::OnWorldGone();
    sidejobs::OnWorldGone();
    aboard::OnWorldGone();
    gunner::OnWorldGone();
    gangwars::OnWorldGone();
    worldobjects::OnWorldGone();
    pickups::OnWorldGone();
    exports::OnWorldGone();
    property::OnWorldGone();
    gps::OnWorldGone();
    radio::Clear();
    entrances::OnPeerJoin();  // what the partners have of our entrances: all of them again
    zones::OnPeerJoin();
}

// The PC's chat commands (Core.cpp HandleChatSubmit, Players' /blip): /coop and /menu open the window, /disconnect and
// /quitcoop leave the game, /anims opens the animations' window or plays that number's, /blip sets our mark's colour
// for the others (coop.ini's [player] mark_colour: white, red, green, blue, yellow, RRGGBB, default). False: not one.
bool ChatCommand(const std::string& text) {
    if (text.size() < 2 || text[0] != '/') return false;
    size_t sp = text.find(' ');
    std::string cmd = ToLower(text.substr(1, sp == std::string::npos ? std::string::npos : sp - 1));
    std::string arg = sp == std::string::npos ? std::string() : Trim(text.substr(sp + 1));
    if (cmd == "coop" || cmd == "menu") {
        connect::Open();
        return true;
    }
    if (cmd == "disconnect" || cmd == "quitcoop") {
        if (host::Hosting()) host::Stop();
        else if (net::Net().Online() || net::Net().GetState() == net::Session::State::Connecting) net::Net().Disconnect();
        return true;
    }
    if (cmd == "anims") {
        if (arg.empty()) {
            animsmenu::Open();
            return true;
        }
        int id = std::atoi(arg.c_str());
        const anims::Emote* e = nullptr;
        for (const anims::Emote& x : anims::kEmotes)
            if (x.id == id) e = &x;
        std::string why;
        if (!e) chat::Add(Format(TR("Анимации с номером %s нет.", "There is no animation with number %s."), arg.c_str()), 0xFFFF6464);
        else if (!anims::Play(*e, why) && !why.empty()) chat::Add(why, 0xFFFF6464);
        return true;
    }
    if (cmd == "blip") {
        std::string colour = ToLower(arg);
        if (colour == "default" || colour == "off") colour.clear();
        bool named = colour == "white" || colour == "red" || colour == "green" || colour == "blue" || colour == "yellow";
        bool rgb = colour.size() == 6 && colour.find_first_not_of("0123456789abcdef") == std::string::npos;
        if (!colour.empty() && !named && !rgb) {
            chat::Add(TR("Цвет метки: white, red, green, blue, yellow, RRGGBB или default.",
                         "Marker colour: white, red, green, blue, yellow, RRGGBB or default."), 0xFFFF6464);
            return true;
        }
        Cfg().markColour = colour;  // players::Update sends it on the change
        Cfg().Save();
        chat::Add(colour.empty() ? std::string(TR("Напарник снова видит вашу метку обычным цветом.",
                                                  "Your partner sees your marker in its usual colour again."))
                                 : Format(TR("Напарник теперь видит вашу метку таким цветом: %s.",
                                             "Your partner now sees your marker in this colour: %s."), colour.c_str()),
                  0xFFC8C8C8);
        return true;
    }
    return false;
}

void AfterAnyCommand(void* script, uint16_t op, const uint8_t* ip) {
    contest::AfterCommand(script, op, ip);
    minigames::AfterCommand(script, op, ip);
}

// Where a frame's time goes, once in 30 s online, as the PC's NoteFrameTime (08.12.2026: two PC hosts' frame rate
// halved while a partner played, and no log told where the time went): the game's update and drawing, ours, and the
// three of our updates that took the most
struct FrameTime {
    uint64_t since = 0;
    double last = 0.0, frames = 0.0, gap = 0.0, game = 0.0, ours = 0.0, draw = 0.0;
    std::vector<std::pair<const char*, double>> parts;  // ours by the update it went to (one name per call site)
} g_frameTime;

void Timed(const char* name, double ms) {
    for (auto& part : g_frameTime.parts)
        if (part.first == name) {
            part.second += ms;
            return;
        }
    g_frameTime.parts.push_back({name, ms});
}

#define TIMED(call)                                      \
    do {                                                 \
        double timedFrom = NowSeconds();                 \
        call;                                            \
        Timed(#call, (NowSeconds() - timedFrom) * 1000); \
    } while (0)

// `start`: when Tick began; `game`: the game's update and drawing (our HUD inside it), `ours`: our updates after it, ms
void NoteFrameTime(double start, double game, double ours) {
    FrameTime& f = g_frameTime;
    double gap = f.last > 0.0 ? (start - f.last) * 1000.0 : 0.0;
    f.last = start;
    uint64_t now = NowMs();
    bool online = net::Net().Online();
    if (!online || gap <= 0.0 || gap > 1000.0) {  // offline, or a pause, a load: not a frame's time
        if (!online) f.since = 0;
        return;
    }
    if (!f.since) {
        auto keep = std::move(f.parts);
        f = {}, f.since = now, f.last = start, f.parts = std::move(keep);
        patches::TakeShown(), cleo::TakeSpentMs();
        for (auto& part : f.parts) part.second = 0.0;
        return;
    }
    ++f.frames, f.gap += gap, f.game += game, f.ours += ours;
    if (now - f.since < 30000) return;
    std::sort(f.parts.begin(), f.parts.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    // The game's call comes more often than it draws (one before its limit's time draws nothing), so the drawn frames are
    // counted at the screen (22.12: loads read as 787 fps and no line told a limit of 30 from a slow phone)
    patches::Shown shown = patches::TakeShown();
    double drawn = std::max(1u, shown.frames), scripts = cleo::TakeSpentMs();
    std::string top;
    for (size_t i = 0; i < f.parts.size() && i < 3; ++i)
        top += Format("%s%s %.2f", i ? ", " : "", f.parts[i].first, f.parts[i].second / drawn);
    bool mission = net::Net().IsHost() ? storysender::MissionSending() : hostmission::Running();
    LOGI("Frames over %.0f s: %.0f drawn a second (the game's limit %d), of each %.1f ms: ours %.2f (%s) and %.2f drawing, CLEO %.2f, "
         "the game's own %.2f, the rest %.2f; handing it to the screen %.2f; %.0f calls a second; %u other players%s",
         (now - f.since) / 1000.0, shown.frames * 1000.0 / f.gap, patches::FrameLimit(), f.gap / drawn, f.ours / drawn, top.c_str(),
         f.draw / drawn, scripts / drawn, std::max(0.0, (f.game - f.draw - scripts) / drawn),
         std::max(0.0, (f.gap - f.ours - f.game) / drawn), shown.ms / drawn, f.frames * 1000.0 / f.gap,
         (unsigned)net::Net().Peers().size(), mission ? ", a mission on" : "");
    f.since = 0;
}

bool (*g_tick)(float) = nullptr;
void (*g_hudDraw)() = nullptr;
void (*g_touch)(int, int, int, int) = nullptr;

// Java's GLSurfaceView renderer calls it once a frame (GameNative.implOnDrawFrame): the game's update and its drawing.
// Its answer decides whether the game goes on: implOnDrawFrame sends OS_ApplicationEvent(0) (quit) on false. A hook
// returning nothing quit the game at its start, in CGame::ShutdownRenderWare (22.11.2026).
bool Tick(float dt) {
    double s0 = NowSeconds();
    bool goOn = g_tick(dt);
    double s1 = NowSeconds();
    static bool exitsTold = false;  // why the last runs ended: on the game's thread, once (Java)
    if (!exitsTold) exitsTold = true, exits::LogLastExits();
    if (CoopTestTick) CoopTestTick();
    TIMED(net::Net().Update());
    TIMED(patches::Update());
    TIMED(skygfx::Update());
    TIMED(amlcompat::guard::Update());
    TIMED(amlcompat::Update());
    TIMED(ui::RunAnswers());
    TIMED(players::SendStatus());  // "in game" and G_RESYNC before the frame's announcements
    TIMED(vehicles::Update());  // before the players and people: a copy sits in its car once the car is made
    TIMED(peds::Update());
    TIMED(population::Update());
    TIMED(players::Update());
    TIMED(teleport::Update());
    TIMED(world::Update());
    TIMED(cheats::Update());  // the menu's cheat, between frames as the game applies a typed one
    TIMED(garages::Update());
    TIMED(worldobjects::Update());
    TIMED(props::Update());
    TIMED(exports::Update());
    TIMED(pickups::Update());
    TIMED(gunner::Update());
    TIMED(driveby::Update());
    TIMED(jointjobs::Update());
    TIMED(rctoys::Update());
    TIMED(missionblips::Update());
    TIMED(missionmarkers::Update());
    TIMED(missionwait::Update());
    TIMED(hostcommands::Update());
    TIMED(hostrules::Update());
    TIMED(oncars::Update());
    TIMED(fire::Update());
    TIMED(shots::Update());
    TIMED(hostscenes::Update());
    TIMED(missiontext::Update());
    TIMED(hostmission::Update());
    TIMED(missionobjects::Update());
    TIMED(aboard::Update());
    intents::KeepOnline(net::Net().Online());  // the game kept going out of sight while online (NetService)
    TIMED(missionspeech::Update());
    TIMED(missiontimers::Update());
    TIMED(skins::Update());
    TIMED(skins::UpdateScenes());
    TIMED(skins::UpdateLines());
    TIMED(anims::Update());
    TIMED(anims::PreviewUpdate());
    TIMED(hostworld::Update());
    TIMED(money::Update());
    TIMED(mapedits::Update());
    TIMED(sidejobs::Update());
    TIMED(lobbyhost::Update());
    TIMED(race::Update());
    TIMED(contest::Update());
    TIMED(minigames::Update());
    TIMED(pool::Update());
    TIMED(weapongift::Update());
    TIMED(waypoint::Update());
    TIMED(gps::Update());
    TIMED(voice::Update());
    TIMED(storysender::Update());
    TIMED(sidedone::Update());
    TIMED(property::Update());
    TIMED(entrances::Update());
    TIMED(radio::Update());
    TIMED(gangwars::Update());
    TIMED(trains::Update());
    TIMED(stats::Update());
    TIMED(zones::Update());
    quit::Update();
    NoteFrameTime(s0, (s1 - s0) * 1000, (NowSeconds() - s1) * 1000);
    return goOn;
}

// Render2dStuff calls CHud::Draw and then CFont::RenderFontBuffer: text added here is drawn in the same frame.
void HudDraw() {
    g_hudDraw();
    struct Ours {  // the time of our drawing, every way out of here
        double from = NowSeconds();
        ~Ours() { g_frameTime.draw += (NowSeconds() - from) * 1000; }
    } ours;
    // the frame of a photo (the camera weapon): the game draws no HUD into it (CHud::Draw, CWeapon::ms_bTakePhoto), nor ours
    static auto* takingPhoto = (const uint8_t*)game::Addr("_ZN7CWeapon13ms_bTakePhotoE");
    if (takingPhoto && (*takingPhoto & 1)) return;
    ui::NoteDrawn();
    players::Draw();
    missiontimers::Draw();
    race::Draw();
    contest::Draw();
    pool::Draw();
    missionwait::Draw();
    hostscenes::Draw();
    voice::Draw();
    driveby::Draw();
    chat::Draw();
    connect::Draw();
    skinsmenu::Draw();
    animsmenu::Draw();
    cheatsmenu::Draw();
    cleomenu::Draw();
    ui::DrawDialogs();  // over every window
    if (CoopTestDraw) CoopTestDraw();
}

// The game's menu (MobileMenu::Render, its main menu and its pause menu): with no game running the SA:COOP button, its
// window and the chat over it, as the PC's F9 opens in its menu (23.11); the pause menu over a game has the HUD's button
// CHud::DrawAfterFade draws the game's touch buttons a second time (CTouchInterface::DrawAll at its +0x124, the first is
// Render2dStuff's after CHud::Draw): the chat's keyboard after it, over them (25.11: the fist and the sprint buttons lay
// over its keys)
void (*g_afterFade)() = nullptr;
void AfterFade() {
    g_afterFade();
    chat::DrawKeyboard();
}

void (*g_menuRender)(void*) = nullptr;
void MenuRender(void* menu) {
    g_menuRender(menu);
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    static auto flushText = game::Fn<void (*)()>("_ZN5CFont16RenderFontBufferEv");
    if (!findPlayer || !flushText) return;
    if (findPlayer(-1)) {  // the pause menu over a game: the map's button alone
        if (cheats::DrawMapButton()) flushText();
        return;
    }
    ui::NoteDrawn();
    chat::Draw();
    connect::Draw(true);
    chat::DrawKeyboard();
    ui::DrawDialogs();
    flushText();  // the menu has drawn its own text already
}

// GameNative.implOnTouchStart/Move/End, on Android's UI thread
void TouchEvent(int type, int id, int x, int y) {
    ui::NoteTouch(type, id);
    if (type == 1) cleo::Touch(type, id, x, y, (int)ui::ScreenW(), (int)ui::ScreenH(), false);  // whoever takes the lift: no finger stays down for the scripts
    if (cheats::MapTouch(type, id, x, y)) return;  // the map's button: drawn over the pause menu, where ours are not
    // A finger put down while ours are not on the screen (ui::Shown) is the game's to its lift. What ours last drew went
    // on taking the touches at its old places under the pause menu and the map: the round buttons, the microphone, the
    // chat's lines (a tap there opened the keyboard after the menu), a question's "yes" and "no", and an open window of
    // ours took every touch, so the pause menu the game opens when its app comes back did not answer. The keyboard,
    // drawn in every frame, keeps its touches.
    static std::vector<int> theGames;
    auto held = std::find(theGames.begin(), theGames.end(), id);
    if (type == 2 && ui::TouchDown() && held == theGames.end() && !ui::Shown()) {
        if (chat::Typing() && chat::Touch(type, id, (float)x, (float)y)) return;  // a key of the keyboard: its finger from here on
        theGames.push_back(id);
        held = theGames.end() - 1;
    }
    if (held != theGames.end()) {
        if (type == 1) theGames.erase(held);
        g_touch(type, id, x, y);
        return;
    }
    if (ui::DialogTouch(type, id, x, y)) return;  // a dialog over everything, a question's buttons
    // the chat's keyboard over the rest of ours: every finger put down while it is up (the others still lift where they went)
    if (chat::Typing() && chat::Touch(type, id, (float)x, (float)y)) return;
    if (connect::Touch(type, id, x, y) || chat::Touch(type, id, (float)x, (float)y) || voice::Touch(type, id, x, y)) return;
    aboard::Touch(type, id, (float)x, (float)y);  // the cabin view's look: the game keeps the touch
    driveby::Touch(type, id, (float)x, (float)y);  // the game's buttons of a passenger: ours (the game keeps the touch)
    if (type != 1) cleo::Touch(type, id, x, y, (int)ui::ScreenW(), (int)ui::ScreenH(), ui::TouchDown());  // the scripts' points of the screen
    g_touch(type, id, x, y);
}

// The CLEO scripts of Android/data/<package>/cleo (the launcher's open folder fills it too): nothing at all without one
void StartCleo() {
    const char *data = aml->GetAndroidDataRootPath(), *own = aml->GetDataPath();
    if (!data || !*data || !own || !*own) return;
    std::string root = data, dir = root + "/cleo/", broke;
    EnsureDirectory(Utf8ToWide(dir.substr(0, dir.size() - 1)));
    if (!Cfg().cleo || !cleo::Any(dir)) return;
    std::string told = cleo::guard::Start(dir, std::string(own) + "/cleo-state.bin", root + "/aml_crashlog.txt", broke);
    cleo::mayLaunch = [] {  // the host's game plays the story, a partner's follows it
        auto& s = net::Net();
        if (!s.Online() || s.IsHost()) return true;
        static uint64_t toldMs = 0;
        if (NowMs() - toldMs > 5000) ui::Toast(TR("Миссии запускает хост.", "The host starts the missions."));
        toldMs = NowMs();
        return false;
    };
    cleo::hasMod = [](const char* name, const char* version) { return *version ? aml->HasModOfVersion(name, version) : aml->HasMod(name); };
    cleo::onEnded = cleomenu::Ended;
    if (!cleo::Init(dir, broke)) LOGE("CLEO: some of the game's script functions are missing, no script runs");
    else if (!cleo::Menu().empty()) connect::onScripts = cleomenu::Open;
    if (!told.empty()) aml->ShowToast(true, "%s", told.c_str());
}

}  // namespace

ON_MOD_LOAD() {
    std::string dir = std::string(aml->GetAndroidDataPath()) + "coop";  // Android/data/<package>/files/coop
    EnsureDirectory(Utf8ToWide(dir));
    log::Open(Utf8ToWide(dir + "/coop.log"));
    // Put into 2.00 or 2.10 by hand: their AML is older and has no method for what is asked below (18.12: a call of null)
    if (elf::Library game; !elf::Find("libGame.so", game)) {
        LOGE("SA:COOP is for GTA:SA 2.11.311 (libGame.so) alone: it does nothing in this game");
        return;
    }
    const char* gameVersion = aml->GetAppVersionName();
    LOGI("%s %s for Android, protocol %u, game %s", COOP_NAME, COOP_VERSION_STR, kProtocolVersion,
         gameVersion ? gameVersion : "?");
    // A new player has no coop.ini yet: the phone's language, English when the mod has it not. The launcher makes the file
    // first and by the same rule; this is for a game started without it.
    if (!FileExists(Utf8ToWide(dir + "/coop.ini")))
        if (std::string own = intents::PhoneLanguage(); !own.empty()) i18n::Use(i18n::FromCode(own));
    Cfg().Load(dir);
    if (!game::Bind()) return;
    skygfx::Install(amlcompat::guard::TurnedOff());  // before any mod's OnAllModsLoaded: SkyGFX makes its changes there
    patches::Install();
    if (!game::radar::Install()) LOGE("the radar's traces are missing: no blips of the others");
    if (!game::overlay::Install()) LOGE("the save is not followed: the host's world would stay in our own saves");
    game::overlay::onWorldGone = WorldGone;
    if (!ui::Init()) LOGE("some of the game's drawing functions are missing");
    http::Install();
    ui::InstallPauseGuard();
    ui::w::InstallHooks();
    auto& session = net::Net();
    session.onSystem = [](const std::string& text, uint32_t argb) { chat::Add(text, argb); };
    // our line: /tp and /tphere as the PC's, the rest to the chat with a talk gesture
    chat::onSend = [](const std::string& text) {
        if (CoopTestCommand && CoopTestCommand(text.c_str())) return;
        if (teleport::Command(text)) return;
        if (ChatCommand(text)) return;
        if (!net::Net().Online()) return;
        net::Net().SendChat(text);
        anims::ChatGesture();
    };
    session.onChat = [](uint8_t from, const std::string& text) {
        chat::AddPlayer(net::Net().PeerName(from), players::NameColour(from), text);  // in the colour of its mark
    };
    session.onOffline = [](const std::string& reason) {
        chat::Add(reason.empty() ? TR("Вы вышли из совместной игры.", "You have left the co-op game.") : reason, 0xFFFF6464);
        players::Clear();
        vehicles::Clear();
        peds::Clear();
        population::Clear();
        teleport::Clear();
        missionblips::Clear();
        missionblips::ClearContacts();
        missionmarkers::Clear();
        missionwait::Clear();
        hostcommands::Clear();
        hostcommands::ClearRopes();
        hostrules::Clear();
        oncars::Clear();
        hostscenes::Clear();
        hostmission::Clear();
        missionobjects::Clear();
        aboard::Clear();
        missionspeech::Clear();
        missiontimers::Clear();
        anims::Clear();
        hostworld::Clear();
        waypoint::Clear();
        mapedits::Clear();
        sidejobs::Clear();
        race::Clear();
        contest::Clear();
        minigames::Clear();
        pool::Clear();
        money::Clear();
        weapongift::Clear();
        voice::Clear();
        storysender::Clear();
        sidedone::Clear();
        property::Clear();
        entrances::Clear();
        radio::Clear();
        gangwars::Clear();
        garages::Clear();
        fire::Clear();
        worldobjects::Clear();
        props::Clear();
        exports::Clear();
        pickups::Clear();
        gunner::Clear();
        jointjobs::Clear();
        rctoys::Clear();
        shots::Clear();
        trains::Clear();
        stats::Clear();
        zones::Clear();
        chat::Clear();
        game::overlay::PutBackAll();  // last: what the features above showed over our own world is ours again
        host::OnOffline();
    };
    session.onInvite = [](const std::string& code) {
        if (host::Hosting())
            chat::Add(Format(TR("Код приглашения: %s. Скопировать его можно в окне SA:COOP.",
                                "Invite code: %s. You can copy it in the SA:COOP window."), code.c_str()), 0xFFA0C8FF);
    };
    session.onPeerLeave = [](uint8_t id) {
        players::Remove(id);
        vehicles::OnPeerLeave(id);
        peds::OnPeerLeave(id);
        teleport::OnPeerLeave(id);
        sidejobs::OnPeerLeave(id);
        contest::OnPeerLeave(id);
        minigames::OnPeerLeave(id);
        pool::OnPeerLeave(id);
        money::OnPeerLeave(id);
        weapongift::OnPeerLeave(id);
        waypoint::OnPeerLeave(id);
        voice::OnPeerLeave(id);
        trains::OnPeerLeave(id);
        garages::OnPeerLeave(id);
        fire::OnPeerLeave(id);
        hostrules::OnPeerLeave(id);
        storysender::OnPeerLeave(id);
        rctoys::OnPeerLeave(id);
        props::OnPeerLeave(id);
        shots::OnPeerLeave(id);
        gangwars::OnPeerLeave(id);
        anims::OnPeerLeave(id);
        radio::OnPeerLeave(id);
    };
    session.onPeerJoin = [](uint8_t id) {
        waypoint::OnPeerJoin();
        storysender::OnPeerJoin(id);
        entrances::OnPeerJoin();
        zones::OnPeerJoin();
        garages::OnPeerJoin();
        fire::OnPeerJoin();
        missionwait::OnPeerJoin();
        rctoys::OnPeerJoin();
        gangwars::OnPeerJoin();
        money::OnPeerJoin();
    };
    players::Install();
    vehicles::Install();
    peds::Install();
    population::Install();
    missiontext::Install();
    missionblips::Install();
    missionblips::objectHandle = missionobjects::HandleOf;
    missionblips::hostMissionRunning = hostmission::Running;
    driveby::Install();
    players::fillCommon = driveby::Fill;
    players::toyOf = rctoys::ToyOf;
    players::speaking = voice::Speaking;
    copyped::strikesByActivity = anims::GroundBlowOf;
    property::keepTaken = pickups::KeepTaken;
    missionmarkers::Install();
    missionwait::Install();
    hostcommands::Install();
    hostcommands::hostMission = hostmission::Name;
    hostcommands::objectHandleOf = missionobjects::HandleOf;
    oncars::Install();
    oncars::missionSending = storysender::MissionSending;
    hostrules::Install();
    hostrules::missionSending = storysender::MissionSending;
    hostrules::objectiveAnswer = missionwait::ObjectiveAnswer;
    hostrules::afterCommand = AfterAnyCommand;
    hostrules::missionWanted = storysender::MissionWanted;
    hostrules::missionTune = storysender::MissionTune;
    hostrules::cameraTaken = storysender::CameraTaken;
    hostrules::credits = storysender::Credits;
    hostrules::missionThread = storysender::MissionThread;
    hostrules::noteThread = storysender::NoteMissionThread;
    hostrules::joinedValet = sidejobs::JoinedValet;
    hostrules::ownStoryStart = missionwait::OwnStoryStart;
    hostrules::storyMission = storysender::OurStoryMission;
    storysender::forwardOnly = hostrules::ForwardOnly;
    storysender::hostMinigame = minigames::HostRuns;
    hostscenes::Install();
    hostmission::Install();
    missionobjects::Install();
    aboard::Install();
    hostscenes::onHostMove = aboard::MovedByHost;
    driveby::aboardGun = aboard::GunShown;
    driveby::onAboardGun = aboard::ToggleGun;
    hostscenes::boardHostAircraft = aboard::BoardHostAircraft;
    hostscenes::partnersCar = gunner::IsPartnersCar;
    hostscenes::forgetOwnRide = hostmission::ForgetOwnRide;
    skins::hostSceneHere = hostscenes::HostSceneHere;
    hostscenes::sceneHero = skins::SceneHero;
    hostscenes::sharedCutscene = storysender::SharedCutscene;
    storysender::prepareCutscene = hostscenes::PrepareScene;
    skins::InstallScenes();
    skins::InstallVoice();
    skins::InstallLines();
    missionspeech::onHostLine = skins::HostLine;
    storysender::shownText = skins::ShownLine;
    missiontext::shownText = skins::ShownLine;
    missiontext::sceneHere = hostscenes::HostSceneHere;
    storysender::ownSceneLine = missiontext::NoteOwnSceneLine;
    fire::windowAim = driveby::AimDir;
    missionspeech::Install();
    fire::Install();
    fire::missionSending = storysender::MissionSending;
    shots::Install();
    fire::onRound = shots::OnRound;
    anims::Install();
    anims::InstallPreview();
    hostworld::Install();
    static bool (*ownStory)(void*) = game::holdThread;  // host-world's: our own story under the host's values
    game::holdThread = [](void* s) { return (ownStory && ownStory(s)) || players::ShopOfOthersCar(s); };
    money::Install();
    waypoint::Install();
    gps::Install();
    mapedits::Install();
    zones::Install();
    sidejobs::Install();
    sidejobs::hostOnMission = hostmission::Running;
    sidejobs::onStadiumJoin = contest::PlayedTogether;
    sidejobs::onCalled = contest::JointCalled;
    anims::busyElsewhere = [] { return contest::Active() || pool::Playing() || hostscenes::Watching(); };
    anims::atOthersTable = pool::AtOthersTable;
    game::overlay::coopSave = hostworld::CoopSave;
    game::overlay::coopName = hostworld::HostKey;
    property::keepOwn = hostworld::KeepOwn;
    hostworld::missionWeaponUnder = hostmission::MissionWeaponUnder;
    hostworld::hostMissionRuns = hostmission::Running;
    sidejobs::onDrop = [] {  // what a joined side job showed here goes with it
        missionblips::Clear();
        missionmarkers::Clear();
        missiontimers::Clear();
    };
    hostmission::onStart = sidejobs::OnHostMission;
    race::Install();
    sidejobs::ringsShown = missionmarkers::Checkpoints;
    race::sideHelpers = sidejobs::Helpers;
    race::storyRace = [] { return net::Net().IsHost() && storysender::MissionSending() && !sidejobs::Owning(); };
    race::hostMission = hostmission::Name;
    contest::Install();
    contest::hostOnMission = hostmission::Running;
    minigames::Install();
    minigames::hostOnMission = hostmission::Running;
    minigames::replicating = storysender::MissionSending;
    missiontimers::ownDance = minigames::OwnDance;
    storysender::partnerJudges = minigames::PartnerJudges;
    pool::Install();
    pedspeech::Install();
    pool::onStart = contest::Drop;
    pool::heldCopy = props::HeldCopy;
    contest::poolExpect = pool::Expect;
    contest::poolForget = pool::Forget;
    contest::poolPlaying = pool::Playing;
    contest::poolLeaves = pool::Leaves;
    contest::poolAsk = pool::Ask;
    contest::poolBetting = pool::Betting;
    hostrules::tableBusy = pool::Playing;
    hostrules::partnerHolds = storysender::PartnerHolds;
    hostrules::scmObjectMoves = storysender::AnnounceScm;
    hostrules::craneMoves = storysender::AnnounceCrane;
    hostrules::objectId = storysender::ObjectId;
    missionobjects::ownerHold = storysender::HoldFrom;
    missionobjects::ownedHere = storysender::OwnsObject;
    storysender::toyOf = rctoys::ToyOf;
    contest::sideJoined = sidejobs::Joined;
    weapongift::Install();
    voice::Install();
    storysender::Install();
    sidedone::Install();
    property::Install();
    entrances::Install();
    entrances::hostOnMission = hostmission::Running;
    radio::Install();
    gangwars::Install();
    gangwars::hostOnMission = hostmission::Running;
    garages::Install();
    garages::hostOnMission = hostmission::Running;
    garages::sceneHere = hostscenes::HostSceneHere;
    hostmission::sceneHere = hostscenes::HostSceneHere;
    population::hostOnMission = hostmission::Running;
    population::sideSource = [] { return sidejobs::Owning() ? net::Net().MyId() : sidejobs::JobOwner(); };
    population::toyOf = rctoys::ToyOf;
    missionwait::hostOnMission = hostmission::Running;
    sidejobs::sideThread = hostmission::SideThread;
    teleport::hostOnMission = hostmission::Running;
    vehicles::hostOnMission = hostmission::Running;
    missionwait::sideThread = hostmission::SideThread;
    missionwait::sideJoined = sidejobs::Joined;
    hostmission::sideJoined = sidejobs::Joined;
    trains::Install();
    trains::hostOnMission = [] { return net::Net().IsHost() ? storysender::MissionSending() : hostmission::Running(); };
    stats::Install();
    hostworld::onAsk = storysender::VarsAsked;
    hostworld::onWritten = exports::Rebase;
    hostworld::hostGarages = garages::TakeHostNames;
    hostworld::hostSceneHere = hostscenes::HostSceneHere;
    hostworld::waitsForPartners = missionwait::CanStartNow;
    storysender::sideOwning = sidejobs::Owning;
    sidejobs::onOwnerResync = storysender::ResendAll;
    connect::onSkins = skinsmenu::Open;
    connect::onAnims = animsmenu::Open;
    connect::onCheats = cheatsmenu::Open;
    connect::Install();
    quit::onLeave = [] {
        lobbyhost::Leave();
        if (host::Hosting()) host::Stop();
        else net::Net().Disconnect();
        skygfx::Ran();
        amlcompat::guard::Ran();
        cleo::guard::Ran();
    };
    quit::onBack = connect::Close;
    quit::Install();
    hostmission::onEnd = [] {  // what the host's mission showed here goes with it
        missionblips::Clear();
        missionmarkers::Clear();
        missiontimers::Clear();
        hostscenes::Clear();
        hostworld::AskSoon();
        mapedits::MissionEnded();
        hostcommands::Clear();  // its animation files let go, its doors and people done
    };
    missiontimers::Install();
    teleport::Install();
    world::Install();
    worldobjects::Install();
    props::Install();
    cheats::Install();
    cheats::InstallMapTeleport();
    cheats::riding = aboard::OffShown;
    exports::Install();
    pickups::Install();
    gunner::Install();
    jointjobs::Install();
    rctoys::Install();
    rctoys::missionSending = storysender::MissionSending;
    jointjobs::helpers = sidejobs::Helpers;
    jointjobs::rangeJoinedTo = [](uint8_t owner) { return sidejobs::JoinedTo(owner, "shrange"); };
    jointjobs::jobOwner = sidejobs::JobOwner;
    jointjobs::sendAlarm = sidejobs::SendAlarm;
    sidejobs::onLoot = jointjobs::Stashed;
    sidejobs::onAlarm = jointjobs::Alarm;
    sidejobs::onTaken = jointjobs::Taken;
    jointjobs::joined = [](const char* job) { return sidejobs::JoinedTo(sidejobs::JobOwner(), job); };
    jointjobs::sendBurglary = sidejobs::SendBurglary;
    jointjobs::sendRepair = sidejobs::SendRepair;
    missiontimers::burglaryNoise = jointjobs::OwnNoise;
    hostrules::jointWatched = WatchedJoint;
    hostrules::jointBefore = JointBefore;
    hostrules::jointAnswer = JointAnswer;
    hostrules::jointAfter = JointAfter;
    storysender::ownsJoint = sidejobs::Owning;
    storysender::partnerHit = jointjobs::PartnerHit;
    gunner::hostOnMission = hostmission::Running;
    gunner::hostMission = [] {
        static std::string name;
        name = hostmission::Name();
        return name.c_str();
    };
    oncars::hostAttached = gunner::OnHostAttached;
    pickups::runningScript = hostrules::RunningScript;
    pickups::missionSending = storysender::MissionSending;
    peds::missionSending = storysender::MissionSending;
    peds::hostStoryRuns = [] { return net::Net().IsHost() ? storysender::MissionSending() : hostmission::Running(); };
    pickups::hostStoryRuns = [] { return net::Net().IsHost() ? storysender::MissionSending() : hostmission::Running(); };
    props::sharedElsewhere = [](void* o) { return missionobjects::IsCopy(o) || storysender::OwnsObject(o); };
    props::rangeJoined = [](uint8_t owner) { return sidejobs::JoinedTo(owner, "shrange"); };
    vehicles::onResync = [](uint8_t id) {  // another game started over: what it knew of ours goes again
        worldobjects::OnPeerResync(id);
        props::OnPeerResync(id);
        pickups::OnPeerResync(id);
        storysender::OnPeerResync(id);
        missionobjects::OnPeerResync(id);
        aboard::OnPeerResync();
        contest::OnPeerResync(id);
        // the PC modules' OnPeerResync: what we sent it goes again, what it had of its old world goes
        entrances::OnPeerJoin();
        zones::OnPeerJoin();
        garages::OnPeerJoin();
        fire::OnPeerJoin();
        fire::OnPeerLeave(id);
        trains::OnPeerLeave(id);
        gangwars::OnPeerResync(id);
    };
    StartCleo();  // after story-sender: its count of the scripts' frames stays the game's alone
    bool ok = game::Hook("_Z18OS_ApplicationTickf", (void*)Tick, (void**)&g_tick);
    ok &= game::Hook("_ZN4CHud4DrawEv", (void*)HudDraw, (void**)&g_hudDraw);
    game::Hook("_ZN10MobileMenu6RenderEv", (void*)MenuRender, (void**)&g_menuRender);
    game::Hook("_ZN4CHud13DrawAfterFadeEv", (void*)AfterFade, (void**)&g_afterFade);  // logs a miss itself
    ok &= game::Hook("_Z14AND_TouchEventiiii", (void*)TouchEvent, (void**)&g_touch);
    LOGI(ok ? "hooks set, dialogs %s" : "some hooks are missing, dialogs %s", ui::DialogsAvailable() ? "on" : "off");
}

// every mod's OnModLoad has run: what the mods made for 2.10 got here (features/aml-compat)
ON_ALL_MODS_LOAD() {
    if (elf::Library game; elf::Find("libGame.so", game)) amlcompat::Report();
}

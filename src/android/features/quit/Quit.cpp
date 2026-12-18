#include "features/quit/Quit.h"

#include <cstdint>
#include <cstdlib>

#include "common/lib/log/Log.h"
#include "shared/game/Game.h"
#include "shared/platform/exits/Exits.h"

namespace coop::quit {

void (*onLeave)() = nullptr;
bool (*onBack)() = nullptr;

namespace {

int g_step = 0;         // 0 nobody quits, 1 asked for, 2 the network game ended the frame before
bool g_noLauncher = false;  // an APK without it: the game's own quit, as it was
void (*o_quit)() = nullptr;
int (*KeyState)(int) = nullptr;

int32_t& QuitFlag() { return game::Field<int32_t>((void*)game::Addr("RsGlobal"), 0x14); }  // RsGlobal.quit

// YesNoScreen::YesFunc, inside MobileMenu::Update: the rest waits for our frame, the menu goes on with its screens
void OnYes(void*) {
    if (!g_step) g_step = 1;
}

// OS_Quit (Java's MiscServices.quit: finishAffinity). MainMenuScreen::Update (0x70EAF0) calls it on Back in the title's
// menu (the key 0 just pressed, 3), with RsGlobal.quit set, on which the game's loop ends: it goes on till the launcher
// is up. Any other caller keeps the game's own way.
void H_quit() {
    if (g_noLauncher || !KeyState || KeyState(0) != 3) return o_quit();
    QuitFlag() = 0;
    if (onBack && onBack()) return;
    OnYes(nullptr);
}

}  // namespace

void Install() {
    KeyState = game::Fn<decltype(KeyState)>("_Z17LIB_KeyboardState13OSKeyboardKey");
    game::Hook("_Z7OS_Quitv", (void*)H_quit, (void**)&o_quit);  // logs a miss itself
}

void Ask(bool inGame) {
    // as DeleteScreenSelection::HandleInput (0x719A60) asks about a save: a YesNoScreen of 0x80 bytes from operator new
    // (libc++_shared's: malloc; the menu deletes it), its title, its question, yes with its argument, no, Back allowed;
    // PushScreen gives it the screen below. The texts are the PC game's, in every language of the phone's.
    static auto make = game::Fn<void (*)(void*, const char*, const char*, void (*)(void*), void*, void (*)(void*), bool)>(
        "_ZN11YesNoScreenC2EPKcS1_PFvPvES2_S4_b");
    static auto push = game::Fn<void (*)(void*, bool)>("_ZN10MenuScreen10PushScreenEPS_b");
    void* screen = make && push ? malloc(0x80) : nullptr;
    if (!screen) return OnYes(nullptr);
    make(screen, "FEP_QUI", inGame ? "FEQ_SRE" : "FEQ_SRW", OnYes, nullptr, nullptr, true);
    push(screen, false);
}

void Update() {
    if (!g_step) return;
    if (g_step == 1) {  // the world without the others has a frame to settle before it is saved
        LOGI("The player quits the game");
        g_step = 2;
        if (onLeave) onLeave();
        return;
    }
    if (g_step != 2) return;
    g_step = 3;  // once
    // The game's own pause now, in its thread: the save for «Resume» is written here (OS_ApplicationEvent 8). Java only
    // queues it when the activity pauses, and the launcher, opening meanwhile, would end this process in the middle of
    // the file. Java's own call after this one does nothing (the pause is on already).
    if (auto pause = game::Fn<void (*)(void*, void*)>("Java_com_rockstargames_oswrapper_GameNative_implOnPause")) pause(nullptr, nullptr);
    if (exits::ToLauncher()) return;  // it ends this process
    LOGW("No launcher in this APK: the game's own quit");
    g_noLauncher = true;
    QuitFlag() = 1;
    if (o_quit) o_quit();
}

}  // namespace coop::quit

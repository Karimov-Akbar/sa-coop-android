#include "app/patches/ScreenRate.h"

#include <jni.h>
#include <mod/amlmod.h>

#include <atomic>
#include <cmath>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"

namespace coop::patches {

// DoGameState draws a frame on the first refresh of the screen past 1/60 s since the last (RsGlobal.maxFPS, REA 0x3682B4;
// its own limiter and a script's lock of the pad make it 30). 60 and 120 Hz divide by that, 90 and 144 do not: a 90 Hz
// tablet showed 45 frames a second in the open and 30 where a frame took longer, with the limiter off (19.12). Such a
// screen is asked for 60 Hz while the game runs, but not once something (MoreSettings' «FPS Limit») has put the game's
// limit above 60: then the screen's own rate is what the player wants.
namespace {

float g_want = 0;  // what the window is asked for; 0: nothing, the screen's own

void AskOnUi(void*) {
    JavaVM* vm = aml ? aml->GetJavaVM() : nullptr;
    JNIEnv* env = nullptr;
    if (!vm || vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK || !env) return;
    jobject activity = aml->GetCurrentActivity();
    if (!activity || env->PushLocalFrame(8) != 0) return;
    jmethodID getWindow = env->GetMethodID(env->GetObjectClass(activity), "getWindow", "()Landroid/view/Window;");
    jobject window = getWindow ? env->CallObjectMethod(activity, getWindow) : nullptr;
    if (window && !env->ExceptionCheck()) {
        jclass wc = env->GetObjectClass(window);
        jmethodID get = env->GetMethodID(wc, "getAttributes", "()Landroid/view/WindowManager$LayoutParams;");
        jmethodID set = get ? env->GetMethodID(wc, "setAttributes", "(Landroid/view/WindowManager$LayoutParams;)V") : nullptr;
        jobject params = set ? env->CallObjectMethod(window, get) : nullptr;
        jfieldID rate = params ? env->GetFieldID(env->GetObjectClass(params), "preferredRefreshRate", "F") : nullptr;
        if (rate) {
            env->SetFloatField(params, rate, g_want);
            env->CallVoidMethod(window, set, params);
        }
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        LOGW("Screen: its refresh rate could not be asked for");
    }
    env->PopLocalFrame(nullptr);
}

// The game's limit of 30 frames a second (setting 30, MobileSettings::settings +0x4C0: 1 in its setupValues) is on from the
// start, and turned off it comes back by itself: every three minutes DoGameState (0x3689D8) puts it on for good once the
// mean frame was longer than 20 ms, with nothing told to the player. 22.12: a phone whose data had been cleared held 30
// for the whole evening. So it is turned off once, and after that it is the player's alone (the game's display settings).
constexpr int kLimiter = 30, kSettingSize = 0x28, kSettingNow = 0x10, kDoGameStateSize = 0x8C8;
void (*o_setSetting)(int, int) = nullptr;
void H_setSetting(int setting, int value) {
    static const uintptr_t state = game::Addr("_Z11DoGameStatef");
    uintptr_t from = (uintptr_t)__builtin_return_address(0);
    if (setting == kLimiter && from > state && from < state + kDoGameStateSize) {
        static bool told = false;
        if (!told) told = true, LOGI("The game would limit itself to 30 frames a second (its mean is under 50): left off");
        return;
    }
    o_setSetting(setting, value);
}

void FreeLimiterOnce() {
    static auto* state = (const int32_t*)game::Addr("gGameState");
    static auto* settings = (uint8_t*)game::Addr("_ZN14MobileSettings8settingsE");
    static auto save = game::Fn<void (*)()>("_Z17Menu_SaveSettingsv");
    if (Cfg().limiterFreed || !state || *state != 10 || !settings || !save) return;  // 10: the game itself, its settings are read
    int32_t& now = game::Field<int32_t>(settings, kLimiter * kSettingSize + kSettingNow);
    LOGI("The game's limit of 30 frames a second was %s: off once, the player's own from here", now ? "on" : "off");
    if (now) now = 0, save();
    Cfg().limiterFreed = true;
    Cfg().Save();
}

// eglSwapBuffers, on whichever thread the game's render queue runs
std::atomic<uint32_t> g_shown{0}, g_shownUs{0};
void (*o_swap)() = nullptr;
void H_swap() {
    double from = NowSeconds();
    o_swap();
    g_shown.fetch_add(1, std::memory_order_relaxed);
    g_shownUs.fetch_add((uint32_t)((NowSeconds() - from) * 1e6), std::memory_order_relaxed);
}

}  // namespace

bool InstallFrameLimit() {
    bool ok = game::Hook("_ZN14MobileSettings3SetE13MobileSettingi", (void*)H_setSetting, (void**)&o_setSetting);
    return game::Hook("_Z20OS_ScreenSwapBuffersv", (void*)H_swap, (void**)&o_swap) && ok;
}

int FrameLimit() {
    static auto* rs = (const uint8_t*)game::Addr("RsGlobal");
    return rs ? game::Field<int32_t>(rs, 0x10) : 0;
}

Shown TakeShown() { return {g_shown.exchange(0), g_shownUs.exchange(0) / 1000.0}; }

void UpdateScreenRate() {
    static uint64_t next = 0;
    uint64_t now = NowMs();
    if (!aml || now < next) return;
    static auto* rs = (const uint8_t*)game::Addr("RsGlobal");
    if (!rs) return;
    bool first = next == 0;
    next = now + 5000;
    float rate = aml->GetRefreshRate();
    if (rate < 30.0f || rate > 1000.0f) return;
    static float told = 0;
    if (std::fabs(rate - told) > 1.0f) told = rate, LOGI("Screen: %.0f Hz", rate);
    if (first) return;  // the game's window is settled by the next look
    FreeLimiterOnce();
    int limit = game::Field<int32_t>(rs, 0x10);
    float over = std::fmod(rate, 60.0f);
    float want = limit > 60 ? 0.0f : g_want > 0 || (rate > 62.0f && over > 2.0f && over < 58.0f) ? 60.0f : 0.0f;
    if (want == g_want) return;
    g_want = want;
    LOGI(want > 0 ? "Screen: asked for 60 Hz, the game's 60 frames a second do not fit its own rate"
                  : "Screen: its own rate again, the game's limit is above 60");
    aml->PushToJavaUIThread(AskOnUi, nullptr);
}

}  // namespace coop::patches

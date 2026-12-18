#include "app/patches/IdleWait.h"

#include <jni.h>
#include <mod/amlmod.h>
#include <unistd.h>

#include <atomic>

#include "common/lib/log/Log.h"
#include "shared/game/Game.h"

namespace coop::patches {

// The game's Java thread (GameThread$ExecutorThread.guardedRun) runs the queued events and then draws a frame only while
// its view has the focus: with none (the app in the background, a dialog on top) it went round again at once, never
// waiting, a core at full speed. Android closed the game in the background for it after 5 minutes ("excessive cpu",
// 33-63% over 5 minutes, 06.12 and 07.12). tools/android_patch.py (idle_wait) makes that loop ask
// GameNative.implIsInitialized() on every round, before the focus; here it sleeps a frame on the game's thread when no
// frame was drawn since its last round. Drawing, the loop waits for the screen itself: no sleep then. Without the
// patched dex the method is asked only before a frame, and it never sleeps.
namespace {
using IsInitializedFn = jboolean (*)(JNIEnv*, jclass);
using DrawFrameFn = void (*)(JNIEnv*, jclass, jfloat);
IsInitializedFn g_isInitialized = nullptr;
DrawFrameFn g_drawFrame = nullptr;
std::atomic<pid_t> g_gameTid{0};
std::atomic<uint32_t> g_frames{0};
uint32_t g_seen = 0;  // the game's thread alone

jboolean JNICALL IsInitialized(JNIEnv* env, jclass cls) {
    jboolean ready = g_isInitialized(env, cls);
    if (gettid() == g_gameTid.load(std::memory_order_relaxed)) {  // not GameActivityBase.onCreate on the UI thread
        uint32_t frames = g_frames.load(std::memory_order_relaxed);
        if (frames == g_seen) usleep(16000);  // a frame's time: its events still run 60 times a second
        g_seen = frames;
    }
    return ready;
}

void JNICALL DrawFrame(JNIEnv* env, jclass cls, jfloat dt) {
    g_gameTid.store(gettid(), std::memory_order_relaxed);
    g_frames.fetch_add(1, std::memory_order_relaxed);
    g_drawFrame(env, cls, dt);
}
}  // namespace

void BindIdleWait() {
    static bool done = false;
    if (done) return;
    done = true;
    g_isInitialized = game::Fn<IsInitializedFn>("Java_com_rockstargames_oswrapper_GameNative_implIsInitialized");
    g_drawFrame = game::Fn<DrawFrameFn>("Java_com_rockstargames_oswrapper_GameNative_implOnDrawFrame");
    JavaVM* vm = aml ? aml->GetJavaVM() : nullptr;
    JNIEnv* env = nullptr;
    if (!g_isInitialized || !g_drawFrame || !vm || vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        LOGW("Idle loop: a part of the game is missing, it keeps going round at full speed in the background");
        return;
    }
    jclass cls = env->FindClass("com/rockstargames/oswrapper/GameNative");
    if (!cls) {
        env->ExceptionClear();
        LOGW("Idle loop: no GameNative class here");
        return;
    }
    g_gameTid.store(gettid(), std::memory_order_relaxed);  // this is the game's thread: inside its frame
    // the frames' count first: the sleep alone, with no frame ever counted, would wait in every round, drawn or not
    const JNINativeMethod draw = {"implOnDrawFrame", "(F)V", (void*)DrawFrame};
    const JNINativeMethod ready = {"implIsInitialized", "()Z", (void*)IsInitialized};
    if (env->RegisterNatives(cls, &draw, 1) != JNI_OK || env->RegisterNatives(cls, &ready, 1) != JNI_OK) {
        env->ExceptionClear();
        LOGW("Idle loop: the game's methods could not be bound");
    } else {
        LOGI("Idle loop: the game's thread sleeps a frame when it draws none (the app in the background)");
    }
    env->DeleteLocalRef(cls);
}

}  // namespace coop::patches

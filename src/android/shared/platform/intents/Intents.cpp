#include "shared/platform/intents/Intents.h"

#include <android/api-level.h>
#include <jni.h>
#include <mod/amlmod.h>

#include <cctype>
#include <cstring>
#include <memory>

#include "common/lib/log/Log.h"
#include "shared/lang/Lang.h"

namespace coop::intents {

namespace {

JNIEnv* Env() {
    JavaVM* vm = aml ? aml->GetJavaVM() : nullptr;
    JNIEnv* env = nullptr;
    if (!vm) return nullptr;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    return env;
}

// a call's exception cleared: false when there was one
bool Fine(JNIEnv* env, const char* what) {
    if (!env->ExceptionCheck()) return true;
    env->ExceptionClear();
    LOGW("Android: %s failed", what);
    return false;
}

// an Intent naming the launcher's service, by its name: the system's class loader finds no class of the app's here
jobject ServiceIntent(JNIEnv* env, jobject ctx) {
    jclass ic = env->FindClass("android/content/Intent");
    if (!Fine(env, "Intent") || !ic) return nullptr;
    jmethodID ctor = env->GetMethodID(ic, "<init>", "()V");
    jmethodID setClass = env->GetMethodID(ic, "setClassName", "(Landroid/content/Context;Ljava/lang/String;)Landroid/content/Intent;");
    jmethodID put = env->GetMethodID(ic, "putExtra", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;");
    jobject intent = Fine(env, "Intent's methods") && ctor && setClass && put ? env->NewObject(ic, ctor) : nullptr;
    if (intent) {
        jstring name = env->NewStringUTF("com.sacoop.launcher.NetService");
        jobject r = env->CallObjectMethod(intent, setClass, ctx, name);
        if (r) env->DeleteLocalRef(r);
        env->DeleteLocalRef(name);
        jstring key = env->NewStringUTF("text");
        jstring text = env->NewStringUTF(TR("SA:COOP: игра по сети", "SA:COOP: online game"));
        r = env->CallObjectMethod(intent, put, key, text);
        if (r) env->DeleteLocalRef(r);
        env->DeleteLocalRef(key), env->DeleteLocalRef(text);
        if (!Fine(env, "the service's intent")) env->DeleteLocalRef(intent), intent = nullptr;
    }
    env->DeleteLocalRef(ic);
    return intent;
}

bool g_kept = false;

void Service(bool start) {
    JNIEnv* env = Env();
    jobject ctx = env && aml ? aml->GetAppContextObject() : nullptr;
    if (!ctx) return;
    jobject intent = ServiceIntent(env, ctx);
    if (!intent) return;
    jclass cc = env->GetObjectClass(ctx);
    if (start) {
        // startForegroundService since Android 8; with no such service (an APK without the launcher) it gives null
        bool fg = android_get_device_api_level() >= 26;
        jmethodID m = env->GetMethodID(cc, fg ? "startForegroundService" : "startService",
                                       "(Landroid/content/Intent;)Landroid/content/ComponentName;");
        jobject r = Fine(env, "startForegroundService") && m ? env->CallObjectMethod(ctx, m, intent) : nullptr;
        bool ok = Fine(env, "the online notification's start") && r;
        LOGI(ok ? "Android: online, the notification keeps the game going out of sight" : "Android: no service to keep the game going out of sight");
        if (r) env->DeleteLocalRef(r);
    } else {
        jmethodID m = env->GetMethodID(cc, "stopService", "(Landroid/content/Intent;)Z");
        if (Fine(env, "stopService") && m) env->CallBooleanMethod(ctx, m, intent);
        Fine(env, "the online notification's stop");
    }
    env->DeleteLocalRef(cc);
    env->DeleteLocalRef(intent);
}

struct ShareJob {
    std::string text, title;
};
void ShareOnUi(void* data) {
    std::unique_ptr<ShareJob> job((ShareJob*)data);
    JNIEnv* env = Env();
    jobject activity = env && aml ? aml->GetCurrentActivity() : nullptr;
    if (!activity) return;
    jclass ic = env->FindClass("android/content/Intent");
    if (!Fine(env, "Intent") || !ic) return;
    jmethodID ctor = env->GetMethodID(ic, "<init>", "(Ljava/lang/String;)V");
    jmethodID setType = env->GetMethodID(ic, "setType", "(Ljava/lang/String;)Landroid/content/Intent;");
    jmethodID put = env->GetMethodID(ic, "putExtra", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;");
    jmethodID chooser = env->GetStaticMethodID(ic, "createChooser", "(Landroid/content/Intent;Ljava/lang/CharSequence;)Landroid/content/Intent;");
    jclass ac = env->GetObjectClass(activity);
    jmethodID startActivity = env->GetMethodID(ac, "startActivity", "(Landroid/content/Intent;)V");
    if (!Fine(env, "the share's methods") || !ctor || !setType || !put || !chooser || !startActivity) {
        env->DeleteLocalRef(ic), env->DeleteLocalRef(ac);
        return;
    }
    jstring action = env->NewStringUTF("android.intent.action.SEND"), type = env->NewStringUTF("text/plain"),
            key = env->NewStringUTF("android.intent.extra.TEXT"), text = env->NewStringUTF(job->text.c_str()),
            title = env->NewStringUTF(job->title.c_str());
    jobject send = env->NewObject(ic, ctor, action);
    jobject r1 = send ? env->CallObjectMethod(send, setType, type) : nullptr;
    jobject r2 = send ? env->CallObjectMethod(send, put, key, text) : nullptr;
    jobject pick = send && Fine(env, "the shared text") ? env->CallStaticObjectMethod(ic, chooser, send, title) : nullptr;
    if (pick && Fine(env, "the share's chooser")) env->CallVoidMethod(activity, startActivity, pick);
    Fine(env, "the share");
    for (jobject o : {(jobject)action, (jobject)type, (jobject)key, (jobject)text, (jobject)title, send, r1, r2, pick, (jobject)ic, (jobject)ac})
        if (o) env->DeleteLocalRef(o);
}

}  // namespace

void KeepOnline(bool online) {
    if (online == g_kept) return;
    g_kept = online;
    Service(online);
}

void Share(const std::string& text, const std::string& title) {
    if (!aml) return;
    auto* job = new ShareJob{text, title};
    if (!aml->PushToJavaUIThread(ShareOnUi, job)) delete job;
}

std::string PhoneLanguage() {
    JNIEnv* env = Env();
    if (!env && aml) env = aml->GetJNIEnvironment();  // while the mods load: the loading thread's own
    std::string out;
    if (!env || env->PushLocalFrame(8) != JNI_OK) return out;
    jclass locale = env->FindClass("java/util/Locale");
    jmethodID def = locale ? env->GetStaticMethodID(locale, "getDefault", "()Ljava/util/Locale;") : nullptr;
    jmethodID name = def ? env->GetMethodID(locale, "getLanguage", "()Ljava/lang/String;") : nullptr;
    jobject own = name ? env->CallStaticObjectMethod(locale, def) : nullptr;
    auto language = own ? (jstring)env->CallObjectMethod(own, name) : nullptr;
    if (Fine(env, "the phone's language") && language)
        if (const char* s = env->GetStringUTFChars(language, nullptr)) {
            out = s;
            env->ReleaseStringUTFChars(language, s);
        }
    env->PopLocalFrame(nullptr);
    return out == "in" ? "id" : out;  // Indonesian by its old code, as Java has it before Android 14
}

}  // namespace coop::intents

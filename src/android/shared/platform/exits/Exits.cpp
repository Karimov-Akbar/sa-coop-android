#include "shared/platform/exits/Exits.h"

#include <android/api-level.h>
#include <jni.h>
#include <mod/amlmod.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <utility>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/platform/exits/Tombstone.h"

namespace coop::exits {

namespace {

JNIEnv* Env() {
    JavaVM* vm = aml ? aml->GetJavaVM() : nullptr;
    JNIEnv* env = nullptr;
    if (!vm) return nullptr;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    return env;
}

// ApplicationExitInfo.REASON_*
const char* ReasonName(int r) {
    static const char* const names[] = {"unknown", "exit self", "signalled", "LOW MEMORY (the system killed it)", "crash (Java)",
                                        "CRASH (native)", "ANR (hung)", "initialisation failure", "permission change",
                                        "too many resources", "user requested", "user stopped", "dependency died", "other",
                                        "FROZEN (cached)", "package state change", "package updated"};
    return r >= 0 && r < (int)(sizeof names / sizeof names[0]) ? names[r] : "?";
}

long MemInfo(const char* key) {  // kB of a /proc/meminfo line, -1: none
    FILE* f = fopen("/proc/meminfo", "r");
    if (!f) return -1;
    char line[128];
    long v = -1;
    size_t n = strlen(key);
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, n) && line[n] == ':') {
            v = atol(line + n + 1);
            break;
        }
    fclose(f);
    return v;
}

long OwnRss() {  // kB, -1: none
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return -1;
    char line[128];
    long v = -1;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "VmRSS:", 6)) {
            v = atol(line + 6);
            break;
        }
    fclose(f);
    return v;
}

}  // namespace

std::string Memory() {
    long avail = MemInfo("MemAvailable"), total = MemInfo("MemTotal"), rss = OwnRss();
    return Format("свободно %ld из %ld МБ, игра %ld МБ", avail / 1024, total / 1024, rss / 1024);
}

namespace {

struct Exit {
    int reason = 0, status = 0;
    long long ms = 0, pss = 0, rss = 0;
    std::string text;
    std::vector<uint8_t> trace;  // a native crash's tombstone (Android 12 and on)
};

constexpr int kCrashNative = 5;  // ApplicationExitInfo.REASON_CRASH_NATIVE

// a Java InputStream's bytes, at most `most`, the stream closed after
std::vector<uint8_t> ReadStream(JNIEnv* env, jobject stream, size_t most) {
    std::vector<uint8_t> out;
    jclass cls = env->FindClass("java/io/InputStream");
    jmethodID read = cls ? env->GetMethodID(cls, "read", "([B)I") : nullptr;
    jmethodID close = cls ? env->GetMethodID(cls, "close", "()V") : nullptr;
    jbyteArray buf = read ? env->NewByteArray(65536) : nullptr;
    while (buf && out.size() < most) {
        jint n = env->CallIntMethod(stream, read, buf);
        if (env->ExceptionCheck() || n <= 0) break;
        size_t at = out.size();
        out.resize(at + (size_t)n);
        env->GetByteArrayRegion(buf, 0, n, (jbyte*)out.data() + at);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (close) env->CallVoidMethod(stream, close);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return out;
}

// the app's last ends, the newest first (getHistoricalProcessExitReasons gives them so); none before Android 11 or
// without the app's context yet
std::vector<Exit> ReadExits(int most) {
    std::vector<Exit> out;
    // 05.12.2026: Android 9 aborted the game in the first frame: the missing ApplicationExitInfo left a
    // ClassNotFoundException pending, and ART aborts on the next FindClass with one pending
    if (android_get_device_api_level() < 30) return out;
    JNIEnv* env = Env();
    jobject ctx = env ? aml->GetAppContextObject() : nullptr;
    if (!ctx || env->PushLocalFrame(32) != JNI_OK) return out;
    auto bad = [env](bool fail) {
        if (env->ExceptionCheck()) env->ExceptionClear(), fail = true;
        return fail;
    };
    auto find = [env](const char* name) {  // no JNI call may follow a pending exception
        jclass c = env->FindClass(name);
        if (env->ExceptionCheck()) env->ExceptionClear(), c = nullptr;
        return c;
    };
    jclass ctxCls = find("android/content/Context"), amCls = find("android/app/ActivityManager");
    jclass infoCls = find("android/app/ApplicationExitInfo"), listCls = find("java/util/List");
    if (bad(!ctxCls || !amCls || !infoCls || !listCls)) {  // before Android 11: no such record
        env->PopLocalFrame(nullptr);
        return out;
    }
    jmethodID service = env->GetMethodID(ctxCls, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jmethodID exits = env->GetMethodID(amCls, "getHistoricalProcessExitReasons", "(Ljava/lang/String;II)Ljava/util/List;");
    jmethodID size = env->GetMethodID(listCls, "size", "()I"), at = env->GetMethodID(listCls, "get", "(I)Ljava/lang/Object;");
    jmethodID reason = env->GetMethodID(infoCls, "getReason", "()I"), status = env->GetMethodID(infoCls, "getStatus", "()I");
    jmethodID when = env->GetMethodID(infoCls, "getTimestamp", "()J"), pss = env->GetMethodID(infoCls, "getPss", "()J");
    jmethodID rss = env->GetMethodID(infoCls, "getRss", "()J");
    jmethodID about = env->GetMethodID(infoCls, "getDescription", "()Ljava/lang/String;");
    jmethodID traceOf = env->GetMethodID(infoCls, "getTraceInputStream", "()Ljava/io/InputStream;");
    bad(false);  // none before Android 11: no trace then
    if (bad(!service || !exits || !size || !at || !reason || !status || !when || !pss || !rss || !about)) {
        env->PopLocalFrame(nullptr);
        return out;
    }
    jobject am = env->CallObjectMethod(ctx, service, env->NewStringUTF("activity"));
    jobject list = am && !bad(false) ? env->CallObjectMethod(am, exits, (jstring) nullptr, 0, most) : nullptr;
    jint n = list && !bad(false) ? env->CallIntMethod(list, size) : 0;
    for (jint i = 0; i < n && !bad(false); ++i) {
        jobject e = env->CallObjectMethod(list, at, i);
        if (bad(!e)) break;
        Exit x;
        x.reason = env->CallIntMethod(e, reason), x.status = env->CallIntMethod(e, status);
        x.ms = env->CallLongMethod(e, when), x.pss = env->CallLongMethod(e, pss), x.rss = env->CallLongMethod(e, rss);
        if (auto d = (jstring)env->CallObjectMethod(e, about); d && !bad(false)) {
            const char* c = env->GetStringUTFChars(d, nullptr);
            if (c) x.text = c, env->ReleaseStringUTFChars(d, c);
        }
        if (bad(false)) break;
        // each native crash's tombstone, as long as the system keeps it: 03.12.2026 two of three crashes before a run
        // went without a stack, the newest alone had one
        if (x.reason == kCrashNative && traceOf)
            if (jobject stream = env->CallObjectMethod(e, traceOf); stream && !bad(false)) x.trace = ReadStream(env, stream, 8u << 20);
        bad(false);
        out.push_back(std::move(x));
    }
    bad(false);
    env->PopLocalFrame(nullptr);
    return out;
}

}  // namespace

void LogLastExits() {
    LOGI("Memory at the start: %s", Memory().c_str());
    for (const Exit& x : ReadExits(3)) {
        time_t t = (time_t)(x.ms / 1000);
        struct tm lt {};
        localtime_r(&t, &lt);
        LOGI("An earlier run of the game ended %02d.%02d %02d:%02d:%02d: %s (status %d, memory %lld MB, resident %lld MB)%s%s",
             lt.tm_mday, lt.tm_mon + 1, lt.tm_hour, lt.tm_min, lt.tm_sec, ReasonName(x.reason), x.status, x.pss / 1024,
             x.rss / 1024, x.text.empty() ? "" : ": ", x.text.c_str());
        // 01.12.2026: a phone crashed four times by the host's garage, its log cut off before anything of it
        Crash c;
        if (x.trace.empty() || !ReadTombstone(x.trace.data(), x.trace.size(), c, 24)) continue;
        LOGW("That crash: signal %d %s%s%s%s, thread \"%s\"%s%s", c.signal, c.signalName.c_str(), c.codeName.empty() ? "" : " (",
             c.codeName.c_str(), c.codeName.empty() ? "" : ")", c.thread.c_str(), c.hasFault ? Format(" at 0x%llx", (unsigned long long)c.faultAddress).c_str() : "",
             c.abort.empty() ? "" : (" abort: " + c.abort).c_str());
        auto frames = [](const std::vector<CrashFrame>& list) {
            for (size_t k = 0; k < list.size(); ++k) {
                const CrashFrame& f = list[k];
                LOGW("  #%02zu %s +0x%llx %s%s", k, f.file.c_str(), (unsigned long long)f.relPc, f.function.c_str(),
                     f.function.empty() ? "" : Format("+0x%llx", (unsigned long long)f.functionOffset).c_str());
            }
        };
        frames(c.frames);
        if (c.gameFrames.empty()) continue;
        LOGW("  the game thread then:");
        frames(c.gameFrames);
    }
}

bool LastClosedByPlayer() {
    std::vector<Exit> last = ReadExits(1);
    if (last.empty()) return false;
    int r = last[0].reason;  // EXIT_SELF 1 (the game's own quit), USER_REQUESTED 10, USER_STOPPED 11
    return r == 1 || r == 10 || r == 11 || (r == 13 && last[0].text.find("Swipe") != std::string::npos);  // OTHER: a swipe away
}

}  // namespace coop::exits

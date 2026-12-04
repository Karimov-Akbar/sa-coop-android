#include "shared/ui/chat/ChatBar.h"

#include <jni.h>
#include <mod/amlmod.h>

#include <atomic>
#include <cstdarg>
#include <memory>
#include <mutex>

#include "common/lib/log/Log.h"

namespace coop::chat::bar {

namespace {

// ---- JNI, on Java's UI thread (AML's PushToJavaUIThread runs our tasks there)
JNIEnv* Env() {
    JavaVM* vm = aml ? aml->GetJavaVM() : nullptr;
    JNIEnv* env = nullptr;
    return vm && vm->GetEnv((void**)&env, JNI_VERSION_1_6) == JNI_OK ? env : nullptr;
}

bool Failed(JNIEnv* env) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionClear();
    return true;
}

jmethodID Method(JNIEnv* env, jobject o, const char* name, const char* sig) {
    if (!o) return nullptr;
    jclass c = env->GetObjectClass(o);
    jmethodID m = env->GetMethodID(c, name, sig);
    env->DeleteLocalRef(c);
    return Failed(env) ? nullptr : m;
}

void V(JNIEnv* env, jobject o, const char* name, const char* sig, ...) {
    jmethodID m = Method(env, o, name, sig);
    if (!m) return;
    va_list a;
    va_start(a, sig);
    env->CallVoidMethodV(o, m, a);
    va_end(a);
    Failed(env);
}

bool Z(JNIEnv* env, jobject o, const char* name, const char* sig, ...) {
    jmethodID m = Method(env, o, name, sig);
    if (!m) return false;
    va_list a;
    va_start(a, sig);
    jboolean r = env->CallBooleanMethodV(o, m, a);
    va_end(a);
    return !Failed(env) && r;
}

jint I(JNIEnv* env, jobject o, const char* name, const char* sig, ...) {
    jmethodID m = Method(env, o, name, sig);
    if (!m) return 0;
    va_list a;
    va_start(a, sig);
    jint r = env->CallIntMethodV(o, m, a);
    va_end(a);
    return Failed(env) ? 0 : r;
}

jobject O(JNIEnv* env, jobject o, const char* name, const char* sig, ...) {  // a local reference, null on failure
    jmethodID m = Method(env, o, name, sig);
    if (!m) return nullptr;
    va_list a;
    va_start(a, sig);
    jobject r = env->CallObjectMethodV(o, m, a);
    va_end(a);
    return Failed(env) ? nullptr : r;
}

jobject New(JNIEnv* env, const char* cls, const char* sig, ...) {
    jclass c = env->FindClass(cls);
    if (!c) return Failed(env), nullptr;
    jmethodID m = env->GetMethodID(c, "<init>", sig);
    jobject r = nullptr;
    if (m) {
        va_list a;
        va_start(a, sig);
        r = env->NewObjectV(c, m, a);
        va_end(a);
    }
    env->DeleteLocalRef(c);
    return Failed(env) ? nullptr : r;
}

void SetIntField(JNIEnv* env, jobject o, const char* name, jint v) {
    jclass c = env->GetObjectClass(o);
    jfieldID f = env->GetFieldID(c, name, "I");
    if (f) env->SetIntField(o, f, v);
    env->DeleteLocalRef(c);
    Failed(env);
}

jint StaticInt(JNIEnv* env, const char* cls, const char* name) {
    jclass c = env->FindClass(cls);
    if (!c) return Failed(env), 0;
    jfieldID f = env->GetStaticFieldID(c, name, "I");
    jint v = f ? env->GetStaticIntField(c, f) : 0;
    env->DeleteLocalRef(c);
    return Failed(env) ? 0 : v;
}

// UTF-8 both ways through Java's own codec: JNI's NewStringUTF and GetStringUTFChars speak modified UTF-8, and an emoji
// from the keyboard (or one in our history) is four bytes in UTF-8
jstring Str(JNIEnv* env, const std::string& s) {
    jbyteArray bytes = env->NewByteArray((jsize)s.size());
    if (!bytes) return Failed(env), nullptr;
    env->SetByteArrayRegion(bytes, 0, (jsize)s.size(), (const jbyte*)s.data());
    jstring charset = env->NewStringUTF("UTF-8");
    jstring r = (jstring)New(env, "java/lang/String", "([BLjava/lang/String;)V", bytes, charset);
    env->DeleteLocalRef(charset);
    env->DeleteLocalRef(bytes);
    return r;
}

std::string Utf8(JNIEnv* env, jobject s) {
    if (!s) return {};
    jstring charset = env->NewStringUTF("UTF-8");
    auto bytes = (jbyteArray)O(env, s, "getBytes", "(Ljava/lang/String;)[B", charset);
    env->DeleteLocalRef(charset);
    if (!bytes) return {};
    std::string r((size_t)env->GetArrayLength(bytes), '\0');
    if (!r.empty()) env->GetByteArrayRegion(bytes, 0, (jsize)r.size(), (jbyte*)r.data());
    env->DeleteLocalRef(bytes);
    return r;
}

// ---- the line: its Java objects (global references), touched on Java's UI thread only
enum { UP, DOWN, SEND, CLOSE, BUTTONS };
struct Line {
    jobject root = nullptr, edit = nullptr, window = nullptr, imm = nullptr;
    jobject buttons[BUTTONS] = {};
    bool was[BUTTONS] = {};
    jint softInputWas = 0;
    jobject amlLayer = nullptr;  // AML's overlay layer, hidden while the line is up
    jint amlLayerWas = 0;
    int sdk = 0;
    bool keyboardAsked = false, keyboardSeen = false;
    std::vector<std::string> history;
    int pos = -1;  // the history's line shown, -1 the one being typed (draft)
    std::string draft;
};
Line g_line;

std::atomic<bool> g_shown{false};       // asked for or up (game thread asks, UI thread drops)
std::atomic<bool> g_lookQueued{false};  // a look of the UI thread is on its way
std::mutex g_mutex;
Events g_events;  // to the game thread

void Report(const std::string* sent, bool closed) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (sent) g_events.sent.push_back(*sent);
    if (closed) g_events.closed = true;
}

void Remove(JNIEnv* env, const char* why) {
    LOGI("Chat: the input line closed (%s)", why);
    if (g_line.imm && g_line.edit) {
        jobject token = O(env, g_line.edit, "getWindowToken", "()Landroid/os/IBinder;");
        if (token) Z(env, g_line.imm, "hideSoftInputFromWindow", "(Landroid/os/IBinder;I)Z", token, 0);
        if (token) env->DeleteLocalRef(token);
    }
    if (g_line.window) V(env, g_line.window, "setSoftInputMode", "(I)V", g_line.softInputWas);
    if (g_line.amlLayer) V(env, g_line.amlLayer, "setVisibility", "(I)V", g_line.amlLayerWas);
    if (g_line.root) {
        jobject parent = O(env, g_line.root, "getParent", "()Landroid/view/ViewParent;");
        if (parent) V(env, parent, "removeView", "(Landroid/view/View;)V", g_line.root);
        if (parent) env->DeleteLocalRef(parent);
    }
    for (jobject* r : {&g_line.root, &g_line.edit, &g_line.window, &g_line.imm, &g_line.amlLayer, &g_line.buttons[0],
                       &g_line.buttons[1], &g_line.buttons[2], &g_line.buttons[3]})
        if (*r) env->DeleteGlobalRef(*r), *r = nullptr;
    g_line = Line{};
    g_shown = false;
    Report(nullptr, true);
}

jobject Global(JNIEnv* env, jobject local) {
    jobject g = local ? env->NewGlobalRef(local) : nullptr;
    if (local) env->DeleteLocalRef(local);
    return g;
}

void ShowText(JNIEnv* env, const std::string& text) {
    jstring s = Str(env, text);
    V(env, g_line.edit, "setText", "(Ljava/lang/CharSequence;)V", s);
    if (s) env->DeleteLocalRef(s);
    V(env, g_line.edit, "setSelection", "(I)V", I(env, g_line.edit, "length", "()I"));
}

// AML's overlay layer (net.rusjj.aml.Overlay, its "mods loaded" line at the start) stays a window of the game's over the
// game's main window, and Android puts the keyboard between the two. Android 12 drops a touch passing through a window of
// another app than the touched one's as untrusted: no key of the keyboard took a tap (23.11, Samsung's toast "touches may
// not be recognized"). A window whose root view is not visible does not count, so the layer is hidden while the line is up.
void HideAmlLayer(JNIEnv* env, jobject bridge) {
    jobject overlay = O(env, bridge, "getOverlay", "()Lnet/rusjj/aml/Overlay;");
    if (!overlay) return;
    jclass c = env->GetObjectClass(overlay);
    jfieldID f = env->GetStaticFieldID(c, "layer", "Lnet/rusjj/aml/Overlay$Layer;");
    jobject layer = !Failed(env) && f ? env->GetStaticObjectField(c, f) : nullptr;
    env->DeleteLocalRef(c);
    env->DeleteLocalRef(overlay);
    if (!layer) return;  // AML has shown no line: no window of it
    g_line.amlLayerWas = I(env, layer, "getVisibility", "()I");
    V(env, layer, "setVisibility", "(I)V", 8);  // View.GONE
    g_line.amlLayer = Global(env, layer);
}

struct OpenArgs {
    float x = 0, width = 0;
    std::vector<std::string> history;
    std::string hint;
};

bool Build(JNIEnv* env, const OpenArgs& a) {
    jobject bridge = aml->GetInjectedSmaliDEX("net.rusjj.aml.Bridge");  // AML's: the activity the player sees
    jobject activity = bridge ? O(env, bridge, "getVisible", "()Landroid/app/Activity;") : nullptr;
    if (!activity) {
        LOGW("Chat: no activity for the input line");
        return false;
    }
    g_line.sdk = StaticInt(env, "android/os/Build$VERSION", "SDK_INT");
    jobject res = O(env, activity, "getResources", "()Landroid/content/res/Resources;");
    jobject metrics = res ? O(env, res, "getDisplayMetrics", "()Landroid/util/DisplayMetrics;") : nullptr;
    float density = 2.0f;
    if (metrics) {
        jclass c = env->GetObjectClass(metrics);
        jfieldID f = env->GetFieldID(c, "density", "F");
        if (f) density = env->GetFloatField(metrics, f);
        env->DeleteLocalRef(c);
        Failed(env);
    }
    if (res) env->DeleteLocalRef(res);
    if (metrics) env->DeleteLocalRef(metrics);

    // the bar: the line, then ▲ ▼ → ✕
    jobject root = New(env, "android/widget/LinearLayout", "(Landroid/content/Context;)V", activity);
    jobject edit = New(env, "android/widget/EditText", "(Landroid/content/Context;)V", activity);
    if (!root || !edit) {
        if (root) env->DeleteLocalRef(root);
        if (edit) env->DeleteLocalRef(edit);
        env->DeleteLocalRef(activity);
        return false;
    }
    int pad = (int)(6.0f * density);
    V(env, root, "setOrientation", "(I)V", 0);  // LinearLayout.HORIZONTAL
    V(env, root, "setGravity", "(I)V", 16);     // Gravity.CENTER_VERTICAL
    V(env, root, "setBackgroundColor", "(I)V", (jint)0xE60E141B);
    V(env, root, "setPadding", "(IIII)V", pad * 2, pad / 2, pad, pad / 2);
    // multi-line with no Enter action: the keyboard's Enter puts a line break in, which is the send (a listener would need a
    // Java class); no extract screen and no full-screen keyboard: the game stays in sight
    V(env, edit, "setInputType", "(I)V", 0x1 | 0x20000);                      // TYPE_CLASS_TEXT | TYPE_TEXT_FLAG_MULTI_LINE
    V(env, edit, "setImeOptions", "(I)V", 0x40000000 | 0x10000000 | 0x02000000);  // NO_ENTER_ACTION | NO_EXTRACT_UI | NO_FULLSCREEN
    V(env, edit, "setMaxLines", "(I)V", 1);
    V(env, edit, "setHorizontallyScrolling", "(Z)V", JNI_TRUE);
    V(env, edit, "setTextColor", "(I)V", (jint)0xFFFFFFFF);
    V(env, edit, "setHintTextColor", "(I)V", (jint)0x80FFFFFF);
    V(env, edit, "setTextSize", "(IF)V", 2, 16.0);  // COMPLEX_UNIT_SP (a float through varargs is a double)
    V(env, edit, "setBackgroundColor", "(I)V", 0);   // no underline
    if (jstring hint = Str(env, a.hint)) {
        V(env, edit, "setHint", "(Ljava/lang/CharSequence;)V", hint);
        env->DeleteLocalRef(hint);
    }
    // 160 letters at most, the PC chat's line
    if (jobject limit = New(env, "android/text/InputFilter$LengthFilter", "(I)V", 160)) {
        jclass filter = env->FindClass("android/text/InputFilter");
        jobjectArray filters = filter ? env->NewObjectArray(1, filter, limit) : nullptr;
        if (filters) V(env, edit, "setFilters", "([Landroid/text/InputFilter;)V", filters);
        if (filters) env->DeleteLocalRef(filters);
        if (filter) env->DeleteLocalRef(filter);
        env->DeleteLocalRef(limit);
    }
    Failed(env);
    if (jobject lp = New(env, "android/widget/LinearLayout$LayoutParams", "(IIF)V", 0, -2, 1.0)) {  // WRAP_CONTENT, the rest
        V(env, root, "addView", "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V", edit, lp);
        env->DeleteLocalRef(lp);
    }
    // the buttons: ToggleButtons, whose state changes on a tap by itself (a click listener needs a Java class): read by Look
    static const char* const kLabels[BUTTONS] = {"▲", "▼", "→", "×"};  // ▲ ▼ → ×
    for (int i = 0; i < BUTTONS; ++i) {
        jobject b = New(env, "android/widget/ToggleButton", "(Landroid/content/Context;)V", activity);
        if (!b) continue;
        jstring label = Str(env, kLabels[i]);
        V(env, b, "setTextOn", "(Ljava/lang/CharSequence;)V", label);
        V(env, b, "setTextOff", "(Ljava/lang/CharSequence;)V", label);
        V(env, b, "setText", "(Ljava/lang/CharSequence;)V", label);
        if (label) env->DeleteLocalRef(label);
        V(env, b, "setAllCaps", "(Z)V", JNI_FALSE);
        V(env, b, "setTextColor", "(I)V", (jint)0xFFC8D7EB);
        V(env, b, "setTextSize", "(IF)V", 2, 18.0);
        V(env, b, "setBackgroundColor", "(I)V", 0);
        V(env, b, "setMinWidth", "(I)V", (int)(40.0f * density));
        V(env, b, "setMinimumWidth", "(I)V", (int)(40.0f * density));
        V(env, b, "setPadding", "(IIII)V", pad, 0, pad, 0);
        V(env, b, "setFocusable", "(Z)V", JNI_FALSE);  // the line keeps the focus (and the keyboard) on a tap
        V(env, root, "addView", "(Landroid/view/View;)V", b);
        g_line.buttons[i] = Global(env, b);
    }

    // into the game's own window, on top of its surface (FrameLayout params: width, WRAP_CONTENT, TOP | LEFT)
    jobject lp = New(env, "android/widget/FrameLayout$LayoutParams", "(III)V", (jint)a.width, -2, 51);
    if (!lp) {
        env->DeleteLocalRef(root), env->DeleteLocalRef(edit), env->DeleteLocalRef(activity);
        return false;
    }
    SetIntField(env, lp, "leftMargin", (jint)a.x);
    V(env, activity, "addContentView", "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V", root, lp);
    env->DeleteLocalRef(lp);
    HideAmlLayer(env, bridge);
    // the keyboard over the game without resizing or moving its surface while the line is up: the game took a changed
    // surface for a new screen (implOnSurfaceChanged)
    jobject window = O(env, activity, "getWindow", "()Landroid/view/Window;");
    if (window) {
        if (jobject attrs = O(env, window, "getAttributes", "()Landroid/view/WindowManager$LayoutParams;")) {
            jclass c = env->GetObjectClass(attrs);
            jfieldID f = env->GetFieldID(c, "softInputMode", "I");
            if (f) g_line.softInputWas = env->GetIntField(attrs, f);
            env->DeleteLocalRef(c);
            env->DeleteLocalRef(attrs);
            Failed(env);
        }
        V(env, window, "setSoftInputMode", "(I)V", 0x30);  // SOFT_INPUT_ADJUST_NOTHING
    }
    V(env, edit, "setFocusableInTouchMode", "(Z)V", JNI_TRUE);
    Z(env, edit, "requestFocus", "()Z");
    jstring service = env->NewStringUTF("input_method");
    jobject imm = O(env, activity, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", service);
    env->DeleteLocalRef(service);

    g_line.root = Global(env, root);
    g_line.edit = Global(env, edit);
    g_line.window = Global(env, window);
    g_line.imm = Global(env, imm);
    g_line.history = a.history;
    env->DeleteLocalRef(activity);
    LOGI("Chat: the input line is up");
    return g_line.root && g_line.edit;
}

void OpenTask(void* p) {
    std::unique_ptr<OpenArgs> a((OpenArgs*)p);
    JNIEnv* env = Env();
    if (!env) {
        g_shown = false;
        Report(nullptr, true);
        return;
    }
    if (!g_line.root && !Build(env, *a)) Remove(env, "not made");
}

void CloseTask(void*) {
    if (JNIEnv* env = Env(); env && g_line.root) Remove(env, "the game's");
}

// the keyboard's upper edge as a part of the window's height (WindowInsets of Android 11; the window can be laid out
// smaller than the screen, Samsung's game scaling), 0 when not known
float KeyboardTop(JNIEnv* env, jobject insets, jint ime) {
    jobject in = O(env, insets, "getInsets", "(I)Landroid/graphics/Insets;", ime);
    jobject decor = O(env, g_line.root, "getRootView", "()Landroid/view/View;");
    int h = decor ? I(env, decor, "getHeight", "()I") : 0, bottom = 0;
    if (in) {
        jclass c = env->GetObjectClass(in);
        jfieldID f = env->GetFieldID(c, "bottom", "I");
        if (!Failed(env) && f) bottom = env->GetIntField(in, f);
        env->DeleteLocalRef(c);
        env->DeleteLocalRef(in);
    }
    if (decor) env->DeleteLocalRef(decor);
    return h > 0 && bottom > 0 && bottom < h ? (float)(h - bottom) / (float)h : 0.0f;
}

// what happened to the line since the last look: Enter, the buttons, the keyboard
void LookTask(void*) {
    g_lookQueued = false;
    JNIEnv* env = Env();
    if (!env || !g_line.root) return;
    if (!Z(env, g_line.root, "isAttachedToWindow", "()Z")) return Remove(env, "its window went");  // a new activity came
    if (!g_line.keyboardAsked && Z(env, g_line.edit, "hasWindowFocus", "()Z")) {
        Z(env, g_line.imm, "showSoftInput", "(Landroid/view/View;I)Z", g_line.edit, 0);
        g_line.keyboardAsked = true;
    }
    jobject editable = O(env, g_line.edit, "getText", "()Landroid/text/Editable;");
    jobject string = editable ? O(env, editable, "toString", "()Ljava/lang/String;") : nullptr;
    std::string text = Utf8(env, string);
    if (string) env->DeleteLocalRef(string);
    if (editable) env->DeleteLocalRef(editable);
    if (size_t nl = text.find('\n'); nl != std::string::npos) {  // Enter
        std::string line = text.substr(0, nl);
        Report(&line, false);
        return Remove(env, "Enter");
    }
    for (int i = 0; i < BUTTONS; ++i) {
        bool on = g_line.buttons[i] && Z(env, g_line.buttons[i], "isChecked", "()Z");
        if (on == g_line.was[i]) continue;
        g_line.was[i] = on;
        auto& h = g_line.history;
        if (i == UP && !h.empty()) {  // an earlier line of ours
            if (g_line.pos < 0) g_line.draft = text, g_line.pos = (int)h.size() - 1;
            else if (g_line.pos > 0) --g_line.pos;
            ShowText(env, h[g_line.pos]);
        } else if (i == DOWN && g_line.pos >= 0) {  // a later one, then what was being typed
            if (++g_line.pos >= (int)h.size()) g_line.pos = -1;
            ShowText(env, g_line.pos < 0 ? g_line.draft : h[g_line.pos]);
        } else if (i == SEND) {
            Report(&text, false);
            return Remove(env, "sent");
        } else if (i == CLOSE) {
            return Remove(env, "closed");
        }
    }
    // the keyboard hidden once it was up (Back) closes the line, as a chat's (WindowInsets of Android 11)
    if (g_line.sdk >= 30) {
        static jint ime = 0;
        if (!ime) {
            jclass type = env->FindClass("android/view/WindowInsets$Type");
            jmethodID m = type ? env->GetStaticMethodID(type, "ime", "()I") : nullptr;
            if (m) ime = env->CallStaticIntMethod(type, m);
            if (type) env->DeleteLocalRef(type);
            Failed(env);
        }
        if (jobject insets = ime ? O(env, g_line.root, "getRootWindowInsets", "()Landroid/view/WindowInsets;") : nullptr) {
            bool up = Z(env, insets, "isVisible", "(I)Z", ime);
            float top = up ? KeyboardTop(env, insets, ime) : 0.0f;
            env->DeleteLocalRef(insets);
            if (up) g_line.keyboardSeen = true;
            else if (g_line.keyboardSeen) return Remove(env, "the keyboard hidden");
            std::lock_guard<std::mutex> lock(g_mutex);
            g_events.keyboardTop = top;
        }
    }

    std::lock_guard<std::mutex> lock(g_mutex);
    g_events.bottom = (float)I(env, g_line.root, "getHeight", "()I");
}

}  // namespace

bool Open(float x, float width, const std::vector<std::string>& history, const std::string& hint) {
    if (!aml || g_shown.exchange(true)) return false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_events = Events{};
    }
    auto* a = new OpenArgs{x, width, history, hint};
    if (aml->PushToJavaUIThread(OpenTask, a)) return true;
    delete a;
    g_shown = false;
    return false;
}

void Close() {
    if (aml && g_shown) aml->PushToJavaUIThread(CloseTask, nullptr);
}

bool Shown() { return g_shown; }

Events Take() {
    if (aml && g_shown && !g_lookQueued.exchange(true) && !aml->PushToJavaUIThread(LookTask, nullptr)) g_lookQueued = false;
    std::lock_guard<std::mutex> lock(g_mutex);
    Events e = std::move(g_events);
    g_events = Events{};
    g_events.bottom = e.bottom;  // stays known until the line goes
    g_events.keyboardTop = e.keyboardTop;
    if (e.closed) g_events.bottom = g_events.keyboardTop = 0;
    return e;
}

}  // namespace coop::chat::bar

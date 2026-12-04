// SA:COOP loader for GTA SA 2.11.311 on Android: it starts AML (AndroidModLoader), which loads the mods, SA:COOP
// among them, from Android/data/<package>/mods (E:/GTA COOP Docs/android.md).
//
// The patcher renames the dependency "libVendor_mpg123.so" of libGame.so to "libSACOOP_loader.so": the same 19 bytes,
// the only change to the game's code file. The linker then loads this library with the game, before the game's own
// constructors run. This library depends on libVendor_mpg123.so itself, so the game finds its mp3 functions there.
//
// AML expects Java to load it in onCreate, after the game's library: it takes the JavaVM from its JNI_OnLoad and the
// UI thread's looper from the thread calling it (its dialogs and texts over the game run there). The game gives both
// moments through its GOT: its JNI_OnLoad first calls NVThreadInit(JavaVM*), and GameNative.implOnInitialSetup ends
// with AND_MiscInitialize. That one runs on the game's own thread (22.11.2026: thread 6329 of process 6248), while the
// game's library is loaded on the UI thread: the constructor below keeps that thread's looper, and AND_MiscInitialize
// wakes it to call AML's JNI_OnLoad there, as System.loadLibrary("AML") in onCreate would. No change to the game's Java
// code is needed. Plain C without libc++: if this library failed to load, the game would not start at all.
#define _GNU_SOURCE  // pipe2
#include <android/log.h>
#include <android/looper.h>
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <jni.h>
#include <link.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define TAG "SA-COOP"

static char g_logPath[512];

static void Log(const char* fmt, ...) {
    char msg[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    __android_log_write(ANDROID_LOG_INFO, TAG, msg);
    if (!g_logPath[0]) return;
    FILE* f = fopen(g_logPath, "a");  // the player sends this file when the mods do not start
    if (!f) return;
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    fprintf(f, "[%02d.%02d %02d:%02d:%02d] %s\n", t.tm_mday, t.tm_mon + 1, t.tm_hour, t.tm_min, t.tm_sec, msg);
    fclose(f);
}

// ---- libGame.so's dynamic tables (src/android/shared/platform/elf/Elf.cpp does the same in the mod) ----

typedef struct {
    uintptr_t bias;
    const ElfW(Sym)* symtab;
    const char* strtab;
    const uint32_t* gnuHash;
    const ElfW(Rela)* jmprel;
    size_t jmprelCount;
    const ElfW(Rela)* rela;
    size_t relaCount;
    uintptr_t relroStart, relroEnd;
    int found;
} Library;

static Library g_game;

static int OnLibrary(struct dl_phdr_info* info, size_t size, void* data) {
    (void)size;
    Library* lib = (Library*)data;
    const char* slash = info->dlpi_name ? strrchr(info->dlpi_name, '/') : NULL;
    if (!slash || strcmp(slash + 1, "libGame.so") != 0) return 0;
    memset(lib, 0, sizeof *lib);
    lib->bias = info->dlpi_addr;
    const ElfW(Dyn)* dyn = NULL;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr)* ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_DYNAMIC) dyn = (const ElfW(Dyn)*)(lib->bias + ph->p_vaddr);
        if (ph->p_type == PT_GNU_RELRO) {
            lib->relroStart = lib->bias + ph->p_vaddr;
            lib->relroEnd = lib->relroStart + ph->p_memsz;
        }
    }
    if (!dyn) return 1;
    size_t pltSize = 0, relaSize = 0;
    for (; dyn->d_tag != DT_NULL; ++dyn) {  // bionic does not relocate .dynamic: link addresses
        uintptr_t p = lib->bias + dyn->d_un.d_ptr;
        switch (dyn->d_tag) {
            case DT_SYMTAB: lib->symtab = (const ElfW(Sym)*)p; break;
            case DT_STRTAB: lib->strtab = (const char*)p; break;
            case DT_GNU_HASH: lib->gnuHash = (const uint32_t*)p; break;
            case DT_JMPREL: lib->jmprel = (const ElfW(Rela)*)p; break;
            case DT_PLTRELSZ: pltSize = dyn->d_un.d_val; break;
            case DT_RELA: lib->rela = (const ElfW(Rela)*)p; break;
            case DT_RELASZ: relaSize = dyn->d_un.d_val; break;
        }
    }
    lib->jmprelCount = pltSize / sizeof(ElfW(Rela));
    lib->relaCount = relaSize / sizeof(ElfW(Rela));
    lib->found = lib->symtab && lib->strtab && lib->gnuHash;
    return 1;
}

static uint32_t SymbolIndex(const Library* lib, const char* name) {
    const uint32_t* h = lib->gnuHash;
    uint32_t buckets = h[0], first = h[1], bloomSize = h[2];
    const uint32_t* bucket = h + 4 + bloomSize * (sizeof(ElfW(Addr)) / 4);
    const uint32_t* chain = bucket + buckets;
    uint32_t hash = 5381;
    for (const unsigned char* p = (const unsigned char*)name; *p; ++p) hash = hash * 33 + *p;
    uint32_t i = bucket[hash % buckets];
    if (i < first) return 0;
    for (;; ++i) {
        uint32_t c = chain[i - first];
        const ElfW(Sym)* sym = &lib->symtab[i];
        if ((c | 1) == (hash | 1) && sym->st_shndx != SHN_UNDEF && strcmp(lib->strtab + sym->st_name, name) == 0)
            return i;
        if (c & 1) return 0;
    }
}

// Points the game's PLT slots of `name` at `hook`; *original gets what they held. Returns the slots changed.
static int HookPlt(const Library* lib, const char* name, void* hook, void** original) {
    uint32_t index = SymbolIndex(lib, name);
    if (!index) return 0;
    int changed = 0;
    long page = sysconf(_SC_PAGESIZE);
    for (size_t k = 0; k < lib->jmprelCount; ++k) {
        const ElfW(Rela)* r = &lib->jmprel[k];
        if (ELF64_R_SYM(r->r_info) != index || ELF64_R_TYPE(r->r_info) != R_AARCH64_JUMP_SLOT) continue;
        uintptr_t slot = lib->bias + r->r_offset;
        if (!changed) *original = *(void**)slot;
        int relro = slot >= lib->relroStart && slot < lib->relroEnd;
        void* start = (void*)(slot & ~(uintptr_t)(page - 1));
        if (relro && mprotect(start, (size_t)page, PROT_READ | PROT_WRITE) != 0) continue;
        __atomic_store_n((void**)slot, hook, __ATOMIC_RELEASE);
        if (relro) mprotect(start, (size_t)page, PROT_READ);
        ++changed;
    }
    return changed;
}

// ---- the mod inside the APK ----

static char g_package[256];
static JavaVM* g_vm;

static int CopyFile(const char* from, const char* to) {
    int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0) return 0;
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.part", to);
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0660);
    int ok = out >= 0;
    char buf[65536];
    ssize_t n = 0;
    while (ok && (n = read(in, buf, sizeof buf)) > 0) ok = write(out, buf, (size_t)n) == n;
    if (n < 0) ok = 0;
    close(in);
    if (out >= 0 && close(out) != 0) ok = 0;
    if (ok) ok = rename(tmp, to) == 0;
    if (!ok) unlink(tmp);
    return ok;
}

// Context.getExternalFilesDir(null) of the application: the system makes Android/data/<package>/files for it. Every
// step is checked: a JNI call with an exception pending is not allowed.
static void EnsureFilesDir(JNIEnv* env) {
    jclass thread = (*env)->FindClass(env, "android/app/ActivityThread");
    jmethodID current = NULL, dir = NULL;
    jobject app = NULL, files = NULL;
    jclass cls = NULL;
    if (!(*env)->ExceptionCheck(env) && thread)
        current = (*env)->GetStaticMethodID(env, thread, "currentApplication", "()Landroid/app/Application;");
    if (!(*env)->ExceptionCheck(env) && current) app = (*env)->CallStaticObjectMethod(env, thread, current);
    if (!(*env)->ExceptionCheck(env) && app) cls = (*env)->GetObjectClass(env, app);
    if (!(*env)->ExceptionCheck(env) && cls) dir = (*env)->GetMethodID(env, cls, "getExternalFilesDir", "(Ljava/lang/String;)Ljava/io/File;");
    if (!(*env)->ExceptionCheck(env) && dir) files = (*env)->CallObjectMethod(env, app, dir, NULL);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (files) (*env)->DeleteLocalRef(env, files);
    if (cls) (*env)->DeleteLocalRef(env, cls);
    if (app) (*env)->DeleteLocalRef(env, app);
    if (thread) (*env)->DeleteLocalRef(env, thread);
}

// The patcher can put the mod into the APK (lib/arm64-v8a/libcoop.so): it goes to AML's folder of mods once that APK is
// installed, so the player installs one file. One the player put into mods/ later stays until another APK comes: a mark
// next to it keeps the size and time of the APK's copy it came from. Android/data/<package> is made by the system for the
// app (getExternalFilesDir): on the first start it is not there yet, and a folder the app makes itself is refused.
static void PlaceBundledMod(void) {
    Dl_info self;
    if (!dladdr((void*)PlaceBundledMod, &self) || !self.dli_fname) return;
    char from[512];
    snprintf(from, sizeof from, "%s", self.dli_fname);
    char* slash = strrchr(from, '/');
    if (!slash) return;
    snprintf(slash + 1, sizeof from - (size_t)(slash + 1 - from), "libcoop.so");
    struct stat st;
    if (stat(from, &st) != 0) return;  // an APK without the mod: it comes in mods/ by hand
    JNIEnv* env = NULL;
    if (g_vm && (*g_vm)->GetEnv(g_vm, (void**)&env, JNI_VERSION_1_6) == JNI_OK && env) EnsureFilesDir(env);
    char mods[512], to[600], markPath[600], mark[64], was[64] = {0};
    snprintf(mods, sizeof mods, "/storage/emulated/%u/Android/data/%s/mods", (unsigned)getuid() / 100000u, g_package);
    mkdir(mods, 0770);  // the folder is setgid ext_data_rw: no chmod
    snprintf(to, sizeof to, "%s/libcoop.so", mods);
    snprintf(markPath, sizeof markPath, "%s/.libcoop-from-apk", mods);
    snprintf(mark, sizeof mark, "%lld %lld", (long long)st.st_size, (long long)st.st_mtime);
    FILE* f = fopen(markPath, "r");
    if (f) {
        if (!fgets(was, sizeof was, f)) was[0] = 0;
        fclose(f);
    }
    struct stat there;
    if (strcmp(was, mark) == 0 && stat(to, &there) == 0) return;  // placed from this APK already
    if (!CopyFile(from, to)) {
        Log("could not put the mod from the APK into %s", mods);
        return;
    }
    f = fopen(markPath, "w");
    if (f) {
        fputs(mark, f);
        fclose(f);
    }
    Log("the mod from the APK put into %s", mods);
}

// [skygfx] enabled of SA:COOP's coop.ini: on unless the section says 0
static int SkyGfxWanted(void) {
    char path[600], line[256];
    snprintf(path, sizeof path, "/storage/emulated/%u/Android/data/%s/files/coop/coop.ini", (unsigned)getuid() / 100000u,
             g_package);
    FILE* f = fopen(path, "r");
    if (!f) return 1;
    int inSection = 0, wanted = 1;
    while (fgets(line, sizeof line, f)) {
        char* p = line;
        while (*p == ' ' || *p == '	') ++p;
        if (*p == '[') {
            inSection = strncmp(p, "[skygfx]", 8) == 0;
        } else if (inSection && strncmp(p, "enabled", 7) == 0) {
            char* eq = strchr(p, '=');
            if (eq) {
                ++eq;
                while (*eq == ' ' || *eq == '	') ++eq;
                wanted = *eq != '0';
            }
        }
    }
    fclose(f);
    return wanted;
}

// SkyGFX Mobile in the APK (the patcher's --skygfx, lib/arm64-v8a/libSkyGFXMobile64.so; SA:COOP fits it to this game in
// part, features/skygfx): into AML's mods while the player wants it, out of them when not. A start with it leaves a mark
// that SA:COOP takes away once the game ran with it; a mark still there means the last start with it did not get that
// far, and it stays out (SA:COOP then turns the switch off, the player can turn it on again). A copy put in by hand
// (no mark of ours) is not touched.
static void PlaceSkyGfx(void) {
    Dl_info self;
    if (!dladdr((void*)PlaceSkyGfx, &self) || !self.dli_fname) return;
    char from[512];
    snprintf(from, sizeof from, "%s", self.dli_fname);
    char* slash = strrchr(from, '/');
    if (!slash) return;
    snprintf(slash + 1, sizeof from - (size_t)(slash + 1 - from), "libSkyGFXMobile64.so");
    struct stat st;
    if (stat(from, &st) != 0) return;
    char mods[512], to[600], ours[600], starting[600];
    snprintf(mods, sizeof mods, "/storage/emulated/%u/Android/data/%s/mods", (unsigned)getuid() / 100000u, g_package);
    snprintf(to, sizeof to, "%s/libSkyGFXMobile64.so", mods);
    snprintf(ours, sizeof ours, "%s/.skygfx-from-apk", mods);
    snprintf(starting, sizeof starting, "%s/.skygfx-starting", mods);
    struct stat there;
    int fromApk = stat(ours, &there) == 0, crashed = stat(starting, &there) == 0;
    if (!SkyGfxWanted() || crashed) {
        if (fromApk) unlink(to), unlink(ours);
        Log(crashed ? "SkyGFX left out: the last start with it did not reach the game" : "SkyGFX turned off");
        return;
    }
    if (!CopyFile(from, to)) {
        Log("could not put SkyGFX from the APK into %s", mods);
        return;
    }
    FILE* f = fopen(ours, "w");
    if (f) fclose(f);
    f = fopen(starting, "w");
    if (f) fclose(f);
    Log("SkyGFX from the APK put into %s", mods);
}

// ---- starting AML ----

static void (*g_nvThreadInit)(JavaVM*);
static void (*g_miscInitialize)(JNIEnv*);
static ALooper* g_uiLooper;
static int g_wake[2] = {-1, -1};

static void NVThreadInitHook(JavaVM* vm) {
    g_vm = vm;
    g_nvThreadInit(vm);
}

static void StartAml(void) {
    static int started;
    if (started) return;
    started = 1;
    if (!g_vm) {
        Log("no JavaVM from the game: AML not started");
        return;
    }
    PlaceBundledMod();
    PlaceSkyGfx();
    void* aml = dlopen("libAML.so", RTLD_NOW);
    if (!aml) {
        Log("could not load AML: %s", dlerror());
        return;
    }
    jint (*onLoad)(JavaVM*, void*) = (jint (*)(JavaVM*, void*))dlsym(aml, "JNI_OnLoad");
    if (!onLoad) {
        Log("AML has no JNI_OnLoad");
        return;
    }
    Log("starting AML on thread %d of %d", (int)gettid(), (int)getpid());
    onLoad(g_vm, NULL);
    Log("AML started");
}

// The UI thread's looper calls it once AND_MiscInitialize has written to the pipe.
static int OnWake(int fd, int events, void* data) {
    (void)events, (void)data;
    char c;
    read(fd, &c, 1);
    StartAml();
    return 0;  // once: the looper drops the descriptor
}

static void MiscInitializeHook(JNIEnv* env) {
    g_miscInitialize(env);
    char c = 1;
    if (!g_uiLooper || write(g_wake[1], &c, 1) != 1) StartAml();  // no UI looper: start here, without AML's UI
}

__attribute__((constructor)) static void LoaderStart(void) {
    char* package = g_package;
    int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, package, sizeof g_package - 1) : -1;
    if (fd >= 0) close(fd);
    if (n <= 0 || strchr(package, ':')) return;  // a service process: no game there
    package[n] = 0;
    // Android's uid is user * 100000 + app: a work profile or a second user has its own folders
    snprintf(g_logPath, sizeof g_logPath, "/storage/emulated/%u/Android/data/%s/files/sacoop-loader.log",
             (unsigned)getuid() / 100000u, package);
    unlink(g_logPath);

    dl_iterate_phdr(OnLibrary, &g_game);
    if (!g_game.found) {
        Log("libGame.so not found: AML not started");
        return;
    }
    if (!HookPlt(&g_game, "_Z12NVThreadInitP7_JavaVM", (void*)NVThreadInitHook, (void**)&g_nvThreadInit) ||
        !HookPlt(&g_game, "_Z18AND_MiscInitializeP7_JNIEnv", (void*)MiscInitializeHook, (void**)&g_miscInitialize)) {
        Log("the game's start functions not found: AML not started");
        return;
    }
    // System.loadLibrary("Game") runs on the UI thread (onCreate): its looper starts AML later
    g_uiLooper = ALooper_forThread();
    if (g_uiLooper && pipe2(g_wake, O_CLOEXEC) == 0 &&
        ALooper_addFd(g_uiLooper, g_wake[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, OnWake, NULL) == 1) {
        ALooper_acquire(g_uiLooper);
    } else {
        g_uiLooper = NULL;
    }
    Log("waiting for the game to start AML (UI looper %s)", g_uiLooper ? "kept" : "missing");
}

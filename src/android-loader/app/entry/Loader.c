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
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <jni.h>
#include <link.h>
#include <stdarg.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "common/config/version/Version.h"
#include "shared/lib/mod-settings/ModSettings.h"
#include "shared/lib/mod-source/ModSource.h"
#include "shared/lib/player-files/PlayerFiles.h"
#include "shared/lib/port-files/PortFiles.h"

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

// Which file a copy in mods/ came from: its size, its time and when it was made here. The time alone says nothing of an
// APK's library (every entry the patcher writes has one date, and the system gives it to the file): a build of the same
// size as the last one was taken for it, and the old mod stayed (12.12)
static void MarkOf(char mark[64], const struct stat* st) {
    snprintf(mark, 64, "%lld %lld %lld", (long long)st->st_size, (long long)st->st_mtime, (long long)st->st_ctime);
}

// The patcher can put the mod into the APK (lib/arm64-v8a/libcoop.so): it goes to AML's folder of mods once that APK is
// installed, so the player installs one file. One the player put into mods/ later stays until another APK comes: a mark
// next to it names the APK's copy it came from (MarkOf). Android/data/<package> is made by the system for the
// app (getExternalFilesDir): on the first start it is not there yet, and a folder the app makes itself is refused.
// The launcher's download takes the place of the APK's copy when it is not older (ModSource.h).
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
    char folder[400], newer[512], version[32];
    snprintf(folder, sizeof folder, "/data/user/%u/%s/files/packs/mod", (unsigned)getuid() / 100000u, g_package);
    if (ModFromUpdate(folder, COOP_VERSION_STR, newer, sizeof newer, version) && stat(newer, &st) == 0) {
        snprintf(from, sizeof from, "%s", newer);
        Log("the mod %s of the launcher's update is taken (the APK has %s)", version, COOP_VERSION_STR);
    } else if (stat(from, &st) != 0) {
        return;
    }
    JNIEnv* env = NULL;
    if (g_vm && (*g_vm)->GetEnv(g_vm, (void**)&env, JNI_VERSION_1_6) == JNI_OK && env) EnsureFilesDir(env);
    char mods[512], to[600], markPath[600], mark[64], was[64] = {0};
    snprintf(mods, sizeof mods, "/storage/emulated/%u/Android/data/%s/mods", (unsigned)getuid() / 100000u, g_package);
    mkdir(mods, 0770);  // the folder is setgid ext_data_rw: no chmod
    snprintf(to, sizeof to, "%s/libcoop.so", mods);
    snprintf(markPath, sizeof markPath, "%s/.libcoop-from-apk", mods);
    MarkOf(mark, &st);
    FILE* f = fopen(markPath, "r");
    if (f) {
        if (!fgets(was, sizeof was, f)) was[0] = 0;
        fclose(f);
    }
    struct stat there;
    if (strcmp(was, mark) == 0 && stat(to, &there) == 0) return;  // placed from this APK already
    if (!CopyFile(from, to)) {
        Log("could not put %s into %s", from, mods);
        return;
    }
    f = fopen(markPath, "w");
    if (f) {
        fputs(mark, f);
        fclose(f);
    }
    Log("%s put into %s", from, mods);
}

// a switch of SA:COOP's coop.ini (`section` with its brackets): on unless the section says 0
static int SwitchedOn(const char* section, const char* key) {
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
            inSection = strncmp(p, section, strlen(section)) == 0;
        } else if (inSection && strncmp(p, key, strlen(key)) == 0) {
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
    if (!SwitchedOn("[skygfx]", "enabled") || crashed) {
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

// ---- other authors' AML mods fitted to this game ----

// The patcher's --ports puts them next to this library (third_party/mods; tools/android_patch.py has the same list). A
// player's own copy made for 2.10 (a 64-bit library named after the mod that carries its GUID) works in part at best:
// AML keeps the first of two mods with one GUID, so that copy becomes *.2.10.bak and ours goes in its place. A player
// without the mod gets nothing, and one who takes ours out keeps it out. Another APK updates the copy we put in (MarkOf).
// One with a switch (the patcher's --jpatch, as its author made it) is for everybody while coop.ini does not say 0: it comes
// in without a copy of the player's, and beside one it stays out.
typedef struct {
    const char *file, *word, *guid, *section;
} Port;
static const Port kPorts[] = {
    {"libSAUtils64.so", "sautils", "net.rusjj.gtasa.utils", NULL},
    {"libGPS64.so", "gps", "net.dk22pac.rusjj.gps", NULL},
    {"libMoreSettings64.so", "moresettings", "net.rusjj.gtasa.moresettings", NULL},
};
static const Port kJPatch = {"libJPatch64.so", "jpatch", "net.rusjj.jpatch", "[jpatch]"};
// What of JPatch is off with SA:COOP till the player turns it on: gangs another to each game, more people and cars than the
// players' games share, saving and fires, which SA:COOP has hold of, models let go that the copies of players need, an aim
// by the phone's tilt that nobody asked for, a frame drawn without the wait for the last one (the game's queue to its
// render thread is another one than 2.10's), weapons taken at a death, which SA:COOP gives back, and the cheats' own list.
// Four of SCMFixes go wrong on 64 bits by themselves: they take a command's values for 8 bytes each, the game keeps them by
// 4. MouseFix writes past the table of keys of this build, and one of its hooks, which it shares with MeleeLockOnAnyPed,
// would go with it.
// New ones go to the end: the mark counts those already put in.
static const ModSetting kJPatchTogether[] = {
    {"Gameplay", "MIX_HostileGangs", "1", "0"},
    {"Gameplay", "MorePeds", "1", "0"},
    {"Gameplay", "BuffMaxPedsCount", "1", "0"},
    {"Gameplay", "BuffMaxCarsCount", "1", "0"},
    {"Gameplay", "PedsCatchingInFire", "1", "0"},
    {"Gameplay", "SafeSaving", "1", "0"},
    {"Gameplay", "IS_UnloadUnusedModels", "1", "0"},
    {"Gameplay", "GyroscopeAiming_FirstPerson", "1", "0"},
    {"Gameplay", "GyroscopeAiming_ThirdPerson", "1", "0"},
    {"Gameplay", "OptimizeFrameOverlap", "1", "0"},
    {"Gameplay", "WeaponPenaltyIfDied", "1", "0"},
    {"Gameplay", "FixCheats", "1", "0"},
    {"SCMFixes", "FixGymWorkoutDate", "1", "0"},
    {"SCMFixes", "MichelleDatingFix", "1", "0"},
    {"SCMFixes", "FixHighFPSOpcode034D", "1", "0"},
    {"SCMFixes", "FixHighFPSOpcode034E", "1", "0"},
    {"Gameplay", "MouseFix", "1", "0"},
};

static void WriteMark(const char* path, const char* mark) {
    FILE* f = fopen(path, "w");
    if (!f) return;
    fputs(mark, f);
    fclose(f);
}

// 1: ours is in mods/
static int PlacePort(const char* apkDir, const char* mods, const Port* port) {
    char from[600], to[600], markPath[600], mark[64], was[64] = {0};
    snprintf(from, sizeof from, "%s/%s", apkDir, port->file);
    struct stat st;
    if (stat(from, &st) != 0) return 0;  // an APK without it
    snprintf(to, sizeof to, "%s/%s", mods, port->file);
    snprintf(markPath, sizeof markPath, "%s/.%s-from-apk", mods, port->file);
    MarkOf(mark, &st);
    FILE* f = fopen(markPath, "r");
    if (f) {
        if (!fgets(was, sizeof was, f)) was[0] = 0;
        fclose(f);
    }
    long long wasSize = -1;
    if (sscanf(was, "%lld", &wasSize) != 1) wasSize = -1;
    struct stat there;
    int placed = stat(to, &there) == 0, ours = placed && wasSize == (long long)there.st_size;
    // 22.12: a tester had put in the very file the APK carries. As the player's own copy it kept a message at every start,
    // the switch did nothing and SA:COOP's settings did not go in
    if (port->section && placed && !ours && there.st_size == st.st_size && PortSameBytes(from, to)) {
        ours = 1;
        snprintf(was, sizeof was, "%s", mark);
        WriteMark(markPath, mark);
        Log("%s in %s is the APK's own file", port->file, mods);
    }
    if (was[0] && !ours) unlink(markPath);  // the player took ours out, or put his own in its place
    int theirs = 0;
    DIR* dir = opendir(mods);
    if (dir) {
        struct dirent* e;
        while ((e = readdir(dir))) {
            const char* name = e->d_name;
            size_t len = strlen(name);
            if (len < 4 || strcmp(name + len - 3, ".so") != 0 || !PortNameHas(name, port->word)) continue;
            if (ours && strcmp(name, port->file) == 0) continue;
            char path[600], bak[620];
            snprintf(path, sizeof path, "%s/%s", mods, name);
            if (!PortIsElf64(path) || !PortFileCarries(path, port->guid)) continue;
            if (port->section) {
                theirs = 1;
                Log("%s: the player's own copy is taken, not the APK's", name);
                continue;
            }
            snprintf(bak, sizeof bak, "%s/%.*s.2.10.bak", mods, (int)(len - 3), name);
            // 19.12: a player's two stayed as they were and the game fell with them, with no word here why
            if (rename(path, bak) == 0 || (CopyFile(path, bak) && unlink(path) == 0)) {
                theirs = 1;
                Log("%s: the player's copy made for 2.10 is now %.*s.2.10.bak", name, (int)(len - 3), name);
            } else {
                Log("%s: the player's copy made for 2.10 could not be moved away: %s", name, strerror(errno));
            }
        }
        closedir(dir);
    }
    int wanted = port->section ? !theirs && SwitchedOn(port->section, "enabled") : 0;
    if (port->section && !wanted) {
        if (ours) unlink(to), unlink(markPath);
        if (!theirs) Log("%s turned off", port->file);
        return 0;
    }
    int latest = ours && strcmp(was, mark) == 0;
    if (port->section ? latest : !theirs && (!ours || latest)) return ours;  // nothing of theirs, or ours is this APK's
    if (!CopyFile(from, to)) {
        Log("could not put %s from the APK into %s", port->file, mods);
        return ours;
    }
    WriteMark(markPath, mark);
    Log("%s from the APK put into %s", port->file, mods);
    return 1;
}

static void PlaceJPatch(const char* apkDir, const char* mods) {
    enum { COUNT = sizeof kJPatchTogether / sizeof kJPatchTogether[0] };
    if (!PlacePort(apkDir, mods, &kJPatch)) return;
    char path[600], mark[600];
    int put = 0;
    snprintf(mark, sizeof mark, "%s/.%s-settings", mods, kJPatch.file);
    FILE* f = fopen(mark, "r");
    if (f) {
        if (fscanf(f, "%d", &put) != 1 || put < 0) put = 0;
        fclose(f);
    }
    if (put >= COUNT) return;
    snprintf(path, sizeof path, "/storage/emulated/%u/Android/data/%s/configs", (unsigned)getuid() / 100000u, g_package);
    mkdir(path, 0770);
    snprintf(path + strlen(path), sizeof path - strlen(path), "/%s.ini", kJPatch.guid);  // Config of AML's SDK: the mod's GUID
    if (!ModSettingsPut(path, kJPatchTogether + put, (size_t)(COUNT - put))) {
        Log("could not put SA:COOP's settings of JPatch into %s: %s", path, strerror(errno));
        return;
    }
    if ((f = fopen(mark, "w"))) {
        fprintf(f, "%d", COUNT);
        fclose(f);
    }
    Log("SA:COOP's settings of JPatch put into %s", path);
}

static void PlacePorts(void) {
    Dl_info self;
    if (!dladdr((void*)PlacePorts, &self) || !self.dli_fname) return;
    char apkDir[512], mods[512];
    snprintf(apkDir, sizeof apkDir, "%s", self.dli_fname);
    char* slash = strrchr(apkDir, '/');
    if (!slash) return;
    *slash = 0;
    snprintf(mods, sizeof mods, "/storage/emulated/%u/Android/data/%s/mods", (unsigned)getuid() / 100000u, g_package);
    for (size_t i = 0; i < sizeof kPorts / sizeof kPorts[0]; ++i) PlacePort(apkDir, mods, &kPorts[i]);
    PlaceJPatch(apkDir, mods);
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
    PlacePorts();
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

// ---- the game's files from elsewhere than the APK ----

// The player's own files (shared/lib/player-files) come before the APK's: the mods the launcher added and switched on
// (files/graphics/<name>), then what lies in Android/data/<package>/files itself (audio, texdb, models...). The game opens
// every file in NvFOpen: the APK by NvAPKOpen, then the packs by NvAPKOpenFromPack, both through the PLT. For a file of
// theirs the first is told there is none, the second gives it. [files] replace = 0 of coop.ini turns the folder itself
// off. The launcher has all these switches, so a game that does not start with such files can be got back; what the game
// falls with at its first start goes off by itself (PlayerModStart, PlayerFolderStart).
enum { MODS = 16 };
static PlayerFiles g_own[MODS + 1];
static int g_owns;
static int g_tries;  // this start is the first with some of them
static void* (*g_openFromApk)(const char*);  // an AAsset*

static const unsigned char* VideoCaps(void) {
    static const unsigned char* caps;
    if (!caps) {
        uint32_t i = SymbolIndex(&g_game, "RQCaps");
        if (i) caps = (const unsigned char*)(g_game.bias + g_game.symtab[i].st_value);
    }
    return caps;
}

static char g_files[300];     // ".../Android/data/<package>/files/"
static size_t g_filesLength;

// "graphics/PC Assets/", "" for the folder itself
static const char* OwnName(int i) { return g_own[i].root + g_filesLength; }

// where the ".on" that tells how its first start went is: a mod's lies in it, the folder's is files/coop/files.on
static const char* OwnMark(int i) {
    static char path[340];
    if (*OwnName(i)) return g_own[i].root;
    snprintf(path, sizeof path, "%scoop/files", g_files);
    return path;
}

static void* OpenFromApkHook(const char* name) {
    const char* path;
    if (PlayerFilesAnswer(g_own, g_owns, name, VideoCaps(), &path) != FILE_GAMES) return NULL;
    // a set of textures left alone though its list is the player's (the game asks the list once, when it loads the set)
    char key[256], set[64];
    if (PlayerFileKey(name, key, sizeof key) && sscanf(key, "texdb/%63[^/]/%*[^.].txt", set) == 1 && strstr(key, ".txt"))
        for (int i = 0; i < g_owns; ++i)
            if (PlayerFileFind(&g_own[i], key))
                Log("%s%s is not taken: its set has no .%s.dat or .%s.tmb, which this phone's video chip needs", OwnName(i), key,
                    PlayerTexFormat(set, VideoCaps()), PlayerTexFormat(set, VideoCaps()));
    return g_openFromApk(name);
}

// for the mod (features/skins: a dub in place of the game's speech is heard, not a skin's voice)
__attribute__((visibility("default"))) int SacoopPlayerHas(const char* name) {
    const char* path;
    return PlayerFilesAnswer(g_own, g_owns, name, VideoCaps(), &path) == FILE_PLAYERS;
}

// for the mod (features/aml-compat/ModGuard): should this start fall, these files are the first to be suspected
__attribute__((visibility("default"))) int SacoopPlayerTries(void) { return g_tries; }

// for the mod (features/skygfx), once the game has got to its world (or, `world` 0, to its menu): none of the player's
// files of this start is one it falls with. And what kind of textures this phone takes, for the launcher to tell of a mod
// without them (GraphicsMods.java): RQCaps is filled by now.
__attribute__((visibility("default"))) void SacoopPlayerGot(int world) {
    for (int i = 0; i < g_owns; ++i)
        if (g_own[i].count && (world || PlayerModStart(OwnMark(i)) == MOD_STARTS))
            PlayerModTell(OwnMark(i), world ? MOD_RAN : MOD_MENU);
    char path[340];
    snprintf(path, sizeof path, "%scoop/chip.txt", g_files);
    FILE* f = VideoCaps() ? fopen(path, "w") : NULL;
    if (!f) return;
    fputs(PlayerTexFormat("gta3", VideoCaps()), f);
    fclose(f);
}

static void FindPlayerFiles(void) {
    g_filesLength = (size_t)snprintf(g_files, sizeof g_files, "/storage/emulated/%u/Android/data/%s/files/",
                                     (unsigned)getuid() / 100000u, g_package);
    if (g_filesLength >= sizeof g_files) return;
    int n = PlayerModsScan(g_own, MODS, g_files);
    int folder = SwitchedOn("[files]", "replace") ? n++ : -1;
    if (folder >= 0) {
        PlayerFiles* f = &g_own[folder];
        PlayerFilesScan(f, g_files);
        if (PlayerFolderStart(OwnMark(folder), f->sum) == MOD_STARTS) f->fell = 1, f->count = 0;
    } else {
        Log("the player's own game files are turned off ([files] replace)");
    }
    size_t all = 0;
    for (int i = 0; i < n; ++i) all += g_own[i].count;
    if (all && !HookPlt(&g_game, "_Z9NvAPKOpenPKc", (void*)OpenFromApkHook, (void**)&g_openFromApk)) {
        Log("NvAPKOpen not found: the player's own game files are not read");
        return;
    }
    for (int i = 0; i < n; ++i) {
        const PlayerFiles* f = &g_own[i];
        const char* name = *OwnName(i) ? OwnName(i) : "the player's folder";
        if (f->fell) {
            Log("%s is left out: the last start with it did not reach the game", name);
            continue;
        }
        if (f->scripts) Log("%s: data/script is not taken, SA:COOP needs the game's own (%d files)", name, f->scripts);
        if (f->unreadable) Log("%s: %d files are empty, of 2 GB and more or cannot be read, not taken", name, f->unreadable);
        if (!f->count) {
            if (*OwnName(i)) Log("%s: no files of the game in it", name);
            continue;
        }
        if ((i == folder ? PlayerFolderStart(OwnMark(i), f->sum) : PlayerModStart(f->root)) != MOD_RAN) {
            if (i == folder) PlayerFolderTry(OwnMark(i), f->sum);
            else PlayerModTell(f->root, MOD_STARTS);
            g_tries = 1;
        }
        Log("%s: %zu files go in place of the game's:", name, f->count);
        enum { SHOWN = 80 };
        for (size_t k = 0; k < f->count && k < SHOWN; ++k) Log("  %s", f->list[k].key);
        if (f->count > SHOWN) Log("  and %zu more", f->count - SHOWN);
    }
    g_owns = n;  // last: the hook reads the lists from here on
}

// The game's data outside the APK (a small APK whose launcher downloads it, src/android-launcher GameData, 12.12): the
// game asks for a file the APK itself (NvAPKOpen), then the packs of Play Asset Delivery (NvAPKOpenFromPack, NvFOpen's
// second look). Our folder is asked first there: files/packs/game/assets/<name> in the app's own storage. Here and not
// in the mod: AML starts on the UI thread while the game's thread may open its files already.
static char g_packAssets[256];
static FILE* (*g_openFromPack)(const char*);

static FILE* OpenFromPackHook(const char* name) {
    const char* own;
    int whose = PlayerFilesAnswer(g_own, g_owns, name, VideoCaps(), &own);
    if (whose != FILE_GAMES) {
        FILE* f = whose == FILE_PLAYERS ? fopen(own, "rb") : NULL;
        if (whose == FILE_PLAYERS && !f) Log("could not open %s", own);
        return f;
    }
    char path[640];
    // the files lie there in lower case (tools/android_patch.py --slim): the app's storage tells case apart, the game
    // asks names as they come (the APK's are matched without case)
    size_t base = strlen(g_packAssets), n = name ? strlen(name) : 0;
    if (n && *name != '/' && !strstr(name, "..") && base + n < sizeof path) {
        memcpy(path, g_packAssets, base);
        for (size_t i = 0; i <= n; ++i) path[base + i] = (char)(name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i]);
        FILE* f = fopen(path, "rb");
        if (f) return f;
    }
    return g_openFromPack ? g_openFromPack(name) : NULL;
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

    snprintf(g_packAssets, sizeof g_packAssets, "/data/user/%u/%s/files/packs/game/assets/", (unsigned)getuid() / 100000u,
             package);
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
    if (!HookPlt(&g_game, "_Z17NvAPKOpenFromPackPKc", (void*)OpenFromPackHook, (void**)&g_openFromPack))
        Log("NvAPKOpenFromPack not found: data outside the APK is not read");
    else
        FindPlayerFiles();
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

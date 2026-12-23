#include "features/aml-compat/ModGuard.h"

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mod/amlmod.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "features/aml-compat/Blame.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lang/Lang.h"
#include "shared/platform/apk/Apk.h"

namespace coop::amlcompat::guard {

namespace {

// AML's list of the mods (its src/modslist.cpp, include/modslist.h, mod/listitem.h; libAML.so is the APK's own, 1.5.0)
struct Desc {
    ModInfo* info;
    void* handle;
    void* needs;
    char path[256];
};
struct Item {
    Item *prev, *next, *last;
    unsigned count;
    ModInfo* info;
    Desc* desc;
    void* handle;
};

// constinit: Start runs before the constructors of this library's globals, which would empty them after it
constinit std::string g_mods, g_mark, g_told;  // .../mods/, the mark of a start under way, what the player was told of
constinit std::vector<std::string> g_lines;    // for the log: it is not open yet in Start
constinit std::vector<std::string> g_off, g_wrong;
bool g_marked = false;
bool g_jpatchFell = false;

std::string ReadFile(const std::string& path, size_t most = 1 << 20) {
    std::string out;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return out;
    char buf[65536];
    for (size_t n; out.size() < most && (n = fread(buf, 1, sizeof buf, f)) > 0;) out.append(buf, n);
    fclose(f);
    return out;
}
void WriteFile(const std::string& path, const std::string& text) {
    if (FILE* f = fopen(path.c_str(), "wb")) {
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
    }
}
std::vector<std::string> Lines(const std::string& text) {
    std::vector<std::string> out;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        if (end > at) out.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    return out;
}
bool Has(const std::vector<std::string>& v, const std::string& s) {
    for (const auto& x : v)
        if (x == s) return true;
    return false;
}
std::string Join(const std::vector<std::string>& v) {
    std::string out;
    for (const auto& x : v) out += (out.empty() ? "" : ", ") + x;
    return out;
}
bool ModifiedAt(const std::string& path, timespec& t) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    t = st.st_mtim;
    return true;
}

// 64, 32, or 0: not a library
int Bits(const std::string& path) {
    unsigned char head[5] = {};
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    bool ok = read(fd, head, sizeof head) == (ssize_t)sizeof head && memcmp(head, "\x7f" "ELF", 4) == 0;
    close(fd);
    return !ok ? 0 : head[4] == 2 ? 64 : head[4] == 1 ? 32 : 0;
}

// The mods that are not ours: the loader's marks tell ours (src/android-loader, PlaceSkyGfx, PlacePort). JPatch is as its
// author made it for 2.10, so a fall in it turns it off as any other mod's
bool Ours(const std::string& name) {
    return name == "libcoop.so" || name == "libSkyGFXMobile64.so" || (name != kJPatch && OfApk(name));
}

void List(std::vector<std::string>& foreign, std::vector<std::string>& wrong) {
    std::vector<std::string> of32, of64;
    DIR* dir = opendir(g_mods.c_str());
    if (!dir) return;
    while (dirent* e = readdir(dir)) {
        std::string name = e->d_name;
        if (name.size() < 4 || name.compare(name.size() - 3, 3, ".so") != 0) continue;
        int bits = Bits(g_mods + name);
        if (bits == 32) of32.push_back(name);
        if (bits == 64) of64.push_back(name);
        if (bits == 64 && !Ours(name)) foreign.push_back(name);
    }
    closedir(dir);
    // an archive has libX.so for 32 bits and libX64.so for 64: the first is none of this game's, which is no news
    for (const auto& n : of32) {
        std::string stem = n.substr(0, n.size() - 3);
        bool twin = false;
        for (const auto& m : of64) twin |= strncasecmp(m.c_str(), stem.c_str(), stem.size()) == 0;
        if (!twin) wrong.push_back(n);
    }
}

// ---- AML's list

bool (*g_remove)(void*, const char*) = nullptr;               // ModsList::RemoveMod(const char*): its dlclose too
bool (*g_add)(void*, ModInfo*, void*, const char*) = nullptr;  // ModsList::AddMod
void** g_list = nullptr;                                      // ModsList* modlist
Item** g_items = nullptr;                                     // Mods* listMods

bool Bind() {
    void* lib = dlopen("libAML.so", RTLD_NOW | RTLD_NOLOAD);
    if (!lib) return false;
    g_remove = (decltype(g_remove))dlsym(lib, "_ZN8ModsList9RemoveModEPKc");
    g_add = (decltype(g_add))dlsym(lib, "_ZN8ModsList6AddModEP7ModInfoPvPKc");
    g_list = (void**)dlsym(lib, "modlist");
    g_items = (Item**)dlsym(lib, "listMods");
    return g_remove && g_add && g_list && *g_list && g_items;
}

struct Loaded {
    std::string guid, path, file;
    void* base;
};
std::vector<Loaded> Earlier() {
    std::vector<Loaded> out;
    int left = 256;
    for (Item* i = *g_items; i && left--; i = i->next) {
        if (!i->handle || !i->desc || i->desc->info != i->info || i->desc->handle != i->handle || i->desc->path[0] != '/') continue;
        Dl_info di;
        std::string path(i->desc->path, strnlen(i->desc->path, sizeof i->desc->path));
        out.push_back({i->info->GUID(), path, path.substr(path.rfind('/') + 1),
                       dladdr((void*)i->info, &di) ? di.dli_fbase : nullptr});
    }
    return out;
}

// something AML or another mod may hold a pointer into it by
bool HasInterface(void* base) {
    struct Ask {
        void* base;
        bool yes;
    } ask{base, false};
    aml->ListInterfaces(
        [](const char*, void* p, void* data) {
            auto* a = (Ask*)data;
            Dl_info di;
            if (p && dladdr(p, &di) && di.dli_fbase == a->base) a->yes = true;
        },
        &ask);
    return ask.yes;
}

// AML loads the mods in the order the folder gives them, another on each phone. One made with AML's SDK (aml-psdk) asks
// for the game's functions in its static constructors: loaded before this library it got nulls for all of them, and fell
// where it called the first, at a save's loading (18.12, MoreSettings, Unified Button Tweaks). So those loaded before us
// are closed and loaded again, as AML does it (main.cpp, LoadMods), now that its table is ours. None of them has run yet:
// AML calls OnModPreLoad after the last one is loaded.
void LoadAgain(const Loaded& m) {
    if (ReadFile(m.path, 64 << 20).find("libGTASA.so") == std::string::npos) return;  // asks for no game of 2.10
    if (!m.base || HasInterface(m.base)) return;
    std::string copy = std::string(aml->GetDataPath()) + "/" + m.file;
    if (!aml->CopyFile(m.path.c_str(), copy.c_str())) return;  // it stays as it is
    chmod(copy.c_str(), 0770);
    if (!g_remove(*g_list, m.guid.c_str())) {
        remove(copy.c_str());
        return;
    }
    void* handle = dlopen(copy.c_str(), RTLD_NOW);
    auto* info = handle ? (ModInfo * (*)()) dlsym(handle, "__GetModInfo") : nullptr;
    ModInfo* mod = info ? info() : nullptr;
    bool ok = mod && g_add(*g_list, mod, handle, m.path.c_str());
    if (!ok && handle) dlclose(handle);
    remove(copy.c_str());
    g_lines.push_back("AML mod " + m.file + (ok ? " was loaded before SA:COOP: loaded again" : " could not be loaded again: it is out"));
}

// ---- the start before this one

// The file stays, under a name AML does not load: the player gives it its name back to try again
void TurnOff(const std::string& name, const char* why) {
    if (name == kJPatch && OfApk(name)) {  // its switch is in the launcher: the loader puts it in while that is on (Tell)
        unlink((g_mods + name).c_str());
        unlink((g_mods + "." + name + "-from-apk").c_str());
        g_jpatchFell = true;
        g_off.push_back(name);
        g_lines.push_back("JPatch of the APK: " + std::string(why) + ", turned off ([jpatch] enabled)");
        return;
    }
    if (rename((g_mods + name).c_str(), (g_mods + name + ".off").c_str()) != 0) {
        g_lines.push_back("AML mod " + name + ": " + why + ", but its file could not be renamed");
        return;
    }
    g_off.push_back(name);
    g_lines.push_back("AML mod " + name + ": " + why + ", turned off (" + name + ".off)");
}

}  // namespace

bool OfApk(const std::string& name) {
    struct stat st;
    return stat((g_mods + "." + name + "-from-apk").c_str(), &st) == 0;
}

void Start() {
    const char* root = aml->GetAndroidDataRootPath();  // .../Android/data/<package>/
    const char* files = aml->GetAndroidDataPath();     // .../files/
    if (!root || !*root || !files || !*files) return;
    g_mods = std::string(root) + "/mods/";
    std::string dir = std::string(files) + "/coop";
    mkdir(dir.c_str(), 0770);
    g_mark = dir + "/mods-start.txt", g_told = dir + "/mods-told.txt";
    std::vector<std::string> foreign;
    List(foreign, g_wrong);

    // The mark: how many starts in a row fell with no mod named (and "files": that one tried new game files of the
    // player's), then the mods of that start. It goes once the game has run (Update), so one still here with a crash log
    // younger than it is a start that fell.
    std::vector<std::string> before = Lines(ReadFile(g_mark));
    int unnamed = before.empty() ? 0 : atoi(before[0].c_str());
    bool tried = !before.empty() && before[0].find("files") != std::string::npos;
    timespec marked = {}, crashed = {};
    std::string crash = std::string(root) + "/aml_crashlog.txt";
    bool fell = !before.empty() && ModifiedAt(g_mark, marked) && ModifiedAt(crash, crashed) &&
                (crashed.tv_sec > marked.tv_sec || (crashed.tv_sec == marked.tv_sec && crashed.tv_nsec > marked.tv_nsec));
    if (fell && tried) {  // the files are off by now (the loader, the launcher): should it fall again, the mods are next
        g_lines.push_back("the last start fell with new game files of the player's: no AML mod is blamed for it");
    } else if (fell) {
        std::vector<std::string> there;  // that were there then and are here now
        for (const auto& n : foreign)
            if (Has(before, n)) there.push_back(n);
        std::string guilty = Blamed(ReadFile(crash), there);
        if (!guilty.empty()) {
            unnamed = 0;
            TurnOff(guilty, "the last start fell in it");
        } else if (!there.empty() && ++unnamed >= 2) {
            unnamed = 0;
            for (const auto& n : there) TurnOff(n, "two starts in a row fell with it there");
        }
    } else {
        unnamed = 0;
    }
    std::vector<std::string> on;
    for (const auto& n : foreign)
        if (!Has(g_off, n)) on.push_back(n);
    if (on.empty()) {
        unlink(g_mark.c_str());
    } else {
        std::string text = std::to_string(unnamed) + (apk::PlayerTries() ? " files\n" : "\n");
        for (const auto& n : on) text += n + "\n";
        WriteFile(g_mark, text);
        g_marked = true;
    }

    if (foreign.empty() || !Bind()) return;
    for (const Loaded& m : Earlier()) {
        if (Has(g_off, m.file)) g_remove(*g_list, m.guid.c_str());
        else if (Has(on, m.file)) LoadAgain(m);
    }
}

std::string Tell() {
    for (const auto& l : g_lines) LOGI("%s", l.c_str());
    if (g_jpatchFell) {
        Cfg().jpatch = false;
        Cfg().Save();
    }
    if (!g_wrong.empty()) LOGW("AML mods of 32 bits, this game is of 64 and cannot load them: %s", Join(g_wrong).c_str());
    std::string wrong = Join(g_wrong), was = ReadFile(g_told);
    if (wrong != was && !g_told.empty()) WriteFile(g_told, wrong);  // once for a set of them
    if (!g_off.empty())
        return (g_off.size() == 1 ? TR("SA:COOP: игра вылетала с этим модом, он выключен: ",
                                       "SA:COOP: the game crashed with this mod, so it is off now: ")
                                  : TR("SA:COOP: игра вылетала с этими модами, они выключены: ",
                                       "SA:COOP: the game crashed with these mods, so they are off now: ")) +
               Join(g_off);
    if (!wrong.empty() && wrong != was)
        return TR("SA:COOP: эти моды сделаны для 32-битной игры и здесь не работают: ",
                  "SA:COOP: these mods are made for the 32-bit game and do not work here: ") + wrong;
    return "";
}

bool TurnedOff() { return !g_off.empty(); }

void Ran() {
    if (g_marked) unlink(g_mark.c_str());
    g_marked = false;
}

void Update() {
    if (!g_marked) return;
    static uint64_t since = 0;
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    uint64_t now = NowMs();
    if (!findPlayer || !findPlayer(-1)) since = 0;
    else if (!since) since = now;
    else if (now - since > 20000) Ran();
}

}  // namespace coop::amlcompat::guard

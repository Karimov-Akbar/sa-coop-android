#include "shared/platform/apk/Apk.h"

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <mutex>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"

namespace coop::apk {

namespace {

constexpr uint32_t kEnd = 0x06054B50, kCentral = 0x02014B50, kLocal = 0x04034B50;
constexpr uint32_t kMaxCentral = 64u << 20;

int g_fd = -1;
bool g_tried = false;
std::vector<uint8_t> g_central;

uint16_t U16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t U32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

bool ReadAt(uint64_t at, void* to, size_t n) {
    for (size_t done = 0; done < n;) {
        ssize_t r = pread(g_fd, (uint8_t*)to + done, n - done, (off_t)(at + done));
        if (r <= 0) return false;
        done += (size_t)r;
    }
    return true;
}

// The game's library lies in its app's folder (<app>/lib/arm64/libGame.so, extracted) or in the APK itself
// (<app>/base.apk!/lib/arm64-v8a/libGame.so). Else /proc/self/maps: the system maps the app's base.apk for its
// resources, but other apps' too (WebView, Play services): only a path with our package's folder (<package>-...) is ours.
std::string ApkPath() {
    std::string found;
    void* game = dlopen("libGame.so", RTLD_NOW | RTLD_NOLOAD);
    void* sym = game ? dlsym(game, "_Z13FindPlayerPedi") : nullptr;
    Dl_info info{};
    if (sym && dladdr(sym, &info) && info.dli_fname) {
        std::string lib = info.dli_fname;
        size_t bang = lib.find("!/"), at = lib.rfind("/lib/");
        if (bang != std::string::npos) found = lib.substr(0, bang);
        else if (at != std::string::npos) found = lib.substr(0, at) + "/base.apk";
    }
    if (game) dlclose(game);
    struct stat st{};
    if (!found.empty() && stat(found.c_str(), &st) == 0) return found;
    found.clear();
    // Android/data/<package>/files/coop
    std::string dir = Cfg().dir, mark = "Android/data/";
    size_t from = dir.find(mark), to = from == std::string::npos ? from : dir.find('/', from + mark.size());
    std::string package = to == std::string::npos ? "" : "/" + dir.substr(from + mark.size(), to - from - mark.size()) + "-";
    if (FILE* f = package.size() > 2 ? fopen("/proc/self/maps", "re") : nullptr) {
        char line[1024];
        while (found.empty() && fgets(line, sizeof line, f)) {
            const char* path = strchr(line, '/');
            std::string p = path ? Trim(path) : std::string();
            if (p.size() > 9 && p.compare(p.size() - 9, 9, "/base.apk") == 0 && p.find(package) != std::string::npos) found = p;
        }
        fclose(f);
    }
    return found;
}

// the central directory, read once: the end record lies in the file's last 64 KB and 22 bytes (its comment)
bool Open() {
    if (g_tried) return g_fd >= 0;
    g_tried = true;
    std::string path = ApkPath();
    g_fd = path.empty() ? -1 : open(path.c_str(), O_RDONLY | O_CLOEXEC);
    struct stat st{};
    bool ok = g_fd >= 0 && fstat(g_fd, &st) == 0 && st.st_size >= 22;
    uint64_t size = ok ? (uint64_t)st.st_size : 0, from = size > 65557 ? size - 65557 : 0;
    std::vector<uint8_t> tail(ok ? size - from : 0);
    ok = ok && ReadAt(from, tail.data(), tail.size());
    const uint8_t* end = nullptr;
    for (size_t i = tail.size() >= 22 ? tail.size() - 22 : 0; ok && !end; --i) {
        if (U32(&tail[i]) == kEnd) end = &tail[i];
        if (i == 0) break;
    }
    uint32_t cdSize = end ? U32(end + 12) : 0, cdAt = end ? U32(end + 16) : 0;
    ok = end && cdSize <= kMaxCentral && (uint64_t)cdAt + cdSize <= size;
    if (ok) {
        g_central.resize(cdSize);
        ok = ReadAt(cdAt, g_central.data(), cdSize);
    }
    if (!ok) {
        LOGW("APK: %s not read (%s)", path.empty() ? "base.apk" : path.c_str(), path.empty() ? "not found" : "no directory");
        if (g_fd >= 0) close(g_fd);
        g_fd = -1;
        g_central.clear();
    }
    return ok;
}

// /data/user/<n>/<package>/files/packs/game/ : where the loader gives the game its downloaded data (Android's uid is
// user * 100000 + app)
std::string PackRoot() {
    std::string dir = Cfg().dir, mark = "Android/data/";  // Android/data/<package>/files/coop
    size_t from = dir.find(mark), to = from == std::string::npos ? from : dir.find('/', from + mark.size());
    if (to == std::string::npos) return "";
    return Format("/data/user/%u/", (unsigned)getuid() / 100000u) + dir.substr(from + mark.size(), to - from - mark.size()) +
           "/files/packs/game/";
}

// the files under a downloaded folder, by their names in it in lower case
void Files(const std::string& root, const std::string& rel, std::map<std::string, Entry>& out, int depth) {
    DIR* d = depth > 6 ? nullptr : opendir((root + rel).c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        std::string name = e->d_name;
        if (name == "." || name == ".." || (name.size() > 5 && name.compare(name.size() - 5, 5, ".part") == 0)) continue;
        if (name.size() > 3 && name.compare(name.size() - 3, 3, ".ok") == 0) continue;  // the launcher's checked mark
        struct stat st{};
        std::string path = root + rel + name;
        if (stat(path.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) Files(root, rel + name + "/", out, depth + 1);
        else if (S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= 0xFFFFFFFFll)
            out[ToLower(rel + name)] = {0, (uint32_t)st.st_size, path};
    }
    closedir(d);
}

}  // namespace

const std::map<std::string, Entry>& Stored(const std::string& folder) {
    static std::mutex lock;  // the folders are read by the game thread and the install; a folder's map, once made, stays
    static std::map<std::string, std::map<std::string, Entry>> cache;
    std::lock_guard<std::mutex> hold(lock);
    auto it = cache.find(folder);
    if (it != cache.end()) return it->second;
    auto& out = cache[folder];
    if (!Open()) return out;
    for (size_t at = 0; at + 46 <= g_central.size();) {
        const uint8_t* e = &g_central[at];
        if (U32(e) != kCentral) break;
        uint16_t method = U16(e + 10), nameLen = U16(e + 28), extraLen = U16(e + 30), noteLen = U16(e + 32);
        uint32_t packed = U32(e + 20), size = U32(e + 24), local = U32(e + 42);
        if (at + 46 + nameLen > g_central.size()) break;
        std::string name((const char*)e + 46, nameLen);
        at += 46 + (size_t)nameLen + extraLen + noteLen;
        if (method != 0 || packed != size || name.size() <= folder.size() || name.compare(0, folder.size(), folder) != 0) continue;
        uint8_t h[30];
        if (!ReadAt(local, h, sizeof h) || U32(h) != kLocal) continue;
        out[ToLower(name.substr(folder.size()))] = {(uint64_t)local + 30 + U16(h + 26) + U16(h + 28), size};
    }
    if (out.empty())
        if (std::string root = PackRoot(); !root.empty()) Files(root + folder, "", out, 0);
    LOGI("APK: %zu stored files under %s%s", out.size(), folder.c_str(),
         !out.empty() && !out.begin()->second.file.empty() ? " (downloaded)" : "");
    return out;
}

bool ReadAt(const Entry& e, uint64_t at, void* to, size_t n) {
    if (!e.file.empty()) {
        int fd = at <= e.size && n <= e.size - at ? open(e.file.c_str(), O_RDONLY | O_CLOEXEC) : -1;
        bool ok = fd >= 0;
        for (size_t done = 0; ok && done < n;) {
            ssize_t r = pread(fd, (uint8_t*)to + done, n - done, (off_t)(at + done));
            ok = r > 0;
            if (ok) done += (size_t)r;
        }
        if (fd >= 0) close(fd);
        return ok;
    }
    return Open() && at <= e.size && n <= e.size - at && ReadAt(e.offset + at, to, n);
}

bool Read(const Entry& e, std::vector<uint8_t>& out) {
    if (e.file.empty() && !Open()) return false;
    out.resize(e.size);
    return e.file.empty() ? ReadAt(e.offset, out.data(), out.size()) : ReadAt(e, 0, out.data(), out.size());
}

bool PlayerHas(const char* name) {
    void* loader = dlopen("libSACOOP_loader.so", RTLD_NOW | RTLD_NOLOAD);
    auto* has = loader ? (int (*)(const char*))dlsym(loader, "SacoopPlayerHas") : nullptr;
    return has && has(name);
}

bool PlayerTries() {
    void* loader = dlopen("libSACOOP_loader.so", RTLD_NOW | RTLD_NOLOAD);
    auto* tries = loader ? (int (*)())dlsym(loader, "SacoopPlayerTries") : nullptr;
    return tries && tries();
}

void PlayerGot(bool world) {
    void* loader = dlopen("libSACOOP_loader.so", RTLD_NOW | RTLD_NOLOAD);
    if (!loader) return;
    if (auto* got = (void (*)(int))dlsym(loader, "SacoopPlayerGot")) got(world);
    else if (auto* ran = (void (*)())dlsym(loader, "SacoopPlayerRan")) ran();  // the loader of an APK up to 0.3.6, this mod its launcher's update
}

}  // namespace coop::apk

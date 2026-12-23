#include "features/aml-compat/JPatch.h"

#include <dlfcn.h>
#include <mod/amlmod.h>

#include <cstdarg>
#include <string>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"

#ifdef COOP_JPATCH  // the folder with libJPatch64.so and its LICENSE; a build without it has nothing to put

static char g_package[256];

static void Log(const char* fmt, ...) {
    char text[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    LOGI("%s", text);
}

#include "android-loader/shared/lib/port-place/PortPlace.h"

asm(".section .rodata.coop_jpatch,\"a\",%progbits\n"
    ".hidden coop_jpatch\n.globl coop_jpatch\ncoop_jpatch:\n.incbin \"" COOP_JPATCH "/libJPatch64.so\"\n"
    ".hidden coop_jpatch_end\n.globl coop_jpatch_end\ncoop_jpatch_end:\n"
    ".hidden coop_jpatch_licence\n.globl coop_jpatch_licence\ncoop_jpatch_licence:\n.incbin \"" COOP_JPATCH "/LICENSE\"\n"
    ".hidden coop_jpatch_licence_end\n.globl coop_jpatch_licence_end\ncoop_jpatch_licence_end:\n.previous\n");
extern "C" const char coop_jpatch[], coop_jpatch_end[], coop_jpatch_licence[], coop_jpatch_licence_end[];

// `to` holds these bytes: written only when it does not, since its time is the mark of the copy in mods/ (MarkOf)
static bool Keep(const std::string& to, const char* from, const char* end) {
    std::string want(from, end), have(want.size() + 1, 0);
    if (FILE* f = fopen(to.c_str(), "rbe")) {
        have.resize(fread(have.data(), 1, have.size(), f));
        fclose(f);
        if (have == want) return true;
    }
    std::string part = to + ".part";
    FILE* f = fopen(part.c_str(), "wbe");
    if (!f) return false;
    bool ok = fwrite(want.data(), 1, want.size(), f) == want.size();
    ok = fclose(f) == 0 && ok && rename(part.c_str(), to.c_str()) == 0;
    if (!ok) unlink(part.c_str());
    return ok;
}

namespace coop::amlcompat {

void PlaceOwnJPatch() {
    // the APK's libraries lie beside the game's: one with JPatch puts it in by itself (Loader.c)
    void* game = dlopen("libGame.so", RTLD_NOW | RTLD_NOLOAD);
    void* sym = game ? dlsym(game, "_Z13FindPlayerPedi") : nullptr;
    Dl_info info{};
    bool known = sym && dladdr(sym, &info) && info.dli_fname;
    std::string lib = known ? info.dli_fname : "";
    if (game) dlclose(game);
    struct stat st;
    if (!known || stat((lib.substr(0, lib.rfind('/')) + "/" + kJPatch.file).c_str(), &st) == 0) return;

    std::string root = aml->GetAndroidDataRootPath() ? aml->GetAndroidDataRootPath() : "";  // .../Android/data/<package>/
    while (!root.empty() && root.back() == '/') root.pop_back();
    std::string package = root.substr(root.rfind('/') + 1);
    if (package.empty() || package.size() >= sizeof g_package) return;
    memcpy(g_package, package.c_str(), package.size() + 1);

    unsigned user = (unsigned)getuid() / 100000u;
    std::string own = Format("/data/user/%u/%s/files/jpatch", user, g_package);
    std::string licences = Cfg().dir + "/licenses";
    mkdir(own.c_str(), 0700);
    mkdir(licences.c_str(), 0770);
    if (!Keep(own + "/" + kJPatch.file, coop_jpatch, coop_jpatch_end)) {
        LOGW("JPatch of the update could not be written: %s", strerror(errno));
        return;
    }
    Keep(licences + "/JPatch.txt", coop_jpatch_licence, coop_jpatch_licence_end);  // its author's
    PlaceJPatch(own.c_str(), Format("/storage/emulated/%u/Android/data/%s/mods", user, g_package).c_str());
}

}  // namespace coop::amlcompat

#else

void coop::amlcompat::PlaceOwnJPatch() {}

#endif

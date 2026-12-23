#include "features/cleo/CleoGuard.h"

#include <dirent.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <ctime>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/lang/Lang.h"

namespace coop::cleo::guard {

namespace {

State* g_state = nullptr;
uint64_t g_begunMs = 0;

bool Auto(const std::string& name) { return name.size() > 4 && !strcasecmp(name.c_str() + name.size() - 4, ".csa"); }

bool TurnOff(const std::string& dir, const std::string& name) {
    bool ok = rename((dir + name).c_str(), (dir + name + ".off").c_str()) == 0;
    LOGW("CLEO: %s %s", name.c_str(), ok ? "is off now: the game fell with it" : "could not be turned off");
    return ok;
}

}  // namespace

std::string Start(const std::string& dir, const std::string& state, const std::string& crashLog, std::string& menu) {
    int fd = open(state.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0 || ftruncate(fd, sizeof(State)) != 0) {
        LOGW("CLEO: no state of the last run, a script the game falls with stays on");
        if (fd >= 0) close(fd);
        return "";
    }
    void* m = mmap(nullptr, sizeof(State), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return "";
    g_state = (State*)m;
    struct stat st;
    std::string script, off;
    Verdict v = Judge(*g_state, stat(crashLog.c_str(), &st) == 0 ? (int64_t)st.st_mtime : 0, script);
    if (v == Verdict::SCRIPT && !Auto(script)) {
        LOGW("CLEO: the game ended while %s ran", script.c_str());
        menu = script;
    } else if (v == Verdict::SCRIPT) {
        if (TurnOff(dir, script)) off = script;
    } else if (v == Verdict::ALL) {
        std::vector<std::string> all;
        if (DIR* d = opendir(dir.c_str())) {
            while (dirent* e = readdir(d))
                if (Auto(e->d_name)) all.push_back(e->d_name);
            closedir(d);
        }
        for (const std::string& n : all)
            if (TurnOff(dir, n)) off += (off.empty() ? "" : ", ") + n;
    }
    if (off.empty()) return "";
    return (v == Verdict::SCRIPT ? TR("SA:COOP: игра вылетала с этим скриптом CLEO, он выключен: ",
                                      "SA:COOP: the game crashed with this CLEO script, so it is off now: ")
                                 : TR("SA:COOP: игра вылетала с этими скриптами CLEO, они выключены: ",
                                      "SA:COOP: the game crashed with these CLEO scripts, so they are off now: ")) + off;
}

void Running(const char* script) {
    if (!g_state) return;
    if (script) snprintf(g_state->now, sizeof g_state->now, "%s", script);
    else g_state->now[0] = 0;
}

void Begun() {
    if (!g_state) return;
    g_begunMs = NowMs();
    g_state->startedAt = (int64_t)time(nullptr);
    g_state->started = 1;
}

void Frame() {
    if (g_state && g_state->started && NowMs() - g_begunMs > 20000) Ran();
}

void Ran() {
    if (g_state) g_state->started = 0, g_state->falls = 0;
}

}  // namespace coop::cleo::guard

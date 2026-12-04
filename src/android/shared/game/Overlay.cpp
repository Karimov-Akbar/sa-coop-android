#include "shared/game/Overlay.h"

#include <cstring>
#include <map>
#include <vector>

#include "common/lib/log/Log.h"
#include "shared/game/Game.h"

namespace coop::game::overlay {

namespace {

std::map<uintptr_t, std::vector<uint8_t>> g_own;
uint32_t g_restarts = 0;

int (*o_save)(int) = nullptr;
int HookSave(int slot) {
    bool coop = coopSave && coopSave();
    std::vector<std::pair<uintptr_t, std::vector<uint8_t>>> session;
    session.reserve(g_own.size());
    for (auto& [at, own] : g_own) {
        if (coop) break;  // the host's world as it is
        session.push_back({at, std::vector<uint8_t>((uint8_t*)at, (uint8_t*)at + own.size())});
        memcpy((void*)at, own.data(), own.size());
    }
    static auto* last = (char*)Addr("_ZN6CStats21LastMissionPassedNameE");  // 8 bytes
    const char* name = coop && coopName ? coopName() : nullptr;
    char was[8] = {};
    bool named = last && name && *name;
    if (named) memcpy(was, last, 8), memset(last, 0, 8), strncpy(last, name, 7);
    int r = o_save(slot);
    if (named) memcpy(last, was, 8);
    for (auto& [at, now] : session) memcpy((void*)at, now.data(), now.size());
    if (coop) LOGI("A save: the host's world as a co-op save (%zu places of it), named %s", g_own.size(), named ? name : "as our own");
    else if (!session.empty()) LOGI("A save: %zu places of ours under the host's world written as they were", session.size());
    return r;
}

// the world goes (a load, a new game, the menu's quit): what is kept is no more there to put back, and the next world
// brings its own
void Forget() {
    if (!g_own.empty()) LOGI("The game restarts: %zu places kept under the host's world are its own again", g_own.size());
    g_own.clear();
}
void (*o_shutDown)() = nullptr;
void HookShutDown() {
    if (onWorldGone) onWorldGone();
    Forget();
    o_shutDown();
}
void (*o_restart)() = nullptr;
void HookRestart() {
    Forget();
    o_restart();
    ++g_restarts;
}

}  // namespace

void (*onWorldGone)() = nullptr;
bool (*coopSave)() = nullptr;
const char* (*coopName)() = nullptr;

bool Install() {
    bool ok = Hook("_ZN19CGenericGameStorage11GenericSaveEi", (void*)HookSave, (void**)&o_save);
    Hook("_ZN5CGame18ShutDownForRestartEv", (void*)HookShutDown, (void**)&o_shutDown);
    Hook("_ZN5CGame24InitialiseWhenRestartingEv", (void*)HookRestart, (void**)&o_restart);
    return ok;
}

void Keep(void* at, size_t n) {
    if (!at || !n || g_own.count((uintptr_t)at)) return;
    g_own[(uintptr_t)at].assign((uint8_t*)at, (uint8_t*)at + n);
}

void KeepAs(void* at, const void* own, size_t n) {
    if (!at || !n || g_own.count((uintptr_t)at)) return;
    g_own[(uintptr_t)at].assign((const uint8_t*)own, (const uint8_t*)own + n);
}

bool Kept(const void* at) { return g_own.count((uintptr_t)at) != 0; }

const uint8_t* Own(const void* at) {
    auto it = g_own.find((uintptr_t)at);
    return it == g_own.end() ? nullptr : it->second.data();
}

void PutBack(void* at) {
    auto it = g_own.find((uintptr_t)at);
    if (it == g_own.end()) return;
    memcpy(at, it->second.data(), it->second.size());
    g_own.erase(it);
}

void Drop(const void* at) { g_own.erase((uintptr_t)at); }

void PutBackAll() {
    if (!g_own.empty()) LOGI("The session ended: %zu places of ours under the host's world are ours again", g_own.size());
    for (auto& [at, own] : g_own) memcpy((void*)at, own.data(), own.size());
    g_own.clear();
}

uint32_t Restarts() { return g_restarts; }

}  // namespace coop::game::overlay

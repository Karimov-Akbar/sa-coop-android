#include "features/host-world/StoryThreads.h"

#include <cctype>
#include <cstring>

#include "common/lib/log/Log.h"
#include "features/host-world/StoryTable.h"
#include "shared/game/Game.h"
#include "shared/game/Radar.h"
#include "shared/game/Script.h"
#include "shared/game/VarMap.h"

namespace coop::hostworld::story {

namespace {

using game::Field;
namespace radar = game::radar;

constexpr int kThreadSize = 0x130, kThreadCount = 96, kName = 0x10, kExternal = 0x117, kMission = 0x12C;  // CRunningScript

uint8_t* Space() {
    static auto* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    return space;
}
int32_t& Var(int variable) { return *(int32_t*)(Space() + variable * 4); }
int32_t Value(int variable) { return Var(variable); }
float Real(int variable) { return *(float*)(Space() + variable * 4); }

uint8_t* Threads() {
    static auto* threads = (uint8_t*)game::Addr("_ZN11CTheScripts12ScriptsArrayE");
    return threads;
}
void** Active() {
    static auto** active = (void**)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    return active;
}
void** Idle() {
    static auto** idle = (void**)game::Addr("_ZN11CTheScripts12pIdleScriptsE");
    return idle;
}

// mainv1.scm of 2.11.311 (its first command jumps over its variables), and a thread's start is where the table says: the
// name's command (03A4, type 9, 8 letters) within its first commands
bool OurScript() {
    int32_t end = 0;
    if (Space()) memcpy(&end, Space() + 3, 4);
    return end == (int32_t)game::kPhoneGlobalsEnd && Threads() && Active() && Idle();
}
bool StartsThere(const Thread& t) {
    const uint8_t* p = Space() + t.start;
    for (int i = 0; i < 16; ++i)
        if (p[i] == 0xA4 && p[i + 1] == 0x03 && p[i + 2] == 0x09) {
            char name[9] = {};
            for (int k = 0; k < 8; ++k) name[k] = (char)tolower(p[i + 3 + k]);
            return !strcmp(name, t.name);
        }
    return false;
}

std::string NameOf(const void* thread) {
    const char* n = (const char*)thread + kName;
    return std::string(n, strnlen(n, 8));
}

}  // namespace

bool Fit(const std::set<std::string>& names) {
    if (!OurScript()) return false;
    std::set<std::string> want, known, runs;
    for (const Thread& t : kThreads) {
        known.insert(t.name);
        if (names.empty() ? Runs(t, Value) : names.count(t.name) != 0) want.insert(t.name);
    }
    std::set<std::string> extra;
    for (void* s = *Active(); s; s = Field<void*>(s, 0)) {
        if (Field<uint8_t>(s, kMission) || Field<uint8_t>(s, kExternal)) continue;
        std::string name = NameOf(s);
        if (known.count(name)) (want.count(name) ? runs : extra).insert(name);
    }
    std::string started, stopped;
    for (const std::string& name : extra) {
        game::Cmd(0x0459).S(name.c_str()).Run();  // TERMINATE_ALL_SCRIPTS_WITH_THIS_NAME
        stopped += " " + name;
    }
    static auto start = game::Fn<uint8_t* (*)(uint8_t*)>("_ZN11CTheScripts14StartNewScriptEPh");
    for (const Thread& t : kThreads) {
        if (!want.count(t.name) || runs.count(t.name)) continue;
        int idle = 0;  // the game takes the first one without asking whether there is any; some stay for the missions
        for (void* s = *Idle(); s && idle < 16; s = Field<void*>(s, 0)) ++idle;
        if (!start || idle < 16 || !StartsThere(t)) {
            LOGW("The story's thread %s is not started: %d places free, %s", t.name, idle,
                 StartsThere(t) ? "its start is there" : "its start is not there");
            continue;
        }
        uint8_t* s = start(Space() + t.start);
        strncpy((char*)s + kName, t.name, 8);  // its first command gives it the same: known by it before that too
        runs.insert(t.name);
        started += std::string(" ") + t.name;
    }
    if (!started.empty() || !stopped.empty())
        LOGI("The story's threads, %s: started%s, stopped%s", names.empty() ? "by its variables" : "as the host's",
             started.empty() ? " none" : started.c_str(), stopped.empty() ? " none" : stopped.c_str());
    return true;
}

ForSave::ForSave(const std::set<std::string>& names) {
    if (!OurScript()) return;
    m_threads.assign(Threads(), Threads() + kThreadCount * kThreadSize);
    m_active = *Active(), m_idle = *Idle();
    Fit(names);
}

ForSave::~ForSave() {
    if (m_threads.empty()) return;
    memcpy(Threads(), m_threads.data(), m_threads.size());
    *Active() = m_active, *Idle() = m_idle;
}

void TakeOver() {
    if (!OurScript()) return;
    auto contact = [](const uint8_t* t) { return radar::InUse(t) && radar::Type(t) == radar::TYPE_CONTACT; };
    int points = 0, taken = 0;
    bool old = false;
    for (int i = 0; i < radar::kTraces; ++i) {
        const uint8_t* t = radar::At(i);
        if (!contact(t) || !radar::IsCoopContact(t)) continue;
        ++points;
        old |= Field<uint32_t>(t, radar::COLOUR) == radar::kCoopContact;
    }
    if (!points) return;
    // Every start point of such a world, our own ones too: one that stood for the host's may be another strand's by now
    // (Ryder's house: the intro's blip variable, then Ryder's). A variable with a blip of its own alive keeps it.
    for (int i = 0; i < radar::kTraces; ++i) {
        uint8_t* t = radar::At(i);
        if (!contact(t)) continue;
        const auto& at = Field<game::CVector>(t, radar::POS);
        bool ours = false;
        for (const Point& p : kPoints) {
            if (!At(p, at.x, at.y, t[radar::SPRITE], Value, Real)) continue;
            const uint8_t* has = radar::Of(Var(p.blip));
            if (has && has != t) continue;
            Var(p.blip) = i | (int)Field<uint16_t>(t, radar::COUNTER) << 16;
            ours = true;
        }
        if (!ours || !radar::IsCoopContact(t)) continue;
        Field<uint32_t>(t, radar::COLOUR) = 2;  // as ADD_SPRITE_BLIP_FOR_CONTACT_POINT gives: the script's now
        ++taken;
    }
    LOGI("A co-op save loaded: %d start points of the host's, %d of them our story's now", points, taken);
    if (old) Fit({});
}

}  // namespace coop::hostworld::story

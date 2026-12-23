#include "shared/game/Script.h"

#include <cstddef>
#include <cstring>
#include <map>
#include <utility>
#include <vector>
#include <strings.h>

#include "common/lib/log/Log.h"
#include "shared/game/Game.h"

namespace coop::game {

namespace {

// CRunningScript of the mobile build (aml-psdk game_sa/engine/RunningScript.h, CHECKSIZE 0x130 on arm64; its offsets
// compiled for arm64 are 0x20, 0x6C, 0x115, 0x12C, 22.11.2026)
struct RunningScript {
    void* next;
    void* prev;
    char name[8];
    uint8_t* baseIP;
    uint8_t* currentIP;
    uint8_t* stack[8];
    uint16_t sp;
    int32_t locals[40];
    int32_t timers[2];
    uint8_t isActive, condResult, useMissionCleanup, isExternal, textBlockOverride;
    int8_t brainType;
    uint32_t wakeTime;
    uint16_t logicalOp;
    uint8_t notFlag, wastedBustedCheck, wastedOrBusted;
    int32_t sceneSkipIP;
    uint8_t isMission;
};
static_assert(sizeof(RunningScript) == 0x130);
static_assert(offsetof(RunningScript, currentIP) == 0x20 && offsetof(RunningScript, locals) == 0x6C);
static_assert(offsetof(RunningScript, condResult) == 0x115 && offsetof(RunningScript, isMission) == 0x12C);

void (*ScriptInit)(RunningScript*) = nullptr;
int8_t (*ProcessOneCommand)(RunningScript*) = nullptr;
alignas(16) RunningScript g_script;

}  // namespace

namespace {
void* g_current = nullptr;
void (*o_process)(void*) = nullptr;
void HookProcess(void* script) {
    if (holdThread && holdThread(script)) return;
    void* was = g_current;
    g_current = script;
    o_process(script);
    g_current = was;
}
}  // namespace

void* CurrentScript() { return g_current; }

static void* g_outside = nullptr;
OutsideScript::OutsideScript(void* script) : m_current(g_current), m_outside(g_outside) { g_current = g_outside = script; }
OutsideScript::~OutsideScript() { g_current = m_current, g_outside = m_outside; }
bool IsOutside(const void* script) { return script && script == g_outside; }
bool (*holdThread)(void* script) = nullptr;

int g_ownDepth = 0;
std::map<int, int16_t> g_madeObjects;  // handle -> model: the objects our commands made
bool OwnCommandRunning() { return g_ownDepth > 0; }

const uint8_t* NextArg(const uint8_t* a) {
    switch (a[0]) {
        case 0x01: case 0x06: return a + 5;
        case 0x02: case 0x03: case 0x05: case 0x0A: case 0x0B: case 0x10: case 0x11: return a + 3;
        case 0x04: return a + 2;
        case 0x07: case 0x08: case 0x0C: case 0x0D: case 0x12: case 0x13: return a + 7;
        case 0x09: return a + 9;
        case 0x0E: return a + 2 + a[1];
        case 0x0F: return a + 17;
        default: return a + 9;  // an untyped 8-byte string
    }
}

int32_t* ArgVar(void* script, const uint8_t* a) {
    static uint8_t* space = (uint8_t*)Addr("_ZN11CTheScripts11ScriptSpaceE");
    static auto local = Fn<int32_t* (*)(void*, uint32_t)>("_ZN14CRunningScript25GetPointerToLocalVariableEj");
    uint16_t n;
    memcpy(&n, a + 1, 2);
    if (a[0] == 0x02) return space ? (int32_t*)(space + n) : nullptr;
    if (a[0] == 0x03) return local && script ? local(script, n) : nullptr;
    return nullptr;
}

bool ArgValue(void* script, const uint8_t* a, int32_t& v) {
    switch (a[0]) {
        case 0x01: case 0x06: memcpy(&v, a + 1, 4); return true;
        case 0x04: v = (int8_t)a[1]; return true;
        case 0x05: { int16_t s; memcpy(&s, a + 1, 2); v = s; return true; }
        case 0x02: case 0x03: {
            const int32_t* p = ArgVar(script, a);
            if (!p) return false;
            v = *p;
            return true;
        }
        default: return false;
    }
}

int UsedObjectModel(const char* name) {
    static const uint8_t* used = (const uint8_t*)Addr("_ZN11CTheScripts15UsedObjectArrayE");
    static const uint16_t* count = (const uint16_t*)Addr("_ZN11CTheScripts19NumberOfUsedObjectsE");
    for (int i = 0; used && count && i < *count && i < 395; ++i)  // 395: the array's size in this build (11060 bytes)
        if (!strncasecmp((const char*)used + i * 0x1C, name, 24)) return Field<int32_t>(used, i * 0x1C + 0x18);
    return 0;
}

bool InitScripts() {
    ScriptInit = Fn<void (*)(RunningScript*)>("_ZN14CRunningScript4InitEv");
    ProcessOneCommand = Fn<int8_t (*)(RunningScript*)>("_ZN14CRunningScript17ProcessOneCommandEv");
    static bool hooked = Hook("_ZN14CRunningScript7ProcessEv", (void*)HookProcess, (void**)&o_process);
    return ScriptInit && ProcessOneCommand && hooked;
}

Cmd::Cmd(uint16_t opcode) { Put(&opcode, 2); }

void Cmd::Put(const void* p, size_t n) {
    if (m_size + n > sizeof(m_code)) {
        m_overflow = true;
        return;
    }
    memcpy(m_code + m_size, p, n);
    m_size += n;
}

Cmd& Cmd::I(int32_t v) {
    uint8_t t = 1;  // SCRIPTPARAM_STATIC_INT_32BITS
    Put(&t, 1);
    Put(&v, 4);
    return *this;
}

Cmd& Cmd::F(float v) {
    uint8_t t = 6;  // SCRIPTPARAM_STATIC_FLOAT
    Put(&t, 1);
    Put(&v, 4);
    return *this;
}

Cmd& Cmd::S(const char* text) {
    // CRunningScript::ReadTextLabelFromScript (REA 0x410004) copies such a string's whole length into the handler's
    // buffer, whatever its size: 23 letters, as on the PC (09.12, the security check), fit the handlers' 24 bytes
    size_t n = strnlen(text, 23);
    uint8_t t[2] = {0x0E, (uint8_t)n};  // CRunningScript::ReadTextLabelFromScript reads its length, then its letters
    Put(t, 2);
    Put(text, n);
    return *this;
}

Cmd& Cmd::End() {
    uint8_t t = 0;
    Put(&t, 1);
    return *this;
}

Cmd& Cmd::Out(int32_t* result) {
    if (m_numOuts >= 8) {
        m_overflow = true;
        return *this;
    }
    uint8_t t = 3;  // SCRIPTPARAM_LOCAL_NUMBER_VARIABLE: our script is no mission, its locals are its own
    uint16_t index = (uint16_t)m_numOuts;
    Put(&t, 1);
    Put(&index, 2);
    m_outs[m_numOuts++] = result;
    return *this;
}

bool Cmd::Run() {
    if (m_overflow || !ProcessOneCommand) {
        LOGE("script command %04X not run", *(uint16_t*)m_code);
        return false;
    }
    memset(&g_script, 0, sizeof g_script);
    ScriptInit(&g_script);
    memcpy(g_script.name, "sacoop", 7);
    g_script.baseIP = g_script.currentIP = m_code;
    g_script.isMission = 0;
    ++g_ownDepth;
    ProcessOneCommand(&g_script);
    --g_ownDepth;
    for (int i = 0; i < m_numOuts; ++i)
        if (m_outs[i]) *m_outs[i] = g_script.locals[i];
    // an object our own command made (CREATE_OBJECT, CREATE_OBJECT_NO_OFFSET): a copy of another game's or a prop of an
    // emote, a mission's object to the game, which a save keeps (CPools::SaveObjectPool, +0x1A0 == 2): app/patches
    uint16_t op = *(uint16_t*)m_code & 0x7FFF;
    if ((op == 0x0107 || op == 0x029B) && m_numOuts > 0) {
        static auto getObject = Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
        int handle = g_script.locals[0];
        if (void* o = handle >= 0 && getObject ? getObject(handle) : nullptr) g_madeObjects[handle] = Field<int16_t>(o, 0x32);
    }
    return g_script.condResult != 0;
}

std::vector<std::pair<int, int>> MadeObjects() {
    static auto getObject = Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    std::vector<std::pair<int, int>> out;
    for (auto it = g_madeObjects.begin(); it != g_madeObjects.end();) {
        void* o = getObject ? getObject(it->first) : nullptr;  // gone, or its slot another's (the handle's byte tells)
        if (!o || Field<int16_t>(o, 0x32) != it->second) {
            it = g_madeObjects.erase(it);
            continue;
        }
        out.push_back({it->first, it->second});
        ++it;
    }
    return out;
}

void ForgetMadeObject(int handle) { g_madeObjects.erase(handle); }

}  // namespace coop::game

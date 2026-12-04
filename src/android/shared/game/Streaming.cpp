#include "shared/game/Streaming.h"

#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <strings.h>

#include "common/lib/util/Util.h"
#include "shared/game/Game.h"

namespace coop::game {

namespace {

// CStreaming::ms_aInfoForModel: 26316 CStreamingInfo of 0x14 bytes (the symbol's size, 526320), m_status at 0x10 (aml-psdk)
constexpr int kInfoSize = 0x14, kStatus = 0x10, kModels = 26316;
constexpr int LOADSTATE_LOADED = 1;
constexpr int KEEP_IN_MEMORY = 0x8;  // the PC's RequestCopyModel: a request with no flag lasts one streaming update
constexpr int MISSION_REQUIRED = 0x4;

uint8_t* Info() {
    static auto* info = (uint8_t*)Addr("_ZN10CStreaming16ms_aInfoForModelE");
    return info;
}

// A vehicle's model for a copy. With twelve vehicle models in memory (CStreaming::desiredNumVehiclesLoaded, 22 on a PC)
// and each in use, this game takes in no thirteenth unless the game or a mission requires it: the loading channel
// throws the read model away (CStreaming::ProcessLoadingChannel, REA 0x3B0788: CountMembers, RemoveLoadedVehicle, then
// the flags' test), and KEEP_IN_MEMORY is neither. A PC host's traffic has more models than that: its cars past the
// twelfth were never made here and their people stood "not shown: its vehicle is not here" (30.11.2026: "when cars
// spawn the phone does not see them"). So a vehicle's model is asked for as a mission's (HoldModel) until whoever
// asked says the car holds it (ModelNotNeeded) or stops asking for 10 s. A model a script required already stays the
// script's. Model -> when it was last asked for.
std::map<int, uint64_t> g_heldVehicles;
constexpr int kVehicleType = 6;  // CBaseModelInfo::GetModelType

}  // namespace

bool ModelLoaded(int model) {
    return model >= 0 && model < kModels && Info() && Info()[model * kInfoSize + kStatus] == LOADSTATE_LOADED;
}

bool ModelReady(int model) {
    if (ModelLoaded(model)) return true;
    static auto request = Fn<void (*)(int, int)>("_ZN10CStreaming12RequestModelEii");
    if (!request || model < 0 || model >= kModels) return false;
    if (model < 20000 && ModelType(model) == kVehicleType) {
        uint64_t now = NowMs();
        for (auto it = g_heldVehicles.begin(); it != g_heldVehicles.end();)
            if (now - it->second > 10000) LetModelGo(it->first), it = g_heldVehicles.erase(it);
            else ++it;
        if (auto it = g_heldVehicles.find(model); it != g_heldVehicles.end()) it->second = now, request(model, MISSION_REQUIRED | KEEP_IN_MEMORY);
        else if (HoldModel(model)) g_heldVehicles[model] = now;
        return false;
    }
    request(model, KEEP_IN_MEMORY);
    return false;
}

void ModelHoldsForgotten() { g_heldVehicles.clear(); }

bool HoldModel(int model) {
    static auto request = Fn<void (*)(int, int)>("_ZN10CStreaming12RequestModelEii");
    if (!request || !Info() || model < 0 || model >= kModels) return false;
    bool had = Info()[model * kInfoSize + 6] & MISSION_REQUIRED;  // CStreamingInfo::m_nFlags
    request(model, MISSION_REQUIRED | KEEP_IN_MEMORY);
    return !had;
}

void LetModelGo(int model) {
    static auto free = Fn<void (*)(int)>("_ZN10CStreaming28SetMissionDoesntRequireModelEi");
    if (free && model >= 0 && model < kModels) free(model);
}

void ModelNotNeeded(int model) {
    if (g_heldVehicles.erase(model)) LetModelGo(model);
    static auto deletable = Fn<void (*)(int)>("_ZN10CStreaming19SetModelIsDeletableEi");
    if (deletable && model >= 0 && model < kModels) deletable(model);
}

bool ModelExists(int model) {
    static auto** infos = (void**)Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    return infos && model >= 0 && model < 20000 && infos[model];
}

int ModelType(int model) {
    static auto** infos = (void**)Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    void* mi = infos && model >= 0 && model < 20000 ? infos[model] : nullptr;
    if (!mi) return 0;
    // CBaseModelInfo::GetModelType, the vtable's sixth (CAtomicModelInfo's and CVehicleModelInfo's at +0x38 of their
    // vtables, past the offset and the type info)
    return ((int (*)(void*))(*(void***)mi)[5])(mi);
}

namespace {
std::map<int, std::string> g_ourSpecials;  // the slots we asked for, by the name asked
bool NameOk(const char* name) {
    size_t n = name ? strlen(name) : 0;
    if (n == 0 || n > 15) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}
}  // namespace

namespace {
char g_specialNames[10][16] = {};  // models 290-299
}
void SpecialNamed(int model, const char* name) {
    if (model < 290 || model > 299 || !NameOk(name)) return;
    strncpy(g_specialNames[model - 290], name, 15);
    g_specialNames[model - 290][15] = 0;
}
const char* SpecialName(int model) { return model >= 290 && model <= 299 ? g_specialNames[model - 290] : ""; }

bool SpecialHolds(int model, const char* name) {
    static auto key = Fn<uint32_t (*)(const char*)>("_ZN7CKeyGen15GetUppercaseKeyEPKc");
    static auto** infos = (void**)Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    void* mi = infos && model >= 290 && model <= 299 ? infos[model] : nullptr;
    return mi && key && name && *(const uint32_t*)((const uint8_t*)mi + 0x08) == key(name);  // CModelInfo::GetModelInfo's key
}

int SpecialModelFor(const char* name) {
    if (!NameOk(name) || !Info()) return -1;
    for (int m = 290; m <= 299; ++m)
        if (SpecialHolds(m, name) && Info()[m * kInfoSize + kStatus] != 0) return ModelLoaded(m) ? m : -1;
    // a name this game's archives lack: RequestSpecialModel takes the garbage of a failed CDirectory::FindItem (the PC's #105)
    static auto** dir = (void**)Addr("_ZN10CStreaming19ms_pExtraObjectsDirE");
    static auto findItem = Fn<void* (*)(void*, const char*)>("_ZN10CDirectory8FindItemEPKc");
    if (!dir || !*dir || !findItem || !findItem(*dir, name)) return -1;
    static auto request = Fn<void (*)(int, const char*, int)>("_ZN10CStreaming19RequestSpecialModelEiPKci");
    for (int m = 299; m >= 290 && request; --m)
        if (Info()[m * kInfoSize + kStatus] == 0) {  // nothing in it, nothing asked for
            request(m, name, 2);  // STREAMING_GAME_REQUIRED: until a copy wears it (SpecialWorn)
            g_ourSpecials[m] = name;
            return -1;
        }
    return -1;
}

void SpecialTaken(int model) { g_ourSpecials.erase(model); }

void SpecialWorn(int model) {
    if (g_ourSpecials.erase(model)) ModelNotNeeded(model);
}

bool SpecialReady(int model, const char* name) {
    static std::map<int, std::string> asked;  // what each special slot was asked to hold
    size_t n = strlen(name);
    if (model < 290 || model > 299 || n == 0 || n > 15) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    std::string& was = asked[model];
    if (strcasecmp(was.c_str(), name) != 0) {
        static auto request = Fn<void (*)(int, const char*, int)>("_ZN10CStreaming19RequestSpecialModelEiPKci");
        if (!request) return false;
        request(model, name, KEEP_IN_MEMORY);
        was = name;
        return false;
    }
    // The slot holds that one: its model info's key is the name's (CModelInfo::GetModelInfo compares the key at +8; a
    // request renames the slot at once). Our own script put another one there since: not that one, and not taken from it.
    static auto key = Fn<uint32_t (*)(const char*)>("_ZN7CKeyGen15GetUppercaseKeyEPKc");
    static auto** infos = (void**)Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    void* mi = infos ? infos[model] : nullptr;
    if (!mi || !key || *(const uint32_t*)((const uint8_t*)mi + 0x08) != key(name)) return false;
    return ModelLoaded(model);
}

}  // namespace coop::game

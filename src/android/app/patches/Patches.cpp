#include "app/patches/Patches.h"

#include <dlfcn.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <cstdio>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/CopyPed.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/net/Session.h"

namespace coop::patches {

namespace {

using game::Field;

// A ped getting into a car, the car deleted before its last step: CTaskComplexEnterCar aborts its child, but the set-in
// steps cannot be aborted, and their ProcessPed registers a reference on the car with no test (a script's or a network
// copy's removal does not ask CVehicle::CanBeDeleted). A passer-by crashed so in CEntity::RegisterReference on the PC
// (15.11). Gone car, nothing to set in: the step ends. The parent, aborting, sets the ped out next with the same null car,
// whose subclass it reads: for a ped not in a car only its own part of that step is done (the sit animation off, its own
// ones again). Here the set-in steps keep their car at 0x20 (their constructors register it there), the set-out one at
// 0x10; CPed's bInVehicle is bit 0 of 0x585.
bool (*o_setInDriver)(void*, void*) = nullptr;
bool (*o_setInPassenger)(void*, void*) = nullptr;
bool (*o_setOut)(void*, void*) = nullptr;
bool CarGone(void* task, void* ped) {
    if (Field<void*>(task, 0x20)) return false;
    static int told = 0;
    if (told++ < 5)
        LOGW("A ped (model %d) was getting into a car deleted meanwhile: its entry ends", ped ? (int)Field<int16_t>(ped, 0x32) : -1);
    return true;
}
// CPedIntelligence::ProcessAfterPreRender calls CBike::FixHandsToBars for every ped on a bike (REA 0x5B26EC), and the
// first rider it comes to with the bike's flags up (+0x9A4, +0x9A5) gets its hands put on the handlebars, the flags
// cleared for the other one. Which comes first is the order of the moving entities: with two players on one bike the one
// behind held the bars about every other ride, till a drive-by moved it in that list (30.11.2026, as on the PC). Online,
// a rider that is not the bike's driver (CVehicle +0x5A0) is left out and the flags stay for the driver.
void (*o_fixHands)(void*, void*) = nullptr;
void H_fixHands(void* bike, void* rider) {
    if (net::Net().Online() && rider && Field<void*>(bike, 0x5A0) != rider) return;
    o_fixHands(bike, rider);
}

bool H_setInDriver(void* task, void* ped) { return CarGone(task, ped) || o_setInDriver(task, ped); }
bool H_setInPassenger(void* task, void* ped) { return CarGone(task, ped) || o_setInPassenger(task, ped); }
bool H_setOut(void* task, void* ped) {
    static auto removeSitAnim = game::Fn<void (*)(const void*)>("_ZN13CCarEnterExit16RemoveCarSitAnimERK4CPed");
    static auto restartAnims = game::Fn<void (*)(void*)>("_ZN4CPed22RestartNonPartialAnimsEv");
    if (!Field<void*>(task, 0x10) && ped && !(Field<uint8_t>(ped, 0x585) & 1) && removeSitAnim && restartAnims) {
        removeSitAnim(ped);
        restartAnims(ped);
        return true;
    }
    return o_setOut(task, ped);
}

// RpAnimBlendClumpUpdateAnimations gathers the nodes of a clump's animations and then calls a frame callback for each
// bone. A ped's root bone moves the ped by its animations (velocity extraction), and that reads the first animation's
// nodes with no check. When the last animations of a ped blend out and remove themselves in that same update there are
// none, and the PC's host crashed reading address 0x10 (#116); this build's callbacks read the same way. Then the bones
// keep their pose and the ped is not moved by animation this frame; the next update finds the list empty and leaves the
// clump alone, as the game does. Here: AnimBlendUpdateData's first node array at 0x08; CAnimBlendClumpData's frame count
// 0x10, m_PedPosition 0x18, its frames 0x20 (0x20 bytes each, the flags first, velocity extraction 0x08). Only the
// update's own callbacks get an update data (game::IsFrameUpdate): another caller passes a bone's number.
void (*o_forAllFrames)(void*, void*, void*) = nullptr;
void H_forAllFrames(void* data, void* callback, void* update) {
    if (data && update && game::IsFrameUpdate(callback) && !Field<void*>(update, 0x08)) {
        auto* shift = Field<float*>(data, 0x18);
        auto* frames = Field<uint8_t*>(data, 0x20);
        int n = Field<int32_t>(data, 0x10);
        bool moves = false;
        for (int i = 0; shift && frames && i < n && !moves; ++i) moves = frames[(size_t)i * 0x20] & 0x08;
        if (moves) {  // the case that crashed: anything else goes on as the game does
            shift[0] = shift[1] = 0.0f;
            static int told = 0;
            if (told++ < 5) LOGW("All animations of a ped ended in one update: its pose kept (the game would have crashed)");
            return;
        }
    }
    o_forAllFrames(data, callback, update);
}

// The game runs 96 scripts at most (CTheScripts::ScriptsArray, 0x130 bytes each here), and CTheScripts::StartNewScript
// takes the first idle one without a check: with none left it crashes. The PC's partner crashed so three times as a host's
// cutscene began (#145): an object of the map made real started its script brain. A brain is the one start that can wait:
// its entity stays in the brains' waiting list, and CTheScripts::ProcessWaitingForScriptBrainArray tries it again every
// frame. So a brain does not take the last few slots: those stay for the story's own threads, which cannot wait.
constexpr int kScriptReserve = 8;
int IdleScripts() {
    static auto* idle = (void* const*)game::Addr("_ZN11CTheScripts12pIdleScriptsE");
    int n = 0;
    for (void* s = idle ? *idle : nullptr; s && n < 96; s = Field<void*>(s, 0x00)) ++n;
    return n;
}
void (*o_brainStart)(void*, uint8_t, void*, uint8_t) = nullptr;
void H_brainStart(void* brains, uint8_t index, void* entity, uint8_t flag) {
    if (int idle = IdleScripts(); idle < kScriptReserve) {
        static uint64_t toldMs = 0;
        if (NowMs() - toldMs > 10000) {
            toldMs = NowMs();
            LOGW("Script brain %u waits: %d of 96 script slots left (the game would have crashed with none)", index, idle);
        }
        return;
    }
    o_brainStart(brains, index, entity, flag);
}

// A save keeps the player's model number (CPools::SavePedPool), and an own skin's (the packs' and the player's own, from
// 19999 down) is no model the game knows at its next start: CPools::LoadPedPool asks the streaming for every saved ped's
// model before it makes the player (of model 0 whatever was saved), and CStreaming::RequestModel reads the model info of a
// number under 20000 with no test (23.11: the resume save of a pause, CJ in FAM4 of the packs, crashed its load). The
// player is saved as CJ, the skin comes back from coop.ini after the load; and a model with no model info is not asked
// for (a save made so before, a number from the network), as the game could not load it anyway.
bool (*o_savePedPool)() = nullptr;
bool H_savePedPool() {
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    void* me = findPlayer ? findPlayer(-1) : nullptr;
    int16_t was = me ? Field<int16_t>(me, 0x32) : 0;  // CEntity::m_nModelIndex
    bool own = was >= 300;                            // 0 CJ, 7-288 the game's people, 290-299 the special characters
    if (own) Field<int16_t>(me, 0x32) = 0;
    bool ok = o_savePedPool();
    if (own) {
        Field<int16_t>(me, 0x32) = was;
        LOGI("A save: our player in an own skin (model %d) saved as CJ", was);
    }
    return ok;
}

// A number outside CStreaming::ms_aInfoForModel (26316 entries of 0x14 bytes) is no model at all: RequestModel would set
// its flags and links in what lies around the table. Right before it are the stream thread's queue and the archives'
// file handles (0x8E41A8-0x8E42C8 of the .bss); 03.12.2026 that thread read a garbage handle and woke to an empty queue
// (a guard, the writer not found: whoever asks is logged).
constexpr int kStreamingModels = 26316;
void (*o_requestModel)(int, int) = nullptr;
void H_requestModel(int model, int flags) {
    static auto* const* infos = (void* const*)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    if (model < 0 || model >= kStreamingModels) {
        static int told = 0;
        if (told++ < 5) {
            Dl_info at{};
            void* caller = __builtin_return_address(0);
            bool known = dladdr(caller, &at) && at.dli_fname;
            LOGW("Model %d asked for is outside the streaming's table: left out (asked from %s +0x%lx)", model,
                 known ? at.dli_fname : "?", known ? (unsigned long)((uintptr_t)caller - (uintptr_t)at.dli_fbase) : 0ul);
        }
        return;
    }
    if (model < 20000 && infos && !infos[model]) {
        static int told = 0;
        if (told++ < 5) LOGW("Model %d asked for has no model info: left out (the game would have crashed)", model);
        return;
    }
    o_requestModel(model, flags);
}

// A skin worn instead of CJ (features/skins, an own one from 19999 down or a ped's): CClothes::RebuildPlayer builds CJ's
// clothes into the player's own model (ConstructPedModel of its model index), and every cutscene's loading rebuilds the
// player first (CCutsceneMgr::LoadCutsceneData: RebuildPlayerIfNeeded). The skin's model came out as CJ's clothes on the
// skin's bones, whose bind pose is another: the cutscene's CJ lay in the air with his arms wound round him (23.11; the PC's
// HookConstructPedModel). CJ's clothes go into his model alone; the cutscene's CJ (CSPLAY, cutscene: true) as before.
void (*o_constructPedModel)(uint32_t, void*, const void*, bool) = nullptr;
void H_constructPedModel(uint32_t model, void* clothes, const void* old, bool cutscene) {
    if (!cutscene && model != 0) {
        static int told = 0;
        if (told++ < 3) LOGI("CJ's clothes not built into model %u: a skin is worn", model);
        return;
    }
    o_constructPedModel(model, clothes, old, cutscene);
}

// The commands that make and move script entities (CREATE_CAR, CREATE_CHAR, CREATE_OBJECT, SET_CHAR_COORDINATES,
// WARP_CHAR_FROM_CAR_TO_COORD) clear the spot of this game's random people and cars that collide with the entity, with
// whoever sits in them (CTheScripts::ClearSpaceForMissionEntity, its 23 calls through the PLT in this build). Ours make
// and move the copies of another game's people and things: on the PC a copy deleted this game's taxi with its driver when
// the other player, riding in it here, snapped to its place, and a prop in a hand cleared the people next to it. Those
// clear nothing. A copy of a car still clears its spot (two cars in one place threw each other away: vehicles' gaveWay
// counts on it), and our own player does as the game's scripts do (the PC's HookClearSpace).
void (*o_clearSpace)(const void*, void*) = nullptr;
void H_clearSpace(const void* pos, void* entity) {
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    if (game::OwnCommandRunning() && entity && (game::Field<uint8_t>(entity, 0x5A) & 7) != 2 &&  // CEntity's type: 2 a vehicle
        (!findPlayer || entity != findPlayer(-1)))
        return;
    o_clearSpace(pos, entity);
}

// The pool of col models (CPools::Initialise: 10150 here as on the PC). The map takes nearly all of them for good and
// every vehicle and ped model in memory one more; the streets of two players hold more of those than one player's. A ped
// model loaded with the pool full crashed the PC partner's game (05.11): CPedModelInfo::CreateHitColModelSkinned of this
// build constructs its new CColModel unchecked too (CColModel::operator new gives null from a full pool). Made anew with
// 20000 places right after the game made it empty (the PC's patch of its size; CGame::Init1 calls it through the PLT).
// CPool here: its objects 0, flags 8, size 0x10, first free 0x14 (-1), owns its arrays 0x18; a CColModel 0x38 bytes, a
// free place's flag 0x80 (CPools::Initialise's loop).
constexpr int kColModelPlaces = 20000, kColModelSize = 0x38;
void (*o_poolsInit)() = nullptr;
void H_poolsInit() {
    o_poolsInit();
    static auto** pool = (uint8_t**)game::Addr("_ZN6CPools16ms_pColModelPoolE");
    uint8_t* p = pool ? *pool : nullptr;
    if (!p || Field<int32_t>(p, 0x10) != 10150) {
        LOGW("Col model pool left as it is (%s)", p ? "another size" : "not found");
        return;
    }
    // byte arrays: the game's new[] and delete[] of them are malloc and free (no cookie for a trivial type), and the pool
    // frees its arrays with delete[] on a shutdown
    auto* objects = (uint8_t*)malloc((size_t)kColModelPlaces * kColModelSize);
    auto* flags = (uint8_t*)malloc(kColModelPlaces);
    if (!objects || !flags) {
        free(objects), free(flags);
        return;
    }
    memset(flags, 0x80, kColModelPlaces);
    free(Field<void*>(p, 0x00));
    free(Field<void*>(p, 0x08));
    Field<uint8_t*>(p, 0x00) = objects;
    Field<uint8_t*>(p, 0x08) = flags;
    Field<int32_t>(p, 0x10) = kColModelPlaces;
    Field<int32_t>(p, 0x14) = -1;
    LOGI("Col model pool: %d places", kColModelPlaces);
}

// where a call came from, for the log: the library and the place in it
std::string CodeAt(void* addr) {
    Dl_info info{};
    if (!dladdr(addr, &info) || !info.dli_fname) return Format("%p", addr);
    const char* name = strrchr(info.dli_fname, '/');
    return Format("%s+0x%zx", name ? name + 1 : info.dli_fname, (size_t)((uintptr_t)addr - (uintptr_t)info.dli_fbase));
}

// A procedural object (the rocks, bushes and litter the plant manager lays on the ground: ProcObjectMan_c) deleted by
// anyone but its manager stayed on the manager's list, and when its ground went out of range ProcessTriangleRemoved
// called the dead object's DeleteRwObject through the table its destructor left (the PC's #99: five crashes near Angel
// Pine, the breakable rock each time). Who deletes it is not known: its item leaves the list as the manager's own removal
// takes it off, and the deleting code's place goes to the log (the PC's ForgetProcObject). This build's layout
// (ProcObjectMan_c::ProcessTriangleRemoved, ProcSurfaceInfo_c::AddObject, List_c): g_procObjMan +0 matrices given out, +4
// surface kinds, +8 those (0x58 each, their objects' list at +0x40), +0x7C08 the free items; a list's head 0, an item's
// next +8, its object +0x10, its own matrix +0x20; CEntity's flags 0x28, m_bIsProcObject 0x4000000.
void ForgetProcObject(void* object, void* by) {
    static auto* man = (uint8_t*)game::Addr("g_procObjMan");
    static auto* temps = (uint16_t*)game::Addr("_ZN7CObject14nNoTempObjectsE");
    static auto removeItem = game::Fn<void (*)(void*, void*)>("_ZN6List_c10RemoveItemEP10ListItem_c");
    static auto addItem = game::Fn<void (*)(void*, void*)>("_ZN6List_c7AddItemEP10ListItem_c");
    if (!man || !removeItem || !addItem) return;
    int kinds = std::clamp(Field<int32_t>(man, 4), 0, 128);
    for (int i = 0; i < kinds; ++i) {
        uint8_t* list = man + 8 + (size_t)i * 0x58 + 0x40;
        for (uint8_t* item = Field<uint8_t*>(list, 0); item; item = Field<uint8_t*>(item, 8)) {
            if (Field<void*>(item, 0x10) != object) continue;
            removeItem(list, item);
            addItem(man + 0x7C08, item);
            Field<void*>(item, 0x10) = nullptr;
            if (temps && *temps) --*temps;  // CObject::nNoTempObjects: it counted it
            if (Field<uint8_t>(item, 0x20)) --Field<int32_t>(man, 0), Field<uint8_t>(item, 0x20) = 0;
            static int told = 0;
            if (told++ < 5)
                LOGW("A procedural object (model %d) deleted by %s, not by its manager: off its list", Field<int16_t>(object, 0x32),
                     CodeAt(by).c_str());
            return;
        }
    }
}
void (*o_objectDelete)(void*) = nullptr;
void H_objectDelete(void* object) {  // CObject's deleting destructor, its table's second (the manager calls it so)
    if (object && (Field<uint64_t>(object, 0x28) & 0x4000000)) ForgetProcObject(object, __builtin_return_address(0));
    o_objectDelete(object);
}

// A destroyed object left in the object pool: its place still taken, its table the one its destructors leave
// (CPlaceable's). The population's next look at it called its Remove through that table and the PC's game crashed (a
// player's eight crashes in a gym, 02.11; one in CObject::DeleteAllMissionObjects on a load). Who leaves it is not known:
// its place is given back as CObject::operator delete gives it, and what it was goes to the log. A CObject 0x220 bytes
// here (CObject::operator delete).
bool FreeIfDead(void* o) {
    static auto* placeable = (uint8_t*)game::Addr("_ZTV10CPlaceable");
    static auto** poolPtr = (uint8_t**)game::Addr("_ZN6CPools14ms_pObjectPoolE");
    uint8_t* pool = poolPtr ? *poolPtr : nullptr;
    if (!o || !placeable || !pool || Field<void*>(o, 0) != placeable + 0x10) return false;  // past the offset and type info
    auto* objects = Field<uint8_t*>(pool, 0x00);
    auto* flags = Field<uint8_t*>(pool, 0x08);
    ptrdiff_t off = (uint8_t*)o - objects;
    int i = (int)(off / 0x220);
    if (!objects || !flags || off < 0 || off % 0x220 || i >= Field<int32_t>(pool, 0x10) || (flags[i] & 0x80)) return false;
    static int told = 0;
    if (told++ < 5) {
        const auto& at = Field<game::CVector>(o, 0x08);  // CPlaceable's simple place: where it was made, at least
        LOGW("A destroyed object (model %d, near %.0f %.0f %.0f) was left in the object pool: its place given back",
             Field<int16_t>(o, 0x32), at.x, at.y, at.z);
    }
    flags[i] |= 0x80;
    if (Field<int32_t>(pool, 0x14) > i) Field<int32_t>(pool, 0x14) = i;
    return true;
}
void (*o_manageObject)(void*, const void*) = nullptr;
void H_manageObject(void* object, const void* centre) {
    if (!FreeIfDead(object)) o_manageObject(object, centre);
}
void (*o_deleteMissionObjects)() = nullptr;
void H_deleteMissionObjects() {  // a load's: every place first
    static auto** poolPtr = (uint8_t**)game::Addr("_ZN6CPools14ms_pObjectPoolE");
    if (uint8_t* pool = poolPtr ? *poolPtr : nullptr) {
        auto* objects = Field<uint8_t*>(pool, 0x00);
        auto* flags = Field<uint8_t*>(pool, 0x08);
        for (int i = 0, n = Field<int32_t>(pool, 0x10); objects && flags && i < n; ++i)
            if (!(flags[i] & 0x80)) FreeIfDead(objects + (size_t)i * 0x220);
    }
    o_deleteMissionObjects();
}

// A save can bring the mission flag up with nothing in it left to lower it: a save house's save has it up and PSAVE1
// lowers it a second after the load, a save made in a mission or while dead keeps it. With it up the game shows no
// mission markers and no save disks, launches no story mission, and the partners see the host on a mission for good (the
// PC's: both players of a session lost the story after a host swap). Lowered when a minute after the load no mission
// script holds it (the PC's HealInheritedFlag), in a game of one's own too: such a save is broken there as well.
// CTheScripts::OnAMissionFlag is the flag's place in ScriptSpace, 1 on a mission (CTheScripts::IsPlayerOnAMission); a
// script is a mission's by CRunningScript::m_bIsMission 0x12C.
uint64_t g_inheritedFlagMs = 0;
int32_t* MissionFlag() {
    static auto* place = (const int32_t*)game::Addr("_ZN11CTheScripts14OnAMissionFlagE");
    static auto* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    return place && space && *place > 0 && *place < 339000 ? (int32_t*)(space + *place) : nullptr;
}
bool MissionScriptRuns() {
    static auto* active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    for (void* s = active ? *active : nullptr; s; s = Field<void*>(s, 0x00))
        if (Field<uint8_t>(s, 0x12C)) return true;
    return false;
}
// ---- the other games' copies in our saves (REA, 26.11). This build saves cars (CPools::SaveVehiclePool; the PC saves
// none): a car of a mission's creation (+0x610 == 2: every copy CREATE_CAR made here) or with a player at its wheel (a
// copy is a player here), and in a mission's save (IsMissionSave) every ped and car. Loaded, they were ours: the other
// player's car twice, a second player's CJ in the slot a copy needs. A save is left as the game writes it (its cars hold
// their occupants' refs, its tasks their targets'): the copies' handles and models go to coop/copies_<save>.txt, and
// after that save's load what came back at those handles with those models is deleted the game's way, in the first
// frame (patches::Update runs before the session's updates make the new copies).
struct SavedCopy {
    char kind;  // 'P' a person or a player's copy, 'V' a vehicle, 'O' an object our commands made
    int handle, model;
};
std::vector<SavedCopy> g_dropAfterLoad;

int ModelOf(const void* e) { return Field<int16_t>(e, 0x32); }  // CEntity::m_nModelIndex
std::string CopiesFile(const char* saveFile) {
    std::string name = saveFile;
    size_t cut = name.find_last_of("/\\");
    if (cut != std::string::npos) name = name.substr(cut + 1);
    return name.empty() ? std::string() : Cfg().dir + "/copies_" + name + ".txt";
}

bool (*o_genericSave)(int) = nullptr;
bool H_genericSave(int slot) {
    static auto getPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    static auto getPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    static auto getVehicle = game::Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    static auto* justSaved = (const char*)game::Addr("_ZN19CGenericGameStorage24ms_SaveFileNameJustSavedE");
    std::vector<SavedCopy> copies;
    if (net::Net().Online() && getPedRef && getPed && getVehicle) {
        for (void* p : copyped::Copies()) copies.push_back({'P', getPedRef(p), ModelOf(p)});
        for (int h : peds::MirrorHandles())
            if (void* p = getPed(h)) copies.push_back({'P', h, ModelOf(p)});
        for (int h : vehicles::MirrorHandles())
            if (void* v = getVehicle(h)) copies.push_back({'V', h, ModelOf(v)});
    }
    for (auto& [h, model] : game::MadeObjects()) copies.push_back({'O', h, model});  // online or not: a prop of an emote too
    bool ok = o_genericSave(slot);
    std::string file = ok && justSaved ? CopiesFile(justSaved) : std::string();
    if (file.empty()) return ok;
    if (copies.empty()) {
        std::remove(file.c_str());  // an older record of this save's file: not of what is in it now
        return ok;
    }
    std::string text;
    for (const SavedCopy& c : copies) text += Format("%c %d %d\n", c.kind, c.handle, c.model);
    WriteFileBytes(Utf8ToWide(file), text.data(), text.size());
    LOGI("A save (slot %d): %d copies of the other games and objects of ours noted, taken out after its load", slot,
         (int)copies.size());
    return ok;
}

// what the loaded save brought back of the copies noted at its writing
void ReadSavedCopies() {
    static auto* loadName = (const char*)game::Addr("_ZN19CGenericGameStorage15ms_LoadFileNameE");
    g_dropAfterLoad.clear();
    std::string file = loadName ? CopiesFile(loadName) : std::string();
    std::vector<uint8_t> bytes;
    if (file.empty() || !ReadFileBytes(Utf8ToWide(file), bytes)) return;
    std::string text(bytes.begin(), bytes.end());
    size_t at = 0;
    while (at < text.size() && g_dropAfterLoad.size() < 4096) {
        size_t end = text.find('\n', at);
        std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? text.size() : end + 1;
        SavedCopy c{};
        if (sscanf(line.c_str(), "%c %d %d", &c.kind, &c.handle, &c.model) == 3 && (c.kind == 'P' || c.kind == 'V' || c.kind == 'O') &&
            c.handle >= 0)
            g_dropAfterLoad.push_back(c);
    }
}

void DropLoadedCopies() {
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    static auto getPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    static auto getVehicle = game::Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    void* me = findPlayer ? findPlayer(-1) : nullptr;
    if (!me || !getPed || !getVehicle) return;  // the world is not there yet: next frame
    void* myCar = (Field<uint8_t>(me, 0x585) & 1) ? Field<void*>(me, 0x708) : nullptr;  // bInVehicle, m_pVehicle
    int people = 0, players = 0, cars = 0;
    for (const SavedCopy& c : g_dropAfterLoad) {  // the people first: a car's deletion leaves its riders standing
        void* p = c.kind == 'P' ? getPed(c.handle) : nullptr;
        if (!p || p == me || ModelOf(p) != c.model || peds::NetIdOf(p)) continue;
        if (copyped::RemoveStray(p)) ++players;
        else if (Field<int32_t>(p, 0x720) > 1) game::Cmd(0x009B).I(c.handle).Run(), ++people;  // DELETE_CHAR: not a player
    }
    for (const SavedCopy& c : g_dropAfterLoad) {
        void* v = c.kind == 'V' ? getVehicle(c.handle) : nullptr;
        if (!v || v == myCar || ModelOf(v) != c.model || vehicles::KnownId(v)) continue;
        game::Cmd(0x00A6).I(c.handle).Run();  // DELETE_CAR
        ++cars;
    }
    static auto getObject = game::Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    int objects = 0;
    for (const SavedCopy& c : g_dropAfterLoad) {
        void* o = c.kind == 'O' && getObject ? getObject(c.handle) : nullptr;
        if (!o || ModelOf(o) != c.model) continue;
        game::Cmd(0x0108).I(c.handle).Run();  // DELETE_OBJECT
        ++objects;
    }
    LOGI("The loaded save's copies of the other games taken out: %d people, %d players, %d cars, %d objects", people, players,
         cars, objects);
    g_dropAfterLoad.clear();
}

bool (*o_genericLoad)(bool&) = nullptr;
bool H_genericLoad(bool& variablesLoaded) {
    bool ok = o_genericLoad(variablesLoaded);
    int32_t* flag = MissionFlag();
    g_inheritedFlagMs = ok && flag && *flag == 1 ? NowMs() : 0;
    if (ok) ReadSavedCopies();
    return ok;
}

// A save whose player had a weapon type no weapon has (the PC's: slot 2 of a host's save, four times on loading it,
// something outside the mod wrote it) crashed the load: CPedSaveStructure::Extract takes that type's CWeaponInfo and its
// models' numbers with no test, past the table. The slot is left empty (type 0: Extract skips it), and the weapon in hand
// put in range. This build's CPedSaveStructure (Extract): 13 weapons of 0x1C bytes from +0x18, the type first; the slot
// in hand +0x185 (to CPed's +0x8DC).
void (*o_pedExtract)(uint8_t*, void*) = nullptr;
void H_pedExtract(uint8_t* s, void* ped) {
    if (!s) return o_pedExtract(s, ped);
    for (int i = 0; i < 13; ++i)
        if (int32_t& type = Field<int32_t>(s, 0x18 + i * 0x1C); type < 0 || type > 46) {
            LOGW("A loaded player had weapon type %d in slot %d: left out (the game would have crashed)", type, i);
            type = 0;
        }
    if (int8_t& slot = Field<int8_t>(s, 0x185); slot < -1 || slot > 12) slot = 0;
    o_pedExtract(s, ped);
}

// In a session the world is shared: the pause menu and the map do not stop it (the PC's HookStartUserPause, [game]
// no_pause_menu). MobileMenu::Load pauses as the menu opens (CTimer::StartUserPause, REA 0x70DD90: the flag alone) and
// CGame::Process skips the world while CTimer::m_UserPause is up; the menu is updated before that test, and
// Menu_SwitchOnFromGame has switched our player's controls off for as long as it is open (pad 0's +0x110, given back
// by Menu_SwitchOffToGame), so our CJ takes no touch from under it. A paused phone froze its people, its cars and, as a
// host, its mission for the others, and took all it had missed at once after (30.11.2026). The pause of the app going
// to the background (OS_ApplicationEvent 8) is with no menu open: left as it is.
void RunUnderMenu() {
    static auto* userPause = (uint8_t*)game::Addr("_ZN6CTimer11m_UserPauseE");
    static auto* menu = (const uint8_t*)game::Addr("gMobileMenu");
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    if (!userPause || !*userPause || !menu || !Cfg().noPauseMenu || !net::Net().Online()) return;
    if (!findPlayer || !findPlayer(-1)) return;  // no world yet (the main menu after a join, a world being loaded)
    if (game::Field<int32_t>(menu, 0x24) != 0 || game::Field<void*>(menu, 0x30) != nullptr) *userPause = 0;
}

}  // namespace

void Update() {
    RunUnderMenu();
    if (!g_dropAfterLoad.empty()) DropLoadedCopies();
    if (!g_inheritedFlagMs) return;
    int32_t* flag = MissionFlag();
    if (!flag || *flag != 1 || MissionScriptRuns()) {
        g_inheritedFlagMs = 0;  // its holder let it go, or a mission runs
    } else if (NowMs() - g_inheritedFlagMs > 60000) {
        *flag = 0;
        g_inheritedFlagMs = 0;
        LOGW("The loaded world kept the mission flag up with no script holding it: lowered");
    }
}

void Install() {
    game::Hook("_ZN30CTaskSimpleCarSetPedInAsDriver10ProcessPedEP4CPed", (void*)H_setInDriver, (void**)&o_setInDriver);
    game::Hook("_ZN33CTaskSimpleCarSetPedInAsPassenger10ProcessPedEP4CPed", (void*)H_setInPassenger, (void**)&o_setInPassenger);
    game::Hook("_ZN23CTaskSimpleCarSetPedOut10ProcessPedEP4CPed", (void*)H_setOut, (void**)&o_setOut);
    game::Hook("_ZN5CBike14FixHandsToBarsEP4CPed", (void*)H_fixHands, (void**)&o_fixHands);
    game::Hook("_ZN19CAnimBlendClumpData12ForAllFramesEPFvP18AnimBlendFrameDataPvES2_", (void*)H_forAllFrames,
               (void**)&o_forAllFrames);
    game::Hook("_ZN17CScriptsForBrains27StartNewStreamedScriptBrainEhP7CEntityh", (void*)H_brainStart, (void**)&o_brainStart);
    game::Hook("_ZN6CPools11SavePedPoolEv", (void*)H_savePedPool, (void**)&o_savePedPool);
    game::Hook("_ZN10CStreaming12RequestModelEii", (void*)H_requestModel, (void**)&o_requestModel);
    game::Hook("_ZN8CClothes17ConstructPedModelEjR15CPedClothesDescPKS0_b", (void*)H_constructPedModel, (void**)&o_constructPedModel);
    game::Hook("_ZN11CTheScripts26ClearSpaceForMissionEntityERK7CVectorP7CEntity", (void*)H_clearSpace, (void**)&o_clearSpace);
    game::Hook("_ZN6CPools10InitialiseEv", (void*)H_poolsInit, (void**)&o_poolsInit);
    game::Hook("_ZN7CObjectD0Ev", (void*)H_objectDelete, (void**)&o_objectDelete);  // the slot of CObject's table
    game::Hook("_ZN11CPopulation12ManageObjectEP7CObjectRK7CVector", (void*)H_manageObject, (void**)&o_manageObject);
    game::Hook("_ZN7CObject23DeleteAllMissionObjectsEv", (void*)H_deleteMissionObjects, (void**)&o_deleteMissionObjects);
    game::Hook("_ZN19CGenericGameStorage11GenericLoadERb", (void*)H_genericLoad, (void**)&o_genericLoad);
    game::Hook("_ZN19CGenericGameStorage11GenericSaveEi", (void*)H_genericSave, (void**)&o_genericSave);
    game::Hook("_ZN17CPedSaveStructure7ExtractEP4CPed", (void*)H_pedExtract, (void**)&o_pedExtract);
}

}  // namespace coop::patches

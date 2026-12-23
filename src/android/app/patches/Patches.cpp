#include "app/patches/Patches.h"
#include "app/patches/IdleWait.h"
#include "app/patches/ScreenRate.h"
#include "app/patches/ScriptGuard.h"

#include <dlfcn.h>
#include <sys/system_properties.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <cstdio>
#include <utility>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/CopyPed.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/config/Config.h"
#include "shared/game/DxtBlock.h"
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

// CVehicleAnimGroup::ComputeAnimDoorOffsets (REA 0x6EA79C) reads its door's offset, the first time, off the last frame
// of the group's anim through the static association's hierarchy (+0x18) with no test, and that hierarchy is none while
// the group's anim block (a van's, a bike's, a coach's) is not in memory: the game loads a block before its own entry or
// exit. A copy of the other game's person, dead in a car's copy and being dragged out of it, was put out of it by the mod
// (WARP_CHAR_FROM_CAR_TO_COORD flushes its tasks, and the drag-out's last step runs at once) and the game read address 8
// (06.12.2026). With no anim in memory the offset is none, the door's own place (the step then puts the ped clear of the
// car), and nothing is kept: the next call with the block loaded computes it. Doors 1-6 and their anims and flag bits
// are the function's tables (0x26D6F8, 0x26D710: the bit is exp2f of a float), the rest 0x167 and bit 3.
struct DoorOffset {
    float x, y, z;
};
DoorOffset (*o_doorOffsets)(uint8_t*, int) = nullptr;
DoorOffset H_doorOffsets(uint8_t* group, int door) {
    static auto assocOf = game::Fn<uint8_t* (*)(int, int)>("_ZN12CAnimManager18GetAnimAssociationE12AssocGroupId11AnimationId");
    static constexpr int kAnim[6] = {0x169, 0x16B, 0x175, 0x177, 0x17A, 0x17B};
    static constexpr int kBit[6] = {4, 3, 9, 10, 11, 11};
    const float* known = (const float*)(group + 0x40 + door * 12);
    if (assocOf && known[0] == 0.0f && known[1] == 0.0f && known[2] == 0.0f) {
        bool listed = door >= 1 && door <= 6;
        int anim = listed ? kAnim[door - 1] : 0x167, bit = listed ? kBit[door - 1] : 3;
        int id = (int8_t)group[(Field<uint32_t>(group, 4) & (1u << bit)) ? 1 : 0];
        uint8_t* assoc = assocOf(id, anim);
        if (!assoc || !Field<void*>(assoc, 0x18)) {
            static int told = 0;
            if (told++ < 5) LOGW("A car door's offset (group %d, anim %d) with its anims not in memory: none", id, anim);
            return DoorOffset{0.0f, 0.0f, 0.0f};
        }
    }
    return o_doorOffsets(group, door);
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
// A mission's save (IsMissionSave: the checkpoint a mission's retry loads) writes every ped, the other games' copies too,
// of type PLAYER2, which CPools::LoadPedPool makes CCivilianPed of the saved model (REA 0x568B8C). A copy in a pack skin
// went in with its own number, the retry's load had no model info for it and crashed in CEntity::SetModelIndex, at every
// load of that save after (05.12.2026, 19996). Such a ped is saved as male01, which LoadPedPool asks the streaming for
// itself; one of an older save is made as male01 (H_civilianPed). Both are taken out after the load (DropLoadedCopies).
// A copy's record is longer than the load reads: CPlayerPed::Save (vtable +0xC8) writes CPed's part (4 + 0x1A4 bytes)
// and the player's block (4 + 0x88), and LoadPedPool makes a CCivilianPed of a record of type PLAYER2, whose CPed::Load
// reads CPed's part only (REA 0x564E80, 0x564E0C, 0x568B8C). Every ped after a copy was read 0x8C bytes off, the next one
// made with a type out of the middle of a record, and CPed::CPed crashed on its type's data (06.12.2026, a mission's retry
// of a phone host with two partners, 0x587018). The copies stay out of the save: their pool slots look free for its time
// (flag bit 7, as both of SavePedPool's loops test), as in any save off a mission, which keeps no ped but the player;
// CPedGroups::Load and CPedScriptedTaskRecord::Load take a ped they do not find as none. A copy's record of an older save
// has its player's block read past (H_pedLoad).
// The people's tasks go into a mission's save right after (CPools::Save: SavePedTasks), each under its ped's handle, of the
// peds a mission made (+0x548 == 2, the copies too). The copies were hidden in SavePedPool alone till 13.12.2026, their
// tasks went in, and CPools::LoadPedTasks read the ped it did not find with no test (0x568E40, a phone host's retry from a
// mission's checkpoint, 12.12): hidden there as well; the load's side is H_loadPedTasks.
constexpr int kStandIn = 7;  // male01: the game's first ped model
constexpr int kPedSize = 0x9C8;  // a ped pool slot (SavePedPool's stride)
int SavedPedModel(int model) { return model >= 300 ? kStandIn : model; }  // 0 CJ, 7-288 the game's people, 290-299 special
struct HiddenCopies {  // the copies' pool slots look free while it lives
    std::vector<uint8_t*> slots;
    HiddenCopies() {
        static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
        static auto* pool = (uint8_t**)game::Addr("_ZN6CPools11ms_pPedPoolE");
        if (!pool || !*pool) return;
        void* me = findPlayer ? findPlayer(-1) : nullptr;
        uint8_t* objects = Field<uint8_t*>(*pool, 0);
        uint8_t* flags = Field<uint8_t*>(*pool, 8);
        int size = Field<int32_t>(*pool, 0x10);
        for (void* c : copyped::Copies()) {
            ptrdiff_t i = ((uint8_t*)c - objects) / kPedSize;
            if (c == me || i < 0 || i >= size || objects + i * kPedSize != c || (flags[i] & 0x80)) continue;
            flags[i] |= 0x80;
            slots.push_back(&flags[i]);
        }
    }
    ~HiddenCopies() {
        for (uint8_t* f : slots) *f &= 0x7F;
    }
    HiddenCopies(const HiddenCopies&) = delete;
    HiddenCopies& operator=(const HiddenCopies&) = delete;
};
// A task that points at a copy (an enemy of the mission's who shoots at the partner) keeps its handle, and a hidden
// slot's is its number with the free bit: after the retry that very slot is free, its number the same, and CPools::GetPed,
// which tests nothing else (REA 0x4B1FCC), took the deleted ped for found (13.12.2026, found by reading, the retry does not
// make the pools anew). -1 goes into the save instead, the game's own "nobody".
bool g_savingTasks = false;
int (*o_getPedRef)(void*) = nullptr;
int H_getPedRef(void* ped) {
    int ref = o_getPedRef(ped);
    return g_savingTasks && (ref & 0x80) ? -1 : ref;
}
bool (*o_savePedTasks)() = nullptr;
bool H_savePedTasks() {
    HiddenCopies hidden;
    g_savingTasks = true;
    bool ok = o_savePedTasks();
    g_savingTasks = false;
    return ok;
}
bool (*o_savePedPool)() = nullptr;
bool H_savePedPool() {
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    static auto getPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    void* me = findPlayer ? findPlayer(-1) : nullptr;
    HiddenCopies hidden;
    std::vector<std::pair<void*, int16_t>> own;  // CEntity::m_nModelIndex before the save
    for (int h : getPed ? game::PoolHandles("_ZN6CPools11ms_pPedPoolE") : std::vector<int>{}) {
        void* p = getPed(h);
        int16_t was = p ? Field<int16_t>(p, 0x32) : 0;
        if (SavedPedModel(was) == was) continue;
        own.push_back({p, was});
        Field<int16_t>(p, 0x32) = p == me ? 0 : kStandIn;  // ours a CPlayerPed of model 0 whatever was saved
    }
    bool ok = o_savePedPool();
    if (!hidden.slots.empty()) LOGI("A save: %d copies of the other players left out of its people", (int)hidden.slots.size());
    for (auto& [p, was] : own) {
        Field<int16_t>(p, 0x32) = was;
        LOGI("A save: %s in an own skin (model %d) saved as %s", p == me ? "our player" : "a ped", was,
             p == me ? "CJ" : "male01");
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
    // A model with no place in the game's archives (CStreamingInfo's size +0xC is 0: no entry of the IMGs has size 0)
    // and not in memory (+0x10) could only be read from a place never set: CStreaming::RequestModelStream (REA 0x3B2734)
    // takes a model's position and size only when its size is not 0, and the stream thread read with whatever its
    // registers held (03.12 and 05.12.2026: the PED.IFP block, which the game loads itself at its start, asked for by the
    // emotes' window; a garbage archive or a read past the streaming buffer). A TXD this build takes from its texture
    // database at once (RequestModel marks 20000-24999 loaded), so those go on as they are.
    static auto* streaming = (uint8_t*)game::Addr("_ZN10CStreaming16ms_aInfoForModelE");
    if (streaming && (model < 20000 || model >= 25000)) {
        const uint8_t* info = streaming + (size_t)model * 0x14;
        if (info[0x10] == 0 && Field<uint32_t>(info, 0xC) == 0) {
            static int told = 0;
            if (told++ < 5) {
                Dl_info at{};
                void* caller = __builtin_return_address(0);
                bool known = dladdr(caller, &at) && at.dli_fname;
                LOGW("Model %d asked for has no place in the game's archives: left out (asked from %s +0x%lx)", model,
                     known ? at.dli_fname : "?", known ? (unsigned long)((uintptr_t)caller - (uintptr_t)at.dli_fbase) : 0ul);
            }
            return;
        }
    }
    o_requestModel(model, flags);
}

// A skin worn instead of CJ (features/skins, an own one from 19999 down or a ped's): CClothes::RebuildPlayer builds CJ's
// clothes into the player's own model (ConstructPedModel of its model index), and every cutscene's loading rebuilds the
// player first (CCutsceneMgr::LoadCutsceneData: RebuildPlayerIfNeeded). The skin's model came out as CJ's clothes on the
// skin's bones, whose bind pose is another: the cutscene's CJ lay in the air with his arms wound round him (23.11; the PC's
// HookConstructPedModel). CJ's clothes go into his model alone; the cutscene's CJ (CSPLAY, cutscene: true) as before.
// A build left out here still counts as made: CClothes::RebuildPlayer writes the look into CClothes::PlayerClothes
// (0xC0C0C8) after the call, and CClothesBuilder::CreateSkinnedClump builds nothing for a look equal to the old one (null:
// fat 0x70, muscle 0x74, the 10 models and 18 textures all the same), so the next build of model 0 kept its clump as it
// was. In a game begun in a skin the prologue's build was left out, and after "CJ again" the player was model 0 with no
// clothes, invisible (11.12 on the PC; the same code here by REA). That next build goes whole, as with no old look.
void (*o_constructPedModel)(uint32_t, void*, const void*, bool) = nullptr;
bool g_cjLeftOut = false;
void H_constructPedModel(uint32_t model, void* clothes, const void* old, bool cutscene) {
    if (!cutscene && model != 0) {
        static int told = 0;
        if (told++ < 3) LOGI("CJ's clothes not built into model %u: a skin is worn", model);
        g_cjLeftOut = true;
        return;
    }
    if (!cutscene && g_cjLeftOut) {
        g_cjLeftOut = false;
        LOGI("CJ's clothes built whole: a build of them was left out while a skin was worn");
        old = nullptr;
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

// Pools too small for two players' streets, made anew with more places right after the game made them empty
// (CPools::Initialise; CGame::Init1 calls it through the PLT). A full one gives null from its operator new, and this build
// writes into it with no test:
// - col models, 10150 as on the PC: the map takes nearly all of them for good and every vehicle and ped model in memory one
//   more (the PC partner's crash of 05.11, CPedModelInfo::CreateHitColModelSkinned);
// - entry nodes, one for each map sector a ped, a vehicle or an object stands in: CPhysical::Add (0x4A0B14) crashed a phone
//   host as the population made a lamp post real (12.12.2026), with the others' cars and people in its 500 as well;
// - tasks and events, used up by the same people's number (no crash seen).
// CPool here: its objects 0, flags 8, size 0x10, first free 0x14 (-1), owns its arrays 0x18; a free place's flag 0x80
// (CPools::Initialise's loops). Byte arrays: the game's new[] and delete[] of them are malloc and free (no cookie for a
// trivial type), and the pool frees its arrays with delete[] on a shutdown.
struct PoolSize {
    const char *pool, *name;
    int was, now, itemSize;
};
constexpr PoolSize kPools[] = {
    {"_ZN6CPools16ms_pColModelPoolE", "col models", 10150, 20000, 0x38},
    {"_ZN6CPools21ms_pEntryInfoNodePoolE", "entry nodes", 500, 2000, 0x28},
    {"_ZN6CPools12ms_pTaskPoolE", "tasks", 500, 1500, 0xA8},
    {"_ZN6CPools13ms_pEventPoolE", "events", 200, 600, 0x58},
};
void (*o_poolsInit)() = nullptr;
void H_poolsInit() {
    o_poolsInit();
    for (const PoolSize& s : kPools) {
        auto** pool = (uint8_t**)game::Addr(s.pool);
        uint8_t* p = pool ? *pool : nullptr;
        if (!p || Field<int32_t>(p, 0x10) != s.was) {
            LOGW("Pool of %s left as it is (%s)", s.name, p ? "another size" : "not found");
            continue;
        }
        auto* objects = (uint8_t*)malloc((size_t)s.now * s.itemSize);
        auto* flags = (uint8_t*)malloc(s.now);
        if (!objects || !flags) {
            free(objects), free(flags);
            continue;
        }
        memset(flags, 0x80, s.now);
        free(Field<void*>(p, 0x00));
        free(Field<void*>(p, 0x08));
        Field<uint8_t*>(p, 0x00) = objects;
        Field<uint8_t*>(p, 0x08) = flags;
        Field<int32_t>(p, 0x10) = s.now;
        Field<int32_t>(p, 0x14) = -1;
        LOGI("Pool of %s: %d places", s.name, s.now);
    }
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
// PC's: both players of a session lost the story after a host swap). Lowered when ten seconds after the load no mission
// script holds it (the PC's HealInheritedFlag, which gives it a minute: that was a minute of a phone host's story not
// starting, 12.12.2026), in a game of one's own too: such a save is broken there as well. Of mainv1.scm's threads that
// a load brings back only PSAVE1 raises it with no mission, for that one second; the gyms' and shops' scripts do not come
// back with a save.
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
std::vector<void*> g_noModelPeds;  // made as male01 by the last load: their saved model is none this game has
std::vector<void*> g_playerRecords;  // made by the load running of a PLAYER2 record: CPlayerPed::Save wrote it (a copy)
bool g_loadingPeds = false;

int ModelOf(const void* e) { return Field<int16_t>(e, 0x32); }  // CEntity::m_nModelIndex

bool (*o_loadPedPool)() = nullptr;
bool H_loadPedPool() {
    g_noModelPeds.clear();
    g_playerRecords.clear();
    g_loadingPeds = true;
    bool ok = o_loadPedPool();
    g_loadingPeds = false;
    g_playerRecords.clear();
    return ok;
}
// CPed::Load, the load's call through the vtable of CCivilianPed (its slot +0xD0 is CPed's): a copy's record of a save
// made before the copies stayed out has CPlayerPed's block after CPed's part, read past here as CPlayerPed::Load reads it
bool (*o_pedLoad)(void*) = nullptr;
bool H_pedLoad(void* ped) {
    bool ok = o_pedLoad(ped);
    auto it = std::find(g_playerRecords.begin(), g_playerRecords.end(), ped);
    if (it == g_playerRecords.end()) return ok;
    g_playerRecords.erase(it);
    static auto read = game::Fn<bool (*)(void*, int)>("_ZN19CGenericGameStorage23_LoadDataFromWorkBufferEPvi");
    int32_t size = 0;
    uint8_t block[0x88];
    if (read) read(&size, 4);
    if (read && size == (int32_t)sizeof block) read(block, size);
    if (size == (int32_t)sizeof block) LOGW("A loaded save had a copy of another player: its player's block read past");
    else LOGE("A loaded save's ped of type PLAYER2 had no player's block (%d): the people after it may be wrong", size);
    return ok;
}
void (*o_civilianPed)(void*, int, uint32_t) = nullptr;
void H_civilianPed(void* ped, int type, uint32_t model) {
    static auto* const* infos = (void* const*)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    static auto request = game::Fn<void (*)(int, int)>("_ZN10CStreaming12RequestModelEii");
    static auto loadAll = game::Fn<void (*)(bool)>("_ZN10CStreaming22LoadAllRequestedModelsEb");
    if (g_loadingPeds && type == 1) g_playerRecords.push_back(ped);  // PED_TYPE_PLAYER2: only the copies have it here
    if (g_loadingPeds && infos && request && loadAll && (model >= 20000 || !infos[model])) {
        LOGW("A loaded save had a ped (type %d) of model %u, which this game has not: made as male01, taken out after",
             type, model);
        request(kStandIn, 0x10);  // as LoadPedPool asks for a saved ped's model before making it
        loadAll(true);
        g_noModelPeds.push_back(ped);
        model = kStandIn;
    }
    o_civilianPed(ped, type, model);
}
// The tasks of a save name peds by their handles: their own (CPools::LoadPedTasks) and their targets (some thirty kinds of
// task in CTask::CreateTask), a copy of another player among them, who is in no save. A handle with no ped gets a male01
// made for the load of the tasks alone: what the save has for it is read into it (the saves of 06.12-12.12.2026 have the
// copies' own tasks, of no known length), and a task aimed at it finds its target deleted right after, as in any play.
bool g_loadingTasks = false;
void* g_taskStandIn = nullptr;
void* (*o_getPed)(int) = nullptr;
void* H_getPed(int handle) {
    // a handle with the free bit: a copy hidden as its save was made (H_savePedTasks, the saves of 13.12.2026)
    void* found = g_loadingTasks && handle >= 0 && (handle & 0x80) ? nullptr : o_getPed(handle);
    if (found || !g_loadingTasks || handle < 0) return found;
    static auto request = game::Fn<void (*)(int, int)>("_ZN10CStreaming12RequestModelEii");
    static auto loadAll = game::Fn<void (*)(bool)>("_ZN10CStreaming22LoadAllRequestedModelsEb");
    static auto place = game::Fn<void* (*)(size_t)>("_ZN4CPednwEm");
    if (!g_taskStandIn && request && loadAll && place && o_civilianPed) {
        request(kStandIn, 0x10);  // as H_civilianPed
        loadAll(true);
        if (void* p = place(kPedSize)) {
            o_civilianPed(p, 4, kStandIn);  // PED_TYPE_CIVMALE
            Field<uint8_t>(p, 0x548) = 2;   // a mission's: LoadPedTasks reads the tasks of no other
            g_taskStandIn = p;
        }
    }
    return g_taskStandIn;
}
bool (*o_loadPedTasks)() = nullptr;
bool H_loadPedTasks() {
    static auto destroy = game::Fn<void (*)(void*)>("_ZN12CCivilianPedD0Ev");
    g_loadingTasks = true;
    bool ok = o_loadPedTasks();
    g_loadingTasks = false;
    if (void* p = std::exchange(g_taskStandIn, nullptr)) {
        LOGW("A loaded save's tasks named a ped it has not (a copy of another player): a stand-in took them and is gone");
        if (destroy) destroy(p);
    }
    return ok;
}
// The end of the cars' part of a save (REA 0x56669C, 0x566DA8) is the player's car, the kind of entity the camera follows
// (CEntity::m_nType) with its handle for a car or a person, and the gravity gun's car. With no target at that moment
// (TheCamera's m_pTargetEntity 0x938 is a reference: the car deleted, no frame of the camera since) CPools::SaveVehiclePool
// leaves the kind out and LoadVehiclePool reads it anyway: from there on the load is four bytes off, takes the first
// object's handle for the number of objects, 257, and falls in CObject's constructor on a model out of the garages' part
// (20.12.2026: a partner whose own resume save was such could not join anybody, four falls of the same numbers). The player
// is the target for the time of the save, as CCamera::CamControl takes them itself; a save made so before is read right:
// what stands where the kind should be is the gravity gun's field.
constexpr uintptr_t kTargetKindRead = 0x4E4;  // the return address of that read in LoadVehiclePool
constexpr uint32_t kEntityKinds = 8;          // m_nType has 3 bits
bool (*o_saveVehiclePool)() = nullptr;
bool H_saveVehiclePool() {
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    static auto* camera = (uint8_t*)game::Addr("TheCamera");
    void* me = findPlayer ? findPlayer(-1) : nullptr;
    void** target = camera ? (void**)(camera + 0x938) : nullptr;
    bool lent = target && !*target && me;
    if (lent) *target = me;
    bool ok = o_saveVehiclePool();
    if (lent) {
        *target = nullptr;
        LOGW("A save while the camera followed nothing: written as following our player (it could not have been loaded)");
    }
    return ok;
}
bool (*o_loadData)(void*, int) = nullptr;
bool H_loadData(void* data, int size) {
    static const uintptr_t kindRead = (uintptr_t)game::Addr("_ZN6CPools15LoadVehiclePoolEv") + kTargetKindRead;
    static bool held = false;  // the four bytes read as the kind: the next field's
    static uint32_t bytes = 0;
    if (held && size == 4) {
        held = false;
        memcpy(data, &bytes, 4);
        return true;
    }
    held = false;
    bool ok = o_loadData(data, size);
    if (ok && size == 4 && (uintptr_t)__builtin_return_address(0) == kindRead) {
        memcpy(&bytes, data, 4);
        if (bytes >= kEntityKinds) {
            held = true;
            memset(data, 0, 4);
            LOGW("The save was made while the camera followed nothing: read past the place it left out");
        }
    }
    return ok;
}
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
    auto drop = [&](void* p, int handle) {
        if (copyped::RemoveStray(p)) ++players;
        else if (Field<int32_t>(p, 0x720) > 1) game::Cmd(0x009B).I(handle).Run(), ++people;  // DELETE_CHAR: not a player
    };
    for (const SavedCopy& c : g_dropAfterLoad) {  // the people first: a car's deletion leaves its riders standing
        void* p = c.kind == 'P' ? getPed(c.handle) : nullptr;
        if (!p || p == me || ModelOf(p) != SavedPedModel(c.model) || peds::NetIdOf(p)) continue;
        drop(p, c.handle);
    }
    std::vector<int> live = g_noModelPeds.empty() ? std::vector<int>{} : game::PoolHandles("_ZN6CPools11ms_pPedPoolE");
    for (void* p : g_noModelPeds)  // still in a live slot, not dropped above
        for (int h : live)
            if (getPed(h) == p) {
                if (p != me && ModelOf(p) == kStandIn && !peds::NetIdOf(p)) drop(p, h);
                break;
            }
    g_noModelPeds.clear();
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
    else g_noModelPeds.clear();  // a world that did not come: nothing of it to take out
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

// A PC texture of DXT1 with alpha on a GPU without DXT: the game's block decoder gave a block of four colours its 565
// numbers as 5551 pixels (shared/game/DxtBlock.h, 06.12.2026: the packs' skins with such a texture were noise on a phone
// with a PowerVR GPU). It runs on the render thread (RQ_Command_rqTextureMip), from
// dxtSwizzler_CreateUncompressedTexture16 through its slot; the other outputs (565 of DXT1, 4444 of DXT3 and DXT5) stay
// the game's.
void (*o_decodeBlock)(const uint8_t*, uint16_t*, uint32_t, bool, uint32_t) = nullptr;
void H_decodeBlock(const uint8_t* block, uint16_t* out, uint32_t pitch, bool dxt1, uint32_t type) {
    if (type == game::dxt::kRgba5551) return game::dxt::DecodeDxt1Alpha(block, out, pitch, dxt1);
    o_decodeBlock(block, out, pitch, dxt1, type);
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

// The game never gives a deleted texture's GL name back: ES2Texture's destructor puts the name into es2TexPool by the bytes
// of its first level, and RQ_Command_rqInitTexture hands it to the next texture of that size (up to half as large again),
// whatever the format and the mip levels of either (REA 0x794AA4, 0x793850). So a 64x64 picture of 32 bits without mip
// levels becomes a 256x256 PVRTC one with them, 16384 bytes both. PowerVR's driver puts the small levels of the new one
// (4096 bytes and less) straight into the memory laid out for the old one, finds the format changed at the next draw, reads
// them back by the old format and runs out of the buffer: twelve crashes of 05.12-12.12.2026 on four makes of phones, all
// in glDrawElements with the same numbers in the registers, "level 1, 128 wide, a row of 16" (the driver's
// UnloadInconsistentTexture, ReadBackTextureData and IMGUnTwiddleTexture, read in a firmware of the same build). More of
// them in a session: the other players' clothes and skins are such pictures, made and deleted as they come and go. The
// pool's limit is what ES2InitTextures sets, and nothing else there: with none every name goes back with glDeleteTextures
// and every texture is new to the driver.
void H_initTextures() {}

}  // namespace

// The game's sound goes out by OpenAL Soft (libopenal.so, 1.22.2), which gives a device up for good once the phone's sound
// service refuses it a buffer (handleDisconnect: the output taken away, the service restarted): silence until the game
// starts anew (19.12, a player's "the audio cuts off at random times"; no log of it). alcResetDeviceSOFT takes a lost
// device up again; the sounds that were playing are over, the next ones are heard.
static void KeepSound() {
    static uint64_t next = 0;
    if (NowMs() < next) return;
    next = NowMs() + 2000;
    static void* al = dlopen("libopenal.so", RTLD_NOW | RTLD_NOLOAD);
    static auto context = al ? (void* (*)())dlsym(al, "alcGetCurrentContext") : nullptr;
    static auto deviceOf = al ? (void* (*)(void*))dlsym(al, "alcGetContextsDevice") : nullptr;
    static auto get = al ? (void (*)(void*, int, int, int*))dlsym(al, "alcGetIntegerv") : nullptr;
    static auto reset = al ? (char (*)(void*, const int*))dlsym(al, "alcResetDeviceSOFT") : nullptr;
    if (!context || !deviceOf || !get || !reset) return;
    void* ctx = context();
    void* device = ctx ? deviceOf(ctx) : nullptr;
    int connected = 1;
    if (device) get(device, 0x313, 1, &connected);  // ALC_CONNECTED
    // The device's clock goes by what the phone's service has taken. One that stands with the device not lost is another
    // fall silent (20.12, all sound gone after a call, no trace in the log): told, not touched, as the output's own thread
    // then waits for the service and the reset for that thread.
    static auto get64 = (void (*)(void*, int, int, int64_t*))dlsym(al, "alcGetInteger64vSOFT");
    static int64_t clock = -1;
    static int still = 0;
    int64_t now = 0;
    if (device && connected && get64) {
        get64(device, 0x1600, 1, &now);  // ALC_DEVICE_CLOCK_SOFT
        still = now == clock ? still + 1 : 0;
        clock = now;
        if (still == 3) LOGW("Sound: the phone has not taken the game's sound for six seconds, the output is not lost");
    }
    if (connected) return;
    bool back = reset(device, nullptr) != 0;
    static int told = 0;
    if (told++ < 20) LOGW("Sound: the game's output was lost, %s", back ? "taken up again" : "not back yet");
}

void Update() {
    BindIdleWait();
    UpdateScreenRate();
    KeepSound();
    RunUnderMenu();
    if (!g_dropAfterLoad.empty() || !g_noModelPeds.empty()) DropLoadedCopies();
    if (!g_inheritedFlagMs) return;
    int32_t* flag = MissionFlag();
    if (!flag || *flag != 1 || MissionScriptRuns()) {
        g_inheritedFlagMs = 0;  // its holder let it go, or a mission runs
    } else if (NowMs() - g_inheritedFlagMs > 10000) {
        *flag = 0;
        g_inheritedFlagMs = 0;
        LOGW("The loaded world kept the mission flag up with no script holding it: lowered");
    }
}

namespace {

// The screen that moves the touch buttons (Settings, Controls; CAdjustableHUD). "Save" and "Cancel" both end it inside its
// own Update (REA 0x3544B0): its destructor writes Adjustable.cfg, the object is freed, and then, unless the key 0 is
// down, the old places of the buttons are written back into it: 300 bytes into memory that is somebody else's by then.
// With the screen gone that question is answered "down". And the file is written without a look at whether it was opened
// (OS_FileWrite reads a null's +8): one the game may not write (copied into the folder by a file manager) ended the game
// there. 19.12, a tablet's game fell at "Save", with no log to tell which of the two it was.
bool g_inLayout = false;
void (*o_layoutUpdate)(void*) = nullptr;
void H_layoutUpdate(void* hud) {
    g_inLayout = true;
    o_layoutUpdate(hud);
    g_inLayout = false;
}
int (*o_keyState)(int) = nullptr;
int H_keyState(int key) {
    static auto** instance = (void**)game::Addr("_ZN14CAdjustableHUD11m_pInstanceE");
    return g_inLayout && instance && !*instance ? 1 : o_keyState(key);
}
void (*o_layoutSave)(void*) = nullptr;
void H_layoutSave(void* hud) {
    static auto setFolder = game::Fn<void (*)()>("_ZN8CFileMgr17SetDirMyDocumentsEv");
    static auto setDir = game::Fn<int (*)(const char*)>("_ZN8CFileMgr6SetDirEPKc");
    static auto open = game::Fn<uintptr_t (*)(const char*)>("_ZN8CFileMgr18OpenFileForWritingEPKc");
    static auto close = game::Fn<int (*)(uintptr_t)>("_ZN8CFileMgr9CloseFileEy");
    static auto remove = game::Fn<int (*)(int, const char*)>("_Z13OS_FileDelete14OSFileDataAreaPKc");
    constexpr const char* kFile = "Adjustable.cfg";
    if (setFolder && setDir && open && close && remove) {
        setFolder();
        uintptr_t file = open(kFile);
        if (!file) remove(1, kFile), file = open(kFile);  // 1: the player's files; the folder is ours whoever made the file
        if (file) close(file);
        setDir("");
        if (!file) {
            LOGW("The touch buttons' places are not saved: %s cannot be written", kFile);
            return;
        }
    }
    o_layoutSave(hud);
}

}  // namespace

void Install() {
    {
        char egl[PROP_VALUE_MAX] = {};
        __system_property_get("ro.hardware.egl", egl);  // the GLES driver's name: adreno, mali, powervr, samsung
        void* unused = nullptr;
        bool off = game::Hook("_Z15ES2InitTexturesv", (void*)H_initTextures, &unused);
        if (auto* pool = (uint8_t*)game::Addr("es2TexPool")) Field<int32_t>(pool, 0x18) = 0;  // set already when the mod came late
        LOGI("Graphics: the GPU's driver \"%s\"; deleted textures' names %s", egl,
             off ? "go back to it" : "are used again, as the game does");
    }
    game::Hook("_ZN30CTaskSimpleCarSetPedInAsDriver10ProcessPedEP4CPed", (void*)H_setInDriver, (void**)&o_setInDriver);
    game::Hook("_ZN33CTaskSimpleCarSetPedInAsPassenger10ProcessPedEP4CPed", (void*)H_setInPassenger, (void**)&o_setInPassenger);
    game::Hook("_ZN23CTaskSimpleCarSetPedOut10ProcessPedEP4CPed", (void*)H_setOut, (void**)&o_setOut);
    game::Hook("_ZN5CBike14FixHandsToBarsEP4CPed", (void*)H_fixHands, (void**)&o_fixHands);
    game::Hook("_ZN17CVehicleAnimGroup22ComputeAnimDoorOffsetsEi", (void*)H_doorOffsets, (void**)&o_doorOffsets);
    game::Hook("_ZN4CPed4LoadEv", (void*)H_pedLoad, (void**)&o_pedLoad);
    game::Hook("_ZN19CAnimBlendClumpData12ForAllFramesEPFvP18AnimBlendFrameDataPvES2_", (void*)H_forAllFrames,
               (void**)&o_forAllFrames);
    game::Hook("_ZN17CScriptsForBrains27StartNewStreamedScriptBrainEhP7CEntityh", (void*)H_brainStart, (void**)&o_brainStart);
    game::Hook("_ZN6CPools11SavePedPoolEv", (void*)H_savePedPool, (void**)&o_savePedPool);
    game::Hook("_ZN6CPools11LoadPedPoolEv", (void*)H_loadPedPool, (void**)&o_loadPedPool);
    game::Hook("_ZN6CPools15SaveVehiclePoolEv", (void*)H_saveVehiclePool, (void**)&o_saveVehiclePool);
    game::Hook("_ZN19CGenericGameStorage23_LoadDataFromWorkBufferEPvi", (void*)H_loadData, (void**)&o_loadData);
    game::Hook("_ZN6CPools12SavePedTasksEv", (void*)H_savePedTasks, (void**)&o_savePedTasks);
    game::Hook("_ZN6CPools9GetPedRefEP4CPed", (void*)H_getPedRef, (void**)&o_getPedRef);
    if (game::Hook("_ZN6CPools6GetPedEi", (void*)H_getPed, (void**)&o_getPed))
        game::Hook("_ZN6CPools12LoadPedTasksEv", (void*)H_loadPedTasks, (void**)&o_loadPedTasks);
    game::Hook("_ZN12CCivilianPedC1E8ePedTypej", (void*)H_civilianPed, (void**)&o_civilianPed);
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
    game::Hook("_Z31dxtSwizzler_DecodeDXTColorBlockPKhPtjbj", (void*)H_decodeBlock, (void**)&o_decodeBlock);
    if (game::Hook("_ZN14CAdjustableHUD6UpdateEv", (void*)H_layoutUpdate, (void**)&o_layoutUpdate))
        game::Hook("_Z17LIB_KeyboardState13OSKeyboardKey", (void*)H_keyState, (void**)&o_keyState);
    game::Hook("_ZN14CAdjustableHUD10SaveToDiskEv", (void*)H_layoutSave, (void**)&o_layoutSave);
    if (!InstallFrameLimit()) LOGW("The game's frame limit or its screen's swap was not found");
    InstallScriptGuards();
}

}  // namespace coop::patches

#include "features/anims/Anims.h"
#include "features/anims/Packs.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <strings.h>
#include <utility>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/Dialogs.h"

namespace coop::anims {

bool (*busyElsewhere)() = nullptr;
bool (*atOthersTable)() = nullptr;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

enum : uint8_t { OP_PLAY = 1, OP_STOP_IDLE = 2, OP_ACTIVITY = 3, OP_ACTIVITY_END = 4 };
// CAnimBlendAssociation's flags (the PC's anim::F_*)
constexpr uint16_t F_LOOPED = 0x2, F_AUTO_REMOVE = 0x4, F_PARTIAL_ANIM = 0x10, F_BLOCK_REFERENCED = 0x4000, F_INDESTRUCTIBLE = 0x8000;
// the mobile build's layout (CAnimBlendAssociation::SetCurrentTime, CAnimManager::GetAnimation, RemoveAnimBlock): an
// association's hierarchy 0x28, blend delta 0x34, speed 0x3C, flags 0x46; a hierarchy's key 0 and length 0x18 (0x28
// each); a block 0x20 bytes, its name at 0, loaded 0x10, its first animation 0x14 and their number 0x18; an entity's
// clump (m_pRwObject) at 0x20. An IFP is model 25575 + its block in CStreaming, as on the PC.
constexpr int kAssocHierarchy = 0x28, kAssocDelta = 0x34, kAssocSpeed = 0x3C, kAssocFlags = 0x46;
constexpr int kHierTotal = 0x18, kBlockSize = 0x20, kBlockLoaded = 0x10, kClump = 0x20, kIfpBase = 25575;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
void* (*GetPad)(int) = nullptr;
int16_t (*WalkLR)(void*) = nullptr;
int16_t (*WalkUD)(void*) = nullptr;
int (*BlockIndex)(const char*) = nullptr;
void* (*GetAnimation)(uint32_t, const void*) = nullptr;
void* (*BlendHierarchy)(void*, void*, int, float) = nullptr;
void* (*BlendById)(void*, int, int, float) = nullptr;
void (*SetCurrentTime)(void*, float) = nullptr;
void* (*FirstAssoc)(void*) = nullptr;
void* (*NextAssoc)(void*) = nullptr;
uint32_t (*UppercaseKey)(const char*) = nullptr;
uint8_t* g_blocks = nullptr;      // CAnimManager::ms_aAnimBlocks
int32_t* g_numBlocks = nullptr;   // CAnimManager::ms_numAnimBlocks
bool* g_cutscene = nullptr;       // CCutsceneMgr::ms_running
// the thing in the hand of an emote: CModelInfo::GetModelInfo by name, CTask::operator new, CTaskSimpleHoldEntity's
// constructors (without an animation, with one by its names), CTaskManager::SetTaskSecondary, CStreaming::RequestModel
void* (*ModelInfoByName)(const char*, int*) = nullptr;
void* (*TaskNew)(size_t) = nullptr;
void (*HoldNoAnim)(void*, void*, const CVector*, uint8_t, uint8_t, int, int, bool) = nullptr;
void (*HoldWithAnim)(void*, void*, const CVector*, uint8_t, uint8_t, const char*, const char*, int) = nullptr;
void (*SetTaskSecondary)(void*, void*, int) = nullptr;
void (*RequestModel)(int, int) = nullptr;
void* (*GetObject)(int) = nullptr;

uint8_t* Block(int i) { return g_blocks + i * kBlockSize; }

// the block's name as a key (the PC's anim::BlockKey): FNV-1a of its lower case letters, never 0
uint32_t BlockKey(const char* name) {
    uint32_t k = 2166136261u;
    for (int i = 0; i < 16 && name[i]; ++i) k = (k ^ (uint8_t)tolower((uint8_t)name[i])) * 16777619u;
    return k ? k : 1;
}

int BlockByKey(uint32_t key) {
    for (int b = 0; g_blocks && g_numBlocks && b < *g_numBlocks; ++b)
        if (BlockKey((const char*)Block(b)) == key) return b;
    return -1;
}

// the animation of that block and key; null while its IFP is being loaded (asked for here) or when it has none such
void* Find(int block, uint32_t key) {
    if (block < 0 || !g_numBlocks || block >= *g_numBlocks) return nullptr;
    if (!Block(block)[kBlockLoaded]) {
        if (!game::anim::Own(block)) game::ModelReady(kIfpBase + block);  // a pack of ours is never asked of CStreaming
        return nullptr;
    }
    return GetAnimation(key, Block(block));
}

void* Clump(void* ped) { return ped ? Field<void*>(ped, kClump) : nullptr; }

// a block's animations in memory: one the game has loaded is ready as it is, the game's IFP asked of CStreaming, a pack
// of ours (Packs.cpp) loaded with the mod and never asked for (it has no file in the game's IMG). PED.IFP the game loads
// itself at its start (CAnimManager::LoadAnimFiles), it has no place in an IMG and CStreaming never marks it loaded: asked
// for, it was read from a place never set and the stream thread crashed (03.12.2026 the chair's sitting, 05.12 the
// middle finger and the drunk walk; app/patches, H_requestModel). The PC's NeedBlock tests the block first too.
bool BlockReady(int b) {
    if (Block(b)[kBlockLoaded]) return true;
    if (game::anim::Own(b)) return false;
    return game::ModelReady(kIfpBase + b);
}

void FadeOut(void* clump, void* hierarchy) {
    for (void* a = FirstAssoc(clump); a; a = NextAssoc(a))
        if (Field<void*>(a, kAssocHierarchy) == hierarchy && Field<float>(a, kAssocDelta) >= 0.0f) {
            Field<float>(a, kAssocDelta) = -4.0f;
            Field<uint16_t>(a, kAssocFlags) |= F_AUTO_REMOVE;  // deleted once out
        }
}

// ---- the other players' activities on their copies
struct Wanted {
    int block = -1;
    uint32_t key = 0;
    uint16_t flags = 0;
    float time = 0, speed = 1;
    bool held = false, on = false;
    uint64_t recvMs = 0;
    uint32_t seq = 0, appliedSeq = 0;
    void* applied = nullptr;
    bool overWalk = false;  // laid over the copy's own walk (partial, not holding it: a door's push)
    bool alone = false;     // the copy's own stance is at no weight under it (KeepActivityAlone)
    bool ground = false;    // its owner's blow at one lying on the ground (GroundBlowOf)
    uint64_t groundMs = 0;  // when that one was last heard of
};
std::map<uint8_t, Wanted> g_remote;

// A blow at one lying on the ground comes as its owner's activity (CurrentActivity in both mods), and the copy struck by
// its owner's button as well: nobody lies at the copy's own feet here, so a punch began under the kick, or its own kick
// ran out of step with it (30.11.2026: "a torn animation, or mixed with a plain punch"). While that activity is on, and
// for 300 ms after it (the next kick's button comes before its activity), the copy's own blows are not asked for
// (CopyPed), and the one it began already goes out as the kick is laid on (ApplyRemote). Each melee group's fourth
// animation (CTaskSimpleFight's move 3): no other blow goes as an activity.
constexpr const char* kGroundBlows[] = {"FIGHTA_G", "FIGHTB_G", "FIGHTC_G", "FIGHTD_G", "BAT_4",
                                        "KNIFE_G",  "SWORD_4",  "DILDO_G",  "FLOWER_ATTACK", "CSAW_G"};
bool IsGroundBlow(uint32_t key) {
    for (const char* name : kGroundBlows)
        if (UppercaseKey && UppercaseKey(name) == key) return true;
    return false;
}

// ---- the animations of the game's own groups that go by number (the PC's IsReplicated, OP_PLAY): the idle variations
// (PLAYIDLES, CTaskSimplePlayerOnFoot::PlayIdleAnimations), the phone, a gun's reload (a copy's clip never runs dry), the
// flinches of a hit. The groups and their animations' numbers are the PC's (game::anim).
constexpr int kPlayIdles = 49;
constexpr uint16_t F_IDLE = 0x200;  // set by PlayIdleAnimations on its animations
bool IsHitAnim(int id) { return id >= 28 && id <= 40; }
bool IsFlinch(int g, int id) { return (g == 0 && IsHitAnim(id)) || (g >= 33 && g <= 45 && id >= 219 && id <= 221); }
bool IsReplicated(int g, int id) {
    if (g == 0) return (id >= 145 && id <= 147) || IsHitAnim(id);
    if ((g >= 11 && g <= 31) || (g >= 57 && g <= 59)) return id == 226 || id == 227;
    return IsFlinch(g, id) || g == kPlayIdles;
}
// CAnimManager::ms_aAnimAssocGroups: 0x20 each (its block 0, associations 8, their number 0x10, the first one's number
// 0x14: CAnimBlendAssocGroup::GetAnimation, CAnimManager::BlendAnimation)
uint8_t* const* g_groups = nullptr;
// the group's block in memory and its associations made (a gun's group comes with the gun in the copy's hand), the
// number one of its own; PLAYIDLES' block asked for (that idle left out, a later one plays: the PC's issue #43)
bool GroupHas(int group, int id) {
    if (!g_groups || !*g_groups || group < 0 || group >= 118) return false;
    uint8_t* g = *g_groups + group * 0x20;
    uint8_t* block = Field<uint8_t*>(g, 0x00);
    if (group == kPlayIdles && BlockIndex && (!block || !block[kBlockLoaded])) {
        if (int b = BlockIndex("playidles"); b >= 0) game::ModelReady(kIfpBase + b);
        return false;
    }
    int count = Field<int32_t>(g, 0x10), first = Field<int32_t>(g, 0x14);
    return block && block[kBlockLoaded] && Field<void*>(g, 0x08) && id >= first && id < first + count;
}

void HandlePlay(uint8_t from, uint8_t op, Reader& r) {
    int h = players::HandleOf(from);
    void* clump = Clump(h >= 0 ? GetPed(h) : nullptr);
    if (!clump || (g_cutscene && *g_cutscene)) return;  // in a cutscene each game animates the partner itself
    if (op == OP_STOP_IDLE) {
        for (void* a = game::anim::First(clump); a; a = game::anim::Next(a))
            if ((game::anim::Flags(a) & F_IDLE) && IsReplicated(game::anim::Group(a), game::anim::Id(a))) {
                game::anim::Delta(a) = -8.0f;
                game::anim::Flags(a) |= F_AUTO_REMOVE;  // deleted once out
            }
        return;
    }
    int group = r.I16(), id = r.I16();
    float delta = r.F32();
    if (!r.Ok() || !IsReplicated(group, id) || !std::isfinite(delta)) return;
    auto w = g_remote.find(from);
    if (IsFlinch(group, id) && w != g_remote.end() && w->second.on) return;  // in its activity (down): that shows it
    if (group != 0 && !GroupHas(group, id)) return;  // not in hand here (yet)
    if (void* a = BlendById(clump, group, id, std::clamp(delta, 1.0f, 50.0f))) game::anim::Flags(a) |= F_IDLE;
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    if (op == OP_PLAY || op == OP_STOP_IDLE) return HandlePlay(from, op, r);
    if (op != OP_ACTIVITY && op != OP_ACTIVITY_END) return;
    Wanted& w = g_remote[from];
    w.on = false;
    if (op == OP_ACTIVITY) {
        uint32_t block = r.U32();
        w.key = r.U32();
        w.flags = r.U16();
        w.time = r.F32();
        w.held = r.U8() != 0;
        w.speed = r.F32();
        w.block = BlockByKey(block);
        // an IFP this game has not (a player's own file): the copy stands as it is
        w.on = r.Ok() && w.block >= 0 && w.speed >= 0.0f && w.speed <= 10.0f && std::isfinite(w.time);
    }
    bool ground = w.on && IsGroundBlow(w.key);
    if (ground || w.ground) w.groundMs = NowMs();
    w.ground = ground;
    w.recvMs = NowMs();
    ++w.seq;
}

// A clothes shop's changing room door (props2.ide CJ_SUBURB_DOOR_2, CJ_GAP_DOOR_, CJ_PRO_DOOR_01, CJ_BINCO_DOOR,
// CJ_Victim_DOOR, CJ_DS_DOOR): each game's clothes.scm swings its own for its own player only, and the other player's copy
// walked into the booth through a shut door (the PC's 28.10). The copy's walk in or out swings the one here, as the
// script pairs them: CLO_In and CLO_Pose_Out with CLO_Pose_Out_O, CLO_Out and CLO_Pose_In with CLO_Pose_In_O.
constexpr int kBoothDoors[] = {2873, 2875, 2876, 2877, 2878, 2879};
void SwingBoothDoor(void* copy, int block, void* h, float t) {
    const char* name = game::anim::BlockName(block);
    if (!name || strcasecmp(name, "CLOTHES") || !UppercaseKey) return;
    auto is = [&](const char* n) { return h == GetAnimation(UppercaseKey(n), Block(block)); };
    const char* swingName = is("CLO_IN") || is("CLO_POSE_OUT") ? "CLO_POSE_OUT_O" : is("CLO_OUT") || is("CLO_POSE_IN") ? "CLO_POSE_IN_O" : nullptr;
    void* swing = swingName ? GetAnimation(UppercaseKey(swingName), Block(block)) : nullptr;
    if (!swing) return;
    static auto getObject = game::Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    auto* cm = Field<uint8_t*>(copy, 0x18);
    CVector at = cm ? *(CVector*)(cm + 0x30) : CVector{};
    for (int handle : game::PoolHandles("_ZN6CPools14ms_pObjectPoolE")) {
        void* o = getObject ? getObject(handle) : nullptr;
        int model = o ? Field<int16_t>(o, 0x32) : -1;
        if (std::find(std::begin(kBoothDoors), std::end(kBoothDoors), model) == std::end(kBoothDoors)) continue;
        auto* om = Field<uint8_t*>(o, 0x18);
        CVector p = om ? *(CVector*)(om + 0x30) : CVector{};
        if ((p.x - at.x) * (p.x - at.x) + (p.y - at.y) * (p.y - at.y) + (p.z - at.z) * (p.z - at.z) > 16.0f) continue;
        void* clump = Clump(o);
        if (!clump || !game::anim::ReadyClump(clump)) continue;
        // flags 0 as the script's: once, held shut on its last frame
        if (void* sa = game::anim::Blend(clump, swing, 0, 4.0f)) game::anim::SetTime(sa, std::min(t, game::anim::Total(swing)));
        LOGD("The other player's changing room door: %s", swingName);
        return;
    }
}

// Something of the clump's moves the legs, at some weight or on its way in: a body left with none stands in the bind pose
// (flat on its back, the legs straight). A stance at no weight is none (KeepActivityAlone leaves all but one so), and a full-body
// animation flagged partial is one (a fall, a script's dance).
bool HasBodyPose(void* clump) {
    for (void* a = game::anim::First(clump); a; a = game::anim::Next(a))
        if ((game::anim::Amount(a) > 0.0f || game::anim::Delta(a) > 0.0f) && game::anim::MovesLegs(game::anim::Hierarchy(a)))
            return true;
    return false;
}
bool Ducking(void* ped) { return (Field<uint8_t>(ped, 0x587) & 4) != 0; }  // CPed::bIsDucking
int WalkGroup(void* ped) { return Field<int32_t>(ped, 0x630); }             // CPed::m_nAnimGroup
void (*FlushImmediately)(void*, bool) = nullptr;                         // CPedIntelligence::FlushImmediately

// The other players' activities on their copies (the PC's ApplyActivities), once the IFP is in memory. A copy in a
// script person's place plays that one's (players::SetAvatar). Thrown off its bike or out of its car in its game: the fall
// plays at its place now, not after the wait for an exit animation. Its own fall in the air ends for a held activity. The
// same animation at a new pace keeps its blend (the gym bike's pace changes with every tap). Ended: its stance back (the
// walk set's idle, or the crouch), not after one laid over its walk (a door's push).
// A full-body activity of its owner's on the copy (it holds its owner: a script's animation, a machine's, a dance): its
// owner's TASK_PLAY_ANIM blends it partial (0x10) with its own move animations off. Here the copy's walk set's idle stays
// beside it at full weight, and this build draws the two mixed: a pack's dance of the PC's stood as the idle (24.11,
// both at 1.0). Blended whole instead, the idle faded out and the copy's on-foot task put it back at once (+4.0 within
// 0.4 s) over the dance. So the idle stays in the list at 1% (the rest at no weight) while the activity holds the copy,
// and its end blends it back (ApplyRemote).
// Only an activity that moves the legs: its owner's game calls it held whenever a task other than the plain on-foot one
// is its player's (its feet off the ground on a stair: the in-air task), and a crate's carry moves the arms and the
// spine alone. With the stance off under that one the copy lay flat in the bind pose and slid about like a statue
// (27.11, "Home Invasion"). The hold may also go with no end of the activity (the same animation, held no more): the
// stance comes back then as the activity's end gives it.
constexpr float kStanceUnder = 0.01f;  // the stance's weight under a held activity (the face's pose)
void KeepActivityAlone() {
    for (auto& [id, w] : g_remote) {
        int h = players::HandleOf(id);
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        void* clump = Clump(ped);
        bool alone = false;
        if (clump && w.on && w.held && w.applied && w.appliedSeq == w.seq && game::anim::MovesLegs(w.applied))
            for (void* a = game::anim::First(clump); a && !alone; a = game::anim::Next(a))
                alone = game::anim::Hierarchy(a) == w.applied && game::anim::Delta(a) >= 0.0f;
        if (alone) {
            // The stance stays under it at 1%: the bones the activity has no keys for (the face's in most of the packs'
            // and many of the game's) take its pose, and 1% of it is nothing to see on the body. At no weight they
            // had none: the jaw hung and the brows went askew on the copy (03.12.2026, a PC player's emote; the
            // PC's HoldWayfarerFace for the same at 1%).
            bool crouched = Ducking(ped);
            int group = crouched ? 0 : WalkGroup(ped), id = crouched ? 55 : 3;  // ANIM_ID_WEAPON_CROUCH, ANIM_ID_IDLE
            void* stance = nullptr;
            for (void* a = game::anim::First(clump); a && !stance; a = game::anim::Next(a))
                if (game::anim::Hierarchy(a) != w.applied && !(game::anim::Flags(a) & F_PARTIAL_ANIM) &&
                    game::anim::Group(a) == group && game::anim::Id(a) == id)
                    stance = a;
            for (void* a = game::anim::First(clump); a && !stance; a = game::anim::Next(a))
                if (game::anim::Hierarchy(a) != w.applied && !(game::anim::Flags(a) & F_PARTIAL_ANIM)) stance = a;
            for (void* a = game::anim::First(clump); a; a = game::anim::Next(a))
                if (game::anim::Hierarchy(a) != w.applied && !(game::anim::Flags(a) & F_PARTIAL_ANIM)) {
                    game::anim::Amount(a) = a == stance ? kStanceUnder : 0.0f;
                    game::anim::Delta(a) = 0.0f;
                    game::anim::Flags(a) &= (uint16_t)~F_AUTO_REMOVE;  // kept: a ped left with no animation crashes the game
                }
        } else if (w.alone && clump && !((Field<uint8_t>(ped, 0x585) & 1) && Field<void*>(ped, 0x708)) && !players::InAvatar(id) &&
                   !players::SceneHeld(id)) {
            bool crouched = Ducking(ped);
            BlendById(clump, crouched ? 0 : WalkGroup(ped), crouched ? 55 : 3, 4.0f);  // ANIM_ID_WEAPON_CROUCH, ANIM_ID_IDLE
        }
        w.alone = alone;
    }
}

void ApplyRemote() {
    for (auto& [id, w] : g_remote) {
        bool held = w.on && w.applied && w.speed < 0.01f;  // it stands at the time its owner's script gives it
        if (w.seq == w.appliedSeq && !held) continue;
        int h = players::HandleOf(id);
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        void* clump = Clump(ped);
        if (!clump || players::InAvatar(id) || players::SceneHeld(id)) continue;
        if (w.seq == w.appliedSeq) {  // on to the newest time, which comes 20 times a second
            for (void* a = game::anim::First(clump); a; a = game::anim::Next(a))
                if (game::anim::Hierarchy(a) == w.applied && game::anim::Delta(a) >= 0.0f)
                    if (float now = game::anim::Time(a), to = std::clamp(w.time, 0.0f, game::anim::Total(w.applied)); std::fabs(to - now) > 0.001f)
                        game::anim::SetTime(a, now + (to - now) * 0.4f);
            continue;
        }
        void* hier = nullptr;
        if (w.on && !(hier = Find(w.block, w.key))) continue;  // its IFP is being loaded
        if ((Field<uint8_t>(ped, 0x585) & 1) && Field<void*>(ped, 0x708)) {  // in a vehicle here
            // its script's over the seat's pose, not holding it (the host's CJ talks at the wheel), and its end
            bool over = hier ? !w.held && (w.flags & F_PARTIAL_ANIM) : w.applied && w.overWalk;
            if (!over && (!hier || !w.held || !players::ThrownOut(id))) continue;
        }
        static auto findTask = game::Fn<void* (*)(void*, int)>("_ZNK12CTaskManager20FindActiveTaskByTypeEi");
        if (hier && w.held && findTask && FlushImmediately) {
            void* intel = Field<void*>(ped, 0x538);  // CPed::m_pIntelligence, its tasks at +8
            if (intel && findTask((uint8_t*)intel + 8, 240)) FlushImmediately(intel, true);  // TASK_COMPLEX_IN_AIR_AND_LAND
        }
        if (hier && hier == w.applied) {
            void* kept = nullptr;
            for (void* a = FirstAssoc(clump); a; a = NextAssoc(a))
                if (Field<void*>(a, kAssocHierarchy) == hier && Field<float>(a, kAssocDelta) >= 0.0f) kept = a;
            float expected = w.time + (float)(NowMs() - w.recvMs) / 1000.0f * w.speed;
            if (kept && ((w.flags & F_LOOPED) || std::fabs(game::anim::Time(kept) - expected) < 0.5f)) {
                Field<float>(kept, kAssocSpeed) = w.speed;
                w.appliedSeq = w.seq;
                continue;
            }
        }
        if (w.applied) FadeOut(clump, w.applied);
        if (hier && w.ground) {  // the copy's own blow by the same button, begun before the kick came
            static auto fighting = game::Fn<void* (*)(void*)>("_ZNK16CPedIntelligence15GetTaskFightingEv");
            void* intel = Field<void*>(ped, 0x538);
            void* fight = fighting && intel ? fighting(intel) : nullptr;
            void* own = fight ? Field<void*>(fight, 0x28) : nullptr;  // CTaskSimpleFight's animation: the task ends it itself
            if (own && Field<void*>(own, kAssocHierarchy) != hier && Field<float>(own, kAssocDelta) >= 0.0f)
                Field<float>(own, kAssocDelta) = -8.0f;
        }
        if (hier) {
            void* a = BlendHierarchy(clump, hier, (int)(w.flags & ~(F_BLOCK_REFERENCED | F_INDESTRUCTIBLE)), 4.0f);
            float t = w.time + (float)(NowMs() - w.recvMs) / 1000.0f * w.speed, total = Field<float>(hier, kHierTotal);
            if (a) {
                Field<float>(a, kAssocSpeed) = w.speed;
                SetCurrentTime(a, (w.flags & F_LOOPED) && total > 0 ? std::fmod(t, total) : std::min(t, std::max(total, 0.0f)));
                SwingBoothDoor(ped, w.block, hier, t);
            }
            const char* blockName = game::anim::BlockName(w.block);
            LOGI("Player %d's activity animation %s/%08X on its copy (%s)", id, blockName ? blockName : "?", w.key,
                 a ? "blended" : "not blended");
        } else if (w.applied && !w.overWalk) {
            bool crouched = Ducking(ped);
            BlendById(clump, crouched ? 0 : WalkGroup(ped), crouched ? 55 : 3, 4.0f);  // ANIM_ID_WEAPON_CROUCH, ANIM_ID_IDLE
            LOGI("Player %d's activity animation ended", id);
        }
        w.applied = hier;
        w.overWalk = hier && (w.flags & F_PARTIAL_ANIM) && !w.held;
        w.appliedSeq = w.seq;
    }
}

// A copy whose last full-body animation went (or lost its data) stands in the bind pose: its walk set's idle comes back,
// once a second at most, and its animations go to the log once (the PC's KeepPoses)
std::map<uint8_t, uint64_t> g_poseFixMs;
void KeepPoses() {
    for (auto& [id, peer] : net::Net().Peers()) {
        if (id == net::Net().MyId()) continue;
        int h = players::HandleOf(id);
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        void* clump = Clump(ped);
        if (!clump || ((Field<uint8_t>(ped, 0x585) & 1) && Field<void*>(ped, 0x708)) || Field<float>(ped, 0x6AC) <= 0.0f ||
            HasBodyPose(clump) || players::InAvatar(id) || players::SceneHeld(id))
            continue;
        if (auto w = g_remote.find(id); w != g_remote.end() && w->second.alone) continue;  // its activity is fading in
        uint64_t& at = g_poseFixMs[id];
        if (NowMs() - at < 1000) continue;
        if (at == 0) LOGW("Player %d's copy had no body animation: its idle given back", id);
        at = NowMs();
        BlendById(clump, WalkGroup(ped), 3, 4.0f);  // ANIM_ID_IDLE
    }
}

// ours by number (the PC's SendIdle, SendHit): the one playing now (blending in or full) when it changes, each flinch once
int g_lastGroup = -1, g_lastId = -1;
void* g_lastHit = nullptr;
void SendPlay(uint8_t op, int group = 0, int id = 0) {
    Writer w(proto::G_PLAYER_ANIM);
    w.U8(op);
    if (op == OP_PLAY) w.I16((int16_t)group), w.I16((int16_t)id), w.F32(8.0f);
    net::Net().Send(proto::CH_RELIABLE, w);
}
void SendNumbered(void* me) {
    int group = -1, id = -1;
    void* hit = nullptr;
    for (void* a = game::anim::First(Clump(me)); a; a = game::anim::Next(a)) {
        int g = game::anim::Group(a), i = game::anim::Id(a);
        if (!IsReplicated(g, i) || game::anim::Delta(a) < 0.0f) continue;
        if (IsFlinch(g, i)) hit = hit ? hit : a;
        else if (id < 0) group = g, id = i;
    }
    if (hit && hit != g_lastHit) SendPlay(OP_PLAY, game::anim::Group(hit), game::anim::Id(hit));
    g_lastHit = hit;
    if (group == g_lastGroup && id == g_lastId) return;
    if (id >= 0) SendPlay(OP_PLAY, group, id);
    else SendPlay(OP_STOP_IDLE);
    g_lastGroup = group, g_lastId = id;
}

// CEventInAir::AffectsPed: a copy held by its owner's activity (a parachute, a knock into the air: a task other than the
// plain on-foot one plays it there) starts no fall of its own; CTaskSimpleInAir blended FALL_fall over the owner's
// animation, and the copy fell where its owner skydived (the PC's)
bool (*o_inAirAffects)(void*, void*) = nullptr;
bool HookInAirAffects(void* ev, void* ped) {
    if (int id = ped ? players::CopyOf(ped) : -1; id >= 0)
        if (auto w = g_remote.find((uint8_t)id); w != g_remote.end() && w->second.on && w->second.held && w->second.applied) return false;
    return o_inAirAffects(ev, ped);
}

// another player's copy plays no idle of its own (its pad stands still as its owner's does): they come from its game
void (*o_playIdle)(void*, void*) = nullptr;
void HookPlayIdle(void* task, void* player) {
    if (players::CopyOf(player) >= 0) return;
    o_playIdle(task, player);
}

// ---- our activity for the others (the PC's CurrentActivity, SendActivity): the strongest of an animation of these
// IFP blocks (what a player does at a place: the barber's chair, the gym, a dance, a crate's carry, a parachute), a
// script's TASK_PLAY_ANIM of any IFP (the U window's, the missions' and minigames' own), a knife's kill from behind, a
// fight's blow at one on the ground, a hold task's own animation, and while CJ is down any but its walk set, a face's, an arm's or a looped partial idle (the
// copy has every proof and never falls by itself), a door's push on a go-to task's walk-in, a crouched roll. With its
// time and pace, and whether it holds CJ (a task other than the plain on-foot one plays it; a roll holds it too).
constexpr const char* kActivityBlocks[] = {
    "HAIRCUTS", "TATTOOS",  "FOOD",     "VENDING", "GYMNASIUM", "BENCHPRESS", "FREEWEIGHTS", "DANCING", "CASINO",
    "BAR",      "CLOTHES",  "SHOP",     "BSKTBALL", "POOL",     "KISSING",    "STRIP",       "LAPDAN1", "LAPDAN2",
    "LAPDAN3",  "BOMBER",   "CARRY",    "PARACHUTE", "INT_HOUSE", "INT_OFFICE", "INT_SHOP", "GFUNK", "RUNNINGMAN",
    "WOP"};
constexpr int TASK_SIMPLE_NAMED_ANIM = 401, TASK_SIMPLE_HOLD_ENTITY = 307, TASK_SIMPLE_STEALTH_KILL = 1027;
constexpr int kDownTasks[] = {205, 207, 208, 209, 1102};  // get up, fall, fall and get up, fall and stay down, busted
// this build's: CTaskSimpleAnim::m_pAnim 0x10 (FinishRunAnimCB), CTaskSimpleStealthKill's animation 0x28
// (FinishAnimStealthKillCB), CTaskSimpleHoldEntity::m_pAnimBlendAssociation 0x50 (FinishAnimHoldEntityCB), CPed's walk
// set (m_nAnimGroup) 0x630 (CPlayerPed::ReApplyMoveAnims), the ped's intelligence 0x538 (its tasks at +8);
// CTask::GetTaskType is the vtable's sixth (+0x28)
constexpr int kNamedAnim = 0x10, kStealthAnim = 0x28, kHoldAnim = 0x50, kWalkGroup = 0x630, kIntel = 0x538;
void* (*FindActiveTask)(void*, int) = nullptr;   // CTaskManager::FindActiveTaskByType
void* (*GetActiveTask)(void*) = nullptr;         // CTaskManager::GetActiveTask
void* (*GetSimplestTask)(void*) = nullptr;       // CTaskManager::GetSimplestActiveTask
const int32_t* g_enterState = nullptr;           // CEntryExitManager::ms_exitEnterState
void* Tasks(void* ped) { return ped && Field<void*>(ped, kIntel) ? (uint8_t*)Field<void*>(ped, kIntel) + 8 : nullptr; }
void* TaskOf(void* ped, int type) {
    void* tm = Tasks(ped);
    return tm && FindActiveTask ? FindActiveTask(tm, type) : nullptr;
}
int TaskType(void* task) { return task ? (*(int (**)(void*))(*(uint8_t**)task + 0x28))(task) : -1; }
// a go-to task walks CJ (900-939: TASK_SIMPLE_GO_TO_POINT .. TASK_COMPLEX_GOTO_DOOR_AND_OPEN ..), not its pad, so does a
// script's sequence step under it, and an entrance to the end of its walk-in (ms_exitEnterState)
bool TaskWalks(void* ped) {
    void* tm = Tasks(ped);
    int t = tm && GetActiveTask ? TaskType(GetActiveTask(tm)) : -1;
    int l = tm && GetSimplestTask ? TaskType(GetSimplestTask(tm)) : -1;
    return (t >= 900 && t < 940) || (l >= 900 && l < 940) || (g_enterState && *g_enterState != 0);
}

struct Activity {
    int block = -1;
    uint32_t key = 0;
    uint16_t flags = 0;
    float time = 0.0f, speed = 1.0f;
    bool held = false;
};
bool IsActivityBlock(int block) {
    const char* name = game::anim::BlockName(block);
    for (const char* b : kActivityBlocks)
        if (name && !strcasecmp(name, b)) return true;
    return false;
}
bool CurrentActivity(void* ped, Activity& out) {
    namespace an = game::anim;
    bool seated = (Field<uint8_t>(ped, 0x585) & 1) && Field<void*>(ped, 0x708);  // in a vehicle: its script's alone
    void* named = TaskOf(ped, TASK_SIMPLE_NAMED_ANIM);
    void* script = named ? Field<void*>(named, kNamedAnim) : nullptr;  // only compared
    void* stealth = TaskOf(ped, TASK_SIMPLE_STEALTH_KILL);
    void* stealthAnim = stealth ? Field<void*>(stealth, kStealthAnim) : nullptr;
    void* hold = TaskOf(ped, TASK_SIMPLE_HOLD_ENTITY);
    void* holdAnim = hold ? Field<void*>(hold, kHoldAnim) : nullptr;
    // A blow at one lying on the ground (CTaskSimpleFight's animation at 0x28 while its move at 0x39 is 3,
    // ChooseAttackPlayer after FindTargetOnGround): a copy strikes by its owner's button, and at its own feet nobody
    // lies, so it stood while its owner finished a man off (29.11). The kick's own animation goes instead.
    static auto fighting = game::Fn<void* (*)(void*)>("_ZNK16CPedIntelligence15GetTaskFightingEv");
    void* fight = fighting && Field<void*>(ped, kIntel) ? fighting(Field<void*>(ped, kIntel)) : nullptr;
    void* groundBlow = fight && Field<int8_t>(fight, 0x39) == 3 ? Field<void*>(fight, 0x28) : nullptr;
    bool down = false;
    for (int t : kDownTasks) down = down || TaskOf(ped, t);
    int walk = Field<int32_t>(ped, kWalkGroup);
    bool walked = TaskWalks(ped);
    void* best = nullptr;
    bool roll = false;
    for (void* a = an::First(Clump(ped)); a; a = an::Next(a)) {
        int block = -1;
        // one blending in counts at once: a slow cross-fade's gap went out as an end
        if (an::Delta(a) < 0.0f || (an::Delta(a) == 0.0f && an::Amount(a) < 0.3f) || !an::Locate(an::Hierarchy(a), block)) continue;
        if (seated && a != script) continue;
        uint16_t f = an::Flags(a);
        bool fall = !(f & (an::F_INDESTRUCTIBLE | an::F_SECONDARY)) && (f & (an::F_PARTIAL | an::F_LOOPED)) != (an::F_PARTIAL | an::F_LOOPED) &&
                    an::Group(a) != walk;
        bool push = walked && an::Group(a) == 0 && an::Id(a) == 153;            // ANIM_ID_WALK_DOORPARTIAL
        bool rolls = an::Group(a) == 0 && (an::Id(a) == 57 || an::Id(a) == 59);  // CROUCH_ROLL_L, _R
        if (!IsActivityBlock(block) && a != script && a != stealthAnim && a != holdAnim && a != groundBlow && !(down && fall) && !push &&
            !rolls)
            continue;
        if (best && an::Amount(a) <= an::Amount(best)) continue;
        best = a, roll = rolls;
        out.block = block;
        out.key = an::NameKey(an::Hierarchy(a));
    }
    if (!best) return false;
    out.flags = an::Flags(best);
    out.time = an::Time(best);
    out.speed = an::Speed(best);
    void* tm = Tasks(ped);
    int primary = tm && GetActiveTask ? TaskType(GetActiveTask(tm)) : -1;  // CTaskSimplePlayerOnFoot is 0
    out.held = !seated && ((primary > 0 && !walked) || roll);
    return true;
}
Activity g_sent;
float g_lastTime = 0.0f;
uint64_t g_pacedMs = 0, g_heldMs = 0;
void SendActivity(void* me) {
    Activity now;
    bool on = CurrentActivity(me, now);
    // the same one again shows up as its time going back (a looped one going back is its next lap)
    bool same = on && now.block == g_sent.block && now.key == g_sent.key && now.held == g_sent.held;
    // a new pace goes out at most four times a second (the gym bike's changes with every tap)
    bool paced = same && std::fabs(now.speed - g_sent.speed) > 0.1f && NowMs() - g_pacedMs > 250;
    if (paced) same = false, g_pacedMs = NowMs();
    // Held by its script, which sets its time itself (POOL2's backswing: the cue's pull is the time of a strike standing at
    // speed 0): the time goes out as it moves, or the copy stood through the whole pull (22.12)
    bool moved = same && now.speed < 0.01f && std::fabs(now.time - g_sent.time) > 0.003f && NowMs() - g_heldMs >= 50;
    if (moved) same = false, g_heldMs = NowMs();
    bool restarted = same && now.speed >= 0.01f && !(now.flags & F_LOOPED) && now.time + 0.25f < g_lastTime;
    g_lastTime = on ? now.time : 0.0f;
    if (on ? same && !restarted : g_sent.block < 0) return;
    Writer w(proto::G_PLAYER_ANIM);
    if (on) {
        w.U8(OP_ACTIVITY);
        w.U32(game::anim::BlockKeyOf(now.block));
        w.U32(now.key);
        w.U16(now.flags);
        w.F32(now.time);
        w.U8(now.held ? 1 : 0);
        w.F32(now.speed);
        if (!paced && !moved) LOGI("Activity animation %s/%08X (%s)", game::anim::BlockName(now.block), now.key, restarted ? "again" : "started");
    } else {
        w.U8(OP_ACTIVITY_END);
        LOGI("Activity animation ended");
    }
    net::Net().Send(proto::CH_RELIABLE, w);
    g_sent = on ? now : Activity{};
}

// ---- ours
enum Phase { IDLE, LOADING, IN, MAIN, OUT };
const Emote* g_emote = nullptr;
Phase g_phase = IDLE;
const char* g_main = nullptr;  // our part of it: a pair's other side plays its "other"
uint8_t g_with = 0xFF;         // a pair's other player
uint64_t g_startAt = 0;        // a pair's side that said yes starts half a round trip after its word
uint64_t g_phaseEnds = 0;
uint64_t g_loadingMs = 0;  // when it was asked for: its thing is waited for as long as its blocks, 6 s at most

int BlockOf(const char* name) { return BlockIndex ? BlockIndex(name) : -1; }

// What the hand holds in the animations of smoking, drinking, eating, the phone and the camera (the PC's kProps,
// Emotes.cpp): the game's own models and places (its scripts' TASK_PICK_UP_OBJECT, the gangs' cigarette and bottle of
// CPedGroupMembership::GivePedRandomObjectToHold); the hand is the one the animation brings to the face
struct Thing {
    uint16_t emote;
    const char* model;
    uint8_t node;    // ePedNode: 6 the right hand, 5 the left one
    CVector offset;  // in the bone's axes, as the hold task takes it
};
const Thing kThings[] = {
    {110, "CJ_CIGGY", 5, {0, 0, 0}},       {111, "CJ_CIGGY", 5, {0, 0, 0}},  {151, "CJ_CIGGY", 6, {0, 0, 0}},
    {201, "CJ_CIGGY", 6, {0, 0, 0}},       {226, "CJ_CIGGY", 6, {0, 0, 0}},  {225, "CJ_BEAR_BOTTLE", 6, {0, 0, 0}},
    {144, "CJ_BEAR_BOTTLE", 6, {0, 0, 0}}, {223, "CJ_JUICE_CAN", 5, {0.1f, 0.1f, 0}},
    {219, "CJ_BURG_2", 6, {0, 0, 0}},      {218, "cellphone", 6, {0, 0, 0}}, {211, "camera", 6, {0, 0, 0}},
    {263, "camera", 6, {0, 0, 0}},
};
constexpr int kThingTaskSize = 0x58;  // CTaskSimpleHoldEntity of this build (CRunningScript::ScriptTaskPickUpObject)
constexpr int kTaskHoldEntity = 307, kTaskEntity = 0x10, kSecondaryAnimSlot = 4;
constexpr int kWeapons = 0x730, kWeaponSize = 0x20, kWeaponSlot = 0x8DC, kObjType = 0x1A0, kArea = 0x4B;

const Thing* ThingOf(uint16_t emote) {
    for (const Thing& t : kThings)
        if (t.emote == emote) return &t;
    return nullptr;
}

// by its name (a mod may have moved the numbers); -1: this game has no such thing (or it is a person, a vehicle)
int ThingModel(const Thing& t) {
    int index = -1;
    if (!ModelInfoByName || !ModelInfoByName(t.model, &index) || index < 0) return -1;
    int type = game::ModelType(index);
    return type != 0 && type != 6 && type != 7 ? index : -1;
}

struct Held {
    void* obj = nullptr;
    int handle = -1;
};
Held g_held;
int g_weapon = 0;  // the weapon put away for the emote, in the hand again after it

bool InCar(void* me) { return (Field<uint8_t>(me, 0x585) & 1) && Field<void*>(me, 0x708); }

// The thing in our CJ's hand as the game's scripts give one: an object without collision held by a CTaskSimpleHoldEntity
// in the upper body's slot (TASK_SECONDARY_PARTIAL_ANIM), set into the slot straight (the script command is a task of the
// whole body and would take the emote's place). features/props shows it on our copy in the other games, as any thing a
// player holds. Given an animation (an emote of the upper body) the hold task plays it itself (TASK_PLAY_ANIM_SECONDARY
// wants the same slot); its end ends the task, and the task's end takes the thing out of the world.
bool Hold(void* me, const Thing& t, int model, const char* anim, const char* block) {
    if (!TaskNew || !HoldNoAnim || !HoldWithAnim || !SetTaskSecondary || !GetObject) return false;
    if (!game::PoolRoom("_ZN6CPools14ms_pObjectPoolE", game::kKeepObjects)) return false;
    auto* intel = Field<uint8_t*>(me, kIntel);
    auto* m = Field<uint8_t*>(me, 0x18);
    if (!intel || !m) return false;
    CVector at = *(CVector*)(m + 0x30);
    int h = -1;
    Cmd(0x029B).I(model).F(at.x).F(at.y).F(at.z).Out(&h).Run();  // CREATE_OBJECT_NO_OFFSET
    void* o = h >= 0 ? GetObject(h) : nullptr;
    if (!o) return false;
    Field<uint8_t>(o, kObjType) = 6;  // OBJECT_MISSION2, as the props' copies: no save keeps it
    Cmd(0x0382).I(h).I(0).Run();      // SET_OBJECT_COLLISION
    Field<int8_t>(o, kArea) = Field<int8_t>(me, kArea);
    game::ModelNotNeeded(model);
    void* task = TaskNew(kThingTaskSize);
    if (!task) {
        Cmd(0x0108).I(h).Run();  // DELETE_OBJECT
        return false;
    }
    CVector off = t.offset;
    if (anim)  // ANIMATION_IS_PLAYING | ANIMATION_IS_FINISH_AUTO_REMOVE: once, fading out at its end
        HoldWithAnim(task, o, &off, t.node, 0x10, anim, block, 0x1 | 0x8);
    else  // ANIM_ID_NO_ANIMATION_SET, the default group, kept when an animation ends
        HoldNoAnim(task, o, &off, t.node, 0x10, 191, 0, true);
    SetTaskSecondary(intel + 8, task, kSecondaryAnimSlot);  // CPedIntelligence's CTaskManager
    g_held = {o, h};
    LOGI("Emote %d: %s in the %s hand", g_emote ? g_emote->id : 0, t.model, t.node == 5 ? "left" : "right");
    return true;
}

// our thing's hold task is on (the upper body's slot holds it)
bool HeldNow(void* me) {
    auto* intel = Field<uint8_t*>(me, kIntel);
    void* t = intel ? Field<void*>(intel, 8 + (5 + kSecondaryAnimSlot) * 8) : nullptr;
    return t && ((int (*)(void*))(*(void***)t)[5])(t) == kTaskHoldEntity && Field<void*>(t, kTaskEntity) == g_held.obj;
}

// our thing out of the world; its hold task, holding nothing then, ends by itself (CTaskSimpleHoldEntity::SetPedPosition)
void Drop() {
    if (g_held.handle >= 0 && GetObject && GetObject(g_held.handle) == g_held.obj) Cmd(0x0108).I(g_held.handle).Run();
    g_held = {};
}

int WeaponInHand(void* me) {
    int slot = Field<int8_t>(me, kWeaponSlot);
    return slot >= 0 && slot < 13 ? Field<int32_t>(me, kWeapons + slot * kWeaponSize) : 0;
}

// the hand empty for the emote: a gun in a dancing hand floats (the PC's)
void PutAwayWeapon(void* me) {
    int type = WeaponInHand(me);
    if (!type) return;
    if (!g_weapon) g_weapon = type;
    Cmd(0x01B9).I(GetPedRef(me)).I(0).Run();  // SET_CURRENT_CHAR_WEAPON
}

void GiveBackWeapon(void* me) {
    int type = std::exchange(g_weapon, 0);
    if (!type || !me || Field<float>(me, 0x6AC) <= 0.0f || InCar(me) || WeaponInHand(me)) return;
    for (int i = 0; i < 13; ++i)
        if (Field<int32_t>(me, kWeapons + i * kWeaponSize) == type) {
            Cmd(0x01B9).I(GetPedRef(me)).I(type).Run();
            return;
        }
}

// over: its thing out of the world, the weapon back unless the game took CJ (its own scene sets what he holds)
// pairs' ops (G_EMOTE, the PC's Emotes.cpp)
enum : uint8_t { PAIR_ASK = 1, PAIR_NO = 2, PAIR_GO = 3, PAIR_STOP = 4, PAIR_BUSY = 5, PAIR_WITHDRAW = 6 };
void SendPair(uint8_t op, uint8_t to, uint16_t id);

void Over(void* me, bool giveBack) {
    Drop();
    if (giveBack) GiveBackWeapon(me);
    else g_weapon = 0;
    g_emote = nullptr;
    g_phase = IDLE;
    g_with = 0xFF;
}

float Length(const char* block, const char* anim) {
    int b = BlockOf(block);
    void* h = b >= 0 && UppercaseKey ? GetAnimation(UppercaseKey(anim), Block(b)) : nullptr;
    float t = h ? Field<float>(h, kHierTotal) : 0.0f;
    return t > 0.0f && t < 60.0f ? t : 1.5f;
}

// TASK_PLAY_ANIM (or its secondary task for the upper body) on our CJ: the others see it as our activity (SendActivity)
void Start(const char* block, const char* anim, bool loop, bool hold) {
    void* me = FindPlayerPed(-1);
    if (!me) return;
    bool part = g_emote->flags & PART, moves = g_emote->flags & MOVES;
    Cmd(part ? 0x0A1A : 0x0605)  // TASK_PLAY_ANIM_SECONDARY, TASK_PLAY_ANIM
        .I(GetPedRef(me)).S(anim).S(block).F(4.0f).I(loop ? 1 : 0).I(moves ? 1 : 0).I(moves ? 1 : 0).I(hold ? 1 : 0).I(-1).Run();
    g_phaseEnds = NowMs() + (uint64_t)(Length(block, anim) * 1000.0f);
}

void End(bool giveBack = true) {
    void* me = FindPlayerPed(-1);
    if (me && g_phase != IDLE) Cmd(0x0687).I(GetPedRef(me)).Run();  // CLEAR_CHAR_TASKS
    Over(me, giveBack);
}

bool StickMoved() {
    void* pad = GetPad ? GetPad(0) : nullptr;
    if (!pad || !WalkLR || !WalkUD) return false;
    return std::abs((int)WalkLR(pad)) > 40 || std::abs((int)WalkUD(pad)) > 40;
}

// a script or the game holds CJ (the PC's Scripted): its controls off (CPad +0x110), a scene's wide screen
// (TheCamera.m_WideScreenOn 0x43), a shop or a minigame (CTheScripts::bMiniGameInProgress), a contest, a pool game, the
// host's scene watched
bool Scripted() {
    static auto* camera = (const uint8_t*)game::Addr("TheCamera");
    static auto* miniGame = (const uint8_t*)game::Addr("_ZN11CTheScripts19bMiniGameInProgressE");
    void* pad = GetPad ? GetPad(0) : nullptr;
    return (pad && Field<uint16_t>(pad, 0x110)) || (camera && camera[0x43]) || (miniGame && *miniGame) || (busyElsewhere && busyElsewhere());
}

void UpdateOurs() {
    if (!g_emote) return;
    const Emote& e = *g_emote;
    uint64_t now = NowMs();
    void* me = FindPlayerPed(-1);
    if (!me) return Over(nullptr, false);
    // the game's now (a car, death, a cutscene): its own animations on CJ
    if (g_phase != LOADING && (InCar(me) || Field<float>(me, 0x6AC) <= 0.0f || (g_cutscene && *g_cutscene) || Scripted()))
        return Over(me, false);
    if (g_phase == LOADING && NowMs() < g_startAt) return;
    if (g_phase == LOADING) {
        int b = BlockOf(e.block), ob = e.outBlock ? BlockOf(e.outBlock) : b;
        if (b < 0 || ob < 0) {
            LOGW("Emote %d: the game has no IFP block %s", e.id, e.block);
            return Over(me, false);
        }
        bool mainReady = BlockReady(b), outReady = BlockReady(ob);  // both asked for at once
        if (!mainReady || !outReady) {
            if (now - g_loadingMs <= 6000) return;
            chat::Add(TR("Анимация не загрузилась.", "The animation did not load."), 0xFFFF6464);
            if (g_with != 0xFF) SendPair(PAIR_STOP, g_with, e.id);  // the other side stops too
            return Over(me, true);
        }
        // the animation in this game's block: a mod's IFP in place of the game's may lack it, and the task would find
        // none (the PC's)
        auto lacks = [b](const char* name) { return name && UppercaseKey && !GetAnimation(UppercaseKey(name), Block(b)); };
        if (lacks(g_main) || lacks(e.in)) {
            chat::Add(TR("В вашей игре нет этой анимации.", "Your game does not have this animation."), 0xFFFF6464);
            if (g_with != 0xFF) SendPair(PAIR_STOP, g_with, e.id);
            return Over(me, true);
        }
        // its thing in memory, as long as the blocks are given at most: without it after that
        const Thing* thing = ThingOf(e.id);
        int model = thing ? ThingModel(*thing) : -1;
        if (model >= 0 && !game::ModelLoaded(model)) {
            if (now - g_loadingMs <= 6000) {
                if (RequestModel) RequestModel(model, 2);  // GAME_REQUIRED: let go once the thing is made
                return;
            }
            model = -1;
        }
        bool part = e.flags & PART;
        if (!part || model >= 0) PutAwayWeapon(me);  // the hand of a thing is free too, even in a gesture of the upper body
        if (model >= 0 && part && !e.in && Hold(me, *thing, model, g_main, e.block)) {  // the hold task plays it
            g_phaseEnds = now + (uint64_t)(Length(e.block, g_main) * 1000.0f);
            g_phase = MAIN;
            LOGI("Emote %d: %s/%s with the hold task", e.id, e.block, g_main);
            return;
        }
        if (model >= 0 && !part) Hold(me, *thing, model, nullptr, nullptr);
        if (e.in) {
            Start(e.block, e.in, false, false);
            g_phase = IN;
        } else {
            Start(e.block, g_main, e.flags & LOOP, e.flags & HOLD);
            g_phase = MAIN;
        }
        return;
    }
    // the hold task plays it: on while the hand has our thing (a hit ends the task)
    if (g_held.obj && (e.flags & PART) && g_phase == MAIN && !HeldNow(me)) return Over(me, true);
    bool lasting = e.flags & (LOOP | HOLD);
    if ((g_phase == IN || (g_phase == MAIN && lasting)) && StickMoved()) return Stop();  // the player walks off
    if (g_phase == IN && now >= g_phaseEnds) {
        Start(e.block, g_main, e.flags & LOOP, e.flags & HOLD);
        g_phase = MAIN;
    } else if (g_phase == MAIN && !lasting && now >= g_phaseEnds) {
        if (e.out) {
            Start(e.outBlock ? e.outBlock : e.block, e.out, false, false);
            g_phase = OUT;
        } else {
            Over(me, true);  // a single one ends by itself
        }
    } else if (g_phase == OUT && now >= g_phaseEnds) {
        Over(me, true);
    }
}

// ---- pairs (the PC's Emotes.cpp, G_EMOTE): one offers, the other says yes (stepping in front of it, face to face, at
// the pair's distance) or no; the offer stands 20 s; each plays its own side; a stop goes to the other
constexpr uint64_t kAnswerMs = 20000;
constexpr float kPairRange = 4.0f;  // the two players stand this close to start a pair
struct Ask {
    uint8_t who = 0xFF;
    uint16_t id = 0;
    uint64_t until = 0;
};
Ask g_asked;   // ours, waiting for the answer
Ask g_asking;  // another's, waiting for ours

const Emote* FindEmote(uint16_t id) {
    for (const Emote& e : kEmotes)
        if (e.id == id) return &e;
    return nullptr;
}

void SendPair(uint8_t op, uint8_t to, uint16_t id) {
    Writer w(proto::G_EMOTE);
    w.U8(op);
    w.U8(to);
    w.U16(id);
    net::Net().Send(proto::CH_RELIABLE, w);
}

// the nearest other player on foot within reach, in our area; -1 none
int Partner(float* heading = nullptr, CVector* at = nullptr) {
    void* me = FindPlayerPed(-1);
    if (!me) return -1;
    auto* mm = Field<uint8_t*>(me, 0x18);
    CVector mine = mm ? *(CVector*)(mm + 0x30) : CVector{};
    int best = -1;
    float bestD = kPairRange;
    for (auto& [id, peer] : net::Net().Peers()) {
        if (id == net::Net().MyId()) continue;
        int h = players::HandleOf(id);
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        if (!ped || ((Field<uint8_t>(ped, 0x585) & 1) && Field<void*>(ped, 0x708)) || Field<int8_t>(ped, 0x4B) != game::PlayerArea(me))
            continue;
        auto* m = Field<uint8_t*>(ped, 0x18);
        if (!m) continue;
        CVector p = *(CVector*)(m + 0x30);
        float d = std::hypot(p.x - mine.x, p.y - mine.y);
        if (d < bestD && std::fabs(p.z - mine.z) < 1.5f) {
            best = id, bestD = d;
            if (heading) *heading = Field<float>(ped, 0x6C4);
            if (at) *at = p;
        }
    }
    return best;
}

// The spot `apart` in front of the other player (its ped `a`, a metre over its feet, facing `h`): ground there within
// 0.6 m of its feet and nothing between (the PC's Spot: CWorld::FindGroundZFor3DCoord, GetIsLineOfSightClear with
// buildings, vehicles and objects); false: no room
bool Spot(const CVector& a, float h, float apart, CVector& out) {
    static auto groundZ = game::Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    static auto lineClear = game::Fn<bool (*)(const CVector&, const CVector&, bool, bool, bool, bool, bool, bool, bool)>(
        "_ZN6CWorld21GetIsLineOfSightClearERK7CVectorS2_bbbbbbb");
    CVector at{a.x - std::sin(h) * apart, a.y + std::cos(h) * apart, a.z};
    if (!groundZ || !lineClear) {
        out = {at.x, at.y, a.z - 1.0f};
        return true;
    }
    bool found = false;
    float ground = groundZ(at.x, at.y, a.z + 0.5f, &found, nullptr);
    if (!found || std::fabs(ground - (a.z - 1.0f)) > 0.6f) return false;
    CVector from{a.x, a.y, a.z + 0.4f}, to{at.x, at.y, ground + 1.4f};
    if (!lineClear(from, to, true, true, false, true, false, false, false)) return false;
    out = {at.x, at.y, ground};
    return true;
}

void Answer(uint8_t who, uint16_t id, bool yes) {
    if (!net::Net().Peers().count(who)) return;
    if (!yes) return SendPair(PAIR_NO, who, id);
    const Emote* e = FindEmote(id);
    float heading = 0.0f;
    CVector at{};
    std::string why = WhyNot();
    CVector spot{};
    if (why.empty() && (!e || Partner(&heading, &at) != who)) why = TR("Подойдите ближе к напарнику.", "Get closer to your partner.");
    if (why.empty() && !Spot(at, heading, e->apart, spot))
        why = TR("Здесь тесно. Отойдите на свободное место.", "There is not enough room here. Move to an open spot.");
    if (!why.empty()) {
        SendPair(PAIR_NO, who, id);
        chat::Add(why, 0xFFFF6464);
        return;
    }
    // our own offer to a third player goes back: its yes would start a second pair over this one
    if (g_asked.who != 0xFF && g_asked.who != who) SendPair(PAIR_WITHDRAW, g_asked.who, g_asked.id), g_asked = {};
    void* me = FindPlayerPed(-1);
    int h = GetPedRef(me);
    Cmd(0x00A1).I(h).F(spot.x).F(spot.y).F(spot.z).Run();          // SET_CHAR_COORDINATES: in front of it, on its ground
    Cmd(0x0173).I(h).F(heading * 57.29578f + 180.0f).Run();          // SET_CHAR_HEADING: face to face
    SendPair(PAIR_GO, who, id);
    if (g_emote) End();
    g_emote = e, g_main = e->other ? e->other : e->main, g_with = who, g_phase = LOADING, g_loadingMs = NowMs();
    g_startAt = NowMs() + std::min<uint32_t>(net::Net().Rtt() / 2, 300);  // the other side starts as our word reaches it
    LOGI("Pair emote %u with player %d: yes", id, who);
}

void HandlePair(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), to = r.U8();
    uint16_t id = r.U16();
    auto& session = net::Net();
    if (!r.Ok() || to != session.MyId() || !session.Peers().count(from)) return;
    std::string name = session.PeerName(from);
    const Emote* e = FindEmote(id);
    if (op == PAIR_ASK) {
        if (!e || e->kind != PAIR) return;
        if (g_asking.who != 0xFF && g_asking.who != from && NowMs() < g_asking.until) return SendPair(PAIR_BUSY, from, id);
        if (g_asked.who == from) g_asked = {};  // both asked at once: ours gives way
        g_asking = {from, id, NowMs() + kAnswerMs};
        int b = BlockOf(e->block);
        if (b >= 0) BlockReady(b);  // in memory by the answer
        std::string what = TR(e->ru, e->en);
        ui::AskYesNo(TR("Анимация вдвоём", "Animation for two"),
                     Format(TR("%s предлагает: %s", "%s suggests: %s"), name.c_str(), what.c_str()), TR("Да", "Yes"),
                     TR("Нет", "No"), [from, id](bool yes) {
                         if (g_asking.who != from || g_asking.id != id || NowMs() >= g_asking.until) return;  // withdrawn, or too late
                         g_asking = {};
                         Answer(from, id, yes);
                     });
    } else if (op == PAIR_NO && g_asked.who == from) {
        g_asked = {};
        chat::Add(Format(TR("%s отказывается.", "%s declines."), name.c_str()), 0xFFC8C8C8);
    } else if (op == PAIR_BUSY && g_asked.who == from) {
        g_asked = {};
        chat::Add(Format(TR("%s сейчас отвечает на другое приглашение.", "%s is answering another invitation right now."), name.c_str()),
                  0xFFC8C8C8);
    } else if (op == PAIR_WITHDRAW && g_asking.who == from) {
        g_asking = {};
        chat::Add(Format(TR("%s отменяет приглашение.", "%s cancels the invitation."), name.c_str()), 0xFFC8C8C8);
    } else if (op == PAIR_GO && g_asked.who == from && g_asked.id == id && e) {
        g_asked = {};
        if (std::string why = WhyNot(); !why.empty()) {
            SendPair(PAIR_STOP, from, id);
            chat::Add(why, 0xFFFF6464);
            return;
        }
        if (g_emote) End();
        g_emote = e, g_main = e->main, g_with = from, g_phase = LOADING, g_startAt = 0, g_loadingMs = NowMs();
        LOGI("Pair emote %u with player %d: go", id, from);
    } else if (op == PAIR_STOP && g_with == from) {
        g_with = 0xFF;  // stopped there: not told back
        Stop();
    }
}

}  // namespace

bool GroundBlowOf(uint8_t id) {
    auto it = g_remote.find(id);
    return it != g_remote.end() && (it->second.ground || NowMs() - it->second.groundMs < 300);
}

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetPad = Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
    WalkLR = Fn<int16_t (*)(void*)>("_ZN4CPad19GetPedWalkLeftRightEv");
    WalkUD = Fn<int16_t (*)(void*)>("_ZN4CPad16GetPedWalkUpDownEv");
    BlockIndex = Fn<int (*)(const char*)>("_ZN12CAnimManager22GetAnimationBlockIndexEPKc");
    GetAnimation = Fn<void* (*)(uint32_t, const void*)>("_ZN12CAnimManager12GetAnimationEjPK10CAnimBlock");
    BlendHierarchy = Fn<void* (*)(void*, void*, int, float)>("_ZN12CAnimManager14BlendAnimationEP7RpClumpP19CAnimBlendHierarchyif");
    BlendById = Fn<void* (*)(void*, int, int, float)>("_ZN12CAnimManager14BlendAnimationEP7RpClump12AssocGroupId11AnimationIdf");
    SetCurrentTime = Fn<void (*)(void*, float)>("_ZN21CAnimBlendAssociation14SetCurrentTimeEf");
    FirstAssoc = Fn<void* (*)(void*)>("_Z35RpAnimBlendClumpGetFirstAssociationP7RpClump");
    NextAssoc = Fn<void* (*)(void*)>("_Z29RpAnimBlendGetNextAssociationP21CAnimBlendAssociation");
    UppercaseKey = Fn<uint32_t (*)(const char*)>("_ZN7CKeyGen15GetUppercaseKeyEPKc");
    g_blocks = (uint8_t*)game::Addr("_ZN12CAnimManager14ms_aAnimBlocksE");
    g_numBlocks = (int32_t*)game::Addr("_ZN12CAnimManager16ms_numAnimBlocksE");
    g_cutscene = (bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    if (!FindPlayerPed || !GetPed || !GetPedRef || !BlockIndex || !GetAnimation || !BlendHierarchy || !BlendById || !SetCurrentTime ||
        !FirstAssoc || !NextAssoc || !UppercaseKey || !g_blocks || !g_numBlocks) {
        LOGE("animations: a function of the game is missing, the players' animations stay off");
        FindPlayerPed = nullptr;
        return;
    }
    net::Net().SetHandler(proto::G_PLAYER_ANIM, Handle);
    net::Net().SetHandler(proto::G_EMOTE, HandlePair);
    g_groups = (uint8_t* const*)game::Addr("_ZN12CAnimManager19ms_aAnimAssocGroupsE");
    FindActiveTask = Fn<void* (*)(void*, int)>("_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    FlushImmediately = Fn<void (*)(void*, bool)>("_ZN16CPedIntelligence16FlushImmediatelyEb");
    GetActiveTask = Fn<void* (*)(void*)>("_ZNK12CTaskManager13GetActiveTaskEv");
    GetSimplestTask = Fn<void* (*)(void*)>("_ZNK12CTaskManager21GetSimplestActiveTaskEv");
    g_enterState = (const int32_t*)game::Addr("_ZN17CEntryExitManager17ms_exitEnterStateE");
    // the emotes' things: without them an emote goes with an empty hand
    ModelInfoByName = Fn<void* (*)(const char*, int*)>("_ZN10CModelInfo12GetModelInfoEPKcPi");
    TaskNew = Fn<void* (*)(size_t)>("_ZN5CTasknwEm");
    HoldNoAnim = Fn<decltype(HoldNoAnim)>("_ZN21CTaskSimpleHoldEntityC1EP7CEntityPK7CVectorhh11AnimationId12AssocGroupIdb");
    HoldWithAnim = Fn<decltype(HoldWithAnim)>("_ZN21CTaskSimpleHoldEntityC1EP7CEntityPK7CVectorhhPKcS6_i");
    SetTaskSecondary = Fn<void (*)(void*, void*, int)>("_ZN12CTaskManager16SetTaskSecondaryEP5CTaski");
    RequestModel = Fn<void (*)(int, int)>("_ZN10CStreaming12RequestModelEii");
    GetObject = Fn<void* (*)(int)>("_ZN6CPools9GetObjectEi");
    game::Hook("_ZN23CTaskSimplePlayerOnFoot18PlayIdleAnimationsEP10CPlayerPed", (void*)HookPlayIdle, (void**)&o_playIdle);
    game::Hook("_ZNK11CEventInAir10AffectsPedEP4CPed", (void*)HookInAirAffects, (void**)&o_inAirAffects);
}

void Update() {
    if (!FindPlayerPed || !FindPlayerPed(-1)) return;
    packs::Update();
    UpdateOurs();
    if (g_asked.who != 0xFF && NowMs() >= g_asked.until) {  // our invitation went unanswered (the PC's)
        if (net::Net().Peers().count(g_asked.who))
            chat::Add(Format(TR("Игрок %s не ответил.", "%s did not answer."), net::Net().PeerName(g_asked.who).c_str()), 0xFFC8C8C8);
        g_asked = {};
    }
    if (net::Net().Online() && !(g_cutscene && *g_cutscene)) {
        ApplyRemote();
        KeepActivityAlone();
        KeepPoses();
        SendNumbered(FindPlayerPed(-1));
        // at another's table our player plays the opponent's animations, the owner's game has them: every frame they went
        // out as new ones (25.11)
        if (!(atOthersTable && atOthersTable())) SendActivity(FindPlayerPed(-1));
    }
}

void OnPeerLeave(uint8_t id) {
    g_remote.erase(id);  // a new player under its number starts with nothing of its
    if (g_asked.who == id) g_asked = {};
    if (g_asking.who == id) g_asking = {};
    if (g_with == id) g_with = 0xFF;  // ours plays on alone
}

// The world goes: our emote and its thing with it, and the copies' activities (the PC's Anims and Emotes OnGameStarted)
void OnWorldGone() {
    Clear();
    g_emote = nullptr;
    g_phase = IDLE;
    g_with = 0xFF;
    g_held = {};
    g_weapon = 0;
    g_asked = {};
    g_asking = {};
}

void Clear() {
    g_remote.clear();
    g_poseFixMs.clear();
    g_lastGroup = g_lastId = -1;
    g_lastHit = nullptr;
    g_sent = {}, g_lastTime = 0.0f;
}

std::string WhyNot() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me) return TR("Игра ещё не началась.", "The game has not started yet.");
    if (g_cutscene && *g_cutscene) return TR("Сейчас идёт катсцена.", "A cutscene is playing.");
    if (Scripted()) return TR("Сейчас игра сама управляет CJ.", "The game is controlling CJ right now.");
    if ((Field<uint8_t>(me, 0x585) & 1) && Field<void*>(me, 0x708)) return TR("Сначала выйдите из транспорта.", "Get out of the vehicle first.");
    if (Ducking(me)) return TR("Сначала встаньте.", "Stand up first.");
    // bIsStanding, bIsInTheAir, TASK_SIMPLE_SWIM
    if (!(Field<uint8_t>(me, 0x584) & 1) || (Field<uint8_t>(me, 0x585) & 2) || TaskOf(me, 1304))
        return TR("CJ должен стоять на земле.", "CJ has to stand on the ground.");
    // the game's task on CJ (not on foot, not a script's animation), dead, on the phone, a thing of the game in the hands
    // (a crate, a tray: our emote's own thing goes with the next emote), on a car, an RC toy (the PC's WhyNot)
    void* tm = Tasks(me);
    int task = tm && GetActiveTask ? TaskType(GetActiveTask(tm)) : -1;
    void* hold = TaskOf(me, TASK_SIMPLE_HOLD_ENTITY);
    void* held = hold ? Field<void*>(hold, kTaskEntity) : nullptr;
    static auto* players = (const uint8_t*)game::Addr("_ZN6CWorld7PlayersE");
    if ((task > 0 && task != TASK_SIMPLE_NAMED_ANIM) || Field<float>(me, 0x6AC) <= 0.0f || TaskOf(me, 1600) ||  // USE_MOBILE_PHONE
        (held && held != g_held.obj) || Field<void*>(me, 0x150) || (players && Field<void*>(players, 0xE0)))  // m_pAttachedTo, m_pRemoteVehicle
        return TR("CJ сейчас занят.", "CJ is busy right now.");
    return std::string();
}

bool Play(const Emote& e, std::string& why) {
    why = WhyNot();
    if (!why.empty()) return false;
    if (e.kind == PAIR) {  // the other player is asked first
        int who = net::Net().Online() ? Partner() : -1;
        if (who < 0) return why = TR("Подойдите ближе к напарнику.", "Get closer to your partner."), false;
        if (g_asked.who != 0xFF && NowMs() < g_asked.until)
            return why = TR("Приглашение уже отправлено. Ждём ответа.", "The invitation has been sent. Waiting for an answer."), false;
        SendPair(PAIR_ASK, (uint8_t)who, e.id);
        g_asked = {(uint8_t)who, e.id, NowMs() + kAnswerMs};
        int b = BlockOf(e.block);
        if (b >= 0) BlockReady(b);
        chat::Add(Format(TR("Приглашение отправлено игроку %s.",
                            "The invitation to %s has been sent."), net::Net().PeerName((uint8_t)who).c_str()),
                  0xFFC8C8C8);
        return true;
    }
    int weapon = g_weapon;  // one emote after another: the weapon put away for the first comes back after the last
    if (g_emote) End(false);
    g_weapon = weapon;
    if (const Thing* t = ThingOf(e.id))  // asked for with its blocks
        if (int m = ThingModel(*t); m >= 0 && !game::ModelLoaded(m) && RequestModel) RequestModel(m, 2);
    g_emote = &e;
    g_main = e.main, g_with = 0xFF, g_startAt = 0;
    g_phase = LOADING;
    g_loadingMs = NowMs();
    LOGI("Emote %d (%s/%s) asked for", e.id, e.block, e.main);
    return true;
}

void Stop() {
    if (!g_emote) return;
    if (g_with != 0xFF) SendPair(PAIR_STOP, g_with, g_emote->id), g_with = 0xFF;  // the other side stops too
    const Emote& e = *g_emote;
    if (e.out && (g_phase == MAIN || g_phase == IN)) {  // played once as it is stopped (getting up from the ground)
        Start(e.outBlock ? e.outBlock : e.block, e.out, false, false);
        g_phase = OUT;
        return;
    }
    End();
}

const Emote* Playing() { return g_emote; }

void ChatGesture() {
    static const uint16_t kTalks[] = {27, 36, 37, 38};  // "Разговаривать" 1-4: GANGS prtial_gngtlkA-D
    if (g_emote || !WhyNot().empty()) return;
    uint16_t id = kTalks[NowMs() % 4];
    for (const Emote& e : kEmotes)
        if (e.id == id) {
            std::string why;
            Play(e, why);
            return;
        }
}

int EmoteThing(uint16_t emote, int& bone, float offset[3]) {
    const Thing* t = ThingOf(emote);
    int model = t ? ThingModel(*t) : -1;
    if (model < 0) return -1;
    bone = t->node == 5 ? 34 : 24;  // ConvertPedNode2BoneTag
    offset[0] = t->offset.x, offset[1] = t->offset.y, offset[2] = t->offset.z;
    return model;
}

}  // namespace coop::anims

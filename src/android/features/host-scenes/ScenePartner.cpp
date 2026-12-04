// The second CJ held in the host's cutscene (ScenePartner.h), the PC's ScenePartner.cpp in this build:
//  * A ped: its matrix 0x18 (right, forward, up, the position 0x30), its rotations 0x6C4 and 0x6C8, its flags 0x584
//    (bIsStanding 1, bWasStanding 2, bIsInTheAir 0x200), the entity's 0x28 (bIsVisible 0x80), its light
//    (CPhysical::m_fContactSurfaceBrightness, 0x188: CPhysical::GetLightingTotal), its weapons 0x730 (0x20 each, the
//    type first) and the slot in hand 0x8DC, its intelligence 0x538 (its tasks at +8, the secondary ones at +0x28 of
//    them: the facial task the fourth, CTaskComplexFacial::SetRequest).
//  * The scene's people (CCutsceneMgr::ms_pCutsceneObjects, 50 pointers): their clump 0x20, model 0x32; the head (bone 5)
//    and the jaw (5015 of a cutscene face, 8 of a ped's) from the hierarchy's matrices (RpHAnimHierarchyGetMatrixArray,
//    0x40 bytes each).
//  * The look: IKChainManager_c::LookAt on g_ikChainMan, as the PC's.
#include "features/host-scenes/ScenePartner.h"

#include <strings.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "features/host-scenes/SceneMocap.h"
#include "shared/game/Anim.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"

namespace coop::hostscenes::partner {

void* (*sceneHero)() = nullptr;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

constexpr int kRotation = 0x6C4, kAimRotation = 0x6C8, kPedFlags = 0x584, kEntityFlags = 0x28, kLight = 0x188;
constexpr int kWeapons = 0x730, kWeaponSize = 0x20, kWeaponSlot = 0x8DC, kIntel = 0x538, kModel = 0x32, kClump = 0x20;
constexpr int kIfpBase = 25575, kModeWalk = 5;  // the PC's POSE_WALK: the seed of a walk's draws

void* (*GetPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
void* (*FindPlayerPed)(int) = nullptr;
void (*UpdateRwMatrix)(void*) = nullptr;
float (*BaseDistance)(void*) = nullptr;  // CEntity::GetDistanceFromCentreOfMassToBaseOfModel
void (*SetCurrentWeapon)(void*, int) = nullptr;
void* (*ClumpAssociation)(void*, const char*) = nullptr;  // RpAnimBlendClumpGetAssociation
void* (*SkinHierarchy)(void*) = nullptr;                   // GetAnimHierarchyFromSkinClump
float* (*HierMatrices)(void*) = nullptr;                   // RpHAnimHierarchyGetMatrixArray
int (*BoneIndex)(void*, int) = nullptr;                    // RpHAnimIDGetIndex
int (*BlockIndex)(const char*) = nullptr;                  // CAnimManager::GetAnimationBlockIndex
void (*LoadAllRequested)(bool) = nullptr;
void (*IkLookAt)(void*, const char*, void*, void*, int, int, CVector*, bool, float, int, int, bool) = nullptr;
bool (*IkIsLooking)(void*, void*) = nullptr;
void (*IkAbort)(void*, void*, int) = nullptr;
void (*FacialRequest)(void*, int, int, int, int) = nullptr;  // CTaskComplexFacial::SetRequest
void* g_ikChainMan = nullptr;
uint8_t* g_blocks = nullptr;        // CAnimManager::ms_aAnimBlocks: 0x20 each, loaded at 0x10
void** g_objects = nullptr;         // CCutsceneMgr::ms_pCutsceneObjects
const int32_t* g_numObjects = nullptr;
const float* g_timeStep = nullptr;  // CTimer::ms_fTimeStep: 50 a second
const char* g_sceneName = nullptr;  // CCutsceneMgr::ms_cutsceneName: 8 bytes

bool Ready() {
    static bool tried = false, ok = false;
    if (tried) return ok;
    tried = true;
    using game::Fn;
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    UpdateRwMatrix = Fn<void (*)(void*)>("_ZN7CEntity14UpdateRwMatrixEv");
    BaseDistance = Fn<float (*)(void*)>("_ZN7CEntity40GetDistanceFromCentreOfMassToBaseOfModelEv");
    SetCurrentWeapon = Fn<void (*)(void*, int)>("_ZN4CPed16SetCurrentWeaponE11eWeaponType");
    ClumpAssociation = Fn<void* (*)(void*, const char*)>("_Z30RpAnimBlendClumpGetAssociationP7RpClumpPKc");
    SkinHierarchy = Fn<void* (*)(void*)>("_Z29GetAnimHierarchyFromSkinClumpP7RpClump");
    HierMatrices = Fn<float* (*)(void*)>("_Z30RpHAnimHierarchyGetMatrixArrayP16RpHAnimHierarchy");
    BoneIndex = Fn<int (*)(void*, int)>("_Z17RpHAnimIDGetIndexP16RpHAnimHierarchyi");
    BlockIndex = Fn<int (*)(const char*)>("_ZN12CAnimManager22GetAnimationBlockIndexEPKc");
    LoadAllRequested = Fn<void (*)(bool)>("_ZN10CStreaming22LoadAllRequestedModelsEb");
    IkLookAt = Fn<decltype(IkLookAt)>("_ZN16IKChainManager_c6LookAtEPcP4CPedP7CEntityiiP5RwV3dhfiih");
    IkIsLooking = Fn<bool (*)(void*, void*)>("_ZN16IKChainManager_c9IsLookingEP4CPed");
    IkAbort = Fn<void (*)(void*, void*, int)>("_ZN16IKChainManager_c11AbortLookAtEP4CPedi");
    FacialRequest = Fn<void (*)(void*, int, int, int, int)>("_ZN18CTaskComplexFacial10SetRequestEiiii");
    g_ikChainMan = (void*)game::Addr("g_ikChainMan");
    g_blocks = (uint8_t*)game::Addr("_ZN12CAnimManager14ms_aAnimBlocksE");
    g_objects = (void**)game::Addr("_ZN12CCutsceneMgr19ms_pCutsceneObjectsE");
    g_numObjects = (const int32_t*)game::Addr("_ZN12CCutsceneMgr18ms_numCutsceneObjsE");
    g_timeStep = (const float*)game::Addr("_ZN6CTimer12ms_fTimeStepE");
    g_sceneName = (const char*)game::Addr("_ZN12CCutsceneMgr15ms_cutsceneNameE");
    ok = GetPed && GetPedRef && FindPlayerPed && UpdateRwMatrix && BaseDistance && SetCurrentWeapon && ClumpAssociation &&
         SkinHierarchy && HierMatrices && BoneIndex && BlockIndex && LoadAllRequested && IkLookAt && IkIsLooking && IkAbort &&
         FacialRequest && g_ikChainMan && g_blocks && g_objects && g_numObjects && g_timeStep && g_sceneName;
    if (!ok) LOGW("Cutscene partner: a function of the game is missing, he walks the plain way");
    return ok;
}

uint32_t Mix(uint32_t a, uint32_t b) {  // a hash: the same draws in every game (the PC's)
    uint32_t h = a ^ (b * 0x9E3779B9u);
    h ^= h >> 16, h *= 0x85EBCA6Bu, h ^= h >> 13, h *= 0xC2B2AE35u, h ^= h >> 16;
    return h;
}

CVector PosOf(void* e) {
    auto* m = Field<uint8_t*>(e, 0x18);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(e, 0x08);
}
float Dist2D(const CVector& a, const CVector& b) { return std::hypot(a.x - b.x, a.y - b.y); }

// the IFP block of an act, asked for when it is not in memory (PED always is, ours is made in memory)
bool BlockReady(const char* name) {
    if (!strcasecmp(name, "PED")) return true;
    if (!strcasecmp(name, mocap::kBlock)) return mocap::Count() > 0;
    int i = BlockIndex(name);
    if (i < 0) return false;
    if (g_blocks[(size_t)i * 0x20 + 0x10]) return true;
    game::ModelReady(kIfpBase + i);
    return false;
}

// ---- who of the scene talks: the jaw moves against the head while a line is said (the PC's)
constexpr float kTalking = 0.05f;
struct Talk {
    float jaw[6] = {};
    float activity = 0;
    CVector head{};
    bool primed = false, seen = false;
};
std::map<void*, Talk> g_talk;
uint64_t g_talkAt = 0;

void* ClumpOf(void* e) {
    auto* c = e ? Field<uint8_t*>(e, kClump) : nullptr;
    return c && c[0] == 2 ? c : nullptr;
}

bool HeadAndJaw(void* e, CVector& head, float jaw[6]) {
    void* clump = ClumpOf(e);
    void* hier = clump ? SkinHierarchy(clump) : nullptr;
    auto* m = hier ? (uint8_t*)HierMatrices(hier) : nullptr;
    int h = m ? BoneIndex(hier, 5) : -1, j = m ? BoneIndex(hier, 5015) : -1;
    if (h < 0) return false;
    if (j < 0) j = BoneIndex(hier, 8);
    auto* H = (const float*)(m + (size_t)h * 0x40);  // RwMatrix rows: right, up, at, pos
    head = {H[12], H[13], H[14]};
    std::fill(jaw, jaw + 6, 0.0f);
    if (j < 0) return true;  // a face that never talks
    auto* J = (const float*)(m + (size_t)j * 0x40);
    for (int a = 0; a < 2; ++a)
        for (int b = 0; b < 3; ++b)
            jaw[a * 3 + b] = J[(1 + a) * 4] * H[b * 4] + J[(1 + a) * 4 + 1] * H[b * 4 + 1] + J[(1 + a) * 4 + 2] * H[b * 4 + 2];
    return true;
}

void* CutsceneCj() {
    if (void* hero = sceneHero ? sceneHero() : nullptr) return hero;
    int n = std::clamp(*g_numObjects, 0, 50);
    for (int i = 0; i < n; ++i)
        if (g_objects[i] && Field<int16_t>(g_objects[i], kModel) == 1) return g_objects[i];  // MODEL_CSPLAY
    return nullptr;
}

// ---- peds held in the scene
struct SceneAct {
    const char* scene;
    float from, to;
    const char* block;
    const char* anim;
    bool loop;
};
// what he does at a moment of a scene instead of the clips (the PC's kSceneActs: animation's time, s)
const SceneAct kSceneActs[] = {
    {"CAT_3", 11.8f, 14.2f, "PED", "handscower", false},          // Catalina at the door: he flinches with CJ
    {"W2_ALT", 0.0f, 1e6f, "COP_AMBIENT", "Coplook_loop", true},  // CJ and Woozie at the game: he watches, his arms crossed
};
const SceneAct* SceneActAt(float t) {
    for (const SceneAct& a : kSceneActs)
        if (!strncmp(g_sceneName, a.scene, 8) && t >= a.from && t < a.to) return &a;
    return nullptr;
}

struct Held {
    int handle = -1;
    bool placed = false;
    int stage = 0;  // 0 starting, 1 given a frame later, 2 playing
    uint32_t seed = 0, faceSlot = ~0u, turns = 0, clips = 0;
    float faceAt = -1, loopClock = -1;
    const char* clip = nullptr;
    const SceneAct* act = nullptr;
    bool walking = false;
    int turning = 0;
    const char* walk = nullptr;
    float lit = -1;
    float walkSpeed = 1, heading = 0, turnRate = 0;
    uint64_t speedAt = 0, checkedAt = 0, lookedAt = 0, talkSeenAt = 0;
    int weapon = -1;
    void* looking = nullptr;
    void* lastTalker = nullptr;
    bool lookOn = false, wasTalking = false;
};
std::map<void*, Held> g_held;

void LookAt(void* ped, const CVector& at) {
    static const char kPurpose[] = "coop partner";
    CVector p = at;
    IkLookAt(g_ikChainMan, kPurpose, ped, nullptr, 1500, -1, &p, true, 0.2f, 500, 3, true);
}
void StopLooking(void* ped) {
    if (IkIsLooking(g_ikChainMan, ped)) IkAbort(g_ikChainMan, ped, 400);
}
enum Face { FACE_CURIOUS = 2, FACE_CHEWING = 8 };  // eFacialExpression
void SetFace(void* ped, Face f, int ms) {
    void* intel = Field<void*>(ped, kIntel);
    void* task = intel ? Field<void*>(intel, 8 + 0x28 + 3 * 8) : nullptr;  // its tasks' secondary FACIAL_COMPLEX
    int type = task ? ((int (*)(void*))(*(void***)task)[5])(task) : -1;     // CTask::GetTaskType (+0x28)
    if (type == 305) FacialRequest(task, (int)f, ms, -1, 0);                // TASK_COMPLEX_FACIAL
}

// whom the partner looks at: who talks in front of it and a while after the line; otherwise CJ or the nearest one in
// front; now and then a glance at someone else (the PC's)
void* Attention(Held& h, void* ped, uint64_t now, float clock) {
    CVector me = PosOf(ped);
    float rot = Field<float>(ped, kRotation);
    CVector face{-std::sin(rot), std::cos(rot), 0.0f};
    std::vector<void*> front;
    for (auto& [e, t] : g_talk) {
        CVector d{t.head.x - me.x, t.head.y - me.y, 0.0f};
        float l = std::hypot(d.x, d.y);
        if (l > 0.5f && l < 15.0f && (d.x * face.x + d.y * face.y) > -0.2f * l) front.push_back(e);  // ~100 degrees
    }
    if (front.empty()) return nullptr;
    std::sort(front.begin(), front.end(), [](void* a, void* b) {  // the same order in every game
        int ma = Field<int16_t>(a, kModel), mb = Field<int16_t>(b, kModel);
        return ma != mb ? ma < mb : g_talk[a].head.x < g_talk[b].head.x;
    });
    void* target = nullptr;
    float best = kTalking;
    for (void* e : front)
        if (g_talk[e].activity > best) target = e, best = g_talk[e].activity;
    bool held = h.lastTalker && h.lastTalker != target && std::count(front.begin(), front.end(), h.lastTalker);
    if (held && g_talk[h.lastTalker].activity > kTalking * 0.6f && best < g_talk[h.lastTalker].activity * 1.5f) target = h.lastTalker;
    if (target) {
        h.lastTalker = target, h.talkSeenAt = now;
    } else if (h.lastTalker && now - h.talkSeenAt < 2500 && std::count(front.begin(), front.end(), h.lastTalker)) {
        target = h.lastTalker;
    } else if (void* cj = CutsceneCj(); cj && std::count(front.begin(), front.end(), cj)) {
        target = cj;
    } else {
        for (void* e : front)
            if (!target || Dist2D(g_talk[e].head, me) < Dist2D(g_talk[target].head, me)) target = e;
    }
    if (clock >= 0 && front.size() > 1) {  // a glance of a second at someone else, in some of every 6 s
        uint32_t slot = (uint32_t)(clock / 6000.0f), r = Mix(h.seed ^ 0x2545F491u, slot);
        float at = slot * 6000.0f + 1500.0f + (float)((r >> 8) % 3000);
        if (r % 100 < 30 && clock >= at && clock < at + 1200.0f) {
            void* other = front[(r >> 20) % front.size()];
            if (other != target) return other;
        }
    }
    return target;
}

constexpr float kClipBlend = 0.8f;  // s: the clips start and end in poses of their own
void NextClip(Held& h, float blend) {
    size_t n = mocap::Count();
    if (!n) return;
    uint32_t r = Mix(h.seed, ++h.clips);
    const char* c = mocap::Clip(r % n);
    if (c == h.clip) c = mocap::Clip(r % n + 1);
    h.clip = c;
    // TASK_PLAY_ANIM, once, holding its last frame until the next one takes over
    Cmd(0x0605).I(h.handle).S(c).S(mocap::kBlock).F(blend).I(0).I(0).I(0).I(1).I(-1).Run();
    h.checkedAt = NowMs();
}

// every frame while standing: the next clip over the end of this one, the head to the people of the scene, gum
void Live(void* ped, Held& h, float clock) {
    uint64_t now = NowMs();
    bool talking = h.lastTalker && g_talk.count(h.lastTalker) && g_talk[h.lastTalker].activity > kTalking;
    h.wasTalking = talking;
    void* as = h.stage == 2 && h.clip && !h.walking && !h.turning && !h.act ? ClumpAssociation(ClumpOf(ped), h.clip) : nullptr;
    if (as && game::anim::Time(as) >= game::anim::Total(game::anim::Hierarchy(as)) - kClipBlend) NextClip(h, 1.0f / kClipBlend);
    void* target = Attention(h, ped, now, clock);
    if (target != h.looking) {
        bool talks = target && g_talk[target].activity > kTalking;
        if (talks && Mix(h.seed, ++h.turns) % 100 < 50) SetFace(ped, FACE_CURIOUS, 1200);  // the brows up at a new voice
        h.looking = target;
    }
    if (!target) {
        if (h.lookOn) StopLooking(ped), h.lookOn = false;
    } else if (now - h.lookedAt > 200) {  // it follows the head as it moves
        LookAt(ped, g_talk[target].head);
        h.lookedAt = now, h.lookOn = true;
    }
    if (clock >= 0) {  // gum now and then: in a third of every 15 s
        uint32_t slot = (uint32_t)(clock / 15000.0f);
        if (slot != h.faceSlot) {
            uint32_t r = Mix(h.seed ^ 0x5F3759DFu, slot);
            h.faceSlot = slot;
            h.faceAt = r % 100 < 35 ? slot * 15000.0f + 2000.0f + (float)((r >> 8) % 8000) : -1.0f;
        }
        if (h.faceAt >= 0 && clock >= h.faceAt) h.faceAt = -1, SetFace(ped, FACE_CHEWING, 3500);
    }
}

// How he goes round (the PC's): eased in and out within `ease` seconds (a critically damped spring), no faster than a
// person turns
constexpr float kMostTurn = 2.5f, kEaseWalk = 0.15f, kEaseStand = 0.3f;
void EaseHeading(Held& h, float want, float ease) {
    float dt = *g_timeStep / 50.0f;
    if (dt <= 0.0f) return;
    float omega = 2.0f / ease, x = omega * dt, decay = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
    float full = std::remainder(want - h.heading, 6.2831853f), off = std::clamp(full, -kMostTurn * ease, kMostTurn * ease);
    float temp = (h.turnRate - omega * off) * dt;
    h.turnRate = (h.turnRate - omega * temp) * decay;
    h.heading += off + (temp - off) * decay;
}

constexpr size_t kGait = 2;         // one gait for him: this one goes at 1.06 m/s by itself, the pace of the ways
constexpr float kStepBlend = 2.5f;  // 1 / s: in and out of the walk and the turn
const char* TurnClip(int side) { return side > 0 ? "Turn_L" : "Turn_R"; }

int ActiveWeapon(void* ped) {
    int slot = Field<int8_t>(ped, kWeaponSlot);
    return slot >= 0 && slot < 13 ? Field<int32_t>(ped, kWeapons + slot * kWeaponSize) : 0;
}

void Place(void* ped, Held& h, const CVector& feet) {
    if (auto* m = Field<uint8_t*>(ped, 0x18)) {
        float c = std::cos(h.heading), s = std::sin(h.heading);
        *(CVector*)m = {c, s, 0.0f}, *(CVector*)(m + 0x10) = {-s, c, 0.0f}, *(CVector*)(m + 0x20) = {0.0f, 0.0f, 1.0f};
        *(CVector*)(m + 0x30) = {feet.x, feet.y, feet.z + BaseDistance(ped)};
        UpdateRwMatrix(ped);
    }
    Field<float>(ped, kRotation) = Field<float>(ped, kAimRotation) = h.heading;
    Field<uint32_t>(ped, kPedFlags) = (Field<uint32_t>(ped, kPedFlags) | 0x3u) & ~0x200u;  // standing, not in the air
    Field<uint64_t>(ped, kEntityFlags) |= 0x80;  // visible: cutscenes hide players
    if (void* cj = CutsceneCj()) Field<float>(ped, kLight) = Field<float>(cj, kLight);  // lit like CJ
}

// the PC's HoldMoving with HoldWay's thresholds: along the scene's way from its first slow steps
void HoldMoving(void* ped, Held& h, bool start, const Walker& w, float clock, const SceneAct* act) {
    constexpr float kStepsFrom = 0.15f, kStepsTo = 0.08f;
    if (start) {
        CVector f = w.feet;
        if ((Field<uint8_t>(ped, 0x585) & 1) && Field<void*>(ped, 0x708))  // in a vehicle: out first
            Cmd(0x0362).I(h.handle).F(f.x).F(f.y).F(f.z + 1.0f).Run();     // WARP_CHAR_FROM_CAR_TO_COORD
        Cmd(0x0792).I(h.handle).Run();       // CLEAR_CHAR_TASKS_IMMEDIATELY: what he did before the scene
        Cmd(0x04D7).I(h.handle).I(1).Run();  // FREEZE_CHAR_POSITION: moved by hand, not by physics
        h.seed = Mix(Mix((uint32_t)std::lround(f.x * 100.0f), (uint32_t)std::lround(f.y * 100.0f)), kModeWalk * 8u);
        h.stage = 0, h.walking = false, h.turning = 0, h.clip = nullptr, h.clips = 0, h.loopClock = -1, h.act = nullptr;
        h.heading = w.heading, h.turnRate = 0;
    }
    h.placed = true;
    bool moving = w.speed > (h.walking ? kStepsTo : kStepsFrom);
    // put somewhere else (a jump of the way, on a cut): he stands there facing as he should, no spin in the shot
    if (Dist2D(w.feet, PosOf(ped)) > 0.7f) h.heading = w.heading, h.turnRate = 0;
    EaseHeading(h, w.heading, moving ? kEaseWalk : kEaseStand);
    Place(ped, h, w.feet);
    // the small steps until the eased heading has got there
    int turning = moving ? 0 : w.turning ? w.turning : std::fabs(std::remainder(w.heading - h.heading, 6.2831853f)) > 0.1f ? h.turning : 0;
    if (moving || turning || (act && !BlockReady(act->block))) act = nullptr;
    if (h.stage == 0) {
        h.stage = 1;  // a task given in the frame he is first put here does not take (the PC's 05.11): a frame later
    } else if (h.stage == 1 || moving != h.walking || turning != h.turning || act != h.act) {
        bool stepped = h.walking || h.turning;
        h.walking = moving, h.turning = turning, h.stage = 2, h.act = act;
        if (moving) {
            h.walk = mocap::Walk(kGait), h.walkSpeed = mocap::WalkSpeed(kGait), h.speedAt = 0;
            Cmd(0x0605).I(h.handle).S(h.walk).S(mocap::kBlock).F(kStepBlend).I(1).I(0).I(0).I(0).I(-1).Run();  // TASK_PLAY_ANIM, looped
            h.checkedAt = NowMs();
        } else if (turning) {
            Cmd(0x0605).I(h.handle).S(TurnClip(turning)).S("PED").F(kStepBlend).I(1).I(0).I(0).I(0).I(-1).Run();
            h.checkedAt = NowMs();
        } else if (act) {
            Cmd(0x0605).I(h.handle).S(act->anim).S(act->block).F(4.0f).I(act->loop).I(0).I(0).I(!act->loop).I(-1).Run();
            h.clip = act->anim, h.checkedAt = NowMs();
            LOGD("Cutscene partner: %s/%s by the scene", act->block, act->anim);
        } else {
            NextClip(h, stepped ? kStepBlend : 1.0f / kClipBlend);  // out of a walk soon, or he treads on the spot
        }
    }
    uint64_t now = NowMs();
    if (h.walking && h.walkSpeed > 0.0f && now - h.speedAt > 100) {  // the steps as fast as the way goes
        h.speedAt = now;
        Cmd(0x0393).I(h.handle).S(h.walk).F(std::clamp(w.speed / h.walkSpeed, 0.2f, 1.8f)).Run();  // SET_CHAR_ANIM_SPEED
    }
    Live(ped, h, clock);
    // anything may end the animation: it starts again (the time read after Live: its next clip set checkedAt)
    if (uint64_t at = NowMs(); h.stage == 2 && at - h.checkedAt > (h.clips > 1 ? 500u : 150u)) {
        h.checkedAt = at;
        const char* playing = h.walking ? h.walk : h.turning ? TurnClip(h.turning) : h.clip;
        if (!playing || !Cmd(0x0611).I(h.handle).S(playing).Run()) h.stage = 0;  // IS_CHAR_PLAYING_ANIM
    }
}

}  // namespace

void Prepare(const char* cutscene) {
    if (!Ready() || !cutscene) return;
    // the map's animated objects of these scenes need their IFP (the PC's kMapBlocks: a building's LOD all through)
    static const struct {
        const char* scene;
        const char* block;
    } kMapBlocks[] = {{"STRAP1A", "LAW"}, {"STRAP4A", "LAW"}, {"SYND_3A", "SFSE"}, {"TRUTH_2", "COUNXREF"}, {"CRASV2A", "COUNXREF"},
                      {"CRASV2B", "COUNXREF"}};
    bool asked = false;  // a block not in memory yet: in now, before the cutscene's own requests
    for (const auto& b : kMapBlocks)
        if (!strcasecmp(cutscene, b.scene)) asked |= !BlockReady(b.block);
    for (const SceneAct& a : kSceneActs)
        if (!strcasecmp(cutscene, a.scene)) asked |= !BlockReady(a.block);
    if (asked) LoadAllRequested(false);
}

bool CanHold() { return Ready() && mocap::WalkCount() && mocap::Count() >= 2; }

bool Hold(void* ped, const Walker& w, const char* cutscene, float clockMs) {
    // the walk and the clips this game made (a game with full animation arrays has none): else the caller's plain way
    if (!ped || !CanHold() || !ClumpOf(ped)) return false;
    // another player's copy: in the scene's interior, not the one its game reports (before its cutscene starts there and
    // after it ends it is elsewhere, and a ped of another area is not drawn: the PC's)
    if (void* cj = ped != FindPlayerPed(-1) ? CutsceneCj() : nullptr) Field<int8_t>(ped, 0x4B) = Field<int8_t>(cj, 0x4B);
    Held& h = g_held[ped];
    int handle = GetPedRef(ped);
    bool start = !h.placed || h.handle != handle;
    h.handle = handle;
    if (h.lit < 0) h.lit = Field<float>(ped, kLight);  // its own light back at the end
    // empty hands in a scene; a player's ped picks the slot by the command and takes it in its own control, which a
    // scene holds: set at once too
    if (h.weapon < 0) h.weapon = ActiveWeapon(ped);
    if (ActiveWeapon(ped) != 0) {
        Cmd(0x01B9).I(handle).I(0).Run();  // SET_CURRENT_CHAR_WEAPON
        SetCurrentWeapon(ped, 0);
    }
    HoldMoving(ped, h, start, w, clockMs, SceneActAt(clockMs / 1000.0f));
    (void)cutscene;
    return true;
}

void UpdateTalk() {
    if (!Ready()) return;
    uint64_t now = NowMs();
    float keep = std::exp(-std::clamp((float)(now - g_talkAt), 1.0f, 200.0f) / 350.0f);
    g_talkAt = now;
    for (auto& [e, t] : g_talk) t.seen = false;
    int n = std::clamp(*g_numObjects, 0, 50);
    for (int i = 0; i < n; ++i) {
        void* o = g_objects[i];
        float jaw[6];
        CVector head;
        if (!o || !(Field<uint64_t>(o, kEntityFlags) & 0x80) || !HeadAndJaw(o, head, jaw)) continue;
        Talk& t = g_talk[o];
        float moved = 0;
        for (int k = 0; k < 6; ++k) moved += std::fabs(jaw[k] - t.jaw[k]);
        t.activity = t.activity * keep + (t.primed ? std::min(moved, 0.1f) : 0.0f);  // a cut makes the jaw jump
        std::copy(jaw, jaw + 6, t.jaw);
        t.head = head;
        t.primed = t.seen = true;
    }
    for (auto it = g_talk.begin(); it != g_talk.end();) it = it->second.seen ? std::next(it) : g_talk.erase(it);
}

void ReleaseAll() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    for (auto& [ped, h] : g_held) {
        if (!GetPed || GetPed(h.handle) != ped) continue;
        if (h.lookOn) StopLooking(ped);
        if (h.stage > 0) Cmd(0x0792).I(h.handle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY
        Cmd(0x04D7).I(h.handle).I(0).Run();              // FREEZE_CHAR_POSITION off
        if (h.lit >= 0) Field<float>(ped, kLight) = h.lit;  // the scene's light stayed till it got into a car (the PC's 02.11)
        Field<uint64_t>(ped, kEntityFlags) |= 0x80;
        // his gun back, if nothing else came to his hand
        bool inCar = (Field<uint8_t>(ped, 0x585) & 1) && Field<void*>(ped, 0x708);
        if (h.weapon > 0 && ped == me && Field<float>(ped, 0x6AC) > 0.0f && !inCar && ActiveWeapon(ped) == 0)
            for (int i = 0; i < 13; ++i)
                if (Field<int32_t>(ped, kWeapons + i * kWeaponSize) == h.weapon) {
                    Cmd(0x01B9).I(h.handle).I(h.weapon).Run();  // SET_CURRENT_CHAR_WEAPON
                    SetCurrentWeapon(ped, h.weapon);
                    break;
                }
    }
    g_held.clear();
    g_talk.clear();
}

}  // namespace coop::hostscenes::partner

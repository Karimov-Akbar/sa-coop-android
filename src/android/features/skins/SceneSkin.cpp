// The cutscene's CJ made of the skin the story's CJ wears (the PC's features/skins, Skins.cpp there), in this build:
//  * CCutsceneMgr::CreateCutsceneObject (its call from LoadCutsceneData_loading goes through the PLT) makes MODEL_CSPLAY
//    of that skin instead (SceneCjModel): our player's in our own cutscenes, the host's copy's in the host's cutscene
//    here. No skin: CSPLAY stays, dressed as its CJ (host-scenes dresses it as the host).
//  * The scene's animation of CJ is bound to bones by their places in CSPLAY (CAnimBlendStaticAssociation::Init made the
//    group's static association with CSPLAY's clump): 61 bones against a ped's 32, every arm and leg of a skin got
//    another bone's track (the PC's 11.11). CCutsceneMgr::SetCutsceneAnim (through the PLT too) gets the static
//    association bound anew to the skin's clump before the game copies it (FreeSequenceArray, Init: a track at its
//    bone's place, found by its number). The tracks of 301 and 302 are left out unless the skin is rigged as CJ: CJ's
//    are helpers at the upper arms, the others' lie on the chest.
//  * CCutsceneObject::PreRender (its vtable's slot, interposed) of that object: before the hierarchy's matrices
//    (CEntity::UpdateRpHAnim in it) the bones the scene does not move get the standing's pose (the face's 6-8, and 301,
//    302 of a skin not rigged as CJ: a bone no animation moves has no rotation at all, the jaw's rest is 111 degrees
//    from none), the jaw talks with the ped's FacTalk while the scene's CJ moves his (jaw1, 5015); after them a skin
//    rigged as CJ gets CSPLAY's shoulder turn (CPed::ShoulderBoneRotation, then m_bDontUpdateHierarchy, as the game does
//    for model 1).
//  Layout (this build): CEntity m_pRwObject 0x20, flags 0x28 (64 bits), model 0x32; the clump's CAnimBlendClumpData at
//  ClumpOffset: its frames' number 0x10, the frames 0x20, 0x20 bytes each (flags 0, the interpolated key frame 0x10: its
//  rotation first, the bone's number 0x18); a static association: its blend nodes' number 0x08, the sequences 0x10, the
//  hierarchy 0x18; a hierarchy's sequences 0x08 and their number 0x10; a sequence 0x10 bytes (the bone 0, flags 4, the
//  frames' number 6, the frames 8).
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "features/skins/Skins.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"

namespace coop::skins {

bool (*hostSceneHere)() = nullptr;

namespace {

using game::Field;

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
void* (*o_create)(int) = nullptr;
void (*o_setAnim)(const char*, void*) = nullptr;
void (*o_preRender)(void*) = nullptr;
void* (*GroupAnimation)(void*, const char*) = nullptr;  // CAnimBlendAssocGroup::GetAnimation
void (*FreeSequenceArray)(void*) = nullptr;
void (*StaticInit)(void*, void*, void*) = nullptr;      // CAnimBlendStaticAssociation::Init
void* (*FindBone)(void*, uint32_t) = nullptr;           // RpAnimBlendClumpFindBone
void (*ShoulderTurn)(void*) = nullptr;                  // CPed::ShoulderBoneRotation
uint32_t (*UppercaseKey)(const char*) = nullptr;
void* g_cutsceneGroup = nullptr;          // CCutsceneMgr::ms_cutsceneAssociations
const int32_t* g_clumpOffset = nullptr;   // ClumpOffset: the animation plugin's place in a clump
const int32_t* g_loadStatus = nullptr;    // CCutsceneMgr::ms_cutsceneLoadStatus
const bool* g_running = nullptr;          // CCutsceneMgr::ms_running

void* g_csCj = nullptr;       // the cutscene's CJ made of the skin
bool g_csShoulders = false;   // rigged as CJ: CSPLAY's shoulder turn
float g_talkTime = 0.0f;
uint64_t g_talkUntil = 0, g_faceMs = 0;

void* ClumpOf(void* entity) {
    auto* clump = entity ? Field<uint8_t*>(entity, 0x20) : nullptr;
    return clump && clump[0] == 2 ? clump : nullptr;  // rpCLUMP
}
uint8_t* ClumpData(void* clump) { return clump && g_clumpOffset ? Field<uint8_t*>(clump, *g_clumpOffset) : nullptr; }

}  // namespace

// MODEL_CSPLAY plays the story's CJ: in the host's cutscene here that is the host, whose copy wears its skin
int SceneCjModel() {
    void* cj = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (net::Net().Online() && !net::Net().IsHost() && hostSceneHere && hostSceneHere()) {
        int h = players::HandleOf(net::Net().HostId());
        cj = h >= 0 && GetPed ? GetPed(h) : nullptr;
    }
    int skin = cj ? Field<int16_t>(cj, 0x32) : 0;
    return skin > 0 && game::ModelType(skin) == 7 && game::ModelLoaded(skin) ? skin : 0;
}

namespace {

const uint8_t* SequenceOf(void* hier, uint32_t bone) {  // the hierarchy's sequence of that bone (by its number)
    auto* seqs = hier ? Field<const uint8_t*>(hier, 0x08) : nullptr;
    int n = hier ? Field<int16_t>(hier, 0x10) : 0;
    for (int i = 0; seqs && i < n; ++i) {
        const uint8_t* s = seqs + i * 0x10;
        if ((Field<uint16_t>(s, 0x04) & 0x10) && Field<uint16_t>(s, 0x00) == bone) return s;  // its bone's number is used
    }
    return nullptr;
}

// a sequence's rotation at t (s): its key frames hold the time from the one before (compressed: 1/4096 and 1/60 s)
bool RotationAt(const uint8_t* seq, float t, Quat& out) {
    uint16_t flags = seq ? Field<uint16_t>(seq, 0x04) : 0;
    int frames = seq ? Field<uint16_t>(seq, 0x06) : 0;
    auto* f = seq ? Field<const uint8_t*>(seq, 0x08) : nullptr;
    if (!f || !frames || !(flags & 1)) return false;
    bool packed = flags & 4, moves = flags & 2;
    size_t size = packed ? (moves ? 16 : 10) : (moves ? 32 : 20);
    auto key = [&](int i, Quat& q, float& dt) {
        const uint8_t* k = f + i * size;
        if (packed) {
            auto* s = (const int16_t*)k;
            q = {s[0] / 4096.0f, s[1] / 4096.0f, s[2] / 4096.0f, s[3] / 4096.0f}, dt = s[4] / 60.0f;
        } else {
            auto* v = (const float*)k;
            q = {v[0], v[1], v[2], v[3]}, dt = v[4];
        }
    };
    Quat prev;
    float at = 0.0f, dt = 0.0f;
    key(0, prev, at);
    out = prev;
    for (int i = 1; i < frames && t > at; ++i) {
        Quat q;
        key(i, q, dt);
        if (t <= at + dt && dt > 0.0f) {  // between the two, the short way round
            float u = (t - at) / dt, sign = prev.x * q.x + prev.y * q.y + prev.z * q.z + prev.w * q.w < 0.0f ? -1.0f : 1.0f;
            Quat r{prev.x + (q.x * sign - prev.x) * u, prev.y + (q.y * sign - prev.y) * u, prev.z + (q.z * sign - prev.z) * u,
                   prev.w + (q.w * sign - prev.w) * u};
            float len = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w);
            if (len > 0.0f) r = {r.x / len, r.y / len, r.z / len, r.w / len};
            out = r;
            return true;
        }
        at += dt, prev = q, out = q;
    }
    return true;
}

void* PedAnimation(const char* name) { return UppercaseKey ? game::anim::Find(0, UppercaseKey(name)) : nullptr; }  // ped.ifp

// the bones the scene's animation does not move, written into their interpolated key frames before the hierarchy's
// matrices are made of them; the standing's pose is the one these bones are bound in (checked on the PC)
void WriteFace(void* o) {
    uint8_t* data = ClumpData(ClumpOf(o));
    void* rest = PedAnimation("IDLE_stance");
    void* talk = PedAnimation("factalk");
    auto* frames = data ? Field<uint8_t*>(data, 0x20) : nullptr;
    int n = data ? Field<int32_t>(data, 0x10) : 0;
    for (int i = 0; frames && i < n; ++i) {
        uint8_t* fd = frames + i * 0x20;  // AnimBlendFrameData
        uint32_t bone = Field<uint32_t>(fd, 0x18);
        Quat q;
        bool talking = bone == 8 && talk && NowMs() < g_talkUntil;
        bool ours = (bone >= 6 && bone <= 8) || (!g_csShoulders && (bone == 301 || bone == 302));
        if (!ours || !RotationAt(SequenceOf(talking ? talk : rest, bone), talking ? g_talkTime : 0.0f, q)) continue;
        Field<uint8_t>(fd, 0x00) |= 0x02;  // the animation update leaves its rotation to us
        if (auto* key = Field<float*>(fd, 0x10)) key[0] = q.x, key[1] = q.y, key[2] = q.z, key[3] = q.w;
    }
}

// the scene's CJ talks while his jaw moves (jaw1, 5015): 1.7 degrees in 0.15 s, held a quarter of a second
void UpdateTalk() {
    float dt = std::clamp((float)(NowMs() - g_faceMs) / 1000.0f, 0.0f, 0.1f);
    g_faceMs = NowMs();
    void* clump = ClumpOf(g_csCj);
    void* a = clump ? game::anim::First(clump) : nullptr;
    const uint8_t* jaw = a ? SequenceOf(game::anim::Hierarchy(a), 5015) : nullptr;
    Quat now, before;
    float t = a ? game::anim::Time(a) : 0.0f;
    if (jaw && RotationAt(jaw, t, now) && RotationAt(jaw, std::max(0.0f, t - 0.15f), before)) {
        float dot = std::fabs(now.x * before.x + now.y * before.y + now.z * before.z + now.w * before.w);
        if (2.0f * std::acos(std::min(1.0f, dot)) > 0.03f) g_talkUntil = NowMs() + 250;
    }
    void* talk = PedAnimation("factalk");
    float total = talk ? game::anim::Total(talk) : 0.0f;
    g_talkTime = NowMs() < g_talkUntil && total > 0.0f ? std::fmod(g_talkTime + dt, total) : 0.0f;
}

void* H_create(int model) {
    int skin = model == 1 ? SceneCjModel() : 0;
    void* o = o_create(skin ? skin : model);
    if (model == 1) {
        g_csCj = skin ? o : nullptr;
        g_talkUntil = 0, g_talkTime = 0.0f, g_faceMs = NowMs();
        g_csShoulders = g_csCj && game::anim::ShoulderHelpers(ClumpOf(o));
        if (g_csCj) LOGI("Cutscene: its CJ made of the skin (model %d%s)", skin, g_csShoulders ? ", its shoulders turned as CJ's" : "");
    } else if (o == g_csCj) {
        g_csCj = nullptr;  // the place of a CJ deleted this very frame, given to an object of the next cutscene
    }
    return o;
}

void H_setAnim(const char* name, void* object) {
    void* clump = object && object == g_csCj ? ClumpOf(object) : nullptr;
    uint8_t* data = ClumpData(clump);
    void* tracks = data && name && g_cutsceneGroup ? GroupAnimation(g_cutsceneGroup, name) : nullptr;
    void* hier = tracks ? Field<void*>(tracks, 0x18) : nullptr;
    if (hier) {
        FreeSequenceArray(tracks);           // the places of CSPLAY's bones
        StaticInit(tracks, clump, hier);     // a new array, each track at its bone's place in this clump
        auto** seqs = Field<void**>(tracks, 0x10);
        int n = Field<int16_t>(tracks, 0x08), kept = 0;
        for (uint32_t bone : {301u, 302u}) {
            auto* fd = g_csShoulders ? nullptr : (uint8_t*)FindBone(clump, bone);
            long i = fd ? (long)((fd - Field<uint8_t*>(data, 0x20)) / 0x20) : -1;
            if (seqs && i >= 0 && i < n) seqs[i] = nullptr;
        }
        for (int i = 0; seqs && i < n; ++i) kept += seqs[i] != nullptr;
        LOGI("Cutscene: its CJ's animation bound to the skin's %d bones (%d tracks)", n, kept);
    }
    o_setAnim(name, object);
}

void H_preRender(void* o) {
    bool cj = o && o == g_csCj;
    if (cj) WriteFace(o);
    o_preRender(o);  // the hierarchy's matrices
    if (!cj || !g_csShoulders) return;
    if (void* clump = ClumpOf(o)) ShoulderTurn(clump);
    Field<uint64_t>(o, 0x28) |= 0x800000;  // m_bDontUpdateHierarchy: the turned shoulders stay this frame
}

}  // namespace

void* SceneHero() { return g_csCj; }

void InstallScenes() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GroupAnimation = Fn<void* (*)(void*, const char*)>("_ZN20CAnimBlendAssocGroup12GetAnimationEPKc");
    FreeSequenceArray = Fn<void (*)(void*)>("_ZN27CAnimBlendStaticAssociation17FreeSequenceArrayEv");
    StaticInit = Fn<void (*)(void*, void*, void*)>("_ZN27CAnimBlendStaticAssociation4InitEP7RpClumpP19CAnimBlendHierarchy");
    FindBone = Fn<void* (*)(void*, uint32_t)>("_Z24RpAnimBlendClumpFindBoneP7RpClumpj");
    ShoulderTurn = Fn<void (*)(void*)>("_ZN4CPed20ShoulderBoneRotationEP7RpClump");
    UppercaseKey = Fn<uint32_t (*)(const char*)>("_ZN7CKeyGen15GetUppercaseKeyEPKc");
    g_cutsceneGroup = (void*)game::Addr("_ZN12CCutsceneMgr23ms_cutsceneAssociationsE");
    g_clumpOffset = (const int32_t*)game::Addr("ClumpOffset");
    g_loadStatus = (const int32_t*)game::Addr("_ZN12CCutsceneMgr21ms_cutsceneLoadStatusE");
    g_running = (const bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    bool ok = FindPlayerPed && GetPed && GroupAnimation && FreeSequenceArray && StaticInit && FindBone && ShoulderTurn &&
              UppercaseKey &&
              g_cutsceneGroup && g_clumpOffset && g_loadStatus && g_running;
    // all three or none: an object made of a skin with CSPLAY's bindings has its limbs crossed
    if (!ok || !game::Hook("_ZN12CCutsceneMgr15SetCutsceneAnimEPKcP7CObject", (void*)H_setAnim, (void**)&o_setAnim) ||
        !game::Hook("_ZN15CCutsceneObject9PreRenderEv", (void*)H_preRender, (void**)&o_preRender) ||
        !game::Hook("_ZN12CCutsceneMgr20CreateCutsceneObjectEi", (void*)H_create, (void**)&o_create)) {
        LOGW("Skins: the cutscene's CJ stays CJ (a function of the game is missing)");
        return;
    }
    LOGI("Skins: the cutscene's CJ is made of the skin");
}

void UpdateScenes() {
    // forgotten only with the cutscene's data: ms_running comes up frames after its objects are made
    if (!g_loadStatus || *g_loadStatus == 0) g_csCj = nullptr;
    else if (g_csCj && g_running && *g_running) UpdateTalk();
}

}  // namespace coop::skins

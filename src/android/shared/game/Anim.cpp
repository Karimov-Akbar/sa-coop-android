#include "shared/game/Anim.h"

#include <cctype>
#include <utility>

#include "shared/game/AnimLegs.h"
#include "shared/game/Game.h"
#include "shared/game/Streaming.h"

namespace coop::game::anim {

namespace {
constexpr int kAssocHierarchy = 0x28, kAssocAmount = 0x30, kAssocDelta = 0x34, kAssocTime = 0x38, kAssocSpeed = 0x3C,
              kAssocFlags = 0x46;
constexpr int kHierSize = 0x28, kHierTotal = 0x18, kBlockSize = 0x20, kBlockLoaded = 0x10, kBlockFirst = 0x14,
              kBlockCount = 0x18, kIfpBase = 25575, kMaxAnimations = 2500;

void* (*FirstAssoc)(void*) = nullptr;
void* (*NextAssoc)(void*) = nullptr;
void (*SetCurrentTime)(void*, float) = nullptr;
void* (*GetAnimation)(uint32_t, const void*) = nullptr;
void* (*BlendHierarchy)(void*, void*, int, float) = nullptr;
bool (*ClumpIsInitialized)(void*) = nullptr;
void (*ClumpInit)(void*) = nullptr;
uint8_t* g_blocks = nullptr;      // CAnimManager::ms_aAnimBlocks
int32_t* g_numBlocks = nullptr;   // CAnimManager::ms_numAnimBlocks
uint8_t* g_animations = nullptr;  // CAnimManager::ms_aAnimations
void* (*FirstAtomic)(void*) = nullptr;
void* (*SkinOf)(void*) = nullptr;                 // RpSkinGeometryGetSkin
void* (*SkinHierarchy)(void*) = nullptr;          // GetAnimHierarchyFromSkinClump
const float* (*SkinToBone)(void*) = nullptr;      // RpSkinGetSkinToBoneMatrices
int (*SkinBones)(void*) = nullptr;                // RpSkinGetNumBones
int (*BoneIndex)(void*, int) = nullptr;           // RpHAnimIDGetIndex

uint8_t* Block(int i) { return g_blocks + i * kBlockSize; }
}  // namespace

bool Init() {
    FirstAssoc = Fn<void* (*)(void*)>("_Z35RpAnimBlendClumpGetFirstAssociationP7RpClump");
    NextAssoc = Fn<void* (*)(void*)>("_Z29RpAnimBlendGetNextAssociationP21CAnimBlendAssociation");
    SetCurrentTime = Fn<void (*)(void*, float)>("_ZN21CAnimBlendAssociation14SetCurrentTimeEf");
    GetAnimation = Fn<void* (*)(uint32_t, const void*)>("_ZN12CAnimManager12GetAnimationEjPK10CAnimBlock");
    BlendHierarchy = Fn<void* (*)(void*, void*, int, float)>("_ZN12CAnimManager14BlendAnimationEP7RpClumpP19CAnimBlendHierarchyif");
    ClumpIsInitialized = Fn<bool (*)(void*)>("_Z29RpAnimBlendClumpIsInitializedP7RpClump");
    ClumpInit = Fn<void (*)(void*)>("_Z20RpAnimBlendClumpInitP7RpClump");
    g_blocks = (uint8_t*)Addr("_ZN12CAnimManager14ms_aAnimBlocksE");
    g_numBlocks = (int32_t*)Addr("_ZN12CAnimManager16ms_numAnimBlocksE");
    g_animations = (uint8_t*)Addr("_ZN12CAnimManager14ms_aAnimationsE");
    // ShoulderHelpers' own: without them it says no (the turn is left out)
    FirstAtomic = Fn<void* (*)(void*)>("_Z14GetFirstAtomicP7RpClump");
    SkinOf = Fn<void* (*)(void*)>("RpSkinGeometryGetSkin");
    SkinHierarchy = Fn<void* (*)(void*)>("_Z29GetAnimHierarchyFromSkinClumpP7RpClump");
    SkinToBone = Fn<const float* (*)(void*)>("RpSkinGetSkinToBoneMatrices");
    SkinBones = Fn<int (*)(void*)>("RpSkinGetNumBones");
    BoneIndex = Fn<int (*)(void*, int)>("_Z17RpHAnimIDGetIndexP16RpHAnimHierarchyi");
    return FirstAssoc && NextAssoc && SetCurrentTime && GetAnimation && BlendHierarchy && ClumpIsInitialized && ClumpInit && g_blocks &&
           g_numBlocks && g_animations;
}

void* First(void* clump) { return clump && FirstAssoc ? FirstAssoc(clump) : nullptr; }
void* Next(void* a) { return NextAssoc(a); }
void* Hierarchy(void* a) { return Field<void*>(a, kAssocHierarchy); }
float& Amount(void* a) { return Field<float>(a, kAssocAmount); }
float& Delta(void* a) { return Field<float>(a, kAssocDelta); }
float Time(void* a) { return Field<float>(a, kAssocTime); }
float& Speed(void* a) { return Field<float>(a, kAssocSpeed); }
uint16_t& Flags(void* a) { return Field<uint16_t>(a, kAssocFlags); }
int16_t Group(void* a) { return Field<int16_t>(a, 0x1A); }
int16_t Id(void* a) { return Field<int16_t>(a, 0x44); }
void SetTime(void* a, float t) { SetCurrentTime(a, t); }
void FadeOut(void* a) {
    Delta(a) = -4.0f;
    Flags(a) |= F_AUTO_REMOVE;
}

float Total(void* h) { return Field<float>(h, kHierTotal); }
uint32_t NameKey(void* h) { return Field<uint32_t>(h, 0); }

// CAnimBlendHierarchy: its sequences at 0x08, their number at 0x10 (FindSequence, CalcTotalTime)
bool MovesLegs(void* h) { return h && SequencesMoveLegs(Field<const uint8_t*>(h, 0x08), Field<int16_t>(h, 0x10)); }

uint32_t BlockKeyOf(int block) {
    const char* s = (const char*)Block(block);
    uint32_t k = 2166136261u;
    for (int i = 0; i < 16 && s[i]; ++i) k = (k ^ (uint8_t)tolower((uint8_t)s[i])) * 16777619u;
    return k ? k : 1;
}

int BlockByKey(uint32_t key) {
    for (int b = 0; key && g_blocks && g_numBlocks && b < *g_numBlocks; ++b)
        if (BlockKeyOf(b) == key) return b;
    return -1;
}

const char* BlockName(int block) { return g_blocks && g_numBlocks && block >= 0 && block < *g_numBlocks ? (const char*)Block(block) : "-"; }

bool Loaded(int block) { return g_blocks && g_numBlocks && block >= 0 && block < *g_numBlocks && Block(block)[kBlockLoaded]; }

bool GroupReady(int group) {
    static auto* groups = (uint8_t**)Addr("_ZN12CAnimManager19ms_aAnimAssocGroupsE");
    static auto* count = (const int32_t*)Addr("_ZN12CAnimManager26ms_numAnimAssocDefinitionsE");
    if (!groups || !*groups || !count || group < 0 || group >= *count || !g_blocks) return false;
    uint8_t* g = *groups + group * 0x20;
    auto* block = *(uint8_t**)g;
    if (!block || !*(void**)(g + 0x08)) return false;  // its associations not made yet
    int index = (int)((block - g_blocks) / kBlockSize);
    if (Loaded(index)) return true;
    if (!Own(index)) ModelReady(kIfpBase + index);  // asked for: a later frame has it
    return false;
}

bool PedWalkSet(int group) {
    static auto* groups = (uint8_t**)Addr("_ZN12CAnimManager19ms_aAnimAssocGroupsE");
    static auto* count = (const int32_t*)Addr("_ZN12CAnimManager26ms_numAnimAssocDefinitionsE");
    static auto blockIndex = Fn<int (*)(const char*)>("_ZN12CAnimManager22GetAnimationBlockIndexEPKc");
    static int ped = blockIndex ? blockIndex("ped") : -1;
    if (!groups || !*groups || !count || group < 0 || group >= *count || !g_blocks || ped < 0) return false;
    uint8_t* g = *groups + group * 0x20;
    return *(uint8_t**)g == Block(ped) && *(void**)(g + 0x08) && Loaded(ped);
}

bool Locate(void* h, int& block) {
    if (!h || !g_animations || !g_blocks || !g_numBlocks) return false;
    intptr_t off = (intptr_t)h - (intptr_t)g_animations;
    if (off < 0 || off % kHierSize || off / kHierSize >= kMaxAnimations) return false;
    int idx = (int)(off / kHierSize);
    for (int b = 0; b < *g_numBlocks; ++b) {
        int first = Field<int32_t>(Block(b), kBlockFirst), n = Field<int32_t>(Block(b), kBlockCount);
        if (Block(b)[kBlockLoaded] && idx >= first && idx < first + n) {
            block = b;
            return true;
        }
    }
    return false;
}

bool g_own[256] = {};  // CAnimManager has 180 blocks
void MarkOwn(int block) {
    if (block >= 0 && block < 256) g_own[block] = true;
}
bool Own(int block) { return block >= 0 && block < 256 && g_own[block]; }

void* Find(int block, uint32_t key) {
    if (block < 0 || !g_numBlocks || block >= *g_numBlocks) return nullptr;
    if (!Block(block)[kBlockLoaded]) {
        if (!Own(block)) ModelReady(kIfpBase + block);  // asked for: a later frame has it
        return nullptr;
    }
    return GetAnimation(key, Block(block));
}

void* Blend(void* clump, void* h, uint16_t flags, float delta) {
    return clump && h ? BlendHierarchy(clump, h, (int)(flags & ~(F_BLOCK_REFERENCED | F_INDESTRUCTIBLE)), delta) : nullptr;
}

bool HasAnims(void* clump) { return clump && *(const uint8_t*)clump == 2 && ClumpIsInitialized && ClumpIsInitialized(clump); }

// the PC's ShoulderHelpers: a bone's origin is -pos in its skin-to-bone matrix's axes (RpAtomic's geometry 0x30)
bool ShoulderHelpers(void* clump) {
    if (!FirstAtomic || !SkinOf || !SkinHierarchy || !SkinToBone || !SkinBones || !BoneIndex) return false;
    void* atomic = clump ? FirstAtomic(clump) : nullptr;
    void* skin = atomic && Field<void*>(atomic, 0x30) ? SkinOf(Field<void*>(atomic, 0x30)) : nullptr;
    void* hier = skin ? SkinHierarchy(clump) : nullptr;
    const float* m = hier ? SkinToBone(skin) : nullptr;
    int bones = m ? SkinBones(skin) : 0;
    auto origin = [&](int bone, CVector& p) {
        int i = BoneIndex(hier, bone);  // the skin's bones are in the hierarchy's order
        if (i < 0 || i >= bones) return false;
        const float* r = m + i * 16;
        p = {-(r[12] * r[0] + r[13] * r[1] + r[14] * r[2]), -(r[12] * r[4] + r[13] * r[5] + r[14] * r[6]),
             -(r[12] * r[8] + r[13] * r[9] + r[14] * r[10])};
        return true;
    };
    CVector arm, breast;
    for (auto [a, b] : {std::pair{22, 301}, std::pair{32, 302}}) {
        if (!origin(a, arm) || !origin(b, breast)) return false;
        float dx = arm.x - breast.x, dy = arm.y - breast.y, dz = arm.z - breast.z;
        if (dx * dx + dy * dy + dz * dz > 0.0001f) return false;
    }
    return true;
}

void* Main(void* clump) {
    void *named = nullptr, *body = nullptr;
    for (void* a = First(clump); a; a = Next(a)) {
        int block = -1;
        if (Delta(a) < 0.0f || !Locate(Hierarchy(a), block)) continue;
        bool partial = (Flags(a) & F_PARTIAL) != 0;
        if (partial && (Group(a) >= 0 || (Flags(a) & (F_SECONDARY | F_INDESTRUCTIBLE)))) continue;
        void*& best = partial ? named : body;
        if (!best || Amount(a) > Amount(best)) best = a;
    }
    return named ? named : body;
}

bool ReadyClump(void* clump) {
    if (!clump || *(const uint8_t*)clump != 2) return false;  // an RpAtomic has nothing to move
    if (!ClumpIsInitialized(clump)) ClumpInit(clump);
    return true;
}

}  // namespace coop::game::anim

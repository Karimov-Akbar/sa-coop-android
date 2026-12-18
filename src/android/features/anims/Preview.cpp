// The windows' preview (the PC's features/anims/AnimPreview.cpp): our CJ's body, and for a pair the nearest other
// player's facing it, playing the chosen animation, or a ped model standing (the skins' window), in a picture of its own.
// A body is a copy of the ped's clump made as the game makes a ped's (CClumpModelInfo::CreateInstance: a bone hierarchy
// of its own with the skin's atomics pointed at it, the animation system on it), moved by the game's animation code and
// drawn into a camera texture by a RenderWare camera of ours, as CMirrors draws its buffer: right after
// CMirrors::BeforeMainRender in Idle, before the frame's camera begins. Nothing of it is in the world: no physics, no
// tasks, nobody else sees it. The camera is the world's for its lights only (a ped's lighting takes the world's lights).
// It keeps the bodies whole in the picture, whatever the pose, and draws them on a floor of their own with their shadows.
// This build's OpenGL draws into a texture upside down: the view window is turned over as CMirrors::BeforeMainRender turns
// the scene camera's (its y negated before the camera begins; CMirrors::RenderMirrorBuffer then reads the buffer with v 0
// on top), and the picture lies as a texture read from a file (ui::Image).
// Layouts (64-bit, read off this build's code): RwObject flags 0x02, its frame 0x08; RwFrame modelling 0x20; RwCamera
// frame buffer 0x80, depth buffer 0x88, view window 0x90; RwRaster depth 0x20; RpHAnimHierarchy flags 0, nodes 0x04,
// matrices 0x08, current animation 0x38; CAnimBlendClumpData::m_PedPosition 0x18 (at ClumpOffset of a clump);
// CBaseModelInfo::m_pRwObject 0x40; Scene: the world, the camera; RwIm3DVertex 36 bytes, its colour's bytes R, G, B, A
// (CBulletTraces::Render). Game thread.
#include "features/anims/Preview.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/skin/OwnSkins.h"
#include "features/anims/Anims.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Streaming.h"

namespace coop::anims {

namespace {

using game::Field;
namespace anim = game::anim;

constexpr float kView = 0.27f;   // the camera's view window: half its field's tangent (30 degrees, a portrait lens)
constexpr float kFill = 0.9f;    // how much of the picture the bodies take
constexpr float kRise = 0.2f;    // the camera's height over its distance: a little from above, the floor seen
constexpr float kFloor = -1.0f;  // the ground under a ped's middle: its collision box's bottom (CTempColModels' ped)
constexpr int kIfpBase = 25575, kModels = 20000, kRwObject = 0x20, kModel = 0x32;
constexpr int kGameRequired = 2;  // a request CStreaming::SetModelIsDeletable takes back (not KEEP_IN_MEMORY)

// The vehicles and the peds shown are asked for as a mission's. The showroom never showed Barracks, the Enforcer and the
// FBI Rancher (04.12.2026, a player's video): while nobody is wanted the game's streaming takes back every frame the
// game's request for the wanted levels' vehicles and peds (CStreaming::StreamVehiclesAndPeds, REA 0x3AF294: 427, 490,
// 433, 432, 488, 497 and SWAT, FBI, army; StreamCopModels the other cities' police), and SetModelIsDeletable drops a
// request of a model not yet loaded unless it is a mission's or KEEP_IN_MEMORY (0x3B5308, 0x3B538C). A mission's
// request it leaves alone, a loaded model too. The flag is taken back only where the preview took it (HoldModel: a
// script's or a copy's stays theirs).
// shortcut: a world reload takes every mission flag back (CStreaming::ReInit), the set keeps its models; the window is
// shut by then, a reload under an open preview would let a script's model go
std::set<int> g_held;
void Hold(int model) {
    if (game::HoldModel(model)) g_held.insert(model);
}
void Release(int model) {
    if (g_held.erase(model)) game::LetModelGo(model);
}

struct Vec {
    float x = 0, y = 0, z = 0;
    Vec operator+(const Vec& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec operator-(const Vec& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec operator*(float k) const { return {x * k, y * k, z * k}; }
    float Dot(const Vec& o) const { return x * o.x + y * o.y + z * o.z; }
    Vec Cross(const Vec& o) const { return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x}; }
    float Length() const { return std::sqrt(Dot(*this)); }
    float Length2D() const { return std::sqrt(x * x + y * y); }
    Vec Normalized() const {
        float l = Length();
        return l > 1e-6f ? *this * (1.0f / l) : Vec{0, 0, 1};
    }
};

struct RwMat {  // RwMatrix
    Vec right;
    uint32_t flags;
    Vec up;
    uint32_t pad1;
    Vec at;
    uint32_t pad2;
    Vec pos;
    uint32_t pad3;
};
static_assert(sizeof(RwMat) == 0x40);
constexpr uint32_t kOrthonormal = 3;  // rwMATRIXTYPEORTHONORMAL

struct ImVertex {  // RwIm3DVertex: taken lit as it is
    Vec pos, normal;
    uint32_t rgba;
    float u, v;
};
static_assert(sizeof(ImVertex) == 36);

float Wrap(float a) {
    while (a > 3.14159265f) a -= 6.2831853f;
    while (a < -3.14159265f) a += 6.2831853f;
    return a;
}

// the PC's colours are ARGB (Direct3D's), this build's vertices take the bytes R, G, B, A
uint32_t Rgba(uint32_t argb) { return (argb & 0xFF00FF00u) | ((argb >> 16) & 0xFFu) | ((argb & 0xFFu) << 16); }

struct Fns {
    void* (*findPlayerPed)(int);
    void* (*clumpClone)(void*);
    int (*clumpDestroy)(void*);
    void* (*forAllAtomics)(void*, void* (*)(void*, void*), void*);
    void* (*hierarchyOf)(void*);  // GetAnimHierarchyFromClump
    void* (*skinSetHierarchy)(void*, void*);
    void* (*removeAnimFromSkin)(void*, void*);  // AtomicRemoveAnimFromSkinCB
    void* (*createAnimation)(void*);           // RpAnimBlendCreateAnimationForHierarchy
    void* (*setCurrentAnim)(void*, void*);     // RtAnimInterpolatorSetCurrentAnim
    void (*clumpInit)(void*);                  // RpAnimBlendClumpInit
    const int32_t* clumpOffset;
    void (*updateAnimations)(void*, float, bool);
    void* (*updateMatrices)(void*);
    void (*shoulderTurn)(void*);  // CPed::ShoulderBoneRotation
    int (*boneIndex)(void*, int);
    int (*blockIndex)(const char*);
    uint32_t (*upperKey)(const char*);
    void (*requestModel)(int, int);
    void* (*cameraCreate)();
    int (*cameraDestroy)(void*);
    void* (*frameCreate)();
    int (*frameDestroy)(void*);
    void* (*rasterCreate)(int, int, int, int);
    int (*rasterDestroy)(void*);
    void* (*objectSetFrame)(void*, void*);
    void* (*setNear)(void*, float);
    void* (*setFar)(void*, float);
    void* (*setProjection)(void*, int);
    void* (*worldAddCamera)(void*, void*);
    void* (*worldRemoveCamera)(void*, void*);
    void* (*setViewWindow)(void*, const float*);
    void* (*cameraClear)(void*, const uint8_t*, int);
    void* (*beginUpdate)(void*);
    void* (*endUpdate)(void*);
    void* (*frameUpdateObjects)(void*);
    void (*setAmbient)(const float*);
    void (*setDirectional)(const float*);
    void (*removeExtraLights)(void*);
    void (*addExtraLight)(void*, float, float, float, float, float, float);
    void (*resetColours)();
    void** direct;  // pDirect
    void** scene;   // Scene: its world, its camera
    void* (*atomicRender)(void*);  // AtomicDefaultRenderCallBack
    int (*stateSet)(int, void*);
    int (*stateGet)(int, void*);
    void* (*textureCreate)(void*);
    int (*textureDestroy)(void*);
    void* (*im3dTransform)(void*, uint32_t, void*, uint32_t);
    int (*im3dRenderIndexed)(int, const uint16_t*, int);
    int (*im3dEnd)();
    void** infos;  // CModelInfo::ms_modelInfoPtrs
    void* (*atomicClone)(void*);
    void* (*atomicSetFrame)(void*, void*);
    int (*atomicDestroy)(void*);
    void (*infoAddRef)(void*);     // CBaseModelInfo::AddRef: the model and its txd stay while a copy of it is drawn
    void (*infoRemoveRef)(void*);
};
Fns G{};
bool g_ready = false;

void SetFrame(void* frame, const RwMat& m) {
    Field<RwMat>(frame, 0x20) = m;  // RwFrame::modelling
    G.frameUpdateObjects(frame);
}

RwMat Facing(const Vec& at, const Vec& pos) {  // a frame looking along `at`, its up as near the world's as can be
    RwMat m{};
    m.at = at.Normalized();
    Vec up = std::fabs(m.at.z) > 0.99f ? Vec{0, 1, 0} : Vec{0, 0, 1};
    m.right = up.Cross(m.at).Normalized();  // RenderWare's right of a camera is the picture's left
    m.up = m.at.Cross(m.right);
    m.pos = pos;
    m.flags = kOrthonormal;
    return m;
}

Vec Min(const Vec& a, const Vec& b) { return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)}; }
Vec Max(const Vec& a, const Vec& b) { return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}; }

Vec PosOf(void* e) {  // CPlaceable: its matrix 0x18 (the position at 0x30), else its placement 0x08
    auto* m = Field<uint8_t*>(e, 0x18);
    return m ? Field<Vec>(m, 0x30) : Field<Vec>(e, 0x08);
}

struct Body {
    void* clump = nullptr;
    void* hier = nullptr;  // its own RpHAnimHierarchy
    void* from = nullptr;  // the clump it is a copy of
    void* info = nullptr;  // the model info of that clump, referenced until the copy goes
    std::string playing;   // "block/anim" it plays, empty: standing
    void* anim = nullptr;  // that animation's hierarchy, blended on it
    bool shoulders = false;  // the skeleton has the bones CPed::ShoulderBoneRotation turns
    Vec lo, hi;              // where its bones are this frame
    Vec shift;               // where the root's walk goes, a ped's moving shift (nothing reads it)
};
Body g_body[2];
void* g_failedFrom = nullptr;  // a clump no body could be made of (logged once)
void* g_cam = nullptr;
void* g_tex = nullptr;       // the camera's picture as a texture (it owns the raster)
void* g_camWorld = nullptr;  // the world the camera was put into
int g_sizeW = 0, g_sizeH = 0;  // the picture's raster
bool g_camFailed = false;
const Emote* g_emote = nullptr;  // the emote asked for (null: standing)
int g_model = -1;                // the skins' window: that ped model standing instead of our CJ (-1: ours)
int g_heldModel = -1;            // the model asked for to show, let go when another is shown
int g_askedModel = -1;           // the shown model this preview had loaded (it was not in memory): the only one it lets go
std::set<int> g_askedBlocks;     // the IFP blocks this preview had loaded: let go once the window closes
float g_pixels = 0.0f;           // how big the window shows the picture
uint64_t g_wantMs = 0, g_lastMs = 0;
bool g_drawn = false;
float g_yaw = 0.45f;
// what the camera keeps in the picture: the bones' extent across it and up it the last moments, for that emote and turn
struct Seen {
    float x0, x1, y0, y1;
};
Seen g_seen{};
bool g_seenSet = false;
const Emote* g_seenFor = nullptr;
float g_seenYaw = 0.0f;
Vec g_camAt;  // where the camera looks and how far it stands, eased
float g_camDist = 0.0f;
bool g_camSet = false;
// the way the body faces once into an emote, the camera turned after it: animations made for other places in the game
// turn the body round
float g_face = 0.0f, g_faceTo = 0.0f;
uint64_t g_faceAtMs = 0;
// Where the picture's little world stands in the game's: by our player (the PC's, for a graphics mod's fog by distance)
Vec g_base;

// The thing in the hand (EmoteThing): a copy of its model's own object, put on our body's bone as the game's hold task
// puts the real one (CTaskSimpleHoldEntity::SetPedPosition: the bone's matrix, moved by the offset in its axes)
struct Thing {
    const Emote* emote = nullptr;
    int model = -1, bone = 0;
    float offset[3] = {0, 0, 0};
    void* obj = nullptr;  // the copy: an RpAtomic (an object's model), an RpClump (a weapon's)
    bool asked = false;   // its model asked for here, to be let go again
};
Thing g_thing;

// What this frame may have drawn already goes a few frames later: the windows let a body, a thing or the camera go in
// the HUD's draw, after the preview had drawn them in the same frame, and the game's render queue applies its commands
// after that (25.11: a heap header corrupted after quick changes of skins in the window, the game thread in
// RenderQueue::ApplyQueued and ES2Texture::Select; a guess, not seen happen).
struct Grave {
    uint64_t frame;
    std::function<void()> free;
};
std::vector<Grave> g_graves;
uint64_t g_frame = 0;  // PreviewUpdate's count
void Bury(std::function<void()> free) { g_graves.push_back({g_frame + 3, std::move(free)}); }
void DigUp(bool all) {
    for (size_t i = 0; i < g_graves.size();)
        if (all || g_graves[i].frame <= g_frame) {
            auto free = std::move(g_graves[i].free);
            g_graves.erase(g_graves.begin() + (long)i);
            free();
        } else {
            ++i;
        }
}

void FreeThing() {
    if (void* obj = g_thing.obj) {
        Bury([obj] {
            if (Field<uint8_t>(obj, 0) == 2) {
                G.clumpDestroy(obj);  // its frames with it
            } else {
                void* frame = Field<void*>(obj, 0x08);  // RwObject::parent
                G.atomicDestroy(obj);
                if (frame) G.frameDestroy(frame);
            }
        });
    }
    if (g_thing.asked) game::ModelNotNeeded(g_thing.model);
    g_thing = Thing{};
}

// that emote's thing, made once its model is in memory (asked for meanwhile); null: none to show
void* MakeThing(const Emote* e) {
    if (g_thing.emote != e) {
        FreeThing();
        g_thing.emote = e;
        g_thing.model = e ? EmoteThing(e->id, g_thing.bone, g_thing.offset) : -1;
    }
    if (g_thing.model < 0 || g_thing.obj) return g_thing.obj;
    if (!game::ModelLoaded(g_thing.model)) {
        if (!g_thing.asked) G.requestModel(g_thing.model, kGameRequired), g_thing.asked = true;
        return nullptr;
    }
    void* info = G.infos[g_thing.model];
    void* src = info ? Field<void*>(info, 0x40) : nullptr;  // CBaseModelInfo::m_pRwObject
    if (!src) return nullptr;
    if (Field<uint8_t>(src, 0) == 2) {
        g_thing.obj = G.clumpClone(src);
    } else {
        void* a = G.atomicClone(src);
        void* f = a ? G.frameCreate() : nullptr;
        if (a && f) {
            G.atomicSetFrame(a, f);
            g_thing.obj = a;
        } else if (a) {
            G.atomicDestroy(a);
        }
    }
    return g_thing.obj;
}

void* SetHierarchyCB(void* atomic, void* hier) {  // the game's SetHierarchyForSkinAtomic (CClumpModelInfo::SetClump)
    G.skinSetHierarchy(atomic, hier);
    return atomic;
}

void* RenderAtomicCB(void* atomic, void*) {
    if (Field<uint8_t>(atomic, 2) & 0x04) G.atomicRender(atomic);  // rpATOMICRENDER
    return atomic;
}

int PedBlock() {
    static int block = -1;
    if (block < 0) block = G.blockIndex("ped");
    return block;
}

// that block's animation, its block asked for while it loads (a request the window's close takes back)
void* AnimOf(int block, const char* name) {
    if (block < 0) return nullptr;
    if (!anim::Loaded(block)) {
        if (anim::Own(block)) return nullptr;  // a pack of ours not loaded: not a file of the game's IMG
        G.requestModel(kIfpBase + block, kGameRequired);
        g_askedBlocks.insert(block);
        return nullptr;
    }
    return anim::Find(block, G.upperKey(name));
}

void Stand(void* clump, float delta) {
    if (void* idle = AnimOf(PedBlock(), "IDLE_stance")) anim::Blend(clump, idle, anim::F_LOOPED, delta);
}

void FreeBody(Body& b) {
    if (void* c = b.clump) {
        if (void* data = Field<void*>(c, *G.clumpOffset)) Field<Vec*>(data, 0x18) = nullptr;  // the shift is the next body's
        Bury([c, info = b.info] {
            G.forAllAtomics(c, G.removeAnimFromSkin, nullptr);  // the animation made for it
            G.clumpDestroy(c);                                  // its blending data and their blocks' references
            if (info) G.infoRemoveRef(info);
        });
    }
    b = Body{};
}

// a copy of that clump: a ped's, or a model's (the skins' window, `info` its model's info)
bool MakeBody(Body& b, void* src, void* info = nullptr) {
    if (!src || Field<uint8_t>(src, 0) != 2) return false;  // rpCLUMP
    if (b.from == src && b.clump) return true;
    FreeBody(b);
    if (src == g_failedFrom) return false;
    void* c = G.clumpClone(src);
    if (!c) return false;
    void* h = G.hierarchyOf(c);  // the copy's own, from its frames
    if (!h) {
        G.clumpDestroy(c);
        g_failedFrom = src;
        LOGW("Preview: the body has no bone hierarchy");
        return false;
    }
    G.forAllAtomics(c, SetHierarchyCB, h);  // the copied skin had the original's
    void* animation = G.createAnimation(h);
    G.setCurrentAnim(Field<void*>(h, 0x38), animation);
    Field<int32_t>(h, 0x00) = 0x3000;  // rpHANIMHIERARCHYUPDATEMODELLINGMATRICES | rpHANIMHIERARCHYUPDATELTMS
    G.clumpInit(c);
    // the root as a ped's: its data points at a moving shift (CPed::SetModelIndex), so the root goes through the
    // velocity extraction. Without it an emote laid over the standing took the root's place from the sum of both
    // weights and a sitting CJ sank twice as deep (the PC's 03.11)
    if (void* data = Field<void*>(c, *G.clumpOffset)) Field<Vec*>(data, 0x18) = &b.shift;
    b.clump = c, b.hier = h, b.from = src;
    // 05.12.2026: a phone crashed in the render queue's draw after quick taps through the skins' window. A model the
    // game had loaded for its own peds has no reference of ours, and the streaming lets it and its txd go once its peds
    // are gone (CStreaming::RemoveLeastUsedModel takes those of no references) while the copy still draws. Referenced as
    // the game's entities reference theirs (a guess at the crash, not seen happen); an own skin's stays loaded too
    // (skin::Tick lets go only those of its own reference alone)
    if (info) G.infoAddRef(info), b.info = info;
    // turned as the game turns CJ's only on a skin rigged as his (on another skin the turn pulled the chest up)
    b.shoulders = anim::ShoulderHelpers(c);
    Stand(c, 1000.0f);
    return true;
}

// The body plays that animation looped (a held pose once, staying on its end) once its block is in memory, laid over the
// standing as a script's TASK_PLAY_ANIM lays it over a ped's (always partial): the bones it has none of keep the
// standing's (played whole, the jaw, the brows and the belly had nothing to take from: the PC's 03.11)
void PlayOn(Body& b, const char* block, const char* name, bool hold) {
    std::string key = block && name ? std::string(block) + "/" + name : "";
    if (key == b.playing) return;
    void* h = nullptr;
    if (!key.empty() && !(h = AnimOf(G.blockIndex(block), name))) return;  // tried again next frame
    for (void* a = anim::First(b.clump); a; a = anim::Next(a))
        if (b.anim && anim::Hierarchy(a) == b.anim && anim::Delta(a) >= 0.0f) anim::FadeOut(a);
    Stand(b.clump, 4.0f);
    if (h) anim::Blend(b.clump, h, (hold ? 0 : anim::F_LOOPED) | anim::F_PARTIAL, 4.0f);  // a held pose stays on its end
    b.anim = h;
    b.playing = key;
}

// The pictures our cameras draw into stay till the game ends, one of each size (06.12.2026). A camera texture raster is
// a render target in this build (_rwOpenGLRasterCreate, type 5: RQRenderTarget::Create, an FBO with its texture, a
// colour and a depth renderbuffer; REA). The game makes its mirror's once (CMirrors::CreateBuffer), and besides the
// raster destroy only emu_SetAltRenderTarget (a new size) and emu_ShutdownAltRenderTarget delete one (the callers of
// RQRenderTarget::Delete). The previews made one each time a window opened and deleted it 2 s after it closed, the
// showroom 24 more for its thumbnails. A Samsung phone (Xclipse, Android 16) crashed in its GL driver at one place three
// times, the showroom just used before two of them, once 77 s after its pictures were deleted: a guess at the crash,
// not seen happen. The depth rasters (type 1) and the cameras own no GL object, they come and go as before. Sizes: a
// body's 512 or 1024 square, a vehicle's 1024x512 or 2048x1024 (some 30 MB at most).
struct Picture {
    int w = 0, h = 0;
    void* raster = nullptr;
    void* tex = nullptr;  // it owns its raster
};
std::vector<Picture> g_pictures;

void* ScreenRaster(int w, int h);

// that size's picture, made the first time it is asked for; none: null
const Picture* KeptPicture(int w, int h) {
    for (const Picture& p : g_pictures)
        if (p.w == w && p.h == h) return &p;
    void* raster = ScreenRaster(w, h);
    void* tex = raster ? G.textureCreate(raster) : nullptr;
    if (!tex) {
        if (raster) G.rasterDestroy(raster);
        return nullptr;
    }
    g_pictures.push_back({w, h, raster, tex});
    return &g_pictures.back();
}

void FreeCamera() {
    g_drawn = false;
    if (!g_cam) return;
    void *cam = g_cam, *world = g_camWorld;
    g_cam = g_tex = g_camWorld = nullptr;
    Bury([cam, world] {
        if (world && world == G.scene[0]) G.worldRemoveCamera(world, cam);  // a new game's world has none of it
        void* frame = Field<void*>(cam, 0x08);  // RwObject::parent
        G.objectSetFrame(cam, nullptr);
        if (frame) G.frameDestroy(frame);
        Field<void*>(cam, 0x80) = nullptr;  // the picture stays (KeptPicture)
        if (void* z = std::exchange(Field<void*>(cam, 0x88), nullptr)) G.rasterDestroy(z);
        G.cameraDestroy(cam);
    });
}

// a camera of ours in the world with a depth buffer of that size; its picture's raster set by the caller (null: none)
void* NewCamera(int w, int h, void** zOut) {
    void* world = G.scene[0];
    void* screen = G.scene[1] ? Field<void*>(G.scene[1], 0x80) : nullptr;  // the frame's camera's raster
    int depth = screen ? Field<int32_t>(screen, 0x20) : 0;                 // its depth, as CMirrors::CreateBuffer takes
    void* cam = world && screen ? G.cameraCreate() : nullptr;
    void* frame = cam ? G.frameCreate() : nullptr;
    void* z = frame ? G.rasterCreate(w, h, depth, 1) : nullptr;  // rwRASTERTYPEZBUFFER
    if (!z) {
        if (frame) G.frameDestroy(frame);
        if (cam) G.cameraDestroy(cam);
        return nullptr;
    }
    G.objectSetFrame(cam, frame);
    Field<void*>(cam, 0x88) = z;  // RwCamera::zBuffer
    G.setNear(cam, 0.3f);
    G.setFar(cam, 40.0f);
    G.setProjection(cam, 1);  // rwPERSPECTIVE
    G.worldAddCamera(world, cam);
    *zOut = z;
    return cam;
}

void* ScreenRaster(int w, int h) {  // a picture a camera of ours draws into, as CMirrors::CreateBuffer makes its own
    void* screen = G.scene[1] ? Field<void*>(G.scene[1], 0x80) : nullptr;
    return screen ? G.rasterCreate(w, h, Field<int32_t>(screen, 0x20), 5) : nullptr;  // rwRASTERTYPECAMERATEXTURE
}

// w x h: powers of two (a body's square, a vehicle's showroom twice as wide as tall)
bool MakeCamera(int w, int h) {
    void* world = G.scene[0];
    if (g_cam && g_sizeW == w && g_sizeH == h && g_camWorld == world) return true;
    FreeCamera();
    if (g_camFailed) return false;
    void* z = nullptr;
    void* cam = world ? NewCamera(w, h, &z) : nullptr;
    const Picture* picture = cam ? KeptPicture(w, h) : nullptr;
    if (!picture) {
        if (cam) {
            G.worldRemoveCamera(world, cam);
            void* frame = Field<void*>(cam, 0x08);
            G.objectSetFrame(cam, nullptr);
            if (frame) G.frameDestroy(frame);
            Field<void*>(cam, 0x88) = nullptr;
            G.rasterDestroy(z);
            G.cameraDestroy(cam);
        }
        g_camFailed = true;
        LOGW("Preview: its camera could not be made (%dx%d)", w, h);
        return false;
    }
    Field<void*>(cam, 0x80) = picture->raster;  // RwCamera::frameBuffer
    g_cam = cam, g_tex = picture->tex, g_sizeW = w, g_sizeH = h, g_camWorld = world;
    LOGI("Preview: camera made (%dx%d, %d pictures kept)", w, h, (int)g_pictures.size());
    return true;
}
// a body's: a power of two near twice the side the window shows, each pixel there takes about four of ours
bool MakeCamera() {
    int size = g_pixels <= 362.0f ? 512 : 1024;
    return MakeCamera(size, size);
}

void FreeCar();
void FreeThumbs();
void FreeAll() {
    FreeCar();
    FreeBody(g_body[0]);
    FreeBody(g_body[1]);
    FreeThing();
    FreeCamera();
    g_seenSet = g_camSet = false;
}

// where the body's bones are: their matrices are the world's (the hierarchy's LTMs), the skin reaches a little past them
void Bones(Body& b) {
    b.lo = {1e9f, 1e9f, 1e9f}, b.hi = {-1e9f, -1e9f, -1e9f};
    int n = Field<int32_t>(b.hier, 0x04);   // numNodes
    auto* m = Field<RwMat*>(b.hier, 0x08);  // pMatrixArray
    for (int i = 0; m && i < n; ++i) b.lo = Min(b.lo, m[i].pos), b.hi = Max(b.hi, m[i].pos);
}

// a soft spot on the floor: `argb` in its middle fading to nothing at the rim (the floor a ped stands on, else floorZ),
// or to `rim` (the showroom's floor, as grey as its wall's foot there)
void Spot(float x, float y, float rx, float ry, uint32_t argb, float floorZ = 1e9f, uint32_t rim = 0) {
    constexpr int kRim = 32;
    ImVertex v[kRim + 2]{};
    uint16_t index[kRim * 3];
    if (floorZ == 1e9f) floorZ = kFloor + g_base.z;
    if (!rim) rim = argb & 0x00FFFFFFu;
    v[0].pos = {x, y, floorZ};
    v[0].rgba = Rgba(argb);
    for (int i = 0; i <= kRim; ++i) {
        float a = 6.2831853f * (float)i / kRim;
        v[i + 1].pos = {x + std::cos(a) * rx, y + std::sin(a) * ry, floorZ};
        v[i + 1].rgba = Rgba(rim);
    }
    for (int i = 0; i < kRim; ++i) index[i * 3] = 0, index[i * 3 + 1] = (uint16_t)(i + 1), index[i * 3 + 2] = (uint16_t)(i + 2);
    // no matrix: the vertices are the world's; a list of triangles, as the game's own (CBulletTraces::Render)
    if (G.im3dTransform(v, kRim + 2, nullptr, 8 | 16)) {  // rwIM3D_VERTEXXYZ | rwIM3D_VERTEXRGBA
        G.im3dRenderIndexed(3, index, kRim * 3);           // rwPRIMTYPETRILIST
        G.im3dEnd();
    }
}

// The render states ours set, back as they were after: the frame's drawing does not set each of them again.
// The textures repeat (rwRENDERSTATETEXTUREADDRESS WRAP): this build gives a texture its GL wrap as its raster is set, clamped
// when that state is CLAMP and repeated otherwise, both ways alike (_rwOpenGLSetRenderState and its NoExtras one, REA), and
// the frame's own drawing sets WRAP in DefinedState only after our place. Under the CLAMP the frame's 2D drawing had left,
// a model mapped past 0..1 (SFR8's and many of the game's own peds, v from -1 to 0) took the edge row of its texture for
// all of it: stripes down the body, a black face (06.12.2026). Back in the other order, the raster last: the frame's
// raster gets its wrap from the frame's own state again.
struct States {
    // rwRENDERSTATETEXTURERASTER, TEXTUREADDRESS, ZTESTENABLE, SHADEMODE, ZWRITEENABLE, SRCBLEND, DESTBLEND,
    // VERTEXALPHAENABLE, FOGENABLE, CULLMODE
    static constexpr int kWhich[] = {1, 2, 6, 7, 8, 10, 11, 12, 14, 20};
    static constexpr int kCount = sizeof(kWhich) / sizeof(kWhich[0]);
    uintptr_t was[kCount] = {};
    static void Set(int state, uintptr_t value) { G.stateSet(state, (void*)value); }
    States() {
        for (int i = 0; i < kCount; ++i) G.stateGet(kWhich[i], &was[i]);
        // the floor's first: no texture, its colours' alpha blended, the depth tested but not written; no fog, no
        // culling (the turned view window turns the triangles' winding), the colours smooth across a triangle
        const uintptr_t ours[kCount] = {0, 1, 1, 2, 0, 5, 6, 1, 0, 1};
        for (int i = 0; i < kCount; ++i) Set(kWhich[i], ours[i]);
    }
    ~States() {
        for (int i = kCount - 1; i >= 0; --i) Set(kWhich[i], was[i]);
    }
};

// The lights a ped or a vehicle is drawn with: a warm one from near the camera above, a cool one from behind on the other
// side for the outline, a fill everywhere. The frame's own lights come back as it goes.
struct Lights {
    void* world = G.scene[0];
    void* direct = *G.direct;
    void* frame = nullptr;
    RwMat saved{};
    uint8_t flags = 0;
    bool ok = false;
    // bright: the showroom's, a vehicle on a light floor
    explicit Lights(float yaw, bool bright = false) {
        frame = direct ? Field<void*>(direct, 0x08) : nullptr;
        if (!frame || !world) return;
        saved = Field<RwMat>(frame, 0x20);
        flags = Field<uint8_t>(direct, 0x02);
        const float fill[4] = {0.5f, 0.52f, 0.56f, 1.0f}, key[4] = {0.85f, 0.8f, 0.72f, 1.0f};  // RwRGBAReal
        const float fillB[4] = {0.62f, 0.64f, 0.68f, 1.0f}, keyB[4] = {0.95f, 0.92f, 0.86f, 1.0f};
        G.setAmbient(bright ? fillB : fill);
        G.setDirectional(bright ? keyB : key);
        Field<uint8_t>(direct, 0x02) = 1;  // rpLIGHTLIGHTATOMICS
        Vec lamp = g_camAt + Vec{std::sin(yaw + 0.4f), std::cos(yaw + 0.4f), 0.7f} * g_camDist;
        SetFrame(frame, Facing(g_camAt - lamp, lamp));
        Vec rim = Vec{std::sin(yaw - 2.0f), std::cos(yaw - 2.0f), 0.5f}.Normalized();  // toward it
        G.removeExtraLights(world);  // none left of the frame's
        G.addExtraLight(world, rim.x, rim.y, rim.z, 0.35f, 0.45f, 0.6f);
        ok = true;
    }
    ~Lights() {
        if (!ok) return;
        G.removeExtraLights(world);
        Field<uint8_t>(direct, 0x02) = flags;
        SetFrame(frame, saved);
        G.resetColours();
    }
};

// ---------------------------------------------------------------- a vehicle (the cheats' showroom, 30.11 and 01.12.2026)
// A vehicle model's instance made as the game makes a vehicle's (CVehicleModelInfo::CreateInstance: the clump with its
// wheels and its chosen extras), its damaged parts hidden as a new vehicle has them (atomics of the DAM state, the
// visibility plugin's id bit 0x02), drawn as CVehicle::SetupRender draws one: the colours asked for set on its materials
// (SetVehicleColour, SetEditableMaterials, reset after), no paintjob (ms_pRemapTexture null meanwhile).
// Its parts' render callbacks are the game's (CVisibilityPlugins::RenderVehicle*CB): past ms_cullCompsDist they leave
// out the parts facing away from the game's camera, by gVehicleDistanceFromCamera and gAngleWithHorizontal that
// SetupVehicleVariables takes from the game's camera (ms_pCameraPosn) to the clump. Ours is another camera: after it the
// distance is set to nothing, and each part is drawn (REA, RenderVehicleHiDetailCB of this build).
// The parts with alpha (the glass, a door with its window, an ambulance's box) the game sorts into the frame's alpha
// list for later (RenderVehicleHiDetailAlphaCB and its big vehicle's and boat's); while the preview draws they are kept
// back and drawn after the body, the farthest first, writing their depth as the game's alpha list does. Drawn without
// it (30.11) the far side of a part showed through its near side: the ambulance had no roof on its box and no doors.
// Its size: the vertices of the parts it draws through their frames (RpAtomic +0x30 its geometry, RpGeometry +0x1C their
// count and +0xA0 its morph targets, the first one's vertices at +0x18: RpAtomicSetGeometry and
// RpMorphTargetCalcBoundingSphere of this build) where they are in memory. This build lets them go once a geometry is
// on the GPU (01.12: measured by the parts' bounding spheres instead, the hull's radius half the vehicle's length every
// way, the vehicle stood small and high over a floor far under it). Without them: its collision box (CBaseModelInfo
// +0x30, the box at 0x00 and 0x0C), and the parts that reach past it by their spheres, whose radius is their size: the
// wheels (frames named wheel...), the rotors and the propellers (static_rotor, static_rotor2, static_prop: a main
// rotor's blades round its hub, across by the sphere and up by a little). The collision sphere alone was smaller than a
// bike (30.11: the picture cut the front wheel off).
// The showroom (the cheats window's "All vehicles"): a light floor with the vehicle's reflection in it (the vehicle drawn
// again upside down under the floor, the floor partly see-through over it), a wall behind it as grey at its foot as the
// floor's rim, the camera round it at the distance that keeps it whole from any side. Thumbnails of the list: the same,
// smaller, one a frame into pictures of their own (kThumbs kept, the longest unseen one drawn over).
struct CarFns {
    void* (*createInstance)(void*);
    void (*setColour)(void*, uint8_t, uint8_t, uint8_t, uint8_t);
    void (*setEditable)(void*);
    void (*resetEditable)(void*);
    void (*setupVariables)(void*);
    int (*atomicId)(void*);
    void* (*clumpRender)(void*);
    void** remapTexture;
    float* distance;                     // gVehicleDistanceFromCamera
    void* (*frameLTM)(void*);            // RwFrameGetLTM
    const float* (*worldSphere)(void*);  // RpAtomicGetWorldBoundingSphere: its centre, its radius
    const char* (*frameName)(void*);     // GetFrameNodeName (the frame plugin's name of the model's node)
};
CarFns C{};
bool g_carReady = false;
struct Car {
    void* clump = nullptr;
    int model = -1;
    Vec lo, hi;  // its drawn parts' extent about its frame
};
Car g_carBody;
int g_car = -1;        // the vehicle model shown instead of a body (-1: none)
int g_carAsked = -1;   // the shown model this preview had loaded: the only one it lets go
uint8_t g_carColour[4] = {};
float g_picW = 0, g_picH = 0, g_fitX = 0.8f, g_fitY = 0.8f;  // the page's picture and the part of it the vehicle takes
uint64_t g_turnedMs = 0;  // a finger turned it last: it turns by itself a while after
bool g_carDrawing = false;
std::vector<void*> g_glass;

constexpr float kCarView = 0.36f;  // the showroom's lens: half its field's tangent up the picture (40 degrees)
constexpr float kCarRise = 0.3f;   // the sine of the camera's look down at it
constexpr float kCarYaw = -0.75f;  // a new one seen from its front left
// the studio's greys (ARGB): the wall's top, the wall's foot and the floor's rim (and the picture's ground), the floor
// under the vehicle (its alpha: how little of the reflection shows through)
constexpr uint32_t kWallTop = 0xFFE9ECEF, kWallFoot = 0xFFB3B9C0, kFloorMid = 0xCCDADEE3;

using AlphaCB = void* (*)(void*);
AlphaCB o_alpha = nullptr, o_alphaBig = nullptr, o_alphaBoat = nullptr;
void* KeepGlass(void* atomic, AlphaCB original) {
    if (!g_carDrawing) return original(atomic);
    g_glass.push_back(atomic);
    return atomic;
}
void* H_alpha(void* a) { return KeepGlass(a, o_alpha); }
void* H_alphaBig(void* a) { return KeepGlass(a, o_alphaBig); }
void* H_alphaBoat(void* a) { return KeepGlass(a, o_alphaBoat); }

// The rotors' and the propellers' moving discs (their callbacks RenderHeliRotorAlphaCB, RenderHeliTailRotorAlphaCB,
// RpAtomic +0x70: SetAtomicRenderCallback of this build) are hidden as a standing aircraft has them: their callbacks put
// them into the frame's alpha list, which the game's frame draws where our place is, in its own world
void* g_rotorCB = nullptr;
void* g_tailRotorCB = nullptr;
void* HideDamagedCB(void* atomic, void*) {
    int id = C.atomicId(atomic);
    uint8_t& flags = Field<uint8_t>(atomic, 2);  // RwObject flags: rpATOMICRENDER 0x04
    void* cb = Field<void*>(atomic, 0x70);       // RpAtomic::renderCallBack
    if ((id & 0x02) || (cb && (cb == g_rotorCB || cb == g_tailRotorCB))) flags &= (uint8_t)~0x04;  // ATOMIC_IS_DAM_STATE
    else if (id & 0x01) flags |= 0x04;                                                              // ATOMIC_IS_OK_STATE
    return atomic;
}

// its colours: the model's variation `which` (CVehicleModelInfo +0x638 the first ones, +0x640 the second, +0x648, +0x650,
// +0x658 how many: ChooseVehicleColour of this build); black as a model without any makes its vehicles
int Variations(void* info) {
    int n = info ? Field<uint8_t>(info, 0x658) : 0;
    return n >= 0 && n <= 8 ? n : 0;
}
void VariationOf(void* info, int which, uint8_t out[4]) {
    int n = Variations(info);
    which = n ? std::clamp(which, 0, n - 1) : 0;
    for (int k = 0; k < 4; ++k) out[k] = n ? Field<uint8_t>(info, 0x638 + k * 8 + which) : 0;
}

// the clump's frame (RwObject::parent) at our place, as its model faces (its Y forward); mirrored: upside down under the
// floor at floorZ, its reflection
void PlaceCar(const Car& car, bool mirrored, float floorZ = 0.0f) {
    RwMat m{};
    m.right = {1, 0, 0}, m.up = {0, 1, 0}, m.at = {0, 0, mirrored ? -1.0f : 1.0f};
    m.pos = mirrored ? Vec{g_base.x, g_base.y, 2.0f * floorZ - g_base.z} : g_base;
    m.flags = mirrored ? 0 : kOrthonormal;  // a reflection is not a turn
    void* frame = Field<void*>(car.clump, 0x08);
    SetFrame(frame, m);
    C.frameLTM(frame);  // its parts' matrices for this place now, the wheels' frames under it with them
}

struct ShapeOf {
    Vec base, lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
    int byVertices = 0, bySpheres = 0;
};
void* ShapeCB(void* atomic, void* data) {
    auto& s = *(ShapeOf*)data;
    if (!(Field<uint8_t>(atomic, 2) & 0x04)) return atomic;  // not drawn: a damaged state
    void* geometry = Field<void*>(atomic, 0x30);
    void* frame = Field<void*>(atomic, 0x08);
    int n = geometry ? Field<int32_t>(geometry, 0x1C) : 0;
    auto* targets = geometry ? Field<uint8_t*>(geometry, 0xA0) : nullptr;
    const Vec* v = targets ? Field<const Vec*>(targets, 0x18) : nullptr;
    const auto* m = frame ? (const RwMat*)C.frameLTM(frame) : nullptr;
    auto take = [&s](const Vec& p, float r) {
        s.lo = Min(s.lo, p - Vec{r, r, r});
        s.hi = Max(s.hi, p + Vec{r, r, r});
    };
    if (v && m && n > 0 && n < 100000) {
        for (int i = 0; i < n; ++i) take(m->right * v[i].x + m->up * v[i].y + m->at * v[i].z + m->pos - s.base, 0.0f);
        ++s.byVertices;
        return atomic;
    }
    const char* name = frame && C.frameName ? C.frameName(frame) : nullptr;
    const float* sphere = name ? C.worldSphere(atomic) : nullptr;
    if (!sphere) return atomic;
    Vec c = Vec{sphere[0], sphere[1], sphere[2]} - s.base;
    float r = sphere[3];
    if (!strncmp(name, "wheel", 5) || strstr(name, "rotor2") || strstr(name, "prop")) {  // round it every way
        take(c, r);
    } else if (strstr(name, "rotor")) {  // a main rotor: its blades round its hub, flat
        s.lo = Min(s.lo, c - Vec{r, r, 0.3f});
        s.hi = Max(s.hi, c + Vec{r, r, 0.3f});
    }
    ++s.bySpheres;
    return atomic;
}

// that model's instance at our place once the model is in memory (asked for meanwhile, `asked` noting it); false meanwhile
bool MakeCar(Car& car, int model, int& asked) {
    void* info = model >= 0 && model < kModels ? G.infos[model] : nullptr;
    if (!info) return false;
    if (car.clump && car.model == model) return true;
    if (!game::ModelLoaded(model)) {
        if (asked != model) Hold(model), asked = model;  // in the background
        return false;
    }
    void* c = C.createInstance(info);
    if (!c || Field<uint8_t>(c, 0) != 2) return false;  // rpCLUMP
    G.forAllAtomics(c, HideDamagedCB, nullptr);
    car.clump = c, car.model = model;
    PlaceCar(car, false);
    ShapeOf s;
    s.base = g_base;
    G.forAllAtomics(c, ShapeCB, &s);
    if (s.bySpheres || s.lo.x > s.hi.x) {  // parts without their vertices: the collision box for the body
        void* col = Field<void*>(info, 0x30);
        s.lo = Min(s.lo, col ? Field<Vec>(col, 0x00) : Vec{-1, -2.5f, -1});
        s.hi = Max(s.hi, col ? Field<Vec>(col, 0x0C) : Vec{1, 2.5f, 1});
    }
    car.lo = s.lo, car.hi = s.hi;
    LOGD("Showroom: model %d measured %.2f x %.2f x %.2f m (%d parts by their vertices, %d without)", model, s.hi.x - s.lo.x,
         s.hi.y - s.lo.y, s.hi.z - s.lo.z, s.byVertices, s.bySpheres);
    return true;
}

void FreeCarOf(Car& car) {
    if (void* c = car.clump) Bury([c] { G.clumpDestroy(c); });
    car = Car{};
}
void FreeCar() { FreeCarOf(g_carBody); }

void LetCarGo() {
    int asked = std::exchange(g_carAsked, -1);
    if (asked >= 0 && asked == g_car) Release(asked);  // a car of it holds it while it stands
}

// How far the camera stands for the vehicle to fit within the view's half tangents tx (across) and ty (up) from any turn
// of it: its extent's corners swept round (a cylinder as wide as their reach from its middle, as tall as it), seen from
// `rise` (the sine of the look down) above
float FitDistance(float reach, float halfZ, float rise, float tx, float ty) {
    float fall = std::sqrt(1.0f - rise * rise), need = 0.0f;
    for (int i = 0; i < 48; ++i) {
        float t = 6.2831853f * (float)i / 48.0f, across = reach * std::sin(t), toward = reach * std::cos(t);
        for (float h : {-halfZ, halfZ}) {
            float up = h * fall - toward * rise, near = toward * fall + h * rise;
            need = std::max({need, std::fabs(across) / tx + near, std::fabs(up) / ty + near});
        }
    }
    return need * 1.03f;  // between the samples
}

// the parts as the game draws them, for our camera at `eye`: the glass (the alpha ones) after the body, the farthest first
void DrawParts(void* clump, const Vec& eye) {
    C.setupVariables(clump);
    *C.distance = 0.0f;  // as near to the game's camera as can be: every part drawn, none culled by its side
    g_glass.clear();
    g_carDrawing = true;
    C.clumpRender(clump);
    g_carDrawing = false;
    std::vector<std::pair<float, void*>> far;
    for (void* a : g_glass) {
        const float* s = C.worldSphere(a);
        far.push_back({s ? (Vec{s[0], s[1], s[2]} - eye).Length() : 0.0f, a});
    }
    g_glass.clear();
    std::sort(far.begin(), far.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (auto& [d, a] : far) G.atomicRender(a);
}

// the studio's wall behind the vehicle as the camera looks: upright, `room` from its middle across the view, its foot on
// the floor as grey as the floor's rim, lighter up
void Wall(const Vec& mid, const Vec& flat, float room, float floorZ, float halfW, float height) {
    Vec side{-flat.y, flat.x, 0.0f};
    Vec foot = mid - flat * room;
    foot.z = floorZ;
    ImVertex v[4]{};
    v[0].pos = foot - side * halfW, v[1].pos = foot + side * halfW;
    v[2].pos = v[1].pos + Vec{0, 0, height}, v[3].pos = v[0].pos + Vec{0, 0, height};
    v[0].rgba = v[1].rgba = Rgba(kWallFoot), v[2].rgba = v[3].rgba = Rgba(kWallTop);
    const uint16_t index[6] = {0, 1, 2, 0, 2, 3};
    if (G.im3dTransform(v, 4, nullptr, 8 | 16)) {  // rwIM3D_VERTEXXYZ | rwIM3D_VERTEXRGBA
        G.im3dRenderIndexed(3, index, 6);           // rwPRIMTYPETRILIST
        G.im3dEnd();
    }
}

// The studio and that vehicle (none: the studio alone, while its model loads) into the camera's picture, the camera round
// it at `yaw` with the view window's half tangents viewX, viewY, the vehicle within fitX, fitY of them
bool ShowCar(const Car& car, void* info, const uint8_t colour[4], void* cam, float viewX, float viewY, float fitX, float fitY,
             float yaw) {
    Vec lo = car.clump ? car.lo : Vec{-1.0f, -2.5f, -1.0f}, hi = car.clump ? car.hi : Vec{1.0f, 2.5f, 0.5f};
    Vec mid = g_base + (lo + hi) * 0.5f, half = (hi - lo) * 0.5f;
    float reach = std::max(0.5f, std::sqrt(half.x * half.x + half.y * half.y));
    float dist = FitDistance(reach, half.z, kCarRise, viewX * fitX, viewY * fitY);
    float fall = std::sqrt(1.0f - kCarRise * kCarRise);
    Vec flat{std::sin(yaw), std::cos(yaw), 0.0f}, back = flat * fall + Vec{0, 0, kCarRise};
    Vec eye = mid + back * dist;
    float floorZ = g_base.z + lo.z, room = reach * 4.0f + 4.0f, wallAway = dist + room;
    SetFrame(Field<void*>(cam, 0x08), Facing(mid - eye, eye));
    G.setFar(cam, wallAway * 1.6f + 10.0f);
    float window[2] = {viewX, viewY};
    G.setViewWindow(cam, window);
    Field<float>(cam, 0x94) = -Field<float>(cam, 0x94);  // turned over, as for a body
    g_camAt = mid, g_camDist = dist;                     // the lights take them
    Lights lights(yaw, true);
    if (!lights.ok) return false;
    const uint8_t ground[4] = {(uint8_t)(kWallFoot >> 16), (uint8_t)(kWallFoot >> 8), (uint8_t)kWallFoot, 0xFF};  // RwRGBA
    G.cameraClear(cam, ground, 3);  // rwCAMERACLEARIMAGE | rwCAMERACLEARZ
    if (!G.beginUpdate(cam)) return false;
    {
        States states;
        Wall(mid, flat, room, floorZ, wallAway * viewX * 1.4f, (eye.z - floorZ) + wallAway * viewY * 2.0f);
        void* remap = nullptr;
        if (car.clump) {
            remap = std::exchange(*C.remapTexture, nullptr);
            C.setColour(info, colour[0], colour[1], colour[2], colour[3]);
            C.setEditable(car.clump);
            // the reflection: under the floor, upside down, writing its depth (the vehicle over the floor is nearer
            // along every line of sight that meets both)
            PlaceCar(car, true, floorZ);
            States::Set(8, 1), States::Set(12, 0);
            DrawParts(car.clump, eye);
            States::Set(8, 0), States::Set(12, 1);
            PlaceCar(car, false);
        }
        // the floor over it, lighter under the vehicle, its shadow on it. The vehicle's materials set their own states:
        // the floor's again (01.12: the last material's texture stayed set, the floor and whole thumbnails took its colour)
        States::Set(1, 0), States::Set(8, 0), States::Set(10, 5), States::Set(11, 6), States::Set(12, 1), States::Set(20, 1);
        Spot(mid.x, mid.y, room, room, car.clump ? kFloorMid : (kFloorMid | 0xFF000000u), floorZ, kWallFoot);
        if (car.clump) {
            Spot(mid.x, mid.y, half.x + 0.3f, half.y + 0.3f, 0x8C000000, floorZ + 0.01f);
            States::Set(8, 1), States::Set(12, 0);  // the vehicle writes its depth, blends where its materials ask
            DrawParts(car.clump, eye);
            C.resetEditable(car.clump);
            *C.remapTexture = remap;
        }
    }
    G.endUpdate(cam);
    return true;
}

void DrawCar() {
    void* me = G.findPlayerPed(-1);
    void* info = g_car >= 0 && g_car < kModels ? G.infos[g_car] : nullptr;
    int w = g_picW > 1100.0f ? 2048 : 1024;  // twice as wide as tall, near the size the window shows it
    if (!me || !info || !MakeCamera(w, w / 2)) return;
    Vec here = PosOf(me);
    if (!g_camSet || (here - g_base).Length() > 50.0f) g_base = here + Vec{0, 0, 2.5f}, g_camSet = true;
    if (g_carBody.model != g_car) FreeCar();
    if (!MakeCar(g_carBody, g_car, g_carAsked) && !game::ModelLoaded(g_car) && g_carAsked == g_car) Hold(g_car);
    float dt = std::clamp((float)(NowMs() - g_lastMs) / 1000.0f, 0.0f, 0.1f);
    g_lastMs = NowMs();
    if (NowMs() - g_turnedMs > 1500) g_yaw = Wrap(g_yaw + dt * 0.3f);  // a slow turn on its stand
    float viewX = kCarView * g_picW / std::max(1.0f, g_picH);
    g_drawn = ShowCar(g_carBody, info, g_carColour, g_cam, viewX, kCarView, g_fitX, g_fitY, g_yaw);
}

// ---------------------------------------------------------------- the thumbnails
struct Thumb {
    int model = -1;
    void* tex = nullptr;  // it owns its raster
    void* raster = nullptr;
    uint64_t used = 0;    // the frame it was last shown in
};
constexpr int kThumbs = 24, kThumbW = 256, kThumbH = 128;
std::vector<Thumb> g_thumbs;
std::vector<int> g_thumbAsks;  // this frame's asks, the first first
Car g_thumbCar;
int g_thumbAsked = -1;  // the model asked for for a thumbnail (it was not in memory): let go once drawn
int g_thumbWant = -1;   // the one being made, since when
uint64_t g_thumbWantMs = 0;
// models whose thumbnail did not come (not loaded in 4 s, not drawn) -> since when: after the others, once in memory
// (the big view loaded it) or 10 s later. Left out till closed, the chosen Coastguard and helicopters past the fourth
// stayed names for good (02.12)
std::map<int, uint64_t> g_thumbFailed;
void* g_thumbCam = nullptr;
void* g_thumbZ = nullptr;
void* g_thumbWorld = nullptr;

Thumb* FindThumb(int model) {
    for (Thumb& t : g_thumbs)
        if (t.model == model) return &t;
    return nullptr;
}

void LetThumbGo() {
    int asked = std::exchange(g_thumbAsked, -1);
    if (asked < 0) return;
    if (asked == g_car) {
        if (g_carAsked != asked) g_carAsked = asked;  // the shown vehicle's now: it lets it go
        return;
    }
    Release(asked);
}

void FreeThumbCamera() {
    if (!g_thumbCam) return;
    void *cam = g_thumbCam, *z = g_thumbZ, *world = g_thumbWorld;
    g_thumbCam = g_thumbZ = g_thumbWorld = nullptr;
    Bury([cam, z, world] {
        if (world && world == G.scene[0]) G.worldRemoveCamera(world, cam);
        void* frame = Field<void*>(cam, 0x08);
        G.objectSetFrame(cam, nullptr);
        if (frame) G.frameDestroy(frame);
        Field<void*>(cam, 0x80) = nullptr;
        Field<void*>(cam, 0x88) = nullptr;
        if (z) G.rasterDestroy(z);
        G.cameraDestroy(cam);
    });
}

bool MakeThumbCamera() {
    void* world = G.scene[0];
    if (g_thumbCam && g_thumbWorld == world) return true;
    FreeThumbCamera();
    if (g_camFailed || !world) return false;
    g_thumbCam = NewCamera(kThumbW, kThumbH, &g_thumbZ);
    g_thumbWorld = world;
    return g_thumbCam != nullptr;
}

// The pictures stay with their models (06.12.2026, render targets kept as KeptPicture's): the showroom opened again
// shows those at once
void FreeThumbs() {
    FreeCarOf(g_thumbCar);
    LetThumbGo();
    g_thumbAsks.clear();
    g_thumbFailed.clear();
    g_thumbWant = -1;
    FreeThumbCamera();
}

// a picture for another thumbnail: a new one, else the one longest unseen (not in the last frames: the render queue may
// still draw it)
Thumb* PlaceForThumb() {
    if ((int)g_thumbs.size() < kThumbs) {
        void* raster = ScreenRaster(kThumbW, kThumbH);
        void* tex = raster ? G.textureCreate(raster) : nullptr;
        if (!tex) {
            if (raster) G.rasterDestroy(raster);
            return nullptr;
        }
        g_thumbs.push_back({-1, tex, raster, 0});
        return &g_thumbs.back();
    }
    Thumb* oldest = nullptr;
    for (Thumb& t : g_thumbs)
        if (t.used + 4 < g_frame && (!oldest || t.used < oldest->used)) oldest = &t;
    if (oldest) oldest->model = -1;
    return oldest;
}

// the first thumbnail asked for this frame that has no picture yet: its model asked for, drawn once in memory
void DrawThumb() {
    // 01.12: one that never came stopped the strip, every thumbnail after it stayed a name
    int want = -1;
    for (int m : g_thumbAsks)
        if (!FindThumb(m) && !g_thumbFailed.count(m)) {
            want = m;
            break;
        }
    for (int m : g_thumbAsks) {
        auto it = want < 0 && !FindThumb(m) ? g_thumbFailed.find(m) : g_thumbFailed.end();
        if (it != g_thumbFailed.end() && (game::ModelLoaded(m) || NowMs() - it->second > 10000)) {
            want = m, g_thumbWant = -1;  // its 4 s from now
            g_thumbFailed.erase(it);
        }
    }
    g_thumbAsks.clear();
    if (g_thumbCar.model != want) FreeCarOf(g_thumbCar);
    if (g_thumbAsked >= 0 && g_thumbAsked != want) LetThumbGo();  // scrolled past while it loaded
    if (want != g_thumbWant) g_thumbWant = want, g_thumbWantMs = NowMs();
    void* info = want >= 0 && want < kModels ? G.infos[want] : nullptr;
    if (!info || !g_camSet || !MakeThumbCamera()) return;
    bool failed = NowMs() - g_thumbWantMs > 4000;
    if (!MakeCar(g_thumbCar, want, g_thumbAsked)) {
        if (!game::ModelLoaded(want)) Hold(want);  // again, should anything have dropped it
        if (failed) g_thumbFailed[want] = NowMs(), LetThumbGo(), LOGD("Showroom: no thumbnail of model %d, it did not load", want);
        return;
    }
    bool ok = false;
    if (Thumb* t = PlaceForThumb()) {
        uint8_t colour[4];
        VariationOf(info, 0, colour);
        Field<void*>(g_thumbCam, 0x80) = t->raster;  // RwCamera::frameBuffer
        ok = ShowCar(g_thumbCar, info, colour, g_thumbCam, kCarView * kThumbW / kThumbH, kCarView, 0.92f, 0.86f, kCarYaw);
        Field<void*>(g_thumbCam, 0x80) = nullptr;
        if (ok) t->model = want, t->used = g_frame;
    }
    if (!ok && failed) g_thumbFailed[want] = NowMs(), LOGD("Showroom: no thumbnail of model %d, it was not drawn", want);
    FreeCarOf(g_thumbCar);
    LetThumbGo();
}

// a ped model's own clump, the one its peds are copies of; asked for while it loads
void* ModelClump(int model) {
    void* info = model >= 0 && model < kModels ? G.infos[model] : nullptr;
    if (!info) return nullptr;
    if (!game::ModelLoaded(model)) {
        if (skin::IsOwn(model)) return nullptr;
        Hold(model);  // in the background
        g_askedModel = model;
        return nullptr;
    }
    void* clump = Field<void*>(info, 0x40);  // CBaseModelInfo::m_pRwObject
    return clump && Field<uint8_t>(clump, 0) == 2 ? clump : nullptr;
}

void LetModelGo() {
    void* me = G.findPlayerPed(-1);
    int held = std::exchange(g_heldModel, -1);
    bool ours = std::exchange(g_askedModel, -1) == held;
    // only the model this preview loaded: one the game had loaded itself (the first ped of the men's tab, male01, is the
    // game's from its start; the PC's crash 0x749B7B of 12.11 and 15.11) stays. Not the worn one, not an own skin either.
    if (held > 0 && ours && !skin::IsOwn(held) && (!me || Field<int16_t>(me, kModel) != held)) Release(held);
}

void LetBlocksGo() {
    const Emote* playing = Playing();
    int keep = playing ? G.blockIndex(playing->block) : -1, keepOut = playing && playing->outBlock ? G.blockIndex(playing->outBlock) : -1;
    for (int b : g_askedBlocks)
        if (b != keep && b != keepOut && b != PedBlock()) game::ModelNotNeeded(kIfpBase + b);
    g_askedBlocks.clear();
}

void Draw() {
    if (g_car >= 0) return g_carReady ? DrawCar() : void();
    void* me = G.findPlayerPed(-1);
    void* src = me ? Field<void*>(me, kRwObject) : nullptr;
    if (g_model >= 0) {
        if (g_heldModel != g_model) LetModelGo(), g_heldModel = g_model;
        src = ModelClump(g_model);
    }
    if (!me || !src || !MakeCamera() || !MakeBody(g_body[0], src, g_model >= 0 ? G.infos[g_model] : nullptr)) return;
    G.setFar(g_cam, 40.0f);  // a vehicle's took it farther
    // taken when the picture is framed anew (the camera jumps then anyway), and again once our player is far from it
    Vec here = PosOf(me);
    if (!g_camSet || (here - g_base).Length() > 50.0f) {
        g_base = here + Vec{0, 0, 2.5f};
        g_camSet = g_seenSet = false;
    }
    const Emote* e = g_model < 0 ? g_emote : nullptr;
    bool pair = e && e->kind == PAIR;
    if (pair) {
        // the other player's body: its copy here, the nearest one; ours again while there is none
        void* other = players::NearestCopy(here.x, here.y, here.z);
        void* clump = other ? Field<void*>(other, kRwObject) : nullptr;
        if (!MakeBody(g_body[1], clump ? clump : src)) pair = false;
    } else {
        FreeBody(g_body[1]);
    }
    int bodies = pair ? 2 : 1;
    bool hold = e && (e->flags & HOLD);
    PlayOn(g_body[0], e ? e->block : nullptr, e ? e->main : nullptr, hold);
    if (pair) PlayOn(g_body[1], e->block, e->other ? e->other : e->main, hold);

    float dt = std::clamp((float)(NowMs() - g_lastMs) / 1000.0f, 0.0f, 0.1f);
    g_lastMs = NowMs();
    // ours faces the camera; a pair faces each other across it, as far apart as they will stand
    float half = pair ? e->apart * 0.5f : 0.0f;
    Vec lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
    for (int i = 0; i < bodies; ++i) {
        Body& b = g_body[i];
        Vec forward = pair ? Vec{i == 0 ? 1.0f : -1.0f, 0, 0} : Vec{0, 1, 0};
        RwMat m{};
        m.up = forward;  // a ped's forward is its Y
        m.at = {0, 0, 1};
        m.right = forward.Cross(m.at);
        m.pos = Vec{pair ? (i == 0 ? -half : half) : 0.0f, 0, 0} + g_base;
        m.flags = kOrthonormal;
        SetFrame(Field<void*>(b.clump, 0x08), m);  // the clump's frame (RwObject::parent)
        G.updateAnimations(b.clump, dt, true);
        G.updateMatrices(b.hier);
        // CJ's skin has bones between the clavicles and the upper arms no animation moves: the game turns them after each
        // update (CPed::PreRender, CCutsceneObject). Without it the shoulders stuck out as boxes (the PC's 03.11)
        if (b.shoulders) G.shoulderTurn(b.clump);
        Bones(b);
        lo = Min(lo, b.lo), hi = Max(hi, b.hi);
    }
    if (lo.x > hi.x) return;
    // the thing on our body's hand (no pair's emote has one, nor the skins' window)
    void* thing = !pair && g_model < 0 ? MakeThing(e) : nullptr;
    if (thing) {
        int i = G.boneIndex(g_body[0].hier, g_thing.bone);
        auto* m = Field<RwMat*>(g_body[0].hier, 0x08);  // the bones' matrices, in the picture's world
        if (i < 0 || !m) {
            thing = nullptr;
        } else {
            RwMat at = m[i];
            at.pos = at.pos + at.right * g_thing.offset[0] + at.up * g_thing.offset[1] + at.at * g_thing.offset[2];
            SetFrame(Field<void*>(thing, 0x08), at);  // the atomic's frame, the clump's
        }
    }

    // where it faces: forward of the line from its right thigh to its left one, taken once 0.4 s into the emote (a dance
    // that spins does not turn the camera with it)
    if (g_seenFor != e || !g_seenSet) g_faceAtMs = NowMs() + 400;
    if (g_faceAtMs && NowMs() >= g_faceAtMs) {
        g_faceAtMs = 0;
        auto* m = Field<RwMat*>(g_body[0].hier, 0x08);
        int l = G.boneIndex(g_body[0].hier, 41), r = G.boneIndex(g_body[0].hier, 51);
        Vec fwd = m && l >= 0 && r >= 0 ? (m[l].pos - m[r].pos).Cross({0, 0, 1}) : Vec{0, 1, 0};
        if (fwd.Length2D() > 0.01f) g_faceTo = std::atan2(fwd.x, fwd.y);
    }
    if (pair) g_faceTo = 0.0f;
    float turn = Wrap(g_faceTo - g_face);
    g_face = g_camSet ? Wrap(g_face + turn * (1.0f - std::exp(-dt * 5.0f))) : g_faceTo;

    // the camera, turned round the bodies by the player (a pair seen from its side): its axes, from the bodies to it
    float yaw = pair ? g_yaw - 0.45f : g_yaw + g_face;
    Vec back = Vec{std::sin(yaw), std::cos(yaw), kRise}.Normalized();
    Vec side = (back * -1.0f).Cross({0, 0, 1}).Normalized(), up = back.Cross(side);
    auto eachBone = [&](auto fn) {
        for (int i = 0; i < bodies; ++i) {
            int n = Field<int32_t>(g_body[i].hier, 0x04);
            auto* m = Field<RwMat*>(g_body[i].hier, 0x08);
            for (int k = 0; m && k < n; ++k) fn(m[k].pos);
        }
    };
    // the bones on the picture: across it, up it, toward the camera
    Seen now{1e9f, -1e9f, 1e9f, -1e9f};
    float z0 = 1e9f, z1 = -1e9f;
    eachBone([&](const Vec& p) {
        float x = p.Dot(side), y = p.Dot(up), z = p.Dot(back);
        now = {std::min(now.x0, x), std::max(now.x1, x), std::min(now.y0, y), std::max(now.y1, y)};
        z0 = std::min(z0, z), z1 = std::max(z1, z);
    });
    now = {now.x0 - 0.15f, now.x1 + 0.15f, now.y0 - 0.1f, now.y1 + 0.22f};  // the skin past the bones, the head over its bone
    // what it keeps whole: where they went the last moments. It grows at once and shrinks slowly, so a loop does not make
    // the picture breathe and a held pose is closed in on once the body is down; a turn starts it again
    if (!g_seenSet || g_seenFor != e || g_seenYaw != yaw) g_seen = now, g_seenSet = true, g_seenFor = e, g_seenYaw = yaw;
    float shrink = 1.0f - std::exp(-dt / 2.0f);
    g_seen = {std::min(now.x0, g_seen.x0 + (now.x0 - g_seen.x0) * shrink), std::max(now.x1, g_seen.x1 + (now.x1 - g_seen.x1) * shrink),
              std::min(now.y0, g_seen.y0 + (now.y0 - g_seen.y0) * shrink), std::max(now.y1, g_seen.y1 + (now.y1 - g_seen.y1) * shrink)};
    float xm = (g_seen.x0 + g_seen.x1) * 0.5f, ym = (g_seen.y0 + g_seen.y1) * 0.5f, zMid = (z0 + z1) * 0.5f, w = kView * kFill;
    Vec mid = side * xm + up * ym + back * zMid;
    // as far as the widest way needs, and a bone nearer than the middle (drawn larger) as far again as it needs
    float need = std::max(1.0f, std::max(g_seen.x1 - g_seen.x0, g_seen.y1 - g_seen.y0) * 0.5f / w);
    eachBone([&](const Vec& p) {
        need = std::max(need, std::max(std::fabs(p.Dot(side) - xm) + 0.15f, std::fabs(p.Dot(up) - ym) + 0.2f) / w + p.Dot(back) - zMid);
    });
    float ease = g_camSet ? 1.0f - std::exp(-dt * 5.0f) : 1.0f;
    g_camAt = g_camAt + (mid - g_camAt) * ease;
    g_camDist += (need - g_camDist) * ease;
    g_camSet = true;
    Vec eye = g_camAt + back * g_camDist;
    SetFrame(Field<void*>(g_cam, 0x08), Facing(g_camAt - eye, eye));
    float window[2] = {kView, kView};
    G.setViewWindow(g_cam, window);
    Field<float>(g_cam, 0x94) = -Field<float>(g_cam, 0x94);  // turned over, as CMirrors::BeforeMainRender turns its own

    Lights lights(yaw);
    if (!lights.ok) return;

    const uint8_t background[4] = {0x0C, 0x11, 0x17, 0xFF};  // RwRGBA
    G.cameraClear(g_cam, background, 3);                      // rwCAMERACLEARIMAGE | rwCAMERACLEARZ
    if (G.beginUpdate(g_cam)) {
        {
            States states;
            // the floor: a lighter patch under the bodies, each one's shadow on it
            Spot((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f, (hi.x - lo.x) * 0.5f + 1.0f, (hi.y - lo.y) * 0.5f + 1.0f, 0xFF1C2733);
            for (int i = 0; i < bodies; ++i) {
                const Body& b = g_body[i];
                Spot((b.lo.x + b.hi.x) * 0.5f, (b.lo.y + b.hi.y) * 0.5f, (b.hi.x - b.lo.x) * 0.5f + 0.18f,
                     (b.hi.y - b.lo.y) * 0.5f + 0.18f, 0xB4000000);
            }
            States::Set(8, 1);   // the bodies write their depth
            States::Set(12, 0);  // and blend only where their materials ask
            for (int i = 0; i < bodies; ++i) G.forAllAtomics(g_body[i].clump, RenderAtomicCB, nullptr);
            if (thing && Field<uint8_t>(thing, 0) == 2) G.forAllAtomics(thing, RenderAtomicCB, nullptr);
            else if (thing) RenderAtomicCB(thing, nullptr);
        }
        G.endUpdate(g_cam);
        g_drawn = true;
    }
}

// after CMirrors' own picture of the frame, before the frame's camera begins (Idle): the preview drawn now shows in the
// window this frame
void (*o_beforeMain)() = nullptr;
void H_beforeMain() {
    o_beforeMain();
    if (g_ready && g_wantMs && NowMs() - g_wantMs < 250) {
        Draw();
        if (g_carReady && g_car >= 0) DrawThumb();
    }
}

template <typename F>
bool Get(F& f, const char* symbol) {
    f = game::Fn<F>(symbol);
    return f != nullptr;
}

}  // namespace

void InstallPreview() {
    bool ok = Get(G.findPlayerPed, "_Z13FindPlayerPedi") && Get(G.clumpClone, "_Z12RpClumpCloneP7RpClump") &&
              Get(G.clumpDestroy, "_Z14RpClumpDestroyP7RpClump") &&
              Get(G.forAllAtomics, "_Z20RpClumpForAllAtomicsP7RpClumpPFP8RpAtomicS2_PvES3_") &&
              Get(G.hierarchyOf, "_Z25GetAnimHierarchyFromClumpP7RpClump") &&
              Get(G.skinSetHierarchy, "RpSkinAtomicSetHAnimHierarchy") &&
              Get(G.removeAnimFromSkin, "_Z26AtomicRemoveAnimFromSkinCBP8RpAtomicPv") &&
              Get(G.createAnimation, "_Z38RpAnimBlendCreateAnimationForHierarchyP16RpHAnimHierarchy") &&
              Get(G.setCurrentAnim, "_Z32RtAnimInterpolatorSetCurrentAnimP18RtAnimInterpolatorP15RtAnimAnimation") &&
              Get(G.clumpInit, "_Z20RpAnimBlendClumpInitP7RpClump") && Get(G.clumpOffset, "ClumpOffset") &&
              Get(G.updateAnimations, "_Z32RpAnimBlendClumpUpdateAnimationsP7RpClumpfb") &&
              Get(G.updateMatrices, "_Z30RpHAnimHierarchyUpdateMatricesP16RpHAnimHierarchy") &&
              Get(G.shoulderTurn, "_ZN4CPed20ShoulderBoneRotationEP7RpClump") &&
              Get(G.boneIndex, "_Z17RpHAnimIDGetIndexP16RpHAnimHierarchyi") &&
              Get(G.blockIndex, "_ZN12CAnimManager22GetAnimationBlockIndexEPKc") &&
              Get(G.upperKey, "_ZN7CKeyGen15GetUppercaseKeyEPKc") && Get(G.requestModel, "_ZN10CStreaming12RequestModelEii") &&
              Get(G.cameraCreate, "_Z14RwCameraCreatev") && Get(G.cameraDestroy, "_Z15RwCameraDestroyP8RwCamera") &&
              Get(G.frameCreate, "_Z13RwFrameCreatev") && Get(G.frameDestroy, "_Z14RwFrameDestroyP7RwFrame") &&
              Get(G.rasterCreate, "_Z14RwRasterCreateiiii") && Get(G.rasterDestroy, "_Z15RwRasterDestroyP8RwRaster") &&
              Get(G.objectSetFrame, "_Z25_rwObjectHasFrameSetFramePvP7RwFrame") &&
              Get(G.setNear, "_Z24RwCameraSetNearClipPlaneP8RwCameraf") && Get(G.setFar, "_Z23RwCameraSetFarClipPlaneP8RwCameraf") &&
              Get(G.setProjection, "_Z21RwCameraSetProjectionP8RwCamera18RwCameraProjection") &&
              Get(G.worldAddCamera, "_Z16RpWorldAddCameraP7RpWorldP8RwCamera") &&
              Get(G.worldRemoveCamera, "_Z19RpWorldRemoveCameraP7RpWorldP8RwCamera") &&
              Get(G.setViewWindow, "_Z21RwCameraSetViewWindowP8RwCameraPK5RwV2d") &&
              Get(G.cameraClear, "_Z13RwCameraClearP8RwCameraP6RwRGBAi") &&
              Get(G.beginUpdate, "_Z19RwCameraBeginUpdateP8RwCamera") && Get(G.endUpdate, "_Z17RwCameraEndUpdateP8RwCamera") &&
              Get(G.frameUpdateObjects, "_Z20RwFrameUpdateObjectsP7RwFrame") &&
              Get(G.setAmbient, "_Z17SetAmbientColoursP10RwRGBAReal") &&
              Get(G.setDirectional, "_Z21SetDirectionalColoursP10RwRGBAReal") &&
              Get(G.removeExtraLights, "_Z28RemoveExtraDirectionalLightsP7RpWorld") &&
              Get(G.addExtraLight, "_Z26AddAnExtraDirectionalLightP7RpWorldffffff") &&
              Get(G.resetColours, "_Z33ReSetAmbientAndDirectionalColoursv") && Get(G.direct, "pDirect") && Get(G.scene, "Scene") &&
              Get(G.atomicRender, "_Z27AtomicDefaultRenderCallBackP8RpAtomic") &&
              Get(G.stateSet, "_Z16RwRenderStateSet13RwRenderStatePv") &&
              Get(G.stateGet, "_Z16RwRenderStateGet13RwRenderStatePv") &&
              Get(G.textureCreate, "_Z15RwTextureCreateP8RwRaster") && Get(G.textureDestroy, "_Z16RwTextureDestroyP9RwTexture") &&
              Get(G.im3dTransform, "_Z15RwIm3DTransformP18RxObjSpace3DVertexjP11RwMatrixTagj") &&
              Get(G.im3dRenderIndexed, "_Z28RwIm3DRenderIndexedPrimitive15RwPrimitiveTypePti") &&
              Get(G.im3dEnd, "_Z9RwIm3DEndv") && Get(G.infos, "_ZN10CModelInfo16ms_modelInfoPtrsE") &&
              Get(G.atomicClone, "_Z13RpAtomicCloneP8RpAtomic") && Get(G.atomicSetFrame, "_Z16RpAtomicSetFrameP8RpAtomicP7RwFrame") &&
              Get(G.infoAddRef, "_ZN14CBaseModelInfo6AddRefEv") && Get(G.infoRemoveRef, "_ZN14CBaseModelInfo9RemoveRefEv") &&
              Get(G.atomicDestroy, "_Z15RpAtomicDestroyP8RpAtomic");
    g_carReady = Get(C.createInstance, "_ZN17CVehicleModelInfo14CreateInstanceEv") && Get(C.setColour, "_ZN17CVehicleModelInfo16SetVehicleColourEhhhh") &&
                 Get(C.setEditable, "_ZN17CVehicleModelInfo20SetEditableMaterialsEP7RpClump") &&
                 Get(C.resetEditable, "_ZN17CVehicleModelInfo22ResetEditableMaterialsEP7RpClump") &&
                 Get(C.setupVariables, "_ZN18CVisibilityPlugins21SetupVehicleVariablesEP7RpClump") &&
                 Get(C.atomicId, "_ZN18CVisibilityPlugins11GetAtomicIdEP8RpAtomic") &&
                 Get(C.clumpRender, "_Z13RpClumpRenderP7RpClump") && Get(C.remapTexture, "_ZN17CVehicleModelInfo16ms_pRemapTextureE") &&
                 Get(C.distance, "gVehicleDistanceFromCamera") && Get(C.frameLTM, "_Z13RwFrameGetLTMP7RwFrame") &&
                 Get(C.worldSphere, "_Z30RpAtomicGetWorldBoundingSphereP8RpAtomic") && Get(C.frameName, "_Z16GetFrameNodeNameP7RwFrame") &&
                 game::Hook("_ZN18CVisibilityPlugins28RenderVehicleHiDetailAlphaCBEP8RpAtomic", (void*)H_alpha, (void**)&o_alpha) &&
                 game::Hook("_ZN18CVisibilityPlugins39RenderVehicleHiDetailAlphaCB_BigVehicleEP8RpAtomic", (void*)H_alphaBig,
                            (void**)&o_alphaBig) &&
                 game::Hook("_ZN18CVisibilityPlugins33RenderVehicleHiDetailAlphaCB_BoatEP8RpAtomic", (void*)H_alphaBoat,
                            (void**)&o_alphaBoat);
    g_rotorCB = (void*)game::Addr("_ZN18CVisibilityPlugins22RenderHeliRotorAlphaCBEP8RpAtomic");
    g_tailRotorCB = (void*)game::Addr("_ZN18CVisibilityPlugins26RenderHeliTailRotorAlphaCBEP8RpAtomic");
    if (!g_carReady) LOGW("Preview: a function of the game for vehicles is missing, the cheats' window shows none");
    if (!ok || !game::Hook("_ZN8CMirrors16BeforeMainRenderEv", (void*)H_beforeMain, (void**)&o_beforeMain)) {
        LOGW("Preview: a function of the game is missing, the windows show no preview");
        return;
    }
    g_ready = true;
}

void PreviewUpdate() {
    ++g_frame;
    DigUp(false);
    // the window stopped asking without closing: let go
    if (g_wantMs && NowMs() - g_wantMs > 2000) PreviewHide();
}

void PreviewEmote(const Emote* e, float pixels) {
    if (!g_wantMs) g_lastMs = NowMs();
    if (g_car >= 0) FreeCar(), LetCarGo(), g_car = -1, g_camSet = false;  // from the cheats' window
    if (g_model >= 0) FreeAll(), LetModelGo(), g_model = -1;  // from the skins' window: our CJ again
    g_emote = e;
    g_pixels = pixels;
    g_wantMs = NowMs();
}

void PreviewModel(int model, float pixels) {
    if (!g_wantMs) g_lastMs = NowMs();
    if (g_car >= 0) FreeCar(), LetCarGo(), g_car = -1, g_camSet = false;  // from the cheats' window
    if (model != g_model) FreeBody(g_body[0]), g_seenSet = g_camSet = false;  // another body, framed anew
    g_model = model, g_emote = nullptr;
    g_pixels = pixels;
    g_wantMs = NowMs();
}

void PreviewVehicle(int model, const uint8_t colour[4], float w, float h, float fitX, float fitY) {
    if (!g_wantMs) g_lastMs = NowMs();
    if (g_model >= 0 || g_emote || g_body[0].clump) FreeBody(g_body[0]), FreeBody(g_body[1]), FreeThing(), LetModelGo(), LetBlocksGo();
    g_model = -1, g_emote = nullptr;
    if (model != g_car) {  // another one, seen from its front again
        FreeCar(), LetCarGo(), g_car = model, g_seenSet = false;
        if (NowMs() - g_turnedMs > 1500) g_yaw = kCarYaw;
    }
    memcpy(g_carColour, colour, 4);
    g_picW = w, g_picH = h, g_fitX = std::clamp(fitX, 0.2f, 1.0f), g_fitY = std::clamp(fitY, 0.2f, 1.0f);
    g_wantMs = NowMs();
}

void* PreviewThumb(int model) {
    if (Thumb* t = FindThumb(model)) {
        t->used = g_frame;
        return t->tex;
    }
    if (g_thumbAsks.size() < 32 && std::find(g_thumbAsks.begin(), g_thumbAsks.end(), model) == g_thumbAsks.end())
        g_thumbAsks.push_back(model);
    return nullptr;
}

int CarVariations(int model) { return model >= 0 && model < kModels && G.infos ? Variations(G.infos[model]) : 0; }

void CarVariation(int model, int which, uint8_t colour[4]) {
    VariationOf(model >= 0 && model < kModels && G.infos ? G.infos[model] : nullptr, which, colour);
}

void PreviewHide() {
    if (!g_ready) return;
    FreeAll();
    FreeThumbs();
    LetCarGo();
    g_car = -1;
    LetModelGo();
    LetBlocksGo();
    g_model = -1;
    g_emote = nullptr;
    g_wantMs = 0;
}

void* PreviewTexture() { return g_cam && g_drawn ? g_tex : nullptr; }

void PreviewTurn(float radians) {
    g_yaw = Wrap(g_yaw + radians);
    if (radians != 0.0f) g_turnedMs = NowMs();
}

}  // namespace coop::anims

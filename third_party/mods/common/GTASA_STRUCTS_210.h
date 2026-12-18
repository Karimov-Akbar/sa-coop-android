#pragma once
// SA:COOP: the game types the mods of third_party/mods name, for GTA:SA 2.11.311 (64-bit), whose structures are 2.10's.
// The authors' own GTASA_STRUCTS_210.h is not public; this file is ours and holds only what these mods use. Offsets
// come from the game's code (REA on libGame.so 2.11.311, E:/GTA COOP Docs/aml-mods-port.md) and from aml-psdk (MIT,
// github.com/AndroidModLoader/aml-psdk: the RenderWare and widget layouts), each checked by a static_assert.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <new>

#define BYBIT(_32, _64) _64
#ifndef MYMODDECL  // older AML headers have it, ours (AML 1.5.0) not
#define MYMODDECL() extern ModInfo* modinfo
#endif
#define SACOOP_AT(_type, _struct, _field, _off) static_assert(offsetof(_struct, _field) == (_off), #_struct "::" #_field)

// ---- RenderWare
typedef int32_t RwInt32;
typedef uint32_t RwUInt32;
typedef int16_t RwInt16;
typedef uint16_t RwUInt16;
typedef uint8_t RwUInt8;
typedef float RwReal;
struct RwRGBA {
    RwUInt8 red, green, blue, alpha;
};
struct RwV3d {
    float x, y, z;
};
struct RwLLLink {
    RwLLLink *next, *prev;
};
struct RwObject {
    RwUInt8 type, subType, flags, privateFlags;
    void* parent;
};
struct RwRaster;
struct RwImage;
struct RwStream;
struct RpClump;
struct RpMaterial;
struct RpTriangle {
    RwUInt16 vertIndex[3];
    RwInt16 matIndex;
};
struct RwTexture {
    RwRaster* raster;
    void* dict;
    RwLLLink lInDictionary;
    char name[32];
    char mask[32];
    RwUInt32 filterAddressing;
    RwInt32 refCount;
};
SACOOP_AT(_, RwTexture, filterAddressing, 0x60);
SACOOP_AT(_, RwTexture, refCount, 0x64);  // FlowScreen::AddItem adds 1 at +100
struct RpGeometry {
    RwObject object;
    RwUInt32 flags;
    RwUInt16 lockedSinceLastInst;
    RwInt16 refCount;
    RwInt32 numTriangles, numVertices, numMorphTargets, numTexCoordSets;
    struct {
        RpMaterial** materials;
        RwInt32 numMaterials, space;
    } matList;
    RpTriangle* triangles;
    RwRGBA* preLitLum;
    void* texCoords[8];
    uintptr_t vertexBuffer;
    void *mesh, *repEntry, *morphTarget;
};
static_assert(sizeof(RpGeometry) == 0xA8, "RpGeometry");
SACOOP_AT(_, RpGeometry, preLitLum, 0x40);
struct RpAtomic;
typedef RpAtomic* (*RpAtomicCallBackRender)(RpAtomic*);
struct RpAtomic {
    RwObject object;
    RwLLLink lFrame;
    void* sync;
    void* repEntry;
    RpGeometry* geometry;
    float boundingSphere[4], worldBoundingSphere[4];
    RpClump* clump;
    RwLLLink inClumpLink;
    RpAtomicCallBackRender renderCallBack;
    uint8_t interpolator[0x14];
    RwUInt16 renderFrame, pad;
    RwLLLink llWorldSectorsInAtomic;
    void* pipeline;
};
static_assert(sizeof(RpAtomic) == 0xA8, "RpAtomic");
SACOOP_AT(_, RpAtomic, geometry, 0x30);
SACOOP_AT(_, RpAtomic, renderCallBack, 0x70);
enum : RwUInt32 { rpGEOMETRYPRELIT = 0x08 };
enum : int { rwRASTERTYPETEXTURE = 0x04 };

// ---- basic game types
struct CVector2D {
    float x, y;
    CVector2D() : x(0), y(0) {}
    CVector2D(float x_, float y_) : x(x_), y(y_) {}
    CVector2D& operator+=(const CVector2D& o) { x += o.x; y += o.y; return *this; }
    CVector2D& operator*=(float f) { x *= f; y *= f; return *this; }
    static CVector2D Diff(const CVector2D& a, const CVector2D& b) { return {a.x - b.x, a.y - b.y}; }
};
struct CVector {
    float x, y, z;
    float Magnitude() const { return sqrtf(x * x + y * y + z * z); }
};
inline CVector operator-(const CVector& a, const CVector& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline float DistanceBetweenPoints(const CVector& a, const CVector& b) { return (a - b).Magnitude(); }
struct CompressedVector {  // eighths of a metre
    int16_t x, y, z;
};
inline CVector UncompressLargeVector(const CompressedVector& v) { return {v.x / 8.0f, v.y / 8.0f, v.z / 8.0f}; }
#define STRINGIFY_(_x) #_x
#define STRINGIFY(_x) STRINGIFY_(_x)
template <class T> inline T clampint(T lo, T hi, T v) { return v < lo ? lo : v > hi ? hi : v; }
struct CRect {
    float left, bottom, right, top;
};
struct __attribute__((packed)) CRGBA {  // four bytes aligned as bytes: CWidget keeps one at 0x55
    union {
        struct {
            uint8_t r, g, b, a;
        };
        uint32_t val;
    };
    CRGBA() : val(0) {}
    CRGBA(uint8_t r_, uint8_t g_, uint8_t b_, uint8_t a_ = 255) : r(r_), g(g_), b(b_), a(a_) {}
    explicit CRGBA(int rgba) : r((uint8_t)(rgba >> 24)), g((uint8_t)(rgba >> 16)), b((uint8_t)(rgba >> 8)), a((uint8_t)rgba) {}
};
#define RWRGBALONG(r, g, b, a) ((uint32_t)(((a) << 24) | ((b) << 16) | ((g) << 8) | (r)))
static const CRGBA rgbaWhite(255, 255, 255, 255);
struct CSprite2d {
    RwTexture* m_pTexture;
};

// ---- matrices (CMatrix::SetRotateXOnly writes right at 0, forward at 0x10, up at 0x20)
struct CMatrix {
    CVector right;
    uint32_t flags;
    CVector forward;
    uint32_t pad1;
    CVector up;
    uint32_t pad2;
    CVector pos;
    uint32_t pad3;
    void SetRotateXOnly(float a) {  // as the game's CMatrix::SetRotateXOnly and its Y and Z twins
        float s = sinf(a), c = cosf(a);
        right = {1.0f, 0.0f, 0.0f};
        forward = {0.0f, c, s};
        up = {0.0f, -s, c};
    }
    void SetRotateYOnly(float a) {
        float s = sinf(a), c = cosf(a);
        right = {c, 0.0f, -s};
        forward = {0.0f, 1.0f, 0.0f};
        up = {s, 0.0f, c};
    }
    void SetRotateZOnly(float a) {
        float s = sinf(a), c = cosf(a);
        right = {c, s, 0.0f};
        forward = {-s, c, 0.0f};
        up = {0.0f, 0.0f, 1.0f};
    }
    void SetRotateOnly(float x, float y, float z) {  // CMatrix::SetRotate without the position: 2.11.311 has no SetRotateOnly
        float sx = sinf(x), cx = cosf(x), sy = sinf(y), cy = cosf(y), sz = sinf(z), cz = cosf(z);
        right = {cz * cy - (sz * sx) * sy, cz * sx * sy + sz * cy, -(sy * cx)};
        forward = {-(sz * cx), cz * cx, sx};
        up = {cz * sy + sz * sx * cy, sz * sy - cz * sx * cy, cy * cx};
    }
};
SACOOP_AT(_, CMatrix, up, 0x20);
SACOOP_AT(_, CMatrix, pos, 0x30);

// ---- entities and their pools (CPools::GetPed and the like: objects at 0, flags at 8, size at 0x10; a set bit 7 is a free slot)
enum eEntityType : uint8_t { ENTITY_TYPE_NOTHING, ENTITY_TYPE_BUILDING, ENTITY_TYPE_VEHICLE, ENTITY_TYPE_PED, ENTITY_TYPE_OBJECT };
struct CEntity {
    void** m_vtable;
    CVector m_vecPlacement;  // CPlaceable::m_placement (CSimpleTransform): the position while there is no matrix
    float m_fHeading;
    CMatrix* m_matrix;  // CPlaceable::GetMatrix reads it at 0x18 and allocates one when it is null
    uint8_t pad20[0x5A - 0x20];
    uint8_t m_nType : 3;
    uint8_t m_nStatus : 5;
    uint8_t padTail[0x60 - 0x5B];  // no tail padding for a subclass to take: their fields stay where the game has them
    CMatrix* GetMatrix() { return m_matrix; }
    CVector& GetPosition() { return m_matrix ? m_matrix->pos : m_vecPlacement; }
    // CEntity::Teleport is slot 15 of every entity's table (0x88 into _ZTV7CEntity, _ZTV4CPed, _ZTV8CVehicle, _ZTV7CObject)
    void Teleport(CVector to, bool resetRotation) { ((void (*)(CEntity*, CVector, bool))m_vtable[15])(this, to, resetRotation); }
};
SACOOP_AT(_, CEntity, m_matrix, 0x18);
SACOOP_AT(_, CEntity, m_vecPlacement, 0x08);
struct CPhysical : CEntity {};
enum eVehicleType : int32_t {
    VEHICLE_TYPE_AUTOMOBILE, VEHICLE_TYPE_MTRUCK, VEHICLE_TYPE_QUAD, VEHICLE_TYPE_HELI, VEHICLE_TYPE_PLANE, VEHICLE_TYPE_BOAT,
    VEHICLE_TYPE_TRAIN, VEHICLE_TYPE_FHELI, VEHICLE_TYPE_FPLANE, VEHICLE_TYPE_BIKE, VEHICLE_TYPE_BMX, VEHICLE_TYPE_TRAILER
};
struct CVehicle : CPhysical {  // CVehicle's subclass at 0x738 (SA:COOP's features/waypoint/Gps.cpp reads it there)
    uint8_t padVehicle[0x738 - sizeof(CPhysical)];
    eVehicleType m_nVehicleSubType;
};
struct CPed : CPhysical {  // a ped in a vehicle: 0x585 bit 0, its vehicle at 0x708 (CPed::SetPedPositionInCar and the like)
    uint8_t padPed[0x585 - sizeof(CPhysical)];
    struct {
        uint8_t bInVehicle : 1;
        uint8_t bOthers : 7;
    } m_PedFlags;
    uint8_t padPed2[0x708 - 0x586];
    CVehicle* m_pVehicle;
};
struct CPlayerPed : CPed {};
SACOOP_AT(_, CVehicle, m_nVehicleSubType, 0x738);
SACOOP_AT(_, CPed, m_PedFlags, 0x585);
SACOOP_AT(_, CPed, m_pVehicle, 0x708);
struct CObject : CPhysical {};
struct CCopPed : CPed {};
struct CPlane : CVehicle {};
struct CCutsceneObject : CObject {};
struct CPlayerInfo;
struct RwFrame;
template <class T> struct PoolStride;
template <> struct PoolStride<CPed> { static constexpr size_t value = 0x9C8; };      // CPools::GetPed
template <> struct PoolStride<CVehicle> { static constexpr size_t value = 0xC68; };  // CPools::GetVehicle
template <> struct PoolStride<CObject> { static constexpr size_t value = 0x220; };   // CPools::GetObject
template <class T, class U = T>
struct CPool {
    uint8_t* m_pObjects;
    uint8_t* m_byteMap;
    int32_t m_nSize;
    int32_t m_nFirstFree;
    static constexpr size_t GetObjectSize() { return PoolStride<T>::value; }
    bool IsFromObjectArray(const T* p) const {
        return (const uint8_t*)p >= m_pObjects && (const uint8_t*)p < m_pObjects + (size_t)m_nSize * GetObjectSize();
    }
    int32_t GetIndex(const T* p) const { return (int32_t)(((const uint8_t*)p - m_pObjects) / GetObjectSize()); }
    T* GetAt(int32_t i) const {
        return i >= 0 && i < m_nSize && !(m_byteMap[i] & 0x80) ? (T*)(m_pObjects + (size_t)i * GetObjectSize()) : nullptr;
    }
    // a script handle: the index above 8 bits, the slot's flag byte below (CPools::GetPedRef and CPools::GetPed)
    int32_t GetRef(const T* p) const { return (GetIndex(p) << 8) | m_byteMap[GetIndex(p)]; }
    T* GetAtRef(int32_t ref) const {
        int32_t i = ref >> 8;  // the game skips the bounds check; a handle from a script may be anything
        return ref >= 0 && i < m_nSize && m_byteMap[i] == (uint8_t)ref ? (T*)(m_pObjects + (size_t)i * GetObjectSize()) : nullptr;
    }
    bool IsObjectValid(const T* p) const { return IsFromObjectArray(p) && !(m_byteMap[GetIndex(p)] & 0x80); }
};

// ---- the touch widgets (aml-psdk's CWidget, 0xA8; the game reads 0x59 enabled and 0x8C flags the same)
enum HIDMapping : int32_t { HID_MAPPING_UNKNOWN = 0 };
enum : int { WIDGETID_MAX = 190 };  // CTouchInterface::m_pWidgets: 0x5F0 bytes
struct WidgetPosition {
    CVector2D pos, scale;
    WidgetPosition() : pos{0, 0}, scale{0, 0} {}
    WidgetPosition(float x, float y, float s) : pos{x, y}, scale{s, s} {}
    WidgetPosition(float x, float y, float sx, float sy) : pos{x, y}, scale{sx, sy} {}
};
struct CWidget {
    void* vtable;
    HIDMapping m_HIDMapping;
    CSprite2d widgetSprite;
    WidgetPosition posScale;
    float m_fFadeRate;
    CRect m_RectScreen;
    float m_fExtraPaddingScale;
    CRect m_RectPaddedScreen;
    float m_fTapHoldTime;
    bool m_bTaphold;
    CRGBA m_Color;
    bool enabled;
    bool m_bCachedEnabled;
    float tapTimes[10];
    int32_t m_nTouchIndex, m_nFrameCount;
    uint32_t m_nFlags;
    float m_fUserData;
    void* m_pHoldEffect;
    float m_fHoldEffectPeriod;
};
static_assert(sizeof(CWidget) == 0xA8, "CWidget");
SACOOP_AT(_, CWidget, enabled, 0x59);
SACOOP_AT(_, CWidget, tapTimes, 0x5C);
SACOOP_AT(_, CWidget, m_nFlags, 0x8C);
struct CWidgetButton : CWidget {
    uint32_t m_nButtonFlags;
    float m_fPulsateTime;
    CSprite2d additionalSprite;  // m_SpriteFill
    float m_fFillLevel, m_fTVTop, m_fTVBottom;
};
static_assert(sizeof(CWidgetButton) == 0xC8, "CWidgetButton");

// ---- the menus (MobileMenu::ProcessPending, CharSelectScreen's constructor, FlowScreen::AddItem and Update)
struct MenuScreen {
    uintptr_t m_vtable;
    uintptr_t& vtable() { return m_vtable; }
    void SetPreviousScreen(MenuScreen* s) { ((void (*)(MenuScreen*, MenuScreen*))((void**)m_vtable)[5])(this, s); }  // vtable +0x38
};
template <class T>
struct GameArray {  // the game's growing arrays: malloc'd, capacity then count
    uint32_t capacity, count;
    T* data;
    uint32_t Count() const { return count; }
    T* AllocNew() {
        if (capacity < count + 1) {
            uint32_t cap = ((count + 1) * 4) / 3 + 3;
            T* grown = (T*)malloc(sizeof(T) * cap);
            if (data) {
                memcpy(grown, data, sizeof(T) * count);
                free(data);
            }
            capacity = cap;
            data = grown;
        }
        return &data[count++];
    }
};
struct MobileMenu;
typedef MobileMenu* (*FSButtonCallback)();
struct FlowScreenButton {
    RwTexture* m_pTexture;
    const char* m_szName;
    FSButtonCallback m_pOnPressed;
};
static_assert(sizeof(FlowScreenButton) == 0x18, "FlowScreenButton");
struct FlowScreen : MenuScreen {
    uint8_t pad8[0x15 - 8];
    bool m_bIsPauseScreen;
    uint8_t pad16[0x48 - 0x16];
    uint32_t m_nChosenButton;
    uint8_t pad4c[0x58 - 0x4C];
    GameArray<FlowScreenButton> items;
};
SACOOP_AT(_, FlowScreen, m_bIsPauseScreen, 0x15);
SACOOP_AT(_, FlowScreen, m_nChosenButton, 0x48);
SACOOP_AT(_, FlowScreen, items, 0x58);
enum MobileSetting : int32_t {};
struct SelectScreen : MenuScreen {
    struct MenuSelection {
        uintptr_t vtable;
        const char* tag;
    };
    struct ActionSelection : MenuSelection {
        void (*OnSelect)(SelectScreen*, int);
        int64_t data;
    };
    struct SettingSelection : MenuSelection {
        MobileSetting forSetting;
        float curMoveReq;
        float sliderX1;
        float sliderX2;
        uint8_t pad[8] = {};
    };
    uint8_t pad8[0x44 - 8];
    bool renderLastAtBottom;  // the settings screens set it, their last item at the bottom
    uint8_t pad45[0x60 - 0x45];
};
static_assert(sizeof(SelectScreen::ActionSelection) == 0x20, "ActionSelection");
static_assert(sizeof(SelectScreen::SettingSelection) == 0x28, "SettingSelection");
SACOOP_AT(_, SelectScreen::SettingSelection, forSetting, 0x10);
struct CharSelectScreen : SelectScreen {};
static_assert(sizeof(CharSelectScreen) == 0x60, "CharSelectScreen: operator new(0x60) for DisplayScreen");
struct SettingsScreen : FlowScreen {};
struct MobileMenu {
    uint8_t pad0[0x20];
    uint32_t m_nScreensCapacity;
    uint32_t m_nScreensCount;
    MenuScreen** m_pScreens;
    MenuScreen* m_pTopScreen;
    uint8_t pad38[0x68 - 0x38];
    union {  // the map's own target: PlaceRedMarker keeps its blip here
        int32_t m_nHandleIndex;
        struct {
            uint16_t m_nId, m_nVersion;
        };
    } m_TargetBlipHandle;
    uint8_t pad6c[0x78 - 0x6C];
    float m_fMapZoom;
    uint8_t pad7c[0x8C - 0x7C];
    bool m_bDrawMenuMap;
};
typedef decltype(MobileMenu::m_TargetBlipHandle) ScriptHandle;
SACOOP_AT(_, MobileMenu, m_pScreens, 0x28);
SACOOP_AT(_, MobileMenu, m_pTopScreen, 0x30);
SACOOP_AT(_, MobileMenu, m_bDrawMenuMap, 0x8C);
SACOOP_AT(_, MobileMenu, m_TargetBlipHandle, 0x68);
SACOOP_AT(_, MobileMenu, m_fMapZoom, 0x78);
// MobileSettings::Setting: 0x28 bytes (MobileSettings::Set +0x10, SetDefault +0x14, Toggle +0x18 and +0x1C,
// SettingSelection::Render +0x8 and +0x24)
enum eMobileSettingType : int32_t { MST_Toggle = 0, MST_Range = 1 };
struct MobileSettings {
    struct Setting {
        int64_t unk0;
        const char** values;
        int32_t value, defaultValue, min, max;
        int32_t unk20;
        eMobileSettingType type;
    };
};
static_assert(sizeof(MobileSettings::Setting) == 0x28, "MobileSettings::Setting");
SACOOP_AT(_, MobileSettings::Setting, type, 0x24);

// ---- streaming (CStreaming::ms_files: 8 of 0x30 bytes, Init2 reads +0x28 and steps 0x30)
struct CStreamingFile {
    char m_name[40];
    bool m_bRegister;
    int32_t m_lsn;
};
static_assert(sizeof(CStreamingFile) == 0x30, "CStreamingFile");

struct CPad;

// ---- the radar (CRadar::ms_RadarTrace: 250 of 0x30, SA:COOP's shared/game/Radar.h)
enum eBlipColour : uint32_t {
    BLIP_COLOUR_RED, BLIP_COLOUR_GREEN, BLIP_COLOUR_BLUE, BLIP_COLOUR_WHITE, BLIP_COLOUR_YELLOW, BLIP_COLOUR_PURPLE,
    BLIP_COLOUR_CYAN, BLIP_COLOUR_THREAT, BLIP_COLOUR_DESTINATION
};
enum eBlipType { BLIP_NONE, BLIP_CAR, BLIP_CHAR, BLIP_OBJECT, BLIP_COORD, BLIP_CONTACT_POINT, BLIP_SPOTLIGHT, BLIP_PICKUP, BLIP_AIRSTRIP };
enum { RADAR_SPRITE_NONE = 0 };
struct tRadarTrace {
    eBlipColour m_nColour;
    union {
        int32_t m_nEntityHandle;
        ScriptHandle m_ScriptHandle;
    };
    CVector m_vecWorldPosition;
    uint16_t m_nCounter;
    float m_fSphereRadius;
    int16_t m_nBlipSize;
    void* m_pEntryExit;
    int8_t m_nBlipSprite;
    uint8_t m_bBright : 1, m_bInUse : 1, m_bShortRange : 1, m_bFriendly : 1, m_bBlipRemain : 1, m_bBlipFade : 1,
        m_nCoordBlipAppearance : 2;
    uint8_t m_nBlipDisplayFlag : 2, m_nBlipType : 4, m_nPadBits : 2;
};
static_assert(sizeof(tRadarTrace) == 0x30, "tRadarTrace");
SACOOP_AT(_, tRadarTrace, m_pEntryExit, 0x20);
SACOOP_AT(_, tRadarTrace, m_nBlipSprite, 0x28);

// ---- pickups (CPickups::aPickUps: 620 of 0x24, SA:COOP's features/pickups/Pickups.cpp)
struct CPickup {
    uint8_t pad0[0x14];
    CompressedVector m_vecPos;
    uint8_t pad1a[0x24 - 0x1A];
};
static_assert(sizeof(CPickup) == 0x24, "CPickup");

// ---- the car paths (CPathFind::DoPathSearch and SA:COOP's features/waypoint/Gps.cpp): the areas' nodes at 0x1008
struct CNodeAddress {
    uint16_t m_nAreaId = 0xFFFF, m_nNodeId = 0xFFFF;
};
struct CPathNode {  // 0x28: the PC's 0x1C with 64-bit links
    void *m_next, *m_prev;
    CompressedVector m_vecPos;
    uint8_t pad16[0x28 - 0x16];
    CVector GetPosition() const { return UncompressLargeVector(m_vecPos); }
    CVector2D GetPosition2D() const { return {m_vecPos.x / 8.0f, m_vecPos.y / 8.0f}; }
};
static_assert(sizeof(CPathNode) == 0x28, "CPathNode");
struct CPathFind {
    uint8_t pad0[0x1008];
    CPathNode* pNodes[72];
};

// ---- the window and the 2D drawing (RsGlobal: aml-psdk's RsGlobalType; RwOpenGLVertex: aml-psdk, 0x24)
struct RsGlobalType {
    const char* appName;
    int32_t maximumWidth, maximumHeight, maxFPS, quit;
};
SACOOP_AT(_, RsGlobalType, maximumHeight, 0x0C);
struct RwOpenGLVertex {
    RwV3d pos;
    RwUInt32 color;
    float u, v, w, q;
    float rhw;
};
static_assert(sizeof(RwOpenGLVertex) == 0x24, "RwOpenGLVertex");
enum RwRenderState { rwRENDERSTATENARENDERSTATE, rwRENDERSTATETEXTURERASTER };
enum RwPrimitiveType { rwPRIMTYPENAPRIMTYPE, rwPRIMTYPELINELIST, rwPRIMTYPEPOLYLINE, rwPRIMTYPETRILIST, rwPRIMTYPETRISTRIP };
enum eFontAlignment : uint8_t { ALIGN_CENTER, ALIGN_LEFT, ALIGN_RIGHT };
enum eFontStyle : uint8_t { FONT_GOTHIC, FONT_SUBTITLES, FONT_MENU, FONT_PRICEDOWN };
enum eStreamingFlags { STREAMING_NONE = 0, STREAMING_GAME_REQUIRED = 2, STREAMING_MISSION_REQUIRED = 4, STREAMING_KEEP_IN_MEMORY = 8 };

// an object the game deletes with its own operator delete: zeroed, as the authors' New<T>
template <class T>
T* New() {
    void* p = ::operator new(sizeof(T));
    memset(p, 0, sizeof(T));
    return (T*)p;
}

// A64 instruction words (Arm ARM): MOVZ, the immediate of SUBS (CMP) and the like
namespace sacoop_a64 {
inline uint32_t Movz(int reg, uint32_t imm16, int shift16, bool x) {  // MOVZ Rd, #imm16, LSL #(16*shift16)
    return (x ? 0xD2800000u : 0x52800000u) | ((uint32_t)(shift16 & 3) << 21) | ((imm16 & 0xFFFFu) << 5) | (uint32_t)(reg & 0x1F);
}
inline uint32_t WithImm12(uint32_t insn, uint32_t imm12) {  // ADD/SUB/CMP (immediate): imm12 in bits 21:10
    return (insn & ~(0xFFFu << 10)) | ((imm12 & 0xFFFu) << 10);
}
inline uint32_t WithImm16(uint32_t insn, uint32_t imm16) {  // MOVZ/MOVN/MOVK: imm16 in bits 20:5
    return (insn & ~(0xFFFFu << 5)) | ((imm16 & 0xFFFFu) << 5);
}
}  // namespace sacoop_a64

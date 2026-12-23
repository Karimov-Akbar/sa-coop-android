#include "features/skygfx/SkyGfx.h"

#include <dlfcn.h>
#include <mod/amlmod.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <utility>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "features/skygfx/ColourFilter.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/platform/apk/Apk.h"
#include "shared/platform/elf/Elf.h"
#include "shared/platform/exits/Exits.h"

namespace coop::skygfx {

namespace {

constexpr const char* kFile = "libSkyGFXMobile64.so";
// the build the table below was made for (its NT_GNU_BUILD_ID): another one is left alone
constexpr uint8_t kBuildId[20] = {0xcf, 0x9c, 0xd2, 0xf5, 0x57, 0xf9, 0x8f, 0xe5, 0x91, 0xbf,
                                  0xdb, 0x6f, 0xcf, 0x1e, 0xb3, 0x2e, 0xec, 0x5e, 0x58, 0xed};
constexpr uintptr_t kGameSpan = 0x1000000;  // libGame.so 2.11.311 ends below (its .bss at 0xD3....)

// A place of 2.10 SkyGFX names by its offset, and this build's. SAME: the same bytes go there (an instruction with the
// same registers, a hook, a NOP); DATA: these 4 bytes instead (this build's registers); MOVZ: the float written goes
// into `movz w<data>, #hi, lsl #16` here (2.11.311 has the constant in the instruction, 2.10 had it in .rodata), when
// its low half is 0; SKIP: not done here. `original`: the 2.10 instruction a switch writes back (ours is in place).
enum Kind : uint8_t { SAME, DATA, MOVZ, SKIP };
struct Site {
    uint32_t from, to;
    Kind kind;
    uint32_t data, original;
};
// E:/GTA COOP Docs/android.md, "SkyGFX Mobile": found by the symbols, or by comparing each function in both builds
const Site kSites[] = {
    // slots of the GOT and of CBuilding's vtable, by their symbols
    {0x824F48, 0x81D3E0, SAME, 0, 0},  // _ZTV9CBuilding+0xA8: CEntity::Render
    {0x83F740, 0x84D9B0, SAME, 0, 0},  // emu_glLightModelfv
    {0x840B58, 0x846600, SAME, 0, 0},  // CCoronas::Render
    {0x8433A0, 0x848D88, SAME, 0, 0},  // CVehicleModelInfo::SetRenderPipelinesCB
    {0x844308, 0x83FA50, SAME, 0, 0},  // CPlantMgr::Render
    {0x8451A0, 0x8464F0, SAME, 0, 0},  // CClouds::Render
    {0x846C88, 0x8466A0, SAME, 0, 0},  // SetLightsWithTimeOfDayColour
    {0x846D20, 0x83FEA8, SAME, 0, 0},  // InitialiseGame
    {0x846E68, 0x84D910, SAME, 0, 0},  // EmuShader::AssignShader
    {0x8483A0, 0x84AF68, SAME, 0, 0},  // CSprite::RenderBufferedOneXLUSprite2D
    {0x84D0C8, 0x83E9A0, SAME, 0, 0},  // RQ_Command_rqDebugMarker
    {0x84ED78, 0x83C250, SAME, 0, 0},  // CCoronas::ScreenMult
    // variables and a function, by their symbols (an address of 2.10 written into a slot is translated by these too)
    {0x88DFF0, 0x8829D0, SAME, 0, 0},  // CCoronas::LightsMult
    {0x38CF7C, 0x362240, SAME, 0, 0},  // CCustomCarEnvMapPipeline::CustomPipeAtomicSetup
    {0x85FBA4, 0x87E224, SKIP, 0, 0},  // gLightSurfProps: FixCarLightsIntensity, whose instructions have no place here
    {0x85FBAC, 0x87E22C, SKIP, 0, 0},
    // shader strings, by their text
    {0x71202E, 0x2434B1, SAME, 0, 0},
    {0x7125CD, 0x247A95, SAME, 0, 0},
    // inside functions
    {0x23FDE0, 0x775848, SAME, 0, 0},           // _rwOpenGLRasterCreate: mov w2, #1 before RQRenderTarget::Create
    {0x24ECC4, 0x73A178, SAME, 0, 0},           // emu_SetAltRenderTarget: the same
    {0x38BEC4, 0x36104C, SAME, 0, 0},           // CCustomBuildingDNPipeline::CustomPipeRenderCB: bl DrawStored
    {0x55D4CC, 0x55D088, DATA, 0x52800009, 0},  // CTimeCycle::Initialise: 1.0 (w9 here, w8 in 2.10)
    {0x55D4D4, 0x55D098, DATA, 0x72A7F009, 0},
    {0x6BD1C4, 0x6F1844, SAME, 0, 0},           // CWaterLevel::CalculateWavesForCoordinate: the colour's fmadd
    {0x6C2DE4, 0x5CAE24, SAME, 0, 0},           // CClouds::Render: the moon's RenderOneXLUSprite
    {0x6C600C, 0x5CE318, SAME, 0, 0x97ED6FCD},  // CCoronas::Render: the sun's z-test
    {0x6C6150, 0x5CE3E8, DATA, 0xAA1303E4, 0},  // ... mov x4, x19 (the corona here, x8 in 2.10)
    {0x6C6158, 0x5CE460, SAME, 0, 0},           // ... RenderOneXLUSprite_Rotate_Aspect of a corona
    {0x6C62B4, 0x5CE5C8, SAME, 0, 0x97ED7A23},  // ... the flare's ProcessLineOfSight
    {0x6C7624, 0, SKIP, 0, 0},                  // CCoronas::DoSunAndMoon: an adrp/ldr pair of 2.10
    {0x6C7628, 0, SKIP, 0, 0},
    {0x6B4550, 0, SKIP, 0, 0},  // CVehicle::DoHeadLightEffect (FixCarLightsIntensity): its constants are in the
    {0x6B4554, 0, SKIP, 0, 0},  // instructions here
    {0x6B45C4, 0, SKIP, 0, 0},
    {0x6B45C8, 0, SKIP, 0, 0},
    {0x6B45E8, 0, SKIP, 0, 0},
    {0x6B462C, 0, SKIP, 0, 0},
    {0x6B4638, 0, SKIP, 0, 0},
    {0x7623C8, 0, SKIP, 0, 0},
    {0x7623CC, 0, SKIP, 0, 0},
    {0x7623D0, 0, SKIP, 0, 0},
    {0x7623D4, 0, SKIP, 0, 0},
    {0x6DA6F0, 0, SKIP, 0, 0},  // CPostEffects::MobileRender: the colour filter's redirect and its stack of 2.10 (ours
                                // is H_mobileRender)
    {0x6DA700, 0, SKIP, 0, 0},
    {0x6DA704, 0, SKIP, 0, 0},
    {0x6DA708, 0, SKIP, 0, 0},
    {0x6DAACC, 0, SKIP, 0, 0},  // ... the brightness grade's
    {0x764D50, 0, SKIP, 0, 0},  // CMirrors::RenderMirrorBuffer: -216 in an instruction here (FixMirrorIssue)
    {0x6E94A4, 0x5F3AAC, SAME, 0, 0},           // CMirrors::RenderReflections: the colour's clamps out
    {0x6E94AC, 0x5F3AB4, DATA, 0x2A0A03E2, 0},  // ... mov w2, w10 (w11 in 2.10)
    {0x6E94B4, 0x5F3ABC, SAME, 0, 0},
    {0x6E94B8, 0x5F3AC0, SAME, 0, 0},  // ... CRGBA's constructor
    {0x6E9594, 0x5F3BA0, SAME, 0, 0},  // ... CBirds::Render
    {0x764DD0, 0x5F3C28, MOVZ, 9, 0},  // ... the radius, 60 (mov w9)
    {0x764DD4, 0x5F3C2C, MOVZ, 10, 0},  // ... and 40 (mov w10)
    {0x6F16B4, 0x5FB554, SAME, 0, 0},  // CWeather::Update: the water fog's fmul
    {0x6F2070, 0x5FBFF4, SAME, 0, 0},  // CWeather::AddRain: mov w4, #1 for ProcessVerticalLine
    {0x6F2204, 0x5FC1C4, SAME, 0, 0},  // ... the splash's chance
    {0x6F26F8, 0x5FC76C, SAME, 0, 0},  // CWeather::AddSandStormParticles: b +0x28
    {0x70907C, 0x702888, SAME, 0, 0},  // CWeaponEffects::Render: the four black outlines of the lock-on marker
    {0x7090C4, 0x7028E0, SAME, 0, 0},
    {0x7091C8, 0x702A04, SAME, 0, 0},
    {0x70921C, 0x702A60, SAME, 0, 0},
};

// AML's methods by their place in its table (third_party/aml/mod/iaml.h)
enum : int {
    M_GETLIB = 4, M_GETSYM = 5, M_HOOK = 6, M_HOOKPLT = 7, M_UNPROT = 8, M_WRITE = 9, M_READ = 10, M_NOP = 11,
    M_JMP = 12, M_RET = 13, M_REDIRECT = 18, M_LIBHANDLE = 28, M_NOP4 = 44, M_HOOKB = 46, M_HOOKBL = 47, M_HOOKBLX = 48,
    kMethods = 164,  // an arm64 AML's (features/aml-compat: no 32-bit RedirectReg(...) in its table)
};

elf::Library g_sky;
uintptr_t g_base = 0;   // libGame.so's
void** g_realVt = nullptr;
void* g_vt[kMethods];
void* g_proxy[1] = {g_vt};  // the object SkyGFX's `aml` points at: its first word our table
std::set<uintptr_t> g_named;  // what it got by a name: already this build's
std::set<uintptr_t> g_unsafe;  // its hooks into the RenderQueue of 2.10: not installed
std::set<uint32_t> g_told;
bool g_on = false;

std::string ModsDir() {
    const char* root = aml ? aml->GetAndroidDataRootPath() : nullptr;  // .../Android/data/<package>/
    std::string dir = root ? root : "";
    if (!dir.empty() && dir.back() != '/') dir += '/';
    return dir.empty() ? dir : dir + "mods/";
}

template <typename R, typename... A>
R Real(int i, A... a) {
    return ((R(*)(void*, A...))g_realVt[i])((void*)aml, a...);
}

const Site* Find(uint32_t off) {
    for (const Site& s : kSites)
        if (s.from == off) return &s;
    return nullptr;
}

// SkyGFX's address (our base plus its offset in 2.10) in this build; 0: not done here. Its own addresses and what it
// got by a name pass as they are.
uintptr_t Translate(uintptr_t addr, const Site** out = nullptr) {
    if (out) *out = nullptr;
    if (addr < g_base || addr >= g_base + kGameSpan || g_named.count(addr)) return addr;
    if (!g_on) return 0;  // turned off, or another build: nothing of the game's is touched
    uint32_t off = (uint32_t)(addr - g_base);
    const Site* s = Find(off);
    if (out) *out = s;
    if (s && s->kind != SKIP) return g_base + s->to;
    if (g_told.insert(off).second) LOGI("SkyGFX: its place 0x%X of 2.10 %s", off, s ? "is left out here" : "has no place here");
    return 0;
}

// the branch at `at` (b or bl): where it goes
uintptr_t BranchTarget(uintptr_t at) {
    uint32_t w = *(const uint32_t*)at;
    if ((w & 0x7C000000) != 0x14000000) return 0;
    int64_t imm = (int64_t)((int32_t)(w << 6) >> 6) * 4;
    return at + imm;
}

uintptr_t H_getLib(void*, const char* lib) {
    return Real<uintptr_t>(M_GETLIB, lib && !strcmp(lib, "libGTASA.so") ? "libGame.so" : lib);
}
void* H_libHandle(void*, const char* lib) {
    return Real<void*>(M_LIBHANDLE, lib && !strcmp(lib, "libGTASA.so") ? "libGame.so" : lib);
}
uintptr_t H_getSym(void*, void* handle, const char* sym) {
    uintptr_t a = Real<uintptr_t>(M_GETSYM, handle, sym);
    if (a) g_named.insert(a);
    return a;
}

// A hook of SkyGFX's that writes the RenderQueue of 2.10 is not installed; its "original" gets what the place calls
// now, so that SkyGFX calling it finds the game's function.
bool Hook(int method, void* where, void* fn, void** orig) {
    uintptr_t to = Translate((uintptr_t)where);
    if (!to) return false;
    if (g_unsafe.count((uintptr_t)fn)) {
        if (orig) {
            if (method == M_HOOKPLT) *orig = *(void**)to;
            else if (method == M_HOOK) *orig = (void*)to;
            else if (uintptr_t t = BranchTarget(to)) *orig = (void*)t;
        }
        LOGI("SkyGFX: a hook of its into the game's render queue of 2.10 is left out (at 0x%lX)", (unsigned long)(to - g_base));
        return false;
    }
    return Real<bool>(method, (void*)to, fn, orig);
}
bool H_hook(void*, void* w, void* f, void** o) { return Hook(M_HOOK, w, f, o); }
bool H_hookPlt(void*, void* w, void* f, void** o) { return Hook(M_HOOKPLT, w, f, o); }
bool H_hookB(void*, void* w, void* f, void** o) { return Hook(M_HOOKB, w, f, o); }
bool H_hookBl(void*, void* w, void* f, void** o) { return Hook(M_HOOKBL, w, f, o); }
bool H_hookBlx(void*, void* w, void* f, void** o) { return Hook(M_HOOKBLX, w, f, o); }

void H_write(void*, uintptr_t dest, uintptr_t src, size_t size) {
    const Site* s = nullptr;
    uintptr_t to = Translate(dest, &s);
    if (!to) return;
    if (s) {
        uint32_t word = 0;
        if (size == 4) memcpy(&word, (const void*)src, 4);
        if (s->original && size == 4 && word == s->original) return;  // its switch put 2.10's back: ours stands
        if (s->kind == DATA) {
            uint32_t w = s->data;
            return Real<void>(M_WRITE, to, (uintptr_t)&w, (size_t)4);
        }
        if (s->kind == MOVZ) {
            if (size != 4 || (word & 0xFFFF)) {
                LOGI("SkyGFX: the value for 0x%X does not fit this build's instruction: left out", s->from);
                return;
            }
            uint32_t w = 0x52A00000u | ((word >> 16) << 5) | s->data;  // movz w<n>, #hi, lsl #16
            return Real<void>(M_WRITE, to, (uintptr_t)&w, (size_t)4);
        }
        if (size == 8) {  // an address of 2.10 into a slot: ours
            uintptr_t value;
            memcpy(&value, (const void*)src, 8);
            uintptr_t mine = Translate(value);
            if (!mine) return;
            return Real<void>(M_WRITE, to, (uintptr_t)&mine, (size_t)8);
        }
    }
    Real<void>(M_WRITE, to, src, size);
}
void H_read(void*, uintptr_t src, uintptr_t dest, size_t size) {
    if (uintptr_t from = Translate(src)) Real<void>(M_READ, from, dest, size);
}
int H_unprot(void*, uintptr_t addr, size_t len) {
    uintptr_t to = Translate(addr);
    return to ? Real<int>(M_UNPROT, to, len) : 0;
}
int H_nop(void*, uintptr_t addr, size_t count) {
    uintptr_t to = Translate(addr);
    return to ? Real<int>(M_NOP, to, count) : 0;
}
int H_nop4(void*, uintptr_t addr, size_t count) {
    uintptr_t to = Translate(addr);
    return to ? Real<int>(M_NOP4, to, count) : 0;
}
int H_ret(void*, uintptr_t addr) {
    uintptr_t to = Translate(addr);
    return to ? Real<int>(M_RET, to) : 0;
}
int H_jmp(void*, uintptr_t addr, uintptr_t dest) {
    uintptr_t to = Translate(addr), where = Translate(dest);
    return to && where ? Real<int>(M_JMP, to, where) : 0;
}
int H_redirect(void*, uintptr_t addr, uintptr_t dest) {
    uintptr_t to = Translate(addr);
    return to ? Real<int>(M_REDIRECT, to, dest) : 0;
}

template <typename T>
T* Var(const char* name) {
    return (T*)elf::Symbol(g_sky, name);
}

// What ResolveExternals takes as our base plus a place of 2.10, written into its variables, and not through AML
void AfterResolve() {
    auto set = [](const char* name, uintptr_t value) {
        if (auto* v = Var<uintptr_t>(name)) *v = value;
    };
    set("doPop", g_base + 0x8962CC);                    // _ZL5doPop, by CustomPipeRenderCB and ResetEnvMap
    set("RenderPlants", *(uintptr_t*)(g_base + 0x83FA50));  // what the slots of CPlantMgr::Render and CClouds::Render hold
    set("RenderClouds", *(uintptr_t*)(g_base + 0x8464F0));
    set("currentAlphaFunc", g_base + 0x88E774);         // RQ_Command_rqSetAlphaTest's curFunc and curVal
    set("currentAlphaFuncVal", g_base + 0x88E778);
    set("RenderState", g_base + 0xD11830);              // _ZL11RenderState, by rwIsDepthWriteOn and the like
    auto* sautils = Var<uintptr_t>("sautils");
    if (sautils && !*sautils) set("RTShadowsQuality", g_base + 0x8A76BE);  // MobileSettings::settings + 0x36
    set("ColorFilter_BackTo", 0);  // its redirects are left out
    set("BrightnessRGBGrade_BackTo", 0);
    LOGI("SkyGFX: its variables of 2.10's places set to this build's");
}

// ---- the colour filter and the brightness (ColourFilter.h) ----

uint8_t* g_filter = nullptr;  // SkyGFX's g_nColorFilter: its item of SAUtils' menu writes it too
int g_filterSeen = -1;        // what it was last
const float* g_alphaScale = nullptr;
void (*o_mobileRender)() = nullptr;

struct {
    FilterColours* colours;
    const bool *night, *infrared;
    const float *riots, *first, *second, *cap, *extra;
    int32_t* brightness;  // the slider of the game's settings, 60 its middle
} g_look;

// What the game multiplies the time of day's colours by in the dark (its s_ExtraMult, where the player's light goes
// slowly): up to twice. It steps inside the function: the frame before's is near enough.
float DarkLight() {
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    if (!(*(const uint8_t*)(g_base + 0xC90530) & 1) || *g_look.cap <= 0 || !findPlayer || !findPlayer(-1)) return 1;
    return 1 + (1 - *(const float*)(g_base + 0xC9052C) / *g_look.cap) * *g_look.extra;
}

// The game's RenderEffects, its only call. The night and the heat vision keep the game's own colours.
void H_mobileRender() {
    const FilterColours was = *g_look.colours;
    const int32_t bright = *g_look.brightness;
    bool ours = false;
    if (!*g_look.night && !*g_look.infrared) {
        const float dark = DarkLight();
        // The game's way to brighten adds a grey to the whole picture, SkyGFX's adds to what each colour is made of
        ours = ApplyFilter(*g_look.colours, *g_filter, *g_look.riots * *g_look.first * dark, *g_look.second * dark,
                           *g_alphaScale, bright > 60 ? (bright - 60) / 320.0f : 0);
    }
    if (ours && bright > 60) *g_look.brightness = 60;
    o_mobileRender();
    if (ours) *g_look.colours = was, *g_look.brightness = bright;
}

void InstallFilter() {
    const uintptr_t colours = game::Addr("_ZN10CTimeCycle16m_CurrentColoursE"), settings = game::Addr("_ZN14MobileSettings8settingsE");
    g_look = {(FilterColours*)(colours + 0x78),
              (const bool*)game::Addr("_ZN12CPostEffects14m_bNightVisionE"),
              (const bool*)game::Addr("_ZN12CPostEffects17m_bInfraredVisionE"),
              (const float*)game::Addr("gfLaRiotsLightMult"),
              (const float*)game::Addr("_ZN12CPostEffects19m_colour1MultiplierE"),
              (const float*)game::Addr("_ZN12CPostEffects19m_colour2MultiplierE"),
              (const float*)game::Addr("_ZN12CPostEffects26SCREEN_EXTRA_MULT_BASE_CAPE"),
              (const float*)game::Addr("_ZN12CPostEffects27SCREEN_EXTRA_MULT_BASE_MULTE"),
              (int32_t*)(settings + 0x290)};
    auto* filter = Var<uint8_t>("g_nColorFilter");
    g_alphaScale = Var<float>("g_fPostFXAlphaDiv");
    if (!colours || !settings || !g_look.night || !g_look.infrared || !g_look.riots || !g_look.first || !g_look.second ||
        !g_look.cap || !g_look.extra || !filter || !g_alphaScale) {
        LOGW("SkyGFX: no colour filter (a name is missing)");
        return;
    }
    g_filter = filter;
    if (!game::Hook("_ZN12CPostEffects12MobileRenderEv", (void*)&H_mobileRender, (void**)&o_mobileRender)) g_filter = nullptr;
}

// Its part takes the choice of its own ini and gives SAUtils' menu what is there: the player's goes in before and after
void StartFilter(void (*part)()) {
    const int chosen = Cfg().skygfxFilter;
    if (g_filter) *g_filter = (uint8_t)(chosen < 0 ? FILTER_PS2 : chosen);
    part();
    if (!g_filter) return;
    if (chosen >= 0) *g_filter = (uint8_t)chosen;
    g_filterSeen = *g_filter;
    LOGI("SkyGFX: colour filter %d", g_filterSeen);
}

// Its parts, as its OnAllModsLoaded calls them through its PLT. Off: the vehicles' and buildings' pipelines (RenderMeshes
// and its hooks write the render queue by the fields of 2.10).
struct Part {
    const char* symbol;
    bool on;
    void (*orig)();
};
Part g_parts[] = {
    {"_Z16ResolveExternalsv", true, nullptr},    {"_Z16StartColorfilterv", true, nullptr},
    {"_Z20StartVehiclePipelinev", false, nullptr}, {"_Z14StartMiscStuffv", true, nullptr},
    {"_Z12StartShadingv", true, nullptr},        {"_Z16StartEnvMapStuffv", true, nullptr},
    {"_Z12StartShadersv", true, nullptr},        {"_Z21StartBuildingPipelinev", false, nullptr},
    {"_Z17StartEffectsStuffv", true, nullptr},   {"_Z16StartRenderQueuev", true, nullptr},
};
template <int N>
void RunPart() {
    Part& p = g_parts[N];
    if (!g_on || !p.on || !p.orig) {
        LOGI("SkyGFX: %s left out", p.symbol);
        return;
    }
    if (N == 1) StartFilter(p.orig);
    else p.orig();
    if (N == 0) AfterResolve();
    LOGI("SkyGFX: %s done", p.symbol);
}
template <int N>
void WrapPart() {
    if (elf::Interpose(g_sky, g_parts[N].symbol, (void*)&RunPart<N>, (void**)&g_parts[N].orig) <= 0)
        LOGW("SkyGFX: its part %s not wrapped", g_parts[N].symbol);
}
template <int... N>
void WrapParts(std::integer_sequence<int, N...>) {
    (WrapPart<N>(), ...);
}

std::string BundledPath() {
    // libcoop.so runs from AML's mods: the APK's own libraries are libGame.so's folder
    void* game = dlopen("libGame.so", RTLD_NOW | RTLD_NOLOAD);
    void* sym = game ? dlsym(game, "_Z14InitialiseGamev") : nullptr;
    Dl_info info;
    if (!sym || !dladdr(sym, &info) || !info.dli_fname) return {};
    std::string path = info.dli_fname;
    size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash + 1) + kFile;
}

}  // namespace

bool Bundled() {
    static int known = -1;
    if (known < 0) {
        struct stat st;
        std::string path = BundledPath();
        known = !path.empty() && stat(path.c_str(), &st) == 0;
    }
    return known == 1;
}

bool Enabled() { return Cfg().skygfx; }

void SetEnabled(bool on) {
    Cfg().skygfx = on;
    Cfg().Save();
}

bool FilterRuns() { return g_filter != nullptr; }

int Filter() {
    return g_filter ? *g_filter : Cfg().skygfxFilter < 0 ? FILTER_PS2 : Cfg().skygfxFilter;
}

void SetFilter(int mode) {
    if (g_filter) *g_filter = (uint8_t)mode, g_filterSeen = mode;
    Cfg().skygfxFilter = mode;
    Cfg().Save();
}

void Install(bool otherFell) {
    std::string starting = ModsDir() + ".skygfx-starting";
    struct stat st;
    bool loaded = elf::Find(kFile, g_sky);
    if (!loaded) {
        // the loader left it out after the last start with it did not reach the game: off till the player turns it on.
        // Not when the player closed that run (swiped it away in the title's menu 46 s in, 30.11.2026: SkyGFX went off
        // with nothing wrong); then it is in again from the next start.
        if (stat(starting.c_str(), &st) == 0) {
            unlink(starting.c_str());
            if (otherFell) {  // the guard of the .so mods named the one it fell in: the Russian of SanLTD, 18.12
                LOGI("SkyGFX: the last start fell with another mod: in again from the next start");
            } else if (exits::LastClosedByPlayer()) {
                LOGI("SkyGFX: the last start with it was closed by the player before the game: in again from the next start");
            } else {
                if (Cfg().skygfx) SetEnabled(false);
                LOGW("SkyGFX: the last start with it did not reach the game: turned off (the SA:COOP window turns it on)");
            }
        }
        return;
    }
    elf::Library game;
    if (!elf::Find("libGame.so", game)) return;
    g_base = game.bias;
    g_on = Cfg().skygfx;
    if (g_sky.buildIdSize != sizeof kBuildId || memcmp(g_sky.buildId, kBuildId, sizeof kBuildId) != 0) {
        LOGW("SkyGFX: another build of it than the one fitted to this game: left alone");
        g_on = false;
    }
    // Our table even when it is off: a part that could not be wrapped then changes nothing of the game's
    auto** skyAml = (void**)elf::Symbol(g_sky, "aml");
    if (!skyAml || !aml) {
        LOGW("SkyGFX: its AML pointer not found: left alone");
        g_on = false;
    } else {
        g_realVt = *(void***)aml;
        memcpy(g_vt, g_realVt, sizeof g_vt);
        g_vt[M_GETLIB] = (void*)&H_getLib, g_vt[M_GETSYM] = (void*)&H_getSym, g_vt[M_HOOK] = (void*)&H_hook;
        g_vt[M_HOOKPLT] = (void*)&H_hookPlt, g_vt[M_UNPROT] = (void*)&H_unprot, g_vt[M_WRITE] = (void*)&H_write;
        g_vt[M_READ] = (void*)&H_read, g_vt[M_NOP] = (void*)&H_nop, g_vt[M_JMP] = (void*)&H_jmp, g_vt[M_RET] = (void*)&H_ret;
        g_vt[M_REDIRECT] = (void*)&H_redirect, g_vt[M_LIBHANDLE] = (void*)&H_libHandle, g_vt[M_NOP4] = (void*)&H_nop4;
        g_vt[M_HOOKB] = (void*)&H_hookB, g_vt[M_HOOKBL] = (void*)&H_hookBl, g_vt[M_HOOKBLX] = (void*)&H_hookBlx;
        *skyAml = (void*)g_proxy;
        // its hooks that write the RenderQueue of 2.10 (the shaders', the moon's; the pipelines' with their parts)
        for (const char* h : {"_Z22HookOf_AssignEmuShaderb", "_Z28HookOf_MoonMask_RenderSpritefffffhhhsfhbbff",
                              "_Z26HookOf_RenderWheelAtomicCBP8RpAtomic", "_Z27HookOf_RenderDNBuildingMeshP24RxOpenGLMeshInstanceData",
                              "_Z51HookOf_CCustomBuildingDNPipeline_CustomPipeRenderCBP10RwResEntryPvhj"})
            if (uintptr_t a = elf::Symbol(g_sky, h)) g_unsafe.insert(a);
    }
    if (g_on) InstallFilter();
    WrapParts(std::make_integer_sequence<int, sizeof g_parts / sizeof g_parts[0]>());
    LOGI("SkyGFX Mobile found: %s", g_on ? "fitted to 2.11.311 in part" : "its parts left out");
}

bool g_ran = false;    // the loader's mark is gone
bool g_world = false;  // the world has shown

// The loader's marks, SkyGFX's and those of the player's game files: a crash after this is no reason to leave them out
// next time
void Ran() {
    g_ran = true;
    unlink((ModsDir() + ".skygfx-starting").c_str());
    apk::PlayerGot(g_world);
}

// The start with it went well once the world showed for 10 s (its hooks draw it) or the game ran for a minute (the
// title's menu alone). The player's game files wait for the world: most of data is read with it (22.12, a foreign
// peds.ide felled the game there)
void Update() {
    static uint64_t since = 0, worldSince = 0;
    if (g_filter && g_filterSeen >= 0 && *g_filter != g_filterSeen) SetFilter(*g_filter);  // chosen in SAUtils' menu
    if (g_world) return;
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    uint64_t now = NowMs();
    if (!since) since = now;
    if (findPlayer && findPlayer(-1)) {
        if (!worldSince) worldSince = now;
    } else {
        worldSince = 0;
    }
    g_world = worldSince && now - worldSince > 10000;
    if (g_world || (!g_ran && now - since > 60000)) Ran();
}

}  // namespace coop::skygfx

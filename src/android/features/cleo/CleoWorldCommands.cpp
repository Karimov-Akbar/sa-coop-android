// The commands about the screen and the fingers on it, the camera, the weather, the clock, the missions and the phone.
//
// A script's picture stands in this build so (CRunningScript::CmdDrawSprite): its middle at x * W / 640 and y * H / 448,
// its width narrowed by (640 / 448) / (W / H). The commands that turn places of the screen into a script's own do the same.
#include <mod/amlmod.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "features/cleo/CleoThread.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"

namespace coop::cleo {

namespace {

using game::Field;

template <typename T>
const T* Value(const char* symbol) {  // of the game's; its place never changes
    return (const T*)game::Addr(symbol);
}

uint8_t* Camera() {
    static auto* camera = (uint8_t*)game::Addr("TheCamera");
    return camera;
}
uint8_t* ActiveCam() { return Camera() + 0x178 + 0x228 * (Field<uint8_t>(Camera(), 0x5F) % 3); }  // CCam

// ---- the fingers

bool Touches(const Fingers::Finger& f, float x, float y, float r, int milliseconds) {  // in percent of the screen
    float dx = f.x * 100 - x, dy = f.y * 100 - y;
    return f.held && dx * dx + dy * dy < r * r && (milliseconds < 0 || f.down + (uint64_t)milliseconds < RealMs());
}

void AnyIn(Thread& t, uint16_t op) {
    float x = InF(t), y = InF(t), r = InF(t);
    int milliseconds = op == 0x0CB7 ? std::max(In(t), 0) : -1;
    Fingers f;
    FingersNow(f);
    bool yes = false;
    for (int i = 0; i < Fingers::kMax; ++i) yes |= Touches(f[i], x, y, r, milliseconds);
    If(t, yes);
}

void OneIn(Thread& t, uint16_t op) {
    int32_t n = In(t);
    float x = InF(t), y = InF(t), r = InF(t);
    int milliseconds = op == 0x0CBD ? std::max(In(t), 0) : -1;
    Fingers f;
    FingersNow(f);
    If(t, n >= 0 && n < Fingers::kMax && Touches(f[n], x, y, r, milliseconds));
}

// ---- what is on the screen

bool HudShown(bool radar) {  // as CLEO+ asks it; no script runs while the game's own menu is open
    static const auto* cinematic = Value<uint32_t>("gbCineyCamProcessedOnFrame");
    static const auto* frame = Value<uint32_t>("_ZN6CTimer14m_FrameCounterE");
    static const auto* photo = Value<uint8_t>("_ZN7CWeapon13ms_bTakePhotoE");
    static const auto* hud = Value<uint8_t>("_ZN11CTheScripts11bDisplayHudE");
    static const auto* door = Value<int32_t>("_ZN17CEntryExitManager17ms_exitEnterStateE");
    static const auto* flash = Value<int16_t>("_ZN4CHud13m_ItemToFlashE");
    if (!cinematic || !frame || !photo || !hud || !door || !flash || *cinematic == *frame || *photo) return false;
    return radar ? *door > 2 && (*flash != 8 || Now() % 350 > 150) : *hud != 0;
}

void OnScreen(Thread& t, uint16_t) {  // CONVERT_3D_TO_SCREEN_2D
    static auto project = game::Fn<bool (*)(const game::CVector&, game::CVector*, float*, float*, bool, bool)>("_ZN7CSprite15CalcScreenCoorsERK5RwV3dPS0_PfS4_bb");
    game::CVector at = {InF(t), InF(t), InF(t)}, on = {};
    bool near = In(t), far = In(t);
    float w = 0, h = 0;
    bool yes = !t.ended && project(at, &on, &w, &h, far, near);
    Size s = Screen();
    OutF(t, on.x * 640 / s.w);
    OutF(t, on.y * 448 / s.h);
    OutF(t, w / s.w * 8);
    OutF(t, h / s.h * 8);
    If(t, yes);
}

int32_t* MissionFlag() {  // the scripts' own variable "a mission runs"
    static const auto* at = Value<int32_t>("_ZN11CTheScripts14OnAMissionFlagE");
    static auto* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    return at && *at > 0 ? (int32_t*)(space + *at) : nullptr;
}

// ---- the money: by the game's own command, as every script's (the others' games are told of it)
void Money(Thread& t, uint16_t) {
    int32_t player = In(t), mode = In(t), value = In(t), has = 0;
    if (t.ended || player != 0) return;
    game::Cmd(0x010B).I(0).Out(&has).Run();
    int64_t now = mode == 0 ? value : mode == 1 ? (int64_t)has + value : mode == 2 || mode == 3 || (mode == 4 && has > 0) ? (int64_t)has - value : has;
    if (mode == 3) now = std::max<int64_t>(now, 0);
    now = std::min<int64_t>(std::max<int64_t>(now, -999999999), 999999999);
    if (now != has) game::Cmd(0x0109).I(0).I((int32_t)(now - has)).Run();
}

int Megabytes(const char* what) {
    int out = 0;
    if (FILE* f = fopen("/proc/meminfo", "r")) {
        char line[96];
        while (!out && fgets(line, sizeof line, f))
            if (!strncmp(line, what, strlen(what))) out = atoi(line + strlen(what)) / 1024;
        fclose(f);
    }
    return out;
}

float Volume(bool music) {
    static auto* hardware = (void*)game::Addr("AEAudioHardware");
    static auto sfx = game::Fn<float (*)(void*)>("_ZN16CAEAudioHardware29GetEffectsMasterScalingFactorEv");
    static auto radio = game::Fn<float (*)(void*)>("_ZN16CAEAudioHardware27GetMusicMasterScalingFactorEv");
    return hardware && sfx && radio ? (music ? radio : sfx)(hardware) : 1.0f;
}

void* Pad(int32_t n) {
    static auto get = game::Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
    return n >= 0 && n < 2 ? get(n) : nullptr;
}

int g_worlds = 0;

// A number of the game's, by its name, into a variable
template <typename T, const char* const& kName>
void Show(Thread& t, uint16_t) {
    static const auto* v = Value<T>(kName);
    Out(t, v ? (int32_t)*v : 0);
}
template <const char* const& kName>
void ShowFloat(Thread& t, uint16_t) {
    static const auto* v = Value<float>(kName);
    OutF(t, v ? *v : 0);
}
constexpr const char* kOldWeather = "_ZN8CWeather14OldWeatherTypeE";
constexpr const char* kNewWeather = "_ZN8CWeather14NewWeatherTypeE";
constexpr const char* kForcedWeather = "_ZN8CWeather17ForcedWeatherTypeE";
constexpr const char* kRain = "_ZN8CWeather4RainE";
constexpr const char* kUnderWater = "_ZN8CWeather14UnderWaternessE";
constexpr const char* kNight = "_ZN25CCustomBuildingDNPipeline17m_fDNBalanceParamE";
constexpr const char* kHour = "_ZN6CClock18ms_nGameClockHoursE";
constexpr const char* kMinute = "_ZN6CClock20ms_nGameClockMinutesE";
constexpr const char* kPassedAt = "_ZN11CTheScripts21LastMissionPassedTimeE";

}  // namespace

Size Screen() {
    static auto width = game::Fn<int (*)()>("_Z17OS_ScreenGetWidthv");
    static auto height = game::Fn<int (*)()>("_Z18OS_ScreenGetHeightv");
    float w = (float)width(), h = (float)height();
    return {w > 0 ? w : 1, h > 0 ? h : 1};
}

game::CVector Moved(const void* matrix, const game::CVector& v) {  // CMatrix: right 0, forward 0x10, up 0x20, its place 0x30
    const auto* m = (const float*)matrix;
    return {m[0] * v.x + m[4] * v.y + m[8] * v.z + m[12], m[1] * v.x + m[5] * v.y + m[9] * v.z + m[13], m[2] * v.x + m[6] * v.y + m[10] * v.z + m[14]};
}

void ForgetWorld() { ++g_worlds; }

void AddWorld() {
    // the fingers, by CLEOMod
    Add(0x0CB4, [](Thread& t, uint16_t) {
        Size s = Screen();
        Out(t, (int32_t)s.w);
        Out(t, (int32_t)s.h);
    });
    Add(0x0CB5, [](Thread& t, uint16_t) {
        Fingers f;
        FingersNow(f);
        bool any = false;
        for (int i = 0; i < Fingers::kMax; ++i) any |= f[i].held;
        If(t, any);
    });
    Add(0x0CB6, AnyIn);
    Add(0x0CB7, AnyIn);
    Add(0x0CB8, [](Thread& t, uint16_t) {
        float x = InF(t), y = InF(t);
        Size s = Screen();
        OutF(t, 100 * x / s.w);
        OutF(t, 100 * y / s.h);
    });
    Add(0x0CB9, [](Thread& t, uint16_t) {
        float x = InF(t), y = InF(t);
        OutF(t, 100 * x / 640);
        OutF(t, 100 * y / 448);
    });
    Add(0x0CBA, [](Thread& t, uint16_t) { Out(t, Fingers::kMax); });
    Add(0x0CBB, [](Thread& t, uint16_t) {
        int32_t n = In(t);
        Fingers f;
        FingersNow(f);
        bool held = n >= 0 && n < Fingers::kMax && f[n].held;
        Size s = Screen();
        OutF(t, held ? f[n].x * s.w : 0);
        OutF(t, held ? f[n].y * s.h : 0);
    });
    Add(0x0CBC, OneIn);
    Add(0x0CBD, OneIn);

    // the screen
    Add(0x0E0E, [](Thread& t, uint16_t) {
        Size s = Screen();
        Out(t, (int32_t)s.w);
        Out(t, (int32_t)s.h);
    });
    Add(0x0D73, [](Thread& t, uint16_t) {
        bool real = In(t);
        Size s = Screen();
        real ? OutF(t, s.w) : Out(t, (int32_t)s.w);
        real ? OutF(t, s.h) : Out(t, (int32_t)s.h);
    });
    Add(0x0E0F, [](Thread& t, uint16_t) {
        float x = InF(t), y = InF(t);
        Size s = Screen();
        OutF(t, x * (640.0f / 448) / (s.w / s.h));
        OutF(t, y);
    });
    Add(0x0E3F, OnScreen);
    Add(0x0EB8, [](Thread& t, uint16_t) { If(t, HudShown(true)); });
    Add(0x0EB9, [](Thread& t, uint16_t) { If(t, HudShown(false)); });
    Add(0x0EC7, [](Thread& t, uint16_t) {
        float fade = Field<float>(Camera(), 0xC28);  // m_fFadeAlpha
        OutF(t, fade);
        If(t, fade > 0);
    });
    Add(0x0EB7, [](Thread& t, uint16_t) { If(t, Field<uint8_t>(Camera(), 0x43)); });  // m_bWideScreenOn
    Add(0x0E25, [](Thread& t, uint16_t) {
        static const auto* runs = Value<uint8_t>("_ZN12CCutsceneMgr10ms_runningE");
        If(t, runs && *runs);
    });
    Add(0x0D56, [](Thread& t, uint16_t) {
        static const auto* x = Value<float>("_ZN8CCoronas10SunScreenXE");
        static const auto* y = Value<float>("_ZN8CCoronas10SunScreenYE");
        OutF(t, x ? *x : 0);
        OutF(t, y ? *y : 0);
    });
    Add(0x0D57, [](Thread& t, uint16_t) {
        static const auto* to = Value<game::CVector>("_ZN10CTimeCycle13m_VectorToSunE");
        static const auto* now = Value<int32_t>("_ZN10CTimeCycle20m_CurrentStoredValueE");
        static const auto* far = Value<float>("_ZN5CDraw12ms_fFarClipZE");
        game::CVector sun = to && now ? to[*now & 15] : game::CVector{};
        float d = far ? 2 * *far : 0;
        for (float v : {sun.x, sun.y, sun.z}) OutF(t, v * d);
        If(t, sun.z > -0.1f);
    });

    // the camera
    Add(0x0E64, [](Thread& t, uint16_t) { Out(t, Field<int16_t>(ActiveCam(), 0x0E)); });
    Add(0x0EB2, [](Thread& t, uint16_t) {
        game::CVector v = {InF(t), InF(t), InF(t)}, at = Moved(Camera() + 0x970, v);  // m_mCameraMatrix
        for (float x : {at.x, at.y, at.z}) OutF(t, x);
    });
    Add(0x0EBE, [](Thread& t, uint16_t) {
        float x = InF(t), y = InF(t), z = InF(t), r = InF(t);
        const auto& at = Field<game::CVector>(ActiveCam(), 0x174);  // Source
        x -= at.x, y -= at.y, z -= at.z;
        If(t, x * x + y * y + z * z <= r * r);
    });
    Add(0x0F0E, [](Thread& t, uint16_t) {
        static auto find = game::Fn<void (*)(void*, float, game::CVector, game::CVector&, game::CVector&)>("_ZN7CCamera28Find3rdPersonCamTargetVectorEf7CVectorRS0_S1_");
        float range = InF(t);
        game::CVector from = {InF(t), InF(t), InF(t)}, camera = {}, target = {};
        if (!t.ended && find) find(Camera(), range, from, camera, target);
        for (float v : {camera.x, camera.y, camera.z, target.x, target.y, target.z}) OutF(t, v);
    });
    Add(0x0F0F, [](Thread& t, uint16_t) {
        OutF(t, Field<float>(Camera(), 0xF4));  // m_fLODDistMultiplier
        OutF(t, Field<float>(Camera(), 0xF8));  // m_fGenerationDistMultiplier
    });
    Add(0x0F10, [](Thread& t, uint16_t) {
        const auto* m = Field<const float*>(Camera(), 0x18);
        float x = 0, y = 0, z = 0;
        if (m) {
            // the angles CLEO+ gives: a degree's part of a turn, 0 to 360
            auto turn = [](float degrees) { return degrees - 360 * floorf(degrees / 360); };
            auto pitch = [&](const float* v) { return turn(atan2f(v[2], sqrtf(v[0] * v[0] + v[1] * v[1])) * 57.295776f); };
            x = pitch(m);
            y = pitch(m + 8);
            z = turn(180 - atan2f(m[1], m[0]) * 57.295776f);
        }
        for (float v : {x, y, z}) OutF(t, v);
    });
    Add(0x0F11, [](Thread& t, uint16_t) {
        OutF(t, Field<float>(Camera(), 0xE8));  // m_fDistanceToWater
        OutF(t, Field<float>(Camera(), 0xEC));  // m_fHeightOfNearestWater
    });
    Add(0x0F12, [](Thread& t, uint16_t) {
        uint32_t camera = memory::OfRecord(memory::CAMERA, Camera());
        Out(t, (int32_t)camera);
        Out(t, (int32_t)(camera + 0x170 + 528 * (Field<uint8_t>(Camera(), 0x5F) % 3u)));  // m_aCams as the 32-bit builds have it
    });

    // the weather and the clock
    Add(0x0D59, Show<int16_t, kOldWeather>);
    Add(0x0E04, Show<int16_t, kNewWeather>);
    Add(0x0E05, [](Thread& t, uint16_t) {
        static auto* v = (int16_t*)game::Addr(kNewWeather);
        int32_t n = In(t);
        if (!t.ended && v && n >= 0 && n < 23) *v = (int16_t)n;  // eWeatherType's
    });
    Add(0x0EB0, Show<int16_t, kForcedWeather>);
    Add(0x0E06, ShowFloat<kRain>);
    Add(0x0E07, [](Thread& t, uint16_t) {
        static auto* v = (float*)game::Addr(kRain);
        float rain = InF(t);
        if (!t.ended && v) *v = rain;
    });
    Add(0x0E40, Show<uint8_t, kHour>);
    Add(0x0E41, Show<uint8_t, kMinute>);
    Add(0x0E6C, ShowFloat<kNight>);
    Add(0x0E6D, ShowFloat<kUnderWater>);
    Add(0x0EBB, [](Thread& t, uint16_t) {
        static auto pass = game::Fn<void (*)(uint32_t)>("_ZN10CGameLogic8PassTimeEj");
        int32_t minutes = In(t);
        if (!t.ended && pass && minutes > 0 && minutes <= 100000) pass((uint32_t)minutes);
    });
    Add(0x0D5A, [](Thread& t, uint16_t) {
        static auto ns = game::Fn<uint8_t (*)()>("_ZN14CTrafficLights20LightForCars2_VisualEv");
        static auto we = game::Fn<uint8_t (*)()>("_ZN14CTrafficLights20LightForCars1_VisualEv");
        Out(t, ns ? ns() : 0);
        Out(t, we ? we() : 0);
    });

    // missions, cheats, the player's money and buttons
    Add(0x0E1D, [](Thread& t, uint16_t) {
        int32_t* f = MissionFlag();
        If(t, f && *f);
    });
    Add(0x0F16, [](Thread& t, uint16_t) {
        int32_t v = In(t), *f = MissionFlag();
        if (!t.ended && f) *f = v;
    });
    Add(0x0CD8, Show<int32_t, kPassedAt>);
    Add(0x0CD9, [](Thread& t, uint16_t) {
        static const auto* name = Value<char>("_ZN6CStats21LastMissionPassedNameE");
        OutText(t, name ? std::string(name, strnlen(name, 8)) : "");
    });
    Add(0x0CDA, [](Thread& t, uint16_t) {
        static const auto* failed = Value<uint8_t>("_ZN11CTheScripts18FailCurrentMissionE");
        If(t, failed && *failed);
    });
    Add(0x0E2D, [](Thread& t, uint16_t) { If(t, g_worlds <= 1); });
    Add(0x0ADC, [](Thread& t, uint16_t) {  // the last letters typed, the newest first
        static const auto* typed = Value<char>("_ZN6CCheat13m_CheatStringE");
        std::string s = InText(t), back(s.rbegin(), s.rend());
        If(t, typed && !back.empty() && !strncmp(back.c_str(), typed, back.size()));
    });
    Add(0x0ADD, [](Thread& t, uint16_t) {
        static auto make = game::Fn<void* (*)(int)>("_ZN6CCheat12VehicleCheatEi");
        int32_t model = In(t);
        If(t, !t.ended && make && model >= 400 && model < 612 && game::ModelType(model) == 6 && make(model));
    });
    Add(0x0E5D, [](Thread& t, uint16_t) {
        static const auto* on = Value<uint8_t>("_ZN6CCheat15m_aCheatsActiveE");
        int32_t n = In(t);
        If(t, on && n >= 0 && n < 111 && on[n]);
    });
    Add(0x0E5E, Money);
    Add(0x0E67, [](Thread& t, uint16_t) {
        static auto aims = game::Fn<bool (*)(void*, bool)>("_ZN4CPad9GetTargetEb");
        void* pad = Pad(In(t));
        If(t, pad && aims && aims(pad, true));
    });
    Add(0x0E8D, [](Thread& t, uint16_t) {
        static auto state = game::Fn<int16_t (*)(void*, uint16_t, uint16_t)>("_ZN14CRunningScript11GetPadStateEtt");
        int32_t pad = In(t);
        If(t, state && Pad(pad) && state(&t.s, (uint16_t)pad, 4));
    });
    Add(0x0E21, [](Thread& t, uint16_t) { OutF(t, Volume(false)); });
    Add(0x0E22, [](Thread& t, uint16_t) { OutF(t, Volume(true)); });
    Add(0x0D72, [](Thread& t, uint16_t) {
        bool real = In(t);
        for (bool music : {false, true}) real ? OutF(t, Volume(music)) : Out(t, (int32_t)Volume(music));
    });

    // the phone
    Add(0x0CD2, [](Thread& t, uint16_t) { Out(t, Megabytes("MemTotal:")); });
    Add(0x0CD3, [](Thread& t, uint16_t) { Out(t, Megabytes("MemAvailable:")); });
    Add(0x3A11, [](Thread& t, uint16_t) {
        int32_t milliseconds = In(t);
        if (!t.ended && aml && milliseconds > 0) aml->DoVibro(std::min(milliseconds, 5000));
    });
    Add(0x3A12, [](Thread&, uint16_t) {
        if (aml) aml->CancelVibro();
    });
    Add(0x3A13, [](Thread& t, uint16_t) {
        bool longer = In(t);
        std::string text = InText(t);
        if (!t.ended && aml && !text.empty()) aml->ShowToast(longer, "%s", text.c_str());
    });
    Add(0x3A14, [](Thread& t, uint16_t) { OutF(t, aml ? aml->GetBatteryLevel() : 100); });
    Add(0x3A15, [](Thread& t, uint16_t) { Out(t, aml ? aml->GetAndroidVersion() : 0); });
}

}  // namespace coop::cleo

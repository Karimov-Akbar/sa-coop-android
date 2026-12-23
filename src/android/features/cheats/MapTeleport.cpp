#include "features/cheats/MapTeleport.h"

#include <algorithm>
#include <atomic>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "features/cheats/Cheats.h"
#include "shared/game/Game.h"
#include "shared/game/Radar.h"
#include "shared/game/Script.h"
#include "shared/lang/Lang.h"
#include "shared/ui/Ui.h"
#include "shared/ui/chat/Chat.h"

namespace coop::cheats {

bool (*riding)() = nullptr;

namespace {

using game::Cmd;
using game::CVector;
using game::Field;
namespace radar = game::radar;

constexpr uint32_t kSystem = 0xFFC8C8C8, kRed = 0xFFFF6464;
// CPed: in a vehicle 0x585 bit 0, its vehicle 0x708, health 0x6AC; CVehicle: its driver 0x5A0, subclass 0x738 (6 a train),
// CPhysical's flags 0x64 (bDontApplySpeed 0x2000: FREEZE_CAR_POSITION); CPad::DisablePlayerControls 0x110
constexpr int kInCar = 0x585, kPedVehicle = 0x708, kHealth = 0x6AC, kDriver = 0x5A0, kSubclass = 0x738, kPhysFlags = 0x64;
constexpr int kPadControlsOff = 0x110, kAttachedTo = 0x150, kRemoteVehicle = 0xE0;  // CEntity::m_pAttachedTo, CPlayerInfo's

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPad)(int) = nullptr;
void (*o_mapRender)() = nullptr;
void (*LoadSceneCollision)(const CVector&) = nullptr;  // CStreaming: the collision round it, then LoadAllRequestedModels
void (*LoadScene)(const CVector&) = nullptr;
float (*FindGround)(float, float, float, bool*, void**) = nullptr;  // CWorld::FindGroundZFor3DCoord: the topmost surface
bool (*WaterLevel)(float, float, float, float*, float*, float*) = nullptr;  // CWaterLevel::GetWaterLevelNoWaves
void (*ResumeGame)() = nullptr;  // MainMenuScreen::OnResume: the menu unloaded, the game goes on
const float* g_mapOpacity = nullptr;  // mapModeOpacity: 1 while the map fills the pause menu (its items faded out)

std::atomic<uint64_t> g_mapMs{0}, g_shownMs{0};  // the map drawn, the button drawn
std::atomic<float> g_x0{0}, g_y0{0}, g_x1{0}, g_y1{0};  // the button, where the touch finds it
std::atomic<bool> g_canGo{false}, g_asked{false};
std::atomic<int> g_finger{-1};
std::string g_note;  // why the last tap moved nothing, under the button a while (the chat is not drawn under the menu)
uint64_t g_noteUntil = 0;

void H_mapRender() {
    o_mapRender();
    g_mapMs = NowMs();
}

// What holds the player now (CPad::DisablePlayerControls, 0x20 a mission's SET_PLAYER_CONTROL, 0x80 a cutscene...), but the 1
// the pause menu writes itself as it opens (Menu_SwitchOnFromGame, REA 0x71B258), which in a game of one stays there under
// the menu: the button was never live off the network (22.12.2026). What held it before the menu came is in its own copy
// (Unexported::MENU_CONTROLS); over the network the world goes on under the menu, its camera taking the 1 off each frame.
uint16_t ControlsOff() {
    static auto* before = (const uint16_t*)game::Address(game::Unexported::MENU_CONTROLS);
    void* pad = GetPad ? GetPad(0) : nullptr;
    return (uint16_t)(((pad ? Field<uint16_t>(pad, kPadControlsOff) : 0) | (before ? *before : 0)) & ~1u);
}

// why our player cannot go there now; empty: it can
std::string Why(void* me) {
    if (std::string no = Blocked(); !no.empty()) return no;  // the host's ban on cheat codes, a cutscene
    static auto* players = (const uint8_t*)game::Addr("_ZN6CWorld7PlayersE");
    // dead, held to something (a crane's hook, a seat of a script's), flying one of Zero's toys (the player's ped stays put)
    if (!me || Field<float>(me, kHealth) <= 0.0f || Field<void*>(me, kAttachedTo) || (players && Field<void*>(players, kRemoteVehicle)))
        return TR("Сейчас переместиться нельзя.", "You cannot teleport now.");
    if (game::PlayerArea(me) != 0) return TR("Из здания переместиться нельзя.", "You cannot teleport from inside a building.");
    if (ControlsOff()) return TR("Сейчас миссия не даёт переместиться.", "The mission does not let you teleport now.");
    void* v = (Field<uint8_t>(me, kInCar) & 1) ? Field<void*>(me, kPedVehicle) : nullptr;
    if (v && Field<void*>(v, kDriver) != me) return TR("Пассажиром переместиться нельзя.", "You cannot teleport as a passenger.");
    if (v && Field<int32_t>(v, kSubclass) == 6) return TR("С поезда переместиться нельзя.", "You cannot teleport from a train.");
    // a mission froze it out of the world (ZERO4's RC part): the PC's 30-31.10, one moved over fell into the bay
    if (v && (Field<uint32_t>(v, kPhysFlags) & 0x2000)) return TR("Сейчас миссия не даёт переместиться.", "The mission does not let you teleport now.");
    if (riding && riding()) return TR("Сначала сойдите с транспорта.", "Get off the vehicle first.");
    return {};
}

// the map fills the pause menu now: drawn this moment, its items faded out
bool MapShown() { return NowMs() - g_mapMs < 200 && g_mapOpacity && *g_mapOpacity >= 0.99f; }

void Go() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    const uint8_t* t = radar::Of(radar::MapTarget());
    if (!t || !LoadSceneCollision || !LoadScene || !FindGround || !ResumeGame) return;
    if (std::string no = Why(me); !no.empty()) return chat::Add(no, kRed);  // it changed since the tap: the button says it too
    float x = Field<float>(t, radar::POS), y = Field<float>(t, radar::POS + 4);
    CVector at{x, y, 0.0f};
    LoadSceneCollision(at);  // the ground there, far from ours: not loaded yet
    LoadScene(at);
    bool ground = false;
    float z = FindGround(x, y, 1000.0f, &ground, nullptr), water = 0.0f;
    bool wet = WaterLevel && WaterLevel(x, y, ground ? z : 0.0f, &water, nullptr, nullptr);
    if (!ground && !wet) {
        g_note = TR("Под меткой нет земли. Поставьте её в другое место.", "There is no ground under the marker. Put it somewhere else.");
        g_noteUntil = NowMs() + 4000;
        LOGI("Map teleport to %.0f, %.0f: no ground, no water", x, y);
        return;
    }
    if (wet && (!ground || water > z)) z = water;  // its surface, not the bottom under it
    players::MoveTo(x, y, z, 0);
    players::LevelOwnVehicle();
    Cmd(0x0373).Run();  // SET_CAMERA_BEHIND_PLAYER
    Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT: no flight of the camera from where we were
    CountCheat();
    ResumeGame();
    chat::Add(TR("Вы переместились к метке.", "You teleported to the marker."), kSystem);
    LOGI("Map teleport to %.0f, %.0f, %.1f (%s)", x, y, z, wet && z == water ? "water" : "ground");
}

}  // namespace

void InstallMapTeleport() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPad = game::Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
    LoadSceneCollision = game::Fn<decltype(LoadSceneCollision)>("_ZN10CStreaming18LoadSceneCollisionERK7CVector");
    LoadScene = game::Fn<decltype(LoadScene)>("_ZN10CStreaming9LoadSceneERK7CVector");
    FindGround = game::Fn<decltype(FindGround)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    WaterLevel = game::Fn<decltype(WaterLevel)>("_ZN11CWaterLevel20GetWaterLevelNoWavesEfffPfS0_S0_");
    ResumeGame = game::Fn<decltype(ResumeGame)>("_ZN14MainMenuScreen8OnResumeEv");
    g_mapOpacity = (const float*)game::Addr("mapModeOpacity");
    if (!g_mapOpacity || !game::Hook("_Z14Menu_MapRenderv", (void*)H_mapRender, (void**)&o_mapRender))
        LOGW("Map teleport: the map's drawing is not found, no button there");
}

bool DrawMapButton() {
    static std::string told;  // the refusal last written to the log: once a time the map is open
    if (!MapShown() || !radar::Of(radar::MapTarget())) {
        g_shownMs = 0;
        told.clear();
        return false;
    }
    std::string no = Why(FindPlayerPed ? FindPlayerPed(-1) : nullptr), label = TR("Переместиться к метке", "Teleport to the marker");
    float H = ui::ScreenH(), size = 0.034f, h = H * 0.085f, w = ui::TextWidth(label, size) + H * 0.12f;
    float x1 = ui::ScreenW() - H * 0.05f, x0 = x1 - w, y0 = H * 0.045f, y1 = y0 + h, t = std::max(2.0f, H * 0.003f);
    bool down = g_finger >= 0 && no.empty();
    ui::Pill(x0, y0, x1, y1, down ? 0xFFACCBF1 : 0xD0DCE1E6);
    ui::Pill(x0 + t, y0 + t, x1 - t, y1 - t, down ? 0xF0304050 : 0xE0101418);
    ui::Text((x0 + x1) * 0.5f, y0 + (h - ui::LineHeight(size)) * 0.5f, label, size, no.empty() ? 0xFFFFFFFF : 0xFF7A8490, ui::CENTER);
    std::string under = !no.empty() ? no : NowMs() < g_noteUntil ? g_note : "";  // why it is dim, or why it moved nothing
    if (!under.empty()) ui::Text(x1, y1 + H * 0.012f, under, 0.03f, kRed, ui::RIGHT);
    g_x0 = x0, g_y0 = y0, g_x1 = x1, g_y1 = y1;
    g_canGo = no.empty();
    if (no != told && !no.empty()) {
        void* pad = GetPad ? GetPad(0) : nullptr;
        static auto* before = (const uint16_t*)game::Address(game::Unexported::MENU_CONTROLS);
        LOGI("Map teleport: not now (%s), controls 0x%x, before the menu 0x%x", no.c_str(),
             pad ? Field<uint16_t>(pad, kPadControlsOff) : 0xFFFF, before ? *before : 0xFFFF);
    }
    told = no;
    g_shownMs = NowMs();
    return true;
}

bool MapTouch(int type, int id, int x, int y) {
    float m = ui::ScreenH() * 0.01f;  // a finger a little off it too
    bool inside = x >= g_x0 - m && x <= g_x1 + m && y >= g_y0 - m && y <= g_y1 + m;
    if (type == 2 && ui::TouchDown() && g_finger < 0 && inside && NowMs() - g_shownMs < 300) {
        g_finger = id;  // its touch stays ours until it lifts: the map neither pans nor puts a marker by it
        return true;
    }
    if (id != g_finger) return false;
    if (type == 1) {
        g_finger = -1;
        if (inside && g_canGo) g_asked = true;
    }
    return true;
}

void UpdateMapTeleport() {
    if (g_asked.exchange(false)) Go();
}

}  // namespace coop::cheats

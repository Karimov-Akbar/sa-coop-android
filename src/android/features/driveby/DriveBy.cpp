#include "features/driveby/DriveBy.h"

#include <algorithm>
#include "features/driveby/DriveByIcon.h"
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/CopyPed.h"
#include "entities/player/Players.h"
#include "shared/game/Game.h"
#include "shared/net/Session.h"
#include "shared/ui/Ui.h"
#include "shared/ui/widgets/Widgets.h"

namespace coop::driveby {

bool (*aboardGun)() = nullptr;
void (*onAboardGun)() = nullptr;

namespace {

using game::CVector;
using game::Field;

// the arm64 build's CPed (as Players.cpp's): in a vehicle (flags 0x585 bit 0), its vehicle 0x708, the active weapon's
// slot 0x8DC of its weapons at 0x730, 0x20 each (the type first); CVehicle's driver 0x5A0; TheCamera's matrix: forward
// 0x980, place 0x9A0 (CopyCameraMatrixToRWCam, as features/gunner's)
constexpr int kPedFlags = 0x585, kPedVehicle = 0x708, kWeaponSlot = 0x8DC, kWeapons = 0x730, kWeaponSize = 0x20, kDriver = 0x5A0;
constexpr int kCamForward = 0x980, kCamPlace = 0x9A0, kMatrix = 0x18;
constexpr int kPlayerData = 0x540, kDataFlags = 0x48, kFreeAiming = 8;  // CPed::m_pPlayerData, its m_bFreeAiming

void* (*FindPlayerPed)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
const uint8_t* g_camera = nullptr;

bool g_active = false;
uint64_t g_activeMs = 0;  // since when it shoots
int g_target = -1;
uint64_t g_taskMs = 0;
CVector g_dir{};  // where it shoots, flat: the camera's way, or out of our side of the car while that looks along it
bool g_hasTarget = false;  // AutoTarget found one: the crosshair goes on it
uint64_t g_camLogMs = 0;
CVector g_targetAt{};

void* Me() { return FindPlayerPed ? FindPlayerPed(-1) : nullptr; }
int Weapon(void* me) {
    int slot = Field<int8_t>(me, kWeaponSlot);
    return slot >= 0 && slot < 13 ? Field<int32_t>(me, kWeapons + slot * kWeaponSize) : 0;
}
// The guns a passenger shoots from another player's car, as the PC's (DriveByGun): the instant-hit ones, the pistols
// to the sniper rifle and the minigun, and the two rocket launchers. The game's own drive-by has the pistols, the
// sawn-off and the SMGs; the rest get their model in hand, and a launcher its turn, in CopyPed's step of the task.
void* (*WeaponInfo)(int, int8_t) = nullptr;
bool FromCar(int w) {
    void* info = w >= 22 && w <= 38 && WeaponInfo ? WeaponInfo(w, 1) : nullptr;
    return info && (Field<int32_t>(info, 0) == 1 || w == 35 || w == 36);  // CWeaponInfo::m_nWeaponFire: FIRE_INSTANT_HIT
}
void* PassengerCar(void* me) {
    if (!me || !(Field<uint8_t>(me, kPedFlags) & 1)) return nullptr;
    void* car = Field<void*>(me, kPedVehicle);
    return car && Field<void*>(car, kDriver) != me ? car : nullptr;
}
int Ammo(void* me) {
    int slot = Field<int8_t>(me, kWeaponSlot);
    return slot >= 0 && slot < 13 ? Field<int32_t>(me, kWeapons + slot * kWeaponSize + 0x0C) : 0;  // its total
}
// Our car as its driver with a gun the driver shoots from it (one hand on the wheel: the Micro SMG, the MP5, the Tec-9,
// the game's own driver's guns), as the Manual Driveby mods allow it: a car, a monster truck, a quad or a motorbike
// (CVehicle's subclass 0x738: 0, 1, 2, 9), not the kart, the tank or the hovercraft.
void* DriverCar(void* me) {
    if (!me || !(Field<uint8_t>(me, kPedFlags) & 1)) return nullptr;
    void* car = Field<void*>(me, kPedVehicle);
    if (!car || Field<void*>(car, kDriver) != me) return nullptr;
    int kind = Field<int32_t>(car, 0x738), model = Field<int16_t>(car, 0x32), w = Weapon(me);
    if ((kind != 0 && kind != 1 && kind != 2 && kind != 9) || model == 571 || model == 432 || model == 539) return nullptr;
    return (w == 28 || w == 29 || w == 32) && Ammo(me) > 0 ? car : nullptr;
}
CVector CamPlace() { return Field<CVector>(g_camera, kCamPlace); }
constexpr int kPassengers = 0x5A8;  // CVehicle's passengers, 8 seats
CVector CamFront() { return Field<CVector>(g_camera, kCamForward); }
CVector PedPos(void* ped) {
    auto* m = Field<uint8_t*>(ped, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(ped, 0x8);
}

// A passenger keeps the gun it got in with (the PC's #83: in with a pistol on purpose, it sat with the Micro SMG). At the
// end of every get-in the game takes a gun out for a drive-by (CPed::RemoveWeaponWhenEnteringVehicle, read off this
// build: with CPlayerInfo::m_bCanDoDriveBy +0x18F it switches to slot 4's Micro SMG, Tec-9 or MP5, else to the sawn-off or
// the pistol; without it only the gun's model goes, the gun in hand stays the active one). With drive-bys off for the
// call our pistol or sawn-off stays, and the shoot button's lean-out brings its model back. An SMG in hand, fists and the
// rest go the game's way; so does a bike's get-in (its argument 1).
void (*o_removeWeaponEnter)(void*, int) = nullptr;
void H_removeWeaponEnter(void* ped, int bike) {
    static auto findTask = game::Fn<void* (*)(void*, int)>("_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    static auto playerInfo = game::Fn<uint8_t* (*)(void*)>("_ZN10CPlayerPed29GetPlayerInfoForThisPlayerPedEv");
    uint8_t* info = nullptr;
    if (net::Net().Online() && !bike && ped && ped == Me() && findTask && playerInfo) {
        void* intel = Field<void*>(ped, 0x538);  // CPed::m_pIntelligence, its tasks at +8
        bool passenger = intel && (findTask((uint8_t*)intel + 8, 700) || findTask((uint8_t*)intel + 8, 712));  // ENTER_CAR_AS_PASSENGER(_TIMED)
        int w = Weapon(ped), slot = Field<int8_t>(ped, kWeaponSlot);
        int ammo = slot >= 0 && slot < 13 ? Field<int32_t>(ped, kWeapons + slot * kWeaponSize + 0x0C) : 0;  // its total
        if (passenger && FromCar(w) && w != 28 && w != 29 && w != 32 && ammo > 0) info = playerInfo(ped);
    }
    uint8_t can = info ? info[0x18F] : 0;
    if (info) info[0x18F] = 0;
    o_removeWeaponEnter(ped, bike);
    if (info) {
        info[0x18F] = can;
        LOGI("In as a passenger with gun %d: kept in hand, no SMG instead", Weapon(ped));
    }
}

// MODE_AIMWEAPON_FROMCAR (55): CTaskSimpleGangDriveBy::PlayerTarget asks for it for any player with the task, a copy's
// too. Here it put our camera into the cabin at CJ's head, looking ahead whatever side we shot to (25.11: "hard to aim",
// "crooked"). The follow camera stays while online: our lean-out aims by itself and draws its sight on its target.
void (*o_weaponMode)(void*, int16_t, int16_t, int16_t) = nullptr;
void H_weaponMode(void* camera, int16_t mode, int16_t angle, int16_t distance) {
    if (mode == 55 && net::Net().Online()) return;
    o_weaponMode(camera, mode, angle, distance);
}

// CCamera::UpdateTargetEntity takes the player for its target, not its vehicle, while the player's simplest task is a
// gang drive-by (1022): the camera followed CJ on foot, inside the cabin (25.11, mode 4). While ours leans out the vehicle
// stays its target (CCamera::m_pTargetEntity 0x938, its reference moved as the game moves it).
// The same lines of the game move the active camera's own target to the player too (REA 0x4725FC: the CCam's
// CamTargetEntity, 0x1F8 of TheCamera's cams at 0x178, 0x228 each, the active one's index at 0x5F). Only the first was
// put back, so the camera kept its follow-car mode with a person for its target, and CCam::Process_FollowCar_SA leaves at
// its first lines without a vehicle (0x45407C): from the first lean-out the camera stood where it was while the car drove
// off, till we got out, and never looked out of a window (29.11, a video; its mode in the log was 18 all along; the
// check of 26.11 was in a standing car). Nothing of the game moves that target back after the task either (CamControl
// sets it on a change of mode), so a car camera (modes 3, 16, 18, 22) of ours as a passenger whose target is our player
// gets the car, leaning out or not. A driver's lean-out of the manual drive-by (06.12.2026) the same, online or not.
bool g_leaning = false;
void (*o_updateTarget)(void*) = nullptr;
void H_updateTarget(void* camera) {
    o_updateTarget(camera);
    static auto cleanUp = game::Fn<void (*)(void*, void**)>("_ZN7CEntity19CleanUpOldReferenceEPPS_");
    static auto registerRef = game::Fn<void (*)(void*, void**)>("_ZN7CEntity17RegisterReferenceEPPS_");
    void* me = Me();
    void* car = !me ? nullptr : net::Net().Online() && PassengerCar(me) ? PassengerCar(me) : g_leaning ? DriverCar(me) : nullptr;
    if (!car || !cleanUp || !registerRef) return;
    auto toCar = [&](void** slot) {
        cleanUp(me, slot);
        *slot = car;
        registerRef(car, slot);
    };
    auto** target = (void**)((uint8_t*)camera + 0x938);
    if (g_leaning && *target == me) toCar(target);
    uint8_t* cam = (uint8_t*)camera + 0x178 + ((uint8_t*)camera)[0x5F] * 0x228;
    int mode = Field<int16_t>(cam, 0x0E);
    auto** camTarget = (void**)(cam + 0x1F8);
    if (*target == car && *camTarget == me && (mode == 3 || mode == 16 || mode == 18 || mode == 22)) toCar(camTarget);
}

// The game's two buttons of a passenger with a gun are its look left and look right as well (CPad::GetLookLeft and
// GetLookRight ask widgets 16 and 17 for a player with a drive-by gun, REA 0x49D264). By the widgets' own state the
// camera turned to a side, ahead again and behind with both as the game hid and showed them (27.11: "the camera may
// turn to one of four sides"); with neither heard it stayed behind the car and did not show where the shot went
// (29.11). The camera looks out of the side our lean-out shoots from (g_lookSide), and the shot goes along it
// (Update).
// In the manual drive-by those two buttons fire (a driver's as well): no side look of the game's, the camera is the
// finger's (g_lookSide 0), and a driver's own drive-by of the game does not start from them.
int g_lookSide = 0;  // -1 the left window, 1 the right one, 0 none
bool g_manual = false;  // the manual drive-by is on (the swap-gun button in a car, 06.12.2026)
bool (*o_lookLeft)(void*, bool) = nullptr;
bool (*o_lookRight)(void*, bool) = nullptr;
bool H_lookLeft(void* pad, bool driveBy) { return Shown() || g_manual ? g_lookSide < 0 : o_lookLeft(pad, driveBy); }
bool H_lookRight(void* pad, bool driveBy) { return Shown() || g_manual ? g_lookSide > 0 : o_lookRight(pad, driveBy); }
// The game's driver fires its own drive-by with them as well: CPad::GetCarGunFired answers 1 while widget 16 or 17 is
// held for a player with rounds in a vehicle other than the fire truck and the SWAT van (REA 0x49C53C). In the manual
// drive-by they are ours: the game's answer is no (no car of it has its own gun: DriverCar).
int (*o_carGunFired)(void*, bool, bool) = nullptr;
int H_carGunFired(void* pad, bool b1, bool b2) { return g_manual ? 0 : o_carGunFired(pad, b1, b2); }

// the game's functions of the screen and the world, resolved in Install
bool (*CalcScreen)(const CVector&, CVector*, float*, float*, bool, bool) = nullptr;  // CSprite::CalcScreenCoors
bool (*LineOfSight)(const CVector&, const CVector&, void*, void**, bool, bool, bool, bool, bool, bool, bool, bool) = nullptr;
void** g_ignoreEntity = nullptr;  // CWorld::pIgnoreEntity: a line of sight passes through it
void* (*GetPed)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
int (*GetVehicleRef)(void*) = nullptr;

// The follow camera of the manual drive-by (mode 18 on the car it shoots from) keeps its angle on the car. At speed
// CCam::Process_FollowCar_SA swung it back behind the car (14.12) two ways (REA 0x45407C): its last places (+0x1B0 and
// +0x1BC, the second for its distance) stay in the world while the car runs on, and it turns towards the way the car
// goes by CARCAM_SET[row][10] times the speed across its look. So before it the two places go with the car (moved and
// turned about it as the car since the last frame) and that factor of every row is 0 for the call; the car's speed stays
// (its field of view and the push off people and things go by it). A finger turns the camera as the game lets it.
void* g_heldCar = nullptr;     // the car of the manual drive-by (Update), or none
void* g_followCar = nullptr;   // the car the camera was held on the last time, its place and heading then
CVector g_followPos{};
float g_followHeading = 0.0f;
float* g_carcamSet = nullptr;  // CARCAM_SET: 7 rows of 15
void (*o_followCar)(void*, const CVector*, float, float, float, bool) = nullptr;
void H_followCar(void* cam, const CVector* target, float a, float b, float c, bool d) {
    void* car = Field<void*>(cam, 0x1F8);  // CCam::CamTargetEntity
    auto* m = car && car == g_heldCar && Field<uint16_t>(cam, 0x0E) == 18 ? Field<uint8_t*>(car, kMatrix) : nullptr;
    if (!m || !g_carcamSet) {
        g_followCar = nullptr;
        return o_followCar(cam, target, a, b, c, d);
    }
    CVector pos = *(CVector*)(m + 0x30);
    const CVector& f = *(CVector*)(m + 0x10);
    float heading = std::atan2(-f.x, f.y);
    if (g_followCar == car) {
        float turn = std::remainder(heading - g_followHeading, 6.2831853f), sn = std::sin(turn), cs = std::cos(turn);
        for (int at : {0x1B0, 0x1BC}) {
            CVector& p = Field<CVector>(cam, at);
            float rx = p.x - g_followPos.x, ry = p.y - g_followPos.y;
            p = {pos.x + rx * cs - ry * sn, pos.y + rx * sn + ry * cs, p.z + pos.z - g_followPos.z};
        }
    }
    float turnRate[7];
    for (int i = 0; i < 7; ++i) turnRate[i] = g_carcamSet[i * 15 + 10], g_carcamSet[i * 15 + 10] = 0.0f;
    o_followCar(cam, target, a, b, c, d);
    for (int i = 0; i < 7; ++i) g_carcamSet[i * 15 + 10] = turnRate[i];
    g_followCar = car, g_followPos = pos, g_followHeading = heading;
}

}  // namespace

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    g_camera = (const uint8_t*)game::Addr("TheCamera");
    WeaponInfo = game::Fn<decltype(WeaponInfo)>("_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponTypea");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetVehicle = game::Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetVehicleRef = game::Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    CalcScreen = game::Fn<decltype(CalcScreen)>("_ZN7CSprite15CalcScreenCoorsERK5RwV3dPS0_PfS4_bb");
    LineOfSight = game::Fn<decltype(LineOfSight)>("_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbb");
    g_ignoreEntity = (void**)game::Addr("_ZN6CWorld13pIgnoreEntityE");
    game::Hook("_ZN4CPed31RemoveWeaponWhenEnteringVehicleEi", (void*)H_removeWeaponEnter, (void**)&o_removeWeaponEnter);
    game::Hook("_ZN7CCamera22SetNewPlayerWeaponModeEsss", (void*)H_weaponMode, (void**)&o_weaponMode);
    game::Hook("_ZN7CCamera18UpdateTargetEntityEv", (void*)H_updateTarget, (void**)&o_updateTarget);
    game::Hook("_ZN4CPad11GetLookLeftEb", (void*)H_lookLeft, (void**)&o_lookLeft);
    game::Hook("_ZN4CPad12GetLookRightEb", (void*)H_lookRight, (void**)&o_lookRight);
    game::Hook("_ZN4CPad14GetCarGunFiredEbb", (void*)H_carGunFired, (void**)&o_carGunFired);
    g_carcamSet = (float*)game::Addr("CARCAM_SET");
    game::Hook("_ZN4CCam20Process_FollowCar_SAERK7CVectorfffb", (void*)H_followCar, (void**)&o_followCar);
}

namespace {

// The game's own buttons of a passenger with a gun (CTouchInterface widgets 16 and 17, bottom left, the second's arrow to
// the right): the game itself fires nothing from them in another player's car (25.11), so they are ours: our CJ leans
// out of that side. Shown: the widget's +0x58.
constexpr int kShootLeft = 16, kShootRight = 17;
bool WidgetShown(int id) {
    static auto* widgets = (const uint8_t* const*)game::Addr("_ZN15CTouchInterface10m_pWidgetsE");
    const uint8_t* w = widgets ? widgets[id] : nullptr;
    return w && w[0x58];
}
bool OnWidget(int id, float x, float y) {
    static auto* widgets = (const uint8_t* const*)game::Addr("_ZN15CTouchInterface10m_pWidgetsE");
    const uint8_t* w = widgets ? widgets[id] : nullptr;
    if (!w || !w[0x58]) return false;
    float x0 = Field<float>(w, 0x2C), y1 = Field<float>(w, 0x30), x1 = Field<float>(w, 0x34), y0 = Field<float>(w, 0x38);
    return x >= std::min(x0, x1) && x <= std::max(x0, x1) && y >= std::min(y0, y1) && y <= std::max(y0, y1);
}

// --- The manual drive-by, 06.12.2026, as the Manual Driveby mods of the mobile game do it (the passenger's and the
// driver's): a tap on the swap-gun button in a car leans CJ out, and he shoots where the camera looks (the screen's
// middle: any side, ahead and behind too, the task picks its animation by the point) while a window's button (16 or 17)
// is held; the camera is the game's follow camera, turned by a finger. Another tap ends it.
// The swap-gun button: CTouchInterface::LoadTouchControls names the widgets 0x80 bytes apart, "hud_swapgun" the 29th
// (REA 0x4FDF14). In a car it shows the mod's drive-by picture: the widget's CSprite2d is at +0x10
// (CTouchInterface::SetWidgetTexture), its RwTexture first. The game's texture is kept and put back on the way out. A
// CWidget::SetTexture of the game's with another name puts ours through CSprite2d::Delete: ours has a reference of the
// widget's own (RwTexture's refCount +0x64; its name +0x20, which SetTexture compares).
constexpr int kSwapGun = 29;
constexpr int kEnterExit = 0;  // the game's button into a car and out of it (CPad::GetExitVehicle)
void* IconTexture() {
    static void* made = nullptr;
    static bool tried = false;
    if (tried) return made;
    tried = true;
    static auto imageCreate = game::Fn<void* (*)(int, int, int)>("_Z13RwImageCreateiii");
    static auto imageAlloc = game::Fn<void* (*)(void*)>("_Z21RwImageAllocatePixelsP7RwImage");
    static auto imageDestroy = game::Fn<int (*)(void*)>("_Z14RwImageDestroyP7RwImage");
    static auto rasterCreate = game::Fn<void* (*)(int, int, int, int)>("_Z14RwRasterCreateiiii");
    static auto rasterFromImage = game::Fn<void* (*)(void*, void*)>("_Z20RwRasterSetFromImageP8RwRasterP7RwImage");
    static auto rasterDestroy = game::Fn<int (*)(void*)>("_Z15RwRasterDestroyP8RwRaster");
    static auto textureCreate = game::Fn<void* (*)(void*)>("_Z15RwTextureCreateP8RwRaster");
    if (!imageCreate || !imageAlloc || !imageDestroy || !rasterCreate || !rasterFromImage || !rasterDestroy || !textureCreate)
        return nullptr;
    void* image = imageCreate(kIconSize, kIconSize, 32);
    if (!image || !imageAlloc(image)) {
        if (image) imageDestroy(image);
        return nullptr;
    }
    int stride = Field<int32_t>(image, 0x10);  // RwImage: flags, width, height, depth, stride, then the pixels
    auto* px = Field<uint8_t*>(image, 0x18);
    for (int y = 0; y < kIconSize; ++y)
        for (int x = 0; x < kIconSize; ++x) {
            const uint8_t* in = kIcon + (y * kIconSize + x) * 2;
            uint8_t* o = px + (size_t)y * stride + x * 4;  // RwRGBA
            o[0] = o[1] = o[2] = in[0];
            o[3] = in[1];
        }
    void* raster = rasterCreate(kIconSize, kIconSize, 32, 0x04 | 0x0500);  // rwRASTERTYPETEXTURE | rwRASTERFORMAT8888
    bool set = raster && rasterFromImage(raster, image);
    imageDestroy(image);
    made = set ? textureCreate(raster) : nullptr;
    if (!made && raster) rasterDestroy(raster);
    if (made) {
        strncpy((char*)made + 0x20, "hud_driveby", 31);
        Field<uint32_t>(made, 0x60) = 0x3302;  // linear, clamped (as ui::Image)
    }
    return made;
}
void ShowIcon(bool on) {
    static auto* widgets = (uint8_t* const*)game::Addr("_ZN15CTouchInterface10m_pWidgetsE");
    static void* kept = nullptr;  // the game's texture while ours is shown
    uint8_t* w = widgets ? widgets[kSwapGun] : nullptr;
    void* mine = on || kept ? IconTexture() : nullptr;
    if (!w || !mine) return;
    void*& tex = Field<void*>(w, 0x10);
    if (on && tex != mine) {
        kept = tex, tex = mine;
        ++Field<int32_t>(mine, 0x64);
    } else if (!on) {
        if (tex == mine) tex = kept, --Field<int32_t>(mine, 0x64);
        kept = nullptr;  // put back, or the game set its own meanwhile
    }
}

// A passenger changes its gun with a tap on the HUD's weapon, as on foot (the PC's wheel while it leans out, 27.10): in
// a car the game lets nobody change weapons, and one riding with a bat or the wrong gun got out, changed and got in
// again. Round the guns that shoot from a window, with rounds; the one chosen stays in hand after getting out
// (CPed::m_nSavedWeapon 0x8D0: 55 none). Asked on Android's UI thread, done on the game's.
constexpr int kPlayerInfo = 160;  // CTouchInterface's widget of the weapon, the health and the money
std::atomic<bool> g_nextGunAsked{false};
bool NextGun(void* me) {
    static auto setWeapon = game::Fn<void (*)(void*, int)>("_ZN4CPed16SetCurrentWeaponE11eWeaponType");
    int cur = Field<int8_t>(me, kWeaponSlot);
    if (!setWeapon || cur < 0 || cur >= 13) return false;
    for (int i = 1; i < 13; ++i) {
        int slot = (cur + i) % 13;
        int w = Field<int32_t>(me, kWeapons + slot * kWeaponSize), ammo = Field<int32_t>(me, kWeapons + slot * kWeaponSize + 0x0C);
        if (!FromCar(w) || ammo <= 0) continue;
        setWeapon(me, w);
        Field<int32_t>(me, 0x8D0) = 55;
        LOGI("Passenger's gun: %d", w);
        return true;
    }
    return false;
}

CVector Plus(const CVector& a, const CVector& b, float k = 1.0f) { return {a.x + b.x * k, a.y + b.y * k, a.z + b.z * k}; }
CVector Minus(const CVector& a, const CVector& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
float Dot(const CVector& a, const CVector& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float Length(const CVector& a) { return std::sqrt(Dot(a, a)); }

constexpr int kType = 0x5A, kHealth = 0x6AC;  // CEntity's type (low 3 bits, 3 a person) and status (>> 3, 5 wrecked)

// The nearest person or vehicle within 40 m whose way from us is within 30 degrees of `dir` and on that side of the car,
// its middle (a person's chest): the game's own drive-by aims at such a one, and a phone's finger cannot aim finely
// (25.11: "hard to aim"). None: false.
bool AutoTarget(void* me, void* car, const CVector& from, const CVector& dir, CVector& out) {
    float best = 0.866f;  // cos 30
    bool found = false;
    auto look = [&](void* e, float lift) {
        if (!e || e == me || e == car || players::CopyOf(e) >= 0) return;  // the other players and what they drive: left
        CVector p = PedPos(e);
        p.z += lift;
        CVector d = Minus(p, from);
        float n = Length(d);
        if (n < 2.0f || n > 40.0f) return;
        float c = Dot(d, dir) / n;
        if (c > best) best = c, out = p, found = true;
    };
    if (GetPed)
        for (int h : game::PoolHandles("_ZN6CPools11ms_pPedPoolE")) {
            void* p = GetPed(h);
            if (p && Field<float>(p, kHealth) > 0.0f && !((Field<uint8_t>(p, kPedFlags) & 1) && Field<void*>(p, kPedVehicle) == car))
                look(p, 0.3f);  // CPed::m_fHealth 0x6AC: the dead are left
        }
    if (GetVehicle)
        for (int h : game::PoolHandles("_ZN6CPools14ms_pVehiclePoolE")) look(GetVehicle(h), 0.5f);
    return found;
}

// --- How it shoots, 04.12.2026 (holding a window's button was hard on a phone; the answers: a tap on a window's button
// and a tap on the one to shoot at, a free sight, aim only with nobody there, the camera out of the window as before):
// AUTO  a tap on a window's button: out of that window at the nearest person or car on that side (AutoTarget), aiming only
//       while there is none. Held longer than a tap, it shoots whatever there is and stops at the lift, as it did before.
// LOCK  a tap on a person or a car on the screen: out of its side at it till it dies, is wrecked, goes, or is 100 m off.
// FREE  a tap on anything else, and a finger on the screen while it shoots: at the place under the finger, kept in our
//       car's frame (it rides along, as a turret's sight would). The finger moved moves it.
// A tap on a window's button while it shoots ends it; in AUTO the other window's button changes the window.
// The fingers go from Android's UI thread to the game's as events in their order: a tap shorter than a frame is not lost
// (a state read once a frame missed it).
enum : uint8_t { EV_PRESS, EV_DOWN, EV_MOVE, EV_UP, EV_TOGGLE };
struct Ev {
    uint8_t kind;
    int id;
    float x, y;   // EV_PRESS: x the window (-1 the left, 1 the right, 0 our seat's: SA:COOP's own button)
    uint64_t ms;
};
std::mutex g_evLock;
std::vector<Ev> g_evs;
std::atomic<bool> g_open{false};  // the game's thread says: a passenger with a gun from a car, no window of ours open
std::vector<int> g_uiFingers;     // the UI thread's own: the fingers whose events go to the game's thread

void Push(uint8_t kind, int id, float x, float y) {
    std::lock_guard<std::mutex> lock(g_evLock);
    if (kind == EV_MOVE)  // a moving finger's latest place is enough
        for (auto it = g_evs.rbegin(); it != g_evs.rend(); ++it)
            if (it->id == id) {
                if (it->kind != EV_MOVE) break;
                it->x = x, it->y = y;
                return;
            }
    if (g_evs.size() < 256) g_evs.push_back({kind, id, x, y, NowMs()});
}

enum Mode { OFF, AUTO, LOCK, FREE };
Mode g_mode = OFF;
int g_side = 1;  // the window: -1 the left, 1 the right
int g_pressId = -1, g_pressSide = 0;
uint64_t g_pressMs = 0;
bool g_pressEnds = false, g_pressOwn = false;  // began while it shot: its lift ends it; SA:COOP's own button
int g_aimId = -1;
float g_aimX0 = 0, g_aimY0 = 0, g_aimX = 0, g_aimY = 0;
uint64_t g_aimMs = 0;
bool g_aimFollows = false, g_aimMoved = false;  // the finger is the sight (it shot when it went down); it slid off its place
int g_lockPed = -1, g_lockCar = -1;             // pool references: a deleted one comes back null
CVector g_freeLocal{};                          // the free sight's place in our car's frame
bool g_firing = false;
constexpr uint64_t kTapMs = 350;     // a press shorter than that and still is a tap, a longer one held
constexpr float kFreeRange = 30.0f;  // the task leans out only for a point in its gun's range: 35 m and more for any gun

void SetMode(Mode m) {
    if (m == g_mode) return;
    g_mode = m;
    static const char* const kNames[] = {"off", "the window's nearest", "a target", "a free sight"};
    LOGI("Drive-by: %s, the %s window", kNames[m], g_side < 0 ? "left" : "right");
}

int g_fireId = -1;  // the finger on a window's button in the manual drive-by: it fires while it is down
void SetManual(bool on) {
    if (on == g_manual) return;
    g_manual = on, g_fireId = -1;
    if (on) SetMode(OFF), g_pressId = g_aimId = -1;
    LOGI("Drive-by: manual %s", on ? "on" : "off");
}

// The way from the camera through that point of the screen. CSprite::CalcScreenCoors is the game's own projection, and a
// point on a plane square to the camera's front lands on the screen linearly in its offsets along that plane: three
// projections give the way back without the camera's field of view or the screen's shape.
bool ScreenWay(float sx, float sy, CVector& way) {
    if (!CalcScreen || !g_camera) return false;
    CVector p = CamPlace(), f = CamFront();
    float fn = Length(f), fl = std::hypot(f.x, f.y);
    if (fn < 0.5f || fl < 0.05f) return false;  // straight up or down
    f = {f.x / fn, f.y / fn, f.z / fn};
    CVector r{f.y / fl, -f.x / fl, 0.0f};                                                      // flat, to the right
    CVector u{r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x};           // up
    auto project = [&](float a, float b, CVector& s) {
        CVector w = Plus(p, Plus(Plus(f, r, a), u, b), 10.0f);
        float sw = 0, sh = 0;
        return CalcScreen(w, &s, &sw, &sh, true, true);
    };
    CVector s0, s1, s2;
    if (!project(0, 0, s0) || !project(0.3f, 0, s1) || !project(0, 0.3f, s2)) return false;
    float j11 = (s1.x - s0.x) / 0.3f, j21 = (s1.y - s0.y) / 0.3f, j12 = (s2.x - s0.x) / 0.3f, j22 = (s2.y - s0.y) / 0.3f;
    float det = j11 * j22 - j12 * j21;
    if (std::fabs(det) < 1e-3f) return false;
    float dx = sx - s0.x, dy = sy - s0.y;
    float a = (dx * j22 - j12 * dy) / det, b = (j11 * dy - j21 * dx) / det;
    way = Plus(Plus(f, r, a), u, b);
    float n = Length(way);
    if (n < 0.001f) return false;
    way = {way.x / n, way.y / n, way.z / n};
    return true;
}

bool RidesIn(void* e, void* car) {
    return (Field<uint8_t>(e, kType) & 7) == 3 && (Field<uint8_t>(e, kPedFlags) & 1) && Field<void*>(e, kPedVehicle) == car;
}

// What a finger at that point of the screen shows: the first thing on the way from the camera (our car, ourselves and
// whoever rides with us are passed through), else a point 60 m along it
bool ScreenPoint(void* me, void* car, float sx, float sy, CVector& out) {
    CVector way;
    if (!ScreenWay(sx, sy, way)) return false;
    CVector from = CamPlace(), farEnd = Plus(from, way, 120.0f);
    out = Plus(from, way, 60.0f);
    if (!LineOfSight || !g_ignoreEntity) return true;
    void* ignored = *g_ignoreEntity;
    *g_ignoreEntity = car;
    for (int i = 0; i < 4; ++i) {
        alignas(8) uint8_t cp[0x40] = {};  // CColPoint: its point first
        void* hit = nullptr;
        if (!LineOfSight(from, farEnd, cp, &hit, true, true, true, true, false, true, false, false)) break;
        CVector p = *(CVector*)cp;
        if (hit && (hit == me || RidesIn(hit, car))) {
            from = Plus(p, way, 0.3f);
            continue;
        }
        out = p;
        break;
    }
    *g_ignoreEntity = ignored;
    return true;
}

// a building between the camera and that point
bool Hidden(const CVector& eye, const CVector& p) {
    if (!LineOfSight) return false;
    alignas(8) uint8_t cp[0x40] = {};
    void* hit = nullptr;
    return LineOfSight(eye, p, cp, &hit, true, false, false, false, false, true, false, false);
}

// The person or car whose middle is nearest that point of the screen within its size there (a thumb's width at least):
// alive, in the camera's sight, not ours and not another player's (as AutoTarget), within 80 m.
bool Under(void* me, void* car, float sx, float sy) {
    if (!CalcScreen || !GetPedRef || !GetVehicleRef) return false;
    float thumb = ui::ScreenH() * 0.06f, best = 1.0f;
    CVector mine = PedPos(me), eye = CamPlace(), f = CamFront();
    float fl = std::hypot(f.x, f.y);
    CVector r = fl > 0.05f ? CVector{f.y / fl, -f.x / fl, 0.0f} : CVector{1.0f, 0.0f, 0.0f};
    int ped = -1, veh = -1;
    auto look = [&](void* e, float lift, float half, bool isPed) {
        if (!e || e == me || e == car || players::CopyOf(e) >= 0) return;
        CVector p = PedPos(e);
        p.z += lift;
        if (Length(Minus(p, mine)) > 80.0f) return;
        CVector s, s1;
        float sw = 0, sh = 0;
        if (!CalcScreen(p, &s, &sw, &sh, true, true) || !CalcScreen(Plus(p, r), &s1, &sw, &sh, true, true)) return;
        float metre = std::hypot(s1.x - s.x, s1.y - s.y);  // a metre there on the screen
        float score = std::hypot(s.x - sx, s.y - sy) / std::max(thumb, metre * half);
        if (score >= best || Hidden(eye, p)) return;
        best = score;
        if (isPed) ped = GetPedRef(e), veh = -1;
        else veh = GetVehicleRef(e), ped = -1;
    };
    if (GetPed)
        for (int h : game::PoolHandles("_ZN6CPools11ms_pPedPoolE")) {
            void* p = GetPed(h);
            if (p && Field<float>(p, kHealth) > 0.0f && !RidesIn(p, car)) look(p, 0.3f, 0.7f, true);
        }
    if (GetVehicle)
        for (int h : game::PoolHandles("_ZN6CPools14ms_pVehiclePoolE")) {
            void* v = GetVehicle(h);
            if (v && (Field<uint8_t>(v, kType) >> 3) != 5) look(v, 0.5f, 2.2f, false);  // not wrecked
        }
    if (ped < 0 && veh < 0) return false;
    g_lockPed = ped, g_lockCar = veh;
    return true;
}

// the locked one's middle while it is still one to shoot at
bool Locked(void* me, CVector& at) {
    void* e = g_lockPed >= 0 && GetPed ? GetPed(g_lockPed) : g_lockCar >= 0 && GetVehicle ? GetVehicle(g_lockCar) : nullptr;
    if (!e) return false;
    if (g_lockPed >= 0 ? Field<float>(e, kHealth) <= 0.0f : (Field<uint8_t>(e, kType) >> 3) == 5) return false;
    at = PedPos(e);
    at.z += g_lockPed >= 0 ? 0.3f : 0.5f;
    return Length(Minus(at, PedPos(me))) <= 100.0f;
}

void SetFree(void* me, void* car, float x, float y) {
    auto* cm = car ? Field<uint8_t*>(car, kMatrix) : nullptr;
    CVector p;
    if (!cm || !ScreenPoint(me, car, x, y, p)) return;
    CVector d = Minus(p, *(CVector*)(cm + 0x30));
    g_freeLocal = {Dot(d, *(CVector*)cm), Dot(d, *(CVector*)(cm + 0x10)), Dot(d, *(CVector*)(cm + 0x20))};
    g_lockPed = g_lockCar = -1;
    SetMode(FREE);
}

void Press(const Ev& e, int seatSide) {
    if (g_pressId >= 0) return;  // one window's button at a time
    int s = e.x < 0 ? -1 : e.x > 0 ? 1 : seatSide;
    g_pressId = e.id, g_pressSide = s, g_pressMs = e.ms, g_pressOwn = e.x == 0;
    g_pressEnds = g_mode != OFF && !(g_mode == AUTO && g_side != s);
    if (!g_pressEnds) g_side = s, SetMode(AUTO);
}
void Lift(const Ev& e) {
    if (e.ms - g_pressMs > kTapMs || g_pressEnds) SetMode(OFF);  // a hold stops at the lift, as before; a tap stays on
    g_pressId = -1;
}

void AimDown(const Ev& e) {
    if (g_aimId >= 0 || ui::GameButtonAt(e.x, e.y, 2.0f)) return;  // the game's buttons keep their taps
    float x0, y0, x1, y1;
    bool on = false;
    if (ui::GameWidget(ui::kRadarWidget, x0, y0, x1, y1, &on) && on && e.x >= x0 && e.x <= x1 && e.y >= y0 && e.y <= y1) return;
    g_aimId = e.id, g_aimX0 = g_aimX = e.x, g_aimY0 = g_aimY = e.y, g_aimMs = e.ms, g_aimMoved = false;
    g_aimFollows = g_mode != OFF;  // while it shoots a finger on the screen is the sight; else only a tap starts it
}
void AimMove(const Ev& e) {
    if (e.id != g_aimId) return;
    g_aimX = e.x, g_aimY = e.y;
    if (std::hypot(e.x - g_aimX0, e.y - g_aimY0) <= ui::ScreenH() * 0.03f) return;
    g_aimMoved = true;
    if (!g_aimFollows) g_aimId = -1;  // the camera's swipe: the game's
}
void AimUp(const Ev& e, void* me, void* car) {
    if (e.id != g_aimId) return;
    g_aimId = -1;
    if (!g_aimMoved && e.ms - g_aimMs <= kTapMs) {  // a tap: a person or a car there, else the place
        if (Under(me, car, e.x, e.y)) SetMode(LOCK), LOGI("Drive-by: at a %s", g_lockPed >= 0 ? "person" : "vehicle");
        else SetFree(me, car, e.x, e.y);
    } else if (g_aimFollows) {
        SetFree(me, car, e.x, e.y);
    }
}

}  // namespace

bool Touch(int type, int id, float x, float y) {
    bool down = type == 2 && ui::TouchDown();
    bool onGun = down && OnWidget(kPlayerInfo, x, y);
    if (onGun) g_nextGunAsked = true;
    if (down && g_open && OnWidget(kSwapGun, x, y)) {  // the manual drive-by's button: on, or off
        Push(EV_TOGGLE, id, 0.0f, 0.0f);
        return false;
    }
    auto mine = std::find(g_uiFingers.begin(), g_uiFingers.end(), id);
    if (down && mine != g_uiFingers.end()) {  // its lift went to a window of ours: gone
        g_uiFingers.erase(mine);
        Push(EV_UP, id, x, y);
        mine = g_uiFingers.end();
    }
    if (down) {
        if (!g_open || onGun) return false;
        if (g_uiFingers.size() > 10) g_uiFingers.clear();
        int side = OnWidget(kShootLeft, x, y) ? -1 : OnWidget(kShootRight, x, y) ? 1 : 0;
        g_uiFingers.push_back(id);
        if (side) Push(EV_PRESS, id, (float)side, 0.0f);
        else Push(EV_DOWN, id, x, y);
    } else if (mine != g_uiFingers.end()) {
        if (type == 1) g_uiFingers.erase(mine), Push(EV_UP, id, x, y);
        else Push(EV_MOVE, id, x, y);
    }
    return false;  // the game keeps its touch: its buttons look pressed
}

void OwnButton(int id, bool down) {
    if (!down) Push(EV_UP, id, 0.0f, 0.0f);
    else if (g_open) Push(EV_PRESS, id, 0.0f, 0.0f);
}

bool Active() { return g_mode != OFF; }

bool Shown() {
    void* me = Me();
    return net::Net().Online() && g_camera && GetPedRef && PassengerCar(me) && FromCar(Weapon(me));
}

// our own button, by the right thumb: only where the game shows no buttons of a passenger's
bool ButtonShown() {
    return Shown() && (g_pressId < 0 || g_pressOwn) && !WidgetShown(kShootLeft) && !WidgetShown(kShootRight);
}

void Update() {
    // The game shows a button for the frames it asks about it: CTouchInterface::IsHeldDown(id, n) enables it for n frames
    // (CWidget +0x88), CGame::Process starts with CTouchInterface::Clear (a frame off each, off at 0), and
    // CTouchInterface::Update after it fades it in (CWidget::ManageAlpha) while enabled. It asked about these two on the way
    // in and not after our first lean-out (26.11: they were gone, our own button by the thumb came instead, and the right
    // window could not be shot from). Asked here after the frame, so for two: the next Clear leaves one.
    static auto heldDown = game::Fn<bool (*)(int, int)>("_ZN15CTouchInterface10IsHeldDownENS_9WidgetIDsEi");
    bool shown = Shown();
    void* me = Me();
    void* car = PassengerCar(me);
    // The manual drive-by: a passenger's where the window's buttons work (shown), a driver's in its own car, online or
    // not. Its button and its picture while it may be on, the window's buttons for a driver while it is on.
    void* driverCar = g_camera && GetPedRef ? DriverCar(me) : nullptr;
    void* manualCar = shown ? car : driverCar;
    bool aboard = aboardGun && aboardGun();
    if (heldDown && (manualCar || aboard)) heldDown(kSwapGun, 2);
    if (heldDown && (shown || (g_manual && driverCar))) heldDown(kShootLeft, 2), heldDown(kShootRight, 2);
    ShowIcon(manualCar || aboard);
    bool open = (shown || driverCar || aboard) && !ui::w::Capturing();  // a window of ours over the game: nothing shoots under it
    g_open = open;
    std::vector<Ev> evs;
    {
        std::lock_guard<std::mutex> lock(g_evLock);
        evs.swap(g_evs);
    }
    // another gun: the lean-out ends for it and begins again with the new one (the task keeps the gun it began with)
    bool regun = g_nextGunAsked.exchange(false) && net::Net().Online() && car && NextGun(me);
    int seatSide = 1;
    if (car)
        for (int i = 0; i < 8; ++i)
            if (Field<void*>(car, kPassengers + i * 8) == me) seatSide = i == 1 ? -1 : 1;  // the rear left seat: the left
    if (!open || !manualCar) SetManual(false);  // out of the car, the gun put away, a window of ours
    // The car's way out: while our lean-out runs the game's car task asks nothing about it and its button (widget 0) was
    // gone, so nothing ended the drive-by but its own buttons (14.12: "the sight stays on and the car cannot be left"). The
    // button is asked for here, and a touch on it ends the drive-by; the next touch leaves the car by the game's own way
    // (CPad::GetExitVehicle: widget 0 touched, the pad's controls on).
    static auto getPad = game::Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
    static auto exitHeld = game::Fn<bool (*)(void*)>("_ZN4CPad14GetExitVehicleEv");
    if ((g_manual || g_mode != OFF || g_active) && (car || driverCar) && heldDown && getPad && exitHeld) {
        heldDown(kEnterExit, 2);
        if (void* pad = getPad(0); pad && exitHeld(pad) && (g_manual || g_mode != OFF)) {
            SetManual(false), SetMode(OFF);
            g_pressId = g_aimId = -1;
            LOGI("Drive-by: off for the way out of the car");
        }
    }
    if (!open) {
        SetMode(OFF);
        g_pressId = g_aimId = -1;
    } else {
        // In the manual drive-by a window's button fires while held and a finger on the screen turns the game's camera;
        // the passenger's taps (a window's nearest, a target, a free sight) are for the passenger without it.
        for (const Ev& e : evs) switch (e.kind) {
                case EV_TOGGLE:
                    if (manualCar) SetManual(!g_manual);
                    else if (aboard && onAboardGun) onAboardGun();
                    break;
                case EV_PRESS:
                    if (g_manual) g_fireId = g_fireId < 0 ? e.id : g_fireId;
                    else if (shown) Press(e, seatSide);
                    break;
                case EV_DOWN:
                    if (!g_manual && shown) AimDown(e);
                    break;
                case EV_MOVE:
                    if (!g_manual && shown) AimMove(e);
                    break;
                case EV_UP:
                    if (e.id == g_fireId) g_fireId = -1;
                    else if (e.id == g_pressId) Lift(e);
                    else if (shown) AimUp(e, me, car);
                    break;
            }
        if (!g_manual && g_aimId >= 0 && g_aimFollows) SetFree(me, car, g_aimX, g_aimY);  // the sight under the finger
    }
    if (g_manual) car = manualCar;  // the car it shoots from: ours as its driver too
    g_heldCar = g_manual ? car : nullptr;
    bool held = open && g_pressId >= 0 && NowMs() - g_pressMs > kTapMs;  // a window's button held: as before 04.12
    if (held) g_side = g_pressSide, SetMode(AUTO);
    CVector lockedAt{};
    if (g_mode == LOCK && !Locked(me, lockedAt)) LOGI("Drive-by: the target is down or gone"), SetMode(OFF);
    bool want = (g_manual || g_mode != OFF) && !regun;
    if (regun) g_taskMs = 0;
    // The lean-out's task puts the player's free-aim bit up as it aims and again as it ends (CTaskSimpleGangDriveBy's
    // PlayerTarget 0x61F6B8, MakeAbortable 0x61EB20), and nothing takes it down in a car. CPlayerInfo::Process lets no
    // driver out while CCamera::IsTargetingActive (a passenger it does): after the first shots the car could not be left
    // (19.12, a video; tried as a passenger before).
    void* mine = !want && me && (Field<uint8_t>(me, kPedFlags) & 1) ? Field<void*>(me, kPedVehicle) : nullptr;
    if (mine && Field<void*>(mine, kDriver) == me)  // with the rounds gone or another gun taken too (driverCar is none then)
        if (auto* data = Field<uint8_t*>(me, kPlayerData)) Field<uint16_t>(data, kDataFlags) &= (uint16_t)~kFreeAiming;
    // For half a second after a lean-out the rest still runs: a script's task starts a frame or more after it is given,
    // and one given on a tap shorter than that started after the release with nothing left here to end it.
    if (!want && !g_active && NowMs() - g_activeMs > 500) {
        g_leaning = false, g_lookSide = 0, g_firing = false;
        return;
    }
    CVector from = g_camera ? CamPlace() : CVector{}, front = g_camera ? CamFront() : CVector{};
    auto* cm = car ? Field<uint8_t*>(car, kMatrix) : nullptr;
    CVector at{};
    bool firing = false;
    g_hasTarget = false;
    if (want && cm && g_manual) {
        // where the camera looks: the first thing under the screen's middle (our car and its riders passed through), else
        // 60 m along; out of the window of its side, a little either way keeps the window; in the gun's range
        CVector right = *(CVector*)cm, o = *(CVector*)(cm + 0x30);
        if (!ScreenPoint(me, car, ui::ScreenW() * 0.5f, ui::ScreenH() * 0.5f, at)) at = Plus(from, front, 60.0f);
        g_targetAt = at;
        float lateral = Dot(Minus(at, o), right);
        if (std::fabs(lateral) > 0.3f) g_side = lateral > 0.0f ? 1 : -1;
        from = PedPos(me);
        CVector d = Minus(at, from);
        float n = Length(d);
        if (n > 0.001f) front = {d.x / n, d.y / n, d.z / n};
        if (n > kFreeRange) at = Plus(from, front, kFreeRange);
        g_hasTarget = true;
        firing = g_fireId >= 0;
    } else if (want && cm && (g_mode == LOCK || g_mode == FREE)) {
        CVector right = *(CVector*)cm, fwd = *(CVector*)(cm + 0x10), up = *(CVector*)(cm + 0x20), o = *(CVector*)(cm + 0x30);
        at = g_mode == LOCK ? lockedAt
                            : Plus(Plus(Plus(o, right, g_freeLocal.x), fwd, g_freeLocal.y), up, g_freeLocal.z);
        g_targetAt = at;
        float lateral = Dot(Minus(at, o), right);  // its window: the side of the car it is on, a little either way keeps it
        if (std::fabs(lateral) > 0.3f) g_side = lateral > 0.0f ? 1 : -1;
        from = PedPos(me);
        CVector d = Minus(at, from);
        float n = Length(d);
        if (n > 0.001f) front = {d.x / n, d.y / n, d.z / n};
        if (g_mode == FREE && n > kFreeRange) at = Plus(from, front, kFreeRange);  // the same line, in the gun's range
        g_hasTarget = firing = true;
    } else {
        // Out of the window of that side: the camera's way when it looks out of that side, else straight out of it a
        // little ahead; at the nearest person or car there when one is near that way. A passenger copy of a player on the
        // PC leans out only for a camera that looks to a side (its drive-by camera does, 25.11), and ours aims where its
        // copies do. 25.11: the old way (our seat's side whatever the camera, a held button by the thumb) was hard to aim
        // and leaned out askew.
        if (cm) {
            CVector right = *(CVector*)cm, fwd = *(CVector*)(cm + 0x10);
            CVector out{right.x * g_side, right.y * g_side, 0.0f};
            float flat = std::hypot(front.x, front.y);
            float toSide = flat > 0.01f ? (front.x * out.x + front.y * out.y) / flat : 0.0f;
            if (toSide < 0.4f)  // the camera does not look out of that side (more than 66 degrees off it)
                front = {out.x + fwd.x * 0.25f, out.y + fwd.y * 0.25f, std::clamp(front.z, -0.2f, 0.2f)};
            float n = Length(front);
            if (n > 0.001f) front = {front.x / n, front.y / n, front.z / n};
            from = PedPos(me);
        }
        // 20 m on: the task leans out only for a point in its gun's range (ManageAnim's m_bInWeaponRange)
        at = Plus(from, front, 20.0f);
        CVector target;
        g_hasTarget = want && cm && AutoTarget(me, car, from, front, target);
        if (g_hasTarget) {
            at = g_targetAt = target;
            CVector d = Minus(at, from);
            float n = Length(d);
            if (n > 0.001f) front = {d.x / n, d.y / n, d.z / n};
        }
        firing = g_hasTarget || held;  // a tap's lean-out with nobody there aims only (no rounds thrown away)
    }
    g_leaning = want;
    g_lookSide = want && !g_manual ? g_side : 0;
    g_firing = want && firing;
    g_dir = front;
    if (me && GetPedRef) {
        if (want) copyped::OwnDriveBy(me);
        peds::HoldDriveBy(me, GetPedRef(me), Weapon(me), want, g_firing, -1, at.x, at.y, at.z, g_target, g_taskMs);
    }
    if (want && g_camera && NowMs() - g_camLogMs > 1000) {  // the active camera's mode (CCamera +0x5F, cams 0x178 on 0x228 each)
        g_camLogMs = NowMs();
        LOGD("Drive-by: the camera's mode %d", Field<int16_t>(g_camera, 0x178 + g_camera[0x5F] * 0x228 + 0x0E));
    }
    // "it sometimes does not shoot" (0.3.6, two players, 22.12): what each lean-out fired, and a held fire that threw no round
    static int startAmmo = 0, fireAmmo = 0;
    static uint64_t fireSince = 0, firedMs = 0;
    static bool toldDry = false;
    if (g_firing && me) {
        if (!fireSince) fireSince = NowMs(), fireAmmo = Ammo(me), toldDry = false;
        if (!toldDry && NowMs() - fireSince > 1500 && Ammo(me) == fireAmmo) {
            toldDry = true;
            LOGI("Drive-by: fires 1.5 s with no round out: gun %d, rounds %d, mode %d, manual %d, target %d", Weapon(me), Ammo(me),
                 (int)g_mode, g_manual ? 1 : 0, g_hasTarget ? 1 : 0);
        }
    } else if (fireSince) {
        firedMs += NowMs() - fireSince, fireSince = 0;
    }
    if (want != g_active) {
        if (want) LOGI("Drive-by: ours from the window"), startAmmo = me ? Ammo(me) : 0, firedMs = 0;
        else LOGI("Drive-by: ours over, %d rounds out, fired %llu ms", startAmmo - (me ? Ammo(me) : startAmmo), (unsigned long long)firedMs);
        g_activeMs = NowMs();
    }
    g_active = want;
    if (!want) copyped::OwnDriveBy(nullptr), g_taskMs = 0;
}

bool AimDir(game::CVector& dir) {
    if (!g_active) return false;
    dir = g_dir;
    return true;
}

void Fill(proto::WireCommon& c) {
    void* me = Me();
    if (!g_active || !me || !g_camera) return;
    // A driver of the manual drive-by aims as the PC's driver does, looking left or right (L2, R2, the window of its
    // side), which the copies take for a driver's drive-by along its camera (DriveByAsOwner): its way to the point
    void* car = (Field<uint8_t>(me, kPedFlags) & 1) ? Field<void*>(me, kPedVehicle) : nullptr;
    bool driver = car && Field<void*>(car, kDriver) == me;
    c.pad.buttons |= driver ? (g_side < 0 ? proto::WirePad::B_LS2 : proto::WirePad::B_RS2)
                            : proto::WirePad::B_RS1;  // as the PC's passenger aims (R1)
    if (g_firing) c.pad.buttons |= proto::WirePad::B_CIRCLE;  // and fires: not while it only aims
    c.cam.front = {g_dir.x, g_dir.y, g_dir.z};
    c.cam.sourceOffset = {0.0f, 0.0f, 0.6f};  // from our head: the copies' point is on our line of fire
    if (driver) return;
    // As a PC owner's camera goes: the PC's copy starts its lean-out while its owner's camera still follows the car
    // (PassengerDriveBy refuses one already aiming from the car, MODE_AIMWEAPON_FROMCAR 55) and keeps it once it is 55;
    // with 55 from the start it never leaned out, with the follow camera all along it started over every frame (25.11)
    c.cam.mode = NowMs() - g_activeMs > 300 ? 55 : 4;
}

// The crosshair on the one shot at, or on the free sight's place (none without one: the middle of the screen is not where
// a side's window shoots), and a ring round the game's button of the window it shoots from (a tap leaves no finger there)
void Draw() {
    if (!g_active || (g_mode == OFF && !g_manual)) return;
    float x0, y0, x1, y1;
    bool on = false;
    if (!g_manual && ui::GameWidget(g_side < 0 ? kShootLeft : kShootRight, x0, y0, x1, y1, &on) && on)
        ui::Ring((x0 + x1) * 0.5f, (y0 + y1) * 0.5f, std::max(x1 - x0, y1 - y0) * 0.6f, 0xFFFFDC50);
    CVector s;
    float sw = 0, sh = 0;
    if (!g_hasTarget || !CalcScreen || !CalcScreen(g_targetAt, &s, &sw, &sh, true, true)) return;
    float r = ui::ScreenH() * 0.035f;
    uint32_t tint = g_mode == FREE || g_manual ? 0xFFFFFFFF : 0xFFFF5A5A;  // a person or a car it holds on: red
    if (void* t = ui::GameTexture("crosshair")) ui::Image(s.x - r, s.y - r, s.x + r, s.y + r, t, tint);
    else ui::Ring(s.x, s.y, r * 0.5f, tint);
}

}  // namespace coop::driveby

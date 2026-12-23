#include "entities/player/CopyPed.h"

#include <cmath>
#include <cstring>
#include <map>
#include <vector>

#include "common/api/protocol/PlayerWire.h"
#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"

namespace coop::copyped {

bool (*strikesByActivity)(uint8_t id) = nullptr;

namespace {

using game::Cmd;
using game::Field;
using proto::WirePad;

// the mobile build's layout (aml-psdk 2.10 for arm64; CPlayerPed::GetPadFromPlayer reads the ped type at 0x720,
// GetPlayerInfoForThisPlayerPed compares CWorld::Players[0] and [1] 0x1D8 apart, 22.11.2026)
constexpr int kSlotSize = 0x1D8, kSlotData = 0x08;      // CPlayerInfo, its m_PlayerData
constexpr int kNeverTired = 0x188;                      // CPlayerInfo::m_bDoesNotGetTired
constexpr size_t kPlayerDataSize = 0xD8;                // sizeof(CPlayerData)
constexpr int kDataGroup = 0x4C, kDataClothes = 0x08;   // CPlayerData::m_nPlayerGroup, m_pPedClothesDesc
constexpr int kPedPlayerData = 0x540;                   // CPed::m_pPlayerData
constexpr int kCamOrientation = 0x154;                  // CCamera::m_fOrientation
constexpr size_t kClothesSize = 0x78;                   // CPedClothesDesc

uint8_t* g_players = nullptr;  // CWorld::Players[2]
uint8_t* g_camera = nullptr;   // TheCamera
uint8_t* g_activeGroups = nullptr;
int8_t* g_focus = nullptr;     // CWorld::PlayerInFocus
float* g_timeScale = nullptr;
void* (*GetPed)(int) = nullptr;
void* (*GetPad)(int) = nullptr;
void (*RemoveGroup)(int) = nullptr;
void (*RebuildPlayer)(void*, bool) = nullptr;
void (*WorldRemove)(void*) = nullptr;
void (*RemoveReferences)(void*) = nullptr;
void (*DropHeld)(void*, uint8_t) = nullptr;
void (*DeletePlayerPed)(void*) = nullptr;  // CPlayerPed's deleting destructor: back to the ped pool

alignas(8) uint8_t g_data[proto::kMaxPlayers][kPlayerDataSize];  // each player's own block, kept for its next copy
int g_group = -1;  // the copies share one ped group: a CPlayerPed takes one and nothing gives it back

struct Copy {
    uint8_t id = 0;
    Input in, last;
};
std::map<void*, Copy> g_copies;
// the stats (the PC's block: 223 ints of StatTypesInt, 4 bytes between, 82 floats of StatTypesFloat; the mobile arrays
// are the same sizes, 892 and 328 bytes, apart in memory)
constexpr size_t kIntStats = 892, kFloatStats = 328, kFloatsAt = 896;
uint8_t* g_statInt = nullptr;
uint8_t* g_statFloat = nullptr;
uint8_t* g_showUpdateStats = nullptr;  // CStats::bShowUpdateStats: "a stat went up" on screen
// CStats' progress counters, 16 ints in a row from m_SprintStaminaCounter to m_LastWeaponTypeFired (the symbols'
// addresses of this build, 0xA14908 to 0xA14944): how far our running, swimming, driving and hits are towards the next
// rise of a stat
uint8_t* g_statCounters = nullptr;
constexpr size_t kStatCounters = 64;
std::map<uint8_t, std::vector<uint8_t>> g_stats;
Copy* g_current = nullptr;  // the copy the game processes now: the pad hooks answer for it
bool g_ok = false;

// Our stats over the game's work for a copy, its owner's in for that work when they are known (the PC's SaveLocal,
// ApplyRemote and RestoreLocal). The game counts a player-typed ped's deeds as the player's: its sprint, swim and the
// hits of its bullets raise CStats (CPlayerPed::SetRealMoveAnim, CTaskSimpleSwim::ProcessSwimAnims, CWeapon::Fire and
// CWeapon::DoBulletImpact: CStats::UpdateStatsWhenWeaponHit for a shooter CPed::IsPlayer says yes to). Only the two
// arrays were kept, and only in a copy's processing: the counters went on by the copy's deeds, and its shots, fired
// after the frame, raised our own weapon skill as the other player shot people beside us (29.11, by the code). One at
// a time: a copy's work is never inside another's.
struct OurStatsKept {
    uint8_t show = g_showUpdateStats ? *g_showUpdateStats : 0;
    bool kept = g_statInt && g_statFloat;
    static inline uint8_t ints[kIntStats], floats[kFloatStats], counters[kStatCounters];
    explicit OurStatsKept(uint8_t id) {
        if (g_statCounters) memcpy(counters, g_statCounters, kStatCounters);
        if (!kept) return;
        memcpy(ints, g_statInt, kIntStats), memcpy(floats, g_statFloat, kFloatStats);
        if (auto st = g_stats.find(id); st != g_stats.end())
            memcpy(g_statInt, st->second.data(), kIntStats), memcpy(g_statFloat, st->second.data() + kFloatsAt, kFloatStats);
        if (g_showUpdateStats) *g_showUpdateStats = 0;
    }
    ~OurStatsKept() {
        if (g_statCounters) memcpy(g_statCounters, counters, kStatCounters);
        if (!kept) return;
        memcpy(g_statInt, ints, kIntStats), memcpy(g_statFloat, floats, kFloatStats);
        if (g_showUpdateStats) *g_showUpdateStats = show;
    }
};

bool Ours(void* pad) { return g_current && (pad == GetPad(0) || pad == GetPad(1)); }
bool Pressed(uint16_t bit) { return (g_current->in.buttons & bit) != 0; }
bool JustPressed(uint16_t bit) { return (g_current->in.buttons & bit) && !(g_current->last.buttons & bit); }

// ---- the pad functions its player code asks (the phone's own read the touch screen first)
int16_t (*o_walkLR)(void*) = nullptr;
int16_t (*o_walkUD)(void*) = nullptr;
bool (*o_sprint)(void*, int) = nullptr;
bool (*o_jump)(void*) = nullptr;
bool (*o_jumpDown)(void*) = nullptr;
bool (*o_duck)(void*) = nullptr;
bool (*o_duckDown)(void*, void*) = nullptr;
bool (*o_target)(void*, bool) = nullptr;
bool (*o_weapon)(void*, void*, bool) = nullptr;
bool (*o_weaponDown)(void*, void*, bool, bool) = nullptr;
bool (*o_melee)(void*) = nullptr;
uint32_t (*o_meleeDown)(void*) = nullptr;  // 0, 1 the attack or 2 the other blow (REA 0x49E2C0): no bool, ours passes through
bool (*o_lookBehind)(void*) = nullptr;

int16_t H_walkLR(void* p) { return Ours(p) ? g_current->in.lx : o_walkLR(p); }
int16_t H_walkUD(void* p) { return Ours(p) ? g_current->in.ly : o_walkUD(p); }
bool H_sprint(void* p, int t) { return Ours(p) ? Pressed(WirePad::B_CROSS) : o_sprint(p, t); }
bool H_jump(void* p) { return Ours(p) ? Pressed(WirePad::B_SQUARE) : o_jump(p); }
bool H_jumpDown(void* p) { return Ours(p) ? JustPressed(WirePad::B_SQUARE) : o_jumpDown(p); }
bool H_duck(void* p) { return Ours(p) ? Pressed(WirePad::B_SHOCKL) : o_duck(p); }
bool H_duckDown(void* p, void* ped) { return Ours(p) ? JustPressed(WirePad::B_SHOCKL) : o_duckDown(p, ped); }
bool H_target(void* p, bool b) { return Ours(p) ? Pressed(WirePad::B_RS1) : o_target(p, b); }
// What the game's own code heard of our player's fire button since Players last took it (TakeFireHeard, TakeMeleeHeard):
// its questions come through these hooks too. Players asked the pad itself before, 30 times a second, and a question
// about a touch button shows that button: the sprint and attack buttons came up where the game shows none (in the water,
// with a parachute, at a minigame's table). The game's own answers are also the states in which it would act on them.
bool g_fireHeard = false, g_meleeHeard = false;
bool H_weapon(void* p, void* ped, bool b) {
    if (Ours(p)) return Pressed(WirePad::B_CIRCLE);
    bool on = o_weapon(p, ped, b);
    g_fireHeard |= on;
    return on;
}
// Goggles go on and off by the fire button going down alone: CTaskSimplePlayerOnFoot::ProcessPlayerWeapon asks a "use"
// weapon's button here, never GetWeapon, so Players heard nothing of it and the other games' copies of us never put
// theirs on (29.11: "seen from the PC it does not put the goggles on"). Night vision 44 and thermal 45 only: a blow of
// fists goes by its own buttons (BlowButtons), and a detonator's blasts are told as explosions.
bool H_weaponDown(void* p, void* ped, bool a, bool b) {
    if (Ours(p)) return JustPressed(WirePad::B_CIRCLE);
    bool on = o_weaponDown(p, ped, a, b);
    if (on && ped) {
        int slot = Field<int8_t>(ped, 0x8DC);  // CPed's active weapon slot of its weapons at 0x730, 0x20 each
        int w = slot >= 0 && slot < 13 ? Field<int32_t>(ped, 0x730 + slot * 0x20) : 0;
        if (w == 44 || w == 45) g_fireHeard = true;
    }
    return on;
}
// its owner's blow plays on it as an activity (a kick at one lying on the ground): none of its own under that one
bool StrikesByActivity() { return strikesByActivity && strikesByActivity(g_current->id); }
bool H_melee(void* p) {
    if (Ours(p)) return !StrikesByActivity() && Pressed(WirePad::B_CIRCLE);
    bool on = o_melee(p);
    g_meleeHeard |= on;
    return on;
}
// The PC's CPad::MeleeAttackJustDown: 2 for its enter key pressed while it holds its target button, 1 for its fire
// button. The 2 is the other blow (CTaskSimplePlayerOnFoot::ProcessPlayerWeapon: command 12 instead of 11), the kick and
// what a gym taught: CTaskSimpleFight::GetAvailableComboSet takes the ped's own fighting style for that command alone.
// Answered with the fire button only, the copy never kicked and showed no gym's style (27.11).
uint32_t H_meleeDown(void* p) {
    if (!Ours(p)) return o_meleeDown(p);
    if (StrikesByActivity()) return 0;
    if (Pressed(WirePad::B_RS1) && JustPressed(WirePad::B_TRIANGLE)) return 2;
    return JustPressed(WirePad::B_CIRCLE) ? 1 : 0;
}
// a fight's block: the PC's jump key with its target button (its MeleeAttackJustDown's 3), kBlock here (Players)
bool (*o_block)(void*) = nullptr;
bool H_block(void* p) { return Ours(p) ? Pressed(kBlock) : o_block(p); }
bool H_lookBehind(void* p) { return Ours(p) ? false : o_lookBehind(p); }
bool (*o_sprintDown)(void*) = nullptr;
bool (*o_swimJumpDown)(void*) = nullptr;
bool H_sprintDown(void* p) { return Ours(p) ? JustPressed(WirePad::B_CROSS) : o_sprintDown(p); }
bool H_swimJumpDown(void* p) { return Ours(p) ? JustPressed(WirePad::B_SQUARE) : o_swimJumpDown(p); }
// A dive: the PC's player goes under with its fire button going down while it swims (its CTaskSimpleSwim::
// ProcessControlInput: WeaponJustDown), this build with a dive button of its own (REA 0x49F3A8), which a copy never
// had: it swam on top in its stroke, pulled under after its owner. A phone under the water sends that button too.
bool (*o_diveDown)(void*) = nullptr;
bool H_diveDown(void* p) { return Ours(p) ? JustPressed(WirePad::B_CIRCLE) : o_diveDown(p); }
// A jetpack's thrust is the pad's accelerate and brake (CTaskSimpleJetPack::ProcessControlInput, REA 0x680C1C; the PC's
// are its cross and square buttons, a player on foot's sprint and jump keys): a copy rose and sank by nothing, pulled
// after its owner. 0 to 255, as the game's.
int (*o_accelerate)(void*) = nullptr;
int (*o_brake)(void*) = nullptr;
// The sound of a vehicle asks the pad for its pedals too, and not only for the player's own car: a train's engine, an RC
// plane's and helicopter's, a hovercraft's take pad 0's whoever drives them (the PC's ProcessDummyTrainEngine and the
// like; CAEVehicleAudioEntity's twelve callers of CPad::GetAccelerate in this build). A pad's pedal here is a question to
// the touch screen, and a question shows its button (CPad::GetAccelerate 0x49E68C: CTouchInterface::IsTouched(2)): the
// gas pedal stood on our screen while we walked wherever the host flew its toy or a train went by (27.11 and 29.11: "the
// buttons of running and of the car mix"; the log's "Buttons out of place" with the host at a toy's wheel, and after a
// teleport beside a railway). While the sound of a vehicle that is not ours to drive is serviced (H_vehicleAudio) the
// pedals are that vehicle's own (CVehicle's gas 0x608 and brake 0x60C, a copy's from its owner's states; 0 to 1 as the
// game's replay takes them for the same sound) and the screen is asked nothing.
void* g_soundCar = nullptr;
int PedalOf(void* car, int at) { return (int)(std::min(1.0f, std::max(0.0f, Field<float>(car, at))) * 255.0f); }
int H_accelerate(void* p) {
    if (g_soundCar) return PedalOf(g_soundCar, 0x608);
    return Ours(p) ? (Pressed(WirePad::B_CROSS) ? 255 : 0) : o_accelerate(p);
}
int H_brake(void* p) {
    if (g_soundCar) return PedalOf(g_soundCar, 0x60C);
    return Ours(p) ? (Pressed(WirePad::B_SQUARE) ? 255 : 0) : o_brake(p);
}

// the pad's other buttons a player on foot asks: never for a copy (they read our touches, the copy's owner does these
// in its own game: weapons it switches come in its states)
template <int N>
struct Never {
    static inline bool (*orig)(void*) = nullptr;
    static bool Hook(void* p) { return Ours(p) ? false : orig(p); }
};

// ---- its processing: with its owner's buttons and stats, our camera kept as it was (what the copy's code does to the
// camera is the copy's: the PC keeps its camera's fields aside the same way)
void (*o_process)(void*) = nullptr;
uint8_t g_cameraSaved[3504];  // sizeof TheCamera (the symbol's size)
void** g_hid = nullptr;       // CHID::m_pInstance[4]: a gamepad's or a keyboard's, none on a touch phone
uint8_t* g_settings = nullptr;  // MobileSettings::settings
constexpr int kPadControlsOff = 0x110;  // CPad::DisablePlayerControls
constexpr int kCamWeaponMode = 0x80C;   // CCamera's player weapon mode (CCamera::Using1stPersonWeaponMode)
// this phone's auto-climb option: read by CPad::GetAutoClimb and by the end of CTaskSimplePlayerOnFoot::
// PlayerControlZelda alone (the listing's two loads of the settings' +0x588)
constexpr int kAutoClimb = 0x588;
// this phone's targeting option, 0 lock-on and 1 free aim (MobileSettings::IsLockOnMode, IsFreeAimMode)
constexpr int kTargeting = 0x100;
// CPlayerData: the flags (bit 3 m_bFreeAiming) and m_fLookPitch, where a two-handed gun points (down is positive)
constexpr int kDataFlags = 0x48, kDataLookPitch = 0x68;
constexpr uint16_t kFreeAiming = 8;
// The CCam the game's code reads for a player (CCamera::Find3rdPersonCamTargetVector, REA 0x46FD90): the active one of
// TheCamera's (0x178 + 0x228 * the index at 0x5F), its mode at 0x0E, field of view 0x8C, front 0x168, source 0x174, up
// 0x18C. CTaskSimpleUseGun::AimGun and ProcessPed ask the first one's mode (TheCamera + 0x186). The crosshair's place on
// the screen is outside TheCamera (CCamera::m_f3rdPersonCHairMultX, Y).
constexpr int kCams = 0x178, kCamSize = 0x228, kActiveCam = 0x5F;
constexpr int kCamMode = 0x0E, kCamFov = 0x8C, kCamFront = 0x168, kCamSource = 0x174, kCamUp = 0x18C;
constexpr uint16_t MODE_FOLLOWPED = 4, MODE_AIMWEAPON = 53;
float* g_chairX = nullptr;
float* g_chairY = nullptr;
// Goggles a player puts on switch the screen's night or thermal vision: CPed::PutOnGoggles (REA 0x58D96C, from
// CTaskComplexUseGoggles, which CTaskSimplePlayerOnFoot::ProcessPlayerWeapon starts on the fire button) points the ped's
// state pointer (0x668) at CPostEffects::m_bNightVision or m_bInfraredVision and writes 1 there, RemoveGogglesModel
// writes 0 through it. The screen is this game's player's: a copy's goggles turned our picture green, and their taking
// off (or its weapons going) turned our own goggles' vision off. The PC's kVision.
uint8_t* g_nightVision = nullptr;
uint8_t* g_infraredVision = nullptr;
constexpr int kGogglesState = 0x668;

// a first-person weapon's view (MODE_SNIPER, MODE_ROCKETLAUNCHER, MODE_M16_1STPERSON, MODE_CAMERA, MODE_ROCKETLAUNCHER_HS)
bool FirstPerson(uint16_t mode) { return mode == 7 || mode == 8 || mode == 34 || mode == 46 || mode == 51; }

// our camera, whole, and the crosshair's place over a call of the game's code under a copy's camera
struct OursKept {
    float chairX = g_chairX ? *g_chairX : 0.0f, chairY = g_chairY ? *g_chairY : 0.0f;
    OursKept() { memcpy(g_cameraSaved, g_camera, sizeof g_cameraSaved); }
    ~OursKept() {
        memcpy(g_camera, g_cameraSaved, sizeof g_cameraSaved);
        if (g_chairX) *g_chairX = chairX;
        if (g_chairY) *g_chairY = chairY;
    }
};

// Its owner's camera in ours, as the PC's ApplyRemote puts it for its copy. What a copy's code reads of it: where its
// head looks (CPlayerPed::ProcessControl turns it to the front of a MODE_FOLLOWPED camera: a copy's head went round with
// our camera), where an arm-aimed gun points and where a shot goes (CCamera::Find3rdPersonCamTargetVector under
// MODE_AIMWEAPON: the front turned by the crosshair's place, on the line through the source). Its owner not aiming, the
// camera is a follow camera whatever ours is (ours aiming sent the copy's hip shots along our aim). A shot out of a
// first-person view goes along that view's own line: a third-person aim with the crosshair in the middle (the game
// fires a scope's bullet for the first player's type alone, CWeapon::Fire).
void OwnersCamera(void* ped, const Input& in, bool shot) {
    const proto::WireCamera& c = in.cam;
    bool aims = in.view == 2, first = aims && FirstPerson(c.mode);
    uint8_t* cam = g_camera + kCams + g_camera[kActiveCam] * kCamSize;
    auto* m = Field<uint8_t*>(ped, 0x18);
    game::CVector p = m ? *(game::CVector*)(m + 0x30) : Field<game::CVector>(ped, 0x08);
    Field<uint16_t>(cam, kCamMode) = Field<uint16_t>(g_camera + kCams, kCamMode) =
        !aims ? MODE_FOLLOWPED : first && !shot ? c.mode : MODE_AIMWEAPON;
    Field<float>(cam, kCamFov) = std::min(120.0f, std::max(10.0f, c.fov));
    Field<game::CVector>(cam, kCamFront) = {c.front.x, c.front.y, c.front.z};
    Field<game::CVector>(cam, kCamSource) = {p.x + c.sourceOffset.x, p.y + c.sourceOffset.y, p.z + c.sourceOffset.z};
    Field<game::CVector>(cam, kCamUp) = {c.up.x, c.up.y, c.up.z};
    if (g_chairX) *g_chairX = first ? 0.5f : c.chairX;
    if (g_chairY) *g_chairY = first ? 0.5f : c.chairY;
}

// Our own CJ while it flies one of Zero's toys (CPlayerInfo::m_pRemoteVehicle, 0xE0 of its slot). Its on-foot code runs
// on, frozen where it stands, and asks its buttons each frame: the stick, the sprint, the attack and the jump stood on
// the screen over the toy's own (27.11 and 29.11: "the buttons of running and of the machine mix"). For its processing
// the first pad's controls are off, as for a copy's: its code asks nothing, and the toy, processed as a vehicle, hears
// the pad as before.
void ProcessOursWithToy(void* ped) {
    void* pad0 = GetPad(0);
    int16_t was = Field<int16_t>(pad0, 0x110);  // CPad::DisablePlayerControls
    int16_t off = was ? was : 1;
    Field<int16_t>(pad0, 0x110) = off;
    o_process(ped);
    if (Field<int16_t>(pad0, 0x110) == off) Field<int16_t>(pad0, 0x110) = was;  // not a script's change
}

void H_process(void* ped) {
    auto it = g_copies.find(ped);
    // in a game with other players only: a partner's toy is the mod's own, with no mission script over its CJ
    if (it == g_copies.end() && !g_current && !g_copies.empty() && ped == Field<void*>(g_players, 0) && Field<void*>(g_players, 0xE0))
        return ProcessOursWithToy(ped);
    if (it == g_copies.end() || g_current) return o_process(ped);
    RegardAsPlayer();  // a script's SET_RELATIONSHIP comes any frame: kept up while there is a copy
    OursKept ours;
    // What the copy's code asks past our pad hooks is this phone's own input: CPlayerPed::ProcessControl makes the first
    // input instance current for any ped but CWorld::Players[1]'s (REA 0x5B69AC), and the copy is in that slot only while
    // it is made. Every touch query asks the first pad's "controls off" before its widget (CTouchInterface::IsTouched and
    // the rest), and one with frames to show turns its widget on: the copy's on-foot code put the attack and sprint
    // buttons on our screen while we flew an RC plane (27.11), climbed by our stick (CPad::GetAutoClimb), dropped its
    // target on the release of our attack button. The first pad is off and the HID instances are out for its processing:
    // it hears its owner's buttons alone. Our camera's weapon mode too: CCamera::IsTargetingActive and
    // Using1stPersonWeaponMode took our sniper's scope for the copy's (the camera comes back whole below).
    void* pad0 = GetPad(0);
    int16_t padWas = Field<int16_t>(pad0, kPadControlsOff);
    int16_t padOff = padWas ? padWas : 1;
    Field<int16_t>(pad0, kPadControlsOff) = padOff;
    void* hidWas[4] = {};
    if (g_hid) memcpy(hidWas, g_hid, sizeof hidWas), memset(g_hid, 0, sizeof hidWas);
    // Its aim is the game's own free aim, as the PC's copy has it. The touch player's code aims while the ped's free-aim
    // bit is set (CCamera::IsTargetingActive(CPlayerPed*), REA 0x475608: that bit, a target locked onto or a first-person
    // weapon mode) and sets the bit from the touch screen's aim buttons, which a copy never presses: its held target
    // button did nothing, and it aimed by a script's task along a line given a few times a second (28.11). The bit
    // follows its owner's button here, and CTaskSimplePlayerOnFoot::ProcessPlayerWeapon (0x689224)
    // gives the gun task its AIM: an arm-aimed gun points where its owner's camera aims (CTaskSimpleUseGun::AimGun,
    // 0x615E14), a two-handed one by its look pitch (CPedIK::PointGunInDirection). A first-person weapon aims under its
    // owner's weapon mode instead (the same function's branch for CCamera::Using1stPersonWeaponMode), its pitch its
    // camera's rise (only the third-person aim camera writes the look pitch: the PC's 02.11).
    const Input& in = it->second.in;
    bool aims = in.view == 2, first = aims && FirstPerson(in.cam.mode);
    Field<uint16_t>(g_camera, kCamWeaponMode) = first ? in.cam.mode : 0;
    if (in.view) OwnersCamera(ped, in, false);
    if (void* data = Field<void*>(ped, kPedPlayerData)) {
        uint16_t& flags = Field<uint16_t>(data, kDataFlags);
        flags = (uint16_t)((flags & ~kFreeAiming) | (aims && !first ? kFreeAiming : 0));
        if (in.view)
            Field<float>(data, kDataLookPitch) =
                first ? -std::atan2(in.cam.front.z, std::hypot(in.cam.front.x, in.cam.front.y)) : in.cam.lookPitch;
    }
    // It locks onto nothing by itself: with this phone's lock-on targeting the same code looked for a target for it
    // (CPlayerPed::FindWeaponLockOnTarget from ProcessPlayerWeapon whenever MobileSettings::IsLockOnMode), and the copy
    // would aim at whoever stood before it, not where its owner does. Free aim for its processing: the search ends at
    // its first line (IsFreeAimMode with no HID and no split-screen game), and the end of CPlayerPed::ProcessControl
    // leaves its free-aim bit alone (it clears it on the release of our attack button under lock-on).
    int32_t targetingWas = g_settings ? Field<int32_t>(g_settings, kTargeting) : 0;
    if (g_settings) Field<int32_t>(g_settings, kTargeting) = 1;
    // Nor is this phone's auto-climb option the copy's: with it on, a sprinting player's code jumps at whatever it can
    // climb ahead of it (PlayerControlZelda: CTaskSimpleClimb::TestForClimb, then a jump task), and the copy of a
    // player who ran into a fence went over it alone and was pulled back. Its climbs come with its owner's jump button
    // (a phone holds it through its own jump and climb, Players' Buttons).
    int32_t climbWas = g_settings ? Field<int32_t>(g_settings, kAutoClimb) : 0;
    if (g_settings) Field<int32_t>(g_settings, kAutoClimb) = 0;
    // Nor is our "never tired" the copy's: CPlayerPed::HandleSprintEnergy and ControlButtonSprint (REA 0x5B7B04,
    // 0x5BD57C) ask the player in focus, ours here (the PC's copy runs under the empty second slot's). With ours on, the
    // copy of an owner out of breath sprinted on while its owner ran, ahead of it and pulled back. It tires by its own
    // energy, as its owner does; an owner who never tires keeps it up (Players' DrivePlayer).
    uint8_t& tireless = Field<uint8_t>(g_players + *g_focus * kSlotSize, kNeverTired);
    uint8_t tirelessWas = tireless;
    tireless = 0;
    // its owner's skills for its weapons and its run, ours back after (what its processing adds to them is not ours)
    OurStatsKept stats(it->second.id);
    uint8_t night = g_nightVision ? *g_nightVision : 0, infrared = g_infraredVision ? *g_infraredVision : 0;
    g_current = &it->second;
    o_process(ped);
    if (g_current) {  // not removed inside its own processing (Remove)
        g_current->last = g_current->in;
        Field<void*>(ped, kGogglesState) = nullptr;  // its goggles taken off later switch nothing of ours off
    }
    g_current = nullptr;
    if (g_nightVision) *g_nightVision = night;
    if (g_infraredVision) *g_infraredVision = infrared;
    if (g_hid) memcpy(g_hid, hidWas, sizeof hidWas);
    tireless = tirelessWas;
    if (g_settings) Field<int32_t>(g_settings, kAutoClimb) = climbWas, Field<int32_t>(g_settings, kTargeting) = targetingWas;
    if (Field<int16_t>(pad0, kPadControlsOff) == padOff) Field<int16_t>(pad0, kPadControlsOff) = padWas;  // not a script's change
}

// A gun on foot fires after the frame's processing (CTaskSimpleUseGun::SetPedPosition from
// CPedIntelligence::ProcessAfterPreRender, REA 0x616C0C: FireGun for each hand due, the bits at 0x15), out of the copy's
// own processing: CWeapon::FireInstantHit (0x6FA408) took a player's shot from our camera whenever ours aimed (its modes
// 49, 53, 55, 65) and sent it along the copy's facing otherwise, wherever its owner aimed. A shot due fires under its
// owner's camera, as the PC's HookUseGunPosition; its skill there is its owner's already (H_weaponSkill).
bool (*o_useGunPosition)(void*, void*) = nullptr;
bool H_useGunPosition(void* task, void* ped) {
    auto it = ped && !g_current && (Field<uint8_t>(task, 0x15) & 3) ? g_copies.find(ped) : g_copies.end();
    if (it == g_copies.end()) return o_useGunPosition(task, ped);
    OurStatsKept stats(it->second.id);  // its bullets' hits are its owner's skill, not ours
    // our camera back after any shot of its: a sniper's bullet shakes the camera and a first-person rifle's kicks its
    // angles for a shooter of a player's type, whoever that is (CWeapon::FireSniper 0x6FBAB0, FireM16_1stPerson 0x6FBE58)
    OursKept ours;
    // the input its processing ran with: the one this shot was decided by
    if (it->second.last.view) OwnersCamera(ped, it->second.last, true);
    return o_useGunPosition(task, ped);
}

// The touch player's first-person weapons wait for the aim button (CPad::WeaponUsesTargetingButton asks the gun of
// this game's player, whoever is processed): with a sniper rifle, a launcher or a camera in our own hands a copy's gun of
// that kind was only held down (ProcessPlayerWeapon's passive branch). A copy uses no button of this phone.
bool (*o_usesTargetButton)(void*) = nullptr;
bool H_usesTargetButton(void* pad) { return g_current ? false : o_usesTargetButton(pad); }

// The interface's own sounds are our player's: a copy's processing asked for them too. Its fire button pressed with a
// sniper rifle or a rocket launcher out of its scope is the game's "cannot fire" click (CPlayerPed::ProcessControl:
// frontend events 0x29, 0x2A), heard here at its owner's shots.
void (*o_frontendSound)(void*, int, float, float) = nullptr;
void H_frontendSound(void* audio, int event, float volume, float speed) {
    if (!g_current) o_frontendSound(audio, event, volume, speed);
}

// A player's weapon skill comes from CStats (CPed::GetWeaponSkill), its owner's in the copy's processing but ours
// everywhere else: the hitman's second pistol drawn (CVisibilityPlugins::RenderWeaponPedsForPC) and a shot after the
// frame (CTaskSimpleUseGun::SetPedPosition fires only a gun whose info is still that of the skill) took ours, and a copy
// of a hitman held one pistol (24.11). For a copy the skill's stat is its owner's for the call.
int (*o_weaponSkill)(void*, int) = nullptr;
int (*SkillStatOf)(int) = nullptr;  // CWeaponInfo::GetSkillStatIndex
int H_weaponSkill(void* ped, int type) {
    auto it = ped && !g_current ? g_copies.find(ped) : g_copies.end();
    if (it == g_copies.end() || !SkillStatOf || !g_statFloat) return o_weaponSkill(ped, type);
    auto st = g_stats.find(it->second.id);
    int stat = type >= 22 && type <= 34 ? SkillStatOf(type) : -1;  // the guns with skills (CWeaponInfo::TypeHasSkillStats)
    if (st == g_stats.end() || stat < 0 || stat * 4 >= (int)kFloatStats) return o_weaponSkill(ped, type);
    float& ours = ((float*)g_statFloat)[stat];
    float was = ours;
    memcpy(&ours, st->second.data() + kFloatsAt + stat * 4, 4);
    int skill = o_weaponSkill(ped, type);
    ours = was;
    return skill;
}

// The phone's CWorld::Process makes the second player's input current (CHID::currentInstanceIndex = the driver's ped
// type) while it processes a vehicle driven by a ped of the second player's type: a copy's. FindPlayerPed of any number
// then answers CWorld::Players[1], empty but while a copy is made: CAutomobile::ProcessAI read the player's wanted level
// through it (null + 0x540) whenever our CJ sat in another vehicle (25.11, a taxi job for two). The players' own then,
// as in a game of one (FindPlayerVehicle never looks at that index).
const int32_t* g_hidIndex = nullptr;
void* (*o_findPlayerPed)(int) = nullptr;
void* H_findPlayerPed(int id) {
    void* ped = o_findPlayerPed(id);
    if (ped || id > 1 || *g_hidIndex != 1) return ped;
    return Field<void*>(g_players + (id < 0 ? *g_focus : id) * kSlotSize, 0);
}

// a copy is no player of a slot (it is in CWorld::Players[1] only while it is made): the game asked its CPlayerInfo
// and got none
void* (*o_playerInfo)(void*) = nullptr;
void* H_playerInfo(void* ped) {
    if (g_copies.count(ped)) return g_players + kSlotSize;
    return o_playerInfo(ped);
}

// A copy's shots and blows only show here: the game of its player tells their hits (the PC's Damage.cpp). Hurting
// cars of this game by its replayed fire button, it wrecked them twice, once in each game. People: entities/ped's
// damage hook (with the players' friendly fire and the copies' blasts).
void (*o_carDamage)(void*, void*, int, float, game::CVector) = nullptr;
void H_carDamage(void* car, void* by, int weapon, float damage, game::CVector at) {
    if (by && g_copies.count(by)) return;
    o_carDamage(car, by, weapon, damage, at);
}

// The gang drive-by task takes a player's aim from its pad and our camera (CTaskSimpleGangDriveBy::ProcessPed asks
// CPed::IsPlayer, then PlayerTarget and the camera's aim vector), which a copy has not here: its owner's drive-by
// (Players' DriveByAsOwner: the task with its owner's point) never leaned out (24.11). While the task runs on a copy the
// copy is a person to it (CPed::m_nPedType 0x720, a player's below 2): it aims at the task's point and fires at its rate.
constexpr int kPedType = 0x720, PEDTYPE_CIVMALE = 4;
bool (*o_gangDriveBy)(void*, void*) = nullptr;
void* g_ownDriveBy = nullptr;  // our own player while the drive-by of features/driveby runs: the same way for it
// The gun in hand has its model. The task takes out the models of the game's own drive-by guns only (the pistols, the
// sawn-off, the SMGs) and a get-in puts a gun's model away: with a rifle the PC's passenger leans out too, and a copy or
// our own player shot it from the fingers (the PC's #65). CPed: m_pWeaponObject 0x650, the active slot 0x8DC of the
// weapons at 0x730 (0x20 each, the type first); CWeaponInfo::m_nModelId 0x0C (CPed::AddWeaponModel of this build).
void* GunInfo(int w) {
    static auto weaponInfo = game::Fn<void* (*)(int, int8_t)>("_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponTypea");
    return w >= 22 && w <= 38 && weaponInfo ? weaponInfo(w, 1) : nullptr;
}
int GunOf(void* ped) {
    int slot = Field<int8_t>(ped, 0x8DC);
    return slot >= 0 && slot < 13 ? Field<int32_t>(ped, 0x730 + slot * 0x20) : 0;
}
void GunInHand(void* ped) {
    static auto addModel = game::Fn<void (*)(void*, int)>("_ZN4CPed14AddWeaponModelEi");
    if (Field<void*>(ped, 0x650) || !addModel) return;
    void* info = GunInfo(GunOf(ped));
    int model = info ? Field<int32_t>(info, 0x0C) : 0;
    if (model > 0 && game::ModelReady(model)) addModel(ped, model);
}
// A passenger's rocket launcher (the PC's DriveByWeaponOk; rockets are a passenger's only there). The task's step ends
// at once for a gun that is not instant-hit: its first lines read CWeaponInfo::m_nWeaponFire of the gun in hand. For
// the step the launcher's says "instant hit". CWeapon::Fire goes by the gun's type, so the rocket is a rocket; fired by
// a person (the type the step runs with) it goes to the task's point, and not at one nearer than 8 m. A copy's rocket
// is its owner's game's to send: CProjectileInfo::AddProjectile's hook (Fire.cpp) drops the copy's own. A person's
// heat-seeking rocket gets no direction from CWeapon::FireProjectile (it gives one to rocket 19 alone): Fire.cpp's
// hook gives our passenger's the way its lean-out aims.
void* PassengersLauncher(void* ped) {
    int w = GunOf(ped);
    void* car = (Field<uint8_t>(ped, 0x585) & 1) ? Field<void*>(ped, 0x708) : nullptr;  // in a vehicle, which
    return (w == 35 || w == 36) && car && Field<void*>(car, 0x5A0) != ped ? GunInfo(w) : nullptr;  // not its driver
}
bool H_gangDriveBy(void* task, void* ped) {
    if (!ped || (!g_copies.count(ped) && ped != g_ownDriveBy)) return o_gangDriveBy(task, ped);
    int32_t& type = Field<int32_t>(ped, kPedType);
    int32_t was = type;
    type = PEDTYPE_CIVMALE;
    void* launcher = PassengersLauncher(ped);
    int32_t fires = launcher ? Field<int32_t>(launcher, 0) : 0;
    if (launcher) Field<int32_t>(launcher, 0) = 1;  // FIRE_INSTANT_HIT
    GunInHand(ped);
    bool done = o_gangDriveBy(task, ped);
    if (!done) GunInHand(ped);  // put away in the task's own step: the frame is drawn with it (the PC's #35)
    if (launcher) Field<int32_t>(launcher, 0) = fires;
    type = was;
    return done;
}

// Every vehicle's sound (CAEVehicleAudioEntity::Service, from each vehicle's ProcessControl) takes a player-typed driver
// (CPed::IsPlayer: m_nPedType below 2, read off this build's code) for the player: a copy's car turned our radio on and
// took over our engine sounds, and with both players driving the two cars fought over one radio (the PC's
// HookVehicleAudioService). For its sound a copy at the wheel is a network player (type 2). CAEAudioEntity's entity +8.
// not ours to drive (our player at its wheel, or our toy: CPlayerInfo::m_pRemoteVehicle 0xE0), in a game with other
// players only
bool NotOursToDrive(void* car) {
    const uint8_t* slot = g_players && g_focus ? g_players + *g_focus * kSlotSize : nullptr;
    if (!car || !slot || g_copies.empty()) return false;
    return Field<void*>(car, 0x5A0) != Field<void*>(slot, 0) && car != Field<void*>(slot, 0xE0);
}
void (*o_vehicleAudio)(void*) = nullptr;
void H_vehicleAudio(void* audio) {
    void* car = audio ? Field<void*>(audio, 8) : nullptr;
    void* driver = car ? Field<void*>(car, 0x5A0) : nullptr;
    int32_t* type = driver && g_copies.count(driver) ? &Field<int32_t>(driver, kPedType) : nullptr;
    int32_t was = type ? *type : 0;
    if (type && was < 2) *type = 2;  // PEDTYPE_PLAYER_NETWORK
    // not ours to drive: its sound's pedals are its own (H_accelerate)
    g_soundCar = NotOursToDrive(car) ? car : nullptr;
    o_vehicleAudio(audio);
    g_soundCar = nullptr;
    if (type && was < 2) *type = was;
}

// A bicycle's wheel asks pad 0 for the gas pedal whoever rides it (CVehicle::ProcessBikeWheel, REA 0x6DAE50: a BMX
// nearly at rest that has a driver), and the pedal flashed on our screen as we walked near a passer-by's bicycle of
// another game (30.11.2026: "sometimes it shows for a moment", the log's "Buttons out of place" two seconds after a
// copy of bicycle 509 was made). Not ours to ride: its own gas, as for the sounds.
using BikeWheelFn = void (*)(void*, void*, void*, void*, void*, int, float, float, float, float, char, float*, void*, int, uint16_t);
BikeWheelFn o_bikeWheel = nullptr;
void H_bikeWheel(void* bike, void* fwd, void* right, void* speed, void* point, int onGround, float thrust, float brake,
                 float adhesion, float destab, char wheel, float* wheelSpeed, void* state, int special, uint16_t status) {
    void* was = g_soundCar;
    if (NotOursToDrive(bike)) g_soundCar = bike;
    o_bikeWheel(bike, fwd, right, speed, point, onGround, thrust, brake, adhesion, destab, wheel, wheelSpeed, state, special, status);
    g_soundCar = was;
}

// The water under a copy tied onto a vehicle (aboard, a gunner): CPed::ProcessBuoyancy counts a player as on its boat when
// it stands in contact with it or a line down from it meets the boat, but the copy is tied on with its collision on and
// the boat's off for it, so it neither stands on it nor is ever in contact. Its water raised the in-water event and a
// player's swim (the PC's 14.11: standing on a fast boat or on waves, the copy went under the boat and behind it; a
// likely cause). Its attachment holds it (CPhysical::m_pAttachedTo 0x150), and its own game decides whether it is in the
// water: here there is none for it. CPhysical's flags at 0x64 as the PC's: submerged bit 8, touching water bit 27.
void (*o_buoyancy)(void*) = nullptr;
void H_buoyancy(void* ped) {
    if (ped && Field<void*>(ped, 0x150) && g_copies.count(ped)) {
        Field<uint32_t>(ped, 0x64) &= ~((1u << 8) | (1u << 27));
        return;
    }
    o_buoyancy(ped);
}

// CClothes::ConstructPedModel asks for the walk set of the body it builds by this game's stats (fat 55, muscular 56:
// CClothes::GetPlayerMotionGroupToLoad of this build) and lets the other one go (SetModelIsDeletable). A copy walks with
// its owner's body: our CJ's rebuild let a muscular copy's set go, the streaming could drop it while the copy stood, and
// its next walk would read an empty set (the PC's crash in CTaskSimplePlayerOnFoot::PlayerControlZelda, 0x68861B, the
// other way round). The copies' sets are asked for again at once, not a second later (KeepWalkSets).
void (*o_motionAnims)() = nullptr;
void H_motionAnims() {
    o_motionAnims();
    KeepWalkSets(true);
}

template <typename F>
bool HookFn(const char* name, F hook, F* original) {
    return game::Hook(name, (void*)hook, (void**)original);
}

// Our voice in a skin (the PC's Players::SetModel, 11.11): the game makes a ped's speech once, CJ's in CPlayerPed's
// constructor, and in a skin we spoke as CJ. Made anew from the model as a ped of it has it
// (CAEPedSpeechAudioEntity::Initialise: its voice type and voice, its sex from its ped type; CPed's speech at 0x340 here,
// initialised 0xB8, type 0xBA, voice 0xBC, 0x12C bytes written by it), CJ's again on model 0. A model with no voice keeps
// the one we had. The others hear our lines as they are (features/ped-speech sends the sound, not the voice).
void OurSpeechOf(void* ped, int model) {
    static auto stop = game::Fn<void (*)(void*)>("_ZN23CAEPedSpeechAudioEntity17StopCurrentSpeechEv");
    static auto init = game::Fn<void (*)(void*, void*)>("_ZN23CAEPedSpeechAudioEntity10InitialiseEP7CEntity");
    if (!stop || !init) return;
    auto* speech = (uint8_t*)ped + 0x340;
    stop(speech);
    uint8_t kept[0x130];
    memcpy(kept, speech, sizeof kept);
    init(speech, ped);
    bool voiced = speech[0xB8] != 0;
    if (!voiced) memcpy(speech, kept, sizeof kept);
    LOGI("Our speech: model %d's%s (type %d, voice %d)", model, voiced ? "" : " has none, the one before kept",
         Field<int16_t>(speech, 0xBA), Field<int16_t>(speech, 0xBC));
}

}  // namespace

void OwnDriveBy(void* ped) { g_ownDriveBy = ped; }

bool Install() {
    using game::Addr;
    g_players = (uint8_t*)Addr("_ZN6CWorld7PlayersE");
    g_camera = (uint8_t*)Addr("TheCamera");
    g_activeGroups = (uint8_t*)Addr("_ZN10CPedGroups15ms_activeGroupsE");
    g_focus = (int8_t*)Addr("_ZN6CWorld13PlayerInFocusE");
    g_timeScale = (float*)Addr("_ZN6CTimer13ms_fTimeScaleE");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    GetPad = game::Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
    RemoveGroup = game::Fn<void (*)(int)>("_ZN10CPedGroups11RemoveGroupEi");
    RebuildPlayer = game::Fn<void (*)(void*, bool)>("_ZN8CClothes13RebuildPlayerEP10CPlayerPedb");
    WorldRemove = game::Fn<void (*)(void*)>("_ZN6CWorld6RemoveEP7CEntity");
    RemoveReferences = game::Fn<void (*)(void*)>("_ZN6CWorld31RemoveReferencesToDeletedObjectEP7CEntity");
    DropHeld = game::Fn<void (*)(void*, uint8_t)>("_ZN4CPed30DropEntityThatThisPedIsHoldingEh");
    DeletePlayerPed = game::Fn<void (*)(void*)>("_ZN10CPlayerPedD0Ev");
    g_statInt = (uint8_t*)Addr("_ZN6CStats12StatTypesIntE");
    g_statFloat = (uint8_t*)Addr("_ZN6CStats14StatTypesFloatE");
    g_showUpdateStats = (uint8_t*)Addr("_ZN6CStats16bShowUpdateStatsE");
    g_statCounters = (uint8_t*)Addr("_ZN6CStats22m_SprintStaminaCounterE");
    if (auto* last = (uint8_t*)Addr("_ZN6CStats21m_LastWeaponTypeFiredE"); !g_statCounters || last != g_statCounters + kStatCounters - 4) {
        LOGW("copies as players: the stats' counters are not where this build has them, they are left alone");
        g_statCounters = nullptr;
    }
    g_hidIndex = (const int32_t*)Addr("_ZN4CHID20currentInstanceIndexE");
    g_nightVision = (uint8_t*)Addr("_ZN12CPostEffects14m_bNightVisionE");
    g_infraredVision = (uint8_t*)Addr("_ZN12CPostEffects17m_bInfraredVisionE");
    g_hid = (void**)Addr("_ZN4CHID11m_pInstanceE");
    g_settings = (uint8_t*)Addr("_ZN14MobileSettings8settingsE");
    g_chairX = (float*)Addr("_ZN7CCamera22m_f3rdPersonCHairMultXE");
    g_chairY = (float*)Addr("_ZN7CCamera22m_f3rdPersonCHairMultYE");
    bool all =g_players && g_camera && g_activeGroups && g_focus && GetPed && GetPad && RemoveGroup && RebuildPlayer &&
               WorldRemove && RemoveReferences && DropHeld && DeletePlayerPed && g_hidIndex;
    if (!all) {
        LOGE("copies as players: a function or variable of the game is missing, copies stay plain people");
        return false;
    }
    // what moves it and who it is: without these a copy is no player here
    bool core = HookFn("_ZN10CPlayerPed14ProcessControlEv", H_process, &o_process) &&
                HookFn("_ZN10CPlayerPed29GetPlayerInfoForThisPlayerPedEv", H_playerInfo, &o_playerInfo) &&
                HookFn("_ZN4CPad19GetPedWalkLeftRightEv", H_walkLR, &o_walkLR) &&
                HookFn("_ZN4CPad16GetPedWalkUpDownEv", H_walkUD, &o_walkUD) &&
                HookFn("_Z13FindPlayerPedi", H_findPlayerPed, &o_findPlayerPed);  // else a copy at a wheel crashed the game
    // the rest: one missing leaves that action out (and our touch is not read for it either way it goes)
    int missing = 0;
    auto opt = [&missing](bool ok) { missing += ok ? 0 : 1; };
    opt(HookFn("_ZN4CPad9GetSprintEi", H_sprint, &o_sprint));
    opt(HookFn("_ZN4CPad7GetJumpEv", H_jump, &o_jump));
    opt(HookFn("_ZN4CPad12JumpJustDownEv", H_jumpDown, &o_jumpDown));
    opt(HookFn("_ZN4CPad7GetDuckEv", H_duck, &o_duck));
    opt(HookFn("_ZN4CPad12DuckJustDownEP4CPed", H_duckDown, &o_duckDown));
    opt(HookFn("_ZN4CPad9GetTargetEb", H_target, &o_target));
    opt(HookFn("_ZN4CPad9GetWeaponEP4CPedb", H_weapon, &o_weapon));
    opt(HookFn("_ZN4CPad14WeaponJustDownEP4CPedbb", H_weaponDown, &o_weaponDown));
    opt(HookFn("_ZN4CPad14GetMeleeAttackEv", H_melee, &o_melee));
    opt(HookFn("_ZN4CPad19MeleeAttackJustDownEv", H_meleeDown, &o_meleeDown));
    opt(HookFn("_ZN4CPad8GetBlockEv", H_block, &o_block));
    opt(HookFn("_ZN4CPad19GetLookBehindForPedEv", H_lookBehind, &o_lookBehind));
    opt(HookFn("_ZN4CPad14SprintJustDownEv", H_sprintDown, &o_sprintDown));
    opt(HookFn("_ZN4CPad16SwimJumpJustDownEv", H_swimJumpDown, &o_swimJumpDown));
    opt(HookFn("_ZN4CPad13GetAccelerateEv", H_accelerate, &o_accelerate));
    opt(HookFn("_ZN4CPad8GetBrakeEv", H_brake, &o_brake));
    opt(HookFn("_ZN21CAEVehicleAudioEntity7ServiceEv", H_vehicleAudio, &o_vehicleAudio));
    opt(HookFn("_ZN8CVehicle16ProcessBikeWheelER7CVectorS1_S1_S1_iffffcPfP11tWheelState17eBikeWheelSpecialt", H_bikeWheel, &o_bikeWheel));
    opt(HookFn("_ZN4CPed15ProcessBuoyancyEv", H_buoyancy, &o_buoyancy));
    opt(HookFn("_ZN4CPad16DropItemJustDownEv", Never<0>::Hook, &Never<0>::orig));
    opt(HookFn("_ZN4CPad23CycleWeaponLeftJustDownEv", Never<1>::Hook, &Never<1>::orig));
    opt(HookFn("_ZN4CPad24CycleWeaponRightJustDownEv", Never<2>::Hook, &Never<2>::orig));
    opt(HookFn("_ZN4CPad17GetEnterTargetingEv", Never<3>::Hook, &Never<3>::orig));
    opt(HookFn("_ZN4CPad16GetExitTargetingEv", Never<4>::Hook, &Never<4>::orig));
    opt(HookFn("_ZN4CPad23ShiftTargetLeftJustDownEv", Never<5>::Hook, &Never<5>::orig));
    opt(HookFn("_ZN4CPad24ShiftTargetRightJustDownEv", Never<6>::Hook, &Never<6>::orig));
    opt(HookFn("_ZN4CPad12DiveJustDownEv", H_diveDown, &o_diveDown));
    opt(HookFn("_ZN12CAudioEngine24ReportFrontendAudioEventEiff", H_frontendSound, &o_frontendSound));
    opt(HookFn("_ZN4CPad21CollectPickupJustDownEv", Never<8>::Hook, &Never<8>::orig));
    opt(HookFn("_ZN4CPad23ConversationYesJustDownEv", Never<9>::Hook, &Never<9>::orig));
    opt(HookFn("_ZN4CPad22ConversationNoJustDownEv", Never<10>::Hook, &Never<10>::orig));
    opt(HookFn("_ZN4CPad17GetEscapeJustDownEv", Never<11>::Hook, &Never<11>::orig));
    opt(HookFn("_ZN17CTaskSimpleUseGun14SetPedPositionEP4CPed", H_useGunPosition, &o_useGunPosition));
    opt(HookFn("_ZN4CPad25WeaponUsesTargetingButtonEv", H_usesTargetButton, &o_usesTargetButton));
    opt(HookFn("_ZN8CVehicle13InflictDamageEP7CEntity11eWeaponTypef7CVector", H_carDamage, &o_carDamage));
    opt(HookFn("_ZN22CTaskSimpleGangDriveBy10ProcessPedEP4CPed", H_gangDriveBy, &o_gangDriveBy));
    SkillStatOf = game::Fn<int (*)(int)>("_ZN11CWeaponInfo17GetSkillStatIndexE11eWeaponType");
    opt(HookFn("_ZN4CPed14GetWeaponSkillE11eWeaponType", H_weaponSkill, &o_weaponSkill));
    opt(HookFn("_ZN8CClothes23RequestMotionGroupAnimsEv", H_motionAnims, &o_motionAnims));
    g_ok = core;
    if (!g_ok) LOGE("copies as players: the game's player processing could not be hooked, copies stay plain people");
    else if (missing) LOGW("copies as players: %d of the pad's calls could not be hooked", missing);
    return g_ok;
}

bool Enabled() { return g_ok; }

bool TakeFireHeard() {
    bool heard = g_fireHeard;
    g_fireHeard = false;
    return heard;
}

bool TakeMeleeHeard() {
    bool heard = g_meleeHeard;
    g_meleeHeard = false;
    return heard;
}

void* Make(uint8_t id, float x, float y, float z, int* handle) {
    if (!g_ok || id >= proto::kMaxPlayers) return nullptr;
    uint8_t* slot = g_players + kSlotSize;
    if (Field<void*>(slot, 0)) return nullptr;  // the second slot holds a player (a split-screen game): not ours to take
    // a CPlayerPed's constructor takes a ped group and does not check for none: with all 8 taken it wrote before the array
    bool groupFree = false;
    for (int i = 0; i < 8; ++i) groupFree |= !g_activeGroups[i];
    if (!groupFree) return nullptr;
    float timeScale = g_timeScale ? *g_timeScale : 1.0f;
    memcpy(slot + kSlotData, g_data[id], kPlayerDataSize);  // its own data block from its last copy (or empty)
    int playerIndex = -1, h = -1;
    // made high above its place: CREATE_PLAYER clears the space around itself of this game's people and cars. It also
    // gives the camera to the new player: our camera showed our CJ from the front, from behind the copy (22.11.2026)
    memcpy(g_cameraSaved, g_camera, sizeof g_cameraSaved);
    Cmd(0x0053).I(1).F(x).F(y).F(z + 300.0f).Out(&playerIndex).Run();  // CREATE_PLAYER
    memcpy(g_camera, g_cameraSaved, sizeof g_cameraSaved);
    if (g_timeScale) *g_timeScale = timeScale;  // the constructor sets the game's speed back to normal (the PC's note)
    Cmd(0x01F5).I(1).Out(&h).Run();  // GET_PLAYER_CHAR
    void* ped = h >= 0 ? GetPed(h) : nullptr;
    Field<void*>(slot, 0) = nullptr;  // in CWorld::Players[1] only while it is made
    if (!ped) {
        static int failed = 0;
        LOGE("the copy of player %d could not be made as a player", id);
        if (++failed >= 3) g_ok = false;  // plain people from now on rather than none
        return nullptr;
    }
    memcpy(g_data[id], slot + kSlotData, kPlayerDataSize);
    Field<void*>(ped, kPedPlayerData) = g_data[id];
    int32_t& group = Field<int32_t>(g_data[id], kDataGroup);
    if (g_group < 0) g_group = group;
    else if (group != g_group) RemoveGroup(group), group = g_group;
    Cmd(0x00A1).I(h).F(x).F(y).F(z - 1.0f).Run();                // SET_CHAR_COORDINATES (feet)
    Cmd(0x02AB).I(h).I(1).I(1).I(1).I(1).I(1).Run();             // SET_CHAR_PROOFS: its damage is its owner's business
    g_copies[ped] = Copy{id, {}, {}};
    *handle = h;
    return ped;
}

// CREATE_PLAYER of the second slot makes a PED_TYPE_PLAYER2 (1); the PC's copy is PLAYER1. The missions set their enemies
// to hate PLAYER1 alone (SET_RELATIONSHIP with PEDTYPE_PLAYER1), so the people this game runs (its missions as a host,
// the people handed to it) left the other player's copy alone. The copy stays PLAYER2: CWeapon::Fire takes the PLAYER1
// shooter's shot from TheCamera (REA, 0x6F9E5C), ours while the copy is processed, and CExplosion::AddExplosion counts a
// PLAYER1's explosion in our stats. Every ped type regards PLAYER2 as it regards PLAYER1 instead (CPedType::ms_apPedTypes:
// a CAcquaintance of five masks, respect to hate, 0x14 bytes a type, bit 0 PLAYER1 and bit 1 PLAYER2, REA:
// GetPedTypeAcquaintances). No PLAYER2 is ever in a game of one player here: what the masks keep of it after is nothing.
void RegardAsPlayer() {
    static auto** types = (uint8_t**)game::Addr("_ZN8CPedType13ms_apPedTypesE");
    uint8_t* row = types ? *types : nullptr;
    if (!row) return;
    for (int t = 0; t < 32; ++t)  // PED_TYPE_COUNT
        for (int k = 0; k < 5; ++k) {
            uint32_t& mask = Field<uint32_t>(row, t * 0x14 + k * 4);
            mask = (mask & ~2u) | ((mask & 1u) << 1);
        }
}

std::vector<void*> Copies() {
    std::vector<void*> out;
    for (auto& [ped, c] : g_copies) out.push_back(ped);
    return out;
}

bool RemoveStray(void* ped) {
    if (!ped || g_copies.count(ped) || Field<int32_t>(ped, kPedType) != 1 || !WorldRemove || !RemoveReferences || !DeletePlayerPed)
        return false;
    if (g_players && Field<void*>(g_players + kSlotSize, 0) == ped) Field<void*>(g_players + kSlotSize, 0) = nullptr;
    WorldRemove(ped);
    RemoveReferences(ped);
    // A copy loaded from a save is a CCivilianPed (CPools::LoadPedPool makes one of every type but 0, 6, 18 and 19), whose
    // player data (+0x540) is null for CPlayerPed's destructor to read (REA 0x5B586C): its own deleting destructor, the
    // second slot of its table (CCivilianPed's and CPlayerPed's alike, relocations 0x8246A0 and 0x825DD8).
    (*(void (**)(void*))(*(uint8_t**)ped + 8))(ped);
    return true;
}

void Remove(void* ped) {
    auto it = g_copies.find(ped);
    if (it == g_copies.end()) return;
    if (g_current == &it->second) g_current = nullptr;
    g_copies.erase(it);
    uint8_t* slot = g_players + kSlotSize;
    if (Field<void*>(slot, 0) == ped) Field<void*>(slot, 0) = nullptr;
    DropHeld(ped, 0);       // what it holds stays in the world
    WorldRemove(ped);
    RemoveReferences(ped);  // who stood on it or touched it
    DeletePlayerPed(ped);
}

void Drive(void* ped, const Input& in) {
    if (auto it = g_copies.find(ped); it != g_copies.end()) it->second.in = in;
}

void Dress(void* ped, const uint8_t* clothes) {
    if (!g_copies.count(ped)) return;
    void* data = Field<void*>(ped, kPedPlayerData);
    void* desc = data ? Field<void*>(data, kDataClothes) : nullptr;
    if (!desc) return;
    memcpy(desc, clothes, kClothesSize);
    // in the second slot and in focus for it, as when it is processed: a mod that builds FindPlayerPed()'s clothes in
    // RebuildPlayer dressed each player in its own (#106 on the PC)
    uint8_t* slot = g_players + kSlotSize;
    void* was = Field<void*>(slot, 0);
    int8_t focus = *g_focus;
    Field<void*>(slot, 0) = ped, *g_focus = 1;
    // The builder takes the fat from the description but the muscle from this game's stats
    // (CClothesBuilder::CreateSkinnedClump: CStats::GetStatValue(23)): each copy came out as muscular as our CJ (26.11).
    // The copy's muscle is in for its build, as the PC's MuscleFrom.
    float* muscle = g_statFloat ? (float*)g_statFloat + 23 : nullptr;  // STAT_MUSCLE
    float ownMuscle = muscle ? *muscle : 0.0f;
    float theirs = Field<float>(desc, 0x74);  // CPedClothesDesc::m_fMuscleStat, as the other game sent it
    if (muscle) *muscle = std::isfinite(theirs) ? theirs : 0.0f;
    RebuildPlayer(ped, true);  // fat and muscle from the description, not from our stats
    if (muscle) *muscle = ownMuscle;
    Field<void*>(slot, 0) = was, *g_focus = focus;
}

bool SetModel(void* ped, int model) {
    static auto flush = game::Fn<void (*)(void*, bool)>("_ZN16CPedIntelligence16FlushImmediatelyEb");
    static auto deleteRw = game::Fn<void (*)(void*)>("_ZN4CPed14DeleteRwObjectEv");
    static auto setModel = game::Fn<void (*)(void*, uint32_t)>("_ZN4CPed13SetModelIndexEj");
    static auto getPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    if (!ped || !flush || !deleteRw || !setModel || !getPedRef) return false;
    if (Field<int16_t>(ped, 0x32) == model) return true;  // CEntity::m_nModelIndex
    // As the PC's Players::SetModel: the ped's tasks hold animations of the old clump (a car door's, a fight's) and touched
    // them freed later. Out of a car first (the flush takes the drive task, the next state seats it again).
    if ((Field<uint8_t>(ped, 0x585) & 1) && Field<void*>(ped, 0x708)) {  // bInVehicle, m_pVehicle
        auto* m = Field<uint8_t*>(ped, 0x18);
        game::CVector p = m ? *(game::CVector*)(m + 0x30) : Field<game::CVector>(ped, 0x08);
        game::Cmd(0x0362).I(getPedRef(ped)).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    }
    if (void* intel = Field<void*>(ped, 0x538)) flush(intel, true);  // CPed::m_pIntelligence
    int32_t walk = Field<int32_t>(ped, 0x630);  // CPed::m_nAnimGroup
    deleteRw(ped);
    Field<uint16_t>(ped, 0x32) = 0xFFFF;  // SetModelIndex builds the clump only for another model
    setModel(ped, (uint32_t)model);
    // CPlayerPed::ProcessAnimGroups gives a skin's own set next frame (players' H_animGroups) and blends its walk in only
    // when the set changes: SetModelIndex had put the model's there already, and CJ's walk went on (the PC's 11.11)
    Field<int32_t>(ped, 0x630) = walk;
    static auto findPlayer = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    if (findPlayer && ped == findPlayer(-1)) OurSpeechOf(ped, model);
    return true;
}

float FullHealth(uint8_t id) {
    float stat = 0.0f;
    if (auto st = g_stats.find(id); st != g_stats.end() && st->second.size() == kStatsBlockSize)
        memcpy(&stat, st->second.data() + kFloatsAt + 24 * 4, sizeof stat);
    return std::min(255.0f, std::max(100.0f, stat * 0.001f * 176.0f));  // in this order a NaN gives 100
}

void SetStats(uint8_t id, const uint8_t* block) { g_stats[id].assign(block, block + kStatsBlockSize); }

void KeepWalkSets(bool now) {
    static uint64_t askedMs = 0;
    if (g_stats.empty() || (!now && NowMs() - askedMs < 1000)) return;
    askedMs = NowMs();
    static auto blockIndex = game::Fn<int (*)(const char*)>("_ZN12CAnimManager22GetAnimationBlockIndexEPKc");
    static auto request = game::Fn<void (*)(int, int)>("_ZN10CStreaming12RequestModelEii");
    if (!blockIndex || !request) return;
    for (auto& [id, s] : g_stats) {
        if (s.size() != kStatsBlockSize) continue;
        float fat = 0.0f, muscle = 0.0f;  // STAT_FAT and STAT_MUSCLE: floats 21 and 23
        memcpy(&fat, &s[kFloatsAt + 21 * 4], 4);
        memcpy(&muscle, &s[kFloatsAt + 23 * 4], 4);
        const char* block = fat > 500.0f && fat > muscle ? "fat" : muscle > 500.0f ? "muscular" : nullptr;
        if (int i = block ? blockIndex(block) : -1; i >= 0) request(25575 + i, 2);  // an IFP is model 25575 + its block; GAME_REQUIRED
    }
}

// The world goes: the copies with it; a new ped at an old copy's address was taken for that copy (its pad answered with
// another player's buttons). The ped groups are made anew with the world (the PC's g_copyGroup).
void OnWorldGone() {
    g_copies.clear();
    g_current = nullptr;
    g_group = -1;
}

void ForgetStats(uint8_t id) {
    if (id == 0xFF) g_stats.clear();
    else g_stats.erase(id);
}

bool OurStats(uint8_t* block) {
    if (!g_statInt || !g_statFloat) return false;
    memset(block, 0, kStatsBlockSize);
    memcpy(block, g_statInt, kIntStats);
    memcpy(block + kFloatsAt, g_statFloat, kFloatStats);
    return true;
}

float CameraOrientation() { return g_camera ? Field<float>(g_camera, kCamOrientation) : 0.0f; }

}  // namespace coop::copyped

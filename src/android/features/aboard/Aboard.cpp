#include "features/aboard/Aboard.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <utility>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/lang/Lang.h"
#include "shared/net/Session.h"
#include "shared/ui/Ui.h"
#include "shared/ui/chat/Chat.h"

namespace coop::aboard {

namespace {

using game::Cmd;
using game::CVector;
using game::Field;

// This build's (the PC's in brackets): CVehicle: its subclass 0x738 (VEHICLE_TYPE_*: 3 a helicopter, 4 a plane, 5 a
// boat), driver 0x5A0, passengers 0x5A8, m_nMaxPassengers 0x5EC (CVehicle::AddPassenger), type and status 0x5A (5
// wrecked); CPed: m_pAttachedTo 0x150, m_vecTurretOffset 0x94C, the turret's direction 0x958 (u16) and range 0x95C
// (radians) (0x76C, 0x778, 0x77C: CPed::AttachPedToEntity), m_fHealth 0x6AC, in a vehicle 0x585 bit 0, its vehicle 0x708,
// m_fCurrentRotation 0x6C4 and m_fAimingRotation 0x6C8 (stored together, CEntryExit::TransitionFinished), its weapons
// from 0x730 (0x20 each), the slot in hand 0x8DC
constexpr int kSubclass = 0x738, kDriver = 0x5A0, kPassengers = 0x5A8, kMaxPassengers = 0x5EC, kTypeStatus = 0x5A;
constexpr int kAttachedTo = 0x150, kTurretOffset = 0x94C, kTurretSide = 0x958, kTurretRange = 0x95C;
constexpr int kHealth = 0x6AC, kPedFlags1 = 0x585, kPedVehicle = 0x708, kRotation = 0x6C4, kAimRotation = 0x6C8;
constexpr int kWeapons = 0x730, kWeaponSlot = 0x8DC, kModel = 0x32, kMatrix = 0x18;
constexpr int TYPE_HELI = 3, TYPE_PLANE = 4, TYPE_BOAT = 5;
// TheCamera of this build: the active camera's number 0x5F, the cameras from 0x178 (0x228 each, the mode at +0x0E:
// CCamera::GetLookDirection), its target 0x938 and the entity a camera is tied to 0x940 with the point it looks at 0x920
// (CCamera::TakeControlAttachToEntity), the player's weapon mode 0x80C (Using1stPersonWeaponMode); CPad: the controls off
// 0x110 (u16), the fire button held off 0x12F (CPad::GetWeapon)
constexpr int kCamActive = 0x5F, kCams = 0x178, kCamSize = 0x228, kCamMode = 0x0E, kCamTarget = 0x938, kCamAttached = 0x940,
              kCamLookAt = 0x920, kWeaponMode = 0x80C, kPadOff = 0x110, kPadFireOff = 0x12F;
constexpr uint16_t kModeCamOnAString = 18, kModeHeliCannon = 45, kModeAttachCam = 47, kModeAimAttached = 65;
enum : uint8_t { ATTACH_ABOARD = 1, ATTACH_HIDDEN = 2, ATTACH_SEATED = 4, ATTACH_BENCH = 8 };  // G_PED_ATTACH's flags

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
int (*GetPedRef)(void*) = nullptr;
void* (*GetPad)(int) = nullptr;
void* (*GetColModel)(void*) = nullptr;
void (*PositionAttachedPed)(void*) = nullptr;
float (*FindGroundZ)(float, float, float, bool*, void**) = nullptr;
bool (*LineOfSight)(const CVector&, const CVector&, void*, void**, bool, bool, bool, bool, bool, bool, bool, bool) = nullptr;
int16_t (*LookLR)(void*) = nullptr;
int16_t (*LookUD)(void*) = nullptr;
uint8_t* g_camera = nullptr;  // TheCamera
void** g_modelInfos = nullptr;  // CModelInfo::ms_modelInfoPtrs
const bool* g_cutscene = nullptr;

uint16_t& CamMode() { return Field<uint16_t>(g_camera, kCams + g_camera[kCamActive] * kCamSize + kCamMode); }
bool CutsceneOn() { return g_cutscene && *g_cutscene; }
int Subclass(void* v) { return Field<int32_t>(v, kSubclass); }
bool Aircraft(void* v) { return Subclass(v) == TYPE_HELI || Subclass(v) == TYPE_PLANE; }
bool Boat(void* v) { return Subclass(v) == TYPE_BOAT; }
bool Wrecked(void* v) { return (Field<uint8_t>(v, kTypeStatus) >> 3) == 5; }
bool InVehicle(void* ped) { return (Field<uint8_t>(ped, kPedFlags1) & 1) && Field<void*>(ped, kPedVehicle); }
uint8_t* Mat(void* e) { return Field<uint8_t*>(e, kMatrix); }
CVector PosOf(void* e) { return Mat(e) ? *(CVector*)(Mat(e) + 0x30) : Field<CVector>(e, 0x08); }
CVector Add(const CVector& a, const CVector& b, float k) { return {a.x + b.x * k, a.y + b.y * k, a.z + b.z * k}; }
int Weapon(void* ped) {
    int slot = Field<int8_t>(ped, kWeaponSlot);
    return slot >= 0 && slot < 13 ? Field<int32_t>(ped, kWeapons + slot * 0x20) : 0;
}

struct Ride {
    bool on = false;
    uint16_t car = 0;     // the vehicle's network id
    bool air = false;     // an aircraft
    bool hidden = false;  // inside it, out of sight
    CVector at{};         // where on it now, and the gun in hand: said again to a game that starts anew
    int weapon = 0;
    uint8_t pose = 0;     // his seat's: 0 none, 1 a car's seat, 2 a bench
    uint8_t side = 0;     // the way it faces (the turret's direction: 0 ahead, 1 left, 2 back, 3 right)
    bool seated = false;
    bool unseen = false;  // SET_CHAR_VISIBLE 0 on our CJ: hidden, or in the cabin view his own head is in
    CVector sit{}, rise{};  // there seated (or hidden), and where he stands up to shoot
} g_ride;

// G_PED_ATTACH of our player (the PC's ShareAboard): on, the vehicle, the place, the way it faces, its range, the gun
void Share(bool on, uint16_t car, const CVector& at, uint16_t side, float range, int weapon, bool hidden, uint8_t pose) {
    if (!net::Net().Online()) return;
    Writer w(proto::G_PED_ATTACH);
    w.U8(on ? 1 : 0);
    w.U8(3);  // a player
    w.U16(net::Net().MyId());
    w.U16(on ? car : 0);
    w.Vec({at.x, at.y, at.z});
    w.I32(side);
    w.F32(range);
    w.I32(weapon);
    w.U8(ATTACH_ABOARD | (hidden ? ATTACH_HIDDEN : 0) | (pose ? ATTACH_SEATED : 0) | (pose == 2 ? ATTACH_BENCH : 0));
    net::Net().Send(proto::CH_RELIABLE, w);
}

// The view from his place in an aircraft: the camera tied to the aircraft (ATTACH_CAMERA_TO_VEHICLE: the attached camera
// keeps it and the point it looks at in the vehicle's axes, the world's up) at the eyes over his place; a finger dragged
// on the right part of the screen (Touch, Android's UI thread: its moves summed here in hundredths of a pixel) or the
// look stick turns the look about the aircraft
struct Cabin {
    bool on = false;
    float yaw = 0, pitch = 0;
    CVector eyes{};
} g_cabin;
std::atomic<bool> g_cabinTouch{false};  // the cabin view is on: a drag turns the look
std::atomic<int> g_lookFinger{-1};
std::atomic<int32_t> g_dragX{0}, g_dragY{0};
float g_lastX = 0.0f, g_lastY = 0.0f;  // the UI thread's
void CabinOn(int vehicle, const CVector& seat) {
    g_cabin = {true, 0.0f, 0.0f, CVector{seat.x, seat.y + 0.08f, seat.z + 0.62f}};
    const CVector& e = g_cabin.eyes;
    Cmd(0x0679).I(vehicle).F(e.x).F(e.y).F(e.z).F(e.x).F(e.y + 5.0f).F(e.z).F(0.0f).I(2).Run();  // ATTACH_CAMERA_TO_VEHICLE, a cut
}
void CabinLook(void* v) {
    if (!g_cabin.on || CamMode() != kModeAttachCam || Field<void*>(g_camera, kCamAttached) != v) return;  // another took it
    void* pad = GetPad ? GetPad(0) : nullptr;
    float lr = pad && LookLR ? LookLR(pad) : 0.0f, ud = pad && LookUD ? LookUD(pad) : 0.0f;
    const float fov = 70.0f / 80.0f;
    g_cabin.yaw += (lr < 0.0f ? -1.0f : 1.0f) * lr * lr / 10000.0f * fov / 17.5f;
    g_cabin.pitch += (ud < 0.0f ? -1.0f : 1.0f) * ud * ud / 22500.0f * fov / 14.0f;
    // a whole screen's height dragged turns the look half round
    float perPixel = 3.14159265f / std::max(ui::ScreenH(), 1.0f) / 100.0f;
    g_cabin.yaw += (float)g_dragX.exchange(0) * perPixel;
    g_cabin.pitch -= (float)g_dragY.exchange(0) * perPixel;
    g_cabin.yaw = std::remainder(g_cabin.yaw, 6.2831853f);
    g_cabin.pitch = std::clamp(g_cabin.pitch, -1.3f, 1.3f);
    float c = std::cos(g_cabin.pitch);
    Field<CVector>(g_camera, kCamLookAt) =
        Add(g_cabin.eyes, CVector{std::sin(g_cabin.yaw) * c, std::cos(g_cabin.yaw) * c, std::sin(g_cabin.pitch)}, 5.0f);
}

// The view from behind (the default): the vehicle's follow camera, as its driver's (POINT_CAMERA_AT_CAR with
// MODE_CAM_ON_A_STRING, a cut). "View" goes to the cabin in an aircraft, to the gun's own view on a boat, and back. Tied
// on, the player has the game's camera of an attached gunner: seen again, whatever held the camera meanwhile is done with
// it and the chosen view comes back. On a boat he shoots from the gun's view (seated from behind the fire button is held
// off, as SET_PLAYER_FIRE_BUTTON holds it), in an aircraft never.
enum class View : uint8_t { Behind, Own };
View g_view = View::Behind;  // kept from ride to ride
bool g_behind = false;
uint64_t g_behindMs = 0;
int g_fireWas = -1;  // the pad's fire lock before we held it
void HoldFire(bool hold) {
    void* pad = GetPad ? GetPad(0) : nullptr;
    if (!pad) return;
    uint8_t& lock = Field<uint8_t>(pad, kPadFireOff);
    if (hold && g_fireWas < 0) g_fireWas = lock, lock = 1;
    else if (!hold && g_fireWas >= 0) lock = (uint8_t)g_fireWas, g_fireWas = -1;
}
void ViewOff(void* v) {
    g_cabinTouch = false;
    bool cabin = std::exchange(g_cabin.on, false), behind = std::exchange(g_behind, false);
    uint16_t mode = CamMode();
    void* target = Field<void*>(g_camera, kCamTarget);
    // RESTORE_CAMERA_JUMPCUT, ours only: a cutscene holds the camera and gives it back itself, another's camera stays
    if (!CutsceneOn() && ((cabin && mode == kModeAttachCam) || (behind && mode == kModeCamOnAString && (!target || !v || target == v))))
        Cmd(0x02EB).Run();
}

bool FreeSeat(void* v) {
    for (int s = 0; s < Field<uint8_t>(v, kMaxPassengers) && s < 8; ++s)
        if (!Field<void*>(v, kPassengers + s * 8)) return true;
    return false;
}

// the driver's seat in its model (CVehicleModelInfo's structure at +0x90 here, its dummies from 0: CVehicleModelInfo::
// IsUpgradeAvailable): a boat's is the first, anything else's the front seat's (the 5th), the passenger's, mirrored
CVector DriverSeat(void* v) {
    int model = Field<int16_t>(v, kModel);
    void* info = g_modelInfos && model >= 0 && model < 20000 ? g_modelInfos[model] : nullptr;
    auto* parts = info ? Field<const uint8_t*>(info, 0x90) : nullptr;
    if (!parts) return {};
    CVector seat = *(const CVector*)(parts + (Boat(v) ? 0 : 4) * 12);
    if (!Boat(v)) seat.x = -seat.x;
    return seat;
}
// beside the driver's seat, behind it when that one is in the middle (a fighter's)
CVector BesideDriver(void* v) {
    CVector seat = DriverSeat(v);
    bool middle = std::fabs(seat.x) < 0.3f;
    return {middle ? seat.x : -seat.x, middle ? seat.y - 0.9f : seat.y, seat.z};
}

// our place among those aboard (the PC's PlaceRank): the partners by their numbers, the host in the driver's place
int PartnerRank(uint8_t id) {
    auto& s = net::Net();
    if (id == s.HostId()) return -1;
    int rank = 0;
    for (auto& [other, peer] : s.Peers()) rank += other != s.HostId() && other < id;
    return rank;
}
int PlaceRank(void* v) {
    uint8_t me = net::Net().MyId();
    void* driver = Field<void*>(v, kDriver);
    int leader = driver ? players::CopyOf(driver) : -1;
    int rank = PartnerRank(me);
    if (rank < 0 && leader >= 0 && leader != me) rank = PartnerRank((uint8_t)leader);
    return std::clamp(rank, 0, 2);
}

// A boat of a model kBoats has no row of: beside its driver, a little before or behind by rank, on the deck there (a line
// down from above hits the boat, the root a metre over its feet)
CVector SpotOn(void* v, int rank) {
    CVector seat = DriverSeat(v), o = BesideDriver(v);
    if (rank > 0) o.y += rank == 1 ? -0.8f : 0.8f;
    uint8_t* m = Mat(v);
    void* col = m && GetColModel ? GetColModel(v) : nullptr;
    if (!col || !LineOfSight) return o;
    o.y -= 0.6f;
    o.z = seat.z + 0.8f;
    const CVector& right = *(CVector*)m, &forward = *(CVector*)(m + 0x10), &up = *(CVector*)(m + 0x20);
    CVector at = Add(Add(PosOf(v), right, o.x), forward, o.y);
    CVector from = Add(at, up, Field<float>(col, 0x14) + 1.0f), to = Add(at, up, Field<float>(col, 0x08));  // CColModel: max z, min z
    alignas(16) uint8_t cp[0x60] = {};  // CColPoint: its point first
    void* hit = nullptr;
    if (LineOfSight(from, to, cp, &hit, false, true, false, false, false, false, false, false) && hit == v) {  // the vehicles alone
        CVector p = *(const CVector*)cp, c = PosOf(v);
        o.z = (p.x - c.x) * up.x + (p.y - c.y) * up.y + (p.z - c.z) * up.z + 1.0f;
    }
    return o;
}

// The boats' seats off their models (the PC's kBoats, E:\GTA COOP Tests\scripts\analysis\aboard): by rank, the root
// seated, the turret's direction the seat faces, the pose (1 CAR_sitp, 2 SEAT_idle), where he stands up to shoot
struct BoatSeat {
    CVector at;
    uint8_t side, pose;
    CVector rise;
};
struct BoatSeats {
    int model;
    BoatSeat seat[3];
};
const BoatSeats kBoats[] = {
    {430, {{{-0.47f, -1.97f, 1.07f}, 3, 2, {-0.45f, -2.00f, 1.00f}}, {{0.44f, -2.03f, 1.07f}, 1, 2, {0.42f, -2.00f, 1.00f}},
           {{-0.08f, -2.82f, 1.07f}, 0, 2, {-0.05f, -2.70f, 1.00f}}}},  // Predator
    {446, {{{-0.69f, 0.27f, 1.08f}, 0, 1, {-0.94f, -0.24f, 1.68f}}, {{-0.45f, -1.03f, 1.02f}, 0, 1, {-0.45f, -0.45f, 1.68f}},
           {{0.45f, -1.03f, 1.02f}, 0, 1, {0.45f, -0.45f, 1.68f}}}},  // Squalo
    {452, {{{-0.50f, 3.00f, 0.83f}, 0, 1, {-0.06f, 2.94f, 1.34f}}, {{-0.53f, 1.03f, 1.34f}, 0, 2, {-0.50f, 1.20f, 1.34f}},
           {{0.47f, 1.03f, 1.34f}, 0, 2, {0.50f, 1.20f, 1.34f}}}},  // Speeder
    {453, {{{-0.79f, -2.52f, 1.07f}, 3, 2, {-0.75f, -2.20f, 1.10f}}, {{0.79f, -2.58f, 1.07f}, 1, 2, {0.75f, -2.20f, 1.10f}},
           {{0.03f, -0.95f, 1.01f}, 2, 2, {0.00f, -1.30f, 1.10f}}}},  // Reefer
    {454, {{{-1.11f, -2.57f, 1.18f}, 3, 2, {-1.05f, -2.60f, 1.18f}}, {{-1.11f, -3.42f, 1.18f}, 3, 2, {-1.05f, -3.45f, 1.18f}},
           {{-1.11f, -4.27f, 1.18f}, 3, 2, {-1.05f, -4.30f, 1.18f}}}},  // Tropic
    {472, {{{-0.51f, -0.97f, 1.02f}, 3, 2, {-0.40f, -1.00f, 0.98f}}, {{0.51f, -1.03f, 1.02f}, 1, 2, {0.40f, -1.00f, 0.98f}},
           {{-0.51f, -1.97f, 1.02f}, 3, 2, {-0.40f, -2.00f, 0.98f}}}},  // Coastguard
    {473, {{{-0.43f, -0.07f, 0.94f}, 0, 2, {-0.40f, 0.00f, 0.96f}}, {{0.37f, -0.07f, 0.94f}, 0, 2, {0.40f, 0.00f, 0.96f}},
           {{0.44f, 0.17f, 1.12f}, 1, 2, {0.45f, 0.20f, 0.96f}}}},  // Dinghy
    {484, {{{-0.83f, -2.97f, 1.81f}, 3, 2, {-0.75f, -3.00f, 1.71f}}, {{0.83f, -3.03f, 1.81f}, 1, 2, {0.75f, -3.00f, 1.71f}},
           {{-0.83f, -3.87f, 1.81f}, 3, 2, {-0.75f, -3.90f, 1.71f}}}},  // Marquis
    {493, {{{0.67f, 0.62f, 0.91f}, 0, 1, {0.47f, 0.09f, 1.47f}}, {{-0.45f, -0.73f, 0.81f}, 0, 1, {-0.45f, -0.20f, 1.47f}},
           {{0.45f, -0.73f, 0.81f}, 0, 1, {0.45f, -0.20f, 1.47f}}}},  // Jetmax
    {595, {{{-0.48f, 0.92f, -0.00f}, 0, 1, {-0.48f, 0.20f, 0.58f}}, {{-0.53f, -2.32f, 0.91f}, 0, 2, {-0.50f, -2.10f, 0.58f}},
           {{0.47f, -2.32f, 0.91f}, 0, 2, {0.50f, -2.10f, 0.58f}}}},  // Launch
};

struct Place {
    CVector at{};
    uint8_t pose = 0, side = 0;
    bool hidden = false;
    CVector rise{};
};
// In an aircraft: the first in sight in the seat beside the pilot where the model has one and no player of the game's
// sits there, the second and third hidden behind the pilot's seat and that one; a fighter's one seat in the middle: all
// hidden behind it, a step apart
Place AircraftPlace(void* v, int rank) {
    CVector beside = BesideDriver(v);
    if (std::fabs(beside.x) < 0.3f) return {{beside.x, beside.y - 0.9f * (float)rank, beside.z}, 0, 0, true, {}};
    if (rank == 0 && !Field<void*>(v, kPassengers)) return {beside, 1, 0, false, beside};
    float x = rank == 1 ? -beside.x : rank == 2 ? beside.x : 0.0f, back = rank == 0 ? 1.8f : 0.9f;
    return {{x, beside.y - back, beside.z}, 0, 0, true, {}};
}
Place PlaceOn(void* v) {
    int rank = PlaceRank(v);
    if (Aircraft(v)) return AircraftPlace(v, rank);
    for (const BoatSeats& b : kBoats)
        if (b.model == Field<int16_t>(v, kModel)) return {b.seat[rank].at, b.seat[rank].pose, b.seat[rank].side, false, b.seat[rank].rise};
    return {SpotOn(v, rank)};
}

// Seated, or standing up to shoot in the gun's view: the turret's offset, direction and range CPed::PositionAttachedPed
// reads each frame (the attachment stays: a new one would give the gun anew and reset the camera); seated he faces the
// seat's way. The others hear the place again.
void Seat(void* me, bool sit) {
    g_ride.seated = sit;
    g_ride.at = sit ? g_ride.sit : g_ride.rise;
    uint8_t side = sit ? g_ride.side : 0;
    Field<CVector>(me, kTurretOffset) = g_ride.at;
    Field<uint16_t>(me, kTurretSide) = side;
    Field<float>(me, kTurretRange) = sit ? 0.0f : 6.2831853f;
    Share(true, g_ride.car, g_ride.at, side, sit ? 0.0f : 360.0f, g_ride.weapon, g_ride.hidden, sit ? g_ride.pose : 0);
    LOGI("Aboard: %s", sit ? "seated" : "stands up by the seat");
}
void Unseen(void* me, bool unseen) {
    if (unseen == g_ride.unseen) return;
    g_ride.unseen = unseen;
    Cmd(0x0337).I(GetPedRef(me)).I(unseen ? 0 : 1).Run();  // SET_CHAR_VISIBLE
}
// the gun's view on a boat over his shoulder: the game's camera of one tied on with a weapon that aims
// (MODE_AIMWEAPON_ATTACHED) in place of the gunner's first person the attach sets
void AimOverShoulder() {
    uint16_t& mode = Field<uint16_t>(g_camera, kWeaponMode);
    if (mode == kModeHeliCannon) mode = kModeAimAttached;
}
// seated he faces his seat's way: CPed::PositionAttachedPed holds a ped's heading within the turret's range, a player's not
void FaceSeat(void* me, void* v) {
    uint8_t* m = Mat(v);
    if (!m) return;
    static const float kTurn[4] = {0.0f, 1.5707963f, 3.1415927f, -1.5707963f};  // ahead, left, back, right
    const CVector& f = *(CVector*)(m + 0x10);
    float h = std::remainder(std::atan2(-f.x, f.y) + kTurn[g_ride.side & 3], 6.2831853f);
    Field<float>(me, kRotation) = Field<float>(me, kAimRotation) = h;
}

void ApplyView(void* me, void* v, int vehicle) {
    if (!g_ride.air) AimOverShoulder();
    uint16_t mode = CamMode();
    bool behind = mode == kModeCamOnAString && Field<void*>(g_camera, kCamTarget) == v;
    bool cabin = mode == kModeAttachCam && Field<void*>(g_camera, kCamAttached) == v;
    bool own = mode == kModeHeliCannon || mode == kModeAimAttached;  // the game's camera of one tied on
    if (g_view == View::Behind) {
        if ((own || cabin) && NowMs() - g_behindMs > 1000) {  // asked once a second at most: a cinematic camera refuses it
            g_cabin.on = false, g_behind = true, g_behindMs = NowMs();
            Cmd(0x0158).I(vehicle).I(kModeCamOnAString).I(2).Run();  // POINT_CAMERA_AT_CAR, a cut
        }
    } else if (g_ride.air) {
        if (own || behind) g_behind = false, CabinOn(vehicle, g_ride.sit);
        else CabinLook(v);
    } else if (behind) {
        g_behind = false;
        Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT: the gun's own view
    }
    Unseen(me, g_ride.hidden || (g_ride.air && g_cabin.on && CamMode() == kModeAttachCam));
    g_cabinTouch = g_ride.air && g_cabin.on;
    HoldFire(g_ride.air || g_view == View::Behind);
    bool sit = g_ride.pose && (g_ride.air || g_view == View::Behind);  // in an aircraft he stays seated
    if (sit != g_ride.seated) Seat(me, sit);
    if (g_ride.seated) FaceSeat(me, v);
    players::HoldSeatOf(me, g_ride.seated ? g_ride.pose : 0);
}

// off it standing: a seated one's root is lower than a standing one's and the detach leaves him where he is
void StandForOff(void* me) {
    HoldFire(false);
    players::HoldSeatOf(me, 0);
    if (!g_ride.seated || !Field<void*>(me, kAttachedTo)) return;
    Field<CVector>(me, kTurretOffset) = g_ride.rise;
    if (PositionAttachedPed) PositionAttachedPed(me);
    g_ride.seated = false;
}

void GetOff(void* me, void* v) {
    ViewOff(v);
    StandForOff(me);
    int h = GetPedRef(me);
    bool alive = Field<float>(me, kHealth) > 0.0f, found = false;
    CVector at = PosOf(me);
    float ground = FindGroundZ ? FindGroundZ(at.x, at.y, at.z, &found, nullptr) : at.z;
    bool high = g_ride.air && (!found || at.z - ground > 6.0f);  // in an aircraft up in the air
    if (high && alive && game::ModelReady(371)) Cmd(0x01B2).I(h).I(46).I(1).Run();  // GIVE_WEAPON_TO_CHAR: a parachute
    if (Field<void*>(me, kAttachedTo)) Cmd(0x0465).I(h).Run();  // DETACH_CHAR_FROM_CAR: the gun held before back in hand
    if (g_ride.unseen) Cmd(0x0337).I(h).I(1).Run();             // SET_CHAR_VISIBLE
    if (v && alive && Aircraft(v) && Mat(v)) {  // out of the cabin beside it, not inside its body
        void* col = GetColModel ? GetColModel(v) : nullptr;
        CVector p = Add(PosOf(v), *(CVector*)Mat(v), (col ? Field<float>(col, 0x0C) : 3.0f) + 1.5f);  // CColModel: max x
        Cmd(0x00A1).I(h).F(p.x).F(p.y).F(p.z).Run();  // SET_CHAR_COORDINATES
    }
    Share(false, 0, {}, 0, 0.0f, 0, g_ride.hidden, 0);
    LOGI("Aboard: off %04X%s", g_ride.car, high ? " in the air, with a parachute" : "");
    g_ride = {};
}

void* RideVehicle() { return g_ride.on ? vehicles::VehicleOf(g_ride.car) : nullptr; }

// the nearest aircraft or boat another player drives, no seat free on it, within 8 m of our player on foot
void* Candidate(void* me) {
    void* best = nullptr;
    float bestD = 8.0f;
    CVector at = PosOf(me);
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = GetVehicle(h);
        if (!v || !(Aircraft(v) || Boat(v)) || Wrecked(v)) continue;
        void* driver = Field<void*>(v, kDriver);
        if (!driver || players::CopyOf(driver) < 0 || FreeSeat(v)) continue;
        CVector p = PosOf(v);
        float d = std::sqrt((p.x - at.x) * (p.x - at.x) + (p.y - at.y) * (p.y - at.y) + (p.z - at.z) * (p.z - at.z));
        if (d < bestD) best = v, bestD = d;
    }
    return best;
}
bool CanBoard(void* me) {
    void* pad = GetPad ? GetPad(0) : nullptr;
    return me && net::Net().Online() && !g_ride.on && !InVehicle(me) && !Field<void*>(me, kAttachedTo) &&
           Field<float>(me, kHealth) > 0.0f && !(pad && Field<uint16_t>(pad, kPadOff)) && !CutsceneOn();
}
void* g_candidate = nullptr;  // looked for twice a second
uint64_t g_lookedMs = 0;

}  // namespace

void Install() {
    using game::Fn;
    FindPlayerPed = Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetVehicle = Fn<void* (*)(int)>("_ZN6CPools10GetVehicleEi");
    GetPedRef = Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    GetPad = Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
    GetColModel = Fn<void* (*)(void*)>("_ZN7CEntity11GetColModelEv");
    PositionAttachedPed = Fn<void (*)(void*)>("_ZN4CPed19PositionAttachedPedEv");
    FindGroundZ = Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    LineOfSight = Fn<decltype(LineOfSight)>("_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbb");
    LookLR = Fn<int16_t (*)(void*)>("_ZN4CPad19LookAroundLeftRightEv");
    LookUD = Fn<int16_t (*)(void*)>("_ZN4CPad16LookAroundUpDownEv");
    g_camera = (uint8_t*)game::Addr("TheCamera");
    g_modelInfos = (void**)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    g_cutscene = (const bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    if (!FindPlayerPed || !GetVehicle || !GetPedRef || !g_camera || !g_modelInfos) {
        LOGE("Aboard: a part of the game is missing, no rides without a seat");
        FindPlayerPed = nullptr;
    }
}

void Update() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me) return;
    if (!g_ride.on) {
        if (NowMs() - g_lookedMs >= 500) g_lookedMs = NowMs(), g_candidate = CanBoard(me) ? Candidate(me) : nullptr;
        return;
    }
    void* v = RideVehicle();
    int handle = vehicles::HandleOf(g_ride.car);
    if (!v || handle < 0 || Wrecked(v) || Field<void*>(me, kAttachedTo) != v || Field<float>(me, kHealth) <= 0.0f || CutsceneOn() ||
        !net::Net().Online())
        return GetOff(me, v);
    ApplyView(me, v, handle);
}

// The world goes: the ride with it (the PC's OnGameShutdown)
void OnWorldGone() {
    HoldFire(false);
    g_ride = {}, g_cabin = {}, g_behind = false, g_candidate = nullptr;
}

void Clear() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (g_ride.on && me) GetOff(me, nullptr);
    HoldFire(false);
    g_ride = {}, g_cabin = {}, g_behind = false, g_candidate = nullptr;
}

void OnPeerResync() {
    if (g_ride.on && RideVehicle())
        Share(true, g_ride.car, g_ride.at, g_ride.seated ? g_ride.side : 0, g_ride.seated ? 0.0f : 360.0f, g_ride.weapon, g_ride.hidden,
              g_ride.seated ? g_ride.pose : 0);
}

bool BoardShown() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    return g_candidate && CanBoard(me) && GetVehicle && vehicles::KnownId(g_candidate);
}

namespace {
// our CJ tied on that vehicle (another player's aircraft or boat): false when the game did not take him
bool BoardOn(void* me, void* v) {
    uint16_t id = v ? vehicles::KnownId(v) : 0;
    int handle = id ? vehicles::HandleOf(id) : -1;
    if (handle < 0) return false;
    Place place = PlaceOn(v);
    bool air = Aircraft(v);
    int gun = Weapon(me);
    int weapon = !air && gun >= 22 && gun <= 34 ? gun : 0;  // the pistols to the rifles: shoots from a boat
    bool sit = place.pose && (air || g_view == View::Behind);
    CVector o = place.pose && !sit ? place.rise : place.at;
    uint8_t side = sit ? place.side : 0;
    float range = sit ? 0.0f : 360.0f;  // seated he faces the seat's way
    int h = GetPedRef(me);
    Cmd(0x0464).I(h).I(handle).F(o.x).F(o.y).F(o.z).I(side).F(range).I(weapon).Run();  // ATTACH_CHAR_TO_CAR
    if (Field<void*>(me, kAttachedTo) != v) return false;
    if (air) game::ModelReady(371);  // the parachute, for a way off up in the air
    g_ride = {true, id, air, place.hidden, o, weapon, place.pose, place.side, sit, false, place.at, place.rise};
    g_behindMs = 0;
    Unseen(me, place.hidden);
    Share(true, id, o, side, range, weapon, place.hidden, sit ? place.pose : 0);
    chat::Add(TR("Вы на борту. «Слезть» высадит вас, «Вид» меняет камеру.", "You are aboard. \"Get off\" takes you off, \"View\" changes the camera."),
              0xFFC8C8C8);
    LOGI("Aboard %04X at %.2f,%.2f,%.2f%s%s", id, o.x, o.y, o.z, place.hidden ? ", hidden inside" : "",
         sit ? (place.pose == 2 ? ", seated on a bench" : ", seated") : "");
    return true;
}
}  // namespace

void Board() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (CanBoard(me)) BoardOn(me, Candidate(me));
}

bool BoardHostAircraft(void* v) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    // whatever the controls (the move's script took them), as the PC's Board(only)
    if (!me || !v || !net::Net().Online() || g_ride.on || InVehicle(me) || Field<void*>(me, kAttachedTo) ||
        Field<float>(me, kHealth) <= 0.0f || CutsceneOn())
        return false;
    void* driver = Field<void*>(v, kDriver);
    CVector a = PosOf(v), b = PosOf(me);
    float d = std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
    if (!(Aircraft(v) || Boat(v)) || Wrecked(v) || !driver || players::CopyOf(driver) < 0 || d >= 150.0f) return false;
    return BoardOn(me, v);
}

bool OffShown() { return g_ride.on; }

void Off() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (g_ride.on && me) GetOff(me, RideVehicle());
}

bool ViewShown() { return g_ride.on; }

void ToggleView() {
    if (!g_ride.on) return;
    g_view = g_view == View::Behind ? View::Own : View::Behind;
    LOGI("Aboard: the view %s", g_view == View::Behind ? "from behind" : g_ride.air ? "from the cabin" : "of the gun");
}

// Into an interior he is off it too, whoever sits at its wheel here: no aircraft or boat goes into one, and the driver's
// copy may still sit at the wheel when the move's word comes, its game having taken him out. "Saint Mark's Bistro" moves
// its pilot out of the Shamal to Liberty City, and the one aboard stayed tied to the plane's copy in the sky (#162, 25.11).
bool MovedByHost(bool indoors, bool toStart) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!g_ride.on || !me) return false;
    void* v = RideVehicle();
    void* driver = v ? Field<void*>(v, kDriver) : nullptr;
    if (driver && players::CopyOf(driver) >= 0 && !toStart && !indoors) return true;
    ViewOff(v);
    StandForOff(me);
    int h = GetPedRef(me);
    if (Field<void*>(me, kAttachedTo)) Cmd(0x0465).I(h).Run();  // DETACH_CHAR_FROM_CAR
    if (g_ride.unseen) Cmd(0x0337).I(h).I(1).Run();             // SET_CHAR_VISIBLE
    Share(false, 0, {}, 0, 0.0f, 0, g_ride.hidden, 0);
    LOGI("Aboard: off %04X, the host's mission takes us along", g_ride.car);
    g_ride = {};
    return false;
}

bool Touch(int type, int id, float x, float y) {
    if (!g_cabinTouch) {
        g_lookFinger = -1;
        return false;
    }
    if (type == 2) {  // down or moved
        if (g_lookFinger < 0 && ui::TouchDown() && x > ui::ScreenW() * 0.4f) {
            g_lookFinger = id, g_lastX = x, g_lastY = y;
        } else if (id == g_lookFinger) {
            g_dragX += (int32_t)((x - g_lastX) * 100.0f), g_dragY += (int32_t)((y - g_lastY) * 100.0f);
            g_lastX = x, g_lastY = y;
        }
    } else if (type == 1 && id == g_lookFinger) {
        g_lookFinger = -1;
    }
    return false;  // the game keeps its touches
}

}  // namespace coop::aboard

#include "features/aboard/Aboard.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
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
// CPed::m_pPlayerData with its flags (bit 3 m_bFreeAiming), the one locked onto (m_pTargetedObject)
constexpr int kPlayerData = 0x540, kDataFlags = 0x48, kLockedOn = 0x8E0;
constexpr uint16_t kFreeAiming = 8;
constexpr int TYPE_HELI = 3, TYPE_PLANE = 4, TYPE_BOAT = 5;
// what a ped stands on (CPed::m_pContactEntity 0x6F8 and m_standingOnEntity 0x6D8, the PC's 0x584 and 0x568: REA,
// CTaskComplexEnterBoatAsDriver::CreateFirstSubTask 0x638FCC), its bIsStanding (bit 0 of 0x584); CPhysical's flags 0x64
// (bSubmergedInWater 0x100)
constexpr int kContact = 0x6F8, kStandingOn = 0x6D8, kPedFlags0 = 0x584, kPhysicalFlags = 0x64;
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
    bool standing = false;  // on a car's bed or roof where he stood (StoodOn)
    bool aims = false;      // his free aim is up by us (AimByCamera)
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
std::atomic<bool> g_cabinTouch{false};  // the cabin view or the gun's view is on: a drag turns the look
// The fingers down on the screen's right part (the UI thread puts them, the game thread takes their moves). One that went
// down on a button of the game's is not a look: the fire button held by one thumb while the other turns the look (14.12:
// in the gun's view the look did not turn while it shot, the game turning it only by its left stick there).
struct Finger {
    int id = -1;
    float x0 = 0, y0 = 0, x = 0, y = 0;  // where it went down, where it is
    float dx = 0, dy = 0;                // its moves not yet taken
    int8_t onButton = -1;                // the game thread's answer, -1 not asked yet
};
std::mutex g_fingersLock;
Finger g_fingers[4];
// the moves of the look's fingers since the last call, in pixels (game thread)
void TakeDrag(float& dx, float& dy) {
    dx = dy = 0;
    std::lock_guard<std::mutex> lock(g_fingersLock);
    for (Finger& f : g_fingers) {
        if (f.id < 0) continue;
        if (f.onButton < 0) f.onButton = ui::GameButtonAt(f.x0, f.y0, 4.0f) ? 1 : 0;
        if (!f.onButton) dx += f.dx, dy += f.dy;
        f.dx = f.dy = 0;
    }
}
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
    float perPixel = 3.14159265f / std::max(ui::ScreenH(), 1.0f), dx, dy;
    TakeDrag(dx, dy);
    g_cabin.yaw += dx * perPixel;
    g_cabin.pitch -= dy * perPixel;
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
// ... and hidden again right before the render list is made, our update coming after the drawing: CCamera::CamControl shows
// the player each frame in every mode but the first-person ones (REA 0x46BE34), and the legs of one hidden in a Stuntplane
// hung under it (#199 of the PC mod)
void (*o_renderList)() = nullptr;
void H_renderList() {
    if (void* me = g_ride.on && g_ride.unseen ? FindPlayerPed(-1) : nullptr) Field<uint64_t>(me, 0x28) &= ~(uint64_t)0x80;
    o_renderList();
}
// the gun's view on a boat over his shoulder: the game's camera of one tied on with a weapon that aims
// (MODE_AIMWEAPON_ATTACHED) in place of the gunner's first person the attach sets
void AimOverShoulder() {
    uint16_t& mode = Field<uint16_t>(g_camera, kWeaponMode);
    if (mode == kModeHeliCannon) mode = kModeAimAttached;
}
// In the gun's view the gun points where the camera looks, as with the PC's aim button held, and the other games see it so
// (Players' FillAim). The touch game aims a gun along the attached camera and draws its own white sight only while the
// player's free-aim bit is up (REA: CTaskSimpleUseGun::AimGun, CHud::DrawCrossHairs), which it puts up itself while the
// attack button is held on foot, in no case here (12.12.2026: no sight and no way to aim in a pickup's bed). A target
// locked by a tap would take the gun off the sight: none here.
void (*LockOn)(void*, void*) = nullptr;
void AimByCamera(void* me, bool on) {
    auto* data = Field<uint8_t*>(me, kPlayerData);
    if (!data || (!on && !g_ride.aims)) return;
    uint16_t& flags = Field<uint16_t>(data, kDataFlags);
    flags = (uint16_t)(on ? flags | kFreeAiming : flags & ~kFreeAiming);
    if (on && LockOn && Field<void*>(me, kLockedOn)) LockOn(me, nullptr);
    g_ride.aims = on;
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

// The gun's view (MODE_AIMWEAPON_ATTACHED) turned by a finger: with the touch screen CCam::Process_AimWeapon turns it in
// that mode by the left stick (widget 167) or a mouse alone (REA 0x45B4F0), a drag on the screen did nothing. The drag goes
// to the active camera's angles (CCam +0x94 the heading, +0x84 the pitch: Process_AimWeapon's), as the cabin's look:
// right turns right, down looks down; the game keeps its own limits on them.
void GunLook() {
    float dx, dy;
    TakeDrag(dx, dy);
    if (dx == 0.0f && dy == 0.0f) return;
    uint8_t* cam = g_camera + kCams + g_camera[kCamActive] * kCamSize;
    float perPixel = 3.14159265f / std::max(ui::ScreenH(), 1.0f) * (Field<float>(cam, 0x8C) / 70.0f);  // the FOV's zoom
    Field<float>(cam, 0x94) = std::remainder(Field<float>(cam, 0x94) - dx * perPixel, 6.2831853f);
    Field<float>(cam, 0x84) = std::clamp(Field<float>(cam, 0x84) - dy * perPixel, -1.3f, 1.3f);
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
    g_cabinTouch = (g_ride.air && g_cabin.on) || (!g_ride.air && !g_ride.seated && CamMode() == kModeAimAttached);
    if (!g_ride.air && !g_ride.seated && CamMode() == kModeAimAttached) GunLook();
    HoldFire(g_ride.air || g_view == View::Behind);
    bool sit = g_ride.pose && (g_ride.air || g_view == View::Behind);  // in an aircraft he stays seated
    if (sit != g_ride.seated) Seat(me, sit);
    if (g_ride.seated) FaceSeat(me, v);
    players::HoldSeatOf(me, g_ride.seated ? g_ride.pose : 0);
    AimByCamera(me, !g_ride.air && !g_ride.seated && g_ride.weapon && CamMode() == kModeAimAttached);
}

// The weapon swipe in the gun's view on a boat or a pickup's bed (the PC's SwitchGun, 08.12): the game switches nothing
// for one tied on (CPlayerPed::ProcessWeaponSwitch returns at m_pAttachedTo, REA 0x5B7C38; it reads the swipe on the
// weapon's icon, widget 160, by CPad::CycleWeaponRightJustDown and CycleWeaponLeftJustDown), and a gun put in his hand
// while tied on lost its ammo at the detach (CPed::DettachPedFromEntity empties the gun in hand, then takes back the one
// held at the attach with that one's ammo). So he is let go, takes the next gun (the pistols to the rifles with ammo, as
// at the attach, or his fists) and is tied on again with it in the same frame.
bool (*CycleRight)(void*) = nullptr;
bool (*CycleLeft)(void*) = nullptr;
void (*SetCurrentWeapon)(void*, int) = nullptr;

void SwitchGun(void* me, int vehicle, int dir) {
    int from = Field<int8_t>(me, kWeaponSlot), to = -1;
    if (from < 0 || from > 12) from = 0;
    for (int i = 1; i < 13 && to < 0; ++i) {
        int s = (from + dir * i + 13) % 13;
        int type = Field<int32_t>(me, kWeapons + s * 0x20), ammo = Field<int32_t>(me, kWeapons + s * 0x20 + 0x0C);  // CWeapon: type, total ammo
        if (s == 0 || (type >= 22 && type <= 34 && ammo > 0)) to = s;
    }
    if (to < 0 || !SetCurrentWeapon) return;
    int type = to == 0 ? 0 : Field<int32_t>(me, kWeapons + to * 0x20);
    int h = GetPedRef(me);
    uint8_t side = g_ride.seated ? g_ride.side : 0;
    float range = g_ride.seated ? 0.0f : 360.0f;
    Cmd(0x0465).I(h).Run();   // DETACH_CHAR_FROM_CAR: the gun of the attach back with its own ammo
    SetCurrentWeapon(me, type);  // in hand now (the command only picks it for a player)
    Cmd(0x0464).I(h).I(vehicle).F(g_ride.at.x).F(g_ride.at.y).F(g_ride.at.z).I(side).F(range).I(type).Run();  // ATTACH_CHAR_TO_CAR
    if (!Field<void*>(me, kAttachedTo)) return;  // Update takes him off as from any other detach
    AimOverShoulder();  // the attach set the gunner's first person again
    g_ride.weapon = type;
    Share(true, g_ride.car, g_ride.at, side, range, type, g_ride.hidden, g_ride.seated ? g_ride.pose : 0);
    LOGI("Aboard: weapon %d in hand", type);
}

// off it standing: a seated one's root is lower than a standing one's and the detach leaves him where he is
void StandForOff(void* me) {
    HoldFire(false);
    AimByCamera(me, false);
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
// where our CJ stands, in the vehicle's axes (right, forward, up)
CVector InAxes(void* me, void* v) {
    const uint8_t* m = Mat(v);
    CVector p = PosOf(me), c = PosOf(v);
    CVector d{p.x - c.x, p.y - c.y, p.z - c.z};
    auto dot = [&](int axis) { return d.x * *(float*)(m + axis) + d.y * *(float*)(m + axis + 4) + d.z * *(float*)(m + axis + 8); };
    return {dot(0x00), dot(0x10), dot(0x20)};
}
// In a pickup's bed (the PC's #183, StandOn; cars and roofs left out 07.12): standing there, "Aboard" ties our CJ on it
// where he stands, as aboard a boat (ATTACH_CHAR_TO_CAR: no collision with it, it carries him at any speed and turn, where
// standing he slid off and threw the car about). Bobcat, Walton, Sandking, Sadler, Yosemite, Picador and the wrecked
// Sadler: their beds lie behind the middle and 0.6-1.2 m under the cab's roof, the top of the collision box (CColModel's
// max z at 0x14, as the PC's: REA, CColModel::CColModel 0x3C0BF8). Anywhere else the button is the boarding as before. He
// falls off when it turns over or sinks (Update).
void* StoodOn(void* me) {
    if (!(Field<uint8_t>(me, kPedFlags0) & 1)) return nullptr;  // bIsStanding
    static const int kPickups[] = {422, 478, 495, 543, 554, 600, 605};
    for (int at : {kContact, kStandingOn}) {
        void* e = Field<void*>(me, at);
        if (!e || (Field<uint8_t>(e, kTypeStatus) & 7) != 2) continue;  // a vehicle
        int model = Field<int16_t>(e, kModel);
        bool pickup = std::find(std::begin(kPickups), std::end(kPickups), model) != std::end(kPickups);
        void* col = pickup && GetColModel ? GetColModel(e) : nullptr;
        if (!col || Wrecked(e) || !vehicles::KnownId(e) || !Mat(e)) return nullptr;
        CVector o = InAxes(me, e);
        return o.y < 0.0f && o.z - 1.0f <= Field<float>(col, 0x14) - 0.35f ? e : nullptr;  // his feet in the bed
    }
    return nullptr;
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
    CycleRight = Fn<bool (*)(void*)>("_ZN4CPad24CycleWeaponRightJustDownEv");
    CycleLeft = Fn<bool (*)(void*)>("_ZN4CPad23CycleWeaponLeftJustDownEv");
    SetCurrentWeapon = Fn<void (*)(void*, int)>("_ZN4CPed16SetCurrentWeaponE11eWeaponType");
    LockOn = Fn<void (*)(void*, void*)>("_ZN4CPed21SetWeaponLockOnTargetEP7CEntity");
    g_camera = (uint8_t*)game::Addr("TheCamera");
    g_modelInfos = (void**)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    g_cutscene = (const bool*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    if (!FindPlayerPed || !GetVehicle || !GetPedRef || !g_camera || !g_modelInfos) {
        LOGE("Aboard: a part of the game is missing, no rides without a seat");
        FindPlayerPed = nullptr;
    }
    game::Hook("_ZN9CRenderer19ConstructRenderListEv", (void*)H_renderList, (void**)&o_renderList);
}

void Update() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me) return;
    if (!g_ride.on) {
        if (NowMs() - g_lookedMs >= 500) {
            g_lookedMs = NowMs();
            void* under = CanBoard(me) ? StoodOn(me) : nullptr;
            g_candidate = under ? under : CanBoard(me) ? Candidate(me) : nullptr;
        }
        return;
    }
    void* v = RideVehicle();
    int handle = vehicles::HandleOf(g_ride.car);
    // on a car: off when it lies on its side or roof, or goes under water
    bool thrown = g_ride.standing && v && ((Mat(v) && Field<float>(Mat(v), 0x28) < 0.3f) || (Field<uint32_t>(v, kPhysicalFlags) & 0x100));
    if (!v || handle < 0 || Wrecked(v) || thrown || Field<void*>(me, kAttachedTo) != v || Field<float>(me, kHealth) <= 0.0f ||
        CutsceneOn() || !net::Net().Online())
        return GetOff(me, v);
    ApplyView(me, v, handle);
    // the weapon swipe in the gun's view (SwitchGun); CPad's own tests keep a script's hold on it and the pause
    if (!g_ride.air && !g_ride.hidden && !g_ride.seated && g_view == View::Own && CycleRight && CycleLeft && GetPad) {
        void* pad = GetPad(0);
        int dir = pad && CycleRight(pad) ? 1 : pad && CycleLeft(pad) ? -1 : 0;
        if (dir) SwitchGun(me, handle, dir);
    }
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
    chat::Add(TR("Вы на борту. Нажмите кнопку с человечком, чтобы сойти. Кнопка с камерой меняет вид.",
                 "You are on board. Press the button with the little man to leave. The camera button changes the view."),
              0xFFC8C8C8);
    LOGI("Aboard %04X at %.2f,%.2f,%.2f%s%s", id, o.x, o.y, o.z, place.hidden ? ", hidden inside" : "",
         sit ? (place.pose == 2 ? ", seated on a bench" : ", seated") : "");
    return true;
}
}  // namespace

namespace {
// tied on the pickup whose bed he stands in, where he stands (StoodOn)
bool StandOn(void* me, void* v) {
    uint16_t id = vehicles::KnownId(v);
    int handle = id ? vehicles::HandleOf(id) : -1;
    if (handle < 0) return false;
    CVector o = InAxes(me, v);
    int gun = Weapon(me);
    int weapon = gun >= 22 && gun <= 34 ? gun : 0;  // the pistols to the rifles, as on a boat
    int h = GetPedRef(me);
    Cmd(0x0464).I(h).I(handle).F(o.x).F(o.y).F(o.z).I(0).F(360.0f).I(weapon).Run();  // ATTACH_CHAR_TO_CAR
    if (Field<void*>(me, kAttachedTo) != v) return false;
    g_ride = {true, id, false, false, o, weapon, 0, 0, false, false, o, o};
    g_ride.standing = true;
    g_behindMs = 0;
    Share(true, id, o, 0, 360.0f, weapon, false, 0);
    chat::Add(TR("Вы держитесь за машину. Нажмите кнопку с человечком, чтобы отпустить её. Кнопка справа включает ручной прицел.",
                 "You are holding on to the vehicle. Press the button with the little man to let go. The button on the right turns on "
                 "manual aiming."),
              0xFFC8C8C8);
    LOGI("On vehicle %04X (model %d) where he stands: %.2f,%.2f,%.2f", id, Field<int16_t>(v, kModel), o.x, o.y, o.z);
    return true;
}
}  // namespace

void Board() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!CanBoard(me)) return;
    if (void* under = StoodOn(me)) StandOn(me, under);
    else BoardOn(me, Candidate(me));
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

bool GunShown() { return g_ride.on && !g_ride.air && !g_ride.hidden; }

void ToggleGun() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!GunShown() || !me) return;
    ToggleView();
    int handle = vehicles::HandleOf(g_ride.car);
    if (g_view == View::Own && !g_ride.weapon && handle >= 0) SwitchGun(me, handle, 1);  // bare hands: his first gun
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
    std::lock_guard<std::mutex> lock(g_fingersLock);
    if (!g_cabinTouch) {
        for (Finger& f : g_fingers) f = {};
        return false;
    }
    Finger* f = nullptr;
    for (Finger& one : g_fingers)
        if (one.id == id) f = &one;
    if (type == 2) {  // down or moved
        if (!f && ui::TouchDown() && x > ui::ScreenW() * 0.4f) {
            for (Finger& one : g_fingers)
                if (one.id < 0 && !f) f = &one;
            if (f) *f = {id, x, y, x, y, 0, 0, -1};
        } else if (f) {
            f->dx += x - f->x, f->dy += y - f->y;
            f->x = x, f->y = y;
        }
    } else if (type == 1 && f) {
        *f = {};
    }
    return false;  // the game keeps its touches
}

}  // namespace coop::aboard

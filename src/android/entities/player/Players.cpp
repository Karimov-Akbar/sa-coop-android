#include "entities/player/Players.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <strings.h>
#include <mutex>
#include <thread>
#include <vector>

#include "common/api/protocol/PlayerWire.h"
#include "common/api/protocol/VehicleWire.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/AimWire.h"
#include "entities/player/CopyPed.h"
#include "entities/player/SprintKeep.h"
#include "entities/player/WalkStick.h"
#include "entities/skin/OwnSkins.h"
#include "entities/ped/Peds.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/config/Config.h"
#include "shared/game/Anim.h"
#include "shared/game/Clothes.h"
#include "shared/game/Game.h"
#include "shared/game/Radar.h"
#include "shared/game/Script.h"
#include "shared/game/Streaming.h"
#include "shared/net/Session.h"
#include "shared/ui/Ui.h"

namespace coop::players {

namespace {

using game::Cmd;
using game::CVector;
using game::Field;
using proto::WireCommon;
using proto::WireOnFoot;
using proto::WireVehicleState;

// fields of the mobile build's CPed (aml-psdk 2.10 compiled for arm64 equals the code of 2.11.311, 22.11.2026)
constexpr int kMatrix = 0x18, kPlacement = 0x08, kArea = 0x4B, kMoveSpeed = 0x68, kMoveState = 0x550;
constexpr int kFlags1 = 0x585, kFlags3 = 0x587;  // bInVehicle 1 bIsInTheAir 2; bIsDucking 4 (IsPedInControl reads 0x585)
constexpr int kHealth = 0x6AC, kArmour = 0x6B4, kRotation = 0x6C4, kAimRotation = 0x6C8;
constexpr int kWeapons = 0x730, kWeaponSize = 0x20, kWeaponAmmo = 0x0C, kWeaponSlot = 0x8DC;
constexpr int kPedVehicle = 0x708;                         // CPed::m_pVehicle
constexpr int kModel = 0x32, kPlayerData = 0x540, kClothesDesc = 0x08;  // CEntity::m_nModelIndex, CPed::m_pPlayerData
constexpr int kFightStyle = 0x8FD, kFightMoves = 0x8FE;    // CPed::m_nFightingStyle, m_nAllowedAttackMoves
constexpr size_t kClothesSize = 0x78;                      // CPedClothesDesc, as the PC's (aml-psdk CHECKSIZE)
constexpr int kCarDriver = 0x5A0, kCarPassengers = 0x5A8;  // CVehicle::m_pDriver, m_apPassengers[8]
constexpr int kCopyModel = 105;   // FAM1 in green: CJ himself needs the player's clothes, a later step
constexpr uint64_t kGoneMs = 5000;  // no state for that long: its copy goes
constexpr float kWarpDist = 10.0f;
constexpr int kIntelligence = 0x538;  // CPed::m_pIntelligence (its CTaskManager at +8)
constexpr int kAttachedTo = 0x150;    // CPhysical::m_pAttachedTo (CPed::DettachPedFromEntity clears it)
constexpr int kPedType = 0x720, kClump = 0x20;  // CPed::m_nPedType (0, 1 the players), CEntity::m_pRwClump
// CTaskSimpleStealthKill (0x38 bytes here, its constructor): target 0x18, the knife's animation group 0x20; type 1027
constexpr int TASK_SIMPLE_STEALTH_KILL = 1027, kStealthTarget = 0x18, kStealthGroup = 0x20, kStealthSize = 0x38;
// CAnimBlendAssociation (its constructor from the static one): group 0x1A, blend amount 0x30, animation 0x44
constexpr int kAssocGroup = 0x1A, kAssocBlend = 0x30;
constexpr int ANIM_KILL_KNIFE_PED_DIE = 350;
constexpr int kCarFlags2 = 0x56A;     // CVehicle's flags, byte 2: bHasBeenOwnedByPlayer 2
// the task types (the same numbers as the PC's, GetTaskType of each class in 2.11.311)
constexpr int TASK_COMPLEX_DIE = 217, TASK_ENTER_CAR_AS_PASSENGER = 700, TASK_ENTER_CAR_AS_DRIVER = 701, TASK_LEAVE_CAR = 704;
constexpr int TASK_CAR_DRIVE_TO_POINT = 710, TASK_ENTER_CAR_AS_PASSENGER_TIMED = 712, TASK_ENTER_CAR_AS_DRIVER_TIMED = 713;
// arm64 layouts (their constructors in 2.11.311): CTaskComplexEnterCar m_Car 0x18, m_TargetDoor 0x24, m_TargetSeat 0x2C
// (the timed passenger's door 0x24 too); CTaskComplexCarDrive's car 0x18; CTaskComplexDie's group 0x1C, animation 0x20
constexpr int kTaskCar = 0x18, kTaskDoor = 0x24, kTaskSeat = 0x2C, kDieGroup = 0x1C, kDieAnim = 0x20;
constexpr uint64_t kEnterGraceMs = 4000;  // the copy's own walk to the door and in, before a warp (the PC's)
// A car its owner still walks up to (a jack of one rolling to a stop) is entered as there up to this speed (the PC's)
constexpr float kOwnerWalksUpSpeed = 8.0f;

void* (*FindPlayerPed)(int) = nullptr;
void* (*GetPed)(int) = nullptr;
bool (*CalcScreenCoors)(const CVector*, CVector*, float*, float*, bool, bool) = nullptr;

CVector PedPos(void* ped) {
    auto* m = Field<uint8_t*>(ped, kMatrix);
    return m ? *(CVector*)(m + 0x30) : Field<CVector>(ped, kPlacement);
}

uint8_t HealthByte(float h) { return h <= 0.0f ? 0 : h < 1.0f ? 1 : h > 255.0f ? 255 : (uint8_t)h; }

enum class Mode { OnFoot, Driver, Passenger };

struct Copy {
    WireOnFoot st;
    uint8_t armourFull = 100;  // the most armour seen on it: a full one is 150 after the vigilante missions
    bool hasState = false;
    Mode mode = Mode::OnFoot;
    uint16_t vehNetId = 0;
    int8_t seat = 0;
    uint64_t recvMs = 0, taskMs = 0, warpMs = 0;
    int handle = -1, blip = -1, area = -1;
    CVector taskTarget{};
    int taskMode = 0;
    int weapon = 0;  // in its hands here
    bool player = false;  // a CPlayerPed of the second slot moved by its owner's pad (CopyPed), else FAM1 moved by tasks
    int dressed = -1;     // the handle its owner's clothes were put on
    // its owner walks to a car's door (G_PLAYER_ENTER_CAR) or gets out (G_PLAYER_EXIT_CAR): the copy does it by the game's
    // own task, not warped meanwhile. An enter for a car not here yet waits for it 3 s.
    uint64_t enterTaskMs = 0, exitTaskMs = 0, enterAskedMs = 0;
    uint64_t offBikeMs = 0;  // since when its copy is off the bike our player still rides behind it (OffItsBike)
    uint16_t enterNetId = 0;
    int8_t enterSeat = -1;
    // its owner's fall (G_PLAYER_DEATH): the default group's animation, and when it came
    int dieAnim = -1;
    uint64_t dieMs = 0, deadSinceMs = 0;
    bool deadShown = false;
    uint8_t seatPose = 0;  // aboard: 1 a car's seat, 2 a bench
    // KeepApart: since when it stands inside our player, and whether it is hidden for it
    uint64_t overlapMs = 0;
    bool hiddenOnSpot = false;
    bool wayfarerFace = false;  // HoldWayfarerFace on it
    // in a script person's place (SetAvatar: our pool table's second player stands as its bar opponent): where that one
    // stands and faces, and the animation it plays at its time
    int avatar = -1;
    void* avatarAnim = nullptr;
    // held by a cutscene of ours (features/host-scenes: on its way in the scene, the PC's Hold of the partners' copies):
    // its owner's states do not move, arm or seat it meanwhile
    bool sceneHeld = false;
    CVector street{};  // where its owner was last seen in the street (area 0): its door into an interior
    // its owner goes through a door since doorMs (F2_DOOR), facing doorHeading then; turned from it: gone in (hidden)
    uint64_t doorMs = 0;
    float doorHeading = 0.0f;
    int8_t doorFromArea = 0;
    bool goneInDoor = false;
    uint64_t duckOffMs = 0, jetpackMs = 0;
    int8_t doorArea = 0;      // the interior its blip's door was found for (on the ped doorPed)
    void* doorPed = nullptr;
    uint64_t climbMs = 0;     // its own climb (TASK_SIMPLE_CLIMB) was seen then
    sprint::Keep sprintKeep;  // its sprint kept to its owner's (DrivePlayer)
    // DriveByAsOwner: the point its drive-by task was last given and when
    int gunTarget = -1;
    uint64_t gunTaskMs = 0;
    int8_t lockable = -1;  // whether our lock-on may take it, as last told to the game (-1 not yet)
};
void SeenOutside(Copy& c) {
    if (c.st.area == 0) c.street = {c.st.pos.x, c.st.pos.y, c.st.pos.z};
}

// the other players' looks (G_PLAYER_LOOK): CJ's clothes and body, put on their copies
struct Look {
    std::vector<uint8_t> clothes;
    uint16_t model = 0;
    std::string special;  // a special character's file name (models 290-299)
    uint8_t style = 0, moves = 0;  // its fighting style (a gym's) and allowed moves: 0 none sent
};
std::map<uint8_t, Look> g_looks;

// The colour each player chose for its mark on the others' radar (G_MARK_COLOUR: white, red, green, blue, yellow or
// RRGGBB; empty: the allies' blue): its copy's blip and its nickname in it, as on the PC (MarkRgba, NameColour)
std::map<uint8_t, std::string> g_marks;
// CHANGE_BLIP_COLOUR's value: one of the game's colours by its index, or RGBA; -1 none chosen
int64_t BlipColour(const std::string& name) {
    static const std::pair<const char*, int> kNamed[] = {{"red", 0}, {"green", 1}, {"blue", 2}, {"white", 3}, {"yellow", 4}};
    for (auto& [n, c] : kNamed)
        if (name == n) return c;
    if (name.size() != 6 || name.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return -1;
    return (int64_t)((uint32_t)strtoul(name.c_str(), nullptr, 16) << 8 | 0xFF);
}
// the nickname's ARGB: the game's named colours as its radar has them, RRGGBB as it is; none: the host's light blue,
// a partner's light green
uint32_t NameArgb(uint8_t id) {
    auto it = g_marks.find(id);
    int64_t c = it == g_marks.end() ? -1 : BlipColour(it->second);
    static const uint32_t kNamed[] = {0xFFB4191D, 0xFF36682C, 0xFF323C7F, 0xFFE1E1E1, 0xFFDCBE20};
    if (c < 0) return id == net::Net().HostId() ? 0xFF64B4FF : 0xFF78DC78;
    if (c <= 4) return kNamed[c];
    return 0xFF000000u | (uint32_t)(c >> 8);
}
bool ChosenArgb(const std::string& colour, uint32_t& argb) {
    int64_t c = BlipColour(colour);
    static const uint32_t kNamed[] = {0xFFB4191D, 0xFF36682C, 0xFF323C7F, 0xFFE1E1E1, 0xFFDCBE20};
    if (c < 0) return false;
    argb = c <= 4 ? kNamed[c] : 0xFF000000u | (uint32_t)(c >> 8);
    return true;
}
// The arrows (DrawRadarArrows): CRadar::DrawRotatingRadarSprite with the centre sprite as CRadar::DrawBlips draws our
// player (RadarBlipSprites' 8-byte CSprite2d, the size a share of the radar's widget: 1 for ours, ours smaller, the PC's
// 5 of 8; the angle the heading less the radar's orientation and a half turn; the colour by a pointer to a copy)
struct V2 {
    float x, y;
};
bool g_arrowHook = false;
void (*ToRadar)(V2&, const V2&) = nullptr;   // CRadar::TransformRealWorldPointToRadarSpace
float (*LimitRadar)(V2&) = nullptr;           // CRadar::LimitRadarPoint
void (*ToScreen)(V2&, const V2&) = nullptr;  // CRadar::TransformRadarPointToScreenSpace
void (*RotatingSprite)(void*, float, float, float, float, const game::CRGBA*) = nullptr;
uint32_t (*TraceColour)(uint32_t, uint8_t, uint8_t) = nullptr;  // CRadar::GetRadarTraceColour: RRGGBBAA
uint8_t* g_blipSprites = nullptr;                               // CRadar::RadarBlipSprites
const V2* g_radarOrigin = nullptr;                              // CRadar::vec2DRadarOrigin
bool Arrows() { return g_arrowHook && Cfg().partnerArrow && RotatingSprite; }

void ColourBlip(uint8_t id, int blip) {
    auto it = g_marks.find(id);
    int64_t c = it == g_marks.end() ? -1 : BlipColour(it->second);
    if (blip >= 0 && c >= 0) game::Cmd(0x0165).I(blip).I((int32_t)c).Run();  // CHANGE_BLIP_COLOUR
}

bool InCar(void* ped) { return (Field<uint8_t>(ped, kFlags1) & 1) && Field<void*>(ped, kPedVehicle); }

void* (*FindActiveTask)(void*, int) = nullptr;  // CTaskManager::FindActiveTaskByType: the whole tree, a sequence's too
void* ActiveTask(void* ped, int type) {
    void* intel = Field<void*>(ped, kIntelligence);
    return intel && FindActiveTask ? FindActiveTask((uint8_t*)intel + 8, type) : nullptr;
}
bool EnteringCar(void* ped) {
    for (int t : {TASK_ENTER_CAR_AS_PASSENGER, TASK_ENTER_CAR_AS_DRIVER, TASK_ENTER_CAR_AS_PASSENGER_TIMED,
                  TASK_ENTER_CAR_AS_DRIVER_TIMED})
        if (ActiveTask(ped, t)) return true;
    return false;
}
// its car has gone on without it (on the move, or away): an enter animation would only run after it
bool CarGoneOn(void* car, void* ped, float maxSpeed = 3.0f) {
    CVector v = Field<CVector>(car, kMoveSpeed), a = PedPos(car), b = PedPos(ped);
    return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) * 50.0f > maxSpeed ||
           std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)) > 8.0f;
}
// the seat a passenger's door leads to (the PC's SeatOfTargetDoor)
int SeatOfTargetDoor(int door) { return door == 11 ? 1 : door == 9 ? 2 : 0; }
int MaxPassengers(int carHandle) {
    int max = 0;
    Cmd(0x01EA).I(carHandle).Out(&max).Run();  // GET_MAXIMUM_NUMBER_OF_PASSENGERS
    return std::clamp(max, 0, 8);
}

// The default animation group's (ped.ifp) range: a death's fall from another game is one of its animations
bool DefaultGroupHas(int anim) {
    static auto* groups = (uint8_t**)game::Addr("_ZN12CAnimManager19ms_aAnimAssocGroupsE");  // CAnimBlendAssocGroup[], 0x20 each
    uint8_t* g = groups ? *groups : nullptr;
    if (!g || !Field<void*>(g, 0x08)) return false;  // m_pAssociations: not loaded
    int count = Field<int32_t>(g, 0x10), first = Field<int32_t>(g, 0x14);  // m_nNumAnimations, m_nIdOffset
    return anim >= first && anim < first + count;
}

// The copy dies by TASK_DIE, and that task always falls the same way: its owner fell otherwise (a spin, a skid back).
// Our TASK_DIE gets the owner's animation (G_PLAYER_DEATH) in its constructor (the PC's HookDieCtor); the script's
// TASK_DIE builds it through the import table (CRunningScript::ProcessCommands1400To1499).
int g_dieAnim = -1;
int g_dieGroup = 0;  // the default group, or the knife's when the copy lies in a stealth kill's KILL_KNIFE_PED_DIE
void (*o_dieCtor)(void*, int, int, int, float, float, bool, bool, int, bool) = nullptr;
void H_dieCtor(void* task, int weapon, int group, int anim, float delta, float speed, bool stealth, bool falling, int dir,
               bool railing) {
    if (g_dieAnim >= 0) group = g_dieGroup, anim = g_dieAnim;
    o_dieCtor(task, weapon, group, anim, delta, speed, stealth, falling, dir, railing);
}

std::map<uint8_t, Copy> g_copies;
uint64_t g_lastSend = 0;
std::vector<uint8_t> g_sentLook;
uint64_t g_lookSentMs = 0;

// The last state on foot, sent again while the game stands: a dialog on top pauses the phone's game (no frames), the
// app goes to the background, and the PC dropped the copy of a player silent for 5 s, then made it again (22.11.2026)
std::mutex g_keepMutex;
WireOnFoot g_keepState;
bool g_keepValid = false;
std::atomic<uint64_t> g_lastStateMs{0};

void KeepAlive() {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (NowMs() - g_lastStateMs < 1000 || !net::Net().Online()) continue;
        Writer w(proto::G_PLAYER_ONFOOT);
        {
            std::lock_guard<std::mutex> lock(g_keepMutex);
            if (!g_keepValid) continue;
            g_keepState.Write(w);
        }
        net::Net().Send(proto::CH_STATE, w);
    }
}

// Our CJ's clothes, body, model and fighting style (the PC's G_PLAYER_LOOK, Progress.cpp): its copy there wears them.
// At once when they change and every 10 s for players who come later.
void SendLook(void* me, uint64_t now) {
    void* data = Field<void*>(me, kPlayerData);
    auto* desc = data ? Field<const uint8_t*>(data, kClothesDesc) : nullptr;
    if (!desc) return;
    std::vector<uint8_t> look(desc, desc + kClothesSize);
    uint16_t model = (uint16_t)Field<int16_t>(me, kModel);
    look.push_back((uint8_t)model), look.push_back((uint8_t)(model >> 8));
    look.push_back(Field<uint8_t>(me, kFightStyle)), look.push_back(Field<uint8_t>(me, kFightMoves));
    bool changed = look != g_sentLook;
    if (!(changed && now - g_lookSentMs >= 200) && now - g_lookSentMs <= 10000) return;
    Writer w(proto::G_PLAYER_LOOK);
    w.Bytes(desc, kClothesSize);
    w.U16(model);
    w.Str(skin::OwnName(model), 64);  // a pack's or an own skin's key (its number is this game's), else none
    w.U8(Field<uint8_t>(me, kFightStyle));
    w.U8(Field<uint8_t>(me, kFightMoves));
    net::Net().Send(proto::CH_RELIABLE, w);
    g_sentLook = std::move(look);
    g_lookSentMs = now;
}
int g_decisions = -1;

// Our stats for our copies in the others' games (G_PLAYER_STATS, the PC's Progress.cpp): its weapon skills (two
// pistols), stamina, fat and muscle. On a change (3 s apart at most) and every 10 s, as the PC sends them.
void SendStats(uint64_t now) {
    static std::vector<uint8_t> sent;
    static uint64_t sentMs = 0;
    if (now - sentMs < 1000) return;
    std::vector<uint8_t> stats(copyped::kStatsBlockSize);
    if (!copyped::OurStats(stats.data())) return;
    if (!((stats != sent && now - sentMs > 3000) || now - sentMs > 10000)) return;
    Writer w(proto::G_PLAYER_STATS);
    w.Bytes(stats.data(), stats.size());
    net::Net().Send(proto::CH_RELIABLE, w);
    sent = std::move(stats);
    sentMs = now;
}

void Destroy(Copy& c) {
    if (c.blip >= 0) Cmd(0x0164).I(c.blip).Run();  // REMOVE_BLIP
    if (void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr) {
        if (c.player) {
            if (InCar(ped)) {  // the car keeps it in its seat count otherwise
                CVector p = PedPos(ped);
                Cmd(0x0362).I(c.handle).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
            }
            copyped::Remove(ped);
        } else {
            Cmd(0x009B).I(c.handle).Run();  // DELETE_CHAR
        }
    }
    c.blip = c.handle = -1;
    c.player = false, c.dressed = -1;
    c.overlapMs = 0, c.hiddenOnSpot = false;
}

// Our blows for the other games' copies, by what our fight does and not by our finger: the phone's attack button held
// strikes again and again on a timer and its double tap is the other blow (CPad::MeleeAttackJustDown, REA 0x49E2C0), but
// a PC's copy strikes on its fire button going down, and the other blow on its enter key with its target button held
// (the PC's CPad::MeleeAttackJustDown). Each new blow of our fight task is 120 ms of those buttons: its animation at
// 0x28, the blow's number in its combo at 0x39, the command it began with at 0x3B, 11 the attack and 12 the other one
// (CTaskSimpleFight::StartAnim).
uint16_t BlowButtons(void* me) {
    static auto fighting = game::Fn<void* (*)(void*)>("_ZNK16CPedIntelligence15GetTaskFightingEv");
    static void* lastAnim = nullptr;
    static int lastHit = -1;
    static uint64_t until = 0;
    static bool other = false;
    void* intel = Field<void*>(me, kIntelligence);
    void* fight = intel && fighting ? fighting(intel) : nullptr;
    void* anim = fight ? Field<void*>(fight, 0x28) : nullptr;
    int hit = fight ? Field<int8_t>(fight, 0x39) : -1, command = fight ? Field<int8_t>(fight, 0x3B) : 0;
    // not the blow at one lying on the ground (the combo's move 3, CTaskSimpleFight::ChooseAttackPlayer after
    // FindTargetOnGround): a copy finds nobody lying at its own feet and stood still while ours finished its man off
    // (29.11). That one goes as its animation (features/anims' CurrentActivity).
    bool blow = anim && command >= 11 && command <= 14 && hit != 3;
    if (blow && (anim != lastAnim || hit != lastHit)) until = NowMs() + 120, other = command == 12;
    lastAnim = blow ? anim : nullptr, lastHit = blow ? hit : -1;
    if (NowMs() >= until) return 0;
    return other ? proto::WirePad::B_RS1 | proto::WirePad::B_TRIANGLE : proto::WirePad::B_CIRCLE;
}

// The buttons the other games' copies act on (jump, fire), with no question of ours to the pad: the touch controls give
// no pad state, and every question about a touch button shows that button for a frame (CTouchInterface::IsTouched and
// the rest enable their widget for the frames asked, REA 0x501918). Asked here every 33 ms as our player's code asks
// them, the sprint button (CPad::GetJump: a double tap of it) and the attack button stood on the screen wherever the
// game shows none: over an RC toy's buttons (27.11), in the water, with a parachute, at a minigame. The fire button is
// what the game's own code heard of it since our last state (copyped's hooks), a jump and a climb are their tasks. The
// stick is made from the speed at the other end (F_TASK_WALK).
uint16_t Buttons(void* me) {
    bool fire = copyped::TakeFireHeard(), saw = copyped::TakeMeleeHeard();  // taken whatever comes next: none stale later
    static auto* slots = (uint8_t*)game::Addr("_ZN6CWorld7PlayersE");
    if (InCar(me) || (slots && Field<void*>(slots, 0xE0))) return 0;  // a train's cab, a toy flown (m_pRemoteVehicle)
    uint16_t b = 0;
    // A jump is its task (TASK_COMPLEX_JUMP 211): the touch controls' jump is a double tap, true for a frame, and a copy
    // jumps on the button going down. Our climb (TASK_SIMPLE_CLIMB 254, a ledge caught in a fall has no jump task over
    // it): the phone pulls itself up by its stick (CPad::GetAutoClimb), a PC's player and every copy by the jump button
    // held at the end of the grab and while it hangs (CTaskSimpleClimb::ProcessPed: animations 0x80 and 0x81). Held
    // only while ours pulls itself up (the task's height at 0x15 past the grab, 0), and for the first quarter second
    // of a grab so that a falling copy catches the ledge too: held all through the climb, the copy went up while ours
    // still hung on the edge (29.11).
    static uint64_t climbSince = 0;
    void* climb = ActiveTask(me, 254);
    if (!climb) climbSince = 0;
    else if (!climbSince) climbSince = NowMs();
    if (ActiveTask(me, 211) || (climb && (Field<int8_t>(climb, 0x15) > 0 || NowMs() - climbSince < 250))) b |= proto::WirePad::B_SQUARE;
    if (fire) b |= proto::WirePad::B_CIRCLE;
    // Under water (CTaskSimpleSwim's state at 0x12: 3 going under, 4 swimming there): a PC's player dives with its fire
    // button going down while it swims on top (the PC's CTaskSimpleSwim::ProcessControlInput: WeaponJustDown), the touch
    // controls with a dive button of their own, and our copy stayed on top in its stroke, pulled under after us. Pressed
    // anew every 0.8 s while we are under: a copy takes it only in its slow states on top.
    static auto swimTask = game::Fn<void* (*)(const void*)>("_ZNK16CPedIntelligence11GetTaskSwimEv");
    void* intel = Field<void*>(me, kIntelligence);
    if (void* swim = intel && swimTask ? swimTask(intel) : nullptr) {
        int state = Field<int16_t>(swim, 0x12);
        if ((state == 3 || state == 4) && NowMs() / 400 % 2 == 0) b |= proto::WirePad::B_CIRCLE;
        // Its strokes under the water are the sprint button there (the PC's CTaskSimpleSwim::ProcessControlInput:
        // CPlayerPed::ControlButtonSprint for SWIM_UNDERWATER_SPRINTING): with none the copy hung under the water in the
        // pose of its dive, pulled after us (29.11: "a statue"). Held while ours moves there.
        CVector v = Field<CVector>(me, kMoveSpeed);
        if (state == 4 && v.x * v.x + v.y * v.y + v.z * v.z > 0.0001f) b |= proto::WirePad::B_CROSS;  // over 0.5 m/s
    }
    // A blow of fists or a melee weapon is the touch controls' attack button (CPad::GetMeleeAttack): GetWeapon answers it
    // only while aiming here, and the PC's copy struck nothing while ours fought people (25.11). The PC strikes with its
    // fire button: one press a blow (BlowButtons), held for the chainsaw (9) that runs while it is down.
    int slot = Field<int8_t>(me, 0x8DC);
    int w = slot >= 0 && slot < 13 ? Field<int32_t>(me, 0x730 + slot * 0x20) : -1;
    if (w >= 0 && w <= 15 && !(Field<uint8_t>(me, 0x585) & 1)) {
        if (w == 9) b |= saw ? proto::WirePad::B_CIRCLE : 0;
        else b |= BlowButtons(me);
    }
    // Our jetpack's thrust: the game takes it from the pad's accelerate and brake (CTaskSimpleJetPack::ProcessControlInput),
    // a PC's copy from its cross and square. Asked only with the jetpack on: the game asks the same then, and a question
    // shows its button.
    static auto getPad = game::Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
    static auto jetpackTask = game::Fn<void* (*)(const void*)>("_ZNK16CPedIntelligence14GetTaskJetPackEv");
    static auto accelerate = game::Fn<int (*)(void*)>("_ZN4CPad13GetAccelerateEv");
    static auto brake = game::Fn<int (*)(void*)>("_ZN4CPad8GetBrakeEv");
    void* pad = getPad ? getPad(0) : nullptr;
    if (pad && intel && jetpackTask && accelerate && brake && jetpackTask(intel)) {
        if (accelerate(pad)) b |= proto::WirePad::B_CROSS;
        if (brake(pad)) b |= proto::WirePad::B_SQUARE;
    }
    return b;
}

// Our aim for the other games' copies of us (AimWire.h). We aim when the game's own targeting is on for our player
// (CCamera::IsTargetingActive, REA 0x475608): something locked onto (CPed::m_pTargetedObject, 0x8E0), a free aim
// (CPlayerPedData + 0x48, bit 3) or a first-person weapon's view (the camera's player weapon mode at 0x80C: 7 a sniper
// rifle's, 8 and 51 the rocket launchers', 46 the camera's, 34). With a gun that can be aimed (CWeaponInfo's flags at
// 0x18, bit 0) the state takes the PC's target button and the camera of that aim: along the line to what is locked
// onto, else the line our own shots take (CCamera::Find3rdPersonCamTargetVector of our camera, REA 0x46FD90: the range
// in s0, the gun's place in s1-s3). A first-person view goes as it is: the active CCam (TheCamera + 0x178, 0x228 each,
// the index at 0x5F) has its front at 0x168, its source at 0x174, its up at 0x18C and its field of view at 0x8C. Fists
// and blades lock on as before, with no button: their fights go by BlowButtons.
void FillAim(void* me, WireOnFoot& st) {
    static auto* camera = (uint8_t*)game::Addr("TheCamera");
    static auto aimLine = game::Fn<bool (*)(void*, float, CVector, CVector*, CVector*)>(
        "_ZN7CCamera28Find3rdPersonCamTargetVectorEf7CVectorRS0_S1_");
    static auto weaponInfo = game::Fn<void* (*)(int, int8_t)>("_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponTypea");
    static auto* cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    void* data = Field<void*>(me, kPlayerData);
    if (!camera || !data || !weaponInfo || (cutscene && *cutscene) || InCar(me) || st.health == 0) return;
    int mode = Field<uint16_t>(camera, 0x80C);
    bool firstPerson = mode == 7 || mode == 8 || mode == 34 || mode == 46 || mode == 51;
    CVector pos = PedPos(me);
    if (firstPerson) {
        const uint8_t* cam = camera + 0x178 + camera[0x5F] * 0x228;
        CVector f = Field<CVector>(cam, 0x168), s = Field<CVector>(cam, 0x174), u = Field<CVector>(cam, 0x18C);
        float len = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);
        // its own camera's: near our player, a unit front (a scripted camera is neither)
        if (std::fabs(len - 1.0f) > 0.05f || std::hypot(s.x - pos.x, s.y - pos.y) > 5.0f || std::fabs(s.z - pos.z) > 5.0f) return;
        float rise = std::atan2(f.z, std::hypot(f.x, f.y));
        st.cam.mode = st.cam.weaponMode = (uint16_t)mode;
        st.cam.fov = Field<float>(cam, 0x8C);
        st.cam.front = {f.x, f.y, f.z};
        st.cam.sourceOffset = {s.x - pos.x, s.y - pos.y, s.z - pos.z};
        st.cam.up = {u.x, u.y, u.z};
        st.cam.alpha = rise, st.cam.beta = std::atan2(-f.y, -f.x), st.cam.lookPitch = -rise;
        st.pad.buttons |= proto::WirePad::B_RS1;
        return;
    }
    void* target = Field<void*>(me, 0x8E0);
    if (!target && !(Field<uint16_t>(data, 0x48) & 8)) return;
    void* info = st.weapon ? weaponInfo(st.weapon, 1) : nullptr;
    if (!info || !(Field<uint8_t>(info, 0x18) & 1)) return;
    CVector chest{pos.x, pos.y, pos.z + 0.7f}, d;
    if (target) {
        CVector t = PedPos(target);
        d = {t.x - chest.x, t.y - chest.y, t.z - chest.z};
    } else {
        CVector from{}, to{};
        if (!aimLine || !aimLine(camera, 20.0f, chest, &from, &to)) return;
        d = {to.x - from.x, to.y - from.y, to.z - from.z};
    }
    float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (!(len > 0.3f)) return;  // on top of its target, or a camera with no line: as a hip shot
    AimAlong(d.x / len, d.y / len, d.z / len, st.cam);
    st.pad.buttons |= proto::WirePad::B_RS1;
}

// The game stands under its own menu (the pause menu, the map: gMobileMenu + 0x24 or + 0x30 set, as Idle asks it;
// CTimer::m_UserPause, m_CodePause) while its frames go on (OS_ApplicationTick), and our player and its car keep the
// speed they had there. With it our state on foot went on saying "walking" (F_TASK_WALK: the other game makes our
// copy's stick from the speed) and the copy ran on the spot at the other end while we read the map; a car's copy stood
// ahead of its place by that speed. Our states stand still there, with no button held, as a PC's in its menu (its pad
// is left out of them).
bool GameStands() {
    static auto* userPause = (const uint8_t*)game::Addr("_ZN6CTimer11m_UserPauseE");
    static auto* codePause = (const uint8_t*)game::Addr("_ZN6CTimer11m_CodePauseE");
    static auto* menu = (const uint8_t*)game::Addr("gMobileMenu");
    // in a session it runs on under its menu (app/patches, [game] no_pause_menu): our car rolls on there, and so do its states
    bool runsOn = Cfg().noPauseMenu && net::Net().Online();
    if (!runsOn && menu && (Field<int32_t>(menu, 0x24) != 0 || Field<void*>(menu, 0x30) != nullptr)) return true;
    return (userPause && *userPause) || (codePause && *codePause);
}

// our wanted level (CWanted::m_nWantedLevel 0x2C, CWanted::UpdateWantedLevel): the other games show its stars over our
// copy and the PC sends its cops after us while we are wanted and its player is not (Peds::CanGiveAwayType there)
void* (*FindPlayerWanted)(int) = nullptr;
// the passenger seat (EnterAsPassenger): CCarEnterExit::ComputeTargetDoorToEnterAsPassenger (the seat's door: 8, 9, 11;
// -1 none) and GetPositionToOpenCarDoor (a CVector in s0-s2), CPools::GetVehicle and GetPedRef
int (*TargetDoor)(void*, int) = nullptr;
CVector (*DoorPos)(void*, int) = nullptr;
void* (*GetVehicle)(int) = nullptr;
int (*GetPedRefFn)(void*) = nullptr;
int (*GetVehicleRefFn)(void*) = nullptr;
uint8_t* g_groups = nullptr;              // CPedGroups::ms_groups: 8 of 0x4A0 bytes
const uint8_t* g_activeGroups = nullptr;  // CPedGroups::ms_activeGroups
// CWidgetPlayerInfo::DrawWeaponIcon(CPed*, CRect, float alpha): this unused, the rect by value (four floats in s0-s3)
struct IconRect {
    float left, bottom, right, top;
};
void (*WeaponIcon)(void*, void*, IconRect, float) = nullptr;

uint8_t WantedLevel() {
    void* wanted = FindPlayerWanted ? FindPlayerWanted(-1) : nullptr;
    return wanted ? (uint8_t)std::clamp(Field<int32_t>(wanted, 0x2C), 0, 6) : 0;
}

// health, weapon, area: what the PC's FillCommon takes for its in-car states
WireCommon Common(void* me) {
    WireCommon c;
    c.health = HealthByte(Field<float>(me, kHealth));
    c.armour = HealthByte(Field<float>(me, kArmour));
    int slot = Field<int8_t>(me, kWeaponSlot);
    if (slot >= 0 && slot < 13) {
        int type = Field<int32_t>(me, kWeapons + slot * kWeaponSize);
        c.weapon = type >= 0 && type <= 255 ? (uint8_t)type : 0;
        c.ammo = (uint16_t)std::clamp(Field<int32_t>(me, kWeapons + slot * kWeaponSize + kWeaponAmmo), 0, 65535);
    }
    c.area = game::PlayerArea(me);
    c.wanted = WantedLevel();
    float r = Field<float>(me, kRotation);
    c.cam.front = {-std::sin(r), std::cos(r), 0.0f};
    // Our lowrider's hydraulics: the other games compute the wheels of its copy from the driver's right stick and jump
    // (the PC's ApplyHydraulics, ours in vehicles::ApplyHydraulics), and the phone sent no stick, so the copy of a
    // phone's lowrider never moved. CAutomobile::HydraulicControl of this build reads them so: GetCarGunLeftRight(true,
    // true) and GetCarGunUpDown(true, null, 2500, true) (the screen's hydraulics region), the jump a press of its button
    // (GetHydraulicJump: widget 12 just pressed), held here 0.4 s as the PC's held button. A car (subclass 0) with
    // HYDRAULIC_INST (the handling's flags 0x4B8, 0x20000), our player at its wheel.
    void* car = InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    if (car && Field<void*>(car, kCarDriver) == me && Field<int32_t>(car, 0x738) == 0 && (Field<uint32_t>(car, 0x4B8) & 0x20000)) {
        static auto getPad = game::Fn<void* (*)(int)>("_ZN4CPad6GetPadEi");
        static auto leftRight = game::Fn<int16_t (*)(void*, bool, bool)>("_ZN4CPad18GetCarGunLeftRightEbb");
        static auto upDown = game::Fn<int16_t (*)(void*, bool, void*, float, bool)>("_ZN4CPad15GetCarGunUpDownEbP11CAutomobilefb");
        static auto jump = game::Fn<bool (*)(void*)>("_ZN4CPad16GetHydraulicJumpEv");
        static uint64_t jumpUntil = 0;
        void* pad = getPad ? getPad(0) : nullptr;
        if (pad && leftRight && upDown) {
            c.pad.rx = (int8_t)std::clamp<int>(leftRight(pad, true, true), -128, 127);
            c.pad.ry = (int8_t)std::clamp<int>(upDown(pad, true, nullptr, 2500.0f, true), -128, 127);
        }
        if (pad && jump && jump(pad)) jumpUntil = NowMs() + 400;
        if (NowMs() < jumpUntil) c.pad.buttons |= 1u << 9;  // the PC's B_SHOCKR
    }
    if (fillCommon) fillCommon(c);  // our drive-by: its aim, fire and camera (features/driveby)
    return c;
}

// At the wheel: our car's state as the PC's G_PLAYER_DRIVER (its copy there follows it), a copy of the other game's car
// taken over first; in another's seat: G_PLAYER_PASSENGER with the seat
void SendInCar(void* me, void* car, uint64_t now) {
    uint16_t netId = vehicles::NetIdOf(car);
    if (!netId) return;
    bool driver = Field<void*>(car, kCarDriver) == me;
    if (now - g_lastSend < (driver ? 33u : 100u)) return;
    g_lastSend = now;
    {
        std::lock_guard<std::mutex> lock(g_keepMutex);
        g_keepValid = false;  // in a car: no state on foot to repeat
    }
    g_lastStateMs = now;
    WireCommon common = Common(me);
    if (driver) {
        vehicles::TakeOwnership(netId);
        WireVehicleState vs;
        vehicles::Capture(car, vs);
        if (GameStands()) vs.vel = {}, vs.turn = {}, vs.gas = 0;
        vs.time = (uint32_t)now;
        Writer w(proto::G_PLAYER_DRIVER);
        w.U16(netId);
        vs.Write(w);
        common.Write(w);
        net::Net().Send(proto::CH_STATE, w);
        return;
    }
    int seat = 0;
    for (int i = 0; i < 8; ++i)
        if (Field<void*>(car, kCarPassengers + i * 8) == me) seat = i;
    CVector p = PedPos(car);
    Writer w(proto::G_PLAYER_PASSENGER);
    w.U16(netId);
    w.I8((int8_t)seat);
    w.U32((uint32_t)now);
    w.Vec({p.x, p.y, p.z});
    common.Write(w);
    net::Net().Send(proto::CH_STATE, w);
}

// our mark's colour for the others (G_MARK_COLOUR): on a change and every 15 s, as the PC's
void SendMarkColour(uint64_t now) {
    static std::string sent = "?";  // none sent yet: no colour is called so
    static uint64_t sentMs = 0;
    const std::string& colour = Cfg().markColour;
    if (colour == sent && now - sentMs < 15000) return;
    Writer w(proto::G_MARK_COLOUR);
    w.Str(colour, 16);
    net::Net().Send(proto::CH_RELIABLE, w);
    sent = colour, sentMs = now;
}

// Our player's fall for its copies (G_PLAYER_DEATH): the default group's only, as the PC sends it
bool g_deathSent = false;
void ReportDeath(void* me) {
    if (Field<float>(me, kHealth) > 0.0f) {
        g_deathSent = false;
        return;
    }
    if (g_deathSent) return;
    void* die = ActiveTask(me, TASK_COMPLEX_DIE);
    if (die && Field<int32_t>(die, kDieGroup) == 0) {
        Writer w(proto::G_PLAYER_DEATH);
        w.I16((int16_t)Field<int32_t>(die, kDieAnim));
        net::Net().Send(proto::CH_RELIABLE, w);
        LOGI("Died with animation %d", Field<int32_t>(die, kDieAnim));
    }
    g_deathSent = die != nullptr;
}

// a seat a player's states say it sits in (its copy may not sit there here yet)
bool PlayerInSeat(uint16_t netId, int seat) {
    for (auto& [id, c] : g_copies)
        if (c.hasState && NowMs() - c.recvMs < 1500 && c.mode == Mode::Passenger && c.vehNetId == netId && c.seat == seat)
            return true;
    return false;
}
int FreeSeat(void* car, int carHandle, uint16_t netId) {
    for (int s = 0, max = MaxPassengers(carHandle); s < max; ++s)
        if (!Field<void*>(car, kCarPassengers + s * 8) && !PlayerInSeat(netId, s)) return s;
    return -1;
}

// Our player walks to a car's door or gets out: the others' copies do it by the game's own task, as the PC's
// DetectCarTasks tells them (without, they were warped into the seat). The task anywhere in what it does: a script's
// sequence holds it under the sequence.
void* g_enterReported = nullptr;
bool g_exitReported = false;
void ReportCarTasks(void* me) {
    void* task = nullptr;
    int type = -1;
    for (int t : {TASK_ENTER_CAR_AS_DRIVER, TASK_ENTER_CAR_AS_PASSENGER, TASK_ENTER_CAR_AS_PASSENGER_TIMED})
        if (!task && (task = ActiveTask(me, t))) type = t;
    if (!task && ActiveTask(me, TASK_LEAVE_CAR)) type = TASK_LEAVE_CAR;
    bool passenger = type == TASK_ENTER_CAR_AS_PASSENGER || type == TASK_ENTER_CAR_AS_PASSENGER_TIMED;
    if (task && (type == TASK_ENTER_CAR_AS_DRIVER || passenger)) {
        void* target = Field<void*>(task, kTaskCar);  // a registered reference: none once the car is gone
        // Another player drives it: a passenger seat at once (the PC's #29: the driver's way had been told to the other
        // game already, and its copy dragged it out)
        void* driver = target ? Field<void*>(target, kCarDriver) : nullptr;
        if (type == TASK_ENTER_CAR_AS_DRIVER && driver && CopyOf(driver) >= 0 && !net::Net().FriendlyFire()) {
            static auto getPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
            static auto getCarRef = game::Fn<int (*)(void*)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
            if (!getPedRef || !getCarRef) return;
            int car = getCarRef(target);
            Cmd(0x0792).I(getPedRef(me)).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY
            if (int seat = FreeSeat(target, car, vehicles::KnownId(target)); seat >= 0) {
                Cmd(0x05CA).I(getPedRef(me)).I(car).I(10000).I(seat).Run();  // TASK_ENTER_CAR_AS_PASSENGER
                LOGI("Another player drives this car: a passenger seat (%d) instead", seat);
            }
            return;
        }
        if (target && target != g_enterReported) {
            g_enterReported = target;
            if (uint16_t id = vehicles::NetIdOf(target)) {
                int seat = -1;
                if (type == TASK_ENTER_CAR_AS_PASSENGER_TIMED)  // the door the command chose for its seat
                    seat = SeatOfTargetDoor(Field<int32_t>(task, kTaskDoor));
                else if (passenger)  // the door once at it, else the seat (a door too)
                    seat = SeatOfTargetDoor(Field<int32_t>(task, kTaskDoor) ? Field<int32_t>(task, kTaskDoor)
                                                                            : Field<int32_t>(task, kTaskSeat));
                Writer w(proto::G_PLAYER_ENTER_CAR);
                w.U16(id);
                w.I8((int8_t)seat);
                net::Net().Send(proto::CH_RELIABLE, w);
            }
        }
    } else if (!InCar(me)) {
        g_enterReported = nullptr;
    }
    if (type == TASK_LEAVE_CAR && InCar(me)) {
        if (!g_exitReported) {
            g_exitReported = true;
            if (uint16_t id = vehicles::KnownId(Field<void*>(me, kPedVehicle))) {
                Writer w(proto::G_PLAYER_EXIT_CAR);
                w.U16(id);
                net::Net().Send(proto::CH_RELIABLE, w);
            }
        }
    } else if (!InCar(me)) {
        g_exitReported = false;
    }
}

// Our mission drives our player by script (TASK_CAR_DRIVE_TO_COORD, task 710) while it rides beside another player. The
// task sets the car's autopilot, but the car is the driver's game's and goes by its states, so the task never ends (the
// PC's "555 We Tip", 14.11). Ours takes the wheel, as the mission has it: the driver's game moves its player over
// (G_TAKE_WHEEL), then ours sits at the wheel with the script's task going on. The seat is set as the game's own warp
// sets it (CTaskSimpleCarSetPedInAsDriver, 0x38 bytes here, m_bWarpingInToCar at 0x30), with no flush: its sitting task
// goes to the default slot, the script's task stays in the primary one.
uint64_t g_wheelAskMs = 0;
void TakeWheelForScript(void* me) {
    static auto removePassenger = game::Fn<void (*)(void*, void*)>("_ZN8CVehicle15RemovePassengerEP4CPed");
    static auto setInCtor = game::Fn<void (*)(void*, void*, void*)>(
        "_ZN30CTaskSimpleCarSetPedInAsDriverC2EP8CVehicleP28CTaskUtilityLineUpPedWithCar");
    static auto setInProcess = game::Fn<bool (*)(void*, void*)>("_ZN30CTaskSimpleCarSetPedInAsDriver10ProcessPedEP4CPed");
    static auto setInDtor = game::Fn<void (*)(void*)>("_ZN30CTaskSimpleCarSetPedInAsDriverD2Ev");
    void* v = InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    void* task = v && Field<void*>(v, kCarDriver) != me ? ActiveTask(me, TASK_CAR_DRIVE_TO_POINT) : nullptr;
    uint16_t netId = task && Field<void*>(task, kTaskCar) == v ? vehicles::KnownId(v) : 0;
    if (!netId || !removePassenger || !setInCtor || !setInProcess || !setInDtor) {
        g_wheelAskMs = 0;
        return;
    }
    if (void* driver = Field<void*>(v, kCarDriver)) {
        int id = CopyOf(driver);
        if (id < 0 || NowMs() - g_wheelAskMs < 1000) return;  // a person of a mission drives: not ours to take
        if (!g_wheelAskMs) LOGI("Our mission drives our player, player %d at the wheel of %04X: asked for it", id, netId);
        g_wheelAskMs = NowMs();
        Writer w(proto::G_TAKE_WHEEL);
        w.U16(netId);
        w.U8((uint8_t)id);
        net::Net().Send(proto::CH_RELIABLE, w);
        return;
    }
    // the seat empty here, and no player's states say it sits there (its copy may not be at the wheel here yet)
    for (auto& [id, c] : g_copies)
        if (c.hasState && NowMs() - c.recvMs < 1500 && c.mode == Mode::Driver && c.vehNetId == netId) return;
    Field<uint8_t>(v, kCarFlags2) |= 2;  // bHasBeenOwnedByPlayer: else the seat reports a car theft on us
    removePassenger(v, me);
    alignas(8) uint8_t set[0x38];
    setInCtor(set, v, nullptr);
    set[0x30] = 1;  // m_bWarpingInToCar
    setInProcess(set, me);
    setInDtor(set);  // not freed: on the stack (its reference to the car goes)
    g_wheelAskMs = 0;
    LOGI("Our mission drives our player: at the wheel of %04X now", netId);
}

// A knife from behind (the PC's Damage.cpp, #125): each game began its own stealth kill and they did not agree. The
// attacker's game decides: another player's copy never begins one here (its pad's fire button goes through this
// game's CTaskSimplePlayerOnFoot::ProcessPlayerWeapon, which asks CPedIntelligence::TestForStealthKill through the
// import table), a player is no victim without friendly fire, and our player's kill of a copy goes to the victim's game
// (G_STEALTH), whose player gets the victim's part. A person of another game is knifed the same way (the PC's 29.11,
// "Madd Dogg's Rhymes": a partner's knife from behind killed none of the host's guards): here only its copy got the
// victim's part, and the owner's game heard nothing. Its game gives the person that part (the kStealthPed form).
constexpr uint8_t kStealthPed = 0xFE;  // G_STEALTH's victim: a person, u8 its owner and u16 its net id follow
bool (*o_stealthTest)(void*, void*, bool) = nullptr;
uint8_t g_stealthVictim = 0xFF;  // our player began a kill of that player's copy: sent once its task is there
uint8_t g_stealthOwner = 0xFF;   // or of the copy of that game's person g_stealthPed
uint16_t g_stealthPed = 0;
uint64_t g_stealthSinceMs = 0;
bool H_stealthTest(void* intel, void* target, bool full) {
    void* self = intel ? Field<void*>(intel, 0x00) : nullptr;  // CPedIntelligence::m_pPed
    void* me = FindPlayerPed(-1);
    if (net::Net().Online() && target) {
        if (self && self != me && CopyOf(self) >= 0) return false;
        if (!net::Net().FriendlyFire() && (Field<uint32_t>(target, kPedType) <= 1 || CopyOf(target) >= 0)) return false;
    }
    bool ok = o_stealthTest(intel, target, full);
    // the full test comes with the attack just pressed and the target in place: the caller begins the kill at once
    if (ok && full && net::Net().Online() && self == me && target != me) {
        if (int id = CopyOf(target); id >= 0) {
            g_stealthVictim = (uint8_t)id, g_stealthSinceMs = NowMs();
        } else if (uint16_t net = peds::NetIdOf(target); net && !peds::OwnedByUs(net)) {
            if (int owner = peds::OwnerOf(net); owner >= 0) g_stealthOwner = (uint8_t)owner, g_stealthPed = net, g_stealthSinceMs = NowMs();
        }
    }
    return ok;
}

void SendStealth(void* me) {
    if (g_stealthVictim == 0xFF && g_stealthOwner == 0xFF) return;
    void* task = ActiveTask(me, TASK_SIMPLE_STEALTH_KILL);
    void* target = task ? Field<void*>(task, kStealthTarget) : nullptr;
    int h = g_stealthVictim != 0xFF ? HandleOf(g_stealthVictim) : -1;
    void* copy = h >= 0 ? GetPed(h) : nullptr;
    if (target && copy && target == copy) {  // the kill of that copy began
        Writer w(proto::G_STEALTH);
        w.U8(g_stealthVictim);
        w.U8((uint8_t)Field<int32_t>(task, kStealthGroup));
        net::Net().Send(proto::CH_RELIABLE, w);
        LOGI("Our player knifed player %d from behind: its game plays its part", g_stealthVictim);
    } else if (target && g_stealthOwner != 0xFF && peds::NetIdOf(target) == g_stealthPed && peds::OwnerOf(g_stealthPed) == g_stealthOwner) {
        Writer w(proto::G_STEALTH);
        w.U8(kStealthPed);
        w.U8((uint8_t)Field<int32_t>(task, kStealthGroup));
        w.U8(g_stealthOwner);
        w.U16(g_stealthPed);
        net::Net().Send(proto::CH_RELIABLE, w);
        LOGI("Our player knifed ped %04X of player %d from behind: its game plays the ped's part", g_stealthPed, g_stealthOwner);
    } else if (NowMs() - g_stealthSinceMs < 500) {
        return;  // the task comes in this frame's processing
    }
    g_stealthVictim = g_stealthOwner = 0xFF;
}

void SendOurs() {
    void* me = FindPlayerPed(-1);
    if (!me) return;
    uint64_t now = NowMs();
    SendLook(me, now);
    SendMarkColour(now);
    SendStats(now);
    ReportDeath(me);
    ReportCarTasks(me);
    TakeWheelForScript(me);
    SendStealth(me);
    // a train is not networked: on foot with F_IN_TRAIN, the other game seats our copy in its own train (RideTrain)
    void* car = InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    bool train = car && Field<int32_t>(car, 0x738) == 6;  // CVehicle's subclass: 6 a train
    if (car && !train) {
        copyped::TakeFireHeard(), copyped::TakeMeleeHeard();  // a ride's are not our first step's out of it
        return SendInCar(me, car, now);
    }
    if (now - g_lastSend < 33) return;  // ~30 per second, as the PC
    g_lastSend = now;
    WireOnFoot st;
    st.time = (uint32_t)now;
    CVector p = PedPos(me), v = Field<CVector>(me, kMoveSpeed);
    st.pos = {p.x, p.y, p.z};
    st.vel = {v.x * 50.0f, v.y * 50.0f, v.z * 50.0f};
    st.rotation = Field<float>(me, kRotation);
    st.aimRotation = Field<float>(me, kAimRotation);
    float health = Field<float>(me, kHealth);
    st.health = HealthByte(health);
    st.armour = HealthByte(Field<float>(me, kArmour));
    int slot = Field<int8_t>(me, kWeaponSlot);
    if (slot >= 0 && slot < 13) {
        int type = Field<int32_t>(me, kWeapons + slot * kWeaponSize);
        st.weapon = type >= 0 && type <= 255 ? (uint8_t)type : 0;
        st.ammo = (uint16_t)std::clamp(Field<int32_t>(me, kWeapons + slot * kWeaponSize + kWeaponAmmo), 0, 65535);
    }
    bool inAir = Field<uint8_t>(me, kFlags1) & 2, ducking = Field<uint8_t>(me, kFlags3) & 4;
    st.area = game::PlayerArea(me);
    st.moveState = (uint8_t)Field<int32_t>(me, kMoveState);
    st.wanted = WantedLevel();
    // The touch controls fill no pad state the PC could replay: F_TASK_WALK has the receiver make the stick from the
    // speed and the heading, as for a player a door's walk-in moves (Players::ApplyRemote of the PC)
    static auto jetpackTask = game::Fn<void* (*)(void*)>("_ZNK16CPedIntelligence14GetTaskJetPackEv");
    static auto swimTask = game::Fn<void* (*)(const void*)>("_ZNK16CPedIntelligence11GetTaskSwimEv");
    static auto* doorState = (const int32_t*)game::Addr("_ZN17CEntryExitManager17ms_exitEnterStateE");
    void* intel = Field<void*>(me, kIntelligence);
    st.flags = WireOnFoot::F_TASK_WALK | (ducking ? WireOnFoot::F_DUCKING : 0) | (inAir ? WireOnFoot::F_IN_AIR : 0) |
               (health <= 0.0f ? WireOnFoot::F_DEAD : 0) | (train ? WireOnFoot::F_IN_TRAIN : 0) |
               (intel && jetpackTask && jetpackTask(intel) ? WireOnFoot::F_JETPACK : 0) |
               // the others put theirs by us at the surface (UpToSurface): ours swims (CPedIntelligence::GetTaskSwim)
               (intel && swimTask && swimTask(intel) ? WireOnFoot::F_SWIMMING : 0) |
               (Field<int32_t>(me, 0x91C) == 330 ? WireOnFoot::F_PHONE : 0);  // CPed::m_nWeaponModelId: the phone of a call
    st.flags2 = doorState && *doorState != 0 ? 1 : 0;  // F2_DOOR: through an entrance (CEntryExitManager::ms_exitEnterState)
    if (st.moveState == 7) st.pad.buttons |= proto::WirePad::B_CROSS;  // sprint
    st.pad.buttons |= Buttons(me);
    // Our crouch as a press of the crouch key (B_SHOCKL), on each change of it: the PC toggles its copy's crouch on that
    // press, and the touch button fills no pad, so it only put the difference right after 0.4 s: our copy there crouched
    // and stood up late (08.12). Held two states (one lost on the way is no lost press), released one before the next.
    // A change while off foot (in a car, where the key is the horn) is taken as it is, not pressed.
    {
        static bool sentDuck = false;
        static int held = 0, gap = 0, owed = 0;
        static uint64_t lastMs = 0;
        uint64_t now = NowMs();
        if (now - lastMs > 500) sentDuck = ducking, held = gap = owed = 0;  // back on foot: nothing to press
        lastMs = now;
        if (ducking != sentDuck) sentDuck = ducking, owed = std::min(owed + 1, 3);
        if (!held && !gap && owed) --owed, held = 2;
        if (held) {
            st.pad.buttons |= proto::WirePad::B_SHOCKL;
            if (!--held) gap = 1;
        } else if (gap) {
            --gap;
        }
    }
    if (GameStands()) st.vel = {}, st.pad.buttons = 0;  // no walk and no button from under the game's menu
    st.cam.front = {-std::sin(st.rotation), std::cos(st.rotation), 0.0f};
    st.cam.sourceOffset = {std::sin(st.rotation) * 3.0f, -std::cos(st.rotation) * 3.0f, 1.0f};
    // Under the water (the swim task's state 4) a PC's copy of us steers by this camera, as its mouse steers its own
    // player there: it turns to the front's heading and tilts to its rise (the PC's CTaskSimpleSwim::ProcessControlInput).
    // Along our way then: level, it swam level while it was pulled down after us.
    if (void* swim = intel && swimTask ? swimTask(intel) : nullptr; swim && Field<int16_t>(swim, 0x12) == 4)
        if (float speed = std::sqrt(st.vel.x * st.vel.x + st.vel.y * st.vel.y + st.vel.z * st.vel.z); speed > 0.5f)
            st.cam.front = {st.vel.x / speed, st.vel.y / speed, st.vel.z / speed};
    st.cam.orientation = StickOrientation(st.rotation, st.vel.x, st.vel.y);  // the PC's stick for our copy (WalkStick.h)
    FillAim(me, st);
    Writer w(proto::G_PLAYER_ONFOOT);
    st.Write(w);
    net::Net().Send(proto::CH_STATE, w);
    {
        std::lock_guard<std::mutex> lock(g_keepMutex);
        g_keepState = st;
        g_keepState.vel = {};  // standing while the game stands
        g_keepValid = true;
    }
    g_lastStateMs = now;
}

bool Spawn(uint8_t id, Copy& c) {
    const Vec3& p = c.st.pos;
    c.player = false;
    if (copyped::Enabled()) {
        // CJ of the second player slot, moved by its owner's pad as on the PC
        if (!copyped::Make(id, p.x, p.y, p.z, &c.handle)) return false;  // asked again next frame
        c.player = true;
    } else {
        if (!game::ModelReady(kCopyModel)) return false;  // asked again next frame (not REQUEST_MODEL: Streaming.h)
        if (!game::PoolRoom("_ZN6CPools11ms_pPedPoolE", 8)) return false;  // CREATE_CHAR of a full pool: no ped for its constructor
        if (g_decisions < 0) Cmd(0x060A).I(0).Out(&g_decisions).Run();  // LOAD_CHAR_DECISION_MAKER m_empty: no fleeing
        Cmd(0x009A).I(4).I(kCopyModel).F(p.x).F(p.y).F(p.z - 1.0f).Out(&c.handle).Run();  // CREATE_CHAR, a civilian
        if (c.handle < 0 || !GetPed(c.handle)) {
            c.handle = -1;
            return false;
        }
        Cmd(0x02AB).I(c.handle).I(1).I(1).I(1).I(1).I(1).Run();  // SET_CHAR_PROOFS: its damage is its owner's business
    }
    c.lockable = -1;  // SET_CHAR_NEVER_TARGETTED by the host's friendly fire (Apply)
    if (!c.player && g_decisions >= 0) Cmd(0x060B).I(c.handle).I(g_decisions).Run();  // SET_CHAR_DECISION_MAKER
    if (Cfg().partnerBlip) Cmd(0x0187).I(c.handle).Out(&c.blip).Run();  // ADD_BLIP_FOR_CHAR
    if (c.blip >= 0) {  // as the PC's: a friend's blip, radar only (no cone over the head)
        Cmd(0x07E0).I(c.blip).I(1).Run();  // SET_BLIP_AS_FRIENDLY
        Cmd(0x0168).I(c.blip).I(2).Run();  // CHANGE_BLIP_SCALE
        Cmd(0x018B).I(c.blip).I(Arrows() ? 0 : 2).Run();  // CHANGE_BLIP_DISPLAY: radar only, or our arrow alone
    }
    ColourBlip(id, c.blip);
    Cmd(0x0173).I(c.handle).F(c.st.rotation * 57.29578f).Run();  // SET_CHAR_HEADING
    LOGI("Copy of player %d (%s) made%s", id, net::Net().PeerName(id).c_str(), c.player ? " as a player" : "");
    return true;
}

// The copy in its car's seat: warped in (the PC warps a copy too when no enter task came first). False when the car is
// not here yet: the copy then waits unseen where its car is.
bool SitInCar(Copy& c, void* ped) {
    void* car = vehicles::VehicleOf(c.vehNetId);
    int carHandle = vehicles::HandleOf(c.vehNetId);
    if (!car || carHandle < 0) return false;
    void* seatNow = c.mode == Mode::Driver ? Field<void*>(car, kCarDriver)
                                           : Field<void*>(car, kCarPassengers + std::clamp<int>(c.seat, 0, 7) * 8);
    Cmd(0x0337).I(c.handle).I(1).Run();  // SET_CHAR_VISIBLE
    if (seatNow == ped || NowMs() - c.warpMs < 500) return true;
    // getting out: its owner's states say "in the car" until it stands outside, and the copy, out first, was put back
    if (NowMs() - c.exitTaskMs < kEnterGraceMs) return true;
    // its own walk to the door and in gets its time; not once the car has gone on (its owner sat down and drove off)
    if (NowMs() - c.enterTaskMs < kEnterGraceMs && EnteringCar(ped)) {
        if (!CarGoneOn(car, ped)) return true;
        Cmd(0x0792).I(c.handle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY: its walk to the door ends here
    }
    if (seatNow) return true;  // someone sits there here (our player): the copy waits
    if (c.mode == Mode::Driver) Cmd(0x036A).I(c.handle).I(carHandle).Run();  // WARP_CHAR_INTO_CAR
    else Cmd(0x0430).I(c.handle).I(carHandle).I(c.seat).Run();              // WARP_CHAR_INTO_CAR_AS_PASSENGER
    c.warpMs = NowMs();
    return true;
}

// A player aboard with no seat of the game's sits on one of the model's (the PC's HoldSeat): the seat's pose laid over
// all it plays at full weight, CAR_sitp on a car-like seat, SEAT_idle on a bench, its standing gunner's pose under it.
// Partial, not secondary; kept each frame. The mobile association: blend amount 0x30, delta 0x34, flags 0x46 (looped 2,
// auto-remove 4, partial 0x10, secondary 0x1000, the PC's).
void HoldSeat(void* ped, uint8_t pose) {
    static auto key = game::Fn<uint32_t (*)(const char*)>("_ZN7CKeyGen15GetUppercaseKeyEPKc");
    static auto getAnim = game::Fn<void* (*)(uint32_t, const void*)>("_ZN12CAnimManager12GetAnimationEjPK10CAnimBlock");
    static auto blend = game::Fn<void* (*)(void*, void*, int, float)>("_ZN12CAnimManager14BlendAnimationEP7RpClumpP19CAnimBlendHierarchyif");
    static auto first = game::Fn<void* (*)(void*)>("_Z35RpAnimBlendClumpGetFirstAssociationP7RpClump");
    static auto next = game::Fn<void* (*)(void*)>("_Z29RpAnimBlendGetNextAssociationP21CAnimBlendAssociation");
    static auto* blocks = (const uint8_t*)game::Addr("_ZN12CAnimManager14ms_aAnimBlocksE");  // [0]: ped.ifp
    constexpr uint16_t F_LOOPED = 0x2, F_AUTO_REMOVE = 0x4, F_PARTIAL = 0x10, F_SECONDARY = 0x1000;
    void* clump = ped && !InCar(ped) ? Field<void*>(ped, kClump) : nullptr;
    if (!clump || !key || !getAnim || !blend || !first || !next || !blocks) return;
    for (uint8_t kind = 1; kind <= 2; ++kind) {
        void* h = getAnim(key(kind == 1 ? "CAR_sitp" : "SEAT_idle"), blocks);
        if (!h) continue;
        void* a = nullptr;
        for (void* i = first(clump); i; i = next(i))
            if (Field<void*>(i, 0x28) == h && (Field<uint16_t>(i, 0x46) & (F_PARTIAL | F_SECONDARY)) == F_PARTIAL &&
                Field<float>(i, 0x34) >= 0.0f)
                a = i;
        if (kind != pose) {
            if (a) Field<float>(a, 0x34) = -4.0f, Field<uint16_t>(a, 0x46) |= F_AUTO_REMOVE;  // fades out, then goes
            continue;
        }
        if (!a) a = blend(clump, h, F_LOOPED | F_PARTIAL, 4.0f);
        if (a && Field<float>(a, kAssocBlend) >= 1.0f) Field<float>(a, kAssocBlend) = 1.0f, Field<float>(a, 0x34) = 0.0f;
    }
}

// The copy walks to the car's door and in by the game's task (the PC's StartEnter); its owner's seat, or any free one
void StartEnter(Copy& c, int carHandle, int8_t seat) {
    if (carHandle < 0) return;
    c.enterTaskMs = NowMs();
    if (seat < 0) {
        Cmd(0x05CB).I(c.handle).I(carHandle).I(10000).Run();  // TASK_ENTER_CAR_AS_DRIVER
    } else {
        int s = seat < MaxPassengers(carHandle) ? seat : -1;
        Cmd(0x05CA).I(c.handle).I(carHandle).I(10000).I(s).Run();  // TASK_ENTER_CAR_AS_PASSENGER
    }
}

// The weapon in its owner's hands, its model loaded first (GIVE_WEAPON_TO_CHAR shows nothing without it). The copy hurts
// nobody with it: its decision maker is empty and its owner's game decides the damage.
void HoldWeapon(Copy& c) {
    static auto weaponInfo = game::Fn<void* (*)(int, int8_t)>("_ZN11CWeaponInfo13GetWeaponInfoE11eWeaponTypea");
    int w = c.st.weapon;
    if (w == c.weapon || !weaponInfo) return;
    if (w <= 0 || w > 46) {
        Cmd(0x048F).I(c.handle).Run();  // REMOVE_ALL_CHAR_WEAPONS: fists
        c.weapon = w;
        return;
    }
    void* info = weaponInfo(w, 1);
    if (!info) return;
    for (int model : {Field<int32_t>(info, 0x0C), Field<int32_t>(info, 0x10)})  // CWeaponInfo::m_nModelId, m_nModelId2
        if (model > 0 && !game::ModelReady(model)) return;                     // next frame
    Cmd(0x01B2).I(c.handle).I(w).I(9999).Run();  // GIVE_WEAPON_TO_CHAR
    Cmd(0x01B9).I(c.handle).I(w).Run();          // SET_CURRENT_CHAR_WEAPON
    // Tied on to a vehicle (aboard a boat, in a pickup's bed) the command's choice is never taken: CPlayerPed::
    // ProcessWeaponSwitch returns at m_pAttachedTo (REA 0x5B7C38). Its owner's new gun on the deck stays out of its hands
    // (the PC's, 08.12): in hand at once.
    static auto setWeapon = game::Fn<void (*)(void*, int)>("_ZN4CPed16SetCurrentWeaponE11eWeaponType");
    if (void* ped = GetPed ? GetPed(c.handle) : nullptr; ped && setWeapon && Field<void*>(ped, kAttachedTo) && !InCar(ped))
        setWeapon(ped, w);
    c.weapon = w;
}

// A drive-by as its owner's. The PC's passenger aims out of the window by holding its look button (sent as R1, the
// PC's FillCommon), its driver looks left or right (L2, R2) with a Micro SMG or a Tec-9 (the MP5 too, as its game
// allows); both fire with their fire button. The in-car states' pad, camera and gun were not kept here, and the copy
// sat still while its shots were seen (24.11). It leans out along its owner's camera by the game's gang drive-by task,
// as a person's copy does (peds::HoldDriveBy); its shots hurt nothing here, as on foot.
void DriveByAsOwner(Copy& c, void* ped) {
    using proto::WirePad;
    const WireOnFoot& st = c.st;
    uint16_t b = st.pad.buttons;
    int w = st.weapon;
    bool aiming = c.mode == Mode::Driver ? (b & (WirePad::B_LS2 | WirePad::B_RS2)) && (w == 28 || w == 29 || w == 32)
                                         : (b & WirePad::B_RS1) && w >= 22 && w <= 38;
    // 20 m along the line: the task leans out only for a point in its gun's range (CTaskSimpleGangDriveBy::ManageAnim
    // waits for m_bInWeaponRange), and a driver's Micro SMG did not reach one 40 m off
    const Vec3 &p = st.pos, &o = st.cam.sourceOffset, &f = st.cam.front;
    peds::HoldDriveBy(ped, c.handle, w, aiming, b & WirePad::B_CIRCLE, -1, p.x + o.x + f.x * 20.0f,
                      p.y + o.y + f.y * 20.0f, p.z + o.z + f.z * 20.0f, c.gunTarget, c.gunTaskMs);
}

// A copy that is a player: its owner's stick turned from its camera to ours (the game walks a player to atan2(-x, -y) of
// its stick less its camera's orientation, the PC's ApplyRemote), its buttons, its place pulled towards its owner's

// Both dancing on one club spot (BAR_AMBIENCE starts DANCE at its marker, each game at the same place: a contest brings
// the second player there): the other one dances a step to our right instead of inside us, where it was hidden (the
// PC's 27.10). Each game sees the other at its right hand.
bool WeDance() {
    static uint64_t checkedMs = 0;
    static bool dancing = false;
    static auto* active = (void* const*)game::Addr("_ZN11CTheScripts14pActiveScriptsE");
    if (NowMs() - checkedMs < 250) return dancing;
    checkedMs = NowMs();
    dancing = false;
    for (void* s = active ? *active : nullptr; s && !dancing; s = Field<void*>(s, 0x00))  // CRunningScript: next 0, name 0x10
        dancing = !strncasecmp((const char*)s + 0x10, "dance", 8);
    return dancing;
}
CVector DanceSide(const WireOnFoot& st) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || InCar(me) || st.area != game::PlayerArea(me) || !WeDance()) return {};
    CVector p = PedPos(me);
    float dx = st.pos.x - p.x, dy = st.pos.y - p.y;
    if (dx * dx + dy * dy > 1.0f || std::fabs(st.pos.z - p.z) > 1.5f) return {};
    float h = Field<float>(me, kRotation);
    return CVector{std::cos(h) * 1.2f, std::sin(h) * 1.2f, 0.0f};
}

void DrivePlayer(Copy& c, void* ped, bool entering) {
    const WireOnFoot& st = c.st;
    copyped::Input in;
    // its sprint as long as its owner's, whatever its own sprint energy (CPlayerData 0x24; SprintKeep.h). On its feet:
    // in the water and with a jetpack the button is another thing
    if (void* data = Field<void*>(ped, kPlayerData)) {
        static auto swims = game::Fn<void* (*)(const void*)>("_ZNK16CPedIntelligence11GetTaskSwimEv");
        void* mind = Field<void*>(ped, kIntelligence);
        bool feet = !(st.flags & WireOnFoot::F_JETPACK) && !(mind && swims && swims(mind));
        sprint::Follow(c.sprintKeep, Field<float>(data, 0x24), feet ? st.moveState : 0, Field<int32_t>(ped, kMoveState),
                       feet && (st.pad.buttons & proto::WirePad::B_CROSS), NowMs());
    }
    // Not while it walks to a car's door by its own enter task: a stick broke that walk off (the PC's 27.10), and a pull
    // to its owner's place fought the door's animation
    if (entering) {
        copyped::Drive(ped, in);
        return;
    }
    float stick = 0.0f, heading = st.rotation;
    if (st.flags & WireOnFoot::F_TASK_WALK) {
        // no pad walks its owner (a phone, a door's walk-in): the stick that walks it as fast, where it heads
        float speed = std::hypot(st.vel.x, st.vel.y);
        stick = speed > 2.6f ? 120.0f : speed > 0.3f ? 60.0f : 0.0f;
    } else {
        stick = std::min(128.0f, std::hypot((float)st.pad.lx, (float)st.pad.ly));
        if (stick > 0.0f) heading = std::atan2(-(float)st.pad.lx, -(float)st.pad.ly) - st.cam.orientation;
        // The PC's walk key: its game holds the move ratio at 1 while the key is down (the pad's m_bPedWalk; the same test
        // is in this build's CTaskSimplePlayerOnFoot::PlayerControlZelda, the stick over 60). The copy's pad has no such
        // key: its stick is held at a walk's. It ran where its owner crept (27.11, "Home Invasion").
        if (st.pad.buttons & proto::WirePad::B_WALK) stick = std::min(stick, 60.0f);
    }
    float a = heading + copyped::CameraOrientation();
    in.lx = (int16_t)(-std::sin(a) * stick);
    in.ly = (int16_t)(-std::cos(a) * stick);
    // With a two-handed gun up and not crouched the player code reads the stick on the copy's own axes, not by the
    // camera: CTaskSimplePlayerOnFoot::ProcessPed goes to PlayerControlZeldaWeapon for a use-gun task whose weapon does
    // not aim with the arm (the task's weapon info at 0x48, its flags at 0x18, bit 1), and that hands the stick to
    // CTaskSimpleUseGun::ControlGunMove as it is, x to its right and -y ahead (REA 0x68B220; the PC's game does the
    // same). The stick turned to our camera above made a PC's player who fired a rifle from the hip on the run step
    // any way but its own here. It gets its owner's stick as it is; a phone's owner has none, and its steps go along its
    // velocity from its heading (WalkStick.h). It faces as its owner does there (below).
    static auto useGun = game::Fn<void* (*)(const void*)>("_ZNK16CPedIntelligence13GetTaskUseGunEv");
    void* intel = Field<void*>(ped, kIntelligence);
    void* gunTask = intel && useGun ? useGun(intel) : nullptr;
    void* gunInfo = gunTask ? Field<void*>(gunTask, 0x48) : nullptr;
    bool ownAxes = gunInfo && !(Field<uint8_t>(gunInfo, 0x18) & 2) && !(Field<uint8_t>(ped, kFlags3) & 4);
    float ownX = st.pad.lx, ownY = st.pad.ly;  // its owner's stick on its own axes
    if (st.flags & WireOnFoot::F_TASK_WALK) {
        float own = st.rotation + StickOrientation(st.rotation, st.vel.x, st.vel.y);
        ownX = -std::sin(own) * stick, ownY = -std::cos(own) * stick;
    }
    if (ownAxes) in.lx = (int16_t)ownX, in.ly = (int16_t)ownY;
    // Its steps with that gun up. PlayerControlZeldaWeapon hands the stick to the gun task as its move command
    // (CTaskSimpleUseGun::ControlGunMove, REA 0x616B80: m_MoveCmd at 0x1C and 0x20, m_HasMoveControl at 0x12), eased by
    // 0.07 of the time step a call, and the task forgets a command under 0.1 after each of its steps (SetMoveAnim): at
    // 60 frames a second the command never gets past that, and the copy slid, pulled after an owner who walked or
    // stepped aside with its gun up. Set whole before the game's call, which then finds nothing left to ease (as a
    // person's copy has it, Peds' ApplyMirror): the task steps it ahead, back and aside by its own animations. A
    // first-person weapon (the flags' bit 2: a sniper rifle, a rocket launcher, the camera) too: this build's
    // PlayerControlZeldaWeapon hands such a gun task no stick at all (REA 0x68B220), while the PC's reads it in the scope
    // (Using1stPersonWeaponMode, gta-reversed), and the PC's player walked there while its copy here slid in the aim's
    // pose (video 08.12). The steps are the default group's gun-move animations whatever the weapon (SetMoveAnim, REA
    // 0x6165D0: no test of bit 2), and the game's own call only eases the command set here, as for the others.
    if (ownAxes) {
        float x = ownX / 128.0f, y = ownY / 128.0f, len = std::hypot(x, y);
        // A phone's owner has no stick, and the one made from its speed is a walk's 60: the task plays its steps as fast
        // as the command is long (SetMoveAnim: the gun's move speed times it), so at 0.47 the feet went at half the pace
        // the copy was pulled along at. A phone steps with its gun up as hard as it goes: whole steps.
        bool made = (st.flags & WireOnFoot::F_TASK_WALK) && len > 0.1f;
        if (len > 1.0f || made) x /= len, y /= len, len = 1.0f;
        if (made) in.lx = (int16_t)(x * 127.0f), in.ly = (int16_t)(y * 127.0f);  // the game's own call eases to the same
        Field<float>(gunTask, 0x1C) = x, Field<float>(gunTask, 0x20) = y;
        Field<uint8_t>(gunTask, 0x12) = len > 0.1f;
    }
    // In the water the touch controls steer a player as a boat: the stick's push to a side turns it, its push ahead
    // swims (CTaskSimpleSwim::ProcessControlInput of this build, REA 0x68C910, with no HID of a keyboard: the PC's mouse
    // steers by its camera there, and a second player's stick by ours only in a split-screen game). The stick turned to
    // our camera turned the copy round and round while it was pulled after its owner. It swims ahead as hard as its
    // owner pushes and faces as its owner does (below); under the water (the swim task's state at 0x12: 3, 4) the same
    // stick tilts it, and it is pulled level after its owner.
    static auto swimTask = game::Fn<void* (*)(const void*)>("_ZNK16CPedIntelligence11GetTaskSwimEv");
    void* swim = intel && swimTask ? swimTask(intel) : nullptr;
    if (swim) {
        bool under = Field<int16_t>(swim, 0x12) >= 3;
        float ahead = (st.flags & WireOnFoot::F_TASK_WALK) ? stick : (float)std::max(0, -(int)st.pad.ly);
        in.lx = 0, in.ly = under ? 0 : (int16_t)-ahead;
    }
    // With a jetpack this build's touch controls turn the player by the stick's push to a side and tilt it by the push
    // ahead (CTaskSimpleJetPack::ProcessControlInput, REA 0x680C1C): the stick of a walk, turned to our camera, spun the
    // copy round. It tilts as its owner pushes ahead and faces as its owner does (below); its thrust is its owner's sprint
    // and jump buttons (copyped's H_accelerate, H_brake).
    bool jetpack = (st.flags & WireOnFoot::F_JETPACK) != 0;
    if (jetpack) in.lx = 0, in.ly = (st.flags & WireOnFoot::F_TASK_WALK) ? (int16_t)-stick : st.pad.ly;
    // its enter key only with its target button, the other blow of a fight (copyped's H_meleeDown, as the PC keeps it);
    // into cars its states seat it (SitInCar)
    in.buttons = st.pad.buttons & (uint16_t)~copyped::kBlock;
    if (!(in.buttons & proto::WirePad::B_RS1)) in.buttons &= ~proto::WirePad::B_TRIANGLE;
    // Its crouch by its owner's state, not by its key: this build's player code crouches on the key's press on the run,
    // the PC's does not, and the copy of a PC player pressing it on the run crouched here (08.12). The key is "pressed"
    // while the state and the copy differ: the game's own toggle at once, its own animation; one the game refuses the
    // duck task puts right after 0.4 s (OnFootFlags). On foot only: in a car the same key is the horn.
    in.buttons &= (uint16_t)~proto::WirePad::B_SHOCKL;
    if (!InCar(ped) && ((st.flags & WireOnFoot::F_DUCKING) != 0) != ((Field<uint8_t>(ped, kFlags3) & 4) != 0))
        in.buttons |= proto::WirePad::B_SHOCKL;
    // Its jump key with its target button and no gun in its hands is a fight's block in its game (the PC's
    // CTaskSimplePlayerOnFoot::ProcessPlayerWeapon: command 2), not a jump: the copy jumped where its owner blocked.
    if ((in.buttons & proto::WirePad::B_RS1) && (in.buttons & proto::WirePad::B_SQUARE) && st.weapon <= 15 && !jetpack)
        in.buttons = (in.buttons & ~proto::WirePad::B_SQUARE) | copyped::kBlock;
    // Its owner's camera for the game's code that looks, aims and fires for it (copyped's H_process): an aim while it
    // holds its target button with the gun of its state in its hands (the pistols to the minigun, a spray can, an
    // extinguisher, a camera: the weapons the game's own aim takes), the game's free aim along that camera. Its shots hurt
    // nothing here (Peds' H_damageEvent, CopyPed's H_carDamage): its owner's game tells their damage. A front that is no
    // direction (the camera is another game's word) leaves ours.
    const Vec3& f = st.cam.front;
    float front = f.x * f.x + f.y * f.y + f.z * f.z;
    int w = st.weapon;
    bool gun = c.weapon == w && ((w >= 22 && w <= 38) || (w >= 41 && w <= 43));
    in.view = !(front > 0.25f && front < 2.25f) ? 0 : gun && (in.buttons & proto::WirePad::B_RS1) ? 2 : 1;
    in.cam = st.cam;
    copyped::Drive(ped, in);
    // its own physics move it; where it drifts from its owner's place it is pulled back, far off it is put there
    float age = std::min(0.25f, (float)(NowMs() - c.recvMs) / 1000.0f);
    CVector side = DanceSide(st);
    CVector target{st.pos.x + st.vel.x * age + side.x, st.pos.y + st.vel.y * age + side.y, st.pos.z + st.vel.z * age}, cur = PedPos(ped);
    float dx = target.x - cur.x, dy = target.y - cur.y, dz = target.z - cur.z, dist = std::hypot(dx, dy);
    // A climb puts the copy on its wall's handholds by itself, a moment before or after its owner: pulled to its owner's
    // last spot meanwhile, it was dragged back over the edge it had just climbed and fell (TASK_SIMPLE_CLIMB 254). Where
    // this game has no ground under it (one of the players indoors: the other's map is not loaded; or far away), its
    // physics drop it through the map and the pull held it there: put on its place, standing still. One sunk under its
    // ground (a standing ped is ~1 m above it) is put back on it. The PC's ApplyState.
    if (ActiveTask(ped, 254)) c.climbMs = NowMs();
    bool climbing = NowMs() - c.climbMs < 500 && dist < 2.0f && std::fabs(dz) < 2.5f;
    static auto findGroundZ = game::Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    bool found = false;
    float ground = findGroundZ ? findGroundZ(target.x, target.y, target.z + 1.0f, &found, nullptr) : 0.0f;
    void* me = FindPlayerPed(-1);
    CVector mine = me ? PedPos(me) : CVector{};
    bool groundless = !me || st.area != game::PlayerArea(me) || !found || std::hypot(target.x - mine.x, target.y - mine.y) > 150.0f;
    bool sunk = found && cur.z < ground + 0.3f && target.z > ground + 0.5f;
    static auto updateRw = game::Fn<void (*)(void*)>("_ZN7CEntity14UpdateRwMatrixEv");
    auto* m = Field<uint8_t*>(ped, kMatrix);
    static auto* timeStep = (const float*)game::Addr("_ZN6CTimer12ms_fTimeStepE");  // 1 at 50 frames a second
    if (climbing) {
        // left to its own climb and the half second after it
    } else if (dist > 5.0f || std::fabs(dz) > 5.0f || sunk) {
        Cmd(0x00A1).I(c.handle).F(target.x).F(target.y).F(target.z - 1.0f).Run();  // SET_CHAR_COORDINATES
        Field<CVector>(ped, kMoveSpeed) = CVector{st.vel.x / 50.0f, st.vel.y / 50.0f, st.vel.z / 50.0f};  // on at its pace
    } else if (groundless && m && updateRw) {
        *(CVector*)(m + 0x30) = target;
        updateRw(ped);
        Field<CVector>(ped, kMoveSpeed) = CVector{};
    } else if ((dist > 0.05f || std::fabs(dz) > 1.0f) && m && updateRw) {
        // a pull of about 12 a second whatever the frame rate (a fifth a frame pulled twice as hard at 60 frames as at
        // 30), and up or down only when that far off (the PC's ApplyState)
        float k = std::min(1.0f, (timeStep ? *timeStep : 1.0f) * 0.25f);
        auto& pos = *(CVector*)(m + 0x30);
        pos.x += dx * k, pos.y += dy * k;
        if (std::fabs(dz) > 1.0f) pos.z += dz * k;
        updateRw(ped);
        if (dz > 1.0f && Field<CVector>(ped, kMoveSpeed).z < 0.0f) Field<CVector>(ped, kMoveSpeed).z = 0.0f;  // no falling on
    }
    // standing or aiming it faces as its owner (aiming, the game turned it to where our camera looks): eased, quickly while
    // it aims (the PC's), not snapped round
    bool aiming = st.pad.buttons & proto::WirePad::B_RS1;
    if (stick < 10.0f || aiming || jetpack || ownAxes || swim) {
        float r = Field<float>(ped, kRotation);
        Field<float>(ped, kRotation) = Field<float>(ped, kAimRotation) = r + std::remainder(st.rotation - r, 6.2831853f) * (aiming ? 0.6f : 0.2f);
    }
}

// Its owner's body: CJ in its clothes, or a skin of the game's people or a special character. A skin of the packs or
// an own one comes by its key (its number is its owner's game's): ours of that key, else the game's ped of that name,
// else CJ in its owner's clothes (the PC's Progress.cpp).
void Dress(uint8_t id, Copy& c, void* ped) {
    auto it = g_looks.find(id);
    // its owner's fighting style every frame, as the PC's: the copy fought in the standard style whatever gym its owner
    // had been to (26.11)
    if (it != g_looks.end() && it->second.style)
        Field<uint8_t>(ped, kFightStyle) = it->second.style, Field<uint8_t>(ped, kFightMoves) = it->second.moves;
    if (!c.player || it == g_looks.end() || c.dressed == c.handle || InCar(ped)) return;
    const Look& l = it->second;
    int model = l.model;
    bool special = model >= 290 && model <= 299, own = false;
    if (!special && !l.special.empty()) {
        int m = skin::OwnModel(l.special);
        own = m > 0;
        model = own ? m : std::max(skin::StandardModel(l.special), 0);
    } else if (!(model >= 7 && model <= 288 && game::ModelType(model) == 7) && !(special && !l.special.empty())) {
        model = 0;
    }
    // an own skin is in memory or nowhere: never asked of the streaming
    special = special && model != 0;
    if (special) model = game::SpecialModelFor(l.special.c_str());  // a slot of its own (its owner's number may be ours)
    if (model < 0) return;  // asked for, or this game lacks it
    if (model && !own && !special && !game::ModelReady(model)) return;
    if (!copyped::SetModel(ped, model)) return;
    if (special) game::SpecialWorn(model);  // worn: its reference keeps it
    if (model == 0 && l.clothes.size() == 0x78) copyped::Dress(ped, l.clothes.data());
    c.dressed = c.handle;
    LOGI("Look of player %d put on its copy (model %d%s%s)", id, model, l.special.empty() ? "" : ", ", l.special.c_str());
}

// G_PLAYER_DEATH: i16 the default group's animation its player fell with
void HandleDeath(uint8_t from, Reader& r) {
    int16_t anim = r.I16();
    auto it = g_copies.find(from);
    if (!r.Ok() || it == g_copies.end() || !DefaultGroupHas(anim)) return;
    it->second.dieAnim = anim;
    it->second.dieMs = NowMs();
}

// G_PLAYER_ENTER_CAR: u16 car, i8 seat (-1 the wheel)
void HandleEnterCar(uint8_t from, Reader& r) {
    uint16_t netId = r.U16();
    int8_t seat = r.I8();
    auto it = g_copies.find(from);
    if (!r.Ok() || from == net::Net().MyId() || it == g_copies.end()) return;
    Copy& c = it->second;
    void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr;
    if (!ped || c.deadShown) return;
    void* car = vehicles::VehicleOf(netId);
    if (!car) {  // its model loads, or it is announced a moment later: the enter waits for it
        c.enterNetId = netId, c.enterSeat = seat, c.enterAskedMs = NowMs();
        return;
    }
    c.enterNetId = 0;
    if (!InCar(ped) && !CarGoneOn(car, ped, c.mode == Mode::OnFoot ? kOwnerWalksUpSpeed : 3.0f))
        StartEnter(c, vehicles::HandleOf(netId), seat);
}

// G_PLAYER_EXIT_CAR: u16 car
void HandleExitCar(uint8_t from, Reader& r) {
    uint16_t netId = r.U16();
    auto it = g_copies.find(from);
    if (!r.Ok() || from == net::Net().MyId() || it == g_copies.end()) return;
    Copy& c = it->second;
    void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr;
    void* car = vehicles::VehicleOf(netId);
    if (!ped || !car || !InCar(ped) || Field<void*>(ped, kPedVehicle) != car) return;
    c.exitTaskMs = NowMs();
    Cmd(0x05CD).I(c.handle).I(vehicles::HandleOf(netId)).Run();  // TASK_LEAVE_CAR
}

// G_TAKE_WHEEL: u16 car, u8 its driver. The other player's mission drives its player in the car we drive
// (TakeWheelForScript there): ours moves over to a free seat, or out at the driver's door when there is none.
void HandleTakeWheel(uint8_t from, Reader& r) {
    uint16_t netId = r.U16();
    uint8_t to = r.U8();
    if (!r.Ok() || to != net::Net().MyId() || from == net::Net().MyId()) return;
    static auto getPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    void* me = FindPlayerPed(-1);
    void* car = vehicles::VehicleOf(netId);
    int h = vehicles::HandleOf(netId);
    auto it = g_copies.find(from);
    if (!me || !car || !getPedRef || Field<void*>(car, kCarDriver) != me || it == g_copies.end() || !it->second.hasState ||
        it->second.mode != Mode::Passenger || it->second.vehNetId != netId)
        return;
    int seat = FreeSeat(car, h, netId);
    CVector p = PedPos(me);
    if (seat < 0)
        if (auto* m = Field<uint8_t*>(car, kMatrix)) {  // out at the driver's side: the car's right less 2 m
            const CVector& right = *(CVector*)m;
            p = {p.x - right.x * 2.0f, p.y - right.y * 2.0f, p.z - right.z * 2.0f};
        }
    int mine = getPedRef(me);
    Cmd(0x0362).I(mine).F(p.x).F(p.y).F(p.z + (seat >= 0 ? 1.0f : 0.0f)).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    if (seat >= 0) Cmd(0x0430).I(mine).I(h).I(seat).Run();                       // WARP_CHAR_INTO_CAR_AS_PASSENGER
    LOGI("Player %d's mission drives it in our car %04X: %s", from, netId, seat >= 0 ? "moved over" : "out, no free seat");
}

// G_STEALTH: u8 victim, u8 the knife's animation group. That player knifed ours from behind in its game: ours gets the
// victim's part as the game's event handler gives it (CEventHandler::ComputeDamageResponse: a CTaskSimpleStealthKill
// with no "keep alive", the attacker as its target), then KILL_KNIFE_PED_DIE and the knife's damage.
// The same for a person of ours that player knifed in its game (victim 0xFE, then u8 its owner and u16 its net id).
bool GiveVictimsPart(void* me, uint8_t from, int group) {
    static auto taskNew = game::Fn<void* (*)(size_t)>("_ZN5CTasknwEm");
    static auto stealthCtor = game::Fn<void (*)(void*, bool, void*, int)>("_ZN22CTaskSimpleStealthKillC2EbP4CPed12AssocGroupId");
    static auto setTask = game::Fn<void (*)(void*, void*, int, bool)>("_ZN12CTaskManager7SetTaskEP5CTaskib");
    static auto* running = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    static auto* groups = (uint8_t**)game::Addr("_ZN12CAnimManager19ms_aAnimAssocGroupsE");
    static auto* groupCount = (const int32_t*)game::Addr("_ZN12CAnimManager26ms_numAnimAssocDefinitionsE");
    auto it = g_copies.find(from);
    void* attacker = it != g_copies.end() && it->second.handle >= 0 ? GetPed(it->second.handle) : nullptr;
    void* intel = me ? Field<void*>(me, kIntelligence) : nullptr;
    // the knife's group must be one of ours and in memory: its animations play on our player
    bool groupOk = groups && *groups && groupCount && group >= 0 && group < *groupCount &&
                   Field<void*>(*groups + group * 0x20, 0x08);
    CVector a = attacker ? PedPos(attacker) : CVector{}, b = me ? PedPos(me) : CVector{};
    float d = std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
    // as the game's own test: on foot, alive, near; not in a cutscene, and not twice
    if (!attacker || !intel || !taskNew || !stealthCtor || !setTask || !groupOk || InCar(me) ||
        Field<float>(me, kHealth) < 1.0f || (running && *running) || ActiveTask(me, TASK_SIMPLE_STEALTH_KILL) || d > 4.0f)
        return false;
    void* task = taskNew(kStealthSize);
    if (!task) return false;
    stealthCtor(task, false, attacker, group);  // the victim's part
    setTask((uint8_t*)intel + 8, task, 0, false);  // TASK_PRIMARY_PHYSICAL_RESPONSE
    return true;
}
void HandleStealth(uint8_t from, Reader& r) {
    uint8_t victim = r.U8();
    int group = r.U8();
    if (!r.Ok() || from == net::Net().MyId()) return;
    if (victim == kStealthPed) {
        uint8_t owner = r.U8();
        uint16_t netId = r.U16();
        if (!r.Ok() || owner != net::Net().MyId() || !peds::OwnedByUs(netId)) return;
        int h = peds::HandleOf(netId);
        if (GiveVictimsPart(h >= 0 ? GetPed(h) : nullptr, from, group)) LOGI("Player %d knifed our ped %04X from behind: its part of the kill", from, netId);
        else LOGI("Player %d knifed our ped %04X from behind in its game: not here (gone, dead, in a car, far or no knife)", from, netId);
        return;
    }
    if (victim != net::Net().MyId() || !net::Net().FriendlyFire()) return;
    if (GiveVictimsPart(FindPlayerPed(-1), from, group)) LOGI("Player %d knifed us from behind: our part of the kill", from);
    else LOGI("Player %d knifed us from behind in its game: not here (gone, dead, in a car, far or no knife)", from);
}

// G_PLAYER_STATS: the owner's stats block, put in while its copy is processed (CopyPed)
void HandleStats(uint8_t from, Reader& r) {
    std::vector<uint8_t> stats = r.Bytes(copyped::kStatsBlockSize);
    if (!r.Ok() || stats.size() != copyped::kStatsBlockSize || from == net::Net().MyId()) return;
    copyped::SetStats(from, stats.data());
}

void HandleMarkColour(uint8_t from, Reader& r) {
    std::string colour = r.Str(16);
    if (!r.Ok() || from == net::Net().MyId()) return;
    if (g_marks[from] == colour) return;
    g_marks[from] = colour;
    if (auto it = g_copies.find(from); it != g_copies.end()) {
        if (BlipColour(colour) >= 0) ColourBlip(from, it->second.blip);
        else if (it->second.blip >= 0) Cmd(0x07E0).I(it->second.blip).I(1).Run();  // SET_BLIP_AS_FRIENDLY: the allies' blue
    }
}

void HandleLook(uint8_t from, Reader& r) {
    std::vector<uint8_t> clothes = r.Bytes(0x78);
    uint16_t model = r.U16();
    std::string special = r.Str(64);  // a special character's name, or an own skin's (not a model of this game)
    uint8_t style = r.U8(), moves = r.U8();  // fighting style and moves
    if (!r.Ok() || clothes.size() != 0x78 || from == net::Net().MyId()) return;
    // the pieces this game lacks off (another player's clothes mod), a body it lacks not put on: the game's builder
    // crashed on them (game::clothes)
    if (game::clothes::TakeOffUnknown((uint32_t*)clothes.data()) < 0) return;
    Look& l = g_looks[from];
    // CTaskSimpleFight::m_aComboData holds 13 styles from 4 (1768 bytes): one past them reads beyond it
    if (style >= 4 && style <= 16) l.style = style, l.moves = moves;
    if (l.clothes == clothes && l.model == model && l.special == special) return;
    l.clothes = std::move(clothes), l.model = model, l.special = special;
    if (auto it = g_copies.find(from); it != g_copies.end()) it->second.dressed = -1;  // put on again
}

// The copy in a script person's place (the PC's FollowAvatar): its position, heading and the animation it plays
// (anim::Main) at its time. False: no such person now, or the copy sits in a vehicle (its own sync goes on).
bool FollowAvatar(Copy& c, void* ped) {
    void* av = GetPed(c.avatar);
    if (!av || InCar(ped)) return false;
    float heading = 0.0f;
    Cmd(0x0172).I(c.avatar).Out(&heading).Run();  // GET_CHAR_HEADING
    Cmd(0x0173).I(c.handle).F(heading).Run();     // SET_CHAR_HEADING: the angle and the matrix together (frozen, it struck across)
    if (auto* m = Field<uint8_t*>(ped, kMatrix)) *(CVector*)(m + 0x30) = PedPos(av);
    Field<CVector>(ped, kMoveSpeed) = CVector{};
    void* best = game::anim::Main(Field<void*>(av, kClump));
    void* clump = Field<void*>(ped, kClump);
    if (!best || !clump) return true;
    void* h = game::anim::Hierarchy(best);
    void* mine = nullptr;
    for (void* a = game::anim::First(clump); a; a = game::anim::Next(a))
        if (game::anim::Hierarchy(a) == h && game::anim::Delta(a) >= 0.0f) mine = a;
    if (!mine) mine = game::anim::Blend(clump, h, game::anim::Flags(best), 8.0f);
    if (mine) {
        float speed = game::anim::Speed(best), off = std::fabs(game::anim::Time(mine) - game::anim::Time(best));
        game::anim::Speed(mine) = speed;
        // held by its script, which sets its time itself (the backswing at the pool table): exactly there
        if (off > (speed < 0.01f ? 0.001f : 0.1f)) game::anim::SetTime(mine, game::anim::Time(best));
    }
    c.avatarAnim = h;
    return true;
}

// A car through a door of its own (a mod garage moves it into CARMOD1-3, a stadium's events) changes its driver's and its
// area in the driver's game only: the copy (culled by area) vanished, and our player riding along saw the empty sky of an
// interior. The car takes its driver's area here, and so do we when we ride in it (the PC's ApplyState; SET_AREA_VISIBLE,
// SET_CHAR_AREA_VISIBLE).
void CarThroughItsDoor(uint8_t id, Copy& c, void* ped) {
    static auto* cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    void* v = InCar(ped) ? Field<void*>(ped, kPedVehicle) : nullptr;
    if (!v || Field<void*>(v, kCarDriver) != ped || Field<int8_t>(v, kArea) == c.st.area || (cutscene && *cutscene)) return;
    Field<int8_t>(v, kArea) = Field<int8_t>(ped, kArea) = c.st.area;
    void* me = FindPlayerPed(-1);
    if (me && InCar(me) && Field<void*>(me, kPedVehicle) == v && Field<int8_t>(me, kArea) != c.st.area && GetPedRefFn) {
        Cmd(0x04BB).I(c.st.area).Run();                     // SET_AREA_VISIBLE
        Cmd(0x0860).I(GetPedRefFn(me)).I(c.st.area).Run();  // SET_CHAR_AREA_VISIBLE
    }
    LOGI("Player %d's car went into area %d: here too", id, c.st.area);
}

// thrown off its bike in its game (on foot with no exit message) while our player rides behind it: ours falls too (the
// PC's; CVehicle's subclass 9 a bike, 10 a BMX). Its game tells our fall as it throws our copy there (G_KNOCK_OFF,
// HandleKnockOff): that word gets 0.4 s to come before our player gets off by itself, as with a game that sends none
// (one older than 28.11).
void OffItsBike(uint8_t id, Copy& c, void* ped) {
    void* rv = InCar(ped) ? Field<void*>(ped, kPedVehicle) : nullptr;
    int type = rv ? Field<int32_t>(rv, 0x738) : -1;
    void* me = FindPlayerPed(-1);
    if (!rv || (type != 9 && type != 10) || Field<void*>(rv, kCarDriver) != ped || !me || !InCar(me) ||
        Field<void*>(me, kPedVehicle) != rv || NowMs() - c.exitTaskMs < 1000 || !GetPedRefFn || !GetVehicleRefFn) {
        c.offBikeMs = 0;
        return;
    }
    if (!c.offBikeMs) c.offBikeMs = NowMs();
    if (NowMs() - c.offBikeMs <= 400) return;
    Cmd(0x0622).I(GetPedRefFn(me)).I(GetVehicleRefFn(rv)).Run();  // TASK_LEAVE_CAR_IMMEDIATELY
    c.exitTaskMs = NowMs(), c.offBikeMs = 0;
    LOGI("Player %d fell off the bike in its game: ours gets off too", id);
}

// Both riders of a bike come off by one event each (CBike::DamageKnockOffRider: CEventKnockOffBike with the bike's speed,
// the impact and the side it came from), and CEventKnockOffBike::CalcForcesAndAnims throws the rider it is handled for.
// The rider behind ours is another player's copy: thrown here by our physics, while in its own game our bike is a copy
// that runs into nothing, so its player only saw ours fall and stepped off, and its copy here got up and was carried over
// to it (26.11). The event's numbers go to that player, whose game throws its own player with the same event
// (HandleKnockOff). The event of this build (0x58 bytes, REA 0x4EA54C): move speed 0x10, impact velocity 0x1C, damage
// intensity 0x28, force 0x2C, the side 0x40, bit 0 of 0x41 its victim is the driver and bit 1 forced, type 0x42, the
// vehicle 0x48.
void (*o_knockForces)(void*, void*) = nullptr;
void H_knockForces(void* ev, void* ped) {
    void* veh = Field<void*>(ev, 0x48);
    int id = net::Net().Online() && ped ? CopyOf(ped) : -1;
    uint16_t netId = id >= 0 && veh && !(Field<uint8_t>(ev, 0x41) & 1) ? vehicles::KnownId(veh) : 0;
    if (netId && vehicles::OwnedByUs(netId)) {  // only off a vehicle this game runs, and not its driver: its own game's
        const CVector &move = Field<CVector>(ev, 0x10), &impact = Field<CVector>(ev, 0x1C);
        Writer w(proto::G_KNOCK_OFF);
        w.U8((uint8_t)id);
        w.U16(netId);
        w.Vec({move.x, move.y, move.z});
        w.Vec({impact.x, impact.y, impact.z});
        w.F32(Field<float>(ev, 0x28));
        w.F32(Field<float>(ev, 0x2C));
        w.U8(Field<uint8_t>(ev, 0x42));
        w.U8(Field<uint8_t>(ev, 0x40));
        net::Net().Send(proto::CH_RELIABLE, w);
        LOGI("Player %d's copy is thrown off our vehicle %04X (type %d, side %d): told to its game", id, netId,
             Field<uint8_t>(ev, 0x42), Field<uint8_t>(ev, 0x40));
    }
    o_knockForces(ev, ped);
}

// G_KNOCK_OFF: the game that runs the bike we ride behind threw our copy off it there. Our player comes off the same way
// here, by the game's own event with that game's numbers, forced (our player is "never knocked off" on a copy of another
// game's bike). Only on that player's vehicle, as its passenger; the numbers within what the game makes itself. The
// event is made on the stack (CEventGroup::Add takes a copy: the ped's group at its intelligence + 0xC8) and unmade.
void HandleKnockOff(uint8_t from, Reader& r) {
    static auto ctor = game::Fn<void (*)(void*, void*, const CVector*, const CVector*, float, float, int, int, int, void*, bool, bool)>(
        "_ZN18CEventKnockOffBikeC1EP8CVehicleRK7CVectorS4_ff11eWeaponTypeaiP4CPedbb");
    static auto dtor = game::Fn<void (*)(void*)>("_ZN18CEventKnockOffBikeD1Ev");
    static auto add = game::Fn<void* (*)(void*, void*, bool)>("_ZN11CEventGroup3AddER6CEventb");
    uint8_t to = r.U8();
    uint16_t netId = r.U16();
    Vec3 move = r.Vec(), impact = r.Vec();
    float intensity = r.F32(), force = r.F32();
    uint8_t type = r.U8(), side = r.U8();
    if (!r.Ok() || to != net::Net().MyId() || !ctor || !dtor || !add) return;
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    void* v = vehicles::VehicleOf(netId);
    void* intel = me ? Field<void*>(me, kIntelligence) : nullptr;
    auto sane = [](const Vec3& a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z) && std::fabs(a.x) + std::fabs(a.y) + std::fabs(a.z) < 15.0f; };
    bool known = type == 49 || type == 51 || type == 53 || type == 54 || type == 55;
    if (!me || !v || !intel || vehicles::OwnerOf(netId) != from || !InCar(me) || Field<void*>(me, kPedVehicle) != v ||
        Field<void*>(v, kCarDriver) == me || !sane(move) || !sane(impact) || !(intensity >= 0.0f && intensity < 1.0e6f) ||
        !(force >= 0.0f && force < 1.0e5f) || !known || side > 3)
        return;
    alignas(8) uint8_t ev[0x60] = {};
    CVector m{move.x, move.y, move.z}, i{impact.x, impact.y, impact.z};
    ctor(ev, v, &m, &i, intensity, force, type, side, 0, nullptr, false, true);
    add((uint8_t*)intel + 0xC8, ev, false);
    dtor(ev);
    if (auto it = g_copies.find(from); it != g_copies.end()) it->second.exitTaskMs = NowMs();  // no step-off on top of it
    LOGI("Player %d's game threw our copy off its vehicle %04X (type %d, side %d): our player comes off the same way", from, netId, type, side);
}

// Trains are not networked (features/trains shows the others' with their own): the player riding one sits in the cab of
// the train here nearest to its place (the PC's RideTrain; CTrain::FindNearestTrain of an engine)
void RideTrain(Copy& c, void* ped) {
    static auto nearest = game::Fn<void* (*)(CVector, bool)>("_ZN6CTrain16FindNearestTrainE7CVectorb");
    CVector at{c.st.pos.x, c.st.pos.y, c.st.pos.z};
    void* train = nearest && GetVehicleRefFn ? nearest(at, true) : nullptr;
    if (!train) return;
    CVector t = PedPos(train);
    if ((t.x - at.x) * (t.x - at.x) + (t.y - at.y) * (t.y - at.y) + (t.z - at.z) * (t.z - at.z) > 25.0f * 25.0f ||
        (InCar(ped) && Field<void*>(ped, kPedVehicle) == train) ||
        NowMs() - c.enterTaskMs < (EnteringCar(ped) ? kEnterGraceMs : 1500))  // its own walk to the cab (TRAIN_ENTER)
        return;
    c.enterTaskMs = NowMs();
    if (InCar(ped)) {
        CVector p = PedPos(ped);
        Cmd(0x0362).I(c.handle).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        return;
    }
    if (void* d = Field<void*>(train, kCarDriver); d && Field<uint32_t>(d, kPedType) <= 1) return;  // a player has it here
    else if (d && GetPedRefFn) Cmd(0x009B).I(GetPedRefFn(d)).Run();  // DELETE_CHAR: our copy's own driver
    Field<uint8_t>(train, 0x56A) |= 2;  // bHasBeenOwnedByPlayer: a player warped in reports a car theft on ours
    Cmd(0x036A).I(c.handle).I(GetVehicleRefFn(train)).Run();  // WARP_CHAR_INTO_CAR
}

// What its owner's state says on foot and the copy does not show by itself (the PC's ApplyState):
//  * crouching toggles on the crouch button's press, which the copy replays from its owner's pad: a press lost on the way
//    left it standing while its owner crouched; a difference that lasts 0.4 s is put right (the duck task);
//  * a phone call (CTaskComplexUseMobilePhone): the phone in the hand as a weapon's model, the gun's after it;
//  * the jetpack flies by its owner's buttons, which a CPlayerPed copy gets: it only needs one (TASK_JETPACK);
//  * through an entrance's door the game's walk-in turns its player round after the push on the door and walks it back
//    to the street spot while its screen is dark: the copy goes out of sight once it turns from the door (KeepApart).
void OnFootFlags(uint8_t id, Copy& c, void* ped) {
    const WireOnFoot& st = c.st;
    void* intel = Field<void*>(ped, kIntelligence);
    static auto duckOn = game::Fn<void (*)(void*, uint16_t)>("_ZN16CPedIntelligence20SetTaskDuckSecondaryEt");
    static auto duckOff = game::Fn<void (*)(void*)>("_ZN16CPedIntelligence22ClearTaskDuckSecondaryEv");
    bool duck = (st.flags & WireOnFoot::F_DUCKING) != 0;
    if (duck == ((Field<uint8_t>(ped, kFlags3) & 4) != 0) || InCar(ped)) {
        c.duckOffMs = 0;
    } else if (!c.duckOffMs) {
        c.duckOffMs = NowMs();
    } else if (NowMs() - c.duckOffMs > 400 && intel && duckOn && duckOff) {
        if (duck) duckOn(intel, 0);
        else duckOff(intel);
        c.duckOffMs = 0;
        LOGD("Player %d: crouch %s to match its owner", id, duck ? "on" : "off");
    }
    static auto addModel = game::Fn<void (*)(void*, int)>("_ZN4CPed14AddWeaponModelEi");
    static auto removeModel = game::Fn<void (*)(void*, int)>("_ZN4CPed17RemoveWeaponModelEi");
    static auto setWeapon = game::Fn<void (*)(void*, int)>("_ZN4CPed16SetCurrentWeaponE11eWeaponType");
    bool phone = (st.flags & WireOnFoot::F_PHONE) != 0;
    if (phone != (Field<int32_t>(ped, 0x91C) == 330) && addModel && removeModel && setWeapon && !InCar(ped) && game::ModelReady(330)) {
        if (phone) {
            addModel(ped, 330);
        } else {
            removeModel(ped, 330);
            int slot = Field<int8_t>(ped, kWeaponSlot);
            setWeapon(ped, slot >= 0 && slot < 13 ? Field<int32_t>(ped, kWeapons + slot * kWeaponSize) : 0);  // its gun again
        }
        LOGI("Player %d: phone %s", id, phone ? "out" : "away");
    }
    static auto jetpackTask = game::Fn<void* (*)(void*)>("_ZNK16CPedIntelligence14GetTaskJetPackEv");
    bool jetpack = (st.flags & WireOnFoot::F_JETPACK) != 0;
    if (c.player && intel && jetpackTask && jetpack != (jetpackTask(intel) != nullptr) && NowMs() - c.jetpackMs > 1000 &&
        (!jetpack || game::ModelReady(370))) {  // the jetpack's model
        c.jetpackMs = NowMs();
        Cmd(jetpack ? 0x07A7 : 0x0792).I(c.handle).Run();  // TASK_JETPACK, CLEAR_CHAR_TASKS_IMMEDIATELY
        LOGI("Player %d: jetpack %s", id, jetpack ? "on" : "off");
    }
    if (st.flags2 & 1) {  // F2_DOOR: out on the other side it comes out facing the street, the turn counts from there
        if (!c.doorMs || st.area != c.doorFromArea)
            c.doorMs = NowMs(), c.doorHeading = st.rotation, c.doorFromArea = st.area, c.goneInDoor = false;
        else if (std::fabs(std::remainder(st.rotation - c.doorHeading, 6.2831853f)) > 2.0f)
            c.goneInDoor = true;
    } else {
        c.doorMs = 0, c.goneInDoor = false;
    }
}

void Apply(uint8_t id, Copy& c) {
    if (c.handle < 0 && !Spawn(id, c)) return;
    void* ped = GetPed(c.handle);
    if (!ped) {  // deleted by the game (a reload, a cutscene's clean-up): made again
        c.handle = c.blip = -1;
        c.weapon = 0;
        return;
    }
    // Its pad and its owner's camera are this frame's or none: DrivePlayer gives them again below. Seated, tied onto a
    // vehicle, in a train or dying it kept the stick, the buttons and now the aim of its last step on foot.
    if (c.player) copyped::Drive(ped, copyped::Input{});
    // Our lock-on takes it only while the players can hurt each other. Made "never targeted" for good, it stayed out
    // of our aim under friendly fire as well (29.11): CPlayerPed::FindWeaponLockOnTarget skips such a ped whatever
    // CGameLogic::bPlayersCannotTargetEachother says.
    if (int8_t ff = net::Net().FriendlyFire() ? 1 : 0; c.lockable != ff) {
        Cmd(0x0568).I(c.handle).I(ff ? 0 : 1).Run();  // SET_CHAR_NEVER_TARGETTED
        c.lockable = ff;
    }
    // Dead in its owner's game: dies here too, by TASK_DIE with its owner's fall (it comes in a message of its own, a
    // moment after the state or before it: waited for briefly). Up again there: a new copy (a dead one is not revived).
    bool deadThere = (c.st.flags & WireOnFoot::F_DEAD) || c.st.health == 0, deadHere = Field<float>(ped, kHealth) <= 0.0f;
    if (deadThere) {
        if (!c.deadShown && !deadHere) {
            if (!c.deadSinceMs) c.deadSinceMs = NowMs();
            bool known = NowMs() - c.dieMs < 3000;
            if (!known && NowMs() - c.deadSinceMs < 300) return;
            c.deadShown = true;
            // knifed from behind: it plays its owner's KILL_KNIFE_PED_DIE as an activity (anims), and a fall of its own
            // stood it up to fall again; it stays down in that one (the PC's #125)
            static auto getAssoc = game::Fn<void* (*)(void*, uint32_t)>("_Z30RpAnimBlendClumpGetAssociationP7RpClumpj");
            int knife = -1;
            void* clump = Field<void*>(ped, kClump);
            if (void* a = clump && getAssoc ? getAssoc(clump, ANIM_KILL_KNIFE_PED_DIE) : nullptr; a && Field<float>(a, kAssocBlend) > 0.5f)
                knife = Field<int16_t>(a, kAssocGroup);
            g_dieGroup = knife >= 0 ? knife : 0;
            g_dieAnim = !o_dieCtor ? -1 : knife >= 0 ? ANIM_KILL_KNIFE_PED_DIE : known ? c.dieAnim : -1;
            Cmd(0x05BE).I(c.handle).Run();  // TASK_DIE
            g_dieAnim = -1, g_dieGroup = 0;
            LOGI("Player %d died (%s %d)", id, knife >= 0 ? "knifed from behind" : known ? "its own fall" : "the default fall",
                 knife >= 0 ? ANIM_KILL_KNIFE_PED_DIE : known ? c.dieAnim : -1);
        }
        return;
    }
    c.deadSinceMs = 0;
    if (c.deadShown || deadHere) {
        c.deadShown = false;
        Destroy(c);
        c.weapon = 0;
        return;
    }
    if (c.sceneHeld) {  // the scene holds it (its own gun out of the hand too): only a new look is put on
        Dress(id, c, ped);
        return;
    }
    if (c.enterNetId) {  // the enter that waited for its car's copy
        void* car = vehicles::VehicleOf(c.enterNetId);
        if (car && !InCar(ped) && !EnteringCar(ped) &&
            !CarGoneOn(car, ped, c.mode == Mode::OnFoot ? kOwnerWalksUpSpeed : 3.0f))
            StartEnter(c, vehicles::HandleOf(c.enterNetId), c.enterSeat);
        if (car || NowMs() - c.enterAskedMs > 3000) c.enterNetId = 0;
    }
    HoldWeapon(c);
    Dress(id, c, ped);
    if (c.area != c.st.area) {
        c.area = c.st.area;
        Cmd(0x0860).I(c.handle).I(c.area).Run();  // SET_CHAR_AREA_VISIBLE
    }
    // just went in: its blip at its door, not at the raw spot far off (CPed::m_pEnex 0x970 here: CRadar::DrawEntityBlip
    // draws a ped's blip at the outside of its entrance, GetPositionRelativeToOutsideWorld; the PC's StreetDoorOf)
    if (c.st.area == 0) {
        if (c.doorArea != 0) c.doorArea = 0, Field<void*>(ped, 0x970) = nullptr;
    } else if (c.doorArea != c.st.area || c.doorPed != ped) {
        c.doorArea = c.st.area, c.doorPed = ped;
        void* door = game::radar::StreetDoorOf(c.st.area, c.st.pos.x, c.st.pos.y, c.street.x, c.street.y);
        Field<void*>(ped, 0x970) = door;
        LOGD("Player %d is in area %d: its blip at door %d", id, c.st.area, game::radar::EnexIndex(door));
    }
    if (c.avatar >= 0 && FollowAvatar(c, ped)) return;
    // On a vehicle (a gunner, a rider with no seat: G_PED_ATTACH, features/on-cars): its attachment places it on our copy
    // of that vehicle, which runs a little off its owner's; a pull or a warp to its owner's spot shook it off (the PC's)
    bool aboard = Field<void*>(ped, kAttachedTo) != nullptr;
    if (aboard || c.seatPose) HoldSeat(ped, aboard ? c.seatPose : 0);
    if (!aboard) c.seatPose = 0;
    if (aboard) return;
    if (c.mode == Mode::Driver) CarThroughItsDoor(id, c, ped);
    if (c.mode != Mode::OnFoot && SitInCar(c, ped)) {
        if (InCar(ped)) DriveByAsOwner(c, ped);
        return;
    }
    if (c.mode == Mode::OnFoot && (c.st.flags & WireOnFoot::F_IN_TRAIN)) return RideTrain(c, ped);
    if (c.mode == Mode::OnFoot) OffItsBike(id, c, ped);
    if (c.mode == Mode::OnFoot) OnFootFlags(id, c, ped);
    const Vec3& p = c.st.pos;
    if (InCar(ped)) {  // on foot in its game, still seated here: out where it stands
        // the exit animation gets its time; not right after its enter task either (it sat down before its owner did)
        if (NowMs() - c.warpMs > 500 && NowMs() - c.exitTaskMs > kEnterGraceMs && NowMs() - c.enterTaskMs > kEnterGraceMs) {
            Cmd(0x0362).I(c.handle).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD (feet)
            c.warpMs = NowMs();
        }
        return;
    }
    Cmd(0x0337).I(c.handle).I(c.mode == Mode::OnFoot ? 1 : 0).Run();  // SET_CHAR_VISIBLE: its car is not here yet
    bool entering = NowMs() - c.enterTaskMs < kEnterGraceMs && EnteringCar(ped);
    if (c.player) return DrivePlayer(c, ped, entering);
    if (entering) return;  // a go-to would end its walk to the door
    static auto* cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    if (cutscene && *cutscene) return;  // its go-to would wait in a task record (peds' ApplyMirror, 24.11)
    float age = std::min(0.25f, (float)(NowMs() - c.recvMs) / 1000.0f);
    const Vec3& v = c.st.vel;
    CVector target{p.x + v.x * age, p.y + v.y * age, p.z + v.z * age}, cur = PedPos(ped);
    float dx = target.x - cur.x, dy = target.y - cur.y, dist = std::sqrt(dx * dx + dy * dy);
    float speed = std::sqrt(v.x * v.x + v.y * v.y);
    if (c.mode != Mode::OnFoot || dist > kWarpDist || std::fabs(target.z - cur.z) > kWarpDist) {
        Cmd(0x00A1).I(c.handle).F(target.x).F(target.y).F(target.z - 1.0f).Run();  // SET_CHAR_COORDINATES
        c.taskMs = 0;
        return;
    }
    if (speed > 0.3f || dist > 0.7f) {
        // walk, run or sprint as its owner (eMoveState 4 walk, 5 jog, 6 run, 7 sprint), aimed half a second ahead
        int mode = c.st.moveState >= 7 ? 7 : c.st.moveState >= 6 || speed > 4.0f ? 6 : 4;
        CVector go{target.x + v.x * 0.5f, target.y + v.y * 0.5f, target.z};
        float moved = std::hypot(go.x - c.taskTarget.x, go.y - c.taskTarget.y);
        if ((NowMs() - c.taskMs > 250 || moved > 1.0f || mode != c.taskMode) && !peds::TaskPending(ped)) {
            Cmd(0x05D3).I(c.handle).F(go.x).F(go.y).F(go.z).I(mode).I(2000).Run();  // TASK_GO_STRAIGHT_TO_COORD
            c.taskMs = NowMs(), c.taskTarget = go, c.taskMode = mode;
        }
    } else if (std::fabs(std::remainder(Field<float>(ped, kRotation) - c.st.rotation, 6.2831853f)) > 0.1f) {
        Cmd(0x0173).I(c.handle).F(c.st.rotation * 57.29578f).Run();  // SET_CHAR_HEADING: standing, faces as its owner
    }
}

void OnFoot(uint8_t from, Reader& r) {
    WireOnFoot st;
    if (from == net::Net().MyId() || !st.Read(r)) return;
    Copy& c = g_copies[from];
    if (c.hasState && (int32_t)(st.time - c.st.time) < 0) return;  // an older state on the unreliable channel
    c.st = st, c.hasState = true, c.mode = Mode::OnFoot, c.recvMs = NowMs();
    c.armourFull = std::max(c.armourFull, st.armour);
    SeenOutside(c);
}

// G_PLAYER_DRIVER: u16 car, its state, the common part; the car's copy follows the state (Vehicles)
void Driver(uint8_t from, Reader& r) {
    uint16_t netId = r.U16();
    WireVehicleState vs;
    vs.Read(r);
    WireCommon cm;
    cm.Read(r);
    if (from == net::Net().MyId() || !r.Ok()) return;
    Copy& c = g_copies[from];
    if (c.hasState && (int32_t)(vs.time - c.st.time) < 0) return;
    c.st.time = vs.time, c.st.pos = vs.pos, c.st.vel = vs.vel, c.st.health = cm.health, c.st.area = cm.area;
    c.st.armour = cm.armour, c.st.wanted = cm.wanted;  // its tag
    c.armourFull = std::max(c.armourFull, cm.armour);
    c.st.cam = cm.cam;  // a mod shop's view for a passenger of ours (PassengerShopCamera), its drive-by (DriveByAsOwner)
    c.st.pad = cm.pad, c.st.weapon = cm.weapon;
    c.hasState = true, c.mode = Mode::Driver, c.vehNetId = netId, c.recvMs = NowMs();
    SeenOutside(c);
    vehicles::Ridden(netId);
    vehicles::ApplyDriverState(from, netId, vs);
}

// G_PLAYER_PASSENGER: u16 car, i8 seat, u32 time, the car's position, the common part
void Passenger(uint8_t from, Reader& r) {
    uint16_t netId = r.U16();
    int8_t seat = r.I8();
    uint32_t time = r.U32();
    Vec3 pos = r.Vec();
    WireCommon cm;
    cm.Read(r);
    if (from == net::Net().MyId() || !r.Ok()) return;
    Copy& c = g_copies[from];
    if (c.hasState && (int32_t)(time - c.st.time) < 0) return;
    c.st.time = time, c.st.pos = pos, c.st.vel = {}, c.st.health = cm.health, c.st.area = cm.area;
    c.st.armour = cm.armour, c.st.wanted = cm.wanted;  // its tag
    c.armourFull = std::max(c.armourFull, cm.armour);
    c.st.pad = cm.pad, c.st.cam = cm.cam, c.st.weapon = cm.weapon;  // its drive-by (DriveByAsOwner)
    c.hasState = true, c.mode = Mode::Passenger, c.vehNetId = netId, c.seat = seat, c.recvMs = NowMs();
    SeenOutside(c);
    vehicles::Ridden(netId);
}

}  // namespace

// DELETE_CHAR deletes whoever it is given (CTheScripts::RemoveThisPed). A mission that clears "the player's car" for the
// people it brings deletes its passengers: on the PC the host's own CJ was deleted in "Sweet's Girl" while the partner
// drove, and its game crashed on its next look at him. A player, ours or another's copy made as one, only gets out of the car
// (WARP_CHAR_FROM_CAR_TO_COORD); ours riding beside another player moves to a free back seat instead (the mission frees
// seats 0 and 1 for its own people), as the PC's HookDeleteChar. Vanilla scripts never delete a player.
// The copies made as a player of the second slot (copyped) only: those our Destroy takes away otherwise
// (copyped::Remove), the plain ones it deletes by DELETE_CHAR itself.
void (*o_removeThisPed)(void*) = nullptr;
bool PlayerCopy(void* ped) {
    for (auto& [id, c] : g_copies)
        if (c.player && c.handle >= 0 && GetPed(c.handle) == ped) return true;
    return false;
}
void H_removeThisPed(void* ped) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    bool ours = ped && ped == me;
    if (!ped || (!ours && !PlayerCopy(ped))) return o_removeThisPed(ped);
    int seat = -1;
    if (void* v = InCar(ped) ? Field<void*>(ped, kPedVehicle) : nullptr; v && GetPedRefFn && GetVehicleRefFn) {
        if (ours && Field<void*>(v, kCarDriver) != ped)
            for (int s = std::min<int>(Field<uint8_t>(v, 0x5EC), 8) - 1; s >= 0 && seat < 0; --s)  // m_nMaxPassengers
                if (!Field<void*>(v, kCarPassengers + s * 8)) seat = s;
        CVector p = PedPos(ped);
        int h = GetPedRefFn(ped);
        Cmd(0x0362).I(h).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        if (seat >= 0) Cmd(0x0430).I(h).I(GetVehicleRefFn(v)).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
    }
    if (seat >= 0) LOGW("A script deleted a player (ours): moved to seat %d of its car instead", seat);
    else LOGW("A script deleted a player (%s): out of its car instead", ours ? "ours" : "a copy");
}

// A swimmer at the Skimmer, the Vortex, the Sea Sparrow or the Leviathan goes to the nearer of its two front doors
// (CCarEnterExit::GetNearestCarDoor), whatever seat it wants: a passenger swam to the pilot's door and pulled at the
// other player's copy there, a pilot to the passenger's door with the other player in that seat (the PC's report of
// 08.11). A player's (ours or a copy) goes to the free front seat's door while the other front seat is taken. Doors:
// 10 the pilot's, 8 the first passenger's; swimming is TASK_SIMPLE_SWIM (1304), standing 0x584 bit 0.
bool (*o_nearestDoor)(void*, void*, CVector*, int*) = nullptr;
bool H_nearestDoor(void* ped, void* v, CVector* pos, int* door) {
    bool found = o_nearestDoor(ped, v, pos, door);
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!found || !ped || !v || !door || !pos || !DoorPos || (ped != me && CopyOf(ped) < 0) || (Field<uint8_t>(ped, 0x584) & 1) ||
        !ActiveTask(ped, 1304))
        return found;
    int model = Field<int16_t>(v, 0x32);
    if ((model != 460 && model != 539 && model != 447 && model != 417) || (*door != 10 && *door != 8) || Field<uint8_t>(v, 0x5EC) < 1)
        return found;
    bool pilots = *door == 10;
    void *driver = Field<void*>(v, kCarDriver), *front = Field<void*>(v, kCarPassengers);
    if (!(pilots ? driver : front) || (pilots ? front : driver)) return found;
    *door = pilots ? 8 : 10;
    *pos = DoorPos(v, *door);
    return true;
}

namespace {

// A skin's walk, run and stance (the PC's UsesModelWalk, 11.11): CPlayerPed::ProcessAnimGroups gives a player its
// model's set (CPedModelInfo::m_nAnimType, 0x50 here) each frame only as player 2 (its ped type 0x720 is 1), and only
// when no weapon, jetpack or balaclava has a set of the player's own; player 1 walked as CJ in any model. Our player and
// the others' copies here in a skin go player 2's way for that call: a set of ped.ifp alone (a skater's comes and goes
// with its model), CJ's model keeps the player's.
bool UsesModelWalk(void* ped) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    int copy = ped && ped != me ? CopyOf(ped) : -1;
    int model = ped ? Field<int16_t>(ped, 0x32) : 0;
    if ((ped != me && copy < 0) || model <= 0) return false;
    static auto* const* infos = (void* const*)game::Addr("_ZN10CModelInfo16ms_modelInfoPtrsE");
    void* mi = infos && model < 20000 ? infos[model] : nullptr;
    int set = mi ? Field<int32_t>(mi, 0x50) : -1;
    bool own = game::anim::PedWalkSet(set);
    static int told[8] = {-2, -2, -2, -2, -2, -2, -2, -2};  // ours [0] and each copy's, logged as it changes
    int& last = told[copy >= 0 ? 1 + copy % 7 : 0];
    if (last != (own ? set : -1)) {
        last = own ? set : -1;
        LOGI("%s walk in model %d: %s %d", copy >= 0 ? Format("Player %d's", copy).c_str() : "Our", model,
             own ? "its own set" : "CJ's, its set is not ped.ifp's:", set);
    }
    return own;
}
void (*o_animGroups)(void*) = nullptr;
void H_animGroups(void* ped) {
    if (!ped || Field<int32_t>(ped, 0x720) == 1 || !UsesModelWalk(ped)) return o_animGroups(ped);
    int32_t type = Field<int32_t>(ped, 0x720);
    Field<int32_t>(ped, 0x720) = 1;  // PEDTYPE_PLAYER2 for its test alone
    o_animGroups(ped);
    Field<int32_t>(ped, 0x720) = type;
}

}  // namespace

// The touch controls lock a gun onto the best target in front (CPlayerPed::FindWeaponLockOnTarget; FindTargetPriority
// gives a mission-made person 0.25 and a passer-by 0.1): beside a partner with nobody attacking, the gun turned to the
// partner's copy. The game's own switch of its two-player mode keeps the player types out of that search and out of the
// next target's, and nothing else reads it (REA, 28.11). With friendly fire the copies stay targets.
bool* g_noPlayerTargets = nullptr;  // CGameLogic::bPlayersCannotTargetEachother

// Getting in, a ped stops the car for itself (CTaskComplexEnterCar::PrepareVehicleForPedEnter, REA 0x636338: the
// autopilot's cruise speed, CVehicle +0x500, to 0, the old one kept in the task +0x64), and the task gives it back at its
// end only when the one who got in is no player (CreateSubTask's TASK_FINISHED, 0x634F80): in the game a player takes a
// driver's seat, or a passenger's in a script's car the script drives on. The passenger button seats a player beside any
// driver, and the passer-by at the wheel stood there for good (the PC's #182). Beside a passer-by of the street (CPed
// +0x548: 1) in a car of the street (CVehicle +0x610: random 1, parked 3) the speed comes back for a player too (ours, or
// another player's copy). The task's car +0x18.
static void* (*o_enterCarSubTask)(void*, int, void*) = nullptr;
static void* H_enterCarSubTask(void* task, int type, void* ped) {
    void* sub = o_enterCarSubTask(task, type, ped);
    if (type != 1302 || !ped || Field<int32_t>(ped, 0x720) >= 2 || !InCar(ped)) return sub;  // TASK_FINISHED, a player got in
    void* v = Field<void*>(task, 0x18);
    float speed = Field<float>(task, 0x64);  // -1 when the car had none to keep
    void* driver = v && Field<void*>(ped, kPedVehicle) == v ? Field<void*>(v, kCarDriver) : nullptr;
    if (!driver || driver == ped || Field<int32_t>(driver, 0x720) < 2 || speed < 1.0f || Field<uint8_t>(v, 0x500) != 0) return sub;
    // a mission's driver or car (and the other game's car: a mission one here) is its script's to drive on
    int by = Field<uint8_t>(v, 0x610);
    if (Field<uint8_t>(driver, 0x548) != 1 || (by != 1 && by != 3)) return sub;
    Field<uint8_t>(v, 0x500) = (uint8_t)std::min(speed, 255.0f);
    LOGI("A player got in beside a passer-by at the wheel: its cruise speed %d back", (int)speed);
    return sub;
}

void Install() {
    FindPlayerPed = game::Fn<void* (*)(int)>("_Z13FindPlayerPedi");
    GetPed = game::Fn<void* (*)(int)>("_ZN6CPools6GetPedEi");
    g_noPlayerTargets = (bool*)game::Addr("_ZN10CGameLogic29bPlayersCannotTargetEachotherE");
    if (!game::Hook("_ZN10CPlayerPed17ProcessAnimGroupsEv", (void*)H_animGroups, (void**)&o_animGroups))
        LOGW("a skin's walk is not followed: players walk as CJ in any skin");
    CalcScreenCoors = game::Fn<decltype(CalcScreenCoors)>("_ZN7CSprite15CalcScreenCoorsERK5RwV3dPS0_PfS4_bb");
    FindPlayerWanted = game::Fn<void* (*)(int)>("_Z16FindPlayerWantedi");
    TargetDoor = game::Fn<decltype(TargetDoor)>("_ZN13CCarEnterExit35ComputeTargetDoorToEnterAsPassengerERK8CVehiclei");
    DoorPos = game::Fn<decltype(DoorPos)>("_ZN13CCarEnterExit24GetPositionToOpenCarDoorERK8CVehiclei");
    GetVehicle = game::Fn<decltype(GetVehicle)>("_ZN6CPools10GetVehicleEi");
    GetPedRefFn = game::Fn<decltype(GetPedRefFn)>("_ZN6CPools9GetPedRefEP4CPed");
    GetVehicleRefFn = game::Fn<decltype(GetVehicleRefFn)>("_ZN6CPools13GetVehicleRefEP8CVehicle");
    game::Hook("_ZN11CTheScripts13RemoveThisPedEP4CPed", (void*)H_removeThisPed, (void**)&o_removeThisPed);
    game::Hook("_ZN20CTaskComplexEnterCar13CreateSubTaskEiP4CPed", (void*)H_enterCarSubTask, (void**)&o_enterCarSubTask);
    if (DoorPos)
        game::Hook("_ZN13CCarEnterExit17GetNearestCarDoorERK4CPedRK8CVehicleR7CVectorRi", (void*)H_nearestDoor, (void**)&o_nearestDoor);
    g_groups = (uint8_t*)game::Addr("_ZN10CPedGroups9ms_groupsE");
    g_activeGroups = (const uint8_t*)game::Addr("_ZN10CPedGroups15ms_activeGroupsE");
    WeaponIcon = game::Fn<decltype(WeaponIcon)>("_ZN17CWidgetPlayerInfo14DrawWeaponIconEP4CPed5CRectf");
    // the radar's arrows: without one of them the copies keep their blips
    ToRadar = game::Fn<decltype(ToRadar)>("_ZN6CRadar35TransformRealWorldPointToRadarSpaceER9CVector2DRKS0_");
    LimitRadar = game::Fn<decltype(LimitRadar)>("_ZN6CRadar15LimitRadarPointER9CVector2D");
    ToScreen = game::Fn<decltype(ToScreen)>("_ZN6CRadar32TransformRadarPointToScreenSpaceER9CVector2DRKS0_");
    TraceColour = game::Fn<decltype(TraceColour)>("_ZN6CRadar19GetRadarTraceColourEjhh");
    g_blipSprites = (uint8_t*)game::Addr("_ZN6CRadar16RadarBlipSpritesE");
    g_radarOrigin = (const V2*)game::Addr("_ZN6CRadar16vec2DRadarOriginE");
    if (ToRadar && LimitRadar && ToScreen && TraceColour && g_blipSprites && g_radarOrigin)
        RotatingSprite = game::Fn<decltype(RotatingSprite)>("_ZN6CRadar23DrawRotatingRadarSpriteEP9CSprite2dffff5CRGBA");
    if (!game::InitScripts()) LOGE("the game's script engine was not found");
    if (!game::anim::Init()) LOGW("players: the animation functions are missing, a copy in a script person's place keeps its own");
    auto& session = net::Net();
    session.SetHandler(proto::G_PLAYER_ONFOOT, OnFoot);
    session.SetHandler(proto::G_PLAYER_DRIVER, Driver);
    session.SetHandler(proto::G_PLAYER_PASSENGER, Passenger);
    session.SetHandler(proto::G_PLAYER_LOOK, HandleLook);
    session.SetHandler(proto::G_MARK_COLOUR, HandleMarkColour);
    session.SetHandler(proto::G_PLAYER_DEATH, HandleDeath);
    session.SetHandler(proto::G_PLAYER_ENTER_CAR, HandleEnterCar);
    session.SetHandler(proto::G_PLAYER_EXIT_CAR, HandleExitCar);
    session.SetHandler(proto::G_TAKE_WHEEL, HandleTakeWheel);
    session.SetHandler(proto::G_KNOCK_OFF, HandleKnockOff);
    game::Hook("_ZN18CEventKnockOffBike18CalcForcesAndAnimsEP4CPed", (void*)H_knockForces, (void**)&o_knockForces);  // logs a miss itself
    session.SetHandler(proto::G_STEALTH, HandleStealth);
    session.SetHandler(proto::G_PLAYER_STATS, HandleStats);
    if (!game::Hook("_ZN16CPedIntelligence18TestForStealthKillEP4CPedb", (void*)H_stealthTest, (void**)&o_stealthTest))
        LOGW("the knife from behind is not followed: a copy may begin one here");
    FindActiveTask = game::Fn<void* (*)(void*, int)>("_ZNK12CTaskManager20FindActiveTaskByTypeEi");
    if (!game::Hook("_ZN15CTaskComplexDieC1E11eWeaponType12AssocGroupId11AnimationIdffbbib", (void*)H_dieCtor,
                    (void**)&o_dieCtor))
        LOGW("the death task could not be hooked: copies fall the default way");
    if (copyped::Install()) LOGI("copies of the other players are players here");
    std::thread(KeepAlive).detach();
}

// CBike::VehicleDamage knocks its riders off before its own collision-proof test (CBike::DamageKnockOffRider): the copy of
// another player's bike, pushed by its owner's states into kerbs and cars, threw our player off while it rode on. A rider
// that is never knocked off (CantBeKnockedOffBike, bits 27-28 of the flags at 0x58C: 1, DamageKnockOffRider compares
// them) stops it for both, its owner's game decides its crash; what a script had set comes back once we are off. The
// PC's knock-off guard.
int8_t g_knockSaved = -1;
void KeepOnCopiedBike(void* me) {
    void* v = InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    int type = v ? Field<int32_t>(v, 0x738) : -1;  // VEHICLE_TYPE_BIKE 9, _BMX 10
    void* driver = v ? Field<void*>(v, kCarDriver) : nullptr;
    bool keepOn = (type == 9 || type == 10) && driver && driver != me && CopyOf(driver) >= 0;
    uint32_t& knock = Field<uint32_t>(me, 0x58C);
    if (keepOn && g_knockSaved < 0) {
        g_knockSaved = (int8_t)((knock >> 27) & 3);
        knock = (knock & ~(3u << 27)) | (1u << 27);
    } else if (!keepOn && g_knockSaved >= 0) {
        knock = (knock & ~(3u << 27)) | ((uint32_t)g_knockSaved << 27);
        g_knockSaved = -1;
    }
}

// WF_passenger, alone of the bikes' passenger animations, has no bones of the face: with nothing to play them they stood at
// no rotation, the jaw dropped and the brows askew on whoever rode behind a Wayfarer (the PC's 04.11). CAR_sitp has them
// with the same rest: laid over at 1%, secondary, it holds the face and moves nothing else; it goes with the seat. Ours and
// the copies (HoldWayfarerFace).
void HoldWayfarerFace(void* ped, bool& held) {
    static auto blockIndex = game::Fn<int (*)(const char*)>("_ZN12CAnimManager22GetAnimationBlockIndexEPKc");
    static auto upperKey = game::Fn<uint32_t (*)(const char*)>("_ZN7CKeyGen15GetUppercaseKeyEPKc");
    void* v = InCar(ped) ? Field<void*>(ped, kPedVehicle) : nullptr;
    bool rides = v && Field<int16_t>(v, kModel) == 586 && Field<void*>(v, kCarDriver) != ped;
    if (!rides && !held) return;
    held = rides;
    void* clump = Field<void*>(ped, kClump);
    void* sit = clump && blockIndex && upperKey ? game::anim::Find(blockIndex("ped"), upperKey("CAR_sitp")) : nullptr;
    if (!sit) return;
    void* a = nullptr;
    for (void* i = game::anim::First(clump); i; i = game::anim::Next(i))
        if (game::anim::Hierarchy(i) == sit && (game::anim::Flags(i) & game::anim::F_SECONDARY)) a = i;
    if (!rides) {
        if (a) game::anim::FadeOut(a);
        return;
    }
    if (!a) a = game::anim::Blend(clump, sit, game::anim::F_LOOPED | game::anim::F_PARTIAL | game::anim::F_SECONDARY, 1000.0f);
    if (a) game::anim::Amount(a) = 0.01f, game::anim::Delta(a) = 0.0f;
}

// A passenger with another player at the wheel in a mod shop: the shop's camera is the driver's (its states' camera, mode
// 15 the shop's fixed one) and ours stood behind the car in the closed garage. Its view here (SET_FIXED_CAMERA_POSITION,
// POINT_CAMERA_AT_POINT), ours back by RESTORE_CAMERA_JUMPCUT (the PC's PassengerShopCamera).
bool g_shopCamera = false;
CVector g_shopSrc{}, g_shopLook{};
void PassengerShopCamera(void* me) {
    static auto* cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    void* v = InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    void* driver = v ? Field<void*>(v, kCarDriver) : nullptr;
    int id = driver && driver != me ? CopyOf(driver) : -1;
    auto it = id >= 0 ? g_copies.find((uint8_t)id) : g_copies.end();
    if (it != g_copies.end() && it->second.hasState && it->second.mode == Mode::Driver && it->second.st.cam.mode == 15 &&
        Field<int8_t>(v, kArea) != 0 && !(cutscene && *cutscene)) {
        const proto::WireCamera& cam = it->second.st.cam;
        CVector d = PedPos(driver);
        CVector src{d.x + cam.sourceOffset.x, d.y + cam.sourceOffset.y, d.z + cam.sourceOffset.z};
        CVector look{src.x + cam.front.x * 10.0f, src.y + cam.front.y * 10.0f, src.z + cam.front.z * 10.0f};
        auto far = [](const CVector& a, const CVector& b) { return std::fabs(a.x - b.x) + std::fabs(a.y - b.y) + std::fabs(a.z - b.z) > 0.02f; };
        if (!g_shopCamera || far(src, g_shopSrc) || far(look, g_shopLook)) {
            Cmd(0x015F).F(src.x).F(src.y).F(src.z).F(0.0f).F(0.0f).F(0.0f).Run();  // SET_FIXED_CAMERA_POSITION
            Cmd(0x0160).F(look.x).F(look.y).F(look.z).I(2).Run();                  // POINT_CAMERA_AT_POINT, a jump cut
            g_shopSrc = src, g_shopLook = look;
        }
        g_shopCamera = true;
    } else if (g_shopCamera) {
        g_shopCamera = false;
        Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
    }
}

// A mission seats its people in the car of its CJ, and a player riding there beside another one sat in one of those
// seats ("Sweet's Girl" puts the girl in seat 0 and Sweet in 1, "Drive-Thru" its three in 0, 1 and 2): the person could
// not get in and the mission waited (the PC's 28.10). We move to a seat nobody claims (another game's person by its
// copy's states, one of our own game on its way in by its enter task), or get out. Two players who took one seat at once,
// each in its own game: the one later in the partners' order (the host first, then by id: the PC's PartnerRank) moves
// over. The PC's YieldClaimedSeat.
int PartnerRank(uint8_t id) {
    auto& s = net::Net();
    if (id == s.HostId()) return -1;
    int rank = 0;
    for (auto& [other, peer] : s.Peers()) rank += other != s.HostId() && other < id;
    return rank;
}
bool OwnPersonWants(void* v, int seat, void* me) {
    for (int h : game::PoolHandles("_ZN6CPools11ms_pPedPoolE")) {
        void* p = GetPed(h);
        if (!p || p == me || Field<void*>(p, 0x540) || CopyOf(p) >= 0) continue;  // a player
        void* t = ActiveTask(p, TASK_ENTER_CAR_AS_PASSENGER);
        if (!t || Field<void*>(t, kTaskCar) != v) continue;
        int door = Field<int32_t>(t, kTaskDoor) ? Field<int32_t>(t, kTaskDoor) : Field<int32_t>(t, kTaskSeat);
        if (door && SeatOfTargetDoor(door) == seat) return true;
    }
    return false;
}
bool PlayerBeforeUs(uint16_t netId, int seat) {
    int ours = PartnerRank(net::Net().MyId());
    for (auto& [id, c] : g_copies)
        if (c.hasState && NowMs() - c.recvMs < 3000 && c.mode == Mode::Passenger && c.vehNetId == netId && c.seat == seat &&
            PartnerRank(id) < ours)
            return true;
    return false;
}
uint64_t g_yieldMs = 0;
void YieldClaimedSeat(void* me) {
    uint64_t now = NowMs();
    if (now - g_yieldMs < 500 || !GetPedRefFn || !GetVehicleRefFn) return;
    g_yieldMs = now;
    void* v = InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    if (!v || Field<void*>(v, kCarDriver) == me) return;
    int mine = -1;
    for (int s = 0; s < 8 && mine < 0; ++s)
        if (Field<void*>(v, kCarPassengers + s * 8) == me) mine = s;
    if (mine < 0) return;
    void* driver = Field<void*>(v, kCarDriver);
    bool withPlayer = driver && CopyOf(driver) >= 0;  // the people's claims count while another player drives
    uint16_t netId = vehicles::KnownId(v);
    auto person = [&](int s) { return withPlayer && (peds::SeatClaimed(v, s) || OwnPersonWants(v, s, me)); };
    bool player = PlayerBeforeUs(netId, mine);
    if (!player && !person(mine)) return;
    int seat = -1;
    for (int s = std::min<int>(Field<uint8_t>(v, 0x5EC), 8) - 1; s >= 0 && seat < 0; --s)  // m_nMaxPassengers
        if (!Field<void*>(v, kCarPassengers + s * 8) && !person(s) && !PlayerInSeat(netId, s)) seat = s;
    CVector p = PedPos(me);
    int h = GetPedRefFn(me);
    Cmd(0x0362).I(h).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    if (seat >= 0) Cmd(0x0430).I(h).I(GetVehicleRefFn(v)).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
    LOGI("Our seat %d is %s: %s", mine, player ? "another player's as well" : "the seat of a mission's person",
         seat >= 0 ? "moved over" : "out of the car");
}

// Our group (our recruits, a mission's follower) gets into a car with us when we take its wheel: the game tells the
// followers so (CEventLeaderEnteredCarAsDriver), and nobody tells them anything when we sit beside another player at its
// wheel (the PC's GroupRides). They take its free seats then, and get out when we do. Only those that just follow us, a
// few seconds after we sat down: a mission that seats its people itself does it first. CPedGroup of this build (its
// constructor, CPedGroups::GetPedsGroup): m_bMembersEnterLeadersVehicle 0x08, the members from 0x18 (8 pointers, the
// last the leader); CPed::m_pPlayerData 0x540, CPlayerData::m_nPlayerGroup 0x4C.
std::vector<int> g_riders;
int g_rideCar = -1;
uint64_t g_rideMs = 0, g_rideSinceMs = 0;
void GroupRides(void* me) {
    uint64_t now = NowMs();
    if (now - g_rideMs < 500 || !GetVehicle || !GetVehicleRefFn || !GetPedRefFn || !g_groups || !g_activeGroups) return;
    g_rideMs = now;
    void* v = InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    void* driver = v ? Field<void*>(v, kCarDriver) : nullptr;
    bool ride = driver && driver != me && CopyOf(driver) >= 0;
    int car = ride ? GetVehicleRefFn(v) : -1;
    if (g_rideCar >= 0 && car != g_rideCar) {  // we got out (or into another car): ours get out too
        if (void* was = GetVehicle(g_rideCar))
            for (int h : g_riders)
                if (void* p = GetPed(h); p && InCar(p) && Field<void*>(p, kPedVehicle) == was) Cmd(0x05CD).I(h).I(g_rideCar).Run();  // TASK_LEAVE_CAR
        g_riders.clear();
    }
    if (car != g_rideCar) g_rideSinceMs = now;
    g_rideCar = car;
    void* pd = ride && now - g_rideSinceMs >= 3000 ? Field<void*>(me, 0x540) : nullptr;
    uint32_t id = pd ? Field<uint32_t>(pd, 0x4C) : 8;
    if (id >= 8 || !g_activeGroups[id]) return;
    uint8_t* group = g_groups + id * 0x4A0;
    if (!group[0x08]) return;  // m_bMembersEnterLeadersVehicle
    CVector at = PedPos(v);
    uint16_t netId = vehicles::KnownId(v);
    bool taken[8] = {};
    for (int i = 0; i < 7; ++i) {  // its followers (the 8th is its leader)
        void* p = Field<void*>(group, 0x18 + i * 8);
        if (!p || p == me || Field<void*>(p, 0x540) || Field<float>(p, kHealth) <= 0.0f || InCar(p) || EnteringCar(p)) continue;
        CVector q = PedPos(p);
        if ((q.x - at.x) * (q.x - at.x) + (q.y - at.y) * (q.y - at.y) + (q.z - at.z) * (q.z - at.z) > 25.0f * 25.0f) continue;
        // TASK_COMPLEX_FOLLOW_LEADER_IN_FORMATION, _ANY_MEANS, TASK_COMPLEX_GANG_FOLLOWER
        if (!ActiveTask(p, 913) && !ActiveTask(p, 923) && !ActiveTask(p, 1207)) continue;
        int seat = -1;
        for (int s = 0, max = MaxPassengers(car); s < max && seat < 0; ++s)
            if (!taken[s] && !Field<void*>(v, kCarPassengers + s * 8) && !PlayerInSeat(netId, s)) seat = s;
        if (seat < 0) return;  // no seat left
        taken[seat] = true;
        int h = GetPedRefFn(p);
        Cmd(0x05CA).I(h).I(car).I(20000).I(seat).Run();  // TASK_ENTER_CAR_AS_PASSENGER
        if (std::find(g_riders.begin(), g_riders.end(), h) == g_riders.end()) g_riders.push_back(h);
        LOGI("Our follower %d gets in with us (seat %d): another player drives", h, seat);
    }
}

// A script that puts this game's player on a spot (a changing room, a mission's) puts it inside the other player's copy
// when that one stands there: the two got stuck in each other and the player's next scripted task never started (the
// shop waits with the controls taken). Two players inside each other ignore each other's collision until they part
// (CPhysical::m_pEntityIgnoredCollision 0x180, its constructor; the game clears it once they stop touching), within 1.5 m
// in a shop or a minigame (CTheScripts::bMiniGameInProgress: the script walks ours onto its spot). Both on one scripted
// spot (a barber's chair, the bench press, a casino seat): the other one is hidden after a second of it, until they part
// (CEntity's flags 0x28, bIsVisible 0x80), not in a cutscene. The PC's KeepApart.
void KeepApart(uint8_t id, Copy& c, void* other, void* me) {
    static auto* cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    static auto* miniGame = (const uint8_t*)game::Addr("_ZN11CTheScripts19bMiniGameInProgressE");
    CVector a = PedPos(other), b = PedPos(me);
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    // on foot and loose: one seated aboard a boat or a plane (m_pAttachedTo 0x150) sits by the others on purpose
    bool foot = !InCar(me) && !InCar(other) && !Field<void*>(me, 0x150) && !Field<void*>(other, 0x150);
    bool inside = foot && dx * dx + dy * dy < 0.4f * 0.4f && std::fabs(dz) < 1.5f;
    c.overlapMs = inside ? (c.overlapMs ? c.overlapMs : NowMs()) : 0;
    // or at the wheel of a car that is not here for our player's school or mod shop (vehicles::Apart), or gone in by a door
    bool lesson = InCar(other) && vehicles::Apart(Field<void*>(other, kPedVehicle));
    bool hide = ((inside && NowMs() - c.overlapMs > 1000) || c.goneInDoor || lesson) && !(cutscene && *cutscene);
    if (hide != c.hiddenOnSpot) {
        c.hiddenOnSpot = hide;
        if (hide) Field<uint64_t>(other, 0x28) &= ~(uint64_t)0x80;
        else Field<uint64_t>(other, 0x28) |= 0x80;
        LOGI("Copy of player %d %s", id, !hide ? "shown again" : c.goneInDoor ? "gone in through the door" : lesson ? "at its own lesson or mod shop" : "hidden on a shared spot");
    }
    float apart = miniGame && *miniGame ? 1.5f : 0.4f;
    if (!foot || dx * dx + dy * dy >= apart * apart || std::fabs(dz) >= 1.5f) return;
    Field<void*>(me, 0x180) = other;
    Field<void*>(other, 0x180) = me;
}

// A call's phone goes away only as its put-away animation is nearly over (CTaskComplexUseMobilePhone): cut before that (a
// fight, a button), the phone stayed in the hand with no call, the gun not given back, here and on the copy (the PC's
// PutAwayStuckPhone). Put away as the task does (RemovePhoneModel: the model off, the saved gun back; its task pointer is
// not read); only that task puts model 330 in a hand. CPed: m_nWeaponModelId 0x91C, m_nSavedWeapon 0x8D0 (55 none).
void PutAwayStuckPhone(void* me) {
    static auto putAway = game::Fn<void (*)(void*, void*)>("_ZN26CTaskComplexUseMobilePhone16RemovePhoneModelEP4CPed");
    if (!putAway || Field<int32_t>(me, 0x91C) != 330 || Field<int32_t>(me, 0x8D0) == 55 || !Field<void*>(me, kIntelligence) ||
        ActiveTask(me, 1600))  // TASK_COMPLEX_USE_MOBILE_PHONE
        return;
    putAway(nullptr, me);
    LOGI("The phone stayed in hand after a call: put away");
}

int g_lastStatus = -1;  // the status the server has of us

void SendStatus() {
    if (!net::Net().Online()) g_lastStatus = -1;
    if (!FindPlayerPed || !GetPed || !net::Net().Online()) return;
    // the server relays the players' states only to those in the game (the PC's Flow sends it the same way)
    int status = FindPlayerPed(-1) ? proto::STATUS_INGAME : proto::STATUS_MENU;
    if (status == g_lastStatus) return;
    Writer w(proto::C_STATUS);
    w.U8((uint8_t)status);
    net::Net().Send(proto::CH_RELIABLE, w);
    // playable online: the others drop what we announced before and announce their cars again (what they told before
    // our game came is not here)
    if (status == proto::STATUS_INGAME) vehicles::OnReady();
    g_lastStatus = status;
}

// The game's buttons that do not belong to what our player does: a car's pedals on foot or aboard another player's
// vehicle, a walker's sprint at a wheel. The game shows a button the frame its code asks about it (CTouchInterface::IsTouched turns the widget on),
// so one out of place means some code asked this phone's touch screen for somebody else. The players told of mixed
// buttons twice (27.11, 29.11) and which case they saw is not known: it goes to the log with who is near and in what, a
// few times a session. The widgets by the pad functions that ask them (REA: CPad::GetAccelerate 2, GetHover 2 and 3,
// JumpJustDown's sprint button 31); the pedals are a jetpack's thrust too, and a bicycle is pedalled.
void NoteMixedButtons(void* me) {
    static uint64_t checkedMs = 0, saidMs = 0;
    static int seen = 0, said = 0;
    uint64_t now = NowMs();
    if (now - checkedMs < 1000 || said >= 8) return;
    checkedMs = now;
    static auto* players = (const uint8_t*)game::Addr("_ZN6CWorld7PlayersE");
    static auto* cutscene = (const uint8_t*)game::Addr("_ZN12CCutsceneMgr10ms_runningE");
    static auto jetpackTask = game::Fn<void* (*)(void*)>("_ZNK16CPedIntelligence14GetTaskJetPackEv");
    static auto swimTask = game::Fn<void* (*)(const void*)>("_ZNK16CPedIntelligence11GetTaskSwimEv");
    void* intel = Field<void*>(me, kIntelligence);
    void* car = InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    int kind = car ? Field<int32_t>(car, 0x738) : -1;  // CVehicle's subclass: 6 a train, 9 a bike, 10 a BMX
    bool plain = ui::Shown() && players && intel && Field<float>(me, kHealth) > 0.0f && !(cutscene && *cutscene) &&
                 !Field<void*>(players, 0xE0);  // no toy flown
    bool tied = Field<void*>(me, 0x150) != nullptr;  // CPhysical::m_pAttachedTo: a ride aboard, a gunner's place
    bool aboard = plain && tied && !car;
    bool onFoot = plain && !tied && !car && !EnteringCar(me) && !(jetpackTask && jetpackTask(intel)) && !(swimTask && swimTask(intel));
    bool atWheel = plain && car && Field<void*>(car, kCarDriver) == me && kind != 6 && kind != 9 && kind != 10;
    bool pedals = ui::GameWidgetOn(2) || ui::GameWidgetOn(3), walkers = ui::GameWidgetOn(31);
    if (!(((onFoot || aboard) && pedals) || (atWheel && walkers))) {
        seen = 0;
        return;
    }
    if (++seen < 2 || now - saidMs < 20000) return;
    saidMs = now, ++said;
    char who[200] = "";
    size_t n = 0;
    CVector mine = PedPos(me);
    for (auto& [id, c] : g_copies) {
        void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr;
        if (!ped || n > sizeof who - 48) continue;
        CVector p = PedPos(ped);
        void* its = InCar(ped) ? Field<void*>(ped, kPedVehicle) : nullptr;
        n += (size_t)snprintf(who + n, sizeof who - n, " %d:%s %.0fm car status %d%s", id,
                              c.mode == Mode::OnFoot ? "foot" : c.mode == Mode::Driver ? "driver" : "passenger",
                              std::hypot(p.x - mine.x, p.y - mine.y), its ? Field<uint8_t>(its, 0x5A) >> 3 : -1,
                              its && Field<void*>(its, kCarDriver) == ped ? " at its wheel" : "");
    }
    LOGW("Buttons out of place: %s shown %s (widgets 2:%d 3:%d 31:%d); copies:%s", atWheel ? "a walker's sprint" : "a car's pedals",
         onFoot ? "on foot" : aboard ? "aboard a vehicle" : "at a wheel", ui::GameWidgetOn(2), ui::GameWidgetOn(3),
         ui::GameWidgetOn(31), n ? who : " none");
}

void Update() {
    if (!FindPlayerPed || !GetPed || !net::Net().Online()) return;
    if (g_noPlayerTargets) *g_noPlayerTargets = !net::Net().FriendlyFire();
    SendOurs();
    if (void* me = FindPlayerPed(-1)) {
        NoteMixedButtons(me);
        GroupRides(me);
        YieldClaimedSeat(me);
        KeepOnCopiedBike(me);
        PassengerShopCamera(me);
        static bool faceHeld = false;
        HoldWayfarerFace(me, faceHeld);
        PutAwayStuckPhone(me);
        copyped::KeepWalkSets();
    }
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        Copy& c = it->second;
        if (c.hasState && NowMs() - c.recvMs > kGoneMs) {
            Destroy(c);
            it = g_copies.erase(it);
            continue;
        }
        if (c.hasState) Apply(it->first, c);
        void* me = FindPlayerPed(-1);
        if (void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr; ped && me && !c.sceneHeld && c.avatar < 0) KeepApart(it->first, c, ped, me);
        if (void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr) HoldWayfarerFace(ped, c.wayfarerFace);
        ++it;
    }
}

void Draw() {
    if (!CalcScreenCoors || !GetPed || !Cfg().nameTags) return;
    // none in a scene with the bars up (a cutscene's, a mission's on the engine), as the game shows no HUD there (the PC's
    // TagAnchor): TheCamera.m_WideScreenOn (0x43)
    static auto* camera = (const uint8_t*)game::Addr("TheCamera");
    void* me = FindPlayerPed(-1);
    if (!camera || camera[0x43] || !me) return;
    // The PC's TagAnchor: only in our own area (a player inside a building stands at that interior's place, high over
    // the map, and its tag hung in the sky over a street), none over a copy hidden on our spot, over its toy while it
    // flies one (and from farther: a toy is small), within 70 m of the camera and fading over the last 20. From our
    // player's place and flat on the map before, the tag of a player on a roof a block away came and went at once.
    CVector eye = Field<CVector>(camera + 0x178 + camera[0x5F] * 0x228, 0x174);  // the active camera's source (FillAim)
    int8_t area = game::PlayerArea(me);
    auto faded = [](uint32_t argb, float a) { return (argb & 0xFFFFFF) | ((uint32_t)((float)(argb >> 24) * a) << 24); };
    for (auto& [id, c] : g_copies) {
        void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr;
        if (!ped) continue;
        void* toy = toyOf ? toyOf(id) : nullptr;
        if (Field<int8_t>(toy ? toy : ped, kArea) != area || (!toy && c.hiddenOnSpot)) continue;
        CVector at = PedPos(toy ? toy : ped);
        at.z += toy ? 0.7f : 1.1f;
        float range = toy ? 250.0f : 70.0f;
        float dist = std::sqrt((at.x - eye.x) * (at.x - eye.x) + (at.y - eye.y) * (at.y - eye.y) + (at.z - eye.z) * (at.z - eye.z));
        if (dist > range) continue;
        float alpha = dist > range - 20.0f ? 1.0f - (dist - (range - 20.0f)) / 20.0f : 1.0f;
        CVector screen;
        float w, h;
        if (!CalcScreenCoors(&at, &screen, &w, &h, false, true) || screen.z <= 0.0f) continue;
        float H = ui::ScreenH();
        // the mark of a voice heard now before the name, as the PC's tag
        std::string name = Cfg().nameTags == Config::TAGS_HEALTH ? "" : net::Net().PeerName(id);  // the bars alone (#219)
        float nameY = screen.y - ui::LineHeight(0.026f);
        if (name.empty()) {
        } else if (speaking && speaking(id)) {  // the microphone, then the name, the two centred together
            float x = screen.x - (ui::TextWidth(name, 0.026f) + ui::TalkMarkWidth(0.026f)) * 0.5f;
            x += ui::TalkMark(x, nameY, 0.026f, faded(0xFFFFDC50, alpha));
            ui::Text(x, nameY, name, 0.026f, faded(NameArgb(id), alpha));
        } else {
            ui::Text(screen.x, nameY, name, 0.026f, faded(NameArgb(id), alpha), ui::CENTER);
        }
        // its health and armour under the name, as the PC's tags show them
        float bw = H * 0.07f, bh = std::max(2.0f, H * 0.006f), bx = screen.x - bw * 0.5f, by = screen.y + H * 0.004f;
        float barsMid = by + (c.st.armour ? bh + 1 : bh * 0.5f);
        ui::Rect(bx - 1, by - 1, bx + bw + 1, by + bh + 1, faded(0xC0000000, alpha));
        // of its own full health: the bar stood full until it fell below 100 of 176 (the PC's #219)
        ui::Rect(bx, by, bx + bw * std::min(1.0f, c.st.health / copyped::FullHealth(id)), by + bh, faded(0xFFC8282D, alpha));
        if (c.st.armour) {
            by += bh + 2;
            ui::Rect(bx - 1, by - 1, bx + bw + 1, by + bh + 1, faded(0xC0000000, alpha));
            ui::Rect(bx, by, bx + bw * std::min(1.0f, (float)c.st.armour / c.armourFull), by + bh, faded(0xFFE1E1E1, alpha));
        }
        // its weapon right of the bars and its wanted stars left of them, as the PC's: the HUD's own icon of the weapon
        // in its hand (CWidgetPlayerInfo::DrawWeaponIcon of that ped: its "...icon" texture, else the fist; no use of
        // the widget itself) and the HUD's stars
        float ih = H * 0.03f, iw = ih * 47.0f / 58.0f, ix = bx + bw + H * 0.006f, iy = barsMid - ih * 0.5f;
        if (WeaponIcon) WeaponIcon(nullptr, ped, IconRect{ix, iy + ih, ix + iw, iy}, 255.0f * alpha);  // CRect: the bottom first
        if (c.st.wanted) ui::Stars(bx - H * 0.006f, barsMid - ui::LineHeight(0.02f) * 0.5f, c.st.wanted, 0.02f, (uint8_t)(255.0f * alpha));
    }
}

// where a player who left was last seen: its copy goes first in the leave, the cars' and people's heir is reckoned after it
struct LeftAt {
    bool known = false;
    Vec3 pos{};
    int8_t area = 0;
};
std::map<uint8_t, LeftAt> g_leftAt;

bool WeInherit(uint8_t leaving) {
    constexpr float kNear = 250.0f;  // the leaving game's people and cars stand within ~220 m of its player
    auto& s = net::Net();
    LeftAt at;
    if (auto it = g_leftAt.find(leaving); it != g_leftAt.end()) at = it->second;
    uint8_t heir = 0xFF;
    auto take = [&](uint8_t id, float x, float y, int8_t area) {
        if (id == leaving || area != at.area || std::hypot(x - at.pos.x, y - at.pos.y) >= kNear) return;
        if (heir != s.HostId() && (id == s.HostId() || id < heir)) heir = id;
    };
    if (at.known) {
        // ours counts while our states go out, as the others' count while theirs come in: a game that had just loaded
        // its world counted itself, the others did not, and two games kept the same things (the PC's 10.11 audit)
        if (void* me = NowMs() - g_lastStateMs < 3000 && FindPlayerPed ? FindPlayerPed(-1) : nullptr) {
            CVector p = PedPos(me);
            take(s.MyId(), p.x, p.y, game::PlayerArea(me));
        }
        for (auto& [id, c] : g_copies)
            if (c.hasState && NowMs() - c.recvMs < 3000) take(id, c.st.pos.x, c.st.pos.y, c.st.area);
    }
    if (heir == 0xFF && s.HostId() != leaving) heir = s.HostId();
    if (heir == 0xFF) {
        heir = s.MyId();
        for (auto& [id, peer] : s.Peers())
            if (id != leaving && id < heir) heir = id;
    }
    return heir == s.MyId();
}

bool OtherRidesIn(uint16_t netId, void* vehicle, uint8_t except) {
    for (auto& [id, c] : g_copies) {
        if (id == except) continue;
        if (c.hasState && NowMs() - c.recvMs < 3000 && c.mode != Mode::OnFoot && c.vehNetId == netId) return true;
        void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr;
        if (ped && vehicle && InCar(ped) && Field<void*>(ped, kPedVehicle) == vehicle) return true;
    }
    return false;
}

void Remove(uint8_t id) {
    if (auto it = g_copies.find(id); it != g_copies.end() && it->second.hasState)
        g_leftAt[id] = {true, it->second.st.pos, it->second.st.area};
    copyped::ForgetStats(id);
    g_looks.erase(id);
    g_marks.erase(id);
    auto it = g_copies.find(id);
    if (it == g_copies.end()) return;
    Destroy(it->second);
    g_copies.erase(it);
}

// The world goes: the copies with it (the game deletes them), their blips (CRadar::Initialise) and the decision maker
// (CDecisionMakerTypesFileLoader::ReStart) too. What their owners sent stays: each copy is made again in the next world.
// Our "in game" goes out again there, with G_RESYNC: the others forget what we announced and announce theirs anew (the
// PC's OnGameStarted, Peds' m_wasReady).
void OnWorldGone() {
    for (auto& [id, c] : g_copies) {
        Copy fresh;
        fresh.st = c.st, fresh.hasState = c.hasState, fresh.mode = c.mode, fresh.vehNetId = c.vehNetId, fresh.seat = c.seat;
        fresh.recvMs = c.recvMs, fresh.street = c.street;
        c = fresh;
    }
    g_decisions = -1;
    g_enterReported = nullptr, g_exitReported = false;
    g_knockSaved = -1;  // the new world's player has its own
    g_riders.clear();
    g_rideCar = -1;
    g_stealthVictim = g_stealthOwner = 0xFF;
    g_deathSent = false;
    g_shopCamera = false;
    g_lastStatus = -1;
    copyped::OnWorldGone();
}

void Clear() {
    if (g_noPlayerTargets) *g_noPlayerTargets = false;  // the game's own value outside its two-player missions
    g_leftAt.clear();
    copyped::ForgetStats(0xFF);
    for (auto& [id, c] : g_copies) Destroy(c);
    g_copies.clear();
    g_looks.clear();
    g_marks.clear();
    g_sentLook.clear();  // the next session gets it at once
    std::lock_guard<std::mutex> lock(g_keepMutex);
    g_keepValid = false;
}

void MoveTo(float x, float y, float z, int8_t area) {
    static auto getPedRef = game::Fn<int (*)(void*)>("_ZN6CPools9GetPedRefEP4CPed");
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || !getPedRef) return;
    int h = getPedRef(me);
    Cmd(0x04BB).I(area).Run();                  // SET_AREA_VISIBLE
    Cmd(0x0860).I(h).I(area).Run();             // SET_CHAR_AREA_VISIBLE
    Cmd(0x00A1).I(h).F(x).F(y).F(z).Run();      // SET_CHAR_COORDINATES
}

bool Walks(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.hasState && it->second.mode == Mode::OnFoot;
}

bool Dead(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.hasState && ((it->second.st.flags & WireOnFoot::F_DEAD) || it->second.st.health == 0);
}

uint8_t WantedOf(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.hasState ? it->second.st.wanted : 0;
}

uint64_t StateMs(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.hasState ? it->second.recvMs : 0;
}

bool StateOf(uint8_t id, float& x, float& y, float& z, int8_t& area, int& mode) {
    auto it = g_copies.find(id);
    if (it == g_copies.end() || !it->second.hasState) return false;
    const Copy& c = it->second;
    x = c.st.pos.x, y = c.st.pos.y, z = c.st.pos.z, area = c.st.area;
    mode = c.mode == Mode::OnFoot ? 0 : c.mode == Mode::Driver ? 1 : 2;
    return true;
}

uint16_t RideOf(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.hasState && it->second.mode != Mode::OnFoot ? it->second.vehNetId : 0;
}

void SetAvatar(uint8_t id, int pedHandle) {
    auto it = g_copies.find(id);
    if (it == g_copies.end() || it->second.avatar == pedHandle) return;
    Copy& c = it->second;
    void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr;
    if (c.avatar >= 0 && ped)
        if (void* clump = Field<void*>(ped, kClump)) {
            for (void* a = game::anim::First(clump); a; a = game::anim::Next(a))
                if (game::anim::Hierarchy(a) == c.avatarAnim && game::anim::Delta(a) >= 0.0f) game::anim::FadeOut(a);
            // its stance under it: a ped left with no body animation stands in the bind pose
            static auto blendById = game::Fn<void* (*)(void*, int, int, float)>(
                "_ZN12CAnimManager14BlendAnimationEP7RpClump12AssocGroupId11AnimationIdf");
            if (blendById) blendById(clump, 0, 3, 4.0f);  // the default group's IDLE_STANCE
        }
    // FREEZE_CHAR_POSITION: placed where the person stands (with no collision, that one stands in the table's edge)
    if (ped) Cmd(0x04D7).I(c.handle).I(pedHandle >= 0 ? 1 : 0).Run();
    c.avatar = pedHandle, c.avatarAnim = nullptr;
    LOGI("Player %d %s", id, pedHandle >= 0 ? "takes a script person's place" : "is itself again");
}

bool CameraNear(float x, float y, float z, int8_t area, float within, float& cx, float& cy, float& cz) {
    for (auto& [id, c] : g_copies) {
        if (!c.hasState || NowMs() - c.recvMs > 1500 || c.st.area != area) continue;
        // on foot its last state has its camera; in a car the pedestrian's offset of it is old: above the car
        Vec3 o = c.mode == Mode::OnFoot ? c.st.cam.sourceOffset : Vec3{0.0f, 0.0f, 1.0f};
        float px = c.st.pos.x + o.x, py = c.st.pos.y + o.y, pz = c.st.pos.z + o.z;
        if ((px - x) * (px - x) + (py - y) * (py - y) + (pz - z) * (pz - z) >= within * within) continue;
        cx = px, cy = py, cz = pz;
        return true;
    }
    return false;
}

bool OtherSees(float x, float y, float z, int8_t area, float within) {
    for (auto& [id, c] : g_copies) {
        if (!c.hasState || NowMs() - c.recvMs > 1500 || c.st.area != area) continue;
        const Vec3& o = c.st.cam.sourceOffset;
        const Vec3& f = c.st.cam.front;
        float dx = x - (c.st.pos.x + o.x), dy = y - (c.st.pos.y + o.y), dz = z - (c.st.pos.z + o.z);
        float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len < within && dx * f.x + dy * f.y + dz * f.z > len * 0.5f) return true;
    }
    return false;
}

bool PadOfDriver(void* car, proto::WirePad& out) {
    void* driver = car ? Field<void*>(car, kCarDriver) : nullptr;
    for (auto& [id, c] : g_copies) {
        if (!driver || c.mode != Mode::Driver || !c.hasState || c.handle < 0 || GetPed(c.handle) != driver) continue;
        out = c.st.pad;
        return true;
    }
    return false;
}

bool Live(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.hasState && NowMs() - it->second.recvMs < 1500 && it->second.handle >= 0 &&
           GetPed(it->second.handle);
}

int CarBeside(int model) {
    static auto findGroundZ = game::Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    static auto lineClear = game::Fn<bool (*)(const CVector&, const CVector&, bool, bool, bool, bool, bool, bool, bool)>(
        "_ZN6CWorld21GetIsLineOfSightClearERK7CVectorS2_bbbbbbb");
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || !findGroundZ || !lineClear || !game::ModelReady(model) ||
        !game::PoolRoom("_ZN6CPools15ms_pVehiclePoolE", game::kKeepVehicles))
        return -1;
    CVector mine = PedPos(me), p{};
    float h = Field<float>(me, kRotation);
    bool found = false;
    for (float turn : {-1.5708f, 1.5708f, 3.1416f, 0.0f, -0.7854f, 0.7854f, -2.3562f, 2.3562f}) {
        p = {mine.x + std::cos(h + turn) * 3.5f, mine.y + std::sin(h + turn) * 3.5f, 0.0f};
        bool ground = false;
        float z = findGroundZ(p.x, p.y, mine.z + 2.0f, &ground, nullptr);
        if (!ground || std::fabs(z - (mine.z - 1.0f)) > 2.0f) continue;
        p.z = z + 0.5f;
        CVector at{p.x, p.y, p.z + 0.7f};
        // a wall or a post between, or a car or a person on the spot (IS_AREA_OCCUPIED, 1 m around: not buildings, the
        // ground is one)
        if (!lineClear(mine, at, true, true, false, true, false, true, false) ||
            Cmd(0x0339).F(p.x - 1.0f).F(p.y - 1.0f).F(p.z - 0.3f).F(p.x + 1.0f).F(p.y + 1.0f).F(p.z + 2.0f).I(0).I(1).I(1).I(0).I(0).Run())
            continue;
        found = true;
        break;
    }
    if (!found) return -1;
    int car = -1;
    Cmd(0x00A5).I(model).F(p.x).F(p.y).F(p.z).Out(&car).Run();  // CREATE_CAR
    game::ModelNotNeeded(model);                                // the car holds it now
    if (car < 0) return -1;
    Cmd(0x0175).I(car).F(h * 57.29578f).Run();  // SET_CAR_HEADING
    if (int area = Field<int8_t>(me, kArea)) Cmd(0x0840).I(car).I(area).Run();  // SET_VEHICLE_AREA_VISIBLE: a stadium's arena
    return car;
}

float OthersDistance(float x, float y, float z, int8_t area) {
    float best = 1e9f;
    for (auto& [id, c] : g_copies)
        if (c.hasState && c.st.area == area)
            best = std::min(best, std::sqrt((c.st.pos.x - x) * (c.st.pos.x - x) + (c.st.pos.y - y) * (c.st.pos.y - y) +
                                            (c.st.pos.z - z) * (c.st.pos.z - z)));
    return best;
}

bool NearTheirDoor(float x, float y, float r) {
    for (auto& [id, c] : g_copies)
        if (c.hasState && c.st.area != 0 && c.street.x != 0.0f && std::hypot(c.street.x - x, c.street.y - y) < r) return true;
    return false;
}

int8_t InteriorNear(float x, float y, float z, float r) {
    void* me = FindPlayerPed(-1);
    if (int8_t area = me ? Field<int8_t>(me, kArea) : 0; area != 0) {
        CVector p = PedPos(me);
        if ((p.x - x) * (p.x - x) + (p.y - y) * (p.y - y) + (p.z - z) * (p.z - z) < r * r) return area;
    }
    for (auto& [id, c] : g_copies) {
        const Vec3& p = c.st.pos;
        if (c.hasState && c.st.area != 0 && (p.x - x) * (p.x - x) + (p.y - y) * (p.y - y) + (p.z - z) * (p.z - z) < r * r)
            return c.st.area;
    }
    return 0;
}

int CopyOf(void* e) {
    if (!e) return -1;
    for (auto& [id, c] : g_copies) {
        void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr;
        if (ped && (ped == e || (InCar(ped) && Field<void*>(ped, kPedVehicle) == e))) return id;
    }
    return -1;
}

void HoldSeatOf(void* ped, uint8_t pose) { HoldSeat(ped, pose); }

void SetSceneHeld(uint8_t id, bool held) {
    auto it = g_copies.find(id);
    if (it == g_copies.end() || it->second.sceneHeld == held) return;
    Copy& c = it->second;
    c.sceneHeld = held;
    void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr;
    if (held && ped && c.player) copyped::Drive(ped, copyped::Input{});  // its pad let go: the scene's animation plays
    if (!held) c.area = -1, c.taskMs = 0, c.weapon = -1;  // its area, its walk and its gun from its state again
    LOGI("Player %d's copy %s the cutscene", id, held ? "held by" : "let go after");
}

bool SceneHeld(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.sceneHeld;
}

bool InAvatar(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.avatar >= 0;
}

bool ThrownOut(uint8_t id) {
    auto it = g_copies.find(id);
    if (it == g_copies.end() || it->second.handle < 0) return false;
    Copy& c = it->second;
    void* ped = GetPed(c.handle);
    if (!ped || !InCar(ped)) return false;
    const Vec3& p = c.st.pos;
    Cmd(0x0362).I(c.handle).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD (feet)
    c.exitTaskMs = c.warpMs = NowMs();                          // its seat's states wait meanwhile (SitInCar)
    return true;
}

void SetSeatPose(uint8_t id, uint8_t pose) {
    if (auto it = g_copies.find(id); it != g_copies.end()) it->second.seatPose = pose <= 2 ? pose : 0;
}

bool CjLookOf(uint8_t id, uint8_t* out) {
    auto it = g_looks.find(id);
    if (it == g_looks.end() || it->second.clothes.size() != kClothesSize) return false;
    // in a skin its copy wears here: the scene's CJ is made of that skin (features/skins); a skin this game has not
    // leaves the copy CJ in its clothes, and the scene's CJ too
    if (it->second.model != 0) {
        int h = HandleOf(id);
        void* ped = h >= 0 ? GetPed(h) : nullptr;
        if (!ped || Field<int16_t>(ped, kModel) != 0) return false;
    }
    memcpy(out, it->second.clothes.data(), kClothesSize);
    return true;
}

void SetRadarArrowsHooked(bool hooked) { g_arrowHook = hooked; }

namespace {
// the vehicle's type and status byte 0x5A (5 wrecked), its subclass 0x738 (6 a train)
struct SeatPick {
    int car = -1, seat = -1;
};
SeatPick g_pick;
uint64_t g_pickMs = 0;

int NearestFreeSeat(void* car, int carHandle, const CVector& from) {
    uint16_t netId = vehicles::KnownId(car);
    int best = -1;
    float bestD = 0.0f;
    for (int s = 0, max = MaxPassengers(carHandle); s < max; ++s) {
        if (Field<void*>(car, kCarPassengers + s * 8) || PlayerInSeat(netId, s)) continue;
        float d = 1e6f;  // a seat with no door of its own (a bus's) comes last
        if (int door = TargetDoor(car, s); door >= 0) {
            CVector at = DoorPos(car, door);
            d = std::sqrt((at.x - from.x) * (at.x - from.x) + (at.y - from.y) * (at.y - from.y) + (at.z - from.z) * (at.z - from.z));
        }
        if (best < 0 || d < bestD) best = s, bestD = d;
    }
    return best;
}

SeatPick PickSeat(void* me) {
    SeatPick pick;
    CVector mp = PedPos(me);
    float bestScore = 1e9f;
    for (int h : game::PoolHandles("_ZN6CPools15ms_pVehiclePoolE")) {
        void* v = GetVehicle(h);
        if (!v) continue;
        CVector p = PedPos(v);
        float d = std::sqrt((p.x - mp.x) * (p.x - mp.x) + (p.y - mp.y) * (p.y - mp.y) + (p.z - mp.z) * (p.z - mp.z));
        // near, not wrecked, not a train (its copy is locked)
        if (d > 10.0f || (Field<uint8_t>(v, 0x5A) >> 3) == 5 || Field<int32_t>(v, 0x738) == 6) continue;
        int seat = NearestFreeSeat(v, h, mp);
        if (seat < 0) continue;
        void* driver = Field<void*>(v, kCarDriver);
        float score = d - (driver && CopyOf(driver) >= 0 ? 100.0f : 0.0f);  // another player drives it
        if (score < bestScore) bestScore = score, pick = {h, seat};
    }
    return pick;
}
}  // namespace

bool Jetpack(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.hasState && it->second.mode == Mode::OnFoot &&
           (it->second.st.flags & WireOnFoot::F_JETPACK);
}

void MakeWayFor(int model) {
    for (auto& [id, c] : g_copies) {
        void* ped = c.player && c.handle >= 0 ? GetPed(c.handle) : nullptr;
        if (!ped || Field<int16_t>(ped, kModel) != model) continue;
        copyped::SetModel(ped, 0);
        c.dressed = -1;  // its look again, in a slot of its own
        LOGI("Player %d's special character makes way for the game's", id);
    }
}

bool SeatTaken(void* car, int seat) {
    return Field<void*>(car, kCarPassengers + seat * 8) || peds::SeatClaimed(car, seat) || PlayerInSeat(vehicles::KnownId(car), seat);
}

float RotationOf(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.hasState ? it->second.st.rotation : 0.0f;
}

void (*fillCommon)(proto::WireCommon& c) = nullptr;
void* (*toyOf)(uint8_t id) = nullptr;
bool (*speaking)(uint8_t id) = nullptr;

bool ShopOfOthersCar(void* script) {
    if (!net::Net().Online() || strncasecmp((const char*)script + 0x10, "carmod", 6)) return false;
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    void* car = me && InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    void* driver = car ? Field<void*>(car, kCarDriver) : nullptr;
    return driver && driver != me && CopyOf(driver) >= 0;
}

bool PassengerShown() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me || !TargetDoor || !DoorPos || !GetVehicle || !GetPedRefFn || !net::Net().Online() || InCar(me) ||
        Field<float>(me, kHealth) <= 0.0f || EnteringCar(me))
        return false;
    CVector p = PedPos(me);
    if (OthersDistance(p.x, p.y, p.z, game::PlayerArea(me)) > 15.0f) return false;  // riding together
    if (NowMs() - g_pickMs > 250) g_pickMs = NowMs(), g_pick = PickSeat(me);
    return g_pick.car >= 0;
}

// A swimmer gets into the Skimmer, the Vortex, the Sea Sparrow or the Leviathan only from right at its door: in water the
// entry's walk to the door is a 1 ms pause that counts only within 0.5 m of it (CTaskComplexGoToCarDoorAndStandStill).
// The game's own enter key first has the swim carry the player there (CPlayerInfo::Process, REA 0x4AED98: the swim's
// target point +0x1C and 5 s for it +0x6C) and queues the entry behind the swim. The passenger button gave the entry
// alone, and in water it ended at once (the PC's #181). The same as the enter key here, for a front seat: in water the
// entry takes only the front doors. CTaskComplexEnterCarAsPassenger is 0x70 bytes here (its Clone).
static bool SwimToSeat(void* me, void* v, int seat) {
    static auto swimTask = game::Fn<void* (*)(const void*)>("_ZNK16CPedIntelligence11GetTaskSwimEv");
    static auto taskNew = game::Fn<void* (*)(size_t)>("_ZN5CTasknwEm");
    static auto enterTask = game::Fn<void (*)(void*, void*, int, bool)>("_ZN31CTaskComplexEnterCarAsPassengerC1EP8CVehicleib");
    static auto setTask = game::Fn<void (*)(void*, void*, int, bool)>("_ZN12CTaskManager7SetTaskEP5CTaskib");
    if (!swimTask || !taskNew || !enterTask || !setTask || !TargetDoor || !DoorPos || (Field<uint8_t>(me, 0x584) & 1)) return false;
    int model = Field<int16_t>(v, kModel);  // bIsStanding above: not on the bottom of the shallows
    if (model != 460 && model != 539 && model != 447 && model != 417) return false;
    void* mind = Field<void*>(me, kIntelligence);
    void* swim = mind ? swimTask(mind) : nullptr;
    int door = TargetDoor(v, seat);
    if (!swim || (door != 8 && door != 10)) return false;  // CAR_DOOR_RF, CAR_DOOR_LF
    void* task = taskNew(0x70);
    if (!task) return false;
    enterTask(task, v, door, false);  // its door as the seat, as the script's
    Field<CVector>(swim, 0x1C) = DoorPos(v, door);  // CTaskSimpleSwim::m_vecPos
    Field<uint32_t>(swim, 0x6C) = 5000;             // m_nTimeStep
    setTask((uint8_t*)mind + 8, task, 3, false);  // TASK_PRIMARY_PRIMARY
    LOGI("Passenger button in water: swimming to door %d of model %d for seat %d", door, model, seat);
    return true;
}

void EnterAsPassenger() {
    if (!PassengerShown()) return;
    void* me = FindPlayerPed(-1);
    g_pick = PickSeat(me);
    if (g_pick.car < 0) return;
    if (void* car = GetVehicle(g_pick.car); car && SwimToSeat(me, car, g_pick.seat)) return;
    Cmd(0x05CA).I(GetPedRefFn(me)).I(g_pick.car).I(10000).I(g_pick.seat).Run();  // TASK_ENTER_CAR_AS_PASSENGER
    LOGI("A passenger seat (%d) of car %d", g_pick.seat, g_pick.car);
}

void DrawRadarArrows() {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!Arrows() || !net::Net().Online() || !me) return;
    // the radar's turn: north as TransformRealWorldPointToRadarSpace has it (its cosine and sine of m_fRadarOrientation)
    V2 origin = *g_radarOrigin, north{};
    ToRadar(north, V2{origin.x, origin.y + 100.0f});
    float orientation = std::atan2(north.x, north.y);
    for (auto& [id, c] : g_copies) {
        void* ped = c.handle >= 0 && c.blip >= 0 ? GetPed(c.handle) : nullptr;
        if (!ped || Field<int8_t>(ped, kArea) != game::PlayerArea(me)) continue;
        void* e = InCar(ped) ? Field<void*>(ped, kPedVehicle) : ped;
        auto* m = Field<uint8_t*>(e, kMatrix);
        if (!m) continue;
        const CVector &p = *(CVector*)(m + 0x30), &fwd = *(CVector*)(m + 0x10);
        V2 radar{}, screen{};
        ToRadar(radar, V2{p.x, p.y});
        LimitRadar(radar);  // on the edge when farther
        ToScreen(screen, radar);
        float angle = std::atan2(-fwd.x, fwd.y) - (orientation + 3.14159265f);
        uint32_t argb = 0;
        game::CRGBA colour{};
        if (MarkArgb(id, argb)) {
            colour = {(uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb, 255};
        } else {  // the allies' blue of a friend's blip
            argb = AlliesArgb();
            colour = {(uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb, 255};
        }
        RotatingSprite(g_blipSprites + 2 * 8, screen.x, screen.y, angle, 0.65f, &colour);  // RADAR_SPRITE_CENTRE
    }
}

bool MarkArgb(uint8_t id, uint32_t& argb) {
    auto it = g_marks.find(id);
    return it != g_marks.end() && ChosenArgb(it->second, argb);
}

bool OwnMarkArgb(uint32_t& argb) { return ChosenArgb(Cfg().markColour, argb); }

uint32_t AlliesArgb() {
    uint32_t rgba = TraceColour ? TraceColour(7, 1, 1) : 0x1419C8FFu;  // HUD_COLOUR_BLUE without it
    return 0xFF000000u | rgba >> 8;
}

uint32_t NameColour(uint8_t id) {
    uint32_t argb = 0;
    if (id == net::Net().MyId() ? OwnMarkArgb(argb) : MarkArgb(id, argb)) return argb;
    return id == net::Net().HostId() ? 0xFF64B4FF : 0xFF78DC78;
}

void* NearestCopy(float x, float y, float z) {
    void* best = nullptr;
    float bestD = 1e9f;
    for (auto& [id, c] : g_copies) {
        void* ped = c.handle >= 0 ? GetPed(c.handle) : nullptr;
        if (!ped || !Field<void*>(ped, 0x20)) continue;  // m_pRwObject
        CVector p = PedPos(ped);
        float d = (p.x - x) * (p.x - x) + (p.y - y) * (p.y - y) + (p.z - z) * (p.z - z);
        if (d < bestD) best = ped, bestD = d;
    }
    return best;
}

int HandleOf(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.handle >= 0 && GetPed(it->second.handle) ? it->second.handle : -1;
}

int WeaponOf(uint8_t id) {
    auto it = g_copies.find(id);
    return it != g_copies.end() && it->second.hasState ? it->second.st.weapon : 0;
}

bool EnterAsDriver(uint8_t id, int carHandle) {
    auto it = g_copies.find(id);
    void* ped = it != g_copies.end() && it->second.handle >= 0 ? GetPed(it->second.handle) : nullptr;
    if (!ped || InCar(ped)) return false;
    StartEnter(it->second, carHandle, -1);
    return true;
}

// moved into `area` by a player: in its light, and into an interior as through its street door, the one nearest where
// that player was last seen in the street or where we stood (the PC's UseStreetDoor: the radar centres on it, a death
// inside comes back by the hospital nearest it, the shop's scripts start)
void MovedBy(const Copy* by, float x, float y, int8_t area, const CVector& was) {
    game::radar::LightArea(area, x, y);
    bool street = by && by->street.x != 0.0f;
    game::radar::UseStreetDoor(area, x, y, street ? by->street.x : was.x, street ? by->street.y : was.y);
}

namespace {
// Our CJ comes over in his vehicle (/tp, /tphere; the PC's #187, 06.12): SET_CHAR_COORDINATES carried it there as it was,
// tilted the way it drove, its middle a metre from the other player's: on a wooded slope it stood on its nose in the
// hill. The ground there is loaded first (LOAD_SCENE, as a script's move does), then the vehicle stands level and at rest
// on a free spot by the other player with room for it (its right, left, back, front, then between), facing the way that
// one faces. CColModel's bounding box at 0 and 0xC as the PC's (REA, CColModel::CColModel). False: no such spot (up in the
// air, among walls), and the move goes as before.
bool ComeOverInVehicle(void* v, const CVector& at, float heading) {
    static auto colModel = game::Fn<void* (*)(void*)>("_ZN7CEntity11GetColModelEv");
    static auto findGround = game::Fn<float (*)(float, float, float, bool*, void**)>("_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntity");
    static auto clearLine = game::Fn<bool (*)(const CVector&, const CVector&, bool, bool, bool, bool, bool, bool, bool)>(
        "_ZN6CWorld21GetIsLineOfSightClearERK7CVectorS2_bbbbbbb");
    void* col = v && Field<int32_t>(v, 0x738) != 6 && colModel ? colModel(v) : nullptr;  // a train (subclass 6) keeps to its rails
    if (!col || !findGround || !clearLine || !GetVehicleRefFn) return false;
    CVector lo = Field<CVector>(col, 0x00), hi = Field<CVector>(col, 0x0C);
    float hw = std::max(-lo.x, hi.x), hl = std::max(-lo.y, hi.y);
    Cmd(0x03CB).F(at.x).F(at.y).F(at.z).Run();  // LOAD_SCENE
    bool found = false;
    float ground = findGround(at.x, at.y, at.z + 1.0f, &found, nullptr);
    if (!found || at.z - ground > 3.0f) return false;  // the other one up in the air
    float fx = -std::sin(heading), fy = std::cos(heading), rx = std::cos(heading), ry = std::sin(heading);
    static const float kSpots[8][2] = {{1, 0}, {-1, 0}, {0, -1}, {0, 1}, {1, -1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (auto [sx, sy] : kSpots) {
        float px = at.x + rx * sx * (hw + 1.4f) + fx * sy * (hl + 1.4f), py = at.y + ry * sx * (hw + 1.4f) + fy * sy * (hl + 1.4f);
        bool ok = false;
        float z = findGround(px, py, ground + 3.0f, &ok, nullptr);
        if (!ok || std::fabs(z - ground) > 2.0f) continue;
        // nothing between the other player and the spot, and none of the vehicle's corners in a wall, a tree or a car
        // (buildings, vehicles, objects), and no car on the spot between those lines (IS_AREA_OCCUPIED, cars only)
        CVector mid{px, py, z + 1.0f}, from{at.x, at.y, ground + 1.0f};
        bool room = clearLine(from, mid, true, true, false, true, false, true, false);
        for (int c = 0; room && c < 4; ++c) {
            float cx = (c & 1) ? hw : -hw, cy = (c & 2) ? hl : -hl;
            CVector corner{px + rx * cx + fx * cy, py + ry * cx + fy * cy, z + 1.0f};
            room = clearLine(mid, corner, true, true, false, true, false, true, false);
        }
        if (!room || Cmd(0x0339).F(px - 1.0f).F(py - 1.0f).F(z - 0.3f).F(px + 1.0f).F(py + 1.0f).F(z + 2.0f).I(0).I(1).I(0).I(0).I(0).Run())
            continue;
        int h = GetVehicleRefFn(v);
        Cmd(0x00AB).I(h).F(px).F(py).F(z).Run();             // SET_CAR_COORDINATES: its wheels on the ground there
        Cmd(0x0175).I(h).F(heading * 57.29578f).Run();       // SET_CAR_HEADING: level
        Field<CVector>(v, kMoveSpeed) = CVector{}, Field<CVector>(v, 0x74) = CVector{};  // CPhysical::m_vecTurnSpeed
        LOGI("Came over in vehicle %d beside the other player (%+.0f, %+.0f)", Field<int16_t>(v, kModel), sx, sy);
        return true;
    }
    LOGI("Came over in vehicle %d: no room for it beside the other player", Field<int16_t>(v, kModel));
    return false;
}

// our CJ moved by SET_CHAR_COORDINATES in his vehicle (no room by the other player): the vehicle stands level, at rest
void LevelOwnVehicle(void* me) {
    void* v = InCar(me) ? Field<void*>(me, kPedVehicle) : nullptr;
    uint8_t* m = v && Field<int32_t>(v, 0x738) != 6 ? Field<uint8_t*>(v, kMatrix) : nullptr;
    if (!m || !GetVehicleRefFn) return;
    const CVector& f = *(const CVector*)(m + 0x10);
    Cmd(0x0175).I(GetVehicleRefFn(v)).F(std::atan2(-f.x, f.y) * 57.29578f).Run();  // SET_CAR_HEADING
    Field<CVector>(v, kMoveSpeed) = CVector{}, Field<CVector>(v, 0x74) = CVector{};
}

// A place by a player who swims, for ours to be put at (the PC's UpToSurface: /tp, /tphere, a respawn by the host). The
// game lets a person swim only within 3 m of the surface or once it touches water (CWaterLevel::GetWaterLevel with
// physicalFlags.bTouchingWater, CPed::ProcessBuoyancy): ours put by a diver walked on the sea bed as on land (the PC's
// #214, a chat of 17.12). It goes up to the surface over that place and swims there. Only by a swimmer: a dry place under
// the sea's level (a tunnel) keeps its height. mid: the body's middle; true: it went up.
bool SurfaceBy(const Copy& by, float x, float y, float& mid) {
    static auto waterLevel = game::Fn<bool (*)(float, float, float, float*, bool, CVector*)>("_ZN11CWaterLevel13GetWaterLevelEfffPfbP7CVector");
    float level = 0.0f;
    if (!by.hasState || !(by.st.flags & WireOnFoot::F_SWIMMING) || !waterLevel || !waterLevel(x, y, mid, &level, true, nullptr) ||
        level - mid <= 1.0f)
        return false;
    LOGI("By a swimming player %.1f m under the surface: put at the surface instead", level - mid);
    mid = level;
    return true;
}

// The move to that player: in a vehicle out in the street beside it (ComeOverInVehicle), else to `x, y, z` (the feet) as
// before. By a swimmer: at the surface over a diver's place, and out of any vehicle but a boat, which ComeOverInVehicle
// would set on the sea bed under it.
void ComeOver(const Copy* by, float x, float y, float z, int8_t area) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    bool swims = by && by->hasState && (by->st.flags & WireOnFoot::F_SWIMMING);
    if (float mid = z + 1.0f; swims && SurfaceBy(*by, x, y, mid)) z = mid - 1.0f;
    if (me && swims && InCar(me) && GetPedRefFn) {
        void* v = Field<void*>(me, kPedVehicle);
        if (v && Field<int32_t>(v, 0x738) != 5)  // VEHICLE_TYPE_BOAT stays under us
            Cmd(0x0362).I(GetPedRefFn(me)).F(x).F(y).F(z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD: the vehicle stays
    }
    if (me && !swims && InCar(me) && area == 0 && by && by->hasState && GetPedRefFn) {
        Cmd(0x04BB).I(0).Run();                      // SET_AREA_VISIBLE
        Cmd(0x0860).I(GetPedRefFn(me)).I(0).Run();   // SET_CHAR_AREA_VISIBLE
        if (ComeOverInVehicle(Field<void*>(me, kPedVehicle), CVector{by->st.pos.x, by->st.pos.y, by->st.pos.z}, by->st.rotation)) return;
    }
    MoveTo(x, y, z, area);
    if (me) LevelOwnVehicle(me);
}
}  // namespace

void LevelOwnVehicle() {
    if (void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr) LevelOwnVehicle(me);
}

bool UpToSurface(uint8_t by, float x, float y, float& mid) {
    auto it = g_copies.find(by);
    return it != g_copies.end() && SurfaceBy(it->second, x, y, mid);
}

bool GoTo(uint8_t id) {
    auto it = g_copies.find(id);
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (it == g_copies.end() || !it->second.hasState || !me) return false;
    const WireOnFoot& st = it->second.st;
    CVector was = PedPos(me);
    float side = net::Net().Peers().size() > 2 ? (float)net::Net().MyId() : 0.0f;  // two going at once stand apart (the PC's)
    ComeOver(&it->second, st.pos.x + 1.0f, st.pos.y + side, st.pos.z - 1.0f, st.area);  // a step aside, feet on its ground
    MovedBy(&it->second, st.pos.x + 1.0f, st.pos.y + side, st.area, was);
    LOGI("Went over to player %d", id);
    return true;
}

void BroughtBy(uint8_t from, float x, float y, float z, int8_t area) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me) return;
    CVector was = PedPos(me);
    auto it = g_copies.find(from);
    ComeOver(it != g_copies.end() ? &it->second : nullptr, x, y, z, area);
    MovedBy(it != g_copies.end() ? &it->second : nullptr, x, y, area, was);
}

bool Bring(uint8_t id) {
    void* me = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!me) return false;
    CVector p = PedPos(me);
    float side = net::Net().Peers().size() > 2 ? (float)id : 0.0f;  // two brought at once stand apart (the PC's)
    Writer w(proto::G_TELEPORT);
    w.U8(id);
    w.F32(p.x + 1.0f);
    w.F32(p.y + side);
    w.F32(p.z - 1.0f);
    w.I8(game::PlayerArea(me));
    net::Net().Send(proto::CH_RELIABLE, w);
    LOGI("Brought player %d over", id);
    return true;
}

}  // namespace coop::players

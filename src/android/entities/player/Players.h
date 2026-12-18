#pragma once
// The players on the phone: ours goes out as G_PLAYER_ONFOOT in the PC's format, the others are people of this game
// that walk where their owners are (copies).
#include <cstdint>

#include "common/api/protocol/PlayerWire.h"

namespace coop::players {

void Install();  // message handlers
void Update();   // game thread, once a frame: our state out, the copies moved
void Draw();     // the nicknames over the copies
void Remove(uint8_t id);
void Clear();
// Our status for the server, first in the frame: "in game" goes with G_RESYNC (vehicles::OnReady), which drops in the
// others' games all we announced before it; sent after this frame's announcements of a new world, it dropped them too and
// nothing announced them again (the PC's Peds::OnPreProcess sends it before any scan)
void SendStatus();
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
bool GoTo(uint8_t id);  // our player next to that player's copy (the PC's /tp); false when its place is not known
bool Bring(uint8_t id);  // G_TELEPORT: that player next to ours (the PC's /tphere, after its yes)
void MoveTo(float x, float y, float z, int8_t area);  // our player there: another's G_TELEPORT we said yes to
void LevelOwnVehicle();  // after such a move: our vehicle stands level and at rest (none: nothing)
// by that player swimming: `mid` (the middle of our body to be at x, y) up to the water's surface when it is more than 1 m
// under it, as the game lets nobody swim deeper than 3 m (the PC's #214); true: it went up
bool UpToSurface(uint8_t by, float x, float y, float& mid);
// as MoveTo, brought by that player (its G_TELEPORT): in the place's light, into an interior through its street door
void BroughtBy(uint8_t from, float x, float y, float z, int8_t area);
// From there to the nearest other player in that area (its last state, the PC's RemoteDistance); 1e9 with none
float OthersDistance(float x, float y, float z, int8_t area);
// another player is in an interior and went in by a door within r of that street point (its last place in the street)
bool NearTheirDoor(float x, float y, float r);
// The game that keeps what a leaving player's game ran (its cars, its people): the one whose player is near where it was
// last seen, the host's first, else the lowest id's; with nobody near the host's (the host leaving: the lowest id's). Each
// game reckons it alike from the last states (the PC's WeInherit). Asked after its copy went (Remove keeps its place).
bool WeInherit(uint8_t leaving);
// another player than `except` sits in that vehicle: its state says so (3 s at most), or its copy sits in it here
bool OtherRidesIn(uint16_t netId, void* vehicle, uint8_t except);
// the interior of a player (ours or another's) within r of that point, 0 none
int8_t InteriorNear(float x, float y, float z, float r);
int CopyOf(void* ped);       // the player whose copy here it is (or a car its copy drives), -1 for none
int HandleOf(uint8_t id);    // the script handle of that player's copy here, -1 when there is none
void* NearestCopy(float x, float y, float z);
// the colour a player chose for its mark (G_MARK_COLOUR), ours from coop.ini: the radar's named colours, RRGGBB as it is;
// false: none chosen
bool MarkArgb(uint8_t id, uint32_t& argb);
bool OwnMarkArgb(uint32_t& argb);
// the allies' blue of a friend's blip (CRadar::GetRadarTraceColour 7, bright, friendly): a partner's mark with none chosen
// when there are several partners, ARGB
uint32_t AlliesArgb();
// a nickname's colour in the chat (ours too): its chosen mark colour, else the host's light blue, a partner's light green
uint32_t NameColour(uint8_t id);
// The other players on the radar and the map as arrows turned with their heading, in their marks' colours (the PC's
// partner_arrow): drawn from the hook of CRadar::DrawBlips (features/waypoint), which says it is there first; their blips
// are not drawn then
void SetRadarArrowsHooked(bool hooked);
// The PC's G (Players::TryEnterAsPassenger): a passenger seat of the nearest car within 10 m (one another player drives
// first), the free one whose door is nearest. The phone has no key: SA:COOP's action button while another player is
// within 15 m of ours on foot.
float RotationOf(uint8_t id);  // that player's heading by its last state (radians), 0 for none
bool Jetpack(uint8_t id);       // its last state says it flies a jetpack
// a partner's place among the partners (the host -1, the others by id: the PC's PartnerRank)
int PartnerRank(uint8_t id);
// that seat of the car is someone's: a person in it, another game's person on its way in, another player's copy by its states
bool SeatTaken(void* car, int seat);
// the game takes that special slot: a copy wearing it goes back to CJ and gets its look again (in a slot of its own)
void MakeWayFor(int model);
bool PassengerShown();
// The mod shop's menu is the driver's (the PC's PassengerOfOther in HookScriptProcess): a passenger of another player's
// car got one too, both paid, and the copy's parts were the owner's again a moment later. True: that thread waits.
bool ShopOfOthersCar(void* script);
// app: what our in-car states add of features (features/driveby: the aim, the fire and the camera of our drive-by)
extern void (*fillCommon)(proto::WireCommon& c);
// app: what the name tags take of features: that player's RC toy here (features/rc-toys: its tag hangs over the toy it
// flies), its voice heard now (features/voice: the mark before its name)
extern void* (*toyOf)(uint8_t id);
extern bool (*speaking)(uint8_t id);
void EnterAsPassenger();
void DrawRadarArrows();  // the nearest other player's copy (a CPed with its clump), null for none
// that player's copy walks into the driver's seat of that vehicle by the game's task (its owner got into our train's
// copy there: features/trains); false when its copy is not here or sits in a vehicle
bool EnterAsDriver(uint8_t id, int carHandle);
int WeaponOf(uint8_t id);  // the weapon in that player's hands by its last state, 0 for none
bool Walks(uint8_t id);      // its last state says it walks (not at the wheel, not a passenger)
bool Dead(uint8_t id);
uint8_t WantedOf(uint8_t id);  // its wanted level by its last state, 0 for none       // its last state says it is dead
// That player's last state: its place, its area and how it goes (0 on foot, 1 at the wheel, 2 a passenger); false: none
bool StateOf(uint8_t id, float& x, float& y, float& z, int8_t& area, int& mode);
uint64_t StateMs(uint8_t id);  // when that player's last state came, 0 for none
uint16_t RideOf(uint8_t id);  // the vehicle its last state says it sits in (its network id), 0 on foot or none
// the camera of another player (its last state's) within `within` of that point in the same area: where a line of our
// person is heard by that player (ped-speech)
bool CameraNear(float x, float y, float z, int8_t area, float within, float& cx, float& cy, float& cz);
// Another player looks at x, y, z: within `within` of its camera and about 60 degrees of where it looks (its state
// carries the camera; the PC's RemoteSees). The engine's culling knows only our camera.
bool OtherSees(float x, float y, float z, int8_t area, float within);
// That player's game is in the game (its states keep coming, its copy is here): what it is given goes nowhere while it
// loads a world (the PC's CanTake)
bool Live(uint8_t id);
// the pad of another player at that car's wheel (its copy drives it here): false for none
bool PadOfDriver(void* car, proto::WirePad& out);
// that player's copy takes a script person's place and animation (our pool table's bar opponent: its second player there);
// -1 gives it back its own
void SetAvatar(uint8_t id, int pedHandle);
bool InAvatar(uint8_t id);
// A copy held by a cutscene of ours (features/host-scenes), as the PC holds the partners' copies: its owner's states do
// not move, arm or seat it and its owner's activities do not play on it meanwhile; let go, all of them come again
void SetSceneHeld(uint8_t id, bool held);
bool SceneHeld(uint8_t id);  // its copy stands in a script person's place now (its animations are that one's)
// Its owner was thrown off its bike or out of its car (an activity of a fall came): the copy out of its vehicle at its
// owner's place now, not after the wait for an exit; false: not in a vehicle here
bool ThrownOut(uint8_t id);
// A car like `model` for our player beside it (the PC's VehicleBeside): a spot 3.5 m off on its ground, nothing between
// it and the spot, no car or person there. Its script handle; -1 not now (the model loading, no room, no spot).
int CarBeside(int model);
// That player's CJ clothes (CPedClothesDesc, 0x78 bytes, from its G_PLAYER_LOOK) when it plays as CJ; false in a skin
bool CjLookOf(uint8_t id, uint8_t* out);
// That player rides a vehicle with no seat for it, tied on (features/on-cars): 0 standing, 1 on a car-like seat
// (CAR_sitp), 2 on a bench (SEAT_idle), as its owner sits there
void SetSeatPose(uint8_t id, uint8_t pose);
// that ped's seat pose aboard (CAR_sitp 1, SEAT_idle 2, 0 none), kept each frame: our own player's (features/aboard)
void HoldSeatOf(void* ped, uint8_t pose);

}  // namespace coop::players

#pragma once
// Another player's character as the PC shows it (src/client/entities/player/Players.cpp there): a CPlayerPed made in the
// second player slot, CJ in its owner's clothes, moved by the game's own player code. While the game processes it, the
// pad functions its code asks answer with its owner's sticks and buttons (the phone's pad reads the touch screen, so
// the functions themselves are hooked, not the pad's state), and this phone's touch screen and HID are off for it (what
// its code asks past the hooks would be our own input). Its owner's camera stands in ours for that code and for its
// shots. It is in CWorld::Players[1] only while it is made. Game thread.
#include <cstdint>
#include <vector>

#include "common/api/protocol/PlayerWire.h"

namespace coop::copyped {

struct Input {
    int16_t lx = 0, ly = 0;  // the left stick (-128..128) in our camera's terms: it walks where its owner walks
    // WirePad bits: B_CROSS sprint, B_SQUARE jump, B_CIRCLE fire, B_RS1 aim, B_SHOCKL crouch, B_TRIANGLE with B_RS1 the
    // other blow of a fight; kBlock (no wire bit) a fight's block
    uint16_t buttons = 0;
    // Its owner's camera for the game's code that looks, aims and fires for it (the PC's ApplyRemote gives its copy its
    // camera whole): 0 none, ours stays (it is not driven on foot); 1 its owner's; 2 its owner aims a gun along it
    // (the game's free aim). The source is an offset from its place, as its state has it.
    uint8_t view = 0;
    proto::WireCamera cam;
};
constexpr uint16_t kBlock = 1 << 15;
// app: that player's blow is on its copy as its activity (features/anims: a kick at one lying on the ground), so the copy
// is asked for no blow of its own
extern bool (*strikesByActivity)(uint8_t id);

bool Install();  // false: something it needs is missing in this build, copies stay plain people
bool Enabled();
void* Make(uint8_t id, float x, float y, float z, int* handle);  // nullptr when it cannot be made now (asked again)
void Remove(void* ped);                                            // gone from the game, its slot's data kept
void RegardAsPlayer();         // every ped type regards PLAYER2 (the copies) as PLAYER1 (the PC's copy is PLAYER1)
std::vector<void*> Copies();   // the copies of the other players now
// A PLAYER2 ped a save brought back (a copy saved in a mission's save): out of the second slot and the world as a copy
// goes. False: not such a ped (a copy of now, or no player of the second kind).
bool RemoveStray(void* ped);
void Drive(void* ped, const Input& in);                            // its pad from the next processing on
void Dress(void* ped, const uint8_t* clothes);                     // 0x78 bytes of CPedClothesDesc: rebuilt in them
float CameraOrientation();                                         // ours: the stick of a copy is turned by it
// Another body for a player's ped (a copy or our own player): a skin of the game's people, 0 for CJ (whose clothes are
// put on by the caller: Dress for a copy, CClothes::RebuildPlayer for ours). The model must be in memory.
bool SetModel(void* ped, int model);
// Its owner's stats in the PC's block (G_PLAYER_STATS: CStats::StatTypesInt, 4 bytes, StatTypesFloat; 0x4C8 bytes): put
// in for its processing (weapon skills, stamina, fat and muscle), ours back after, as the PC's ApplyRemote does
constexpr size_t kStatsBlockSize = 0x4C8;
void SetStats(uint8_t id, const uint8_t* block);
// A copy walks with its owner's body (CPlayerPed::GetDefaultPlayerMotionGroup on its stats, put in while it is processed),
// but CClothes::RequestMotionGroupAnims keeps only this game's player's walk set in memory: a fat or a muscular player
// walked like a plain CJ on the other screens. Its set is asked for too, once a second (the PC's KeepWalkSet).
void KeepWalkSets(bool now = false);  // now: at once, not a second after the last time
void ForgetStats(uint8_t id);  // 0xFF: everyone's
// Its owner's full health: 100 to 176 with the stat 24 (CStats::GetFatAndMuscleModifier), 100 with no stats yet
float FullHealth(uint8_t id);
void OnWorldGone();            // the world goes: the copies with it
// Ours in the same block; false when the game's arrays are not found
bool OurStats(uint8_t* block);
// The game's own code got a "held" from our player's fire button (CPad::GetWeapon), from its melee attack button
// (CPad::GetMeleeAttack) since the last call: our buttons for the other games' copies, without a question of ours to the
// pad (one shows the touch button it asks about). Cleared by the call.
bool TakeFireHeard();
bool TakeMeleeHeard();
// Our own player's drive-by by the gang drive-by task (features/driveby): the task aims at its point and fires at its
// rate, as for a copy, not by our pad and camera (the touch controls give it none); null when it ends
void OwnDriveBy(void* ped);

}  // namespace coop::copyped

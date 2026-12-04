#pragma once
// Zero's missions for all (G_RC, the PC's RcToys.cpp, the same message). In "Air Raid" (zero1) the host shoots Berkley's
// RC Barons from the turret on Zero's roof, in "Supply Lines..." (zero2) it flies an RC Baron, in "New Model Army"
// (zero4) an RC Goblin over the war table (area 10). As the host the phone tells which part runs (its player fixed to an
// object in zero1, its toy, CPlayerInfo +0xE0 here, in the others); as a partner it gets one of its own while the host's
// is on: a minigun beside the host's on the roof (ATTACH_CHAR_TO_OBJECT on an object out of sight, as zero1 does), an RC
// Baron on Zero's roof, an RC Goblin by the host's on the table (our CJ waits in area 10 by the host's parked one for
// its floor and collision). The camera stays on our toy (CCamera::TakeControl, its target at +0x938). The button "Get
// off" by the SA:COOP button gives our CJ back for the rest of the host's part; a partner far from the shop is brought to
// its door first. Each game tells which toy is its player's (OP_TOY), for the others' guns to spare.
// Game thread.
#include <cstdint>

namespace coop::rctoys {

void Install();
void Update();  // once a frame
void Clear();   // the session ended: our toy or turret taken away
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void OnPeerJoin();  // the newcomer hears our part again
bool OffShown();    // our toy or turret is out: the button "Get off"
void Off();
void OnPeerLeave(uint8_t id);
void* ToyOf(uint8_t player);  // that player's toy (OP_TOY), its copy here; null for none
extern bool (*missionSending)();  // as the host: our story mission goes to the others (story-sender)

}  // namespace coop::rctoys

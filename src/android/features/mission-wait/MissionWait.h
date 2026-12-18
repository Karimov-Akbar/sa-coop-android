#pragma once
#include <cstdint>
// The host's wait at a mission's start point (G_MISSION_WAIT, the PC's Missions.cpp). A PC host starts a story mission
// in a marker only once each partner stands in it too (by the partner's place, which the phone sends anyway) or its
// player says Y (the ones away are brought over, CS_FOLLOW). The phone shows that wait as the PC's partner does: a line
// at the top of the screen and the marker's area highlighted; and at the host's wait at a marker of the mission itself
// the line alone. Our player standing in one of the host's start points first (on foot, no mission anywhere) calls the
// host to come (PW_AT: its Y takes it there).
// The phone hosting waits the same way (the PC's PartnersAtMarker): its story mission's trigger of mainv1.scm
// (CPlayerPed::CanPlayerStartMission, asked by its threads) is refused while a partner stands elsewhere, the partners see
// the wait, and the round button on the right (the SA:COOP menu's too) starts it at once and brings the ones away over.
// Game thread.

namespace coop::missionwait {

void Install();
void Update();  // once a frame: the host's marker drawn, our standing in a start point told; as the host, our wait told
void Draw();    // the line (CHud::Draw)
void Clear();   // the session ended
void OnPeerJoin();     // our wait again for one new here
bool CanStartNow();    // the host waits for partners away from its start point: the menu's button
void StartNow();       // start there now: the ones away come over
// As the host, at a marker of our story mission itself (LOCATE_CHAR_..._2D/3D of our player at a drawn marker, the PC's
// ObjectiveAnswer): it counts only once a partner on its way (30-300 m off, the same area, alive) is there too, 45 s at
// most, none while the mission's clock shows or our player swims; 0 while waiting, -1 the game's own answer (host-rules asks it)
int ObjectiveAnswer(uint16_t op, const int32_t* params);
// CAN_PLAYER_START_MISSION of our main.scm's story trigger, online: true when its answer is "no" without the game's handler
// (a partner always; the host while partners away from its start point are awaited); host-rules asks it at the command
bool OwnStoryStart(void* script);
bool CanSkipGoal();  // the menu's "do not wait"
void SkipGoal();
extern bool (*hostOnMission)();               // the host's story mission runs (hostmission::Running)
extern bool (*sideThread)(const char* name);  // a side activity's script (hostmission::SideThread): no story trigger
extern bool (*sideJoined)();                  // we take part in another player's side activity (sidejobs::Joined)

}  // namespace coop::missionwait

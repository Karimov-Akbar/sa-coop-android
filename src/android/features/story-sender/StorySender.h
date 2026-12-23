#pragma once
// The phone as the host of the story (the host side of the PC's Missions.cpp): what its story mission shows goes to the
// partners in the PC's messages, as a PC host's does:
//  * its start and end (G_MISSION_START, G_MISSION_END), the reward of a passed one (G_MISSION_REWARD), the partners
//    away from it brought to it at its start, and wherever the mission moves our player behind a script's fade or a
//    cutscene (G_CUTSCENE CS_FOLLOW);
//  * its texts by their keys' hashes (G_TEXT: CMessages, the phone's take the key or the text, a cutscene's subtitles as
//    CS lines), not its help (about the host's own doing, as the PC's);
//  * its blips (G_BLIP: the radar's traces made since its start, a car or a person by its net id), its start points at
//    any time (G_CONTACTS), its destination markers (G_MARKER: CTheScripts::HighlightImportantArea), checkpoints and
//    spheres (G_CHECKPOINTS), its timers and counters (G_ONSCREEN: the timer block is the PC's, its variables put at the
//    PC's offsets by VarMap: the partner writes the values there);
//  * its script's fades and wide screen (G_FADE: CCamera::Fade, SetWideScreenOn/Off), its cutscenes (G_CUTSCENE:
//    CCutsceneMgr::LoadCutsceneData, StartCutscene, the end when it stops running);
//  * its story's variables for the PC's partners, who play their own world (G_HOST_VARS, by the PC's offsets), as a
//    partner joins or asks and after its missions, never during one.
//  * the weapons it gives and takes (G_MISSION_WEAPON: CPed::GiveWeapon, ClearWeapons, ClearWeapon from its commands),
//    its rules (G_MISSION_POLICY: the most stars, the police ignoring our player, the densities, the cities our story
//    opened), its lines (G_MISSION_AUDIO:
//    CAudioEngine's mission audio slots).
//  * its objects (G_OBJ_CREATE, SYNC, REMOVE: the mission's type made since its start, their scale, lift, collision and
//    breaking; a partner's hit, G_OBJ_DAMAGE, ours; a crate a partner takes up, G_OBJ_HOLD, rides its copy and counts as
//    our player's: PartnerHolds for host-rules).
// Game thread.
#include <cstdint>
#include <functional>

#include "common/lib/buffer/Buffer.h"
#include "shared/game/Game.h"

namespace coop::storysender {

void Install();
// app: our game's own line as it is shown (features/skins: without CJ's name where a skin says it); null: none. The line
// sent to the others is the game's own
extern const int16_t* (*shownText)(const int16_t* text, bool hosts);
void Update();  // once a frame
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
bool SharedCutscene();  // our story's cutscene plays, the partners play it too (from its start to its end)
// app: a cutscene of ours is about to load (features/host-scenes: the blocks its people and its buildings need)
extern void (*prepareCutscene)(const char* name);
void OnPeerJoin(uint8_t id);  // what runs now goes to it too
void VarsAsked();             // a partner asked for our story's variables (G_HOST_VARS, taken by host-world)
void ResendAll();             // who joined our side job gets all it shows again
bool MissionSending();        // our story mission, or our side job with others in it, goes to the others now
// our story mission took the camera (host-rules: POINT_CAMERA_AT_*, ATTACH_CAMERA_*, SET_CAMERA_BEHIND/IN_FRONT_OF_CHAR):
// a scene on the engine with the bars or the control off (the PC's g_scriptCam)
void CameraTaken();
void Credits(bool on);  // our story mission's START_CREDITS, STOP_CREDITS (host-rules): the partners' games roll them too
// our story mission's CLEAR_WANTED_LEVEL or stars of its player (host-rules): the partners by us get them too
void MissionWanted(bool clear, uint8_t stars);
void MissionTune(uint16_t tune);
// the threads our story mission started (its START_NEW_SCRIPT, host-rules): its helpers' lines, faces and animations go to
// the partners as the mission's own (the PC's MissionThread)
bool MissionThread(void* script);
void NoteMissionThread();  // our mission's PLAY_MISSION_PASSED_TUNE (host-rules): the partners hear it too
void* OurStoryMission();
// our mission's subtitle line (~z~) our subtitles off would keep from us: it goes to the partners and is not shown here
// (host-rules turns the setting on for its PRINT, the PC's forward-only)
extern bool (*forwardOnly)();
// app: a cutscene's subtitle this game has just printed itself, as host or as partner (features/mission-text)
extern void (*ownSceneLine)(const int16_t* text);
extern bool (*hostMinigame)();  // our dance or lowrider meet runs with the partners in it (minigames): its help goes to them      // our story mission's script while it goes to the partners (the host's), null for none
extern bool (*ownsJoint)();                   // our side job with others in it (side-jobs): their hits on its objects count
extern void (*partnerHit)(void* object, bool wasVisible);  // another's hit applied to our object (joint-jobs: a range's parts)
bool OwnsObject(void* object);  // one of our mission's objects it tells the others about (G_OBJ_CREATE)
// G_OBJ_HOLD from a partner (mission-objects has the message): u8 op, u16 object read, the rest in the reader
void HoldFrom(uint8_t from, uint8_t op, uint16_t id, Reader& rest);
// a partner's copy carries that object of ours (at: where the carrier stands)
bool PartnerHolds(void* object, game::CVector* at);
void OnPeerLeave(uint8_t id);   // what it carried falls where it left it
// our story mission is about to move one of the objects there before it (main.scm's own: SLIDE_OBJECT and the rest on a
// global variable, host-rules): it goes to the partners first, where their own ones stand
void AnnounceScm(int handle);
// a crane's brain moved this part of it while our player works the crane (host-rules), on a mission or not: it goes to
// the others as one of main.scm's own (their own one there follows ours), as the PC's
void AnnounceCrane(int handle);
uint16_t ObjectId(void* object);  // its network id among the objects we tell the others about, 0 for none (host-rules)
extern void* (*toyOf)(uint8_t player);  // that player's RC toy, its copy here (rc-toys: a magnet under it)
void OnPeerResync(uint8_t id);  // its game started over: our objects go again
// that script judges the partners' own part of our minigame too (minigames: LOWGAME with a partner bouncing beside us):
// its lines are not sent, the partner's game shows its own
extern bool (*partnerJudges)(void* script);
// our own side job has others in it (side-jobs): its texts, marks, markers and clocks go as a mission's, by anyone
extern std::function<bool()> sideOwning;

}  // namespace coop::storysender

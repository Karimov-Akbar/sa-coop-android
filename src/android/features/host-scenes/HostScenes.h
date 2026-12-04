#pragma once
// The host's story scenes on the phone (the PC's Missions.cpp, its partner's side):
//  * the fades to black and back of its scripts and the widescreen bars of its scenes (G_FADE); near the host our
//    player stands still while a scene plays, as the host's does;
//  * its cutscenes (G_CUTSCENE CS_LOAD, CS_START, CS_END): the phone loads the same scene from its own cuts.img
//    (CCutsceneMgr), starts it with the host's and ends it with the host's;
//  * the host's story moving its partners along (CS_FOLLOW): to the host's side, the first partner at its right hand,
//    the second at its left, the third behind it (the first side with no wall between for those two), into a free seat
//    of the host's vehicle where the move put it, or aboard its aircraft with no seat up in the air; riding with another
//    player the car brings us; into an interior with its own light and through its street door;
//  * skipping a cutscene, ours as the host or the host's here, takes everybody (CS_SKIP_VOTE, CS_SKIP_STATE): the
//    game's skip button only votes, the host skips once all players in its world said yes.
// Game thread.

namespace coop::hostscenes {

void Install();
void Update();  // once a frame: a cutscene loaded here starts once the host's has started, ends after the host's
void Clear();   // the session ended: our cutscene cleared, the screen and the control given back
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void Draw();    // the skip vote's line
// another player wants to skip the cutscene and we have not said yes: the button "Keep watching" (our yes is the
// game's own skip button)
bool SkipAsked();
bool HostSceneHere();
bool Watching();  // the host's scene camera shows here (the PC's SceneWatched)
// app: the scene's CJ made of a skin (features/skins), for the second CJ's look at the people of the scene
extern void* (*sceneHero)();
// app: our story's cutscene runs and the partners play it too (story-sender): their copies are held on their ways here
extern bool (*sharedCutscene)();
// A cutscene of ours is about to load: the animation blocks its partners' acts and its animated buildings need
void PrepareScene(const char* name);  // the host's cutscene loads or plays here (its CJ is the host)
void KeepWatching();
// the host's move of its partners: aboard a vehicle with no seat, true when the vehicle brings us (features/aboard)
extern bool (*onHostMove)(bool indoors, bool toStart);
// ... the host's aircraft where its mission put it, no seat for us up in the air: aboard it (features/aboard)
extern bool (*boardHostAircraft)(void* vehicle);
// ... the partners' car of "Reuniting the Families" (features/gunner): everybody out of it to the host on foot
extern bool (*partnersCar)(void* vehicle);
// ... we left our own car by the host's full vehicle: a new one there (features/host-mission)
extern void (*forgetOwnRide)();

}  // namespace coop::hostscenes

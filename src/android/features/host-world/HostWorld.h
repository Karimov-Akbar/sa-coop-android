#pragma once
// The host's story on a phone partner (the user's choice of 22.11, "the host's world converter"). The PC's partner plays
// in the host's loaded save; the phone's script is another (mainv1.scm), and a PC save does not load in it. The phone
// takes the story's variables of the host's save instead: the second block of a PC save holds the scripts' variables at
// their offsets (CTheScripts::Save), and VarMap.cpp (tools/scm_map.py) tells where the phone's script has each of them.
// Values only: a variable holding a thing of the host's world (a car, a blip, a pickup) means nothing here.
//
// The phone's own values are kept and come back when the session ends. A save the phone makes meanwhile (the pause's
// too) holds the host's values, as the PC's partner's save holds the host's world (the user's choice of 25.11; till then
// it held our own, and a partner's save of a new game was named "In the Beginning").
// A host that plays on a phone sends its values itself (G_HOST_VARS, by the PC's offsets as well). The mission flag's
// variable ($ONMISSION) stays ours, and values wait while a mission of ours runs (a side job reads them every frame).
// Game thread.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace coop::hostworld {

void Install();
void Update();  // once a frame: the host's world asked for and taken on
void Clear();   // the session ended: our own values back
void AskSoon();  // the host's mission ended: its progress is in its world a while later
// A partner's save now holds the host's world (game::overlay::coopSave): the host's story lies on ours, and the save gets
// the host's threads of the story too (StoryThreads.h). Its name: the host's last mission's GXT key, from its save (empty:
// not known).
bool CoopSave();
const char* HostKey();
// A value our own world changed for good during the session (a purchase of ours: its for-sale pickup and its buying
// thread are gone with it): ours at the session's end, not the one from before the session
void KeepOwn(uint16_t offset, int32_t value);
// app: hostmission::MissionWeaponUnder (a mission's gun is not ours to keep), hostmission::Running (no rollback during
// the host's mission)
extern void (*missionWeaponUnder)(int& type, int& ammo);
extern bool (*hostMissionRuns)();
// we are the host on the phone and a partner asks for our story (G_HOST_VARS): the app hands it to story-sender
extern std::function<void()> onAsk;
// our story's variables were written here (the host's taken on, ours back, a save of ours loaded): what reads them
// for changes of its own player's (the export list) starts over from them
extern void (*onWritten)();
// app: the names of the host's garages, in the order of its save (features/garages)
extern void (*hostGarages)(std::vector<std::string> names);
// app: the host's cutscene loaded or playing here (host-scenes): a new game's intro on a partner ends only after it, its
// cutscene clear, camera and fade would have cut the host's
extern bool (*hostSceneHere)();
// app: missionwait::CanStartNow (as the host we stand in a start point and wait for a partner: no mission is right)
extern bool (*waitsForPartners)();

}  // namespace coop::hostworld

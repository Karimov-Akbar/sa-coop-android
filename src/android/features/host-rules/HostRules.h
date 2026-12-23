#pragma once
// The phone hosting the story: its mission's commands watched as the PC host's game watches its own (the PC's Missions.cpp
// command watch and MissionRules.cpp). The game runs a command through its table of handlers by hundreds
// (CRunningScript::ProcessCommandsNToM, 0x81D8E8 in 2.11.311, an ABS64 relocation each, which game::Hook redirects): each
// handler runs as before, and after it, while our story mission goes to the others (story-sender):
//  * what the partners repeat goes to them: the face's talk (G_MISSION_FACE), the heads' turns (G_MISSION_LOOK_AT), the
//    car doors (G_CAR_DOOR, again for a copy made anew), the animation files kept (G_MISSION_IFP), a person let through
//    an object (G_PED_NO_COLLIDE), the SAM sites, the darkness, the fire's harm and the siren (G_MISSION_ENV), its effects
//    (G_MISSION_FX), its commands on a partner's car (G_VEH_SCRIPT);
//  * on a mission or not, the ropes of our vehicles (a helicopter's winch) and of the cranes' parts the others follow,
//    with their length (G_MISSION_ENV ENV_ROPE), and the parts a crane's brain moves while our player works it;
//  * its questions about its player hold for the partners too: IS_PLAYER_TARGETTING_CHAR and _ANYTHING by what they aim
//    at (G_PLAYER_AIM), HAS_CHAR_BEEN_DAMAGED_BY_CHAR and HAS_CAR_BEEN_DAMAGED_BY_CHAR by whose hit came last (entities),
//    IS_CHAR_SHOOTING and IS_CHAR_SHOOTING_IN_AREA asked again with $PLAYER_ACTOR standing for each partner's copy;
//    "Home Invasion"'s noise full in a partner's game wakes the colonel here (G_NOISE); a crate a partner carries is our
//    player's (IS_CHAR_HOLDING_OBJECT, LOCATE_CHAR_ON_FOOT_OBJECT_3D) and "Home Invasion"'s truck takes it from its carrier;
//    the single lines of some missions go for the partner who stands there (kSpots, by their places in mainv1.scm).
// For every script, as the PC's command watch: LOCATE_CHAR_..._2D/3D of a person not there, GET_CHAR_IN_CAR_PASSENGER_SEAT
// of an empty seat and PLAY_OBJECT_ANIM of an object not there are answered without the crash they make; online, R3's
// job button does nothing for a player riding beside the driver, COPCAR's criminals do not die in their seats, and no
// script lets a player go or takes a copy out of its car; APGATE opens the airport gates for the other players too.
// Game thread.
#include <cstdint>

#include "shared/game/Game.h"

namespace coop::hostrules {

void Install();
void Update();  // once a frame: the car doors again for copies made anew, our ropes
void OnPeerLeave(uint8_t id);
void Clear();
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void* RunningScript();
bool ForwardOnly();  // our mission's subtitle line goes to the partners only (subtitles off here)  // the script whose command the game runs now (CRunningScript*), null outside the scripts
extern bool (*missionSending)();  // our story mission or the side job we lead goes to the others (story-sender)
// a LOCATE of our player at its mission's marker: 0 while partners on their way are awaited there (mission-wait), -1 not
extern int (*objectiveAnswer)(uint16_t op, const int32_t* params);
// after a command of any script ran, online (its handler done; ip its parameters): the contest's triathlon line
extern void (*afterCommand)(void* script, uint16_t op, const uint8_t* ip);
// our side job with others in it (joint-jobs): its script watched, a variable set for one command, the answer, after it
extern bool (*jointWatched)(void* script);
extern int32_t* (*jointBefore)(void* script, uint16_t op, const uint8_t* ip, int32_t& was);
extern int (*jointAnswer)(void* script, uint16_t op);
extern void (*jointAfter)(void* script, uint16_t op, const uint8_t* ip);
extern bool (*tableBusy)();  // at another player's pool table, or waiting for its bet (pool): our table's own game is off
// a partner's copy carries that object of our mission (story-sender: G_OBJ_HOLD); at: where the carrier stands
extern bool (*partnerHolds)(void* object, game::CVector* at);
// our story mission is about to move this object in a global variable (story-sender: one of main.scm's own goes first)
extern void (*scmObjectMoves)(int handle);
// a crane's brain moved this part of it while our player works the crane (story-sender: main.scm's own, followed there)
extern void (*craneMoves)(int handle);
// our story mission's CLEAR_WANTED_LEVEL (clear) or ALTER_WANTED_LEVEL(_NO_DROP) of its player (stars, bit 7 no drop):
// the partners by us get it too (story-sender's rules)
extern void (*missionWanted)(bool clear, uint8_t stars);
extern void (*missionTune)(uint16_t tune);  // our mission's PLAY_MISSION_PASSED_TUNE (story-sender)
extern void (*cameraTaken)();               // our mission's command took the camera (story-sender)
extern void (*credits)(bool on);            // our mission's START_CREDITS, STOP_CREDITS (story-sender)
extern bool (*missionThread)(void* script);  // a thread our story mission started (story-sender)
extern void (*noteThread)();                 // our mission (or its thread) started a thread (story-sender)
extern bool (*joinedValet)();                // we joined another's valet shift (side-jobs)
// CAN_PLAYER_START_MISSION of our story trigger answered "no" without the game's handler (mission-wait: OwnStoryStart)
extern bool (*ownStoryStart)(void* script);
extern void* (*storyMission)();  // our story mission's script while it goes to the partners (story-sender), null for none
// the network id of our mission's object the others follow (story-sender), 0 for none: a rope on it goes to them
extern uint16_t (*objectId)(void* object);

}  // namespace coop::hostrules

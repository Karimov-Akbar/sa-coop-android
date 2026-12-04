#pragma once
// Fires, explosions, projectiles, water cannons and the police helicopter's gun between the games (the PC's Fire.cpp,
// the same messages):
//  * G_FIRE: a fire on our player, our person or car (a molotov's, a flamethrower's, a burning car) and the fires of our
//    story mission or the side job we lead are lit on the others' copies or at the spot, never spread there and go
//    out with ours; a copy our player puts out puts the owner's out (FIRE_OUT). Without friendly fire another's fire
//    lights nothing on our player: one their copy started, one spread from such, one in a copy's flamethrower's reach.
//  * G_EXPLOSION: a blast goes off in the game that set it off, the others set off the same one in the name of their
//    copy of its creator; a blast of another game's copy is left out here.
//  * G_PROJECTILE: what our player throws or fires flies in the others' games from the same spot at the same speed; a
//    copy's own throw is left out (RemoveNotAdd too); each detonator sets off its own satchel charges.
//  * G_WATER_CANNON, G_HELI_SHOT: a fire truck's jet and a police helicopter's rounds from the copies.
// Game thread.
#include <cstdint>

#include "shared/game/Game.h"

namespace coop::fire {

void Install();
void Update();  // once a frame: the others' jets, our fires out (every 200 ms)
void OnPeerJoin();
void OnPeerLeave(uint8_t id);
void Clear();
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
extern bool (*missionSending)();  // our story mission or the side job we lead goes to the others (story-sender)
extern void (*onRound)(const float* start, const float* end);  // each FireOneInstantHitRound of this game (shots)
// app: where our passenger's lean-out shoots, while it does (features/driveby): the way of its heat-seeking rocket
extern bool (*windowAim)(game::CVector& dir);

}  // namespace coop::fire

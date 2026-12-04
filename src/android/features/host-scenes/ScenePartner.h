#pragma once
// The second CJ held along his way in the host's cutscene as the PC holds him (the PC's features/story/cutscene-partner,
// ScenePartner.cpp: HoldWay, HoldMoving, Live): put on the way every frame, stepping with CJ's walk of the cutscene clips
// as fast as the way goes, the game's small turning steps on the spot, his heading eased in and out, the clips of CJ
// listening when he stands, the head turned to whoever of the scene talks, a raised brow at a new voice and gum now and
// then, empty hands, lit like the scene's CJ. Game thread.
#include "shared/game/Game.h"

namespace coop::hostscenes::partner {

struct Walker {
    game::CVector feet;
    float heading = 0, speed = 0;  // m/s of the way
    int turning = 0;               // turning on the spot: 1 to the left, -1 to the right
};

// The blocks the scene's acts need and the map's animated objects' of the scene: the game streams no IFP while a
// cutscene runs. Before the cutscene's own streaming.
void Prepare(const char* cutscene);
// The clips are in this game (the walk and two standing ones at least): Hold can hold
bool CanHold();
// That ped (our player or another player's copy) on its way this frame, the scene's clock in ms; false: this game has no
// clips (the caller places our player its plain way, and leaves the copies to their states)
bool Hold(void* ped, const Walker& w, const char* cutscene, float clockMs);
void UpdateTalk();  // every frame a cutscene runs: who of the scene talks
void ReleaseAll();  // the scene is over: the held peds as they were (their gun back, their own light)
extern void* (*sceneHero)();  // features/skins: the scene's CJ made of a skin, null when it is CSPLAY

}  // namespace coop::hostscenes::partner

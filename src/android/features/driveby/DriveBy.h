#pragma once
// Our own drive-by as a passenger, as the PC's passenger aims out of the window with its look button and fires. The
// game's own passenger buttons (widgets 16 and 17, bottom left) fire nothing in another player's car (25.11): our CJ
// leans out by the game's gang drive-by task (copyped::OwnDriveBy: at its point and at its rate, not by our pad). Since
// 04.12.2026 by taps: a tap on a window's button shoots out of it at the nearest person or car there (aiming only with
// none) till another tap, held it shoots as long as it is held; a tap on a person or a car shoots at it, a tap elsewhere
// and a finger on the screen while it shoots give a free sight. SA:COOP's own button by the right thumb only where the
// game shows neither (our seat's side). Our passenger state carries the aim, the fire and the camera,
// and the copies do the same (the PC's ApplyRemote, the phone's DriveByAsOwner). Any instant-hit gun and the rocket
// launchers, as the PC's passenger has; a tap on the HUD's weapon takes the next one of them (in a car the game changes
// no weapons). Game thread.
// The manual drive-by (06.12.2026, as the Manual Driveby mods of the mobile game): the swap-gun button in a car (ours as
// a passenger as above, or our own car's wheel with an SMG, online or not) leans CJ out to shoot where the camera looks,
// the screen's middle, while a window's button is held; the follow camera turns under a finger. Its driver's state
// carries L2 or R2 as the PC's driver does.
#include "common/api/protocol/PlayerWire.h"
#include "shared/game/Game.h"

namespace coop::driveby {

void Install();
bool Shown();          // a passenger with a gun that shoots from a car: the game's two buttons of a passenger work
bool ButtonShown();    // ...and the game shows none of them: our own button
void OwnButton(int id, bool down);  // Android's UI thread: a finger on SA:COOP's own button, down or lifted
bool Active();                      // it shoots or aims from a window, or waits for one there (the button lit)
bool Touch(int type, int id, float x, float y);  // Android's UI thread: a finger on the window buttons or the screen
void Update();         // once a frame
void Fill(proto::WireCommon& c);  // our state in a car: the aim, the fire, the camera while it shoots
void Draw();           // the crosshair while it shoots
// Our CJ tied on a boat or in a pickup's bed (features/aboard) has the manual drive-by's button too: it gives him the
// gun's view, aimed and fired by the game on foot
extern bool (*aboardGun)();
extern void (*onAboardGun)();
bool AimDir(game::CVector& dir);  // where our lean-out shoots, while it does (features/fire: a rocket with no way of its own)

}  // namespace coop::driveby

#pragma once
// The windows' preview (the PC's features/anims/AnimPreview): our CJ playing the chosen animation (for a pair the
// nearest other player's CJ facing him), or a ped model standing (the skins' window), in a picture of its own that the
// window draws (ui::Image) and the finger turns. Game thread.
#include <cstdint>

#include "features/anims/EmoteList.h"

namespace coop::anims {

void InstallPreview();  // its drawing goes after the game's own pictures of the frame (CMirrors::BeforeMainRender)
void PreviewUpdate();   // once a frame: a picture nobody asks for any more is let go
// what to show, asked every frame the window draws it (pixels: how big it shows the picture)
void PreviewEmote(const Emote* e, float pixels);  // null: our CJ standing
void PreviewModel(int model, float pixels);       // that ped model standing
// The cheats' showroom: that vehicle model in those colours (CarVariation) turning on a studio's floor, its reflection
// in it; the picture w x h pixels as the window shows it (twice as wide as tall at most), the vehicle within fitX, fitY
// of its half sizes from the picture's middle, whole from any side
void PreviewVehicle(int model, const uint8_t colour[4], float w, float h, float fitX, float fitY);
// a thumbnail of that vehicle model in the same studio (an RwTexture twice as wide as tall), null until it is drawn:
// asked every frame it is shown, the first asked drawn first, one a frame (its model loaded for it and let go after)
void* PreviewThumb(int model);
int CarVariations(int model);                            // the model's colour variations (carcols), 0-8
void CarVariation(int model, int which, uint8_t colour[4]);  // their colours, the four of the game's palette
void PreviewHide();                               // the window closed
void* PreviewTexture();                           // the picture (an RwTexture), null until it is drawn
void PreviewTurn(float radians);

}  // namespace coop::anims

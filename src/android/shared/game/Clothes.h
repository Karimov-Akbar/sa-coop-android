#pragma once
// CJ's clothes of another game (a player's look, G_PLAYER_LOOK, and a host's mission dress, G_MISSION_LOOK: CPedClothesDesc,
// 10 model keys then 18 texture keys) are put on here by the game's own builder, which trusts them. A piece this game
// lacks (a PC player's clothes mod, another version) crashed it: CClothesBuilder::GetClothesTexture finds a texture key's
// name in clothesIDs and, with none found, gave strlen a null pointer; CClothesBuilder::RequestGeometry looks a model key
// up in player.img (CDirectory::FindItem of the key with ".DFF") and streamed whatever its stack held for an offset and
// a size when it was not there (REA's decompile of 2.11.311). Such pieces are taken off first. Game thread.
#include <cstdint>

namespace coop::game::clothes {

constexpr int kModelKeys = 10, kTextureKeys = 18, kKeys = kModelKeys + kTextureKeys;

bool HasTexture(uint32_t key);  // clothesIDs has it (0: none worn, always)
bool HasModel(uint32_t key);    // player.img has its .dff (0: none worn, always)
// The pieces this game lacks taken off (keys: the description's first 28 words): an accessory both its model and its
// texture (eClothesModelPart 5-9 with eClothesTexturePart 13-17), a tattoo (textures 4-12) its texture. How many were;
// -1 when the body itself is one of them (models 0-4, textures 0-3: torso, head, hands, legs, shoes): such a look is not
// put on at all (CJ with no torso or legs), the keys are left as they came.
int TakeOffUnknown(uint32_t* keys);

}  // namespace coop::game::clothes

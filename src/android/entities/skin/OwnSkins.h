#pragma once
// The mod's skin packs and the player's own skins on the phone (the PC's entities/skin, OwnSkins.cpp there): the packs the
// patcher put into the APK (assets/coop/skinpacks/<pack>/, tools/android_patch.py --skinpacks), the same folders in the
// phone's coop folder (files/coop/skinpacks/<pack>/ over the APK's, own skins in files/coop/skins), each loaded when first
// needed into a model number this game leaves free. The other games know one by its key (G_PLAYER_LOOK): "name" of an
// own skin, "pack/name" of a pack's. A game with the same files shows it, one without the game's ped of that name, else
// CJ in his clothes. Game thread.
#include <string>
#include <vector>

namespace coop::skin {

// the own skins (a .dff with a .txd of the same name), by name in lower case, sorted; read anew when fresh
const std::vector<std::string>& OwnNames(bool fresh = false);
// the packs' skins as "pack/name", read with OwnNames
const std::vector<std::string>& PackSkins();
// the model that skin is in, loaded now when it is not; -1: no such skin, or it would not load (why says why)
int OwnModel(const std::string& key, std::string* why = nullptr);
// the key of the skin loaded in that model, empty when it is none
std::string OwnName(int model);
// a model number given to such a skin (loaded or not): never asked of the streaming, it has nothing in the game's files
bool IsOwn(int model);
// the game's ordinary ped of that name (peds.ide, 7-288; a pack's skin by the name after its pack), -1: none
int StandardModel(const std::string& key);
// the skins no ped wears are taken out of memory, all but keep and keep2 (the one a window shows): three frames on
// (Tick), for the frame being drawn may hold their textures
void LetUnusedGo(const std::string& keep, const std::string& keep2 = "");
void Tick();  // once a frame, game thread

}  // namespace coop::skin

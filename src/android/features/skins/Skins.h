#pragma once
// Our CJ in a skin of the game's people, of the mod's skin packs or of the player's own (the PC's F4, features/skins
// there): the chosen one stays in coop.ini and is put on again when a loaded game makes the player CJ once more. The
// others see it: our look (G_PLAYER_LOOK, entities/player) sends our model, and a pack's or an own skin's key
// (entities/skin). Game thread.
#include <cstdint>
#include <string>
#include <vector>

namespace coop::skins {

std::string WhyNot();  // empty: our CJ can change now, else why not (in a car, a cutscene, the game holds him)
void Wear(int model);  // 0: CJ himself; put on once its model is in memory (Update)
// a skin of the packs ("pack/name") or an own one ("name"): loaded now and put on (Update); empty, else why not
std::string WearKey(const std::string& key);
int Worn();               // our player's model now, 0 CJ
std::string WornKey();    // the key of the pack's or own skin our player wears, empty for none
void Update();            // once a frame

// The skins window's packs: their folders in the PC's order, a title over each, their skins' keys in name order
std::vector<std::string> Packs();
std::string PackTitle(const std::string& folder);
std::vector<std::string> SkinsOf(const std::string& folder);  // "" for the own skins (coop/skins)
std::string ShownName(const std::string& key);                // as the game's are shown: the name in capitals
void Rescan();       // the folders read anew (the window opens)
// the skins no ped wears out of memory, but the one the window shows (empty: the window closed); it stays when a skin is
// put on meanwhile too
void LetUnusedGo(const std::string& shown = "");

// The cutscene's CJ made of the skin the story's CJ wears (SceneSkin.cpp): ours in our own cutscenes, the host's in the
// host's cutscene here
void InstallScenes();
void UpdateScenes();               // once a frame
extern bool (*hostSceneHere)();    // features/host-scenes: the host's cutscene loads or plays here
int SceneCjModel();                // the skin the cutscene's CJ is made of, 0: CSPLAY stays
void* SceneHero();                 // the cutscene's CJ made of the skin now, null: none (CSPLAY)

// The skin's voice in a cutscene (SceneVoice.cpp): the scene's track with CJ's lines in a woman's or a man's voice
void InstallVoice();
// ... and in the story's lines and the people's speech (StoryVoice.cpp)
void InstallLines();
void UpdateLines();          // once a frame: whose voice the lines loaded now get
void HostLine(int sample);   // a line of the host's mission loads here (mission-speech): the host's skin says it
bool SceneVoiceOn();         // the cutscene that plays here has a skin's voice in place of CJ's
// A subtitle as it is to be shown: without CJ's name in a scene the skin's voice plays, or in a dialogue line of the
// story (hosts: a line of the host's game) while the skin's lines play; null: it was his name alone, show nothing
const int16_t* ShownLine(const int16_t* text, bool hosts);

}  // namespace coop::skins

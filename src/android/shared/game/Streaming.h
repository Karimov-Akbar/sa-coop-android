#pragma once
// Models for the mod's own peds and vehicles through CStreaming itself, as the PC's client does (RequestCopyModel). Not
// REQUEST_MODEL of the mod's script: that command lists the model under its script in CScriptResourceManager, the
// phone's game saves that list whenever it pauses (a dialog on top is enough), and our script's address written into
// the save made the next save after its load crash in CScriptResourceManager::Save (22.11.2026, slot 10 left empty).

namespace coop::game {

bool ModelLoaded(int model);
bool ModelReady(int model);   // loaded, else asked for (it comes in a few frames; ask again until then)
void ModelNotNeeded(int model);  // the game may unload it again
// Asked for as a mission's: with more than twelve vehicle models in memory the game unloads one nothing uses
// (CStreaming::RemoveLoadedVehicle), unless the game or a mission requires it, and KEEP_IN_MEMORY is neither. True when
// the flag is ours to take back with LetModelGo (a script had not required the model already).
bool HoldModel(int model);
void LetModelGo(int model);  // CStreaming::SetMissionDoesntRequireModel
// the world goes: the models ModelReady held as a mission's went with it (CStreaming::ReInit takes every such flag back)
void ModelHoldsForgotten();
// A special character (models 290-299: Sweet, Smoke, Ryder...) by its file's name (the PC sends it, G_PED_CREATE): asked
// of its slot (CStreaming::RequestSpecialModel) when the slot holds another, true once it is in memory. The name is
// checked first (letters, digits, '_', up to 15): it comes from the network.
bool SpecialReady(int model, const char* name);
// A special character for another game's person or player by its name (the PC's Peds::SpecialModelFor): the slot that
// holds it already, else it is asked for in a slot nothing holds or waits for (from 299 down), never one the game uses
// (a script's or a cutscene's character would be deleted under its ped). The model's number once it is in memory, -1
// meanwhile or for a name this game's archives lack (another player's mods). The name is checked first (letters, digits,
// '_', up to 15): it comes from the network.
int SpecialModelFor(const char* name);
// the game asks for another character in a slot (CStreaming::RequestSpecialModel): what the slot held is no longer ours
void SpecialTaken(int model);
// a copy wears that special model now: ours no more (its reference keeps it, it goes with the last one; asked for for good,
// the ten slots were full after ten names: the PC's SpecialWorn)
void SpecialWorn(int model);
// that special slot holds the character of that name
bool SpecialHolds(int model, const char* name);
// The file's name a special slot was last asked to hold (every CStreaming::RequestSpecialModel tells it, SpecialNamed):
// the others make our person in that slot by it, the slot's number is this game's alone. Empty: never asked for.
void SpecialNamed(int model, const char* name);
const char* SpecialName(int model);
// The game has a model of that number (CModelInfo::ms_modelInfoPtrs, 20000 of them)
bool ModelExists(int model);
// Its kind (CBaseModelInfo::GetModelType): 1 atomic, 3 timed, 4 weapon, 5 clump, 6 vehicle, 7 ped, 8 lod; 0 none
int ModelType(int model);

}  // namespace coop::game

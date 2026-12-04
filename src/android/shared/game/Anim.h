#pragma once
// Views over the mobile build's animation system (the PC's shared/game/Anim.h): CAnimBlendAssociation (a playing
// instance), CAnimBlendHierarchy (an animation of CAnimManager::ms_aAnimations) and CAnimBlock (an IFP file). An
// animation goes between games by names: its block's (BlockKey: FNV-1a of the lower case name, as the PC's) and its own
// (NameKey: CKeyGen::GetUppercaseKey, CAnimBlendHierarchy's first field); the indices are each game's own.
// This build's layout (CAnimBlendAssociation::SetCurrentTime, RpAnimBlendClumpGetMainAssociation, features/anims): an
// association's list link 0x08, group 0x1A, hierarchy 0x28, blend amount 0x30, delta 0x34, time 0x38, speed 0x3C, its
// animation's number 0x44, flags 0x46; a hierarchy 0x28 bytes, its length at 0x18; a block 0x20 bytes, its name at 0,
// loaded 0x10, its first animation 0x14 and their number 0x18. An IFP is model 25575 + its block in CStreaming. The
// groups (CAnimManager::ms_aAnimAssocDefinitions) and their animations' numbers are the PC's: 118 of the same names,
// blocks and sizes. Game thread.
#include <cstdint>

namespace coop::game::anim {

constexpr uint16_t F_LOOPED = 0x2, F_AUTO_REMOVE = 0x4, F_PARTIAL = 0x10, F_SECONDARY = 0x1000, F_BLOCK_REFERENCED = 0x4000,
                   F_INDESTRUCTIBLE = 0x8000;

bool Init();  // false: a function of the game is missing (nothing below works then)

void* First(void* clump);  // RpAnimBlendClumpGetFirstAssociation, null for none
void* Next(void* a);
void* Hierarchy(void* a);
float& Amount(void* a);
float& Delta(void* a);
float Time(void* a);
float& Speed(void* a);
uint16_t& Flags(void* a);
int16_t Group(void* a);  // its animation group (0x1A), -1 for one blended by name
int16_t Id(void* a);     // its animation's number (0x44, CAnimBlendAssociation::Init), the PC's AnimationId
void SetTime(void* a, float t);  // CAnimBlendAssociation::SetCurrentTime
void FadeOut(void* a);           // blended out and deleted once out

float Total(void* h);  // the animation's length
uint32_t NameKey(void* h);
// The animation moves the legs (a hip, a knee, an ankle or a foot: bones 41-44 and 51-54), by its sequences' bone tags:
// a crate's carry (CRRY_PRTIAL) and the like move the arms and the spine alone, and a body left with nothing else stands
// in the bind pose. One of an old IFP with no tags counts as moving them; one with no sequences moves nothing.
bool MovesLegs(void* h);

uint32_t BlockKeyOf(int block);
int BlockByKey(uint32_t key);  // -1: no block of that name here (an IFP this game has not)
const char* BlockName(int block);
bool Loaded(int block);  // the IFP block is in memory (its own flag: ped.ifp is not loaded through CStreaming)
// A walk set (CAnimManager::ms_aAnimAssocGroups, 0x20 each: its block 0, its associations 8) ready to walk with: its
// associations made and its IFP block in memory (asked for while it is not): a walk of a block not loaded crashed
// CPed::SetMoveAnim (the PC's WalkGroupReady)
bool GroupReady(int group);
// a walk set of ped.ifp (the PC's PedWalkGroup): a skin's own (peds.ide's walk) the player's model keeps; a set of
// another file (a skater's) comes and goes with its model
bool PedWalkSet(int group);
bool Locate(void* h, int& block);  // the IFP block that animation is of; false for one outside them (a cutscene's)
void* Find(int block, uint32_t key);  // that animation; null while its IFP loads (asked for here) or for none such
// a block the mod loads itself (an animation pack): not in the game's IMG, never asked of CStreaming (its entry there
// has no file)
void MarkOwn(int block);
bool Own(int block);
// CAnimManager::BlendAnimation(clump, hierarchy, flags, delta) without the IFP's own reference flags (a copied
// BLOCK_REFERENCED would release it twice, an INDESTRUCTIBLE copy would never go)
void* Blend(void* clump, void* h, uint16_t flags, float delta);
// an object's clump made ready for animations (RpAnimBlendClumpInit, as CObject::SetAnimation does); false: not a clump
bool ReadyClump(void* clump);
bool HasAnims(void* clump);  // a clump with the animation data in it (RpAnimBlendClumpIsInitialized)
// CJ's skin (csplay, player) has bones 301 and 302 where the upper arms are, the game's people on the chest: true when
// that clump's skin is rigged so (CPed::ShoulderBoneRotation then turns them as the game turns CJ's), read from its bones
// at rest (the skin-to-bone matrices). A clump of a skin with its hierarchy set.
bool ShoulderHelpers(void* clump);
// The animation a ped is seen playing (the PC's anim::Main): a script's (TASK_PLAY_ANIM blends it by name, with no group,
// as a partial one over the rest) before the strongest full-body one; a face's, an arm's and a flinch are partial too,
// each of a group or flagged so. Of an IFP block only; null for none.
void* Main(void* clump);

}  // namespace coop::game::anim

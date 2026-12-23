#pragma once
// SkyGFX Mobile (RusJJ, beta 0.4 of 09.07.2025, made for the game's 2.10) on 2.11.311, in part. Its file is not
// changed: in OnModLoad, before any mod's OnAllModsLoaded, its `aml` becomes our copy of AML's table of methods, whose
// address-taking ones translate its places of 2.10 into this build's (a table found by comparing the two builds' code)
// and leave out what has no place here; its parts are wrapped in its own PLT and run or not one by one. Its code that
// writes the game's RenderQueue by the fields of 2.10 (the shaders' hook, the buildings' and vehicles' pipelines, the
// moon) is never installed: 2.11.311 changed that queue. E:/GTA COOP Docs/android.md, "SkyGFX Mobile".
// Its file comes in the APK (the patcher's --skygfx), the loader puts it into AML's mods while [skygfx] enabled is not
// 0, and leaves it out after a start that did not reach the game with it.

namespace coop::skygfx {

void Install(bool otherFell);  // otherFell: the last start fell with another mod, SkyGFX is not to blame    // OnModLoad
void Update();     // a frame of the game: the start reached it
void Ran();        // the player quits the game from its menu: the start was fine, however short
bool Bundled();    // its file is in this APK (the window's switch)
bool Enabled();    // [skygfx] enabled
void SetEnabled(bool on);  // saved; it comes or goes with the next start of the game
bool FilterRuns();         // its colour filter works in this run of the game
int Filter();              // the colour filter: 0 the phone's, 1 the PS2's, 2 the PC's, 3 none
void SetFilter(int mode);  // saved, seen at once

}  // namespace coop::skygfx

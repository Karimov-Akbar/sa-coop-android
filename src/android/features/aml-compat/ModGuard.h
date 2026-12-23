#pragma once
// The .so mods a player puts into Android/data/<package>/mods, as files: which of them this game can load at all, the one
// the last start fell with (turned off: libX.so -> libX.so.off), and those AML loaded before this one (loaded again).
// docs/ARCHITECTURE.md, "Моды AML для 2.10".
#include <string>

namespace coop::amlcompat::guard {

// The one mod of another author's the APK puts in for everybody (src/android-loader, PlaceJPatch; [jpatch] enabled)
inline constexpr const char* kJPatch = "libJPatch64.so";
// that file of mods/ is the APK's, not the player's (the loader's mark beside it)
bool OfApk(const std::string& name);

// While AML loads the mods, its table already ours (AmlCompat.cpp, Install)
void Start();
// After every mod's OnModLoad: what Start found, into the log; a message for the player, or ""
std::string Tell();
// Each frame: the start went well once the world has shown for 20 seconds
void Update();
// The player leaves the game by its own quit
void Ran();
// The last start fell with a mod that is off now
bool TurnedOff();

}  // namespace coop::amlcompat::guard

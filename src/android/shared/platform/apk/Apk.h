#pragma once
// The game's installed APK (base.apk), read in place. The patcher stores the mod's skin packs in it uncompressed
// (tools/android_patch.py --skinpacks): a stored entry is its own bytes at an offset of the file, nothing is unpacked
// onto the phone.
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace coop::apk {

struct Entry {
    uint64_t offset = 0;  // its data in base.apk
    uint32_t size = 0;
    std::string file;     // not empty: a file of its own (the data the launcher downloaded), not a part of base.apk
};

// The stored entries under that folder of the APK ("assets/coop/skinpacks/"), by the rest of their names in lower case.
// A small APK holds none of them: then the files of the same folder the launcher downloaded (files/packs/game/<folder>
// in the app's own storage, src/android-launcher GameData and src/android-loader).
// Read once; empty when the APK is not found or has none. Any thread; the map stays as it is, and Read may be called from
// any thread once the APK was opened by a first Stored.
const std::map<std::string, Entry>& Stored(const std::string& folder);
bool Read(const Entry& e, std::vector<uint8_t>& out);
// n bytes of it from `at` (a big entry read a piece at a time: anim/cuts.img); false past its end
bool ReadAt(const Entry& e, uint64_t at, void* to, size_t n);

// The game's file `name` ("audio/sfx/script.osw") comes from the player's folder, not from the APK (the loader's answer,
// src/android-loader player-files; false with a loader that knows no such folder).
bool PlayerHas(const char* name);
// This start is the first with some of the player's game files (a new graphics mod, new files in the folder)
bool PlayerTries();
// The game has got to its world, or only to its menu: the loader's marks of a first start with such files say so
void PlayerGot(bool world);

}  // namespace coop::apk

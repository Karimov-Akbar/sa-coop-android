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
};

// The stored entries under that folder of the APK ("assets/coop/skinpacks/"), by the rest of their names in lower case.
// Read once; empty when the APK is not found or has none. Any thread; the map stays as it is, and Read may be called from
// any thread once the APK was opened by a first Stored.
const std::map<std::string, Entry>& Stored(const std::string& folder);
bool Read(const Entry& e, std::vector<uint8_t>& out);
// n bytes of it from `at` (a big entry read a piece at a time: anim/cuts.img); false past its end
bool ReadAt(const Entry& e, uint64_t at, void* to, size_t n);

}  // namespace coop::apk

#pragma once
// The phone's game texts (TheText). CText of the mobile build (CText::Get, LoadMissionText, GetNameOfLoadedMissionText):
// the main keys at 0, the mission table's at 0x20, each a CKeyArray {entries, u16 count at 8}, an entry 16 bytes {text,
// u32 key hash at 8} sorted by hash; the name of the loaded mission table at 0x44. The texts are 16-bit (short*). The
// key's hash is CKeyGen::GetUppercaseKey's, the same as the PC's: a text the PC names by its hash is found here.
#include <cstdint>
#include <string>

namespace coop::game {

// By the key's hash, in the mission table named (loaded first when it is not ours) or the main one; null: not here
int16_t* GxtByHash(uint32_t hash, const std::string& table);
// The host's mission's table loaded, when it is not ours already (a cutscene's subtitles are keys of it)
bool UseMissionTable(const std::string& table);
// By the key itself (CText::Get, which never gives null: a missing key comes back as a placeholder)
int16_t* GxtByKey(const char* key, const std::string& table);
// The other way, for the texts the game passes by pointer (the phone as the host): the hash of the key a text of TheText
// has, and the loaded mission table's name when it is that table's (empty: the main one); 0 for a text of none
uint32_t GxtHashOf(const int16_t* text, std::string& table);
// A key the PC's texts have not (PhoneOnlyKeys.h): a tip about the touch controls or the phone's own notice
bool PhoneOnlyKey(uint32_t hash);

}  // namespace coop::game

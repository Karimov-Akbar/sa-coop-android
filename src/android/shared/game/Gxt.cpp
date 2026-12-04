#include "shared/game/Gxt.h"

#include <algorithm>
#include <cstring>
#include <iterator>

#include "common/lib/log/Log.h"
#include "shared/game/Game.h"
#include "shared/game/PhoneOnlyKeys.h"

namespace coop::game {

namespace {

uint8_t* Text() {
    static auto* text = (uint8_t*)Addr("TheText");
    return text;
}

int16_t* FindKey(uint8_t* keys, uint32_t hash) {
    auto* entries = Field<uint8_t*>(keys, 0);
    int lo = 0, hi = (int)Field<uint16_t>(keys, 8) - 1;
    while (entries && lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t h = Field<uint32_t>(entries + mid * 16, 8);
        if (h == hash) return Field<int16_t*>(entries + mid * 16, 0);
        if (hash > h) lo = mid + 1;
        else hi = mid - 1;
    }
    return nullptr;
}

}  // namespace

// CText::LoadMissionText clears what the game shows of the old table
bool UseMissionTable(const std::string& table) {
    static auto load = Fn<void (*)(void*, char*)>("_ZN5CText15LoadMissionTextEPc");
    if (!Text() || table.empty()) return false;
    char* loaded = (char*)(Text() + 0x44);
    if (strncmp(loaded, table.c_str(), 8) != 0 && load) {
        char name[16] = {};
        strncpy(name, table.c_str(), 8);
        load(Text(), name);
        LOGI("Mission text table %s loaded for the host's mission", name);
    }
    return strncmp(loaded, table.c_str(), 8) == 0;
}

int16_t* GxtByHash(uint32_t hash, const std::string& table) {
    if (!hash || !Text()) return nullptr;
    if (table.empty()) return FindKey(Text(), hash);
    return UseMissionTable(table) ? FindKey(Text() + 0x20, hash) : nullptr;
}

uint32_t GxtHashOf(const int16_t* text, std::string& table) {
    table.clear();
    if (!text || !Text()) return 0;
    for (int which = 0; which < 2; ++which) {
        uint8_t* keys = Text() + (which ? 0x20 : 0);
        auto* entries = Field<uint8_t*>(keys, 0);
        int n = Field<uint16_t>(keys, 8);
        for (int i = 0; entries && i < n; ++i)
            if (Field<int16_t*>(entries + i * 16, 0) == text) {
                if (which) table.assign((const char*)Text() + 0x44, strnlen((const char*)Text() + 0x44, 8));
                return Field<uint32_t>(entries + i * 16, 8);
            }
    }
    return 0;
}

bool PhoneOnlyKey(uint32_t hash) { return std::binary_search(std::begin(kPhoneOnlyKeys), std::end(kPhoneOnlyKeys), hash); }

int16_t* GxtByKey(const char* key, const std::string& table) {
    static auto get = Fn<int16_t* (*)(void*, const char*)>("_ZN5CText3GetEPKc");
    if (!Text() || !get || !key || !*key) return nullptr;
    if (!table.empty()) UseMissionTable(table);
    return get(Text(), key);
}

}  // namespace coop::game

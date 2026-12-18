#pragma once
// Lookups in the tables of Map210.h and the one instruction AML mods for 2.10 write that we aim again. Pure: tested on
// the PC by E:/GTA COOP Tests/unit/test_map210.cpp against places found by hand (SkyGFX, 30.11.2026).
#include <cstddef>
#include <cstdint>

#include "features/aml-compat/Map210.h"

namespace coop::amlcompat {

// the row whose first column is `off`, or null (the table sorted by it)
template <size_t N>
const uint32_t* Exact(const uint32_t (*t)[N], size_t n, uint32_t off) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (t[mid][0] < off) lo = mid + 1;
        else hi = mid;
    }
    return lo < n && t[lo][0] == off ? t[lo] : nullptr;
}

// the variable of 2.10 holding `off` (start, size, this build's start), or null
inline const uint32_t* ObjectAt(uint32_t off) {
    size_t lo = 0, hi = map210::kObjectCount;
    while (lo < hi) {  // the last one starting at or before off
        size_t mid = (lo + hi) / 2;
        if (map210::kObjects[mid][0] <= off) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return nullptr;
    const uint32_t* o = map210::kObjects[lo - 1];
    return off - o[0] < o[1] ? o : nullptr;
}

// an instruction whose meaning depends on where it stands: B, BL, B.cond, CBZ/CBNZ, TBZ/TBNZ, ADR, ADRP, LDR (literal)
inline bool PcRelative(uint32_t w) {
    return (w & 0x7C000000) == 0x14000000 || (w & 0xFF000010) == 0x54000000 || (w & 0x7E000000) == 0x34000000 ||
           (w & 0x7E000000) == 0x36000000 || (w & 0x1F000000) == 0x10000000 || (w & 0x3B000000) == 0x18000000;
}
inline bool IsBranch(uint32_t w) { return (w & 0x7C000000) == 0x14000000; }  // B or BL
// where a B or BL at `at` goes
inline uintptr_t BranchTarget(uint32_t w, uintptr_t at) { return at + (int64_t)((int32_t)(w << 6) >> 6) * 4; }
// the same B or BL aimed at `target` from `at`; false out of its reach (128 MB)
inline bool AimBranch(uint32_t& w, uintptr_t at, uintptr_t target) {
    int64_t d = (int64_t)target - (int64_t)at;
    if (d % 4 || d < -(1LL << 27) || d >= (1LL << 27)) return false;
    w = (w & 0xFC000000u) | ((uint32_t)(d >> 2) & 0x3FFFFFFu);
    return true;
}

}  // namespace coop::amlcompat

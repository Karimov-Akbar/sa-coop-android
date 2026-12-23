#pragma once
// Lookups in the tables of Map210.h and the one instruction AML mods for 2.10 write that we aim again. Pure: tested on
// the PC by E:/GTA COOP Tests/unit/test_map210.cpp against places found by hand (SkyGFX, 30.11.2026).
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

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

// the text of 2.10 that a write of `size` bytes at `off` stays within, its closing zero too: where it is here, or 0
inline uint32_t TextAt(uint32_t off, size_t size) {
    size_t lo = 0, hi = map210::kTextCount;
    while (lo < hi) {  // the last one starting at or before off
        size_t mid = (lo + hi) / 2;
        if (map210::kTexts[mid][0] <= off) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return 0;
    const uint32_t* t = map210::kTexts[lo - 1];
    uint32_t in = off - t[0];
    return in <= t[1] && size <= t[1] + 1 - in ? t[2] + in : 0;
}

// the place in 2.10 of what it exports and this build does not, or 0
inline uint32_t Gone(const char* name) {
    size_t lo = 0, hi = map210::kGoneCount;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = strcmp(map210::kGone[mid].name, name);
        if (!c) return map210::kGone[mid].at;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}

// 2.11.311's GxtChar is short where 2.10's was unsigned short: CFont::PrintString(float, float, unsigned short*) is
// ...EffPt there and ...EffPs here, CFont::PrintChar(float, float, unsigned short) ...Efft and ...Effs. False: nothing to
// change (tools/gen_map210.py, canon)
inline bool CanonName(const char* sym, std::string& out) {
    if (!sym || strncmp(sym, "_Z", 2) != 0 || !strchr(sym, 't')) return false;
    out = sym;
    bool changed = false;
    for (size_t i = 0; i + 1 < out.size(); ++i) {
        if (out[i] == 'P' && out[i + 1] == 't') out[i + 1] = 's', changed = true;
        else if (out[i] == 'P' && out[i + 1] == 'K' && i + 2 < out.size() && out[i + 2] == 't') out[i + 2] = 's', changed = true;
    }
    if (out[2] != 'N') return changed;
    size_t i = 3;
    while (i < out.size() && strchr("KVr", out[i])) ++i;
    while (i < out.size() && isdigit((unsigned char)out[i])) {  // <length><name> pieces alone
        char* end = nullptr;
        size_t n = strtoul(out.c_str() + i, &end, 10);
        i = (size_t)(end - out.c_str()) + n;
    }
    if (i >= out.size() || out[i] != 'E') return changed;
    for (size_t k = ++i; k < out.size(); ++k)
        if (!islower((unsigned char)out[k])) return changed;  // only parameters of plain types
    for (; i < out.size(); ++i)
        if (out[i] == 't') out[i] = 's', changed = true;
    return changed;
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

#pragma once
// The places of GTA:SA 2.10 (arm64, libGTASA.so) that carry over to 2.11.311 by a name (tools/gen_map210.py writes
// Map210.cpp). Offsets from each library's start; every table sorted by its first column.
#include <cstddef>
#include <cstdint>

namespace coop::amlcompat::map210 {

struct Named {
    uint32_t at;       // a slot of 2.10's GOT
    const char* name;  // what it points at: another library's symbol, found by its name at the start
};

extern const uint32_t kSpan;          // 2.10's span in memory (to its .bss's end)
extern const uint32_t kGot[2][2];     // 2.10's GOT sections, [from, to)
extern const uint32_t kFuncs[][2];    // a function's start: 2.10, 2.11.311
extern const size_t kFuncCount;
extern const uint32_t kObjects[][3];  // a variable: 2.10 start, size in both, 2.11.311 start
extern const size_t kObjectCount;
extern const uint32_t kSlots[][3];    // a slot (GOT, vtable): 2.10, then 2.11.311's slot (0) or what it points at (1)
extern const size_t kSlotCount;
extern const Named kNamedSlots[];
extern const size_t kNamedSlotCount;
extern const uint32_t kCalls[][2];    // a call (BL, or B to a function): 2.10, 2.11.311
extern const size_t kCallCount;
extern const uint32_t kTexts[][3];    // a text of .rodata met once in each: 2.10 start, length, 2.11.311 start
extern const size_t kTextCount;
extern const Named kGone[];           // what 2.10 exports and 2.11.311 does not, by name (strcmp's order)
extern const size_t kGoneCount;
extern const uint32_t kLost[];        // starts of 2.10's functions with no place here
extern const size_t kLostCount;

}  // namespace coop::amlcompat::map210

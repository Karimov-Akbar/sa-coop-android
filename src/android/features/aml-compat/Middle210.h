#pragma once
// Places in the middle of 2.10's functions that popular mods change (AmlCompat.cpp), in this build: found by hand, the
// registers on both sides compared (20.12.2026, docs/ARCHITECTURE.md "Моды AML для 2.10"). Another compiler built 2.11.311,
// so no table made by a tool has them. Pure but for the ways: checked by E:/GTA COOP Tests/unit/test_map210.cpp.
#include <cstddef>
#include <cstdint>

namespace coop::amlcompat {

// The end of 2.10's .text: what lies past it belongs to no function
constexpr uint32_t kCode210End = 0x70BD84;

// A point of 2.10's code where a mod leaves the game (its jump is put there) or comes back (it jumps there by a number).
// Where this build holds the values in other registers the way between is a piece of code of ours: it ends with `br x17`,
// x17 being the mod's function or the game's code to go on at. x16 and x17 are free at all of these points.
struct Middle {
    uint32_t from, to;  // 2.10, 2.11.311
    uint8_t takes;      // a jump of so many bytes may be put there (4: a branch, 16: AML's redirect); 0: a mod comes back here;
                        // kKept: a mod only keeps its address
    void (*way)();      // null: the registers the mod uses are the same ones
};
constexpr uint8_t kKept = 1;  // to compare the caller of its hook with it, or as a variable of its own
extern const Middle kMiddle[];
extern const size_t kMiddleCount;

// CBoat's BOAT_BUOYANCY_DAMPING of this build, which nothing reads: the time step of the water in JPatch's FixWaterPhysics
constexpr uint32_t kWaterStep = 0x883FB4;

// One instruction of 2.10 a mod writes another one over, and what does the same here. All rows of a place go in
struct Word {
    uint32_t from, word;  // the place and what the mod writes there
    uint32_t to, here;    // to 0: nothing is needed here, this build does so already or another place does the work
};
constexpr uint32_t kOpened = 0;  // no word: the mod opens the place (Unprot) and writes there past AML
constexpr uint32_t kJumped = 1;  // no word: the mod leaves the game there for its own code, one instruction does the same here
constexpr uint32_t kNop = 0xD503201F;
extern const Word kWords[];
extern const size_t kWordCount;
// places where no change is needed at all, a hook's neither: this build has no such code, or has it right
extern const uint32_t kNothing[];
extern const size_t kNothingCount;

inline const Word* WordAt(uint32_t off, uint32_t word) {
    for (size_t i = 0; i < kWordCount; ++i)
        if (kWords[i].from == off && kWords[i].word == word) return &kWords[i];
    return nullptr;
}
inline bool NothingAt(uint32_t off) {
    for (size_t i = 0; i < kNothingCount; ++i)
        if (kNothing[i] == off) return true;
    return false;
}
inline const Middle* MiddleAt(uint32_t off) {
    for (size_t i = 0; i < kMiddleCount; ++i)
        if (kMiddle[i].from == off) return &kMiddle[i];
    return nullptr;
}

}  // namespace coop::amlcompat

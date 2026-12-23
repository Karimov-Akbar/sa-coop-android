#pragma once
// A CLEO script the game falls with. The .csa start by themselves with every world: one that fells the game would close it
// to the player for good (as a mod of AML does, aml-compat/ModGuard). The state lies in a file mapped into memory: what
// was written there last is in it after a fall too, with no writing to the disk in the frames.
#include <cstdint>
#include <cstring>
#include <string>

namespace coop::cleo::guard {

struct State {
    char now[96];      // the script whose commands run at this moment, "" between them
    uint32_t started;  // the .csa began with the world less than 20 s ago
    uint32_t falls;    // starts in a row that fell in those 20 s with no script's name
    int64_t startedAt;  // the clock then
};
static_assert(sizeof(State) == 112);

enum class Verdict { NONE, SCRIPT, ALL };

// What the last run left. crashedAt: when AML wrote its crash log last, 0 for never. SCRIPT: the one in `now` is to blame,
// ALL: two starts in a row fell while the .csa had just begun. The state is made ready for this run. Pure: checked by
// E:/GTA COOP Tests/unit/test_cleo_guard.cpp
inline Verdict Judge(State& s, int64_t crashedAt, std::string& script) {
    script.assign(s.now, strnlen(s.now, sizeof s.now));
    bool fell = s.started && crashedAt >= s.startedAt;
    uint32_t falls = script.empty() && fell ? s.falls + 1 : 0;
    Verdict v = !script.empty() ? Verdict::SCRIPT : falls >= 2 ? Verdict::ALL : Verdict::NONE;
    s = {};
    s.falls = v == Verdict::ALL ? 0 : falls;
    return v;
}

// Before Init: the .csa to blame gets the ending .off (its name back turns it on again), the open folder of the launcher
// does the same there. What to tell the player, "" for nothing; `menu`: a .csi to blame, started by hand, stays.
std::string Start(const std::string& dir, const std::string& state, const std::string& crashLog, std::string& menu);

void Running(const char* script);  // null: none
void Begun();                      // the .csa began with a world
void Frame();                      // each frame of the scripts: 20 s without a fall are enough
void Ran();                        // the player leaves the game

}  // namespace coop::cleo::guard

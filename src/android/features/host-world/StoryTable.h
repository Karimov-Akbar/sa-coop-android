#pragma once
// The story's threads of the phone's mainv1.scm (2.11.311) and its start points' blips, read off the script on 13.12.2026.
// The story goes on by threads that the story itself starts: a strand's (SWEET, WUZI: they stand at its start point and
// launch its missions by its counter), the phone calls' (MOB_*: they call and start the next strands) and a few more.
// None of them keeps anything of its own: each is a loop over the script's global variables, the same loop in the PC's
// main.scm under the same name. So which of them a world runs follows from its variables, and one started from its
// beginning goes on where the variables are. Held against 208 real PC saves of every stage of the story
// (E:/GTA COOP Tests/unit/test_story_threads.cpp): the same threads but where the variables cannot tell (below).
// No game in here: the unit test takes it as it is.
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace coop::hostworld::story {

// A thread runs from the first variable's value on and until the second one's; variable 0: from a new game on, or for good.
// The variables by their number (their place in the script's space / 4), of this script alone (the caller checks it).
struct Thread {
    const char* name;  // SCRIPT_NAME, lower case as the game keeps it
    int32_t start;     // its START_NEW_SCRIPT target
    uint16_t from;
    int8_t fromValue;
    uint16_t until;
    int8_t untilValue;
};
constexpr Thread kThreads[] = {
    {"int", 68981, 0, 0, 447, 1},  // stopped by INTROST after "Ryder" begins, started again by it
    {"int", 68981, 64, 3, 447, 2},
    {"introst", 102227, 0, 0, 64, 3},
    {"flow", 103082, 0, 0, 57, 1},
    {"sweet", 69280, 447, 2, 451, 9},
    {"crash", 70094, 1367, 1, 455, 2},
    {"ryder", 70333, 451, 5, 452, 3},
    {"smoke", 70682, 451, 4, 453, 4},
    {"strap", 71025, 453, 1, 454, 5},
    {"cesar", 71652, 1368, 1, 456, 1},
    {"la1fin", 72003, 56, 1, 457, 2},
    {"bcrash", 72350, 457, 2, 492, 1},
    {"cat", 72537, 1380, 1, 63, 4},
    {"tru", 73602, 1381, 1, 490, 2},
    {"bcesar", 73890, 1386, 1, 491, 10},
    {"garage", 74777, 490, 2, 540, 2},
    {"scrash", 75034, 540, 1, 545, 2},
    {"wuzi", 75280, 1425, 1, 542, 5},
    {"synd", 75802, 540, 2, 544, 10},
    {"steal", 76683, 543, 1, 543, 4},  // Wang Cars bought: no variable tells it before the first mission
    {"trace", 77026, 1421, 1, 0, 0},
    {"zero", 77838, 1420, 1, 541, 3},
    {"desert", 78129, 1428, 1, 592, 9},
    {"psch", 78857, 41, 1, 0, 0},  // the airfield bought: no variable tells it before the first visit
    {"casino", 79103, 1427, 1, 596, 9},
    {"vcrash", 79817, 596, 5, 597, 2},
    {"doc", 80111, 596, 6, 598, 1},
    {"heist", 80298, 596, 2, 599, 6},
    {"mansion", 80851, 596, 9, 625, 4},
    {"grove", 81236, 625, 3, 626, 2},
    {"riot", 81517, 57, 1, 628, 5},
    {"trucks", 82987, 715, 1, 0, 0},
    {"quarrys", 83245, 596, 2, 0, 0},
    {"bschoo", 83397, 1421, 1, 0, 0},
    {"bikes", 83529, 1421, 1, 0, 0},
    {"buy1", 88656, 1423, 1, 543, 1},  // Wang Cars, Zero's shop and the airfield for sale: their pickups are the threads' own
    {"buy2", 88798, 1419, 1, 3006, 1},
    {"buy3", 88938, 592, 4, 41, 1},
    {"mob_la1", 192028, 0, 0, 24, 1},
    {"mob_cat", 193754, 457, 2, 1435, 1},
    {"mob_sf", 194983, 490, 2, 0, 0},  // this one and the next end by themselves at once when they have nothing left to say
    {"mob_veg", 197038, 1427, 1, 0, 0},
    {"mob_la2", 199345, 596, 9, 1378, 1},
    {"mob_ran", 200122, 0, 0, 0, 0},
};

// value: int32_t(int variable). The rows of one name together: a thread runs when any of them says so.
template <class Value>
bool Runs(const Thread& t, Value&& value) {
    return (!t.from || value(t.from) >= t.fromValue) && (!t.until || value(t.until) < t.untilValue);
}

// A start point: its place (two variables, or the numbers when x is 0), its picture on the radar (a variable, or the
// number when it is below 64) and the variable the script keeps its blip in, by which it takes the point away.
struct Point {
    uint16_t x, y;
    float atX, atY;
    uint16_t sprite;
    uint16_t blip;
};
constexpr Point kPoints[] = {
    {458, 459, 0, 0, 440, 438},   {458, 459, 0, 0, 624, 622},   {461, 462, 0, 0, 441, 434},   {461, 462, 0, 0, 624, 622},
    {464, 465, 0, 0, 442, 435},   {464, 465, 0, 0, 442, 438},   {467, 468, 0, 0, 444, 433},   {470, 471, 0, 0, 445, 436},
    {473, 474, 0, 0, 445, 436},   {476, 477, 0, 0, 443, 437},   {479, 480, 0, 0, 446, 439},   {493, 494, 0, 0, 443, 483},
    {493, 494, 0, 0, 446, 483},   {496, 497, 0, 0, 487, 485},   {499, 500, 0, 0, 487, 485},   {502, 503, 0, 0, 446, 484},
    {505, 511, 0, 0, 486, 482},   {510, 516, 0, 0, 37, 482},    {546, 547, 0, 0, 15, 532},    {546, 547, 0, 0, 443, 532},
    {546, 547, 0, 0, 536, 532},   {546, 547, 0, 0, 534, 525},   {549, 550, 0, 0, 538, 526},   {552, 553, 0, 0, 533, 523},
    {555, 556, 0, 0, 535, 524},   {558, 559, 0, 0, 534, 525},   {561, 565, 0, 0, 53, 527},    {562, 566, 0, 0, 53, 528},
    {563, 567, 0, 0, 53, 529},    {564, 568, 0, 0, 53, 530},    {576, 577, 0, 0, 36, 595},    {600, 601, 0, 0, 37, 579},
    {600, 601, 0, 0, 585, 579},   {603, 604, 0, 0, 586, 580},   {606, 607, 0, 0, 587, 581},   {609, 610, 0, 0, 593, 594},
    {612, 613, 0, 0, 443, 582},   {615, 616, 0, 0, 588, 583},   {618, 619, 0, 0, 589, 581},   {632, 633, 0, 0, 623, 621},
    {665, 666, 0, 0, 586, 580},   {665, 666, 0, 0, 590, 591},   {2910, 2942, 0, 0, 13, 65},   {2911, 2943, 0, 0, 47, 526},
    {3754, 3755, 0, 0, 36, 629},  {3757, 3758, 0, 0, 36, 631},  {3760, 3761, 0, 0, 51, 21},
    {0, 0, -513.94f, -188.31f, 446, 484},  {0, 0, 1365.25f, -1280.12f, 441, 434},  {0, 0, -1717.05f, 1280.91f, 536, 532},
    {0, 0, -378.76f, 2235.86f, 443, 582},  {0, 0, 2037.35f, 2723.97f, 593, 1439},  {0, 0, 2026.6f, 1007.74f, 587, 581},
};

// real: float(int variable)
template <class Value, class Real>
bool At(const Point& p, float x, float y, int sprite, Value&& value, Real&& real) {
    float px = p.x ? real(p.x) : p.atX, py = p.x ? real(p.y) : p.atY;
    return std::hypot(px - x, py - y) < 2.0f && sprite == (p.sprite < 64 ? (int)p.sprite : (int)value(p.sprite));
}

// The names of the threads running in a PC save (CTheScripts::Save: the scripts' block, past the variables), lower case;
// empty when the block is not as the game writes it. at: the block's data, its size first.
inline std::set<std::string> NamesIn(const std::vector<uint8_t>& save, size_t at) {
    std::set<std::string> names;
    auto u32 = [&](size_t p) {
        uint32_t v = 0;
        if (p + 4 <= save.size()) memcpy(&v, save.data() + p, 4);
        return v;
    };
    // the variables; the 70 brains, the mission's flag and time, 25 building swaps, 20 hidden entities, 20 blocked
    // vehicle models, 10 pairs of LOD objects, 8 animation groups, the script file's numbers; the threads' count
    size_t p = at + 4 + u32(at) + 70 * 0x14 + 8 + 25 * 16 + 20 * 8 + 20 * 4 + 20 * 4 + 8 * 0x14 + 18;
    uint32_t n = u32(p);
    p += 4;
    constexpr size_t kRecord = 2 + 0xE0 + 4 + 8 * 4;  // its place in the array, CRunningScript, its command, its returns
    if (n == 0 || n > 96 || p + n * kRecord > save.size()) return names;
    for (uint32_t i = 0; i < n; ++i, p += kRecord) {
        const char* s = (const char*)save.data() + p + 2 + 8;
        std::string name;
        for (int k = 0; k < 8 && s[k]; ++k) {
            if (!isalnum((unsigned char)s[k]) && s[k] != '_') return {};
            name += (char)tolower((unsigned char)s[k]);
        }
        names.insert(name);
    }
    return names;
}

}  // namespace coop::hostworld::story

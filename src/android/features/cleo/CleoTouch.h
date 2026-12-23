#pragma once
// What the phone's scripts ask about the screen: its 3 x 3 points, swipes between them, and the fingers' places.
// The points are numbered down the columns, as the phone's old CLEO counts them and as the scripts call them (2 is LEFT,
// 8 RIGHT, 4 UP, 6 DOWN): 1 2 3 at the left edge, 4 5 6 in the middle, 7 8 9 at the right one. The times are real
// milliseconds, as that CLEO's: a script may ask while the game's clock stands.
// Pure: checked by E:/GTA COOP Tests/unit/test_cleo_touch.cpp
#include <cstdint>

namespace coop::cleo {

class Fingers {
public:
    static constexpr int kMax = 10;
    struct Finger {
        bool held;
        float x, y;            // parts of the screen, 0 to 1
        int from, to;          // the points it went down at and was lifted at, 0 before the first
        uint64_t down, up;
    };
    // x and y: parts of the screen
    static int PointOf(float x, float y) {
        auto third = [](float v) { return v < 0.33f ? 0 : v < 0.67f ? 1 : 2; };
        return third(x) * 3 + third(y) + 1;
    }
    void Down(int id, float x, float y, uint64_t now) {
        if (id < 0 || id >= kMax) return;
        int point = PointOf(x, y);
        f_[id] = {true, x, y, point, 0, now, 0};
        times_[point] = now;
    }
    void Move(int id, float x, float y, uint64_t now) {
        if (id < 0 || id >= kMax || !f_[id].held) return;
        f_[id].x = x, f_[id].y = y;
        times_[PointOf(x, y)] = now;
    }
    void Up(int id, float x, float y, uint64_t now) {
        if (id < 0 || id >= kMax || !f_[id].held) return;
        Finger& f = f_[id];
        f.held = false, f.x = x, f.y = y, f.to = PointOf(x, y), f.up = now;
        times_[f.to] = now;
    }
    // IS_BUTTON_PRESSED of pad 3: touched now or just before
    bool Pressed(int point, uint64_t now) const {
        if (point < 1 || point > 9) return false;
        for (const Finger& f : f_)
            if (f.held && PointOf(f.x, f.y) == point) return true;
        return times_[point] && now < times_[point] + kJust;
    }
    // GET_TOUCH_POINT_STATE: a finger that went down there is held for that long
    bool Held(int point, int milliseconds, uint64_t now) const {
        for (const Finger& f : f_)
            if (f.held && f.from == point && f.down + (uint64_t)(milliseconds > 0 ? milliseconds : 0) <= now) return true;
        return false;
    }
    // GET_TOUCH_SLIDE_STATE: just lifted at `to` after it went down at `from`; id: that finger alone, any for -1
    bool Slid(int from, int to, int least, int most, uint64_t now, int id = -1) const {
        for (int i = 0; i < kMax; ++i) {
            const Finger& f = f_[i];
            int64_t took = (int64_t)(f.up - f.down);
            if ((id < 0 || id == i) && !f.held && f.to == to && f.from == from && now < f.up + kJust && took >= least && took <= most) return true;
        }
        return false;
    }
    const Finger& operator[](int id) const { return f_[id]; }

private:
    static constexpr uint64_t kJust = 150;
    Finger f_[kMax] = {};
    uint64_t times_[10] = {};
};

}  // namespace coop::cleo

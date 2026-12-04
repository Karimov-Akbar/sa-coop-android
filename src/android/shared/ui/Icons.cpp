#include "shared/ui/Icons.h"

#include <algorithm>
#include <cmath>

#include "shared/ui/Ui.h"

namespace coop::ui {

namespace {

// the sign's own units: the circle's radius is 1, x right, y down
struct Pen {
    float cx, cy, r;
    uint32_t c;
    float X(float u) const { return cx + u * r; }
    float Y(float v) const { return cy + v * r; }
    void Box(float u0, float v0, float u1, float v1) const { Rect(X(u0), Y(v0), X(u1), Y(v1), c); }
    void Bar(float u0, float v0, float u1, float v1, float w) const { Line(X(u0), Y(v0), X(u1), Y(v1), w * r, c); }
    void Dot(float u, float v, float rr) const { Disc(X(u), Y(v), rr * r, c); }
    void Tri(float u0, float v0, float u1, float v1, float u2, float v2) const {
        Quad(X(u0), Y(v0), X(u1), Y(v1), X(u2), Y(v2), X(u2), Y(v2), c);
    }
    void Poly(float u0, float v0, float u1, float v1, float u2, float v2, float u3, float v3) const {
        Quad(X(u0), Y(v0), X(u1), Y(v1), X(u2), Y(v2), X(u3), Y(v3), c);
    }
};

// The game's own touch buttons of the "mobile" database (a black ring and a white sign, as its car, fist and run
// buttons), the one each button is; none: a sign of ours drawn in the game's empty ring (hud_circle)
const char* GameButton(Icon icon) {
    switch (icon) {
        case Icon::SEAT: return nullptr;             // a car's door of ours: the game's enterandexit is its faint hint look
        case Icon::HAND: return "StopHand";          // an open hand
        case Icon::OFF: return "hud_drop_jetpack";   // a man stepping out
        case Icon::PUT: return "drop_item";          // down
        case Icon::BOARD: return "hud_parachute";    // up
        case Icon::THROW: return "hud_throw";
        case Icon::MAGNET: return "hud_magnet";
        case Icon::CAMERA: return "cam-toggle";      // the game's own view button in a vehicle
        case Icon::TROPHY: return "FistBump";        // a challenge
        case Icon::INVITE: return "LetsGoHand";      // come along
        case Icon::SHOOT: return "shoot";            // a gun and its bullet: the game's own fire from a car
        case Icon::WATCH: return nullptr;            // play: none of the game's
    }
    return nullptr;
}

}  // namespace

void DrawIcon(Icon icon, float cx, float cy, float r, uint32_t argb) {
    Pen p{cx, cy, r * 1.15f, argb};  // the signs fill the disc as the game's own buttons' do
    switch (icon) {
        case Icon::SEAT: {  // a car's door from the side: its panel, its window (dark), its handle (dark)
            p.Poly(-0.10f, -0.58f, 0.56f, -0.58f, 0.56f, -0.05f, -0.56f, -0.05f);
            p.Box(-0.56f, -0.07f, 0.56f, 0.56f);
            Pen dark{cx, cy, p.r, 0xFF1A1A1A};
            dark.Poly(-0.03f, -0.47f, 0.43f, -0.47f, 0.43f, -0.16f, -0.37f, -0.16f);
            dark.Box(0.10f, 0.05f, 0.38f, 0.15f);
            break;
        }
        case Icon::HAND:  // an open hand: the palm, four fingers, the thumb
            p.Box(-0.26f, -0.06f, 0.24f, 0.42f);
            for (float u : {-0.24f, -0.10f, 0.04f, 0.18f}) p.Box(u, u == -0.24f || u == 0.18f ? -0.36f : -0.50f, u + 0.10f, -0.04f);
            p.Bar(-0.24f, 0.22f, -0.48f, -0.08f, 0.13f);
            break;
        case Icon::OFF:  // an arrow down and to the left: out of it
            p.Bar(0.30f, -0.30f, -0.12f, 0.12f, 0.16f);
            p.Tri(-0.38f, 0.38f, -0.36f, -0.04f, 0.04f, 0.36f);
            break;
        case Icon::PUT:  // an arrow down onto the ground
            p.Bar(0.0f, -0.48f, 0.0f, 0.06f, 0.18f);
            p.Tri(-0.30f, 0.02f, 0.30f, 0.02f, 0.0f, 0.34f);
            p.Box(-0.42f, 0.42f, 0.42f, 0.52f);
            break;
        case Icon::WATCH:  // play: the scene goes on
            p.Tri(-0.22f, -0.40f, 0.42f, 0.0f, -0.22f, 0.40f);
            break;
        case Icon::BOARD:  // an arrow up onto it
            p.Bar(0.0f, 0.48f, 0.0f, -0.06f, 0.18f);
            p.Tri(-0.30f, -0.02f, 0.30f, -0.02f, 0.0f, -0.36f);
            p.Box(-0.42f, -0.52f, 0.42f, -0.42f);
            break;
        case Icon::THROW:  // an arrow up and to the right: away
            p.Bar(-0.34f, 0.34f, 0.10f, -0.10f, 0.16f);
            p.Tri(0.38f, -0.38f, 0.36f, 0.04f, -0.04f, -0.36f);
            break;
        case Icon::MAGNET: {  // a horseshoe magnet, its ends red
            p.Bar(-0.28f, -0.40f, -0.28f, 0.08f, 0.18f);
            p.Bar(0.28f, -0.40f, 0.28f, 0.08f, 0.18f);
            p.Bar(-0.28f, 0.08f, -0.14f, 0.30f, 0.18f);
            p.Bar(-0.14f, 0.30f, 0.14f, 0.30f, 0.18f);
            p.Bar(0.14f, 0.30f, 0.28f, 0.08f, 0.18f);
            Pen red{cx, cy, r, 0xFFE04848};
            red.Box(-0.37f, -0.48f, -0.19f, -0.30f);
            red.Box(0.19f, -0.48f, 0.37f, -0.30f);
            break;
        }
        case Icon::CAMERA: {  // a camera: the body, its top, the lens
            p.Box(-0.44f, -0.20f, 0.44f, 0.36f);
            p.Box(-0.16f, -0.32f, 0.16f, -0.20f);
            Disc(p.X(0.0f), p.Y(0.08f), 0.20f * r, 0xFF20262C);
            p.Dot(0.0f, 0.08f, 0.11f);
            break;
        }
        case Icon::TROPHY:  // a cup: the bowl, its handles, the stem, the base
            p.Poly(-0.32f, -0.44f, 0.32f, -0.44f, 0.16f, 0.04f, -0.16f, 0.04f);
            p.Bar(-0.32f, -0.36f, -0.46f, -0.18f, 0.09f);
            p.Bar(-0.46f, -0.18f, -0.22f, -0.04f, 0.09f);
            p.Bar(0.32f, -0.36f, 0.46f, -0.18f, 0.09f);
            p.Bar(0.46f, -0.18f, 0.22f, -0.04f, 0.09f);
            p.Box(-0.06f, 0.04f, 0.06f, 0.28f);
            p.Box(-0.24f, 0.28f, 0.24f, 0.40f);
            break;
        case Icon::SHOOT:  // a bullet flying right (the game's button has the gun too)
            p.Poly(-0.40f, -0.10f, 0.18f, -0.10f, 0.18f, 0.10f, -0.40f, 0.10f);
            p.Tri(0.18f, -0.10f, 0.42f, 0.0f, 0.18f, 0.10f);
            break;
        case Icon::INVITE:  // a person and a plus: someone more
            p.Dot(-0.14f, -0.24f, 0.17f);
            p.Poly(-0.42f, 0.44f, -0.36f, 0.04f, 0.08f, 0.04f, 0.14f, 0.44f);
            p.Box(0.20f, -0.02f, 0.48f, 0.10f);
            p.Box(0.28f, -0.10f, 0.40f, 0.18f);
            break;
    }
}

void IconButton(float cx, float cy, float r, Icon icon, bool down) {
    uint32_t tint = down ? 0xFF9BB5D6 : 0xFFFFFFFF;  // pressed: the game's light blue over it
    const char* name = GameButton(icon);
    if (void* t = name ? GameTexture(name) : nullptr) {
        Image(cx - r, cy - r, cx + r, cy + r, t, tint);
        return;
    }
    // ours in the game's look: its empty ring, a white sign with a dark edge (no ground: its buttons have none)
    if (void* ring = GameTexture("hud_circle")) Image(cx - r, cy - r, cx + r, cy + r, ring, 0xFFFFFFFF);
    else Ring(cx, cy, r, 0xFF000000);
    float e = std::max(1.5f, r * 0.035f);
    for (float dx : {-e, e})
        for (float dy : {-e, e}) DrawIcon(icon, cx + dx, cy + dy, r * 0.8f, 0xFF101010);
    DrawIcon(icon, cx, cy, r * 0.8f, tint);
}

bool InCircle(float x, float y, float cx, float cy, float r) { return std::hypot(x - cx, y - cy) <= r * 1.15f; }

}  // namespace coop::ui

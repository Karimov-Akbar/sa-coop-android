// The commands that draw on the screen. All of it goes into the game's own list of a frame's pictures and rectangles, which
// CTheScripts::DrawScriptSpritesAndRectangles draws and Process empties: 128 places, and the game does not count them.
#include <cmath>

#include "features/cleo/CleoThread.h"
#include "shared/game/Game.h"

namespace coop::cleo {

namespace {

using game::Field;

constexpr int kPlaces = 128, kSprites = 128;
constexpr uint32_t kSpriteStep = 0x100;

uint16_t* Count() {
    static auto* count = (uint16_t*)game::Addr("_ZN11CTheScripts32NumberOfIntroRectanglesThisFrameE");
    return count;
}

bool Loaded(int sprite) {  // LOAD_SPRITE's number, from 1
    static auto* sprites = (void**)game::Addr("_ZN11CTheScripts13ScriptSpritesE");
    return sprites && sprite >= 1 && sprite <= kSprites && sprites[sprite - 1];
}

void Guarded(Thread& t, uint16_t op) {  // DRAW_SPRITE, DRAW_RECT, DRAW_SPRITE_WITH_ROTATION
    if (Count() && *Count() < kPlaces) return Game(t);
    for (int i = 0, n = op == 0x038D ? 9 : op == 0x038E ? 8 : 10; i < n; ++i) SkipOne(t);
}

// A picture between two corners in pixels, turned about its middle (CScriptRectangle of 0x3C bytes). The game's turned
// picture lies head down at 0 degrees.
bool Picture(uint32_t texture, float x1, float y1, float x2, float y2, float degrees, const int32_t (&colour)[4]) {
    static auto* list = (uint8_t*)game::Addr("_ZN11CTheScripts15IntroRectanglesE");
    auto sprite = (int)((texture - memory::kSprites) / kSpriteStep);
    if (texture < memory::kSprites || !Loaded(sprite) || !list || !Count() || *Count() >= kPlaces) return false;
    uint8_t* r = list + (*Count())++ * 0x3C;
    Field<int32_t>(r, 0) = 5;
    Field<int16_t>(r, 6) = (int16_t)(sprite - 1);
    float corners[4] = {x1, y1, x2, y2};
    for (int i = 0; i < 4; ++i) Field<float>(r, 8 + i * 4) = corners[i];
    Field<float>(r, 0x18) = (degrees + 180) * 0.017453293f;
    for (int i = 0; i < 4; ++i) r[0x1C + i] = (uint8_t)colour[i];
    r[0x20] = 0;
    return true;
}

void Plus(Thread& t, uint16_t) {  // DRAW_TEXTURE_PLUS. Its moment of the frame, its depth and its mask are not the game's list's
    auto texture = (uint32_t)In(t);
    In(t);
    float x = InF(t), y = InF(t), w = InF(t), h = InF(t), angle = InF(t);
    InF(t);
    bool narrow = In(t);
    In(t);
    In(t);
    int32_t colour[4];
    for (int32_t& c : colour) c = In(t);
    Size s = Screen();
    float kx = s.w / 640, ky = s.h / 448;
    if (narrow) w *= (640.0f / 448) / (s.w / s.h);
    If(t, !t.ended && Picture(texture, kx * (x - w / 2), ky * (y - h / 2), kx * (x + w / 2), ky * (y + h / 2), angle, colour));
}

void Between(Thread& t, uint16_t op) {  // DRAW_2D_SPRITE; with a gradient: one colour, the first corner's
    auto texture = (uint32_t)In(t);
    float x1 = InF(t), y1 = InF(t), x2 = InF(t), y2 = InF(t);
    int32_t colour[4];
    for (int32_t& c : colour) c = In(t);
    if (op == 0x0D7F)
        for (int i = 0; i < 12; ++i) In(t);
    float angle = InF(t);
    If(t, !t.ended && Picture(texture, x1, y1, x2, y2, angle, colour));
}

}  // namespace

void AddDrawing() {
    Add(0x038D, Guarded);
    Add(0x038E, Guarded);
    Add(0x074B, Guarded);
    Add(0x0E3C, [](Thread& t, uint16_t) {
        int32_t sprite = In(t);
        Out(t, Loaded(sprite) ? (int32_t)(memory::kSprites + (uint32_t)sprite * kSpriteStep) : 0);
    });
    Add(0x0E1E, Plus);
    Add(0x0D7E, Between);
    Add(0x0D7F, Between);
}

}  // namespace coop::cleo

#pragma once
// SkyGFX's colour filter and brightness (its ColorFilter_Patch and BrightnessRGBGrade_Patch) as an input of the game's
// CPostEffects::MobileRender. SkyGFX cuts into the middle of that function by its stack of 2.10; here the function runs
// whole over its own colours of the time of day (CTimeCycle::m_CurrentColours) with the filter's matrix in them.
// Checked by E:/GTA COOP Tests/unit/colour-filter (the game's own code in an emulator).
#include <algorithm>
#include <cmath>
#include <cstring>

namespace coop::skygfx {

enum FilterMode : int { FILTER_PHONE, FILTER_PS2, FILTER_PC, FILTER_NONE, FILTER_MODES };  // SkyGFX's g_nColorFilter

// The fields of m_CurrentColours from +0x78 to its end, floats: two colours with their alpha, 0 to 255, then the rows of
// the matrix the picture goes through (what each of red, green, blue is made of, and a constant added).
struct FilterColours {
    float first[4], second[4];
    float between[5];
    float matrix[3][4];
};
static_assert(sizeof(FilterColours) == 0xDC - 0x78);

// Puts the filter into `c`. false: leave the game's (its own filter, or both colours black: there is no time of day yet).
// `light1`, `light2`: what the game multiplies the colours by before the filter (the riots, the dark places); `alphaScale`:
// SkyGFX's g_fPostFXAlphaDiv; `brightness`: added to what each colour is made of, 0 at the middle of the game's slider.
// Both colours become one grey then: the game scales the matrix's diagonal by their direction, and a grey's scale is 1.
inline bool ApplyFilter(FilterColours& c, int mode, float light1, float light2, float alphaScale, float brightness) {
    if (mode <= FILTER_PHONE || mode >= FILTER_MODES) return false;
    auto lit = [](float v, float light) { return std::trunc(std::clamp(v * light, 0.0f, 255.0f)); };  // a byte, as there
    const float k1 = c.first[3] * alphaScale, k2 = c.second[3] * alphaScale;
    float diagonal[3], sum = 0;
    for (int i = 0; i < 3; ++i) {
        const float a = lit(c.first[i], light1), b = lit(c.second[i], light2);
        sum += a + b;
        diagonal[i] = mode == FILTER_PS2 ? (a + k2 * b) / 128 : mode == FILTER_PC ? 1 + (k1 * a + k2 * b) / 256 : 1;
    }
    if (!(sum > 0)) return false;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 4; ++j) c.matrix[i][j] = j < 3 ? brightness + (i == j ? diagonal[i] : 0) : 0;
        c.first[i] = c.second[i] = 128;
    }
    c.first[3] = c.second[3] = 255;
    return true;
}

}  // namespace coop::skygfx

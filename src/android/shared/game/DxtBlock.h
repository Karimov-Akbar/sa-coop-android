#pragma once
// One DXT1 colour block with alpha unpacked into GL_UNSIGNED_SHORT_5_5_5_1 pixels (06.12.2026). On a GPU without DXT the
// game unpacks a PC texture's blocks to raw pixels (dxtSwizzler_CreateUncompressedTexture16 on the render thread), DXT1
// with alpha (a 1555 raster) into 5551. Its block decoder (dxtSwizzler_DecodeDXTColorBlock, REA) turns the block's four
// 565 colours into 5551 only when the fourth one is nought: a block of four colours went up as its 565 numbers read as
// 5551, the colours scrambled and the lowest bit of blue taken for alpha (the packs' skins with such a texture, SFR11,
// SFR12, SFR16, were patches of noise on a phone without DXT). Here as a PC's Direct3D decodes it: three colours and a
// see-through one when the first colour is not above the second, four otherwise, each third truncated as the game's own
// 565 decoding does. No game code: unit\test_dxt_alpha.cpp in the tests checks it.
#include <cstdint>

namespace coop::game::dxt {

// The game's output type of 5551 pixels (GL_UNSIGNED_SHORT_5_5_5_1), the one this decodes
constexpr uint32_t kRgba5551 = 0x8034;

// block: its 8 bytes (two 565 colours, then a byte of 2-bit indices per row, the first pixel in the lowest bits); out:
// the block's first pixel, pitch the pixels of a row; dxt1: a block may have three colours (false: always four)
inline void DecodeDxt1Alpha(const uint8_t* block, uint16_t* out, uint32_t pitch, bool dxt1) {
    const uint32_t c[2] = {(uint32_t)(block[0] | block[1] << 8), (uint32_t)(block[2] | block[3] << 8)};
    uint32_t r[4], g[4], b[4];
    for (int i = 0; i < 2; ++i) r[i] = c[i] >> 11, g[i] = c[i] >> 5 & 63, b[i] = c[i] & 31;
    const bool three = dxt1 && c[0] <= c[1];
    if (three) {
        r[2] = (r[0] + r[1]) / 2, g[2] = (g[0] + g[1]) / 2, b[2] = (b[0] + b[1]) / 2;
        r[3] = g[3] = b[3] = 0;
    } else {
        r[2] = (2 * r[0] + r[1]) / 3, g[2] = (2 * g[0] + g[1]) / 3, b[2] = (2 * b[0] + b[1]) / 3;
        r[3] = (r[0] + 2 * r[1]) / 3, g[3] = (g[0] + 2 * g[1]) / 3, b[3] = (b[0] + 2 * b[1]) / 3;
    }
    uint16_t pal[4];
    for (int i = 0; i < 4; ++i) pal[i] = (uint16_t)(r[i] << 11 | (g[i] >> 1) << 6 | b[i] << 1 | 1);  // green to 5 bits
    if (three) pal[3] = 0;  // see-through
    for (uint32_t y = 0; y < 4; ++y)
        for (uint32_t x = 0; x < 4; ++x) out[y * pitch + x] = pal[block[4 + y] >> (2 * x) & 3];
}

}  // namespace coop::game::dxt

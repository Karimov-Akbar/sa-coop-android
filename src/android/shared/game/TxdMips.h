#pragma once
// A PC texture dictionary made safe for this game (25.11): the skin packs' and the players' own .txd are D3D8/D3D9 ones,
// most DXT with mip levels down to 1x1. The phone's GPU has no DXT, and the game unpacks each level to raw pixels in whole
// 4x4 blocks into a buffer of the level's exact size (RQ_Command_rqTextureMip on the render thread): a level whose side is
// not a multiple of 4 (2x2, 1x1, 90x90) was written past its buffer, and the heap's headers went bad (crashes in the
// render queue's free, in a col model's free, in a std::map, in Java's finalizer). Fewer levels cannot be given: with
// two or more _rwOpenGLNativeTextureReadD3D9 reads levels until 1x1 whatever the count says. So a DXT texture keeps its
// first level alone, without mipmaps (a skin far off shimmers a little more); one whose first level does not divide by 4
// cannot be made safe. The rest of the bytes stays as it was. No game code: unit\test_txd_mips.cpp in the tests checks it
// on the packs' files.
#include <cstdint>
#include <cstring>
#include <vector>

namespace coop::game::txd {

namespace detail {
inline uint32_t U32(const std::vector<uint8_t>& b, size_t at) {
    uint32_t v;
    memcpy(&v, b.data() + at, 4);
    return v;
}
inline void Put32(std::vector<uint8_t>& b, size_t at, uint32_t v) { memcpy(b.data() + at, &v, 4); }
}  // namespace detail

constexpr int kUnsafe = -1;

// Cuts in place; the number of textures cut comes back (0: none needed, or not a dictionary it can walk), kUnsafe when a
// DXT texture's first level does not divide by 4 (the bytes are left as they were then)
inline int CutOddMips(std::vector<uint8_t>& b) {
    using detail::Put32;
    using detail::U32;
    constexpr uint32_t kDictionary = 0x16, kNative = 0x15, kStruct = 0x01;
    constexpr size_t kHeader = 88;  // a D3D8/D3D9 native texture's fixed part, the levels after it
    if (b.size() < 12 || U32(b, 0) != kDictionary) return 0;
    size_t dictEnd = 12 + (size_t)U32(b, 4);
    if (dictEnd > b.size()) return 0;
    std::vector<uint8_t> out(b.begin(), b.begin() + 12);
    int cut = 0;
    size_t pos = 12;
    while (pos + 12 <= dictEnd) {
        size_t end = pos + 12 + (size_t)U32(b, pos + 4);
        if (end > dictEnd || end < pos + 12) return 0;
        auto copy = [&] { out.insert(out.end(), b.begin() + (long)pos, b.begin() + (long)end); };
        size_t s = pos + 24;  // the native's struct body
        if (U32(b, pos) != kNative || s > end || U32(b, pos + 12) != kStruct) {
            copy(), pos = end;
            continue;
        }
        size_t sEnd = s + (size_t)U32(b, pos + 16);
        uint32_t platform = sEnd <= end && sEnd >= s + kHeader ? U32(b, s) : 0;
        bool dxt = false;
        if (platform == 9) {  // D3D9: its format a FourCC
            uint32_t f = U32(b, s + 76);
            dxt = f == 0x31545844 || f == 0x32545844 || f == 0x33545844 || f == 0x34545844 || f == 0x35545844;  // DXT1-5
        } else if (platform == 8) {  // D3D8: a compression byte
            dxt = b[s + 87] != 0;
        }
        if (!dxt) {
            copy(), pos = end;
            continue;
        }
        uint32_t w = (uint32_t)(b[s + 80] | b[s + 81] << 8), h = (uint32_t)(b[s + 82] | b[s + 83] << 8);
        if (!w || !h || w % 4 || h % 4) return kUnsafe;
        int levels = b[s + 85];
        // the first level's own size, whole inside the struct
        size_t first = s + kHeader;
        if (levels < 1 || first + 4 > sEnd || first + 4 + (size_t)U32(b, first) > sEnd) {
            copy(), pos = end;
            continue;
        }
        size_t firstEnd = first + 4 + (size_t)U32(b, first);
        uint32_t format = U32(b, s + 72);
        if (levels == 1 && !(format & 0x9000u)) {
            copy(), pos = end;
            continue;
        }
        // the native: its header, its struct's header, the fixed part with one level, that level, whatever followed the
        // levels inside the struct, then the rest of the native after its struct (its extension), each as it was
        size_t at = first;
        for (int i = 0; i < levels && at + 4 <= sEnd && at + 4 + (size_t)U32(b, at) <= sEnd; ++i) at += 4 + (size_t)U32(b, at);
        std::vector<uint8_t> st(b.begin() + (long)s, b.begin() + (long)firstEnd);
        st.insert(st.end(), b.begin() + (long)at, b.begin() + (long)sEnd);
        st[85] = 1;
        Put32(st, 72, format & ~0x9000u);  // rwRASTERFORMATMIPMAP 0x8000, AUTOMIPMAP 0x1000
        if (platform == 9) st[87] &= (uint8_t)~0x04;  // its own auto mipmaps
        size_t at0 = out.size();
        out.insert(out.end(), b.begin() + (long)pos, b.begin() + (long)pos + 24);
        out.insert(out.end(), st.begin(), st.end());
        out.insert(out.end(), b.begin() + (long)sEnd, b.begin() + (long)end);
        Put32(out, at0 + 4, (uint32_t)(out.size() - at0 - 12));
        Put32(out, at0 + 16, (uint32_t)st.size());
        ++cut;
        pos = end;
    }
    if (!cut) return 0;
    out.insert(out.end(), b.begin() + (long)pos, b.end());  // after the dictionary: as it was
    Put32(out, 4, (uint32_t)(out.size() - 12 - (b.size() - dictEnd)));
    b.swap(out);
    return cut;
}

// A D3D9 texture of X8R8G8B8 (D3DFMT 22) made opaque (06.12.2026): Direct3D on a PC never reads its fourth byte, but
// _rwOpenGLNativeTextureReadD3D9 (REA) gives formats 21 and 22 alike an 8888 raster with alpha and keeps that byte as the
// alpha, only swapping red and blue. A file with noughts there (GANGRL3, WFYST, WMYMOUN of the beta pack and others) was
// see-through on the phone, the body gone or in holes. Every level's fourth byte becomes 255, as a PC sees it; the
// sizes stay. In place; the number of textures changed comes back.
inline int OpaqueX8(std::vector<uint8_t>& b) {
    using detail::U32;
    constexpr uint32_t kDictionary = 0x16, kNative = 0x15, kStruct = 0x01, kX8R8G8B8 = 22;
    constexpr size_t kHeader = 88;
    if (b.size() < 12 || U32(b, 0) != kDictionary) return 0;
    size_t dictEnd = 12 + (size_t)U32(b, 4);
    if (dictEnd > b.size()) return 0;
    int made = 0;
    for (size_t pos = 12; pos + 12 <= dictEnd;) {
        size_t end = pos + 12 + (size_t)U32(b, pos + 4);
        if (end > dictEnd || end < pos + 12) break;
        size_t s = pos + 24;
        size_t sEnd = s <= end && U32(b, pos) == kNative && U32(b, pos + 12) == kStruct ? s + (size_t)U32(b, pos + 16) : 0;
        if (sEnd <= end && sEnd >= s + kHeader && U32(b, s) == 9 && U32(b, s + 76) == kX8R8G8B8) {
            bool changed = false;
            size_t at = s + kHeader;
            for (int i = 0; i < b[s + 85] && at + 4 <= sEnd && at + 4 + (size_t)U32(b, at) <= sEnd; ++i) {
                size_t levelEnd = at + 4 + (size_t)U32(b, at);
                for (size_t p = at + 4 + 3; p < levelEnd; p += 4) {
                    changed |= b[p] != 0xFF;
                    b[p] = 0xFF;
                }
                at = levelEnd;
            }
            made += changed;
        }
        pos = end;
    }
    return made;
}

}  // namespace coop::game::txd

#pragma once
// A line of the phone's text (16 bits a letter) without CJ's name by the PC's rules (SceneLines.h: 8-bit text, English
// and SanLTD's Russian). No game code here: the tests build it alone (E:\GTA COOP Tests\unit\test_shown_text.cpp).
//  * Its letters go through the rules as SanLTD's bytes: ASCII as it is; the Russian text of this build (russian.gxt: А-Я
//    0x80-0x9F, а-я 0xA0-0xBF, no Ё) as SanLTD writes them, its Latin look-alikes and its own bytes for the letters the
//    rules know (his names, their endings, "Эй", "Йоу"), any other letter 0x97 (its capital 0x80). This translation calls
//    him "Си-Джей" too (428 lines against "Карл"'s 436): in any of its cases it goes through as "CJ".
//  * Back to the phone's letters by aligning the rules' result with what went in (the longest common sequence, a capital
//    of a letter counting as the letter): what stayed is the original letters, a capital the rules made at a sentence's
//    start the original's capital, what they put in (", ", "...", a space) ASCII. A result that cannot be aligned so
//    leaves the line as it is.
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "features/skins/SceneLines.h"

namespace coop::skin {

namespace shown_text {

inline char Sanltd(char16_t c) {
    // a letter the rules do not know: 0x97, its capital 0x80 (SanLTD's small and capital places, RussianCapital 0x17 apart),
    // so a sentence the rules start anew gets its capital
    static const char kCaps[32] = {'A',    '\x80', '\x8B', '\x80', '\x83', 'E',    '\x84', '\x80', '\x85', '\x86', 'K',
                                   '\x87', '\x96', '\xAD', 'O',    '\x80', 'P',    'C',    'T',    '\x80', '\x80', 'X',
                                   '\x80', '\x80', '\x80', '\x80', '\x80', '\x80', '\x80', '\x93', '\x80', '\x80'};
    static const char kSmall[32] = {'a',    '\x97', '\xA2', '\x97', '\x97', 'e',    '\x9B', '\x97', '\x9C', '\x9D', '\x97',
                                    '\x9E', '\xAF', '\xAE', 'o',    '\x97', 'p',    'c',    '\xA6', 'y',    '\x97', 'x',
                                    '\x97', '\x97', '\x97', '\x97', '\x97', '\xA8', '\x97', '\x97', '\x97', '\x97'};
    if (c < 0x80) return (char)c;
    if (c <= 0x9F) return kCaps[c - 0x80];
    if (c <= 0xBF) return kSmall[c - 0xA0];
    return '\x97';
}
inline bool Letter(char16_t c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0x80 && c <= 0xBF); }

// "Си-Джей" in any of its cases (Си-Дже-й, -я, -ю, -ем, -е; "СИ-ДЖЕЙ", the hyphen or none) as a whole word at i: its
// length, 0 for none
inline size_t CjToken(const char16_t* t, size_t i) {
    static const char16_t kSmall[] = {0x91, 0xA8, '-', 0x84, 0xA6, 0xA5};  // Си-Дже
    static const char16_t kCaps[] = {0x91, 0x88, '-', 0x84, 0x86, 0x85};   // СИ-ДЖЕ
    if (i && Letter(t[i - 1])) return 0;
    for (const char16_t* w : {kSmall, kCaps}) {
        size_t n = 0;
        bool whole = true;
        for (size_t k = 0; k < 6 && whole; ++k) {
            if (k == 2 && t[i + n] != '-') continue;  // no hyphen
            whole = t[i + n] == w[k];
            n += whole;
        }
        if (!whole) continue;
        bool caps = w == kCaps;
        char16_t y = caps ? 0x89 : 0xA9, ya = caps ? 0x9F : 0xBF, yu = caps ? 0x9E : 0xBE, e = caps ? 0x85 : 0xA5,
                 m = caps ? 0x8C : 0xAC;
        size_t end = t[i + n] == y || t[i + n] == ya || t[i + n] == yu ? n + 1 : t[i + n] == e ? n + 1 + (t[i + n + 1] == m) : n;
        return end > n && !Letter(t[i + end]) ? end : 0;
    }
    return 0;
}

inline char Capital(char c) {  // the rules' capital of a letter (ASCII, SanLTD's: see RussianCapital)
    if (c >= 'a' && c <= 'z') return (char)(c - 'a' + 'A');
    return scene_lines::RussianCapital(c);
}
inline char16_t Capital16(char16_t c) {  // this build's
    if (c >= 'a' && c <= 'z') return (char16_t)(c - 'a' + 'A');
    return c >= 0xA0 && c <= 0xBF ? (char16_t)(c - 0x20) : c;
}

}  // namespace shown_text

// The line as it is shown without his name. `same`: it names nobody (out is empty then); out empty and not same: it was
// his name alone.
inline std::u16string WithoutName16(const char16_t* text, bool& same, size_t limit = 400) {
    using namespace shown_text;
    same = true;
    std::string line;
    std::vector<std::pair<size_t, size_t>> from;  // the original letters each byte stands for
    size_t len = 0;
    while (len < limit && text[len]) ++len;
    for (size_t i = 0; i < len;) {
        if (size_t n = CjToken(text, i)) {
            line += "CJ";
            from.push_back({i, i + n}), from.push_back({i + n, i + n});
            i += n;
            continue;
        }
        line += Sanltd(text[i]);
        from.push_back({i, i + 1});
        ++i;
    }
    std::string shown = WithoutName(line);
    if (shown == line) return {};
    same = false;
    if (shown.empty()) return {};
    size_t n = line.size(), m = shown.size();
    auto alike = [&](size_t i, size_t j) { return line[i] == shown[j] || Capital(line[i]) == shown[j]; };
    std::vector<uint16_t> lcs((n + 1) * (m + 1), 0);  // lcs[i][j]: of line from i, shown from j
    for (size_t i = n; i-- > 0;)
        for (size_t j = m; j-- > 0;)
            lcs[i * (m + 1) + j] = alike(i, j) ? lcs[(i + 1) * (m + 1) + j + 1] + 1
                                               : std::max(lcs[(i + 1) * (m + 1) + j], lcs[i * (m + 1) + j + 1]);
    std::u16string out;
    size_t i = 0, j = 0;
    while (j < m) {
        if (i < n && alike(i, j) && lcs[i * (m + 1) + j] == lcs[(i + 1) * (m + 1) + j + 1] + 1) {
            bool capital = line[i] != shown[j];
            for (size_t k = from[i].first; k < from[i].second; ++k)
                out += capital && k == from[i].first ? Capital16(text[k]) : text[k];
            ++i, ++j;
        } else if (i < n && lcs[(i + 1) * (m + 1) + j] >= lcs[i * (m + 1) + j + 1]) {
            ++i;  // taken out by the rules
        } else {
            if ((unsigned char)shown[j] >= 0x80) {  // put in: only marks and spaces are
                same = true;
                return {};
            }
            out += (char16_t)(unsigned char)shown[j++];
        }
    }
    return out;
}

}  // namespace coop::skin

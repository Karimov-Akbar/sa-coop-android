// The commands about texts: labels of the scripts' own, messages on the screen, letters.
#include <strings.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <unordered_map>

#include "common/lib/i18n/I18n.h"
#include "features/cleo/CleoThread.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"

namespace coop::cleo {

namespace {

// ---- labels. The game keeps the pointer a label's text was given by for as long as it shows it, so a text's place is
// never freed: its label's next one is written over it, in this world or in another.
struct Letters {
    std::unique_ptr<int16_t[]> at;
    size_t room = 0;
    bool used = false;
};
std::unordered_map<std::string, Letters> g_labels;
std::vector<std::unique_ptr<int16_t[]>> g_outgrown;

std::string Upper(std::string key) {
    for (char& c : key) c = (char)toupper((unsigned char)c);
    return key;
}

void Put(int16_t* to, const std::string& text, size_t n) {
    for (size_t i = 0; i < n; ++i) to[i] = (uint8_t)text[i];
    to[n] = 0;
}

std::string OfLabel(const std::string& key) {
    static auto get = game::Fn<const int16_t* (*)(void*, const char*)>("_ZN5CText3GetEPKc");
    static void* texts = (void*)game::Addr("TheText");
    const int16_t* p = LabelText(key);
    if (!p && get && texts) p = get(texts, key.c_str());
    std::string out;
    for (; p && *p && out.size() < 255; ++p) out += *p > 0 && *p < 256 ? (char)*p : '?';
    return out;
}

// ---- messages: the game keeps their pointers too, eight at most of a kind
int16_t* Message(const std::string& text) {
    static int16_t ring[64][256];
    static int at = 0;
    at = (at + 1) % 64;
    Put(ring[at], text, std::min<size_t>(text.size(), 255));
    return ring[at];
}
const char kNoKey[8] = "";

void Help(const std::string& text) {
    static auto show = game::Fn<void (*)(const char*, int16_t*, bool, bool, bool, uint32_t)>("_ZN4CHud14SetHelpMessageEPKcPsbbbj");
    if (show) show(kNoKey, Message(text), true, false, false, 0);
}
void Big(const std::string& text, int32_t milliseconds, int32_t style) {
    static auto show = game::Fn<void (*)(int16_t*, uint32_t, uint16_t)>("_ZN9CMessages13AddBigMessageEPsjt");
    if (show && style >= 1 && style <= 7) show(Message(text), (uint32_t)std::max(milliseconds, 0), (uint16_t)(style - 1));
}
void Line(const std::string& text, int32_t milliseconds, bool now) {
    using Show = void (*)(const char*, int16_t*, uint32_t, uint16_t, bool);
    static auto later = game::Fn<Show>("_ZN9CMessages10AddMessageEPKcPsjtb"), atOnce = game::Fn<Show>("_ZN9CMessages15AddMessageJumpQEPKcPsjtb");
    if (Show show = now ? atOnce : later) show(kNoKey, Message(text), (uint32_t)std::max(milliseconds, 0), 0, false);
}

// ---- a text's parts by a format, as sscanf reads them: each conversion by itself, and what it read goes to the script
int g_scanned;  // letters of the text the last Scan took
int Scan(Thread& t, const std::string& text, const std::string& format) {
    size_t at = 0;
    int stored = 0;
    auto spaces = [&] { while (at < text.size() && isspace((unsigned char)text[at])) ++at; };
    for (size_t i = 0; i < format.size() && !t.ended;) {
        if (isspace((unsigned char)format[i])) {
            spaces();
            ++i;
            continue;
        }
        if (format[i] != '%' || (i + 1 < format.size() && format[i + 1] == '%')) {
            if (format[i] == '%') spaces(), ++i;
            if (at >= text.size() || text[at] != format[i]) break;
            ++at, ++i;
            continue;
        }
        size_t k = i + 1;
        bool skip = k < format.size() && format[k] == '*';
        if (skip) ++k;
        std::string digits;
        while (k < format.size() && isdigit((unsigned char)format[k])) digits += format[k++];
        int width = digits.empty() ? 0 : std::clamp(atoi(digits.substr(0, 4).c_str()), 1, 250);
        while (k < format.size() && strchr("hlLqjzt", format[k])) ++k;
        if (k >= format.size()) break;
        size_t kind = k++;
        if (format[kind] == '[') {  // up to its ] past a first one
            if (k < format.size() && format[k] == '^') ++k;
            if (k < format.size() && format[k] == ']') ++k;
            while (k < format.size() && format[k] != ']') ++k;
            if (k >= format.size()) break;
            ++k;
        }
        i = k;
        char c = format[kind], letters[256] = {};
        if (c == 'n') {
            if (!skip && Left(t)) Out(t, (int32_t)at);
            continue;
        }
        bool isText = c == 's' || c == '[' || c == 'c', isFloat = strchr("aAeEfFgG", c), isWhole = strchr("dioxXup", c);
        if (!isText && !isFloat && !isWhole) break;
        if (at >= text.size()) break;
        std::string one = "%" + std::to_string(width ? width : c == 'c' ? 1 : 250) + format.substr(kind, k - kind) + "%n";
        int took = -1, whole = 0;
        float number = 0;
        void* to = isText ? (void*)letters : isFloat ? (void*)&number : (void*)&whole;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
        int read = sscanf(text.c_str() + at, one.c_str(), to, &took);
#pragma clang diagnostic pop
        if (read < 1 || took < 0) break;
        at += (size_t)took;
        if (skip) continue;
        if (!Left(t)) break;
        if (isFloat) OutF(t, number);
        else if (isWhole || c == 'c') Out(t, c == 'c' ? (int32_t)(uint8_t)letters[0] : whole);
        else if (TextRoom(t)) OutText(t, letters);
        else if (auto* place = (char*)Var(t)) snprintf(place, 16, "%s", letters);  // numbers' own place taken for the text's
        ++stored;
    }
    g_scanned = (int)at;
    return stored;
}

void TwoTexts(Thread& t, uint16_t op) {
    std::string a = InText(t), b = InText(t);
    bool anyCase = In(t);
    const char *x = a.c_str(), *y = b.c_str();
    bool longer = a.size() >= b.size();
    bool yes = false;
    if (op == 0x2601) yes = (anyCase ? strcasecmp(x, y) : strcmp(x, y)) == 0;
    if (op == 0x2602) yes = (anyCase ? strcasestr(x, y) : strstr(x, y)) != nullptr;
    if (op == 0x2603) yes = (anyCase ? strncasecmp(x, y, b.size()) : strncmp(x, y, b.size())) == 0;
    if (op == 0x2604) yes = longer && (anyCase ? strcasecmp(x + a.size() - b.size(), y) : strcmp(x + a.size() - b.size(), y)) == 0;
    If(t, yes);
}

// A text changed where it lies: in a text variable, or at an address
template <typename Change>
void InPlace(Thread& t, Change change) {
    uint8_t* place = t.s.ip;
    std::string text = InText(t);
    change(text);
    OutTextAt(t, place, text);
}

void Printed(Thread& t, uint16_t op) {  // a format first, then the time (and the style), then what goes into it
    std::string format = InText(t);
    int32_t time = op == 0x0ACE ? 0 : In(t), style = op == 0x0ACF ? In(t) : 0;
    std::string text = Format(t, format);
    SkipRest(t);
    if (t.ended) return;
    if (op == 0x0ACE) Help(text);
    else if (op == 0x0ACF) Big(text, time, style);
    else Line(text, time, op == 0x0AD1);
}

const char* Country() {
    using enum i18n::Lang;
    switch (i18n::Current()) {
        case Ru: return "RU";
        case Pt: return "BR";
        case Es: return "ES";
        case Zh: return "CN";
        case Id: return "ID";
        case Pl: return "PL";
        case De: return "DE";
        case Uk: return "UA";
        case Tr: return "TR";
        case Fr: return "FR";
        default: return "US";
    }
}

}  // namespace

const int16_t* SetLabel(const std::string& key, const std::string& text) {
    Letters& l = g_labels[Upper(key.substr(0, 31))];
    if (l.room <= text.size()) {
        if (l.at) g_outgrown.push_back(std::move(l.at));
        l.room = std::max<size_t>(text.size() + 1, 128);
        l.at = std::make_unique<int16_t[]>(l.room);
    }
    Put(l.at.get(), text, text.size());
    l.used = true;
    return l.at.get();
}

void DropLabel(const std::string& key) {
    auto it = g_labels.find(Upper(key.substr(0, 31)));
    if (it != g_labels.end()) it->second.used = false;
}

const int16_t* LabelText(const std::string& key) {
    if (g_labels.empty()) return nullptr;
    auto it = g_labels.find(Upper(key.substr(0, 31)));
    return it != g_labels.end() && it->second.used ? it->second.at.get() : nullptr;
}

void ForgetTexts() {
    for (auto& [key, l] : g_labels) l.used = false;
}

int ScanText(Thread& t, const std::string& text, const std::string& format, int& letters) {
    int stored = Scan(t, text, format);
    letters = g_scanned;
    return stored;
}

void AddTexts() {
    // on the screen
    Add(0x0ACA, [](Thread& t, uint16_t) {
        std::string text = InText(t);
        if (!t.ended) Help(text);
    });
    Add(0x0ACB, [](Thread& t, uint16_t) {
        std::string text = InText(t);
        int32_t time = In(t), style = In(t);
        if (!t.ended) Big(text, time, style);
    });
    auto line = [](Thread& t, uint16_t op) {
        std::string text = InText(t);
        int32_t time = In(t);
        if (!t.ended) Line(text, time, op == 0x0ACD);
    };
    Add(0x0ACC, line);
    Add(0x0ACD, line);
    for (uint16_t op = 0x0ACE; op <= 0x0AD1; ++op) Add(op, Printed);
    Add(0x2605, [](Thread& t, uint16_t) {  // DISPLAY_TEXT of a text that has no label: one of ours for each of a frame's lines
        static const auto* lines = (const uint16_t*)game::Addr("_ZN11CTheScripts31NumberOfIntroTextLinesThisFrameE");
        float x = InF(t), y = InF(t);
        std::string text = Formatted(t);
        if (t.ended || !lines || *lines >= 96) return;
        char key[8] = {1, 'C', 'L', 'E', 'O', (char)('A' + *lines / 26), (char)('A' + *lines % 26), 0};
        SetLabel(key, text);
        game::Cmd(0x033E).F(x).F(y).S(key).Run();
    });

    // labels
    Add(0x0ADE, [](Thread& t, uint16_t) {
        std::string key = InText(t);
        OutText(t, OfLabel(key));
    });
    Add(0x0ADF, [](Thread& t, uint16_t) {
        std::string key = InText(t), text = InText(t);
        if (!t.ended && !key.empty()) SetLabel(key, text);
    });
    Add(0x2609, [](Thread& t, uint16_t) {
        std::string key = InText(t), text = Formatted(t);
        if (!t.ended && !key.empty()) SetLabel(key, text);
    });
    Add(0x0AE0, [](Thread& t, uint16_t) { DropLabel(InText(t)); });

    // made and taken apart
    Add(0x0AD3, [](Thread& t, uint16_t) {
        uint8_t* to = t.s.ip;
        SkipOne(t);
        std::string text = Formatted(t);
        OutTextAt(t, to, text);
    });
    Add(0x0AD4, [](Thread& t, uint16_t) {
        std::string text = InText(t), format = InText(t);
        int32_t* count = Var(t);
        int asked = Left(t), stored = Scan(t, text, format);
        SkipRest(t);
        if (t.ended) return;
        *count = stored;
        If(t, stored == asked);
    });
    Add(0x0AED, [](Thread& t, uint16_t) {
        uint8_t* number = t.s.ip;
        SkipOne(t);
        std::string format = InText(t);
        uint8_t* to = t.s.ip;
        t.s.ip = number;
        std::string text = Format(t, format);  // the number alone: what the format has more reads the next ones
        t.s.ip = to;
        OutText(t, text);
    });
    Add(0x0CB2, [](Thread& t, uint16_t) { OutF(t, (float)atof(InText(t).c_str())); });
    Add(0x0CB3, [](Thread& t, uint16_t) { Out(t, (int32_t)strtol(InText(t).c_str(), nullptr, 10)); });
    auto copy = [](Thread& t, uint16_t) {
        std::string text = InText(t);
        OutText(t, text);
    };
    Add(0x3A0F, copy);
    Add(0x0D4D, copy);
    Add(0x0EC2, [](Thread& t, uint16_t) { InPlace(t, [](std::string& s) { s = Upper(s); }); });
    Add(0x0EC3, [](Thread& t, uint16_t) {
        InPlace(t, [](std::string& s) {
            for (char& c : s) c = (char)tolower((unsigned char)c);
        });
    });
    Add(0x0EC5, [](Thread& t, uint16_t) {
        uint8_t* place = t.s.ip;
        std::string text = InText(t);
        int32_t at = In(t);
        if (at >= 0 && at < (int32_t)text.size()) OutTextAt(t, place, text.substr(0, (size_t)at));
    });

    // asked about
    auto length = [](Thread& t, uint16_t op) {
        auto n = (int32_t)InText(t).size();
        if (op == 0x2608) Out(t, n);
        else OutIf(t, n, n > 0);
    };
    Add(0x2608, length);
    Add(0x0D4C, length);
    Add(0x2600, [](Thread& t, uint16_t) { If(t, InText(t).empty()); });
    for (uint16_t op = 0x2601; op <= 0x2604; ++op) Add(op, TwoTexts);
    Add(0x2704, [](Thread& t, uint16_t) { If(t, TextNext(t) ? !InText(t).empty() : In(t) != 0); });
    Add(0x0E80, [](Thread& t, uint16_t) {  // up to the shorter one's end
        std::string a = InText(t), b = InText(t);
        int32_t most = In(t);
        bool exact = In(t);
        std::string ignored = InText(t);
        if (!exact) a = Upper(a), b = Upper(b);
        bool same = true;
        for (size_t i = 0; (int64_t)i < most && i < a.size() && i < b.size() && same; ++i)
            if (ignored.empty() || (a[i] != ignored[0] && b[i] != ignored[0])) same = a[i] == b[i];
        If(t, same);
    });
    Add(0x0E81, [](Thread& t, uint16_t) {
        std::string text = InText(t);
        text.erase(0, std::min(text.find_first_not_of(' '), text.size()));
        If(t, !text.empty() && (text[0] == '#' || text[0] == ';' || text.compare(0, 2, "//") == 0));
    });
    Add(0x0EC4, [](Thread& t, uint16_t) {
        int32_t last = In(t);
        std::string text = InText(t), part = InText(t);
        size_t at = last ? text.rfind(part) : text.find(part);
        OutIf(t, at == std::string::npos ? -1 : (int32_t)at, at != std::string::npos);
    });
    Add(0x0EC6, [](Thread& t, uint16_t) {
        std::string text = InText(t), letter = InText(t);
        int32_t at = In(t);
        If(t, at >= 0 && at < (int32_t)text.size() && !letter.empty() && text[(size_t)at] == letter[0]);
    });
    Add(0x2707, [](Thread& t, uint16_t) {
        std::vector<std::string> texts;
        for (int n = Left(t); n > 1 && !t.ended; --n) texts.push_back(InText(t));
        if (!t.ended && Left(t)) OutText(t, texts.empty() ? "" : texts[(size_t)rand() % texts.size()]);
        SkipRest(t);
    });

    Add(0x0CB0, [](Thread& t, uint16_t) { OutText(t, i18n::Code(i18n::Current())); });
    Add(0x0CB1, [](Thread& t, uint16_t) { OutText(t, Country()); });
}

}  // namespace coop::cleo

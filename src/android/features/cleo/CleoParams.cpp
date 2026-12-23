// How a command of ours reads its parameters (gta-reversed's eScriptParameterType, the same on the phone). All of it is
// read here and not by the game's own functions: those check neither an array's index nor a local's number.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <set>

#include "common/lib/log/Log.h"
#include "features/cleo/CleoThread.h"
#include "shared/game/Game.h"

namespace coop::cleo {

namespace {

enum Type : uint8_t { END, INT32, GLOBAL, LOCAL, INT8, INT16, FLOAT, GLOBALS, LOCALS, TEXT8, G_TEXT8, L_TEXT8, G_TEXTS8, L_TEXTS8, TEXT, TEXT16, G_TEXT16, L_TEXT16, G_TEXTS16, L_TEXTS16 };

template <typename T>
T At(const uint8_t* p) {
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}

// The length of a parameter with its type, 0 for the end of a list or for none
size_t Length(const uint8_t* p) {
    switch (*p) {
        case INT8: return 2;
        case INT16: case GLOBAL: case LOCAL: case G_TEXT8: case L_TEXT8: case G_TEXT16: case L_TEXT16: return 3;
        case INT32: case FLOAT: return 5;
        case GLOBALS: case LOCALS: case G_TEXTS8: case L_TEXTS8: case G_TEXTS16: case L_TEXTS16: return 7;
        case TEXT8: return 9;
        case TEXT16: return 17;
        case TEXT: return 2 + (size_t)p[1];
        default: return 0;
    }
}

int32_t* Place(Thread& t, bool global, int64_t offset) {
    static auto* space = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    int64_t room = global ? 339000 : (int64_t)(sizeof(Thread::past) + sizeof(Script) - offsetof(Script, locals));
    if (offset < 0 || offset + 16 > room) return nullptr;
    return (int32_t*)((global ? space : (uint8_t*)t.s.locals) + offset);
}

std::string Cut(const void* p, size_t n) { return {(const char*)p, strnlen((const char*)p, n)}; }

size_t RoomOf(uint8_t type) { return type >= G_TEXT8 && type <= L_TEXTS8 ? 8 : type >= G_TEXT16 && type <= L_TEXTS16 ? 16 : 0; }

}  // namespace

bool Inside(const Thread& t, const uint8_t* p, size_t n) { return p >= t.s.base && p + n <= t.s.base + t.code->size; }

int32_t* Var(Thread& t) {
    if (t.ended) return nullptr;
    const uint8_t* p = t.s.ip;
    int32_t* at = nullptr;
    switch (*p) {
        case GLOBAL: case G_TEXT8: case G_TEXT16: at = Place(t, true, At<uint16_t>(p + 1)); break;
        case LOCAL: case L_TEXT8: case L_TEXT16: at = Place(t, false, At<uint16_t>(p + 1) * 4); break;
        case GLOBALS: case LOCALS: case G_TEXTS8: case L_TEXTS8: case G_TEXTS16: case L_TEXTS16: {
            bool indexGlobal = At<int16_t>(p + 5) < 0;
            const int32_t* index = Place(t, indexGlobal, At<uint16_t>(p + 3) * (indexGlobal ? 1 : 4));
            bool global = *p == GLOBALS || *p == G_TEXTS8 || *p == G_TEXTS16;
            int step = std::max((int)RoomOf(*p), 4);
            // a local array counts with the index's low 16 bits, as the game does
            if (index) at = Place(t, global, (int64_t)At<uint16_t>(p + 1) * (global ? 1 : 4) + (int64_t)(global ? *index : (uint16_t)*index) * step);
            break;
        }
        default: End(t, Why::MISTAKE, "a variable is expected"); return nullptr;
    }
    if (!at) End(t, Why::MISTAKE, "a variable outside of the scripts' memory");
    else t.s.ip += Length(p);
    return at;
}

int32_t In(Thread& t) {
    if (t.ended) return 0;
    const uint8_t* p = t.s.ip;
    switch (*p) {
        case INT32: case FLOAT: t.s.ip += 5; return At<int32_t>(p + 1);
        case INT8: t.s.ip += 2; return (int8_t)p[1];
        case INT16: t.s.ip += 3; return At<int16_t>(p + 1);
        case TEXT8: case TEXT: case TEXT16: t.s.ip += Length(p); return 0;  // a text where a number belongs
        default: {
            const int32_t* v = Var(t);
            return v ? *v : 0;
        }
    }
}

float InF(Thread& t) {
    int32_t v = In(t);
    return At<float>((const uint8_t*)&v);
}

void Out(Thread& t, int32_t v) {
    if (int32_t* to = Var(t)) *to = v;
}

void OutF(Thread& t, float v) { Out(t, At<int32_t>((const uint8_t*)&v)); }

bool TextNext(const Thread& t) { return *t.s.ip >= TEXT8 && *t.s.ip <= L_TEXTS16; }

std::string InText(Thread& t) {
    if (t.ended) return {};
    const uint8_t* p = t.s.ip;
    switch (*p) {
        case TEXT8: case TEXT16: t.s.ip += Length(p); return Cut(p + 1, Length(p) - 1);
        case TEXT: t.s.ip += Length(p); return Cut(p + 2, p[1]);
        case INT8: case INT16: {  // CLEOMod: one letter; 0 is no text
            char letter = (char)In(t);
            return letter ? std::string(1, letter) : std::string();
        }
        default:
            if (size_t n = RoomOf(*p)) {
                const int32_t* v = Var(t);
                return v ? Cut(v, n) : std::string();
            }
            return memory::Text((uint32_t)In(t));
    }
}

void OutText(Thread& t, const std::string& text) {
    if (t.ended) return;
    if (size_t room = RoomOf(*t.s.ip)) {
        char* to = (char*)Var(t);
        if (!to) return;
        size_t n = std::min(room - 1, text.size());
        memcpy(to, text.data(), n);
        memset(to + n, 0, room - n);
        return;
    }
    uint32_t address = (uint32_t)In(t);
    if (!t.ended && !memory::PutText(address, text)) Miss(t, "writes a text to", address);
}

void OutTextAt(Thread& t, uint8_t* place, const std::string& text) {
    uint8_t* after = t.s.ip;
    t.s.ip = place;
    OutText(t, text);
    t.s.ip = after;
}

int TextRoom(const Thread& t) { return (int)RoomOf(*t.s.ip); }

void If(Thread& t, bool yes) {
    static auto compare = game::Fn<void (*)(void*, uint8_t)>("_ZN14CRunningScript17UpdateCompareFlagEh");
    if (!t.ended) compare(&t.s, yes);
}

void OutIf(Thread& t, int32_t v, bool yes) {
    Out(t, v);
    If(t, yes);
}

int Left(const Thread& t) {
    int n = 0;
    for (const uint8_t* p = t.s.ip; Inside(t, p, 1) && Length(p); p += Length(p)) ++n;
    return n;
}

int Numbers(const Thread& t) {
    int n = 0;
    for (const uint8_t* p = t.s.ip; n < 9 && Inside(t, p, 1) && *p >= INT32 && *p <= LOCALS; p += Length(p)) ++n;
    return n;
}

void SkipOne(Thread& t) {
    if (t.ended) return;
    size_t n = Length(t.s.ip);
    if (!n) return End(t, Why::MISTAKE, "a parameter is missing");
    t.s.ip += n;
}

void SkipRest(Thread& t) {
    if (t.ended) return;
    while (Inside(t, t.s.ip, 1) && Length(t.s.ip)) t.s.ip += Length(t.s.ip);
    if (!Inside(t, t.s.ip, 1) || *t.s.ip != END) return End(t, Why::MISTAKE, "a list of parameters without its end");
    ++t.s.ip;
}

// The script's format goes over letter by letter and only a number's own part of it reaches snprintf: a wrong or a
// hostile one (%n, an %s without its text) can neither write nor read past the arguments there are
std::string Format(Thread& t, const std::string& format) {
    std::string out;
    for (size_t i = 0; i < format.size() && out.size() < 1000;) {
        if (format[i] != '%') {
            out += format[i++];
            continue;
        }
        if (i + 1 < format.size() && format[i + 1] == '%') {
            out += '%';
            i += 2;
            continue;
        }
        std::string f = "%";
        size_t k = i + 1;
        auto number = [&](int most) {
            if (k < format.size() && format[k] == '*') {
                ++k;
                f += std::to_string(std::min(std::max(In(t), -most), most));
                return;
            }
            std::string digits;
            while (k < format.size() && isdigit((unsigned char)format[k])) digits += format[k++];
            if (!digits.empty()) f += std::to_string(std::min(atoi(digits.substr(0, 6).c_str()), most));
        };
        while (k < format.size() && strchr("0+- #", format[k])) f += format[k++];
        number(200);
        if (k < format.size() && format[k] == '.') {
            f += format[k++];
            number(60);
        }
        while (k < format.size() && strchr("hlLqjzt", format[k])) ++k;  // every number of a script has 32 bits
        if (k >= format.size()) break;
        char kind = format[k++], line[512];
        i = k;
        if (!Length(t.s.ip)) continue;  // no argument for it is left
        switch (kind) {
            case 's': f += 's'; snprintf(line, sizeof line, f.c_str(), InText(t).c_str()); break;
            case 'c': f += 'c'; snprintf(line, sizeof line, f.c_str(), (int)(uint8_t)In(t)); break;
            case 'd': case 'i': f += 'd'; snprintf(line, sizeof line, f.c_str(), In(t)); break;
            case 'u': case 'x': case 'X': case 'o': f += kind; snprintf(line, sizeof line, f.c_str(), (unsigned)In(t)); break;
            case 'a': case 'A': case 'e': case 'E': case 'f': case 'F': case 'g': case 'G':
                f += kind; snprintf(line, sizeof line, f.c_str(), (double)InF(t)); break;
            case 'p': case 'P': snprintf(line, sizeof line, kind == 'p' ? "%08x" : "%08X", (unsigned)In(t)); break;
            default: In(t); line[0] = 0; break;
        }
        out += line;
    }
    return out;
}

std::string Formatted(Thread& t) {
    std::string format = InText(t);
    std::string out = Format(t, format);
    SkipRest(t);
    return out;
}

// A label of the script's own (0 and below); one above is main.scm's of the game's 2.0, which is not this one's
bool Label(Thread& t, int32_t label, int& at) {
    if (t.ended) return false;
    if (label > 0 || -(int64_t)label >= (int64_t)t.code->size) {
        End(t, Why::MISTAKE, "a label outside the script");
        return false;
    }
    at = -label;
    return true;
}

void Jump(Thread& t, int32_t label) {
    int at;
    if (Label(t, label, at)) t.s.ip = t.s.base + at;
}

void Miss(const Thread& t, const char* what, uint32_t address) {
    static std::set<std::pair<std::string, uint32_t>> told;
    if (told.size() < 200 && told.insert({t.file + what, address}).second)
        LOGW("CLEO: %s %s %08X, which this game has not", t.file.c_str(), what, (unsigned)address);
}

}  // namespace coop::cleo

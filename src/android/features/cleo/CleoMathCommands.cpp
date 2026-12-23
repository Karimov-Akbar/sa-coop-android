// The commands that only count: whole numbers and their bits, floats, vectors, matrices and quaternions in memory, chance.
#include <sys/time.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <random>

#include "features/cleo/CleoThread.h"
#include "shared/game/Game.h"

namespace coop::cleo {

namespace {

constexpr float kPi = 3.14159265f, kDegree = 57.2957795f;

float Clamp(float v, float least, float most) { return std::isnan(v) ? 0 : v < least ? least : v > most ? most : v; }
float Part(float from, float to, float v) { return Clamp((v - from) / (to - from), 0, 1); }
float Wrapped(float v, float half) {  // into -half to half
    v = fmodf(v + half, half * 2);
    return (v < 0 ? v + half * 2 : v) - half;
}
float Heading(float x, float y) {  // of a way: 0 to the north, against the clock
    float a = atan2f(y, x) * kDegree - 90;
    return std::isnan(a) ? 0 : a < 0 ? a + 360 : a;
}
int32_t Mod(int32_t a, int32_t b) { return b == 0 || b == -1 ? 0 : a % b; }
float Chance() { return (float)((double)rand() / RAND_MAX); }

// ---- the ones of floats alone
struct One {
    uint16_t op;
    float (*f)(float);
};
constexpr One kOne[] = {
    {0x1C00, [](float v) { return v / kDegree; }}, {0x1C01, [](float v) { return v * kDegree; }}, {0x1C04, acosf}, {0x1C05, asinf},
    {0x1C06, atanf}, {0x1C07, cbrtf}, {0x1C08, ceilf}, {0x1C09, cosf}, {0x1C10, coshf}, {0x1C11, expm1f}, {0x1C13, floorf}, {0x1C18, sinf},
    {0x1C19, sinhf}, {0x1C20, tanf}, {0x1C21, tanhf}, {0x1C27, truncf}, {0x1C36, [](float v) { return 1 / sqrtf(v); }}, {0x1C37, tgammaf},
    {0x1C38, lgammaf}, {0x1C40, expf}, {0x1C41, exp2f}, {0x1C42, erff}, {0x1C43, erfcf}, {0x1C50, logbf},
    {0x1C59, [](float v) { return 0.5f - sinf(asinf(1 - 2 * Clamp(v, 0, 1)) / 3); }}, {0x1C60, [](float v) { return Wrapped(v, 180); }},
    {0x1C61, [](float v) { return Wrapped(v, kPi); }},
};
struct Two {
    uint16_t op;
    float (*f)(float, float);
};
constexpr Two kTwo[] = {
    {0x0AEE, powf}, {0x0AEF, [](float v, float base) { return logf(v) / logf(base); }}, {0x1C03, fmodf}, {0x1C12, fdimf}, {0x1C14, hypotf},
    {0x1C16, fmaxf}, {0x1C17, fminf}, {0x1C22, atan2f}, {0x1C24, [](float v, float e) { return ldexpf(v, (int)Clamp(e, -500, 500)); }},
    {0x1C28, remainderf}, {0x1C44, nextafterf}, {0x1C45, nextafterf}, {0x1C46, copysignf}, {0x1C54, hypotf},
};
struct Three {
    uint16_t op;
    float (*f)(float, float, float);
};
constexpr Three kThree[] = {
    {0x1C15, fmaf}, {0x1C30, Clamp}, {0x0EF4, Clamp}, {0x1C53, [](float a, float b, float t) { return a + (b - a) * t; }},
    {0x0EF3, [](float a, float b, float t) { return a + (b - a) * t; }}, {0x1C55, [](float a, float b, float c) { return b * c / a; }},
    {0x1C56, [](float a, float b, float v) { return (v - a) / (b - a); }},
    {0x1C57, [](float a, float b, float v) { return v = Part(a, b, v), v * v * (3 - 2 * v); }},
    {0x1C58, [](float a, float b, float v) { return v = Part(a, b, v), v * v * v * (v * (v * 6 - 15) + 10); }},
};
template <typename Row, size_t N>
const Row& Find(const Row (&rows)[N], uint16_t op) {
    return *std::find_if(rows, rows + N, [&](const Row& r) { return r.op == op; });
}

// ---- whole numbers
int32_t Whole(uint16_t op, int32_t a, int32_t b) {
    uint32_t n = (uint32_t)b & 31;
    switch (op) {
        case 0x0B10: case 0x0B17: return a & b;
        case 0x0B11: case 0x0B18: return a | b;
        case 0x0B12: case 0x0B19: return a ^ b;
        case 0x0B14: case 0x0B1B: case 0x1C02: return Mod(a, b);
        case 0x0B15: case 0x0B1C: return a >> n;
        default: return (int32_t)((uint32_t)a << n);  // 0B16, 0B1D
    }
}

void Bit(Thread& t, uint16_t op) {
    int32_t* v = Var(t);
    int32_t n = In(t);
    bool on = op == 0x2701 || (op == 0x2703 && In(t));
    if (t.ended || n < 0 || n > 31) return;
    uint32_t bit = 1u << n;
    *v = (int32_t)(on ? (uint32_t)*v | bit : (uint32_t)*v & ~bit);
}

// ---- a movement's course (EASE of CLEO+): how far along it is at the part k of its time
float EaseIn(int mode, float k, float back) {
    switch (mode) {
        case 1: return k * k;
        case 2: return k * k * k;
        case 3: return k * k * k * k;
        case 4: return k * k * k * k * k;
        case 5: return 1 - cosf(k * kPi / 2);
        case 6: return k == 0 ? 0 : powf(1024, k - 1);
        case 7: return 1 - sqrtf(std::max(1 - k * k, 0.0f));
        case 8: return k == 0 || k == 1 ? k : -powf(2, 10 * (k - 1)) * sinf((k - 1.1f) * 5 * kPi);
        case 9: return k * k * ((back + 1) * k - back);
        case 10: {
            float b = 1 - k, s = 7.5625f, d = 2.75f;
            if (b < 1 / d) return 1 - s * b * b;
            if (b < 2 / d) return b -= 1.5f / d, 1 - (s * b * b + 0.75f);
            if (b < 2.5f / d) return b -= 2.25f / d, 1 - (s * b * b + 0.9375f);
            return b -= 2.625f / d, 1 - (s * b * b + 0.984375f);
        }
        default: return k;
    }
}
float Ease(int mode, int way, float k) {
    constexpr float kBack = 1.70158f;
    if (way == 0) return EaseIn(mode, k, kBack);
    if (way == 1) return 1 - EaseIn(mode, 1 - k, kBack);
    return k < 0.5f ? EaseIn(mode, k * 2, kBack * 1.525f) / 2 : 1 - EaseIn(mode, 2 - k * 2, kBack * 1.525f) / 2;
}

// ---- things in memory, by their addresses: a vector has 3 floats, a quaternion 4 (x, y, z, then the real part), a matrix
// 16 (RwMatrix: right, up, at and the place, a fourth number after each)
float* Floats(Thread& t, int n, bool write) {
    static float none[16];
    auto address = (uint32_t)In(t);
    auto* p = t.ended ? nullptr : (float*)memory::At(address, (size_t)n * 4, write);
    if (p) return p;
    if (!t.ended) Miss(t, write ? "writes to" : "reads", address);
    memset(none, 0, sizeof none);
    return none;
}
void Fill(Thread& t, uint16_t op) {
    int n = op == 0x0D25 ? 16 : op == 0x0D24 ? 4 : 3;
    float* p = Floats(t, op == 0x0D05 ? 15 : n, true);
    if (op == 0x0D05) p += 12;
    for (int i = 0; i < n; ++i) p[i] = InF(t);
}
void Tell(Thread& t, uint16_t op) {
    const float* p = Floats(t, op == 0x0D06 ? 15 : op == 0x0D29 ? 4 : 3, false);
    if (op == 0x0D06) p += 12;
    for (int i = 0; i < (op == 0x0D29 ? 4 : 3); ++i) OutF(t, p[i]);
}
void Unit(float* v, int n) {
    float length = 0;
    for (int i = 0; i < n; ++i) length += v[i] * v[i];
    length = sqrtf(length);
    for (int i = 0; length > 0 && i < n; ++i) v[i] /= length;
}
void MatrixAngle(Thread& t, uint16_t op) {
    const float* m = Floats(t, 16, false);
    if (op == 0x0D04) return OutF(t, Heading(m[0], m[1]));
    const float* side = op == 0x0D02 ? m : m + 4;
    OutF(t, Heading(side[2], hypotf(side[0], side[1])));
}

}  // namespace

void AddMath() {
    for (const One& o : kOne) Add(o.op, [](Thread& t, uint16_t op) { OutF(t, Find(kOne, op).f(InF(t))); });
    for (const Two& o : kTwo)
        Add(o.op, [](Thread& t, uint16_t op) {
            float a = InF(t), b = InF(t);
            OutF(t, Find(kTwo, op).f(a, b));
        });
    for (const Three& o : kThree)
        Add(o.op, [](Thread& t, uint16_t op) {
            float a = InF(t), b = InF(t), c = InF(t);
            OutF(t, Find(kThree, op).f(a, b, c));
        });

    for (uint16_t op : {0x0B10, 0x0B11, 0x0B12, 0x0B14, 0x0B15, 0x0B16, 0x1C02})
        Add(op, [](Thread& t, uint16_t op) {
            int32_t a = In(t), b = In(t);
            Out(t, Whole(op, a, b));
        });
    for (uint16_t op : {0x0B17, 0x0B18, 0x0B19, 0x0B1B, 0x0B1C, 0x0B1D})
        Add(op, [](Thread& t, uint16_t op) {
            int32_t* v = Var(t);
            int32_t b = In(t);
            if (!t.ended) *v = Whole(op, *v, b);
        });
    Add(0x0B13, [](Thread& t, uint16_t) { Out(t, ~In(t)); });
    Add(0x0B1A, [](Thread& t, uint16_t) {
        if (int32_t* v = Var(t)) *v = ~*v;
    });
    Add(0x0B1E, [](Thread& t, uint16_t) {
        int32_t* v = Var(t);
        int32_t size = In(t);
        if (!t.ended && size >= 1 && size <= 3) *v = (int32_t)((uint32_t)*v << (32 - size * 8)) >> (32 - size * 8);
    });
    Add(0x2700, [](Thread& t, uint16_t) {
        auto v = (uint32_t)In(t);
        int32_t n = In(t);
        If(t, n >= 0 && n < 32 && (v >> n & 1));
    });
    for (uint16_t op : {0x2701, 0x2702, 0x2703}) Add(op, Bit);

    auto clampWhole = [](Thread& t, uint16_t) {
        int32_t v = In(t), least = In(t), most = In(t);
        Out(t, v < least ? least : v > most ? most : v);
    };
    Add(0x1C31, clampWhole);
    Add(0x0EF7, clampWhole);
    Add(0x1C23, [](Thread& t, uint16_t) {
        int e = 0;
        OutF(t, frexpf(InF(t), &e));
        Out(t, e);
    });
    Add(0x1C25, [](Thread& t, uint16_t) {
        float whole = 0;
        OutF(t, modff(InF(t), &whole));
        OutF(t, whole);
    });
    Add(0x1C26, [](Thread& t, uint16_t) {
        float v = InF(t);
        OutF(t, scalbnf(v, std::clamp(In(t), -500, 500)));
    });
    Add(0x1C29, [](Thread& t, uint16_t) { Out(t, std::fpclassify(InF(t))); });
    Add(0x1C39, [](Thread& t, uint16_t) {
        float a = InF(t), b = InF(t);
        int quotient = 0;
        OutF(t, remquof(a, b, &quotient));
        Out(t, quotient);
    });
    Add(0x1C47, [](Thread& t, uint16_t) {
        if (int32_t* v = Var(t)) *v = !*v;
    });
    auto sorted = [](Thread& t, uint16_t op) {  // answers whether they were not in their order already
        int n = op == 0x1C48 ? 2 : 3;
        float* at[3] = {};
        float v[3];
        for (int i = 0; i < n; ++i) at[i] = (float*)Var(t);
        if (t.ended) return;
        for (int i = 0; i < n; ++i) v[i] = *at[i];
        bool order = v[0] < v[1] && (n == 2 || v[1] < v[2]);
        std::sort(v, v + n);
        for (int i = 0; i < n; ++i) *at[i] = v[i];
        If(t, !order);
    };
    Add(0x1C48, sorted);
    Add(0x1C49, sorted);
    Add(0x1C51, [](Thread& t, uint16_t) { Out(t, ilogbf(InF(t))); });
    Add(0x1C52, [](Thread& t, uint16_t) { Out(t, In(t) < 0 ? 0x8000 : 0); });

    // places
    auto distance = [](Thread& t, uint16_t op) {
        int n = op == 0x1C32 ? 3 : 2;
        float a[3], sum = 0;
        for (int i = 0; i < n; ++i) a[i] = InF(t);
        for (int i = 0; i < n; ++i) a[i] -= InF(t), sum += a[i] * a[i];
        OutF(t, sqrtf(sum));
    };
    Add(0x1C32, distance);
    Add(0x1C34, distance);
    auto between = [](Thread& t, uint16_t op) {
        float a[3];
        memcpy(a, Floats(t, 3, false), sizeof a);
        const float* b = Floats(t, 3, false);
        float z = op == 0x1C33 ? a[2] - b[2] : 0;
        OutF(t, sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + z * z));
    };
    Add(0x1C33, between);
    Add(0x1C35, between);
    Add(0x0E27, [](Thread& t, uint16_t) {
        float x = InF(t), y = InF(t);
        x = InF(t) - x;
        OutF(t, Heading(x, InF(t) - y));
    });
    Add(0x0EF0, [](Thread& t, uint16_t) {
        float x = InF(t), y = InF(t), angle = InF(t) / kDegree, length = InF(t);
        OutF(t, x - sinf(angle) * length);
        OutF(t, y + cosf(angle) * length);
    });
    Add(0x0E1F, [](Thread& t, uint16_t) {
        float k = InF(t);
        int32_t mode = In(t), way = In(t);
        OutF(t, Ease(mode, way, k));
    });

    for (uint16_t op : {0x0D05, 0x0D24, 0x0D25, 0x0D26}) Add(op, Fill);
    for (uint16_t op : {0x0D06, 0x0D28, 0x0D29}) Add(op, Tell);
    for (uint16_t op : {0x0D02, 0x0D03, 0x0D04}) Add(op, MatrixAngle);
    Add(0x0D09, [](Thread& t, uint16_t) {
        float *to = Floats(t, 16, true), m[16];
        memcpy(m, Floats(t, 16, false), sizeof m);
        if (!t.ended) memcpy(to, m, sizeof m);
    });
    Add(0x0D0A, [](Thread& t, uint16_t) {  // a place given from a matrix's own
        float m[16];
        memcpy(m, Floats(t, 16, false), sizeof m);
        float x = InF(t), y = InF(t), z = InF(t);
        for (int i = 0; i < 3; ++i) OutF(t, m[12 + i] + m[i] * x + m[4 + i] * y + m[8 + i] * z);
    });
    Add(0x0D07, [](Thread& t, uint16_t) {  // and the other way
        float at[3], m[16];
        for (float& v : at) v = InF(t);
        memcpy(m, Floats(t, 16, false), sizeof m);
        for (int i = 0; i < 3; ++i) at[i] -= m[12 + i];
        for (int i = 0; i < 3; ++i) OutF(t, m[i * 4] * at[0] + m[i * 4 + 1] * at[1] + m[i * 4 + 2] * at[2]);
    });
    Add(0x0D1C, [](Thread& t, uint16_t) { Unit(Floats(t, 3, true), 3); });
    Add(0x0D19, [](Thread& t, uint16_t) {
        float q[4];
        memcpy(q, Floats(t, 4, false), sizeof q);
        Unit(q, 4);
        memcpy(Floats(t, 4, true), q, sizeof q);
    });
    Add(0x0D1A, [](Thread& t, uint16_t) {
        float a[4], b[4];
        memcpy(a, Floats(t, 4, false), sizeof a);
        memcpy(b, Floats(t, 4, false), sizeof b);
        float* q = Floats(t, 4, true);
        q[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
        q[1] = a[3] * b[1] + a[1] * b[3] + a[2] * b[0] - a[0] * b[2];
        q[2] = a[3] * b[2] + a[2] * b[3] + a[0] * b[1] - a[1] * b[0];
        q[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    });

    // chance
    auto pick = [](Thread& t, uint16_t) {
        std::vector<int32_t> values;
        for (int n = Left(t); n > 1 && !t.ended; --n) values.push_back(In(t));
        if (!t.ended && Left(t)) Out(t, values.empty() ? 0 : values[(size_t)rand() % values.size()]);
        SkipRest(t);
    };
    Add(0x2705, pick);
    Add(0x2706, pick);
    Add(0x2708, [](Thread& t, uint16_t) { If(t, Chance() * 100 < InF(t)); });
    Add(0x0E4D, [](Thread& t, uint16_t) { If(t, rand() % 101 <= In(t)); });
    Add(0x0EBC, [](Thread& t, uint16_t) {
        std::minstd_rand0 next((uint32_t)In(t));
        int32_t least = In(t), most = In(t);
        Out(t, most > least ? least + (int32_t)(next() % (uint32_t)(most - least)) : least);
    });
    Add(0x0EBD, [](Thread& t, uint16_t) {
        std::minstd_rand0 next((uint32_t)In(t));
        float least = InF(t), most = InF(t);
        OutF(t, least + (most - least) * ((float)(next() % 100000) / 100000));
    });
    Add(0x0E45, [](Thread& t, uint16_t) {
        static const auto* frame = (const uint32_t*)game::Addr("_ZN6CTimer14m_FrameCounterE");
        int32_t n = In(t);
        If(t, frame && n > 0 && *frame % (uint32_t)n == 0);
    });
    Add(0x0D2D, [](Thread& t, uint16_t) {
        timeval now = {};
        gettimeofday(&now, nullptr);
        tm at = {};
        localtime_r(&now.tv_sec, &at);
        for (int v : {at.tm_year + 1900, at.tm_mon + 1, at.tm_wday, at.tm_mday, at.tm_hour, at.tm_min, at.tm_sec, (int)(now.tv_usec / 1000)}) Out(t, v);
    });
}

}  // namespace coop::cleo

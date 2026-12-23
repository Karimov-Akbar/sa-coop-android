// The commands about memory: a script's addresses are places in the windows of CleoMemory.
#include <algorithm>
#include <cstring>

#include "features/cleo/CleoThread.h"

namespace coop::cleo {

namespace {

constexpr uint32_t kStackSize = 4096;  // a thread's own stack of CLEOMod's

int32_t ReadAt(Thread& t, uint32_t address, int32_t size) {
    int32_t v = 0;
    if (!t.ended && !memory::Read(address, size, v)) Miss(t, "reads", address);
    return v;
}

// Its low bytes for 1, 2 and 4 of them, any other number of bytes gets its lowest one each, as CLEO does it
void WriteAt(Thread& t, uint32_t address, int32_t size, int32_t value) {
    if (t.ended || size <= 0) return;
    if (size == 1 || size == 2 || size == 4 ? memory::Write(address, size, value) : false) return;
    uint8_t* p = size == 1 || size == 2 || size == 4 ? nullptr : memory::At(address, (size_t)size, true);
    if (p) memset(p, value, (size_t)size);
    else Miss(t, "writes to", address);
}

void Copy(Thread& t, uint16_t) {
    auto from = (uint32_t)In(t), to = (uint32_t)In(t);
    int32_t size = In(t);
    if (t.ended || size <= 0) return;
    const uint8_t* a = memory::At(from, (size_t)size, false);
    uint8_t* b = memory::At(to, (size_t)size, true);
    if (a && b) memmove(b, a, (size_t)size);
    else Miss(t, a ? "writes to" : "reads", a ? to : from);
}

// A piece of a structure: a text into a text variable, a number into another
void ReadPart(Thread& t, uint16_t op) {
    auto address = (uint32_t)In(t);
    address += (uint32_t)In(t);
    int32_t size = In(t);
    if (!TextNext(t)) return Out(t, size > 0 ? ReadAt(t, address, size) : 0);
    if (op == 0x0D4E) return Out(t, (int32_t)address);  // CLEO+: the place of a text inside it
    std::string text = memory::Text(address);
    OutText(t, text.substr(0, (size_t)std::max(size, 0)));
}

void WritePart(Thread& t, uint16_t op) {
    auto address = (uint32_t)In(t);
    address += (uint32_t)In(t);
    int32_t size = In(t);
    if (!TextNext(t)) return WriteAt(t, address, std::min(size, 4), In(t));
    if (op != 0x2402) {  // CLEO+: the text's place
        bool variable = *t.s.ip != 9 && *t.s.ip != 14 && *t.s.ip != 15;
        if (variable) WriteAt(t, address, 4, (int32_t)memory::OfVariable(Var(t)));
        else SkipOne(t);
        return;
    }
    std::string text = InText(t);
    uint8_t* p = size > 0 ? memory::At(address, (size_t)size, true) : nullptr;
    if (!p) return;
    size_t n = std::min(text.size(), (size_t)size);
    memcpy(p, text.data(), n);
    memset(p + n, 0, (size_t)size - n);
}

uint32_t Image(Thread& t, uint32_t address) { return address + (In(t) ? memory::kImage : 0); }

uint32_t Stack(Thread& t) {
    if (!t.stack && (t.stack = memory::Allocate(kStackSize))) t.stackAt = t.stack + kStackSize;
    return t.stackAt;
}

int32_t Aligned(int32_t v) { return (int32_t)(((uint32_t)v + 3u) & ~3u); }

// The numbers of 0A8C-0A90 are the phone game's own too (its widgets): those have fewer parameters
void Memory(Thread& t, uint16_t op) {
    if (Numbers(t) < (op <= 0x0A8D ? 4 - (op == 0x0A8D) : 3)) return Game(t);
    if (op == 0x0A8C) {
        auto address = (uint32_t)In(t);
        int32_t size = In(t), value = In(t);
        In(t);
        return WriteAt(t, address, size, value);
    }
    if (op == 0x0A8D) {
        auto address = (uint32_t)In(t);
        int32_t size = In(t);
        In(t);
        return Out(t, ReadAt(t, address, size));
    }
    auto a = (uint32_t)In(t), b = (uint32_t)In(t);
    Out(t, (int32_t)(op == 0x0A8E ? a + b : op == 0x0A8F ? a - b : a * b));
}

}  // namespace

void AddMemory() {
    for (uint16_t op = 0x0A8C; op <= 0x0A90; ++op) Add(op, Memory);
    Add(0x0A91, [](Thread& t, uint16_t) {
        int32_t a = In(t), b = In(t);
        Out(t, b == 0 ? 0 : b == -1 ? (int32_t)(0u - (uint32_t)a) : a / b);
    });

    // the phone's CLEO names the variable first
    Add(0x0DD0, [](Thread& t, uint16_t) {
        int32_t* to = Var(t);
        int at;
        if (Label(t, In(t), at)) *to = (int32_t)(t.code->window + at);
    });
    Add(0x0DD1, [](Thread& t, uint16_t) {  // an address by a name, whose own address is given
        int32_t* to = Var(t);
        std::string name = InText(t);
        if (t.ended) return;
        *to = (int32_t)memory::ByName(name.c_str());
        if (!*to) Miss(t, ("asks for " + name + ",").c_str(), 0);
    });
    Add(0x0DD2, [](Thread& t, uint16_t) {  // a call, of a function without arguments: the registers of one with them hold 32-bit addresses
        auto address = (uint32_t)In(t);
        if (!t.ended && (t.arguments || !memory::Call(address, t.registers[0]))) Miss(t, "calls", address);
        t.arguments = false;
    });
    Add(0x0DD3, [](Thread& t, uint16_t) {
        int32_t n = In(t), v = In(t);
        if (n >= 0 && n < 4) t.registers[n] = v;
        t.arguments = true;
    });
    Add(0x0DD4, [](Thread& t, uint16_t) {
        int32_t* to = Var(t);
        int32_t n = In(t);
        if (!t.ended) *to = n >= 0 && n < 4 ? t.registers[n] : 0;
    });
    Add(0x0DD7, [](Thread& t, uint16_t) { Out(t, (int32_t)memory::kImage); });
    Add(0x0DD8, [](Thread& t, uint16_t) {
        int32_t* to = Var(t);
        auto address = (uint32_t)In(t);
        int32_t size = In(t);
        address = Image(t, address);
        int32_t v = ReadAt(t, address, size);
        if (!t.ended) *to = v;
    });
    Add(0x0DD9, [](Thread& t, uint16_t) {
        auto address = (uint32_t)In(t);
        int32_t value = In(t), size = In(t);
        address = Image(t, address);
        In(t);
        WriteAt(t, address, size, value);
    });
    Add(0x0DDA, [](Thread& t, uint16_t) {  // a place in the library found by its bytes: 32-bit code's
        Out(t, 0);
        while (!t.ended && Left(t) && TextNext(t)) SkipOne(t);
    });

    Add(0x0AC6, [](Thread& t, uint16_t) {
        int at;
        if (Label(t, In(t), at)) Out(t, (int32_t)(t.code->window + at));
    });
    Add(0x0AC7, [](Thread& t, uint16_t) {
        const int32_t* v = Var(t);
        Out(t, (int32_t)memory::OfVariable(v));
    });
    Add(0x0AC8, [](Thread& t, uint16_t) {
        uint32_t block = memory::Allocate(In(t));
        OutIf(t, (int32_t)block, block);
    });
    auto release = [](Thread& t, uint16_t) { memory::Free((uint32_t)In(t)); };
    Add(0x0AC9, release);
    Add(0x2403, release);

    Add(0x2400, Copy);
    Add(0x0D27, Copy);
    Add(0x2401, ReadPart);
    Add(0x0D4E, ReadPart);
    Add(0x2402, WritePart);
    Add(0x0E28, WritePart);
    Add(0x0D4F, WritePart);
    Add(0x2407, [](Thread& t, uint16_t) {
        auto a = (uint32_t)In(t), b = (uint32_t)In(t);
        int32_t size = In(t);
        const uint8_t *p = size > 0 ? memory::At(a, (size_t)size, false) : nullptr, *q = size > 0 ? memory::At(b, (size_t)size, false) : nullptr;
        If(t, size <= 0 || (p && q && !memcmp(p, q, (size_t)size)));
    });
    Add(0x0D37, [](Thread& t, uint16_t) {
        auto address = (uint32_t)In(t);
        address += (uint32_t)In(t) * 4;
        WriteAt(t, address, 4, In(t));
    });
    Add(0x0D38, [](Thread& t, uint16_t) {
        auto address = (uint32_t)In(t);
        address += (uint32_t)In(t) * 4;
        Out(t, ReadAt(t, address, 4));
    });
    Add(0x0EE2, [](Thread& t, uint16_t) {
        auto address = (uint32_t)In(t);
        address += (uint32_t)In(t);
        int32_t count = In(t), size = In(t);
        for (int32_t i = 0; i < count && Left(t) && !t.ended; ++i, address += (uint32_t)size) Out(t, ReadAt(t, address, size));
        SkipRest(t);
    });
    Add(0x0EE3, [](Thread& t, uint16_t) {
        auto address = (uint32_t)In(t);
        address += (uint32_t)In(t);
        int32_t count = In(t), size = In(t);
        for (int32_t i = 0; i < count && Left(t) && !t.ended; ++i, address += (uint32_t)size) WriteAt(t, address, size, In(t));
        SkipRest(t);
    });
    Add(0x3A10, [](Thread& t, uint16_t) {
        int32_t v = In(t);
        auto address = (uint32_t)In(t);
        WriteAt(t, Image(t, address), 4, v);
    });

    Add(0x3A1A, [](Thread& t, uint16_t) { Out(t, (int32_t)Stack(t)); });
    Add(0x3A1B, [](Thread& t, uint16_t) {
        int32_t v = In(t);
        if (Stack(t) >= t.stack + 4) memory::Write(t.stackAt -= 4, 4, v);
    });
    auto pop = [](Thread& t, uint16_t op) {
        int32_t v = 0;
        if (Stack(t) + 4 <= t.stack + kStackSize) memory::Read(t.stackAt, 4, v), t.stackAt += 4;
        if (op == 0x3A1C) Out(t, v);
    };
    Add(0x3A1C, pop);
    Add(0x3A1D, pop);
    Add(0x3A1E, [](Thread& t, uint16_t) {
        auto size = (uint32_t)Aligned(In(t));
        bool fits = size <= Stack(t) - t.stack;
        if (fits) t.stackAt -= size;
        Out(t, fits ? (int32_t)t.stackAt : 0);
    });
    Add(0x3A1F, [](Thread& t, uint16_t) {
        auto size = (uint32_t)Aligned(In(t));
        if (size <= t.stack + kStackSize - Stack(t)) t.stackAt += size;
    });
    Add(0x3A20, [](Thread& t, uint16_t) { Out(t, Aligned(In(t))); });
}

}  // namespace coop::cleo

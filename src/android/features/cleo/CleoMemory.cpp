#include "features/cleo/CleoMemory.h"

#include <elf.h>
#include <link.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <map>

#include "features/cleo/CleoThread.h"
#include "shared/game/Game.h"

namespace coop::cleo {

namespace {

using game::Field;

constexpr int kMaxCodes = 128;
std::weak_ptr<Code> g_codes[kMaxCodes];

constexpr const char* kRadarName = "_ZN6CRadar13ms_RadarTraceE";
constexpr const char* kMenuName = "gMobileMenu";
constexpr const char* kCheatsName = "_ZN6CCheat17m_aCheatFunctionsE";
uint8_t *g_radar = nullptr, *g_menu = nullptr, *g_cheats = nullptr, *g_camera = nullptr, *g_globals = nullptr;
constexpr uint32_t kBlips = 250, kCheatCount = 888 / 8;  // the sizes of both in this build
constexpr uint32_t kWindow = 0x100000;
constexpr uint32_t kGlobalsSize = 339000;  // CTheScripts::ScriptSpace

// the pools' slots in this build (CPools::GetPed, GetVehicle, GetObject, CBuilding::operator new)
struct Pool {
    const char* name;
    uint32_t window, step;  // of the window
    size_t slot;            // of the pool
    int type;               // CEntity::m_nType
    uint8_t** pool;
} g_pools[] = {{"_ZN6CPools11ms_pPedPoolE", memory::kPeds, memory::kSlot, 0x9C8, 3, nullptr},
               {"_ZN6CPools15ms_pVehiclePoolE", memory::kVehicles, memory::kSlot, 0xC68, 2, nullptr},
               {"_ZN6CPools14ms_pObjectPoolE", memory::kObjects, memory::kSlot, 0x220, 4, nullptr},
               {"_ZN6CPools16ms_pBuildingPoolE", memory::kBuildings, 0x100, 0x60, 1, nullptr}};
constexpr int kSubclass = 0x738;  // CVehicle: 5 a boat, 6 a train, 9 a bike, 10 a BMX

// ---- the fields of the game's things: where they are in the 32-bit builds and here
enum Leads : uint8_t { NO, THING, OTHER, TO = 16 };  // what a pointer there leads to: TO + a record, a thing of the pools
struct Row {
    uint8_t record;
    uint16_t at, bytes, here;
    uint8_t leads;
};
namespace rows {
using namespace memory;
using enum memory::Record;
constexpr uint8_t R(int r) { return (uint8_t)(TO + r); }
constexpr Row kRows[] = {
#include "features/cleo/CleoFields.inc"
};
}  // namespace rows
using rows::kRows;

const Row* FindRow(int record, uint32_t at) {
    static int first[memory::RECORDS + 1] = {};
    if (!first[memory::RECORDS])
        for (int r = 0; r <= memory::RECORDS; ++r)
            first[r] = (int)(std::find_if(std::begin(kRows), std::end(kRows), [&](const Row& x) { return x.record >= r; }) - kRows);
    const Row *a = kRows + first[record], *b = kRows + first[record + 1];
    const Row* it = std::upper_bound(a, b, at, [](uint32_t v, const Row& r) { return v < r.at; });
    if (it == a) return nullptr;
    --it;
    return at < (uint32_t)it->at + it->bytes ? it : nullptr;
}

struct Part {  // memory a thing points to, asked anew each time: the thing may have another by then
    uint32_t parent;     // the window's place of that thing
    uint16_t field;      // of its pointer, here
    const void* always;  // or memory that is never freed
    uint8_t record;
};
std::vector<Part> g_parts;
constexpr size_t kMaxParts = 4096;

struct Base {
    uint8_t* p = nullptr;
    int record = 0;
    uint32_t offset = 0;
};

// The structure an address stands in; p is null when it is gone or the address is in none
Base Of(uint32_t address) {
    using namespace memory;
    using enum memory::Record;
    Base b;
    for (const Pool& k : g_pools) {
        if (address < k.window || address >= k.window + 0x1000000 || !k.pool || !*k.pool) continue;
        uint32_t i = (address - k.window) / k.step;
        if (i >= (uint32_t)Field<int32_t>(*k.pool, 0x10) || (Field<uint8_t*>(*k.pool, 8)[i] & 0x80)) return b;
        b.p = Field<uint8_t*>(*k.pool, 0) + i * k.slot;
        b.offset = (address - k.window) % k.step;
        int sub = k.type == 2 ? Field<int32_t>(b.p, kSubclass) : 0;
        b.record = k.type == 3 ? PED : k.type == 4 ? OBJECT : k.type == 1 ? BUILDING : sub == 9 || sub == 10 ? BIKE : sub == 5 || sub == 6 ? VEHICLE : AUTOMOBILE;
        return b;
    }
    if (address < kParts || address >= kParts + kMaxParts * kSlot) return b;
    uint32_t i = (address - kParts) / kSlot;
    if (i >= g_parts.size()) return b;
    const Part& part = g_parts[i];
    if (part.always) {
        b.p = (uint8_t*)part.always;
    } else {
        Base parent = Of(part.parent);
        if (parent.p) b.p = Field<uint8_t*>(parent.p, part.field);
    }
    b.record = part.record;
    b.offset = (address - kParts) % kSlot;
    return b;
}

uint32_t PartOf(uint32_t parent, uint16_t field, const void* always, uint8_t record) {
    for (size_t i = 0; i < g_parts.size(); ++i)
        if (g_parts[i].parent == parent && g_parts[i].field == field && g_parts[i].always == always && g_parts[i].record == record)
            return memory::kParts + (uint32_t)i * memory::kSlot;
    if (g_parts.size() >= kMaxParts) return memory::kSomething;
    g_parts.push_back({parent, field, always, record});
    return memory::kParts + (uint32_t)(g_parts.size() - 1) * memory::kSlot;
}

bool IsStructure(uint32_t address) { return address >= memory::kPeds && address < memory::kSprites; }

// ---- the heap
struct Block {
    std::vector<uint8_t> bytes;
};
std::map<uint32_t, Block> g_blocks;
uint32_t g_next = memory::kHeap;
size_t g_allocated = 0;
constexpr size_t kMaxBlock = 16 << 20, kMaxHeap = 48 << 20;
constexpr uint32_t kGap = 32;

// Whether [offset, offset + size) of the library is there with the rights asked; its tables the linker closed are
// read-only. How many bytes from the offset on are.
size_t Mapped(uintptr_t offset, uint32_t flags) {
    const elf::Library& lib = game::Lib();
    const auto* head = (const ElfW(Ehdr)*)lib.bias;
    const auto* ph = (const ElfW(Phdr)*)(lib.bias + head->e_phoff);
    for (int i = 0; i < head->e_phnum; ++i) {
        if (ph[i].p_type != PT_LOAD || (ph[i].p_flags & flags) != flags) continue;
        if (offset < ph[i].p_vaddr || offset >= ph[i].p_vaddr + ph[i].p_memsz) continue;
        uintptr_t a = lib.bias + offset, end = lib.bias + ph[i].p_vaddr + ph[i].p_memsz;
        if (!(flags & PF_W) || a >= lib.relroEnd) return end - a;
        return a < lib.relroStart ? std::min<uintptr_t>(end, lib.relroStart) - a : 0;
    }
    return 0;
}

// A thread's memory: its CRunningScript as the 32-bit builds have it, then the variables of its calls
size_t ThreadPiece(uint32_t offset, uint8_t*& p) {
    Thread* t = Find((int)(offset / memory::kThreadSize));
    if (!t) return 0;
    uint32_t o = offset % memory::kThreadSize, call = o / memory::kCallSize;
    constexpr uint32_t kLocals = 0x3C, kVariables = 42 * 4;
    if (call == 0) {
        struct {
            uint32_t at, bytes;
            void* here;
        } const map[] = {{8, 8, t->s.name}, {0x38, 2, &t->s.sp}, {kLocals, kVariables, t->s.locals}, {0xE4, 1, &t->s.active}, {0xE5, 1, &t->s.condition},
                         {0xEC, 4, &t->s.wake}, {0xF0, 2, &t->s.logicalOp}, {0xF2, 1, &t->s.notFlag}};
        for (const auto& m : map)
            if (o >= m.at && o < m.at + m.bytes) {
                p = (uint8_t*)m.here + (o - m.at);
                return m.bytes - (o - m.at);
            }
        return 0;
    }
    uint32_t depth = call - 1, at = o % memory::kCallSize;
    if (depth > t->calls.size() || at >= (depth == t->calls.size() ? kVariables : 160u)) return 0;
    p = (uint8_t*)(depth == t->calls.size() ? t->s.locals : t->calls[depth].locals) + at;
    return (depth == t->calls.size() ? kVariables : 160u) - at;
}

// The real memory of an address: the bytes in one piece from there on, 0 for none
size_t Piece(uint32_t address, bool write, uint8_t*& p) {
    using namespace memory;
    using enum memory::Record;
    p = nullptr;
    if (address < kLibrary) return 0;
    if (address < kScripts) {
        size_t n = Mapped(address - kLibrary, write ? PF_R | PF_W : PF_R);
        if (n) p = (uint8_t*)game::Lib().bias + (address - kLibrary);
        return n;
    }
    if (address < kScripts + kMaxCodes * kWindow) {
        std::shared_ptr<Code> c = g_codes[(address - kScripts) / kWindow].lock();
        uint32_t o = (address - kScripts) % kWindow;
        if (!c || o >= c->size) return 0;
        p = c->bytes.data() + o;
        return c->size - o;
    }
    if (address >= kRadar && address < kRadar + kBlips * 40) {
        // tRadarTrace: 40 bytes there and 48 here, the same up to its entrance's pointer at 0x20, 4 further on after it
        uint32_t i = (address - kRadar) / 40, o = (address - kRadar) % 40;
        if (!g_radar || (o >= 0x20 && o < 0x24)) return 0;
        p = g_radar + i * 48 + (o < 0x20 ? o : o + 4);
        return (o < 0x20 ? 0x20 : 40) - o;
    }
    if (address >= kMenu + 72 && address < kMenu + 76 && g_menu) {  // the map's target
        p = g_menu + 0x68 + (address - kMenu - 72);
        return kMenu + 76 - address;
    }
    if (address >= kGlobals && address < kGlobals + kGlobalsSize && g_globals) {
        p = g_globals + (address - kGlobals);
        return kGlobals + kGlobalsSize - address;
    }
    if (address >= kThreads && address < kThreads + kMaxIds * kThreadSize) return ThreadPiece(address - kThreads, p);
    if (IsStructure(address)) {
        Base b = Of(address);
        const Row* row = b.p ? FindRow(b.record, b.offset) : nullptr;
        if (!row || row->leads != NO) return 0;
        p = b.p + row->here + (b.offset - row->at);
        return row->at + row->bytes - b.offset;
    }
    if (address >= kHeap && address < kHeapEnd) {
        auto it = g_blocks.upper_bound(address);
        if (it == g_blocks.begin()) return 0;
        --it;
        size_t o = address - it->first;
        if (o >= it->second.bytes.size()) return 0;
        p = it->second.bytes.data() + o;
        return it->second.bytes.size() - o;
    }
    return 0;
}

}  // namespace

bool GiveWindow(const std::shared_ptr<Code>& code) {
    for (int i = 0; i < kMaxCodes; ++i)
        if (g_codes[i].expired()) {
            g_codes[i] = code;
            code->window = memory::kScripts + (uint32_t)i * kWindow;
            return true;
        }
    return false;
}

namespace memory {

void Init() {
    g_radar = (uint8_t*)game::Addr(kRadarName);
    g_menu = (uint8_t*)game::Addr(kMenuName);
    g_cheats = (uint8_t*)game::Addr(kCheatsName);
    g_camera = (uint8_t*)game::Addr("TheCamera");
    g_globals = (uint8_t*)game::Addr("_ZN11CTheScripts11ScriptSpaceE");
    for (Pool& k : g_pools) k.pool = (uint8_t**)game::Addr(k.name);
}

void Forget() {
    g_blocks.clear();
    g_parts.clear();
    g_next = kHeap;
    g_allocated = 0;
}

uint32_t ByName(const char* symbol) {
    if (!strcmp(symbol, kRadarName)) return kRadar;
    if (!strcmp(symbol, kMenuName)) return kMenu;
    if (!strcmp(symbol, kCheatsName)) return kCheats;
    if (!strcmp(symbol, "TheCamera") && g_camera) return OfRecord(CAMERA, g_camera);
    uintptr_t a = *symbol ? elf::Symbol(game::Lib(), symbol) : 0;
    return a ? kLibrary + (uint32_t)(a - game::Lib().bias) : 0;
}

std::string Text(uint32_t address) {
    std::string out;
    uint8_t* p;
    while (out.size() < 255) {
        size_t n = Piece(address + (uint32_t)out.size(), false, p);
        if (!n) break;
        n = std::min(n, 255 - out.size());
        size_t length = strnlen((const char*)p, n);
        out.append((const char*)p, length);
        if (length < n) break;
    }
    return out;
}

bool PutText(uint32_t address, const std::string& text) {
    uint8_t* p;
    size_t n = Piece(address, true, p);
    if (!n) return false;
    n = std::min(n - 1, text.size());
    memcpy(p, text.data(), n);
    p[n] = 0;
    return true;
}

bool Read(uint32_t address, int size, int32_t& value) {
    value = 0;
    if (size != 1 && size != 2 && size != 4) return false;
    if (address >= kCheats && address < kCheats + kCheatCount * 4 && address % 4 == 0 && size == 4 && g_cheats) {
        // the cheats' functions: 4 bytes each there, a pointer of 8 here
        uintptr_t fn;
        memcpy(&fn, g_cheats + (address - kCheats) * 2, 8);
        value = fn ? (int32_t)(kLibrary + (uint32_t)(fn - game::Lib().bias)) : 0;
        return true;
    }
    uint8_t* p;
    if (Piece(address, false, p) >= (size_t)size) {
        memcpy(&value, p, (size_t)size);
        return true;
    }
    if (address == kSomething) return true;
    if (!IsStructure(address)) return false;
    Base b = Of(address);
    if (!b.p) return false;
    const Row* row = FindRow(b.record, b.offset);
    if (row && row->leads != NO && size == 4 && b.offset == row->at) {
        void* to = Field<void*>(b.p, row->here);
        if (!to) return true;
        value = (int32_t)(row->leads == THING ? OfThing(to) : row->leads >= TO ? PartOf(address - b.offset, row->here, nullptr, (uint8_t)(row->leads - TO)) : kSomething);
        if (!value) value = (int32_t)kSomething;
        return true;
    }
    bool any = false;  // a field shorter than what is read, with the 32-bit builds' padding after it
    for (int i = 0; i < size; ++i)
        if (const Row* r = FindRow(b.record, b.offset + (uint32_t)i); r && r->leads == NO)
            ((uint8_t*)&value)[i] = b.p[r->here + (b.offset + (uint32_t)i - r->at)], any = true;
    return any;
}

bool Write(uint32_t address, int size, int32_t value) {
    if (size != 1 && size != 2 && size != 4) return false;
    uint8_t* p;
    if (Piece(address, true, p) >= (size_t)size) {
        memcpy(p, &value, (size_t)size);
        return true;
    }
    if (!IsStructure(address)) return false;
    Base b = Of(address);
    if (!b.p) return false;
    bool any = false;
    for (int i = 0; i < size; ++i)
        if (const Row* r = FindRow(b.record, b.offset + (uint32_t)i); r && r->leads == NO)
            b.p[r->here + (b.offset + (uint32_t)i - r->at)] = ((const uint8_t*)&value)[i], any = true;
    return any;
}

bool Call(uint32_t address, int32_t& result) {
    if (address < kLibrary || address >= kScripts || address % 4 || Mapped(address - kLibrary, PF_R | PF_X) < 4) return false;
    result = ((int32_t (*)())(game::Lib().bias + (address - kLibrary)))();
    return true;
}

uint8_t* At(uint32_t address, size_t size, bool write) {
    uint8_t* p;
    return Piece(address, write, p) >= size ? p : nullptr;
}

uint32_t Allocate(int size) {
    if (size <= 0 || (size_t)size > kMaxBlock || g_allocated + (size_t)size > kMaxHeap) return 0;
    uint32_t need = ((uint32_t)size + 15u & ~15u) + kGap, at = g_next;
    if (at + need > kHeapEnd) {  // from the start again, between those that are left
        at = kHeap;
        for (const auto& [begin, block] : g_blocks) {
            if (begin - at >= need) break;
            at = (begin + (uint32_t)block.bytes.size() + 15u & ~15u) + kGap;
        }
        if (at + need > kHeapEnd) return 0;
    }
    g_blocks[at].bytes.assign((size_t)size, 0);
    g_allocated += (size_t)size;
    g_next = at + need;
    return at;
}

bool Free(uint32_t address) {
    auto it = g_blocks.find(address);
    if (it == g_blocks.end()) return false;
    g_allocated -= it->second.bytes.size();
    g_blocks.erase(it);
    return true;
}

bool Allocated(uint32_t address) { return g_blocks.count(address) != 0; }

size_t RoomAt(const void* place) {
    const auto* p = (const uint8_t*)place;
    if (g_globals && p >= g_globals && p < g_globals + kGlobalsSize) return (size_t)(g_globals + kGlobalsSize - p);
    for (const Thread* t : Threads())
        if (const auto* end = t->past + sizeof t->past; p >= (const uint8_t*)t && p < end) return (size_t)(end - p);
    return 0;
}

uint32_t OfVariable(const void* place) {
    const auto* p = (const uint8_t*)place;
    if (g_globals && p >= g_globals && p < g_globals + kGlobalsSize) return kGlobals + (uint32_t)(p - g_globals);
    for (const Thread* t : Threads())
        if (const auto* first = (const uint8_t*)t->s.locals; p >= first && p < first + sizeof t->s.locals + sizeof t->s.timers)
            return kThreads + (uint32_t)t->id * kThreadSize + (uint32_t)(t->calls.size() + 1) * kCallSize + (uint32_t)(p - first);
    return 0;
}

uint32_t OfThing(const void* thing) {
    const auto* p = (const uint8_t*)thing;
    if (!p) return 0;
    for (const Pool& k : g_pools) {
        if (!k.pool || !*k.pool) continue;
        const uint8_t* first = Field<uint8_t*>(*k.pool, 0);
        if (p < first || p >= first + (size_t)Field<int32_t>(*k.pool, 0x10) * k.slot) continue;
        return k.window + (uint32_t)((size_t)(p - first) / k.slot) * k.step;
    }
    return 0;
}

void* Thing(uint32_t address, int type) {
    if (address < kPeds || address >= kParts) return nullptr;
    Base b = Of(address);
    if (!b.p || b.offset) return nullptr;
    return !type || (Field<uint8_t>(b.p, 0x5A) & 7) == type ? b.p : nullptr;
}

int Slots(int type) {
    for (const Pool& k : g_pools)
        if (k.type == type && k.pool && *k.pool) return Field<int32_t>(*k.pool, 0x10);
    return 0;
}

void* Slot(int type, int index) {
    for (const Pool& k : g_pools)
        if (k.type == type && index >= 0 && index < Slots(type) && !(Field<uint8_t*>(*k.pool, 8)[index] & 0x80)) return Field<uint8_t*>(*k.pool, 0) + (size_t)index * k.slot;
    return nullptr;
}

void* OfHandle(int type, int32_t handle) {  // the slot's number above the byte that tells this thing of it from the one before
    void* thing = handle < 0 ? nullptr : Slot(type, handle >> 8);
    return thing && HandleOf(thing) == handle ? thing : nullptr;
}

int32_t HandleOf(const void* thing) {
    const auto* p = (const uint8_t*)thing;
    for (const Pool& k : g_pools) {
        if (!p || !k.pool || !*k.pool) continue;
        const uint8_t* first = Field<uint8_t*>(*k.pool, 0);
        if (p < first || p >= first + (size_t)Field<int32_t>(*k.pool, 0x10) * k.slot) continue;
        auto i = (int32_t)((size_t)(p - first) / k.slot);
        uint8_t id = Field<uint8_t*>(*k.pool, 8)[i];
        return id & 0x80 ? -1 : i << 8 | id;
    }
    return -1;
}

uint32_t OfRecord(Record record, const void* always) { return always ? PartOf(0, 0, always, record) : 0; }

}  // namespace memory

}  // namespace coop::cleo

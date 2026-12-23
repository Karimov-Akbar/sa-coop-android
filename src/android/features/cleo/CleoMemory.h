#pragma once
// The memory a CLEO script sees. Its variables have 32 bits and an address here has 64, so an address is given to it as a
// place in a window of ours, and every read and write goes through the window to the real memory. What a script steps
// through by the 32-bit builds' offsets (a ped, a car, the camera, a radar blip) keeps those offsets in its window:
// CleoFields.inc says where each field is in this build. What has no window reads as 0 and is not written.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace coop::cleo {

struct Code {  // one file's bytes, shared by the threads it starts
    std::vector<uint8_t> bytes;  // with zeros after them: a command cut off by the file's end reads those
    size_t size = 0;             // the file's own
    uint32_t window = 0;
};
bool GiveWindow(const std::shared_ptr<Code>& code);

namespace memory {

constexpr uint32_t kLibrary = 0x10000000;  // libGame.so from its first byte, for an address found by its name
constexpr uint32_t kScripts = 0x20000000;  // the files, a megabyte each
constexpr uint32_t kRadar = 0x30000000, kMenu = 0x31000000, kCheats = 0x32000000;  // 32-bit layouts of the game's
constexpr uint32_t kImage = 0x40000000;    // the library's start as a script counts from it: places of 2.0, none of ours
constexpr uint32_t kGlobals = 0x50000000;  // the game's script variables by their number
constexpr uint32_t kThreads = 0x51000000;  // 0x4000 a thread: its CRunningScript, then its calls' variables, 0x100 each
constexpr uint32_t kPeds = 0x52000000, kVehicles = 0x53000000, kObjects = 0x54000000;  // the pools, 0x1000 a slot
constexpr uint32_t kBuildings = 0x55000000;  // 0x100 a slot
constexpr uint32_t kParts = 0x56000000;    // what hangs on those or is always there (a matrix, the camera), 0x1000 each
constexpr uint32_t kSprites = 0x57000000;  // the textures of LOAD_SPRITE by their number, 0x100 each: only a sign here
constexpr uint32_t kSomething = 0x5FFFFF00;  // a pointer whose thing no window shows: not null, and reads as 0
constexpr uint32_t kHeap = 0x60000000, kHeapEnd = 0x70000000;  // ALLOCATE_MEMORY's

constexpr uint32_t kThreadSize = 0x4000, kCallSize = 0x100, kSlot = 0x1000;
constexpr int kMaxIds = 1024, kMaxCalls = 62;

enum Record : uint8_t { PED, VEHICLE, AUTOMOBILE, BIKE, OBJECT, BUILDING, MATRIX, PLAYER_DATA, INTELLIGENCE, HANDLING, CAMERA, WEAPON_INFO, RECORDS };

void Init();
void Forget();  // a new world: what the scripts allocated is gone
uint32_t ByName(const char* symbol);  // 0 for none
std::string Text(uint32_t address);
bool PutText(uint32_t address, const std::string& text);  // as much as there is room for, with its 0
bool Read(uint32_t address, int size, int32_t& value);
bool Write(uint32_t address, int size, int32_t value);
bool Call(uint32_t address, int32_t& result);  // a function of the game's without arguments
// The bytes from there on that lie in one piece, their number at most; null when there is no such memory
uint8_t* At(uint32_t address, size_t size, bool write);
uint32_t Allocate(int size);  // 0 when it cannot
bool Free(uint32_t address);
bool Allocated(uint32_t address);  // a block of ALLOCATE_MEMORY's begins there
size_t RoomAt(const void* place);  // from a variable of a script's (Var) to the end of the memory it lies in
uint32_t OfVariable(const void* place);  // of a variable of the game's scripts or of a running thread's, 0 for another
// A ped, a vehicle, an object or a building of the pools, as the scripts were given pointers to them. Of: 0 for null or
// for what is in none. Thing: that one while its slot is taken; type: CEntity's (1 a building, 2 a vehicle, 3 a ped, 4 an
// object), 0 for any
uint32_t OfThing(const void* thing);
void* Thing(uint32_t address, int type = 0);
uint32_t OfRecord(Record record, const void* always);  // a structure of the game's that is never freed
// The pools by a thing's type and its handle, or by the number of its slot: null for a slot nothing is in
int Slots(int type);
void* Slot(int type, int index);
void* OfHandle(int type, int32_t handle);
int32_t HandleOf(const void* thing);  // -1 for null or for what is in no pool

}  // namespace memory

}  // namespace coop::cleo

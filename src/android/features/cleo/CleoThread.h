#pragma once
// A thread of a CLEO script and how a command of ours takes its parameters and gives its answers. For this folder alone.
//
// The commands of the phone's old CLEO, of CLEOMod 2.0.1.10 and of CLEO+ 1.1 (their numbers, parameters and meaning are
// those mods', both MIT) stand in the Cleo*Commands.cpp files by what they are about. A command is a function that reads
// its parameters in their order in the script; the loop of Cleo.cpp runs it. It must read all of them even when it can do
// nothing, or the script goes on from the middle of them.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "features/cleo/Cleo.h"
#include "features/cleo/CleoMemory.h"
#include "shared/game/Game.h"

namespace coop::cleo {

// CRunningScript of 2.11.311 (shared/game/Script.cpp)
struct Script {
    void* next;
    void* prev;
    char name[8];
    uint8_t* base;
    uint8_t* ip;
    uint8_t* stack[8];
    uint16_t sp;
    int32_t locals[40];
    int32_t timers[2];
    uint8_t active, condition, missionCleanup, external, textBlock;
    int8_t brain;
    uint32_t wake;
    uint16_t logicalOp;
    uint8_t notFlag, deathCheck, dead;
    int32_t sceneSkip;
    uint8_t mission;
};
static_assert(sizeof(Script) == 0x130 && offsetof(Script, ip) == 0x20 && offsetof(Script, locals) == 0x6C);
static_assert(offsetof(Script, wake) == 0x11C && offsetof(Script, notFlag) == 0x122 && offsetof(Script, mission) == 0x12C);

// A function of the script's own that runs (0AB1 CLEO_CALL): what its caller had, put back at its return
struct Call {
    int32_t locals[40];
    uint8_t* stack[8];
    uint16_t sp, logicalOp;
    uint8_t condition, notFlag;
    uint8_t* back;                  // the caller's place after the command
    std::vector<int32_t*> results;  // where the returned values go
    std::vector<uint32_t> texts;    // texts of the script's code given to it, copied into memory of ours
    int arguments;
};

struct Thread {
    Script s;
    // a script's number of a local is not checked by the game: one past its 42 stays in here, off the next thread
    uint8_t past[0x1000];
    std::string file;  // with .csa or .csi
    std::shared_ptr<Code> code;
    int id;               // its place in CleoMemory's window of threads
    uint8_t* at;          // the command that runs
    int32_t registers[4];
    bool arguments;       // a register was set for the next call
    bool ended;
    bool frameOver;       // the command ends this frame's run
    std::vector<Call> calls;
    std::string folder;   // SET_CURRENT_DIRECTORY
    int32_t own[32];      // CLEOMod's private variables
    uint32_t stack, stackAt;  // and its stack (CleoMemoryCommands)
    uint32_t asked, askedBefore;  // the frames it last asked for a hit in (CleoEventCommands)
};

void Finish(Thread& t);                         // the script ended itself
void End(Thread& t, Why why, const char* detail);  // ended by us; detail: for the log
Thread* Find(int id);                           // null: ended or never there
Thread* AtAddress(uint32_t address);            // by the place of its CRunningScript in the window of threads
std::vector<Thread*> Threads();                 // those that run

// ---- parameters (CleoParams.cpp). In: a number or a variable's value, a float by its bits
int32_t In(Thread& t);
float InF(Thread& t);
// The variable a parameter names, its place in the game's variables or in this thread; null (and the script ended) for a
// number, or for an array's element outside of both. 16 bytes from it on may be written
int32_t* Var(Thread& t);
void Out(Thread& t, int32_t v);
void OutF(Thread& t, float v);
// A text in the code, in a text variable, or at the address a number gives (a label's, a variable's, memory's)
std::string InText(Thread& t);
void OutText(Thread& t, const std::string& text);  // cut to the variable's 7 or 15 letters, or to the memory's room
void OutTextAt(Thread& t, uint8_t* place, const std::string& text);  // into a parameter already passed by
bool TextNext(const Thread& t);  // the next parameter is a text in the code or a text variable
int TextRoom(const Thread& t);   // the bytes of a text variable that is next, 0 for another parameter
void If(Thread& t, bool yes);    // the answer of a condition
void OutIf(Thread& t, int32_t v, bool yes);  // "IF and SET": both
int Left(const Thread& t);       // parameters before the end of an open list
int Numbers(const Thread& t);    // numbers and variables of numbers in a row from here on, 9 at most
void SkipOne(Thread& t);         // one parameter
void SkipRest(Thread& t);        // the rest of an open list with its end
std::string Formatted(Thread& t);  // a format and its arguments, to the end of the list with it
std::string Format(Thread& t, const std::string& format);  // the arguments alone, the list's end not taken
bool Inside(const Thread& t, const uint8_t* p, size_t n);
bool Label(Thread& t, int32_t label, int& at);  // a label of the script's own; false (and ended) for another
void Jump(Thread& t, int32_t label);
// One line of the log for a script and what it asked for in vain
void Miss(const Thread& t, const char* what, uint32_t address);

// ---- the commands, by their numbers without the "not" bit
using Command = void (*)(Thread& t, uint16_t op);
void Add(uint16_t op, Command run);
void AddFlow();
void AddMemory();
void AddTexts();
void AddFiles();
void AddMath();
void AddLists();
void AddWorld();
void AddThings();
void AddDrawing();
void AddEvents();
bool Known(uint16_t op);
void Game(Thread& t);  // the game's own command of that number

// ---- the parts' own moments
void RunThread(Thread& t);  // from its place until it waits or ends
Thread* StartThread(const std::string& file, std::shared_ptr<Code> code, int at);
Thread* StartFile(const std::string& file);  // of the scripts' folder; null when it does not start
void ForgetTexts();                          // a new world: what the scripts had made is gone
void ForgetFiles();
void ForgetLists();
void ForgetWorld();
void ForgetThings();
void ForgetEvents();
void ForgetFlow();
void FlowFrame();    // before the scripts' frame
void ThingsFrame();
void EventsFrame();
bool MenuFree();     // no script has the screen for a menu of its own (its shared variable 0)

// ---- shared by the parts
enum Kind { BUILDING = 1, VEHICLE, PED, OBJECT };  // CEntity::m_nType
void* InThing(Thread& t, int kind);                // by its handle, or by the address of its structure; null when it is gone
struct Size {
    float w, h;
};
Size Screen();  // in pixels
game::CVector Moved(const void* matrix, const game::CVector& v);  // from a matrix's own space into the world
const int16_t* SetLabel(const std::string& key, const std::string& text);  // a text label of ours, for CText::Get
void DropLabel(const std::string& key);
const int16_t* LabelText(const std::string& key);  // null for none of ours
// A text's parts by a format, as sscanf reads them, into the variables of an open list; how many it filled. letters: how
// many of the text it took
int ScanText(Thread& t, const std::string& text, const std::string& format, int& letters);
const std::string& Folder();  // the scripts' folder with its slash
uint32_t Now();               // the game's milliseconds
uint64_t RealMs();
const Fingers::Finger* FingersNow(Fingers& out);  // a copy of the fingers for this moment

}  // namespace coop::cleo

#pragma once
// Script commands from native code, as the PC's game::script::Cmd: the arguments are encoded as in main.scm into a
// buffer and the game's own CRunningScript::ProcessOneCommand runs them on a script of ours. The opcodes and argument
// types of the mobile builds are those of the PC.
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace coop::game {

class Cmd {
public:
    explicit Cmd(uint16_t opcode);
    Cmd& I(int32_t v);
    Cmd& F(float v);
    Cmd& S(const char* text);  // a text label (an animation's or its block's name): SCRIPTPARAM_STATIC_PASCAL_STRING
    Cmd& Out(int32_t* result);  // into a local variable of the script, copied back after Run
    Cmd& Out(float* result) { return Out(reinterpret_cast<int32_t*>(result)); }
    Cmd& End();  // the end of a list of arguments (START_NEW_STREAMED_SCRIPT's for the new thread): SCRIPTPARAM_END_OF_ARGUMENTS
    bool Run();  // the condition's result for a condition

private:
    void Put(const void* p, size_t n);
    uint8_t m_code[128];
    size_t m_size = 0;
    int32_t* m_outs[8] = {};
    int m_numOuts = 0;
    bool m_overflow = false;
};

bool InitScripts();  // also follows CRunningScript::Process for CurrentScript
// the CRunningScript whose commands run now (CRunningScript::Process), null outside the scripts: its name at 0x10, its
// command at 0x20
void* CurrentScript();
// A thread of ours that runs outside the game's lists (features/cleo), for the time of its frame: CurrentScript gives it,
// and nothing may end it by the game's own TERMINATE_THIS_SCRIPT, which takes a thread out of those lists: they would be
// empty after it, and every script of the game gone
class OutsideScript {
public:
    explicit OutsideScript(void* script);
    ~OutsideScript();

private:
    void *m_current, *m_outside;
};
bool IsOutside(const void* script);
// a thread not processed this frame while this says so (host-world: our own story's threads under the host's values)
extern bool (*holdThread)(void* script);
bool OwnCommandRunning();  // a command of ours (Cmd::Run) runs now: what it makes is the mod's, not a script's
// A model of the script's own list by its name (CTheScripts::UsedObjectArray: 0x1C each, the name, its model at +0x18;
// mainv1.scm's list is not main.scm's, the PC's numbers -228, -319.. are others here), 0 while it is not there (the list
// is filled at the script's load)
int UsedObjectModel(const char* name);
// The live objects our own commands made (CREATE_OBJECT, CREATE_OBJECT_NO_OFFSET) and their models: the copies of the
// other games' and the props of our emotes, a mission's objects to the game that a save keeps (app/patches drops them
// after its load). One handed to a script (a mission's box, a job's package in its locals) is forgotten by its maker.
std::vector<std::pair<int, int>> MadeObjects();
void ForgetMadeObject(int handle);

// A command's parameters as they stand in the script (gta-reversed's eScriptParameterType), at their place past its
// number: the next one; a number's or a variable's value (a global, or the script's local:
// CRunningScript::GetPointerToLocalVariable); the variable a parameter names (a global or a local), null for none
const uint8_t* NextArg(const uint8_t* a);
bool ArgValue(void* script, const uint8_t* a, int32_t& v);
int32_t* ArgVar(void* script, const uint8_t* a);

}  // namespace coop::game

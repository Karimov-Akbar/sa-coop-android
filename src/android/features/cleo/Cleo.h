#pragma once
// CLEO scripts of the phone (.csa, .csi and their .fxt) on this 64-bit build. CLEO's own core is a 32-bit library in every
// version of it, so this is a core of ours over the game's script engine: a CRunningScript keeps its place as a real
// pointer (0x20) and counts its own labels from its first byte (0x18, CRunningScript::UpdatePC), so a script runs from
// memory of ours, and CRunningScript::ProcessOneCommand does every command the game has. Ours are the loop, the ends of a
// script and the commands of CLEO, CLEOMod and CLEO+.
#include <string>
#include <vector>

#include "features/cleo/CleoTouch.h"

namespace coop::cleo {

// Whether that folder (the slash at its end) holds a script: without one nothing of the game is touched
bool Any(const std::string& dir);
// After game::Bind and guard::Start. dir: the folder of the .csa, .csi and .fxt files. The .csa start with each world, a new
// one or a loaded one. broke: a .csi the last run of the game ended in ("" for none)
bool Init(const std::string& dir, const std::string& broke = "");
// app: whether a script may start a mission now (LOAD_AND_LAUNCH_MISSION_INTERNAL): a partner's game plays the host's
extern bool (*mayLaunch)();
// app: whether a mod of AML runs, by its name and its version ("" for any)
extern bool (*hasMod)(const char* name, const char* version);
// Why the core ended a script. COMMAND: one it does not know, MISTAKE: the script's file is wrong, HANGS: it never waits
enum class Why { COMMAND, MISTAKE, HANGS };
// app: a script is ended by us, told once a world for each. command: its number for COMMAND
extern void (*onEnded)(const std::string& name, Why why, int command);

// The .csi, for a menu
struct Item {
    std::string name;  // without .csi
    bool running;
    bool broke;  // the last run of it was ended by us: a command this game has not (the log says which)
};
std::vector<Item> Menu();
void Toggle(const std::string& name);  // starts it, or ends it when it runs
double TakeSpentMs();                  // the scripts' time since the last call, for the log's line on a frame's time

// AND_TouchEvent's touches (2 down or moved, 1 up) with the screen's size; put: this one puts the finger down
void Touch(int type, int id, int x, int y, int width, int height, bool put);
// The swipe down the middle of the screen, which opens the list in the phone's old CLEO: once for each
bool Swiped();

}  // namespace coop::cleo

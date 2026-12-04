#pragma once
// The game's save slots and its menu's own ways into a game, for the SA:COOP window: a host picks a slot or a new game as
// on the PC (its F9 window), and a partner's game starts by itself once it has joined. The menu's flow screen does the
// starting (FlowScreen::Update reads the flags MobileMenu::OnNewGame, OnLoadGame and OnResumeLoadLastSave set), so these
// work while the game's menu is up (its main menu, the pause menu).
#include <string>
#include <vector>

namespace coop::game::saves {

struct Slot {
    int slot = 0;          // the game's own number, 0-7 (the menu shows 1-8)
    bool exists = false;
    std::string title;     // "Слот 1 · 25.11.2026, 02:14"
};

std::vector<Slot> List(const std::string& filesDir);  // C_PcSave::PopulateSlotInfo, as the game's load screen
// The player's own newest save of slots 1-8 (by its file's time), -1: none. Not the menu's resume point: the mobile game
// writes that at every pause of the app, wherever the player stood (30.11.2026: a partner joined from where it last
// closed the app, the PC's partner from its own last save at a safe house).
int NewestOwn(const std::string& filesDir);
bool StartNew();         // a new game
bool Load(int slot);     // that slot's save
bool Resume();           // the menu's "Resume": the save made or loaded last; false when there is none

}  // namespace coop::game::saves

#pragma once
// The doors of the shop garages (G_GARAGE_DOOR, the PC's features/garages): a Pay 'n' Spray, a bomb shop, a mod shop or a
// script's garage whose car is another player's follows that player's game (its door opens and shuts there; a script's
// door during the host's story mission and the joined side job's), and our own door's state goes out. A safe house's
// garage opens for another player at its door (in a car within 10 m, on foot within 4 m) as the game opens it for ours:
// shut, its copy's car was pushed out and pulled back. A passenger whose driver's Pay 'n' Spray resprays the car loses
// its stars as the door opens again (#135).
//
// The safe houses' garages keep their cars in the host's world (G_GARAGE, the PC's: shared by the players' choice of
// 02.11). A partner's game neither puts cars away nor brings any out: as its garage shuts on a car of ours the host's
// game keeps the car's record in its store and ours lets the car go; as it opens, the host's game hands over every car
// it keeps there (the host's too) and ours brings them out, what cannot come out goes back. The host's store keeps the
// partners' records out of its own clear-outs, its copies of the others' cars in its garage pass for a mission's while
// it clears out (they are not its to keep), and a save of the host keeps those copies' records too. A partner's count
// at a shut door is the host's store's. CGarages::aCarsInSafeHouse: 20 houses of 4 CStoredCar (0x40, the PC's layout
// byte for byte: CStoredCar::StoreCar of this build), StoreAndRemoveCarsForThisHideOut, RestoreCarsForThisHideOut and
// CountCarsInHideoutGarage called by CGarage::Update (and the first by CloseHideOutGaragesBeforeSave) through the PLT.
//
// CGarage of this build (CGarage::OpenThisGarage, CloseThisGarage, SlideDoorOpen, Update): CGarages::aGarages holds 50
// of 0xF4 bytes, the PC's 0xD8 with an 8-byte m_pTargetCar at 0x40: the box 0x28..0x34 (left, right, front, back), its
// floor 0x08, the door's position 0x38, the name 0x48, the type 0x50 (the PC's numbers), the door's state 0x51 (0 shut,
// 1 open, 2 shutting, 3 opening, 4 open and waiting), the flags 0x52 (0x02 inactive, 0x08 the door opens up, 0x40 its
// door shut). CGarage::Update is called through the PLT (CGarages::Update, each garage). Game thread.
#include <cstdint>
#include <string>
#include <vector>

namespace coop::garages {

void Install();
// The host's garages by name in its world's order. A garage's number in the messages is the host's: a mod that names two
// more of a map file's garages gives the host 52 with the new ones amid the rest, and every later number was another garage
// here (23.12). None (a phone host sends no save): the numbers are the same.
void TakeHostNames(std::vector<std::string> names);
void OnPeerJoin();               // our doors and the stores' counts go out again
void OnPeerLeave(uint8_t id);    // its doors are its no more
void Clear();                    // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void Update();                   // game thread, once a frame: out of a shut mission garage the host is not in
extern bool (*hostOnMission)();  // the host's story mission runs (hostmission::Running)
extern bool (*sceneHere)();      // the host's cutscene is loaded or plays here (hostscenes::HostSceneHere)

}  // namespace coop::garages

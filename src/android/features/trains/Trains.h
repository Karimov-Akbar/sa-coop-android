#pragma once
// Trains both games share (the PC's features/trains, G_TRAIN): a train is its own game's (a random one, a mission's),
// which sends its kind, track, direction, distance along the rails and speed while another player is within 300 m;
// the other games show a mission train of the same kind set there every frame, locked (driven in its own game), gone 3 s
// after the last state. A partner near the host makes no random trains of its own (CTrain::DisableRandomTrains): the
// host's come for both. CTrain of this build: the speed 0x75C, the rail distance 0x760, the flags 0x770 (8 the front
// carriage, 0x40 clockwise), the track 0x778, the next carriage 0x798 (CTrain::SetTrainSpeed, FindPositionOnTrackFromCoors,
// FindCaboose). A copy's engine is open while no player drives it and no story mission of the host's runs: our player
// who gets in drives it in our game (CTrain::ProcessControl by our pad) and the train's own game follows (TRAIN_DRIVE,
// keeping it as a mission's train, flag 0x20, while driven), with the copy of our player at its wheel (TRAIN_ENTER: its
// walk to the cab). The same for another game's player in our train's copy there.
// Game thread.
#include <cstdint>

namespace coop::trains {

void Install();
void Update();  // once a frame: the copies set, ours out ten times a second
void Clear();   // the session ended: the copies gone
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void OnPeerLeave(uint8_t id);
extern bool (*hostOnMission)();  // the host's story mission runs (ours as the host): its trains are its own

}  // namespace coop::trains

#pragma once
#include <cstdint>
// The radio of a car two players ride in (the PC's features/radio, G_RADIO): each game plays its own radio, so a passenger
// heard a station picked at random. The driver's game sends its station, the tracks queued on it and the point in the
// playing one while players ride with it; the passenger's tunes in to the station (CAERadioTrackManager::StartRadio),
// puts the same tracks in its queue and starts the playing one at the driver's point (CAEStreamThread::PlayTrack's
// offset), and only the driver retunes (CheckForStationRetune held). This build's CAERadioTrackManager is laid out as the
// PC's, and the tracks are the PC's (TrakLkup.dat of the APK: the same 1922 tracks in the same packs, other offsets and
// sizes: another encoding); one of another length here (a track the phone's build left out) keeps the station alone.
// The station the game remembers of the car got out of is put back as it was before a ride with another player (StopRadio
// and StartRadio keep it where the PC's do). AERadioTrackManager is not exported: its GOT slot of 2.11.311
// (game::Unexported::RADIO), none on another build. Game thread.

namespace coop::radio {

void Install();
void Update();  // once a frame: ours to the passengers once a second, the driver's taken
void Clear();                  // the session ended
void OnPeerLeave(uint8_t id);  // its radio as a driver is gone

}  // namespace coop::radio

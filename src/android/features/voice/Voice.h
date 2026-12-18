#pragma once
// Voice chat with the other players (the PC's features/voice, G_VOICE on CH_VOICE): 16 kHz mono, 20 ms frames of IMA
// ADPCM, each with its own start state (Adpcm.h, the PC's). The others' voices play through OpenSL ES: each player's
// frames wait in a queue of its own (60 ms before it starts, 240 ms at most) and are mixed into one stream; the volume
// falls with distance from 15 m down to a floor at 80 m, as on the PC. Our microphone: the button left of SA:COOP's at
// the top turns it on and off (a touch screen has no key to hold). Android asks the player for it the first time
// (RECORD_AUDIO, which tools/android_patch.py adds to the game's manifest; AML 1.5.0's activity: none on 1.4.0).
// Game thread; Touch runs on Android's UI thread, OpenSL's callbacks on its own threads.
#include <cstdint>

namespace coop::voice {

void Install();
void Update();  // once a frame: our frames out while the microphone is on
void Draw();    // the microphone's button while in a game
bool Touch(int type, int id, int x, int y);  // true when the touch is the button's
void Clear();   // the session ended: the microphone off, the streams gone
void OnPeerLeave(uint8_t id);
bool Speaking(uint8_t id);  // a frame of that player's voice came in the last moment
bool Transmitting();        // our microphone is on
// That player's voice here alone, by its nickname ([voice] volumes and muted, the PC's): its volume in percent of the
// others' (0-200, kept while it is muted), not heard at all while muted. The setters change what plays at once; Save
// writes coop.ini (a slider calls it once its finger lifts)
int Volume(uint8_t id);
bool Muted(uint8_t id);
void SetVolume(uint8_t id, int percent);
void SetMuted(uint8_t id, bool muted);
void SaveVolumes();

}  // namespace coop::voice

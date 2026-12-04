#pragma once
// The speech of the host's missions outside the cutscenes (G_MISSION_AUDIO of the PC's mission-speech): the host's
// mission loads a line into one of the four mission audio slots, ties it to whoever says it (or a place) and plays it;
// the phone makes the same calls of its CAudioEngine, the line coming from its copy of the speaker. A line nobody here
// says (a person far off, a phone call) is heard only near the host. The scene's heads and faces too: a head turned to
// another (G_MISSION_LOOK_AT), a face talking with the line (G_MISSION_FACE). Game thread.

namespace coop::missionspeech {

void Install();
void Update();  // once a frame: a line plays once it is in memory here
void Clear();
// app: told of each line of the host's this game loads (features/skins: the host's skin says it), before the load
extern void (*onHostLine)(int sample);

}  // namespace coop::missionspeech

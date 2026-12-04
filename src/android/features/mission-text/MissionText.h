#pragma once
// The host's story mission's texts on the phone (G_TEXT of the PC's Missions.cpp): subtitles, big texts, help, the
// tune of a passed mission. A text goes by its key's hash and the phone shows its own text of that key, in the phone's
// language; one it does not have is shown as the host's own text. Game thread.
#include <cstdint>

namespace coop::missiontext {

void Install();
void Update();  // once a frame: the host's cutscene lines our own copy of the cutscene did not print
// app: a line as it is shown here (features/skins: without CJ's name where the host's skin says it); null: none
extern const int16_t* (*shownText)(const int16_t* text, bool hosts);
// app: the host's cutscene has a copy here, loading or playing (features/host-scenes)
extern bool (*sceneHere)();
// a cutscene's subtitle this game printed itself (features/story-sender's hook of CMessages::AddMessageJumpQ)
void NoteOwnSceneLine(const int16_t* text);

}  // namespace coop::missiontext

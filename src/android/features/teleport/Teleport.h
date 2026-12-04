#pragma once
// /tp and /tphere as on the PC (src/client/features/teleport there): requests G_TP_ASK the other player answers yes or
// no within 20 s; the asker's game carries a yes out (/tphere: G_TELEPORT, taken only from the player we said yes to).
// The phone asks from the players' list of its menu and answers in a dialog.
#include <cstdint>
#include <string>

namespace coop::teleport {

void Install();
void Ask(uint8_t who, bool bring);  // bring: that player over to ours (/tphere), else ours over to it (/tp)
// "/tp [player]" and "/tphere [player]" typed in the chat, as on the PC: the player's number or nickname, none for the
// only other one; false: the line is not one of them
bool Command(const std::string& line);
void Update();                      // requests with no answer for 20 s are dropped
void Clear();
void OnPeerLeave(uint8_t id);
extern bool (*hostOnMission)();  // the host's story mission runs (hostmission::Running): its CJ may be indoors with no door

}  // namespace coop::teleport

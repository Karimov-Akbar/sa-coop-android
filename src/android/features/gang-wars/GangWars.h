#pragma once
#include <cstdint>
// The gang wars of the others (the PC's features/zones, G_GANG_WAR): each game says while a war of its own is fought
// (on a change and every 3 s), and the host whether its world allows them. The engine charges no crime while a war is
// fought: fighting beside another player's war, ours got stars for every kill, so a war of another within 300 m counts
// as ours for that (CWanted::ReportCrimeNow, the PC's #56). The host's war is told in the chat, and its world's word on
// whether wars are on yet ("Doberman") is ours too. A partner's war provoked away from the host (100 m) on no story
// mission is fought in the partner's game, and its district goes into the host's world as it changes (G_TURF_WAR: start,
// zone, end; the host says no with stop): the host's game checks each change (Grove only up, the enemies only down).
// One war at a time: the host starts none while a partner's is fought (CGangWars::StartOffensiveGangWar,
// StartDefensiveGangWar). Game thread.

namespace coop::gangwars {

void Install();
void Update();  // once a frame: ours told
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void OnPeerJoin();
void OnPeerLeave(uint8_t id);   // the war it fought here is over
void OnPeerResync(uint8_t id);  // its game started over: the same
extern bool (*hostOnMission)();  // the host's story mission runs (a story mission ends a war, as the engine does)

}  // namespace coop::gangwars

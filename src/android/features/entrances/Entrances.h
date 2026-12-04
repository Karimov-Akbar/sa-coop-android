#pragma once
// Entrances (shops, barbers, houses) open and close as in the host's game (the PC's features/entrances, G_ENEX): its
// missions open some for their time and shut others, and a partner's game, which runs none of them, kept them as they
// were. Each entrance keeps its state in its flags; the host sends them when they change, but for the bits about where
// its own player went in, by the entrance's name and place (other mods' interiors give other slots). The partner keeps
// the ways out of the interior its player stands in open. The phone does it as a partner of a PC host and as the host.
// Its pool is not exported: its GOT slot of 2.11.311 (game::Unexported::ENEX_POOL), none on another build. Game thread.
#include <cstdint>

namespace coop::entrances {

void Install();
void Update();  // once a frame: the host's changes out twice a second, our way out kept open
void Clear();   // the session ended
void OnPeerJoin();  // the host sends all of them again
extern bool (*hostOnMission)();  // the host's story mission runs (a gym's door: the host's shut stays its own otherwise)

}  // namespace coop::entrances

#pragma once
// Gang territories follow the host (the PC's features/zones, G_ZONE): whenever a territory's gangs, colour or radar mode
// change in the host's game, the partners' copy of that zone info changes too. The phone takes them as a partner and,
// as the host, sends its own changes twice a second (all of them to a newcomer). CTheZones::ZoneInfoArray of the mobile
// build is the PC's (380 of 0x11 bytes, no pointers). The host's are shown over our own (game::overlay): our saves keep
// ours, and they come back at the session's end. Game thread.

namespace coop::zones {

void Install();
void Update();      // once a frame: the host's changes out
void OnPeerJoin();  // the host sends them all again
void Clear();       // the session ended

}  // namespace coop::zones

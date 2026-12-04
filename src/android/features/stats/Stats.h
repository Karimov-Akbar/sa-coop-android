#pragma once
// The stats both players share (the PC's Progress.cpp, G_STAT_SYNC), the phone's side: what our player does goes to the
// others once a second (distances, kills, jobs as additions; records, skills and best times as they are; as the host
// its world's own), and a newcomer's full set of records is answered with ours. The others' are not taken: the phone
// plays its own world and writes its own save, where their kills, records and collectibles would stay for good. CStats
// of this build as the PC's: 82 floats (ids 0-81) and 223 ints (ids 120-342). Game thread.

namespace coop::stats {

void Install();
void Update();  // once a frame: once a second, our changes out
void Clear();   // the session ended: the next one starts from what is there then

}  // namespace coop::stats

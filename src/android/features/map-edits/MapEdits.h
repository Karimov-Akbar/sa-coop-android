#pragma once
// The host's changes of the map on the phone (the PC's Missions.cpp): an object's visibility or collision, a building's
// model swapped (G_MAP_EDIT: the script's own command again, near our player, again after it streamed out), and the parts
// of the map (G_IPL: REQUEST_IPL, REMOVE_IPL of its mission by name, and the state of them all after its world (re)started:
// the weed field of "Are You Going To San Fierro?", the bridges' road blocks, Carter's block in the finale). The phone
// plays its own save under them: what they change goes into its saves as it was (game::overlay; the swap arrays' entries,
// the parts' flags), they are done again after its game restarts, and the session's end undoes them. Game thread.

namespace coop::mapedits {

void Install();
void Update();        // once a frame: the edits near our player done
void MissionEnded();  // the host's mission ended: its edits stay as they are
void Clear();         // the session ended: ours again

}  // namespace coop::mapedits

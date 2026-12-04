#pragma once
// The export list at the Easter Basin docks for all (G_EXPORT, the PC's Exports.cpp, the same message). The script's
// IMPEXPM keeps it in globals: the stage (three lists of ten cars), what is delivered of this one, and the imports table
// that fills up with every delivery. The list is the world's, the host's: a delivery goes to the others, which cross the
// car out, pay the same and redraw their boards; the host says its list now and then.
// mainv1.scm's IMPEXPM is the PC's with its locals from 4@ on one further (the PC's 15@ 16@ 29@ are 16@ 17@ 30@ here)
// and its places elsewhere: tools/scm_map.py's way lined the two up command by command (23.11.2026); the globals by
// VarMap's pairs. Its code at those places is checked before the script is sent there (another build's script: no
// redraw, the list itself still kept).
// Game thread.

namespace coop::exports {

void Install();
void Update();  // once a frame
void Clear();   // the session ended
void OnWorldGone();  // the world goes (CGame::ShutDownForRestart): what was kept of it is forgotten, untouched
void Rebase();  // our list was written by another hand (the host's world taken on, ours back, a save loaded): no delivery

}  // namespace coop::exports

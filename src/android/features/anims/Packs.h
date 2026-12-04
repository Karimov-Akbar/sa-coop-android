#pragma once
// The mod's animation packs (the PC's coop\packs: Emotes.cpp LoadCustom, LoadOne), the window's "Packs" tab
// (EmoteList.h, kind PACKS). Game thread.
namespace coop::anims::packs {

void Update();                  // once a frame: loads them once a world plays and no cutscene has its block loaded
bool Ready(const char* block);  // that pack's block is here and loaded

}  // namespace coop::anims::packs

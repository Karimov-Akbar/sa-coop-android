#pragma once
// The cheats window's "All vehicles" (01.12.2026): a showroom over the whole screen. The chosen vehicle large in the
// middle of a photo studio, turning by itself and under a finger; the kinds as buttons at the top; the list of the kind
// as a strip of its vehicles' pictures at the foot, slid by a finger, a tap choosing; arrows on both sides for the next
// one; the model's colours as round swatches under its name; a black line of its handling at the bottom with "Put
// down", which puts it in front of our player in the chosen colours. Game thread, inside the window's frame.
#include <string>

namespace coop::cheatsmenu {

// drawn this frame; why: why no vehicle can be put down now (empty: it can). True: closed by its button
bool DrawShowroom(const std::string& why);

}  // namespace coop::cheatsmenu

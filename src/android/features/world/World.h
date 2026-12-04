#pragma once
// Time of day and weather follow the host, as on the PC (src/client/features/time-weather/World.cpp there): the host
// sends them every second (G_WORLD_STATE), the others set their clock when it drifts.

namespace coop::world {

void Install();
void Update();  // the host's every second

}  // namespace coop::world

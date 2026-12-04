#pragma once
// Deaths in our story mission as the host (the PC's SharedLifeUpdate and HostDownUpdate in Missions.cpp there):
//  * "Shared life" (the host's choice): a partner's death fails our story mission as our own would;
//  * without it our player, dead in our story mission, gets up beside a living partner a moment later and plays on.

namespace coop::storysender::life {

void Install();
void Update();  // game thread, once a frame
void Clear();
void OnWorldGone();  // the world goes: its people with it   // the session ended

}  // namespace coop::storysender::life

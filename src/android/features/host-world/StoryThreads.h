#pragma once
// A co-op save that goes on (13.12.2026). A partner's save made beside a host holds the host's story (HostWorld.h): its
// variables, its start points. The threads that make them work were our own story's, standing still at our own place
// (HoldOwnStory): loaded alone or to host from it, some of its start points started nothing for good, and the strands the
// next calls should have begun never came (video of 08.12, a phone host's missions on 12.12). Such a save now gets the
// threads of the host's story, and one made before gets them when it is loaded.
// Game thread.
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace coop::hostworld::story {

// The story's threads of our script made those of the world its variables tell, or of the names when there are any (the
// host's own list, which also knows what no variable tells). The other threads stay. False when our script is another one.
bool Fit(const std::set<std::string>& names);

// While it lives the scripts are the host's story's: for the writing of a co-op save
class ForSave {
public:
    explicit ForSave(const std::set<std::string>& names);
    ~ForSave();
    ForSave(const ForSave&) = delete;
    ForSave& operator=(const ForSave&) = delete;

private:
    std::vector<uint8_t> m_threads;
    void* m_active = nullptr;
    void* m_idle = nullptr;
};

// The host's start points a loaded co-op save brought (radar::kCoopContact, kCoopStory) given to the script: their blips into
// its variables, so it takes them away and puts the next ones itself. A save of before the threads went into it gets
// them now, by its variables. Once after a load, in a world of our own.
void TakeOver();

}  // namespace coop::hostworld::story

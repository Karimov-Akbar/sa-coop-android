#pragma once
// A garage of one game in the other's list, by its name (checked by unit/test_garage_names.cpp)
#include <strings.h>

#include <string>
#include <vector>

namespace coop::garages {

// where the garage `at` of `from` is in `to`: the same name, the same place among those of that name; -1 none
inline int SameGarage(const std::vector<std::string>& from, int at, const std::vector<std::string>& to) {
    if (at < 0 || at >= (int)from.size()) return -1;
    auto same = [&](const std::string& name) { return !strcasecmp(name.c_str(), from[at].c_str()); };
    int place = 0;
    for (int i = 0; i < at; ++i) place += same(from[i]);
    for (int i = 0; i < (int)to.size(); ++i)
        if (same(to[i]) && place-- == 0) return i;
    return -1;
}

}  // namespace coop::garages

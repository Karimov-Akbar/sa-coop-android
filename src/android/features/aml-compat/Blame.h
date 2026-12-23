#pragma once
// Which mod AML's crash log (Android/data/<package>/aml_crashlog.txt) blames. Pure: tested on the PC by
// E:/GTA COOP Tests/unit/test_mod_blame.cpp on the logs of the players.
#include <string>
#include <vector>

namespace coop::amlcompat {

// The first of `mods` (file names) on the crashed thread's stack: the one nearest to the fall. Without any there, the mod
// AML was loading at that moment ("Latest mod processed": the log has it only while the mods are being loaded). "" when
// the log names none of them.
inline std::string Blamed(const std::string& log, const std::vector<std::string>& mods) {
    auto file = [&mods](const std::string& line, size_t from) -> std::string {
        size_t slash = line.rfind('/');
        if (slash == std::string::npos || slash < from) return "";
        std::string name = line.substr(slash + 1);
        name.resize(name.find_first_of(" (\r") == std::string::npos ? name.size() : name.find_first_of(" (\r"));
        for (const auto& m : mods)
            if (m == name) return m;
        return "";
    };
    auto line = [&log](size_t at) { return log.substr(at, log.find('\n', at) == std::string::npos ? std::string::npos : log.find('\n', at) - at); };
    if (size_t at = log.find("CRASHED ---"); at != std::string::npos)
        for (at = log.find('\n', at); at != std::string::npos && at + 1 < log.size() && log[at + 1] == '#'; at = log.find('\n', at + 1)) {
            std::string one = line(at + 1);
            // "... /data/.../files/libX.so (Name(char const*)+0x4C)": a name may hold a '/' of its own only after the '('
            one.resize(one.find(" (") == std::string::npos ? one.size() : one.find(" ("));
            if (std::string m = file(one, 0); !m.empty()) return m;
        }
    if (size_t at = log.find("Latest mod processed:"); at != std::string::npos)
        if (size_t path = log.find("| Path: ", at); path != std::string::npos) return file(line(path), 0);
    return "";
}

}  // namespace coop::amlcompat

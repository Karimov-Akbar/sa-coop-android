#pragma once

#define COOP_NAME "SA:COOP"
#define COOP_VERSION_STR "0.3.6.1"  // tools/build.py gives the version resource its numbers from this

#if defined(__cplusplus) && !defined(RC_INVOKED)  // the resource compiler (VersionInfo.rc) and the phone's loader in C
                                                  // read only the macros above
#include <cstdint>

namespace coop {
// Bumped on any incompatible change of the network protocol.
constexpr uint32_t kProtocolVersion = 68;  // 68: the key exchange and the sealing of the game (api/net/Kex.h)
constexpr uint16_t kDefaultPort = 7788;
// Size of gta_sa.exe 1.0 US (HOODLUM) — the only supported executable.
constexpr uint32_t kSupportedExeSize = 14383616;
}  // namespace coop
#endif

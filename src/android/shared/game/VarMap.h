#pragma once
// The PC's main.scm story variables against the phone's mainv1.scm (tools/scm_map.py, tools/gen_varmap.py): {the PC's
// byte offset, the phone's} in the scripts' space, values only (a handle names a thing of one world). The partner takes a
// PC host's story by them (features/host-world), the host gives its own to PC partners (features/story-sender).
#include <cstddef>
#include <cstdint>

namespace coop::game {

extern const uint16_t kVarMap[][2];  // VarMap.cpp
extern const size_t kVarMapCount;
extern const uint32_t kPcGlobalsEnd, kPhoneGlobalsEnd;  // the variables' spaces of main.scm and mainv1.scm (2.11.311)

}  // namespace coop::game

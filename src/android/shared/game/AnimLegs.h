#pragma once
// Whether an animation moves the legs, by its sequences' bone tags. The mobile build's CAnimBlendSequence is 0x10 bytes:
// the bone's tag at 0 (int16) once its flags at 4 have 0x10 (CAnimBlendSequence::SetBoneTag), else a name's key there.
// The legs are bones 41-44 and 51-54 of the game's skeleton (a hip, a knee, an ankle, a foot). A crate's carry
// (CRRY_PRTIAL: bones 2-8, 21-26, 31-36, 201, 301, 302) moves none; LIFTUP and PUTDWN do. Sequences with no tag at all
// (an old IFP names its bones) count as moving them: nothing is known against it. No sequences: nothing moves.
#include <cstdint>
#include <cstring>

namespace coop::game::anim {

inline bool SequencesMoveLegs(const uint8_t* seq, int n) {
    if (!seq || n <= 0) return false;
    bool tagged = false;
    for (int i = 0; i < n; ++i, seq += 0x10) {
        uint16_t flags;
        int16_t bone;
        memcpy(&flags, seq + 4, 2);
        memcpy(&bone, seq, 2);
        if (!(flags & 0x10)) continue;
        tagged = true;
        if ((bone >= 41 && bone <= 44) || (bone >= 51 && bone <= 54)) return true;
    }
    return !tagged;
}

}  // namespace coop::game::anim

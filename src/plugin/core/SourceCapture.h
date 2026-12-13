#ifndef KENSHICOOP_SOURCE_CAPTURE_H
#define KENSHICOOP_SOURCE_CAPTURE_H
#include "../../netproto/Wire.h"

namespace coop {
// Chronology of the existing main-thread entity/census/spawn publications,
// not the per-hop/per-lane wire sequence. Authenticated ingress owns admission.
struct SourceCapture {
    u64 world;
    u64 incarnation;
    u64 sequence;
    u32 ownerId;
    u32 epoch;
    u32 captureMs;
    SourceCapture() : world(0), incarnation(0), sequence(0),
        ownerId(OWNER_ID_ALL), epoch(0), captureMs(0) {}
    SourceCapture(u32 owner, u64 worldId, u64 sourceIncarnation,
                  u64 sourceSequence, u32 sourceEpoch, u32 capturedMs)
        : world(worldId), incarnation(sourceIncarnation), sequence(sourceSequence),
          ownerId(owner), epoch(sourceEpoch), captureMs(capturedMs) {}
    bool valid() const {
        return ownerId < MAX_PLAYERS && world && incarnation && sequence;
    }
    bool sameSource(const SourceCapture& other) const {
        // A local epoch bump does not reset the shared source sequence.
        return valid() && other.valid() && ownerId == other.ownerId &&
            world == other.world && incarnation == other.incarnation;
    }
};
}
#endif

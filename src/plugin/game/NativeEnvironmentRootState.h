#ifndef COOP_NATIVE_ENVIRONMENT_ROOT_STATE_H
#define COOP_NATIVE_ENVIRONMENT_ROOT_STATE_H

#include "EngineEnvironmentItems.h"

#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
namespace coop { namespace engine {
// Only the post-original main-thread procedural pump may open this read phase.
// Nested/reentrant pumps are rejected. This is not a root mutation permission.
class NativeEmptyNestReadFrame {
    GameWorld* previous;
    NativeEmptyNestReadFrame(const NativeEmptyNestReadFrame&);
    NativeEmptyNestReadFrame& operator=(const NativeEmptyNestReadFrame&);
public:
    explicit NativeEmptyNestReadFrame(GameWorld*);
    ~NativeEmptyNestReadFrame();
};

// A zero-population witness is not a complete root graph or mutation authority.
// The caller must additionally close native creation/deferred work and saved data.
struct NativeEmptyNestPopulation {
    unsigned identityGeneration;
    unsigned int rootHand[5];
    unsigned originalPlatoonMatches;
    unsigned populationReferences[3];
    // Native declarations include planned population, not actual membership.
    int declaredCurrent[3];
    float declaredOriginal[3];
};
bool captureNativeEmptyNestPopulation(GameWorld*,const unsigned int rootHand[5],
    NativeEmptyNestPopulation*,const char** failure);

// Original native save-container bytes, not a replacement settings structure.
// No peer-local handle is interpreted as a JOIN identity by this interface.
struct NativeEmptyNestSnapshot {
    EnvironmentAnchor root;
    environment::NativeNestOrigin origin;
    char sourceName[128];
    std::vector<u8> bytes;
    NativeEmptyNestSnapshot() { memset(&root,0,sizeof(root));memset(sourceName,0,sizeof(sourceName)); }
};
bool captureNativeEmptyNestSnapshot(GameWorld*,const EnvironmentAnchor&,
    const EnvironmentGroupCensus&,NativeEmptyNestSnapshot&,const char** failure);
// Opt-in bounded native codec smoke observation. Never changes readiness.
void traceNativeEmptyNestSnapshots(GameWorld*,const EnvironmentGroupCensus&);
} }
#endif
#endif

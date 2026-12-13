#ifndef COOP_ENGINE_NATIVE_ENVIRONMENT_GROUPS_H
#define COOP_ENGINE_NATIVE_ENVIRONMENT_GROUPS_H

#include "../../netproto/EnvironmentItems.h"
#include <vector>

class GameWorld;

namespace coop { namespace engine {
// Hands and generation are local witnesses, never cross-peer identities.
struct NativeEnvironmentGroupSource {
    unsigned int groupHand[5],homeHand[5];
    unsigned int identityGeneration;
    char groupSID[128],sourceName[128],instanceID[128];
    // Immutable constructor world placement: local typed job composed with its
    // positively observed native parent input; zero after genuine saved-ID promotion.
    EnvironmentGroupPlacement placement;
    bool firstTime;
    bool complete;
};
struct NativeEnvironmentGroupChildState {
    EnvironmentItemObject state;
    unsigned int hand[5],parent[5],owner[5],persistent[5];
};
struct NativeEnvironmentGroupRead {
    NativeEnvironmentGroupSource source;
    // Current native room, restored after factory construction. The immutable
    // producer home in source is provenance, not a current parent witness.
    unsigned int insideBuilding[5];
    NativeEnvironmentGroupChildState child;
    float x,y,z,rotationW,rotationX,rotationY,rotationZ,respawnTime;
    bool hasChild;
};
struct NativeEnvironmentInventoryRow {
    InvItemEntry item;
    unsigned int hand[5];
};

// Lock-free publication fence, including empty group registration and retirement.
// Zero means unavailable/exhausted; source-table reads still require native proof.
u64 nativeEnvironmentGroupSourceRevision();
bool readNativeEnvironmentGroupSource(const void* opaqueGroup,NativeEnvironmentGroupSource* out);
// Exclusive genuine-native-save evidence. No source is promoted until the
// complete current registered set has distinct, successfully saved identities.
bool beginNativeEnvironmentGroupSavedAliases(GameWorld* world);
void abortNativeEnvironmentGroupSavedAliases();
bool nativeEnvironmentGroupSavedAliasesActive();
void rejectNativeEnvironmentGroupSavedAliases();
void stageNativeEnvironmentGroupSavedIdentity(const void* object,
    const unsigned int groupHand[5],unsigned int identityGeneration,
    const void* container,const char* groupSID,const char* instanceID,bool complete);
void confirmNativeEnvironmentGroupSavedContainer(const void* container,
    const char* savedFileLeaf,bool saveSucceeded);
bool sealNativeEnvironmentGroupSavedAliases(GameWorld* world);
bool captureNativeEnvironmentGroups(GameWorld*,std::vector<NativeEnvironmentGroupRead>&);
// Exact full source/instance/SID/placement lookup with one strict native read. This is not a
// replacement for the complete loaded-world census above at an authority gate.
bool readNativeEnvironmentGroupByIdentity(GameWorld*,const char* sourceName,
    const char* instanceID,const char* groupSID,const EnvironmentGroupPlacement&,NativeEnvironmentGroupRead*);
bool readNativeEnvironmentGroupChild(GameWorld*,const NativeEnvironmentGroupSource&,
    NativeEnvironmentGroupChildState*,bool* hasChild);
bool reconcileNativeEnvironmentGroupChild(GameWorld*,const NativeEnvironmentGroupSource&,
    const unsigned int expectedOldChildHand[5],const NativeEnvironmentGroupChildState* wanted,
    unsigned int outChildHand[5]);
bool reconcileAuthoritativeNativeEnvironmentGroup(GameWorld*,const NativeEnvironmentGroupSource&,
    const unsigned int expectedOldChildHand[5],const NativeEnvironmentGroupChildState* wanted,
    float respawnTime,unsigned int outChildHand[5]);
bool nativeEnvironmentGroupChildPending(const NativeEnvironmentGroupSource&);
#ifdef KENSHICOOP_HARNESS
// Read-only exact authoritative occupied-to-empty retirement witness.
bool observeNativeEnvironmentGroupEmptyPending(GameWorld*,const NativeEnvironmentGroupSource&,
    const unsigned int expectedOldChildHand[5],const EnvironmentItemObject& desired);
// Read-only recent successful authoritative occupied-to-empty operation. The
// exact consumed child survives rollback-base restoration as HARNESS evidence.
bool observeNativeEnvironmentGroupEmptyComplete(GameWorld*,const EnvironmentItemObject& original,
    const unsigned int expectedOldChildHand[5],const EnvironmentItemObject& desired);
#endif
// False proves this current world/source has no unresolved native mutation.
// Unknown identities, read faults and uncertain bootstrap effects fail closed;
// completed live capsules only retain lifetime and do not imply unresolved work.
bool nativeEnvironmentGroupMutationUnresolved(GameWorld*,const NativeEnvironmentGroupSource&);
bool captureEnvironmentPickupInventory(GameWorld*,const unsigned int ownerHand[5],
    std::vector<NativeEnvironmentInventoryRow>&);
} }
#endif

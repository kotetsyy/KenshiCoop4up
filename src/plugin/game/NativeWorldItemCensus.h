#ifndef KENSHICOOP_NATIVE_WORLD_ITEM_CENSUS_H
#define KENSHICOOP_NATIVE_WORLD_ITEM_CENSUS_H

#ifdef KENSHICOOP_HARNESS
#include "Engine.h"

namespace coop { namespace engine {

// Main game thread only, at the same safe point as the zone census. Diagnostic
// observation, not provenance, mutation authority, or a rendering census.
struct GlobalWorldItemGroupMember {
    unsigned int hand[5];
    char sid[128];
    bool inventory,equipped,physical,creatingPhysical,shouldPhysical;
};
struct GlobalWorldItemCensusStatus {
    const void* registryBinding;
    const void* registryStorage;
    const void* sentinelSlot;
    const void* sentinelValue;
    unsigned int maxSize, lastIdBefore, lastIdAfter;
    unsigned int generationBefore, generationAfter, threadId;
    unsigned int slotsVisited, closingSlotsVisited, liveSlots, closingLiveSlots;
    unsigned int nullNonliveSlots, sentinelSlots, nonItems, itemSlots;
    unsigned int canonicalAliases;
    unsigned int inventoryItems, equippedItems, nonphysicalItems;
    unsigned int physicalWorldItems, groundItems, notGround, written;
    unsigned int queuedItems, unloadedZones, loadingZones, noContentZones;
    unsigned int unresolved, identityConflicts, nonFinite, overflow, liveOverflow;
    unsigned int changedSlots, changedStates;
    unsigned int retiredAliases, closingRetiredAliases;
    unsigned int crossRegistryAliases, closingCrossRegistryAliases;
    const void *firstCrossRegistryObject,*firstCrossRegistryOwner,*firstCrossRegistryList;
    unsigned int firstCrossRegistrySlot,firstCrossRegistryHand[5],firstCrossRegistryOwnerHand[5];
    const void* firstRetiredObject;
    unsigned int firstRetiredSlot;
    unsigned __int64 firstRetirement;
    unsigned int lifetimeCapacity, lifetimeRecords, lifetimeActive;
    unsigned __int64 lifetimeRevisionBefore, lifetimeRevisionAfter;
    bool lifetimeObserversReady, lifetimeFault;
    unsigned __int64 identityDigestBefore, identityDigestAfter;
    unsigned __int64 stateDigestBefore, stateDigestAfter;
    unsigned __int64 pendingMessagesBefore, pendingMessagesAfter;
    unsigned __int64 pendingKillsBefore, pendingKillsAfter;
    // The same three typed live-size reads, kept separately for phase witnesses.
    unsigned __int64 pendingKillPhasesBefore[3], pendingKillPhasesAfter[3];
    bool pendingKillPhasesBeforeCaptured, pendingKillPhasesAfterCaptured;
    const char* reason; // static diagnostic text; never native-owned storage
    const char* bindingStage;
    const void* bindingAddress;
    unsigned int bindingMismatch, bindingExpected, bindingActual;
    const char* firstIdentityFailure;
    const void* firstFailureObject;
    unsigned int firstFailureSlot, firstFailureHand[5];
    int firstFailureNativeMatch, firstFailureGenericMatch;
    bool firstFailureHandCaptured;
    // Exact native backrefs, recorded before candidate spatial/ownership filters.
    // Opening observations are evidence of presence, never mutation authority.
    unsigned int groupMatches,closingGroupMatches,groupMemberRows;
    GlobalWorldItemGroupMember groupMembers[8];
    bool bindingSupported, storageReadable, exactClosure, unavailable;
    bool fault, unstable, complete;
};

// Harness-only passive observers. Install once before native object creation;
// reset at the main-thread world/identity boundary. Reset discards certificates,
// not process-sticky hook/race/capacity failures. No native state is changed.
bool installNativeWorldItemLifetimeObservers();
void resetNativeWorldItemLifetimeRecords();

#ifdef KENSHICOOP_NET_DIAG
// Explicit KENSHICOOP_NATIVE_WORK_TRACE=1 only. The room scenario alone arms
// after its first fully successful END sample; counting/admission never arms.
// Borrow literal strings only. These observers confer no root lifetime proof.
void armNativeWorldItemWorkTrace(GameWorld* world);
void observeNativeWorldItemWorkBoundary(GameWorld* world,const char* phase);
const char* beginNativeWorldItemWorkOrigin(const char* literalOrigin);
void endNativeWorldItemWorkOrigin(const char* previousOrigin);
// Existing explicit NEST-resolution opt-in only; bounded distinct-root profile.
// Full native platoon registry observations are not graph completeness or authority.
void traceNativeNestPlatoonOwners(GameWorld* world,const void* town,
    const unsigned int ownerHand[5]);
#endif

// Returns written even when incomplete: callers MUST retain/report incomplete
// status and MUST NOT interpret partial/empty rows as physical absence. Capacity
// zero is a counting capture (overflow records every otherwise returnable row).
// All item types/provenances are considered; native onGround is not a filter.
// Bounds: 1,048,576 slots and 65,536 live scalar snapshots, no heap allocations.
unsigned int captureGlobalEnvironmentItemCandidates(GameWorld* gw,
    GroundItemRow* out, unsigned int capacity, GlobalWorldItemCensusStatus* status,
    const void* observedGroup=0);

} }
#endif
#endif

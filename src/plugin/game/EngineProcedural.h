#ifndef KENSHICOOP_ENGINE_PROCEDURAL_H
#define KENSHICOOP_ENGINE_PROCEDURAL_H
#include "Engine.h"
#include "../../netproto/Wire.h"
#include "EngineNativeEnvironmentGroups.h"
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
#include "../core/EnvironmentItemsState.h"
#endif
class RootObjectBase;
class Item;
class GameDataContainer;
class GameData;
class GameSaveState;
namespace coop {
namespace procedural { class RegionSnapshot; }
namespace engine {
// Invocation-only saved category38 -> original factory input certificate.
// Pointers are borrowed; never retain beyond the original synchronous process.
struct NativeSavedNestRestoreInput {
    void *source,*collection,*instance,*state,*receiver,*recipe;
    unsigned int identityGeneration,thread,savedHand[5];
    float position[3];
    char collectionSID[128],instanceID[128],recipeSID[128],stateSID[128];
};
bool captureNativeSavedNestRestoreInput(void* work,NativeSavedNestRestoreInput* out,const char** reason);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
// Observation only: exact native fresh-selector occurrence currently inside its
// matching synchronous create call. Zero outside it; never mutation authority.
unsigned int nativeFreshNestSelectionSequence();
#endif
// Local read-only certificate of an exact native ZoneMapContent::loadItems input.
// It proves loaded-world provenance only, never procedural origin or mutation
// authority. Unknown/unreadable items stay protected. No native pointers or
// handles belong on the wire.
struct NativeLoadedWorldItemSource {
    unsigned int hand[5],identityGeneration;
    char sourceName[128],stateUid[128]; // complete strings only; no truncation
    i32 zoneX,zoneZ;
};
bool observeNativeZoneLoadedItem(Item*,GameDataContainer*,GameData*);
void revokeNativeZoneLoadedItemBeforeReload(Item*);
// Optional immutable registration token survives unrelated census revisions;
// revocation/reload of this exact native record always changes it.
bool readNativeZoneLoadedItemSource(Item*,NativeLoadedWorldItemSource*,u64* recordToken=0);
void resetNativeZoneLoadedItemSources();
u64 nativeLoadedWorldItemSourceRevision();
struct ProceduralRegionRead {
    i32 x,z; bool complete;
    // Process-local ZoneMapContent::loadItems invocation witness; 0 is unknown.
    // Not a network identity or proof that delayed generation has completed.
    u64 sourceLoadEpoch;
};
struct ProceduralBedRead {
    ProceduralObject object; unsigned int hand[5]; bool procedural,replica,saved,safeToRemove;
#ifdef KENSHICOOP_HARNESS
    const char* removalBlocker; // first rejected guard; later guards are not observed
    int creationUnsafe; // -1: journal not observed; 0/1: immutable birth evidence
    bool identityTrace,identityRead;
    const void* identityObjectAddress; const void* identityMemberAddress; // process-local diagnostics only
    unsigned int sourceGeneration,sourceBirthSamples; // current records, not a network identity
    int instanceBase,instanceMod,instanceModified;
    u64 instanceUidLength,layoutLength;
    char instanceUid[80],layoutIdentity[48];
    bool parentTrace,parentExists,parentRead,parentHandRead,parentCurrent,parentInsideRead,parentInsideMatches,parentOwnerPlayer;
    unsigned int parentHand[5],parentInsideHand[5];
    int parentBase,parentMod,parentModified;
    u64 parentUidLength,parentLayoutLength,parentSidLength;
    char parentUid[80],parentLayout[48],parentSid[48];
    float parentX,parentY,parentZ;
#endif
};
#ifdef KENSHICOOP_HARNESS
// Immutable layout origin, followed through an observed native member save and
// a subsequent saved factory birth. Native handles remain process-local.
struct ProceduralBedSourceIdentity {
    unsigned int generation;
    int base,mod,modified;
    bool canonical,savedAlias,savedReload;
    char sourceName[80],layoutUid[48],parentSid[48],parentUid[80],savedUid[80];
};
bool copyProceduralBedSourceIdentity(const ProceduralBedRead&,ProceduralBedSourceIdentity*);
#endif
// Observe genuine native group serialisation and successful container saves.
// Both hooks must be installed before beginning saved-identity alias capture.
void installNativeGroupSavedIdentityObservers(RootObjectBase* object);
bool nativeGroupSavedIdentityObserversReady();
// Positive membership from exact Item::_serialise calls within one group save.
// Borrowed pointers are valid only with the caller-owned native source/capsule.
struct NativeEnvironmentGroupSaveWitness {
    Item* item;
    unsigned int hand[5];
    GameData* leaf;
    unsigned int memberCount;
    bool complete;
    NativeEnvironmentGroupChildState before,after;
};
// Synchronous public virtual save; the existing typed constructor hook snapshots
// the genuine group InstanceID* before native mutation and restores it on all exits.
// Caller owns *out and the supplied native source must outlive that state.
bool serialiseNativeEnvironmentGroup(RootObjectBase*,GameDataContainer*,GameData*,
    GameSaveState** out,NativeEnvironmentGroupSaveWitness*);
bool installProceduralWorldHooks();
bool proceduralWorldHooksReady();
bool proceduralRegionGenerationIdle(GameWorld*,i32 x,i32 z);
// Bootstrap cut only: native deferred generation, factory/system work and
// observed population scopes must be idle. Never a census or READY certificate.
bool proceduralBootstrapGenerationIdle(GameWorld*,unsigned int* deferredCount=0);
// Enqueue/birth/adoption/reset revision; complete-region certification must
// remain fenced against this value after native capture, not only during it.
u64 proceduralOriginRevision();
void resetProceduralWorldRecords();
// Main thread only; refresh the native player-class lease for one grid cell
// (0..63 on each axis). Release by stopping refreshes, never by forced unload.
// True means the native call completed, even if its bool result was false;
// it does not certify loaded state, capture completeness, or READY.
bool refreshProceduralRegionDemand(GameWorld*,i32 x,i32 z);
unsigned int enumerateProceduralRegions(GameWorld*,ProceduralRegionRead*,unsigned int,bool*);
unsigned int captureProceduralBeds(GameWorld*,i32,i32,ProceduralBedRead*,unsigned int,bool*);
// Complete current HOST authority is mandatory, including all co-located rows.
// Failure output is a durable stage/reason literal; it never changes pending/ACK.
bool createProceduralBed(GameWorld*,const ProceduralObject&,const procedural::RegionSnapshot&,
                         u64,unsigned int[5],const char** failureReason=0);
// Attach a fully matched saved bed to the procedural set without changing or
// deleting its native object, layout links, or saved-origin removal protection.
bool adoptSavedProceduralBed(GameWorld*,const unsigned int[5],const ProceduralObject&);
bool removeProceduralBed(GameWorld*,const unsigned int[5]);
void setProceduralWorldJoin(bool);
void setProceduralRegionReady(i32,i32,bool);
bool proceduralBedTemplate(const char* sid);
// 1 positive generation/created replica, 0 saved/player (even adopted), -1 unknown.
int proceduralBedOrigin(const unsigned int hand[5]);
void clearProceduralRegionReadiness();
// Single existing RootObjectFactory::process detour owns these scopes. Leave
// must execute in __finally, including native exceptions and nested consumers.
void proceduralFactoryWorkEnter(void* work);
void proceduralFactoryWorkLeave();
void proceduralFactoryProcessSeamReady(bool);
// Positive current native generation only; excludes bed-only layout scopes.
// Callers must still reject their own saved/replica and explicit unknown frames.
bool proceduralEnvironmentGenerationActive();
// Private bridges keep ZoneManager isolated from EngineInternal's SDK prelude.
bool readProceduralBedNative(GameWorld*,void*,ProceduralBedRead*);
struct ProceduralBedBirth {
    unsigned int generation;
    int origin;
#ifdef KENSHICOOP_HARNESS
    // Hex encodes at most 160 source bytes; lengths are the original SDK sizes.
    struct SourceText {
        unsigned long long length;
        unsigned int flags,copied; // 1 length read, 2 bounded read complete, 4 truncated, 8 fault
        char hex[321];
    };
    unsigned int factoryReferenceMask; // callback=1, door=2, Layout=4; presence only
    unsigned int sourceReadFlags; // state=1, container=2, base=4, instance=8, fault=16
    bool sourceStatePresent,sourceInstancePresent,sourceContainerPresent,sourceBasePresent;
    bool sourceBaseDatafile,sourceReadonly;
    short sourceCreated,sourceModified;
    SourceText sourceName,sourceBaseSid,sourceInstanceId,sourceRefId;
    unsigned int saveFlags; // present / firstTime / named dataSource / instanceID
    unsigned int scopeDepth,scopeDelayedDepth,scopeGeneration,scopeSource;
    bool scopeGenerated,scopeActiveLevel,scopeBedsOnly;
    char scopeWorkSid[48];
#ifdef KENSHICOOP_NET_DIAG
    environment::NativeNestBinding nestOrigin;
    const void* nativeFactoryData;
#endif
#endif
};
// Observe input state before the native factory can consume or mutate it.
ProceduralBedBirth captureProceduralBedBirth(void* saveState);
#ifdef KENSHICOOP_HARNESS
void captureProceduralBedBirthSource(void* saveState,void* factoryData,ProceduralBedBirth&);
// Borrowed loader-callback evidence only; no active-registry/lifetime authority.
struct ProceduralLoaderRegionRead {
    unsigned int flags; // zonemap type=1, zone=2, backlink=4, coordinates=8, fault=16
    i32 x,z;
};
void captureProceduralLoaderRegion(const void*,ProceduralLoaderRegionRead*);
#endif
void recordProceduralBedBirth(void*,const ProceduralBedBirth&,bool unsafeCreationReferences);
bool proceduralNativeHooksReady();
bool proceduralRegionAtObject(void*,i32*,i32*);
bool proceduralLoadedReferencesClear(GameWorld*,void*);
bool proceduralCharacterReferencesClear(void*,const unsigned int[5]);
} }
#endif

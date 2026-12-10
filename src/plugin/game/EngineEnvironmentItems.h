#ifndef COOP_ENGINE_ENVIRONMENT_ITEMS_H
#define COOP_ENGINE_ENVIRONMENT_ITEMS_H
#include "Engine.h"
#include "../../netproto/EnvironmentItems.h"
#include "EngineNativeEnvironmentGroups.h"
#include "../core/EnvironmentItemsState.h"
#include <vector>
class Inventory;
class GameDataContainer;
class GameData;
namespace coop { namespace engine {
typedef bool (*EnvironmentEncodeActorFn)(const unsigned int localHand[5],u32* streamOwner,unsigned int streamKey[5]);
typedef bool (*EnvironmentResolveActorFn)(const EnvironmentAnchor&,unsigned int localHand[5]);
void setEnvironmentActorResolvers(EnvironmentEncodeActorFn,EnvironmentResolveActorFn);
struct EnvironmentNativeRow;
// Called at Character::addOrder before the SDK retains its target. True defers.
typedef bool (*EnvironmentPickupOrderFn)(void*,Character*,Item*);
void setEnvironmentPickupOrderHandler(EnvironmentPickupOrderFn,void* context);
// Pickup checkpoint identities are actual player-roster members, not the
// nonplayer-only descriptors used for world-item ownership anchors.
// These read-only helpers grant no inventory/source mutation authority.
bool readEnvironmentPickupActorIdentity(GameWorld*,const unsigned int actor[5],EnvironmentAnchor*);
bool findEnvironmentPickupActorByIdentity(GameWorld*,const EnvironmentAnchor&,unsigned int actor[5]);
bool reserveEnvironmentPickupActor(const unsigned int actor[5],const unsigned int child[5]);
bool authorizeEnvironmentPickupActor(const unsigned int actor[5],const unsigned int child[5]);
void revokeEnvironmentPickupActor(const unsigned int actor[5]);
void releaseEnvironmentPickupActor(const unsigned int actor[5]);
bool environmentPickupActorPending(const unsigned int actor[5]);
bool environmentPickupInventoryPending(Inventory*);
void pumpEnvironmentPickupOrders(); // game thread only; registers bookkeeping independently of legacy INV
int environmentPickupInsertionAllowed(Inventory*,Item*); // -1 block, 0 ordinary, 1 exact native grant
bool submitEnvironmentPickupOrder(GameWorld*,const unsigned int actor[5],const EnvironmentNativeRow&);
bool environmentPickupOrderPending(const unsigned int actor[5],bool* pending);
bool cancelEnvironmentPickupOrder(const unsigned int actor[5]);
struct EnvironmentNativeRow {
    EnvironmentItemObject object;
    unsigned int hand[5];
    NativeEnvironmentGroupSource groupSource;
    // Read-only provenance; only an exact authenticated native pickup may move it.
    environment::ProtectedLoadedWitness loadedWitness;
    EnvironmentLoadedSourceDescriptor localLoadedSource; // immutable actual saved UID, even in canonical output
    // Separate sealed HOST generated-to-save projection; captureToken==0 means absent.
    // localLoadedSource/loadedWitness remain actual native load provenance (zero here).
    environment::SerializedProceduralWitness serializedWitness;
    // Positive native birth after the bootstrap save, not a saved-source UID.
    // Scope and exact native incarnation are process-local, never transmitted.
    environment::RuntimeProceduralWitness runtimeWitness;
    bool replica;
};
// Exact transaction evidence, not standalone reconciliation/deletion authority.
bool environmentPickupSourceCurrent(GameWorld*,const EnvironmentNativeRow&);
bool environmentPickupSourceConsumed(GameWorld*,const unsigned int actor[5],const EnvironmentNativeRow&);
// Calls the SDK once for the existing native source; callers prove both planes.
bool relocateEnvironmentPickupReplica(GameWorld*,const unsigned int actor[5],const EnvironmentNativeRow&);
// Stack-only evidence around the existing guarded native Item serializer.
// A raw source/hand is never rewritten; output aliases belong to one armed save.
struct EnvironmentLoadedSerialiseWitness {
    Item* item;
    GameDataContainer* container;
    EnvironmentItemObject object;
    EnvironmentLoadedSourceDescriptor rawSource;
    environment::ProtectedLoadedWitness native;
    u64 captureToken;
    unsigned int environmentGeneration;
    int type;
    bool captured;
    environment::SerializedProceduralWitness procedural;
    GroundItemIdentityRow proceduralInput; // exact native raw load/source/UID bytes, never rewritten
    int origin; // 0 unrelated, 1 native loaded, 2 positively witnessed procedural
    i32 zoneX,zoneZ;
};
void environmentLoadedSerialiseBefore(Item*,GameDataContainer*,int type,EnvironmentLoadedSerialiseWitness*);
void environmentLoadedSerialiseAfter(Item*,GameDataContainer*,int type,GameData* result,
    const EnvironmentLoadedSerialiseWitness&);
// Parent arms before the exact bootstrap save and aborts unexpected save edges.
// One pending-observation fence covers loaded and generated serializer callbacks.
// Seal requires native completion + the fingerprint of that save's settled folder;
// a procedural birth/raw input alone never supplies a saved-output UID.
// No ordinary autosave can overwrite the frozen world/global-load association.
bool beginEnvironmentLoadedSerialiseAliases(GameWorld*,const char* saveName);
// Unknown initialization state also vetoes unrelated native serialization.
bool environmentLoadedSerialiseAliasesArmed();
void abortEnvironmentLoadedSerialiseAliases();
bool sealEnvironmentLoadedSerialiseAliases(GameWorld*,u64 worldToken,u32 load,const char* saveName,u32 fingerprint);
void setEnvironmentLoadedSerialiseScope(GameWorld*,bool host,u64 worldToken,u32 load);
struct EnvironmentGroupCensus {
    GameWorld* world;
    unsigned int identityGeneration;
    procedural::NativeCensusFence census;
    std::vector<NativeEnvironmentGroupRead> rows;
    EnvironmentGroupCensus():world(0),identityGeneration(0) {}
};
// Installed before native world loading. Generation and queued creation remain native.
bool installEnvironmentItemHooks();
#ifdef KENSHICOOP_HARNESS
// Exact-SID observation only; never enables origin authority or interaction vetoes.
bool installEnvironmentItemTraceHooks();
bool environmentItemTraceHooksReady();
#endif
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
// Game-thread, post-native-work raw whole-registry witness; no pose getters,
// serialization, graph authority or READY effect. Opt-in, >=2s sampling, <=128
// snapshots/generation; incomplete/capped reads are explicitly marked in END.
void traceNativeEnvironmentNestRegistry(GameWorld*,const char* phase);
// Accepts only the originally pinned setup body plus our verified entry detour.
// The unchanged tail and owned relay are revalidated; no graph/mutation grant.
bool nativeNestSetupBodySupported(const void* body,size_t bytes,u64 originalHash);
#endif
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
// Copies only facts witnessed inside the original fresh producer/create call.
// No borrowed selector/entry pointer is retained; origin is not mutation authority.
bool recordEnvironmentFreshNestOrigin(GameWorld*,RootObject*,unsigned int identityGeneration,
    u64 occurrence,GameData* recipe,const char* sourceName,const char* sourceSid);
// Requires the same current native incarnation, not merely matching template/pose.
bool readEnvironmentNestOrigin(GameWorld*,const unsigned int hand[5],
    environment::NativeNestOrigin*);
// Retained NEST parent source witnessed through any native Building birth chain.
// Current parent alone cannot manufacture ancestry or authorize object mutation.
bool readProceduralNestChildBinding(void*,environment::NativeNestBinding*);
// Invalidate before a native constructor, destructor or registration can reuse
// the allocation. Metadata only: do not read the object or alter native lifetime.
void forgetProceduralNestChildOrigin(const void*);
#endif
// Read-only typed TOWN/NEST identity and registry uniqueness; no mutation grant.
bool readEnvironmentTownIdentity(GameWorld*,const unsigned int hand[5],EnvironmentAnchor*);
// Process-local SDK scalar state; these helpers grant no mutation authority.
// Guard only: an empty child hand does not certify an empty native group.
bool environmentObservedGroupChildSafe(GameWorld*,const NativeEnvironmentGroupSource&,const unsigned int childHand[5]);
// Native census/serialization may observe an AI PICKUP target. This grants no
// reconciliation authority and leaves the mutation guard above unchanged.
bool environmentObservedGroupChildReadSafe(GameWorld*,const NativeEnvironmentGroupSource&,const unsigned int childHand[5]);
// Scalar/owner observation also supports a newly loaded, not-yet-physical child.
// Successful reading alone grants no provenance, mutation permission or READY.
bool readEnvironmentGroupChildState(Item*,NativeEnvironmentGroupChildState*);
bool applyEnvironmentGroupChildState(Item*,const NativeEnvironmentGroupChildState&,bool activate);
bool environmentItemHooksReady();
// Native work/birth/exclusion/removal and loaded-item/group source revision.
// Regional observation publication/revocation does not mutate this fence.
u64 environmentOriginRevision();
void resetEnvironmentItemRecords();
void environmentSavedLoadEnter();
void environmentSavedLoadLeave();
void environmentSavedItemLoaded(void* object,bool inputCaptured,bool firstTime);
void environmentFactoryQueued(void* work,bool proceduralGeneration);
bool environmentItemExcluded(const unsigned int hand[5]);
u32 environmentFactoryWorkBegin(void* work);
// Balances every enabled begin, including unknown work and native exceptions.
void environmentFactoryWorkEnd();
void environmentFactoryProcessed(void* result,u32 generation);
void environmentExcludeItem(const unsigned int hand[5]);
// Positive native inventory membership/drop witnesses only; sampling and both-key
// exclusion share the journal Guard. Zero/stale generations or invalid full item
// hands leave both keys untouched; callers prove native identity outside Guard.
u32 environmentInventoryOriginGeneration();
bool environmentExcludeInventoryOrigin(u32 generation,const unsigned int before[5],const unsigned int after[5]);
// -1 pending/managed, 0 unmanaged, 1 managed region acknowledged.
int environmentItemInteraction(const unsigned int hand[5]);
// Read-only admission for a current native group child before Inventory::tryAddItem.
// Uses the acknowledged region on JOIN; never licenses group mutation.
bool environmentOriginalGroupPickupReady(Item*,const unsigned int hand[5]);
// A null certificate clears readiness; stale certificates cannot republish it.
void setEnvironmentRegionReady(i32 x,i32 z,const procedural::NativeCensusFence*);
// Consult the live regional certificate, not a coordinator's cached READY bit.
bool environmentRegionReady(i32 x,i32 z);
void clearEnvironmentRegionReadiness();
// Normal frame role assignment preserves current capture evidence. Session/world
// reset explicitly invalidates it even when the role has not changed.
void setEnvironmentJoin(bool join,bool resetCapture);
// A display without a current birth token or positive player ownership makes
// capture incomplete even when the GameSaveState identity hook saw no input.
bool captureEnvironmentGroupCensus(GameWorld*,EnvironmentGroupCensus&);
// Canonical reads revalidate actual JOIN loaded bindings or sealed HOST serializer
// output, including exact generated births. Reconciliation requests raw local
// descriptors explicitly; native raw sources/UIDs are never rewritten.
bool captureEnvironmentItems(GameWorld*,i32 x,i32 z,std::vector<EnvironmentNativeRow>&,
    procedural::NativeCensusFence* census=0,const EnvironmentGroupCensus* groups=0,bool canonicalLoaded=true,
    bool observeFailure=false);
// Temporary scenario-only diagnostics: zero outside a bounded opted invocation.
#ifdef KENSHICOOP_HARNESS
u32 environmentCaptureFailureTag();
bool claimEnvironmentCaptureWitnessFailure();
const char* environmentGroupChildReadFailure(unsigned int* exception);
#endif
bool publishEnvironmentLoadedBindings(GameWorld*,u64 worldToken,u32 load,i32 x,i32 z,u32 scope,u32 epoch,
    const std::vector<EnvironmentNativeRow>& raw,const environment::Objects& canonical,
    const procedural::NativeCensusFence&);
// JOIN-only exact saved-key ENV_FIXED repair. Caller fences its current scope/
// snapshot epoch; success is native post-readback, never READY or binding proof.
// Any actual write invalidates census/readiness, including failed post-readback.
bool repairEnvironmentLoadedFixedPosition(GameWorld*,u64 worldToken,u32 load,i32 x,i32 z,
    const EnvironmentNativeRow&,const EnvironmentItemObject&,const procedural::NativeCensusFence&);
// One synchronous read-only seed pass; caller clears borrowed anchors before
// capture/mutation or return. No native identity proof is reused across ticks.
bool environmentBindActors(GameWorld*,const EnvironmentItemObject&,std::vector<const EnvironmentAnchor*>& proved);
bool environmentPreflight(GameWorld*,const EnvironmentItemObject&,unsigned int parent[5],unsigned int owner[5],unsigned int persistent[5]);
// Requires this update's complete census; exact matches still prove live links
// and unique anchors, while mutations retain the strict native-save preflight.
bool environmentPreflightGroup(GameWorld*,const EnvironmentNativeRow&,const EnvironmentItemObject&,const EnvironmentGroupCensus&);
bool reconcileEnvironmentGroup(GameWorld*,const EnvironmentNativeRow&,const EnvironmentItemObject&,unsigned int outHand[5]);
bool environmentSafeToRemove(GameWorld*,const unsigned int hand[5]);
bool removeEnvironmentItem(GameWorld*,const unsigned int hand[5]);
bool spawnEnvironmentItem(GameWorld*,const EnvironmentItemObject&,unsigned int outHand[5]);
// Scenario preparation only: complete native ground census and exact nonplayer
// trader home, chosen by stable building anchor before walking into that room.
// Selection proves neither populated contents, managed provenance nor admission.
bool environmentMerchantRoom(GameWorld*,EnvironmentAnchor*,i32* x,i32* z);
#ifdef KENSHICOOP_HARNESS
struct EnvironmentRoomFixtureRead {
    unsigned int room[5],trader[5],traderInside[5];
    float traderX,traderY,traderZ;
    bool interiorPresent,entitiesLoaded;
    int entitiesToLoad;
};
// Read-only shell observations; these flags do not certify interior completeness.
// On failure, a non-null output is zeroed with entitiesToLoad=-1 (unobserved).
bool readEnvironmentMerchantRoomFixture(GameWorld*,const EnvironmentAnchor&,EnvironmentRoomFixtureRead*);
#endif
// Existing exact native Inventory recipe; parent adds thin wrapper, not a second implementation.
Item* fabricateEnvironmentItem(GameWorld*,const InvItemEntry&);
} }
#endif

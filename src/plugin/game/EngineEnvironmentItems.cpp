#include "EngineInternal.h"
#include "EngineEnvironmentItems.h"
#include "EngineScenario.h"
#include "EngineProcedural.h"
#include "EngineNativeEnvironmentGroups.h"
#include "NativeWorldItemCensus.h"
#include "../core/EnvironmentItemsState.h"
#include <kenshi/RootObjectFactory.h>
#include <kenshi/InstanceID.h>
#include <kenshi/AI/AI.h>
#include <kenshi/AI/AITaskSystem.h>
#include "InventoryTransactionBridge.h"
#include <kenshi/GameDataManager.h>
#include <kenshi/SharedKing.h>
#include <map>
#include <set>
#include <string>
#include <algorithm>
#include <cmath>
#include <cstring>
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
#include <intrin.h>
#include <xmmintrin.h>
#include <kenshi/HandleManager.h>
#endif

namespace coop { namespace engine {
unsigned int beginRawLoadedGroundItemInput(Item*,GameDataContainer*,GameData*);
void finishRawLoadedGroundItemInput(Item*,unsigned int);
bool installNativeZoneItemSourceTrace();
bool currentNativeZoneItemSource(GameDataContainer*,int*,int*);
void resetNativeZoneItemSourceTrace();
bool nativeZoneOwnsItemSave(Item*,GameDataContainer*,i32,i32);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
const char* nativeNestChildZoneContent(const RootObjectBase*,unsigned*,unsigned*,unsigned*);
#endif

static __declspec(thread) const char* lastGroupGuardStage=0;
static bool observedGroupGuardFailure(const char* stage,const NativeEnvironmentGroupSource& source,bool mutation,
    const unsigned int* child=0,const unsigned int* link=0);
namespace {
struct Key {
    unsigned int h[5];
    Key() { memset(h,0,sizeof(h)); }
    explicit Key(const unsigned int* p) { memcpy(h,p,sizeof(h)); }
    bool operator<(const Key& b) const { return memcmp(h,b.h,sizeof(h))<0; }
};
struct Birth {
    unsigned int generation,identityGeneration;u64 bornRevision;Item* item;bool replica;
    Birth():generation(0),identityGeneration(0),bornRevision(0),item(0),replica(false) {}
};
struct Ticket {
    unsigned int generation; GameData* data; GameSaveState* save;
    FactoryCallbackInterface* callback; RootObjectContainer* container;
    Building* home; Faction* faction; Ogre::Vector3 position;
    Ogre::Quaternion rotation; float age; bool activeLevel;
};
// Borrowed inputs live only until the matching native create invocation exits.
// Unlike queued work, create's synchronous stack payload bypasses the ctor hook.
struct FactoryInvocation {
    FactoryInvocation* previous; Ticket ticket; bool pending;
};
__declspec(thread) FactoryInvocation* factoryInvocation=0;
CRITICAL_SECTION recordsLock;
bool lockReady=false,hooksReady=false,joinWorld=false;
GameWorld* capturedWorld=0;
unsigned int capturedWorldIdentityGeneration=0;
environment::NativeNestOrigins nativeNestOrigins;
GameWorld* nativeNestOriginWorld=0;
unsigned nativeNestOriginGeneration=0;
bool nativeNestOriginRetirementReady=false;
unsigned int generation=1;
bool inventoryOriginGenerationExhausted=false; // Never reissue old inventory-origin tokens after wrap.
u64 journalRevision=0;
LONG active=0;
EnvironmentEncodeActorFn encodeActor=0;
EnvironmentResolveActorFn resolveActor=0;
EnvironmentPickupOrderFn pickupOrderHandler=0;
void* pickupOrderContext=0;
struct PickupReservation { Key child;bool native;PickupReservation():native(false) {} };
std::map<Key,PickupReservation> pickupActors;
typedef void (__fastcall* PickupOrderFn)(Character*,Building*,TaskType,RootObject*,bool,bool,const Ogre::Vector3*);
PickupOrderFn pickupOrderOriginal=0;
struct DeferredPickupOrder {
    unsigned int actor[5],child[5],destination[5],identityGeneration;
    Ogre::Vector3 position;
    bool shift,clear;
};
DeferredPickupOrder deferredPickupOrders[MAX_PLAYERS*64];
unsigned deferredPickupOrderCount=0;
bool deferPickupOrder(Character*,Building*,RootObject*,bool,bool,const Ogre::Vector3*);
void __fastcall pickupOrderHook(Character* actor,Building* destination,TaskType task,
        RootObject* subject,bool shift,bool clear,const Ogre::Vector3* position) {
    unsigned int actorHand[5];
    if (hooksReady && actor && readObjectHand(actor,actorHand)) {
        // The reserved actor cannot replace a queued authoritative native order.
        if (environmentPickupActorPending(actorHand)) return;
        if (task==PICKUP && subject && subject->typeIsAnItem()) {
            // Native AI workers never enter Replicator's game-thread maps.
            if (!g_inventoryBookkeepingThread) {
                if (deferPickupOrder(actor,destination,subject,shift,clear,position)) return;
            } else if (pickupOrderHandler &&
                pickupOrderHandler(pickupOrderContext,actor,static_cast<Item*>(subject))) return;
        }
    }
    pickupOrderOriginal(actor,destination,task,subject,shift,clear,position);
}
std::map<Key,Birth> births;
std::set<Key> excluded;
std::map<void*,Ticket> tickets;
struct DeferredItem { unsigned int generation;GameData* data;Ogre::Vector3 position; };
std::map<Item*,DeferredItem> delayedItems;
std::map<std::pair<i32,i32>,procedural::NativeCensusFence> readiness;
std::map<std::pair<i32,i32>,std::vector<EnvironmentNativeRow> > capturedGroups;
std::map<std::pair<i32,i32>,std::map<Key,EnvironmentNativeRow> > acknowledgedGroups;
struct LoadedWorldObserved {
    EnvironmentItemObject object;
    bool nativeOnGround;
};
// Exact loaded hands from the last complete physical census, scoped by region.
// The region's readiness fence remains the authority for using this snapshot.
std::map<std::pair<i32,i32>,std::map<Key,LoadedWorldObserved> > capturedLoaded;
struct CanonicalLoadedBinding {
    environment::ProtectedLoadedWitness witness;
    u64 id;
    EnvironmentLoadedSourceDescriptor source;
};
struct CanonicalLoadedRegion {
    GameWorld* world;
    u64 worldToken;
    u32 load,scope,epoch;
    procedural::NativeCensusFence census;
    std::map<Key,CanonicalLoadedBinding> rows;
};
// Projection only: the raw census and native source registry remain untouched.
std::map<std::pair<i32,i32>,CanonicalLoadedRegion> canonicalLoadedRegions;
struct SerializedNativeRecord {
    Item* item;
    GroundItemIdentityRow input;
};
struct LoadedSerialiseCapture {
    GameWorld* world;
    u64 token,worldToken,birthRevision;
    u32 load,fingerprint;
    unsigned int environmentGeneration,identityGeneration;
    char saveName[64];
    bool armed,sealed;
    const char* failureReason;
    environment::ProtectedLoadedSerialiseAliases rows;
    environment::SerializedProceduralAliases proceduralRows;
    std::map<Key,SerializedNativeRecord> proceduralObjects; // sealed native identity, never dereference a retired pointer
    LoadedSerialiseCapture():world(0),token(0),worldToken(0),birthRevision(0),load(0),fingerprint(0),
        environmentGeneration(0),identityGeneration(0),armed(false),sealed(false),failureReason(0) { saveName[0]=0; }
    void clear() {
        world=0;token=worldToken=birthRevision=0;load=fingerprint=0;environmentGeneration=identityGeneration=0;
        saveName[0]=0;armed=sealed=false;failureReason=0;rows.clear();proceduralRows.clear();proceduralObjects.clear();
    }
};
LoadedSerialiseCapture stagedLoadedAliases,sealedLoadedAliases;
u64 loadedAliasToken=0;
bool loadedAliasRequired=false,loadedAliasHost=false;
GameWorld* loadedAliasWorld=0;
u64 loadedAliasWorldToken=0;
u32 loadedAliasLoad=0;
__declspec(thread) unsigned int populationDepth=0;
__declspec(thread) unsigned int populationScopes[64];
__declspec(thread) unsigned int replicaDepth=0;
__declspec(thread) unsigned int savedLoadDepth=0;
struct Guard { Guard(){ EnterCriticalSection(&recordsLock); } ~Guard(){ LeaveCriticalSection(&recordsLock); } };
// recordsLock held. Native generation can leave a positively witnessed loose
// item out of the bootstrap zone save, even when it predates that save. Keep
// its real runtime identity; never invent a saved UID or admit an unknown birth.
bool unserializedProceduralBirthLocked(const Key& key) {
    const std::map<Key,Birth>::const_iterator birth=births.find(key);
    return sealedLoadedAliases.sealed && sealedLoadedAliases.token &&
        sealedLoadedAliases.environmentGeneration==generation &&
        sealedLoadedAliases.identityGeneration==groundItemIdentityGeneration() &&
        sealedLoadedAliases.birthRevision<=journalRevision &&
        birth!=births.end() && birth->second.item && birth->second.generation==generation &&
        birth->second.identityGeneration==sealedLoadedAliases.identityGeneration &&
        environment::runtimeProceduralBirthWithoutSavedOutput(birth->second.bornRevision,
            sealedLoadedAliases.birthRevision,journalRevision,
            sealedLoadedAliases.proceduralObjects.count(key)!=0) && !birth->second.replica &&
        !excluded.count(key);
}
bool inventoryOriginKey(const unsigned int h[5]) {
    return h && (h[0]==(unsigned int)ITEM || isConservedItemType(h[0])) && (h[3] || h[4]);
}
// recordsLock held; no native reads or registry access.
bool excludeItemLocked(const Key& key) {
    const bool added=excluded.insert(key).second;
    const bool removed=births.erase(key)!=0;
    if (added || removed) ++journalRevision;
    return added || removed;
}
// Called with recordsLock held. Keep the first failure, not a per-item stream.
void rejectLoadedAliasCapture(const char* reason,Item* item,GameDataContainer* container,
        int type,const char* source=0) {
    if (!stagedLoadedAliases.failureReason) {
        stagedLoadedAliases.failureReason=reason;
#ifdef KENSHICOOP_HARNESS
        char name[160]={0};
        __try {
            if (container) {
                size_t n=container->name.size();if (n>=sizeof(name)) n=sizeof(name)-1;
                memcpy(name,container->name.data(),n);name[n]=0;
            }
        } __except(EXCEPTION_EXECUTE_HANDLER) { strcpy(name,"<unreadable>"); }
        char line[768];_snprintf(line,sizeof(line)-1,
            "[environment-save] ALIAS-REJECT reason=%s token=%I64u item=%p type=%d source='%.127s' container='%.159s' env=%u/%u identity=%u/%u valid=%d complete=%d",
            reason,stagedLoadedAliases.token,item,type,source?source:"",name,
            stagedLoadedAliases.environmentGeneration,generation,
            stagedLoadedAliases.identityGeneration,groundItemIdentityGeneration(),
            stagedLoadedAliases.rows.valid()?1:0,stagedLoadedAliases.rows.complete()?1:0);
        line[sizeof(line)-1]=0;coop::logLine(line);
#else
        char line[192];
        _snprintf(line,sizeof(line)-1,"[environment-save] ALIAS-REJECT reason=%s token=%I64u type=%d",
            reason,stagedLoadedAliases.token,type);
        line[sizeof(line)-1]=0;coop::logLine(line);
#endif
    }
    stagedLoadedAliases.rows.reject();
    stagedLoadedAliases.proceduralRows.reject();
}
bool readPickupReservation(const unsigned int actor[5],PickupReservation* out) {
    if (!lockReady || !actor) return false;
    Guard guard;
    std::map<Key,PickupReservation>::const_iterator found=pickupActors.find(Key(actor));
    if (found==pickupActors.end()) return false;
    if (out) *out=found->second;
    return true;
}
bool anyPickupActors() {
    if (!lockReady) return false;
    Guard guard;return !pickupActors.empty();
}
bool pickupChildReserved(const unsigned int child[5]) {
    if (!lockReady || !child) return false;
    Guard guard;
    for (std::map<Key,PickupReservation>::const_iterator actor=pickupActors.begin();actor!=pickupActors.end();++actor)
        if (!memcmp(actor->second.child.h,child,20)) return true;
    return false;
}
// Denial-only retained classification survives native pickup's flag transition;
// it never grants insertion or substitutes an old census for current authority.
int retainedLoadedPickupClass(const unsigned int h[5],unsigned int identity) {
    Guard guard;
    const Key key(h);
    if (excluded.count(key)) return 0;
    if (capturedWorld && identity && capturedWorldIdentityGeneration==identity)
        for (std::map<std::pair<i32,i32>,std::map<Key,LoadedWorldObserved> >::const_iterator region=capturedLoaded.begin();
             region!=capturedLoaded.end();++region)
            if (region->second.count(key)) return 1;
    return -1;
}
bool retainedProceduralPickup(const unsigned int h[5],unsigned int identity) {
    Guard guard;
    const std::map<Key,Birth>::const_iterator birth=births.find(Key(h));
    // Denial/defer only, also while callbacks are in flight. The game thread
    // separately requires the completed seal and exact full descriptor.
    return loadedAliasRequired && !joinWorld && identity && identity==groundItemIdentityGeneration() &&
        birth!=births.end() && birth->second.generation==generation &&
        birth->second.identityGeneration==identity && !birth->second.replica && !excluded.count(Key(h));
}
bool deferPickupOrder(Character* actor,Building* destination,RootObject* subject,
        bool shift,bool clear,const Ogre::Vector3* position) {
    __try {
        Item* item=static_cast<Item*>(subject);NativeEnvironmentGroupSource source={};
        if (!actor->isPlayerCharacter()) return false;
        if (item->itemGroup) {
            if (!readNativeEnvironmentGroupSource(item->itemGroup,&source)) return false;
        } else {
            // Classification only: copy the current saved-source witness, never
            // run a world census or admit a pickup from a native AI worker.
            NativeLoadedWorldItemSource loaded={};
            unsigned int child[5]={0};
            if (!readNativeZoneLoadedItemSource(item,&loaded) &&
                (!readObjectHand(subject,child) || !retainedProceduralPickup(child,groundItemIdentityGeneration())))
                return false;
        }
        DeferredPickupOrder order;memset(&order,0,sizeof(order));
        if (!readObjectHand(actor,order.actor) || !readObjectHand(subject,order.child) ||
            (destination && !readObjectHand(destination,order.destination))) return true;
        order.identityGeneration=groundItemIdentityGeneration();
        order.position=position?*position:item->getPosition();order.shift=shift;order.clear=clear;
        EnterCriticalSection(&recordsLock);
        if (deferredPickupOrderCount<MAX_PLAYERS*64)
            deferredPickupOrders[deferredPickupOrderCount++]=order;
        LeaveCriticalSection(&recordsLock);
        return true; // bounded refusal does not let a worker mutate a managed source
    } __except(EXCEPTION_EXECUTE_HANDLER) { return true; }
}
u64 currentOriginRevisionLocked() {
    return environment::sourceRevision(journalRevision,nativeLoadedWorldItemSourceRevision(),
        nativeEnvironmentGroupSourceRevision());
}
bool regionCertificateCurrentLocked(const std::pair<i32,i32>& region) {
    if (InterlockedCompareExchange(&active,0,0)!=0) return false;
    const u64 revision=currentOriginRevisionLocked();
    const std::map<std::pair<i32,i32>,procedural::NativeCensusFence>::const_iterator found=readiness.find(region);
    return revision && found!=readiness.end() && found->second.current(revision);
}
#ifdef KENSHICOOP_HARNESS
bool readLifecycleTraceSetting() {
    char value[4]={0};
    return GetEnvironmentVariableA("KENSHICOOP_ENV_LIFECYCLE_DIAG",value,sizeof(value))==1 && value[0]=='1';
}
bool lifecycleTraceEnabled() {
    static const bool enabled=readLifecycleTraceSetting();
    return enabled;
}
// Separate from normal runtime dedup. Only opted scenario calls spend this
// process budget (8192 samples, well beyond the unchanged 60/70-second windows).
struct CaptureFailureObservation;
__declspec(thread) CaptureFailureObservation* captureFailureObservation=0;
struct CaptureFailureObservation {
    CaptureFailureObservation* previous;
    u32 tag;
    bool witnessFailure;
    const char* childReadStage;
    unsigned int childReadException;
    CaptureFailureObservation(bool observe):previous(captureFailureObservation),tag(0),witnessFailure(false),
            childReadStage(0),childReadException(0) {
        static volatile LONG count=0;
        if (observe) {
            LONG prior=InterlockedCompareExchange(&count,0,0);
            while (prior<8192) {
                const LONG actual=InterlockedCompareExchange(&count,prior+1,prior);
                if (actual==prior) { tag=(u32)prior+1;break; }
                prior=actual;
            }
        }
        // An unopted nested capture must not borrow its caller's diagnostic tag.
        captureFailureObservation=this;
        if (tag==8192) {
            try { coop::logLine("[environment-native] CAPTURE-ATTEMPT-LIMIT invocationCap=8192 furtherFailures=unknown admission=unchanged"); }
            catch (...) {}
        }
    }
    ~CaptureFailureObservation() { captureFailureObservation=previous; }
};
void observeCaptureReject(i32 x,i32 z,const char* reason,const unsigned int* item) {
    if (!captureFailureObservation || !captureFailureObservation->tag) return;
    static const unsigned int absent[5]={0};if (!item) item=absent;
    char line[640];_snprintf(line,sizeof(line)-1,
        "[environment-native] CAPTURE-ATTEMPT-FAIL observeOnly=1 captureTag=%u region=%d,%d reason=%s hand=%u,%u,%u,%u,%u invocationCap=8192 complete=0 admission=unchanged",
        captureFailureObservation->tag,x,z,reason,item[0],item[1],item[2],item[3],item[4]);
    line[sizeof(line)-1]=0;
    try { coop::logLine(line); } catch (...) {}
}
#endif
// A failed full census permanently revokes its previous proof. Clearing only
// the caller's output would leave sync queries and other members admitted.
struct CaptureProofAttempt {
    std::pair<i32,i32> region;
    bool complete;
    CaptureProofAttempt(i32 x,i32 z):region(x,z),complete(false) {}
    bool reject(const char* reason,const unsigned int* item=0,
            const unsigned int* link=0,const NativeLoadedWorldItemSource* source=0) {
#ifdef KENSHICOOP_HARNESS
        observeCaptureReject(region.first,region.second,reason,item);
#endif
        if (!lockReady) return false;
        Guard guard;
        // First failure per generation/region/gate/hand, at most 128 per process.
        // Keep retries observable without flooding logs or changing admission.
        struct Seen { unsigned int generation;std::pair<i32,i32> region;const char* reason;Key item; };
        static Seen seen[128];static unsigned int count=0;
        if (count==128) return false;
        const unsigned int currentIdentityGeneration=groundItemIdentityGeneration();
        const Key key=item?Key(item):Key();
        for (unsigned i=0;i<count;++i)
            if (seen[i].generation==currentIdentityGeneration && seen[i].region==region &&
                seen[i].reason==reason && !memcmp(seen[i].item.h,key.h,20)) return false;
        Seen& entry=seen[count++];entry.generation=currentIdentityGeneration;
        entry.region=region;entry.reason=reason;entry.item=key;
#ifdef KENSHICOOP_HARNESS
        static const unsigned int absent[5]={0};
        if (!link) link=absent;
        char line[1024];_snprintf(line,sizeof(line)-1,
            "[environment-native] CAPTURE-FAIL observeOnly=1 region=%d,%d reason=%s identityGeneration=%u hand=%u,%u,%u,%u,%u link=%u,%u,%u,%u,%u linkIsNest=%d sourceObserved=%d source='%.127s' state='%.127s' sourceZone=%d,%d sourceGeneration=%u originRevision=%I64u sourceRevision=%I64u row=%u cap=128 complete=0 admission=unchanged",
            region.first,region.second,reason,entry.generation,
            key.h[0],key.h[1],key.h[2],key.h[3],key.h[4],
            link[0],link[1],link[2],link[3],link[4],link[0]==(unsigned int)NEST?1:0,
            source?1:0,source?source->sourceName:"",source?source->stateUid:"",
            source?source->zoneX:0,source?source->zoneZ:0,source?source->identityGeneration:0,
            currentOriginRevisionLocked(),nativeLoadedWorldItemSourceRevision(),count);
        line[sizeof(line)-1]=0;coop::logLine(line);
        if (count==128) coop::logLine("[environment-native] CAPTURE-FAIL-LIMIT cap=128 furtherFailures=unknown admission=unchanged");
#else
        char line[192];
        _snprintf(line,sizeof(line)-1,"[environment-native] CAPTURE-FAIL region=%d,%d reason=%s",
            region.first,region.second,reason?reason:"unknown");
        line[sizeof(line)-1]=0;coop::logLine(line);
#endif
        return false;
    }
    ~CaptureProofAttempt() {
        if (complete || !lockReady) return;
        Guard guard;
        readiness.erase(region);
        canonicalLoadedRegions.erase(region);
        acknowledgedGroups.erase(region);
    }
};
bool anchor(GameWorld* world,const unsigned int h[5],EnvironmentAnchor* out);
bool populationActive() { return populationDepth && populationDepth<=64 && populationScopes[populationDepth-1]==generation; }
bool nativeGenerationActive() {
    // A local unknown work frame shadows the outer native generation source.
    return populationDepth ? populationActive() : proceduralEnvironmentGenerationActive();
}
bool nonPlayerBuilding(Building* b) {
    __try { return b && !(b->owner && b->owner->isPlayer) && !b->isThePlayer(); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool unclassifiedCandidate(const GroundItemRow& candidate) {
    const unsigned int* h=candidate.hand;
    __try {
        RootObject* root=resolveObjectByHand(h);
        if (!root || !root->typeIsAnItem()) return true;
        const bool itemGroup=static_cast<Item*>(root)->itemGroup!=0;
        if (root->owner && root->owner->isPlayer) return false;
        GroundItemIdentityRow row;
        if (!readGroundItemIdentity(h,&row) || row.identityTruncated) return true;
        if (row.insideBuilding[0]==(unsigned int)BUILDING && (row.insideBuilding[3] || row.insideBuilding[4])) {
            Building* parent=static_cast<Building*>(resolveObjectByHand(row.insideBuilding));
            if (parent && parent->getDataType()==BUILDING &&
                ((parent->owner && parent->owner->isPlayer) || parent->isThePlayer())) return false;
        }
        // Non-ground is a coverage candidate, never procedural-origin proof.
        // Keep the ground display veto: BuildingItemGroup may bypass saved input.
        static DWORD last=0;const DWORD now=GetTickCount();
        if (!last || now-last>=5000) {
            last=now;char line[1024];_snprintf(line,sizeof(line)-1,
                "[environment-native] CAPTURE-BLOCK reason=%s generation=%u identityGeneration=%u hand=%u,%u,%u,%u,%u sid='%s' savedInput=%d firstTime=%d parent=%u,%u,%u,%u,%u nativeOnGround=%d itemGroup=%d zone=%d,%d floor=%d pos=%.9g,%.9g,%.9g type=%u properOwner=%u,%u,%u,%u,%u inventoryOwner=%u,%u,%u,%u,%u",
                candidate.nativeOnGround?"unclassified-display":"unclassified-nonground",
                generation,groundItemIdentityGeneration(),h[0],h[1],h[2],h[3],h[4],row.item.stringID,row.savedInput?1:0,row.firstTime?1:0,
                row.insideBuilding[0],row.insideBuilding[1],row.insideBuilding[2],row.insideBuilding[3],row.insideBuilding[4],
                candidate.nativeOnGround?1:0,itemGroup?1:0,candidate.zoneX,candidate.zoneY,candidate.floor,
                candidate.x,candidate.y,candidate.z,row.item.itemType,
                row.properOwner[0],row.properOwner[1],row.properOwner[2],row.properOwner[3],row.properOwner[4],
                row.inventoryOwner[0],row.inventoryOwner[1],row.inventoryOwner[2],row.inventoryOwner[3],row.inventoryOwner[4]);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return true; }
}
bool groupText(const char text[128]) {
    return text[0] && memchr(text,0,128)!=0;
}
int candidateGroupBound(const unsigned int h[5]) {
    __try {
        RootObject* root=resolveObjectByHand(h);
        if (!root || !root->typeIsAnItem()) return -1;
        return static_cast<Item*>(root)->itemGroup?1:0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool looseNonPlayerItem(const unsigned int h[5],Item** out) {
    *out=0;
    __try {
        RootObject* root=resolveObjectByHand(h);
        if (!root || !environment::loadedItemTypeValid((u32)root->getDataType()) || !root->typeIsAnItem() ||
            (root->owner && root->owner->isPlayer)) return false;
        Item* item=static_cast<Item*>(root);
        if (item->itemGroup || !item->isPhysical() || item->isInInventory ||
            item->isEquipped || item->getInventory()) return false;
        *out=item;return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// 0 standalone, 1 current observed group child, 2 player object,
// 3 unobserved group child, -1 unreadable handle.
int interactionGroupSource(const unsigned int h[5],NativeEnvironmentGroupSource* source) {
    __try {
        RootObject* root=resolveObjectByHand(h);
        if (!root || !root->typeIsAnItem()) return -1;
        if (root->owner && root->owner->isPlayer) return 2;
        Item* item=static_cast<Item*>(root);
        if (!item->itemGroup) return 0;
        return readNativeEnvironmentGroupSource(item->itemGroup,source) && source->complete?1:3;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
static bool observedGroupChildPhysical(GameWorld* world,const NativeEnvironmentGroupSource& source,
        const unsigned int childHand[5]);
bool nativeGroupRow(GameWorld* world,const NativeEnvironmentGroupRead& read,i32 x,i32 z,
        EnvironmentNativeRow* row,bool* included) {
    if (!row || !included || !read.source.complete ||
            !groupText(read.source.sourceName) ||
            !groupText(read.source.instanceID) || !groupText(read.source.groupSID) ||
            read.source.identityGeneration!=groundItemIdentityGeneration())
        return observedGroupGuardFailure("capture_group_source",read.source,false);
    if (read.hasChild) {
        static const EnvironmentGroupDescriptor absent={0};
        if ((!read.child.hand[3] && !read.child.hand[4]) ||
            memcmp(&read.child.state.group,&absent,sizeof(absent)) ||
            !environment::valid(read.child.state))
            return observedGroupGuardFailure("capture_group_child_state",read.source,false);
        Guard guard;
        if (excluded.count(Key(read.child.hand)))
            return observedGroupGuardFailure("capture_group_child_excluded",read.source,false);
    }
    int rx,rz;if (!cellAt(world,read.x,read.z,&rx,&rz))
        return observedGroupGuardFailure("capture_group_cell",read.source,false);
    EnvironmentGroupDescriptor descriptor={};
    descriptor.present=1;descriptor.occupied=read.hasChild?1:0;
    strcpy(descriptor.source,read.source.sourceName);
    strcpy(descriptor.instance,read.source.instanceID);
    strcpy(descriptor.sid,read.source.groupSID);
    descriptor.x=read.x;descriptor.y=read.y;descriptor.z=read.z;
    descriptor.rotationW=read.rotationW;descriptor.rotationX=read.rotationX;
    descriptor.rotationY=read.rotationY;descriptor.rotationZ=read.rotationZ;
    descriptor.respawnTime=read.respawnTime;
    descriptor.placement=read.source.placement;
    if (!environment::groupValid(descriptor))
        return observedGroupGuardFailure("capture_group_descriptor",read.source,false);
    *included=rx==x && rz==z;
    if (!*included) return true;
    memset(row,0,sizeof(*row));row->groupSource=read.source;
    if (read.hasChild) {
        if (!observedGroupChildPhysical(world,read.source,read.child.hand)) return false;
        row->object=read.child.state;
        memcpy(row->hand,read.child.hand,sizeof(row->hand));
        if (!anchor(world,read.child.parent,&row->object.parent))
            return observedGroupGuardFailure("capture_group_parent_anchor",read.source,false,read.child.hand,read.child.parent);
        if (!anchor(world,read.child.owner,&row->object.properOwner))
            return observedGroupGuardFailure("capture_group_owner_anchor",read.source,false,read.child.hand,read.child.owner);
        if (!anchor(world,read.child.persistent,&row->object.persistentOwner))
            return observedGroupGuardFailure("capture_group_persistent_anchor",read.source,false,read.child.hand,read.child.persistent);
    } else {
        row->object.id=1;row->object.x=read.x;row->object.y=read.y;row->object.z=read.z;
        row->object.rotationW=read.rotationW;row->object.rotationX=read.rotationX;
        row->object.rotationY=read.rotationY;row->object.rotationZ=read.rotationZ;
        if (!anchor(world,read.insideBuilding,&row->object.parent))
            return observedGroupGuardFailure("capture_group_empty_anchor",read.source,false,0,read.insideBuilding);
    }
    row->object.group=descriptor;
    return environment::valid(row->object) ? true :
        observedGroupGuardFailure("capture_group_row_state",read.source,false);
}
bool currentGroupCensus(GameWorld* world,const EnvironmentGroupCensus& groups) {
    return hooksReady && world && groups.world==world &&
        groups.identityGeneration==groundItemIdentityGeneration() &&
        groups.rows.size()<=ENVIRONMENT_ITEMS_MAX &&
        groups.census.current(environmentOriginRevision()) &&
        InterlockedCompareExchange(&active,0,0)==0;
}
struct GroupSourceLess {
    bool operator()(const NativeEnvironmentGroupSource* a,const NativeEnvironmentGroupSource* b) const {
        int order=strcmp(a->sourceName,b->sourceName);if (order) return order<0;
        order=strcmp(a->instanceID,b->instanceID);if (order) return order<0;
        order=strcmp(a->groupSID,b->groupSID);if (order) return order<0;
        return environment::compareGroupPlacement(a->placement,b->placement)<0;
    }
};
bool appendNativeGroups(GameWorld* world,i32 x,i32 z,
        const EnvironmentGroupCensus& groups,std::vector<EnvironmentNativeRow>& out,
        std::set<Key>& groupChildren,const char** failure) {
    *failure="capture-group-rows";
    if (!currentGroupCensus(world,groups)) {
        *failure="capture-group-fence-before";return false;
    }
    std::set<const NativeEnvironmentGroupSource*,GroupSourceLess> keys;
    for (unsigned int i=0;i<groups.rows.size();++i) {
        const NativeEnvironmentGroupRead& read=groups.rows[i];
        EnvironmentNativeRow row={};bool included=false;
        lastGroupGuardStage=0;
        if (!nativeGroupRow(world,read,x,z,&row,&included)) {
            if (lastGroupGuardStage) *failure=lastGroupGuardStage;
            return false;
        }
        if (!keys.insert(&read.source).second)
            return observedGroupGuardFailure("capture_group_duplicate_source",read.source,false);
        if (read.hasChild && !groupChildren.insert(Key(read.child.hand)).second)
            return observedGroupGuardFailure("capture_group_duplicate_child",read.source,false);
        if (!included) continue;
        if (out.size()>=ENVIRONMENT_ITEMS_MAX) return false;
        out.push_back(row);
    }
    if (!currentGroupCensus(world,groups)) {
        *failure="capture-group-fence-after";return false;
    }
    return true;
}
bool groupRowOrder(const EnvironmentNativeRow& a,const EnvironmentNativeRow& b) {
    return environment::compareGroupKey(a.object.group,b.object.group)<0;
}
bool sameGroupRows(const std::vector<EnvironmentNativeRow>& a,const std::vector<EnvironmentNativeRow>& b) {
    if (a.size()!=b.size()) return false;
    for (unsigned int i=0;i<a.size();++i) {
        if (memcmp(&a[i].object,&b[i].object,sizeof(a[i].object)) ||
            memcmp(a[i].hand,b[i].hand,20) ||
            a[i].groupSource.identityGeneration!=b[i].groupSource.identityGeneration ||
            memcmp(a[i].groupSource.groupHand,b[i].groupSource.groupHand,20) ||
            memcmp(a[i].groupSource.homeHand,b[i].groupSource.homeHand,20) ||
            a[i].groupSource.firstTime!=b[i].groupSource.firstTime) return false;
    }
    return true;
}
bool sameLoadedRows(const std::map<Key,LoadedWorldObserved>& a,
                    const std::map<Key,LoadedWorldObserved>& b) {
    if (a.size()!=b.size()) return false;
    std::map<Key,LoadedWorldObserved>::const_iterator left=a.begin(),right=b.begin();
    for (;left!=a.end();++left,++right)
        if (memcmp(left->first.h,right->first.h,20) ||
            left->second.nativeOnGround!=right->second.nativeOnGround ||
            !environment::same(left->second.object,right->second.object)) return false;
    return true;
}
bool persisted(GameSaveState* s) {
    __try { return s && !s->firstTime && s->dataSource && !s->instanceID.empty(); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return true; }
}
bool factoryItemData(GameData* data) {
    __try { return data && (data->type==ITEM || data->type==WEAPON ||
        data->type==ARMOUR || data->type==CONTAINER || data->type==ITEM_PLACEMENT_GROUP); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool readTicket(void* opaque,Ticket* out) {
    __try {
        RootObjectFactory::CreatelistItem* w=static_cast<RootObjectFactory::CreatelistItem*>(opaque);
        if (!w || !factoryItemData(w->data)) return false;
        if (persisted(w->saveState) || (w->homeBuilding && !nonPlayerBuilding(w->homeBuilding)) ||
            (w->faction && w->faction->isPlayer)) return false;
        out->generation=generation;out->data=w->data;out->save=w->saveState;out->callback=w->callbackObject;
        out->container=w->container;out->home=w->homeBuilding;out->faction=w->faction;
        out->position=w->position;out->rotation=w->rotation;out->age=w->age;out->activeLevel=w->isFromActiveLevelMod;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool sameTicket(const Ticket& a,const Ticket& b) {
    return a.generation==b.generation && a.data==b.data && a.save==b.save && a.callback==b.callback &&
        a.container==b.container && a.home==b.home && a.faction==b.faction &&
        a.activeLevel==b.activeLevel && a.age==b.age &&
        a.position.x==b.position.x && a.position.y==b.position.y && a.position.z==b.position.z &&
        a.rotation.w==b.rotation.w && a.rotation.x==b.rotation.x &&
        a.rotation.y==b.rotation.y && a.rotation.z==b.rotation.z;
}
void remember(RootObject* object,bool replica,const char* origin) {
#ifdef KENSHICOOP_HARNESS
    if (!hooksReady) return;
#endif
    const unsigned int identity=groundItemIdentityGeneration();
    unsigned int h[5]; InvItemEntry metadata;
    if (!object || !readPhysicalItemMetadata(reinterpret_cast<Item*>(object),&metadata,h) || resolveObjectByHand(h)!=object) return;
    bool fresh=false;
    { Guard guard;Key key(h);if (!identity || identity!=groundItemIdentityGeneration() || excluded.count(key)) return;
      const std::map<Key,Birth>::const_iterator prior=births.find(key);
      fresh=prior==births.end() || prior->second.generation!=generation ||
          prior->second.identityGeneration!=identity || prior->second.item!=static_cast<Item*>(object);
      if (fresh && journalRevision==~(u64)0) return;
      Birth b;b.generation=generation;b.identityGeneration=identity;b.replica=replica;
      b.item=static_cast<Item*>(object);
      b.bornRevision=fresh ? journalRevision+1 : prior->second.bornRevision;
      births[key]=b;
      if (fresh) { readiness.clear();++journalRevision; }
    }
    if (fresh) {
        char line[384];_snprintf(line,sizeof(line)-1,
            "[environment-native] BIRTH generation=%u origin=%s hand=%u,%u,%u,%u,%u sid='%s' qty=%u",
            generation,origin,h[0],h[1],h[2],h[3],h[4],metadata.stringID,(unsigned)metadata.quantity);
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
}
typedef void (__fastcall* RawItemLoadFn)(Item*,GameDataContainer*,GameData*);
RawItemLoadFn rawItemLoadOriginal=0;
#ifdef KENSHICOOP_HARNESS
LONG rawItemLoadRows=0,activationRows=0,activationCallbacks=0;
LONG rawSelectedRows=0,activationSelectedRows=0,rawUnavailableRows=0,activationUnavailableRows=0;
// Observe the filename at the native container load boundary. A source name
// alone cannot distinguish a saved zone from the base world.
typedef bool (__fastcall* SourceLoadFn)(GameDataContainer*,const std::string*,
    const std::string*,int,Serialisable*,bool);
SourceLoadFn sourceLoadOriginal=0;
LONG sourceLoadRows=0;
bool sourceLoadTraceInstalled=false;
bool __fastcall sourceLoadHook(GameDataContainer* source,const std::string* filename,
        const std::string* modName,int modIndex,Serialisable* moreData,bool keepDeleted) {
    char file[512]={0},mod[128]={0};
    bool readable=false,truncated=false,selected=false;
    __try {
        if (filename) {
            truncated=filename->size()>=sizeof(file);
            strncpy(file,filename->c_str(),sizeof(file)-1);
            if (modName) strncpy(mod,modName->c_str(),sizeof(mod)-1);
            readable=true;
            selected=strstr(file,"zone.") || strstr(file,"Zone.");
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    const LONG row=selected?InterlockedIncrement(&sourceLoadRows):0;
    const bool result=sourceLoadOriginal(source,filename,modName,modIndex,moreData,keepDeleted);
    if (row && row<=512) {
        char name[256]={0};bool base=false,readonly=false,returnedReadable=false;
        __try {
            if (source) {
                strncpy(name,source->name.c_str(),sizeof(name)-1);
                base=source->isBaseDatafile;readonly=source->readOnly;
                returnedReadable=true;
            }
        } __except(EXCEPTION_EXECUTE_HANDLER) {}
        char line[1280];_snprintf(line,sizeof(line)-1,
            "[environment-native] SOURCE-LOAD observeOnly=1 row=%ld thread=%lu source=%p file='%.511s' mod='%.127s' modIndex=%d keepDeleted=%d result=%d name='%.255s' base=%d readonly=%d inputReadable=%d inputTruncated=%d outputReadable=%d originProof=none admission=unchanged",
            row,(unsigned long)GetCurrentThreadId(),source,file,mod,modIndex,keepDeleted?1:0,
            result?1:0,name,base?1:0,readonly?1:0,readable?1:0,truncated?1:0,returnedReadable?1:0);
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
    return result;
}
INIT_ONCE traceSelectorOnce=INIT_ONCE_STATIC_INIT;
char traceSelector[128]={0};
DWORD traceSelectorLength=0;
bool traceHooksReady=false;
int traceSelectorState=0; // 0: absent (legacy bounds), 1: exact SID, -1: invalid (fail closed).
BOOL CALLBACK initializeTraceSelector(PINIT_ONCE,void*,void**) {
    SetLastError(ERROR_SUCCESS);
    const DWORD n=GetEnvironmentVariableA("KENSHICOOP_ENV_TRACE_SID",traceSelector,sizeof(traceSelector));
    const DWORD error=GetLastError();
    traceSelectorState=!n && error==ERROR_ENVVAR_NOT_FOUND?0:1;
    if ((!n && traceSelectorState) || n>=sizeof(traceSelector) || (!n && error!=ERROR_ENVVAR_NOT_FOUND && error!=ERROR_SUCCESS))
        traceSelectorState=-1;
    if (traceSelectorState==1) traceSelectorLength=n;
    if (traceSelectorState!=1) traceSelector[0]=0;
    char line[384];_snprintf(line,sizeof(line)-1,
        "[environment-native] TRACE-SELECTOR observeOnly=1 state=%s sid='%s' maxBytes=127 exact=1 cap=128 invalidPolicy=skip rawUnavailable=skip activationUnavailable=skip authority=none",
        traceSelectorState==1?"active":traceSelectorState<0?"invalid":"absent",traceSelector);
    line[sizeof(line)-1]=0;coop::logLine(line);
    return TRUE;
}
// Select only the actual template visible on the borrowed item before the original.
// Registration remains a separate diagnostic field, never identity/origin authority.
LONG selectTraceRow(Item* item,LONG legacyRow,LONG* selected,LONG* unavailable) {
    if (!traceSelectorState) return legacyRow<=128?legacyRow:0;
    if (traceSelectorState<0) return 0;
    __try {
        if (!item) { InterlockedIncrement(unavailable);return 0; }
        GameData* data=item->getGameData();
        if (!data || data->stringID.empty() || data->stringID.size()>=sizeof(traceSelector)) {
            InterlockedIncrement(unavailable);return 0;
        }
        if (data->stringID.size()!=traceSelectorLength || strcmp(data->stringID.c_str(),traceSelector)) return 0;
        const LONG row=InterlockedIncrement(selected);
        return row<=128?row:0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(unavailable);return 0; }
}
void traceLimit(const char* kind,LONG callback) {
    char line[384];_snprintf(line,sizeof(line)-1,
        "[environment-native] %s-LIMIT cap=128 selected=%d budget=%s sid='%s' totalCallbacks=%ld until=native-record-reset observeOnly=1",
        kind,traceSelectorState==1?1:0,traceSelectorState==1?"selected-template":"legacy-occurrences",traceSelector,callback);
    line[sizeof(line)-1]=0;coop::logLine(line);
}
unsigned int traceOrigin(const unsigned int h[5]) {
    // Keep the lock guard's unwinding outside the native-read SEH frames.
    Guard guard;return (births.count(Key(h))?1u:0u)|(excluded.count(Key(h))?2u:0u);
}
struct RawItemLoadInput {
    char source[256],state[128];
    int type;
    bool sourcePresent,statePresent,readable,truncated;
};
void readRawItemLoadInput(GameDataContainer* source,GameData* state,RawItemLoadInput* out) {
    memset(out,0,sizeof(*out));out->type=-1;
    out->sourcePresent=source!=0;out->statePresent=state!=0;
    __try {
        if (source) {
            out->truncated=source->name.size()>=sizeof(out->source);
            strncpy(out->source,source->name.c_str(),sizeof(out->source)-1);
        }
        if (state) {
            out->truncated=out->truncated || state->stringID.size()>=sizeof(out->state);
            strncpy(out->state,state->stringID.c_str(),sizeof(out->state)-1);out->type=(int)state->type;
        }
        out->readable=true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
void traceRawItemLoad(const char* phase,LONG ordinal,LONG callback,Item* item,GameDataContainer* source,const RawItemLoadInput& input,void* caller) {
    __try {
        if (!item) return;
        int sourceZoneX=0,sourceZoneY=0;
        const bool zoneLoadSource=currentNativeZoneItemSource(source,&sourceZoneX,&sourceZoneY);
        unsigned int h[5]={0,0,0,0,0},group[5]={0,0,0,0,0};
        const bool registered=readObjectHand(item,h) && resolveObjectByHand(h)==item;
        // itemGroup has no complete public SDK type. Never manufacture a
        // RootObjectBase* from it, even for a diagnostic. GROUP-FACTORY RESULT
        // records carry the genuine native result and its independently read hand.
        const bool groupRegistered=false;
        GameData* data=item->getGameData();
        GroundItemIdentityRow identity;memset(&identity,0,sizeof(identity));
        const bool readable=registered && readGroundItemIdentity(h,&identity);
        const unsigned int provenance=registered?traceOrigin(h):0;
        char frames[256];frames[0]=0;unsigned used=0;
        void* stack[12];const USHORT count=CaptureStackBackTrace(0,12,stack,0);
        const ULONG_PTR base=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
        const IMAGE_DOS_HEADER* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const IMAGE_NT_HEADERS* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(base+dos->e_lfanew);
        for (USHORT i=0;i<count && used+20<sizeof(frames);++i) {
            const ULONG_PTR pc=reinterpret_cast<ULONG_PTR>(stack[i]);
            if (pc<base || pc-base>=nt->OptionalHeader.SizeOfImage) continue;
            const int written=_snprintf(frames+used,sizeof(frames)-used-1,"%s%Ix",used?",":"",pc-base);
            if (written>0) used+=(unsigned)written;
        }
        frames[sizeof(frames)-1]=0;
        const ULONG_PTR pc=reinterpret_cast<ULONG_PTR>(caller);
        char line[2048];_snprintf(line,sizeof(line)-1,
            "[environment-native] RAW-LOAD phase=%s observeOnly=1 generation=%u identityGeneration=%u row=%ld totalCallbacks=%ld selected=%d selectionSnapshot=before-original thread=%lu zoneLoadSource=%d sourceZone=%d,%d populationDepth=%u populationActive=%d savedLoadDepth=%u replicaDepth=%u item=%p sourcePtr=%p group=%p hand=%u,%u,%u,%u,%u registered=%d groupHand=%u,%u,%u,%u,%u groupRegistered=%d groupHandRead=0 groupIdentity=not-observed opaqueGroupDereferenced=0 sid='%.127s' source='%.255s' state='%.127s' stateType=%d inputSourcePresent=%d inputStatePresent=%d inputReadable=%d inputTruncated=%d snapshot=input-before-original envelope=not-supplied ground=%d known=%d excluded=%d identity=%d savedInput=%d identityTruncated=%d parent=%u,%u,%u,%u,%u caller=%Ix nativeFrames=%s",
            phase,generation,groundItemIdentityGeneration(),ordinal,callback,traceSelectorState==1?1:0,(unsigned long)GetCurrentThreadId(),zoneLoadSource?1:0,sourceZoneX,sourceZoneY,populationDepth,populationActive()?1:0,savedLoadDepth,replicaDepth,item,source,item->itemGroup,
            h[0],h[1],h[2],h[3],h[4],registered?1:0,group[0],group[1],group[2],group[3],group[4],groupRegistered?1:0,
            data?data->stringID.c_str():"",input.source,input.state,input.type,input.sourcePresent?1:0,input.statePresent?1:0,
            input.readable?1:0,input.truncated?1:0,physicalItemIsOnGround(item)?1:0,(provenance&1)?1:0,(provenance&2)?1:0,
            readable?1:0,identity.savedInput?1:0,identity.identityTruncated?1:0,
            identity.insideBuilding[0],identity.insideBuilding[1],identity.insideBuilding[2],identity.insideBuilding[3],identity.insideBuilding[4],
            pc>=base && pc-base<nt->OptionalHeader.SizeOfImage?pc-base:0,frames);
        line[sizeof(line)-1]=0;coop::logLine(line);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
#endif
void __fastcall rawItemLoadHook(Item* item,GameDataContainer* source,GameData* state) {
#ifdef KENSHICOOP_HARNESS
    const LONG callback=InterlockedIncrement(&rawItemLoadRows);
    const LONG ordinal=selectTraceRow(item,callback,&rawSelectedRows,&rawUnavailableRows);
    void* caller=_ReturnAddress();
    RawItemLoadInput input;
    if (ordinal) {
        // itemGroup can be absent here (direct items or later native binding).
        // Snapshot consumed native input before the original, never infer an envelope.
        readRawItemLoadInput(source,state,&input);
        traceRawItemLoad("INPUT",ordinal,callback,item,source,input,caller);
    }
#endif
    const unsigned int token=beginRawLoadedGroundItemInput(item,source,state);
    revokeNativeZoneLoadedItemBeforeReload(item);
    rawItemLoadOriginal(item,source,state);
    finishRawLoadedGroundItemInput(item,token);
    // Every completed raw load must update provenance, including callbacks
    // beyond the bounded diagnostic selector and loads outside a zone scope.
    observeNativeZoneLoadedItem(item,source,state);
#ifdef KENSHICOOP_HARNESS
    if (ordinal) traceRawItemLoad("RESULT",ordinal,callback,item,source,input,caller);
    if (ordinal==128) traceLimit("RAW-LOAD",callback);
#endif
}
#ifdef KENSHICOOP_HARNESS
void traceActivation(const char* phase,const char* mode,LONG ordinal,LONG callback,Item* item,const Ogre::Vector3* p,bool physical,int deferred) {
    __try {
        unsigned int h[5]={0,0,0,0,0};
        const bool registered=item && readObjectHand(item,h) && resolveObjectByHand(h)==item;
        GroundItemIdentityRow identity;memset(&identity,0,sizeof(identity));
        const bool readable=registered && readGroundItemIdentity(h,&identity);
        const unsigned int provenance=registered?traceOrigin(h):0;
        const Ogre::Vector3 actual=p?*p:item->getPosition();
        char line[1536];_snprintf(line,sizeof(line)-1,
            "[environment-native] ACTIVATE phase=%s mode=%s observeOnly=1 generation=%u identityGeneration=%u row=%ld totalCallbacks=%ld selected=%d selectionSnapshot=before-original item=%p hand=%u,%u,%u,%u,%u registered=%d group=%p physical=%d ground=%d populationDepth=%u populationActive=%d savedLoadDepth=%u replicaDepth=%u deferred=%d known=%d excluded=%d identity=%d savedInput=%d firstTime=%d sid='%s' parent=%u,%u,%u,%u,%u pos=%.9g,%.9g,%.9g",
            phase,mode,generation,groundItemIdentityGeneration(),ordinal,callback,traceSelectorState==1?1:0,item,h[0],h[1],h[2],h[3],h[4],registered?1:0,item?item->itemGroup:0,
            physical?1:0,item && physicalItemIsOnGround(item)?1:0,populationDepth,populationActive()?1:0,savedLoadDepth,replicaDepth,
            deferred,(provenance&1)?1:0,(provenance&2)?1:0,readable?1:0,identity.savedInput?1:0,identity.firstTime?1:0,identity.item.stringID,
            identity.insideBuilding[0],identity.insideBuilding[1],identity.insideBuilding[2],identity.insideBuilding[3],identity.insideBuilding[4],
            actual.x,actual.y,actual.z);
        line[sizeof(line)-1]=0;coop::logLine(line);
        if (traceSelectorState==1) {
            // Exact-template, bounded evidence only. Missing envelopes, raw
            // inputs or owner links never certify a dynamic world-item birth.
            NativeLoadedWorldItemSource source={};u64 sourceToken=0;
            const bool sourceObserved=registered && readNativeZoneLoadedItemSource(item,&source,&sourceToken);
            char sourceLine[2560];_snprintf(sourceLine,sizeof(sourceLine)-1,
                "[environment-native] ACTIVATE-PROVENANCE phase=%s mode=%s observeOnly=1 authority=none ack=0 row=%ld cap=128 budget=selected-template item=%p hand=%u,%u,%u,%u,%u sid='%.127s' identity=%d identityTruncated=%d savedInput=%d firstTimeKnown=%d savedSource='%.255s' savedInstance='%.255s' rawLoadedInput=%d rawFault=%d rawTruncated=%d rawOverflow=%d rawStateType=%d rawSource='%.255s' rawState='%.255s' nativeSourceObserved=%d nativeSource='%.127s' nativeState='%.127s' nativeSourceZone=%d,%d nativeSourceGeneration=%u nativeSourceToken=%I64u properOwner=%u,%u,%u,%u,%u inventoryOwner=%u,%u,%u,%u,%u originProof=not-granted admission=unchanged",
                phase,mode,ordinal,item,h[0],h[1],h[2],h[3],h[4],traceSelector,
                readable?1:0,identity.identityTruncated?1:0,identity.savedInput?1:0,readable && identity.savedInput?1:0,
                identity.sourceName,identity.instanceID,identity.rawLoadedInput?1:0,identity.rawInputFault?1:0,
                identity.rawInputTruncated?1:0,identity.rawInputOverflow?1:0,readable?identity.rawStateType:-1,
                identity.rawSourceName,identity.rawStateID,sourceObserved?1:0,source.sourceName,source.stateUid,
                source.zoneX,source.zoneZ,source.identityGeneration,sourceToken,
                identity.properOwner[0],identity.properOwner[1],identity.properOwner[2],identity.properOwner[3],identity.properOwner[4],
                identity.inventoryOwner[0],identity.inventoryOwner[1],identity.inventoryOwner[2],identity.inventoryOwner[3],identity.inventoryOwner[4]);
            sourceLine[sizeof(sourceLine)-1]=0;coop::logLine(sourceLine);
        }
        if (!strcmp(phase,"INPUT")) {
            // The existing selector/cap bounds this observation. Keep the
            // consumed activation log unchanged; caller evidence grants no origin.
            char frames[576]={0};unsigned used=0;void* stack[32];
            const USHORT count=CaptureStackBackTrace(0,32,stack,0);
            const ULONG_PTR base=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
            const IMAGE_DOS_HEADER* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            const IMAGE_NT_HEADERS* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(base+dos->e_lfanew);
            if (dos->e_magic!=IMAGE_DOS_SIGNATURE || nt->Signature!=IMAGE_NT_SIGNATURE) return;
            for (USHORT i=0;i<count && used+20<sizeof(frames);++i) {
                const ULONG_PTR pc=reinterpret_cast<ULONG_PTR>(stack[i]);
                if (pc<base || pc-base>=nt->OptionalHeader.SizeOfImage) continue;
                const int written=_snprintf(frames+used,sizeof(frames)-used-1,"%s%Ix",used?",":"",pc-base);
                if (written>0) used+=(unsigned)written;
            }
            frames[sizeof(frames)-1]=0;
            char callers[1024];_snprintf(callers,sizeof(callers)-1,
                "[environment-native] ACTIVATE-CALLERS observeOnly=1 row=%ld mode=%s hand=%u,%u,%u,%u,%u sid='%.127s' thread=%lu bookkeeping=%d frames='%s' originProof=none admission=unchanged",
                ordinal,mode,h[0],h[1],h[2],h[3],h[4],identity.item.stringID,
                (unsigned long)GetCurrentThreadId(),g_inventoryBookkeepingThread?1:0,frames);
            callers[sizeof(callers)-1]=0;coop::logLine(callers);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
// Separate process-lifetime diagnostic budget; world reset and the optional
// exact-SID selector never reset, select or spend these identity observations.
struct UnclassifiedActivationSeen { Key key;unsigned int environmentGeneration,identityGeneration; };
UnclassifiedActivationSeen unclassifiedActivationSeen[16];
LONG unclassifiedActivationRows=0;
LONG claimUnclassifiedActivation(Item* item,const unsigned int h[5],unsigned int origin,unsigned int identity) {
    Guard guard;
    const LONG count=InterlockedCompareExchange(&unclassifiedActivationRows,0,0);
    const Key key(h);
    if (!hooksReady || !origin || origin!=generation || count>=16 ||
        births.count(key) || excluded.count(key) || delayedItems.count(item)) return 0;
    for (LONG i=0;i<count;++i) {
        const UnclassifiedActivationSeen& seen=unclassifiedActivationSeen[i];
        if (seen.environmentGeneration==origin && seen.identityGeneration==identity &&
            !memcmp(seen.key.h,h,sizeof(seen.key.h))) return 0;
    }
    UnclassifiedActivationSeen& seen=unclassifiedActivationSeen[count];
    seen.key=key;seen.environmentGeneration=origin;seen.identityGeneration=identity;
    return InterlockedIncrement(&unclassifiedActivationRows);
}
void observeUnclassifiedActivationCallers(const char* mode,Item* item,bool physical) {
    if (!hooksReady || !lockReady || !item || nativeGenerationActive() || savedLoadDepth || replicaDepth ||
        InterlockedCompareExchange(&unclassifiedActivationRows,0,0)>=16) return;
    __try {
        const unsigned int origin=environmentInventoryOriginGeneration();
        const unsigned int identityGeneration=groundItemIdentityGeneration();
        unsigned int h[5]={0,0,0,0,0};
        if (!origin || !identityGeneration || !readObjectHand(item,h) ||
            !inventoryOriginKey(h) ||
            resolveObjectByHand(h)!=item || item->itemGroup) return;
        GroundItemIdentityRow identity;memset(&identity,0,sizeof(identity));
        if (!readGroundItemIdentity(h,&identity) || identity.identityTruncated ||
            identity.rawInputFault || identity.rawInputTruncated || identity.rawInputOverflow ||
            identity.savedInput || identity.rawLoadedInput || identity.item.itemType!=h[0] ||
            memcmp(identity.hand,h,sizeof(h)) || item->itemGroup ||
            resolveObjectByHand(h)!=item || identityGeneration!=groundItemIdentityGeneration()) return;
        // Snapshot unwind return PCs before the native activation, never infer
        // an inventory boundary or grant origin from a recognized caller.
        void* stack[32];const USHORT count=CaptureStackBackTrace(0,32,stack,0);
        const ULONG_PTR base=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
        if (!base) return;
        const IMAGE_DOS_HEADER* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic!=IMAGE_DOS_SIGNATURE) return;
        const IMAGE_NT_HEADERS* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(base+dos->e_lfanew);
        if (nt->Signature!=IMAGE_NT_SIGNATURE || !nt->OptionalHeader.SizeOfImage) return;
        char frames[576]={0};unsigned used=0;unsigned nativeFrames=0;
        for (USHORT i=0;i<count && used+20<sizeof(frames);++i) {
            const ULONG_PTR pc=reinterpret_cast<ULONG_PTR>(stack[i]);
            if (pc<base || pc-base>=nt->OptionalHeader.SizeOfImage) continue;
            const int written=_snprintf(frames+used,sizeof(frames)-used-1,"%s%Ix",used?",":"",pc-base);
            if (written<=0 || (unsigned)written>=sizeof(frames)-used-1) return;
            used+=(unsigned)written;++nativeFrames;
        }
        if (!nativeFrames || identityGeneration!=groundItemIdentityGeneration()) return;
        const LONG row=claimUnclassifiedActivation(item,h,origin,identityGeneration);
        if (!row) return;
        char line[1536];_snprintf(line,sizeof(line)-1,
            "[environment-native] UNCLASSIFIED-ACTIVATE-CALLERS phase=INPUT observeOnly=1 authority=none ack=0 row=%ld cap=16 budget=process-identities mode=%s item=%p hand=%u,%u,%u,%u,%u generation=%u identityGeneration=%u thread=%lu bookkeeping=%d physical=%d registered=1 group=NULL savedInput=0 firstTime=%d rawLoadedInput=%d known=0 excluded=0 deferred=0 populationDepth=%u populationActive=0 savedLoadDepth=%u replicaDepth=%u sid='%.127s' frames='%s' nativeFrames=%u maxFrames=32 framesKind=main-image-relative-unwind-return-pcs originProof=none admission=unchanged",
            row,mode,item,h[0],h[1],h[2],h[3],h[4],origin,identityGeneration,
            (unsigned long)GetCurrentThreadId(),g_inventoryBookkeepingThread?1:0,physical?1:0,
            identity.firstTime?1:0,identity.rawLoadedInput?1:0,populationDepth,savedLoadDepth,replicaDepth,
            identity.item.stringID,frames,nativeFrames);
        line[sizeof(line)-1]=0;coop::logLine(line);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
#endif
typedef RootObjectBase* (__fastcall* FactoryCreateFn)(RootObjectFactory*,GameData*,Ogre::Vector3,
    bool,Faction*,Ogre::Quaternion,FactoryCallbackInterface*,RootObjectContainer*,
    GameSaveState*,bool,Building*,float);
FactoryCreateFn factoryCreateOriginal=0;
RootObjectBase* __fastcall factoryCreateHook(RootObjectFactory* factory,GameData* data,
        Ogre::Vector3 position,bool activeLevel,Faction* faction,Ogre::Quaternion rotation,
        FactoryCallbackInterface* callback,RootObjectContainer* container,
        GameSaveState* save,bool invisible,Building* home,float age) {
    if (!hooksReady)
        return factoryCreateOriginal(factory,data,position,activeLevel,faction,rotation,callback,container,save,invisible,home,age);
    bool generated=nativeGenerationActive();
    FactoryInvocation invocation;
    invocation.previous=factoryInvocation;invocation.pending=false;
    Ticket& input=invocation.ticket;
    input.generation=generation;input.data=data;input.save=save;input.callback=callback;
    input.container=container;input.home=home;input.faction=faction;
    input.position=position;input.rotation=rotation;input.age=age;input.activeLevel=activeLevel;
    // Native create resolves a missing explicit template from state->baseData
    // before initializing the stack payload; preserve that same typed identity.
    __try { if (!input.data && save) input.data=save->baseData; }
    __except(EXCEPTION_EXECUTE_HANDLER) { generated=false; }
    invocation.pending=generated && !savedLoadDepth && !replicaDepth && factoryItemData(input.data);
    factoryInvocation=&invocation;InterlockedIncrement(&active);
    RootObjectBase* result=0;
    __try {
        result=factoryCreateOriginal(factory,data,position,activeLevel,faction,rotation,callback,container,save,invisible,home,age);
    } __finally {
        factoryInvocation=invocation.previous;InterlockedDecrement(&active);
    }
    return result;
}
typedef void (__fastcall* PopulateFn)(RootObjectFactory*,Building*);
PopulateFn populateOriginal=0;
void __fastcall populateHook(RootObjectFactory* factory,Building* building) {
    if (!hooksReady) { populateOriginal(factory,building);return; }
    if (populationDepth<64) populationScopes[populationDepth]=nonPlayerBuilding(building)?generation:0;
    ++populationDepth;InterlockedIncrement(&active);
    __try { populateOriginal(factory,building); }
    __finally { --populationDepth;InterlockedDecrement(&active); }
}
typedef TownBase::DelayedSpawnMsg* (__fastcall* DelayedItemFn)(TownBase::DelayedSpawnMsg*,Item*,const Ogre::Vector3*);
DelayedItemFn delayedItemOriginal=0;
TownBase::DelayedSpawnMsg* __fastcall delayedItemHook(TownBase::DelayedSpawnMsg* self,Item* item,const Ogre::Vector3* p) {
    TownBase::DelayedSpawnMsg* result=delayedItemOriginal(self,item,p);
    // This native overload carries an already-created Item, not a nest template.
    // Only inherit a positive native generation source; arbitrary delayed items stay unknown.
    if (hooksReady && result==self && nativeGenerationActive() && !savedLoadDepth && !replicaDepth) {
        DeferredItem token;token.generation=generation;token.data=item->getGameData();token.position=*p;
        { Guard guard;if (token.generation==generation) { delayedItems[item]=token;readiness.clear();++journalRevision; } }
        remember(item,false,"population-delayed-item");
    }
    return result;
}
typedef void (__fastcall* ActivateFn)(Item*,bool,const Ogre::Vector3*,const Ogre::Quaternion*,bool,YesNoMaybe,bool);
ActivateFn activateOriginal=0;
int finishActivationOrigin(Item* item) {
    if (!hooksReady) return -1;
    int deferred=0;GameData* data=item->getGameData();
    { Guard guard;std::map<Item*,DeferredItem>::iterator it=delayedItems.find(item);
      if (it!=delayedItems.end()) { deferred=it->second.generation==generation && it->second.data==data;delayedItems.erase(it);++journalRevision; } }
    if ((nativeGenerationActive() || deferred) && !replicaDepth && !savedLoadDepth)
        remember(item,false,deferred?"population-delayed-activate":populationDepth?"population-activate":"procedural-generation-activate");
    return deferred;
}
void __fastcall activateHook(Item* item,bool physical,const Ogre::Vector3* p,const Ogre::Quaternion* q,bool fixed,YesNoMaybe bare,bool dynamic) {
#ifdef KENSHICOOP_HARNESS
    observeUnclassifiedActivationCallers("position",item,physical);
    const LONG traceCallback=InterlockedIncrement(&activationCallbacks);
    const LONG physicalRow=physical?InterlockedIncrement(&activationRows):0;
    // An exact SID includes both native modes; legacy row zero still skips nonphysical calls.
    const LONG traceRow=selectTraceRow(item,physicalRow,&activationSelectedRows,&activationUnavailableRows);
    if (traceRow) traceActivation("INPUT","position",traceRow,traceCallback,item,p,physical,-1);
#endif
    activateOriginal(item,physical,p,q,fixed,bare,dynamic);
    const int deferred=finishActivationOrigin(item);
#ifdef KENSHICOOP_HARNESS
    if (traceRow) traceActivation("RESULT","position",traceRow,traceCallback,item,p,physical,deferred);
    if (traceRow==128) traceLimit("ACTIVATE",traceCallback);
#endif
}
typedef void (__fastcall* BareActivateFn)(Item*,bool,YesNoMaybe);
BareActivateFn bareActivateOriginal=0;
void __fastcall bareActivateHook(Item* item,bool physical,YesNoMaybe bare) {
#ifdef KENSHICOOP_HARNESS
    observeUnclassifiedActivationCallers("bare",item,physical);
    const LONG traceCallback=InterlockedIncrement(&activationCallbacks);
    const LONG physicalRow=physical?InterlockedIncrement(&activationRows):0;
    const LONG traceRow=selectTraceRow(item,physicalRow,&activationSelectedRows,&activationUnavailableRows);
    if (traceRow) traceActivation("INPUT","bare",traceRow,traceCallback,item,0,physical,-1);
#endif
    // Native group activation uses this overload, not the positional overload.
    bareActivateOriginal(item,physical,bare);
    const int deferred=finishActivationOrigin(item);
#ifdef KENSHICOOP_HARNESS
    if (traceRow) traceActivation("RESULT","bare",traceRow,traceCallback,item,0,physical,deferred);
    if (traceRow==128) traceLimit("ACTIVATE",traceCallback);
#endif
}
bool pickupPending(Item* item) {
    unsigned int h[5];
    if (!hooksReady || !item || !readObjectHand(item,h) || resolveObjectByHand(h)!=item) return false;
    if (environmentItemInteraction(h)>=0) return false;
    static DWORD last=0;DWORD now=GetTickCount();
    if (now-last>=1000) {
        last=now;char line[192];_snprintf(line,sizeof(line)-1,
            "[environment-native] PICKUP-BLOCK hand=%u,%u,%u,%u,%u before=permission",
            h[0],h[1],h[2],h[3],h[4]);line[sizeof(line)-1]=0;coop::logLine(line);
    }
    return true;
}
typedef void (__fastcall* UiPickupFn)(PlayerInterface*,Item*);
typedef bool (__fastcall* LootPermissionFn)(Character*,RootObject*,Item*);
typedef bool (__fastcall* AiLootableFn)(AI*,const hand*,const Ogre::Vector3*);
typedef bool (__fastcall* AiGroundPermissionFn)(AI*,Item*);
UiPickupFn uiPickupOriginal=0;
LootPermissionFn lootPermissionOriginal=0;
AiLootableFn aiLootableOriginal=0;
AiGroundPermissionFn aiGroundPermissionOriginal=0;
void __fastcall uiPickupHook(PlayerInterface* player,Item* item) {
    // SDK UI command boundary: veto before a pickup order can detach the object.
    if (!pickupPending(item)) uiPickupOriginal(player,item);
}
bool __fastcall lootPermissionHook(Character* who,RootObject* victim,Item* item) {
    return !pickupPending(item) && lootPermissionOriginal(who,victim,item);
}
bool __fastcall aiLootableHook(AI* ai,const hand* subject,const Ogre::Vector3* p) {
    if (!hooksReady) return aiLootableOriginal(ai,subject,p);
    unsigned int h[5]={ (unsigned int)subject->type,subject->container,subject->containerSerial,subject->index,subject->serial };
    if (environmentItemInteraction(h)<0) return false;
    return aiLootableOriginal(ai,subject,p);
}
bool __fastcall aiGroundPermissionHook(AI* ai,Item* item) {
    return !pickupPending(item) && aiGroundPermissionOriginal(ai,item);
}
bool hook(intptr_t address,void* replacement,void** original) {
    return *original || (address && KenshiLib::AddHook(address,replacement,original)==KenshiLib::SUCCESS && *original);
}
bool installRawItemLoadTraceHook() {
    const intptr_t rawLoad=KenshiLib::GetRealAddress(&Item::_NV__loadFromSerialise);
    const bool tracing=hook(rawLoad,(void*)&rawItemLoadHook,(void**)&rawItemLoadOriginal);
#ifdef KENSHICOOP_HARNESS
    const intptr_t sourceLoad=KenshiLib::GetRealAddress(&GameDataContainer::load);
    sourceLoadTraceInstalled=hook(sourceLoad,(void*)&sourceLoadHook,(void**)&sourceLoadOriginal);
#endif
    const bool zoneSource=installNativeZoneItemSourceTrace();
#ifdef KENSHICOOP_HARNESS
    char line[192];_snprintf(line,sizeof(line)-1,
        "[environment-native] RAW-LOAD-HOOK installed=%d liveRva=%Ix sourceLoadInstalled=%d zoneLoadInstalled=%d observeOnly=1 cap=128 sourceCap=512",
        tracing?1:0,rawLoad?rawLoad-reinterpret_cast<intptr_t>(GetModuleHandleW(0)):0,
        sourceLoadTraceInstalled?1:0,zoneSource?1:0);
    line[sizeof(line)-1]=0;coop::logLine(line);
#endif
    return tracing && zoneSource;
}
void copyHand(const hand& h,unsigned int out[5]) {
    out[0]=(unsigned int)h.type;out[1]=h.container;out[2]=h.containerSerial;out[3]=h.index;out[4]=h.serial;
}
bool nativeNullLink(const unsigned int h[5]) {
    if (!(h[0]|h[1]|h[2]|h[3]|h[4])) return true;
    if (h[0]!=(unsigned int)NULL_ITEM) return false;
    // Native setNull() may retain payload; typed TOWN/NEST zero indices are real links.
    hand empty(h[3],h[4],(itemType)h[0],h[1],h[2]);
    return empty.isNull();
}
bool anchor(GameWorld* world,const unsigned int h[5],EnvironmentAnchor* out) {
    memset(out,0,sizeof(*out));
    if (nativeNullLink(h)) return true;
    // Town hands may have index/serial zero. hand::isNull/getTown and the
    // public TownList must be consulted before treating such a link as absent.
    if (h[0]==(unsigned int)TOWN) {
        if (!world || !::shou || !::shou->townList) return false;
        hand native(h[3],h[4],(itemType)h[0],h[1],h[2]);
        TownBase* base=native.getTown();
        if (!base || base->getDataType()!=TOWN || !base->isValid() || base->isDead() ||
            world->getIsInKillList(base) || (base->owner && base->owner->isPlayer)) return false;
        unsigned int actual[5];copyHand(base->getHandle(),actual);
        Faction* faction=base->getFaction();
        if (memcmp(actual,h,sizeof(actual)) || (faction && faction->isPlayer)) return false;
        Town* town=base->isTown();
        if (!town || town!=base) return false;
        GameData* data=town->getGameData();
        const std::string& uid=town->instanceID.uid;
        if (!data || data->stringID.empty() || uid.empty() ||
            data->stringID.size()>=sizeof(out->sid) || uid.size()>=sizeof(out->instance) ||
            memchr(data->stringID.data(),0,data->stringID.size()) ||
            memchr(uid.data(),0,uid.size())) return false;
        const lektor<RootObject*>& towns=::shou->townList->getAllTowns();
        if (towns.size()>4096 || towns.size()>towns.capacity() ||
            (towns.size() && !towns.valid())) return false;
        unsigned matches=0;
        for (unsigned i=0;i<towns.size();++i) {
            RootObject* candidate=towns[i];
            TownBase* candidateBase=candidate && candidate->getDataType()==TOWN ?
                static_cast<TownBase*>(candidate):0;
            Town* candidateTown=candidateBase ? candidateBase->isTown():0;
            if (candidateTown && candidateTown==candidateBase &&
                candidateTown->instanceID.uid==uid) {
                if (candidate!=town) return false;
                ++matches;
            }
        }
        if (matches!=1) return false;
        out->present=1;out->type=(u32)TOWN;
        memcpy(out->sid,data->stringID.data(),data->stringID.size());
        memcpy(out->instance,uid.data(),uid.size());
        const Ogre::Vector3 p=town->getPosition();out->x=p.x;out->y=p.y;out->z=p.z;
        return environment::anchorValid(*out);
    }
    RootObject* root=resolveObjectByHand(h);if (!root) return false;
    if (h[0]==(unsigned int)CHARACTER) {
        EnvironmentAnchor native={};
        if (!world || !encodeActor || (root->owner && root->owner->isPlayer) ||
            !readEnvironmentActorIdentity(world,h,&native) || native.present!=1 ||
            native.type!=(u32)CHARACTER || !native.sid[0] || !native.instance[0] ||
            !memchr(native.sid,0,sizeof(native.sid)) ||
            !memchr(native.instance,0,sizeof(native.instance))) return false;
        native.actorOwner=0;memset(native.actorKey,0,sizeof(native.actorKey));
        native.x=native.y=native.z=0;
        if (!encodeActor(h,&native.actorOwner,native.actorKey) ||
            !environment::anchorValid(native)) return false;
        *out=native;return true;
    }
    // Only positively bound actors or native stable building descriptors are
    // cross-client identities. Unsupported owners never become unowned.
    if (h[0]!=(unsigned int)BUILDING || !nonPlayerBuilding(static_cast<Building*>(root))) return false;
    GameData* gd=root->getGameData();
    InstanceID* id=root->getInstanceID();
    if (!gd || gd->stringID.empty() || gd->stringID.size()>=sizeof(out->sid) || (id && id->uid.size()>=sizeof(out->instance))) return false;
    out->present=1;out->type=h[0];strcpy(out->sid,gd->stringID.c_str());
    if (id) strcpy(out->instance,id->uid.c_str());
    Ogre::Vector3 p=root->getPosition();out->x=p.x;out->y=p.y;out->z=p.z;
    return environment::anchorValid(*out);
}
#ifdef KENSHICOOP_HARNESS
#ifdef KENSHICOOP_NET_DIAG
bool nativeNestRestoreRequested() {
    const DWORD lastError=GetLastError();
    char value[4]={};
    const bool enabled=GetEnvironmentVariableA("KENSHICOOP_ENV_NEST_RESTORE_SAVED_Y",
        value,sizeof(value))==1 && value[0]=='1';
    SetLastError(lastError);return enabled;
}
bool nativeNestPoseTraceEnabled() {
    static int enabled=-1;
    if (enabled<0) {
        const DWORD lastError=GetLastError();
        char value[4]={};
        enabled=GetEnvironmentVariableA("KENSHICOOP_ENV_NEST_RESOLVE_TRACE",
            value,sizeof(value))==1 && value[0]=='1'?1:0;
        SetLastError(lastError);
    }
    return enabled==1 || nativeNestRestoreRequested();
}
bool captureNativeNestPoseBefore(TownBase* root,Ogre::Vector3* stored,Ogre::Vector3* cached) {
    __try { *stored=root->pos;*cached=root->positionCacher.pos;return true; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Compare storage and the virtual accessor without moving the root or invoking
// the accessor again. These observations cannot authorize identity or READY.
void traceNativeNestPose(GameWorld* world,TownBase* root,const unsigned h[5],
        const EnvironmentAnchor& anchor,const Ogre::Vector3& before,
        const Ogre::Vector3& cacheBefore) {
    static GameWorld* observedWorld=0;
    static unsigned observedGeneration=0,count=0,seen[64][5]={};
    const unsigned identityGeneration=groundItemIdentityGeneration();
    if (world!=observedWorld || identityGeneration!=observedGeneration) {
        observedWorld=world;observedGeneration=identityGeneration;count=0;
    }
    for (unsigned i=0;i<count;++i) if (!memcmp(seen[i],h,sizeof(seen[i]))) return;
    if (count>=64) return;
    memcpy(seen[count++],h,sizeof(seen[0]));
    const DWORD lastError=GetLastError();
    const Ogre::Vector3 after=root->pos,cacheAfter=root->positionCacher.pos;
    const Ogre::Quaternion rotation=root->rot;
    unsigned inside[5]={0};copyHand(root->isInsideBuilding,inside);
    const void* const* table=*reinterpret_cast<const void* const* const*>(root);
    const ULONG_PTR image=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
    const ULONG_PTR getter=reinterpret_cast<ULONG_PTR>(table[0x40/sizeof(void*)]);
    char line[2048];_snprintf(line,sizeof(line)-1,
        "[environment-native] NEST-POSE observeOnly=1 sample=%u generation=%u world=%p root=%p "
        "phase=anchor_readback hand=%u,%u,%u,%u,%u sid='%s' uid='%s' "
        "storedBefore=%.9g,%.9g,%.9g cacheBefore=%.9g,%.9g,%.9g virtualPos=%.9g,%.9g,%.9g "
        "storedAfter=%.9g,%.9g,%.9g cacheAfter=%.9g,%.9g,%.9g "
        "rotation=%.9g,%.9g,%.9g,%.9g floor=%d inside=%u,%u,%u,%u,%u "
        "container=%p population=%p batcher=%p zoneCoverage=%u populatedZones=%u buildings=%u "
        "getterRva=%Ix storedChanged=%u cacheChanged=%u graphComplete=0 authority=none",
        count,identityGeneration,world,root,h[0],h[1],h[2],h[3],h[4],anchor.sid,anchor.instance,
        before.x,before.y,before.z,cacheBefore.x,cacheBefore.y,cacheBefore.z,
        anchor.x,anchor.y,anchor.z,after.x,after.y,after.z,cacheAfter.x,cacheAfter.y,cacheAfter.z,
        rotation.x,rotation.y,rotation.z,rotation.w,root->floorNum,
        inside[0],inside[1],inside[2],inside[3],inside[4],root->container,root->population,
        root->nestBatcher,(unsigned)root->myZoneCoverage.size(),(unsigned)root->populatedZones.size(),
        (unsigned)root->buildingsManager.buildingEntities.size(),getter-image,
        before==after?0u:1u,cacheBefore==cacheAfter?0u:1u);
    line[sizeof(line)-1]=0;coop::logLine(line);SetLastError(lastError);
}
void traceNativeNestPoseGuarded(GameWorld* world,TownBase* root,const unsigned h[5],
        const EnvironmentAnchor& anchor,const Ogre::Vector3& before,
        const Ogre::Vector3& cacheBefore) {
    const DWORD lastError=GetLastError();
    __try { traceNativeNestPose(world,root,h,anchor,before,cacheBefore); }
    __except(EXCEPTION_EXECUTE_HANDLER) {}
    SetLastError(lastError);
}
// Observe the natural factory/setup/restore/register sequence. Work-item data
// is copied before process(), which may consume its borrowed save inputs.
struct NestFactoryTraceFrame {
    NestFactoryTraceFrame* previous;LONG sequence;char input[1536];
    NativeSavedNestRestoreInput saved;
    GameWorld* originWorld;
    const char* restoreReason;
    bool savedRestore,setupConsumed;
};
struct NestConstructionFrame {
    NestConstructionFrame* previous;
    NestFactoryTraceFrame* factory;
    TownBase* root;
    bool baseConsumed;
};
__declspec(thread) NestConstructionFrame* nestConstructionFrame=0;
__declspec(thread) NestFactoryTraceFrame* nestFactoryTraceFrame=0;
LONG nestFactoryTraceSequence=0,nestLifecycleTraceRows=0;
// A setup-scoped witness for the ORIGINAL utility call. Backends only fill this
// stack record; formatting happens after setup has returned, never between the
// height result and TownBase's native sentinel branch.
struct NestHeightTrace {
    NestHeightTrace* previous;
    TownBase* root;
    unsigned calls,xBits,zBits,resultBits,mxcsrBefore,mxcsrAfter;
    unsigned lookupCalls,mapCalls,mapResultBits,mapXBits,mapZBits;
    int lookupX,lookupZ,mapX,mapZ,loadCount;
    void* inputMap;void* manager;void* map;void* collision;void* heightmap;
    unsigned gridX,gridZ,boundsBits[4];
    unsigned char mapStates[4];
    bool mapReadable;
    void* renderer;void* stream;void* landscape;void* rendererCaches[4];
    int cacheSize,cacheBox[6],cacheX,cacheZ,buildCounter,patchesToBuild;
    unsigned rendererScaleBits[5];
    bool rendererReadable,needsBuilding;
    unsigned rendererCalls,rendererInputBits[3],rendererPointBits[3],rendererBoundsBits[6],rendererExtent;
    unsigned rendererHit,rendererLevel;
    bool rendererResultReadable;
    void* rendererTileRoot;
    bool restoreAdmitted,restoreApplied,localAdapterCall;
    unsigned selectedYBits,savedYBits;
    const char* restoreReason;
};
__declspec(thread) NestHeightTrace* nestHeightTrace=0;
ULONG_PTR nestTraceImage=0;
typedef float (__fastcall* NestHeightFn)(float,float,ZoneMap*);
typedef ZoneMap* (__fastcall* NestMapLookupFn)(void*,int,int);
typedef float (__fastcall* NestMapHeightFn)(ZoneMap*,float,float);
NestHeightFn nestHeightOriginal=0;
NestMapLookupFn nestMapLookupOriginal=0;
NestMapHeightFn nestMapHeightOriginal=0;
typedef float (__fastcall* NestSetupHeightFn)(float,float);
NestSetupHeightFn nestSetupHeightOriginal=0;
volatile LONG nestRestoreEnabled=0;
void* nestRestoreRelay=0; // Process lifetime; never free executable in-flight code.
// Terrain::Hit is a 28-byte aggregate returned through RDX (RCX=this,
// R8=position). This mirrors only the pinned imported getHeight ABI.
struct NestRendererHit {
    unsigned char hit,level,padding[2];float point[3],normal[3];
};
typedef char NestRendererHitSize[(sizeof(NestRendererHit)==28)?1:-1];
typedef NestRendererHit* (__fastcall* NestRendererHeightFn)(const void*,NestRendererHit*,const Ogre::Vector3*);
NestRendererHeightFn nestRendererHeightOriginal=0;
unsigned nestFloatBits(float value) {
    unsigned bits;memcpy(&bits,&value,sizeof(bits));return bits;
}
void captureNestTerrainMap(NestHeightTrace* trace,ZoneMap* map) {
    // Exact-image passive field reads, NOT isLoadedMT(), which can consume
    // state-reader messages. No streaming request or additional height sample.
    __try {
        if (!map) return;
        const unsigned char* p=reinterpret_cast<const unsigned char*>(map);
        memcpy(&trace->mapX,p+0x18,4);memcpy(&trace->mapZ,p+0x1c,4);
        memcpy(trace->mapStates,p+0xb0,4);memcpy(&trace->loadCount,p+0x120,4);
        memcpy(&trace->collision,p+0xb8,sizeof(void*));
        if (trace->collision) {
            p=static_cast<const unsigned char*>(trace->collision);
            memcpy(&trace->heightmap,p,sizeof(void*));
            memcpy(&trace->gridX,p+8,4);memcpy(&trace->gridZ,p+0xc,4);
            memcpy(trace->boundsBits,p+0x38,sizeof(trace->boundsBits));
        }
        trace->mapReadable=true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
void captureNestTerrainRenderer(NestHeightTrace* trace) {
    __try {
        memcpy(&trace->renderer,reinterpret_cast<const void*>(nestTraceImage+0x21322c8),sizeof(void*));
        if (!trace->renderer) return;
        const unsigned char* p=static_cast<const unsigned char*>(trace->renderer);
        memcpy(&trace->stream,p+0x1b8,sizeof(void*));memcpy(&trace->landscape,p+0x1c0,sizeof(void*));
        memcpy(trace->rendererBoundsBits,p+0x190,sizeof(trace->rendererBoundsBits));
        memcpy(&trace->rendererExtent,p+0x1a8,4);
        if (trace->landscape)
            memcpy(&trace->rendererTileRoot,static_cast<const unsigned char*>(trace->landscape)+0x100,sizeof(void*));
        memcpy(trace->rendererScaleBits,p+0x1c8,sizeof(trace->rendererScaleBits));
        memcpy(&trace->buildCounter,p+0x1dc,4);trace->needsBuilding=p[0x1e0]!=0;
        memcpy(&trace->patchesToBuild,p+0x1e4,4);memcpy(&trace->cacheSize,p+0x258,4);
        memcpy(trace->cacheBox,p+0x25c,sizeof(trace->cacheBox));
        memcpy(&trace->cacheX,p+0x274,4);memcpy(&trace->cacheZ,p+0x278,4);
        memcpy(trace->rendererCaches,p+0x280,sizeof(trace->rendererCaches));
        trace->rendererReadable=true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
ZoneMap* __fastcall nestMapLookupHook(void* manager,int x,int z) {
    ZoneMap* result=nestMapLookupOriginal(manager,x,z);
    if (nestHeightTrace && nestHeightTrace->calls &&
            reinterpret_cast<ULONG_PTR>(_ReturnAddress())==nestTraceImage+0x9b24a0) {
        ++nestHeightTrace->lookupCalls;nestHeightTrace->manager=manager;
        nestHeightTrace->lookupX=x;nestHeightTrace->lookupZ=z;nestHeightTrace->map=result;
    }
    return result;
}
float __fastcall nestMapHeightHook(ZoneMap* map,float x,float z) {
    NestHeightTrace* trace=nestHeightTrace;
    const bool observed=trace && trace->calls &&
        reinterpret_cast<ULONG_PTR>(_ReturnAddress())==nestTraceImage+0x9b24bc;
    const DWORD entryError=GetLastError();
    if (observed) {
        ++trace->mapCalls;trace->map=map;
        trace->mapXBits=nestFloatBits(x);trace->mapZBits=nestFloatBits(z);
        captureNestTerrainMap(trace,map);
    }
    SetLastError(entryError);
    const float result=nestMapHeightOriginal(map,x,z);
    if (observed) trace->mapResultBits=nestFloatBits(result);
    return result;
}
float __fastcall nestHeightHook(float x,float z,ZoneMap* map) {
    NestHeightTrace* trace=nestHeightTrace;
    if (!trace || reinterpret_cast<ULONG_PTR>(_ReturnAddress())!=nestTraceImage+0x92b4e0)
        return nestHeightOriginal(x,z,map);
    const DWORD entryError=GetLastError();
    ++trace->calls;trace->xBits=nestFloatBits(x);trace->zBits=nestFloatBits(z);
    trace->inputMap=map;trace->mxcsrBefore=_mm_getcsr();
    captureNestTerrainRenderer(trace);
    SetLastError(entryError);
    const float result=nestHeightOriginal(x,z,map);
    trace->mxcsrAfter=_mm_getcsr();trace->resultBits=nestFloatBits(result);
    trace->selectedYBits=trace->resultBits;
    return result;
}
// Only TownBase::setup's pinned CALL reaches this adapter. Utility and all
// other callers retain their original results. Never move an initialized root.
float __fastcall nestSetupHeightAdapter(float x,float z) {
    NestHeightTrace* trace=nestHeightTrace;
    const DWORD entryError=GetLastError();
    const bool observed=trace && trace->root && !trace->localAdapterCall;
    bool restore=observed && trace->restoreAdmitted && trace->calls==0 &&
        InterlockedCompareExchange(&nestRestoreEnabled,0,0)!=0 && nativeNestRestoreRequested();
    if (observed) {
        ++trace->calls;trace->xBits=nestFloatBits(x);trace->zBits=nestFloatBits(z);
        trace->mxcsrBefore=_mm_getcsr();trace->localAdapterCall=true;
        captureNestTerrainRenderer(trace);
        // Source agreement was proved before entering setup, not by this X/Z.
        const NestConstructionFrame* construction=nestConstructionFrame;
        const NativeSavedNestRestoreInput* saved=construction && construction->factory?
            &construction->factory->saved:0;
        restore=restore && saved && trace->xBits==nestFloatBits(saved->position[0]) &&
            trace->zBits==nestFloatBits(saved->position[2]);
    }
    SetLastError(entryError);
    const float result=nestSetupHeightOriginal(x,z); // Exactly one ORIGINAL sample.
    const DWORD resultError=GetLastError();
    if (observed) {
        trace->localAdapterCall=false;trace->mxcsrAfter=_mm_getcsr();
        trace->resultBits=nestFloatBits(result);trace->selectedYBits=trace->resultBits;
        trace->restoreApplied=restore;
        if (restore) {
            trace->selectedYBits=trace->savedYBits;
            float savedY;memcpy(&savedY,&trace->savedYBits,sizeof(savedY));
            SetLastError(resultError);return savedY;
        }
    }
    SetLastError(resultError);return result;
}
NestRendererHit* __fastcall nestRendererHeightHook(const void* renderer,NestRendererHit* output,
        const Ogre::Vector3* position) {
    NestHeightTrace* trace=nestHeightTrace;
    const bool observed=trace && trace->calls &&
        reinterpret_cast<ULONG_PTR>(_ReturnAddress())==nestTraceImage+0x9b24ed;
    const DWORD entryError=GetLastError();
    if (observed) {
        ++trace->rendererCalls;
        __try { memcpy(trace->rendererInputBits,position,sizeof(trace->rendererInputBits)); }
        __except(EXCEPTION_EXECUTE_HANDLER) {}
    }
    SetLastError(entryError);
    NestRendererHit* result=nestRendererHeightOriginal(renderer,output,position);
    const DWORD resultError=GetLastError();
    if (observed && result==output) {
        __try {
            trace->rendererHit=output->hit;trace->rendererLevel=output->level;
            memcpy(trace->rendererPointBits,output->point,sizeof(trace->rendererPointBits));
            trace->rendererResultReadable=true;
        } __except(EXCEPTION_EXECUTE_HANDLER) {}
    }
    SetLastError(resultError);return result;
}
void logNestHeightTrace(const NestHeightTrace& trace) {
    const DWORD lastError=GetLastError();
    const unsigned mxcsr=_mm_getcsr();
    const NestFactoryTraceFrame* factory=nestFactoryTraceFrame;
    char line[3072];_snprintf(line,sizeof(line)-1,
        "[environment-native] NEST-TERRAIN observeOnly=1 root=%p factorySequence=%ld generation=%u "
        "calls=%u xBits=%08x zBits=%08x inputMap=%p resultBits=%08x "
        "setupBranch=%s backend=%s mxcsrBefore=%08x mxcsrAfter=%08x "
        "lookupCalls=%u manager=%p lookup=%d,%d mapCalls=%u map=%p "
        "mapInputBits=%08x,%08x mapResultBits=%08x mapReadable=%u mapCoords=%d,%d "
        "mapStates=%u,%u,%u,%u loadCount=%d collision=%p heightmap=%p grid=%u,%u "
        "boundsBits=%08x,%08x,%08x,%08x rendererReadable=%u renderer=%p stream=%p landscape=%p "
        "rendererScaleBits=%08x,%08x,%08x,%08x,%08x buildCounter=%d needsBuilding=%u patchesToBuild=%d "
        "cacheSize=%d cacheBox=%d,%d,%d,%d,%d,%d cachePos=%d,%d caches=%p,%p,%p,%p "
        "graphComplete=0 authority=none",
        trace.root,factory?factory->sequence:0,groundItemIdentityGeneration(),
        trace.calls,trace.xBits,trace.zBits,trace.inputMap,trace.resultBits,
        !trace.calls?"unobserved":trace.selectedYBits==0xc2c60000u?"keep_input_y":"store_result_y",
        !trace.calls?"unobserved":trace.mapCalls && trace.mapResultBits!=0xc2c60000u?"zone_heightmap":"renderer_fallback",
        trace.mxcsrBefore,trace.mxcsrAfter,trace.lookupCalls,trace.manager,trace.lookupX,trace.lookupZ,
        trace.mapCalls,trace.map,trace.mapXBits,trace.mapZBits,trace.mapResultBits,
        trace.mapReadable?1u:0u,trace.mapX,trace.mapZ,trace.mapStates[0],trace.mapStates[1],
        trace.mapStates[2],trace.mapStates[3],trace.loadCount,trace.collision,trace.heightmap,
        trace.gridX,trace.gridZ,trace.boundsBits[0],trace.boundsBits[1],trace.boundsBits[2],trace.boundsBits[3],
        trace.rendererReadable?1u:0u,trace.renderer,trace.stream,trace.landscape,
        trace.rendererScaleBits[0],trace.rendererScaleBits[1],trace.rendererScaleBits[2],
        trace.rendererScaleBits[3],trace.rendererScaleBits[4],trace.buildCounter,
        trace.needsBuilding?1u:0u,trace.patchesToBuild,trace.cacheSize,
        trace.cacheBox[0],trace.cacheBox[1],trace.cacheBox[2],trace.cacheBox[3],trace.cacheBox[4],
        trace.cacheBox[5],trace.cacheX,trace.cacheZ,trace.rendererCaches[0],trace.rendererCaches[1],
        trace.rendererCaches[2],trace.rendererCaches[3]);
    line[sizeof(line)-1]=0;coop::logLine(line);
    _snprintf(line,sizeof(line)-1,
        "[environment-native] NEST-TERRAIN-RENDERER observeOnly=1 root=%p factorySequence=%ld generation=%u "
        "calls=%u resultReadable=%u inputBits=%08x,%08x,%08x hit=%u level=%u pointBits=%08x,%08x,%08x "
        "boundsBits=%08x,%08x,%08x,%08x,%08x,%08x extent=%u tileRoot=%p "
        "cacheEnabled=%u graphComplete=0 authority=none",
        trace.root,factory?factory->sequence:0,groundItemIdentityGeneration(),trace.rendererCalls,
        trace.rendererResultReadable?1u:0u,trace.rendererInputBits[0],trace.rendererInputBits[1],
        trace.rendererInputBits[2],trace.rendererHit,trace.rendererLevel,trace.rendererPointBits[0],
        trace.rendererPointBits[1],trace.rendererPointBits[2],trace.rendererBoundsBits[0],
        trace.rendererBoundsBits[1],trace.rendererBoundsBits[2],trace.rendererBoundsBits[3],
        trace.rendererBoundsBits[4],trace.rendererBoundsBits[5],trace.rendererExtent,
        trace.rendererTileRoot,trace.cacheSize>0?1u:0u);
    line[sizeof(line)-1]=0;coop::logLine(line);
    const NestFactoryTraceFrame* restoreFactory=nestFactoryTraceFrame;
    const NativeSavedNestRestoreInput* saved=restoreFactory && restoreFactory->savedRestore?
        &restoreFactory->saved:0;
    _snprintf(line,sizeof(line)-1,
        "[environment-native] NEST-SAVED-RESTORE root=%p factorySequence=%ld generation=%u "
        "admitted=%u applied=%u reason=%s originalCalls=%u originalResultBits=%08x "
        "selectedYBits=%08x savedYBits=%08x source=%p collection=%p instance=%p state=%p "
        "collectionSID='%.127s' instanceID='%.127s' recipeSID='%.127s' stateSID='%.127s' "
        "positionWrite=native_setup_only graphRecreated=0 readyPolicy=unchanged",
        trace.root,restoreFactory?restoreFactory->sequence:0,groundItemIdentityGeneration(),
        trace.restoreAdmitted?1u:0u,trace.restoreApplied?1u:0u,
        trace.restoreReason?trace.restoreReason:"not_certified",trace.calls,trace.resultBits,
        trace.selectedYBits,trace.savedYBits,saved?saved->source:0,saved?saved->collection:0,
        saved?saved->instance:0,saved?saved->state:0,saved?saved->collectionSID:"",
        saved?saved->instanceID:"",saved?saved->recipeSID:"",saved?saved->stateSID:"");
    line[sizeof(line)-1]=0;coop::logLine(line);
    _mm_setcsr(mxcsr);SetLastError(lastError);
}
typedef RootObjectBase* (__fastcall* NestFactoryProcessFn)(RootObjectFactory*,RootObjectFactory::CreatelistItem*);
typedef void (__fastcall* NestSetupFn)(TownBase*,GameData*,Ogre::Vector3,hand);
typedef void (__fastcall* NestLoadStateFn)(TownBase*,GameData*);
typedef void (__fastcall* NestAddFn)(TownList*,RootObject*);
typedef void (__fastcall* NestDestroyFn)(TownList*,TownBase*);
NestSetupFn nestSetupOriginal=0;
NestSetupFn nestDerivedSetupOriginal=0;
enum { NEST_DERIVED_SETUP_BYTES=724 };
const u64 NEST_DERIVED_SETUP_ORIGINAL_HASH=0x349f251ffe477baaULL;
u64 nestDerivedSetupPatchedHash=0;
volatile LONG nestDerivedSetupIntegrityReady=0;
NestLoadStateFn nestLoadStateOriginal=0;
NestAddFn nestAddOriginal=0;
NestDestroyFn nestDestroyOriginal=0;
bool nestFactoryTraceCandidate(RootObjectFactory::CreatelistItem* work) {
    const DWORD lastError=GetLastError();bool candidate=false;
    __try { candidate=work && work->data && work->data->type==TOWN; }
    __except(EXCEPTION_EXECUTE_HANDLER) {}
    SetLastError(lastError);return candidate;
}
void captureNestFactoryTraceInput(RootObjectFactory::CreatelistItem* work,char* out,unsigned size) {
    const DWORD lastError=GetLastError();
    strcpy(out,"inputComplete=0 input=capture_failed");
    __try {
        GameSaveState* save=work->saveState;
        GameData::ObjectInstance* instance=save?save->instance:0;
        const int written=_snprintf(out,size-1,
            "inputComplete=1 work=%p source=%p save=%p firstTime=%d instance=%p "
            "inputSid='%.127s' savedKey='%.127s' refID='%.127s' stateCount=%u instanceStateCount=%u "
            "workPos=%.9g,%.9g,%.9g savedPos=%.9g,%.9g,%.9g instancePos=%.9g,%.9g,%.9g "
            "workRot=%.9g,%.9g,%.9g,%.9g container=%p home=%p activeLevel=%u "
            "populationDepth=%u savedLoadDepth=%u replicaDepth=%u",
            work,save?save->dataSource:0,save,save?(save->firstTime?1:0):-1,instance,
            work->data->stringID.c_str(),save?save->instanceID.c_str():"",
            instance?instance->refID.c_str():"",save?(unsigned)save->states.size():0,
            instance?(unsigned)instance->stateIDs.size():0,
            work->position.x,work->position.y,work->position.z,
            save?save->pos.x:0,save?save->pos.y:0,save?save->pos.z:0,
            instance?instance->pos.x:0,instance?instance->pos.y:0,instance?instance->pos.z:0,
            work->rotation.x,work->rotation.y,work->rotation.z,work->rotation.w,
            work->container,work->homeBuilding,work->isFromActiveLevelMod?1u:0u,
            populationDepth,savedLoadDepth,replicaDepth);
        out[size-1]=0;
        if (written<0 || (unsigned)written>=size-1)
            strcpy(out,"inputComplete=0 input=truncated");
    } __except(EXCEPTION_EXECUTE_HANDLER) { strcpy(out,"inputComplete=0 input=capture_failed"); }
    SetLastError(lastError);
}
void traceNativeNestLifecycle(const char* phase,RootObjectBase* object,
        const Ogre::Vector3* supplied=0,const hand* suppliedHand=0) {
    const DWORD lastError=GetLastError();
    __try {
        const ULONG_PTR image=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
        // Exact-image NEST vtable: do not call virtual methods on a partially
        // initialized object or classify another TownBase implementation.
        if (!object || *reinterpret_cast<const ULONG_PTR*>(object)!=image+0x17347b8) {
            SetLastError(lastError);return;
        }
        const LONG row=InterlockedIncrement(&nestLifecycleTraceRows);
        if (row>1024) {
            if (row==1025) coop::logLine("[environment-native] NEST-LIFECYCLE-TRUNCATED cap=1024 budget=process observeOnly=1 graphComplete=0 authority=none");
            SetLastError(lastError);return;
        }
        TownBase* root=static_cast<TownBase*>(object);
        unsigned h[5],inputHand[5]={};copyHand(root->handle,h);
        if (suppliedHand) copyHand(*suppliedHand,inputHand);
        // At setup entry, raw position has not yet been initialized.
        const bool stored=supplied==0;
        const Ogre::Vector3& p=stored?root->pos:*supplied;
        NestFactoryTraceFrame* frame=nestFactoryTraceFrame;
        char line[3072];_snprintf(line,sizeof(line)-1,
            "[environment-native] NEST-LIFECYCLE observeOnly=1 row=%ld cap=1024 thread=%lu "
            "phase=%s factorySequence=%ld generation=%u journalWorld=%p root=%p type=%u sid='%.127s' "
            "hand=%u,%u,%u,%u,%u suppliedHand=%u,%u,%u,%u,%u "
            "storedValid=%u pos=%.9g,%.9g,%.9g population=%p batcher=%p biome=%p "
            "coverage=%u populatedZones=%u buildings=%u %s freshSelection=%u graphComplete=0 authority=none",
            row,(unsigned long)GetCurrentThreadId(),phase,frame?frame->sequence:0,
            groundItemIdentityGeneration(),capturedWorld,root,(unsigned)NEST,
            root->data?root->data->stringID.c_str():"",h[0],h[1],h[2],h[3],h[4],
            inputHand[0],inputHand[1],inputHand[2],inputHand[3],inputHand[4],
            stored?1u:0u,p.x,p.y,p.z,root->population,root->nestBatcher,root->biome,
            (unsigned)root->myZoneCoverage.size(),(unsigned)root->populatedZones.size(),
            (unsigned)root->buildingsManager.buildingEntities.size(),
            frame?frame->input:"inputComplete=0 input=no_factory_frame",
            nativeFreshNestSelectionSequence());
        line[sizeof(line)-1]=0;coop::logLine(line);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    SetLastError(lastError);
}
bool nestOriginText(const char* source,char* out,size_t capacity) {
    if (!source) return false;
    const char* end=static_cast<const char*>(memchr(source,0,capacity));
    if (!end || end==source) return false;
    memcpy(out,source,end-source+1);return true;
}
// Native reads happen outside recordsLock. Neither metadata nor an anchor can
// establish an origin: this only verifies the incarnation of a source witness.
bool nestOriginLive(GameWorld* world,RootObject* object,GameData* recipe,
        unsigned expected,unsigned h[5]) {
    if (!lockReady || !nativeNestOriginRetirementReady || !expected || expected!=groundItemIdentityGeneration() ||
        !world || world!=::ou || world->gameResetting || !object || !recipe ||
        !::shou || !::shou->townList) return false;
    const ULONG_PTR image=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
    if (*reinterpret_cast<const ULONG_PTR*>(object)!=image+0x17347b8) return false;
    TownBase* root=static_cast<TownBase*>(object);
    copyHand(root->getHandle(),h);
    hand local(h[3],h[4],(itemType)h[0],h[1],h[2]);
    if (h[0]!=(unsigned)NEST || local.getTown()!=root || root->getDataType()!=NEST ||
        !root->isNest() || root->isTown() || !root->isValid() || root->isDead() ||
        world->getIsInKillList(root) || root->getGameData()!=recipe ||
        (root->owner && root->owner->isPlayer) ||
        (root->getFaction() && root->getFaction()->isPlayer) ||
        recipe->stringID.empty() || recipe->stringID.size()>=48 ||
        memchr(recipe->stringID.data(),0,recipe->stringID.size()) ||
        (recipe->type!=TOWN && recipe->type!=NEST) ||
        recipe->getSourceContainer()!=&world->gamedata ||
        world->gamedata.getData(recipe->stringID)!=recipe) return false;
    TownList* list=::shou->townList;
    const lektor<RootObject*>& rows=list->nests;
    const unsigned count=rows.size(),capacity=rows.capacity();
    const lektor<RootObject*>::const_iterator entries=rows.begin();
    if (count>65536 || count>capacity || (count && !rows.valid())) return false;
    unsigned matches=0;
    for (unsigned i=0;i<count;++i) {
        RootObject* candidate=rows[i];
        if (!candidate) return false;
        unsigned key[5];copyHand(candidate->getHandle(),key);
        if (candidate==object || !memcmp(key,h,sizeof(key))) {
            if (candidate!=object || memcmp(key,h,sizeof(key))) return false;
            ++matches;
        }
    }
    return matches==1 && ::shou->townList==list && rows.size()==count &&
        rows.capacity()==capacity && rows.begin()==entries && world==::ou &&
        !world->gameResetting && expected==groundItemIdentityGeneration();
}
bool observeNestOrigin(GameWorld* world,const environment::NativeNestOrigin& input) {
    environment::NativeNestOrigin recorded,prior;
    bool fresh=false,accepted=false;
    try {
        { Guard guard;
          // A late producer must never reset a newer world's retained ledger.
          if (!input.generation || input.generation!=groundItemIdentityGeneration() ||
              world!=::ou || !world || world->gameResetting) return false;
          if (nativeNestOriginWorld!=world || nativeNestOriginGeneration!=input.generation) {
              nativeNestOrigins.reset(input.generation);
              nativeNestOriginWorld=world;nativeNestOriginGeneration=input.generation;
          }
          fresh=!nativeNestOrigins.read(input.generation,input.hand,input.object,input.recipe,&prior);
          accepted=nativeNestOrigins.observe(input,&recorded);
        }
        if (accepted && fresh) {
            char line[1536];_snprintf(line,sizeof(line)-1,
                "[environment-native] NEST-ORIGIN originKind=%u originToken=%I64u occurrence=%I64u generation=%u hand=%u,%u,%u,%u,%u inputHand=%u,%u,%u,%u,%u recipeSID='%.47s' source='%.127s' sourceKey='%.127s' instance='%.127s' state='%.127s' graphAuthority=none readyAuthority=none",
                (unsigned)recorded.kind,recorded.token,recorded.occurrence,recorded.generation,
                recorded.hand[0],recorded.hand[1],recorded.hand[2],recorded.hand[3],recorded.hand[4],
                recorded.inputHand[0],recorded.inputHand[1],recorded.inputHand[2],recorded.inputHand[3],recorded.inputHand[4],
                recorded.recipeSid,recorded.source,recorded.sourceKey,recorded.instance,recorded.state);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
    } catch (...) { return false; }
    return accepted;
}
void recordSavedNestOriginGuarded(RootObjectFactory::CreatelistItem* work,RootObjectBase* result,
        const NestFactoryTraceFrame& frame) {
    __try {
        NativeSavedNestRestoreInput current={};const char* reason=0;
        if (frame.savedRestore && frame.setupConsumed && frame.sequence>0 &&
            frame.saved.identityGeneration==groundItemIdentityGeneration() &&
            captureNativeSavedNestRestoreInput(work,&current,&reason) &&
            !memcmp(&current,&frame.saved,sizeof(current))) {
            environment::NativeNestOrigin origin;
            GameData* recipe=static_cast<GameData*>(current.recipe);
            RootObject* root=static_cast<RootObject*>(result);
            if (nestOriginLive(frame.originWorld,root,recipe,current.identityGeneration,origin.hand) &&
                nestOriginText(recipe->stringID.c_str(),origin.recipeSid,sizeof(origin.recipeSid)) &&
                nestOriginText(static_cast<GameDataContainer*>(current.source)->name.c_str(),origin.source,sizeof(origin.source)) &&
                nestOriginText(current.collectionSID,origin.sourceKey,sizeof(origin.sourceKey)) &&
                nestOriginText(current.instanceID,origin.instance,sizeof(origin.instance)) &&
                nestOriginText(current.stateSID,origin.state,sizeof(origin.state))) {
                origin.kind=environment::NATIVE_NEST_SAVED;origin.occurrence=(u64)frame.sequence;
                origin.generation=current.identityGeneration;origin.object=root;origin.recipe=recipe;
                memcpy(origin.inputHand,current.savedHand,sizeof(origin.inputHand));
                observeNestOrigin(frame.originWorld,origin);
            }
        }
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {}
}
void recordSavedNestOrigin(RootObjectFactory::CreatelistItem* work,RootObjectBase* result,
        const NestFactoryTraceFrame& frame) {
    const DWORD error=GetLastError();const unsigned csr=_mm_getcsr();
    try { recordSavedNestOriginGuarded(work,result,frame); } catch (...) {}
    _mm_setcsr(csr);SetLastError(error);
}
__declspec(noinline) RootObjectBase* traceNestFactoryProcess(RootObjectFactory* factory,
        RootObjectFactory::CreatelistItem* work,NestFactoryProcessFn original) {
    NestFactoryTraceFrame frame={};
    frame.previous=nestFactoryTraceFrame;
    frame.originWorld=::ou;
    frame.sequence=InterlockedIncrement(&nestFactoryTraceSequence);
    frame.restoreReason="disabled";
    if (nativeNestRestoreRequested())
        frame.savedRestore=captureNativeSavedNestRestoreInput(work,&frame.saved,&frame.restoreReason);
    if (nestFactoryTraceCandidate(work))
        captureNestFactoryTraceInput(work,frame.input,sizeof(frame.input));
    else strcpy(frame.input,"inputComplete=0 input=not_town_factory");
    nestFactoryTraceFrame=&frame;
    RootObjectBase* result=0;
    __try {
        result=original(factory,work);
        recordSavedNestOrigin(work,result,frame);
        traceNativeNestLifecycle("factory_return",result);
    } __finally { nestFactoryTraceFrame=frame.previous; }
    return result;
}
// A separate ordinary function-entry hook proves factory -> Nest -> base
// setup, without reading an opaque stack frame or borrowing an outer scope.
void __fastcall nestDerivedSetupHook(TownBase* root,GameData* data,Ogre::Vector3 position,hand h) {
    NestConstructionFrame construction={};
    construction.previous=nestConstructionFrame;construction.root=root;
    NestFactoryTraceFrame* factory=nestFactoryTraceFrame;
    if (factory && factory->savedRestore && !factory->setupConsumed &&
        reinterpret_cast<ULONG_PTR>(_ReturnAddress())==nestTraceImage+0x580f59 &&
        factory->saved.recipe==data &&
        !memcmp(&position,factory->saved.position,sizeof(float)*3)) {
        unsigned words[5];copyHand(h,words);
        if (!memcmp(words,factory->saved.savedHand,sizeof(words))) {
            factory->setupConsumed=true;construction.factory=factory;
        }
    }
    nestConstructionFrame=&construction;
    __try { nestDerivedSetupOriginal(root,data,position,h); }
    __finally { nestConstructionFrame=construction.previous; }
}
const char* admitSavedNestSetup(TownBase* root,GameData* data,
        const Ogre::Vector3& position,const hand& h,const void* caller) {
    NestConstructionFrame* construction=nestConstructionFrame;
    if (!construction || construction->root!=root || !construction->factory)
        return nestFactoryTraceFrame && !nestFactoryTraceFrame->savedRestore &&
            nestFactoryTraceFrame->restoreReason?nestFactoryTraceFrame->restoreReason:
            "no_original_saved_construction";
    if (construction->baseConsumed) return "repeated_base_setup";
    construction->baseConsumed=true;
    const NativeSavedNestRestoreInput& saved=construction->factory->saved;
    if (caller!=reinterpret_cast<const void*>(nestTraceImage+0x92d38d) ||
        construction->factory!=nestFactoryTraceFrame || saved.recipe!=data ||
        saved.identityGeneration!=groundItemIdentityGeneration() ||
        saved.thread!=GetCurrentThreadId()) return "construction_context_mismatch";
    if (memcmp(&position,saved.position,sizeof(float)*3)) return "setup_source_pose_mismatch";
    unsigned words[5];copyHand(h,words);
    if (memcmp(words,saved.savedHand,sizeof(words))) return "setup_source_hand_mismatch";
    // The native accessor reprojects Y<=1 later; that contract is out of scope.
    if (!_finite(position.x) || !_finite(position.y) || !_finite(position.z) ||
        position.y<=1.0f) return "unsupported_source_height";
    __try {
        if (*reinterpret_cast<const ULONG_PTR*>(root)!=nestTraceImage+0x17347b8 ||
            root->population || root->nestBatcher || root->myZoneCoverage.size()!=0 ||
            root->populatedZones.size()!=0 || root->buildingsManager.buildingEntities.size()!=0 ||
            (root->owner && root->owner->isPlayer) ||
            (root->container && root->container!=saved.receiver))
            return "root_not_unpublished_standard_nest";
    } __except(EXCEPTION_EXECUTE_HANDLER) { return "root_prepublication_read_fault"; }
    return 0;
}
void __fastcall nestSetupHook(TownBase* root,GameData* data,Ogre::Vector3 position,hand h) {
    // Shadow EVERY base invocation, including towns/rejected/nested calls.
    NestHeightTrace trace={};trace.root=root;trace.previous=nestHeightTrace;
    const bool standardNest=*reinterpret_cast<const ULONG_PTR*>(root)==nestTraceImage+0x17347b8;
    trace.restoreReason="not_standard_nest";
    if (standardNest) {
        trace.restoreReason=admitSavedNestSetup(root,data,position,h,_ReturnAddress());
        trace.restoreAdmitted=trace.restoreReason==0;
        if (trace.restoreAdmitted) {
            trace.restoreReason="saved_collection_occurrence";trace.savedYBits=nestFloatBits(position.y);
        }
        traceNativeNestLifecycle("base_setup_enter",root,&position,&h);
    }
    nestHeightTrace=&trace;
    __try { nestSetupOriginal(root,data,position,h); }
    __finally { nestHeightTrace=trace.previous; }
    if (standardNest) {
        traceNativeNestLifecycle("base_setup_return",root);
        logNestHeightTrace(trace);
    }
}
void __fastcall nestLoadStateHook(TownBase* root,GameData* state) {
    traceNativeNestLifecycle("load_state_enter",root);
    nestLoadStateOriginal(root,state);
    traceNativeNestLifecycle("load_state_return",root);
}
void __fastcall nestAddHook(TownList* list,RootObject* root) {
    traceNativeNestLifecycle("register_enter",root);
    nestAddOriginal(list,root);
    traceNativeNestLifecycle("register_return",root);
}
void retireNestOrigin(TownBase* root) {
    unsigned h[5]={};GameData* recipe=0;
    const unsigned expected=groundItemIdentityGeneration();
    if (!lockReady || !root) return;
    try {
        copyHand(root->getHandle(),h);recipe=root->getGameData();
        Guard guard;
        if (expected && expected==groundItemIdentityGeneration() &&
            nativeNestOriginWorld==::ou && nativeNestOriginGeneration==expected)
            nativeNestOrigins.retire(expected,h,root,recipe);
    } catch (...) {}
}
void __fastcall nestDestroyHook(TownList* list,TownBase* root) {
    traceNativeNestLifecycle("destroy_enter",root);
    const DWORD error=GetLastError();const unsigned csr=_mm_getcsr();
    __try { retireNestOrigin(root); } __except(EXCEPTION_EXECUTE_HANDLER) {}
    _mm_setcsr(csr);SetLastError(error);
    nestDestroyOriginal(list,root); // The pointer must not be read after this call.
}
bool pinnedNestTraceBody(intptr_t* address,unsigned rva,unsigned bytes,u64 expected,intptr_t module=0) {
    __try {
        const intptr_t image=module?module:reinterpret_cast<intptr_t>(GetModuleHandleW(0));
        const intptr_t entry=*address;
        const IMAGE_DOS_HEADER* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
        const IMAGE_NT_HEADERS* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(image+dos->e_lfanew);
        const unsigned imageBytes=nt->OptionalHeader.SizeOfImage;
        intptr_t resolved=entry;
        // SDK bindings may expose an image-local E9 thunk. Only follow those
        // BEFORE the expected body; never bypass a detour on the pinned body.
        for (unsigned i=0;i<8 && resolved!=image+rva;++i) {
            if (resolved<image || (u64)(resolved-image)+5>imageBytes) break;
            const unsigned char* code=reinterpret_cast<const unsigned char*>(resolved);
            if (*code!=0xe9) break;
            int displacement=0;memcpy(&displacement,code+1,sizeof(displacement));
            resolved+=5+displacement;
        }
        u64 hash=0;
        if (resolved==image+rva && (u64)rva+bytes<=imageBytes) {
            const unsigned char* code=reinterpret_cast<const unsigned char*>(resolved);
            hash=14695981039346656037ULL;
            for (unsigned i=0;i<bytes;++i) { hash^=code[i];hash*=1099511628211ULL; }
        }
        const bool matches=hash==expected;
        char line[320];_snprintf(line,sizeof(line)-1,
            "[environment-native] NEST-LIFECYCLE-PIN image=%p entryRva=%Ix bodyRva=%Ix expectedRva=%x bytes=%u hash=%I64x expectedHash=%I64x matches=%u observeOnly=1 authority=none",
            reinterpret_cast<const void*>(image),entry-image,resolved-image,rva,bytes,hash,expected,matches?1u:0u);
        line[sizeof(line)-1]=0;coop::logLine(line);
        if (matches) *address=resolved;
        return matches;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Only our installed E9, optionally through MinHook's absolute relay, is
// admitted. A foreign hook is not an alternative implementation of this ABI.
bool ownedNestDerivedSetupJump(const unsigned char* code) {
    if (code[0]!=0xe9) return false;
    int displacement=0;memcpy(&displacement,code+1,sizeof(displacement));
    const unsigned char* target=code+5+displacement;
    const void* replacement=reinterpret_cast<const void*>(&nestDerivedSetupHook);
    if (target==replacement) return true;
    const unsigned char relay[]={0xff,0x25,0,0,0,0};
    if (memcmp(target,relay,sizeof(relay))) return false;
    const void* destination=0;memcpy(&destination,target+sizeof(relay),sizeof(destination));
    return destination==replacement;
}
void recordNestDerivedSetupIntegrity(const unsigned char* original) {
    bool supported=false;
    __try {
        u64 before=14695981039346656037ULL,expected=before,actual=before;
        for (unsigned i=0;i<NEST_DERIVED_SETUP_BYTES;++i) {
            before^=original[i];before*=1099511628211ULL;
        }
        const unsigned char* code=reinterpret_cast<const unsigned char*>(nestTraceImage+0x92d300);
        if (before==NEST_DERIVED_SETUP_ORIGINAL_HASH && nestDerivedSetupOriginal &&
            ownedNestDerivedSetupJump(code)) {
            for (unsigned i=0;i<NEST_DERIVED_SETUP_BYTES;++i) {
                // Expected tail comes from the verified PRE-hook bytes, never
                // from whatever happens to be live after hook installation.
                expected^=i<5?code[i]:original[i];expected*=1099511628211ULL;
                actual^=code[i];actual*=1099511628211ULL;
            }
            if (expected==actual) {
                nestDerivedSetupPatchedHash=expected;
                InterlockedExchange(&nestDerivedSetupIntegrityReady,1);
                supported=true;
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    coop::logLine(supported?
        "[environment-native] NEST-SNAPSHOT-SETUP-ABI supported=1 originalPin=verified patch=owned_e9 tail=unchanged relay=verified authority=none":
        "[environment-native] NEST-SNAPSHOT-SETUP-ABI supported=0 reason=unverified_setup_patch authority=none");
}
bool installSavedNestSetupAdapter() {
    if (!nativeNestRestoreRequested()) return true;
    // Called only from startPlugin/installEngineDetours, before its initial
    // identity epoch and before the first main-loop/save-load dispatch. Refuse
    // late installation; an aligned operand is NOT a live hot-patch protocol.
    if (groundItemIdentityGeneration()!=0 || capturedWorld || nestFactoryTraceFrame ||
        nestConstructionFrame || nestHeightTrace) return false;
    unsigned char* call=reinterpret_cast<unsigned char*>(nestTraceImage+0x92b4db);
    const unsigned char expected[]={0xe8,0xe0,0x27,0x72,0xff};
    const unsigned char wrapper[]={0x45,0x33,0xc0,0xe9,0xae,0xef,0x66,0xff};
    if (memcmp(call,expected,sizeof(expected)) ||
        memcmp(reinterpret_cast<const void*>(nestTraceImage+0x9b2840),wrapper,sizeof(wrapper)))
        return false;
    const unsigned char* target=call+5+*reinterpret_cast<const int*>(call+1);
    if (target!=reinterpret_cast<const unsigned char*>(nestTraceImage+0x4dcc0) ||
        *target!=0xe9 || target+5+*reinterpret_cast<const int*>(target+1)!=
            reinterpret_cast<const unsigned char*>(nestTraceImage+0x9b2840)) return false;
    nestSetupHeightOriginal=reinterpret_cast<NestSetupHeightFn>(const_cast<unsigned char*>(target));
    SYSTEM_INFO info;GetSystemInfo(&info);
    const ULONG_PTR granularity=info.dwAllocationGranularity;
    const ULONG_PTR origin=reinterpret_cast<ULONG_PTR>(call+5);
    const ULONG_PTR aligned=origin&~(granularity-1);
    unsigned char* relay=0;
    for (ULONG_PTR distance=granularity;distance<0x7fff0000 && !relay;distance+=granularity) {
        const ULONG_PTR candidates[2]={aligned+distance,aligned>distance?aligned-distance:0};
        for (unsigned i=0;i<2 && !relay;++i) {
            const ULONG_PTR candidate=candidates[i];
            if (!candidate || candidate<reinterpret_cast<ULONG_PTR>(info.lpMinimumApplicationAddress) ||
                candidate>reinterpret_cast<ULONG_PTR>(info.lpMaximumApplicationAddress)) continue;
            relay=static_cast<unsigned char*>(VirtualAlloc(reinterpret_cast<void*>(candidate),
                info.dwPageSize,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
        }
    }
    if (!relay) return false;
    const unsigned char jump[]={0xff,0x25,0,0,0,0};
    memcpy(relay,jump,sizeof(jump));
    const void* adapter=reinterpret_cast<const void*>(&nestSetupHeightAdapter);
    memcpy(relay+sizeof(jump),&adapter,sizeof(adapter));
    DWORD oldProtect=0;
    if (!VirtualProtect(relay,info.dwPageSize,PAGE_EXECUTE_READ,&oldProtect) ||
        !FlushInstructionCache(GetCurrentProcess(),relay,14)) {
        VirtualFree(relay,0,MEM_RELEASE);return false;
    }
    const __int64 relative=reinterpret_cast<__int64>(relay)-reinterpret_cast<__int64>(call+5);
    if (relative<(-2147483647LL-1) || relative>2147483647LL ||
        !VirtualProtect(call,5,PAGE_EXECUTE_READWRITE,&oldProtect)) {
        VirtualFree(relay,0,MEM_RELEASE);return false;
    }
    // No executable code is freed after publication. Operational disable only
    // clears the enable condition; original bytes are never blindly restored.
    InterlockedExchange(reinterpret_cast<volatile LONG*>(call+1),static_cast<LONG>(relative));
    DWORD ignored=0;
    const bool protectedAgain=VirtualProtect(call,5,oldProtect,&ignored)!=0;
    const bool flushed=FlushInstructionCache(GetCurrentProcess(),call,5)!=0;
    nestRestoreRelay=relay;
    if (!protectedAgain || !flushed) return false;
    InterlockedExchange(&nestRestoreEnabled,1);
    return true;
}
void installNativeNestLifecycleTrace() {
    if (!nativeNestPoseTraceEnabled()) {
        intptr_t destroyOnly=KenshiLib::GetRealAddress(&TownList::destroy);
        nativeNestOriginRetirementReady=
            pinnedNestTraceBody(&destroyOnly,0x92a4f0,1256,0x5b35b5ff409fc252ULL) &&
            hook(destroyOnly,(void*)&nestDestroyHook,(void**)&nestDestroyOriginal);
        return;
    }
    intptr_t setup=KenshiLib::GetRealAddress(&TownBase::_NV_setup);
    intptr_t load=KenshiLib::GetRealAddress(&TownBase::_NV_loadState);
    intptr_t add=KenshiLib::GetRealAddress(&TownList::addNest);
    intptr_t destroy=KenshiLib::GetRealAddress(&TownList::destroy);
    nestTraceImage=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
    intptr_t derivedSetup=nestTraceImage+0x92d300;
    intptr_t height=KenshiLib::GetRealAddress(&UtilityT::getTerrainHeightFast);
    // ZoneManager.h cannot be included in this TU (SDK ParticlePool conflict).
    // These exact-image leaf bodies are independently pinned before detouring.
    intptr_t lookup=nestTraceImage+0xa07c10,mapHeight=nestTraceImage+0xa07ba0;
    const HMODULE rendererModule=GetModuleHandleW(L"Plugin_Terrain_x64.dll");
    intptr_t rendererHeight=rendererModule?reinterpret_cast<intptr_t>(
        GetProcAddress(rendererModule,"?getHeight@Terrain@@QEBA?AUHit@1@AEBVVector3@Ogre@@@Z")):0;
    bool pinned=pinnedNestTraceBody(&setup,0x92b490,566,0x90fab6006f1c58d0ULL);
    pinned=pinnedNestTraceBody(&load,0x36faf0,3468,0x68cc2f26ef65305fULL) && pinned;
    pinned=pinnedNestTraceBody(&add,0x92c5e0,53,0x887433875eaee54aULL) && pinned;
    pinned=pinnedNestTraceBody(&destroy,0x92a4f0,1256,0x5b35b5ff409fc252ULL) && pinned;
    pinned=pinnedNestTraceBody(&height,0x9b2420,245,0xc7b59e601a59e13eULL) && pinned;
    pinned=pinnedNestTraceBody(&lookup,0xa07c10,43,0xca79114c0ee2216dULL) && pinned;
    pinned=pinnedNestTraceBody(&mapHeight,0xa07ba0,32,0xe9172b998fdc8d55ULL) && pinned;
    pinned=rendererModule && rendererHeight && pinnedNestTraceBody(&rendererHeight,
        0x132b0,244,0x258a219d027b35d9ULL,reinterpret_cast<intptr_t>(rendererModule)) && pinned;
    if (nativeNestRestoreRequested())
        pinned=pinnedNestTraceBody(&derivedSetup,0x92d300,724,0x349f251ffe477baaULL) && pinned;
    if (!pinned) {
        coop::logLine("[environment-native] NEST-LIFECYCLE-HOOK installed=0 reason=native_body_mismatch observeOnly=1 authority=none");
        return;
    }
    unsigned char originalDerivedSetup[NEST_DERIVED_SETUP_BYTES];
    if (nativeNestRestoreRequested())
        memcpy(originalDerivedSetup,reinterpret_cast<const void*>(derivedSetup),sizeof(originalDerivedSetup));
    bool ok=hook(height,(void*)&nestHeightHook,(void**)&nestHeightOriginal);
    ok=hook(lookup,(void*)&nestMapLookupHook,(void**)&nestMapLookupOriginal) && ok;
    ok=hook(mapHeight,(void*)&nestMapHeightHook,(void**)&nestMapHeightOriginal) && ok;
    ok=hook(rendererHeight,(void*)&nestRendererHeightHook,(void**)&nestRendererHeightOriginal) && ok;
    ok=hook(setup,(void*)&nestSetupHook,(void**)&nestSetupOriginal) && ok;
    ok=hook(load,(void*)&nestLoadStateHook,(void**)&nestLoadStateOriginal) && ok;
    ok=hook(add,(void*)&nestAddHook,(void**)&nestAddOriginal) && ok;
    nativeNestOriginRetirementReady=hook(destroy,(void*)&nestDestroyHook,(void**)&nestDestroyOriginal);
    ok=nativeNestOriginRetirementReady && ok;
    if (ok && nativeNestRestoreRequested()) {
        ok=hook(derivedSetup,(void*)&nestDerivedSetupHook,(void**)&nestDerivedSetupOriginal);
        if (ok) recordNestDerivedSetupIntegrity(originalDerivedSetup);
    }
    const bool restored=ok && installSavedNestSetupAdapter();
    if (nativeNestRestoreRequested()) coop::logLine(restored?
        "[environment-native] NEST-RESTORE-HOOK installed=1 enabled=1 flag=KENSHICOOP_ENV_NEST_RESTORE_SAVED_Y source=exact_saved_collection callsite=92b4db disable=NEST_RESTORE_OFF":
        "[environment-native] NEST-RESTORE-HOOK installed=0 enabled=0 reason=pin_hook_or_early_install_gate nativeBehavior=unchanged");
    coop::logLine(ok?
        "[environment-native] NEST-LIFECYCLE-HOOK installed=1 bodyPins=8 factorySeam=existing_saved_factory heightSeam=original_native_call observeOnly=1 authority=none":
        "[environment-native] NEST-LIFECYCLE-HOOK installed=0 reason=hook_failed observeOnly=1 authority=none");
}
#endif
#endif
// Persistent identity for a standalone item's generated or protected loaded
// owner. Nest stays opaque: use the public hand accessor, never a Nest cast.
bool readNativeNestAnchor(GameWorld* world,const unsigned int h[5],
        EnvironmentAnchor* out,TownBase** resolved,const char** failure) {
    memset(out,0,sizeof(*out));*resolved=0;
    if (failure) *failure="describe-native-nest-accessor";
    if (!world || h[0]!=(unsigned int)NEST) return false;
    hand native(h[3],h[4],(itemType)h[0],h[1],h[2]);
    TownBase* base=native.getTown();
    if (!base) return false;
    if (failure) *failure="describe-native-nest-type";
    if (base->getDataType()!=NEST || !base->isNest() || base->isTown()) return false;
    if (failure) *failure="describe-native-nest-live-hand";
    unsigned int actual[5];copyHand(base->getHandle(),actual);
    if (!base->isValid() || base->isDead() || memcmp(actual,h,sizeof(actual)) ||
        world->getIsInKillList(base)) return false;
    if (failure) *failure="describe-native-nest-player-owner";
    Faction* faction=base->getFaction();
    if ((base->owner && base->owner->isPlayer) || (faction && faction->isPlayer)) return false;
    if (failure) *failure="describe-native-nest-sid";
    GameData* data=base->getGameData();
    if (!data || data->stringID.empty() || data->stringID.size()>=sizeof(out->sid) ||
        memchr(data->stringID.data(),0,data->stringID.size())) return false;
    if (failure) *failure="describe-native-nest-uid-invalid";
    InstanceID* id=base->getInstanceID();
    if (id && !id->uid.empty() && (id->uid.size()>=sizeof(out->instance) ||
        memchr(id->uid.data(),0,id->uid.size()))) return false;
    if (failure) *failure="describe-native-nest-position";
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    Ogre::Vector3 storedBefore,cacheBefore;
    const bool tracePose=nativeNestPoseTraceEnabled() &&
        captureNativeNestPoseBefore(base,&storedBefore,&cacheBefore);
#endif
    const Ogre::Vector3 p=base->getPosition();
    out->present=1;out->type=(u32)NEST;
    memcpy(out->sid,data->stringID.data(),data->stringID.size());
    // Null/empty public UID stays canonically absent; never invent identity.
    if (id && !id->uid.empty()) memcpy(out->instance,id->uid.data(),id->uid.size());
    out->x=p.x;out->y=p.y;out->z=p.z;
    if (!environment::persistentAnchorValid(*out)) return false;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    if (tracePose) traceNativeNestPoseGuarded(world,base,h,*out,storedBefore,cacheBefore);
    traceNativeNestPlatoonOwners(world,base,h);
#endif
    *resolved=base;return true;
}
#ifdef KENSHICOOP_HARNESS
bool nativeNestTraceEnabled() {
    char enabled[4]={0};
    return GetEnvironmentVariableA("KENSHICOOP_ENV_NEST_RESOLVE_TRACE",enabled,
        sizeof(enabled))==1 && enabled[0]=='1';
}
// Observational only. A null wanted anchor records the complete pre-save root
// set; a lookup miss records exact-SID candidates. Neither can select an owner.
void traceNativeNestRegistry(GameWorld* world,const EnvironmentAnchor* wanted,
        const char* phase,TownList* list,const lektor<RootObject*>& nests,unsigned count,
        unsigned capacity,lektor<RootObject*>::const_iterator entries) {
    static unsigned tracedGeneration=0,reports=0;
    const unsigned generation=groundItemIdentityGeneration();
    if (generation!=tracedGeneration) { tracedGeneration=generation;reports=0; }
    if (reports>=8) return;
    const unsigned event=++reports;
    char line[768];
    const unsigned candidateCap=wanted?16u:256u;
    if (wanted) {
        _snprintf(line,sizeof(line)-1,
            "[environment-native] NEST-RESOLVE-BEGIN observeOnly=1 event=%u generation=%u "
            "world=%p phase=%s wantedSid='%s' wantedUid='%s' wantedPos=%.9g,%.9g,%.9g "
            "registryCount=%u candidateCap=%u admission=unchanged authority=none",
            event,generation,world,phase,wanted->sid,wanted->instance,
            wanted->x,wanted->y,wanted->z,count,candidateCap);
    } else {
        _snprintf(line,sizeof(line)-1,
            "[environment-native] NEST-RESOLVE-BEGIN observeOnly=1 event=%u generation=%u "
            "world=%p phase=%s filter=all registryCount=%u candidateCap=%u "
            "admission=unchanged authority=none",
            event,generation,world,phase,count,candidateCap);
    }
    line[sizeof(line)-1]=0;coop::logLine(line);
    unsigned valid=0,sameSid=0,logged=0;
    bool stable=false,fault=false;
    __try {
        for (unsigned i=0;i<count;++i) {
            RootObject* candidate=nests[i];
            if (!candidate || candidate->getDataType()!=NEST) continue;
            unsigned int h[5];copyHand(candidate->getHandle(),h);
            EnvironmentAnchor got={};TownBase* typed=0;const char* failure=0;
            if (!readNativeNestAnchor(world,h,&got,&typed,&failure) ||
                    static_cast<RootObject*>(typed)!=candidate) continue;
            ++valid;
            if (wanted && strcmp(got.sid,wanted->sid)) continue;
            ++sameSid;
            if (logged>=candidateCap) continue;
            ++logged;
            _snprintf(line,sizeof(line)-1,
                "[environment-native] NEST-RESOLVE-CANDIDATE observeOnly=1 event=%u generation=%u "
                "slot=%u hand=%u,%u,%u,%u,%u sid='%s' uid='%s' pos=%.9g,%.9g,%.9g "
                "exactPose=%u exactAnchor=%u admission=unchanged authority=none",
                event,generation,i,h[0],h[1],h[2],h[3],h[4],got.sid,got.instance,
                got.x,got.y,got.z,
                wanted && got.x==wanted->x && got.y==wanted->y && got.z==wanted->z ? 1u:0u,
                wanted && !memcmp(&got,wanted,sizeof(got)) ? 1u:0u);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
        stable=::shou && ::shou->townList==list && nests.size()==count &&
            nests.capacity()==capacity && nests.begin()==entries &&
            groundItemIdentityGeneration()==generation;
    } __except(EXCEPTION_EXECUTE_HANDLER) { fault=true; }
    _snprintf(line,sizeof(line)-1,
        "[environment-native] NEST-RESOLVE-END observeOnly=1 event=%u generation=%u "
        "registryCount=%u valid=%u sameSid=%u logged=%u truncated=%u stable=%u fault=%u "
        "complete=%u admission=unchanged authority=none",
        event,generation,count,valid,sameSid,logged,sameSid>logged?1u:0u,
        stable?1u:0u,fault?1u:0u,
        stable && !fault && valid==count && sameSid==logged ? 1u:0u);
    line[sizeof(line)-1]=0;coop::logLine(line);
}
#endif

bool resolveNativeNestAnchor(GameWorld* world,const EnvironmentAnchor& wanted,
        unsigned int out[5],const char** failure) {
    memset(out,0,20);
    __try {
        if (wanted.type!=(u32)NEST || !environment::persistentAnchorValid(wanted)) return false;
        if (failure) *failure="describe-native-nest-registry-unavailable";
        if (!::shou || !::shou->townList) return false;
        TownList* list=::shou->townList;
        const lektor<RootObject*>& nests=list->nests;
        const unsigned count=nests.size(),capacity=nests.capacity();
        const lektor<RootObject*>::const_iterator entries=nests.begin();
        if (failure) *failure="describe-native-nest-registry-cap";
        if (count>4096 || count>capacity || (count && !nests.valid())) return false;
        unsigned matches=0;unsigned int selected[5]={0};TownBase* owner=0;
        for (unsigned i=0;i<count;++i) {
            if (failure) *failure="describe-native-nest-registry-entry";
            RootObject* candidate=nests[i];
            if (!candidate || candidate->getDataType()!=NEST) return false;
            unsigned int candidateHand[5];copyHand(candidate->getHandle(),candidateHand);
            EnvironmentAnchor got={};TownBase* typed=0;
            if (!readNativeNestAnchor(world,candidateHand,&got,&typed,failure)) return false;
            if (failure) *failure="describe-native-nest-registry-roundtrip";
            if (static_cast<RootObject*>(typed)!=candidate) return false;
            // SID+exact XYZ must be unique even when optional UIDs differ.
            if (!strcmp(got.sid,wanted.sid) &&
                got.x==wanted.x && got.y==wanted.y && got.z==wanted.z) {
                if (failure) *failure="describe-native-nest-registry-identity-conflict";
                if (memcmp(&got,&wanted,sizeof(got))) return false;
                memcpy(selected,candidateHand,sizeof(selected));owner=typed;++matches;
            }
        }
        if (failure) *failure=matches==0?"describe-native-nest-registry-missing":"describe-native-nest-registry-ambiguous";
        if (matches!=1) {
#ifdef KENSHICOOP_HARNESS
            if (nativeNestTraceEnabled())
                traceNativeNestRegistry(world,&wanted,"lookup-miss",list,nests,count,capacity,entries);
#endif
            return false;
        }
        if (failure) *failure="describe-native-nest-registry-changed";
        if (!::shou || ::shou->townList!=list || nests.size()!=count ||
            nests.capacity()!=capacity || nests.begin()!=entries) return false;
        EnvironmentAnchor after={};TownBase* afterOwner=0;
        if (!readNativeNestAnchor(world,selected,&after,&afterOwner,failure)) return false;
        if (failure) *failure="describe-native-nest-readback-changed";
        if (afterOwner!=owner || memcmp(&after,&wanted,sizeof(after))) return false;
        memcpy(out,selected,sizeof(selected));return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        // Keep the precise accessor/registry stage for the bounded capture log.
        return false;
    }
}
bool persistentNestAnchor(GameWorld* world,const unsigned int h[5],
        EnvironmentAnchor* out,const char** failure) {
    __try {
        TownBase* owner=0;unsigned int resolved[5]={0};
        return readNativeNestAnchor(world,h,out,&owner,failure) &&
            resolveNativeNestAnchor(world,*out,resolved,failure) && !memcmp(resolved,h,20);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void readNativeItemScalars(Item* item,const GroundItemIdentityRow& row,EnvironmentItemObject* out) {
    memset(out,0,sizeof(*out));out->id=1;out->item=row.item;
    // Grid/equipment addresses belong to inventories, not free objects.
    out->item.slot=0;out->item.parentIdx=0;out->item.section=out->item.gridSection=out->item.gridX=out->item.gridY=0;
    Ogre::Vector3 p=item->getPosition();Ogre::Quaternion q=item->getOrientation();q.normalise();
    if (q.w<0 || (q.w==0 && (q.x<0 || (q.x==0 && (q.y<0 || (q.y==0 && q.z<0)))))) { q.w=-q.w;q.x=-q.x;q.y=-q.y;q.z=-q.z; }
    out->x=p.x;out->y=p.y;out->z=p.z;out->rotationW=q.w;out->rotationX=q.x;out->rotationY=q.y;out->rotationZ=q.z;
    out->condition=row.condition;out->charges=row.charges;out->fullCharge=row.fullCharge;out->floor=item->floorNum;
    out->flags=(item->fixedPhysicalPosition?ENV_FIXED:0)|(item->useDynamicPhysics?ENV_DYNAMIC:0)|
        (item->visible?ENV_VISIBLE:0)|(item->isPersistant()?ENV_PERSISTENT:0)|(item->isUnique?ENV_UNIQUE:0)|
        (item->isTradeItem?ENV_TRADE:0)|(item->deathItem?ENV_DEATH:0)|(item->existAsBareWeapon?ENV_BARE:0);
}
bool describe(GameWorld* world,const unsigned int h[5],EnvironmentItemObject* out,
        const NativeLoadedWorldItemSource* loaded=0,const char** failure=0,unsigned int* failedAnchor=0,
        bool proceduralPhysical=false) {
    __try {
        GroundItemIdentityRow row;
        if (failure) *failure="describe-identity";
        if (!readGroundItemIdentity(h,&row) || row.identityTruncated || row.item.equipped || row.item.locked) return false;
        if (failure) *failure="describe-object";
        RootObject* root=resolveObjectByHand(h);
        if (!root || !root->typeIsAnItem() || (root->owner && root->owner->isPlayer)) return false;
        Item* item=static_cast<Item*>(root);
        if (failure) *failure="describe-physical-or-inventory";
        if ((loaded || proceduralPhysical ? !item->isPhysical() : !physicalItemIsOnGround(item)) ||
            item->getInventory() || item->isInInventory || item->isEquipped) return false;
        if (failure) *failure="describe-scalars";
        readNativeItemScalars(item,row,out);
        if (loaded) {
            if (failure) *failure="describe-loaded-source-context";
            if (!environment::protectedLoadedTypeValid(h[0]) || (u32)root->getDataType()!=h[0] ||
                row.item.itemType!=h[0] || item->itemGroup ||
                memcmp(loaded->hand,h,sizeof(loaded->hand)) ||
                loaded->identityGeneration!=groundItemIdentityGeneration()) return false;
            // Preserve the authenticated native source UID before final validity;
            // canonical host projection is a later, separately witnessed step.
            out->loadedSource.present=1;
            memcpy(out->loadedSource.source,loaded->sourceName,sizeof(loaded->sourceName));
            memcpy(out->loadedSource.instance,loaded->stateUid,sizeof(loaded->stateUid));
            out->loadedSource.zoneX=loaded->zoneX;out->loadedSource.zoneZ=loaded->zoneZ;
            if (!environment::loadedSourceValid(out->loadedSource)) return false;
        }
        unsigned int persistent[5];copyHand(item->persistant,persistent);
        if (failure) *failure="describe-parent-anchor";
        if (!anchor(world,row.insideBuilding,&out->parent)) {
            if (failedAnchor) memcpy(failedAnchor,row.insideBuilding,20);
            return false;
        }
        if (failure) *failure="describe-proper-owner-anchor";
        if (!anchor(world,row.properOwner,&out->properOwner)) {
            if (failedAnchor) memcpy(failedAnchor,row.properOwner,20);
            return false;
        }
        if (failure) *failure="describe-persistent-owner-anchor";
        bool persistentValid=false;
        if (!item->itemGroup && persistent[0]==(unsigned int)NEST)
            persistentValid=persistentNestAnchor(world,persistent,&out->persistentOwner,failure);
        else
            persistentValid=anchor(world,persistent,&out->persistentOwner);
        if (!persistentValid) {
            if (failedAnchor) memcpy(failedAnchor,persistent,20);
            return false;
        }
        if (environment::valid(*out)) return true;
        if (failure) *failure=loaded?"describe-invalid-loaded":"describe-invalid-generated";
        static volatile LONG rejects=0;
        if (InterlockedIncrement(&rejects)<=4) {
            char line[512];
            _snprintf(line,sizeof(line)-1,
                "[environment-native] INVALID-ROW type=%u sid='%.47s' loaded=%u zone=%d,%d qty=%u condition=%.9g charges=%.9g/%.9g flags=%u rotation=%.9g,%.9g,%.9g,%.9g parent=%u owner=%u persistent=%u",
                out->item.itemType,out->item.stringID,out->loadedSource.present,out->loadedSource.zoneX,out->loadedSource.zoneZ,
                (unsigned)out->item.quantity,out->condition,out->charges,out->fullCharge,out->flags,
                out->rotationW,out->rotationX,out->rotationY,out->rotationZ,out->parent.type,out->properOwner.type,out->persistentOwner.type);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
        return false;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        if (failure) *failure="describe-exception";
        return false;
    }
}
bool nativeReferencesClear(GameWorld* world,const unsigned int h[5]) {
    const ogre_unordered_set<Character*>::type& chars=world->charUpdateListMain;
    for (ogre_unordered_set<Character*>::type::const_iterator it=chars.begin();it!=chars.end();++it)
        if (!proceduralCharacterReferencesClear(*it,h)) return false;
    for (ogre_unordered_map<hand,Character*>::type::const_iterator it=world->deathParade.begin();it!=world->deathParade.end();++it)
        if (!proceduralCharacterReferencesClear(it->second,h)) return false;
    return world->sysMessageList.empty();
}
bool safeNative(GameWorld* world,const unsigned int h[5],bool requireGround=true) {
    __try {
        RootObject* object=resolveObjectByHand(h);
        if (!world || !object || world->getIsInKillList(object) || !object->typeIsAnItem() ||
            (object->owner && object->owner->isPlayer) ||
            (requireGround && !physicalItemIsOnGround(static_cast<Item*>(object))) || !world->theFactory ||
            !world->theFactory->todoList.empty() || !world->sysMessageList.empty()) return false;
        return nativeReferencesClear(world,h);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool resolveAnchor(GameWorld* world,const EnvironmentAnchor& wanted,unsigned int out[5]) {
    memset(out,0,20);if (!wanted.present) return true;
    if (wanted.type==(u32)CHARACTER) {
        if (!resolveActor || !resolveActor(wanted,out)) return false;
        EnvironmentAnchor resolved;
        return anchor(world,out,&resolved) && environment::sameAnchor(wanted,resolved);
    }
    if (wanted.type==(u32)NEST) return resolveNativeNestAnchor(world,wanted,out,0);
    if (wanted.type==(u32)TOWN) {
        __try {
            if (!world || !environment::anchorValid(wanted) ||
                !::shou || !::shou->townList) return false;
            TownList* list=::shou->townList;
            const lektor<RootObject*>& towns=list->getAllTowns();
            const unsigned count=towns.size(),capacity=towns.capacity();
            const lektor<RootObject*>::const_iterator entries=towns.begin();
            if (count>4096 || count>capacity || (count && !towns.valid())) return false;
            unsigned matches=0;unsigned int selected[5]={0};TownBase* owner=0;
            for (unsigned i=0;i<count;++i) {
                RootObject* candidate=towns[i];
                if (!candidate || candidate->getDataType()!=TOWN) return false;
                unsigned int h[5];copyHand(candidate->getHandle(),h);
                if (h[0]!=(unsigned int)TOWN) return false;
                hand native(h[3],h[4],(itemType)h[0],h[1],h[2]);
                TownBase* base=native.getTown();
                if (!base || static_cast<RootObject*>(base)!=candidate) return false;
                Town* town=base->isTown();
                if (!town || town!=base) return false;
                // Existing TOWN authority requires a globally unique public UID.
                // Only its matching entry needs the full anchor registry check.
                if (town->instanceID.uid!=wanted.instance) continue;
                EnvironmentAnchor got={};
                if (!anchor(world,h,&got) || memcmp(&got,&wanted,sizeof(got))) return false;
                memcpy(selected,h,sizeof(selected));owner=base;++matches;
            }
            if (matches!=1 || !::shou || ::shou->townList!=list ||
                &list->getAllTowns()!=&towns || towns.size()!=count ||
                towns.capacity()!=capacity || towns.begin()!=entries) return false;
            hand native(selected[3],selected[4],(itemType)selected[0],selected[1],selected[2]);
            EnvironmentAnchor after={};
            if (native.getTown()!=owner || !anchor(world,selected,&after) ||
                memcmp(&after,&wanted,sizeof(after))) return false;
            memcpy(out,selected,sizeof(selected));return true;
        } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    if (wanted.type!=(u32)BUILDING) return false;
    // Enumeration is not an identity heuristic: require an exact full anchor
    // and uniqueness; overflow/deferred loading blocks reconciliation.
    static DeedRead buildings[2048];
    const unsigned n=enumBuildingsNear(world,200000.0f,buildings,2048);
    if (n>=2048) return false;
    unsigned found=0;
    for (unsigned i=0;i<n;++i) {
        EnvironmentAnchor got;
        if (anchor(world,buildings[i].hand,&got) && environment::sameAnchor(wanted,got)) { memcpy(out,buildings[i].hand,20);++found; }
    }
    return found==1;
}
bool assignNative(Item* item,const EnvironmentItemObject& o,const unsigned int parent[5],const unsigned int owner[5],const unsigned int persistent[5],bool persistentPresent,bool activate=true) {
    __try {
        hand p((unsigned)parent[3],(unsigned)parent[4],(itemType)parent[0],parent[1],parent[2]);
        hand own((unsigned)owner[3],(unsigned)owner[4],(itemType)owner[0],owner[1],owner[2]);
        hand persist((unsigned)persistent[3],(unsigned)persistent[4],(itemType)persistent[0],persistent[1],persistent[2]);
        item->quantity=o.item.quantity;item->quality=o.condition;item->chargesLeft=o.charges;item->originalFullChargeAmount=o.fullCharge;
        item->floorNum=o.floor;item->isInsideBuilding=p;item->setProperOwner(own);
        item->setPersistant((o.flags&ENV_PERSISTENT)!=0);
        if (persistentPresent) item->setPersistant(persist);
        item->isUnique=(o.flags&ENV_UNIQUE)!=0;item->isTradeItem=(o.flags&ENV_TRADE)!=0;item->deathItem=(o.flags&ENV_DEATH)!=0;
        if (activate) {
            item->activate(true,Ogre::Vector3(o.x,o.y,o.z),Ogre::Quaternion(o.rotationW,o.rotationX,o.rotationY,o.rotationZ),
                (o.flags&ENV_FIXED)!=0,(o.flags&ENV_BARE)?YesNoMaybe::YES:YesNoMaybe::NO,(o.flags&ENV_DYNAMIC)!=0);
            item->setVisible((o.flags&ENV_VISIBLE)!=0);
        }
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
struct RoomMerchantRead {
    unsigned int hand[5],home[5];
    char squadSID[128];
    int player,homeRead;
};
bool readRoomMerchant(GameWorld* world,Character* who,RoomMerchantRead* out) {
    memset(out,0,sizeof(*out));out->player=-1;
    __try {
        if (!who || !readObjectHand(who,out->hand) || out->hand[0]!=(unsigned int)CHARACTER ||
            resolveObjectByHand(out->hand)!=who || who->getDataType()!=CHARACTER ||
            world->getIsInKillList(who)) return false;
        Faction* player=world->player->getFaction();
        if (!player) return false;
        out->player=isPlayerSquad(world,who) || who->owner==player || (who->owner && who->owner->isPlayer) ? 1 : 0;
        out->homeRead=readMerchantHome(who,out->home,out->squadSID,sizeof(out->squadSID))?1:0;
        return out->player==0 && out->homeRead==1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#ifdef KENSHICOOP_HARNESS
void traceRoomCandidate(const DeedRead& deed,const RoomMerchantRead& resident,const RoomMerchantRead& merchant,
        int live,int ownerPlayer,int buildingPlayer,const char* relation,const char* result,unsigned fallbackCount) {
    char line[2048];_snprintf(line,sizeof(line)-1,
        "[environment-native] ROOM-CANDIDATE observeOnly=1 generation=%u building=%u,%u,%u,%u,%u deedShop=%d deedOwned=%d deedResolved=%d liveBuilding=%d ownerPlayer=%d buildingPlayer=%d residentHelper=%d resident=%u,%u,%u,%u,%u residentPlayer=%d residentHomeRead=%d residentHome=%u,%u,%u,%u,%u residentSquadSID='%s' relation=%s trader=%u,%u,%u,%u,%u traderPlayer=%d merchantHomeRead=%d merchantHome=%u,%u,%u,%u,%u squadSID='%s' fallbackCount=%u initializeStock=0 result=%s",
        generation,deed.hand[0],deed.hand[1],deed.hand[2],deed.hand[3],deed.hand[4],deed.shop,deed.owned,deed.resolved,
        live,ownerPlayer,buildingPlayer,g_bldResidentLeaderFn?1:0,
        resident.hand[0],resident.hand[1],resident.hand[2],resident.hand[3],resident.hand[4],resident.player,resident.homeRead,
        resident.home[0],resident.home[1],resident.home[2],resident.home[3],resident.home[4],resident.squadSID,relation,
        merchant.hand[0],merchant.hand[1],merchant.hand[2],merchant.hand[3],merchant.hand[4],merchant.player,merchant.homeRead,
        merchant.home[0],merchant.home[1],merchant.home[2],merchant.home[3],merchant.home[4],merchant.squadSID,fallbackCount,result);
    line[sizeof(line)-1]=0;coop::logLine(line);
}
#endif
// Positive procedural birth is checked outside the native-read SEH boundary.
bool proceduralBirthCurrent(const unsigned int h[5],unsigned int identity,unsigned int origin) {
    Guard guard;
    const std::map<Key,Birth>::const_iterator birth=births.find(Key(h));
    return identity && identity==groundItemIdentityGeneration() && origin==generation &&
        birth!=births.end() && birth->second.generation==origin &&
        birth->second.identityGeneration==identity && !birth->second.replica && !excluded.count(Key(h));
}
bool sameProceduralInput(const GroundItemIdentityRow& before,const GroundItemIdentityRow& after) {
    // readGroundItemIdentity zero-initializes the entire row, including padding.
    // Native metadata/owner scalars before savedInput are compared separately.
    return !memcmp(&before.savedInput,&after.savedInput,
        sizeof(before)-offsetof(GroundItemIdentityRow,savedInput));
}
bool readProceduralNative(GameWorld* world,Item* item,const unsigned int h[5],
        EnvironmentItemObject* object,bool* onGround,const char** failure,GroundItemIdentityRow* input=0) {
    __try {
        *failure="procedural-native-lifetime-or-location";
        if (!world || !item || resolveObjectByHand(h)!=item ||
            (u32)item->getDataType()!=h[0] || !environment::loadedItemTypeValid(h[0]) ||
            world->getIsInKillList(item) || item->itemGroup || !item->isPhysical() ||
            item->getInventory() || item->isInInventory || item->isEquipped ||
            !item->getInventoryWeAreIn().isNull()) return false;
        GroundItemIdentityRow identity={};NativeLoadedWorldItemSource source={};
        *failure="procedural-native-input-conflict";
        if (!readGroundItemIdentity(h,&identity) || identity.identityTruncated ||
            identity.rawInputFault || identity.rawInputOverflow || identity.rawInputTruncated ||
            (identity.savedInput && !identity.firstTime) ||
            identity.item.itemType!=h[0] || memcmp(identity.hand,h,sizeof(identity.hand)) ||
            readNativeZoneLoadedItemSource(item,&source)) return false;
        if (!describe(world,h,object,0,failure,0,true)) return false;
        *onGround=physicalItemIsOnGround(item);
        if (input) *input=identity;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *failure="procedural-native-read-fault";return false; }
}
int readProceduralSerialiseWitness(GameWorld* world,Item* item,GameDataContainer* container,int type,
        EnvironmentLoadedSerialiseWitness* out,const char** failure) {
    unsigned int h[5]={0};
    if (!world || !item || !container || type!=(int)ITEM || !readObjectHand(item,h) ||
        !proceduralBirthCurrent(h,groundItemIdentityGeneration(),out->environmentGeneration)) return 0;
    // Groups, equipment and inventory births are not standalone world origins.
    if (!environment::loadedItemTypeValid(h[0])) return 0;
    __try {
        if (item->itemGroup || !item->isPhysical() || item->isInInventory || item->isEquipped ||
            item->getInventory() || (item->owner && item->owner->isPlayer)) return 0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *failure="procedural-classification-fault";return -1; }
    const unsigned int identity=groundItemIdentityGeneration();
    if (!readProceduralNative(world,item,h,&out->object,&out->procedural.nativeOnGround,failure,
            &out->proceduralInput)) return -1;
    __try {
        *failure="procedural-native-zone-ownership";
        if (!proceduralRegionAtObject(item,&out->zoneX,&out->zoneZ) ||
            !nativeZoneOwnsItemSave(item,container,out->zoneX,out->zoneZ) ||
            out->zoneX<0 || out->zoneX>=64 || out->zoneZ<0 || out->zoneZ>=64) return -1;
        char expected[16];const int length=sprintf(expected,"zone%d.%d",out->zoneX,out->zoneZ);
        if (container->name.size()!=(size_t)length ||
            memcmp(container->name.data(),expected,length)) return -1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *failure="procedural-zone-read-fault";return -1; }
    if (!proceduralBirthCurrent(h,identity,out->environmentGeneration)) return -1;
    out->item=item;out->container=container;out->type=type;
    memcpy(out->procedural.hand,h,sizeof(h));
    out->procedural.identityGeneration=identity;
    out->procedural.environmentGeneration=out->environmentGeneration;
    out->procedural.captureToken=out->captureToken;
    return 1;
}
// SEH-only native reads stay outside the registry lock/unwinding boundary.
// Zero means an unrelated serializer call; negative means a proven loaded row
// could not retain its complete witness and poisons this armed capture.
int readLoadedSerialiseWitness(GameWorld* world,Item* item,GameDataContainer* container,int type,
        EnvironmentLoadedSerialiseWitness* out,const char** failure) {
    __try {
        *failure="serializer-unrelated";
        if (!world || !item || !container || type!=(int)ITEM) return 0;
        NativeLoadedWorldItemSource source={};
        u64 recordToken=0;
        *failure="serializer-loaded-source-unavailable";
        if (!readNativeZoneLoadedItemSource(item,&source,&recordToken)) return 0;
        const u64 revision=nativeLoadedWorldItemSourceRevision();
        *failure="serializer-native-type-hand-or-generation";
        if (!revision || (u32)item->getDataType()!=source.hand[0] || resolveObjectByHand(source.hand)!=item ||
            source.identityGeneration!=groundItemIdentityGeneration()) return -1;
        if (!describe(world,source.hand,&out->object,&source,failure)) return -1;
        out->item=item;out->container=container;out->type=type;out->rawSource=out->object.loadedSource;
        *failure="serializer-native-zone-container";
        if (!nativeZoneOwnsItemSave(item,container,out->rawSource.zoneX,out->rawSource.zoneZ)) return -1;
        memcpy(out->native.hand,source.hand,sizeof(source.hand));
        out->native.identityGeneration=source.identityGeneration;out->native.sourceRevision=revision;
        out->native.sourceRecordToken=recordToken;
        out->native.nativeOnGround=physicalItemIsOnGround(item);
        *failure="serializer-native-read-fence";
        if (revision!=nativeLoadedWorldItemSourceRevision() ||
            source.identityGeneration!=groundItemIdentityGeneration()) return -1;
        return 1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *failure="serializer-native-witness-fault";return -1; }
}
bool readLoadedSerialiseResult(GameWorld* world,Item* item,GameDataContainer* container,int type,
        GameData* result,const EnvironmentLoadedSerialiseWitness& before,
        EnvironmentLoadedSerialiseWitness* after,EnvironmentLoadedSourceDescriptor* alias,
        const char** failure) {
    __try {
        *failure="serializer-call-identity";
        if (before.item!=item || before.container!=container || before.type!=type || type!=(int)ITEM) return false;
        *failure="serializer-result-type";
        if (!result || result->type!=ITEM) return false;
        *failure="serializer-result-container";
        if (result->sourceContainer!=container) return false;
        *failure="serializer-result-index";
        if (container->getData(result->id)!=result || container->getData(result->stringID)!=result) return false;
        *failure="serializer-result-zone-name";
        if (!environment::loadedSerialiseZoneMatches(before.rawSource,container->name.data(),
                container->name.size())) return false;
        *failure="serializer-result-uid";
        if (result->stringID.empty() || result->stringID.size()>=sizeof(alias->instance) ||
            memchr(result->stringID.data(),0,result->stringID.size())) return false;
        if (readLoadedSerialiseWitness(world,item,container,type,after,failure)!=1) return false;
        *failure="serializer-raw-source-changed";
        if (!environment::sameLoadedNative(before.rawSource,after->rawSource)) return false;
        *alias=before.rawSource;memset(alias->instance,0,sizeof(alias->instance));
        memcpy(alias->instance,result->stringID.data(),result->stringID.size());
        *failure="serializer-output-source-invalid";
        return environment::loadedSourceValid(*alias);
    } __except(EXCEPTION_EXECUTE_HANDLER) { *failure="serializer-native-result-fault";return false; }
}
bool readProceduralSerialiseResult(Item* item,GameDataContainer* container,int type,GameData* result,
        const EnvironmentLoadedSerialiseWitness& before,EnvironmentLoadedSourceDescriptor* alias,
        const char** failure) {
    __try {
        *failure="procedural-serializer-result";
        if (before.item!=item || before.container!=container || before.type!=type || type!=(int)ITEM ||
            !result || result->type!=ITEM || result->sourceContainer!=container ||
            container->getData(result->id)!=result || container->getData(result->stringID)!=result ||
            result->stringID.empty() || result->stringID.size()>=sizeof(alias->instance) ||
            memchr(result->stringID.data(),0,result->stringID.size())) return false;
        memset(alias,0,sizeof(*alias));alias->present=1;
        alias->zoneX=before.zoneX;alias->zoneZ=before.zoneZ;
        sprintf(alias->source,"zone.%d.%d.zone",before.zoneX,before.zoneZ);
        memcpy(alias->instance,result->stringID.data(),result->stringID.size());
        return environment::loadedSerialiseZoneMatches(*alias,container->name.data(),container->name.size());
    } __except(EXCEPTION_EXECUTE_HANDLER) { *failure="procedural-result-read-fault";return false; }
}
// recordsLock held. A copied descriptor is only a lookup key; native state stays raw.
bool serializedProceduralSourceLocked(GameWorld* world,const EnvironmentNativeRow& source,
        EnvironmentItemObject* raw,SerializedNativeRecord* original=0) {
    if (!world || joinWorld || !loadedAliasHost || loadedAliasWorld!=world ||
        !loadedAliasWorldToken || !loadedAliasLoad || !sealedLoadedAliases.sealed ||
        !sealedLoadedAliases.fingerprint || !sealedLoadedAliases.proceduralRows.valid() ||
        sealedLoadedAliases.world!=world || sealedLoadedAliases.worldToken!=loadedAliasWorldToken ||
        sealedLoadedAliases.load!=loadedAliasLoad ||
        sealedLoadedAliases.identityGeneration!=groundItemIdentityGeneration() ||
        sealedLoadedAliases.environmentGeneration!=generation ||
        source.serializedWitness.captureToken!=sealedLoadedAliases.token ||
        source.serializedWitness.identityGeneration!=sealedLoadedAliases.identityGeneration ||
        source.serializedWitness.environmentGeneration!=generation ||
        source.replica || source.localLoadedSource.present || source.loadedWitness.sourceRecordToken ||
        memcmp(source.hand,source.serializedWitness.hand,sizeof(source.hand)) ||
        !environment::pickupSourceValid(source.object) || source.object.group.present) return false;
    const std::map<Key,SerializedNativeRecord>::const_iterator native=sealedLoadedAliases.proceduralObjects.find(Key(source.hand));
    if (native==sealedLoadedAliases.proceduralObjects.end() || !native->second.item) return false;
    if (original) *original=native->second;
    *raw=source.object;memset(&raw->loadedSource,0,sizeof(raw->loadedSource));
    EnvironmentLoadedSourceDescriptor alias={};
    return sealedLoadedAliases.proceduralRows.find(*raw,source.serializedWitness,&alias)==1 &&
        environment::sameLoadedNative(alias,source.object.loadedSource);
}
bool proceduralPhysicalCensus(GameWorld* world,const EnvironmentNativeRow& source,
        bool consumed,const unsigned int* actor,Item* original) {
    __try {
        const bool runtime=source.runtimeWitness.birthRevision!=0;
        const unsigned int identity=runtime ? source.runtimeWitness.identityGeneration :
            source.serializedWitness.identityGeneration;
        const bool onGround=runtime ? source.runtimeWitness.nativeOnGround :
            source.serializedWitness.nativeOnGround;
        int zoneX=source.object.loadedSource.zoneX,zoneZ=source.object.loadedSource.zoneZ;
        if (runtime && !consumed && !cellAt(world,source.object.x,source.object.z,&zoneX,&zoneZ)) return false;
        static GroundItemRow ground[ENVIRONMENT_ITEMS_MAX];GlobalWorldItemCensusStatus status={};
        const u64 origin=environmentOriginRevision(),revision=nativeLoadedWorldItemSourceRevision();
        const unsigned count=captureGlobalEnvironmentItemCandidates(world,ground,ENVIRONMENT_ITEMS_MAX,&status);
        if (!status.complete || !status.exactClosure || status.unavailable || status.fault || status.unstable ||
            status.overflow || status.liveOverflow || status.unresolved || status.identityConflicts ||
            !status.lifetimeObserversReady || status.lifetimeFault || status.lifetimeActive ||
            status.lifetimeRevisionBefore!=status.lifetimeRevisionAfter ||
            status.generationBefore!=identity || status.generationAfter!=identity || count>=ENVIRONMENT_ITEMS_MAX)
            return false;
        unsigned matches=0;
        for (unsigned i=0;i<count;++i) {
            if (!memcmp(ground[i].hand,source.hand,sizeof(source.hand))) {
                if (consumed || ++matches!=1 ||
                    ground[i].nativeOnGround!=onGround ||
                    ground[i].zoneX!=zoneX || ground[i].zoneY!=zoneZ) return false;
            }
            RootObject* root=resolveObjectByHand(ground[i].hand);
            if (!root || !root->typeIsAnItem()) return false;
            if (!memcmp(ground[i].hand,source.hand,sizeof(source.hand)) && root!=original) return false;
            if (root==original && (consumed || memcmp(ground[i].hand,source.hand,sizeof(source.hand))))
                return false;
            NativeLoadedWorldItemSource native={};
            if (!runtime && readNativeZoneLoadedItemSource(static_cast<Item*>(root),&native) &&
                native.zoneX==source.object.loadedSource.zoneX && native.zoneZ==source.object.loadedSource.zoneZ &&
                !strcmp(native.sourceName,source.object.loadedSource.source) &&
                !strcmp(native.stateUid,source.object.loadedSource.instance)) return false;
        }
        if (!consumed && matches!=1) return false;
        if (consumed) {
            RootObject* old=resolveObjectByHand(source.hand);
            if (old) {
                unsigned int holder[5];bool inInventory=false;void* physical=0;
                if (!actor || !readPhysicalItemLocation(source.hand,holder,&inInventory,&physical) ||
                    !inInventory || physical!=old || old!=original || memcmp(holder,actor,20)) return false;
            }
        }
        return origin && origin==environmentOriginRevision() && revision &&
            revision==nativeLoadedWorldItemSourceRevision() &&
            identity==groundItemIdentityGeneration();
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool serializedProceduralPickupSource(GameWorld* world,const EnvironmentNativeRow& source,
        bool consumed,const unsigned int* actor=0) {
    if (!lockReady || !hooksReady || !g_inventoryBookkeepingThread) return false;
    EnvironmentItemObject raw={};SerializedNativeRecord original={};
    { Guard guard;if (!serializedProceduralSourceLocked(world,source,&raw,&original)) return false; }
    if (!consumed) {
        if (!proceduralBirthCurrent(source.hand,source.serializedWitness.identityGeneration,
                source.serializedWitness.environmentGeneration)) return false;
        Item* item=0;EnvironmentItemObject actual={};GroundItemIdentityRow input={};
        bool onGround=false;const char* failure=0;
        if (!looseNonPlayerItem(source.hand,&item) || item!=original.item ||
            !readProceduralNative(world,item,source.hand,&actual,&onGround,&failure,&input) ||
            !sameProceduralInput(original.input,input) ||
            onGround!=source.serializedWitness.nativeOnGround || !environment::same(raw,actual)) return false;
    }
    if (!proceduralPhysicalCensus(world,source,consumed,actor,original.item)) return false;
    Guard guard;return serializedProceduralSourceLocked(world,source,&raw);
}
// recordsLock held. The runtime shape never substitutes for native origin.
bool runtimeProceduralSourceLocked(GameWorld* world,const EnvironmentNativeRow& source,bool consumed) {
    const environment::RuntimeProceduralWitness& witness=source.runtimeWitness;
    if (!world || world!=loadedAliasWorld || !loadedAliasWorldToken || !loadedAliasLoad ||
        witness.worldToken!=loadedAliasWorldToken || witness.load!=loadedAliasLoad ||
        !witness.birthRevision || witness.birthRevision>journalRevision || !witness.object ||
        witness.environmentGeneration!=generation ||
        !witness.identityGeneration || witness.identityGeneration!=groundItemIdentityGeneration() ||
        memcmp(source.hand,witness.hand,sizeof(source.hand)) ||
        witness.hand[0]!=source.object.item.itemType ||
        !environment::runtimePickupSource(source.object) ||
        source.serializedWitness.captureToken || source.loadedWitness.sourceRecordToken ||
        source.localLoadedSource.present) return false;
    const Key key(source.hand);
    if (!joinWorld && (!loadedAliasHost || source.replica || !sealedLoadedAliases.sealed ||
        sealedLoadedAliases.world!=world || sealedLoadedAliases.worldToken!=witness.worldToken ||
        sealedLoadedAliases.load!=witness.load || sealedLoadedAliases.environmentGeneration!=generation ||
        sealedLoadedAliases.identityGeneration!=witness.identityGeneration ||
        !environment::runtimeProceduralBirthWithoutSavedOutput(witness.birthRevision,
            sealedLoadedAliases.birthRevision,journalRevision,
            sealedLoadedAliases.proceduralObjects.count(key)!=0))) return false;
    const std::map<Key,Birth>::const_iterator birth=births.find(key);
    const bool sameBirth=birth!=births.end() && birth->second.item==witness.object &&
        birth->second.bornRevision==witness.birthRevision && birth->second.generation==generation &&
        birth->second.identityGeneration==witness.identityGeneration &&
        birth->second.replica==source.replica;
    // Inventory insertion retires positive ground origin. It cannot bless a
    // replacement birth; global physical absence and the actor kit prove use.
    return consumed ? birth==births.end() || sameBirth : sameBirth && !excluded.count(key);
}
bool runtimeProceduralNativeCurrent(GameWorld* world,const EnvironmentNativeRow& source) {
    __try {
        Item* item=0;EnvironmentItemObject actual={};NativeLoadedWorldItemSource loaded={};
        return looseNonPlayerItem(source.hand,&item) && item==source.runtimeWitness.object &&
            !item->itemGroup && !world->getIsInKillList(item) && !item->isInInventory &&
            !item->isEquipped && !item->getInventory() && item->getInventoryWeAreIn().isNull() &&
            !readNativeZoneLoadedItemSource(item,&loaded) &&
            physicalItemIsOnGround(item)==source.runtimeWitness.nativeOnGround &&
            describe(world,source.hand,&actual,0,0,0,true) &&
            environment::sameNative(source.object,actual);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool retainedRuntimePickup(const unsigned int hand[5],Item* item) {
    if (!lockReady || !item) return false;
    Guard guard;
    const Key key(hand);
    const std::map<Key,Birth>::const_iterator birth=births.find(key);
    return birth!=births.end() && birth->second.item==item &&
        birth->second.generation==generation &&
        birth->second.identityGeneration==groundItemIdentityGeneration() &&
        birth->second.bornRevision && !excluded.count(key);
}
bool runtimeProceduralPickupSource(GameWorld* world,const EnvironmentNativeRow& source,
        bool consumed,const unsigned int* actor=0) {
    if (!lockReady || !hooksReady || !g_inventoryBookkeepingThread) return false;
    { Guard guard;if (!runtimeProceduralSourceLocked(world,source,consumed)) return false; }
    if (!consumed && !runtimeProceduralNativeCurrent(world,source)) return false;
    Item* original=static_cast<Item*>(const_cast<void*>(source.runtimeWitness.object));
    if (!proceduralPhysicalCensus(world,source,consumed,actor,original)) return false;
    Guard guard;return runtimeProceduralSourceLocked(world,source,consumed);
}
}
bool readEnvironmentTownIdentity(GameWorld* world,const unsigned int h[5],EnvironmentAnchor* out) {
    if (!world || !h || !out) return false;
    __try {
        if (h[0]==(unsigned int)TOWN) return anchor(world,h,out);
        if (h[0]==(unsigned int)NEST) {
            const char* failure=0;
            return persistentNestAnchor(world,h,out,&failure);
        }
        return false;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}

#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
namespace {
bool readNestOriginBody(GameWorld* world,const unsigned h[5],environment::NativeNestOrigin* out) {
    if (!out || !h || h[0]!=(unsigned)NEST) return false;
    const unsigned expected=groundItemIdentityGeneration();
    hand local(h[3],h[4],(itemType)h[0],h[1],h[2]);
    TownBase* root=local.getTown();
    GameData* recipe=root?root->getGameData():0;unsigned actual[5]={};
    if (!nestOriginLive(world,root,recipe,expected,actual) || memcmp(actual,h,20)) return false;
    Guard guard;
    return nativeNestOriginWorld==world && nativeNestOriginGeneration==expected &&
        expected==groundItemIdentityGeneration() &&
        nativeNestOrigins.read(expected,h,root,recipe,out);
}
bool readNestOriginGuarded(GameWorld* world,const unsigned h[5],environment::NativeNestOrigin* out) {
    __try { return readNestOriginBody(world,h,out); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool freshNestOriginGuarded(GameWorld* world,RootObject* root,unsigned expected,u64 occurrence,
        GameData* recipe,const char* sourceName,const char* sourceSid) {
    __try {
        environment::NativeNestOrigin origin;
        if (occurrence && nestOriginLive(world,root,recipe,expected,origin.hand) &&
            nestOriginText(recipe->stringID.c_str(),origin.recipeSid,sizeof(origin.recipeSid)) &&
            nestOriginText(sourceName,origin.source,sizeof(origin.source)) &&
            nestOriginText(sourceSid,origin.sourceKey,sizeof(origin.sourceKey))) {
            origin.kind=environment::NATIVE_NEST_FRESH;origin.occurrence=occurrence;
            origin.generation=expected;origin.object=root;origin.recipe=recipe;
            return observeNestOrigin(world,origin);
        }
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}
}
bool recordEnvironmentFreshNestOrigin(GameWorld* world,RootObject* root,unsigned expected,
        u64 occurrence,GameData* recipe,const char* sourceName,const char* sourceSid) {
    const DWORD error=GetLastError();const unsigned csr=_mm_getcsr();bool ok=false;
    try { ok=freshNestOriginGuarded(world,root,expected,occurrence,recipe,sourceName,sourceSid); }
    catch (...) {}
    _mm_setcsr(csr);SetLastError(error);return ok;
}
bool readEnvironmentNestOrigin(GameWorld* world,const unsigned h[5],environment::NativeNestOrigin* out) {
    const DWORD error=GetLastError();const unsigned csr=_mm_getcsr();bool ok=false;
    if (out) *out=environment::NativeNestOrigin();
    try { ok=readNestOriginGuarded(world,h,out); } catch (...) {}
    if (!ok && out) *out=environment::NativeNestOrigin();
    _mm_setcsr(csr);SetLastError(error);return ok;
}
bool nativeNestSetupBodySupported(const void* body,size_t bytes,u64 originalHash) {
    const DWORD lastError=GetLastError();
    bool supported=false;
    __try {
        if (bytes==NEST_DERIVED_SETUP_BYTES && originalHash==NEST_DERIVED_SETUP_ORIGINAL_HASH &&
            nestTraceImage==reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0)) &&
            body==reinterpret_cast<const void*>(nestTraceImage+0x92d300) &&
            InterlockedCompareExchange(&nestDerivedSetupIntegrityReady,0,0)==1 &&
            nestDerivedSetupOriginal) {
            const unsigned char* code=static_cast<const unsigned char*>(body);
            if (ownedNestDerivedSetupJump(code)) {
                u64 hash=14695981039346656037ULL;
                for (unsigned i=0;i<NEST_DERIVED_SETUP_BYTES;++i) {
                    hash^=code[i];hash*=1099511628211ULL;
                }
                supported=hash==nestDerivedSetupPatchedHash;
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    SetLastError(lastError);return supported;
}
namespace {
enum { NEST_GRAPH_ROOT_CAP=4096, NEST_GRAPH_SNAPSHOT_CAP=128 };
struct NestGraphRootRow {
    unsigned hand[5],inside[5],position[3],rotation[4];
    char sid[128],uid[128];
    int floor;
    unsigned buildings,populatedZones,zoneCoverage;
    unsigned inventoryPresent,ownershipPresent,populationPresent,batcherPresent;
};
struct NestGraphRead {
    unsigned expected,rows;
    bool countKnown,shapeValid,typeValid,accessorValid,rowsStable,registryStable;
    bool fault,truncated,overflow;
    const char* reason;
};
// Same exact-image/E9 rule as pinnedNestTraceBody, without per-row pin logs.
// Never follow a detour on the expected leaf, or call these virtual getters.
bool nestGraphLeaf(const ULONG_PTR* table,unsigned slot,unsigned rva,
        const unsigned char* expected,unsigned bytes) {
    const ULONG_PTR image=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
    const IMAGE_DOS_HEADER* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    const IMAGE_NT_HEADERS* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(image+dos->e_lfanew);
    const unsigned imageBytes=nt->OptionalHeader.SizeOfImage;
    ULONG_PTR address=table[slot/sizeof(void*)];
    for (unsigned i=0;i<8 && address!=image+rva;++i) {
        if (address<image || (u64)(address-image)+5>imageBytes) return false;
        const unsigned char* code=reinterpret_cast<const unsigned char*>(address);
        if (*code!=0xe9) return false;
        int displacement=0;memcpy(&displacement,code+1,sizeof(displacement));
        address+=5+displacement;
    }
    return address==image+rva && (u64)rva+bytes<=imageBytes &&
        !memcmp(reinterpret_cast<const void*>(address),expected,bytes);
}
bool nestGraphAccessors() {
    const ULONG_PTR image=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
    const ULONG_PTR* table=reinterpret_cast<const ULONG_PTR*>(image+0x17347b8);
    const unsigned char nullLeaf[]={0x33,0xc0,0xc3};
    const unsigned char thisLeaf[]={0x48,0x8b,0xc1,0xc3};
    unsigned char typeLeaf[]={0xb8,0,0,0,0,0xc3};
    const unsigned type=(unsigned)NEST;memcpy(typeLeaf+1,&type,sizeof(type));
    // Installed nativeNEST inherits these three null-return leaves: there is
    // no SDK NEST UID/inventory/ownership field to guess. A changed override
    // makes the WHOLE observation incomplete, never an invented empty value.
    return nestGraphLeaf(table,0x20,0x9501f0,typeLeaf,sizeof(typeLeaf)) &&
        nestGraphLeaf(table,0x98,0xd1e80,nullLeaf,sizeof(nullLeaf)) &&
        nestGraphLeaf(table,0xb0,0xd1ea0,nullLeaf,sizeof(nullLeaf)) &&
        nestGraphLeaf(table,0x160,0x38fd40,nullLeaf,sizeof(nullLeaf)) &&
        nestGraphLeaf(table,0x268,0x950200,nullLeaf,sizeof(nullLeaf)) &&
        nestGraphLeaf(table,0x270,0x951060,thisLeaf,sizeof(thisLeaf));
}
bool nestGraphText(const std::string& source,char out[128]) {
    const size_t count=source.size();
    if (!count || count>=128) return false;
    const char* bytes=source.data();
    for (size_t i=0;i<count;++i) {
        const unsigned char c=(unsigned char)bytes[i];
        if (c<0x20 || c==0x7f || c=='\'') return false;
    }
    memcpy(out,bytes,count);out[count]=0;return true;
}
bool nestGraphRoot(GameWorld* world,RootObject* candidate,NestGraphRootRow* out,
        NestGraphRead* status) {
    memset(out,0,sizeof(*out));
    const ULONG_PTR image=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
    if (!candidate || *reinterpret_cast<const ULONG_PTR*>(candidate)!=image+0x17347b8) {
        status->typeValid=false;status->reason="root_type";return false;
    }
    TownBase* root=static_cast<TownBase*>(candidate);
    copyHand(root->handle,out->hand);
    if (out->hand[0]!=(unsigned)NEST || root->townType!=TOWN_NEST) {
        status->typeValid=false;status->reason="root_type";return false;
    }
    // Resolve a stack hand, not the root's borrowed handle. No pose, faction,
    // UID, inventory, ownership or serialization getter is invoked here.
    hand native(out->hand[3],out->hand[4],(itemType)out->hand[0],
        out->hand[1],out->hand[2]);
    if (!root->isValid() || native.getTown()!=root || world->getIsInKillList(root)) {
        status->reason="root_handle";return false;
    }
    if (!root->data || (root->data->type!=TOWN && root->data->type!=NEST) ||
        !nestGraphText(root->data->stringID,out->sid)) {
        status->reason="root_sid";return false;
    }
    const Ogre::Vector3 p=root->pos;
    const Ogre::Quaternion q=root->rot;
    if (!_finite(p.x) || !_finite(p.y) || !_finite(p.z) ||
        !_finite(q.x) || !_finite(q.y) || !_finite(q.z) || !_finite(q.w) ||
        (q.x==0 && q.y==0 && q.z==0 && q.w==0)) {
        status->reason="root_pose";return false;
    }
    out->position[0]=nestFloatBits(p.x);out->position[1]=nestFloatBits(p.y);
    out->position[2]=nestFloatBits(p.z);
    // Preserve raw finite quaternion bits; peer comparison normalizes and
    // accepts q/-q without changing native storage or losing XYZ precision.
    out->rotation[0]=nestFloatBits(q.x);out->rotation[1]=nestFloatBits(q.y);
    out->rotation[2]=nestFloatBits(q.z);out->rotation[3]=nestFloatBits(q.w);
    out->floor=root->floorNum;copyHand(root->isInsideBuilding,out->inside);
    if (nativeNullLink(out->inside)) memset(out->inside,0,sizeof(out->inside));
    const size_t buildings=root->buildingsManager.buildingEntities.size();
    const size_t populated=root->populatedZones.size(),coverage=root->myZoneCoverage.size();
    if (buildings>0xffffffffULL || populated>0xffffffffULL || coverage>0xffffffffULL) {
        status->overflow=true;status->reason="dependency_count";return false;
    }
    out->buildings=(unsigned)buildings;out->populatedZones=(unsigned)populated;
    out->zoneCoverage=(unsigned)coverage;
    out->populationPresent=root->population?1u:0u;
    out->batcherPresent=root->nestBatcher?1u:0u;
    return true;
}
void captureNestGraph(GameWorld* world,unsigned observedGeneration,
        NestGraphRootRow* rows,NestGraphRead* status) {
    memset(status,0,sizeof(*status));status->reason="registry_unavailable";
    // Borrowed identities never escape this synchronous read, including the
    // row-pointer fence. Persistent buffers contain copied scalars/strings only.
    RootObject* sources[NEST_GRAPH_ROOT_CAP];
    __try {
        if (!world || world!=::ou || world->gameResetting ||
            !::shou || !::shou->townList || !observedGeneration) {
            status->fault=true;return;
        }
        TownList* list=::shou->townList;
        const lektor<RootObject*>& nests=list->nests;
        const unsigned count=nests.size(),capacity=nests.capacity();
        const lektor<RootObject*>::const_iterator entries=nests.begin();
        status->expected=count;status->countKnown=true;status->reason="registry_shape";
        if (count>capacity || capacity>1048576 || (capacity && !entries) ||
            (!capacity && entries)) { status->fault=true;return; }
        const ULONG_PTR entriesAddress=reinterpret_cast<ULONG_PTR>(entries);
        if (entriesAddress%sizeof(void*) ||
            count>(~static_cast<ULONG_PTR>(0)-entriesAddress)/sizeof(*entries)) {
            status->overflow=true;status->fault=true;
            status->reason="registry_address";return;
        }
        status->shapeValid=true;
        if (count>NEST_GRAPH_ROOT_CAP) {
            status->overflow=true;status->truncated=true;status->reason="root_cap";return;
        }
        status->reason="accessor_shape";
        if (!nestGraphAccessors()) { status->fault=true;return; }
        status->accessorValid=true;status->typeValid=true;
        for (unsigned i=0;i<count;++i) {
            sources[i]=entries[i];
            if (!nestGraphRoot(world,sources[i],rows+i,status)) {
                status->fault=true;return;
            }
            ++status->rows;
        }
        status->reason="registry_changed";
        if (!::shou || ::shou->townList!=list || nests.size()!=count ||
            nests.capacity()!=capacity || nests.begin()!=entries ||
            groundItemIdentityGeneration()!=observedGeneration || world!=::ou ||
            world->gameResetting) return;
        for (unsigned i=0;i<count;++i) {
            NestGraphRootRow after;
            status->reason="row_changed";
            if (entries[i]!=sources[i] || !nestGraphRoot(world,entries[i],&after,status) ||
                memcmp(rows+i,&after,sizeof(after))) return;
        }
        if (!nestGraphAccessors()) {
            status->accessorValid=false;status->fault=true;
            status->reason="accessor_changed";return;
        }
        status->rowsStable=true;status->reason="registry_changed";
        status->registryStable=::shou && ::shou->townList==list &&
            nests.size()==count && nests.capacity()==capacity && nests.begin()==entries &&
            groundItemIdentityGeneration()==observedGeneration && world==::ou &&
            !world->gameResetting;
        if (status->registryStable) status->reason="ok";
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        status->fault=true;status->reason="native_read_fault";
    }
}
void nestGraphPhase(const char* phase,char out[48]) {
    unsigned i=0;
    if (phase) for (;i<47 && phase[i];++i) {
        const char c=phase[i];
        out[i]=(c>='a' && c<='z') || (c>='A' && c<='Z') ||
            (c>='0' && c<='9') || c=='_' || c=='-' || c=='.'?c:'_';
    }
    out[i]=0;if (!i) strcpy(out,"unknown");
}
// Render-registry membership only: these process-local hands are not peer IDs.
enum { NEST_CHILD_CAP=4096, NEST_CHILD_SNAPSHOT_CAP=32 };
typedef ogre_unordered_map<Building*,TownBuildingsManager::BuildingInfo>::type NestChildMap;
struct NestChildRow {
    unsigned hand[5],town[5],inside[5],position[3],rotation[4],entityCounts[4];
    unsigned keyRead,handleMatch,valid,destroyed,kill,managerMatch;
    unsigned abiRead,typeRead,sidRead,uidRead,poseRead,entityShape,readFault;
    const char* lookupFailure;
    unsigned zoneContentRead,zoneLoaded,zoneActive;
    environment::NativeNestBinding parentOrigin;
    unsigned parentOriginKnown,parentOriginRootMatch;
    int floor,validKey;
    char sid[128],uid[128];
};
struct NestChildRoot {
    NestGraphRootRow identity;
    unsigned expected,first;
};
struct NestChildRead {
    unsigned roots,rootRows,expected,rows;
    bool stable,fault,truncated,overflow,invalid;
    const char* reason;
};
// Capture-exclusive scratch is scrubbed on every synchronous exit; borrowed
// identities/shapes never survive capture or enter the reporting buffers.
struct NestChildFence {
    Building* key;
    const TownBuildingsManager::BuildingInfo* info;
    ULONG_PTR arrays[4][3];
};
bool nestChildText(const std::string& text,char out[128],bool allowEmpty) {
    const size_t size=text.size(),capacity=text.capacity();
    if (sizeof(std::string)!=0x28 || size>capacity || capacity>1048576 ||
        (!size && !allowEmpty)) return false;
    if (!size) { out[0]=0;return true; }
    return nestGraphText(text,out);
}
// Diagnose the original resolver's first failing boundary, not a replacement
// lookup. Unloaded rendering-map entries remain invalid for graph authority.
const char* nestChildLookupFailure(const hand& query,NestChildRow* row) {
    const intptr_t image=reinterpret_cast<intptr_t>(GetModuleHandleW(0));
    intptr_t resolver=KenshiLib::GetRealAddress("?getBuilding@hand@@QEBAPEAVBuilding@@XZ");
    intptr_t dispatcher=image+0x3d62c;
    if (!pinnedNestTraceBody(&resolver,0x791d70,24,0xa18f46f01d0b91fcULL) ||
        !pinnedNestTraceBody(&dispatcher,0x9f8050,86,0x0fadbc8625b2c9d2ULL) ||
        offsetof(HandleListBase,objects)!=8 || offsetof(HandleListBase,maxSize)!=0x10)
        return "resolver_abi";
    const ZoneMapHandleContainerList* zones=
        reinterpret_cast<const ZoneMapHandleContainerList*>(image+0x2132f50);
    const ULONG_PTR* table=*reinterpret_cast<const ULONG_PTR* const*>(zones);
    intptr_t getter=static_cast<intptr_t>(table[0x20/sizeof(void*)]);
    const unsigned char indexLeaf[]={0x8b,0x42,0x0c,0xc3};
    const unsigned char serialLeaf[]={0x41,0x8b,0x48,0x10,0x39,0x4a,0x10,0x0f,0x94,0xc0,0xc3};
    if (reinterpret_cast<intptr_t>(table)!=image+0x171f828 ||
        !pinnedNestTraceBody(&getter,0x336c20,137,0x3f98d138af00faa2ULL) ||
        !nestGraphLeaf(table,0x50,0x8794d0,indexLeaf,sizeof(indexLeaf)) ||
        !nestGraphLeaf(table,0x60,0x8794e0,serialLeaf,sizeof(serialLeaf))) return "zone_list_abi";
    if (!zones->objects || zones->maxSize>1048576 ||
        reinterpret_cast<ULONG_PTR>(zones->objects)%sizeof(void*)) return "zone_list_shape";
    if (query.container>=zones->maxSize) return "zone_index_outside";
    const RootObjectBase* slot=zones->objects[query.container];
    if (!slot) return "zone_slot_empty";
    if (slot==*reinterpret_cast<RootObjectBase* const*>(image+0x2132f10))
        return "zone_slot_unloaded";
    if (slot->handle.containerSerial!=query.containerSerial) return "zone_serial_mismatch";
    if (slot->validKey!=123456) return "zone_dummy_invalid";
    return nativeNestChildZoneContent(slot,&row->zoneContentRead,&row->zoneLoaded,&row->zoneActive);
}
bool nestChildRow(GameWorld* world,TownBase* root,const NestGraphRootRow& rootIdentity,
        Building* building,const TownBuildingsManager::BuildingInfo* info,NestChildRow* row,
        NestChildFence* fence) {
    memset(row,0,sizeof(*row));memset(fence,0,sizeof(*fence));
    row->lookupFailure="not_read";
    fence->key=building;fence->info=info;
    __try {
        // FastArray's SDK layout is data,size,capacity; copy it, never construct
        // an owning array or call a native container mutator.
        bool shape=true;
        for (unsigned i=0;i<4;++i) {
            if (sizeof(info->entities[i])!=sizeof(fence->arrays[i])) return false;
            memcpy(fence->arrays[i],&info->entities[i],sizeof(fence->arrays[i]));
            const ULONG_PTR data=fence->arrays[i][0],size=fence->arrays[i][1],
                capacity=fence->arrays[i][2];
            if (size>capacity || capacity>1048576 || (capacity && !data) ||
                (!capacity && data) || data%sizeof(void*) ||
                capacity>(~static_cast<ULONG_PTR>(0)-data)/sizeof(void*)) shape=false;
            if (size>0xffffffffULL) shape=false;
            else row->entityCounts[i]=(unsigned)size;
        }
        row->entityShape=shape?1u:0u;
        if (!building) return false;
        // Verify the native UID accessor's exact leaf but NEVER invoke it.
        // This pins the actual derived object's Building instanceID at +0x100.
        const ULONG_PTR* table=*reinterpret_cast<const ULONG_PTR* const*>(building);
        const unsigned char uidLeaf[]={0x48,0x8d,0x81,0x00,0x01,0x00,0x00,0xc3};
        if (offsetof(Building,instanceID)!=0x100 || offsetof(InstanceID,uid)!=0 ||
            offsetof(Building,destroyed)!=0x1a1 || offsetof(Building,_town)!=0x1d0 ||
            offsetof(Building,buildingsManager)!=0x1f8 ||
            offsetof(RootObjectBase,validKey)!=8 || offsetof(RootObjectBase,handle)!=0x58 ||
            offsetof(RootObjectBase,pos)!=0x48 || offsetof(RootObject,floorNum)!=0xa4 ||
            offsetof(RootObject,isInsideBuilding)!=0x80 || offsetof(RootObject,rot)!=0xb0 ||
            offsetof(RootObjectBase,data)!=0x40 || sizeof(std::string)!=0x28 ||
            offsetof(hand,type)!=8 || offsetof(hand,container)!=0xc ||
            offsetof(hand,containerSerial)!=0x10 || offsetof(hand,index)!=0x14 ||
            offsetof(hand,serial)!=0x18 || sizeof(hand)!=0x20 ||
            !nestGraphLeaf(table,0xb0,0xf6b70,uidLeaf,sizeof(uidLeaf))) return false;
        row->abiRead=1;
        copyHand(building->handle,row->hand);row->keyRead=1;
        row->validKey=building->validKey;row->valid=row->validKey==123456?1u:0u;
        row->destroyed=building->destroyed?1u:0u;
        row->kill=world->getIsInKillList(building)?1u:0u;
        row->managerMatch=building->buildingsManager==&root->buildingsManager?1u:0u;
        copyHand(building->_town,row->town);
        copyHand(building->isInsideBuilding,row->inside);row->floor=building->floorNum;
        row->typeRead=row->hand[0]==(unsigned)BUILDING && building->data &&
            building->data->type==BUILDING?1u:0u;
        if (row->typeRead) {
            row->sidRead=nestChildText(building->data->stringID,row->sid,false)?1u:0u;
            row->uidRead=nestChildText(building->instanceID.uid,row->uid,true)?1u:0u;
            // Native handle methods may cache resolution: only a stack copy
            // participates, never the borrowed Building::handle.
            hand query(row->hand[3],row->hand[4],(itemType)row->hand[0],
                row->hand[1],row->hand[2]);
            Building* resolved=query.getBuilding();
            row->handleMatch=resolved==building?1u:0u;
            row->lookupFailure=row->handleMatch?"matched":
                (resolved?"other_building":nestChildLookupFailure(query,row));
        }
        const Ogre::Vector3 p=building->pos;
        const Ogre::Quaternion q=building->rot;
        row->position[0]=nestFloatBits(p.x);row->position[1]=nestFloatBits(p.y);
        row->position[2]=nestFloatBits(p.z);
        row->rotation[0]=nestFloatBits(q.x);row->rotation[1]=nestFloatBits(q.y);
        row->rotation[2]=nestFloatBits(q.z);row->rotation[3]=nestFloatBits(q.w);
        row->poseRead=_finite(p.x) && _finite(p.y) && _finite(p.z) &&
            _finite(q.x) && _finite(q.y) && _finite(q.z) && _finite(q.w) &&
            (q.x!=0 || q.y!=0 || q.z!=0 || q.w!=0)?1u:0u;
        // Only the original native Building birth chain supplies historical
        // parent source. Resolve inside both bounded read passes, never during
        // reporting or by inferring ancestry from the current town alone.
        if (row->keyRead && row->handleMatch && row->valid && !row->destroyed &&
            !row->kill && row->managerMatch && row->typeRead &&
            !memcmp(row->town,rootIdentity.hand,sizeof(row->town))) {
            environment::NativeNestBinding binding;
            if (readProceduralNestChildBinding(building,&binding) &&
                binding.object==root && binding.generation==groundItemIdentityGeneration() &&
                !memcmp(binding.hand,rootIdentity.hand,sizeof(binding.hand))) {
                // Copy members into the zeroed row so whole-row memcmp also
                // fences the binding without relying on returned struct padding.
                row->parentOrigin.token=binding.token;
                row->parentOrigin.occurrence=binding.occurrence;
                row->parentOrigin.generation=binding.generation;
                memcpy(row->parentOrigin.hand,binding.hand,sizeof(binding.hand));
                row->parentOrigin.object=binding.object;
                row->parentOrigin.recipe=binding.recipe;
                row->parentOrigin.kind=binding.kind;
                row->parentOriginKnown=1;row->parentOriginRootMatch=1;
            }
        }
        return row->keyRead && row->handleMatch && row->valid && !row->destroyed &&
            !row->kill && row->managerMatch && row->typeRead && row->sidRead &&
            row->uidRead && row->poseRead && row->entityShape;
    } __except(EXCEPTION_EXECUTE_HANDLER) { row->readFault=1;return false; }
}
void captureNestChildren(GameWorld* world,unsigned epoch,NestChildRoot* roots,
        NestChildRow* rows,NestChildRead* read) {
    memset(read,0,sizeof(*read));read->reason="registry_unavailable";
    struct Scratch {
        RootObject* sources[NEST_GRAPH_ROOT_CAP];
        size_t buckets[NEST_GRAPH_ROOT_CAP];
        NestChildFence fences[NEST_CHILD_CAP];
    };
    static Scratch scratch;
    static volatile LONG leased=0;
    if (InterlockedCompareExchange(&leased,1,0)!=0) {
        read->fault=true;read->reason="capture_busy";return;
    }
    RootObject** sources=scratch.sources;
    size_t* buckets=scratch.buckets;
    NestChildFence* fences=scratch.fences;
    // Avoid ~512KiB of scratch on the native executable's 1MiB stack.
    __try {
    __try { // Native read faults are reported before the outer lease cleanup.
        if (!world || world!=::ou || world->gameResetting || !epoch ||
            epoch!=groundItemIdentityGeneration() || !::shou || !::shou->townList) {
            read->fault=true;return;
        }
        TownList* list=::shou->townList;
        const lektor<RootObject*>& registry=list->nests;
        const unsigned count=registry.size(),capacity=registry.capacity();
        const lektor<RootObject*>::const_iterator entries=registry.begin();
        read->roots=count;read->reason="registry_shape";
        const ULONG_PTR address=reinterpret_cast<ULONG_PTR>(entries);
        if (count>capacity || capacity>1048576 || (capacity && !entries) ||
            (!capacity && entries) || address%sizeof(void*) ||
            capacity>(~static_cast<ULONG_PTR>(0)-address)/sizeof(*entries)) {
            read->fault=true;return;
        }
        if (count>NEST_GRAPH_ROOT_CAP) {
            read->truncated=true;read->overflow=true;read->reason="root_cap";return;
        }
        if (!nestGraphAccessors()) { read->fault=true;read->reason="root_abi";return; }
        // First pass copies EVERY map key, including failed/invalid entries.
        for (unsigned i=0;i<count;++i) {
            NestChildRoot& r=roots[i];memset(&r,0,sizeof(r));
            sources[i]=entries[i];r.first=read->rows;
            NestGraphRead rootRead={};
            if (!nestGraphRoot(world,sources[i],&r.identity,&rootRead)) {
                read->fault=true;read->reason=rootRead.reason;return;
            }
            TownBase* root=static_cast<TownBase*>(sources[i]);
            const NestChildMap& map=root->buildingsManager.buildingEntities;
            const size_t size=map.size();buckets[i]=map.bucket_count();
            r.expected=r.identity.buildings;++read->rootRows;
            if (size!=r.expected || (size && !buckets[i]) || buckets[i]>1048576 ||
                root->buildingsManager.town!=root) {
                read->fault=true;read->reason="map_shape";return;
            }
            if (r.expected>0xffffffffu-read->expected) {
                read->overflow=true;read->reason="child_count_overflow";return;
            }
            read->expected+=r.expected;
            unsigned slot=0;
            for (NestChildMap::const_iterator it=map.begin();it!=map.end();++it) {
                if (slot>=r.expected) { read->fault=true;read->reason="map_count";return; }
                if (read->rows==NEST_CHILD_CAP) {
                    read->truncated=true;read->overflow=true;read->reason="child_cap";break;
                }
                const unsigned index=read->rows++;
                if (!nestChildRow(world,root,r.identity,it->first,&it->second,rows+index,fences+index))
                    read->invalid=true;
                if (rows[index].readFault) read->fault=true;
                ++slot;
            }
            if (!read->truncated && slot!=r.expected) {
                read->fault=true;read->reason="map_count";return;
            }
        }
        if (read->truncated) return;
        read->reason="registry_changed";
        if (!::shou || ::shou->townList!=list || registry.size()!=count ||
            registry.capacity()!=capacity || registry.begin()!=entries ||
            world!=::ou || world->gameResetting || epoch!=groundItemIdentityGeneration()) return;
        // Second pass fences root identity, map size/buckets/order, key and
        // mapped-value addresses, raw array shapes and every copied row field.
        for (unsigned i=0;i<count;++i) {
            NestGraphRootRow after;NestGraphRead rootRead={};
            if (entries[i]!=sources[i] ||
                !nestGraphRoot(world,entries[i],&after,&rootRead) ||
                memcmp(&after,&roots[i].identity,sizeof(after))) {
                read->reason="root_changed";return;
            }
            TownBase* root=static_cast<TownBase*>(sources[i]);
            const NestChildMap& map=root->buildingsManager.buildingEntities;
            read->reason="map_changed";
            if (map.size()!=roots[i].expected || map.bucket_count()!=buckets[i] ||
                root->buildingsManager.town!=root) return;
            unsigned slot=0;
            for (NestChildMap::const_iterator it=map.begin();it!=map.end();++it,++slot) {
                if (slot>=roots[i].expected) return;
                const unsigned index=roots[i].first+slot;
                NestChildRow row;NestChildFence fence;
                const bool valid=nestChildRow(world,root,roots[i].identity,it->first,&it->second,&row,&fence);
                if (!valid) read->invalid=true;
                if (row.readFault) read->fault=true;
                read->reason="child_changed";
                if (memcmp(&row,rows+index,sizeof(row)) ||
                    memcmp(&fence,fences+index,sizeof(fence))) return;
            }
            if (slot!=roots[i].expected || map.size()!=roots[i].expected ||
                map.bucket_count()!=buckets[i]) return;
        }
        read->reason="closing_fence";
        read->stable=::shou && ::shou->townList==list && world==::ou &&
            !world->gameResetting && epoch==groundItemIdentityGeneration() &&
            registry.size()==count && registry.capacity()==capacity &&
            registry.begin()==entries && nestGraphAccessors();
        if (read->stable) for (unsigned i=0;i<count;++i)
            if (entries[i]!=sources[i]) { read->stable=false;return; }
        if (read->stable) read->reason=read->invalid?"child_field_or_membership":"ok";
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        read->fault=true;read->reason="native_read_fault";
    }
    } __finally {
        SecureZeroMemory(&scratch,sizeof(scratch));
        InterlockedExchange(&leased,0);
    }
}
void traceNestChildren(GameWorld* world) {
    static ULONGLONG lastSample=0;
    static unsigned observed=0,reports=0;
    static u64 event=0;
    static bool sampled=false;
    static NestChildRoot roots[NEST_GRAPH_ROOT_CAP];
    static NestChildRow rows[NEST_CHILD_CAP];
    const ULONGLONG now=GetTickCount64();
    if (sampled && now-lastSample<10000) return;
    lastSample=now;sampled=true;
    char enabled[4]={0};
    if (GetEnvironmentVariableA("KENSHICOOP_ENV_NEST_CHILD_TRACE",enabled,
        sizeof(enabled))!=1 || enabled[0]!='1') return;
    const unsigned epoch=groundItemIdentityGeneration();
    if (epoch!=observed) { observed=epoch;reports=0; }
    if (reports>=NEST_CHILD_SNAPSHOT_CAP) return;
    ++reports;++event;
    NestChildRead read;captureNestChildren(world,epoch,roots,rows,&read);
    if (reports==NEST_CHILD_SNAPSHOT_CAP) {
        read.truncated=true;read.reason="snapshot_cap";
    }
    char line[1536];
    _snprintf(line,sizeof(line)-1,
        "[environment-native] NEST-CHILD-BEGIN observeOnly=1 event=%I64u generation=%u "
        "roots=%u expected=%u graphComplete=0 authority=none",
        event,epoch,read.roots,read.expected);
    line[sizeof(line)-1]=0;coop::logLine(line);
    for (unsigned i=0;i<read.rootRows;++i) {
        const NestChildRoot& r=roots[i];
        _snprintf(line,sizeof(line)-1,
            "[environment-native] NEST-CHILD-ROOT event=%I64u generation=%u rootSlot=%u "
            "expected=%u sid='%s' posBits=%08x,%08x,%08x",
            event,epoch,i,r.expected,r.identity.sid,r.identity.position[0],
            r.identity.position[1],r.identity.position[2]);
        line[sizeof(line)-1]=0;coop::logLine(line);
        const unsigned available=r.first<read.rows?read.rows-r.first:0;
        const unsigned count=r.expected<available?r.expected:available;
        for (unsigned j=0;j<count;++j) {
            const NestChildRow& c=rows[r.first+j];
            _snprintf(line,sizeof(line)-1,
                "[environment-native] NEST-CHILD-ROW event=%I64u generation=%u rootSlot=%u "
                "entrySlot=%u keyRead=%u handleMatch=%u hand=%u,%u,%u,%u,%u sid='%s' uid='%s' "
                "posBits=%08x,%08x,%08x rotBits=%08x,%08x,%08x,%08x floor=%d "
                "town=%u,%u,%u,%u,%u inside=%u,%u,%u,%u,%u valid=%u destroyed=%u kill=%u "
                "managerMatch=%u entityCounts=%u,%u,%u,%u rawValidKey=%d typeRead=%u "
                "sidRead=%u uidRead=%u poseRead=%u entityShape=%u abiRead=%u readFault=%u "
                "lookupFailure=%s zoneContentRead=%u zoneLoaded=%u zoneActive=%u "
                "parentOriginKnown=%u parentOriginToken=%I64u parentOriginOccurrence=%I64u "
                "parentOriginKind=%u parentOriginGeneration=%u parentOriginRootMatch=%u",
                event,epoch,i,j,c.keyRead,c.handleMatch,c.hand[0],c.hand[1],c.hand[2],
                c.hand[3],c.hand[4],c.sid,c.uid,c.position[0],c.position[1],c.position[2],
                c.rotation[0],c.rotation[1],c.rotation[2],c.rotation[3],c.floor,
                c.town[0],c.town[1],c.town[2],c.town[3],c.town[4],
                c.inside[0],c.inside[1],c.inside[2],c.inside[3],c.inside[4],
                c.valid,c.destroyed,c.kill,c.managerMatch,c.entityCounts[0],c.entityCounts[1],
                c.entityCounts[2],c.entityCounts[3],c.validKey,c.typeRead,c.sidRead,c.uidRead,
                c.poseRead,c.entityShape,c.abiRead,c.readFault,c.lookupFailure,
                c.zoneContentRead,c.zoneLoaded,c.zoneActive,c.parentOriginKnown,
                c.parentOrigin.token,c.parentOrigin.occurrence,(unsigned)c.parentOrigin.kind,
                c.parentOrigin.generation,c.parentOriginRootMatch);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
    }
    const bool complete=read.stable && !read.fault && !read.invalid &&
        !read.truncated && !read.overflow && read.rootRows==read.roots &&
        read.rows==read.expected;
    _snprintf(line,sizeof(line)-1,
        "[environment-native] NEST-CHILD-END event=%I64u generation=%u roots=%u rows=%u "
        "complete=%u stable=%u fault=%u truncated=%u graphComplete=0 authority=none "
        "overflow=%u invalid=%u reason=%s",
        event,epoch,read.rootRows,read.rows,complete?1u:0u,read.stable?1u:0u,
        read.fault?1u:0u,read.truncated?1u:0u,read.overflow?1u:0u,read.invalid?1u:0u,
        read.reason);
    line[sizeof(line)-1]=0;coop::logLine(line);
}
}
void traceNativeEnvironmentNestRegistry(GameWorld* world,const char* phase) {
    const DWORD lastError=GetLastError();
    const unsigned int mxcsr=_mm_getcsr();
    traceNestChildren(world);
    static unsigned observedGeneration=0,reports=0;
    static u64 event=0;
    static ULONGLONG lastSample=0,lastReport=0;
    static bool sampled=false,reported=false;
    static NestGraphRootRow current[NEST_GRAPH_ROOT_CAP],previous[NEST_GRAPH_ROOT_CAP];
    static NestGraphRead previousRead={};
    static char previousPhase[48]={};
    const ULONGLONG now=GetTickCount64();
    // Even epoch changes cannot produce a faster-than-2s observation stream.
    if (sampled && now-lastSample<2000) { _mm_setcsr(mxcsr);SetLastError(lastError);return; }
    lastSample=now;sampled=true;
    if (!nativeNestTraceEnabled()) { _mm_setcsr(mxcsr);SetLastError(lastError);return; }
    const unsigned nativeGeneration=groundItemIdentityGeneration();
    if (nativeGeneration!=observedGeneration) {
        observedGeneration=nativeGeneration;reports=0;reported=false;
    }
    if (reports>=NEST_GRAPH_SNAPSHOT_CAP) { _mm_setcsr(mxcsr);SetLastError(lastError);return; }
    char label[48];nestGraphPhase(phase,label);
    NestGraphRead read;
    captureNestGraph(world,nativeGeneration,current,&read);
    const bool changed=!reported || strcmp(label,previousPhase) ||
        memcmp(&read,&previousRead,sizeof(read)) ||
        memcmp(current,previous,sizeof(current[0])*read.rows);
    if (!changed && now-lastReport<10000) { _mm_setcsr(mxcsr);SetLastError(lastError);return; }
    ++reports;++event;lastReport=now;reported=true;
    previousRead=read;strcpy(previousPhase,label);
    memcpy(previous,current,sizeof(current[0])*read.rows);
    // The final permitted snapshot explicitly revokes continuing completeness;
    // do not silently let the comparator treat the last registry as current.
    if (reports==NEST_GRAPH_SNAPSHOT_CAP) { read.truncated=true;read.reason="snapshot_cap"; }
    char line[1536];_snprintf(line,sizeof(line)-1,
        "[environment-native] NEST-GRAPH-BEGIN observeOnly=1 event=%I64u generation=%u "
        "phase=%s registryCount=%u graphComplete=0 authority=none",
        event,nativeGeneration,label,read.expected);
    line[sizeof(line)-1]=0;coop::logLine(line);
    for (unsigned i=0;i<read.rows;++i) {
        const NestGraphRootRow& r=current[i];
        _snprintf(line,sizeof(line)-1,
            "[environment-native] NEST-GRAPH-ROOT event=%I64u generation=%u slot=%u "
            "hand=%u,%u,%u,%u,%u sid='%s' uid='%s' posBits=%08x,%08x,%08x "
            "rotBits=%08x,%08x,%08x,%08x floor=%d inside=%u,%u,%u,%u,%u "
            "buildings=%u populatedZones=%u zoneCoverage=%u inventoryPresent=%u "
            "ownershipPresent=%u populationPresent=%u batcherPresent=%u",
            event,nativeGeneration,i,r.hand[0],r.hand[1],r.hand[2],r.hand[3],r.hand[4],
            r.sid,r.uid,r.position[0],r.position[1],r.position[2],
            r.rotation[0],r.rotation[1],r.rotation[2],r.rotation[3],r.floor,
            r.inside[0],r.inside[1],r.inside[2],r.inside[3],r.inside[4],
            r.buildings,r.populatedZones,r.zoneCoverage,r.inventoryPresent,
            r.ownershipPresent,r.populationPresent,r.batcherPresent);
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
    _snprintf(line,sizeof(line)-1,
        "[environment-native] NEST-GRAPH-END event=%I64u generation=%u expected=%u rows=%u "
        "registryReadStable=%u fault=%u truncated=%u countKnown=%u shapeValid=%u "
        "typeValid=%u accessorValid=%u rowsStable=%u overflow=%u reason=%s "
        "graphComplete=0 authority=none",
        event,nativeGeneration,read.expected,read.rows,read.registryStable?1u:0u,
        read.fault?1u:0u,read.truncated?1u:0u,read.countKnown?1u:0u,
        read.shapeValid?1u:0u,read.typeValid?1u:0u,read.accessorValid?1u:0u,
        read.rowsStable?1u:0u,read.overflow?1u:0u,read.reason);
    line[sizeof(line)-1]=0;coop::logLine(line);_mm_setcsr(mxcsr);SetLastError(lastError);
}
#endif

#ifdef KENSHICOOP_HARNESS
void traceNativeEnvironmentNestsBeforeSave(GameWorld* world) {
    if (!world || !nativeNestTraceEnabled()) return;
    __try {
        traceNativeBootstrapZoneFrontier(world);
        if (!::shou || !::shou->townList) return;
        TownList* list=::shou->townList;
        const lektor<RootObject*>& nests=list->nests;
        const unsigned count=nests.size(),capacity=nests.capacity();
        if (count>4096 || count>capacity || (count && !nests.valid())) return;
        traceNativeNestRegistry(world,0,"before-bootstrap-save",list,nests,count,
            capacity,nests.begin());
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[environment-native] NEST-PRE-SAVE observeOnly=1 complete=0 fault=1");
    }
}

bool installEnvironmentItemTraceHooks() {
    InitOnceExecuteOnce(&traceSelectorOnce,initializeTraceSelector,0,0);
    // Unlike full ENV's legacy tracing, observation-only requires an explicit exact SID.
    if (traceSelectorState!=1) return true;
    if (!lockReady) { InitializeCriticalSection(&recordsLock);lockReady=true; }
    const intptr_t activation=KenshiLib::GetRealAddress(static_cast<void (Item::*)(bool,const Ogre::Vector3&,const Ogre::Quaternion&,bool,YesNoMaybe,bool)>(&Item::_NV_activate));
    const bool activating=hook(activation,(void*)&activateHook,(void**)&activateOriginal);
    const intptr_t bareActivation=KenshiLib::GetRealAddress(static_cast<void (Item::*)(bool,YesNoMaybe)>(&Item::_NV_activate));
    const bool bareActivating=hook(bareActivation,(void*)&bareActivateHook,(void**)&bareActivateOriginal);
    const bool tracing=installRawItemLoadTraceHook();
    char line[448];_snprintf(line,sizeof(line)-1,
        "[environment-native] TRACE-HOOKS activationInstalled=%d activationLiveRva=%Ix bareActivationInstalled=%d bareActivationLiveRva=%Ix rawLoadInstalled=%d observeOnly=1 authority=none interactionHooks=0 cap=128 sid='%s'",
        activating?1:0,activation?activation-reinterpret_cast<intptr_t>(GetModuleHandleW(0)):0,
        bareActivating?1:0,bareActivation?bareActivation-reinterpret_cast<intptr_t>(GetModuleHandleW(0)):0,tracing?1:0,traceSelector);
    line[sizeof(line)-1]=0;coop::logLine(line);
    traceHooksReady=activating && bareActivating && tracing;
    return traceHooksReady;
}
bool environmentItemTraceHooksReady() { return traceHooksReady; }
#endif
#ifdef KENSHICOOP_HARNESS
static void logNativeEnvironmentObservation(const char* line) {
    try { coop::logLine(line); } catch (...) {}
}
#endif
#ifdef KENSHICOOP_HARNESS
u32 environmentCaptureFailureTag() {
    return captureFailureObservation?captureFailureObservation->tag:0;
}
bool claimEnvironmentCaptureWitnessFailure() {
    if (!environmentCaptureFailureTag() || captureFailureObservation->witnessFailure) return false;
    captureFailureObservation->witnessFailure=true;return true;
}
const char* environmentGroupChildReadFailure(unsigned int* exception) {
    if (exception) *exception=captureFailureObservation?captureFailureObservation->childReadException:0;
    return captureFailureObservation && captureFailureObservation->childReadStage?
        captureFailureObservation->childReadStage:"child.unobserved";
}
#define CHILD_READ_TEST(stage,test) \
    ((environmentCaptureFailureTag()?(captureFailureObservation->childReadStage=stage,0):0),(test))
#else
#define CHILD_READ_TEST(stage,test) (test)
#endif
bool readEnvironmentGroupChildState(Item* item,NativeEnvironmentGroupChildState* out) {
#ifdef KENSHICOOP_HARNESS
    if (environmentCaptureFailureTag()) {
        captureFailureObservation->childReadStage="child.output_null";captureFailureObservation->childReadException=0;
    }
#endif
    if (!out) return false;
    memset(out,0,sizeof(*out));
    __try {
        NativeEnvironmentGroupChildState value={};
        GroundItemIdentityRow row;
        if (CHILD_READ_TEST("child.item_null",!item) ||
            CHILD_READ_TEST("child.hand_unreadable",!readObjectHand(item,value.hand)) ||
            CHILD_READ_TEST("child.hand_resolves_elsewhere",resolveObjectByHand(value.hand)!=item) ||
            CHILD_READ_TEST("child.hand_not_item",value.hand[0]!=(unsigned int)ITEM) ||
            CHILD_READ_TEST("child.data_type_not_item",item->getDataType()!=ITEM) ||
            CHILD_READ_TEST("child.type_not_item",!item->typeIsAnItem()) ||
            CHILD_READ_TEST("child.player_owner",item->owner && item->owner->isPlayer) ||
            CHILD_READ_TEST("child.identity_unreadable",!readGroundItemIdentity(value.hand,&row)) ||
            CHILD_READ_TEST("child.identity_truncated",row.identityTruncated) ||
            CHILD_READ_TEST("child.identity_type_not_item",row.item.itemType!=(u32)ITEM) ||
            CHILD_READ_TEST("child.identity_equipped",row.item.equipped) ||
            CHILD_READ_TEST("child.identity_locked",row.item.locked) ||
            CHILD_READ_TEST("child.has_inventory",item->getInventory()!=0) ||
            CHILD_READ_TEST("child.is_equipped",item->isEquipped) ||
            CHILD_READ_TEST("child.inventory_owner_present",!item->getInventoryWeAreIn().isNull())) return false;
        // A newly native-loaded child need not have its physical callback yet.
        // This reads state only; the separate mutation guard still requires a
        // physical current member and independently observed group provenance.
#ifdef KENSHICOOP_HARNESS
        if (environmentCaptureFailureTag()) captureFailureObservation->childReadStage="child.native_scalars";
#endif
        readNativeItemScalars(item,row,&value.state);
        memcpy(value.parent,row.insideBuilding,sizeof(value.parent));
        memcpy(value.owner,row.properOwner,sizeof(value.owner));
#ifdef KENSHICOOP_HARNESS
        if (environmentCaptureFailureTag()) captureFailureObservation->childReadStage="child.persistent_owner";
#endif
        copyHand(item->persistant,value.persistent);
        if (CHILD_READ_TEST("child.state_invalid",!environment::valid(value.state))) return false;
#ifdef KENSHICOOP_HARNESS
        // Observe representation differences without changing either native state
        // or the canonical wire descriptor consumed by authority checks.
        static unsigned rotationWitnesses=0;
        if (rotationWitnesses<8) {
            const Ogre::Quaternion raw=item->getOrientation();
            if (raw.w!=value.state.rotationW || raw.x!=value.state.rotationX ||
                raw.y!=value.state.rotationY || raw.z!=value.state.rotationZ) {
                ++rotationWitnesses;char line[768];_snprintf(line,sizeof(line)-1,
                    "[environment-native] GROUP-ROTATION-REPRESENTATION observeOnly=1 sample=%u cap=8 hand=%u,%u,%u,%u,%u sid='%.127s' physical=%d raw=%.9g,%.9g,%.9g,%.9g canonical=%.9g,%.9g,%.9g,%.9g parent=%u,%u,%u,%u,%u admission=unchanged",
                    rotationWitnesses,value.hand[0],value.hand[1],value.hand[2],value.hand[3],value.hand[4],
                    row.item.stringID,item->isPhysical()?1:0,raw.w,raw.x,raw.y,raw.z,
                    value.state.rotationW,value.state.rotationX,value.state.rotationY,value.state.rotationZ,
                    value.parent[0],value.parent[1],value.parent[2],value.parent[3],value.parent[4]);
                line[sizeof(line)-1]=0;
                logNativeEnvironmentObservation(line);
            }
        }
#endif
        *out=value;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
#ifdef KENSHICOOP_HARNESS
        if (environmentCaptureFailureTag()) captureFailureObservation->childReadException=GetExceptionCode();
#endif
        return false;
    }
}
#undef CHILD_READ_TEST
static bool observedGroupGuardFailure(const char* stage,const NativeEnvironmentGroupSource& source,bool mutation,
        const unsigned int* child,const unsigned int* link) {
    lastGroupGuardStage=stage;
#ifdef KENSHICOOP_HARNESS
    static volatile LONG rows=0;
    if (InterlockedCompareExchange(&rows,0,0)<128) {
        const LONG row=InterlockedIncrement(&rows);
        if (row<=128) {
            static const unsigned int absent[5]={0};
            if (!child) child=absent;if (!link) link=absent;
            char line[896];_snprintf(line,sizeof(line)-1,
                "[environment-native] GROUP-GUARD-FAIL observeOnly=1 stage=%s mutation=%d event=%ld cap=128 generation=%u groupHand=%u,%u,%u,%u,%u source='%.127s' instance='%.127s' childHand=%u,%u,%u,%u,%u linkHand=%u,%u,%u,%u,%u admission=unchanged ack=0",
                stage,mutation?1:0,row,source.identityGeneration,
                source.groupHand[0],source.groupHand[1],source.groupHand[2],source.groupHand[3],source.groupHand[4],
                source.sourceName,source.instanceID,
                child[0],child[1],child[2],child[3],child[4],link[0],link[1],link[2],link[3],link[4]);
            line[sizeof(line)-1]=0;
            try { coop::logLine(line); } catch (...) {} // Witnesses cannot change admission.
        }
    }
#endif
    return false;
}
static bool observedGroupChildSafe(GameWorld* world,const NativeEnvironmentGroupSource& source,
        const unsigned int childHand[5],bool mutation) {
    if (!world || !childHand || !source.complete ||
#ifdef KENSHICOOP_HARNESS
        (!hooksReady && !traceHooksReady) ||
#else
        !hooksReady ||
#endif
        source.identityGeneration!=groundItemIdentityGeneration())
        return observedGroupGuardFailure("entry_world_hand_source_hooks_or_generation",source,mutation);
    __try {
        hand h(source.groupHand[3],source.groupHand[4],(itemType)source.groupHand[0],source.groupHand[1],source.groupHand[2]);
        RootObjectBase* group=h.getRootObjectBase();
        NativeEnvironmentGroupSource observed;
        if (!group || !readNativeEnvironmentGroupSource(group,&observed) ||
            memcmp(&observed,&source,sizeof(source)))
            return observedGroupGuardFailure("source_changed",source,mutation);
        if (group->owner && group->owner->isPlayer)
            return observedGroupGuardFailure("player_owner",source,mutation);
        if (!world->theFactory || !world->theFactory->todoList.empty())
            return observedGroupGuardFailure("factory_pending",source,mutation);
        if (!world->sysMessageList.empty())
            return observedGroupGuardFailure("system_pending",source,mutation);
        if (mutation && !nativeReferencesClear(world,source.groupHand))
            return observedGroupGuardFailure("native_references",source,mutation);
        if (group->getDataType()!=ITEM_PLACEMENT_GROUP ||
            world->getIsInKillList(static_cast<RootObject*>(group)))
            return observedGroupGuardFailure("group_type_or_retiring",source,mutation);
        unsigned int restored[5]={0};
        copyHand(static_cast<RootObject*>(group)->isInsideBuilding,restored);
        const unsigned int* homes[2]={source.homeHand,restored};
        for (unsigned int i=0;i<2;++i) {
            const unsigned int* homeHand=homes[i];
            if (nativeNullLink(homeHand)) continue;
            RootObject* home=resolveObjectByHand(homeHand);unsigned int checked[5]={0};
            if (homeHand[0]!=(unsigned int)BUILDING || !home || home->getDataType()!=BUILDING ||
                !readObjectHand(home,checked) || memcmp(checked,homeHand,20))
                return observedGroupGuardFailure("home_identity",source,mutation);
            if (!nonPlayerBuilding(static_cast<Building*>(home)))
                return observedGroupGuardFailure("home_not_nonplayer",source,mutation);
            if (world->getIsInKillList(home))
                return observedGroupGuardFailure("home_retiring",source,mutation);
        }
        // This is only the group-level guard. The native adapter must separately
        // certify empty serialized membership before creating a missing child.
        if (nativeNullLink(childHand)) return true;
        RootObject* root=resolveObjectByHand(childHand);
        if (!root || root->getDataType()!=ITEM || !root->typeIsAnItem() ||
            (root->owner && root->owner->isPlayer))
            return observedGroupGuardFailure("child_identity_type_or_player_owner",source,mutation);
        Item* item=static_cast<Item*>(root);
        if (static_cast<const void*>(item->itemGroup)!=static_cast<const void*>(group))
            return observedGroupGuardFailure("child_group_changed",source,mutation);
        // Native serialization includes a registered child before its physical
        // callback. Reading that logical state is not permission to mutate it
        // and does not replace the independent physical-room census.
        if (mutation && !item->isPhysical())
            return observedGroupGuardFailure("child_not_physical",source,mutation);
        if (item->getInventory() || item->isEquipped || !item->getInventoryWeAreIn().isNull())
            return observedGroupGuardFailure("child_inventory_or_equipped",source,mutation);
        GroundItemIdentityRow identity;
        if (!readGroundItemIdentity(childHand,&identity) || identity.identityTruncated ||
            identity.item.itemType!=(u32)ITEM || identity.item.equipped || identity.item.locked ||
            !identity.item.quantity)
            return observedGroupGuardFailure("child_identity_scalar_or_excluded",source,mutation);
        const hand* links[3]={&item->isInsideBuilding,&item->properOwner,&item->persistant};
        for (unsigned int i=0;i<3;++i) {
            if (links[i]->isNull()) continue;
            RootObjectBase* owner=links[i]->getRootObjectBase();
            if (!owner || (owner->owner && owner->owner->isPlayer) ||
                (owner->getDataType()!=BUILDING && owner->getDataType()!=CHARACTER))
                return observedGroupGuardFailure("child_owner_identity_type_or_player",source,mutation);
            if (owner->getDataType()==BUILDING && !nonPlayerBuilding(static_cast<Building*>(owner)))
                return observedGroupGuardFailure("child_owner_building_not_nonplayer",source,mutation);
            if (owner->getDataType()==CHARACTER && isPlayerSquad(world,static_cast<Character*>(owner)))
                return observedGroupGuardFailure("child_owner_player_character",source,mutation);
        }
        const bool safe=mutation ? safeNative(world,childHand,false) : !world->getIsInKillList(root);
        return safe ? true : observedGroupGuardFailure(mutation?"child_native_safety":"child_retiring",source,mutation);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return observedGroupGuardFailure("native_fault",source,mutation);
    }
}
bool environmentObservedGroupChildSafe(GameWorld* world,const NativeEnvironmentGroupSource& source,
        const unsigned int childHand[5]) {
    return observedGroupChildSafe(world,source,childHand,true);
}
bool environmentObservedGroupChildReadSafe(GameWorld* world,const NativeEnvironmentGroupSource& source,
        const unsigned int childHand[5]) {
    return observedGroupChildSafe(world,source,childHand,false);
}
namespace {
static bool observedGroupChildPhysical(GameWorld* world,const NativeEnvironmentGroupSource& source,
        const unsigned int childHand[5]) {
    if (!environmentObservedGroupChildReadSafe(world,source,childHand)) return false;
    __try {
        RootObject* root=resolveObjectByHand(childHand);
        unsigned int current[5]={0};
        if (!root || root->getDataType()!=ITEM || !root->typeIsAnItem() ||
            !readObjectHand(root,current) || memcmp(current,childHand,sizeof(current)))
            return observedGroupGuardFailure("capture_child_identity",source,false);
        // Non-physical registered group children (e.g. distant/unloaded building
        // interiors) are valid read-only observations; mutation paths still enforce
        // physical state separately via environmentObservedGroupChildSafe.
        return true; // Observation only; this does not grant mutation authority.
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return observedGroupGuardFailure("capture_child_native_fault",source,false);
    }
}
}
bool applyEnvironmentGroupChildState(Item* item,const NativeEnvironmentGroupChildState& wanted,bool activate) {
    static const EnvironmentGroupDescriptor absent={0};
    if (!item || wanted.state.item.itemType!=(u32)ITEM ||
        memcmp(&wanted.state.group,&absent,sizeof(absent))) return false;
    __try {
        const unsigned int* links[3]={wanted.parent,wanted.owner,wanted.persistent};
        bool persistentPresent=false;
        for (unsigned int i=0;i<3;++i) {
            const unsigned int* h=links[i];
            if (nativeNullLink(h)) continue;
            // Raw group states cannot smuggle in zero-index TOWN/NEST links.
            if (h[0]!=(unsigned int)BUILDING && h[0]!=(unsigned int)CHARACTER) return false;
            RootObject* owner=resolveObjectByHand(h);unsigned int actual[5]={0};
            if (!owner || owner->getDataType()!=(itemType)h[0] ||
                !readObjectHand(owner,actual) || memcmp(actual,h,sizeof(actual)) ||
                (owner->owner && owner->owner->isPlayer) ||
                (h[0]==(unsigned int)BUILDING && !nonPlayerBuilding(static_cast<Building*>(owner)))) return false;
            if (i==2) persistentPresent=true;
        }
        EnvironmentItemObject scalar=wanted.state;
        scalar.id=1;
        memset(&scalar.parent,0,sizeof(scalar.parent));
        memset(&scalar.properOwner,0,sizeof(scalar.properOwner));
        memset(&scalar.persistentOwner,0,sizeof(scalar.persistentOwner));
        if (!environment::valid(scalar)) return false;
        // Group snapshots intentionally carry raw links, not wire anchors.
        // Pass only the independently validated persistent-link presence.
        return assignNative(item,scalar,wanted.parent,wanted.owner,wanted.persistent,persistentPresent,activate);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}

#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
RootObjectBase* observeNativeNestFactoryProcess(RootObjectFactory* factory,
        RootObjectFactory::CreatelistItem* work,NativeNestFactoryProcessFn original) {
    if (!nativeNestPoseTraceEnabled())
        return original(factory,work);
    return traceNestFactoryProcess(factory,work,original);
}
#endif

bool installEnvironmentItemHooks() {
    if (!lockReady) { InitializeCriticalSection(&recordsLock);lockReady=true; }
#ifdef KENSHICOOP_HARNESS
    InitOnceExecuteOnce(&traceSelectorOnce,initializeTraceSelector,0,0);
#endif
    bool ok=hook(KenshiLib::GetRealAddress(&RootObjectFactory::populateBuilding),(void*)&populateHook,(void**)&populateOriginal);
    ok=hook(KenshiLib::GetRealAddress(&RootObjectFactory::create),(void*)&factoryCreateHook,(void**)&factoryCreateOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(static_cast<TownBase::DelayedSpawnMsg* (TownBase::DelayedSpawnMsg::*)(Item*,const Ogre::Vector3&)>(&TownBase::DelayedSpawnMsg::_CONSTRUCTOR)),(void*)&delayedItemHook,(void**)&delayedItemOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(static_cast<void (Item::*)(bool,const Ogre::Vector3&,const Ogre::Quaternion&,bool,YesNoMaybe,bool)>(&Item::_NV_activate)),(void*)&activateHook,(void**)&activateOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(static_cast<void (Item::*)(bool,YesNoMaybe)>(&Item::_NV_activate)),(void*)&bareActivateHook,(void**)&bareActivateOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(&PlayerInterface::pickupItem),(void*)&uiPickupHook,(void**)&uiPickupOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(&Character::addOrder),(void*)&pickupOrderHook,(void**)&pickupOrderOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(&Character::_NV_isItOkForMeToLoot),(void*)&lootPermissionHook,(void**)&lootPermissionOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(&AI::isItemLootable),(void*)&aiLootableHook,(void**)&aiLootableOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(&AI::itemOnGroundStealingCheckIsSafe),(void*)&aiGroundPermissionHook,(void**)&aiGroundPermissionOriginal) && ok;
    ok=installRawItemLoadTraceHook() && ok;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    installNativeNestLifecycleTrace();
#endif
    hooksReady=ok;return ok;
}
void setEnvironmentActorResolvers(EnvironmentEncodeActorFn encode,EnvironmentResolveActorFn resolve) {
    encodeActor=encode;resolveActor=resolve;
}
void setEnvironmentPickupOrderHandler(EnvironmentPickupOrderFn handler,void* context) {
    pickupOrderHandler=handler;pickupOrderContext=context;
}
namespace {
bool pickupPlayerIdentity(GameWorld* world,Character* actor,EnvironmentAnchor* out,unsigned int hand[5]) {
    if (!world || !actor || !out || !hand) return false;
    __try {
        if (world->getIsInKillList(actor) || !actor->owner || !actor->owner->isPlayer ||
            !readObjectHand(actor,hand) || hand[0]!=(unsigned int)CHARACTER ||
            resolveCharByHand(hand[3],hand[4],hand[0],hand[1],hand[2])!=actor) return false;
        GameData* data=actor->getGameData();
        GameData* faction=actor->owner->getData();
        ActivePlatoon* active=actor->getPlatoon();
        Platoon* platoon=active?active->me:0;
        if (!data || data->stringID.empty() || data->stringID.size()>=sizeof(out->sid) ||
            !faction || faction->stringID.empty() || !platoon ||
            platoon->stringID.empty() || actor->squadMemberID<0 ||
            strlen(data->stringID.c_str())!=data->stringID.size() ||
            strlen(faction->stringID.c_str())!=faction->stringID.size() ||
            strlen(platoon->stringID.c_str())!=platoon->stringID.size()) return false;
        // The existing actor descriptor convention: native template plus
        // faction/platoon/member identity, never a peer id, pose or invented UID.
        memset(out,0,sizeof(*out));out->present=1;out->type=(u32)CHARACTER;
        strcpy(out->sid,data->stringID.c_str());
        const int n=_snprintf(out->instance,sizeof(out->instance)-1,"%u:%s:%u:%s:%d",
            (unsigned)faction->stringID.size(),faction->stringID.c_str(),
            (unsigned)platoon->stringID.size(),platoon->stringID.c_str(),actor->squadMemberID);
        out->instance[sizeof(out->instance)-1]=0;
        return n>0 && n<(int)sizeof(out->instance);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}
bool findEnvironmentPickupActorByIdentity(GameWorld* world,const EnvironmentAnchor& identity,
        unsigned int actor[5]) {
    if (!world || !actor || identity.present!=1 || identity.type!=(u32)CHARACTER ||
        !identity.sid[0] || !identity.instance[0] ||
        !memchr(identity.sid,0,sizeof(identity.sid)) ||
        !memchr(identity.instance,0,sizeof(identity.instance))) return false;
    __try {
        if (!world->player) return false;
        const lektor<Character*>& roster=world->player->playerCharacters;
        if (roster.size()>roster.capacity() || (roster.size() && !roster.valid())) return false;
        Character* found=0;unsigned int current[5];EnvironmentAnchor native={};
        for (unsigned i=0;i<roster.size();++i) {
            Character* candidate=roster[i];
            if (!pickupPlayerIdentity(world,candidate,&native,current) ||
                strcmp(native.sid,identity.sid) || strcmp(native.instance,identity.instance)) continue;
            if (found && found!=candidate) return false;
            found=candidate;memcpy(actor,current,sizeof(current));
        }
        return found!=0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool readEnvironmentPickupActorIdentity(GameWorld* world,const unsigned int actor[5],EnvironmentAnchor* out) {
    if (!world || !actor || !out || actor[0]!=(unsigned int)CHARACTER) return false;
    Character* physical=resolveCharByHand(actor[3],actor[4],actor[0],actor[1],actor[2]);
    unsigned int current[5],unique[5];
    return pickupPlayerIdentity(world,physical,out,current) && !memcmp(actor,current,sizeof(current)) &&
        findEnvironmentPickupActorByIdentity(world,*out,unique) && !memcmp(actor,unique,sizeof(unique));
}
bool reserveEnvironmentPickupActor(const unsigned int actor[5],const unsigned int child[5]) {
    if (!hooksReady || !lockReady || !actor || !child) return false;
    Guard guard;
    if (pickupActors.size()>=MAX_PLAYERS*64 || pickupActors.count(Key(actor))) return false;
    PickupReservation r;r.child=Key(child);pickupActors[Key(actor)]=r;
    setInventoryCheckpointPending(actor,true);
    return true;
}
bool authorizeEnvironmentPickupActor(const unsigned int actor[5],const unsigned int child[5]) {
    if (!lockReady || !actor || !child) return false;
    Guard guard;
    std::map<Key,PickupReservation>::iterator found=pickupActors.find(Key(actor));
    if (found==pickupActors.end() || memcmp(found->second.child.h,child,20)) return false;
    found->second.native=true;
    return true;
}
void releaseEnvironmentPickupActor(const unsigned int actor[5]) {
    if (!lockReady || !actor) return;
    bool removed=false;
    { Guard guard;removed=pickupActors.erase(Key(actor))!=0; }
    if (removed) setInventoryCheckpointPending(actor,false);
}
bool environmentPickupActorPending(const unsigned int actor[5]) {
    return readPickupReservation(actor,0);
}
void revokeEnvironmentPickupActor(const unsigned int actor[5]) {
    if (!lockReady || !actor) return;
    Guard guard;
    std::map<Key,PickupReservation>::iterator found=pickupActors.find(Key(actor));
    if (found!=pickupActors.end()) found->second.native=false;
}
bool environmentPickupInventoryPending(Inventory* inventory) {
    if (!hooksReady || !inventory || !anyPickupActors()) return false;
    __try {
        unsigned int actor[5];
        return inventory->owner && readPhysicalInventoryRootOwner(inventory->owner,actor) &&
            environmentPickupActorPending(actor);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void pumpEnvironmentPickupOrders() {
    if (!hooksReady) return;
    // This game-thread-only pump also registers bookkeeping with legacy INV off.
    // Startup/configuration may have run on a different native thread.
    g_inventoryBookkeepingThread=true;
    static DeferredPickupOrder orders[MAX_PLAYERS*64];
    unsigned count=0;
    { Guard guard;
      count=deferredPickupOrderCount;
      for (unsigned i=0;i<count;++i) orders[i]=deferredPickupOrders[i];
      deferredPickupOrderCount=0;
    }
    for (unsigned i=0;i<count;++i) {
        const DeferredPickupOrder& order=orders[i];
        if (order.identityGeneration!=groundItemIdentityGeneration()) continue;
        Character* actor=resolveCharByHand(order.actor[3],order.actor[4],order.actor[0],order.actor[1],order.actor[2]);
        RootObject* child=resolveObjectByHand(order.child);
        RootObject* destination=(order.destination[3]|order.destination[4])?resolveObjectByHand(order.destination):0;
        if (!actor || !child || !child->typeIsAnItem() ||
            ((order.destination[3]|order.destination[4]) && (!destination || destination->getDataType()!=BUILDING))) continue;
        pickupOrderHook(actor,static_cast<Building*>(destination),PICKUP,child,order.shift,order.clear,&order.position);
    }
}
int environmentPickupInsertionAllowed(Inventory* inventory,Item* item) {
    if (!hooksReady || !inventory || !item) return 0;
    __try {
        if (anyPickupActors()) {
            unsigned int actor[5],child[5];PickupReservation reserved;
            if (inventory->owner && readPhysicalInventoryRootOwner(inventory->owner,actor) &&
                readPickupReservation(actor,&reserved))
                return reserved.native && readObjectHand(item,child) &&
                    !memcmp(reserved.child.h,child,20)?1:-1;
            if (readObjectHand(item,child) && pickupChildReserved(child)) return -1;
        }
        NativeEnvironmentGroupSource source={};
        // A missing/incomplete producer witness is not permission for JOIN
        // native AI to consume a newly streamed group before its snapshot.
        if (joinWorld && item->itemGroup) {
            unsigned int child[5];
            if (!readObjectHand(item,child) || interactionGroupSource(child,&source)!=2) return -1;
        }
        if (joinWorld) {
            unsigned int child[5];Item* loose=0;NativeLoadedWorldItemSource loaded={};
            if (!readObjectHand(item,child)) return -1;
            if (retainedRuntimePickup(child,item)) return -1;
            const int retained=retainedLoadedPickupClass(child,groundItemIdentityGeneration());
            if (retained==1) return -1;
            if (retained<0 && looseNonPlayerItem(child,&loose) && loose==item &&
                readNativeZoneLoadedItemSource(item,&loaded)) return -1;
        }
        return 0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
bool environmentPickupSourceCurrent(GameWorld* world,const EnvironmentNativeRow& source) {
    if (source.runtimeWitness.birthRevision)
        return runtimeProceduralPickupSource(world,source,false);
    if (source.serializedWitness.captureToken)
        return serializedProceduralPickupSource(world,source,false);
    if (!world || !source.object.loadedSource.present || source.object.group.present ||
        !environment::pickupSourceValid(source.object) ||
        !environment::loadedSourceValid(source.localLoadedSource) ||
        !source.localLoadedSource.present || !source.loadedWitness.sourceRecordToken ||
        source.loadedWitness.identityGeneration!=groundItemIdentityGeneration() ||
        memcmp(source.hand,source.loadedWitness.hand,sizeof(source.hand))) return false;
    __try {
        Item* item=0;
        if (!looseNonPlayerItem(source.hand,&item) || !item || item->itemGroup ||
            world->getIsInKillList(item) || item->isInInventory || item->isEquipped ||
            item->getInventory() || !item->getInventoryWeAreIn().isNull()) return false;
        NativeLoadedWorldItemSource native={};u64 token=0;
        const u64 revision=nativeLoadedWorldItemSourceRevision();
        if (!revision || !readNativeZoneLoadedItemSource(item,&native,&token) ||
            native.identityGeneration!=source.loadedWitness.identityGeneration ||
            memcmp(native.hand,source.hand,sizeof(source.hand)) ||
            token!=source.loadedWitness.sourceRecordToken ||
            physicalItemIsOnGround(item)!=source.loadedWitness.nativeOnGround) return false;
        EnvironmentItemObject actual={};
        return describe(world,source.hand,&actual,&native) &&
            environment::sameLoadedNative(actual.loadedSource,source.localLoadedSource) &&
            environment::sameProtectedLoadedWitness(source.object,actual) &&
            revision==nativeLoadedWorldItemSourceRevision() &&
            native.identityGeneration==groundItemIdentityGeneration();
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool environmentPickupSourceConsumed(GameWorld* world,const unsigned int actor[5],const EnvironmentNativeRow& source) {
    if (source.runtimeWitness.birthRevision)
        return actor && runtimeProceduralPickupSource(world,source,true,actor);
    if (source.serializedWitness.captureToken)
        return actor && serializedProceduralPickupSource(world,source,true,actor);
    if (!world || !actor || !source.object.loadedSource.present ||
        !environment::pickupSourceValid(source.object) || !source.localLoadedSource.present ||
        !environment::loadedSourceValid(source.localLoadedSource) ||
        memcmp(source.hand,source.loadedWitness.hand,sizeof(source.hand)) ||
        source.loadedWitness.identityGeneration!=groundItemIdentityGeneration() ||
        !source.loadedWitness.sourceRecordToken) return false;
    __try {
    // A region-only absence could hide a still-physical moved source. Scan the
    // complete native physical set, including unknown neighbors, without edits.
    static GroundItemRow ground[ENVIRONMENT_ITEMS_MAX];GlobalWorldItemCensusStatus status={};
    const u64 revision=nativeLoadedWorldItemSourceRevision();
    const u64 origin=environmentOriginRevision();
    const unsigned count=captureGlobalEnvironmentItemCandidates(world,ground,ENVIRONMENT_ITEMS_MAX,&status);
    if (!status.complete || !status.exactClosure || status.unavailable || status.fault || status.unstable ||
        status.overflow || status.liveOverflow || status.unresolved || status.identityConflicts ||
        !status.lifetimeObserversReady || status.lifetimeFault || status.lifetimeActive ||
        status.lifetimeRevisionBefore!=status.lifetimeRevisionAfter ||
        status.generationBefore!=source.loadedWitness.identityGeneration ||
        status.generationAfter!=source.loadedWitness.identityGeneration || count>=ENVIRONMENT_ITEMS_MAX)
        return false;
    for (unsigned i=0;i<count;++i) {
        if (!memcmp(ground[i].hand,source.hand,sizeof(source.hand))) return false;
        RootObject* root=resolveObjectByHand(ground[i].hand);
        if (!root || !root->typeIsAnItem()) return false;
        NativeLoadedWorldItemSource native={};u64 token=0;
        if (readNativeZoneLoadedItemSource(static_cast<Item*>(root),&native,&token)) {
            if (token==source.loadedWitness.sourceRecordToken ||
                (native.zoneX==source.localLoadedSource.zoneX && native.zoneZ==source.localLoadedSource.zoneZ &&
                 !strcmp(native.sourceName,source.localLoadedSource.source) &&
                 !strcmp(native.stateUid,source.localLoadedSource.instance))) return false;
        }
    }
    RootObject* old=resolveObjectByHand(source.hand);
    if (old) {
        unsigned int holder[5];bool inInventory=false;void* physical=0;
        if (!readPhysicalItemLocation(source.hand,holder,&inInventory,&physical) ||
            !inInventory || memcmp(holder,actor,20)) return false;
    }
    return revision && revision==nativeLoadedWorldItemSourceRevision() &&
        origin && origin==environmentOriginRevision() &&
        source.loadedWitness.identityGeneration==groundItemIdentityGeneration();
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#ifdef KENSHICOOP_HARNESS
__declspec(thread) static const char* originalGroupPickupRejectReason=0;
__declspec(thread) static unsigned int originalGroupPickupFault=0;
#endif
static bool originalGroupPickupRejected(const char* reason) {
#ifdef KENSHICOOP_HARNESS
    originalGroupPickupRejectReason=reason;
#else
    (void)reason;
#endif
    return false;
}
static bool environmentPickupSubmitRejected(const char* reason,const unsigned int* actor,
        const EnvironmentNativeRow& source,unsigned int fault=0) {
#ifdef KENSHICOOP_HARNESS
    static LONG rows=0;
    const LONG ordinal=InterlockedIncrement(&rows);
    if (ordinal<=128) {
        const unsigned int zero[5]={0,0,0,0,0};
        const unsigned int* a=actor?actor:zero;
        const bool groupFailure=!strcmp(reason,"original-group-ready");
        const char* groupReason=groupFailure && originalGroupPickupRejectReason ?
            originalGroupPickupRejectReason:"not-observed";
        char line[1024];_snprintf(line,sizeof(line)-1,
            "[environment-pickup] SUBMIT-REJECT observeOnly=1 reason=%s ordinal=%ld cap=128 id=%I64u sourceHand=%u,%u,%u,%u,%u actor=%u,%u,%u,%u,%u loaded=%u groupComplete=%u groupIdentity=%u currentIdentity=%u fault=%08x originalGroupReason=%s originalGroupFault=%08x",
            reason,ordinal,source.object.id,source.hand[0],source.hand[1],source.hand[2],source.hand[3],source.hand[4],
            a[0],a[1],a[2],a[3],a[4],source.object.loadedSource.present?1u:0u,
            source.groupSource.complete?1u:0u,source.groupSource.identityGeneration,
            groundItemIdentityGeneration(),fault,groupReason,groupFailure?originalGroupPickupFault:0u);
        line[sizeof(line)-1]=0;coop::logLine(line);
        if (ordinal==128)
            coop::logLine("[environment-pickup] SUBMIT-REJECT-LIMIT observeOnly=1 cap=128 furtherFailures=unobserved");
    }
#else
    (void)reason;(void)actor;(void)source;(void)fault;
#endif
    return false;
}
bool submitEnvironmentPickupOrder(GameWorld* world,const unsigned int actor[5],const EnvironmentNativeRow& source) {
    if (!world) return environmentPickupSubmitRejected("world",actor,source);
    if (!pickupOrderOriginal) return environmentPickupSubmitRejected("native-hook",actor,source);
    if (joinWorld) return environmentPickupSubmitRejected("join-role",actor,source);
    if (environment::relocatablePickupSource(source.object)) {
        if (!environmentPickupSourceCurrent(world,source))
            return environmentPickupSubmitRejected("loose-source-current",actor,source);
    } else {
        if (!source.groupSource.complete)
            return environmentPickupSubmitRejected("group-source-incomplete",actor,source);
        if (source.groupSource.identityGeneration!=groundItemIdentityGeneration())
            return environmentPickupSubmitRejected("group-source-generation",actor,source);
    }
    __try {
        Character* character=resolveCharByHand(actor[3],actor[4],actor[0],actor[1],actor[2]);
        RootObject* root=resolveObjectByHand(source.hand);unsigned int actual[5];
        if (!character || !readObjectHand(character,actual) || memcmp(actual,actor,20))
            return environmentPickupSubmitRejected("actor-identity",actor,source);
        if (!root || !root->typeIsAnItem())
            return environmentPickupSubmitRejected("physical-source-item",actor,source);
        if (source.object.group.present &&
            !environmentOriginalGroupPickupReady(static_cast<Item*>(root),source.hand))
            return environmentPickupSubmitRejected("original-group-ready",actor,source);
        PickupReservation held;
        if (!readPickupReservation(actor,&held) || !held.native ||
            memcmp(held.child.h,source.hand,20))
            return environmentPickupSubmitRejected("exact-native-reservation",actor,source);
        Item* item=static_cast<Item*>(root);Building* destination=0;
        const hand& inside=item->isInsideBuilding;
        if (inside.index || inside.serial) {
            RootObject* parent=inside.getRootObject();
            if (!parent || parent->getDataType()!=BUILDING)
                return environmentPickupSubmitRejected("inside-building",actor,source);
            destination=static_cast<Building*>(parent);
        }
        const Ogre::Vector3 position=item->getPosition();
        pickupOrderOriginal(character,destination,PICKUP,item,false,true,&position);
        return true; // submission only; source and full actor proof remain required
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return environmentPickupSubmitRejected("native-fault",actor,source,GetExceptionCode());
    }
}
bool environmentPickupOrderPending(const unsigned int actor[5],bool* pending) {
    if (!actor || !pending) return false;
    __try {
        Character* character=resolveCharByHand(actor[3],actor[4],actor[0],actor[1],actor[2]);
        if (!character || !character->ai || !character->ai->getTaskSystem()) return false;
        const int task=readCharTaskKey(character);
        if (task<0) return false;
        // A walk/approach subtask is still in flight even without a queued PICKUP.
        *pending=character->ai->getTaskSystem()->hasPlayerOrder(PICKUP) || task!=(int)NULL_TASK;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool cancelEnvironmentPickupOrder(const unsigned int actor[5]) {
    __try {
        Character* character=resolveCharByHand(actor[3],actor[4],actor[0],actor[1],actor[2]);
        if (!character) return true; // actual actor destruction owns all its orders
        if (!character->ai || !character->ai->getTaskSystem()) return false;
        AITaskSytem* tasks=character->ai->getTaskSystem();
        tasks->clearOrders();tasks->clearAllTasks();
        haltMovement(character);
        return !tasks->hasPlayerOrder(PICKUP) && readCharTaskKey(character)!=(int)PICKUP;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
namespace {
struct BindEnvironmentActor {
    GameWorld* world;
    const EnvironmentItemObject& object;
    BindEnvironmentActor(GameWorld* w,const EnvironmentItemObject& o):world(w),object(o) {}
    bool operator()(const EnvironmentAnchor& wanted) const {
        unsigned int local[5];
        if (resolveAnchor(world,wanted,local)) return true;
#ifdef KENSHICOOP_HARNESS
        static DWORD last=0;const DWORD now=GetTickCount();
        if (!last || now-last>=5000) {
            last=now;
            unsigned int found[5]={0},encoded[5]={0};u32 owner=MAX_PLAYERS;
            const bool nativeFound=findEnvironmentActorByIdentity(world,wanted,found);
            const bool wireEncoded=nativeFound && encodeActor && encodeActor(found,&owner,encoded);
            const unsigned index=&wanted==&object.parent?0:(&wanted==&object.properOwner?1:2);
            char line[1024];_snprintf(line,sizeof(line)-1,
                "[environment-native] OWNER-BIND-BLOCK observeOnly=1 object=%I64u anchor=%u identityGeneration=%u sid='%.127s' instance='%.127s' wantedOwner=%u wantedKey=%u,%u,%u,%u,%u nativeFound=%d nativeHand=%u,%u,%u,%u,%u encoded=%d encodedOwner=%u encodedKey=%u,%u,%u,%u,%u admission=unchanged",
                object.id,index,groundItemIdentityGeneration(),wanted.sid,wanted.instance,
                wanted.actorOwner,wanted.actorKey[0],wanted.actorKey[1],wanted.actorKey[2],wanted.actorKey[3],wanted.actorKey[4],
                nativeFound?1:0,found[0],found[1],found[2],found[3],found[4],
                wireEncoded?1:0,owner,encoded[0],encoded[1],encoded[2],encoded[3],encoded[4]);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
#endif
        return false;
    }
};
}
bool environmentBindActors(GameWorld* world,const EnvironmentItemObject& object,
        std::vector<const EnvironmentAnchor*>& proved) {
    return world && environment::bindCharacterActors(object,proved,BindEnvironmentActor(world,object));
}
bool environmentItemHooksReady() { return hooksReady; }
u64 environmentOriginRevision() {
    if (!lockReady) return 0;Guard guard;return currentOriginRevisionLocked();
}
bool environmentLoadedSerialiseAliasesArmed() {
    if (!lockReady) return true;
    Guard guard;
    return stagedLoadedAliases.armed;
}
bool beginEnvironmentLoadedSerialiseAliases(GameWorld* world,const char* saveName) {
    if (!hooksReady || !lockReady || !world || !saveName || !saveName[0] ||
        strlen(saveName)>=sizeof(stagedLoadedAliases.saveName)) return false;
    Guard guard;
    loadedAliasRequired=true;
    if (stagedLoadedAliases.armed || !groundItemIdentityGeneration() || loadedAliasToken==~(u64)0) {
        stagedLoadedAliases.rows.reject();
        rejectNativeEnvironmentGroupSavedAliases();return false;
    }
    if (!nativeGroupSavedIdentityObserversReady() || !beginNativeEnvironmentGroupSavedAliases(world)) {
        abortNativeEnvironmentGroupSavedAliases();
        stagedLoadedAliases.rows.reject();return false;
    }
    stagedLoadedAliases.clear();
    sealedLoadedAliases.clear();
    stagedLoadedAliases.world=world;stagedLoadedAliases.token=++loadedAliasToken;
    stagedLoadedAliases.environmentGeneration=generation;
    stagedLoadedAliases.identityGeneration=groundItemIdentityGeneration();
    stagedLoadedAliases.birthRevision=journalRevision;
    strcpy(stagedLoadedAliases.saveName,saveName);stagedLoadedAliases.armed=true;
    readiness.clear();++journalRevision;
    return true;
}
void abortEnvironmentLoadedSerialiseAliases() {
    if (!lockReady) return;Guard guard;
    abortNativeEnvironmentGroupSavedAliases();
    if (!stagedLoadedAliases.armed) return;
    stagedLoadedAliases.clear();readiness.clear();++journalRevision;
}
bool sealEnvironmentLoadedSerialiseAliases(GameWorld* world,u64 worldToken,u32 load,
        const char* saveName,u32 fingerprint) {
    if (!lockReady) return false;Guard guard;
    loadedAliasRequired=true;
    if (!world || !worldToken || !load || !saveName || !fingerprint ||
        !stagedLoadedAliases.armed || stagedLoadedAliases.world!=world ||
        strcmp(stagedLoadedAliases.saveName,saveName) ||
        stagedLoadedAliases.environmentGeneration!=generation ||
        stagedLoadedAliases.identityGeneration!=groundItemIdentityGeneration() ||
        !nativeGroupSavedIdentityObserversReady() ||
        !stagedLoadedAliases.rows.complete() || !stagedLoadedAliases.proceduralRows.valid()) {
        abortNativeEnvironmentGroupSavedAliases();
        rejectLoadedAliasCapture("seal-scope-or-incomplete-observations",0,0,-1);
        readiness.clear();++journalRevision;return false;
    }
    if (!sealNativeEnvironmentGroupSavedAliases(world)) {
        abortNativeEnvironmentGroupSavedAliases();
        rejectLoadedAliasCapture("seal-native-group-aliases-incomplete",0,0,-1);
        readiness.clear();++journalRevision;return false;
    }
    sealedLoadedAliases.clear();
    sealedLoadedAliases.world=world;sealedLoadedAliases.worldToken=worldToken;
    sealedLoadedAliases.load=load;sealedLoadedAliases.fingerprint=fingerprint;
    sealedLoadedAliases.token=stagedLoadedAliases.token;
    sealedLoadedAliases.environmentGeneration=generation;
    sealedLoadedAliases.identityGeneration=stagedLoadedAliases.identityGeneration;
    sealedLoadedAliases.birthRevision=stagedLoadedAliases.birthRevision;
    strcpy(sealedLoadedAliases.saveName,saveName);sealedLoadedAliases.sealed=true;
    sealedLoadedAliases.rows.swap(stagedLoadedAliases.rows);
    sealedLoadedAliases.proceduralRows.swap(stagedLoadedAliases.proceduralRows);
    sealedLoadedAliases.proceduralObjects.swap(stagedLoadedAliases.proceduralObjects);
    stagedLoadedAliases.clear();
    readiness.clear();++journalRevision;return true;
}
void setEnvironmentLoadedSerialiseScope(GameWorld* world,bool host,u64 worldToken,u32 load) {
    if (!lockReady) return;Guard guard;
    if (!world || !host || !worldToken || !load) sealedLoadedAliases.clear();
    if (loadedAliasWorld!=world || loadedAliasHost!=host ||
        loadedAliasWorldToken!=worldToken || loadedAliasLoad!=load) {
        if (sealedLoadedAliases.sealed && (sealedLoadedAliases.world!=world ||
            sealedLoadedAliases.worldToken!=worldToken || sealedLoadedAliases.load!=load || !host))
            sealedLoadedAliases.clear();
        readiness.clear();++journalRevision;
    }
    loadedAliasWorld=world;loadedAliasHost=host;loadedAliasWorldToken=worldToken;loadedAliasLoad=load;
}
void environmentLoadedSerialiseBefore(Item* item,GameDataContainer* container,int type,
        EnvironmentLoadedSerialiseWitness* out) {
    if (!out) return;memset(out,0,sizeof(*out));
    if (!lockReady || !hooksReady) return;
    GameWorld* world=0;
    { Guard guard;
      if (!stagedLoadedAliases.armed || !stagedLoadedAliases.rows.valid()) return;
      world=stagedLoadedAliases.world;out->captureToken=stagedLoadedAliases.token;
      out->environmentGeneration=generation;
      // Fence BEFORE reading native state; even unrelated/reentrant callbacks
      // must finish before the actual native save-completion edge can seal.
      if (!(out->captured=stagedLoadedAliases.rows.beginObservation())) {
          rejectLoadedAliasCapture("serializer-observation-overflow",item,container,type);return;
      }
    }
    const char* failure="serializer-before-witness";
    int read=readLoadedSerialiseWitness(world,item,container,type,out,&failure);
    if (read==1) out->origin=1;
    else if (!read) {
        read=readProceduralSerialiseWitness(world,item,container,type,out,&failure);
        if (read==1) out->origin=2;
    }
    Guard guard;
    if (!stagedLoadedAliases.armed || out->captureToken!=stagedLoadedAliases.token) return;
    if (read<0) rejectLoadedAliasCapture(failure,item,container,type);
    else if (out->environmentGeneration!=generation ||
        stagedLoadedAliases.identityGeneration!=groundItemIdentityGeneration())
        rejectLoadedAliasCapture("serializer-before-generation",item,container,type);
}
void environmentLoadedSerialiseAfter(Item* item,GameDataContainer* container,int type,GameData* result,
        const EnvironmentLoadedSerialiseWitness& before) {
    if (!lockReady || !hooksReady || !before.captureToken || !before.captured) return;
    GameWorld* world=0;
    { Guard guard;
      if (!stagedLoadedAliases.armed || stagedLoadedAliases.token!=before.captureToken ||
          !stagedLoadedAliases.rows.valid()) return;
      world=stagedLoadedAliases.world;
    }
    EnvironmentLoadedSerialiseWitness after={};EnvironmentLoadedSourceDescriptor alias={};
    after.captureToken=before.captureToken;after.environmentGeneration=before.environmentGeneration;
    const char* failure="serializer-after-witness";
    bool read=true;
    if (before.origin==1)
        read=readLoadedSerialiseResult(world,item,container,type,result,before,&after,&alias,&failure);
    else if (before.origin==2)
        read=readProceduralSerialiseResult(item,container,type,result,before,&alias,&failure) &&
            readProceduralSerialiseWitness(world,item,container,type,&after,&failure)==1 &&
            before.zoneX==after.zoneX && before.zoneZ==after.zoneZ &&
            sameProceduralInput(before.proceduralInput,after.proceduralInput);
    Guard guard;
    if (!stagedLoadedAliases.armed || stagedLoadedAliases.token!=before.captureToken) return;
    if (!stagedLoadedAliases.rows.endObservation())
        rejectLoadedAliasCapture("serializer-orphan-result",item,container,type,before.rawSource.source);
    else if (!read) rejectLoadedAliasCapture(failure,item,container,type,before.rawSource.source);
    else if (before.environmentGeneration!=generation ||
        stagedLoadedAliases.identityGeneration!=groundItemIdentityGeneration() ||
        (before.origin==1 && before.native.sourceRevision!=nativeLoadedWorldItemSourceRevision()))
        rejectLoadedAliasCapture("serializer-after-generation-or-revision",item,container,type,before.rawSource.source);
    else if (before.origin==1 &&
        !stagedLoadedAliases.rows.add(before.object,after.object,before.native,after.native,alias))
        rejectLoadedAliasCapture("serializer-full-witness-or-alias-conflict",item,container,type,before.rawSource.source);
    else if (before.origin==2) {
        if (!stagedLoadedAliases.proceduralRows.add(before.object,after.object,before.procedural,after.procedural,alias))
            rejectLoadedAliasCapture("procedural-full-witness-or-alias-conflict",item,container,type);
        else {
            const Key key(before.procedural.hand);
            const std::map<Key,SerializedNativeRecord>::const_iterator previous=stagedLoadedAliases.proceduralObjects.find(key);
            if (previous!=stagedLoadedAliases.proceduralObjects.end() &&
                (previous->second.item!=item || !sameProceduralInput(previous->second.input,before.proceduralInput)))
                rejectLoadedAliasCapture("procedural-native-allocation-or-input-conflict",item,container,type);
            else {
                SerializedNativeRecord native;native.item=item;native.input=before.proceduralInput;
                stagedLoadedAliases.proceduralObjects[key]=native;
            }
        }
    }
}
bool captureEnvironmentGroupCensus(GameWorld* world,EnvironmentGroupCensus& out) {
    out.world=0;out.identityGeneration=0;out.census.reset();out.rows.clear();
    if (!hooksReady || !lockReady || !world ||
        InterlockedCompareExchange(&active,0,0)!=0) return false;
    const unsigned int identityGeneration=groundItemIdentityGeneration();
    u64 revision=0;
    { Guard guard;revision=currentOriginRevisionLocked();if (!revision) return false;out.census.begin(revision); }
    std::vector<NativeEnvironmentGroupRead> rows;
    if (!captureNativeEnvironmentGroups(world,rows) || rows.size()>ENVIRONMENT_ITEMS_MAX) {
        out.census.reset();return false;
    }
    for (unsigned int i=0;i<rows.size();++i)
        if (!rows[i].source.complete || rows[i].source.identityGeneration!=identityGeneration) {
            out.census.reset();return false;
        }
    { Guard guard;
      if (currentOriginRevisionLocked()!=revision || identityGeneration!=groundItemIdentityGeneration() ||
          InterlockedCompareExchange(&active,0,0)!=0 ||
          !world->theFactory || !world->theFactory->todoList.empty() ||
          !world->sysMessageList.empty()) {
          out.census.reset();return false;
      }
      out.world=world;out.identityGeneration=identityGeneration;
      out.rows.swap(rows);out.census.finish(true,currentOriginRevisionLocked());
    }
    return true;
}
void resetEnvironmentItemRecords() {
    if (!lockReady) return;Guard guard;
#ifdef KENSHICOOP_HARNESS
    char line[768];_snprintf(line,sizeof(line)-1,
        "[environment-native] RECORD-RESET observeOnly=1 oldGeneration=%u identityGeneration=%u births=%Iu tickets=%Iu deferred=%Iu excluded=%Iu rawLoadCalls=%ld activationCalls=%ld activationPhysicalCalls=%ld rawSelected=%ld activationSelected=%ld rawPreUnavailable=%ld activationPreUnavailable=%ld phase=before-clear",
        generation,groundItemIdentityGeneration(),births.size(),tickets.size(),delayedItems.size(),excluded.size(),
        InterlockedCompareExchange(&rawItemLoadRows,0,0),InterlockedCompareExchange(&activationCallbacks,0,0),
        InterlockedCompareExchange(&activationRows,0,0),InterlockedCompareExchange(&rawSelectedRows,0,0),
        InterlockedCompareExchange(&activationSelectedRows,0,0),InterlockedCompareExchange(&rawUnavailableRows,0,0),
        InterlockedCompareExchange(&activationUnavailableRows,0,0));
    line[sizeof(line)-1]=0;coop::logLine(line);
#endif
    ++generation;if (!generation) { inventoryOriginGenerationExhausted=true;++generation; }++journalRevision;births.clear();tickets.clear();delayedItems.clear();excluded.clear();readiness.clear();capturedGroups.clear();acknowledgedGroups.clear();capturedLoaded.clear();capturedWorld=0;capturedWorldIdentityGeneration=0;
    canonicalLoadedRegions.clear();
    stagedLoadedAliases.clear();sealedLoadedAliases.clear();loadedAliasRequired=loadedAliasHost=false;
    loadedAliasWorld=0;loadedAliasWorldToken=0;loadedAliasLoad=0;
    pickupActors.clear();deferredPickupOrderCount=0; // actual native-world teardown barrier
#ifdef KENSHICOOP_HARNESS
    InterlockedExchange(&rawItemLoadRows,0);
    InterlockedExchange(&activationRows,0);
    InterlockedExchange(&activationCallbacks,0);
    InterlockedExchange(&rawSelectedRows,0);
    InterlockedExchange(&activationSelectedRows,0);
    InterlockedExchange(&rawUnavailableRows,0);
    InterlockedExchange(&activationUnavailableRows,0);
    InterlockedExchange(&sourceLoadRows,0);
#endif
    resetNativeZoneItemSourceTrace();
    resetNativeZoneLoadedItemSources();
}
void environmentSavedLoadEnter() { ++savedLoadDepth; }
void environmentSavedLoadLeave() { if (savedLoadDepth) --savedLoadDepth; }
void environmentSavedItemLoaded(void* object,bool captured,bool firstTime) {
    if (captured && firstTime && nativeGenerationActive() && !replicaDepth)
        remember(static_cast<RootObject*>(object),false,"population-firsttime-load");
}
void environmentFactoryQueued(void* work,bool proceduralGeneration) {
    if (!lockReady || !work) return;
#ifdef KENSHICOOP_HARNESS
    if (!hooksReady) return;
#endif
    Ticket token;const bool generated=(populationActive() || (!populationDepth && proceduralGeneration)) && !replicaDepth && !savedLoadDepth && readTicket(work,&token);
    Guard guard;if (tickets.erase(work)) ++journalRevision;if (generated && token.generation==generation) { tickets[work]=token;++journalRevision; }
}
u32 environmentFactoryWorkBegin(void* work) {
    if (!hooksReady) return 0;
    Ticket current;const bool readable=readTicket(work,&current);
    // Paired entry/exit revisions fence even unknown native work; they grant no
    // provenance. Enter the active window before publishing its first revision.
    InterlockedIncrement(&active);
    u32 origin=0;
    { Guard guard;std::map<void*,Ticket>::iterator it=tickets.find(work);
      if (it!=tickets.end()) { if (readable && sameTicket(current,it->second)) origin=current.generation;
          tickets.erase(it); }
      ++journalRevision; }
    // Native create initializes its stack CreatelistItem inline, not through
    // the hooked constructor. Carry only this exact invocation's positive
    // source across process; arbitrary nested work still shadows the outer scope.
    if (readable && factoryInvocation && factoryInvocation->pending &&
        !savedLoadDepth && !replicaDepth && sameTicket(current,factoryInvocation->ticket)) {
        origin=current.generation;factoryInvocation->pending=false;
    }
    // Even unclassified/persisted nested work shadows an outer generation.
    // The caller restores this frame in __finally, after all native child activation.
    if (populationDepth<64) populationScopes[populationDepth]=origin;
    ++populationDepth;
    return origin;
}
void environmentFactoryWorkEnd() {
    if (populationDepth) {
        { Guard guard;++journalRevision; }
        --populationDepth;InterlockedDecrement(&active);
    }
}
void environmentFactoryProcessed(void* result,u32 origin) {
    if (!origin || origin!=generation || !result) return;
    __try {
        RootObjectBase* object=static_cast<RootObjectBase*>(result);
        // A factory group is not an Item. Its native child is recorded by the
        // activation hook while the matching factory-generation frame is live.
        if (object->typeIsAnItem())
            remember(static_cast<RootObject*>(object),false,"accepted-factory-generation");
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
void environmentExcludeItem(const unsigned int h[5]) {
#ifdef KENSHICOOP_HARNESS
    if (!hooksReady) return;
#endif
    if (!lockReady || !h) return;Guard guard;excludeItemLocked(Key(h));readiness.clear();acknowledgedGroups.clear();
}
u32 environmentInventoryOriginGeneration() {
    if (!lockReady || !hooksReady) return 0;
    Guard guard;return hooksReady && !inventoryOriginGenerationExhausted?generation:0;
}
bool environmentExcludeInventoryOrigin(u32 origin,const unsigned int before[5],const unsigned int after[5]) {
    if (!lockReady || !origin || !inventoryOriginKey(before) || !inventoryOriginKey(after)) return false;
    const Key oldKey(before),newKey(after);
    Guard guard;
    if (!hooksReady || inventoryOriginGenerationExhausted || origin!=generation) return false;
    bool changed=excludeItemLocked(oldKey);
    if (memcmp(oldKey.h,newKey.h,sizeof(oldKey.h))) changed=excludeItemLocked(newKey) || changed;
    // Repeated proven native membership is not a new world mutation.
    if (changed) { readiness.clear();acknowledgedGroups.clear(); }
    return true;
}
bool environmentItemExcluded(const unsigned int h[5]) {
#ifdef KENSHICOOP_HARNESS
    if (!hooksReady) return false;
#endif
    if (!lockReady || !h) return false;
    unsigned int owner[5];bool inInventory=false;void* item=0;
    if (readPhysicalItemLocation(h,owner,&inInventory,&item) && inInventory) { environmentExcludeItem(h);return true; }
    Guard guard;return excluded.count(Key(h))!=0;
}
void setEnvironmentJoin(bool enabled,bool resetCapture) {
#ifdef KENSHICOOP_HARNESS
    if (!hooksReady) return;
#endif
    if (!lockReady) return;Guard guard;
    if (joinWorld==enabled && !resetCapture) return;
    joinWorld=enabled;readiness.clear();capturedGroups.clear();acknowledgedGroups.clear();capturedLoaded.clear();capturedWorld=0;capturedWorldIdentityGeneration=0;
    canonicalLoadedRegions.clear();
}
void setEnvironmentRegionReady(i32 x,i32 z,const procedural::NativeCensusFence* census) {
#ifdef KENSHICOOP_HARNESS
    if (!hooksReady) return;
#endif
    if (!lockReady) return;Guard guard;const std::pair<i32,i32> key(x,z);
    const u64 revision=currentOriginRevisionLocked();
    if (!census || !revision || InterlockedCompareExchange(&active,0,0)!=0 || !census->current(revision)) {
        readiness.erase(key);acknowledgedGroups.erase(key);
        canonicalLoadedRegions.erase(key);
    } else {
        readiness[key]=*census;
        std::map<Key,EnvironmentNativeRow>& acknowledged=acknowledgedGroups[key];
        acknowledged.clear();
        std::map<std::pair<i32,i32>,std::vector<EnvironmentNativeRow> >::const_iterator rows=capturedGroups.find(key);
        if (rows!=capturedGroups.end())
            for (unsigned int i=0;i<rows->second.size();++i)
                if (rows->second[i].object.group.occupied)
                    acknowledged[Key(rows->second[i].hand)]=rows->second[i];
    }
}
bool environmentRegionReady(i32 x,i32 z) {
    if (!hooksReady || !lockReady) return false;
    Guard guard;return regionCertificateCurrentLocked(std::make_pair(x,z));
}
void clearEnvironmentRegionReadiness() { if (!lockReady) return;Guard guard;readiness.clear();acknowledgedGroups.clear();canonicalLoadedRegions.clear(); }
static bool originalGroupPickupReadyImpl(Item* item,const unsigned int h[5]) {
    if (!hooksReady || !lockReady || !item || !h || InterlockedCompareExchange(&active,0,0)!=0)
        return originalGroupPickupRejected("hooks-lock-item-or-active");
    GameWorld* world=0;unsigned int worldGeneration=0;u64 revision=0;
    { Guard guard;
      if (excluded.count(Key(h))) return originalGroupPickupRejected("excluded-source");
      world=capturedWorld;worldGeneration=capturedWorldIdentityGeneration;revision=currentOriginRevisionLocked();
    }
    if (!world || worldGeneration!=groundItemIdentityGeneration())
        return originalGroupPickupRejected("captured-world-generation");
        RootObject* root=static_cast<RootObject*>(item);
        unsigned int current[5]={0};
        if (root->getDataType()!=ITEM || !root->typeIsAnItem() ||
            !readObjectHand(root,current) || memcmp(current,h,20) ||
            resolveObjectByHand(h)!=root || world->getIsInKillList(root) ||
            (root->owner && root->owner->isPlayer) || !item->isPhysical() ||
            item->isInInventory || item->isEquipped || item->getInventory() ||
            !item->getInventoryWeAreIn().isNull() || !item->itemGroup)
            return originalGroupPickupRejected("physical-source-state");
        if (!world->theFactory || !world->theFactory->todoList.empty())
            return originalGroupPickupRejected("native-factory-pending");
        if (!world->sysMessageList.empty())
            return originalGroupPickupRejected("native-system-messages-pending");
        NativeEnvironmentGroupSource source={};
        if (!readNativeEnvironmentGroupSource(item->itemGroup,&source) || !source.complete ||
            source.identityGeneration!=worldGeneration)
            return originalGroupPickupRejected("registered-group-source");
        hand groupHand(source.groupHand[3],source.groupHand[4],(itemType)source.groupHand[0],
            source.groupHand[1],source.groupHand[2]);
        RootObjectBase* group=groupHand.getRootObjectBase();
        if (!group || static_cast<const void*>(group)!=static_cast<const void*>(item->itemGroup) ||
            (group->owner && group->owner->isPlayer))
            return originalGroupPickupRejected("registered-group-physical-identity");
        NativeEnvironmentGroupChildState child={};
        if (!readEnvironmentGroupChildState(item,&child) || memcmp(child.hand,h,20))
            return originalGroupPickupRejected("native-child-state");
        // This is observation before a genuine native PICKUP, not a mutation
        // preflight. Its AI task may already reference this exact target.
        const unsigned int* links[4]={source.homeHand,child.parent,child.owner,child.persistent};
        for (unsigned int i=0;i<4;++i) {
            if (nativeNullLink(links[i])) continue;
            RootObject* owner=resolveObjectByHand(links[i]);unsigned int ownerHand[5]={0};
            if (!owner || !readObjectHand(owner,ownerHand) || memcmp(ownerHand,links[i],20) ||
                world->getIsInKillList(owner) || (owner->owner && owner->owner->isPlayer)) {
#ifdef KENSHICOOP_HARNESS
                observedGroupGuardFailure("pickup_owner_identity_or_retirement",source,false,h,links[i]);
#endif
                return originalGroupPickupRejected("native-owner-identity-or-retirement");
            }
            if (links[i][0]==(unsigned int)BUILDING) {
                if (!nonPlayerBuilding(static_cast<Building*>(owner)))
                    return originalGroupPickupRejected("player-or-ineligible-building");
            } else if (i==0 || links[i][0]!=(unsigned int)CHARACTER ||
                       isPlayerSquad(world,static_cast<Character*>(owner)))
                return originalGroupPickupRejected("player-or-ineligible-owner");
        }
        // The strict native read checks the complete loaded item census,
        // serialized type-83 child and current registered source together.
        NativeEnvironmentGroupRead currentGroup={};
        if (!readNativeEnvironmentGroupByIdentity(world,source.sourceName,source.instanceID,
                source.groupSID,source.placement,&currentGroup) || !currentGroup.hasChild ||
            memcmp(&currentGroup.source,&source,sizeof(source)) ||
            memcmp(currentGroup.child.hand,h,20) ||
            memcmp(currentGroup.child.parent,child.parent,20) ||
            memcmp(currentGroup.child.owner,child.owner,20) ||
            memcmp(currentGroup.child.persistent,child.persistent,20) ||
            !environment::sameNative(currentGroup.child.state,child.state))
            return originalGroupPickupRejected("complete-native-group-read");
        EnvironmentItemObject observed=child.state;
        if (!anchor(world,child.parent,&observed.parent) ||
            !anchor(world,child.owner,&observed.properOwner) ||
            !anchor(world,child.persistent,&observed.persistentOwner))
            return originalGroupPickupRejected("native-parent-or-owner-anchor");
        Guard guard;
        if (capturedWorld!=world || capturedWorldIdentityGeneration!=worldGeneration ||
            currentOriginRevisionLocked()!=revision || groundItemIdentityGeneration()!=worldGeneration ||
            excluded.count(Key(h)))
            return originalGroupPickupRejected("captured-source-revision-changed");
        unsigned int matches=0;
        for (std::map<std::pair<i32,i32>,std::vector<EnvironmentNativeRow> >::const_iterator region=capturedGroups.begin();
             region!=capturedGroups.end();++region) {
            if (!regionCertificateCurrentLocked(region->first)) continue;
            for (unsigned int i=0;i<region->second.size();++i) {
                const EnvironmentNativeRow& row=region->second[i];
                if (memcmp(row.hand,h,20)) continue;
                if (++matches!=1 || !row.object.group.present || !row.object.group.occupied ||
                    memcmp(&row.groupSource,&source,sizeof(source)))
                    return originalGroupPickupRejected("cached-group-identity-or-duplicate");
                EnvironmentItemObject expected=row.object;memset(&expected.group,0,sizeof(expected.group));
                if (!environment::sameNative(observed,expected))
                    return originalGroupPickupRejected("cached-native-state-mismatch");
                if (joinWorld) {
                    std::map<std::pair<i32,i32>,std::map<Key,EnvironmentNativeRow> >::const_iterator ack=acknowledgedGroups.find(region->first);
                    if (ack==acknowledgedGroups.end())
                        return originalGroupPickupRejected("join-acknowledgment-missing");
                    std::map<Key,EnvironmentNativeRow>::const_iterator member=ack->second.find(Key(h));
                    if (member==ack->second.end() ||
                        memcmp(&member->second.groupSource,&source,sizeof(source)) ||
                        !environment::sameNative(member->second.object,row.object))
                        return originalGroupPickupRejected("join-acknowledgment-state-mismatch");
                }
            }
        }
        if (matches!=1) return originalGroupPickupRejected("no-current-ready-source-match");
        return true;
}
bool environmentOriginalGroupPickupReady(Item* item,const unsigned int h[5]) {
#ifdef KENSHICOOP_HARNESS
    // Diagnostic for this invocation only; never an authority/census certificate.
    originalGroupPickupRejectReason=0;originalGroupPickupFault=0;
#endif
    __try { return originalGroupPickupReadyImpl(item,h); }
    __except(EXCEPTION_EXECUTE_HANDLER) {
#ifdef KENSHICOOP_HARNESS
        originalGroupPickupFault=GetExceptionCode();
#endif
        return originalGroupPickupRejected("native-fault");
    }
}
int environmentItemInteraction(const unsigned int h[5]) {
    if (!hooksReady || !h) return 0;
    bool managed=false,join=false;GameWorld* world=0;unsigned int worldGeneration=0;
    { Guard guard;join=joinWorld;managed=births.count(Key(h))!=0;if (excluded.count(Key(h))) return 0;world=capturedWorld;worldGeneration=capturedWorldIdentityGeneration; }
    Item* loose=0;
    if (looseNonPlayerItem(h,&loose)) {
        NativeLoadedWorldItemSource loaded={};
        if (readNativeZoneLoadedItemSource(loose,&loaded)) {
            // Provenance names the load source only. Pickup permission also
            // requires this exact hand in the last complete physical census.
            if (!world || worldGeneration!=loaded.identityGeneration ||
                worldGeneration!=groundItemIdentityGeneration()) return -1;
            EnvironmentItemObject current={};
            if (!describe(world,h,&current,&loaded)) return -1;
            int x=0,z=0;
            if (!cellAt(world,current.x,current.z,&x,&z) ||
                x!=loaded.zoneX || z!=loaded.zoneZ) return -1;
            const bool onGround=physicalItemIsOnGround(loose);
            Guard guard;
            const std::pair<i32,i32> region(x,z);
            const std::map<std::pair<i32,i32>,std::map<Key,LoadedWorldObserved> >::const_iterator rows=capturedLoaded.find(region);
            if (capturedWorld!=world || capturedWorldIdentityGeneration!=worldGeneration ||
                excluded.count(Key(h)) || !regionCertificateCurrentLocked(region) ||
                rows==capturedLoaded.end()) return -1;
            const std::map<Key,LoadedWorldObserved>::const_iterator member=rows->second.find(Key(h));
            return member!=rows->second.end() && member->second.nativeOnGround==onGround &&
                environment::same(member->second.object,current)?1:-1;
        }
        if (!managed) return -1; // unknown loose objects stay guarded
    }
    if (!join) return 1;
    if (worldGeneration!=groundItemIdentityGeneration()) world=0;
    NativeEnvironmentGroupSource source={};
    const int groupClass=interactionGroupSource(h,&source);
    if (groupClass==2) return 0;
    if (groupClass<0 || groupClass==3) return -1;
    if (groupClass==1) return environmentOriginalGroupPickupReady(
        static_cast<Item*>(resolveObjectByHand(h)),h)?1:-1;
    EnvironmentItemObject object;
    if (!describe(world,h,&object)) return managed?-1:0;
    if (!managed) return 0; // unknown saved objects are never adopted or permission-managed
    i32 x=0,z=0;
    if (!proceduralRegionAtObject(resolveObjectByHand(h),&x,&z)) return -1;
    Guard guard;
    if (!joinWorld) return 1;
    if (excluded.count(Key(h))) return 0;
    return regionCertificateCurrentLocked(std::make_pair(x,z)) ? 1 : -1;
}
bool captureEnvironmentItems(GameWorld* world,i32 x,i32 z,std::vector<EnvironmentNativeRow>& out,
        procedural::NativeCensusFence* census,const EnvironmentGroupCensus* groups,bool canonicalLoaded,
        bool observeFailure) {
#ifdef KENSHICOOP_HARNESS
    CaptureFailureObservation observation(observeFailure);
#else
    (void)observeFailure;
#endif
    if (census) census->reset();
    CaptureProofAttempt attempt(x,z);
    out.clear();
    if (!hooksReady) return attempt.reject("capture-hooks-unready");
    if (InterlockedCompareExchange(&active,0,0)!=0) return attempt.reject("capture-active-mutation");
    if (!proceduralRegionGenerationIdle(world,x,z)) return attempt.reject("capture-region-generation-not-idle");
    const unsigned int identityGenerationAtStart=groundItemIdentityGeneration();
    std::vector<Ogre::Vector3> pending;u64 revision=0,loadedSourceRevision=0;
    { Guard guard;loadedSourceRevision=nativeLoadedWorldItemSourceRevision();
      revision=currentOriginRevisionLocked();if (!revision || !loadedSourceRevision) return attempt.reject("capture-source-revision");if (census) census->begin(revision);
      for (std::map<void*,Ticket>::const_iterator it=tickets.begin();it!=tickets.end();++it) pending.push_back(it->second.position);
      for (std::map<Item*,DeferredItem>::const_iterator it=delayedItems.begin();it!=delayedItems.end();++it) pending.push_back(it->second.position);
    }
    for (unsigned i=0;i<pending.size();++i) {
        int rx,rz;if (!cellAt(world,pending[i].x,pending[i].z,&rx,&rz) || (rx==x && rz==z)) return attempt.reject("capture-pending-generation");
    }
    EnvironmentGroupCensus freshGroups;
    if (!groups) {
        if (!captureEnvironmentGroupCensus(world,freshGroups)) return attempt.reject("capture-group-census");
        groups=&freshGroups;
    }
    std::set<Key> groupChildren;
    const char* groupFailure=0;
    if (!appendNativeGroups(world,x,z,*groups,out,groupChildren,&groupFailure)) { out.clear();return attempt.reject(groupFailure); }
    static GroundItemRow ground[ENVIRONMENT_ITEMS_MAX];GroundItemCensusStatus status;
    const unsigned n=captureLoadedEnvironmentItemCandidates(world,ground,ENVIRONMENT_ITEMS_MAX,&status);
    if (!status.complete || n>=ENVIRONMENT_ITEMS_MAX) { out.clear();return attempt.reject("capture-ground-census"); }
    std::map<Key,LoadedWorldObserved> capturedLoadedRows;
    for (unsigned i=0;i<n;++i) {
        if (ground[i].zoneX!=x || ground[i].zoneY!=z) continue;
        const Key key(ground[i].hand);bool known=false,replica=false,skip=false;Item* birthItem=0;
        { Guard guard;skip=excluded.count(key)!=0;std::map<Key,Birth>::const_iterator it=births.find(key);
          known=it!=births.end() && it->second.generation==generation &&
              it->second.identityGeneration==identityGenerationAtStart;
          if (known) { replica=it->second.replica;birthItem=it->second.item; } }
        if (skip) {
            RootObject* excludedRoot=resolveObjectByHand(ground[i].hand);
            NativeLoadedWorldItemSource excludedSource={};
            if (excludedRoot && excludedRoot->typeIsAnItem() &&
                readNativeZoneLoadedItemSource(static_cast<Item*>(excludedRoot),&excludedSource)) {
                out.clear();return attempt.reject("capture-excluded-loaded-source",ground[i].hand,0,&excludedSource);
            }
            continue;
        }
        if (groupChildren.count(key)) continue;
        const int groupBound=candidateGroupBound(ground[i].hand);
        if (groupBound<0) { out.clear();return attempt.reject("capture-unreadable-group-binding",ground[i].hand); }
        if (groupBound) {
            if (unclassifiedCandidate(ground[i])) { out.clear();return attempt.reject("capture-unclassified-group-child",ground[i].hand); }
            continue; // Positively player-owned groups are never adopted.
        }
        NativeLoadedWorldItemSource source={};
        u64 sourceRecordToken=0;
        RootObject* candidate=resolveObjectByHand(ground[i].hand);
        if (known && candidate!=birthItem) {
            out.clear();return attempt.reject("capture-birth-native-object-changed",ground[i].hand);
        }
        const bool sourceObserved=candidate && candidate->typeIsAnItem() &&
            readNativeZoneLoadedItemSource(static_cast<Item*>(candidate),&source,&sourceRecordToken);
        if (known && sourceObserved) { out.clear();return attempt.reject("capture-conflicting-origins",ground[i].hand,0,&source); } // conflicting origins cannot become deletable
        const bool loaded=!known && sourceObserved;
        if (loaded) {
            if (source.zoneX!=x || source.zoneZ!=z) {
                out.clear();return attempt.reject("capture-loaded-source-region",ground[i].hand,0,&source);
            }
            if (memcmp(source.hand,ground[i].hand,20)) {
                out.clear();return attempt.reject("capture-loaded-source-hand",ground[i].hand,0,&source);
            }
            if (source.identityGeneration!=identityGenerationAtStart) {
                out.clear();return attempt.reject("capture-loaded-source-generation",ground[i].hand,0,&source);
            }
            if (out.size()>=ENVIRONMENT_ITEMS_MAX) {
                out.clear();return attempt.reject("capture-loaded-object-cap",ground[i].hand,0,&source);
            }
            EnvironmentNativeRow row={};
            const char* failure="describe-unknown";unsigned int failedAnchor[5]={0};
            if (!describe(world,ground[i].hand,&row.object,&source,&failure,failedAnchor)) {
                out.clear();return attempt.reject(failure,ground[i].hand,failedAnchor,&source);
            }
            row.localLoadedSource=row.object.loadedSource;
            memcpy(row.loadedWitness.hand,source.hand,sizeof(source.hand));
            row.loadedWitness.identityGeneration=source.identityGeneration;
            row.loadedWitness.sourceRevision=loadedSourceRevision;
            row.loadedWitness.sourceRecordToken=sourceRecordToken;
            row.loadedWitness.nativeOnGround=ground[i].nativeOnGround;
            LoadedWorldObserved observed={};
            observed.object=row.object;observed.nativeOnGround=ground[i].nativeOnGround;
            if (!capturedLoadedRows.insert(std::make_pair(key,observed)).second) { out.clear();return attempt.reject("capture-duplicate-loaded-hand",ground[i].hand,0,&source); }
            memcpy(row.hand,ground[i].hand,20);out.push_back(row);continue;
        }
        if (!known && unclassifiedCandidate(ground[i])) { out.clear();return attempt.reject("capture-unclassified-standalone",ground[i].hand); }
        if (!known) continue; // Only positively player-owned candidates can reach here.
        EnvironmentNativeRow row={};
        const char* failure="describe-unknown";unsigned int failedAnchor[5]={0};
        bool savedInputRequired=canonicalLoaded && !joinWorld && loadedAliasRequired && !replica &&
            environment::loadedItemTypeValid(ground[i].hand[0]);
        SerializedNativeRecord saved={};
        if (savedInputRequired) {
            Guard guard;
            const std::map<Key,SerializedNativeRecord>::const_iterator native=sealedLoadedAliases.proceduralObjects.find(key);
            if (native!=sealedLoadedAliases.proceduralObjects.end()) saved=native->second;
            else if (unserializedProceduralBirthLocked(key)) savedInputRequired=false;
            else { out.clear();return attempt.reject("capture-procedural-save-output-missing",ground[i].hand); }
        }
        if (savedInputRequired) {
            GroundItemIdentityRow input={};bool onGround=false;
            if (candidate!=saved.item ||
                !readProceduralNative(world,saved.item,ground[i].hand,&row.object,&onGround,&failure,&input) ||
                onGround!=ground[i].nativeOnGround || !sameProceduralInput(saved.input,input)) {
                out.clear();return attempt.reject("capture-procedural-native-input-changed",ground[i].hand);
            }
        } else if (!describe(world,ground[i].hand,&row.object,0,&failure,failedAnchor,true)) {
            out.clear();return attempt.reject(failure,ground[i].hand,failedAnchor);
        }
        if (out.size()>=ENVIRONMENT_ITEMS_MAX) { out.clear();return attempt.reject("capture-object-cap",ground[i].hand); }
        row.serializedWitness.nativeOnGround=ground[i].nativeOnGround;
        row.runtimeWitness.object=birthItem;row.runtimeWitness.nativeOnGround=ground[i].nativeOnGround;
        memcpy(row.hand,ground[i].hand,20);row.replica=replica;out.push_back(row);
    }
    if (identityGenerationAtStart!=groundItemIdentityGeneration() ||
        InterlockedCompareExchange(&active,0,0)!=0 || !proceduralRegionGenerationIdle(world,x,z)) { out.clear();return attempt.reject("capture-unstable-world"); }
    std::vector<EnvironmentNativeRow> capturedGroupRows;
    for (unsigned int i=0;i<out.size();++i)
        if (out[i].object.group.present) capturedGroupRows.push_back(out[i]);
    std::sort(capturedGroupRows.begin(),capturedGroupRows.end(),groupRowOrder);
    { Guard guard;
      if (currentOriginRevisionLocked()!=revision ||
          nativeLoadedWorldItemSourceRevision()!=loadedSourceRevision ||
          identityGenerationAtStart!=groundItemIdentityGeneration()) { out.clear();return attempt.reject("capture-revision-changed"); }
      const std::pair<i32,i32> region(x,z);
      std::map<std::pair<i32,i32>,std::vector<EnvironmentNativeRow> >::iterator prior=capturedGroups.find(region);
      std::map<std::pair<i32,i32>,std::map<Key,LoadedWorldObserved> >::iterator priorLoaded=capturedLoaded.find(region);
      const bool groupsChanged=(prior==capturedGroups.end() && !capturedGroupRows.empty()) ||
          (prior!=capturedGroups.end() && !sameGroupRows(prior->second,capturedGroupRows));
      const bool loadedChanged=(priorLoaded==capturedLoaded.end() && !capturedLoadedRows.empty()) ||
          (priorLoaded!=capturedLoaded.end() && !sameLoadedRows(priorLoaded->second,capturedLoadedRows));
      if (groupsChanged || loadedChanged) {
          if (groupsChanged && prior==capturedGroups.end() && capturedGroups.size()>=256) {
              std::map<std::pair<i32,i32>,std::vector<EnvironmentNativeRow> >::iterator victim=capturedGroups.begin();
              while (victim!=capturedGroups.end() && readiness.count(victim->first)) ++victim;
              if (victim==capturedGroups.end()) { out.clear();return attempt.reject("capture-group-cache-cap"); }
              capturedGroups.erase(victim);
          }
          if (loadedChanged && priorLoaded==capturedLoaded.end() && !capturedLoadedRows.empty() &&
              capturedLoaded.size()>=256) {
              std::map<std::pair<i32,i32>,std::map<Key,LoadedWorldObserved> >::iterator victim=capturedLoaded.begin();
              while (victim!=capturedLoaded.end() && readiness.count(victim->first)) ++victim;
              if (victim==capturedLoaded.end()) { out.clear();return attempt.reject("capture-loaded-cache-cap"); }
              canonicalLoadedRegions.erase(victim->first);
              capturedLoaded.erase(victim);
          }
          if (groupsChanged) capturedGroups[region]=capturedGroupRows;
          if (loadedChanged) {
              if (capturedLoadedRows.empty()) capturedLoaded.erase(region);
              else capturedLoaded[region].swap(capturedLoadedRows);
          }
          readiness.erase(region);acknowledgedGroups.erase(region);
          canonicalLoadedRegions.erase(region);
#ifdef KENSHICOOP_HARNESS
          const u64 observationBefore=currentOriginRevisionLocked();
#endif
          // Revoke this region's authority without changing native input
          // revisions. Sibling regions retain the shared, fenced group census.
#ifdef KENSHICOOP_HARNESS
          if (lifecycleTraceEnabled()) {
              char line[512];_snprintf(line,sizeof(line)-1,
                  "[environment-native] OBSERVATION-PUBLISHED observeOnly=1 region=%d,%d identityGeneration=%u groupsChanged=%d loadedChanged=%d nativeMutation=0 revisionBefore=%I64u revisionAfter=%I64u inputCensusCurrent=%d readinessRevoked=1",
                  x,z,identityGenerationAtStart,groupsChanged?1:0,loadedChanged?1:0,
                  observationBefore,currentOriginRevisionLocked(),
                  groups && groups->census.current(currentOriginRevisionLocked())?1:0);
              line[sizeof(line)-1]=0;coop::logLine(line);
          }
#endif
      }
      capturedWorld=world;capturedWorldIdentityGeneration=identityGenerationAtStart;
      std::map<std::pair<i32,i32>,CanonicalLoadedRegion>::iterator published=
          canonicalLoaded?canonicalLoadedRegions.find(region):canonicalLoadedRegions.end();
      if (canonicalLoaded && published!=canonicalLoadedRegions.end()) {
          const CanonicalLoadedRegion& binding=published->second;
          bool valid=joinWorld && binding.world==world && binding.worldToken &&
              binding.load && binding.scope && binding.epoch && binding.census.current(revision) &&
              priorLoaded!=capturedLoaded.end() && priorLoaded->second.size()==binding.rows.size();
          unsigned loadedCount=0;
          for (unsigned i=0;valid && i<out.size();++i) if (out[i].object.loadedSource.present) {
              ++loadedCount;
              const std::map<Key,CanonicalLoadedBinding>::const_iterator member=binding.rows.find(Key(out[i].hand));
              const std::map<Key,LoadedWorldObserved>::const_iterator actual=priorLoaded->second.find(Key(out[i].hand));
              EnvironmentItemObject projected={};
              valid=member!=binding.rows.end() && actual!=priorLoaded->second.end() &&
                  environment::sameLoadedNative(out[i].localLoadedSource,out[i].object.loadedSource) &&
                  environment::projectProtectedLoadedReadback(actual->second.object,out[i].object,
                      member->second.witness,out[i].loadedWitness,identityGenerationAtStart,loadedSourceRevision,
                      member->second.id,member->second.source,projected);
              if (valid) out[i].object=projected;
          }
          if (!valid || loadedCount!=binding.rows.size()) {
              canonicalLoadedRegions.erase(published);out.clear();return attempt.reject("capture-canonical-binding-invalid");
          }
      }
      if (canonicalLoaded && !joinWorld && loadedAliasRequired) {
          if (!loadedAliasHost || loadedAliasWorld!=world || !loadedAliasWorldToken || !loadedAliasLoad ||
              !sealedLoadedAliases.sealed || !sealedLoadedAliases.fingerprint ||
              sealedLoadedAliases.world!=world || sealedLoadedAliases.worldToken!=loadedAliasWorldToken ||
              sealedLoadedAliases.load!=loadedAliasLoad || sealedLoadedAliases.environmentGeneration!=generation ||
              sealedLoadedAliases.identityGeneration!=identityGenerationAtStart || !sealedLoadedAliases.rows.valid() ||
              !sealedLoadedAliases.proceduralRows.valid()) {
              out.clear();return attempt.reject("capture-host-serialized-alias-scope");
          }
          for (unsigned i=0;i<out.size();++i) if (out[i].object.loadedSource.present) {
              EnvironmentLoadedSourceDescriptor alias={};
              if (!environment::sameLoadedNative(out[i].localLoadedSource,out[i].object.loadedSource) ||
                  !sealedLoadedAliases.rows.find(out[i].object,out[i].loadedWitness,&alias)) {
                  out.clear();return attempt.reject("capture-host-serialized-alias-witness");
              }
              out[i].object.loadedSource=alias; // output only: raw census/provenance/hand remain immutable
          }
          for (unsigned i=0;i<out.size();++i) if (!out[i].object.loadedSource.present &&
              !out[i].object.group.present && !out[i].replica &&
              environment::loadedItemTypeValid(out[i].object.item.itemType)) {
              const Key key(out[i].hand);
              if (sealedLoadedAliases.proceduralObjects.find(key)==sealedLoadedAliases.proceduralObjects.end() &&
                  unserializedProceduralBirthLocked(key)) continue; // live procedural row, not a forged saved identity
              environment::SerializedProceduralWitness witness={};
              memcpy(witness.hand,out[i].hand,sizeof(witness.hand));
              witness.identityGeneration=identityGenerationAtStart;witness.environmentGeneration=generation;
              witness.captureToken=sealedLoadedAliases.token;
              witness.nativeOnGround=out[i].serializedWitness.nativeOnGround;
              EnvironmentLoadedSourceDescriptor alias={};
              if (sealedLoadedAliases.proceduralRows.find(out[i].object,witness,&alias)!=1) {
                  out.clear();return attempt.reject("capture-procedural-save-output-contradiction");
              }
              out[i].serializedWitness=witness;out[i].object.loadedSource=alias;
          }
      }
      for (unsigned i=0;i<out.size();++i) if (environment::runtimePickupSource(out[i].object) &&
          loadedAliasWorld==world && loadedAliasWorldToken && loadedAliasLoad &&
          (joinWorld || unserializedProceduralBirthLocked(Key(out[i].hand)))) {
          const std::map<Key,Birth>::const_iterator birth=births.find(Key(out[i].hand));
          if (birth==births.end() || !birth->second.item ||
              birth->second.item!=out[i].runtimeWitness.object ||
              birth->second.generation!=generation ||
              birth->second.identityGeneration!=identityGenerationAtStart ||
              birth->second.replica!=out[i].replica || !birth->second.bornRevision) {
              out.clear();return attempt.reject("capture-runtime-birth-witness");
          }
          environment::RuntimeProceduralWitness& witness=out[i].runtimeWitness;
          memcpy(witness.hand,out[i].hand,sizeof(witness.hand));
          witness.identityGeneration=identityGenerationAtStart;witness.environmentGeneration=generation;
          witness.worldToken=loadedAliasWorldToken;witness.load=loadedAliasLoad;
          witness.birthRevision=birth->second.bornRevision;
      }
      if (currentOriginRevisionLocked()!=revision ||
          nativeLoadedWorldItemSourceRevision()!=loadedSourceRevision ||
          identityGenerationAtStart!=groundItemIdentityGeneration()) {
          canonicalLoadedRegions.erase(region);out.clear();return attempt.reject("capture-final-revision-changed");
      }
      if (census) census->finish(true,currentOriginRevisionLocked());
    }
    attempt.complete=true;
    return true;
}
bool publishEnvironmentLoadedBindings(GameWorld* world,u64 worldToken,u32 load,i32 x,i32 z,u32 scope,u32 epoch,
        const std::vector<EnvironmentNativeRow>& raw,const environment::Objects& canonical,
        const procedural::NativeCensusFence& census) {
    if (!hooksReady || !lockReady || !world || !worldToken || !load || !scope || !epoch ||
        raw.size()!=canonical.size() || !environment::digest(canonical) ||
        !census.current(environmentOriginRevision())) return false;
    const unsigned identityGeneration=groundItemIdentityGeneration();
    const u64 sourceRevision=nativeLoadedWorldItemSourceRevision();
    std::map<Key,CanonicalLoadedBinding> bindings;
    int protectedRemap=-1;
    for (unsigned i=0;i<raw.size();++i) if (raw[i].object.loadedSource.present) {
        const EnvironmentNativeRow& row=raw[i];
        const EnvironmentItemObject* host=environment::uniqueProtectedLoadedHost(canonical,row.object);
        if (!host) host=environment::uniqueProtectedLoadedHost(canonical,row.object,true);
        if (!host || row.object.loadedSource.zoneX!=x || row.object.loadedSource.zoneZ!=z ||
            !environment::sameLoadedNative(row.localLoadedSource,row.object.loadedSource) ||
            memcmp(row.hand,row.loadedWitness.hand,sizeof(row.hand)) ||
            !environment::protectedLoadedReadbackCurrent(row.loadedWitness,row.loadedWitness,
                identityGeneration,sourceRevision)) return false;
        // Both directions use the same complete, read-only saved-source census.
        if (environment::protectedLoadedCensusIndex(canonical,raw,*host,protectedRemap)!=i) return false;
        CanonicalLoadedBinding binding;
        binding.witness=row.loadedWitness;
        binding.id=host->id;binding.source=host->loadedSource;
        if (!bindings.insert(std::make_pair(Key(row.hand),binding)).second) return false;
    }
    Guard guard;const std::pair<i32,i32> region(x,z);
    canonicalLoadedRegions.erase(region);
    if (!joinWorld || capturedWorld!=world || capturedWorldIdentityGeneration!=identityGeneration ||
        identityGeneration!=groundItemIdentityGeneration() ||
        sourceRevision!=nativeLoadedWorldItemSourceRevision() ||
        !census.current(currentOriginRevisionLocked())) return false;
    const std::map<std::pair<i32,i32>,std::map<Key,LoadedWorldObserved> >::const_iterator captured=capturedLoaded.find(region);
    if (!bindings.empty() && (captured==capturedLoaded.end() || captured->second.size()!=bindings.size())) return false;
    for (unsigned i=0;i<raw.size();++i) if (raw[i].object.loadedSource.present) {
        const std::map<Key,LoadedWorldObserved>::const_iterator actual=captured->second.find(Key(raw[i].hand));
        if (excluded.count(Key(raw[i].hand)) || actual==captured->second.end() ||
            actual->second.nativeOnGround!=raw[i].loadedWitness.nativeOnGround ||
            !environment::same(actual->second.object,raw[i].object)) return false;
    }
    if (bindings.empty()) return true;
    CanonicalLoadedRegion& published=canonicalLoadedRegions[region];
    published.world=world;published.worldToken=worldToken;published.load=load;
    published.scope=scope;published.epoch=epoch;published.census=census;published.rows.swap(bindings);
    return true;
}
namespace {
bool repairLoadedFixedNative(GameWorld* world,const EnvironmentNativeRow& source,
        const EnvironmentItemObject& wanted,bool* changed) {
    __try {
        Item* item=0;
        if (!environmentPickupSourceCurrent(world,source) ||
            !looseNonPlayerItem(source.hand,&item) || !item ||
            source.loadedWitness.sourceRevision!=nativeLoadedWorldItemSourceRevision()) return false;
        void* physical=item->physical;void* entity=item->physicalEntity;
        // SDK Item.h exposes this native bool at 0x1D9. assignNative's activate
        // path also rebuilds placement/physics; do not invoke it for this bit.
        const bool fixed=(wanted.flags&ENV_FIXED)!=0;
        if (item->fixedPhysicalPosition==fixed) return false;
        item->fixedPhysicalPosition=fixed;*changed=true;
        NativeLoadedWorldItemSource native={};u64 token=0;
        EnvironmentItemObject actual={};
        if (resolveObjectByHand(source.hand)!=item || item->physical!=physical ||
            item->physicalEntity!=entity || !readNativeZoneLoadedItemSource(item,&native,&token) ||
            token!=source.loadedWitness.sourceRecordToken ||
            native.identityGeneration!=source.loadedWitness.identityGeneration ||
            memcmp(native.hand,source.hand,sizeof(source.hand)) ||
            !describe(world,source.hand,&actual,&native) ||
            !environment::sameLoadedNative(actual.loadedSource,source.localLoadedSource) ||
            !environment::sameProtectedLoadedWitness(wanted,actual)) return false;
        EnvironmentNativeRow after=source;after.object=actual;
        return environmentPickupSourceCurrent(world,after) &&
            source.loadedWitness.sourceRevision==nativeLoadedWorldItemSourceRevision() &&
            resolveObjectByHand(source.hand)==item && item->physical==physical &&
            item->physicalEntity==entity;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}
bool repairEnvironmentLoadedFixedPosition(GameWorld* world,u64 worldToken,u32 load,i32 x,i32 z,
        const EnvironmentNativeRow& source,const EnvironmentItemObject& wanted,
        const procedural::NativeCensusFence& census) {
    if (!hooksReady || !lockReady || !world || !worldToken || !load || source.replica ||
        source.serializedWitness.captureToken || source.object.loadedSource.zoneX!=x ||
        source.object.loadedSource.zoneZ!=z ||
        !environment::protectedLoadedFixedPositionRepair(wanted,source.object) ||
        !environment::sameLoadedNative(source.localLoadedSource,source.object.loadedSource) ||
        !proceduralRegionGenerationIdle(world,x,z)) return false;
    Guard guard;const std::pair<i32,i32> region(x,z);const Key key(source.hand);
    if (!joinWorld || loadedAliasHost || loadedAliasWorld!=world ||
        loadedAliasWorldToken!=worldToken || loadedAliasLoad!=load ||
        capturedWorld!=world || capturedWorldIdentityGeneration!=groundItemIdentityGeneration() ||
        InterlockedCompareExchange(&active,0,0)!=0 || births.count(key) || excluded.count(key) ||
        !census.current(currentOriginRevisionLocked()) ||
        !environment::protectedLoadedReadbackCurrent(source.loadedWitness,source.loadedWitness,
            groundItemIdentityGeneration(),nativeLoadedWorldItemSourceRevision())) return false;
    const std::map<std::pair<i32,i32>,std::map<Key,LoadedWorldObserved> >::const_iterator captured=capturedLoaded.find(region);
    if (captured==capturedLoaded.end()) return false;
    unsigned keys=0;
    for (std::map<Key,LoadedWorldObserved>::const_iterator it=captured->second.begin();
            it!=captured->second.end();++it)
        if (environment::sameLoadedKey(source.object.loadedSource,it->second.object.loadedSource)) ++keys;
    const std::map<Key,LoadedWorldObserved>::const_iterator member=captured->second.find(key);
    if (keys!=1 || member==captured->second.end() ||
        member->second.nativeOnGround!=source.loadedWitness.nativeOnGround ||
        !environment::same(member->second.object,source.object)) return false;
    bool changed=false;
    const bool repaired=repairLoadedFixedNative(world,source,wanted,&changed);
    if (changed) {
        // Never normalize the captured row. Its real pre-state is now stale;
        // force a fresh full census before ordinary association and ACK.
        ++journalRevision;readiness.clear();acknowledgedGroups.clear();
        canonicalLoadedRegions.clear();
    }
    return repaired;
}
static bool spawnUnambiguous(GameWorld* world,const EnvironmentItemObject& o) {
    int x,z;if (!cellAt(world,o.x,o.z,&x,&z)) return false;
    static GroundItemRow rows[ENVIRONMENT_ITEMS_MAX];GroundItemCensusStatus status;
    const unsigned n=captureLoadedEnvironmentItemCandidates(world,rows,ENVIRONMENT_ITEMS_MAX,&status);
    if (!status.complete || n>=ENVIRONMENT_ITEMS_MAX) return false;
    for (unsigned i=0;i<n;++i) {
        if (rows[i].zoneX!=x || rows[i].zoneY!=z) continue;
        bool spoken=false;
        { Guard guard;spoken=births.count(Key(rows[i].hand))!=0 || excluded.count(Key(rows[i].hand))!=0; }
        if (spoken) continue;
        GroundItemIdentityRow native;
        if (!readGroundItemIdentity(rows[i].hand,&native) || native.identityTruncated) return false;
        // Unknown same-template objects are not evidence of a missing replica.
        // Defer, rather than fabricate a second copy or appropriate/delete one.
        if (native.item.itemType==o.item.itemType && !strcmp(native.item.stringID,o.item.stringID)) return false;
    }
    return true;
}
static bool createPreflightRejected(const EnvironmentItemObject& o,const char* reason) {
#ifdef KENSHICOOP_HARNESS
    static volatile LONG count=0;
    if (InterlockedIncrement(&count)<=128) {
        char line[512];
        _snprintf(line,sizeof(line)-1,
            "[env-items] CREATE-PREFLIGHT-REJECT id=%llu sid=%.47s reason=%s parentType=%u ownerType=%u persistentType=%u persistentSid=%.47s persistentPos=%.3f,%.3f,%.3f",
            (unsigned long long)o.id,o.item.stringID,reason,(unsigned)o.parent.type,
            (unsigned)o.properOwner.type,(unsigned)o.persistentOwner.type,
            o.persistentOwner.sid,o.persistentOwner.x,o.persistentOwner.y,o.persistentOwner.z);
        line[sizeof(line)-1]='\0';logNativeEnvironmentObservation(line);
    }
#endif
    return false;
}
bool environmentPreflight(GameWorld* world,const EnvironmentItemObject& o,unsigned int parent[5],unsigned int owner[5],unsigned int persistent[5]) {
    if (!hooksReady) return createPreflightRejected(o,"hooks");
    if (!environment::mutableStandalone(o)) return createPreflightRejected(o,"shape");
    if (!world) return createPreflightRejected(o,"world");
    if (!world->theFactory) return createPreflightRejected(o,"factory");
    if (!spawnUnambiguous(world,o)) return createPreflightRejected(o,"spawn_unambiguous");
    __try {
        if (!world->theFactory->todoList.empty()) return createPreflightRejected(o,"factory_pending");
        if (!world->sysMessageList.empty()) return createPreflightRejected(o,"system_pending");
        if (!findItemTemplateImpl(world,o.item.stringID,o.item.itemType)) return createPreflightRejected(o,"template");
        if (!resolveAnchor(world,o.parent,parent)) return createPreflightRejected(o,"parent");
        if (!resolveAnchor(world,o.properOwner,owner)) return createPreflightRejected(o,"owner");
        if (o.persistentOwner.present && o.persistentOwner.type==(u32)NEST) {
            const char* failure="persistent_owner";
            if (!resolveNativeNestAnchor(world,o.persistentOwner,persistent,&failure))
                return createPreflightRejected(o,failure);
        } else
        if (!resolveAnchor(world,o.persistentOwner,persistent)) return createPreflightRejected(o,"persistent_owner");
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return createPreflightRejected(o,"native_fault"); }
}
static bool sameGroupRoot(const EnvironmentGroupDescriptor& a,const EnvironmentGroupDescriptor& b) {
    return environment::sameGroupKey(a,b) &&
        std::fabs(a.x-b.x)<0.01f && std::fabs(a.y-b.y)<0.01f && std::fabs(a.z-b.z)<0.01f &&
        std::fabs(a.rotationW-b.rotationW)<0.0001f && std::fabs(a.rotationX-b.rotationX)<0.0001f &&
        std::fabs(a.rotationY-b.rotationY)<0.0001f && std::fabs(a.rotationZ-b.rotationZ)<0.0001f;
}
static bool groupRequest(const EnvironmentNativeRow& local,const EnvironmentItemObject& wanted) {
    const EnvironmentGroupDescriptor& key=local.object.group;
    return local.groupSource.complete &&
        local.groupSource.identityGeneration==groundItemIdentityGeneration() &&
        environment::valid(local.object) && environment::valid(wanted) &&
        key.present==1 && wanted.group.present==1 &&
        !strcmp(key.source,local.groupSource.sourceName) &&
        !strcmp(key.instance,local.groupSource.instanceID) &&
        !strcmp(key.sid,local.groupSource.groupSID) &&
        !environment::compareGroupPlacement(key.placement,local.groupSource.placement) &&
        sameGroupRoot(key,wanted.group) &&
        (key.occupied!=0)==(local.hand[3]!=0 || local.hand[4]!=0);
}
bool environmentPreflightGroup(GameWorld* world,const EnvironmentNativeRow& local,
        const EnvironmentItemObject& wanted,const EnvironmentGroupCensus& groups) {
    if (!hooksReady || !world || !groupRequest(local,wanted) ||
        !currentGroupCensus(world,groups)) return false;
    const u64 revision=environmentOriginRevision();
    NativeEnvironmentGroupRead refreshed={};
    const NativeEnvironmentGroupSource& source=local.groupSource;
    const NativeEnvironmentGroupRead* current=0;
    if (environment::sameNative(local.object,wanted)) {
        // Only this update's complete native capture may replace a second save.
        // Keep exact source/child binding and all live/anchor checks below.
        for (unsigned int i=0;i<groups.rows.size();++i)
            if (!memcmp(groups.rows[i].source.groupHand,source.groupHand,20)) {
                if (current) return false;
                current=&groups.rows[i];
            }
    } else {
        if (!readNativeEnvironmentGroupByIdentity(world,source.sourceName,source.instanceID,
                source.groupSID,source.placement,&refreshed)) return false;
        current=&refreshed;
    }
    if (!current || memcmp(&current->source,&source,sizeof(source)) ||
        current->hasChild!=(local.object.group.occupied!=0) ||
        (current->hasChild && memcmp(current->child.hand,local.hand,20))) return false;
    int x,z;if (!cellAt(world,local.object.group.x,local.object.group.z,&x,&z)) return false;
    EnvironmentNativeRow row={};bool included=false;
    if (!nativeGroupRow(world,*current,x,z,&row,&included) || !included ||
        !environment::sameGroupKey(row.object.group,local.object.group) ||
        !environment::sameNative(row.object,local.object) ||
        (wanted.group.occupied &&
        !findItemTemplateImpl(world,wanted.item.stringID,(unsigned int)ITEM))) return false;
    unsigned int parent[5],owner[5],persistent[5];
    return resolveAnchor(world,wanted.parent,parent) &&
        resolveAnchor(world,wanted.properOwner,owner) &&
        resolveAnchor(world,wanted.persistentOwner,persistent) &&
        revision==environmentOriginRevision() &&
        InterlockedCompareExchange(&active,0,0)==0 &&
        source.identityGeneration==groundItemIdentityGeneration() &&
        currentGroupCensus(world,groups);
}
bool reconcileEnvironmentGroup(GameWorld* world,const EnvironmentNativeRow& local,
        const EnvironmentItemObject& wanted,unsigned int outHand[5]) {
    if (!outHand) return false;
    memset(outHand,0,20);
    if (!world) return observedGroupGuardFailure("adapter_world_missing",local.groupSource,true);
    if (!groupRequest(local,wanted)) return observedGroupGuardFailure("adapter_group_request",local.groupSource,true);
    NativeEnvironmentGroupChildState child;memset(&child,0,sizeof(child));
    const NativeEnvironmentGroupChildState* desired=0;
    if (wanted.group.occupied) {
        if (!resolveAnchor(world,wanted.parent,child.parent))
            return observedGroupGuardFailure("adapter_parent_anchor",local.groupSource,true);
        if (!resolveAnchor(world,wanted.properOwner,child.owner))
            return observedGroupGuardFailure("adapter_owner_anchor",local.groupSource,true);
        if (!resolveAnchor(world,wanted.persistentOwner,child.persistent))
            return observedGroupGuardFailure("adapter_persistent_anchor",local.groupSource,true);
        child.state=wanted;child.state.id=1;
        memset(&child.state.group,0,sizeof(child.state.group));
        memset(&child.state.parent,0,sizeof(child.state.parent));
        memset(&child.state.properOwner,0,sizeof(child.state.properOwner));
        memset(&child.state.persistentOwner,0,sizeof(child.state.persistentOwner));
        if (!environment::valid(child.state))
            return observedGroupGuardFailure("adapter_child_scalar",local.groupSource,true);
        desired=&child;
    }
    if (!reconcileAuthoritativeNativeEnvironmentGroup(world,local.groupSource,local.hand,
        desired,wanted.group.respawnTime,outHand)) return false;
    { Guard guard;++journalRevision;readiness.clear();acknowledgedGroups.clear(); }
    return true;
}
bool environmentSafeToRemove(GameWorld* world,const unsigned int h[5]) {
    if (!lockReady || !h || !hooksReady) return false;
    RootObject* root=resolveObjectByHand(h);
    { Guard guard;std::map<Key,Birth>::const_iterator it=births.find(Key(h));
      if (it==births.end() || it->second.item!=root || it->second.generation!=generation ||
          it->second.identityGeneration!=groundItemIdentityGeneration() || excluded.count(Key(h))) return false; }
    if (candidateGroupBound(h)!=0) return false;
    NativeLoadedWorldItemSource source={};
    if (root && root->typeIsAnItem() &&
        readNativeZoneLoadedItemSource(static_cast<Item*>(root),&source)) return false;
    EnvironmentItemObject object;
    return describe(world,h,&object) && safeNative(world,h);
}
bool removeEnvironmentItem(GameWorld* world,const unsigned int h[5]) {
    if (!environmentSafeToRemove(world,h)) return false;
    RootObject* root=resolveObjectByHand(h);
    if (!root || !removeWorldItemProxy(world,root)) return false;
    Guard guard;births.erase(Key(h));++journalRevision;return true;
}
bool spawnEnvironmentItem(GameWorld* world,const EnvironmentItemObject& object,unsigned int out[5]) {
    memset(out,0,20);unsigned int parent[5],owner[5],persistent[5];
    if (!environmentPreflight(world,object,parent,owner,persistent)) return false;
    Item* item=fabricateEnvironmentItem(world,object.item);if (!item) return false;
    ++replicaDepth;bool assigned=assignNative(item,object,parent,owner,persistent,object.persistentOwner.present!=0);--replicaDepth;
    if (!assigned || !readObjectHand(item,out) || resolveObjectByHand(out)!=item) {
        removeWorldItemProxy(world,item);memset(out,0,20);return false;
    }
    remember(item,true,"authoritative-replica");
    EnvironmentItemObject actual;
    if (!describe(world,out,&actual) || !environment::sameNative(actual,object)) {
        removeWorldItemProxy(world,item);Guard guard;births.erase(Key(out));++journalRevision;memset(out,0,20);return false;
    }
    return true;
}
bool environmentMerchantRoom(GameWorld* world,EnvironmentAnchor* out,i32* x,i32* z) {
    if (!world || !out || !x || !z) return false;
#ifdef KENSHICOOP_HARNESS
    static unsigned traceGeneration=0,traceRows=0,traceSelections=0,traceSuitability=0;
    static DWORD lastTrace=0,lastSuitability=0;
    if (traceGeneration!=generation) { traceGeneration=generation;traceRows=traceSelections=traceSuitability=0;lastTrace=lastSuitability=0; }
    const DWORD now=GetTickCount();
    const bool traceSweep=traceRows<256 && (!lastTrace || now-lastTrace>=5000);
    const bool traceFixture=traceSuitability<8 && (!lastSuitability || now-lastSuitability>=5000);
    if (traceSweep) lastTrace=now;
#endif
    __try {
        if (!world->player || !world->player->getFaction()) return false;
        static DeedRead buildings[1024];
        unsigned n=enumBuildingsNear(world,1000.0f,buildings,1024);if (n>=1024) return false;
        // Ground membership is observation only during pre-arm home selection:
        // entering the exact native trader home may be needed to populate it.
        // Nonempty managed capture and preservation remain admission predicates.
        static GroundItemRow ground[ENVIRONMENT_ITEMS_MAX];
        static unsigned int groundParents[ENVIRONMENT_ITEMS_MAX][5];
        GroundItemCensusStatus status;
        const unsigned groundCount=captureLoadedGroundItems(world,ground,ENVIRONMENT_ITEMS_MAX,&status);
        bool groundComplete=status.complete && groundCount<ENVIRONMENT_ITEMS_MAX;unsigned identitiesRead=0;
        for (unsigned i=0;groundComplete && i<groundCount;++i) {
            GroundItemIdentityRow identity;
            if (!readGroundItemIdentity(ground[i].hand,&identity) || identity.identityTruncated) { groundComplete=false;break; }
            memcpy(groundParents[i],identity.insideBuilding,sizeof(groundParents[i]));++identitiesRead;
        }
        if (!groundComplete) {
#ifdef KENSHICOOP_HARNESS
            if (traceFixture) {
                ++traceSuitability;lastSuitability=now;
                char line[512];_snprintf(line,sizeof(line)-1,
                    "[environment-native] ROOM-FIXTURE observeOnly=1 reason=ground_census_or_identity_incomplete rawComplete=%d ground=%u identitiesRead=%u loading=%u noContent=%u overflow=%u unavailable=%d fault=%d groundObservationOnly=1",
                    status.complete?1:0,groundCount,identitiesRead,status.loadingZones,status.noContentZones,status.overflow,status.unavailable?1:0,status.fault?1:0);
                line[sizeof(line)-1]=0;coop::logLine(line);
            }
#endif
            return false;
        }
        static ContRead traders[128];
        static RoomMerchantRead traderHomes[128];
        bool fallbackRead=false;unsigned fallbackCount=0;
        int selected=-1,selectedX=0,selectedZ=0;
        unsigned merchantHomes=0,nonemptyHomes=0,selectedGround=0;
        EnvironmentAnchor best;
        RoomMerchantRead bestResident,bestMerchant;
        const char* bestRelation="none";
        for (unsigned i=0;i<n;++i) {
            const DeedRead& deed=buildings[i];
            RoomMerchantRead resident,merchant;
            memset(&resident,0,sizeof(resident));resident.player=-1;merchant=resident;
            const char* relation="none";const char* result="reject-unresolved";
            RootObject* root=resolveObjectByHand(deed.hand);
            const bool live=deed.hand[0]==(unsigned int)BUILDING && root && root->getDataType()==BUILDING && !world->getIsInKillList(root);
            int ownerPlayer=-1,buildingPlayer=-1;
            bool residentMerchant=false;
            if (live) {
                Building* building=static_cast<Building*>(root);
                ownerPlayer=(building->owner && (building->owner->isPlayer || building->owner==world->player->getFaction()))?1:0;
                buildingPlayer=building->isThePlayer()?1:0;
                if (g_bldResidentLeaderFn) residentMerchant=readRoomMerchant(world,g_bldResidentLeaderFn(building),&resident);
                merchant=resident;
            }
            do {
                if (deed.resolved!=1) break;
                result="reject-not-live-building";if (!live) break;
                result="reject-player-or-unknown-deed";if (deed.owned!=0) break;
                result="reject-player-building";
                if (ownerPlayer!=0 || buildingPlayer!=0 || !nonPlayerBuilding(static_cast<Building*>(root))) break;
                bool matched=residentMerchant && !memcmp(resident.home,deed.hand,sizeof(deed.hand));
                if (matched) relation="resident-trader-home";
                if (!matched) {
                    // The resident leader need not itself be the trader. Observe
                    // native traders without refreshing stock or issuing AI/UI orders.
                    if (!fallbackRead) {
                        fallbackRead=true;
                        fallbackCount=enumLootInventoriesNear(world,1000.0f,traders,128,false);
                        for (unsigned j=0;j<fallbackCount && j<128;++j) {
                            memset(&traderHomes[j],0,sizeof(traderHomes[j]));traderHomes[j].player=-1;
                            if (traders[j].isTrader!=1) continue;
                            readRoomMerchant(world,static_cast<Character*>(resolveObjectByHand(traders[j].hand)),&traderHomes[j]);
#ifdef KENSHICOOP_HARNESS
                            if (traceSweep && traceRows<256) {
                                const RoomMerchantRead& trader=traderHomes[j];
                                const char* observed=trader.player==0 && trader.homeRead==1 ? "fallback-trader-home-observed" : "fallback-trader-rejected";
                                ++traceRows;traceRoomCandidate(deed,resident,trader,live?1:0,ownerPlayer,buildingPlayer,"native-trader-census-observation",observed,fallbackCount);
                                if (traceRows==256) coop::logLine("[environment-native] ROOM-CANDIDATE-LIMIT cap=256 until=native-record-reset observeOnly=1");
                            }
#endif
                        }
                    }
                    // A saturated bounded census cannot establish a fallback.
                    for (unsigned j=0;j<fallbackCount && fallbackCount<128;++j) {
                        const RoomMerchantRead& trader=traderHomes[j];
                        if (trader.player!=0 || trader.homeRead!=1 ||
                            memcmp(trader.hand,traders[j].hand,sizeof(trader.hand)) ||
                            memcmp(trader.home,deed.hand,sizeof(trader.home))) continue;
                        merchant=trader;matched=true;relation="native-trader-census-home";break;
                    }
                }
                result="reject-no-positive-trader-home";if (!matched) break;
                ++merchantHomes;
                EnvironmentAnchor candidate;
                result="reject-anchor";if (!anchor(world,deed.hand,&candidate)) break;
                int rx,rz;result="reject-cell";if (!cellAt(world,candidate.x,candidate.z,&rx,&rz)) break;
                unsigned roomGround=0;
                for (unsigned j=0;j<groundCount;++j)
                    if (ground[j].zoneX==rx && ground[j].zoneY==rz && !memcmp(groundParents[j],deed.hand,sizeof(deed.hand))) ++roomGround;
                if (roomGround) ++nonemptyHomes;
                // Do not let local handles, actor position or census order pick
                // different homes on the two peers. Order their stable anchors.
                int order=selected<0?-1:strcmp(candidate.instance,best.instance);
                if (!order) order=strcmp(candidate.sid,best.sid);
                if (!order && candidate.x!=best.x) order=candidate.x<best.x?-1:1;
                if (!order && candidate.y!=best.y) order=candidate.y<best.y?-1:1;
                if (!order && candidate.z!=best.z) order=candidate.z<best.z?-1:1;
                result="eligible-stable-later";if (selected>=0 && order>=0) break;
                best=candidate;selected=(int)i;selectedX=rx;selectedZ=rz;selectedGround=roomGround;
                bestResident=resident;bestMerchant=merchant;bestRelation=relation;result="eligible-stable-first-so-far";
            } while (false);
#ifdef KENSHICOOP_HARNESS
            if (traceSweep && traceRows<256) {
                ++traceRows;traceRoomCandidate(deed,resident,merchant,live?1:0,ownerPlayer,buildingPlayer,relation,result,fallbackCount);
                if (traceRows==256) coop::logLine("[environment-native] ROOM-CANDIDATE-LIMIT cap=256 until=native-record-reset observeOnly=1");
            }
#endif
        }
#ifdef KENSHICOOP_HARNESS
        if (traceFixture) {
            ++traceSuitability;lastSuitability=now;
            char line[768];_snprintf(line,sizeof(line)-1,
                "[environment-native] ROOM-FIXTURE observeOnly=1 reason=%s rawComplete=1 ground=%u merchantHomes=%u nonemptyHomes=%u selectedRoomGround=%u sid='%s' instance='%s' selection=stable_anchor groundObservationOnly=1 initializeStock=0",
                selected<0?"no_native_trader_home":"selected_native_trader_home",
                groundCount,merchantHomes,nonemptyHomes,selectedGround,selected<0?"":best.sid,selected<0?"":best.instance);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
#endif
        if (selected<0) return false;
#ifdef KENSHICOOP_HARNESS
        if (traceSelections<8) {
            ++traceSelections;traceRoomCandidate(buildings[selected],bestResident,bestMerchant,1,0,0,bestRelation,"selected-stable-native-trader-home",fallbackCount);
        }
#endif
        *out=best;*x=selectedX;*z=selectedZ;return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
#ifdef KENSHICOOP_HARNESS
        if (traceSweep && traceRows<256) {
            ++traceRows;coop::logLine("[environment-native] ROOM-SELECT-FAULT observeOnly=1 selected=0");
        }
#endif
        return false;
    }
}
#ifdef KENSHICOOP_HARNESS
bool readEnvironmentMerchantRoomFixture(GameWorld* world,const EnvironmentAnchor& wanted,EnvironmentRoomFixtureRead* out) {
    if (!out) return false;
    memset(out,0,sizeof(*out));out->entitiesToLoad=-1;
    if (!world || !wanted.present || wanted.type!=(u32)BUILDING) return false;
    unsigned int room[5]={0,0,0,0,0};float traderX=0,traderY=0,traderZ=0;
    __try {
        if (!world->player || !world->player->getFaction() || !resolveAnchor(world,wanted,room)) return false;
        RootObject* root=resolveObjectByHand(room);
        if (!root || root->getDataType()!=BUILDING || world->getIsInKillList(root)) return false;
        Building* building=static_cast<Building*>(root);
        if (!nonPlayerBuilding(building) || building->owner==world->player->getFaction()) return false;
        Character* trader=g_bldResidentLeaderFn?g_bldResidentLeaderFn(building):0;
        RoomMerchantRead merchant;
        bool matched=readRoomMerchant(world,trader,&merchant) && !memcmp(merchant.home,room,sizeof(room));
        if (!matched) {
            // Match the selector's non-mutating trader census and full native home.
            static ContRead traders[128];
            const unsigned n=enumLootInventoriesNear(world,1000.0f,traders,128,false);
            if (n>=128) return false;
            for (unsigned i=0;i<n;++i) {
                if (traders[i].isTrader!=1) continue;
                trader=static_cast<Character*>(resolveObjectByHand(traders[i].hand));
                if (readRoomMerchant(world,trader,&merchant) &&
                    !memcmp(merchant.hand,traders[i].hand,sizeof(merchant.hand)) &&
                    !memcmp(merchant.home,room,sizeof(room))) { matched=true;break; }
            }
        }
        if (!matched || !readPos(trader,&traderX,&traderY,&traderZ)) return false;
        memcpy(out->room,room,sizeof(out->room));
        out->traderX=traderX;out->traderY=traderY;out->traderZ=traderZ;
        memcpy(out->trader,merchant.hand,sizeof(out->trader));
        copyHand(trader->isIndoors(),out->traderInside);
        // BuildingInterior is opaque in the SDK. Do not initialize it or claim a
        // full interior census from these independently observed shell fields.
        out->interiorPresent=building->myInterior!=0;
        out->entitiesLoaded=building->entitiesLoaded;
        out->entitiesToLoad=building->entitiesToLoad;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        memset(out,0,sizeof(*out));out->entitiesToLoad=-1;return false;
    }
}
#endif
} }

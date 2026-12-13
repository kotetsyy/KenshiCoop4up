#ifndef COOP_ENVIRONMENT_ITEMS_SYNC_H
#define COOP_ENVIRONMENT_ITEMS_SYNC_H
#include "../core/EnvironmentItemsState.h"
#include "../game/EngineEnvironmentItems.h"
#include <deque>
namespace coop {
class NetLink;class Inbound;
class EnvironmentItemsSync {
public:
    EnvironmentItemsSync();
    typedef bool (*PickupRecoveryPublisher)(void*,NetLink&,i32,i32,u32,u32,u32);
    void setPickupRecoveryPublisher(PickupRecoveryPublisher publisher,void* context) {
        pickupPublisher_=publisher;pickupPublisherContext_=context;
    }
    bool sendPickupCatalogue(NetLink&,const InvXferPacket&,u32 recipient);
    bool stageReplicaPickup(const InvXferPacket&);
    bool pickupHistoryApplicable(const InvXferPacket&,const EnvironmentItemObject&) const;
    bool pickupCatalogueRevision(i32 x,i32 z,u32* epoch,u32* digest) const;
    bool sendPickupActorCheckpoint(NetLink&,u32 recipient,const EnvironmentAnchor&,u32 checkpoint,const InvXferPacket* preferred=0);
    bool pickupActorCheckpoint(const u32 actor[5],u32 revision,EnvironmentAnchor&,u32* currentRevision=0) const;
    // Denial-only queries; only pickupActorCheckpoint/current scope can authorize work.
    bool pickupActorCheckpointPending(const u32 actor[5],u32 revision) const;
    u64 pickupControlRevision() const { return controlDrainRevision_; }
    // Incoming inventory controls were classified after the current ENV drain;
    // this releases deletion-only ordering holds, never native pickup authority.
    void pickupControlsDrained();
    void reset();
    void retirePeer(u32 owner);
    void update(GameWorld*,NetLink&,Inbound&,bool host,u32 owner,u64 world,u32 load,bool live);
    bool allLoadedRegionsReady() const;
    // First failing readiness condition (static string) and its region.
    const char* readinessBlocker(i32* x,i32* z) const;
    bool peerReady(u32 owner) const;
    bool regionReady(i32 x,i32 z) const;
    // Native scenario receives the actual reconciled authoritative set.
    bool queryRegion(i32 x,i32 z,u32* epoch,u32* digest,unsigned* count) const;
    bool queryItem(const unsigned int hand[5],u64* id,u32* epoch,u32* digest) const;
    bool queryGroup(const EnvironmentGroupDescriptor&,u64* id,u32* epoch,u32* digest) const;
    bool queryScope(i32 x,i32 z,u64* world,u32* load,u32* scope) const;
#ifdef KENSHICOOP_HARNESS
    // Read-only HOST catalogue transition classification, never actor authority,
    // native closure or READY. expected.xferId is zero; no actor grant is inferred.
    // target remains a zero-object ENV_END. desired is the authenticated selected
    // snapshot row; pending and complete independently attest exact native
    // phases, never inferred from the absence of unresolved/pending state.
    bool observePickupHandoff(const InvXferPacket& expected,const unsigned int expectedOldHand[5],
        EnvironmentItemPacket& target,EnvironmentItemObject& desired,
        bool& nativeOperationPending,bool& nativeOperationComplete) const;
#endif
    // A pickup addresses the current complete catalogue, never a native hand on wire.
    bool describePickup(const unsigned int child[5],InvXferPacket&,engine::EnvironmentNativeRow* native=0) const;
    bool validatePickup(const InvXferPacket&,engine::EnvironmentNativeRow&) const;
    bool bindReplicaPickup(const InvXferPacket&,engine::EnvironmentNativeRow&) const;
    bool replicaPickupCommand(const InvXferPacket&,u32 recipient,u32 checkpoint,InvXferPacket&) const;
    bool reservePickup(const InvXferPacket&);
    void provePickup(const InvXferPacket&);
    void releasePickup(const InvXferPacket&);
    bool pickupReplicaSourceRevoked(const InvXferPacket&) const;
    bool pickupScopeCurrent(const InvXferPacket&) const;
    bool pickupScopePending(const InvXferPacket&) const;
    bool pickupReservationCurrent(const InvXferPacket&) const;
    bool pickupPublished(const InvXferPacket&,const EnvironmentItemObject&,u32* epoch,u32* digest=0) const;
    bool pickupAcknowledged(const InvXferPacket&,u32 epoch) const;
    bool pickupRecoveryCurrent(const InvXferPacket&,const EnvironmentItemObject& source,bool consumed,bool acknowledged=false) const;
    u32 pickupPeerMask(const InvXferPacket&) const;
private:
    typedef std::pair<i32,i32> Key;
    struct Hand { unsigned int value[5];Hand(){ memset(value,0,sizeof(value)); } };
    struct PendingGroup {
        engine::EnvironmentNativeRow local;
        EnvironmentItemObject wanted;
    };
    struct Region {
        u32 epoch,scopeId,lastRequest,lastSend;
        u32 pickupOwner,pickupId,pickupLoadId,pickupNativeScope,pickupControlsEpoch;
        u64 pickupObject;
        u64 sourceLoadEpoch;
        bool pickupProven;
        EnvironmentItemObject pickupSource;
        bool loaded,complete,ready,retiring;
        environment::Objects objects;
        environment::Snapshot snapshot;
        // HISTORY is authenticated historical evidence only, never READY/ACK.
        environment::PickupCatalogueHistory pickupCatalogues;
        std::map<u32,environment::PickupHistorySnapshot> historyReceiving;
        std::map<u64,InvXferPacket> replicaGrants;
        std::map<environment::PickupActorKey,environment::PickupActorCheckpoint> actorCheckpoints;
        procedural::NativeCensusFence nativeCensus;
        std::map<u64,Hand> bindings;
        std::map<u64,PendingGroup> pendingGroups;
        u32 requestedScope[MAX_PLAYERS];
#ifdef KENSHICOOP_HARNESS
        u32 lastPendingTrace,pendingTraceRows;
#endif
        Region():loaded(false),complete(false),ready(false),retiring(false),epoch(0),scopeId(0),lastRequest(0),lastSend(0),
            pickupOwner(0),pickupId(0),pickupLoadId(0),pickupNativeScope(0),pickupControlsEpoch(0),pickupObject(0),sourceLoadEpoch(0),pickupProven(false) {
            memset(requested,0,sizeof(requested));memset(acknowledged,0,sizeof(acknowledged));memset(requestedScope,0,sizeof(requestedScope));
            memset(&pickupSource,0,sizeof(pickupSource));
#ifdef KENSHICOOP_HARNESS
            lastPendingTrace=pendingTraceRows=0;
#endif
        }
        u32 requested[MAX_PLAYERS],acknowledged[MAX_PLAYERS];
    };
    std::map<Key,Region> regions_;
    procedural::PeerScope scopes_[MAX_PLAYERS];
    procedural::NativeCensusFence nativeCensus_;
    engine::EnvironmentGroupCensus groupCensus_;
    std::vector<const EnvironmentAnchor*> actorAnchors_; // capacity reused, contents only during seed pass
    GameWorld* nativeWorld_;
    u64 world_,nextId_;u32 load_,owner_,lastScan_;bool host_,complete_,committed_;
    u64 controlDrainRevision_;
    EnvironmentItemPacket control(const Key&,u8 operation,u32 epoch,u32 load,u32 target) const;
    bool captureHost(GameWorld*,const Key&,Region&,const engine::EnvironmentGroupCensus&);
    bool reconcile(GameWorld*,const Key&,Region&,const engine::EnvironmentGroupCensus&);
    bool capturePickupSource(const InvXferPacket&,engine::EnvironmentNativeRow&,bool requireReady) const;
    bool historicalPickupAllowed(const Key&,const Region&,environment::Objects&) const;
    bool captureHistoricalPickupSource(const InvXferPacket&,engine::EnvironmentNativeRow&) const;
    PickupRecoveryPublisher pickupPublisher_;
    void* pickupPublisherContext_;
#ifdef KENSHICOOP_HARNESS
    void tracePendingGroups(const char*,const Key&,Region&,unsigned before);
#endif
    bool send(NetLink&,const Key&,Region&,u32 peer);
    u32 peerLoads_[MAX_PLAYERS];
};
}
#endif

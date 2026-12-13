// ReplicatorItems.cpp - item planes (monolith split from Replicator.cpp,
// 2026-07-12): publishInventories/applyInventories (Phase 4a container
// contents), publishWorldItems/applyWorldItems (Phase W1 ground-item
// proxies), detectAndPublishWeaponDrops + applyGroundGear (Phase W2
// gear conservation) and the protocol 37 cross-owner transfer intents
// (xferRebase/xferPendingLoss/wdSuppressed/detectAndPublishTransfers/
// applyTransfers).
//
// Shared hubs: owns invSnap_/worldItems_/weaponCensus_/xfer* bookkeeping;
// reads ownHands_ (stamped by the publish TU).
// Must NOT: change any log string - log phrasing is the API consumed by the
// PowerShell oracles (see resources/CODE_MAP.md, log-tag index).

#include "ReplicatorUtil.h"
#include "../../netproto/ContentHash.h"
#include "../game/EngineScenario.h"
#include "../game/InventoryTransactionBridge.h"
#include "../core/InventoryTransactionRules.h"
#include "../core/InventorySnapshotAssembler.h"
#include "EnvironmentItemsSync.h"
#include "../net/NativeValues.h"

namespace coop {
namespace {
// Observe the exact request boundary/first blocking stage, not a retry timer.
// Fixed harness-only storage caps this diagnostic at 128 lines per process.
inline void traceEnvironmentPickupStage(const InvXferPacket& p,const char* stage,u32 value=0,
        const unsigned int* actor=0) {
#ifdef KENSHICOOP_HARNESS
    struct Seen { u64 world;u32 load,owner,id;const char* stage; };
    static Seen seen[128];static unsigned count=0;
    for (unsigned i=0;i<count;++i)
        if (seen[i].world==p.worldToken && seen[i].load==p.worldLoadId &&
            seen[i].owner==p.ownerId && seen[i].id==p.xferId && !strcmp(seen[i].stage,stage)) return;
    if (count==128) return;
    Seen& entry=seen[count++];entry.world=p.worldToken;entry.load=p.worldLoadId;
    entry.owner=p.ownerId;entry.id=p.xferId;entry.stage=stage;
    static const unsigned int absent[5]={0};if (!actor) actor=absent;
    Character* physical=actor[0]==1?engine::resolveCharByHand(actor[3],actor[4],actor[0],actor[1],actor[2]):0;
    float x=0,y=0,z=0;bool pending=false;
    const bool poseRead=physical && engine::readPos(physical,&x,&y,&z);
    const int task=physical?engine::readTaskKey(physical):-1;
    const bool orderRead=physical && engine::environmentPickupOrderPending(actor,&pending);
    char line[1024];_snprintf(line,sizeof(line)-1,
        "[environment-pickup] STAGE observeOnly=1 stage=%s owner=%u id=%u world=%I64u load=%u scope=%u region=%d,%d source=%I64u sourceEpoch=%u sourceDigest=%08x actorRevision=%u actorDigest=%08x wire=%u,%u,%u,%u,%u actor=%u,%u,%u,%u,%u value=%u poseRead=%u pos=%.9g,%.9g,%.9g task=%d orderRead=%u orderPending=%u cap=128",
        stage,p.ownerId,p.xferId,p.worldToken,p.worldLoadId,p.worldScopeId,p.worldRegionX,p.worldRegionZ,
        p.worldObjectId,p.sourceRevision,p.worldDigest,p.actorRevision,p.worldActorDigest,
        p.dType,p.dContainer,p.dContainerSerial,p.dIndex,p.dSerial,
        actor[0],actor[1],actor[2],actor[3],actor[4],value,poseRead?1u:0u,x,y,z,task,orderRead?1u:0u,pending?1u:0u);
    line[sizeof(line)-1]=0;
    try { coop::logLine(line); } catch (...) {} // Observation cannot change pickup admission.
#else
    (void)p;(void)stage;(void)value;(void)actor;
#endif
}
bool pickupNativeAfterimage(GameWorld* gw,const engine::EnvironmentNativeRow& source,
        const unsigned int actor[5],const std::vector<engine::EnvironmentNativeRow>& native,bool consumed) {
    unsigned matches=0;
    for (unsigned n=0;n<native.size();++n) {
        if (source.object.loadedSource.present) {
            const bool identity=!memcmp(native[n].hand,source.hand,20) ||
                environment::sameLoadedKey(native[n].localLoadedSource,source.localLoadedSource) ||
                environment::sameLoadedKey(native[n].object.loadedSource,source.object.loadedSource);
            if (!identity) continue;
            if (++matches!=1 || consumed || memcmp(native[n].hand,source.hand,20) ||
                !environment::sameProtectedLoadedWitness(native[n].object,source.object) ||
                !environment::sameLoadedNative(native[n].localLoadedSource,source.localLoadedSource) ||
                native[n].loadedWitness.sourceRecordToken!=source.loadedWitness.sourceRecordToken ||
                native[n].loadedWitness.nativeOnGround!=source.loadedWitness.nativeOnGround ||
                native[n].loadedWitness.identityGeneration!=source.loadedWitness.identityGeneration) return false;
        } else if (environment::runtimePickupSource(source.object)) {
            const environment::RuntimeProceduralWitness& before=source.runtimeWitness;
            const environment::RuntimeProceduralWitness& after=native[n].runtimeWitness;
            if (memcmp(native[n].hand,source.hand,sizeof(source.hand)) &&
                (!before.object || before.object!=after.object)) continue;
            if (++matches!=1 || consumed || !environment::runtimePickupSource(native[n].object) ||
                !environment::sameNative(native[n].object,source.object) ||
                memcmp(native[n].hand,source.hand,sizeof(source.hand)) ||
                memcmp(before.hand,source.hand,sizeof(source.hand)) ||
                memcmp(after.hand,native[n].hand,sizeof(native[n].hand)) ||
                !before.object || before.object!=after.object ||
                !before.birthRevision || before.birthRevision!=after.birthRevision ||
                before.identityGeneration!=after.identityGeneration ||
                before.environmentGeneration!=after.environmentGeneration ||
                before.worldToken!=after.worldToken || before.load!=after.load ||
                before.nativeOnGround!=after.nativeOnGround) return false;
        } else if (environment::sameGroupKey(native[n].object.group,source.object.group)) {
            if (++matches!=1 || memcmp(&native[n].groupSource,&source.groupSource,sizeof(source.groupSource)) ||
                (consumed?native[n].object.group.occupied:
                    !environment::sameNative(native[n].object,source.object))) return false;
        }
    }
    return environment::relocatablePickupSource(source.object) && consumed
        ? !matches && engine::environmentPickupSourceConsumed(gw,actor,source)
        : matches==1 && (!(source.serializedWitness.captureToken ||
            environment::runtimePickupSource(source.object)) || engine::environmentPickupSourceCurrent(gw,source));
}
#ifdef KENSHICOOP_HARNESS
// Scenario baselines do not know the sender's causal IDs. All source, recipe
// and actor fields still match exactly; journal authentication omits nothing.
bool pickupObservationRequestMatches(const InvXferPacket& actual,const InvXferPacket& expected,bool baseline) {
    return actual.type==expected.type && actual.operation==expected.operation &&
        actual.ownerId==expected.ownerId && (baseline && !expected.xferId || actual.xferId==expected.xferId) &&
        actual.sType==expected.sType && actual.sContainer==expected.sContainer &&
        actual.sContainerSerial==expected.sContainerSerial && actual.sIndex==expected.sIndex &&
        actual.sSerial==expected.sSerial && actual.dType==expected.dType &&
        actual.dContainer==expected.dContainer && actual.dContainerSerial==expected.dContainerSerial &&
        actual.dIndex==expected.dIndex && actual.dSerial==expected.dSerial &&
        !memcmp(actual.stringID,expected.stringID,sizeof(actual.stringID)) &&
        actual.itemType==expected.itemType && actual.quantity==expected.quantity &&
        actual.quality==expected.quality && actual.level==expected.level &&
        !memcmp(actual.manufacturer,expected.manufacturer,sizeof(actual.manufacturer)) &&
        !memcmp(actual.material,expected.material,sizeof(actual.material)) &&
        actual.contentsPresent==expected.contentsPresent && actual.contentsCount==expected.contentsCount &&
        actual.sourceRevision==expected.sourceRevision && actual.quotedTotal==expected.quotedTotal &&
        (baseline && !expected.actorRevision || actual.actorRevision==expected.actorRevision) &&
        actual.worldToken==expected.worldToken && actual.worldObjectId==expected.worldObjectId &&
        actual.worldLoadId==expected.worldLoadId && actual.worldScopeId==expected.worldScopeId &&
        actual.worldDigest==expected.worldDigest &&
        (baseline && !expected.worldActorDigest || actual.worldActorDigest==expected.worldActorDigest) &&
        actual.worldRegionX==expected.worldRegionX && actual.worldRegionZ==expected.worldRegionZ;
}
#endif
}
void Replicator::bindEnvironmentPickups(EnvironmentItemsSync* authority) {
    environmentPickupAuthority_=authority;
    if (authority) authority->setPickupRecoveryPublisher(
        static_cast<EnvironmentItemsSync::PickupRecoveryPublisher>(&Replicator::publishEnvironmentPickupRecovery),this);
    engine::setEnvironmentPickupOrderHandler(&Replicator::environmentPickupOrder,this);
}
bool Replicator::environmentPickupOrder(void* context,Character* actor,Item* item) {
    return context && static_cast<Replicator*>(context)->beginEnvironmentPickup(actor,item);
}
bool Replicator::captureWorldPickupActor(const unsigned int actor[5],std::vector<InvItemEntry>& out) const {
    static std::vector<engine::NativeEnvironmentInventoryRow> native; // game thread, reused storage
    if (!engine::captureEnvironmentPickupInventory(environmentActorWorld_,actor,native)) return false;
    out.resize(native.size());
    for (unsigned i=0;i<native.size();++i) out[i]=native[i].item;
    return inventory_transaction::checkpointParentsValid(out.empty()?0:&out[0],(unsigned)out.size());
}
#ifdef KENSHICOOP_HARNESS
bool Replicator::queryScenarioEnvironmentHostNativePickup(GameWorld* gw,const InvXferPacket& expected,
        const unsigned int oldChildHand[5],InvXferPacket& admitted) const {
    if (!gw || gw!=environmentActorWorld_ || !isHostRole() || !environmentActorHost_ ||
        !environmentPickupAuthority_ || !oldChildHand || !(oldChildHand[3]|oldChildHand[4]) ||
        expected.type!=PKT_INV_XFER || expected.operation!=INV_OP_WORLD_PICKUP ||
        expected.ownerId>=MAX_PLAYERS || !expected.worldToken || !expected.worldLoadId ||
        expected.worldToken!=environmentActorWorldToken_ || expected.worldLoadId!=environmentActorLoad_ ||
        environmentPickupAuthority_->regionReady(expected.worldRegionX,expected.worldRegionZ)) return false;
    const unsigned generation=engine::groundItemIdentityGeneration();
    const WorldPickup* matched=0;
    for (std::map<TransferId,WorldPickup>::const_iterator it=worldPickups_.begin();it!=worldPickups_.end();++it) {
        const WorldPickup& w=it->second;
        if (!pickupObservationRequestMatches(w.request,expected,true)) continue;
        if (matched || it->first!=inventory_transaction::operationId(w.request) ||
            memcmp(w.source.hand,oldChildHand,sizeof(w.source.hand))) return false;
        matched=&w;
    }
    if (!matched) return false;
    const WorldPickup& w=*matched;const InvXferPacket& p=w.request;
    if (!nativeValueValid(p) || w.generation!=generation || !w.sent || !w.submitted ||
        !w.preimageReady || !w.preimageInstalled || w.preimageApplying || w.checkpointApplying ||
        w.retired || w.rejected || w.proven || w.verdict || w.checkpoint || w.checkpointPublished ||
        w.source.replica || !environment::pickupSourceValid(w.source.object) ||
        !w.source.object.group.present || !w.source.object.group.occupied ||
        w.source.object.id!=p.worldObjectId || !w.source.groupSource.complete ||
        w.source.groupSource.identityGeneration!=generation ||
        !environmentPickupAuthority_->pickupReservationCurrent(p) ||
        !engine::environmentPickupActorPending(w.actor) || !engine::inventoryCheckpointPending(w.actor) ||
        engine::nativeEnvironmentGroupMutationUnresolved(gw,w.source.groupSource)) return false;
    const std::map<TransferId,InvXferPacket>::const_iterator journal=
        transactionIntents_.find(inventory_transaction::operationId(p));
    if (journal==transactionIntents_.end() || !pickupObservationRequestMatches(p,journal->second,false)) return false;
    const InvItemEntry& item=w.source.object.item;
    if (item.itemType!=p.itemType || item.quantity!=p.quantity || item.quality!=p.quality || item.level!=p.level ||
        memcmp(item.stringID,p.stringID,sizeof(item.stringID)) ||
        memcmp(item.manufacturer,p.manufacturer,sizeof(item.manufacturer)) ||
        memcmp(item.material,p.material,sizeof(item.material)) ||
        !inventory_transaction::checkpointParentsValid(w.before.empty()?0:&w.before[0],(unsigned)w.before.size()) ||
        inventorySnapshotDigest(w.before.empty()?0:&w.before[0],(unsigned)w.before.size())!=p.worldActorDigest) return false;
    unsigned int actor[5],canonical[5];u32 owner=MAX_PLAYERS;
    if (!resolveEnvironmentActor(p.ownerId,&p.dType,actor) || memcmp(actor,w.actor,sizeof(actor)) ||
        !queryClaimedActor(actor,&owner,canonical) || owner!=p.ownerId ||
        memcmp(canonical,&p.dType,sizeof(canonical)) ||
        ownsInventoryLocalHand(actor)!=(p.ownerId==localId_)) return false;
    // Same complete native source/actor witnesses as normal completion, but no
    // provePickup, actor release, publication, revision allocation or queue pump.
    static std::vector<engine::EnvironmentNativeRow> native;
    static std::vector<InvItemEntry> after;
    procedural::NativeCensusFence census;
    if (!captureWorldPickupActor(actor,after) ||
        !engine::captureEnvironmentItems(gw,p.worldRegionX,p.worldRegionZ,native,&census,0,true) ||
        !census.current(engine::environmentOriginRevision()) ||
        !pickupNativeAfterimage(gw,w.source,actor,native,true) ||
        !inventory_transaction::pickupConserved(w.before.empty()?0:&w.before[0],(unsigned)w.before.size(),
            after.empty()?0:&after[0],(unsigned)after.size(),item,p.quantity)) return false;
    const engine::EnvironmentNativeRow* empty=0;
    for (unsigned i=0;i<native.size();++i)
        if (environment::sameGroupKey(native[i].object.group,w.source.object.group)) {
            if (empty) return false;
            empty=&native[i];
        }
    double nativeHours=0;float nativeHourLength=0;
    if (!empty || !(empty->object.group.respawnTime>0.0f) ||
        !engine::readGameClock(gw,&nativeHours,&nativeHourLength) ||
        !procedural::detail::finite(nativeHours) || !procedural::detail::finite(nativeHourLength) ||
        !(nativeHourLength>0.0f)) return false;
    // This is the actual native row, not a proposed catalogue/epoch. The helper
    // derives its exact EMPTY shape from the retained source and real deadline.
    EnvironmentItemObject observed=empty->object;observed.id=w.source.object.id;
    environment::PickupEmptyTransitionProof proof={};
    if (!environment::pickupEmptyTransition(w.source.object,observed,empty->object,true,true,false,nativeHours,proof))
        return false;
    owner=MAX_PLAYERS;
    if (gw!=environmentActorWorld_ || !isHostRole() || !environmentActorHost_ ||
        environmentActorWorldToken_!=p.worldToken || environmentActorLoad_!=expected.worldLoadId ||
        generation!=engine::groundItemIdentityGeneration() ||
        !resolveEnvironmentActor(p.ownerId,&p.dType,actor) || memcmp(actor,w.actor,sizeof(actor)) ||
        !queryClaimedActor(actor,&owner,canonical) || owner!=p.ownerId ||
        memcmp(canonical,&p.dType,sizeof(canonical)) ||
        ownsInventoryLocalHand(actor)!=(p.ownerId==localId_) ||
        !engine::environmentPickupActorPending(actor) || !engine::inventoryCheckpointPending(actor) ||
        !environmentPickupAuthority_->pickupReservationCurrent(p) ||
        engine::nativeEnvironmentGroupMutationUnresolved(gw,w.source.groupSource) ||
        environmentPickupAuthority_->regionReady(p.worldRegionX,p.worldRegionZ) ||
        !census.current(engine::environmentOriginRevision())) return false;
    admitted=p; // Only the retained authenticated request; never fill baseline IDs.
    return true;
}
#endif
bool Replicator::beginEnvironmentPickup(Character* actor,Item* item) {
    if (!environmentActorWorld_ || !environmentPickupAuthority_) return false;
    unsigned int child[5],nativeActor[5],wire[5];u32 owner=MAX_PLAYERS;
    if (!engine::readObjectHand(reinterpret_cast<RootObject*>(item),child) ||
        !engine::readObjectHand(reinterpret_cast<RootObject*>(actor),nativeActor)) return true;
    const int managed=engine::environmentItemInteraction(child);
    InvXferPacket p;memset(&p,0,sizeof(p));engine::EnvironmentNativeRow source={};
    if (!environmentPickupAuthority_->describePickup(child,p,isHostRole()?0:&source))
        return managed!=0;
    // HOST NPC AI remains native. A driven peer player's AI is never its writer.
    if (!queryClaimedActor(nativeActor,&owner,wire)) return !isHostRole();
    if (owner!=localId_ || !ownsInventoryLocalHand(nativeActor) ||
        inventoryCommitPending(nativeActor) || engine::inventoryCheckpointPending(nativeActor) ||
        worldPickups_.size()>=MAX_PLAYERS*64 || worldPickupHistory_.size()+worldPickups_.size()>=4096 ||
        transactionIntents_.size()>=4096) return true;
    // Freeze before reading the exact preimage, including native worker mutations.
    if (!engine::reserveEnvironmentPickupActor(nativeActor,child)) return true;
    WorldPickup pending;pending.source=source;memcpy(pending.actor,nativeActor,20);
    if (!captureWorldPickupActor(nativeActor,pending.before)) {
        engine::releaseEnvironmentPickupActor(nativeActor);return true;
    }
    u32 hash=0;
    for (unsigned i=0;i<pending.before.size();++i) hash+=invEntryHash(pending.before[i]);
    p.type=PKT_INV_XFER;p.ownerId=owner;p.xferId=nextXferId_++;
    if (!p.xferId) { engine::releaseEnvironmentPickupActor(nativeActor);return true; }
    p.dType=wire[0];p.dContainer=wire[1];p.dContainerSerial=wire[2];p.dIndex=wire[3];p.dSerial=wire[4];
    p.actorRevision=engine::observeInventoryRevision(nativeActor,hash);
    p.worldActorDigest=inventorySnapshotDigest(pending.before.empty()?0:&pending.before[0],(unsigned)pending.before.size());
    if ((isHostRole() && !environmentPickupAuthority_->validatePickup(p,pending.source)) ||
        !environmentPickupAuthority_->reservePickup(p)) {
        engine::releaseEnvironmentPickupActor(nativeActor);return true;
    }
    if (isHostRole() && !engine::authorizeEnvironmentPickupActor(nativeActor,child)) {
        engine::releaseEnvironmentPickupActor(nativeActor);
        environmentPickupAuthority_->releasePickup(p);return true;
    }
    pending.request=p;pending.generation=engine::groundItemIdentityGeneration();
    pending.preimageReady=true;pending.submitted=isHostRole();
    inventory_transaction::remember(transactionIntents_,p);
    std::vector<InvItemEntry> before;before.swap(pending.before);
    WorldPickup& stored=worldPickups_[inventory_transaction::operationId(p)];
    stored=pending;stored.before.swap(before);
    coop::logLine(isHostRole()?"[environment-pickup] HOST native order reserved":"[environment-pickup] JOIN deferred before native order");
    return !isHostRole(); // HOST's original SDK call executes exactly once
}
bool Replicator::admitEnvironmentPickup(const InvXferPacket& p) {
    if (!isHostRole() || !environmentPickupAuthority_ || !environmentActorWorld_ ||
        p.ownerId==0 || p.ownerId>=MAX_PLAYERS || worldPickups_.size()>=MAX_PLAYERS*64 ||
        worldPickupHistory_.size()+worldPickups_.size()>=4096) return false;
    unsigned int wire[5]={p.dType,p.dContainer,p.dContainerSerial,p.dIndex,p.dSerial},actor[5];
    const Key canonical=keyForInvLocalHand(wire);
    std::map<Key,u32>::const_iterator claimed=playerActorOwners_.find(canonical);
    if (claimed==playerActorOwners_.end() || claimed->second!=p.ownerId) {
        traceEnvironmentPickupStage(p,"admit_claim_rejected",claimed==playerActorOwners_.end()?MAX_PLAYERS:claimed->second);return false;
    }
    if (!resolveEnvironmentActor(p.ownerId,wire,actor)) {
        traceEnvironmentPickupStage(p,"admit_actor_unresolved");return false;
    }
    if (inventoryResyncPeers_.count(p.ownerId) || inventoryResyncActors_.count(canonical)) {
        traceEnvironmentPickupStage(p,"admit_resync_pending",
            (inventoryResyncPeers_.count(p.ownerId)?1u:0u)|(inventoryResyncActors_.count(canonical)?2u:0u),actor);return false;
    }
    if (inventoryAwaitingActorAck_.count(canonical)) {
        traceEnvironmentPickupStage(p,"admit_checkpoint_ack_pending",inventoryAwaitingActorAck_.find(canonical)->second.second,actor);return false;
    }
    if (inventoryCommitPending(actor) || engine::environmentPickupActorPending(actor)) {
#ifdef KENSHICOOP_HARNESS
        traceEnvironmentPickupStage(p,"admit_native_inventory_pending",
            (engine::containerInventoryAvailable(actor)?1u:0u)|(engine::environmentPickupActorPending(actor)?2u:0u)|
            (engine::itemTransferPending(actor)?4u:0u)|(engine::inventoryCheckpointPending(actor)?8u:0u),actor);
#endif
        return false;
    }
    WorldPickup pending;
    if (!environmentPickupAuthority_->validatePickup(p,pending.source)) {
#ifdef KENSHICOOP_HARNESS
        traceEnvironmentPickupStage(p,"admit_source_validation_rejected",
            (environmentPickupAuthority_->pickupScopeCurrent(p)?1u:0u)|
            (environmentPickupAuthority_->regionReady(p.worldRegionX,p.worldRegionZ)?2u:0u)|
            (environmentPickupAuthority_->peerReady(p.ownerId)?4u:0u),actor);
#endif
        return false;
    }
    if (!environmentPickupAuthority_->reservePickup(p)) {
        traceEnvironmentPickupStage(p,"admit_source_reservation_rejected",0,actor);return false;
    }
    if (!engine::reserveEnvironmentPickupActor(actor,pending.source.hand)) {
        traceEnvironmentPickupStage(p,"admit_actor_reservation_rejected",0,actor);
        environmentPickupAuthority_->releasePickup(p);return false;
    }
    pending.request=p;memcpy(pending.actor,actor,20);
    pending.generation=engine::groundItemIdentityGeneration();pending.sent=true;
    worldPickups_[inventory_transaction::operationId(p)]=pending;
    traceEnvironmentPickupStage(p,"admitted_waiting_preimage",0,actor);
    return true;
}
void Replicator::admitEnvironmentPickupReplica(const InvXferPacket& p) {
    if (isHostRole() || !environmentPickupAuthority_ || !environmentActorWorld_) return;
    const bool current=environmentPickupAuthority_->pickupScopeCurrent(p);
    if (!current && !environmentPickupAuthority_->pickupScopePending(p)) return;
    const WorldPickupReplicaId id(keyForInvLocalHand(&p.dType),
        std::make_pair(inventory_transaction::operationId(p),p.worldScopeId));
    std::map<WorldPickupReplicaId,WorldPickupReplica>::iterator prior=worldPickupReplicas_.find(id);
    if (prior!=worldPickupReplicas_.end()) {
        if (memcmp(&prior->second.command,&p,sizeof(p)))
            coop::logLine("[environment-pickup] REJECT changed-payload replica checkpoint replay");
        return; // completed records also prevent a second native insertion
    }
    if (worldPickupReplicas_.size()>=4096 || p.actorRevision!=p.xferId ||
        (current && !environmentPickupAuthority_->stageReplicaPickup(p))) return;
    WorldPickupReplica& replica=worldPickupReplicas_[id];
    replica.command=p;replica.generation=engine::groundItemIdentityGeneration();
    replica.admitted=current; // pending scoped authority cannot authorize native work
}
void Replicator::publishEnvironmentPickupReplicas(NetLink& net,WorldPickup& w) {
    if (!environment::relocatablePickupSource(w.source.object) || !w.proven) return;
    if (!w.checkpoint) w.checkpoint=engine::nextInventoryCheckpoint(w.actor);
    const InvXferPacket& p=w.request;
    const u32 key[5]={p.dType,p.dContainer,p.dContainerSerial,p.dIndex,p.dSerial};
    // This is emitted only after HOST's complete native conservation proof.
    // Every observer gets the immutable actor beforeimage before any afterimage.
    net.queueInvSnapshot(0,0,key,w.before.empty()?0:&w.before[0],(unsigned)w.before.size(),
        INV_FLAG_WORLD_BEFORE,w.checkpoint);
    for (u32 peer=1;peer<MAX_PLAYERS;++peer) {
        InvXferPacket commit;
        if (!environmentPickupAuthority_->replicaPickupCommand(p,peer,w.checkpoint,commit)) continue;
        w.observers.sent(peer,commit.worldLoadId,commit.worldScopeId,w.checkpoint);
        std::vector<InvItemEntry> empty;net.queueInvXfer(commit,empty);
    }
}
bool Replicator::publishEnvironmentActorCheckpoint(NetLink& net,const unsigned int actor[5],const u32 canonical[5],
        u32 checkpoint,u32 recipient,const InvXferPacket* preferred,const std::vector<InvItemEntry>* image) {
    if (!isHostRole() || !environmentPickupAuthority_ || !checkpoint) return false;
    const Key key=keyForInvLocalHand(canonical);
    std::map<Key,u32>::const_iterator claim=playerActorOwners_.find(key);
    EnvironmentAnchor identity={};
    if (claim==playerActorOwners_.end() || claim->second>=MAX_PLAYERS ||
        ownsInventoryLocalHand(actor)!=(claim->second==localId_) ||
        !engine::readEnvironmentPickupActorIdentity(environmentActorWorld_,actor,&identity)) return false;
    identity.actorOwner=claim->second;memcpy(identity.actorKey,canonical,sizeof(identity.actorKey));
    static std::vector<InvItemEntry> captured;
    if (!image) {
        if (!captureWorldPickupActor(actor,captured)) return false;
        image=&captured;
    }
    if (!environmentActorCheckpointImages_.count(key) && environmentActorCheckpointImages_.size()>=4096) return false;
    EnvironmentActorCheckpointImage& published=environmentActorCheckpointImages_[key];
    if (published.generation!=engine::groundItemIdentityGeneration() ||
        !inventory_transaction::equivalentCheckpoint(published.items.empty()?0:&published.items[0],(unsigned)published.items.size(),
            image->empty()?0:&(*image)[0],(unsigned)image->size())) {
        published.items=*image;published.revision=checkpoint;published.generation=engine::groundItemIdentityGeneration();
    } else if (published.revision<checkpoint) published.revision=checkpoint;
    if (recipient) return environmentPickupAuthority_->sendPickupActorCheckpoint(net,recipient,identity,checkpoint,preferred);
    for (u32 peer=1;peer<MAX_PLAYERS;++peer)
        environmentPickupAuthority_->sendPickupActorCheckpoint(net,peer,identity,checkpoint,preferred);
    return true;
}
u32 Replicator::currentEnvironmentActorCheckpoint(const unsigned int actor[5],const u32 canonical[5],
        const std::vector<InvItemEntry>& image) {
    std::map<Key,EnvironmentActorCheckpointImage>::iterator published=environmentActorCheckpointImages_.find(keyForInvLocalHand(canonical));
    if (published!=environmentActorCheckpointImages_.end() &&
        published->second.generation==engine::groundItemIdentityGeneration() &&
        inventory_transaction::equivalentCheckpoint(published->second.items.empty()?0:&published->second.items[0],
            (unsigned)published->second.items.size(),image.empty()?0:&image[0],(unsigned)image.size())) {
        const u32 current=engine::inventoryRevision(actor);
        if (published->second.revision<current) published->second.revision=current;
        return published->second.revision;
    }
    return engine::nextInventoryCheckpoint(actor); // the actual full native image changed
}
bool Replicator::resolveEnvironmentPickupActor(const Key& wire,u32 minimumCheckpoint,unsigned int local[5],u32* owner) {
    if (isHostRole() || !environmentPickupAuthority_ || !environmentActorWorld_) return false;
    const u32 canonical[5]={wire.t,wire.c,wire.cs,wire.i,wire.s};
    EnvironmentAnchor identity={};u32 checkpoint=0;
    if (!environmentPickupAuthority_->pickupActorCheckpoint(canonical,0,identity,&checkpoint) ||
        checkpoint<minimumCheckpoint ||
        !engine::findEnvironmentPickupActorByIdentity(environmentActorWorld_,identity,local)) return false;
    const Key native=keyForInvLocalHand(local);
    std::map<Key,u32>::const_iterator claimed=playerActorOwners_.find(wire);
    if (claimed!=playerActorOwners_.end() && claimed->second!=identity.actorOwner) return false;
    const bool own=ownsInventoryLocalHand(local);
    if (own!=(identity.actorOwner==localId_)) return false;
    for (std::map<Key,Key>::const_iterator alias=publishAsWire_.begin();alias!=publishAsWire_.end();++alias)
        if (alias->first==native && !(alias->second==wire)) return false;
    for (std::map<Key,EnvironmentPickupActorBinding>::const_iterator prior=environmentPickupActorBindings_.begin();
         prior!=environmentPickupActorBindings_.end();++prior) {
        if (prior->first==wire) {
            if (!(prior->second.local==native) || memcmp(&prior->second.anchor,&identity,sizeof(identity))) return false;
        } else if (prior->second.local==native) return false;
    }
    RootObject* physical=engine::resolveObjectByHand(local);
    std::map<Character*,Key>::const_iterator streamed=canonicalOf_.find(reinterpret_cast<Character*>(physical));
    if (streamed!=canonicalOf_.end() && !(streamed->second==wire)) return false;
    if (!environmentPickupActorBindings_.count(wire) && environmentPickupActorBindings_.size()>=4096) return false;
    EnvironmentPickupActorBinding& binding=environmentPickupActorBindings_[wire];
    binding.anchor=identity;binding.local=native;binding.generation=engine::groundItemIdentityGeneration();
    // This is an explicit scoped HOST ownership attestation. No entity pose,
    // lastSeen timestamp, interpolation source or target clock is synthesized.
    playerActorOwners_[wire]=identity.actorOwner;
    if (owner) *owner=identity.actorOwner;
    return true;
}
bool Replicator::environmentCheckpointHeld(const Key& wire) {
    if (isHostRole()) return false;
    std::map<Key,EnvironmentActorCheckpointImage>::iterator image=environmentActorCheckpointImages_.find(wire);
    if (image==environmentActorCheckpointImages_.end()) return false;
    EnvironmentActorCheckpointImage& checkpoint=image->second;
    if (checkpoint.generation!=engine::groundItemIdentityGeneration()) {
        checkpoint.precedence.finish();return false;
    }
    bool nativeObligation=false;
    for (std::map<WorldPickupReplicaId,WorldPickupReplica>::const_iterator r=worldPickupReplicas_.begin();
         r!=worldPickupReplicas_.end();++r)
        if (r->first.first==wire && !r->second.completed && r->second.generation==checkpoint.generation &&
            (r->second.native.attempted() || (!r->second.retired && environmentPickupAuthority_ &&
                (environmentPickupAuthority_->pickupScopeCurrent(r->second.command) ||
                 environmentPickupAuthority_->pickupScopePending(r->second.command))))) { nativeObligation=true;break; }
    for (std::map<TransferId,WorldPickup>::const_iterator w=worldPickups_.begin();
         !nativeObligation && w!=worldPickups_.end();++w)
        if (keyForInvLocalHand(&w->second.request.dType)==wire && w->second.generation==checkpoint.generation &&
            (w->second.checkpointApplying || engine::environmentPickupActorPending(w->second.actor)))
            nativeObligation=true;
    const u32 canonical[5]={wire.t,wire.c,wire.cs,wire.i,wire.s};
    EnvironmentAnchor attested={};
    const bool current=environmentActorWorld_ && environmentPickupAuthority_ &&
        environmentPickupAuthority_->pickupActorCheckpoint(canonical,checkpoint.revision,attested);
    const bool pending=environmentActorWorld_ && environmentPickupAuthority_ &&
        environmentPickupAuthority_->pickupActorCheckpointPending(canonical,checkpoint.revision);
    const u64 classified=environmentPickupAuthority_?environmentPickupAuthority_->pickupControlRevision():checkpoint.precedence.controlRevision;
    return !checkpoint.precedence.ordinaryAllowed(classified,current,pending,nativeObligation);
}
void Replicator::finishEnvironmentCheckpoint(const Key& wire,u32 revision) {
    std::map<Key,EnvironmentActorCheckpointImage>::iterator image=environmentActorCheckpointImages_.find(wire);
    if (image!=environmentActorCheckpointImages_.end() && image->second.revision==revision)
        image->second.precedence.finish();
}
void Replicator::retainEnvironmentPickup(WorldPickup& w) {
    if (!isHostRole() || !w.proven || !environment::relocatablePickupSource(w.source.object)) return;
    const TransferId id=inventory_transaction::operationId(w.request);
    if (worldPickupHistory_.count(id)) return;
    WorldPickup& history=worldPickupHistory_[id];
    history.request=w.request;history.source=w.source;memcpy(history.actor,w.actor,20);
    history.checkpoint=w.checkpoint;
    history.generation=w.generation;history.proven=true;history.observers=w.observers;
    history.before.swap(w.before);
}
bool Replicator::publishEnvironmentPickupRecovery(void* context,NetLink& net,i32 x,i32 z,
        u32 peer,u32 load,u32 scope) {
    return context && static_cast<Replicator*>(context)->publishEnvironmentPickupRecovery(net,x,z,peer,load,scope);
}
bool Replicator::publishEnvironmentPickupRecovery(NetLink& net,i32 x,i32 z,u32 peer,u32 load,u32 scope) {
    if (!isHostRole() || !environmentPickupAuthority_) return false;
    u32 epoch=0,checksum=0;
    if (!environmentPickupAuthority_->pickupCatalogueRevision(x,z,&epoch,&checksum)) return false;
    // Source order keeps the compact catalogue timeline monotonic on a first
    // late request. A record is retained once, never per observer.
    std::multimap<u32,WorldPickup*> ordered;
    std::map<const EnvironmentLoadedSourceDescriptor*,u32,environment::LoadedKeyLess> latest;
    std::map<u64,u32> latestRuntime;
    for (unsigned pass=0;pass<2;++pass) {
        std::map<TransferId,WorldPickup>& records=pass?worldPickups_:worldPickupHistory_;
        for (std::map<TransferId,WorldPickup>::iterator i=records.begin();i!=records.end();++i) {
            WorldPickup& w=i->second;
            if (!w.proven || w.request.worldToken!=environmentActorWorldToken_ ||
                w.generation!=engine::groundItemIdentityGeneration() || w.request.worldRegionX!=x ||
                w.request.worldRegionZ!=z) continue;
            if (environment::relocatablePickupSource(w.source.object)) {
                u32& newest=w.source.object.loadedSource.present
                    ? latest[&w.source.object.loadedSource] : latestRuntime[w.source.object.id];
                if (newest<w.request.sourceRevision) newest=w.request.sourceRevision;
            }
            // Publish the original checkpoint/mask before any recovery ACK can
            // arrive. History rows have already completed that publication.
            if (pass && !w.checkpointPublished) continue;
            if (w.observers.needs(peer,load,scope,epoch,checksum)) ordered.insert(std::make_pair(w.request.sourceRevision,&w));
        }
    }
    for (std::multimap<u32,WorldPickup*>::iterator i=ordered.begin();i!=ordered.end();++i) {
        WorldPickup& w=*i->second;unsigned int actor[5];
        const Key wire=keyForInvLocalHand(&w.request.dType);
        std::map<Key,u32>::const_iterator claim=playerActorOwners_.find(wire);
        if (claim==playerActorOwners_.end()) return false;
        if (!resolveEnvironmentActor(claim->second,&w.request.dType,actor)) {
            // Source-stream retirement is not native actor destruction. The
            // immutable proven operation retains this exact physical hand and
            // canonical claim; read a real current UID/kit, never forge a pose.
            EnvironmentAnchor physical={};
            if (!engine::readEnvironmentPickupActorIdentity(environmentActorWorld_,w.actor,&physical)) return false;
            memcpy(actor,w.actor,sizeof(w.actor));
        }
        std::vector<InvItemEntry> current;
        if (!captureWorldPickupActor(actor,current)) return false;
        const u32 key[5]={w.request.dType,w.request.dContainer,w.request.dContainerSerial,w.request.dIndex,w.request.dSerial};
        const u32 checkpoint=currentEnvironmentActorCheckpoint(actor,key,current);
        if (!checkpoint || !publishEnvironmentActorCheckpoint(net,actor,key,checkpoint,peer,&w.request,&current)) return false;
        InvXferPacket grant;
        const bool relocate=environment::relocatablePickupSource(w.source.object) &&
            (w.source.object.loadedSource.present ? latest[&w.source.object.loadedSource] :
                latestRuntime[w.source.object.id])==w.request.sourceRevision &&
            environmentPickupAuthority_->pickupHistoryApplicable(w.request,w.source.object);
        if (relocate) {
            if (!environment::pickupReplicaCommand(w.request,peer,load,scope,w.checkpoint,grant)) return false;
            net.queueInvSnapshot(0,0,key,w.before.empty()?0:&w.before[0],(unsigned)w.before.size(),
                INV_FLAG_WORLD_BEFORE,w.checkpoint);
            std::vector<InvItemEntry> empty;net.queueInvXfer(grant,empty);
            if (!environmentPickupAuthority_->sendPickupCatalogue(net,w.request,peer)) return false;
        }
        // This is NEW native truth, not the historical one-pickup afterimage.
        // Subsequent genuine trades/use need not satisfy that old delta again.
        net.queueInvSnapshot(0,0,key,current.empty()?0:&current[0],(unsigned)current.size(),
            INV_FLAG_TRANSACTION|INV_FLAG_CHECKPOINT|INV_FLAG_WORLD_AFTER,checkpoint);
        w.observers.sent(peer,load,scope,checkpoint,epoch,checksum);
    }
    return true;
}
void Replicator::updateEnvironmentPickupReplicas(GameWorld* gw) {
    if (isHostRole()) return;
    for (std::map<WorldPickupReplicaId,WorldPickupReplica>::iterator it=worldPickupReplicas_.begin();
         it!=worldPickupReplicas_.end();++it) {
        WorldPickupReplica& r=it->second;const InvXferPacket& p=r.command;
        if (r.completed) continue;
        if (r.generation!=engine::groundItemIdentityGeneration()) { r.retired=true;continue; }
        if (!r.admitted && !r.retired) {
            if (environmentPickupAuthority_ && environmentPickupAuthority_->pickupScopeCurrent(p)) {
                if (environmentPickupAuthority_->stageReplicaPickup(p)) r.admitted=true;
                else r.retired=true;
            } else if (environmentPickupAuthority_ && environmentPickupAuthority_->pickupScopePending(p)) continue;
            else r.retired=true;
        }
        if (!environmentPickupAuthority_ || !environmentPickupAuthority_->pickupScopeCurrent(p)) {
            if (!r.retired && environmentPickupAuthority_ && environmentPickupAuthority_->pickupScopePending(p)) continue;
            r.retired=true;
        }
        if (!r.native.attempted() && environmentPickupAuthority_ &&
            environmentPickupAuthority_->pickupReplicaSourceRevoked(p)) r.retired=true;
        if (!r.beforeReady && !r.retired) continue;
        if (r.retired && !r.native.attempted()) {
            if (r.ownsReservation) engine::releaseEnvironmentPickupActor(r.actor);
            r.ownsReservation=false;r.completed=true;r.native.finishCheckpoint();continue;
        }
        const Key wire=it->first.first;
        unsigned int actor[5];
        if (!resolveEnvironmentPickupActor(wire,r.retired?0:p.actorRevision,actor)) continue;
        if ((r.actor[3]|r.actor[4]) && memcmp(r.actor,actor,20)) { r.retired=true;continue; }
        std::vector<InvItemEntry> actual;
        if (r.retired) {
            if (!r.native.proven() && captureWorldPickupActor(actor,actual))
                r.native.observe(actual.empty()?0:&actual[0],(unsigned)actual.size(),
                    engine::environmentPickupSourceConsumed(gw,actor,r.source));
            if (r.native.proven() && (r.ownsReservation || r.sharesRequestReservation)) {
                engine::releaseEnvironmentPickupActor(actor);engine::setInventoryCheckpointPending(actor,true);
                r.ownsReservation=r.sharesRequestReservation=false;
            }
            continue; // no retired grant can call SDK again
        }
        if (!r.sourceReady) {
            engine::EnvironmentNativeRow source;
            if (!environmentPickupAuthority_->bindReplicaPickup(p,source)) {
                // A reconnect may bind an already observed physical consumption,
                // but never infer it from saved absence alone.
                for (std::map<WorldPickupReplicaId,WorldPickupReplica>::const_iterator old=worldPickupReplicas_.begin();
                     old!=worldPickupReplicas_.end();++old) {
                    const WorldPickupReplica& prior=old->second;
                    if (&prior==&r || !(old->first.first==wire) || !prior.native.proven() ||
                        prior.generation!=r.generation || prior.command.worldToken!=p.worldToken ||
                        prior.command.worldObjectId!=p.worldObjectId || memcmp(prior.actor,actor,20) ||
                        !environmentPickupAuthority_->pickupRecoveryCurrent(p,prior.source.object,true)) continue;
                    r.native=prior.native;r.source=prior.source;memcpy(r.actor,actor,20);r.sourceReady=true;break;
                }
                if (!r.sourceReady) continue;
            } else {
                if (!environment::relocatablePickupSource(source.object)) continue;
                bool attempted=false;
                for (std::map<WorldPickupReplicaId,WorldPickupReplica>::const_iterator old=worldPickupReplicas_.begin();
                     old!=worldPickupReplicas_.end();++old)
                    if (&old->second!=&r && old->second.native.attempted() &&
                        (environment::runtimePickupSource(source.object)
                            ? old->second.native.matches(source.runtimeWitness)
                            : old->second.native.matches(source.loadedWitness))) { attempted=true;break; }
                if (attempted) { r.retired=true;continue; }
                if (engine::environmentPickupActorPending(actor)) {
                    bool ownRequest=r.ownsReservation;
                    for (std::map<TransferId,WorldPickup>::const_iterator w=worldPickups_.begin();w!=worldPickups_.end();++w)
                        if (!memcmp(w->second.actor,actor,20) && w->second.request.worldObjectId==p.worldObjectId &&
                            w->second.request.worldToken==p.worldToken && !memcmp(w->second.source.hand,source.hand,20))
                            { ownRequest=true;break; }
                    if (!ownRequest) continue;
                    r.sharesRequestReservation=!r.ownsReservation;
                } else {
                    if (!engine::reserveEnvironmentPickupActor(actor,source.hand)) continue;
                    r.ownsReservation=true;
                }
                memcpy(r.actor,actor,20);r.source=source;
                if (!captureWorldPickupActor(actor,actual)) continue;
                const InvItemEntry* before=actual.empty()?0:&actual[0];
                const unsigned count=(unsigned)actual.size();
                const bool bound=environment::runtimePickupSource(source.object)
                    ? r.native.bind(source.object,source.runtimeWitness,before,count,ownsInventoryLocalHand(actor))
                    : r.native.bind(source.object,source.loadedWitness,before,count,ownsInventoryLocalHand(actor));
                if (!bound) continue;
                r.sourceReady=true;
            }
        }
        if (!r.native.attempted()) {
            if (!engine::environmentPickupSourceCurrent(gw,r.source) ||
                !engine::authorizeEnvironmentPickupActor(actor,r.source.hand) ||
                !(environment::runtimePickupSource(r.source.object)
                    ? r.native.attempt(r.source.runtimeWitness) : r.native.attempt(r.source.loadedWitness))) continue;
            engine::relocateEnvironmentPickupReplica(gw,actor,r.source);
            engine::revokeEnvironmentPickupActor(actor);
        }
        if (!r.native.proven() && captureWorldPickupActor(actor,actual) &&
            r.native.observe(actual.empty()?0:&actual[0],(unsigned)actual.size(),
                engine::environmentPickupSourceConsumed(gw,actor,r.source)))
            coop::logLine("[environment-pickup] REPLICA-PROVEN exact native source and actor conservation");
        if (r.native.proven() && (r.ownsReservation || r.sharesRequestReservation)) {
            // Permit another exact source reservation on this actor, while the
            // complete checkpoint fence remains closed until all sources agree.
            engine::releaseEnvironmentPickupActor(actor);engine::setInventoryCheckpointPending(actor,true);
            r.ownsReservation=r.sharesRequestReservation=false;
        }
    }
}
void Replicator::publishInventoryCheckpointAcks(NetLink& net,u32 owner) {
    if (isHostRole()) return;
    for (std::map<Key,InventoryCheckpointAck>::iterator ack=inventoryCheckpointAcks_.begin();
         ack!=inventoryCheckpointAcks_.end();) {
        // Only a world-operation checkpoint closes both native planes.
        // Unrelated reconnect/commerce ACKs retain their ordinary lifetime.
        if (ack->second.environment && (!environmentActorWorld_ || !environmentPickupAuthority_ ||
            !environmentPickupAuthority_->allLoadedRegionsReady())) { ++ack;continue; }
        u32 key[5]={ack->first.t,ack->first.c,ack->first.cs,ack->first.i,ack->first.s};
        net.queueInvSnapshot(owner,0,key,0,0,INV_FLAG_CHECKPOINT_ACK,ack->second.revision);
        inventoryCheckpointAcks_.erase(ack++);
    }
}
void Replicator::retireEnvironmentPickups(u32 owner,bool worldReset) {
    if (worldReset || owner==OWNER_ID_ALL || owner==0) {
        worldPickupReplicaBefores_.clear();
        for (std::map<std::pair<u32,Key>,InboundInv>::iterator p=invPending_.begin();p!=invPending_.end();)
            if (p->second.flags & INV_FLAG_WORLD_AFTER) invPending_.erase(p++);else ++p;
        for (std::map<Key,InvRecv>::iterator r=invRecv_.begin();r!=invRecv_.end();++r)
            if (r->second.environment) {
                r->second.dirty=false;r->second.transaction=false;r->second.checkpoint=false;
            }
        for (std::map<Key,EnvironmentActorCheckpointImage>::iterator image=environmentActorCheckpointImages_.begin();
             image!=environmentActorCheckpointImages_.end();++image) image->second.precedence.finish();
    }
    for (std::map<TransferId,WorldPickup>::iterator history=worldPickupHistory_.begin();history!=worldPickupHistory_.end();) {
        if (history->second.generation!=engine::groundItemIdentityGeneration()) {
            worldPickupHistory_.erase(history++);continue;
        }
        if (owner<MAX_PLAYERS) history->second.observers.retire(owner);
        else for (u32 peer=1;peer<MAX_PLAYERS;++peer) history->second.observers.retire(peer);
        ++history;
    }
    for (std::map<WorldPickupReplicaId,WorldPickupReplica>::iterator it=worldPickupReplicas_.begin();
         it!=worldPickupReplicas_.end();) {
        WorldPickupReplica& r=it->second;
        if (r.generation!=engine::groundItemIdentityGeneration()) {
            worldPickupReplicas_.erase(it++);continue;
        }
        if (worldReset || owner==OWNER_ID_ALL || owner==0) {
            // A same-generation disconnect is not native destruction. Never
            // replay its retained hand in a new source scope or release a mixed kit.
            if (!r.completed) r.retired=true;
            if (!r.native.attempted()) {
                if (r.ownsReservation) engine::releaseEnvironmentPickupActor(r.actor);
                r.ownsReservation=false;r.completed=true;r.native.finishCheckpoint();
            }
        }
        ++it;
    }
    for (std::map<TransferId,WorldPickup>::iterator it=worldPickups_.begin();
         it!=worldPickups_.end();) {
        WorldPickup& pending=it->second;
        if (owner<MAX_PLAYERS) pending.observers.retire(owner);
        else for (u32 peer=1;peer<MAX_PLAYERS;++peer) pending.observers.retire(peer);
        if (worldReset) {
            if (isHostRole() && pending.preimageApplying &&
                pending.generation==engine::groundItemIdentityGeneration()) {
                pending.retired=true;++it;continue; // partial native writes still own the immutable recovery image
            }
            if (!isHostRole() && pending.sent &&
                pending.generation==engine::groundItemIdentityGeneration()) {
                pending.retired=true;++it;continue; // retain an unresolved owned actor through reconnect
            }
            // Cancel by exact current-generation SDK identity, never an old pointer.
            // If cancellation faults, revoke insertion and retain the frozen actor
            // until cancellation or actual native-world teardown is observable.
            if (pending.generation==engine::groundItemIdentityGeneration() && pending.submitted) {
                engine::revokeEnvironmentPickupActor(pending.actor);
                if (!engine::cancelEnvironmentPickupOrder(pending.actor)) { pending.retired=true;++it;continue; }
            }
            if (pending.generation==engine::groundItemIdentityGeneration()) engine::releaseEnvironmentPickupActor(pending.actor);
            if (environmentPickupAuthority_) environmentPickupAuthority_->releasePickup(pending.request);
            retainEnvironmentPickup(pending);
            worldPickups_.erase(it++);
        } else {
            if (owner==OWNER_ID_ALL || pending.request.ownerId==owner || (!isHostRole() && owner==0)) pending.retired=true;
            if (owner<MAX_PLAYERS) pending.checkpointPeers&=~(1u<<owner);
            else pending.checkpointPeers=0;
            ++it;
        }
    }
}
void Replicator::updateEnvironmentPickups(GameWorld* gw,NetLink& net,bool ordinaryInventorySync) {
    if (!environmentActorWorld_ || environmentActorWorld_!=gw || !environmentPickupAuthority_) return;
    engine::pumpEnvironmentPickupOrders();
    updateEnvironmentPickupReplicas(gw);
    publishInventoryCheckpointAcks(net,localId_);
    if (!ordinaryInventorySync) publishInventoryResync(gw,net,true);
    for (std::map<TransferId,WorldPickup>::iterator it=worldPickups_.begin();
         it!=worldPickups_.end();) {
        WorldPickup& w=it->second;const InvXferPacket& p=w.request;
        const Key actorWire=keyForInvLocalHand(&p.dType);
        const bool sameGeneration=w.generation==engine::groundItemIdentityGeneration();
        const bool sourceCurrent=sameGeneration && p.worldToken==environmentActorWorldToken_ &&
            environmentPickupAuthority_->pickupReservationCurrent(p);
        if (sameGeneration && isHostRole() && w.preimageApplying) {
            // Native reconciliation can stop after writing only part of a kit.
            // Source retirement must not release that mixed proxy as actor truth.
            const u32 now=nowMs();
            if (w.lastProbe && now-w.lastProbe<250) { ++it;continue; }
            w.lastProbe=now;
            engine::applyContainerContents(gw,w.actor,w.before.empty()?0:&w.before[0],(unsigned)w.before.size(),false);
            static std::vector<InvItemEntry> recovered;
            if (!captureWorldPickupActor(w.actor,recovered) ||
                !inventory_transaction::equivalentCheckpoint(w.before.empty()?0:&w.before[0],(unsigned)w.before.size(),
                    recovered.empty()?0:&recovered[0],(unsigned)recovered.size())) { ++it;continue; }
            w.preimageApplying=false;w.preimageInstalled=true;w.lastProbe=0;
        }
        if (!sourceCurrent && sameGeneration && !isHostRole() && w.sent) w.retired=true;
        if (!sourceCurrent && sameGeneration && isHostRole() && w.submitted) {
            // Scope retirement is not permission to forget a queued native order
            // or to discard its actor result. Cancel, then resync actual truth.
            w.retired=true;engine::revokeEnvironmentPickupActor(w.actor);
            if (!engine::cancelEnvironmentPickupOrder(w.actor)) { ++it;continue; }
            const u32 now=nowMs();
            if (w.lastProbe && now-w.lastProbe<250) { ++it;continue; }
            w.lastProbe=now;
            static std::vector<InvItemEntry> actual;
            if (!captureWorldPickupActor(w.actor,actual)) { ++it;continue; }
            const bool consumed=inventory_transaction::pickupConserved(w.before.empty()?0:&w.before[0],
                (unsigned)w.before.size(),actual.empty()?0:&actual[0],(unsigned)actual.size(),w.source.object.item,p.quantity);
            const bool unchanged=inventory_transaction::equivalentCheckpoint(w.before.empty()?0:&w.before[0],
                (unsigned)w.before.size(),actual.empty()?0:&actual[0],(unsigned)actual.size());
            if (!consumed && !unchanged) { ++it;continue; }
            // A retired source hold remains across local scope changes. Reopen
            // publication only from a fresh full native source + actor witness.
            static std::vector<engine::EnvironmentNativeRow> native;procedural::NativeCensusFence census;
            if (!engine::captureEnvironmentItems(gw,p.worldRegionX,p.worldRegionZ,native,&census,0,true) ||
                !census.current(engine::environmentOriginRevision())) { ++it;continue; }
            if (!pickupNativeAfterimage(gw,w.source,w.actor,native,consumed)) { ++it;continue; }
            environmentPickupAuthority_->provePickup(p);
            if (consumed && environment::relocatablePickupSource(w.source.object) && !w.checkpoint) {
                w.proven=true;publishEnvironmentPickupReplicas(net,w);
            }
            if (!environmentPickupAuthority_->pickupRecoveryCurrent(p,w.source.object,consumed)) { ++it;continue; }
            if (!w.checkpointPublished) {
                if (!w.checkpoint) w.checkpoint=engine::nextInventoryCheckpoint(w.actor);
                w.checkpointPeers=environmentPickupAuthority_->pickupPeerMask(p);
                const u32 key[5]={p.dType,p.dContainer,p.dContainerSerial,p.dIndex,p.dSerial};
                if (p.ownerId) {
                    environmentCommittedActors_.insert(actorWire);
                    if (w.checkpointPeers&(1u<<p.ownerId))
                        inventoryAwaitingActorAck_[actorWire]=std::make_pair(p.ownerId,w.checkpoint);
                }
                if (!publishEnvironmentActorCheckpoint(net,w.actor,key,w.checkpoint,0,&p,&actual)) { ++it;continue; }
                net.queueInvSnapshot(0,0,key,actual.empty()?0:&actual[0],(unsigned)actual.size(),
                    INV_FLAG_TRANSACTION|INV_FLAG_CHECKPOINT|INV_FLAG_WORLD_AFTER,w.checkpoint);
                w.checkpointPublished=true;
            }
            w.checkpointPeers&=environmentPickupAuthority_->pickupPeerMask(p);
            if (w.checkpointPeers || !environmentPickupAuthority_->pickupRecoveryCurrent(p,w.source.object,consumed,true)) {
                ++it;continue;
            }
            if (!p.ownerId || (environmentPickupAuthority_->pickupPeerMask(p)&(1u<<p.ownerId)))
                environmentCommittedActors_.erase(actorWire);
            engine::releaseEnvironmentPickupActor(w.actor);environmentPickupAuthority_->releasePickup(p);
            retainEnvironmentPickup(w);
            worldPickups_.erase(it++);continue;
        }
        if (!sourceCurrent && (!sameGeneration || isHostRole() || !w.sent)) {
            if (sameGeneration && isHostRole()) w.rejected=true;
            else {
                if (sameGeneration) engine::releaseEnvironmentPickupActor(w.actor);
                environmentPickupAuthority_->releasePickup(p);worldPickups_.erase(it++);continue;
            }
        }
        if (!isHostRole()) {
            if (!w.sent && !w.retired) {
                std::vector<InvItemEntry> empty;
                net.queueInvXfer(p,empty); // intent precedes its authenticated full preimage
                traceEnvironmentPickupStage(p,"request_queued",static_cast<u32>(w.before.size()),w.actor);
                const u32 key[5]={p.dType,p.dContainer,p.dContainerSerial,p.dIndex,p.dSerial};
                net.queueInvSnapshot(localId_,0,key,w.before.empty()?0:&w.before[0],
                    (unsigned)w.before.size(),INV_FLAG_WORLD_BEFORE,p.actorRevision);
                w.sent=true;
            }
            bool complete=false;
            if (w.verdict && !w.retired) {
                static std::vector<InvItemEntry> actual;
                if (w.rejected)
                    complete=captureWorldPickupActor(w.actor,actual) &&
                        inventory_transaction::equivalentCheckpoint(w.before.empty()?0:&w.before[0],(unsigned)w.before.size(),
                            actual.empty()?0:&actual[0],(unsigned)actual.size());
                else {
                    std::map<Key,InvRecv>::const_iterator received=invRecv_.find(keyForInvLocalHand(w.actor));
                    u32 epoch=0,digest=0;
                    complete=environmentPickupAuthority_->pickupPublished(p,w.source.object,&epoch,&digest) &&
                        epoch>=w.sourceEpoch && (epoch>w.sourceEpoch || digest==w.sourceDigest) &&
                        received!=invRecv_.end() && received->second.ownerId==0 && received->second.checkpoint &&
                        (environment::relocatablePickupSource(w.source.object)?received->second.revision>=w.checkpoint:
                            received->second.revision==w.checkpoint) && !received->second.dirty &&
                        !received->second.transaction && !received->second.truncated;
                }
            }
            if (w.retired && p.worldToken==environmentActorWorldToken_ &&
                environmentPickupAuthority_->allLoadedRegionsReady()) {
                static std::vector<InvItemEntry> actual;
                if (captureWorldPickupActor(w.actor,actual)) {
                    const bool consumed=inventory_transaction::pickupConserved(w.before.empty()?0:&w.before[0],
                        (unsigned)w.before.size(),actual.empty()?0:&actual[0],(unsigned)actual.size(),
                        w.source.object.item,p.quantity);
                    const bool unchanged=inventory_transaction::equivalentCheckpoint(w.before.empty()?0:&w.before[0],
                        (unsigned)w.before.size(),actual.empty()?0:&actual[0],(unsigned)actual.size());
                    std::map<Key,InvRecv>::const_iterator received=invRecv_.find(keyForInvLocalHand(w.actor));
                    const bool checkpoint=received!=invRecv_.end() && received->second.ownerId==0 &&
                        received->second.checkpoint && !received->second.dirty && !received->second.transaction &&
                        !received->second.truncated;
                    complete=(consumed || unchanged) && environmentPickupAuthority_->pickupRecoveryCurrent(p,w.source.object,consumed) &&
                        (checkpoint || (w.verdict && (consumed?!w.rejected:w.rejected)));
                    if (checkpoint)
                        for (std::map<WorldPickupReplicaId,WorldPickupReplica>::const_iterator r=worldPickupReplicas_.begin();
                             r!=worldPickupReplicas_.end();++r)
                            if (r->second.completed && r->second.native.proven() &&
                                r->second.command.worldToken==p.worldToken && r->second.command.worldObjectId==p.worldObjectId &&
                                !memcmp(r->second.actor,w.actor,20) &&
                                environmentPickupAuthority_->pickupRecoveryCurrent(p,r->second.source.object,true))
                                { complete=true;break; }
                }
                if (!complete && !w.verdict && (!w.lastProbe || nowMs()-w.lastProbe>=1000)) {
                    std::vector<InvItemEntry> empty;net.queueInvXfer(p,empty);
                    w.lastProbe=nowMs(); // retry identity only; never resubmit native work
                }
            }
            if (complete) {
                engine::releaseEnvironmentPickupActor(w.actor);environmentPickupAuthority_->releasePickup(p);
                worldPickups_.erase(it++);continue;
            }
            ++it;continue;
        }
        if (w.retired && !w.verdict && w.submitted &&
            !engine::cancelEnvironmentPickupOrder(w.actor)) {
            engine::revokeEnvironmentPickupActor(w.actor);++it;continue;
        }
        const u32 now=nowMs();
        if (w.lastProbe && now-w.lastProbe<250) { ++it;continue; }
        w.lastProbe=now;
        if (!w.submitted && !w.retired && !w.rejected && !w.preimageReady)
            traceEnvironmentPickupStage(p,"waiting_authenticated_preimage",0,w.actor);
        if (!w.submitted && !w.retired && !w.rejected && w.preimageReady) {
            unsigned int wire[5]={p.dType,p.dContainer,p.dContainerSerial,p.dIndex,p.dSerial},actor[5];
            engine::EnvironmentNativeRow source;
            if (!environmentPickupAuthority_->validatePickup(p,source) ||
                (environment::runtimePickupSource(w.source.object) &&
                    (memcmp(source.hand,w.source.hand,sizeof(source.hand)) ||
                     !engine::environmentPickupSourceCurrent(gw,w.source))) ||
                !resolveEnvironmentActor(p.ownerId,wire,actor) || memcmp(actor,w.actor,20)) {
                w.rejected=true;
                traceEnvironmentPickupStage(p,"source_revalidation_or_actor_rejected",0,w.actor);
            } else {
                // Sender is frozen; only this exact reservation may install its
                // complete owned preimage. A stale HOST starter-kit proxy is not truth.
                if (!w.preimageInstalled) {
                    w.preimageApplying=true; // set before the first possible native write
                    engine::applyContainerContents(gw,w.actor,w.before.empty()?0:&w.before[0],(unsigned)w.before.size(),false);
                    static std::vector<InvItemEntry> applied;
                    const bool captured=captureWorldPickupActor(w.actor,applied);
                    if (!captured || !inventory_transaction::equivalentCheckpoint(w.before.empty()?0:&w.before[0],
                            (unsigned)w.before.size(),applied.empty()?0:&applied[0],(unsigned)applied.size())) {
                        traceEnvironmentPickupStage(p,captured?"preimage_not_equivalent":"preimage_capture_failed",
                            static_cast<u32>(applied.size()),w.actor);++it;continue;
                    }
                    w.preimageApplying=false;w.preimageInstalled=true;
                }
                if (!engine::authorizeEnvironmentPickupActor(w.actor,source.hand)) {
                    traceEnvironmentPickupStage(p,"native_authorization_failed",0,w.actor);++it;continue;
                }
                w.submitted=true; // even an escaping native fault must never cause a retry
                const bool submitted=engine::submitEnvironmentPickupOrder(gw,w.actor,
                    environment::runtimePickupSource(w.source.object)?w.source:source);
                traceEnvironmentPickupStage(p,"native_submitted",submitted?1u:0u,w.actor);
            }
        }
        if (w.submitted && !w.proven && w.preimageReady) {
            static std::vector<engine::EnvironmentNativeRow> native;procedural::NativeCensusFence census;
            static std::vector<InvItemEntry> after;
            if (captureWorldPickupActor(w.actor,after) &&
                engine::captureEnvironmentItems(gw,p.worldRegionX,p.worldRegionZ,native,&census,0,true) &&
                census.current(engine::environmentOriginRevision())) {
                const bool empty=pickupNativeAfterimage(gw,w.source,w.actor,native,true);
                const bool unchanged=pickupNativeAfterimage(gw,w.source,w.actor,native,false);
                traceEnvironmentPickupStage(p,empty?"native_source_consumed":
                    unchanged?"native_source_unchanged":"native_source_neither_afterimage",
                    static_cast<u32>(after.size()),w.actor);
                if (empty && inventory_transaction::pickupConserved(
                    w.before.empty()?0:&w.before[0],(unsigned)w.before.size(),
                    after.empty()?0:&after[0],(unsigned)after.size(),w.source.object.item,p.quantity)) {
                    engine::revokeEnvironmentPickupActor(w.actor);
                    w.proven=true;environmentPickupAuthority_->provePickup(p);
                    publishEnvironmentPickupReplicas(net,w);
                    environmentCommittedActors_.insert(actorWire);
                    coop::logLine("[environment-pickup] PROVEN complete native source and actor conservation");
                } else if (unchanged &&
                    inventory_transaction::equivalentCheckpoint(w.before.empty()?0:&w.before[0],(unsigned)w.before.size(),
                        after.empty()?0:&after[0],(unsigned)after.size())) {
                    if (w.retired) w.rejected=true; // cancellation preceded this fresh full witness
                    else {
                        bool pending=true;
                        if (engine::environmentPickupOrderPending(w.actor,&pending) && !pending) {
                            // An ended/refused native order is not success. Revoke,
                            // cancel, then prove both unchanged planes again before rejection.
                            engine::revokeEnvironmentPickupActor(w.actor);w.retired=true;
                            traceEnvironmentPickupStage(p,"native_order_ended_or_refused",0,w.actor);
                        }
                    }
                }
            }
            else traceEnvironmentPickupStage(p,"native_proof_capture_failed",0,w.actor);
        }
        if ((w.rejected || (w.retired && !w.submitted)) && !w.verdict) {
            InvXferAckPacket ack;memset(&ack,0,sizeof(ack));
            ack.type=PKT_INV_XFER_ACK;ack.operation=INV_OP_WORLD_PICKUP;ack.wallet=-1;
            ack.xferOwnerId=p.ownerId;ack.xferId=p.xferId;ack.requested=p.quantity;
            ack.worldToken=p.worldToken;ack.worldLoadId=p.worldLoadId;
            InboundInvXferAck& result=appliedXfers_[it->first];result.ownerId=0;result.pkt=ack;
            inventory_transaction::remember(transactionIntents_,p);
            net.queueInvXferAck(ack);w.verdict=true;
            traceEnvironmentPickupStage(p,"rejected_after_unchanged_proof",0,w.actor);
            engine::releaseEnvironmentPickupActor(w.actor);environmentPickupAuthority_->releasePickup(p);
            worldPickups_.erase(it++);continue;
        }
        if (w.proven && !w.verdict &&
            environmentPickupAuthority_->pickupPublished(p,w.source.object,&w.sourceEpoch,&w.sourceDigest)) {
            static std::vector<InvItemEntry> after;
            if (!captureWorldPickupActor(w.actor,after) ||
                !inventory_transaction::pickupConserved(w.before.empty()?0:&w.before[0],(unsigned)w.before.size(),
                    after.empty()?0:&after[0],(unsigned)after.size(),w.source.object.item,p.quantity)) { ++it;continue; }
            if (!w.checkpoint) w.checkpoint=engine::nextInventoryCheckpoint(w.actor);
            w.checkpointPeers=environmentPickupAuthority_->pickupPeerMask(p);
            const u32 key[5]={p.dType,p.dContainer,p.dContainerSerial,p.dIndex,p.dSerial};
            if (!publishEnvironmentActorCheckpoint(net,w.actor,key,w.checkpoint,0,&p,&after)) {
                traceEnvironmentPickupStage(p,"actor_checkpoint_publish_failed",w.checkpoint,w.actor);++it;continue;
            }
            if (p.ownerId && !w.retired) inventoryAwaitingActorAck_[actorWire]=std::make_pair(p.ownerId,w.checkpoint);
            net.queueInvSnapshot(0,0,key,after.empty()?0:&after[0],(unsigned)after.size(),
                INV_FLAG_TRANSACTION|INV_FLAG_CHECKPOINT|INV_FLAG_WORLD_AFTER,w.checkpoint);
            traceEnvironmentPickupStage(p,"world_after_queued",w.checkpoint,w.actor);
            w.checkpointPublished=true;
            InvXferAckPacket ack;memset(&ack,0,sizeof(ack));
            ack.type=PKT_INV_XFER_ACK;ack.operation=INV_OP_WORLD_PICKUP;ack.wallet=-1;
            ack.xferOwnerId=p.ownerId;ack.xferId=p.xferId;ack.requested=ack.applied=p.quantity;ack.verdict=XFER_ACK_ACCEPT;
            ack.worldToken=p.worldToken;ack.worldLoadId=p.worldLoadId;
            ack.worldCheckpoint=w.checkpoint;ack.worldEpoch=w.sourceEpoch;ack.worldDigest=w.sourceDigest;
            InboundInvXferAck& result=appliedXfers_[it->first];result.ownerId=0;result.pkt=ack;
            inventory_transaction::remember(transactionIntents_,p);
            net.queueInvXferAck(ack);w.verdict=true;
        }
        if (w.verdict) {
            w.checkpointPeers&=environmentPickupAuthority_->pickupPeerMask(p);
            if (!w.checkpointPeers && environmentPickupAuthority_->pickupAcknowledged(p,w.sourceEpoch)) {
                if (!p.ownerId || (environmentPickupAuthority_->pickupPeerMask(p)&(1u<<p.ownerId)))
                    environmentCommittedActors_.erase(actorWire);
                engine::releaseEnvironmentPickupActor(w.actor);environmentPickupAuthority_->releasePickup(p);
                retainEnvironmentPickup(w);
                worldPickups_.erase(it++);continue;
            }
        }
        ++it;
    }
}
void Replicator::publishInventoryResync(GameWorld* gw,NetLink& net,bool environmentOnly) {
    if (!isHostRole()) return;
    for (std::set<u32>::iterator peer=inventoryResyncPeers_.begin();peer!=inventoryResyncPeers_.end();) {
        bool found=false;
        for (std::map<Key,u32>::const_iterator actor=playerActorOwners_.begin();
             actor!=playerActorOwners_.end();++actor) {
            if (actor->second!=*peer) continue;
            found=true;
            // Never clone a newly claimed player's stale proxy starter gear.
            // ENV resyncs only actor truth it previously committed in this world.
            if (!environmentOnly || environmentCommittedActors_.count(actor->first))
                inventoryResyncActors_[actor->first]=*peer;
        }
        if (found) inventoryResyncPeers_.erase(peer++);else ++peer;
    }
    for (std::map<Key,u32>::iterator actor=inventoryResyncActors_.begin();actor!=inventoryResyncActors_.end();) {
        if (environmentOnly && !environmentCommittedActors_.count(actor->first)) { ++actor;continue; }
        unsigned int hand[5];
        if (!resolveInvWireHand(actor->first,hand) || inventoryCommitPending(hand)) { ++actor;continue; }
        static InvItemEntry contents[INV_SNAPSHOT_ITEMS_MAX];bool truncated=false;
        static std::vector<InvItemEntry> exact;
        unsigned count=0;
        const bool environmentActor=environmentCommittedActors_.count(actor->first)!=0;
        if (environmentOnly || environmentActor) {
            if (!captureWorldPickupActor(hand,exact)) { ++actor;continue; }
            count=(unsigned)exact.size();
        } else {
            count=engine::captureContainerContents(gw,hand,contents,INV_SNAPSHOT_ITEMS_MAX,0,&truncated,true);
            if (truncated) { ++actor;continue; }
        }
        u32 key[5];u8 kind;inventorySnapshotIdentity(keyForInvLocalHand(hand),key,kind);
        const u32 checkpoint=environmentActor?currentEnvironmentActorCheckpoint(hand,key,exact):engine::nextInventoryCheckpoint(hand);
        if (environmentActor && !publishEnvironmentActorCheckpoint(net,hand,key,checkpoint,0,0,&exact)) { ++actor;continue; }
        inventoryAwaitingActorAck_[actor->first]=std::make_pair(actor->second,checkpoint);
        net.queueInvSnapshot(0,kind,key,(environmentOnly || environmentActor)?(exact.empty()?0:&exact[0]):contents,count,
            INV_FLAG_TRANSACTION|INV_FLAG_CHECKPOINT|(environmentActor?INV_FLAG_WORLD_AFTER:0),checkpoint);
        inventoryResyncActors_.erase(actor++);
    }
}

Replicator::Key Replicator::keyForInvLocalHand(const unsigned int hand[5]) const {
    Key k; k.t=hand[0]; k.c=hand[1]; k.cs=hand[2]; k.i=hand[3]; k.s=hand[4];
    return k;
}
bool Replicator::queryScenarioInventoryRoot(GameWorld* gw,const unsigned int local[5],unsigned int canonical[5]) const {
    if (!gw || !local || !canonical || !engine::transactionInventory(local)) return false;
    const Key native=keyForInvLocalHand(local);
    Key wire;
    if (isHostRole()) {
        u32 published[5];u8 kind=0;
        inventorySnapshotIdentity(native,published,kind);
        wire=keyForInvLocalHand(published);
    } else wire=invWireKeyForLocal(native);
    unsigned int roundtrip[5];
    if (!resolveInvWireHand(wire,roundtrip) || memcmp(local,roundtrip,sizeof(roundtrip))) return false;
    if (!isHostRole()) {
        // An inventory is authored by HOST even when its NPC is outside the
        // movement stream. Certify the authenticated inventory binding itself,
        // not a raw shared-save hand or unrelated transform-writer ownership.
        std::map<Key,InvRecv>::const_iterator received=invRecv_.find(native);
        if (received==invRecv_.end()) return false;
        const InvRecv& r=received->second;
        if (r.ownerId!=0 || !(r.wireKey==wire) || !r.revision || r.dirty ||
            r.truncated || engine::inventoryRevision(local)!=r.revision) return false;
        static InvItemEntry current[INV_SNAPSHOT_ITEMS_MAX];
        bool truncated=false;
        const unsigned int count=engine::captureContainerContents(
            gw,local,current,INV_SNAPSHOT_ITEMS_MAX,0,&truncated,true);
        if (truncated) return false;
        // Native shop refreshes may repack their display grid. Transaction
        // identity is the full stock, equipment and nested-container contents,
        // not the screen coordinates of its icons.
        if (!inventory_transaction::equivalentCheckpoint(
                r.items.empty()?0:&r.items[0],(unsigned int)r.items.size(),current,count))
            return false;
    }
    canonical[0]=wire.t;canonical[1]=wire.c;canonical[2]=wire.cs;
    canonical[3]=wire.i;canonical[4]=wire.s;
    return true;
}

#ifdef KENSHICOOP_HARNESS
bool Replicator::queryScenarioBodyBinding(GameWorld* gw,const unsigned int local[5],unsigned int canonical[5]) const {
    if (!gw || !local || !canonical) return false;
    Character* selected=engine::resolveCharByHand(local[3],local[4],local[0],local[1],local[2]);
    RootObject* physical=engine::resolveObjectByHand(local);
    unsigned int actual[5];
    if (!selected || physical!=reinterpret_cast<RootObject*>(selected) ||
        !engine::readObjectHand(physical,actual) || memcmp(local,actual,sizeof(actual))) return false;
    const Key native=keyForInvLocalHand(local);
    Key wire;
    if (isHostRole()) {
        // Require an actually published HOST NPC inventory, not merely a hand
        // that happens to resolve in the shared save.
        std::map<Key,InvPub>::const_iterator published=invPub_.find(native);
        if (ownerClassForHand(local)!=0 || published==invPub_.end() || !published->second.revision)
            return false;
        u32 words[5];u8 kind=0;
        inventorySnapshotIdentity(native,words,kind);
        wire=keyForInvLocalHand(words);
    } else {
        // ingestInv admitted this owner/wire/native binding from authenticated
        // HOST traffic. Dirty/truncated stock and checkpoint revisions describe
        // contents readiness, not the lifetime identity of this physical actor.
        std::map<Key,InvRecv>::const_iterator received=invRecv_.find(native);
        if (received==invRecv_.end() || received->second.ownerId!=0 || !received->second.revision)
            return false;
        wire=received->second.wireKey;
    }
    // Physical actor resolution only. resolveInvWireHand would query the
    // commerce projection and can refresh shop stock; this reader must not.
    Character* roundtrip=resolveEventChar(wire);
    if (roundtrip!=selected ||
        !engine::readObjectHand(reinterpret_cast<RootObject*>(roundtrip),actual) ||
        memcmp(local,actual,sizeof(actual))) return false;
    canonical[0]=wire.t;canonical[1]=wire.c;canonical[2]=wire.cs;
    canonical[3]=wire.i;canonical[4]=wire.s;
    return true;
}
#endif

Character* Replicator::resolveEventChar(const Key& k) const {
    for (std::map<Key, Key>::const_iterator owned = publishAsWire_.begin();
         owned != publishAsWire_.end(); ++owned) {
        if ((owned->second < k) || (k < owned->second)) continue;
        const Key& native = owned->first;
        return engine::resolveCharByHand(native.i, native.s,
            native.t, native.c, native.cs);
    }
    std::map<Key, Character*>::const_iterator pit = proxyByKey_.find(k);
    if (pit == proxyByKey_.end() || !pit->second)
        return engine::resolveCharByHand(k.i, k.s, k.t, k.c, k.cs);
    // Re-ask the engine instead of handing back the cached pointer, and use the
    // TYPED hand API so the two legacy component orders cannot be swapped here -
    // getting that wrong is a silent no-op, which is the failure mode this whole
    // helper exists to remove.
    ObjectHand h;
    if (!engine::charHandOf(pit->second, h)) return 0;
    return engine::resolveChar(h);
}

bool Replicator::resolveInvLocalHand(const Key& k,unsigned int out[5]) const {
    out[0]=k.t; out[1]=k.c; out[2]=k.cs; out[3]=k.i; out[4]=k.s;
    return engine::containerInventoryAvailable(out);
}

Replicator::Key Replicator::invWireKeyForLocal(const Key& local) const {
    std::map<Key,Key>::const_iterator claim = publishAsWire_.find(local);
    if (claim != publishAsWire_.end()) return claim->second;
    std::map<Key,Key>::const_iterator build = mintByLocal_.find(local);
    if (build != mintByLocal_.end()) return build->second;
    unsigned int hand[5] = { local.t, local.c, local.cs, local.i, local.s };
    RootObject* object = engine::resolveObjectByHand(hand);
    std::map<Character*,Key>::const_iterator actor =
        canonicalOf_.find(reinterpret_cast<Character*>(object));
    if (actor != canonicalOf_.end() && actor->second.t == local.t) return actor->second;
    for (std::map<Key,EnvironmentPickupActorBinding>::const_iterator binding=environmentPickupActorBindings_.begin();
         binding!=environmentPickupActorBindings_.end();++binding)
        if (binding->second.local==local && binding->second.generation==engine::groundItemIdentityGeneration()) {
            std::map<Key,u32>::const_iterator claim=playerActorOwners_.find(binding->first);
            if (claim!=playerActorOwners_.end() && claim->second==binding->second.anchor.actorOwner) return binding->first;
        }
    for (std::map<Key,FixtureRow>::const_iterator f = fixtureMap_.begin(); f != fixtureMap_.end(); ++f)
        if (f->second.resolved && memcmp(hand, f->second.hand, sizeof(hand)) == 0) return f->first;
    return local;
}

bool Replicator::resolveInvWireHand(const Key& k,unsigned int out[5]) const {
    // Claims rename a join's LOCAL squad to the host's wire identity. Never
    // confuse a colliding local hand with the peer body named by the packet.
    for (std::map<Key,Key>::const_iterator it=publishAsWire_.begin();it!=publishAsWire_.end();++it)
        if (!(it->second<k) && !(k<it->second))
            return resolveInvLocalHand(it->first,out);
    std::map<Key,EnvironmentPickupActorBinding>::const_iterator attested=environmentPickupActorBindings_.find(k);
    if (attested!=environmentPickupActorBindings_.end()) {
        // The authenticated identity binding is read-only and world/load-lived.
        // Catalogue advancement revokes movement/checkpoint authority, not an
        // already proven native UID mapping used by ordinary inventory traffic.
        std::map<Key,u32>::const_iterator claim=playerActorOwners_.find(k);
        if (attested->second.generation!=engine::groundItemIdentityGeneration() ||
            claim==playerActorOwners_.end() || claim->second!=attested->second.anchor.actorOwner ||
            !engine::findEnvironmentPickupActorByIdentity(environmentActorWorld_,attested->second.anchor,out) ||
            !(keyForInvLocalHand(out)==attested->second.local)) return false;
        return engine::containerInventoryAvailable(out);
    }
    std::map<Key,Character*>::const_iterator proxy=proxyByKey_.find(k);
    std::map<Key,Key>::const_iterator localClaim=publishAsWire_.find(k);
    bool renamed=localClaim!=publishAsWire_.end() &&
                 ((localClaim->second<k) || (k<localClaim->second));
    if (!renamed && !fixtureMap_.count(k) && !ownBuilds_.count(k) && !peerBuilds_.count(k) &&
        resolveInvLocalHand(k,out) &&
        (ownerClassForHand(out) == 1 || proxy == proxyByKey_.end() || !proxy->second)) return true;
    if (proxy!=proxyByKey_.end() && proxy->second &&
        engine::readObjectHand(reinterpret_cast<RootObject*>(proxy->second),out) &&
        engine::containerInventoryAvailable(out)) return true;
    std::map<Key,OwnBuild>::const_iterator own=ownBuilds_.find(k);
    if (own!=ownBuilds_.end())
        return !own->second.removed && resolveInvLocalHand(keyForInvLocalHand(own->second.hand),out);
    std::map<Key,PeerBuild>::const_iterator peer=peerBuilds_.find(k);
    if (peer!=peerBuilds_.end())
        return peer->second.minted==1 && !peer->second.removed &&
               resolveInvLocalHand(keyForInvLocalHand(peer->second.localHand),out);
    if (fixtureMap_.count(k)) return localHandForFixtureKey(k,out);
    return !renamed && resolveInvLocalHand(k,out);
}

void Replicator::inventorySnapshotIdentity(const Key& local, u32 wireKey[5], u8& keyKind) const {
    Key wire = local;
    keyKind = ownBuilds_.count(local) ? 1 : 0;
    std::map<Key, Key>::const_iterator mint = mintByLocal_.find(local);
    if (mint != mintByLocal_.end()) { keyKind = 1; wire = mint->second; }
    std::map<Key, Key>::const_iterator claim = publishAsWire_.find(local);
    if (claim != publishAsWire_.end()) wire = claim->second;
    wireKey[0] = wire.t; wireKey[1] = wire.c; wireKey[2] = wire.cs;
    wireKey[3] = wire.i; wireKey[4] = wire.s;
}

bool Replicator::inventoryCommitPending(const unsigned int hand[5]) const {
    // An unavailable native inventory is unknown, not an authoritative empty state.
    if (!engine::containerInventoryAvailable(hand)) return true;
    if (engine::environmentPickupActorPending(hand)) return true;
    // A cursor lifetime does not depend on which inventory panel is visible.
    if (engine::itemTransferPending(hand)) return true;
    Key local = keyForInvLocalHand(hand);
    std::map<Key,InvRecv>::const_iterator commit=invRecv_.find(local);
    if (commit!=invRecv_.end() && commit->second.transaction && commit->second.dirty)
        return true;
    if (wdPendingDrop(local)) return true;
    for (std::map<u32,XferOut>::const_iterator x=xferOut_.begin();x!=xferOut_.end();++x)
        if ((!x->second.srcPeer && !(x->second.src < local) && !(local < x->second.src)) ||
            (!x->second.dstPeer && !(x->second.dst < local) && !(local < x->second.dst)))
            return true;
    return false;
}

void Replicator::queueXferVerdict(GameWorld* gw, NetLink& net, const InvXferPacket& intent,
                                  const InboundInvXferAck& result) {
    if (intent.operation==1 || intent.operation==2) {
        if (!isHostRole()) return;
        const u32 endpoints[2][5]={{intent.sType,intent.sContainer,intent.sContainerSerial,
                                   intent.sIndex,intent.sSerial},
                                  {intent.dType,intent.dContainer,intent.dContainerSerial,
                                   intent.dIndex,intent.dSerial}};
        // Destination is queued first; the bundled source/ACK closes the barrier.
        for (int endpoint=1;endpoint>=0;--endpoint) {
            Key key=keyForInvLocalHand(endpoints[endpoint]); unsigned int native[5];
            if (!resolveInvWireHand(key,native)) return;
            static InvItemEntry rows[INV_SNAPSHOT_ITEMS_MAX]; bool truncated=false; u32 hash=0;
            unsigned int count=engine::captureContainerContents(gw,native,rows,INV_SNAPSHOT_ITEMS_MAX,
                                                                &hash,&truncated,true);
            u32 wire[5]; u8 kind; inventorySnapshotIdentity(keyForInvLocalHand(native),wire,kind);
            u32 revision=ownsInventoryLocalHand(native) ?
                engine::observeInventoryRevision(native,hash) : engine::nextInventoryCheckpoint(native);
            u8 flags=INV_FLAG_TRANSACTION | (truncated ? INV_FLAG_TRUNCATED : 0);
            if (!ownsInventoryLocalHand(native)) {
                flags|=INV_FLAG_CHECKPOINT;
                inventoryAwaitingActorAck_[invWireKeyForLocal(keyForInvLocalHand(native))]=
                    std::make_pair(intent.ownerId,revision);
            }
            // Keep the one actor-image cache aligned with genuine complete HOST
            // commerce publications too. Historical recovery must not reuse an
            // older ENV point after a newer real actor checkpoint was published.
            std::map<Key,EnvironmentActorCheckpointImage>::iterator published=
                environmentActorCheckpointImages_.find(keyForInvLocalHand(wire));
            if (!kind && wire[0]==1 && !truncated && published!=environmentActorCheckpointImages_.end() &&
                revision>published->second.revision) {
                published->second.items.assign(rows,rows+count);published->second.revision=revision;
                published->second.generation=engine::groundItemIdentityGeneration();
            }
            if (endpoint) net.queueInvSnapshot(0,kind,wire,rows,count,flags,revision);
            else {
                InvSnapshotHeader snapshot; memset(&snapshot,0,sizeof(snapshot));
                snapshot.type=PKT_INV_SNAPSHOT; snapshot.ownerId=0; snapshot.keyKind=kind;
                snapshot.flags=flags; snapshot.revision=revision;
                snapshot.cType=wire[0]; snapshot.cContainer=wire[1];
                snapshot.cContainerSerial=wire[2]; snapshot.cIndex=wire[3]; snapshot.cSerial=wire[4];
                snapshot.count=(u16)count;
                net.queueInvXferAck(result.pkt,result.contents,snapshot,rows);
            }
        }
        return;
    }
    unsigned int hand[5];
    Key source; source.t = intent.sType; source.c = intent.sContainer;
    source.cs = intent.sContainerSerial; source.i = intent.sIndex; source.s = intent.sSerial;
    if (!resolveInvWireHand(source, hand) || !ownsInventoryLocalHand(hand)) {
        Key destination; destination.t = intent.dType; destination.c = intent.dContainer;
        destination.cs = intent.dContainerSerial; destination.i = intent.dIndex;
        destination.s = intent.dSerial;
        if (!resolveInvWireHand(destination, hand) || !ownsInventoryLocalHand(hand)) return;
    }
    static InvItemEntry items[INV_SNAPSHOT_ITEMS_MAX]; bool truncated = false;
    unsigned int count = 0;
    bool unsettled = inventoryCommitPending(hand);
    if (unsettled) {
        // The verdict must still leave: waiting for another outgoing verdict here
        // would deadlock simultaneous trades. An empty INCOMPLETE description says
        // "unknown", never "gone", and exposes no other speculative item.
        truncated = true;
    } else {
        count = engine::captureContainerContents(gw, hand, items, INV_SNAPSHOT_ITEMS_MAX,
                                                 0, &truncated, true);
    }
    u32 wireKey[5]; u8 keyKind;
    inventorySnapshotIdentity(keyForInvLocalHand(hand), wireKey, keyKind);
    InvSnapshotHeader snapshot; memset(&snapshot, 0, sizeof(snapshot));
    snapshot.type = (u8)PKT_INV_SNAPSHOT; snapshot.ownerId = result.pkt.ownerId;
    snapshot.keyKind = keyKind; snapshot.flags = truncated ? INV_FLAG_TRUNCATED : 0;
    snapshot.cType = wireKey[0]; snapshot.cContainer = wireKey[1];
    snapshot.cContainerSerial = wireKey[2]; snapshot.cIndex = wireKey[3];
    snapshot.cSerial = wireKey[4]; snapshot.count = (u16)count;
    u32 snapshotHash=0;
    for (unsigned int r=0;r<count;++r) snapshotHash+=invEntryHash(items[r]);
    snapshot.revision=truncated ? engine::inventoryRevision(hand) :
                                 engine::observeInventoryRevision(hand,snapshotHash);
    if (truncated) {
        Key canonical; canonical.t = snapshot.cType; canonical.c = snapshot.cContainer;
        canonical.cs = snapshot.cContainerSerial; canonical.i = snapshot.cIndex;
        canonical.s = snapshot.cSerial;
        deferredInvCommits_.insert(canonical);
    }
    net.queueInvXferAck(result.pkt, result.contents, snapshot, items);
}

void Replicator::publishDeferredInventoryCommits(GameWorld* gw, NetLink& net, u8 localOwnerId) {
    if (deferredInvCommits_.empty()) return;
    static InvItemEntry items[INV_SNAPSHOT_ITEMS_MAX];
    unsigned long now = nowMs();
    for (std::set<Key>::iterator it = deferredInvCommits_.begin();
         it != deferredInvCommits_.end();) {
        unsigned int hand[5];
        if (!resolveInvWireHand(*it, hand)) { ++it; continue; }
        if (!ownsInventoryLocalHand(hand)) { deferredInvCommits_.erase(it++); continue; }
        if (inventoryCommitPending(hand)) { ++it; continue; }
        Key local = keyForInvLocalHand(hand);
        u32 wireKey[5]; u8 keyKind;
        inventorySnapshotIdentity(local, wireKey, keyKind);
        u32 hash = 0;
        bool truncated = false;
        unsigned int count = engine::captureContainerContents(gw, hand, items, INV_SNAPSHOT_ITEMS_MAX,
                                                             &hash, &truncated, true);
        // An incomplete native capture cannot discharge the full-commit obligation.
        if (truncated) { ++it; continue; }
        net.queueInvSnapshot(localOwnerId, keyKind, wireKey, items, count, (u8)0,
                             engine::observeInventoryRevision(hand,hash));
        std::map<Key, InvPub>::iterator pub = invPub_.find(local);
        if (pub != invPub_.end()) {
            unsigned int units = 0;
            for (unsigned int i = 0; i < count; ++i)
                units += (items[i].quantity < 1) ? 1u : (unsigned int)items[i].quantity;
            pub->second.hash = hash; pub->second.lastSendMs = now;
            pub->second.pendingHash = hash; pub->second.pendingSince = now;
            pub->second.lastSentN = count; pub->second.lastSentUnits = units;
        }
        deferredInvCommits_.erase(it++);
    }
}

void Replicator::publishInventories(GameWorld* gw, NetLink& net, u32 ownerId) {
    engine::configureInventoryTransactions(isHostRole(),moneySync_ || storeSync_,moneySync_);
    publishInventoryCheckpointAcks(net,ownerId);
    unsigned int merchantHands[64][5];
    unsigned int merchantCount=engine::enumMerchantInventoryHands(gw,merchantHands,64);
    publishInventoryResync(gw,net,false);
    // Author the inventory of every container we OWN. ownHands_ is the per-tick set of
    // owned squad-member hands (a character's own hand IS its personal-inventory
    // container hand), so streaming it makes inventory sync fully BIDIRECTIONAL and
    // disjoint by the same tab-rank partition as positional sync (host streams tab-0
    // members, join streams tab-1 members - Doctrine 8). ownedContainers_ adds any
    // explicitly-registered non-squad container (e.g. a baked storage chest / the
    // SETUP-seeded leader). applyInventories skips this same union, so no client ever
    // reconciles a container it authors.
    std::set<Key> owned = ownedContainers_;
    owned.insert(ownHands_.begin(), ownHands_.end());
    if (isHostRole() && moneySync_) {
        for (unsigned int m=0;m<merchantCount;++m) {
            Key merchant=keyForInvLocalHand(merchantHands[m]);
            owned.insert(merchant);
            censusContainers_.insert(merchant);
        }
    }
    // Protocol 34 (storeSync, HOST only): fold in the ~1 Hz container census -
    // every COMPLETE storage chest / machine container near the interest
    // centers becomes an authored container, riding the same per-container
    // hash + settle + safety-resend gate below. The census set is replaced
    // wholesale each pass (containers leaving interest stop being captured;
    // their invPub_ baseline survives for the return).
    if (storeSync_ && isHostRole()) {
        unsigned long cnow = nowMs();
        if (contCensusMs_ == 0 || (cnow - contCensusMs_) >= 1000) {
            contCensusMs_ = cnow;
            const unsigned int MAX_STORE  = 96;
            const unsigned int MAX_CORPSE = 32;
            const float STORE_R  = 400.0f;
            const float CORPSE_R = 400.0f;
            static engine::ContRead stores[MAX_STORE];   // main-thread only
            static engine::ContRead corpses[MAX_CORPSE];
            unsigned int ns = engine::enumContainersNear(gw, STORE_R, stores, MAX_STORE);
            unsigned int nc = engine::enumLootInventoriesNear(gw, CORPSE_R,
                                                                corpses, MAX_CORPSE, true);
            censusContainers_.clear();
            for (unsigned int i = 0; i < ns; ++i) {
                if (!stores[i].hasInv) continue;
                Key k; k.t = stores[i].hand[0]; k.c = stores[i].hand[1];
                k.cs = stores[i].hand[2]; k.i = stores[i].hand[3];
                k.s = stores[i].hand[4];
                censusContainers_.insert(k);
            }
            for (unsigned int i = 0; i < nc; ++i) {
                if (!corpses[i].hasInv || !corpses[i].isDown) continue;
                Key k; k.t = corpses[i].hand[0]; k.c = corpses[i].hand[1];
                k.cs = corpses[i].hand[2]; k.i = corpses[i].hand[3];
                k.s = corpses[i].hand[4];
                if (ownHands_.count(k)) continue; // squad pocket already authored
                censusContainers_.insert(k);
            }
            for (unsigned int m=0;m<merchantCount && moneySync_;++m)
                censusContainers_.insert(keyForInvLocalHand(merchantHands[m]));
            char cb[128];
            _snprintf(cb, sizeof(cb) - 1,
                      "[inv] CENSUS store=%u lootNpc=%u authored=%u",
                      ns, nc, (unsigned)censusContainers_.size());
            cb[sizeof(cb) - 1] = '\0'; coop::logLine(cb);
        }
        owned.insert(censusContainers_.begin(), censusContainers_.end());
    }
    if (owned.empty()) return;
    // Periodic safety resend (late join / a container returning to interest). The channel
    // is RELIABLE, so this is not loss recovery - it is a cheap re-assert. With
    // INV_ITEMS_MAX at 64 a full snapshot is ~10 KB, so a censused chest farm re-asserting
    // every 5 s would cost real bandwidth for nothing; big snapshots re-assert on the slow
    // interval instead. Small ones keep the historical cadence.
    const unsigned long INV_RESEND_MS      = 5000;
    const unsigned long INV_RESEND_BIG_MS  = 30000;
    const unsigned int  INV_RESEND_BIG_N   = 24;   // entries above which "big" applies
    // A changed snapshot must be STABLE this long before we publish it. A change that only
    // REARRANGES or ADDS (entry count >= last sent) settles fast. A change that REMOVES an
    // entry settles much longer: mid-drag the UI holds the dragged item on the CURSOR, out
    // of the inventory entirely, for up to ~1 s - a transient "item gone" the peer would act
    // on by DESTROYING a worn item. Weapons DO refabricate now (spike 451 recipe), but a
    // destroy+refabricate round-trip still loses identity/quality and churns, so the long
    // window stays. Equip and unequip-to-bag keep the entry count (a MOVE), so they still
    // replicate promptly; only genuine removals (and the in-cursor flicker) wait it out.
    const unsigned long INV_SETTLE_MS        = 350;
    // 1800 -> 1000: the comment above measures the cursor hold at "up to ~1 s",
    // so 1800 was nearly double the hazard it guards. Combined with the panel
    // test below - which skips this window entirely when no drag is possible -
    // the worst case a player can feel drops from about two seconds to one.
    const unsigned long INV_REMOVE_SETTLE_MS = 1000;
    static InvItemEntry items[INV_SNAPSHOT_ITEMS_MAX];
    unsigned long now = nowMs();
    for (std::set<Key>::iterator it = owned.begin();
         it != owned.end(); ++it) {
        unsigned int cHand[5] = { it->t, it->c, it->cs, it->i, it->s };
        if (inventoryCommitPending(cHand)) continue;
        // Do NOT publish a container whose incoming snapshot we have not applied
        // yet. While an inventory panel is open here the apply is deferred (see
        // applyInventories), so this copy is knowingly behind the peer's - and
        // shipping it as authoritative is what duplicated loot: the peer applied
        // our stale, still-full corpse and its reconcile CREATED back the items
        // it had just taken. Session 12:31:30-12:32:05, host deferred for 35 s
        // while the join's remaining-count oscillated 1 -> 2 -> 1 -> 0 -> 1.
        // The peer keeps publishing what IT holds, so nothing is lost: the moment
        // the window closes we apply that and resume from an agreed state.
        //
        // Confirmed against the LIVE panel rather than the flag alone: guiDefer_
        // is only cleared when a further snapshot arrives, so a container that
        // was deferred once and then went quiet would otherwise stay muted for
        // the rest of the session. The map lookup is the cheap gate - only a
        // container already known to be deferred pays for the panel probe.
        if (guiDefer_.count(*it) != 0) {
            if (engine::containerGuiNeedsDefer(gw, cHand)) continue;
            guiDefer_.erase(*it);
            guiDeferSaid_.erase(*it);
        }
        u32 hash = 0;
        bool trunc = false;
        // includeNested (protocol 48): the ONLY capture that wants a worn container's own
        // contents, because this snapshot is what tells the peer where a bagged item lives.
        // Every other reader leaves it off - a nested entry describes a different inventory.
        unsigned int n = engine::captureContainerContents(gw, cHand, items, INV_SNAPSHOT_ITEMS_MAX,
                                                          &hash, &trunc, /*includeNested=*/true);
        // Total UNITS across the capture: the removal-settle signal (see InvPub).
        unsigned int units = 0;
        for (unsigned int ui = 0; ui < n; ++ui)
            units += (items[ui].quantity < 1) ? 1u : (unsigned int)items[ui].quantity;
        std::map<Key, InvPub>::iterator pit = invPub_.find(*it);
        bool first = (pit == invPub_.end());
        if (first) {
            // Track from now; let it settle before the initial publish (cheap, and avoids
            // emitting a half-built inventory captured mid-load).
            InvPub p; p.hash = 0; p.lastSendMs = 0; p.pendingHash = hash; p.pendingSince = now;
            p.lastSentN = 0; p.lastSentUnits = 0;
            p.revision=0;
            invPub_[*it] = p;
            pit = invPub_.find(*it);
        }
        InvPub& pub = pit->second;
        const u32 revision=engine::observeInventoryRevision(cHand,hash);
        bool sent = (pub.lastSendMs != 0) || (pub.hash != 0);
        // A completed remove/restore can return to the same contents during
        // settling. Its newer transaction revision must not wait for a resend.
        bool differs = !sent || (pub.hash != hash) || (pub.revision != revision);
        // Maintain the settle timer: restart it whenever the captured fingerprint moves.
        if (hash != pub.pendingHash) { pub.pendingHash = hash; pub.pendingSince = now; }
        // A removal (fewer UNITS than last sent) waits out the long window; everything
        // else (additions, equip<->loose moves) settles fast. Units not entries: at the
        // INV_ITEMS_MAX cap the entry count cannot fall, which silently disabled this
        // guard for exactly the full inventories that need it most.
        // The long window exists for ONE thing: an item held on the mouse cursor
        // mid-drag is out of the inventory entirely, and publishing that transient
        // would have the peer destroy a worn item. Dragging requires an OPEN
        // PANEL on this container - with no panel there is no cursor, no
        // transient, and nothing to wait out. So the long settle now applies only
        // where the hazard can actually occur, and a corpse being looted from the
        // other machine replicates at the short window instead of ~2 s later,
        // which is the delay reported after 0.1.13 made loot live at all.
        bool dragPossible = engine::containerGuiOpen(gw, cHand);
        unsigned long settleMs = (sent && units < pub.lastSentUnits && dragPossible)
                                     ? INV_REMOVE_SETTLE_MS : INV_SETTLE_MS;
        bool settled  = (now - pub.pendingSince >= settleMs);
        bool changed  = differs && settled;
        unsigned long resendMs = (n >= INV_RESEND_BIG_N) ? INV_RESEND_BIG_MS : INV_RESEND_MS;
        bool periodic = sent && !differs && (now - pub.lastSendMs >= resendMs);
        if (!changed && !periodic) continue;
        // W2 race guard: while the gear census has an unresolved DECREASE pending for this
        // container, a drop intent for it may still be debouncing (the spatial ground query
        // fails in towns, so detectAndPublishWeaponDrops retries for up to MAX_RETRY ticks).
        // Publishing the post-drop bag NOW would reach the peer first, its reconcile would
        // destroy the bag copy, and the late intent's relocateWeaponToGround would find
        // nothing to move (moved=0) - the item would exist only on the dropper's ground.
        // Hold the snapshot until the drop plane has spoken. Same cross-plane gating
        // pattern as wdSuppressed / xferPendingLoss. No worldSync gate needed: the census
        // this reads is only ever populated by detectAndPublishWeaponDrops, which the tick
        // skips entirely when world sync is off - so the predicate is false by construction.
        if (wdPendingDrop(*it)) {
            static int dumpHold = -1;
            if (dumpHold < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); dumpHold = (e && e[0] == '1') ? 1 : 0; }
            if (dumpHold) { char b[160]; _snprintf(b, sizeof(b) - 1,
                "[inv] HOLD hand=%u,%u,%u,%u,%u (gear decrease pending drop adjudication)",
                it->t, it->c, it->cs, it->i, it->s);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
            continue;
        }
        // Use the same authority identity for periodic snapshots and transfer commits.
        u8 keyKind;
        u32 wireKey[5];
        inventorySnapshotIdentity(*it, wireKey, keyKind);
        u8 sflags = trunc ? INV_FLAG_TRUNCATED : (u8)0;
        net.queueInvSnapshot(ownerId, keyKind, wireKey, items, n, sflags,revision);
        pub.hash = hash; pub.revision = revision;
        pub.lastSendMs = now; pub.lastSentN = n; pub.lastSentUnits = units;
        if (changed) {
            char b[200];
            _snprintf(b, sizeof(b) - 1,
                "[inv] SEND hand=%u,%u,%u,%u,%u kind=%u key=%u,%u,%u,%u,%u items=%u hash=%u",
                it->t, it->c, it->cs, it->i, it->s, (unsigned)keyKind,
                wireKey[0], wireKey[1], wireKey[2], wireKey[3], wireKey[4],
                n, hash);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            // Additive-only on the peer from here: surface it so the oracles can see when
            // a container is too big to describe (and therefore diverging, not converging).
            if (trunc) {
                char t[160]; _snprintf(t, sizeof(t) - 1,
                    "[inv] SEND-TRUNCATED hand=%u,%u,%u,%u,%u items=%u cap=%u "
                    "(peer reconcile is additive-only)",
                    it->t, it->c, it->cs, it->i, it->s, n, INV_SNAPSHOT_ITEMS_MAX);
                t[sizeof(t) - 1] = '\0'; coop::logLine(t);
            }
            static int dumpInv = -1;
            if (dumpInv < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); dumpInv = (e && e[0] == '1') ? 1 : 0; }
            if (dumpInv) { coop::logLine("[inv] SEND-state:"); engine::dumpInventory(gw, cHand); }
        }
    }
}

void Replicator::applyInventories(GameWorld* gw) {
    if (invRecv_.empty()) return;
    // The engine defers every inventory application while the native cursor
    // owns detached stock. Preserve dirty baselines and revisions as well:
    // consuming one here would let a later commerce commit use stale contents.
    if (engine::nativeInventoryCursorActive()) return;
    for (std::map<Key, InvRecv>::iterator it = invRecv_.begin(); it != invRecv_.end(); ++it) {
        if (!it->second.dirty) continue;
        it->second.dirty = false;
        // Never reconcile a container we author (defense-in-depth on the partition):
        // any explicitly-registered container OR any squad member we own this tick.
        const bool hostCommit=it->second.transaction && it->second.ownerId==0 && !isHostRole();
        if (!hostCommit && ownedContainers_.count(it->first) != 0) continue;
        if (!hostCommit && ownHands_.count(it->first) != 0) continue;
        if (isHostRole() && censusContainers_.count(it->first)) continue;
        const Key& k = it->first;
        // A mine's container key is the AUTHOR's hand for its own instance of
        // the node's building, which names nothing here - reconciling it
        // verbatim was a silent no-op, so the mine's output never crossed.
        unsigned int cHand[5];
        if (!resolveInvLocalHand(k,cHand)) { it->second.dirty=true; continue; }
        if (!isHostRole()) {
            const bool environmentHeld=environmentCheckpointHeld(it->second.wireKey);
            if (hostCommit && it->second.environment && !environmentHeld) {
                // Complete scoped authority classified this image as stale.
                // Native obligations retain their own gates; stale rows cannot mutate.
                it->second.transaction=false;it->second.checkpoint=false;continue;
            }
            if (hostCommit && it->second.environment) {
                std::map<Key,EnvironmentActorCheckpointImage>::const_iterator latest=
                    environmentActorCheckpointImages_.find(it->second.wireKey);
                if (latest==environmentActorCheckpointImages_.end() || latest->second.revision!=it->second.revision) {
                    it->second.dirty=true;continue; // a newer staged AFTER owns the pending plane
                }
            }
            if (!it->second.environment && environmentHeld) { it->second.dirty=true;continue; }
        }
        if (engine::environmentPickupActorPending(cHand) && !hostCommit) continue;
        if (!hostCommit && !isHostRole()) {
            bool held=false;
            for (std::map<WorldPickupReplicaId,WorldPickupReplica>::const_iterator r=worldPickupReplicas_.begin();
                 r!=worldPickupReplicas_.end();++r)
                if (r->first.first==it->second.wireKey && !r->second.completed &&
                    r->second.generation==engine::groundItemIdentityGeneration() &&
                    (r->second.native.attempted() || (!r->second.retired && environmentPickupAuthority_ &&
                        (environmentPickupAuthority_->pickupScopeCurrent(r->second.command) ||
                         environmentPickupAuthority_->pickupScopePending(r->second.command))))) { held=true;break; }
            if (held) { it->second.dirty=true;continue; }
        }
        if (hostCommit && it->second.environment && (!environmentActorWorld_ || !environmentPickupAuthority_ ||
            !environmentPickupAuthority_->allLoadedRegionsReady())) { it->second.dirty=true;continue; }
        WorldPickup* worldPickup=0;
        WorldPickupReplica* replicaPickup=0;
        if (hostCommit && it->second.environment) {
            const u32 canonical[5]={it->second.wireKey.t,it->second.wireKey.c,it->second.wireKey.cs,it->second.wireKey.i,it->second.wireKey.s};
            EnvironmentAnchor attested={};unsigned int physical[5];
            if (!environmentPickupAuthority_->pickupActorCheckpoint(canonical,it->second.revision,attested) ||
                !resolveEnvironmentPickupActor(it->second.wireKey,it->second.revision,physical) || memcmp(physical,cHand,20)) {
                it->second.dirty=true;continue;
            }
            bool blocked=false;
            for (std::map<WorldPickupReplicaId,WorldPickupReplica>::iterator replica=worldPickupReplicas_.begin();
                 replica!=worldPickupReplicas_.end();++replica) {
                WorldPickupReplica& r=replica->second;
                if (r.completed || !(replica->first.first==it->second.wireKey) ||
                    r.command.worldToken!=environmentActorWorldToken_ ||
                    r.generation!=engine::groundItemIdentityGeneration()) continue;
                // Native historical conservation was observed while frozen and
                // remains immutable. Final fresh actor truth may legitimately
                // differ after subsequent trades/use; never replay the old kit.
                if (!r.native.proven() || it->second.revision<r.command.actorRevision || memcmp(r.actor,cHand,20)) {
                    blocked=true;break;
                }
                replicaPickup=&r;
            }
            if (blocked) { it->second.dirty=true;continue; }
            if (replicaPickup && ownsInventoryLocalHand(cHand)) {
                static std::vector<InvItemEntry> actual;
                bool preserves=captureWorldPickupActor(cHand,actual) &&
                    inventory_transaction::equivalentCheckpoint(it->second.items.empty()?0:&it->second.items[0],
                        (unsigned)it->second.items.size(),actual.empty()?0:&actual[0],(unsigned)actual.size());
                for (std::map<WorldPickupReplicaId,WorldPickupReplica>::const_iterator r=worldPickupReplicas_.begin();
                     !preserves && r!=worldPickupReplicas_.end();++r)
                    if (r->first.first==it->second.wireKey && !r->second.completed && r->second.native.proven() &&
                        r->second.generation==engine::groundItemIdentityGeneration() &&
                        r->second.command.worldToken==environmentActorWorldToken_ && !memcmp(r->second.actor,cHand,20))
                        preserves=r->second.native.preservesOwnedKit(it->second.items.empty()?0:&it->second.items[0],
                            (unsigned)it->second.items.size());
                if (!preserves) { it->second.dirty=true;continue; }
            }
        }
        if (hostCommit && it->second.environment && it->second.environmentReplay && !replicaPickup) {
            bool unfinished=false;
            for (std::map<TransferId,WorldPickup>::const_iterator w=worldPickups_.begin();w!=worldPickups_.end();++w)
                if (!memcmp(w->second.actor,cHand,20)) { unfinished=true;break; }
            if (!unfinished) {
                // Equal checkpoint replay is not authority to rewrite a kit.
                // With no unfinished native obligation, only an actual complete
                // no-op readback may re-ACK; a newer owned kit is never replaced.
                static std::vector<InvItemEntry> actual;
                if (!engine::inventoryCheckpointPending(cHand) && captureWorldPickupActor(cHand,actual) &&
                    inventory_transaction::equivalentCheckpoint(it->second.items.empty()?0:&it->second.items[0],
                        (unsigned)it->second.items.size(),actual.empty()?0:&actual[0],(unsigned)actual.size()) &&
                    (ownsInventoryLocalHand(cHand) || engine::admitInventoryCheckpoint(cHand,it->second.revision,
                        it->second.items.empty()?0:&it->second.items[0],(unsigned)it->second.items.size(),
                        actual.empty()?0:&actual[0],(unsigned)actual.size(),false,false)))
                    inventoryCheckpointAcks_[it->second.wireKey]=InventoryCheckpointAck(it->second.revision,true);
                finishEnvironmentCheckpoint(it->second.wireKey,it->second.revision);
                it->second.transaction=false;it->second.checkpoint=false;continue;
            }
        }
        if (hostCommit && it->second.environment && ownsInventoryLocalHand(cHand) && !replicaPickup) {
            bool ownAuthority=false;
            for (std::map<TransferId,WorldPickup>::const_iterator w=worldPickups_.begin();w!=worldPickups_.end();++w)
                if (!memcmp(w->second.actor,cHand,20)) { ownAuthority=true;break; }
            if (!ownAuthority) {
                // Grants preceding this reliable afterimage were already drained.
                // It targets another observer: do not turn its broadcast into a
                // pending local transaction or freeze a newer owned kit.
                finishEnvironmentCheckpoint(it->second.wireKey,it->second.revision);
                it->second.transaction=false;it->second.checkpoint=false;continue;
            }
        }
        if (hostCommit && engine::environmentPickupActorPending(cHand)) {
            if (!it->second.environment) { it->second.dirty=true;continue; }
            bool correlated=replicaPickup && replicaPickup->native.proven();
            for (std::map<TransferId,WorldPickup>::iterator pickup=worldPickups_.begin();
                 pickup!=worldPickups_.end();++pickup) {
                WorldPickup& w=pickup->second;
                if (memcmp(w.actor,cHand,20)) continue;
                correlated=false;
                if (environment::relocatablePickupSource(w.source.object) && !replicaPickup) break;
                static std::vector<InvItemEntry> actual;
                if (!captureWorldPickupActor(cHand,actual)) break;
                // Never replace unrelated changes made since the owned freeze.
                if (!w.checkpointApplying && !replicaPickup && !inventory_transaction::equivalentCheckpoint(
                        w.before.empty()?0:&w.before[0],(unsigned)w.before.size(),
                        actual.empty()?0:&actual[0],(unsigned)actual.size())) break;
                if (replicaPickup && replicaPickup->native.proven()) {
                    correlated=it->second.checkpoint && !it->second.truncated &&
                        it->second.revision>=replicaPickup->command.actorRevision;
                } else if (w.retired) {
                    std::vector<InvItemEntry>& after=it->second.items;
                    const bool consumed=inventory_transaction::pickupConserved(w.before.empty()?0:&w.before[0],
                        (unsigned)w.before.size(),after.empty()?0:&after[0],(unsigned)after.size(),w.source.object.item,w.request.quantity);
                    const bool unchanged=inventory_transaction::equivalentCheckpoint(w.before.empty()?0:&w.before[0],
                        (unsigned)w.before.size(),after.empty()?0:&after[0],(unsigned)after.size());
                    correlated=it->second.checkpoint && !it->second.truncated && (consumed || unchanged) &&
                        environmentPickupAuthority_->pickupRecoveryCurrent(w.request,w.source.object,consumed);
                } else {
                    u32 epoch=0,digest=0;
                    correlated=w.verdict && !w.rejected && w.checkpoint<=it->second.revision &&
                        environmentPickupAuthority_->pickupPublished(w.request,w.source.object,&epoch,&digest) &&
                        epoch>=w.sourceEpoch && (epoch>w.sourceEpoch || digest==w.sourceDigest);
                }
                if (correlated) worldPickup=&w;
                if (correlated && it->second.revision>w.checkpoint) w.checkpoint=it->second.revision;
                break;
            }
            if (!correlated) { it->second.dirty=true;continue; }
        }
        const bool merchant=!isHostRole() && engine::isMerchantInventory(cHand);
        const bool needsCheckpoint=hostCommit || merchant || engine::inventoryCheckpointPending(cHand);
        if (needsCheckpoint) engine::setInventoryCheckpointPending(cHand,true);
        // Additive rows cannot discharge either a transaction or a disconnected
        // writer's checkpoint. Keep its gate and transaction context intact.
        if (needsCheckpoint && it->second.truncated) { it->second.dirty=true; continue; }
        // Neither a source loss nor a destination gain may reconcile around a
        // pending exact physical drop/pickup, including late-loaded roots.
        if (wdPendingDrop(k)) { it->second.dirty=true; continue; }
        const InvItemEntry* items = it->second.items.empty() ? 0 : &it->second.items[0];
        unsigned int n = (unsigned int)it->second.items.size();
        // An OPEN inventory panel on this container makes the reconcile unsafe: the
        // window holds raw Item* icons the engine never revalidates, so destroying a
        // stack under it faults on the RENDER thread, outside every __except we own.
        // That is the loot crash - three swallowed first-chance READs of -1 in our own
        // capture, then a fatal one inside kenshi_x64.exe. Defer the WHOLE snapshot
        // (not just its removals): a half-applied reconcile that creates now and
        // destroys later leaves a divergence no later snapshot describes. The channel
        // is RELIABLE and re-asserts, and `dirty` re-visits every tick, so closing the
        // window applies the newest snapshot immediately - which is exactly the
        // documented outcome ("close the host's GUI -> the corpse is empty on both").
        // Held open indefinitely, the host's own panel keeps showing ghosts; that is
        // the accepted compromise, and the peer stays authoritative for what is left.
        if (engine::containerGuiNeedsDefer(gw, cHand)) {
            it->second.dirty = true; // re-visit next tick
            unsigned long now = nowMs();
            unsigned long& since = guiDefer_[k];
            if (since == 0) since = now;
            // One line per container per second: this runs at main-loop cadence.
            unsigned long& said = guiDeferSaid_[k];
            if (said == 0 || now - said >= 1000) {
                said = now;
                char b[190]; _snprintf(b, sizeof(b) - 1,
                    "[inv] GUI-DEFER hand=%u,%u,%u,%u,%u items=%u heldMs=%lu (panel open)",
                    k.t, k.c, k.cs, k.i, k.s, n, (unsigned long)(now - since));
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
            continue;
        }
        if (guiDefer_.count(k) != 0) {
            unsigned long now = nowMs();
            char b[190]; _snprintf(b, sizeof(b) - 1,
                "[inv] GUI-RESUME hand=%u,%u,%u,%u,%u items=%u heldMs=%lu",
                k.t, k.c, k.cs, k.i, k.s, n, (unsigned long)(now - guiDefer_[k]));
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            guiDefer_.erase(k);
            guiDeferSaid_.erase(k);
        }
        if (hostCommit && !it->second.truncated) {
            for (std::map<u32,XferOut>::iterator orphan=xferOut_.begin();orphan!=xferOut_.end();) {
                XferOut& operation=orphan->second;
                bool actor=(!operation.srcPeer && !(operation.src<k) && !(k<operation.src)) ||
                           (!operation.dstPeer && !(operation.dst<k) && !(k<operation.dst));
                if (!operation.retired || !actor) { ++orphan; continue; }
                // The complete host actor snapshot resolves the commit ambiguity.
                // No guessed reversal: reconcile it after releasing exact reserves.
                engine::finishItemTransfer(operation.verdictToken);
                if (operation.operation!=1 && operation.operation!=2) {
                    const int outstanding=operation.answered ?
                        operation.appliedQty+operation.rollbackQty : operation.qty;
                    if (operation.srcPeer) releaseXferLatch(operation.src,operation.key,+outstanding);
                    if (operation.dstPeer) releaseXferLatch(operation.dst,operation.key,-outstanding);
                }
                xferOut_.erase(orphan++);
            }
        }
        if (engine::itemTransferPending(cHand)) {
            it->second.dirty=true; continue;
        }
        // A stale parent-only list must never clear a newly transferred bag's contents.
        // Wait for the authority snapshot as a whole; do not rewrite quantities/parent indices.
        std::map<Key,std::map<XKey,XferLatch> >::iterator lt=xferLatch_.find(k);
        if (lt!=xferLatch_.end()) {
            static InvItemEntry local[INV_SNAPSHOT_ITEMS_MAX];
            unsigned int nl=engine::captureContainerContents(gw,cHand,local,INV_SNAPSHOT_ITEMS_MAX,0,0,true);
            for (std::map<XKey,XferLatch>::iterator l=lt->second.begin();l!=lt->second.end();) {
                int want=0,have=0;
                for (unsigned int j=0;j<n;++j)
                    if (items[j].itemType==l->first.second &&
                        strcmp(items[j].stringID,l->first.first.c_str())==0) want+=items[j].quantity;
                for (unsigned int j=0;j<nl;++j)
                    if (local[j].itemType==l->first.second &&
                        strcmp(local[j].stringID,l->first.first.c_str())==0) have+=local[j].quantity;
                bool unresolved=false;
                for (std::map<u32,XferOut>::const_iterator x=xferOut_.begin();x!=xferOut_.end();++x)
                    if (x->second.key==l->first &&
                        ((!(x->second.src<k) && !(k<x->second.src)) ||
                         (!(x->second.dst<k) && !(k<x->second.dst)))) { unresolved=true; break; }
                // A timer is not a native verdict. Releasing this source latch
                // after a lost ACK could restore already-transferred stock.
                if (!unresolved && want==have) lt->second.erase(l++);
                else ++l;
            }
            if (!lt->second.empty()) { it->second.dirty=true; continue; }
            xferLatch_.erase(lt);
        }
        if (worldPickup) worldPickup->checkpointApplying=true;
        if (replicaPickup)
            for (std::map<WorldPickupReplicaId,WorldPickupReplica>::iterator r=worldPickupReplicas_.begin();
                 r!=worldPickupReplicas_.end();++r)
                if (r->first.first==it->second.wireKey && !r->second.completed && r->second.native.proven())
                    r->second.checkpointApplying=true;
        engine::applyContainerContents(gw, cHand, items, n, it->second.truncated, hostCommit);
        if (needsCheckpoint) {
            const bool ownCommit=hostCommit && ownsInventoryLocalHand(cHand);
            bool matches=false;
            if (hostCommit && it->second.environment && cHand[0]==1) {
                // ENV commits require the same strict complete native tree as the
                // original pickup proof, including host-owned actors on observers.
                static std::vector<InvItemEntry> actual;
                if (captureWorldPickupActor(cHand,actual))
                    matches=ownCommit?inventory_transaction::equivalentCheckpoint(
                        items,n,actual.empty()?0:&actual[0],(unsigned)actual.size()):
                        engine::admitInventoryCheckpoint(cHand,it->second.revision,items,n,
                            actual.empty()?0:&actual[0],(unsigned)actual.size(),false,false);
            } else {
                static InvItemEntry actual[INV_SNAPSHOT_ITEMS_MAX];u32 actualHash=0,wantedHash=0;
                bool actualTruncated=false;
                unsigned int actualCount=engine::captureContainerContents(gw,cHand,actual,
                    INV_SNAPSHOT_ITEMS_MAX,&actualHash,&actualTruncated,true);
                for (unsigned int r=0;r<n;++r) wantedHash+=invEntryHash(items[r]);
                matches=ownCommit?!actualTruncated && ((actualCount==n && actualHash==wantedHash) ||
                    inventory_transaction::equivalentCheckpoint(items,n,actual,actualCount)):
                    engine::admitInventoryCheckpoint(cHand,it->second.revision,
                        items,n,actual,actualCount,it->second.truncated,actualTruncated);
            }
            if (!matches) {
                it->second.dirty=true; continue;
            }
            engine::setInventoryCheckpointPending(cHand,false);
            if (it->second.checkpoint)
                inventoryCheckpointAcks_[invWireKeyForLocal(k)]=InventoryCheckpointAck(it->second.revision,it->second.environment);
        }
        if (replicaPickup) {
            for (std::map<WorldPickupReplicaId,WorldPickupReplica>::iterator r=worldPickupReplicas_.begin();
                 r!=worldPickupReplicas_.end();++r) {
                if (!(r->first.first==it->second.wireKey) || r->second.completed || !r->second.native.proven() ||
                    r->second.command.worldToken!=environmentActorWorldToken_ ||
                    r->second.generation!=engine::groundItemIdentityGeneration() || memcmp(r->second.actor,cHand,20) ||
                    r->second.command.actorRevision>it->second.revision) continue;
                r->second.completed=true;
                r->second.native.finishCheckpoint();
                if (r->second.ownsReservation) engine::releaseEnvironmentPickupActor(cHand);
                r->second.ownsReservation=false;
            }
        }
        if (!it->second.truncated) {
            if (hostCommit && ownsInventoryLocalHand(cHand)) {
                u32 hash=0; for (unsigned int r=0;r<n;++r) hash+=invEntryHash(items[r]);
                engine::observeInventoryRevision(cHand,hash);
            } else engine::noteInventoryRevision(cHand,it->second.revision);
        }
        if (hostCommit && it->second.environment)
            finishEnvironmentCheckpoint(it->second.wireKey,it->second.revision);
        it->second.transaction=false;
        char b[160];
        _snprintf(b, sizeof(b) - 1,
            "[inv] APPLY hand=%u,%u,%u,%u,%u items=%u",
            k.t, k.c, k.cs, k.i, k.s, n);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        if (it->second.truncated) {
            char t[160]; _snprintf(t, sizeof(t) - 1,
                "[inv] APPLY-TRUNCATED hand=%u,%u,%u,%u,%u items=%u (additive-only; no deletes)",
                k.t, k.c, k.cs, k.i, k.s, n);
            t[sizeof(t) - 1] = '\0'; coop::logLine(t);
        }
        static int dumpInvA = -1;
        if (dumpInvA < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); dumpInvA = (e && e[0] == '1') ? 1 : 0; }
        if (dumpInvA) { coop::logLine("[inv] APPLY-result:"); engine::dumpInventory(gw, cHand); }
    }
}

// Local content fingerprint for a tracked world item (change-detection ONLY, so it
// need only be stable on this client - cross-client matching uses netId + position
// tolerance). Mirrors the engine-side worldItemHash inputs (sid + type + qty + qual).
static u32 worldTrackHash(const char* sid, u32 type, u16 qty, u16 qual) {
    u32 h = 2166136261u;
    if (sid) for (const char* p = sid; *p; ++p) { h ^= (unsigned char)*p; h *= 16777619u; }
    h ^= type * 2654435761u;
    h ^= (u32)qty  * 40503u;
    h ^= (u32)qual * 2246822519u;
    return h ? h : 1u;
}

RootObject* Replicator::liveWorldProxy(GameWorld* gw,const WorldProxy& wp) const {
    RootObject* ro=engine::resolveObjectByHand(wp.hand);
    return engine::scenarioProxyIdentityMatches(wp.world,gw,wp.generation,
        engine::groundItemIdentityGeneration(),wp.hand,wp.obj,ro) ? ro : 0;
}

bool Replicator::queryScenarioItemWitness(GameWorld* gw,unsigned int channel,const char* sid,
                                         unsigned int type,const unsigned int sourceHand[5],
                                         engine::ScenarioItemWitness* result) const {
    if (!gw || !sid || !result) return false;
    memset(result,0,sizeof(*result));
    engine::ScenarioItemWitness candidate;
    engine::ScenarioItemWitness* out=&candidate;
    memset(out,0,sizeof(*out));
    unsigned int matches=0;
    if (channel==1 && sourceHand && (sourceHand[3] || sourceHand[4])) {
        std::map<Key,WorldTrack>::const_iterator it=worldTrack_.find(keyForInvLocalHand(sourceHand));
        if (it==worldTrack_.end() || it->second.baseline || !it->second.netId ||
            it->second.itemType!=type || strcmp(it->second.stringID,sid)!=0) return false;
        out->ownerId=localId_; out->eventId=it->second.netId;
        memcpy(out->itemHand,sourceHand,sizeof(out->itemHand));
        matches=1;
    } else if (channel==1) {
        for (std::map<std::pair<u32,u32>,WorldProxy>::const_iterator it=worldProxies_.begin();
             it!=worldProxies_.end();++it) {
            RootObject* live=liveWorldProxy(gw,it->second);
            InvItemEntry row; unsigned int actual[5];
            if (!live || !engine::readPhysicalItemMetadata(reinterpret_cast<Item*>(live),&row,actual) ||
                !engine::physicalItemIsOnGround(reinterpret_cast<Item*>(live))) return false;
            if (row.itemType!=type || strcmp(row.stringID,sid)!=0) continue;
            if (++matches>1) return false;
            out->ownerId=it->first.first; out->eventId=it->first.second;
            memcpy(out->itemHand,actual,sizeof(actual));
        }
    } else if (channel==2) {
        std::map<std::string,std::deque<GroundWeapon> >::const_iterator tracks=groundedWeapons_.find(sid);
        if (tracks==groundedWeapons_.end()) return false;
        unsigned int transitioned[5];
        const unsigned int* nativeSource=sourceHand;
        if (sourceHand && (sourceHand[3] || sourceHand[4]) &&
            engine::readScenarioItemAfter(gw,sourceHand,transitioned)) nativeSource=transitioned;
        for (std::deque<GroundWeapon>::const_iterator it=tracks->second.begin();it!=tracks->second.end();++it) {
            if (nativeSource && (nativeSource[3] || nativeSource[4]) &&
                memcmp(nativeSource,it->hand,sizeof(it->hand))!=0) continue;
            if (++matches>1) return false;
            out->ownerId=it->dropOwnerId; out->eventId=it->dropId;
            memcpy(out->itemHand,it->hand,sizeof(it->hand));
            memcpy(out->sourceHand,it->sourceHand,sizeof(it->sourceHand));
        }
    }
    unsigned int root[5],actual[5]; bool inBag=false; void* physical=0; InvItemEntry row;
    if (matches!=1 || !out->eventId ||
        !engine::readPhysicalItemLocation(out->itemHand,root,&inBag,&physical) || inBag ||
        !engine::readPhysicalItemMetadata(reinterpret_cast<Item*>(physical),&row,actual) ||
        memcmp(actual,out->itemHand,sizeof(actual))!=0 || row.quantity!=1 ||
        row.itemType!=type || strcmp(row.stringID,sid)!=0) return false;
    out->claimOwner=localId_;
    *result=*out;
    return true;
}

bool Replicator::publishPendingGearDrop(GameWorld*, NetLink& net, const Key& key,
                                        WorldDropPacket& p) {
    unsigned int hand[5]={key.t,key.c,key.cs,key.i,key.s};
    unsigned int root[5]; bool inBag=false; void* physical=0;
    engine::readPhysicalItemLocation(hand,root,&inBag,&physical);
    if (p.sourceEquipped==255) {
        // The positive historical drop remains valid after an immediate pickup.
        // Metadata recovery must not require that the item is STILL on the floor.
        InvItemEntry item; unsigned int observed[5];
        if (!physical || !engine::readPhysicalItemMetadata(
                reinterpret_cast<Item*>(physical),&item,observed) ||
            memcmp(hand,observed,sizeof(hand))!=0 ||
            item.itemType!=p.itemType || strcmp(item.stringID,p.stringID)!=0) return false;
        p.quality=item.quality; p.level=item.level;
        strncpy(p.manufacturer,item.manufacturer,sizeof(p.manufacturer)-1);
        strncpy(p.material,item.material,sizeof(p.material)-1);
        // A later read cannot recreate the historical equipped slot.
        p.sourceEquipped=0; p.sourceSlot=0; p.sourceSection=0;
    }
    net.queueWorldDrop(p);
    trackGroundGear(std::string(p.stringID),p.ownerId,p.dropId,physical);
    GroundWeapon& tracked=groundedWeapons_[std::string(p.stringID)].back();
    memcpy(tracked.hand,hand,sizeof(tracked.hand));
    unsigned int wireOwner[5]={p.oType,p.oContainer,p.oContainerSerial,p.oIndex,p.oSerial};
    memcpy(tracked.sourceHand,wireOwner,sizeof(wireOwner));
    DropReceipt& receipt=authoredDrops_[std::make_pair(p.ownerId,p.dropId)];
    receipt.sid=p.stringID; receipt.type=p.itemType;
    memcpy(receipt.hand,hand,sizeof(hand));
    memcpy(receipt.sourceHand,wireOwner,sizeof(wireOwner));
    char b[512]; _snprintf(b,sizeof(b)-1,
        "[wd] DROP id=%u sid='%s' owner=%u,%u,%u,%u,%u pos=%.2f,%.2f,%.2f tracked=%u "
        "level=%u equipped=%u slot=%u section=%u native=1 dropOwner=%u type=%u itemhand=%u,%u,%u,%u,%u",
        p.dropId,p.stringID,p.oType,p.oContainer,p.oContainerSerial,p.oIndex,p.oSerial,
        p.x,p.y,p.z,(unsigned)groundedWeapons_[std::string(p.stringID)].size(),
        (unsigned)p.level,(unsigned)p.sourceEquipped,(unsigned)p.sourceSlot,
        (unsigned)p.sourceSection,p.ownerId,p.itemType,hand[0],hand[1],hand[2],hand[3],hand[4]);
    b[sizeof(b)-1]='\0'; coop::logLine(b);
    return true;
}

bool Replicator::publishNativeGearPickup(GameWorld* gw, NetLink& net, u32 localId,
                                         const engine::ItemDropEdge& edge) {
    int ownerClass=ownerClassForHand(edge.ownerHand);
    if (ownerClass==2 || (ownerClass==0 &&
        (!edge.positionValid || !weAuthor(gw,localId,edge.x,edge.z)))) return false;
    Key physical=keyForInvLocalHand(edge.beforeItemHand);
    std::map<Key,WorldDropPacket>::iterator pending=pendingNpcDrops_.find(physical);
    if (pending!=pendingNpcDrops_.end()) {
        // The pickup captured the exact pre-pickup floor object, not a same-SID
        // substitute. Its metadata can complete that object's pending DROP.
        WorldDropPacket& p=pending->second;
        if (p.sourceEquipped==255 && edge.metadataValid &&
            p.itemType==edge.item.itemType && strcmp(p.stringID,edge.item.stringID)==0) {
            p.quality=edge.item.quality; p.level=edge.item.level;
            strncpy(p.manufacturer,edge.item.manufacturer,sizeof(p.manufacturer)-1);
            strncpy(p.material,edge.item.material,sizeof(p.material)-1);
            p.sourceEquipped=0; p.sourceSlot=0; p.sourceSection=0;
        }
        if (!publishPendingGearDrop(gw,net,physical,p)) return false;
        pendingNpcDrops_.erase(pending);
    }
    std::map<std::string,std::deque<GroundWeapon> >::iterator sit=
        groundedWeapons_.find(std::string(edge.item.stringID));
    if (sit==groundedWeapons_.end()) return false;
    for (std::deque<GroundWeapon>::iterator g=sit->second.begin();g!=sit->second.end();++g) {
        if (memcmp(g->hand,edge.beforeItemHand,sizeof(g->hand))!=0) continue;
        Key owner=invWireKeyForLocal(keyForInvLocalHand(edge.ownerHand));
        WorldPickupPacket p; memset(&p,0,sizeof(p));
        p.type=PKT_WORLD_PICKUP; p.ownerId=localId; p.pickupId=nextPickupId_++;
        p.oType=owner.t; p.oContainer=owner.c; p.oContainerSerial=owner.cs;
        p.oIndex=owner.i; p.oSerial=owner.s;
        strncpy(p.stringID,edge.item.stringID,sizeof(p.stringID)-1);
        p.itemType=edge.item.itemType; p.quality=edge.item.quality;
        p.refDropOwnerId=g->dropOwnerId; p.refDropId=g->dropId;
        net.queueWorldPickup(p);
        authoredDrops_.erase(std::make_pair(g->dropOwnerId,g->dropId));
        sit->second.erase(g); // the fallback pointer census cannot publish it twice
        char b[512]; _snprintf(b,sizeof(b)-1,
            "[wd] PICKUP id=%u sid='%s' owner=%u,%u,%u,%u,%u ref=%u/%u native=1 pickupOwner=%u type=%u "
            "beforeItemhand=%u,%u,%u,%u,%u afterItemhand=%u,%u,%u,%u,%u",
            p.pickupId,p.stringID,p.oType,p.oContainer,p.oContainerSerial,p.oIndex,p.oSerial,
            p.refDropOwnerId,p.refDropId,p.ownerId,p.itemType,
            edge.beforeItemHand[0],edge.beforeItemHand[1],edge.beforeItemHand[2],edge.beforeItemHand[3],edge.beforeItemHand[4],
            edge.itemHand[0],edge.itemHand[1],edge.itemHand[2],edge.itemHand[3],edge.itemHand[4]);
        b[sizeof(b)-1]='\0'; coop::logLine(b);
        return true;
    }
    return false;
}

void Replicator::publishWorldItems(GameWorld* gw, NetLink& net, u32 ownerId) {
    // Owner-authoritative world stream, BOTH directions since the W1 bidir fix (each
    // client streams the free ground items IT authors). DISCOVERY has two sources now:
    //   (1) the query-free drop hook (engine::drainItemDrops) - a drop captured at
    //       Inventory::dropItem, so a TOWN drop is found even when the spatial query
    //       misses it (the core town-reliability fix); and
    //   (2) the spatial scan (captureWorldItems) - save-native discovery only.
    //       Loading a block is not an item birth; only a captured drop may author it.
    // Both key a track by the item's LOCAL engine hand, so a drop found by BOTH sources
    // converges on ONE track (one netId) - no duplicate proxy. CULLING is now HANDLE-
    // based (engine::groundItemLiveness): a track is removed only when its real item is
    // gone or picked up, NOT when a single scan misses it - killing the town flicker.
    const float         RADIUS       = 60.0f; // interest scope for ground items (v1)
    const float         POS_EPS      = 0.5f;  // re-stream a moved item past this gap
    const unsigned long WI_RESEND_MS = 5000;  // periodic safety resend (loss / late join)
    static int dumpWi = -1;
    if (dumpWi < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); dumpWi = (e && e[0] == '1') ? 1 : 0; }
    unsigned long now = nowMs();

    // ECHO GUARD: a proxy we spawned for a PEER's streamed item is a real local
    // RootObject and enumerates like any other ground item - re-publishing it would
    // bounce the item back to its author as a duplicate. Filter every discovery row
    // that resolves to an object in our proxy set.
    // Only LIVE proxies belong in the filter: a dead one's address can be reused by
    // a genuinely new ground item, and a stale entry would then silence that item
    // as an echo of itself and it would never stream.
    std::set<RootObject*> proxyObjs;
    for (std::map<std::pair<u32, u32>, WorldProxy>::iterator pi = worldProxies_.begin();
         pi != worldProxies_.end(); ++pi) {
        RootObject* live = liveWorldProxy(gw,pi->second);
        if (live) proxyObjs.insert(live);
    }

    // Save-native items can first become visible on ANY scan after a zone loads.
    // Seed them without streaming. Drop-hook edges below explicitly promote a
    // real session drop, including one already visible on this first scan.
    if (!worldSeeded_) {
        worldSeeded_ = true;
        engine::WorldItemRaw raw[WORLD_ITEMS_MAX];
        unsigned int n = engine::captureWorldItems(gw, raw, WORLD_ITEMS_MAX, RADIUS);
        unsigned int seeded = 0;
        for (unsigned int i = 0; i < n; ++i) {
            if (isGearType(raw[i].itemType)) continue;
            if (!proxyObjs.empty() &&
                proxyObjs.count(engine::resolveObjectByHand(raw[i].hand)) != 0)
                continue; // already our proxy (defensive; unlikely at first scan)
            Key k; k.t = raw[i].hand[0]; k.c = raw[i].hand[1]; k.cs = raw[i].hand[2];
            k.i = raw[i].hand[3]; k.s = raw[i].hand[4];
            if (worldTrack_.find(k) != worldTrack_.end()) continue;
            WorldTrack t; memset(&t, 0, sizeof(t));
            t.netId = nextWorldNetId_++; t.hash = 0; t.lastSendMs = 0;
            t.x = raw[i].x; t.y = raw[i].y; t.z = raw[i].z; t.seen = true;
            t.baseline = true; // never emit
            strncpy(t.stringID, raw[i].stringID, sizeof(t.stringID) - 1);
            t.stringID[sizeof(t.stringID) - 1] = '\0';
            t.itemType = raw[i].itemType; t.quantity = raw[i].quantity; t.quality = raw[i].quality;
            worldTrack_[k] = t;
            ++seeded;
        }
        char b[96]; _snprintf(b, sizeof(b) - 1,
            "[wi] BASELINE seeded=%u (save-native, never-stream)", seeded);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    // Gear (itemType WEAPON/ARMOUR) rides the W2 conservation drop/pickup channel
    // (the real shared-save object is relocated bag<->ground on each client), so the
    // W1 template-proxy stream skips it in BOTH discovery sources below.

    // ---- Discovery 1: query-free drop-hook edges (town reliable) -----------
    {
        engine::ItemDropEdge de[64];
        unsigned int nde = engine::drainItemDrops(de, 64);
        for (unsigned int i = 0; i < nde; ++i) {
            int nativeOwnerClass=ownerClassForHand(de[i].ownerHand);
            if (!de[i].positionValid && (de[i].kind==1 || nativeOwnerClass==0)) {
                engine::returnItemDrops(de+i,nde-i);
                break; // retain the exact history; never authorize at the zero origin
            }
            if (isGearType(de[i].kind==2 ? de[i].item.itemType : de[i].itemType)) {
                int ownerClass=ownerClassForHand(de[i].ownerHand);
                if (ownerClass==2 || (ownerClass==0 &&
                    !weAuthor(gw,ownerId,de[i].x,de[i].z))) continue;
                if (de[i].kind==2) {
                    bool blocked=pendingNpcDrops_.count(keyForInvLocalHand(de[i].beforeItemHand))!=0;
                    if (!publishNativeGearPickup(gw,net,ownerId,de[i])) {
                        if (blocked) {
                            engine::returnItemDrops(de+i,nde-i);
                            break; // do not discard/shortcut the remaining positive history
                        }
                        coop::logLine("[wd] PICKUP-UNTRACKED-NATIVE (no exact captured floor identity)");
                    }
                    continue;
                }
                if (de[i].kind!=1) continue;
                Key item=keyForInvLocalHand(de[i].itemHand);
                if (pendingNpcDrops_.count(item)) {
                    coop::logLine("[wd] DROP-BLOCKED-NATIVE (earlier exact physical drop still pending)");
                    engine::returnItemDrops(de+i,nde-i);
                    break;
                }
                Key owner=invWireKeyForLocal(keyForInvLocalHand(de[i].ownerHand));
                WorldDropPacket p; memset(&p,0,sizeof(p));
                p.type=PKT_WORLD_DROP; p.ownerId=ownerId; p.dropId=nextDropId_++;
                p.oType=owner.t; p.oContainer=owner.c; p.oContainerSerial=owner.cs;
                p.oIndex=owner.i; p.oSerial=owner.s;
                strncpy(p.stringID,de[i].stringID,sizeof(p.stringID)-1);
                p.itemType=de[i].itemType; p.quality=de[i].quality;
                p.x=de[i].x; p.y=de[i].y; p.z=de[i].z;
                p.sourceEquipped=255; // local pending marker; never transmitted
                if (de[i].metadataValid) {
                    const InvItemEntry& metadata=de[i].item;
                    p.quality=metadata.quality; p.level=metadata.level;
                    p.sourceEquipped=metadata.equipped; p.sourceSlot=metadata.slot;
                    p.sourceSection=metadata.section;
                    strncpy(p.manufacturer,metadata.manufacturer,sizeof(p.manufacturer)-1);
                    strncpy(p.material,metadata.material,sizeof(p.material)-1);
                }
                if (!de[i].itemHand[3] && !de[i].itemHand[4]) {
                    coop::logLine("[wd] DROP-INVALID-NATIVE-HAND (inventory held; positive source identity missing)");
                    p.sourceEquipped=255;
                }
                if (!publishPendingGearDrop(gw,net,item,p)) {
                    pendingNpcDrops_.insert(std::make_pair(item,p));
                    char b[200]; _snprintf(b,sizeof(b)-1,
                        "[wd] DROP-PENDING id=%u sid='%s' owner=%u,%u,%u,%u,%u (captured metadata unreadable; bag held)",
                        p.dropId,p.stringID,p.oType,p.oContainer,p.oContainerSerial,p.oIndex,p.oSerial);
                    b[sizeof(b)-1]='\0'; coop::logLine(b);
                }
                continue;
            }
            if (de[i].kind==2) {
                // Re-key only the exact mint named by the native before/after pickup edge.
                for (std::map<std::pair<u32,u32>,WorldProxy>::iterator pi=worldProxies_.begin();
                     pi!=worldProxies_.end();++pi) {
                    WorldProxy& proxy=pi->second;
                    if (proxy.world!=gw || proxy.generation!=engine::groundItemIdentityGeneration() ||
                        memcmp(proxy.hand,de[i].beforeItemHand,sizeof(proxy.hand))!=0 ||
                        proxy.obj!=de[i].physicalItem) continue;
                    unsigned int root[5],actual[5]; bool inBag=false; void* physical=0; InvItemEntry row;
                    if (engine::readPhysicalItemLocation(de[i].itemHand,root,&inBag,&physical) && inBag &&
                        physical==proxy.obj && memcmp(root,de[i].ownerHand,sizeof(root))==0 &&
                        engine::readPhysicalItemMetadata(reinterpret_cast<Item*>(physical),&row,actual) &&
                        memcmp(actual,de[i].itemHand,sizeof(actual))==0)
                        memcpy(proxy.hand,actual,sizeof(actual));
                }
                continue;
            }
            if (de[i].kind!=1) continue;
            if (de[i].itemHand[3] == 0 && de[i].itemHand[4] == 0) {
                // Unresolved hand: this drop cannot be keyed, so the reliable discovery path
                // gives up on it and only the (town-unreliable) spatial scan can still find
                // it. That is the one way a non-gear drop silently never reaches the peer, so
                // say so unconditionally - it is rare, and guessing at it from a silent log is
                // what made "dropped here, absent there" impossible to pin down.
                char b[200]; _snprintf(b, sizeof(b) - 1,
                    "[wi] DROP-CAP-SKIP sid='%s' qty=%u pos=%.2f,%.2f,%.2f (unresolved item "
                    "hand; spatial scan is the only remaining chance)",
                    de[i].stringID, de[i].quantity, de[i].x, de[i].y, de[i].z);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                continue;
            }
            // Only the owner authors a squad drop; NPCs use cell authority.
            int ownerClass = ownerClassForHand(de[i].ownerHand);
            if (ownerClass == 2 ||
                (ownerClass == 0 && !weAuthor(gw,ownerId,de[i].x,de[i].z))) continue;
            Key k; k.t = de[i].itemHand[0]; k.c = de[i].itemHand[1]; k.cs = de[i].itemHand[2];
            k.i = de[i].itemHand[3]; k.s = de[i].itemHand[4];
            std::map<Key, WorldTrack>::iterator prior = worldTrack_.find(k);
            if (prior != worldTrack_.end() && !prior->second.baseline) continue;
            WorldTrack t; memset(&t, 0, sizeof(t));
            t.netId = nextWorldNetId_++; t.hash = 0; t.lastSendMs = 0;
            t.x = de[i].x; t.y = de[i].y; t.z = de[i].z; t.seen = true;
            strncpy(t.stringID, de[i].stringID, sizeof(t.stringID) - 1);
            t.stringID[sizeof(t.stringID) - 1] = '\0';
            t.itemType = de[i].itemType; t.quantity = de[i].quantity; t.quality = de[i].quality;
            worldTrack_[k] = t;
            if (dumpWi) { char b[384]; _snprintf(b, sizeof(b) - 1,
                "[wi] DROP-CAP netId=%u sid='%s' qty=%u pos=%.2f,%.2f,%.2f (query-free) author=%u type=%u itemhand=%u,%u,%u,%u,%u",
                t.netId,t.stringID,t.quantity,t.x,t.y,t.z,ownerId,t.itemType,k.t,k.c,k.cs,k.i,k.s);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
        }
    }
    // Retry unreadable descriptors fairly, retaining the positive source intent.
    // Ready native drops were already published in queue order above.
    unsigned int npcAttempts=(unsigned int)pendingNpcDrops_.size();
    if (npcAttempts>64) npcAttempts=64;
    for (unsigned int n=0;n<npcAttempts && !pendingNpcDrops_.empty();++n) {
        std::map<Key,WorldDropPacket>::iterator it=pendingNpcDrops_.upper_bound(pendingNpcDropCursor_);
        if (it==pendingNpcDrops_.end()) it=pendingNpcDrops_.begin();
        pendingNpcDropCursor_=it->first;
        if (publishPendingGearDrop(gw,net,it->first,it->second)) pendingNpcDrops_.erase(it);
    }

    // ---- Discovery 2: the spatial scan (best-effort) -----------------------
    {
        engine::WorldItemRaw raw[WORLD_ITEMS_MAX];
        unsigned int n = engine::captureWorldItems(gw, raw, WORLD_ITEMS_MAX, RADIUS);
        for (unsigned int i = 0; i < n; ++i) {
            if (isGearType(raw[i].itemType)) continue;
            if (!proxyObjs.empty() &&
                proxyObjs.count(engine::resolveObjectByHand(raw[i].hand)) != 0)
                continue; // peer-authored proxy - not ours to publish
            Key k; k.t = raw[i].hand[0]; k.c = raw[i].hand[1]; k.cs = raw[i].hand[2];
            k.i = raw[i].hand[3]; k.s = raw[i].hand[4];
            std::map<Key, WorldTrack>::iterator tit = worldTrack_.find(k);
            if (tit == worldTrack_.end()) {
                WorldTrack t; memset(&t, 0, sizeof(t));
                t.netId = nextWorldNetId_++; t.hash = 0; t.lastSendMs = 0;
                t.x = raw[i].x; t.y = raw[i].y; t.z = raw[i].z; t.seen = true;
                t.baseline = true; // a late streamed-in native, not a proven session drop
                strncpy(t.stringID, raw[i].stringID, sizeof(t.stringID) - 1);
                t.stringID[sizeof(t.stringID) - 1] = '\0';
                t.itemType = raw[i].itemType; t.quantity = raw[i].quantity; t.quality = raw[i].quality;
                worldTrack_[k] = t;
            } else {
                // Refresh the description (a re-stack can change qty/quality).
                WorldTrack& tr = tit->second;
                strncpy(tr.stringID, raw[i].stringID, sizeof(tr.stringID) - 1);
                tr.stringID[sizeof(tr.stringID) - 1] = '\0';
                tr.itemType = raw[i].itemType; tr.quantity = raw[i].quantity; tr.quality = raw[i].quality;
            }
        }
    }

    // ---- Stream new/changed + HANDLE-based cull over every track -----------
    WorldItemEntry send[WORLD_ITEMS_MAX]; unsigned int ns = 0;
    u32 removed[256]; unsigned int nr = 0;
    unsigned int deferred = 0;
    // TEST-ONLY: shrink the per-tick batch (KENSHICOOP_WI_BATCH_MAX) so a scenario can overflow
    // it with a handful of drops. Filling the real 16-entry batch needs a crowd of simultaneous
    // ground items, which is precisely the situation a deterministic test cannot arrange.
    static int batchCap = -1;
    if (batchCap < 0) {
        const char* e = getenv("KENSHICOOP_WI_BATCH_MAX");
        int v = e ? atoi(e) : 0;
        batchCap = (v > 0 && v < (int)WORLD_ITEMS_MAX) ? v : (int)WORLD_ITEMS_MAX;
    }
    const unsigned int cap = (unsigned int)batchCap;
    for (std::map<Key, WorldTrack>::iterator it = worldTrack_.begin(); it != worldTrack_.end(); ) {
        WorldTrack& tr = it->second;
        unsigned int ihand[5] = { it->first.t, it->first.c, it->first.cs, it->first.i, it->first.s };
        float pos[3] = { tr.x, tr.y, tr.z };
        // Query-free liveness: is the real item still on the ground (not gone/picked-up)?
        if (!engine::groundItemLiveness(ihand, pos)) {
            // Baseline (save-native) tracks were never streamed, so the peer has
            // no proxy to remove - just drop our track. Streamed tracks emit a
            // remove so the peer despawns its proxy.
            if (!tr.baseline) { if (nr < 256) removed[nr++] = tr.netId; }
            if (dumpWi) { char b[112]; _snprintf(b, sizeof(b) - 1,
                "[wi] CULL netId=%u (gone/picked-up) baseline=%d", tr.netId, tr.baseline ? 1 : 0);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
            worldTrack_.erase(it++);
            continue;
        }
        // Baseline save-natives never stream (both clients hold them identically).
        if (tr.baseline) { tr.x = pos[0]; tr.y = pos[1]; tr.z = pos[2]; ++it; continue; }
        bool sent = (tr.lastSendMs != 0);
        float dx = pos[0] - tr.x, dy = pos[1] - tr.y, dz = pos[2] - tr.z;
        bool moved = (dx*dx + dy*dy + dz*dz) > (POS_EPS * POS_EPS);
        u32 h = worldTrackHash(tr.stringID, tr.itemType, tr.quantity, tr.quality);
        bool changed = !sent || (tr.hash != h) || moved;
        bool periodic = sent && !changed && (now - tr.lastSendMs >= WI_RESEND_MS);
        // One datagram holds WORLD_ITEMS_MAX entries. Anything that does not fit must keep its
        // "unsent" bookkeeping so the NEXT tick sends it: marking the track sent regardless -
        // stamping tr.hash/lastSendMs and the position outside this test - made the batch's
        // overflow permanently invisible until the 5 s safety resend happened to pick it up,
        // which is a drop the other side simply does not see. Drop a squad's bags out at once
        // and the tail of the burst is exactly what goes missing.
        if (changed || periodic) {
            if (ns < cap) {
                WorldItemEntry& e = send[ns++];
                e.netId = tr.netId;
                strncpy(e.stringID, tr.stringID, sizeof(e.stringID) - 1);
                e.stringID[sizeof(e.stringID) - 1] = '\0';
                e.itemType = tr.itemType;
                e.quantity = tr.quantity;
                e.quality  = tr.quality;
                e.x = pos[0]; e.y = pos[1]; e.z = pos[2];
                e.state = 0;
                tr.hash = h; tr.lastSendMs = now;
                tr.x = pos[0]; tr.y = pos[1]; tr.z = pos[2];
                if (changed && dumpWi) {
                    char b[384]; _snprintf(b, sizeof(b) - 1,
                        "[wi] SEND netId=%u sid='%s' qty=%u pos=%.2f,%.2f,%.2f hash=%u owner=%u type=%u hand=%u,%u,%u,%u,%u",
                        tr.netId,tr.stringID,tr.quantity,pos[0],pos[1],pos[2],h,ownerId,tr.itemType,
                        ihand[0],ihand[1],ihand[2],ihand[3],ihand[4]);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                }
            } else {
                ++deferred; // retried next tick, still flagged changed
            }
        } else {
            tr.x = pos[0]; tr.y = pos[1]; tr.z = pos[2];
        }
        ++it;
    }
    if (deferred > 0) {
        // Unconditional, and at most one line per tick: a deferred item is one the peer cannot
        // see yet, which is the hardest W1 symptom to tell apart from a drop that was never
        // detected at all.
        char b[140]; _snprintf(b, sizeof(b) - 1,
            "[wi] SEND-DEFER n=%u (batch full at %u; retried next tick)", deferred, cap);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    if (ns > 0) net.queueWorldItems(ownerId, send, ns);
    if (nr > 0) net.queueWorldRemove(ownerId, removed, nr);

    // ---- CLAIM half (protocol 47): a proxy WE hold just went into a local bag ----
    // W1 mirrors a drop but never mirrored the PICKUP: the author's cull tests the liveness
    // of its OWN real item, which is still on its ground, so it never fired. Report each
    // consumed proxy to its author so it destroys the real copy. Only a proxy that still
    // reads AND is now inside an inventory counts - a merely destroyed proxy is dropped
    // silently, because claiming on it would delete the author's item for no reason.
    // Claims are grouped per author (netIds live in the AUTHOR's id space).
    {
        std::map<u32, std::vector<u32> > claims;
        for (std::map<std::pair<u32, u32>, WorldProxy>::iterator pi = worldProxies_.begin();
             pi != worldProxies_.end(); ) {
            if (!pi->second.hand[3] && !pi->second.hand[4]) { ++pi; continue; } // unresolved mint, not proven dead
            bool pickedUp = false;
            // A proxy the engine has already destroyed reads as "not picked up", so
            // it falls through to the erase below and claims nothing. That is the
            // right way round: a zone unload must not be mistaken for a pickup, or
            // we would tell the author to destroy an item nobody took.
            RootObject* live = liveWorldProxy(gw,pi->second);
            if (live && engine::groundObjectLiveness(live, 0, &pickedUp)) { ++pi; continue; }
            if (pickedUp) {
                InvItemEntry row; unsigned int actual[5];
                bool metadata=engine::readPhysicalItemMetadata(reinterpret_cast<Item*>(live),&row,actual);
                unsigned int recipient[5]; bool inBag=false; void* physical=0;
                if (!metadata || !engine::readPhysicalItemLocation(actual,recipient,&inBag,&physical) ||
                    !inBag || physical!=live) { ++pi; continue; }
                int recipientClass=ownerClassForHand(recipient);
                if (recipientClass==2 || (recipientClass==0 &&
                    !weAuthor(gw,ownerId,pi->second.x,pi->second.z))) { ++pi; continue; }
                claims[pi->first.first].push_back(pi->first.second);
                char b[512]; _snprintf(b,sizeof(b)-1,
                    "[wi] CLAIM author=%u netId=%u (proxy consumed locally) claimOwner=%u type=%u itemhand=%u,%u,%u,%u,%u "
                    "complete=%d afterItemhand=%u,%u,%u,%u,%u recipient=%u,%u,%u,%u,%u",
                    pi->first.first,pi->first.second,ownerId,metadata ? row.itemType : 0,
                    pi->second.sourceHand[0],pi->second.sourceHand[1],pi->second.sourceHand[2],
                    pi->second.sourceHand[3],pi->second.sourceHand[4],metadata ? 1 : 0,
                    pi->second.hand[0],pi->second.hand[1],pi->second.hand[2],pi->second.hand[3],pi->second.hand[4],
                    recipient[0],recipient[1],recipient[2],recipient[3],recipient[4]);
                b[sizeof(b)-1]='\0'; coop::logLine(b);
            } else if (dumpWi) { char b[160]; _snprintf(b, sizeof(b) - 1,
                "[wi] PROXY-GONE author=%u netId=%u (destroyed, not claimed)",
                pi->first.first, pi->first.second);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
            // Either way the proxy is no longer ours to track. A later cull for this
            // netId simply finds nothing and is ignored.
            worldProxies_.erase(pi++);
        }
        for (std::map<u32, std::vector<u32> >::iterator ci = claims.begin();
             ci != claims.end(); ++ci)
            net.queueWorldClaim(ownerId, ci->first, &ci->second[0],
                                (unsigned int)ci->second.size());
    }
}

void Replicator::applyWorldItems(GameWorld* gw, Inbound& in) {
    std::deque<InboundWorldItems>  items;
    std::deque<InboundWorldRemove> rems;
    in.drainWorldItems(items);
    in.drainWorldRemove(rems);
    if (items.empty() && rems.empty()) return;
    static int dumpWi = -1;
    if (dumpWi < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); dumpWi = (e && e[0] == '1') ? 1 : 0; }
    const float POS_EPS = 0.5f;

    // Snapshots: spawn a proxy for a new (owner, netId), move it if it changed.
    // netId spaces are per-sender (W1 bidir), so the owner scopes every key.
    for (std::deque<InboundWorldItems>::iterator b = items.begin(); b != items.end(); ++b) {
        for (std::vector<WorldItemEntry>::iterator e = b->items.begin(); e != b->items.end(); ++e) {
            std::pair<u32, u32> pk(b->ownerId, e->netId);
            std::map<std::pair<u32, u32>, WorldProxy>::iterator pit = worldProxies_.find(pk);
            if (pit == worldProxies_.end()) {
                WorldProxy wp;
                RootObject* obj = engine::spawnWorldItemProxy(gw, e->stringID, e->itemType,
                                                              (int)e->quantity, e->x, e->y, e->z,
                                                              wp.hand);
                if (obj) {
                    wp.obj=obj; wp.world=gw; wp.x=e->x; wp.y=e->y; wp.z=e->z; wp.hash=0;
                    wp.generation=engine::groundItemIdentityGeneration();
                    memcpy(wp.sourceHand,wp.hand,sizeof(wp.hand));
                    worldProxies_[pk] = wp;
                }
                // Unregistered mints are retained as unresolved, never used as owned pointers.
                char b2[384]; _snprintf(b2,sizeof(b2)-1,
                    "[wi] SPAWN owner=%u netId=%u ok=%d sid='%s' pos=%.2f,%.2f,%.2f hand=%u,%u,%u,%u,%u type=%u qty=%u",
                    b->ownerId,e->netId,obj ? 1 : 0,e->stringID,e->x,e->y,e->z,
                    wp.hand[0],wp.hand[1],wp.hand[2],wp.hand[3],wp.hand[4],e->itemType,e->quantity);
                b2[sizeof(b2) - 1] = '\0';
                if (dumpWi || !obj || (obj && !wp.hand[3] && !wp.hand[4])) coop::logLine(b2);
            } else {
                WorldProxy& wp = pit->second;
                float dx = e->x - wp.x, dy = e->y - wp.y, dz = e->z - wp.z;
                if ((dx*dx + dy*dy + dz*dz) > (POS_EPS * POS_EPS)) {
                    // setPositionRotation is VIRTUAL: on a freed object this reads a
                    // dangling vtable, which is the worst-behaved use of a stale
                    // proxy we have - and the most frequent, since every snapshot
                    // that nudges an item comes through here.
                    RootObject* live = liveWorldProxy(gw,wp);
                    if (live) engine::updateWorldItemProxy(live, e->x, e->y, e->z);
                    wp.x = e->x; wp.y = e->y; wp.z = e->z;
                    if (dumpWi) { char b2[176]; _snprintf(b2, sizeof(b2) - 1,
                        "[wi] MOVE netId=%u pos=%.2f,%.2f,%.2f live=%d",
                        e->netId, e->x, e->y, e->z, live ? 1 : 0);
                        b2[sizeof(b2) - 1] = '\0'; coop::logLine(b2); }
                }
            }
        }
    }
    // TEST-ONLY fault injection (KENSHICOOP_WI_TEST_STALE): free the proxy through the
    // engine immediately before culling it, so the cull runs against an object the
    // engine has ALREADY destroyed. That is the state a zone teardown leaves behind when
    // players travel out of a block, but the window is one frame wide - the publish
    // sweep re-resolves every proxy each tick and drops the dead ones - so a scenario
    // cannot schedule itself into it. Injecting here makes it certain: without the hand
    // check the cull below is a second GameWorld::destroy on freed memory, which Kenshi
    // reports as "alredy has destroy reason coop-worlditem-cull" (world_item_stale).
    static int testStale = -1;
    if (testStale < 0) {
        const char* e = getenv("KENSHICOOP_WI_TEST_STALE");
        testStale = (e && e[0] == '1') ? 1 : 0;
    }

    // Culls: destroy the proxy and drop the mapping (scoped to the authoring owner).
    for (std::deque<InboundWorldRemove>::iterator b = rems.begin(); b != rems.end(); ++b) {
        for (std::vector<u32>::iterator id = b->netIds.begin(); id != b->netIds.end(); ++id) {
            std::map<std::pair<u32, u32>, WorldProxy>::iterator pit =
                worldProxies_.find(std::make_pair(b->ownerId, *id));
            if (pit == worldProxies_.end()) continue;
            RootObject* staleTestLive=liveWorldProxy(gw,pit->second);
            if (testStale && staleTestLive) {
                engine::removeWorldItemProxy(gw,staleTestLive);
                char tb[144]; _snprintf(tb, sizeof(tb) - 1,
                    "[wi] TEST-STALE owner=%u netId=%u (proxy freed under the cull)",
                    b->ownerId, *id);
                tb[sizeof(tb) - 1] = '\0'; coop::logLine(tb);
            }
            // Already gone (its block unloaded before the cull arrived): drop the
            // mapping and leave the engine alone. Destroying it a second time is a
            // double-destroy on freed memory, which the engine notices - it logs
            // "alredy has destroy reason" - and does not survive reliably.
            RootObject* live = liveWorldProxy(gw,pit->second);
            if (live) engine::removeWorldItemProxy(gw, live);
            worldProxies_.erase(pit);
            if (dumpWi) { char b2[144]; _snprintf(b2, sizeof(b2) - 1,
                "[wi] CULL owner=%u netId=%u live=%d", b->ownerId, *id, live ? 1 : 0);
                b2[sizeof(b2) - 1] = '\0'; coop::logLine(b2); }
        }
    }
}

void Replicator::applyWorldClaims(GameWorld* gw, Inbound& in, u32 localId) {
    std::deque<InboundWorldClaim> got;
    in.drainWorldClaim(got);
    if (got.empty()) return;
    static int dumpWi = -1;
    if (dumpWi < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); dumpWi = (e && e[0] == '1') ? 1 : 0; }
    for (std::deque<InboundWorldClaim>::iterator b = got.begin(); b != got.end(); ++b) {
        if (b->ownerId == localId) continue;      // our own claim echoed back (relay safety)
        if (b->authorId != localId) continue;     // addressed to a different author
        for (std::vector<u32>::iterator id = b->netIds.begin(); id != b->netIds.end(); ++id) {
            std::map<Key, WorldTrack>::iterator tit = worldTrack_.begin();
            for (; tit != worldTrack_.end(); ++tit)
                if (tit->second.netId == *id) break;
            if (tit == worldTrack_.end()) {
                if (dumpWi) { char b2[160]; _snprintf(b2, sizeof(b2) - 1,
                    "[wi] CLAIM-APPLY netId=%u from=%u (no track; already gone)",
                    *id, b->ownerId); b2[sizeof(b2) - 1] = '\0'; coop::logLine(b2); }
                continue;
            }
            unsigned int ihand[5] = { tit->first.t, tit->first.c, tit->first.cs,
                                      tit->first.i, tit->first.s };
            RootObject* ro = engine::resolveObjectByHand(ihand);
            bool destroyed = (ro != 0) && engine::removeWorldItemProxy(gw, ro);
            char b2[384]; _snprintf(b2,sizeof(b2)-1,
                "[wi] CLAIM-APPLY netId=%u from=%u sid='%s' destroyed=%d author=%u type=%u itemhand=%u,%u,%u,%u,%u",
                *id,b->ownerId,tit->second.stringID,destroyed ? 1 : 0,b->authorId,tit->second.itemType,
                ihand[0],ihand[1],ihand[2],ihand[3],ihand[4]);
            b2[sizeof(b2) - 1] = '\0'; coop::logLine(b2);
            // On success LEAVE the track: the next publish pass finds its liveness gone
            // and emits the ordinary cull, so a THIRD peer drops its proxy too, then
            // erases the track itself. Only when the object could NOT be destroyed do we
            // erase here - otherwise we would keep streaming an item the claimer already
            // took, and it would re-spawn as a fresh proxy (the duplicate we are fixing).
            if (!destroyed) worldTrack_.erase(tit);
        }
    }
}

void Replicator::detectAndPublishWeaponDrops(GameWorld* gw, NetLink& net, u32 ownerId) {
    // Native DROP/PICKUP history must run first. A final-state census cannot
    // reconstruct multiple mutations of one physical object in the same frame.
    if (ownHands_.empty() || engine::hasPendingPhysicalGroundEdges()) return;
    static int dumpWd = -1;
    if (dumpWd < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); dumpWd = (e && e[0] == '1') ? 1 : 0; }
    InvItemEntry items[INV_ITEMS_MAX];
    for (std::set<Key>::iterator it = ownHands_.begin(); it != ownHands_.end(); ++it) {
        unsigned int cHand[5] = { it->t, it->c, it->cs, it->i, it->s };
        if (engine::resolveObjectByHand(cHand) == 0) continue;
        // A detached cursor item is not a ground drop. Preserve the census until
        // native add/drop/destroy settles the removal; a completed trade is then
        // absorbed by its transfer suppression before this census runs.
        if (engine::itemTransferPending(cHand)) continue;
        unsigned int n = engine::captureContainerContents(gw, cHand, items, INV_ITEMS_MAX, 0);
        // Build this character's CURRENT GEAR census (copies per "sid", with provenance + type).
        std::map<std::string, WCensusItem> cur;
        for (unsigned int i = 0; i < n; ++i) {
            if (!isGearType(items[i].itemType)) continue;
            WCensusItem& wc = cur[std::string(items[i].stringID)];
            int q = items[i].quantity; if (q < 1) q = 1;
            if (wc.count == 0) {
                strncpy(wc.manufacturer, items[i].manufacturer, sizeof(wc.manufacturer) - 1);
                strncpy(wc.material,     items[i].material,     sizeof(wc.material) - 1);
                wc.quality  = items[i].quality;
                wc.itemType = items[i].itemType;
            }
            wc.count += q;
        }
        // Capture the REAL Item* of each weapon this tick (parallel to the census), so a
        // DROP can remember the exact now-grounded object for a later pickup (the spatial
        // query can't re-find it in towns).
        char wsids[INV_ITEMS_MAX][48];
        void* wptrs[INV_ITEMS_MAX];
        unsigned int nwp = engine::captureWeaponPtrs(gw, cHand, wsids, wptrs, INV_ITEMS_MAX);
        std::map<std::string, std::deque<void*> > curPtrs;
        for (unsigned int i = 0; i < nwp; ++i) curPtrs[std::string(wsids[i])].push_back(wptrs[i]);

        WCensus& prevC = weaponCensus_[*it];
        // An initially empty native read can precede inventory population. Defer
        // the pickup census seed until it repeats; no count loss publishes a DROP.
        // Later increases are actionable only with the exact tracked Item* below.
        if (n == 0) {
            ++prevC.zeroReads;
            // A character genuinely carrying NOTHING also reads zero rows forever, and must
            // eventually get a baseline or their first real pickup is never detected. Accept
            // the empty baseline only once the zero read has REPEATED - a resolving container
            // fills in within a tick or two, a truly empty one never does.
            if (!prevC.seeded && prevC.zeroReads >= WD_EMPTY_SEED_TICKS) {
                prevC.items.clear(); prevC.ptrs.clear(); prevC.seeded = true;
                if (dumpWd) { char b[160]; _snprintf(b, sizeof(b) - 1,
                    "[wd] census-seed-empty hand=%u,%u,%u,%u,%u (%u consecutive zero reads)",
                    it->t, it->c, it->cs, it->i, it->s, prevC.zeroReads);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
                continue;
            }
            if (dumpWd) { char b[180]; _snprintf(b, sizeof(b) - 1,
                "[wd] census-skip hand=%u,%u,%u,%u,%u (zero-row read #%u; seeded=%d had %u kinds)",
                it->t, it->c, it->cs, it->i, it->s, prevC.zeroReads,
                prevC.seeded ? 1 : 0, (unsigned)prevC.items.size());
                b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
            continue;
        }
        prevC.zeroReads = 0; // the read is trustworthy again
        if (!prevC.seeded) {
            prevC.items = cur; prevC.ptrs = curPtrs; prevC.seeded = true; // baseline; never emit
            if (dumpWd) { char b[140]; _snprintf(b, sizeof(b) - 1,
                "[wd] census-seed hand=%u,%u,%u,%u,%u weaponKinds=%u",
                it->t, it->c, it->cs, it->i, it->s, (unsigned)cur.size());
                b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
            continue;
        }
        // INCREASE pass (PICKUP): a weapon kind whose count rose was picked up by this owned
        // character. Author a reliable PICKUP intent so the peer re-homes its tracked ground
        // copy into this character's bag; consume one of OUR tracked ground copies (the local
        // UI pickup already moved the real object from ground to bag). Done before the drop
        // pass mutates `cur` for debounce. (No tracked copy on the peer => no-op there, so a
        // brand-new/looted weapon never spuriously appears.)
        for (std::map<std::string, WCensusItem>::iterator ce = cur.begin(); ce != cur.end(); ++ce) {
            std::map<std::string, WCensusItem>::iterator pp = prevC.items.find(ce->first);
            int prevCount = (pp != prevC.items.end()) ? pp->second.count : 0;
            int inc = ce->second.count - prevCount;
            if (inc <= 0) continue;
            // Protocol 37: a pending/applied cross-owner gear transfer must not be
            // read as a ground PICKUP of the same sid (the count edge is the trade).
            // The end-of-loop baseline update absorbs the new count silently.
            if (wdSuppressed(*it, ce->first.c_str(), nowMs())) {
                if (dumpWd) { char b[160]; _snprintf(b, sizeof(b) - 1,
                    "[wd] increase-suppressed (xfer) sid='%s' inc=%d", ce->first.c_str(), inc);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
                continue;
            }
            // Which REAL Item*(s) just ENTERED this bag? The picked-up ground object is the
            // same handle (conservation), so the pointers present now but not last tick are
            // exactly the ones picked up. Correlating each to the ground copy WE tracked
            // recovers its shared (dropOwnerId, dropId) - the identity both clients agree on -
            // so the peer re-homes the EXACT instance rather than guessing FIFO-by-sid.
            std::set<void*> prevSet;
            {
                std::map<std::string, std::deque<void*> >::iterator pit = prevC.ptrs.find(ce->first);
                if (pit != prevC.ptrs.end())
                    for (std::deque<void*>::iterator q = pit->second.begin(); q != pit->second.end(); ++q)
                        prevSet.insert(*q);
            }
            std::deque<void*> added;
            {
                std::map<std::string, std::deque<void*> >::iterator cit = curPtrs.find(ce->first);
                if (cit != curPtrs.end())
                    for (std::deque<void*>::iterator q = cit->second.begin(); q != cit->second.end(); ++q)
                        if (prevSet.count(*q) == 0) added.push_back(*q);
            }
            std::deque<GroundWeapon>& q = groundedWeapons_[ce->first];
            // NO EVIDENCE, NO INTENT. A count increase alone does not prove an object moved
            // from the ground into this bag: captureContainerContents can miss a worn item
            // for a tick and then report it again, and that flicker reads as an increase.
            // Emitting anyway produced identity-less (ref=0/0) intents the receiver can only
            // act on by guessing which same-sid ground item to swallow. The pointer match
            // below IS the evidence, so an unmatched increase is dropped here - the mirror of
            // the receiver refusing to guess. The bag itself still converges over the
            // inventory snapshot channel; only the ground-side relocation needs identity.
            if (added.empty()) {
                if (dumpWd) { char b[200]; _snprintf(b, sizeof(b) - 1,
                    "[wd] increase-unexplained sid='%s' inc=%d prev=%d now=%d (no new Item* "
                    "arrived; census flicker, not a pickup)",
                    ce->first.c_str(), inc, prevCount, ce->second.count);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
                continue;
            }
            for (int k = 0; k < inc; ++k) {
                WorldPickupPacket pkt; memset(&pkt, 0, sizeof(pkt));
                pkt.type = (u8)PKT_WORLD_PICKUP; pkt.ownerId = ownerId;
                pkt.pickupId = nextPickupId_++;
                pkt.oType = it->t; pkt.oContainer = it->c; pkt.oContainerSerial = it->cs;
                pkt.oIndex = it->i; pkt.oSerial = it->s;
                strncpy(pkt.stringID, ce->first.c_str(), sizeof(pkt.stringID) - 1);
                pkt.itemType = ce->second.itemType; pkt.quality = ce->second.quality;
                // Match a newly-arrived pointer to a tracked ground instance for its identity.
                unsigned int beforeHand[5]={0,0,0,0,0},afterHand[5]={0,0,0,0,0};
                if (!added.empty()) {
                    void* got = added.front(); added.pop_front();
                    for (std::deque<GroundWeapon>::iterator g = q.begin(); g != q.end(); ++g) {
                        if (g->item == got) {
                            InvItemEntry actual; unsigned int actualHand[5],root[5]; bool inBag=false; void* physical=0;
                            if (!engine::readPhysicalItemMetadata(reinterpret_cast<Item*>(got),&actual,actualHand) ||
                                !engine::readPhysicalItemLocation(actualHand,root,&inBag,&physical) || !inBag ||
                                physical!=got || memcmp(root,cHand,sizeof(root))!=0 ||
                                actual.itemType!=pkt.itemType || strcmp(actual.stringID,pkt.stringID)!=0) continue;
                            unsigned int transition[5];
                            bool sameHand=memcmp(actualHand,g->hand,sizeof(actualHand))==0;
                            bool rekey=engine::readScenarioItemAfter(gw,g->hand,transition) &&
                                memcmp(actualHand,transition,sizeof(actualHand))==0;
                            if (!sameHand && !rekey) continue; // pointer equality alone cannot bind an occurrence
                            pkt.refDropOwnerId=g->dropOwnerId; pkt.refDropId=g->dropId;
                            memcpy(beforeHand,g->hand,sizeof(beforeHand)); memcpy(afterHand,actualHand,sizeof(afterHand));
                            authoredDrops_.erase(std::make_pair(g->dropOwnerId,g->dropId));
                            q.erase(g); break;
                        }
                    }
                }
                // Still no identity: this bag gained a real object we never tracked on the
                // ground (a save-native ground item, or loot). The peer has nothing to
                // re-home, so an intent would only invite it to guess. Stay silent.
                    if (pkt.refDropId == 0) {
                        // Unconditional: a real object entered this bag and we cannot name it,
                        // so the peer will never be told to give up its ground copy. Rare, and
                        // the direct precursor of a duplicate - it must not be dump-gated.
                        char b[200]; _snprintf(b, sizeof(b) - 1,
                            "[wd] increase-untracked sid='%s' inc=%d (real arrival, but no tracked "
                            "ground instance to name)", ce->first.c_str(), inc);
                        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                        continue;
                    }
                net.queueWorldPickup(pkt);
                if (dumpWd) { char b[512]; _snprintf(b, sizeof(b) - 1,
                    "[wd] PICKUP id=%u sid='%s' owner=%u,%u,%u,%u,%u ref=%u/%u prev=%d now=%d trackedLeft=%u "
                    "pickupOwner=%u type=%u beforeItemhand=%u,%u,%u,%u,%u afterItemhand=%u,%u,%u,%u,%u",
                    pkt.pickupId,pkt.stringID,it->t,it->c,it->cs,it->i,it->s,
                    pkt.refDropOwnerId,pkt.refDropId,prevCount,ce->second.count,(unsigned)q.size(),ownerId,pkt.itemType,
                    beforeHand[0],beforeHand[1],beforeHand[2],beforeHand[3],beforeHand[4],
                    afterHand[0],afterHand[1],afterHand[2],afterHand[3],afterHand[4]);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
            }
        }
        prevC.items = cur;
        prevC.ptrs  = curPtrs;
    }
}

void Replicator::applyGroundGear(GameWorld* gw, Inbound& in) {
    // Retry existing failures fairly before accepting new history.
    unsigned int attempts=(unsigned int)pendingDrops_.size();
    if (attempts>64) attempts=64;
    for (unsigned int n=0;n<attempts && !pendingDrops_.empty();++n) {
        std::map<std::pair<u32,u32>,WorldDropPacket>::iterator it=
            pendingDrops_.upper_bound(pendingDropCursor_);
        if (it==pendingDrops_.end()) it=pendingDrops_.begin();
        pendingDropCursor_=it->first;
        if (tryApplyWeaponDrop(gw,it->second)) {
            appliedDrops_.insert(it->first);
            pendingDrops_.erase(it);
        }
    }
    retryPendingPickups(gw);
    std::deque<InboundGroundGear> got;
    in.drainGroundGear(got);
    for (std::deque<InboundGroundGear>::const_iterator it=got.begin();it!=got.end();++it) {
        if (it->type==PKT_WORLD_PICKUP) {
            applyWeaponPickup(gw,it->pickup);
            continue;
        }
        const WorldDropPacket& p=it->drop;
        std::pair<u32,u32> id(p.ownerId,p.dropId);
        if (appliedDrops_.count(id) || pendingDrops_.count(id)) continue;
        char b[160]; _snprintf(b,sizeof(b)-1,
            "[wd] DROP-RECEIVED id=%u from=%u sid='%s' (pending physical relocation)",
            p.dropId,p.ownerId,p.stringID);
        b[sizeof(b)-1]='\0'; coop::logLine(b);
        if (tryApplyWeaponDrop(gw,p)) appliedDrops_.insert(id);
        else pendingDrops_.insert(std::make_pair(id,p));
    }
    while (appliedDrops_.size()>4096) appliedDrops_.erase(appliedDrops_.begin());
}

bool Replicator::tryApplyWeaponDrop(GameWorld* gw, const WorldDropPacket& p) {
    Key wire; wire.t=p.oType; wire.c=p.oContainer; wire.cs=p.oContainerSerial;
    wire.i=p.oIndex; wire.s=p.oSerial;
    unsigned int ownerHand[5];
    if (!resolveInvWireHand(wire,ownerHand)) return false;
    Key local=keyForInvLocalHand(ownerHand);
    if (ownHands_.count(local)) return true;
    // A deferred pickup must return its exact object before a later drop can
    // select anything from that inventory. Its referenced earlier DROP is
    // exempt, otherwise the pickup and its own prerequisite would deadlock.
    for (std::deque<PendingPickup>::const_iterator pp=pendingPickups_.begin();
         pp!=pendingPickups_.end();++pp) {
        if (pp->refOwnerId==p.ownerId && pp->refDropId==p.dropId) continue;
        if (pp->itemType==p.itemType && pp->sid==p.stringID &&
            pp->targetHand[0]==p.oType && pp->targetHand[1]==p.oContainer &&
            pp->targetHand[2]==p.oContainerSerial && pp->targetHand[3]==p.oIndex &&
            pp->targetHand[4]==p.oSerial) return false;
    }
    InvItemEntry identity; memset(&identity,0,sizeof(identity));
    strncpy(identity.stringID,p.stringID,sizeof(identity.stringID)-1);
    identity.itemType=p.itemType; identity.quantity=1;
    identity.quality=p.quality; identity.level=p.level;
    identity.equipped=p.sourceEquipped; identity.slot=p.sourceSlot;
    identity.section=p.sourceSection;
    strncpy(identity.manufacturer,p.manufacturer,sizeof(identity.manufacturer)-1);
    strncpy(identity.material,p.material,sizeof(identity.material)-1);
    std::deque<GroundWeapon>& tracks=groundedWeapons_[std::string(p.stringID)];
    GroundWeapon* partial=0;
    for (std::deque<GroundWeapon>::iterator g=tracks.begin();g!=tracks.end();++g)
        if (g->dropOwnerId==p.ownerId && g->dropId==p.dropId) { partial=&*g; break; }
    void* dropped=0; int moved=0;
    if (partial) {
        unsigned int root[5]; bool inBag=false;
        if (engine::readPhysicalItemLocation(partial->hand,root,&inBag,&dropped) && !inBag) {
            engine::updateWorldItemProxy(engine::resolveObjectByHand(partial->hand),p.x,p.y,p.z);
            float position[3];
            if (engine::itemWorldPos(dropped,position)) {
                float dx=position[0]-p.x,dy=position[1]-p.y,dz=position[2]-p.z;
                moved=dx*dx+dy*dy+dz*dz<=0.25f ? 1 : 0;
            }
        }
    } else {
        moved=engine::relocateWeaponToGround(gw,ownerHand,identity,p.x,p.y,p.z,&dropped);
        if (dropped) trackGroundGear(std::string(p.stringID),p.ownerId,p.dropId,dropped);
    }
    if (!moved || !dropped) return false;
    unsigned int itemHand[5]={0,0,0,0,0};
    engine::readObjectHand(reinterpret_cast<RootObject*>(dropped),itemHand);
    unsigned int wireOwner[5]={p.oType,p.oContainer,p.oContainerSerial,p.oIndex,p.oSerial};
    for (std::deque<GroundWeapon>::iterator it=tracks.begin();it!=tracks.end();++it)
        if (it->dropOwnerId==p.ownerId && it->dropId==p.dropId)
            memcpy(it->sourceHand,wireOwner,sizeof(wireOwner));
    char b[512]; _snprintf(b,sizeof(b)-1,
        "[wd] APPLY id=%u sid='%s' owner=%u,%u,%u,%u,%u moved=%d pos=%.2f,%.2f,%.2f tracked=%u dropOwner=%u type=%u itemhand=%u,%u,%u,%u,%u",
        p.dropId,p.stringID,p.oType,p.oContainer,p.oContainerSerial,p.oIndex,
        p.oSerial,moved,p.x,p.y,p.z,(unsigned)tracks.size(),p.ownerId,p.itemType,
        itemHand[0],itemHand[1],itemHand[2],itemHand[3],itemHand[4]);
    b[sizeof(b)-1]='\0'; coop::logLine(b);
    return true;
}


void Replicator::parkPendingPickup(const unsigned int targetHand[5], const char* sid,
                                   unsigned int itemType, u32 refOwnerId, u32 refDropId) {
    // Idempotent: a reliable resend of the same intent must not stack retries.
    for (std::deque<PendingPickup>::iterator it = pendingPickups_.begin();
         it != pendingPickups_.end(); ++it)
        if (it->refOwnerId == refOwnerId && it->refDropId == refDropId) return;
    PendingPickup pp;
    for (int k=0;k<5;++k) pp.targetHand[k]=targetHand[k]; // canonical wire hand
    pp.sid = sid ? sid : ""; pp.itemType = itemType;
    pp.refOwnerId = refOwnerId; pp.refDropId = refDropId; pp.sinceMs = nowMs();
    pendingPickups_.push_back(pp);
}

void Replicator::trackGroundGear(const std::string& sid, u32 dropOwnerId, u32 dropId,
                                 void* item) {
    GroundWeapon g;
    g.dropOwnerId=dropOwnerId; g.dropId=dropId; g.item=item;
    memset(g.hand,0,sizeof(g.hand));
    memset(g.sourceHand,0,sizeof(g.sourceHand));
    // This is the LOCAL native full hand of the actual relocated object. It is
    // not a claim that item hands are save-stable or shared between clients.
    if (item) {
        InvItemEntry metadata;
        engine::readPhysicalItemMetadata(reinterpret_cast<Item*>(item),&metadata,g.hand);
    }
    groundedWeapons_[sid].push_back(g);
}

namespace {

// Existing diagnostic refusal levers retain the exact intent pending. They are
// not proof of native inventory rejection or gameplay conservation; real-engine
// scenarios must exercise the native mutation and verify physical identity.
//   KENSHICOOP_WD_REFUSE_REHOME=1     refuse ONCE   -> exercises the retry
//   KENSHICOOP_WD_REFUSE_REHOME_ALL=1 refuse ALWAYS -> pending/held, never copy or destroy.
// Consulted by both initial and pending exact physical re-home attempts.
bool injectRehomeRefusal(const char* sid,u32 refOwner,u32 refId) {
    static int mode = -1; // 0 = off, 1 = first only, 2 = always
    if (mode < 0) {
        const char* all = getenv("KENSHICOOP_WD_REFUSE_REHOME_ALL");
        const char* one = getenv("KENSHICOOP_WD_REFUSE_REHOME");
        mode = (all && all[0] == '1') ? 2 : ((one && one[0] == '1') ? 1 : 0);
    }
    if (mode == 0) return false;
    if (mode == 1) mode = 0;
    char b[240]; _snprintf(b,sizeof(b)-1,
        "[wd] REHOME-REFUSE-INJECTED (test lever: re-home refused) sid='%s' ref=%u/%u",sid,refOwner,refId);
    b[sizeof(b)-1]='\0'; coop::logLine(b);
    return true;
}

// TEST-ONLY fault injection: KENSHICOOP_WD_TRANSIENT_DEAD=N makes the first N PICKUP-time
// resolutions of a tracked ground object read as dead, then lets them succeed. That is the real
// cause of the duplicate the player saw - the engine streams an object out and back, so a single
// read disagrees with the world for a moment - and it cannot be arranged deterministically any
// other way. Consulted ONLY at the pickup site: the per-tick reconcile would otherwise eat the
// budget before the intent ever arrives.
//
// The distinction it gates is whether an unsatisfied pickup is a VERDICT or a retry. Concluding
// from the one bad read erases the track and answers the peer with nothing, leaving our ground
// copy next to the item the peer now holds; parking it lets the next read - which succeeds -
// finish the re-home.
static bool injectTransientDead(const char* sid,u32 refOwner,u32 refId) {
    static int budget = -1;
    if (budget < 0) {
        const char* e = getenv("KENSHICOOP_WD_TRANSIENT_DEAD");
        budget = e ? atoi(e) : 0;
        if (budget < 0) budget = 0;
    }
    if (budget == 0) return false;
    --budget;
    char b[240]; _snprintf(b,sizeof(b)-1,
        "[wd] TRANSIENT-DEAD-INJECTED (test lever: this read reports the object gone) sid='%s' ref=%u/%u",
        sid,refOwner,refId);
    b[sizeof(b)-1]='\0'; coop::logLine(b);
    return true;
}

// Accept only this locally recorded full native identity and an actual onGround
// item. A recycled pointer, cursor object, or unloaded handle is never a substitute.
void* resolveGroundGear(const unsigned int hand[5]) {
    unsigned int owner[5]; bool inBag=false; void* physical=0;
    return engine::readPhysicalItemLocation(hand,owner,&inBag,&physical) && !inBag ? physical : 0;
}
} // namespace

bool Replicator::recoverGroundTrack(const std::string& sid,u32 type,u32 owner,u32 id) {
    DropReceipts::const_iterator found=authoredDrops_.find(std::make_pair(owner,id));
    if (found==authoredDrops_.end()) return false;
    const DropReceipt& receipt=found->second;
    if (receipt.sid!=sid || receipt.type!=type) return false;
    std::deque<GroundWeapon>& tracks=groundedWeapons_[sid];
    for (std::deque<GroundWeapon>::const_iterator g=tracks.begin();g!=tracks.end();++g)
        if ((g->dropOwnerId==owner && g->dropId==id) ||
            memcmp(g->hand,receipt.hand,sizeof(g->hand))==0) return false;

    // Re-resolve the full local hand (including both serials). Never search
    // the surrounding area or fabricate a substitute for an unloaded item.
    InvItemEntry row; void* item=0;
    if (!engine::describeGroundItem(receipt.hand,&row,&item) || row.quantity!=1 ||
        row.itemType!=type || sid!=row.stringID) return false;
    GroundWeapon restored;
    restored.dropOwnerId=owner; restored.dropId=id; restored.item=item;
    memcpy(restored.hand,receipt.hand,sizeof(restored.hand));
    memcpy(restored.sourceHand,receipt.sourceHand,sizeof(restored.sourceHand));
    tracks.push_back(restored);
    return true;
}

void Replicator::retryPendingPickups(GameWorld* gw) {
    unsigned long now=nowMs();
    unsigned int attempts=(unsigned int)pendingPickups_.size();
    if (attempts>64) attempts=64;
    for (unsigned int n=0;n<attempts;++n) {
        PendingPickup& pp=pendingPickups_.front();
        std::pair<u32,u32> drop(pp.refOwnerId,pp.refDropId);
        Key wire=keyForInvLocalHand(pp.targetHand);
        unsigned int targetHand[5];
        bool keep=true;
        if (pendingDrops_.count(drop) || !resolveInvWireHand(wire,targetHand)) {
            pp.sinceMs=now; // zone waiting is not a failed re-home attempt
        } else {
            int moved=0; unsigned int before[5]={0,0,0,0,0},after[5]={0,0,0,0,0};
            recoverGroundTrack(pp.sid,pp.itemType,pp.refOwnerId,pp.refDropId);
            std::map<std::string,std::deque<GroundWeapon> >::iterator sit=groundedWeapons_.find(pp.sid);
            if (sit!=groundedWeapons_.end()) {
                for (std::deque<GroundWeapon>::iterator g=sit->second.begin();g!=sit->second.end();++g) {
                    if (g->dropOwnerId!=pp.refOwnerId || g->dropId!=pp.refDropId) continue;
                    void* ro=resolveGroundGear(g->hand);
                    InvItemEntry row; unsigned int actual[5];
                    if (ro && engine::readPhysicalItemMetadata(reinterpret_cast<Item*>(ro),&row,actual) &&
                        row.itemType==pp.itemType && strcmp(row.stringID,pp.sid.c_str())==0) {
                        memcpy(before,g->hand,sizeof(before));
                        moved=injectRehomeRefusal(pp.sid.c_str(),pp.refOwnerId,pp.refDropId) ? 0 :
                            engine::addItemPtrToInventory(gw,targetHand,ro);
                        if (moved) {
                            engine::readObjectHand(reinterpret_cast<RootObject*>(ro),after);
                            authoredDrops_.erase(drop);
                            sit->second.erase(g);
                        }
                    }
                    break;
                }
            }
            if (moved) {
                char b[512]; _snprintf(b,sizeof(b)-1,
                    "[wd] PICKUP-RETRY-OK sid='%s' ref=%u/%u via=track afterMs=%lu type=%u "
                    "target=%u,%u,%u,%u,%u beforeItemhand=%u,%u,%u,%u,%u afterItemhand=%u,%u,%u,%u,%u",
                    pp.sid.c_str(),pp.refOwnerId,pp.refDropId,(unsigned long)(now-pp.sinceMs),pp.itemType,
                    targetHand[0],targetHand[1],targetHand[2],targetHand[3],targetHand[4],
                    before[0],before[1],before[2],before[3],before[4],after[0],after[1],after[2],after[3],after[4]);
                b[sizeof(b)-1]='\0'; coop::logLine(b);
                keep=false;
            }
        }
        if (keep) {
            // deque end insertion preserves references. Swap the string rather
            // than allocate/copy it on every retry as we rotate for fairness.
            pendingPickups_.push_back(PendingPickup());
            PendingPickup& next=pendingPickups_.back();
            memcpy(next.targetHand,pp.targetHand,sizeof(next.targetHand));
            next.sid.swap(pp.sid); next.itemType=pp.itemType;
            next.refOwnerId=pp.refOwnerId; next.refDropId=pp.refDropId; next.sinceMs=pp.sinceMs;
        }
        pendingPickups_.pop_front();
    }
}

void Replicator::reconcileGroundGear(GameWorld* gw) {
    // Unreadable/unloaded is not destruction. Retain each exact physical track
    // until a positively observed pickup consumes it or the session is reset.
    retryPendingPickups(gw);

}

void Replicator::applyWeaponPickup(GameWorld* gw, const WorldPickupPacket& p) {
        std::pair<u32, u32> id(p.ownerId, p.pickupId);
        if (appliedPickups_.count(id) != 0) return;
        appliedPickups_.insert(id);
        if (appliedPickups_.size() > 4096) appliedPickups_.erase(appliedPickups_.begin());
        Key ok; ok.t = p.oType; ok.c = p.oContainer; ok.cs = p.oContainerSerial;
        ok.i = p.oIndex; ok.s = p.oSerial;
        unsigned int wireHand[5]={p.oType,p.oContainer,p.oContainerSerial,p.oIndex,p.oSerial};
        unsigned int targetHand[5];
        bool targetLoaded=resolveInvWireHand(ok,targetHand);
        if (targetLoaded && ownHands_.count(keyForInvLocalHand(targetHand))) return;
        if (p.refDropId &&
            (!targetLoaded || pendingDrops_.count(std::make_pair(p.refDropOwnerId,p.refDropId)))) {
            parkPendingPickup(wireHand,p.stringID,p.itemType,p.refDropOwnerId,p.refDropId);
            char b[180]; _snprintf(b,sizeof(b)-1,
                "[wd] PICKUP-WAIT-DROP id=%u ref=%u/%u (physical drop or target not loaded)",
                p.pickupId,p.refDropOwnerId,p.refDropId);
            b[sizeof(b)-1]='\0'; coop::logLine(b);
            return;
        }
        if (!targetLoaded) return;
        std::deque<GroundWeapon>& q = groundedWeapons_[std::string(p.stringID)];
#ifdef KENSHICOOP_HARNESS
        // Lose the actual live track after the scenario witnessed the drop.
        const char* forget=getenv("KENSHICOOP_WD_FORGET_TRACK");
        if (forget && forget[0]=='1' && p.refDropId && p.refDropOwnerId==localId_) {
            for (std::deque<GroundWeapon>::iterator g=q.begin();g!=q.end();++g) {
                if (g->dropOwnerId!=p.refDropOwnerId || g->dropId!=p.refDropId) continue;
                char log[256]; _snprintf(log,sizeof(log)-1,
                    "[wd] TRACK-FORGET-INJECTED sid='%s' ref=%u/%u itemhand=%u,%u,%u,%u,%u",
                    p.stringID,g->dropOwnerId,g->dropId,g->hand[0],g->hand[1],g->hand[2],g->hand[3],g->hand[4]);
                q.erase(g);
                log[sizeof(log)-1]='\0'; coop::logLine(log);
                break;
            }
        }
#endif
        bool recovered=p.refDropId && recoverGroundTrack(p.stringID,p.itemType,p.refDropOwnerId,p.refDropId);
        int moved=0; unsigned int before[5]={0,0,0,0,0},after[5]={0,0,0,0,0};
        std::deque<GroundWeapon>::iterator pick = q.end();
        if (p.refDropId != 0) {
            // Re-home the EXACT instance the picker named (both clients tracked it under this
            // (owner,id)). If we don't have it tracked, do NOT guess a same-sid copy - that is
            // the very mistake this identity fixes; a genuine peer copy will match.
            for (std::deque<GroundWeapon>::iterator g = q.begin(); g != q.end(); ++g)
                if (g->dropOwnerId == p.refDropOwnerId && g->dropId == p.refDropId) { pick = g; break; }
        }
        const char* why = "ok";
        if (pick != q.end()) {
            // Re-resolve rather than trust the cached Item*: it may name an object the engine
            // has since despawned, and a dead pointer into addItemPtrToInventory is how a
            // re-home "succeeded" at nothing while our ground copy stayed put.
            memcpy(before,pick->hand,sizeof(before));
            void* ro=injectTransientDead(p.stringID,p.refDropOwnerId,p.refDropId) ? 0 : resolveGroundGear(pick->hand);
            InvItemEntry row; unsigned int actual[5];
            if (ro && (!engine::readPhysicalItemMetadata(reinterpret_cast<Item*>(ro),&row,actual) ||
                row.itemType!=p.itemType || strcmp(row.stringID,p.stringID)!=0)) ro=0;
            if (!ro) {
                // Unreadable or streamed out is not destroyed. Retain this
                // exact physical reference AND its pickup intent.
                why = "deferred";
                parkPendingPickup(wireHand, p.stringID, p.itemType,
                                  p.refDropOwnerId, p.refDropId);
            } else {
                moved=injectRehomeRefusal(p.stringID,p.refDropOwnerId,p.refDropId) ? 0 :
                    engine::addItemPtrToInventory(gw,targetHand,ro);
                if (moved) {
                    engine::readObjectHand(reinterpret_cast<RootObject*>(ro),after);
                    authoredDrops_.erase(std::make_pair(p.refDropOwnerId,p.refDropId));
                    if (recovered) why="recovered-by-id";
                    q.erase(pick); // re-homed; stop tracking it on the ground
                } else {
                    // Keep the exact object AND the intent, holding the target
                    // snapshot until the real inventory accepts this object.
                    why="refused";
                    parkPendingPickup(wireHand,p.stringID,p.itemType,
                                      p.refDropOwnerId,p.refDropId);
                }
            }
        } else if (p.refDropId != 0) {
            // No exact physical reference: wait for its drop/loaded track.
            // A same-template object nearby does not prove this item's identity.
            why="deferred";
            parkPendingPickup(wireHand,p.stringID,p.itemType,p.refDropOwnerId,p.refDropId);
        } else {
            // NO FALLBACK for an identity-less pickup. Re-homing "the oldest same-sid copy" on
            // a ref=0/0 intent means a bogus pickup TELEPORTS an unrelated ground item into a
            // bag - the census used to emit a burst of exactly those at connect. Without an
            // instance identity we cannot know which object was taken, so we do nothing: the
            // peer's own snapshot still converges its bag, and our ground copy is left alone.
            why = "no-identity";
        }
        char b[640]; _snprintf(b,sizeof(b)-1,
            "[wd] PICKUP-APPLY id=%u sid='%s' owner=%u,%u,%u,%u,%u ref=%u/%u moved=%d why=%s trackedLeft=%u "
            "pickupOwner=%u type=%u target=%u,%u,%u,%u,%u beforeItemhand=%u,%u,%u,%u,%u afterItemhand=%u,%u,%u,%u,%u",
            p.pickupId,p.stringID,p.oType,p.oContainer,p.oContainerSerial,p.oIndex,p.oSerial,
            p.refDropOwnerId,p.refDropId,moved,why,(unsigned)q.size(),p.ownerId,p.itemType,
            targetHand[0],targetHand[1],targetHand[2],targetHand[3],targetHand[4],
            before[0],before[1],before[2],before[3],before[4],after[0],after[1],after[2],after[3],after[4]);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        // Keep the transfer detector blind to the relocation we just made.

}

// ---- Protocol 37: cross-owner transfer intents ------------------------------


bool Replicator::xferPendingLoss(const Key& k, const char* sid) {
    for (std::map<u32,XferOut>::const_iterator x=xferOut_.begin();x!=xferOut_.end();++x)
        if (!(x->second.src < k) && !(k < x->second.src) && x->second.key.first == sid)
            return true;
    return false;
}

bool Replicator::wdSuppressed(const Key& k, const char* sid, unsigned long now) {
    std::map<std::pair<Key, std::string>, unsigned long>::iterator it =
        wdSuppress_.find(std::make_pair(k, std::string(sid)));
    if (it == wdSuppress_.end()) return false;
    if (now > it->second) { wdSuppress_.erase(it); return false; }
    return true;
}

bool Replicator::wdPendingDrop(const Key& k) const {
    unsigned int hand[5]={k.t,k.c,k.cs,k.i,k.s};
    if (engine::physicalGroundMutationPending(hand)) return true;
    Key wire=invWireKeyForLocal(k);
    for (std::map<Key,WorldDropPacket>::const_iterator d=pendingNpcDrops_.begin();
         d!=pendingNpcDrops_.end();++d) {
        const WorldDropPacket& p=d->second;
        Key owner; owner.t=p.oType; owner.c=p.oContainer; owner.cs=p.oContainerSerial;
        owner.i=p.oIndex; owner.s=p.oSerial;
        if (!(owner<wire) && !(wire<owner)) return true;
    }
    for (std::map<std::pair<u32,u32>,WorldDropPacket>::const_iterator d=pendingDrops_.begin();
         d!=pendingDrops_.end();++d) {
        const WorldDropPacket& p=d->second;
        Key owner; owner.t=p.oType; owner.c=p.oContainer; owner.cs=p.oContainerSerial;
        owner.i=p.oIndex; owner.s=p.oSerial;
        if ((!(owner<wire) && !(wire<owner)) || (!(owner<k) && !(k<owner))) return true;
    }
    for (std::deque<PendingPickup>::const_iterator p=pendingPickups_.begin();
         p!=pendingPickups_.end();++p) {
        Key target=keyForInvLocalHand(p->targetHand);
        if (!(target<wire) && !(wire<target)) return true;
    }
    return false;
}

void Replicator::detectAndPublishTransfers(GameWorld* gw, NetLink& net, u32 ownerId) {
    unsigned long now = nowMs();
    engine::configureInventoryTransactions(isHostRole(),moneySync_ || storeSync_,moneySync_);
    engine::NativeShopIntent shop[64];
    unsigned int shops=engine::drainNativeShopTransactions(shop,64);
    for (unsigned int si=0;si<shops;++si) {
        // Freeze was established by the native hook. Publish that exact, still
        // frozen actor BEFORE its intent; a periodic snapshot may predate a
        // legitimate native change immediately before enqueue.
        const unsigned int* actorHand=shop[si].operation==2 ?
            shop[si].source : shop[si].destination;
        static InvItemEntry actorRows[INV_SNAPSHOT_ITEMS_MAX];
        bool actorTruncated=false; u32 actorHash=0;
        unsigned int actorCount=engine::captureContainerContents(gw,actorHand,actorRows,
            INV_SNAPSHOT_ITEMS_MAX,&actorHash,&actorTruncated,true);
        if (actorTruncated || !engine::transactionInventory(actorHand) ||
            !ownsInventoryLocalHand(actorHand)) {
            // No request or native mutation escaped; release only this refused
            // enqueue's actor gate, never an unrelated received checkpoint.
            engine::setInventoryCheckpointPending(actorHand,false);
            coop::logLine("[shop] REFUSE unavailable complete native actor publication");
            continue;
        }
        shop[si].actorRevision=engine::observeInventoryRevision(actorHand,actorHash);
        u32 actorWire[5]; u8 actorKind;
        inventorySnapshotIdentity(keyForInvLocalHand(actorHand),actorWire,actorKind);
        net.queueInvSnapshot(ownerId,actorKind,actorWire,actorRows,actorCount,0,
                             shop[si].actorRevision);
        InvXferPacket packet; memset(&packet,0,sizeof(packet));
        packet.type=PKT_INV_XFER; packet.ownerId=ownerId; packet.xferId=nextXferId_++;
        Key source=keyForInvLocalHand(shop[si].source),destination=keyForInvLocalHand(shop[si].destination);
        Key ws=invWireKeyForLocal(source),wd=invWireKeyForLocal(destination);
        packet.sType=ws.t; packet.sContainer=ws.c; packet.sContainerSerial=ws.cs;
        packet.sIndex=ws.i; packet.sSerial=ws.s;
        packet.dType=wd.t; packet.dContainer=wd.c; packet.dContainerSerial=wd.cs;
        packet.dIndex=wd.i; packet.dSerial=wd.s;
        memcpy(packet.stringID,shop[si].item.stringID,sizeof(packet.stringID));
        packet.itemType=shop[si].item.itemType; packet.quantity=shop[si].item.quantity;
        packet.quality=shop[si].item.quality; packet.level=shop[si].item.level;
        memcpy(packet.manufacturer,shop[si].item.manufacturer,sizeof(packet.manufacturer));
        memcpy(packet.material,shop[si].item.material,sizeof(packet.material));
        packet.operation=shop[si].operation; packet.sourceRevision=shop[si].revision;
        packet.actorRevision=shop[si].actorRevision;
        if (packet.operation==2) packet.sourceRevision=packet.actorRevision;
        packet.quotedTotal=shop[si].quotedTotal;
        XferOut pending; pending.src=source; pending.dst=destination;
        pending.key=XKey(std::string(packet.stringID),packet.itemType); pending.qty=packet.quantity;
        pending.srcPeer=!ownsInventoryLocalHand(shop[si].source);
        pending.dstPeer=!ownsInventoryLocalHand(shop[si].destination);
        pending.peerId=0; pending.sentMs=now; pending.rollbackQty=0; pending.appliedQty=0;
        pending.answered=false; pending.bagItem=0; pending.verdictToken=0;
        pending.hasCanonicalBag=false; pending.operation=packet.operation;
        pending.retired=false;
        xferOut_[packet.xferId]=pending;
        std::vector<InvItemEntry> noContents;
        net.queueInvXfer(packet,noContents);
    }

    // Exact native remove/add pairs, not coincidental same-template count changes.
    // In particular this also catches food taken from or deposited into a backpack.
    static engine::ItemTransferEdge edges[256]; // game thread only
    unsigned int ne = engine::drainItemTransfers(edges, 256);
    for (unsigned int i = 0; i < ne; ++i) {
        std::vector<InvItemEntry> contents;
        engine::takeItemTransferContents(edges[i].contentsSlot, contents);
        struct Fire { Key src, dst; XKey key; int qty; } f;
        f.src = keyForInvLocalHand(edges[i].src);
        f.dst = keyForInvLocalHand(edges[i].dst);
        f.key = XKey(std::string(edges[i].item.stringID), edges[i].item.itemType);
        f.qty = edges[i].item.quantity;
        if (f.qty <= 0) { engine::finishItemTransfer(edges[i].verdictToken); continue; }
        // Returning a cursor item to the same owner's inventory is not a transfer.
        // There is no remote quantity change to commit or reverse.
        if (!(f.src < f.dst) && !(f.dst < f.src)) {
            engine::finishItemTransfer(edges[i].verdictToken); continue;
        }
        bool srcOwn = ownsInventoryLocalHand(edges[i].src);
        bool dstOwn = ownsInventoryLocalHand(edges[i].dst);
        if (!srcOwn || !dstOwn) {
            // At least one end is peer-authored: the single-writer snapshots cannot
            // carry this move - author the reliable transfer intent.
            InvXferPacket pkt; memset(&pkt, 0, sizeof(pkt));
            pkt.type = (u8)PKT_INV_XFER; pkt.ownerId = ownerId; pkt.xferId = nextXferId_++;
            Key ws = invWireKeyForLocal(f.src), wd = invWireKeyForLocal(f.dst);
            pkt.sType = ws.t; pkt.sContainer = ws.c; pkt.sContainerSerial = ws.cs;
            pkt.sIndex = ws.i; pkt.sSerial = ws.s;
            pkt.dType = wd.t; pkt.dContainer = wd.c; pkt.dContainerSerial = wd.cs;
            pkt.dIndex = wd.i; pkt.dSerial = wd.s;
            strncpy(pkt.stringID, f.key.first.c_str(), sizeof(pkt.stringID) - 1);
            pkt.itemType = f.key.second;
            pkt.quantity = (u16)f.qty;
            pkt.quality = edges[i].item.quality;
            pkt.level = edges[i].item.level;
            memcpy(pkt.manufacturer, edges[i].item.manufacturer, sizeof(pkt.manufacturer));
            memcpy(pkt.material, edges[i].item.material, sizeof(pkt.material));
            pkt.contentsPresent = engine::isContainerItemType(pkt.itemType) ? 1 : 0;
            pkt.operation=!isHostRole() && ownerClassForHand(edges[i].src)==0 ? 3 : 0;
            pkt.sourceRevision=engine::inventoryRevision(edges[i].src);
            net.queueInvXfer(pkt, contents);
            // Latch the pending move on each PEER end so applyInventories cannot
            // reconcile it back while the owner's snapshots are still stale.
            if (!srcOwn) {
                XferLatch& L = xferLatch_[f.src][f.key];
                L.delta -= f.qty;
                if (L.delta == 0) xferLatch_[f.src].erase(f.key);
            }
            if (!dstOwn) {
                XferLatch& L = xferLatch_[f.dst][f.key];
                L.delta += f.qty;
                if (L.delta == 0) xferLatch_[f.dst].erase(f.key);
            }
            // A gear trade must not be read by the W2 weapon census as a ground
            // drop (src) / pickup (dst) of the same sid.
            if (isGearType(f.key.second)) {
                const unsigned long gearSuppressMs=10000;
                wdSuppress_[std::make_pair(f.src, f.key.first)] = now + gearSuppressMs;
                wdSuppress_[std::make_pair(f.dst, f.key.first)] = now + gearSuppressMs;
            }
            // Own inventory publication stays pinned until the receiver decides.
            XferOut o;
            o.operation=pkt.operation;
            o.retired=false;
            o.src = f.src; o.dst = f.dst; o.key = f.key; o.qty = f.qty;
            o.srcPeer = !srcOwn; o.dstPeer = !dstOwn; o.sentMs = now;
            std::map<Key, InvRecv>::const_iterator authority =
                invRecv_.find(!srcOwn ? f.src : f.dst);
            o.peerId = authority != invRecv_.end() ? authority->second.ownerId : MAX_PLAYERS;
            o.rollbackQty = 0; o.appliedQty = 0; o.answered = false;
            o.bagItem = engine::isContainerItemType(pkt.itemType) ? edges[i].transferredItem : 0;
            o.verdictToken = edges[i].verdictToken;
            o.hasCanonicalBag = false;
            xferOut_[pkt.xferId] = o;
            char b[240]; _snprintf(b, sizeof(b) - 1,
                "[xfer] SEND id=%u sid='%s' type=%u qty=%d src=%u,%u,%u,%u,%u(%s) dst=%u,%u,%u,%u,%u(%s)",
                pkt.xferId, pkt.stringID, pkt.itemType, f.qty,
                f.src.t, f.src.c, f.src.cs, f.src.i, f.src.s, srcOwn ? "own" : "peer",
                f.dst.t, f.dst.c, f.dst.cs, f.dst.i, f.dst.s, dstOwn ? "own" : "peer");
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        } else engine::finishItemTransfer(edges[i].verdictToken);
    }
}

void Replicator::applyTransfers(GameWorld* gw, Inbound& in, NetLink& net, u32 localId,bool legacy) {
    std::deque<InboundInvXfer> got;
    in.drainInvXfers(got);
    for (std::deque<InboundInvXfer>::iterator it = got.begin(); it != got.end(); ++it) {
        const InvXferPacket& p = it->pkt;
        if (!isHostRole() && environment::pickupCommitRecipient(p,it->ownerId,localId)) {
            if (nativeValueValid(p) && it->contents.empty()) admitEnvironmentPickupReplica(p);
            continue;
        }
        if (p.ownerId == localId) continue;
        if (p.operation && !isHostRole()) continue;
        if (p.operation==INV_OP_WORLD_PICKUP) {
            const TransferId id=inventory_transaction::operationId(p);
            if (it->ownerId!=p.ownerId || !nativeValueValid(p) || !it->contents.empty() ||
                (!transactionIntents_.count(id) && transactionIntents_.size()>=4096)) {
#ifdef KENSHICOOP_HARNESS
                traceEnvironmentPickupStage(p,"request_packet_rejected",
                    (it->ownerId==p.ownerId?1u:0u)|(nativeValueValid(p)?2u:0u)|(it->contents.empty()?4u:0u));
#endif
                continue;
            }
            traceEnvironmentPickupStage(p,"request_received",it->ownerId);
            if (inventory_transaction::remember(transactionIntents_,p)==inventory_transaction::CONFLICT) {
                coop::logLine("[environment-pickup] REJECT changed-payload operation replay");continue;
            }
            std::map<TransferId,InboundInvXferAck>::const_iterator done=appliedXfers_.find(id);
            if (done!=appliedXfers_.end()) { net.queueInvXferAck(done->second.pkt);continue; }
            if (worldPickups_.count(id)) continue;
            if (!admitEnvironmentPickup(p)) {
                InvXferAckPacket ack;memset(&ack,0,sizeof(ack));
                ack.type=PKT_INV_XFER_ACK;ack.operation=INV_OP_WORLD_PICKUP;ack.wallet=-1;
                ack.xferOwnerId=p.ownerId;ack.xferId=p.xferId;ack.requested=p.quantity;
                ack.worldToken=p.worldToken;ack.worldLoadId=p.worldLoadId;
                InboundInvXferAck& result=appliedXfers_[id];result.ownerId=0;result.pkt=ack;
                net.queueInvXferAck(ack);
            }
            continue;
        }
        if (!legacy) continue;
        if (inventory_transaction::remember(transactionIntents_,p)==inventory_transaction::CONFLICT) {
            coop::logLine("[xfer] REJECT conflicting operation replay"); continue;
        }
        TransferId id=inventory_transaction::operationId(p);
        std::map<TransferId, InboundInvXferAck>::iterator done = appliedXfers_.find(id);
        if (done != appliedXfers_.end()) {
            // The reliable stream already carries the original commerce commit.
            // Never build a NEW actor snapshot for an old operation ID: the
            // actor may have consumed or moved its purchase since that commit.
            if (p.operation==1 || p.operation==2) continue;
            if (done->second.pkt.ownerId == localId)
                queueXferVerdict(gw, net, p, done->second);
        } else if (pendingXfers_.find(id)==pendingXfers_.end()) {
            InboundInvXfer& pending = pendingXfers_[id];
            pending.ownerId = it->ownerId; pending.pkt = p;
            pending.contents.swap(it->contents);
        }
    }
    if (!isHostRole() && environmentPickupAuthority_) environmentPickupAuthority_->pickupControlsDrained();
    if (!isHostRole())
        for (std::map<std::pair<Key,u32>,WorldPickupReplicaBefore>::iterator before=worldPickupReplicaBefores_.begin();
             before!=worldPickupReplicaBefores_.end();) {
            bool bound=false;
            for (std::map<WorldPickupReplicaId,WorldPickupReplica>::const_iterator replica=worldPickupReplicas_.begin();
                 replica!=worldPickupReplicas_.end();++replica)
                if (replica->first.first==before->first.first &&
                    replica->second.command.actorRevision==before->first.second) { bound=true;break; }
            unsigned int local[5];
            if (bound || !resolveInvWireHand(before->first.first,local)) { ++before;continue; }
            std::map<Key,InvRecv>::const_iterator after=invRecv_.find(keyForInvLocalHand(local));
            // All reliable grants preceding this complete HOST afterimage have
            // now been drained. An unaddressed broadcast before is not a live
            // obligation and need not consume replay storage on every reconnect.
            if (after!=invRecv_.end() && after->second.ownerId==0 && after->second.environment &&
                after->second.checkpoint && after->second.revision>=before->first.second)
                worldPickupReplicaBefores_.erase(before++);
            else ++before;
        }
    if (!legacy) return;
    unsigned long now = nowMs();
    for (std::map<TransferId, InboundInvXfer>::iterator it = pendingXfers_.begin();
         it != pendingXfers_.end();) {
        const InvXferPacket& p = it->second.pkt;
        // HOST may have detached shop stock into its own native drag cursor.
        // Keep the request queued until the physical baseline is whole again;
        // rejection here would consume the operation without a stock conflict.
        if ((p.operation==INV_OP_BUY || p.operation==INV_OP_SELL) &&
            engine::nativeInventoryCursorActive()) { ++it; continue; }
        Key sk; sk.t=p.sType; sk.c=p.sContainer; sk.cs=p.sContainerSerial; sk.i=p.sIndex; sk.s=p.sSerial;
        Key dk; dk.t=p.dType; dk.c=p.dContainer; dk.cs=p.dContainerSerial; dk.i=p.dIndex; dk.s=p.dSerial;
        unsigned int sHand[5], dHand[5];
        // A hand which is still streaming is not a rejection and must not consume the id.
        if (!resolveInvWireHand(sk,sHand) || !resolveInvWireHand(dk,dHand)) { ++it; continue; }
        sk = keyForInvLocalHand(sHand); dk = keyForInvLocalHand(dHand);
        bool srcOwn = ownsInventoryLocalHand(sHand);
        bool dstOwn = ownsInventoryLocalHand(dHand);
        // Observers consume the owners' final snapshots, not a third physical mutation.
        if (!p.operation && !srcOwn && !dstOwn) { pendingXfers_.erase(it++); continue; }
        // Canonical contents/physical transfers cannot commit around another
        // unresolved exact floor mutation at either inventory root.
        if (wdPendingDrop(sk) || wdPendingDrop(dk)) { ++it; continue; }
        bool authorized=true;
        if (p.operation) {
            const Key& actor=p.operation==2 ? sk : dk;
            const Key actorWire=invWireKeyForLocal(actor);
            if (inventoryResyncPeers_.count(p.ownerId) ||
                inventoryResyncActors_.count(actorWire) ||
                inventoryAwaitingActorAck_.count(actorWire)) { ++it; continue; }
            std::map<Key,InvRecv>::const_iterator known=invRecv_.find(actor);
            if (known==invRecv_.end() || known->second.dirty) { ++it; continue; }
            authorized=known->second.ownerId==p.ownerId;
            if (p.operation==1 || p.operation==2) {
                if (p.actorRevision && known->second.revision<p.actorRevision) { ++it; continue; }
                authorized=authorized && p.actorRevision &&
                           known->second.revision==p.actorRevision;
            }
            if (p.operation==1) authorized=authorized && engine::isMerchantInventory(sHand);
            if (p.operation==2) authorized=authorized && engine::isMerchantInventory(dHand);
            if (p.operation==3) authorized=authorized && srcOwn &&
                                                     !engine::isMerchantInventory(sHand);
            // Catch a HOST native extraction or purchase that happened since the
            // last periodic publication before checking the client's revision.
            if (srcOwn) {
                static InvItemEntry current[INV_SNAPSHOT_ITEMS_MAX]; u32 hash=0; bool truncated=false;
                engine::captureContainerContents(gw,sHand,current,INV_SNAPSHOT_ITEMS_MAX,&hash,&truncated,true);
                if (truncated) authorized=false;
                else engine::observeInventoryRevision(sHand,hash);
            }
        } else if (isHostRole() && (engine::isMerchantInventory(sHand) ||
                   engine::isMerchantInventory(dHand) || ownerClassForHand(sHand)==0)) {
            // Operation zero cannot be used to bypass shop prices or extraction
            // revisions by disguising a world-container request as a squad drag.
            authorized=false;
        }
        std::vector<InvItemEntry> actualBag;
        bool bag = engine::isContainerItemType(p.itemType);
        // A sender-owned source carries its exact contents at native hand-off.
        // A receiver-owned source supplies its own actual contents in the verdict.
        int wallet=-1,moved=0;
        if (authorized) {
            if (p.operation==1 || p.operation==2)
                moved=engine::commitNativeShopTransaction(gw,sHand,dHand,p,&wallet);
            else if (p.operation==3)
                moved=engine::commitNativeExtraction(gw,sHand,dHand,p);
            else moved=(!bag || p.contentsPresent) ? engine::moveItemBetweenContainers(
                gw,sHand,dHand,p.stringID,p.itemType,p.quantity,true,
                bag && !srcOwn ? &it->second.contents : 0,
                bag && srcOwn ? &actualBag : 0) : 0;
        }
        if (moved && p.operation==2) engine::noteInventoryRevision(sHand,0);
        XKey key(std::string(p.stringID),p.itemType);
        if (moved > 0 && p.operation!=1 && p.operation!=2) {
            if (!srcOwn) {
                XferLatch& l=xferLatch_[sk][key]; l.delta-=moved;
            }
            if (!dstOwn) {
                XferLatch& l=xferLatch_[dk][key]; l.delta+=moved;
            }
        }
        if (isGearType(p.itemType)) {
            wdSuppress_[std::make_pair(sk,key.first)]=now+10000;
            wdSuppress_[std::make_pair(dk,key.first)]=now+10000;
        }
        InvXferAckPacket ack; memset(&ack,0,sizeof(ack));
        ack.type=(u8)PKT_INV_XFER_ACK;
        ack.operation=p.operation; ack.wallet=wallet;
        ack.ownerId=p.operation ? localId : (srcOwn || dstOwn) ? localId : MAX_PLAYERS;
        ack.xferOwnerId=p.ownerId; ack.xferId=p.xferId;
        ack.applied=(u16)moved; ack.requested=p.quantity;
        ack.verdict=(u8)(moved == 0 ? XFER_ACK_REJECT :
                         moved == p.quantity ? XFER_ACK_ACCEPT : XFER_ACK_PARTIAL);
        ack.contentsPresent = bag && srcOwn && moved > 0 ? 1 : 0;
        InboundInvXferAck& result = appliedXfers_[it->first];
        result.ownerId = ack.ownerId; result.pkt = ack;
        if (ack.contentsPresent) result.contents.swap(actualBag);
        if (ack.ownerId == localId) queueXferVerdict(gw, net, p, result);
        char b[240]; _snprintf(b,sizeof(b)-1,
            "[xfer] APPLY id=%u from=%u sid='%s' type=%u qty=%u moved=%d ack=%u authority=%d",
            p.xferId,p.ownerId,p.stringID,p.itemType,(unsigned)p.quantity,moved,
            (unsigned)ack.verdict,(int)(ack.ownerId == localId));
        b[sizeof(b)-1]='\0'; coop::logLine(b);
        pendingXfers_.erase(it++);
    }
}

void Replicator::resyncInventoryPeer(GameWorld* gw,NetLink& net,u32 peer) {
    (void)gw; (void)net;
    if (isHostRole() && peer>0 && peer<MAX_PLAYERS) inventoryResyncPeers_.insert(peer);
}

void Replicator::retireInventoryPeer(GameWorld* gw,u32 owner) {
    (void)gw;
    // Core retires packet revisions and transfer journals after this callback.
    // Retire the corresponding engine admission too, before invRecv_ disappears:
    // a new writer may restart at revision 1, and old local stock is not a quote.
    for (std::map<Key,InvRecv>::const_iterator it=invRecv_.begin();it!=invRecv_.end();++it) {
        if (it->second.ownerId!=owner) continue;
        const Key& k=it->first;
        unsigned int hand[5]={k.t,k.c,k.cs,k.i,k.s};
        engine::retireInventoryRevision(hand);
    }
    for (std::map<u32,XferOut>::iterator it=xferOut_.begin();it!=xferOut_.end();++it) {
        XferOut& pending=it->second;
        if (pending.peerId!=owner && pending.peerId!=MAX_PLAYERS &&
            !(owner==0 && !isHostRole())) continue;
        pending.retired=true;
        coop::logLine("[xfer] RETIRE awaiting complete host actor resnapshot; native grant reserved");
    }
}

void Replicator::applyXferAcks(GameWorld* gw, u32 localId) {
    if (receivedXferAcks_.empty() && xferOut_.empty()) return;
    std::deque<InboundInvXferAck> got; got.swap(receivedXferAcks_);
    for (std::deque<InboundInvXferAck>::iterator it=got.begin();it!=got.end();++it) {
        const InvXferAckPacket& a=it->pkt;
        if (a.xferOwnerId != localId) continue;
        if (a.operation==INV_OP_WORLD_PICKUP) {
            std::map<TransferId,WorldPickup>::iterator pending=worldPickups_.find(
                inventory_transaction::operationId(a.xferOwnerId,a.xferId,a.worldToken,a.worldLoadId));
            if (!isHostRole() && a.ownerId==0 && nativeValueValid(a) &&
                pending!=worldPickups_.end() && !pending->second.verdict &&
                inventory_transaction::worldPickupAckMatches(pending->second.request,a)) {
                pending->second.verdict=true;pending->second.rejected=a.applied==0;
                pending->second.checkpoint=a.worldCheckpoint;
                pending->second.sourceEpoch=a.worldEpoch;pending->second.sourceDigest=a.worldDigest;
                traceEnvironmentPickupStage(pending->second.request,a.applied?"accepted_verdict_received":"rejected_verdict_received",
                    a.worldCheckpoint,pending->second.actor);
            }
            continue;
        }
        std::map<u32,XferOut>::iterator o=xferOut_.find(a.xferId);
        if (o==xferOut_.end() || o->second.answered) continue;
        XferOut& x=o->second;
        if (x.peerId == MAX_PLAYERS) {
            // A trade can precede the peer's first periodic inventory publication.
            // Its authority snapshot is ingested atomically with the verdict.
            std::map<Key,InvRecv>::const_iterator authority =
                invRecv_.find(x.srcPeer ? x.src : x.dst);
            if (authority != invRecv_.end()) x.peerId = authority->second.ownerId;
        }
        if (a.ownerId != x.peerId) continue;
        if (x.retired) continue;
        if (a.operation!=x.operation || a.requested!=x.qty) continue;
        x.answered=true;
        x.appliedQty = a.applied < x.qty ? a.applied : x.qty;
        x.rollbackQty=(x.operation==1 || x.operation==2) ? 0 : x.qty-x.appliedQty;
        if (a.applied && a.contentsPresent && x.bagItem) {
            x.canonicalBag.swap(it->contents);
            x.hasCanonicalBag = true;
        }
        char b[200]; _snprintf(b,sizeof(b)-1,
            "[xfer] ACK id=%u from=%u applied=%u/%d rollback=%d sid='%s'",
            a.xferId,a.ownerId,(unsigned)a.applied,x.qty,x.rollbackQty,x.key.first.c_str());
        b[sizeof(b)-1]='\0'; coop::logLine(b);
    }
    for (std::map<u32,XferOut>::iterator it=xferOut_.begin();it!=xferOut_.end();) {
        XferOut& x=it->second;
        if (x.retired || !x.answered) { ++it; continue; }
        if (x.operation==1 || x.operation==2) {
            // There was no optimistic commerce mutation on JOIN. HOST endpoint
            // snapshots, not a second item grant or wallet delta, commit it.
            xferOut_.erase(it++); continue;
        }
        unsigned int source[5],destination[5];
        if ((resolveInvLocalHand(x.src,source) && wdPendingDrop(keyForInvLocalHand(source))) ||
            (resolveInvLocalHand(x.dst,destination) && wdPendingDrop(keyForInvLocalHand(destination)))) {
            ++it; continue;
        }
        if (x.hasCanonicalBag) {
            if (!engine::applyTransferredBagContents(gw, x.bagItem, x.canonicalBag)) { ++it; continue; }
            x.hasCanonicalBag = false;
        }
        if (x.rollbackQty > 0) {
            unsigned int src[5],dst[5];
            if (!resolveInvLocalHand(x.src,src) || !resolveInvLocalHand(x.dst,dst)) { ++it; continue; }
            int undone=engine::moveItemBetweenContainers(gw,dst,src,x.key.first.c_str(),
                x.key.second,x.rollbackQty,true,0,0,x.bagItem,false);
            if (undone > 0) {
                if (x.srcPeer) releaseXferLatch(x.src,x.key,+undone);
                if (x.dstPeer) releaseXferLatch(x.dst,x.key,-undone);
                x.rollbackQty-=undone;
            }
            if (x.rollbackQty > 0) { ++it; continue; }
        }
        // The owner's canonical snapshot was ingested with this verdict. Release only
        // this intent; another pending move on the same endpoint keeps its own latch.
        if (x.srcPeer) {
            releaseXferLatch(x.src, x.key, +x.appliedQty);
            std::map<Key, InvRecv>::iterator r = invRecv_.find(x.src);
            if (r != invRecv_.end()) r->second.dirty = true;
        }
        if (x.dstPeer) {
            releaseXferLatch(x.dst, x.key, -x.appliedQty);
            std::map<Key, InvRecv>::iterator r = invRecv_.find(x.dst);
            if (r != invRecv_.end()) r->second.dirty = true;
        }
        engine::finishItemTransfer(x.verdictToken);
        xferOut_.erase(it++);
    }
}

// Undo one intent's contribution to a latch. `delta` is the inverse of what
// detectAndPublishTransfers added, so a lone intent lands the latch back on
// zero and it is erased; a second, still-unanswered intent on the same
// container and item leaves its own contribution behind to be cleared by its
// own verdict. Only an authenticated verdict or a complete reconnect actor
// checkpoint discharges an unresolved native reservation; elapsed time cannot.
void Replicator::releaseXferLatch(const Key& k, const XKey& key, int delta) {
    std::map<Key, std::map<XKey, XferLatch> >::iterator lt = xferLatch_.find(k);
    if (lt == xferLatch_.end()) return;
    std::map<XKey, XferLatch>::iterator le = lt->second.find(key);
    if (le == lt->second.end()) return;
    le->second.delta += delta;
    if (le->second.delta == 0) lt->second.erase(le);
    if (lt->second.empty()) xferLatch_.erase(lt);
}


} // namespace coop

#include "EnvironmentItemsSync.h"
#include "../game/EngineProcedural.h"
#include "../game/NativeEnvironmentRootState.h"
#include "../net/NetLink.h"
#include "../core/Inbound.h"
#include "../CoopLog.h"
#include <windows.h>
#include <cstdio>
#include <set>
namespace coop {
namespace {
void trace(const char* event,const EnvironmentItemPacket& p) {
    char b[384];_snprintf(b,sizeof(b)-1,
        "[environment] %s owner=%u target=%u world=%I64u load=%u region=%d,%d epoch=%u count=%u digest=%08x scope=%u",
        event,p.ownerId,p.targetId,p.worldToken,p.loadId,p.regionX,p.regionZ,p.epoch,p.count,p.digest,p.scopeId);
    b[sizeof(b)-1]=0;logLine(b);
}
#ifdef KENSHICOOP_HARNESS
void traceReconcileBlock(const char* reason,i32 x,i32 z,u32 epoch,
        const EnvironmentItemObject& object,unsigned matches,unsigned nativeCount) {
    const unsigned category=object.loadedSource.present?0:1;
    static DWORD last[2]={0,0};const DWORD now=GetTickCount();
    if (last[category] && now-last[category]<5000) return;
    last[category]=now;
    const char* source=object.loadedSource.present?object.loadedSource.source:object.group.source;
    const char* instance=object.loadedSource.present?object.loadedSource.instance:object.group.instance;
    char b[768];_snprintf(b,sizeof(b)-1,
        "[environment] RECONCILE-BLOCK observeOnly=1 reason=%s region=%d,%d epoch=%u object=%I64u loadedSource=%u matches=%u nativeCount=%u source='%.127s' instance='%.127s' sid='%.127s' admission=unchanged",
        reason,x,z,epoch,object.id,object.loadedSource.present,matches,nativeCount,source,instance,object.item.stringID);
    b[sizeof(b)-1]=0;logLine(b);
}
// Separate from the existing category throttle: one silent exit must not hide
// another region/stage. Only already-owned descriptors are read, never native objects.
void traceReconcileExit(const char* stage,i32 x,i32 z,u32 epoch,
        const EnvironmentItemObject* wanted,const engine::EnvironmentNativeRow* native,
        const unsigned int* prior,unsigned nativeCount,unsigned wantedCount) {
    struct Slot { const char* stage;i32 x,z;u32 epoch;DWORD last;unsigned events; };
    static Slot slots[128]={};static unsigned count=0;
    unsigned slot=0;
    for (;slot<count;++slot)
        if (slots[slot].x==x && slots[slot].z==z && slots[slot].epoch==epoch &&
            !strcmp(slots[slot].stage,stage)) break;
    if (slot==count) {
        if (count==128) return;
        slots[count].stage=stage;slots[count].x=x;slots[count].z=z;slots[count].epoch=epoch;++count;
    }
    Slot& gate=slots[slot];const DWORD now=GetTickCount();
    if (gate.events>=2 || (gate.last && now-gate.last<5000)) return;
    gate.last=now;++gate.events;
    static const unsigned int empty[5]={0};
    const unsigned int* hand=native?native->hand:empty;
    const unsigned int* group=native?native->groupSource.groupHand:empty;
    const unsigned int* witness=native?native->loadedWitness.hand:empty;
    if (!prior) prior=empty;
    char b[1024];_snprintf(b,sizeof(b)-1,
        "[environment] RECONCILE-EXIT observeOnly=1 stage=%s region=%d,%d epoch=%u event=%u eventCap=2 slotCap=128 rateMs=5000 wanted=%I64u wantedPresent=%u nativePresent=%u nativeCount=%u wantedCount=%u priorHand=%u,%u,%u,%u,%u nativeHand=%u,%u,%u,%u,%u groupHand=%u,%u,%u,%u,%u witnessHand=%u,%u,%u,%u,%u descriptorBytes=%u admission=unchanged ack=0",
        stage,x,z,epoch,gate.events,wanted?wanted->id:0,wanted?1u:0u,native?1u:0u,nativeCount,wantedCount,
        prior[0],prior[1],prior[2],prior[3],prior[4],hand[0],hand[1],hand[2],hand[3],hand[4],
        group[0],group[1],group[2],group[3],group[4],witness[0],witness[1],witness[2],witness[3],witness[4],
        (unsigned)sizeof(EnvironmentItemObject));
    b[sizeof(b)-1]=0;logLine(b);
    // Exact packed descriptor bytes, not another fuzzy comparison. Equal chunks
    // are omitted; a missing side is explicitly absent, not an all-zero object.
    static const char hex[]="0123456789abcdef";
    const unsigned char* a=wanted?reinterpret_cast<const unsigned char*>(wanted):0;
    const unsigned char* n=native?reinterpret_cast<const unsigned char*>(&native->object):0;
    for (unsigned offset=0;offset<sizeof(EnvironmentItemObject) && (a || n);offset+=64) {
        const unsigned remaining=(unsigned)sizeof(EnvironmentItemObject)-offset;
        const unsigned bytes=remaining<64?remaining:64;
        if (a && n && !memcmp(a+offset,n+offset,bytes)) continue;
        char ah[129]={0},nh[129]={0};
        for (unsigned j=0;j<bytes;++j) {
            if (a) { ah[j*2]=hex[a[offset+j]>>4];ah[j*2+1]=hex[a[offset+j]&15]; }
            if (n) { nh[j*2]=hex[n[offset+j]>>4];nh[j*2+1]=hex[n[offset+j]&15]; }
        }
        _snprintf(b,sizeof(b)-1,
            "[environment] RECONCILE-DIFF observeOnly=1 stage=%s region=%d,%d epoch=%u event=%u offset=%u bytes=%u wantedHex=%s nativeHex=%s encoding=packed_EnvironmentItemObject admission=unchanged ack=0",
            stage,x,z,epoch,gate.events,offset,bytes,a?ah:"absent",n?nh:"absent");
        b[sizeof(b)-1]=0;logLine(b);
    }
}
#endif
bool sameSet(const environment::Objects& a,const environment::Objects& b) {
    if (a.size()!=b.size()) return false;
    for (environment::Objects::const_iterator it=a.begin();it!=a.end();++it) {
        environment::Objects::const_iterator other=b.find(it->first);
        if (other==b.end() || !environment::same(it->second,other->second)) return false;
    }
    return true;
}
bool runtimePickupCurrent(GameWorld* gw,const engine::EnvironmentNativeRow& source,u64 world,u32 load) {
    const environment::RuntimeProceduralWitness& witness=source.runtimeWitness;
    return environment::runtimePickupSource(source.object) && witness.object && witness.birthRevision &&
        witness.worldToken==world && witness.load==load && witness.environmentGeneration &&
        witness.identityGeneration==engine::groundItemIdentityGeneration() &&
        !memcmp(witness.hand,source.hand,sizeof(source.hand)) &&
        engine::environmentPickupSourceCurrent(gw,source);
}
bool pendingRuntimeHistory(const environment::PickupHistorySnapshot& history,
        const std::map<u64,InvXferPacket>& grants) {
    if (!history.complete()) return false;
    bool runtime=false;
    for (environment::Objects::const_iterator row=history.rows().begin();row!=history.rows().end();++row)
        if (environment::runtimePickupSource(row->second)) { runtime=true;break; }
    if (!runtime) return false;
    const u32 checksum=environment::digest(history.rows());
    // One region reservation owns a consumption until its source-absent epoch
    // is published and acknowledged. One matching grant retires this assembly;
    // unrelated rows removed by HOST/NPC behavior never need their own grants.
    for (std::map<u64,InvXferPacket>::const_iterator grant=grants.begin();grant!=grants.end();++grant) {
        if (grant->second.sourceRevision!=history.epoch() || grant->second.worldDigest!=checksum) continue;
        const environment::Objects::const_iterator source=history.rows().find(grant->first);
        if (source!=history.rows().end() && environment::relocatablePickupSource(source->second)) return false;
    }
    return true; // Deletion veto only; a HISTORY catalogue is never a native grant.
}
ProceduralPacket scopeControl(const EnvironmentItemPacket& p) {
    ProceduralPacket out;memset(&out,0,sizeof(out));out.type=PKT_PROCEDURAL;
    out.worldToken=p.worldToken;out.loadId=p.loadId;out.regionX=p.regionX;out.regionZ=p.regionZ;out.count=p.count;
    out.scopeId=p.scopeId;out.digest=p.digest;
    out.operation=p.operation==ENV_REQUEST?PROC_REQUEST:p.operation==ENV_RETIRE?PROC_RETIRE:PROC_SCOPE_COMMIT;
    return out;
}
}
EnvironmentItemsSync::EnvironmentItemsSync():controlDrainRevision_(0),pickupPublisher_(0),pickupPublisherContext_(0) { reset(); }
void EnvironmentItemsSync::reset() {
    regions_.clear();world_=nextId_=0;load_=owner_=lastScan_=0;host_=complete_=committed_=false;
    nativeWorld_=0;
    nativeCensus_.reset();
    groupCensus_.world=0;groupCensus_.identityGeneration=0;
    groupCensus_.census.reset();groupCensus_.rows.clear();
    memset(peerLoads_,0,sizeof(peerLoads_));
    for (unsigned i=0;i<MAX_PLAYERS;++i) scopes_[i].reset(0,0);
    // A new global load resets ENV immediately after its bootstrap alias seal.
    // Native teardown/null scope revoke aliases; this logical reset preserves them.
    engine::setEnvironmentJoin(false,true);
}
void EnvironmentItemsSync::retirePeer(u32 peer) {
    if (peer>=MAX_PLAYERS) return;
    peerLoads_[peer]=0;scopes_[peer].reset(0,0);
    for (std::map<Key,Region>::iterator it=regions_.begin();it!=regions_.end();++it)
        it->second.requested[peer]=it->second.acknowledged[peer]=it->second.requestedScope[peer]=0;
}
EnvironmentItemPacket EnvironmentItemsSync::control(const Key& k,u8 op,u32 epoch,u32 load,u32 target) const {
    EnvironmentItemPacket p;memset(&p,0,sizeof(p));p.type=PKT_ENVIRONMENT_ITEMS;p.operation=op;
    p.ownerId=owner_;p.targetId=target;p.worldToken=world_;p.loadId=load;p.regionX=k.first;p.regionZ=k.second;p.epoch=epoch;
    std::map<Key,Region>::const_iterator region=regions_.find(k);
    if (region!=regions_.end()) p.scopeId=region->second.scopeId;
    return p;
}
bool EnvironmentItemsSync::captureHost(GameWorld* gw,const Key& k,Region& r,const engine::EnvironmentGroupCensus& groups) {
    r.complete=r.ready=false;r.nativeCensus.reset();
    engine::setEnvironmentRegionReady(k.first,k.second,0);
    std::vector<engine::EnvironmentNativeRow> native;
    if (!engine::captureEnvironmentItems(gw,k.first,k.second,native,&r.nativeCensus,&groups,true)) return false;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    engine::traceNativeEmptyNestSnapshots(gw,groups);
#endif
    environment::Objects observed;std::map<u64,Hand> bindings;std::set<u64> used;
    int protectedRemap=-1;
    for (unsigned i=0;i<native.size();++i) {
        u64 id=0;
        if (native[i].object.loadedSource.present) {
            // A live native binding survives ordinary state changes. Across a
            // native reload, UIDs may be permuted: retain identity only through
            // the same complete read-only association used by JOIN and pickup.
            for (std::map<u64,Hand>::const_iterator it=r.bindings.begin();it!=r.bindings.end();++it)
                if (!memcmp(it->second.value,native[i].hand,sizeof(it->second.value))) {
                    environment::Objects::const_iterator old=r.objects.find(it->first);
                    if (old!=r.objects.end() && old->second.loadedSource.present &&
                        !strcmp(old->second.item.stringID,native[i].object.item.stringID)) id=it->first;
                    break;
                }
            if (!id) {
                const EnvironmentItemObject* prior=environment::uniqueProtectedLoadedHost(r.objects,native[i].object);
                if (!prior) prior=environment::uniqueProtectedLoadedHost(r.objects,native[i].object,true);
                if (prior && environment::protectedLoadedCensusIndex(r.objects,native,*prior,protectedRemap)==i)
                    id=prior->id;
            }
        } else if (native[i].object.group.present) {
            for (environment::Objects::const_iterator it=r.objects.begin();it!=r.objects.end();++it)
                if (environment::sameGroupKey(it->second.group,native[i].object.group)) { id=it->first;break; }
        } else {
            for (std::map<u64,Hand>::const_iterator it=r.bindings.begin();it!=r.bindings.end();++it)
                if (!memcmp(it->second.value,native[i].hand,20)) { id=it->first;break; }
            if (!id && !environment::runtimePickupSource(native[i].object)) {
                for (environment::Objects::const_iterator it=r.objects.begin();it!=r.objects.end();++it)
                    if (!used.count(it->first) && environment::sameNative(it->second,native[i].object)) { id=it->first;break; }
            }
        }
        if (!id) { if (++nextId_==0) { r.complete=r.ready=false;return false; } id=nextId_; }
        if (used.count(id)) { r.complete=r.ready=false;return false; }
        used.insert(id);native[i].object.id=id;observed[id]=native[i].object;
        Hand h;memcpy(h.value,native[i].hand,20);bindings[id]=h;
    }
    const u32 checksum=environment::digest(observed);if (!checksum) return false;
    if (!r.epoch || !sameSet(r.objects,observed)) {
        if (++r.epoch==0) { r.complete=r.ready=false;return false; }
        r.objects.swap(observed);memset(r.acknowledged,0,sizeof(r.acknowledged));r.lastSend=0;
        EnvironmentItemPacket p=control(k,ENV_END,r.epoch,load_,owner_);p.count=(u32)r.objects.size();p.digest=checksum;trace("HOST-CATALOG",p);
    }
    r.bindings.swap(bindings);
    r.nativeCensus.finish(true,engine::environmentOriginRevision());
    r.complete=r.ready=r.nativeCensus.current(engine::environmentOriginRevision());
    engine::setEnvironmentRegionReady(k.first,k.second,r.ready?&r.nativeCensus:0);return r.ready;
}
bool EnvironmentItemsSync::send(NetLink& net,const Key& k,Region& r,u32 peer) {
    if (!engine::environmentRegionReady(k.first,k.second) ||
        !environment::reconciledCensusCurrent(r.complete,r.ready,r.nativeCensus,engine::environmentOriginRevision())) return false;
    // Queue exact grants and immutable HISTORY before the source-absent CURRENT
    // catalogue. The callback also captures fresh complete actor truth.
    if (pickupPublisher_ && !pickupPublisher_(pickupPublisherContext_,net,k.first,k.second,
        peer,r.requested[peer],r.requestedScope[peer])) return false;
    EnvironmentItemPacket p=control(k,ENV_BEGIN,r.epoch,r.requested[peer],peer);
    p.scopeId=r.requestedScope[peer];
    p.count=(u32)r.objects.size();p.digest=environment::digest(r.objects);if (!p.digest) return false;
    if (!net.queueEnvironment(p)) return false;
    p.operation=ENV_ROW;
    for (environment::Objects::const_iterator it=r.objects.begin();it!=r.objects.end();++it) { p.object=it->second;if (!net.queueEnvironment(p)) return false; }
    memset(&p.object,0,sizeof(p.object));p.operation=ENV_END;
    if (!net.queueEnvironment(p)) return false;
    trace("SEND-END",p);return true;
}
#ifdef KENSHICOOP_HARNESS
void EnvironmentItemsSync::tracePendingGroups(const char* phase,const Key& k,Region& r,unsigned before) {
    if (!before || r.pendingTraceRows>=16) return;
    const DWORD now=GetTickCount();
    if (r.lastPendingTrace && now-r.lastPendingTrace<5000) return;
    r.lastPendingTrace=now;++r.pendingTraceRows;
    const PendingGroup* operation=r.pendingGroups.empty()?0:&r.pendingGroups.begin()->second;
    const EnvironmentItemObject* latest=0;
    if (operation && r.snapshot.complete()) {
        environment::Objects::const_iterator found=r.snapshot.rows().find(operation->wanted.id);
        if (found!=r.snapshot.rows().end()) latest=&found->second;
    }
    char b[1024];_snprintf(b,sizeof(b)-1,
        "[environment] PENDING-GROUP observeOnly=1 phase=%s world=%I64u load=%u region=%d,%d scope=%u snapshotEpoch=%u snapshotComplete=%u globalComplete=%u regionComplete=%u loaded=%u retiring=%u before=%u remaining=%u object=%I64u wantedOccupied=%u wantedRespawn=%.9g latestPresent=%u latestOccupied=%u latestRespawn=%.9g source='%.127s' instance='%.127s' event=%u cap=16 admission=unchanged ack=0",
        phase,world_,load_,k.first,k.second,r.scopeId,r.snapshot.epoch(),r.snapshot.complete()?1u:0u,
        complete_?1u:0u,r.complete?1u:0u,r.loaded?1u:0u,r.retiring?1u:0u,before,(unsigned)r.pendingGroups.size(),
        operation?operation->wanted.id:0,operation?(unsigned)operation->wanted.group.occupied:0u,
        operation?operation->wanted.group.respawnTime:0.0f,latest?1u:0u,latest?(unsigned)latest->group.occupied:0u,
        latest?latest->group.respawnTime:0.0f,operation?operation->local.groupSource.sourceName:"",
        operation?operation->local.groupSource.instanceID:"",r.pendingTraceRows);
    b[sizeof(b)-1]=0;logLine(b);
}
#endif
#ifdef KENSHICOOP_HARNESS
#define ENV_RECONCILE_EXIT(stage,target,row,count) do { \
    const EnvironmentItemObject* traceWanted=(target); \
    const std::map<u64,Hand>::const_iterator tracePrior=traceWanted?r.bindings.find(traceWanted->id):r.bindings.end(); \
    traceReconcileExit(stage,k.first,k.second,r.snapshot.epoch(),traceWanted,row, \
        tracePrior==r.bindings.end()?0:tracePrior->second.value,count,(unsigned)r.snapshot.rows().size()); \
    return false; \
} while (0)
#else
#define ENV_RECONCILE_EXIT(stage,target,row,count) return false
#endif
bool EnvironmentItemsSync::reconcile(GameWorld* gw,const Key& k,Region& r,const engine::EnvironmentGroupCensus& groupCensus) {
    r.complete=false;r.nativeCensus.reset();
    engine::setEnvironmentRegionReady(k.first,k.second,0);
    // Finish only the exact already-authorized operation while its normal
    // retirement/materialization is pending. A newer BEGIN cannot rewrite it.
    bool pending=false;
#ifdef KENSHICOOP_HARNESS
    const unsigned pendingBefore=(unsigned)r.pendingGroups.size();
#endif
    for (std::map<u64,PendingGroup>::iterator it=r.pendingGroups.begin();it!=r.pendingGroups.end();) {
        if (!engine::nativeEnvironmentGroupMutationUnresolved(gw,it->second.local.groupSource)) {
            r.pendingGroups.erase(it++);continue;
        }
        // Unknown/failed native state blocks proof, but is not permission to
        // start an old request. Only a positively pending operation may poll.
        if (!engine::nativeEnvironmentGroupChildPending(it->second.local.groupSource)) {
            pending=true;++it;continue;
        }
        Hand result;
        if (!engine::reconcileEnvironmentGroup(gw,it->second.local,it->second.wanted,result.value)) {
            if (engine::nativeEnvironmentGroupMutationUnresolved(gw,it->second.local.groupSource)) {
                pending=true;++it;
            } else r.pendingGroups.erase(it++);
        } else {
            r.bindings[it->first]=result;r.pendingGroups.erase(it++);
        }
    }
#ifdef KENSHICOOP_HARNESS
    tracePendingGroups("retried",k,r,pendingBefore);
#endif
    if (pending || !r.snapshot.complete())
        ENV_RECONCILE_EXIT(pending?"pending_retry":"snapshot_incomplete",
            pending?&r.pendingGroups.begin()->second.wanted:0,
            pending?&r.pendingGroups.begin()->second.local:0,0);
    const environment::Objects& wanted=r.snapshot.rows();
    std::vector<engine::EnvironmentNativeRow> native;
    procedural::NativeCensusFence captured;
    if (!engine::captureEnvironmentItems(gw,k.first,k.second,native,&captured,&groupCensus,false))
        ENV_RECONCILE_EXIT("capture_before",0,0,(unsigned)native.size());
    std::vector<bool> used(native.size(),false);
    std::map<u64,Hand> bound;
    // This read-only association lives for this synchronous world/load/region/
    // scope/snapshot capture only. Never reuse it across updates or epochs.
    // Keep native[] immutable, including its actual local saved-source UID.
    std::map<u64,unsigned> protectedLoaded;
    const u64 bindingWorld=world_;const u32 bindingLoad=load_,bindingScope=r.scopeId,bindingEpoch=r.snapshot.epoch();
    const unsigned bindingGeneration=engine::groundItemIdentityGeneration();
    std::vector<EnvironmentItemObject> create;
    std::vector<std::pair<unsigned,const EnvironmentItemObject*> > groups;
    // Reserve established CURRENT runtime hands before descriptor fallback.
    // Identical unbound rows must not steal another object's physical source;
    // a still-present contradictory source is not permission to replace it.
    for (environment::Objects::const_iterator it=wanted.begin();it!=wanted.end();++it) {
        if (!environment::runtimePickupSource(it->second)) continue;
        const std::map<u64,Hand>::const_iterator prior=r.bindings.find(it->first);
        if (prior==r.bindings.end()) continue;
        unsigned found=(unsigned)native.size(),matches=0;
        for (unsigned j=0;j<native.size();++j)
            if (!memcmp(prior->second.value,native[j].hand,sizeof(native[j].hand))) { found=j;++matches; }
        if (!matches) continue;
        if (matches!=1 || used[found] || !environment::runtimePickupSource(native[found].object) ||
            !environment::sameNative(it->second,native[found].object))
            ENV_RECONCILE_EXIT("current_runtime_prior_conflict",&it->second,
                found<native.size()?&native[found]:0,(unsigned)native.size());
        bound[it->first]=prior->second;used[found]=true;
    }
    int protectedRemap=-1;
    for (environment::Objects::const_iterator it=wanted.begin();it!=wanted.end();++it) {
        unsigned found=(unsigned)native.size();
        std::map<u64,Hand>::const_iterator prior=r.bindings.find(it->first);
        // A completed local pickup must not be refilled by its old occupied
        // snapshot. The authoritative empty slot can still be reconciled.
        if ((!it->second.group.present || it->second.group.occupied) &&
            prior!=r.bindings.end() && engine::environmentItemExcluded(prior->second.value))
            ENV_RECONCILE_EXIT("excluded_prior_binding",&it->second,0,(unsigned)native.size());
        if (bound.count(it->first)) continue;
        if (it->second.loadedSource.present) {
            found=environment::protectedLoadedCensusIndex(wanted,native,it->second,protectedRemap);
            const unsigned matches=found<native.size()?1u:0u;
            if (matches!=1 || used[found] ||
                memcmp(native[found].hand,native[found].loadedWitness.hand,sizeof(native[found].hand)) ||
                !environment::protectedLoadedReadbackCurrent(native[found].loadedWitness,
                    native[found].loadedWitness,bindingGeneration,engine::nativeLoadedWorldItemSourceRevision())) {
                // Mutation has a stricter identity rule than read-only matching:
                // exactly one actual saved key in BOTH planes, never UID/SID/
                // position fallback. Preserve every raw descriptor and witness.
                unsigned exact=(unsigned)native.size(),nativeKeys=0,hostKeys=0;
                for (unsigned j=0;j<native.size();++j)
                    if (environment::sameLoadedKey(it->second.loadedSource,native[j].object.loadedSource)) {
                        exact=j;++nativeKeys;
                    }
                for (environment::Objects::const_iterator host=wanted.begin();host!=wanted.end();++host)
                    if (environment::sameLoadedKey(it->second.loadedSource,host->second.loadedSource)) ++hostKeys;
                if (!matches && nativeKeys==1 && hostKeys==1 && !used[exact] &&
                    environment::protectedLoadedFixedPositionRepair(it->second,native[exact].object)) {
                    const engine::EnvironmentNativeRow& candidate=native[exact];
                    bool conflict=prior!=r.bindings.end() &&
                        memcmp(prior->second.value,candidate.hand,sizeof(candidate.hand));
                    for (std::map<u64,Hand>::const_iterator binding=r.bindings.begin();binding!=r.bindings.end();++binding)
                        if (binding->first!=it->first &&
                            !memcmp(binding->second.value,candidate.hand,sizeof(candidate.hand))) conflict=true;
                    // Distinct saved keys may have identical physical state.
                    // Exact key uniqueness above, not pose equality, authorizes this repair.
                    for (unsigned j=0;j<native.size();++j)
                        if (j!=exact && (!memcmp(native[j].hand,candidate.hand,sizeof(candidate.hand)) ||
                            (candidate.loadedWitness.sourceRecordToken &&
                             native[j].loadedWitness.sourceRecordToken==candidate.loadedWitness.sourceRecordToken)))
                            conflict=true;
                    if (!conflict && world_==bindingWorld && load_==bindingLoad &&
                        r.scopeId==bindingScope && r.snapshot.epoch()==bindingEpoch &&
                        r.snapshot.complete() && r.loaded && !r.retiring &&
                        bindingWorld && bindingLoad && bindingScope && bindingEpoch &&
                        bindingGeneration==engine::groundItemIdentityGeneration() &&
                        captured.current(engine::environmentOriginRevision()) &&
                        engine::repairEnvironmentLoadedFixedPosition(gw,bindingWorld,bindingLoad,
                            k.first,k.second,candidate,it->second,captured))
                        ENV_RECONCILE_EXIT("protected_loaded_fixed_repaired_recensus",
                            &it->second,&candidate,(unsigned)native.size());
                    // A failed post-readback may still have changed native state.
                    // Either way this mismatch cannot bind or ACK this capture.
                }
#ifdef KENSHICOOP_HARNESS
                const engine::EnvironmentNativeRow* diagnostic=found<native.size()?&native[found]:0;
                // Contradictory exact keys remain blocked; expose their bytes only.
                if (!diagnostic)
                    for (unsigned j=0;j<native.size();++j)
                        if (environment::sameLoadedKey(it->second.loadedSource,native[j].object.loadedSource)) {
                            diagnostic=&native[j];break;
                        }
                traceReconcileBlock("protected_loaded_state",k.first,k.second,r.snapshot.epoch(),
                    it->second,matches,(unsigned)native.size());
#endif
                ENV_RECONCILE_EXIT("protected_loaded_state",&it->second,
                    diagnostic,(unsigned)native.size());
            }
            Hand h;memcpy(h.value,native[found].hand,20);
            protectedLoaded[it->first]=found;
            bound[it->first]=h;used[found]=true;continue;
        }
        if (it->second.group.present) {
            for (unsigned j=0;j<native.size();++j)
                if (!used[j] && environment::sameGroupKey(it->second.group,native[j].object.group)) { found=j;break; }
            // Keep live/anchor preflight for every slot. Exact matches reuse the
            // complete same-update native census, never an earlier update.
            const bool groupChange=found!=native.size() &&
                !environment::sameNative(it->second,native[found].object);
            if (found==native.size() ||
                !engine::environmentPreflightGroup(gw,native[found],it->second,groupCensus)) {
#ifdef KENSHICOOP_HARNESS
                traceReconcileBlock("native_group_preflight",k.first,k.second,r.snapshot.epoch(),
                    it->second,found==native.size()?0u:1u,(unsigned)native.size());
#endif
                ENV_RECONCILE_EXIT("native_group_preflight",&it->second,
                    found<native.size()?&native[found]:0,(unsigned)native.size());
            }
            if (groupChange)
                groups.push_back(std::make_pair(found,&it->second));
        } else {
            if (prior!=r.bindings.end()) for (unsigned j=0;j<native.size();++j)
                if (!used[j] && !native[j].object.loadedSource.present &&
                    !memcmp(prior->second.value,native[j].hand,20) &&
                    environment::sameNative(it->second,native[j].object)) { found=j;break; }
#ifdef KENSHICOOP_HARNESS
            if (prior!=r.bindings.end() && found==native.size()) {
                const engine::EnvironmentNativeRow* previous=0;
                for (unsigned j=0;j<native.size();++j)
                    if (!memcmp(prior->second.value,native[j].hand,20)) { previous=&native[j];break; }
                traceReconcileExit("standalone_prior_mismatch",k.first,k.second,r.snapshot.epoch(),
                    &it->second,previous,prior->second.value,(unsigned)native.size(),(unsigned)wanted.size());
            }
#endif
            if (found==native.size()) for (unsigned j=0;j<native.size();++j)
                if (!used[j] && !native[j].object.loadedSource.present &&
                    environment::sameNative(it->second,native[j].object)) { found=j;break; }
        }
        if (found!=native.size()) {
            Hand h;memcpy(h.value,native[found].hand,20);bound[it->first]=h;used[found]=true;
        } else {
#ifdef KENSHICOOP_HARNESS
            // A missing match is not a missing HOST row. Preserve that exact
            // packet descriptor before unused_native can stop preflight.
            // With one native row, show both sides without asserting identity.
            traceReconcileExit("wanted_no_native_match",k.first,k.second,r.snapshot.epoch(),
                &it->second,native.size()==1?&native[0]:0,
                prior==r.bindings.end()?0:prior->second.value,
                (unsigned)native.size(),(unsigned)wanted.size());
#endif
            create.push_back(it->second);
        }
    }
    // Retain each removed authoritative source independently of ordinary extras.
    // HISTORY and pre-control-drain associations veto deletion, never authorize
    // a pickup. Ambiguous descriptor matches retain every candidate.
    environment::Objects allowed;
    const bool historyAvailable=!r.replicaGrants.empty() && historicalPickupAllowed(k,r,allowed);
    std::vector<bool> historical(native.size(),false);
    bool historicalExtras=false,ordinaryExtras=false;
    for (unsigned j=0;j<native.size();++j) {
        if (used[j]) continue;
        if (native[j].object.loadedSource.present) historical[j]=true;
        // Exact CURRENT hands and authenticated/pre-control-drain historical
        // hands veto deletion even when a native descriptor contradicts them.
        for (std::map<u64,Hand>::const_iterator prior=r.bindings.begin();prior!=r.bindings.end();++prior) {
            if (memcmp(prior->second.value,native[j].hand,sizeof(native[j].hand))) continue;
            const environment::Objects::const_iterator current=wanted.find(prior->first);
            const environment::Objects::const_iterator retained=r.objects.find(prior->first);
            if ((current!=wanted.end() && environment::runtimePickupSource(current->second)) ||
                (retained!=r.objects.end() && environment::runtimePickupSource(retained->second) &&
                 (r.pickupControlsEpoch!=bindingEpoch || r.replicaGrants.count(prior->first))))
                historical[j]=true;
        }
        if (environment::runtimePickupSource(native[j].object)) {
            for (environment::Objects::const_iterator current=wanted.begin();current!=wanted.end();++current)
                if (environment::runtimePickupSource(current->second) &&
                    environment::sameNative(current->second,native[j].object)) { historical[j]=true;break; }
            if (r.pickupControlsEpoch!=bindingEpoch) {
                for (environment::Objects::const_iterator retained=r.objects.begin();retained!=r.objects.end();++retained)
                    if (!wanted.count(retained->first) && !r.bindings.count(retained->first) &&
                        environment::runtimePickupSource(retained->second) &&
                        environment::sameNative(retained->second,native[j].object)) { historical[j]=true;break; }
            }
            for (std::map<u32,environment::PickupHistorySnapshot>::const_iterator history=r.historyReceiving.begin();
                 history!=r.historyReceiving.end();++history) {
                if (!history->second.complete()) continue;
                const environment::Objects& rows=history->second.rows();
                for (environment::Objects::const_iterator source=rows.begin();source!=rows.end();++source)
                    if (!wanted.count(source->first) && environment::runtimePickupSource(source->second) &&
                        environment::sameNative(source->second,native[j].object)) { historical[j]=true;break; }
            }
            for (environment::Objects::const_iterator source=allowed.begin();historyAvailable && source!=allowed.end();++source)
                if (!wanted.count(source->first) && environment::runtimePickupSource(source->second) &&
                    environment::sameNative(source->second,native[j].object)) { historical[j]=true;break; }
        }
    }
    for (unsigned j=0;j<native.size();++j) {
        if (used[j]) continue;
        // Never retire a different descriptor through the same exact hand as a
        // CURRENT or historical source, including ambiguous late-observer rows.
        if (!historical[j]) for (unsigned source=0;source<native.size();++source)
            if ((used[source] || historical[source]) &&
                !memcmp(native[source].hand,native[j].hand,sizeof(native[j].hand))) {
                historical[j]=true;break;
            }
        if (historical[j]) historicalExtras=true;
        else ordinaryExtras=true;
    }
    // Missing CURRENT rows and unrelated extras cannot pass full historical
    // accounting. Repair only those independently CURRENT-authorized differences
    // first, then require a fresh complete capture before any history authority.
    const bool ordinaryRepair=historicalExtras && (!create.empty() || ordinaryExtras);
    // An absent native root is not permission to fabricate/destroy a building
    // placement. Every changed slot and each new standalone is preflighted.
    for (unsigned j=0;j<native.size();++j) if (!used[j] && !historical[j] &&
        (native[j].object.loadedSource.present || native[j].object.group.present ||
         !engine::environmentSafeToRemove(gw,native[j].hand)))
        ENV_RECONCILE_EXIT("unused_native",0,&native[j],(unsigned)native.size());
    for (unsigned j=0;j<create.size();++j) {
        unsigned int parent[5],owner[5],persistent[5];
        if (!engine::environmentPreflight(gw,create[j],parent,owner,persistent))
            ENV_RECONCILE_EXIT("create_preflight",&create[j],0,(unsigned)native.size());
    }
    if (historicalExtras && !ordinaryRepair) {
        if (!captured.current(engine::environmentOriginRevision()) ||
            engine::groundItemIdentityGeneration()!=bindingGeneration)
            ENV_RECONCILE_EXIT("historical_progress_stale",0,0,(unsigned)native.size());
        std::map<u64,unsigned> matched;
        if ((!historyAvailable && !historicalPickupAllowed(k,r,allowed)) ||
            !environment::accountPickupCensus(wanted,allowed,native,groups,matched))
            ENV_RECONCILE_EXIT("historical_progress_census",0,0,(unsigned)native.size());
        for (std::map<u64,unsigned>::const_iterator it=matched.begin();it!=matched.end();++it) {
            if (wanted.count(it->first)) continue;
            engine::EnvironmentNativeRow source=native[it->second];
            source.object=allowed.find(it->first)->second;
            if (environment::runtimePickupSource(source.object)
                ? !runtimePickupCurrent(gw,source,world_,load_) : !engine::environmentPickupSourceCurrent(gw,source))
                ENV_RECONCILE_EXIT("historical_progress_source",&source.object,&native[it->second],(unsigned)native.size());
        }
    }
    if (!captured.current(engine::environmentOriginRevision()) ||
        world_!=bindingWorld || load_!=bindingLoad || r.scopeId!=bindingScope ||
        !r.snapshot.complete() || r.snapshot.epoch()!=bindingEpoch ||
        engine::groundItemIdentityGeneration()!=bindingGeneration)
        ENV_RECONCILE_EXIT("before_census_stale",0,0,(unsigned)native.size());
    if (!ordinaryRepair) {
        // Independent source slots enter the ordinary native queue together. Pin
        // exact inputs only for unresolved native effects; a rejected start must
        // pass a new complete capture/preflight before it can be authorized again.
        unsigned deferredGroup=(unsigned)groups.size();
        for (unsigned j=0;j<groups.size();++j) {
            const EnvironmentItemObject& target=*groups[j].second;
            const engine::EnvironmentNativeRow& local=native[groups[j].first];
            Hand result;
            if (!engine::reconcileEnvironmentGroup(gw,local,target,result.value)) {
                if (engine::nativeEnvironmentGroupMutationUnresolved(gw,local.groupSource)) {
                    PendingGroup& operation=r.pendingGroups[target.id];
                    operation.local=local;operation.wanted=target;pending=true;
                } else if (deferredGroup==groups.size()) deferredGroup=j;
            } else bound[target.id]=result;
        }
        // Keep known granted native hands until their historical source leaves;
        // otherwise a later contradictory descriptor could look like an extra.
        if (historicalExtras)
            for (std::map<u64,Hand>::const_iterator prior=r.bindings.begin();prior!=r.bindings.end();++prior)
                if (!wanted.count(prior->first) && r.replicaGrants.count(prior->first))
                    bound.insert(*prior);
        r.bindings.swap(bound);
        if (pending) ENV_RECONCILE_EXIT("pending_started",&r.pendingGroups.begin()->second.wanted,
            &r.pendingGroups.begin()->second.local,(unsigned)native.size());
        if (deferredGroup<groups.size())
            ENV_RECONCILE_EXIT("group_unstarted_defer",groups[deferredGroup].second,
                &native[groups[deferredGroup].first],(unsigned)native.size());
        // Full CURRENT groups must be exact before a historical source can bind.
        // Only its native pickup, never reconciliation, may consume that source.
        if (historicalExtras)
            ENV_RECONCILE_EXIT("historical_sources_pending",0,0,(unsigned)native.size());
    }
    std::vector<Hand> minted;
    for (unsigned j=0;j<create.size();++j) {
        Hand h;
        if (!engine::spawnEnvironmentItem(gw,create[j],h.value)) {
            for (unsigned m=0;m<minted.size();++m) engine::removeEnvironmentItem(gw,minted[m].value);
            ENV_RECONCILE_EXIT("spawn_failed",&create[j],0,(unsigned)native.size());
        }
        minted.push_back(h);r.bindings[create[j].id]=h;
    }
    for (unsigned j=0;j<native.size();++j)
        if (!used[j] && !historical[j] && !engine::removeEnvironmentItem(gw,native[j].hand))
            ENV_RECONCILE_EXIT("remove_failed",0,&native[j],(unsigned)native.size());
    if (ordinaryRepair)
        ENV_RECONCILE_EXIT("historical_ordinary_recensus",0,0,(unsigned)native.size());
    std::vector<engine::EnvironmentNativeRow> after;
    // A read-only comparison can reuse this update's still-current group
    // census. Any native mutation requires a fresh full post-readback.
    const engine::EnvironmentGroupCensus* afterGroups=
        groups.empty() && create.empty() && native.size()==wanted.size()?&groupCensus:0;
    if (!engine::captureEnvironmentItems(gw,k.first,k.second,after,&r.nativeCensus,afterGroups,false) || after.size()!=wanted.size())
        ENV_RECONCILE_EXIT("capture_after_or_count",0,0,(unsigned)after.size());
    std::vector<bool> verified(after.size(),false);
    int afterProtectedRemap=-1;
    environment::Objects observed;
    for (environment::Objects::const_iterator it=wanted.begin();it!=wanted.end();++it) {
        if (it->second.loadedSource.present) {
            const std::map<u64,unsigned>::const_iterator binding=protectedLoaded.find(it->first);
            if (binding==protectedLoaded.end())
                ENV_RECONCILE_EXIT("protected_binding_missing",&it->second,0,(unsigned)after.size());
            const engine::EnvironmentNativeRow& before=native[binding->second];
            const unsigned found=environment::protectedLoadedCensusIndex(wanted,after,it->second,afterProtectedRemap);
            if (found>=after.size() || verified[found] ||
                memcmp(after[found].hand,after[found].loadedWitness.hand,sizeof(after[found].hand)))
                ENV_RECONCILE_EXIT("protected_after_association",&it->second,
                    found<after.size()?&after[found]:0,(unsigned)after.size());
            // Project ONLY the authenticated identity onto the actual fresh
            // native descriptor. Raw local provenance remains unchanged.
            EnvironmentItemObject canonical={};
            if (!environment::projectProtectedLoadedReadback(before.object,after[found].object,
                before.loadedWitness,after[found].loadedWitness,engine::groundItemIdentityGeneration(),
                engine::nativeLoadedWorldItemSourceRevision(),it->first,it->second.loadedSource,canonical) ||
                !environment::same(it->second,canonical))
                ENV_RECONCILE_EXIT("protected_after_projection",&it->second,&after[found],(unsigned)after.size());
            observed[it->first]=canonical;verified[found]=true;
            continue;
        }
        bool found=false;
        for (unsigned j=0;j<after.size();++j)
            if (!verified[j] && !after[j].object.loadedSource.present &&
                environment::sameNative(it->second,after[j].object)) {
                verified[j]=true;found=true;break;
            }
        if (!found) {
#ifdef KENSHICOOP_HARNESS
            const engine::EnvironmentNativeRow* candidate=0;
            const std::map<u64,Hand>::const_iterator prior=r.bindings.find(it->first);
            for (unsigned j=0;j<after.size();++j)
                if ((it->second.group.present && environment::sameGroupKey(it->second.group,after[j].object.group)) ||
                    (prior!=r.bindings.end() && !memcmp(prior->second.value,after[j].hand,20))) {
                    candidate=&after[j];break;
                }
#endif
            ENV_RECONCILE_EXIT("after_native_mismatch",&it->second,candidate,(unsigned)after.size());
        }
        // Preserve the existing native-rounding contract for nonloaded objects.
        observed[it->first]=it->second;
    }
    if (world_!=bindingWorld || load_!=bindingLoad || r.scopeId!=bindingScope ||
        !r.snapshot.complete() || r.snapshot.epoch()!=bindingEpoch ||
        engine::groundItemIdentityGeneration()!=bindingGeneration ||
        !sameSet(observed,wanted) || environment::digest(observed)!=r.snapshot.checksum())
        ENV_RECONCILE_EXIT("final_scope_or_digest",0,0,(unsigned)after.size());
    r.nativeCensus.finish(true,engine::environmentOriginRevision());
    if (!r.nativeCensus.current(engine::environmentOriginRevision()))
        ENV_RECONCILE_EXIT("final_census_stale",0,0,(unsigned)after.size());
    if (!engine::publishEnvironmentLoadedBindings(gw,bindingWorld,bindingLoad,k.first,k.second,
        bindingScope,bindingEpoch,after,observed,r.nativeCensus))
        ENV_RECONCILE_EXIT("publish_loaded_bindings",0,0,(unsigned)after.size());
    r.objects.swap(observed);r.epoch=bindingEpoch;r.complete=true;
    if (!r.nativeCensus.current(engine::environmentOriginRevision()))
        ENV_RECONCILE_EXIT("return_census_stale",0,0,(unsigned)after.size());
    return true;
}
#undef ENV_RECONCILE_EXIT
void EnvironmentItemsSync::update(GameWorld* gw,NetLink& net,Inbound& in,bool host,u32 owner,u64 world,u32 load,bool live) {
    if (!live || !gw || !world || !load || owner>=MAX_PLAYERS || !engine::environmentItemHooksReady()) {
        reset();engine::setEnvironmentLoadedSerialiseScope(0,false,0,0);return;
    }
    if (nativeWorld_!=gw || world_!=world || load_!=load || host_!=host || owner_!=owner) {
        reset();nativeWorld_=gw;world_=world;load_=load;host_=host;owner_=owner;engine::setEnvironmentJoin(!host,false);
        if (!host_) scopes_[0].reset(world_,load_);
    }
    engine::setEnvironmentLoadedSerialiseScope(gw,host,world,load);
    std::deque<EnvironmentItemPacket> incoming;in.drainEnvironment(incoming);
    const u32 now=GetTickCount();
    const u64 nativeRevision=engine::environmentOriginRevision();
    if (!nativeCensus_.current(nativeRevision)) {
        committed_=false;engine::clearEnvironmentRegionReadiness();
    }
    // Inventory/world mutations and loaded-set enumeration run on the game thread.
    const bool scan=!lastScan_ || now-lastScan_>=250;
    // Reuse allocated storage, never a previous update's observation.
    engine::EnvironmentGroupCensus& groupCensus=groupCensus_;
    groupCensus.world=0;groupCensus.identityGeneration=0;
    groupCensus.census.reset();groupCensus.rows.clear();
    if (scan && host_) engine::captureEnvironmentGroupCensus(gw,groupCensus);
    if (scan) {
        nativeCensus_.begin(nativeRevision);
        lastScan_=now;engine::ProceduralRegionRead loaded[256];bool complete=false;
        const unsigned n=engine::enumerateProceduralRegions(gw,loaded,256,&complete);
        complete_=complete && n>0 && n<256;
        std::set<Key> previouslyLoaded;
        for (std::map<Key,Region>::iterator it=regions_.begin();it!=regions_.end();++it) {
            if (it->second.loaded) previouslyLoaded.insert(it->first);
            it->second.loaded=false;
        }
        for (unsigned i=0;i<n && i<256;++i) {
            const Key k(loaded[i].x,loaded[i].z);Region& r=regions_[k];
            if (!previouslyLoaded.count(k) || r.sourceLoadEpoch!=loaded[i].sourceLoadEpoch) {
                if (r.scopeId==~u32(0)) {
                    complete_=false;r.ready=false;r.nativeCensus.reset();
                    engine::setEnvironmentRegionReady(k.first,k.second,0);continue;
                }
                ++r.scopeId;
                char line[320];_snprintf(line,sizeof(line)-1,
                    "[environment] REGION-INCARNATION role=%s region=%d,%d sourceLoadEpochBefore=%I64u sourceLoadEpochAfter=%I64u scope=%u",
                    host_?"HOST":"JOIN",k.first,k.second,r.sourceLoadEpoch,loaded[i].sourceLoadEpoch,r.scopeId);
                line[sizeof(line)-1]=0;logLine(line);
                r.sourceLoadEpoch=loaded[i].sourceLoadEpoch;
                engine::setEnvironmentRegionReady(k.first,k.second,0);
                r.snapshot.reset(world_,load_,k.first,k.second,r.scopeId);
                r.pickupControlsEpoch=0;
                r.pendingGroups.clear();
                r.bindings.clear();
                r.historyReceiving.clear();r.replicaGrants.clear();
                r.actorCheckpoints.clear();
                // A scope replacement cannot publish an unproven native pickup.
                // Retain its hold until Replicator cancels and certifies both planes.
                r.ready=false;r.nativeCensus.reset();r.lastRequest=0;committed_=false;
            }
            r.retiring=false;r.loaded=true;r.complete=loaded[i].complete;
            if (!r.complete) { r.ready=false;r.nativeCensus.reset();engine::setEnvironmentRegionReady(k.first,k.second,0); }
            else if (host_ && (!r.pickupId || r.pickupProven)) captureHost(gw,k,r,groupCensus);
        }
        for (std::map<Key,Region>::iterator it=regions_.begin();it!=regions_.end();++it) if (!it->second.loaded && previouslyLoaded.count(it->first)) {
            it->second.ready=it->second.complete=false;it->second.nativeCensus.reset();it->second.retiring=!host_;committed_=false;
            it->second.pendingGroups.clear();
            it->second.bindings.clear();
            engine::setEnvironmentRegionReady(it->first.first,it->first.second,0);
        }
    }
    for (std::deque<EnvironmentItemPacket>::const_iterator it=incoming.begin();it!=incoming.end();++it) {
        const EnvironmentItemPacket& p=*it;
        if (p.type!=PKT_ENVIRONMENT_ITEMS || p.worldToken!=world_ || p.targetId!=owner_ || p.ownerId>=MAX_PLAYERS || p.ownerId==owner_) continue;
        const Key k(p.regionX,p.regionZ);
        if (host_) {
            if (!p.loadId || p.loadId<peerLoads_[p.ownerId]) continue;
            if (p.loadId!=peerLoads_[p.ownerId]) {
                if (p.operation!=ENV_REQUEST && p.operation!=ENV_SCOPE_COMMIT) continue;
                peerLoads_[p.ownerId]=p.loadId;scopes_[p.ownerId].reset(world_,p.loadId);
                for (std::map<Key,Region>::iterator r=regions_.begin();r!=regions_.end();++r)
                    r->second.requested[p.ownerId]=r->second.acknowledged[p.ownerId]=r->second.requestedScope[p.ownerId]=0;
            }
            if (p.operation==ENV_SCOPE_COMMIT) { scopes_[p.ownerId].accept(scopeControl(p));continue; }
            if (p.operation==ENV_REQUEST || p.operation==ENV_RETIRE) {
                std::map<Key,Region>::const_iterator existing=regions_.find(k);
                if (!p.scopeId || (existing!=regions_.end() && p.scopeId<existing->second.requestedScope[p.ownerId])) continue;
                if (!scopes_[p.ownerId].accept(scopeControl(p))) continue;
                Region& r=regions_[k];
                if (r.requestedScope[p.ownerId]!=p.scopeId || r.requested[p.ownerId]!=p.loadId)
                    r.acknowledged[p.ownerId]=0;
                r.requestedScope[p.ownerId]=p.scopeId;
                r.requested[p.ownerId]=p.operation==ENV_REQUEST?p.loadId:0;
                if (p.operation==ENV_RETIRE) r.acknowledged[p.ownerId]=0;
                else r.lastSend=0;
            } else if (p.operation==ENV_ACK) {
                std::map<Key,Region>::iterator r=regions_.find(k);
                if (r==regions_.end()) continue;
                if (r->second.loaded && engine::environmentRegionReady(k.first,k.second) &&
                    environment::reconciledCensusCurrent(r->second.complete,r->second.ready,r->second.nativeCensus,engine::environmentOriginRevision()) &&
                    r->second.requested[p.ownerId]==p.loadId && r->second.requestedScope[p.ownerId]==p.scopeId && r->second.epoch==p.epoch &&
                    p.count==r->second.objects.size() && p.digest==environment::digest(r->second.objects)) { r->second.acknowledged[p.ownerId]=p.epoch;trace("HOST-ACK",p); }
            }
        } else {
            if (p.ownerId!=0 || p.loadId!=load_) continue;
            std::map<Key,Region>::iterator r=regions_.find(k);
            if (r==regions_.end() || !r->second.loaded || r->second.retiring || p.scopeId!=r->second.scopeId) continue;
            if (p.operation==ENV_ACTOR_CHECKPOINT) {
                if (!environment::pickupActorCheckpointValid(p)) continue;
                const environment::PickupActorKey actor(p.object.parent.actorKey);
                if (!r->second.actorCheckpoints.count(actor)) {
                    if (r->second.actorCheckpoints.size()>=4096) continue;
                    r->second.actorCheckpoints[actor].reset(world_,load_,k.first,k.second,r->second.scopeId);
                }
                r->second.actorCheckpoints[actor].accept(p);
                continue; // actor identity/checkpoint only, never CURRENT rows or READY
            }
            if (p.operation==ENV_HISTORY_BEGIN || p.operation==ENV_HISTORY_ROW || p.operation==ENV_HISTORY_END) {
                Region& region=r->second;
                if (!region.historyReceiving.count(p.epoch)) {
                    if (p.operation!=ENV_HISTORY_BEGIN || region.historyReceiving.size()>=128) continue;
                    region.historyReceiving[p.epoch].reset(world_,load_,k.first,k.second,region.scopeId);
                }
                environment::PickupHistorySnapshot& assembly=region.historyReceiving[p.epoch];
                if (assembly.accept(p) && assembly.complete() &&
                    region.pickupCatalogues.remember(assembly.epoch(),assembly.rows()) &&
                    !pendingRuntimeHistory(assembly,region.replicaGrants))
                    region.historyReceiving.erase(p.epoch);
                continue; // no CURRENT snapshot, census, binding, ACK or readiness mutation
            }
            const u32 previous=r->second.snapshot.epoch();
            if (r->second.snapshot.accept(p)) {
                if (previous!=r->second.snapshot.epoch()) { r->second.ready=false;r->second.nativeCensus.reset();committed_=false;engine::setEnvironmentRegionReady(k.first,k.second,0); }
                if (p.operation==ENV_END) trace("RECV-END",p);
            }
            if (!r->second.snapshot.complete()) { r->second.ready=false;r->second.nativeCensus.reset();committed_=false;engine::setEnvironmentRegionReady(k.first,k.second,0); }
        }
    }
    // Reliable actor controls precede their inventory image. A later completed
    // drain proves those controls were classified, not that native work succeeded.
    // Keep this serial across reset; saturation fails closed instead of wrapping.
    if (controlDrainRevision_!=~u64(0)) ++controlDrainRevision_;
    if (!complete_) {
        for (std::map<Key,Region>::iterator it=regions_.begin();it!=regions_.end();++it) {
#ifdef KENSHICOOP_HARNESS
            tracePendingGroups("global_census_gate",it->first,it->second,(unsigned)it->second.pendingGroups.size());
            if (!host_ && scan && it->second.loaded)
                traceReconcileExit("update_global_census",it->first.first,it->first.second,it->second.snapshot.epoch(),
                    0,0,0,0,(unsigned)it->second.snapshot.rows().size());
#endif
            it->second.ready=false;it->second.nativeCensus.reset();engine::setEnvironmentRegionReady(it->first.first,it->first.second,0);
        }
        nativeCensus_.reset();committed_=false;return;
    }
    // Seed every current complete snapshot before any capture. Regions already
    // acknowledged still own active bindings; partial or retired epochs do not.
    bool actorsReady=true;
    if (!host_) {
        actorAnchors_.clear();
        const u64 actorRevision=engine::environmentOriginRevision();
        for (std::map<Key,Region>::const_iterator region=regions_.begin();region!=regions_.end();++region) {
            const Region& r=region->second;
            if (!r.loaded || r.retiring || !r.snapshot.complete()) continue;
            const environment::Objects& rows=r.snapshot.rows();
            for (environment::Objects::const_iterator row=rows.begin();row!=rows.end();++row)
                if (!engine::environmentBindActors(gw,row->second,actorAnchors_)) {
                    actorsReady=false;
#ifdef KENSHICOOP_HARNESS
                    if (scan) traceReconcileExit("update_actor_binding",region->first.first,region->first.second,
                        r.snapshot.epoch(),&row->second,0,0,0,(unsigned)rows.size());
#endif
                }
        }
        // Do not let a concurrent native birth/retirement bless the reused
        // read-only proof. Capture and all native mutation begin after clearing.
        actorAnchors_.clear();
        if (actorRevision!=engine::environmentOriginRevision()) actorsReady=false;
        if (!actorsReady) { committed_=false;engine::clearEnvironmentRegionReadiness(); }
        else if (scan) engine::captureEnvironmentGroupCensus(gw,groupCensus);
    }
    unsigned loadedCount=0;
    for (std::map<Key,Region>::iterator it=regions_.begin();it!=regions_.end();++it) {
        Region& r=it->second;const Key& k=it->first;
        if (!host_ && r.retiring) {
            EnvironmentItemPacket p=control(k,ENV_RETIRE,0,load_,0);
            if (net.queueEnvironment(p)) {
                scopes_[0].accept(scopeControl(p));r.retiring=false;
                r.snapshot.reset(world_,load_,k.first,k.second,r.scopeId);
            }
            continue;
        }
        if (!r.loaded) continue;++loadedCount;
        if (!r.complete) {
#ifdef KENSHICOOP_HARNESS
            if (scan) tracePendingGroups("region_census_gate",k,r,(unsigned)r.pendingGroups.size());
            if (!host_ && scan) traceReconcileExit("update_region_census",k.first,k.second,r.snapshot.epoch(),
                0,0,0,0,(unsigned)r.snapshot.rows().size());
#endif
            r.ready=false;committed_=false;engine::setEnvironmentRegionReady(k.first,k.second,0);continue;
        }
        if (host_) {
            if (!r.lastSend || now-r.lastSend>=1500) {
                bool sent=true;
                for (u32 peer=1;peer<MAX_PLAYERS;++peer) if (r.requested[peer] && r.acknowledged[peer]!=r.epoch) sent=send(net,k,r,peer) && sent;
                if (sent) r.lastSend=now;
            }
        } else {
            if (!r.lastRequest || now-r.lastRequest>=1500) {
                EnvironmentItemPacket p=control(k,ENV_REQUEST,0,load_,0);
                if (net.queueEnvironment(p)) {
                    scopes_[0].accept(scopeControl(p));r.lastRequest=now;
                }
            }
            if (!actorsReady) {
#ifdef KENSHICOOP_HARNESS
                if (scan) tracePendingGroups("actor_binding_gate",k,r,(unsigned)r.pendingGroups.size());
#endif
                r.ready=false;r.nativeCensus.reset();continue;
            }
            // The native generation journal immediately invalidates interaction
            // certificates. Full set observation uses the existing 250ms scan,
            // not another global native serialization on every rendered frame.
            if (!scan) continue;
            if (r.snapshot.complete() || !r.pendingGroups.empty()) {
                // Recheck even after ACK: a native birth or player operation may
                // invalidate the local set while a new host epoch is in flight.
                const bool wasReady=engine::environmentRegionReady(k.first,k.second) &&
                    environment::reconciledCensusCurrent(r.complete,r.ready,r.nativeCensus,engine::environmentOriginRevision());
                r.ready=reconcile(gw,k,r,groupCensus);
                engine::setEnvironmentRegionReady(k.first,k.second,r.ready?&r.nativeCensus:0);
                if (!r.ready) { committed_=false;continue; }
                EnvironmentItemPacket p=control(k,ENV_ACK,r.snapshot.epoch(),load_,0);
                p.count=(u32)r.objects.size();p.digest=r.snapshot.checksum();
                if (!wasReady && net.queueEnvironment(p)) trace("JOIN-APPLIED",p);
                else if (!wasReady) { r.ready=false;committed_=false;engine::setEnvironmentRegionReady(k.first,k.second,0); }
                // END retry must receive ACK again, even for an already applied epoch.
                if (wasReady && now-r.lastSend>=1500 && net.queueEnvironment(p)) r.lastSend=now;
            }
        }
    }
    if (scan) nativeCensus_.finish(complete_,engine::environmentOriginRevision());
    if (!nativeCensus_.current(engine::environmentOriginRevision())) {
        committed_=false;engine::clearEnvironmentRegionReadiness();
        return; // A scope assembled across native provenance changes cannot commit.
    }
    if (!host_ && !committed_ && allLoadedRegionsReady()) {
        EnvironmentItemPacket p=control(Key(),ENV_SCOPE_COMMIT,0,load_,0);
        p.scopeId=0;p.count=loadedCount;p.digest=scopes_[0].digest();
        committed_=net.queueEnvironment(p);
    }
}
bool EnvironmentItemsSync::regionReady(i32 x,i32 z) const {
    std::map<Key,Region>::const_iterator it=regions_.find(Key(x,z));
    const u64 revision=engine::environmentOriginRevision();
    return complete_ && it!=regions_.end() && it->second.loaded &&
        engine::environmentRegionReady(x,z) &&
        environment::reconciledCensusCurrent(it->second.complete,it->second.ready,it->second.nativeCensus,revision) &&
        nativeCensus_.current(engine::environmentOriginRevision());
}
bool EnvironmentItemsSync::allLoadedRegionsReady() const {
    if (!world_ || !complete_) return false;
    const u64 revision=engine::environmentOriginRevision();
    for (std::map<Key,Region>::const_iterator it=regions_.begin();it!=regions_.end();++it)
        if (it->second.retiring || (it->second.loaded &&
            (!engine::environmentRegionReady(it->first.first,it->first.second) ||
             !environment::reconciledCensusCurrent(it->second.complete,it->second.ready,it->second.nativeCensus,revision)))) return false;
    return nativeCensus_.current(engine::environmentOriginRevision());
}
const char* EnvironmentItemsSync::readinessBlocker(i32* x,i32* z) const {
    if (x) *x=0;if (z) *z=0;
    if (!world_) return "no-world";
    if (!complete_) return "registry-incomplete";
    const u64 revision=engine::environmentOriginRevision();
    if (!revision) return "origin-revision-zero";
    for (std::map<Key,Region>::const_iterator it=regions_.begin();it!=regions_.end();++it) {
        if (x) *x=it->first.first;if (z) *z=it->first.second;
        if (it->second.retiring) return "region-retiring";
        if (!it->second.loaded) continue;
        if (!engine::environmentRegionReady(it->first.first,it->first.second)) return "native-region-certificate";
        if (!it->second.complete) return "region-census-incomplete";
        if (!it->second.ready) return "region-not-reconciled";
        if (!environment::reconciledCensusCurrent(it->second.complete,it->second.ready,it->second.nativeCensus,revision))
            return "region-census-stale";
    }
    if (x) *x=0;if (z) *z=0;
    return nativeCensus_.current(revision)?"ready":"global-census-stale";
}
bool EnvironmentItemsSync::peerReady(u32 peer) const {
    if (!host_ || !complete_ || peer>=MAX_PLAYERS || !scopes_[peer].committed()) return false;
    const u64 revision=engine::environmentOriginRevision();
    for (std::map<Key,Region>::const_iterator it=regions_.begin();it!=regions_.end();++it) if (it->second.requested[peer] &&
        (!it->second.loaded || !engine::environmentRegionReady(it->first.first,it->first.second) ||
         !environment::reconciledCensusCurrent(it->second.complete,
            it->second.ready && it->second.acknowledged[peer]==it->second.epoch,it->second.nativeCensus,revision))) return false;
    return nativeCensus_.current(engine::environmentOriginRevision());
}
bool EnvironmentItemsSync::queryRegion(i32 x,i32 z,u32* epoch,u32* checksum,unsigned* count) const {
    std::map<Key,Region>::const_iterator it=regions_.find(Key(x,z));
    if (it==regions_.end() || !regionReady(x,z)) return false;
    if (epoch) *epoch=it->second.epoch;if (checksum) *checksum=environment::digest(it->second.objects);if (count) *count=(unsigned)it->second.objects.size();
    return regionReady(x,z);
}
bool EnvironmentItemsSync::queryItem(const unsigned int hand[5],u64* id,u32* epoch,u32* checksum) const {
    if (!hand || !(hand[3]|hand[4])) return false;
    for (std::map<Key,Region>::const_iterator r=regions_.begin();r!=regions_.end();++r) {
        if (!regionReady(r->first.first,r->first.second)) continue;
        for (std::map<u64,Hand>::const_iterator it=r->second.bindings.begin();it!=r->second.bindings.end();++it)
            if (!memcmp(hand,it->second.value,20)) {
                if (id) *id=it->first;if (epoch) *epoch=r->second.epoch;if (checksum) *checksum=environment::digest(r->second.objects);
                return regionReady(r->first.first,r->first.second);
            }
    }
    return false;
}
bool EnvironmentItemsSync::queryGroup(const EnvironmentGroupDescriptor& source,u64* id,u32* epoch,u32* checksum) const {
    if (!source.present || !environment::groupValid(source)) return false;
    const Region* found=0;Key key;u64 objectId=0;
    for (std::map<Key,Region>::const_iterator r=regions_.begin();r!=regions_.end();++r) {
        if (!regionReady(r->first.first,r->first.second)) continue;
        for (environment::Objects::const_iterator it=r->second.objects.begin();it!=r->second.objects.end();++it)
            if (environment::sameGroupKey(source,it->second.group)) {
                if (found) return false;
                found=&r->second;key=r->first;objectId=it->first;
            }
    }
    if (!found || !regionReady(key.first,key.second)) return false;
    if (id) *id=objectId;if (epoch) *epoch=found->epoch;if (checksum) *checksum=environment::digest(found->objects);
    return regionReady(key.first,key.second);
}
bool EnvironmentItemsSync::queryScope(i32 x,i32 z,u64* world,u32* load,u32* scope) const {
    std::map<Key,Region>::const_iterator r=regions_.find(Key(x,z));
    if (r==regions_.end() || !regionReady(x,z)) return false;
    if (world) *world=world_;if (load) *load=load_;if (scope) *scope=r->second.scopeId;
    return regionReady(x,z);
}
#ifdef KENSHICOOP_HARNESS
bool EnvironmentItemsSync::observePickupHandoff(const InvXferPacket& expected,const unsigned int expectedOldHand[5],
        EnvironmentItemPacket& target,EnvironmentItemObject& desired,
        bool& nativeOperationPending,bool& nativeOperationComplete) const {
    nativeOperationPending=nativeOperationComplete=false;
    if (!expectedOldHand || !(expectedOldHand[3]|expectedOldHand[4])) return false;
    if (host_ || !nativeWorld_ || !complete_ || !owner_ || expected.ownerId!=owner_ ||
        !pickupScopeCurrent(expected) || regionReady(expected.worldRegionX,expected.worldRegionZ)) return false;
    const Key key(expected.worldRegionX,expected.worldRegionZ);
    const Region& r=regions_.find(key)->second;
    EnvironmentItemPacket observed=control(key,ENV_END,r.snapshot.epoch(),load_,owner_);
    observed.ownerId=0; // The complete snapshot was admitted from authenticated HOST.
    observed.count=(u32)r.snapshot.rows().size();observed.digest=r.snapshot.checksum();
    if (!environment::pickupHandoffTarget(r.objects,r.epoch,r.snapshot,expected,observed)) return false;
    // Reconcile deliberately clears r.complete before the asynchronous native
    // retirement. Do not reinterpret that as READY: the harness must independently
    // capture/fence the whole native room and every claimed player's inventory.
    const EnvironmentItemObject& wanted=r.snapshot.rows().find(expected.worldObjectId)->second;
    const EnvironmentItemObject& original=r.objects.find(expected.worldObjectId)->second;
    bool retained=false;
    for (std::map<u64,PendingGroup>::const_iterator pending=r.pendingGroups.begin();pending!=r.pendingGroups.end();++pending) {
        if (pending->first!=expected.worldObjectId ||
            std::memcmp(&pending->second.wanted,&wanted,sizeof(wanted)) ||
            std::memcmp(pending->second.local.hand,expectedOldHand,sizeof(pending->second.local.hand)) ||
            !environment::sameNative(pending->second.local.object,original)) return false;
        retained=engine::observeNativeEnvironmentGroupEmptyPending(nativeWorld_,pending->second.local.groupSource,
            pending->second.local.hand,wanted);
    }
    // pendingGroups may already have been erased after genuine native success,
    // while r.objects is still the original applied catalogue. Match that exact
    // beforeimage to the recent native receipt, never to !pending or a forecast.
    const bool completed=engine::observeNativeEnvironmentGroupEmptyComplete(nativeWorld_,original,expectedOldHand,wanted);
    if (retained && completed) return false;
    target=observed;desired=wanted;nativeOperationPending=retained;nativeOperationComplete=completed;return true;
}
#endif
bool EnvironmentItemsSync::describePickup(const unsigned int child[5],InvXferPacket& p,engine::EnvironmentNativeRow* source) const {
    if (!child || !world_ || !load_) return false;
    for (std::map<Key,Region>::const_iterator r=regions_.begin();r!=regions_.end();++r) {
        if (!regionReady(r->first.first,r->first.second) || r->second.pickupId) continue;
        for (std::map<u64,Hand>::const_iterator b=r->second.bindings.begin();b!=r->second.bindings.end();++b) {
            if (memcmp(b->second.value,child,20)) continue;
            environment::Objects::const_iterator object=r->second.objects.find(b->first);
            if (object==r->second.objects.end() || !environment::pickupSourceValid(object->second)) return false;
            const InvItemEntry& item=object->second.item;
            p.ownerId=owner_;p.operation=INV_OP_WORLD_PICKUP;p.sourceRevision=r->second.epoch;
            p.worldToken=world_;p.worldLoadId=load_;p.worldScopeId=r->second.scopeId;
            p.worldRegionX=r->first.first;p.worldRegionZ=r->first.second;
            p.worldDigest=environment::digest(r->second.objects);p.worldObjectId=b->first;
            memcpy(p.stringID,item.stringID,sizeof(p.stringID));p.itemType=item.itemType;
            p.quantity=item.quantity;p.quality=item.quality;p.level=item.level;
            memcpy(p.manufacturer,item.manufacturer,sizeof(p.manufacturer));
            memcpy(p.material,item.material,sizeof(p.material));
            engine::EnvironmentNativeRow current;
            if ((source || environment::runtimePickupSource(object->second)) &&
                !capturePickupSource(p,source?*source:current,true)) return false;
            return true;
        }
    }
    return false;
}
bool EnvironmentItemsSync::pickupScopeCurrent(const InvXferPacket& p) const {
    if (!world_ || p.worldToken!=world_ || p.ownerId>=MAX_PLAYERS) return false;
    std::map<Key,Region>::const_iterator found=regions_.find(Key(p.worldRegionX,p.worldRegionZ));
    if (found==regions_.end() || !found->second.loaded || found->second.retiring) return false;
    const Region& r=found->second;
    if (!host_ || p.ownerId==owner_) return p.worldLoadId==load_ && p.worldScopeId==r.scopeId;
    return p.worldLoadId==peerLoads_[p.ownerId] &&
        r.requested[p.ownerId]==p.worldLoadId && r.requestedScope[p.ownerId]==p.worldScopeId;
}
bool EnvironmentItemsSync::pickupScopePending(const InvXferPacket& p) const {
    if (!p.worldToken || !p.worldLoadId || !p.worldScopeId || p.ownerId>=MAX_PLAYERS) return false;
    if (!nativeWorld_ || !world_ || !load_) return true;
    if (host_ || p.worldToken!=world_ || p.worldLoadId!=load_ || p.ownerId!=owner_) return false;
    std::map<Key,Region>::const_iterator found=regions_.find(Key(p.worldRegionX,p.worldRegionZ));
    if (found==regions_.end()) return !complete_;
    const Region& r=found->second;
    if (r.retiring || r.scopeId>p.worldScopeId) return false;
    if (r.scopeId==p.worldScopeId) return false; // current, or explicitly unloaded
    return !complete_; // unavailable enumeration cannot establish a newer scope
}
bool EnvironmentItemsSync::validatePickup(const InvXferPacket& p,engine::EnvironmentNativeRow& out) const {
    if (!host_ || !pickupScopeCurrent(p) || !regionReady(p.worldRegionX,p.worldRegionZ)) return false;
    const Region& r=regions_.find(Key(p.worldRegionX,p.worldRegionZ))->second;
    if ((r.pickupId && (r.pickupId!=p.xferId || r.pickupOwner!=p.ownerId || r.pickupLoadId!=p.worldLoadId)) ||
        (p.ownerId!=owner_ && (!peerReady(p.ownerId) || r.acknowledged[p.ownerId]!=r.epoch))) return false;
    // Every currently loaded observer must bind this beforeimage before HOST
    // can consume it. An unbound loose object is never a replica mutation token.
    for (u32 peer=1;peer<MAX_PLAYERS;++peer)
        if (r.requested[peer] && (!peerReady(peer) || r.acknowledged[peer]!=r.epoch)) return false;
    return capturePickupSource(p,out,true);
}
bool EnvironmentItemsSync::pickupReplicaSourceRevoked(const InvXferPacket& p) const {
    if (host_ || !pickupScopeCurrent(p)) return false;
    const Region& r=regions_.find(Key(p.worldRegionX,p.worldRegionZ))->second;
    return r.snapshot.complete() && r.snapshot.epoch()>p.sourceRevision &&
        r.pickupCatalogues.removalRevoked(p.sourceRevision,p.worldDigest,p.worldObjectId,r.snapshot.rows());
}
bool EnvironmentItemsSync::bindReplicaPickup(const InvXferPacket& p,engine::EnvironmentNativeRow& out) const {
    if (host_ || p.ownerId!=owner_ || !pickupScopeCurrent(p)) return false;
    const Region& r=regions_.find(Key(p.worldRegionX,p.worldRegionZ))->second;
    if (r.snapshot.complete() && r.snapshot.epoch()>p.sourceRevision)
        return captureHistoricalPickupSource(p,out); // a reappeared current key revokes old authority
    return capturePickupSource(p,out,false);
}
bool EnvironmentItemsSync::pickupHistoryApplicable(const InvXferPacket& p,const EnvironmentItemObject& source) const {
    std::map<Key,Region>::const_iterator found=regions_.find(Key(p.worldRegionX,p.worldRegionZ));
    if (!host_ || p.worldToken!=world_ || found==regions_.end() || !found->second.loaded ||
        !engine::environmentRegionReady(found->first.first,found->first.second) ||
        !environment::reconciledCensusCurrent(found->second.complete,found->second.ready,
            found->second.nativeCensus,engine::environmentOriginRevision())) return false;
    EnvironmentItemObject retained={};
    return found->second.pickupCatalogues.sourceAbsent(p.sourceRevision,p.worldDigest,p.worldObjectId,
        found->second.objects,retained) && environment::same(retained,source);
}
bool EnvironmentItemsSync::replicaPickupCommand(const InvXferPacket& p,u32 recipient,u32 checkpoint,InvXferPacket& out) const {
    if (!host_ || !recipient || recipient>=MAX_PLAYERS || !checkpoint || p.worldToken!=world_) return false;
    std::map<Key,Region>::const_iterator found=regions_.find(Key(p.worldRegionX,p.worldRegionZ));
    if (found==regions_.end() || !found->second.pickupProven ||
        found->second.pickupObject!=p.worldObjectId || !found->second.requested[recipient] ||
        found->second.requested[recipient]!=peerLoads_[recipient] || !found->second.requestedScope[recipient]) return false;
    return environment::pickupReplicaCommand(p,recipient,peerLoads_[recipient],
        found->second.requestedScope[recipient],checkpoint,out);
}
bool EnvironmentItemsSync::pickupCatalogueRevision(i32 x,i32 z,u32* epoch,u32* checksum) const {
    std::map<Key,Region>::const_iterator found=regions_.find(Key(x,z));
    if (!host_ || found==regions_.end() || !found->second.loaded || !engine::environmentRegionReady(x,z) ||
        !environment::reconciledCensusCurrent(found->second.complete,found->second.ready,
            found->second.nativeCensus,engine::environmentOriginRevision())) return false;
    if (epoch) *epoch=found->second.epoch;
    if (checksum) *checksum=environment::digest(found->second.objects);
    return true;
}
bool EnvironmentItemsSync::sendPickupActorCheckpoint(NetLink& net,u32 peer,const EnvironmentAnchor& actor,
        u32 checkpoint,const InvXferPacket* preferred) {
    if (!host_ || !peer || peer>=MAX_PLAYERS || !checkpoint) return false;
    std::map<Key,Region>::const_iterator found=regions_.end();
    if (preferred && preferred->worldToken==world_) found=regions_.find(Key(preferred->worldRegionX,preferred->worldRegionZ));
    if (found==regions_.end() || !found->second.requested[peer] ||
        !pickupCatalogueRevision(found->first.first,found->first.second,0,0)) {
        for (found=regions_.begin();found!=regions_.end();++found)
            if (found->second.requested[peer] && pickupCatalogueRevision(found->first.first,found->first.second,0,0)) break;
    }
    if (found==regions_.end() || found->second.requested[peer]!=peerLoads_[peer]) return false;
    EnvironmentItemPacket p=control(found->first,ENV_ACTOR_CHECKPOINT,found->second.epoch,
        found->second.requested[peer],peer);
    p.scopeId=found->second.requestedScope[peer];p.count=(u32)found->second.objects.size();
    p.digest=environment::digest(found->second.objects);p.object.id=checkpoint;p.object.parent=actor;
    return environment::pickupActorCheckpointValid(p) && net.queueEnvironment(p);
}
bool EnvironmentItemsSync::pickupActorCheckpoint(const u32 actor[5],u32 revision,EnvironmentAnchor& out,u32* currentRevision) const {
    if (host_ || !actor || !world_ || !load_) return false;
    const environment::PickupActorKey key(actor);u32 newest=0;bool identitySeen=false;
    for (std::map<Key,Region>::const_iterator r=regions_.begin();r!=regions_.end();++r) {
        if (!r->second.loaded || r->second.retiring) continue;
        std::map<environment::PickupActorKey,environment::PickupActorCheckpoint>::const_iterator attested=r->second.actorCheckpoints.find(key);
        if (attested==r->second.actorCheckpoints.end() || !attested->second.current(r->second.snapshot)) continue;
        if (identitySeen && memcmp(&out,&attested->second.anchor(),sizeof(out))) return false;
        if (!identitySeen) { out=attested->second.anchor();identitySeen=true; }
        if ((!revision || revision==attested->second.checkpoint()) && attested->second.checkpoint()>newest)
            newest=attested->second.checkpoint();
    }
    if (currentRevision) *currentRevision=newest;
    return newest!=0;
}
bool EnvironmentItemsSync::pickupActorCheckpointPending(const u32 actor[5],u32 revision) const {
    if (host_ || !actor || !revision) return false;
    const environment::PickupActorKey key(actor);
    for (std::map<Key,Region>::const_iterator r=regions_.begin();r!=regions_.end();++r) {
        if (!r->second.loaded || r->second.retiring) continue;
        std::map<environment::PickupActorKey,environment::PickupActorCheckpoint>::const_iterator attested=r->second.actorCheckpoints.find(key);
        if (attested!=r->second.actorCheckpoints.end() && attested->second.checkpoint()==revision &&
            attested->second.pending(r->second.snapshot)) return true;
    }
    return false;
}
bool EnvironmentItemsSync::sendPickupCatalogue(NetLink& net,const InvXferPacket& request,u32 peer) {
    std::map<Key,Region>::const_iterator region=regions_.find(Key(request.worldRegionX,request.worldRegionZ));
    if (!host_ || peer==0 || peer>=MAX_PLAYERS || request.worldToken!=world_ ||
        region==regions_.end() || !region->second.requested[peer]) return false;
    environment::Objects rows;
    if (!region->second.pickupCatalogues.materialize(request.sourceRevision,request.worldDigest,rows)) return false;
    EnvironmentItemPacket packet=control(region->first,ENV_HISTORY_BEGIN,request.sourceRevision,
        region->second.requested[peer],peer);
    packet.scopeId=region->second.requestedScope[peer];packet.count=(u32)rows.size();packet.digest=request.worldDigest;
    if (!net.queueEnvironment(packet)) return false;
    packet.operation=ENV_HISTORY_ROW;
    for (environment::Objects::const_iterator row=rows.begin();row!=rows.end();++row) {
        packet.object=row->second;if (!net.queueEnvironment(packet)) return false;
    }
    packet.operation=ENV_HISTORY_END;memset(&packet.object,0,sizeof(packet.object));
    return net.queueEnvironment(packet);
}
void EnvironmentItemsSync::pickupControlsDrained() {
    if (host_) return;
    for (std::map<Key,Region>::iterator region=regions_.begin();region!=regions_.end();++region) {
        Region& r=region->second;
        if (!r.loaded || r.retiring || !r.snapshot.complete()) continue;
        r.pickupControlsEpoch=r.snapshot.epoch();
        // Only the prior CURRENT association loses its temporary deletion veto.
        // Explicit HISTORY remains pending until one matching epoch grant stages;
        // no grant is ever required for every unrelated row in that catalogue.
    }
}
bool EnvironmentItemsSync::stageReplicaPickup(const InvXferPacket& p) {
    if (host_ || !pickupScopeCurrent(p) || p.ownerId!=owner_) return false;
    Region& r=regions_.find(Key(p.worldRegionX,p.worldRegionZ))->second;
    // A live observer already reconciled this exact before catalogue. Preserve
    // it once before CURRENT advances; late observers receive HISTORY instead.
    if (r.epoch==p.sourceRevision && environment::digest(r.objects)==p.worldDigest &&
        !r.pickupCatalogues.remember(p.sourceRevision,r.objects)) return false;
    std::map<u64,InvXferPacket>::iterator old=r.replicaGrants.find(p.worldObjectId);
    if (old!=r.replicaGrants.end()) {
        // A fresh checkpoint may renew the same source, never change its authority.
        const InvXferPacket& a=old->second;
        return a.sourceRevision==p.sourceRevision && a.worldDigest==p.worldDigest &&
            a.worldActorDigest==p.worldActorDigest && !memcmp(&a.dType,&p.dType,20);
    }
    if (r.replicaGrants.size()>=4096) return false;
    r.replicaGrants[p.worldObjectId]=p;
    std::map<u32,environment::PickupHistorySnapshot>::iterator history=r.historyReceiving.find(p.sourceRevision);
    if (history!=r.historyReceiving.end() && history->second.complete() &&
        !pendingRuntimeHistory(history->second,r.replicaGrants)) r.historyReceiving.erase(history);
    return true;
}
bool EnvironmentItemsSync::historicalPickupAllowed(const Key& k,const Region& r,environment::Objects& allowed) const {
    if (host_ || !complete_ || !r.loaded || r.retiring || !r.snapshot.complete()) return false;
    allowed=r.snapshot.rows();
    for (std::map<u64,InvXferPacket>::const_iterator grant=r.replicaGrants.begin();grant!=r.replicaGrants.end();++grant) {
        const InvXferPacket& p=grant->second;EnvironmentItemObject source={};
        if (grant->first!=p.worldObjectId || p.ownerId!=owner_ || p.worldRegionX!=k.first ||
            p.worldRegionZ!=k.second || !pickupScopeCurrent(p) ||
            !environment::pickupHistoricalSource(r.pickupCatalogues,r.snapshot.rows(),r.snapshot.epoch(),p,source)) continue;
        allowed[source.id]=source;
    }
    return true; // Full descriptor/key uniqueness is checked by accountPickupCensus.
}
bool EnvironmentItemsSync::captureHistoricalPickupSource(const InvXferPacket& p,engine::EnvironmentNativeRow& out) const {
    std::map<Key,Region>::const_iterator found=regions_.find(Key(p.worldRegionX,p.worldRegionZ));
    if (!complete_ || found==regions_.end() || !pickupScopeCurrent(p)) return false;
    const Region& r=found->second;
    if (!r.snapshot.complete() || !r.replicaGrants.count(p.worldObjectId)) return false;
    EnvironmentItemObject source={};
    if (!environment::pickupHistoricalSource(r.pickupCatalogues,r.snapshot.rows(),r.snapshot.epoch(),p,source)) return false;
    // The same full accounting rule guards group progress and source binding.
    // Binding permits no group differences, even ones previously preflighted.
    environment::Objects allowed;
    if (!historicalPickupAllowed(found->first,r,allowed)) return false;
    const environment::Objects::const_iterator granted=allowed.find(p.worldObjectId);
    if (granted==allowed.end() || !environment::same(granted->second,source)) return false;
    std::vector<engine::EnvironmentNativeRow> native;procedural::NativeCensusFence census;
    if (!engine::captureEnvironmentItems(nativeWorld_,p.worldRegionX,p.worldRegionZ,native,&census,0,false) ||
        !census.current(engine::environmentOriginRevision())) return false;
    std::map<u64,unsigned> matched;
    const std::vector<std::pair<unsigned,const EnvironmentItemObject*> > noGroupChanges;
    if (!environment::accountPickupCensus(r.snapshot.rows(),allowed,native,noGroupChanges,matched)) return false;
    const std::map<u64,unsigned>::const_iterator selectedRow=matched.find(p.worldObjectId);
    if (selectedRow==matched.end()) return false;
    const unsigned selected=selectedRow->second;
    out=native[selected];out.object=source;
    return (environment::runtimePickupSource(source)
        ? runtimePickupCurrent(nativeWorld_,out,world_,load_) : engine::environmentPickupSourceCurrent(nativeWorld_,out)) &&
        census.current(engine::environmentOriginRevision());
}
bool EnvironmentItemsSync::capturePickupSource(const InvXferPacket& p,engine::EnvironmentNativeRow& out,bool requireReady) const {
    std::map<Key,Region>::const_iterator found=regions_.find(Key(p.worldRegionX,p.worldRegionZ));
    if (!complete_ || !pickupScopeCurrent(p) || found==regions_.end() ||
        !found->second.loaded || found->second.retiring ||
        (requireReady && !regionReady(p.worldRegionX,p.worldRegionZ))) return false;
    const Region& r=found->second;
    if (!host_ && (!r.snapshot.complete() || r.snapshot.epoch()!=r.epoch ||
        r.snapshot.checksum()!=p.worldDigest || !sameSet(r.objects,r.snapshot.rows()))) return false;
    environment::Objects::const_iterator object=r.objects.find(p.worldObjectId);
    if (r.epoch!=p.sourceRevision || environment::digest(r.objects)!=p.worldDigest || object==r.objects.end()) return false;
    const EnvironmentItemObject& expected=object->second;
    if (!environment::pickupSourceValid(expected) ||
        expected.item.quantity!=p.quantity || expected.item.itemType!=p.itemType ||
        expected.item.quality!=p.quality || expected.item.level!=p.level ||
        strcmp(expected.item.stringID,p.stringID) || strcmp(expected.item.manufacturer,p.manufacturer) ||
        strcmp(expected.item.material,p.material)) return false;
    static std::vector<engine::EnvironmentNativeRow> native;
    procedural::NativeCensusFence census;
    // HOST compares its sealed save-output projection; JOIN retains its actual
    // local saved UID/witness for the independent protected-source readback.
    if (!engine::captureEnvironmentItems(nativeWorld_,p.worldRegionX,p.worldRegionZ,native,&census,0,host_) ||
        !census.current(engine::environmentOriginRevision())) return false;
    // A peer's ACK is admission only for the entire still-current catalogue,
    // not merely a selected child that happened not to move.
    if (native.size()!=r.objects.size()) return false;
    static std::vector<unsigned char> used;used.assign(native.size(),0);
    int protectedRemap=-1;
    for (environment::Objects::const_iterator row=r.objects.begin();row!=r.objects.end();++row) {
        std::map<u64,Hand>::const_iterator binding=r.bindings.find(row->first);
        unsigned found=(unsigned)native.size(),matches=0;
        for (unsigned n=0;n<native.size();++n) {
            const bool identity=row->second.group.present
                ? environment::sameGroupKey(row->second.group,native[n].object.group)
                : binding!=r.bindings.end() && !memcmp(binding->second.value,native[n].hand,20);
            const bool same=row->second.loadedSource.present
                ? environment::sameProtectedLoadedWitness(row->second,native[n].object)
                : environment::sameNative(row->second,native[n].object);
            if (identity && same) { found=n;++matches; }
        }
        if (matches!=1) return false;
        if (row->second.loadedSource.present) {
            if (environment::protectedLoadedCensusIndex(r.objects,native,row->second,protectedRemap)!=found)
                return false;
        } else if (environment::runtimePickupSource(row->second)) {
            if (binding==r.bindings.end()) return false;
            unsigned hands=0;
            for (unsigned n=0;n<native.size();++n)
                if (!memcmp(binding->second.value,native[n].hand,sizeof(native[n].hand))) ++hands;
            if (hands!=1) return false;
            for (std::map<u64,Hand>::const_iterator other=r.bindings.begin();other!=r.bindings.end();++other)
                if (other->first!=row->first &&
                    !memcmp(binding->second.value,other->second.value,sizeof(other->second.value))) return false;
        }
        if (matches!=1 || used[found]) return false;
        used[found]=1;
    }
    const std::map<u64,Hand>::const_iterator binding=r.bindings.find(p.worldObjectId);
    if (binding==r.bindings.end()) return false;
    unsigned matches=0;
    for (unsigned i=0;i<native.size();++i) if (!memcmp(binding->second.value,native[i].hand,20)) {
        if (++matches!=1) return false;
        out=native[i];out.object=expected; // canonical identity, immutable local witness
        if (environment::runtimePickupSource(expected)) {
            if (!runtimePickupCurrent(nativeWorld_,out,world_,load_)) return false;
        } else if (expected.loadedSource.present ? !engine::environmentPickupSourceCurrent(nativeWorld_,out) :
            !environment::sameNative(native[i].object,expected) || !native[i].groupSource.complete) return false;
    }
    return matches==1 && census.current(engine::environmentOriginRevision()) &&
        (!requireReady || regionReady(p.worldRegionX,p.worldRegionZ));
}
bool EnvironmentItemsSync::reservePickup(const InvXferPacket& p) {
    if (host_) {
        std::map<Key,Region>::iterator region=regions_.find(Key(p.worldRegionX,p.worldRegionZ));
        if (region==regions_.end() || !region->second.pickupCatalogues.remember(p.sourceRevision,region->second.objects)) return false;
    }
    if (!pickupScopeCurrent(p)) return false;
    Region& r=regions_.find(Key(p.worldRegionX,p.worldRegionZ))->second;
    if (r.pickupId) return r.pickupOwner==p.ownerId && r.pickupId==p.xferId &&
        r.pickupLoadId==p.worldLoadId && r.pickupObject==p.worldObjectId;
    r.pickupOwner=p.ownerId;r.pickupId=p.xferId;r.pickupLoadId=p.worldLoadId;r.pickupObject=p.worldObjectId;
    r.pickupNativeScope=r.scopeId;r.pickupProven=false;
    environment::Objects::const_iterator source=r.objects.find(p.worldObjectId);
    if (source==r.objects.end()) { r.pickupId=0;return false; }
    r.pickupSource=source->second;
    return true;
}
bool EnvironmentItemsSync::pickupReservationCurrent(const InvXferPacket& p) const {
    if (!pickupScopeCurrent(p)) return false;
    std::map<Key,Region>::const_iterator found=regions_.find(Key(p.worldRegionX,p.worldRegionZ));
    if (found==regions_.end()) return false;
    const Region& r=found->second;
    return r.loaded && !r.retiring && r.pickupId==p.xferId && r.pickupOwner==p.ownerId &&
        r.pickupLoadId==p.worldLoadId && r.pickupObject==p.worldObjectId && r.pickupNativeScope==r.scopeId;
}
void EnvironmentItemsSync::provePickup(const InvXferPacket& p) {
    if (p.worldToken!=world_) return;
    std::map<Key,Region>::iterator found=regions_.find(Key(p.worldRegionX,p.worldRegionZ));
    if (found==regions_.end()) return;
    Region& r=found->second;
    if (r.pickupOwner==p.ownerId && r.pickupId==p.xferId &&
        r.pickupLoadId==p.worldLoadId && r.pickupObject==p.worldObjectId) {
        if (!r.pickupProven) { r.pickupProven=true;lastScan_=0; }
    }
}
void EnvironmentItemsSync::releasePickup(const InvXferPacket& p) {
    if (p.worldToken!=world_) return;
    std::map<Key,Region>::iterator r=regions_.find(Key(p.worldRegionX,p.worldRegionZ));
    if (r!=regions_.end() && r->second.pickupOwner==p.ownerId &&
        r->second.pickupId==p.xferId && r->second.pickupLoadId==p.worldLoadId) {
        r->second.pickupOwner=r->second.pickupId=r->second.pickupLoadId=0;
        r->second.pickupObject=0;r->second.pickupProven=false;
    }
}
bool EnvironmentItemsSync::pickupPublished(const InvXferPacket& p,const EnvironmentItemObject& source,u32* epoch,u32* digest) const {
    if (!pickupReservationCurrent(p) || !regionReady(p.worldRegionX,p.worldRegionZ)) return false;
    const Region& r=regions_.find(Key(p.worldRegionX,p.worldRegionZ))->second;
    if (r.epoch<=p.sourceRevision || !environment::pickupSourceAfterimage(r.objects,source,true)) return false;
    if (epoch) *epoch=r.epoch;
    if (digest) *digest=environment::digest(r.objects);
    return true;
}
bool EnvironmentItemsSync::pickupAcknowledged(const InvXferPacket& p,u32 epoch) const {
    if (!host_ || !pickupReservationCurrent(p) || !regionReady(p.worldRegionX,p.worldRegionZ)) return false;
    const Region& r=regions_.find(Key(p.worldRegionX,p.worldRegionZ))->second;
    if (r.epoch<epoch || !environment::pickupSourceAfterimage(r.objects,r.pickupSource,true)) return false;
    for (u32 peer=1;peer<MAX_PLAYERS;++peer)
        if (r.requested[peer] && r.acknowledged[peer]!=r.epoch) return false;
    return true;
}
bool EnvironmentItemsSync::pickupRecoveryCurrent(const InvXferPacket& p,const EnvironmentItemObject& source,
        bool consumed,bool acknowledged) const {
    if (p.worldToken!=world_ || !allLoadedRegionsReady() || !regionReady(p.worldRegionX,p.worldRegionZ)) return false;
    const Region& r=regions_.find(Key(p.worldRegionX,p.worldRegionZ))->second;
    if (!environment::pickupSourceAfterimage(r.objects,source,consumed)) return false;
    if (acknowledged)
        for (u32 peer=1;peer<MAX_PLAYERS;++peer)
            if (r.requested[peer] && r.acknowledged[peer]!=r.epoch) return false;
    return true;
}
u32 EnvironmentItemsSync::pickupPeerMask(const InvXferPacket& p) const {
    if (!host_ || p.worldToken!=world_) return 0;
    if (regions_.find(Key(p.worldRegionX,p.worldRegionZ))==regions_.end()) return 0;
    const Region& r=regions_.find(Key(p.worldRegionX,p.worldRegionZ))->second;
    u32 mask=0;
    for (u32 peer=1;peer<MAX_PLAYERS;++peer) if (r.requested[peer]) mask|=1u<<peer;
    return mask;
}
}

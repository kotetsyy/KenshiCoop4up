#include "../NativeFrame.h"
#include "../../core/EnvironmentItemsState.h"
#include "../../core/InventoryTransactionRules.h"
#include <stddef.h>
#include <assert.h>
#include <string.h>
static void environmentControlsRejectObjectTails() {
    using namespace coop;
    const u8 operations[]={ENV_REQUEST,ENV_RETIRE,ENV_SCOPE_COMMIT,ENV_ACK,ENV_BEGIN,ENV_END,
        ENV_HISTORY_BEGIN,ENV_HISTORY_END};
    for (unsigned op=0;op<sizeof(operations)/sizeof(operations[0]);++op) {
        EnvironmentItemPacket p;memset(&p,0,sizeof(p));
        p.type=PKT_ENVIRONMENT_ITEMS;p.operation=operations[op];
        const bool request=p.operation==ENV_REQUEST || p.operation==ENV_RETIRE ||
            p.operation==ENV_SCOPE_COMMIT || p.operation==ENV_ACK;
        p.ownerId=request?1:0;p.targetId=request?0:1;
        p.worldToken=99;p.loadId=7;p.scopeId=4;p.regionX=22;p.regionZ=32;
        if (p.operation==ENV_SCOPE_COMMIT) {
            p.scopeId=0;p.regionX=p.regionZ=0;p.count=2;p.digest=123;
        } else if (p.operation!=ENV_REQUEST && p.operation!=ENV_RETIRE) {
            p.epoch=5;p.digest=123;p.count=1;
        }
        assert(nativePacketValid(&p,sizeof(p),GAME_RELIABLE,request,p.ownerId));
        // No control operation may smuggle object data, even in unused fields.
        u8* object=reinterpret_cast<u8*>(&p.object);
        for (unsigned byte=0;byte<sizeof(p.object);++byte) {
            object[byte]=1;
            assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,request,p.ownerId));
            object[byte]=0;
        }
    }
}
static void historicalEnvironmentFrames() {
    using namespace coop;
    EnvironmentItemPacket p={};p.type=PKT_ENVIRONMENT_ITEMS;p.operation=ENV_HISTORY_ROW;
    p.ownerId=0;p.targetId=2;p.worldToken=42;p.loadId=7;p.scopeId=4;
    p.regionX=20;p.regionZ=32;p.epoch=8;p.count=1;p.digest=123;
    p.object.id=41;p.object.item.itemType=4;p.object.item.quantity=1;
    strcpy(p.object.item.stringID,"native-saved-cup");p.object.rotationW=1;p.object.condition=100;
    p.object.loadedSource.present=1;p.object.loadedSource.zoneX=20;p.object.loadedSource.zoneZ=32;
    strcpy(p.object.loadedSource.source,"zone.20.32.zone");strcpy(p.object.loadedSource.instance,"host-native-source");
    assert(nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,0));
    assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,true,0));
    assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,2));
    assert(!nativePacketValid(&p,sizeof(p),GAME_STATE,false,0));
    p.ownerId=2;assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,2));p.ownerId=0;
    p.targetId=0;assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,0));p.targetId=2;
    p.scopeId=0;assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,0));p.scopeId=4;
    p.object.loadedSource.zoneX=21;assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,0));
    p.object.loadedSource.zoneX=20;p.object.item.quantity=0;
    assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,0));
}
static void streamedGroupPlacementFrames() {
    using namespace coop;
    assert(sizeof(EnvironmentGroupPlacement)==32);
    assert(sizeof(EnvironmentGroupDescriptor)==456);
    assert(sizeof(EnvironmentItemObject)==1606 && sizeof(EnvironmentItemPacket)==1652);
    assert(offsetof(EnvironmentGroupDescriptor,placement)==424);
    assert(offsetof(EnvironmentItemPacket,object)==46);
    assert(sizeof(NativeFrame)+sizeof(EnvironmentItemPacket)<=COOP_NET_MAX_MESSAGE);
    EnvironmentItemPacket p={};p.type=PKT_ENVIRONMENT_ITEMS;p.operation=ENV_ROW;
    p.targetId=2;p.worldToken=42;p.loadId=7;p.scopeId=4;
    p.regionX=18;p.regionZ=35;p.epoch=8;p.count=1;p.digest=123;
    p.object.id=41;p.object.item.itemType=4;p.object.item.quantity=1;
    strcpy(p.object.item.stringID,"native-template-cup");
    p.object.rotationW=1;p.object.condition=100;
    p.object.group.present=p.object.group.occupied=1;p.object.group.rotationW=1;
    strcpy(p.object.group.source,"rebirth");strcpy(p.object.group.instance,"134920-base-INGAME");
    strcpy(p.object.group.sid,"12614-nodes_otto.mod");
    p.object.group.placement.present=1;p.object.group.placement.x=10;
    p.object.group.placement.rotationW=1;
    const u8 operations[]={ENV_ROW,ENV_HISTORY_ROW};
    for (unsigned op=0;op<sizeof(operations)/sizeof(operations[0]);++op) {
        p.operation=operations[op];
        assert(nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,0));
        assert(nativeLane(p.type)==GAME_RELIABLE);
        assert(!nativePacketValid(&p,sizeof(p),GAME_STATE,false,0));
        assert(!nativePacketValid(&p,sizeof(p)-1,GAME_RELIABLE,false,0));
        assert(!nativePacketValid(&p,sizeof(p)+1,GAME_RELIABLE,false,0));
        // The previous layout cannot be mistaken for a complete new row.
        assert(!nativePacketValid(&p,sizeof(p)-sizeof(EnvironmentGroupPlacement),GAME_RELIABLE,false,0));
        EnvironmentItemPacket bad=p;bad.object.group.placement.present=0;
        assert(!nativePacketValid(&bad,sizeof(bad),GAME_RELIABLE,false,0));
        bad=p;bad.object.group.placement.present=2;
        assert(!nativePacketValid(&bad,sizeof(bad),GAME_RELIABLE,false,0));
        bad=p;bad.object.group.placement.rotationW=0;
        assert(!nativePacketValid(&bad,sizeof(bad),GAME_RELIABLE,false,0));
        bad=p;bad.object.group.placement.x=9.1e15f;
        assert(!nativePacketValid(&bad,sizeof(bad),GAME_RELIABLE,false,0));
        const u32 nonfinite[]={0x7fc00000u,0x7f800000u,0xff800000u};
        for (unsigned n=0;n<sizeof(nonfinite)/sizeof(nonfinite[0]);++n) {
            bad=p;memcpy(&bad.object.group.placement.z,&nonfinite[n],sizeof(u32));
            assert(!nativePacketValid(&bad,sizeof(bad),GAME_RELIABLE,false,0));
            bad=p;memcpy(&bad.object.group.placement.rotationY,&nonfinite[n],sizeof(u32));
            assert(!nativePacketValid(&bad,sizeof(bad),GAME_RELIABLE,false,0));
        }
        bad=p;memset(&bad.object.group.placement,0,sizeof(bad.object.group.placement));
        assert(nativePacketValid(&bad,sizeof(bad),GAME_RELIABLE,false,0)); // genuine saved key
        bad.object.group.placement.y=-0.0f;
        assert(!nativePacketValid(&bad,sizeof(bad),GAME_RELIABLE,false,0));
    }
}
static void scopedActorCheckpointFrames() {
    using namespace coop;
    EnvironmentItemPacket p={};p.type=PKT_ENVIRONMENT_ITEMS;p.operation=ENV_ACTOR_CHECKPOINT;
    p.targetId=2;p.worldToken=99;p.loadId=7;p.scopeId=4;p.regionX=20;p.regionZ=32;
    p.epoch=10;p.digest=2166136261u;p.object.id=91;
    p.object.parent.present=1;p.object.parent.type=1;p.object.parent.actorOwner=0;
    p.object.parent.actorKey[0]=1;p.object.parent.actorKey[3]=101;p.object.parent.actorKey[4]=3;
    strcpy(p.object.parent.sid,"actual-native-actor");strcpy(p.object.parent.instance,"actual-native-uid");
    assert(nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,0));
    assert(!nativeEnvironmentInventoryControl(&p,sizeof(p),false,0)); // distinct ENV identity channel
    assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,true,0));
    assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,2));
    assert(!nativePacketValid(&p,sizeof(p),GAME_STATE,false,0));
    assert(!nativePacketValid(&p,sizeof(p)-1,GAME_RELIABLE,false,0));
    EnvironmentItemPacket changed=p;changed.object.id=1ull<<32;
    assert(!nativePacketValid(&changed,sizeof(changed),GAME_RELIABLE,false,0));
    changed=p;changed.object.parent.actorOwner=1; // canonical owner1, destination2
    assert(nativePacketValid(&changed,sizeof(changed),GAME_RELIABLE,false,0));
    changed.object.parent.actorOwner=MAX_PLAYERS;
    assert(!nativePacketValid(&changed,sizeof(changed),GAME_RELIABLE,false,0));
    changed=p;changed.object.parent.instance[0]=0;
    assert(!nativePacketValid(&changed,sizeof(changed),GAME_RELIABLE,false,0));
    changed=p;changed.object.parent.x=1;
    assert(!nativePacketValid(&changed,sizeof(changed),GAME_RELIABLE,false,0));
    changed=p;changed.object.condition=1;
    assert(!nativePacketValid(&changed,sizeof(changed),GAME_RELIABLE,false,0));
    changed=p;changed.targetId=0;
    assert(!nativePacketValid(&changed,sizeof(changed),GAME_RELIABLE,false,0));
    changed=p;changed.epoch=0;
    assert(!nativePacketValid(&changed,sizeof(changed),GAME_RELIABLE,false,0));
}
static void worldPickupFramesAndConservation() {
    using namespace coop;
    // This is the actual envelope gate used by NetLink before payload dispatch,
    // compiled in both public and private suites, not a source-text version pin.
    NativeFrame frame;memset(&frame,0,sizeof(frame));
    frame.magic=NATIVE_FRAME_MAGIC;frame.version=PROTOCOL_VERSION;
    assert(nativeFrameProtocolValid(frame));
    const u16 staleVersions[]={(u16)(PROTOCOL_VERSION-1),(u16)(PROTOCOL_VERSION+1),
        (u16)(PROTOCOL_VERSION^0x8000u)};
    for (unsigned i=0;i<sizeof(staleVersions)/sizeof(staleVersions[0]);++i) {
        frame.version=staleVersions[i];assert(!nativeFrameProtocolValid(frame));
    }
    InvXferPacket p;memset(&p,0,sizeof(p));
    p.type=PKT_INV_XFER;p.ownerId=1;p.xferId=7;p.operation=INV_OP_WORLD_PICKUP;
    p.dType=1;p.dIndex=91;p.dSerial=2;p.itemType=4;p.quantity=1;p.level=GRADE_NA;
    p.sourceRevision=3;p.actorRevision=8;p.worldToken=99;p.worldObjectId=11;
    p.worldLoadId=7;p.worldScopeId=2;p.worldDigest=123;p.worldActorDigest=456;p.worldRegionX=20;p.worldRegionZ=32;
    strcpy(p.stringID,"original-group-child");
    assert(nativePacketValid(&p,sizeof(p),GAME_RELIABLE,true,1));
    assert(nativeEnvironmentInventoryControl(&p,sizeof(p),true,1));
    assert(!nativeEnvironmentInventoryControl(&p,sizeof(p),false,1));
    assert(!nativeEnvironmentInventoryControl(&p,sizeof(p)-1,true,1));
    assert(!nativeEnvironmentInventoryControl(&p,sizeof(p)+1,true,1));
    assert(!nativeEnvironmentInventoryControl(&p,sizeof(p),true,0));
    assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,1));
    assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,true,2));
    // HOST commits address one canonical recipient, not the request owner.
    // Native frame origin, never payload ownerId, authenticates this grant.
    InvXferPacket commit=p;commit.ownerId=3;
    assert(nativePacketValid(&commit,sizeof(commit),GAME_RELIABLE,false,0));
    assert(nativeEnvironmentInventoryControl(&commit,sizeof(commit),false,0));
    assert(!nativeEnvironmentInventoryControl(&commit,sizeof(commit),true,0));
    assert(!nativeEnvironmentInventoryControl(&commit,sizeof(commit),false,3));
    assert(!nativePacketValid(&commit,sizeof(commit),GAME_RELIABLE,false,3));
    assert(!nativePacketValid(&commit,sizeof(commit),GAME_RELIABLE,true,0));
    assert(nativeWorldPickupTargetCurrent(commit,0,3,99,7,99));
    assert(!nativeWorldPickupTargetCurrent(commit,0,2,99,7,99));
    assert(!nativeWorldPickupTargetCurrent(commit,0,3,98,7,99));
    assert(!nativeWorldPickupTargetCurrent(commit,0,3,99,6,99));
    assert(!nativeWorldPickupTargetCurrent(commit,0,3,99,7,100));
    assert(nativeWorldPickupTargetCurrent(p,1,0,99,7,99)); // ordinary JOIN intent routing is unchanged
    commit.dContainer=0;commit.dIndex=100;
    assert(nativeWorldPickupTargetCurrent(commit,0,3,99,7,99)); // HOST actor -> observer3
    commit.dContainer=1;commit.dIndex=200;
    assert(nativeWorldPickupTargetCurrent(commit,0,3,99,7,99)); // peer1 actor -> observer3
    commit.ownerId=0;
    assert(!nativePacketValid(&commit,sizeof(commit),GAME_RELIABLE,false,0));
    commit.ownerId=MAX_PLAYERS;
    assert(!nativePacketValid(&commit,sizeof(commit),GAME_RELIABLE,false,0));
    // Stale producer payloads cannot cross the fixed-size operation boundary.
    assert(!nativePacketValid(&p,(unsigned)offsetof(InvXferPacket,worldToken),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&p,sizeof(p)+1,GAME_RELIABLE,true,1));
    InvXferPacket changed=p;
    changed.worldToken=0;assert(!nativeValueValid(changed));changed=p;
    changed.worldObjectId=0;assert(!nativeValueValid(changed));changed=p;
    changed.worldLoadId=0;assert(!nativeValueValid(changed));changed=p;
    changed.worldScopeId=0;assert(!nativeValueValid(changed));changed=p;
    changed.worldDigest=0;assert(!nativeValueValid(changed));changed=p;
    changed.actorRevision=0;assert(!nativeValueValid(changed));changed=p;
    changed.worldActorDigest=0;assert(!nativeValueValid(changed));changed=p;
    changed.sourceRevision=0;assert(!nativeValueValid(changed));changed=p;
    changed.sIndex=1;assert(!nativeValueValid(changed));changed=p;
    changed.contentsPresent=1;assert(!nativeValueValid(changed));changed=p;
    changed.quotedTotal=1;assert(!nativeValueValid(changed));changed=p;
    changed.dType=0;assert(!nativeValueValid(changed));changed=p;
    changed.worldRegionX=64;assert(!nativeValueValid(changed));changed=p;
    changed.manufacturer[1]='x';assert(!nativeValueValid(changed));changed=p;
    changed.worldRegionX=changed.worldRegionZ=0;assert(nativeValueValid(changed));
    changed=p;changed.operation=INV_OP_EXTRACT;assert(!nativeValueValid(changed));
    changed=p;changed.worldActorDigest=0;
    assert(!nativeEnvironmentInventoryControl(&changed,sizeof(changed),true,1));
    changed=p;changed.worldScopeId=0;
    assert(!nativeEnvironmentInventoryControl(&changed,sizeof(changed),true,1));
    changed=p;changed.operation=INV_OP_BUY;changed.quotedTotal=1;
    changed.worldToken=changed.worldObjectId=0;changed.worldLoadId=changed.worldScopeId=0;
    changed.worldDigest=changed.worldActorDigest=0;changed.worldRegionX=changed.worldRegionZ=0;
    assert(nativePacketValid(&changed,sizeof(changed),GAME_RELIABLE,true,1));
    assert(!nativeEnvironmentInventoryControl(&changed,sizeof(changed),true,1));
    changed.operation=INV_OP_TRANSFER;
    assert(!nativeEnvironmentInventoryControl(&changed,sizeof(changed),true,1));
    std::map<inventory_transaction::OperationId,InvXferPacket> journal;
    assert(inventory_transaction::remember(journal,p)==inventory_transaction::FIRST);
    assert(inventory_transaction::remember(journal,p)==inventory_transaction::RETRY);
    changed=p;++changed.worldScopeId;
    assert(inventory_transaction::remember(journal,changed)==inventory_transaction::CONFLICT);
    changed=p;++changed.sourceRevision;
    assert(inventory_transaction::remember(journal,changed)==inventory_transaction::CONFLICT);
    changed=p;++changed.worldActorDigest;
    assert(inventory_transaction::remember(journal,changed)==inventory_transaction::CONFLICT);
    InvSnapshotHeader before;memset(&before,0,sizeof(before));
    before.type=PKT_INV_SNAPSHOT;before.ownerId=1;before.cType=1;before.cIndex=91;before.cSerial=2;
    before.revision=8;before.flags=INV_FLAG_WORLD_BEFORE|INV_FLAG_COMPLETE;before.digest=2166136261u;
    assert(nativePacketValid(&before,sizeof(before),GAME_RELIABLE,true,1));
    assert(nativeEnvironmentInventoryControl(&before,sizeof(before),true,1));
    assert(!nativeEnvironmentInventoryControl(&before,sizeof(before),false,1));
    assert(!nativePacketValid(&before,sizeof(before),GAME_RELIABLE,false,1));
    before.flags|=INV_FLAG_TRANSACTION;
    assert(!nativePacketValid(&before,sizeof(before),GAME_RELIABLE,true,1));
    before.flags=INV_FLAG_WORLD_BEFORE|INV_FLAG_COMPLETE|INV_FLAG_TRUNCATED;
    assert(!nativePacketValid(&before,sizeof(before),GAME_RELIABLE,true,1));
    before.flags=INV_FLAG_WORLD_BEFORE|INV_FLAG_COMPLETE;before.cType=0;
    assert(!nativePacketValid(&before,sizeof(before),GAME_RELIABLE,true,1));
    InvSnapshotHeader committedBefore=before;committedBefore.ownerId=0;committedBefore.cType=1;
    assert(nativePacketValid(&committedBefore,sizeof(committedBefore),GAME_RELIABLE,false,0));
    assert(nativeEnvironmentInventoryControl(&committedBefore,sizeof(committedBefore),false,0));
    assert(!nativeEnvironmentInventoryControl(&committedBefore,sizeof(committedBefore),true,0));
    assert(!nativePacketValid(&committedBefore,sizeof(committedBefore),GAME_RELIABLE,true,0));
    committedBefore.ownerId=1;
    assert(!nativePacketValid(&committedBefore,sizeof(committedBefore),GAME_RELIABLE,false,1));
    InvSnapshotHeader result=before;result.ownerId=0;result.cType=1;
    const u8 worldResultFlags=INV_FLAG_WORLD_AFTER|INV_FLAG_TRANSACTION|INV_FLAG_CHECKPOINT|INV_FLAG_COMPLETE;
    result.flags=worldResultFlags;
    assert(nativePacketValid(&result,sizeof(result),GAME_RELIABLE,false,0));
    assert(nativeEnvironmentInventoryControl(&result,sizeof(result),false,0));
    assert(!nativeEnvironmentInventoryControl(&result,sizeof(result),true,0));
    InvSnapshotHeader ordinary=result;ordinary.flags=INV_FLAG_COMPLETE|INV_FLAG_TRANSACTION|INV_FLAG_CHECKPOINT;
    assert(nativePacketValid(&ordinary,sizeof(ordinary),GAME_RELIABLE,false,0));
    assert(!nativeEnvironmentInventoryControl(&ordinary,sizeof(ordinary),false,0));
    ordinary.flags=INV_FLAG_CHECKPOINT_ACK;ordinary.ownerId=2;ordinary.digest=0;
    assert(nativePacketValid(&ordinary,sizeof(ordinary),GAME_RELIABLE,true,2));
    assert(!nativeEnvironmentInventoryControl(&ordinary,sizeof(ordinary),true,2));
    assert(!nativePacketValid(&result,sizeof(result),GAME_RELIABLE,true,0));
    result.ownerId=1;
    assert(!nativePacketValid(&result,sizeof(result),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&result,sizeof(result),GAME_RELIABLE,false,1));
    result.ownerId=0;result.flags=worldResultFlags & ~INV_FLAG_CHECKPOINT;
    assert(!nativePacketValid(&result,sizeof(result),GAME_RELIABLE,false,0));
    result.flags=worldResultFlags & ~INV_FLAG_TRANSACTION;
    assert(!nativePacketValid(&result,sizeof(result),GAME_RELIABLE,false,0));
    result.flags=worldResultFlags|INV_FLAG_TRUNCATED;
    assert(!nativePacketValid(&result,sizeof(result),GAME_RELIABLE,false,0));
    result.flags=worldResultFlags|INV_FLAG_WORLD_BEFORE;
    assert(!nativePacketValid(&result,sizeof(result),GAME_RELIABLE,false,0));
    result.flags=worldResultFlags;result.cType=2;
    assert(!nativePacketValid(&result,sizeof(result),GAME_RELIABLE,false,0));
    InvXferAckPacket ack;memset(&ack,0,sizeof(ack));
    ack.type=PKT_INV_XFER_ACK;ack.operation=INV_OP_WORLD_PICKUP;ack.xferOwnerId=1;
    ack.xferId=7;ack.requested=1;ack.wallet=-1;
    ack.worldToken=p.worldToken;ack.worldLoadId=p.worldLoadId;
    InvXferAckPacket unscoped=ack;unscoped.worldToken=0;
    assert(!nativePacketValid(&unscoped,sizeof(unscoped),GAME_RELIABLE,false,0));
    unscoped=ack;unscoped.worldLoadId=0;
    assert(!nativePacketValid(&unscoped,sizeof(unscoped),GAME_RELIABLE,false,0));
    assert(nativePacketValid(&ack,sizeof(ack),GAME_RELIABLE,false,0));
    assert(nativeEnvironmentInventoryControl(&ack,sizeof(ack),false,0));
    assert(!nativeEnvironmentInventoryControl(&ack,sizeof(ack),true,0));
    assert(!nativeEnvironmentInventoryControl(&ack,sizeof(ack),false,1));
    assert(!nativeEnvironmentInventoryControl(&unscoped,sizeof(unscoped),false,0));
    assert(!nativeEnvironmentInventoryControl(&ack,sizeof(ack)-1,false,0));
    assert(!nativePacketValid(&ack,(unsigned)offsetof(InvXferAckPacket,worldCheckpoint),GAME_RELIABLE,false,0));
    assert(!nativePacketValid(&ack,(unsigned)offsetof(InvXferAckPacket,worldToken),GAME_RELIABLE,false,0));
    ack.applied=1;ack.verdict=XFER_ACK_ACCEPT;
    ack.worldCheckpoint=9;ack.worldEpoch=4;ack.worldDigest=789;
    assert(nativePacketValid(&ack,sizeof(ack),GAME_RELIABLE,false,0));
    assert(nativeEnvironmentInventoryControl(&ack,sizeof(ack),false,0));
    InvXferAckPacket ordinaryAck=ack;ordinaryAck.operation=INV_OP_TRANSFER;
    ordinaryAck.worldToken=0;ordinaryAck.worldLoadId=ordinaryAck.worldCheckpoint=ordinaryAck.worldEpoch=ordinaryAck.worldDigest=0;
    assert(nativePacketValid(&ordinaryAck,sizeof(ordinaryAck),GAME_RELIABLE,false,0));
    assert(!nativeEnvironmentInventoryControl(&ordinaryAck,sizeof(ordinaryAck),false,0));
    ack.worldCheckpoint=0;assert(!nativeValueValid(ack));ack.worldCheckpoint=9;
    ack.worldEpoch=0;assert(!nativeValueValid(ack));ack.worldEpoch=4;
    ack.worldDigest=0;assert(!nativeValueValid(ack));ack.worldDigest=789;
    ack.operation=INV_OP_EXTRACT;assert(!nativeValueValid(ack));ack.operation=INV_OP_WORLD_PICKUP;
    ack.verdict=XFER_ACK_REJECT;assert(!nativeValueValid(ack));
    ack.verdict=XFER_ACK_PARTIAL;ack.requested=2;assert(!nativeValueValid(ack));
    InvItemEntry kit[2],after[3],item;memset(kit,0,sizeof(kit));memset(after,0,sizeof(after));memset(&item,0,sizeof(item));
    strcpy(kit[0].stringID,"saved-equipped-kit");kit[0].itemType=2;kit[0].quantity=1;kit[0].equipped=1;
    strcpy(item.stringID,"original-group-child");item.itemType=4;item.quantity=1;item.level=GRADE_NA;
    after[0]=kit[0];after[1]=item;
    assert(inventory_transaction::pickupConserved(kit,1,after,2,item,1));
    assert(after[1].quantity==1); // proof never edits its caller's actual post-image
    assert(!inventory_transaction::pickupConserved(kit,1,after,2,item,0));
    assert(!inventory_transaction::pickupConserved(kit,1,after,2,item,2));
    after[1].parentIdx=2;
    assert(!inventory_transaction::pickupConserved(kit,1,after,2,item,1));
    after[1].parentIdx=0;
    after[0].quality=1;assert(!inventory_transaction::pickupConserved(kit,1,after,2,item,1));
    after[0]=kit[0];after[1].quantity=2;
    assert(!inventory_transaction::pickupConserved(kit,1,after,2,item,1));
    assert(after[1].quantity==2); // failed proof also restores its scratch delta
    after[1]=item;after[0].quantity=0;
    assert(!inventory_transaction::pickupConserved(kit,1,after,2,item,1));
    memset(kit,0,sizeof(kit));strcpy(kit[0].stringID,"saved-bag");kit[0].itemType=46;kit[0].quantity=1;
    kit[1]=item;kit[1].quantity=3;kit[1].parentIdx=1;
    after[0]=kit[0];after[1]=kit[1];after[1].quantity=4;
    assert(inventory_transaction::pickupConserved(kit,2,after,2,item,1));
    after[2]=item;strcpy(after[2].stringID,"unrelated-extra-item");
    assert(!inventory_transaction::pickupConserved(kit,2,after,3,item,1));
}
struct WorldPickupVerdictFixture { coop::InvXferAckPacket pkt; };
static void worldPickupConnectionRetirement() {
    using namespace coop;
    using namespace coop::inventory_transaction;
    typedef WorldPickupVerdictFixture Verdict;
    std::map<OperationId,InvXferPacket> requests;
    std::map<OperationId,Verdict> verdicts;
    InvXferPacket p;memset(&p,0,sizeof(p));
    p.ownerId=1;p.xferId=1;p.operation=INV_OP_WORLD_PICKUP;p.worldDigest=123;
    p.worldToken=99;p.worldLoadId=7;p.quantity=1;
    p.type=PKT_INV_XFER;p.dType=1;p.dIndex=91;p.dSerial=2;p.itemType=4;p.level=GRADE_NA;
    p.sourceRevision=3;p.actorRevision=8;p.worldObjectId=11;p.worldScopeId=2;
    p.worldActorDigest=456;p.worldRegionX=20;p.worldRegionZ=32;
    strcpy(p.stringID,"original-group-child");
    assert(remember(requests,p)==FIRST);
    Verdict accepted;memset(&accepted,0,sizeof(accepted));
    accepted.pkt.operation=INV_OP_WORLD_PICKUP;accepted.pkt.verdict=XFER_ACK_ACCEPT;
    accepted.pkt.xferOwnerId=p.ownerId;accepted.pkt.xferId=p.xferId;accepted.pkt.requested=1;
    accepted.pkt.worldToken=p.worldToken;accepted.pkt.worldLoadId=p.worldLoadId;
    accepted.pkt.worldCheckpoint=9;accepted.pkt.worldEpoch=4;accepted.pkt.worldDigest=789;
    accepted.pkt.type=PKT_INV_XFER_ACK;accepted.pkt.wallet=-1;accepted.pkt.applied=1;
    verdicts[operationId(p)]=accepted;
    InvXferPacket rejected=p;rejected.xferId=2;
    assert(remember(requests,rejected)==FIRST);
    Verdict refused=accepted;refused.pkt.xferId=rejected.xferId;
    refused.pkt.verdict=XFER_ACK_REJECT;
    refused.pkt.applied=0;
    refused.pkt.worldCheckpoint=refused.pkt.worldEpoch=refused.pkt.worldDigest=0;
    verdicts[operationId(rejected)]=refused;
    InvXferPacket ordinary=p;ordinary.xferId=3;ordinary.operation=INV_OP_EXTRACT;
    ordinary.worldToken=0;ordinary.worldLoadId=0;
    assert(remember(requests,ordinary)==FIRST);
    Verdict legacy=refused;legacy.pkt.operation=INV_OP_EXTRACT;
    verdicts[operationId(ordinary)]=legacy;
    InvXferPacket other=ordinary;other.ownerId=2;
    assert(remember(requests,other)==FIRST);verdicts[operationId(other)]=legacy;
    retireConnectionTransactions(requests,verdicts,1,false,INV_OP_WORLD_PICKUP);
    assert(!requests.count(operationId(ordinary)) && !verdicts.count(operationId(ordinary)));
    assert(requests.count(operationId(other)) && verdicts.count(operationId(other)));
    assert(remember(requests,p)==RETRY && remember(requests,rejected)==RETRY);
    InvXferPacket changed=p;++changed.worldDigest;
    assert(remember(requests,changed)==CONFLICT);
    // HOST stays live with another JOIN; a fresh process reuses owner1/id1
    // after its new LOAD_GO. Neither old terminal verdict owns the new intent.
    InvXferPacket fresh=p;++fresh.worldLoadId;
    assert(remember(requests,fresh)==FIRST);
    assert(!verdicts.count(operationId(fresh)));
    assert(!worldPickupAckMatches(fresh,accepted.pkt));
    InvXferPacket freshRejected=rejected;++freshRejected.worldLoadId;
    assert(remember(requests,freshRejected)==FIRST);
    assert(!worldPickupAckMatches(freshRejected,refused.pkt));
    assert(worldPickupAckMatches(p,accepted.pkt));
    Verdict newVerdict=accepted;newVerdict.pkt.worldLoadId=fresh.worldLoadId;
    newVerdict.pkt.worldCheckpoint=10;verdicts[operationId(fresh)]=newVerdict;
    assert(worldPickupAckMatches(fresh,newVerdict.pkt));
    assert(remember(requests,fresh)==RETRY);
    changed=fresh;++changed.worldActorDigest;assert(remember(requests,changed)==CONFLICT);
    changed=fresh;++changed.worldScopeId;assert(remember(requests,changed)==CONFLICT);
    // A different world is a separate operation even if load and counter repeat.
    InvXferPacket newWorld=fresh;++newWorld.worldToken;
    assert(remember(requests,newWorld)==FIRST);
    assert(!worldPickupAckMatches(newWorld,newVerdict.pkt));
    retireConnectionTransactions(requests,verdicts,OWNER_ID_ALL,true,INV_OP_WORLD_PICKUP);
    assert(!requests.count(operationId(other)) && !verdicts.count(operationId(other)));
    assert(remember(requests,p)==RETRY && remember(requests,fresh)==RETRY);
    assert(verdicts[operationId(p)].pkt.worldCheckpoint==9);
    assert(verdicts[operationId(fresh)].pkt.worldCheckpoint==10);
    assert(verdicts[operationId(rejected)].pkt.verdict==XFER_ACK_REJECT);
}
int main() {
    using namespace coop;
    environmentControlsRejectObjectTails();
    historicalEnvironmentFrames();
    scopedActorCheckpointFrames();
    streamedGroupPlacementFrames();
    assert(!nativeEnvironmentInventoryControl(0,0,false,0));
    assert(!nativeEnvironmentInventoryControl(0,sizeof(InvXferPacket),true,1));
    worldPickupFramesAndConservation();
    worldPickupConnectionRetirement();
    MoneyDeltaPacket p; memset(&p, 0, sizeof(p)); p.type=PKT_MONEY_DELTA; p.ownerId=1;
    assert(nativePacketValid(&p,sizeof(p),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&p,sizeof(p)+1,GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&p,sizeof(p),GAME_STATE,true,1));
    assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,true,2));
    assert(!nativeEnvironmentInventoryControl(&p,sizeof(p),true,1));
    assert(!nativePacketValid(&p,sizeof(p),GAME_RELIABLE,false,1));
    SaveFileHeader s; memset(&s,0,sizeof(s)); s.type=PKT_SAVE_FILE;
    assert(!nativePacketValid(&s,sizeof(s),SAVE_BULK,false,0));
    NativeReplay r; assert(r.accept(1)); assert(!r.accept(1)); assert(!r.accept(0)); assert(r.accept(2));
    assert(sizeof(NativeFrame)+sizeof(EntityBatchHeader)+ENTITY_BATCH_MAX*sizeof(EntityState)<=COOP_NET_MAX_STATE_MESSAGE);
    CamHintPacket cam;memset(&cam,0,sizeof(cam));cam.type=PKT_CAM_HINT;cam.ownerId=1;
    u32 nanBits=0x7fc00000u;memcpy(&cam.x,&nanBits,sizeof(nanBits));
    assert(!nativePacketValid(&cam,sizeof(cam),GAME_STATE,true,1));
    InvItemEntry rows[2];memset(rows,0,sizeof(rows));rows[0].parentIdx=2;rows[1].parentIdx=1;
    assert(!nativeInventoryValid(rows,2));
    rows[1].parentIdx=0;assert(nativeInventoryValid(rows,2));
    assert(nativeSessionType(PKT_LOAD_GO) && nativeSessionType(PKT_WORLD_READY));
    assert(!nativeSessionType(PKT_EVENT) && !nativeSessionType(PKT_ENTITY_BATCH));
    // Latejoin replay must remain reliable world data, not readiness-bypassing
    // control traffic. These fixtures exercise the actual framing validator.
    BuildPlacePacket place;memset(&place,0,sizeof(place));place.type=PKT_BUILD_PLACE;place.ownerId=0;place.seq=1;strcpy(place.sid,"test-building");
    assert(!nativeSessionType(place.type));
    assert(nativePacketValid(&place,sizeof(place),GAME_RELIABLE,false,0));
    assert(!nativePacketValid(&place,sizeof(place),SAVE_BULK,false,0));
    BuildRemovePacket remove;memset(&remove,0,sizeof(remove));remove.type=PKT_BUILD_REMOVE;remove.ownerId=0;remove.seq=2;
    assert(!nativeSessionType(remove.type));
    assert(nativePacketValid(&remove,sizeof(remove),GAME_RELIABLE,false,0));
    // READY and admission ACK share GAME_RELIABLE with retained world data;
    // their session scope is what allows the real sender to bypass that gate.
    WorldReadyPacket ready;memset(&ready,0,sizeof(ready));ready.type=PKT_WORLD_READY;ready.ownerId=1;ready.loadId=701;ready.worldToken=91;
    assert(nativeSessionType(ready.type));
    assert(nativePacketValid(&ready,sizeof(ready),GAME_RELIABLE,true,1));
    ready.loadId=0;assert(!nativePacketValid(&ready,sizeof(ready),GAME_RELIABLE,true,1));
    ready.loadId=701;ready.worldToken=0;assert(!nativePacketValid(&ready,sizeof(ready),GAME_RELIABLE,true,1));
    SessionAckPacket ack;memset(&ack,0,sizeof(ack));ack.type=PKT_SESSION_ACK;ack.ownerId=1;
    assert(nativeSessionType(ack.type));
    assert(nativePacketValid(&ack,sizeof(ack),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&ack,sizeof(ack),GAME_RELIABLE,false,1));
    // Presence authority allows a guest to census its own cells, including an
    // empty census that clears a previous existence claim. Origin stays bound.
    NpcCensusHeader census;memset(&census,0,sizeof(census));census.type=PKT_NPC_CENSUS;census.ownerId=1;
    assert(nativePacketValid(&census,sizeof(census),GAME_RELIABLE,true,1));
    assert(nativePacketValid(&census,sizeof(census),GAME_RELIABLE,false,1));
    assert(!nativePacketValid(&census,sizeof(census),GAME_RELIABLE,true,2));
    assert(!nativePacketValid(&census,sizeof(census),GAME_STATE,true,1));
    census.count=1;assert(!nativePacketValid(&census,sizeof(census),GAME_RELIABLE,true,1));
    SpawnReqPacket spawnReq;memset(&spawnReq,0,sizeof(spawnReq));spawnReq.type=PKT_SPAWN_REQ;spawnReq.ownerId=0;
    spawnReq.targetOwner=1;
    assert(nativePacketValid(&spawnReq,sizeof(spawnReq),GAME_RELIABLE,false,0));
    assert(!nativePacketValid(&spawnReq,sizeof(spawnReq),GAME_RELIABLE,false,1));
    spawnReq.targetOwner=MAX_PLAYERS;assert(!nativePacketValid(&spawnReq,sizeof(spawnReq),GAME_RELIABLE,false,0));
    spawnReq.targetOwner=0;assert(!nativePacketValid(&spawnReq,sizeof(spawnReq),GAME_RELIABLE,false,0));
    SpawnInfoPacket spawnInfo;memset(&spawnInfo,0,sizeof(spawnInfo));spawnInfo.type=PKT_SPAWN_INFO;spawnInfo.ownerId=1;
    assert(nativePacketValid(&spawnInfo,sizeof(spawnInfo),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&spawnInfo,sizeof(spawnInfo),GAME_RELIABLE,true,2));
    spawnInfo.requestorId=MAX_PLAYERS;assert(!nativePacketValid(&spawnInfo,sizeof(spawnInfo),GAME_RELIABLE,true,1));
    spawnInfo.requestorId=1;assert(!nativePacketValid(&spawnInfo,sizeof(spawnInfo),GAME_RELIABLE,true,1));
    SpeedPacket speed;memset(&speed,0,sizeof(speed));speed.type=PKT_SPEED_REQ;
    speed.ownerId=1;speed.seq=1;speed.speed=1;speed.flags=SPEED_COMMAND|SPEED_PAUSED;
    assert(nativePacketValid(&speed,sizeof(speed),GAME_RELIABLE,true,1));
    speed.flags=SPEED_IN_COMBAT;assert(nativePacketValid(&speed,sizeof(speed),GAME_RELIABLE,true,1));
    speed.type=PKT_SPEED_SET;speed.ownerId=0;speed.flags=SPEED_COMMAND|SPEED_PAUSED;
    assert(!nativePacketValid(&speed,sizeof(speed),GAME_RELIABLE,false,0));
    speed.flags=SPEED_PAUSED;assert(nativePacketValid(&speed,sizeof(speed),GAME_RELIABLE,false,0));
    FixturePacket fixture;memset(&fixture,0,sizeof(fixture));fixture.type=PKT_FIXTURE;
    fixture.ownerId=0;fixture.hand[3]=77;strcpy(fixture.sid,"work-fixture");
    assert(nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    fixture.poseActor.type=1;fixture.poseActor.container=9;fixture.poseActor.index=2;fixture.poseActor.serial=5;
    assert(nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    fixture.sid[0]=0;assert(!nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    strcpy(fixture.sid,"work-fixture");strcpy(fixture.ownerSid,"fixture-owner");
    assert(!nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    fixture.poseFlags=POSE_FIXTURE_OWNER_PRESENT;
    assert(!nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    fixture.poseFlags=POSE_FIXTURE_VALID|POSE_FIXTURE_OWNER_PRESENT;
    assert(nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    fixture.town.type=13;fixture.town.index=3;assert(!nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    strcpy(fixture.townSid,"fixture-town");
    assert(nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    // Native TownBase identity can live entirely in the container fields.
    fixture.town.container=21;fixture.town.containerSerial=3362915072u;fixture.town.index=0;
    assert(nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    fixture.town.type=85;
    assert(nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    fixture.townSid[0]=0;
    assert(!nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    strcpy(fixture.townSid,"fixture-town");fixture.town.type=1;fixture.town.index=3;
    assert(!nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    memset(&fixture.town,0,sizeof(fixture.town));
    assert(!nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    fixture.townSid[0]=0;
    assert(nativePacketValid(&fixture,sizeof(fixture),GAME_RELIABLE,false,0));
    // Procedural reconciliation is authenticated reliable session traffic before READY.
    ProceduralPacket proc;memset(&proc,0,sizeof(proc));proc.type=PKT_PROCEDURAL;
    proc.ownerId=1;proc.worldToken=91;proc.loadId=701;proc.operation=PROC_REQUEST;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    proc.scopeId=1;
    assert(sizeof(ProceduralObject)==274 && sizeof(ProceduralPacket)==316);
    assert(nativeSessionType(proc.type) && nativeLane(proc.type)==GAME_RELIABLE);
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&proc,sizeof(proc)-1,GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&proc,sizeof(proc)+1,GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_STATE,true,1));
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,2));
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,1));
    proc.operation=PROC_RETIRE;
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&proc,sizeof(proc),SAVE_BULK,true,1));
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,1));
    proc.ownerId=0;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.ownerId=1;proc.epoch=1;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    proc.epoch=0;proc.operation=PROC_SCOPE_COMMIT;proc.count=2;proc.scopeId=0;proc.digest=123;
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    proc.digest=0;assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));proc.digest=123;
    proc.scopeId=1;assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));proc.scopeId=0;
    assert(!nativePacketValid(&proc,sizeof(proc),SAVE_BULK,true,1));
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,1));
    proc.regionX=1;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    proc.regionX=0;proc.count=0;
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    proc.count=257;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    proc.count=1;proc.worldToken=0;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    proc.worldToken=91;proc.loadId=0;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    proc.loadId=701;proc.count=0;
    proc.operation=PROC_ACK;proc.epoch=3;proc.scopeId=1;
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    proc.operation=PROC_BEGIN;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,true,1));
    proc.ownerId=0;
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.operation=PROC_END;
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.operation=PROC_ROW;proc.count=1;proc.object.id=1;
    proc.object.category=PROC_CATEGORY_CAMP_BED;strcpy(proc.object.sid,"16845-nodes_otto1.mod");
    proc.object.flags=PROC_OUTSIDE;proc.object.constructionProgress=1;
    proc.object.rotationW=1;
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.rotationW=0;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.rotationW=1;
    for(unsigned component=0;component<4;++component) {
        float* parts[]={&proc.object.rotationW,&proc.object.rotationX,&proc.object.rotationY,&proc.object.rotationZ};
        const float saved=*parts[component];
        memcpy(parts[component],&nanBits,sizeof(nanBits));
        assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
        u32 infBits=0x7f800000u;memcpy(parts[component],&infBits,sizeof(infBits));
        assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
        *parts[component]=saved;
    }
    proc.object.rotationX=0.6f;proc.object.rotationW=0.8f;
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.rotationX=-6;proc.object.rotationW=-8;
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.rotationX=0;proc.object.rotationW=1;
    proc.object.flags|=PROC_OWNER;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    strcpy(proc.object.ownerSid,"owner");
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.flags|=PROC_INSIDE;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    strcpy(proc.object.insideSid,"4092-TwoStorey.mod");
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.insideSid[0]=0;
    proc.object.flags=PROC_OUTSIDE|PROC_OWNER;
    memcpy(&proc.object.insideX,&nanBits,sizeof(nanBits));
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.insideX=0;proc.object.constructionProgress=1.01f;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.constructionProgress=1;memset(proc.object.sid,'x',sizeof(proc.object.sid));
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    strcpy(proc.object.sid,"16845-nodes_otto1.mod");proc.count=PROCEDURAL_OBJECTS_MAX+1;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.count=1;proc.epoch=0;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.epoch=3;proc.worldToken=0;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.worldToken=91;proc.loadId=0;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.loadId=701;proc.operation=0;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.operation=PROC_ROW;proc.object.id=0;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.id=1;proc.object.category=2;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.category=PROC_CATEGORY_CAMP_BED;proc.object.stateFlags=16;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.stateFlags=PROC_COMPLETE|PROC_NEST;proc.object.flags=16;
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    proc.object.flags=PROC_OWNER|PROC_OUTSIDE|PROC_TOWN;strcpy(proc.object.townSid,"town");
    assert(nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    memset(proc.object.townSid,'x',sizeof(proc.object.townSid));
    assert(!nativePacketValid(&proc,sizeof(proc),GAME_RELIABLE,false,0));
    // A committed HOST transaction may update its buyer's locally owned
    // pocket. A guest must never gain that authority by setting the flag.
    InvSnapshotHeader transaction;memset(&transaction,0,sizeof(transaction));
    transaction.type=PKT_INV_SNAPSHOT;transaction.flags=INV_FLAG_TRANSACTION|INV_FLAG_COMPLETE;transaction.revision=1;
    assert(nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,false,0));
    transaction.ownerId=1;
    assert(!nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,false,1));
    transaction.ownerId=0;transaction.revision=0;
    assert(!nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,false,0));
    transaction.revision=2;transaction.flags=INV_FLAG_CHECKPOINT_ACK;transaction.ownerId=1;
    assert(nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,false,1));
    transaction.ownerId=0;
    assert(!nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,true,0));
    transaction.ownerId=1;transaction.digest=1;
    assert(!nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,true,1));
    transaction.digest=0;transaction.flags|=INV_FLAG_COMPLETE;
    assert(!nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,true,1));
    transaction.ownerId=0;transaction.flags=INV_FLAG_TRANSACTION|INV_FLAG_CHECKPOINT|INV_FLAG_COMPLETE;
    assert(nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,false,0));
    transaction.flags|=INV_FLAG_TRUNCATED;
    assert(!nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,false,0));
    transaction.flags=INV_FLAG_COMPLETE;transaction.totalCount=1;
    assert(!nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,false,0));
    transaction.offset=2;
    assert(!nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,false,0));
    unsigned char chunk[sizeof(InvSnapshotHeader)+sizeof(InvItemEntry)];
    InvSnapshotHeader chunkHeader;memset(&chunkHeader,0,sizeof(chunkHeader));
    chunkHeader.type=PKT_INV_SNAPSHOT;chunkHeader.revision=3;chunkHeader.totalCount=513;
    chunkHeader.offset=512;chunkHeader.count=1;chunkHeader.flags=INV_FLAG_COMPLETE;
    InvItemEntry chunkRow;memset(&chunkRow,0,sizeof(chunkRow));strcpy(chunkRow.stringID,"bagged-stock");
    chunkRow.parentIdx=301;chunkRow.quantity=1;
    memcpy(chunk,&chunkHeader,sizeof(chunkHeader));memcpy(chunk+sizeof(chunkHeader),&chunkRow,sizeof(chunkRow));
    assert(nativePacketValid(chunk,sizeof(chunk),GAME_RELIABLE,false,0));
    chunkHeader.flags|=INV_FLAG_WORLD_BEFORE;chunkHeader.cType=1;chunkHeader.cIndex=91;
    memcpy(chunk,&chunkHeader,sizeof(chunkHeader));
    assert(nativeEnvironmentInventoryControl(chunk,sizeof(chunk),false,0));
    assert(!nativeEnvironmentInventoryControl(chunk,sizeof(chunk)-1,false,0));
    chunkHeader.flags=INV_FLAG_WORLD_BEFORE;chunkHeader.offset=0;chunkHeader.totalCount=513;
    chunkRow.parentIdx=0;memcpy(chunk,&chunkHeader,sizeof(chunkHeader));memcpy(chunk+sizeof(chunkHeader),&chunkRow,sizeof(chunkRow));
    assert(nativeEnvironmentInventoryControl(chunk,sizeof(chunk),false,0)); // incomplete chunks are control metadata only
    chunkHeader.flags=INV_FLAG_COMPLETE;chunkHeader.cType=0;chunkHeader.cIndex=0;chunkHeader.offset=512;
    memcpy(chunk,&chunkHeader,sizeof(chunkHeader));
    assert(!nativePacketValid(chunk,sizeof(chunk)-1,GAME_RELIABLE,false,0));
    chunkRow.parentIdx=513;memcpy(chunk+sizeof(chunkHeader),&chunkRow,sizeof(chunkRow));
    assert(!nativePacketValid(chunk,sizeof(chunk),GAME_RELIABLE,false,0));
    chunkRow.parentIdx=514;memcpy(chunk+sizeof(chunkHeader),&chunkRow,sizeof(chunkRow));
    assert(!nativePacketValid(chunk,sizeof(chunk),GAME_RELIABLE,false,0));
    transaction.offset=0;transaction.totalCount=INV_SNAPSHOT_ITEMS_MAX+1;
    assert(!nativePacketValid(&transaction,sizeof(transaction),GAME_RELIABLE,false,0));
    InvXferPacket operation;memset(&operation,0,sizeof(operation));operation.type=PKT_INV_XFER;
    operation.ownerId=1;operation.operation=INV_OP_BUY;operation.quantity=1;
    operation.sourceRevision=5;operation.actorRevision=8;operation.xferId=1;
    strcpy(operation.stringID,"native-stock");operation.quotedTotal=12;
    assert(nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,false,1));
    operation.actorRevision=0;assert(!nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,true,1));
    operation.actorRevision=8;operation.xferId=0;
    assert(!nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,true,1));
    operation.xferId=1;
    operation.operation=INV_OP_SELL;
    assert(nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,true,1));
    operation.actorRevision=0;
    assert(!nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,true,1));
    operation.operation=INV_OP_EXTRACT;
    assert(nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,true,1));
    operation.operation=INV_OP_BUY;operation.actorRevision=8;
    operation.quantity=0;assert(!nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,true,1));
    operation.quantity=1;operation.sourceRevision=0;
    assert(!nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,true,1));
    operation.sourceRevision=5;operation.quotedTotal=-1;
    assert(!nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,true,1));
    operation.quotedTotal=12;operation.operation=INV_OP_WORLD_PICKUP+1;
    assert(!nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,true,1));
    InvXferAckPacket verdict;memset(&verdict,0,sizeof(verdict));verdict.type=PKT_INV_XFER_ACK;
    verdict.operation=INV_OP_BUY;verdict.xferOwnerId=1;verdict.requested=1;verdict.applied=1;
    assert(nativePacketValid(&verdict,sizeof(verdict),GAME_RELIABLE,false,0));
    assert(!nativePacketValid(&verdict,sizeof(verdict),GAME_RELIABLE,true,0));
    verdict.applied=2;assert(!nativePacketValid(&verdict,sizeof(verdict),GAME_RELIABLE,false,0));
    // A drag selection and its partial native commit retain their full quantities
    // on the existing wire; they are not rewritten into one-unit operations.
    operation.operation=INV_OP_BUY;operation.quantity=65535;operation.quotedTotal=65535;
    assert(nativePacketValid(&operation,sizeof(operation),GAME_RELIABLE,true,1));
    verdict.requested=65535;verdict.applied=2;verdict.verdict=XFER_ACK_PARTIAL;
    assert(nativePacketValid(&verdict,sizeof(verdict),GAME_RELIABLE,false,0));
    // Guest door packets are requests to HOST, never durable peer state.
    DoorPacket door;memset(&door,0,sizeof(door));door.type=PKT_DOOR;door.ownerId=1;
    door.doorIndex=-1;
    assert(nativePacketValid(&door,sizeof(door),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&door,sizeof(door),GAME_RELIABLE,false,1));
    door.ownerId=0;
    assert(nativePacketValid(&door,sizeof(door),GAME_RELIABLE,false,0));
    assert(!nativePacketValid(&door,sizeof(door),GAME_RELIABLE,true,0));
    EnvironmentItemPacket env;memset(&env,0,sizeof(env));env.type=PKT_ENVIRONMENT_ITEMS;
    env.ownerId=1;env.worldToken=99;env.loadId=7;env.scopeId=4;env.regionX=22;env.regionZ=32;
    env.operation=ENV_REQUEST;
    assert(nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));
    assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,1));
    assert(!nativePacketValid(&env,sizeof(env),GAME_STATE,true,1));
    assert(!nativePacketValid(&env,sizeof(env)-1,GAME_RELIABLE,true,1));
    env.scopeId=0;assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));
    env.scopeId=4;env.worldToken=0;assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));
    env.worldToken=99;env.loadId=0;assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));
    env.loadId=7;env.targetId=2;assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));
    env.targetId=0;env.regionX=4097;assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));
    env.regionX=22;env.operation=ENV_SCOPE_COMMIT;env.scopeId=0;env.regionX=env.regionZ=0;env.count=2;
    assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));env.digest=123;
    assert(nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));
    env.scopeId=1;assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));env.scopeId=0;
    env.count=257;assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));env.count=2;
    env.epoch=1;assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));
    env.epoch=0;env.count=0;env.scopeId=4;env.regionX=22;env.regionZ=32;env.operation=ENV_ACK;
    env.epoch=5;env.digest=123;
    assert(nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,1));
    env.ownerId=0;env.targetId=1;env.operation=ENV_BEGIN;
    assert(nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,0));
    assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,true,0));
    env.operation=ENV_ROW;env.count=1;env.object.id=42;env.object.item.quantity=2;
    env.object.item.itemType=4;strcpy(env.object.item.stringID,"native-food");
    env.object.rotationW=1;env.object.condition=100;env.object.flags=ENV_FIXED|ENV_VISIBLE;
    assert(nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,0));
    env.object.item.quantity=0;assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,0));
    env.object.item.quantity=2;env.object.item.parentIdx=1;
    assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,0));
    env.object.item.parentIdx=0;env.object.rotationW=0;
    assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,0));
    env.object.rotationW=1;memcpy(&env.object.x,&nanBits,sizeof(nanBits));
    assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,0));
    env.object.x=0;env.count=ENVIRONMENT_ITEMS_MAX+1;
    assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,0));
    env.count=1;memset(&env.object.item,0,sizeof(env.object.item));
    env.object.condition=0;env.object.flags=0;
    env.object.group.present=1;env.object.group.rotationW=1;
    strcpy(env.object.group.sid,"native-placement-group");
    strcpy(env.object.group.source,"zone-native-fixture");
    strcpy(env.object.group.instance,"placed-on-table");
    env.object.group.respawnTime=75.25f;
    assert(nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,0)); // authenticated explicit empty slot
    assert(!nativePacketValid(&env,sizeof(env),GAME_STATE,false,0));
    env.ownerId=1;assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,1)); // guest cannot erase HOST item
    env.ownerId=0;env.object.item.quantity=1;
    assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,0)); // empty slot cannot carry a ghost stack
    env.object.item.quantity=0;env.object.group.occupied=1;
    assert(!nativePacketValid(&env,sizeof(env),GAME_RELIABLE,false,0)); // occupied slot requires real item identity
    return 0;
}


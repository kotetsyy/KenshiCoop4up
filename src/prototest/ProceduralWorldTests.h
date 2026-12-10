#ifndef KENSHICOOP_PROCEDURAL_WORLD_TESTS_H
#define KENSHICOOP_PROCEDURAL_WORLD_TESTS_H
#include "../plugin/core/ProceduralWorldState.h"
#include <cstdio>
#include <cstring>
#include <limits>
#include <cstddef>

namespace procedural_test {
inline coop::ProceduralObject bed(coop::u64 id) {
    coop::ProceduralObject o = {}; o.id = id; o.category = coop::PROC_CATEGORY_CAMP_BED;
    std::strcpy(o.sid, "16845-nodes_otto1.mod"); o.flags = coop::PROC_OUTSIDE;
    o.rotationW = 1.0f;
    o.stateFlags = coop::PROC_COMPLETE; o.constructionProgress = 1.0f; return o;
}
inline coop::ProceduralPacket packet(coop::u8 op, coop::u32 epoch,
                                     const std::vector<coop::ProceduralObject>& rows) {
    coop::ProceduralPacket p = {}; p.type = coop::PKT_PROCEDURAL; p.worldToken = 11;
    p.loadId = 3; p.scopeId = 1; p.regionX = -7; p.regionZ = 5; p.epoch = epoch; p.operation = op;
    p.count = (coop::u32)rows.size(); p.digest = coop::procedural::snapshotDigest(rows); return p;
}
inline bool assemble(coop::procedural::RegionSnapshot& snapshot,
                     const std::vector<coop::ProceduralObject>& rows) {
    snapshot.reset(11,3,-7,5,1);
    coop::ProceduralPacket p=packet(coop::PROC_BEGIN,7,rows);
    if (!snapshot.accept(p)) return false;
    p.operation=coop::PROC_ROW;
    for (unsigned i=0;i<rows.size();++i) {
        p.object=rows[i]; if (!snapshot.accept(p)) return false;
    }
    p.operation=coop::PROC_END;
    return snapshot.accept(p) && snapshot.complete();
}
inline void check(bool ok, const char* name, int& failures) {
    if (!ok) { std::printf("FAIL procedural: %s\n", name); ++failures; }
}
}

inline int testProceduralWorldState() {
    using namespace coop; using namespace coop::procedural; using namespace procedural_test;
    int failures = 0;
#define PROC_CHECK(name, condition) procedural_test::check((condition), name, failures)
    PROC_CHECK("native loaded region policy includes reported outside Hub cell", managedBedRegion(22,32));
    PROC_CHECK("native loaded region policy has no coordinate allowlist", managedBedRegion(-7,5) && managedBedRegion(0,0));
    PROC_CHECK("procedural packed wire scope layout is explicit",
        sizeof(ProceduralObject)==274 && sizeof(ProceduralPacket)==316 &&
        offsetof(ProceduralPacket,scopeId)==17 && offsetof(ProceduralPacket,object)==42);
    {
        LocalRegionScope local;
        PROC_CHECK("unobserved local region has no authority", local.current()==0 && local.floor()==0);
        PROC_CHECK("legacy missing native witness still starts a fresh scope",
            local.observe(true,0) && local.current()==1);
        PROC_CHECK("stable legacy witness and retries do not advance nonce",
            !local.observe(true,0) && local.current()==1);
        PROC_CHECK("available native witness starts fresh incarnation",
            local.observe(true,7) && local.current()==2);
        PROC_CHECK("stable positive native witness does not advance nonce",
            !local.observe(true,7) && local.current()==2);
        PROC_CHECK("same-coordinate native reload advances nonce without observed absence",
            local.observe(true,8) && local.current()==3);
        PROC_CHECK("losing a reliable witness invalidates previous local scope",
            local.observe(true,0) && local.current()==4);
        PROC_CHECK("native absence revokes authority but retains nonce floor",
            local.observe(false,0) && local.current()==0 && local.floor()==4);
        PROC_CHECK("repeated absence consumes no new incarnation",
            !local.observe(false,0) && local.floor()==4);
        PROC_CHECK("returning same source witness cannot resurrect retired scope",
            local.observe(true,0) && local.current()==5);
    }
    {
        std::vector<ProceduralObject> outsideRows; outsideRows.push_back(bed(41));
        RegionSnapshot outside; outside.reset(11,3,22,32,1);
        ProceduralPacket p=packet(PROC_BEGIN,7,outsideRows); p.regionX=22; p.regionZ=32;
        PROC_CHECK("outside Hub snapshot begins", outside.accept(p) && !outside.complete());
        p.operation=PROC_ROW; p.object=outsideRows[0];
        PROC_CHECK("outside Hub snapshot row does not certify before END", outside.accept(p) && !outside.complete());
        ProceduralPacket wrong=p; wrong.regionX=20;
        PROC_CHECK("Hub traffic cannot contaminate outside snapshot", !outside.accept(wrong) && !outside.complete());
        p.operation=PROC_END;
        PROC_CHECK("outside Hub exact snapshot completes", outside.accept(p) && outside.complete());
        p.loadId++;
        PROC_CHECK("outside Hub reconnect fence rejects old assembly scope", !outside.accept(p) && outside.complete());
    }
    {
        // Consumer barrier: a queued native generation/reset between scans must
        // revoke READY even when wire epoch, ACK and membership are unchanged.
        NativeCensusFence census;
        PROC_CHECK("uncaptured native scope cannot certify", !census.current(7));
        census.begin(7); census.finish(true,7);
        PROC_CHECK("stable complete native scope certifies its revision", census.current(7));
        PROC_CHECK("deferred native work revokes an already committed scope immediately", !census.current(8));
        census.begin(8);
        PROC_CHECK("reload begins without inheriting the old complete census", !census.current(8));
        census.finish(false,8);
        PROC_CHECK("incomplete native loaded registry cannot recertify old ACKs", !census.current(8));
        census.begin(8); census.finish(true,9);
        PROC_CHECK("generation crossing the full native census cannot certify", !census.current(9));
        census.begin(9); census.finish(true,9);
        PROC_CHECK("complete stable reload can recertify the current scope", census.current(9));
        census.reset();
        PROC_CHECK("reconnect requires a new census even at the same native revision", !census.current(9));
        std::vector<ProceduralObject> nativeRows; nativeRows.push_back(bed(81));
        RegionSnapshot region; region.reset(11,3,-7,5,1);
        ProceduralPacket p=packet(PROC_BEGIN,4,nativeRows); region.accept(p);
        p.operation=PROC_ROW; p.object=nativeRows[0]; region.accept(p);
        p.operation=PROC_END; region.accept(p); region.markAcknowledged();
        PeerScope peer; peer.reset(11,3);
        p=packet(PROC_REQUEST,0,nativeRows); p.count=p.digest=0; peer.accept(p);
        p.operation=PROC_SCOPE_COMMIT; p.scopeId=0; p.regionX=p.regionZ=0; p.count=1; p.digest=peer.digest(); peer.accept(p);
        census.begin(10); census.finish(true,10);
        PROC_CHECK("current nonempty acknowledged region and scope can certify",
            region.acknowledged() && peer.committed() && census.current(10));
        PROC_CHECK("unchanged wire ACK and commit cannot hide new native deferred work",
            region.acknowledged() && peer.committed() && !census.current(11));
        p=packet(PROC_RETIRE,0,nativeRows); p.count=p.digest=0;
        PROC_CHECK("native unload retires the old committed membership", peer.accept(p) && !peer.committed());
        region.reset(11,3,-7,5,2); census.reset();
        PROC_CHECK("native unload discards the old complete assembly and census",
            !region.complete() && !region.acknowledged() && !census.current(11));
        p=packet(PROC_REQUEST,0,nativeRows); p.scopeId=2; p.count=p.digest=0; peer.accept(p);
        p=packet(PROC_BEGIN,5,nativeRows); p.scopeId=2; region.accept(p);
        p.operation=PROC_ROW; p.object=nativeRows[0]; region.accept(p);
        p.operation=PROC_END; region.accept(p); region.markAcknowledged();
        p.operation=PROC_SCOPE_COMMIT; p.scopeId=0; p.regionX=p.regionZ=0; p.epoch=0; p.digest=peer.digest(); p.count=1; peer.accept(p);
        census.begin(11); census.finish(true,11);
        PROC_CHECK("reloaded nonempty epoch certifies only after native recapture",
            region.epoch()==5 && region.acknowledged() && peer.committed() && census.current(11));
        region.reset(11,4,-7,5,1); peer.reset(11,4); census.reset();
        p=packet(PROC_END,5,nativeRows);
        PROC_CHECK("reconnect rejects old-load completion even with the same native revision",
            !region.accept(p) && !region.acknowledged() && !peer.committed() && !census.current(11));
    }
    PeerScope scope; scope.reset(11,3);
    std::vector<ProceduralObject> noRows;
    ProceduralPacket request=packet(PROC_REQUEST,0,noRows);
    request.count=request.digest=0;
    ProceduralPacket commit=request; commit.operation=PROC_SCOPE_COMMIT; commit.scopeId=0;
    commit.regionX=commit.regionZ=0; commit.count=1;
    PROC_CHECK("old known set cannot certify before same-lane commit", scope.accept(request) && !scope.committed());
    commit.digest=scope.digest();
    PROC_CHECK("current set commit accepted", scope.accept(commit) && scope.committed());
    PROC_CHECK("identical request retry preserves certification", scope.accept(request) && scope.committed());
    PROC_CHECK("identical scope commit retry is idempotent", scope.accept(commit) && scope.committed());
    ProceduralPacket nextRequest=request; nextRequest.regionX++;
    PROC_CHECK("new membership invalidates old commit", scope.accept(nextRequest) && !scope.committed());
    PROC_CHECK("old set size cannot recommit expanded scope", !scope.accept(commit) && !scope.committed());
    commit.count=2; commit.digest=scope.digest(); PROC_CHECK("expanded set commits", scope.accept(commit) && scope.committed());
    ProceduralPacket retire=request; retire.operation=PROC_RETIRE;
    PROC_CHECK("unloaded requested region retires", scope.accept(retire) && !scope.committed());
    commit.count=1; commit.digest=scope.digest(); PROC_CHECK("remaining set commits without historical obligation", scope.accept(commit) && scope.committed());
    PROC_CHECK("identical retirement retry is idempotent", scope.accept(retire) && scope.committed());
    ProceduralPacket staleCommit=commit; staleCommit.loadId++;
    PROC_CHECK("scope commit load fence", !scope.accept(staleCommit) && scope.committed());
    retire.worldToken++; PROC_CHECK("retirement world fence", !scope.accept(retire) && scope.committed());
    scope.reset(11,4); PROC_CHECK("new load needs new membership and commit", !scope.committed() && !scope.accept(commit));
    scope.reset(11,3);
    PROC_CHECK("empty membership cannot certify", !scope.accept(commit) && !scope.committed());
    ProceduralPacket emptyCommit=commit; emptyCommit.count=0; emptyCommit.digest=scope.digest();
    PROC_CHECK("empty managed membership still requires explicit commit", !scope.committed());
    PROC_CHECK("explicit empty managed set can certify", scope.accept(emptyCommit) && scope.committed());
    PROC_CHECK("repeated empty commit is idempotent", scope.accept(emptyCommit) && scope.committed());
    PROC_CHECK("loading a managed region invalidates empty certification", scope.accept(request) && !scope.committed());
    PROC_CHECK("stale empty commit cannot hide a live managed obligation", !scope.accept(emptyCommit) && !scope.committed());
    ProceduralPacket finalRetire=request; finalRetire.operation=PROC_RETIRE;
    PROC_CHECK("last managed region retires before empty commit", scope.accept(finalRetire) && !scope.committed());
    emptyCommit.digest=scope.digest();
    PROC_CHECK("empty set recommits only after ordered retirement", scope.accept(emptyCommit) && scope.committed());
    scope.reset(11,3);
    bool bounded=true;
    for (unsigned region=0;region<256;++region) {
        nextRequest=request; nextRequest.regionX=(i32)region;
        bounded=scope.accept(nextRequest) && bounded;
    }
    nextRequest.regionX=256;
    PROC_CHECK("scope bounds the current region set", bounded && !scope.accept(nextRequest));
    nextRequest=request; nextRequest.regionX=0;
    PROC_CHECK("full scope still accepts identical request", scope.accept(nextRequest));
    commit.count=256; commit.digest=scope.digest(); PROC_CHECK("full current scope commits", scope.accept(commit) && scope.committed());
    {
        // A JOIN incarnation is independent of the HOST's unchanged catalog epoch.
        std::vector<ProceduralObject> currentRows; currentRows.push_back(bed(91));
        RegionSnapshot reloaded; reloaded.reset(11,3,-7,5,1);
        ProceduralPacket old=packet(PROC_BEGIN,7,currentRows);
        PROC_CHECK("old incarnation begins", reloaded.accept(old));
        old.operation=PROC_ROW; old.object=currentRows[0]; reloaded.accept(old);
        old.operation=PROC_END; reloaded.accept(old); reloaded.markAcknowledged();
        reloaded.reset(11,3,-7,5,0);
        old.operation=PROC_BEGIN;
        PROC_CHECK("unloaded scope rejects delayed complete old catalog", !reloaded.accept(old) && !reloaded.complete());
        reloaded.reset(11,3,-7,5,2);
        PROC_CHECK("reloaded native region rejects old BEGIN", !reloaded.accept(old));
        old.operation=PROC_ROW;
        PROC_CHECK("reloaded native region rejects old ROW", !reloaded.accept(old));
        old.operation=PROC_END;
        PROC_CHECK("reloaded native region rejects old END", !reloaded.accept(old) && !reloaded.complete());
        ProceduralPacket fresh=old; fresh.scopeId=2; fresh.operation=PROC_BEGIN;
        PROC_CHECK("same HOST epoch can begin fresh scoped resend", reloaded.accept(fresh));
        fresh.operation=PROC_ROW; fresh.object=currentRows[0];
        PROC_CHECK("fresh scope duplicates are idempotent", reloaded.accept(fresh) && reloaded.accept(fresh));
        fresh.operation=PROC_END;
        PROC_CHECK("fresh scope same epoch completes full count and digest", reloaded.accept(fresh) && reloaded.complete());
        PROC_CHECK("native admission requires current world load coordinates and nonce",
            reloaded.matchesScope(11,3,-7,5,2) &&
            !reloaded.matchesScope(12,3,-7,5,2) && !reloaded.matchesScope(11,4,-7,5,2) &&
            !reloaded.matchesScope(11,3,-6,5,2) && !reloaded.matchesScope(11,3,-7,5,1) &&
            !reloaded.matchesScope(11,3,-7,5,0));
        reloaded.markAcknowledged();
        PROC_CHECK("mixed old END cannot revoke fresh ACK", !reloaded.accept(old) && reloaded.acknowledged());
        ProceduralPacket foreignOwner=fresh; foreignOwner.ownerId=1;
        PROC_CHECK("non-HOST snapshot sender cannot disturb fresh ACK",
            !reloaded.accept(foreignOwner) && reloaded.acknowledged());
        fresh.operation=PROC_BEGIN; fresh.digest++;
        PROC_CHECK("conflicting same scope BEGIN revokes readiness", !reloaded.accept(fresh) && !reloaded.acknowledged());
        fresh.scopeId=0;
        PROC_CHECK("zero regional nonce cannot repair conflict", !reloaded.accept(fresh));
        reloaded.reset(11,3,-7,5,2); fresh=packet(PROC_BEGIN,0,currentRows); fresh.scopeId=2;
        PROC_CHECK("zero HOST epoch is never authority", !reloaded.accept(fresh));
        reloaded.reset(11,3,-7,5,3);
        fresh=packet(PROC_BEGIN,7,noRows); fresh.scopeId=2;
        PROC_CHECK("delayed empty old catalog cannot begin after reload", !reloaded.accept(fresh));
        fresh.operation=PROC_END;
        PROC_CHECK("delayed empty old END cannot certify reloaded region", !reloaded.accept(fresh) && !reloaded.complete());
        fresh.scopeId=3; fresh.operation=PROC_BEGIN;
        PROC_CHECK("same epoch fresh scoped empty catalog still begins", reloaded.accept(fresh));
        fresh.operation=PROC_END;
        PROC_CHECK("fresh scoped empty catalog requires its exact END", reloaded.accept(fresh) && reloaded.complete());
    }
    {
        PeerScope replacement; replacement.reset(11,3);
        ProceduralPacket first=request; replacement.accept(first);
        ProceduralPacket oldCommit=commit; oldCommit.count=1; oldCommit.digest=replacement.digest();
        PROC_CHECK("first incarnation scope commits", replacement.accept(oldCommit) && replacement.committed());
        ProceduralPacket fresh=first; fresh.scopeId=2;
        PROC_CHECK("same coordinate fresh nonce revokes old membership commit", replacement.accept(fresh) && !replacement.committed());
        PROC_CHECK("delayed same-count old scope commit cannot certify replacement", !replacement.accept(oldCommit) && !replacement.committed());
        ProceduralPacket oldAck=first; oldAck.operation=PROC_ACK; oldAck.epoch=7;
        PROC_CHECK("old ACK no longer belongs to requested incarnation", !replacement.matches(oldAck));
        oldAck.scopeId=2;
        PROC_CHECK("fresh ACK retains exact requested incarnation", replacement.matches(oldAck));
        ProceduralPacket oldRetire=first; oldRetire.operation=PROC_RETIRE;
        PROC_CHECK("delayed old RETIRE cannot remove replacement", !replacement.accept(oldRetire) && replacement.matches(oldAck));
        oldCommit.digest=replacement.digest();
        PROC_CHECK("replacement membership can commit", replacement.accept(oldCommit) && replacement.committed());
        PROC_CHECK("same scope request retry preserves replacement commit", replacement.accept(fresh) && replacement.committed());
        fresh.operation=PROC_RETIRE;
        PROC_CHECK("exact retirement revokes replacement", replacement.accept(fresh) && !replacement.committed() && !replacement.matches(oldAck));
        first.scopeId=2;
        PROC_CHECK("retired nonce cannot be requested again", !replacement.accept(first));
        PROC_CHECK("duplicate retirement retains nonce floor", replacement.accept(fresh));
        first.scopeId=1;
        PROC_CHECK("unload retains stale request floor", !replacement.accept(first));
        first.scopeId=3;
        PROC_CHECK("next native incarnation advances retained request floor", replacement.accept(first));
        first.scopeId=0;
        PROC_CHECK("zero nonce request fails closed", !replacement.accept(first));
        replacement.clearMembership(); first.scopeId=3;
        PROC_CHECK("peer membership removal retains regional request floor", !replacement.accept(first) && !replacement.committed());
        first.scopeId=4;
        PROC_CHECK("new nonce can replace removed peer membership", replacement.accept(first));
        oldAck=first; oldAck.operation=PROC_ACK; oldAck.epoch=7;
        ProceduralPacket wrong=oldAck; wrong.worldToken++;
        PROC_CHECK("ACK membership guard rejects foreign world", !replacement.matches(wrong));
        wrong=oldAck; wrong.loadId++;
        PROC_CHECK("ACK membership guard rejects foreign load", !replacement.matches(wrong));
        wrong=oldAck; wrong.regionZ++;
        PROC_CHECK("ACK membership guard rejects foreign region", !replacement.matches(wrong));
        wrong=first; wrong.operation=PROC_RETIRE; wrong.loadId++;
        PROC_CHECK("foreign load RETIRE preserves current requested incarnation",
            !replacement.accept(wrong) && replacement.matches(oldAck));
    }
    {
        // HOST native415 catalog IDs36/42: identical SID/floor/XYZ, distinct
        // complete quaternions. An XYZ-only veto incorrectly rejects ID42.
        ProceduralObject first=bed(36);
        first.x=-46121.047f; first.y=1408.652f; first.z=4595.898f;
        first.heading=0.52487f;
        first.rotationX=0.202844828f; first.rotationY=0.231314287f;
        first.rotationZ=0.0754989162f; first.rotationW=0.948497593f;
        first.flags=PROC_OWNER; std::strcpy(first.ownerSid,"200-gamedata.base");
        first.buildingFunction=6; first.stateFlags=PROC_COMPLETE|PROC_NEST;
        ProceduralObject second=first; second.id=42; second.heading=1.97008f;
        second.rotationX=0.0935611352f; second.rotationY=0.825027466f;
        second.rotationZ=0.195172817f; second.rotationW=0.521999538f;
        std::vector<ProceduralObject> authorityRows;
        authorityRows.push_back(first); authorityRows.push_back(second);
        RegionSnapshot authority;
        PROC_CHECK("native co-location authority is a complete full descriptor set", assemble(authority,authorityRows));
        CreationColocation distinct(authority,second);
        PROC_CHECK("native IDs36 and42 retain distinct exact descriptors",
            !sameObject(first,second) && distinct.observe(first,true) && distinct.canCreate());
        CreationColocation repeated(authority,second);
        PROC_CHECK("recaptured successful creation prevents repeated overcreation",
            repeated.observe(first,true) && repeated.observe(second,true) && !repeated.canCreate());
        CreationColocation reverseOrder(authority,first);
        PROC_CHECK("co-location matching does not depend on authority or native order",
            reverseOrder.observe(second,true) && reverseOrder.canCreate());
        CreationColocation unknown(authority,second);
        PROC_CHECK("untraced native neighbour cannot authorize co-location",
            !unknown.observe(first,false) && !unknown.canCreate());
        CreationColocation excess(authority,second);
        PROC_CHECK("excess neighbour multiplicity blocks even with an unused target",
            excess.observe(first,true) && !excess.observe(first,true) && !excess.canCreate());
        ProceduralObject conflict=first; conflict.constructionProgress=5;
        CreationColocation rawSaved(authority,second);
        PROC_CHECK("protected saved raw progress cannot be bypassed by another rotation",
            !rawSaved.observe(conflict,true) && !rawSaved.canCreate());
        conflict=first; std::strcpy(conflict.ownerSid,"different-owner");
        CreationColocation ownerConflict(authority,second);
        PROC_CHECK("co-located owner mismatch remains protected",
            !ownerConflict.observe(conflict,true) && !ownerConflict.canCreate());
        conflict=first; conflict.flags|=PROC_TOWN; std::strcpy(conflict.townSid,"other-town");
        CreationColocation townConflict(authority,second);
        PROC_CHECK("co-located town mismatch remains protected",
            !townConflict.observe(conflict,true) && !townConflict.canCreate());
        conflict=first; conflict.flags|=PROC_INSIDE; std::strcpy(conflict.insideSid,"other-building");
        CreationColocation insideConflict(authority,second);
        PROC_CHECK("co-located inside parent mismatch remains protected",
            !insideConflict.observe(conflict,true) && !insideConflict.canCreate());
        conflict=first; conflict.stateFlags^=PROC_PAUSED;
        CreationColocation stateConflict(authority,second);
        PROC_CHECK("co-located construction state mismatch remains protected",
            !stateConflict.observe(conflict,true) && !stateConflict.canCreate());
        conflict=first; conflict.rotationX+=0.02f;
        CreationColocation rotationConflict(authority,second);
        PROC_CHECK("unauthorized third rotation is not a co-location permission",
            !rotationConflict.observe(conflict,true) && !rotationConflict.canCreate());
        authorityRows[1]=first; authorityRows[1].id=42;
        PROC_CHECK("identical descriptors with distinct authoritative IDs assemble", assemble(authority,authorityRows));
        CreationColocation identical(authority,authorityRows[1]);
        PROC_CHECK("one identical saved descriptor permits exactly the missing authoritative copy",
            identical.observe(first,true) && identical.canCreate());
        CreationColocation filled(authority,authorityRows[1]);
        PROC_CHECK("identical descriptor multiset cannot exceed HOST count",
            filled.observe(first,true) && filled.observe(first,true) && !filled.canCreate());
        CreationColocation overflow(authority,authorityRows[1]);
        PROC_CHECK("identical descriptor excess fails closed",
            overflow.observe(first,true) && overflow.observe(first,true) &&
            !overflow.observe(first,true) && !overflow.canCreate());
        ProceduralObject absent=first; absent.id=99;
        CreationColocation unauthorized(authority,absent);
        PROC_CHECK("descriptor equality alone cannot authorize an absent HOST ID", !unauthorized.canCreate());
        authority.reset(11,3,-7,5,1);
        ProceduralPacket partial=packet(PROC_BEGIN,8,authorityRows); authority.accept(partial);
        partial.operation=PROC_ROW; partial.object=first; authority.accept(partial);
        CreationColocation incomplete(authority,first);
        PROC_CHECK("incomplete authority cannot grant even an empty native placement", !incomplete.canCreate());
        partial.operation=PROC_END; authority.accept(partial);
        CreationColocation prematureEnd(authority,first);
        PROC_CHECK("premature END cannot authorize native creation", !prematureEnd.canCreate());
        ProceduralObject canonicalTarget=bed(81); canonicalTarget.x=0.004f;
        authorityRows.assign(1,canonicalTarget);
        PROC_CHECK("single canonical placement authority assembles", assemble(authority,authorityRows));
        ProceduralObject canonicalExisting=canonicalTarget; canonicalExisting.x=-0.004f;
        CreationColocation canonicalFilled(authority,canonicalTarget);
        PROC_CHECK("canonical matching across raw collision boundary still prevents a duplicate",
            canonicalFilled.observe(canonicalExisting,true) && !canonicalFilled.canCreate());
        ProceduralObject distantUnknown=canonicalTarget; distantUnknown.x=10;
        CreationColocation unrelated(authority,canonicalTarget);
        PROC_CHECK("unrelated protected native placement is not a co-location conflict",
            unrelated.observe(distantUnknown,false) && unrelated.canCreate());
        ProceduralObject otherTemplate=canonicalTarget; std::strcpy(otherTemplate.sid,"protected-bed");
        CreationColocation templateConflict(authority,canonicalTarget);
        PROC_CHECK("different template at the same native position cannot evade authority coverage",
            !templateConflict.observe(otherTemplate,true) && !templateConflict.canCreate());
        ProceduralObject otherFloor=canonicalTarget; otherFloor.floor=1;
        CreationColocation floorConflict(authority,canonicalTarget);
        PROC_CHECK("different floor at the same native position still requires its own full descriptor",
            !floorConflict.observe(otherFloor,true) && !floorConflict.canCreate());
    }
    ProceduralObject a = bed(1), b = a;
    PROC_CHECK("valid native bed descriptor", validObject(a));
    ProceduralObject changedLifecycle=a; changedLifecycle.stateFlags^=PROC_PAUSED;
    changedLifecycle.constructionProgress=0.5f;
    PROC_CHECK("native reload preserves placement identity across mutable construction state",
        samePlacement(a,changedLifecycle) && !sameObject(a,changedLifecycle));
    changedLifecycle.x+=1.0f;
    PROC_CHECK("different native placement cannot inherit an unloaded logical ID", !samePlacement(a,changedLifecycle));
    ProceduralObject saved = a; saved.constructionProgress = 5;
    PROC_CHECK("native saved raw progress preserves unchanged state without weakening wire limits",
        sameNativeState(saved,saved) && !sameObject(saved,saved) && !validDescriptor(saved));
    ProceduralObject changedSaved = saved; changedSaved.constructionProgress = 1;
    PROC_CHECK("native preservation detects raw construction progress loss", !sameNativeState(saved,changedSaved));
    changedSaved = saved; changedSaved.floor++;
    PROC_CHECK("native preservation detects floor changes", !sameNativeState(saved,changedSaved));
    changedSaved = saved; changedSaved.rotationX = 0.6f; changedSaved.rotationW = 0.8f;
    PROC_CHECK("native preservation detects pitch changes", !sameNativeState(saved,changedSaved));
    changedSaved = saved; changedSaved.rotationW = -1;
    PROC_CHECK("native preservation accepts equivalent quaternion sign", sameNativeState(saved,changedSaved));
    changedSaved = saved; changedSaved.constructionProgress = -1;
    PROC_CHECK("native preservation rejects negative progress", !sameNativeState(saved,changedSaved));
    changedSaved.constructionProgress = std::numeric_limits<float>::quiet_NaN();
    PROC_CHECK("native preservation rejects nonfinite progress", !sameNativeState(saved,changedSaved));
    changedSaved = saved; changedSaved.constructionProgress = 1.0e15f;
    PROC_CHECK("native preservation rejects progress that overflows canonical integers", !sameNativeState(changedSaved,changedSaved));
    b.id = 9; PROC_CHECK("local logical identity ignored for equivalence", sameObject(a,b));
    b.x = 0.004f; PROC_CHECK("centimeter canonicalization", sameObject(a,b));
    b.x = 0.006f; PROC_CHECK("centimeter boundary changes geometry", !sameObject(a,b));
    b = a; b.id = 0; PROC_CHECK("equivalence ignores even absent local identity", sameObject(a,b) && !validObject(b));
    b = a; b.heading = -6.283185307179586f; PROC_CHECK("negative angular wrap", sameObject(a,b));
    b = a; b.heading = 0.00006f; PROC_CHECK("yaw canonical boundary", !sameObject(a,b));
    b = a; b.rotationX = 0.6f; b.rotationW = 0.8f;
    PROC_CHECK("pitch mismatch with identical heading", validObject(b) && !sameObject(a,b));
    b = a; b.rotationZ = 0.6f; b.rotationW = 0.8f;
    PROC_CHECK("roll mismatch with identical heading", validObject(b) && !sameObject(a,b));
    b = a; b.rotationY = 0.6f; b.rotationW = 0.8f;
    PROC_CHECK("quaternion yaw participates independently of heading", validObject(b) && !sameObject(a,b));
    ProceduralObject tilted = a; tilted.rotationX = 0.6f; tilted.rotationW = 0.8f;
    b = tilted; b.rotationX = -0.6f; b.rotationW = -0.8f;
    PROC_CHECK("quaternion sign equivalent", sameObject(tilted,b));
    b.rotationX = 6.0f; b.rotationW = 8.0f;
    PROC_CHECK("quaternion normalized scale equivalent", sameObject(tilted,b));
    signed __int64 canonical[4]; detail::rotation(tilted,canonical);
    PROC_CHECK("canonical quaternion integers ordered W X Y Z",
        canonical[0] == 8000 && canonical[1] == 6000 && canonical[2] == 0 && canonical[3] == 0);
    b = a; b.rotationW = FLT_MAX;
    PROC_CHECK("large finite quaternion normalizes in double", validObject(b) && sameObject(a,b));
    b.rotationW = FLT_MIN;
    PROC_CHECK("small nonzero quaternion normalizes in double", validObject(b) && sameObject(a,b));
    ProceduralObject nearPi = a; nearPi.rotationX = -1.0f; nearPi.rotationW = 0.000001f;
    b = nearPi; b.rotationX = 1.0f; b.rotationW = -0.000001f; b.rotationY = -0.0f;
    PROC_CHECK("near pi sign uses first nonzero quantized component", sameObject(nearPi,b));
    b = nearPi; b.rotationW = -0.000001f;
    PROC_CHECK("quantized zero W cannot determine quaternion sign", sameObject(nearPi,b));
    detail::rotation(nearPi,canonical);
    PROC_CHECK("near pi canonical sign is selected after quantization",
        canonical[0] == 0 && canonical[1] == 10000 && canonical[2] == 0 && canonical[3] == 0);
    b = a; b.rotationX = b.rotationY = b.rotationZ = -0.0f;
    PROC_CHECK("quaternion signed zeros preserve identity", sameObject(a,b));
    b = a; b.rotationW = 0;
    PROC_CHECK("zero quaternion rejected by validation and comparison", !validObject(b) && !sameObject(a,b));
    for (unsigned component = 0; component < 4; ++component) {
        b = a;
        float* parts[] = { &b.rotationW, &b.rotationX, &b.rotationY, &b.rotationZ };
        *parts[component] = std::numeric_limits<float>::infinity();
        PROC_CHECK("nonfinite quaternion component rejected", !validObject(b) && !sameObject(a,b));
        *parts[component] = std::numeric_limits<float>::quiet_NaN();
        PROC_CHECK("NaN quaternion component rejected", !validObject(b) && !sameObject(a,b));
    }
    b = a; b.constructionProgress = 0.99994f; PROC_CHECK("construction canonical boundary", !sameObject(a,b));
    b = a; b.buildingFunction++; PROC_CHECK("building function participates", !sameObject(a,b));
    b = a; b.stateFlags |= PROC_PAUSED; PROC_CHECK("native state participates", !sameObject(a,b));
    b = a; b.flags |= PROC_OWNER; std::strcpy(b.ownerSid,"owner");
    PROC_CHECK("owner identity participates", validObject(b) && !sameObject(a,b));
    b = a; b.flags = PROC_INSIDE; std::strcpy(b.insideSid,"interior"); b.insideY = 0.02f;
    PROC_CHECK("inside parent geometry participates", validObject(b) && !sameObject(a,b));
    b.flags |= PROC_OUTSIDE;
    PROC_CHECK("native outside-furniture flag may retain an inside parent", validObject(b) && !sameObject(a,b));
    b = a; b.heading = 6.283185307179586f; b.y = -0.0f;
    PROC_CHECK("angular wrap and signed zero", sameObject(a,b));
    b = a; b.floor = 1; PROC_CHECK("floor participates", !sameObject(a,b));
    b = a; b.flags |= PROC_TOWN; std::strcpy(b.townSid,"town"); b.townX = 12;
    PROC_CHECK("parent participates", validObject(b) && !sameObject(a,b));
    b = a; b.ownerSid[0] = 'x'; PROC_CHECK("owner flag matches metadata", !validObject(b));
    b = a; b.category = 2; PROC_CHECK("unknown category rejected", !validObject(b));
    b = a; b.x = std::numeric_limits<float>::infinity(); PROC_CHECK("infinite geometry rejected", !validObject(b));
    b = a; b.heading = std::numeric_limits<float>::quiet_NaN(); PROC_CHECK("NaN rejected", !validObject(b));
    b = a; std::memset(b.sid,'x',sizeof(b.sid)); PROC_CHECK("unterminated template rejected", !validObject(b));
    std::vector<ProceduralObject> rows; rows.push_back(a); rows.push_back(bed(2));
    std::vector<ProceduralObject> reversed(rows.rbegin(),rows.rend());
    PROC_CHECK("digest independent of row order", snapshotDigest(rows) == snapshotDigest(reversed));
    reversed[0].id = 3; PROC_CHECK("digest includes logical identity", snapshotDigest(rows) != snapshotDigest(reversed));
    reversed = rows; reversed[0].x = 0.004f;
    PROC_CHECK("digest uses canonical float representation", snapshotDigest(rows) == snapshotDigest(reversed));
    reversed = rows; reversed[0].townZ = 0.02f;
    PROC_CHECK("digest includes all parent geometry", snapshotDigest(rows) != snapshotDigest(reversed));
    reversed = rows; reversed[0].floor++;
    PROC_CHECK("digest includes floor", snapshotDigest(rows) != snapshotDigest(reversed));
    reversed = rows; reversed[1].id = reversed[0].id;
    PROC_CHECK("digest rejects duplicate logical identities", snapshotDigest(reversed) == 0);
    reversed = rows; reversed[0] = tilted;
    const u32 tiltedDigest = snapshotDigest(reversed);
    reversed[0].rotationX = -0.6f; reversed[0].rotationW = -0.8f;
    PROC_CHECK("digest identifies quaternion signs", tiltedDigest == snapshotDigest(reversed));
    reversed[0].rotationX = 6.0f; reversed[0].rotationW = 8.0f;
    PROC_CHECK("digest normalizes quaternion scale", tiltedDigest == snapshotDigest(reversed));
    reversed[0] = nearPi; const u32 nearPiDigest = snapshotDigest(reversed);
    reversed[0].rotationX = 1.0f; reversed[0].rotationW = -0.000001f; reversed[0].rotationZ = -0.0f;
    PROC_CHECK("digest canonical near pi sign and signed zero", nearPiDigest == snapshotDigest(reversed));
    reversed[0].rotationX = -1.0f; reversed[0].rotationW = -0.000001f;
    PROC_CHECK("digest ignores sign of quantized zero W", nearPiDigest == snapshotDigest(reversed));
    reversed = rows; reversed[0].rotationX = -0.0f; reversed[0].rotationZ = -0.0f;
    PROC_CHECK("digest canonical signed zeros", snapshotDigest(rows) == snapshotDigest(reversed));
    reversed[0] = tilted;
    PROC_CHECK("digest includes pitch", snapshotDigest(rows) != snapshotDigest(reversed));
    reversed[0] = a; reversed[0].rotationZ = 0.6f; reversed[0].rotationW = 0.8f;
    PROC_CHECK("digest includes roll", snapshotDigest(rows) != snapshotDigest(reversed));
    reversed[0].rotationW = reversed[0].rotationZ = 0;
    PROC_CHECK("digest rejects zero quaternion", snapshotDigest(reversed) == 0);
    reversed[0] = a; reversed[0].rotationY = std::numeric_limits<float>::quiet_NaN();
    PROC_CHECK("digest rejects nonfinite quaternion", snapshotDigest(reversed) == 0);
    RegionSnapshot s; s.reset(11,3,-7,5,1);
    ProceduralPacket begin = packet(PROC_BEGIN,1,rows), row = packet(PROC_ROW,1,rows), end = packet(PROC_END,1,rows);
    PROC_CHECK("END without BEGIN rejected", !s.accept(end) && !s.complete());
    PROC_CHECK("BEGIN accepted", s.accept(begin)); row.object = rows[0];
    PROC_CHECK("first row accepted", s.accept(row));
    PROC_CHECK("BEGIN retransmission preserves rows", s.accept(begin) && s.objects().size() == 1);
    PROC_CHECK("identical row replay idempotent", s.accept(row) && s.objects().size() == 1);
    PROC_CHECK("missing row cannot complete", !s.accept(end) && !s.complete());
    row.object = rows[1]; PROC_CHECK("remaining row accepted", s.accept(row));
    PROC_CHECK("full fenced END completes", s.accept(end) && s.complete());
    s.markAcknowledged(); PROC_CHECK("ACK only after complete", s.acknowledged());
    row.object=rows[1];
    PROC_CHECK("identical BEGIN and ROW preserve queued ACK", s.accept(begin) && s.accept(row) && s.acknowledged());
    ProceduralPacket foreignEnd=end; foreignEnd.worldToken++;
    PROC_CHECK("foreign END cannot disturb queued ACK", !s.accept(foreignEnd) && s.acknowledged());
    PROC_CHECK("repeated completed END requires exact re-ACK", s.accept(end) && s.complete() && !s.acknowledged());
    row.object.x += 1; PROC_CHECK("conflicting replay invalidates readiness", !s.accept(row) && !s.complete() && !s.acknowledged());
    PROC_CHECK("same epoch cannot heal conflict", !s.accept(begin));
    begin.epoch = row.epoch = end.epoch = 2; row.object = rows[0];
    PROC_CHECK("new epoch supersedes invalid assembly", s.accept(begin) && s.accept(row));
    ProceduralPacket stale = end; stale.epoch = 1;
    PROC_CHECK("stale END cannot complete", !s.accept(stale) && !s.complete());
    ProceduralPacket wrong = row; wrong.worldToken++;
    PROC_CHECK("world fence", !s.accept(wrong)); wrong = row; wrong.loadId++;
    PROC_CHECK("load fence", !s.accept(wrong)); wrong = row; wrong.regionZ++;
    PROC_CHECK("region fence", !s.accept(wrong));
    row.object = rows[1]; PROC_CHECK("fenced rejects preserve valid assembly", s.accept(row) && s.accept(end));
    s.reset(11,3,-7,5,1); s.markAcknowledged(); PROC_CHECK("reset clears readiness and ACK", !s.complete() && !s.acknowledged());
    begin.count = PROCEDURAL_OBJECTS_MAX + 1; PROC_CHECK("overcapacity rejected", !s.accept(begin));
    std::vector<ProceduralObject> empty;
    begin = packet(PROC_BEGIN,3,empty); end = packet(PROC_END,3,empty);
    PROC_CHECK("explicit empty set requires END", s.accept(begin) && !s.complete());
    PROC_CHECK("empty snapshot completes", s.accept(end) && s.complete() && s.count() == 0);
    end.digest++; PROC_CHECK("conflicting END invalidates completed snapshot", !s.accept(end) && !s.complete());
    s.reset(11,3,-7,5,1); begin = packet(PROC_BEGIN,4,rows); end = packet(PROC_END,4,rows);
    row = packet(PROC_ROW,4,rows); s.accept(begin); row.object = rows[0]; s.accept(row);
    row.object = rows[1]; row.object.floor++; s.accept(row);
    PROC_CHECK("full count with wrong descriptor fails digest", !s.accept(end) && !s.complete());
    std::vector<ProceduralObject> rotatedRows; rotatedRows.push_back(tilted);
    s.reset(11,3,-7,5,1); begin = packet(PROC_BEGIN,5,rotatedRows);
    row = packet(PROC_ROW,5,rotatedRows); end = packet(PROC_END,5,rotatedRows); row.object = tilted;
    PROC_CHECK("rotated snapshot begins", s.accept(begin) && s.accept(row));
    row.object.rotationX = -6.0f; row.object.rotationW = -8.0f;
    PROC_CHECK("sign and scale equivalent duplicate stays single row", s.accept(row) && s.objects().size() == 1);
    PROC_CHECK("equivalent rotation completes original digest", s.accept(end) && s.complete());
    s.markAcknowledged();
    PROC_CHECK("equivalent rotation replay preserves ACK", s.accept(row) && s.acknowledged());
    row.object.rotationX = 0; row.object.rotationZ = 0.6f; row.object.rotationW = 0.8f;
    PROC_CHECK("changed rotation replay invalidates snapshot and ACK", !s.accept(row) && !s.complete() && !s.acknowledged());
    s.reset(11,3,-7,5,1); s.accept(begin); s.accept(row);
    PROC_CHECK("rotation change with original digest cannot complete", !s.accept(end) && !s.complete());
    rows.assign(PROCEDURAL_OBJECTS_MAX, a);
    for (unsigned i = 0; i < rows.size(); ++i) rows[i].id = i + 1;
    s.reset(11,3,-7,5,1); begin = packet(PROC_BEGIN,5,rows); row = packet(PROC_ROW,5,rows); end = packet(PROC_END,5,rows);
    bool full = s.accept(begin);
    for (unsigned i = 0; i < rows.size(); ++i) { row.object = rows[i]; full = s.accept(row) && full; }
    PROC_CHECK("exact maximum unique rows completes", full && s.accept(end) && s.complete());
#undef PROC_CHECK
    return failures;
}
#endif

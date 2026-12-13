// ReplicatorCore.cpp - Replicator construction + session lifecycle (monolith
// split from Replicator.cpp, 2026-07-12): the ctor defaults, the Phase 3
// unified entity-lifecycle audit (lifeName/lifeSet/lifeSweep + life_),
// resetSession (the ONE place every cross-tick hub resets on session swap),
// inbound ingest (ingest/ingestInv), tab latching/ranking, and the
// end-of-session smoothness summary.
//
// Shared hubs written here: ALL of them (resetSession clears every map);
// life_ is owned here (lifeSet is the only writer, called from every TU).
// Must NOT: change any log string - log phrasing is the API consumed by the
// PowerShell oracles (see resources/CODE_MAP.md, log-tag index).

#include "ReplicatorUtil.h"
#include "../game/InventoryTransactionBridge.h"
#include "../core/InventoryTransactionRules.h"
#include "../core/InventorySnapshotAssembler.h"
#include "LockAuthority.h"
#include "EnvironmentItemsSync.h"

namespace coop {

Replicator::Replicator()
    : catchupK_(CATCHUP_K), snapDist_(SNAP_DIST), snapSeconds_(SNAP_SECONDS),
      combatSoftDist_(COMBAT_SOFT_DIST), combatSnapDist_(COMBAT_SNAP_DIST),
      combatBigSnapDist_(COMBAT_BIG_SNAP_DIST), combatSlideMax_(COMBAT_SLIDE_MAX),
      combatConvergeMs_(COMBAT_CONVERGE_MS),
      sendStamp_(true),
      starveHoldMs_(10000), starveHeldNow_(0),
      leaderOnly_(true), streamNpcs_(false),
      activeFrames_(0), zeroWhileActive_(0), maxStep_(0.0f), slewSkipFrames_(0),
      zpDown_(0), zpCarried_(0), zpFurn_(0), zpChain_(0), zpCrawl_(0),
      zpSneak_(0), zpSquadIdle_(0), zpAlias_(0), zpStall_(0),
      onsetReentries_(0),
      onActiveEarly_(0), onActiveMid_(0), onActiveSteady_(0),
      onZeroEarly_(0), onZeroMid_(0), onZeroSteady_(0),
      interpLerp_(0), interpSingle_(0), interpClampOld_(0),
      interpExtrap_(0), interpSegSnap_(0),
      hardSnapSquad_(0), hardSnapNpc_(0), hardSnapMid_(0),
      walkReissueSquad_(0), walkReissueNpc_(0), restFlipNpc_(0), restFlipMid_(0),
      combatSnapTotal_(0), combatSoftWalk_(0), combatSlide_(0), combatOrder_(0),
      combatWrongTgt_(0), combatLogTick_(0),
      interpLogTick_(0),
      translateFrames_(0), walkTruthFrames_(0),
      restSampleFrames_(0), marchFrames_(0),
      marchHold_(0), marchSettle_(0), marchRelapse_(0),
      marchHoldDip_(0), marchHoldStop_(0),
      gateSamples_(0), gateAgree_(0), gateLogTick_(0),
      probeRecruit_(false), probedCount_(0),
      aiSuspend_(false), aiLogTick_(0), nextEventId_(1),
      nextWorldNetId_(1), worldSeeded_(false),
      nextDropId_(1), nextPickupId_(1), nextXferId_(1),
      nextTreatId_(1),
      quietRelapse_(0), crawlPhysRestore_(0),
      sitOrders_(0), detachUses_(0), noDetach_(false),
      dmgGuard_(false), reportCombat_(false), nextHitId_(1),
      carrySync_(true), furnSync_(true), chainSync_(true),
      stealthSync_(true), proneSync_(true),
      gateAuthority_(false), trustLogTick_(0),
      trustGrants_(0), trustRevokes_(0),
      authSuppresses_(0), authRestores_(0), authReassertMs_(0), authPruned_(0),
      censusRadius_(0.0f), censusSendMs_(0), censusRecvMs_(0), censusCulls_(0),
      censusOffCell_(0), cellYields_(0), localId_(0xFFFFFFFFu), hostDriveRefusals_(0),
      censusPubTrunc_(false), censusFreshPrev_(false), censusFreshChkMs_(0),
      censusStaleMs_(0), censusStaleEdges_(0), proxyDriftLogMs_(0),
      camHintSendMs_(0), peerCamMs_(0),
      midCursor_(0), midSliceMs_(0), midFastPromoted_(0),
      censusParkDist_(0.0f), censusParks_(0),
      censusWalkDist_(0.0f), censusWalks_(0),
      censusFreezeAi_(true),
      attentionRadius_(0.0f),
      attnFlips_(0), attnWinMs_(0), attnBaseSupp_(0), attnBaseCull_(0),
      attnBaseProxy_(0), attnVetoMs_(0), attnVetoRawN_(0), attnVetoMask_(0),
      auditRows_(false), jailProbe_(false), jailObserve_(false),
      speedLastApplied_(-1.0f), speedMyReq_(-1.0f), speedMyPaused_(false),
      speedPeerReq_(-1.0f),
      speedCombatCap_(true),
      speedMyCombat_(false), speedPeerCombat_(false), speedLastSet_(-1.0f),
      speedEffMult_(-1.0f), speedEffPaused_(false), speedLastReqOwner_(0),
      speedSeqOut_(1),
      speedLastSendMs_(0), speedCombatSampleMs_(0), speedCombatHoldMs_(0),
      speedDebounceUntilMs_(0), speedPendHave_(false),
      speedPendMult_(1.0f), speedPendPaused_(false), speedPendOwner_(0),
      spawnSync_(false), spawnPosLogMs_(0),
      spawnMintRadius_(0.0f), adoptRadius_(0.0f), censusAdopts_(0),
      censusScanMs_(0),
      poolSeen_(-1), poolSent_(-1), poolSentMs_(0), poolTotal_(-1),
      poolSeq_(0), poolAcked_(0), poolAckedByOwner_(),
      moneySync_(true), recruitSync_(true),
      squadSync_(true), tabsSeeded_(0),
      cellAuth_(false), cellCollapse_(false), collapsed_(false),
      claimSendMs_(0), claimAssertMs_(0), claimMapMs_(0),
      facSeqOut_(1), facSampleMs_(0), factionSync_(true),
      doorSeqOut_(1), doorSampleMs_(0), doorSync_(true),
      buildSeqOut_(1), buildSampleMs_(0), buildSync_(true),
      bdoorSeqOut_(1), bdoorSampleMs_(0), bdoorSync_(true),
      hungerSync_(true),
      prodSeqOut_(1), prodSampleMs_(0), prodSync_(true),
      researchSeqOut_(1), researchSampleMs_(0), researchSync_(true),
      deedSeqOut_(1), deedSampleMs_(0), deedAuditMs_(0), deedSync_(true),
      fixtureSeqOut_(1), fixtureSampleMs_(0), fixtureSync_(true), proceduralWorld_(0),
      storeSync_(false), contCensusMs_(0),
      timeSync_(true), timeBrake_(true),
      timeSlew_(1.0f), timeSeqOut_(1), timeSeqSeen_(0),
      timeLastSendMs_(0), timeLastLogMs_(0), timeSlewApplied_(-1.0f),
      bootstrapHold_(false), readyLoadIdOut_(0),
      platoonT0_(0),
      lifeSweepMs_(0) {
    peerCam_[0] = peerCam_[1] = peerCam_[2] = 0.0f;
    memset(peerNick_, 0, sizeof(peerNick_));
    memset(peerReadyLoadIds_, 0, sizeof(peerReadyLoadIds_));
    memset(nickHandSet_, 0, sizeof(nickHandSet_));
    playerClaimPeers_=0;
    pendingDropCursor_ = std::make_pair(0u, 0u);
    pendingNpcDropCursor_.t = pendingNpcDropCursor_.c = pendingNpcDropCursor_.cs =
        pendingNpcDropCursor_.i = pendingNpcDropCursor_.s = 0;
    environmentActorWorld_=0;environmentActorWorldToken_=0;
    environmentActorLoad_=0;environmentActorHost_=false;environmentActorEpoch_=0;
    environmentPickupAuthority_=0;
}

// ---- Phase 3: unified entity lifecycle ---------------------------------------
// The AUDIT layer over the authority/mint/drive machinery: every decision
// point reports the state it just put a hand into, lifeSet logs the edge, and
// the lifecycle oracle judges the journeys. Mechanics live where they were
// validated; this is the one place their OUTCOMES meet.

const char* Replicator::lifeName(int s) {
    switch (s) {
    case LIFE_DISCOVERED: return "DISCOVERED";
    case LIFE_RESOLVED:   return "RESOLVED";
    case LIFE_HI:         return "HI";
    case LIFE_MID:        return "MID";
    case LIFE_PARKED:     return "PARKED";
    case LIFE_CULLED:     return "CULLED";
    default:              return "UNKNOWN";
    }
}

int Replicator::lifeSet(const Key& k, int to, const char* reason) {
    unsigned long now = nowMs();
    Lifecycle& lc = life_[k];
    int from = lc.state;
    lc.touchMs = now;
    if (from == to) return from;
    lc.state = (u8)to;
    lc.sinceMs = now;
    lc.stuckLogMs = 0;
    // Silent seed: every census-band wilderness NPC is born PARKED, and
    // logging hundreds of those at session start buries the real journeys.
    if (from == LIFE_UNKNOWN && to == LIFE_PARKED) return from;
    char b[176];
    _snprintf(b, sizeof(b) - 1,
              "[life] hand=%u,%u,%u,%u,%u from=%s to=%s reason=%s",
              k.t, k.c, k.cs, k.i, k.s,
              lifeName(from), lifeName(to), reason ? reason : "-");
    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    return from;
}

void Replicator::lifeSweep(GameWorld* gw, unsigned long now) {
    if ((now - lifeSweepMs_) < 5000) return;
    lifeSweepMs_ = now;
    // A hand not confirmed for a while left interest (or its body despawned):
    // drop the record so the map tracks the live world, and a re-appearance
    // starts a fresh journey from UNKNOWN.
    const unsigned long PRUNE_MS = 30000;
    // Self-audit: DISCOVERED means "the host swears this exists and we have
    // no body" - the mint pipeline should resolve that within its dwell +
    // round-trip budget WHEN the hand's census position sits in a locally
    // loaded zone (an unloaded far zone defers legitimately, forever if need
    // be). Older than STUCK_MS is the invisible-raid failure (the join
    // fights nothing); one line per hand per STUCK_LOG_MS so the lifecycle
    // oracle sees it without the log flooding.
    const unsigned long STUCK_MS     = 30000;
    const unsigned long STUCK_LOG_MS = 15000;
    for (std::map<Key, Lifecycle>::iterator it = life_.begin();
         it != life_.end(); ) {
        Lifecycle& lc = it->second;
        if ((now - lc.touchMs) > PRUNE_MS) { life_.erase(it++); continue; }
        if (lc.state == LIFE_DISCOVERED && (now - lc.sinceMs) > STUCK_MS &&
            (lc.stuckLogMs == 0 || (now - lc.stuckLogMs) > STUCK_LOG_MS)) {
            std::map<Key, CensusPos>::iterator cp = censusPos_.find(it->first);
            bool mintable = cp != censusPos_.end() &&
                            engine::isZoneLoadedAt(gw, cp->second.x,
                                                   cp->second.y, cp->second.z);
            if (mintable) {
                lc.stuckLogMs = now;
                char b[160];
                _snprintf(b, sizeof(b) - 1,
                          "[life] STUCK hand=%u,%u,%u,%u,%u state=DISCOVERED age=%lus (mintable)",
                          it->first.t, it->first.c, it->first.cs, it->first.i,
                          it->first.s, (now - lc.sinceMs) / 1000);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            } else {
                lc.stuckLogMs = now; // re-check the zone on the next cadence
            }
        }
        ++it;
    }
}

void Replicator::resetSession() {
    retireEnvironmentPickups(OWNER_ID_ALL,true);
    environmentCommittedActors_.clear();
    // Pointer caches (dangling after the swap) + everything keyed off them.
    targets_.clear();          // interp buffers + per-body drive state
    for (u32 owner=0; owner<MAX_PLAYERS; ++owner)
        actorSources_[owner]=SourceCapture();
    peerClock_.clear();
    drivenChars_.clear();
    drivenSeen_.clear();       // recently-driven grace (pointers dangle after swap)
    canonicalOf_.clear();      // capture-translation reverse map (same pointers)
    environmentActorBindings_.clear();
    environmentPickupActorBindings_.clear();
    environmentActorCheckpointImages_.clear();
    environmentActorWorld_=0;environmentActorWorldToken_=0;
    environmentActorLoad_=0;environmentActorHost_=false;environmentActorEpoch_=0;
    rekeyLogged_.clear();      // and the change-detector for its [rekey] line
    jailObs_.clear();          // jail-observe spike per-captive last sample
    proxyByKey_.clear();
    suppressed_.clear();
    midBand_.clear();          // host mid-band round-robin (rebuilt by next census)
    midPoseActors_.clear();
    midCursor_ = 0; midSliceMs_ = 0;
    life_.clear();             // Phase 3 lifecycle: the OLD world's journeys
    lifeSweepMs_ = 0;
    // Debug markers hold raw Character* from the OLD world plus GUI label
    // objects we own - destroy the labels and drop the map before either
    // dangles into the new session.
    for (std::map<Character*, DebugMarker>::iterator mi = debugMarkers_.begin();
         mi != debugMarkers_.end(); ++mi)
        engine::markerDestroy(mi->second.label);
    debugMarkers_.clear();
    hostBody_.clear();
    thrown_.clear();
    attackerOf_.clear();
    combatCapMs_.clear();
    authCount_.clear();
    ownHands_.clear();
    // Protocol 36: the existence census describes the OLD world's hands; the
    // host re-publishes within a second of the new world going live.
    censusHands_.clear();
    npcCensusLedger_.clear();
    censusPos_.clear();
    censusPrev_.clear();
    censusSource_.clear();
    censusFix_.clear();
    parkMs_.clear();
    censusFrozen_.clear();
    censusRecvMs_ = 0;
    censusSendMs_ = 0;
    // Protocol 43: the camera hint describes the OLD world's coordinates.
    camHintSendMs_ = 0;
    peerCamMs_ = 0;
    // Attention latches are per-hand state about the OLD world's geometry.
    attnObs_.clear();
    attnObsPeer_.clear();
    // Claims describe where bodies stand in the OLD world.
    claimSlots_.clear();
    claimedCells_.clear();
    cellLastOwner_.clear();
    claimDwell_.clear();
    cellYield_.clear();
    claimSendMs_   = 0;
    claimAssertMs_ = 0;
    claimMapMs_    = 0;
    attnFlips_ = 0;
    attnWinMs_ = 0;
    // The zone verdict describes the OLD world's streaming state.
    attnVetoMs_ = 0;
    attnVetoRawN_ = 0;
    attnVetoMask_ = 0;
    furnPeerPend_.clear();
    ownFurnExit_.clear();
    carryPlacements_.clear();
    pendingFurnitureEvents_.clear();
    furnitureEnterApplied_.clear();
    // Session maps + change-gate baselines (they describe the OLD world; the
    // reloaded save re-seeds them on first sample).
    ownBuilds_.clear();
    peerBuilds_.clear();
    mintByLocal_.clear();
    bdoorRows_.clear();
    doorRows_.clear();
    prodRows_.clear();
    researchRows_.clear(); // protocol 38: re-baselined from the new world's store
    deedRows_.clear();     // protocol 54: re-baselined from the new world's owned set
    facRows_.clear();
    invPub_.clear();
    invRecv_.clear();
    invPending_.clear();
    invRevision_.clear();
    ownedContainers_.clear();
    censusContainers_.clear(); // protocol 34: re-censused in the new world
    guiDefer_.clear();
    guiDeferSaid_.clear();
    worldTrack_.clear();
    worldProxies_.clear();
    worldSeeded_ = false; // re-baseline the reloaded world's save-native items
    weaponCensus_.clear();
    appliedDrops_.clear();
    pendingDrops_.clear();
    pendingNpcDrops_.clear();
    pendingDropCursor_ = std::make_pair(0u, 0u);
    pendingNpcDropCursor_.t = pendingNpcDropCursor_.c = pendingNpcDropCursor_.cs =
        pendingNpcDropCursor_.i = pendingNpcDropCursor_.s = 0;
    appliedPickups_.clear();
    groundedWeapons_.clear();
    authoredDrops_.clear();
    pendingPickups_.clear(); // the objects those intents named belong to the old world
    // Protocol 37: every container hand and Item* baseline is stale in the new world.
    xferLatch_.clear();
    xferOut_.clear();
    appliedXfers_.clear();
    pendingXfers_.clear();
    transactionIntents_.clear();
    inventoryResyncPeers_.clear();
    inventoryResyncActors_.clear();
    inventoryAwaitingActorAck_.clear();
    inventoryCheckpointAcks_.clear();
    receivedXferAcks_.clear();
    deferredInvCommits_.clear();
    engine::clearItemTransfers();
    engine::clearInventoryTransactionState();
    wdSuppress_.clear();
    medPub_.clear();
    medRecv_.clear();
    medNpc_.clear();
    statsPub_.clear();
    // Protocol 52: the pool baseline describes the OLD world's wallet, so a
    // reload must re-seed it - otherwise the newly loaded save's cats read as
    // one giant local purchase. Pending deltas die with the session they were
    // measured in.
    poolSeen_ = -1; poolSent_ = -1; poolSentMs_ = 0; poolTotal_ = -1;
    poolSeq_ = 0; poolAcked_ = 0;
    poolAckedByOwner_.clear();
    poolPending_.clear();
    stealthPub_.clear();
    pinOwned_.clear();
    pinPeer_.clear();
    playerActorOwners_.clear();
    announcedPlayerActors_.clear(); playerClaimPeers_=0;
    publishAsWire_.clear();
    peerTabAlias_.clear();
    moveEcho_.clear();
    exitedOwn_.clear();
    // Protocol 35: the rank latch + the engine's pointer->hand baseline both
    // describe the OLD world (containers and Character* dangle after a swap);
    // the reloaded save re-seeds them at first census/poll.
    tabRank_.clear();
    tabOwned_.clear();
    tabsSeeded_ = 0;
    rekeyedOld_.clear();
    engine::clearSquadRoster();
    probed_.clear();
    spawnReq_.clear();
    spawnInfoPend_.clear();
    unresolvedHands_.clear();
    forceReqHands_.clear();
    actorHandoffs_.clear();
    spawnLogged_.clear();
    spawnReplyMs_.clear();
    censusScanMs_ = 0;
    // Speed/time: re-seed from the fresh world's live state (the save's
    // speed becomes the new baseline; the join's slew re-measures).
    // The connect-push save is baked WHILE the host is temporarily paused.
    // Its speed flag must not replace the pre-join vote after a world reload.
    const bool keepVote = bootstrapHold_ && speedEffMult_ >= 0.0f;
    const float keptMult = speedEffMult_;
    const bool keptPaused = speedEffPaused_;
    speedLastApplied_ = -1.0f;
    speedMyReq_       = -1.0f;
    speedMyPaused_    = false;
    speedPeerReq_     = -1.0f;
    speedMyCombat_    = false;
    speedPeerCombat_  = false;
    speedLastSet_     = -1.0f;
    speedEffMult_     = -1.0f;
    speedEffPaused_   = false;
    speedLastReqOwner_ = 0;
    speedAdmission_.reset();
    speedLastSendMs_  = 0;
    speedCombatSampleMs_ = 0;
    speedCombatHoldMs_ = 0;
    speedDebounceUntilMs_ = 0;
    speedPendHave_    = false;
    speedPendMult_    = 1.0f;
    speedPendPaused_  = false;
    speedPendOwner_   = 0;
    if (keepVote) {
        speedMyReq_ = speedEffMult_ = keptMult;
        speedMyPaused_ = speedEffPaused_ = keptPaused;
        speedLastSet_ = keptPaused ? 0.0f : keptMult;
    }
    timeSlew_         = 1.0f;
    timeSeqSeen_      = 0;
    timeLastSendMs_   = 0;
    timeSlewApplied_  = -1.0f;
    readyLoadIdOut_ = 0;
    memset(peerReadyLoadIds_, 0, sizeof(peerReadyLoadIds_));
    // Sample-cadence clocks restart.
    facSampleMs_ = doorSampleMs_ = buildSampleMs_ = bdoorSampleMs_ = 0;
    prodSampleMs_ = 0;
    researchSampleMs_ = 0;
    deedSampleMs_ = 0;
    deedAuditMs_ = 0;
    // A coordinated load re-instantiates every runtime fixture, so both halves
    // of the protocol-55 pairing are stale: re-announce and re-match from
    // scratch rather than translate a hand into a destroyed object.
    fixtureSampleMs_ = 0;
    fixtureOut_.clear();
    fixtureMap_.clear();
    poseFixtureMap_.clear();
    pendingPoseFixtures_.clear();
    contCensusMs_ = 0;
    authReassertMs_ = 0;
    // Config gates, ownRanks_ and every OUTBOUND seq counter are deliberately
    // preserved (see the header comment).
    coop::logLine("[load] session reset: pointer caches, session maps, change gates cleared");
}

void Replicator::clearPeerReplicationState(GameWorld* gw) {
    // Destroy every MINTED proxy body before resetSession() drops the map that
    // owns the pointers. The engine owns the bodies; a proxy left standing after
    // the peer that authored it is gone is a permanent ghost, and any map still
    // pointing at it (targets_, drivenChars_) would drive a body with no fresh
    // authority - or a freed pointer once the engine reaps it. SEH-guarded via
    // despawnProxyNpc so a single bad pointer can't take down the leave path.
    //
    // ADOPTED entries are released, not destroyed (destroyIfMinted): a body we
    // adopted is one this client generated itself, so the peer leaving makes it
    // ours again rather than making it garbage. Destroying them here would empty a
    // whole town on disconnect, and bake that emptiness into the next save.
    unsigned int cleared = 0, released = 0;
    for (std::map<Key, Character*>::iterator it = proxyByKey_.begin();
         it != proxyByKey_.end(); ++it) {
        if (!gw || !it->second) continue;
        if (destroyIfMinted(gw, it->second)) ++cleared; else ++released;
    }
    mintedBodies_.clear();
    char b[128];
    _snprintf(b, sizeof(b) - 1, "[leave] cleared proxies=%u released=%u",
              cleared, released);
    b[sizeof(b) - 1] = '\0';
    coop::logLine(b);
    // World-item proxies (Phase 3): the world stays LIVE across a peer leave /
    // reconnect (no engine world swap), so the proxy RootObjects we minted for the
    // departed peer's ground items must be destroyed here - otherwise they linger
    // as duplicate items and, worse, get baked into the save on the next write
    // (becoming natives that re-stream on reload). resetSession() below only clears
    // the map, not the bodies, so despawn first. The world surviving does NOT mean
    // the proxies did: the peer may have left after a long trek, and anything whose
    // block unloaded on the way is already destroyed, so each one is re-resolved.
    unsigned int wcleared = 0, wstale = 0;
    for (std::map<std::pair<u32, u32>, WorldProxy>::iterator wi = worldProxies_.begin();
         wi != worldProxies_.end(); ++wi) {
        RootObject* live = gw ? liveWorldProxy(gw,wi->second) : 0;
        if (!live) { ++wstale; continue; }
        if (engine::removeWorldItemProxy(gw, live)) ++wcleared;
    }
    _snprintf(b, sizeof(b) - 1, "[leave] cleared worldProxies=%u stale=%u",
              wcleared, wstale);
    b[sizeof(b) - 1] = '\0';
    coop::logLine(b);
    // Now drop every map (proxyByKey_ included) back to freshly-launched state.
    engine::clearMaterializedPoseFixtures();
    resetSession();
}

void Replicator::ingest(GameWorld* gw, Inbound& in) {
    std::deque<InboundEntity> got;
    in.drainEntities(got);
    refreshActorSources(in);
    if (got.empty()) return;
    unsigned long now = nowMs();
    for (std::deque<InboundEntity>::iterator it = got.begin(); it != got.end(); ++it) {
        const Key k=keyOf(it->e);
        if (!actorPositionSource(gw,k,it->source,it->e.x,it->e.z)) continue;
        Driven& d=targets_[k];
        if (d.interp.source().valid() && !d.interp.source().sameSource(it->source))
            d.interp.retireSource(); // admitted ownership transfer, not clock rebasing
        // Wire v35: index the interp ring on the SENDER's capture time mapped
        // into the local clock, not the arrival time - path jitter (Steam
        // relay) otherwise smears straight into the snapshot spacing and the
        // buffer starves into extrapolation/snap cycles (the jumpy remote-
        // player movement). Mapping = sendMs + min-tracked offset (see
        // PeerClock); clamped to 'now' so a stamp can never land in the future.
        unsigned long t = now;
        // While a body is thrown, the HOST sim is the pose authority - ignore
        // the owner's ragdoll stream so it cannot fight the throw.
        if (isHostRole() && thrown_.find(keyOf(it->e)) != thrown_.end())
            continue;
        if (sendStamp_) {
            PeerClock& pc = peerClock_[it->ownerId];
            long off = (long)(now - (unsigned long)it->sendMs);
            if (!pc.have) {
                pc.offsetMs = off; pc.have = true; pc.lastCreepMs = now;
            } else {
                unsigned long dt = now - pc.lastCreepMs;
                if (dt >= 500) { // creep ~2 ms/s toward slower routes
                    pc.offsetMs += (long)(dt / 500);
                    pc.lastCreepMs = now;
                }
                if (off < pc.offsetMs) pc.offsetMs = off;
            }
            t = (unsigned long)((long)it->sendMs + pc.offsetMs);
            if ((long)(t - now) > 0) t = now;
        }
        if (d.interp.push(it->e, it->source, t, now)) {
            d.lastSeenMs = now;
            d.streamOwner = it->ownerId;
            std::map<Key,ActorHandoff>::iterator handoff=actorHandoffs_.find(keyOf(it->e));
            if (handoff!=actorHandoffs_.end() && handoff->second.destination==it->ownerId)
                actorHandoffs_.erase(handoff);
        }
    }
}

void Replicator::setOwnedContainerHand(const unsigned int hand[5]) {
    ownedContainers_.clear();
    Key k; k.t = hand[0]; k.c = hand[1]; k.cs = hand[2]; k.i = hand[3]; k.s = hand[4];
    ownedContainers_.insert(k);
}

void Replicator::ingestInv(Inbound& in) {
    std::deque<InboundInv> got;
    std::deque<InboundInvXferAck> verdicts;
    in.drainInventory(got, verdicts);
    if (receivedXferAcks_.empty()) receivedXferAcks_.swap(verdicts);
    else for (std::deque<InboundInvXferAck>::iterator v = verdicts.begin(); v != verdicts.end(); ++v) {
        receivedXferAcks_.push_back(InboundInvXferAck());
        InboundInvXferAck& pending = receivedXferAcks_.back();
        pending.ownerId = v->ownerId; pending.pkt = v->pkt; pending.contents.swap(v->contents);
    }
    typedef std::pair<u32,Key> PendingKey;
    for (std::deque<InboundInv>::iterator it=got.begin();it!=got.end();++it) {
        const Key wire=keyForInvLocalHand(it->cKey);
        if (it->flags & INV_FLAG_CHECKPOINT_ACK) {
            bool issuedEnvironmentCheckpoint=false,coveredOwnedWorldCheckpoint=false;
            if (isHostRole() && it->ownerId>0 && it->ownerId<MAX_PLAYERS) {
                for (unsigned pass=0;pass<2 && !issuedEnvironmentCheckpoint;++pass) {
                    const std::map<TransferId,WorldPickup>& records=pass?worldPickups_:worldPickupHistory_;
                    for (std::map<TransferId,WorldPickup>::const_iterator w=records.begin();w!=records.end();++w)
                        if (keyForInvLocalHand(&w->second.request.dType)==wire &&
                            w->second.observers.acknowledge(it->ownerId,it->revision)) {
                            issuedEnvironmentCheckpoint=true;break;
                        }
                }
                for (std::map<TransferId,WorldPickup>::const_iterator w=worldPickups_.begin();w!=worldPickups_.end();++w) {
                    const WorldPickup& pickup=w->second;
                    if (issuedEnvironmentCheckpoint && keyForInvLocalHand(&pickup.request.dType)==wire &&
                        pickup.request.ownerId==it->ownerId && pickup.proven && pickup.checkpointPublished &&
                        pickup.checkpoint<=it->revision) {
                        std::map<Key,std::pair<u32,u32> >::const_iterator old=inventoryAwaitingActorAck_.find(wire);
                        if (old!=inventoryAwaitingActorAck_.end() && old->second.second==pickup.checkpoint)
                            coveredOwnedWorldCheckpoint=true;
                    }
                }
            }
            std::map<Key,std::pair<u32,u32> >::iterator awaited=inventoryAwaitingActorAck_.find(wire);
            if (isHostRole() && it->ownerId>0 && awaited!=inventoryAwaitingActorAck_.end() &&
                awaited->second.first==it->ownerId &&
                (awaited->second.second==it->revision || coveredOwnedWorldCheckpoint)) {
                inventoryAwaitingActorAck_.erase(awaited);
                bool active=false;
                for (std::map<TransferId,WorldPickup>::const_iterator pickup=worldPickups_.begin();
                     pickup!=worldPickups_.end();++pickup)
                    if (keyForInvLocalHand(&pickup->second.request.dType)==wire) { active=true;break; }
                if (!active) environmentCommittedActors_.erase(wire);
            }
            if (isHostRole() && it->ownerId>0 && it->ownerId<MAX_PLAYERS)
                for (std::map<TransferId,WorldPickup>::iterator pickup=worldPickups_.begin();
                     pickup!=worldPickups_.end();++pickup) {
                    const InvXferPacket& p=pickup->second.request;
                    if ((pickup->second.checkpoint==it->revision ||
                         (issuedEnvironmentCheckpoint && pickup->second.proven && pickup->second.checkpointPublished &&
                          pickup->second.checkpoint && pickup->second.checkpoint<=it->revision &&
                          (pickup->second.checkpointPeers&(1u<<it->ownerId)))) &&
                        keyForInvLocalHand(&p.dType)==wire)
                        pickup->second.checkpointPeers&=~(1u<<it->ownerId);
                }
            continue;
        }
        if (it->flags & INV_FLAG_WORLD_BEFORE) {
            if (!environmentActorWorld_ || !environmentPickupAuthority_ ||
                (isHostRole() ? it->ownerId==0 || it->ownerId>=MAX_PLAYERS : it->ownerId!=0) ||
                it->keyKind || (it->flags & ~INV_FLAG_WORLD_BEFORE) || !it->revision || invPending_.size()>=128) continue;
            if (!isHostRole()) {
                // Same owner/actor/checkpoint may arrive in this drain with its
                // WORLD_AFTER. Keep the immutable before plane in separate storage.
                const std::pair<Key,u32> beforeId(wire,it->revision);
                bool alreadyBound=false;
                for (std::map<WorldPickupReplicaId,WorldPickupReplica>::const_iterator replica=worldPickupReplicas_.begin();
                     replica!=worldPickupReplicas_.end();++replica)
                    if (replica->first.first==wire && replica->second.command.actorRevision==it->revision &&
                        replica->second.beforeReady && !replica->second.completed && !replica->second.retired &&
                        environmentPickupAuthority_ && environmentPickupAuthority_->pickupScopeCurrent(replica->second.command))
                        { alreadyBound=true;break; }
                if (alreadyBound) continue; // admitted immutable digest already owns this plane
                if (!worldPickupReplicaBefores_.count(beforeId) && worldPickupReplicaBefores_.size()>=MAX_PLAYERS*4096) continue;
                const InvItemEntry* rows=it->items.empty()?0:&it->items[0];
                const u32 digest=inventorySnapshotDigest(rows,(unsigned)it->items.size());
                const bool valid=inventory_transaction::checkpointParentsValid(rows,(unsigned)it->items.size());
                std::map<std::pair<Key,u32>,WorldPickupReplicaBefore>::iterator prior=worldPickupReplicaBefores_.find(beforeId);
                if (prior!=worldPickupReplicaBefores_.end()) {
                    if (prior->second.digest!=digest || !valid) {
                        prior->second.valid=false;
                        coop::logLine("[environment-pickup] REJECT changed-payload replica beforeimage replay");
                    }
                    continue;
                }
                WorldPickupReplicaBefore& before=worldPickupReplicaBefores_[beforeId];
                before.digest=digest;before.valid=valid;
                continue;
            }
            // This complete preimage is only staged here. No native inventory
            // can consume it until an authenticated exact intent owns the actor.
            InboundInv& before=invPending_[PendingKey(it->ownerId,wire)];
            before.ownerId=it->ownerId;before.keyKind=it->keyKind;
            before.flags=it->flags;before.revision=it->revision;
            memcpy(before.cKey,it->cKey,sizeof(before.cKey));before.items.swap(it->items);
            continue;
        }
        if ((it->flags & INV_FLAG_TRANSACTION) && (isHostRole() || it->ownerId!=0)) continue;
        if ((it->flags & INV_FLAG_WORLD_AFTER) && (!environmentActorWorld_ || !environmentPickupAuthority_ ||
            isHostRole() || it->ownerId!=0 || it->keyKind || !it->revision ||
            it->flags!=(INV_FLAG_TRANSACTION|INV_FLAG_CHECKPOINT|INV_FLAG_WORLD_AFTER))) continue;
        if (isHostRole() && it->ownerId>0 &&
            (inventoryResyncPeers_.count(it->ownerId) || inventoryResyncActors_.count(wire) ||
             inventoryAwaitingActorAck_.count(wire))) continue;
        const PendingKey identity(it->ownerId,wire);
        const bool environmentAfter=(it->flags & INV_FLAG_WORLD_AFTER)!=0;
        if (!environmentAfter && environmentCheckpointHeld(wire)) continue;
        unsigned int heldActor[5];
        if (resolveInvWireHand(wire,heldActor) && engine::environmentPickupActorPending(heldActor) &&
            !(it->ownerId==0 && !isHostRole() && (it->flags & INV_FLAG_TRANSACTION))) continue;
        bool heldReplica=false;
        if (!isHostRole())
            for (std::map<WorldPickupReplicaId,WorldPickupReplica>::const_iterator r=worldPickupReplicas_.begin();
                 r!=worldPickupReplicas_.end();++r)
                if (r->first.first==wire && !r->second.completed &&
                    r->second.generation==engine::groundItemIdentityGeneration() &&
                    (r->second.native.attempted() || (!r->second.retired && environmentPickupAuthority_ &&
                        (environmentPickupAuthority_->pickupScopeCurrent(r->second.command) ||
                         environmentPickupAuthority_->pickupScopePending(r->second.command))))) { heldReplica=true;break; }
        if (heldReplica && !(it->ownerId==0 && (it->flags & INV_FLAG_WORLD_AFTER) &&
            (it->flags & INV_FLAG_TRANSACTION))) continue;
        // Coalescing must finish before accepting a receive revision: a newer
        // ordinary snapshot in this drain cannot invalidate its required AFTER.
        InventorySnapshotRevision candidate=invRevision_[identity];
        const bool accepted=candidate.accept(it->revision,(it->flags & INV_FLAG_TRANSACTION)!=0);
        const bool scopedEnvironmentReplay=(it->flags & INV_FLAG_WORLD_AFTER) &&
            it->revision==invRevision_[identity].received && it->revision==invRevision_[identity].committed;
        if (!accepted && !scopedEnvironmentReplay) {
            unsigned int local[5];
            if ((it->flags & INV_FLAG_CHECKPOINT) && !(it->flags & INV_FLAG_WORLD_AFTER) && resolveInvWireHand(wire,local)) {
                std::map<Key,InvRecv>::const_iterator applied=invRecv_.find(keyForInvLocalHand(local));
                if (applied!=invRecv_.end() && applied->second.ownerId==0 &&
                    applied->second.revision==it->revision && applied->second.checkpoint &&
                    applied->second.environment==((it->flags & INV_FLAG_WORLD_AFTER)!=0) &&
                    !applied->second.dirty && !applied->second.truncated)
                    inventoryCheckpointAcks_[wire]=InventoryCheckpointAck(it->revision,applied->second.environment);
            }
            continue;
        }
        std::map<PendingKey,InboundInv>::iterator retained=invPending_.find(identity);
        if (retained!=invPending_.end() && (retained->second.flags & INV_FLAG_WORLD_AFTER) &&
            !environmentCheckpointHeld(wire)) {
            invPending_.erase(retained);retained=invPending_.end();
        }
        if (retained!=invPending_.end() && !(retained->second.flags & INV_FLAG_WORLD_BEFORE) &&
            !inventory_transaction::pendingInventorySupersedes(it->revision,environmentAfter,
                retained->second.revision,(retained->second.flags & INV_FLAG_WORLD_AFTER)!=0)) continue;
        if (it->flags & INV_FLAG_WORLD_AFTER) {
            if (!environmentActorCheckpointImages_.count(wire) && environmentActorCheckpointImages_.size()>=4096) continue;
            EnvironmentActorCheckpointImage& known=environmentActorCheckpointImages_[wire];
            if (known.generation==engine::groundItemIdentityGeneration() && known.revision &&
                !inventory_transaction::pendingInventorySupersedes(it->revision,true,known.revision,true)) continue;
            if (known.revision==it->revision &&
                !inventory_transaction::equivalentCheckpoint(known.items.empty()?0:&known.items[0],(unsigned)known.items.size(),
                    it->items.empty()?0:&it->items[0],(unsigned)it->items.size())) continue;
            if (known.revision!=it->revision) known.items=it->items;
            if (known.revision!=it->revision || !known.precedence.pending)
                known.precedence.stage(environmentPickupAuthority_->pickupControlRevision());
            known.revision=it->revision;known.generation=engine::groundItemIdentityGeneration();
        }
        InboundInv& pending=invPending_[identity];
        pending.ownerId=it->ownerId; pending.keyKind=it->keyKind;
        pending.flags=it->flags; pending.revision=it->revision;
        memcpy(pending.cKey,it->cKey,sizeof(pending.cKey));
        pending.items.swap(it->items);
    }
    if (!isHostRole())
        for (std::map<WorldPickupReplicaId,WorldPickupReplica>::iterator replica=worldPickupReplicas_.begin();
             replica!=worldPickupReplicas_.end();++replica) {
            WorldPickupReplica& r=replica->second;
            if (r.beforeReady || r.native.attempted() || r.completed || r.retired ||
                !environmentPickupAuthority_ || !environmentPickupAuthority_->pickupScopeCurrent(r.command)) continue;
            std::map<std::pair<Key,u32>,WorldPickupReplicaBefore>::iterator before=worldPickupReplicaBefores_.find(
                std::make_pair(replica->first.first,r.command.actorRevision));
            if (before==worldPickupReplicaBefores_.end()) continue;
            if (!r.beforeReady && !r.native.attempted() && !r.completed && !r.retired) {
                if (!before->second.valid || before->second.digest!=r.command.worldActorDigest) r.retired=true;
                else r.beforeReady=true; // historical kit is authenticated, never installed or retained per observer
            }
            worldPickupReplicaBefores_.erase(before);
        }
    for (std::map<PendingKey,InboundInv>::iterator it=invPending_.begin();it!=invPending_.end();) {
        if (it->second.flags & INV_FLAG_WORLD_BEFORE) {
            bool matched=false;
            for (std::map<TransferId,WorldPickup>::iterator pickup=worldPickups_.begin();
                 pickup!=worldPickups_.end();++pickup) {
                WorldPickup& w=pickup->second;const InvXferPacket& p=w.request;
                if (w.retired || p.ownerId!=it->second.ownerId || p.actorRevision!=it->second.revision ||
                    !(keyForInvLocalHand(&p.dType)==it->first.second)) continue;
                matched=true;
                if (w.preimageReady || w.submitted) break; // no replay may rewrite or reject admitted native work
                if (inventorySnapshotDigest(it->second.items.empty()?0:&it->second.items[0],
                        (unsigned)it->second.items.size())!=p.worldActorDigest) {
                    w.rejected=true;break;
                }
                if (!w.preimageReady && !w.submitted &&
                    inventory_transaction::checkpointParentsValid(it->second.items.empty()?0:&it->second.items[0],
                        (unsigned)it->second.items.size())) {
                    w.before.swap(it->second.items);w.preimageReady=true;
                }
                break;
            }
            if (matched) invPending_.erase(it++);else ++it;
            continue;
        }
        unsigned int local[5];
        if (!isHostRole() && (it->second.flags & INV_FLAG_WORLD_AFTER)) {
            if (!environmentCheckpointHeld(it->first.second)) { invPending_.erase(it++);continue; }
            EnvironmentAnchor attested={};
            if (!environmentPickupAuthority_ ||
                !environmentPickupAuthority_->pickupActorCheckpoint(it->second.cKey,it->second.revision,attested) ||
                !resolveEnvironmentPickupActor(it->first.second,it->second.revision,local)) { ++it;continue; }
        } else if (!resolveInvWireHand(it->first.second,local)) { ++it; continue; }
        if (!(it->second.flags & INV_FLAG_WORLD_AFTER) && environmentCheckpointHeld(it->first.second)) { ++it;continue; }
        InventorySnapshotRevision& revision=invRevision_[it->first];
        const bool environmentReplay=(it->second.flags & INV_FLAG_WORLD_AFTER) &&
            it->second.revision==revision.received && it->second.revision==revision.committed;
        if (!revision.accept(it->second.revision,(it->second.flags & INV_FLAG_TRANSACTION)!=0) && !environmentReplay) {
            if (it->second.flags & INV_FLAG_WORLD_AFTER)
                finishEnvironmentCheckpoint(it->first.second,it->second.revision);
            invPending_.erase(it++);continue;
        }
        Key k=keyForInvLocalHand(local);
        // Only a HOST-committed operation may reconcile our own pocket.
        const bool transaction=it->second.ownerId==0 &&
            (it->second.flags & INV_FLAG_TRANSACTION)!=0;
        bool own=ownHands_.count(k) || ownedContainers_.count(k);
        if ((!own || transaction) && !(isHostRole() && ownerClassForHand(local)==0)) {
            InvRecv& r=invRecv_[k];
            r.wireKey=it->first.second;
            r.environmentReplay=r.environment && r.ownerId==0 && r.revision==it->second.revision &&
                (r.environmentReplay || !r.dirty);
            r.ownerId=it->second.ownerId; r.items.swap(it->second.items); r.dirty=true;
            r.revision=it->second.revision; r.transaction=transaction;
            r.checkpoint=(it->second.flags & INV_FLAG_CHECKPOINT)!=0;
            r.environment=(it->second.flags & INV_FLAG_WORLD_AFTER)!=0;
            r.truncated=(it->second.flags & INV_FLAG_TRUNCATED)!=0;
            // Ordinary commits close extraction at ingest. ENV authority may
            // target another observer: its locally owned actor is frozen only
            // by a matching exact request/grant, never by broadcast alone.
            if (own && transaction && !r.environment) engine::setInventoryCheckpointPending(local,true);
        }
        invPending_.erase(it++);
    }
}

void Replicator::latchTabs(const std::vector<std::pair<u32, u32> >& ctnrs) {
    if (!squadSync_) return; // legacy per-tick ranking needs no state
    for (unsigned int i = 0; i < ctnrs.size(); ++i) {
        if (tabRank_.find(ctnrs[i]) != tabRank_.end()) continue;
        unsigned int next = (unsigned int)tabRank_.size();
        tabRank_[ctnrs[i]] = next;
        if (next >= 2) { // session-start seeding of the standard 2-tab save is silent
            char b[96];
            _snprintf(b, sizeof(b) - 1, "[squad] LATCH cont=%u,%u rank=%u",
                      ctnrs[i].first, ctnrs[i].second, next);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
    }
}

void Replicator::decideTabs(const EntityState* raw, unsigned int nSquad,
                            const std::vector<std::pair<u32, u32> >& ctnrs) {
    if (!squadSync_) return;   // legacy per-tick ranking owns nothing durably
    bool seeding = (tabsSeeded_ == 0);
    for (unsigned int i = 0; i < ctnrs.size(); ++i) {
        if (tabOwned_.find(ctnrs[i]) != tabOwned_.end()) continue;
        unsigned int rank = tabRankFor(ctnrs[i], ctnrs);
        bool owned;
        const char* why;
        if (seeding) {
            // The save's own tabs, ranked identically on both clients: the
            // historical rule, so nothing about a normal session changes.
            owned = ownRanks_.empty() ? (rank == 0u) : (ownRanks_.count(rank) != 0);
            why = "seed";
        } else {
            // A tab that did not exist at session start. Its rank is a local
            // number the peer does not share, so the rank rule cannot answer -
            // ask who authored the bodies standing in it. The pins are still
            // present at this moment (the move/recruit that created the tab is
            // what put them there); capturing the answer HERE is what makes it
            // survive the later EXIT that clears them.
            int verdict = 0;   // +1 ours, -1 peer's, 0 nobody claims it
            for (unsigned int m = 0; m < nSquad; ++m) {
                if (raw[m].hContainer != ctnrs[i].first ||
                    raw[m].hContainerSerial != ctnrs[i].second) continue;
                Key k = keyOf(raw[m]);
                if (pinOwned_.count(k)) { verdict = 1; break; }
                if (pinPeer_.count(k))  verdict = -1;
            }
            owned = (verdict == 1) ? true
                                   : ((verdict == -1) ? false : isHostRole());
            why = (verdict == 1) ? "pin-own"
                                 : ((verdict == -1) ? "pin-peer" : "host-fallback");
        }
        tabOwned_[ctnrs[i]] = owned;
        if (!seeding) {
            char b[128];
            _snprintf(b, sizeof(b) - 1, "[squad] TABOWN cont=%u,%u rank=%u own=%d via=%s",
                      ctnrs[i].first, ctnrs[i].second, rank, owned ? 1 : 0, why);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
    }
    // Freeze the shared-rank prefix at the end of the seeding pass.
    if (seeding && !ctnrs.empty()) tabsSeeded_ = (unsigned int)tabRank_.size();
}

bool Replicator::ownsTab(const std::pair<u32, u32>& key, unsigned int rank) const {
    std::map<std::pair<u32, u32>, bool>::const_iterator it = tabOwned_.find(key);
    if (it != tabOwned_.end()) return it->second;
    // Not yet decided (squadSync_ off, or the first tick of a fresh container):
    // the historical rule, so this is never MORE permissive than before.
    return ownRanks_.empty() ? (rank == 0u) : (ownRanks_.count(rank) != 0);
}
u32 Replicator::playerActorOwner(const Key& actor) const {
    std::map<Key,u32>::const_iterator explicitOwner=playerActorOwners_.find(actor);
    if (explicitOwner!=playerActorOwners_.end()) return explicitOwner->second;
    std::map<std::pair<u32,u32>,unsigned int>::const_iterator rank=
        tabRank_.find(std::make_pair(actor.c,actor.cs));
    return rank!=tabRank_.end() && rankIsShared(rank->second) && rank->second<MAX_PLAYERS
        ? (u32)rank->second : OWNER_ID_ALL;
}
bool Replicator::validInitialPlayerClaim(GameWorld* gw,const Key& actor,u32 ownerId,
                                       unsigned playerCount) const {
    // Previously claimed actors cannot be stolen by another admitted peer.
    std::map<Key,u32>::const_iterator claimed=playerActorOwners_.find(actor);
    if (claimed!=playerActorOwners_.end() && claimed->second!=0) return false;
    return engine::validateJoinSquadClaim(gw,resolveEventChar(actor),ownerId,playerCount);
}


unsigned int Replicator::tabRankFor(const std::pair<u32, u32>& key,
                                    const std::vector<std::pair<u32, u32> >& ctnrs) const {
    if (squadSync_) {
        std::map<std::pair<u32, u32>, unsigned int>::const_iterator it =
            tabRank_.find(key);
        return it == tabRank_.end() ? 0xFFFFFFFFu : it->second;
    }
    return (unsigned int)(std::lower_bound(ctnrs.begin(), ctnrs.end(), key)
                          - ctnrs.begin());
}

void Replicator::logSmoothSummary() {
    float zeroFrac = (activeFrames_ > 0)
                         ? (float)zeroWhileActive_ / (float)activeFrames_
                         : 0.0f;
    char b[176];
    _snprintf(b, sizeof(b) - 1,
              "SCENARIO SMOOTH active=%lu zeroWhileActive=%lu zeroFrac=%.3f maxStep=%.3f slewSkip=%lu",
              activeFrames_, zeroWhileActive_, zeroFrac, maxStep_, slewSkipFrames_);
    b[sizeof(b) - 1] = '\0';
    coop::logLine(b);

    // zeroFrac population audit (see the zp* declarations): what the frozen
    // frames actually WERE. Everything but `free` is a body that could not have
    // walked that frame, so it bounds how much of zeroFrac is even addressable.
    char zp[208];
    _snprintf(zp, sizeof(zp) - 1,
              "SCENARIO ZEROPOP zero=%lu down=%lu carried=%lu furn=%lu chain=%lu "
              "crawl=%lu sneak=%lu squadIdle=%lu alias=%lu stall=%lu",
              zeroWhileActive_, zpDown_, zpCarried_, zpFurn_, zpChain_,
              zpCrawl_, zpSneak_, zpSquadIdle_, zpAlias_, zpStall_);
    zp[sizeof(zp) - 1] = '\0';
    coop::logLine(zp);

    // Motion-onset audit (see the onset* declarations): is zeroFrac reporting
    // stutter, or is it reporting how often the body re-entered scoring? Each
    // bucket's fraction is what to read - if early runs far above steady, the
    // metric is charging render catch-up at motion onset, and the low-sample
    // runs fail because bursty motion pays that toll repeatedly.
    float eF = (onActiveEarly_  > 0) ? (float)onZeroEarly_  / (float)onActiveEarly_  : 0.0f;
    float mF = (onActiveMid_    > 0) ? (float)onZeroMid_    / (float)onActiveMid_    : 0.0f;
    float sF = (onActiveSteady_ > 0) ? (float)onZeroSteady_ / (float)onActiveSteady_ : 0.0f;
    char on[240];
    _snprintf(on, sizeof(on) - 1,
              "SCENARIO ONSET reentries=%lu earlyN=%lu earlyZero=%lu earlyFrac=%.3f "
              "midN=%lu midZero=%lu midFrac=%.3f steadyN=%lu steadyZero=%lu steadyFrac=%.3f",
              onsetReentries_, onActiveEarly_, onZeroEarly_, eF,
              onActiveMid_, onZeroMid_, mF,
              onActiveSteady_, onZeroSteady_, sF);
    on[sizeof(on) - 1] = '\0';
    coop::logLine(on);

    // Anim-truth oracle: fraction of translating frames that did NOT report a
    // real walk state. Low == engine is walking the body (Stage 3 goal); high ==
    // the body slides a static pose (the float bug).
    unsigned long floatFrames = (translateFrames_ > walkTruthFrames_)
                                    ? (translateFrames_ - walkTruthFrames_) : 0;
    float floatFrac = (translateFrames_ > 0)
                          ? (float)floatFrames / (float)translateFrames_
                          : 0.0f;
    char a[160];
    _snprintf(a, sizeof(a) - 1,
              "SCENARIO ANIM translate=%lu walkTruth=%lu floatFrac=%.3f",
              translateFrames_, walkTruthFrames_, floatFrac);
    a[sizeof(a) - 1] = '\0';
    coop::logLine(a);

    // March-in-place oracle: of the at-rest frames, fraction where the body played
    // a walk clip while NOT moving. High == "walking on the spot" (the failure the
    // float oracle cannot see, e.g. a host-seated NPC stuck walking on the join).
    float marchFrac = (restSampleFrames_ > 0)
                          ? (float)marchFrames_ / (float)restSampleFrames_
                          : 0.0f;
    // hold/settle/rlps attribute those march frames (see the counter decls). They
    // are appended AFTER marchFrac so Test-MarchInPlace's regex still matches.
    char m[224];
    _snprintf(m, sizeof(m) - 1,
              "SCENARIO MARCH restSamples=%lu march=%lu marchFrac=%.3f "
              "hold=%lu settle=%lu rlps=%lu holdDip=%lu holdStop=%lu",
              restSampleFrames_, marchFrames_, marchFrac,
              marchHold_, marchSettle_, marchRelapse_,
              marchHoldDip_, marchHoldStop_);
    m[sizeof(m) - 1] = '\0';
    coop::logLine(m);

    // Step-2 pruning evidence: how often the legacy quieting patchwork actually
    // fired this run. Sustained relapse=0 across regressions = the I11 re-quiet is
    // dead code under default AI-suspend and can be deleted; detach counts feed the
    // KENSHICOOP_NO_DETACH A/B decision.
    char q[160];
    _snprintf(q, sizeof(q) - 1,
              "SCENARIO QUIET relapse=%lu sitOrders=%lu detach=%lu noDetach=%d "
              "crawlPhys=%lu",
              quietRelapse_, sitOrders_, detachUses_, noDetach_ ? 1 : 0,
              crawlPhysRestore_);
    q[sizeof(q) - 1] = '\0';
    coop::logLine(q);

    // Step-4 evidence: how much of the driven set the divergence gate handed back
    // to local AI. grants>0 = the mechanism engages; the npc_track oracle proves
    // trusted bodies still track.
    if (gateAuthority_) {
        char t[128];
        _snprintf(t, sizeof(t) - 1,
                  "SCENARIO TRUST grants=%lu revokes=%lu", trustGrants_, trustRevokes_);
        t[sizeof(t) - 1] = '\0';
        coop::logLine(t);
    }

    // Step-5 evidence: suppression churn under the hysteresis band (split_interest
    // metric; boundary flip-flops show up as high counts).
    char au[112];
    _snprintf(au, sizeof(au) - 1,
              "SCENARIO AUTH suppresses=%lu restores=%lu", authSuppresses_, authRestores_);
    au[sizeof(au) - 1] = '\0';
    coop::logLine(au);

    // Protocol 36 jumpiness evidence: what regime the interp buffer ran in
    // (extrapFrac = starvation share of all samples) and how often the drive
    // layer had to hard-snap / re-path. Under WAN jitter these are the numbers
    // the interp fixes must move.
    {
        unsigned long total = interpLerp_ + interpSingle_ + interpClampOld_ +
                              interpExtrap_ + interpSegSnap_;
        float extrapFrac = (total > 0)
                               ? (float)(interpExtrap_ + interpClampOld_) / (float)total
                               : 0.0f;
        char ip[240];
        _snprintf(ip, sizeof(ip) - 1,
                  "SCENARIO INTERP samples=%lu lerp=%lu extrap=%lu clamp=%lu seg=%lu "
                  "extrapFrac=%.3f snapSq=%lu snapNpc=%lu reissueSq=%lu reissueNpc=%lu "
                  "restFlip=%lu pruned=%lu",
                  total, interpLerp_, interpExtrap_, interpClampOld_, interpSegSnap_,
                  extrapFrac, hardSnapSquad_, hardSnapNpc_,
                  walkReissueSquad_, walkReissueNpc_, restFlipNpc_, authPruned_);
        ip[sizeof(ip) - 1] = '\0';
        coop::logLine(ip);
    }

    // Step-3 evidence: how many locally-simulated melee hits the damage guard
    // intercepted vs passed through. guarded>0 in a combat scenario proves the
    // hook engaged (complements the blood-flat vitals check).
    if (dmgGuard_) {
        unsigned long guarded = 0, passed = 0;
        engine::damageGuardStats(&guarded, &passed);
        char dg[112];
        _snprintf(dg, sizeof(dg) - 1,
                  "SCENARIO DMGGUARD guarded=%lu passed=%lu", guarded, passed);
        dg[sizeof(dg) - 1] = '\0';
        coop::logLine(dg);
    }
}


void Replicator::setEnvironmentActorScope(GameWorld* world,u64 worldToken,u32 load,bool host,bool live) {
    if (!live || !world || !worldToken || !load) {
        retireEnvironmentPickups(OWNER_ID_ALL,true);
        environmentCommittedActors_.clear();
        environmentActorBindings_.clear();environmentActorWorld_=0;
        environmentPickupActorBindings_.clear();
        environmentActorCheckpointImages_.clear();
        environmentActorWorldToken_=0;environmentActorLoad_=0;environmentActorHost_=false;
        environmentActorEpoch_=0;
        return;
    }
    if (environmentActorWorld_!=world || environmentActorWorldToken_!=worldToken ||
        environmentActorLoad_!=load || environmentActorHost_!=host) {
        retireEnvironmentPickups(OWNER_ID_ALL,true);
        environmentCommittedActors_.clear();
        environmentActorBindings_.clear();
        environmentPickupActorBindings_.clear();
        environmentActorCheckpointImages_.clear();
        environmentActorEpoch_=0;
    }
    environmentActorWorld_=world;environmentActorWorldToken_=worldToken;
    environmentActorLoad_=load;environmentActorHost_=host;
}

void Replicator::beginEnvironmentActorBindings() {
    if (!environmentActorWorld_ || !environmentActorWorldToken_ || !environmentActorLoad_) return;
    if (++environmentActorEpoch_==0) {
        environmentActorBindings_.clear();
        environmentActorEpoch_=1;
    }
    // Keep last cycle's nodes for reuse. Older observations cannot constrain
    // a newer authenticated snapshot or consume the bounded binding capacity.
    for (std::map<Key,EnvironmentActorBinding>::iterator it=environmentActorBindings_.begin();
         it!=environmentActorBindings_.end();)
        if (it->second.epoch!=environmentActorEpoch_-1) environmentActorBindings_.erase(it++);
        else ++it;
}

bool Replicator::encodeEnvironmentActor(const unsigned int local[5],u32* owner,unsigned int wire[5]) const {
    if (!local || !owner || !wire || localId_>=MAX_PLAYERS) return false;
    Character* c=engine::resolveCharByHand(local[3],local[4],local[0],local[1],local[2]);
    unsigned int actual[5];
    if (!c || !engine::readObjectHand(reinterpret_cast<RootObject*>(c),actual) ||
        memcmp(actual,local,sizeof(actual))) return false;
    const Key native=keyForInvLocalHand(local);
    Key canonical=ownedWireKey(native);
    std::map<Character*,Key>::const_iterator binding=canonicalOf_.find(c);
    bool observed=false;
    const bool scoped=environmentActorWorld_ && environmentActorWorldToken_ && environmentActorLoad_;
    if (scoped && !environmentActorHost_ && environmentActorEpoch_ &&
        !ownHands_.count(native) && !pinOwned_.count(native) &&
        (binding==canonicalOf_.end() || !playerActorOwners_.count(binding->second))) {
        std::map<Key,Driven>::const_iterator driven=
            binding==canonicalOf_.end() ? targets_.end() : targets_.find(binding->second);
        if (driven==targets_.end() || driven->second.streamOwner==0) {
            for (std::map<Key,EnvironmentActorBinding>::const_iterator it=environmentActorBindings_.begin();
                 it!=environmentActorBindings_.end();++it) {
                const EnvironmentActorBinding& b=it->second;
                if (b.epoch!=environmentActorEpoch_ || !(b.local==native)) continue;
                EnvironmentAnchor identity;
                if (b.ambiguous || observed || b.anchor.actorOwner!=0 ||
                    playerActorOwners_.count(it->first) ||
                    !engine::readEnvironmentActorIdentity(environmentActorWorld_,local,&identity) ||
                    strcmp(b.anchor.sid,identity.sid) ||
                    strcmp(b.anchor.instance,identity.instance)) return false;
                canonical=it->first;observed=true;
            }
        }
    }
    if (observed) {
        *owner=0;
    } else if (binding!=canonicalOf_.end()) {
        canonical=binding->second;
        std::map<Key,Driven>::const_iterator driven=targets_.find(canonical);
        if (driven==targets_.end() || !driven->second.lastSeenMs ||
            driven->second.streamOwner>=MAX_PLAYERS) return false;
        *owner=driven->second.streamOwner;
    } else if (ownHands_.count(native) || pinOwned_.count(native)) {
        std::map<Key,u32>::const_iterator claimed=playerActorOwners_.find(canonical);
        if (claimed==playerActorOwners_.end() || claimed->second!=localId_) return false;
        *owner=localId_;
    } else {
        EnvironmentAnchor identity;
        if (scoped && !engine::readEnvironmentActorIdentity(environmentActorWorld_,local,&identity)) return false;
        if (!playerActorOwners_.count(canonical) && hostBody_.count(canonical))
            *owner=localId_; // ordinary published body
        else if (scoped && environmentActorHost_ && localId_==0 &&
                 !playerActorOwners_.count(canonical))
            *owner=0; // pre-READY host saved actor
        else return false;
    }
    wire[0]=canonical.t;wire[1]=canonical.c;wire[2]=canonical.cs;
    wire[3]=canonical.i;wire[4]=canonical.s;
    return true;
}
// Item anchors only. Inventory transactions and player claims still require
// the actual stream owner returned by encodeEnvironmentActor.
bool Replicator::encodeEnvironmentActorAnchor(const unsigned int local[5],u32* owner,unsigned int wire[5]) const {
    if (!encodeEnvironmentActor(local,owner,wire)) return false;
    if (!*owner || !environmentActorWorld_ || !environmentActorWorldToken_ || !environmentActorLoad_) return true;
    const Key key=keyForInvLocalHand(wire);
    EnvironmentAnchor identity={};
    if (!engine::readEnvironmentActorIdentity(environmentActorWorld_,local,&identity)) return false;
    bool hostIdentity=environmentActorHost_ && localId_==0;
    if (!environmentActorHost_ && environmentActorEpoch_) {
        std::map<Key,EnvironmentActorBinding>::const_iterator it=environmentActorBindings_.find(key);
        if (it!=environmentActorBindings_.end()) {
            const EnvironmentActorBinding& b=it->second;
            hostIdentity=b.epoch==environmentActorEpoch_ && !b.ambiguous && b.anchor.actorOwner==0 &&
                b.local==key && !strcmp(b.anchor.sid,identity.sid) && !strcmp(b.anchor.instance,identity.instance);
        }
    }
    *owner=environment::savedNpcCatalogOwner(*owner,local,wire,
        playerActorOwners_.count(key) || ownHands_.count(key) || pinOwned_.count(key),hostIdentity);
    return true;
}
bool Replicator::resolveEnvironmentActor(u32 owner,const unsigned int wire[5],unsigned int local[5]) const {
    if (owner>=MAX_PLAYERS || !wire || !local) return false;
    const Key key=keyForInvLocalHand(wire);
    Character* c=resolveEventChar(key);
    if (!c) return false;
    if (owner!=localId_) {
        std::map<Key,Driven>::const_iterator driven=targets_.find(key);
        std::map<Character*,Key>::const_iterator binding=canonicalOf_.find(c);
        if (driven==targets_.end() || driven->second.streamOwner!=owner ||
            !driven->second.lastSeenMs || binding==canonicalOf_.end() ||
            !(binding->second==key)) return false;
    }
    unsigned int encoded[5];u32 actualOwner=MAX_PLAYERS;
    return engine::readObjectHand(reinterpret_cast<RootObject*>(c),local) &&
        encodeEnvironmentActor(local,&actualOwner,encoded) && actualOwner==owner &&
        !memcmp(encoded,wire,5*sizeof(unsigned int));
}
bool Replicator::resolveEnvironmentActorAnchor(const EnvironmentAnchor& anchor,unsigned int local[5]) {
    if (!local || !environmentActorWorld_ || !environmentActorWorldToken_ ||
        !environmentActorLoad_ || anchor.present!=1 || anchor.type!=1 ||
        anchor.actorOwner>=MAX_PLAYERS || anchor.actorKey[0]!=1 ||
        !(anchor.actorKey[3] || anchor.actorKey[4]) ||
        anchor.x!=0.0f || anchor.y!=0.0f || anchor.z!=0.0f ||
        !anchor.sid[0] || !anchor.instance[0] ||
        !memchr(anchor.sid,0,sizeof(anchor.sid)) ||
        !memchr(anchor.instance,0,sizeof(anchor.instance))) return false;
    unsigned int found[5];
    if (!engine::findEnvironmentActorByIdentity(environmentActorWorld_,anchor,found)) return false;
    const Key wire=keyForInvLocalHand(anchor.actorKey);
    const Key native=keyForInvLocalHand(found);
    if (anchor.actorOwner!=0) {
        unsigned int streamed[5];
        if (!resolveEnvironmentActor(anchor.actorOwner,anchor.actorKey,streamed) ||
            memcmp(streamed,found,sizeof(found))) return false;
        memcpy(local,found,sizeof(found));
        return true;
    }
    if (environmentActorHost_) {
        if (localId_!=0 || !(wire==native)) return false;
    } else {
        if (localId_==0 || !environmentActorEpoch_ || playerActorOwners_.count(wire)) return false;
        std::map<Key,EnvironmentActorBinding>::iterator previous=environmentActorBindings_.find(wire);
        if (previous!=environmentActorBindings_.end() &&
            previous->second.epoch==environmentActorEpoch_) {
            if (previous->second.ambiguous) return false;
            if (!(previous->second.local==native) ||
                strcmp(previous->second.anchor.sid,anchor.sid) ||
                strcmp(previous->second.anchor.instance,anchor.instance)) {
                previous->second.ambiguous=true;
                return false;
            }
        }
        for (std::map<Key,EnvironmentActorBinding>::iterator it=environmentActorBindings_.begin();
             it!=environmentActorBindings_.end();++it)
            if (!(it->first==wire) && it->second.epoch==environmentActorEpoch_ &&
                (it->second.local==native ||
                 (!strcmp(it->second.anchor.sid,anchor.sid) &&
                  !strcmp(it->second.anchor.instance,anchor.instance)))) {
                it->second.ambiguous=true;
                return false;
            }
        Character* actor=engine::resolveCharByHand(found[3],found[4],found[0],found[1],found[2]);
        std::map<Character*,Key>::const_iterator streamed=canonicalOf_.find(actor);
        if (streamed!=canonicalOf_.end() && !(streamed->second==wire)) {
            std::map<Key,Driven>::const_iterator driven=targets_.find(streamed->second);
            if (playerActorOwners_.count(streamed->second) ||
                (driven!=targets_.end() && driven->second.streamOwner!=0)) return false;
        }
        if (previous==environmentActorBindings_.end() && environmentActorBindings_.size()>=16384) {
            for (std::map<Key,EnvironmentActorBinding>::iterator it=environmentActorBindings_.begin();
                 it!=environmentActorBindings_.end() && environmentActorBindings_.size()>=16384;)
                if (it->second.epoch!=environmentActorEpoch_) environmentActorBindings_.erase(it++);
                else ++it;
            if (environmentActorBindings_.size()>=16384) return false;
        }
        EnvironmentActorBinding& binding=environmentActorBindings_[wire];
        binding.anchor=anchor;binding.local=native;
        binding.epoch=environmentActorEpoch_;binding.ambiguous=false;
    }
    unsigned int roundtrip[5];u32 actualOwner=MAX_PLAYERS;
    if (!encodeEnvironmentActorAnchor(found,&actualOwner,roundtrip) ||
        actualOwner!=anchor.actorOwner ||
        memcmp(roundtrip,anchor.actorKey,sizeof(roundtrip))) {
        if (!environmentActorHost_) environmentActorBindings_.erase(wire);
        return false;
    }
    memcpy(local,found,sizeof(found));
    return true;
}
bool Replicator::queryClaimedActor(const unsigned int local[5],u32* owner,unsigned int canonical[5]) const {
    u32 source=MAX_PLAYERS;
    if (!owner || !encodeEnvironmentActor(local,&source,canonical)) return false;
    std::map<Key,u32>::const_iterator claim=playerActorOwners_.find(keyForInvLocalHand(canonical));
    if (claim==playerActorOwners_.end() || claim->second>=MAX_PLAYERS) return false;
    *owner=claim->second;
    return true;
}
namespace {
template<class Rows> void retireOwnerRows(Rows& rows,u32 owner,bool all) {
    for (typename Rows::iterator it=rows.begin();it!=rows.end();)
        if (all || it->first.first==owner) rows.erase(it++);
        else ++it;
}
}
bool Replicator::currentActorSource(const SourceCapture& source) const {
    return source.valid() && actorSources_[source.ownerId].sameSource(source);
}

void Replicator::refreshActorSources(Inbound& in) {
    SourceCapture current[MAX_PLAYERS];
    in.actorSourceSnapshot(current);
    for (u32 owner=0; owner<MAX_PLAYERS; ++owner) {
        if (actorSources_[owner].valid() &&
            !actorSources_[owner].sameSource(current[owner]))
            retireActorSource(owner,false);
        actorSources_[owner]=current[owner];
    }
}

bool Replicator::actorPositionSource(GameWorld* gw, const Key& k,
                                    const SourceCapture& source, float x, float z) const {
    if (!currentActorSource(source)) return false;
    std::map<Key,Driven>::const_iterator it=targets_.find(k);
    if (it==targets_.end() || !it->second.interp.source().valid()) return true;
    const SourceCapture& old=it->second.interp.source();
    if (old.sameSource(source)) return source.sequence>=old.sequence;
    // Incarnations are admitted above. Different owners require an actual
    // ownership decision; a late packet cannot toggle a binding's source.
    if (source.ownerId==0 && thrown_.count(k)) return true;
    const u32 claimed=playerActorOwner(k);
    if (claimed<MAX_PLAYERS)
        return source.ownerId==claimed;
    std::map<Key,ActorHandoff>::const_iterator handoff=actorHandoffs_.find(k);
    if (handoff!=actorHandoffs_.end() && handoff->second.destination==source.ownerId)
        return true;
    if (!cellAuth_ || !gw || authorityFor(gw,x,z)!=source.ownerId) return false;
    std::map<Key,CensusPos>::const_iterator cp=censusPos_.find(k);
    if (cp!=censusPos_.end() && currentActorSource(cp->second.source) &&
        npcCensusLedger_.fresh(cp->second.source.ownerId,nowMs()))
        return authorityFor(gw,cp->second.x,cp->second.z)==source.ownerId;
    EntityState previous;
    return !it->second.interp.latest(cfg_,&previous,0,0,0) ||
        authorityFor(gw,previous.x,previous.z)==source.ownerId;
}

bool Replicator::commitActorPosition(const Key& k, const SourceCapture& source) {
    if (!currentActorSource(source)) return false;
    Driven& d=targets_[k];
#ifdef KENSHICOOP_NET_DIAG
    const u64 previousSequence=d.interp.source().sequence;
    const unsigned int previousSamples=d.interp.samples();
#endif
    if (d.interp.source().valid() && !d.interp.source().sameSource(source))
        d.interp.retireSource(); // caller proved the current positional authority
    if (!d.interp.commitPosition(source)) return false;
    d.streamOwner=source.ownerId;
    d.fresh=false; d.lastSeenMs=0;
    d.haveActual=false; d.haveDest=false; d.parked=false;
    d.walkHalted=false; d.walkStallF=0;
    d.velPeak=0; d.moveSeenMs=0; d.wasMoving=false;
    d.restEnterMs=0; d.walkBranchPrev=false; d.prevInterpMode=-1;
#ifdef KENSHICOOP_NET_DIAG
    static unsigned int commitLines=0;
    if (commitLines<128) {
        ++commitLines;
        char line[384];
        _snprintf(line,sizeof(line)-1,
            "[npc-source] action=position-commit key=%u,%u,%u,%u,%u owner=%u world=%I64u incarnation=%I64u sequence=%I64u epoch=%u captureMs=%u previousSequence=%I64u previousSamples=%u",
            k.t,k.c,k.cs,k.i,k.s,source.ownerId,source.world,source.incarnation,
            source.sequence,source.epoch,source.captureMs,previousSequence,previousSamples);
        line[sizeof(line)-1]=0; coop::logLine(line);
    }
#endif
    return true;
}

void Replicator::retireActorSource(u32 owner, bool all) {
    if (all || owner==0) environmentActorBindings_.clear();
    for (std::map<Key,EnvironmentPickupActorBinding>::iterator binding=environmentPickupActorBindings_.begin();
         binding!=environmentPickupActorBindings_.end();)
        if (all || owner==0 || binding->second.anchor.actorOwner==owner) environmentPickupActorBindings_.erase(binding++);
        else ++binding;
    for (u32 id=0; id<MAX_PLAYERS; ++id)
        if (all || id==owner) actorSources_[id]=SourceCapture();
    if (all) { peerClock_.clear(); npcCensusLedger_.clear(); censusRecvMs_=0; }
    else { peerClock_.erase(owner); npcCensusLedger_.retire(owner); }
    retireOwnerRows(censusPrev_,owner,all);
    for (std::map<Key,u32>::iterator it=censusSource_.begin();it!=censusSource_.end();) {
        if (all || it->second==owner) {
            censusHands_.erase(it->first); censusPos_.erase(it->first);
            censusFix_.erase(it->first); censusFrozen_.erase(it->first);
            parkMs_.erase(it->first); censusSource_.erase(it++);
        } else ++it;
    }
    for (std::deque<InboundSpawnInfo>::iterator it=spawnInfoPend_.begin();
         it!=spawnInfoPend_.end();)
        if (all || it->source.ownerId==owner) it=spawnInfoPend_.erase(it); else ++it;
    for (std::map<Character*,Key>::iterator it=canonicalOf_.begin();it!=canonicalOf_.end();) {
        std::map<Key,Driven>::const_iterator d=targets_.find(it->second);
        if (all || (d!=targets_.end() && (d->second.streamOwner==owner ||
            d->second.interp.source().ownerId==owner))) canonicalOf_.erase(it++);
        else ++it;
    }
    for (std::map<Key,Driven>::iterator it=targets_.begin();it!=targets_.end();++it) {
        Driven& d=it->second;
        if (!all && d.streamOwner!=owner && d.interp.source().ownerId!=owner) continue;
        d.interp.retireSource(); d.streamOwner=OWNER_ID_ALL;
        d.lastSeenMs=0; d.fresh=false; d.haveActual=false;
        d.haveDest=false; d.parked=false; d.walkHalted=false; d.walkStallF=0;
        d.velPeak=0; d.moveSeenMs=0; d.wasMoving=false;
        d.restEnterMs=0; d.walkBranchPrev=false; d.prevInterpMode=-1;
        d.taskApplied=false; d.taskBad=false; d.taskRetries=0; d.taskTick=0;
        censusFix_.erase(it->first); censusFrozen_.erase(it->first);
        parkMs_.erase(it->first);
        // Reliable death/KO/carry/furniture state is not a positional sample.
    }
}

void Replicator::onPeerDisconnected(GameWorld* gw,u32 owner) {
    const bool all=owner==OWNER_ID_ALL || (!isHostRole() && owner==0);
    if (!all && owner>=MAX_PLAYERS) return;
    if (all) retireEnvironmentPickups(OWNER_ID_ALL,false);
    else retireEnvironmentPickups(owner,false);
    announcedPlayerActors_.clear(); playerClaimPeers_=0;
    if (all)
        for (u32 id=0;id<MAX_PLAYERS;++id) retireInventoryPeer(gw,id);
    else retireInventoryPeer(gw,owner);
    retireActorSource(owner,all);
    retireOwnerRows(invPending_,owner,all);
    retireOwnerRows(invRevision_,owner,all);
    retireOwnerRows(pendingXfers_,owner,all);
    // Terminal world requests and verdicts survive connection-only retirement:
    // identity-only retries must not become a second, preimage-less admission.
    inventory_transaction::retireConnectionTransactions(transactionIntents_,appliedXfers_,
        owner,all,INV_OP_WORLD_PICKUP);
    for (std::map<Key,InvRecv>::iterator it=invRecv_.begin();it!=invRecv_.end();)
        if (all || it->second.ownerId==owner) invRecv_.erase(it++); else ++it;
    for (std::map<Key,u32>::iterator it=inventoryResyncActors_.begin();it!=inventoryResyncActors_.end();)
        if (all || it->second==owner) inventoryResyncActors_.erase(it++); else ++it;
    for (std::map<Key,std::pair<u32,u32> >::iterator it=inventoryAwaitingActorAck_.begin();it!=inventoryAwaitingActorAck_.end();)
        if (all || it->second.first==owner) inventoryAwaitingActorAck_.erase(it++); else ++it;
    if (all) { inventoryResyncPeers_.clear();inventoryCheckpointAcks_.clear(); }
    else inventoryResyncPeers_.erase(owner);
    for (std::map<Key,CarryPlacement>::iterator it=carryPlacements_.begin();it!=carryPlacements_.end();)
        if (all || it->second.owner==owner || playerActorOwner(it->first)==owner)
            carryPlacements_.erase(it++); else ++it;
    for (std::map<Key,EventPacket>::iterator it=pendingFurnitureEvents_.begin();it!=pendingFurnitureEvents_.end();)
        if (all || it->second.ownerId==owner || playerActorOwner(it->first)==owner) {
            furnitureEnterApplied_.erase(it->first);pendingFurnitureEvents_.erase(it++);
        } else ++it;
    if (all) furnitureEnterApplied_.clear();
    for (std::map<PoseFixtureKey,PoseFixtureRow>::iterator it=poseFixtureMap_.begin();it!=poseFixtureMap_.end();)
        if (all || it->first.first==owner) poseFixtureMap_.erase(it++); else ++it;
    for (std::map<Key,FixtureRow>::iterator it=fixtureMap_.begin();it!=fixtureMap_.end();++it) {
        if (all) memset(it->second.seqSeen,0,sizeof(it->second.seqSeen));
        else it->second.seqSeen[owner]=0;
    }
    for (std::map<Key,DoorRow>::iterator it=doorRows_.begin();it!=doorRows_.end();++it)
        sync::doorRetirePeerSequences(it->second.seqSeen,owner,all);
}

} // namespace coop

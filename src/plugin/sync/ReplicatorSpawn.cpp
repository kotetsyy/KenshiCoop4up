// ReplicatorSpawn.cpp - runtime-spawn proxy + event replication (monolith
// split from Replicator.cpp, 2026-07-12): syncSpawns (protocol 21 spawn
// describe/request/mint incl. far minting + creature-size/age sync),
// applyEvents (reliable EVT_* intake: KO/death/limb/recruit/treatment edges)
// and rekeyPeerBody (EVT_RECRUIT / squad-move re-keying).
//
// Shared hubs: owns proxyByKey_/spawnReq_ (mint bookkeeping); rekeys
// targets_/life_ entries in place; writes life_ via lifeSet.
// Must NOT: change any log string - log phrasing is the API consumed by the
// PowerShell oracles (see resources/CODE_MAP.md, log-tag index).

#include "ReplicatorUtil.h"

namespace coop {

// Destroy a bound proxy body only if we are the ones who created it (see
// mintedBodies_ in Replicator.h). Returns true if it was destroyed - the pointer
// is DEAD after that - and false for an adopted body, which the caller must leave
// standing and merely unbind.
//
// The distinction has real teeth on the peer-left path, which walks the whole
// proxy map: before adoption every entry there was a body this client minted, so
// destroying all of them was right. An adopted entry is one of our own townspeople,
// and destroying those would empty the town the moment the host disconnected.
bool Replicator::destroyIfMinted(GameWorld* gw, Character* c) {
    if (!c) return false;
    std::set<Character*>::iterator m = mintedBodies_.find(c);
    if (m == mintedBodies_.end()) return false; // adopted / not ours to destroy
    mintedBodies_.erase(m);
    return engine::despawnProxyNpc(gw, c);
}

void Replicator::applySpawnDeadFlag(const Key& k, u8 dead) {
    if (dead != SPAWN_BODY_DEAD && dead != SPAWN_BODY_KO) return;
    Driven& d = targets_[k];
    if (dead == SPAWN_BODY_DEAD) { d.deathLatched = true; d.koLatched = true; }
    else                         { d.koLatched = true; }
    if (ownHands_.count(k) || pinOwned_.count(k)) return;
    Character* who = engine::resolveCharByHand(k.i, k.s, k.t, k.c, k.cs);
    if (!who) {
        std::map<Key, Character*>::iterator px = proxyByKey_.find(k);
        if (px != proxyByKey_.end()) who = px->second;
    }
    if (who) engine::knockDown(who, true);
}

void Replicator::syncSpawns(GameWorld* gw, Inbound& in, NetLink& net, u32 ownerId,
                            bool isHost) {
    // Request pacing: per-hand debounce (the reliable channel guarantees
    // delivery, so a resend only covers "asked before the reply landed"),
    // a hard retry cap, and a long backoff after a NEGATIVE reply (the host
    // couldn't resolve it either - e.g. the squad despawned - or the local
    // proxy spawn failed; neither improves in seconds).
    const unsigned long REQ_DEBOUNCE_MS  = 2000;
    const unsigned int  REQ_MAX_SENDS    = 5;
    const unsigned long DENIED_RETRY_MS  = 30000;
    // Re-keyed-away hands (protocol 35): how long the OLD key stays REQ/mint-
    // dead after a re-key retired it (covers any batch/reply still in flight).
    const unsigned long REKEYED_GRACE_MS = 10000;
    // Host reply throttle: a re-request inside this window is a duplicate in
    // flight, not a new question.
    const unsigned long REPLY_THROTTLE_MS = 2000;
    // Proximity gate: only ask about unresolved hands streamed NEAR our own
    // squad (the interest capture radius is 200u). A far unresolved hand is
    // usually a BAKED NPC in a world block this client hasn't loaded yet -
    // minting a proxy for it would create a DUPLICATE once the block loads.
    const float SPAWN_REQ_RADIUS = 250.0f;
    unsigned long now = nowMs();
    (void)isHost; // protocol 23: the channel is BIDIRECTIONAL - a join RECRUIT
                  // of a runtime-born NPC mints a hand the HOST cannot resolve,
                  // so BOTH sides answer requests AND author them.

    // Proxy liveness sweep (2026-07-11 join crash): the engine owns the proxy
    // bodies and can despawn one at any time; every path below (and
    // applyTargets) would then touch a freed pointer. ~1 s cadence round-trip
    // proof per proxy: SEH-read the pointer's CURRENT hand and resolve it back
    // - getting the same pointer proves the body is alive (and survives engine
    // re-containering, which merely changes the hand). Anything else means the
    // pointer is stale: unbind WITHOUT further touches and let the normal
    // census-missing / REQ machinery re-mint if the host still streams it.
    static unsigned long sweepMs = 0; // main-thread only
    if (!proxyByKey_.empty() && (now - sweepMs) >= 1000) {
        sweepMs = now;
        for (std::map<Key, Character*>::iterator it = proxyByKey_.begin();
             it != proxyByKey_.end(); ) {
            unsigned int h[5];
            Character* live = 0;
            if (engine::readHand(it->second, h))
                live = engine::resolveCharByHand(h[0], h[1], h[2], h[3], h[4]);
            if (live != it->second) {
                char b[160]; _snprintf(b, sizeof(b) - 1,
                    "[spawn] proxy DESPAWNED hand=%u,%u,%u,%u,%u (unbound; proxies=%u)",
                    it->first.t, it->first.c, it->first.cs, it->first.i,
                    it->first.s, (unsigned)proxyByKey_.size() - 1);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                spawnReq_.erase(it->first); // allow a fresh REQ/mint cycle
                lifeSet(it->first, LIFE_UNKNOWN, "proxy-despawned");
                proxyByKey_.erase(it++);
                continue;
            }
            // Baked-duplicate self-heal (Phase 1 spawn parity): the proxy's
            // BOUND key was unresolvable when we minted - if it resolves NOW
            // (to a body that isn't the proxy; proxies carry their own minted
            // hands), the shared-save original materialized under it (its
            // block finished loading, or an engine re-container restored the
            // hand). The original is authoritative and resolve-driven by the
            // stream directly; the proxy is a standing double - destroy it.
            const Key& bk = it->first;
            Character* orig = engine::resolveCharByHand(bk.i, bk.s, bk.t, bk.c, bk.cs);
            if (orig && orig != it->second) {
                // An ADOPTED body is only unbound here, never destroyed: it is one
                // of ours, and the hand resolving to something else means our guess
                // about which body answered that row was wrong, not that this body
                // should stop existing.
                bool destroyed = destroyIfMinted(gw, it->second);
                char b[200]; _snprintf(b, sizeof(b) - 1,
                    "[spawn] proxy DUPE-HEAL hand=%u,%u,%u,%u,%u (original resolved; "
                    "%s, proxies=%u)",
                    bk.t, bk.c, bk.cs, bk.i, bk.s,
                    destroyed ? "proxy destroyed" : "adopted body unbound",
                    (unsigned)proxyByKey_.size() - 1);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                spawnReq_.erase(bk); // hand resolves now - no REQ needed again
                lifeSet(bk, LIFE_RESOLVED, "dupe-heal");
                proxyByKey_.erase(it++);
                continue;
            }
            ++it;
        }
    }

    // ---- Answering side (both clients) ---------------------------------------
    {
        std::deque<InboundSpawnReq> got;
        in.drainSpawnReqs(got);
        for (std::deque<InboundSpawnReq>::iterator it = got.begin();
             it != got.end(); ++it) {
            const SpawnReqPacket& rq = it->pkt;
            if (rq.targetOwner!=ownerId) continue;
            Key k; k.t = rq.hType; k.c = rq.hContainer; k.cs = rq.hContainerSerial;
            k.i = rq.hIndex; k.s = rq.hSerial;
            const std::pair<u32,Key> replyKey(rq.ownerId,k);
            std::map<std::pair<u32,Key>, unsigned long>::iterator rt=spawnReplyMs_.find(replyKey);
            if (rt!=spawnReplyMs_.end() && now-rt->second<REPLY_THROTTLE_MS) continue;
            spawnReplyMs_[replyKey]=now;

            SpawnInfoPacket pkt;
            memset(&pkt, 0, sizeof(pkt));
            pkt.type    = (u8)PKT_SPAWN_INFO;
            pkt.ownerId = ownerId;
            pkt.requestorId=rq.ownerId;
            pkt.hType = rq.hType; pkt.hContainer = rq.hContainer;
            pkt.hContainerSerial = rq.hContainerSerial;
            pkt.hIndex = rq.hIndex; pkt.hSerial = rq.hSerial;
            std::map<Key,ActorHandoff>::const_iterator transfer=actorHandoffs_.find(k);
            const bool handoff=transfer!=actorHandoffs_.end() &&
                transfer->second.source==ownerId && transfer->second.destination==rq.ownerId;
            Character* c=0;
            if (handoff) {
                const unsigned int* h=transfer->second.localHand;
                c=engine::resolveCharByHand(h[3],h[4],h[0],h[1],h[2]);
                ObjectHand actual;
                if (c && (!engine::charHandOf(c,actual) ||
                          !actual.equals(ObjectHand::fromObjOrder(h)))) c=0;
            } else c=resolveEventChar(k);
            bool dead = false;
            float age = 0.0f;
            bool found = c && engine::describeCharacter(
                c, pkt.charSid, sizeof(pkt.charSid), pkt.facSid, sizeof(pkt.facSid),
                &pkt.x, &pkt.y, &pkt.z, &pkt.heading, &dead, &age);
            if (found && !handoff && (engine::isLocalPlayerChar(gw,c)
                ? playerActorOwner(k)!=ownerId && !(ownerId==0 && thrown_.count(k))
                : !weAuthor(gw,ownerId,pkt.x,pkt.z))) continue;
            pkt.found = found ? 1 : 0;
            pkt.age   = age; // animals scale body size by age (protocol 39)
            if (found && isHost) engine::readMerchantHome(c,pkt.shopHome,
                pkt.shopSquadSid,sizeof(pkt.shopSquadSid));
            u16 bs = c ? engine::readBodyState(c) : 0;
            bool isDead = dead || (bs & BODY_DEAD) != 0;
            bool isKo   = !isDead && bodyDownNotCrawling(bs);
            pkt.dead = isDead ? SPAWN_BODY_DEAD : (isKo ? SPAWN_BODY_KO : SPAWN_BODY_ALIVE);
            net.queueSpawnInfo(pkt);
            // Late join: hostBody_ already holds the down bits so the stream/
            // census edge detector stays silent. Pin the new replica with the
            // same reliable KO/DEATH the live edge would have sent.
            if (found && !handoff && pkt.dead != SPAWN_BODY_ALIVE) {
                EventPacket ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = (u8)PKT_EVENT;
                ev.event = isDead ? (u8)EVT_DEATH : (u8)EVT_KNOCKOUT;
                ev.ownerId = ownerId; ev.eventId = nextEventId_++;
                ev.sType = k.t; ev.sContainer = k.c; ev.sContainerSerial = k.cs;
                ev.sIndex = k.i; ev.sSerial = k.s;
                net.queueEvent(ev);
                char eb[320]; _snprintf(eb, sizeof(eb) - 1,
                    "[event] SEND id=%u ev=%u hand=%u,%u,%u,%u,%u actor=%u,%u bs %u->%u owner=%u actor5=%u,%u,%u,%u,%u",
                    ev.eventId, (unsigned)ev.event, k.t, k.c, k.cs, k.i, k.s,
                    ev.aIndex, ev.aSerial, 0u, (unsigned)bs, ev.ownerId,
                    ev.aType, ev.aContainer, ev.aContainerSerial, ev.aIndex, ev.aSerial);
                eb[sizeof(eb) - 1] = '\0'; coop::logLine(eb);
            }
            char b[224]; _snprintf(b, sizeof(b) - 1,
                "[spawn] INFO send hand=%u,%u,%u,%u,%u found=%d dead=%d age=%.2f sid='%s' fac='%s'",
                k.t, k.c, k.cs, k.i, k.s, pkt.found, pkt.dead, pkt.age,
                pkt.charSid, pkt.facSid);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
    }

    // ---- Requesting side (both clients) ---------------------------------------
    // Land replies first (a proxy bound this tick is driven this same frame).
    std::deque<InboundSpawnInfo> got;
    in.drainSpawnInfos(got);
    refreshActorSources(in);

    // Census-missing scan (2026-07-11 "NPCs spawn on top of the join player"
    // fix): the census is the join's EXISTENCE authority out to ~2000 u, but
    // proxies used to mint only off STREAMED states (host's ~200 u capture
    // bubble) - a raid walking in materialized on top of the player. Ask
    // about every fresh-census hand with no local body; the mint decision
    // happens on the reply (which carries the host's position) against
    // spawnMintRadius_. A resolvable hand is skipped (the shared save's baked
    // NPC), as is anything already proxied, denied, or recently answered
    // "too far". ~0.5 Hz: the resolve sweep is cheap but not free.
    const unsigned long FAR_RETRY_MS   = 5000;
    // Mint duplicate guard: a visible uncorrelated same-template body within
    // this range of the reply position defers the mint (far-retry cadence).
    const float MINT_DUPE_RADIUS = 20.0f;
    const unsigned long CENSUS_SCAN_MS = 2000;
    if (spawnMintRadius_ > 0.0f && !censusHands_.empty() &&
        censusRecvMs_ != 0 && (now - censusRecvMs_) <= 5000 &&
        (now - censusScanMs_) >= CENSUS_SCAN_MS) {
        censusScanMs_ = now;
        for (std::set<Key>::iterator it = censusHands_.begin();
             it != censusHands_.end(); ++it) {
            const Key& k = *it;
            if (proxyByKey_.find(k) != proxyByKey_.end()) continue;
            if (ownHands_.find(k) != ownHands_.end()) continue;
            // Phase 1b (phantom fix): a hand we PIN owned is ours - a census
            // vouch for it is our own echo or a stale tail after a control-flip
            // claim, never a mintable peer body.
            if (pinOwned_.find(k) != pinOwned_.end()) continue;
            {
                // Already recorded unresolved by applyTargets. Phase 2 mid-band
                // regression (run 113712): the mid tier now STREAMS a distant
                // runtime spawn before this scan ever sees it, and skipping
                // here left the hand stream-classed (cen=0) - proximity-gated
                // REQs, no far-mint - so raids again materialized on top of
                // the join player (mints at 237-249 u vs Phase 1's ~574 u).
                // The hand is census-vouched regardless of which path noticed
                // it first: grant the census mark + arm the far-mint dwell.
                std::map<Key, UnresolvedHand>::iterator uh = unresolvedHands_.find(k);
                if (uh != unresolvedHands_.end()) {
                    uh->second.fromCensus = true;
                    SpawnReqState& ar = spawnReq_[k];
                    if (ar.firstMissMs == 0) ar.firstMissMs = now;
                    lifeSet(k, LIFE_DISCOVERED, "census-miss");
                    continue;
                }
            }
            std::map<Key, unsigned long>::iterator rko = rekeyedOld_.find(k);
            if (rko != rekeyedOld_.end() && (now - rko->second) < REKEYED_GRACE_MS)
                continue;
            std::map<Key, SpawnReqState>::iterator sq = spawnReq_.find(k);
            if (sq != spawnReq_.end()) {
                if (sq->second.deniedMs != 0 &&
                    (now - sq->second.deniedMs) < DENIED_RETRY_MS) continue;
                if (sq->second.farMs != 0 &&
                    (now - sq->second.farMs) < FAR_RETRY_MS) continue;
            }
            if (engine::resolveCharByHand(k.i, k.s, k.t, k.c, k.cs)) {
                // Resolvable again: disarm the far-mint dwell so a LATER real
                // despawn restarts the sustained-miss clock from zero.
                std::map<Key, SpawnReqState>::iterator ar = spawnReq_.find(k);
                if (ar != spawnReq_.end()) ar->second.firstMissMs = 0;
                continue;
            }
            // Arm/continue the sustained-miss clock (Phase 1 far mint): a zone
            // reports loaded a few seconds before its baked bodies resolve, so
            // the far mint waits FAR_MINT_ARM_MS of continuous missing-ness.
            {
                SpawnReqState& ar = spawnReq_[k];
                if (ar.firstMissMs == 0) ar.firstMissMs = now;
            }
            UnresolvedHand& u = unresolvedHands_[k];
            u.fromCensus = true;
            lifeSet(k, LIFE_DISCOVERED, "census-miss");
            if (spawnLogged_.insert(k).second) {
                char b[144]; _snprintf(b, sizeof(b) - 1,
                    "[spawn] census-missing hand=%u,%u,%u,%u,%u (no local body)",
                    k.t, k.c, k.cs, k.i, k.s);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
        }
    }

    // Own-squad positions: the reply-side mint gate and the request-side
    // proximity gate both measure against them. One capture per tick, only
    // when there is work.
    const unsigned int MAX_SQUAD = 32;
    static EntityState squad[MAX_SQUAD]; // main-thread only
    unsigned int nSquad = 0;
    if (!got.empty() || !spawnInfoPend_.empty() || !unresolvedHands_.empty())
        nSquad = engine::captureSquad(gw, false, squad, MAX_SQUAD);

    const unsigned int MINT_BUDGET_PER_TICK = 1;
    // Adoption is bounded by its spatial query, not by body creation, so it gets a
    // looser budget than the mint: a town answers ~100 census rows and adopting 4
    // per tick would take most of the approach to converge. Not unlimited though -
    // the queries land in a burst exactly at zone load, where the frame budget is
    // already worst - so 8, which clears a town in a couple of seconds.
    const unsigned int ADOPT_BUDGET_PER_TICK = 8;
    unsigned int mintedThisTick = 0;
    unsigned int adoptedThisTick = 0;
    for (std::deque<InboundSpawnInfo>::iterator git = got.begin();
         git != got.end(); ++git)
        if (currentActorSource(git->source)) spawnInfoPend_.push_back(*git);
    for (std::deque<InboundSpawnInfo>::iterator it = spawnInfoPend_.begin();
         it != spawnInfoPend_.end(); ) {
        const SpawnInfoPacket& p = it->pkt;
        if (!currentActorSource(it->source)) {
            it=spawnInfoPend_.erase(it); continue;
        }
        Key k; k.t = p.hType; k.c = p.hContainer; k.cs = p.hContainerSerial;
        k.i = p.hIndex; k.s = p.hSerial;
        std::map<Key,SpawnReqState>::iterator request=spawnReq_.find(k);
        if (p.requestorId!=ownerId || request==spawnReq_.end() ||
            request->second.targetOwner!=p.ownerId) {
            it=spawnInfoPend_.erase(it); continue;
        }
        SpawnReqState& rq=request->second;
        if (!p.found) {
            rq.deniedMs = now;
            char b[128]; _snprintf(b, sizeof(b) - 1,
                "[spawn] INFO negative hand=%u,%u,%u,%u,%u (host can't resolve)",
                k.t, k.c, k.cs, k.i, k.s);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            it = spawnInfoPend_.erase(it);
            continue;
        }
        std::map<Key,Character*>::iterator bound = proxyByKey_.find(k);
        if (bound != proxyByKey_.end()) {
            if (!isHost && p.ownerId == 0 && p.shopHome[3] &&
                pinOwned_.find(k)==pinOwned_.end() &&
                !engine::bindMerchantHome(gw,bound->second,p.shopHome,p.shopSquadSid)) {
                ++it; continue; // keep the description until its shop streams in
            }
            applySpawnDeadFlag(k, p.dead);
            it = spawnInfoPend_.erase(it);
            continue;
        }
        // Phase 1b (phantom fix): a hand we PIN owned must never be minted - it
        // is ours (a control-flip claim), and a reply for it is a stale tail.
        if (pinOwned_.find(k) != pinOwned_.end()) {
            it = spawnInfoPend_.erase(it);
            continue;
        }
        // A hand re-keyed away (recruit/squad move) between our REQ and this
        // reply is DEAD - minting it would resurrect the duplicate the re-key
        // just cleaned up (protocol 35 run 192211).
        std::map<Key, unsigned long>::iterator rko = rekeyedOld_.find(k);
        if (rko != rekeyedOld_.end() && (now - rko->second) < REKEYED_GRACE_MS) {
            it = spawnInfoPend_.erase(it);
            continue;
        }
        float px=p.x, py=p.y, pz=p.z, heading=p.heading;
        SourceCapture placement=it->source;
        std::map<Key,Driven>::const_iterator drive=targets_.find(k);
        if (drive!=targets_.end() &&
            drive->second.interp.source().sameSource(placement) &&
            drive->second.interp.source().sequence>placement.sequence) {
            EntityState newest;
            if (drive->second.interp.latest(cfg_,&newest,0,0,0)) {
                px=newest.x; py=newest.y; pz=newest.z; heading=newest.heading;
                placement=drive->second.interp.source();
            }
        }
        std::map<Key,CensusPos>::const_iterator cp=censusPos_.find(k);
        if (cp!=censusPos_.end() && cp->second.source.sameSource(placement) &&
            cp->second.source.sequence>placement.sequence &&
            currentActorSource(cp->second.source) &&
            npcCensusLedger_.fresh(cp->second.source.ownerId,now) &&
            (!cellAuth_ || authorityFor(gw,cp->second.x,cp->second.z)==p.ownerId)) {
            px=cp->second.x; py=cp->second.y; pz=cp->second.z;
            placement=cp->second.source;
            // Census has no heading, task or body state. Keep the description's
            // or newer real entity's heading; never manufacture a full sample.
        }
        if (!actorPositionSource(gw,k,placement,px,pz)) {
            rq.farMs=now; rq.sends=0;
            it=spawnInfoPend_.erase(it); continue; // request a current placement
        }
        // Mint gate (census-mint fix + Phase 1 spawn parity): the reply
        // position is the host's authority. Inside spawnMintRadius_ of our
        // own squad, always mint (a baked NPC this close sits in a loaded
        // block and would have resolved locally, so an unresolvable hand
        // here is a genuine host runtime spawn). BEYOND the radius, a
        // census-sourced hand may FAR-MINT when its position sits in a
        // locally LOADED zone - the same "baked would have resolved" logic,
        // generalized from a fixed radius to the true zone-loaded query -
        // so host spawns appear on the join at the same distance they
        // appeared on the host (the "NPCs spawn on top of the join player"
        // report). Anything else: soft-defer (the NPC may be walking toward
        // us - retry on the FAR_RETRY_MS cadence, and reset the send cap so
        // a long approach can't exhaust it).
        float mintDist = -1.0f;
        for (unsigned int i = 0; i < nSquad; ++i) {
            float d = dist3(px,py,pz,squad[i].x,squad[i].y,squad[i].z);
            if (mintDist < 0.0f || d < mintDist) mintDist = d;
        }
        // ADOPTION (2026-08-06, zone-load population parity). Deferring a mint was
        // only ever half an answer, and the two halves of the system spent a town
        // undoing each other: the dupe guard below defers because a twin stands
        // there, the authority pass then SUPPRESSES that twin because its local
        // hand is not in the host's census, and a suppressed body is excluded from
        // the guard's own candidate list - so the retry 5 s later sees no twin and
        // mints after all. Walking into Bad Teeth measured the end state of that
        // loop: 133 mints against 125 suppressions, the join counting 231 bodies
        // where the host standing 9 u away counted 111. Two towns on one spot, with
        // the join's own one hidden underneath.
        //
        // So BIND the twin instead of deferring to it. The census row and the local
        // body are the same townsperson: both engines generated this population
        // from the same spawn points when the zone streamed in, and only the engine
        // hands differ. Binding into proxyByKey_ hands the body to the host's
        // stream and inherits the entire existing proxy path - drive, park, freeze,
        // liveness sweep - and because bound proxies are exempt from suppression it
        // closes the loop at both ends at once: no duplicate stands up, and no own
        // body gets hidden. rekeyPeerBody does exactly this bind for a recruit; the
        // only new thing here is choosing WHICH body from evidence (template,
        // faction, proximity) instead of being told by a reliable edge.
        //
        // Adoption cannot be as certain as a re-key, and its failure mode is a
        // crowd of one template pairing crosswise - the join's "Bob" driven by the
        // host's "Alice". They share a template and faction and stand metres apart,
        // so it is invisible in the world; the cost is per-body state (a name, a
        // wound, an inventory) landing on the wrong twin. Against a doubled town
        // that is worth it, and nearest-first pairing keeps it rare.
        // KENSHICOOP_ADOPT_RADIUS=0 restores defer-only.
        //
        // PLACED ABOVE the far / near-unloaded / budget gates deliberately: every
        // one of those exists to protect the act of CREATING a body (mint into an
        // unloaded block, a hitch from many creates in one tick), and adoption
        // creates nothing. It gets its own, looser budget for the one cost it does
        // have, the spatial query.
        if (rq.fromCensus && !rq.forceReq && adoptRadius_ > 0.0f &&
            adoptedThisTick < ADOPT_BUDGET_PER_TICK) {
            static Character* aExcl[NPC_CENSUS_MAX]; // main-thread only
            unsigned int ane = 0;
            for (std::map<Key, Character*>::iterator pi = proxyByKey_.begin();
                 pi != proxyByKey_.end() && ane < NPC_CENSUS_MAX; ++pi)
                aExcl[ane++] = pi->second;
            // Bodies the peer's stream is already driving are spoken for: they
            // resolved by hand, so they are correlated by something far stronger
            // than proximity, and binding one to a DIFFERENT row would hijack a
            // correct correlation to serve a guess.
            for (std::set<Character*>::iterator di = drivenChars_.begin();
                 di != drivenChars_.end() && ane < NPC_CENSUS_MAX; ++di)
                aExcl[ane++] = *di;
            // Note the asymmetry with the dupe guard below, which also excludes
            // suppressed bodies: a hidden twin is the BEST candidate adoption has,
            // because it is hidden precisely for the reason we are here - the
            // host's census does not name its hand. Excluding them is what let the
            // old loop escape into a mint, so adoption restores and binds them.
            // Search WIDER than we are willing to bind, so that a row we decline
            // still tells us how far its twin was. Without that the logs can only
            // report successes inside whatever radius is configured, which is the
            // measurement that made the first two radius choices wrong: one read a
            // 348 u median off unmatched hidden bodies, the other read a 16 u median
            // off the successes of a 600 u radius. The declines are the evidence.
            const float ADOPT_PROBE_RADIUS = 1200.0f;
            float probeR = adoptRadius_ > ADOPT_PROBE_RADIUS
                               ? adoptRadius_ : ADOPT_PROBE_RADIUS;
            float adoptD = -1.0f;
            Character* twin = engine::adoptCandidateNear(gw, p.charSid, p.facSid,
                                                         px, py, pz, probeR,
                                                         aExcl, ane, &adoptD);
            if (twin && adoptD > adoptRadius_) {
                // A twin exists but is further out than we trust. Say so, with the
                // distance, and fall through to the mint.
                char b[208]; _snprintf(b, sizeof(b) - 1,
                    "[spawn] adopt MISS hand=%u,%u,%u,%u,%u sid='%s' d=%.0f "
                    "radius=%.0f probe=%.0f (nearest twin out of reach)",
                    k.t, k.c, k.cs, k.i, k.s, p.charSid, adoptD, adoptRadius_,
                    probeR);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                twin = 0;
            } else if (!twin) {
                char b[192]; _snprintf(b, sizeof(b) - 1,
                    "[spawn] adopt MISS hand=%u,%u,%u,%u,%u sid='%s' d=-1 "
                    "radius=%.0f probe=%.0f (no same-template body in reach)",
                    k.t, k.c, k.cs, k.i, k.s, p.charSid, adoptRadius_, probeR);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
            // Last identity check, which only the replicator can make: if the
            // host's census NAMES this candidate's own local hand, the body is
            // already correlated to some row of its own and must not be re-bound to
            // this one. Rare in a freshly generated town (nothing resolves there, so
            // nothing is named), decisive in a town that is part baked and part
            // generated. Declining is enough - a body that is census-named is not
            // the one this row is missing.
            if (twin) {
                unsigned int th[5];
                if (engine::readHand(twin, th)) {
                    Key tk; tk.t = th[0]; tk.c = th[1]; tk.cs = th[2];
                    tk.i = th[3]; tk.s = th[4];
                    if (censusHands_.find(tk) != censusHands_.end()) twin = 0;
                }
            }
            if (twin) {
                // suppressed_ is keyed by the body's LOCAL hand - the very hand we
                // could not correlate - so the entry has to be found by pointer.
                bool wasHidden = false;
                for (std::map<Key, Character*>::iterator si = suppressed_.begin();
                     si != suppressed_.end(); ++si) {
                    if (si->second != twin) continue;
                    engine::restoreNpc(gw, twin);
                    suppressed_.erase(si);
                    wasHidden = true;
                    break;
                }
                // Hand the body over on the same terms spawnProxyNpc creates one:
                // land it on the host's transform, then quiet its local AI. Both
                // matter more here than at a mint, because an adopted body arrives
                // with a life already in progress - it is mid-errand on a town
                // schedule, up to adoptRadius_ away from where the host has it. Skip
                // the park and the first driven frame slides it across the square;
                // skip the AI detach and the townsperson keeps re-deciding to walk
                // back to its stool, fighting the stream for as long as it is bound.
                if (!engine::park(twin,px,py,pz,heading)) { ++it; continue; }
                // Detaching a town merchant re-containers them into a new platoon
                // and invalidates their pre-detach handle, breaking item->properOwner
                // on every bar/shop display item in the region. AI-suspend handles them.
                if (!p.shopHome[3] && !engine::isTraderCharacter(twin))
                    engine::detachFromTownAI(gw,twin);
                engine::clearGoals(twin);
                proxyByKey_[k] = twin;
                canonicalOf_[twin] = k;
                commitActorPosition(k,placement);
                ++adoptedThisTick;
                ++censusAdopts_;
                lifeSet(k, LIFE_RESOLVED, "adopt");
                applySpawnDeadFlag(k, p.dead);
                if (!isHost && p.ownerId == 0 && p.shopHome[3] &&
                    !engine::bindMerchantHome(gw,twin,p.shopHome,p.shopSquadSid)) {
                    ++it; continue;
                }
                char b[240]; _snprintf(b, sizeof(b) - 1,
                    "[spawn] proxy ADOPT hand=%u,%u,%u,%u,%u sid='%s' fac='%s' "
                    "d=%.0f radius=%.0f hidden=%d dead=%d mintDist=%.0f "
                    "(proxies=%u adopts=%lu)",
                    k.t, k.c, k.cs, k.i, k.s, p.charSid, p.facSid,
                    adoptD, adoptRadius_, wasHidden ? 1 : 0, p.dead ? 1 : 0,
                    mintDist, (unsigned)proxyByKey_.size(), censusAdopts_);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                it = spawnInfoPend_.erase(it);
                continue;
            }
        }
        if (spawnMintRadius_ > 0.0f &&
            (mintDist < 0.0f || mintDist > spawnMintRadius_)) {
            // Sustained-miss dwell: the zone-loaded signal precedes baked-body
            // materialization by a few seconds (run 20260712_092921 healed
            // 8/12 far mints), so a far mint additionally requires the hand
            // to have been continuously unresolvable for FAR_MINT_ARM_MS.
            const unsigned long FAR_MINT_ARM_MS = 10000;
            bool farOk = rq.fromCensus && mintDist >= 0.0f &&
                         rq.firstMissMs != 0 &&
                         (now - rq.firstMissMs) >= FAR_MINT_ARM_MS &&
                         (censusRadius_ <= 0.0f || mintDist <= censusRadius_ * 1.25f) &&
                         engine::isZoneLoadedAt(gw,px,py,pz);
            if (!farOk) {
                rq.farMs = now;
                rq.sends = 0;
                char b[176]; _snprintf(b, sizeof(b) - 1,
                    "[spawn] INFO deferred (far) hand=%u,%u,%u,%u,%u dist=%.0f mint=%.0f cen=%d",
                    k.t, k.c, k.cs, k.i, k.s, mintDist, spawnMintRadius_,
                    rq.fromCensus ? 1 : 0);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                it = spawnInfoPend_.erase(it);
                continue;
            }
        } else if (mintDist >= 0.0f && !engine::isZoneLoadedAt(gw,px,py,pz)) {
            // Phase 2 crash hardening (near-mint zone guard): a NEAR mint normally
            // lands in a loaded block (a body this close would have baked-resolved),
            // but during approach/zone churn the destination block can be mid-load
            // or not yet streamed - creating a body there is the mint-into-unloaded-
            // zone crash vector. Defer (re-judge on the far cadence) until the block
            // is fully loaded. The far branch already requires isZoneLoadedAt; this
            // extends the same proof to near mints. Near-the-player zones are loaded
            // in normal play, so this rarely fires; spawn_sync is the regression gate.
            rq.farMs = now;
            rq.sends = 0;
            char b[176]; _snprintf(b, sizeof(b) - 1,
                "[spawn] INFO deferred (near-unloaded) hand=%u,%u,%u,%u,%u dist=%.0f",
                k.t, k.c, k.cs, k.i, k.s, mintDist);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            it = spawnInfoPend_.erase(it);
            continue;
        }
        // Sustained-miss dwell for a NEAR mint, the twin of FAR_MINT_ARM_MS above.
        // The far branch already documents the phenomenon - "the zone-loaded signal
        // precedes baked-body materialization by a few seconds" - but only the far
        // path waited it out. A near row minted on FIRST sight, and right after a
        // load that is far too early: the join's town population streams in over
        // ~13 s, while the first census pass runs 250 ms after the load finishes.
        //
        // Session 01:32:40.851 load done -> 01:32:41.101 first pass: 4 adoptions, 20
        // misses, every one "no same-template body in reach" - because the townsfolk
        // did not exist yet. Those 20 mints are permanent, so when the real
        // townspeople did arrive they were surplus and got hidden (hid=14 supp=14).
        // The join's town then consists largely of freshly minted template copies,
        // and a minted body is born EMPTY: no shop stock, no cash. That is the
        // trader with an empty counter and k.0 while the host's has k.8527, and it
        // is the same root as the NPC populations differing at all.
        //
        // Cost, stated plainly: a genuinely new nearby NPC that this client really
        // does lack now appears up to MINT_ARM_MS late instead of at once. Adoption
        // keeps running throughout, so the usual outcome is not a late mint but no
        // mint - the local twin materializes and gets adopted, which is the correct
        // body with its inventory, money and history intact.
        //
        // Census rows only: an explicit REQ (forceReq) is the peer telling us about
        // a body it has already decided we need, and a runtime spawn has no baked
        // twin to wait for.
        {
            const unsigned long MINT_ARM_MS = 10000;
            if (rq.fromCensus && !rq.forceReq &&
                (rq.firstMissMs == 0 || (now - rq.firstMissMs) < MINT_ARM_MS)) {
                if (rq.firstMissMs == 0) rq.firstMissMs = now;
                rq.farMs = now;
                rq.sends = 0;
                // One line a second, like the budget defer below: a whole town
                // held at once would otherwise write a line per body per pass.
                static unsigned long settleLogMs = 0; // main-thread only
                if (now - settleLogMs >= 1000) {
                    settleLogMs = now;
                    char b[200]; _snprintf(b, sizeof(b) - 1,
                        "[spawn] INFO deferred (settling) hand=%u,%u,%u,%u,%u sid='%s' "
                        "heldMs=%lu arm=%lu (local twin may still be streaming in)",
                        k.t, k.c, k.cs, k.i, k.s, p.charSid,
                        (unsigned long)(now - rq.firstMissMs), MINT_ARM_MS);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                }
                it = spawnInfoPend_.erase(it);
                continue;
            }
        }
        // Per-tick mint budget: a raid arriving all at once answers a burst
        // of REQs with a burst of INFOs - creating many bodies in one engine
        // tick is a visible hitch (1 then a clump of 3-4). Overflow stays in
        // spawnInfoPend_ and mints on later ticks, one body per frame.
        if (mintedThisTick >= MINT_BUDGET_PER_TICK) {
            // Keep this INFO (and the rest of the queue) for the next tick so
            // a raid appears one body per frame instead of 1 then a clump of 4.
            static unsigned long budgetLogMs = 0; // main-thread only
            if (now - budgetLogMs >= 1000) {
                budgetLogMs = now;
                char bd[176]; _snprintf(bd, sizeof(bd) - 1,
                    "[spawn] INFO deferred (budget) hand=%u,%u,%u,%u,%u minted=%u/%u",
                    k.t, k.c, k.cs, k.i, k.s, (unsigned)mintedThisTick,
                    (unsigned)MINT_BUDGET_PER_TICK);
                bd[sizeof(bd) - 1] = '\0'; coop::logLine(bd);
            }
            break;
        }
        // Mint duplicate guard (2026-07-11): a VISIBLE body of the same
        // template already near the reply position means the census-missing
        // hand is probably THAT body under a hand we cannot correlate (engine
        // re-container, baked block just loaded) - minting would stand a
        // double on top of it. Bound proxies (they answer to their own stream
        // keys - pack members mint meters apart) and suppressed culls (hidden;
        // often the very copy whose old hand got culled) are excluded, so a
        // legit mint only defers while a visible uncorrelated twin stands
        // there; the far-retry cadence re-judges in 5 s.
        //
        // CENSUS-ONLY scope (2026-07-16 spawn_sync fix): the guard is for an
        // UNCORRELATED census hand (its exact identity is unknown, so a nearby
        // same-template body is likely it). A direct STREAM REQ (rq.fromCensus
        // == false) is fully correlated - the host explicitly streamed THIS hand
        // at THIS position - so it must mint even where same-template world NPCs
        // stand nearby. Applying the guard to stream REQs regressed spawn_sync:
        // near spawns into a POPULATED area (common modded template, twins within
        // 20u) deferred forever (near 0/4), while far spawns into empty terrain
        // bound fine (far 4/4). Restores pre-guard stream-REQ minting; the census
        // path keeps the dupe protection it was built for.
        // ADOPTION ran earlier in this loop and has already had its chance at this
        // row: if a twin were bindable we would not have reached the mint. What is
        // left for this guard is the case adoption will not touch - a same-template
        // body under a hand we cannot correlate and have no confidence to BIND
        // (faction mismatch, or adoption switched off) - so it stays a defer.
        if (rq.fromCensus && !rq.forceReq) {
            static Character* excl[NPC_CENSUS_MAX]; // main-thread only
            unsigned int ne = 0;
            for (std::map<Key, Character*>::iterator pi = proxyByKey_.begin();
                 pi != proxyByKey_.end() && ne < NPC_CENSUS_MAX; ++pi)
                excl[ne++] = pi->second;
            for (std::map<Key, Character*>::iterator si = suppressed_.begin();
                 si != suppressed_.end() && ne < NPC_CENSUS_MAX; ++si)
                excl[ne++] = si->second;
            Character* twin = engine::sameTemplateNear(gw, p.charSid,
                                                       px, py, pz,
                                                       MINT_DUPE_RADIUS,
                                                       excl, ne);
            if (twin) {
                rq.farMs = now;
                rq.sends = 0;
                char b[200]; _snprintf(b, sizeof(b) - 1,
                    "[spawn] INFO deferred (dupe) hand=%u,%u,%u,%u,%u sid='%s' "
                    "twin within %.0fu cen=%d force=%d",
                    k.t, k.c, k.cs, k.i, k.s, p.charSid, MINT_DUPE_RADIUS,
                    rq.fromCensus ? 1 : 0, rq.forceReq ? 1 : 0);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                it = spawnInfoPend_.erase(it);
                continue;
            }
        }
        Character* proxy = engine::spawnProxyNpc(gw, p.charSid, p.facSid,
                                                 px, py, pz, heading, p.age);
        if (!proxy) {
            // Local mint failed (template/faction absent here - modded host?).
            // Back off hard; retrying in seconds cannot succeed.
            rq.deniedMs = now;
            char b[160]; _snprintf(b, sizeof(b) - 1,
                "[spawn] proxy FAILED hand=%u,%u,%u,%u,%u sid='%s'",
                k.t, k.c, k.cs, k.i, k.s, p.charSid);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            it = spawnInfoPend_.erase(it);
            continue;
        }
        // Phase 2 crash hardening (post-mint liveness): prove the just-minted
        // body is live and engine-registered by round-tripping its OWN hand
        // BEFORE we bind it into proxyByKey_ and start driving it. A create that
        // returns a pointer the engine cannot resolve back is a body we would
        // drive into a UAF. On failure, destroy it and treat as a failed mint.
        // Mirrors the ~1 Hz syncSpawns sweep, closing the gap at mint time.
        {
            unsigned int ph[5];
            Character* back = 0;
            if (engine::readHand(proxy, ph))
                back = engine::resolveCharByHand(ph[0], ph[1], ph[2], ph[3], ph[4]);
            if (back != proxy) {
                engine::despawnProxyNpc(gw, proxy);
                rq.deniedMs = now;
                char b[176]; _snprintf(b, sizeof(b) - 1,
                    "[spawn] proxy FAILED hand=%u,%u,%u,%u,%u sid='%s' (post-mint liveness)",
                    k.t, k.c, k.cs, k.i, k.s, p.charSid);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                it = spawnInfoPend_.erase(it);
                continue;
            }
        }
        proxyByKey_[k] = proxy;
        mintedBodies_.insert(proxy);
        commitActorPosition(k,placement);
        ++mintedThisTick;
        lifeSet(k, LIFE_RESOLVED, "mint");
        // Dead/KO on arrival: latch now so the proxy spawns into ragdoll
        // instead of standing up for a frame. Latched entries never age out.
        applySpawnDeadFlag(k, p.dead);
        if (!isHost && p.ownerId == 0 && p.shopHome[3] &&
            !engine::bindMerchantHome(gw,proxy,p.shopHome,p.shopSquadSid)) {
            ++it; continue;
        }
        // mintDist (Phase 1 telemetry): how far from our squad the proxy
        // appeared - the spawn-parity oracle gates its distribution.
        char b[224]; _snprintf(b, sizeof(b) - 1,
            "[spawn] proxy BOUND hand=%u,%u,%u,%u,%u sid='%s' fac='%s' dead=%d "
            "age=%.2f pos=%.1f,%.1f,%.1f mintDist=%.0f cen=%d (proxies=%u)",
            k.t, k.c, k.cs, k.i, k.s, p.charSid, p.facSid, p.dead ? 1 : 0,
            p.age, px, py, pz, mintDist, rq.fromCensus ? 1 : 0,
            (unsigned)proxyByKey_.size());
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        // Phase 1b: a recruit/move whose ok=0 rekey enrolled a force-REQ (the
        // interest-split recruit) now has its proxy body - make it a real squad
        // member on this client too (same as the ok=1 path) and retire the
        // force-REQ. Only force-REQ hands become members: an ordinary world-NPC
        // census mint must NOT be dropped into the player squad.
        std::map<Key, bool>::iterator handoff = forceReqHands_.find(k);
        if (handoff != forceReqHands_.end()) {
            bool ownIt = handoff->second;
            insertPeerMember(gw, proxy, k, "recruit", ownIt);
            forceReqHands_.erase(handoff);
        }
        it = spawnInfoPend_.erase(it);
    }

    // Force-REQ injection (protocol 23 interest-split recruit fix): a recruit/
    // move whose rekey landed ok=0 has no local body and would be proximity-
    // gated out of the REQ path when it sits far from OUR squad. Re-seed those
    // hands into unresolvedHands_ as fromCensus (position-less, proximity-
    // bypassed) every pass until they bind a proxy or resolve locally, so the
    // recruited body appears regardless of distance.
    if (!forceReqHands_.empty()) {
        for (std::map<Key, bool>::iterator it = forceReqHands_.begin();
             it != forceReqHands_.end(); ) {
            const Key& k = it->first;
            std::map<Key, Character*>::iterator bound = proxyByKey_.find(k);
            Character* local = bound != proxyByKey_.end() ? bound->second
                : engine::resolveCharByHand(k.i, k.s, k.t, k.c, k.cs);
            if (local) {
                bool ownIt = it->second;
                if (!ownIt) { proxyByKey_[k] = local; canonicalOf_[local] = k; }
                insertPeerMember(gw, local, k, "squad", ownIt);
                forceReqHands_.erase(it++);
                continue;
            }
            UnresolvedHand& uh = unresolvedHands_[k];
            uh.fromCensus = true; // bypass send-side proximity
            uh.forceReq   = true; // correlated by the reliable edge: skip dupe guard
            ++it;
        }
    }

    // Author requests for the hands applyTargets recorded unresolved last
    // tick (proximity-gated to our own squad members) plus this tick's
    // census-missing hands (no position - the reply-side mint gate judges).
    if (!unresolvedHands_.empty()) {
        for (std::map<Key, UnresolvedHand>::iterator it = unresolvedHands_.begin();
             it != unresolvedHands_.end(); ++it) {
            const Key& k = it->first;
            if (proxyByKey_.find(k) != proxyByKey_.end()) continue;
            // Phase 1b (phantom fix): never REQ a hand we PIN owned - a
            // control-flip claimed it, so asking the peer about it would only
            // re-open the phantom-mint window it exists to close.
            if (pinOwned_.find(k) != pinOwned_.end()) continue;
            // Never ask about a hand a re-key just retired (protocol 35): a
            // stale batch of the OLD key may still be in flight, and a REQ
            // for it would mint the duplicate the re-key exists to prevent.
            std::map<Key, unsigned long>::iterator rko = rekeyedOld_.find(k);
            if (rko != rekeyedOld_.end() && (now - rko->second) < REKEYED_GRACE_MS)
                continue;
            SpawnReqState& rq = spawnReq_[k];
            u32 target=playerActorOwner(k);
            std::map<Key,Driven>::const_iterator actor=targets_.find(k);
            if (target==OWNER_ID_ALL) {
                if (actor!=targets_.end() && peerStreamFresh(k,now))
                    target=actor->second.streamOwner;
                else if (it->second.fromCensus && censusHands_.count(k)) {
                    std::map<Key,CensusPos>::const_iterator cp = censusPos_.find(k);
                    if (cp != censusPos_.end()) {
                        const u32 author = authorityFor(gw,cp->second.x,cp->second.z);
                        if (npcCensusLedger_.fresh(author,now)) target=author;
                    }
                }
            } else if (thrown_.count(k) && actor!=targets_.end() &&
                       actor->second.streamOwner==0 && peerStreamFresh(k,now)) target=0;
            std::map<Key,ActorHandoff>::const_iterator handoff=actorHandoffs_.find(k);
            if (handoff!=actorHandoffs_.end() && handoff->second.destination==ownerId &&
                handoff->second.source!=ownerId && forceReqHands_.count(k))
                target=handoff->second.source;
            if (target>=MAX_PLAYERS || target==ownerId) continue;
            if (rq.targetOwner!=target) {
                rq.targetOwner=target; rq.lastSendMs=0; rq.sends=0; rq.deniedMs=0; rq.farMs=0;
            }
            // Census-sourced hands stay census-marked across retries (the
            // far-mint privilege follows the EXISTENCE authority, not the
            // path a later stream sample happened to arrive by).
            if (it->second.fromCensus) rq.fromCensus = true;
            if (it->second.forceReq)   rq.forceReq   = true;
            if (rq.deniedMs != 0) {
                if ((now - rq.deniedMs) < DENIED_RETRY_MS) continue;
                rq.deniedMs = 0; rq.sends = 0; // cooldown over: ask again
            }
            // Recent "too far" reply: the hand exists host-side but outside
            // the mint radius - re-ask on the FAR_RETRY_MS cadence only.
            if (rq.farMs != 0 && (now - rq.farMs) < FAR_RETRY_MS) continue;
            if (rq.sends >= REQ_MAX_SENDS) continue;
            if (rq.lastSendMs != 0 && (now - rq.lastSendMs) < REQ_DEBOUNCE_MS) continue;
            // Streamed unresolved hands keep the legacy send-side proximity
            // gate. Census-missing hands have NO position (the census is a
            // bare hand list) - for them the reply-side mint gate is the
            // duplicate guard.
            if (!it->second.fromCensus) {
                bool nearSquad = false;
                for (unsigned int i = 0; i < nSquad && !nearSquad; ++i) {
                    nearSquad = dist3(it->second.x, it->second.y, it->second.z,
                                      squad[i].x, squad[i].y, squad[i].z) <= SPAWN_REQ_RADIUS;
                }
                if (!nearSquad) continue;
            }
            SpawnReqPacket pkt;
            memset(&pkt, 0, sizeof(pkt));
            pkt.type    = (u8)PKT_SPAWN_REQ;
            pkt.ownerId = ownerId;
            pkt.targetOwner=rq.targetOwner;
            pkt.hType = k.t; pkt.hContainer = k.c; pkt.hContainerSerial = k.cs;
            pkt.hIndex = k.i; pkt.hSerial = k.s;
            net.queueSpawnReq(pkt);
            rq.lastSendMs = now;
            ++rq.sends;
            char b[144]; _snprintf(b, sizeof(b) - 1,
                "[spawn] REQ hand=%u,%u,%u,%u,%u send=%u",
                k.t, k.c, k.cs, k.i, k.s, rq.sends);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
    }
    unresolvedHands_.clear();

    // Proxy telemetry (~2 Hz while proxies live): the STREAMED key plus the
    // proxy body's ACTUAL local position, in the SCENARIO series shape (hand
    // order i,s,t,c,cs like MEMBER/RECV lines) so the spawn_sync oracle can
    // time-pair it with the host's MEMBER series per hand.
    // Harness-only: this is the spawn_sync oracle's input, not something a
    // player session has any use for. At 2 Hz per live proxy it was 20965 of
    // the 34434 lines in the 12:28-12:34 join log - 61% of a 3.8 MB file, seven
    // times the host's - which is how a log stops being something anyone sends.
#ifdef KENSHICOOP_HARNESS
    if (!proxyByKey_.empty() && (now - spawnPosLogMs_) >= 500) {
        spawnPosLogMs_ = now;
        for (std::map<Key, Character*>::iterator it = proxyByKey_.begin();
             it != proxyByKey_.end(); ++it) {
            float x = 0, y = 0, z = 0;
            if (!engine::readPos(it->second, &x, &y, &z)) continue;
            char b[176]; _snprintf(b, sizeof(b) - 1,
                "SCENARIO PROXY hand=%u,%u,%u,%u,%u pos=%.2f,%.2f,%.2f",
                it->first.i, it->first.s, it->first.t, it->first.c, it->first.cs,
                x, y, z);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
    }
#endif // KENSHICOOP_HARNESS
}

bool Replicator::pickMintedProxyNear(GameWorld* gw, const unsigned int refHand[5],
                                     unsigned int outLocal[5],
                                     unsigned int outCanon[5],
                                     float* outDist) const {
    if (!gw || !refHand || !outLocal || proxyByKey_.empty()) return false;
    Character* ref = engine::resolveCharByHand(refHand[3], refHand[4], refHand[0],
                                               refHand[1], refHand[2]);
    float rx = 0, ry = 0, rz = 0;
    if (!ref || !engine::readPos(ref, &rx, &ry, &rz)) return false;
    const Key* bestKey = 0;
    Character* bestChar = 0;
    float bestD2 = 0.0f;
    for (std::map<Key, Character*>::const_iterator it = proxyByKey_.begin();
         it != proxyByKey_.end(); ++it) {
        float x = 0, y = 0, z = 0;
        if (!it->second || !engine::readPos(it->second, &x, &y, &z)) continue;
        float dx = x - rx, dz = z - rz;
        float d2 = dx * dx + dz * dz;
        if (!bestKey || d2 < bestD2) {
            bestKey = &it->first; bestChar = it->second; bestD2 = d2;
        }
    }
    if (!bestKey) return false;
    // The LOCAL hand is the one that can be acted on here. A proxy's map key is
    // the PEER's hand, which by definition does not resolve in this client's
    // object table - resolving the key is what silently sank the first cut of
    // assault_mint's victim pick (run 20260805_230032: three proxies bound, not
    // one attack ordered).
    if (!engine::readObjectHand(reinterpret_cast<RootObject*>(bestChar), outLocal))
        return false;
    if (outCanon) {
        outCanon[0] = bestKey->t; outCanon[1] = bestKey->c; outCanon[2] = bestKey->cs;
        outCanon[3] = bestKey->i; outCanon[4] = bestKey->s;
    }
    if (outDist) *outDist = (float)sqrt((double)bestD2);
    return true;
}

bool Replicator::resolveFurnitureEventHand(const EventPacket& ev,unsigned int out[5]) const {
    const Key key=actorKeyOf(ev);
    if ((int)ev.arg==3) {
        Character* owner=resolveEventChar(key);
        return owner && engine::readObjectHand(reinterpret_cast<RootObject*>(owner),out);
    }
    // Furniture events name the author's native fixture, never an inventory
    // key or a receiver-native hand (including on HOST).
    return localHandForPoseFixtureKey(key,ev.ownerId,out,false)==1;
}

// 0 waits for an unloaded identity; 1 converged; -1 rejects the lifecycle.
int Replicator::applyFurnitureEvent(const EventPacket& ev) {
    Key key; key.t=ev.sType; key.c=ev.sContainer; key.cs=ev.sContainerSerial;
    key.i=ev.sIndex; key.s=ev.sSerial;
    Character* occupant=resolveEventChar(key);
    unsigned int fixture[5];
    if (!occupant || !resolveFurnitureEventHand(ev,fixture)) return 0;
    engine::FurnitureRead native;
    const bool already=engine::readFurniture(occupant,&native) && native.valid &&
        native.kind==(int)ev.arg && !memcmp(native.furn,fixture,sizeof(fixture));
    std::map<Key,CarryPlacement>::iterator placement=carryPlacements_.find(key);
    const bool carriedPlacement=placement!=carryPlacements_.end() &&
        !placement->second.local && placement->second.released &&
        placement->second.owner==ev.ownerId;
    unsigned int local[5];
    const bool owned=(engine::readObjectHand(reinterpret_cast<RootObject*>(occupant),local) &&
        ownHands_.count(keyForInvLocalHand(local))) || pinOwned_.count(key) ||
        (localId_<MAX_PLAYERS && playerActorOwner(key)==localId_);
    if (owned) {
        std::map<Key,unsigned long>::const_iterator exited=ownFurnExit_.find(key);
        const bool veto=exited!=ownFurnExit_.end() && nowMs()-exited->second<10000;
        // ENTER may resolve before its matching accepted DROP. Keep it pending
        // without granting a placement until that carry lifecycle is released.
        if (!veto && placement!=carryPlacements_.end() &&
            !placement->second.local && placement->second.owner==ev.ownerId &&
            !placement->second.released) return 0;
        if (veto || (!carriedPlacement && !coop::bodyIsDown(engine::readBodyState(occupant))))
            return already ? 1 : -1;
    }
    std::map<Key,u32>::const_iterator issued=furnitureEnterApplied_.find(key);
    const bool attempted=issued!=furnitureEnterApplied_.end() && issued->second==ev.eventId;
    if (!already && !attempted) {
        if (!engine::applyFurniture(0,occupant,fixture,(int)ev.arg,true,owned)) return 0;
        furnitureEnterApplied_[key]=ev.eventId;
    }
    // After an accepted native command, retries only observe occupancy; never
    // reissue sleep while awaiting its exact native attach.
    engine::FurnitureRead attached;
    if (!engine::readFurniture(occupant,&attached) || !attached.valid ||
        attached.kind!=(int)ev.arg ||
        memcmp(attached.furn,fixture,sizeof(fixture))) return 0;
    if (owned && carriedPlacement) {
        // One owner acknowledgment even for conscious poses, whose usual ENTER
        // edge is suppressed. Remember this occupancy so waking emits EXIT.
        HostBody& body=hostBody_[key];
        body.furnKind=(int)ev.arg; memcpy(body.furn,fixture,sizeof(fixture));
        PendFurnEnter acknowledgment; acknowledgment.occ=key;
        acknowledgment.kind=(int)ev.arg; memcpy(acknowledgment.furn,fixture,sizeof(fixture));
        furnPeerPend_.push_back(acknowledgment);
        carryPlacements_.erase(placement);
    } else if (placement!=carryPlacements_.end() && placement->second.local &&
               placement->second.pending && playerActorOwner(key)==ev.ownerId &&
               !memcmp(placement->second.furn,fixture,sizeof(fixture))) {
        carryPlacements_.erase(placement);
    }
    char log[176]; _snprintf(log,sizeof(log)-1,
        "[furn] RECV ENTER id=%u occ=%u,%u furn=%u,%u kind=%d ok=1",
        ev.eventId,key.i,key.s,fixture[3],fixture[4],(int)ev.arg);
    log[sizeof(log)-1]='\0'; coop::logLine(log);
    return 1;
}

void Replicator::applyEvents(GameWorld* gw, Inbound& in, u32 ownerId) {
    std::deque<InboundEvent> got;
    in.drainEvents(got);
    for (std::deque<InboundEvent>::iterator it = got.begin(); it != got.end(); ++it) {
        const EventPacket& ev = it->ev;
        if (ev.ownerId>=MAX_PLAYERS || it->ownerId!=ev.ownerId || !ev.eventId) continue;
        Key k; k.t = ev.sType; k.c = ev.sContainer; k.cs = ev.sContainerSerial;
        k.i = ev.sIndex; k.s = ev.sSerial;
        Driven& d = targets_[k]; // creates a placeholder if the body isn't streamed yet
        switch (ev.event) {
            case EVT_DEATH:
            case EVT_KNOCKOUT: {
                if (ev.event == EVT_DEATH) { d.deathLatched = true; d.koLatched = true; }
                else d.koLatched = true;
                // Latch used to wait for applyTargets, which never ran on an
                // unstreamed NPC - join local AI stood the host's corpse.
                if (!ownHands_.count(k) && !pinOwned_.count(k)) {
                    // Was an inline proxy lookup that handed back the CACHED
                    // pointer; resolveEventChar does the same remap but re-asks
                    // the engine, so a proxy whose block unloaded reads as gone
                    // instead of being knocked down through a stale pointer.
                    Character* who = resolveEventChar(k);
                    if (who) engine::knockDown(who, true);
                }
                break;
            }
            case EVT_REVIVE: {
                d.deathLatched = false; d.koLatched = false;
                clearThrown(k, "revive");
                // Remapped: whatever we knocked down through the proxy has to be
                // the same body we stand back up, or it stays down forever.
                Character* who = resolveEventChar(k);
                if (who) {
                    engine::knockDown(who, false);
                    engine::restoreMovement(who);
                    float x = 0, y = 0, z = 0, h = 0;
                    if (engine::readPose(who, &x, &y, &z, &h)) {
                        EntityState es; memset(&es, 0, sizeof(es));
                        es.x = x; es.y = y; es.z = z; es.heading = h;
                        engine::applyRaw(who, es);
                        engine::teleportVisual(who, x, y, z, h);
                        engine::applyHavokPos(who, x, y, z);
                    }
                    d.visFollowMs = nowMs() + 4000;
                }
                break;
            }
            case EVT_AMPUTATE:
            case EVT_CRUSH: {
                // Reliable limb-loss transition (protocol 16): apply the same
                // engine lever the owner's damage sim ran (amputate WITHOUT the
                // severed item - the world-item channel owns the ground copy).
                // Never on a body we own (our sim is the authority there), and
                // idempotent: applyLimbStates no-ops when states already match.
                if (ownHands_.count(k) || pinOwned_.count(k)) break;
                int limb = (int)ev.arg;
                if (limb < 0 || limb > 3) break;
                Character* c = resolveEventChar(k);
                if (!c) break; // not loaded here; the medical stream self-heals later
                unsigned char states[4] = { LIMB_STATE_UNKNOWN, LIMB_STATE_UNKNOWN,
                                            LIMB_STATE_UNKNOWN, LIMB_STATE_UNKNOWN };
                states[limb] = (ev.event == EVT_AMPUTATE) ? LIMB_WIRE_STUMP
                                                          : LIMB_WIRE_CRUSHED;
                // Host = world authority: create the real severed ground item
                // here (it streams to the join via the world-item channel).
                int r = engine::applyLimbStates(0, c, states, 0,
                                                /*createSeveredItem*/streamNpcs_);
                char lb[140]; _snprintf(lb, sizeof(lb) - 1,
                    "[med] LIMB-EVT APPLY ev=%u hand=%u,%u limb=%d mask=%d",
                    (unsigned)ev.event, k.i, k.s, limb, r);
                lb[sizeof(lb) - 1] = '\0'; coop::logLine(lb);
                break;
            }
            case EVT_PICKUP_BODY: {
                // Carried-body sync (protocol 18): subject = the CARRIED body,
                // actor = the CARRIER. Resolve BOTH locally and run the engine's
                // own pickup between the LOCAL pair - the shoulder attach, carry
                // animation, and transform-follow are all engine-native here.
                // Works for own-tab, cross-tab, and either direction: each
                // machine mirrors the relationship between its own instances.
                if (!carrySync_) break;
                targets_[actorKeyOf(ev)].carryReleaseOwner = OWNER_ID_ALL;
                Character* carrier = resolveEventChar(actorKeyOf(ev));
                // Hand the carried body through the SAME remap. applyPickup
                // re-resolves from the array, so give it the hand of the local
                // instance rather than the author's - a runtime-spawned corpse
                // is a proxy here and the wire hand names nothing.
                Character* carried = resolveEventChar(k);
                unsigned int ch[5] = { ev.sType, ev.sContainer, ev.sContainerSerial,
                                       ev.sIndex, ev.sSerial };
                if (carried) {
                    ObjectHand lh;
                    if (engine::charHandOf(carried, lh)) lh.toObjOrder(ch);
                }
                bool ok = carrier && engine::applyPickup(0, carrier, ch);
                engine::CarryRead native;
                ok=ok && engine::readCarry(carrier,&native) && native.valid &&
                    native.carrying && !memcmp(native.carried,ch,sizeof(ch));
                if (ok) {
                    CarryPlacement& placement=carryPlacements_[k];
                    placement=CarryPlacement(); placement.owner=ev.ownerId;
                    pendingFurnitureEvents_.erase(k);
                    furnitureEnterApplied_.erase(k);
                    ownFurnExit_.erase(k);
                }
                clearThrown(k, "pickup");
                char cb[160]; _snprintf(cb, sizeof(cb) - 1,
                    "[carry] RECV PICKUP id=%u carrier=%u,%u carried=%u,%u ok=%d",
                    ev.eventId, ev.aIndex, ev.aSerial, ev.sIndex, ev.sSerial,
                    ok ? 1 : 0);
                cb[sizeof(cb) - 1] = '\0'; coop::logLine(cb);
                break;
            }
            case EVT_DROP_BODY: {
                // The inverse: release the local carrier's carried body (arg =
                // ragdoll / landing). Idempotent applyDrop if not carrying.
                // arg=2 is the post-flight landing settle (no applyDrop).
                if (!carrySync_) break;
                // Same remap as the pickup: a dropped corpse is exactly the kind
                // of runtime body that exists here only as a proxy, and settling
                // a null `who` is what produced "park=0 raw=0 vis=0 hkset=0" with
                // the position reading 0,0,0 in the 12:31:09 session.
                Character* who = resolveEventChar(k);
                engine::FurnitureRead occupied;
                const bool inFurniture=who && engine::readFurniture(who,&occupied) &&
                    occupied.valid && occupied.kind!=0;
                if (inFurniture) {
                    Driven& release = targets_[actorKeyOf(ev)];
                    release.carryReleaseOwner = ev.ownerId;
                    const unsigned int body[5] = { k.t, k.c, k.cs, k.i, k.s };
                    memcpy(release.carryReleasedBody, body, sizeof(body));
                    std::map<Key,CarryPlacement>::iterator placement=carryPlacements_.find(k);
                    if (ev.arg==0 && placement!=carryPlacements_.end() &&
                        placement->second.owner==ev.ownerId) placement->second.released=true;
                    clearThrown(k,"already-in-furniture");
                    break;
                }
                if (ev.arg >= DROP_ARG_LANDING) {
                    char cb[240]; _snprintf(cb, sizeof(cb) - 1,
                        "[carry] RECV LANDING id=%u carried=%u,%u "
                        "pose=%u xyz=%.1f,%.1f,%.1f h=%.2f",
                        ev.eventId, ev.sIndex, ev.sSerial,
                        (unsigned)ev.poseValid, ev.x, ev.y, ev.z, ev.heading);
                    cb[sizeof(cb) - 1] = '\0'; coop::logLine(cb);
                    settleDroppedBody(gw, k, who, ev.poseValid != 0,
                                      ev.x, ev.y, ev.z, ev.heading, "landing");
                    clearThrown(k, "landing");
                    break;
                }
                Character* carrier = resolveEventChar(actorKeyOf(ev));
                bool ragdoll = ev.arg >= DROP_ARG_RAGDOLL;
                engine::CarryRead held;
                unsigned int passenger[5];
                const bool hasPassenger=who &&
                    engine::readObjectHand(reinterpret_cast<RootObject*>(who),passenger);
                const bool carrying=carrier && engine::readCarry(carrier,&held) && held.valid;
                bool ok=carrying && (!held.carrying ||
                    (hasPassenger && !memcmp(held.carried,passenger,sizeof(passenger)))) &&
                    engine::applyDrop(carrier,ragdoll);
                std::map<Key,CarryPlacement>::iterator placement=carryPlacements_.find(k);
                if (placement!=carryPlacements_.end() && placement->second.owner==ev.ownerId) {
                    if (ok && ev.arg==0) placement->second.released=true;
                    else carryPlacements_.erase(placement);
                }
                char cb[240]; _snprintf(cb, sizeof(cb) - 1,
                    "[carry] RECV DROP id=%u carrier=%u,%u carried=%u,%u ok=%d "
                    "pose=%u xyz=%.1f,%.1f,%.1f h=%.2f",
                    ev.eventId, ev.aIndex, ev.aSerial, ev.sIndex, ev.sSerial,
                    ok ? 1 : 0, (unsigned)ev.poseValid,
                    ev.x, ev.y, ev.z, ev.heading);
                cb[sizeof(cb) - 1] = '\0'; coop::logLine(cb);
                if (!ok) break; // a rejected carry relation must not settle another body
                Driven& release = targets_[actorKeyOf(ev)];
                release.carryReleaseOwner = ev.ownerId;
                const unsigned int body[5] = { k.t, k.c, k.cs, k.i, k.s };
                memcpy(release.carryReleasedBody, body, sizeof(body));
                settleDroppedBody(gw, k, who, ev.poseValid != 0,
                                  ev.x, ev.y, ev.z, ev.heading, "recv");
                if (ragdoll) beginThrown(k);
                break;
            }
            case EVT_ENTER_FURNITURE:
                if (furnSync_) pendingFurnitureEvents_[k]=ev;
                break;
            case EVT_EXIT_FURNITURE: {
                // The inverse: release the local occupant. Idempotent - a copy
                // that never entered locally (lost/late enter) is a no-op success.
                if (!furnSync_) break;
                pendingFurnitureEvents_.erase(k);
                furnitureEnterApplied_.erase(k);
                if (playerActorOwner(k)==ev.ownerId) carryPlacements_.erase(k);
                if (ownHands_.count(k) || pinOwned_.count(k)) break;
                Character* occ = resolveEventChar(k); // same remap as ENTER above
                unsigned int fh[5];
                if (!resolveFurnitureEventHand(ev,fh)) break;
                int kind = (int)ev.arg;
                bool ok = occ && engine::applyFurniture(0, occ, fh, kind, false);
                char fb[160]; _snprintf(fb, sizeof(fb) - 1,
                    "[furn] RECV EXIT id=%u occ=%u,%u furn=%u,%u kind=%d ok=%d",
                    ev.eventId, ev.sIndex, ev.sSerial, ev.aIndex, ev.aSerial,
                    kind, ok ? 1 : 0);
                fb[sizeof(fb) - 1] = '\0'; coop::logLine(fb);
                break;
            }
            case EVT_RECRUIT: {
                // Protocol 23: the sender recruited subject (OLD hand) into
                // its squad as actor (NEW hand). Shared re-key path below.
                if (!recruitSync_) break;
                Key nk; nk.t = ev.aType; nk.c = ev.aContainer;
                nk.cs = ev.aContainerSerial; nk.i = ev.aIndex; nk.s = ev.aSerial;
                const u32 oldOwner=playerActorOwner(k);
                if (oldOwner!=OWNER_ID_ALL && oldOwner!=ev.ownerId) break;
                std::map<Key,u32>::const_iterator destination=playerActorOwners_.find(nk);
                if (destination!=playerActorOwners_.end() && destination->second!=ev.ownerId) break;
                playerActorOwners_[nk]=ev.ownerId;
                if (!(k==nk)) playerActorOwners_.erase(k);
                rekeyPeerBody(gw, k, nk, "recruit");
                break;
            }
            case EVT_SQUAD_MOVE: {
                // Protocol 35: the sender MOVED subject (OLD hand) between its
                // squad tabs; actor = the fresh hand the move minted
                // (squad_probe: index/serial do not survive a re-container).
                // A zeroed actor = the body LEFT the sender's roster
                // (dismissal): just drop our pins/binding for the old key -
                // the body reverts to whatever the world partition says.
                if (!squadSync_) break;
                Key nk; nk.t = ev.aType; nk.c = ev.aContainer;
                nk.cs = ev.aContainerSerial; nk.i = ev.aIndex; nk.s = ev.aSerial;
                const u32 oldOwner=playerActorOwner(k);
                const bool identity=nk==k;
                if (oldOwner!=OWNER_ID_ALL && oldOwner!=ev.ownerId &&
                    !(oldOwner==0 && identity && ev.arg>=2 && ev.arg<=MAX_PLAYERS &&
                      ev.arg==(float)(unsigned)ev.arg &&
                      validInitialPlayerClaim(gw,k,ev.ownerId,(unsigned)ev.arg))) break;
                if ((nk.t|nk.c|nk.cs|nk.i|nk.s)!=0) {
                    u32 nextOwner=identity ? ev.ownerId : playerActorOwner(nk);
                    playerActorOwners_[nk]=nextOwner<MAX_PLAYERS ? nextOwner : ev.ownerId;
                    if (!identity && playerActorOwners_[nk]==ownerId && ev.ownerId!=ownerId) {
                        ActorHandoff& handoff=actorHandoffs_[nk];
                        handoff.source=ev.ownerId; handoff.destination=ownerId;
                    }
                }
                if (!identity) playerActorOwners_.erase(k);
                // Identity claim: join keeps a local tab but streams the
                // PRE-claim save-stable hand so we can resolve and drive it.
                if (nk.t == k.t && nk.c == k.c && nk.cs == k.cs &&
                    nk.i == k.i && nk.s == k.s) {
                    pinPeer_.insert(k);
                    {
                        unsigned int h[5];
                        h[0] = k.t; h[1] = k.c; h[2] = k.cs; h[3] = k.i; h[4] = k.s;
                        noteNickHand(ev.ownerId, h);
                    }
                    char cb[128];
                    _snprintf(cb, sizeof(cb) - 1,
                              "[squad] CLAIM-PIN recv hand=%u,%u (peer-owned, no rekey)",
                              k.i, k.s);
                    cb[sizeof(cb) - 1] = '\0';
                    coop::logLine(cb);
                    break;
                }
                if ((nk.t | nk.c | nk.cs | nk.i | nk.s) == 0) {
                    Character* left = engine::resolveCharByHand(k.i, k.s, k.t, k.c, k.cs);
                    if (!left) {
                        std::map<Key, Character*>::iterator px = proxyByKey_.find(k);
                        if (px != proxyByKey_.end()) left = px->second;
                    }
                    if (left) engine::leavePlayerSquad(gw, left);
                    pinPeer_.erase(k);
                    pinOwned_.erase(k);
                    proxyByKey_.erase(k);
                    targets_.erase(k);
                    rekeyedOld_[k] = nowMs(); // no REQ for the dead key's tail
                    char xb[128]; _snprintf(xb, sizeof(xb) - 1,
                        "[squad] RECV EXIT old=%u,%u,%u,%u,%u (left squad)",
                        k.t, k.c, k.cs, k.i, k.s);
                    xb[sizeof(xb) - 1] = '\0'; coop::logLine(xb);
                    break;
                }
                rekeyPeerBody(gw, k, nk, "squad");
                break;
            }
            default: break;
        }
        char b[320]; _snprintf(b, sizeof(b) - 1,
            "[event] RECV id=%u ev=%u owner=%u hand=%u,%u,%u,%u,%u actor=%u,%u actor5=%u,%u,%u,%u,%u",
            ev.eventId, (unsigned)ev.event, ev.ownerId,
            ev.sType, ev.sContainer, ev.sContainerSerial, ev.sIndex, ev.sSerial,
            ev.aIndex, ev.aSerial,
            ev.aType, ev.aContainer, ev.aContainerSerial, ev.aIndex, ev.aSerial);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }
    for (std::map<Key,EventPacket>::iterator it=pendingFurnitureEvents_.begin();
         it!=pendingFurnitureEvents_.end();) {
        if (applyFurnitureEvent(it->second)!=0) {
            furnitureEnterApplied_.erase(it->first);
            pendingFurnitureEvents_.erase(it++);
        }
        else ++it;
    }
}

// Shared EVT_RECRUIT / EVT_SQUAD_MOVE receive half (protocols 23 + 35): the
// sender re-containered a body it owns (recruit or squad-tab move), minting
// the NEW hand it streams under from now on. RE-KEY our local copy of the old
// hand to the new stream key - the body it already has IS the subject, so
// binding it in proxyByKey_ makes the whole driven-NPC path (AI-suspend,
// damage guard, latches) inherit it with no duplicate proxy mint. If the old
// hand doesn't resolve here (runtime-born subject), the bidirectional
// describe/mint channel covers it instead.
void Replicator::rekeyPeerBody(GameWorld* gw, const Key& oldK, const Key& newK,
                               const char* tag) {
    // A hand WE authored must never enter pinPeer_ (that set vetoes
    // publishing): an echo - or both sides recruiting the SAME baked NPC,
    // which lands on the SAME new hand (run 120738) - would otherwise
    // silence our own edge's stream.
    if (pinOwned_.count(newK) || ownHands_.count(newK)) return;
    // Phase 1b (control follows the squad transfer): does newK's destination tab
    // resolve to a rank THIS client owns? Uses the SAME predicate publishOwned
    // partitions on (ownRanks_ over the latched tabRank_). When true, the move
    // handed the body to US - we must CONTROL it (own + stream), not drive it.
    //
    // TRANSFERS ONLY (tag "squad" = EVT_SQUAD_MOVE). A fresh RECRUIT is
    // author-owned regardless of which tab it lands in: both sides recruit into
    // the shared rank-0 player tab, so a rank-owned claim here would make the
    // peer seize the OTHER side's recruit and mint a duplicate (recruit_sync run
    // 110524: join/baked rekeyed AND proxy-minted on the host). A squad-move is
    // the only edge that legitimately re-homes an existing unit across the
    // ownership partition. Only meaningful with squadSync_ (tabRank_ is latched
    // only then); a move into a tab not yet ranked locally reads destOwned=false
    // and self-corrects on a later edge.
    bool destOwned = false;
    if (squadSync_ && tag && tag[0] == 's') {
        std::pair<u32, u32> destTab((u32)newK.c, (u32)newK.cs);
        std::map<std::pair<u32, u32>, unsigned int>::const_iterator rit =
            tabRank_.find(destTab);
        if (rit != tabRank_.end()) destOwned = ownsTab(destTab, rit->second);
    }
    // The author owns a peer-tab hand even if a local tab census would rank it
    // into a tab we own; but a transfer INTO a tab we own is exactly the control
    // hand-off, so we claim it instead of pinning it peer.
    if (!destOwned) pinPeer_.insert(newK);
    // A chained edge (recruit then move, move then move) leaves the OLD key's
    // pin dead - drop it so the pin sets track only live hands.
    pinPeer_.erase(oldK);
    if (destOwned) pinPeer_.erase(newK);
    // Carry the down/death LATCH across the re-key. A body that dies (or is
    // KO'd) and then re-containers (host un-squads a corpse, tab move) streams
    // its EVT_DEATH/EVT_KNOCKOUT under the OLD hand, so deathLatched/koLatched
    // live on targets_[oldK]. Erasing that record below (without this) drops
    // the pin, and the join's local AI/KO-timer stands the corpse back up under
    // the new key - the "dead on one game, alive on the other" desync
    // (2026-07-15 bone-dog fight: serial 3332275456 died @container121, then an
    // EVT_SQUAD_MOVE re-keyed it and un-pinned the body). Snapshot the latches
    // here and re-seed them onto targets_[newK] so the corpse stays down.
    bool carryDeath = false, carryKo = false, carryDown = false;
    {
        std::map<Key, Driven>::iterator oldT = targets_.find(oldK);
        if (oldT != targets_.end()) {
            carryDeath = oldT->second.deathLatched;
            carryKo    = oldT->second.koLatched;
            carryDown  = oldT->second.downApplied;
        }
    }
    // Drop the old key's stream state too (run 192211: the interp TAIL of a
    // re-keyed hand kept replaying after the migration, went unresolved and
    // REQ'd a duplicate proxy). The grace stamp suppresses spawn REQs/mints
    // from any batch or reply still in flight for the dead key.
    targets_.erase(oldK);
    spawnReq_.erase(oldK);
    forceReqHands_.erase(oldK);
    unresolvedHands_.erase(oldK);
    rekeyedOld_[oldK] = nowMs();
    if (carryDeath || carryKo) {
        Driven& nd = targets_[newK]; // stream fills interp; we seed only the latch
        coop::LatchState merged = coop::rekeyCarryLatch(
            coop::LatchState(carryDeath, carryKo, carryDown),
            coop::LatchState(nd.deathLatched, nd.koLatched, nd.downApplied));
        nd.deathLatched = merged.death;
        nd.koLatched    = merged.ko;
        nd.downApplied  = merged.down;
        char lb[200]; _snprintf(lb, sizeof(lb) - 1,
            "[event] REKEY-LATCH old=%u,%u,%u,%u,%u new=%u,%u,%u,%u,%u death=%d ko=%d",
            oldK.t, oldK.c, oldK.cs, oldK.i, oldK.s,
            newK.t, newK.c, newK.cs, newK.i, newK.s,
            carryDeath ? 1 : 0, carryKo ? 1 : 0);
        lb[sizeof(lb) - 1] = '\0'; coop::logLine(lb);
    }
    Character* c = engine::resolveCharByHand(oldK.i, oldK.s, oldK.t, oldK.c, oldK.cs);
    if (!c) {
        // The old hand may itself be a MINTED proxy (the sender re-keyed a
        // runtime body we were already driving as a proxy - the mid-fight
        // ambusher case, or a squad move of an earlier runtime recruit).
        // Migrate the binding to the new key instead of orphaning the body.
        std::map<Key, Character*>::iterator pit = proxyByKey_.find(oldK);
        if (pit != proxyByKey_.end()) {
            c = pit->second;
            proxyByKey_.erase(pit);
        }
    }
    int repaired = 0, culled = -1;
    std::map<Key, Character*>::iterator ex = proxyByKey_.find(newK);
    if (ex != proxyByKey_.end()) {
        Character* rebound = resolveEventChar(newK);
        if (rebound && (!c || rebound == c)) {
            // True rebound (duplicate event delivery / already migrated).
            insertPeerMember(gw, rebound, newK, tag, destOwned);
            forceReqHands_.erase(newK);
            char db[160]; _snprintf(db, sizeof(db) - 1,
                "[%s] REKEY new=%u,%u,%u,%u,%u ok=1 rebound=1",
                tag, newK.t, newK.c, newK.cs, newK.i, newK.s);
            db[sizeof(db) - 1] = '\0'; coop::logLine(db);
            return;
        }
        // A spawn REQ/mint round-trip beat the reliable edge (WAN race): a
        // duplicate proxy stands under the new hand while the REAL local
        // copy is still ours under the old key. Repair: cull the mint,
        // rebind the real body below.
        Character* mint = ex->second;
        proxyByKey_.erase(ex);
        // Phase 2 crash hardening: this is an NPC proxy body, not a ground-item
        // proxy - destroy it with the NPC-correct SEH-guarded despawnProxyNpc
        // (removeWorldItemProxy is for world Item* proxies and mis-handles a
        // Character body; the same rekey path already uses despawnProxyNpc for
        // its control-flip phantom cull below).
        culled = destroyIfMinted(gw, mint) ? 1 : 0;
        repaired = 1;
    }
    if (c) {
        // Host-authority suppression may have already hidden the old copy
        // (its hand left the peer's stream the moment the edge re-containered
        // it) - bring the body back first.
        bool wasSuppressed = false;
        std::map<Key, Character*>::iterator sit = suppressed_.find(oldK);
        if (sit != suppressed_.end()) {
            engine::restoreNpc(gw, c);
            suppressed_.erase(sit);
            wasSuppressed = true;
        }
        // A body transferred into a tab WE own is ours to control now, not
        // drive - do NOT bind it as a proxy (that would make applyTargets drive
        // our own owned body). insertPeerMember below re-containers it into the
        // destination tab and pins the actual local hand OWNED so publishOwned
        // streams it; the drive teardown after that clears any residual stream
        // state for an immediate control hand-off.
        if (!destOwned) proxyByKey_[newK] = c;
        forceReqHands_.erase(newK); // bound - no force-REQ needed
        if (!destOwned) lifeSet(newK, LIFE_RESOLVED, "rekey");
        // Recruit audit (Ruka diagnosis): the body is now bound + host-driven,
        // but the two field symptoms ("join didn't see the new member" /
        // "transferring did nothing") are about SQUAD MEMBERSHIP, not the body.
        // Log whether the re-bound copy is actually in THIS client's player
        // squad and whether authority had it hidden - the decisive evidence for
        // whether the gap is membership/ownership (a follow-up feature) vs a
        // body-visibility bug. Recruit edges only (squad-move poll would spam).
        if (tag && tag[0] == 'r') {
            int inSquad = -1;
            __try {
                inSquad = engine::isPlayerSquad(gw,
                            reinterpret_cast<RootObject*>(c)) ? 1 : 0;
            } __except (EXCEPTION_EXECUTE_HANDLER) { inSquad = -1; }
            // Tab identity de-risk (Phase 1b step 1): is the recruiter-reported
            // target tab a container this client already knows as a player tab
            // (Case A, shared save-stable platoon - rank resolvable) or a NEW
            // one (Case B, runtime-minted platoon this client can't rank)? The
            // latch map is refreshed each publishOwned from OUR own squad, so a
            // hit means the target platoon exists locally and membership
            // insertion can target it by serial.
            std::pair<u32, u32> tk((u32)newK.c, (u32)newK.cs);
            std::map<std::pair<u32, u32>, unsigned int>::const_iterator tit =
                tabRank_.find(tk);
            int tabKnown = (tit != tabRank_.end()) ? 1 : 0;
            long tabRank  = (tit != tabRank_.end()) ? (long)tit->second : -1;
            char ab[208]; _snprintf(ab, sizeof(ab) - 1,
                "[recruit] REKEY-BIND new=%u,%u,%u,%u,%u playerSquad=%d "
                "wasSuppressed=%d tabKnown=%d rank=%ld c=%p",
                newK.t, newK.c, newK.cs, newK.i, newK.s, inSquad,
                wasSuppressed ? 1 : 0, tabKnown, tabRank, (void*)c);
            ab[sizeof(ab) - 1] = '\0'; coop::logLine(ab);
        }
        // Phase 1b membership: make the re-keyed body a REAL member of THIS
        // client's squad, in the tab the author reported, so a recruit/transfer
        // shows in the panel on BOTH games. For a PEER-owned tab, pinPeer_ (set
        // above) keeps it peer-owned so publishOwned never streams it and
        // applyTargets drives it via the isSquad walk-drive regime; a peer-owned
        // squad FOLLOWER is AI-suspended while driven (see applyTargets) so it
        // stops self-following its local leader and the walk-drive alone
        // reproduces the owner's run. For a tab WE own (destOwned - a transfer
        // into our squad), insertPeerMember pins the actual local hand OWNED so
        // publishOwned streams it and the local player controls it. Idempotent +
        // tab-aware, so a squad-move re-containers an existing member too.
        insertPeerMember(gw, c, newK, tag, destOwned);
        if (destOwned) {
            char cf[176]; _snprintf(cf, sizeof(cf) - 1,
                "[%s] CONTROL-FLIP claim new=%u,%u,%u,%u,%u (now owned)",
                (tag ? tag : "squad"), newK.t, newK.c, newK.cs, newK.i, newK.s);
            cf[sizeof(cf) - 1] = '\0'; coop::logLine(cf);
        }
    } else {
        // ok=0: no local body at the OLD hand and no proxy to migrate. The
        // recruit/move fired while this hand was OUTSIDE our interest (the
        // interest-split "join never saw Ruka" report). The host still streams
        // the NEW hand as an owned member, but the ordinary spawn-REQ path
        // proximity-gates it to OUR squad, so a recruit far from the join's
        // squad never REQs and the body never mints. Enroll the new hand in the
        // force-REQ set: the reliable edge PROVES it is a legit host body, so we
        // REQ it regardless of distance (the reply-side mint gate still judges).
        forceReqHands_[newK] = destOwned;
        char fb[176]; _snprintf(fb, sizeof(fb) - 1,
            "[%s] REKEY-FALLBACK new=%u,%u,%u,%u,%u force-REQ (no local body)",
            tag, newK.t, newK.c, newK.cs, newK.i, newK.s);
        fb[sizeof(fb) - 1] = '\0'; coop::logLine(fb);
    }
    life_.erase(oldK); // the old hand's journey ends with the re-key
    char rb[224]; _snprintf(rb, sizeof(rb) - 1,
        "[%s] REKEY old=%u,%u,%u,%u,%u new=%u,%u,%u,%u,%u ok=%d repaired=%d culled=%d",
        tag, oldK.t, oldK.c, oldK.cs, oldK.i, oldK.s,
        newK.t, newK.c, newK.cs, newK.i, newK.s, c ? 1 : 0, repaired, culled);
    rb[sizeof(rb) - 1] = '\0'; coop::logLine(rb);
}

void Replicator::insertPeerMember(GameWorld* gw, Character* c, const Key& newK,
                                  const char* tag, bool ownIt) {
    if (!c) return;
    // Preserve queued user moves before the SDK mutation. A new roster pointer
    // is only seeded, while an admitted body yields the exact native edge.
    engine::pollSquadRoster(gw);
    unsigned int beforeH[5];
    bool haveBefore = engine::readObjectHand(reinterpret_cast<RootObject*>(c), beforeH);
    unsigned int nh[5] = { newK.t, newK.c, newK.cs, newK.i, newK.s };
    bool mintedTab = false;
    if (!ownIt) {
        // Peer-authored tab: never dump into Безымянные_0. Reuse a local tab
        // already minted for this wire container, or separate a new one.
        std::pair<u32, u32> wireTab(newK.c, newK.cs);
        Character* mate = 0;
        std::map<std::pair<u32, u32>, std::pair<u32, u32> >::iterator al =
            peerTabAlias_.find(wireTab);
        if (al != peerTabAlias_.end()) {
            Character* pcs[80];
            unsigned int n = engine::listPlayerChars(gw, pcs, 80);
            for (unsigned int i = 0; i < n; ++i) {
                if (!pcs[i] || pcs[i] == c) continue;
                unsigned int mh[5];
                if (!engine::readObjectHand(reinterpret_cast<RootObject*>(pcs[i]), mh))
                    continue;
                if (mh[1] == al->second.first && mh[2] == al->second.second) {
                    mate = pcs[i];
                    memcpy(nh, mh, sizeof(nh));
                    break;
                }
            }
        }
        if (!mate) {
            Character* ld = engine::leader(gw);
            unsigned int leadH[5];
            bool haveLead = ld && engine::readObjectHand(
                reinterpret_cast<RootObject*>(ld), leadH);
            bool wireIsLeader = haveLead &&
                newK.c == leadH[1] && newK.cs == leadH[2];
            bool haveLocalTab = false;
            Character* pcs2[80];
            unsigned int n2 = engine::listPlayerChars(gw, pcs2, 80);
            for (unsigned int i = 0; i < n2; ++i) {
                unsigned int mh[5];
                if (!pcs2[i] || !engine::readObjectHand(
                        reinterpret_cast<RootObject*>(pcs2[i]), mh))
                    continue;
                if (mh[1] == newK.c && mh[2] == newK.cs) {
                    haveLocalTab = true;
                    break;
                }
            }
            if (!haveLocalTab && !wireIsLeader)
                mintedTab = engine::detachFromTownAI(gw,c);
        }
    }
    bool ok = mintedTab || engine::joinPlayerSquadAt(gw, c, nh);
    // Control-flip into a tab WE own: if the owner's streamed container is
    // not present here, land in our leader tab — only for ownIt, never for
    // a peer body (that was the Nameless_0 dump).
    if (!ok && ownIt) {
        Character* ld = engine::leader(gw);
        unsigned int leadH[5];
        if (ld && engine::readObjectHand(reinterpret_cast<RootObject*>(ld), leadH))
            ok = engine::joinPlayerSquadAt(gw, c, leadH);
    }
    // Pin the body's ACTUAL local hand. setFaction assigns a local platoon index
    // that usually DIFFERS from the owner's streamed hand (each engine numbers
    // its platoon independently), and publishOwned keys ownership by the captured
    // LOCAL hand - so we must pin THAT hand, not just newK. ownIt selects the
    // side of the partition:
    //   * ownIt=false (recruit / move into the PEER's tab): pin PEER-owned. Without
    //     it the re-containered body escapes the owner-hand pin (newK), streams as
    //     owned, and the owner mints a DUPLICATE proxy of its own recruit
    //     (recruit_sync run 095843: join squad 8 vs host 6).
    //   * ownIt=true (transfer INTO a tab we own - the control hand-off): pin
    //     OWNED so publishOwned streams the body and the local player controls it.
    // readObjectHand re-reads post-move in Key order [type,container,
    // containerSerial,index,serial].
    if (ownIt) { pinOwned_.insert(newK); pinPeer_.erase(newK); }
    unsigned int lh[5] = { 0, 0, 0, 0, 0 };
    bool haveLh = false;
    __try {
        haveLh = engine::readObjectHand(reinterpret_cast<RootObject*>(c), lh);
    } __except (EXCEPTION_EXECUTE_HANDLER) { haveLh = false; }
    Key lk; lk.t = lh[0]; lk.c = lh[1]; lk.cs = lh[2]; lk.i = lh[3]; lk.s = lh[4];
    if (haveBefore && haveLh) {
        Key before; before.t = beforeH[0]; before.c = beforeH[1]; before.cs = beforeH[2];
        before.i = beforeH[3]; before.s = beforeH[4];
        if (!(before == lk)) moveEcho_[before] = std::make_pair(lk, nowMs());
    }
    bool sameAsNew = (lk.t == newK.t && lk.c == newK.c && lk.cs == newK.cs &&
                      lk.i == newK.i && lk.s == newK.s);
    bool pinnedLocal = false;
    if (haveLh && (lh[0] | lh[1] | lh[2] | lh[3] | lh[4]) && !sameAsNew) {
        if (ownIt) { pinPeer_.erase(lk); pinOwned_.insert(lk); }
        else       { pinOwned_.erase(lk); pinPeer_.insert(lk); }
        pinnedLocal = true;
    }
    if (ownIt && haveLh) {
        if (!sameAsNew) publishAsWire_[lk] = newK;
        else publishAsWire_.erase(lk);
        canonicalOf_.erase(c);
        drivenSeen_.erase(c);
        targets_.erase(newK);
        spawnReq_.erase(newK);
        actorHandoffs_.erase(newK);
        rekeyedOld_[newK] = nowMs();
        std::map<Key, Character*>::iterator px = proxyByKey_.find(newK);
        if (px != proxyByKey_.end()) {
            if (px->second && px->second != c) destroyIfMinted(gw, px->second);
            proxyByKey_.erase(px);
        }
    }
    if (!ownIt && haveLh) {
        peerTabAlias_[std::make_pair(newK.c, newK.cs)] =
            std::make_pair(lh[1], lh[2]);
    }
    int inSquad = -1;
    __try {
        inSquad = engine::isPlayerSquad(gw, reinterpret_cast<RootObject*>(c)) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { inSquad = -1; }
    char b[240]; _snprintf(b, sizeof(b) - 1,
        "[%s] MEMBER new=%u,%u,%u,%u,%u insert=%d playerSquad=%d "
        "localHand=%u,%u,%u,%u,%u pinnedLocal=%d ownIt=%d",
        (tag ? tag : "recruit"), newK.t, newK.c, newK.cs, newK.i, newK.s,
        ok ? 1 : 0, inSquad, lk.t, lk.c, lk.cs, lk.i, lk.s,
        pinnedLocal ? 1 : 0, ownIt ? 1 : 0);
    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
}


} // namespace coop

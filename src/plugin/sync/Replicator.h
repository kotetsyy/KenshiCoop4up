// Replicator - the per-tick sync orchestrator.
//
// Owns the flow between the engine and the network for replicated entities:
//   * publishOwned(): capture the locally-owned squad and hand it to the net
//     thread (called BEFORE the engine tick so the snapshot is current).
//   * ingest(): drain received entity transforms into per-entity interpolation
//     buffers (called BEFORE the engine tick so apply targets are current).
//   * applyTargets(): sample each buffer at the render time and apply the
//     interpolated pose to the resolved local Character (called AFTER the engine
//     tick so our write is the last word the renderer samples, beating the local
//     AI that re-decides each frame).
//
// Stage 2 routes apply through the interpolation buffer (smooth gliding); the
// transform is still committed via a raw teleport (no walk animation yet - that
// is Stage 3).

#ifndef KENSHICOOP_REPLICATOR_H
#define KENSHICOOP_REPLICATOR_H

#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "Interp.h"
#include "../../netproto/Wire.h"
#include "../../netproto/EnvironmentItems.h"
#include "../core/Inbound.h"
#include "../net/NetLink.h"
#include "SyncContext.h" // Phase 6: per-tick channel call environment
#include "SyncTuning.h"  // Phase 6d: owned per-channel send-cadence tunables
#include "SpeedAdmission.h"
#include "NpcCensusLedger.h"
#include "../core/InventorySnapshotRevision.h"
#include "../core/InventoryTransactionRules.h"
#include "../game/EngineEnvironmentItems.h"

class GameWorld;
class Character;
class RootObject;
class Item;

namespace coop {
namespace engine { struct ItemDropEdge; struct ScenarioItemWitness; }
class ProceduralWorldSync;
class EnvironmentItemsSync;

class Replicator {
public:
    Replicator();
    bool queryScenarioItemWitness(GameWorld*,unsigned int channel,const char* sid,
                                  unsigned int type,const unsigned int sourceHand[5],
                                  engine::ScenarioItemWitness* out) const;
    // Native witness: round-tripped root; JOIN also proves the complete applied HOST contents.
    bool queryScenarioInventoryRoot(GameWorld* gw,const unsigned int local[5],unsigned int canonical[5]) const;
#ifdef KENSHICOOP_HARNESS
    // Current authenticated inventory identity only, not stock checkpoint readiness.
    // Caller must separately admit the live world/load; never reads or opens stock.
    bool queryScenarioBodyBinding(GameWorld* gw,const unsigned int local[5],unsigned int canonical[5]) const;
    // Read-only retained HOST operation + fresh native source/actor conservation;
    // returns the genuine admitted request, never READY or a catalogue forecast.
    bool queryScenarioEnvironmentHostNativePickup(GameWorld*,const InvXferPacket& expected,
        const unsigned int oldChildHand[5],InvXferPacket& admitted) const;
    // Harness-only scalar snapshot; Plugin admits the exact live world/load.
    bool queryScenarioSpeedConsensus(float* consensus,bool* paused) const {
        if (!consensus || !paused) return false;
        *consensus=speedEffMult_;*paused=speedEffPaused_;
        return true;
    }
#endif

    // Stage 1/2 stream only the squad leader; later stages stream the whole squad.
    void setLeaderOnly(bool v) { leaderOnly_ = v; }

    // Stage 4: also stream nearby host-authoritative world NPCs (host side).
    void setStreamNpcs(bool v) { streamNpcs_ = v; }

    // Protocol 36 live-tuning knobs (KENSHICOOP_INTERP_* / _CATCHUP_K /
    // _SNAP_DIST): override the interp buffer's delay/extrapolation window and
    // the walk-drive's hard-snap / catch-up gains for WAN A/B runs without a
    // rebuild. Defaults match the historical constants.
    void setInterpConfig(const InterpConfig& c) { cfg_ = c; }
    void setDriveTuning(float catchupK, float snapDist, float snapSeconds) {
        if (catchupK > 0.0f) catchupK_ = catchupK;
        if (snapDist > 0.0f) snapDist_ = snapDist;
        if (snapSeconds > 0.0f) snapSeconds_ = snapSeconds;
    }
    // Combat-drive convergence bands (2026-07-16 smoothness pass). 0 keeps the
    // ReplicatorUtil constant default; > 0 overrides for a sweep without a rebuild.
    void setCombatTuning(float softDist, float snapDist, float bigSnapDist,
                         float slideMax, unsigned long convergeMs) {
        if (softDist > 0.0f)    combatSoftDist_    = softDist;
        if (snapDist > 0.0f)    combatSnapDist_    = snapDist;
        if (bigSnapDist > 0.0f) combatBigSnapDist_ = bigSnapDist;
        if (slideMax > 0.0f)    combatSlideMax_    = slideMax;
        if (convergeMs > 0)     combatConvergeMs_  = convergeMs;
    }
    // KENSHICOOP_SEND_STAMP=0: ignore the batch sendMs and index interp rings
    // on arrival time (the legacy scheme) - a receiver-local A/B lever.
    void setSendStamp(bool v) { sendStamp_ = v; }
    // KENSHICOOP_STARVE_HOLD_MS: how long a driven body whose stream went
    // STALE keeps its mutation guards (AI suspend + damage guard) before it
    // is released to local simulation. A brief WAN stall must not become an
    // authority transfer (architecture review 2026-07-10); 0 restores the
    // legacy release-on-stale behavior.
    void setStarveHold(unsigned long ms) { starveHoldMs_ = ms; }

    // Bidirectional presence: the SQUAD-TAB ranks (distinct hand-containers, sorted)
    // this client OWNS (controls locally + streams). The peer owns the other tabs and
    // we drive those from its stream. Host defaults to {0}, join to {1}. Runs on BOTH
    // clients now, so each streams a disjoint set of squad tabs from the one shared
    // squad. On a single-tab save only rank 0 exists -> the join owns nothing and the
    // prior one-directional behaviour is preserved.
    void setOwnRanks(const std::set<unsigned int>& r) { ownRanks_ = r; }
    // Count of squad members publishOwned currently streams. 0 on a join that
    // loaded a single-tab save (ownRanks_={1..} but only rank 0 exists).
    unsigned int ownedSquadCount() const { return (unsigned int)ownHands_.size(); }

    // Cross-owner trade veto classifier (engine InvOwnerClassFn). Given a
    // save-stable owner hand (readObjectHand layout [type,container,
    // containerSerial,index,serial]) returns 0 = not a player-squad member,
    // 1 = a squad member owned by THIS client, 2 = a squad member owned by the
    // PEER. Consults the sets publishOwned refreshes each tick (allSquad_ +
    // ownHands_). Const + set-lookup only, so it is safe to call from the engine
    // tick (the UI-drag detour runs on the same main thread).
    int ownerClassForHand(const unsigned int h[5]) const {
        Key k; k.t = h[0]; k.c = h[1]; k.cs = h[2]; k.i = h[3]; k.s = h[4];
        if (allSquad_.find(k) == allSquad_.end()) return 0;
        return (ownHands_.find(k) != ownHands_.end()) ? 1 : 2;
    }

    bool ownsInventoryLocalHand(const unsigned int h[5]) const {
        Key k = keyForInvLocalHand(h);
        return ownedContainers_.count(k) != 0 || ownHands_.count(k) != 0 ||
               censusContainers_.count(k) != 0 ||
               (isHostRole() && ownerClassForHand(h) == 0);
    }

    // Scenario support (assault_mint): the hand of the MINTED proxy nearest the
    // body at refHand - a body this client had no local copy of and had to create
    // from the peer's spawn INFO. Only the proxy table knows this; the arm-time
    // NPC census cannot stand in for it, because a resident that wanders into
    // range later is also "new" and picking one of those quietly turns the
    // reproduction back into assault_town (measured, run 20260805_224826).
    // outLocal is the hand that RESOLVES HERE (what an attack order needs);
    // outCanon is the peer's key the body is streamed by (what the logs and the
    // oracle pair on) - a proxy has both, and they are never the same. outDist
    // is the planar distance to the reference body. Hands are readObjectHand
    // layout [type,container,containerSerial,index,serial].
    bool pickMintedProxyNear(GameWorld* gw, const unsigned int refHand[5],
                             unsigned int outLocal[5], unsigned int outCanon[5],
                             float* outDist) const;

    // AI-gating probe (join side): recruit diverged NPCs into the player squad to
    // validate the "inhabit" lever (stops self-tasking + becomes drivable).
    void setProbeRecruit(bool v) { probeRecruit_ = v; }

    // AI-suspend (join side, default ON): suspend the AI decision layer for
    // host-driven NPCs (faction-safe) so they stop self-tasking but keep
    // animating, and let the host stream be the sole task authority. The
    // universal quieting layer; per-class apply levers sit on top.
    void setAiSuspend(bool v) { aiSuspend_ = v; }

    // Step-2 experiment (KENSHICOOP_NO_DETACH=1): skip the sitter detachFromTownAI
    // in applyRest, betting that AI-suspend alone stops town-AI re-tasking. Off by
    // default; flip for a manual A/B before deleting the detach lever for good.
    void setNoDetach(bool v) { noDetach_ = v; }

    // Damage guard (join side, default ON): every driven (non-owned) body joins the
    // hitByMeleeAttack-suppressed set each tick, so the join's cosmetic fights apply
    // no local damage - outcomes stay host-authoritative (KO/death events).
    void setDamageGuard(bool v) { dmgGuard_ = v; }

    // Step 4 (KENSHICOOP_GATE_AUTHORITY=1, default off): divergence-gated authority.
    // A world NPC whose LOCAL AI has agreed with the host's rawTask for a sustained
    // streak while staying in position enters TRUSTED mode - no suspend, no drive,
    // cheap monitor only; re-engaged instantly on divergence or drift (doctrine 18).
    void setGateAuthority(bool v) { gateAuthority_ = v; }

    // Carried-body sync (protocol 18, default ON): reliable pickup/drop edges +
    // self-healing carried state for player-squad members, executed engine-
    // native on each machine's local pair. KENSHICOOP_CARRY_SYNC=0 disables.
    void setCarrySync(bool v) { carrySync_ = v; }

    // Peer-left sweep (carried-body sync): any driven (peer-owned) copy still
    // carrying a body after its owner disconnected gets a local drop, then the
    // passenger is parked and restoreMovement()'d so Havok is not left dead
    // (nametag/mesh split) forever if the carrier vanished mid-carry.
    void sweepCarries(GameWorld* gw);

    // Furniture occupancy sync (protocol 19, default ON): reliable enter/exit
    // edges + self-healing BODY_IN_BED/BODY_IN_CAGE state, executed engine-
    // native (setBedMode/setPrisonMode) on each machine's local pair.
    // KENSHICOOP_FURN_SYNC=0 disables.
    void setFurnSync(bool v) { furnSync_ = v; }

    // Chained/pole prisoner sync (protocol 41, default ON): rides the furniture
    // pipeline as kind=3 (Character::isChained -> setChainedMode). A captive on
    // a prisoner pole is shackled, not caged, so the cage path never saw it.
    // KENSHICOOP_CHAIN_SYNC=0 disables JUST the chain kind (beds/cages keep
    // working) - the A/B escape hatch if it ever freezes a walking slave.
    void setChainSync(bool v) { chainSync_ = v; }

    // Stealth sync (protocol 20, default ON): continuous BODY_SNEAK posture
    // apply on driven copies (engine-native setStealthMode) + the detection-
    // indicator feedback stream. KENSHICOOP_STEALTH_SYNC=0 disables.
    void setStealthSync(bool v) { stealthSync_ = v; }

    // Prone posture sync (protocol 53, default ON): continuous ProneState apply
    // on driven copies (engine-native setProneState), so an injured crawler is
    // posed as one instead of being walk-driven upright. The crippled FLAG (the
    // cause) rides the medical channel. KENSHICOOP_PRONE_SYNC=0 disables.
    void setProneSync(bool v) { proneSync_ = v; }

    // Runtime-spawn proxy replication (protocol 21, default ON): the join
    // requests a description for any streamed hand it cannot resolve (a host
    // RUNTIME spawn) and mints a local proxy body bound at the applyTargets
    // resolve choke point. KENSHICOOP_SPAWN_SYNC=0 disables (and spawn_probe
    // forces it off to baseline the failure modes).
    void setSpawnSync(bool v) { spawnSync_ = v; }

    // BEFORE engine (protocol 21 -> 23, both clients): the describe/mint channel,
    // BIDIRECTIONAL since protocol 23 (a join RECRUIT of a runtime-born NPC mints
    // a hand the host cannot resolve). Each side both:
    //  * sends debounced PKT_SPAWN_REQ for hands applyTargets recorded as
    //    unresolved near the squad; drains PKT_SPAWN_INFO replies and mints local
    //    proxy bodies (engine::spawnProxyNpc), binding them in proxyByKey_;
    //  * drains PKT_SPAWN_REQ, resolves + describes the body
    //    (engine::describeCharacter) and replies PKT_SPAWN_INFO (throttled per
    //    hand; found=0 = negative reply, stops the peer's retries).
    void syncSpawns(GameWorld* gw, Inbound& in, NetLink& net, u32 ownerId, bool isHost);

    // Phase 4a: register a container (by hand) this client is AUTHORITATIVE for, so
    // publishInventories streams its contents and applyInventories never reconciles
    // it back onto us. hand layout = [type, container, containerSerial, index, serial].
    // v1 registers a single host-owned baked storage container; clears prior set.
    void setOwnedContainerHand(const unsigned int hand[5]);
    void clearOwnedContainers() { ownedContainers_.clear(); }

    // BEFORE engine: drain received entities into their interpolation buffers.
    void ingest(GameWorld* gw, Inbound& in);

    // BEFORE engine: drain received container-contents snapshots (Phase 4a) into the
    // per-container latest-snapshot cache (marks them dirty for applyInventories).
    void ingestInv(Inbound& in);

    // BEFORE engine (join side): drain reliable transition events and latch them
    // onto the matching tracked body (death = held down permanently; revive clears).
    // gw is needed by the EVT_RECRUIT re-key (restoring a suppressed local body).
    void applyEvents(GameWorld* gw, Inbound& in, u32 ownerId);

    // BEFORE engine: capture the locally-owned squad and publish it (host side).
    // Also detects per-entity bodyState transitions (KO/death/revive) and queues the
    // matching reliable event on 'net'.
    void publishOwned(GameWorld* gw, NetLink& net, u32 ownerId);

    // BEFORE engine: for each owned container, capture its contents and queue a
    // reliable snapshot when the content fingerprint changed (or a periodic safety
    // resend elapsed). No-op when no owned container is registered / resolves.
    void publishInventories(GameWorld* gw, NetLink& net, u32 ownerId);

    // BEFORE engine: finish transfer commits once their native inventory settles,
    // independently of ordinary inventory sync.
    void publishDeferredInventoryCommits(GameWorld* gw, NetLink& net, u8 localOwnerId);

    // BEFORE engine (BOTH clients since the W1 bidir fix): scan the interest sphere for
    // free ground items WE author (peer proxies are filtered by the echo guard), assign/
    // reuse a netId per item (keyed by its local engine hand), and queue a reliable
    // snapshot for new/changed items + a reliable cull for items that vanished. A settled
    // world produces no traffic (change-detected), with a slow periodic safety resend.
    // Also emits the protocol-47 CLAIM half: any proxy WE hold that has just entered a
    // local bag is reported to its author, which then destroys its real ground copy. Before
    // this, a non-gear pickup left the author's item lying there indefinitely (its own cull
    // is liveness-based on that still-live object) - the item was duplicated, and the host
    // "kept seeing" what the join had already picked up.
    void publishWorldItems(GameWorld* gw, NetLink& net, u32 ownerId);

    // AFTER engine (BOTH clients): drain received world-item snapshots/culls and
    // reconcile local proxies - spawn a proxy for a new (ownerId, netId), move it if it
    // changed, destroy it on cull. netId spaces are per-sender, culls owner-scoped.
    void applyWorldItems(GameWorld* gw, Inbound& in);

    // AFTER engine (protocol 47, BOTH clients): drain received world-item CLAIMS - a peer
    // consumed the proxy it held for one of OUR netIds, so destroy our real ground object
    // and drop its track. Erasing the track makes the ordinary cull path announce the
    // removal to any third peer, so everyone converges on the single surviving copy.
    void applyWorldClaims(GameWorld* gw, Inbound& in, u32 localId);

    // BEFORE engine (Phase W2/W3, runs on EVERY client): diff each OWNED character's WEAPON
    // census. A sustained count DECREASE is a DROP (the weapon left the bag; we never mutate
    // owned inventories ourselves) - author a reliable DROP intent at the owner position (the
    // engine's spatial item query can't find town drops, so we don't require it). A count
    // INCREASE is a PICKUP - author a reliable PICKUP intent. Tracks the real dropped Item*
    // handle per sid so the conservation channel can re-home the exact object on pickup.
    void detectAndPublishWeaponDrops(GameWorld* gw, NetLink& net, u32 ownerId);

    // AFTER engine, BEFORE inventory reconciliation: consume reliable native
    // DROP/PICKUP in arrival order, relocating only exact existing objects.
    void applyGroundGear(GameWorld* gw, Inbound& in);

    // Retry unresolved exact physical pickups. Unloading is not destruction;
    // a refused destination never authorizes timeout deletion or fabrication.
    void reconcileGroundGear(GameWorld* gw);

    // BEFORE engine, after publishInventories (protocol 37, BOTH clients): detect a
    // COMPLETED cross-owner drag. Every tracked container (own + received) keeps a
    // per-item-total baseline; a scan (~2.5 Hz) that finds a LOSS in one container
    // and the matching GAIN in another - stable for a settle window, at least one
    // end peer-authored - is a direct UI trade the single-writer snapshots cannot
    // represent. Author ONE reliable PKT_INV_XFER (src+dst+item+qty), latch the
    // pending transfer so applyInventories cannot reconcile it back while the
    // owner's snapshots are still stale, and (for gear) suppress the W2 weapon-
    // census drop/pickup reading of the same count edges. Own<->own moves and
    // unpaired diffs are folded into the baseline (own snapshots already carry
    // them; a lone loss is a drop/consume, not a trade).
    void detectAndPublishTransfers(GameWorld* gw, NetLink& net, u32 ownerId);

    // AFTER engine (protocol 37): drain received transfer intents and relocate the
    // REAL Item* between our own copies of the two containers (conservation - no
    // fabrication, no destruction, so gear survives; non-gear falls back to
    // fabricate-into-dst if our src copy is missing). Idempotent by
    // (ownerId, xferId); skips intents we authored. Runs BEFORE applyInventories
    // so the relocation beats the reconcile.
    void applyTransfers(GameWorld* gw, Inbound& in, NetLink& net, u32 localId,bool legacy);

    // AFTER applyTransfers: settle verdicts ingested atomically with their preceding
    // canonical snapshots. Return rejected units before unpinning the inventories.
    void applyXferAcks(GameWorld* gw, u32 localId);

    // BEFORE engine, after publishOwned (phase 2 vitals sync): stream each OWNED
    // player-squad member's medical model (blood, bleed, limb flesh/bandaging,
    // flags) on the RELIABLE channel - change-gated by a quantized fingerprint,
    // ~2 Hz sampling, periodic safety resend. World NPCs are never included
    // (events-only model). Uses the ownHands_ set publishOwned just refreshed.
    void publishMedical(GameWorld* gw, NetLink& net, u32 ownerId);

    // BEFORE engine (phase 2): drain received medical snapshots and write them
    // onto our DRIVEN copies (never our own bodies), remembering the last
    // received bandage levels per body. Also runs the treatment DETECTOR: local
    // bandaging risen ABOVE the last received level means first aid happened on
    // this machine on a driven copy - forward the levels reliably to the owner.
    void applyMedical(GameWorld* gw, Inbound& in, NetLink& net, u32 ownerId);

    // BEFORE engine (phase 2): drain received treatment deltas; each subject we
    // OWN gets the bandage levels applied raise-only (idempotent). The vitals
    // stream then mirrors the healed state back to everyone.
    void applyTreatments(GameWorld* gw, Inbound& in);

    // JOIN only (protocol 45): forward the join-dealt damage accumulated on driven
    // world-NPC copies (drained into pendingHits_ during applyTargets) to the host
    // as reliable CombatHitPackets. The join's local swing is guarded (cosmetic),
    // so this is the only path by which the join PC actually wounds the host's NPC.
    void publishCombatHits(GameWorld* gw, NetLink& net, u32 ownerId);

    // HOST only (protocol 45): drain received join-dealt damage reports and apply
    // them AUTHORITATIVELY to the world NPC the host owns (blood loss + a frontal
    // flesh wound via woundSubjectLimbs). Ignores reports for bodies the host is
    // not the combat authority for (partition safety, like applyTreatments).
    void applyCombatHits(GameWorld* gw, Inbound& in);

    // Enable join-dealt damage reporting (join only; see publishCombatHits).
    void setReportCombat(bool v) { reportCombat_ = v; }

    // AFTER publishOwned (protocol 17, both clients): stream each OWNED
    // player-squad member's CharStats (attributes/skills/xp) on the RELIABLE
    // channel - change-gated by a quantized fingerprint, ~1 Hz floor, periodic
    // safety resend. The peer's engine resolves REAL fights with its copy of
    // these numbers, so staleness is a gameplay bug, not a display one.
    void publishStats(GameWorld* gw, NetLink& net, u32 ownerId);

    // BEFORE engine (protocol 17): drain received stats snapshots and write
    // them onto our DRIVEN copies (never our own bodies) + recalculate the
    // derived caches. Also self-heals the junk XP a driven copy's cosmetic
    // fights accumulate locally (the owner's stream overwrites it).
    void applyStats(GameWorld* gw, Inbound& in);

    // BOTH clients (protocol 52): sample the player's SHARED money pool
    // (readPlayerWallet) against our baseline and turn any local movement -
    // purchase, sale, loot, bounty, hire - into wire traffic. One int read a
    // tick catches every economy path without hooking each of them.
    //   host: its engine wallet IS the pool, so a local move just re-publishes
    //         the authoritative total (change-gated, safety resend).
    //   join: a local move becomes a signed PKT_MONEY_DELTA held pending until
    //         the host acks it.
    void publishMoneyPool(const SyncContext& ctx);

    // BEFORE engine (protocol 52): the receive half of the pool.
    //   host: fold each inbound delta into the pool (clamped at 0 - the
    //         both-players-spent-the-same-cats race), write it back and
    //         re-publish so the join converges on the authoritative total.
    //   join: adopt the host's total PLUS our own still-unacked deltas, so a
    //         purchase from a moment ago is not reverted and then re-applied.
    void applyMoneyPool(const SyncContext& ctx);

    // Shared money-pool sync master enable (KENSHICOOP_MONEY_SYNC).
    void setMoneySync(bool v) { moneySync_ = v; }

    // BEFORE engine (protocol 23, both clients): drain the engine's recruit-edge
    // queue (the PlayerInterface::recruit detour records every successful LOCAL
    // recruit) and author one reliable EVT_RECRUIT per edge (subject = the OLD
    // hand, actor = the NEW hand). Also pins each recruited hand into
    // pinOwned_ so publishOwned streams it even when the engine parked it
    // in a tab RANK the partition says the peer owns (recruit_probe: a join
    // recruit landed in the host's rank-0 container).
    void publishRecruits(GameWorld* gw, NetLink& net, u32 ownerId);

    // Recruitment sync master enable (KENSHICOOP_RECRUIT_SYNC).
    void setRecruitSync(bool v) { recruitSync_ = v; }

    // BEFORE engine (protocol 35, both clients): poll the roster's pointer ->
    // hand baseline (~2 Hz; the Character* survives a squad-tab move, only its
    // hand changes - squad_probe) and author one reliable EVT_SQUAD_MOVE per
    // detected edge (subject = OLD hand, actor = NEW hand; zeroed actor = the
    // body left the roster). Pins the new hand into pinOwned_ BEFORE the wire
    // so publishOwned keeps streaming the moved member no matter which tab
    // rank its new container latched to. The receive half (shared EVT_RECRUIT
    // re-key) lives in applyEvents.
    void publishSquadMoves(GameWorld* gw, NetLink& net, u32 ownerId);
    void announceSquadClaim(NetLink& net, u32 ownerId,
                            const unsigned int wire[][5],
                            const unsigned int local[][5], unsigned n, unsigned playerCount);

    // Display nick for a network player (HELLO/WELCOME). Applied onto the
    // first claimed / owned squad body so F2 nicks show on nametags.
    void setPeerNick(u32 ownerId, const char* name);
    void noteNickHand(u32 ownerId, const unsigned int hand[5]);
    void applySquadNicks(GameWorld* gw, u32 localId);

    // Squad management sync master enable (KENSHICOOP_SQUAD_SYNC). Also gates
    // the container-rank LATCH: with it on, tab ranks are assigned once at
    // first census and newly-seen containers APPEND (a mid-session tab can
    // never reshuffle existing ranks / flip whole-tab ownership); off = the
    // legacy per-tick sorted ranking (the squad_probe baseline).
    void setSquadSync(bool v) { squadSync_ = v; }

    // BEFORE engine (protocol 24, both clients): sample the player-faction
    // relation table (~1 Hz, immediately when the affectRelations detour saw a
    // mutation) and stream every row whose value MOVED since the seeded
    // baseline (change-gated reliable, per-sid safety resend). Both clients
    // run the same detector, so a change replicates from whichever engine it
    // happened on; applying a received row updates the local baseline, which
    // is what makes the channel echo-free.
    void publishFactions(const SyncContext& ctx);

    // BEFORE engine (protocol 24): drain received relation rows and write each
    // one onto BOTH local table directions via FactionRelations::setRelation
    // (the probe showed the engine keeps them mirrored). Stale rows (per-sid
    // seq guard) and already-converged rows are skipped.
    void applyFactions(const SyncContext& ctx);

    // Faction-relation sync master enable (KENSHICOOP_FACTION_SYNC).
    void setFactionSync(bool v) { factionSync_ = v; }

    // BEFORE engine (protocol 26, both clients): sample baked doors near the
    // interest centers (~1 Hz) and stream every row whose (open, locked)
    // moved since the seeded per-hand baseline (change-gated reliable,
    // per-hand safety resend for rows ever sent). Both clients run the same
    // detector, so a door change replicates from whichever engine it
    // happened on (a local click, an NPC, or the write applyDoors made).
    void publishDoors(const SyncContext& ctx);

    // BEFORE engine (protocol 26): drain received door rows; each one that
    // resolves locally is applied through the engine's own door actions
    // (openDoor/closeDoor + lockDoor/unlockDoor). The baseline updates
    // BEFORE the write (echo-free); stale rows (per-hand seq guard) and
    // already-converged rows are skipped; unresolvable hands are skipped
    // silently (out-of-interest or runtime door - accepted edge).
    void applyDoors(const SyncContext& ctx);

    // Door-state sync master enable (KENSHICOOP_DOOR_SYNC).
    void setDoorSync(bool v) { doorSync_ = v; }

    // BEFORE engine (protocol 27, both clients): drain local placement edges
    // (the placeFinalPreviewBuilding detour + programmatic scenario places)
    // into PKT_BUILD_PLACE announcements keyed by OUR hand, then sample every
    // building WE placed (~1 Hz) and stream change-gated PKT_BUILD_STATE
    // progress rows (10 s safety resend while incomplete; the final
    // complete=1 row latches the channel silent for that site).
    void publishBuilds(const SyncContext& ctx);

    // BEFORE engine (protocol 27): drain received announcements - each new
    // key mints a local construction site through the same createBuilding
    // factory (town-rule-free, probe-proven) and enters the key -> local-hand
    // translation map (a refused mint is remembered so resends don't retry) -
    // then apply received progress rows through the engine's own
    // setConstructionProgress via that map (per-key seq guard drops stale
    // rows; unknown keys are skipped silently).
    void applyBuilds(const SyncContext& ctx);

    // Placed-building sync master enable (KENSHICOOP_BUILD_SYNC).
    void setBuildSync(bool v) { buildSync_ = v; }

    // BEFORE engine (protocol 28, both clients): sample the doors of every
    // building in the session build maps (~1 Hz) and stream change-gated
    // PKT_BUILD_DOOR rows on the TRANSLATED identity (placer's building hand
    // + door index; own placements key by our hand, minted proxies through
    // the reverse map) - the protocol-26 symmetric door shape, so a placed
    // door replicates from whichever engine moved it.
    void publishBuildDoors(const SyncContext& ctx);

    // BEFORE engine (protocol 28): drain received placed-door rows; resolve
    // the key through the build maps (own hand or minted local hand), read
    // door #index of that building, and apply through the engine's own door
    // actions. Baseline updates BEFORE the write (echo-free); per-key seq
    // guard; unknown/tombstoned keys skip silently.
    void applyBuildDoors(const SyncContext& ctx);

    // Placed-building door + removal sync master enable (KENSHICOOP_BDOOR_SYNC).
    void setBdoorSync(bool v) { bdoorSync_ = v; }

    // Hunger sync enable (protocol 29, KENSHICOOP_HUNGER_SYNC): whether the
    // hunger/fed scalars ride the medical snapshot (OFF sends/applies them
    // as -1 = not carried; the rest of the stream is untouched).
    void setHungerSync(bool v) { hungerSync_ = v; }

    // BEFORE engine (protocol 33, HOST only - the world-simulation
    // authority): sample machine-class buildings near the interest centers
    // (~1 Hz) and stream a PKT_PROD row per machine - the first sight of a
    // machine SENDS (the host's state IS the baseline, unlike the symmetric
    // door channel), then change-gated on the quantized fields with a 10 s
    // safety resend (which is also what keeps a join whose own engine
    // drifted converging). Identity: baked hand (keyKind=0) or protocol-27
    // placer key through the build maps (keyKind=1).
    void publishProd(const SyncContext& ctx);

    // BEFORE engine (protocol 33, join side): drain received machine rows;
    // resolve the key (baked hand directly; placer key through ownBuilds_/
    // peerBuilds_), read the local machine, and apply only what actually
    // diverged through the engine's own levers (switchPowerOn / direct
    // amount + farm-float writes; a still-null output buffer is first
    // MATERIALIZED via the native setProductionItem). Per-key seq guard
    // drops stale rows; unresolvable keys skip silently (out-of-interest).
    void applyProd(const SyncContext& ctx);

    // Production machine sync master enable (KENSHICOOP_PROD_SYNC).
    void setProdSync(bool v) { prodSync_ = v; }

    // BEFORE engine (protocol 38, HOST only - the tech-tree authority):
    // sample the Research store's known set ~1 Hz (Research::isKnown over
    // the shared RESEARCH GameData enumeration) and stream one PKT_RESEARCH
    // row per known sid - first sight sends (the host's known set IS the
    // session baseline), then a safety resend covers a lost row / a join
    // whose apply lever needed prerequisites that arrived later.
    void publishResearch(const SyncContext& ctx);

    // BEFORE engine (protocol 38, join side): drain received known-research
    // rows; sids already known locally are skipped (idempotent), the rest
    // apply through Research::startResearch - the exact lever a research-UI
    // click commits (flips isKnown in the same tick, spike 401). Per-sid
    // seq guard drops stale rows.
    void applyResearch(const SyncContext& ctx);

    // Research tech-tree sync master enable (KENSHICOOP_RESEARCH_SYNC).
    void setResearchSync(bool v) { researchSync_ = v; }

    // BEFORE engine (protocol 54, BOTH clients - either may buy): sample the
    // player faction's owned-BUILDING set ~1 Hz and stream one PKT_DEED row per
    // owned hand - first sight sends (the loaded save's owned set IS the shared
    // baseline, so this is near-free), then a safety resend that doubles as the
    // retry for a peer whose copy of the building was not loaded when the row
    // first landed. An un-own row is published ONLY from an observed transition
    // on a building that still resolves locally and reads not-owned: a hand that
    // merely stopped resolving means "unloaded", never "sold", so it stays
    // latched and silent (the protocol 46/47 additive-only rule).
    void publishDeeds(const SyncContext& ctx);

    // BEFORE engine (protocol 54): drain received deed rows and apply each as a
    // PURE STATE WRITE (setFaction + add/removeOwnedObject) - never
    // Building::buyMeCallback, which would debit the cats a second time and be
    // re-published by publishMoneyPool's wallet sampler as a fresh local spend.
    // Per-hand seq guard drops stale rows; the baseline is updated BEFORE the
    // engine write (the echo guard). A hand that does not resolve yet leaves the
    // row unapplied so the safety resend retries it - the one place this channel
    // must NOT behave like the door channel, which drops such a row for good.
    void applyDeeds(const SyncContext& ctx);

    // Property-deed sync master enable (KENSHICOOP_DEED_SYNC).
    void setDeedSync(bool v) { deedSync_ = v; }

    // AFTER engine (protocol 55): announce the container/machine-class fixtures
    // near our interest centers so the peer can pair our hand for each with its
    // own copy. Rows are STATIC (position + template), so this is first-sight
    // plus a slow safety resend - the resend doubles as the retry for a peer
    // whose zone was not loaded when the row first landed. Runs on BOTH sides:
    // the pose path is bidirectional, and protocol 33/34 are host-authored, so
    // each direction needs the other's key space.
    void publishFixtures(const SyncContext& ctx);

    // BEFORE engine (protocol 55): drain received fixture rows and pair each
    // sender hand with the LOCAL hand of the same physical object, matched on
    // position with the template sid and building class as guards. Stores only
    // identity - no gameplay state is written here. An unmatched row records
    // nothing and waits for the safety resend.
    void applyFixtures(const SyncContext& ctx);

    // Runtime-fixture sync master enable (KENSHICOOP_FIXTURE_SYNC).
    void setFixtureSync(bool v) { fixtureSync_ = v; }
    void setProceduralWorld(ProceduralWorldSync* world) { proceduralWorld_=world; }

    // Phase 6c: drive the change-gated SAMPLED channels (faction, doors, placed
    // buildings, placed-building doors, production, research) from one
    // channel-descriptor registry. Replaces the per-channel if-blocks the tick
    // used to inline: the table owns each channel's master enable, direction
    // (symmetric vs host-authoritative), and cadence ORDER (which must match the
    // historical publish sequence). Called once per pre-engine tick with the
    // SyncContext; each row's own body still guards on its enable + gameplay
    // liveness. Money/recruit/squad/stealth/speed/time stay explicit (different
    // cadence positions / patterns).
    void driveSampledChannels(const SyncContext& ctx);

    // Storage/machine container sync (protocol 34, KENSHICOOP_STORE_SYNC):
    // when set (HOST only - host-authoritative world containers), a ~1 Hz
    // census of container-bearing buildings (STORAGE + the machine classes)
    // in the interest spheres auto-registers each as an AUTHORED container,
    // so publishInventories streams it through the existing change-gated
    // hash+settle logic. Session-placed buildings translate to the wire via
    // the protocol-27 build maps (keyKind=1); the receiver resolves back in
    // ingestInv. Layered on invSync (publishInventories is the carrier).
    void setStoreSync(bool v) { storeSync_ = v; }

    // Connect-edge resync (protocol 30, no wire change): called from the
    // game-thread connect drain (processNetEvents) when a peer appears (host
    // on HELLO, join on WELCOME - covers late joins AND quick reconnects).
    // Re-announces every live placed building's PKT_BUILD_PLACE (+ a
    // PKT_BUILD_REMOVE for removed ones; the receiver's session maps dedupe
    // duplicates) and un-latches their STATE rows, then forces an immediate
    // resend pass over every change-gated channel cache by aging lastSendMs
    // on rows EVER SENT (each channel's own safety-resend condition fires on
    // its next sample). Rows never sent stay silent - the shared-save
    // baseline is not traffic. Edge-only caches (weaponCensus_, hostBody_)
    // are deliberately untouched: re-seeding would author phantom edges.
    void onPeerConnected(NetLink& net, u32 ownerId);
    void onPeerDisconnected(GameWorld*,u32 ownerId);
    void retireInventoryPeer(GameWorld*,u32 ownerId);
    void resyncInventoryPeer(GameWorld*,NetLink&,u32 ownerId);
    bool encodeEnvironmentActor(const unsigned int local[5],u32* owner,unsigned int wire[5]) const;
    bool encodeEnvironmentActorAnchor(const unsigned int local[5],u32* owner,unsigned int wire[5]) const;
    bool resolveEnvironmentActor(u32 owner,const unsigned int wire[5],unsigned int local[5]) const;
    void setEnvironmentActorScope(GameWorld*,u64 world,u32 load,bool host,bool live);
    void beginEnvironmentActorBindings();
    bool resolveEnvironmentActorAnchor(const EnvironmentAnchor&,unsigned int localHand[5]);
    bool queryClaimedActor(const unsigned int local[5],u32* owner,unsigned int canonical[5]) const;
    void bindEnvironmentPickups(EnvironmentItemsSync*);
    // Narrow ENV dependency; does not publish ordinary inventory/transfer channels.
    void updateEnvironmentPickups(GameWorld*,NetLink&,bool ordinaryInventorySync);
    void publishInventoryCheckpointAcks(NetLink&,u32 owner);

    // AFTER publishOwned (protocol 20, HOST only - the world-detection
    // authority): for every DRIVEN copy currently in stealth mode, read its
    // whoSeesMeSneaking map and stream a PKT_STEALTH snapshot back to the
    // sneaker's OWNER (~4 Hz while active, change-gated; one final empty
    // snapshot when the sneak ends / the map empties so stale arrows clear).
    void publishStealth(GameWorld* gw, NetLink& net, u32 ownerId);

    // BEFORE engine (protocol 20): drain received detection snapshots; each
    // subject we OWN gets the entries replayed between the LOCAL pair via
    // notifyICanSeeYouSneaking, so the marker arrows render natively on the
    // owner's screen. Never applied to driven copies.
    void applyStealthFeedback(GameWorld* gw, Inbound& in);

    // BEFORE engine (last-write-wins game-speed, runs on BOTH clients):
    //  * detect a LOCAL user speed click and turn it into a request; pause is
    //    an independent flag, not speed 0 in the aggregator;
    //  * join: send PKT_SPEED_REQ (change-gated + 3 s safety resend) and apply
    //    any received PKT_SPEED_SET;
    //  * host: last valid REQ (or host click) becomes effective immediately,
    //    pause last-write-wins separately, no combat 1x cap; broadcast SET
    //    (plus a short debounce so near-simultaneous clicks do not flicker).
    void syncSpeed(GameWorld* gw, Inbound& in, NetLink& net, u32 ownerId, bool isHost);

    // BEFORE engine, AFTER syncSpeed (protocol 25 game-clock sync). Both sides
    // broadcast their absolute in-game clock at ~1 Hz, and both can correct -
    // in the one direction each has room for:
    //  * join: offset = hostHours - localHours, steer timeSlew_ UP to catch up
    //    (proportional, capped at 2x, with a disengage deadband);
    //  * host: lag = localHours - joinHours, steer timeSlew_ DOWN to be caught,
    //    but only while the join has no headroom of its own left (the clock
    //    brake - see syncTime; at the 5x ceiling the join's lever does nothing
    //    and this is the only one that works).
    // Either way the slew is LOCAL: the speed layer's quiet writes apply it on
    // top of the arbitrated consensus, which is what goes on the wire. The slew
    // composes with speed consensus rather than fighting its continuous
    // enforcement; when speedSync is off the channel degrades to offset logging
    // (no lever to compose with).
    void syncTime(GameWorld* gw, Inbound& in, NetLink& net, u32 ownerId, bool isHost);
    // Join-load barrier: pause the host simulation without changing
    // the voted multiplier or the speed sent to the join. A join reports the
    // LOAD_GO id in its clock packet only after the new world is live.
    void setBootstrapHold(bool hold) { bootstrapHold_ = hold; }
    void setReadyLoadId(u32 id) { readyLoadIdOut_ = id; }
    u32 peerReadyLoadId(u32 ownerId) const {
        return ownerId < MAX_PLAYERS ? peerReadyLoadIds_[ownerId] : 0;
    }

    // Game-clock sync master enable (KENSHICOOP_TIME_SYNC).
    void setTimeSync(bool v) { timeSync_ = v; }

    // KENSHICOOP_TIME_BRAKE (default ON): the host half of the correction -
    // slowing its own sim while the join is behind and out of headroom. "0"
    // restores the join-only slew, which is join-catches-up or nothing.
    void setTimeBrake(bool v) { timeBrake_ = v; }

    // Session reset (protocol 32): called on the world-reload edge (gameplay
    // non-live -> live after a mid-session load). The old world is GONE - every
    // raw Character*/RootObject* cache is dangling and every session map
    // (builds, proxies, change-gate baselines, interp buffers) describes a
    // world that no longer exists. Clears all of it back to as-if-freshly-
    // launched state while PRESERVING: the config gates (set* levers), the
    // ownership partition (ownRanks_), and every OUTBOUND sequence counter
    // (facSeqOut_, doorSeqOut_, buildSeqOut_, bdoorSeqOut_, prodSeqOut_,
    // speedSeqOut_, timeSeqOut_, nextEventId_/netId/dropId/pickupId/treatId)
    // - a peer that
    // did NOT reload keeps its per-sender stale-row guards, so restarting a
    // counter would make every new row look stale to it.
    void resetSession();

    // Peer-leave cleanup (Phase 2 crash hardening): called from the transport
    // leave edge when the OTHER player disconnects mid-session (distinct from a
    // world-reload). resetSession() clears proxyByKey_ but never DESTROYS the
    // minted bodies, and the leave handler previously did neither - so after a
    // peer drop the survivor kept its minted proxies standing AND kept driving
    // them off stale maps (the "join crash -> host follow-on crash" chain). This
    // despawns every minted proxy body FIRST (SEH-guarded), then resetSession()
    // to clear the maps that referenced them. Safe if reconnect follows: the new
    // session re-censuses and re-mints from scratch.
    void clearPeerReplicationState(GameWorld* gw);

    // AFTER engine: sample + apply the interpolated pose for every tracked entity.
    void applyTargets(GameWorld* gw);

    // AFTER engine: reconcile each peer-owned container we received a (dirty) snapshot
    // for to its desired contents. Skips containers we own (we author those).
    void applyInventories(GameWorld* gw);

    // AFTER applyTargets: make the region's AUTHOR authoritative for world NPCs.
    // Any nearby NPC the author is NOT streaming this tick is hidden + frozen so
    // our local AI can't run a divergent copy (the standing-on-a-host-seat
    // double / extra-NPC problem). Suppressed NPCs are restored if the author
    // later streams them.
    //
    // Without cellAuth_ the author is always the host, so this stays what it
    // was: a join-only pass judging everything against the host's census. With
    // it on, both sides run it and each skips the cells IT owns - judging your
    // own authored bodies against a peer that never claimed them is exactly the
    // "NPCs vanish as I walk up to them" report.
    void enforceHostAuthority(GameWorld* gw, u32 localId);

    // HOST, ~1 Hz (protocol 36): publish the wide-radius NPC existence census
    // (hands only) so the join can cull local-only ghosts far beyond the
    // positional stream bubble. No-op unless streamNpcs_ and censusRadius_ > 0.
    void publishNpcCensus(GameWorld* gw, NetLink& net, u32 ownerId);

    // JOIN: drain received censuses into the latest-wins existence set
    // (censusHands_) consumed by enforceHostAuthority's wide-radius pass.
    // gw is for the per-row ownership check (see the definition): a census row
    // only speaks for a cell the SENDER owns, judged against OUR map.
    void applyNpcCensus(GameWorld* gw, Inbound& in);

    // Camera hint channel (protocol 43, camera-anchored interest). SYMMETRIC:
    // each side reads its local camera center (engine::cameraCenter), publishes
    // it as a local anchor, ships it to the peer at ~1 Hz (PKT_CAM_HINT,
    // unreliable latest-wins), and drains the peer's into peerCam_/peerCamMs_
    // for engine::setPeerCamHint. Was join -> host only until the attention
    // gate: dormancy is a predicate both clients must agree on, so neither
    // camera can stay private.
    void syncCamHint(GameWorld* gw, Inbound& in, NetLink& net, u32 ownerId);

    // KENSHICOOP_CENSUS_RADIUS: wide-radius existence culling reach (units);
    // <= 0 disables the census channel on both sides.
    void setCensusRadius(float r) { censusRadius_ = r; }

    // KENSHICOOP_SPAWN_MINT_RADIUS (2026-07-11 "NPCs spawn on top of the join
    // player" fix): how far from our own squad a census-missing host NPC may
    // be PROXY-MINTED. The census-missing scan asks about every census hand
    // with no local body; the host's reply carries the authoritative position
    // and the mint happens only inside this radius (the duplicate guard: a
    // baked NPC in a loaded block always resolves, so a resolve-fail inside
    // render range is a genuine host runtime spawn). <= 0 restores the legacy
    // stream-bubble-only minting.
    void setSpawnMintRadius(float r) { spawnMintRadius_ = r; }

    // KENSHICOOP_ADOPT_RADIUS (zone-load population parity, 2026-08-06): how far
    // from a census row's position the join looks for one of its OWN bodies of the
    // same template+faction to BIND to that row, rather than minting a proxy next
    // to it. Zone-generated town population is the case: both engines create it
    // from the same spawn points when the zone streams in, with different engine
    // hands, so nothing resolves by hand and the pre-adoption code built a second
    // town on top of the first and hid the first. <= 0 restores that behaviour.
    void setAdoptRadius(float r) { adoptRadius_ = r; }

    // KENSHICOOP_CENSUS_PARK (v38 pack-hidden fix): how far a census-PRESENT
    // local copy may drift from the host's census position before the join
    // parks it back onto the host's spot. <= 0 disables parking (existence-
    // only census, the v37 behavior).
    void setCensusParkDist(float d) { censusParkDist_ = d; }

    // KENSHICOOP_CENSUS_WALK: the ceiling of the band in which a diverged
    // census-band body is WALKED back onto the host's position instead of
    // teleported there. <= 0 disables the walk and restores teleport-only
    // correction at every distance.
    void setCensusWalkDist(float d) { censusWalkDist_ = d; }

    // KENSHICOOP_CENSUS_FREEZE_AI (default ON): the join freezes the local AI
    // of a census-band body (census-present, unstreamed) that DIVERGES past
    // censusParkDist_ - the position park teleports it back, but its local AI
    // kept re-deciding to flee/fight, so a captive/working slave ran and
    // aggroed the join's guards while the host had it working. Divergence-
    // gated: well-tracking census NPCs never trip it and keep their local AI.
    void setCensusFreezeAi(bool v) { censusFreezeAi_ = v; }

    // KENSHICOOP_ATTENTION_RADIUS (attention-gated reconciliation): how close
    // an interest anchor must be to a body before the two worlds are
    // reconciled there. <= 0 disables the gate - everything counts as
    // observed, which is exactly the pre-gate behaviour.
    void setAttentionRadius(float r) { attentionRadius_ = r; }

    // travel_parity worldstate rows: when enabled, both sides dump one
    // "SCENARIO WNPC hand=.. pos=.. cls=.. name=.." row per enumerated world
    // NPC every ~5 s - the host from its census walk (cls=host), the join
    // from the existence audit with each NPC's authority class (drv/cen/hid/
    // ghost) - so Test-TravelParity can cross-compare the two worlds while
    // the players travel. Off by default (log volume).
    void setAuditRows(bool on) { auditRows_ = on; }

    // Jail put-to-work desync spike (KENSHICOOP_JAIL_PROBE, read-only): emit
    // correlated [jail] STATE traces for captive bodies - the owned PC in
    // publishOwned (side=own) and each driven copy in applyTargets (side=drv)
    // - so the brief cage-exit/re-cage twitch can be pinned. Off by default.
    void setJailProbe(bool on) { jailProbe_ = on; }

    // Phase A jail-observe (KENSHICOOP_JAIL_OBSERVE, read-only): on the host,
    // stop driving/suspending/self-healing a peer-owned captive so the host's
    // local sim runs it unopposed, and log its trajectory ([jail] OBSERVE) to
    // classify the guard's "put to work" intent (relocate vs walk-round). Off
    // by default; a spike lever, never shipped on.
    void setJailObserve(bool on) { jailObserve_ = on; }

    unsigned int targetCount() const { return (unsigned int)targets_.size(); }

    // Stage 2 smoothness oracle: emit a "SCENARIO SMOOTH ..." summary describing
    // how often the driven body moved per frame while its source was in motion.
    // Per-frame interpolation avoids the gaps from raw snapshot stepping.
    void logSmoothSummary();

private:
    struct Key {
        u32 t, c, cs, i, s;
        bool operator==(const Key& o) const {
            return t == o.t && c == o.c && cs == o.cs && i == o.i && s == o.s;
        }
        bool operator<(const Key& o) const {
            if (t != o.t) return t < o.t;
            if (c != o.c) return c < o.c;
            if (cs != o.cs) return cs < o.cs;
            if (i != o.i) return i < o.i;
            return s < o.s;
        }
    };
    static Key keyOf(const EntityState& e) {
        Key k; k.t = e.hType; k.c = e.hContainer; k.cs = e.hContainerSerial;
        k.i = e.hIndex; k.s = e.hSerial; return k;
    }

    struct Driven {
        EntityInterp interp;
        bool         fresh;          // host streamed a non-stale sample this tick
        bool         haveActual;     // lx/ly/lz hold a valid previous actual pos
        float        lx, ly, lz;     // last actual (rendered) position
        bool         parked;         // settled at rest (avoid re-halting the clip)
        bool         haveDest;       // dx/dy/dz hold a previously issued destination
        float        dx, dy, dz;     // last issued walk destination
        bool         walkHalted;     // the outstanding order was cancelled on arrival (one-shot,
                                     //   re-armed by the next real walkTo) - see the walk branch
        unsigned int walkStallF;     // consecutive frames the ordered body advanced ~nothing
        bool         suppressed;     // NPC pulled off the local AI update list
        unsigned long lastSeenMs;    // last ingest for this hand (stale-entry pruning)
        u32          streamOwner;     // authenticated sender of the latest actor stream
        // Stage 5 rest-pose reproduction.
        u16          issuedTask;     // task we last committed (TASK_NONE = none)
        Key          issuedPoseSubject; // full subject of the committed pose, not task alone
        u32          issuedPoseOwner; // subject hands are scoped to accepted stream author
        bool         taskApplied;    // a fixture-resolved pose is currently held
        bool         taskBad;        // task not reproducible here (fixture missing/drift)
        unsigned long taskTick;      // when the task was issued (drift grace timer)
        unsigned int taskRetries;    // far-fixture (r=3) attempts (interp-lag retry)
        bool         fixtureXlateLogged; // one [pose] fixture-xlate line per body
        unsigned long poseObserveTick;
        unsigned long taskNoneTick;  // first tick of the current sustained host->NONE
                                     //   streak (0 = not in one); after TASK_CLEAR_MS
                                     //   of continuous NONE the held pose is released
                                     //   (debounced job-removal detector - mirrors
                                     //   carryNoSeeTick/furnNoSeeTick)
        bool         detached;       // I9: detached from town-AI (separateIntoMyOwnSquad) once
        bool         downApplied;     // Stage 2: body is currently held in ragdoll (host says down)
        unsigned long visFollowMs;    // after carry/drop: teleportVisual with applyRaw until this
        bool         koLatched;       // a reliable EVT_KNOCKOUT pinned this body down
        bool         deathLatched;    // a reliable EVT_DEATH pinned this body down PERMANENTLY
        bool         carriedDown;     // a KO'd passenger, remembered ACROSS the drop. Leaving a
                                      //   shoulder is a physical transient: the body detaches and
                                      //   falls for a few frames before the engine re-flags it
                                      //   down, and the streamed sample can be mid-transient too,
                                      //   so neither side reads down on the release tick. This
                                      //   bridges that hole - see the carried carve-out.
        bool         combatArmed;     // Stage 3c: a melee-attack order is currently issued
        unsigned long combatTick;     // when the attack order was (re-)issued (re-arm throttle)
        unsigned int combatOrders;    // orders issued this combat episode (re-issue backoff)
        u32          combatTgtIdx;    // target hand (index/serial) of the last issued order,
        u32          combatTgtSer;    //   so a host-side retarget re-issues immediately
        unsigned long combatSeenTick; // last tick the host stream reported combat (the
                                      //   disarm DEBOUNCE: a 1-batch gap must not reset the AI)
        unsigned long combatSnapTick; // last hard snap (cooldown; a failed teleport must not
                                      //   re-fire every frame - walk-converge between snaps)
        unsigned long combatSnapCount;// cumulative combat hard-snaps on this hand (Phase 1 warp
                                      //   diagnosis): a body that keeps snapping is PERSISTENTLY
                                      //   divergent (wrong target / wrong place), not occasionally
                                      //   churning - surfaced as n= in the [combat] snap line and
                                      //   as maxPersist in the [combat] stats rollup
        unsigned long combatOverTick; // Phase 1 hysteresis (2026-07-16 smoothness pass): first
                                      //   tick the drift went OVER the snap band this spell
                                      //   (0 = under). A copy only INSTANT-teleports after the
                                      //   drift PERSISTS COMBAT_CONVERGE_MS on a moving source;
                                      //   a momentary interp/footwork spike fast-slides back
                                      //   instead of warping
        unsigned long npcSnapTick;    // locomotion-path hard snap cooldown (Phase 2): a far
                                      //   NPC whose teleport can't stick (seat AI, unloaded
                                      //   terrain) walk-converges between snaps instead of
                                      //   teleporting every frame
        // Last local carry (driven CARRIER): sweepCarries still names the
        // passenger if the carrier Character* is already gone on peer leave.
        bool         hadCarry;
        unsigned int lastCarried[5];
        bool         goalsCleared;    // rest-entry AI-goal clear done (once per rest episode;
                                      // re-cleared only after the body genuinely moves again)
        // Step 4 divergence-gated authority (world NPCs, behind gateAuthority_):
        bool         trusted;         // local AI agreed long enough -> not driven/suspended
        unsigned int agreeStreak;     // consecutive agreeing+in-position samples
        // Carried-body sync (protocol 18):
        unsigned long carryHealTick;  // last self-heal pickup attempt (throttle)
        unsigned long carryNoSeeTick; // first tick a locally-carrying copy's stream
                                      //   stopped reporting TASK_CARRY_BODY (the
                                      //   debounced host-side-drop detector)
        // A reliable DROP supersedes delayed carry samples for this exact body.
        // Only a later reliable PICKUP can start that carry lifecycle again.
        u32 carryReleaseOwner;
        unsigned int carryReleasedBody[5];
        // Furniture occupancy sync (protocol 19):
        unsigned long furnHealTick;   // last self-heal enter attempt (throttle)
        unsigned long furnNoSeeTick;  // first tick a locally-occupying copy's stream
                                      //   stopped reporting the occupancy bit (the
                                      //   debounced owner-side-exit detector)
        // Third-party placement (protocol 36): last time the host authored a
        // PEER-ENTER for this peer-owned driven body (re-author throttle).
        unsigned long furnPeerTick;
        // Chained/pole prisoner (protocol 41): the OWNER hand last seen for this
        // body while it was locally chained, so a lost/late reliable ENTER (or
        // an AI break-out) can be self-healed by re-applying setChainedMode -
        // the continuous BODY_CHAINED bit carries no owner (unlike a cage, whose
        // building the self-heal re-finds by name near the streamed position).
        unsigned int  chainOwner[5];
        bool          haveChainOwner;
        // Phase 6b (protocol 42): last non-owner unlock-guard re-assert attempt
        // (throttle). A caged prisoner (streamKind=2) is also shackled, but the
        // furniture kind priority hides the chained state from the occupancy
        // self-heal; this guard re-asserts setChainedMode independently so a peer
        // PC's local lockpick can't leave the owner's prisoner unlocked on the peer.
        unsigned long chainHealTick;
        // Stealth sync (protocol 20):
        unsigned long sneakTick;      // last setStealthMode apply (mode-flap throttle)
        // Prone posture sync (protocol 53):
        unsigned long proneTick;      // last setProneState apply (posture-flap throttle)
        bool          crawlDrive;     // in the kinematic crawl regime (regime-edge log)
        // Velocity-aware snap gate (2026-07-11): slow-decaying peak of the
        // source's wall-clock speed. The instantaneous 2-sample estimate
        // collapses to ~0 the moment the source halts, deflating the snap
        // gate while the driven body is still converging on the stop point.
        float        velPeak;
        // Walk/rest debounce (2026-07-11 choppiness fix): last tick a sample
        // showed genuine translation; the walking verdict holds for a fixed
        // time after it so mid-walk velocity dips can't flap the classifier.
        unsigned long moveSeenMs;
        // The classifier's previous verdict, so genuine walk->rest
        // transitions can be counted (restFlipNpc_) as a flap-rate signal.
        bool         wasMoving;
        // March attribution: when this body last ENTERED the rest branch, and
        // which branch it took last frame (so the entry edge can be detected).
        unsigned long restEnterMs;
        bool         walkBranchPrev;
        // Per-hand smoothness attribution (Phase 2 diagnosis): cumulative
        // active/zero-step frames this body contributed to the oracle, so a
        // zeroFrac regression can name its worst offenders in the stat line.
        unsigned long zeroF;
        unsigned long activeF;
        unsigned long advMs;   // last tick this body actually advanced (zeroFrac audit)
        // Motion-onset attribution (2026-08-10). The oracle's "source moving"
        // test is the INSTANTANEOUS stream velocity, so a body whose velocity
        // hovers near NPC_MOVE_VEL enters and leaves the scored population
        // repeatedly, and every re-entry is a fresh onset the join's render has
        // not caught up to yet. These two fields edge-detect that so the zero
        // frames can be bucketed by age-since-onset and the hypothesis tested.
        // Reported only - nothing here changes what is scored.
        bool          oracleActivePrev;
        unsigned long oracleOnsetMs;
        int          prevInterpMode; // last tick's EntityInterp::lastMode(). lastMode is a
                                     //   STICKY classification of the newest sample, not an
                                     //   event: it keeps reading SM_SEG_SNAP for every frame
                                     //   after a source teleport until a new sample lands.
                                     //   Anything that must happen ONCE per teleport has to
                                     //   edge-detect against this (a cooldown-exempt combat
                                     //   snap keyed on the level fired 67x at drift 0.0).
        // Last tick this body's stream cadence classified MID-tier. A body
        // that just handed off mid -> near (raid walking into the full-rate
        // bubble) may owe one large reconciliation snap for divergence
        // accrued under sparse mid coverage - classed to the mid ledger
        // (like young-ring coverage snaps), not steady-state near tracking.
        unsigned long midSeenMs;
        Driven() : fresh(false), haveActual(false), lx(0), ly(0), lz(0), parked(false),
                   haveDest(false), dx(0), dy(0), dz(0), walkHalted(false), walkStallF(0),
                   suppressed(false), lastSeenMs(0), streamOwner(OWNER_ID_ALL),
                   issuedTask(TASK_NONE), issuedPoseOwner(OWNER_ID_ALL), taskApplied(false), taskBad(false),
                   taskTick(0), taskRetries(0), fixtureXlateLogged(false), poseObserveTick(0),
                   taskNoneTick(0), detached(false), downApplied(false),
                   visFollowMs(0),
                   koLatched(false), deathLatched(false), carriedDown(false),
                   combatArmed(false), combatTick(0), combatOrders(0),
                   combatTgtIdx(0), combatTgtSer(0),
                   combatSeenTick(0), combatSnapTick(0), combatSnapCount(0),
                   combatOverTick(0), npcSnapTick(0), hadCarry(false),
                   goalsCleared(false),
                   trusted(false), agreeStreak(0),
                   carryHealTick(0), carryNoSeeTick(0), carryReleaseOwner(OWNER_ID_ALL),
                   furnHealTick(0), furnNoSeeTick(0), furnPeerTick(0),
                   haveChainOwner(false), chainHealTick(0),
                   sneakTick(0), proneTick(0), crawlDrive(false),
                   velPeak(0.0f), moveSeenMs(0), wasMoving(false),
                   restEnterMs(0), walkBranchPrev(false),
                   zeroF(0), activeF(0), advMs(0),
                   oracleActivePrev(false), oracleOnsetMs(0),
                   prevInterpMode(-1), midSeenMs(0) {
            chainOwner[0] = chainOwner[1] = chainOwner[2] = chainOwner[3] = chainOwner[4] = 0;
            lastCarried[0] = lastCarried[1] = lastCarried[2] = lastCarried[3] = lastCarried[4] = 0;
            memset(carryReleasedBody, 0, sizeof(carryReleasedBody));
            issuedPoseSubject.t = issuedPoseSubject.c = issuedPoseSubject.cs =
                issuedPoseSubject.i = issuedPoseSubject.s = 0;
        }
    };

    // Reproduce the host's rest pose on a driven body: if it carries a task whose
    // fixture resolves locally, commit it ONCE (seated/idle at the same object);
    // otherwise quiet the AI and park at the host transform. Drift-guarded; re-arms
    // when the host task changes. Used by both the NPC and squad at-rest branches.
    // isSquad: player-squad members are NEVER town-AI-detached (the detach
    // re-containers the body OUT of its squad tab - a new hand - which breaks
    // every hand-keyed protocol on a squad member; observed on bed_pose).
    void applyRest(GameWorld* gw, Character* c, Driven& d, const EntityState& out,
                   bool haveActual, float ax, float ay, float az, unsigned long now,
                   bool isSquad);

    // Drive-tick epilogue (Phase 7 Workstream C): the self-contained post-loop
    // passes split out of applyTargets. Each reads/writes only Replicator members
    // and the tick clock (`now`) - never any per-body loop local - so the split is
    // behavior/byte identical. Called in order at the tail of applyTargets.
    //   * prune the recently-driven grace map (drivenSeen_/canonicalOf_);
    void pruneDriveGrace(unsigned long now);
    //   * emit the ~3-5 s throttled telemetry rollups
    //     ([ai]/[interp]/worstZero/[combat]/[trust] - the oracle stat lines);
    void logDriveTelemetry(unsigned long now);
    //   * age out long-stale targets_ entries (reliable-event latches preserved).
    void ageOutStaleTargets(unsigned long now);

    std::map<Key, Driven> targets_;
    // Drain consumers refresh admitted domains from the ingress snapshot;
    // neither an old local deque nor a cached row may revive a retired source.
    SourceCapture actorSources_[MAX_PLAYERS];
    void refreshActorSources(Inbound& in);
    bool currentActorSource(const SourceCapture& source) const;
    void retireActorSource(u32 owner, bool all);
    bool actorPositionSource(GameWorld* gw, const Key& k,
                             const SourceCapture& source, float x, float z) const;
    bool commitActorPosition(const Key& k, const SourceCapture& source);
    // Host side: last bodyState we published per owned entity (+ when it was last
    // captured, so long-gone entities age out), so we can emit a reliable event on
    // the rising/falling edge (KO/death/revive) exactly once.
    struct HostBody {
        u16 bs; unsigned long seenMs;
        // Carried-body sync (protocol 18): last published carry relationship of
        // an OWNED member, so publishOwned can emit the reliable pickup/drop
        // edge exactly once per transition. carried = the carried body's hand
        // (readObjectHand layout), meaningful only while carrying.
        bool carrying; unsigned int carried[5];
        // Furniture occupancy (protocol 19): last published occupancy of this
        // entity (0 none / 1 bed / 2 cage) + the furniture's hand (captured
        // from the local Character on the ENTER edge), so publishOwned can
        // emit the reliable enter/exit edge exactly once per transition and
        // still name the furniture on EXIT.
        int furnKind; unsigned int furn[5];
        HostBody() : bs(0), seenMs(0), carrying(false), furnKind(0) {
            carried[0] = carried[1] = carried[2] = carried[3] = carried[4] = 0;
            furn[0] = furn[1] = furn[2] = furn[3] = furn[4] = 0;
        }
    };
    std::map<Key, HostBody> hostBody_;
    // Host side: who is attacking whom (victim key -> {attacker key, lastSeenMs}), built
    // from the combat intents in the captured set (task==TASK_COMBAT_MELEE, subject =
    // the target). STICKY with a recency window: the attacker drops its target the instant
    // the victim falls, so the down/death edge would otherwise see no current attacker -
    // we keep the last attacker for ATTR_WINDOW_MS and stamp it as the event's ACTOR
    // (causality: "downed BY"), so combat KO/death events carry who-did-it.
    std::map<Key, std::pair<Key, unsigned long> > attackerOf_;
    // Capture-side combat telemetry: last "[combat] CAP" emit per OWNED hand
    // (throttle). Records what this client SENDS on the wire - the missing
    // half of the audit trail for join-initiated fights.
    std::map<Key, unsigned long> combatCapMs_;
    // Same throttle for the "[build] POSE-CAP xlate" line, keyed by wire site key.
    std::map<Key, unsigned long> buildPoseCapMs_;
    // Apply-side twin of the above: throttle for "[combat] APPLY xlate", keyed by
    // the WIRE hand of the attack target we rewrote to a local hand.
    std::map<Key, unsigned long> combatTgtXlateMs_;
    u32                   nextEventId_;
    // Stage 6: world NPCs we've hidden+frozen on the join because the host isn't
    // streaming them. Keyed by hand so we restore the exact body when it re-enters
    // the host's streamed set.
    std::map<Key, Character*> suppressed_;
    // Phase 2 (runtime-spawn sync): last time the suppressed set was re-hidden.
    // The engine can undo a one-shot hide on its own (ambush dialog/combat
    // re-tasks the body, zone streaming re-adds it to the update list), so the
    // hide is re-asserted on a ~2 s cadence while the hand stays unstreamed.
    // Lifetime guard (2026-07-11 join crash, dump: SensoryData::periodicUpdate
    // walking a freed body during zone streaming with 93 suppressed wildlife
    // booked): the ENGINE owns every suppressed body and is free to despawn it
    // at any time. The re-assert pass re-resolves each entry's hand FIRST; a
    // null/different resolution means the stored Character* is stale, and the
    // entry (plus its marker/counters) is pruned without touching the pointer.
    unsigned long authReassertMs_;
    unsigned long authPruned_;      // stale suppressed entries dropped (despawned bodies)
    // Bodies applyTargets actually drove this tick, by POINTER: a combat-driven
    // world NPC is detached into its own squad (container changes), so its local
    // enumeration key no longer matches the host's streamed key - the hand-keyed
    // `keep` set can't recognise it and enforceHostAuthority would hide+freeze a
    // body mid-fight. Pointer identity survives the re-containering.
    std::set<Character*>      drivenChars_;
    // Recently-driven grace (Phase 2 mid-band tier): last tick each body was
    // driven. drivenChars_ is per-tick, but a mid-tier body's samples arrive
    // on the round-robin cadence and a rotation hiccup empties its interp for
    // a beat - the wide authority pass must not judge it as unstreamed during
    // such a gap (run 20260712_103044: driven bodies culled mid-drive, then
    // restored by the reassert pass's driven exemption, 6 churn cycles per
    // hand). Pointers are compared, never dereferenced; timestamp-pruned.
    std::map<Character*, unsigned long> drivenSeen_;
    // Reverse identity map for CAPTURE translation (join-initiated town combat,
    // run 20260712_180913): body pointer -> the canonical key the PEER streams
    // it under. A driven body's LOCAL hand can diverge from its wire identity
    // (the engine separateIntoMyOwnSquad's a town NPC into a fresh local
    // container when a fight starts; minted proxies never had the peer's hand
    // at all), so a captured combat intent's SUBJECT must be published under
    // the canonical key or the peer's applyCombat can't resolve the target
    // (r=1 forever - the fight only renders on the attacker's client).
    // Refilled every drive tick; pruned alongside drivenSeen_.
    std::map<Character*, Key> canonicalOf_;
    struct EnvironmentActorBinding {
        EnvironmentAnchor anchor;
        Key local;
        u32 epoch;
        bool ambiguous;
    };
    std::map<Key,EnvironmentActorBinding> environmentActorBindings_;
    struct EnvironmentPickupActorBinding {
        EnvironmentAnchor anchor;
        Key local;
        unsigned generation;
    };
    std::map<Key,EnvironmentPickupActorBinding> environmentPickupActorBindings_;
    struct EnvironmentActorCheckpointImage {
        u32 revision;
        unsigned generation;
        std::vector<InvItemEntry> items;
        inventory_transaction::EnvironmentCheckpointPrecedence precedence;
        EnvironmentActorCheckpointImage():revision(0),generation(0) {}
    };
    std::map<Key,EnvironmentActorCheckpointImage> environmentActorCheckpointImages_;
    u32 environmentActorEpoch_;
    GameWorld* environmentActorWorld_;
    u64 environmentActorWorldToken_;
    u32 environmentActorLoad_;
    bool environmentActorHost_;
    // Last LOCAL hand reported for each wire key, so the [rekey] translation
    // line is emitted on change rather than every drive tick.
    std::map<Key, Key>        rekeyLogged_;
    // Step-5 hysteresis: consecutive-frame counters per hand so a brief stream
    // hiccup doesn't suppress (needs ~1 s unstreamed) and a boundary NPC doesn't
    // flicker back (needs ~2 s streamed dwell to restore). Spike 18: the hard
    // interest edge had no dwell band, so boundary patrollers churned.
    struct AuthCount { unsigned int unstreamed; unsigned int streamed;
                       AuthCount() : unstreamed(0), streamed(0) {} };
    std::map<Key, AuthCount>  authCount_;
    unsigned long             authSuppresses_; // churn counters (split_interest metric)
    unsigned long             authRestores_;
    // NPC existence census (protocol 36): the host's 1 Hz wide-radius hand
    // list. On the join, censusHands_ is the latest received existence set and
    // censusRecvMs_ its arrival time - enforceHostAuthority culls local NPCs
    // OUTSIDE the stream bubble that are absent from it (with the same
    // hysteresis), but only while the census is FRESH (staleness disables
    // wide culling rather than mass-suppressing on a silent host).
    float                     censusRadius_;  // 0 = census disabled
    unsigned long             censusSendMs_;  // host: last census publish
    unsigned long             censusRecvMs_;  // join: last census arrival
    // Camera hint channel (protocol 43): join sends its camera center at
    // ~1 Hz; the host keeps the latest hint + arrival stamp (stale hints are
    // dropped from the anchor set rather than pinning interest forever).
    unsigned long             camHintSendMs_; // join: last hint send
    float                     peerCam_[3];    // host: latest peer camera center
    unsigned long             peerCamMs_;     // host: its arrival time (0 = none)
    std::set<Key>             censusHands_;   // join: latest existence set
    NpcCensusLedger<InboundNpcCensus> npcCensusLedger_;
    // Whose claim censusHands_ is. Under presence authority a census only
    // speaks for the cells its sender owns, so enforcement has to know who
    // sent it. Defaults to the host, which is who it always was.
    u32                       censusOwner_;
    unsigned long             censusCulls_;   // join: wide-radius suppress count
    // Rows dropped because OUR map does not put the sender's cell in the
    // sender's hands. A steady nonzero here is the two maps disagreeing, which
    // is the condition the 2026-08-08 dual drive needed.
    unsigned long             censusOffCell_;
    // Echo yields: world NPCs the join could have authored but left to the host
    // because the host was already streaming that hand. See the echo guard in
    // publishOwned. Non-zero means the join stopped feeding a body's own state
    // back to the client that owns it.
    unsigned long             cellYields_;
    std::set<Key>             cellYieldLogged_;   // one [cell] yield line per hand
    // Our own owner id, latched by publishOwned (which is handed it every frame
    // and runs before applyTargets in the tick). The drive path needs to know
    // whether it is the host to apply the host half of the tie-break, and has no
    // NetLink of its own to ask. 0xFFFFFFFF until the first publish, which keeps
    // the guard inert rather than letting a join mistake itself for the host.
    u32                       localId_;
    // Peer samples the host declined because the body stands in a cell the host
    // authors - the host half of the tie-break. Pairs with cellYields_, which
    // counts the join half.
    unsigned long             hostDriveRefusals_;
    // How long a peer sample keeps a hand "theirs" for the echo guard.
    // This grace period is independent of the snapshot send interval: packet
    // loss must not hand the body back and forth, while a peer that falls
    // silent must eventually release authorship.
    enum { PEER_STREAM_FRESH_MS = 1000 };
    // Phase 0.5 census diagnostics (2026-08-02 field report: "join sees local
    // NPCs the host does not, worsening over long travel"). Four mechanisms in
    // this file can produce that symptom and the logs could not tell them
    // apart: the enumerations truncate silently at their caps, the wide pass
    // switches OFF entirely on a stale census, and anything past censusRadius_
    // is never enumerated so it cannot even be counted as a ghost. These feed
    // the appended fields on the 5 s [audit] exist line.
    bool                      censusPubTrunc_;   // host: last publish hit NPC_CENSUS_MAX
    bool                      censusFreshPrev_;  // join: freshness at the last sample
    unsigned long             censusFreshChkMs_; // join: when we last sampled it
    unsigned long             censusStaleMs_;    // join: cumulative stale time
    unsigned long             censusStaleEdges_; // join: fresh -> stale transitions
    unsigned long             proxyDriftLogMs_;  // join: last [proxy] drift sample sweep
    // Phase 2 mid-band streaming tier (HOST): census-walk NPCs OUTSIDE the
    // ~200/260 u stream bubble, nearest-first, refreshed at the 1 Hz census
    // cadence. publishOwned round-robins a small slice every 50 ms, independently
    // of the full-rate snapshot sender. Between census beats a far NPC keeps
    // receiving real positions instead of freezing under divergent local AI (the
    // "zombie NPC" report). Keys only (no Character*): each publish resolves
    // the hand fresh, so a despawn between census walks degrades to a skip.
    struct MidBandEntry {
        Key k; float dist;
        bool operator<(const MidBandEntry& o) const { return dist < o.dist; }
    };
    std::vector<MidBandEntry> midBand_;
    // Current mid-band actors that have emitted a real pose. Keep native NONE
    // on the same quota stream until band exit; bounded by MID_BAND_MAX.
    std::set<Key>              midPoseActors_;
    unsigned int              midCursor_;  // start of the CURRENT slice
    unsigned long             midSliceMs_; // last slice advance; 50 ms selection budget
    unsigned int              midFastPromoted_; // mid bodies streamed at the full
                                           // near-band rate last tick because they
                                           // were RUNNING (see the promotion pass)
    // v38 census position parking (pack-hidden investigation, 2026-07-11):
    // the host position per census row. A census-PRESENT NPC is exempt from
    // culling, but its two locally-simulated copies can wander arbitrarily
    // far apart - the join saw a pack somewhere the host's copy wasn't.
    // enforceHostAuthority parks a local copy that diverged past
    // censusParkDist_ back onto the host's spot (0 disables).
    struct CensusPos { float x, y, z; SourceCapture source; };
    std::map<Key, CensusPos>  censusPos_;     // join: host pos per census row
    std::map<Key, CensusPos>  proxyDriftPrev_; // join: census pos at the last [proxy]
                                              //   drift sweep (owner-motion estimate)
    float                     censusParkDist_;
    unsigned long             censusParks_;   // join: divergence-park count
    std::map<Key, unsigned long> parkMs_;     // join: per-key park cooldown
    // Previous rows stay in their actual author's namespace. The merged
    // position selects a source author; only that author's clock measures pace.
    typedef std::pair<u32, Key> CensusSourceKey;
    std::map<CensusSourceKey, CensusPos> censusPrev_;
    std::map<Key, u32> censusSource_;
    // Per-key state for the two ways a census row can correct its local body:
    // the walk that converges it, and the teleport of last resort.
    //
    // px/pz/fails are the futile-park detector. engine::park reports that it
    // WROTE the transform, not that the body stayed there, so a correction the
    // engine undoes (a height the local collision re-grounds, a fixture that
    // re-anchors) is indistinguishable from one that worked until the next
    // tick's position is read back - and a body standing exactly where we last
    // teleported it did not get there by walking.
    //
    // dx/dz/haveDest throttle the walk order (re-issuing a destination every
    // frame restarts the path and renders as stutter), and walkMs tells the
    // divergence freeze that this body is under a walk order it must not halt.
    struct CensusFix {
        CensusFix() : px(0), pz(0), fails(0), haveDest(false),
                      dx(0), dz(0), walkMs(0) {}
        float         px, pz;
        unsigned int  fails;
        bool          haveDest;
        float         dx, dz;
        unsigned long walkMs;
    };
    std::map<Key, CensusFix>  censusFix_;
    float                     censusWalkDist_; // walk-converge band ceiling
    unsigned long             censusWalks_;    // join: walk-converge orders issued
    // Census-band AI freeze (KENSHICOOP_CENSUS_FREEZE_AI): join-side flag +
    // per-key last-diverge tick. A census-band body that drifts past
    // censusParkDist_ is added here and AI-suspended; the hold (~5 s) keeps it
    // quiesced after the park zeroes its drift, then re-checks (release if it
    // settled, re-freeze if it diverges again).
    bool                      censusFreezeAi_;
    std::map<Key, unsigned long> censusFrozen_; // join: per-key freeze-hold tick
    // Attention gate (KENSHICOOP_ATTENTION_RADIUS). Reconciliation follows
    // attention: a body no interest anchor is within attentionRadius_ of is
    // DORMANT, and neither side speaks for it - the host omits it from the
    // census, the join never suppresses it for being census-absent. Anchors
    // are the same four interestCenters both clients compute (both tab
    // leaders, own camera, peer camera hint), so the two sides evaluate the
    // predicate on near-identical inputs. attnObs_ carries the per-hand
    // hysteresis bit; both roles use it, pruned against each tick's
    // enumeration.
    float                     attentionRadius_; // 0 = gate off (all observed)
    std::map<Key, bool>       attnObs_;         // per-hand observed latch
    // The publish-side latch, for the same predicate asked about the PEER.
    // Separate from attnObs_ because two predicates over one latch would fight
    // each other's hysteresis every tick.
    std::map<Key, bool>       attnObsPeer_;

    // --- Presence authority (protocol 49) --------------------------------
    // WHO authors a region, as opposed to WHEN it is reconciled. Attention is
    // distance-shaped because it models what a player can see; authority is
    // CELL-shaped because it needs an exhaustive, mutually exclusive partition.
    // Two owners means two clients drive the same body and zero owners means
    // nobody authors it, and "whoever is closest wins" compares two continuous
    // values derived from drifting inputs (interp error, tick skew, a camera
    // hint up to 3 s old) - near the midpoint that comparison flips
    // independently on each side. A discrete label has no such window, and a
    // published claim needs a small enumerable token to key a map on anyway.
    bool cellAuth_;   // off => authorityFor is always the host (fail-open)
    // Co-location collapse: while the squads stand together, hand every cell to
    // the host. See claimsCoLocated() for why the split stops paying when both
    // clients already have the same bodies loaded.
    bool cellCollapse_;
    // The resolved verdict, recomputed by rebuildClaimedCells whenever a claim
    // moves. Stored rather than derived per query because authorityFor is on the
    // hot path and, more importantly, because every reader must see the SAME
    // verdict within a tick.
    bool collapsed_;
    struct CellClaim {
        int          cx, cz;
        u32          seq;
        unsigned long recvMs;
    };
    // (ownerId, tabRank) -> that slot's current claim. A tab walking into a new
    // cell supersedes its own claim, which is why there is no release message.
    std::map<std::pair<u32, u32>, CellClaim> claimSlots_;
    // Derived from claimSlots_ every time one changes: cell -> owning player.
    // Host wins a contested cell (two tabs in one cell is the players standing
    // together, where host-wins is the right answer anyway).
    std::map<std::pair<int, int>, u32> claimedCells_;
    // Cells that have EVER been claimed, and by whom last. A claim is a tab's
    // current position, so a tab walking out of a town drops that cell out of
    // claimedCells_ entirely - and an unclaimed cell fail-opens to the host.
    // That turns "the join walked out of its own town" into "the host abruptly
    // authors that town", over bodies the host had spent the last half-minute
    // driving from the join's stream. Measured 2026-08-03: the join's tab left
    // cell 21,32, the map went {21,31=join, 21,33=host} with 21,32 unowned, and
    // the host faulted 241 ms later. Authorship follows PRESENCE, and the last
    // client present is still the better author of a region neither is standing
    // in, so a vacated cell keeps its owner until somebody else claims it.
    // Fail-open to host survives for cells nobody has ever been to.
    //
    // This is LOCAL HISTORY, which is a real hazard for a value both sides must
    // agree on: our own claim lands in claimSlots_ the instant we send it while
    // the peer's arrives a round trip later, so a tab that enters a cell and
    // leaves inside that window leaves the two maps permanently disagreeing.
    // Replacing it with a neighbourhood radius over the live claim map was tried
    // on 2026-08-08 (run 134911) and is much worse: derived ownership reaches
    // every cell near a claim, so the host went from authoring 9 unclaimed rows
    // a tick to 37, the join went to zero, and the boundary between the two
    // territories then MOVED with every claim - dual_drive went from 0 shared
    // hands to 14, with one body held by both sides for 51 s. A stale entry is
    // one cell wrong; a moving midline is wrong across the whole neighbourhood
    // every time either squad steps. Keep the history and make the receiver
    // tolerant of it instead (see applyNpcCensus).
    std::map<std::pair<int, int>, u32> cellLastOwner_;
    // Publisher-side dwell: a tab must read the same NEW cell this many
    // consecutive samples before we claim it, so a body walking the boundary
    // does not hand authority back and forth once a second.
    struct CellDwell { int cx, cz; unsigned int n; };
    // Bodies we are DECLINING to author because the peer's stream already drives
    // them (incumbent holds - see authorHoldsBody). Membership only exists to log
    // the yield once per body instead of once per tick; the decision itself is
    // recomputed from the drive state every pass, so a stale entry costs a line.
    std::set<Key>            cellYield_;
    std::map<u32, CellDwell> claimDwell_;   // our tabRank -> pending cell
    std::map<u32, u32>       claimSeqOut_;  // our tabRank -> last seq sent
    unsigned long            claimSendMs_;  // 1 Hz sample throttle
    unsigned long            claimAssertMs_; // periodic re-assert
    unsigned long            claimMapMs_;    // [cell] MAP dump cadence
    enum {
        CELL_OWNER_HOST   = 0,    // NetLink gives the host id 0
        CELL_DWELL_N      = 3,    // samples at 1 Hz
        CELL_ASSERT_MS    = 5000  // re-assert cadence (reconnect insurance)
    };
    // Phase B attach measurement. A dormant -> observed transition forces a
    // reconciliation burst: everything the gate had been leaving alone gets
    // judged in one frame, and the mints deferred past mintR fire together as
    // the camera closes. Size that burst from real runs before deciding
    // whether it needs a pre-warm band or a rate limit. The window opens on
    // the first attach and reports what the attaches cost.
    unsigned long             attnFlips_;      // hands attached this window
    unsigned long             attnWinMs_;      // window open stamp (0 = closed)
    unsigned long             attnBaseSupp_;   // authSuppresses_ at open
    unsigned long             attnBaseCull_;   // censusCulls_ at open
    unsigned int              attnBaseProxy_;  // proxyByKey_.size() at open
    // Cached zone-loaded verdict for the anchor set (Phase C veto). The query
    // takes an engine lock the zone-loader thread writes, so the authority pass
    // reuses a verdict for ATTN_VETO_MS unless an anchor jumped.
    //
    // What is cached is the VERDICT - which anchor indices passed - and never
    // their positions. Caching the surviving positions is what this used to do,
    // and it meant attention was judged against where the players were up to
    // 500 ms ago: at run_apart's ~570 u/s that is ~285 u of error, and 40 u of
    // it was enough to read a body 991 u from a player character as 1031 u from
    // the anchor set and leave it dormant beside its own squad (run
    // 20260804_125739: toPc=991 toAttn=1031 toRaw=991 with anchors=3/3, i.e.
    // nothing vetoed - purely stale coordinates). A verdict is what actually
    // ages slowly, since zones are 4608 u across and the jump check bounds how
    // far an anchor can drift before we ask again.
    unsigned long             attnVetoMs_;     // last query stamp (0 = never)
    float                     attnVetoRaw_[12];// anchors the verdict was for
    unsigned int              attnVetoRawN_;
    unsigned int              attnVetoMask_;   // bit a = raw anchor a survived
    bool                      auditRows_;     // travel_parity worldstate rows
    bool                      jailProbe_;     // KENSHICOOP_JAIL_PROBE [jail] STATE
    bool                      jailObserve_;   // KENSHICOOP_JAIL_OBSERVE [jail] OBSERVE
    // Per-captive last-logged sample for the jail-observe spike (kind + pos +
    // ms), so [jail] OBSERVE lines fire on change/move/timeout, not every tick.
    struct JailObs { int kind; float x, y, z; unsigned long ms;
                     JailObs() : kind(0), x(0), y(0), z(0), ms(0) {} };
    std::map<Key, JailObs>    jailObs_;
    // Third-party furniture placement (protocol 36): ENTER edges detected on
    // peer-owned driven bodies in applyTargets (a guard jailing an arrested
    // player runs purely on the host sim, so the occupant's owner can never
    // author the designed occupant-owner edge). Buffered here because
    // applyTargets has no NetLink; publishOwned drains them onto the wire.
    struct PendFurnEnter { Key occ; unsigned int furn[5]; int kind; };
    std::vector<PendFurnEnter> furnPeerPend_;
    // When WE last authored an owner-side EXIT for an own hand: an in-flight
    // (5 s re-author window) PEER-ENTER must not re-jail a body its owner
    // just freed - the exit-vs-reauthor race guard.
    std::map<Key, unsigned long> ownFurnExit_;
    struct CarryPlacement {
        u32 owner;
        bool local, released, pending;
        unsigned int furn[5];
        CarryPlacement() : owner(MAX_PLAYERS), local(false), released(false), pending(false) {
            memset(furn, 0, sizeof(furn));
        }
    };
    std::map<Key, CarryPlacement> carryPlacements_;
    std::map<Key,EventPacket> pendingFurnitureEvents_;
    std::map<Key,u32> furnitureEnterApplied_;
    bool resolveFurnitureEventHand(const EventPacket&,unsigned int out[5]) const;
    int applyFurnitureEvent(const EventPacket&);
    InterpConfig          cfg_;
    float                 catchupK_;  // walk-drive gap-proportional speed gain
    float                 snapDist_;  // moving-body hard-snap distance floor (u)
    float                 snapSeconds_; // velocity-aware snap gate: teleport only
                                        // when the body trails the newest sample
                                        // by more than this much TRAVEL TIME (the
                                        // fixed distance gate false-fired on
                                        // sprinters and any game speed > 2x)
    float                 combatSoftDist_;    // combat converge soft band (u)
    float                 combatSnapDist_;    // combat churn ceiling / slide trigger (u)
    float                 combatBigSnapDist_; // combat true-leave instant-teleport dist (u)
    float                 combatSlideMax_;    // combat fast-slide speed cap floor (u/s)
    unsigned long         combatConvergeMs_;  // combat snap hysteresis window (ms)
    bool                  sendStamp_; // index interp rings on sender stamps (v35)
    unsigned long         starveHoldMs_;  // guard-hold window past staleness
    unsigned int          starveHeldNow_; // bodies in the hold this tick (stat line)
    bool                  leaderOnly_;
    bool                  streamNpcs_;

    // Bidirectional ownership partition. ownRanks_ = the squad-TAB ranks (distinct
    // sorted hand-containers) we own; ownHands_ = the resolved owned hand keys,
    // refreshed every publishOwned. applyTargets skips any tracked hand in ownHands_
    // (never drive a body we own + simulate locally), defense-in-depth on the partition.
    std::set<unsigned int> ownRanks_;
    std::set<Key>          ownHands_;
    // Every player-squad member key (own + peer), refreshed each publishOwned from
    // the pre-ownership-filter roster. Lets the trade veto tell a squad character
    // apart from a world NPC / container (which are never blocked).
    std::set<Key>          allSquad_;

    // Phase 4a inventory state. ownedContainers_ = containers we author (publish, never
    // reconcile back onto us). invPub_ = last published content fingerprint + send time
    // per owned container (resend only on change / periodic). invRecv_ = latest received
    // snapshot per peer-owned container, applied (reconciled) when dirty.
    // hash      = last fingerprint actually SENT to peers.
    // lastSendMs = when we last sent (for the periodic safety resend).
    // pendingHash/pendingSince = the most recent captured fingerprint and when it first
    //   appeared; a change is only SENT once it has been STABLE for INV_SETTLE_MS. This
    //   debounce suppresses sub-second mid-drag transients (e.g. a weapon held by the
    //   cursor briefly leaves the inventory entirely) that would otherwise tell the peer
    //   to DESTROY a worn item it cannot refabricate (createItemAndAdd fails for weapons),
    //   losing it permanently. Settled states (the only ones a user actually rests at)
    //   still replicate, just ~one settle-window later.
    // lastSentN = entry count of the last SENT snapshot (retained for the log fields).
    // lastSentUnits = total UNIT count (sum of stack quantities) of the last SENT snapshot.
    //   A capture with FEWER units is a REMOVAL (something left the inventory) and must
    //   settle far longer than an addition or an equip<->loose MOVE (same units): mid-drag
    //   the cursor holds the item OUT of the inventory for up to ~1 s, a transient "gone"
    //   the peer would act on by DESTROYING a worn item it cannot refabricate. Equip and
    //   unequip-to-bag keep the unit total, so they still replicate fast; only genuine
    //   removals (and the cursor flicker) wait.
    //   Units rather than ENTRIES (protocol 46): the entry count is clamped at
    //   INV_ITEMS_MAX, so a container sitting at the cap kept the SAME entry count across
    //   a removal and silently took the fast path - which is what let a bag snapshot beat
    //   the debounced W2 drop intent and lose the dropped item. Unit totals also catch a
    //   partial-stack removal (drop 5 of 10), which never changed the entry count at all.
    struct InvPub { u32 hash; unsigned long lastSendMs; u32 pendingHash; unsigned long pendingSince; unsigned int lastSentN; unsigned int lastSentUnits; u32 revision; };
    // truncated (protocol 46): the author's container did not fit in INV_ITEMS_MAX, so
    // `items` is an INCOMPLETE description - reconcile additive-only, never delete.
    struct InvRecv {
        u32 ownerId, revision;
        Key wireKey; // authenticated snapshot identity, independent of NPC movement ownership
        std::vector<InvItemEntry> items;
        bool dirty, truncated, transaction, checkpoint, environment, environmentReplay;
        InvRecv() : ownerId(MAX_PLAYERS), revision(0), wireKey(), dirty(false),
                    truncated(false), transaction(false), checkpoint(false), environment(false), environmentReplay(false) {}
    };
    std::set<Key>          ownedContainers_;
    std::map<Key, InvPub>  invPub_;
    std::map<Key, InvRecv> invRecv_;
    std::map<std::pair<u32,Key>,InboundInv> invPending_;
    std::map<std::pair<u32,Key>,InventorySnapshotRevision> invRevision_;
    // Protocol 34: the host's ~1 Hz container census (STORAGE/machine buildings
    // plus down/dead world-NPC inventories). Folded into the authored set each
    // publishInventories pass while storeSync_ is on. Refreshed wholesale each
    // census (leaving interest just stops the captures; invPub_ survives).
    bool           storeSync_;
    unsigned long  contCensusMs_;
    std::set<Key>  censusContainers_;
    // Containers whose apply is parked because a local inventory PANEL is open on
    // them (destroying a stack under a live window is the loot use-after-free; see
    // engine::containerGuiOpen). Value = when the hold started, for the log only -
    // the hold itself has no deadline, because there is no safe way to expire it:
    // the window is still open when it expires. guiDeferSaid_ rate-limits the line
    // to ~1 Hz per container, since applyInventories runs at main-loop cadence.
    std::map<Key, unsigned long> guiDefer_;
    std::map<Key, unsigned long> guiDeferSaid_;

    // Phase W1 world-item state.
    // HOST: worldTrack_ maps a ground item's LOCAL engine hand (Key) to its assigned
    //   netId + last-sent content+pos hash + last send time. nextWorldNetId_ hands out
    //   fresh ids. Items in the map but not seen this scan have left the world -> culled.
    // JOIN: worldProxies_ maps a host netId to the LOCAL proxy object we spawned for it,
    //   plus the last applied pos/hash so we only re-place it on real change.
    // stringID/itemType/quantity/quality are captured at DISCOVERY (a spatial-scan
    // row or a query-free drop-hook edge) so the item can be streamed and refreshed
    // by HANDLE resolution alone - no rescan needed. `seen` is retained only for the
    // legacy scan path; culling is now handle-based (engine::groundItemLiveness).
    // `baseline` (Phase 3 item-dup fix): a ground item present at the FIRST
    // post-load spatial scan is a SHARED save-native - both clients already hold
    // it identically, so it must never be streamed (authoring it mints a proxy
    // on top of the peer's own native = the rejoin/reload duplication). Baseline
    // tracks are recorded for identity/liveness but skipped in the emit path;
    // only items appearing AFTER the baseline (session drops, runtime spawns)
    // stream. Re-seeded after every reload via worldSeeded_ in resetSession().
    struct WorldTrack {
        u32 netId; u32 hash; unsigned long lastSendMs; float x, y, z; bool seen;
        char stringID[48]; u32 itemType; u16 quantity; u16 quality; bool baseline;
    };
    // `hand` is the proxy's engine identity, captured (and round-trip verified) at
    // mint. The engine owns the object's lifetime: when the block it stands in
    // unloads - which is what travelling far DOES - the item is destroyed and `obj`
    // becomes freed memory we still hold. Every use goes through liveWorldProxy(),
    // which re-resolves the hand and hands back only a pointer the engine still
    // owns. A failed mint registration never licenses a raw-pointer fallback.
    struct WorldProxy {
        RootObject* obj; GameWorld* world; unsigned int generation,hand[5],sourceHand[5];
        float x,y,z; u32 hash;
    };
    // The one gate between a stored proxy pointer and the engine. Returns 0 once
    // the object is gone (hand no longer resolves, or its table slot was recycled
    // by a different object), in which case the caller must drop its mapping and
    // touch nothing: the engine already destroyed the item, and destroying,
    // moving or even READING it a second time is a use-after-free.
    RootObject* liveWorldProxy(GameWorld* gw,const WorldProxy& wp) const;
    std::map<Key, WorldTrack> worldTrack_;
    // Spawned proxies for PEER-authored ground items, keyed by (ownerId, netId):
    // W1 is bidirectional (each client streams the free ground items it authors),
    // so netId spaces are per-sender and culls are scoped to their owner.
    std::map<std::pair<u32, u32>, WorldProxy> worldProxies_;
    u32                        nextWorldNetId_;
    // First-scan-baseline latch (Phase 3): false after launch/reload; the first
    // publishWorldItems pass seeds every in-range save-native as a baseline track
    // (never-emit) and sets this true. resetSession() clears it so the reloaded
    // world (which may now contain previously-dropped-then-baked items) re-baselines
    // rather than re-streaming - closing the per-reload duplicate layering.
    bool                       worldSeeded_;
    bool publishPendingGearDrop(GameWorld*, NetLink&, const Key& item, WorldDropPacket& packet);
    bool publishNativeGearPickup(GameWorld*, NetLink&, u32 localId, const engine::ItemDropEdge& edge);

    // Phase W2 conservation-drop state.
    // weaponCensus_: per OWNED character hand, the last-tick set of WEAPON copies it held,
    //   keyed by "sid|type" -> {provenance + count}. A count DECREASE that coincides with a
    //   free ground weapon near the character is a drop. seeded=false on first sight (we
    //   record the baseline without emitting a spurious drop). nextDropId_ hands out per-
    //   sender monotonic ids. appliedDrops_ dedupes received intents by (ownerId,dropId).
    struct WCensusItem { char manufacturer[48]; char material[48]; u16 quality; int count; unsigned int itemType; };
    // NOTE the constructor. weaponCensus_[key] VALUE-initializes this struct, but because
    // the std::map members make its implicit default constructor non-trivial, the C++03
    // rules this toolchain follows do NOT zero the scalars first - `seeded` came up as
    // whatever the allocator's memory held. A garbage TRUE meant the census skipped its
    // baseline entirely and then read the character's whole worn kit as INCREASES, firing
    // one identity-less PICKUP intent per gear item (and it fired again later in a session,
    // as heap reuse made the garbage more likely). Zeroed pages hid this most of the time.
    struct WCensus {
        WCensus() : seeded(false), zeroReads(0) {}
        std::map<std::string, WCensusItem> items;
        std::map<std::string, std::deque<void*> > ptrs;        // current weapon Item* per sid
        bool seeded;
        // Consecutive ZERO-ROW reads of this container. A zero-row read carries no
        // information (mid-reload), so it is never committed as a baseline - but a
        // genuinely empty character reads zero forever and still needs one, so an empty
        // baseline is accepted only after the read REPEATS (WD_EMPTY_SEED_TICKS).
        unsigned int zeroReads;
    };
    std::map<Key, WCensus>            weaponCensus_;
    u32                               nextDropId_;
    std::set<std::pair<u32, u32> >    appliedDrops_;
    // Failed physical relocations remain pending until the real owner/item loads.
    std::map<std::pair<u32, u32>, WorldDropPacket> pendingDrops_;
    std::pair<u32, u32> pendingDropCursor_;
    // Query-free authoritative NPC drops must precede their bag snapshots.
    std::map<Key, WorldDropPacket> pendingNpcDrops_;
    Key pendingNpcDropCursor_;

    // Phase W3 conservation-pickup state.
    // groundedWeapons_: the REAL ground Item* handles THIS client is tracking per sid (from
    //   its own UI drop OR from relocating a peer's drop). A received PICKUP re-homes one of
    //   these into the picking character's bag; a local pickup (census increase) consumes one.
    // Each entry also carries the drop's GLOBALLY-SHARED identity (dropOwnerId, dropId) - both
    //   clients agree on it from the DROP packet, so a PICKUP can name the EXACT instance to
    //   re-home. This disambiguates two same-sid weapons on the ground (one dropped by each
    //   client): FIFO-by-sid would otherwise re-home the wrong copy on the peer.
    // nextPickupId_ hands out per-sender monotonic ids; appliedPickups_ dedupes received ones.
    struct GroundWeapon {
        u32           dropOwnerId;
        u32           dropId;
        void*         item;
        unsigned int  hand[5];
        unsigned int  sourceHand[5]; // actual DROP character wire owner
    };
    std::map<std::string, std::deque<GroundWeapon> > groundedWeapons_;
    // Independent of the live pointer census. Only locally authored, unconsumed
    // drops can rebuild a missing track, and only within this session.
    struct DropReceipt {
        std::string sid;
        u32 type;
        unsigned int hand[5], sourceHand[5];
    };
    typedef std::map<std::pair<u32,u32>, DropReceipt> DropReceipts;
    DropReceipts authoredDrops_;
    bool recoverGroundTrack(const std::string& sid, u32 type, u32 owner, u32 id);
    u32                               nextPickupId_;
    std::set<std::pair<u32, u32> >    appliedPickups_;

    // An identified pickup waits for its exact tracked item and destination.
    // No same-template spatial substitute or expiry can authorize a mutation.
    struct PendingPickup {
        unsigned int  targetHand[5];
        std::string   sid;
        unsigned int  itemType;
        u32           refOwnerId;
        u32           refDropId;
        unsigned long sinceMs;
    };
    std::deque<PendingPickup> pendingPickups_;

    // Track the agreed drop identity and full physical hand. The pointer is
    // checked against a fresh hand resolution before any native mutation.
    void trackGroundGear(const std::string& sid, u32 dropOwnerId, u32 dropId, void* item);

    // Park an identified pickup we could not satisfy on arrival (see PendingPickup), and the
    // per-tick retry that drains it. Idempotent in (refOwnerId, refDropId) so a reliable resend
    // of the same intent does not stack retries.
    void parkPendingPickup(const unsigned int targetHand[5], const char* sid,
                           unsigned int itemType, u32 refOwnerId, u32 refDropId);
    void retryPendingPickups(GameWorld* gw);
    bool tryApplyWeaponDrop(GameWorld* gw, const WorldDropPacket& packet);
    void applyWeaponPickup(GameWorld* gw, const WorldPickupPacket& packet);

    // Exact native cross-owner moves. A peer snapshot is held as a whole until
    // its owner has incorporated the move; nested bag entries stay intact.
    // wdSuppress_: (character key, sid) -> expiry; a gear transfer must not be read by
    //   the W2 weapon census as a ground drop / pickup of that sid on those characters.
    typedef std::pair<std::string, u32> XKey; // (stringID, itemType)
    struct XferLatch { int delta; };
    std::map<Key, std::map<XKey, XferLatch> > xferLatch_;
    u32                                       nextXferId_;
    typedef inventory_transaction::OperationId TransferId;
    std::map<TransferId, InboundInvXferAck> appliedXfers_;
    std::map<TransferId, InboundInvXfer> pendingXfers_;
    std::map<TransferId,InvXferPacket> transactionIntents_;
    struct WorldPickup {
        InvXferPacket request;
        engine::EnvironmentNativeRow source;
        unsigned int actor[5],generation;
        u32 checkpoint,sourceEpoch,sourceDigest,checkpointPeers;
        u32 lastProbe;
        bool sent,submitted,proven,verdict,rejected,retired,preimageReady,checkpointApplying;
        bool preimageApplying,preimageInstalled,checkpointPublished;
        std::vector<InvItemEntry> before;
        environment::PickupObserverScopes observers;
        WorldPickup():generation(0),checkpoint(0),sourceEpoch(0),sourceDigest(0),checkpointPeers(0),lastProbe(0),sent(false),submitted(false),
            proven(false),verdict(false),rejected(false),retired(false),preimageReady(false),checkpointApplying(false),
            preimageApplying(false),preimageInstalled(false),checkpointPublished(false) {
            memset(&request,0,sizeof(request));memset(&source,0,sizeof(source));memset(actor,0,sizeof(actor));
        }
    };
    EnvironmentItemsSync* environmentPickupAuthority_;
    std::map<TransferId,WorldPickup> worldPickups_;
    // Proven source authority outlives connected observers and actor freezes.
    // Bounded admission retains live obligations rather than evicting them.
    std::map<TransferId,WorldPickup> worldPickupHistory_;
    // HOST commit identities are recipient-scoped actor checkpoints, not JOIN
    // request IDs. Keep their replay journal separate from transactionIntents_.
    struct WorldPickupReplica {
        InvXferPacket command;
        engine::EnvironmentNativeRow source;
        unsigned int actor[5],generation;
        bool admitted,beforeReady,sourceReady,ownsReservation,sharesRequestReservation,checkpointApplying,completed,retired;
        environment::PickupNativeConservation native;
        WorldPickupReplica():generation(0),admitted(false),beforeReady(false),sourceReady(false),ownsReservation(false),
            sharesRequestReservation(false),checkpointApplying(false),completed(false),retired(false) {
            memset(&command,0,sizeof(command));memset(&source,0,sizeof(source));memset(actor,0,sizeof(actor));
        }
    };
    typedef std::pair<Key,std::pair<TransferId,u32> > WorldPickupReplicaId;
    std::map<WorldPickupReplicaId,WorldPickupReplica> worldPickupReplicas_;
    struct WorldPickupReplicaBefore {
        u32 digest;bool valid;
        WorldPickupReplicaBefore():digest(0),valid(false) {}
    };
    std::map<std::pair<Key,u32>,WorldPickupReplicaBefore> worldPickupReplicaBefores_;
    void admitEnvironmentPickupReplica(const InvXferPacket&);
    void updateEnvironmentPickupReplicas(GameWorld*);
    void publishEnvironmentPickupReplicas(NetLink&,WorldPickup&);
    static bool publishEnvironmentPickupRecovery(void*,NetLink&,i32,i32,u32,u32,u32);
    bool resolveEnvironmentPickupActor(const Key&,u32 minimumCheckpoint,unsigned int local[5],u32* owner=0);
    bool environmentCheckpointHeld(const Key&);
    void finishEnvironmentCheckpoint(const Key&,u32 revision);
    bool publishEnvironmentActorCheckpoint(NetLink&,const unsigned int actor[5],const u32 canonical[5],
        u32 checkpoint,u32 recipient=0,const InvXferPacket* preferred=0,const std::vector<InvItemEntry>* image=0);
    u32 currentEnvironmentActorCheckpoint(const unsigned int actor[5],const u32 canonical[5],const std::vector<InvItemEntry>& image);
    bool publishEnvironmentPickupRecovery(NetLink&,i32,i32,u32,u32,u32);
    void retainEnvironmentPickup(WorldPickup&);
    // Only unresolved, positively established actor truth; never a starter proxy.
    // Cleared after source/actor fencing or the reconnect checkpoint ACK.
    std::set<Key> environmentCommittedActors_;
    void publishInventoryResync(GameWorld*,NetLink&,bool environmentOnly);
    static bool environmentPickupOrder(void*,Character*,Item*);
    bool beginEnvironmentPickup(Character*,Item*);
    bool admitEnvironmentPickup(const InvXferPacket&);
    void retireEnvironmentPickups(u32 owner,bool worldReset);
    bool captureWorldPickupActor(const unsigned int actor[5],std::vector<InvItemEntry>&) const;
    std::deque<InboundInvXferAck> receivedXferAcks_;
    // Canonical wire inventories awaiting a full snapshot after an additive verdict.
    std::set<Key> deferredInvCommits_;
    std::set<u32> inventoryResyncPeers_;
    std::map<Key,u32> inventoryResyncActors_;
    std::map<Key,std::pair<u32,u32> > inventoryAwaitingActorAck_;
    struct InventoryCheckpointAck {
        u32 revision;
        bool environment;
        InventoryCheckpointAck(u32 r=0,bool e=false):revision(r),environment(e) {}
    };
    std::map<Key,InventoryCheckpointAck> inventoryCheckpointAcks_;
    void queueXferVerdict(GameWorld* gw, NetLink& net, const InvXferPacket& intent,
                          const InboundInvXferAck& result);
    // Locally completed moves awaiting the other endpoint's authority verdict.
    // A refusal reverses the actual unaccepted units before publishing our pockets.
    struct XferOut {
        Key           src;
        Key           dst;
        XKey          key;
        int           qty;
        bool          srcPeer;   // we latched src (it is peer-authored)
        bool          dstPeer;
        unsigned long sentMs;
        u32           peerId;
        u8            operation;
        bool          retired;
        int           rollbackQty;
        int           appliedQty;
        bool          answered;
        Item* bagItem;
        unsigned __int64 verdictToken;
        bool hasCanonicalBag;
        std::vector<InvItemEntry> canonicalBag;
    };
    std::map<u32, XferOut>                    xferOut_;
    // Release each intent's contribution after its canonical snapshot and verdict.
    void releaseXferLatch(const Key& k, const XKey& key, int delta);
    std::map<std::pair<Key, std::string>, unsigned long> wdSuppress_;
    // True while the transfer detector is watching an unresolved LOSS of `sid` from
    // container `k` - the W2 census fallback defers its drop verdict for it.
    bool xferPendingLoss(const Key& k, const char* sid);
    bool wdSuppressed(const Key& k, const char* sid, unsigned long now);
    // True while the W2 gear census still has an unresolved DECREASE for container `k`
    // (a drop intent is debouncing its ground correlation). publishInventories holds the
    // container's snapshot until then, so the post-drop bag can never reach the peer
    // ahead of the intent that explains it.
    bool wdPendingDrop(const Key& k) const;

    // Smoothness accumulators (measured from the body's actual motion while its
    // source is moving): how often did the rendered body advance per frame?
    unsigned long activeFrames_;
    unsigned long zeroWhileActive_;
    float         maxStep_;
    unsigned long slewSkipFrames_; // active frames excluded while clock-slewing
    // zeroFrac population audit. A frozen-while-active frame is only a DEFECT if
    // the body could have walked that frame; the metric currently scores bodies
    // that structurally cannot (player_ko reads 1.000 with maxStep 0.0 - exactly
    // what a knocked-out body must read). Bucket every scored zero frame by what
    // the body WAS, so the share that is unfixable-by-definition is visible before
    // anyone tries to move the number. Emitted as "SCENARIO ZEROPOP".
    unsigned long zpDown_;       // down / ragdoll / dead
    unsigned long zpCarried_;    // on someone's shoulder
    unsigned long zpFurn_;       // in a bed or cage
    unsigned long zpChain_;      // shackled
    unsigned long zpCrawl_;      // crippled, moving under its own power
    unsigned long zpSneak_;      // crouched
    unsigned long zpSquadIdle_;  // squad body scored active by cSpeed alone: hostMoving
                                 //   ORs currentlyMoving with cSpeed > MOVE_EPS, and
                                 //   cSpeed is the locomotion speed SETTING, which stays
                                 //   high on a standing body (a parked Garru streams
                                 //   15.2) - so a squad body at rest is scored active
    // Upright and free - the whole population, as it turned out: the audit measured
    // 100% of scored zero frames here and 0 in every state above, because a body
    // that cannot walk `continue`s out of the drive long before the scoring block.
    // So the two live explanations are both about the free body, and they call for
    // opposite responses:
    unsigned long zpAlias_;      //   it advanced within the last ZERO_ALIAS_MS - the render
                                 //   frame simply outran the engine's character-update step,
                                 //   so the per-frame sample aliased. Invisible to a player.
    unsigned long zpStall_;      //   it has not advanced for ZERO_ALIAS_MS or more: a real
                                 //   freeze while the source walks. The defect.

    // Motion-onset audit (2026-08-10). smoothness fails as a function of HOW
    // MANY frames it was measured on: corr(log(active), zeroFrac) = -0.603 over
    // 91 npc_sync runs, and the median moves with the sample (0.483 under 1500
    // scored frames against 0.321 at or above), which is a bias rather than the
    // wider scatter a small sample alone would give. Suspicion fell on the
    // oracle's own gate: NPCs are judged on INSTANTANEOUS stream velocity, so a
    // body near NPC_MOVE_VEL re-enters the scored population over and over and
    // pays a fresh render catch-up each time. Bucket every scored frame by its
    // age since the body's oracle-active onset to find out.
    //
    // It measured true, and larger than expected. Over 4 npc_sync runs (which
    // reproduced the historical bias at corr = -0.583):
    //   - earlyFrac is a CONSTANT 0.954-0.965 while whole-run zeroFrac ranges
    //     0.282-0.614. The first 100 ms after an onset is a fixed toll, not a
    //     quality signal - it reads ~0.96 whether the run passes or fails.
    //   - zeroFrac is then just the MIX: corr(earlyShare, zeroFrac) = 0.998.
    //   - re-entries stay ~230-300 per run no matter how long the run scored,
    //     so that toll is a near-fixed COUNT of zero frames divided by however
    //     much sustained motion the run happened to catch. That quotient is the
    //     sample-size bias, arithmetically.
    //   - most onsets are too short to be walking at all: ~3-4 scored frames
    //     per re-entry, and midN is small enough that only a handful of the
    //     ~250 episodes per run survive 100 ms. The gate is admitting fidgets
    //     and turns-in-place, where the join body correctly does not translate.
    // Excluding the early bucket turns both failures into passes (0.511->0.209,
    // 0.614->0.284) and preserves the runs' ranking, so the gate keeps its
    // discrimination. combat_kill is the control: squad bodies are gated on
    // hostMoving instead, do not flicker (42-58 re-entries, earlyShare 0.007 -
    // 0.067), and show no inflation - its 0.307 is real.
    // Emitted as "SCENARIO ONSET". Reported, never gated: this measures the
    // cause so the eventual fix is chosen on evidence, following ZEROPOP.
    unsigned long onsetReentries_;  // oracle-active false->true edges, all bodies
    unsigned long onActiveEarly_;   // scored frames  < ONSET_EARLY_MS since onset
    unsigned long onActiveMid_;     //   ONSET_EARLY_MS .. ONSET_SETTLE_MS
    unsigned long onActiveSteady_;  //   ONSET_SETTLE_MS or older: settled motion
    unsigned long onZeroEarly_;     // of those, the ones that rendered no advance
    unsigned long onZeroMid_;
    unsigned long onZeroSteady_;

    // Interp/drive telemetry (protocol 36 jumpiness instrumentation): per-sample
    // regime counts from EntityInterp::lastMode() (EXTRAP/CLAMP = the buffer
    // starved; SEG = a source teleport crossed the ring), hard-snap and
    // walk-reissue counts from the drive layer, split squad (the other player's
    // characters - the user-facing jumpiness) vs world NPCs. Surfaced on a ~5 s
    // "[interp]" stat line + a "SCENARIO INTERP" summary in logSmoothSummary.
    unsigned long interpLerp_;
    unsigned long interpSingle_;
    unsigned long interpClampOld_;
    unsigned long interpExtrap_;
    unsigned long interpSegSnap_;
    unsigned long hardSnapSquad_;   // SNAP_DIST applyRaw on a moving squad body
    unsigned long hardSnapNpc_;     // SNAP_DIST applyRaw on a moving world NPC (near tier)
    unsigned long hardSnapMid_;     // same, MID-tier bodies (Phase 2): counted apart so
                                    //   the snap-rate gate keeps guarding the validated
                                    //   20 Hz pipeline; a newly covered mid NPC's one-time
                                    //   reconciliation snap is correct, not rubber-banding
    unsigned long walkReissueSquad_;
    unsigned long walkReissueNpc_;
    unsigned long restFlipNpc_;     // walk->rest classifier transitions (flap telemetry)
    unsigned long restFlipMid_;     // same, mid-tier bodies (kept out of the near gate)
    // Combat warp diagnosis (Phase 1): cumulative combat-drive corrections, surfaced
    // on the ~5 s "[combat] stats" line and diffed by the combat_snap_rate oracle.
    // A driven combatant is engine-driven locally (its own footwork), so position is
    // corrected in graded bands; these count each band so a session log tells warp
    // (snap) from smooth convergence (softWalk) and names WHY (wrongTgt).
    unsigned long combatSnapTotal_; // combat hard teleports (applyRaw) - the visible warp
    unsigned long combatSoftWalk_;  // combat soft walk-converge corrections (no teleport)
    unsigned long combatSlide_;     // combat FAST-SLIDE corrections: drift past the old snap
                                    //   band (COMBAT_SNAP_DIST) converged with a quick walk
                                    //   instead of a teleport (the smoothness-pass win - these
                                    //   used to all be visible warps)
    unsigned long combatOrder_;     // combat attack (re-)issues (order/target reconcile)
    unsigned long combatWrongTgt_;  // hard snaps fired while fighting the WRONG local target
    unsigned long combatLogTick_;
    unsigned long interpLogTick_;

    // Protocol 36 (wire v35): per-sender clock mapping for the batch send
    // stamp. offsetMs tracks the MINIMUM observed (arrival - sendMs) - the
    // fastest packet carries only the base path delay + clock difference, so
    // min-tracking strips queueing jitter; mapped time = sendMs + offsetMs
    // reconstructs the sender's true capture spacing in the local clock. The
    // offset creeps up slowly (~2 ms/s) so a route change that RAISES the
    // base delay re-converges instead of reading as permanent starvation.
    struct PeerClock {
        long offsetMs; bool have; unsigned long lastCreepMs;
        PeerClock() : offsetMs(0), have(false), lastCreepMs(0) {}
    };
    std::map<u32, PeerClock> peerClock_;

    // Anim-truth accumulators (the float-bug oracle): of the frames where the
    // body's actual position translated, how many reported a real walk state
    // (currentlyMoving && currentSpeed>0)? A high floatFrac == translating while
    // reporting idle == the float bug.
    unsigned long translateFrames_;
    unsigned long walkTruthFrames_;

    // March-in-place oracle (the INVERSE of the float bug): of the frames where the
    // host is AT REST (not translating), how many had the driven body reporting a
    // walk state (currentlyMoving && currentSpeed>0) while NOT actually moving? A
    // high marchFrac == the body is playing a walk clip in place == the "walking on
    // the spot where the host sits" bug. This is the failure anim-truth cannot see.
    unsigned long restSampleFrames_;
    unsigned long marchFrames_;
    // Attribution of those march frames, so a fix can target the right site
    // instead of re-tuning the walk hold (which an A/B on 2026-08-01 measured as
    // the wrong lever - see the note at the walk/rest classifier):
    //   hold    - the drive was still in the WALK branch (the hold outliving the
    //             source's stop), so it is walk-ordering an arrived body
    //   settle  - within MARCH_SETTLE_MS of entering rest: endAction has fired but
    //             the engine has not yet dropped the walk state
    //   relapse - at rest well past the settle: the body RE-ACQUIRED a walk while
    //             parked (the class quietRelapse_ re-quiets)
    unsigned long marchHold_;
    unsigned long marchSettle_;
    unsigned long marchRelapse_;
    // The hold bucket split by WHY the hold was still up, which decides whether a
    // march frame is a real defect or the oracle disagreeing with the debounce:
    //   dip  - a fast sample arrived moments ago, so the source is genuinely
    //          WALKING and this is the sample-boundary velocity dip the hold was
    //          built to bridge. The oracle calls the host "at rest" on that same
    //          instantaneous velocity, so it scores a correctly-walking body.
    //   stop - no fast sample for a long time: the hold is outliving a real stop
    //          and the body is being walk-ordered where it already stands. THIS is
    //          the visible idle jitter.
    unsigned long marchHoldDip_;
    unsigned long marchHoldStop_;

    // AI-gating spike: how often does a driven NPC's LOCAL task match the host's
    // streamed rawTask? High agreement => we can gate the local AI (freeze when it
    // matches, release when it diverges) instead of replicating animation data.
    unsigned long gateSamples_;
    unsigned long gateAgree_;
    unsigned long gateLogTick_;

    // AI-gating probe state: recruit each diverged NPC at most once, capped so the
    // experiment stays observable rather than absorbing the whole bar.
    bool                 probeRecruit_;
    std::set<Key>        probed_;
    unsigned int         probedCount_;

    // AI-suspend state (default-on quieting layer).
    bool                 aiSuspend_;
    unsigned long        aiLogTick_;

    // Quieting-patchwork counters (step-2 pruning evidence). With AI-suspend as the
    // default quieting layer these mechanisms should be dead code; the counters
    // MEASURE that claim per run ("SCENARIO QUIET ..." in logSmoothSummary) so the
    // eventual deletion is evidence-gated rather than hopeful.
    unsigned long        quietRelapse_;   // I11: endAction re-fired on a march relapse
    // Protocol 53: CharMovement::restore calls on a driven crawler whose physics
    // character the engine tore down at collapse and (being AI-suspended) never
    // re-created. Nonzero means the "mesh frozen at the collapse spot while the
    // nametag follows the stream" repair actually fired.
    unsigned long        crawlPhysRestore_;
    unsigned long        sitOrders_;      // applyTaskOrder issues (the sit/work APPLY lever)
    unsigned long        detachUses_;     // detachFromTownAI calls from applyRest (sitter path)
    bool                 noDetach_;       // KENSHICOOP_NO_DETACH=1: skip sitter detach (A/B experiment)

    // Damage-guard state (join side): suppress local melee damage on driven bodies.
    bool                 dmgGuard_;

    // Join-dealt authoritative damage report (protocol 45). reportCombat_ is set on
    // the JOIN only; while ON, applyTargets drains the guard's accumulated per-copy
    // damage into pendingHits_ (keyed by the copy's canonical hand), and
    // publishCombatHits forwards it to the host. nextHitId_ is a per-sender counter
    // for log correlation.
    struct PendingHit { float flesh; float blood; PendingHit() : flesh(0.0f), blood(0.0f) {} };
    bool                 reportCombat_;
    std::map<Key, PendingHit> pendingHits_;
    unsigned int         nextHitId_;

    // Carried-body sync (protocol 18): master enable (KENSHICOOP_CARRY_SYNC).
    bool                 carrySync_;
    // Host-authoritative ragdoll flight after EVT_DROP_BODY arg=1. Keyed by
    // the PASSENGER. Cleared on landing settle, pickup, revive, or safety
    // timeout so a stuck ragdoll cannot stay host-possessed forever.
    struct ThrownState {
        unsigned long startMs;
        unsigned long stillMs;
        float         lx, ly, lz;
        bool          havePos;
        ThrownState() : startMs(0), stillMs(0), lx(0), ly(0), lz(0), havePos(false) {}
    };
    std::map<Key, ThrownState> thrown_;
    bool                 furnSync_;
    // Chained/pole prisoner sync (protocol 41): master enable
    // (KENSHICOOP_CHAIN_SYNC). Sub-gate within the furniture pipeline.
    bool                 chainSync_;
    // Stealth sync (protocol 20): master enable (KENSHICOOP_STEALTH_SYNC).
    bool                 stealthSync_;
    // Prone posture sync (protocol 53): master enable (KENSHICOOP_PRONE_SYNC).
    bool                 proneSync_;
    // Host-side detection-feedback publish state per DRIVEN sneaker: last sent
    // map fingerprint + send time (~4 Hz change-gated), and whether the last
    // snapshot was ACTIVE (so the end of a sneak authors exactly one clearing
    // empty snapshot).
    struct StealthPub {
        u32 hash; unsigned long lastSendMs; bool active;
        StealthPub() : hash(0), lastSendMs(0), active(false) {}
    };
    std::map<Key, StealthPub> stealthPub_;

    // Phase-2 medical channel state.
    // medPub_: per OWNED member, the last SENT quantized fingerprint + send time
    //   (change gate + periodic safety resend, the inventory-snapshot pattern).
    // medRecv_: per DRIVEN body, the last RECEIVED bandage levels + when we last
    //   forwarded a treatment (throttle). The detector compares the copy's LOCAL
    //   bandaging against these: local > received means first aid happened HERE
    //   (the stream can only set it back to the owner's level, so the comparison
    //   has no race). sentBand[] remembers what we already forwarded so an
    //   unacknowledged rise isn't re-sent every tick.
    // limbPrev[]: the last PUBLISHED LimbStates (0xFF = never read) - an edge to
    //   STUMP/CRUSHED authors the reliable EVT_AMPUTATE/EVT_CRUSH transition
    //   (doctrine 16; the packet's limbState[] is the self-heal).
    struct MedPub  {
        u32 hash; unsigned long lastSendMs; unsigned char limbPrev[4];
        MedPub() : hash(0), lastSendMs(0) {
            for (int i = 0; i < 4; ++i) limbPrev[i] = 0xFF;
        }
    };
    // Protocol 16: bandage levels are tracked per ANATOMY PART (12 slots), not
    // per limb - first aid on a head wound forwards too.
    struct MedRecv {
        float recvBand[12]; float sentBand[12]; unsigned long lastFwdMs; bool have;
        MedRecv() : lastFwdMs(0), have(false) {
            for (int i = 0; i < 12; ++i) { recvBand[i] = -1.0f; sentBand[i] = -1.0f; }
        }
    };
    std::map<Key, MedPub>  medPub_;
    std::map<Key, MedRecv> medRecv_;
    u32                    nextTreatId_;
    // Protocol 17: per OWNED member, the last SENT quantized stats fingerprint
    // + send time (the medPub_ pattern; stats creep slowly so the channel is
    // near-silent between level-ups).
    struct StatsPub {
        u32 hash; unsigned long lastSendMs;
        StatsPub() : hash(0), lastSendMs(0) {}
    };
    std::map<Key, StatsPub> statsPub_;
    // Phase 6d: owned send-cadence tunables for the change-gated sampled channels
    // (money + the six registry channels). Default-constructed to today's tuned
    // values; the channel bodies bind their old local SAMPLE_MS/MIN_SEND_MS/
    // RESEND_MS names to these fields, so behavior is unchanged - this is the one
    // place their cadence now lives. See SyncTuning.h.
    SyncTuning tuning_;
    // Protocol 52 shared money pool.
    // poolSeen_   = the wallet value we last observed/wrote, i.e. the baseline a
    //               local engine move is detected against. -1 = not yet seeded
    //               (fresh session or post-reload), which suppresses the first
    //               sample so a seed is never mistaken for a purchase.
    // poolSent_/poolSentMs_ = host change gate + safety resend for the total.
    // poolSeq_    = join's monotonic delta sequence (last used).
    // poolAcked_  = highest seq the host has confirmed folding in.
    // poolPending_ = join's unacked deltas, re-applied on top of the host's
    //               total so a just-made purchase does not visibly bounce.
    // poolTotal_  = host's authoritative pool.
    struct PoolDelta {
        u32 seq; int delta;
        PoolDelta() : seq(0), delta(0) {}
        PoolDelta(u32 s, int d) : seq(s), delta(d) {}
    };
    int  poolSeen_;
    int  poolSent_;
    unsigned long poolSentMs_;
    int  poolTotal_;
    u32  poolSeq_;
    u32  poolAcked_;
    std::map<u32, u32> poolAckedByOwner_; // host: last folded seq per join
    std::deque<PoolDelta> poolPending_;
    bool moneySync_;
    // Protocol 24 faction-relation sync state, per faction sid.
    // known      = our current baseline (seeded on first sight, updated on every
    //              local change we sent and every received row we applied - the
    //              echo guard: an applied row is never re-detected as local).
    // lastSendVal/lastSendMs = change gate + safety resend (rows never sent
    //              never resend, so a settled diplomacy is silent).
    // seqSeen    = newest per-sender seq applied (stale-row guard).
    struct FacRow {
        float known; float lastSendVal; unsigned long lastSendMs;
        u32 seqSeen; bool seeded;
        FacRow() : known(0), lastSendVal(0), lastSendMs(0), seqSeen(0), seeded(false) {}
    };
    std::map<std::string, FacRow> facRows_;
    u32           facSeqOut_;
    unsigned long facSampleMs_;
    bool          factionSync_;
    // Door/lock channel: shared applied baseline, per-sender sequence guards,
    // and a pending desired state retained while the native object is unloaded.
    struct DoorRow {
        int knownOpen; int knownLocked; unsigned long lastSendMs;
        u32 seqSeen[MAX_PLAYERS]; u32 pendingSeq;
        bool seeded; bool pending;
        unsigned int parentHand[5];
        int doorIndex, observedOpen;
        DoorRow() : knownOpen(-1), knownLocked(-1), lastSendMs(0),
                    pendingSeq(0), seeded(false), pending(false),
                    doorIndex(-1), observedOpen(-1) {
            memset(seqSeen, 0, sizeof(seqSeen));
            memset(parentHand, 0, sizeof(parentHand));
        }
    };
    std::map<Key, DoorRow> doorRows_;
    u32           doorSeqOut_;
    unsigned long doorSampleMs_;
    bool          doorSync_;
    // Protocol 27 placed-building sync. OwnBuild = a building WE placed
    // (registered from the local placement edge; we are its progress
    // authority): lastProg/lastComplete = change gate, lastSendMs = safety
    // resend, doneSent latches the channel silent once the final complete row
    // went out. PeerBuild = a building the PEER placed (learned from
    // PKT_BUILD_PLACE): the key -> local-hand translation entry; minted=0
    // remembers a refused mint so resends don't retry the factory forever;
    // seqSeen = stale STATE-row guard.
    struct OwnBuild {
        unsigned int hand[5];
        float lastProg; int lastComplete; unsigned long lastSendMs;
        bool doneSent;
        bool removed; // dismantled/destroyed + REMOVE announced: silent forever
        // Protocol 30: the PLACE announcement captured at edge-drain time, so
        // a connect-edge resync can re-announce without re-reading the engine
        // (the template sid lives in the edge, not on the Building).
        BuildPlacePacket ann;
        bool haveAnn;
        OwnBuild() : lastProg(-1.0f), lastComplete(-1), lastSendMs(0),
                     doneSent(false), removed(false), haveAnn(false) {
            memset(hand, 0, sizeof(hand));
            memset(&ann, 0, sizeof(ann));
        }
    };
    struct PeerBuild {
        unsigned int localHand[5];
        int minted; u32 seqSeen;
        bool removed; // proxy destroyed on a REMOVE: tombstone (rows skip)
        PeerBuild() : minted(0), seqSeen(0), removed(false) { memset(localHand, 0, sizeof(localHand)); }
    };
    std::map<Key, OwnBuild>  ownBuilds_;
    std::map<Key, PeerBuild> peerBuilds_;
    // Reverse translation (protocol 28): local minted building hand -> the
    // placer's wire key. Lets the door sampler express a MINTED proxy's door
    // in the placer's key space, and the protocol-26 filter recognize placed
    // doors by their parent hand.
    std::map<Key, Key> mintByLocal_;
    // Build-site POSE subject translation (2026-08-01 construction animation).
    // A placed site's hand differs per client, so a streamed BUILD/JOB_BUILDER
    // pose whose subject is that site is meaningless on the peer unless it is
    // carried in the placer's key space. These are the two directions:
    //
    //   buildKeyForLocalHand - PUBLISH: our builder's local subject -> wire key.
    //     Only rewrites a hand we MINTED (mintByLocal_); a site WE placed is
    //     already the key. Returns false when the subject is not a placed site
    //     at all (a save-resident building), which needs no translation.
    //   localHandForBuildKey - APPLY: wire key -> the hand that site has HERE,
    //     whether we placed it (ownBuilds_) or minted it (peerBuilds_).
    bool buildKeyForLocalHand(const Key& local, Key& outWire) const;
    bool localHandForBuildKey(const Key& wire, unsigned int out[5]) const;
    u32           buildSeqOut_;
    unsigned long buildSampleMs_;
    bool          buildSync_;
    // Protocol 28 placed-door rows, keyed by (placer building key, door
    // index) - the protocol-26 DoorRow shape on the translated identity.
    struct BdoorRow {
        int knownOpen; int knownLocked; unsigned long lastSendMs;
        u32 seqSeen; bool seeded;
        BdoorRow() : knownOpen(-1), knownLocked(-1), lastSendMs(0),
                     seqSeen(0), seeded(false) {}
    };
    std::map<std::pair<Key, int>, BdoorRow> bdoorRows_;
    u32           bdoorSeqOut_;
    unsigned long bdoorSampleMs_;
    bool          bdoorSync_;
    // Protocol 29: hunger fold-in enable (rides the medical snapshot).
    bool          hungerSync_;
    // Protocol 33 machine rows, keyed by the WIRE identity (keyKind, key) so
    // a baked hand can never collide with a placer key. HOST: lastSend* =
    // the change gate + safety resend (sent = the row went out at least
    // once - first sight sends, see publishProd). JOIN: seqSeen = stale-row
    // guard (the join never publishes, so the send fields stay idle).
    struct ProdRow {
        int knownPower; int knownState;
        int qOut; int qIn0; int qIn1;          // quantized amounts (x100)
        int qGrown; int qDied; int qGrowStart; int qHarv;
        unsigned long lastSendMs;
        u32 seqSeen; bool sent;
        ProdRow() : knownPower(-2), knownState(-2), qOut(-200), qIn0(-200),
                    qIn1(-200), qGrown(-200), qDied(-200), qGrowStart(-200),
                    qHarv(-200), lastSendMs(0), seqSeen(0), sent(false) {}
    };
    std::map<std::pair<int, Key>, ProdRow> prodRows_;
    u32           prodSeqOut_;
    unsigned long prodSampleMs_;
    bool          prodSync_;
    // Protocol 38 known-research rows, keyed by the RESEARCH stringID (the
    // cross-client-stable wire identity, spike 401). HOST: sent/lastSendMs =
    // first-sight send + safety resend. JOIN: seqSeen = stale-row guard,
    // applied = the local startResearch landed (isKnown flipped) so resends
    // stop re-applying.
    struct ResearchRow {
        unsigned long lastSendMs;
        u32  seqSeen;
        bool sent;
        bool applied;
        ResearchRow() : lastSendMs(0), seqSeen(0), sent(false), applied(false) {}
    };
    std::map<std::string, ResearchRow> researchRows_;
    u32           researchSeqOut_;
    unsigned long researchSampleMs_;
    bool          researchSync_;
    // Protocol 54 property-deed rows, keyed by the building's save-stable hand
    // (both clients loaded the same save, so the key resolves on both - the
    // door/furniture precedent, not the protocol-27 runtime-mint one).
    // knownOwned is the last value we SENT or APPLIED: the change gate for the
    // publisher AND the echo guard for the receiver (-1 = no baseline yet).
    // sent = the row went out at least once; applied = the state write landed,
    // so a resend is a no-op. The row shape is the protocol-38 latched-set one:
    // an unresolvable hand leaves applied false and the resend retries it.
    // EXPLICIT ctor, not value-init: the protocol-47 narrative records that
    // under this toolchain a struct reached through std::map is not reliably
    // zero-initialized, and a garbage latch flag cost a debugging session.
    struct DeedRow {
        unsigned long lastSendMs;
        u32  seqSeen;
        bool sent;
        bool applied;
        int  knownOwned;
        DeedRow() : lastSendMs(0), seqSeen(0), sent(false), applied(false),
                    knownOwned(-1) {}
    };
    std::map<Key, DeedRow> deedRows_;
    u32           deedSeqOut_;
    unsigned long deedSampleMs_;
    unsigned long deedAuditMs_; // last wide-state dump (owner-vs-peer diff)
    bool          deedSync_;
    // Protocol 55 runtime-fixture identity. A mine is instantiated per client
    // for a terrain node, so the same physical fixture has a different hand on
    // each side; without a pairing the pose inject resolves nothing (the miner
    // parks with no animation) and every prod/container row keyed to it is
    // dropped. Two halves:
    //
    //   fixtureOut_  - PUBLISH bookkeeping: which of OUR fixtures we have
    //     announced and when, so the channel is first-sight + safety resend
    //     rather than a per-sample broadcast.
    //   fixtureMap_ - canonical inventory/container pairing.
    //   poseFixtureMap_ - (author, full wire hand) pose pairing. A pending
    //     descriptor blocks raw-hand fallback; hands from different processes
    //     are not globally unique.
    struct FixOut {
        unsigned long lastSendMs, lastPoseSendMs;
        u64 poseCandidateRound;
        Key poseActor, poseCandidateActor;
        bool sent, poseSent;
        FixOut() : lastSendMs(0), lastPoseSendMs(0), poseCandidateRound(0), sent(false), poseSent(false) {
            poseActor.t=poseActor.c=poseActor.cs=poseActor.i=poseActor.s=0;
            poseCandidateActor=poseActor;
        }
    };
    struct FixtureRow {
        unsigned int hand[5]; bool resolved; u32 seqSeen[MAX_PLAYERS]; unsigned long lastMissMs;
        u64 proceduralId;
        FixtureRow() : resolved(false), lastMissMs(0), proceduralId(0) {
            memset(seqSeen, 0, sizeof(seqSeen));
            memset(hand, 0, sizeof(hand));
        }
    };
    typedef std::pair<u32, Key> PoseFixtureKey;
    struct PoseFixtureRow {
        unsigned int hand[5]; u32 seqSeen;
        bool resolved, posePendingQueued;
        FixturePacket poseDescriptor;
        PoseFixtureRow() : seqSeen(0), resolved(false), posePendingQueued(false) {
            memset(hand, 0, sizeof(hand));
        }
    };
    std::map<Key, FixOut>     fixtureOut_;
    std::map<Key, FixtureRow> fixtureMap_;
    std::map<PoseFixtureKey, PoseFixtureRow> poseFixtureMap_;
    std::deque<PoseFixtureKey> pendingPoseFixtures_;
    u32           fixtureSeqOut_;
    unsigned long fixtureSampleMs_;
    bool          fixtureSync_;
    ProceduralWorldSync* proceduralWorld_;
    // Translate a peer fixture key to the local hand for the same object.
    // False when we have no pairing (yet) - the caller keeps the raw hand.
    bool localHandForFixtureKey(const Key& wire, unsigned int out[5]) const;
    // 1: translated, 0: no descriptor, -1: known descriptor not resolved yet.
    int localHandForPoseFixtureKey(const Key& wire, u32 author, unsigned int out[5],
                                  bool allowBuildFallback=true) const;
    // Release the taskBad park on driven bodies after a new pairing lands, so a
    // pose that failed while the fixture was unpaired gets one more chance.
    void unparkForNewFixture();
    // The LOCAL hand to hand the engine for a container key that came off the
    // wire. Identity for anything save-baked (a squad member's own hand, a
    // chest); the protocol-55 pairing for a fixture whose hand is client-local,
    // where using the key verbatim reads and writes nothing. Keys WE author are
    // already local and are never translated, so an unlucky collision between
    // our hand for one fixture and the peer's for another cannot bite.
    void handForContainerKey(const Key& k, unsigned int out[5]) const {
        if (ownedContainers_.count(k) == 0 && ownHands_.count(k) == 0 &&
            localHandForFixtureKey(k, out))
            return;
        out[0] = k.t; out[1] = k.c; out[2] = k.cs; out[3] = k.i; out[4] = k.s;
    }
    // Internal inventory keys are ALWAYS actual local hands. Only decode/encode
    // packet boundaries consult claim, proxy, build and runtime-fixture remaps.
    bool resolveInvLocalHand(const Key& k,unsigned int out[5]) const;
    bool resolveInvWireHand(const Key& k,unsigned int out[5]) const;
    Key keyForInvLocalHand(const unsigned int hand[5]) const;
    Key invWireKeyForLocal(const Key& local) const;
    void inventorySnapshotIdentity(const Key& local, u32 wireKey[5], u8& keyKind) const;
    bool inventoryCommitPending(const unsigned int hand[5]) const;
    // The same host-hand -> local-instance remap, for EVENTS.
    //
    // An event names a body by the AUTHOR's hand. For a save-native body that
    // hand resolves on both machines, but a body minted at runtime exists here
    // as a proxy with a DIFFERENT local hand (session 12:29:09:
    // "[rekey] wire=2,3137817344 local=1,1228515584"). Every event handler that
    // resolved the wire hand directly therefore did nothing for exactly the
    // bodies that need it - carried corpses, knocked-out raiders - and said so
    // only as "ok=0" plus a settle whose transform writes were all zero.
    //
    // Strictly additive: when the direct resolve works this returns the same
    // Character* it always did, and when the body is unknown it still returns 0.
    // Only "would have failed" becomes "resolved through the proxy". Goes back
    // through the engine rather than trusting the cached pointer, because the
    // engine owns object lifetime and a proxy's block can unload unannounced.
    Character* resolveEventChar(const Key& k) const;
    // Key for an event's ACTOR (the a* fields), so the actor gets the same remap
    // as the subject; a carry has a proxy on BOTH ends often enough to matter.
    static Key actorKeyOf(const EventPacket& ev) {
        Key k; k.t = ev.aType; k.c = ev.aContainer; k.cs = ev.aContainerSerial;
        k.i = ev.aIndex; k.s = ev.aSerial; return k;
    }
    // Protocol 23 recruitment sync state.
    bool recruitSync_;
    // Ownership PINS (protocols 23 + 35): per-hand overrides layered on the
    // tab-rank partition. pinOwned_ = hands WE authored (our recruits, our
    // squad moves): publishOwned streams them regardless of which tab rank
    // their container maps to. pinPeer_ = hands the PEER authored (learned
    // from EVT_RECRUIT / EVT_SQUAD_MOVE): never publish them even if a local
    // census would rank them into a tab we own. This is how an appended
    // (mid-session) tab inherits its authoring side's ownership.
    std::set<Key> pinOwned_;
    std::set<Key> pinPeer_;
    std::map<Key,u32> playerActorOwners_; // admitted squad claim / local partition, not actor streams
    std::set<Key> announcedPlayerActors_;
    u32 playerClaimPeers_;
    u32 playerActorOwner(const Key& actor) const;
    bool validInitialPlayerClaim(GameWorld*, const Key& actor, u32 ownerId, unsigned playerCount) const;
    char          peerNick_[MAX_PLAYERS][64];
    Key           nickHand_[MAX_PLAYERS];
    unsigned char nickHandSet_[MAX_PLAYERS];
    // Local captured hand -> save-stable wire hand (join claim rewrite).
    std::map<Key, Key> publishAsWire_;
    const Key& ownedWireKey(const Key& native) const {
        std::map<Key, Key>::const_iterator wire = publishAsWire_.find(native);
        return wire == publishAsWire_.end() ? native : wire->second;
    }
    // Wire container (the author's platoon) -> THIS client's local container.
    // A join-minted tab has a host-unknown serial, so joinPlayerSquadAt used to
    // dump the body into Безымянные_0 (the leader tab). First member mints a
    // local tab; later members of the same wire tab follow via this alias.
    std::map<std::pair<u32, u32>, std::pair<u32, u32> > peerTabAlias_;
    // Exact native before -> after edges caused by replication, not user moves.
    // Re-platooning can change every hand field, including the serial.
    std::map<Key, std::pair<Key, unsigned long> > moveEcho_;
    // Hands we published as having LEFT our squad. The exit clears the pins and
    // captureSquad stops returning the body, so both drive guards (ownHands_,
    // pinOwned_) go quiet at once and the peer's in-flight tail for that hand
    // can start driving our own just-dead body - which then un-kills it.
    std::map<Key, unsigned long> exitedOwn_;
    enum {
        SQUAD_ECHO_MS      = 2000,  // an insertion echoes on the very next poll
        SQUAD_EXIT_GRACE_MS = 30000 // matches the targets_ prune
    };
    // Protocol 35 squad management sync state. tabRank_ is the container ->
    // rank LATCH: seeded from the first census in sorted order (identical to
    // the legacy ranking at session start), then newly-seen containers append
    // - a mid-session tab cannot reshuffle existing ranks. Cleared on session
    // reset (the reloaded save re-seeds it). rekeyedOld_ stamps hands a
    // re-key RETIRED: their stale stream tail must never author a spawn REQ
    // or accept a mint (the duplicate-proxy race, run 192211).
    bool          squadSync_;
    std::map<std::pair<u32, u32>, unsigned int> tabRank_;
    std::map<Key, unsigned long> rekeyedOld_;
    // Per-TAB ownership verdict, keyed on the container hand and decided ONCE
    // when the tab is first seen. The rank latch above stops ranks reshuffling,
    // but ownership was still read as "is my rank in ownRanks_", and ownRanks_
    // only ever holds 0 (host) or 1 (join) - so a tab appended mid-session got
    // rank 2+ and belonged to NOBODY. Measured 2026-08-03: the join latched
    // rank 2 and rank 3, published neither, and was left with no controllable
    // character. The per-hand pins were supposed to cover this ("an appended tab
    // inherits its authoring side's ownership"), but a pin is per HAND and an
    // EVT_SQUAD_MOVE exit CLEARS it - after which the body fell back to the
    // rank rule and was orphaned. A verdict on the CONTAINER outlives the pins.
    std::map<std::pair<u32, u32>, bool> tabOwned_;
    // Number of tabs present at session-start seeding, i.e. the length of the
    // rank prefix that means the same thing on both clients. Ranks past it are
    // assigned in local first-seen order and DIVERGE (measured: host rank 2 =
    // container 237, join rank 2 = container 443), so rank-keyed WIRE channels
    // must stay inside the prefix even though ownership no longer needs it.
    unsigned int  tabsSeeded_;
    // Fold this tick's distinct sorted containers into the latch (append-only;
    // no-op when squadSync_ is off) and rank one container: latched rank when
    // the gate is on, the legacy per-tick sorted rank otherwise.
    void latchTabs(const std::vector<std::pair<u32, u32> >& ctnrs);
    unsigned int tabRankFor(const std::pair<u32, u32>& key,
                            const std::vector<std::pair<u32, u32> >& ctnrs) const;
    // Decide (once per container) who owns each tab in this tick's census.
    // Session-start tabs use the historical rank rule so the standard two-tab
    // save behaves exactly as before; a tab that appears LATER is attributed to
    // whichever side authored the bodies in it, and falls back to the host so
    // that no tab is ever ownerless.
    void decideTabs(const EntityState* raw, unsigned int nSquad,
                    const std::vector<std::pair<u32, u32> >& ctnrs);
    bool ownsTab(const std::pair<u32, u32>& key, unsigned int rank) const;
    // Is this rank the same tab on both clients? Only true inside the seeded
    // prefix (see tabsSeeded_).
    bool rankIsShared(unsigned int rank) const {
        return tabsSeeded_ != 0 && rank < tabsSeeded_;
    }
    // Replicator carries no role flag - the role IS the ownership partition
    // Plugin.cpp installs (host {0}, join {1}), so owning rank 0 is being host.
    bool isHostRole() const {
        return ownRanks_.empty() || ownRanks_.count(0u) != 0;
    }
    // Shared EVT_RECRUIT / EVT_SQUAD_MOVE receive half: pin the new hand as
    // peer-authored and re-key our local copy of the old hand onto it in
    // proxyByKey_ (restoring it first if host-authority had suppressed it).
    // tag selects the log prefix ("recruit" / "squad").
    void rekeyPeerBody(GameWorld* gw, const Key& oldK, const Key& newK,
                       const char* tag);
    // Phase 1b (cross-game recruit membership): insert the re-keyed body 'c'
    // into THIS client's player squad at the tab named by newK's container, so a
    // recruit/transfer shows in the panel on the PEER too. ownIt selects the
    // ownership pin for the body's ACTUAL local hand: false (default) pins it
    // PEER-owned so control stays with the author (fresh recruit / move into the
    // peer's tab); true pins it OWNED so THIS client controls + streams it (a
    // transfer INTO a tab we own - the control hand-off). Idempotent + tab-aware
    // (a squad-move re-containers an existing member). Shared by the recruit ok=1
    // path, the ok=0 post-mint drain, and the control-flip transfer.
    void insertPeerMember(GameWorld* gw, Character* c, const Key& newK,
                          const char* tag, bool ownIt = false);
    // Hard-snap attribution diagnostics (rubber-banding investigation): one
    // throttled [snap] line per applyRaw teleport with everything needed to
    // classify the cause (gap, source speed+velocity, game speed, slew,
    // whether a walk destination was live). ~4 lines/s max; skipped snaps are
    // counted into the next line.
    void logHardSnap(Character* c, const EntityState& out, const char* kind,
                     float gap, float srcVel, float gate, bool hadDest);
    void logSquadFreeze(Character* c, const EntityState& out, const Driven& d,
                        const char* why, bool haveActual,
                        float ax, float ay, float az,
                        unsigned long now, float gap);
    // After a local drop (reliable EVT_DROP_BODY, heal, or peer-leave sweep):
    // clear the passenger's interp ring, park/applyRaw at the packet (or
    // local) pose, restoreMovement so Havok matches the nametag.
    void settleDroppedBody(GameWorld* gw, const Key& k, Character* who,
                           bool havePose, float x, float y, float z, float heading,
                           const char* why);
    // Thrown/flight (NPC or player ragdoll DROP): host-authoritative pose
    // until the ragdoll rests (or a timeout). beginThrown arms the flag;
    // clearThrown returns ownership to the normal model. tickThrown (host)
    // watches rest/timeout and sends DROP_ARG_LANDING; join uses it as a
    // safety unstick if the landing event never arrives.
    void beginThrown(const Key& k);
    void clearThrown(const Key& k, const char* why);
    bool isThrown(const Key& k) const { return thrown_.find(k) != thrown_.end(); }
    void tickThrown(GameWorld* gw, NetLink& net, u32 ownerId);

    // ---- Phase 3: unified entity lifecycle (join side) ---------------------
    // One explicit, logged state per hand replacing the implicit union of
    // suppressed_/proxyByKey_/drivenChars_/censusHands_ membership tests as
    // the AUDIT view of an entity's journey. The mechanics stay where they
    // were validated (authority passes, mint pipeline, drive tiers); every
    // decision point REPORTS its outcome here, so the log tells one coherent
    // story per hand ("LIFE hand=.. from=.. to=.. reason=..") and the
    // lifecycle oracle can gate on illegal journeys (e.g. a hand stuck in
    // DISCOVERED while mintable, or a body driven while culled).
    enum LifeState {
        LIFE_UNKNOWN = 0,   // never judged (or pruned after leaving interest)
        LIFE_DISCOVERED,    // known to exist (census) but NO local body yet
        LIFE_RESOLVED,      // local body bound (baked resolve / minted proxy),
                            //   not driven this tick
        LIFE_HI,            // driven at near-tier (20 Hz) cadence; PCs live
                            //   here permanently (Phase 3 unification)
        LIFE_MID,           // driven at mid-tier (round-robin) cadence
        LIFE_PARKED,        // local-AI copy under census existence (park
                            //   fallback owns divergence repair)
        LIFE_CULLED         // suppressed (hidden + frozen; census-absent ghost)
    };
    struct Lifecycle {
        u8            state;
        unsigned long sinceMs;   // when the current state was entered
        unsigned long touchMs;   // last confirmation (stale-entry pruning)
        unsigned long stuckLogMs;// last STUCK self-audit line for this hand
        Lifecycle() : state(LIFE_UNKNOWN), sinceMs(0), touchMs(0),
                      stuckLogMs(0) {}
    };
    std::map<Key, Lifecycle> life_;
    static const char* lifeName(int s);
    // Record a state observation for a hand: logs one LIFE line on CHANGE,
    // refreshes touchMs always. Returns the previous state. The UNKNOWN ->
    // PARKED edge is recorded silently (every wilderness NPC's boring birth
    // would otherwise burst hundreds of lines at session start).
    int lifeSet(const Key& k, int to, const char* reason);
    // ~5 s sweep: drop entries not touched for a while (left interest) and
    // self-audit DISCOVERED entries older than STUCK_MS whose census position
    // sits in a locally LOADED zone (mintable but never minted - the
    // "join never sees the raid the host is fighting" failure the lifecycle
    // oracle gates on; an unloaded far zone is a legitimate indefinite defer).
    void lifeSweep(GameWorld* gw, unsigned long now);
    unsigned long lifeSweepMs_;

    // Debug marker HUD labels (KENSHICOOP_DEBUG_MARKERS=1, spike-47 substrate):
    // pin a colored label to each judged body so authority states are visible
    // live - green DRV = host-driven, red HID = suppressed/culled, yellow
    // LOC = local-sim copy that exists in the host census. No-op (single env
    // check) unless the flag is set. Labels are created once per body and
    // re-captioned only on state change.
    // hand carries the identity the KEY cannot: the engine frees Characters and
    // recycles the addresses, so an entry found at a given Character* may belong
    // to an entirely different body, and re-captioning it would drive the
    // previous occupant's label. index/serial name the body the label was made
    // for, and a mismatch means start over.
    struct DebugMarker { void* label; int color; u32 index; u32 serial; };
    std::map<Character*, DebugMarker> debugMarkers_;
    void debugMark(Character* c, int colorId, const char* tag);
    // Lifetime guard (2026-07-11 join crash): the map is keyed by raw
    // Character* the engine can free (and REUSE for a new body, silently
    // stealing the old label). enforceHostAuthority prunes entries whose
    // pointer wasn't vouched live this pass (enumerations / driven / proxy /
    // validated suppressed).
    //
    // Pruning alone is NOT sufficient and 2026-08-03 proved it: it runs on the
    // slow authority cadence, so between a body despawning and the next pass the
    // stale entry sits there as bait for the next allocation at that address -
    // which a mint burst supplies within milliseconds. debugMark therefore checks
    // BOTH halves per use (hand identity here, engine::markerAlive for the label
    // itself, since the label is the GUI's object to destroy, not ours).
    void pruneDebugMarkers(const std::set<Character*>& live);
    // world_parity roster rows: one "SCENARIO WNPC" line for a body, with the
    // task/pelvis/mv/carry parity fields appended (world_parity oracle) after
    // the legacy hand/pos/cls/name schema (travel_parity's parser ignores the
    // extras). cls=pc rows carry the player characters - the class the legacy
    // dumps EXCLUDED, which is how a diverged host-PC position stayed
    // invisible to every automated gate. carry= marks a PASSENGER, whose
    // position is owned by its carrier on both clients and therefore says
    // nothing about its own tracking (see the emitWnpcRow comment). Shared by
    // the host (Publish) and join (Authority) dump sites.
    void emitWnpcRow(Character* c, const EntityState& st, const char* cls);
    // PLATOON FIRST-SIGHT probe (2026-08-02 split_far root cause). The two
    // clients diverge at platoon granularity, not per body: the join's set of
    // hand containers is a strict SUPERSET of the host's (runs 123408/124423:
    // +12 and +7 platoons, none the other way), which at a settlement reads as
    // a duplicate of every role - two Barmen where there is one bar. What that
    // evidence cannot say is WHEN a platoon arrives, and the two explanations
    // need opposite fixes: a platoon present from t=0 on the join alone means
    // the HOST never instantiated it, while one appearing mid-run means the
    // JOIN spawned it live. Logs one line per (container, containerSerial) the
    // first time this client enumerates it, with the elapsed time, the place,
    // and the distance to the nearest interest anchor. Called from both sides'
    // enumeration so the two logs can be diffed directly.
    void notePlatoons(GameWorld* gw, const EntityState* sts, unsigned int n,
                      const char* side);
    std::set<std::pair<unsigned int, unsigned int> > seenPlatoons_;
    unsigned long platoonT0_;   // first notePlatoons call - the elapsed base
    // world_parity PC rows: capture every playerCharacter (both tabs) and
    // emit each as a cls=pc WNPC row. Called inside the auditRows_ dumps on
    // both sides.
    void emitPcRows(GameWorld* gw);
    // v38 census position parking: snap a census-present unstreamed local
    // copy back onto the host's census position once it diverges past
    // censusParkDist_. Called from both authority passes with this tick's
    // live enumeration pointer. Returns the measured drift (u) from the host's
    // census position, or -1 if unknown (no census row / parking disabled) -
    // the census-band AI-freeze uses it to decide when a body is diverging.
    float parkDivergedCopy(GameWorld* gw, Character* c, const EntityState& st, const Key& k);
    // The same reconciliation for a MINTED PROXY, whose census row is keyed by
    // the stream key that minted it rather than by its local hand. Both
    // authority passes exempt proxies from existence judgment; without this
    // they were exempt from position correction as well, and a proxy the host
    // has stopped streaming answers to nothing at all.
    void reconcileProxy(GameWorld* gw, Character* c, const EntityState& st,
                        const std::map<Character*, Key>& keyOf);
    // Phase C capability veto: filter an interest-anchor set down to the
    // anchors this client can actually speak for. An anchor whose zone the
    // LOCAL engine has not loaded (or is still streaming in) is dropped, so
    // the region around it reads as dormant here - the host publishes no
    // census over it and the join suppresses nothing in it. Existence
    // authority over a block your own engine has not materialised is a claim
    // made out of ignorance, and the census carries it as fact.
    //
    // Both clients apply this to the SAME anchor set, so like the attention
    // radius it is evaluated near-identically on each side. If every anchor
    // is vetoed the result is empty and observedAt falls open, which is
    // today's behaviour - the degradation is toward doing what we did before,
    // not toward silence.
    //
    // Writes up to four centers into out[12]; returns the count.
    unsigned int attentionAnchors(GameWorld* gw, const float* raw,
                                  unsigned int nRaw, float* out);
    // Attention gate predicate: is anyone watching (x,y,z)? True if any
    // interest anchor is within attentionRadius_. Anchors come from the
    // caller because they are computed once per tick (engine::interestAnchors
    // writes up to four centers into a float[12]).
    //
    // Hysteresis is asymmetric and latched per hand in attnObs_: a body
    // becomes observed at attentionRadius_ but stays observed out to
    // ATTN_LEAVE_SCALE times that. The two clients evaluate this from anchor
    // sets that are only near-identical (squads move between ticks, camera
    // hints arrive up to a second apart and expire after three), and a body
    // sitting on the threshold would otherwise flip dormant/observed out of
    // phase between them - which is the one state this design cannot hold,
    // since it leaves the join waiting on a census the host stopped writing.
    //
    // attentionRadius_ <= 0 returns true for everything: gate off.
    bool observedAt(const Key& k, const float* anchors, unsigned int nAnchor,
                    float x, float y, float z);
    // The same predicate asked about the PEER rather than about us, over
    // peerAnchors() and its own latch. A census row exists for the peer's
    // benefit, so whether to write one is the peer's attention question - our
    // own verdict is not evidence about what they can see.
    bool observedByPeer(const Key& k, const float* anchors, unsigned int nAnchor,
                        float x, float y, float z);
    bool observedIn(std::map<Key, bool>& obs, bool countFlips, const Key& k,
                    const float* anchors, unsigned int nAnchor,
                    float x, float y, float z);
    // Where the PEER is: one center per squad tab we do NOT own, plus their
    // camera hint. No zone veto - the veto asks "can I enumerate here", and by
    // the time this is consulted we have already enumerated the body. Writes up
    // to four centers into out[12]; returns the count. Zero means we know
    // nothing about the peer, and every caller must fail OPEN on that.
    unsigned int peerAnchors(GameWorld* gw, float* out);
    // KO/death/revive edges from a bodyState sample. The 20 Hz stream used to
    // be the only emitter; an unobserved down NPC never left the attention
    // gate, so the join's local AI stood the corpse. Census (1 Hz) now feeds
    // the same edge detector. k is the hand the peer knows (proxy bind key).
    void emitBodyStateEdges(NetLink& net, u32 ownerId, const Key& k, u16 cur,
                            unsigned long nowPub, bool touchSeen);
    // SpawnInfo.dead -> Driven latches, and knockDown immediately so a mint
    // does not stand for a frame waiting on applyTargets.
    void applySpawnDeadFlag(const Key& k, u8 dead);
public:
    // Presence authority (protocol 49). Publish a claim for each cell our own
    // tabs stand in and drain the peer's, both at ~1 Hz on the reliable
    // channel. No-op with cellAuth_ off, so nothing is on the wire until the
    // feature is armed.
    void syncCellClaims(GameWorld* gw, Inbound& in, NetLink& net, u32 ownerId);
    void setCellAuth(bool on) { cellAuth_ = on; }
    void setCellCollapse(bool on) { cellCollapse_ = on; }
    // DEPRECATED no-op. Combat no longer clamps game speed; the detector still
    // runs for SPEED_IN_COMBAT diagnostics. Kept so Plugin.cpp / env parsing
    // do not need a parallel change.
    void setSpeedCombatCap(bool on) { speedCombatCap_ = on; }
    // Who authors the region containing (x,z)? The claimant, or the HOST when
    // the feature is off, the cell is unclaimed, or the mapping is unavailable.
    // Never returns "nobody" - an unowned region is the case this exists to
    // eliminate.
    u32 authorityFor(GameWorld* gw, float x, float z) const;
    // authorityFor with its reasoning exposed (KENSHICOOP_DEBUG_CENSUS): a
    // client publishing rows for cells it does not stand in is either
    // exercising the deliberate vacated-cell rule or misattributing, and the
    // verdict alone cannot tell those apart. Same answer as authorityFor, which
    // is a thin wrapper over it, plus the cell and one of AUTHSRC_*.
    enum {
        AUTHSRC_NOMAP  = 0,   // no cell mapping - fail-open to host
        AUTHSRC_CLAIM  = 1,   // a tab is standing there now
        AUTHSRC_VACATE = 2,   // cellLastOwner_: claimed once, since left
        AUTHSRC_OPEN   = 3,   // never claimed by anyone - fail-open to host
        AUTHSRC_COLLAPSE = 4, // squads share a cell - the host authors everything
        AUTHSRC_N      = 5
    };
    u32 authoritySrc(GameWorld* gw, float x, float z,
                     int* cx, int* cz, int* src) const;
    // Do WE author it? localId comes from the caller because the Replicator has
    // no NetLink handle of its own.
    bool weAuthor(GameWorld* gw, u32 localId, float x, float z) const {
        return authorityFor(gw, x, z) == localId;
    }
    // Is the PEER currently writing this hand to us? A fresh entry in targets_
    // is the strongest available statement that they consider the body theirs -
    // stronger than a census row, because it is the 20 Hz channel that actually
    // drives the body rather than the 1 Hz one that merely lists it.
    bool peerStreamFresh(const Key& k, unsigned long now) const {
        std::map<Key, Driven>::const_iterator it = targets_.find(k);
        if (it == targets_.end() || it->second.lastSeenMs == 0) return false;
        return (now - it->second.lastSeenMs) <= (unsigned long)PEER_STREAM_FRESH_MS;
    }
private:
    // Recompute claimedCells_ from claimSlots_. Host wins a contested cell.
    void rebuildClaimedCells();
    // Are the squads standing together? True when the host holds at least one
    // claim, the peer holds at least one, and every peer claim names a cell
    // some host claim also names.
    //
    // Reads claimSlots_ rather than claimedCells_ on purpose: the latter has
    // already resolved a shared cell to the host, which would erase the very
    // fact being measured. Slots are one per tab, so the nested scan is over a
    // handful of entries.
    //
    // PURE FUNCTION of claimSlots_, and it has to stay one. Both clients
    // converge on the same slot set, so both derive the same verdict and the
    // same map - the property that already makes host-wins-ties safe. That is
    // also why there is no hysteresis: a remembered "currently collapsed" bit
    // is path-dependent, and two clients reaching one slot set by different
    // routes would disagree about authorship indefinitely. Flapping is damped
    // upstream instead, by the CELL_DWELL_N sample dwell a claim must clear
    // before it moves at all.
    bool claimsCoLocated() const;
    // Should enforcement leave this body alone? True when we author its cell,
    // or when its author has sent us no census to judge against. Restores the
    // body first if a previous author's verdict had it hidden. Always false
    // with cellAuth_ off, which is what keeps the pass bit-identical.
    bool authorHoldsBody(GameWorld* gw, u32 localId, const Key& k,
                         Character* c, float x, float z);
    // Drop attnObs_ latches for hands this tick's enumeration no longer sees,
    // so a long session's map cannot grow without bound.
    void pruneAttention(const std::set<Key>& seen);
    // Phase B: close the attach window if it is due and log what the burst
    // cost. Called once per authority tick.
    void measureAttach(unsigned long now);
    // Census-band AI freeze (KENSHICOOP_CENSUS_FREEZE_AI): suspend the local AI
    // of a census-band body whose drift crossed censusParkDist_, held ~5 s past
    // the last over-threshold tick so the position park can't oscillate it back
    // into fleeing. Divergence-gated: leaves well-tracking census NPCs alone.
    void censusFreezeDivergedAi(Character* c, const Key& k, float drift);
    // Host last-write-wins apply + PKT_SPEED_SET. Pause is independent of
    // `mult` (the pre-pause multiplier is preserved). `reqOwner` is who issued
    // the winning click (future "who sped up" UI).
    void commitSpeedSet(GameWorld* gw, NetLink& net, u32 ownerId,
                        float mult, bool paused, u32 reqOwner, unsigned long now);
    // Phase B: combat-scoped world-NPC vitals (host side). Keys of streamed
    // NPCs that are fighting / being fought / down, with last-qualified time;
    // publishMedical streams their vitals at ~1 Hz while fresh. The join's
    // driven copies are damage-guarded, so the write has nothing local to
    // fight. Also the authority set for TREATMENTS on world NPCs (a join medic
    // bandaging a downed host NPC forwards here).
    std::map<Key, unsigned long> medNpc_;

    // Last-write-wins game-speed. Pause is an independent flag (not min() with
    // 0). speedPeerReq_ is the last join REQ multiplier (log/debug only).
    // speedLastReqOwner_ is who issued the last accepted command (future UI).
    // -1 = not yet known.
    float         speedLastApplied_;   // what WE last wrote (own-write vs user-click detector)
    float         speedMyReq_;         // last local LEVEL multiplier (never 0; -1 = none)
    bool          speedMyPaused_;      // last local pause command
    float         speedPeerReq_;       // host only: last join REQ multiplier (-1 = none)
    bool          speedCombatCap_;     // DEPRECATED: stored, never applied to effective
    bool          speedMyCombat_;      // own-squad in-combat flag (~1 Hz sample)
    bool          speedPeerCombat_;    // host only: the join's reported combat bit
    float         speedLastSet_;       // 0 if paused else multiplier (slew/interp consumers)
    float         speedEffMult_;       // last LWW multiplier (survives pause)
    bool          speedEffPaused_;     // last LWW pause
    u32           speedLastReqOwner_;  // ownerId of last accepted LWW command
    u32           speedSeqOut_;        // per-sender monotonic seq for REQ/SET we send
    sync::SpeedAdmission speedAdmission_; // independent join REQ + host SET sequence scopes
    unsigned long speedLastSendMs_;    // last REQ (join) / SET (host) send, safety resend
    unsigned long speedCombatSampleMs_;// last own-combat sample time
    unsigned long speedCombatHoldMs_;  // last TRUE own-squad combat (hint hysteresis)
    unsigned long speedDebounceUntilMs_; // host: coalesce clicks until this tick
    bool          speedPendHave_;
    float         speedPendMult_;
    bool          speedPendPaused_;
    u32           speedPendOwner_;

    // Protocol 25 game-clock sync state. timeSlew_ is the join's correction
    // multiplier (1.0 = no correction); the speed layer applies effective *
    // timeSlew_ in its quiet writes so the slew and the consensus compose.
    bool          timeSync_;
    bool          timeBrake_;         // host may slow itself for a lagging join
    float         timeSlew_;          // local slew: join >= 1 (catch up),
                                      //   host <= 1 (be caught)
    u32           timeSeqOut_;        // monotonic seq for the PKT_TIME we send
    u32           timeSeqSeen_;       // newest peer sample seq applied
    unsigned long timeLastSendMs_;    // last clock broadcast/report
    unsigned long timeLastLogMs_;     // offset/brake log throttle
    // The engine speed the slewed value was derived from; lets the enforcement
    // distinguish "our slewed write" from a real user click.
    float         timeSlewApplied_;   // join: last effective*slew written (-1 = none)
    bool bootstrapHold_;
    u32 readyLoadIdOut_;
    u32 peerReadyLoadIds_[MAX_PLAYERS];
    // The consensus effective with the clock slew folded in (what the quiet
    // writes actually drive; clamped to the engine's sane speed range).
    float slewedEffective(float eff) const {
        if (eff <= 0.01f) return eff; // paused: never slewed
        float s = eff * timeSlew_;
        if (s > 5.0f)  s = 5.0f;
        if (s < 0.05f) s = 0.05f;
        return s;
    }

    // Protocol 21 runtime-spawn proxy replication state.
    bool spawnSync_;
    // JOIN: streamed hand -> locally-minted proxy body. Checked at the
    // applyTargets resolve choke point when engine::resolve fails, so a bound
    // proxy inherits the ENTIRE world-NPC drive path (AI-suspend, damage
    // guard, combat rendering, down/death latches). The proxy's own LOCAL
    // hand never matches the streamed key; enforceHostAuthority recognises it
    // by pointer via drivenChars_ (hide on stale stream / restore on return
    // come free from the existing hysteresis).
    std::map<Key, Character*> proxyByKey_;

    // Bodies THIS client created (successful mints only). Bound proxies come from
    // two places now - minted, or ADOPTED from the population we generated
    // ourselves - and every teardown that destroys a proxy must tell them apart:
    // destroying an adopted body deletes one of our own townspeople, and the
    // peer-left path would have deleted a whole town's worth at once. Keyed by
    // pointer rather than by stream key deliberately: re-key migrations move keys
    // between bodies, but "did we create this" is a property of the body.
    std::set<Character*> mintedBodies_;

    // Destroy 'c' only if we minted it, and say whether we did. An adopted body is
    // left standing and merely unbound - the local engine owns it again, and its
    // AI resumes on the next tick that does not drive it.
    bool destroyIfMinted(GameWorld* gw, Character* c);
    // Lifetime guard (2026-07-11 join crash): the ENGINE owns the proxy body
    // and can despawn it (zone streaming, cleanup) while proxyByKey_ still
    // holds the pointer - every later touch would be a use-after-free.
    // syncSpawns runs a ~1 s liveness sweep: SEH-read each pointer's current
    // hand and resolve it back; anything but the same pointer unbinds the
    // entry untouched.
    // JOIN: per-hand request state - debounce, retry cap, negative-reply
    // backoff (deniedMs = when the host said "can't resolve either" or the
    // local proxy spawn failed; retried only after a long cooldown).
    struct SpawnReqState {
        unsigned long lastSendMs; unsigned int sends; unsigned long deniedMs;
        // Census-mint far-deferral (2026-07-11): the host's reply resolved the
        // hand but its position was outside the mint radius. NOT a denial -
        // the NPC may be walking toward us - so re-ask on a short cadence
        // instead of the long deniedMs cooldown, and reset the send cap so a
        // slow approach can't exhaust it.
        unsigned long farMs;
        // Phase 1 spawn parity: the REQ came from the census-missing scan (the
        // hand is host-census-vouched). Census-sourced replies may FAR-MINT
        // beyond the radius gate when the reply position sits in a locally
        // LOADED zone (an unresolvable hand there is a genuine runtime spawn).
        bool fromCensus;
        // First time the census-missing scan saw this hand unresolvable. The
        // far mint requires a sustained miss (FAR_MINT_ARM_MS): a zone can
        // report loaded a few seconds before its baked bodies resolve, and
        // minting inside that window stands a short-lived double (run
        // 20260712_092921: 8/12 far mints DUPE-HEALed within 3 s). Runtime
        // spawns never resolve locally, so they pass the dwell unharmed.
        unsigned long firstMissMs;
        // Phase 1b: this REQ fulfills a force-REQ recruit/move (rekeyPeerBody
        // ok=0). It rides the fromCensus proximity bypass, but a reliable
        // EVT_RECRUIT PROVES it is a distinct host body, so it must SKIP the
        // census same-template dupe guard (which is for UNcorrelated census
        // hands). Without this the runtime recruit defers forever behind a
        // same-template twin (recruit_sync run 094401).
        bool forceReq;
        u32 targetOwner;
        SpawnReqState() : lastSendMs(0), sends(0), deniedMs(0), farMs(0),
                          fromCensus(false), firstMissMs(0), forceReq(false), targetOwner(OWNER_ID_ALL) {}
    };
    std::map<Key, SpawnReqState> spawnReq_;
    // Spawn INFO replies waiting on the per-tick mint budget. Drain keeps
    // leftovers so a raid does not appear as 4 bodies in one frame.
    std::deque<InboundSpawnInfo> spawnInfoPend_;
    // JOIN: hands applyTargets failed to resolve this tick, with the streamed
    // position (the request-authoring queue; proximity-gated in syncSpawns so
    // a far unloaded BAKED zone doesn't breed duplicate proxies). fromCensus
    // entries came from the census-missing scan instead of the stream: they
    // carry NO position (the census is a bare hand list), so the send-side
    // proximity gate is skipped and the mint decision moves to the reply
    // (which carries the host's authoritative position).
    struct UnresolvedHand {
        float x, y, z; bool fromCensus;
        // Phase 1b: force-REQ recruit/move hand (reliable-edge correlated) -
        // skips the mint-side same-template dupe guard.
        bool forceReq;
        UnresolvedHand() : x(0), y(0), z(0), fromCensus(false), forceReq(false) {}
    };
    std::map<Key, UnresolvedHand> unresolvedHands_;
    // Recruited/re-keyed hands awaiting a native body after a reliable edge.
    // Force the spawn request regardless of the ordinary proximity gate.
    // Entries retain the destination ownership verdict until a real body binds.
    // Never pin an unresolved owned hand: that would veto its own spawn request.
    std::map<Key, bool> forceReqHands_;
    struct ActorHandoff {
        u32 source, destination;
        unsigned int localHand[5]; // giver's exact native hand, never a cached pointer
        ActorHandoff() : source(OWNER_ID_ALL), destination(OWNER_ID_ALL) {
            memset(localHand,0,sizeof(localHand));
        }
    };
    std::map<Key,ActorHandoff> actorHandoffs_;
    // JOIN: census-mint reach (see setSpawnMintRadius) + the census-missing
    // scan throttle (the resolve sweep over censusHands_ runs at ~0.5 Hz, not
    // per tick).
    float         spawnMintRadius_;
    float         adoptRadius_;
    // Adoptions performed (census row bound to a body we already had). Reported
    // on the proxy telemetry line so a run says how much of a town was adopted
    // rather than minted.
    unsigned long censusAdopts_;
    unsigned long censusScanMs_;
    // Phase 0 telemetry: hands already reported unresolved (log once per hand).
    std::set<Key> spawnLogged_;
    // HOST: per-hand reply throttle (a re-request within the window is a
    // duplicate in flight, not a new question).
    std::map<std::pair<u32,Key>, unsigned long> spawnReplyMs_;
    // JOIN: last "SCENARIO PROXY ..." telemetry emit (~2 Hz while proxies live).
    unsigned long spawnPosLogMs_;

    // Divergence-gated authority state (step 4).
    bool                 gateAuthority_;
    unsigned long        trustLogTick_;
    unsigned long        trustGrants_;   // trusted-mode entries this run
    unsigned long        trustRevokes_;  // trusted-mode exits (divergence/drift)
};

} // namespace coop

#endif // KENSHICOOP_REPLICATOR_H

// ScenarioInventory.cpp - container/inventory scenarios (monolith split from
// Scenario.cpp, 2026-07-12): inv_order, inv_bidir, trade_probe, trade_peer,
// inv_equip/inv_reequip, inv_wpnseq, inv_addequip, wpn_relocate, and the
// protocol-46 item-loss regressions inv_overflow / inv_dropfull. Classes are
// TU-private (anonymous namespace); only makeInventoryScenario
// (ScenarioSupport.h) is exported.
// Must NOT: change any SCENARIO log string (oracle API, resources/CODE_MAP.md).

#include "ScenarioSupport.h"
#include "../game/InventoryTransactionBridge.h"
#include <algorithm>
#include <cstdlib>

namespace coop {
namespace {

// Phase 4a: container-contents (inventory) replication. Both clients anchor on the
// SAME container (v1: the leader's own inventory - a save-stable hand that resolves
// cross-client). Each samples its LOCAL container's contents (count + order-
// independent content hash) every 500 ms; the host performs a LIVE add mid-run. The
// join must (a) observe a content CHANGE (>=2 distinct hashes - proving it wasn't a
// static loaded state) and (b) end with MORE items than its own baseline. The runner
// additionally cross-checks the host's and join's FINAL hashes match (same multiset).
class InventorySyncScenario : public TimedScenario {
public:
    InventorySyncScenario()
        : TimedScenario("inv_order", 0), haveContainer_(false), added_(false), lastLogMs_(0),
          samples_(0), distinct_(0), firstCount_(0), lastCount_(0),
          firstHash_(0), lastHash_(0), prevHash_(0) {
        for (int i = 0; i < 5; ++i) cHand_[i] = 0;
    }

    virtual void onStart(const ScenarioContext& ctx) {
        haveContainer_ = engine::pickInventoryContainer(ctx.gw, cHand_);
        char b[160];
        _snprintf(b, sizeof(b) - 1,
            "SCENARIO INV anchor have=%d hand=%u,%u,%u,%u,%u",
            haveContainer_ ? 1 : 0, cHand_[0], cHand_[1], cHand_[2], cHand_[3], cHand_[4]);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (haveContainer_ && (ctx.elapsedMs - lastLogMs_ >= 500 || lastLogMs_ == 0)) {
            lastLogMs_ = ctx.elapsedMs;

            InvItemEntry items[INV_ITEMS_MAX];
            unsigned int hash = 0;
            unsigned int n = engine::captureContainerContents(
                ctx.gw, cHand_, items, INV_ITEMS_MAX, &hash);

            if (samples_ == 0) { firstCount_ = n; firstHash_ = hash; prevHash_ = hash; }
            else if (hash != prevHash_) { ++distinct_; prevHash_ = hash; }
            lastCount_ = n; lastHash_ = hash; ++samples_;

            char b[160];
            _snprintf(b, sizeof(b) - 1,
                "SCENARIO INV %s t=%lu count=%u hash=%u",
                ctx.isHost ? "MEMBER" : "RECV",
                (unsigned long)ctx.elapsedMs, n, hash);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);

            // Host performs the LIVE add once, after a short baseline window. The
            // content-change then rides the reliable snapshot channel to the join.
            if (ctx.isHost && !added_ && ctx.elapsedMs >= ADD_MS) {
                added_ = true;
                char sid[48]; sid[0] = '\0';
                int got = engine::addTestItemsToContainer(ctx.gw, cHand_, 1, sid, sizeof(sid));
                char m[200];
                _snprintf(m, sizeof(m) - 1,
                    "SCENARIO INV ADD added=%d sid='%s'", got, sid[0] ? sid : "(none)");
                m[sizeof(m) - 1] = '\0'; coop::logLine(m);
            }
        }

        // Host outlives the join so its stream/snapshot never goes stale mid-window.
        unsigned long dur = ctx.isHost ? HOST_DURATION_MS : JOIN_DURATION_MS;
        if (ctx.elapsedMs >= dur) {
            // Host: it performed the live add. Join: it ended holding synced (non-empty)
            // content. The launch stagger means the join may start sampling AFTER the
            // add already propagated (so it never sees the 0->1 edge itself); the
            // runner's INV-SYNC oracle is the authoritative cross-client proof
            // (host live-change + host/join final-hash match). distinct_ is advisory.
            if (ctx.isHost) passed_ = haveContainer_ && added_;
            else            passed_ = haveContainer_ && (lastCount_ > 0) && (lastHash_ != 0);
            return true;
        }
        return false;
    }

private:
    static const unsigned long HOST_DURATION_MS = 40000; // outlive the join's window
    static const unsigned long JOIN_DURATION_MS = 24000;
    static const unsigned long ADD_MS           = 8000;  // baseline, then add live

    bool          haveContainer_;
    bool          added_;
    unsigned long lastLogMs_;
    unsigned int  cHand_[5];
    unsigned int  samples_;
    unsigned int  distinct_;   // count of content-hash changes observed
    unsigned int  firstCount_;
    unsigned int  lastCount_;
    unsigned int  firstHash_;
    unsigned int  lastHash_;
    unsigned int  prevHash_;
};

// inv_bidir (Phase 4a, BIDIRECTIONAL container-contents): each client mutates ONLY the
// inventory of a squad member it OWNS (host = tab-rank 0, join = tab-rank 1 - the same
// partition the Replicator streams on) and samples BOTH squad-tab containers every
// 500 ms, logging OWN (authoritative) and PEER (reconciled) lines keyed by rank. Each
// side runs an ADD-then-REMOVE sequence with a DISTINCT net delta (host -> +2, join ->
// +1) so the runner's per-rank convergence check is unambiguous and removals (not just
// adds) must propagate. The runner cross-checks, per rank, that the NON-authoring side
// converged to the author's FINAL contents - proving inventory flows both ways with no
// loss/dupe on the supported (owned-container) path. Requires a shared save with >=2
// squad tabs (rank 0 and rank 1).
class InventoryBidirScenario : public TimedScenario {
public:
    InventoryBidirScenario()
        : TimedScenario("inv_bidir", 0), haveOwn_(false), added_(false), removed_(false),
          lastLogMs_(0), samples_(0), ownRank_(0),
          firstOwnCount_(0), lastOwnCount_(0), prevOwnHash_(0), distinctOwn_(0) {
        for (int i = 0; i < 5; ++i) ownHand_[i] = 0;
    }

    virtual void onStart(const ScenarioContext& ctx) {
        ownRank_ = ctx.isHost ? 0u : 1u;
        haveOwn_ = resolveRankContainer(ctx.gw, ownRank_, ownHand_);
        char b[160];
        _snprintf(b, sizeof(b) - 1,
            "SCENARIO INVB anchor own_rank=%u have=%d hand=%u,%u,%u,%u,%u",
            ownRank_, haveOwn_ ? 1 : 0,
            ownHand_[0], ownHand_[1], ownHand_[2], ownHand_[3], ownHand_[4]);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (ctx.elapsedMs - lastLogMs_ >= 500 || lastLogMs_ == 0) {
            lastLogMs_ = ctx.elapsedMs;
            // Sample BOTH squad-tab containers so each client logs its OWN container
            // (authoritative truth it streams) and the PEER's (the one it reconciles).
            for (unsigned int rank = 0; rank < 2; ++rank) {
                unsigned int cHand[5];
                if (!resolveRankContainer(ctx.gw, rank, cHand)) continue;
                InvItemEntry items[INV_ITEMS_MAX];
                unsigned int hash = 0;
                unsigned int n = engine::captureContainerContents(
                    ctx.gw, cHand, items, INV_ITEMS_MAX, &hash);
                const char* role = (rank == ownRank_) ? "OWN" : "PEER";
                if (rank == ownRank_) {
                    if (samples_ == 0) { firstOwnCount_ = n; prevOwnHash_ = hash; }
                    else if (hash != prevOwnHash_) { ++distinctOwn_; prevOwnHash_ = hash; }
                    lastOwnCount_ = n; ++samples_;
                }
                char b[160];
                _snprintf(b, sizeof(b) - 1,
                    "SCENARIO INVB r=%u %s t=%lu count=%u hash=%u",
                    rank, role, (unsigned long)ctx.elapsedMs, n, hash);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }

            // Mutate ONLY our OWN container: ADD a burst, then REMOVE part of it. The
            // remove forces the peer to converge DOWN (not just up), so a removal that
            // failed to propagate would leave the peer stuck above the author's count.
            if (haveOwn_) {
                int addN = ctx.isHost ? 3 : 2; // host ends +2 over baseline, join ends +1
                int remN = 1;
                if (!added_ && ctx.elapsedMs >= ADD_MS) {
                    added_ = true;
                    char sid[48]; sid[0] = '\0';
                    int got = engine::addTestItemsToContainer(ctx.gw, ownHand_, addN, sid, sizeof(sid));
                    char m[200];
                    _snprintf(m, sizeof(m) - 1,
                        "SCENARIO INVB ADD r=%u n=%d sid='%s'", ownRank_, got, sid[0] ? sid : "(none)");
                    m[sizeof(m) - 1] = '\0'; coop::logLine(m);
                }
                if (added_ && !removed_ && ctx.elapsedMs >= REM_MS) {
                    removed_ = true;
                    int got = engine::removeTestItemsFromContainer(ctx.gw, ownHand_, remN);
                    char m[160];
                    _snprintf(m, sizeof(m) - 1, "SCENARIO INVB REM r=%u n=%d", ownRank_, got);
                    m[sizeof(m) - 1] = '\0'; coop::logLine(m);
                }
            }
        }

        unsigned long dur = ctx.isHost ? HOST_DURATION_MS : JOIN_DURATION_MS;
        if (ctx.elapsedMs >= dur) {
            // In-plugin verdict only confirms the scenario EXECUTED (resolved its owned
            // container, sampled, and - on each side - performed its add+remove). The
            // runner's per-rank cross-client convergence check (Test-InventoryBidir) is
            // the authoritative no-loss/no-dupe gate.
            passed_ = haveOwn_ && (samples_ > 0) && added_ && removed_;
            return true;
        }
        return false;
    }

private:
    // Resolve the lowest-hand squad member whose squad-tab CONTAINER has the given rank
    // (distinct hand-containers, sorted - the SAME key the Replicator partitions on) and
    // write its object hand (== its personal-inventory container hand) to out.
    static bool resolveRankContainer(GameWorld* gw, unsigned int rank, unsigned int out[5]) {
        for (int i = 0; i < 5; ++i) out[i] = 0;
        EntityState sq[MAX_SQUAD];
        unsigned int n = engine::captureSquad(gw, /*leaderOnly*/ false, sq, MAX_SQUAD);
        if (n == 0) return false;
        int best = -1;
        for (unsigned int i = 0; i < n; ++i) {
            int cr = containerRankOf(sq, n, i);
            if (cr < 0 || (unsigned int)cr != rank) continue;
            if (best < 0 || handLess(sq[i], sq[best])) best = (int)i;
        }
        if (best < 0) return false;
        out[0] = sq[best].hType; out[1] = sq[best].hContainer;
        out[2] = sq[best].hContainerSerial; out[3] = sq[best].hIndex; out[4] = sq[best].hSerial;
        return true;
    }
    static bool handLess(const EntityState& a, const EntityState& b) {
        if (a.hType != b.hType) return a.hType < b.hType;
        if (a.hContainer != b.hContainer) return a.hContainer < b.hContainer;
        if (a.hContainerSerial != b.hContainerSerial) return a.hContainerSerial < b.hContainerSerial;
        if (a.hIndex != b.hIndex) return a.hIndex < b.hIndex;
        return a.hSerial < b.hSerial;
    }
    static bool ctnrLess(const EntityState& a, const EntityState& b) {
        if (a.hContainer != b.hContainer) return a.hContainer < b.hContainer;
        return a.hContainerSerial < b.hContainerSerial;
    }
    static bool ctnrEq(const EntityState& a, const EntityState& b) {
        return a.hContainer == b.hContainer && a.hContainerSerial == b.hContainerSerial;
    }
    static int containerRankOf(const EntityState* sq, unsigned int n, unsigned int i) {
        EntityState distinct[MAX_SQUAD]; unsigned int dn = 0;
        for (unsigned int a = 0; a < n; ++a) {
            bool seen = false;
            for (unsigned int b = 0; b < dn; ++b) if (ctnrEq(distinct[b], sq[a])) { seen = true; break; }
            if (!seen && dn < MAX_SQUAD) distinct[dn++] = sq[a];
        }
        for (unsigned int a = 1; a < dn; ++a)
            for (unsigned int b = a; b > 0 && ctnrLess(distinct[b], distinct[b-1]); --b) {
                EntityState t = distinct[b]; distinct[b] = distinct[b-1]; distinct[b-1] = t;
            }
        for (unsigned int b = 0; b < dn; ++b) if (ctnrEq(distinct[b], sq[i])) return (int)b;
        return -1;
    }

    static const unsigned long HOST_DURATION_MS = 44000; // outlive the join's window
    static const unsigned long JOIN_DURATION_MS = 28000;
    static const unsigned long ADD_MS           = 8000;  // baseline, then add
    static const unsigned long REM_MS           = 14000; // then remove part of it

    static const unsigned int  MAX_SQUAD        = 32;

    bool          haveOwn_;
    bool          added_;
    bool          removed_;
    unsigned long lastLogMs_;
    unsigned int  samples_;
    unsigned int  ownRank_;
    unsigned int  ownHand_[5];
    unsigned int  firstOwnCount_;
    unsigned int  lastOwnCount_;
    unsigned int  prevOwnHash_;
    unsigned int  distinctOwn_;
};

// trade_probe (protocol-36 BASELINE, evidence not a gate): characterize what happens
// TODAY when a player performs a direct CROSS-OWNER drag - the field-reported dupe /
// wipe / weapon-vanish. The HOST plays the "dragger": it locally relocates real items
// between the join-owned (rank 1) and host-owned (rank 0) squad containers via
// engine::moveItemBetweenContainers (the same engine mutation the UI drag performs),
// which violates the single-writer inventory model on purpose:
//   TAKE  @16s: 1 common item  rank1 -> rank0  (drag OUT of the peer's bag)
//   GIVE  @26s: 1 common item  rank0 -> rank1  (drag INTO the peer's bag)
//   WTAKE @36s: 1 WEAPON       rank1 -> rank0  (the vanish case: no fabrication path)
//   ATAKE @46s: 1 ARMOUR       rank1 -> rank0  (the GRADE case, below)
// Both clients seed their OWN container @6s (join +3 / host +2 commons) so material
// exists, and sample BOTH containers every 500 ms, logging per-container count/hash
// plus the tracked probe-item, weapon and armour quantities. The runner's Test-TradeProbe
// reads the series from both logs and reports the conservation outcome per move
// (dupe / loss / clean) - the log IS the deliverable; nothing here gates sync quality.
// GRADE: the armour leg exists because a traded item was arriving on the peer at the wrong
// quality - Masterwork landing as something plainer. Kenshi's named grades are points on a
// 1-100 craft level baked into Gear at construction, while the inventory wire carries only
// the Item::quality float, which the fabricate path writes back verbatim. So a rebuilt copy
// agreed on quality and disagreed on the grade the player actually reads, and the existing
// qual= assertions (weapon_loot) could not see it because they compare the same field the
// fabricate path patches. The leg therefore samples BOTH numbers per container - aq (the
// wire's bucket) and alv (getLevel(), the grade source) - and Test-TradePeer gates alv
// across clients and against its pre-drag baseline:
//   pick   @first sample: a NOVEL armour template, held by neither tab
//   seed   @12s (JOIN):   mint it into the join's OWN tab at level 95 (Masterwork),
//                         through the engine factory rather than the sync's fabricate
//                         path, so the reference is graded correctly even with the fix off
//   ATAKE  @46s (HOST):   drag it rank1 -> rank0
// The host can only obtain its copy through the inventory snapshot channel, so a grade
// dropped on fabricate shows up as host and join disagreeing on alv. Armour rather than a
// weapon because armour is also the case whose material spec has to resolve for the
// rebuilt piece to keep its stats.
class TradeScenario : public TimedScenario {
public:
    explicit TradeScenario(bool peer)
        : TimedScenario(peer ? "trade_peer" : "trade_probe", 0),
          peer_(peer), tag_(peer ? "TRDE" : "TRDP"),
          hostDur_(peer ? 78000UL : 68000UL), joinDur_(peer ? 64000UL : 52000UL),
          lastLogMs_(0), samples_(0),
          seedDone_(false), takeDone_(false), giveDone_(false), wpnDone_(false),
          armDone_(false),
          probeType_(0), wpnType_(0), wpnLatched_(false), armLatched_(false),
          armSeeded_(false), armBaseDone_(false),
          firstDone_(false), firstWpn0_(0), firstWpn1_(0),
          lastWpn0_(0), lastWpn1_(0),
          firstArm0_(0), firstArm1_(0), lastArm0_(0), lastArm1_(0) {
        probeSid_[0] = '\0'; wpnSid_[0] = '\0'; armSid_[0] = '\0';
        for (int r = 0; r < 2; ++r) { rankHave_[r] = false; for (int k = 0; k < 5; ++k) rankHand_[r][k] = 0; }
    }

    virtual void onStart(const ScenarioContext& ctx) {
        for (unsigned int r = 0; r < 2; ++r)
            rankHave_[r] = resolveRankContainer(ctx.gw, r, rankHand_[r]);
        engine::commonTestItemSid(ctx.gw, probeSid_, sizeof(probeSid_), &probeType_);
        char b[200];
        _snprintf(b, sizeof(b) - 1,
            "SCENARIO %s anchor host=%d r0=%d r1=%d probeSid='%s' probeType=%u",
            tag_, ctx.isHost ? 1 : 0, rankHave_[0] ? 1 : 0, rankHave_[1] ? 1 : 0,
            probeSid_[0] ? probeSid_ : "(none)", probeType_);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (ctx.elapsedMs - lastLogMs_ >= 500 || lastLogMs_ == 0) {
            lastLogMs_ = ctx.elapsedMs;
            // Latch the tracked WEAPON deterministically on BOTH clients: the
            // lexicographically smallest weapon sid in the join-owned (rank 1)
            // container at first sample. Same save -> same pick on each side, so
            // the two logs track the same item without exchanging anything.
            if (!wpnLatched_ && rankHave_[1]) latchWeapon(ctx.gw);
            // Armour tracking is trade_peer's (the grade gate); trade_probe is a frozen
            // baseline and keeps its three drags, logging arm=0 aq=-1 alv=-1 throughout.
            if (peer_ && !armLatched_ && rankHave_[0] && rankHave_[1]) pickArmour(ctx.gw);
            int wpnNow[2] = { 0, 0 };
            int armNow[2] = { 0, 0 };
            bool sampledBoth = true;
            for (unsigned int rank = 0; rank < 2; ++rank) {
                if (!rankHave_[rank]) { sampledBoth = false; continue; }
                InvItemEntry items[INV_ITEMS_MAX];
                unsigned int hash = 0;
                unsigned int n = engine::captureContainerContents(
                    ctx.gw, rankHand_[rank], items, INV_ITEMS_MAX, &hash);
                if (n == 0) sampledBoth = false;
                int probeQty = 0, wpnQty = 0, armQty = 0;
                for (unsigned int i = 0; i < n; ++i) {
                    if (probeSid_[0] && items[i].itemType == probeType_ &&
                        strcmp(items[i].stringID, probeSid_) == 0)
                        probeQty += (int)items[i].quantity;
                    if (wpnSid_[0] && items[i].itemType == WEAPON_CAT &&
                        strcmp(items[i].stringID, wpnSid_) == 0)
                        wpnQty += (int)items[i].quantity;
                    if (armSid_[0] && items[i].itemType == ARMOUR_CAT &&
                        strcmp(items[i].stringID, armSid_) == 0)
                        armQty += (int)items[i].quantity;
                }
                wpnNow[rank] = wpnQty;
                armNow[rank] = armQty;
                // The tracked armour's GRADE, both ways of reading it, so the oracle can
                // see them diverge: aq is the wire's bucket (Item::quality * 100), alv is
                // getLevel() - the craft level the displayed grade comes from. Both -1
                // when this container does not hold the piece.
                int armQual = -1, armLvl = -1;
                if (armSid_[0] && armQty > 0)
                    engine::readGearGradeBySid(ctx.gw, rankHand_[rank], armSid_,
                                               ARMOUR_CAT, &armQual, &armLvl);
                char b[260];
                _snprintf(b, sizeof(b) - 1,
                    "SCENARIO %s r=%u %s t=%lu count=%u hash=%u probe=%d wpn=%d "
                    "arm=%d aq=%d alv=%d",
                    tag_, rank, (ctx.isHost == (rank == 0)) ? "OWN" : "PEER",
                    (unsigned long)ctx.elapsedMs, n, hash, probeQty, wpnQty,
                    armQty, armQual, armLvl);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                ++samples_;
            }
            // trade_peer conservation tracking; inert in probe mode (emits nothing).
            if (sampledBoth) {
                if (!firstDone_ && wpnLatched_) {
                    firstDone_ = true;
                    firstWpn0_ = wpnNow[0]; firstWpn1_ = wpnNow[1];
                }
                // The armour baseline waits for the seeded piece to EXIST. It is minted
                // mid-run, so a baseline taken at the first sample would read 0 and the
                // conservation check would score the mint itself as a duplication.
                if (!armBaseDone_ && (armNow[0] + armNow[1]) > 0) {
                    armBaseDone_ = true;
                    firstArm0_ = armNow[0]; firstArm1_ = armNow[1];
                }
                lastWpn0_ = wpnNow[0]; lastWpn1_ = wpnNow[1];
                lastArm0_ = armNow[0]; lastArm1_ = armNow[1];
            }

            // Seed material into the container each side OWNS (ordinary, supported
            // single-writer adds - these also prove baseline sync is alive).
            if (!seedDone_ && ctx.elapsedMs >= SEED_MS) {
                seedDone_ = true;
                unsigned int ownRank = ctx.isHost ? 0u : 1u;
                if (rankHave_[ownRank]) {
                    char sid[48]; sid[0] = '\0';
                    int got = engine::addTestItemsToContainer(
                        ctx.gw, rankHand_[ownRank], ctx.isHost ? 2 : 3, sid, sizeof(sid));
                    char m[200];
                    _snprintf(m, sizeof(m) - 1, "SCENARIO %s SEED r=%u n=%d sid='%s'",
                              tag_, ownRank, got, sid[0] ? sid : "(none)");
                    m[sizeof(m) - 1] = '\0'; coop::logLine(m);
                }
            }

            // The graded reference piece, minted by its OWNER (the join) into rank 1.
            if (peer_ && !ctx.isHost && !armSeeded_ && armLatched_ &&
                ctx.elapsedMs >= ARM_SEED_MS && rankHave_[1]) {
                seedArmour(ctx.gw);
            }

            // The cross-owner drags: HOST only (the "player A" of the field report).
            if (ctx.isHost && probeSid_[0] && rankHave_[0] && rankHave_[1]) {
                if (!takeDone_ && ctx.elapsedMs >= TAKE_MS) {
                    takeDone_ = true;
                    int got = engine::moveItemBetweenContainers(
                        ctx.gw, rankHand_[1], rankHand_[0], probeSid_, probeType_, 1);
                    logMove("TAKE", got, probeSid_);
                }
                if (!giveDone_ && ctx.elapsedMs >= GIVE_MS) {
                    giveDone_ = true;
                    int got = engine::moveItemBetweenContainers(
                        ctx.gw, rankHand_[0], rankHand_[1], probeSid_, probeType_, 1);
                    logMove("GIVE", got, probeSid_);
                }
                if (!wpnDone_ && ctx.elapsedMs >= WPN_MS) {
                    wpnDone_ = true;
                    int got = wpnSid_[0]
                        ? engine::moveItemBetweenContainers(
                              ctx.gw, rankHand_[1], rankHand_[0], wpnSid_, WEAPON_CAT, 1)
                        : -1; // no weapon found in the join-owned container
                    logMove("WTAKE", got, wpnSid_[0] ? wpnSid_ : "(none)");
                }
                if (peer_ && !armDone_ && ctx.elapsedMs >= ARM_MS) {
                    armDone_ = true;
                    int got = armSid_[0]
                        ? engine::moveItemBetweenContainers(
                              ctx.gw, rankHand_[1], rankHand_[0], armSid_, ARMOUR_CAT, 1)
                        : -1; // no reference armour was picked/seeded
                    logMove("ATAKE", got, armSid_[0] ? armSid_ : "(none)");
                }
            }
        }

        unsigned long dur = ctx.isHost ? hostDur_ : joinDur_;
        if (ctx.elapsedMs >= dur) {
            bool executed = rankHave_[0] && rankHave_[1] && samples_ > 0 && seedDone_ &&
                            (!ctx.isHost || (takeDone_ && giveDone_ && wpnDone_ &&
                                             (!peer_ || armDone_)));
            if (!peer_) {
                // trade_probe: verdict = the probe EXECUTED (containers resolved,
                // sampled, and - on the host - all three cross-owner drags fired). The
                // BEHAVIOR it recorded is judged by the runner's evidence report.
                passed_ = executed;
                return true;
            }
            // trade_peer: additionally gate LOCAL weapon conservation - total
            // unchanged (no vanish, no dupe) and, once a weapon was actually tracked,
            // it ended up in rank 0 (moved, not vanished).
            bool wpnOk = true;
            if (firstDone_ && wpnSid_[0]) {
                wpnOk = (lastWpn0_ + lastWpn1_) == (firstWpn0_ + firstWpn1_) &&
                        lastWpn0_ == firstWpn0_ + 1 && lastWpn1_ == firstWpn1_ - 1;
            }
            // Armour CONSERVATION only. Whether the grade survived is a cross-client
            // comparison, and neither client can see the other's alv - that judgement is
            // Test-TradePeer's, from both logs.
            bool armOk = true;
            if (armBaseDone_ && armSid_[0]) {
                armOk = (lastArm0_ + lastArm1_) == (firstArm0_ + firstArm1_) &&
                        lastArm0_ == firstArm0_ + 1 && lastArm1_ == firstArm1_ - 1;
            }
            char m[320];
            _snprintf(m, sizeof(m) - 1,
                "SCENARIO TRDE verdict executed=%d wpnOk=%d wpn r0 %d->%d r1 %d->%d sid='%s'"
                " armOk=%d arm r0 %d->%d r1 %d->%d armSid='%s'",
                executed ? 1 : 0, wpnOk ? 1 : 0, firstWpn0_, lastWpn0_,
                firstWpn1_, lastWpn1_, wpnSid_[0] ? wpnSid_ : "(none)",
                armOk ? 1 : 0, firstArm0_, lastArm0_, firstArm1_, lastArm1_,
                armSid_[0] ? armSid_ : "(none)");
            m[sizeof(m) - 1] = '\0'; coop::logLine(m);
            passed_ = executed && wpnOk && armOk;
            return true;
        }
        return false;
    }

private:
    void latchWeapon(GameWorld* gw) {
        InvItemEntry items[INV_ITEMS_MAX];
        unsigned int hash = 0;
        unsigned int n = engine::captureContainerContents(
            gw, rankHand_[1], items, INV_ITEMS_MAX, &hash);
        if (n == 0) return;          // container not readable yet - retry next sample
        wpnLatched_ = true;          // readable: latch now even if it holds no weapon
        for (unsigned int i = 0; i < n; ++i) {
            if (items[i].itemType != WEAPON_CAT) continue;
            if (!wpnSid_[0] || strcmp(items[i].stringID, wpnSid_) < 0) {
                strncpy(wpnSid_, items[i].stringID, sizeof(wpnSid_) - 1);
                wpnSid_[sizeof(wpnSid_) - 1] = '\0';
                wpnType_ = items[i].itemType;
            }
        }
        char b[160];
        _snprintf(b, sizeof(b) - 1, "SCENARIO %s wpn latched sid='%s'",
                  tag_, wpnSid_[0] ? wpnSid_ : "(none)");
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }
    // The tracked ARMOUR template. NOVEL - held by neither tab - because the grade read
    // matches on (sid, itemType) and returns the first hit, so a pre-existing copy in
    // either container would leave it describing the wrong object. The shared save cannot
    // supply the piece: both starting characters wear the SAME trousers at the SAME grade,
    // which can neither be told apart nor demoted. So the join MINTS one (below) instead.
    // Both clients pick the sid from the shared gamedata in the same enumeration order, as
    // weapon_loot does, and therefore agree on it without exchanging anything.
    void pickArmour(GameWorld* gw) {
        armLatched_ = true;
        if (engine::commonNovelArmourSid(gw, rankHand_[1], rankHand_[0],
                                         armSid_, sizeof(armSid_)) == 0)
            armSid_[0] = '\0';
        char b[200];
        _snprintf(b, sizeof(b) - 1, "SCENARIO %s arm picked sid='%s'",
                  tag_, armSid_[0] ? armSid_ : "(none)");
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    // Put the graded reference piece into the JOIN-owned tab, minted by the JOIN. Two
    // things make this the honest way round:
    //  * OWNERSHIP - rank 1 is the join's, and a host-authored item there would be a
    //    cross-owner write the reconcile is entitled to undo.
    //  * INDEPENDENCE - the mint goes straight to the engine factory at an explicit level,
    //    not through the sync's fabricate path, so it is graded correctly even in a run
    //    with KENSHICOOP_GEAR_LEVEL=0. The host's copy, by contrast, can only arrive
    //    through the inventory snapshot channel - the path under test. If that path drops
    //    the grade, host and join disagree before the drag even happens, and ATAKE then
    //    shows whether the trade itself preserves what each side has.
    void seedArmour(GameWorld* gw) {
        armSeeded_ = true;
        int lvl = -1, q = -1;
        int ok = armSid_[0]
            ? engine::mintGradedGearForTest(gw, rankHand_[1], armSid_, ARMOUR_CAT,
                                            ARM_LEVEL, &lvl, &q)
            : 0;
        char b[240];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO %s arm seeded ok=%d sid='%s' wantLvl=%d gotLvl=%d gotQ=%d",
                  tag_, ok, armSid_[0] ? armSid_ : "(none)", (int)ARM_LEVEL, lvl, q);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }
    void logMove(const char* what, int got, const char* sid) {
        char m[200];
        _snprintf(m, sizeof(m) - 1, "SCENARIO %s %s n=%d sid='%s'", tag_, what, got, sid);
        m[sizeof(m) - 1] = '\0'; coop::logLine(m);
    }
    // Same squad-tab -> rank partition the Replicator / inv_bidir use.
    static bool resolveRankContainer(GameWorld* gw, unsigned int rank, unsigned int out[5]) {
        for (int i = 0; i < 5; ++i) out[i] = 0;
        EntityState sq[MAX_SQUAD];
        unsigned int n = engine::captureSquad(gw, /*leaderOnly*/ false, sq, MAX_SQUAD);
        if (n == 0) return false;
        int best = -1;
        for (unsigned int i = 0; i < n; ++i) {
            int cr = containerRankOf(sq, n, i);
            if (cr < 0 || (unsigned int)cr != rank) continue;
            if (best < 0 || handLess(sq[i], sq[best])) best = (int)i;
        }
        if (best < 0) return false;
        out[0] = sq[best].hType; out[1] = sq[best].hContainer;
        out[2] = sq[best].hContainerSerial; out[3] = sq[best].hIndex; out[4] = sq[best].hSerial;
        return true;
    }
    static bool handLess(const EntityState& a, const EntityState& b) {
        if (a.hType != b.hType) return a.hType < b.hType;
        if (a.hContainer != b.hContainer) return a.hContainer < b.hContainer;
        if (a.hContainerSerial != b.hContainerSerial) return a.hContainerSerial < b.hContainerSerial;
        if (a.hIndex != b.hIndex) return a.hIndex < b.hIndex;
        return a.hSerial < b.hSerial;
    }
    static bool ctnrLess(const EntityState& a, const EntityState& b) {
        if (a.hContainer != b.hContainer) return a.hContainer < b.hContainer;
        return a.hContainerSerial < b.hContainerSerial;
    }
    static bool ctnrEq(const EntityState& a, const EntityState& b) {
        return a.hContainer == b.hContainer && a.hContainerSerial == b.hContainerSerial;
    }
    static int containerRankOf(const EntityState* sq, unsigned int n, unsigned int i) {
        EntityState distinct[MAX_SQUAD]; unsigned int dn = 0;
        for (unsigned int a = 0; a < n; ++a) {
            bool seen = false;
            for (unsigned int b = 0; b < dn; ++b) if (ctnrEq(distinct[b], sq[a])) { seen = true; break; }
            if (!seen && dn < MAX_SQUAD) distinct[dn++] = sq[a];
        }
        for (unsigned int a = 1; a < dn; ++a)
            for (unsigned int b = a; b > 0 && ctnrLess(distinct[b], distinct[b-1]); --b) {
                EntityState t = distinct[b]; distinct[b] = distinct[b-1]; distinct[b-1] = t;
            }
        for (unsigned int b = 0; b < dn; ++b) if (ctnrEq(distinct[b], sq[i])) return (int)b;
        return -1;
    }

    // The last drag fires @36s; the slowest downstream machinery (W2 weapon census
    // 30-tick debounce + 1.8 s removal settle + snapshot travel) lands well inside
    // each mode's window. trade_peer runs ~2 s longer - the owner republish that
    // clears the 10 s reconcile-suppression latch must land - and the host always
    // outlives the join's window.
    static const unsigned long SEED_MS          = 6000;
    static const unsigned long TAKE_MS          = 16000;
    static const unsigned long GIVE_MS          = 26000;
    static const unsigned long WPN_MS           = 36000;
    // The graded reference piece is minted early so it has ~34 s to reach the host through
    // the inventory snapshot channel before the drag. The armour drag itself needs the same
    // downstream settle the weapon one gets, so it sits a full 10 s after WTAKE, and both
    // windows grew by 8 s to keep it. run_test.ps1 gives a named scenario a 150 s backstop,
    // so no manifest change.
    static const unsigned long ARM_SEED_MS      = 12000;
    static const unsigned long ARM_MS           = 46000;
    // Masterwork - the top named grade, and the one the field report lost. Any demotion
    // moves DOWN from here, so a wrong grade cannot coincidentally match.
    static const int           ARM_LEVEL        = 95;

    static const unsigned int  MAX_SQUAD  = 32;
    static const unsigned int  WEAPON_CAT = 2;
    static const unsigned int  ARMOUR_CAT = 3;

    bool          peer_;      // false = trade_probe (baseline), true = trade_peer (xfer)
    const char*   tag_;       // "TRDP" (probe) / "TRDE" (peer) - the oracle log tag
    unsigned long hostDur_;
    unsigned long joinDur_;
    unsigned long lastLogMs_;
    unsigned int  samples_;
    bool          seedDone_;
    bool          takeDone_;
    bool          giveDone_;
    bool          wpnDone_;
    bool          armDone_;
    char          probeSid_[48];
    unsigned int  probeType_;
    char          wpnSid_[48];
    unsigned int  wpnType_;
    bool          wpnLatched_;
    char          armSid_[48];            // trade_peer: the tracked (graded) armour
    bool          armLatched_;            // sid picked
    bool          armSeeded_;             // join minted the reference piece
    bool          armBaseDone_;           // conservation baseline taken (piece exists)
    bool          firstDone_;             // trade_peer: conservation baseline latched
    int           firstWpn0_, firstWpn1_; // trade_peer: tracked-weapon counts at baseline
    int           lastWpn0_,  lastWpn1_;  // trade_peer: latest tracked-weapon counts
    int           firstArm0_, firstArm1_; // trade_peer: tracked-armour counts at baseline
    int           lastArm0_,  lastArm1_;  // trade_peer: latest tracked-armour counts
    bool          rankHave_[2];
    unsigned int  rankHand_[2][5];
};

// xfer_block (cross-owner trade VETO validation): with KENSHICOOP_BLOCK_XFER on, a
// direct squad-to-squad drag between DIFFERENT-owner tabs must be REFUSED at the
// engine (the item is conserved in the source bag), while a SAME-owner drag still
// succeeds. The HOST drives both via engine::moveItemBetweenContainers(...,
// suspendVeto=false) - the exact remove+add a UI drag performs, subject to the veto:
//   GIVE @16s: 1 common  rank0(host) -> rank1(join)          -> BLOCKED (moved=0)
//   SELF @26s: 1 common  rank0.memberA -> rank0.memberB      -> ALLOWED (moved>=1)
// Both clients seed the host tab @6s and sample both tabs every 500 ms. The in-plugin
// verdict gates on: the cross-owner move returned 0 AND the source/dest probe counts
// are UNCHANGED after it (nothing crossed), and - when a second host-tab member exists
// - the same-owner move succeeded. Protocol 37 is retired under the veto, so no
// PKT_INV_XFER is emitted (the runner cross-checks the logs for the absence).
class XferBlockScenario : public TimedScenario {
public:
    XferBlockScenario()
        : TimedScenario("xfer_block", 0), lastLogMs_(0), samples_(0), seedDone_(false),
          giveDone_(false), selfDone_(false), probeType_(0), haveSelfDst_(false),
          giveMoved_(-2), selfMoved_(-2),
          r0BeforeGive_(-1), r1BeforeGive_(-1), r0AfterGive_(-1), r1AfterGive_(-1) {
        probeSid_[0] = '\0';
        for (int r = 0; r < 2; ++r) { rankHave_[r] = false; for (int k = 0; k < 5; ++k) rankHand_[r][k] = 0; }
        for (int k = 0; k < 5; ++k) selfDst_[k] = 0;
    }

    virtual void onStart(const ScenarioContext& ctx) {
        for (unsigned int r = 0; r < 2; ++r)
            rankHave_[r] = resolveRankMember(ctx.gw, r, 0, rankHand_[r]);
        haveSelfDst_ = resolveRankMember(ctx.gw, 0, 1, selfDst_); // 2nd host-tab member (if any)
        engine::commonTestItemSid(ctx.gw, probeSid_, sizeof(probeSid_), &probeType_);
        char b[220];
        _snprintf(b, sizeof(b) - 1,
            "SCENARIO XFB anchor host=%d r0=%d r1=%d selfDst=%d probeSid='%s' probeType=%u",
            ctx.isHost ? 1 : 0, rankHave_[0] ? 1 : 0, rankHave_[1] ? 1 : 0,
            haveSelfDst_ ? 1 : 0, probeSid_[0] ? probeSid_ : "(none)", probeType_);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (ctx.elapsedMs - lastLogMs_ >= 500 || lastLogMs_ == 0) {
            lastLogMs_ = ctx.elapsedMs;
            int probe[2] = { -1, -1 };
            for (unsigned int rank = 0; rank < 2; ++rank) {
                if (!rankHave_[rank]) continue;
                InvItemEntry items[INV_ITEMS_MAX]; unsigned int hash = 0;
                unsigned int n = engine::captureContainerContents(
                    ctx.gw, rankHand_[rank], items, INV_ITEMS_MAX, &hash);
                int pq = 0;
                for (unsigned int i = 0; i < n; ++i)
                    if (probeSid_[0] && items[i].itemType == probeType_ &&
                        strcmp(items[i].stringID, probeSid_) == 0)
                        pq += (int)items[i].quantity;
                probe[rank] = pq;
                char b[200];
                _snprintf(b, sizeof(b) - 1,
                    "SCENARIO XFB r=%u %s t=%lu count=%u hash=%u probe=%d",
                    rank, (ctx.isHost == (rank == 0)) ? "OWN" : "PEER",
                    (unsigned long)ctx.elapsedMs, n, hash, pq);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                ++samples_;
            }

            // Seed material into the container each side OWNS (baseline sync liveness).
            if (!seedDone_ && ctx.elapsedMs >= SEED_MS) {
                seedDone_ = true;
                unsigned int ownRank = ctx.isHost ? 0u : 1u;
                if (rankHave_[ownRank]) {
                    char sid[48]; sid[0] = '\0';
                    int got = engine::addTestItemsToContainer(ctx.gw, rankHand_[ownRank], 3, sid, sizeof(sid));
                    char m[200]; _snprintf(m, sizeof(m) - 1, "SCENARIO XFB SEED r=%u n=%d sid='%s'",
                                           ownRank, got, sid[0] ? sid : "(none)");
                    m[sizeof(m) - 1] = '\0'; coop::logLine(m);
                }
            }

            // HOST drives the drags AS a UI drag would (subject to the veto).
            if (ctx.isHost && probeSid_[0] && rankHave_[0] && rankHave_[1]) {
                if (!giveDone_ && ctx.elapsedMs >= GIVE_MS) {
                    giveDone_ = true;
                    r0BeforeGive_ = probe[0]; r1BeforeGive_ = probe[1];
                    giveMoved_ = engine::moveItemBetweenContainers(
                        ctx.gw, rankHand_[0], rankHand_[1], probeSid_, probeType_, 1, /*suspendVeto*/false);
                    char m[160]; _snprintf(m, sizeof(m) - 1,
                        "SCENARIO XFB GIVE moved=%d (expect 0=blocked)", giveMoved_);
                    m[sizeof(m) - 1] = '\0'; coop::logLine(m);
                }
                // Capture post-GIVE counts a sample later (nothing should have crossed).
                if (giveDone_ && r0AfterGive_ < 0 && ctx.elapsedMs >= GIVE_MS + 1000) {
                    r0AfterGive_ = probe[0]; r1AfterGive_ = probe[1];
                }
                if (!selfDone_ && ctx.elapsedMs >= SELF_MS) {
                    selfDone_ = true;
                    selfMoved_ = haveSelfDst_
                        ? engine::moveItemBetweenContainers(
                              ctx.gw, rankHand_[0], selfDst_, probeSid_, probeType_, 1, /*suspendVeto*/false)
                        : -1; // no second host-tab member on this save; sub-check skipped
                    char m[160]; _snprintf(m, sizeof(m) - 1,
                        "SCENARIO XFB SELF moved=%d (expect >=1=allowed; -1=skipped)", selfMoved_);
                    m[sizeof(m) - 1] = '\0'; coop::logLine(m);
                }
            }
        }

        unsigned long dur = ctx.isHost ? HOST_DURATION_MS : JOIN_DURATION_MS;
        if (ctx.elapsedMs >= dur) {
            bool executed = rankHave_[0] && rankHave_[1] && samples_ > 0 && seedDone_ &&
                            (!ctx.isHost || (giveDone_ && selfDone_));
            bool blockOk = true, selfOk = true, conserveOk = true;
            if (ctx.isHost) {
                blockOk = (giveMoved_ == 0);                     // cross-owner drag refused
                if (r0AfterGive_ >= 0 && r1AfterGive_ >= 0 && r0BeforeGive_ >= 0)
                    conserveOk = (r0AfterGive_ == r0BeforeGive_) && (r1AfterGive_ == r1BeforeGive_);
                selfOk = !haveSelfDst_ || (selfMoved_ >= 1);     // same-owner drag still works
            }
            char m[220];
            _snprintf(m, sizeof(m) - 1,
                "SCENARIO XFB verdict executed=%d blockOk=%d conserveOk=%d selfOk=%d give=%d self=%d",
                executed ? 1 : 0, blockOk ? 1 : 0, conserveOk ? 1 : 0, selfOk ? 1 : 0,
                giveMoved_, selfMoved_);
            m[sizeof(m) - 1] = '\0'; coop::logLine(m);
            passed_ = executed && blockOk && conserveOk && selfOk;
            return true;
        }
        return false;
    }

private:
    // Resolve the ordinal-th lowest-hand member of the squad TAB with the given rank
    // (the same tab->rank partition the Replicator and the sibling scenarios use).
    static bool resolveRankMember(GameWorld* gw, unsigned int rank, unsigned int ordinal,
                                  unsigned int out[5]) {
        for (int i = 0; i < 5; ++i) out[i] = 0;
        EntityState sq[MAX_SQUAD];
        unsigned int n = engine::captureSquad(gw, /*leaderOnly*/ false, sq, MAX_SQUAD);
        if (n == 0) return false;
        unsigned int idx[MAX_SQUAD]; unsigned int m = 0;
        for (unsigned int i = 0; i < n; ++i) {
            int cr = containerRankOf(sq, n, i);
            if (cr >= 0 && (unsigned int)cr == rank && m < MAX_SQUAD) idx[m++] = i;
        }
        for (unsigned int a = 1; a < m; ++a)
            for (unsigned int b = a; b > 0 && handLess(sq[idx[b]], sq[idx[b-1]]); --b) {
                unsigned int t = idx[b]; idx[b] = idx[b-1]; idx[b-1] = t;
            }
        if (ordinal >= m) return false;
        unsigned int i = idx[ordinal];
        out[0] = sq[i].hType; out[1] = sq[i].hContainer;
        out[2] = sq[i].hContainerSerial; out[3] = sq[i].hIndex; out[4] = sq[i].hSerial;
        return true;
    }
    static bool handLess(const EntityState& a, const EntityState& b) {
        if (a.hType != b.hType) return a.hType < b.hType;
        if (a.hContainer != b.hContainer) return a.hContainer < b.hContainer;
        if (a.hContainerSerial != b.hContainerSerial) return a.hContainerSerial < b.hContainerSerial;
        if (a.hIndex != b.hIndex) return a.hIndex < b.hIndex;
        return a.hSerial < b.hSerial;
    }
    static bool ctnrLess(const EntityState& a, const EntityState& b) {
        if (a.hContainer != b.hContainer) return a.hContainer < b.hContainer;
        return a.hContainerSerial < b.hContainerSerial;
    }
    static bool ctnrEq(const EntityState& a, const EntityState& b) {
        return a.hContainer == b.hContainer && a.hContainerSerial == b.hContainerSerial;
    }
    static int containerRankOf(const EntityState* sq, unsigned int n, unsigned int i) {
        EntityState distinct[MAX_SQUAD]; unsigned int dn = 0;
        for (unsigned int a = 0; a < n; ++a) {
            bool seen = false;
            for (unsigned int b = 0; b < dn; ++b) if (ctnrEq(distinct[b], sq[a])) { seen = true; break; }
            if (!seen && dn < MAX_SQUAD) distinct[dn++] = sq[a];
        }
        for (unsigned int a = 1; a < dn; ++a)
            for (unsigned int b = a; b > 0 && ctnrLess(distinct[b], distinct[b-1]); --b) {
                EntityState t = distinct[b]; distinct[b] = distinct[b-1]; distinct[b-1] = t;
            }
        for (unsigned int b = 0; b < dn; ++b) if (ctnrEq(distinct[b], sq[i])) return (int)b;
        return -1;
    }

    static const unsigned long HOST_DURATION_MS = 44000; // outlive the join's window
    static const unsigned long JOIN_DURATION_MS = 34000;
    static const unsigned long SEED_MS          = 6000;
    static const unsigned long GIVE_MS          = 16000; // cross-owner drag (blocked)
    static const unsigned long SELF_MS          = 26000; // same-owner drag (allowed)
    static const unsigned int  MAX_SQUAD        = 32;

    unsigned long lastLogMs_;
    unsigned int  samples_;
    bool          seedDone_;
    bool          giveDone_;
    bool          selfDone_;
    char          probeSid_[48];
    unsigned int  probeType_;
    bool          haveSelfDst_;
    int           giveMoved_;
    int           selfMoved_;
    int           r0BeforeGive_, r1BeforeGive_, r0AfterGive_, r1AfterGive_;
    bool          rankHave_[2];
    unsigned int  rankHand_[2][5];
    unsigned int  selfDst_[5];
};

// inv_equip: EQUIPPED-gear (armour/weapon slot) sync. Each client owns one squad tab
// (host rank 0, join rank 1). On the geared member of its OWN tab it UNEQUIPS one REAL
// (save-loaded) worn item and leaves it off - the "drop/unequip armour" action. Because
// the peer loaded the same save, its local copy of that character starts wearing the
// SAME gear, so converging to "one fewer worn item" forces it to actively REMOVE its
// worn copy; a removal that failed to propagate (loose-only sync's blind spot, the bug
// the user hit) would leave the peer still wearing it - a permanent eq/hash mismatch.
// The snapshot now carries each item's equipped flag + slot. The runner cross-checks,
// per rank, that the author's worn count dropped and the NON-authoring side converged
// to the author's FINAL worn state (count + equipped-count + content hash). Fabricated
// re-equips don't persist in the engine, so the equip (up) path is intentionally out of
// scope here. Requires a shared save with >=2 squad tabs whose members wear gear.
class InventoryEquipScenario : public TimedScenario {
public:
    explicit InventoryEquipScenario(bool reequipMode = false)
        : TimedScenario(reequipMode ? "inv_reequip" : "inv_equip", 0),
          haveOwn_(false), haveEq_(false), unequipped_(false),
          reequipped_(false), reequipMode_(reequipMode),
          lastLogMs_(0), samples_(0), ownRank_(0),
          baseEqCount_(0), baseType_(0), lastOwnEq_(0) {
        for (int i = 0; i < 5; ++i) ownHand_[i] = 0;
        for (int r = 0; r < 2; ++r) { rankHave_[r] = false; for (int i = 0; i < 5; ++i) rankHand_[r][i] = 0; }
        baseSid_[0] = '\0';
    }

    virtual void onStart(const ScenarioContext& ctx) {
        ownRank_ = ctx.isHost ? 0u : 1u;
        // Resolve+cache the geared member of BOTH tabs ONCE (the lead isn't always the
        // geared one). Caching keeps sampling locked to the same character even after we
        // unequip - so the OWN/PEER series track one member, not a shifting "first geared"
        // pick. Both clients share the save, so each rank resolves to the SAME member.
        for (unsigned int r = 0; r < 2; ++r)
            rankHave_[r] = resolveGearedRankContainer(ctx.gw, r, rankHand_[r]);
        haveOwn_ = rankHave_[ownRank_];
        if (haveOwn_) {
            for (int i = 0; i < 5; ++i) ownHand_[i] = rankHand_[ownRank_][i];
            haveEq_ = engine::findEquippedItemKey(ctx.gw, ownHand_, baseSid_, sizeof(baseSid_),
                                                  &baseType_, &baseEqCount_) != 0;
        }
        char b[220];
        _snprintf(b, sizeof(b) - 1,
            "SCENARIO INVE anchor own_rank=%u have=%d eq=%d baseEq=%d sid='%s' type=%u",
            ownRank_, haveOwn_ ? 1 : 0, haveEq_ ? 1 : 0, baseEqCount_,
            baseSid_[0] ? baseSid_ : "(none)", baseType_);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (ctx.elapsedMs - lastLogMs_ >= 500 || lastLogMs_ == 0) {
            lastLogMs_ = ctx.elapsedMs;
            // Sample BOTH squad-tab containers: each client logs its OWN tab (the worn
            // state it streams) and the PEER's (the one it reconciles), with the count
            // of EQUIPPED items broken out so the runner can prove the slot - not just
            // a loose copy - converged.
            for (unsigned int rank = 0; rank < 2; ++rank) {
                if (!rankHave_[rank]) continue;
                InvItemEntry items[INV_ITEMS_MAX];
                unsigned int hash = 0;
                unsigned int n = engine::captureContainerContents(
                    ctx.gw, rankHand_[rank], items, INV_ITEMS_MAX, &hash);
                unsigned int eq = 0;
                for (unsigned int i = 0; i < n; ++i) if (items[i].equipped) ++eq;
                const char* role = (rank == ownRank_) ? "OWN" : "PEER";
                if (rank == ownRank_) { ++samples_; lastOwnEq_ = eq; }
                char b[180];
                _snprintf(b, sizeof(b) - 1,
                    "SCENARIO INVE r=%u %s t=%lu count=%u eq=%u hash=%u",
                    rank, role, (unsigned long)ctx.elapsedMs, n, eq, hash);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }

            // UNEQUIP one REAL worn item from our OWN geared member and leave it off
            // (the "drop/unequip armour" action). Because the peer loaded the SAME save,
            // its local copy of this character starts wearing the SAME gear; to converge
            // to "one fewer worn item" it must actively REMOVE its worn copy. A removal
            // that failed to propagate (the user's bug) would leave the peer still
            // wearing it - a permanent eq/hash mismatch. Fabricated re-equips don't
            // persist in the engine, so we deliberately test only this reliable path.
            if (haveOwn_ && haveEq_) {
                unsigned long unequipAt = reequipMode_ ? RE_UNEQUIP_MS : UNEQUIP_MS;
                if (!unequipped_ && ctx.elapsedMs >= unequipAt) {
                    unequipped_ = true;
                    // inv_equip DESTROYS the worn item (down path, ends reduced). inv_reequip
                    // MOVES it to loose (preserving identity) so it can be re-equipped below -
                    // the faithful "drag worn item into the bag, then back onto the body" cycle.
                    int got = reequipMode_
                        ? engine::unequipItemToLoose(ctx.gw, ownHand_, baseSid_, baseType_, 1)
                        : engine::removeEquippedItem(ctx.gw, ownHand_, baseSid_, baseType_, 1);
                    logStep(ctx, "UNEQUIP", got);
                }
                // RE-EQUIP (up path): equip the REAL loose item we just unequipped. Equipping
                // a real (not fabricated) item persists, so the slot fills back in - and the
                // observer, which down-moved its copy to loose when it saw the unequip, must
                // now UP-move it to converge. A broken up path leaves the observer's copy loose.
                if (reequipMode_ && unequipped_ && !reequipped_ && ctx.elapsedMs >= RE_REEQUIP_MS) {
                    reequipped_ = true;
                    int got = engine::reequipLooseItem(ctx.gw, ownHand_, baseSid_, baseType_, 1);
                    logStep(ctx, "REEQUIP", got);
                }
            }
        }

        unsigned long dur;
        if (reequipMode_) dur = ctx.isHost ? RE_HOST_DURATION_MS : RE_JOIN_DURATION_MS;
        else              dur = ctx.isHost ? HOST_DURATION_MS : JOIN_DURATION_MS;
        if (ctx.elapsedMs >= dur) {
            // In-plugin verdict confirms the scenario EXECUTED. For inv_equip: resolved a
            // geared member, sampled, unequipped. For inv_reequip: additionally re-equipped
            // AND the own worn count returned to its baseline peak (local proof the re-equip
            // of a REAL item PERSISTED - the d25 risk). The runner's per-rank cross-client
            // convergence check is the authoritative gate that the move replicated.
            if (reequipMode_)
                passed_ = haveOwn_ && haveEq_ && (samples_ > 0) && unequipped_ && reequipped_ &&
                          ((int)lastOwnEq_ >= baseEqCount_);
            else
                passed_ = haveOwn_ && haveEq_ && (samples_ > 0) && unequipped_;
            return true;
        }
        return false;
    }

private:
    void logStep(const ScenarioContext& ctx, const char* what, int got) {
        char m[200];
        _snprintf(m, sizeof(m) - 1, "SCENARIO INVE %s r=%u n=%d sid='%s'",
                  what, ownRank_, got, baseSid_[0] ? baseSid_ : "(none)");
        m[sizeof(m) - 1] = '\0'; coop::logLine(m);
        (void)ctx;
    }
    // Same squad-tab -> rank partitioning the Replicator and inv_bidir use, but among the
    // members of `rank`'s tab pick the LOWEST-HAND one that actually WEARS gear (eq >= 1).
    // Both clients share the save, so this resolves to the SAME member on each side - the
    // OWN/PEER comparison stays aligned. Falls back to false if no tab member wears gear.
    static bool resolveGearedRankContainer(GameWorld* gw, unsigned int rank, unsigned int out[5]) {
        for (int i = 0; i < 5; ++i) out[i] = 0;
        EntityState sq[MAX_SQUAD];
        unsigned int n = engine::captureSquad(gw, /*leaderOnly*/ false, sq, MAX_SQUAD);
        if (n == 0) return false;
        // Index list of this rank's members, sorted ascending by hand (deterministic).
        unsigned int idx[MAX_SQUAD]; unsigned int m = 0;
        for (unsigned int i = 0; i < n; ++i) {
            int cr = containerRankOf(sq, n, i);
            if (cr >= 0 && (unsigned int)cr == rank && m < MAX_SQUAD) idx[m++] = i;
        }
        for (unsigned int a = 1; a < m; ++a)
            for (unsigned int b = a; b > 0 && handLess(sq[idx[b]], sq[idx[b-1]]); --b) {
                unsigned int t = idx[b]; idx[b] = idx[b-1]; idx[b-1] = t;
            }
        for (unsigned int a = 0; a < m; ++a) {
            unsigned int h[5] = { sq[idx[a]].hType, sq[idx[a]].hContainer,
                sq[idx[a]].hContainerSerial, sq[idx[a]].hIndex, sq[idx[a]].hSerial };
            char sid[48]; unsigned int ty = 0; int eq = 0;
            if (engine::findEquippedItemKey(gw, h, sid, sizeof(sid), &ty, &eq) && eq >= 1) {
                for (int k = 0; k < 5; ++k) out[k] = h[k];
                return true;
            }
        }
        return false;
    }
    static bool handLess(const EntityState& a, const EntityState& b) {
        if (a.hType != b.hType) return a.hType < b.hType;
        if (a.hContainer != b.hContainer) return a.hContainer < b.hContainer;
        if (a.hContainerSerial != b.hContainerSerial) return a.hContainerSerial < b.hContainerSerial;
        if (a.hIndex != b.hIndex) return a.hIndex < b.hIndex;
        return a.hSerial < b.hSerial;
    }
    static bool ctnrLess(const EntityState& a, const EntityState& b) {
        if (a.hContainer != b.hContainer) return a.hContainer < b.hContainer;
        return a.hContainerSerial < b.hContainerSerial;
    }
    static bool ctnrEq(const EntityState& a, const EntityState& b) {
        return a.hContainer == b.hContainer && a.hContainerSerial == b.hContainerSerial;
    }
    static int containerRankOf(const EntityState* sq, unsigned int n, unsigned int i) {
        EntityState distinct[MAX_SQUAD]; unsigned int dn = 0;
        for (unsigned int a = 0; a < n; ++a) {
            bool seen = false;
            for (unsigned int b = 0; b < dn; ++b) if (ctnrEq(distinct[b], sq[a])) { seen = true; break; }
            if (!seen && dn < MAX_SQUAD) distinct[dn++] = sq[a];
        }
        for (unsigned int a = 1; a < dn; ++a)
            for (unsigned int b = a; b > 0 && ctnrLess(distinct[b], distinct[b-1]); --b) {
                EntityState t = distinct[b]; distinct[b] = distinct[b-1]; distinct[b-1] = t;
            }
        for (unsigned int b = 0; b < dn; ++b) if (ctnrEq(distinct[b], sq[i])) return (int)b;
        return -1;
    }

    static const unsigned long HOST_DURATION_MS = 44000; // outlive the join's window
    static const unsigned long JOIN_DURATION_MS = 28000;
    static const unsigned long UNEQUIP_MS       = 8000;  // baseline, then unequip (leave off)

    // inv_reequip cycle (longer): the author UNEQUIPS then RE-EQUIPS, and both actions
    // must land while the OTHER client is alive+synced so the observer can witness the
    // dip+restore (the join only reaches gameplay ~12-20 s into the host's window, so the
    // cycle runs late; the host outlives the join's later own-cycle for the reverse check).
    static const unsigned long RE_HOST_DURATION_MS = 58000;
    static const unsigned long RE_JOIN_DURATION_MS = 42000;
    static const unsigned long RE_UNEQUIP_MS       = 22000; // after the peer is up
    static const unsigned long RE_REEQUIP_MS       = 32000; // hold the dip, then restore

    static const unsigned int  MAX_SQUAD        = 32;

    bool          haveOwn_;
    bool          haveEq_;
    bool          unequipped_;
    bool          reequipped_;
    bool          reequipMode_;
    unsigned long lastLogMs_;
    unsigned int  samples_;
    unsigned int  ownRank_;
    unsigned int  ownHand_[5];
    int           baseEqCount_;
    char          baseSid_[48];
    unsigned int  baseType_;
    unsigned int  lastOwnEq_;
    bool          rankHave_[2];
    unsigned int  rankHand_[2][5];
};

// Local, single-client DIAGNOSTIC: reproduce the manual weapon-drag failure WITHOUT any
// UI by driving the reconcile (engine::applyContainerContents) directly through the exact
// snapshot sequence the join observed - start [weapon EQ + clothes EQ], then a snapshot
// with the weapon LOOSE only, then restore. dumpInventory after each step + the [recon]
// traces inside applyContainerContents show precisely which primitive loses the weapon.
// No network/invSync needed: the scenario's own applyContainerContents calls are the only
// inventory mutation, so the result is deterministic and reproducible from one instance.
class WeaponSeqScenario : public TimedScenario {
public:
    WeaponSeqScenario() : TimedScenario("inv_wpnseq", 0), have_(false), nbase_(0), wIdx_(-1), step_(0) {
        for (int i = 0; i < 5; ++i) hand_[i] = 0;
    }

    virtual void onStart(const ScenarioContext& ctx) {
        have_ = firstGeared(ctx.gw, hand_);
        if (have_) {
            nbase_ = engine::captureContainerContents(ctx.gw, hand_, base_, INV_ITEMS_MAX, 0);
            for (unsigned int i = 0; i < nbase_; ++i)
                if (base_[i].equipped && wIdx_ < 0) wIdx_ = (int)i; // first worn entry = the weapon
        }
        char b[160];
        _snprintf(b, sizeof(b) - 1, "WSEQ start have=%d nbase=%u wIdx=%d wsid='%s' wtype=%u",
                  have_ ? 1 : 0, nbase_, wIdx_,
                  (wIdx_ >= 0) ? base_[wIdx_].stringID : "(none)",
                  (wIdx_ >= 0) ? base_[wIdx_].itemType : 0u);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        if (have_) { coop::logLine("WSEQ initial-state:"); engine::dumpInventory(ctx.gw, hand_); }
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (!have_ || wIdx_ < 0) { if (ctx.elapsedMs >= 8000) { passed_ = false; return true; } return false; }
        // S1 @ 9s: weapon LOOSE + clothes EQ (clean unequip-to-bag) -> move-down weapon.
        if (step_ == 0 && ctx.elapsedMs >= 9000) {
            step_ = 1;
            InvItemEntry s[INV_ITEMS_MAX]; unsigned int ns = 0;
            for (unsigned int i = 0; i < nbase_; ++i) {
                s[ns] = base_[i];
                if ((int)i == wIdx_) { s[ns].equipped = 0; s[ns].slot = 0; } // weapon loose
                ++ns;
            }
            coop::logLine("WSEQ apply S1=[weapon LOOSE + clothes EQ]");
            engine::applyContainerContents(ctx.gw, hand_, s, ns);
            coop::logLine("WSEQ after-S1:"); engine::dumpInventory(ctx.gw, hand_);
        }
        // S2 @ 12s: weapon FULLY GONE (cursor-held transient) -> destroys the weapon.
        if (step_ == 1 && ctx.elapsedMs >= 12000) {
            step_ = 2;
            InvItemEntry s[INV_ITEMS_MAX]; unsigned int ns = 0;
            for (unsigned int i = 0; i < nbase_; ++i)
                if ((int)i != wIdx_) s[ns++] = base_[i]; // everything EXCEPT the weapon
            coop::logLine("WSEQ apply S2=[weapon GONE]");
            engine::applyContainerContents(ctx.gw, hand_, ns ? s : 0, ns);
            coop::logLine("WSEQ after-S2:"); engine::dumpInventory(ctx.gw, hand_);
        }
        // S3 @ 15s: restore baseline (weapon EQ again) -> only CREATE-EQ available (fabricate).
        if (step_ == 2 && ctx.elapsedMs >= 15000) {
            step_ = 3;
            coop::logLine("WSEQ apply S3=[restore baseline EQ]");
            engine::applyContainerContents(ctx.gw, hand_, base_, nbase_);
            coop::logLine("WSEQ after-S3 (immediate):"); engine::dumpInventory(ctx.gw, hand_);
        }
        // @ 18s: re-dump - did the fabricated equipped weapon SURVIVE several ticks? (d25)
        if (step_ == 3 && ctx.elapsedMs >= 18000) {
            step_ = 4;
            coop::logLine("WSEQ after-S3 (3s later, persistence check):");
            engine::dumpInventory(ctx.gw, hand_);
        }
        if (ctx.elapsedMs >= 20000) { passed_ = (step_ == 4); return true; }
        return false;
    }
private:
    static const unsigned int MAX_SQUAD = 32;
    static bool firstGeared(GameWorld* gw, unsigned int out[5]) {
        EntityState sq[MAX_SQUAD];
        unsigned int n = engine::captureSquad(gw, /*leaderOnly*/ false, sq, MAX_SQUAD);
        for (unsigned int i = 0; i < n; ++i) {
            unsigned int h[5] = { sq[i].hType, sq[i].hContainer, sq[i].hContainerSerial,
                                  sq[i].hIndex, sq[i].hSerial };
            char sid[48]; unsigned int ty = 0; int eq = 0;
            if (engine::findEquippedItemKey(gw, h, sid, sizeof(sid), &ty, &eq) && eq >= 1) {
                for (int k = 0; k < 5; ++k) out[k] = h[k];
                return true;
            }
        }
        return false;
    }
    bool         have_;
    unsigned int hand_[5];
    InvItemEntry base_[INV_ITEMS_MAX];
    unsigned int nbase_;
    int          wIdx_;
    int          step_;
};

// inv_addequip (LOCAL, single-client, DETERMINISTIC): prove the fix for the "picked-up
// weapon auto-equips into the empty slot, flickers, then VANISHES" bug (d25). When the
// reconcile must ADD an EQUIPPED item the container has NO copy of (curEq=0, curLoose=0),
// the old code fell to fabricate-AND-equip, which the engine's equipment validation
// discards within a tick. applyContainerContents now creates the missing item LOOSE (which
// persists) and equips the now-real loose copy on a LATER reconcile pass - exactly how the
// host re-publishes the same worn snapshot every few seconds. This scenario scripts that
// sequence on one client with NO network: remove a worn item (so there is no copy), then
// re-apply the worn baseline repeatedly, and asserts the slot fills back in AND stays
// filled when we STOP re-applying (the persistence proof the old fabricate path failed).
class InventoryAddEquipScenario : public TimedScenario {
public:
    InventoryAddEquipScenario()
        : TimedScenario("inv_addequip", 0), have_(false), nbase_(0), eIdx_(-1), baseType_(0), baseWorn_(0),
          step_(0), eqAfterCreate_(-1), eqAfterEquip_(-1), eqPersist_(-1) {
        for (int i = 0; i < 5; ++i) hand_[i] = 0;
        baseSid_[0] = '\0';
    }

    virtual void onStart(const ScenarioContext& ctx) {
        have_ = firstGeared(ctx.gw, hand_);
        if (have_) {
            nbase_ = engine::captureContainerContents(ctx.gw, hand_, base_, INV_ITEMS_MAX, 0);
            // Prefer a NON-WEAPON worn item (armour). WEAPONS cannot currently be rebuilt by
            // the engine factory (createItem returns null for them), so the create-then-equip
            // path under test only applies to reconstructable gear; choosing armour isolates
            // the deferred-equip fix from that separate weapon-factory limitation.
            const unsigned int WEAPON_CAT = 2;
            for (unsigned int pass = 0; pass < 2 && eIdx_ < 0; ++pass)
                for (unsigned int i = 0; i < nbase_; ++i)
                    if (base_[i].equipped && (pass == 1 || base_[i].itemType != WEAPON_CAT)) {
                        eIdx_ = (int)i;
                        strncpy(baseSid_, base_[i].stringID, sizeof(baseSid_) - 1);
                        baseType_ = base_[i].itemType;
                        break;
                    }
            if (eIdx_ >= 0) baseWorn_ = wornCount(ctx.gw);
        }
        char b[200];
        _snprintf(b, sizeof(b) - 1,
            "ADDEQ start have=%d nbase=%u eIdx=%d sid='%s' type=%u baseWorn=%d",
            have_ ? 1 : 0, nbase_, eIdx_, baseSid_[0] ? baseSid_ : "(none)", baseType_, baseWorn_);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        if (have_) { coop::logLine("ADDEQ initial:"); engine::dumpInventory(ctx.gw, hand_); }
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (!have_ || eIdx_ < 0) { if (ctx.elapsedMs >= 6000) { passed_ = false; return true; } return false; }
        // S0 @6s: REMOVE the worn item entirely (apply baseline minus it) -> no copy left.
        if (step_ == 0 && ctx.elapsedMs >= 6000) {
            step_ = 1;
            InvItemEntry s[INV_ITEMS_MAX]; unsigned int ns = 0;
            for (unsigned int i = 0; i < nbase_; ++i) if ((int)i != eIdx_) s[ns++] = base_[i];
            coop::logLine("ADDEQ apply S0=[worn item GONE]");
            engine::applyContainerContents(ctx.gw, hand_, ns ? s : 0, ns);
            coop::logLine("ADDEQ after-S0:"); engine::dumpInventory(ctx.gw, hand_);
            logEq(ctx, "S0-removed", wornCount(ctx.gw));
        }
        // S1 @9s: re-apply baseline (worn DESIRED, no copy present) -> CREATE-LOOSE (deferred);
        //         the worn count may legitimately still be 0 here (that is the whole point).
        if (step_ == 1 && ctx.elapsedMs >= 9000) {
            step_ = 2;
            coop::logLine("ADDEQ apply S1=[restore worn] (expect CREATE-LOOSE, deferred)");
            engine::applyContainerContents(ctx.gw, hand_, base_, nbase_);
            engine::dumpInventory(ctx.gw, hand_);
            eqAfterCreate_ = wornCount(ctx.gw);
            logEq(ctx, "after-create", eqAfterCreate_);
        }
        // S2 @12s: re-apply baseline AGAIN -> MOVE-UP equips the now-real loose copy persistently.
        if (step_ == 2 && ctx.elapsedMs >= 12000) {
            step_ = 3;
            coop::logLine("ADDEQ apply S2=[restore worn] (expect MOVE-UP equip)");
            engine::applyContainerContents(ctx.gw, hand_, base_, nbase_);
            engine::dumpInventory(ctx.gw, hand_);
            eqAfterEquip_ = wornCount(ctx.gw);
            logEq(ctx, "after-equip", eqAfterEquip_);
        }
        // @15s: persistence check WITHOUT re-applying - did the equip SURVIVE several ticks?
        if (step_ == 3 && ctx.elapsedMs >= 15000) {
            step_ = 4;
            coop::logLine("ADDEQ persistence check (no re-apply):");
            engine::dumpInventory(ctx.gw, hand_);
            eqPersist_ = wornCount(ctx.gw);
            logEq(ctx, "persist", eqPersist_);
        }
        if (ctx.elapsedMs >= 18000) {
            // PASS: after the second apply the worn copy returned to its baseline count AND it
            // persisted to the no-reapply check. eqAfterCreate may be 0 (deferred) - allowed.
            passed_ = have_ && (eIdx_ >= 0) && (baseWorn_ >= 1) &&
                      (eqAfterEquip_ >= baseWorn_) && (eqPersist_ >= baseWorn_);
            char b[140];
            _snprintf(b, sizeof(b) - 1,
                "ADDEQ verdict pass=%d baseWorn=%d create=%d equip=%d persist=%d",
                passed_ ? 1 : 0, baseWorn_, eqAfterCreate_, eqAfterEquip_, eqPersist_);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            return true;
        }
        return false;
    }
private:
    static const unsigned int MAX_SQUAD = 32;
    void logEq(const ScenarioContext& ctx, const char* what, int eq) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "ADDEQ eq-%s=%d (sid='%s')", what, eq, baseSid_[0] ? baseSid_ : "(none)");
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        (void)ctx;
    }
    int wornCount(GameWorld* gw) {
        InvItemEntry it[INV_ITEMS_MAX];
        unsigned int n = engine::captureContainerContents(gw, hand_, it, INV_ITEMS_MAX, 0);
        int c = 0;
        for (unsigned int i = 0; i < n; ++i)
            if (it[i].equipped && it[i].itemType == baseType_ && strcmp(it[i].stringID, baseSid_) == 0) ++c;
        return c;
    }
    static bool firstGeared(GameWorld* gw, unsigned int out[5]) {
        EntityState sq[MAX_SQUAD];
        unsigned int n = engine::captureSquad(gw, /*leaderOnly*/ false, sq, MAX_SQUAD);
        for (unsigned int i = 0; i < n; ++i) {
            unsigned int h[5] = { sq[i].hType, sq[i].hContainer, sq[i].hContainerSerial,
                                  sq[i].hIndex, sq[i].hSerial };
            char sid[48]; unsigned int ty = 0; int eq = 0;
            if (engine::findEquippedItemKey(gw, h, sid, sizeof(sid), &ty, &eq) && eq >= 1) {
                for (int k = 0; k < 5; ++k) out[k] = h[k];
                return true;
            }
        }
        return false;
    }
    bool         have_;
    unsigned int hand_[5];
    InvItemEntry base_[INV_ITEMS_MAX];
    unsigned int nbase_;
    int          eIdx_;
    char         baseSid_[48];
    unsigned int baseType_;
    int          baseWorn_;
    int          step_;
    int          eqAfterCreate_;
    int          eqAfterEquip_;
    int          eqPersist_;
};

// wpn_relocate (SPIKE for the conservation model): prove that a WEAPON - which the engine
// factory CANNOT fabricate (createItem returns null) - can still be moved bag -> ground ->
// bag by RELOCATING the REAL object, and that it PERSISTS at each step. This validates the
// "don't create, conserve & move" trade model: both clients already own the weapon (shared
// save), so a drop/pickup is a relocation of each side's real copy, never a create/destroy.
// Single-client + deterministic (no network): unequip the weapon to loose, DROP it (real
// ground item), confirm it survives ticks, then PICK IT UP by re-homing the real object.
class WeaponRelocateScenario : public TimedScenario {
public:
    WeaponRelocateScenario()
        : TimedScenario("wpn_relocate", 0), have_(false), baseType_(0), step_(0),
          invBase_(0), invAfterDrop_(-1), grndAfterDrop_(-1), grndPersist_(-1),
          invAfterPick_(-1), grndAfterPick_(-1), invPersist_(-1) {
        for (int i = 0; i < 5; ++i) hand_[i] = 0;
        baseSid_[0] = '\0';
    }

    virtual void onStart(const ScenarioContext& ctx) {
        have_ = findWeaponHolder(ctx.gw, hand_, baseSid_, sizeof(baseSid_), &baseType_);
        if (have_) invBase_ = invCount(ctx.gw);
        char b[200];
        _snprintf(b, sizeof(b) - 1, "RELOC start have=%d sid='%s' type=%u invBase=%d",
                  have_ ? 1 : 0, baseSid_[0] ? baseSid_ : "(none)", baseType_, invBase_);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        if (have_) { coop::logLine("RELOC initial:"); engine::dumpInventory(ctx.gw, hand_); }
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (!have_ || !baseSid_[0]) { if (ctx.elapsedMs >= 6000) { passed_ = false; return true; } return false; }
        // S0 @6s: ensure the weapon is LOOSE (unequip the real object to the bag; preserves
        // identity). dropItemFromInventory drops loose items only.
        if (step_ == 0 && ctx.elapsedMs >= 6000) {
            step_ = 1;
            int un = engine::unequipItemToLoose(ctx.gw, hand_, baseSid_, baseType_, 1);
            logN(ctx, "unequip", un);
        }
        // S1 @9s: DROP the real weapon -> a free ground item (native Inventory::dropItem; no
        // createItem). Expect inv -1 and a free ground weapon to appear.
        if (step_ == 1 && ctx.elapsedMs >= 9000) {
            step_ = 2;
            int dr = engine::dropItemFromInventory(ctx.gw, hand_, baseSid_, baseType_, 1);
            invAfterDrop_  = invCount(ctx.gw);
            grndAfterDrop_ = engine::countFreeGroundItemsNear(ctx.gw, hand_, baseSid_, baseType_, radius());
            char b[120]; _snprintf(b, sizeof(b) - 1, "RELOC after-drop dropped=%d inv=%d ground=%d", dr, invAfterDrop_, grndAfterDrop_);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        // S1b @12s: the dropped weapon is a REAL persistent object - still on the ground
        // ticks later (a fabricated item would have vanished).
        if (step_ == 2 && ctx.elapsedMs >= 12000) {
            step_ = 3;
            grndPersist_ = engine::countFreeGroundItemsNear(ctx.gw, hand_, baseSid_, baseType_, radius());
            logN(ctx, "ground-persist", grndPersist_);
        }
        // S2 @15s: PICK IT UP by relocating the real ground object into the bag (no create).
        if (step_ == 3 && ctx.elapsedMs >= 15000) {
            step_ = 4;
            int pk = engine::pickupWorldItemIntoInventory(ctx.gw, hand_, baseSid_, baseType_, radius());
            invAfterPick_  = invCount(ctx.gw);
            grndAfterPick_ = engine::countFreeGroundItemsNear(ctx.gw, hand_, baseSid_, baseType_, radius());
            char b[120]; _snprintf(b, sizeof(b) - 1, "RELOC after-pickup picked=%d inv=%d ground=%d", pk, invAfterPick_, grndAfterPick_);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            coop::logLine("RELOC after-pickup dump:"); engine::dumpInventory(ctx.gw, hand_);
        }
        // S2b @18s: the re-homed weapon persists in the bag (real object, no fabrication).
        if (step_ == 4 && ctx.elapsedMs >= 18000) {
            step_ = 5;
            invPersist_ = invCount(ctx.gw);
            logN(ctx, "inv-persist", invPersist_);
        }
        if (ctx.elapsedMs >= 21000) {
            bool dropOk    = (invAfterDrop_ >= 0) && (invAfterDrop_ <= invBase_ - 1) && (grndAfterDrop_ >= 1);
            bool dropHeld  = (grndPersist_ >= 1);
            bool pickOk    = (invAfterPick_ >= invBase_) && (grndAfterPick_ < grndAfterDrop_);
            bool pickHeld  = (invPersist_ >= invBase_);
            passed_ = have_ && (invBase_ >= 1) && dropOk && dropHeld && pickOk && pickHeld;
            char b[200];
            _snprintf(b, sizeof(b) - 1,
                "RELOC verdict pass=%d invBase=%d drop(inv=%d grnd=%d held=%d) pick(inv=%d grnd=%d persist=%d)",
                passed_ ? 1 : 0, invBase_, invAfterDrop_, grndAfterDrop_, grndPersist_,
                invAfterPick_, grndAfterPick_, invPersist_);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            return true;
        }
        return false;
    }
private:
    static const unsigned int MAX_SQUAD = 32;
    static float radius() { return 18.0f; } // ground search radius (drops land at feet)

    void logN(const ScenarioContext& ctx, const char* what, int n) {
        char b[100]; _snprintf(b, sizeof(b) - 1, "RELOC %s=%d sid='%s'", what, n, baseSid_[0] ? baseSid_ : "(none)");
        b[sizeof(b) - 1] = '\0'; coop::logLine(b); (void)ctx;
    }
    // Count copies of (baseSid_,baseType_) in the holder's inventory (loose + equipped).
    int invCount(GameWorld* gw) {
        InvItemEntry it[INV_ITEMS_MAX];
        unsigned int n = engine::captureContainerContents(gw, hand_, it, INV_ITEMS_MAX, 0);
        int c = 0;
        for (unsigned int i = 0; i < n; ++i)
            if (it[i].itemType == baseType_ && strcmp(it[i].stringID, baseSid_) == 0) ++c;
        return c;
    }
    // Scan squad members for one holding a WEAPON (type==2); prefer an equipped weapon.
    static bool findWeaponHolder(GameWorld* gw, unsigned int out[5], char* outSid,
                                 unsigned int outLen, unsigned int* outType) {
        const unsigned int WEAPON_CAT = 2;
        EntityState sq[MAX_SQUAD];
        unsigned int n = engine::captureSquad(gw, /*leaderOnly*/ false, sq, MAX_SQUAD);
        for (unsigned int pass = 0; pass < 2; ++pass) { // pass0: equipped weapon, pass1: any
            for (unsigned int m = 0; m < n; ++m) {
                unsigned int h[5] = { sq[m].hType, sq[m].hContainer, sq[m].hContainerSerial,
                                      sq[m].hIndex, sq[m].hSerial };
                InvItemEntry it[INV_ITEMS_MAX];
                unsigned int cnt = engine::captureContainerContents(gw, h, it, INV_ITEMS_MAX, 0);
                for (unsigned int i = 0; i < cnt; ++i) {
                    if (it[i].itemType != WEAPON_CAT) continue;
                    if (pass == 0 && !it[i].equipped) continue;
                    for (int k = 0; k < 5; ++k) out[k] = h[k];
                    strncpy(outSid, it[i].stringID, outLen - 1); outSid[outLen - 1] = '\0';
                    if (outType) *outType = it[i].itemType;
                    return true;
                }
            }
        }
        return false;
    }

    bool         have_;
    unsigned int hand_[5];
    char         baseSid_[48];
    unsigned int baseType_;
    int          step_;
    int          invBase_, invAfterDrop_, grndAfterDrop_, grndPersist_;
    int          invAfterPick_, grndAfterPick_, invPersist_;
};

} // namespace

// Shared squad-tab rank helpers for the scenarios below (the older classes in this TU
// each carry their own private copies; new code uses these).
bool ovlCtnrEq(const EntityState& a, const EntityState& b) {
    return a.hContainer == b.hContainer && a.hContainerSerial == b.hContainerSerial;
}
bool ovlHandLess(const EntityState& a, const EntityState& b) {
    if (a.hType != b.hType) return a.hType < b.hType;
    if (a.hContainer != b.hContainer) return a.hContainer < b.hContainer;
    if (a.hContainerSerial != b.hContainerSerial) return a.hContainerSerial < b.hContainerSerial;
    if (a.hIndex != b.hIndex) return a.hIndex < b.hIndex;
    return a.hSerial < b.hSerial;
}
int ovlContainerRankOf(const EntityState* sq, unsigned int n, unsigned int i) {
    const unsigned int MAXS = 32;
    EntityState distinct[MAXS]; unsigned int dn = 0;
    for (unsigned int a = 0; a < n; ++a) {
        bool seen = false;
        for (unsigned int b = 0; b < dn; ++b) if (ovlCtnrEq(distinct[b], sq[a])) { seen = true; break; }
        if (!seen && dn < MAXS) distinct[dn++] = sq[a];
    }
    for (unsigned int a = 1; a < dn; ++a)
        for (unsigned int b = a; b > 0 && ovlHandLess(distinct[b], distinct[b-1]); --b) {
            EntityState t = distinct[b]; distinct[b] = distinct[b-1]; distinct[b-1] = t;
        }
    for (unsigned int r = 0; r < dn; ++r) if (ovlCtnrEq(distinct[r], sq[i])) return (int)r;
    return -1;
}
// Lowest-hand member of the given squad-tab rank; its object hand IS its personal
// inventory container hand (the same key the Replicator partitions and streams on).
bool ovlRankContainer(GameWorld* gw, unsigned int rank, unsigned int out[5]) {
    const unsigned int MAXS = 32;
    for (int i = 0; i < 5; ++i) out[i] = 0;
    EntityState sq[MAXS];
    unsigned int n = engine::captureSquad(gw, /*leaderOnly*/ false, sq, MAXS);
    if (n == 0) return false;
    int best = -1;
    for (unsigned int i = 0; i < n; ++i) {
        int cr = ovlContainerRankOf(sq, n, i);
        if (cr < 0 || (unsigned int)cr != rank) continue;
        if (best < 0 || ovlHandLess(sq[i], sq[best])) best = (int)i;
    }
    if (best < 0) return false;
    out[0] = sq[best].hType; out[1] = sq[best].hContainer;
    out[2] = sq[best].hContainerSerial; out[3] = sq[best].hIndex; out[4] = sq[best].hSerial;
    return true;
}

// inv_overflow (protocol 46 regression): the CONTAINER-OVERFLOW item-loss class. A
// character carrying more entries than the wire can describe used to lose everything past
// the cap, because (a) the capture filled its buffer with LOOSE items and emitted zero
// EQUIPPED entries, and (b) the peer read that truncated list as an authoritative delete
// and destroyed the surplus - including the entire worn kit. A backpack is what routinely
// pushes a character over the cap, which is why this reproduced as "backpacks lose items".
//
// Rather than manufacture 65+ distinct templates, this drives the two invariants directly
// through a deliberately SMALL capture cap - the cap is a parameter, so a 2-entry cap on a
// richer container exercises exactly the same code path INV_ITEMS_MAX does:
//   1) GEAR-FIRST: a capture that cannot fit everything still spends its budget on
//      EQUIPPED entries first, so worn gear is never the thing that gets cut.
//      Asserted as eqSmall == min(eqFull, cap).
//   2) TRUNCATION IS FLAGGED and ADDITIVE-ONLY: the overflow sets the truncated flag, and
//      reconciling the container against that short list destroys NOTHING (count before ==
//      count after). Pre-fix this call deleted every entry not in the list.
// Both clients run the check against a container they OWN, so the assertions are local and
// deterministic (no cross-client timing); the INVOF log lines are the oracle contract.
class InventoryOverflowScenario : public TimedScenario {
public:
    InventoryOverflowScenario()
        : TimedScenario("inv_overflow", 0), have_(false), seeded_(false), probed_(false),
          additive_(false), lastLogMs_(0), ownRank_(0),
          nFull_(0), eqFull_(0), nSmall_(0), eqSmall_(0), truncSmall_(0),
          beforeN_(0), afterN_(0), gearOk_(false), truncOk_(false), additiveOk_(false) {
        for (int i = 0; i < 5; ++i) hand_[i] = 0;
        gearSid_[0] = '\0';
    }

    virtual void onStart(const ScenarioContext& ctx) {
        ownRank_ = ctx.isHost ? 0u : 1u;
        have_ = ovlRankContainer(ctx.gw, ownRank_, hand_);
        char b[200];
        _snprintf(b, sizeof(b) - 1,
            "SCENARIO INVOF anchor own_rank=%u have=%d hand=%u,%u,%u,%u,%u cap=%u",
            ownRank_, have_ ? 1 : 0, hand_[0], hand_[1], hand_[2], hand_[3], hand_[4],
            SMALL_CAP);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (!have_) { if (ctx.elapsedMs >= 6000) { passed_ = false; return true; } return false; }

        // SEED (@5s): guarantee the container holds BOTH worn gear and loose items, so the
        // small-cap capture has a real choice to make between them.
        if (!seeded_ && ctx.elapsedMs >= SEED_MS) {
            seeded_ = true;
            unsigned int gearType = 0; int eqCount = 0;
            int found = engine::findEquippedItemKey(ctx.gw, hand_, gearSid_, sizeof(gearSid_),
                                                    &gearType, &eqCount);
            int worn = eqCount;
            if (found == 0 || eqCount <= 0) {
                // Naked member: give it something to wear so the gear-first check is real.
                if (engine::seedEquippedItem(ctx.gw, hand_, gearSid_, sizeof(gearSid_),
                                             &gearType))
                    worn = 1;
            }
            char sid[48]; sid[0] = '\0';
            int added = engine::addTestItemsToContainer(ctx.gw, hand_, 2, sid, sizeof(sid));
            char b[220]; _snprintf(b, sizeof(b) - 1,
                "SCENARIO INVOF seed worn=%d gearSid='%s' looseAdded=%d looseSid='%s'",
                worn, gearSid_[0] ? gearSid_ : "(none)", added, sid[0] ? sid : "(none)");
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }

        // PROBE (@9s): full capture vs small-cap capture.
        if (seeded_ && !probed_ && ctx.elapsedMs >= PROBE_MS) {
            probed_ = true;
            InvItemEntry full[INV_ITEMS_MAX];
            bool tFull = false;
            nFull_ = engine::captureContainerContents(ctx.gw, hand_, full, INV_ITEMS_MAX,
                                                      0, &tFull);
            eqFull_ = 0;
            for (unsigned int i = 0; i < nFull_; ++i) if (full[i].equipped) ++eqFull_;

            bool tSmall = false;
            nSmall_ = engine::captureContainerContents(ctx.gw, hand_, small_, SMALL_CAP,
                                                       0, &tSmall);
            truncSmall_ = tSmall ? 1 : 0;
            eqSmall_ = 0;
            for (unsigned int i = 0; i < nSmall_; ++i) if (small_[i].equipped) ++eqSmall_;

            // Gear-first: the small budget must be spent on equipped entries first.
            unsigned int wantEq = (eqFull_ < SMALL_CAP) ? eqFull_ : SMALL_CAP;
            gearOk_  = (eqSmall_ == wantEq);
            // Overflow must be reported (only meaningful when there IS more than the cap).
            truncOk_ = (nFull_ > SMALL_CAP) ? (truncSmall_ == 1) : (truncSmall_ == 0);

            char b[240]; _snprintf(b, sizeof(b) - 1,
                "SCENARIO INVOF capture full=%u eqFull=%u small=%u eqSmall=%u wantEq=%u "
                "trunc=%d gearOk=%d truncOk=%d",
                nFull_, eqFull_, nSmall_, eqSmall_, wantEq, truncSmall_,
                gearOk_ ? 1 : 0, truncOk_ ? 1 : 0);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }

        // ADDITIVE (@13s): reconcile against the TRUNCATED short list. Nothing may die.
        if (probed_ && !additive_ && ctx.elapsedMs >= ADDITIVE_MS) {
            additive_ = true;
            InvItemEntry tmp[INV_ITEMS_MAX];
            beforeN_ = engine::captureContainerContents(ctx.gw, hand_, tmp, INV_ITEMS_MAX, 0);
            engine::applyContainerContents(ctx.gw, hand_, nSmall_ ? small_ : 0, nSmall_,
                                           /*truncated*/ true);
            afterN_ = engine::captureContainerContents(ctx.gw, hand_, tmp, INV_ITEMS_MAX, 0);
            additiveOk_ = (afterN_ >= beforeN_);
            char b[220]; _snprintf(b, sizeof(b) - 1,
                "SCENARIO INVOF additive desired=%u before=%u after=%u destroyed=%d ok=%d",
                nSmall_, beforeN_, afterN_,
                (beforeN_ > afterN_) ? (int)(beforeN_ - afterN_) : 0,
                additiveOk_ ? 1 : 0);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }

        // Periodic content trace so the oracle can see the container never shrinks.
        if (ctx.elapsedMs - lastLogMs_ >= 1000 || lastLogMs_ == 0) {
            lastLogMs_ = ctx.elapsedMs;
            InvItemEntry tmp[INV_ITEMS_MAX];
            unsigned int hash = 0;
            unsigned int n = engine::captureContainerContents(ctx.gw, hand_, tmp,
                                                              INV_ITEMS_MAX, &hash);
            unsigned int eq = 0;
            for (unsigned int i = 0; i < n; ++i) if (tmp[i].equipped) ++eq;
            char b[180]; _snprintf(b, sizeof(b) - 1,
                "SCENARIO INVOF r=%u t=%lu count=%u equipped=%u hash=%u",
                ownRank_, (unsigned long)ctx.elapsedMs, n, eq, hash);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }

        if (ctx.elapsedMs >= DURATION_MS) {
            passed_ = have_ && probed_ && additive_ && gearOk_ && truncOk_ && additiveOk_;
            char b[240]; _snprintf(b, sizeof(b) - 1,
                "SCENARIO INVOF verdict pass=%d gearOk=%d truncOk=%d additiveOk=%d "
                "full=%u eqFull=%u small=%u eqSmall=%u before=%u after=%u",
                passed_ ? 1 : 0, gearOk_ ? 1 : 0, truncOk_ ? 1 : 0, additiveOk_ ? 1 : 0,
                nFull_, eqFull_, nSmall_, eqSmall_, beforeN_, afterN_);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            return true;
        }
        return false;
    }

private:
    // A 2-entry budget on a container holding gear + loose clutter forces the same
    // decision INV_ITEMS_MAX forces on a backpacked character.
    static const unsigned int  SMALL_CAP    = 2;
    static const unsigned long SEED_MS      = 5000;
    static const unsigned long PROBE_MS     = 9000;
    static const unsigned long ADDITIVE_MS  = 13000;
    static const unsigned long DURATION_MS  = 22000;

    bool          have_, seeded_, probed_, additive_;
    unsigned long lastLogMs_;
    unsigned int  ownRank_;
    unsigned int  hand_[5];
    char          gearSid_[48];
    InvItemEntry  small_[SMALL_CAP];
    unsigned int  nFull_, eqFull_, nSmall_, eqSmall_;
    int           truncSmall_;
    unsigned int  beforeN_, afterN_;
    bool          gearOk_, truncOk_, additiveOk_;
};

// Ground-scan radius for the drop observer (matches the WDROP scenarios).
const float INVDF_RADIUS = 18.0f;

// inv_dropfull (protocol 46 regression): the W2 DROP-vs-SNAPSHOT race that silently lost
// items. The dropper's own bag snapshot (gear already gone) could reach the peer BEFORE the
// drop intent did; the peer's reconcile destroyed its bag copy first, so the late intent's
// relocateWeaponToGround had nothing to move (moved=0) and the gear ended up existing only
// on the dropper's ground. The trigger was the drop intent debouncing its ground
// correlation (the spatial query fails in towns) while the snapshot took the FAST settle
// path - which is what a full inventory guaranteed, since the entry count could not fall
// once it was pinned at the cap.
//
// This drives the race deliberately: the HOST churns its leader's LOOSE inventory
// continuously (forcing the snapshot channel to publish that same container over and over)
// and drops an EQUIPPED gear piece in the middle of that churn. The JOIN - which does not
// own the leader - must still end up with the gear OFF its leader and ON the ground, i.e.
// conserved. The oracle additionally reads the [wd] APPLY lines for moved>0 and asserts no
// APPLY-LOST appears. INVDF log contract.
static bool selectScenarioGear(GameWorld* gw,const unsigned int owner[5],
                               unsigned int item[5],InvItemEntry* descriptor) {
    InvItemEntry rows[INV_ITEMS_MAX]; bool truncated=false;
    if (!engine::containerInventoryAvailable(owner)) return false;
    unsigned int n=engine::captureContainerContents(gw,owner,rows,INV_ITEMS_MAX,0,&truncated,true);
    if (truncated || n>=INV_ITEMS_MAX) return false;
    for (unsigned int pass=0;pass<2;++pass)
        for (unsigned int type=2;type<=3;++type)
            for (unsigned int i=0;i<n;++i) {
                if (rows[i].itemType!=type || (pass==0 && !rows[i].equipped)) continue;
                return engine::pickScenarioPhysicalItem(gw,owner,rows[i].stringID,type,item,descriptor);
            }
    return false;
}

class InventoryDropFullScenario : public Scenario {
public:
    InventoryDropFullScenario() : passed_(false),have_(false),complete_(false),dropped_(0),
        lastChurn_(0),lastSample_(0),churns_(0),actualChurn_(0),bagBase_(0),groundBase_(0) {
        memset(owner_,0,sizeof(owner_)); memset(item_,0,sizeof(item_));
        memset(&descriptor_,0,sizeof(descriptor_)); memset(&witness_,0,sizeof(witness_));
        memset(&final_,0,sizeof(final_));
    }
    virtual const char* name() const { return "inv_dropfull"; }
    virtual bool passed() const { return passed_; }
    virtual void onStart(const ScenarioContext& ctx) {
        engine::ScenarioItemSample s;
        have_=ovlRankContainer(ctx.gw,0u,owner_) &&
            selectScenarioGear(ctx.gw,owner_,item_,&descriptor_) &&
            engine::sampleScenarioItem(ctx.gw,owner_,0,descriptor_.stringID,descriptor_.itemType,item_,&s);
        if (have_) { bagBase_=s.bag; groundBase_=s.ground; }
        char b[320]; _snprintf(b,sizeof(b)-1,
            "SCENARIO INVDF start role=%s have=%d sid='%s' type=%u invBase=%d hand=%u,%u,%u,%u,%u",
            ctx.isHost ? "host" : "join",have_ ? 1 : 0,descriptor_.stringID,descriptor_.itemType,bagBase_,
            owner_[0],owner_[1],owner_[2],owner_[3],owner_[4]);
        b[sizeof(b)-1]='\0'; coop::logLine(b);
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (ctx.isHost && have_) {
            if (ctx.elapsedMs>=7000 && ctx.elapsedMs<18000 && ctx.elapsedMs-lastChurn_>=700) {
                lastChurn_=ctx.elapsedMs;
                char sid[48]; bool add=(churns_&1)==0;
                int n=add ? engine::addTestItemsToContainer(ctx.gw,owner_,1,sid,sizeof(sid)) :
                    engine::removeTestItemsFromContainer(ctx.gw,owner_,1);
                ++churns_; if (n>0) ++actualChurn_;
                char b[160]; _snprintf(b,sizeof(b)-1,"SCENARIO INVDF churn i=%u op=%s n=%d actualchurn=%u",
                    churns_,add ? "add" : "remove",n,actualChurn_);
                b[sizeof(b)-1]='\0'; coop::logLine(b);
            }
            if (!dropped_ && ctx.elapsedMs>=11000)
                dropped_=engine::dropPhysicalItemByHand(ctx.gw,item_,item_);
        }
        if (have_ && !witness_.eventId && ctx.queryItemWitness)
            ctx.queryItemWitness(ctx.gw,2,descriptor_.stringID,descriptor_.itemType,
                item_,&witness_);
        if (witness_.eventId) memcpy(item_,witness_.itemHand,sizeof(item_));
        if (!lastSample_ || ctx.elapsedMs-lastSample_>=500 || ctx.elapsedMs>=26000) {
            lastSample_=ctx.elapsedMs;
            complete_=have_ && engine::sampleScenarioItem(ctx.gw,owner_,0,descriptor_.stringID,
                descriptor_.itemType,item_,&final_);
            stability_.observe(complete_,final_,ctx.elapsedMs);
        }
        if (ctx.elapsedMs<26000) return false;
        passed_=have_ && witness_.eventId && complete_ && stability_.stable() &&
            final_.bag==bagBase_-1 && final_.ground==groundBase_+1 && final_.location==1 &&
            (!ctx.isHost || (dropped_==1 && actualChurn_>=10));
        char b[640]; _snprintf(b,sizeof(b)-1,
            "SCENARIO INVDF verdict role=%s pass=%d sid='%s' invBase=%d invAfter=%d grndAfter=%d "
            "churns=%u actualchurn=%u type=%u bagBase=%d bagFinal=%d groundBase=%d groundFinal=%d "
            "stable=%d complete=%d stableMs=%lu sampleCount=%u itemHand=%u,%u,%u,%u,%u "
            "sourceHand=%u,%u,%u,%u,%u dropOwner=%u dropId=%u",
            ctx.isHost ? "host" : "join",passed_ ? 1 : 0,descriptor_.stringID,bagBase_,final_.bag,final_.ground,
            actualChurn_,actualChurn_,descriptor_.itemType,bagBase_,final_.bag,groundBase_,final_.ground,
            stability_.stable() ? 1 : 0,complete_ ? 1 : 0,stability_.stableMs,stability_.sampleCount,
            item_[0],item_[1],item_[2],item_[3],item_[4],witness_.sourceHand[0],witness_.sourceHand[1],
            witness_.sourceHand[2],witness_.sourceHand[3],witness_.sourceHand[4],witness_.ownerId,witness_.eventId);
        b[sizeof(b)-1]='\0'; coop::logLine(b);
        return true;
    }
private:
    bool passed_,have_,complete_; int dropped_,bagBase_,groundBase_;
    unsigned long lastChurn_,lastSample_; unsigned int churns_,actualChurn_,owner_[5],item_[5];
    InvItemEntry descriptor_; engine::ScenarioItemSample final_;
    engine::ScenarioItemWitness witness_; engine::ScenarioItemStability stability_;
};

// inv_regear (protocol 47 regression): the ONE-INSTANCE invariant across a full W2
// round trip - the author's gear is dropped, the PEER picks it up, and the item must end
// up in exactly ONE place. The reported failure was the other outcome: "join picked the
// items up and had them in inventory, but the host still saw copies on the ground". The
// author's re-home ran once, off a CACHED Item* and with no retry, so any refusal (the
// object had been despawned, or the target bag would not take it) left the item in the
// peer's bag AND on the author's ground - a duplicate, permanently, because nothing
// revisited the decision.
//
// HOST owns tab 0 and drops one of its gear pieces. The JOIN relocates its own copy by
// conservation, then picks that ground item up into the tab-1 member it OWNS (so its gear
// census authors a real PICKUP intent naming the shared drop identity). The HOST then has
// to converge: its ground copy must be GONE and its copy of the tab-1 bag must HOLD the
// item. Asserting both is what makes this an invariant rather than two one-sided checks -
// ground=0 alone is satisfied by losing the item, bag=1 alone by duplicating it.
// WGRP log contract; judged by Test-GearRepickup.
class InventoryRegearScenario : public Scenario {
public:
    explicit InventoryRegearScenario(const char* scenarioName) : scenarioName_(scenarioName),
        passed_(false),have_(false),complete_(false),dropped_(0),pickedUp_(0),lastSample_(0),
        bagBase_(0),sourceBase_(0),groundBase_(0),peak_(0) {
        memset(r0_,0,sizeof(r0_)); memset(r1_,0,sizeof(r1_)); memset(item_,0,sizeof(item_));
        memset(after_,0,sizeof(after_)); memset(&descriptor_,0,sizeof(descriptor_));
        memset(&witness_,0,sizeof(witness_)); memset(&final_,0,sizeof(final_));
    }
    virtual const char* name() const { return scenarioName_; }
    virtual bool passed() const { return passed_; }
    virtual void onStart(const ScenarioContext& ctx) {
        engine::ScenarioItemSample s;
        have_=ovlRankContainer(ctx.gw,0u,r0_) && ovlRankContainer(ctx.gw,1u,r1_) &&
            selectScenarioGear(ctx.gw,r0_,item_,&descriptor_) &&
            engine::sampleScenarioItem(ctx.gw,r1_,r0_,descriptor_.stringID,descriptor_.itemType,item_,&s);
        if (have_) { bagBase_=s.bag; sourceBase_=s.source; groundBase_=s.ground; }
        char b[384]; _snprintf(b,sizeof(b)-1,
            "WGRP start role=%s have=%d sid='%s' type=%u bagBase=%d r0=%u,%u,%u,%u,%u r1=%u,%u,%u,%u,%u",
            ctx.isHost ? "host" : "join",have_ ? 1 : 0,descriptor_.stringID,descriptor_.itemType,bagBase_,
            r0_[0],r0_[1],r0_[2],r0_[3],r0_[4],r1_[0],r1_[1],r1_[2],r1_[3],r1_[4]);
        b[sizeof(b)-1]='\0'; coop::logLine(b);
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (have_ && ctx.isHost && !dropped_ && ctx.elapsedMs>=8000)
            dropped_=engine::dropPhysicalItemByHand(ctx.gw,item_,item_);
        if (have_ && !witness_.eventId && ctx.queryItemWitness) {
            if (ctx.queryItemWitness(ctx.gw,2,descriptor_.stringID,descriptor_.itemType,
                    item_,&witness_))
                memcpy(item_,witness_.itemHand,sizeof(item_));
        }
        if (!ctx.isHost && witness_.eventId && !pickedUp_ && ctx.elapsedMs>=16000)
            pickedUp_=engine::pickupPhysicalItemByHand(ctx.gw,r1_,item_,after_);
        if (!lastSample_ || ctx.elapsedMs-lastSample_>=500 || ctx.elapsedMs>=(ctx.isHost ? 40000u : 30000u)) {
            lastSample_=ctx.elapsedMs;
            // Only a recorded successful native before/after transition licenses re-keying.
            if (ctx.isHost && witness_.eventId)
                engine::readScenarioItemAfter(ctx.gw,item_,after_);
            const unsigned int* current=(after_[3] || after_[4]) ? after_ : item_;
            complete_=have_ && engine::sampleScenarioItem(ctx.gw,r1_,r0_,descriptor_.stringID,
                descriptor_.itemType,current,&final_);
            if (complete_ && final_.ground>peak_) peak_=final_.ground;
            stability_.observe(complete_,final_,ctx.elapsedMs);
        }
        if (ctx.elapsedMs<(ctx.isHost ? 40000u : 30000u)) return false;
        passed_=have_ && complete_ && stability_.stable() && witness_.eventId &&
            final_.bag==bagBase_+1 && final_.source==sourceBase_-1 && final_.ground==groundBase_ &&
            final_.location==2 && (ctx.isHost ? dropped_==1 : pickedUp_==1);
        char b[768]; _snprintf(b,sizeof(b)-1,
            "WGRP verdict role=%s pass=%d sid='%s' dropped=%d grndPeak=%d grndFinal=%d "
            "bagR1=%d bagBase=%d pickedUp=%d type=%u bagFinal=%d sourceBase=%d sourceFinal=%d "
            "groundBase=%d groundFinal=%d stable=%d complete=%d stableMs=%lu sampleCount=%u "
            "sourceHand=%u,%u,%u,%u,%u itemHand=%u,%u,%u,%u,%u dropOwner=%u dropId=%u "
            "afterItemHand=%u,%u,%u,%u,%u",
            ctx.isHost ? "host" : "join",passed_ ? 1 : 0,descriptor_.stringID,dropped_,peak_,final_.ground,
            final_.bag,bagBase_,pickedUp_,descriptor_.itemType,final_.bag,sourceBase_,final_.source,
            groundBase_,final_.ground,stability_.stable() ? 1 : 0,complete_ ? 1 : 0,
            stability_.stableMs,stability_.sampleCount,witness_.sourceHand[0],witness_.sourceHand[1],
            witness_.sourceHand[2],witness_.sourceHand[3],witness_.sourceHand[4],
            item_[0],item_[1],item_[2],item_[3],item_[4],witness_.ownerId,witness_.eventId,
            after_[0],after_[1],after_[2],after_[3],after_[4]);
        b[sizeof(b)-1]='\0'; coop::logLine(b); return true;
    }
private:
    const char* scenarioName_; bool passed_,have_,complete_;
    int dropped_,pickedUp_; unsigned long lastSample_;
    int bagBase_,sourceBase_,groundBase_,peak_;
    unsigned int r0_[5],r1_[5],item_[5],after_[5];
    InvItemEntry descriptor_; engine::ScenarioItemSample final_;
    engine::ScenarioItemWitness witness_; engine::ScenarioItemStability stability_;
};

// inv_nested_bag (protocol 48): items placed INSIDE worn containers must land inside the PEER's
// copy of the RIGHT container. A worn bag owns a private Inventory that no section of the
// wearer's own inventory mentions, so a bagged item used to be described by no snapshot at all:
// it existed for its author and nowhere else, and a bag that travelled arrived without its
// contents. Two properties are asserted, because each one hides a different bug:
//
//  1) PLACE, not presence. The item must be IN the bag - landing it loose on the character
//     would satisfy "the peer has it" while leaving the bag empty for the next relocation.
//  2) The right bag, and only that bag - PER BAG, with a different quantity in each. Bags of
//     the same template are indistinguishable by (sid,type), and the apply side used to point
//     every parent's contents at whichever copy it read first: the second apply reconciled away
//     what the first had just placed and the other bag was never reconciled at all. Comparing
//     the per-bag deltas as a SORTED multiset catches that collapse without needing the two
//     clients to agree on carry order.
//
//     The run TRIES to arrange two same-template bags (each client mints its own, since a
//     fabricated container never replicates - an empty bag would swallow the contents it stood
//     in for). Kenshi refuses: a character's loose storage IS its worn backpack, so a spare bag
//     would be a bag inside a bag ("[mk] tryAddItem-fail ... type=46"). The multi-bag assertion
//     therefore engages only where the engine allows several containers in one inventory; on a
//     one-bag carrier the run still asserts (1), and `bags` in the verdict records which case
//     was actually under test rather than leaving it to be guessed.
//
// Everything is measured as a DELTA against each side's own baseline: the probe is a common
// template the fixture's bag may already hold, so an absolute count would pass on the save's
// own contents with nothing having crossed the wire.
class InvNestedBagScenario : public Scenario {
public:
    InvNestedBagScenario()
        : passed_(false), have_(false), isHost_(false), type_(0), bagType_(0), step_(0),
          bags_(0), minted_(0), lastLogMs_(0) {
        for (int i = 0; i < 5; ++i) hand_[i] = 0;
        sid_[0] = '\0'; bagSid_[0] = '\0';
        for (int i = 0; i < BAGS_MAX; ++i) { base_[i] = -1; cur_[i] = -1; added_[i] = 0; }
    }

    virtual const char* name() const { return "inv_nested_bag"; }

    virtual void onStart(const ScenarioContext& ctx) {
        isHost_ = ctx.isHost;
        // The bag carrier: whichever squad member actually carries a container. Both clients
        // load the same save, so they resolve the SAME character and the same bag.
        have_ = findBagCarrier(ctx.gw, hand_, bagSid_, sizeof(bagSid_), &bagType_);
        engine::commonTestItemSid(ctx.gw, sid_, sizeof(sid_), &type_);
        // TRY to mint a second container LOCALLY on both clients (each side arranging its own is
        // the only way to put two identical bags in play, since a fabricated container never
        // replicates). Kenshi normally refuses - a spare bag inside the worn bag - and then the
        // run asserts the one-bag case; `minted` records which way it went.
        if (have_ && bagSid_[0]) {
            minted_ = engine::addItemsToContainerBySid(ctx.gw, hand_, bagSid_, bagType_, 1, 0, "", "");
        }
        bags_ = have_ ? engine::nestedContainerCount(ctx.gw, hand_) : -1;
        if (bags_ > BAGS_MAX) bags_ = BAGS_MAX;
        for (int b = 0; b < bags_; ++b)
            base_[b] = engine::countInNestedContainer(ctx.gw, hand_, sid_, type_, (unsigned int)b);
        char d[64]; distStr(base_, d, sizeof(d));
        char b[300];
        _snprintf(b, sizeof(b) - 1,
            "SCENARIO NEST anchor host=%d have=%d hand=%u,%u,%u,%u,%u sid='%s' type=%u "
            "bag='%s' bagType=%u minted=%d bags=%d base='%s'",
            isHost_ ? 1 : 0, have_ ? 1 : 0, hand_[0], hand_[1], hand_[2], hand_[3], hand_[4],
            sid_[0] ? sid_ : "(none)", type_, bagSid_[0] ? bagSid_ : "(none)", bagType_,
            minted_, bags_, d);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        // HOST @8s: fill the two bags with DIFFERENT quantities. Late enough that both sides
        // have seeded their inventory publishers, so this is a real edge rather than part of
        // the initial convergence; different quantities make a collapse into one bag visible.
        if (isHost_ && ready() && step_ == 0 && ctx.elapsedMs >= 8000) {
            step_ = 1;
            for (int b = 0; b < bags_ && b < (int)(sizeof(WANT) / sizeof(WANT[0])); ++b)
                added_[b] = engine::addItemToNestedContainer(ctx.gw, hand_, sid_, type_,
                                                             WANT[b], (unsigned int)b);
            char d[64]; distStr(added_, d, sizeof(d));
            char b[220];
            _snprintf(b, sizeof(b) - 1, "SCENARIO NEST ADD sid='%s' type=%u added='%s'",
                      sid_, type_, d);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }

        if (ready() && (ctx.elapsedMs - lastLogMs_ >= 500 || lastLogMs_ == 0)) {
            lastLogMs_ = ctx.elapsedMs;
            for (int b = 0; b < bags_; ++b)
                cur_[b] = engine::countInNestedContainer(ctx.gw, hand_, sid_, type_, (unsigned int)b);
            char d[64]; distStr(cur_, d, sizeof(d));
            char b[220];
            _snprintf(b, sizeof(b) - 1, "SCENARIO NEST %s t=%lu inBags='%s' bags=%d",
                      isHost_ ? "HOST" : "JOIN", (unsigned long)ctx.elapsedMs, d, bags_);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }

        unsigned long dur = isHost_ ? HOST_DURATION_MS : JOIN_DURATION_MS;
        if (ctx.elapsedMs >= dur) {
            // The per-bag deltas, SORTED: a multiset comparison needs no agreement between the
            // clients about which bag is which, but still catches both groups landing in one.
            int dl[BAGS_MAX];
            int total = 0;
            for (int b = 0; b < bags_; ++b) {
                dl[b] = (cur_[b] >= 0 && base_[b] >= 0) ? (cur_[b] - base_[b]) : -999;
                total += dl[b];
            }
            sortAsc(dl, bags_);
            char dd[64]; distStrN(dl, bags_, dd, sizeof(dd));
            char wd[64];
            { int w[BAGS_MAX]; for (int b = 0; b < bags_; ++b) w[b] = WANT[b];
              sortAsc(w, bags_); distStrN(w, bags_, wd, sizeof(wd)); }
            bool converged = ready() && (strcmp(dd, wd) == 0);
            // The host must also prove it performed every placement: a failed setup would
            // otherwise leave both sides equal and read as convergence.
            bool authored = true;
            for (int b = 0; b < bags_; ++b) if (added_[b] != WANT[b]) authored = false;
            passed_ = isHost_ ? (converged && authored) : converged;
            char cd[64]; distStr(cur_, cd, sizeof(cd));
            char bd[64]; distStr(base_, bd, sizeof(bd));
            char b[340];
            _snprintf(b, sizeof(b) - 1,
                "SCENARIO NEST verdict role=%s pass=%d sid='%s' bags=%d minted=%d want='%s' "
                "base='%s' inBags='%s' delta='%s' total=%d",
                isHost_ ? "host" : "join", passed_ ? 1 : 0, sid_[0] ? sid_ : "(none)",
                bags_, minted_, wd, bd, cd, dd, total);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            return true;
        }
        return false;
    }

    virtual bool passed() const { return passed_; }

private:
    enum { BAGS_MAX = 4 };
    static const int           WANT[2];          // per-bag placements (deliberately unequal)
    static const unsigned long HOST_DURATION_MS = 30000;
    static const unsigned long JOIN_DURATION_MS = 28000;

    // At least one container and a probe template to put in it, or there is nothing to assert.
    bool ready() const { return have_ && sid_[0] && bags_ >= 1; }

    static void sortAsc(int* a, int n) {
        for (int i = 1; i < n; ++i)
            for (int j = i; j > 0 && a[j] < a[j - 1]; --j) { int t = a[j]; a[j] = a[j - 1]; a[j - 1] = t; }
    }
    void distStr(const int* a, char* out, unsigned int len) const { distStrN(a, bags_, out, len); }
    static void distStrN(const int* a, int n, char* out, unsigned int len) {
        out[0] = '\0';
        for (int i = 0; i < n; ++i) {
            char one[24];
            _snprintf(one, sizeof(one) - 1, (i == 0) ? "%d" : ",%d", a[i]);
            one[sizeof(one) - 1] = '\0';
            if (strlen(out) + strlen(one) + 1 >= len) break;
            strcat(out, one);
        }
    }

    // First player character carrying a CONTAINER, plus that container's template. Both
    // clients walk the squad in the same order from the same save, so they agree on it.
    static bool findBagCarrier(GameWorld* gw, unsigned int out[5], char* outSid,
                               unsigned int outLen, unsigned int* outType) {
        EntityState sq[32];
        unsigned int n = engine::captureSquad(gw, /*leaderOnly*/ false, sq, 32);
        for (unsigned int i = 0; i < n; ++i) {
            unsigned int h[5] = { sq[i].hType, sq[i].hContainer, sq[i].hContainerSerial,
                                  sq[i].hIndex, sq[i].hSerial };
            InvItemEntry ent[INV_ITEMS_MAX];
            unsigned int ni = engine::captureContainerContents(gw, h, ent, INV_ITEMS_MAX, 0);
            for (unsigned int k = 0; k < ni; ++k) {
                if (!engine::isContainerItemType(ent[k].itemType)) continue;
                for (int j = 0; j < 5; ++j) out[j] = h[j];
                strncpy(outSid, ent[k].stringID, outLen - 1); outSid[outLen - 1] = '\0';
                if (outType) *outType = ent[k].itemType;
                return true;
            }
        }
        return false;
    }

    bool          passed_, have_, isHost_;
    unsigned int  type_, bagType_;
    int           step_;
    int           bags_, minted_;
    int           base_[BAGS_MAX], cur_[BAGS_MAX], added_[BAGS_MAX];
    unsigned long lastLogMs_;
    unsigned int  hand_[5];
    char          sid_[48];
    char          bagSid_[48];
};
const int InvNestedBagScenario::WANT[2] = { 2, 1 };

// inv_dump_all: the player's ACTUAL workflow, which is a burst rather than the one-item round
// trip every other gear gate exercises - dump a character's ENTIRE kit on the ground at once and
// hoover all of it up with a second character. That difference is what the previous gates missed,
// in three ways at once:
//
//  1) MANY drops in one tick. Each authored drop mints a ground track, and a track was retired
//     after WD_DEAD_READS_MAX *engine ticks* - about 25 ms at the main loop's ~100-125 Hz. A
//     player's session showed a track pruned 29 ms after its own drop; the pickup that arrived
//     32 s later was answered "untracked" and the author's copy stayed on the ground forever.
//     Asserting the author's ground count returns to ZERO is what catches that leftover.
//
//  2) ONE character receives everything, so its grid fills and the engine stows the tail INSIDE
//     the worn backpack. A bagged item is invisible to the top-level-only search the drop mirror
//     uses, so the mirror concluded it had no copy and FABRICATED one (APPLY-HEALED) - the real
//     item stayed in the bag and a minted duplicate landed on the ground. Counting the picker's
//     holdings WITH nested contents is the only way to see the items at all, and the re-drop leg
//     below is what forces the mirror to reach into the bag.
//
//  3) CONSERVATION over the whole burst, not per item: totals on both sides must add up. A gate
//     that checks one item cannot see a burst lose its tail or duplicate its head.
//
// Every count is a DELTA against each side's own baseline - the kit templates are ordinary gear
// the receiving character may already carry, so absolute counts would pass on the save's own
// contents with nothing having crossed the wire.
class InvDumpAllScenario : public Scenario {
public:
    explicit InvDumpAllScenario(const char* scenarioName)
        : scenarioName_(scenarioName),
          passed_(false), have_(false), isHost_(false), nKit_(0), wantTotal_(0), minted_(0),
          dropped_(0), pickedUp_(0), reDropped_(0), grndPeak_(0), grndFinal_(-1), heldFinal_(-1),
          lastTryMs_(0), tries_(0), lastLogMs_(0), step_(0) {
        for (int i = 0; i < 5; ++i) { r0_[i] = 0; r1_[i] = 0; }
        for (int i = 0; i < KIT_MAX; ++i) baseOf_[i] = 0;
    }
    virtual const char* name() const { return scenarioName_; }

    virtual void onStart(const ScenarioContext& ctx) {
        isHost_ = ctx.isHost;
        have_ = ovlRankContainer(ctx.gw, 0u, r0_) && ovlRankContainer(ctx.gw, 1u, r1_);
        // BOTH sides enumerate rank 0's kit from their own copy: the fixture is shared, so the
        // host learns what to drop and the join learns what to hunt for without a side channel.
        if (have_) have_ = readKit(ctx.gw);
        // The fixture's own kit is a couple of pieces - a trickle, which is what every existing
        // gear gate already covers. Mint extra copies of the FIRST template so the dump is a real
        // BURST, and same-template copies at that: several indistinguishable instances in flight
        // at once is precisely what the drop identity has to keep straight.
        if (have_) {
            for (int i = 0; i < nKit_; ++i) baseOf_[i] = heldOf(ctx.gw, i);
            // Both clients mint their own copies: a fabricated item does not replicate, and the
            // conservation ledger below is evaluated per side against that side's own count.
            int mi = mintable();
            if (mi >= 0) {
                // Into the worn BACKPACK, not the character's own grid: a character has two
                // weapon slots and Kenshi refuses the rest ("[mk] tryAddItem-fail ... type=2"),
                // so top-level minting cannot build a burst at all. The bag is also where the
                // player's own items sit, and dumping from it is what exercises the mirror's
                // reach into a carried container - the reach whose absence fabricated duplicates.
                minted_ = engine::addItemToNestedContainer(ctx.gw, r0_, kit_[mi].sid,
                                                           kit_[mi].type, BURST_EXTRA, 0);
                if (minted_ == 0)
                    minted_ = engine::addItemsToContainerBySid(ctx.gw, r0_, kit_[mi].sid,
                                                               kit_[mi].type, BURST_EXTRA,
                                                               kit_[mi].quality,
                                                               kit_[mi].manufacturer,
                                                               kit_[mi].material);
                if (minted_ > 0) kit_[mi].want += minted_;
            }
        }
        for (int i = 0; i < nKit_; ++i) wantTotal_ += kit_[i].want;
        char b[260]; _snprintf(b, sizeof(b) - 1,
            "WDMP start role=%s have=%d kit=%d want=%d minted=%d r0=%u,%u,%u,%u,%u "
            "r1=%u,%u,%u,%u,%u", isHost_ ? "host" : "join", have_ ? 1 : 0, nKit_, wantTotal_,
            minted_, r0_[0], r0_[1], r0_[2], r0_[3], r0_[4], r1_[0], r1_[1], r1_[2], r1_[3], r1_[4]);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (!have_ || nKit_ == 0) {
            if (ctx.elapsedMs >= 6000) { passed_ = false; return true; }
            return false;
        }

        // ---- Leg 1: the host dumps the WHOLE kit in a single tick ----------------------
        if (isHost_ && step_ == 0 && ctx.elapsedMs >= DROP_MS) {
            step_ = 1;
            for (int i = 0; i < nKit_; ++i)
                for (int c = 0; c < kit_[i].want; ++c) {
                    int d = engine::dropItemFromInventory(ctx.gw, r0_, kit_[i].sid, kit_[i].type, 1);
                    if (d == 0) {
                        int un = engine::unequipItemToLoose(ctx.gw, r0_, kit_[i].sid,
                                                            kit_[i].type, 1);
                        if (un > 0)
                            d = engine::dropItemFromInventory(ctx.gw, r0_, kit_[i].sid,
                                                              kit_[i].type, 1);
                        if (d == 0)
                            d = engine::dropItemFromInventory(ctx.gw, r0_, kit_[i].sid,
                                                              kit_[i].type, 1, 0,
                                                              /*allowEquipped*/ true);
                        // The burst lives in the worn bag (see onStart), which no top-level drop
                        // can reach - the same blind spot the drop mirror had.
                        if (d == 0)
                            d = engine::dropItemFromNestedContainer(ctx.gw, r0_, kit_[i].sid,
                                                                    kit_[i].type, 1);
                    }
                    kit_[i].dropped += d; dropped_ += d;
                }
            char b[180]; _snprintf(b, sizeof(b) - 1,
                "WDMP host-dumped kit=%d want=%d dropped=%d ground=%d", nKit_, wantTotal_,
                dropped_, groundCount(ctx.gw));
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }

        // ---- Leg 2: the JOIN hoovers all of it into ONE character ----------------------
        // Retried per template: the peer's conservation relocation is debounced, and a burst
        // arrives over several ticks.
        if (!isHost_ && pickedUp_ < wantTotal_ && ctx.elapsedMs >= PICKUP_MS &&
            tries_ < MAX_TRIES && (ctx.elapsedMs - lastTryMs_ >= TRY_EVERY_MS)) {
            lastTryMs_ = ctx.elapsedMs; ++tries_;
            for (int i = 0; i < nKit_; ++i)
                while (kit_[i].got < kit_[i].want) {
                    if (engine::pickupWorldItemIntoInventory(ctx.gw, r1_, kit_[i].sid,
                                                             kit_[i].type, RADIUS) <= 0) break;
                    ++kit_[i].got; ++pickedUp_;
                }
            char b[200]; _snprintf(b, sizeof(b) - 1,
                "WDMP join-hoover try=%u got=%d/%d held=%d", tries_, pickedUp_, wantTotal_,
                heldCount(ctx.gw));
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }

        // ---- Leg 3: the JOIN re-drops one item, which by now may live in the backpack ---
        // This is what forces the drop MIRROR to reach into a carried container instead of
        // fabricating: the grid is full after leg 2, so the engine stowed the tail in the bag.
        if (!isHost_ && step_ == 0 && pickedUp_ > 0 && ctx.elapsedMs >= REDROP_MS) {
            step_ = 1;
            int last = -1;
            for (int i = 0; i < nKit_; ++i) if (kit_[i].got > 0) last = i;
            if (last >= 0) {
                reDropped_ = engine::dropItemFromInventory(ctx.gw, r1_, kit_[last].sid,
                                                           kit_[last].type, 1, 0,
                                                           /*allowEquipped*/ true);
                if (reDropped_ == 0)
                    reDropped_ = engine::dropItemFromNestedContainer(ctx.gw, r1_, kit_[last].sid,
                                                                     kit_[last].type, 1);
                char b[200]; _snprintf(b, sizeof(b) - 1,
                    "WDMP join-redrop sid='%s' type=%u n=%d", kit_[last].sid, kit_[last].type,
                    reDropped_);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
        }

        // The AUTHOR's series is the evidence for the leftover: its ground total must rise with
        // the dump and come back to zero once every pickup is honoured.
        if (isHost_ && (ctx.elapsedMs - lastLogMs_ >= 1000 || lastLogMs_ == 0)) {
            lastLogMs_ = ctx.elapsedMs;
            int grnd = groundCount(ctx.gw);
            if (grnd > grndPeak_) grndPeak_ = grnd;
            char b[180]; _snprintf(b, sizeof(b) - 1,
                "WDMP host t=%lu ground=%d peak=%d heldR1=%d",
                (unsigned long)ctx.elapsedMs, grnd, grndPeak_, heldCount(ctx.gw));
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }

        unsigned long dur = isHost_ ? HOST_DURATION_MS : JOIN_DURATION_MS;
        if (ctx.elapsedMs >= dur) {
            // CONSERVATION, per template and per SIDE. Every instance the host dumped must exist
            // exactly once on this client - either still on the ground or in the picker's bag.
            // Stating it that way is what makes the assertion hold no matter how much of the
            // burst the harness's own pickup managed to take, and it catches both failures the
            // player reported with one equality: a SURPLUS is the duplicate (the peer holds it
            // and our ground copy was never retired, or a mirror fabricated a second one), and a
            // DEFICIT is the item that never arrived.
            char dist[200]; dist[0] = '\0';
            bool conserved = true;
            for (int i = 0; i < nKit_; ++i) {
                int g = engine::countFreeGroundItemsNear(ctx.gw, r0_, kit_[i].sid, kit_[i].type,
                                                         RADIUS);
                int b = heldOf(ctx.gw, i) - baseOf_[i];
                if (g + b != kit_[i].want) conserved = false;
                char one[48]; _snprintf(one, sizeof(one) - 1, "%s%d+%d/%d", i ? "," : "", g, b,
                                        kit_[i].want);
                one[sizeof(one) - 1] = '\0';
                strncat(dist, one, sizeof(dist) - strlen(dist) - 1);
            }
            grndFinal_ = groundCount(ctx.gw);
            heldFinal_ = heldCount(ctx.gw);
            if (isHost_) {
                passed_ = (dropped_ == wantTotal_) && (grndPeak_ >= wantTotal_) && conserved;
                char b[300]; _snprintf(b, sizeof(b) - 1,
                    "WDMP verdict role=host pass=%d kit=%d want=%d dropped=%d grndPeak=%d "
                    "grndFinal=%d heldR1=%d conserved=%d dist='%s'", passed_ ? 1 : 0, nKit_,
                    wantTotal_, dropped_, grndPeak_, grndFinal_, heldFinal_, conserved ? 1 : 0,
                    dist);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            } else {
                // The harness's own pickup is best-effort (an armour slot can be occupied, a grid
                // full), so requiring the WHOLE burst would make the gate flaky about something
                // other than replication. It only has to move enough of it to have signal; the
                // conservation equality above is the actual invariant.
                int need = (wantTotal_ >= 3) ? MIN_PICKED : 1;
                passed_ = (pickedUp_ >= need) && conserved;
                char b[300]; _snprintf(b, sizeof(b) - 1,
                    "WDMP verdict role=join pass=%d kit=%d want=%d pickedUp=%d tries=%u "
                    "reDropped=%d grndFinal=%d held=%d conserved=%d dist='%s'", passed_ ? 1 : 0,
                    nKit_, wantTotal_, pickedUp_, tries_, reDropped_, grndFinal_, heldFinal_,
                    conserved ? 1 : 0, dist);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
            return true;
        }
        return false;
    }
    virtual bool passed() const { return passed_; }

private:
    static const unsigned long DROP_MS           = 8000;
    static const unsigned long PICKUP_MS         = 14000;
    static const unsigned long REDROP_MS         = 30000;
    static const unsigned long TRY_EVERY_MS      = 1500;
    static const unsigned int  MAX_TRIES         = 12;
    static const unsigned long JOIN_DURATION_MS  = 46000;
    // Outlive the join by the author's full re-home + parked-pickup window (WD_REHOME_MAX_MS)
    // plus slack, so a deferred pickup has actually run out of retries by the verdict.
    static const unsigned long HOST_DURATION_MS  = 58000;
    static const int           KIT_MAX           = 16;
    // Extra same-template copies minted onto the dumping character, so the dump is a burst rather
    // than the trickle the fixture's own kit provides.
    static const int           BURST_EXTRA       = 5;
    // Enough of the burst moved to give the conservation equality something to say.
    static const int           MIN_PICKED        = 2;
    static const float         RADIUS;

    // manufacturer/material are carried because the engine factory REQUIRES the manufacturer to
    // build a weapon at all - minting the burst with an empty one silently adds nothing.
    struct KitItem {
        char sid[48]; unsigned int type; int quality;
        char manufacturer[48]; char material[48];
        int want; int dropped; int got;
    };

    // Tab 0's CONSERVED kit (weapons/armour/containers ride the W2 relocation channel, which is
    // the channel under test). One entry per distinct instance, capped: the point is a burst, and
    // KIT_MAX is already well past the batch sizes that used to starve.
    bool readKit(GameWorld* gw) {
        InvItemEntry it[INV_ITEMS_MAX];
        unsigned int n = engine::captureContainerContents(gw, r0_, it, INV_ITEMS_MAX, 0);
        for (unsigned int i = 0; i < n && nKit_ < KIT_MAX; ++i) {
            if (!engine::isConservedItemType(it[i].itemType)) continue;
            // A container must not be dumped here: fabricating one is forbidden by design, so a
            // bag that fails to relocate has no convergent end state to assert.
            if (engine::isContainerItemType(it[i].itemType)) continue;
            // Same template twice in the kit would double-count in the conservation sums.
            bool dup = false;
            for (int k = 0; k < nKit_ && !dup; ++k)
                if (kit_[k].type == it[i].itemType &&
                    strcmp(kit_[k].sid, it[i].stringID) == 0) { ++kit_[k].want; dup = true; }
            if (dup) continue;
            KitItem& k = kit_[nKit_++];
            strncpy(k.sid, it[i].stringID, sizeof(k.sid) - 1);
            k.sid[sizeof(k.sid) - 1] = '\0';
            strncpy(k.manufacturer, it[i].manufacturer, sizeof(k.manufacturer) - 1);
            k.manufacturer[sizeof(k.manufacturer) - 1] = '\0';
            strncpy(k.material, it[i].material, sizeof(k.material) - 1);
            k.material[sizeof(k.material) - 1] = '\0';
            k.type = it[i].itemType; k.quality = (int)it[i].quality;
            k.want = 1; k.dropped = 0; k.got = 0;
        }
        return nKit_ > 0;
    }

    // Which kit template to mint the burst from. ARMOUR first: a character has two weapon slots
    // and both its own grid and its worn bag refuse a third weapon ("[mk] tryAddItem-fail
    // ... type=2"), so a weapon simply cannot be multiplied. A weapon is the fallback and needs
    // its manufacturer GameData or the factory returns null. Returns -1 when nothing qualifies,
    // in which case the run still exercises the fixture's own (small) kit and says so.
    int mintable() {
        for (int i = 0; i < nKit_; ++i) if (kit_[i].type == 3u) return i;
        for (int i = 0; i < nKit_; ++i)
            if (kit_[i].type != 2u || kit_[i].manufacturer[0] != '\0') return i;
        return -1;
    }

    // What the RECEIVING character holds of kit template `i`, INCLUDING what its carried
    // containers hold - after a bulk pickup the tail of the burst lives in the backpack, so a
    // top-level count reads a successful transfer as a loss.
    int heldOf(GameWorld* gw, int i) {
        InvItemEntry it[INV_ITEMS_MAX];
        unsigned int n = engine::captureContainerContents(gw, r1_, it, INV_ITEMS_MAX, 0, 0,
                                                          /*includeNested=*/true);
        int c = 0;
        for (unsigned int j = 0; j < n; ++j) {
            if (it[j].itemType != kit_[i].type) continue;
            if (strcmp(it[j].stringID, kit_[i].sid) != 0) continue;
            int q = it[j].quantity; if (q < 1) q = 1;
            c += q;
        }
        return c;
    }

    int heldCount(GameWorld* gw) {
        int c = 0;
        for (int i = 0; i < nKit_; ++i) c += heldOf(gw, i);
        return c;
    }

    // Free ground items of the kit templates near the DROP site (rank 0's character).
    int groundCount(GameWorld* gw) {
        int c = 0;
        for (int k = 0; k < nKit_; ++k)
            c += engine::countFreeGroundItemsNear(gw, r0_, kit_[k].sid, kit_[k].type, RADIUS);
        return c;
    }

    const char*   scenarioName_;
    bool          passed_, have_, isHost_;
    unsigned int  r0_[5], r1_[5];
    KitItem       kit_[KIT_MAX];
    int           baseOf_[KIT_MAX];
    int           nKit_, wantTotal_, minted_;
    int           dropped_, pickedUp_, reDropped_;
    int           grndPeak_, grndFinal_, heldFinal_;
    unsigned long lastTryMs_;
    unsigned int  tries_;
    unsigned long lastLogMs_;
    int           step_;
};
const float InvDumpAllScenario::RADIUS = 60.0f;

// A world container is a single stock, even when both players take its last unit.
// Then a join deposits it back and the host adds new stock after the previous loot.
class CriticalStockScenario : public Scenario {
public:
    CriticalStockScenario(const char* scenario = "critical_stock", int kind = 0) :
        passed_(false), have_(false), step_(0), lastLog_(0), raceOk_(false),
        depositOk_(false), restockOk_(false), type_(0), base_(0), scenario_(scenario), kind_(kind),
        seedCount_(kind == 5 ? 2 : 1), pendingUseBlocked_(kind != 6) {
        memset(r_, 0, sizeof(r_)); memset(chest_, 0, sizeof(chest_)); sid_[0] = 0;
    }
    virtual const char* name() const { return scenario_; }
    virtual void onStart(const ScenarioContext& ctx) {
        if (ctx.isHost) pendingUseBlocked_ = true;
        EntityState squad[32];
        unsigned int ns = engine::captureSquad(ctx.gw, false, squad, 32);
        bool found[2] = { false, false };
        for (unsigned int i = 0; i < ns; ++i) {
            unsigned int hand[5] = { squad[i].hType, squad[i].hContainer,
                squad[i].hContainerSerial, squad[i].hIndex, squad[i].hSerial };
            int cls = engine::inventoryOwnerClass(hand);
            if (cls != 1 && cls != 2) continue;
            int role = (cls == 1) == ctx.isHost ? 0 : 1;
            if (!found[role]) { memcpy(r_[role], hand, sizeof(hand)); found[role] = true; }
        }
        have_ = found[0] && found[1];
        engine::ContRead rows[96];
        unsigned int n = (kind_ == 0 || kind_ == 3) ? engine::enumContainersNear(ctx.gw, 400.0f, rows, 96) :
                                     engine::enumLootInventoriesNear(ctx.gw, 400.0f, rows, 96, false);
        unsigned int chosen = n;
        for (unsigned int i = 0; i < n; ++i)
            if (rows[i].complete && rows[i].hasInv && rows[i].nEntries > 0 &&
                (kind_ != 2 || rows[i].isTrader) &&
                (chosen == n || rows[i].hand[3] < rows[chosen].hand[3]))
                chosen = i;
        have_ = have_ && chosen != n;
        if (chosen != n) {
            memcpy(chest_, rows[chosen].hand, sizeof(chest_));
            InvItemEntry items[INV_ITEMS_MAX];
            unsigned int ni = engine::captureContainerContents(ctx.gw, chest_, items, INV_ITEMS_MAX, 0);
            if (ni) { strcpy(sid_, items[0].stringID); type_ = items[0].itemType; }
            else have_ = false;
        }
        if (kind_ == 1 || kind_ == 2) {
            engine::commonTestItemSid(ctx.gw, sid_, sizeof(sid_), &type_);
            have_ = found[0] && found[1] && sid_[0];
            if (ctx.isHost && kind_ == 1) {
                bool picked = engine::pickDownSubject(ctx.gw, chest_);
                if (!picked && n) { memcpy(chest_, rows[0].hand, sizeof(chest_)); picked = true; }
                have_ = have_ && picked;
            }
            if (ctx.isHost && kind_ == 2) {
                have_ = have_ && n > 0;
                if (n) memcpy(chest_, rows[0].hand, sizeof(chest_));
            }
            if (!ctx.isHost) memset(chest_, 0, sizeof(chest_));
        }
        if (kind_ == 3) {
            unsigned int pick = n;
            for (unsigned int i = 0; i < n; ++i)
                if (rows[i].complete && rows[i].hasInv &&
                    (rows[i].classType == 4 || rows[i].classType == 6 || rows[i].classType == 10) &&
                    (pick == n || rows[i].hand[3] < rows[pick].hand[3])) pick = i;
            have_ = found[0] && found[1] && pick != n;
            if (pick != n) {
                memcpy(chest_, rows[pick].hand, sizeof(chest_));
                engine::ProdRead machine;
                if (engine::readMachineByHand(chest_, &machine) && machine.outSid[0]) {
                    strcpy(sid_, machine.outSid); type_ = 4;
                } else {
                    engine::commonTestItemSid(ctx.gw, sid_, sizeof(sid_), &type_);
                }
                char b[240]; _snprintf(b, sizeof(b)-1,
                    "CRIT MACHINE hand=%u,%u class=%d name='%s' sid='%s' out='%s'",
                    chest_[3], chest_[4], rows[pick].classType, rows[pick].name,
                    rows[pick].sid, sid_);
                b[sizeof(b)-1] = 0; coop::logLine(b);
            }
        }
        if (kind_ >= 4) {
            engine::ProdRead machines[48];
            unsigned int nm = engine::enumMachinesNear(ctx.gw, 100.0f, machines, 48);
            unsigned int pick = nm;
            for (unsigned int i = 0; i < nm; ++i) {
                char b[240]; _snprintf(b, sizeof(b)-1,
                    "CRIT MACHINE census hand=%u,%u class=%d mine=%.3f inputs=%d name='%s' out='%s'",
                    machines[i].hand[3], machines[i].hand[4], machines[i].classType,
                    machines[i].miningLevel, machines[i].nInputs, machines[i].name, machines[i].outSid);
                b[sizeof(b)-1] = 0; coop::logLine(b);
                bool eligible = kind_ >= 4 ? machines[i].miningLevel > 0.0f :
                    (machines[i].classType == 4 && machines[i].miningLevel <= 0.0f &&
                     machines[i].nInputs > 0);
                if (eligible && machines[i].complete && machines[i].outSid[0] &&
                    (pick == nm || machines[i].hand[3] < machines[pick].hand[3])) pick = i;
            }
            have_ = found[0] && found[1] && pick != nm;
            if (pick != nm) {
                memcpy(chest_, machines[pick].hand, sizeof(chest_));
                strcpy(sid_, machines[pick].outSid); type_ = 4;
                char b[240]; _snprintf(b, sizeof(b)-1,
                    "CRIT MACHINE hand=%u,%u class=%d name='%s' sid='%s' out='%s' buffer=%.3f",
                    chest_[3], chest_[4], machines[pick].classType, machines[pick].name,
                    machines[pick].sid, sid_, machines[pick].outAmount);
                b[sizeof(b)-1] = 0; coop::logLine(b);
            }
        }
        if (have_) {
            engine::applyContainerContents(ctx.gw, r_[0], 0, 0);
            engine::applyContainerContents(ctx.gw, r_[1], 0, 0);
        }
        char b[180]; _snprintf(b, sizeof(b)-1,
            "CRIT ANCHOR have=%d containers=%u selected=%u r0=%u,%u r1=%u,%u",
            have_, n, chosen, r_[0][3], r_[0][4], r_[1][3], r_[1][4]);
        b[sizeof(b)-1] = 0; coop::logLine(b);
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (!have_) { if (ctx.elapsedMs >= 5000) return true; return false; }
        if (ctx.isHost && step_ == 0 && ctx.elapsedMs >= 2000) {
            if (kind_ == 1) engine::killSubject(ctx.gw, chest_);
            engine::applyContainerContents(ctx.gw, chest_, 0, 0);
            int added = 0;
            if (kind_ >= 4) {
                unsigned int operations = 0;
                for (; operations < 1000 && added < seedCount_; ++operations) {
                    // Advance only fractional progress; the native operate call
                    // must create the actual ore through the production callback.
                    engine::writeMachineByHand(chest_, -1, 0.99999f, false, 0, 0, 0);
                    if (!engine::operateMachineByHand(ctx.gw, chest_, 1.0f)) break;
                    added = 0;
                    InvItemEntry produced[INV_ITEMS_MAX];
                    unsigned int np = engine::captureContainerContents(ctx.gw, chest_, produced,
                                                                       INV_ITEMS_MAX, 0);
                    for (unsigned int i = 0; i < np; ++i)
                        if (strcmp(produced[i].stringID, sid_) == 0) {
                            type_ = produced[i].itemType; added += produced[i].quantity;
                        }
                }
                engine::ProdRead after;
                bool read = engine::readMachineByHand(chest_, &after);
                char b[180]; _snprintf(b, sizeof(b)-1,
                    "CRIT PRODUCTION operations=%u physical=%d buffer=%.3f state=%d",
                    operations, added, read ? after.outAmount : -1.0f,
                    read ? after.productionState : -1);
                b[sizeof(b)-1] = 0; coop::logLine(b);
            } else {
                added = engine::addItemsToContainerBySid(ctx.gw, chest_, sid_, type_, 1, 0, 0, 0);
            }
            char b[160]; _snprintf(b, sizeof(b)-1, "CRIT SEED added=%d sid='%s' type=%u", added, sid_, type_);
            b[sizeof(b)-1] = 0; coop::logLine(b);
            baseOf_[0] = count(ctx.gw, r_[0]); baseOf_[1] = count(ctx.gw, r_[1]);
            base_ = baseOf_[0] + baseOf_[1];
            step_ = added == seedCount_ ? 1 : -1;
        }
        if (!ctx.isHost && step_ == 0) {
            if ((kind_ == 1 || kind_ == 2) && ctx.elapsedMs >= 6000 && chest_[3] == 0) {
                Character* chars[128]; EntityState states[128];
                unsigned int nn = engine::listNpcsWide(ctx.gw, 400.0f, chars, states, 128);
                for (unsigned int i = 0; i < nn; ++i) {
                    unsigned int h[5] = { states[i].hType, states[i].hContainer,
                        states[i].hContainerSerial, states[i].hIndex, states[i].hSerial };
                    if (engine::inventoryOwnerClass(h) != 0 || count(ctx.gw, h) != 1) continue;
                    memcpy(chest_, h, sizeof(chest_)); break;
                }
            }
            InvItemEntry items[INV_ITEMS_MAX];
            unsigned int ni = engine::captureContainerContents(ctx.gw, chest_, items, INV_ITEMS_MAX, 0);
            if (ctx.elapsedMs >= 6000 && ni == 1 && items[0].quantity == seedCount_) {
                strcpy(sid_, items[0].stringID); type_ = items[0].itemType; step_ = 1;
                baseOf_[0] = count(ctx.gw, r_[0]); baseOf_[1] = count(ctx.gw, r_[1]);
                base_ = baseOf_[0] + baseOf_[1];
            }
        }
        if (step_ == 1 && ctx.elapsedMs >= 10000) {
            int moved = (kind_ == 5 && ctx.isHost) ? 0 :
                engine::moveItemBetweenContainers(ctx.gw, chest_, r_[ctx.isHost ? 0 : 1],
                                                  sid_, type_, 1, false);
            char b[128]; _snprintf(b, sizeof(b)-1, "CRIT TAKE host=%d moved=%d", ctx.isHost, moved);
            b[sizeof(b)-1] = 0; coop::logLine(b); step_ = 2;
            if (kind_ == 6 && !ctx.isHost) {
                // A real user can immediately drop a speculative pickup before
                // its authority verdict arrives. It must remain unusable until ACK.
                if (moved == 1) engine::dropItemFromInventory(ctx.gw, r_[1], sid_, type_, 1);
                pendingUseBlocked_ = moved == 0 || count(ctx.gw, r_[1]) == baseOf_[1] + 1;
                char p[128]; _snprintf(p, sizeof(p)-1,
                    "CRIT PENDING host=0 blocked=%d remaining=%d",
                    pendingUseBlocked_, count(ctx.gw, r_[1]));
                p[sizeof(p)-1] = 0; coop::logLine(p);
            }
        }
        if (step_ == 2 && ctx.elapsedMs >= 20000) {
            raceOk_ = total(ctx.gw) == base_ + seedCount_ &&
                      count(ctx.gw, chest_) == seedCount_ - 1;
            int own = ctx.isHost ? 0 : 1;
            if (count(ctx.gw, r_[own]) == baseOf_[own] + 1)
                engine::moveItemBetweenContainers(ctx.gw, r_[own], chest_, sid_, type_, 1, false);
            step_ = 3;
        }
        if (step_ == 3 && ctx.elapsedMs >= 30000) {
            depositOk_ = total(ctx.gw) == base_ + seedCount_ &&
                         count(ctx.gw, chest_) == seedCount_;
            if (ctx.isHost) engine::addItemsToContainerBySid(ctx.gw, chest_, sid_, type_, 1, 0, 0, 0);
            step_ = 4;
        }
        if (step_ == 4 && ctx.elapsedMs >= 40000) {
            restockOk_ = total(ctx.gw) == base_ + seedCount_ + 1 &&
                         count(ctx.gw, chest_) == seedCount_ + 1;
            step_ = 5;
        }
        if (ctx.elapsedMs - lastLog_ >= 500 && sid_[0]) {
            lastLog_ = ctx.elapsedMs;
            char b[180]; _snprintf(b, sizeof(b)-1,
                "CRIT STOCK host=%d t=%lu step=%d chest=%d r0=%d r1=%d race=%d deposit=%d restock=%d",
                ctx.isHost, ctx.elapsedMs, step_, count(ctx.gw, chest_), count(ctx.gw, r_[0]),
                count(ctx.gw, r_[1]), raceOk_, depositOk_, restockOk_);
            b[sizeof(b)-1] = 0; coop::logLine(b);
        }
        if (ctx.elapsedMs >= (ctx.isHost ? 48000UL : 44000UL)) {
            passed_ = step_ == 5 && raceOk_ && depositOk_ && restockOk_ && pendingUseBlocked_;
            return true;
        }
        return false;
    }
    virtual bool passed() const { return passed_; }
private:
    int count(GameWorld* gw, const unsigned int hand[5]) {
        InvItemEntry items[INV_ITEMS_MAX];
        unsigned int n = engine::captureContainerContents(gw, hand, items, INV_ITEMS_MAX, 0, 0, true);
        int total = 0;
        for (unsigned int i = 0; i < n; ++i)
            if (items[i].itemType == type_ && strcmp(items[i].stringID, sid_) == 0)
                total += items[i].quantity;
        return total;
    }
    int total(GameWorld* gw) { return count(gw, chest_) + count(gw, r_[0]) + count(gw, r_[1]); }
    bool passed_, have_; int step_; unsigned long lastLog_;
    bool raceOk_, depositOk_, restockOk_; unsigned int type_, r_[2][5], chest_[5]; int base_, baseOf_[2]; char sid_[48];
    const char* scenario_; int kind_, seedCount_;
    bool pendingUseBlocked_;
};

// Materialize a shared save-native item after the initial spatial baseline,
// as a streamed-in town block does. Neither side performed an inventory drop.
class CriticalGroundScenario : public Scenario {
public:
    CriticalGroundScenario() : have_(false), spawned_(false), passed_(false), type_(0),
        base_(0), last_(0) { memset(hand_, 0, sizeof(hand_)); sid_[0] = 0; }
    virtual const char* name() const { return "critical_ground"; }
    virtual void onStart(const ScenarioContext& ctx) {
        have_ = ovlRankContainer(ctx.gw, 0, hand_) &&
            engine::commonTestItemSid(ctx.gw, sid_, sizeof(sid_), &type_) > 0;
        base_ = engine::countFreeGroundItemsNear(ctx.gw, hand_, sid_, type_, 60.0f);
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (have_ && !spawned_ && ctx.elapsedMs >= 8000) {
            EntityState sq[32];
            unsigned int n = engine::captureSquad(ctx.gw, false, sq, 32);
            for (unsigned int i = 0; i < n; ++i)
                if (sq[i].hIndex == hand_[3] && sq[i].hSerial == hand_[4]) {
                    spawned_ = engine::spawnWorldItemProxy(ctx.gw, sid_, type_, 1,
                        sq[i].x + 2.0f, sq[i].y, sq[i].z) != 0;
                    break;
                }
        }
        if (ctx.elapsedMs - last_ >= 500 && spawned_) {
            last_ = ctx.elapsedMs;
            int ground = engine::countFreeGroundItemsNear(ctx.gw, hand_, sid_, type_, 60.0f);
            char b[128]; _snprintf(b, sizeof(b)-1,
                "CRIT GROUND host=%d t=%lu ground=%d expected=%d", ctx.isHost,
                ctx.elapsedMs, ground, base_ + 1);
            b[sizeof(b)-1] = 0; coop::logLine(b);
            passed_ = ground == base_ + 1;
        }
        return ctx.elapsedMs >= (ctx.isHost ? 26000UL : 22000UL);
    }
    virtual bool passed() const { return have_ && spawned_ && passed_; }
private:
    bool have_, spawned_, passed_; unsigned int type_, hand_[5]; char sid_[48];
    int base_; unsigned long last_;
};

class CriticalBagScenario : public Scenario {
public:
    CriticalBagScenario(bool take = false, bool hold = false) :
        have_(false), passed_(false), take_(take), hold_(hold), held_(0),
        step_(0), auxStep_(0), verdictReleased_(false), auxDropped_(false),
        type_(0), base_(0), auxBase_(0), moved_(0), last_(0) {
        memset(r_,0,sizeof(r_)); sid_[0]=bag_[0]=0;
    }
    virtual const char* name() const {
        return hold_ ? "critical_bag_hold" : take_ ? "critical_bag_take" : "critical_bag";
    }
    virtual void onStart(const ScenarioContext& ctx) {
        engine::commonTestItemSid(ctx.gw,sid_,sizeof(sid_),&type_);
        EntityState squad[32];
        unsigned int ns=engine::captureSquad(ctx.gw,false,squad,32);
        bool source=false,destination=false,dstFound=false;
        for (unsigned int c=0;c<ns;++c) {
            unsigned int hand[5]={squad[c].hType,squad[c].hContainer,
                squad[c].hContainerSerial,squad[c].hIndex,squad[c].hSerial};
            int owner=engine::inventoryOwnerClass(hand);
            if (owner==(ctx.isHost?2:1) && !dstFound) {
                memcpy(r_[1],hand,sizeof(hand));dstFound=true;
                destination=engine::nestedContainerCount(ctx.gw,hand)==0;
            }
            if (owner!=(ctx.isHost?1:2) || source) continue;
            InvItemEntry rows[INV_ITEMS_MAX];
            unsigned int n=engine::captureContainerContents(ctx.gw,hand,rows,INV_ITEMS_MAX,0);
            for (unsigned int i=0;i<n;++i)
                if (engine::isContainerItemType(rows[i].itemType)) {
                    strcpy(bag_,rows[i].stringID);memcpy(r_[0],hand,sizeof(hand));source=true;break;
                }
        }
        have_=source && dstFound;
        if (have_ && !destination) {
            // Fixture preparation only: expose one empty backpack slot on BOTH copies.
            InvItemEntry old[INV_ITEMS_MAX], keep[INV_ITEMS_MAX];
            unsigned int n=engine::captureContainerContents(ctx.gw,r_[1],old,INV_ITEMS_MAX,0);
            unsigned int nk=0;
            for (unsigned int i=0;i<n;++i)
                if (!engine::isContainerItemType(old[i].itemType)) keep[nk++]=old[i];
            engine::applyContainerContents(ctx.gw,r_[1],keep,nk,false);
            destination=engine::nestedContainerCount(ctx.gw,r_[1])==0;
        }
        have_ = have_ && bag_[0] && destination;
        if (have_ && ctx.isHost) {
            // Deterministic source fixture: the snapshot explicitly empties its
            // existing bag before adding the two children being transferred.
            InvItemEntry parents[INV_ITEMS_MAX];
            unsigned int n=engine::captureContainerContents(ctx.gw,r_[0],parents,INV_ITEMS_MAX,0);
            engine::applyContainerContents(ctx.gw,r_[0],parents,n,false);
        }
        base_=0;
        auxBase_ = have_ ? sourceFood(ctx.gw) : 0;
        char b[128];_snprintf(b,sizeof(b)-1,"CRIT BAG anchor host=%d have=%d bag='%s' base=%d",
            ctx.isHost,have_,bag_,base_);b[sizeof(b)-1]=0;coop::logLine(b);
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if(!have_) return ctx.elapsedMs>=5000;
        if(ctx.isHost && step_==0 && ctx.elapsedMs >= (hold_ ? 8000UL : 10000UL)) {
            int added=engine::addItemToNestedContainer(ctx.gw,r_[0],sid_,type_,2);
            step_=added==2?1:-1;
        }
        // A second transfer must not publish the other player's cursor-held omission.
        if (hold_ && !ctx.isHost && auxStep_ == 0 && ctx.elapsedMs >= 8000) {
            int added = engine::addItemsToContainerBySid(ctx.gw, r_[1],
                "209-gamedata.base", 4, 1, 10000, "", "");
            auxStep_ = added == 1 ? 1 : -1;
        }
        if (hold_ && !ctx.isHost && auxStep_ == 1 && ctx.elapsedMs >= 16000) {
            int offered = engine::moveItemBetweenContainers(ctx.gw, r_[1], r_[0],
                "209-gamedata.base", 4, 1, false);
            auxStep_ = offered == 1 ? 2 : -1;
            coop::logLine(offered == 1 ? "CRIT BAG concurrent-offer=1" :
                                         "CRIT BAG concurrent-offer FAILED");
        }
        if (hold_ && ctx.isHost && step_ == 1 && ctx.elapsedMs >= 12000) {
            held_ = engine::holdInventoryBag(ctx.gw, r_[0], bag_);
            step_ = held_ ? 3 : -1;
            coop::logLine(held_ ? "CRIT BAG cursor-held" : "CRIT BAG cursor-remove FAILED");
        } else if (hold_ && ctx.isHost && step_ == 3 && ctx.elapsedMs >= 20000) {
            moved_ = engine::putHeldInventoryBag(ctx.gw, r_[1], held_) ? 1 : 0;
            if (moved_ || engine::putHeldInventoryBag(ctx.gw, r_[0], held_)) held_ = 0;
            step_ = 2;
        } else if (!hold_ && (ctx.isHost != take_) && step_ != 2 && ctx.elapsedMs >= 10000) {
            moved_ = engine::moveItemBetweenContainers(ctx.gw, r_[0], r_[1], bag_, 46, 1, false);
            step_ = 2;
        }
        if (hold_ && ctx.isHost && step_ == 3 && auxStep_ == 0 && ctx.elapsedMs >= 18000) {
            auxStep_ = 1;
            // The later full commit must describe native changes made during the hold,
            // even when periodic inventory streaming is disabled on both players.
            engine::dropItemFromInventory(ctx.gw, r_[0], "209-gamedata.base", 4, 1);
            auxDropped_ = sourceFood(ctx.gw) == auxBase_;
            coop::logLine(auxDropped_ ? "CRIT BAG confirmed-food-drop=1" :
                                       "CRIT BAG confirmed-food-drop FAILED");
        }
        if (hold_ && ctx.isHost && step_ == 2 && ctx.elapsedMs >= 22000) {
            // Exercise native use, not merely the visible count: an ignored verdict
            // leaves this confirmed bag permanently reserved on the sending peer.
            Item* confirmed = engine::holdInventoryBag(ctx.gw, r_[1], bag_);
            verdictReleased_ = confirmed &&
                engine::putHeldInventoryBag(ctx.gw, r_[1], confirmed);
            step_ = 4;
            coop::logLine(verdictReleased_ ? "CRIT BAG verdict-released=1" :
                                            "CRIT BAG verdict-released=0");
        }
        if(ctx.elapsedMs-last_>=500) {
            last_=ctx.elapsedMs;
            int src=engine::nestedContainerCount(ctx.gw,r_[0]);
            int dst=engine::nestedContainerCount(ctx.gw,r_[1]);
            int inside=engine::countInNestedContainer(ctx.gw,r_[1],sid_,type_);
            passed_=src==0 && dst==1 && inside==base_+2 && ((ctx.isHost == take_) || moved_==1) &&
                    (!hold_ || (sourceFood(ctx.gw) == auxBase_ &&
                        (ctx.isHost ? verdictReleased_ && auxDropped_ : auxStep_ == 2)));
            char b[160];_snprintf(b,sizeof(b)-1,
                "CRIT BAG host=%d t=%lu src=%d dst=%d inside=%d expected=%d moved=%d pass=%d",
                ctx.isHost,ctx.elapsedMs,src,dst,inside,base_+2,moved_,passed_);
            b[sizeof(b)-1]=0;coop::logLine(b);
            if (hold_) {
                char food[112]; _snprintf(food,sizeof(food)-1,
                    "CRIT BAG food host=%d actual=%d expected=%d",
                    ctx.isHost,sourceFood(ctx.gw),auxBase_);
                food[sizeof(food)-1]=0;coop::logLine(food);
            }
        }
        return ctx.elapsedMs>=(ctx.isHost?30000UL:26000UL);
    }
    virtual bool passed() const { return have_ && passed_; }
private:
    int sourceFood(GameWorld* gw) const {
        InvItemEntry rows[INV_ITEMS_MAX];
        unsigned int n=engine::captureContainerContents(gw,r_[0],rows,INV_ITEMS_MAX,0);
        int count=0;
        for (unsigned int i=0;i<n;++i)
            if (rows[i].itemType==4 && strcmp(rows[i].stringID,"209-gamedata.base")==0)
                count+=rows[i].quantity;
        return count;
    }
    bool have_,passed_,take_,hold_; Item* held_;
    int step_,auxStep_;bool verdictReleased_,auxDropped_;
    unsigned int type_,r_[2][5];char sid_[48],bag_[48];
    int base_,auxBase_,moved_;unsigned long last_;
};

// A bag containing a provisional loose-item transfer cannot itself escape
// before the authority verdict. This uses the real nested inventory's hand.
class CriticalBagReservationScenario : public Scenario {
public:
    CriticalBagReservationScenario() : have_(false), seeded_(false),
        done_(false), passed_(false), type_(0) {
        memset(r_,0,sizeof(r_));sid_[0]=bag_[0]=0;
    }
    virtual const char* name() const { return "critical_bag_nested_reserved"; }
    virtual void onStart(const ScenarioContext& ctx) {
        engine::commonTestItemSid(ctx.gw,sid_,sizeof(sid_),&type_);
        EntityState squad[32]; bool found[2]={false,false};
        unsigned int ns=engine::captureSquad(ctx.gw,false,squad,32);
        for (unsigned int c=0;c<ns;++c) {
            unsigned int h[5]={squad[c].hType,squad[c].hContainer,
                squad[c].hContainerSerial,squad[c].hIndex,squad[c].hSerial};
            int owner=engine::inventoryOwnerClass(h);
            if (owner!=1 && owner!=2) continue;
            unsigned int slot=owner==(ctx.isHost?1:2)?0:1;
            if (found[slot] || engine::nestedContainerCount(ctx.gw,h)!=1) continue;
            InvItemEntry rows[INV_ITEMS_MAX];
            unsigned int n=engine::captureContainerContents(ctx.gw,h,rows,INV_ITEMS_MAX,0);
            for (unsigned int i=0;i<n;++i)
                if (engine::isContainerItemType(rows[i].itemType) &&
                    (!bag_[0] || strcmp(bag_,rows[i].stringID)==0)) {
                    strcpy(bag_,rows[i].stringID);memcpy(r_[slot],h,sizeof(h));
                    found[slot]=true;break;
                }
        }
        have_=found[0] && found[1] && sid_[0];
        if (have_) {
            unsigned int own=ctx.isHost?0:1;
            InvItemEntry parents[INV_ITEMS_MAX];
            unsigned int n=engine::captureContainerContents(ctx.gw,r_[own],parents,INV_ITEMS_MAX,0);
            engine::applyContainerContents(ctx.gw,r_[own],parents,n,false);
        }
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (!have_) return ctx.elapsedMs>=5000;
        if (!seeded_ && ctx.elapsedMs>=8000) {
            unsigned int own=ctx.isHost?0:1;
            int expected=ctx.isHost?2:3;
            seeded_=engine::addItemToNestedContainer(ctx.gw,r_[own],sid_,type_,expected)==expected;
            if (!seeded_) { have_=false;return true; }
        }
        if (!ctx.isHost && !done_ && ctx.elapsedMs>=12000) {
            done_=true;
            bool fixture=engine::countInNestedContainer(ctx.gw,r_[0],sid_,type_)==2 &&
                         engine::countInNestedContainer(ctx.gw,r_[1],sid_,type_)==3;
            unsigned int bagHand[5];
            int took=fixture && engine::inventoryBagHand(ctx.gw,r_[1],bagHand) ?
                engine::moveItemBetweenContainers(ctx.gw,r_[0],bagHand,sid_,type_,1,false):0;
            Item* escaped=took==1?engine::holdInventoryBag(ctx.gw,r_[1],bag_):0;
            bool blocked=took==1 && !escaped;
            if (escaped) engine::putHeldInventoryBag(ctx.gw,r_[1],escaped);
            passed_=blocked && engine::nestedContainerCount(ctx.gw,r_[1])==1 &&
                engine::countInNestedContainer(ctx.gw,r_[1],sid_,type_)==4;
            char b[128];_snprintf(b,sizeof(b)-1,
                "CRIT BAG NESTED took=%d bag-remove-blocked=%d contents=%d",
                took,blocked,engine::countInNestedContainer(ctx.gw,r_[1],sid_,type_));
            b[sizeof(b)-1]=0;coop::logLine(b);
        }
        if (ctx.isHost && ctx.elapsedMs>=18000)
            passed_=engine::nestedContainerCount(ctx.gw,r_[0])==1 &&
                    engine::nestedContainerCount(ctx.gw,r_[1])==1 &&
                    engine::countInNestedContainer(ctx.gw,r_[0],sid_,type_)==1;
        return ctx.elapsedMs>=20000;
    }
    virtual bool passed() const { return have_ && seeded_ && passed_; }
private:
    bool have_,seeded_,done_,passed_;unsigned int type_,r_[2][5];char sid_[48],bag_[48];
};

class CriticalShopsScenario : public Scenario {
public:
    explicit CriticalShopsScenario(bool waystation) :
        waystation_(waystation), have_(false), running_(false), approachMs_(0),
        last_(0), subjects_(0), shops_(0) {
        memset(local_,0,sizeof(local_)); memset(canonical_,0,sizeof(canonical_));
    }
    virtual const char* name() const {
        return waystation_ ? "critical_shops_waystation" : "critical_shops_squin";
    }
    virtual void onStart(const ScenarioContext& ctx) {
        have_ = engine::probeShopTown(ctx.gw, waystation_, position_);
        if (!have_) coop::logLine("CRIT SHOP town-missing");
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (!have_) return ctx.elapsedMs >= 5000;
        // Native relocation/loading pauses the fixture. Town population needs
        // simulation time, not just rendered frames.
        if (!running_ && ctx.elapsedMs >= 10000)
            running_ = engine::writeGameSpeed(ctx.gw, 1.0f, false);
        const unsigned int required = waystation_ ? 2u : 1u;
        if (!approachMs_ && ctx.elapsedMs >= 25000) {
            engine::ContRead rows[96];
            unsigned int n = engine::enumLootInventoriesNear(ctx.gw, 2000.0f, rows, 96, false);
            subjects_ = 0;
            for (unsigned int i = 0; i < n && subjects_ < required; ++i) {
                if (!rows[i].isTrader) continue;
                float dx=rows[i].x-position_[0], dz=rows[i].z-position_[2];
                if (dx*dx+dz*dz > 2000.0f*2000.0f) continue;
                // Squin's travel shop; guards inherit their platoon's trader flag.
                if (!waystation_ && strcmp(rows[i].sid,"50388-rebirth.mod") != 0) continue;
                if (waystation_ && strcmp(rows[i].sid,"44860-rebirth.mod") != 0 &&
                    strcmp(rows[i].sid,"2244-gamedata.base") != 0) continue;
                unsigned int wire[5]; memcpy(wire,rows[i].hand,sizeof(wire));
                if (!ctx.isHost) {
                    unsigned int proxy[5]; float distance=0;
                    if (!ctx.pickMintedProxy ||
                        !ctx.pickMintedProxy(rows[i].hand,proxy,wire,&distance) ||
                        memcmp(proxy,rows[i].hand,sizeof(proxy)) != 0) continue;
                }
                if (waystation_ && wire[3] != 1) continue;
                bool duplicate=false;
                for (unsigned int k=0;k<subjects_;++k)
                    if (canonical_[k][1]==wire[1] && canonical_[k][2]==wire[2]) duplicate=true;
                if (duplicate) continue;
                memcpy(local_[subjects_],rows[i].hand,sizeof(wire));
                memcpy(canonical_[subjects_],wire,sizeof(wire)); ++subjects_;
            }
            if (subjects_ == required && engine::probeApproachShop(ctx.gw,local_[0])) {
                approachMs_=ctx.elapsedMs;
                engine::writeGameSpeed(ctx.gw,1.0f,true);
            }
        }
        if (approachMs_ && ctx.elapsedMs >= approachMs_+15000 && ctx.elapsedMs-last_>=5000) {
            last_=ctx.elapsedMs; shops_=0;
            for (unsigned int i=0;i<subjects_;++i) {
                unsigned int hash=0,qty=0;
                bool opened=engine::probeTraderWindow(local_[i],&hash,&qty,ctx.elapsedMs>=40000);
                if (opened && qty>0) ++shops_;
                char b[224]; _snprintf(b,sizeof(b)-1,
                    "CRIT SHOP host=%d t=%lu key=%u,%u,%u,%u,%u open=%d qty=%u hash=%08X",
                    ctx.isHost,ctx.elapsedMs,canonical_[i][0],canonical_[i][1],
                    canonical_[i][2],canonical_[i][3],canonical_[i][4],opened,qty,hash);
                b[sizeof(b)-1]=0;coop::logLine(b);
            }
        }
        return ctx.elapsedMs >= 75000;
    }
    virtual bool passed() const {
        return have_ && approachMs_ && shops_ == (waystation_ ? 2u : 1u);
    }
private:
    bool waystation_,have_,running_; unsigned long approachMs_,last_;
    unsigned int subjects_,shops_,local_[2][5],canonical_[2][5];
    float position_[3];
};

// Reconciliation must not leave a native cursor reservation after a section-level move.
class SnapshotCursorScenario : public Scenario {
public:
    SnapshotCursorScenario() : count_(0), tracked_(INV_ITEMS_MAX), moved_(false),
        passed_(false) { memset(hand_, 0, sizeof(hand_)); }
    virtual const char* name() const { return "inv_snapshot_cursor"; }
    virtual void onStart(const ScenarioContext& ctx) {
        EntityState squad[32];
        unsigned int n = engine::captureSquad(ctx.gw, false, squad, 32);
        for (unsigned int i = 0; i < n && tracked_ == INV_ITEMS_MAX; ++i) {
            unsigned int h[5] = { squad[i].hType, squad[i].hContainer,
                squad[i].hContainerSerial, squad[i].hIndex, squad[i].hSerial };
            if (engine::inventoryOwnerClass(h) != 1) continue;
            bool truncated = false;
            count_ = engine::captureContainerContents(ctx.gw, h, before_,
                INV_ITEMS_MAX, 0, &truncated);
            if (truncated) continue;
            for (unsigned int j = 0; j < count_; ++j) {
                if (!before_[j].equipped || before_[j].quantity != 1 ||
                    engine::isContainerItemType(before_[j].itemType)) continue;
                tracked_ = j;
                memcpy(hand_, h, sizeof(hand_));
                break;
            }
        }
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (!moved_ && ctx.elapsedMs >= 8000) {
            moved_ = true;
            if (tracked_ != INV_ITEMS_MAX) {
                InvItemEntry desired[INV_ITEMS_MAX];
                memcpy(desired, before_, count_ * sizeof(desired[0]));
                desired[tracked_].equipped = 0;
                desired[tracked_].section = 0;
                bool changed = engine::applyContainerContents(ctx.gw, hand_, desired, count_);
                InvItemEntry actual[INV_ITEMS_MAX];
                bool truncated = false;
                unsigned int n = engine::captureContainerContents(ctx.gw, hand_, actual,
                    INV_ITEMS_MAX, 0, &truncated);
                int copies = 0;
                const InvItemEntry& expected = before_[tracked_];
                for (unsigned int i = 0; i < n; ++i) {
                    if (actual[i].itemType != expected.itemType ||
                        strcmp(actual[i].stringID, expected.stringID) != 0 ||
                        strcmp(actual[i].manufacturer, expected.manufacturer) != 0 ||
                        strcmp(actual[i].material, expected.material) != 0) continue;
                    if (!actual[i].equipped && actual[i].quality == expected.quality &&
                        actual[i].level == expected.level) copies += actual[i].quantity;
                }
                bool pending = engine::itemTransferPending(hand_);
                passed_ = changed && !truncated && copies == 1 && !pending;
                char b[192];
                _snprintf(b, sizeof(b) - 1,
                    "SCENARIO SNAPCUR host=%d changed=%d copies=%d pending=%d sid='%s'",
                    ctx.isHost ? 1 : 0, changed ? 1 : 0, copies, pending ? 1 : 0,
                    expected.stringID);
                b[sizeof(b) - 1] = 0; coop::logLine(b);
            } else coop::logLine("SCENARIO SNAPCUR prerequisite=missing-worn-item");
        }
        return ctx.elapsedMs >= 16000;
    }
    virtual bool passed() const { return moved_ && passed_; }
private:
    unsigned int hand_[5], count_, tracked_;
    InvItemEntry before_[INV_ITEMS_MAX];
    bool moved_, passed_;
};

// Drives real native shop/cursor entrypoints with hooks enabled. A source-only
// decrease is not proof: require the same physical commodity at the owned actor,
// conserved endpoint units, and native wallet effects. No item seeding or packet echo.
class NativeTransactionWatchScenario : public Scenario {
public:
    explicit NativeTransactionWatchScenario(bool extraction,bool stacked=false,bool race=false) :
        extraction_(extraction),stacked_(stacked),race_(race),have_(false),invoked_(false),passed_(false),
        attempted_(false),baselineReady_(false),walletPrepared_(false),step_(0),lastMs_(0),selectedAt_(0),boughtObservedAt_(0),
        samples_(0),stockBefore_(0),actorBefore_(0),peerBefore_(0),load_(0),world_(0),walletBefore_(-1),
        boughtWallet_(-1),miningOrdered_(false),miningStopped_(false),takeAt_(0),raceReady_(false),bodyObserve_(false),bodyAdmitted_(false) {
        memset(hand_,0,sizeof(hand_)); memset(actor_,0,sizeof(actor_));
        memset(&item_,0,sizeof(item_));
        memset(barrier_,0,sizeof(barrier_));
        wchar_t bodyFlag[8]={0};
        bodyObserve_=!extraction_ &&
            GetEnvironmentVariableW(L"KENSHICOOP_NATIVE_MERCHANT_BODY_OBSERVE",bodyFlag,_countof(bodyFlag))==1 &&
            bodyFlag[0]==L'1';
        if (race_) {
            const DWORD length=GetEnvironmentVariableW(L"KENSHICOOP_NATIVE_TAKE_BARRIER",barrier_,_countof(barrier_));
            if (!length || length>=_countof(barrier_)-32) barrier_[0]=0;
        }
    }
    virtual const char* name() const {
        return extraction_ ? (race_?"native_extraction_race_watch":"native_extraction_watch") :
            (stacked_ ? "native_trade_stack_watch" : "native_trade_watch");
    }
    virtual bool requiresPairedWorld() const { return true; }
    virtual bool readyToStart(const ScenarioContext& ctx) {
        return ctx.gameplayLive && ctx.pairedWorldReady && ctx.worldToken && ctx.loadId;
    }
    virtual void onAdmissionFailed(const ScenarioContext&) {
        passed_=false;
        coop::logLine("NATIVE_TX WATCH FAIL current paired world not admitted");
    }
    virtual void onStart(const ScenarioContext& ctx) {
        if (!ctx.worldToken || !ctx.loadId) {
            coop::logLine("NATIVE_TX WATCH waiting for admitted world/load"); return;
        }
        have_=selectClaimedActors(ctx);
        if (!have_) return;
        if (!extraction_ && ctx.isHost && !walletPrepared_) {
            // The save may have only1000 cats while its first commodity costs
            // more. Fund the real shared purse before the observed baseline;
            // normal HOST money replication supplies JOIN's matching purse.
            const int fixtureWallet=500000;
            int actual=-1;
            have_=engine::writePlayerWallet(ctx.gw,fixtureWallet) &&
                engine::readPlayerWallet(ctx.gw,&actual) && actual==fixtureWallet;
            if (!have_) {
                coop::logLine("NATIVE_TX WATCH WAIT native fixture purse unavailable");
                return;
            }
            walletPrepared_=true;
            coop::logLine("NATIVE_TX FIXTURE HOST native shared purse=500000 before baseline");
        }
        unsigned int candidates[64][5]; unsigned int count=0;
        if (extraction_) {
            engine::ProdRead machines[48];
            unsigned int n=engine::enumMachinesNear(ctx.gw,100.0f,machines,48);
            for (unsigned int i=0;i<n;++i)
                if (machines[i].complete && machines[i].outSid[0])
                    memcpy(candidates[count++],machines[i].hand,sizeof(hand_));
            // Produce through the real admitted owner and native mining goal.
            // An empty mine save is not a stock fixture, and adding test ore
            // would bypass the production/removal path under investigation.
            if (ctx.isHost && !miningOrdered_ && count==1) {
                unsigned int worker[5];int task=0;
                if (engine::pickMineWorker(ctx.gw,worker,&task))
                    miningOrdered_=engine::orderMineWorker(ctx.gw,actor_,task);
                char line[192];_snprintf(line,sizeof(line)-1,
                    "NATIVE_TX PRODUCTION order=%d actor=%u,%u,%u,%u,%u",
                    miningOrdered_?1:0,actor_[0],actor_[1],actor_[2],actor_[3],actor_[4]);
                line[sizeof(line)-1]=0;coop::logLine(line);
            }
        } else {
            count=engine::enumMerchantInventoryHands(ctx.gw,candidates,64);
            if (!count && ctx.isHost) {
                engine::ContRead traders[64];
                unsigned int n=engine::enumLootInventoriesNear(ctx.gw,400.0f,traders,64,false);
                for (unsigned int i=0;i<n;++i) {
                    if (!traders[i].isTrader) continue;
                    unsigned int hash=0,quantity=0;
                    bool opened=engine::probeTraderWindow(traders[i].hand,&hash,&quantity,true);
                    char view[224];_snprintf(view,sizeof(view)-1,
                        "NATIVE_TX SHOP_VIEW trader=%u,%u,%u,%u,%u open=%d qty=%u hash=%u census=%u",
                        traders[i].hand[0],traders[i].hand[1],traders[i].hand[2],
                        traders[i].hand[3],traders[i].hand[4],opened?1:0,quantity,hash,count);
                    view[sizeof(view)-1]=0;coop::logLine(view);
                    if (opened && quantity) break;
                }
            }
        }
        if (!count) coop::logLine("NATIVE_TX WATCH WAIT actors=admitted sourceCandidates=0");
        have_=false;
        static InvItemEntry rows[INV_SNAPSHOT_ITEMS_MAX];
        for (unsigned int c=0;c<count && !have_;++c) {
            bool truncated=false;
            unsigned int n=engine::captureContainerContents(ctx.gw,candidates[c],rows,
                INV_SNAPSHOT_ITEMS_MAX,0,&truncated,true);
            if (!n || truncated) {
                char wait[224]; _snprintf(wait,sizeof(wait)-1,
                    "NATIVE_TX WATCH WAIT source=%u,%u,%u,%u,%u entries=%u truncated=%d",
                    candidates[c][0],candidates[c][1],candidates[c][2],candidates[c][3],candidates[c][4],
                    n,truncated ? 1 : 0);
                wait[sizeof(wait)-1]=0; coop::logLine(wait);
            }
            if (truncated) continue;
            for (unsigned int i=0;i<n;++i) {
                if (rows[i].parentIdx || rows[i].equipped || !rows[i].quantity ||
                    engine::isContainerItemType(rows[i].itemType)) continue;
                if (stacked_ && rows[i].quantity<2) continue;
                item_=rows[i];
                if (!extraction_) item_.quantity=1; // actual native right-click unit
                memcpy(hand_,candidates[c],sizeof(hand_)); have_=true; break;
            }
        }
        if (have_ && extraction_ && ctx.isHost && miningOrdered_ && !miningStopped_) {
            Character* miner=engine::resolveCharByHand(actor_[3],actor_[4],actor_[0],actor_[1],actor_[2]);
            float x=0,y=0,z=0;
            if (miner && engine::readPos(miner,&x,&y,&z)) {
                engine::clearGoals(miner);engine::endAction(miner);
                miningStopped_=engine::orderMoveTo(miner,x,y,z);
            }
            // Keep production out of the subsequent conservation interval.
            have_=miningStopped_;
            coop::logLine(miningStopped_?"NATIVE_TX PRODUCTION stopped after actual output":
                "NATIVE_TX PRODUCTION stop refused; no extraction attempted");
        }
        if (have_ && !extraction_) {
            unsigned int hash=0,quantity=0;
            have_=engine::probePreparePlayerTrade(ctx.gw,hand_,actor_) &&
                engine::probeTraderWindow(hand_,&hash,&quantity,true);
            char view[192];_snprintf(view,sizeof(view)-1,
                "NATIVE_TX SHOP_VIEW selected=1 open=%d qty=%u hash=%u",
                have_?1:0,quantity,hash);
            view[sizeof(view)-1]=0;coop::logLine(view);
        }
        if (have_ && !bodyObserve_) {
            selectedAt_=ctx.elapsedMs;
            coop::logLine("NATIVE_TX WATCH real native subject selected");
        } else if (have_) {
            coop::logLine("NATIVE_BODY PREPARE native subject selected; awaiting initial live binding");
        }
        world_=ctx.worldToken; load_=ctx.loadId;
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (!ctx.gameplayLive || !ctx.pairedWorldReady) {
            passed_=false;
            coop::logLine("NATIVE_TX WATCH FAIL current paired world lost");
            return true;
        }
        const u64 now=GetTickCount64();
        if (race_ && (!barrier_[0] || (takeAt_ && !attempted_ && now>takeAt_+250))) {
            passed_=false;coop::logLine("NATIVE_TX WATCH FAIL missing barrier or missed shared contention deadline");
            return true;
        }
        if (!have_) {
            // Peer-ready precedes the first admitted actor batch/claim. Resolve
            // real ownership and stock before starting, never infer squad ranks.
            // At native 1x the actual mine produces its first unit after about
            // 100 seconds. This wait is preparation, not the conservation leg.
            const unsigned long prepareLimit=extraction_?150000u:30000u;
            if (ctx.elapsedMs>=prepareLimit) {
                coop::logLine("NATIVE_TX WATCH FAIL native actor/stock preparation timed out");
                return true;
            }
            if (lastMs_ && ctx.elapsedMs-lastMs_<500) return false;
            lastMs_=ctx.elapsedMs;
            onStart(ctx);
            return false;
        }
        if (ctx.worldToken!=world_ || ctx.loadId!=load_) {
            passed_=false; coop::logLine("NATIVE_TX WATCH FAIL world/load changed"); return true;
        }
        if (bodyObserve_ && !bodyAdmitted_) {
            // Initial identity admission is fixture preparation, not an observed
            // trade/body interval. Do not ask the stock checkpoint to certify it.
            // Once admitted, never use this gate to hide later binding loss:
            // observeMerchantBody must emit every subsequent opted-in sample.
            if (ctx.elapsedMs>=30000u) {
                passed_=false;
                coop::logLine("NATIVE_BODY PREPARE FAIL initial live merchant binding timed out at 30000ms");
                return true;
            }
            if (lastMs_ && ctx.elapsedMs-lastMs_<500) return false;
            lastMs_=ctx.elapsedMs;
            unsigned int bodyCanonical[5]={0};
            const bool bound=ctx.queryBodyBinding &&
                ctx.queryBodyBinding(ctx.gw,ctx.worldToken,ctx.loadId,hand_,bodyCanonical);
            char admission[384];_snprintf(admission,sizeof(admission)-1,
                "NATIVE_BODY %s world=%I64u load=%u role=%s t=%lu hand=%u,%u,%u,%u,%u "
                "canonical=%u,%u,%u,%u,%u binding=%d deadlineMs=30000",
                bound?"ADMIT":"PREPARE",ctx.worldToken,ctx.loadId,ctx.isHost?"HOST":"JOIN",ctx.elapsedMs,
                hand_[0],hand_[1],hand_[2],hand_[3],hand_[4],
                bodyCanonical[0],bodyCanonical[1],bodyCanonical[2],bodyCanonical[3],bodyCanonical[4],bound?1:0);
            admission[sizeof(admission)-1]=0;coop::logLine(admission);
            if (!bound) return false;
            bodyAdmitted_=true;
            selectedAt_=ctx.elapsedMs;
            coop::logLine("NATIVE_TX WATCH real native subject selected");
        }
        if (samples_ && ctx.elapsedMs-lastMs_<500 &&
            !(race_ && takeAt_ && !attempted_ && now>=takeAt_)) return false;
        lastMs_=ctx.elapsedMs; ++samples_;
        const unsigned long observedMs=ctx.elapsedMs-selectedAt_;
        bool complete=true;
        u32 actorOwner=MAX_PLAYERS,peerOwner=MAX_PLAYERS;
        unsigned int canonical[5]={0},peerCanonical[5]={0},sourceCanonical[5]={0};
        const bool sourceKnown=ctx.queryInventoryRoot && ctx.queryInventoryRoot(hand_,sourceCanonical);
        const bool actorKnown=ctx.queryClaimedActor && ctx.queryClaimedActor(actor_,&actorOwner,canonical);
        const bool peerKnown=ctx.queryClaimedActor && ctx.queryClaimedActor(peerActor_,&peerOwner,peerCanonical);
        complete=sourceKnown && actorKnown && peerKnown &&
            actorOwner==ctx.localId && peerOwner!=ctx.localId && peerOwner<MAX_PLAYERS;
        u32 hash=0,actorHash=0,peerHash=0;
        unsigned int stock=units(ctx.gw,hand_,complete,hash),actor=units(ctx.gw,actor_,complete,actorHash);
        unsigned int peerUnits=units(ctx.gw,peerActor_,complete,peerHash);
        int wallet=-1; complete=engine::readPlayerWallet(ctx.gw,&wallet) && complete;
        engine::ProdRead machine; float output=-1.0f;
        if (extraction_ && engine::readMachineByHand(hand_,&machine)) output=machine.outAmount;
        if (race_ && !takeAt_) {
            if (observedMs>=30000 || (complete && stock!=item_.quantity)) {
                passed_=false;coop::logLine("NATIVE_TX WATCH FAIL full native baseline barrier timed out or stock changed");
                return true;
            }
            if (!complete) return false;
            if (!coordinateRace(ctx)) {
                passed_=false;coop::logLine("NATIVE_TX WATCH FAIL native baseline barrier IO failed");
                return true;
            }
            if (!takeAt_) return false;
        }
        const u64 sampleMs=GetTickCount64();
        char line[1280]; _snprintf(line,sizeof(line)-1,
            "NATIVE_TX WATCH world=%I64u load=%u role=%s extraction=%d race=%d takeAt=%I64u t=%lu sampleMs=%I64u preparedAt=%lu step=%u attempted=%d invoked=%d "
            "hand=%u,%u,%u,%u,%u sourceCanonical=%u,%u,%u,%u,%u actor=%u,%u,%u,%u,%u sid=%s qty=%u "
            "peerActor=%u,%u,%u,%u,%u peerUnits=%u peerHash=%u "
            "actorOwner=%u actorCanonical=%u,%u,%u,%u,%u peerOwner=%u peerCanonical=%u,%u,%u,%u,%u "
            "revision=%u hash=%u actorHash=%u stock=%u actorUnits=%u wallet=%d output=%.3f complete=%d",
            ctx.worldToken,ctx.loadId,ctx.isHost ? "HOST" : "JOIN",extraction_ ? 1 : 0,race_?1:0,takeAt_,
            ctx.elapsedMs,sampleMs,selectedAt_,step_,attempted_?1:0,invoked_ ? 1 : 0,
            hand_[0],hand_[1],hand_[2],hand_[3],hand_[4],
            sourceCanonical[0],sourceCanonical[1],sourceCanonical[2],sourceCanonical[3],sourceCanonical[4],
            actor_[0],actor_[1],actor_[2],actor_[3],actor_[4],item_.stringID,(unsigned)item_.quantity,
            peerActor_[0],peerActor_[1],peerActor_[2],peerActor_[3],peerActor_[4],peerUnits,peerHash,
            actorOwner,canonical[0],canonical[1],canonical[2],canonical[3],canonical[4],
            peerOwner,peerCanonical[0],peerCanonical[1],peerCanonical[2],peerCanonical[3],peerCanonical[4],
            engine::inventoryRevision(hand_),hash,actorHash,stock,actor,wallet,
            output,complete ? 1 : 0);
        line[sizeof(line)-1]=0; coop::logLine(line);
        if (bodyObserve_ && samples_<=192) observeMerchantBody(ctx,sampleMs);
        if (!complete) { passed_=false;return observedMs>=90000; }
        if (extraction_) {
            // One actual native stack: sequential stale retry or two real
            // contenders at the same boot-clock deadline. Never seed ore.
            if (!baselineReady_) {
                if (stock!=item_.quantity) {
                    coop::logLine("NATIVE_TX WATCH FAIL extraction fixture is not one complete physical stack");
                    return true;
                }
                stockBefore_=stock;actorBefore_=actor;peerBefore_=peerUnits;
                walletBefore_=wallet;baselineReady_=true;
            }
            const bool due=race_ ? now>=takeAt_ : observedMs>=(ctx.isHost?10000u:30000u);
            if (!attempted_ && due) {
                attempted_=true;
                const u64 actionMs=GetTickCount64();
                invoked_=engine::exerciseNativeTransaction(ctx.gw,hand_,actor_,item_,false);
                char action[192];_snprintf(action,sizeof(action)-1,
                    "NATIVE_TX ACTION host=%d attempted=1 returned=%d stock=%u actor=%u peer=%u sampleMs=%I64u",
                    ctx.isHost?1:0,invoked_?1:0,stock,actor,peerUnits,actionMs);
                action[sizeof(action)-1]=0;coop::logLine(action);
                if (ctx.isHost && !invoked_ && !race_) {
                    coop::logLine("NATIVE_TX WATCH FAIL native HOST extraction refused");
                    return true;
                }
                step_=1;
            } else if (attempted_) {
                const bool selfWon=actor==actorBefore_+item_.quantity && peerUnits==peerBefore_;
                const bool peerWon=peerUnits==peerBefore_+item_.quantity && actor==actorBefore_;
                const bool conserved=stock+item_.quantity==stockBefore_ && wallet==walletBefore_ &&
                    (race_ ? (selfWon || peerWon) : (ctx.isHost?selfWon:peerWon));
                if (step_==3 && !conserved) {
                    passed_=false;coop::logLine("NATIVE_TX WATCH FAIL extraction conservation regressed");
                    return true;
                }
                if (conserved) { passed_=true;step_=3; }
            }
            return observedMs>=90000;
        }
        if (!attempted_ && observedMs>=(ctx.isHost ? 10000u : 30000u)) {
            stockBefore_=stock; actorBefore_=actor; walletBefore_=wallet;attempted_=true;
            invoked_=engine::exerciseNativeTransaction(ctx.gw,hand_,actor_,item_,true);
            if (!invoked_) {
                coop::logLine("NATIVE_TX WATCH FAIL real native entrypoint refused/unavailable");
                return true;
            }
            step_=1;
        } else if (step_==1 && stock+item_.quantity==stockBefore_ &&
                   actor==actorBefore_+item_.quantity &&
                   wallet<walletBefore_) {
            // Keep the real purchase long enough to cross the normal snapshot
            // settle window. The paired oracle still requires actual peer
            // stock, receiver contents and payment before accepting the sale.
            if (!boughtObservedAt_) boughtObservedAt_=observedMs;
            if (observedMs-boughtObservedAt_<5000) return false;
            // Sell the actual purchased commodity through the same native body.
            // A pending checkpoint or unavailable physical stack is not success.
            if (!engine::inventoryCheckpointReady(engine::transactionInventory(actor_))) return false;
            boughtWallet_=wallet;
            if (!engine::exerciseNativeTransaction(ctx.gw,actor_,hand_,item_,true)) {
                coop::logLine("NATIVE_TX WATCH FAIL native sale refused/unavailable"); return true;
            }
            step_=2;
        } else if (step_==2 && stock==stockBefore_ && actor==actorBefore_ &&
                   wallet>boughtWallet_) { passed_=true; step_=3; }
        return observedMs>=90000;
    }
    virtual bool passed() const { return passed_; }
private:
    static const unsigned int MAX_SQUAD=32;
    void observeMerchantBody(const ScenarioContext& ctx,u64 sampleMs) {
        static engine::PersonalEquipmentRead body;
        unsigned int canonical[5]={0};
        const bool bound=ctx.queryBodyBinding &&
            ctx.queryBodyBinding(ctx.gw,ctx.worldToken,ctx.loadId,hand_,canonical);
        engine::observePersonalEquipment(ctx.gw,hand_,&body);
        char line[1024];
        _snprintf(line,sizeof(line)-1,
            "NATIVE_BODY SAMPLE world=%I64u load=%u role=%s sampleMs=%I64u "
            "hand=%u,%u,%u,%u,%u canonical=%u,%u,%u,%u,%u binding=%d bindingWorld=%I64u bindingLoad=%u "
            "readable=%d complete=%d truncated=%d count=%u scope=wornHeld",
            ctx.worldToken,ctx.loadId,ctx.isHost?"HOST":"JOIN",sampleMs,
            body.hand[0],body.hand[1],body.hand[2],body.hand[3],body.hand[4],
            canonical[0],canonical[1],canonical[2],canonical[3],canonical[4],
            bound?1:0,bound?ctx.worldToken:0,bound?ctx.loadId:0,
            body.readable?1:0,body.complete?1:0,body.truncated?1:0,body.count);
        line[sizeof(line)-1]=0;coop::logLine(line);
        for (unsigned int i=0;i<body.count && i<engine::PERSONAL_EQUIPMENT_MAX;++i) {
            const InvItemEntry& item=body.items[i];
            const unsigned int* native=body.itemHands[i];
            _snprintf(line,sizeof(line)-1,
                "NATIVE_BODY ITEM world=%I64u load=%u role=%s sampleMs=%I64u index=%u "
                "native=%u,%u,%u,%u,%u slot=%u section=%u sid='%s' type=%u qty=%u condition=%u grade=%u material='%s' manufacturer='%s' locked=%u",
                ctx.worldToken,ctx.loadId,ctx.isHost?"HOST":"JOIN",sampleMs,i,
                native[0],native[1],native[2],native[3],native[4],
                (unsigned)item.slot,(unsigned)item.section,item.stringID,item.itemType,
                (unsigned)item.quantity,(unsigned)item.quality,(unsigned)item.level,item.material,item.manufacturer,(unsigned)item.locked);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
    }
    bool selectClaimedActors(const ScenarioContext& ctx) {
        if (!ctx.queryClaimedActor) return false;
        EntityState squad[MAX_SQUAD];
        const unsigned n=engine::captureSquad(ctx.gw,false,squad,MAX_SQUAD);
        if (!n || n>=MAX_SQUAD) return false;
        const u32 owners[2]={ctx.localId,ctx.isHost?1u:0u};
        unsigned int canonical[2][5]={{0},{0}};
        bool found[2]={false,false};
        for (unsigned i=0;i<n;++i) {
            const EntityState& s=squad[i];
            unsigned int local[5]={s.hType,s.hContainer,s.hContainerSerial,s.hIndex,s.hSerial};
            unsigned int key[5];u32 owner=MAX_PLAYERS;
            if (!ctx.queryClaimedActor(local,&owner,key)) {
                char wait[192]; _snprintf(wait,sizeof(wait)-1,
                    "NATIVE_TX WATCH WAIT actorClaim=unresolved hand=%u,%u,%u,%u,%u",
                    local[0],local[1],local[2],local[3],local[4]);
                wait[sizeof(wait)-1]=0; coop::logLine(wait);
                continue;
            }
            for (unsigned side=0;side<2;++side) {
                if (owner!=owners[side] || (found[side] &&
                    !std::lexicographical_compare(key,key+5,canonical[side],canonical[side]+5))) continue;
                memcpy(side?peerActor_:actor_,local,sizeof(local));
                memcpy(canonical[side],key,sizeof(key));found[side]=true;
            }
        }
        if (!found[0] || !found[1]) {
            char wait[160]; _snprintf(wait,sizeof(wait)-1,
                "NATIVE_TX WATCH WAIT roster=%u ownAdmitted=%d peerAdmitted=%d",
                n,found[0] ? 1 : 0,found[1] ? 1 : 0);
            wait[sizeof(wait)-1]=0; coop::logLine(wait);
        }
        return found[0] && found[1];
    }
    bool coordinateRace(const ScenarioContext& ctx) {
        wchar_t own[1100]={0},peer[1100]={0},deadline[1100]={0};
        _snwprintf(own,_countof(own)-1,L"%s.%s.ready",barrier_,ctx.isHost?L"host":L"join");
        _snwprintf(peer,_countof(peer)-1,L"%s.%s.ready",barrier_,ctx.isHost?L"join":L"host");
        _snwprintf(deadline,_countof(deadline)-1,L"%s.deadline",barrier_);
        // Scheduling only: markers are emitted after real complete stock/actor
        // baselines. The paired oracle independently verifies both native calls.
        if (!raceReady_) {
            HANDLE ready=CreateFileW(own,GENERIC_WRITE,0,0,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,0);
            if (ready==INVALID_HANDLE_VALUE) return false;
            if (!CloseHandle(ready)) return false;
            raceReady_=true;
            coop::logLine(ctx.isHost?"NATIVE_TX RACE_READY role=HOST":"NATIVE_TX RACE_READY role=JOIN");
        }
        if (GetFileAttributesW(peer)==INVALID_FILE_ATTRIBUTES) {
            return GetLastError()==ERROR_FILE_NOT_FOUND;
        }
        if (ctx.isHost) {
            HANDLE file=CreateFileW(deadline,GENERIC_WRITE,0,0,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,0);
            if (file!=INVALID_HANDLE_VALUE) {
                char text[32]={0}; DWORD written=0;
                const int length=_snprintf(text,sizeof(text)-1,"%I64u",GetTickCount64()+5000);
                const bool ok=length>0 && WriteFile(file,text,length,&written,0) && written==(DWORD)length;
                const bool closed=CloseHandle(file)!=0;
                if (!ok || !closed) return false;
            } else if (GetLastError()!=ERROR_FILE_EXISTS) return false;
        }
        HANDLE file=CreateFileW(deadline,GENERIC_READ,FILE_SHARE_READ,0,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,0);
        if (file==INVALID_HANDLE_VALUE) {
            const DWORD error=GetLastError();
            return error==ERROR_FILE_NOT_FOUND || error==ERROR_SHARING_VIOLATION;
        }
        char text[32]={0}; DWORD read=0;
        const bool ok=ReadFile(file,text,sizeof(text)-1,&read,0)!=0;
        const bool closed=CloseHandle(file)!=0;
        if (!ok || !closed || !read) return false;
        char* end=0; const u64 value=_strtoui64(text,&end,10);
        if (!value || !end || *end || value>0x7fffffffffffffffULL) return false;
        takeAt_=value;
        return true;
    }
    unsigned int units(GameWorld* gw,const unsigned int hand[5],bool& complete,u32& hash) {
        static InvItemEntry rows[INV_SNAPSHOT_ITEMS_MAX]; bool truncated=false;
        unsigned int n=engine::captureContainerContents(gw,hand,rows,INV_SNAPSHOT_ITEMS_MAX,&hash,&truncated,true);
        if (truncated || !engine::transactionInventory(hand)) complete=false;
        unsigned int result=0;
        for (unsigned int i=0;i<n;++i)
            if (rows[i].itemType==item_.itemType && rows[i].quality==item_.quality &&
                rows[i].level==item_.level && !strcmp(rows[i].stringID,item_.stringID) &&
                !strcmp(rows[i].manufacturer,item_.manufacturer) &&
                !strcmp(rows[i].material,item_.material)) result+=rows[i].quantity;
        return result;
    }
    bool extraction_,stacked_,race_,have_,invoked_,passed_,attempted_,baselineReady_,walletPrepared_;
    unsigned int step_; unsigned long lastMs_,selectedAt_,boughtObservedAt_;
    unsigned int hand_[5],actor_[5],peerActor_[5],samples_,stockBefore_,actorBefore_,peerBefore_,load_;
    u64 world_;
    int walletBefore_,boughtWallet_; InvItemEntry item_;
    bool miningOrdered_,miningStopped_;
    u64 takeAt_;
    bool raceReady_,bodyObserve_,bodyAdmitted_;
    wchar_t barrier_[1024];
};

Scenario* makeInventoryScenario(const std::string& name) {
    if (name == "native_trade_watch") return new NativeTransactionWatchScenario(false);
    if (name == "native_trade_stack_watch") return new NativeTransactionWatchScenario(false,true);
    if (name == "native_extraction_watch") return new NativeTransactionWatchScenario(true);
    if (name == "native_extraction_race_watch") return new NativeTransactionWatchScenario(true,false,true);
    if (name == "inv_snapshot_cursor") return new SnapshotCursorScenario();
    if (name == "critical_stock") return new CriticalStockScenario();
    if (name == "critical_ground") return new CriticalGroundScenario();
    if (name == "critical_bag") return new CriticalBagScenario();
    if (name == "critical_bag_take") return new CriticalBagScenario(true);
    if (name == "critical_bag_hold") return new CriticalBagScenario(false, true);
    if (name == "critical_bag_nested_reserved") return new CriticalBagReservationScenario();
    if (name == "critical_npc") return new CriticalStockScenario("critical_npc", 1);
    if (name == "critical_vendor") return new CriticalStockScenario("critical_vendor", 2);
    if (name == "critical_workstation") return new CriticalStockScenario("critical_workstation", 3);
    if (name == "critical_ore") return new CriticalStockScenario("critical_ore", 4);
    if (name == "critical_ore_split") return new CriticalStockScenario("critical_ore_split", 5);
    if (name == "critical_ore_pending") return new CriticalStockScenario("critical_ore_pending", 6);
    if (name == "critical_shops_squin") return new CriticalShopsScenario(false);
    if (name == "critical_shops_waystation") return new CriticalShopsScenario(true);
    // Same scenario twice: the plain run proves the round trip converges, and the
    // _refuse run drives it with the first re-home refused (KENSHICOOP_WD_REFUSE_REHOME),
    // which is the only deterministic way to exercise the retry + verify-then-destroy
    // recovery - the path whose absence turned a refusal into a permanent duplicate.
    // _refuse_all refuses EVERY attempt, so the only way out is the verify-then-destroy
    // branch: the item reaches the bag over the snapshot channel and the author then
    // retires its ground copy against a bag it can actually read.
    if (name == "inv_regear")            return new InventoryRegearScenario("inv_regear");
    if (name == "inv_regear_refuse")     return new InventoryRegearScenario("inv_regear_refuse");
    if (name == "inv_regear_refuse_all") return new InventoryRegearScenario("inv_regear_refuse_all");
    // _forget discards the author's ground track the instant it is made, so the peer's pickup
    // arrives NAMED but unmatchable. That is the state the player's session was in when a
    // picked-up item stayed on the other side's ground, and the only exit is the site-anchored
    // recovery (re-home a same-sid free ground item at the pickup location).
    if (name == "inv_regear_forget")      return new InventoryRegearScenario("inv_regear_forget");
    if (name == "inv_nested_bag") return new InvNestedBagScenario();
    // The burst the one-item gates above cannot express: a whole kit dumped at once and hoovered
    // up by a single character, which is how the player drives it and where the tick-denominated
    // track retirement and the top-level-only drop mirror both showed.
    if (name == "inv_dump_all")   return new InvDumpAllScenario("inv_dump_all");
    // Same burst with the author's ground tracks discarded the instant they are made
    // (KENSHICOOP_WD_FORGET_TRACK). That is the state the tick-denominated retirement put a real
    // session into, and it is the only deterministic way to gate what happens next: the author
    // must PARK the peer's identified pickup and keep trying, rather than answer it once and
    // leave its own copy on the ground for the rest of the session.
    if (name == "inv_dump_all_forget") return new InvDumpAllScenario("inv_dump_all_forget");
    // ...and the same burst where the author's first pickup-time read of the object reports it
    // gone and later reads succeed (KENSHICOOP_WD_TRANSIENT_DEAD). A verdict drawn from that one
    // read is the duplicate; a retry converges.
    if (name == "inv_dump_all_transient") return new InvDumpAllScenario("inv_dump_all_transient");
    if (name == "inv_order")    return new InventorySyncScenario();
    if (name == "inv_overflow") return new InventoryOverflowScenario();
    if (name == "inv_dropfull") return new InventoryDropFullScenario();
    if (name == "inv_bidir")    return new InventoryBidirScenario();
    if (name == "trade_probe")  return new TradeScenario(/*peer=*/false);
    if (name == "trade_peer")   return new TradeScenario(/*peer=*/true);
    if (name == "xfer_block")   return new XferBlockScenario();
    if (name == "inv_equip")    return new InventoryEquipScenario(/*reequip=*/false);
    if (name == "inv_reequip")  return new InventoryEquipScenario(/*reequip=*/true);
    if (name == "inv_wpnseq")   return new WeaponSeqScenario();
    if (name == "inv_addequip") return new InventoryAddEquipScenario();
    if (name == "wpn_relocate") return new WeaponRelocateScenario();
    return 0;
}

} // namespace coop

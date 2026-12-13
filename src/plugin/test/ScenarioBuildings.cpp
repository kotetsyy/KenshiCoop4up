// ScenarioBuildings.cpp - door/building/production scenarios (monolith split
// from Scenario.cpp, 2026-07-12): door_probe/door_sync, deed_probe/deed_sync,
// build_probe/build_sync, bdoor_probe/bdoor_sync, prod_probe/prod_sync,
// research_probe/research_sync, store_probe/store_sync. Classes are TU-private (anonymous
// namespace); only makeBuildingScenario (ScenarioSupport.h) is exported.
// Must NOT: change any SCENARIO log string (oracle API, resources/CODE_MAP.md).

#include "ScenarioSupport.h"
#include "../game/EngineLockScenario.h"
#include "../game/EngineProcedural.h"
#include <core/Functions.h>
#include <kenshi/PlayerInterface.h>
#include <vector>
#include <float.h>
#include <kenshi/Building/DoorStuff.h>
#include <kenshi/GameData.h>

namespace coop {
namespace {

// Opt-in native regression for reported SID 16851, outsideFurniture=false
// without a room/town parent. Disposable game clones only; the normal owned-mint
// teardown retires the test creation.
class PoseFixtureOutdoorOwnerScenario : public TimedScenario {
public:
    PoseFixtureOutdoorOwnerScenario() :
        TimedScenario("pose_fixture_outdoor_owner", 0), stage_(0), createdAt_(0),
        world_(0), load_(0), object_(0), createRc_(0), reuseRc_(0) {
        memset(&want_, 0, sizeof(want_));
        memset(local_, 0, sizeof(local_));
    }
    virtual bool requiresPairedWorld() const { return true; }
    virtual void onStart(const ScenarioContext& ctx) {
        world_ = ctx.worldToken; load_ = ctx.loadId;
        if (!ctx.pairedWorldReady) stage_ = -1; // full admission, not a timeout bypass
        coop::logLine("SCENARIO POSE_OUTDOOR start sid='16851-gamedata.base' owner='200-gamedata.base' outside=0 disposable=1");
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (stage_ < 0 || !ctx.gameplayLive || !ctx.pairedSessionReady ||
            ctx.worldToken != world_ || ctx.loadId != load_)
            return finish(ctx, false, "current_paired_session_or_world_lost");
        if (ctx.elapsedMs < 1000) return false;
        if (stage_ == 0) {
            if (!prepare(ctx)) return finish(ctx, false, "runtime_recipe_or_positive_absence_missing");
            createRc_ = engine::materializePoseFixture(ctx.gw, want_, 0, local_);
            engine::PoseFixtureRead got;
            if (createRc_ != 1 || !readCreated(ctx, &got))
                return finish(ctx, false, "fresh_outdoor_owner_or_descriptor_rejected");
            object_ = engine::resolveObjectByHand(local_);
            createdAt_ = ctx.elapsedMs; stage_ = 1;
            return false; // observe the actual creation after another native tick
        }
        if (ctx.elapsedMs - createdAt_ < 500) return false;
        unsigned int reused[5] = { 0 }, found[5] = { 0 };
        reuseRc_ = engine::materializePoseFixture(ctx.gw, want_, 0, reused);
        engine::PoseFixtureRead got;
        if (reuseRc_ != 1 || memcmp(reused, local_, sizeof(local_)) ||
            engine::resolveObjectByHand(local_) != object_ || !readCreated(ctx, &got) ||
            engine::findPoseFixtureByDescriptor(ctx.gw, want_, found) != 1 ||
            memcmp(found, local_, sizeof(local_)) || !uniqueCreation(ctx))
            return finish(ctx, false, "same_full_hand_native_reuse_or_uniqueness_failed");
        for (unsigned int i = 0; i < protected_.size(); ++i) {
            engine::PoseFixtureRead current;
            const Snapshot& before = protected_[i];
            if (!readLive(ctx.gw, before.descriptor.fixture.hand, &current) ||
                engine::resolveObjectByHand(before.descriptor.fixture.hand) != before.object ||
                memcmp(&current, &before.descriptor, sizeof(current)))
                return finish(ctx, false, "unrelated_native_fixture_changed");
        }
        return finish(ctx, true, "native_owner_descriptor_unique_full_hand_reuse_untouched");
    }
private:
    struct Snapshot {
        engine::PoseFixtureRead descriptor;
        RootObject* object;
    };
    static bool readLive(GameWorld* gw, const unsigned int h[5], engine::PoseFixtureRead* out) {
        if (!engine::readPoseFixtureByHand(h, out)) return false;
        __try {
            RootObject* root = engine::resolveObjectByHand(h);
            unsigned int actual[5];
            return root && engine::readObjectHand(root, actual) &&
                !memcmp(actual, h, sizeof(actual)) && !gw->getIsInKillList(root);
        } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    static bool childless(const unsigned int h[5]) {
        __try {
            RootObject* root = engine::resolveObjectByHand(h);
            if (!root || h[0] != (unsigned int)BUILDING) return false;
            Building* b = static_cast<Building*>(root);
            return !b->imADoor && b->doors.size() == 0 && !b->myInterior;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    bool prepare(const ScenarioContext& ctx) {
        engine::FactionRead factions[256];
        unsigned int count = engine::listPlayerRelations(ctx.gw, factions, 256);
        bool ownerExists = false;
        for (unsigned int i = 0; i < count; ++i)
            if (!strcmp(factions[i].sid, "200-gamedata.base")) ownerExists = true;
        if (!ownerExists) return false; // never silently substitute nofac/player
        engine::ContRead fixtures[128];
        count = engine::enumFixturesNear(ctx.gw, 400.0f, fixtures, 128);
        bool haveRecipe = false;
        for (unsigned int i = 0; i < count; ++i) {
            Snapshot snapshot;
            if (!readLive(ctx.gw, fixtures[i].hand, &snapshot.descriptor)) continue;
            snapshot.object = engine::resolveObjectByHand(fixtures[i].hand);
            protected_.push_back(snapshot);
            if (!haveRecipe && !strcmp(snapshot.descriptor.fixture.sid, "16851-gamedata.base") &&
                childless(fixtures[i].hand)) {
                want_ = snapshot.descriptor; haveRecipe = true;
            }
        }
        if (!haveRecipe) return false;
        want_.sourceOwner = ctx.localId;
        want_.ownerPresent = true;
        strcpy(want_.ownerSid, "200-gamedata.base");
        want_.outsideFurniture = false; want_.floor = 0;
        memset(want_.town, 0, sizeof(want_.town));
        memset(want_.inside, 0, sizeof(want_.inside));
        memset(want_.townSid, 0, sizeof(want_.townSid));
        memset(want_.insideSid, 0, sizeof(want_.insideSid));
        want_.townX = want_.townY = want_.townZ = 0;
        want_.insideX = want_.insideY = want_.insideZ = 0;
        const float x = want_.fixture.x, z = want_.fixture.z;
        static const float offsets[8][2] = {
            {40,0}, {-40,0}, {0,40}, {0,-40},
            {40,40}, {-40,40}, {40,-40}, {-40,-40}
        };
        for (unsigned int i = 0; i < 8; ++i) {
            want_.fixture.x = x + offsets[i][0]; want_.fixture.z = z + offsets[i][1];
            if (!engine::terrainHeightAt(want_.fixture.x, want_.fixture.z, &want_.fixture.y))
                continue;
            unsigned int hands[256][5], found[5]; bool complete = false;
            unsigned int n = engine::listLoadedObjectHands(ctx.gw, (unsigned int)BUILDING,
                want_.fixture.x, want_.fixture.y, want_.fixture.z, 8.0f, hands, 256, &complete);
            if (complete && n == 0 && engine::findPoseFixtureByDescriptor(ctx.gw, want_, found) == 0) {
                char line[320];
                _snprintf(line, sizeof(line) - 1,
                    "SCENARIO POSE_OUTDOOR recipe sid='%s' source=%u.%u.%u.%u.%u owner='%s' pos=%.3f,%.3f,%.3f absence=1 protected=%u",
                    want_.fixture.sid, want_.fixture.hand[0], want_.fixture.hand[1],
                    want_.fixture.hand[2], want_.fixture.hand[3], want_.fixture.hand[4],
                    want_.ownerSid, want_.fixture.x, want_.fixture.y, want_.fixture.z,
                    (unsigned int)protected_.size());
                line[sizeof(line) - 1] = 0; coop::logLine(line);
                return true;
            }
        }
        return false;
    }
    bool readCreated(const ScenarioContext& ctx, engine::PoseFixtureRead* got) {
        return readLive(ctx.gw, local_, got) && childless(local_) &&
            memcmp(local_, want_.fixture.hand, sizeof(local_)) != 0 &&
            got->ownerPresent && !strcmp(got->ownerSid, "200-gamedata.base") &&
            got->fixture.classType == (int)BCTYPE_USABLE && got->fixture.complete &&
            !got->fixture.hasInv && !got->outsideFurniture && got->floor == 0 &&
            !(got->inside[3] || got->inside[4] || got->town[3] || got->town[4]) &&
            !strcmp(got->fixture.sid, want_.fixture.sid) &&
            fabs(got->fixture.x - want_.fixture.x) <= 0.05f &&
            fabs(got->fixture.y - want_.fixture.y) <= 0.05f &&
            fabs(got->fixture.z - want_.fixture.z) <= 0.05f &&
            engine::poseFixtureMatches(local_, want_);
    }
    bool uniqueCreation(const ScenarioContext& ctx) {
        unsigned int hands[256][5]; bool complete = false;
        unsigned int n = engine::listLoadedObjectHands(ctx.gw, (unsigned int)BUILDING,
            want_.fixture.x, want_.fixture.y, want_.fixture.z, 8.0f, hands, 256, &complete);
        return complete && n == 1 && !memcmp(hands[0], local_, sizeof(local_));
    }
    bool finish(const ScenarioContext& ctx, bool pass, const char* reason) {
        passed_ = pass;
        engine::PoseFixtureRead got; memset(&got, 0, sizeof(got));
        const bool read = ctx.gameplayLive && ctx.worldToken == world_ && ctx.loadId == load_ &&
            engine::readPoseFixtureByHand(local_, &got);
        char line[640];
        _snprintf(line, sizeof(line) - 1,
            "SCENARIO POSE_OUTDOOR result role=%s pass=%d create=%d reuse=%d local=%u.%u.%u.%u.%u nativeRead=%d owner='%s' sid='%s' outside=%d floor=%d protected=%u reason=%s",
            ctx.isHost ? "HOST" : "JOIN", pass ? 1 : 0, createRc_, reuseRc_,
            local_[0], local_[1], local_[2], local_[3], local_[4], read ? 1 : 0,
            got.ownerSid, got.fixture.sid, got.outsideFurniture ? 1 : 0, got.floor,
            (unsigned int)protected_.size(), reason);
        line[sizeof(line) - 1] = 0; coop::logLine(line);
        return true;
    }
    int stage_;
    unsigned long createdAt_;
    u64 world_;
    u32 load_;
    RootObject* object_;
    int createRc_, reuseRc_;
    engine::PoseFixtureRead want_;
    unsigned int local_[5];
    std::vector<Snapshot> protected_;
};


// door_probe (protocol 26 phase 0, probe tier; doorSync forced OFF) /
// door_sync (probe=false, full tier; sync ON). Door/gate open+lock state on
// BAKED buildings is per-client - one player walks through a gate the other
// sees closed; door state feeds pathfinding, AI access, base defense. The
// probe's DESIGN questions:
//   * are baked-door hands cross-client stable (census intersection - the
//     furniture/bed precedent says yes; the wire identity rides on it)?
//   * a sentinel toggle through the engine's own openDoor/closeDoor - does
//     the write stick locally, and does anything cross (expected: no)?
//   * do organic changes appear in the series (NPCs using doors)?
// Script: 1 Hz DOOR census (hand + state per door in the production channel's
// 400m query radius) on both sides; host t=12s toggles the FIRST door in
// serial order, join t=24s toggles the SECOND (distinct doors - two
// independent crossing legs for Test-DoorSync to pair). The probe gates only
// that the script ran; the sync variant also requires the local write ok.
class DoorProbeScenario : public TimedScenario {
public:
    explicit DoorProbeScenario(bool probe)
        : TimedScenario(probe ? "door_probe" : "door_sync", /*evidenceMs=*/1000),
          probe_(probe), wrote_(false), writeOk_(false), censusLogged_(0),
          reversalPhase_(0), reversalStartMs_(0), reversalPassed_(false) {
        memset(sentinelHand_, 0, sizeof(sentinelHand_));
        memset(reversalHand_, 0, sizeof(reversalHand_));
    }

    virtual void onStart(const ScenarioContext& ctx) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "SCENARIO DOORPROBE start host=%d",
                  ctx.isHost ? 1 : 0);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        checkReversal(ctx);
        if (evidenceDue(ctx.elapsedMs))
            logCensus(ctx);
        unsigned long writeAt = ctx.isHost ? HOST_WRITE_AT_MS : JOIN_WRITE_AT_MS;
        if (!wrote_ && ctx.elapsedMs >= writeAt) {
            wrote_ = true;
            doSentinel(ctx);
        }
        if (ctx.elapsedMs >= DURATION_MS) {
            passed_ = wrote_ && (censusLogged_ > 0);
            // The gated variant requires the sentinel write to have stuck
            // (the probe only requires the script to have run).
            if (!probe_) passed_ = passed_ && writeOk_;
            if (!probe_) passed_ = passed_ && reversalPassed_;
            return true;
        }
        return false;
    }

private:
    void logCensus(const ScenarioContext& ctx) {
        engine::DoorRead rows[MAX_DOORS];
        unsigned int n = engine::enumDoorsNear(ctx.gw, 400.0f, rows, MAX_DOORS, true);
        char c[96];
        _snprintf(c, sizeof(c) - 1, "SCENARIO DOORCOUNT n=%u t=%lu", n, ctx.elapsedMs);
        c[sizeof(c) - 1] = '\0'; coop::logLine(c);
        for (unsigned int i = 0; i < n && i < MAX_LOG_ROWS; ++i) {
            const engine::DoorRead& r = rows[i];
            char b[240];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO DOOR hand=%u.%u.%u.%u.%u open=%d locked=%d hasLock=%d "
                      "state=%d gate=%d name='%s' pos=(%.0f,%.0f,%.0f) t=%lu",
                      r.hand[0], r.hand[1], r.hand[2], r.hand[3], r.hand[4],
                      r.open, r.locked, r.hasLock, r.state, r.gate, r.name,
                      r.x, r.y, r.z, ctx.elapsedMs);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        if (n > 0) ++censusLogged_;
    }

    // Deterministic cross-client pick: doors sorted by serial ascending; the
    // host toggles the FIRST, the join the SECOND (distinct doors when the
    // census has two - two independent crossing legs).
    bool pickSentinel(const ScenarioContext& ctx, unsigned int outHand[5]) {
        engine::DoorRead rows[MAX_DOORS];
        unsigned int n = engine::enumDoorsNear(ctx.gw, 400.0f, rows, MAX_DOORS, true);
        if (n == 0) return false;
        // Selection sort indices by (serial, index) ascending - tiny n.
        unsigned int order[MAX_DOORS];
        for (unsigned int i = 0; i < n; ++i) order[i] = i;
        for (unsigned int i = 0; i + 1 < n; ++i)
            for (unsigned int j = i + 1; j < n; ++j) {
                const engine::DoorRead& a = rows[order[i]];
                const engine::DoorRead& b = rows[order[j]];
                if (b.hand[4] < a.hand[4] ||
                    (b.hand[4] == a.hand[4] && b.hand[3] < a.hand[3])) {
                    unsigned int t = order[i]; order[i] = order[j]; order[j] = t;
                }
            }
        unsigned int idx = ctx.isHost ? 0u : (n > 1 ? 1u : 0u);
        memcpy(outHand, rows[order[idx]].hand, sizeof(unsigned int) * 5);
        return true;
    }

    void doSentinel(const ScenarioContext& ctx) {
        int ok = 0, before = -1, after = -1, want = -1;
        if (pickSentinel(ctx, sentinelHand_)) {
            engine::DoorRead cur;
            if (engine::readDoorByHand(sentinelHand_, &cur)) {
                before = cur.open;
                want = cur.open ? 0 : 1; // toggle
                engine::DoorRead post;
                ok = engine::writeDoorByHand(sentinelHand_, want, /*lock untouched*/ -1,
                                             &post) ? 1 : 0;
                after = post.open;
            }
        }
        writeOk_ = (ok == 1) && (after == want);
        char b[208];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO DOORWRITE who=%s hand=%u.%u.%u.%u.%u want=%d ok=%d "
                  "before=%d after=%d t=%lu",
                  ctx.isHost ? "host" : "join",
                  sentinelHand_[0], sentinelHand_[1], sentinelHand_[2],
                  sentinelHand_[3], sentinelHand_[4],
                  want, ok, before, after, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }
    // A new HOST open can arrive while JOIN is still closing. Repeatedly
    // forcing the open amount without leaving CLOSING used to pin this door.
    void finishReversal(const ScenarioContext& ctx, bool pass, int state) {
        reversalPhase_ = 3; reversalPassed_ = pass;
        char b[160];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO DOORREVERSAL who=%s pass=%d state=%d t=%lu",
                  ctx.isHost ? "host" : "join", pass ? 1 : 0, state, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void checkReversal(const ScenarioContext& ctx) {
        if (probe_ || reversalPhase_ == 3 ||
            ctx.elapsedMs < (ctx.isHost ? 5000ul : 18000ul)) return;
        engine::DoorRead cur;
        if (reversalPhase_ == 0) {
            reversalStartMs_ = ctx.elapsedMs;
            if (!pickSentinel(ctx, reversalHand_) ||
                !engine::writeDoorByHand(reversalHand_, 1, -1, &cur)) {
                finishReversal(ctx, false, -1); return;
            }
            reversalPhase_ = 1;
        }
        if (ctx.elapsedMs - reversalStartMs_ > 4000 ||
            !engine::readDoorByHand(reversalHand_, &cur)) {
            finishReversal(ctx, false, -1); return;
        }
        if (reversalPhase_ == 1 && cur.state == DOORSTATE_OPEN) {
            engine::DoorRead closing, opening;
            if (!engine::writeDoorByHand(reversalHand_, 0, -1, &closing) ||
                closing.state != DOORSTATE_CLOSING ||
                !engine::writeDoorByHand(reversalHand_, 1, -1, &opening) ||
                opening.state != DOORSTATE_OPENING) {
                finishReversal(ctx, false, -1); return;
            }
            reversalPhase_ = 2;
            return; // observe native completion on a later engine tick
        }
        if (reversalPhase_ == 2 && cur.state == DOORSTATE_OPEN)
            finishReversal(ctx, true, cur.state);
    }


    static const unsigned long HOST_WRITE_AT_MS = 12000;
    static const unsigned long JOIN_WRITE_AT_MS = 24000;
    static const unsigned long DURATION_MS      = 40000;
    static const unsigned int  MAX_DOORS        = 64;
    static const unsigned int  MAX_LOG_ROWS     = 12;

    bool          probe_;
    bool          wrote_;
    bool          writeOk_;
    unsigned int  censusLogged_;
    unsigned int  sentinelHand_[5];
    unsigned int  reversalHand_[5];
    int           reversalPhase_;
    unsigned long reversalStartMs_;
    bool          reversalPassed_;
};

// Observe TWO genuine HOST native PICK_LOCK transitions, with an intervening
// native relock. Direct writes only arrange the locked preconditions, never
// fabricate successful lockpicking. A fixture/actor unable to pick FAILS.
class ChestLockScenario : public TimedScenario {
public:
    explicit ChestLockScenario(bool lifecycle = false) :
        TimedScenario(lifecycle ? "chest_lock_lifecycle" : "chest_lock", lifecycle ? 800 : 500),
        lifecycle_(lifecycle), basicDone_(false), lifeStage_(Baseline),
        lifeStartedAt_(0),lifePhaseAt_(0),absenceAt_(0),absenceSamples_(0),
        nextLifeSample_(0), nextMotion_(0), away_(false), returned_(false),
        unloaded_(false), reloaded_(false), requested_(false), disconnected_(false),
        reconnected_(false), lifeWaiting_(false), oldLoad_(0), regionX_(0), regionZ_(0), finalAt_(0), lastFinalSample_(0),
        finalSamples_(0), eventLoad_(0), have_(false), rootBound_(false),
        seeded_(false), unlocked_(false), relocked_(false), finalUnlock_(false),
        firstOrder_(false), secondOrder_(false), firstActive_(false), secondActive_(false),
        haveActor_(false), prepared_(false), fixtureReady_(false),
        secondPrepared_(false), skill_(-1.0f), stage_(Setup), epoch_(-1),
        stageAt_(0), epochAt_(0), haveTick_(false), lastTickMs_(0),
        world_(0), load_(0), failed_(false) {
        memset(actorHand_, 0, sizeof(actorHand_));
        memset(actorCanonical_, 0, sizeof(actorCanonical_));
        memset(hand_, 0, sizeof(hand_));
        memset(rootCanonical_, 0, sizeof(rootCanonical_));
        memset(parentHand_, 0, sizeof(parentHand_));
        memset(cameraHand_,0,sizeof(cameraHand_));
        memset(&descriptor_,0,sizeof(descriptor_));
        memset(parentOwner_,0,sizeof(parentOwner_));
        memset(lifeOwnEvents_,0,sizeof(lifeOwnEvents_));
        memset(lifePeerEvents_,0,sizeof(lifePeerEvents_));
        memset(lifeNonce_,0,sizeof(lifeNonce_));
        memset(lifeOwnSignaled_,0,sizeof(lifeOwnSignaled_));
    }
    virtual ~ChestLockScenario() { closeLifeEvents(); }

    virtual bool requiresPairedWorld() const { return true; }
    virtual unsigned long completionHoldMs() const {
        // Bounded peer-observation margin after success, not a skew guarantee.
        return passed_ && !failed_ ? 30000 : Scenario::completionHoldMs();
    }
    virtual bool readyToStart(const ScenarioContext& ctx) {
        if (!ctx.gameplayLive || !ctx.pairedWorldReady || !ctx.worldToken || !ctx.loadId)
            return false;
        latchActor(ctx);
        if (!have_) pickChest(ctx);
        unsigned int canonical[5];
        if (!have_ || !haveActor_ || !ctx.queryInventoryRoot ||
            !ctx.queryInventoryRoot(hand_, canonical)) return false;
        if (!rootBound_) {
            memcpy(rootCanonical_, canonical, sizeof(rootCanonical_));
            world_ = ctx.worldToken; load_ = ctx.loadId;
            rootBound_ = true;
        }
        engine::DoorRead lock;
        return ctx.worldToken == world_ && ctx.loadId == load_ &&
            memcmp(canonical, rootCanonical_, sizeof(rootCanonical_)) == 0 &&
            engine::readDoorByHand(hand_, &lock) && lock.hasLock;
    }
    virtual void onAdmissionFailed(const ScenarioContext& ctx) {
        passed_ = false;
        if (lifecycle_) lifeLog(ctx, "required", false, "paired_world_or_native_fixture_not_ready");
        coop::logLine("CRIT LOCK FAIL reason=paired_world_or_native_fixture_not_ready");
    }

    virtual void onStart(const ScenarioContext& ctx) {
        if (lifecycle_) lifeLog(ctx, "required", true, "native_unload_reload_reconnect_required");
        if (!requireRootBinding(ctx)) return;
        if (lifecycle_ && !openLifeEvents(ctx)) {
            lifeFail(ctx,"fresh_private_pair_barrier_setup_failed"); return;
        }
        char b[192]; _snprintf(b, sizeof(b) - 1,
            "CRIT LOCK ANCHOR host=%d have=%d hand=%u.%u.%u.%u.%u",
            ctx.isHost ? 1 : 0, have_ ? 1 : 0,
            hand_[0], hand_[1], hand_[2], hand_[3], hand_[4]);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        engine::ContRead chest;
        if (engine::readContainerByHand(hand_, &chest)) {
            char detail[384]; _snprintf(detail, sizeof(detail) - 1,
                "CRIT LOCK CHEST host=%d hand=%u.%u.%u.%u.%u class=%d complete=%d pos=%.2f,%.2f,%.2f sid='%s' name='%s'",
                ctx.isHost ? 1 : 0, hand_[0], hand_[1], hand_[2], hand_[3], hand_[4],
                chest.classType, chest.complete, chest.x, chest.y, chest.z, chest.sid, chest.name);
            detail[sizeof(detail) - 1] = '\0'; coop::logLine(detail);
        }
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (failed_) return true;
        if (lifecycle_ && basicDone_) return tickLifecycle(ctx);
        // Admission is not an ever-ready latch. No native mutation after a
        // disconnect, world/load change, or loss of the exact claimed actor.
        if (!ctx.gameplayLive || !ctx.pairedWorldReady ||
            ctx.worldToken != world_ || ctx.loadId != load_)
            return fail("paired_world_or_load_changed");
        if (!requireRootBinding(ctx)) return true;
        // Several render frames can share one coarse native clock tick. Process
        // its transition once; never emit ambiguous duplicate phase samples.
        if (haveTick_ && ctx.elapsedMs == lastTickMs_) return false;
        haveTick_ = true;
        lastTickMs_ = ctx.elapsedMs;
        // Check the OLD stage before a late read can advance it and accidentally
        // erase its deadline. A real success after the allowance still fails.
        if (stage_ == Setup && ctx.elapsedMs - stageAt_ > SETUP_MS)
            return fail("native_setup_deadline");
        if (ctx.isHost) {
            if ((stage_ == Pick1 || stage_ == Pick2) &&
                ctx.elapsedMs - stageAt_ > PICK_MS) return fail("real_native_pick_deadline");
            if (stage_ == Relock && ctx.elapsedMs - stageAt_ > 10000)
                return fail("native_relock_deadline");
        } else {
            const unsigned long limit = epoch_ == 0 ? 250000 : (epoch_ == 2 ? 220000 : 50000);
            if (epoch_ >= 0 && epoch_ < 3 && ctx.elapsedMs - epochAt_ > limit)
                return fail("peer_native_transition_deadline");
        }
        u32 owner = 0;
        unsigned int canonical[5];
        bool actorOwned = haveActor_ && ctx.queryClaimedActor &&
            ctx.queryClaimedActor(actorHand_, &owner, canonical) && owner == 0 &&
            memcmp(canonical, actorCanonical_, sizeof(canonical)) == 0;
        Character* actor = actorOwned ? engine::resolveCharByHand(
            actorHand_[3], actorHand_[4], actorHand_[0], actorHand_[1], actorHand_[2]) : 0;
        if (!have_ || !actorOwned || !actor) return fail("pinned_actor_or_target_missing");
        engine::ContRead chest;
        if (!engine::readContainerByHand(hand_, &chest) || !chest.complete ||
            (chest.classType != 2 && chest.classType != 3))
            return fail("pinned_native_container_incomplete");
        if (stage_ == Setup) {
            if (!requireRootBinding(ctx)) return true;
            if (ctx.isHost && !prepared_)
                prepared_ = engine::raiseSubjectStat(ctx.gw, actorHand_, 37, 100.0f) &&
                    engine::applyStealth(actor, true) && engine::readStealthMode(actor) == 1;
            if (!fixtureReady_)
                fixtureReady_ = engine::prepareNativeLockpickFixture(
                    ctx.gw, actor, hand_, parentHand_, false);
        }
        if (!requireRootBinding(ctx)) return true;
        engine::StatsRead stats;
        skill_ = engine::readStats(actor, &stats) && stats.valid ? stats.stats[37] : -1.0f;
        const int stealth = engine::readStealthMode(actor);
        engine::DeedRead chestOwner, parentOwner;
        bool ownershipOk = fixtureReady_ &&
            engine::readDeedByHand(ctx.gw, hand_, &chestOwner) && chestOwner.owned &&
            (!(parentHand_[3] || parentHand_[4]) ||
             (engine::readDeedByHand(ctx.gw, parentHand_, &parentOwner) && parentOwner.owned));
        if (stage_ != Setup && (!ownershipOk || skill_ < 0.0f || stealth < 0 ||
            (ctx.isHost && (!prepared_ || skill_ < 100.0f || stealth != 1))))
            return fail("native_fixture_or_actor_preparation_lost");
        if (stage_ == Setup && ctx.isHost && ownershipOk && prepared_ && !seeded_) {
            if (!requireRootBinding(ctx)) return true;
            seeded_ = engine::writeDoorByHand(hand_, 0, 1, 0);
        }
        if (!requireRootBinding(ctx)) return true;
        engine::DoorRead cur;
        bool read = engine::readDoorByHand(hand_, &cur) && cur.hasLock;
        ObjectHand subject;
        unsigned int subjectHand[5] = { 0, 0, 0, 0, 0 };
        bool hasSubject = engine::readTaskSubject(actor, subject);
        if (hasSubject) subject.toObjOrder(subjectHand);
        int task = engine::readTaskKey(actor);
        bool active = task == 76 && hasSubject &&
            memcmp(subjectHand, hand_, sizeof(hand_)) == 0;
        if (ctx.isHost && task == 76 && !active) return fail("native_pick_wrong_full_subject");
        if (ctx.isHost && stage_ == Pick1 && active) firstActive_ = true;
        if (ctx.isHost && stage_ == Pick2 && active) secondActive_ = true;

        // Epochs describe independently READ native states, never order returns.
        // JOIN advances only on its own complete pinned target's 1 -> 0 -> 1 -> 0.
        if (stage_ == Setup && ownershipOk && read && cur.locked == 1 &&
            (!ctx.isHost || (seeded_ && prepared_ && skill_ >= 100.0f && stealth == 1))) {
            observe(ctx, 0); enter(ctx, Initial);
        } else if (ctx.isHost) {
            if (stage_ == Pick1 && read && cur.locked == 0) {
                observe(ctx, 1); enter(ctx, Hold1);
            } else if (stage_ == Relock && read && cur.locked == 1) {
                observe(ctx, 2); enter(ctx, RelockHold);
            } else if (stage_ == Pick2 && read && cur.locked == 0) {
                observe(ctx, 3); enter(ctx, Final);
            }
        } else if (epoch_ >= 0 && read && cur.locked != expectedLock()) {
            if (ctx.elapsedMs - epochAt_ < minimumHold(epoch_))
                return fail("peer_native_state_not_sustained");
            if (epoch_ == 3) return fail("peer_final_native_state_regressed");
            observe(ctx, epoch_ + 1);
            enter(ctx, epoch_ == 1 ? Hold1 : (epoch_ == 2 ? RelockHold : Final));
        }
        if (stage_ != Setup && (!read ||
            (ctx.isHost && stage_ != Relock && cur.locked != expectedLock())))
            return fail("native_state_missing_or_regressed");

        bool terminal = ctx.elapsedMs >= OVERALL_MS;
        bool complete = stage_ == Final && ctx.elapsedMs - epochAt_ >= 30000;
        if (evidenceDue(ctx.elapsedMs) || terminal || complete || ctx.elapsedMs == epochAt_) {
            if (!requireRootBinding(ctx)) return true;
            char b[320]; _snprintf(b, sizeof(b) - 1,
                "CRIT LOCK host=%d t=%lu locked=%d epoch=%d phase=%s since=%lu "
                "sampleMs=%I64u world=%I64u load=%u ready=%d",
                ctx.isHost ? 1 : 0, ctx.elapsedMs, read ? cur.locked : -1,
                epoch_, phaseName(), epochAt_, GetTickCount64(), world_, load_,
                ctx.pairedWorldReady ? 1 : 0);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            char native[512]; _snprintf(native, sizeof(native) - 1,
                "CRIT LOCK NATIVE host=%d t=%lu order=%d/%d task=%d subject=%u.%u target=%u.%u "
                "active=%d/%d subject5=%u.%u.%u.%u.%u target5=%u.%u.%u.%u.%u "
                "rootBound=1 canonical5=%u.%u.%u.%u.%u",
                ctx.isHost ? 1 : 0, ctx.elapsedMs, unlocked_ ? 1 : 0, finalUnlock_ ? 1 : 0,
                task, hasSubject ? subject.index : 0, hasSubject ? subject.serial : 0,
                hand_[3], hand_[4], firstActive_ ? 1 : 0, secondActive_ ? 1 : 0,
                subjectHand[0], subjectHand[1], subjectHand[2], subjectHand[3], subjectHand[4],
                hand_[0], hand_[1], hand_[2], hand_[3], hand_[4],
                rootCanonical_[0], rootCanonical_[1], rootCanonical_[2],
                rootCanonical_[3], rootCanonical_[4]);
            native[sizeof(native) - 1] = '\0'; coop::logLine(native);
            char fixture[384]; _snprintf(fixture, sizeof(fixture) - 1,
                "CRIT LOCK ACTOR host=%d t=%lu hand=%u.%u.%u.%u.%u canonical=%u.%u.%u.%u.%u "
                "owner=%u owned=%d resolved=%d prepared=%d stat=37 skill=%.3f body=%u stealth=%d",
                ctx.isHost ? 1 : 0, ctx.elapsedMs,
                actorHand_[0], actorHand_[1], actorHand_[2], actorHand_[3], actorHand_[4],
                actorCanonical_[0], actorCanonical_[1], actorCanonical_[2],
                actorCanonical_[3], actorCanonical_[4], owner, actorOwned ? 1 : 0,
                actor ? 1 : 0, prepared_ ? 1 : 0, skill_,
                (unsigned)engine::readBodyState(actor), stealth);
            fixture[sizeof(fixture) - 1] = '\0'; coop::logLine(fixture);
            char setup[384]; _snprintf(setup, sizeof(setup) - 1,
                "CRIT LOCK FIXTURE host=%d t=%lu ready=%d ownership=%d staged2=%d "
                "target=%u.%u.%u.%u.%u parent=%u.%u.%u.%u.%u chestOwner='%s' parentOwner='%s'",
                ctx.isHost ? 1 : 0, ctx.elapsedMs, fixtureReady_ ? 1 : 0,
                ownershipOk ? 1 : 0, secondPrepared_ ? 1 : 0,
                hand_[0], hand_[1], hand_[2], hand_[3], hand_[4],
                parentHand_[0], parentHand_[1], parentHand_[2], parentHand_[3], parentHand_[4],
                ownershipOk ? chestOwner.ownerSid : "",
                ownershipOk && (parentHand_[3] || parentHand_[4]) ? parentOwner.ownerSid : "");
            setup[sizeof(setup) - 1] = '\0'; coop::logLine(setup);
        }
        if (terminal) return fail("overall_native_deadline");
        if (ctx.isHost) {
            // Mutations follow the evidence snapshot, so a successful order or
            // write cannot masquerade as an already-observed state transition.
            if (stage_ == Initial && ctx.elapsedMs - stageAt_ >= 10000 && !firstOrder_) {
                if (!requireRootBinding(ctx)) return true;
                firstOrder_ = true;
                bool prepared = preparePick(ctx, actor);
                if (!requireRootBinding(ctx)) return true;
                unlocked_ = prepared && engine::orderNativeLockpick(actor, hand_);
                if (!action(ctx, "pick1", unlocked_)) return true;
                if (!unlocked_) return fail("first_native_pick_order_failed");
                enter(ctx, Pick1);
            } else if (stage_ == Hold1 && ctx.elapsedMs - stageAt_ >= 20000) {
                if (!requireRootBinding(ctx)) return true;
                relocked_ = engine::writeDoorByHand(hand_, 0, 1, 0);
                if (!action(ctx, "relock", relocked_)) return true;
                if (!relocked_) return fail("native_relock_write_failed");
                enter(ctx, Relock);
            } else if (stage_ == RelockHold && ctx.elapsedMs - stageAt_ >= 10000 && !secondOrder_) {
                if (!requireRootBinding(ctx)) return true;
                secondOrder_ = true;
                secondPrepared_ = preparePick(ctx, actor);
                if (!requireRootBinding(ctx)) return true;
                finalUnlock_ = secondPrepared_ && engine::orderNativeLockpick(actor, hand_);
                if (!action(ctx, "pick2", finalUnlock_)) return true;
                if (!finalUnlock_) return fail("second_native_pick_order_failed");
                enter(ctx, Pick2);
            }
        }
        if (complete) {
            passed_ = !failed_ && epoch_ == 3 && ownershipOk && read && cur.locked == 0 &&
                (!ctx.isHost || (seeded_ && unlocked_ && relocked_ && finalUnlock_ && secondPrepared_));
            if (lifecycle_ && passed_) {
                passed_ = false;
                if (!captureLifecycle(ctx)) return fail("lifecycle_baseline_capture_failed");
                basicDone_ = true;
                lifeLog(ctx, "basic_complete", true, "two_native_picks_and_sustained_final_unlocked");
                lifeStartedAt_=lifePhaseAt_=GetTickCount64();
                if (!signalLifeEvent(ctx,BasicEvent)) return true;
                return false;
            }
            return true;
        }
        return false;
    }

private:
    // Phase-relative, bounded private-pair barriers coordinate timing only.
    // Every signal follows this process's independent real native proof.
    enum LifeStage { Baseline, Away, Reload, Reconnect, FinalHold };
    struct LifeMember { unsigned int hand[5]; float x,y,z,yaw; };
    enum LifeEvent { BasicEvent, UnloadEvent, ReloadEvent, ReconnectEvent, FinalEvent, LifeEventCount };
    void closeLifeEvents() {
        for (unsigned int i=0;i<LifeEventCount;++i) {
            if (lifeOwnEvents_[i]) { CloseHandle(lifeOwnEvents_[i]); lifeOwnEvents_[i]=0; }
            if (lifePeerEvents_[i]) { CloseHandle(lifePeerEvents_[i]); lifePeerEvents_[i]=0; }
        }
    }
    void lifeEventName(const ScenarioContext& ctx,unsigned int phase,bool own,char name[256]) {
        const bool host=own?ctx.isHost:!ctx.isHost;
        _snprintf(name,255,"Local\\KenshiCoop.LockLife.%s.%I64u.%u.%u.%u.%u.%u.%u.%s.%u",
            lifeNonce_,world_,eventLoad_,rootCanonical_[0],rootCanonical_[1],rootCanonical_[2],
            rootCanonical_[3],rootCanonical_[4],host?"HOST":"JOIN",phase);
        name[255]=0;
    }
    bool openLifeEvents(const ScenarioContext& ctx) {
        // Parent provides a fresh GUID-N nonce to BOTH children for ONE run.
        // No default, truncation, reuse, or broad process-global event name.
        DWORD n=GetEnvironmentVariableA("KENSHICOOP_LOCK_LIFECYCLE_NONCE",lifeNonce_,sizeof(lifeNonce_));
        if (n!=32) return false;
        for (unsigned int i=0;i<32;++i) {
            char c=lifeNonce_[i];
            if (!((c>='0' && c<='9') || (c>='a' && c<='f') || (c>='A' && c<='F'))) return false;
        }
        eventLoad_=load_;
        for (unsigned int i=0;i<LifeEventCount;++i) {
            char name[256]; lifeEventName(ctx,i,true,name);
            SetLastError(ERROR_SUCCESS);
            lifeOwnEvents_[i]=CreateEventA(0,TRUE,FALSE,name);
            DWORD error=GetLastError();
            if (!lifeOwnEvents_[i] || error==ERROR_ALREADY_EXISTS) {
                closeLifeEvents(); return false;
            }
        }
        return true;
    }
    bool openPeerLifeEvents(const ScenarioContext& ctx) {
        for (unsigned int i=0;i<LifeEventCount;++i) {
            if (lifePeerEvents_[i]) continue;
            char name[256]; lifeEventName(ctx,i,false,name);
            lifePeerEvents_[i]=OpenEventA(SYNCHRONIZE,FALSE,name);
            if (!lifePeerEvents_[i]) {
                DWORD error=GetLastError();
                if (error!=ERROR_FILE_NOT_FOUND) lifeFail(ctx,"peer_barrier_open_failed");
                return false;
            }
            DWORD state=WaitForSingleObject(lifePeerEvents_[i],0);
            // Initial peer acquisition occurs at the basic barrier. No peer
            // later-stage event can legitimately be set yet; reject stale state.
            if (state==WAIT_FAILED || (i!=BasicEvent && state!=WAIT_TIMEOUT)) {
                lifeFail(ctx,"peer_barrier_not_fresh"); return false;
            }
        }
        return true;
    }
    void lifeBarrierLog(const ScenarioContext& ctx,LifeEvent phase,bool peer) {
        char line[384];
        _snprintf(line,sizeof(line)-1,
            "CRIT LOCKLIFE BARRIER role=%s phase=%u nonce=%s t=%lu sampleMs=%I64u "
            "world=%I64u load=%u own=%d peer=%d canonical=%u.%u.%u.%u.%u source=private_pair_timing_only",
            ctx.isHost?"HOST":"JOIN",(unsigned int)phase,lifeNonce_,ctx.elapsedMs,GetTickCount64(),
            world_,eventLoad_,lifeOwnSignaled_[phase]?1:0,peer?1:0,
            rootCanonical_[0],rootCanonical_[1],rootCanonical_[2],rootCanonical_[3],rootCanonical_[4]);
        line[sizeof(line)-1]=0; coop::logLine(line);
    }
    bool signalLifeEvent(const ScenarioContext& ctx,LifeEvent phase) {
        if (lifeOwnSignaled_[phase]) return true;
        if (!lifeOwnEvents_[phase] || !SetEvent(lifeOwnEvents_[phase])) {
            lifeFail(ctx,"native_complete_barrier_signal_failed"); return false;
        }
        lifeOwnSignaled_[phase]=true; lifeBarrierLog(ctx,phase,false); return true;
    }
    bool peerLifeEvent(const ScenarioContext& ctx,LifeEvent phase) {
        if (!lifePeerEvents_[phase]) { lifeFail(ctx,"peer_barrier_handle_missing"); return false; }
        DWORD state=WaitForSingleObject(lifePeerEvents_[phase],0);
        if (state==WAIT_FAILED) lifeFail(ctx,"peer_barrier_wait_failed");
        return state==WAIT_OBJECT_0;
    }
    static bool lifePlayers(GameWorld* gw, Character** out, unsigned int* count) {
        *count=0;
        __try {
            if (!gw || !gw->player) return false;
            unsigned int n=(unsigned int)gw->player->playerCharacters.size();
            if (!n || n>128) return false;
            for (unsigned int i=0;i<n;++i) {
                Character* c=gw->player->playerCharacters[i];
                if (!c || !engine::isPlayerSquad(gw,c)) return false;
                for (unsigned int j=0;j<i;++j) if (out[j]==c) return false;
                out[i]=c;
            }
            *count=n; return true;
        } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    typedef void (__fastcall* LifeRelocateFn)(Character*,const Ogre::Vector3&);
    static bool invokeLifeRelocation(LifeRelocateFn fn,Character* c,const Ogre::Vector3& delta) {
        __try { fn(c,delta); return true; }
        __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    static bool relocateLifeMember(Character* c,float x,float y,float z) {
        static LifeRelocateFn fn=(LifeRelocateFn)KenshiLib::GetRealAddress(&Character::relocationTeleport);
        float bx=0,by=0,bz=0;
        if (!fn || !engine::readPos(c,&bx,&by,&bz)) return false;
        Ogre::Vector3 delta(x-bx,y-by,z-bz);
        return invokeLifeRelocation(fn,c,delta);
    }
    void lifeLog(const ScenarioContext& ctx,const char* phase,bool ok,const char* reason) {
        char line[1024];
        _snprintf(line,sizeof(line)-1,
            "CRIT LOCKLIFE role=%s phase=%s ok=%d t=%lu sampleMs=%I64u world=%I64u load=%u "
            "boundWorld=%I64u boundLoad=%u oldLoad=%u live=%d ready=%d session=%d region=%d,%d "
            "roster=%u basic=%d away=%d returned=%d unloaded=%d reloaded=%d requested=%d "
            "disconnected=%d reconnected=%d samples=%u reason=%s",
            ctx.isHost?"HOST":"JOIN",phase,ok?1:0,ctx.elapsedMs,GetTickCount64(),
            ctx.worldToken,ctx.loadId,world_,load_,oldLoad_,ctx.gameplayLive?1:0,
            ctx.pairedWorldReady?1:0,ctx.pairedSessionReady?1:0,regionX_,regionZ_,(unsigned int)members_.size(),
            basicDone_?1:0,away_?1:0,returned_?1:0,unloaded_?1:0,reloaded_?1:0,
            requested_?1:0,disconnected_?1:0,reconnected_?1:0,finalSamples_,reason);
        line[sizeof(line)-1]=0; coop::logLine(line);
    }
    bool lifeFail(const ScenarioContext& ctx,const char* reason) {
        lifeLog(ctx,"failure",false,reason); return fail(reason);
    }
    // The shared pose-fixture API explicitly excludes inventories (EngineWorld
    // readPoseFixtureState). Read real chest metadata here instead; no minting,
    // ownership writes, or generalized shared API changes are needed.
    static bool readLifeDescriptor(GameWorld* gw,const unsigned int h[5],engine::PoseFixtureRead* out) {
        memset(out,0,sizeof(*out));
        if (!engine::readContainerByHand(h,&out->fixture)) return false;
        RootObject* root=engine::resolveObjectByHand(h);
        if (!root) return false;
        __try {
            Building* b=static_cast<Building*>(root);
            unsigned int actual[5];
            if (!engine::readObjectHand(root,actual) || memcmp(actual,h,sizeof(actual))!=0 ||
                gw->getIsInKillList(root)) return false;
            GameData* data=root->getGameData();
            if (!data || data->stringID.empty() || data->stringID.size()>=sizeof(out->fixture.sid))
                return false;
            out->heading=b->getOrientation().getYaw().valueRadians();
            out->floor=b->floorNum;
            out->outsideFurniture=b->isOutsideFurniture;
            engine::DeedRead deed;
            if (!engine::readDeedByHand(gw,h,&deed) || !deed.resolved) return false;
            out->ownerPresent=deed.ownerSid[0]!=0;
            memcpy(out->ownerSid,deed.ownerSid,sizeof(out->ownerSid));
            const hand& inside=b->isIndoors();
            out->inside[0]=(unsigned int)inside.type; out->inside[1]=inside.container;
            out->inside[2]=inside.containerSerial; out->inside[3]=inside.index;
            out->inside[4]=inside.serial;
            if (inside.index || inside.serial) {
                RootObject* parent=engine::resolveObjectByHand(out->inside);
                if (!parent || out->inside[0]!=h[0] || gw->getIsInKillList(parent)) return false;
                GameData* gd=parent->getGameData();
                if (!gd || gd->stringID.empty() || gd->stringID.size()>=sizeof(out->insideSid))
                    return false;
                memcpy(out->insideSid,gd->stringID.c_str(),gd->stringID.size()+1);
                Ogre::Vector3 pos=parent->getPosition();
                out->insideX=pos.x; out->insideY=pos.y; out->insideZ=pos.z;
            } else memset(out->inside,0,sizeof(out->inside));
            return _finite(out->fixture.x) && _finite(out->fixture.y) && _finite(out->fixture.z) &&
                _finite(out->heading) && _finite(out->insideX) && _finite(out->insideY) &&
                _finite(out->insideZ);
        } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    bool lifeDescriptorMatches(const engine::PoseFixtureRead& got) const {
        float yaw=got.heading-descriptor_.heading;
        if (yaw>3.14159265f) yaw-=6.28318531f;
        else if (yaw < -3.14159265f) yaw+=6.28318531f;
        bool parent=got.inside[3] || got.inside[4];
        bool originalParent=descriptor_.inside[3] || descriptor_.inside[4];
        return got.fixture.classType==descriptor_.fixture.classType &&
            strcmp(got.fixture.sid,descriptor_.fixture.sid)==0 &&
            got.floor==descriptor_.floor && fabs(yaw)<=0.05f &&
            got.outsideFurniture==descriptor_.outsideFurniture &&
            got.ownerPresent==descriptor_.ownerPresent && strcmp(got.ownerSid,descriptor_.ownerSid)==0 &&
            parent==originalParent && strcmp(got.insideSid,descriptor_.insideSid)==0 &&
            fabs(got.fixture.x-descriptor_.fixture.x)<=0.01f &&
            fabs(got.fixture.y-descriptor_.fixture.y)<=0.01f &&
            fabs(got.fixture.z-descriptor_.fixture.z)<=0.01f &&
            fabs(got.insideX-descriptor_.insideX)<=0.01f &&
            fabs(got.insideY-descriptor_.insideY)<=0.01f &&
            fabs(got.insideZ-descriptor_.insideZ)<=0.01f;
    }
    bool findLifeTarget(const ScenarioContext& ctx,unsigned int target[5]) {
        unsigned int hands[256][5]; bool complete=false,found=false;
        unsigned int n=engine::listLoadedObjectHands(ctx.gw,descriptor_.fixture.hand[0],
            descriptor_.fixture.x,descriptor_.fixture.y,descriptor_.fixture.z,5.0f,hands,256,&complete);
        if (!complete || n>256 || !ctx.queryInventoryRoot) return false;
        for (unsigned int i=0;i<n;++i) {
            unsigned int canonical[5];
            if (!ctx.queryInventoryRoot(hands[i],canonical) ||
                memcmp(canonical,rootCanonical_,sizeof(canonical))!=0) continue;
            engine::PoseFixtureRead got;
            if (found || !readLifeDescriptor(ctx.gw,hands[i],&got) || !lifeDescriptorMatches(got))
                return false;
            memcpy(target,hands[i],sizeof(hands[i])); found=true;
        }
        return found;
    }
    bool captureLifecycle(const ScenarioContext& ctx) {
        if (!rootBindingCurrent(ctx) ||
            !readLifeDescriptor(ctx.gw,hand_,&descriptor_) ||
            !engine::cellAt(ctx.gw,descriptor_.fixture.x,descriptor_.fixture.z,&regionX_,&regionZ_) ||
            memcmp(descriptor_.inside,parentHand_,sizeof(parentHand_))!=0) return false;
        engine::DeedRead parent;
        parentOwner_[0]=0;
        if (parentHand_[3] || parentHand_[4]) {
            if (!engine::readDeedByHand(ctx.gw,parentHand_,&parent) || !parent.owned) return false;
            memcpy(parentOwner_,parent.ownerSid,sizeof(parentOwner_));
        }
        Character* players[128]; unsigned int n=0;
        if (!lifePlayers(ctx.gw,players,&n)) return false;
        EntityState squad[129];
        unsigned int captured=engine::captureSquad(ctx.gw,false,squad,129);
        int camera=tabLeaderIdx(squad,captured,ctx.isHost?0:1);
        if (captured!=n || captured>=129 || camera<0) return false;
        handFromEntity(squad[camera],cameraHand_);
        members_.clear();
        for (unsigned int i=0;i<n;++i) {
            LifeMember m;
            if (!engine::readObjectHand(players[i],m.hand) ||
                !engine::readPose(players[i],&m.x,&m.y,&m.z,&m.yaw) ||
                !_finite(m.x) || !_finite(m.y) || !_finite(m.z) || !_finite(m.yaw)) return false;
            for (unsigned int j=0;j<members_.size();++j)
                if (memcmp(m.hand,members_[j].hand,sizeof(m.hand))==0) return false;
            members_.push_back(m);
        }
        for (unsigned int i=0;i<members_.size();++i) {
            const LifeMember& m=members_[i];
            char line[512];
            _snprintf(line,sizeof(line)-1,
                "CRIT LOCKLIFE ROSTER role=%s t=%lu sampleMs=%I64u world=%I64u load=%u "
                "count=%u index=%u hand=%u.%u.%u.%u.%u pos=%.9g,%.9g,%.9g yaw=%.9g "
                "complete=1 source=native_player_registry",
                ctx.isHost?"HOST":"JOIN",ctx.elapsedMs,GetTickCount64(),ctx.worldToken,ctx.loadId,
                (unsigned int)members_.size(),i,m.hand[0],m.hand[1],m.hand[2],m.hand[3],m.hand[4],
                m.x,m.y,m.z,m.yaw);
            line[sizeof(line)-1]=0; coop::logLine(line);
        }
        bool present=false;
        return lifeRegion(ctx,&present) && present && lifeReadback(ctx,"baseline");
    }
    bool lifeRegion(const ScenarioContext& ctx,bool* present) {
        *present=false;
        // Complete active ZoneMap registry, not a target-pointer lookup or the
        // procedural managed-region allowlist. Incomplete/empty is NOT absence.
        bool complete=false;
        unsigned int n=engine::enumerateProceduralRegions(ctx.gw,lifeRegions_,4097,&complete);
        if (!n || n>4096) complete=false;
        unsigned int matches=0;
        for (unsigned int i=0;i<n && i<4097;++i) {
            if (!lifeRegions_[i].complete) complete=false;
            if (lifeRegions_[i].x==regionX_ && lifeRegions_[i].z==regionZ_) ++matches;
        }
        if (matches>1) complete=false;
        *present=matches==1;
        char line[384];
        _snprintf(line,sizeof(line)-1,
            "CRIT LOCKLIFE REGION role=%s t=%lu sampleMs=%I64u world=%I64u load=%u "
            "region=%d,%d complete=%d count=%u matches=%u present=%d source=native_active_zone_registry",
            ctx.isHost?"HOST":"JOIN",ctx.elapsedMs,GetTickCount64(),ctx.worldToken,ctx.loadId,
            regionX_,regionZ_,complete?1:0,n,matches,*present?1:0);
        line[sizeof(line)-1]=0; coop::logLine(line);
        return complete;
    }
    bool moveLifecycle(const ScenarioContext& ctx,bool away) {
        Character* players[128]; unsigned int n=0;
        if (!lifePlayers(ctx.gw,players,&n) || n!=members_.size()) return false;
        // Validate the complete saved hand set before moving ANY actor.
        for (unsigned int i=0;i<n;++i) {
            unsigned int h[5],matches=0;
            if (!engine::readObjectHand(players[i],h)) return false;
            for (unsigned int j=0;j<members_.size();++j)
                if (memcmp(h,members_[j].hand,sizeof(h))==0) ++matches;
            if (matches!=1) return false;
        }
        bool ok=true;
        for (unsigned int i=0;i<members_.size();++i) {
            const LifeMember& m=members_[i];
            Character* c=engine::resolveCharByHand(m.hand[3],m.hand[4],m.hand[0],m.hand[1],m.hand[2]);
            float x=m.x+(away?60000.0f:0.0f),y=m.y,z=m.z;
            bool terrain=!away || engine::terrainHeightAt(x,z,&y);
            engine::FurnitureRead furniture; memset(&furniture,0,sizeof(furniture));
            bool ready=c && terrain && engine::isPlayerSquad(ctx.gw,c) &&
                engine::readFurniture(c,&furniture) && furniture.valid;
            if (ready && furniture.kind)
                ready=engine::applyFurniture(ctx.gw,c,furniture.furn,furniture.kind,false);
            if (ready) { engine::clearGoals(c); engine::endAction(c); }
            bool applied=ready && relocateLifeMember(c,x,y,z) && engine::orderMoveTo(c,x,y,z);
            if (!applied) ok=false;
            char line[384];
            _snprintf(line,sizeof(line)-1,
                "CRIT LOCKLIFE MOVE role=%s t=%lu sampleMs=%I64u away=%d hand=%u.%u.%u.%u.%u "
                "target=%.9g,%.9g,%.9g terrain=%d applied=%d",
                ctx.isHost?"HOST":"JOIN",ctx.elapsedMs,GetTickCount64(),away?1:0,
                m.hand[0],m.hand[1],m.hand[2],m.hand[3],m.hand[4],x,y,z,terrain?1:0,applied?1:0);
            line[sizeof(line)-1]=0; coop::logLine(line);
        }
        Character* lead=engine::resolveCharByHand(cameraHand_[3],cameraHand_[4],
            cameraHand_[0],cameraHand_[1],cameraHand_[2]);
        bool camera=lead && engine::cameraFocusOn(ctx.gw,lead);
        lifeLog(ctx,away?"move_away":"move_return",ok && camera,
            camera?"native_relocation_and_camera_applied":"native_camera_focus_failed");
        // Independent whole-set observation after the last relocation/camera.
        return verifyLifecycleRoster(ctx,away) && ok && camera;
    }
    bool verifyLifecycleRoster(const ScenarioContext& ctx,bool away) {
        Character* players[128]; unsigned int n=0;
        if (!lifePlayers(ctx.gw,players,&n) || n!=members_.size()) return false;
        bool ok=true;
        for (unsigned int i=0;i<members_.size();++i) {
            const LifeMember& m=members_[i];
            unsigned int matches=0; Character* c=0;
            for (unsigned int j=0;j<n;++j) {
                unsigned int h[5];
                if (engine::readObjectHand(players[j],h) && memcmp(h,m.hand,sizeof(h))==0) {
                    ++matches; c=players[j];
                }
            }
            float x=m.x+(away?60000.0f:0.0f),y=m.y,z=m.z,ax=0,ay=0,az=0,yaw=0;
            int rx=regionX_,rz=regionZ_;
            bool terrain=!away || engine::terrainHeightAt(x,z,&y);
            bool read=matches==1 && c && engine::readPose(c,&ax,&ay,&az,&yaw);
            bool observed=terrain && read && _finite(ax) && _finite(ay) && _finite(az) &&
                _finite(yaw) && (ax-x)*(ax-x)+(ay-y)*(ay-y)+(az-z)*(az-z)<=25.0f &&
                engine::cellAt(ctx.gw,ax,az,&rx,&rz) &&
                (!away || rx!=regionX_ || rz!=regionZ_);
            if (!observed) ok=false;
            char line[512];
            _snprintf(line,sizeof(line)-1,
                "CRIT LOCKLIFE POSE role=%s t=%lu sampleMs=%I64u away=%d hand=%u.%u.%u.%u.%u "
                "target=%.9g,%.9g,%.9g observed=%.9g,%.9g,%.9g yaw=%.9g region=%d,%d "
                "terrain=%d read=%d matches=%u ok=%d",
                ctx.isHost?"HOST":"JOIN",ctx.elapsedMs,GetTickCount64(),away?1:0,
                m.hand[0],m.hand[1],m.hand[2],m.hand[3],m.hand[4],x,y,z,ax,ay,az,yaw,
                rx,rz,terrain?1:0,read?1:0,matches,observed?1:0);
            line[sizeof(line)-1]=0; coop::logLine(line);
        }
        return ok;
    }
    bool rebindLifecycle(const ScenarioContext& ctx) {
        if (!ctx.gameplayLive || !ctx.pairedWorldReady || ctx.worldToken!=world_ || !ctx.loadId)
            return false;
        unsigned int target[5],canonical[5],actor[5]; bool actorFound=false;
        if (!findLifeTarget(ctx,target) ||
            !ctx.queryInventoryRoot || !ctx.queryInventoryRoot(target,canonical) ||
            memcmp(canonical,rootCanonical_,sizeof(canonical))!=0) return false;
        EntityState squad[129]; unsigned int n=engine::captureSquad(ctx.gw,false,squad,129);
        if (n>=129 || !ctx.queryClaimedActor) return false;
        for (unsigned int i=0;i<n;++i) {
            unsigned int h[5]; u32 owner=0;
            handFromEntity(squad[i],h);
            if (!ctx.queryClaimedActor(h,&owner,canonical) || owner!=0 ||
                memcmp(canonical,actorCanonical_,sizeof(canonical))!=0) continue;
            if (actorFound) return false;
            memcpy(actor,h,sizeof(actor)); actorFound=true;
        }
        engine::PoseFixtureRead fresh;
        if (!actorFound || !readLifeDescriptor(ctx.gw,target,&fresh)) return false;
        // Local handles come from the CURRENT registry; the authoritative
        // full-five-word root and actor identities are NEVER replaced.
        memcpy(hand_,target,sizeof(hand_)); memcpy(actorHand_,actor,sizeof(actorHand_));
        memcpy(parentHand_,fresh.inside,sizeof(parentHand_));
        load_=ctx.loadId; rootBound_=true;
        return lifeReadback(ctx,"rebind");
    }
    bool lifeReadback(const ScenarioContext& ctx,const char* phase) {
        if (!rootBindingCurrent(ctx)) return false;
        unsigned int canonical[5]; u32 owner=0;
        bool claimed=ctx.queryClaimedActor &&
            ctx.queryClaimedActor(actorHand_,&owner,canonical) && owner==0 &&
            memcmp(canonical,actorCanonical_,sizeof(canonical))==0;
        Character* actor=claimed?engine::resolveCharByHand(actorHand_[3],actorHand_[4],
            actorHand_[0],actorHand_[1],actorHand_[2]):0;
        engine::PoseFixtureRead got; memset(&got,0,sizeof(got));
        engine::DoorRead lock; memset(&lock,0,sizeof(lock));
        engine::DeedRead chest,parent; memset(&chest,0,sizeof(chest)); memset(&parent,0,sizeof(parent));
        float ax=0,ay=0,az=0,yaw=0;
        bool read=readLifeDescriptor(ctx.gw,hand_,&got) && engine::readDoorByHand(hand_,&lock);
        bool parentPresent=parentHand_[3] || parentHand_[4];
        bool ownership=engine::readDeedByHand(ctx.gw,hand_,&chest) && chest.owned &&
            (!parentPresent || (engine::readDeedByHand(ctx.gw,parentHand_,&parent) && parent.owned &&
                strcmp(parent.ownerSid,parentOwner_)==0));
        bool ok=read && got.fixture.complete && lock.hasLock && lock.locked==0 &&
            lifeDescriptorMatches(got) &&
            (!ctx.isHost || memcmp(parentHand_,descriptor_.inside,sizeof(parentHand_))==0) &&
            memcmp(got.inside,parentHand_,sizeof(parentHand_))==0 && ownership && claimed && actor &&
            engine::readPose(actor,&ax,&ay,&az,&yaw) && _finite(ax) && _finite(ay) && _finite(az);
        char line[1536];
        _snprintf(line,sizeof(line)-1,
            "CRIT LOCKLIFE READ role=%s phase=%s t=%lu sampleMs=%I64u world=%I64u load=%u "
            "target=%u.%u.%u.%u.%u canonical=%u.%u.%u.%u.%u "
            "actor=%u.%u.%u.%u.%u actorCanonical=%u.%u.%u.%u.%u owner=%u claimed=%d resolved=%d "
            "actorPos=%.9g,%.9g,%.9g parent=%u.%u.%u.%u.%u sid='%s' pos=%.9g,%.9g,%.9g "
            "floor=%d heading=%.9g chestOwner='%s' parentOwner='%s' parentSid='%s' "
            "parentPos=%.9g,%.9g,%.9g complete=%d hasLock=%d locked=%d ownership=%d ok=%d class=%u outside=%d ownerPresent=%d",
            ctx.isHost?"HOST":"JOIN",phase,ctx.elapsedMs,GetTickCount64(),ctx.worldToken,ctx.loadId,
            hand_[0],hand_[1],hand_[2],hand_[3],hand_[4],
            rootCanonical_[0],rootCanonical_[1],rootCanonical_[2],rootCanonical_[3],rootCanonical_[4],
            actorHand_[0],actorHand_[1],actorHand_[2],actorHand_[3],actorHand_[4],
            actorCanonical_[0],actorCanonical_[1],actorCanonical_[2],actorCanonical_[3],actorCanonical_[4],
            owner,claimed?1:0,actor?1:0,ax,ay,az,
            parentHand_[0],parentHand_[1],parentHand_[2],parentHand_[3],parentHand_[4],
            got.fixture.sid,got.fixture.x,got.fixture.y,got.fixture.z,got.floor,got.heading,
            chest.ownerSid,parent.ownerSid,got.insideSid,got.insideX,got.insideY,got.insideZ,
            got.fixture.complete,lock.hasLock,read?lock.locked:-1,ownership?1:0,ok?1:0,
            (unsigned int)got.fixture.classType,got.outsideFurniture?1:0,got.ownerPresent?1:0);
        line[sizeof(line)-1]=0; coop::logLine(line);
        return ok;
    }
    bool tickLifecycle(const ScenarioContext& ctx) {
        const u64 now=GetTickCount64();
        if (now-lifeStartedAt_>=255000) return lifeFail(ctx,"lifecycle_relative_overall_deadline");
        if (ctx.worldToken && ctx.worldToken!=world_) return lifeFail(ctx,"authoritative_world_changed");
        // Check the old phase allowance BEFORE any barrier/read advances it.
        const u64 limit=lifeStage_==Baseline?15000:(lifeStage_==Away?60000:
            (lifeStage_==Reload?60000:(lifeStage_==Reconnect?75000:45000)));
        if (now-lifePhaseAt_>=limit) return lifeFail(ctx,"native_phase_or_peer_barrier_deadline");
        // The other peer may enter the real callback immediately after both
        // reload signals. Accept that deliberate scope loss even if this frame
        // has not yet advanced its local Reload enum; no native call is needed.
        if (lifeStage_==Reload && reloaded_ && peerLifeEvent(ctx,ReloadEvent)) {
            // A reload streaming wait may end at this pointer-free controlled
            // boundary; actual unsafe observation/new-load proof still follows.
            lifeWaiting_=false;
            lifeBarrierLog(ctx,ReloadEvent,true);
            lifeStage_=Reconnect; lifePhaseAt_=now;
            lifeLog(ctx,"reconnect_required",true,"real_join_disconnect_and_new_load_within_75000ms");
            lifeLog(ctx,"reconnect_run",true,"both_real_native_reload_readbacks_complete");
        }
        if (failed_) return true;
        bool safe=ctx.gameplayLive && ctx.pairedWorldReady && ctx.worldToken==world_ && ctx.loadId;
        if (lifeStage_==Reconnect && !safe) {
            if (reconnected_) return lifeFail(ctx,"scope_lost_after_reconnect_native_readback");
            if (!disconnected_) {
                disconnected_=true; rootBound_=false;
                memset(hand_,0,sizeof(hand_)); memset(parentHand_,0,sizeof(parentHand_));
                memset(actorHand_,0,sizeof(actorHand_));
                lifeLog(ctx,"disconnected",true,"current_paired_scope_observed_unready");
            }
            // No native calls or pointer resolution while scope is unsafe.
            return false;
        }
        if (!safe) {
            // The peer may relocate after earning its basic proof while this
            // process still awaits the same timing barrier. Regional readiness
            // can lag; only the intact current session permits pointer-free wait.
            if ((lifeStage_==Baseline || lifeStage_==Away || lifeStage_==Reload) && ctx.gameplayLive &&
                ctx.pairedSessionReady && ctx.worldToken==world_ && ctx.loadId==load_) {
                if (!lifeWaiting_ || now>=nextLifeSample_) {
                    lifeLog(ctx,"streaming_wait",true,lifeStage_==Baseline ?
                        "controlled_native_streaming_baseline":(lifeStage_==Away ?
                        "controlled_native_streaming_away":"controlled_native_streaming_reload"));
                    nextLifeSample_=now+1000;
                }
                lifeWaiting_=true;
                // A scalar-only gap invalidates the accumulated absence, even
                // after our timing event was signaled. Earn six fresh samples.
                absenceAt_=0;absenceSamples_=0;
                return false; // No native calls/pointer resolution while unready.
            }
            return lifeFail(ctx,"unexpected_scope_loss_outside_reconnect");
        }
        if (lifeStage_!=Reconnect && ctx.loadId!=load_)
            return lifeFail(ctx,"unexpected_load_change_outside_reconnect");
        const bool resumed=lifeWaiting_;
        if (lifeWaiting_) {
            lifeWaiting_=false;nextLifeSample_=0;
            lifeLog(ctx,"streaming_resume",true,lifeStage_==Baseline ?
                "controlled_native_streaming_baseline":(lifeStage_==Away ?
                "controlled_native_streaming_away":"controlled_native_streaming_reload"));
        }
        if (now<nextLifeSample_) return false;
        nextLifeSample_=now+1000;
        if (lifeStage_==Baseline) {
            if (!lifeReadback(ctx,"baseline_hold")) return lifeFail(ctx,"baseline_unlocked_state_lost");
            if (!openPeerLifeEvents(ctx)) return failed_;
            if (!peerLifeEvent(ctx,BasicEvent)) return failed_;
            lifeBarrierLog(ctx,BasicEvent,true);
            lifeStage_=Away; lifePhaseAt_=now;
            lifeLog(ctx,"run",true,"both_genuine_basic_complete_then_phase_relative_native_lifecycle");
            lifeLog(ctx,"unload_required",true,"native_absence_5s_6_samples_and_both_peer_proofs_within_60000ms");
            lifeLog(ctx,"unload_run",true,"moving_complete_saved_native_roster_and_camera");
        }
        if (lifeStage_==Away) {
            if (!unloaded_ && ctx.elapsedMs>=nextMotion_) {
                nextMotion_=ctx.elapsedMs+2000; away_=moveLifecycle(ctx,true);
            }
            bool present=false;
            bool registry=lifeRegion(ctx,&present);
            // Observe the whole roster after EVERY registry sample, including
            // the successful peer-event release tick. Events are never proof.
            bool roster=verifyLifecycleRoster(ctx,true);
            bool absent=away_ && registry && !present && roster;
            if (!absent) {
                absenceAt_=0;absenceSamples_=0;
                if (unloaded_) return lifeFail(ctx,"native_absence_or_roster_regressed_before_peer_unload_proof");
                return false;
            }
            if (!absenceSamples_) absenceAt_=now;
            ++absenceSamples_;
            if (now-absenceAt_<5000 || absenceSamples_<6) return false;
            if (!unloaded_) {
                unloaded_=true; rootBound_=false;
                memset(hand_,0,sizeof(hand_)); memset(parentHand_,0,sizeof(parentHand_));
                memset(actorHand_,0,sizeof(actorHand_));
                lifeLog(ctx,"unloaded",true,"complete_native_registry_absence_and_whole_roster_away_sustained");
                lifeLog(ctx,"unload_complete",true,"six_actual_native_absence_samples_spanning_at_least_5000ms");
                if (!signalLifeEvent(ctx,UnloadEvent)) return true;
            }
            // Neither process returns before BOTH independent real absence
            // proofs. Named events authorize timing, never manufacture proof.
            if (!peerLifeEvent(ctx,UnloadEvent)) return failed_;
            lifeBarrierLog(ctx,UnloadEvent,true);
            lifeStage_=Reload; lifePhaseAt_=now; nextMotion_=0;
            lifeLog(ctx,"reload_required",true,"same_authoritative_native_unlocked_root_within_60000ms");
            lifeLog(ctx,"reload_run",true,"both_native_unload_proofs_complete_return_complete_roster");
        }
        if (lifeStage_==Reload) {
            if (resumed && returned_ && !verifyLifecycleRoster(ctx,false))
                return lifeFail(ctx,"returned_native_roster_lost_after_streaming_wait");
            if (!returned_ && ctx.elapsedMs>=nextMotion_) {
                nextMotion_=ctx.elapsedMs+2000; returned_=moveLifecycle(ctx,false);
            }
            bool present=false;
            if (!returned_ || !lifeRegion(ctx,&present) || !present) return false;
            if (!reloaded_) {
                if (!rebindLifecycle(ctx)) return false;
                reloaded_=true; oldLoad_=ctx.loadId;
                lifeLog(ctx,"reloaded",true,"fresh_current_scope_same_authoritative_unlocked_root");
                lifeLog(ctx,"reload_complete",true,"same_authoritative_root_and_semantic_parent_observed_unlocked");
                if (!signalLifeEvent(ctx,ReloadEvent)) return true;
            } else if (!lifeReadback(ctx,"reload_hold")) return lifeFail(ctx,"reloaded_unlocked_state_lost");
            // Transition at the top of the next frame, before native safety
            // checks, so the real JOIN callback cannot race this peer's enum.
            return false;
        }
        if (lifeStage_==Reconnect) {
            if (!ctx.isHost && !requested_) {
                requested_=true; rootBound_=false;
                bool accepted=ctx.reconnectSession && ctx.reconnectSession();
                lifeLog(ctx,"reconnect_requested",accepted,"real_session_callback_return");
                if (!accepted) return lifeFail(ctx,"real_reconnect_request_rejected");
                return false; // The callback may synchronously destroy scope.
            }
            if (!reconnected_) {
                if (ctx.loadId==oldLoad_) {
                    if (disconnected_ || requested_) return false;
                    if (!lifeReadback(ctx,"pre_disconnect")) return lifeFail(ctx,"pre_disconnect_state_lost");
                    return false;
                }
                if (!disconnected_ || (!ctx.isHost && !requested_))
                    return lifeFail(ctx,"new_load_without_observed_disconnect");
                rootBound_=false;
                memset(hand_,0,sizeof(hand_)); memset(parentHand_,0,sizeof(parentHand_));
                memset(actorHand_,0,sizeof(actorHand_));
                bool present=false;
                if (!lifeRegion(ctx,&present) || !present || !rebindLifecycle(ctx)) return false;
                reconnected_=true;
                lifeLog(ctx,"reconnected",true,"observed_disconnect_new_current_load_same_authoritative_root");
                lifeLog(ctx,"reconnect_complete",true,"fresh_native_rebind_under_new_current_load");
                if (!signalLifeEvent(ctx,ReconnectEvent)) return true;
            } else if (ctx.loadId!=load_ || !lifeReadback(ctx,"reconnect_hold"))
                return lifeFail(ctx,"reconnect_barrier_native_state_lost");
            if (!peerLifeEvent(ctx,ReconnectEvent)) return failed_;
            lifeBarrierLog(ctx,ReconnectEvent,true);
            lifeStage_=FinalHold; lifePhaseAt_=now;
            finalAt_=now; lastFinalSample_=now; finalSamples_=0;
            lifeLog(ctx,"final_required",true,"both_reconnected_then_30s_31_native_samples_max_gap3000_within45000ms");
            lifeLog(ctx,"final_run",true,"both_current_native_reconnect_readbacks_complete");
        }
        if (lifeStage_==FinalHold) {
            if (now-lastFinalSample_>3000) return lifeFail(ctx,"final_native_sample_gap");
            bool present=false;
            if (!lifeRegion(ctx,&present) || !present || !lifeReadback(ctx,"final"))
                return lifeFail(ctx,"final_native_unlocked_readback_failed");
            lastFinalSample_=now; ++finalSamples_;
            if (now-finalAt_<30000 || finalSamples_<31) return false;
            if (!signalLifeEvent(ctx,FinalEvent)) return true;
            if (!peerLifeEvent(ctx,FinalEvent)) return failed_;
            lifeBarrierLog(ctx,FinalEvent,true);
            passed_=basicDone_ && away_ && returned_ && unloaded_ && reloaded_ &&
                disconnected_ && reconnected_ && (ctx.isHost || requested_);
            lifeLog(ctx,"final_complete",passed_,"both_real_native_final_holds_complete");
            lifeLog(ctx,"complete",passed_,"sustained_native_unlocked_after_real_unload_reload_reconnect");
            closeLifeEvents();
            return true;
        }
        return false;
    }
    bool lifecycle_,basicDone_;
    LifeStage lifeStage_;
    u64 lifeStartedAt_,lifePhaseAt_,absenceAt_;
    unsigned int absenceSamples_;
    u64 nextLifeSample_;
    unsigned long nextMotion_;
    bool away_,returned_,unloaded_,reloaded_,requested_,disconnected_,reconnected_,lifeWaiting_;
    u32 oldLoad_;
    int regionX_,regionZ_;
    u64 finalAt_,lastFinalSample_;
    unsigned int finalSamples_;
    std::vector<LifeMember> members_;
    unsigned int cameraHand_[5];
    engine::PoseFixtureRead descriptor_;
    char parentOwner_[48];
    engine::ProceduralRegionRead lifeRegions_[4097];
    HANDLE lifeOwnEvents_[LifeEventCount],lifePeerEvents_[LifeEventCount];
    bool lifeOwnSignaled_[LifeEventCount];
    char lifeNonce_[33];
    u32 eventLoad_;
    enum Stage { Setup, Initial, Pick1, Hold1, Relock, RelockHold, Pick2, Final };
    static const unsigned long SETUP_MS = 30000, PICK_MS = 180000, OVERALL_MS = 500000;
    bool rootBindingCurrent(const ScenarioContext& ctx) const {
        unsigned int canonical[5];
        return have_ && rootBound_ && ctx.gameplayLive && ctx.pairedWorldReady &&
            ctx.worldToken == world_ && ctx.loadId == load_ &&
            ctx.queryInventoryRoot && ctx.queryInventoryRoot(hand_, canonical) &&
            memcmp(canonical, rootCanonical_, sizeof(rootCanonical_)) == 0;
    }
    bool requireRootBinding(const ScenarioContext& ctx) {
        if (rootBindingCurrent(ctx)) return true;
        fail("pinned_inventory_root_binding_lost_or_changed");
        return false;
    }
    bool fail(const char* reason) {
        failed_ = true; passed_ = false;
        closeLifeEvents();
        char b[160]; _snprintf(b, sizeof(b)-1, "CRIT LOCK FAIL reason=%s", reason);
        b[sizeof(b)-1] = '\0'; coop::logLine(b); return true;
    }
    bool preparePick(const ScenarioContext& ctx, Character* actor) {
        unsigned int parent[5];
        return engine::prepareNativeLockpickFixture(ctx.gw, actor, hand_, parent, true) &&
            memcmp(parent, parentHand_, sizeof(parentHand_)) == 0;
    }
    void enter(const ScenarioContext& ctx, Stage stage) { stage_ = stage; stageAt_ = ctx.elapsedMs; }
    void observe(const ScenarioContext& ctx, int epoch) { epoch_ = epoch; epochAt_ = ctx.elapsedMs; }
    int expectedLock() const { return epoch_ == 0 || epoch_ == 2 ? 1 : 0; }
    unsigned long minimumHold(int epoch) const { return epoch == 0 ? 3000 : (epoch == 2 ? 5000 : 10000); }
    const char* phaseName() const {
        switch (stage_) {
        case Setup: return "setup"; case Initial: return "initial"; case Pick1: return "pick1";
        case Hold1: return "hold1"; case Relock: return "relock";
        case RelockHold: return "relocked"; case Pick2: return "pick2"; default: return "final";
        }
    }
    bool action(const ScenarioContext& ctx, const char* kind, bool ok) {
        if (!requireRootBinding(ctx)) return false;
        char b[320]; _snprintf(b, sizeof(b)-1,
            "CRIT LOCK ACTION host=1 t=%lu sampleMs=%I64u kind=%s ok=%d "
            "target=%u.%u.%u.%u.%u actor=%u.%u.%u.%u.%u owner=0",
            ctx.elapsedMs, GetTickCount64(), kind, ok ? 1 : 0,
            hand_[0], hand_[1], hand_[2], hand_[3], hand_[4],
            actorHand_[0], actorHand_[1], actorHand_[2], actorHand_[3], actorHand_[4]);
        b[sizeof(b)-1] = '\0'; coop::logLine(b);
        return true;
    }
    void latchActor(const ScenarioContext& ctx) {
        if (haveActor_ || !ctx.queryClaimedActor) return;
        EntityState squad[64];
        unsigned int n = engine::captureSquad(ctx.gw, false, squad, 64);
        int idx = tabLeaderIdx(squad, n, 0);
        unsigned int candidate[5], canonical[5]; u32 owner = 0;
        if (idx < 0) return;
        handFromEntity(squad[idx], candidate);
        if (ctx.queryClaimedActor(candidate, &owner, canonical) && owner == 0) {
            memcpy(actorHand_, candidate, sizeof(actorHand_));
            memcpy(actorCanonical_, canonical, sizeof(actorCanonical_));
            haveActor_ = true;
        }
    }
    void pickChest(const ScenarioContext& ctx) {
        engine::ContRead rows[64];
        unsigned int n = engine::enumContainersNear(ctx.gw, 400.0f, rows, 64);
        int best = -1;
        for (unsigned int i = 0; i < n; ++i) {
            if ((rows[i].classType != 2 && rows[i].classType != 3) || !rows[i].complete) continue;
            engine::DoorRead lock;
            if (!engine::readDoorByHand(rows[i].hand, &lock) || !lock.hasLock) continue;
            if (best < 0 || rows[i].x < rows[best].x ||
                (rows[i].x == rows[best].x && rows[i].z < rows[best].z) ||
                (rows[i].x == rows[best].x && rows[i].z == rows[best].z && rows[i].y < rows[best].y))
                best = (int)i;
        }
        if (best >= 0) { memcpy(hand_, rows[best].hand, sizeof(hand_)); have_ = true; }
    }
    bool have_, rootBound_, seeded_, unlocked_, relocked_, finalUnlock_;
    bool firstOrder_, secondOrder_, firstActive_, secondActive_;
    unsigned int hand_[5], rootCanonical_[5];
    bool haveActor_, prepared_, fixtureReady_, secondPrepared_;
    float skill_;
    unsigned int actorHand_[5], actorCanonical_[5], parentHand_[5];
    Stage stage_;
    int epoch_;
    unsigned long stageAt_, epochAt_;
    bool haveTick_;
    unsigned long lastTickMs_;
    u64 world_;
    u32 load_;
    bool failed_;
};

// deed_probe (protocol 54 phase 0, probe tier; deedSync forced OFF) /
// deed_sync (probe=false, full tier; deedSync ON). Buying a house or shop runs
// entirely inside the local engine (Building::buyMeCallback: cats debited,
// setFaction, Ownerships::addOwnedObject) and touches nothing that crosses - so
// the buyer owns the building and the partner still sees it for sale. The
// probe's DESIGN questions:
//   * do BAKED building hands intersect across clients (the DEEDNEAR census
//     rows answer it; the door precedent says yes and the wire identity rides
//     on it)?
//   * does the pure STATE write - setFaction + addOwnedObject, no buy path -
//     make the engine treat the building as player-owned (owned 0->1) and drop
//     it out of the for-sale set? DEEDWRITE carries before/after for both.
//   * is isForSale settable or derived from the owning faction? If DEEDWRITE
//     shows forSale flipping 1->0 with no explicit write, it is derived and
//     never needs to go on the wire.
//   * does the WALLET stay put across the state write (the double-charge
//     guard: applying a peer's deed must never re-spend, because
//     publishMoneyPool samples the wallet and would re-publish the deduction)?
//   * negative control: with the hatch off, nothing crosses.
// Script: BOTH sides snapshot the nearby-building census at t=8s - BEFORE any
// deed can cross - sort it by (serial, index) and pick the first NOT-owned
// building; host takes candidate 0, join takes candidate 1, so the two claims
// are distinct and the pick cannot be perturbed by the wire. Host claims at
// t=12s, join at t=24s, both via writeDeedByHand(owned=1). 1 Hz census of the
// owned SET plus nearby buildings plus the wallet on both sides to run end.
// Both tiers gate the LOCAL legs only (picked + write ok + still owned at run
// end + wallet unmoved by our own write); crossing is the sync oracle's job.
class DeedProbeScenario : public TimedScenario {
public:
    explicit DeedProbeScenario(bool probe)
        : TimedScenario(probe ? "deed_probe" : "deed_sync", /*evidenceMs=*/1000),
          probe_(probe), picked_(false), pickOk_(false), wrote_(false),
          writeOk_(false), walletMoved_(false), censusLogged_(0),
          lastWallet_(-1), lastOwnedN_(0) {
        memset(sentinelHand_, 0, sizeof(sentinelHand_));
    }

    virtual void onStart(const ScenarioContext& ctx) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "SCENARIO DEEDPROBE start host=%d probe=%d",
                  ctx.isHost ? 1 : 0, probe_ ? 1 : 0);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (!picked_ && ctx.elapsedMs >= PICK_AT_MS) {
            picked_ = true;
            doPick(ctx);
        }
        if (evidenceDue(ctx.elapsedMs))
            logCensus(ctx);
        unsigned long writeAt = ctx.isHost ? HOST_WRITE_AT_MS : JOIN_WRITE_AT_MS;
        if (picked_ && pickOk_ && !wrote_ && ctx.elapsedMs >= writeAt) {
            wrote_ = true;
            doClaim(ctx);
        }
        if (ctx.elapsedMs >= DURATION_MS) {
            engine::DeedRead fin;
            int owned = -1;
            if (pickOk_ && engine::readDeedByHand(ctx.gw, sentinelHand_, &fin))
                owned = fin.owned;
            passed_ = pickOk_ && writeOk_ && owned == 1 &&
                      censusLogged_ > 0 && !walletMoved_;
            char b[240];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO DEEDRESULT who=%s pick=%d write=%d owned=%d "
                      "ownedN=%u wallet=%d walletMoved=%d pass=%d "
                      "hand=%u.%u.%u.%u.%u",
                      ctx.isHost ? "host" : "join", pickOk_ ? 1 : 0,
                      writeOk_ ? 1 : 0, owned, lastOwnedN_, lastWallet_,
                      walletMoved_ ? 1 : 0, passed_ ? 1 : 0,
                      sentinelHand_[0], sentinelHand_[1], sentinelHand_[2],
                      sentinelHand_[3], sentinelHand_[4]);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            return true;
        }
        return false;
    }

private:
    // 1 Hz evidence: the owned SET (the publisher's own sample - radius
    // independent), the nearby-building census (hand-intersection evidence and
    // the peer-side "did the deed land" witness), and the wallet.
    void logCensus(const ScenarioContext& ctx) {
        int money = -1;
        engine::readPlayerWallet(ctx.gw, &money);
        lastWallet_ = money;

        engine::DeedRead ownedRows[MAX_ROWS];
        unsigned int no = engine::enumOwnedBuildings(ctx.gw, ownedRows, MAX_ROWS);
        lastOwnedN_ = no;
        engine::DeedRead nearRows[MAX_ROWS]; // NOT "near" - MSVC keyword
        unsigned int nn = engine::enumBuildingsNear(ctx.gw, (float)CENSUS_RADIUS,
                                                    nearRows, MAX_ROWS);
        unsigned int forSale = 0;
        for (unsigned int i = 0; i < nn; ++i)
            if (nearRows[i].forSale == 1) ++forSale;

        char c[144];
        _snprintf(c, sizeof(c) - 1,
                  "SCENARIO DEEDCOUNT who=%s owned=%u near=%u forSale=%u "
                  "wallet=%d t=%lu",
                  ctx.isHost ? "host" : "join", no, nn, forSale, money,
                  ctx.elapsedMs);
        c[sizeof(c) - 1] = '\0'; coop::logLine(c);

        // The owned set logs in FULL and uncapped: it is the witness for "did
        // the peer's deed land here", so a cap that hid the one row under test
        // would make the oracle unable to see a crossing. It is also tiny (the
        // buildings a party owns), unlike the nearby census.
        for (unsigned int i = 0; i < no; ++i)
            logRow("DEED", ownedRows[i], ctx.elapsedMs);
        // The nearby census IS capped, so log a deterministic slice: sorted by
        // (serial, index) both clients pick the same subset, which is what
        // makes the cross-client hand-intersection count meaningful.
        unsigned int order[MAX_ROWS];
        sortByHand(nearRows, nn, order);
        for (unsigned int i = 0; i < nn && i < MAX_LOG_ROWS; ++i)
            logRow("DEEDNEAR", nearRows[order[i]], ctx.elapsedMs);
        ++censusLogged_;
    }

    // Selection sort of row indices by (serial, index) ascending - tiny n. The
    // deterministic cross-client order both the log slice and the pick use.
    static void sortByHand(const engine::DeedRead* rows, unsigned int n,
                           unsigned int* order) {
        for (unsigned int i = 0; i < n; ++i) order[i] = i;
        for (unsigned int i = 0; i + 1 < n; ++i)
            for (unsigned int j = i + 1; j < n; ++j) {
                const engine::DeedRead& a = rows[order[i]];
                const engine::DeedRead& b = rows[order[j]];
                if (b.hand[4] < a.hand[4] ||
                    (b.hand[4] == a.hand[4] && b.hand[3] < a.hand[3])) {
                    unsigned int t = order[i]; order[i] = order[j]; order[j] = t;
                }
            }
    }

    void logRow(const char* kind, const engine::DeedRead& r, unsigned long t) {
        char b[248];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO %s hand=%u.%u.%u.%u.%u owned=%d forSale=%d shop=%d "
                  "res=%d owner='%s' name='%s' pos=(%.0f,%.0f,%.0f) t=%lu",
                  kind, r.hand[0], r.hand[1], r.hand[2], r.hand[3], r.hand[4],
                  r.owned, r.forSale, r.shop, r.resolved, r.ownerSid, r.name,
                  r.x, r.y, r.z, t);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    // Deterministic cross-client pick from a snapshot taken BEFORE any deed can
    // have crossed: buildings sorted by (serial, index) ascending, filtered to
    // the ones the player does not already own, host takes the first and join
    // the second. Snapshotting early is what keeps the two sides agreeing - a
    // pick made after t=12s would see the host's claim on one side only.
    void doPick(const ScenarioContext& ctx) {
        engine::DeedRead rows[MAX_ROWS];
        unsigned int n = engine::enumBuildingsNear(ctx.gw, (float)CENSUS_RADIUS, rows,
                                                   MAX_ROWS);
        unsigned int sorted[MAX_ROWS];
        sortByHand(rows, n, sorted);
        unsigned int order[MAX_ROWS];
        unsigned int m = 0;
        for (unsigned int i = 0; i < n; ++i)
            if (rows[sorted[i]].owned == 0) order[m++] = sorted[i];
        unsigned int want = ctx.isHost ? 0u : 1u;
        const char* name = "";
        int forSale = -1, shop = -1;
        if (want < m) {
            const engine::DeedRead& p = rows[order[want]];
            memcpy(sentinelHand_, p.hand, sizeof(sentinelHand_));
            name = p.name; forSale = p.forSale; shop = p.shop;
            pickOk_ = true;
        }
        char b[224];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO DEEDPICK who=%s ok=%d cand=%u of=%u "
                  "hand=%u.%u.%u.%u.%u forSale=%d shop=%d name='%s' t=%lu",
                  ctx.isHost ? "host" : "join", pickOk_ ? 1 : 0, want, m,
                  sentinelHand_[0], sentinelHand_[1], sentinelHand_[2],
                  sentinelHand_[3], sentinelHand_[4], forSale, shop, name,
                  ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    // The claim: a pure state write, never buyMeCallback. wallet0/wallet1
    // bracket it because "the cats did not move" is the load-bearing property
    // the apply path must share with it.
    void doClaim(const ScenarioContext& ctx) {
        int before = -1, after = -1, saleBefore = -1, saleAfter = -1;
        int w0 = -1, w1 = -1, ok = 0;
        char ownerBefore[48]; ownerBefore[0] = '\0';
        char ownerAfter[48];  ownerAfter[0] = '\0';
        engine::readPlayerWallet(ctx.gw, &w0);
        engine::DeedRead cur;
        if (engine::readDeedByHand(ctx.gw, sentinelHand_, &cur)) {
            before = cur.owned; saleBefore = cur.forSale;
            strncpy(ownerBefore, cur.ownerSid, sizeof(ownerBefore) - 1);
            ownerBefore[sizeof(ownerBefore) - 1] = '\0';
        }
        engine::DeedRead post;
        ok = engine::writeDeedByHand(ctx.gw, sentinelHand_, /*wantOwned=*/1,
                                     /*ownerSid=*/"", &post) ? 1 : 0;
        if (ok) {
            after = post.owned; saleAfter = post.forSale;
            strncpy(ownerAfter, post.ownerSid, sizeof(ownerAfter) - 1);
            ownerAfter[sizeof(ownerAfter) - 1] = '\0';
        }
        engine::readPlayerWallet(ctx.gw, &w1);
        writeOk_ = (ok == 1) && (after == 1);
        if (w0 >= 0 && w1 >= 0 && w0 != w1) walletMoved_ = true;
        char b[248];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO DEEDWRITE who=%s hand=%u.%u.%u.%u.%u want=1 ok=%d "
                  "owned=%d->%d forSale=%d->%d owner='%s'->'%s' "
                  "wallet=%d->%d t=%lu",
                  ctx.isHost ? "host" : "join",
                  sentinelHand_[0], sentinelHand_[1], sentinelHand_[2],
                  sentinelHand_[3], sentinelHand_[4], ok, before, after,
                  saleBefore, saleAfter, ownerBefore, ownerAfter, w0, w1,
                  ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    static const unsigned long PICK_AT_MS       = 8000;
    static const unsigned long HOST_WRITE_AT_MS = 12000;
    static const unsigned long JOIN_WRITE_AT_MS = 24000;
    static const unsigned long DURATION_MS      = 45000;
    static const unsigned int  MAX_ROWS         = 64;
    static const unsigned int  MAX_LOG_ROWS     = 16;
    static const unsigned int  CENSUS_RADIUS    = 100; // the door-probe radius

    bool          probe_;
    bool          picked_;
    bool          pickOk_;
    bool          wrote_;
    bool          writeOk_;
    bool          walletMoved_;
    unsigned int  censusLogged_;
    int           lastWallet_;
    unsigned int  lastOwnedN_;
    unsigned int  sentinelHand_[5];
};

// build_probe (protocol 27 phase 0, probe tier; buildSync forced OFF) /
// build_sync (probe=false, full tier; sync ON). Player-PLACED buildings are
// runtime objects (host-only hands - the protocol-21 identity problem for
// structures): a building one player places does not exist at all for the
// other, and construction progress has no channel. The probe's DESIGN
// questions:
//   * does the raw createBuilding factory call succeed where the scenario
//     runs (the UI's placementVerification enforces town rules - does the
//     factory bypass them)? -> BUILDPLACE ok=0/1 answers it either way.
//   * is the minted site enumerable + readable by its local hand (census
//     shows it with progress<1), and do the hands DIFFER across clients
//     (expected: yes - runtime mint order; the wire must key by placer)?
//   * does setConstructionProgress work as the progress lever, and does the
//     engine self-complete at >= 1.0 (scaffold off natively)?
// Script: 1 Hz SITE census (construction sites within ~100m); host t=10s
// places a small template leader-relative (side -4), join t=22s (side +4 -
// distinct spots); each side then ramps its OWN site's progress +0.25 every
// 3 s until complete. The probe gates only that the script ran (a REFUSED
// placement is a finding, not a failure); the sync variant also requires
// the local place + ramp-to-complete to have worked.
class BuildProbeScenario : public TimedScenario {
public:
    explicit BuildProbeScenario(bool probe)
        : TimedScenario(probe ? "build_probe" : "build_sync", /*evidenceMs=*/1000),
          probe_(probe), censusLogged_(0),
          placed_(false), placeOk_(false), rampStep_(0), rampDoneOk_(false),
          nextRampMs_(0) {
        memset(ownHand_, 0, sizeof(ownHand_));
        ownSid_[0] = '\0';
    }

    virtual void onStart(const ScenarioContext& ctx) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "SCENARIO BUILDPROBE start host=%d",
                  ctx.isHost ? 1 : 0);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (evidenceDue(ctx.elapsedMs))
            logCensus(ctx);
        unsigned long placeAt = ctx.isHost ? HOST_PLACE_AT_MS : JOIN_PLACE_AT_MS;
        if (!placed_ && ctx.elapsedMs >= placeAt) {
            placed_ = true;
            doPlace(ctx);
        }
        // Ramp until complete; cap the steps so an unknown progress scale (a
        // probe finding, not a failure) keeps the log bounded.
        if (placeOk_ && !rampDoneOk_ && rampStep_ < MAX_RAMP_STEPS &&
            ctx.elapsedMs >= nextRampMs_)
            doRampStep(ctx);
        if (ctx.elapsedMs >= DURATION_MS) {
            passed_ = placed_ && (censusLogged_ > 0);
            // The gated variant requires the whole local leg to have worked
            // (the probe only requires the script to have run and logged).
            if (!probe_) passed_ = passed_ && placeOk_ && rampDoneOk_;
            return true;
        }
        return false;
    }

private:
    void logCensus(const ScenarioContext& ctx) {
        engine::BuildRead rows[MAX_SITES];
        unsigned int n = engine::enumSitesNear(ctx.gw, 100.0f, rows, MAX_SITES);
        char c[96];
        _snprintf(c, sizeof(c) - 1, "SCENARIO BUILDCOUNT n=%u t=%lu", n, ctx.elapsedMs);
        c[sizeof(c) - 1] = '\0'; coop::logLine(c);
        for (unsigned int i = 0; i < n && i < MAX_LOG_ROWS; ++i) {
            const engine::BuildRead& r = rows[i];
            char b[288];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO BUILDSITE hand=%u.%u.%u.%u.%u sid='%s' prog=%.3f "
                      "complete=%d name='%s' pos=(%.0f,%.0f,%.0f) t=%lu",
                      r.hand[0], r.hand[1], r.hand[2], r.hand[3], r.hand[4],
                      r.sid, r.progress, r.complete, r.name, r.x, r.y, r.z,
                      ctx.elapsedMs);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        if (n > 0) ++censusLogged_;
    }

    void doPlace(const ScenarioContext& ctx) {
        float x = 0, y = 0, z = 0, yaw = 0;
        // Distinct spots: host builds 8m ahead-left of the leader, join
        // ahead-right (both clients anchor on the same shared-save leader).
        int rc = engine::probePlaceBuilding(ctx.gw, 8.0f,
                                            ctx.isHost ? -4.0f : 4.0f,
                                            /*wantDoor*/false,
                                            ownHand_, ownSid_, sizeof(ownSid_),
                                            &x, &y, &z, &yaw);
        placeOk_ = (rc == 1) && (ownHand_[4] != 0 || ownHand_[3] != 0);
        if (placeOk_) nextRampMs_ = ctx.elapsedMs + RAMP_STEP_MS;
        char b[256];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO BUILDPLACE who=%s rc=%d ok=%d sid='%s' "
                  "hand=%u.%u.%u.%u.%u pos=(%.1f,%.1f,%.1f) yaw=%.2f t=%lu",
                  ctx.isHost ? "host" : "join", rc, placeOk_ ? 1 : 0, ownSid_,
                  ownHand_[0], ownHand_[1], ownHand_[2], ownHand_[3], ownHand_[4],
                  x, y, z, yaw, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doRampStep(const ScenarioContext& ctx) {
        ++rampStep_;
        nextRampMs_ = ctx.elapsedMs + RAMP_STEP_MS;
        float want = 0.25f * (float)rampStep_;
        if (want > 1.0f) want = 1.0f;
        engine::BuildRead post;
        int ok = engine::writeBuildProgressByHand(ownHand_, want,
                                                  want >= 1.0f, &post) ? 1 : 0;
        if (ok && post.complete) rampDoneOk_ = true;
        char b[192];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO BUILDPROG who=%s step=%u write=%.2f ok=%d prog=%.3f "
                  "complete=%d t=%lu",
                  ctx.isHost ? "host" : "join", rampStep_, want, ok,
                  post.progress, post.complete, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    static const unsigned long HOST_PLACE_AT_MS = 10000;
    static const unsigned long JOIN_PLACE_AT_MS = 22000;
    static const unsigned long RAMP_STEP_MS     = 3000;
    static const unsigned long DURATION_MS      = 45000;
    static const unsigned int  MAX_SITES        = 32;
    static const unsigned int  MAX_LOG_ROWS     = 8;
    static const unsigned int  MAX_RAMP_STEPS   = 8;

    bool          probe_;
    unsigned int  censusLogged_;
    bool          placed_;
    bool          placeOk_;
    unsigned int  rampStep_;
    bool          rampDoneOk_;
    unsigned long nextRampMs_;
    unsigned int  ownHand_[5];
    char          ownSid_[48];
};

// bdoor_probe (protocol 28 phase 0, probe tier; bdoorSync forced OFF, the
// protocol-27 mint channel deliberately ON) / bdoor_sync (probe=false, full
// tier; both ON). Doors on PLACED buildings have runtime hands, so the
// protocol-26 door channel skips them - one player opens their shack door,
// the other's proxy stays shut - and a dismantled/destroyed placed building
// leaves a ghost proxy on the peer. The probe's DESIGN questions:
//   * does a minted-then-completed building actually have DoorStuff
//     children, and is the parent->doors index order usable as the wire
//     identity (BDOOR census: parentHand + doorIndex per door)?
//   * does the polite openDoor/closeDoor lever work on a runtime door?
//   * does GameWorld::destroy cleanly remove a placed building locally, and
//     does the peer's proxy SURVIVE it (the ghost finding = the removal gap)?
// Script: place a SHACK (host t=8s side -4, join t=14s side +4), ramp
// progress +0.25/3s to self-complete, 1 Hz census of nearby doors with
// their parent link, toggle OWN shack's door #0 (host t=27s, join t=34s),
// host DESTROYS its shack t=42s; 55s duration. The probe gates the local
// legs only (place + >=1 door + toggle stuck + destroy worked); crossing
// is the sync oracle's job.
class BdoorProbeScenario : public TimedScenario {
public:
    explicit BdoorProbeScenario(bool probe)
        : TimedScenario(probe ? "bdoor_probe" : "bdoor_sync", /*evidenceMs=*/1000),
          probe_(probe), censusLogged_(0),
          placed_(false), placeOk_(false), rampStep_(0), rampDoneOk_(false),
          nextRampMs_(0), doorSeen_(false), toggled_(false), toggleOk_(false),
          destroyed_(false), destroyOk_(false) {
        memset(ownHand_, 0, sizeof(ownHand_));
        ownSid_[0] = '\0';
    }

    virtual void onStart(const ScenarioContext& ctx) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "SCENARIO BDOORPROBE start host=%d",
                  ctx.isHost ? 1 : 0);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (evidenceDue(ctx.elapsedMs))
            logCensus(ctx);
        unsigned long placeAt = ctx.isHost ? HOST_PLACE_AT_MS : JOIN_PLACE_AT_MS;
        if (!placed_ && ctx.elapsedMs >= placeAt) {
            placed_ = true;
            doPlace(ctx);
        }
        if (placeOk_ && !rampDoneOk_ && rampStep_ < MAX_RAMP_STEPS &&
            ctx.elapsedMs >= nextRampMs_)
            doRampStep(ctx);
        unsigned long toggleAt = ctx.isHost ? HOST_TOGGLE_AT_MS : JOIN_TOGGLE_AT_MS;
        if (!toggled_ && rampDoneOk_ && ctx.elapsedMs >= toggleAt) {
            toggled_ = true;
            doToggle(ctx);
        }
        if (ctx.isHost && !destroyed_ && ctx.elapsedMs >= DESTROY_AT_MS) {
            destroyed_ = true;
            doDestroy(ctx);
        }
        if (ctx.elapsedMs >= DURATION_MS) {
            passed_ = placed_ && (censusLogged_ > 0);
            // Both tiers require the full local leg: shack placed + completed,
            // it minted at least one door, the toggle stuck, and (host) the
            // destroy worked. The probe measures what CROSSES; the local
            // levers must work in both arms or the A/B proves nothing.
            passed_ = passed_ && placeOk_ && rampDoneOk_ && doorSeen_ && toggleOk_;
            if (ctx.isHost) passed_ = passed_ && destroyOk_;
            return true;
        }
        return false;
    }

private:
    void logCensus(const ScenarioContext& ctx) {
        engine::DoorRead rows[MAX_DOORS];
        unsigned int n = engine::enumDoorsNear(ctx.gw, 100.0f, rows, MAX_DOORS, true);
        char c[96];
        _snprintf(c, sizeof(c) - 1, "SCENARIO BDOORCOUNT n=%u t=%lu", n, ctx.elapsedMs);
        c[sizeof(c) - 1] = '\0'; coop::logLine(c);
        for (unsigned int i = 0; i < n && i < MAX_LOG_ROWS; ++i) {
            const engine::DoorRead& r = rows[i];
            char b[288];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO BDOOR bhand=%u.%u.%u.%u.%u idx=%d hand=%u.%u.%u.%u.%u "
                      "open=%d locked=%d state=%d name='%s' t=%lu",
                      r.parentHand[0], r.parentHand[1], r.parentHand[2],
                      r.parentHand[3], r.parentHand[4], r.doorIndex,
                      r.hand[0], r.hand[1], r.hand[2], r.hand[3], r.hand[4],
                      r.open, r.locked, r.state, r.name, ctx.elapsedMs);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        if (n > 0) ++censusLogged_;
    }

    void doPlace(const ScenarioContext& ctx) {
        float x = 0, y = 0, z = 0, yaw = 0;
        int rc = engine::probePlaceBuilding(ctx.gw, 10.0f,
                                            ctx.isHost ? -5.0f : 5.0f,
                                            /*wantDoor*/true,
                                            ownHand_, ownSid_, sizeof(ownSid_),
                                            &x, &y, &z, &yaw);
        placeOk_ = (rc == 1) && (ownHand_[4] != 0 || ownHand_[3] != 0);
        if (placeOk_) nextRampMs_ = ctx.elapsedMs + RAMP_STEP_MS;
        char b[256];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO BUILDPLACE who=%s rc=%d ok=%d sid='%s' "
                  "hand=%u.%u.%u.%u.%u pos=(%.1f,%.1f,%.1f) yaw=%.2f t=%lu",
                  ctx.isHost ? "host" : "join", rc, placeOk_ ? 1 : 0, ownSid_,
                  ownHand_[0], ownHand_[1], ownHand_[2], ownHand_[3], ownHand_[4],
                  x, y, z, yaw, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doRampStep(const ScenarioContext& ctx) {
        ++rampStep_;
        nextRampMs_ = ctx.elapsedMs + RAMP_STEP_MS;
        float want = 0.25f * (float)rampStep_;
        if (want > 1.0f) want = 1.0f;
        engine::BuildRead post;
        int ok = engine::writeBuildProgressByHand(ownHand_, want,
                                                  want >= 1.0f, &post) ? 1 : 0;
        if (ok && post.complete) rampDoneOk_ = true;
        char b[192];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO BUILDPROG who=%s step=%u write=%.2f ok=%d prog=%.3f "
                  "complete=%d t=%lu",
                  ctx.isHost ? "host" : "join", rampStep_, want, ok,
                  post.progress, post.complete, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doToggle(const ScenarioContext& ctx) {
        int ok = 0, before = -1, after = -1, want = -1;
        engine::DoorRead cur;
        if (engine::readDoorOfBuilding(ownHand_, 0, &cur)) {
            doorSeen_ = true;
            before = cur.open;
            want = cur.open ? 0 : 1; // toggle
            engine::DoorRead post;
            ok = engine::writeDoorByHand(cur.hand, want, /*lock untouched*/ -1,
                                         &post) ? 1 : 0;
            after = post.open;
        }
        toggleOk_ = (ok == 1) && (after == want);
        char b[224];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO BDOORWRITE who=%s bhand=%u.%u.%u.%u.%u idx=0 want=%d "
                  "ok=%d before=%d after=%d t=%lu",
                  ctx.isHost ? "host" : "join",
                  ownHand_[0], ownHand_[1], ownHand_[2], ownHand_[3], ownHand_[4],
                  want, ok, before, after, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doDestroy(const ScenarioContext& ctx) {
        destroyOk_ = placeOk_ && engine::destroyBuildingByHand(ctx.gw, ownHand_);
        // The programmatic destroy never passes the dismantle notification;
        // queue the removal edge manually so the sync arm streams it.
        if (destroyOk_) engine::queueRemoveEdge(ownHand_);
        engine::BuildRead post;
        int stillThere = engine::readBuildingByHand(ownHand_, &post) ? 1 : 0;
        char b[192];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO BDESTROY who=%s hand=%u.%u.%u.%u.%u ok=%d "
                  "stillResolves=%d t=%lu",
                  ctx.isHost ? "host" : "join",
                  ownHand_[0], ownHand_[1], ownHand_[2], ownHand_[3], ownHand_[4],
                  destroyOk_ ? 1 : 0, stillThere, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    static const unsigned long HOST_PLACE_AT_MS  = 8000;
    static const unsigned long JOIN_PLACE_AT_MS  = 14000;
    static const unsigned long RAMP_STEP_MS      = 3000;
    static const unsigned long HOST_TOGGLE_AT_MS = 27000;
    static const unsigned long JOIN_TOGGLE_AT_MS = 34000;
    static const unsigned long DESTROY_AT_MS     = 42000;
    static const unsigned long DURATION_MS       = 55000;
    static const unsigned int  MAX_DOORS         = 64;
    static const unsigned int  MAX_LOG_ROWS      = 10;
    static const unsigned int  MAX_RAMP_STEPS    = 8;

    bool          probe_;
    unsigned int  censusLogged_;
    bool          placed_;
    bool          placeOk_;
    unsigned int  rampStep_;
    bool          rampDoneOk_;
    unsigned long nextRampMs_;
    bool          doorSeen_;
    bool          toggled_;
    bool          toggleOk_;
    bool          destroyed_;
    bool          destroyOk_;
    unsigned int  ownHand_[5];
    char          ownSid_[48];
};

// prod_probe (protocol 33 phase 0, probe tier; prodSync forced OFF, the
// protocol-27 mint channel deliberately ON so host-placed machines exist on
// both sides) / prod_sync (probe=false, full tier; prodSync ON). Production
// machines, power and farm growth simulate per-client: an ore drill,
// generator, crafting bench or farm ticks independently on each engine, so
// stored output, fuel, power state and crop growth silently fork. The
// probe's DESIGN questions:
//   * machine census: do machine-class buildings near the interest centers
//     enumerate on both clients, with matching hands for BAKED ones (the
//     PROD rows answer by intersection)?
//   * divergence baseline: the host drives operate() on its bench 1 Hz for
//     30 s - do the output/input amounts move on the operating side only
//     (the "gap is real" evidence)?
//   * do the write levers stick - setProductionItem (native), a direct
//     ConsumptionItem::amount write (does update() clamp it next tick?),
//     switchPowerOn (does the power bit persist)?
//   * research evidence: census logs getTechLevel() per research bench and
//     the host drives operate() on one if present - where does progress
//     live (follow-up spike input; no wire commitment here)?
// Script: HOST places a generator (t=8s, side -6) + crafting bench (t=8s,
// side -2) leader-relative and ramps both complete (+0.5/3s via the
// protocol-27 setter, minting proxies on the join when buildSync is on);
// 1 Hz machine census on BOTH sides; host operates the bench 1 Hz
// t=20..50s (and a baked research bench 1 Hz t=30..40s when the census
// found one); power OFF t=52s / ON t=56s on the generator; native
// setProductionItem +2.5 t=58s; direct amount +1.0 t=61s; 70s duration.
// Both tiers gate the local legs only (place + ramp + census + power write
// + setItem write applied); crossing/convergence is the sync oracle's job.
class ProdProbeScenario : public TimedScenario {
public:
    explicit ProdProbeScenario(bool probe)
        : TimedScenario(probe ? "prod_probe" : "prod_sync", /*evidenceMs=*/1000),
          probe_(probe), censusLogged_(0),
          placed_(false), placeGenOk_(false), placeBenchOk_(false),
          rampStep_(0), rampGenDone_(false), rampBenchDone_(false),
          nextRampMs_(0), nextOpMs_(0), opCount_(0), nextResearchMs_(0),
          researchOps_(0), powerOffDone_(false), powerOnDone_(false),
          powerWriteOk_(false), setItemDone_(false), setItemOk_(false),
          directDone_(false), researchSeen_(false) {
        memset(genHand_, 0, sizeof(genHand_));
        memset(benchHand_, 0, sizeof(benchHand_));
        memset(researchHand_, 0, sizeof(researchHand_));
        genSid_[0] = '\0'; benchSid_[0] = '\0';
    }

    virtual void onStart(const ScenarioContext& ctx) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "SCENARIO PRODPROBE start host=%d",
                  ctx.isHost ? 1 : 0);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (evidenceDue(ctx.elapsedMs))
            logCensus(ctx);
        if (ctx.isHost) {
            if (!placed_ && ctx.elapsedMs >= PLACE_AT_MS) {
                placed_ = true;
                doPlace(ctx);
            }
            if ((placeGenOk_ || placeBenchOk_) &&
                !(rampGenDone_ && rampBenchDone_) &&
                rampStep_ < MAX_RAMP_STEPS && ctx.elapsedMs >= nextRampMs_)
                doRampStep(ctx);
            if (benchLive() && ctx.elapsedMs >= OP_START_MS &&
                ctx.elapsedMs < OP_END_MS && ctx.elapsedMs >= nextOpMs_)
                doOperate(ctx);
            if (researchSeen_ && ctx.elapsedMs >= RESEARCH_START_MS &&
                ctx.elapsedMs < RESEARCH_END_MS &&
                ctx.elapsedMs >= nextResearchMs_)
                doResearchOp(ctx);
            if (genLive() && !powerOffDone_ && ctx.elapsedMs >= POWER_OFF_AT_MS) {
                powerOffDone_ = true;
                doPowerWrite(ctx, 0);
            }
            if (genLive() && powerOffDone_ && !powerOnDone_ &&
                ctx.elapsedMs >= POWER_ON_AT_MS) {
                powerOnDone_ = true;
                doPowerWrite(ctx, 1);
            }
            if (benchLive() && !setItemDone_ && ctx.elapsedMs >= SETITEM_AT_MS) {
                setItemDone_ = true;
                doOutputWrite(ctx, /*useSetItem*/true, 2.5f);
            }
            if (benchLive() && !directDone_ && ctx.elapsedMs >= DIRECT_AT_MS) {
                directDone_ = true;
                doOutputWrite(ctx, /*useSetItem*/false, 1.0f);
            }
        }
        if (ctx.elapsedMs >= DURATION_MS) {
            passed_ = (censusLogged_ > 0);
            if (ctx.isHost) {
                // Local legs on the driving side: both machines placed and
                // completed, the power toggle applied, the native output
                // write landed, and the operate loop ran. What CROSSED (or
                // measurably didn't) is the oracle's gate.
                passed_ = passed_ && placeGenOk_ && placeBenchOk_ &&
                          rampGenDone_ && rampBenchDone_ &&
                          powerWriteOk_ && setItemOk_ && opCount_ > 0;
            }
            return true;
        }
        return false;
    }

private:
    bool genLive() const   { return placeGenOk_ && rampGenDone_; }
    bool benchLive() const { return placeBenchOk_ && rampBenchDone_; }

    void logCensus(const ScenarioContext& ctx) {
        engine::ProdRead rows[MAX_MACHINES];
        unsigned int n = engine::enumMachinesNear(ctx.gw, 100.0f, rows, MAX_MACHINES);
        char c[96];
        _snprintf(c, sizeof(c) - 1, "SCENARIO PRODCOUNT n=%u t=%lu", n, ctx.elapsedMs);
        c[sizeof(c) - 1] = '\0'; coop::logLine(c);
        for (unsigned int i = 0; i < n && i < MAX_LOG_ROWS; ++i) {
            const engine::ProdRead& r = rows[i];
            char b[448];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO PROD hand=%u.%u.%u.%u.%u class=%d power=%d "
                      "pwrOut=%.1f state=%d mine=%.2f out='%s' outAmt=%.3f "
                      "outCap=%d in0='%s' in0Amt=%.3f in1='%s' in1Amt=%.3f "
                      "tech=%d grown=%.3f died=%.3f harv=%d sid='%s' name='%s' t=%lu",
                      r.hand[0], r.hand[1], r.hand[2], r.hand[3], r.hand[4],
                      r.classType, r.powerOn, r.powerOutput, r.productionState,
                      r.miningLevel, r.outSid, r.outAmount, r.outCap,
                      r.inSid[0], r.inAmount[0], r.inSid[1], r.inAmount[1],
                      r.techLevel, r.grown, r.died, r.harvested,
                      r.sid, r.name, ctx.elapsedMs);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            // Research evidence subject: first BAKED research bench seen
            // (host drives operate() on it during the research window).
            if (!researchSeen_ && r.classType == 5 /*BCTYPE_RESEARCH*/) {
                researchSeen_ = true;
                memcpy(researchHand_, r.hand, sizeof(researchHand_));
            }
        }
        if (n > 0) ++censusLogged_;
    }

    void doPlace(const ScenarioContext& ctx) {
        int rcG = engine::probePlaceMachine(ctx.gw, 10.0f, -6.0f, /*kind*/0,
                                            genHand_, genSid_, sizeof(genSid_));
        placeGenOk_ = (rcG == 1) && (genHand_[4] != 0 || genHand_[3] != 0);
        int rcB = engine::probePlaceMachine(ctx.gw, 10.0f, -2.0f, /*kind*/1,
                                            benchHand_, benchSid_, sizeof(benchSid_));
        placeBenchOk_ = (rcB == 1) && (benchHand_[4] != 0 || benchHand_[3] != 0);
        if (placeGenOk_ || placeBenchOk_) nextRampMs_ = ctx.elapsedMs + RAMP_STEP_MS;
        char b[320];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO PRODPLACE who=%s genRc=%d genOk=%d genSid='%s' "
                  "genHand=%u.%u.%u.%u.%u benchRc=%d benchOk=%d benchSid='%s' "
                  "benchHand=%u.%u.%u.%u.%u t=%lu",
                  ctx.isHost ? "host" : "join", rcG, placeGenOk_ ? 1 : 0, genSid_,
                  genHand_[0], genHand_[1], genHand_[2], genHand_[3], genHand_[4],
                  rcB, placeBenchOk_ ? 1 : 0, benchSid_,
                  benchHand_[0], benchHand_[1], benchHand_[2], benchHand_[3],
                  benchHand_[4], ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doRampStep(const ScenarioContext& ctx) {
        ++rampStep_;
        nextRampMs_ = ctx.elapsedMs + RAMP_STEP_MS;
        float want = 0.5f * (float)rampStep_;
        if (want > 1.0f) want = 1.0f;
        engine::BuildRead post;
        if (placeGenOk_ && !rampGenDone_) {
            if (engine::writeBuildProgressByHand(genHand_, want, want >= 1.0f, &post) &&
                post.complete) rampGenDone_ = true;
        }
        if (placeBenchOk_ && !rampBenchDone_) {
            if (engine::writeBuildProgressByHand(benchHand_, want, want >= 1.0f, &post) &&
                post.complete) rampBenchDone_ = true;
        }
        char b[160];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO PRODRAMP who=%s step=%u write=%.2f genDone=%d "
                  "benchDone=%d t=%lu",
                  ctx.isHost ? "host" : "join", rampStep_, want,
                  rampGenDone_ ? 1 : 0, rampBenchDone_ ? 1 : 0, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doOperate(const ScenarioContext& ctx) {
        nextOpMs_ = ctx.elapsedMs + OP_PERIOD_MS;
        int ok = engine::operateMachineByHand(ctx.gw, benchHand_, 1.0f) ? 1 : 0;
        ++opCount_;
        // Log every 5th op (plus the first) with the post-read state - the
        // 1 Hz census already carries the series; this pins op->state pairs.
        if (opCount_ == 1 || (opCount_ % 5) == 0) {
            engine::ProdRead post;
            bool have = engine::readMachineByHand(benchHand_, &post);
            char b[224];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO PRODOP who=%s kind=bench n=%u ok=%d state=%d "
                      "outAmt=%.3f in0Amt=%.3f t=%lu",
                      ctx.isHost ? "host" : "join", opCount_, ok,
                      have ? post.productionState : -1,
                      have ? post.outAmount : -1.0f,
                      have ? post.inAmount[0] : -1.0f, ctx.elapsedMs);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
    }

    void doResearchOp(const ScenarioContext& ctx) {
        nextResearchMs_ = ctx.elapsedMs + OP_PERIOD_MS;
        int ok = engine::operateMachineByHand(ctx.gw, researchHand_, 1.0f) ? 1 : 0;
        ++researchOps_;
        engine::ProdRead post;
        bool have = engine::readMachineByHand(researchHand_, &post);
        char b[192];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO RESEARCH who=%s n=%u ok=%d tech=%d power=%d t=%lu",
                  ctx.isHost ? "host" : "join", researchOps_, ok,
                  have ? post.techLevel : -1, have ? post.powerOn : -1,
                  ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doPowerWrite(const ScenarioContext& ctx, int want) {
        engine::ProdRead before, after;
        int haveBefore = engine::readMachineByHand(genHand_, &before) ? 1 : 0;
        int ok = engine::writeMachineByHand(genHand_, want, /*outAmount*/-1.0f,
                                            /*useSetItem*/false, /*in*/0,
                                            /*farm*/0, &after) ? 1 : 0;
        if (ok && after.powerOn == want) powerWriteOk_ = true;
        char b[224];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO PRODWRITE who=%s kind=power want=%d ok=%d before=%d "
                  "after=%d pwrOut=%.1f t=%lu",
                  ctx.isHost ? "host" : "join", want, ok,
                  haveBefore ? before.powerOn : -1, after.powerOn,
                  after.powerOutput, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doOutputWrite(const ScenarioContext& ctx, bool useSetItem, float delta) {
        engine::ProdRead before, after;
        int haveBefore = engine::readMachineByHand(benchHand_, &before) ? 1 : 0;
        float base = (haveBefore && before.outAmount >= 0.0f) ? before.outAmount : 0.0f;
        float want = base + delta;
        int ok = engine::writeMachineByHand(benchHand_, /*power*/-1, want,
                                            useSetItem, /*in*/0, /*farm*/0,
                                            &after) ? 1 : 0;
        // The native lever must land; the direct write's next-tick fate
        // (clamped or kept) is a census finding either way.
        if (useSetItem && ok && after.outAmount >= 0.0f) setItemOk_ = true;
        char b[256];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO PRODWRITE who=%s kind=%s want=%.3f ok=%d "
                  "before=%.3f after=%.3f out='%s' t=%lu",
                  ctx.isHost ? "host" : "join",
                  useSetItem ? "setitem" : "direct", want, ok,
                  haveBefore ? before.outAmount : -1.0f, after.outAmount,
                  after.outSid, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    static const unsigned long PLACE_AT_MS       = 8000;
    static const unsigned long RAMP_STEP_MS      = 3000;
    static const unsigned long OP_START_MS       = 20000;
    static const unsigned long OP_END_MS         = 50000;
    static const unsigned long OP_PERIOD_MS      = 1000;
    static const unsigned long RESEARCH_START_MS = 30000;
    static const unsigned long RESEARCH_END_MS   = 40000;
    static const unsigned long POWER_OFF_AT_MS   = 52000;
    static const unsigned long POWER_ON_AT_MS    = 56000;
    static const unsigned long SETITEM_AT_MS     = 58000;
    static const unsigned long DIRECT_AT_MS      = 61000;
    static const unsigned long DURATION_MS       = 70000;
    static const unsigned int  MAX_MACHINES      = 32;
    static const unsigned int  MAX_LOG_ROWS      = 10;
    static const unsigned int  MAX_RAMP_STEPS    = 8;

    bool          probe_;
    unsigned int  censusLogged_;
    bool          placed_;
    bool          placeGenOk_;
    bool          placeBenchOk_;
    unsigned int  rampStep_;
    bool          rampGenDone_;
    bool          rampBenchDone_;
    unsigned long nextRampMs_;
    unsigned long nextOpMs_;
    unsigned int  opCount_;
    unsigned long nextResearchMs_;
    unsigned int  researchOps_;
    bool          powerOffDone_;
    bool          powerOnDone_;
    bool          powerWriteOk_;
    bool          setItemDone_;
    bool          setItemOk_;
    bool          directDone_;
    bool          researchSeen_;
    unsigned int  genHand_[5];
    unsigned int  benchHand_[5];
    unsigned int  researchHand_[5];
    char          genSid_[48];
    char          benchSid_[48];
};

// research_probe (protocol 38 phase 0, probe tier; researchSync forced OFF) /
// research_sync (probe=false, full tier; researchSync ON). The tech tree is
// per-client (spike 401: PlayerInterface::technology never crosses), so a tech
// the host researches stays un-known on the join forever. The probe's DESIGN
// questions:
//   * shared subject: do both clients independently pick the SAME
//     not-known-researchable RESEARCH sid (the wire-key stability leg)?
//   * divergence baseline: after the host's startResearch flips its own
//     isKnown, does the join's stay 0 with the hatch OFF (the gap is real)?
//   * apply lever on the JOIN: does startResearch on the join's own store
//     flip isKnown AND stick (the exact call applyResearch makes)?
// Script: BOTH sides pick the deterministic subject at t=8s and log
// known/can 1 Hz; the HOST fires startResearch at t=10s; the JOIN (probe
// tier only) fires its own startResearch at t=25s - so join known=0 across
// t=10..24s is the divergence window, and known=1 after t=25s is the
// apply-lever proof. In the sync tier the join never self-starts: only
// PKT_RESEARCH can flip it (crossing gated by the oracle AND the join's
// local pass). 45s duration.
// Pass: host = picked + startResearch rc=1 + final known=1. Join =
// picked + final known=1 (probe: via its own lever; sync: via the wire) -
// probe additionally requires its self-start rc=1.
class ResearchProbeScenario : public TimedScenario {
public:
    explicit ResearchProbeScenario(bool probe)
        : TimedScenario(probe ? "research_probe" : "research_sync", /*evidenceMs=*/1000),
          probe_(probe), picked_(false),
          pickRc_(0), startDone_(false), startRc_(0), lastKnown_(-1),
          lastCan_(-1) {
        sid_[0] = '\0';
    }

    virtual void onStart(const ScenarioContext& ctx) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "SCENARIO RESEARCHPROBE start host=%d probe=%d",
                  ctx.isHost ? 1 : 0, probe_ ? 1 : 0);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (!picked_ && ctx.elapsedMs >= PICK_AT_MS) {
            picked_ = true;
            pickRc_ = engine::researchPickSubject(ctx.gw, sid_, sizeof(sid_));
            char b[160];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO RESEARCHPICK who=%s rc=%d sid='%s' t=%lu",
                      ctx.isHost ? "host" : "join", pickRc_, sid_, ctx.elapsedMs);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        if (picked_ && pickRc_ == 1 && evidenceDue(ctx.elapsedMs)) {
            engine::researchQueryBySid(ctx.gw, sid_, &lastKnown_, &lastCan_);
            char b[160];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO RESEARCH who=%s sid='%s' known=%d can=%d t=%lu",
                      ctx.isHost ? "host" : "join", sid_, lastKnown_, lastCan_,
                      ctx.elapsedMs);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        // The driving edge: host always; join only in the probe tier (the
        // apply-lever stickiness leg - in the sync tier the WIRE must do it).
        bool mayStart = ctx.isHost || probe_;
        unsigned long startAt = ctx.isHost ? HOST_START_MS : JOIN_START_MS;
        if (mayStart && picked_ && pickRc_ == 1 && !startDone_ &&
            ctx.elapsedMs >= startAt) {
            startDone_ = true;
            startRc_ = engine::researchStartBySid(ctx.gw, sid_);
            int k = -1, c = -1;
            engine::researchQueryBySid(ctx.gw, sid_, &k, &c);
            char b[160];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO RESEARCHSTART who=%s rc=%d sid='%s' known=%d t=%lu",
                      ctx.isHost ? "host" : "join", startRc_, sid_, k,
                      ctx.elapsedMs);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        if (ctx.elapsedMs >= DURATION_MS) {
            int k = -1, c = -1;
            if (picked_ && pickRc_ == 1)
                engine::researchQueryBySid(ctx.gw, sid_, &k, &c);
            bool localOk = picked_ && pickRc_ == 1 && k == 1;
            if (ctx.isHost || probe_) localOk = localOk && startRc_ == 1;
            passed_ = localOk;
            char b[192];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO RESEARCHRESULT who=%s pick=%d start=%d "
                      "known=%d pass=%d sid='%s'",
                      ctx.isHost ? "host" : "join", pickRc_, startRc_, k,
                      passed_ ? 1 : 0, sid_);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            return true;
        }
        return false;
    }

private:
    static const unsigned long PICK_AT_MS    = 8000;
    static const unsigned long HOST_START_MS = 10000;
    static const unsigned long JOIN_START_MS = 25000;
    static const unsigned long DURATION_MS   = 45000;

    bool          probe_;
    bool          picked_;
    int           pickRc_;
    bool          startDone_;
    int           startRc_;
    int           lastKnown_;
    int           lastCan_;
    char          sid_[48];
};

// store_probe (protocol 34 phase 0, probe tier; storeSync forced OFF, the
// protocol-27 mint channel deliberately ON so host-placed buildings exist on
// both sides) / store_sync (probe=false, full tier; storeSync ON). Storage
// chests and machine inventories hold whole ITEMS that fork per-client:
// protocol 33 syncs the production buffer FLOATS, but the crafted items land
// in the machine's Building inventory, and shared chests hold the base's
// real wealth - the container-inventory channel registers exactly ONE
// container (the leader) today. The probe's DESIGN questions:
//   * container census: do STORAGE + machine-class buildings enumerate with
//     readable inventories on both clients (the CONT rows answer, count/
//     qty/hash per row - the capacity evidence vs INV_ITEMS_MAX rides the
//     same rows)?
//   * write levers on a BUILDING container: does the createItem+tryAddItem
//     fabricate path land items INTO a placed chest (kind=add), does the
//     applyContainerContents reconcile REMOVE surplus from one (kind=recon)?
//   * divergence baseline: the host operates its bench 1 Hz - do whole
//     items accumulate in the bench CONTAINER on the operating side only
//     (the join's minted copy stays empty - the gap)?
//   * churn: after the host force-EMPTIES the bench container (kind=empty,
//     the reconcile-removal worst case), does the machine's own update()
//     immediately re-produce (the fight risk the settle window must bound)?
//     The remaining census ticks carry the answer.
//   * join-side minted-container fabricate: the JOIN adds into the chest
//     copy it minted (the first storage row that APPEARED mid-run) - the
//     apply half protocol 34 needs on translated keys (probe tier only).
// Script: HOST places a crafting bench (t=8s, side -2) + a general-storage
// chest (t=8s, side +2) leader-relative and ramps both complete (+0.5/3s,
// minting proxies on the join when buildSync is on); 1 Hz container census
// on BOTH sides; host adds 5 sentinel items into the chest t=22s; operates
// the bench 1 Hz t=24..54s; JOIN (probe only) adds 3 items into its minted
// chest copy t=40s; host reconciles the chest down to 2 sentinels t=58s
// (removal leg) and empties the bench container t=61s (churn leg); 70s.
// Both tiers gate the local legs only (place + ramp + census + add landed +
// recon removed + ops ran); crossing/convergence is the sync oracle's job.
class StoreProbeScenario : public TimedScenario {
public:
    explicit StoreProbeScenario(bool probe)
        : TimedScenario(probe ? "store_probe" : "store_sync", /*evidenceMs=*/1000),
          probe_(probe), censusLogged_(0),
          placed_(false), placeBenchOk_(false), placeChestOk_(false),
          rampStep_(0), rampBenchDone_(false), rampChestDone_(false),
          nextRampMs_(0), nextOpMs_(0), opCount_(0), addDone_(false),
          addOk_(false), joinAddDone_(false), reconDone_(false),
          reconOk_(false), emptyDone_(false), baseHandsCount_(0),
          baseHandsLatched_(false), joinChestSeen_(false) {
        memset(benchHand_, 0, sizeof(benchHand_));
        memset(chestHand_, 0, sizeof(chestHand_));
        memset(joinChestHand_, 0, sizeof(joinChestHand_));
        benchSid_[0] = '\0'; chestSid_[0] = '\0'; addSid_[0] = '\0';
    }

    virtual void onStart(const ScenarioContext& ctx) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "SCENARIO STOREPROBE start host=%d",
                  ctx.isHost ? 1 : 0);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    virtual bool onTick(const ScenarioContext& ctx) {
        if (evidenceDue(ctx.elapsedMs))
            logCensus(ctx);
        if (ctx.isHost) {
            if (!placed_ && ctx.elapsedMs >= PLACE_AT_MS) {
                placed_ = true;
                doPlace(ctx);
            }
            if ((placeBenchOk_ || placeChestOk_) &&
                !(rampBenchDone_ && rampChestDone_) &&
                rampStep_ < MAX_RAMP_STEPS && ctx.elapsedMs >= nextRampMs_)
                doRampStep(ctx);
            if (chestLive() && !addDone_ && ctx.elapsedMs >= ADD_AT_MS) {
                addDone_ = true;
                doAdd(ctx, chestHand_, "chest", SENTINEL_QTY);
            }
            if (benchLive() && ctx.elapsedMs >= OP_START_MS &&
                ctx.elapsedMs < OP_END_MS && ctx.elapsedMs >= nextOpMs_)
                doOperate(ctx);
            if (chestLive() && addOk_ && !reconDone_ &&
                ctx.elapsedMs >= RECON_AT_MS) {
                reconDone_ = true;
                doRecon(ctx);
            }
            if (benchLive() && !emptyDone_ && ctx.elapsedMs >= EMPTY_AT_MS) {
                emptyDone_ = true;
                doEmpty(ctx);
            }
        } else if (probe_) {
            // Probe tier only: fabricate into the MINTED chest copy (the
            // translated-key apply half). Skipped under store_sync, where a
            // join-side add would fight the host-authoritative reconcile.
            if (joinChestSeen_ && !joinAddDone_ && ctx.elapsedMs >= JOINADD_AT_MS) {
                joinAddDone_ = true;
                doAdd(ctx, joinChestHand_, "minted", 3);
            }
        }
        if (ctx.elapsedMs >= DURATION_MS) {
            passed_ = (censusLogged_ > 0);
            if (ctx.isHost) {
                // Local legs on the driving side: both buildings placed and
                // completed, the fabricate-into-chest landed, the reconcile
                // removal landed, and the operate loop ran. What CROSSED (or
                // measurably didn't) is the oracle's gate.
                passed_ = passed_ && placeBenchOk_ && placeChestOk_ &&
                          rampBenchDone_ && rampChestDone_ &&
                          addOk_ && reconOk_ && opCount_ > 0;
            }
            return true;
        }
        return false;
    }

private:
    bool benchLive() const { return placeBenchOk_ && rampBenchDone_; }
    bool chestLive() const { return placeChestOk_ && rampChestDone_; }

    static bool sameHand(const unsigned int a[5], const unsigned int b[5]) {
        return a[1] == b[1] && a[3] == b[3] && a[4] == b[4];
    }

    void logCensus(const ScenarioContext& ctx) {
        engine::ContRead rows[MAX_CONTAINERS];
        unsigned int n = engine::enumContainersNear(ctx.gw, 100.0f, rows,
                                                    MAX_CONTAINERS);
        char c[96];
        _snprintf(c, sizeof(c) - 1, "SCENARIO CONTCOUNT n=%u t=%lu", n, ctx.elapsedMs);
        c[sizeof(c) - 1] = '\0'; coop::logLine(c);
        for (unsigned int i = 0; i < n && i < MAX_LOG_ROWS; ++i) {
            const engine::ContRead& r = rows[i];
            char b[384];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO CONT hand=%u.%u.%u.%u.%u class=%d complete=%d "
                      "inv=%d n=%d qty=%d hash=%u first='%s' firstQty=%d "
                      "sid='%s' name='%s' t=%lu",
                      r.hand[0], r.hand[1], r.hand[2], r.hand[3], r.hand[4],
                      r.classType, r.complete, r.hasInv, r.nEntries, r.qtyTotal,
                      r.hash, r.firstSid, r.firstQty, r.sid, r.name,
                      ctx.elapsedMs);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        if (n > 0) ++censusLogged_;
        // JOIN: latch the minted chest = the first STORAGE row that was NOT
        // in the baseline census (host places at t=8s, so anything storage-
        // class appearing later is the mint; baked chests are there from
        // tick one).
        if (!ctx.isHost) {
            if (!baseHandsLatched_) {
                baseHandsLatched_ = true;
                for (unsigned int i = 0; i < n && baseHandsCount_ < MAX_BASE; ++i)
                    if (rows[i].classType == 3 /*BCTYPE_STORAGE*/)
                        memcpy(baseHands_[baseHandsCount_++], rows[i].hand,
                               sizeof(rows[i].hand));
            } else if (!joinChestSeen_) {
                for (unsigned int i = 0; i < n; ++i) {
                    if (rows[i].classType != 3 || !rows[i].complete ||
                        !rows[i].hasInv) continue;
                    bool known = false;
                    for (unsigned int k = 0; k < baseHandsCount_; ++k)
                        if (sameHand(baseHands_[k], rows[i].hand)) { known = true; break; }
                    if (known) continue;
                    memcpy(joinChestHand_, rows[i].hand, sizeof(joinChestHand_));
                    joinChestSeen_ = true;
                    char b[160];
                    _snprintf(b, sizeof(b) - 1,
                              "SCENARIO CONTMINT hand=%u.%u.%u.%u.%u sid='%s' t=%lu",
                              rows[i].hand[0], rows[i].hand[1], rows[i].hand[2],
                              rows[i].hand[3], rows[i].hand[4], rows[i].sid,
                              ctx.elapsedMs);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                    break;
                }
            }
        }
    }

    void doPlace(const ScenarioContext& ctx) {
        int rcB = engine::probePlaceMachine(ctx.gw, 10.0f, -2.0f, /*kind*/1,
                                            benchHand_, benchSid_, sizeof(benchSid_));
        placeBenchOk_ = (rcB == 1) && (benchHand_[4] != 0 || benchHand_[3] != 0);
        int rcC = engine::probePlaceMachine(ctx.gw, 10.0f, 2.0f, /*kind*/2,
                                            chestHand_, chestSid_, sizeof(chestSid_));
        placeChestOk_ = (rcC == 1) && (chestHand_[4] != 0 || chestHand_[3] != 0);
        if (placeBenchOk_ || placeChestOk_) nextRampMs_ = ctx.elapsedMs + RAMP_STEP_MS;
        char b[320];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO CONTPLACE who=%s benchRc=%d benchOk=%d benchSid='%s' "
                  "benchHand=%u.%u.%u.%u.%u chestRc=%d chestOk=%d chestSid='%s' "
                  "chestHand=%u.%u.%u.%u.%u t=%lu",
                  ctx.isHost ? "host" : "join", rcB, placeBenchOk_ ? 1 : 0,
                  benchSid_, benchHand_[0], benchHand_[1], benchHand_[2],
                  benchHand_[3], benchHand_[4], rcC, placeChestOk_ ? 1 : 0,
                  chestSid_, chestHand_[0], chestHand_[1], chestHand_[2],
                  chestHand_[3], chestHand_[4], ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doRampStep(const ScenarioContext& ctx) {
        ++rampStep_;
        nextRampMs_ = ctx.elapsedMs + RAMP_STEP_MS;
        float want = 0.5f * (float)rampStep_;
        if (want > 1.0f) want = 1.0f;
        engine::BuildRead post;
        if (placeBenchOk_ && !rampBenchDone_) {
            if (engine::writeBuildProgressByHand(benchHand_, want, want >= 1.0f, &post) &&
                post.complete) rampBenchDone_ = true;
        }
        if (placeChestOk_ && !rampChestDone_) {
            if (engine::writeBuildProgressByHand(chestHand_, want, want >= 1.0f, &post) &&
                post.complete) rampChestDone_ = true;
        }
        char b[160];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO CONTRAMP who=%s step=%u write=%.2f benchDone=%d "
                  "chestDone=%d t=%lu",
                  ctx.isHost ? "host" : "join", rampStep_, want,
                  rampBenchDone_ ? 1 : 0, rampChestDone_ ? 1 : 0, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doAdd(const ScenarioContext& ctx, const unsigned int tgt[5],
               const char* tag, int qty) {
        engine::ContRead before, after;
        int haveBefore = engine::readContainerByHand(tgt, &before) ? 1 : 0;
        char sid[48]; sid[0] = '\0';
        // Walks the common stackables until the (type-limited) storage
        // building accepts one - run-171231: a Fabric Chest refused the
        // fixed iron-plate sentinel outright.
        int got = engine::probeAddAnyToContainer(ctx.gw, tgt, qty, sid, sizeof(sid));
        int haveAfter = engine::readContainerByHand(tgt, &after) ? 1 : 0;
        bool ok = (got > 0) && haveAfter &&
                  (!haveBefore || after.qtyTotal > before.qtyTotal);
        if (ctx.isHost) { addOk_ = ok; strncpy(addSid_, sid, sizeof(addSid_) - 1);
                          addSid_[sizeof(addSid_) - 1] = '\0'; }
        char b[288];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO CONTWRITE who=%s kind=add tgt=%s sid='%s' want=%d "
                  "got=%d ok=%d beforeN=%d beforeQty=%d afterN=%d afterQty=%d "
                  "hash=%u t=%lu",
                  ctx.isHost ? "host" : "join", tag, sid, qty, got, ok ? 1 : 0,
                  haveBefore ? before.nEntries : -1,
                  haveBefore ? before.qtyTotal : -1,
                  haveAfter ? after.nEntries : -1,
                  haveAfter ? after.qtyTotal : -1,
                  haveAfter ? after.hash : 0, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doOperate(const ScenarioContext& ctx) {
        nextOpMs_ = ctx.elapsedMs + OP_PERIOD_MS;
        int ok = engine::operateMachineByHand(ctx.gw, benchHand_, 1.0f) ? 1 : 0;
        ++opCount_;
        // Log every 5th op (plus the first) with the bench CONTAINER read -
        // the whole-items-landing evidence the buffer floats can't show.
        if (opCount_ == 1 || (opCount_ % 5) == 0) {
            engine::ContRead post;
            bool have = engine::readContainerByHand(benchHand_, &post);
            char b[224];
            _snprintf(b, sizeof(b) - 1,
                      "SCENARIO CONTOP who=%s n=%u ok=%d contN=%d contQty=%d "
                      "hash=%u first='%s' t=%lu",
                      ctx.isHost ? "host" : "join", opCount_, ok,
                      have ? post.nEntries : -1, have ? post.qtyTotal : -1,
                      have ? post.hash : 0, have ? post.firstSid : "",
                      ctx.elapsedMs);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
    }

    void doRecon(const ScenarioContext& ctx) {
        // The removal leg: capture the chest, cut the sentinel stack down to
        // RECON_KEEP, reconcile - exactly what the join-side apply does when
        // the host's snapshot says "fewer than you have".
        InvItemEntry ent[64];
        unsigned int hash0 = 0;
        unsigned int n = engine::captureContainerContents(ctx.gw, chestHand_,
                                                          ent, 64, &hash0);
        int beforeQty = 0;
        for (unsigned int i = 0; i < n; ++i) beforeQty += (int)ent[i].quantity;
        int found = -1;
        for (unsigned int i = 0; i < n; ++i)
            if (addSid_[0] && strcmp(ent[i].stringID, addSid_) == 0) { found = (int)i; break; }
        if (found >= 0) ent[found].quantity = (unsigned short)RECON_KEEP;
        bool changed = engine::applyContainerContents(ctx.gw, chestHand_, ent, n);
        engine::ContRead after;
        int haveAfter = engine::readContainerByHand(chestHand_, &after) ? 1 : 0;
        // Gate: the sentinel stack was found, the reconcile reported a change,
        // and the container's TOTAL quantity actually went DOWN (the removal
        // stuck through a re-read).
        reconOk_ = (found >= 0) && changed && haveAfter &&
                   after.qtyTotal < beforeQty;
        char b[256];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO CONTWRITE who=host kind=recon tgt=chest sid='%s' "
                  "capN=%u beforeQty=%d found=%d keep=%d changed=%d afterN=%d "
                  "afterQty=%d hash=%u t=%lu",
                  addSid_, n, beforeQty, found, (int)RECON_KEEP, changed ? 1 : 0,
                  haveAfter ? after.nEntries : -1,
                  haveAfter ? after.qtyTotal : -1,
                  haveAfter ? after.hash : 0, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    void doEmpty(const ScenarioContext& ctx) {
        // The churn leg: force-empty the bench CONTAINER (count=0 = "empty it",
        // the reconcile's most aggressive removal). The remaining 1 Hz census
        // ticks answer whether update() immediately re-produces (fight risk).
        engine::ContRead before, after;
        int haveBefore = engine::readContainerByHand(benchHand_, &before) ? 1 : 0;
        bool changed = engine::applyContainerContents(ctx.gw, benchHand_, 0, 0);
        int haveAfter = engine::readContainerByHand(benchHand_, &after) ? 1 : 0;
        char b[224];
        _snprintf(b, sizeof(b) - 1,
                  "SCENARIO CONTWRITE who=host kind=empty tgt=bench changed=%d "
                  "beforeN=%d beforeQty=%d afterN=%d afterQty=%d t=%lu",
                  changed ? 1 : 0,
                  haveBefore ? before.nEntries : -1,
                  haveBefore ? before.qtyTotal : -1,
                  haveAfter ? after.nEntries : -1,
                  haveAfter ? after.qtyTotal : -1, ctx.elapsedMs);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }

    static const unsigned long PLACE_AT_MS   = 8000;
    static const unsigned long RAMP_STEP_MS  = 3000;
    static const unsigned long ADD_AT_MS     = 22000;
    static const unsigned long OP_START_MS   = 24000;
    static const unsigned long OP_END_MS     = 54000;
    static const unsigned long OP_PERIOD_MS  = 1000;
    static const unsigned long JOINADD_AT_MS = 40000;
    static const unsigned long RECON_AT_MS   = 58000;
    static const unsigned long EMPTY_AT_MS   = 61000;
    static const unsigned long DURATION_MS   = 70000;
    static const unsigned int  MAX_CONTAINERS = 32;
    static const unsigned int  MAX_LOG_ROWS   = 10;
    static const unsigned int  MAX_RAMP_STEPS = 8;
    static const unsigned int  MAX_BASE       = 8;
    static const int           SENTINEL_QTY   = 5;
    static const int           RECON_KEEP     = 2;

    bool          probe_;
    unsigned int  censusLogged_;
    bool          placed_;
    bool          placeBenchOk_;
    bool          placeChestOk_;
    unsigned int  rampStep_;
    bool          rampBenchDone_;
    bool          rampChestDone_;
    unsigned long nextRampMs_;
    unsigned long nextOpMs_;
    unsigned int  opCount_;
    bool          addDone_;
    bool          addOk_;
    bool          joinAddDone_;
    bool          reconDone_;
    bool          reconOk_;
    bool          emptyDone_;
    unsigned int  baseHands_[8][5];
    unsigned int  baseHandsCount_;
    bool          baseHandsLatched_;
    bool          joinChestSeen_;
    unsigned int  benchHand_[5];
    unsigned int  chestHand_[5];
    unsigned int  joinChestHand_[5];
    char          benchSid_[48];
    char          chestSid_[48];
    char          addSid_[48];
};

} // namespace

Scenario* makeBuildingScenario(const std::string& name) {
    if (name == "pose_fixture_outdoor_owner") return new PoseFixtureOutdoorOwnerScenario();
    if (name == "door_probe")    return new DoorProbeScenario(true);
    if (name == "door_sync")     return new DoorProbeScenario(false);
    if (name == "chest_lock")    return new ChestLockScenario();
    if (name == "chest_lock_lifecycle") return new ChestLockScenario(true);
    if (name == "deed_probe")    return new DeedProbeScenario(true);
    if (name == "deed_sync")     return new DeedProbeScenario(false);
    if (name == "build_probe")   return new BuildProbeScenario(true);
    if (name == "build_sync")    return new BuildProbeScenario(false);
    if (name == "bdoor_probe")   return new BdoorProbeScenario(true);
    if (name == "bdoor_sync")    return new BdoorProbeScenario(false);
    if (name == "prod_probe")     return new ProdProbeScenario(true);
    if (name == "prod_sync")      return new ProdProbeScenario(false);
    if (name == "research_probe") return new ResearchProbeScenario(true);
    if (name == "research_sync")  return new ResearchProbeScenario(false);
    if (name == "store_probe")    return new StoreProbeScenario(true);
    if (name == "store_sync")     return new StoreProbeScenario(false);
    return 0;
}

} // namespace coop

// ReplicatorDrive.cpp - the join-side DRIVE path (monolith split from
// Replicator.cpp, 2026-07-12): applyTargets (the per-frame walk/park/combat/
// carry/furniture/stealth drive of every peer-authoritative body, incl. the
// interp buffer consumption and hard-snap gates), applyRest (rest placement +
// pose reproduction), sweepCarries (carry/furniture self-heal teardown) and
// logHardSnap (throttled snap evidence).
//
// Shared hubs: owns targets_ consumption and drivenChars_/drivenSeen_/
// canonicalOf_ stamping (pruned on drivenSeen_'s horizon; pointers compared,
// never dereferenced after prune); writes suppressed_, life_ via lifeSet.
// Must NOT: change any log string - log phrasing is the API consumed by the
// PowerShell oracles (see resources/CODE_MAP.md, log-tag index).

#include "ReplicatorUtil.h"
#include <string.h> // memset (drop-settle EntityState)

namespace coop {

#ifdef KENSHICOOP_NET_DIAG
namespace {
// Shared with the focused episode: reserve 8 of the existing 128 normal
// groups, 8/body and 8/window. Release still has its separate 32-group budget.
struct PlacementBudget {
    unsigned int total, ordinaryNormal, releases, windowLines, ordinaryWindow;
    unsigned long windowMs;
    void window(unsigned long now) {
        if (now - windowMs >= 1000) {
            windowMs = now; windowLines = ordinaryWindow = 0;
        }
    }
};
static PlacementBudget placementBudget = {};

#ifdef KENSHICOOP_HARNESS
// One actual non-squad thrown episode/process. Identity only: never retain a
// Character*. A read resolves again and proves the local binding before use.
struct NativeEpisode {
    bool selected, active, next;
    const void* scope;
    const void* world;
    u32 load, key[5], local[5], eventId;
    unsigned int mask;
    unsigned long started, drive, operation, landingDrive, landingInvocation;
    void retire() {
        active = next = false;
        memset(key,0,sizeof(key)); memset(local,0,sizeof(local));
        source=SourceCapture(); scope=world=0;
    }
    SourceCapture source;
    bool matches(const EntityState& e) const {
        const u32 k[5] = {e.hType,e.hContainer,e.hContainerSerial,e.hIndex,e.hSerial};
        return active && !memcmp(key,k,sizeof(key));
    }
    void guard(const void* owner, const void* gameWorld, u32 loadId) {
        if (active && (scope != owner || world != gameWorld ||
            load != loadId || nowMs()-started > 10000)) retire();
    }
    void enter(const void* owner, const void* gameWorld, u32 loadId) {
        ++drive;
        guard(owner,gameWorld,loadId);
    }
    void select(const void* owner, const void* gameWorld, u32 loadId,
                const u32* k, Character* c, const SourceCapture& accepted) {
        if (selected || !c) return;
        unsigned int hand[5] = {};
        if (!engine::readObjectHand(reinterpret_cast<RootObject*>(c),hand)) return;
        selected = active = true; scope = owner; world = gameWorld; load = loadId;
        memcpy(key,k,sizeof(key)); memcpy(local,hand,sizeof(local));
        source = accepted; started = nowMs();
    }
    // Stages: first thrown pre/post, landing pre/post, next-drive, down
    // pre/post, HOST thrown-entry. Each bit can consume one group only.
    bool read(const void* owner, const void* gameWorld, u32 loadId,
              unsigned int stage, const char* path, Character* c,
              const EntityState& sample, bool haveSample, const EntityInterp& interp,
              const InterpConfig& cfg, int decisions, bool requested,
              float rx, float ry, float rz, int park=-1, int raw=-1,
              int visual=-1, int havok=-1, int restore=-1) {
        guard(owner,gameWorld,loadId);
        if (!matches(sample) || stage >= 8 || (mask & (1u<<stage))) return false;
        unsigned int hand[5] = {};
        const SourceCapture& accepted = interp.source();
        if (!c || !engine::readObjectHand(reinterpret_cast<RootObject*>(c),hand) ||
            memcmp(local,hand,sizeof(local)) ||
            (source.valid() && !source.sameSource(accepted))) {
            retire(); return false;
        }
        if (!source.valid() && accepted.valid()) source=accepted;
        if ((stage==1 || stage==3 || stage==6) && !(mask & (1u<<(stage-1))))
            return false; // never an orphan readback
        const unsigned long now = nowMs();
        placementBudget.window(now);
        const unsigned int need = stage==0 || stage==2 || stage==5 ? 2 : 1;
        if (placementBudget.total+need > 128 ||
            placementBudget.windowLines+need > 16) return false;
        if (stage==0 || stage==2 || stage==5 || stage==7) ++operation;
        if (stage==2) landingInvocation=operation;
        float x=0,y=0,z=0;
        const bool pose = engine::readPose(c,&x,&y,&z,0);
        engine::DriveProbe pr = {};
        const bool probe = engine::readDriveProbe(c,&pr);
        engine::CarryRead carry = {};
        const bool carryRead = engine::readCarry(c,&carry) && carry.valid;
        engine::FurnitureRead furniture = {};
        const bool furnitureRead = engine::readFurniture(c,&furniture) && furniture.valid;
        EntityState latest = {};
        const bool haveLatest = interp.latest(cfg,&latest,0,0,0);
        char b[2048];
        _snprintf(b,sizeof(b)-1,
            "[npc-placement] now=%lu key=%u,%u,%u,%u,%u local=1:%u,%u,%u,%u,%u "
            "path=%s phase=%s episode=1 invocation=%lu drive=%lu landingDrive=%lu landingInvocation=%lu "
            "eventKnown=%d eventId=%u source=%d owner=%u world=%I64u incarnation=%I64u "
            "epoch=%u sequence=%I64u captureMs=%u samplePresent=%d "
            "sample=%.2f,%.2f,%.2f body=%u latest=%d:%.2f,%.2f,%.2f "
            "requested=%d:%.2f,%.2f,%.2f native=%d:%.2f,%.2f,%.2f "
            "probe=%d mv=%.2f,%.2f,%.2f hk=%d:%.2f,%.2f,%.2f "
            "ragRootRaw=%d:%.2f,%.2f,%.2f localBody=%u decisions=%d "
            "carry=%d:%d furniture=%d:%d park=%d raw=%d vis=%d hkset=%d restore=%d "
            "left=%u",
            now,key[0],key[1],key[2],key[3],key[4],
            hand[0],hand[1],hand[2],hand[3],hand[4],path,
            stage==4?"next-drive":(stage==7?"entry":(stage==1||stage==3||stage==6?"readback":"pre")),
            operation,drive,landingDrive,landingInvocation,eventId?1:0,eventId,accepted.valid()?1:0,
            accepted.ownerId,accepted.world,accepted.incarnation,accepted.epoch,
            accepted.sequence,accepted.captureMs,haveSample?1:0,
            sample.x,sample.y,sample.z,sample.bodyState,haveLatest?1:0,latest.x,latest.y,latest.z,
            requested?1:0,rx,ry,rz,pose?1:0,x,y,z,probe?1:0,pr.mvX,pr.mvY,pr.mvZ,
            pr.haveHk?1:0,pr.hkX*10.0f,pr.hkY*10.0f,pr.hkZ*10.0f,
            pr.haveRagdollRoot?1:0,pr.ragX,pr.ragY,pr.ragZ,
            (unsigned)engine::readBodyState(c),decisions,carryRead?1:0,
            carryRead&&carry.beingCarried?1:0,furnitureRead?1:0,
            furnitureRead?furniture.kind:-1,park,raw,visual,havok,restore,
            127-placementBudget.total);
        b[sizeof(b)-1]=0; coop::logLine(b);
        engine::logPoseObservation(path,sample,c);
        ++placementBudget.total; ++placementBudget.windowLines; mask |= 1u<<stage;
        if (stage==3) { next=true; landingDrive=drive; }
        if (stage==4) next=false;
        return true;
    }
};
static NativeEpisode nativeEpisode = {};
#endif

// Read-only Harness placement evidence. All clocks/poses come from existing
// guarded APIs; mappedStamp is NOT a receipt time (Interp::push stores ring time).
// Fixed 16-body storage; 128 observation groups/process, 16 groups/s, 16/body.
// Each group is placement + native pose + native motion. A pre reserves its
// post. Stale release reserves 32 more groups (4/body, once/receipt, >=1 s apart).
// mappedStamp labels the NEWEST stream entry, never a sampled bracket or the
// unstamped SPAWN_INFO. sample+latest+mode+delay expose retained-history use.
// A far pre -> near readback at an interp request implicates this exact call;
// a change already present at entry/pre belongs between drive writes (compare
// census/native logs). An unchanged readback followed by a later move is only
// compatible with deferred completion, not proof of which queued writer won.
class NpcPlacementProbe {
    struct Slot {
        Character* actor;
        u32 key[5];
        unsigned long seen, logMs, readMs, releaseMs, releaseReceipt;
        unsigned int lines, releaseLines;
        bool haveRead, haveObserve, large, pending;
        float x, y, z, ox, oy, oz, nx, ny, nz, rx, ry, rz;
        int mode, observeMode;
        const char* path;
    };
    bool enabled_;
    Character* actor_;
    const EntityState& sample_;
    const EntityInterp& interp_;
    const InterpConfig& cfg_;
    unsigned long ingest_;
    u32 owner_;
public:
    NpcPlacementProbe(bool enabled, Character* actor, const EntityState& sample,
                      const EntityInterp& interp, const InterpConfig& cfg,
                      unsigned long ingest, u32 owner)
        : enabled_(enabled), actor_(actor), sample_(sample), interp_(interp),
          cfg_(cfg), ingest_(ingest), owner_(owner) {}

    // phase=0: drive entry, no placement requested; -1/+1: immediately before/
    // after the named call; 2: stale release, no write. A post is only an
    // immediate read-back, NOT proof of native completion. Later records expose
    // deferred/external moves. force retains bounded rest-order submissions.
    bool read(const char* path, int phase, float rx, float ry, float rz,
              bool force = false) {
        if (!enabled_) return false;
        static Slot slots[16] = {};
        unsigned int& total = placementBudget.total;
        unsigned int& ordinaryNormal = placementBudget.ordinaryNormal;
        unsigned int& releases = placementBudget.releases;
        unsigned int& windowLines = placementBudget.windowLines;
        const unsigned long now = nowMs();
        placementBudget.window(now);
#ifdef KENSHICOOP_HARNESS
        const unsigned int normalLimit = 120, bodyLimit = 8;
        if (placementBudget.ordinaryWindow >= 8) return false;
#else
        const unsigned int normalLimit = 128, bodyLimit = 16;
#endif
        if (phase == 2 ? releases >= 32 : ordinaryNormal >= normalLimit) return false;
        const u32 key[5] = { sample_.hType, sample_.hContainer,
                            sample_.hContainerSerial, sample_.hIndex, sample_.hSerial };
#ifdef KENSHICOOP_HARNESS
        unsigned int n = 16;
        for (unsigned int i = 0; i < 16; ++i) {
            if (slots[i].actor == actor_ && !memcmp(slots[i].key, key, sizeof(key))) {
                n = i; break;
            }
            if (!slots[i].actor && n == 16) n = i;
        }
        // Do not recycle a binding's quota: the episode may select it later.
        if (n == 16) return false;
        Slot& s = slots[n];
        if (!s.actor) {
            s.actor = actor_; memcpy(s.key, key, sizeof(key));
        }
#else
        unsigned int n = 0;
        for (unsigned int i = 0; i < 16; ++i) {
            if (slots[i].actor == actor_ && !memcmp(slots[i].key,key,sizeof(key))) {
                n=i; break;
            }
            if (!slots[i].actor ||
                (slots[n].actor && now-slots[i].seen > now-slots[n].seen)) n=i;
        }
        Slot& s=slots[n];
        if (s.actor != actor_ || memcmp(s.key,key,sizeof(key))) {
            memset(&s,0,sizeof(s)); s.actor=actor_; memcpy(s.key,key,sizeof(key));
        }
#endif
        s.seen = now;
        if (phase == 2 && (s.releaseLines >= 4 ||
            (s.releaseLines && (s.releaseReceipt==ingest_ || now-s.releaseMs<1000))))
            return false;
        float x = 0, y = 0, z = 0;
        const bool pose = engine::readPose(actor_, &x, &y, &z, 0);
        EntityState newest = {};
        const bool latest = interp_.latest(cfg_, &newest, 0, 0, 0);
        const int mode = interp_.lastMode();
        const float between = pose && s.haveRead ? dist3(x,y,z,s.x,s.y,s.z) : 0;
        const bool large = (pose && dist3(x,y,z,rx,ry,rz) >= 64.0f) ||
            (latest && dist3(sample_.x,sample_.y,sample_.z,
                             newest.x,newest.y,newest.z) >= 64.0f);
        bool emit = false;
        if (phase == 2) {
            emit = windowLines < 16;
        } else if (phase == 0) {
            const bool moved = pose && s.haveObserve &&
                dist3(x,y,z,s.ox,s.oy,s.oz) >= 64.0f;
            const bool sourceJump = latest && s.haveObserve &&
                dist3(newest.x,newest.y,newest.z,s.nx,s.ny,s.nz) >= 64.0f;
            emit = moved || sourceJump ||
                (large && (!s.haveObserve || !s.large || mode != s.observeMode)) ||
                (!large && s.haveObserve && s.large);
            s.haveObserve = pose && latest; s.large = large; s.observeMode = mode;
            s.ox=x; s.oy=y; s.oz=z;
            s.nx=newest.x; s.ny=newest.y; s.nz=newest.z;
        } else if (phase < 0) {
            const bool targetJump = !s.path || dist3(rx,ry,rz,s.rx,s.ry,s.rz) >= 64.0f;
            const bool changed = targetJump || strcmp(s.path,path) || mode != s.mode;
            emit = force || (large && changed) || between >= 64.0f;
            // Throttle path flaps, never a large native/target jump or mode edge.
            if (!force && s.logMs && now - s.logMs < 250 && between < 64.0f &&
                !targetJump && mode == s.mode) emit = false;
            s.path=path; s.mode=mode; s.rx=rx; s.ry=ry; s.rz=rz;
            s.pending = false;
        } else {
            // Even an unchanged repeated request can complete a deferred move.
            // Its priorRead is the immediate pre-call pose, so retain a large
            // read-back step even if that pre was coalesced.
            emit = s.pending || (between >= 64.0f && windowLines < 16 && s.lines < bodyLimit);
            s.pending = false;
        }
        if (phase <= 0) {
            const unsigned int need = phase < 0 ? 2 : 1;
            emit = emit && (phase==2 || ordinaryNormal + need <= normalLimit) &&
                windowLines + need <= 16 && (phase==2 || s.lines + need <= bodyLimit);
#ifdef KENSHICOOP_HARNESS
            emit = emit && placementBudget.ordinaryWindow + need <= 8;
#endif
            if (phase < 0) s.pending = emit;
        }
        if (emit) {
            unsigned int local[5] = {};
            const bool hand = engine::readObjectHand(
                reinterpret_cast<RootObject*>(actor_), local);
            engine::DriveProbe pr = {};
            const bool probe = engine::readDriveProbe(actor_, &pr);
            char b[1200];
            _snprintf(b,sizeof(b)-1,
                "[npc-placement] now=%lu key=%u,%u,%u,%u,%u local=%d:%u,%u,%u,%u,%u "
                "owner=%u path=%s phase=%s mappedStamp=%lu mappedAge=%ld ingestAge=%ld "
                "mode=%d delay=%lu seg=%lu maxSeg=%lu samples=%d task=%u body=%u "
                "sample=%.2f,%.2f,%.2f latest=%d:%.2f,%.2f,%.2f "
                "requested=%d:%.2f,%.2f,%.2f native=%d:%.2f,%.2f,%.2f "
                "priorRead=%d:%lu:%.2f,%.2f,%.2f between=%.2f "
                "probe=%d mv=%.2f,%.2f,%.2f hk=%d:%.2f,%.2f,%.2f left=%u bodyLeft=%u",
                now,key[0],key[1],key[2],key[3],key[4],
                hand?1:0,local[0],local[1],local[2],local[3],local[4],
                owner_,path,phase==2?"release":(phase==0?"entry":(phase<0?"pre":"readback")),
                interp_.lastArrivalMs(),(long)(now-interp_.lastArrivalMs()),
                (long)(now-ingest_),mode,interp_.lastDelayMs(),interp_.lastSegMs(),
                interp_.maxSegMs(),interp_.samples(),sample_.task,sample_.bodyState,
                sample_.x,sample_.y,sample_.z,latest?1:0,newest.x,newest.y,newest.z,
                phase==-1 || phase==1?1:0,rx,ry,rz,pose?1:0,x,y,z,
                s.haveRead?1:0,s.readMs,s.x,s.y,s.z,between,
                probe?1:0,pr.mvX,pr.mvY,pr.mvZ,probe&&pr.haveHk?1:0,
                pr.hkX*10.0f,pr.hkY*10.0f,pr.hkZ*10.0f,
                phase==2?31-releases:127-total,phase==2?3-s.releaseLines:15-s.lines);
            b[sizeof(b)-1]=0; coop::logLine(b);
            // Existing guarded observer adds native task/subject, fixture floor,
            // rendered pose and motion; none proves a submitted order settled.
            engine::logPoseObservation(path, sample_, actor_);
            ++windowLines;
            ++placementBudget.ordinaryWindow;
            if (phase == 2) {
                ++releases; ++s.releaseLines; s.releaseMs=now; s.releaseReceipt=ingest_;
            }
            else { ++total; ++ordinaryNormal; ++s.lines; }
            if (phase < 0) s.logMs=now;
        }
        if (phase != 0) {
            s.haveRead=pose; s.readMs=now; s.x=x; s.y=y; s.z=z;
        }
        return emit;
    }
};
} // namespace
#endif

void Replicator::logHardSnap(Character* c, const EntityState& out, const char* kind,
                             float gap, float srcVel, float gate, bool hadDest) {
    // Throttle to ~4 lines/s so a snap storm (the thing under investigation)
    // stays legible; skipped lines are accounted for in the next one.
    static unsigned long tick = 0;      // main-thread only
    static unsigned long skipped = 0;
    unsigned long now = nowMs();
    if (tick != 0 && (now - tick) < 250) { ++skipped; return; }
    tick = now;
    char nm[48];
    engine::charName(c, nm, sizeof(nm));
    float ax = 0.0f, ay = 0.0f, az = 0.0f;
    engine::readPos(c, &ax, &ay, &az);
    char b[320];
    _snprintf(b, sizeof(b) - 1,
              "[snap] %s hand=%u,%u name='%s' gap=%.1f gate=%.1f srcVel=%.1f "
              "cSpeed=%.1f at=%.1f,%.1f,%.1f to=%.1f,%.1f,%.1f "
              "mult=%.2f slew=%.2f dest=%d skipped=%lu",
              kind, out.hIndex, out.hSerial, nm, gap, gate, srcVel, out.cSpeed,
              ax, ay, az, out.x, out.y, out.z,
              speedLastSet_, timeSlew_, hadDest ? 1 : 0, skipped);
    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    skipped = 0;
}

// Squad freeze probe: newest-arrival age vs applied pose vs skip/halt.
// Throttled ~5 Hz so a freeze episode is visible without drowning the log.
void Replicator::logSquadFreeze(Character* c, const EntityState& out, const Driven& d,
                                const char* why, bool haveActual,
                                float ax, float ay, float az,
                                unsigned long now, float gap) {
    static unsigned long tick = 0;
    if (tick != 0 && (now - tick) < 200) return;
    tick = now;
    float hx = ax, hy = ay, hz = az, hh = 0.0f;
    engine::readPose(c, &hx, &hy, &hz, &hh);
    unsigned long age = 0;
    unsigned long arr = d.interp.lastArrivalMs();
    if (arr != 0) age = now - arr;
    char b[360];
    _snprintf(b, sizeof(b) - 1,
              "[drive] freeze why=%s hand=%u,%u age=%lu gap=%.1f "
              "at=%.1f,%.1f,%.1f h=%.2f newest=%.1f,%.1f,%.1f nh=%.2f "
              "mode=%d halted=%d dest=%d fresh=%d spd=%.1f",
              why ? why : "?", out.hIndex, out.hSerial, age, gap,
              hx, hy, hz, hh, out.x, out.y, out.z, out.heading,
              d.interp.lastMode(), d.walkHalted ? 1 : 0, d.haveDest ? 1 : 0,
              d.fresh ? 1 : 0, out.cSpeed);
    b[sizeof(b) - 1] = '\0';
    coop::logLine(b);
    (void)haveActual;
}

void Replicator::settleDroppedBody(GameWorld* gw, const Key& k, Character* who,
                                   bool havePose, float x, float y, float z, float heading,
                                   const char* why) {
    (void)gw; // Current context is consumed only by the Harness observation.
    Driven& d = targets_[k];
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    EntityState episodeSample = {};
    const bool episodeSamplePresent = d.interp.latest(cfg_,&episodeSample,0,0,0);
    episodeSample.hType=k.t; episodeSample.hContainer=k.c;
    episodeSample.hContainerSerial=k.cs; episodeSample.hIndex=k.i; episodeSample.hSerial=k.s;
    const bool landing = why && (!strcmp(why,"landing") || !strcmp(why,"thrown-land"));
    // decisions bits: death, KO, downApplied, carriedDown, crawl carve-out.
    const int episodeDecisions = (d.deathLatched?1:0) | (d.koLatched?2:0) |
        (d.downApplied?4:0) | (d.carriedDown?8:0);
    if (landing) nativeEpisode.read(this,gw,readyLoadIdOut_,2,"landing-settle",who,episodeSample,
        episodeSamplePresent,d.interp,cfg_,episodeDecisions,havePose,x,y,z);
#endif
    d.interp.clear();
    d.parked = false;
    d.haveDest = false;
    d.carryNoSeeTick = 0;
    d.hadCarry = false;
    float px = x, py = y, pz = z, ph = heading;
    bool pose = havePose;
    if (!pose && who)
        pose = engine::readPose(who, &px, &py, &pz, &ph) ? true : false;
    int parkOk = 0, rawOk = 0, restOk = 0, visOk = 0, hkOk = 0;
    unsigned short bs0 = who ? engine::readBodyState(who) : 0;
    bool downish = coop::bodyIsDown(bs0) || ((bs0 & BODY_DEAD) != 0);
    if (who && pose) {
        parkOk = engine::park(who, px, py, pz, ph) ? 1 : 0;
        EntityState es;
        memset(&es, 0, sizeof(es));
        es.x = px; es.y = py; es.z = pz; es.heading = ph;
        rawOk = engine::applyRaw(who, es) ? 1 : 0;
        visOk = engine::teleportVisual(who, px, py, pz, ph) ? 1 : 0;
        hkOk = engine::applyHavokPos(who, px, py, pz) ? 1 : 0;
        d.haveActual = true; d.lx = px; d.ly = py; d.lz = pz;
        d.visFollowMs = nowMs() + 4000;
    }
    // Living passenger with no Havok (carry tore it down): recreate. A
    // KO/corpse already has a ragdoll - restoreMovement() minted a walking
    // capsule at the packet pose while the mesh stayed at applyDrop (host
    // log SETTLE restore=1, corpse in the wrong place).
    if (who && !downish) restOk = engine::restoreMovement(who) ? 1 : 0;
    if (who && pose && restOk) {
        engine::park(who, px, py, pz, ph);
        EntityState es2;
        memset(&es2, 0, sizeof(es2));
        es2.x = px; es2.y = py; es2.z = pz; es2.heading = ph;
        engine::applyRaw(who, es2);
        engine::teleportVisual(who, px, py, pz, ph);
        engine::applyHavokPos(who, px, py, pz);
    }
    engine::DriveProbe pr; memset(&pr, 0, sizeof(pr));
    if (who) engine::readDriveProbe(who, &pr);
    unsigned short bs = who ? engine::readBodyState(who) : 0;
    char b[400];
    _snprintf(b, sizeof(b) - 1,
              "[carry] SETTLE %s hand=%u,%u pose=%d xyz=%.1f,%.1f,%.1f h=%.2f "
              "park=%d raw=%d vis=%d hkset=%d restore=%d dead=%d down=%d hk=%d "
              "mv=%.1f,%.1f,%.1f havok=%.1f,%.1f,%.1f",
              why ? why : "?", k.i, k.s, pose ? 1 : 0,
              px, py, pz, ph, parkOk, rawOk, visOk, hkOk, restOk,
              (bs & BODY_DEAD) ? 1 : 0, coop::bodyIsDown(bs) ? 1 : 0,
              pr.haveHk ? 1 : 0, pr.mvX, pr.mvY, pr.mvZ,
              pr.hkX * 10.0f, pr.hkY * 10.0f, pr.hkZ * 10.0f);
    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    if (landing) nativeEpisode.read(this,gw,readyLoadIdOut_,3,"landing-settle",who,episodeSample,
        episodeSamplePresent,d.interp,cfg_,episodeDecisions,pose,px,py,pz,
        who&&pose?parkOk:-1,who&&pose?rawOk:-1,who&&pose?visOk:-1,
        who&&pose?hkOk:-1,who&&!downish?restOk:-1);
#endif
}

void Replicator::beginThrown(const Key& k) {
    ThrownState ts;
    ts.startMs = nowMs();
    ts.stillMs = ts.startMs;
    ts.havePos = false;
    thrown_[k] = ts;
    char b[96];
    _snprintf(b, sizeof(b) - 1, "[carry] THROWN START hand=%u,%u", k.i, k.s);
    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
}

void Replicator::clearThrown(const Key& k, const char* why) {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    const u32 observedKey[5]={k.t,k.c,k.cs,k.i,k.s};
    if (nativeEpisode.active && !memcmp(nativeEpisode.key,observedKey,sizeof(observedKey)) &&
        (!why || (strcmp(why,"landing") && strcmp(why,"rest") && strcmp(why,"timeout") &&
            (strcmp(why,"safety") || !nativeEpisode.next))))
        nativeEpisode.retire();
#endif
    if (thrown_.erase(k) == 0) return;
    char b[112];
    _snprintf(b, sizeof(b) - 1, "[carry] THROWN END hand=%u,%u why=%s",
              k.i, k.s, why ? why : "?");
    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
}

void Replicator::tickThrown(GameWorld* gw, NetLink& net, u32 ownerId) {
    (void)gw;
    if (thrown_.empty()) return;
    const float         REST_DIST   = 0.40f;
    const unsigned long REST_MS     = 250;
    const unsigned long LANDING_MS  = 2500;
    const unsigned long SAFETY_MS   = 5000;
    unsigned long now = nowMs();
    std::vector<std::pair<Key, const char*> > done;
    for (std::map<Key, ThrownState>::iterator it = thrown_.begin();
         it != thrown_.end(); ++it) {
        const Key& k = it->first;
        ThrownState& ts = it->second;
        // Remapped like the event handlers (0.1.2): a thrown body is very often
        // a runtime corpse, which exists here as a proxy under a DIFFERENT local
        // hand, so the wire hand resolved to nothing and settleDroppedBody was
        // handed a null. Session 19:04:58 is what that looks like from the
        // outside - "SETTLE thrown-land xyz=0.0,0.0,0.0 park=0 raw=0 vis=0" and
        // then a LANDING broadcast carrying those zeros to the peer.
        Character* who = resolveEventChar(k);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        if (!nativeEpisode.selected && who && !ownHands_.count(k) &&
            !pinOwned_.count(k) && !engine::isLocalPlayerChar(gw,who)) {
            std::map<Key,Driven>::const_iterator observed = targets_.find(k);
            EntityInterp absent; // HOST need not have an accepted peer stream.
            const EntityInterp& interp=observed!=targets_.end()?observed->second.interp:absent;
            const u32 hand[5]={k.t,k.c,k.cs,k.i,k.s};
            nativeEpisode.select(this,gw,readyLoadIdOut_,hand,who,interp.source());
            if (isHostRole()) {
                EntityState sample = {};
                const bool haveSample=interp.latest(cfg_,&sample,0,0,0);
                sample.hType=k.t; sample.hContainer=k.c; sample.hContainerSerial=k.cs;
                sample.hIndex=k.i; sample.hSerial=k.s;
                nativeEpisode.read(this,gw,readyLoadIdOut_,7,"host-thrown-entry",who,sample,haveSample,
                    interp,cfg_,0,false,0,0,0);
            }
        }
#endif
        if (who) {
            engine::CarryRead cr;
            if (engine::readCarry(who, &cr) && cr.valid && cr.beingCarried) {
                done.push_back(std::make_pair(k, "pickup"));
                continue;
            }
            unsigned short bs = engine::readBodyState(who);
            if (!coop::bodyIsDown(bs) && (bs & BODY_DEAD) == 0) {
                // Stood up mid-flight: snap mesh to nametag and restore walk
                // Havok or the model stays at the drop while the tag runs.
                settleDroppedBody(gw, k, who, false, 0, 0, 0, 0, "thrown-up");
                if (who) engine::restoreMovement(who);
                done.push_back(std::make_pair(k, "revive"));
                continue;
            }
        }
        float x = 0, y = 0, z = 0, h = 0;
        bool pose = who && engine::readPose(who, &x, &y, &z, &h);
        if (pose) {
            if (ts.havePos) {
                float dx = x - ts.lx, dy = y - ts.ly, dz = z - ts.lz;
                float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 > REST_DIST * REST_DIST) ts.stillMs = now;
            } else {
                ts.stillMs = now;
            }
            ts.lx = x; ts.ly = y; ts.lz = z; ts.havePos = true;
        }
        bool rest    = ts.havePos && (now - ts.stillMs) >= REST_MS;
        bool landTo  = (now - ts.startMs) >= LANDING_MS;
        bool safety  = (now - ts.startMs) >= SAFETY_MS;
        if (!isHostRole()) {
            if (safety) {
                settleDroppedBody(gw, k, who, pose, x, y, z, h, "thrown-safety");
                done.push_back(std::make_pair(k, "safety"));
            }
            continue;
        }
        if (!rest && !landTo && !safety) continue;
        EventPacket ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = (u8)PKT_EVENT; ev.event = (u8)EVT_DROP_BODY;
        ev.ownerId = ownerId;    ev.eventId = nextEventId_++;
        ev.sType = k.t; ev.sContainer = k.c; ev.sContainerSerial = k.cs;
        ev.sIndex = k.i; ev.sSerial = k.s;
        ev.arg = DROP_ARG_LANDING;
        if (pose) {
            ev.x = x; ev.y = y; ev.z = z; ev.heading = h; ev.poseValid = 1;
        }
        net.queueEvent(ev);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        const u32 episodeKey[5]={k.t,k.c,k.cs,k.i,k.s};
        if (nativeEpisode.active && !memcmp(nativeEpisode.key,episodeKey,sizeof(episodeKey)))
            nativeEpisode.eventId=ev.eventId; // actual authored LANDING only
#endif
        settleDroppedBody(gw, k, who, pose, x, y, z, h, "thrown-land");
        {
            char b[176];
            _snprintf(b, sizeof(b) - 1,
                "[carry] THROWN LANDING hand=%u,%u rest=%d timeout=%d safety=%d "
                "xyz=%.1f,%.1f,%.1f",
                k.i, k.s, rest ? 1 : 0, landTo ? 1 : 0, safety ? 1 : 0, x, y, z);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        done.push_back(std::make_pair(k, rest ? "rest" : (safety ? "safety" : "timeout")));
    }
    for (unsigned int i = 0; i < done.size(); ++i)
        clearThrown(done[i].first, done[i].second);
}

void Replicator::applyTargets(GameWorld* gw) {
    (void)gw;
    unsigned long now = nowMs();
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    nativeEpisode.enter(this,gw,readyLoadIdOut_);
    // Deliberately before sample/ownership/authority early-outs: landing clears
    // the ring, and HOST never drives its own thrown NPC. No engine-tick claim.
    if (nativeEpisode.active) {
        Key key; key.t=nativeEpisode.key[0]; key.c=nativeEpisode.key[1];
        key.cs=nativeEpisode.key[2]; key.i=nativeEpisode.key[3]; key.s=nativeEpisode.key[4];
        std::map<Key,Driven>::const_iterator found=targets_.find(key);
        Character* actor=resolveEventChar(key);
        unsigned int hand[5] = {};
        if (ownHands_.count(key) || pinOwned_.count(key) || !actor ||
            !engine::readObjectHand(reinterpret_cast<RootObject*>(actor),hand) ||
            memcmp(hand,nativeEpisode.local,sizeof(hand))) nativeEpisode.retire();
        else if (found==targets_.end()) {
            // HOST has no driven record until its landing SETTLE creates one.
            if (!thrown_.count(key)) nativeEpisode.retire();
        } else if (nativeEpisode.source.valid() &&
            !nativeEpisode.source.sameSource(found->second.interp.source()))
            nativeEpisode.retire();
        else if (nativeEpisode.next && nativeEpisode.drive>nativeEpisode.landingDrive) {
            const Driven& d=found->second;
            EntityState sample = {};
            const bool haveSample=d.interp.latest(cfg_,&sample,0,0,0);
            sample.hType=key.t; sample.hContainer=key.c; sample.hContainerSerial=key.cs;
            sample.hIndex=key.i; sample.hSerial=key.s;
            nativeEpisode.read(this,gw,readyLoadIdOut_,4,"landing-next-drive",actor,sample,
                haveSample,d.interp,cfg_,(d.deathLatched?1:0)|(d.koLatched?2:0)|
                (d.downApplied?4:0)|(d.carriedDown?8:0),false,0,0,0);
        }
    }
#endif
    // Rebuild the AI-suspend set from scratch each tick: only NPCs we drive this
    // tick stay suspended; anything we stop driving (stale/suppressed) is dropped
    // here so its AI resumes. Safe to rebuild now - the periodicUpdate detour only
    // reads the set during the engine tick, which already ran this frame.
    if (aiSuspend_) engine::clearAiSuspend();
    // Damage-guard set rebuilds the same way: every body we DRIVE this tick (all
    // are non-owned - owned hands are skipped below) is protected from local melee
    // damage, so the join's cosmetic fights cannot diverge the local-only medical
    // model. A body we stop driving drops out and takes local damage again.
    if (dmgGuard_) engine::clearDamageGuard();
    // Join-dealt damage report (protocol 45, JOIN only): keep the engine-side
    // accumulator armed and refresh the ATTACKER set (our controllable squad) each
    // tick, mirroring the guard-set rebuild. A guarded swing BY one of these bodies
    // ON a driven copy is captured for publishCombatHits; the set rebuild handles
    // recruit/roster churn. On the host reportCombat_ is false, so the accumulator
    // stays disabled (host swings land natively on the NPCs it owns).
    if (reportCombat_) {
        engine::setCombatReport(true);
        engine::clearReportAttackers();
        Character* pcs[64];
        unsigned int np = engine::listPlayerChars(gw, pcs, 64);
        for (unsigned int i = 0; i < np; ++i) engine::addReportAttacker(pcs[i]);
    }
    // Driven-body pointer set rebuilds per tick too: enforceHostAuthority uses it
    // to recognise a streamed body whose LOCAL hand key changed (combat detach
    // re-containers world NPCs) so it never hides a body we are driving.
    drivenChars_.clear();
    starveHeldNow_ = 0; // per-tick starved-hold census (stat line)
#ifdef KENSHICOOP_NET_DIAG
    // Bounded, read-only probe for the private turn-teleport investigation.
    // A stream reversal can coincide with three different placements: the
    // delayed interpolated pose, CharMovement::pos and the Havok/mesh body.
    // Keep just the last direction per peer PC; no wire fields or traffic.
    struct TurnProbe {
        Key key;
        bool used;
        unsigned long seenMs, sourceStamp, directionMs, turnMs, nextLogMs;
        float vx, vy, vz, mx, my, mz;
        float priorMx, priorMy, priorMz;
        unsigned int linesLeft;
    };
    static TurnProbe turns[32] = { 0 }; // main thread; bounded even with many PCs
#endif
    // Own-squad positions, for scoping the smoothness/march oracles to the
    // historical near-bubble population (Phase 2). The mid tier drives bodies
    // far outside it, where Kenshi throttles offscreen character updates -
    // their stepwise rendering is an engine LOD fact, not an interp fault,
    // and it buried the gates' real signal (run 111445: one boundary walker
    // charged 341 zero-frames of 365 active).
    static EntityState oracleSquad[16]; // main-thread only
    unsigned int oracleSquadN = engine::captureSquad(gw, false, oracleSquad, 16);
    for (std::map<Key, Driven>::iterator it = targets_.begin(); it != targets_.end(); ++it) {
        bool nativePickup=false;
        if (isHostRole())
            for (std::map<TransferId,WorldPickup>::const_iterator pickup=worldPickups_.begin();
                 pickup!=worldPickups_.end();++pickup)
                if (keyForInvLocalHand(&pickup->second.request.dType)==it->first) { nativePickup=true;break; }
        if (nativePickup) {
            Character* actor=resolveEventChar(it->first);
            if (actor) { drivenChars_.insert(actor);drivenSeen_[actor]=now;canonicalOf_[actor]=it->first; }
            continue; // native PICKUP owns drive and is excluded from rebuilt AI suspend
        }
        // Thrown ragdoll: host sim is the pose authority (even for a join-owned
        // PC). Host skips apply (local physics). Join puppets newest host pose
        // onto the local body, including ownHands_, until landing settle.
        if (thrown_.find(it->first) != thrown_.end()) {
            if (isHostRole()) continue;
            Driven& d = it->second;
            EntityState out;
            if (!d.interp.latest(cfg_, &out, 0, 0, 0)) continue;
            Character* c = resolveEventChar(it->first);
            if (!c) continue;
#ifdef KENSHICOOP_NET_DIAG
            NpcPlacementProbe placement(
                mintedBodies_.count(c) != 0 && !ownHands_.count(it->first) &&
                !pinOwned_.count(it->first) && !engine::isLocalPlayerChar(gw,c),
                c, out, d.interp, cfg_, d.lastSeenMs, d.streamOwner);
            placement.read("thrown-entry", 0, out.x,out.y,out.z);
            placement.read("thrown-raw-vis-hk-newest", -1, out.x,out.y,out.z);
#endif
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
            if (!ownHands_.count(it->first) && !pinOwned_.count(it->first) &&
                !engine::isLocalPlayerChar(gw,c)) {
                const u32 hand[5]={out.hType,out.hContainer,out.hContainerSerial,out.hIndex,out.hSerial};
                nativeEpisode.select(this,gw,readyLoadIdOut_,hand,c,d.interp.source());
            }
            nativeEpisode.read(this,gw,readyLoadIdOut_,0,"thrown-raw-vis-hk-newest",c,out,true,d.interp,cfg_,
                (d.deathLatched?1:0)|(d.koLatched?2:0)|(d.downApplied?4:0)|
                (d.carriedDown?8:0),true,out.x,out.y,out.z);
            const int episodeRaw=engine::applyRaw(c,out)?1:0;
            const int episodeVis=engine::teleportVisual(c,out.x,out.y,out.z,out.heading)?1:0;
            const int episodeHk=engine::applyHavokPos(c,out.x,out.y,out.z)?1:0;
            nativeEpisode.read(this,gw,readyLoadIdOut_,1,"thrown-raw-vis-hk-newest",c,out,true,d.interp,cfg_,
                (d.deathLatched?1:0)|(d.koLatched?2:0)|(d.downApplied?4:0)|
                (d.carriedDown?8:0),true,out.x,out.y,out.z,-1,episodeRaw,episodeVis,episodeHk);
#else
            engine::applyRaw(c, out);
            engine::teleportVisual(c, out.x, out.y, out.z, out.heading);
            engine::applyHavokPos(c, out.x, out.y, out.z);
#endif
#ifdef KENSHICOOP_NET_DIAG
            placement.read("thrown-raw-vis-hk-newest", 1, out.x,out.y,out.z);
#endif
            bool pktDown = coop::bodyIsDown(out.bodyState) ||
                           ((out.bodyState & BODY_DEAD) != 0);
            unsigned short lbs = engine::readBodyState(c);
            // Never force the KO timer on a body we OWN (the Unconscious GUI
            // is that character's medical). Pose-only puppet while thrown.
            bool own = ownHands_.count(it->first) || pinOwned_.count(it->first);
            if (!own) {
                if (pktDown) {
                    if (!coop::bodyIsDown(lbs)) engine::knockDown(c, true);
                    else engine::holdDown(c);
                } else {
                    if (coop::bodyIsDown(lbs)) engine::knockDown(c, false);
                    if (!engine::hasPhysicsBody(c)) engine::restoreMovement(c);
                }
            } else if (!pktDown && !engine::hasPhysicsBody(c)) {
                engine::restoreMovement(c);
            }
            d.visFollowMs = now + 4000;
            if (aiSuspend_) engine::addAiSuspend(c);
            if (dmgGuard_) engine::addDamageGuard(c);
            d.haveActual = true; d.lx = out.x; d.ly = out.y; d.lz = out.z;
            d.parked = false; d.haveDest = false; d.fresh = true;
            continue;
        }
        // Never drive a body WE own: we control + stream it locally, the peer drives
        // its copy from our stream. The disjoint partition + no local loopback means
        // our own hand shouldn't appear in targets_, but guard regardless (a stray
        // self-owned sample would otherwise fight our own control every frame).
        if (ownHands_.find(it->first) != ownHands_.end()) continue;
        // Phase 1b (phantom "Squint" fix): also never drive/seed a hand we PIN
        // owned. ownHands_ is rebuilt each publish from the LOCAL captured hand;
        // a control-flip claim pins the OWNER's streamed hand (newK) owned too,
        // and the host's last in-flight batches for newK arrive after the flip.
        // Without this veto they seed unresolved (newK no longer resolves - the
        // body moved to a new local index), REQ, and mint a phantom proxy that
        // chases the real body (manual 2026-07-17: Squint following Adi).
        if (pinOwned_.find(it->first) != pinOwned_.end()) continue;
        // Nor a hand we just announced as having LEFT our squad. Both guards
        // above go quiet the instant captureSquad drops the body, which is
        // usually the instant it DIED - and driving it here would run the death
        // veto below and un-kill a body the engine is already tearing down.
        {
            std::map<Key, unsigned long>::const_iterator xt = exitedOwn_.find(it->first);
            if (xt != exitedOwn_.end() &&
                (now - xt->second) <= (unsigned long)SQUAD_EXIT_GRACE_MS) continue;
        }
        Driven& d = it->second;
        EntityState out;
        if (!d.interp.sample(now, cfg_, &out)) {
            // Stream stale: stop DRIVING the body - but a stall is not an
            // authority transfer (architecture review 2026-07-10). Two guards
            // used to drop here instantly, and they starve differently:
            //   * DAMAGE guard - held for EVERY driven body for the bounded
            //     window. Locally-simulated melee mutating the local-only
            //     medical model during a WAN hiccup is the silent divergence
            //     this fix exists for.
            //   * AI suspend (the freeze) - held ONLY for squad-class bodies
            //     (a peer's player characters: engine-inert when uncontrolled,
            //     so the park is free, and a peer PC acting autonomously is
            //     the worst face of the bug). World NPCs release to local AI
            //     exactly as before: A/B 2026-07-10 showed freezing a stale
            //     interest-boundary wanderer while the host copy keeps
            //     patrolling degrades npc_sync tracking (ratio 0.64-0.73 vs
            //     the 0.8 gate; hold-off passed) - the local AI on the shared
            //     save shadows the host's patrol better than a freeze, and
            //     host-authority suppression + census already police NPC
            //     existence.
            // After the hold (or with the knob at 0) everything releases as
            // before; targets_ prunes at 30 s regardless.
            d.haveActual = false; d.parked = false; d.fresh = false;
            if (starveHoldMs_ > 0 && d.lastSeenMs != 0 &&
                (now - d.lastSeenMs) <= cfg_.staleMs + starveHoldMs_ &&
                d.interp.latest(cfg_, &out, 0, 0, 0)) {
                Character* c = engine::resolve(out);
                if (!c && (spawnSync_ || recruitSync_)) {
                    std::map<Key, Character*>::iterator pit =
                        proxyByKey_.find(it->first);
                    if (pit != proxyByKey_.end()) c = pit->second;
                }
                if (c) {
                    if (dmgGuard_) engine::addDamageGuard(c);
#ifdef KENSHICOOP_NET_DIAG
                    NpcPlacementProbe placement(
                        !engine::isLocalPlayerChar(gw,c) && proxyByKey_.count(it->first) != 0,
                        c, out, d.interp, cfg_, d.lastSeenMs, d.streamOwner);
                    if (placement.read("stale-release",2,out.x,out.y,out.z)) {
                        std::map<Key,CensusPos>::const_iterator row=censusPos_.find(it->first);
                        std::map<Key,u32>::const_iterator source=censusSource_.find(it->first);
                        const u32 author=source!=censusSource_.end()?source->second:OWNER_ID_ALL;
                        std::map<Key,CensusFix>::const_iterator fix=censusFix_.find(it->first);
                        float nx=0,ny=0,nz=0;
                        const bool native=engine::readPos(c,&nx,&ny,&nz);
                        char line[960];
                        _snprintf(line,sizeof(line)-1,
                            "[npc-release-scope] now=%lu key=%u,%u,%u,%u,%u world=%p load=%u localId=%u cellAuth=%d streamOwner=%u row=%d author=%u authorFresh=%d rowAuthority=%u nativeAuthority=%u censusFresh=%d driveDest=%d:%.2f,%.2f,%.2f halted=%d detached=%d censusDest=%d:%.2f,%.2f walkAge=%lu frozen=%d freezeEnabled=%d",
                            now,it->first.t,it->first.c,it->first.cs,it->first.i,it->first.s,
                            (void*)gw,readyLoadIdOut_,localId_,cellAuth_?1:0,d.streamOwner,
                            row!=censusPos_.end()?1:0,author,
                            npcCensusLedger_.fresh(author,now)?1:0,
                            row!=censusPos_.end()?authorityFor(gw,row->second.x,row->second.z):OWNER_ID_ALL,
                            native?authorityFor(gw,nx,nz):OWNER_ID_ALL,
                            censusRadius_>0 && censusRecvMs_ && now-censusRecvMs_<=5000?1:0,
                            d.haveDest?1:0,d.dx,d.dy,d.dz,d.walkHalted?1:0,d.detached?1:0,
                            fix!=censusFix_.end()&&fix->second.haveDest?1:0,
                            fix!=censusFix_.end()?fix->second.dx:0,
                            fix!=censusFix_.end()?fix->second.dz:0,
                            fix!=censusFix_.end()&&fix->second.walkMs?now-fix->second.walkMs:0,
                            censusFrozen_.count(it->first)?1:0,censusFreezeAi_?1:0);
                        line[sizeof(line)-1]=0; coop::logLine(line);
                    }
#endif
                    if (engine::isLocalPlayerChar(gw, c)) {
                        // Squad-class: full park. drivenChars_ membership also
                        // keeps host-authority suppression off the body.
                        drivenChars_.insert(c);
                        canonicalOf_[c] = it->first;
                        if (aiSuspend_) engine::addAiSuspend(c);
                    }
                    // World NPCs: damage guard only - AI, suppression and
                    // census treat them exactly as the pre-hold release did.
                    ++starveHeldNow_;
                    if (engine::isLocalPlayerChar(gw, c)) {
                        float px = 0, py = 0, pz = 0;
                        bool hp = engine::readPos(c, &px, &py, &pz);
                        float gp = hp ? dist3(px, py, pz, out.x, out.y, out.z) : 0.0f;
                        logSquadFreeze(c, out, d, "stale-skip", hp, px, py, pz, now, gp);
                    }
                }
            }
            continue;
        }
        d.fresh = true;
        switch (d.interp.lastMode()) {
        case EntityInterp::SM_LERP:      ++interpLerp_;     break;
        case EntityInterp::SM_SINGLE:    ++interpSingle_;   break;
        case EntityInterp::SM_CLAMP_OLD: ++interpClampOld_; break;
        case EntityInterp::SM_EXTRAP:    ++interpExtrap_;   break;
        case EntityInterp::SM_SEG_SNAP:  ++interpSegSnap_;  break;
        default: break;
        }

        Character* c = engine::resolve(out);
        // Protocol 21: a streamed hand with NO local body is a host RUNTIME
        // spawn (roaming squad, dialog ambush - its hand exists only in the
        // host's session). If a proxy was already minted for it, drive THAT
        // body - this single translation point makes the proxy inherit the
        // entire world-NPC path below (AI-suspend, damage guard, combat,
        // down/death latches).
        // (Protocol 23 reuses the same translation point for RE-KEYED recruit
        // bodies, so the lookup also runs when only recruit sync is on.)
        bool viaProxy = false;
        if (!c) {
            std::map<Key, Character*>::iterator pit = proxyByKey_.find(it->first);
            if (pit != proxyByKey_.end()) { c = pit->second; viaProxy = true; }
        }
        // Join-authored squad tab: the owner's streamed container is not the
        // local platoon (each engine numbers independently). Without this the
        // 3rd player's units resolve to nothing, get suppressed, and vanish.
        if (!c && squadSync_) {
            std::pair<u32, u32> wireTab(out.hContainer, out.hContainerSerial);
            std::map<std::pair<u32, u32>, std::pair<u32, u32> >::iterator al =
                peerTabAlias_.find(wireTab);
            if (al != peerTabAlias_.end()) {
                Character* pcs[80];
                unsigned int np = engine::listPlayerChars(gw, pcs, 80);
                for (unsigned int pi = 0; pi < np; ++pi) {
                    if (!pcs[pi]) continue;
                    unsigned int mh[5];
                    if (!engine::readObjectHand(
                            reinterpret_cast<RootObject*>(pcs[pi]), mh))
                        continue;
                    if (mh[1] == al->second.first && mh[2] == al->second.second) {
                        c = pcs[pi];
                        viaProxy = true;
                        proxyByKey_[it->first] = c;
                        break;
                    }
                }
            }
        }
        // Phase 2 crash hardening: a minted proxy pointer can be freed by the
        // engine in the window between the ~1 Hz syncSpawns liveness sweep and
        // this 20 Hz drive (mint/zone churn on town/camp approach). Prove the
        // pointer is still live with a cheap SEH-guarded hand read BEFORE we
        // dereference it below; a dead read means the body was reaped, so unbind
        // and let the census/REQ machinery re-mint if the host still streams it.
        // Only minted proxies need this - engine::resolve() returns bodies from
        // the engine's own live lookup. targets_ is being iterated here, so we
        // only touch the OTHER maps and let the 30 s targets_ prune (or a clean
        // next-tick re-resolve) handle this key.
        if (viaProxy) {
            unsigned int lh[5];
            if (!engine::readHand(c, lh)) {
                char sb[160]; _snprintf(sb, sizeof(sb) - 1,
                    "[drive] STALE unbind hand=%u,%u,%u,%u,%u c=%p",
                    it->first.t, it->first.c, it->first.cs, it->first.i,
                    it->first.s, (void*)c);
                sb[sizeof(sb) - 1] = '\0'; coop::logLine(sb);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                if (nativeEpisode.matches(out)) nativeEpisode.retire();
#endif
                proxyByKey_.erase(it->first);
                spawnReq_.erase(it->first);   // allow a fresh REQ/mint cycle
                lifeSet(it->first, LIFE_UNKNOWN, "drive-stale");
                continue;
            }
        }
        if (!c) {
            // Unresolved-hand telemetry (Phase 0 diagnostics; logged even with
            // spawnSync off - spawn_probe baselines this failure mode). Once
            // per hand: these repeat every frame while the host fights an
            // enemy the join can't see.
            if (spawnLogged_.insert(it->first).second) {
                char b[160]; _snprintf(b, sizeof(b) - 1,
                    "[spawn] unresolved hand=%u,%u,%u,%u,%u pos=%.1f,%.1f,%.1f",
                    it->first.t, it->first.c, it->first.cs, it->first.i,
                    it->first.s, out.x, out.y, out.z);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
            if (spawnSync_) {
                UnresolvedHand& u = unresolvedHands_[it->first];
                u.x = out.x; u.y = out.y; u.z = out.z;
            }
            continue;
        }
        // Phase 0 crash breadcrumb (KENSHICOOP_DEBUG_DRIVE_TRAIL=1, OFF by
        // default = zero cost): name the PROXY-driven body just before we drive
        // it. CoopLog flushes every line, so the last flushed [drive] proxy line
        // before a hard crash identifies the body we touched - the UAF-on-stale-
        // proxy hypothesis (approach-town/camp mint churn). Native resolves are
        // save-stable and excluded to keep the trail focused on minted bodies.
        if (viaProxy) {
            static int driveTrail = -1;
            if (driveTrail < 0) {
                const char* e = getenv("KENSHICOOP_DEBUG_DRIVE_TRAIL");
                driveTrail = (e && e[0] == '1') ? 1 : 0;
            }
            if (driveTrail) {
                char tb[160]; _snprintf(tb, sizeof(tb) - 1,
                    "[drive] proxy hand=%u,%u,%u,%u,%u c=%p",
                    it->first.t, it->first.c, it->first.cs, it->first.i,
                    it->first.s, (void*)c);
                tb[sizeof(tb) - 1] = '\0'; coop::logLine(tb);
            }
        }
        // The host half of the tie-break. The publish-side echo guards make the
        // JOIN stop speaking for bodies the host owns; this stops the host
        // LISTENING about bodies it owns. Without both halves the host still
        // drove its own authored body from whatever the join had said about it
        // while continuing to publish it, so the join followed the host, the
        // host followed the join, and the same NPC wore a green DRV label on
        // both screens (observed 2026-08-08, run 215534: one Holy Sentinel over
        // two consecutive dumps).
        //
        // Asymmetric on purpose, and this is the whole reason it is safe. The
        // symmetric version of this check - both sides refusing streams for
        // cells they claim - was tried earlier the same day and reverted: a body
        // straddling a boundary sits in "our" cell on BOTH clients at once, so
        // both refused, both fell back to local AI, and the copies drifted apart
        // with nothing left to pull them together (world-NPC position parity
        // 0.751 -> 0.389, combat 0.51 -> 0.069). With only the host refusing,
        // the join always has someone to follow, so a contested body converges
        // on the host's copy instead of diverging.
        //
        // Judged on where OUR copy stands, not on the streamed position: the
        // sample is interpolated and can extrapolate across a boundary, and the
        // question being asked is about the body we are about to move.
        // Proxies are exempt: a minted body exists only because the peer streams
        // it and has no local AI to fall back on, so refusing to drive one just
        // strands it wherever it was minted.
        //
        // d.fresh is deliberately left ALONE. enforceHostAuthority builds its
        // 'keep' set from it, and keep is what stops a body being suppressed -
        // so clearing it here would have the host hide the very bodies it
        // authors and is simulating (run 220905: 'Holy Sentinel' missing from
        // 52 of the join's samples). Not driving a body and not knowing about it
        // are different statements; only the first one is meant here.
        if (cellAuth_ && localId_ == (u32)CELL_OWNER_HOST && !viaProxy &&
            !engine::isLocalPlayerChar(gw, c)) {
            float hx = 0.0f, hy = 0.0f, hz = 0.0f;
            if (engine::readPos(c, &hx, &hy, &hz) &&
                weAuthor(gw, localId_, hx, hz)) {
                ++hostDriveRefusals_;
                continue;
            }
        }
        drivenChars_.insert(c);
        drivenSeen_[c] = now; // recently-driven grace for the authority passes
        canonicalOf_[c] = it->first; // capture translation (combat subjects)
        debugMark(c, 0, "DRV");
        // A rest/combat detach re-containers the body; census then misses the
        // NEW hand and suppressNpc setVisible(false)'s it. Driving a hidden
        // copy is the "enemies blink in a fight" report - un-hide immediately.
        {
            for (std::map<Key, Character*>::iterator si = suppressed_.begin();
                 si != suppressed_.end(); ++si) {
                if (si->second == c) {
                    engine::restoreNpc(gw, c);
                    suppressed_.erase(si);
                    break;
                }
            }
        }

        // Say the translation out loud. A driven town NPC gets re-keyed the
        // moment a fight starts (separateIntoMyOwnSquad moves it into a fresh
        // local platoon and renumbers it), so every LOCAL enumeration - the
        // scenario's captureNpcs sweep included - reports it under a hand the
        // peer has never heard of. Nothing downstream could tell that from a
        // despawn: combat_kill read "victim vanished 14 s before the KO event"
        // as no post-event samples, for a run in which everything worked.
        {
            unsigned int lh[5] = { 0, 0, 0, 0, 0 };
            if (engine::readObjectHand(reinterpret_cast<RootObject*>(c), lh) &&
                (lh[3] != it->first.i || lh[4] != it->first.s ||
                 lh[0] != it->first.t || lh[1] != it->first.c ||
                 lh[2] != it->first.cs)) {
                Key lk; lk.t = lh[0]; lk.c = lh[1]; lk.cs = lh[2];
                lk.i = lh[3]; lk.s = lh[4];
                std::map<Key, Key>::iterator rk = rekeyLogged_.find(it->first);
                if (rk == rekeyLogged_.end() ||
                    (rk->second < lk) || (lk < rk->second)) {
                    rekeyLogged_[it->first] = lk;
                    char rb[160]; _snprintf(rb, sizeof(rb) - 1,
                        "[rekey] wire=%u,%u local=%u,%u localc=%u,%u",
                        it->first.i, it->first.s, lk.i, lk.s, lk.c, lk.cs);
                    rb[sizeof(rb) - 1] = '\0'; coop::logLine(rb);
                }
                // Keep driving THIS pointer under the streamed key. Otherwise
                // the next tick's resolve(old hand) fails, a proxy mints, and
                // the original is hidden - two meshes, one blinking.
                std::map<Key, Character*>::iterator px = proxyByKey_.find(it->first);
                if (px == proxyByKey_.end()) proxyByKey_[it->first] = c;
            }
        }

        // Every driven body is damage-guarded (locally-simulated hits must not
        // mutate the local-only medical model; outcomes arrive as host events).
        if (dmgGuard_) engine::addDamageGuard(c);

        // Owner-authoritative death veto (2026-07-15). The damage guard blocks
        // NEW melee wounds, but a lethal frame in an unguarded window (stream
        // stall past the starve-hold, above) or a non-melee source can still
        // flip this copy's local medical.dead - and the medical model is
        // local-only, so nothing reconciles it while the OWNER still reports the
        // body alive (no BODY_DEAD in the stream, no latched EVT_DEATH). That is
        // the "dead on one game, alive on the other" desync. Un-kill it: death
        // may only take hold on the peer via the owner's reliable EVT_DEATH.
        if (dmgGuard_ && !(out.bodyState & BODY_DEAD) && !d.deathLatched &&
            (engine::readBodyState(c) & BODY_DEAD)) {
            if (engine::vetoLocalDeath(c)) {
                char b[240]; _snprintf(b, sizeof(b) - 1,
                    "[death] veto hand=%u,%u wire5=%u,%u,%u,%u,%u",
                    out.hIndex, out.hSerial, it->first.t, it->first.c, it->first.cs, it->first.i, it->first.s);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
        }

        float ax, ay, az;
        bool haveActual = engine::readPos(c, &ax, &ay, &az);
        bool hostMoving = (out.cMoving != 0) || (out.cSpeed > MOVE_EPS);
        // Edge-detect the source teleport once per body per tick, before any of the
        // carve-outs can `continue` past it (see Driven::prevInterpMode).
        int  interpMode  = d.interp.lastMode();
        bool teleportEdge = (interpMode == EntityInterp::SM_SEG_SNAP) &&
                            (d.prevInterpMode != EntityInterp::SM_SEG_SNAP);
        d.prevInterpMode = interpMode;
        // A conscious bed pose (USE_BED / USE_BED_ORDER / SLEEP_ON_FLOOR) is a
        // STATIONARY anchored pose, but a sleeper streams currentlyMoving=1 (the
        // climb-in / in-bed idle sets the movement flag while cSpeed stays 0).
        // For a DRIVEN SQUAD member genuinelyMoving == hostMoving, so that flag
        // routes the sleeper down the walk/snap path - it gets position-snapped
        // to the streamed transform instead of reproducing the bed pose via
        // applyRest, so it STANDS on the bed instead of lying in it (manual
        // 2026-07-17, ~4/5 tries; the 1/5 that worked caught cMoving==0). A
        // bedded body is never walking: anchor it so the rest/pose path runs.
        if (engine::taskIsBedPose((int)out.task)) hostMoving = false;

        // Two drive regimes (see Engine::isLocalPlayerChar):
        //   * SQUAD member - a player-controlled body, inert when uncontrolled, so
        //     the engine obeys our move-order: true grounded walk-drive (Stage 3).
        //   * world NPC - fully AI-simulated locally, so a move-order gets fought;
        //     drive it kinematically (teleport wins as the last word) + mirror the
        //     host locomotion so it still animates. Grounded engine-walk + real
        //     sit/idle poses for NPCs arrive in Stage 5 (AI quiet-in-place).
        bool isSquad = engine::isLocalPlayerChar(gw, c);
#ifdef KENSHICOOP_NET_DIAG
        NpcPlacementProbe placement(!isSquad && proxyByKey_.count(it->first) != 0,
            c, out, d.interp, cfg_, d.lastSeenMs, d.streamOwner);
        placement.read("drive-entry", 0, out.x, out.y, out.z);
#endif

        // Join-dealt authoritative damage (protocol 45). The guard suppressed our
        // player-squad melee on this driven copy (cosmetic); drain the damage it
        // WOULD have dealt and stage it under the copy's canonical hand for
        // publishCombatHits to forward to the host (which owns the real body).
        // World NPCs only - a squad copy is a peer PC (PvP, out of scope), but we
        // still drain it so the engine-side accumulator stays bounded.
        if (reportCombat_) {
            float rf = 0.0f, rb = 0.0f;
            if (engine::takeReportedDamage(c, &rf, &rb) &&
                (rf > 0.0f || rb > 0.0f)) {
                PendingHit& ph = pendingHits_[it->first];
                ph.flesh += rf; ph.blood += rb;
            }
        }

        // ---- Phase A jail-observe (KENSHICOOP_JAIL_OBSERVE, read-only spike) ----
        // For a peer-owned captive (the join's jailed PC as driven on the host),
        // temporarily let the host's LOCAL sim run it unopposed: skip drive,
        // AI-suspend AND furniture self-heal, and log the full trajectory. This
        // reveals what the host guard's "put to work" actually does to the body
        // (does it relocate to a fixed work spot -> B-R, or walk a job round ->
        // B-W). The body is still damage-guarded (harmless) and in drivenChars_
        // (keeps host-authority suppression off) from above. Knob OFF by default.
        if (jailObserve_) {
            engine::FurnitureRead ofr;
            bool ofrOk = engine::readFurniture(c, &ofr) && ofr.valid;
            int localKindO = ofrOk ? ofr.kind : 0;
            int slaveO = engine::readSlaveState(c);
            bool captive = localKindO != 0 || slaveO > 0 ||
                           (out.bodyState & (BODY_IN_CAGE | BODY_CHAINED | BODY_IN_BED));
            if (captive) {
                int streamKindO = (out.bodyState & BODY_IN_BED) ? 1
                                : ((out.bodyState & BODY_IN_CAGE) ? 2
                                : ((out.bodyState & BODY_CHAINED) ? 3 : 0));
                // Log on any kind change, a >5u move, or every 500ms - enough to
                // reconstruct the cage -> work trajectory without flooding.
                JailObs& jo = jailObs_[it->first];
                float dx = ax - jo.x, dy = ay - jo.y, dz = az - jo.z;
                float moved2 = haveActual ? (dx*dx + dy*dy + dz*dz) : 0.0f;
                bool first = (jo.ms == 0);
                if (first || localKindO != jo.kind || moved2 > 25.0f ||
                    (now - jo.ms) >= 500) {
                    float step = (haveActual && !first) ? std::sqrt(moved2) : 0.0f;
                    jo.kind = localKindO; jo.ms = now;
                    if (haveActual) { jo.x = ax; jo.y = ay; jo.z = az; }
                    char b[256];
                    _snprintf(b, sizeof(b) - 1,
                        "[jail] OBSERVE hand=%u,%u localKind=%d streamKind=%d chained=%d "
                        "inWhat=%u,%u slave=%d task=%u raw=%u pos=%.1f,%.1f,%.1f step=%.1f",
                        out.hIndex, out.hSerial, localKindO, streamKindO,
                        (out.bodyState & BODY_CHAINED) ? 1 : 0,
                        ofrOk ? ofr.furn[3] : 0u, ofrOk ? ofr.furn[4] : 0u,
                        slaveO, out.task, out.rawTask,
                        haveActual ? ax : 0.0f, haveActual ? ay : 0.0f,
                        haveActual ? az : 0.0f, step);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                }
                // Do NOT drive / suspend / self-heal this body: let the host sim run it.
                d.parked = false; d.haveDest = false;
                if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
                continue;
            }
        }

        // ---- Stage 2: body-state override (down / KO / ragdoll / dead) --------
        // A body the host reports as down (on the ground) must NOT be walk-driven or
        // parked upright - reproducing locomotion on a corpse/KO is exactly the
        // "marching/sliding while down" artifact. Instead drop the local copy into
        // ragdoll and skip ALL locomotion + oracle work for it this tick. The local
        // medical/AI tries to wake the body when its KO timer lapses, so:
        //   - if the local body has actually stood back up, re-collapse it (knockDown
        //     re-triggers the ragdoll fall), else
        //   - top the KO timer EVERY tick (holdDown) so the timer never reaches 0 and
        //     the wake AI never fires - this kills the get-up/flop/ragdoll-spike
        //     flicker proactively instead of re-collapsing after the body stood.
        // When the host reports the body upright again, release the KO once.
        //
        // A reliable EVT_DEATH/EVT_KNOCKOUT latch (d.deathLatched/koLatched) FORCES
        // the down treatment even if this tick's (lossy) continuous sample momentarily
        // reads upright - the whole point of the reliable event is that the down/dead
        // transition is honoured regardless of a dropped batch. EVT_REVIVE clears it.
        //
        // ---- Carried carve-out (protocol 18) -----------------------------------
        // A body on someone's shoulder (streamed BODY_CARRIED, or LOCALLY attached
        // - the local pickup may lead/trail the stream by a beat) is transform-
        // owned by its local carry attach: the down override (knockDown/holdDown
        // + the 2u co-locate snap) would rip it off the shoulder and pin it to the
        // ground - the dragged/teleported-body artifact this feature fixes. Skip
        // the down path AND all locomotion driving for it this tick. koLatched is
        // deliberately NOT cleared: the body is still KO'd, and the hold re-engages
        // the tick after the local drop releases it.
        if (carrySync_) {
            engine::CarryRead lcr;
            bool locallyCarried = engine::readCarry(c, &lcr) && lcr.beingCarried;
            if (coop::bodyIsCarried(out.bodyState) || locallyCarried) {
                // Remember a KO'd passenger so the down path can re-assert the
                // moment the shoulder lets go. Sticky while carried: a lossy
                // bodyState batch must not disarm the bridge on the one tick it
                // matters. Cleared when the owner genuinely revives the passenger.
                if (coop::bodyIsDown(out.bodyState)) d.carriedDown = true;
                else if (d.fresh && !d.koLatched && !d.deathLatched &&
                         !coop::bodyIsDown(engine::readBodyState(c)))
                    d.carriedDown = false;
            }
            // The carve-out exists to protect a LOCAL SHOULDER ATTACH from the
            // down override, so it is the local attach - not the streamed bit -
            // that decides. Our copy's carrier ends its carry natively (an NPC
            // carrier keeps its local AI so the carry animates), and the streamed
            // BODY_CARRIED bit outlives that by a beat. Skipping on the streamed
            // bit alone left a body with no attach to protect standing upright at
            // the old shoulder spot, un-driven, until the bit cleared: carry_order
            // sampled it there (bs=0 at the exact carry position) while the owner
            // had already ragdolled the same body 21 u away (bs=3). The owner's
            // drop is atomic - detach and ragdoll in one call - so the peer must
            // not have an upright frame either. No attach, no carve-out: fall
            // through and let the down path knock it down and co-locate it.
            if (locallyCarried) {
                // Quiet the passenger's own AI like every other carve-out that
                // skips the drive (the furniture branch below, and the main path
                // at the walk-drive). This `continue` used to leave a driven
                // body self-deciding, so the tick the carrier drops it the local
                // AI is already mid-decision and walks it away from the streamed
                // drop point before the drive resumes. The suspend set is
                // rebuilt every tick, so it releases the moment the stream stops
                // reporting the body as carried.
                if (aiSuspend_) engine::addAiSuspend(c);
                d.parked = false; d.haveDest = false;
                if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
                if (isSquad) {
                    float gp = haveActual ? dist3(ax, ay, az, out.x, out.y, out.z) : 0.0f;
                    logSquadFreeze(c, out, d, "carry-skip", haveActual, ax, ay, az, now, gp);
                }
                continue;
            }
        }
        // ---- Furniture carve-out + self-heal (protocol 19) ----------------------
        // A body in a bed/cage (streamed BODY_IN_BED/BODY_IN_CAGE, or LOCALLY
        // occupying - the local placement may lead/trail the stream by a beat) is
        // transform-owned by its furniture attach: the down override and any
        // locomotion driving would rip it out onto the floor. Skip both.
        // Scoped AWAY from conscious bed poses (USE_BED / USE_BED_ORDER /
        // SLEEP_ON_FLOOR): those ride the validated L3 fixture-pose path
        // (bed_pose) - a sleeper streams the bed TASK, walks to the bed and
        // climbs in engine-natively; occupancy owns the task-less (unconscious
        // placement) case. The reliable enter/exit edges do the work; this
        // repairs the losses:
        //   * bit streamed but not locally occupied -> throttled enter into the
        //     nearest matching fixture at the streamed position (the continuous
        //     bit carries no furniture hand),
        //   * locally occupied after the stream stopped reporting the bit ->
        //     debounced local exit (a 1-batch blip must not eject a valid
        //     occupant - the carry-drop lesson).
        // Non-owner unlock guard (protocol 42): a shackled prisoner (isChained ->
        // BODY_CHAINED) can ALSO be in a cage/bed (IN_PRISON/IN_BED). readFurniture's
        // kind priority reports the cage (kind=2), so the occupancy self-heal below
        // only ever re-asserts the CAGE - never the shackle. A peer PC's local
        // lockpick (or AI break-out) then leaves the owner's prisoner UNLOCKED on
        // this peer while the owner still streams BODY_CHAINED (the reported "the
        // other client's PC unlocked the shackle" desync, cage2). Re-assert
        // setChainedMode INDEPENDENTLY of the furniture kind: remember the owner
        // (slaveOwner) while the driven copy is locally chained, and re-apply if it
        // has lost the chain. Scoped to the masked case (chained AND in a cage/bed);
        // a pole-only chained body is handled by the kind=3 self-heal below.
        if (chainSync_ && (out.bodyState & BODY_CHAINED) &&
            (out.bodyState & (BODY_IN_CAGE | BODY_IN_BED))) {
            engine::ShackleRead lsr;
            bool haveSr = engine::readShackle(c, &lsr) && lsr.valid;
            if (haveSr && lsr.chained &&
                (lsr.owner[3] != 0 || lsr.owner[4] != 0)) {
                for (int fi = 0; fi < 5; ++fi) d.chainOwner[fi] = lsr.owner[fi];
                d.haveChainOwner = true;
            }
            if (haveSr && !lsr.chained &&
                (now - d.chainHealTick) >= FURN_HEAL_MS) {
                d.chainHealTick = now;
                // Remembered owner if we have one, else the body's own slaveOwner
                // (furnHand=0) - covers a caged slave that activated unshackled.
                bool ok = d.haveChainOwner
                    ? engine::applyFurniture(gw, c, d.chainOwner, 3, true)
                    : engine::applyFurniture(gw, c, 0, 3, true);
                engine::endAction(c);
                char b[160]; _snprintf(b, sizeof(b) - 1,
                    "[furn] SHACKLE RELOCK occ=%u,%u owner=%u,%u src=%s ok=%d",
                    out.hIndex, out.hSerial, d.chainOwner[3], d.chainOwner[4],
                    d.haveChainOwner ? "remembered" : "slaveOwner", ok ? 1 : 0);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
        }
        if (furnSync_ && !engine::taskIsBedPose((int)out.task)) {
            // Chained/pole prisoner (protocol 41) rides this carve-out as
            // kind=3 (Character::isChained). Gated by chainSync_ so it can be
            // turned off without disabling bed/cage occupancy.
            int streamKind = (out.bodyState & BODY_IN_BED) ? 1
                           : ((out.bodyState & BODY_IN_CAGE) ? 2
                           : ((chainSync_ && (out.bodyState & BODY_CHAINED)) ? 3 : 0));
            engine::FurnitureRead lfr;
            bool haveFr = engine::readFurniture(c, &lfr);
            int localKind = (haveFr && lfr.valid) ? lfr.kind : 0;
            if (localKind == 3 && !chainSync_) localKind = 0;
            // A carry-to-bed transfer is authored by the carrier, not by the
            // passenger's stale pre-drop stream. Complete this one-shot handoff
            // before either fast-exit or the missing-bit self-heal can eject it.
            std::map<Key, CarryPlacement>::iterator placement = carryPlacements_.find(keyOf(out));
            if (placement != carryPlacements_.end() && placement->second.local &&
                placement->second.released) {
                CarryPlacement& cp = placement->second;
                // Only the owner's source-scoped ENTER acknowledgment consumes
                // a handoff; BODY_IN_BED cannot identify its particular bed.
                if (localKind != 1) {
                    carryPlacements_.erase(placement);
                } else {
                    bool sameFixture = !cp.pending;
                    if (cp.pending) {
                        sameFixture = true;
                        for (int fi = 0; fi < 5; ++fi)
                            if (cp.furn[fi] != lfr.furn[fi]) sameFixture = false;
                    }
                    if (sameFixture) {
                        if (!cp.pending) {
                            PendFurnEnter pe; pe.occ = keyOf(out); pe.kind = 1;
                            for (int fi = 0; fi < 5; ++fi) {
                                pe.furn[fi] = lfr.furn[fi]; cp.furn[fi] = lfr.furn[fi];
                            }
                            furnPeerPend_.push_back(pe); cp.pending = true;
                            coop::logLine("[furn] CARRY-BED handoff queued once");
                        }
                        if (aiSuspend_) engine::addAiSuspend(c);
                        d.furnNoSeeTick = 0; d.parked = false; d.haveDest = false;
                        if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
                        continue;
                    }
                    carryPlacements_.erase(placement);
                }
            }
            // Jail put-to-work desync spike (KENSHICOOP_JAIL_PROBE, read-only):
            // the DRIVEN view of a peer-owned captive (the host's copy of the
            // join's jailed PC). streamKind is what the owner reports;
            // localKind is where our copy actually sits. A streamKind=2/3 with
            // localKind=0 (or vice-versa) is the twitch. Pairs with side=own.
            if (jailProbe_ && (streamKind != 0 || localKind != 0)) {
                static std::map<Key, unsigned long> s_drvJailMs;
                Key jk = keyOf(out);
                std::map<Key, unsigned long>::iterator jt = s_drvJailMs.find(jk);
                if (jt == s_drvJailMs.end() || (now - jt->second) >= 250) {
                    s_drvJailMs[jk] = now;
                    int slave = engine::readSlaveState(c);
                    char jb[224];
                    _snprintf(jb, sizeof(jb) - 1,
                              "[jail] STATE side=drv hand=%u,%u streamKind=%d localKind=%d "
                              "chained=%d slaveOwner=%u,%u isSlave=%d task=%u raw=%u "
                              "pos=%.1f,%.1f,%.1f mv=%d",
                              out.hIndex, out.hSerial, streamKind, localKind,
                              (out.bodyState & BODY_CHAINED) ? 1 : 0,
                              lfr.furn[3], lfr.furn[4], slave, out.task, out.rawTask,
                              out.x, out.y, out.z, out.cMoving ? 1 : 0);
                    jb[sizeof(jb) - 1] = '\0'; coop::logLine(jb);
                }
            }
            // Remember the owner hand while locally chained, so a lost/late
            // reliable ENTER (or an AI break-out) can be re-applied below (the
            // continuous BODY_CHAINED bit carries no owner).
            if (localKind == 3) {
                for (int fi = 0; fi < 5; ++fi) d.chainOwner[fi] = lfr.furn[fi];
                d.haveChainOwner = (lfr.furn[3] != 0 || lfr.furn[4] != 0);
            }
            // Chained fall-through (world_parity 2026-07-17): kind=3 (chained)
            // is an EQUIP state, not a transform anchor - a working slave
            // walks its mining round while shackled, and the camp save starts
            // the PCs chained, so the hold below froze every chained body at
            // its entry position (the host's PC rendered 1600 u away on the
            // join) and - at rest - left the local copy's own queued job
            // running (the join's Leaf walked its local mining round while
            // the host mined in place: the hold skips applyRest, so the
            // host's task was never reproduced and the stale local task never
            // cleared). Keep only the CHAINED-STATE heal here (re-chain a
            // locally-unchained copy, throttled) and fall through: the
            // unified drive owns transform AND task for chained bodies (it
            // AI-suspends driven bodies itself; applyRest reproduces the
            // host's work pose at rest). Cage/bed (kinds 1-2) remain true
            // transform anchors below - BUT only when the OWNER streams them.
            if (streamKind == 3) {
                // Unvouched local bed/cage while the owner streams chained-
                // not-caged (world_parity camp, Flashbox): the host's guards
                // re-jail the peer-driven copy locally. The cage is a true
                // transform anchor, so parks/walks no-op against it, and the
                // throttled HEAL below lost the re-cage race under
                // FURN_HEAL_MS (run 20260806_100102: ten HEAL ENTER was=2
                // lines spanning the exact window of 54-148 u rest gaps,
                // collapsing to 1.2 u the moment the storm ended). Break the
                // unvouched seat EVERY tick - do not wait for the heal
                // throttle - and AI-suspend so the local sim cannot re-seat
                // the copy before the next drive tick. The chained-state
                // heal stays throttled below.
                if (haveFr && (localKind == 1 || localKind == 2)) {
                    int brokeKind = localKind;
                    bool broke = engine::applyFurniture(gw, c, lfr.furn,
                                                        localKind, false);
                    engine::endAction(c);
                    if (aiSuspend_) engine::addAiSuspend(c);
                    char bb[176]; _snprintf(bb, sizeof(bb) - 1,
                        "[furn] CAGE-BREAK occ=%u,%u was=%d stream=3 ok=%d "
                        "(unvouched)",
                        out.hIndex, out.hSerial, brokeKind, broke ? 1 : 0);
                    bb[sizeof(bb) - 1] = '\0'; coop::logLine(bb);
                    // Refresh so the re-chain heal below sees post-break state.
                    haveFr = engine::readFurniture(c, &lfr);
                    localKind = (haveFr && lfr.valid) ? lfr.kind : 0;
                    if (localKind == 3 && !chainSync_) localKind = 0;
                }
                if (haveFr && localKind != 3 &&
                    (now - d.furnHealTick) >= FURN_HEAL_MS) {
                    d.furnHealTick = now;
                    bool ok = d.haveChainOwner
                        ? engine::applyFurniture(gw, c, d.chainOwner, 3, true)
                        : engine::applyFurniture(gw, c, 0, 3, true);
                    engine::endAction(c);
                    char b[160]; _snprintf(b, sizeof(b) - 1,
                        "[furn] HEAL ENTER occ=%u,%u kind=3 was=%d ok=%d (fallthrough)",
                        out.hIndex, out.hSerial, localKind, ok ? 1 : 0);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                    // Jail spike (KENSHICOOP_JAIL_PROBE, read-only): quantify the
                    // re-seat as the user sees it. divergence = how far the local
                    // copy had drifted from the owner's streamed pos when we
                    // re-chained it (the visible teleport magnitude); localStep =
                    // how far our copy moved since last tick while nominally
                    // seated (>0 => the driven copy's OWN local AI is walking it -
                    // the "exit cage to run" half of the oscillation).
                    if (jailProbe_) {
                        float dvg = haveActual ? std::sqrt(
                            (ax-out.x)*(ax-out.x)+(ay-out.y)*(ay-out.y)+(az-out.z)*(az-out.z)) : 0.0f;
                        float lstep = (haveActual && d.haveActual) ? std::sqrt(
                            (ax-d.lx)*(ax-d.lx)+(ay-d.ly)*(ay-d.ly)+(az-d.lz)*(az-d.lz)) : 0.0f;
                        char s[192]; _snprintf(s, sizeof(s) - 1,
                            "[jail] SNAP hand=%u,%u kind=3 was=%d divergence=%.1f localStep=%.1f ok=%d",
                            out.hIndex, out.hSerial, localKind, dvg, lstep, ok ? 1 : 0);
                        s[sizeof(s) - 1] = '\0'; coop::logLine(s);
                    }
                }
            } else if (streamKind != 0) {
                d.furnNoSeeTick = 0;
                // A jailed/bedded DRIVEN body must not run its own decision layer.
                // A CONSCIOUS caged squad member (an arrested player) otherwise
                // "releases from jail", fights the guards and walks out of the cage
                // while the self-heal re-seats it every FURN_HEAL_MS - the "teleported
                // in and out of jail" oscillation (2026-07-15). Squad members are
                // normally never AI-suspended (the !isSquad gate on the locomotion
                // path below), but a body the host is holding IN furniture is the
                // exception: suspend its decisions so it stays put. The suspend set is
                // rebuilt every drive tick, so this self-clears the moment the host
                // stops streaming the furniture bit (body released) and its AI resumes.
                if (aiSuspend_) engine::addAiSuspend(c);
                if (haveFr && localKind != streamKind &&
                    (now - d.furnHealTick) >= FURN_HEAL_MS) {
                    d.furnHealTick = now;
                    // Chain (kind 3) has no searchable building and needs the
                    // OWNER: re-apply setChainedMode with the remembered owner,
                    // or - for a prisoner that spawned into interest already
                    // UNCHAINED (no owner ever remembered) - via its OWN
                    // slaveOwner (furnHand=0, set from the shared save). Without
                    // this fallback an obedient working slave that activated
                    // unshackled+jobless on the join was never re-locked and its
                    // local AI fled, drawing the join guards into a chase the host
                    // never saw (manual 2026-07-17, camp working prisoners).
                    // Cages/beds re-find the nearest matching fixture by name.
                    bool ok = (streamKind == 3)
                        ? (d.haveChainOwner
                           ? engine::applyFurniture(gw, c, d.chainOwner, 3, true)
                           : engine::applyFurniture(gw, c, 0, 3, true))
                        : engine::enterFurnitureNearPos(
                            gw, c, streamKind, out.x, out.y, out.z, FURN_MATCH_DIST);
                    // applyFurniture cancels the previous job before native attach.
                    // Never endAction after entering: that can end the new bed action.
                    char b[160]; _snprintf(b, sizeof(b) - 1,
                        "[furn] HEAL ENTER occ=%u,%u kind=%d ok=%d",
                        out.hIndex, out.hSerial, streamKind, ok ? 1 : 0);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                    { char q[160]; _snprintf(q, sizeof(q) - 1,
                        "[furn] cage-quiet occ=%u,%u kind=%d",
                        out.hIndex, out.hSerial, streamKind);
                      q[sizeof(q) - 1] = '\0'; coop::logLine(q); }
                    // Jail spike (see kind=3 SNAP above): divergence = teleport
                    // magnitude of this re-seat; localStep = drift since last tick
                    // while nominally in the cage/bed (>0 => local AI walked it).
                    if (jailProbe_) {
                        float dvg = haveActual ? std::sqrt(
                            (ax-out.x)*(ax-out.x)+(ay-out.y)*(ay-out.y)+(az-out.z)*(az-out.z)) : 0.0f;
                        float lstep = (haveActual && d.haveActual) ? std::sqrt(
                            (ax-d.lx)*(ax-d.lx)+(ay-d.ly)*(ay-d.ly)+(az-d.lz)*(az-d.lz)) : 0.0f;
                        char s[192]; _snprintf(s, sizeof(s) - 1,
                            "[jail] SNAP hand=%u,%u kind=%d was=%d divergence=%.1f localStep=%.1f ok=%d",
                            out.hIndex, out.hSerial, streamKind, localKind, dvg, lstep, ok ? 1 : 0);
                        s[sizeof(s) - 1] = '\0'; coop::logLine(s);
                    }
                }
                d.parked = false; d.haveDest = false;
                if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
                continue;
            } else if (localKind == 1 && hostMoving) {
                // Bed fast-exit (conscious sleep wake): a bed pose has NO
                // reliable EXIT edge (publishOwned suppresses furniture edges
                // while taskIsBedPose), so a host that wakes and WALKS would
                // otherwise leave the join copy frozen in bed until the
                // FURN_EXIT_MS debounce - and a conscious bed sleeper is never
                // AI-suspended, so its local AI can re-sleep it in the gap
                // ("stays sleeping" desync, pole save 2026-07-17). The host
                // genuinely moving is an unambiguous "left the bed" signal (a
                // caged/chained body - kind 2/3 - never moves, so this can't
                // false-trigger there and they stay on the debounce): eject NOW,
                // drop the in-progress sleep action, release the held pose, and
                // FALL THROUGH (no continue) so the unified drive follows the
                // host this same tick.
                bool ok = engine::applyFurniture(gw, c, lfr.furn, 1, false);
                engine::endAction(c);
                d.furnNoSeeTick = 0;
                d.taskApplied = false; d.issuedTask = TASK_NONE; d.taskNoneTick = 0;
                char bfe[160]; _snprintf(bfe, sizeof(bfe) - 1,
                    "[furn] BED FAST-EXIT occ=%u,%u ok=%d hostMoving=1",
                    out.hIndex, out.hSerial, ok ? 1 : 0);
                bfe[sizeof(bfe) - 1] = '\0'; coop::logLine(bfe);
            } else if (localKind != 0) {
                // Third-party placement authority (protocol 36): a HOST-sim
                // actor (a guard jailing an arrested player) put this PEER-
                // OWNED squad body into furniture. The occupant's owner never
                // sees the action, so the occupant-owner ENTER can't fire -
                // the owner's stream keeps reporting no bit and the debounced
                // HEAL EXIT below ejected the body every 3 s ("the host kept
                // taking it out of the cage", 2026-07-09). The host is the
                // world authority for NPC actions: author the ENTER for the
                // owner (buffered; publishOwned sends), HOLD the self-heal
                // exit while it crosses, and re-author every FURN_PEER_MS
                // until the owner's stream carries the bit. KO'd/down bodies
                // only - a conscious voluntary use stays owner-authored, which
                // (protocol 53) is why the crawlers are excluded by name: a
                // crippled body reads Character::isDown() while conscious, so
                // plain bodyIsDown would have us author bed-enters for someone
                // who crawled past a bed under their own control.
                bool downish = coop::bodyDownNotCrawling(out.bodyState) ||
                               d.koLatched || d.deathLatched ||
                               coop::bodyDownNotCrawling(engine::readBodyState(c));
                if (streamNpcs_ && isSquad && downish) {
                    if (d.furnPeerTick == 0 || (now - d.furnPeerTick) >= FURN_PEER_MS) {
                        d.furnPeerTick = now;
                        PendFurnEnter pe;
                        pe.occ = keyOf(out);
                        for (int fi = 0; fi < 5; ++fi) pe.furn[fi] = lfr.furn[fi];
                        pe.kind = localKind;
                        furnPeerPend_.push_back(pe);
                        char b[160]; _snprintf(b, sizeof(b) - 1,
                            "[furn] PEER-ENTER author occ=%u,%u furn=%u,%u kind=%d",
                            out.hIndex, out.hSerial, lfr.furn[3], lfr.furn[4],
                            localKind);
                        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                    }
                    d.furnNoSeeTick = 0; // never self-heal-eject a host placement
                    d.parked = false; d.haveDest = false;
                    if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
                    continue;
                }
                if (d.furnNoSeeTick == 0) {
                    d.furnNoSeeTick = now;
                } else if ((now - d.furnNoSeeTick) > FURN_EXIT_MS) {
                    d.furnNoSeeTick = 0;
                    bool ok = engine::applyFurniture(gw, c, lfr.furn, localKind, false);
                    char b[160]; _snprintf(b, sizeof(b) - 1,
                        "[furn] HEAL EXIT occ=%u,%u kind=%d ok=%d",
                        out.hIndex, out.hSerial, localKind, ok ? 1 : 0);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                }
                // Still locally attached this tick: hold off all driving until
                // the debounced exit (or a fresh stream bit) resolves it.
                d.parked = false; d.haveDest = false;
                if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
                continue;
            } else {
                d.furnNoSeeTick = 0;
            }
        }
        // ---- Crawl carve-out (protocol 53) -------------------------------------
        // A crippled body is DOWN by Character::isDown() but CONSCIOUS and moving
        // under its own power. Without this it took the down path below, which
        // knockDown/holdDown-pins it and teleport-co-locates it every tick, so the
        // copy lay motionless while its owner crawled away - the reported bug -
        // and it never reached the posture apply or the walk drive at all.
        // Same shape as the carried/furniture carve-outs above: decided BEFORE the
        // down test, from the streamed prone field rather than a local guess.
        // It also overrides a stale koLatched on purpose: the crawler IS the proof
        // that the body woke up, and the latch would otherwise hold it down until
        // an EVT_REVIVE that the pre-53 edge detector never sent. deathLatched
        // still wins absolutely - a corpse does not crawl.
        bool crawling = proneSync_ && coop::bodyIsCrawling(out.bodyState) &&
                        !d.deathLatched;
        // A latched EVT_DEATH/EVT_KNOCKOUT forces the down treatment every tick,
        // which is what keeps a corpse pinned. That latch lives on this Driven
        // record, so it MUST survive a hand re-key - rekeyPeerBody carries
        // deathLatched/koLatched from the old key onto the new one (2026-07-15);
        // without that carry a dead body that re-containers would fall through
        // to the drive path below and the local AI would stand it back up.
        // d.carriedDown is the drop-transient bridge (armed in the carried carve-out):
        // it forces the down treatment on the release tick even when BOTH the streamed
        // and local samples momentarily read upright mid-fall. It is a one-shot - the
        // moment the body reads down again the bridge has done its job and clears.
        if (!crawling &&
            (coop::bodyIsDown(out.bodyState) || d.deathLatched || d.koLatched ||
             d.carriedDown)) {
            unsigned short localBs = engine::readBodyState(c);
            if (!coop::bodyIsDown(localBs)) engine::knockDown(c, true);
            else                          { engine::holdDown(c); d.carriedDown = false; }
            // A ragdoll/KO falls independently on each client (and the join's local
            // AI may have walked the body elsewhere before the down state arrived),
            // so co-locate it with the host's down position when it has drifted.
            // Teleport (not walk) - a limp body has no gait to preserve.
            if (haveActual && dist3(ax, ay, az, out.x, out.y, out.z) > 2.0f) {
#ifdef KENSHICOOP_NET_DIAG
                placement.read("down-raw-vis-hk-interp", -1, out.x,out.y,out.z);
#endif
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                const int episodeDecisions=(d.deathLatched?1:0)|(d.koLatched?2:0)|
                    (d.downApplied?4:0)|(d.carriedDown?8:0)|(crawling?16:0)|
                    (coop::bodyIsDown(localBs)?32:0);
                nativeEpisode.read(this,gw,readyLoadIdOut_,5,"down-raw-vis-hk-interp",c,out,true,d.interp,cfg_,
                    episodeDecisions,true,out.x,out.y,out.z);
                const int episodeRaw=engine::applyRaw(c,out)?1:0;
                const int episodeVis=engine::teleportVisual(c,out.x,out.y,out.z,out.heading)?1:0;
                const int episodeHk=engine::applyHavokPos(c,out.x,out.y,out.z)?1:0;
                nativeEpisode.read(this,gw,readyLoadIdOut_,6,"down-raw-vis-hk-interp",c,out,true,d.interp,cfg_,
                    episodeDecisions,true,out.x,out.y,out.z,-1,episodeRaw,episodeVis,episodeHk);
#else
                engine::applyRaw(c, out);
                engine::teleportVisual(c, out.x, out.y, out.z, out.heading);
                engine::applyHavokPos(c, out.x, out.y, out.z);
#endif
#ifdef KENSHICOOP_NET_DIAG
                placement.read("down-raw-vis-hk-interp", 1, out.x,out.y,out.z);
#endif
            }
            d.downApplied = true;
            d.parked = false; d.haveDest = false;
            if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
            if (isSquad) {
                float gp = haveActual ? dist3(ax, ay, az, out.x, out.y, out.z) : 0.0f;
                logSquadFreeze(c, out, d, "down-skip", haveActual, ax, ay, az, now, gp);
            }
            continue;
        }
        if (d.downApplied) {
            engine::knockDown(c, false); // host says upright again -> stand back up
            d.downApplied = false;
            // Carry/ragdoll tore the walk capsule; without restore the nametag
            // (CharMovement) runs and the mesh stays at the last drop.
            engine::restoreMovement(c);
#ifdef KENSHICOOP_NET_DIAG
            placement.read("revive-raw-vis-hk-interp", -1, out.x,out.y,out.z);
#endif
            engine::applyRaw(c, out);
            engine::teleportVisual(c, out.x, out.y, out.z, out.heading);
            engine::applyHavokPos(c, out.x, out.y, out.z);
#ifdef KENSHICOOP_NET_DIAG
            placement.read("revive-raw-vis-hk-interp", 1, out.x,out.y,out.z);
#endif
            d.visFollowMs = now + 4000;
        }

        // ---- Stealth posture (protocol 20) -------------------------------------
        // Continuous mode apply: the streamed BODY_SNEAK bit IS Character::
        // stealthMode on the owner, so a difference on the local copy just
        // re-runs the engine's own setStealthMode (sneak-walk + stealthUpdate
        // scanning, all native). Reached only by an upright, un-carried,
        // un-occupied body (the branches above continue out), so a KO'd or
        // bedridden copy is never stealth-toggled. Throttled: a copy whose
        // engine keeps clearing the mode (combat) re-applies at 1 Hz, not per
        // frame.
        if (stealthSync_) {
            bool want  = coop::bodySneaking(out.bodyState);
            int  local = engine::readStealthMode(c);
            if (local >= 0 && ((local != 0) != want) &&
                (d.sneakTick == 0 || (now - d.sneakTick) >= SNEAK_APPLY_MS)) {
                d.sneakTick = now;
                bool ok = engine::applyStealth(c, want);
                char b[128]; _snprintf(b, sizeof(b) - 1,
                    "[sneak] APPLY hand=%u,%u on=%d ok=%d",
                    out.hIndex, out.hSerial, want ? 1 : 0, ok ? 1 : 0);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
        }

        // ---- Prone posture (protocol 53) ---------------------------------------
        // The streamed prone FIELD is the owner's Character::_currentProneState
        // exactly, so a difference on the local copy just re-runs the engine's own
        // setProneState. This is the half BODY_CRAWL could never supply: that bit
        // is isStealthModeOrCrawling, true for the sneak toggle AND an injured
        // crawl, so it names no posture to apply - and it must never be routed to
        // setStealthMode (that would put a crawler in sneak MODE, changing who can
        // see it, and its own next capture would then publish a fake BODY_SNEAK).
        // Without this a crippled crawler fails the down test (correctly - it moves
        // under its own power), fails the sneak test, and is driven by the upright
        // walk path below.
        //
        // Reached only by an upright-ish, un-carried, un-occupied, un-chained body
        // (every branch above continues out), so PS_KO / PS_PLAYING_DEAD bodies
        // stay the down path's property along with its death/KO latches. Throttled
        // like the sneak apply: a copy whose engine re-derives the posture from its
        // own medical model re-poses at 1 Hz rather than being fought per frame.
        // The crippled FLAG that gait selection actually reads is applied by the
        // medical channel (MED_CRIPPLED); posing without it renders upright.
        if (proneSync_) {
            u8  want  = coop::bodyProne(out.bodyState);
            int local = engine::readProneState(c);
            if (local >= 0 && local != (int)want &&
                (d.proneTick == 0 || (now - d.proneTick) >= PRONE_APPLY_MS)) {
                d.proneTick = now;
                bool ok = engine::applyProneState(c, (int)want);
                char b[128]; _snprintf(b, sizeof(b) - 1,
                    "[prone] APPLY hand=%u,%u want=%u was=%d ok=%d",
                    out.hIndex, out.hSerial, (unsigned)want, local, ok ? 1 : 0);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
        }

        // ---- Stage 3c: combat override (melee) --------------------------------
        // The host streams a combat INTENT (task == TASK_COMBAT_MELEE for an ACTIVE
        // attacker, TASK_COMBAT_WAIT for one queued by the AttackSlotManager; subject
        // = the attack target's hand). Reproduce the cause: order the local copy to
        // melee the same resolved target and let the join's own engine run the fight
        // (draw, swing, footwork) - the proven "replicate the intent" path.
        // A WAITING combatant is a STANCE, not a failed attack: its copy holds the
        // goal and menaces in the ring, and is never re-issued on a timer (each
        // re-issue clearGoals-resets the local AI - THE teleporting-crowd artifact).
        // Re-issues happen only on a new episode, a target change, or an ACTIVE copy
        // that disengaged, with exponential backoff. Positional drift is corrected in
        // graded bands (leave / walk-converge / logged teleport). Combatants skip the
        // AI-suspend path below (their AI must run to animate), reached only via this
        // early `continue`.
        // Extend the opt-in npc-pair evidence at the actual dispatch sites. Fixed
        // storage and hard budgets keep native diagnostics bounded for long runs.
        static int pairTrace = -1;
        if (pairTrace < 0) {
            const char* v = getenv("KENSHICOOP_NPC_PAIR_TRACE");
            pairTrace = (v && v[0] == '1') ? 1 : 0;
        }
        // Keep this iteration's combat eligibility after the disarm branch clears
        // combatArmed; the opt-out must not read even diagnostic episode state.
        const bool traceCombatEpisode = pairTrace && !isSquad && d.combatArmed;
        auto traceNpc = [&](const char* path, int result, bool force) {
            if (!pairTrace || isSquad) return;
            if (!proxyByKey_.count(it->first) && !traceCombatEpisode &&
                !coop::taskIsCombat(out.task)) return;
            struct Pending { Character* actor; unsigned long tick; };
            static Pending pending[32] = {};
            Pending* actorPending = 0;
            Pending* emptyPending = 0;
            for (unsigned int n=0; n<32; ++n) {
                if (pending[n].actor == c) { actorPending=&pending[n]; break; }
                if (!pending[n].actor && !emptyPending) emptyPending=&pending[n];
            }
            const bool snapPost = !strcmp(path,"combat-snap-post");
            Pending* consumePending = 0;
            if (snapPost) {
                // Coalesce repeated snaps without losing an older, unadmitted
                // next-drive marker, and never rename the snap-post itself.
                if (!actorPending && emptyPending) {
                    emptyPending->actor=c; emptyPending->tick=now;
                }
            } else if (!force && actorPending && now != actorPending->tick) {
                path="combat-snap-next-drive"; force=true;
                consumePending=actorPending;
            }
            struct Slot {
                Character* actor; unsigned long tick; unsigned int count;
                const char* path; unsigned short task;
            };
            static Slot slots[256] = {};
            static unsigned int total = 0;
            if (total >= 2048) return;
            Slot* slot = 0;
            Slot* empty = 0;
            for (unsigned int n = 0; n < 256; ++n) {
                if (slots[n].actor == c && !strcmp(slots[n].path, path)) {
                    slot = &slots[n]; break;
                }
                // Routine paths cannot occupy the 128 operation-only slots.
                if (!slots[n].actor && !empty && (force || n < 128))
                    empty = &slots[n];
            }
            if (!slot) slot = empty;
            if (!slot || slot->count >= 24) return;
            const bool transition = slot->actor && slot->task != out.task;
            const bool important = force || transition;
            // Within the unchanged 2048/24 caps, leave the upper half for
            // operations and task transitions, not endless rest/suspend repeats.
            if (!important && (total >= 1024 || slot->count >= 12)) return;
            if (!force && slot->actor && !transition &&
                now - slot->tick < 1000) return;
            slot->actor = c; slot->tick = now; slot->path = path;
            slot->task = out.task; ++slot->count; ++total;
            if (consumePending) consumePending->actor=0;
            engine::CombatRead cr = {};
            engine::DriveProbe pr = {};
            unsigned int h[5] = {};
            bool read = engine::readCombat(c, &cr);
            bool probe = engine::readDriveProbe(c, &pr);
            ObjectHand localHand;
            if (engine::charHandOf(c, localHand)) localHand.toObjOrder(h);
            EntityState newest = {};
            bool latest = d.interp.latest(cfg_, &newest, 0, 0, 0);
            char b[1400];
            _snprintf(b, sizeof(b)-1,
                "[npc-pair-life] now=%lu sample=%lu age=%lu owner=%u path=%s r=%d key=%u,%u,%u,%u,%u local=%u,%u,%u,%u,%u task=%u raw=%u target=%u,%u,%u,%u,%u read=%d native=%d,%d,%d,%d,%d,%d ntarget=%u,%u,%u,%u,%u armed=%d orders=%u seen=%lu hold=%lu orderAge=%lu snapAge=%lu over=%lu parked=%d applied=%d issued=%u trusted=%d driven=%d suspendAdd=%d poseRead=%d actual=%d pos=%.2f,%.2f,%.2f samplePos=%.2f,%.2f,%.2f latest=%d:%.2f,%.2f,%.2f mv=%.2f,%.2f,%.2f hk=%.2f,%.2f,%.2f seg=%lu speed=%.2f teleport=%d",
                now, d.interp.lastArrivalMs(), now-d.lastSeenMs, d.streamOwner,
                path, result, it->first.t,it->first.c,it->first.cs,it->first.i,it->first.s,
                h[0],h[1],h[2],h[3],h[4],out.task,out.rawTask,
                out.sType,out.sContainer,out.sContainerSerial,out.sIndex,out.sSerial,
                read?1:0,cr.inCombat?1:0,cr.modeActive?1:0,cr.underMelee?1:0,
                cr.ranged?1:0,cr.waiting?1:0,cr.swordState,
                cr.target[0],cr.target[1],cr.target[2],cr.target[3],cr.target[4],
                d.combatArmed?1:0,d.combatOrders,d.combatSeenTick,now-d.combatSeenTick,
                now-d.combatTick,now-d.combatSnapTick,d.combatOverTick,
                d.parked?1:0,d.taskApplied?1:0,d.issuedTask,d.trusted?1:0,
                drivenChars_.count(c)?1:0, aiSuspend_ && !strcmp(path,"suspend-add")?1:0,
                probe?1:0,haveActual?1:0,ax,ay,az,out.x,out.y,out.z,
                latest?1:0,newest.x,newest.y,newest.z,pr.mvX,pr.mvY,pr.mvZ,
                pr.hkX,pr.hkY,pr.hkZ,d.interp.lastSegMs(),out.cSpeed,teleportEdge?1:0);
            b[sizeof(b)-1] = '\0'; coop::logLine(b);
            // Companion stays small; canonical target comes from the untouched
            // newest stream, whereas target above is the selected local order.
            Key opponent; opponent.t=newest.sType; opponent.c=newest.sContainer;
            opponent.cs=newest.sContainerSerial; opponent.i=newest.sIndex; opponent.s=newest.sSerial;
            Character* tc = latest && coop::taskIsCombat(newest.task) ? resolveEventChar(opponent) : 0;
            float tx=0,ty=0,tz=0,px=0,py=0,pz=0,pelvis=0;
            int idle=-1,crouch=-1,task=-1;
            bool targetPose=tc && engine::readPose(tc,&tx,&ty,&tz,0);
            bool nativePose=engine::readPose(c,&px,&py,&pz,0);
            bool taskRead=engine::readPoseState(c,&pelvis,&idle,&crouch,&task);
            _snprintf(b,sizeof(b)-1,
                "[npc-pair-detail] now=%lu sample=%lu path=%s key=%u,%u,%u,%u,%u source=interp newestTask=%u,%u wireTarget=%u,%u,%u,%u,%u opponentPose=%d:%.2f,%.2f,%.2f nativePose=%d:%.2f,%.2f,%.2f delta=%.2f,%.2f,%.2f nativeTask=%d:%d moving=%d haveDest=%d soft=%.2f snap=%.2f big=%.2f convergeMs=%lu disarmMs=%lu",
                now,d.interp.lastArrivalMs(),path,it->first.t,it->first.c,it->first.cs,it->first.i,it->first.s,
                newest.task,newest.rawTask,opponent.t,opponent.c,opponent.cs,opponent.i,opponent.s,
                targetPose?1:0,tx,ty,tz,nativePose?1:0,px,py,pz,
                px-out.x,py-out.y,pz-out.z,taskRead?1:0,task,pr.curMoving?1:0,
                d.haveDest?1:0,combatSoftDist_,combatSnapDist_,combatBigSnapDist_,
                combatConvergeMs_,(unsigned long)COMBAT_DISARM_MS);
            b[sizeof(b)-1]=0; coop::logLine(b);
        };
        if (coop::taskIsCombat(out.task)) {
            // The streamed SUBJECT is the target's hand in the PEER's key space.
            // A body this client minted as a proxy lives under a different local
            // hand (that is what the [rekey] line records), so applyCombat's raw
            // resolve missed and returned r=1 on every re-issue - the peer's
            // attacker just stood there while it swung on the other machine
            // (session 20:08, wire target 1,2475097600 = local 1,3468139776:
            // r=1 localFight=0 for the whole fight). The publish side already
            // translates the other way ("[combat] CAP xlate"); this is the
            // matching apply-side hop. Rewrite once, up front, so the order,
            // the wrong-target check and the re-target bookkeeping below all
            // speak the same key space - comparing a local engine read against
            // a wire hand is a false "wrong target" and clearGoals-thrashes the
            // copy out of the fight it was already in.
            {
                Key tk; tk.t = out.sType; tk.c = out.sContainer;
                tk.cs = out.sContainerSerial; tk.i = out.sIndex; tk.s = out.sSerial;
                Character* tc = resolveEventChar(tk);
                ObjectHand lh;
                if (tc && engine::charHandOf(tc, lh) &&
                    (lh.index != out.sIndex || lh.serial != out.sSerial ||
                     lh.type != out.sType || lh.container != out.sContainer ||
                     lh.containerSerial != out.sContainerSerial)) {
                    std::map<Key, unsigned long>::iterator xt =
                        combatTgtXlateMs_.find(tk);
                    if (xt == combatTgtXlateMs_.end() || (now - xt->second) >= 2000) {
                        combatTgtXlateMs_[tk] = now;
                        char b[200]; _snprintf(b, sizeof(b) - 1,
                            "[combat] APPLY xlate hand=%u,%u tgt wire=%u,%u,%u,%u,%u"
                            " -> local=%u,%u,%u,%u,%u",
                            out.hIndex, out.hSerial,
                            tk.t, tk.c, tk.cs, tk.i, tk.s,
                            lh.type, lh.container, lh.containerSerial,
                            lh.index, lh.serial);
                        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                    }
                    out.sType = lh.type; out.sContainer = lh.container;
                    out.sContainerSerial = lh.containerSerial;
                    out.sIndex = lh.index; out.sSerial = lh.serial;
                }
            }
            bool hostWaiting = coop::taskIsCombatWait(out.task);
            d.combatSeenTick = now; // feeds the disarm debounce below
            traceNpc("combat-seen-refresh", 0, false);
            // Do NOT separateIntoMyOwnSquad here. Re-containering the body
            // breaks the streamed hand: resolve() misses, a proxy mints on
            // top of the original, and suppressNpc hides the first copy -
            // enemies blink in and out of the brawl. applyCombat's unprovoked
            // melee order already outranks town AI; the re-issue loop covers
            // a steal. Squad members were already never detached (hand identity).
            engine::CombatRead lc;
            // modeActive is the STABLE engaged read; isInCombatMode flickers off
            // between combo sections and slot rotations (the crowd lesson).
            bool localFighting = engine::readCombat(c, &lc) &&
                                 (lc.inCombat || lc.modeActive);
            // The copy is engaged with the WRONG body (the local brawl grabbed it).
            bool wrongLocalTgt = localFighting && lc.hasTarget &&
                (lc.target[3] != out.sIndex || lc.target[4] != out.sSerial);
            // The host retargeted since our last order.
            bool tgtChanged = d.combatArmed &&
                (d.combatTgtIdx != out.sIndex || d.combatTgtSer != out.sSerial);
            // Backoff: 1.5 s base, doubling per re-issue in this episode, 6 s cap -
            // a copy that legitimately cannot engage is not AI-reset forever.
            unsigned long interval = COMBAT_REISSUE_MS;
            if (d.combatOrders > 1) {
                unsigned int shift = d.combatOrders - 1;
                if (shift > 2) shift = 2;
                interval = COMBAT_REISSUE_MS << shift;
                if (interval > COMBAT_REISSUE_MAX_MS) interval = COMBAT_REISSUE_MAX_MS;
            }
            bool reissue = false;
            if (!d.combatArmed) {
                reissue = true;
                d.combatOrders = 0; // new episode: backoff restarts
            } else if (tgtChanged && (now - d.combatTick) >= COMBAT_REISSUE_MS) {
                reissue = true;     // retarget promptly (base throttle, no backoff)
            } else if ((wrongLocalTgt || (!hostWaiting && !localFighting)) &&
                       (now - d.combatTick) >= interval &&
                       d.combatOrders <= COMBAT_REISSUE_CAP) {
                // Active copy disengaged / fighting the wrong body - and the
                // WAIT -> MELEE promotion case (the slot rotates every few
                // seconds, so promotions recur: backoff applies, and after
                // COMBAT_REISSUE_CAP failed attempts the copy is left to the
                // position bands - a template that won't fight here (fear,
                // blocked ring spot) must not be clearGoals-reset all fight;
                // that WAS the artifact. The backoff counter deliberately
                // never resets mid-episode: local engagement flickers (combo
                // gaps), and a flicker-reset defeated the backoff (measured:
                // 30 orders/hand, every one at the base interval).
                reissue = true;
            }
            if (reissue) {
                // A seat-INJECTED copy (applyRest committed a player order at the
                // stool) ignores the goal-path attack: player orders outrank AI
                // goals, so the body stays seated and the fight never starts (run
                // 014713: the pre-seated striker re-ordered 15x, localFight=0 all
                // window). Flush the order via the order-path attack, once.
                bool breakSeat = d.taskApplied || d.issuedTask != TASK_NONE;
                // Engagement escalation (world_parity camp, run 005538): a
                // driven guard beating a locally PLAYER-OWNED body (escaped
                // prisoner PC) accepted the goal-path attack (r=2) every
                // reissue but never engaged - its running local AI re-decides
                // against fighting the player squad and drops the goal. After
                // a failed goal-path episode, flush via the ORDER path too
                // (player orders outrank AI goals - the seat-injection
                // precedent). Backoff-throttled like every reissue.
                if (!breakSeat && !hostWaiting && !localFighting &&
                    d.combatOrders >= 1)
                    breakSeat = true;
                // Wrong-target divergence (Phase 3, 2026-07-16): the local brawl
                // grabbed a DIFFERENT body than the host reports. Drop the wrong
                // lock before re-ordering so the engine re-acquires the host's
                // target instead of re-diverging every episode (the maxPersist /
                // wrongTgt driver - a snap back doesn't fix the cause, the local
                // AI just re-locks the wrong enemy). Throttled by the same re-issue
                // backoff, so this is not a per-frame clearGoals thrash.
                traceNpc(wrongLocalTgt ? "order-pre-clear-wrong" :
                         (breakSeat ? "order-pre-order" : "order-pre-goal"), 0, true);
                if (wrongLocalTgt) engine::clearGoals(c);
                int r = engine::applyCombat(c, out, breakSeat);
                if (breakSeat && r == 2) {
                    d.taskApplied = false; d.taskBad = false;
                    d.issuedTask  = TASK_NONE;
                }
                // Final escalation (world_parity camp, run 011417): the copy
                // accepted BOTH the goal and order attacks yet still never
                // engaged (localFight=0, task 65535 all window) - its running
                // AI validates the victim (locally player-owned, non-hostile
                // faction: the escaped-prisoner recapture) and drops the
                // committed goal. attackTarget is that AI's own commit entry,
                // past the validation. Only after two failed ordered episodes
                // so ordinary NPC-vs-NPC fights never hit this path.
                int fr = -2; // -2 = not attempted
                if (r == 2 && !hostWaiting && !localFighting &&
                    d.combatOrders >= 2) {
                    fr = engine::forceAttack(c, out);
                }
                d.combatArmed = true; d.combatTick = now;
                if (d.combatOrders < 1000000u) ++d.combatOrders;
                ++combatOrder_;
                d.combatTgtIdx = out.sIndex; d.combatTgtSer = out.sSerial;
                traceNpc(breakSeat ? "order-post-order" : "order-post-goal", r, true);
                if (fr != -2) traceNpc("force-post", fr, true);
                { char b[192]; _snprintf(b, sizeof(b) - 1,
                    "[combat] order hand=%u,%u tgt=%u,%u localFight=%d r=%d wait=%d n=%u%s%s",
                    out.hIndex, out.hSerial, out.sIndex, out.sSerial,
                    localFighting ? 1 : 0, r, hostWaiting ? 1 : 0, d.combatOrders,
                    breakSeat ? " seatbrk=1" : "", fr == -2 ? "" :
                    (fr == 2 ? " forced=1" : (fr == 1 ? " forced=notgt" :
                     (fr == 0 ? " forced=nofn" : " forced=fault"))));
                  b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
            }
            // Graded position correction (don't kill the gait): under the soft band
            // the fight owns the footwork; drifted past it, a WAITING copy converges
            // with a real walk (stance preserved, no AI reset); far gone, teleport
            // and say so - but on a COOLDOWN: a snap that cannot stick (mid-stagger,
            // stale interp while the host body sprints) must not re-fire every frame
            // (measured: one hand snapped ~50x/s at constant drift).
            // The walk band never runs while the copy is still ARMING (an active
            // stance with re-issues left): walkTo is the player-move/HIGH_PRIORITY-
            // destination path and it STOMPS a pending attack goal, so walk-driving
            // there keeps the copy from ever engaging (player_combat: the striker
            // must arm and land real blood on the victim's owner). Once armed - or
            // once the arming budget is spent (a copy that won't fight here) - the
            // walk band is what keeps a non-engaging body tracking the host's
            // roaming brawl (combat_crowd: without it, medians hit 50+ u).
            if (haveActual) {
                bool arming = !hostWaiting && !localFighting &&
                              d.combatOrders <= COMBAT_REISSUE_CAP;
                float drift = dist3(ax, ay, az, out.x, out.y, out.z);
                // Source (host) speed estimate: a leave on a FAST source is a real
                // chase (a teleport is correct there); a big drift on a STATIONARY
                // source (srcVel~0) is melee churn or a wrong-place body - converge,
                // never warp. Same 2-sample estimate the locomotion gate uses.
                float srcVel = 0.0f;
                { EntityState nn; float cvx = 0.0f, cvy = 0.0f, cvz = 0.0f;
                  if (d.interp.latest(cfg_, &nn, &cvx, &cvy, &cvz))
                      srcVel = std::sqrt(cvx * cvx + cvy * cvy + cvz * cvz); }
                // Convergence-first correction (2026-07-16 smoothness pass). A
                // correctly-engaged fight owns its footwork up to the churn ceiling
                // (COMBAT_SNAP_DIST); every other copy (arming / idle / WAITING /
                // wrong-target) converges above a soft band - tighter for a waiting
                // stance that should not wander. Above the leave band the body
                // FAST-SLIDES to the host pose (a quick walk, gait preserved); an
                // INSTANT teleport is reserved for a true LEAVE only (very far, a
                // source teleport, or a drift that SAT over the band for
                // COMBAT_CONVERGE_MS on a moving source). Momentary interp/footwork
                // spikes converge - they never warp.
                bool correctFight = localFighting && !wrongLocalTgt;
                float softBand  = hostWaiting ? COMBAT_WAIT_DIST : combatSoftDist_;
                float leaveBand = correctFight ? combatSnapDist_ : softBand;
                if (drift > combatSnapDist_) {
                    if (d.combatOverTick == 0) d.combatOverTick = now;
                } else {
                    d.combatOverTick = 0;
                }
                bool sustained = d.combatOverTick != 0 &&
                                 (now - d.combatOverTick) >= combatConvergeMs_;
                // The EDGE, not the level: lastMode stays SM_SEG_SNAP until the next
                // sample lands, so keying on it made "follow the teleport" a standing
                // condition rather than a one-off (67 snaps on one hand at drift 0.0,
                // 79 churn snaps/min). One teleport, one follow.
                bool srcTeleport = teleportEdge;
                // A WAITING stance has no chase to justify a warp - it only converges.
                bool trueLeave = !hostWaiting &&
                                 (drift > combatBigSnapDist_ || srcTeleport ||
                                  (sustained && srcVel >= COMBAT_SNAP_VEL));
                // The snap cooldown exists so a correction that CANNOT stick (mid-
                // stagger, stale interp) does not re-fire every frame at a constant
                // drift. A source TELEPORT is not that: it is a discrete, unambiguous
                // event that cannot repeat at frame rate, and until we follow it the
                // two screens are running the same fight in two places. mint_aggro
                // measured the cost of pacing it - the host teleports the hostile
                // squad from 450 u to 12 u, and the join's minted proxies were still
                // fighting 211-306 u away, closing only one 3 s snap at a time.
                if (trueLeave &&
                    (srcTeleport || (now - d.combatSnapTick) >= COMBAT_SNAP_COOL_MS)) {
                    traceNpc("combat-snap-pre", 0, true);
#ifdef KENSHICOOP_NET_DIAG
                    placement.read("combat-raw-interp", -1, out.x,out.y,out.z);
#endif
                    bool placed = engine::applyRaw(c, out);
#ifdef KENSHICOOP_NET_DIAG
                    placement.read("combat-raw-interp", 1, out.x,out.y,out.z);
#endif
                    traceNpc("combat-snap-post", placed?1:0, true);
                    // Whatever the local AI was doing, it decided it at the OLD place:
                    // the goal outlives the teleport and walks the copy straight back,
                    // which is what turned one displacement into a standing one.
                    if (srcTeleport) engine::clearGoals(c);
                    d.combatSnapTick = now;
                    d.combatOverTick = 0;
                    d.haveDest = false; // position jumped: force a fresh slide dest
                    ++d.combatSnapCount; ++combatSnapTotal_;
                    if (wrongLocalTgt) ++combatWrongTgt_;
                    { char b[256]; _snprintf(b, sizeof(b) - 1,
                        "[combat] snap hand=%u,%u isSquad=%d drift=%.1f srcVel=%.1f "
                        "localFight=%d wrongTgt=%d arming=%d wait=%d seg=%lu n=%lu",
                        out.hIndex, out.hSerial, isSquad ? 1 : 0, drift, srcVel,
                        localFighting ? 1 : 0, wrongLocalTgt ? 1 : 0,
                        arming ? 1 : 0, hostWaiting ? 1 : 0,
                        d.interp.lastSegMs(), d.combatSnapCount);
                      b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
                } else if (!arming && !correctFight && drift > leaveBand) {
                    // Fast catch-up slide: speed scales with drift (~1 s to close),
                    // clamped so a big gap glides quickly without a teleport. walkTo
                    // floors sub-1 speeds to RUN, so small converges stay a walk.
                    // Re-issue ONLY when the host pose moved past REISSUE_DIST since
                    // the last slide dest: a per-frame walkTo restarts the path and
                    // renders as stutter (the locomotion-drive lesson) - the exact
                    // smoothness regression this throttle removes.
                    float moved = d.haveDest
                        ? dist3(out.x, out.y, out.z, d.dx, d.dy, d.dz)
                        : (REISSUE_DIST + 1.0f);
                    if (moved > REISSUE_DIST) {
                        // Speed must EXCEED the source's own pace or a chase never
                        // closes: the copy would trail at a fixed gap, stay over the
                        // band, and eventually teleport (the maxPersist=9 driver at
                        // N=40). Match the streamed locomotion speed and ADD a drift-
                        // proportional catch-up, capped at 2.5x the source pace (the
                        // locomotion-drive envelope), with COMBAT_SLIDE_MAX as a
                        // floor so a stationary-source gap still closes quickly.
                        float base = (out.cSpeed > 1.0f) ? out.cSpeed : 12.0f;
                        float spd = base + drift;
                        float cap = base * 2.5f;
                        if (cap < combatSlideMax_) cap = combatSlideMax_;
                        if (spd > cap) spd = cap;
                        traceNpc("combat-walk-pre", 0, true);
#ifdef KENSHICOOP_NET_DIAG
                        placement.read("combat-walk-interp", -1, out.x,out.y,out.z);
#endif
                        bool walked = engine::walkTo(c, out.x, out.y, out.z, spd);
#ifdef KENSHICOOP_NET_DIAG
                        placement.read("combat-walk-interp", 1, out.x,out.y,out.z);
#endif
                        traceNpc("combat-walk-post", walked?1:0, true);
                        ++combatSoftWalk_;
                        if (drift > combatSnapDist_) ++combatSlide_;
                        d.haveDest = true; d.dx = out.x; d.dy = out.y; d.dz = out.z;
                    }
                } else {
                    // Converged inside the leave band: release the slide dest so the
                    // next genuine drift re-issues a fresh walk (and so a body that
                    // exits combat doesn't inherit a stale combat destination).
                    d.haveDest = false;
                    traceNpc(correctFight ? "combat-native-footwork" : "combat-converged", 0, false);
                }
            }
            d.parked = false;
            // Peer PC in combat: walkTo is stomped by the attack goal (host log:
            // combat-skip dest=0, then combat snap at 20u). Place the interp
            // sample so the copy tracks; native footwork stays on the owner.
            if (isSquad) {
                engine::applyRaw(c, out);
                engine::applyMotion(c, true, out.cSpeed,
                                    out.cMotionX, out.cMotionY, out.cMotionZ);
            }
            if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
            if (isSquad && haveActual) {
                float gp = dist3(ax, ay, az, out.x, out.y, out.z);
                float step = d.haveActual ? dist3(ax, ay, az, d.lx, d.ly, d.lz) : 1.0f;
                if (gp > 6.0f && step < 0.35f)
                    logSquadFreeze(c, out, d, "combat-skip", haveActual, ax, ay, az, now, gp);
            }
            continue;
        }
        // Host no longer reports combat for this body. The stance rides the LOSSY
        // entity batch and the engine's own combat read blips off mid-fight, so a
        // short gap is NOISE: hold the fight (skip the rest-drive entirely) and
        // only disarm - clearGoals + fall back to locomotion/rest - after a
        // sustained combat-free window. Pre-debounce, every blip disarmed the copy
        // (clearGoals), re-armed it next batch (another order), and the AI reset
        // wandered it until the snap teleported it - the crowd artifact's second
        // driver, alongside the waiting-stance re-issue loop.
        // Continued received NONE is not packet loss. Native05's valid-target
        // attack survived fresh host NONE/raw141 samples for the entire 4 s hold.
        // Reuse the ordinary task-removal deglitch window once a newer receipt
        // confirms it; a single NONE followed by silence retains the old allowance.
        // The hold is a bet that the fight is still on, and it costs a body that
        // is driven by nothing at all for as long as it lasts: no order, no
        // converge band, no park. A copy whose local AI picks its own enemy in
        // that window is free to run, and at 5x it runs a long way. mint_aggro
        // caught the whole shape - the host had 'Soo' idle at task 65535 with
        // fight=0, while the join's minted copy of it charged 400 u at the join's
        // own squad and only stopped when the census park teleported it back.
        // Divergence is the tell a blip is not: a real gap in a real fight keeps
        // the copy near the body it stands for. Past the true-leave distance,
        // stop betting - disarm now and let the ordinary drive walk it home.
        if (d.combatArmed) {
            float heldDrift = haveActual
                ? dist3(ax, ay, az, out.x, out.y, out.z) : 0.0f;
            const bool hostCleared = !isSquad && out.task == TASK_NONE &&
                combatClearConfirmed(now, d.combatSeenTick, d.lastSeenMs,
                                     TASK_CLEAR_MS);
            if (!hostCleared && (now - d.combatSeenTick) < COMBAT_DISARM_MS &&
                heldDrift <= combatBigSnapDist_) {
                if (isSquad) {
                    engine::applyRaw(c, out);
                    engine::applyMotion(c, true, out.cSpeed,
                                        out.cMotionX, out.cMotionY, out.cMotionZ);
                }
                if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
                if (isSquad && heldDrift > 6.0f)
                    logSquadFreeze(c, out, d, "combat-hold", haveActual, ax, ay, az, now, heldDrift);
                traceNpc("combat-hold-no-suspend", 0, false);
                continue;
            }
            if (heldDrift > combatBigSnapDist_) {
                char b[160]; _snprintf(b, sizeof(b) - 1,
                    "[combat] hold BREAK hand=%u,%u drift=%.1f gap=%lums",
                    out.hIndex, out.hSerial, heldDrift, now - d.combatSeenTick);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
            traceNpc("combat-disarm-pre-clear", 0, true);
            d.combatArmed = false;
            d.combatOrders = 0;
            d.combatTgtIdx = 0; d.combatTgtSer = 0;
            engine::clearGoals(c); // drop the stale attack goal before re-parking
            traceNpc("combat-disarm-post-clear", 0, true);
        }

        // ---- Carried-body sync (protocol 18): carrier self-heal ----------------
        // The reliable pickup/drop edges do the work; this repairs the losses.
        // ANY driven carrier (squad member or host-streamed world NPC) streaming
        // TASK_CARRY_BODY whose local copy is not carrying that body gets a
        // throttled local pickup (a lost/failed pickup event, or the carried
        // body resolved late). A local copy still carrying after the stream
        // stopped reporting the carry (debounced - stance samples ride the lossy
        // batch) gets a local drop. A SQUAD carrier then falls through to the
        // ordinary locomotion drive: it walks like any squad member; the carried
        // body follows its local attach. An NPC carrier with an ACTIVE local
        // carry instead ends its tick here (early continue): the kinematic
        // walk-drive/park/rest/trust paths below applyRaw-teleport and pose-
        // inject, which rips the shoulder attach apart - its local AI keeps
        // running (never reaches the AI-suspend add) so the carry walk animates,
        // and a graded position band below keeps it tracking the host's path.
        if (carrySync_) {
            if (coop::taskIsCarry(out.task)) {
                d.carryNoSeeTick = 0;
                engine::CarryRead lcr;
                bool haveCr = engine::readCarry(c, &lcr);
                // Compare against the LOCAL hand of the carried body, not the
                // wire one. For a proxied corpse the two differ, so this never
                // matched and the heal below re-applied a carry that was already
                // correct - session 19:54 logs a successful HEAL PICKUP every
                // 1.5 s for the whole time a body was carried.
                unsigned int want[5] = { out.sType, out.sContainer, out.sContainerSerial,
                                         out.sIndex, out.sSerial };
                const bool carryReleased = d.carryReleaseOwner == d.streamOwner &&
                    !memcmp(d.carryReleasedBody, want, sizeof(want));
                {
                    Key sk0; sk0.t = out.sType; sk0.c = out.sContainer;
                    sk0.cs = out.sContainerSerial; sk0.i = out.sIndex;
                    sk0.s = out.sSerial;
                    Character* sc0 = resolveEventChar(sk0);
                    ObjectHand lh0;
                    if (sc0 && engine::charHandOf(sc0, lh0)) {
                        lh0.toObjOrder(want);
                    }
                }
                bool carryingRight = haveCr && lcr.valid && lcr.carrying;
                for (int ci = 0; ci < 5 && carryingRight; ++ci)
                    if (lcr.carried[ci] != want[ci]) carryingRight = false;
                if (haveCr && lcr.carrying) {
                    d.hadCarry = true;
                    for (int ci = 0; ci < 5; ++ci) d.lastCarried[ci] = lcr.carried[ci];
                } else {
                    d.hadCarry = false;
                }
                if (haveCr && !carryingRight && !carryReleased &&
                    (now - d.carryHealTick) >= CARRY_HEAL_MS) {
                    d.carryHealTick = now;
                    unsigned int ch[5] = { out.sType, out.sContainer,
                                           out.sContainerSerial,
                                           out.sIndex, out.sSerial };
                    // Same remap the pickup event got in 0.1.2. Without it this
                    // retried a hand that names nothing locally, forever: the
                    // 19:05-19:06 log is a solid minute of "HEAL PICKUP ... ok=0"
                    // every 1.5 s, which is also why the corpse could end up
                    // duplicated - the carry relationship never actually formed
                    // on this side while the peer believed it had.
                    {
                        Key sk; sk.t = out.sType; sk.c = out.sContainer;
                        sk.cs = out.sContainerSerial; sk.i = out.sIndex;
                        sk.s = out.sSerial;
                        Character* sc = resolveEventChar(sk);
                        if (sc) {
                            ObjectHand lh;
                            if (engine::charHandOf(sc, lh)) lh.toObjOrder(ch);
                        }
                    }
                    bool ok = engine::applyPickup(gw, c, ch);
                    char b[160]; _snprintf(b, sizeof(b) - 1,
                        "[carry] HEAL PICKUP carrier=%u,%u carried=%u,%u ok=%d",
                        out.hIndex, out.hSerial, out.sIndex, out.sSerial,
                        ok ? 1 : 0);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                    // Refresh the read: a pickup that just landed must take the
                    // NPC early-continue below THIS tick, not after one more
                    // pass through the kinematic drive (which would rip it off).
                    if (ok) haveCr = engine::readCarry(c, &lcr);
                }
                if (!isSquad && haveCr && lcr.carrying) {
                    // NPC carrier with a live local attach: position band only.
                    // Under the soft band the local carry walk owns the feet;
                    // drifted past it, converge with a real walk (walkTo keeps
                    // the carried body on the shoulder - move orders don't
                    // release a carry); far gone, snap once on a cooldown.
                    if (haveActual) {
                        float drift = dist3(ax, ay, az, out.x, out.y, out.z);
                        if (drift > COMBAT_SNAP_DIST &&
                            (now - d.combatSnapTick) >= COMBAT_SNAP_COOL_MS) {
#ifdef KENSHICOOP_NET_DIAG
                            placement.read("carry-raw-interp", -1, out.x,out.y,out.z);
#endif
                            engine::applyRaw(c, out);
#ifdef KENSHICOOP_NET_DIAG
                            placement.read("carry-raw-interp", 1, out.x,out.y,out.z);
#endif
                            d.combatSnapTick = now;
                            { char b[128]; _snprintf(b, sizeof(b) - 1,
                                "[carry] npc snap hand=%u,%u drift=%.1f",
                                out.hIndex, out.hSerial, drift);
                              b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
                        } else if (drift > COMBAT_SOFT_DIST) {
#ifdef KENSHICOOP_NET_DIAG
                            placement.read("carry-walk-interp", -1, out.x,out.y,out.z);
#endif
                            engine::walkTo(c, out.x, out.y, out.z, 0.0f);
#ifdef KENSHICOOP_NET_DIAG
                            placement.read("carry-walk-interp", 1, out.x,out.y,out.z);
#endif
                        }
                    }
                    d.parked = false; d.haveDest = false;
                    if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
                    continue;
                }
            } else {
                engine::CarryRead lcr;
                if (engine::readCarry(c, &lcr) && lcr.carrying) {
                    d.hadCarry = true;
                    for (int ci = 0; ci < 5; ++ci) d.lastCarried[ci] = lcr.carried[ci];
                    if (d.carryNoSeeTick == 0) {
                        d.carryNoSeeTick = now;
                    } else if ((now - d.carryNoSeeTick) > CARRY_DROP_MS) {
                        d.carryNoSeeTick = 0;
                        unsigned int ch[5];
                        for (int ci = 0; ci < 5; ++ci) ch[ci] = lcr.carried[ci];
                        Key pk; pk.t = ch[0]; pk.c = ch[1]; pk.cs = ch[2];
                        pk.i = ch[3]; pk.s = ch[4];
                        Character* who = engine::resolveCharByHand(
                            ch[3], ch[4], ch[0], ch[1], ch[2]);
                        bool ok = engine::applyDrop(c, true);
                        char b[144]; _snprintf(b, sizeof(b) - 1,
                            "[carry] HEAL DROP carrier=%u,%u ok=%d",
                            out.hIndex, out.hSerial, ok ? 1 : 0);
                        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                        const Key& wirePassenger = ownedWireKey(pk);
                        if (&wirePassenger != &pk) pk = wirePassenger;
                        else if (who) {
                            std::map<Character*, Key>::const_iterator canonical =
                                canonicalOf_.find(who);
                            if (canonical != canonicalOf_.end()) pk = canonical->second;
                        }
                        settleDroppedBody(gw, pk, who, false, 0, 0, 0, 0, "heal");
                        beginThrown(pk);
                    }
                } else {
                    d.carryNoSeeTick = 0;
                }
            }
        }

        // AI-suspend decision is made BELOW, once we know whether this NPC is
        // genuinely moving and whether the host has it node-anchored - node-sitters
        // must keep their local AI so they can execute the node behavior.

        // AI-gating spike: compare the join's LOCAL task for this NPC to the host's
        // raw task. High agreement means the local AI is mostly doing the same
        // thing the host is, so we could gate it (freeze on match / release on
        // divergence) rather than replicate animation data. Logged, not acted on.
        if (!isSquad) {
            int localKey = engine::readTaskKey(c);
            if (auditRows_ && (d.poseObserveTick == 0 || now - d.poseObserveTick >= 500)) {
                d.poseObserveTick = now;
                engine::logPoseObservation("DRIVE", out, c);
            }
            ++gateSamples_;
            bool agree = (localKey == (int)out.rawTask);
            if (agree && out.task != TASK_NONE && !coop::taskIsCarry(out.task) &&
                !coop::taskIsCombat(out.task)) {
                Key sk; sk.t = out.sType; sk.c = out.sContainer;
                sk.cs = out.sContainerSerial; sk.i = out.sIndex; sk.s = out.sSerial;
                unsigned int subject[5] = { sk.t, sk.c, sk.cs, sk.i, sk.s };
                if (engine::isBuildSiteTask((int)out.task))
                    localHandForBuildKey(sk, subject);
                else
                    agree = localHandForPoseFixtureKey(sk,d.streamOwner,subject)>=0;
                ObjectHand localSubject;
                agree = agree && engine::readTaskSubject(c, localSubject) &&
                        localSubject.type == subject[0] &&
                        localSubject.container == subject[1] &&
                        localSubject.containerSerial == subject[2] &&
                        localSubject.index == subject[3] && localSubject.serial == subject[4];
            }
            if (agree) ++gateAgree_;
            if (!agree && (now - gateLogTick_) > 2000) {
                gateLogTick_ = now;
                unsigned long pct = gateSamples_ ? (gateAgree_ * 100 / gateSamples_) : 0;
                char b[160]; _snprintf(b, sizeof(b) - 1,
                    "[gate] hand=%u,%u host=%u local=%d  agree=%lu/%lu (%lu%%)",
                    out.hIndex, out.hSerial, (unsigned)out.rawTask, localKey,
                    gateAgree_, gateSamples_, pct);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }

            // ---- Step 4: divergence-gated authority (doctrine 18, flagged) -----
            // A world NPC whose LOCAL AI has agreed with the host's raw task for a
            // sustained streak while staying in position is TRUSTED: its own AI is
            // provably doing what the host's is, so we stop suspending + driving
            // it (fewer fights with the AI, graceful under latency). Divergence or
            // drift revokes trust instantly and the normal drive re-engages this
            // same tick. Bodies in host-reported combat/down never reach here
            // (their branches continue earlier), so trust only governs the
            // locomotion/rest regime.
            if (gateAuthority_) {
                float drift = haveActual ? dist3(ax, ay, az, out.x, out.y, out.z) : 1e9f;
                bool inPos = (drift <= TRUST_DRIFT_MAX);
                if (agree && inPos) {
                    if (d.agreeStreak < 1000000u) ++d.agreeStreak;
                } else {
                    d.agreeStreak = 0;
                }
                if (d.trusted) {
                    if (agree && inPos) {
                        // Stay trusted: no suspend (set not re-added), no drive.
                        if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
                        continue;
                    }
                    d.trusted = false;
                    ++trustRevokes_;
                    d.parked = false; d.haveDest = false;
                    d.taskApplied = false; d.taskBad = false; d.goalsCleared = false;
                    { char b[128]; _snprintf(b, sizeof(b) - 1,
                        "[trust] revoke hand=%u,%u reason=%s drift=%.1f",
                        out.hIndex, out.hSerial, agree ? "drift" : "task", drift);
                      b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
                    // fall through: the normal drive re-engages below this tick
                } else if (d.agreeStreak >= TRUST_STREAK_FRAMES) {
                    d.trusted = true;
                    ++trustGrants_;
                    // Hand the body back to its own AI cleanly.
                    d.parked = false; d.haveDest = false;
                    d.taskApplied = false; d.taskBad = false; d.goalsCleared = false;
                    { char b[112]; _snprintf(b, sizeof(b) - 1,
                        "[trust] grant hand=%u,%u streak=%u",
                        out.hIndex, out.hSerial, d.agreeStreak);
                      b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
                    if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
                    continue;
                }
            }

            // Probe the "inhabit" lever: the first time we see a diverged NPC,
            // recruit it into the player squad ONCE (capped). If the lever works,
            // it stops self-tasking and next tick resolves as isSquad => the proven
            // squad drive path takes over (walkTo + addGoal), and [gate] for this
            // hand should converge as its local AI goes idle.
            if (probeRecruit_ && !agree && probedCount_ < 8) {
                Key k = keyOf(out);
                if (probed_.find(k) == probed_.end()) {
                    probed_.insert(k);
                    bool ok = engine::recruitNpc(gw, c);
                    ++probedCount_;
                    char b[160]; _snprintf(b, sizeof(b) - 1,
                        "[probe] recruit hand=%u,%u host=%u local=%d ok=%d (#%u)",
                        out.hIndex, out.hSerial, (unsigned)out.rawTask, localKey,
                        ok ? 1 : 0, probedCount_);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                }
            }
        }

        // Newest received pose is the position authority while moving; the interp
        // sample ('out') is the smoothed authority at rest. gapNewest measures how
        // far the body trails the true host position.
        EntityState newest;
        float vx = 0.0f, vy = 0.0f, vz = 0.0f;
        bool haveNewest = d.interp.latest(cfg_, &newest, &vx, &vy, &vz);
        float gapNewest = (haveActual && haveNewest)
                              ? dist3(ax, ay, az, newest.x, newest.y, newest.z) : 0.0f;

        // Genuine translation speed (estimated from the snapshot stream). For NPCs
        // this - not the cMoving flag (which a fidget/turn sets in place) - decides
        // walk-vs-rest, and the smoothness oracle uses the same notion of "active"
        // so a correctly-held (parked) body is not counted as missed movement.
        //
        // Walk/rest DEBOUNCE (2026-07-11 choppiness fix): the instantaneous
        // 2-sample velocity dips below NPC_MOVE_VEL at every sample-pair
        // boundary of a walking source, so the raw classifier FLAPPED
        // walk->rest->walk several times a second - each rest entry parks/
        // halts the body, each walk re-entry restarts the path = the observed
        // stutter. Hold the walking verdict for a fixed TIME after the last
        // genuinely-moving sample instead: a walking source's dips are always
        // shorter than the hold, a genuine stop enters rest ~1 s later.
        // (A velPeak-based debounce was tried first and reverted same-day:
        // the peak is magnitude-sensitive, so one teleport-artifact velocity
        // spike in the stream - srcVel 90-150 u/s on a seg snap - held a
        // genuinely SEATED divergent NPC in the walk branch for ~7 s per
        // spike, hard-snapping every frame; spawn_far run 124346.)
        // The floor is what a NEAR-tier body gets, and it only has to outlast a
        // sample-boundary dip: at ~50 ms segments a 1000 ms floor is 20x longer
        // than needed, and every millisecond past the dip is hold that outlives a
        // real stop (holdStop - the visible idle jitter). The cadence scaling below
        // still gives sparse mid-tier bodies their drought protection.
        // A/B toggle (2026-08-01): 1000 restores the pre-fix arm.
        const unsigned long NPC_MOVE_HOLD_MS = 300;
        // Phase 2 mid-band tier: the per-entity stream cadence. Near-tier
        // bodies see ~50 ms segments; a round-robin mid-tier body sees the
        // rotation period (~500 ms +, growing with the mid population). The
        // walk-hold and the lead point both scale with it, so a sparsely
        // sampled walker neither flips to rest between samples nor reaches
        // its lead point and idles waiting for the next one. Cadence = the
        // LARGER of the largest retained capture gap and the interval EMA.
        // A 100 Hz sender emits short mid-slice bursts between rotation gaps;
        // neither the last short segment nor its packet-weighted EMA captures
        // that drought. Eviction removes this history on dense promotion.
        unsigned long segMs = d.interp.maxSegMs();
        {
            unsigned long avgMs = (unsigned long)d.interp.avgInterval();
            if (avgMs > segMs) segMs = avgMs;
        }
        unsigned long moveHold = NPC_MOVE_HOLD_MS;
        if (segMs * 5 > moveHold) moveHold = segMs * 5; // survive sample droughts
        if (moveHold > 5000) moveHold = 5000;
        float vlen = std::sqrt(vx * vx + vy * vy + vz * vz);
#ifdef KENSHICOOP_NET_DIAG
        TurnProbe* turn = 0;
        if (isSquad && haveNewest) {
            unsigned int slot = 0;
            for (unsigned int ti = 0; ti < sizeof(turns) / sizeof(turns[0]); ++ti) {
                if (turns[ti].used &&
                    turns[ti].key.t == it->first.t &&
                    turns[ti].key.c == it->first.c &&
                    turns[ti].key.cs == it->first.cs &&
                    turns[ti].key.i == it->first.i &&
                    turns[ti].key.s == it->first.s) {
                    slot = ti; break;
                }
                if (!turns[ti].used ||
                    (turns[slot].used && (now - turns[ti].seenMs) >
                                         (now - turns[slot].seenMs))) slot = ti;
            }
            turn = &turns[slot];
            if (!turn->used ||
                turn->key.t != it->first.t || turn->key.c != it->first.c ||
                turn->key.cs != it->first.cs || turn->key.i != it->first.i ||
                turn->key.s != it->first.s) {
                memset(turn, 0, sizeof(*turn));
                turn->key = it->first;
                turn->used = true;
            }
            turn->seenMs = now;
            // lastArrivalMs is currently the mapped sender stamp in push(), not
            // the packet's receipt time. Compare it only to detect a NEW segment.
            unsigned long stamp = d.interp.lastArrivalMs();
            if (stamp != turn->sourceStamp) {
                float mlen = std::sqrt(newest.cMotionX * newest.cMotionX +
                                       newest.cMotionY * newest.cMotionY +
                                       newest.cMotionZ * newest.cMotionZ);
                float oldMlen = std::sqrt(turn->mx * turn->mx + turn->my * turn->my +
                                          turn->mz * turn->mz);
                float oldVlen = std::sqrt(turn->vx * turn->vx + turn->vy * turn->vy +
                                          turn->vz * turn->vz);
                float motionDot = newest.cMotionX * turn->mx +
                                  newest.cMotionY * turn->my +
                                  newest.cMotionZ * turn->mz;
                float velocityDot = vx * turn->vx + vy * turn->vy + vz * turn->vz;
                bool reversed = (mlen > 0.1f && oldMlen > 0.1f &&
                                 motionDot < -0.5f * mlen * oldMlen) ||
                                (vlen > 8.0f && oldVlen > 8.0f &&
                                 velocityDot < -0.5f * vlen * oldVlen);
                if (reversed && newest.cSpeed > 8.0f &&
                    turn->directionMs != 0 && (now - turn->directionMs) < 1000 &&
                    (turn->turnMs == 0 || (now - turn->turnMs) >= 1500)) {
                    turn->turnMs = now;
                    turn->nextLogMs = now;
                    turn->linesLeft = 6; // at most 600 ms / reversal
                    turn->priorMx = turn->mx;
                    turn->priorMy = turn->my;
                    turn->priorMz = turn->mz;
                }
                if (mlen > 0.1f) {
                    turn->mx = newest.cMotionX;
                    turn->my = newest.cMotionY;
                    turn->mz = newest.cMotionZ;
                    turn->directionMs = now;
                }
                if (vlen > 8.0f) {
                    turn->vx = vx; turn->vy = vy; turn->vz = vz;
                    turn->directionMs = now;
                }
                turn->sourceStamp = stamp;
            }
        }
#endif
        if (vlen > d.velPeak) d.velPeak = vlen;
        else                  d.velPeak *= 0.99f; // ~1 s half-life at 75 fps
        if (haveNewest && vlen > NPC_MOVE_VEL) d.moveSeenMs = now;
        bool npcMoving = haveNewest && d.moveSeenMs != 0 &&
                         (now - d.moveSeenMs) <= moveHold;
        // This hold is what the idle march-in-place costs: while it runs the drive
        // stays in the walk branch and keeps walk-ORDERING a body that has already
        // arrived, so the engine holds currentlyMoving with no translation - what
        // the march oracle counts. marchFrac went from ~0.000 to 0.05-0.36 across
        // EVERY scenario the afternoon the hold replaced the instantaneous
        // classifier (2026-07-11, bracketed to 14:33-14:40 by leader_move
        // 0.001 -> 0.192), and the oracle note further down was written knowing
        // the hold "keeps the drive in the walk branch through source stops" -
        // it re-scored zeroFrac around that instead, which hid the cost from
        // smoothness but left the body visibly marching.
        //
        // But most of that marchFrac is the ORACLE disagreeing with this debounce,
        // not a visible defect. The holdDip/holdStop split (see the counter decls)
        // measured 86-93% of march frames as holdDip across leader_move / npc_sync
        // / craft_order: the source is genuinely WALKING, a fast sample landed
        // within 200 ms, and the instantaneous velocity is in the sample-boundary
        // dip this hold exists to bridge - while the oracle calls the host "at
        // rest" on that same instantaneous velocity. Only holdStop (the hold
        // outliving a real stop) is the visible idle jitter, and it runs
        // 310-505 frames per run = ~0.013-0.019 of rest samples, against the
        // pre-hold marchFrac of ~0.001. So the real regression is ~13-19x, an
        // order of magnitude smaller than marchFrac reports.
        //
        // Two consequences before touching this code. First, marchFrac cannot
        // judge a fix here - holdStop is the signal; a source-displacement stop
        // detector (0.5 u / 500 ms) was tried on 2026-08-01 and reverted after an
        // interleaved A/B (5 clean runs/arm) moved marchFrac the WRONG way
        // (leader_move 0.095 -> 0.100, npc_sync 0.087 -> 0.142) - it can only ever
        // touch the ~13% holdStop slice, and dip noise swamped it. Second, single
        // runs cannot judge anything here: marchFrac spans 0.046-0.183 WITHIN one
        // arm, so fewer than ~5 runs per arm just reports the last run.
        // Mid-tier body = sparse stream cadence (the round-robin period).
        // Its drive shares the near-tier code below, but its counters/oracles
        // are tracked apart: the near-tier gates guard the validated 20 Hz
        // pipeline, the mid tier is judged by the anti-zombie oracle.
        bool midTier = !isSquad && segMs > 250;
        if (midTier) d.midSeenMs = now;
        if (!isSquad) {
            if (d.wasMoving && !npcMoving) {
                if (midTier) ++restFlipMid_;
                else         ++restFlipNpc_;
            }
            d.wasMoving = npcMoving;
        }

        // Velocity-aware hard-snap gate (2026-07-11 rubber-banding fix). The
        // walk-drive's natural trailing distance behind 'newest' scales with the
        // source's WALL-CLOCK speed (render delay + batch cadence are time, not
        // distance): a sprinter at ~50 u/s trails ~8-9 u in steady state, which
        // sat exactly on the old fixed 8 u gate ([snap] measured gap=8.6 with
        // srcVel~50 repeatedly), and any game-speed multiplier scales measured
        // velocity the same way (5x turned the gate into a per-sample teleport).
        // Gate on TIME behind the source instead - snap only when the body
        // trails by more than snapSeconds_ of travel. Two hardenings from the
        // fast_march validation run:
        //   * the velocity estimate is a slow-decaying PEAK (~1 s half-life),
        //     not the instantaneous sample - a source stopping at a leg end
        //     deflated the gate to the floor while the body was still tens of
        //     units out, turning every stop into a teleport;
        //   * the distance floor scales with the consensus game speed - at 5x
        //     every trailing distance is 5x in world units for the same time
        //     lag, and burst onsets outrun the engine's real max locomotion
        //     speed for a moment regardless of the commanded catch-up.
        // (velPeak itself is updated above, where the walk/rest debounce
        // shares it.)
        float multEff = (speedLastSet_ > 1.0f) ? speedLastSet_ : 1.0f;
        float snapGate = snapDist_ * multEff;
        // The trailing allowance grows with the stream cadence (Phase 2
        // mid-band tier): against ~500 ms+ samples the body legitimately
        // trails newest by a full segment of source travel (the lead point
        // it walks toward was computed a segment ago), so the near-tier
        // allowance hard-snapped mid walkers chronically (run 103044: 4,259
        // teleports in 30 s, 'Dust Boss' at gap 20-40 u vs gate 18-25 all
        // run).
        float gateSec = snapSeconds_ + (float)segMs / 1000.0f;
        if (gateSec > 2.5f) gateSec = 2.5f;
        if (d.velPeak * gateSec > snapGate) snapGate = d.velPeak * gateSec;

        // Mid-tier bodies are only DRIVEN while the host copy genuinely moves
        // (Phase 2): a stationary far NPC goes back to its own local AI and
        // the census-park divergence fallback - the pre-mid-tier regime.
        // Driving all ~36 census-band bodies at once starved Kenshi's own
        // character-update budget and the whole town rendered stepwise
        // (run 112835: near-tier walkers at zeroFrac 0.63 vs the 0.33
        // baseline; snap storms at every host stop because the drive
        // trailed farther). Movers stay driven - the anti-zombie fix - and
        // the release also skips the AI suspend below, so the local AI can
        // idle the body naturally between host movements.
        // Sparse cadence is not a native release: held intents must first reach
        // applyRest's sustained-NONE debounce.
            if (!isSquad && midTier && !npcMoving &&
                (out.task == TASK_NONE || coop::taskIsCarry(out.task) || coop::taskIsCombat(out.task)) &&
                !d.taskApplied && d.issuedTask == TASK_NONE) {
                drivenChars_.erase(c);
                drivenSeen_.erase(c); // wide pass may census-park it again
                d.parked = false; d.haveDest = false;
                d.taskApplied = false; d.issuedTask = TASK_NONE;
                if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
                lifeSet(it->first, LIFE_PARKED, "mid-rest");
                debugMark(c, 2, lifeName(LIFE_PARKED));
                traceNpc("mid-rest-release-no-suspend", 0, traceCombatEpisode);
                continue;
            }

        // Lifecycle: a body that stays driven past the release checks lives
        // in the HI (20 Hz) or MID (round-robin) tier by its stream cadence,
        // with a 10 s hold toward MID so cadence jitter at the tier boundary
        // doesn't flap the record (run 145113 baselined a 3 s hold: boundary
        // bodies flapped HI<->MID ~100x/run - classification noise, not tier
        // changes; and the pre-release placement double-logged every
        // stationary mid body PARKED<->MID each tick). PCs classify HI
        // permanently - their 20 Hz stream never opens a mid-sized segment
        // (Phase 3: PCs and NPCs share this record, the drive below, and
        // the classifier).
        {
            bool midish = midTier ||
                          (d.midSeenMs != 0 && (now - d.midSeenMs) < 10000);
            int st = (!isSquad && midish) ? LIFE_MID : LIFE_HI;
            lifeSet(it->first, st, "drive");
            debugMark(c, st == LIFE_MID ? 3 : 0, lifeName(st));
        }

        // AI-suspend: for any body we DRIVE from the peer's stream, suspend its
        // AI decision layer (faction-safe) so it stops self-tasking but keeps
        // animating. The peer's stream is the sole task authority; the body holds
        // + animates its current/injected action instead of the AI re-deciding
        // every tick. (Releasing node-anchored sitters to local AI was tried -
        // Idea I4 - and regressed: the freed AI wandered them off-host,
        // CROSSCHECK 0.5, and it still did not reliably sit them. So we suspend
        // uniformly.)
        //
        // Phase 1b: this now covers driven SQUAD members too (dropped the old
        // !isSquad gate). A peer-owned squad FOLLOWER (e.g. a recruit, or a unit
        // transferred into the peer's tab) otherwise self-tasks "follow my local
        // leader" at walk speed while the walk-drive simultaneously issues the
        // owner's run-speed move order - the two fight, giving the slow-follow +
        // periodic-snap artifact (manual 2026-07-17: Dust Bandit). Suspending it
        // lets the walk-drive alone own the motion, so it reproduces the owner's
        // run cleanly. A driven squad LEADER has nothing to follow, so the
        // suspend is a no-op for it (leaders already rendered correctly). All
        // bodies here are peer-owned (applyTargets only drives what we do NOT
        // own), so this never quiets a locally-controlled character; the set is
        // rebuilt every tick, so it self-clears the instant ownership flips back.
        if (aiSuspend_) engine::addAiSuspend(c);
        traceNpc(aiSuspend_ ? "suspend-add" : "drive-no-suspend", 0, traceCombatEpisode);

        // Re-arm rest-pose reproduction whenever the body is genuinely moving, so
        // the next time it stops we re-evaluate the host's (possibly new) task.
        bool genuinelyMoving = isSquad ? hostMoving : npcMoving;
        if (genuinelyMoving) {
            // Seat-break (2026-07-11): a rest pose applyRest committed is a
            // PLAYER-RANK order, and a seated body both ignores goal-level
            // movement and re-places itself at the fixture - applyRaw
            // teleports NO-OP on it (spawn_far run 124346: 'Bar Thug' hard-
            // snapped every frame at constant gap=343 while locally still
            // task=87). When the host copy starts moving, flush the order by
            // issuing the walk through the player move-order path once.
            if (!isSquad && haveNewest &&
                (d.taskApplied || d.issuedTask != TASK_NONE)) {
                float spd = (out.cSpeed > 1.0f) ? out.cSpeed : 12.0f;
#ifdef KENSHICOOP_NET_DIAG
                placement.read("seat-break-walk-newest", -1, newest.x,newest.y,newest.z);
#endif
                engine::walkTo(c, newest.x, newest.y, newest.z, spd);
#ifdef KENSHICOOP_NET_DIAG
                placement.read("seat-break-walk-newest", 1, newest.x,newest.y,newest.z);
#endif
                d.haveDest = true; d.dx = newest.x; d.dy = newest.y; d.dz = newest.z;
                char b[112]; _snprintf(b, sizeof(b) - 1,
                    "[interp] seat-break hand=%u,%u task=%u",
                    out.hIndex, out.hSerial, (unsigned)d.issuedTask);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
            d.taskApplied = false; d.taskBad = false; d.issuedTask = TASK_NONE;
            d.taskNoneTick = 0;     // movement already released the task; clear the streak
            d.goalsCleared = false; // next rest episode gets one fresh goal-clear
        }

        // ---- Unified drive (Phase 3): one walk/rest/snap path for PCs and
        // NPCs. The kinds differ by POLICY, not code:
        //   * moving CLASSIFIER - a PC body is inert when uncontrolled, so
        //     the host's cMoving flag is trustworthy; an NPC's flag flaps on
        //     fidgets/turns, so NPCs classify by debounced stream VELOCITY
        //     (npcMoving, the walk-hold above). Both feed the same tree.
        //   * SNAP permission - PCs and NPCs share the velocity-scaled gate
        //     (max(snapDist*speed, velPeak*gateSec)) at 3x. A fixed 35 u
        //     squad floor teleported every sprint stride. NPCs keep the
        //     mid-tier cooldown (far teleports fail to stick); squad uses
        //     the same 3 s cooldown so a steady sprint cannot micro-snap.
        //   * at REST - both kinds reproduce the host's pose via applyRest
        //     (per-kind inside: squad members are never town-AI-detached).
        // Walk mechanics are IDENTICAL: lead-point walk along the source
        // velocity (cadence-adaptive - at 20 Hz the fixed 0.6 s lead PCs
        // were validated with; stretched to 1.5 stream segments against
        // sparse mid-tier samples so the body never idles between them),
        // gap-proportional catch-up speed capped at 2.5x, re-issued only
        // when the lead point moves (per-frame re-issue = path-restart
        // stutter). No clearGoals while walking: the HIGH_PRIORITY move
        // order already overrides AI movement, and clearGoals would CANCEL
        // our destination. removeFromUpdateList is never used: it freezes
        // the movement controller (walk + teleport both no-op).
        bool snapOk;
        if (isSquad) {
            // Same adaptive 3x velPeak*gateSec as NPCs - no separate distance
            // floor. Cooldown always (sprint is near-tier, so the NPC mid-only
            // cool would not apply): lag-spike/reconnect teleports once, a
            // stable trail walk-converges.
            snapOk = haveNewest && gapNewest > snapGate * 3.0f &&
                     (now - d.npcSnapTick) >= NPC_SNAP_COOL_MS;
        } else {
            // (A grow-vs-own-EMA ratio trigger was tried for the divergence
            // gate first and kept firing on melee-lunge jitter - srcVel 0,
            // gap hopping 30% within a couple frames, 10-14 snaps/min in
            // npc_sync run 123101. Marginal trailing under the 3x bound
            // converges through the catch-up walk; a stopped source heals
            // through the rest-path park.)
            snapOk = gapNewest > snapGate * 3.0f &&
                     (!midTier || (now - d.npcSnapTick) >= NPC_SNAP_COOL_MS);
        }
        if (isSquad && haveNewest && haveActual && gapNewest > snapGate && !snapOk) {
            static unsigned long holdTick = 0; // main-thread only
            if (holdTick == 0 || (now - holdTick) >= 500) {
                holdTick = now;
                float lx = 0.0f, ly = 0.0f, lz = 0.0f;
                engine::readPos(c, &lx, &ly, &lz);
                char hb[280]; _snprintf(hb, sizeof(hb) - 1,
                    "[snap] decide squad hand=%u,%u isSquad=1 snapOk=0 gap=%.1f gate=%.1f "
                    "srcVel=%.1f at=%.1f,%.1f,%.1f to=%.1f,%.1f,%.1f",
                    out.hIndex, out.hSerial, gapNewest, snapGate, vlen,
                    lx, ly, lz, newest.x, newest.y, newest.z);
                hb[sizeof(hb) - 1] = '\0'; coop::logLine(hb);
            }
        }
        if (genuinelyMoving && haveActual && gapNewest > snapGate && snapOk) {
            // Fell behind / source warped: hard-snap to the true position
            // (no-halt teleport keeps the clip phase advancing).
#ifdef KENSHICOOP_NET_DIAG
            placement.read("snap-raw-newest", -1, newest.x,newest.y,newest.z);
#endif
            engine::applyRaw(c, newest);
#ifdef KENSHICOOP_NET_DIAG
            placement.read("snap-raw-newest", 1, newest.x,newest.y,newest.z);
#endif
            if (isSquad) {
                if (!engine::hasPhysicsBody(c)) engine::restoreMovement(c);
                engine::teleportVisual(c, newest.x, newest.y, newest.z, newest.heading);
                engine::applyHavokPos(c, newest.x, newest.y, newest.z);
                ++hardSnapSquad_;
                d.npcSnapTick = now;
                logHardSnap(c, newest, "squad", gapNewest, vlen, snapGate, d.haveDest);
            } else {
                // Accounting: a snap on a YOUNG ring (< 16 samples, ~0.8 s of
                // 20 Hz coverage) is the one-time divergence reconciliation
                // of a newly / re-acquired body (Phase 2 replaces the census
                // park with it) - classed with the mid counter so the
                // snap-rate gate keeps measuring steady-state tracking only.
                // A recent mid->near handoff (raid entering the 20 Hz
                // bubble) is the same reconciliation debt: divergence
                // accrued under sparse mid coverage, paid with one snap
                // right after the cadence flips near (run 123101: 'Fuu' gap
                // 407 on a 20 Hz-classed ring whose history was mid-band).
                // The clock-slew catch-up window is the same class again:
                // while timeSlew_ != 1 the join sim runs at a different
                // wall-clock rate than the host stream, so every divergent
                // copy legitimately needs reconciliation teleports - the
                // smoothness oracle already excludes those frames for the
                // same reason (run 150302: coop_presence spent its whole 25 s
                // at slew=2.00 and 4 session-start catch-up snaps tripped
                // the steady-state npc gate).
                bool slewing = timeSlew_ < 0.99f || timeSlew_ > 1.01f;
                bool coverage = d.interp.samples() < 16 ||
                                (d.midSeenMs != 0 && (now - d.midSeenMs) < 5000) ||
                                slewing;
                if (midTier || coverage) ++hardSnapMid_;
                else                     ++hardSnapNpc_;
                d.npcSnapTick = now;
                logHardSnap(c, out,
                            midTier ? "mid" : (coverage ? "cover" : "npc"),
                            gapNewest, vlen, snapGate, d.haveDest);
            }
            d.parked = false; d.haveDest = false;
        } else if (genuinelyMoving && crawling) {
            // ---- Crawl drive (protocol 53) --------------------------------------
            // A crawler obeys no move-order: the engine will not locomote a body
            // that reports Character::isDown(), so the walkTo below is issued and
            // silently does nothing (run 20260805_153425: the interp measured
            // zero=1206 of active=1209 driven ticks moving the body 0 units, while
            // the streamed mv/cSpeed mirror landed and played the crawl clip - the
            // body crawled in place as its owner crawled away). So this regime
            // drives the body itself, in the three parts the engine keeps separate.
            //
            // 1. The physics character it is RENDERED from. The engine destroys it
            // on collapse and re-creates it on recovery; an AI-suspended copy never
            // runs that recovery, so it is left without one - measured as hk=0 for
            // 95 of the copy's samples against exactly the 5 the OWNER spent in
            // PS_KO. Placing such a body moves CharMovement::pos (so getPosition,
            // the nametag and every position oracle track) while the mesh stays
            // where the controller died.
            if (!engine::hasPhysicsBody(c) && engine::restoreMovement(c)) {
                char b[160]; _snprintf(b, sizeof(b) - 1,
                    "[prone] CRAWL-PHYS restore hand=%u,%u", out.hIndex, out.hSerial);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                ++crawlPhysRestore_;
            }
            // 2. The PLACEMENT, per tick against the interpolated sample, which is
            // what makes the follow smooth (gap 0.25 u, zeroFrac 0.008) rather than
            // a gap-triggered teleport. applyRaw is the no-halt placement, so it
            // does not reset the clip phase.
            // CharMovement::manualMovement was tried here first, on the theory that
            // asking the engine to MOVE the body would let physics, mesh and
            // animation all follow from one act. It moved nothing: the copy's
            // physics velocity stayed at zero and the body only advanced on the
            // reconciliation teleports, which cost gap 0.25 -> 2.22 u and failed
            // the smoothness gate (run 20260805_164254). A body the local AI is
            // suspended on does not consume a desired motion.
#ifdef KENSHICOOP_NET_DIAG
            placement.read("crawl-raw-interp", -1, out.x,out.y,out.z);
#endif
            engine::applyRaw(c, out);
#ifdef KENSHICOOP_NET_DIAG
            placement.read("crawl-raw-interp", 1, out.x,out.y,out.z);
#endif
            // 3. The MOTION, mirrored at BOTH layers, because they answer to
            // different consumers. applyMotion's CharMovement fields drive an
            // upright copy's walk/run selection; a crawler's clip instead advances
            // on its physics character's motion, which a PLACED body never has -
            // that is the "slides along the ground frozen" half, and it is the same
            // fact as the earlier "animates but cannot move" half seen from the
            // other side (that body had no physics character for the clip to read,
            // so the mirror alone drove it).
            if (isSquad)
                engine::applyMotion(c, true, out.cSpeed,
                                    out.cMotionX, out.cMotionY, out.cMotionZ);
            engine::applyPhysMotion(c, out.cMotionX, out.cMotionY, out.cMotionZ,
                                    out.cSpeed);
            // No destination is outstanding: clear it so a body that HEALS back
            // upright re-issues a fresh walk target instead of inheriting a stale
            // lead point from before it was crippled.
            d.parked = false; d.haveDest = false;
            if (!d.crawlDrive) {
                d.crawlDrive = true;
                char b[160]; _snprintf(b, sizeof(b) - 1,
                    "[prone] CRAWL-DRIVE enter hand=%u,%u spd=%.2f",
                    out.hIndex, out.hSerial, (double)out.cSpeed);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
        } else if (genuinelyMoving) {
            float tx = newest.x, ty = newest.y, tz = newest.z;
            // Lead only while the instantaneous velocity is meaningful: the
            // debounced classifier keeps the walk verdict through mid-walk
            // velocity dips (vlen ~ 0), where a lead projection would
            // divide by zero - aim at the newest position instead.
            if (vlen > 0.01f) {
                float leadSec = LEAD_SECONDS;
                float segSec  = (float)segMs / 1000.0f * 1.5f;
                if (segSec > leadSec) leadSec = segSec;
                if (leadSec > 3.0f)   leadSec = 3.0f;
                float lead = vlen * leadSec;
                tx += vx / vlen * lead; ty += vy / vlen * lead; tz += vz / vlen * lead;
            }
            float moved = d.haveDest ? dist3(tx, ty, tz, d.dx, d.dy, d.dz)
                                     : (REISSUE_DIST + 1.0f);
            // Re-issue stays keyed on the target having MOVED, including after a
            // cancel. Re-issuing the moment the source's velocity crosses back over
            // the threshold was tried and is worse: with no hysteresis a source
            // hovering near NPC_MOVE_VEL alternates cancel and re-order frame by
            // frame, and each re-order restarts the locomotion so the body never
            // builds speed (zeroFrac 0.388 -> 0.474 on leader_move). Waiting for a
            // metre of target movement is the hysteresis.
            bool sourceMoving = vlen > NPC_MOVE_VEL;
#ifdef KENSHICOOP_NET_DIAG
            static unsigned long turnWindowMs = 0;
            static unsigned int turnWindowLines = 0;
            if ((now - turnWindowMs) >= 1000) {
                turnWindowMs = now;
                turnWindowLines = 0;
            }
            bool turnLog = turn && turn->linesLeft != 0 &&
                           (now - turn->turnMs) <= 600 &&
                           now >= turn->nextLogMs && turnWindowLines < 8;
            engine::DriveProbe turnBefore;
            bool turnPreOk = turnLog && engine::readDriveProbe(c, &turnBefore);
            float turnPreH = 0.0f;
            if (turnLog) engine::readPose(c, 0, 0, 0, &turnPreH);
#endif
            if (moved > REISSUE_DIST) {
                float spd = out.cSpeed + gapNewest * catchupK_;
                float base = (out.cSpeed > 1.0f) ? out.cSpeed : 12.0f;
                float cap = base * 2.5f;
                if (spd > cap) spd = cap;
#ifdef KENSHICOOP_NET_DIAG
                placement.read("walk-lead-newest", -1, tx,ty,tz);
#endif
                engine::walkTo(c, tx, ty, tz, spd);
#ifdef KENSHICOOP_NET_DIAG
                placement.read("walk-lead-newest", 1, tx,ty,tz);
#endif
                if (isSquad) ++walkReissueSquad_;
                else         ++walkReissueNpc_;
                d.haveDest = true; d.dx = tx; d.dy = ty; d.dz = tz;
                d.walkHalted = false; d.walkStallF = 0;
            } else if (!d.walkHalted && haveActual && !sourceMoving) {
                // The source has stopped feeding us new ground. The debounced
                // classifier deliberately holds the walk VERDICT through the stop
                // (dropping it on an instantaneous sample flaps the body - measured
                // 37 -> 1071 walk->rest flips/min on npc_sync), but the ORDER does
                // not have to outlive the walk. An order outstanding on a body that
                // is not translating is exactly what holds currentlyMoving with no
                // movement - the holdStop frames the march gate scores, and the
                // marching the player sees. Two ways to get there, and arrival
                // alone only catches the first:
                //   * the body reached the point and stands on it, or
                //   * it never will - blocked, or aiming at a lead point projected
                //     ahead of a source that has since stopped (WAN stretches the
                //     lead to seconds, which is why leader_move fails march there
                //     while its clean twin passes).
                // Cancel the goal without teleporting; the verdict is left alone.
                // One-shot, re-armed by the next real walkTo, so it cannot fight
                // the re-issue - and the stall arm needs ~200 ms of evidence so a
                // single blocked frame mid-catchup does not drop a live order.
                float adv = d.haveActual ? dist3(ax, ay, az, d.lx, d.ly, d.lz)
                                         : (WALK_STALL_ADV + 1.0f);
                if (adv <= WALK_STALL_ADV) ++d.walkStallF;
                else                       d.walkStallF = 0;
                bool atDest = dist3(ax, ay, az, d.dx, d.dy, d.dz) <= WALK_ARRIVE_DIST;
                if (atDest || d.walkStallF >= WALK_STALL_FRAMES) {
                    engine::haltMovement(c);
                    d.walkHalted = true; d.walkStallF = 0;
                    if (isSquad && gapNewest > 6.0f)
                        logSquadFreeze(c, newest, d, "walk-halt",
                                       haveActual, ax, ay, az, now, gapNewest);
                }
            } else if (isSquad && d.walkHalted && gapNewest > 6.0f) {
                logSquadFreeze(c, newest, d, "walk-halted-hold",
                               haveActual, ax, ay, az, now, gapNewest);
            }
            d.parked = false;
            // Locomotion mirror for a DRIVEN SQUAD member (Phase 1b gait fix):
            // player-squad bodies take their gait from the player move-order path
            // (Character::setDestination, shift=false) and effectively IGNORE
            // CharMovement::setDesiredSpeed - so walkTo alone renders a WALK clip
            // no matter how fast the host ran (manual 2026-07-17: Adi walks while
            // the host runs). Mirror the host's exact locomotion (currentSpeed +
            // world-space currentMotion, as streamed) so the anim controller
            // blends to the RUN clip from a run-magnitude state. World NPCs obey
            // setDesiredSpeed on the CharMovement path, so they keep the
            // no-mirror behavior (the engine picks their clip from the locomotion
            // it actually performs); mirroring an NPC here would fight that.
            if (isSquad) {
                // Host log (Кат): walkTo dest=1, packets age~0, feet do not
                // move (unselected peer PC ignores player-order setDestination).
                // Place the interpolated sample each tick; walkTo still runs
                // above for clip/pathing. applyPhysMotion feeds Havok velocity
                // so the mesh is not a frozen run-pose slide.
                if (!engine::hasPhysicsBody(c)) engine::restoreMovement(c);
                traceNpc("drive-raw-pre", 0, false);
                bool placed = engine::applyRaw(c, out);
                traceNpc("drive-raw-post", placed?1:0, false);
                if (d.visFollowMs != 0 && now < d.visFollowMs) {
                    engine::teleportVisual(c, out.x, out.y, out.z, out.heading);
                    engine::applyHavokPos(c, out.x, out.y, out.z);
                }
                engine::applyMotion(c, true, out.cSpeed,
                                    out.cMotionX, out.cMotionY, out.cMotionZ);
                engine::applyPhysMotion(c, out.cMotionX, out.cMotionY, out.cMotionZ,
                                        out.cSpeed);
            }
#ifdef KENSHICOOP_NET_DIAG
            if (turnLog) {
                engine::DriveProbe turnAfter;
                bool postOk = engine::readDriveProbe(c, &turnAfter);
                float postX = 0.0f, postY = 0.0f, postZ = 0.0f, postH = 0.0f;
                bool poseOk = engine::readPose(c, &postX, &postY, &postZ, &postH);
                char b[640];
                _snprintf(b, sizeof(b) - 1,
                    "[drive] turn hand=%u,%u dt=%lu mode=%d delay=%lu age=%lu "
                    "reissue=%d halted=%d vis=%d raw=%.1f,%.1f,%.1f/%.2f "
                    "latest=%.1f,%.1f,%.1f/%.2f srcV=%.1f,%.1f,%.1f "
                    "mot=%.2f,%.2f,%.2f prior=%.2f,%.2f,%.2f "
                    "pre=%d:%.1f,%.1f,%.1f/%.2f hk=%d:%.1f,%.1f,%.1f "
                    "post=%d:%.1f,%.1f,%.1f/%.2f hk=%d:%.1f,%.1f,%.1f "
                    "hkvel=%.1f,%.1f,%.1f moving=%d",
                    out.hIndex, out.hSerial, now - turn->turnMs,
                    d.interp.lastMode(), d.interp.lastDelayMs(),
                    now - d.interp.lastArrivalMs(),
                    moved > REISSUE_DIST ? 1 : 0, d.walkHalted ? 1 : 0,
                    (d.visFollowMs != 0 && now < d.visFollowMs) ? 1 : 0,
                    out.x, out.y, out.z, out.heading,
                    newest.x, newest.y, newest.z, newest.heading,
                    vx, vy, vz, out.cMotionX, out.cMotionY, out.cMotionZ,
                    turn->priorMx, turn->priorMy, turn->priorMz,
                    turnPreOk ? 1 : 0,
                    turnPreOk ? turnBefore.mvX : ax,
                    turnPreOk ? turnBefore.mvY : ay,
                    turnPreOk ? turnBefore.mvZ : az, turnPreH,
                    turnPreOk && turnBefore.haveHk ? 1 : 0,
                    turnPreOk && turnBefore.haveHk ? turnBefore.hkX * 10.0f : 0.0f,
                    turnPreOk && turnBefore.haveHk ? turnBefore.hkY * 10.0f : 0.0f,
                    turnPreOk && turnBefore.haveHk ? turnBefore.hkZ * 10.0f : 0.0f,
                    poseOk ? 1 : 0, postX, postY, postZ, postH,
                    postOk && turnAfter.haveHk ? 1 : 0,
                    postOk && turnAfter.haveHk ? turnAfter.hkX * 10.0f : 0.0f,
                    postOk && turnAfter.haveHk ? turnAfter.hkY * 10.0f : 0.0f,
                    postOk && turnAfter.haveHk ? turnAfter.hkZ * 10.0f : 0.0f,
                    postOk && turnAfter.haveHk ? turnAfter.hkVelX * 10.0f : 0.0f,
                    postOk && turnAfter.haveHk ? turnAfter.hkVelY * 10.0f : 0.0f,
                    postOk && turnAfter.haveHk ? turnAfter.hkVelZ * 10.0f : 0.0f,
                    postOk && turnAfter.curMoving ? 1 : 0);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                ++turnWindowLines;
                --turn->linesLeft;
                turn->nextLogMs = now + 100;
            }
#endif
            if (isSquad && haveActual) {
                float step = d.haveActual ? dist3(ax, ay, az, d.lx, d.ly, d.lz) : 1.0f;
                if (step < 0.25f && gapNewest > 6.0f)
                    logSquadFreeze(c, newest, d, "walk-stuck",
                                   haveActual, ax, ay, az, now, gapNewest);
            }
        } else {
            // At rest, task-authoritative: reproduce the host's sit/idle pose
            // at the same fixture, else quiet + park. Bar patrons sit
            // DYNAMICALLY (walk in and SIT_AROUND a stool), so the seat must
            // be actively INJECTED via applyRest->applyTask; AI-suspend is
            // what stops the local AI from standing an NPC back up. For a
            // squad member this is what makes a join squad-mate sit on the
            // same chair instead of standing on it.
            // Stamp the rest-entry edge before applyRest, so a march frame in the
            // engine's post-endAction settle can be told apart from a later relapse.
            if (d.walkBranchPrev || d.restEnterMs == 0) d.restEnterMs = now;
            traceNpc("rest-apply-pre", 0, traceCombatEpisode);
            applyRest(gw, c, d, out, haveActual, ax, ay, az, now, isSquad);
            traceNpc("rest-apply-post", 0, traceCombatEpisode);
            d.haveDest = false;
        }
        // A crawler that STOPS must stop reporting motion, or the clip keeps
        // crawling on the spot. The rest path zeroes the CharMovement mirror for
        // every body; this zeroes the physics pair, and only for a crawler - a body
        // the engine moves itself owns those fields.
        if (crawling && !genuinelyMoving)
            engine::applyPhysMotion(c, 0.0f, 0.0f, 0.0f, 0.0f);
        if (d.crawlDrive && !crawling) {
            d.crawlDrive = false;
            char b[160]; _snprintf(b, sizeof(b) - 1,
                "[prone] CRAWL-DRIVE exit hand=%u,%u bs=%u",
                out.hIndex, out.hSerial, (unsigned)out.bodyState);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        d.walkBranchPrev = genuinelyMoving;

        // ---- Oracles (measured from the body's ACTUAL rendered motion) --------
        // "Active" == the host is genuinely translating, matching the drive's own
        // walk-vs-rest decision (velocity-gated for NPCs, flag-based for the squad
        // leader as validated in Stage 3), so a correctly-parked body at a host
        // fidget is not scored as a smoothness miss.
        // NPCs are judged by the INSTANTANEOUS stream velocity, not the
        // debounced npcMoving: the 1 s walk-hold keeps the drive in the walk
        // branch through source stops, and scoring that trailing second as
        // "active" charges ~75 legitimate at-rest frames per stop to
        // zeroFrac (leader_move zeroFrac 0.66-0.77 vs the 0.3 baseline).
        // Mid-tier / far bodies are excluded from the smoothness/anim/march
        // scoring entirely (Phase 2): their sparse cadence renders differently
        // by design (long-lead walks, occasional reconciliation snaps), Kenshi
        // itself throttles far/offscreen character updates into stepwise
        // motion (an engine LOD fact, not an interp fault), and the gates
        // were tuned for - and must keep guarding - the CLOSE 20 Hz pipeline.
        // Scope by DISTANCE to the own squad (the historical judged
        // population), not just cadence: a boundary walker flaps between
        // cadences faster than the estimate settles (run 111445). The
        // anti-zombie oracle owns mid-tier quality.
        bool oracleNear = !midTier;
        if (oracleNear && !isSquad && haveActual && oracleSquadN > 0) {
            float best = -1.0f;
            for (unsigned int oi = 0; oi < oracleSquadN; ++oi) {
                float dd = dist3(ax, ay, az, oracleSquad[oi].x,
                                 oracleSquad[oi].y, oracleSquad[oi].z);
                if (best < 0.0f || dd < best) best = dd;
            }
            if (best > 200.0f) oracleNear = false;
        }
        bool oracleActive = oracleNear &&
                            (isSquad ? hostMoving
                                     : (haveNewest && vlen > NPC_MOVE_VEL));
        // Motion-onset edge (audit only, see the onset* declarations). Because
        // the test above is instantaneous, this fires every time the body
        // RE-ENTERS the scored population, not just when it first walks - which
        // is precisely the quantity under test.
        if (oracleActive && !d.oracleActivePrev) {
            d.oracleOnsetMs = now;
            ++onsetReentries_;
        }
        d.oracleActivePrev = oracleActive;
        if (oracleActive && haveActual && d.haveActual) {
            float step = dist3(ax, ay, az, d.lx, d.ly, d.lz);
            // Smoothness is only scored at steady sim speed. During the
            // session-start clock catch-up the join sims at up to 2x
            // (timeSlew_, protocol 25) while the host streams positions at
            // 1x wall-clock - about twice the render frames per streamed
            // step, a structural zero-step source that measured the SLEW,
            // not the interp pipeline (zeroFrac flaked 0.2-0.9 run-to-run
            // with the transient inside the window; user-confirmed "join
            // NPCs animate faster" 2026-07-10). Skipped frames are counted
            // so the summary shows how much of the run was excluded.
            if (timeSlew_ > 0.99f && timeSlew_ < 1.01f) {
                ++activeFrames_;
                ++d.activeF;
                // Age this frame against the body's onset and bucket it with its
                // zero/advance outcome, so the audit reports a FRACTION per
                // bucket rather than a raw count that just follows the run's
                // population. A body scored before any onset was recorded is
                // charged to steady, which biases against the hypothesis.
                {
                    unsigned long onsetAge =
                        (d.oracleOnsetMs != 0) ? (now - d.oracleOnsetMs)
                                               : ONSET_SETTLE_MS;
                    bool zeroStep = (step < 0.01f);
                    if (onsetAge < ONSET_EARLY_MS) {
                        ++onActiveEarly_;  if (zeroStep) ++onZeroEarly_;
                    } else if (onsetAge < ONSET_SETTLE_MS) {
                        ++onActiveMid_;    if (zeroStep) ++onZeroMid_;
                    } else {
                        ++onActiveSteady_; if (zeroStep) ++onZeroSteady_;
                    }
                }
                if (step < 0.01f) {
                    ++zeroWhileActive_; ++d.zeroF;
                    // Attribute the frame (see the zp* declarations). Ordered
                    // most-definitive first: a body that is down cannot walk no
                    // matter what else is true of it.
                    if      (coop::bodyIsDown(out.bodyState))      ++zpDown_;
                    else if (coop::bodyIsCarried(out.bodyState))   ++zpCarried_;
                    else if (out.bodyState & (BODY_IN_BED | BODY_IN_CAGE)) ++zpFurn_;
                    else if (out.bodyState & BODY_CHAINED)         ++zpChain_;
                    else if (coop::bodyIsCrawling(out.bodyState))  ++zpCrawl_;
                    else if (isSquad && out.cMoving == 0)          ++zpSquadIdle_;
                    else if (out.bodyState & BODY_SNEAK)           ++zpSneak_;
                    // Free and upright. Did the body move RECENTLY, or is it stuck?
                    // A render frame that outran the engine's character-update step
                    // reads zero without anything being wrong; a body that has not
                    // advanced for ZERO_ALIAS_MS while its source walks is frozen.
                    else if (d.advMs != 0 && (now - d.advMs) < ZERO_ALIAS_MS)
                                                                   ++zpAlias_;
                    else                                           ++zpStall_;
                }
                else d.advMs = now;
                if (step > maxStep_) maxStep_ = step;
            } else {
                ++slewSkipFrames_;
            }

            if (step > TRANSLATE_EPS) {
                // The body physically moved this frame: it MUST report a real
                // walk state, else it is sliding a static pose (the float bug).
                ++translateFrames_;
                bool m = false; float sp = 0.0f;
                if (engine::readMotion(c, &m, &sp) && m && sp > 0.1f)
                    ++walkTruthFrames_;
            }
        } else if (oracleNear && !oracleActive && haveActual && d.haveActual) {
            // Host is AT REST. Is the driven body marching in place? (walk clip
            // playing while the body does not translate). This is the bug the
            // float oracle is blind to.
            float step = dist3(ax, ay, az, d.lx, d.ly, d.lz);
            ++restSampleFrames_;
            bool m = false; float sp = 0.0f;
            if (step < TRANSLATE_EPS && engine::readMotion(c, &m, &sp) && m && sp > 0.1f) {
                ++marchFrames_;
                // Attribute the frame so the fix can target the site that actually
                // dominates. Note sp is currentSpeed - the locomotion speed SETTING,
                // which stays high on a standing body (a parked Garru streams
                // cSpeed=15.2), so the condition above is really "currentlyMoving
                // set while not translating", not a speed measurement.
                const unsigned long MARCH_SETTLE_MS = 250;
                const unsigned long MARCH_DIP_MS    = 200;
                // Only an NPC can land here: a squad body reaches this block with
                // !hostMoving, which is exactly its genuinelyMoving, so the hold
                // buckets are NPC-only and moveSeenMs is always the right clock.
                if (genuinelyMoving) {
                    ++marchHold_;
                    if (d.moveSeenMs != 0 &&
                        (now - d.moveSeenMs) <= MARCH_DIP_MS) ++marchHoldDip_;
                    else ++marchHoldStop_;
                }
                else if (d.restEnterMs != 0 &&
                         (now - d.restEnterMs) <= MARCH_SETTLE_MS) ++marchSettle_;
                else ++marchRelapse_;
            }
        }
        if (haveActual) { d.haveActual = true; d.lx = ax; d.ly = ay; d.lz = az; }
    }
    pruneDriveGrace(now);
    logDriveTelemetry(now);
    ageOutStaleTargets(now);
}

// --- Drive-tick epilogue phases (Phase 7 Workstream C) --------------------
// Split verbatim out of applyTargets' post-loop tail: each reads/writes only
// Replicator members + the tick clock, so behavior is identical.

void Replicator::pruneDriveGrace(unsigned long now) {
    // Prune the recently-driven grace map on a horizon well past the grace
    // window (pointers to despawned bodies must not accumulate; they are
    // never dereferenced, only compared, but the map should stay small).
    for (std::map<Character*, unsigned long>::iterator ds = drivenSeen_.begin();
         ds != drivenSeen_.end(); ) {
        if ((now - ds->second) > 30000) {
            canonicalOf_.erase(ds->first); // same lifetime bound (dangling ptr)
            drivenSeen_.erase(ds++);
        }
        else ++ds;
    }
}

void Replicator::logDriveTelemetry(unsigned long now) {
    if (aiSuspend_ && (now - aiLogTick_) > 3000) {
        aiLogTick_ = now;
        char b[96];
        _snprintf(b, sizeof(b), "[ai] suspended=%u driven=%u",
                  engine::aiSuspendCount(), (unsigned)targets_.size());
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }
    // Interp/drive stat line (~5 s, protocol 36 jumpiness instrumentation).
    // Cumulative counters, so two lines diff into a rate; delay/jit report the
    // WORST live buffer (the adaptive render delay + its jitter estimate).
    // Since the ceiling became cadence-scaled, a large delay is the EXPECTED
    // reading for a mid-band body on a ~500 ms round-robin - it is what lets it
    // interpolate at all. The starvation signal is extrap/clamp outgrowing
    // lerp, not delay itself; jit here is deviation in the SENDER's cadence
    // (ring times are send-stamped), so a rotating mid band reads high by
    // construction and says nothing about the path.
    if (!targets_.empty() && (now - interpLogTick_) > 5000) {
        interpLogTick_ = now;
        unsigned long maxDelay = 0; float maxJit = 0.0f;
        for (std::map<Key, Driven>::iterator it = targets_.begin();
             it != targets_.end(); ++it) {
            if (!it->second.fresh) continue;
            if (it->second.interp.lastDelayMs() > maxDelay)
                maxDelay = it->second.interp.lastDelayMs();
            if (it->second.interp.jitter() > maxJit)
                maxJit = it->second.interp.jitter();
        }
        char b[288];
        _snprintf(b, sizeof(b) - 1,
            "[interp] lerp=%lu extrap=%lu clamp=%lu seg=%lu single=%lu "
            "snapSq=%lu snapNpc=%lu reissueSq=%lu reissueNpc=%lu restFlip=%lu "
            "delay=%lu jit=%.1f starve=%u snapMid=%lu restFlipMid=%lu",
            interpLerp_, interpExtrap_, interpClampOld_, interpSegSnap_,
            interpSingle_, hardSnapSquad_, hardSnapNpc_,
            walkReissueSquad_, walkReissueNpc_, restFlipNpc_, maxDelay, maxJit,
            starveHeldNow_, hardSnapMid_, restFlipMid_);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        // Worst zero-step contributor (Phase 2 smoothness diagnosis): name the
        // hand charging the most frozen-while-active frames to the oracle.
        {
            const Driven* worst = 0; const Key* wk = 0;
            for (std::map<Key, Driven>::iterator it = targets_.begin();
                 it != targets_.end(); ++it) {
                if (!worst || it->second.zeroF > worst->zeroF) {
                    worst = &it->second; wk = &it->first;
                }
            }
            if (worst && worst->zeroF > 0) {
                char z[144]; _snprintf(z, sizeof(z) - 1,
                    "[interp] worstZero hand=%u,%u zero=%lu active=%lu seg=%lu",
                    wk->i, wk->s, worst->zeroF, worst->activeF,
                    worst->interp.lastSegMs());
                z[sizeof(z) - 1] = '\0'; coop::logLine(z);
            }
        }
    }
    // Combat warp-diagnosis rollup (~5 s, Phase 1). Quiet until combat has
    // happened this session (combatOrder_ > 0), so a peaceful run stays clean.
    // Cumulative counters diff into rates (the combat_snap_rate oracle); armed
    // counts + maxPersist are LIVE (a body persistently snapping is diverging in
    // a directed way - wrong target / wrong place - not occasionally churning).
    if (combatOrder_ > 0 && (now - combatLogTick_) > 5000) {
        combatLogTick_ = now;
        unsigned int armed = 0; unsigned long maxPersist = 0;
        for (std::map<Key, Driven>::iterator it = targets_.begin();
             it != targets_.end(); ++it) {
            if (it->second.combatArmed) ++armed;
            if (it->second.combatSnapCount > maxPersist)
                maxPersist = it->second.combatSnapCount;
        }
        char b[208];
        _snprintf(b, sizeof(b) - 1,
            "[combat] stats snap=%lu slide=%lu softWalk=%lu order=%lu wrongTgt=%lu "
            "armed=%u maxPersist=%lu",
            combatSnapTotal_, combatSlide_, combatSoftWalk_, combatOrder_,
            combatWrongTgt_, armed, maxPersist);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }
    if (gateAuthority_ && (now - trustLogTick_) > 3000) {
        trustLogTick_ = now;
        unsigned int trusted = 0;
        for (std::map<Key, Driven>::iterator it = targets_.begin(); it != targets_.end(); ++it)
            if (it->second.trusted) ++trusted;
        char b[112];
        _snprintf(b, sizeof(b), "[trust] trusted=%u driven=%u grants=%lu revokes=%lu",
                  trusted, (unsigned)targets_.size() - trusted, trustGrants_, trustRevokes_);
        b[sizeof(b) - 1] = '\0';
        coop::logLine(b);
    }
}

void Replicator::ageOutStaleTargets(unsigned long now) {
    // Step 6: age out long-stale entries so a session's worth of interest-boundary
    // passers-by doesn't accumulate forever. Reliable-event latches are PRESERVED
    // (a dead body must stay dead even while unstreamed); everything else is
    // reconstructed from the stream if the entity ever returns.
    const unsigned long TARGET_STALE_MS = 30000;
    for (std::map<Key, Driven>::iterator it = targets_.begin(); it != targets_.end(); ) {
        Driven& d = it->second;
        bool stale   = (d.lastSeenMs == 0) || (now - d.lastSeenMs > TARGET_STALE_MS);
        // A successful census/mint correction can precede any real entity
        // sample. Keep that binding's empty inclusive floor until a newer
        // sample arrives or its source retires; it is not a fabricated stream.
        bool latched = d.deathLatched || d.koLatched ||
            (d.interp.empty() && d.interp.source().valid());
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        if (stale && !latched && nativeEpisode.active) {
            const u32 key[5]={it->first.t,it->first.c,it->first.cs,it->first.i,it->first.s};
            if (!memcmp(key,nativeEpisode.key,sizeof(key))) nativeEpisode.retire();
        }
#endif
        if (stale && !latched) targets_.erase(it++);
        else ++it;
    }
    // The authority hysteresis counters are pruned in enforceHostAuthority (by
    // what its local-NPC enumeration actually saw), NOT here by targets_
    // membership: a join-local NPC the host NEVER streamed is never in targets_,
    // and erasing its counter every tick reset the unstreamed streak to 1 forever,
    // so the suppress threshold (75 frames) was unreachable - the "phantom walker
    // on the join that never gets hidden" bug.
}

void Replicator::sweepCarries(GameWorld* gw) {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    nativeEpisode.retire(); // real peer/scope teardown, not LANDING completion
#endif
    thrown_.clear();
    if (!carrySync_ && !furnSync_) return;
    // The departed peer's stream will never author its drop/exit edges, so any
    // driven (non-owned) copy still carrying gets a local ragdoll drop here
    // (the carried body then returns to the ordinary KO/down channels), and
    // any driven copy still occupying furniture (protocol 19) gets a local
    // release the same way. Passengers are then parked + restoreMovement so a
    // disconnect-with-body-on-shoulder cannot leave Havok dead forever.
    std::vector<Key> passengers;
    for (std::map<Key, Driven>::iterator it = targets_.begin();
         it != targets_.end(); ++it) {
        const Key& k = it->first;
        if (ownHands_.find(k) != ownHands_.end()) continue;
        Character* c = engine::resolveCharByHand(k.i, k.s, k.t, k.c, k.cs);
        unsigned int pickupActor[5];
        if (c && engine::readObjectHand(reinterpret_cast<RootObject*>(c),pickupActor) &&
            engine::environmentPickupActorPending(pickupActor)) continue;
        Driven& d = it->second;
        if (carrySync_) {
            unsigned int ch[5] = { 0, 0, 0, 0, 0 };
            bool havePass = false;
            if (c) {
                engine::CarryRead cr;
                if (engine::readCarry(c, &cr) && cr.carrying) {
                    for (int ci = 0; ci < 5; ++ci) ch[ci] = cr.carried[ci];
                    havePass = true;
                    bool ok = engine::applyDrop(c, true);
                    char b[128]; _snprintf(b, sizeof(b) - 1,
                        "[carry] SWEEP DROP carrier=%u,%u ok=%d", k.i, k.s, ok ? 1 : 0);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                }
            } else if (d.hadCarry) {
                for (int ci = 0; ci < 5; ++ci) ch[ci] = d.lastCarried[ci];
                havePass = true;
                char b[128]; _snprintf(b, sizeof(b) - 1,
                    "[carry] SWEEP DROP carrier=%u,%u (gone, remembered passenger)",
                    k.i, k.s);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
            if (havePass) {
                Key pk; pk.t = ch[0]; pk.c = ch[1]; pk.cs = ch[2];
                pk.i = ch[3]; pk.s = ch[4];
                passengers.push_back(pk);
            }
            d.hadCarry = false;
            d.carryNoSeeTick = 0;
        }
        if (!c) continue;
        if (furnSync_) {
            engine::FurnitureRead fr;
            if (engine::readFurniture(c, &fr) && fr.valid && fr.kind != 0) {
                bool ok = engine::applyFurniture(gw, c, fr.furn, fr.kind, false);
                char b[128]; _snprintf(b, sizeof(b) - 1,
                    "[furn] SWEEP EXIT occ=%u,%u kind=%d ok=%d",
                    k.i, k.s, fr.kind, ok ? 1 : 0);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
            it->second.furnNoSeeTick = 0;
        }
    }
    for (unsigned int pi = 0; pi < passengers.size(); ++pi) {
        const Key& pk = passengers[pi];
        Character* who = engine::resolveCharByHand(pk.i, pk.s, pk.t, pk.c, pk.cs);
        settleDroppedBody(gw, pk, who, false, 0, 0, 0, 0, "sweep");
    }
    // Owned / still-local passengers whose carrier Character* never resolved:
    // still flagged beingCarried, but no living body is carrying them.
    if (carrySync_ && gw) {
        Character* pcs[64];
        unsigned int np = engine::listPlayerChars(gw, pcs, 64);
        for (unsigned int i = 0; i < np; ++i) {
            engine::CarryRead cr;
            if (!engine::readCarry(pcs[i], &cr) || !cr.beingCarried) continue;
            unsigned int h[5];
            if (!engine::readHand(pcs[i], h)) continue;
            bool held = false;
            for (unsigned int j = 0; j < np && !held; ++j) {
                engine::CarryRead cc;
                if (engine::readCarry(pcs[j], &cc) && cc.carrying &&
                    cc.carried[3] == h[0] && cc.carried[4] == h[1])
                    held = true;
            }
            for (std::map<Key, Driven>::iterator it = targets_.begin();
                 it != targets_.end() && !held; ++it) {
                Character* car = engine::resolveCharByHand(
                    it->first.i, it->first.s, it->first.t, it->first.c, it->first.cs);
                engine::CarryRead cc;
                if (car && engine::readCarry(car, &cc) && cc.carrying &&
                    cc.carried[3] == h[0] && cc.carried[4] == h[1])
                    held = true;
            }
            if (held) continue;
            Key pk; pk.i = h[0]; pk.s = h[1]; pk.t = h[2]; pk.c = h[3]; pk.cs = h[4];
            settleDroppedBody(gw, pk, pcs[i], false, 0, 0, 0, 0, "sweep-orphan");
        }
    }
}

void Replicator::applyRest(GameWorld* gw, Character* c, Driven& d, const EntityState& out,
                           bool haveActual, float ax, float ay, float az,
                           unsigned long now, bool isSquad) {
#ifdef KENSHICOOP_NET_DIAG
    NpcPlacementProbe placement(!isSquad && proxyByKey_.count(keyOf(out)) != 0,
        c, out, d.interp, cfg_, d.lastSeenMs, d.streamOwner);
#endif
    // A pose intent is (author, task, full subject hand). An authority handoff
    // can reuse the same remote hand for a different native fixture.
    // Task changes can also occur without a walking edge.
    // Ignore transient NONE until the sustained-clear detector below fires.
    // Carried-body sync (protocol 18): TASK_CARRY_BODY is a SYNTHETIC marker
    // (the carry self-heal in applyTargets owns it), not an engine task - never
    // inject it as a pose. A stationary carrier just parks like a task-less body
    // (the engine's own carry attach keeps the shoulder animation running).
    bool syntheticCarry = coop::taskIsCarry(out.task);
    Key poseSubject; poseSubject.t = out.sType; poseSubject.c = out.sContainer;
    poseSubject.cs = out.sContainerSerial; poseSubject.i = out.sIndex; poseSubject.s = out.sSerial;
    if (!syntheticCarry && out.task != TASK_NONE &&
        (d.streamOwner != d.issuedPoseOwner || out.task != d.issuedTask || !(poseSubject == d.issuedPoseSubject))) {
        { char b[96]; _snprintf(b, sizeof(b) - 1,
            "[pose] rest re-arm task %u -> %u", (unsigned)d.issuedTask,
            (unsigned)out.task); b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
        d.taskApplied = false; d.taskBad = false; d.taskRetries = 0;
        d.issuedTask = out.task;
        d.issuedPoseSubject = poseSubject;
        d.issuedPoseOwner = d.streamOwner;
        d.fixtureXlateLogged = false;
    }
    // Debounced task-clear (job removal). The re-arm above deliberately IGNORES
    // host->NONE frames so a transient capture blip can't tear down a committed sit/
    // operate pose. But a genuine un-assign where the body stays STATIONARY (the
    // movement re-arm in applyTargets never fires) streams NONE continuously - hold
    // through blips, but after TASK_CLEAR_MS of sustained NONE release the held pose
    // so the peer stops reproducing the order (falls through to clearGoals+endAction+
    // park below). Carry is synthetic (owned by the carry self-heal) - never clear on
    // it. Mirrors carryNoSeeTick/furnNoSeeTick.
    if (!syntheticCarry && out.task == TASK_NONE &&
        (d.taskApplied || d.issuedTask != TASK_NONE)) {
        if (d.taskNoneTick == 0) {
            d.taskNoneTick = now; // streak starts; hold this frame
        } else if (coop::poseClearElapsed(d.taskNoneTick, now, TASK_CLEAR_MS)) {
            { char b[112]; _snprintf(b, sizeof(b) - 1,
                "[pose] task-clear hand=%u,%u was=%u", out.hIndex, out.hSerial,
                (unsigned)d.issuedTask); b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
            // clearAllAIGoals does not remove a player-rank pose order. Flush
            // it once at the current authoritative position before idle-parking.
            engine::orderMoveTo(c, out.x, out.y, out.z);
            d.parked = false;
            d.taskApplied = false; d.taskBad = false; d.taskRetries = 0;
            d.issuedTask = TASK_NONE; d.taskNoneTick = 0;
        }
    } else {
        d.taskNoneTick = 0; // any real task (incl. a genuine re-arm) cancels the streak
    }
    // Commit a reproducible pose (sit/operate) at the SAME fixture, once.
    // Attempts are throttled (TASK_RETRY_MS) so a retried far-fixture apply
    // doesn't clearGoals every frame.
    if (!syntheticCarry && out.task != TASK_NONE && !d.taskBad && !d.taskApplied &&
        (d.taskRetries == 0 || (now - d.taskTick) >= TASK_RETRY_MS)) {
        // I9: detach from the town-AI FIRST (once) so nothing auto-tasks this NPC,
        // then reproduce the pose via the PLAYER-ORDER path (explicit seat location)
        // so it pins THIS stool instead of running SIT_AROUND's own seat search.
        //
        // Step-2 pruning candidate: with AI-suspend as the default quieting layer
        // the town-AI's re-tasker never runs, so the detach (which carries the
        // hand-identity hazard - it re-containers the body) may be redundant.
        // detachUses_ measures how often this fires; KENSHICOOP_NO_DETACH=1 skips
        // it for a manual A/B before any deletion.
        // NEVER detach a player-squad member: separateIntoMyOwnSquad re-containers
        // the body into a NEW platoon (a new hand), destroying the save-stable
        // identity every hand-keyed protocol relies on. Squad members have no
        // town-AI re-tasker anyway (they are player-controlled + peer-driven).
        // NEVER detach a CHAINED body either (world_parity 2026-07-17): the
        // chained fall-through routes working slaves here, and the detach
        // re-containered each one (Pao 1,42 -> 1,53 etc.) - the old hand
        // stopped resolving (drive dropped it, census couldn't match) and the
        // new-hand body was census-absent, so suppression HID it: the "many
        // units on the host missing on the join" manual finding. AI-suspend
        // (default-on) already quiets the town-AI re-tasker for them.
        bool chained = (out.bodyState & BODY_CHAINED) != 0;
        if (!d.detached && !noDetach_ && !isSquad && !chained &&
            !engine::isTraderCharacter(c)) {
#ifdef KENSHICOOP_NET_DIAG
            placement.read("rest-detach", -1, out.x,out.y,out.z);
#endif
            d.detached = engine::detachFromTownAI(gw,c);
            if (d.detached) ++detachUses_;
#ifdef KENSHICOOP_NET_DIAG
            placement.read("rest-detach", 1, out.x,out.y,out.z);
#endif
        }
        // A construction site arrives in the PLACER's key space (its runtime hand
        // differs per client - see buildKeyForLocalHand). Map it to the hand that
        // site has HERE before ordering, or applyTaskOrder resolves nothing, the
        // builder parks, and the body jitters with no construction animation.
        const EntityState* posed = &out;
        EntityState xlated;
        bool siteUnresolved = false;
        if (engine::isBuildSiteTask((int)out.task)) {
            Key sk; sk.t = out.sType; sk.c = out.sContainer;
            sk.cs = out.sContainerSerial; sk.i = out.sIndex; sk.s = out.sSerial;
            unsigned int lh[5];
            if (localHandForBuildKey(sk, lh)) {
                xlated = out;
                xlated.sType = lh[0]; xlated.sContainer = lh[1];
                xlated.sContainerSerial = lh[2];
                xlated.sIndex = lh[3]; xlated.sSerial = lh[4];
                posed = &xlated;
            } else {
                siteUnresolved = true;
            }
        } else {
            // Pose descriptors are author-scoped. Never resolve an unpaired
            // runtime subject through a colliding raw hand from another process.
            Key sk; sk.t = out.sType; sk.c = out.sContainer;
            sk.cs = out.sContainerSerial; sk.i = out.sIndex; sk.s = out.sSerial;
            unsigned int lh[5];
            const int pairing=localHandForPoseFixtureKey(sk,d.streamOwner,lh);
            if (pairing<0) siteUnresolved=true;
            if (pairing>0 &&
                (lh[0] != out.sType || lh[1] != out.sContainer ||
                 lh[2] != out.sContainerSerial || lh[3] != out.sIndex ||
                 lh[4] != out.sSerial)) {
                xlated = out;
                xlated.sType = lh[0]; xlated.sContainer = lh[1];
                xlated.sContainerSerial = lh[2];
                xlated.sIndex = lh[3]; xlated.sSerial = lh[4];
                posed = &xlated;
                if (!d.fixtureXlateLogged) {
                    d.fixtureXlateLogged = true;
                    char b[208]; _snprintf(b, sizeof(b) - 1,
                        "[pose] fixture xlate hand=%u,%u task=%u wire=%u.%u.%u.%u.%u"
                        " -> local=%u.%u.%u.%u.%u",
                        out.hIndex, out.hSerial, (unsigned)out.task,
                        sk.t, sk.c, sk.cs, sk.i, sk.s,
                        lh[0], lh[1], lh[2], lh[3], lh[4]);
                    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                }
            }
        }
        if (siteUnresolved) {
            // The PLACE row that mints this site rides a DIFFERENT channel, so a
            // build pose can arrive first. Ordering the placer's untranslated hand
            // would resolve nothing and latch taskBad, parking the builder for the
            // whole construction - retry until the mint lands, and only give up on
            // the same bounded streak a far fixture gets (a genuinely removed site
            // never resolves).
            d.taskTick = now;
            if (++d.taskRetries >= TASK_FAR_RETRY_MAX) d.taskBad = true;
            char b[176]; _snprintf(b, sizeof(b) - 1,
                "[pose] build-site unresolved hand=%u,%u wire=%u.%u.%u.%u.%u try=%u bad=%d",
                out.hIndex, out.hSerial, out.sType, out.sContainer,
                out.sContainerSerial, out.sIndex, out.sSerial, d.taskRetries,
                d.taskBad ? 1 : 0);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        } else {
#ifdef KENSHICOOP_NET_DIAG
            placement.read("rest-order-submit", -1, out.x,out.y,out.z, true);
#endif
            int r = engine::applyTaskOrder(c, *posed);
#ifdef KENSHICOOP_NET_DIAG
            placement.read("rest-order-submit", 1, out.x,out.y,out.z);
#endif
            ++sitOrders_;
            d.taskTick = now;
            { char b[208]; _snprintf(b, sizeof(b) - 1,
                "[pose] applyOrder hand=%u,%u task=%u subj=%u,%u,%u wire=%u,%u det=%d r=%d try=%u",
                out.hIndex, out.hSerial, (unsigned)out.task,
                posed->sIndex, posed->sSerial, posed->sType,
                out.sIndex, out.sSerial, d.detached ? 1 : 0, r,
                d.taskRetries);
              b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
            if (r == 2) { d.taskApplied = true; d.taskRetries = 0; } // submitted, not proof of settled fixture use
            else if (r == 1) d.taskBad = true; // fixture not loaded here -> park
            else if (r == 3) {
                // Far fixture: usually the interp target lagging a snap-into-fixture
                // on the owner (bed entry teleports the body instantly). The park
                // drive converges the body meanwhile; retry until the gate passes,
                // latch bad only when the mismatch persists (genuinely wrong fixture).
                if (++d.taskRetries >= TASK_FAR_RETRY_MAX) d.taskBad = true;
            }
            // r <= 0 / -1: leave unapplied this frame; fall through to park.
        }
    }
    // Drift guard: a committed pose that wandered off the host transform (the
    // engine re-pathed the body to the fixture) is abandoned for a held park.
    //
    // EXCEPT a construction site (2026-08-01). Two builders working the same
    // structure legitimately stand at DIFFERENT points on it - each client's
    // engine picks its own work spot along the footprint, which for anything
    // bigger than a shack exceeds TASK_DRIFT_MAX (field: 4.26 m apart on a
    // two-storey against a 4.0 m limit). Drift is not evidence of a wrong
    // fixture here the way it is for a seat: the site was resolved by explicit
    // key translation, so it IS the right one. Abandoning it latches taskBad,
    // which drops the builder back to the position drive - the jitter that
    // reproducing this pose exists to remove.
    if (d.taskApplied && haveActual && (now - d.taskTick) > TASK_GRACE_MS &&
        !engine::isBuildSiteTask((int)out.task) &&
        dist3(ax, ay, az, out.x, out.y, out.z) > TASK_DRIFT_MAX) {
        float dd = dist3(ax, ay, az, out.x, out.y, out.z);
        { char b[160]; _snprintf(b, sizeof(b) - 1,
            "[pose] drift-abandon hand=%u,%u drift=%.2f > %.2f",
            out.hIndex, out.hSerial, dd, (double)TASK_DRIFT_MAX);
          b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
        d.taskApplied = false; d.taskBad = true;
    }
    if (d.taskApplied) {
        d.parked = false; // the engine holds the seated/idle pose; don't fight it
        // Native work orders choose their own facing on each process. Keep the
        // author's heading without resetting the held task or its animation.
        engine::faceWorkPose(c, out);
        // NOTE: do NOT AI-suspend a held bed pose. The engine's decision layer
        // (Character::periodicUpdate) is what plays/maintains the lie-down sleep
        // clip; suspending it leaves the body placed in the bed but STANDING on
        // it (manual test 2026-07-17). The wake-and-move desync is handled by the
        // bed fast-exit in applyTargets (Fix A), so no re-sleep guard is needed
        // here - the driven copy follows the host the instant it moves.
        return;
    }
    // Fallback (no task / fixture missing / drifted): quiet the AI and hold the
    // host transform. Settle once (clean halt+teleport), then only re-place on
    // drift WITHOUT halting (halting every frame freezes the idle clip on frame 0).
    //
    // Step-2 finding (2026-07-05 A/B): the once-on-rest-entry clearGoals variant
    // was tried and REVERTED - coupled with suspension it degraded npc_sync
    // smoothness/tracking, and the relapse counters below proved the residual
    // quieting patchwork is still load-bearing even under AI-suspend (relapse
    // fired ~100-1000x/run in BOTH modes). The per-tick clear stays; the QUIET
    // counters stay as permanent health telemetry.
    engine::clearGoals(c);
    d.goalsCleared = true;
    // I10: a node-anchored stander (STAND_AT_NODE, not reproducible) that we
    // suspend mid-walk keeps EXECUTING its walk-to-node action, so held in place it
    // marches. END its current action once so the (already AI-suspended) body drops
    // to idle instead of marching, then hold the transform.
    //
    // NOTE: we deliberately do NOT detach standers from the town-AI here. Detaching
    // a sitter is safe because it is immediately re-anchored by a persistent sit
    // ORDER; a stander gets no replacement intent, so once detached into its own
    // squad it wanders off the spot (observed: standers went ABSENT). endAction
    // under the existing AI-suspend is enough to quiet the march without detaching.
    float gapOut = haveActual ? dist3(ax, ay, az, out.x, out.y, out.z) : 0.0f;
    if (!d.parked) {
        engine::endAction(c); // stop the residual walk -> idle (not march in place)
#ifdef KENSHICOOP_NET_DIAG
        placement.read("rest-park-interp", -1, out.x,out.y,out.z);
#endif
        if (engine::park(c, out.x, out.y, out.z, out.heading)) d.parked = true;
#ifdef KENSHICOOP_NET_DIAG
        placement.read("rest-park-interp", 1, out.x,out.y,out.z);
#endif
    } else if (gapOut > REPARK_DIST) {
#ifdef KENSHICOOP_NET_DIAG
        placement.read("rest-raw-interp", -1, out.x,out.y,out.z);
#endif
        engine::applyRaw(c, out);
#ifdef KENSHICOOP_NET_DIAG
        placement.read("rest-raw-interp", 1, out.x,out.y,out.z);
#endif
    }
    // I11: endAction once is not enough for every stander - some RE-ACQUIRE a
    // walk action after settling and march again. Re-quiet only when the body
    // actually reports a walk motion while we hold it stationary (the precise
    // march signature), so a genuinely idle body's clip is never reset.
    //
    // Step-2 pruning candidate: under default AI-suspend the relapse source (the
    // AI re-acquiring a walk) should be gone. quietRelapse_ counts every firing
    // ("SCENARIO QUIET relapse=N" per run); sustained zeros = safe to delete.
    {
        bool reMoving = false; float reSpeed = 0.0f;
        if (engine::readMotion(c, &reMoving, &reSpeed) && reMoving && reSpeed > 0.1f) {
            engine::endAction(c);
            ++quietRelapse_;
        }
    }
    engine::applyMotion(c, false, 0.0f, 0.0f, 0.0f, 0.0f);
}


} // namespace coop

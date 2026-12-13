// prototest - the asserting unit layer for the KenshiCoop wire protocol.
//
// Runs in milliseconds, before any game launch, as step 0 of every regression
// tier (scripts/regress.ps1). Locks three things:
//   1. The WIRE CONTRACT: exact packed sizes + field offsets of every packet in
//      src/netproto/Wire.h. A padding/reorder slip silently desyncs both
//      clients (they memcpy struct bytes); this catches it at compile-run time.
//   2. The CONTENT HASH (src/netproto/ContentHash.h): the inventory-sync
//      convergence key. Must be deterministic, field-sensitive, and
//      order-independent across entries - cross-client equality of these sums
//      IS the inv oracle's proof.
//   3. The INTERPOLATION BUFFER (src/plugin/sync/Interp.cpp): bracketing,
//      clamping, dead-reckoning cap, staleness, teleport snap.
//
// Zero game dependencies. Exit code = number of failed checks (0 = PASS).
//
// Build: cmd /c scripts\build_prototest.cmd  ->  dist\prototest.exe

#define _CRT_SECURE_NO_WARNINGS 1
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <cstdio>
#include <cstring>

#include "../netproto/Wire.h"
#include "../netproto/EnvironmentItems.h"
#include "../netproto/ContentHash.h"
#include "../plugin/sync/Interp.h"
#include "../plugin/core/SourceCapture.h"
#include "../plugin/core/OwnRanks.h"
#include "../plugin/core/SteamId.h"
#include "../plugin/core/UdpEndpoint.h"
#include "../plugin/core/PlayerNick.h"
#include "../plugin/core/SemVer.h"
#include "../plugin/core/WorkPose.h"
#include "../plugin/core/DeathLatch.h"
#include "../plugin/core/Inbound.h" // Phase 0 queue-lifecycle fixes (header-only)
#include "../plugin/game/EngineFaults.h" // Phase 5c: fault throttle (pure inline)
#include "../plugin/game/EngineCaps.h"   // Phase 5d: capability registry (pure inline)
#include "../plugin/sync/ChangeGate.h"   // Phase 6: change-gated send/accept policy
#include "../plugin/sync/SaveXfer.h"     // Part A: real save-transfer receiver end-to-end

#include <set>
#include <string>
#include <vector>
#include <windows.h>

using namespace coop;

// SaveXfer.cpp logs through coop::logLine/logErrLine; CoopLog.cpp is NOT part of
// this CRT-only build, so provide inert definitions to satisfy the linker (the
// round-trip test only cares about the staged/committed bytes, not the log).
namespace coop {
    void logLine(const char*) {}
    void logErrLine(const char*) {}
}

static int g_failed = 0;
static int g_total  = 0;

#define CHECK(name, cond) do { \
    ++g_total; \
    if (cond) { std::printf("  ok   %s\n", name); } \
    else      { std::printf("  FAIL %s\n", name); ++g_failed; } \
} while (0)

#define CHECK_EQ(name, actual, expected) do { \
    ++g_total; \
    unsigned long long a_ = (unsigned long long)(actual); \
    unsigned long long e_ = (unsigned long long)(expected); \
    if (a_ == e_) { std::printf("  ok   %s (= %llu)\n", name, a_); } \
    else { std::printf("  FAIL %s (actual %llu != expected %llu)\n", name, a_, e_); ++g_failed; } \
} while (0)

#include "UiPresentationTests.h"
#include "ProceduralWorldTests.h"
#include "InventorySnapshotTests.h"
#include "InventoryTransactionTests.h"
#include "LockAuthorityTests.h"

// ---- 1. Wire contract: packed sizes ------------------------------------------

static void testSizes() {
    std::printf("== wire struct sizes (the packed contract both clients memcpy) ==\n");
    CHECK_EQ("sizeof(HelloPacket)",             sizeof(HelloPacket),             4);
    CHECK_EQ("sizeof(WelcomePacket)",           sizeof(WelcomePacket),           7);
    CHECK_EQ("sizeof(EventPacket)",             sizeof(EventPacket),             71); // v57: +xyz/heading/poseValid
    CHECK_EQ("sizeof(EntityState)",             sizeof(EntityState),             79);
    CHECK_EQ("sizeof(EntityBatchHeader)",       sizeof(EntityBatchHeader),       14); // v35: +sendMs; v44: +epoch
    CHECK_EQ("sizeof(InvItemEntry)",            sizeof(InvItemEntry),            166);
    CHECK_EQ("sizeof(InvSnapshotHeader)",       sizeof(InvSnapshotHeader),       45);
    CHECK_EQ("sizeof(WorldItemEntry)",          sizeof(WorldItemEntry),          73);
    CHECK_EQ("sizeof(WorldItemSnapshotHeader)", sizeof(WorldItemSnapshotHeader), 6);
    CHECK_EQ("sizeof(WorldItemRemoveHeader)",   sizeof(WorldItemRemoveHeader),   6);
    CHECK_EQ("sizeof(WorldItemClaimHeader)",    sizeof(WorldItemClaimHeader),    10); // v47
    CHECK_EQ("sizeof(WorldDropPacket)",         sizeof(WorldDropPacket),         196);
    CHECK_EQ("sizeof(WorldPickupPacket)",       sizeof(WorldPickupPacket),       91); // v40: +item identity
    CHECK_EQ("sizeof(InvXferPacket)",           sizeof(InvXferPacket),           257); // v87/private90: exact world context

    CHECK_EQ("sizeof(MedPartEntry)",            sizeof(MedPartEntry),            19);
    CHECK_EQ("sizeof(MedicalPacket)",           sizeof(MedicalPacket),           467);
    CHECK_EQ("sizeof(TreatmentPacket)",         sizeof(TreatmentPacket),         77);
    CHECK_EQ("sizeof(CombatHitPacket)",         sizeof(CombatHitPacket),         37);
    CHECK_EQ("sizeof(SpeedPacket)",             sizeof(SpeedPacket),             14);
    CHECK_EQ("sizeof(StatsPacket)",             sizeof(StatsPacket),             194);
    CHECK_EQ("sizeof(StealthPacket)",           sizeof(StealthPacket),           427);
    CHECK_EQ("sizeof(SpawnReqPacket)",          sizeof(SpawnReqPacket),          29);
    CHECK_EQ("sizeof(SpawnInfoPacket)",         sizeof(SpawnInfoPacket),         215);
    CHECK_EQ("sizeof(MoneyPacket)",             sizeof(MoneyPacket),             13);
    CHECK_EQ("sizeof(MoneyDeltaPacket)",        sizeof(MoneyDeltaPacket),        13);
    CHECK_EQ("sizeof(FactionPacket)",           sizeof(FactionPacket),           61);
    CHECK_EQ("sizeof(TimePacket)",              sizeof(TimePacket),              21);
    CHECK_EQ("sizeof(DoorPacket)",              sizeof(DoorPacket),              55);
    CHECK_EQ("sizeof(BuildPlacePacket)",        sizeof(BuildPlacePacket),        94);
    CHECK_EQ("sizeof(BuildStatePacket)",        sizeof(BuildStatePacket),        34);
    CHECK_EQ("sizeof(BuildDoorPacket)",         sizeof(BuildDoorPacket),         32);
    CHECK_EQ("sizeof(BuildRemovePacket)",       sizeof(BuildRemovePacket),       29);
    CHECK_EQ("sizeof(SaveReqPacket)",           sizeof(SaveReqPacket),           57);
    CHECK_EQ("sizeof(SaveBeginPacket)",         sizeof(SaveBeginPacket),         67);
    CHECK_EQ("sizeof(SaveFileHeader)",          sizeof(SaveFileHeader),          19);
    CHECK_EQ("sizeof(SaveDoneHeader)",          sizeof(SaveDoneHeader),          11);
    CHECK_EQ("sizeof(SaveAckPacket)",           sizeof(SaveAckPacket),           20);
    CHECK_EQ("sizeof(LoadGoPacket)",            sizeof(LoadGoPacket),            69);
    CHECK_EQ("sizeof(LoadReqPacket)",           sizeof(LoadReqPacket),           57);
    CHECK_EQ("sizeof(LoadNackPacket)",          sizeof(LoadNackPacket),          61);
    CHECK_EQ("sizeof(ProdPacket)",              sizeof(ProdPacket),              109);
    CHECK_EQ("sizeof(NpcCensusHeader)",         sizeof(NpcCensusHeader),         7); // v35: census
    CHECK_EQ("sizeof(ResearchPacket)",          sizeof(ResearchPacket),          57); // v37: research
    CHECK_EQ("sizeof(DeedPacket)",              sizeof(DeedPacket),              78); // v54: deeds
    CHECK_EQ("sizeof(FixturePacket)",           sizeof(FixturePacket),           327); // v74: authoritative native pose descriptor
    CHECK_EQ("sizeof(CamHintPacket)",           sizeof(CamHintPacket),           17); // v43: camera hint
    CHECK_EQ("sizeof(CellClaimPacket)",         sizeof(CellClaimPacket),         21); // v49: cell claim
    CHECK_EQ("sizeof(InvXferAckPacket)",        sizeof(InvXferAckPacket),        49); // v88/private91: exact world/load echo
    CHECK_EQ("sizeof(EnvironmentGroupPlacement)", sizeof(EnvironmentGroupPlacement), 32);
    CHECK_EQ("sizeof(EnvironmentGroupDescriptor)", sizeof(EnvironmentGroupDescriptor), 456);
    CHECK_EQ("sizeof(EnvironmentLoadedSourceDescriptor)", sizeof(EnvironmentLoadedSourceDescriptor), 268);
    CHECK_EQ("sizeof(EnvironmentItemObject)", sizeof(EnvironmentItemObject), 1606);
    CHECK_EQ("sizeof(EnvironmentItemPacket)", sizeof(EnvironmentItemPacket), 1652); // v89/private92: immutable group birth placement
    CHECK_EQ("EnvironmentGroupDescriptor.placement", offsetof(EnvironmentGroupDescriptor,placement), 424);
    CHECK_EQ("EnvironmentItemObject.group", offsetof(EnvironmentItemObject,group), 882);
    CHECK_EQ("EnvironmentItemObject.loadedSource", offsetof(EnvironmentItemObject,loadedSource), 1338);
    CHECK_EQ("EnvironmentItemPacket.object", offsetof(EnvironmentItemPacket,object), 46);
#ifdef KENSHICOOP_NET_DIAG
    CHECK_EQ("sizeof(DebugLogFileHeader)", sizeof(DebugLogFileHeader), 11);
#endif

    // Carried-body sync (protocol 18): the synthetic carry task must never
    // collide with TASK_NONE, the combat stances, or a real engine task key
    // (small ints), and it must classify as carry but NOT as combat.
    CHECK("TASK_CARRY_BODY != TASK_NONE",         TASK_CARRY_BODY != TASK_NONE);
    CHECK("TASK_CARRY_BODY != TASK_COMBAT_MELEE", TASK_CARRY_BODY != TASK_COMBAT_MELEE);
    CHECK("TASK_CARRY_BODY != TASK_COMBAT_WAIT",  TASK_CARRY_BODY != TASK_COMBAT_WAIT);
    CHECK("TASK_CARRY_BODY above engine keys",    TASK_CARRY_BODY >= 0xFE00u);
    CHECK("taskIsCarry(TASK_CARRY_BODY)",         taskIsCarry(TASK_CARRY_BODY));
    CHECK("!taskIsCombat(TASK_CARRY_BODY)",       !taskIsCombat(TASK_CARRY_BODY));
    CHECK("!taskIsCarry(TASK_COMBAT_MELEE)",      !taskIsCarry(TASK_COMBAT_MELEE));
    // BODY_CARRIED is a distinct bit, EXCLUDED from bodyIsDown (the receiver
    // checks bodyIsCarried FIRST and skips the down path for a carried body).
    CHECK("BODY_CARRIED distinct bit",
          BODY_CARRIED != BODY_DOWN && BODY_CARRIED != BODY_RAGDOLL &&
          BODY_CARRIED != BODY_DEAD && BODY_CARRIED != BODY_CRAWL);
    CHECK("bodyIsDown excludes BODY_CARRIED",     !bodyIsDown(BODY_CARRIED));
    CHECK("bodyIsCarried(BODY_CARRIED)",          bodyIsCarried(BODY_CARRIED));
    CHECK("carried+down still reads down",        bodyIsDown(BODY_CARRIED | BODY_DOWN));
    CHECK("carried+down still reads carried",     bodyIsCarried(BODY_CARRIED | BODY_RAGDOLL));
    CHECK("!bodyIsCarried(BODY_DOWN)",            !bodyIsCarried(BODY_DOWN));
    // The new reliable events must be distinct from the existing set.
    CHECK("EVT_PICKUP_BODY distinct",
          EVT_PICKUP_BODY != EVT_NONE && EVT_PICKUP_BODY != EVT_KNOCKOUT &&
          EVT_PICKUP_BODY != EVT_DEATH && EVT_PICKUP_BODY != EVT_REVIVE &&
          EVT_PICKUP_BODY != EVT_AMPUTATE && EVT_PICKUP_BODY != EVT_CRUSH);
    CHECK("EVT_DROP_BODY distinct",
          EVT_DROP_BODY != EVT_PICKUP_BODY && EVT_DROP_BODY != EVT_NONE &&
          EVT_DROP_BODY != EVT_CRUSH);
    CHECK("DROP_ARG landing distinct",
          DROP_ARG_LANDING > DROP_ARG_RAGDOLL && DROP_ARG_RAGDOLL > DROP_ARG_GENTLE);

    // Furniture occupancy (protocol 19): the new bodyState bits are distinct
    // and EXCLUDED from bodyIsDown (the receiver checks bodyInFurniture FIRST,
    // like the carried carve-out).
    CHECK("BODY_IN_BED distinct bit",
          BODY_IN_BED != BODY_DOWN && BODY_IN_BED != BODY_RAGDOLL &&
          BODY_IN_BED != BODY_DEAD && BODY_IN_BED != BODY_CRAWL &&
          BODY_IN_BED != BODY_CARRIED);
    CHECK("BODY_IN_CAGE distinct bit",
          BODY_IN_CAGE != BODY_IN_BED && BODY_IN_CAGE != BODY_DOWN &&
          BODY_IN_CAGE != BODY_RAGDOLL && BODY_IN_CAGE != BODY_DEAD &&
          BODY_IN_CAGE != BODY_CRAWL && BODY_IN_CAGE != BODY_CARRIED);
    CHECK("bodyIsDown excludes occupancy",   !bodyIsDown(BODY_IN_BED | BODY_IN_CAGE));
    CHECK("bodyInFurniture(BODY_IN_BED)",    bodyInFurniture(BODY_IN_BED));
    CHECK("bodyInFurniture(BODY_IN_CAGE)",   bodyInFurniture(BODY_IN_CAGE));
    CHECK("!bodyInFurniture(down|carried)",  !bodyInFurniture(BODY_DOWN | BODY_CARRIED));
    CHECK("occupant+down still reads down",  bodyIsDown(BODY_IN_CAGE | BODY_DOWN));
    // Chained/pole prisoner (protocol 41): distinct bit, rides the furniture
    // carve-out (bodyInFurniture true) but still reads down when KO'd.
    CHECK("BODY_CHAINED distinct bit",
          BODY_CHAINED != BODY_IN_BED && BODY_CHAINED != BODY_IN_CAGE &&
          BODY_CHAINED != BODY_DOWN && BODY_CHAINED != BODY_RAGDOLL &&
          BODY_CHAINED != BODY_DEAD && BODY_CHAINED != BODY_CRAWL &&
          BODY_CHAINED != BODY_CARRIED && BODY_CHAINED != BODY_SNEAK);
    CHECK("bodyChained(BODY_CHAINED)",       bodyChained(BODY_CHAINED));
    CHECK("bodyInFurniture(BODY_CHAINED)",   bodyInFurniture(BODY_CHAINED));
    CHECK("!bodyChained(down|carried)",      !bodyChained(BODY_DOWN | BODY_CARRIED));
    CHECK("chained+down still reads down",   bodyIsDown(BODY_CHAINED | BODY_DOWN));
    // The new reliable events are distinct from the whole existing set.
    CHECK("EVT_ENTER_FURNITURE distinct",
          EVT_ENTER_FURNITURE != EVT_NONE && EVT_ENTER_FURNITURE != EVT_KNOCKOUT &&
          EVT_ENTER_FURNITURE != EVT_DEATH && EVT_ENTER_FURNITURE != EVT_REVIVE &&
          EVT_ENTER_FURNITURE != EVT_AMPUTATE && EVT_ENTER_FURNITURE != EVT_CRUSH &&
          EVT_ENTER_FURNITURE != EVT_PICKUP_BODY && EVT_ENTER_FURNITURE != EVT_DROP_BODY);
    CHECK("EVT_EXIT_FURNITURE distinct",
          EVT_EXIT_FURNITURE != EVT_ENTER_FURNITURE && EVT_EXIT_FURNITURE != EVT_NONE &&
          EVT_EXIT_FURNITURE != EVT_PICKUP_BODY && EVT_EXIT_FURNITURE != EVT_DROP_BODY);

    // Stealth sync (protocol 20).
    CHECK("BODY_SNEAK distinct bit",
          BODY_SNEAK != BODY_DOWN && BODY_SNEAK != BODY_RAGDOLL &&
          BODY_SNEAK != BODY_DEAD && BODY_SNEAK != BODY_CRAWL &&
          BODY_SNEAK != BODY_CARRIED && BODY_SNEAK != BODY_IN_BED &&
          BODY_SNEAK != BODY_IN_CAGE);
    CHECK("bodyIsDown excludes BODY_SNEAK", !bodyIsDown(BODY_SNEAK));
    CHECK("bodySneaking(BODY_SNEAK)",       bodySneaking(BODY_SNEAK));
    CHECK("!bodySneaking(BODY_CRAWL)",      !bodySneaking(BODY_CRAWL));
    CHECK("sneak+crawl still reads sneak",  bodySneaking((u16)(BODY_SNEAK | BODY_CRAWL)));

    // Prone posture (protocol 53). The prone value is a FIELD sharing the
    // bodyState word with the flag bits, so the two must not be able to corrupt
    // each other: the mask must miss every flag, a stamp must preserve the flags,
    // and a re-stamp must REPLACE the previous posture rather than OR into it.
    CHECK("prone mask clears every BODY_ flag",
          (BODY_PRONE_MASK & (BODY_DOWN | BODY_RAGDOLL | BODY_DEAD | BODY_CRAWL |
                              BODY_CARRIED | BODY_IN_BED | BODY_IN_CAGE |
                              BODY_SNEAK | BODY_CHAINED)) == 0);
    CHECK("prone field fits u16",           (BODY_PRONE_MASK >> BODY_PRONE_SHIFT) == 7);
    CHECK("prone round-trip NORMAL",        bodyProne(bodyWithProne(0, PRONE_NORMAL)) == PRONE_NORMAL);
    CHECK("prone round-trip CRIPPLED",      bodyProne(bodyWithProne(0, PRONE_CRIPPLED)) == PRONE_CRIPPLED);
    CHECK("prone round-trip KO (max)",      bodyProne(bodyWithProne(0, PRONE_KO)) == PRONE_KO);
    CHECK("prone values are distinct",
          PRONE_NORMAL != PRONE_STAYING_LOW && PRONE_STAYING_LOW != PRONE_CRIPPLED &&
          PRONE_CRIPPLED != PRONE_PLAYING_DEAD && PRONE_PLAYING_DEAD != PRONE_KO);
    {
        // A crippled crawler as the wire really carries it: BODY_CRAWL (which
        // cannot say WHICH posture) alongside the posture that can.
        u16 s = bodyWithProne((u16)BODY_CRAWL, PRONE_CRIPPLED);
        CHECK("prone stamp preserves flags",    (s & BODY_CRAWL) != 0);
        CHECK("prone stamp reads back",         bodyProne(s) == PRONE_CRIPPLED);
        CHECK("crippled crawler is not down",   !bodyIsDown(s));
        CHECK("crippled crawler is not sneaking", !bodySneaking(s));
        CHECK("bodyFlags strips the posture",   bodyFlags(s) == BODY_CRAWL);
        // Re-stamp: PS_CRIPPLED -> PS_NORMAL must leave 0, not 2|0.
        u16 up = bodyWithProne(s, PRONE_NORMAL);
        CHECK("prone re-stamp replaces",        bodyProne(up) == PRONE_NORMAL);
        CHECK("prone re-stamp keeps flags",     (up & BODY_CRAWL) != 0);
        // Out-of-range degrades to upright rather than corrupting the flags.
        u16 bad = bodyWithProne(s, (u8)7);
        CHECK("prone out-of-range = NORMAL",    bodyProne(bad) == PRONE_NORMAL);
        CHECK("prone out-of-range keeps flags", (bad & BODY_CRAWL) != 0);
    }
    // A posture must never make a body read as down/dead: that is what the
    // `bodyState != 0` call sites (victim pick, downed-enemy count) test.
    CHECK("bodyFlags(prone only) == 0",     bodyFlags(bodyWithProne(0, PRONE_CRIPPLED)) == 0);
    CHECK("prone KO alone is not down",     !bodyIsDown(bodyWithProne(0, PRONE_KO)));
    CHECK("down+prone still reads down",
          bodyIsDown(bodyWithProne((u16)BODY_DOWN, PRONE_KO)));

    // The crawl carve-out, on the EXACT words the engine was measured to stream
    // (run 20260805_152546, leg amputation): 2051 = DOWN|RAGDOLL|PS_KO for the
    // ~2 s collapse, then 1033 = DOWN|CRAWL|PS_CRIPPLED with unc=0 for the crawl.
    // Both are "down" to Character::isDown(), and treating the second as such is
    // what pinned the copy to the ground while its owner crawled away.
    {
        const u16 COLLAPSED = 2051; // DOWN|RAGDOLL, prone=PS_KO
        const u16 CRAWLING  = 1033; // DOWN|CRAWL,   prone=PS_CRIPPLED
        CHECK("measured collapsed word decodes",
              bodyIsDown(COLLAPSED) && bodyProne(COLLAPSED) == PRONE_KO &&
              (COLLAPSED & BODY_RAGDOLL) != 0);
        CHECK("measured crawling word decodes",
              bodyIsDown(CRAWLING) && bodyProne(CRAWLING) == PRONE_CRIPPLED &&
              (CRAWLING & BODY_CRAWL) != 0);
        CHECK("collapsed is not crawling",      !bodyIsCrawling(COLLAPSED));
        CHECK("crawling is crawling",           bodyIsCrawling(CRAWLING));
        CHECK("collapsed is down-not-crawling", bodyDownNotCrawling(COLLAPSED));
        CHECK("crawler is NOT down-not-crawling", !bodyDownNotCrawling(CRAWLING));
        // The four KO/REVIVE edges the publisher derives from that predicate.
        // Getting any of these backwards is how the copy stayed pinned.
        CHECK("upright -> crawl is no KO",
              !(bodyDownNotCrawling(CRAWLING) && !bodyDownNotCrawling(0)));
        CHECK("crawl -> upright is no REVIVE",
              !(!bodyDownNotCrawling(0) && bodyDownNotCrawling(CRAWLING)));
        CHECK("crawl -> collapse IS a KO",
              bodyDownNotCrawling(COLLAPSED) && !bodyDownNotCrawling(CRAWLING));
        CHECK("collapse -> crawl IS a REVIVE",
              !bodyDownNotCrawling(CRAWLING) && bodyDownNotCrawling(COLLAPSED));
        // A dead body is never a crawler, whatever the posture field says.
        CHECK("dead crawler is not crawling",
              !bodyIsCrawling((u16)(CRAWLING | BODY_DEAD)));
        CHECK("dead crawler stays down-not-crawling",
              bodyDownNotCrawling((u16)(CRAWLING | BODY_DEAD)));
        // A sneaker must not be mistaken for a crawler (PS_STAYING_LOW, upright).
        CHECK("low-crouch sneaker is not crawling",
              !bodyIsCrawling(bodyWithProne((u16)(BODY_SNEAK | BODY_CRAWL),
                                            PRONE_STAYING_LOW)));
    }

    // Protocol 53: the crippled CAUSE flag on the medical packet's flags byte.
    CHECK("MED_CRIPPLED distinct bit",
          MED_CRIPPLED != MED_UNCONSCIOUS && MED_CRIPPLED != MED_DEAD &&
          (MED_CRIPPLED & (MED_UNCONSCIOUS | MED_DEAD)) == 0);

    // Recruitment sync (protocol 23): the new reliable event is distinct from
    // the whole existing set (it rides the EventPacket shape unchanged).
    CHECK("EVT_RECRUIT distinct",
          EVT_RECRUIT != EVT_NONE && EVT_RECRUIT != EVT_KNOCKOUT &&
          EVT_RECRUIT != EVT_DEATH && EVT_RECRUIT != EVT_REVIVE &&
          EVT_RECRUIT != EVT_AMPUTATE && EVT_RECRUIT != EVT_CRUSH &&
          EVT_RECRUIT != EVT_PICKUP_BODY && EVT_RECRUIT != EVT_DROP_BODY &&
          EVT_RECRUIT != EVT_ENTER_FURNITURE && EVT_RECRUIT != EVT_EXIT_FURNITURE);

    // Squad management sync (protocol 35, v34): the move re-key event rides
    // the EventPacket shape unchanged; both ends must agree on its id, and
    // the HELLO version gates the mismatch.
    CHECK_EQ("EVT_SQUAD_MOVE id", (int)EVT_SQUAD_MOVE, 11);
    CHECK("EVT_SQUAD_MOVE distinct", EVT_SQUAD_MOVE != EVT_RECRUIT &&
          EVT_SQUAD_MOVE != EVT_NONE && EVT_SQUAD_MOVE != EVT_EXIT_FURNITURE);
    // Protocol 56 (v59): the roster table. One row carries EVERY name, so a
    // receiver can never be handed half a table, and the tag must not collide
    // with the fixture row that preceded it.
    CHECK_EQ("PKT_PLAYER_ROSTER id", (int)PKT_PLAYER_ROSTER, 49);
    CHECK("PKT_PLAYER_ROSTER distinct", PKT_PLAYER_ROSTER != PKT_FIXTURE &&
          PKT_PLAYER_ROSTER != PKT_DEED && PKT_PLAYER_ROSTER != PKT_HELLO);
    CHECK_EQ("RosterPacket holds every player",
             (int)(sizeof(((RosterPacket*)0)->name) / (HELLO_NAME_MAX + 1)),
             (int)MAX_PLAYERS);
    {
        // A short name leaves the rest of its row NUL, and an over-long one is
        // capped by the sender - the receiver still terminates before parsing.
        RosterPacket rp; memset(&rp, 0, sizeof(rp));
        rp.type = (u8)PKT_PLAYER_ROSTER;
        for (unsigned i = 0; i < HELLO_NAME_MAX; ++i) rp.name[2][i] = 'x';
        rp.name[2][HELLO_NAME_MAX] = '\0';
        std::string parsed;
        CHECK("roster parses a max-length name",
              parsePlayerNick(rp.name[2], parsed) &&
              parsed.size() == HELLO_NAME_MAX);
        CHECK("roster empty slot yields no nick",
              !parsePlayerNick(rp.name[1], parsed));
    }
    CHECK_EQ("SPAWN_BODY_KO", (int)SPAWN_BODY_KO, 2);
    CHECK("SPAWN_BODY values distinct",
          SPAWN_BODY_ALIVE != SPAWN_BODY_DEAD &&
          SPAWN_BODY_DEAD  != SPAWN_BODY_KO &&
          SPAWN_BODY_ALIVE != SPAWN_BODY_KO);

    // Protocol 52: the shared money pool. The two players spend from ONE wallet,
    // so the join reports CHANGES and the host the authoritative TOTAL - swap
    // those roles and concurrent purchases silently mint or burn cats. The
    // shapes are locked here because both halves must stay distinguishable:
    // MoneyPacket carries an ack of the join's delta sequence (which is why the
    // old tabRank field is gone), MoneyDeltaPacket a signed change.
    CHECK("PKT_MONEY_DELTA distinct", PKT_MONEY_DELTA != PKT_MONEY &&
          (int)PKT_MONEY_DELTA == 46);
    {
        MoneyPacket total; std::memset(&total, 0, sizeof(total));
        total.type = (u8)PKT_MONEY; total.ackSeq = 7u; total.money = 4000;
        MoneyDeltaPacket d; std::memset(&d, 0, sizeof(d));
        d.type = (u8)PKT_MONEY_DELTA; d.seq = 8u; d.delta = -250;
        CHECK("pool total carries ack", total.ackSeq == 7u && total.money == 4000);
        CHECK("pool delta is signed", d.delta < 0 && d.seq == 8u);
    }


    // Protocol 51: the craft GRADE. Kenshi's named grades (Prototype 5 ... Masterwork 95)
    // are points on a 1..100 craft level held in Gear, and `quality` is CONDITION on a
    // different scale entirely - so the grade needs its own field, must be able to express
    // the whole range, and must have a not-applicable value distinct from every real level
    // (level 0 would otherwise read as "mint this at the worst possible grade").
    {
        CHECK_EQ("GRADE_NA is out of the 0..100 craft-level range", (int)GRADE_NA, 255);
        CHECK("GRADE_NA cannot collide with a real craft level", (int)GRADE_NA > 100);
        InvItemEntry a; std::memset(&a, 0, sizeof(a));
        InvItemEntry b = a;
        a.level = 95; b.level = 20;                  // Masterwork vs Shoddy, all else equal
        CHECK("a re-graded item is a CONTENT change (fingerprint moves)",
              invEntryHash(a) != invEntryHash(b));
        // Items with no craft level must hash exactly as they did before the field existed,
        // or protocol 51 would republish every stack of food in the game once.
        InvItemEntry na = a; na.level = GRADE_NA;
        InvItemEntry zero = a; zero.level = 0;
        CHECK("GRADE_NA folds in as 0 (no spurious resend for non-gear)",
              invEntryHash(na) == invEntryHash(zero));
    }


    // Protocol 47 (world-item CLAIM: the W1 pickup mirror). The tag must be unique or a
    // claim would be decoded as some other packet and silently destroy the wrong thing.
    CHECK_EQ("PKT_WORLD_ITEM_CLAIM id", (int)PKT_WORLD_ITEM_CLAIM, 43);
    CHECK("PKT_WORLD_ITEM_CLAIM distinct",
          PKT_WORLD_ITEM_CLAIM != PKT_WORLD_ITEM &&
          PKT_WORLD_ITEM_CLAIM != PKT_WORLD_ITEM_REMOVE &&
          PKT_WORLD_ITEM_CLAIM != PKT_COMBAT_HIT &&
          PKT_WORLD_ITEM_CLAIM != PKT_WORLD_DROP &&
          PKT_WORLD_ITEM_CLAIM != PKT_WORLD_PICKUP);
    {
        // The netId array is framed immediately after `count`, exactly as in the cull
        // header, so `count` must stay LAST. A claim also carries authorId (the netIds
        // live in the AUTHOR's id space, not the claimer's) - it must sit BEFORE count.
        WorldItemClaimHeader h;
        std::memset(&h, 0, sizeof(h));
        const unsigned char* base = reinterpret_cast<const unsigned char*>(&h);
        std::size_t offCount  = (std::size_t)(reinterpret_cast<const unsigned char*>(&h.count) - base);
        std::size_t offAuthor = (std::size_t)(reinterpret_cast<const unsigned char*>(&h.authorId) - base);
        std::size_t offOwner  = (std::size_t)(reinterpret_cast<const unsigned char*>(&h.ownerId) - base);
        CHECK_EQ("WorldItemClaimHeader::count is the last field",
                 offCount, sizeof(WorldItemClaimHeader) - 1);
        CHECK("WorldItemClaimHeader::authorId precedes count", offAuthor < offCount);
        CHECK("WorldItemClaimHeader::ownerId precedes authorId", offOwner < offAuthor);
    }
    // A claim batch is capped by the u8 count; even a full one must fit a datagram.
    CHECK("full world-item claim fits datagram",
          sizeof(WorldItemClaimHeader) + 255 * sizeof(u32) <= 1400);
}

// ---- 2. readPacket / packetType round-trips -----------------------------------

// Fill a struct with a deterministic byte pattern (distinct per offset).
template <typename T>
static void fillPattern(T* p, unsigned char seed) {
    unsigned char* b = reinterpret_cast<unsigned char*>(p);
    for (unsigned i = 0; i < sizeof(T); ++i) b[i] = (unsigned char)(seed + i * 7);
}

static void testWireReaderBounds() {
    std::printf("== wire reader malformed input boundaries ==\n");
    unsigned char bytes[sizeof(HelloPacket)] = { (u8)PKT_HELLO };
    HelloPacket output; std::memset(&output, 0x5a, sizeof(output));
    CHECK("empty packet has no tag", packetType(bytes, 0) == 0);
    CHECK("null packet has no tag", packetType(0, sizeof(bytes)) == 0);
    CHECK("null input rejected", !readPacket<HelloPacket>(0, sizeof(bytes), &output));
    CHECK("null output rejected", !readPacket<HelloPacket>(bytes, sizeof(bytes), 0));
    CHECK("truncated fixed header rejected without output mutation",
          !readPacket<HelloPacket>(bytes, sizeof(bytes) - 1, &output) &&
          output.type == 0x5a && output.version == 0x5a5a && output.nameLen == 0x5a);
}

// ---- 3. Field-offset lock (HELLO version + batch framing) -----------------------

static void testFraming() {
    std::printf("== field offsets + batch framing ==\n");

    // HELLO: [u8 type][u16 version][u8 nameLen] - the version check that rejects
    // mismatched builds depends on this exact layout.
    unsigned char hello[4];
    hello[0] = (unsigned char)PKT_HELLO;
    hello[1] = (unsigned char)(PROTOCOL_VERSION & 0xFF);
    hello[2] = (unsigned char)((PROTOCOL_VERSION >> 8) & 0xFF);
    hello[3] = 0;
    HelloPacket h;
    CHECK("HELLO parses from raw bytes", readPacket(hello, 4, &h));
    CHECK_EQ("HELLO version field offset", h.version, PROTOCOL_VERSION);
    CHECK("HELLO version mismatch detectable", ((u16)(PROTOCOL_VERSION + 1)) != h.version);
    {
        char nm[16];
        CHECK_EQ("HELLO nameLen=0 copies nothing", copyHelloName(hello, 4, nm, 16), 0u);
        CHECK("HELLO empty name is NUL", nm[0] == '\0');
        unsigned char named[4 + 5];
        named[0] = (unsigned char)PKT_HELLO;
        named[1] = (unsigned char)(PROTOCOL_VERSION & 0xFF);
        named[2] = (unsigned char)((PROTOCOL_VERSION >> 8) & 0xFF);
        named[3] = 5;
        named[4] = 'A'; named[5] = 'l'; named[6] = 'i'; named[7] = 'c'; named[8] = 'e';
        CHECK_EQ("HELLO trailing name copied", copyHelloName(named, 9, nm, 16), 5u);
        CHECK("HELLO name bytes", std::string(nm) == "Alice");
        CHECK_EQ("HELLO truncated packet yields no name",
                 copyHelloName(named, 6, nm, 16), 0u);
        unsigned char wel[sizeof(WelcomePacket) + 1 + 4];
        memset(wel, 0, sizeof(wel));
        wel[0] = (unsigned char)PKT_WELCOME;
        wel[1] = (unsigned char)(PROTOCOL_VERSION & 0xFF);
        wel[2] = (unsigned char)((PROTOCOL_VERSION >> 8) & 0xFF);
        wel[sizeof(WelcomePacket)] = 4;
        wel[sizeof(WelcomePacket) + 1] = 'H';
        wel[sizeof(WelcomePacket) + 2] = 'o';
        wel[sizeof(WelcomePacket) + 3] = 's';
        wel[sizeof(WelcomePacket) + 4] = 't';
        CHECK_EQ("WELCOME trailing name copied",
                 copyWelcomeName(wel, (unsigned)sizeof(wel), nm, 16), 4u);
        CHECK("WELCOME name bytes", std::string(nm) == "Host");
        CHECK_EQ("WELCOME without tail has no name",
                 copyWelcomeName(wel, (unsigned)sizeof(WelcomePacket), nm, 16), 0u);
    }

    // Entity batch framing: [EntityBatchHeader][EntityState*count], the exact
    // bounds check NetLink applies ("len >= need") must hold for a full batch
    // and reject a batch whose count field overruns the actual payload.
    const unsigned N = 3;
    unsigned char buf[sizeof(EntityBatchHeader) + 3 * sizeof(EntityState)];
    EntityBatchHeader hdr;
    hdr.type = (u8)PKT_ENTITY_BATCH; hdr.ownerId = 42; hdr.sendMs = 123456u;
    hdr.epoch = 7u; hdr.count = (u8)N;
    std::memcpy(buf, &hdr, sizeof(hdr));
    EntityState src[N];
    for (unsigned i = 0; i < N; ++i) {
        fillPattern(&src[i], (unsigned char)(i * 13 + 1));
        std::memcpy(buf + sizeof(hdr) + i * sizeof(EntityState), &src[i], sizeof(EntityState));
    }
    unsigned len = (unsigned)sizeof(buf);
    EntityBatchHeader rh;
    std::memcpy(&rh, buf, sizeof(rh));
    unsigned need = (unsigned)sizeof(EntityBatchHeader) + (unsigned)rh.count * (unsigned)sizeof(EntityState);
    CHECK("entity batch: full payload accepted",
          len >= need && rh.count == N && rh.ownerId == 42 && rh.sendMs == 123456u
          && rh.epoch == 7u);
    bool all = true;
    for (unsigned i = 0; i < N; ++i) {
        EntityState e;
        std::memcpy(&e, buf + sizeof(rh) + i * sizeof(EntityState), sizeof(e));
        if (std::memcmp(&e, &src[i], sizeof(e)) != 0) all = false;
    }
    CHECK("entity batch: entries round-trip", all);
    // Lying count: header claims one more entity than the datagram carries.
    rh.count = (u8)(N + 1);
    need = (unsigned)sizeof(EntityBatchHeader) + (unsigned)rh.count * (unsigned)sizeof(EntityState);
    CHECK("entity batch: overrun count rejected by len>=need", !(len >= need));

    // NPC census framing (protocol 36): [NpcCensusHeader][u32 hand[5] * count],
    // the exact "len >= need" bound NetLink applies plus the NPC_CENSUS_MAX cap.
    {
        const unsigned CN = 4;
        unsigned char cbuf[sizeof(NpcCensusHeader) + CN * 5 * sizeof(u32)];
        NpcCensusHeader ch;
        ch.type = (u8)PKT_NPC_CENSUS; ch.ownerId = 1; ch.count = (u16)CN;
        std::memcpy(cbuf, &ch, sizeof(ch));
        u32 hands[CN * 5];
        for (unsigned i = 0; i < CN * 5; ++i) hands[i] = 1000u + i;
        std::memcpy(cbuf + sizeof(ch), hands, sizeof(hands));
        NpcCensusHeader cr;
        std::memcpy(&cr, cbuf, sizeof(cr));
        unsigned clen  = (unsigned)sizeof(cbuf);
        unsigned cneed = (unsigned)sizeof(NpcCensusHeader) + (unsigned)cr.count * 5 * (unsigned)sizeof(u32);
        CHECK("npc census: full payload accepted",
              clen >= cneed && cr.count == CN && cr.count <= NPC_CENSUS_MAX);
        u32 back[CN * 5];
        std::memcpy(back, cbuf + sizeof(cr), sizeof(back));
        CHECK("npc census: hands round-trip", std::memcmp(back, hands, sizeof(hands)) == 0);
        cr.count = (u16)(CN + 1);
        cneed = (unsigned)sizeof(NpcCensusHeader) + (unsigned)cr.count * 5 * (unsigned)sizeof(u32);
        CHECK("npc census: overrun count rejected by len>=need", !(clen >= cneed));
        CHECK("npc census: cap sane", NPC_CENSUS_MAX >= 256 && NPC_CENSUS_MAX <= 2048);
    }

    // Save-file chunk framing (protocol 31): [SaveFileHeader][path][payload],
    // the exact "len >= need" bound NetLink applies, plus the pathLen/dataLen
    // sanity caps that reject a malformed chunk.
    {
        const char* relPath = "platoon\\Drifters_0.platoon";
        const unsigned pl = (unsigned)std::strlen(relPath);
        const unsigned dl = 100;
        unsigned char sbuf[sizeof(SaveFileHeader) + 64 + 100];
        SaveFileHeader fh;
        fh.type = (u8)PKT_SAVE_FILE; fh.ownerId = 0; fh.xferId = 7;
        fh.fileIdx = 3; fh.pathLen = (u16)pl; fh.offset = 4096; fh.dataLen = (u16)dl;
        std::memcpy(sbuf, &fh, sizeof(fh));
        std::memcpy(sbuf + sizeof(fh), relPath, pl);
        for (unsigned i = 0; i < dl; ++i) sbuf[sizeof(fh) + pl + i] = (unsigned char)i;
        unsigned slen = (unsigned)(sizeof(fh) + pl + dl);

        SaveFileHeader rfh;
        std::memcpy(&rfh, sbuf, sizeof(rfh));
        unsigned sneed = (unsigned)sizeof(SaveFileHeader) + rfh.pathLen + rfh.dataLen;
        CHECK("save chunk: full payload accepted",
              slen >= sneed && rfh.pathLen > 0 && rfh.pathLen <= SAVE_PATH_MAX &&
              rfh.dataLen <= SAVE_CHUNK_MAX);
        CHECK("save chunk: path bytes at header end",
              std::memcmp(sbuf + sizeof(SaveFileHeader), relPath, pl) == 0);
        CHECK("save chunk: payload follows path",
              sbuf[sizeof(SaveFileHeader) + pl + 42] == 42);
        // Lying dataLen: claims more payload than the packet carries.
        rfh.dataLen = (u16)(dl + 1);
        sneed = (unsigned)sizeof(SaveFileHeader) + rfh.pathLen + rfh.dataLen;
        CHECK("save chunk: overrun dataLen rejected by len>=need", !(slen >= sneed));
        // Oversized dataLen: above the chunk cap even if the bytes were there.
        rfh.dataLen = (u16)(SAVE_CHUNK_MAX + 1);
        CHECK("save chunk: dataLen above SAVE_CHUNK_MAX rejected",
              !(rfh.dataLen <= SAVE_CHUNK_MAX));
        // Zero pathLen: a chunk with no relative path is malformed.
        rfh.pathLen = 0;
        CHECK("save chunk: zero pathLen rejected", !(rfh.pathLen > 0));
    }

    // Save-done framing: [SaveDoneHeader][u32 crc * fileCount].
    {
        const unsigned FC = 5;
        unsigned char dbuf[sizeof(SaveDoneHeader) + FC * sizeof(u32)];
        SaveDoneHeader dh;
        dh.type = (u8)PKT_SAVE_DONE; dh.ownerId = 0; dh.xferId = 7; dh.fileCount = FC;
        std::memcpy(dbuf, &dh, sizeof(dh));
        u32 crcs[FC] = { 1, 2, 3, 4, 5 };
        std::memcpy(dbuf + sizeof(dh), crcs, sizeof(crcs));
        unsigned dlen = (unsigned)sizeof(dbuf);
        SaveDoneHeader rdh;
        std::memcpy(&rdh, dbuf, sizeof(rdh));
        unsigned dneed = (unsigned)sizeof(SaveDoneHeader) + rdh.fileCount * (unsigned)sizeof(u32);
        CHECK("save done: full CRC table accepted", dlen >= dneed && rdh.fileCount == FC);
        rdh.fileCount = (u16)(FC + 1);
        dneed = (unsigned)sizeof(SaveDoneHeader) + rdh.fileCount * (unsigned)sizeof(u32);
        CHECK("save done: overrun fileCount rejected by len>=need", !(dlen >= dneed));
    }
}

// ---- 3b. Save-transfer CRC (protocol 31): incremental FNV-1a-32 ------------------
// The receiver folds each arriving chunk into the file's running CRC; the
// sender does the same while reading. Chunk-split invariance IS the
// reassembly correctness proof: however the file is cut into chunks, the
// final CRC equals the whole-file hash the sender put in the DONE table.

static void testSaveCrc() {
    std::printf("== save-transfer CRC (fnv1a incremental) ==\n");
    unsigned char data[10000];
    for (unsigned i = 0; i < sizeof(data); ++i)
        data[i] = (unsigned char)(i * 31 + (i >> 8));

    // One-shot reference.
    unsigned ref = fnv1aUpdate(fnv1aInit(), data, sizeof(data));
    CHECK("crc deterministic", fnv1aUpdate(fnv1aInit(), data, sizeof(data)) == ref);

    // 4 KB chunking (the wire chunk size) folds to the same value.
    unsigned h = fnv1aInit();
    for (unsigned off = 0; off < sizeof(data); off += SAVE_CHUNK_MAX) {
        unsigned n = sizeof(data) - off;
        if (n > SAVE_CHUNK_MAX) n = SAVE_CHUNK_MAX;
        h = fnv1aUpdate(h, data + off, n);
    }
    CHECK("crc chunk-split invariant (4 KB chunks)", h == ref);

    // Pathological 1-byte chunks fold to the same value too.
    h = fnv1aInit();
    for (unsigned i = 0; i < sizeof(data); ++i) h = fnv1aUpdate(h, data + i, 1);
    CHECK("crc chunk-split invariant (1 B chunks)", h == ref);

    // A single flipped byte perturbs the CRC (corruption is caught).
    data[5000] ^= 1;
    CHECK("crc detects a flipped byte", fnv1aUpdate(fnv1aInit(), data, sizeof(data)) != ref);
    data[5000] ^= 1;

    // Empty file: CRC = the FNV offset basis, same on both ends.
    CHECK("crc of empty file = fnv basis", fnv1aInit() == 2166136261u);
}

// ---- 3b. Folder fingerprint (protocol 32 coordinated load) --------------------
// The join compares the host's LOAD_GO fingerprint against its own on-disk
// copy - equality must mean "byte-identical folder" regardless of directory
// enumeration order or path case, and any divergence must perturb it.

static void testFolderFingerprint() {
    std::printf("== folder fingerprint (coordinated load) ==\n");
    const char* paths[4] = { "quick.save", "platoon\\a.platoon",
                             "platoon\\b.platoon", "zone\\zone.1.2.zone" };
    unsigned int crcs[4] = { 0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u };
    unsigned ref = folderFingerprintOf(paths, crcs, 4);

    CHECK("fp deterministic", folderFingerprintOf(paths, crcs, 4) == ref);
    CHECK("fp nonzero (0 reserved for missing)", ref != 0);

    // Enumeration-order invariance: FindFirstFile order differs by filesystem;
    // the same (path, crc) SET must fingerprint identically.
    const char* paths2[4] = { paths[2], paths[0], paths[3], paths[1] };
    unsigned int crcs2[4] = { crcs[2], crcs[0], crcs[3], crcs[1] };
    CHECK("fp enumeration-order invariant",
          folderFingerprintOf(paths2, crcs2, 4) == ref);

    // Windows path case-insensitivity: the same folder listed with different
    // case must agree cross-machine.
    const char* paths3[4] = { "QUICK.SAVE", "Platoon\\A.platoon",
                              "platoon\\b.PLATOON", "zone\\ZONE.1.2.zone" };
    CHECK("fp path-case invariant", folderFingerprintOf(paths3, crcs, 4) == ref);

    // Sensitivity: one changed file content, a renamed path, a missing file
    // and an added file must all perturb the value.
    unsigned int crcs4[4] = { crcs[0], crcs[1] ^ 1u, crcs[2], crcs[3] };
    CHECK("fp detects changed file content",
          folderFingerprintOf(paths, crcs4, 4) != ref);
    const char* paths5[4] = { "quick.save", "platoon\\a.platoon",
                              "platoon\\c.platoon", "zone\\zone.1.2.zone" };
    CHECK("fp detects renamed path", folderFingerprintOf(paths5, crcs, 4) != ref);
    CHECK("fp detects missing file", folderFingerprintOf(paths, crcs, 3) != ref);
    const char* paths6[5] = { paths[0], paths[1], paths[2], paths[3], "extra.bin" };
    unsigned int crcs6[5] = { crcs[0], crcs[1], crcs[2], crcs[3], 0x55555555u };
    CHECK("fp detects added file", folderFingerprintOf(paths6, crcs6, 5) != ref);

    // Empty folder = 0 (the "missing/unreadable" sentinel).
    CHECK("fp of empty set = 0", folderFingerprintOf(paths, crcs, 0) == 0);
}

// ---- 3c. Save-transfer receiver round-trip (protocol 31) ----------------------
// The tests above lock the wire framing + CRC math in isolation. This one drives
// the REAL receiver in SaveXfer.cpp (onSaveBegin/onSaveFile/onSaveDone ->
// stage/verify/commit) end-to-end: it builds the BEGIN/FILE/DONE stream a host
// would send from an in-memory file set, feeds it to the receiver against a temp
// save-root, and asserts the committed folder is byte-identical - the very step
// players report failing ("the initial save didn't transfer"). A second transfer
// with a corrupted chunk must FAIL the commit and leave the prior save untouched.

struct XferSrcFile { const char* rel; const unsigned char* data; unsigned len; };

static std::wstring xferWide(const std::string& path) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(),
                                (int)path.size(), 0, 0);
    if (n <= 0) return std::wstring();
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(),
                        (int)path.size(), &out[0], n);
    return out;
}

static bool xferReadWhole(const std::string& path, std::vector<unsigned char>* out) {
    out->clear();
    HANDLE h = CreateFileW(xferWide(path).c_str(), GENERIC_READ, FILE_SHARE_READ, 0,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    unsigned char buf[4096];
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof(buf), &got, 0) && got > 0)
        out->insert(out->end(), buf, buf + got);
    CloseHandle(h);
    return true;
}

static void xferNukeDir(const std::string& dir) {
    WIN32_FIND_DATAW fd;
    std::wstring wide = xferWide(dir);
    HANDLE h = FindFirstFileW((wide + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == '.' && (fd.cFileName[1] == '\0' ||
                (fd.cFileName[1] == '.' && fd.cFileName[2] == '\0'))) continue;
            int n = WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, 0, 0, 0, 0);
            std::string name((size_t)n, '\0');
            WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, &name[0], n, 0, 0);
            name.resize((size_t)n - 1);
            std::string child = dir + "\\" + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) xferNukeDir(child);
            else { SetFileAttributesW(xferWide(child).c_str(), FILE_ATTRIBUTE_NORMAL);
                   DeleteFileW(xferWide(child).c_str()); }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(wide.c_str());
}

// Feed one transfer (xferId) for 'name' built from srcs[nsrc]. corruptFileIdx>=0
// flips one received payload byte of that file so the receiver's CRC won't match
// the DONE table (a wire-corruption simulation). Returns onSaveDone (1/0).
static int xferRun(const char* name, const XferSrcFile* srcs, unsigned nsrc,
                   u32 xferId, int corruptFileIdx) {
    SaveBeginPacket bp;
    std::memset(&bp, 0, sizeof(bp));
    bp.type = (u8)PKT_SAVE_BEGIN; bp.ownerId = 1; bp.xferId = xferId;
    std::strncpy(bp.name, name, sizeof(bp.name) - 1);
    bp.fileCount = (u16)nsrc;
    unsigned __int64 total = 0;
    for (unsigned i = 0; i < nsrc; ++i) total += srcs[i].len;
    bp.totalBytes = total;
    savexfer::onSaveBegin(bp);

    std::vector<u32> crcs(nsrc, 0);
    for (unsigned i = 0; i < nsrc; ++i) {
        const XferSrcFile& f = srcs[i];
        crcs[i] = fnv1aUpdate(fnv1aInit(), f.data, f.len); // whole-file CRC (DONE table)
        unsigned off = 0;
        do {
            unsigned n = f.len - off;
            if (n > SAVE_CHUNK_MAX) n = SAVE_CHUNK_MAX;
            std::vector<unsigned char> chunk;
            if (n > 0) chunk.assign(f.data + off, f.data + off + n);
            if ((int)i == corruptFileIdx && off == 0 && n > 0) chunk[0] ^= 0xFF;
            SaveFileHeader fh;
            fh.type = (u8)PKT_SAVE_FILE; fh.ownerId = 1; fh.xferId = xferId;
            fh.fileIdx = (u16)i; fh.pathLen = (u16)std::strlen(f.rel);
            fh.offset = off; fh.dataLen = (u16)n;
            savexfer::onSaveFile(fh, f.rel,
                                 n ? &chunk[0] : (const unsigned char*)"");
            off += n;
        } while (off < f.len);
    }

    SaveDoneHeader dh;
    dh.type = (u8)PKT_SAVE_DONE; dh.ownerId = 1; dh.xferId = xferId;
    dh.fileCount = (u16)nsrc;
    u16 of = 0; unsigned __int64 ob = 0;
    return savexfer::onSaveDone(dh, crcs.empty() ? (const u32*)0 : &crcs[0], &of, &ob);
}

static void testSaveXferRoundTrip() {
    std::printf("== save-transfer receiver round-trip (stage/verify/commit) ==\n");
    savexfer::SentSave receipt;
    receipt.sent(1, "sync");
    receipt.acknowledge(1, 1);
    CHECK("bootstrap ACK cannot release a new load", receipt.resultSince(1, "coopresume") == -1);
    CHECK("another save cannot release a load", receipt.resultSince(0, "coopresume") == -1);
    receipt.sent(2, "coopresume");
    receipt.acknowledge(1, 1);
    CHECK("late old ACK ignored after DONE", receipt.resultSince(1, "coopresume") == -1);
    receipt.acknowledge(2, 1);
    CHECK("matching ACK releases current save", receipt.resultSince(1, "coopresume") == 1);
    CHECK("reused slot requires another transfer", receipt.resultSince(2, "coopresume") == -1);
    receipt.sent(3, "coopresume");
    receipt.acknowledge(3, 0);
    CHECK("failed commit cannot release load", receipt.resultSince(2, "coopresume") == 0);

    // Temp save-root so the receiver never touches the real save folder.
    wchar_t tmpWide[MAX_PATH]; tmpWide[0] = L'\0';
    GetTempPathW(MAX_PATH, tmpWide);
    char tmp[MAX_PATH * 3]; tmp[0] = '\0';
    WideCharToMultiByte(CP_UTF8, 0, tmpWide, -1, tmp, sizeof(tmp), 0, 0);
    char root[MAX_PATH * 3 + 32];
    _snprintf(root, sizeof(root) - 1, "%skc_xfer_test_%lu", tmp,
              (unsigned long)GetCurrentProcessId());
    root[sizeof(root) - 1] = '\0';
    std::string outerRoot = root;
    xferNukeDir(outerRoot);
    CreateDirectoryW(xferWide(outerRoot).c_str(), 0);
    // Reproduce the host's UTF-8 C:\Users\Миша path without touching real saves.
    std::string rootStr = outerRoot + "\\\xD0\x9C\xD0\xB8\xD1\x88\xD0\xB0";
    CreateDirectoryW(xferWide(rootStr).c_str(), 0);
    savexfer::setSaveRootForTest(rootStr);

    // A representative save: a multi-chunk core, two subdir files, and an empty
    // file (exercises subdir creation + the dataLen=0 chunk path).
    std::vector<unsigned char> quick(5000), plat(1234), zone(1);
    for (unsigned i = 0; i < quick.size(); ++i) quick[i] = (unsigned char)(i * 7 + 3);
    for (unsigned i = 0; i < plat.size();  ++i) plat[i]  = (unsigned char)(i * 13 + 1);
    zone[0] = 0xAB;
    XferSrcFile srcs[4];
    srcs[0].rel = "quick.save";                  srcs[0].data = &quick[0]; srcs[0].len = (unsigned)quick.size();
    srcs[1].rel = "platoon\\\xD0\x9E\xD1\x82\xD1\x80\xD1\x8F\xD0\xB4.platoon"; srcs[1].data = &plat[0]; srcs[1].len = (unsigned)plat.size();
    srcs[2].rel = "zone\\zone.1.2.zone";         srcs[2].data = &zone[0];  srcs[2].len = (unsigned)zone.size();
    srcs[3].rel = "meta\\empty.dat";             srcs[3].data = (const unsigned char*)""; srcs[3].len = 0;

    // 1) Clean transfer -> commit, byte-identical folder.
    int r1 = xferRun("coopresume", srcs, 4, /*xferId*/1, /*corrupt*/-1);
    CHECK("xfer clean commit returns ok", r1 == 1);
    CHECK("xfer lastCommitResult ok", savexfer::lastCommitResult() == 1);

    std::string commit = savexfer::saveFolderFor("coopresume");
    bool allMatch = true;
    for (unsigned i = 0; i < 4; ++i) {
        std::vector<unsigned char> got;
        bool ok = xferReadWhole(commit + "\\" + srcs[i].rel, &got);
        bool same = ok && got.size() == srcs[i].len &&
                    (srcs[i].len == 0 ||
                     std::memcmp(&got[0], srcs[i].data, srcs[i].len) == 0);
        if (!same) allMatch = false;
    }
    CHECK("xfer committed folder is byte-identical (incl. subdirs + empty file)",
          allMatch);
    unsigned int inventoryFiles = 0;
    unsigned __int64 inventoryBytes = 0;
    CHECK("xfer Unicode save inventory finds every file",
          savexfer::folderInventory(commit, &inventoryFiles, &inventoryBytes, 0) &&
          inventoryFiles == 4 && inventoryBytes == quick.size() + plat.size() + zone.size());
    const char* fpPaths[4] = { srcs[0].rel, srcs[1].rel, srcs[2].rel, srcs[3].rel };
    u32 fpCrcs[4];
    for (unsigned i = 0; i < 4; ++i)
        fpCrcs[i] = fnv1aUpdate(fnv1aInit(), srcs[i].data, srcs[i].len);
    CHECK("xfer Unicode file enumeration and read agree with wire fingerprint",
          savexfer::folderFingerprint("coopresume") == folderFingerprintOf(fpPaths, fpCrcs, 4));

    std::string staging = savexfer::saveFolderFor(std::string("coopresume") + "__incoming");
    CHECK("xfer staging removed after commit",
          GetFileAttributesW(xferWide(staging).c_str()) == INVALID_FILE_ATTRIBUTES);

    // 2) Corrupted chunk -> commit FAILS, prior save untouched, staging discarded.
    int r2 = xferRun("coopresume", srcs, 4, /*xferId*/2, /*corrupt file*/0);
    CHECK("xfer corrupt chunk fails commit", r2 == 0);
    CHECK("xfer corrupt lastCommitResult fail", savexfer::lastCommitResult() == 0);
    {
        std::vector<unsigned char> got;
        bool ok = xferReadWhole(commit + "\\quick.save", &got);
        bool intact = ok && got.size() == quick.size() &&
                      std::memcmp(&got[0], &quick[0], quick.size()) == 0;
        CHECK("xfer failed commit leaves the previous save intact", intact);
    }
    CHECK("xfer failed commit discards staging",
          GetFileAttributesW(xferWide(staging).c_str()) == INVALID_FILE_ATTRIBUTES);
    quick[0] ^= 0x31;
    int replaced = xferRun("coopresume", srcs, 4, /*xferId*/4, /*corrupt*/-1);
    std::vector<unsigned char> updated;
    CHECK("xfer Unicode replacement commits new content over previous save",
          replaced == 1 && xferReadWhole(commit + "\\quick.save", &updated) &&
          updated == quick);
    CHECK("xfer Unicode replacement removes backup folder",
          GetFileAttributesW(xferWide(commit + "__old").c_str()) == INVALID_FILE_ATTRIBUTES);

    // 3) FILE and DONE arriving together after an earlier receive pass must
    // commit both files; no DONE may be applied ahead of a preceding FILE.
    Inbound inbound;
    SaveBeginPacket begin;
    std::memset(&begin, 0, sizeof(begin));
    begin.type = (u8)PKT_SAVE_BEGIN;
    begin.xferId = 3;
    std::strcpy(begin.name, "late");
    begin.fileCount = 2;
    begin.totalBytes = quick.size() + zone.size();
    inbound.pushSaveBegin(1, begin);
    SaveFileHeader file;
    std::memset(&file, 0, sizeof(file));
    file.type = (u8)PKT_SAVE_FILE;
    file.xferId = 3;
    file.pathLen = (u16)std::strlen(srcs[0].rel);
    file.dataLen = SAVE_CHUNK_MAX;
    inbound.pushSaveFile(1, file, srcs[0].rel, &quick[0]);

    std::deque<InboundSaveBegin> begins;
    std::deque<InboundSaveFile> files;
    std::deque<InboundSaveDone> dones;
    inbound.drainSaveTransfer(begins, files, dones);
    savexfer::onSaveBegin(begins.front().pkt);
    CHECK("next BEGIN cannot rename the previous completed save",
          savexfer::lastCommitName() == "coopresume");
    savexfer::onSaveFile(files.front().hdr, files.front().path.c_str(),
                         &files.front().data[0]);
    begins.clear();
    files.clear();

    file.offset = SAVE_CHUNK_MAX;
    file.dataLen = (u16)(quick.size() - SAVE_CHUNK_MAX);
    inbound.pushSaveFile(1, file, srcs[0].rel, &quick[SAVE_CHUNK_MAX]);
    file.fileIdx = 1;
    file.pathLen = (u16)std::strlen(srcs[2].rel);
    file.offset = 0;
    file.dataLen = (u16)zone.size();
    inbound.pushSaveFile(1, file, srcs[2].rel, &zone[0]);
    u32 expected[2] = {
        fnv1aUpdate(fnv1aInit(), &quick[0], (unsigned)quick.size()),
        fnv1aUpdate(fnv1aInit(), &zone[0], (unsigned)zone.size())
    };
    SaveDoneHeader done;
    std::memset(&done, 0, sizeof(done));
    done.type = (u8)PKT_SAVE_DONE;
    done.xferId = 3;
    done.fileCount = 2;
    inbound.pushSaveDone(1, done, expected);
    inbound.drainSaveTransfer(begins, files, dones);
    for (std::deque<InboundSaveFile>::iterator it = files.begin();
         it != files.end(); ++it)
        savexfer::onSaveFile(it->hdr, it->path.c_str(), &it->data[0]);
    u16 committedFiles = 0;
    unsigned __int64 committedBytes = 0;
    int lateResult = savexfer::onSaveDone(dones.front().hdr, &dones.front().crcs[0],
                                          &committedFiles, &committedBytes);
    std::vector<unsigned char> committedQuick, committedZone;
    bool quickOk = xferReadWhole(savexfer::saveFolderFor("late") + "\\quick.save",
                                  &committedQuick);
    bool zoneOk = xferReadWhole(savexfer::saveFolderFor("late") + "\\" + srcs[2].rel,
                                 &committedZone);
    CHECK("xfer late FILEs before DONE commit full files",
          lateResult == 1 && committedFiles == 2 &&
          committedBytes == quick.size() + zone.size() &&
          quickOk && committedQuick == quick && zoneOk && committedZone == zone);

    // A quiet folder must not consume completion while its native writer is
    // still pending. Exercise the actual file watch, not a mocked return.
    savexfer::armWatch("native-pending");
    const unsigned char watchByte=17;
    XferSrcFile watchFiles[2];
    watchFiles[0].rel="quick.save";watchFiles[0].data=&watchByte;watchFiles[0].len=1;
    watchFiles[1].rel="portraits_texture.png";watchFiles[1].data=&watchByte;watchFiles[1].len=1;
    CHECK("watch fixture commits in isolated root",xferRun("native-pending",watchFiles,2,1000,-1)==1);
    unsigned int watchCount=0;unsigned __int64 watchBytes=0;unsigned long watchWait=0;
    const unsigned long heldSince=GetTickCount();bool held=true;
    while (GetTickCount()-heldSince<2100) {
        if (savexfer::tickWatch(&watchCount,&watchBytes,&watchWait,savexfer::WATCH_WAIT_NATIVE)!=0) held=false;
        Sleep(25);
    }
    CHECK("quiet populated save stays armed until native completion",
          held && watchCount==2 && watchBytes==2 && savexfer::watching());
    int watchResult=0;const unsigned long releaseSince=GetTickCount();
    while (!watchResult && GetTickCount()-releaseSince<5000) {
        watchResult=savexfer::tickWatch(&watchCount,&watchBytes,&watchWait,savexfer::WATCH_NATIVE_COMPLETE);
        if (!watchResult) Sleep(25);
    }
    CHECK("native completion releases the same settled watch exactly once",
          watchResult==1 && !savexfer::watching() &&
          savexfer::tickWatch(&watchCount,&watchBytes,&watchWait,savexfer::WATCH_NATIVE_COMPLETE)==-1);

    // Native CopyFile can preserve both bytes and last-write times. The same
    // existing folder must remain pending without proof, but a completion of
    // this exact native request must not require a fabricated file change.
    savexfer::armWatch("native-pending");
    const unsigned long unchangedSince=GetTickCount();bool unchangedHeld=true;
    while (GetTickCount()-unchangedSince<2100) {
        if (savexfer::tickWatch(&watchCount,&watchBytes,&watchWait,savexfer::WATCH_FILES_CHANGED)!=0)
            unchangedHeld=false;
        Sleep(25);
    }
    CHECK("unchanged existing save cannot complete from filesystem quiet",
          unchangedHeld && savexfer::watching() && watchCount==2 && watchBytes==2);
    watchResult=0;const unsigned long unchangedRelease=GetTickCount();
    while (!watchResult && GetTickCount()-unchangedRelease<5000) {
        watchResult=savexfer::tickWatch(&watchCount,&watchBytes,&watchWait,savexfer::WATCH_NATIVE_COMPLETE);
        if (!watchResult) Sleep(25);
    }
    CHECK("verified native save can complete a byte-identical existing folder once",
          watchResult==1 && !savexfer::watching() &&
          savexfer::tickWatch(&watchCount,&watchBytes,&watchWait,savexfer::WATCH_NATIVE_COMPLETE)==-1);

    savexfer::setSaveRootForTest(std::string()); // unpin
    xferNukeDir(outerRoot);
}

// ---- 4. Content hash (the inventory convergence key) -----------------------------

static InvItemEntry makeEntry() {
    InvItemEntry e;
    std::memset(&e, 0, sizeof(e));
    std::strcpy(e.stringID, "wooden_sandals");
    e.itemType = 7; e.quantity = 2; e.quality = 150;
    e.equipped = 0; e.slot = 0; e.section = 0;
    std::strcpy(e.manufacturer, "");
    std::strcpy(e.material, "");
    return e;
}

static void testContentHash() {
    std::printf("== content hash (ContentHash.h) ==\n");
    InvItemEntry a = makeEntry();
    InvItemEntry b = makeEntry();
    CHECK("hash deterministic (equal entries equal)", invEntryHash(a) == invEntryHash(b));

    // Every field that defines content identity must perturb the hash.
    unsigned base = invEntryHash(a);
    b = makeEntry(); std::strcpy(b.stringID, "wooden_sandalz");
    CHECK("stringID perturbs hash",     invEntryHash(b) != base);
    b = makeEntry(); b.itemType = 8;
    CHECK("itemType perturbs hash",     invEntryHash(b) != base);
    b = makeEntry(); b.quantity = 3;
    CHECK("quantity perturbs hash",     invEntryHash(b) != base);
    b = makeEntry(); b.quality = 151;
    CHECK("quality perturbs hash",      invEntryHash(b) != base);
    b = makeEntry(); b.equipped = 1;
    CHECK("equipped perturbs hash",     invEntryHash(b) != base);
    b = makeEntry(); b.slot = 5;
    CHECK("slot perturbs hash",         invEntryHash(b) != base);
    b = makeEntry(); b.locked = 1;
    CHECK("locked perturbs hash",       invEntryHash(b) != base);
    b = makeEntry(); b.section = 1234;
    CHECK("section perturbs hash",      invEntryHash(b) != base);
    // WHERE it sits is content: the same stack loose on the character vs inside a worn bag is
    // otherwise field-for-field identical, so without this the move never publishes.
    b = makeEntry(); b.parentIdx = 1;
    CHECK("parentIdx perturbs hash",    invEntryHash(b) != base);
    b = makeEntry(); std::strcpy(b.manufacturer, "cross");
    CHECK("manufacturer perturbs hash", invEntryHash(b) != base);
    b = makeEntry(); std::strcpy(b.material, "iron");
    CHECK("material perturbs hash",     invEntryHash(b) != base);

    // Order independence: the container fingerprint is the SUM of entry hashes,
    // so any permutation of the same multiset must produce the same sum.
    InvItemEntry e1 = makeEntry();
    InvItemEntry e2 = makeEntry(); std::strcpy(e2.stringID, "iron_katana"); e2.equipped = 1;
    InvItemEntry e3 = makeEntry(); e3.quantity = 9;
    unsigned s123 = invEntryHash(e1) + invEntryHash(e2) + invEntryHash(e3);
    unsigned s312 = invEntryHash(e3) + invEntryHash(e1) + invEntryHash(e2);
    CHECK("container sum order-independent", s123 == s312);

    // Section-name hash: '' reserved as 0 (loose); non-empty never 0; stable.
    CHECK("sectionNameHash('') == 0",      sectionNameHash("") == 0);
    CHECK("sectionNameHash(null) == 0",    sectionNameHash(0) == 0);
    CHECK("sectionNameHash nonzero",       sectionNameHash("hip") != 0);
    CHECK("sectionNameHash deterministic", sectionNameHash("hip") == sectionNameHash("hip"));
    CHECK("sectionNameHash distinguishes weapon slots", sectionNameHash("hip") != sectionNameHash("back"));

    // Canonical vector: print (not assert) so the baseline doc can record it and
    // a future intentional change is visible in the diff.
    std::printf("  note canonical invEntryHash(wooden_sandals x2 q150) = %u\n", base);
}

// ---- 5. Interpolation buffer invariants -------------------------------------------

static EntityState entAt(float x) {
    EntityState e;
    std::memset(&e, 0, sizeof(e));
    e.hIndex = 1; e.hSerial = 2; e.task = TASK_NONE;
    e.x = x; e.y = 0.0f; e.z = 0.0f; e.heading = 0.0f;
    return e;
}

static SourceCapture testCapture(u64 sequence, u32 captureMs) {
    return SourceCapture(1, 1, 1, sequence, 1, captureMs);
}

static void testInterp() {
    std::printf("== interpolation buffer (Interp.cpp) ==\n");
    InterpConfig cfg; // min 50 / max 200 delay, extrap 250, snap 50u, stale 2000

    // Bracketed interpolation: 20 Hz feed moving +1u per 50ms tick.
    {
        EntityInterp it;
        for (int i = 0; i <= 10; ++i)
            it.push(entAt((float)i), testCapture(i + 1, 1000 + i * 50), 1000 + i * 50);
        // nowMs=1550 -> renderTime = 1550 - delay(>=50,<=200) = [1350,1500]
        // -> x must interpolate inside [7,10] and never exceed the newest.
        EntityState out;
        bool ok = it.sample(1550, cfg, &out);
        CHECK("bracketed sample returns data", ok);
        CHECK("bracketed sample within segment bounds", ok && out.x >= 6.9f && out.x <= 10.01f);

        // Monotonic advance: successive sample times never move the body backwards.
        float prev = -1.0f; bool mono = true;
        for (unsigned long t = 1400; t <= 1550; t += 10) {
            EntityState o;
            if (it.sample(t, cfg, &o)) { if (o.x < prev - 0.001f) mono = false; prev = o.x; }
        }
        CHECK("sampled position monotonic for monotone source", mono);
    }

    // Dead-reckoning cap: starved buffer extrapolates at most maxExtrapMs beyond
    // the newest snapshot (here: 1u/50ms -> cap = +5u over newest).
    {
        EntityInterp it;
        it.push(entAt(0.0f), testCapture(1, 1000), 1000);
        it.push(entAt(1.0f), testCapture(2, 1050), 1050);
        EntityState out;
        bool ok = it.sample(2900, cfg, &out); // renderTime far past newest, still < stale
        CHECK("starved sample still returns (dead-reckon)", ok);
        CHECK("dead-reckoning capped at maxExtrapMs", ok && out.x <= 1.0f + 5.0f + 0.01f);
    }

    // Staleness: a stream older than staleMs releases the body (sample -> false).
    {
        EntityInterp it;
        it.push(entAt(0.0f), testCapture(1, 1000), 1000);
        EntityState out;
        CHECK("stale stream releases body", !it.sample(1000 + cfg.staleMs + 500, cfg, &out));
    }

    // Teleport snap: a segment step beyond snapDist snaps to the newer end
    // instead of smearing the body across the gap.
    {
        EntityInterp it;
        it.push(entAt(0.0f), testCapture(1, 1000), 1000);
        it.push(entAt(1000.0f), testCapture(2, 1050), 1050); // 1000u jump >> 50u snap distance
        it.push(entAt(1001.0f), testCapture(3, 1100), 1100);
        EntityState out;
        bool ok = it.sample(1120, cfg, &out); // renderTime ~1070 -> inside the jump segment... 
        // renderTime lands in [1000,1050] or [1050,1100] depending on adaptive delay;
        // in the jump segment we must NOT see a smeared mid-point (x in ~[100,900]).
        bool smeared = ok && out.x > 100.0f && out.x < 900.0f;
        CHECK("teleport does not smear", ok && !smeared);
    }

    // Dead-reckon past a teleport: when the LAST segment is a jump (a park /
    // fast-travel) and the render time runs past the newest sample, the buffer
    // must HOLD the newest pose - never dead-reckon ALONG the jump vector, which
    // multiplies the delta by ahead/seg and flings the body thousands of units
    // past its real position (the roaming/fast-travel warp fixed 2026-07-20).
    {
        EntityInterp it;
        it.push(entAt(0.0f), testCapture(1, 1000), 1000);
        it.push(entAt(1000.0f), testCapture(2, 1050), 1050); // last segment = 1000u jump >> 50u snap
        EntityState out;
        // nowMs=1350 -> renderTime = 1350 - delay(<=200) >= 1150, past newest
        // (1050) but < staleMs, so we hit the extrapolation branch.
        bool ok = it.sample(1350, cfg, &out);
        CHECK("dead-reckon past teleport returns", ok);
        // Without the guard this overshoots to ~3000u; the guard holds newest.
        CHECK("dead-reckon past teleport holds newest (no overshoot)",
              ok && out.x <= 1000.5f && out.x >= 999.5f);
    }

    // A source teleport is a discontinuity, not velocity for native walk leads.
    // The newest state must remain usable; the next ordinary segment recovers.
    {
        EntityInterp it;
        it.push(entAt(0.0f), testCapture(1, 1000), 1000);
        EntityState jumped = entAt(200.0f);
        jumped.y = -100.0f; jumped.z = 75.0f;
        jumped.task = 42;
        it.push(jumped, testCapture(2, 1002), 1002);
        EntityState out;
        float vx = 1.0f, vy = 1.0f, vz = 1.0f;
        bool ok = it.latest(cfg, &out, &vx, &vy, &vz);
        CHECK("source teleport cannot become native lead velocity",
              ok && vx == 0.0f && vy == 0.0f && vz == 0.0f);
        CHECK("source teleport retains newest authoritative pose and task",
              ok && out.x == jumped.x && out.y == jumped.y &&
              out.z == jumped.z && out.task == jumped.task);
        jumped.x += 1.0f; jumped.y += 2.0f; jumped.z += 2.0f;
        it.push(jumped, testCapture(3, 1012), 1012);
        ok = it.latest(cfg, &out, &vx, &vy, &vz);
        CHECK("ordinary segment after source teleport restores velocity",
              ok && vx == 100.0f && vy == 200.0f && vz == 200.0f);
    }

    // Use the caller's 3D snap boundary, not an implicit default or speed cap.
    {
        InterpConfig shortStep = cfg;
        shortStep.snapDistSq = 25.0f;
        EntityInterp it;
        it.push(entAt(0.0f), testCapture(1, 1000), 1000);
        EntityState edge = entAt(3.0f);
        edge.y = 4.0f;
        it.push(edge, testCapture(2, 1010), 1010);
        EntityState out;
        float vx = 0.0f, vy = 0.0f, vz = 0.0f;
        bool ok = it.latest(shortStep, &out, &vx, &vy, &vz);
        CHECK("100Hz ordinary motion at configured snap boundary keeps velocity",
              ok && vx == 300.0f && vy == 400.0f && vz == 0.0f);
        edge.y += 6.0f;
        it.push(edge, testCapture(3, 1020), 1020);
        ok = it.latest(shortStep, &out, &vx, &vy, &vz);
        CHECK("vertical source jump uses configured 3D snap threshold",
              ok && vx == 0.0f && vy == 0.0f && vz == 0.0f);
        it.clear();
        it.push(entAt(0.0f), testCapture(4, 2000), 2000);
        edge = entAt(4.0f); edge.z = 4.0f;
        it.push(edge, testCapture(5, 2010), 2010);
        ok = it.latest(shortStep, &out, &vx, 0, &vz);
        CHECK("diagonal source jump cannot evade threshold with null velocity axis",
              ok && vx == 0.0f && vz == 0.0f);
    }

    // Single snapshot: returns that pose verbatim.
    {
        EntityInterp it;
        it.push(entAt(7.0f), testCapture(1, 1000), 1000);
        EntityState out;
        bool ok = it.sample(1040, cfg, &out);
        CHECK("single snapshot returns pose", ok && out.x == 7.0f);
    }

    // Identity/locomotion passthrough: sample carries the latest full state.
    {
        EntityInterp it;
        EntityState e = entAt(3.0f);
        e.bodyState = BODY_DOWN; e.cMoving = 1; e.task = 42;
        it.push(e, testCapture(1, 1000), 1000);
        EntityState out;
        bool ok = it.sample(1030, cfg, &out);
        CHECK("identity+state passthrough", ok && out.bodyState == BODY_DOWN && out.cMoving == 1 && out.task == 42 && out.hIndex == 1);
    }

    // Duplicate/reordered samples must not acquire the retained pose's author.
    // The caller can bind provenance only to a positively accepted full state.
    {
        EntityInterp it;
        EntityState first = entAt(3.0f);
        first.task = 42; first.sType = 0; first.sContainer = 12;
        first.sContainerSerial = 5; first.sIndex = 77; first.sSerial = 9;
        EntityState other = entAt(999.0f);
        other.task = 21; other.sType = 0; other.sContainer = 31;
        other.sContainerSerial = 2; other.sIndex = 88; other.sSerial = 4;
        CHECK("initial full pose accepted", it.push(first, testCapture(1, 1000), 1000));
        CHECK("duplicate capture cannot replace pose provenance",
              !it.push(other, testCapture(2, 1000), 1000));
        CHECK("small reorder cannot replace pose provenance",
              !it.push(other, testCapture(3, 751), 751));
        EntityState out;
        bool have = it.latest(cfg, &out, 0, 0, 0);
        CHECK("rejected captures preserve full authoritative subject",
              have && out.x == first.x && out.task == first.task &&
              out.sType == first.sType && out.sContainer == first.sContainer &&
              out.sContainerSerial == first.sContainerSerial &&
              out.sIndex == first.sIndex && out.sSerial == first.sSerial);
        CHECK("mapped-time rejection cannot advance accepted source sequence",
              it.source().sequence == 1);
        CHECK("clock restart boundary accepts new authoritative pose",
              it.push(other, testCapture(4, 750), 750));
        have = it.latest(cfg, &out, 0, 0, 0);
        CHECK("clock restart replaces full state without old subject",
              have && out.x == other.x && out.task == other.task &&
              out.sType == other.sType && out.sContainer == other.sContainer &&
              out.sContainerSerial == other.sContainerSerial &&
              out.sIndex == other.sIndex && out.sSerial == other.sSerial);
    }
    // The 100 Hz sender emits several samples per 50 ms mid-band slice,
    // then leaves that body unstreamed until the rotation returns.
    {
        EntityInterp it;
        for (int cycle = 0; cycle < 4; ++cycle)
            for (int tick = 0; tick < 5; ++tick) {
                unsigned long stamp = 1000 + cycle * 500 + tick * 10;
                it.push(entAt((float)(stamp - 1000) * 0.01f),
                        testCapture(cycle * 5 + tick + 1, stamp), stamp);
            }
        EntityState out;
        bool have = it.sample(2960, cfg, &out);
        CHECK("mid-band bursts interpolate through the rotation drought",
              have && it.lastMode() == EntityInterp::SM_LERP &&
              it.lastDelayMs() >= 420 && out.x >= 10.0f && out.x <= 15.4f);
        for (int tick = 1; tick <= 20; ++tick)
            it.push(entAt(15.4f + tick * 0.1f),
                    testCapture(20 + tick, 2540 + tick * 10), 2540 + tick * 10);
        have = it.sample(2780, cfg, &out);
        CHECK("near promotion evicts sparse cadence without retaining a long delay",
              have && it.lastDelayMs() <= cfg.maxDelayMs &&
              out.x >= 15.4f && out.x <= 17.8f);
        it.clear();
        it.push(entAt(3.0f), testCapture(41, 4000), 4000);
        it.push(entAt(4.0f), testCapture(42, 4050), 4050);
        have = it.sample(4100, cfg, &out);
        CHECK("clear removes sparse capture history",
              have && it.lastDelayMs() <= cfg.maxDelayMs && out.x >= 3.0f && out.x <= 5.0f);
    }

    // A successful newer native placement invalidates the retained SINGLE rest
    // pose; neither its old source sequence nor a clock rebase may resurrect it.
    {
        EntityInterp it;
        EntityState old = entAt(3.0f);
        old.task = 42; old.bodyState = BODY_DOWN;
        old.sType = 0; old.sContainer = 12; old.sContainerSerial = 5;
        old.sIndex = 77; old.sSerial = 9;
        CHECK("source-ordered old full pose accepted",
              it.push(old, testCapture(10, 1000), 1000, 1010));
        EntityState out;
        CHECK("old rest pose remains SINGLE before native correction",
              it.sample(2700, cfg, &out) && out.x == 3.0f &&
              it.lastMode() == EntityInterp::SM_SINGLE);
        const SourceCapture placement = testCapture(11, 2700);
        CHECK("newer committed native position invalidates old SINGLE",
              it.commitPosition(placement) && it.empty() && it.samples() == 0 &&
              !it.sample(2700, cfg, &out) && !it.latest(cfg, &out, 0, 0, 0));
        CHECK("position floor invents no arrival or motion history",
              it.source().sequence == 11 && it.lastArrivalMs() == 0 &&
              it.lastSegMs() == 0 && it.maxSegMs() == 0 &&
              !it.sourceMoving() && it.lastMode() == EntityInterp::SM_NONE);
        CHECK("duplicate empty position floor is idempotent",
              !it.commitPosition(placement) && it.empty());
        CHECK("late source cannot reseed after mapped-clock rebase",
              !it.push(old, testCapture(10, 1000), 500, 2800));
        CHECK("inclusive floor cannot reseed at newer mapped time",
              !it.push(old, placement, 2800, 2810) && it.empty() &&
              !it.sample(2810, cfg, &out) && it.source().sequence == 11);

        EntityState fresh = entAt(80.0f);
        fresh.y = 10.0f; fresh.z = 20.0f; fresh.heading = 0.5f;
        fresh.task = 21; fresh.bodyState = 0; fresh.cMoving = 1;
        fresh.sType = 0; fresh.sContainer = 31; fresh.sContainerSerial = 2;
        fresh.sIndex = 88; fresh.sSerial = 4;
        CHECK("newer real full capture restarts after native position floor",
              it.push(fresh, testCapture(12, 2800), 2800, 2810));
        float vx = 1.0f, vy = 1.0f, vz = 1.0f;
        bool have = it.sample(2820, cfg, &out);
        CHECK("restart is SINGLE with only real payload and subject",
              have && it.lastMode() == EntityInterp::SM_SINGLE &&
              it.samples() == 1 && out.x == 80.0f && out.y == 10.0f &&
              out.z == 20.0f && out.heading == 0.5f && out.task == 21 &&
              out.bodyState == 0 && out.cMoving == 1 &&
              out.hIndex == 1 && out.hSerial == 2 &&
              out.sType == 0 && out.sContainer == 31 &&
              out.sContainerSerial == 2 && out.sIndex == 88 && out.sSerial == 4);
        CHECK("restart cannot derive velocity from superseded position",
              it.latest(cfg, &out, &vx, &vy, &vz) &&
              vx == 0.0f && vy == 0.0f && vz == 0.0f);
        fresh.x += 1.0f; fresh.y += 2.0f; fresh.z += 2.0f;
        CHECK("next real segment accepted after native floor",
              it.push(fresh, testCapture(13, 2850), 2850, 2860));
        CHECK("next real segment restores three-dimensional velocity",
              it.latest(cfg, &out, &vx, &vy, &vz) &&
              vx == 20.0f && vy == 40.0f && vz == 40.0f &&
              it.lastSegMs() == 50 && it.sourceMoving());
        InterpConfig fixedDelay = cfg;
        fixedDelay.minDelayMs = fixedDelay.maxDelayMs = fixedDelay.maxCadenceDelayMs = 50;
        have = it.sample(2875, fixedDelay, &out);
        CHECK("next real segment restores interpolation without old subject",
              have && it.lastMode() == EntityInterp::SM_LERP &&
              out.x == 80.5f && out.y == 11.0f && out.z == 21.0f &&
              out.task == 21 && out.sIndex == 88 && out.sSerial == 4);
    }

    // Native corrections are no more authoritative than a newer real entity.
    // A different owner/world/incarnation is not an ordered successor.
    {
        EntityInterp it;
        it.push(entAt(3.0f), testCapture(19, 1000), 1000);
        it.push(entAt(4.0f), testCapture(20, 1050), 1050);
        const SourceCapture rejected[] = {
            testCapture(19, 1100),
            SourceCapture(2, 1, 1, 100, 1, 1100),
            SourceCapture(1, 2, 1, 100, 1, 1100),
            SourceCapture(1, 1, 2, 100, 1, 1100),
            SourceCapture(),
            SourceCapture(1, 1, 1, 0, 1, 1100),
            SourceCapture(1, 0, 1, 100, 1, 1100),
            SourceCapture(1, 1, 0, 100, 1, 1100)
        };
        bool preserved = true;
        for (unsigned int i = 0; i < sizeof(rejected) / sizeof(rejected[0]); ++i) {
            if (it.commitPosition(rejected[i])) preserved = false;
            if (it.push(entAt(999.0f), rejected[i], 500)) preserved = false;
            EntityState out;
            float vx = 0.0f;
            if (!it.latest(cfg, &out, &vx, 0, 0) || out.x != 4.0f ||
                vx != 20.0f || it.samples() != 2 || it.source().sequence != 20 ||
                it.lastArrivalMs() != 1050 || !it.sample(1100, cfg, &out))
                preserved = false;
        }
        CHECK("older unrelated invalid position floors preserve newer real history", preserved);
        CHECK("equal floor invalidates its retained real pose once",
              it.commitPosition(testCapture(20, 1050)) && it.empty() &&
              !it.commitPosition(testCapture(20, 1050)));
        EntityInterp empty;
        CHECK("invalid initial floor cannot establish a source",
              !empty.commitPosition(SourceCapture()) &&
              !empty.push(entAt(999.0f), SourceCapture(), 1000) &&
              !empty.source().valid());
        CHECK("valid initial native floor needs no synthetic entity",
              empty.commitPosition(testCapture(30, 1200)) && empty.empty() &&
              !empty.push(entAt(7.0f), testCapture(30, 1200), 1200) &&
              empty.push(entAt(8.0f), testCapture(31, 1250), 1250));
    }

    // Source sequence, not the millisecond stamp or diagnostic epoch, orders
    // position corrections. Epoch zero is valid within the same incarnation.
    {
        EntityInterp it;
        it.push(entAt(3.0f), testCapture(100, 1000), 1000);
        CHECK("same-millisecond newer source sequence supersedes real pose",
              it.commitPosition(testCapture(101, 1000)) && it.empty() &&
              !it.push(entAt(3.0f), testCapture(100, 1000), 500) &&
              !it.push(entAt(3.0f), testCapture(101, 1000), 1000));
        CHECK("same-millisecond real successor restarts empty history",
              it.push(entAt(4.0f), testCapture(102, 1000), 1000));
        CHECK("epoch bump cannot reset same-incarnation chronology",
              !it.commitPosition(SourceCapture(1, 1, 1, 1, 2, 1050)) &&
              !it.push(entAt(999.0f), SourceCapture(1, 1, 1, 1, 2, 1050), 500));
        CHECK("epoch bump accepts newer sequence within same incarnation",
              it.commitPosition(SourceCapture(1, 1, 1, 103, 2, 1050)) && it.empty());
        CHECK("epoch zero does not permit older sequence",
              !it.push(entAt(999.0f), SourceCapture(1, 1, 1, 102, 0, 1100), 1100));
        CHECK("epoch zero accepts newer correction within same incarnation",
              it.commitPosition(SourceCapture(1, 1, 1, 104, 0, 1100)));
        EntityState out;
        CHECK("epoch zero accepts newer real payload after correction",
              it.push(entAt(5.0f), SourceCapture(1, 1, 1, 105, 0, 1150), 1150) &&
              it.sample(1180, cfg, &out) && out.x == 5.0f &&
              it.lastMode() == EntityInterp::SM_SINGLE && it.source().epoch == 0);
    }

    // Captures are shared across a producer's batch, but floors are per actor.
    {
        EntityInterp first, second;
        const SourceCapture shared = testCapture(200, 1000);
        EntityState other = entAt(20.0f); other.hIndex = 2;
        CHECK("independent actors accept the same shared source capture",
              first.push(entAt(3.0f), shared, 1000) && second.push(other, shared, 1000));
        const SourceCapture next = testCapture(201, 1050);
        CHECK("one actor correction does not consume another actor capture",
              first.commitPosition(next) && second.push(other, next, 1050));
        EntityState out;
        CHECK("independent actor retains real full history after shared correction",
              first.empty() && !first.sample(1100, cfg, &out) &&
              second.samples() == 2 && second.sample(1100, cfg, &out) &&
              out.x == 20.0f && out.hIndex == 2);
    }

    // clear is only a pose discontinuity; authenticated source-domain retirement
    // is the explicit operation that admits a legitimate new lower sequence.
    {
        EntityInterp it;
        it.push(entAt(3.0f), testCapture(300, 1000), 1000);
        it.clear();
        CHECK("clear retains source chronology even across mapped-clock rebase",
              it.empty() && it.source().sequence == 300 &&
              !it.push(entAt(999.0f), testCapture(299, 900), 500) &&
              !it.push(entAt(999.0f), testCapture(300, 1000), 1000));
        const SourceCapture replacement(2, 2, 2, 1, 0, 100);
        CHECK("clear alone cannot admit a new source domain",
              !it.push(entAt(999.0f), replacement, 100) &&
              !it.commitPosition(replacement) && it.source().sequence == 300);
        CHECK("clear accepts a genuinely newer real capture in retained domain",
              it.push(entAt(4.0f), testCapture(301, 1050), 1050));
        it.retireSource();
        EntityState out;
        CHECK("source retirement removes both real history and chronology",
              it.empty() && !it.source().valid() && !it.sample(1100, cfg, &out));
        CHECK("explicit retirement permits new-domain lower source sequence",
              it.push(entAt(7.0f), replacement, 100) &&
              it.sample(130, cfg, &out) && out.x == 7.0f &&
              it.lastMode() == EntityInterp::SM_SINGLE &&
              it.source().ownerId == 2 && it.source().world == 2 &&
              it.source().incarnation == 2 && it.source().sequence == 1);
    }
}

// ---- 6. Ownership rank resolution (OwnRanks.h) ----------------------------------
// Guards the squad-tab ownership partition, especially the F2-panel role switch
// regression (2026-07-14): a session launched as HOST resolves ranks to {0};
// switching to JOIN must re-resolve to {1}, or the client claims the host's
// rank-0 player squad and that unit never moves. An explicit env override is
// preserved across the switch.

static bool ranksAre(const std::set<unsigned int>& r, int a, int b) {
    if (b < 0) return r.size() == 1 && r.count((unsigned)a) == 1;
    return r.size() == 2 && r.count((unsigned)a) == 1 && r.count((unsigned)b) == 1;
}

static void testOwnRanks() {
    std::printf("== ownership rank resolution (OwnRanks.h) ==\n");

    // Role defaults from a clean slate.
    {
        std::set<unsigned int> r;
        resolveOwnRanks(r, true, false);
        CHECK("host default owns {0}", ranksAre(r, 0, -1));
        r.clear();
        resolveOwnRanks(r, false, false);
        CHECK("join default owns {1}", ranksAre(r, 1, -1));
    }

    // THE FIX: a session that started HOST (ranks {0}) switches to JOIN via the
    // panel and MUST end up owning {1}, not the host's {0}.
    {
        std::set<unsigned int> r;
        resolveOwnRanks(r, true, false);          // launched HOST -> {0}
        CHECK("pre-switch ranks are {0}", ranksAre(r, 0, -1));
        resolveOwnRanks(r, false, false);         // panel switch to JOIN
        CHECK("HOST->JOIN switch re-resolves to {1}", ranksAre(r, 1, -1));
        resolveOwnRanks(r, true, false);          // and back to HOST
        CHECK("JOIN->HOST switch re-resolves to {0}", ranksAre(r, 0, -1));
    }

    // An explicit env override is preserved across a role switch (the user asked
    // for a specific partition; the panel must not clobber it).
    {
        std::set<unsigned int> r;
        r.insert(2u); r.insert(3u);
        resolveOwnRanks(r, false, true);          // fromEnv -> untouched
        CHECK("env override preserved as JOIN", ranksAre(r, 2, 3));
        resolveOwnRanks(r, true, true);           // still untouched as HOST
        CHECK("env override preserved as HOST", ranksAre(r, 2, 3));
    }

    // CSV parse (KENSHICOOP_OWN_SQUAD/OWN_RANK surface).
    {
        std::set<unsigned int> r;
        CHECK("parse '' -> no ranks",        !parseRankList("", r) && r.empty());
        r.clear();
        CHECK("parse '0' -> {0}",            parseRankList("0", r) && ranksAre(r, 0, -1));
        r.clear();
        CHECK("parse '1,2' -> {1,2}",        parseRankList("1,2", r) && ranksAre(r, 1, 2));
        r.clear();
        CHECK("parse ' 3 ; 5 ' tolerant",    parseRankList(" 3 ; 5 ", r) && ranksAre(r, 3, 5));
        r.clear();
        CHECK("parse '2,2' dedups to {2}",   parseRankList("2,2", r) && ranksAre(r, 2, -1));
    }

    // Config-style resolution: env-provided ranks set fromEnv true and survive;
    // empty env falls back to the role default.
    {
        std::set<unsigned int> r;
        bool fromEnv = parseRankList("1", r);
        resolveOwnRanks(r, true, fromEnv);        // env said {1} even though HOST
        CHECK("env {1} wins over HOST default", fromEnv && ranksAre(r, 1, -1));
        r.clear();
        fromEnv = parseRankList("", r);
        resolveOwnRanks(r, false, fromEnv);       // no env -> JOIN default {1}
        CHECK("empty env -> JOIN default {1}", !fromEnv && ranksAre(r, 1, -1));
    }

    {
        std::set<unsigned int> r;
        resolveOwnRanksForPlayer(r, false, false, 2u);
        CHECK("join playerId 2 owns {2}", ranksAre(r, 2, -1));
        r.clear();
        resolveOwnRanksForPlayer(r, false, false, 3u);
        CHECK("join playerId 3 owns {3}", ranksAre(r, 3, -1));
        r.clear();
        resolveOwnRanksForPlayer(r, true, false, 2u);
        CHECK("host ignores playerId, owns {0}", ranksAre(r, 0, -1));
    }
}

// ---- 7. SteamID64 parse + mask (SteamId.h) --------------------------------------
// Guards the F2 panel "Paste friend's Steam ID" button: clipboard text is noisy
// (surrounding whitespace, a trailing newline, or a "Steam ID: 7656..." wrapper),
// so parseSteamId64 keeps only digits and requires a 17-digit community ID
// (76561... prefix). Arbitrary clipboard junk must be rejected.
//
// maskSteamId64 is the other half: the panel rows show only the last 4 digits so
// a streamed screen leaks no account. A leaked prefix would defeat the point, so
// the exact output shape is pinned here.

static void testSteamIdParse() {
    std::printf("== SteamID64 parse (SteamId.h) ==\n");
    unsigned long long id = 0;

    id = 0;
    CHECK("clean 17-digit id accepted",
          coop::parseSteamId64("76561198000000000", id) && id == 76561198000000000ull);
    id = 0;
    CHECK("surrounding whitespace/newline stripped",
          coop::parseSteamId64("  76561198012345678 \r\n", id) && id == 76561198012345678ull);
    id = 0;
    CHECK("wrapper text 'Steam ID: <n>' stripped",
          coop::parseSteamId64("Steam ID: 76561198012345678", id) && id == 76561198012345678ull);

    // Rejections leave the caller's value untouched.
    id = 123ull;
    CHECK("empty string rejected",        !coop::parseSteamId64("", id) && id == 123ull);
    CHECK("non-numeric rejected",         !coop::parseSteamId64("not-an-id", id) && id == 123ull);
    CHECK("too short (16 digits) rejected",
          !coop::parseSteamId64("7656119800000000", id) && id == 123ull);
    CHECK("too long (18 digits) rejected",
          !coop::parseSteamId64("765611980000000000", id) && id == 123ull);
    CHECK("17 digits, wrong prefix rejected",
          !coop::parseSteamId64("12345678901234567", id) && id == 123ull);

    // Masked display: "****" + the last 4 digits, nothing else.
    CHECK("full id masked to last 4",
          coop::maskSteamId64(76561198012345678ull) == "****5678");
    CHECK("trailing zeros kept as digits",
          coop::maskSteamId64(76561198000000000ull) == "****0000");
    // Not real ids, but steamPeer from the config is never length-checked.
    CHECK("short value masked, not padded", coop::maskSteamId64(42ull) == "****42");
    CHECK("zero masked", coop::maskSteamId64(0ull) == "****0");
}

static void testUdpEndpointParse() {
    std::printf("== UDP endpoint parse (UdpEndpoint.h) ==\n");
    std::string ip;
    int port = 27800;

    ip.clear(); port = 27800;
    CHECK("ipv4:port accepted",
          coop::parseUdpEndpoint("192.168.1.10:27800", ip, port) &&
          ip == "192.168.1.10" && port == 27800);
    ip.clear(); port = 9;
    CHECK("ipv4 alone keeps default port",
          coop::parseUdpEndpoint("10.0.0.2", ip, port) &&
          ip == "10.0.0.2" && port == 9);
    ip.clear(); port = 1;
    CHECK("numeric address with space-separated port",
          coop::parseUdpEndpoint("10.0.0.2 12345", ip, port) &&
          ip == "10.0.0.2" && port == 12345);
    ip.clear(); port = 27800;
    CHECK("whitespace/newline stripped",
          coop::parseUdpEndpoint("  127.0.0.1:9000 \r\n", ip, port) &&
          ip == "127.0.0.1" && port == 9000);
    ip.clear(); port = 27800;
    CHECK("bare IPv6 does not mistake final group for port",
          coop::parseUdpEndpoint("2001:db8::1234", ip, port) &&
          ip == "2001:db8::1234" && port == 27800);
    ip.clear(); port = 27800;
    CHECK("bracketed IPv6 explicit port",
          coop::parseUdpEndpoint("[::1]:65535", ip, port) &&
          ip == "::1" && port == 65535);
    ip.clear(); port = 27800;
    CHECK("bracketed IPv6 separate port",
          coop::parseUdpEndpoint(" [2001:db8::1] 1\r\n", ip, port) &&
          ip == "2001:db8::1" && port == 1);

    ip = "keep"; port = 7;
    CHECK("empty rejected", !coop::parseUdpEndpoint("", ip, port) &&
          ip == "keep" && port == 7);
    CHECK("port 0 rejected", !coop::parseUdpEndpoint("1.2.3.4:0", ip, port) &&
          ip == "keep" && port == 7);
    CHECK("port too high rejected",
          !coop::parseUdpEndpoint("1.2.3.4:70000", ip, port) && port == 7);
    CHECK("junk rejected", !coop::parseUdpEndpoint("not an address!", ip, port) &&
          ip == "keep");
    CHECK("DNS names refused by direct numeric-only UDP",
          !coop::parseUdpEndpoint("play.example.com:12345", ip, port) &&
          ip == "keep" && port == 7);
    CHECK("out-of-range IPv4 rejected without output mutation",
          !coop::parseUdpEndpoint("256.1.2.3", ip, port) &&
          ip == "keep" && port == 7);
    CHECK("malformed IPv6 rejected",
          !coop::parseUdpEndpoint("2001:::1", ip, port) &&
          ip == "keep" && port == 7);
    CHECK("missing bracket refused",
          !coop::parseUdpEndpoint("[::1:9000", ip, port) &&
          ip == "keep" && port == 7);
    CHECK("empty explicit port refused",
          !coop::parseUdpEndpoint("[::1]:", ip, port) &&
          ip == "keep" && port == 7);
    CHECK("trailing third token refused",
          !coop::parseUdpEndpoint("127.0.0.1 9000 junk", ip, port) &&
          ip == "keep" && port == 7);
    CHECK("unbracketed IPv6 port ambiguity is address only",
          coop::parseUdpEndpoint("::1:9000", ip, port) &&
          ip == "::1:9000" && port == 7);
}

static void testPlayerNickParse() {
    std::printf("== build-version ordering (SemVer.h) ==\n");
    {
        // The updater installs only what is NEWER, so a wrong answer here is not
        // a local bug: "<" backwards pushes every client onto an old DLL, and a
        // parse failure that silently reads as 0.0.0 makes any published build
        // look newer than everything. Both directions get pinned.
        using coop::parseVer; using coop::cmpVer; using coop::Ver;
        CHECK("0.1.0 parses", parseVer("0.1.0").ok);
        CHECK("missing component reads as 0 (0.1 == 0.1.0)",
              cmpVer(parseVer("0.1"), parseVer("0.1.0")) == 0);
        CHECK("patch orders", cmpVer(parseVer("0.1.2"), parseVer("0.1.10")) < 0);
        CHECK("minor outranks patch",
              cmpVer(parseVer("0.2.0"), parseVer("0.1.99")) > 0);
        CHECK("major outranks minor",
              cmpVer(parseVer("1.0.0"), parseVer("0.99.99")) > 0);
        // The renumber this scheme replaced: the old flat ids parse as
        // MAJOR.MINOR, so 0.57 really is "newer" than 0.1.0 by these rules. That
        // is why the switch had to ride in the same release that added ordering -
        // clients still comparing by equality followed it regardless.
        CHECK("legacy 0.57 outranks 0.1.0 (why the renumber could not wait)",
              cmpVer(parseVer("0.57"), parseVer("0.1.0")) > 0);
        CHECK("empty is not orderable", !parseVer("").ok);
        CHECK("letters are not orderable", !parseVer("0.1.0-beta").ok);
        CHECK("four components are not orderable", !parseVer("1.2.3.4").ok);
        CHECK("bare dots are not orderable", !parseVer("..").ok);
        CHECK("whitespace is not orderable", !parseVer("0.1 ").ok);
    }

    std::printf("== player nick parse (PlayerNick.h) ==\n");
    std::string nick;

    nick.clear();
    CHECK("plain nick accepted",
          coop::parsePlayerNick("Kotetsy", nick) && nick == "Kotetsy");
    nick.clear();
    CHECK("surrounding whitespace/newline stripped",
          coop::parsePlayerNick("  Alice \r\n", nick) && nick == "Alice");
    nick.clear();
    CHECK("first line only",
          coop::parsePlayerNick("Bob\nsecond line", nick) && nick == "Bob");
    nick.clear();
    CHECK("controls stripped",
          coop::parsePlayerNick("A\tB C", nick) && nick == "AB C");

    nick = "keep";
    CHECK("empty rejected", !coop::parsePlayerNick("", nick) && nick == "keep");
    CHECK("whitespace-only rejected",
          !coop::parsePlayerNick("   \r\n", nick) && nick == "keep");

    std::string longNick(80, 'x');
    nick.clear();
    CHECK("overlong truncated to 63",
          coop::parsePlayerNick(longNick, nick) && nick.size() == coop::PLAYER_NICK_MAX);
}

// ---- 8. Pose-fixture acceptance (WorkPose.h) ------------------------------------
// Guards the mining-sync fix (2026-07-14): a player mining an ore node operates a
// mine building. A single 6 m seat gate rejected the CORRECT mine as "far"
// (applyTaskOrder -> park, no mining animation on the peer). Field distances varied
// wildly (one mine ~8.9 m from origin, a larger one 57 m host / 104 m join), so no
// fixed radius covers both. Work fixtures are unique buildings with reliable
// cross-client hands, so they are TRUSTED (ungated); only seats are distance-gated
// (they mis-resolve to a wrong nearby prop).

static void testWorkPoseMatch() {
    std::printf("== pose-fixture acceptance (WorkPose.h) ==\n");

    // Gate applies to seats, never to work fixtures.
    CHECK("seat radius 6 m",            SEAT_MATCH_DIST == 6.0f);
    CHECK("seat is distance-gated",     poseIsDistanceGated(false));
    CHECK("work is NOT distance-gated", !poseIsDistanceGated(true));

    // THE FIX: work fixtures are accepted at ANY resolved distance (the mine origin
    // can sit 8.9 m, 57 m or 104 m from the operate spot), while a seat at those
    // distances is rejected as a mis-resolved wrong prop.
    CHECK("mining 8.9 m accepted as work",  poseFixtureAccepted(true,  8.9f));
    CHECK("mining 57 m accepted as work",   poseFixtureAccepted(true,  57.0f));
    CHECK("mining 104 m accepted as work",  poseFixtureAccepted(true,  104.0f));
    CHECK("mining 8.9 m rejected as seat", !poseFixtureAccepted(false, 8.9f));

    // Medic sync (2026-07-15): a first-aid subject is the PATIENT (a character), also
    // identity-trusted (isWorkFixtureTask || isMedicTask -> the boolean below), so a
    // patient whose driven copy is mid-motion (metres from the streamed transform) is
    // still accepted, exactly like a work fixture; a seat at the same range is not.
    CHECK("medic 12 m accepted (identity-trusted)",  poseFixtureAccepted(true,  12.0f));
    CHECK("medic 12 m rejected as seat",            !poseFixtureAccepted(false, 12.0f));

    // Seat still tight: a fixture right under the body is accepted, a far stool not.
    CHECK("seat 3 m accepted",   poseFixtureAccepted(false, 3.0f));
    CHECK("seat 6 m boundary",   poseFixtureAccepted(false, 6.0f));
    CHECK("seat 6.1 m rejected", !poseFixtureAccepted(false, 6.1f));

    // Squared-distance form (the engine gate) agrees with the metres form.
    CHECK("sq: work 104 m accepted",   poseFixtureAcceptedSq(true,  104.0f * 104.0f));
    CHECK("sq: seat 3 m accepted",     poseFixtureAcceptedSq(false, 3.0f * 3.0f));
    CHECK("sq: seat 6 m boundary",     poseFixtureAcceptedSq(false, 6.0f * 6.0f));
    CHECK("sq: seat 6.1 m rejected",  !poseFixtureAcceptedSq(false, 6.1f * 6.1f));
}

// ---- 9. Debounced task-clear (WorkPose.h poseClearElapsed) ----------------------
// Guards the job-removal fix (2026-07-14): removing a job on the host while the
// character stays STATIONARY streams task=NONE continuously (the movement re-arm
// never fires), so the join must release the held mine/operate pose after a
// sustained-NONE window instead of holding it forever. Transient NONE blips (1-2
// capture frames) must NOT clear a committed pose, so the release is DEBOUNCED.
// clearMs mirrors TASK_CLEAR_MS in ReplicatorUtil.h (game-coupled, so not included
// here); keep the literal in sync with that constant.
static void testTaskClear() {
    std::printf("== debounced task-clear (WorkPose.h) ==\n");
    const unsigned long clearMs = 1200; // mirror of TASK_CLEAR_MS

    // No streak in progress (noneTick == 0) never clears, regardless of 'now'.
    CHECK("no streak never clears",       !poseClearElapsed(0,     999999, clearMs));

    // A transient blip below the window holds (anti-oscillation guarantee).
    CHECK("blip 0 ms holds",              !poseClearElapsed(10000, 10000,  clearMs));
    CHECK("blip 1199 ms holds",           !poseClearElapsed(10000, 11199,  clearMs));

    // Sustained NONE at/after the window releases (genuine stationary un-assign).
    CHECK("streak 1200 ms clears",         poseClearElapsed(10000, 11200,  clearMs));
    CHECK("streak 5 s clears",             poseClearElapsed(10000, 15000,  clearMs));

    // Unsigned tick wrap (GetTickCount rollover): now - noneTick still yields the
    // elapsed delta, so a streak spanning the wrap boundary still clears on time.
    // 'now' values are written pre-wrapped (as GetTickCount would report post-rollover)
    // so the arithmetic under test is the real subtraction, not a constant overflow.
    const unsigned long nearMax   = 0xFFFFFFFFul - 100; // streak started 100 ms before wrap
    const unsigned long stillPre  = nearMax + 50;       // 50 ms later, before wrap (no overflow)
    const unsigned long postWrap  = 1199UL;             // (nearMax + 1300) mod 2^32: 1300 ms later
    CHECK("wrap: 50 ms elapsed holds",    !poseClearElapsed(nearMax, stillPre, clearMs));
    CHECK("wrap: 1300 ms elapsed clears",  poseClearElapsed(nearMax, postWrap, clearMs));

    // An explicit newer NONE receipt can end NPC combat after the existing
    // task-clear window. Silence or an older receipt is not that transition.
    CHECK("combat NONE 1199 ms holds",
          !combatClearConfirmed(2199UL, 1000UL, 2199UL, clearMs));
    CHECK("combat NONE 1200 ms clears",
           combatClearConfirmed(2200UL, 1000UL, 2200UL, clearMs));
    CHECK("combat continued NONE clears",
           combatClearConfirmed(2500UL, 1000UL, 2400UL, clearMs));
    CHECK("combat one NONE then drought holds",
          !combatClearConfirmed(2500UL, 1000UL, 1005UL, clearMs));
    CHECK("combat old receipt holds",
          !combatClearConfirmed(2500UL, 1000UL, 995UL, clearMs));
    CHECK("combat refreshed engagement holds",
          !combatClearConfirmed(2500UL, 2495UL, 2500UL, clearMs));
    CHECK("combat receipt before clear boundary holds",
          !combatClearConfirmed(2500UL, 1000UL, 2199UL, clearMs));
    CHECK("combat wrapped continued NONE clears",
           combatClearConfirmed(944UL, 0xffffff00UL, 944UL, clearMs));
    CHECK("combat wrapped short NONE holds",
          !combatClearConfirmed(943UL, 0xffffff00UL, 943UL, clearMs));
    CHECK("combat wrapped drought holds",
          !combatClearConfirmed(1200UL, 0xffffff00UL, 0xffffff01UL, clearMs));
    CHECK("combat wrapped old receipt holds",
          !combatClearConfirmed(1200UL, 0xffffff00UL, 0xfffffeffUL, clearMs));
}

// ---- 10. Death/KO latch carry across re-key (DeathLatch.h rekeyCarryLatch) ------
// Guards the death-consistency fix (2026-07-15): a dead/KO'd body that RE-KEYS
// (owner re-containers it - squad move / recruit) must keep its down/death pin,
// or the peer stands the corpse back up under the new hand ("dead on one game,
// alive on the other"). rekeyPeerBody snapshots the OLD key's latch and OR-merges
// it onto the new key; this locks that merge (monotone: never loses a pin, never
// clears a latch already present on the new key).
static void testDeathRekey() {
    std::printf("== death/KO latch carry on re-key (DeathLatch.h) ==\n");

    // Dead old key, fresh new key -> death carries.
    LatchState r1 = rekeyCarryLatch(LatchState(true, true, true), LatchState());
    CHECK("dead old -> new death latched",  r1.death);
    CHECK("dead old -> new ko latched",      r1.ko);
    CHECK("dead old -> new down carried",    r1.down);

    // KO-only old key -> ko carries, death stays clear.
    LatchState r2 = rekeyCarryLatch(LatchState(false, true, true), LatchState());
    CHECK("ko old -> new ko latched",        r2.ko);
    CHECK("ko old -> new death still clear", !r2.death);

    // Alive old key, alive new key -> nothing invented.
    LatchState r3 = rekeyCarryLatch(LatchState(), LatchState());
    CHECK("alive+alive -> no death",         !r3.death);
    CHECK("alive+alive -> no ko",            !r3.ko);

    // New key already has a fresh EVT_DEATH (beat the re-key edge): OR-merge must
    // PRESERVE it even though the old key was alive.
    LatchState r4 = rekeyCarryLatch(LatchState(), LatchState(true, true, false));
    CHECK("alive old + dead new -> death kept", r4.death);
    CHECK("alive old + dead new -> ko kept",    r4.ko);

    // Monotone: merging can only ADD pins, never remove one present on either key.
    LatchState r5 = rekeyCarryLatch(LatchState(true, false, false),
                                    LatchState(false, true, false));
    CHECK("merge keeps old death", r5.death);
    CHECK("merge keeps new ko",    r5.ko);
}

// ---- 11. Inbound queue lifecycle (Inbound.h) ------------------------------------
// Locks the Phase 0 correctness fixes against regression:
//  (a) flushWorldState() drops a queued cross-owner invXfer intent - the bug was
//      that a transfer enqueued before a world reload SURVIVED it (invXfer_ was
//      missing from the clear list), applying against the fresh world.
//  (b) sawRemote_ (peer-readiness) clears on the session-reset edge, so a new
//      scenario cannot arm on a departed peer's stale readiness.
//  (c) the internal session generation advances on every flush (the Phase 0 seed
//      for the Phase 4 wire epoch).
// It also proves the world-state vs session-preserving split: a world-state queue
// is dropped while a coordinated-load queue survives the same flush.
static void testInboundLifecycle() {
    std::printf("== inbound queue lifecycle (Inbound.h) ==\n");
    Inbound in;

    CHECK_EQ("initial session generation", in.sessionGeneration(), 0);
    CHECK("sawRemote false before any entity", !in.sawRemoteEntity());

    EntityState e; std::memset(&e, 0, sizeof(e));
    in.pushEntity(1, 1000, e, testCapture(1, 1000));
    CHECK("sawRemote true after owned-entity batch", in.sawRemoteEntity());

    // (a) THE FIX: a cross-owner transfer intent must not survive a reload.
    InvXferPacket xf; std::memset(&xf, 0, sizeof(xf));
    xf.type = (u8)PKT_INV_XFER; xf.ownerId = 1;
    in.pushInvXfer(1, xf, 0, 0);
    in.flushWorldState();
    {
        std::deque<InboundInvXfer> after;
        in.drainInvXfers(after);
        CHECK("invXfer dropped by flushWorldState (was the bug)", after.empty());
    }

    // (b) + (c): the same flush cleared readiness and advanced the generation.
    CHECK("sawRemote cleared by flushWorldState", !in.sawRemoteEntity());
    CHECK_EQ("generation advanced by flush", in.sessionGeneration(), 1);

    // world-state vs session-preserving: a world event drops, a LOAD_GO survives.
    EventPacket ev; std::memset(&ev, 0, sizeof(ev)); ev.type = (u8)PKT_EVENT; ev.ownerId = 1;
    in.pushEvent(1, ev);
    LoadGoPacket lg; std::memset(&lg, 0, sizeof(lg)); lg.type = (u8)PKT_LOAD_GO; lg.ownerId = 0;
    in.pushLoadGo(0, lg);
    in.flushWorldState();
    {
        std::deque<InboundEvent> evOut; in.drainEvents(evOut);
        std::deque<InboundLoadGo> lgOut; in.drainLoadGos(lgOut);
        CHECK("world-state event dropped by flush", evOut.empty());
        CHECK("coordinated-load GO survives flush (session-preserving)", lgOut.size() == 1);
    }
    CHECK_EQ("generation advanced again", in.sessionGeneration(), 2);

    // A local deque already swapped out of Inbound outlives queue retirement.
    // Only the post-drain ingress snapshot may admit its source domain.
    {
        Inbound ingress;
        const SourceCapture oldSource(1, 7, 10, 100, 1, 1000);
        ingress.pushEntity(1, 1000, entAt(3.0f), oldSource);
        std::deque<InboundEntity> oldDrained;
        ingress.drainEntities(oldDrained);
        const u32 hands[] = { 0, 0, 0, 1, 2 };
        const float pos[] = { 80.0f, 10.0f, 20.0f };
        ingress.pushNpcCensus(1, hands, pos, 1, oldSource);
        SpawnInfoPacket spawn; std::memset(&spawn, 0, sizeof(spawn));
        const SourceCapture otherOwner(2, 7, 20, 50, 1, 1000);
        ingress.pushSpawnInfo(2, spawn, otherOwner);

        ingress.flushOwnerWorld(1);
        SourceCapture current[MAX_PLAYERS];
        ingress.actorSourceSnapshot(current);
        std::deque<InboundNpcCensus> retiredCensus;
        ingress.drainNpcCensus(retiredCensus);
        CHECK("owner retirement invalidates even already-drained entity domain",
              oldDrained.size() == 1 && retiredCensus.empty() &&
              !current[1].valid() && !current[1].sameSource(oldDrained.front().source));
        CHECK("owner retirement preserves another owner's admission domain",
              current[2].sameSource(otherOwner));

        const SourceCapture replacement(1, 7, 11, 1, 0, 2000);
        ingress.pushNpcCensus(1, hands, pos, 1, replacement);
        std::deque<InboundNpcCensus> newDrained;
        ingress.drainNpcCensus(newDrained);
        ingress.actorSourceSnapshot(current);
        CHECK("new incarnation admits fresh census but not retained old local deque",
              newDrained.size() == 1 && oldDrained.size() == 1 &&
              current[1].sameSource(newDrained.front().source) &&
              !current[1].sameSource(oldDrained.front().source) &&
              current[1].sequence == 1 && current[1].epoch == 0);

        ingress.pushEntity(1, 2050, entAt(81.0f), SourceCapture(1, 7, 11, 4, 2, 2050));
        ingress.pushSpawnInfo(1, spawn, SourceCapture(1, 7, 11, 2, 0, 2000));
        ingress.pushNpcCensus(1, hands, pos, 1, SourceCapture(1, 7, 11, 3, 7, 2025));
        ingress.actorSourceSnapshot(current);
        CHECK("same-incarnation older spawn and epoch-advanced census cannot rewind admission",
              current[1].sameSource(replacement) &&
              current[1].sequence == 4 && current[1].epoch == 2 &&
              !current[1].sameSource(oldSource));
        ingress.pushNpcCensus(1, hands, pos, 1, SourceCapture(1, 7, 11, 5, 0, 2100));
        ingress.pushSpawnInfo(1, spawn, SourceCapture(1, 7, 11, 4, 8, 2050));
        ingress.actorSourceSnapshot(current);
        CHECK("newer epoch-zero census advances source without older epoch bump resetting it",
              current[1].sameSource(replacement) &&
              current[1].sequence == 5 && current[1].epoch == 0);
        ingress.pushSpawnInfo(1, spawn, SourceCapture(1, 7, 11, 6, 9, 2150));
        ingress.actorSourceSnapshot(current);
        CHECK("newer spawn source advances same-incarnation admission across epoch bump",
              current[1].sameSource(replacement) &&
              current[1].sequence == 6 && current[1].epoch == 9);

        ingress.flushWorldState();
        ingress.actorSourceSnapshot(current);
        bool allRetired = true;
        for (unsigned int owner = 0; owner < MAX_PLAYERS; ++owner)
            if (current[owner].valid()) allRetired = false;
        std::deque<InboundEntity> entitiesAfter;
        std::deque<InboundNpcCensus> censusAfter;
        std::deque<InboundSpawnInfo> spawnAfter;
        ingress.drainEntities(entitiesAfter);
        ingress.drainNpcCensus(censusAfter);
        ingress.drainSpawnInfos(spawnAfter);
        CHECK("full world flush invalidates every source and queued actor publication",
              allRetired && entitiesAfter.empty() && censusAfter.empty() && spawnAfter.empty() &&
              oldDrained.size() == 1 && newDrained.size() == 1 &&
              !current[1].sameSource(oldDrained.front().source) &&
              !current[1].sameSource(newDrained.front().source));
    }
}

// ---- 11b. flushWorldState() full-coverage contract (Inbound.h) ------------------
// The invXfer_ bug (a world-state queue silently missing from the clear list) is a
// CLASS of bug: every queue Inbound owns must be classified as either WORLD-STATE
// (dropped on the reload/reconnect/disconnect edge) or SESSION-PRESERVING (kept
// because the connection outlives the world swap). This test pushes a sentinel
// into EVERY queue, hits one flush, and asserts the split for all of them, so a
// queue added later without being classified in flushWorldState() fails here.
//
// WHEN YOU ADD A NEW INBOUND QUEUE: add its push here and assert it in the correct
// group. A queue absent from both groups is unverified - that is the bug.
static void testFlushWorldStateContract() {
    std::printf("== flushWorldState full-coverage contract (Inbound.h) ==\n");
    Inbound in;

    // Zeroed payloads - the flush contract is about queue membership, not content.
    EntityState     e;   std::memset(&e,   0, sizeof(e));
    EventPacket     ev;  std::memset(&ev,  0, sizeof(ev));
    u32             cKey[5]; std::memset(cKey, 0, sizeof(cKey));
    WorldDropPacket wdp; std::memset(&wdp, 0, sizeof(wdp));
    WorldPickupPacket wpp; std::memset(&wpp, 0, sizeof(wpp));
    InvXferPacket   xf;  std::memset(&xf,  0, sizeof(xf));
    MedicalPacket   mp;  std::memset(&mp,  0, sizeof(mp));
    TreatmentPacket tp;  std::memset(&tp,  0, sizeof(tp));
    CombatHitPacket chp; std::memset(&chp, 0, sizeof(chp));
    SpeedPacket     sp;  std::memset(&sp,  0, sizeof(sp));
    StatsPacket     stp; std::memset(&stp, 0, sizeof(stp));
    MoneyPacket     mo;  std::memset(&mo,  0, sizeof(mo));
    MoneyDeltaPacket md; std::memset(&md,  0, sizeof(md));
    FactionPacket   fa;  std::memset(&fa,  0, sizeof(fa));
    TimePacket      ti;  std::memset(&ti,  0, sizeof(ti));
    DoorPacket      dp;  std::memset(&dp,  0, sizeof(dp));
    ProdPacket      pr;  std::memset(&pr,  0, sizeof(pr));
    ResearchPacket  rp;  std::memset(&rp,  0, sizeof(rp));
    DeedPacket      de;  std::memset(&de,  0, sizeof(de));
    FixturePacket   fx;  std::memset(&fx,  0, sizeof(fx));
    BuildPlacePacket  bp; std::memset(&bp,  0, sizeof(bp));
    BuildStatePacket  bs; std::memset(&bs,  0, sizeof(bs));
    BuildDoorPacket   bd; std::memset(&bd,  0, sizeof(bd));
    BuildRemovePacket br; std::memset(&br,  0, sizeof(br));
    StealthPacket   sl;  std::memset(&sl,  0, sizeof(sl));
    SpawnReqPacket  sq;  std::memset(&sq,  0, sizeof(sq));
    SpawnInfoPacket si;  std::memset(&si,  0, sizeof(si));
    CamHintPacket   ch;  std::memset(&ch,  0, sizeof(ch));
    CellClaimPacket cc;  std::memset(&cc,  0, sizeof(cc));
    InvXferAckPacket xa; std::memset(&xa,  0, sizeof(xa));
    // Session-preserving payloads.
    SaveReqPacket   srq; std::memset(&srq, 0, sizeof(srq));
    SaveBeginPacket sbg; std::memset(&sbg, 0, sizeof(sbg));
    SaveFileHeader  sfh; std::memset(&sfh, 0, sizeof(sfh)); // pathLen/dataLen = 0
    SaveDoneHeader  sdh; std::memset(&sdh, 0, sizeof(sdh)); // fileCount = 0
    SaveAckPacket   sak; std::memset(&sak, 0, sizeof(sak));
    LoadGoPacket    lg;  std::memset(&lg,  0, sizeof(lg));
    LoadReqPacket   lrq; std::memset(&lrq, 0, sizeof(lrq));
    LoadNackPacket  lnk; std::memset(&lnk, 0, sizeof(lnk));

    // --- Push one sentinel into every WORLD-STATE queue (34).
    in.pushEntity(1, 0, e, testCapture(1, 0));
    in.pushEvent(1, ev);
    in.pushInv(1, 0, cKey, 0, 0);
    in.pushWorldItems(1, 0, 0);
    in.pushWorldRemove(1, 0, 0);
    in.pushWorldClaim(1, 2, 0, 0);
    in.pushNpcCensus(1, 0, 0, 0, testCapture(2, 0));
    in.pushWorldDrop(1, wdp);
    in.pushWorldPickup(1, wpp);
    in.pushInvXfer(1, xf, 0, 0);
    in.pushMedical(1, mp);
    in.pushTreatment(1, tp);
    in.pushCombatHit(1, chp);
    in.pushSpeed(1, sp);
    in.pushStats(1, stp);
    in.pushMoney(1, mo);
    in.pushMoneyDelta(1, md);
    in.pushFaction(1, fa);
    in.pushTime(1, ti);
    in.pushDoor(1, dp);
    in.pushProd(1, pr);
    in.pushResearch(1, rp);
    in.pushDeed(1, de);
    in.pushFixture(1, fx);
    in.pushBuildPlace(1, bp);
    in.pushBuildState(1, bs);
    in.pushBuildDoor(1, bd);
    in.pushBuildRemove(1, br);
    in.pushStealth(1, sl);
    in.pushSpawnReq(1, sq);
    in.pushSpawnInfo(1, si, testCapture(3, 0));
    in.pushCamHint(1, ch);
    in.pushCellClaim(1, cc);
    in.pushInvXferAck(1, xa, 0, 0);

    // --- Push one sentinel into every SESSION-PRESERVING queue (10).
    in.pushConnect(0);
    in.pushLeave(0);
    in.pushSaveReq(1, srq);
    in.pushSaveBegin(1, sbg);
    in.pushSaveFile(1, sfh, "", 0);
    in.pushSaveDone(1, sdh, 0);
    in.pushSaveAck(1, sak);
    in.pushLoadGo(0, lg);
    in.pushLoadReq(1, lrq);
    in.pushLoadNack(1, lnk);

    in.flushWorldState();

    // --- Every WORLD-STATE queue must now be empty.
    #define WS_EMPTY(name, type, drain) do { \
        std::deque<type> out; in.drain(out); \
        CHECK("world-state dropped: " name, out.empty()); } while (0)
    WS_EMPTY("entity",      InboundEntity,      drainEntities);
    WS_EMPTY("event",       InboundEvent,       drainEvents);
    { std::deque<InboundInv> snapshots; std::deque<InboundInvXferAck> verdicts;
      in.drainInventory(snapshots, verdicts);
      CHECK("world-state dropped: inv", snapshots.empty());
      CHECK("world-state dropped: invXferAck", verdicts.empty()); }
    WS_EMPTY("worldItems",  InboundWorldItems,  drainWorldItems);
    WS_EMPTY("worldRemove", InboundWorldRemove, drainWorldRemove);
    WS_EMPTY("worldClaim",  InboundWorldClaim,  drainWorldClaim);
    WS_EMPTY("npcCensus",   InboundNpcCensus,   drainNpcCensus);
    WS_EMPTY("groundGear",  InboundGroundGear,  drainGroundGear);
    WS_EMPTY("invXfer",     InboundInvXfer,     drainInvXfers);
    WS_EMPTY("medical",     InboundMedical,     drainMedical);
    WS_EMPTY("treatment",   InboundTreatment,   drainTreatments);
    WS_EMPTY("combatHit",   InboundCombatHit,   drainCombatHits);
    WS_EMPTY("speed",       InboundSpeed,       drainSpeed);
    WS_EMPTY("stats",       InboundStats,       drainStats);
    WS_EMPTY("money",       InboundMoney,       drainMoney);
    WS_EMPTY("moneyDelta",  InboundMoneyDelta,  drainMoneyDeltas);
    WS_EMPTY("faction",     InboundFaction,     drainFaction);
    WS_EMPTY("time",        InboundTime,        drainTime);
    WS_EMPTY("door",        InboundDoor,        drainDoor);
    WS_EMPTY("prod",        InboundProd,        drainProd);
    WS_EMPTY("research",    InboundResearch,    drainResearch);
    WS_EMPTY("deed",        InboundDeed,        drainDeed);
    WS_EMPTY("fixture",     InboundFixture,     drainFixture);
    WS_EMPTY("buildPlace",  InboundBuildPlace,  drainBuildPlace);
    WS_EMPTY("buildState",  InboundBuildState,  drainBuildState);
    WS_EMPTY("buildDoor",   InboundBuildDoor,   drainBuildDoor);
    WS_EMPTY("buildRemove", InboundBuildRemove, drainBuildRemove);
    WS_EMPTY("stealth",     InboundStealth,     drainStealth);
    WS_EMPTY("spawnReq",    InboundSpawnReq,    drainSpawnReqs);
    WS_EMPTY("spawnInfo",   InboundSpawnInfo,   drainSpawnInfos);
    WS_EMPTY("camHint",     InboundCamHint,     drainCamHints);
    WS_EMPTY("cellClaim",   InboundCellClaim,   drainCellClaims);
    #undef WS_EMPTY

    // --- Every SESSION-PRESERVING queue must still hold its sentinel.
    #define SP_KEPT(name, type, drain) do { \
        std::deque<type> out; in.drain(out); \
        CHECK("session-preserving kept: " name, out.size() == 1); } while (0)
    { std::deque<u32> out; in.drainConnects(out);
      CHECK("session-preserving kept: connect", out.size() == 1); }
    { std::deque<u32> out; in.drainLeaves(out);
      CHECK("session-preserving kept: leave", out.size() == 1); }
    SP_KEPT("saveReq",   InboundSaveReq,   drainSaveReqs);
    { std::deque<InboundSaveBegin> begins;
      std::deque<InboundSaveFile> files;
      std::deque<InboundSaveDone> dones;
      in.drainSaveTransfer(begins, files, dones);
      CHECK("session-preserving kept: save transfer",
            begins.size() == 1 && files.size() == 1 && dones.size() == 1); }
    SP_KEPT("saveAck",   InboundSaveAck,   drainSaveAcks);
    SP_KEPT("loadGo",    InboundLoadGo,    drainLoadGos);
    SP_KEPT("loadReq",   InboundLoadReq,   drainLoadReqs);
    SP_KEPT("loadNack",  InboundLoadNack,  drainLoadNacks);
    #undef SP_KEPT
}


// ---- ObjectHand: dual-layout unification contract (Phase 5b) ----------------
// Locks the ONE typed identity's two legacy array orders so a future edit can't
// silently reorder a field (the exact "dual hand[5] layout" desync footgun).
static void testObjectHandLayout() {
    std::printf("\n== ObjectHand layout (Phase 5b) ==\n");
    ObjectHand h;
    h.type = 11; h.container = 22; h.containerSerial = 33; h.index = 44; h.serial = 55;

    // OBJECT order  = {type, container, containerSerial, index, serial}
    u32 obj[5];
    h.toObjOrder(obj);
    CHECK("objOrder[0]=type",            obj[0] == 11);
    CHECK("objOrder[1]=container",       obj[1] == 22);
    CHECK("objOrder[2]=containerSerial", obj[2] == 33);
    CHECK("objOrder[3]=index",           obj[3] == 44);
    CHECK("objOrder[4]=serial",          obj[4] == 55);

    // CHAR-KEY order = {index, serial, type, container, containerSerial}
    u32 ck[5];
    h.toCharKey(ck);
    CHECK("charKey[0]=index",           ck[0] == 44);
    CHECK("charKey[1]=serial",          ck[1] == 55);
    CHECK("charKey[2]=type",            ck[2] == 11);
    CHECK("charKey[3]=container",       ck[3] == 22);
    CHECK("charKey[4]=containerSerial", ck[4] == 33);

    // The two legacy orders are genuinely different layouts (the footgun itself).
    CHECK("obj order != char-key order", std::memcmp(obj, ck, sizeof(obj)) != 0);

    // Round-trips: from*(to*(h)) == h for both orders.
    CHECK("fromObjOrder round-trips",  ObjectHand::fromObjOrder(obj).equals(h));
    CHECK("fromCharKey round-trips",   ObjectHand::fromCharKey(ck).equals(h));

    // Cross-order remap through the POD reproduces the manual [3][4][0][1][2]
    // char-key remap of an object-order array (the exact call-site footgun).
    u32 remap[5];
    ObjectHand::fromObjOrder(obj).toCharKey(remap);
    CHECK("obj->charkey remap [0]=obj[3]", remap[0] == obj[3]);
    CHECK("obj->charkey remap [1]=obj[4]", remap[1] == obj[4]);
    CHECK("obj->charkey remap [2]=obj[0]", remap[2] == obj[0]);
    CHECK("obj->charkey remap [3]=obj[1]", remap[3] == obj[1]);
    CHECK("obj->charkey remap [4]=obj[2]", remap[4] == obj[2]);

    // EntityState's named hand fields ARE object order: an ObjectHand built from
    // them must serialize to the same object-order array.
    EntityState e;
    std::memset(&e, 0, sizeof(e));
    e.hType = 11; e.hContainer = 22; e.hContainerSerial = 33; e.hIndex = 44; e.hSerial = 55;
    ObjectHand eh;
    eh.type = e.hType; eh.container = e.hContainer; eh.containerSerial = e.hContainerSerial;
    eh.index = e.hIndex; eh.serial = e.hSerial;
    CHECK("EntityState hand == object order", eh.equals(h));

    // resolvable(): the engine's null handle is all-zero; a non-zero index or
    // serial names a live object, type/container alone never do.
    ObjectHand z; z.type = z.container = z.containerSerial = z.index = z.serial = 0;
    CHECK("all-zero hand not resolvable",       !z.resolvable());
    ObjectHand idxOnly = z; idxOnly.index = 1;
    CHECK("index-only hand resolvable",          idxOnly.resolvable());
    ObjectHand serOnly = z; serOnly.serial = 1;
    CHECK("serial-only hand resolvable",         serOnly.resolvable());
    ObjectHand tcOnly = z; tcOnly.type = 7; tcOnly.container = 9;
    CHECK("type/container-only NOT resolvable", !tcOnly.resolvable());

    // equals() is field-sensitive on every one of the five fields.
    ObjectHand d;
    d = h; d.type++;            CHECK("equals detects type diff",      !d.equals(h));
    d = h; d.container++;       CHECK("equals detects container diff", !d.equals(h));
    d = h; d.containerSerial++; CHECK("equals detects cser diff",      !d.equals(h));
    d = h; d.index++;           CHECK("equals detects index diff",     !d.equals(h));
    d = h; d.serial++;          CHECK("equals detects serial diff",    !d.equals(h));
}

// ---- Engine fault throttle contract (Phase 5c) ------------------------------
// Locks the pure throttle decision that gates the "[engine] FAULT" oracle line:
// always emit the first hit, then at most once per interval, tolerating the
// wall-clock midnight wrap by erring toward an extra emit (never silent forever).
static void testEngineFaults() {
    std::printf("\n== engine fault throttle (Phase 5c) ==\n");
    using coop::engine::faultShouldLog;
    using coop::engine::FAULT_OP_COUNT;
    using coop::engine::FAULT_RESOLVE_CHAR;
    using coop::engine::FAULT_RESOLVE_OBJECT;

    CHECK("FAULT_OP_COUNT > 0",   (int)FAULT_OP_COUNT > 0);
    CHECK("resolve ops ordered",  FAULT_RESOLVE_CHAR == 0 && FAULT_RESOLVE_OBJECT == 1);

    unsigned long last = 0;
    CHECK("first hit logs",             faultShouldLog(1, 5000, &last, 1000));
    CHECK("first hit stamps lastMs",    last == 5000);
    CHECK("hit within interval quiet",  !faultShouldLog(2, 5500, &last, 1000));
    CHECK("lastMs unchanged in quiet",  last == 5000);
    CHECK("hit at interval logs",       faultShouldLog(3, 6000, &last, 1000));
    CHECK("lastMs advanced",            last == 6000);
    CHECK("just-before-boundary quiet", !faultShouldLog(4, 6999, &last, 1000));

    // Midnight wrap of wallClockMs: unsigned delta stays huge -> emit (never
    // permanently suppress across the wrap).
    unsigned long wrapLast = 86399000UL;
    CHECK("wrap boundary logs", faultShouldLog(5, 1000, &wrapLast, 1000));

    // Null lastMs (defensive): only the very first hit logs.
    CHECK("null lastMs first logs",  faultShouldLog(1, 0, 0, 1000));
    CHECK("null lastMs later quiet", !faultShouldLog(2, 0, 0, 1000));
}

static void testEngineCaps() {
    std::printf("\n== engine capability registry (Phase 5d) ==\n");
    using namespace coop::engine;

    // capName tokens are the oracle contract: stable, in enum order, guarded.
    CHECK("CAP_COUNT > 0",          (int)CAP_COUNT > 0);
    CHECK("cap core is hand",       std::strcmp(capName(CAP_HAND_RESOLVE), "hand_resolve") == 0);
    CHECK("cap saveload token",     std::strcmp(capName(CAP_SAVELOAD), "saveload") == 0);
    CHECK("cap faction token",      std::strcmp(capName(CAP_FACTION), "faction") == 0);
    CHECK("cap out-of-range low",   std::strcmp(capName((Capability)-1), "unknown") == 0);
    CHECK("cap out-of-range high",  std::strcmp(capName(CAP_COUNT), "unknown") == 0);

    // Synthetic resolved slots: two caps, one with a redundant required row.
    void* pA = (void*)1;  // saveload row 1
    void* pB = (void*)1;  // saveload row 2
    void* pH = (void*)1;  // hand_resolve (core)
    void* pF = (void*)1;  // faction (unrelated)
    const CapRow rows[] = {
        { &pA, "SaveManager::get",  CAP_SAVELOAD,     true },
        { &pB, "SaveManager::load", CAP_SAVELOAD,     true },
        { &pH, "hand::getCharacter",CAP_HAND_RESOLVE, true },
        { &pF, "FactionRelations",  CAP_FACTION,      true }
    };
    const int n = (int)(sizeof(rows) / sizeof(rows[0]));
    bool avail[CAP_COUNT];

    // (1) Everything resolved -> the three exercised caps are available; every
    // untouched cap (no rows) stays fail-closed false; core is OK.
    capEvaluate(rows, n, avail);
    CHECK("all-resolved saveload on",   avail[CAP_SAVELOAD]);
    CHECK("all-resolved hand on",       avail[CAP_HAND_RESOLVE]);
    CHECK("all-resolved faction on",    avail[CAP_FACTION]);
    CHECK("untouched cap fail-closed",  !avail[CAP_DOOR]);
    CHECK("core ok when hand resolved", capCoreOk(avail));

    // (2) One of saveload's two required rows drops -> the WHOLE cap fails, but
    // the other caps are untouched (no cross-contamination).
    pB = 0;
    capEvaluate(rows, n, avail);
    CHECK("partial-miss fails cap",     !avail[CAP_SAVELOAD]);
    CHECK("sibling cap unaffected",     avail[CAP_HAND_RESOLVE]);
    CHECK("unrelated cap unaffected",   avail[CAP_FACTION]);
    pB = (void*)1;

    // (3) Core hand-resolve missing -> capCoreOk trips (unsupported image),
    // while an unrelated cap can still be up.
    pH = 0;
    capEvaluate(rows, n, avail);
    CHECK("core down when hand missing", !capCoreOk(avail));
    CHECK("hand cap off",                !avail[CAP_HAND_RESOLVE]);
    CHECK("faction still up",            avail[CAP_FACTION]);
    pH = (void*)1;

    // (4) capRowResolved: null slot and null pointer both read as unresolved.
    void* live = (void*)1;
    void* dead = 0;
    CapRow rLive = { &live, "x", CAP_SAVELOAD, true };
    CapRow rDead = { &dead, "y", CAP_SAVELOAD, true };
    CapRow rNoSlot = { 0, "z", CAP_SAVELOAD, true };
    CHECK("row resolved (live ptr)",  capRowResolved(rLive));
    CHECK("row unresolved (null ptr)", !capRowResolved(rDead));
    CHECK("row unresolved (no slot)",  !capRowResolved(rNoSlot));
}

// Phase 6: the shared change-gated send/accept policy (ChangeGate.h). This
// locks the exact decisions the money + door channels used to inline by hand,
// so a future consolidation can't silently drift the wire cadence.
static void testChangeGate() {
    std::printf("\n== change-gate policy (Phase 6) ==\n");
    using namespace coop::sync;

    // --- gateSampleDue: first pass always samples, then once per sampleMs. ----
    CHECK("sample due first pass",      gateSampleDue(50000, 0, 1000));
    CHECK("sample not due within win", !gateSampleDue(50500, 50000, 1000));
    CHECK("sample due at interval",     gateSampleDue(51000, 50000, 1000));
    CHECK("sample due past interval",   gateSampleDue(52000, 50000, 1000));

    // --- gateSeqAccept: monotonic per-sender, first sight always accepted. ---
    CHECK("seq accept first sight",   gateSeqAccept(0, 1));
    CHECK("seq accept first sight hi",gateSeqAccept(0, 999));
    CHECK("seq accept newer",         gateSeqAccept(5, 6));
    CHECK("seq drop equal",          !gateSeqAccept(5, 5));
    CHECK("seq drop older",          !gateSeqAccept(5, 4));

    // --- gateShouldSend, MONEY flavor (minSend=1000, resend=5000, unsent=1) ---
    // A never-sent row streams once even unchanged (no silent seed).
    CHECK("money unsent unchanged sends",
          gateShouldSend(false, 90000, 0, 1000, 5000, true));
    // A change always crosses (row sent long ago, past the throttle).
    CHECK("money change sends",
          gateShouldSend(true, 90000, 80000, 1000, 5000, true));
    // ...but not within the min-send throttle window after a send.
    CHECK("money change throttled",
          !gateShouldSend(true, 80500, 80000, 1000, 5000, true));
    // Unchanged + sent recently (past throttle, before resend) holds.
    CHECK("money unchanged holds pre-resend",
          !gateShouldSend(false, 82000, 80000, 1000, 5000, true));
    // Unchanged + resend window elapsed -> safety resend.
    CHECK("money unchanged resends",
          gateShouldSend(false, 86000, 80000, 1000, 5000, true));

    // --- gateShouldSend, DOOR flavor (minSend=0, resend=10000, unsent=0) -----
    // A silently-seeded, never-sent, unchanged row HOLDS (no first-sight send).
    CHECK("door unsent unchanged holds",
          !gateShouldSend(false, 90000, 0, 0, 10000, false));
    // A real change crosses immediately (no throttle).
    CHECK("door change sends",
          gateShouldSend(true, 90000, 0, 0, 10000, false));
    // Unchanged, sent within resend window -> hold.
    CHECK("door unchanged holds pre-resend",
          !gateShouldSend(false, 85000, 80000, 0, 10000, false));
    // Unchanged, resend window elapsed -> safety resend.
    CHECK("door unchanged resends",
          gateShouldSend(false, 90000, 80000, 0, 10000, false));
    // A change sent 1ms ago still crosses under a zero throttle.
    CHECK("door change no throttle",
          gateShouldSend(true, 80001, 80000, 0, 10000, false));
}

int main() {
    std::printf("prototest: KenshiCoop wire/hash/interp unit layer (protocol v%u)\n",
                (unsigned)PROTOCOL_VERSION);
    testSizes();
    testObjectHandLayout();
    testEngineFaults();
    testEngineCaps();
    testChangeGate();
    testWireReaderBounds();
    testFraming();
    testSaveCrc();
    testFolderFingerprint();
    testSaveXferRoundTrip();
    testContentHash();
    testInterp();
    testOwnRanks();
    testSteamIdParse();
    testUdpEndpointParse();
    testPlayerNickParse();
    testUiPresentation();
    testWorkPoseMatch();
    testTaskClear();
    testDeathRekey();
    testInboundLifecycle();
    testFlushWorldStateContract();
    CHECK("procedural region snapshot regression group", testProceduralWorldState()==0);
    CHECK("assembled inventory snapshot regression group", testInventorySnapshots()==0);
    CHECK("authoritative inventory transaction regression group", testInventoryTransactionRules()==0);
    CHECK("durable lock authority regression group", testLockAuthority()==0);

    std::printf("\nprototest: %d/%d checks passed%s\n",
                g_total - g_failed, g_total, g_failed ? " - FAIL" : " - PASS");
    return g_failed;
}

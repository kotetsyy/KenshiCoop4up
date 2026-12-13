// Scenario - deterministic, log-emitting test scripts driven from the tick hook.
//
// A scenario runs on BOTH clients (it branches on ctx.isHost). The authoritative
// side emits "SCENARIO MEMBER hand=.. pos=.." lines; the observing side emits
// "SCENARIO RECV hand=.. pos=.." lines. The PowerShell runner cross-checks
// MEMBER vs RECV positions per hand within a tolerance, in addition to requiring
// "SCENARIO RESULT PASS" from each client. Keep these schema strings stable -
// run_test.ps1 parses them.

#ifndef KENSHICOOP_SCENARIO_H
#define KENSHICOOP_SCENARIO_H

#include <string>
#include "../../netproto/Wire.h"

class GameWorld;

namespace coop {
namespace engine { struct ScenarioItemWitness; }
struct ProceduralBedBinding;
struct EnvironmentGroupDescriptor;
struct EnvironmentItemPacket;
struct EnvironmentItemObject;


struct ScenarioContext {
    GameWorld*    gw;
    bool          isHost;
    u32           localId;
    u64           worldToken;
    u32           loadId;
    unsigned long elapsedMs; // since onStart
    unsigned long scenarioStartTick; // authoritative GetTickCount origin; not recomputed after tick work
    unsigned int  tick;      // scenario tick counter
    // Generation-scoped witness that a peer owned-entity batch was received.
    // This latch alone does not prove current connection or completed loading.
    bool          peerReady;
    bool          gameplayLive; // current safe native world, not an ever-live latch
    // Current host-issued load has reached safe native gameplay, even while
    // procedural reconciliation is pending. Never a READY/admission witness.
    bool          hostLoadNativeLive;
    // Current admitted transport membership and completed host-issued load,
    // independent of native gameplay and transient regional reconciliation.
    // This permits scalar-only streaming waits, NEVER native access.
    bool          pairedSessionReady;
    // Current accepted membership, completed host-issued load and full native
    // procedural reconciliation (plus environment readiness when enabled).
    bool          pairedWorldReady;
    // assault_mint: describes the MINTED proxy nearest the body at refHand -
    // outLocal[5] is the hand that resolves on THIS client (what an order needs),
    // outCanon[5] the peer's key it is streamed by, outDist the planar distance.
    // Only the replicator's proxy table can answer this, and a scenario must not
    // reach into the replicator, so Plugin.cpp supplies the adapter (0 when
    // unavailable - always check).
    bool        (*pickMintedProxy)(const unsigned int refHand[5],
                                   unsigned int outLocal[5],
                                   unsigned int outCanon[5], float* outDist);
    bool        (*queryItemWitness)(GameWorld*, unsigned int channel,
                                    const char* sid, unsigned int type,
                                    const unsigned int sourceHand[5],
                                    engine::ScenarioItemWitness* out);
    bool        (*queryProceduralBed)(const unsigned int localHand[5], ProceduralBedBinding*);
    bool        (*queryProceduralRegion)(i32 x, i32 z, ProceduralBedBinding*);
    bool        (*queryEnvironmentRegion)(i32,i32,u32*,u32*,unsigned*);
    bool        (*queryEnvironmentItem)(const unsigned int[5],u64*,u32*,u32*);
    bool        (*queryEnvironmentGroup)(const EnvironmentGroupDescriptor&,u64*,u32*,u32*);
    bool        (*queryEnvironmentScope)(i32,i32,u64*,u32*,u32*);
    // Read-only HOST-catalogue transition evidence, never actor/READY authority.
    // Separate selected HOST object and exact old-hand pending/completed native
    // witnesses; the ENV_END control object's zero bytes keep their normal meaning.
    bool        (*queryEnvironmentPickupHandoff)(const InvXferPacket&,const unsigned int[5],
                                                EnvironmentItemPacket&,EnvironmentItemObject&,bool&,bool&);
    // Read-only HOST native consumption before publication. Positive evidence
    // returns the exact retained request; no target catalogue or READY is made.
    bool        (*queryEnvironmentHostNativePickup)(const InvXferPacket&,const unsigned int[5],InvXferPacket&);
    bool        (*queryClaimedActor)(const unsigned int[5],u32*,unsigned int[5]);
    bool        (*queryInventoryRoot)(const unsigned int local[5],unsigned int canonical[5]);
    // Physical body identity remains valid while merchant stock is settling.
    // Adapter verifies this exact current native world/load on every query.
    bool        (*queryBodyBinding)(GameWorld*,u64 world,u32 load,
                                    const unsigned int local[5],unsigned int canonical[5]);
    // Nominal LWW speed and the effective rate last applied to this native world.
    bool        (*querySpeedConsensus)(GameWorld*,u64 world,u32 load,
                                       float* consensus,float* lastApplied,bool* consensusPaused);
    // Harness-only adapter to the real UI disconnect/connect lifecycle.
    bool        (*reconnectSession)();
};

class Scenario {
public:
    virtual ~Scenario() {}
    virtual const char* name() const = 0;
    // Called EVERY safe native tick between local gameplay start and arming.
    // Scenarios that must capture a subject while the freshly-loaded world is
    // still in its baked pose (the craft worker at the prop, the duelists at
    // their spawn) PIN it on the first call and HOLD it on subsequent calls -
    // the arming wait (a join-load, ~10-20 s) is long enough for faction AI to
    // walk an unpinned subject away from where the save baked it. ctx.elapsedMs
    // here is time since gameplay start (NOT the armed scenario clock).
    virtual void onGameplay(const ScenarioContext&) {}
    // Default preserves peer-witness OR timeout admission for solo diagnostics.
    // Opted-in cases require pairedWorldReady AND their current fixture check;
    // the arm timeout (including zero) is a failure deadline, never permission.
    virtual bool requiresPairedWorld() const { return false; }
    virtual bool readyToStart(const ScenarioContext&) { return true; }
    // Terminal admission rejection; must not dereference native world pointers.
    virtual void onAdmissionFailed(const ScenarioContext&) {}
    // Called ONCE after admission, before the engine tick. ctx.elapsedMs starts
    // here. onGameplay remains separate pre-transfer fixture preparation.
    virtual void onStart(const ScenarioContext& ctx) = 0;
    // Returns true when the scenario is complete (caller logs RESULT then holds).
    virtual bool onTick(const ScenarioContext& ctx) = 0;
    virtual bool passed() const = 0;
    // Post-verdict capture/peer-observation lifetime, not an admission allowance.
    virtual unsigned long completionHoldMs() const { return 4000; }
};

// Build the scenario named 'name', or 0 if unknown.
Scenario* makeScenario(const std::string& name);

} // namespace coop

#endif // KENSHICOOP_SCENARIO_H

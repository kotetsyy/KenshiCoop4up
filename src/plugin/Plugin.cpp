// Plugin - RE_Kenshi / KenshiLib plugin entry point (clean rebuild).
//
// Responsibilities (kept deliberately thin - everything substantive lives in the
// core/, net/, game/, sync/ modules):
//   * startPlugin(): read config, open the log, install the main-loop + title
//     hooks, start networking.
//   * mainLoop_hook(): the single main-thread safe point. Detects "gameplay
//     live", drains net events, drives per-stage sync, and (in test mode)
//     self-exits after the configured duration.
//   * titleUpdate_hook(): auto-loads the configured save once the menu settles.
//
// Native transport ownership is NetLink's; gameplay/save/load stages stay on MAIN.

#define BOOST_ALL_NO_LIB 1
#define BOOST_ERROR_CODE_HEADER_ONLY 1
#define BOOST_SYSTEM_NO_DEPRECATED 1

#include <Debug.h>                  // DebugLog / ErrorLog
#include <core/Functions.h>         // KenshiLib::AddHook / GetRealAddress / SUCCESS
#include <kenshi/GameWorld.h>       // GameWorld (main-loop hook signature)
#include <kenshi/gui/TitleScreen.h> // TitleScreen::_NV_update (auto-load trigger)

#include <windows.h>
#include <cstdio>
#include <string>
#include <deque>

#include "CoopLog.h"
#include "core/Config.h"
#include "core/CrashDump.h"
#include "core/OwnRanks.h"
#include "core/Inbound.h"
#include "core/PlayerNick.h"
#include "core/UdpEndpoint.h"
#include "core/UiModule.h"      // optional KenshiCoopUI.dll: F2 panel + banner
#include "net/NetLink.h"
#include "net/SteamInvite.h"
#include "net/Updater.h"
#include "net/RuntimeImages.h"
#include "game/Engine.h"
#include "game/EngineScenario.h" // Phase 5a: auto-bake scene builders
#include "sync/Replicator.h"
#include "sync/SaveXfer.h"
#include "sync/ProceduralWorldSync.h"
#include "sync/EnvironmentItemsSync.h"
#include "game/InventoryTransactionBridge.h"
#include "game/EngineEnvironmentItems.h"
#ifdef KENSHICOOP_HARNESS
#include "test/Scenario.h" // scenario runner: Harness/Debug builds only (Phase 1)
#include "game/EngineProbe.h"
#include "game/NativeWorldItemCensus.h"
#include "game/NativeEnvironmentRootState.h"
#include <kenshi/SaveManager.h>
#include <kenshi/GameData.h>
#include <kenshi/Globals.h>
#include <kenshi/gui/ForgottenGUI.h>
#include <ogre/OgreFastArray.h>
#include <ogre/OgreRoot.h>
#include <ogre/OgreFrameStats.h>
#include <kenshi/gui/NewGameWindow.h>
#include <kenshi/gui/MessageBoxManager.h>
#include <mygui/MyGUI_Gui.h>
#include <mygui/MyGUI_Button.h>
#endif

namespace {

// PluginHost (Phase 3): composition root owning the four long-lived subsystem
// singletons as one cohesive object instead of four loose globals. The g_cfg /
// g_net / g_inbound / g_repl names remain as references INTO the host so every
// existing call site is unchanged; later phases thread the host explicitly and
// fold the session-state globals in behind a SessionController.
struct PluginHost {
    coop::Config     cfg;
    coop::NetLink    net;
    coop::Inbound    inbound;
    coop::Replicator repl;
    coop::ProceduralWorldSync procedural;
    coop::EnvironmentItemsSync environment;
};
PluginHost g_host;

coop::Config&     g_cfg     = g_host.cfg;
coop::NetLink&    g_net     = g_host.net;
coop::Inbound&    g_inbound = g_host.inbound;
coop::Replicator& g_repl    = g_host.repl;
coop::ProceduralWorldSync& g_procedural = g_host.procedural;
coop::EnvironmentItemsSync& g_environment = g_host.environment;
bool environmentItemsEnabled() {
    return g_cfg.environmentItems;
}
bool coopEncodeEnvironmentActor(const unsigned int local[5],coop::u32* owner,unsigned int wire[5]) {
    return g_repl.encodeEnvironmentActorAnchor(local,owner,wire);
}
bool coopResolveEnvironmentActor(const coop::EnvironmentAnchor& anchor,unsigned int local[5]) {
    return g_repl.resolveEnvironmentActorAnchor(anchor,local);
}
coop::u32        g_tick = 0;

#ifdef KENSHICOOP_HARNESS
static bool proceduralQueueDiagnosticEnabled();
enum FrameCostStage {
    FRAME_COST_native, FRAME_COST_procedural, FRAME_COST_envBindings,
    FRAME_COST_envUpdate, FRAME_COST_envPickup,
    FRAME_COST_targets, FRAME_COST_inventory, FRAME_COST_worldItems,
    FRAME_COST_authority, FRAME_COST_COUNT
};
struct FrameCost {
    unsigned long calls;
    LONGLONG total, maximum;
};
static FrameCost frameCosts[FRAME_COST_COUNT]={};
static LONGLONG frameCostNow() {
    if (!proceduralQueueDiagnosticEnabled()) return 0;
    LARGE_INTEGER now;
    return QueryPerformanceCounter(&now) ? now.QuadPart : 0;
}
static void recordFrameCost(FrameCostStage stage,LONGLONG start) {
    if (!start) return;
    const LONGLONG end=frameCostNow();
    if (end<start) return;
    FrameCost& cost=frameCosts[stage];
    const LONGLONG elapsed=end-start;
    ++cost.calls;cost.total+=elapsed;
    if (elapsed>cost.maximum) cost.maximum=elapsed;
}
// Accumulate every call, not one sampled frame: a 1Hz sample can miss or
// alias a 250ms ENV scan. Values are inclusive wall time, never render FPS.
static bool readRenderFrameTimes(float& lastMs,float& averageMs) {
    __try {
        const Ogre::Root* root=Ogre::Root::getSingletonPtr();
        const Ogre::FrameStats* stats=root ? root->getFrameStats() : 0;
        if (!stats) return false;
        lastMs=stats->getLastTime();averageMs=stats->getAvgTime();
        return lastMs>0 && lastMs<60000 && averageMs>0 && averageMs<60000;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static void flushFrameCosts(bool live,coop::u64 world,coop::u32 load) {
    if (!proceduralQueueDiagnosticEnabled()) return;
    static LARGE_INTEGER frequency={0};
    static LONGLONG begin=0;
    static coop::u64 previousWorld=0;
    static coop::u32 previousLoad=0,previousOwner=0;
    static unsigned long loops=0;
    if (!frequency.QuadPart &&
        (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart<=0)) return;
    const LONGLONG now=frameCostNow();
    const coop::u32 owner=g_net.localId();
    if (!now || !live || !world || !load || !begin ||
        world!=previousWorld || load!=previousLoad || owner!=previousOwner) {
        memset(frameCosts,0,sizeof(frameCosts));loops=0;
        begin=live && world && load ? now : 0;
        previousWorld=world;previousLoad=load;previousOwner=owner;
        return;
    }
    ++loops;
    const double windowMs=(double)(now-begin)*1000.0/(double)frequency.QuadPart;
    if (windowMs<1000.0) return;
    static const char* names[FRAME_COST_COUNT]={
        "native","procedural","envBindings","envUpdate","envPickup",
        "targets","inventory","worldItems","authority"
    };
    char line[1024];
    float lastMs=0,averageMs=0;
    const bool renderAvailable=readRenderFrameTimes(lastMs,averageMs);
    int used=_snprintf(line,sizeof(line)-1,
        "[frame-cost] owner=%u load=%u loops=%lu wallWindowMs=%.1f "
        "unit=us format=calls/total/max renderSource=ogre_frame_stats "
        "renderAvailable=%u renderLastMs=%.3f renderAvgMs=%.3f renderAvgFps=%.2f",
        owner,load,loops,windowMs,renderAvailable?1:0,lastMs,averageMs,
        renderAvailable?1000.0f/averageMs:0);
    for (unsigned i=0;i<FRAME_COST_COUNT && used>0 && used<(int)sizeof(line)-1;++i) {
        const FrameCost& cost=frameCosts[i];
        const int n=_snprintf(line+used,sizeof(line)-1-used," %s=%lu/%.1f/%.1f",
            names[i],cost.calls,(double)cost.total*1000000.0/(double)frequency.QuadPart,
            (double)cost.maximum*1000000.0/(double)frequency.QuadPart);
        if (n<0) break;
        used+=n;
    }
    line[sizeof(line)-1]=0;coop::logLine(line);
    memset(frameCosts,0,sizeof(frameCosts));loops=0;begin=frameCostNow();
}
#define COOP_COST_BEGIN(stage) const LONGLONG costBegin_##stage=frameCostNow()
#define COOP_COST_END(stage) recordFrameCost(FRAME_COST_##stage,costBegin_##stage)
#else
#define COOP_COST_BEGIN(stage) ((void)0)
#define COOP_COST_END(stage) ((void)0)
#endif

// Last GameWorld seen by the main-loop hook. The F2-panel commands
// (connect/disconnect) run without a GameWorld argument, but the world is live
// when the user hits Connect/Disconnect, so we despawn our minted proxies
// (NPC + world-item, Phase 3) through this cached pointer to avoid leaking
// duplicate bodies into the save. Only touched on the main thread.
GameWorld*       g_lastGw = 0;

// Cross-owner trade veto owner classifier (engine InvOwnerClassFn): forwards a
// save-stable owner hand to the Replicator's squad-ownership sets. Free function
// so the engine layer (which must not know about the Replicator) can call it.
static int coopInvOwnerClass(const unsigned int h[5]) {
    return g_repl.ownerClassForHand(h);
}

static bool coopInvAuthority(const unsigned int h[5]) {
    return !g_net.isRunning() || !g_cfg.xferSync || g_repl.ownsInventoryLocalHand(h);
}

// assault_mint's victim query (ScenarioContext::pickMintedProxy). Same shape and
// same reason as the classifier above: the scenario layer must not know about the
// Replicator, and only the Replicator knows which local bodies are mints.
static bool coopScenarioPickMintedProxy(const unsigned int refHand[5],
                                        unsigned int outLocal[5],
                                        unsigned int outCanon[5],
                                        float* outDist) {
    if (!g_lastGw) return false;
    return g_repl.pickMintedProxyNear(g_lastGw, refHand, outLocal, outCanon, outDist);
}

#ifdef KENSHICOOP_HARNESS
static bool coopScenarioQueryItemWitness(GameWorld* gw, unsigned int channel,
                                         const char* sid, unsigned int type,
                                         const unsigned int sourceHand[5],
                                         coop::engine::ScenarioItemWitness* out) {
    return g_repl.queryScenarioItemWitness(gw, channel, sid, type, sourceHand, out);
}

static bool coopScenarioQueryProceduralBed(const unsigned int h[5], coop::ProceduralBedBinding* out) {
    return g_procedural.queryBed(g_lastGw,h,out);
}
static bool coopScenarioQueryProceduralRegion(coop::i32 x,coop::i32 z,coop::ProceduralBedBinding* out) {
    return g_procedural.queryRegion(g_lastGw,x,z,out);
}
static bool coopScenarioQueryEnvironmentRegion(coop::i32 x,coop::i32 z,coop::u32* epoch,coop::u32* digest,unsigned* count) {
    return environmentItemsEnabled() && g_environment.queryRegion(x,z,epoch,digest,count);
}
static bool coopScenarioQueryEnvironmentItem(const unsigned int local[5],coop::u64* id,coop::u32* epoch,coop::u32* digest) {
    return environmentItemsEnabled() && g_environment.queryItem(local,id,epoch,digest);
}
static bool coopScenarioQueryEnvironmentGroup(const coop::EnvironmentGroupDescriptor& source,
    coop::u64* id,coop::u32* epoch,coop::u32* digest) {
    return environmentItemsEnabled() && g_environment.queryGroup(source,id,epoch,digest);
}
static bool coopScenarioQueryEnvironmentScope(coop::i32 x,coop::i32 z,coop::u64* world,coop::u32* load,coop::u32* scope) {
    return environmentItemsEnabled() && g_environment.queryScope(x,z,world,load,scope);
}
static bool coopScenarioQueryEnvironmentPickupHandoff(const coop::InvXferPacket& expected,
    const unsigned int expectedOldHand[5],coop::EnvironmentItemPacket& target,
    coop::EnvironmentItemObject& desired,bool& nativeOperationPending,bool& nativeOperationComplete) {
    return environmentItemsEnabled() &&
        g_environment.observePickupHandoff(expected,expectedOldHand,target,desired,nativeOperationPending,nativeOperationComplete);
}
static bool coopScenarioQueryEnvironmentHostNativePickup(const coop::InvXferPacket&,
    const unsigned int oldChildHand[5],coop::InvXferPacket& admitted);
static bool coopScenarioQueryClaimedActor(const unsigned int local[5],coop::u32* owner,unsigned int canonical[5]) {
    return g_inbound.sawRemoteEntity() && g_repl.queryClaimedActor(local,owner,canonical);
}
static bool coopScenarioQueryInventoryRoot(const unsigned int local[5],unsigned int canonical[5]) {
    return g_inbound.sawRemoteEntity() && g_repl.queryScenarioInventoryRoot(g_lastGw,local,canonical);
}
static bool coopScenarioQueryBodyBinding(GameWorld*,coop::u64 world,coop::u32 load,
    const unsigned int local[5],unsigned int canonical[5]);
static bool coopScenarioQuerySpeedConsensus(GameWorld*,coop::u64 world,coop::u32 load,
    float* consensus,float* lastApplied,bool* consensusPaused);
static bool coopScenarioReconnectSession();
#endif

// SessionController (Phase 3): the mutable per-session lifecycle state that used
// to live as ~18 loose file globals - peer presence, the gameplay-start edge,
// the title auto-load gate, and the coordinated save/load (protocol 31/32)
// coordination counters + latches. Grouping them behind one object makes the
// session boundary explicit and gives the reset helpers (sessionResetForUi /
// sessionResetForWorldReload) a single, named place to clear. As with
// PluginHost, the historical g_* names remain as references INTO the controller
// so every call site is unchanged (zero churn). C++03: defaults are set in the
// constructor (no in-class member initializers).
struct SessionController {
    bool         gameStarted;      // gameplay has been live at least once
    DWORD        gameStartTick;    // GetTickCount at the gameplay-start edge
    bool         autoLoadDone;     // title auto-load fired (settle gate)
    DWORD        titleFirstTick;   // first title tick (settle gate base)
    bool         peerPresent;      // a peer is connected right now
    int          peerCount;        // connected remotes (host may have 1-3)
    // Coordinated save (protocol 31).
    std::string  savePending;      // host: save name awaiting quiescence
    coop::u32    saveReqId;        // join: monotonic PKT_SAVE_REQ counter
    // Push-save-on-connect bootstrap (host): when a peer connects the host bakes
    // a fresh save of its live world and, once the folder quiesces, sends the
    // join a LOAD_GO for it (not a blind stream) - the join loads it if it has an
    // identical copy, else NACKs and driveLoadSync's fallback transfer streams
    // the folder first. Lets a joiner enter the host's world with no pre-shared
    // save.
    bool         bootstrapArmed;   // host: a connect-triggered save is baking
    std::string  bootstrapName;    // host: that save's name (== savePending)
    // World-swap edge detection (protocol 32): once gameplay has started,
    // gameplayLive dropping means the engine is swapping worlds (a load); live
    // again = the reload edge (session-reset point). Sub-second dips are FLICKER
    // and do NOT count - a real load screen lasts seconds and a spurious reset
    // would wipe live session state mid-game.
    DWORD        swapStartTick;    // != 0: gameplay non-live, swap running
    coop::u32    swapHookTicks;    // mainLoop ticks observed during the swap
    // Coordinated load (protocol 32).
    bool         loadSuppressOn;   // join: current suppression lever state
    coop::u32    loadIdOut;        // host: monotonic LOAD_GO id
    coop::u32    loadIdSeen;       // join: newest GO loadId handled
    coop::u32    loadReqId;        // join: monotonic PKT_LOAD_REQ counter
    std::string  loadXferPending;  // host: save awaiting post-reload transfer (NACK)
    std::string  loadAfterCommit;  // join: save to load once its transfer commits
    coop::u32    loadCommitBase;   // join: savexfer::commitSeq() at NACK time
    // Deferred-signal backstop: SaveManager::load only SETS the LOADGAME signal;
    // it can sit unconsumed mid-session. Armed on every coordinated load issue;
    // if the swap hasn't started after the grace window, pump execute() once.
    DWORD        loadPumpArmTick;  // != 0: backstop armed at this tick
    // F2 world-sync status (join). Reported by the panel only - nothing gates
    // on these. Set where the coordinated-load path acts, cleared per session.
    bool         worldLoadIssued;  // join: host-world load issued, awaiting live edge
    bool         worldFromHost;    // join: the host's world went live here
    bool         worldSyncFailed;  // join: host-world transfer or load failed

    // Pause host simulation from connect through the join's completed LOAD_GO
    // world swap, not merely through save transfer.
    bool         connected[coop::MAX_PLAYERS];
    coop::u32    expectedLoadId[coop::MAX_PLAYERS];
    coop::u32    proceduralReadyLoad[coop::MAX_PLAYERS];
    coop::u32    pendingReadyLoadId; // join: GO awaiting new-world live edge
    bool         pendingReadyLoadIssued; // join: LOAD_GO save was actually issued
    coop::u32    readyLoadId;        // join: acknowledged GO for the live world
    bool         proceduralLive;   // native load complete; reconciliation may still be pending
    SessionController()
      : gameStarted(false), gameStartTick(0), autoLoadDone(false),
        titleFirstTick(0), peerPresent(false), peerCount(0),
        saveReqId(0), bootstrapArmed(false),
        swapStartTick(0), swapHookTicks(0),
        loadSuppressOn(false), loadIdOut(0), loadIdSeen(0), loadReqId(0),
        loadCommitBase(0), loadPumpArmTick(0),
        worldLoadIssued(false), worldFromHost(false), worldSyncFailed(false),
        pendingReadyLoadId(0), pendingReadyLoadIssued(false), readyLoadId(0),
        proceduralLive(false)
    {
        memset(connected, 0, sizeof(connected));
        memset(expectedLoadId, 0, sizeof(expectedLoadId));
        memset(proceduralReadyLoad,0,sizeof(proceduralReadyLoad));
    }
};
SessionController g_session;

bool&        g_gameStarted    = g_session.gameStarted;
DWORD&       g_gameStartTick   = g_session.gameStartTick;
bool&        g_autoLoadDone    = g_session.autoLoadDone;
DWORD&       g_titleFirstTick  = g_session.titleFirstTick;
bool&        g_peerPresent     = g_session.peerPresent;
int&         g_peerCount       = g_session.peerCount;
std::string& g_savePending     = g_session.savePending;
coop::u32&   g_saveReqId       = g_session.saveReqId;
bool&        g_bootstrapArmed  = g_session.bootstrapArmed;
std::string& g_bootstrapName   = g_session.bootstrapName;
bool         g_bootstrapBakePending = false;
DWORD&       g_swapStartTick   = g_session.swapStartTick;
coop::u32&   g_swapHookTicks   = g_session.swapHookTicks;
bool&        g_loadSuppressOn  = g_session.loadSuppressOn;
coop::u32&   g_loadIdOut       = g_session.loadIdOut;
coop::u32&   g_loadIdSeen      = g_session.loadIdSeen;
coop::u32&   g_loadReqId       = g_session.loadReqId;
std::string& g_loadXferPending = g_session.loadXferPending;
std::string& g_loadAfterCommit = g_session.loadAfterCommit;
coop::u32&   g_loadCommitBase  = g_session.loadCommitBase;
DWORD&       g_loadPumpArmTick  = g_session.loadPumpArmTick;
void expectJoinLoad(coop::u32 loadId) {
    for (unsigned int id = 1; id < coop::MAX_PLAYERS; ++id)
        if (g_session.connected[id]) {
            g_session.expectedLoadId[id]=loadId;
            g_session.proceduralReadyLoad[id]=0;
        }
}

bool hostWaitingForJoinLoad() {
    // No pause without the load handshake, clock ACK channel and speed writer.
    if (!g_cfg.isHost || !g_cfg.saveSync || !g_cfg.loadSync ||
        !g_cfg.speedSync || !g_cfg.timeSync || !g_peerPresent) return false;
    if (g_bootstrapArmed) return true;
    for (unsigned int id = 1; id < coop::MAX_PLAYERS; ++id) {
        const coop::u32 expected=g_session.expectedLoadId[id];
        if (!g_session.connected[id] || !expected || g_session.proceduralReadyLoad[id]==expected) continue;
        if (g_repl.peerReadyLoadId(id)==expected && g_procedural.peerReady(id) &&
            (!environmentItemsEnabled() || g_environment.peerReady(id)))
            g_session.proceduralReadyLoad[id]=expected;
        else return true;
    }
    return false;
}

// Scenario harness state. Harness/Debug builds only - the shipped Release DLL
// excludes test/Scenario*.cpp and does not define KENSHICOOP_HARNESS (Phase 1).
#ifdef KENSHICOOP_HARNESS
coop::Scenario* g_scenario        = 0;
bool            g_scenarioStarted = false;
DWORD           g_scenarioStartTick = 0;
unsigned int    g_scenarioTick    = 0;
DWORD           g_scenarioDoneTick = 0; // !=0 once RESULT logged; begins capture hold
bool            g_scenarioAdmissionFailed = false;
#endif

// "Multiplayer+ (Wanderer x2)" start (dist/mods/KenshiCoop/KenshiCoop.mod). The FCS record
// sets the 500k shared wallet, but a Kenshi Character record only carries the
// GROUPED stat fields ("combat stats", "ranged stats", "stealth stats", "strength",
// "unarmed stats") and randomises them - there is no way to say "50 in everything"
// in data. So the start marks itself with the template below and the plugin writes
// the stat line at gameplay start. Keep the id in sync with Sid(4) in
// tools/MultiplayerStartGen/Program.cs.
const char* const WPX2_MARKER_SID = "4-KenshiCoop-MultiplayerStart.mod";
const float       WPX2_STAT_LEVEL = 50.0f;

// Test-scene setup (host-only): one-shot world spawn the user then saves.
bool            g_setupDone     = false;
const DWORD     SETUP_DELAY_MS  = 4000; // let the world settle before spawning
// Join auto-claim: once per live world, after the settle delay, if this join
// still owns zero squad members (single-tab save), eject one body into a new tab.
bool            g_joinTabClaimed = false;
int             g_joinTabTries   = 0;
DWORD           g_lastCraftRearmTick = 0; // throttle host craft re-arm
DWORD           g_bakeSaveTick  = 0;     // != 0: auto-bake save armed at this tick
const DWORD     CRAFT_REARM_MS  = 3000; // re-issue the work goal at most this often

// Session-state timing constants (the mutable coordination state itself now
// lives in SessionController / g_session above).
const DWORD  SWAP_MIN_MS        = 400;   // shorter world-swap dips are flicker, not a reload
const DWORD  LOAD_PUMP_GRACE_MS = 2000;  // deferred-LOADGAME backstop grace window

// Original function pointers, filled by KenshiLib::AddHook.
void (*g_mainLoop_orig)(GameWorld*, float) = 0;
void (*g_titleUpdate_orig)(TitleScreen*)   = 0;

// Session connect/disconnect (F2 panel commands + inbound Steam invites).
// Defined after startNetworking(), which coopUiConnect reuses; forward-declared
// here so the panel driver can execute the queued UI command.
void startNetworking();
// Defined further down; coopUiConnect re-emits it after switching the log file
// to the role actually being played, so the new file is self-contained.
void logStartupBanner();
void coopUiConnect(bool isHost, bool useSteam, unsigned long long peerId,
                   const CoopUiSettings* ui, bool reuseSessionSettings = false);
void coopUiDisconnect();
void failWorldSync(const char* reason);
void rememberUiSettings(const CoopUiSettings& ui);
void steamInviteConnect(unsigned long long peerId);

// This safe point is independent of all GUI/scenario/world/title load gates.
void pumpNetworkingMainThread() {
    static bool pumping = false;
    if (pumping) return;
    pumping = true;
    coop::NetStatus ns;
    g_net.copyStatus(&ns);
    if (g_cfg.transport == "steam") {
        const bool invitationsReady = coop::steaminvite::init(&steamInviteConnect);
        if (invitationsReady)
            coop::steaminvite::synchronize(g_cfg.isHost, g_net.isRunning(), ns.sessionGeneration);
        if (!g_net.pumpMainThread() && invitationsReady)
            coop::steaminvite::pumpCallbacks();
        coop::steaminvite::processIntents();
    }
    pumping = false;
}

// Log to BOTH our dedicated per-line-flushed file (what the test runner reads)
// and the engine's kenshi.log (handy when attached live).
void coopLog(const char* msg) { coop::logLine(msg);    DebugLog(msg); }
void coopErr(const char* msg) { coop::logErrLine(msg); ErrorLog(msg); }

// Blank-portraits diagnostic (protocol 36): loading a save folder without its
// portrait atlas blanks the squad-tab avatars until the next portrait rebuild.
// Warn at every coordinated-load issue point so a session log pinpoints WHICH
// load introduced the blank avatars (host reload, join GO, or a transferred
// copy that shipped without the atlas).
void warnIfNoPortraits(const std::string& name) {
    std::string p = coop::savexfer::saveFolderFor(name) + "\\portraits_texture.png";
    wchar_t wide[MAX_PATH];
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p.c_str(), -1,
                                wide, MAX_PATH);
    if (!n || GetFileAttributesW(wide) == INVALID_FILE_ATTRIBUTES) {
        char b[224];
        _snprintf(b, sizeof(b) - 1,
                  "[load] WARN save '%s' has no portraits_texture.png "
                  "(squad avatars will render blank)", name.c_str());
        b[sizeof(b) - 1] = '\0'; coopErr(b);
    }
}

// SessionController reset primitives (Phase 3). The old world / peer is gone, so
// both drop the Replicator's session maps and the Inbound world-state queues in
// a fixed order; centralizing them keeps that order from drifting between the
// several edges that each need one.

// UI connect/disconnect teardown: the world is live (reconnect/disconnect from
// within a running game), so despawn our minted NPC + world-item proxies before
// clearing the maps - else a reconnect leaves orphaned duplicates or bakes them
// into the next save. Falls back to a plain map reset if no world has ticked yet.
void sessionResetForUi() {
    coop::engine::abortNativeSaveCompletion();
    coop::engine::abortEnvironmentLoadedSerialiseAliases();
    coop::engine::setEnvironmentLoadedSerialiseScope(0,false,0,0);
    coop::engine::setNativeBootstrapWorldWork(0,false);
    g_bootstrapBakePending=false;
    g_peerPresent = false;
    g_peerCount = 0;
    g_joinTabClaimed = false;
    g_joinTabTries = 0;
    g_bootstrapArmed = false;
    g_bootstrapName.clear();
    g_savePending.clear();
    g_loadXferPending.clear();
    g_loadAfterCommit.clear();
    g_loadPumpArmTick = 0;
    coop::savexfer::abortAll();
    memset(g_session.connected, 0, sizeof(g_session.connected));
    memset(g_session.expectedLoadId, 0, sizeof(g_session.expectedLoadId));
    memset(g_session.proceduralReadyLoad,0,sizeof(g_session.proceduralReadyLoad));
    g_session.pendingReadyLoadId = 0;
    g_session.pendingReadyLoadIssued = false;
    g_session.readyLoadId = 0;
    g_session.proceduralLive = false;
    g_procedural.reset();
    g_environment.reset();
    coop::engine::setProceduralWorldJoin(false);
    if (g_lastGw) g_repl.clearPeerReplicationState(g_lastGw);
    else          g_repl.resetSession();
    g_inbound.flushWorldState();
    g_net.bumpSessionEpoch(); // v44: fence off any in-flight prior-session batch
    g_session.worldLoadIssued = false;
    g_session.worldFromHost   = false;
    g_session.worldSyncFailed = false;
}

// World-reload session reset (protocol 32): the old world is gone - every
// pointer cache and session map describes it. Peer presence and the suppression
// levers survive (the connection never dropped). Both roles run this on their
// OWN reload edge, and the synchronous-swap backstop reuses it, so the reset
// order (repl maps, then inbound queues) is defined in exactly one place.
void sessionResetForWorldReload() {
    coop::engine::abortNativeSaveCompletion();
    coop::engine::abortEnvironmentLoadedSerialiseAliases();
    coop::engine::setEnvironmentLoadedSerialiseScope(0,false,0,0);
    coop::engine::setNativeBootstrapWorldWork(0,false);
    if (g_bootstrapBakePending) {
        g_bootstrapBakePending=false;
        g_bootstrapArmed=false;
        g_bootstrapName.clear();
    }
    g_repl.resetSession();
    g_procedural.reset();
    g_environment.reset();
    g_session.proceduralLive = false;
    memset(g_session.proceduralReadyLoad,0,sizeof(g_session.proceduralReadyLoad));
    g_inbound.flushWorldState();
    g_net.bumpSessionEpoch(false); // fence publications; host token was rotated before its GO
    g_joinTabClaimed = false;
    g_joinTabTries = 0;
    coopLog("[load] inbound world-state queues flushed");
}

// Exact completed-load safe point: title first-live, asynchronous reload, and
// synchronous execute backstop. Receipt of GO/save ACK never calls this.
void noteJoinWorldLive() {
    if (!g_cfg.isHost && g_session.pendingReadyLoadId != 0 && g_session.pendingReadyLoadIssued) {
        g_session.proceduralLive = true;
        coopLog("[boot] WORLD-LIVE: waiting for complete procedural region reconciliation");
    }
    if (!g_session.worldLoadIssued) return;
    g_session.worldLoadIssued = false;
    // worldFromHost is set only after native reconciliation, not load completion.
}

// Push-save-on-connect (host): bake a fresh save of the live world and arm the
// bootstrap so driveSaveSync announces it to the join with a LOAD_GO once the
// folder quiesces. Called for either connect ordering: a peer connecting while
// the host is already in-game (processNetEvents), or the host's gameplay
// starting with a peer already connected (mainLoop_hook gameplay-start edge).
// Host + saveSync + in-game are the caller's responsibility.
void armConnectPush() {
    if (g_bootstrapArmed) return;
    char cur[64];
    cur[0] = '\0';
    coop::engine::saveInfo(cur, sizeof(cur), 0, 0);
    std::string name = cur[0] ? cur : "coopresume";
    if (environmentItemsEnabled() && name.size()>=coop::SAVE_NAME_LEN) {
        failWorldSync("[environment] bootstrap save name exceeds the existing 47-byte wire limit");
        return;
    }
    // Publish intent first so the native paused-frame load-work phase runs
    // before saving, not after SaveManager has already serialized the world.
    g_bootstrapArmed=true;
    g_bootstrapName=name;
    g_bootstrapBakePending=true;
}

void bakeConnectPushAfterNativeWork(GameWorld* gw) {
    if (!g_bootstrapBakePending || !g_bootstrapArmed || !g_cfg.isHost ||
        !g_peerPresent || !coop::engine::gameplayLive(gw)) return;
    if (hostWaitingForJoinLoad() &&
        !coop::engine::nativeBootstrapWorldWorkCompleted(gw)) return;
    // An earlier ordinary save/transfer owns its watch until it settles.
    if (coop::savexfer::watching() || coop::savexfer::sending() ||
        coop::engine::saveMgrSignal(0)>0) return;
    // Completion proves native call ordering only. Alias admission below still
    // checks all real pending queues, factory/source revisions and lifetimes.
    g_bootstrapBakePending=false;
    const std::string name=g_bootstrapName;
    if (environmentItemsEnabled() &&
        !coop::engine::beginEnvironmentLoadedSerialiseAliases(gw,name.c_str())) {
        failWorldSync("[environment] bootstrap saved-item alias capture could not be armed");
        return;
    }
    if (environmentItemsEnabled() &&
        !coop::engine::beginNativeSaveCompletion(name.c_str(),
            coop::savexfer::saveFolderFor(name).c_str())) {
        failWorldSync("[environment] native bootstrap completion observer could not be armed");
        return;
    }
    char b[144];
    _snprintf(b, sizeof(b) - 1,
              "[boot] baking save '%s' to push to join on connect", name.c_str());
    b[sizeof(b) - 1] = '\0'; coopLog(b);
#ifdef KENSHICOOP_HARNESS
    coop::engine::traceNativeEnvironmentNestsBeforeSave(gw);
#endif
    if (!coop::engine::saveGameAs(name)) {
        failWorldSync("[boot] connect-push save FAILED to issue");
    }
}

// Drain peer connect/leave events and surface a single game-thread confirmation
// per event. The net thread already logs the handshake; this proves the event
// reached the game thread cleanly (and is where later stages spawn/sweep).
void processNetEvents(GameWorld* gw) {
    std::deque<coop::u32> conns, leaves;
    g_inbound.drainConnects(conns);
    g_inbound.drainLeaves(leaves);
    for (std::deque<coop::u32>::iterator it = conns.begin(); it != conns.end(); ++it) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "handshake: peer present id=%u (local id=%u)",
                  (unsigned)*it, (unsigned)g_net.localId());
        b[sizeof(b) - 1] = '\0';
        coopLog(b);
        // Connect-edge resync (protocol 30): re-announce placed buildings and
        // force an immediate resend pass across all change-gated channels, so
        // a late joiner / reconnector converges now instead of waiting out
        // per-channel safety resends (or never minting a pre-connect build).
        if (g_cfg.latejoinSync) g_repl.onPeerConnected(g_net, g_net.localId());
        else coopLog("[latejoin] connect edge seen, resync OFF (gate)");
        g_repl.resyncInventoryPeer(g_lastGw,g_net,*it);
        ++g_peerCount;
        if (g_cfg.isHost && *it < coop::MAX_PLAYERS) {
            g_session.connected[*it] = true;
            g_session.expectedLoadId[*it] = 0;
        }
        g_peerPresent = true;
        // Join learns its squad-tab rank from WELCOME playerId (1, 2 or 3).
        if (!g_cfg.isHost && !g_cfg.ownRanksFromEnv) {
            unsigned int lid = (unsigned int)g_net.localId();
            coop::resolveOwnRanksForPlayer(g_cfg.ownRanks, false, false, lid);
            g_repl.setOwnRanks(g_cfg.ownRanks);
            char r[80];
            _snprintf(r, sizeof(r) - 1, "[coop] join ownRanks={%u} (playerId)", lid);
            r[sizeof(r) - 1] = '\0';
            coopLog(r);
        }
        // Coordinated save (protocol 31): while connected under save-sync,
        // the JOIN never writes a save locally - the host's save is
        // authoritative and a local save press forwards as PKT_SAVE_REQ.
        if (!g_cfg.isHost && g_cfg.saveSync) {
            coop::engine::setSaveSuppress(true);
            coopLog("[save] JOIN save suppression ON (host save is authoritative)");
        }
        // Push-save-on-connect (host): if already in a game, bake+announce the
        // live world so the join can enter it with no pre-shared save. If the
        // host is NOT yet in-game (title/loading), the gameplay-start edge in
        // mainLoop_hook arms this instead - covers either connect ordering.
        if (g_cfg.isHost && g_cfg.saveSync && g_gameStarted)
            armConnectPush();
    }
    for (std::deque<coop::u32>::iterator it = leaves.begin(); it != leaves.end(); ++it) {
        g_repl.onPeerDisconnected(g_lastGw,*it);
        if (*it==coop::OWNER_ID_ALL) g_environment.reset();
        else g_environment.retirePeer(*it);
        char b[64];
        _snprintf(b, sizeof(b) - 1, "handshake: peer left id=%u", (unsigned)*it);
        b[sizeof(b) - 1] = '\0';
        coopLog(b);
        // Carried-body sync (protocol 18) + furniture occupancy (protocol 19):
        // the departed peer's stream will never author its drop/exit edges -
        // release any carry or occupancy its driven copies still hold.
        if (gw && (g_cfg.carrySync || g_cfg.furnSync)) g_repl.sweepCarries(gw);
        if (*it == coop::OWNER_ID_ALL) g_peerCount = 0;
        else if (g_peerCount > 0) --g_peerCount;
        g_peerPresent = g_peerCount > 0;
        if (g_cfg.isHost) {
            if (*it == coop::OWNER_ID_ALL) {
                memset(g_session.connected, 0, sizeof(g_session.connected));
                memset(g_session.expectedLoadId, 0, sizeof(g_session.expectedLoadId));
            } else if (*it < coop::MAX_PLAYERS) {
                g_session.connected[*it] = false;
                g_session.expectedLoadId[*it] = 0;
            }
        }
        // Coordinated save: disconnected = solo again; local saves must work.
        if (!g_cfg.isHost && g_cfg.saveSync && g_peerCount == 0) {
            coop::engine::setSaveSuppress(false);
            coopLog("[save] JOIN save suppression OFF (peer left)");
        }
    }
    // Full proxy wipe only when nobody remains. A 3rd/4th player leaving must
    // not despawn the still-connected joins' driven copies.
    if (!leaves.empty() && g_peerCount == 0) {
        coop::engine::setNativeBootstrapWorldWork(0,false);
        g_bootstrapBakePending=false;
        coop::engine::abortNativeSaveCompletion();
        coop::engine::abortEnvironmentLoadedSerialiseAliases();
        // The HOST may keep playing solo: retain its completed, current-world
        // identity projection, but cancel all departed-peer pending work.
        coop::savexfer::abortAll();
        g_bootstrapArmed=false;g_bootstrapName.clear();g_savePending.clear();
        g_loadXferPending.clear();g_loadAfterCommit.clear();g_loadPumpArmTick=0;
        g_repl.clearPeerReplicationState(gw);
        g_inbound.flushWorldState();
    }
}

// SaveLoadCoordinator receive primitive (protocol 31): the join-side save-
// transfer receive pump. Drain staged BEGIN/FILE/DONE packets, verify + commit
// the streamed folder, and ACK the outcome. This identical work is needed on two
// paths - the normal saveSync receiver half (driveSaveSync) and the saveSync-
// gated-off fallback transfer (driveLoadSync) - so it lives here once instead of
// being copy-pasted into both. Emits no log line, so the oracle log contract is
// unaffected by the extraction.
void pumpSaveReceive() {
    std::deque<coop::InboundSaveBegin> begins;
    std::deque<coop::InboundSaveFile> chunks;
    std::deque<coop::InboundSaveDone> dones;
    g_inbound.drainSaveTransfer(begins, chunks, dones);
    for (std::deque<coop::InboundSaveBegin>::iterator it = begins.begin();
         it != begins.end(); ++it)
        coop::savexfer::onSaveBegin(it->pkt);

    for (std::deque<coop::InboundSaveFile>::iterator it = chunks.begin();
         it != chunks.end(); ++it)
        coop::savexfer::onSaveFile(it->hdr, it->path.c_str(),
                                   it->data.empty() ? 0 : &it->data[0]);

    for (std::deque<coop::InboundSaveDone>::iterator it = dones.begin();
         it != dones.end(); ++it) {
        coop::u16 files = 0;
        unsigned __int64 bytes = 0;
        int ok = coop::savexfer::onSaveDone(it->hdr,
                                            it->crcs.empty() ? 0 : &it->crcs[0],
                                            &files, &bytes);
        coop::SaveAckPacket ack;
        memset(&ack, 0, sizeof(ack));
        ack.type    = (coop::u8)coop::PKT_SAVE_ACK;
        ack.ownerId = g_net.localId();
        ack.xferId  = it->hdr.xferId;
        ack.ok      = ok ? 1 : 0;
        ack.files   = files;
        ack.bytes   = bytes;
        g_net.queueSaveAck(ack);
    }
}

// Coordinated save + session resume (protocol 31), both roles, once per tick.
//
// HOST: any local save edge (menu/quicksave/autosave/programmatic - the
// SaveManager::save detour catches them all) arms the folder-quiescence
// watch; when the folder settles, the whole save folder streams to the join
// (SaveXfer sender, paced chunks); the join's ACK closes the loop. A join
// PKT_SAVE_REQ funnels into the same path via engine::saveGameAs.
//
// JOIN: local saves are suppressed while connected (the detour skips the
// engine write); a suppressed MANUAL edge forwards to the host as
// PKT_SAVE_REQ (autosave edges are dropped - the host's own autosave already
// drives a coordinated save). Received BEGIN/FILE/DONE stage + verify +
// commit the host's folder; the ACK reports the outcome.
void driveSaveSync() {
    // Local save edges from the detour (max 8 queued per tick).
    coop::engine::SaveEdge edges[8];
    unsigned int nEdges = coop::engine::drainSaveEdges(edges, 8);
    for (unsigned int i = 0; i < nEdges; ++i) {
        std::string name = edges[i].name[0] ? edges[i].name : "coopresume";
        if (g_cfg.isHost) {
            if (environmentItemsEnabled() && g_bootstrapArmed &&
                !g_bootstrapBakePending && name!=g_bootstrapName) {
                coop::engine::abortEnvironmentLoadedSerialiseAliases();
                failWorldSync("[environment] another save superseded bootstrap item identity capture");
                return;
            }
            g_savePending = name;
            coop::savexfer::armWatch(name);
        } else if (edges[i].suppressed && !edges[i].autosave) {
            coop::SaveReqPacket rq;
            memset(&rq, 0, sizeof(rq));
            rq.type    = (coop::u8)coop::PKT_SAVE_REQ;
            rq.ownerId = g_net.localId();
            rq.reqId   = ++g_saveReqId;
            strncpy(rq.name, name.c_str(), sizeof(rq.name) - 1);
            g_net.queueSaveReq(rq);
            char b[128];
            _snprintf(b, sizeof(b) - 1, "[save] REQ->host id=%u name='%s'",
                      rq.reqId, name.c_str());
            b[sizeof(b) - 1] = '\0'; coopLog(b);
        }
    }

    if (g_cfg.isHost) {
        // Join save requests -> the ONE authoritative save (the saveGameAs
        // below re-enters the detour, whose edge arms the watch above).
        std::deque<coop::InboundSaveReq> reqs;
        g_inbound.drainSaveReqs(reqs);
        for (std::deque<coop::InboundSaveReq>::iterator it = reqs.begin();
             it != reqs.end(); ++it) {
            char name[sizeof(it->pkt.name) + 1];
            memcpy(name, it->pkt.name, sizeof(it->pkt.name));
            name[sizeof(it->pkt.name)] = '\0';
            char b[144];
            _snprintf(b, sizeof(b) - 1,
                      "[save] REQ from join id=%u name='%s' -> saving",
                      it->pkt.reqId, name);
            b[sizeof(b) - 1] = '\0'; coopLog(b);
            if (!coop::engine::saveGameAs(name[0] ? name : "coopresume"))
                coopErr("[save] join-requested save FAILED to issue");
        }

        // Quiescence watch -> start the transfer once the save is on disk.
        if (coop::savexfer::watching()) {
            unsigned int files = 0;
            unsigned __int64 bytes = 0;
            unsigned long waited = 0;
            coop::savexfer::SaveWatchProof proof=coop::savexfer::WATCH_FILES_CHANGED;
            if (environmentItemsEnabled() && g_bootstrapArmed && !g_bootstrapBakePending) {
                bool busy=true,complete=false,failed=false;
                if (!coop::engine::readNativeSaveCompletion(g_bootstrapName.c_str(),&busy,&complete,&failed) || failed) {
                    failWorldSync("[environment] named native bootstrap save failed or completion was unreadable");
                    return;
                }
                proof=!busy && complete ? coop::savexfer::WATCH_NATIVE_COMPLETE
                                        : coop::savexfer::WATCH_WAIT_NATIVE;
            }
            int rc = coop::savexfer::tickWatch(&files, &bytes, &waited,proof);
            if (rc == 2) {
                char error[640];
                _snprintf(error, sizeof(error) - 1,
                          "[boot] save TIMEOUT name='%s' folder='%s' files=%u bytes=%I64u waitMs=%lu",
                          g_savePending.c_str(),
                          coop::savexfer::saveFolderFor(g_savePending).c_str(),
                          files, bytes, waited);
                error[sizeof(error) - 1] = '\0';
                failWorldSync(error);
                return; // no LOAD_GO for an absent or unchanged save
            }
            if (rc == 1) {
                coop::engine::abortNativeSaveCompletion();
                char b[176];
                _snprintf(b, sizeof(b) - 1,
                          "[save] QUIESCED kind=settled name='%s' files=%u bytes=%I64u waitMs=%lu",
                          g_savePending.c_str(), files, bytes, waited);
                b[sizeof(b) - 1] = '\0'; coopLog(b);
                if (g_bootstrapArmed && !g_bootstrapBakePending && g_savePending == g_bootstrapName) {
                    // Connect-push: announce the freshly-baked save with a
                    // LOAD_GO instead of a blind stream. The join loads it
                    // directly if its on-disk copy matches the fingerprint;
                    // otherwise it NACKs and driveLoadSync's fallback transfer
                    // streams the folder before the join loads. Reuses the
                    // whole existing LOAD_GO/NACK/transfer/commit machinery.
                    coop::LoadGoPacket go;
                    memset(&go, 0, sizeof(go));
                    go.type        = (coop::u8)coop::PKT_LOAD_GO;
                    go.ownerId     = g_net.localId();
                    go.loadId      = ++g_loadIdOut;
                    go.fingerprint = coop::savexfer::folderFingerprint(g_bootstrapName);
                    if (!go.fingerprint) {
                        failWorldSync("[boot] saved world unreadable; LOAD_GO not sent");
                        return;
                    }
                    if (environmentItemsEnabled() &&
                        !coop::engine::sealEnvironmentLoadedSerialiseAliases(g_lastGw,
                            g_net.currentWorldToken(),go.loadId,g_bootstrapName.c_str(),go.fingerprint)) {
                        failWorldSync("[environment] bootstrap saved-item aliases not verified; LOAD_GO not sent");
                        return;
                    }
                    strncpy(go.name, g_bootstrapName.c_str(), sizeof(go.name) - 1);
                    g_net.queueLoadGo(go);
                    expectJoinLoad(go.loadId);
                    g_loadPumpArmTick = GetTickCount();
                    char b2[192];
                    _snprintf(b2, sizeof(b2) - 1,
                              "[boot] GO->join id=%u name='%s' fp=%08x (push on connect)",
                              go.loadId, g_bootstrapName.c_str(), go.fingerprint);
                    b2[sizeof(b2) - 1] = '\0'; coopLog(b2);
                    warnIfNoPortraits(g_bootstrapName);
                    g_bootstrapArmed = false;
                    g_bootstrapName.clear();
                    g_savePending.clear();
                } else if (g_peerPresent) {
                    if (!coop::savexfer::beginSend(g_net, g_net.localId(), g_savePending)) {
                        failWorldSync("[save] could not start world transfer");
                        return;
                    }
                }
                else
                    coopLog("[save] no peer connected; transfer skipped");
            }
        }
        // Paced chunk pump for an in-flight transfer.
        if (coop::savexfer::sending())
            coop::savexfer::tickSend(g_net, g_net.localId());

        // Join commit acknowledgements.
        std::deque<coop::InboundSaveAck> acks;
        g_inbound.drainSaveAcks(acks);
        for (std::deque<coop::InboundSaveAck>::iterator it = acks.begin();
             it != acks.end(); ++it) {
            char b[144];
            _snprintf(b, sizeof(b) - 1,
                      "[save] XFER-ACK id=%u ok=%u files=%u bytes=%I64u",
                      it->pkt.xferId, (unsigned)it->pkt.ok,
                      (unsigned)it->pkt.files, it->pkt.bytes);
            b[sizeof(b) - 1] = '\0';
            if (it->pkt.ok) coopLog(b); else coopErr(b);
            coop::savexfer::noteAck(it->pkt.xferId, it->pkt.ok ? 1 : 0);
        }
    } else {
        // Receiver half: stage, verify, commit, acknowledge (shared pump).
        pumpSaveReceive();
    }
}

// Coordinated load (protocol 32), both roles, once per tick.
//
// HOST (load-authoritative, mirroring the save arbitration): any local load
// edge (menu or programmatic - the SaveManager::load detour catches both)
// broadcasts PKT_LOAD_GO with the save's folder fingerprint, then the host
// loads natively (never delayed). A join PKT_LOAD_REQ funnels into the same
// path via engine::loadSave. A join PKT_LOAD_NACK (copy missing/diverged)
// queues a protocol-31 SaveXfer of the folder, fired once the host's own
// reload has completed; the join loads after the verified commit.
//
// JOIN: local loads are suppressed while connected under the gate (the
// detour swallows the engine call); a suppressed manual edge forwards as
// PKT_LOAD_REQ. On LOAD_GO the join fingerprints its local copy: match =
// load now (bypass-once through the suppressed detour); mismatch/missing =
// NACK + a pending latch that loads after the matching transfer commits.
void driveLoadSync(GameWorld* gw) {
    // Local load edges from the detour (max 8 queued per tick).
    coop::engine::LoadEdge edges[8];
    unsigned int nEdges = coop::engine::drainLoadEdges(edges, 8);
    for (unsigned int i = 0; i < nEdges; ++i) {
        if (!edges[i].name[0]) continue;
        std::string name = edges[i].name;
        if (g_cfg.isHost) {
            // The title-screen auto-load precedes gameplay (and any peer) -
            // only a MID-SESSION load edge coordinates.
            if (!g_gameStarted) continue;
            // A load supersedes any in-flight save coordination.
            coop::savexfer::abortAll();
            g_savePending.clear();
            g_net.bumpSessionEpoch(); // true host reload: new world identity BEFORE LOAD_GO
            coop::LoadGoPacket go;
            memset(&go, 0, sizeof(go));
            go.type        = (coop::u8)coop::PKT_LOAD_GO;
            go.ownerId     = g_net.localId();
            go.loadId      = ++g_loadIdOut;
            go.fingerprint = coop::savexfer::folderFingerprint(name);
            strncpy(go.name, name.c_str(), sizeof(go.name) - 1);
            g_net.queueLoadGo(go);
            expectJoinLoad(go.loadId);
            g_loadPumpArmTick = GetTickCount();
            char b[160];
            _snprintf(b, sizeof(b) - 1,
                      "[load] GO->join id=%u name='%s' fp=%08x",
                      go.loadId, name.c_str(), go.fingerprint);
            b[sizeof(b) - 1] = '\0'; coopLog(b);
            warnIfNoPortraits(name);
        } else if (edges[i].suppressed) {
            // Forward the swallowed manual load for host arbitration.
            coop::LoadReqPacket rq;
            memset(&rq, 0, sizeof(rq));
            rq.type    = (coop::u8)coop::PKT_LOAD_REQ;
            rq.ownerId = g_net.localId();
            rq.reqId   = ++g_loadReqId;
            strncpy(rq.name, name.c_str(), sizeof(rq.name) - 1);
            g_net.queueLoadReq(rq);
            char b[128];
            _snprintf(b, sizeof(b) - 1, "[load] REQ->host id=%u name='%s'",
                      rq.reqId, name.c_str());
            b[sizeof(b) - 1] = '\0'; coopLog(b);
        } else if (g_gameStarted) {
            // The join's own coordinated (bypass-once) load went through the
            // engine - arm the stalled-signal backstop for it too.
            g_loadPumpArmTick = GetTickCount();
        }
    }

    if (g_cfg.isHost) {
        // Join load requests -> the ONE authoritative load (the loadSave
        // below re-enters the detour, whose edge broadcasts the GO above).
        std::deque<coop::InboundLoadReq> reqs;
        g_inbound.drainLoadReqs(reqs);
        for (std::deque<coop::InboundLoadReq>::iterator it = reqs.begin();
             it != reqs.end(); ++it) {
            char name[sizeof(it->pkt.name) + 1];
            memcpy(name, it->pkt.name, sizeof(it->pkt.name));
            name[sizeof(it->pkt.name)] = '\0';
            if (!name[0]) continue;
            if (coop::savexfer::folderFingerprint(name) == 0) {
                char b[144];
                _snprintf(b, sizeof(b) - 1,
                          "[load] REQ from join id=%u name='%s' REFUSED (no such save here)",
                          it->pkt.reqId, name);
                b[sizeof(b) - 1] = '\0'; coopErr(b);
                continue;
            }
            char b[144];
            _snprintf(b, sizeof(b) - 1,
                      "[load] REQ from join id=%u name='%s' -> loading",
                      it->pkt.reqId, name);
            b[sizeof(b) - 1] = '\0'; coopLog(b);
            if (!coop::engine::loadSave(name))
                coopErr("[load] join-requested load FAILED to issue");
        }

        // NACKs: the join can't load our save - stream it the folder once
        // OUR OWN reload has completed (never mid-swap).
        std::deque<coop::InboundLoadNack> nacks;
        g_inbound.drainLoadNacks(nacks);
        for (std::deque<coop::InboundLoadNack>::iterator it = nacks.begin();
             it != nacks.end(); ++it) {
            char name[sizeof(it->pkt.name) + 1];
            memcpy(name, it->pkt.name, sizeof(it->pkt.name));
            name[sizeof(it->pkt.name)] = '\0';
            char b[176];
            if (it->pkt.loadId != g_loadIdOut) {
                _snprintf(b, sizeof(b) - 1,
                          "[load] stale NACK id=%u (current %u) ignored",
                          it->pkt.loadId, g_loadIdOut);
                b[sizeof(b) - 1] = '\0'; coopLog(b);
                continue;
            }
            _snprintf(b, sizeof(b) - 1,
                      "[load] NACK id=%u name='%s' joinFp=%08x -> transfer after reload",
                      it->pkt.loadId, name, it->pkt.fingerprint);
            b[sizeof(b) - 1] = '\0'; coopLog(b);
            g_loadXferPending = name;
        }
        if (!g_loadXferPending.empty() && coop::engine::gameplayLive(gw) &&
            !coop::savexfer::sending()) {
            char b[144];
            _snprintf(b, sizeof(b) - 1,
                      "[load] starting fallback transfer name='%s'",
                      g_loadXferPending.c_str());
            b[sizeof(b) - 1] = '\0'; coopLog(b);
            if (!coop::savexfer::beginSend(g_net, g_net.localId(), g_loadXferPending)) {
                failWorldSync("[load] could not start bootstrap fallback transfer");
                return;
            }
            g_loadXferPending.clear();
        }
        // The chunk pump normally lives in driveSaveSync; keep the fallback
        // transfer moving even when saveSync is gated off.
        if (!g_cfg.saveSync && coop::savexfer::sending())
            coop::savexfer::tickSend(g_net, g_net.localId());
    } else {
        // Test-only (KENSHICOOP_FORCE_STREAM=1, join): force the missing/diverged
        // NACK branch even when our on-disk fingerprint MATCHES the host's, so a
        // single-machine run (where both installs share %LOCALAPPDATA%\kenshi\save
        // and would otherwise MATCH + load from disk) still exercises the REAL
        // folder-transfer + post-transfer load path. Default OFF; read once.
        static int s_forceStream = -1;
        if (s_forceStream < 0) {
            const char* e = getenv("KENSHICOOP_FORCE_STREAM");
            s_forceStream = (e && e[0] == '1') ? 1 : 0;
            if (s_forceStream)
                coopLog("[load] FORCE-STREAM armed (test): join NACKs matching "
                        "saves to exercise the transfer");
        }

        // LOAD_GOs: verify our on-disk copy and follow the host.
        std::deque<coop::InboundLoadGo> gos;
        g_inbound.drainLoadGos(gos);
        for (std::deque<coop::InboundLoadGo>::iterator it = gos.begin();
             it != gos.end(); ++it) {
            if (it->pkt.loadId <= g_loadIdSeen) continue; // stale/duplicate
            g_loadIdSeen = it->pkt.loadId;
            char name[sizeof(it->pkt.name) + 1];
            memcpy(name, it->pkt.name, sizeof(it->pkt.name));
            name[sizeof(it->pkt.name)] = '\0';
            if (!name[0]) continue;
            g_session.pendingReadyLoadId = it->pkt.loadId;
            g_session.pendingReadyLoadIssued = false;
            g_session.readyLoadId = 0;
            g_session.proceduralLive = false;
            g_procedural.reset();
            g_environment.reset();
            // A new GO supersedes whatever world state the panel reported.
            g_session.worldFromHost   = false;
            g_session.worldLoadIssued = false;
            g_session.worldSyncFailed = false;
            coop::u32 fp = coop::savexfer::folderFingerprint(name);
            char b[192];
            if (!s_forceStream && fp != 0 && fp == it->pkt.fingerprint) {
                // Our copy is loadable as-is, so load it - ALWAYS, including
                // when this save is the one already live here. A host
                // mid-session load and a connect-push arrive as the SAME
                // packet (nothing on the wire says which), so the old "already
                // in this save, skip the hitch" arm swallowed the real reload:
                // the host swapped worlds while this side kept running the
                // pre-load one, holding its characters' damage, position and
                // inventory, and never reached sessionResetForWorldReload().
                // The cost of reloading unconditionally is one load screen when
                // two clients connect already sitting on the same save.
                _snprintf(b, sizeof(b) - 1,
                          "[load] GO id=%u name='%s' fp=%08x MATCH -> loading",
                          it->pkt.loadId, name, fp);
                b[sizeof(b) - 1] = '\0'; coopLog(b);
                warnIfNoPortraits(name);
                g_loadAfterCommit.clear();
                coop::engine::setLoadBypassOnce();
                const bool issued = coop::engine::loadSave(name);
                if (!issued)
                    coopErr("[load] coordinated load FAILED to issue");
                else
                    g_session.pendingReadyLoadIssued = true;
                g_session.worldLoadIssued = issued;
                g_session.worldSyncFailed = !issued;
            } else {
                _snprintf(b, sizeof(b) - 1,
                          "[load] GO id=%u name='%s' hostFp=%08x localFp=%08x %s -> NACK (transfer)",
                          it->pkt.loadId, name, it->pkt.fingerprint, fp,
                          fp == 0 ? "MISSING" : "DIVERGED");
                b[sizeof(b) - 1] = '\0'; coopLog(b);
                coop::LoadNackPacket nk;
                memset(&nk, 0, sizeof(nk));
                nk.type        = (coop::u8)coop::PKT_LOAD_NACK;
                nk.ownerId     = g_net.localId();
                nk.loadId      = it->pkt.loadId;
                nk.fingerprint = fp;
                strncpy(nk.name, name, sizeof(nk.name) - 1);
                g_net.queueLoadNack(nk);
                g_loadAfterCommit = name;
                g_loadCommitBase  = coop::savexfer::commitSeq();
            }
        }

        // The transfer's receive half (BEGIN/FILE/DONE -> stage/verify/
        // commit/ACK) normally lives in driveSaveSync; run it here when
        // saveSync is gated off so the fallback transfer still lands.
        if (!g_cfg.saveSync)
            pumpSaveReceive();

        // Pending latch: load once the transfer for OUR save committed.
        if (!g_loadAfterCommit.empty() &&
            coop::savexfer::commitSeq() > g_loadCommitBase) {
            if (coop::savexfer::lastCommitResult() == 1 &&
                _stricmp(coop::savexfer::lastCommitName().c_str(),
                         g_loadAfterCommit.c_str()) == 0) {
                char b[144];
                _snprintf(b, sizeof(b) - 1,
                          "[load] transfer committed -> loading '%s'",
                          g_loadAfterCommit.c_str());
                b[sizeof(b) - 1] = '\0'; coopLog(b);
                warnIfNoPortraits(g_loadAfterCommit);
                coop::engine::setLoadBypassOnce();
                const bool issued = coop::engine::loadSave(g_loadAfterCommit);
                if (!issued)
                    coopErr("[load] post-transfer load FAILED to issue");
                else
                    g_session.pendingReadyLoadIssued = true;
                g_session.worldLoadIssued = issued;
                g_session.worldSyncFailed = !issued;
                g_loadAfterCommit.clear();
            } else {
                // Some other/failed commit landed; re-base and keep waiting.
                // OUR transfer failing verification is reported (the latch
                // still waits: a later matching commit loads as before).
                if (coop::savexfer::lastCommitResult() == 0 &&
                    _stricmp(coop::savexfer::lastCommitName().c_str(),
                             g_loadAfterCommit.c_str()) == 0)
                    g_session.worldSyncFailed = true;
                g_loadCommitBase = coop::savexfer::commitSeq();
            }
        }
    }
}

// ---------------------------------------------------------------------------
// F2 panel status model. Everything the panel shows is DERIVED from facts:
// NetLink's lifecycle snapshot (phase, actual transport, errors, accepted
// members, measured traffic) and the coordinated save/load state above. The
// config contributes only what the player SELECTED. Player-facing text is
// Russian, written as hex-escaped UTF-8: the v100 toolchain has no /utf-8, and
// MyGUI renders UTF-8 (a raw literal would be re-encoded via the ANSI page).
// ---------------------------------------------------------------------------

// Russian reason a start or world bootstrap failed. Cleared by Connect /
// Disconnect; a stopped failed bootstrap must not look like a ready session.
std::string g_panelStartError;

void failWorldSync(const char* reason) {
    coopErr(reason);
    // Keeping peers connected to different worlds is unsafe. End the session,
    // which also clears the private READY wait and releases the host pause.
    coopUiDisconnect();
    if (reason && (strstr(reason, "saved-item") || strstr(reason, "item identity"))) {
        g_panelStartError =
            "\xD0\x9C\xD0\xB8\xD1\x80 \xD1\x81\xD0\xBE\xD1\x85\xD1\x80\xD0\xB0\xD0\xBD\xD1\x91\xD0\xBD, \xD0\xBD\xD0\xBE "
            "\xD0\xBD\xD0\xB5 \xD1\x83\xD0\xB4\xD0\xB0\xD0\xBB\xD0\xBE\xD1\x81\xD1\x8C \xD1\x81\xD0\xB2\xD0\xB5\xD1\x80\xD0\xB8\xD1\x82\xD1\x8C "
            "\xD0\xBF\xD1\x80\xD0\xB5\xD0\xB4\xD0\xBC\xD0\xB5\xD1\x82\xD1\x8B. "
            "\xD0\xA1\xD0\xB5\xD1\x81\xD1\x81\xD0\xB8\xD1\x8F "
            "\xD0\xBE\xD1\x81\xD1\x82\xD0\xB0\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xBB\xD0\xB5\xD0\xBD\xD0\xB0. "
            "\xD0\xA1\xD0\xBC. \xD0\xB6\xD1\x83\xD1\x80\xD0\xBD\xD0\xB0\xD0\xBB KenshiCoop.";
    } else {
        g_panelStartError =
            "\xD0\x9D\xD0\xB5 \xD1\x83\xD0\xB4\xD0\xB0\xD0\xBB\xD0\xBE\xD1\x81\xD1\x8C "
            "\xD1\x81\xD0\xBE\xD1\x85\xD1\x80\xD0\xB0\xD0\xBD\xD0\xB8\xD1\x82\xD1\x8C/"
            "\xD0\xBF\xD0\xB5\xD1\x80\xD0\xB5\xD0\xB4\xD0\xB0\xD1\x82\xD1\x8C "
            "\xD0\xBC\xD0\xB8\xD1\x80 \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD0\xB0. "
            "\xD0\xA1\xD0\xB5\xD1\x81\xD1\x81\xD0\xB8\xD1\x8F "
            "\xD0\xBE\xD1\x81\xD1\x82\xD0\xB0\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xBB\xD0\xB5\xD0\xBD\xD0\xB0. "
            "\xD0\x9F\xD1\x80\xD0\xBE\xD0\xB2\xD0\xB5\xD1\x80\xD1\x8C\xD1\x82\xD0\xB5 "
            "\xD0\xBF\xD1\x83\xD1\x82\xD1\x8C \xD0\xBA \xD1\x81\xD0\xB5\xD0\xB9\xD0\xB2\xD1\x83 "
            "\xD0\xB8 \xD0\xB6\xD1\x83\xD1\x80\xD0\xBD\xD0\xB0\xD0\xBB KenshiCoop.";
    }
}

const char* netPhaseTag(coop::NetPhase p) {
    switch (p) {
        case coop::NET_IDLE:         return "IDLE";
        case coop::NET_STARTING:     return "STARTING";
        case coop::NET_LISTENING:    return "LISTENING";
        case coop::NET_CONNECTING:   return "CONNECTING";
        case coop::NET_HANDSHAKING:  return "HANDSHAKING";
        case coop::NET_CONNECTED:    return "CONNECTED";
        case coop::NET_RECONNECTING: return "RECONNECTING";
        case coop::NET_FAILED:       return "FAILED";
    }
    return "?";
}

const char* worldPhaseTag(int w) {
    switch (w) {
        case COOP_WORLD_NONE:      return "NONE";
        case COOP_WORLD_WAITING:   return "WAITING";
        case COOP_WORLD_PREPARING: return "PREPARING";
        case COOP_WORLD_RECEIVING: return "RECEIVING";
        case COOP_WORLD_LOADING:   return "LOADING";
        case COOP_WORLD_READY:     return "READY";
        case COOP_WORLD_FAILED:    return "FAILED";
    }
    return "?";
}

const char* transportTag(int t) {
    return t == coop::NET_TRANSPORT_STEAM ? "Steam" : t == coop::NET_TRANSPORT_UDP ? "UDP" : "-";
}

CoopUiNetworkPhase panelNetPhase(const coop::NetStatus& ns) {
    switch (ns.phase) {
        case coop::NET_STARTING:     return COOP_STARTING;
        case coop::NET_LISTENING:    return COOP_HOSTING;
        case coop::NET_CONNECTING:   return COOP_CONNECTING;
        case coop::NET_HANDSHAKING:  return COOP_HANDSHAKING;
        case coop::NET_CONNECTED:    return COOP_CONNECTED;
        case coop::NET_RECONNECTING: return COOP_RECONNECTING;
        case coop::NET_FAILED:       return COOP_FAILED;
        case coop::NET_IDLE:         break;
    }
    // Never started: a start the plugin itself refused is a failure too.
    return g_panelStartError.empty() ? COOP_OFFLINE : COOP_FAILED;
}

// This client's shared-world readiness (see CoopUiWorldPhase in CoopUiApi.h).
CoopUiWorldPhase panelWorldPhase(const coop::NetStatus& ns) {
    if (ns.phase == coop::NET_IDLE || ns.phase == coop::NET_STARTING ||
        ns.phase == coop::NET_FAILED)
        return COOP_WORLD_NONE;
    if (g_cfg.isHost) {
        if (!g_gameStarted) return COOP_WORLD_WAITING;   // no save loaded yet
        if (g_swapStartTick != 0) return COOP_WORLD_LOADING;
        if (g_bootstrapArmed || !g_loadXferPending.empty())
            return COOP_WORLD_PREPARING;
        if (!g_procedural.allLoadedRegionsReady() ||
            (environmentItemsEnabled() && !g_environment.allLoadedRegionsReady()))
            return COOP_WORLD_WAITING;
        return COOP_WORLD_READY;
    }
    if (g_session.worldSyncFailed) return COOP_WORLD_FAILED;
    // Only a transfer we NACKed for is the host's WORLD; a mid-game
    // coordinated-save copy streams too but changes nothing about readiness.
    if (!g_loadAfterCommit.empty())
        return coop::savexfer::receiving() ? COOP_WORLD_RECEIVING : COOP_WORLD_PREPARING;
    if (g_session.worldLoadIssued) return COOP_WORLD_LOADING;
    if (ns.phase != coop::NET_CONNECTED) return COOP_WORLD_NONE;
    if (g_session.worldFromHost && g_session.readyLoadId != 0 &&
        g_procedural.allLoadedRegionsReady() &&
        (!environmentItemsEnabled() || g_environment.allLoadedRegionsReady())) return COOP_WORLD_READY;
    // Without coordinated save+load the host never sends its world: readiness
    // is simply not tracked then.
    if (g_cfg.saveSync && g_cfg.loadSync) return COOP_WORLD_WAITING;
    return COOP_WORLD_NONE;
}

// Accepted members only (NetLink memberMask), local player first-class.
void fillPanelPlayers(CoopUiSnapshot& ps, const coop::NetStatus& ns) {
    ps.playerCount = 0;
    memset(ps.players, 0, sizeof(ps.players));
    const coop::u32 self = g_net.localId();
    for (coop::u32 id = 0; id < coop::MAX_PLAYERS && ps.playerCount < 4; ++id) {
        if (!(ns.memberMask & (1u << id))) continue;
        CoopUiPlayer& p = ps.players[ps.playerCount++];
        p.id = id;
        p.local = (id == self) ? 1 : 0;
        if (p.local) {
            strncpy(p.name, g_cfg.playerName.c_str(), sizeof(p.name) - 1);
            p.worldReadyKnown = ps.worldPhase != COOP_WORLD_NONE;
            p.worldReady = ps.worldPhase == COOP_WORLD_READY;
        } else {
            g_net.copyPeerName(id, p.name, sizeof(p.name));
            // A completed bootstrap load cannot certify a newly streamed
            // area's current catalogue or its peer acknowledgement.
            if (g_cfg.isHost && g_session.expectedLoadId[id] != 0) {
                p.worldReadyKnown = true;
                p.worldReady = g_repl.peerReadyLoadId(id) == g_session.expectedLoadId[id] &&
                               g_session.proceduralReadyLoad[id]==g_session.expectedLoadId[id] &&
                               g_procedural.peerReady(id) &&
                               (!environmentItemsEnabled() || g_environment.peerReady(id));
            }
        }
    }
}

std::string panelDetailText(const CoopUiSnapshot& ps, const coop::NetStatus& ns) {
    char b[256];
    b[0] = '\0';
    switch (ps.phase) {
        case COOP_OFFLINE:
            return "\xD0\x9D\xD0\xB5 \xD0\xB2 \xD1\x81\xD0\xB5\xD1\x82\xD0\xB8. \xD0\x92\xD1\x8B\xD0\xB1\xD0\xB5\xD1\x80\xD0\xB8\xD1\x82\xD0\xB5 \xD1\x80\xD0\xBE\xD0\xBB\xD1\x8C \xD0\xB8 \xD1\x81\xD0\xBF\xD0\xBE\xD1\x81\xD0\xBE\xD0\xB1 \xD0\xBF\xD0\xBE\xD0\xB4\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB5\xD0\xBD\xD0\xB8\xD1\x8F.";
        case COOP_STARTING:
            return ns.host ? "\xD0\x97\xD0\xB0\xD0\xBF\xD1\x83\xD1\x81\xD0\xBA \xD1\x81\xD0\xB5\xD1\x80\xD0\xB2\xD0\xB5\xD1\x80\xD0\xB0..." : "\xD0\x97\xD0\xB0\xD0\xBF\xD1\x83\xD1\x81\xD0\xBA \xD0\xBF\xD0\xBE\xD0\xB4\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB5\xD0\xBD\xD0\xB8\xD1\x8F...";
        case COOP_HOSTING:
            if (!g_gameStarted)
                _snprintf(b, sizeof(b) - 1,
                          "\xD0\xA1\xD0\xB5\xD1\x80\xD0\xB2\xD0\xB5\xD1\x80 \xD0\xB7\xD0\xB0\xD0\xBF\xD1\x83\xD1\x89\xD0\xB5\xD0\xBD (%s). \xD0\x97\xD0\xB0\xD0\xB3\xD1\x80\xD1\x83\xD0\xB7\xD0\xB8\xD1\x82\xD0\xB5 \xD1\x81\xD0\xBE\xD1\x85\xD1\x80\xD0\xB0\xD0\xBD\xD0\xB5\xD0\xBD\xD0\xB8\xD0\xB5, \xD1\x87\xD1\x82\xD0\xBE\xD0\xB1\xD1\x8B \xD0\xB8\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBA\xD0\xB8 \xD0\xBC\xD0\xBE\xD0\xB3\xD0\xBB\xD0\xB8 \xD0\xB2\xD0\xBE\xD0\xB9\xD1\x82\xD0\xB8.",
                          transportTag(ns.active));
            else if (ps.playerCount > 1)
                _snprintf(b, sizeof(b) - 1, "\xD0\xA1\xD0\xB5\xD1\x80\xD0\xB2\xD0\xB5\xD1\x80 \xD0\xB7\xD0\xB0\xD0\xBF\xD1\x83\xD1\x89\xD0\xB5\xD0\xBD (%s). \xD0\x98\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBA\xD0\xBE\xD0\xB2: %d/4",
                          transportTag(ns.active), ps.playerCount);
            else
                _snprintf(b, sizeof(b) - 1, "\xD0\xA1\xD0\xB5\xD1\x80\xD0\xB2\xD0\xB5\xD1\x80 \xD0\xB7\xD0\xB0\xD0\xBF\xD1\x83\xD1\x89\xD0\xB5\xD0\xBD (%s). \xD0\x9E\xD0\xB6\xD0\xB8\xD0\xB4\xD0\xB0\xD0\xBD\xD0\xB8\xD0\xB5 \xD0\xB8\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBA\xD0\xBE\xD0\xB2...",
                          transportTag(ns.active));
            break;
        case COOP_CONNECTING:
            if (ns.connectAttempts > 1)
                _snprintf(b, sizeof(b) - 1, "\xD0\x9F\xD0\xBE\xD0\xB4\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB5\xD0\xBD\xD0\xB8\xD0\xB5 \xD0\xBA \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD1\x83 (%s), \xD0\xBF\xD0\xBE\xD0\xBF\xD1\x8B\xD1\x82\xD0\xBA\xD0\xB0 %u...",
                          transportTag(ns.active), (unsigned)ns.connectAttempts);
            else
                _snprintf(b, sizeof(b) - 1, "\xD0\x9F\xD0\xBE\xD0\xB4\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB5\xD0\xBD\xD0\xB8\xD0\xB5 \xD0\xBA \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD1\x83 (%s)...",
                          transportTag(ns.active));
            break;
        case COOP_HANDSHAKING:
            return "\xD0\xA1\xD0\xB2\xD1\x8F\xD0\xB7\xD1\x8C \xD1\x81 \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD0\xBE\xD0\xBC \xD1\x83\xD1\x81\xD1\x82\xD0\xB0\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xBB\xD0\xB5\xD0\xBD\xD0\xB0, \xD0\xBF\xD1\x80\xD0\xBE\xD0\xB2\xD0\xB5\xD1\x80\xD0\xBA\xD0\xB0 \xD0\xB2\xD0\xB5\xD1\x80\xD1\x81\xD0\xB8\xD0\xB8 \xD0\xB8 \xD0\xB2\xD1\x85\xD0\xBE\xD0\xB4...";
        case COOP_CONNECTED:
            _snprintf(b, sizeof(b) - 1, "\xD0\x9F\xD0\xBE\xD0\xB4\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB5\xD0\xBD\xD0\xBE \xD0\xBA \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD1\x83 (%s). \xD0\x98\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBA\xD0\xBE\xD0\xB2: %d/4",
                      transportTag(ns.active), ps.playerCount);
            break;
        case COOP_RECONNECTING:
            return "\xD0\xA1\xD0\xB2\xD1\x8F\xD0\xB7\xD1\x8C \xD1\x81 \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD0\xBE\xD0\xBC \xD0\xBF\xD0\xBE\xD1\x82\xD0\xB5\xD1\x80\xD1\x8F\xD0\xBD\xD0\xB0, \xD0\xBF\xD0\xB5\xD1\x80\xD0\xB5\xD0\xBF\xD0\xBE\xD0\xB4\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB5\xD0\xBD\xD0\xB8\xD0\xB5...";
        case COOP_FAILED:
            return "\xD0\xA1\xD0\xB5\xD1\x82\xD1\x8C \xD0\xBD\xD0\xB5 \xD0\xB7\xD0\xB0\xD0\xBF\xD1\x83\xD1\x89\xD0\xB5\xD0\xBD\xD0\xB0 \xD0\xB8\xD0\xB7-\xD0\xB7\xD0\xB0 \xD0\xBE\xD1\x88\xD0\xB8\xD0\xB1\xD0\xBA\xD0\xB8.";
    }
    b[sizeof(b) - 1] = '\0';
    return b;
}

std::string panelErrorText(const coop::NetStatus& ns, int wp) {
    if (!g_panelStartError.empty()) return g_panelStartError;
    const bool steam = ns.requested == coop::NET_TRANSPORT_STEAM;
    char b[320];
    b[0] = '\0';
    switch (ns.error) {
        case coop::NET_ERR_NONE:
            break;
        case coop::NET_ERR_PROVIDER_LOAD:
            return "Selected native transport DLL could not be loaded. Install the complete six-file kit.";
        case coop::NET_ERR_PROVIDER_ABI:
            return "Native transport ABI does not match the core. Install matched core/UI/providers.";
        case coop::NET_ERR_PROVIDER_START:
            return "Selected native transport could not start. Check endpoint and provider status.";
        case coop::NET_ERR_PROVIDER_AUTH:
            return steam ? "Steam native authentication failed; no UDP fallback."
                         : "UDP encrypted direct connection failed; private invitations are not used.";
        case coop::NET_ERR_PROVIDER_POLL:
            return "Selected native transport reported a polling failure.";
        case coop::NET_ERR_QUEUE_FULL:
            return "Reliable network queue exhausted; the session was stopped rather than losing gameplay.";
        case coop::NET_ERR_THREAD:
            return "Could not launch the network worker.";
        case coop::NET_ERR_NO_RESPONSE:
            if (steam)
                _snprintf(b, sizeof(b) - 1,
                          "\xD0\xA5\xD0\xBE\xD1\x81\xD1\x82 \xD0\xBD\xD0\xB5 \xD0\xBE\xD1\x82\xD0\xB2\xD0\xB5\xD1\x87\xD0\xB0\xD0\xB5\xD1\x82 \xD1\x87\xD0\xB5\xD1\x80\xD0\xB5\xD0\xB7 Steam (\xD0\xBF\xD0\xBE\xD0\xBF\xD1\x8B\xD1\x82\xD0\xBE\xD0\xBA: %u). \xD0\x9F\xD1\x80\xD0\xBE\xD0\xB2\xD0\xB5\xD1\x80\xD1\x8C\xD1\x82\xD0\xB5 Steam ID \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD0\xB0 \xD0\xB8 \xD1\x87\xD1\x82\xD0\xBE \xD0\xBE\xD0\xBD \xD0\xB7\xD0\xB0\xD0\xBF\xD1\x83\xD1\x81\xD1\x82\xD0\xB8\xD0\xBB \xD1\x81\xD0\xB5\xD1\x80\xD0\xB2\xD0\xB5\xD1\x80. \xD0\x9F\xD0\xBE\xD0\xB2\xD1\x82\xD0\xBE\xD1\x80 \xD0\xBF\xD1\x80\xD0\xBE\xD0\xB4\xD0\xBE\xD0\xBB\xD0\xB6\xD0\xB0\xD0\xB5\xD1\x82\xD1\x81\xD1\x8F.",
                          (unsigned)ns.errorArg);
            else
                _snprintf(b, sizeof(b) - 1,
                          "UDP host %s%s%s:%d did not respond (attempts: %u). Check the address, port and firewall.",
                          g_cfg.ip.find(':') != std::string::npos ? "[" : "",
                          g_cfg.ip.c_str(), g_cfg.ip.find(':') != std::string::npos ? "]" : "",
                          g_cfg.port, (unsigned)ns.errorArg);
            break;
        case coop::NET_ERR_HANDSHAKE_DROPPED:
            return "\xD0\xA5\xD0\xBE\xD1\x81\xD1\x82 \xD1\x80\xD0\xB0\xD0\xB7\xD0\xBE\xD1\x80\xD0\xB2\xD0\xB0\xD0\xBB \xD1\x81\xD0\xBE\xD0\xB5\xD0\xB4\xD0\xB8\xD0\xBD\xD0\xB5\xD0\xBD\xD0\xB8\xD0\xB5 \xD0\xBF\xD1\x80\xD0\xB8 \xD0\xB2\xD1\x85\xD0\xBE\xD0\xB4\xD0\xB5: \xD1\x83 \xD0\xB2\xD0\xB0\xD1\x81 \xD0\xB4\xD1\x80\xD1\x83\xD0\xB3\xD0\xB0\xD1\x8F \xD0\xB2\xD0\xB5\xD1\x80\xD1\x81\xD0\xB8\xD1\x8F \xD0\xBC\xD0\xBE\xD0\xB4\xD0\xB0 \xD0\xB8\xD0\xBB\xD0\xB8 \xD0\xB2\xD1\x81\xD0\xB5 3 \xD0\xBC\xD0\xB5\xD1\x81\xD1\x82\xD0\xB0 \xD0\xB7\xD0\xB0\xD0\xBD\xD1\x8F\xD1\x82\xD1\x8B. \xD0\xA1\xD0\xB2\xD0\xB5\xD1\x80\xD1\x8C\xD1\x82\xD0\xB5 \xD0\xB2\xD0\xB5\xD1\x80\xD1\x81\xD0\xB8\xD1\x8E \xD0\xB2 \xD0\xB7\xD0\xB0\xD0\xB3\xD0\xBE\xD0\xBB\xD0\xBE\xD0\xB2\xD0\xBA\xD0\xB5 \xD0\xBE\xD0\xBA\xD0\xBD\xD0\xB0.";
        case coop::NET_ERR_PROTOCOL:
            _snprintf(b, sizeof(b) - 1,
                      "\xD0\x92\xD0\xB5\xD1\x80\xD1\x81\xD0\xB8\xD1\x8F \xD0\xBF\xD1\x80\xD0\xBE\xD1\x82\xD0\xBE\xD0\xBA\xD0\xBE\xD0\xBB\xD0\xB0 \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD0\xB0 (%u) \xD0\xBD\xD0\xB5 \xD1\x81\xD0\xBE\xD0\xB2\xD0\xBF\xD0\xB0\xD0\xB4\xD0\xB0\xD0\xB5\xD1\x82 \xD1\x81 \xD0\xB2\xD0\xB0\xD1\x88\xD0\xB5\xD0\xB9 (%u). \xD0\x9E\xD0\xB1\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xB8\xD1\x82\xD0\xB5 \xD0\xBC\xD0\xBE\xD0\xB4 \xD1\x83 \xD0\xBE\xD0\xB1\xD0\xBE\xD0\xB8\xD1\x85 \xD0\xB8\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBA\xD0\xBE\xD0\xB2.",
                      (unsigned)ns.errorArg, (unsigned)coop::PROTOCOL_VERSION);
            break;
        case coop::NET_ERR_PEER_VERSION:
            _snprintf(b, sizeof(b) - 1,
                      "\xD0\x9E\xD1\x82\xD0\xBA\xD0\xBB\xD0\xBE\xD0\xBD\xD1\x91\xD0\xBD \xD0\xB8\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBA \xD1\x81 \xD0\xB4\xD1\x80\xD1\x83\xD0\xB3\xD0\xBE\xD0\xB9 \xD0\xB2\xD0\xB5\xD1\x80\xD1\x81\xD0\xB8\xD0\xB5\xD0\xB9 \xD0\xBF\xD1\x80\xD0\xBE\xD1\x82\xD0\xBE\xD0\xBA\xD0\xBE\xD0\xBB\xD0\xB0 (%u, \xD1\x83 \xD0\xB2\xD0\xB0\xD1\x81 %u): \xD0\xB5\xD0\xBC\xD1\x83 \xD0\xBD\xD1\x83\xD0\xB6\xD0\xBD\xD0\xBE \xD0\xBE\xD0\xB1\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xB8\xD1\x82\xD1\x8C \xD0\xBC\xD0\xBE\xD0\xB4.",
                      (unsigned)ns.errorArg, (unsigned)coop::PROTOCOL_VERSION);
            break;
        case coop::NET_ERR_SERVER_FULL:
            return "\xD0\x9E\xD1\x82\xD0\xBA\xD0\xBB\xD0\xBE\xD0\xBD\xD1\x91\xD0\xBD \xD0\xB8\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBA: \xD0\xB2\xD1\x81\xD0\xB5 3 \xD0\xBC\xD0\xB5\xD1\x81\xD1\x82\xD0\xB0 \xD0\xB7\xD0\xB0\xD0\xBD\xD1\x8F\xD1\x82\xD1\x8B.";
    }
    b[sizeof(b) - 1] = '\0';
    if (b[0]) return b;
    if (wp == COOP_WORLD_FAILED)
        return "\xD0\x9D\xD0\xB5 \xD1\x83\xD0\xB4\xD0\xB0\xD0\xBB\xD0\xBE\xD1\x81\xD1\x8C \xD0\xBF\xD0\xBE\xD0\xBB\xD1\x83\xD1\x87\xD0\xB8\xD1\x82\xD1\x8C \xD0\xB8\xD0\xBB\xD0\xB8 \xD0\xB7\xD0\xB0\xD0\xB3\xD1\x80\xD1\x83\xD0\xB7\xD0\xB8\xD1\x82\xD1\x8C \xD0\xBC\xD0\xB8\xD1\x80 \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD0\xB0. \xD0\x9E\xD1\x82\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB8\xD1\x82\xD0\xB5\xD1\x81\xD1\x8C \xD0\xB8 \xD0\xBF\xD0\xBE\xD0\xB4\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB8\xD1\x82\xD0\xB5\xD1\x81\xD1\x8C \xD1\x81\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xB0.";
    return std::string();
}

// "Copy report" body: measured facts only; '-' = not measured / not applicable.
std::string panelDiagnostics(const CoopUiSnapshot& ps, const coop::NetStatus& ns) {
    coop::NetDebugStats st;
    g_net.copyDebugStats(&st);
    std::string r;
    char b[320];
#ifdef KENSHICOOP_NET_DIAG
    const char* diagTag = " (NET DIAG)";
#else
    const char* diagTag = "";
#endif
    _snprintf(b, sizeof(b) - 1, "KenshiCoop v%s, \xD0\xBF\xD1\x80\xD0\xBE\xD1\x82\xD0\xBE\xD0\xBA\xD0\xBE\xD0\xBB %u%s\n",
              coop::COOP_BUILD_VERSION, (unsigned)coop::PROTOCOL_VERSION, diagTag);
    b[sizeof(b) - 1] = '\0'; r += b;
    _snprintf(b, sizeof(b) - 1, "\xD0\xA0\xD0\xBE\xD0\xBB\xD1\x8C: %s\n", g_cfg.isHost ? "\xD1\x85\xD0\xBE\xD1\x81\xD1\x82" : "\xD0\xBA\xD0\xBB\xD0\xB8\xD0\xB5\xD0\xBD\xD1\x82");
    b[sizeof(b) - 1] = '\0'; r += b;
    _snprintf(b, sizeof(b) - 1, "\xD0\xA2\xD1\x80\xD0\xB0\xD0\xBD\xD1\x81\xD0\xBF\xD0\xBE\xD1\x80\xD1\x82: \xD0\xB2\xD1\x8B\xD0\xB1\xD1\x80\xD0\xB0\xD0\xBD %s, \xD1\x84\xD0\xB0\xD0\xBA\xD1\x82\xD0\xB8\xD1\x87\xD0\xB5\xD1\x81\xD0\xBA\xD0\xB8 %s\n",
              g_cfg.transport == "steam" ? "Steam" : "UDP", transportTag(ns.active));
    b[sizeof(b) - 1] = '\0'; r += b;
    if (ns.phase == coop::NET_IDLE)
        _snprintf(b, sizeof(b) - 1, "\xD0\xA4\xD0\xB0\xD0\xB7\xD0\xB0 \xD1\x81\xD0\xB5\xD1\x82\xD0\xB8: %s\n", netPhaseTag(ns.phase));
    else
        _snprintf(b, sizeof(b) - 1, "\xD0\xA4\xD0\xB0\xD0\xB7\xD0\xB0 \xD1\x81\xD0\xB5\xD1\x82\xD0\xB8: %s, %lu \xD1\x81\n", netPhaseTag(ns.phase),
                  (unsigned long)((GetTickCount() - ns.phaseSinceTick) / 1000));
    b[sizeof(b) - 1] = '\0'; r += b;
    _snprintf(b, sizeof(b) - 1, "\xD0\xA4\xD0\xB0\xD0\xB7\xD0\xB0 \xD0\xBC\xD0\xB8\xD1\x80\xD0\xB0: %s\n", worldPhaseTag(ps.worldPhase));
    b[sizeof(b) - 1] = '\0'; r += b;
    if (g_cfg.isHost) {
        if (g_cfg.transport == "steam") _snprintf(b, sizeof(b) - 1, "\xD0\x9F\xD0\xBE\xD1\x80\xD1\x82: - (Steam)\n");
        else _snprintf(b, sizeof(b) - 1, "\xD0\x9F\xD0\xBE\xD1\x80\xD1\x82: %d (UDP)\n", g_cfg.port);
    } else if (g_cfg.transport == "steam") {
        if (g_cfg.steamPeer) _snprintf(b, sizeof(b) - 1, "Steam ID \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD0\xB0: %llu\n", g_cfg.steamPeer);
        else _snprintf(b, sizeof(b) - 1, "Steam ID \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD0\xB0: -\n");
    } else {
        _snprintf(b, sizeof(b) - 1, "UDP host: %s%s%s:%d\n",
                  g_cfg.ip.find(':') != std::string::npos ? "[" : "",
                  g_cfg.ip.empty() ? "-" : g_cfg.ip.c_str(),
                  g_cfg.ip.find(':') != std::string::npos ? "]" : "", g_cfg.port);
    }
    b[sizeof(b) - 1] = '\0'; r += b;
    if (ps.selfSteamId) _snprintf(b, sizeof(b) - 1, "\xD0\x9C\xD0\xBE\xD0\xB9 Steam ID: %llu\n", ps.selfSteamId);
    else _snprintf(b, sizeof(b) - 1, "\xD0\x9C\xD0\xBE\xD0\xB9 Steam ID: -\n");
    b[sizeof(b) - 1] = '\0'; r += b;
    _snprintf(b, sizeof(b) - 1, "\xD0\x98\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBA\xD0\xB8: %d/4\n", ps.playerCount);
    b[sizeof(b) - 1] = '\0'; r += b;
    for (int i = 0; i < ps.playerCount; ++i) {
        const CoopUiPlayer& p = ps.players[i];
        const char* ready = !p.worldReadyKnown ? "-" : p.worldReady ? "\xD0\xB4\xD0\xB0" : "\xD0\xBD\xD0\xB5\xD1\x82";
        _snprintf(b, sizeof(b) - 1, "  id %u%s: '%s', \xD0\xBC\xD0\xB8\xD1\x80 \xD0\xB3\xD0\xBE\xD1\x82\xD0\xBE\xD0\xB2: %s\n",
                  p.id, p.local ? " (\xD0\xB2\xD1\x8B)" : "", p.name[0] ? p.name : "-", ready);
        b[sizeof(b) - 1] = '\0'; r += b;
    }
    if (ns.host) _snprintf(b, sizeof(b) - 1, "\xD0\x9E\xD0\xB6\xD0\xB8\xD0\xB4\xD0\xB0\xD1\x8E\xD1\x82 \xD0\xB2\xD1\x85\xD0\xBE\xD0\xB4\xD0\xB0: %u\n", (unsigned)ns.pendingHandshakes);
    else         _snprintf(b, sizeof(b) - 1, "\xD0\x9F\xD0\xBE\xD0\xBF\xD1\x8B\xD1\x82\xD0\xBE\xD0\xBA \xD0\xBF\xD0\xBE\xD0\xB4\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB5\xD0\xBD\xD0\xB8\xD1\x8F: %u\n", (unsigned)ns.connectAttempts);
    b[sizeof(b) - 1] = '\0'; r += b;
    if (st.sampleTickMs) {
        char rtt[32] = "-";
        if (st.connectedPeers) {
            _snprintf(rtt, sizeof(rtt) - 1, "%lu \xD0\xBC\xD1\x81",
                      (unsigned long)st.maxRttMs);
            rtt[sizeof(rtt) - 1] = '\0';
        }
        _snprintf(b, sizeof(b) - 1,
                  "Native send: %lu B/s\nNative receive: %lu B/s\nRTT (max): %s\n"
                  "Pending game/state/bulk: %lu/%lu/%lu B\nUnacked reliable: %lu B\nNative connections: %lu\n",
                  (unsigned long)st.sentBytesPerSec, (unsigned long)st.recvBytesPerSec, rtt,
                  (unsigned long)st.pendingReliableBytes, (unsigned long)st.pendingStateBytes,
                  (unsigned long)st.pendingBulkBytes, (unsigned long)st.unackedReliableBytes,
                  (unsigned long)st.connectedPeers);
    } else {
        _snprintf(b, sizeof(b) - 1,
                  "Native send/receive: -\nRTT (max): -\nPending game/state/bulk: -\nUnacked reliable: -\nNative connections: -\n");
    }
    b[sizeof(b) - 1] = '\0'; r += b;
    if (ns.error != coop::NET_ERR_NONE)
        _snprintf(b, sizeof(b) - 1, "\xD0\x9E\xD1\x88\xD0\xB8\xD0\xB1\xD0\xBA\xD0\xB0 \xD1\x81\xD0\xB5\xD1\x82\xD0\xB8: #%d %s\n", (int)ns.error,
                  ns.errorRaw[0] ? ns.errorRaw : "-");
    else if (!g_panelStartError.empty())
        _snprintf(b, sizeof(b) - 1, "\xD0\x9E\xD1\x88\xD0\xB8\xD0\xB1\xD0\xBA\xD0\xB0 \xD1\x81\xD0\xB5\xD1\x82\xD0\xB8: \xD0\xB7\xD0\xB0\xD0\xBF\xD1\x83\xD1\x81\xD0\xBA \xD0\xBE\xD1\x82\xD0\xBA\xD0\xBB\xD0\xBE\xD0\xBD\xD1\x91\xD0\xBD \xD0\xB4\xD0\xBE \xD1\x81\xD1\x82\xD0\xB0\xD1\x80\xD1\x82\xD0\xB0 \xD1\x81\xD0\xB5\xD1\x82\xD0\xB8\n");
    else
        _snprintf(b, sizeof(b) - 1, "\xD0\x9E\xD1\x88\xD0\xB8\xD0\xB1\xD0\xBA\xD0\xB0 \xD1\x81\xD0\xB5\xD1\x82\xD0\xB8: -\n");
    b[sizeof(b) - 1] = '\0'; r += b;
    if (ps.totalBytes)
        _snprintf(b, sizeof(b) - 1, "\xD0\x9F\xD0\xB5\xD1\x80\xD0\xB5\xD0\xB4\xD0\xB0\xD1\x87\xD0\xB0 \xD0\xBC\xD0\xB8\xD1\x80\xD0\xB0: %I64u/%I64u \xD0\x91\n",
                  (unsigned __int64)ps.receivedBytes, (unsigned __int64)ps.totalBytes);
    else
        _snprintf(b, sizeof(b) - 1, "\xD0\x9F\xD0\xB5\xD1\x80\xD0\xB5\xD0\xB4\xD0\xB0\xD1\x87\xD0\xB0 \xD0\xBC\xD0\xB8\xD1\x80\xD0\xB0: -\n");
    b[sizeof(b) - 1] = '\0'; r += b;
    _snprintf(b, sizeof(b) - 1, "Native authentication: %d; relay availability: %d\n"
              "Native byte rates/queue measurements; packet rates are not supplied by provider ABI%u.\n"
              "Direct UDP is encrypted without identity authentication; two-account Steam P2P remains unverified.",
              ns.authentication, ns.relayAvailability, (unsigned)COOP_NET_ABI_VERSION);
    b[sizeof(b) - 1] = '\0'; r += b;
    return r;
}

#ifdef KENSHICOOP_HARNESS
bool ordinaryCaptionStarts(const MyGUI::UString& text, const char* prefix,
                           bool ignoreCase = false) {
    for (size_t i = 0; prefix[i]; ++i) {
        if (i >= text.size()) return false;
        unsigned int actual = text[i], expected = (unsigned char)prefix[i];
        if (ignoreCase) {
            if (actual >= 'A' && actual <= 'Z') actual += 'a' - 'A';
            if (expected >= 'A' && expected <= 'Z') expected += 'a' - 'A';
        }
        if (actual != expected) return false;
    }
    return true;
}

MyGUI::Button* ordinaryNativeButton(MyGUI::Widget* root, const char* caption,
                                   const char* requiredMessage) {
    MyGUI::Widget* pending[1024];
    size_t next = 0, count = 1;
    pending[0] = root;
    bool message = requiredMessage == 0;
    const size_t captionLength = std::strlen(caption);
    MyGUI::Button* result = 0;
    while (next < count) {
        MyGUI::Widget* widget = pending[next++];
        if (!widget || !widget->getInheritedVisible()) continue;
        MyGUI::TextBox* text = widget->castType<MyGUI::TextBox>(false);
        if (requiredMessage && text &&
            ordinaryCaptionStarts(text->getCaption(), requiredMessage)) message = true;
        MyGUI::Button* button = widget->castType<MyGUI::Button>(false);
        if (button && button->getCaption().size() == captionLength &&
            ordinaryCaptionStarts(button->getCaption(), caption, true)) {
            bool enabled = true;
            for (MyGUI::Widget* ancestor = button; ancestor; ancestor = ancestor->getParent())
                if (!ancestor->getEnabled()) { enabled = false; break; }
            if (enabled) {
                if (result) return 0;
                result = button;
            }
        }
        const size_t children = widget->getChildCount();
        for (size_t child = 0; child < children; ++child) {
            if (count == sizeof(pending) / sizeof(pending[0])) return 0;
            pending[count++] = widget->getChildAt(child);
        }
    }
    return message ? result : 0;
}

MyGUI::Button* ordinaryEditorConfirmButton() {
    if (!::gui || !::gui->characterEditor) return 0;
    return ordinaryNativeButton(::gui->characterEditor->mMainWidget, "Confirm", 0);
}

MyGUI::Button* ordinaryNewCharacterWarningYes(
    MyGUI::Widget* const* before, size_t beforeCount) {
    MyGUI::Button* result = 0;
    MyGUI::EnumeratorWidgetPtr roots = MyGUI::Gui::getInstance().getEnumerator();
    while (roots.next()) {
        MyGUI::Widget* root = roots.current();
        bool existed = false;
        for (size_t i = 0; i < beforeCount; ++i)
            if (before[i] == root) { existed = true; break; }
        if (existed) continue;
        MyGUI::Button* yes = ordinaryNativeButton(root, "Yes",
            "There are other characters whose appearance");
        if (yes) {
            if (result) return 0;
            result = yes;
        }
    }
    return result;
}

#if defined(KENSHICOOP_NET_DIAG)
// Offline diagnostics use the ordinary command channel, never a network load.
bool offlineRestoreDiagnostic() {
    const char* value = getenv("KENSHICOOP_HARNESS_OFFLINE_RESTORE");
    return value && strcmp(value, "1") == 0;
}
std::string g_offlineRestoreSave;
unsigned int g_offlineRestoreSequence = 0, g_offlineRestoreGeneration = 0;
DWORD g_offlineRestoreIssued = 0;
bool g_offlineRestorePumped = false;

bool offlineRestoreIdle() {
    return !g_net.isRunning() && !g_peerPresent && !g_peerCount &&
        !g_session.worldLoadIssued && !g_session.pendingReadyLoadId &&
        !g_session.readyLoadId && !g_session.worldFromHost &&
        !g_bootstrapArmed && g_savePending.empty() &&
        g_loadXferPending.empty() && g_loadAfterCommit.empty() &&
        !coop::savexfer::receiving() && !coop::savexfer::sending() &&
        !coop::savexfer::watching();
}

bool offlineRestoreSaveExists(const char* name) {
    const size_t length = strlen(name);
    if (!length || length > 80) return false;
    for (size_t i = 0; i < length; ++i)
        if (!((name[i] >= 'a' && name[i] <= 'z') ||
              (name[i] >= 'A' && name[i] <= 'Z') ||
              (name[i] >= '0' && name[i] <= '9') ||
              name[i] == '-' || name[i] == '_')) return false;
    const std::string folder = coop::savexfer::saveFolderFor(name);
    const DWORD attributes = GetFileAttributesA(folder.c_str());
    const DWORD quick = GetFileAttributesA((folder + "\\quick.save").c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) &&
        !(attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
        quick != INVALID_FILE_ATTRIBUTES &&
        !(quick & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

// Called only after native work at the title/end-of-tick safe point. No world
// pointer is read after execute(), which can synchronously destroy that world.
void tickOfflineRestore(GameWorld* gw) {
    if (!offlineRestoreDiagnostic() || g_offlineRestoreSave.empty()) return;
    const char* event = 0;
    if (!offlineRestoreIdle()) {
        event = "ABORT_SESSION";
    } else if (!g_offlineRestoreIssued) {
        if (!coop::engine::savesReady() || coop::engine::saveMgrSignal(0) != 0)
            event = "REJECT_BUSY";
        else if (!offlineRestoreSaveExists(g_offlineRestoreSave.c_str()) ||
                 !coop::engine::loadSave(g_offlineRestoreSave))
            event = "LOAD_FAILED";
        else {
            g_offlineRestoreIssued = GetTickCount();
            event = "LOAD_ISSUED";
        }
    } else if (coop::engine::saveMgrSignal(0) == 2 &&
               !g_swapStartTick && !g_offlineRestorePumped &&
               GetTickCount() - g_offlineRestoreIssued >= LOAD_PUMP_GRACE_MS) {
        g_offlineRestorePumped = true;
        const bool ok = coop::engine::saveMgrExecute();
        if (ok && coop::engine::saveMgrSignal(0) != 2)
            sessionResetForWorldReload();
        event = ok ? "EXECUTE_RETURN" : "EXECUTE_FAILED";
    } else if (gw && !g_swapStartTick && coop::engine::saveMgrSignal(0) == 0 &&
               coop::engine::groundItemIdentityGeneration() != g_offlineRestoreGeneration &&
               coop::engine::gameplayLive(gw)) {
        event = "WORLD_LIVE";
    }
    if (!event) return;
    char line[384];
    _snprintf(line, sizeof(line)-1,
        "OFFLINE_RESTORE seq=%u event=%s save=%s identityGeneration=%u previousGeneration=%u networkRunning=%d poseAccepted=0",
        g_offlineRestoreSequence, event, g_offlineRestoreSave.c_str(),
        coop::engine::groundItemIdentityGeneration(), g_offlineRestoreGeneration,
        g_net.isRunning() ? 1 : 0);
    line[sizeof(line)-1] = 0; coopLog(line);
    if (strcmp(event, "LOAD_ISSUED") && strcmp(event, "EXECUTE_RETURN"))
        g_offlineRestoreSave.clear();
}
#endif

// Explicitly opted-in, MAIN-only native/UI input for ordinary-start regression
// runs, plus NET_DIAG offline existing-save loads. No READY shortcuts.
void driveOrdinaryBootstrap(const CoopUiSnapshot& state) {
    static char path[MAX_PATH] = {};
    static bool initialized = false;
    static DWORD lastPoll = 0;
    static unsigned int lastSequence = 0;
    static int lastLive = -1, lastPhase = -1, lastWorldPhase = -1;
    static int lastEditor = -1, lastPairedReady = -1;
    if (!initialized) {
        initialized = true;
        DWORD n = GetEnvironmentVariableA("KENSHICOOP_ORDINARY_BOOTSTRAP_FILE",
                                         path, sizeof(path));
        if (!n || n >= sizeof(path)) path[0] = 0;
    }
    if (!path[0] || !g_cfg.save.empty() || g_cfg.autoConnect ||
        !g_cfg.scenario.empty() || g_cfg.testSeconds) return;
    const DWORD now = GetTickCount();
    if (now - lastPoll < 100) return;
    lastPoll = now;
    const int editor = ordinaryEditorConfirmButton() ? 1 : 0;
    int pairedReady = !g_cfg.isHost && state.running && state.peerPresent &&
        state.worldPhase == COOP_WORLD_READY ? 1 : 0;
    if (g_cfg.isHost) {
        unsigned int peers = 0;
        bool allReady = true;
        for (int i = 0; i < state.playerCount && i < 4; ++i) {
            const CoopUiPlayer& player = state.players[i];
            if (player.local) continue;
            ++peers;
            if (!player.worldReadyKnown || !player.worldReady) allReady = false;
        }
        pairedReady = state.running && peers && allReady ? 1 : 0;
    }
    if (lastLive != (int)g_gameStarted || lastPhase != state.phase ||
        lastWorldPhase != state.worldPhase || lastEditor != editor ||
        lastPairedReady != pairedReady) {
        lastLive = g_gameStarted ? 1 : 0;
        lastPhase = state.phase;
        lastWorldPhase = state.worldPhase;
        lastEditor = editor;
        lastPairedReady = pairedReady;
        char b[384];
        _snprintf(b, sizeof(b)-1,
            "ORDINARY_BOOTSTRAP STATE live=%d identityGeneration=%u phase=%d worldPhase=%d editorReady=%d pairedReady=%d loadId=%u readyLoadId=%u saveEmpty=1 autoconnect=0 scenarioEmpty=1 testSeconds=0",
            lastLive, coop::engine::groundItemIdentityGeneration(),
            lastPhase, lastWorldPhase, editor, pairedReady,
            g_cfg.isHost ? g_loadIdOut : g_session.pendingReadyLoadId,
            g_session.readyLoadId);
        b[sizeof(b)-1] = 0; coopLog(b);
    }
    FILE* file = fopen(path, "rb");
    if (!file) return;
    char request[256];
    const size_t count = fread(request, 1, sizeof(request)-1, file);
    const bool complete = !ferror(file) && feof(file);
    fclose(file);
    if (!complete || !count) return;
    request[count] = 0;
    unsigned int sequence = 0;
    char action[32] = {}, argument[96] = {}, extra = 0;
    const int fields = sscanf(request, "%u %31s %95s %c",
                              &sequence, action, argument, &extra);
    if (fields < 2 || sequence != lastSequence + 1) return;
    lastSequence = sequence;
    bool issued = false;
#if defined(KENSHICOOP_NET_DIAG)
    if (fields == 3 && strcmp(action, "LOAD_SAVE") == 0) {
        issued = offlineRestoreDiagnostic() && offlineRestoreIdle() &&
            !g_scenario && !g_scenarioStarted && !g_scenarioDoneTick &&
            (!::gui || !::gui->characterEditor) &&
            g_offlineRestoreSave.empty() && !g_swapStartTick &&
            !g_loadPumpArmTick && coop::engine::savesReady() &&
            coop::engine::saveMgrSignal(0) == 0 &&
            offlineRestoreSaveExists(argument);
        if (issued) {
            g_offlineRestoreSave = argument;
            g_offlineRestoreSequence = sequence;
            g_offlineRestoreGeneration = coop::engine::groundItemIdentityGeneration();
            g_offlineRestoreIssued = 0;
            g_offlineRestorePumped = false;
        }
    } else if (fields == 2 && strcmp(action, "NEST_RESTORE_OFF") == 0) {
        issued = SetEnvironmentVariableA("KENSHICOOP_ENV_NEST_RESTORE_SAVED_Y", "0") != 0;
        if (issued) coopLog("ORDINARY_BOOTSTRAP NEST_RESTORE_OFF savedY=0");
    } else
#endif
    if (fields == 2 && strcmp(action, "ARM_ENVIRONMENT_VISIT") == 0 &&
        !g_gameStarted && !g_net.isRunning() && !g_scenario &&
        !g_scenarioStarted && !g_scenarioDoneTick) {
        // Observe a real NEWGAME/ordinary UI connection using the existing
        // strict scenario. Do not reset its native gameplay admission clock
        // or turn this into autoload/autoconnect.
        g_scenario = coop::makeScenario("environment_items_full_room_visit");
        issued = g_scenario != 0;
        if (issued)
            coopLog("ORDINARY_BOOTSTRAP SCENARIO_ARMED environment_items_full_room_visit beforeGameplay=1 admissionClockReset=0");
    } else if (fields == 3 && strcmp(action, "NEW_GAME") == 0 &&
        !g_gameStarted && !g_net.isRunning() && g_cfg.isHost &&
        coop::engine::groundItemIdentityGeneration()) {
        typedef TitleScreen* (__fastcall* TitleFn)();
        typedef void (__fastcall* WindowFn)(NewGameWindow*, MyGUI::Widget*);
        typedef SaveManager* (__fastcall* GetFn)();
        TitleFn titleGet = (TitleFn)KenshiLib::GetRealAddress(&TitleScreen::getSingleton);
        WindowFn show = (WindowFn)KenshiLib::GetRealAddress(&NewGameWindow::showWindow);
        WindowFn next = (WindowFn)KenshiLib::GetRealAddress(&NewGameWindow::nextStart);
        WindowFn start = (WindowFn)KenshiLib::GetRealAddress(&NewGameWindow::newGameStart);
        GetFn get = (GetFn)KenshiLib::GetRealAddress(&SaveManager::getSingleton);
        SaveManager* manager = get ? get() : 0;
        TitleScreen* title = titleGet ? titleGet() : 0;
        NewGameWindow* window = title ? title->newGameWindow : 0;
        if (manager && !manager->signal && window && show && next && start) {
            show(window, 0); // native title-menu selector setup
            const size_t count = window->startsData.size();
            if (count && count <= 256 && window->currentStart >= 0 &&
                (size_t)window->currentStart < count) {
                for (size_t step = 0; step < count; ++step) {
                    if (window->startsData.size() != count) break;
                    const int selected = window->currentStart;
                    if (selected < 0 || (size_t)selected >= count ||
                        !window->startsData[selected]) break;
                    if (window->startsData[selected]->stringID == argument) {
                        const std::string selectedId = window->startsData[selected]->stringID;
                        start(window, 0); // native selected-start callback, once
                        issued = manager->signal == SaveManager::NEWGAME;
                        char b[256];
                        _snprintf(b, sizeof(b)-1,
                            "ORDINARY_BOOTSTRAP NATIVE_NEW_GAME startId=%s signal=%d currentSave='%s' identityGeneration=%u",
                            selectedId.c_str(), manager->signal, manager->currentGame.c_str(),
                            coop::engine::groundItemIdentityGeneration());
                        b[sizeof(b)-1] = 0; coopLog(b);
                        break;
                    }
                    next(window, 0);
                }
            }
        }
    } else if (fields == 2 && strcmp(action, "ACCEPT_CHARACTER") == 0 &&
               ::gui && ::gui->characterEditor && !g_net.isRunning()) {
        MyGUI::Button* confirm = ordinaryEditorConfirmButton();
        typedef bool (__cdecl* HasModalFn)();
        MyGUI::Gui* nativeGui = MyGUI::Gui::getInstancePtr();
        HasModalFn hasModal = (HasModalFn)KenshiLib::GetRealAddress(
            &MessageBoxManager::hasModalMessage);
        MyGUI::Widget* rootsBefore[128];
        size_t beforeCount = 0;
        bool rootsComplete = nativeGui != 0;
        if (nativeGui) {
            MyGUI::EnumeratorWidgetPtr roots = nativeGui->getEnumerator();
            while (roots.next()) {
                if (beforeCount == sizeof(rootsBefore) / sizeof(rootsBefore[0])) {
                    rootsComplete = false; break;
                }
                rootsBefore[beforeCount++] = roots.current();
            }
        }
        if (confirm && hasModal && rootsComplete && !hasModal()) {
            CharacterEditWindow* editor = ::gui->characterEditor;
            char editorProbe[192];
            _snprintf(editorProbe, sizeof(editorProbe)-1,
                "ORDINARY_BOOTSTRAP CHARACTER_EDITOR nativeConfirmEnabled=1 raceDataPresent=%d entityUpdated=%d updatePending=%d selected=%d",
                editor->raceData ? 1 : 0, editor->characterEntityUpdated ? 1 : 0,
                editor->requestUpdateLiveObject ? 1 : 0, editor->currentCharacterIdx);
            editorProbe[sizeof(editorProbe)-1] = 0; coopLog(editorProbe);
            confirm->eventMouseButtonClick(confirm); // real enabled native Confirm button
            issued = true;
            // Only acknowledge the specific warning newly created by Confirm;
            // native validation errors are not dismissed or converted to READY.
            if (::gui && ::gui->characterEditor == editor && hasModal()) {
                MyGUI::Button* yes = ordinaryNewCharacterWarningYes(rootsBefore, beforeCount);
                if (yes) yes->eventMouseButtonClick(yes);
                coopLog(yes
                    ? "ORDINARY_BOOTSTRAP CHARACTER_WARNING nativeYesButton=1 invoked=1"
                    : "ORDINARY_BOOTSTRAP CHARACTER_WARNING nativeYesButton=1 invoked=0");
            }
        }
    } else if (fields == 2 && strcmp(action, "CONNECT") == 0 &&
               !g_net.isRunning() && (!g_cfg.isHost || g_gameStarted) &&
               (!::gui || !::gui->characterEditor)) {
        typedef int (__cdecl* StartFn)(int, int);
        HMODULE module = GetModuleHandleA("KenshiCoopUI.dll");
        StartFn start = module ? (StartFn)GetProcAddress(
            module, "KenshiCoopUI_HarnessStart") : 0;
        issued = start && start(state.isHost, state.transportSel == 0 ? 1 : 0) != 0;
    }
    char b[192];
    _snprintf(b, sizeof(b)-1,
        "ORDINARY_BOOTSTRAP COMMAND seq=%u action=%s result=%s",
        sequence, action, issued ? "ISSUED" : "REJECT");
    b[sizeof(b)-1] = 0; coopLog(b);
}
#endif

// Co-op session panel (F2) + status banner, both drawn by the optional
// KenshiCoopUI.dll. Interactive sessions only - the unattended harness
// (scenario / self-exit timer) never touches the panel, and keeping the GUI
// stack out of those runs avoids perturbing the scenario oracles. The provider
// is SEH-guarded by UiModule and touches only GUI + input, so it is safe
// wherever the GUI stack is up - it needs no world, which is why this takes no
// GameWorld*. Driven from BOTH the in-game mainLoop_hook and the title-screen
// titleUpdate_hook so a join can go ONLINE (and copy/paste Steam IDs) straight
// from the main menu, and so the banner reports status there too. The one
// command the UI queued runs here, after its tick returned, on the main thread.
void coopPanelDrive() {
    if (!(g_cfg.scenario.empty() && g_cfg.testSeconds == 0)) {
        static bool uiSettled = false;
        if (!uiSettled) {
            coop::updater::RuntimeImageLoadGuard omittedUi(true);
            uiSettled = true;
        }
        return;
    }
    coop::NetStatus ns;
    g_net.copyStatus(&ns);

    CoopUiSnapshot ps;
    memset(&ps, 0, sizeof(ps));
    ps.structSize   = sizeof(ps);
    ps.selfSteamId = ns.selfSteamId ? ns.selfSteamId :
        (g_cfg.transport == "steam" ? coop::steaminvite::selfId() : 0);
    ps.peerSteamId  = g_cfg.steamPeer;
    ps.udpIp        = g_cfg.ip.c_str();
    ps.udpPort      = g_cfg.port;
    ps.playerName   = g_cfg.playerName.c_str();
    ps.running      = g_net.isRunning() ? 1 : 0;
    ps.peerPresent  = g_peerPresent ? 1 : 0;
    ps.isHost       = g_cfg.isHost ? 1 : 0;
    ps.transportSel = (g_cfg.transport == "steam") ? 0 : 1;
    ps.busy            = ps.running;
    ps.activeTransport = (int)ns.active;
    ps.phase           = panelNetPhase(ns);
    ps.worldPhase      = panelWorldPhase(ns);
    fillPanelPlayers(ps, ns);
    ps.sessionGeneration = ns.sessionGeneration;

    // World-sync progress. Byte counts only while the host's world streams in.
    std::string transfer;
    char tb[160];
    tb[0] = '\0';
    switch (ps.worldPhase) {
        case COOP_WORLD_RECEIVING: {
            unsigned __int64 got = coop::savexfer::recvBytes();
            unsigned __int64 tot = coop::savexfer::recvTotalBytes();
            ps.receivedBytes = got;
            ps.totalBytes    = tot;
            int pct = (tot > 0) ? (int)((got * 100) / tot) : 0;
            if (pct > 100) pct = 100;
            _snprintf(tb, sizeof(tb) - 1, "\xD0\x9F\xD0\xBE\xD0\xBB\xD1\x83\xD1\x87\xD0\xB5\xD0\xBD\xD0\xB8\xD0\xB5 \xD0\xBC\xD0\xB8\xD1\x80\xD0\xB0 \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD0\xB0: %d%% (%.1f/%.1f \xD0\x9C\xD0\x91)", pct,
                      (double)got / (1024.0 * 1024.0), (double)tot / (1024.0 * 1024.0));
            break;
        }
        case COOP_WORLD_PREPARING:
            if (!g_cfg.isHost)       _snprintf(tb, sizeof(tb) - 1, "\xD0\xA5\xD0\xBE\xD1\x81\xD1\x82 \xD0\xB3\xD0\xBE\xD1\x82\xD0\xBE\xD0\xB2\xD0\xB8\xD1\x82 \xD0\xBC\xD0\xB8\xD1\x80 \xD0\xB4\xD0\xBB\xD1\x8F \xD0\xBF\xD0\xB5\xD1\x80\xD0\xB5\xD0\xB4\xD0\xB0\xD1\x87\xD0\xB8...");
            else if (g_bootstrapArmed) _snprintf(tb, sizeof(tb) - 1, "\xD0\xA1\xD0\xBE\xD1\x85\xD1\x80\xD0\xB0\xD0\xBD\xD0\xB5\xD0\xBD\xD0\xB8\xD0\xB5 \xD0\xBC\xD0\xB8\xD1\x80\xD0\xB0 \xD0\xB4\xD0\xBB\xD1\x8F \xD0\xBF\xD0\xBE\xD0\xB4\xD0\xBA\xD0\xBB\xD1\x8E\xD1\x87\xD0\xB8\xD0\xB2\xD1\x88\xD0\xB5\xD0\xB3\xD0\xBE\xD1\x81\xD1\x8F \xD0\xB8\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBA\xD0\xB0...");
            else                     _snprintf(tb, sizeof(tb) - 1, "\xD0\x9F\xD0\xB5\xD1\x80\xD0\xB5\xD0\xB4\xD0\xB0\xD1\x87\xD0\xB0 \xD0\xBC\xD0\xB8\xD1\x80\xD0\xB0 \xD0\xB8\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBA\xD0\xB0\xD0\xBC...");
            break;
        case COOP_WORLD_LOADING:
            _snprintf(tb, sizeof(tb) - 1, g_cfg.isHost ? "\xD0\x97\xD0\xB0\xD0\xB3\xD1\x80\xD1\x83\xD0\xB7\xD0\xBA\xD0\xB0 \xD0\xBC\xD0\xB8\xD1\x80\xD0\xB0..." : "\xD0\x97\xD0\xB0\xD0\xB3\xD1\x80\xD1\x83\xD0\xB7\xD0\xBA\xD0\xB0 \xD0\xBC\xD0\xB8\xD1\x80\xD0\xB0 \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD0\xB0...");
            break;
        default:
            // A mid-game coordinated-save copy (not the world itself).
            if (!g_cfg.isHost && ps.running && coop::savexfer::receiving()) {
                unsigned __int64 got = coop::savexfer::recvBytes();
                unsigned __int64 tot = coop::savexfer::recvTotalBytes();
                int pct = (tot > 0) ? (int)((got * 100) / tot) : 0;
                if (pct > 100) pct = 100;
                _snprintf(tb, sizeof(tb) - 1, "\xD0\x9A\xD0\xBE\xD0\xBF\xD0\xB8\xD1\x80\xD0\xBE\xD0\xB2\xD0\xB0\xD0\xBD\xD0\xB8\xD0\xB5 \xD1\x81\xD0\xBE\xD1\x85\xD1\x80\xD0\xB0\xD0\xBD\xD0\xB5\xD0\xBD\xD0\xB8\xD1\x8F \xD1\x85\xD0\xBE\xD1\x81\xD1\x82\xD0\xB0: %d%%", pct);
            }
            break;
    }
    tb[sizeof(tb) - 1] = '\0';
    transfer = tb;
    ps.transferDetail = transfer.empty() ? (const char*)0 : transfer.c_str();

    const std::string detail = panelDetailText(ps, ns);
    ps.detail = detail.c_str();
    const std::string error = panelErrorText(ns, ps.worldPhase);
    ps.errorDetail = error.empty() ? (const char*)0 : error.c_str();
    // Network rates are sampled once a second; do not rebuild the multi-line
    // diagnostic report on every gameplay/render tick.
    static std::string diag;
    static DWORD diagTick = 0;
    static coop::NetStatus diagStatus;
    static int diagWorld = COOP_WORLD_NONE;
    static int diagHost = 0;
    static int diagTransport = -1, diagPort = 0;
    const DWORD now = GetTickCount();
    if (diag.empty() || (DWORD)(now - diagTick) >= 1000 ||
        memcmp(&diagStatus, &ns, sizeof(ns)) != 0 || diagWorld != ps.worldPhase ||
        diagHost != ps.isHost || diagTransport != ps.transportSel || diagPort != ps.udpPort) {
        diag = panelDiagnostics(ps, ns);
        diagTick = now;
        diagStatus = ns;
        diagWorld = ps.worldPhase;
        diagHost = ps.isHost;
        diagTransport = ps.transportSel;
        diagPort = ps.udpPort;
    }
    ps.diagnosticsDetail = diag.c_str();

    // Build identity in the panel title. Built once: neither value can change
    // while the process lives, and the panel only rebuilds when a string differs.
    // Protocol rides along with the release id because IT is what actually gates
    // a connection - "v0.52" tells two players they differ, "proto 58" tells them
    // that is why the handshake refused.
    static char verBuf[48];
    if (verBuf[0] == '\0') {
#ifdef KENSHICOOP_NET_DIAG
        _snprintf(verBuf, sizeof(verBuf) - 1, "v%s - proto %u - NET DIAG",
                  coop::COOP_BUILD_VERSION, (unsigned)coop::PROTOCOL_VERSION);
#else
        _snprintf(verBuf, sizeof(verBuf) - 1, "v%s - proto %u",
                  coop::COOP_BUILD_VERSION, (unsigned)coop::PROTOCOL_VERSION);
#endif
        verBuf[sizeof(verBuf) - 1] = '\0';
    }
    ps.versionText = verBuf;

    // Self-update line. Only surfaced when there is something to DO about it -
    // an installed update waiting on a restart, or a failure. "Up to date" and
    // "checking..." would just push the connection status off the one debug line
    // the panel has, every launch, for no decision.
    ps.updateDetail = 0;
    if (coop::updater::restartRequired()) ps.updateDetail = coop::updater::status();
    else {
        const char* us = coop::updater::status();
        if (us && (strstr(us, "failed") || strstr(us, "REJECTED") ||
                   strstr(us, "available") || strstr(us, "incomplete") ||
                   strstr(us, "downloading") || strstr(us, "updated")))
            ps.updateDetail = us;
    }


    CoopUiCommand cmd;
    coop::uimodule::tick(&ps, &cmd);
#ifdef KENSHICOOP_HARNESS
    driveOrdinaryBootstrap(ps);
#endif
    cmd.settings.udpIp[sizeof(cmd.settings.udpIp) - 1] = '\0';
    cmd.settings.playerName[sizeof(cmd.settings.playerName) - 1] = '\0';
    switch (cmd.kind) {
        case COOP_UI_REMEMBER:
            rememberUiSettings(cmd.settings);
            break;
        case COOP_UI_CONNECT:
            if (!g_net.isRunning())
                coopUiConnect(cmd.settings.isHost != 0, cmd.settings.useSteam != 0, 0,
                              &cmd.settings);
            else
                coopErr("[coop-ui] ignored CONNECT while a session is live");
            break;
        case COOP_UI_DISCONNECT:
            coopUiDisconnect();
            break;
    }
}

// Main-thread tick hook: the one safe point where we touch game state.
// ---------------------------------------------------------------------------
// TickPipeline stages (Phase 3). mainLoop_hook drives these in a fixed order
// every frame; each stage was lifted VERBATIM out of the old monolithic hook,
// so per-tick behavior is unchanged - the hook now reads as an explicit
// sequence. All stages share the file-static plugin globals (g_cfg, g_repl,
// g_net, g_inbound, ...) and are defined here, just before the hook that uses
// them, so no forward declarations are needed.
// ---------------------------------------------------------------------------

// Protocol 32 world-swap edge detection. Runs FIRST so the reload edge (and,
// under load-sync, the session reset) lands before any sync code touches
// pointers from the torn-down world this tick.
void tickWorldSwapEdge(GameWorld* gw) {
    if (g_gameStarted) {
        bool live = coop::engine::gameplayLive(gw);
        if (!live && g_swapStartTick == 0) {
            g_swapStartTick = GetTickCount();
            g_swapHookTicks = 0;
            coopLog("[load] WORLD-SWAP begin (gameplay went non-live)");
        } else if (!live) {
            ++g_swapHookTicks; // probe evidence: does the hook tick during the load screen?
        } else if (g_swapStartTick != 0) {
            DWORD swapMs = GetTickCount() - g_swapStartTick;
            g_swapStartTick = 0;
            char b[160];
            if (swapMs < SWAP_MIN_MS) {
                _snprintf(b, sizeof(b) - 1,
                          "[load] WORLD-FLICKER ms=%lu (ignored, below reload threshold)",
                          (unsigned long)swapMs);
                b[sizeof(b) - 1] = '\0'; coopLog(b);
            } else {
                _snprintf(b, sizeof(b) - 1,
                          "[load] WORLD-RELOAD swapMs=%lu hookTicksDuringSwap=%u",
                          (unsigned long)swapMs, (unsigned)g_swapHookTicks);
                b[sizeof(b) - 1] = '\0'; coopLog(b);
                // Session reset (protocol 32): centralized order (repl maps then
                // inbound queues). Peer presence + suppression levers survive.
                if (g_cfg.loadSync)
                    sessionResetForWorldReload();
                noteJoinWorldLive();

            }
        }
    }
}

// Test-scene setup: host spawns the controlled scene ONCE, a few seconds after
// gameplay starts, then leaves the game running so the user can arrange the pose
// (e.g. seat the character) and SAVE. Baking it into a save gives the chair/NPC
// save-stable hands that resolve on both clients.
void tickSetupScene(GameWorld* gw) {
    if (!g_setupDone && !g_cfg.setupScene.empty() && g_cfg.isHost && gw &&
        g_gameStarted && (GetTickCount() - g_gameStartTick) >= SETUP_DELAY_MS) {
        g_setupDone = true;
        if (g_cfg.setupScene == "craft") {
            // Crafting/gathering (Stage 3a): spawn a work fixture + an NPC and force
            // the NPC to work it, so the host streams the work task. Both clients
            // load the baked save, so the fixture has save-stable hands on both.
            coop::engine::setupCraftScene(gw);
        } else if (g_cfg.setupScene == "down") {
            // Body-state (Stage 2) BAKE: spawn a non-squad world NPC and ragdoll it,
            // so the user can SAVE a 'down1' that both clients then load.
            coop::engine::setupDownScene(gw);
        } else if (g_cfg.setupScene == "downhold") {
            // Body-state VALIDATION: the subject is already baked into the save - do
            // NOT spawn a duplicate. The periodic re-arm below keeps it down.
            coopLog("SETUP(downhold): no spawn - re-arm keeps baked down bodies down");
        } else if (g_cfg.setupScene == "duel") {
            // Combat (Stage 3c) BAKE: spawn two PEACEFUL non-squad NPCs (same faction)
            // so the user can SAVE a neutral 'duel1' that both clients load. The fight
            // is triggered live later (combat_order) so the join sees the transition.
            bool ok = coop::engine::setupDuelScene(gw);
            coopLog(ok ? "SETUP(duel): peaceful duelists spawned - SAVE 'duel1' now"
                       : "SETUP(duel): duelist spawn FAILED");
            if (ok && !g_cfg.bakeSave.empty())
                g_bakeSaveTick = GetTickCount() + 8000; // let the duelists settle/ground
        } else if (g_cfg.setupScene == "squad") {
            // Bidirectional presence (Phase 3.5) BAKE: build a SECOND player squad tab
            // so host (tab 0) and join (tab 1) each own a tab. User SAVEs e.g. 'squad1'.
            bool ok = coop::engine::setupSquadScene(gw);
            coopLog(ok ? "SETUP(squad): second squad tab built - SAVE your two-tab save now"
                       : "SETUP(squad): squad-tab build FAILED");
        } else if (g_cfg.setupScene == "splitfar") {
            // Far-apart desync fixture BAKE ('splitfar1'): park the non-leader
            // squad tab at a MEASURED remote point and save, so split_far opens
            // with the two tabs already in two different regions instead of
            // spiralling to whatever it happens to find.
            //
            // The target must be somewhere BOTH clients see population, which
            // means BAKED population. The spot where the bug was first caught
            // (-42161,1555,-2655: join enumerated 8, host 0) is exactly the
            // wrong choice - those 8 bodies existed only in the join's process,
            // so a bake, which writes the HOST's world, records an empty field
            // and the scenario has nothing to judge. Verified: baking there
            // yielded sep=9839 with popMover=0 on both sides.
            // This target held 17 NPCs on BOTH clients for a full window
            // (run 20260802_105738, hop 2), so the crowd is in the save.
            // Override with KENSHICOOP_SPLITFAR_AT="x,y,z".
            float sx = -50446.0f, sy = 841.0f, sz = -2652.0f;
            const char* at = getenv("KENSHICOOP_SPLITFAR_AT");
            if (at && *at) sscanf(at, "%f,%f,%f", &sx, &sy, &sz);
            unsigned int nm = coop::engine::setupSplitFarScene(gw, sx, sy, sz);
            char sb[176];
            _snprintf(sb, sizeof(sb) - 1,
                      "SETUP(splitfar): relocated %u member(s) to %.0f,%.0f,%.0f - SAVE 'splitfar1' now",
                      nm, sx, sy, sz);
            sb[sizeof(sb) - 1] = '\0'; coopLog(sb);
            // Longer than the other bakes: the destination zone has to stream in
            // and the relocated bodies have to ground before the save is written.
            if (nm > 0 && !g_cfg.bakeSave.empty())
                g_bakeSaveTick = GetTickCount() + 20000;
        } else if (g_cfg.setupScene == "bedcage") {
            // Bed+cage occupancy (protocol 19) BAKE: spawn a bed and a prison
            // cage near the leader so both clients load save-stable furniture
            // hands. With KENSHICOOP_BAKESAVE set the save is written
            // automatically a few seconds later (no manual menu round-trip).
            bool ok = coop::engine::setupBedCageScene(gw);
            coopLog(ok ? "SETUP(bedcage): bed + cage spawned - SAVE 'bedcage1' now"
                       : "SETUP(bedcage): spawn FAILED");
            if (ok && !g_cfg.bakeSave.empty())
                g_bakeSaveTick = GetTickCount() + 8000; // let physics/grounding settle
        } else if (g_cfg.setupScene == "pole") {
            // Prisoner-pole occupancy (protocol 19 kind=4) BAKE: spawn one
            // standing prisoner POLE in front of the leader so both clients load
            // a save-stable pole hand. The pole_put controlled test then KOs a PC
            // and setPrisonMode's it onto the pole (visibly a body ON A POLE, not
            // in a cage). With KENSHICOOP_BAKESAVE the save writes automatically.
            bool ok = coop::engine::setupPoleScene(gw);
            coopLog(ok ? "SETUP(pole): prisoner pole spawned - SAVE 'pole1' now"
                       : "SETUP(pole): spawn FAILED (no pole template? see candidates)");
            if (ok && !g_cfg.bakeSave.empty())
                g_bakeSaveTick = GetTickCount() + 8000; // let physics/grounding settle
        } else if (g_cfg.setupScene == "buffpc") {
            // Stat buff BAKE (single client): raise EVERY player-squad PC to 120 in
            // all stats, then leave the game running so the user can SAVE manually
            // (or auto-bake if KENSHICOOP_BAKESAVE is set). No coop peer required.
            unsigned int nb = coop::engine::buffAllPlayerStats(gw, 120.0f);
            char b[128];
            _snprintf(b, sizeof(b) - 1,
                      "SETUP(buffpc): buffed %u PC(s) to 120 in every stat - SAVE now", nb);
            b[sizeof(b) - 1] = '\0'; coopLog(b);
            if (nb > 0 && !g_cfg.bakeSave.empty())
                g_bakeSaveTick = GetTickCount() + 4000; // let the recalc settle
        } else if (g_cfg.setupScene == "inventory") {
            // Inventory (Phase 4a) BAKE: spawn a save-stable storage container in front
            // of the leader + seed it with items so both clients load an identical
            // container with a resolvable hand. User SAVEs e.g. 'inv1'.
            unsigned int ch[5] = { 0, 0, 0, 0, 0 };
            bool ok = coop::engine::setupInventoryScene(gw, ch);
            if (ok) { char b[160]; _snprintf(b, sizeof(b) - 1,
                "SETUP(inventory): container hand=%u,%u,%u,%u,%u - SAVE 'inv1' now",
                ch[0], ch[1], ch[2], ch[3], ch[4]); b[sizeof(b) - 1] = '\0'; coopLog(b); }
            else coopLog("SETUP(inventory): container prep FAILED");
        } else {
            RootObject* seat = 0;
            bool ok = coop::engine::spawnSeatInFront(gw, 7.0f, 0.0f, &seat);
            if (ok && seat) {
                unsigned int h[5];
                if (coop::engine::readObjectHand(seat, h))
                    { char b[160]; _snprintf(b, sizeof(b)-1,
                        "SETUP: spawned seat hand=%u,%u,%u,%u,%u",
                        h[3], h[4], h[0], h[1], h[2]); b[sizeof(b)-1]='\0'; coopLog(b); }
                else coopLog("SETUP: spawned seat (hand unread)");
            } else {
                coopLog("SETUP: seat spawn FAILED (no seat template or createBuilding faulted)");
            }
            if (g_cfg.setupScene == "npc") {
                Character* npc = coop::engine::spawnNpcInFront(gw, 2.5f, 1.0f);
                coopLog(npc ? "SETUP: spawned world NPC" : "SETUP: NPC spawn FAILED");
            }
        }
        coopLog("SETUP: scene ready - arrange the pose and SAVE the game now");
    }
}

void tickEnsureJoinSquadTab(GameWorld* gw) {
    if (g_cfg.isHost || g_joinTabClaimed || !gw) return;
    if (!g_gameStarted || !g_peerPresent) return;
    if (g_cfg.ownRanksFromEnv) { g_joinTabClaimed = true; return; }
    unsigned int lid = (unsigned int)g_net.localId();
    if (lid == 0u) return;
    if ((GetTickCount() - g_gameStartTick) < SETUP_DELAY_MS) return;
    if (!coop::engine::gameplayLive(gw)) return;

    if (g_repl.ownedSquadCount() > 0u) {
        g_joinTabClaimed = true;
        char b[96];
        _snprintf(b, sizeof(b) - 1,
                  "[squad] join already owns %u member(s), skip auto-claim",
                  g_repl.ownedSquadCount());
        b[sizeof(b) - 1] = '\0';
        coopLog(b);
        return;
    }

    unsigned int nPlayers = (unsigned int)g_peerCount + 1u;
    if (nPlayers < 2u) nPlayers = 2u;
    if (nPlayers <= lid) nPlayers = lid + 1u;
    if (nPlayers > coop::MAX_PLAYERS) nPlayers = coop::MAX_PLAYERS;
    unsigned int wireH[16][5];
    unsigned int localH[16][5];
    unsigned int nClaim = 0;
    bool ok = coop::engine::claimJoinSquadTab(gw, lid, nPlayers, wireH, localH, &nClaim);
    if (ok && nClaim > 0)
        g_repl.announceSquadClaim(g_net, g_net.localId(), wireH, localH, nClaim, nPlayers);
    ++g_joinTabTries;
    if (ok) {
        g_joinTabClaimed = true;
        char b[80];
        _snprintf(b, sizeof(b) - 1,
                  "[squad] join auto-claim issued (playerId=%u)", lid);
        b[sizeof(b) - 1] = '\0';
        coopLog(b);
    } else if (g_joinTabTries >= 3) {
        g_joinTabClaimed = true;
        coopLog("[squad] join auto-claim stopped (will not spawn replacements)");
    }
}

void tickApplyPlayerNicks(GameWorld* gw) {
    if (!gw || !g_gameStarted) return;
    if (!coop::engine::gameplayLive(gw)) return;
    if (!g_cfg.playerName.empty())
        g_repl.setPeerNick(g_net.localId(), g_cfg.playerName.c_str());
    for (coop::u32 id = 0; id < coop::MAX_PLAYERS; ++id) {
        char nm[64];
        if (g_net.copyPeerName(id, nm, sizeof(nm)))
            g_repl.setPeerNick(id, nm);
    }
    g_repl.applySquadNicks(gw, g_net.localId());

}

// Deferred auto-bake: write the fixture save once the armed settle window
// elapses. One-shot; the self-exit timer (KENSHICOOP_TEST_SECONDS) then ends
// the bake run.
void tickAutoBake() {
    if (g_bakeSaveTick != 0 && GetTickCount() >= g_bakeSaveTick) {
        g_bakeSaveTick = 0;
        bool ok = coop::engine::saveGameAs(g_cfg.bakeSave);
        char b[128];
        _snprintf(b, sizeof(b) - 1, "SETUP: auto-bake save '%s' %s",
                  g_cfg.bakeSave.c_str(), ok ? "ISSUED" : "FAILED");
        b[sizeof(b) - 1] = '\0'; coopLog(b);
    }
}

// Host re-arm + inventory-owner registration. Baked work goals / ragdoll state
// do not survive save/load and drift over time, so re-issue them on an interval;
// and (re)resolve the owned container so publishInventories streams its contents.
void tickHostRearm(GameWorld* gw) {
    // Craft re-arm (host): a baked work goal does not persist across save/load, and a
    // world worker's own AI can drift off-station. Re-issue the work goal on an
    // interval so the host keeps streaming the work task throughout the scene. The
    // call is throttled and no-ops when the worker is already on task, so it never
    // thrashes the worker's pathing. Only the 'craft' scene arms this.
    if (g_cfg.setupScene == "craft" && g_cfg.isHost && gw && g_gameStarted &&
        (GetTickCount() - g_lastCraftRearmTick) >= CRAFT_REARM_MS) {
        g_lastCraftRearmTick = GetTickCount();
        coop::engine::rearmCraftScene(gw);
    }

    // Down re-arm (host): a healthy ragdolled body recovers and stands back up, and
    // ragdoll state does not survive save/load. Re-knock the nearby non-squad bodies
    // on an interval so they stay on the ground throughout the scene. Both the bake
    // ('down') and the spawn-free validation ('downhold') arm this.
    if ((g_cfg.setupScene == "down" || g_cfg.setupScene == "downhold") &&
        g_cfg.isHost && gw && g_gameStarted &&
        (GetTickCount() - g_lastCraftRearmTick) >= CRAFT_REARM_MS) {
        g_lastCraftRearmTick = GetTickCount();
        coop::engine::rearmDownScene(gw);
    }

    // Inventory owner registration (host, Phase 4a): when inventory sync is active,
    // (re)resolve the baked storage container nearest the leader (else the leader's own
    // inventory) and register it as the owned container so publishInventories streams
    // its contents. Re-resolved on an interval because the container hand only resolves
    // once the world block has loaded. The join never registers (it reconciles).
    if (g_cfg.invSync && g_cfg.isHost && gw && g_gameStarted) {
        static DWORD lastInvReg = 0;
        if (GetTickCount() - lastInvReg >= (DWORD)CRAFT_REARM_MS) {
            lastInvReg = GetTickCount();
            unsigned int ch[5];
            if (coop::engine::pickInventoryContainer(gw, ch))
                g_repl.setOwnedContainerHand(ch);
        }
    }
}

// Scenario completion hold (harness): once a verdict is logged, keep driving the
// synced bodies on screen for the capture window, then self-exit cleanly.
void tickScenarioHold() {
#ifdef KENSHICOOP_HARNESS
    if (g_scenario && g_scenarioDoneTick != 0) {
        const DWORD holdMs = g_scenario->completionHoldMs();
        if (GetTickCount() - g_scenarioDoneTick >= holdMs) {
            char line[128];
            _snprintf(line,sizeof(line)-1,"[test] SELF-EXIT reason=scenario_verdict passed=%d holdMs=%u",
                !g_scenarioAdmissionFailed && g_scenario->passed()?1:0,(unsigned int)holdMs);
            line[sizeof(line)-1]=0;coopLog(line);
            coop::logClose();
            TerminateProcess(GetCurrentProcess(), 0);
        }
    }
#endif
}

// Phase 6: build the per-tick channel call environment (SyncContext) from the
// long-lived globals. A cheap POD rebuilt per call, so localId() is read at the
// same point it always was (byte-identical to the old loose-arg calls).
static coop::SyncContext replCtx(GameWorld* gw) {
    coop::SyncContext c;
    c.gw = gw; c.net = &g_net; c.in = &g_inbound;
    c.localId = g_net.localId(); c.isHost = g_cfg.isHost;
    return c;
}

// Replication publish (pre-engine). BIDIRECTIONAL presence: both clients stream
// their OWNED squad subset (partitioned by hand-rank) and drive the peer's; the
// host additionally streams world NPCs. Ingest received targets BEFORE the engine
// tick so apply targets are current. worldLive is sampled ONCE pre-engine by the
// caller (see the comment there); every channel is gated by its own Config knob.
void tickReplicatePublish(GameWorld* gw, bool worldLive) {
    if (worldLive) {
        coop::engine::logLoadedGroundItems(gw);
        g_repl.ingest(gw,g_inbound);
        // Phase 4a: drain received container-contents snapshots into the per-container
        // cache (reconciled after the engine tick by applyInventories).
        g_repl.ingestInv(g_inbound);
        // Both clients latch reliable transition events (KO/death/revive) for the bodies
        // they drive, before apply (a side can emit an event for its own owned body and
        // the peer that drives that body must honour it).
        g_repl.applyEvents(gw, g_inbound, g_net.localId());
    }
    if (worldLive) {
        // Reliable recruit edges precede moves of those same bodies.
        if (g_cfg.recruitSync)
            g_repl.publishRecruits(gw, g_net, g_net.localId());
        // Resolve roster ownership before the census permanently decides new tabs.
        if (g_cfg.squadSync)
            g_repl.publishSquadMoves(gw, g_net, g_net.localId());
        g_repl.publishOwned(gw, g_net, g_net.localId());
        // Phase W2: BOTH clients watch their OWNED characters for a WEAPON drop and author a
        // reliable conservation intent so the peer relocates its own copy of that weapon (a
        // weapon can't be rebuilt via the W1 proxy path). Bidirectional; gated on worldSync.
        // Ordered BEFORE publishInventories: the gear census is what tells the inventory
        // publisher a drop is still being adjudicated (wdPendingDrop), and running it first
        // means that signal is current rather than one tick stale. Otherwise a bag snapshot
        // can be authored ahead of the intent that explains it, and the peer's reconcile
        // destroys the copy the intent was going to relocate.
        if (g_cfg.xferSync || (g_cfg.invSync && (g_cfg.moneySync || g_cfg.storeSync)))
            g_repl.detectAndPublishTransfers(gw, g_net, g_net.localId());

        // Phase W3 convergence: prune ground-gear tracks whose object is gone (a stale
        // Item* is how a re-home silently no-ops, leaving the author's copy on the ground
        // as a duplicate) and finish any re-home the peer's pickup could not complete yet.
        // Ordered before publishInventories so a completed re-home ships in THIS tick's
        // snapshot; it only ever touches PEER-owned containers, so it cannot feed the
        // owned-character census above and loop.
        // Phase W1 (bidirectional): BOTH clients stream the free ground items they
        // author in their interest sphere - owner-scoped netId spaces, peer items
        // filtered by the proxy echo guard - so a join-side drop of materials/food
        // finally appears on the host. Proxies reconcile after the engine tick
        // (applyWorldItems, also both sides now).
        if (g_cfg.worldSync)
            g_repl.publishWorldItems(gw, g_net, g_net.localId());
        if (g_cfg.worldSync)
            g_repl.detectAndPublishWeaponDrops(gw, g_net, g_net.localId());
        if (g_cfg.worldSync)
            g_repl.reconcileGroundGear(gw);
        // Transfer commits must converge even when ordinary inventory sync is disabled.
        g_repl.publishDeferredInventoryCommits(gw, g_net, g_net.localId());
        // Both clients stream the contents of every squad member they OWN (host tab 0,
        // join tab 1) on content-change - bidirectional, disjoint by the same tab
        // partition as positional sync. Gated on invSync so ordinary co-op sessions add
        // no inventory traffic; the peer reconciles via applyInventories (skips own).
        if (g_cfg.invSync)
            g_repl.publishInventories(gw, g_net, g_net.localId());

        // Phase 2 (player combat + medical): owner-authoritative vitals sync for
        // player-squad members, both directions. publishMedical streams OUR
        // members' medical model (change-gated, reliable); applyMedical writes
        // received snapshots onto the peer copies we drive AND forwards any
        // local first aid administered on those copies back to their owner;
        // applyTreatments lands forwarded first aid on the bodies we own.
        // Ordered after publishOwned (they use the ownHands_ set it refreshes).
        if (g_cfg.medSync) {
            g_repl.publishMedical(gw, g_net, g_net.localId());
            g_repl.applyMedical(gw, g_inbound, g_net, g_net.localId());
            g_repl.applyTreatments(gw, g_inbound);
            // Join-dealt authoritative damage (protocol 45): the JOIN forwards the
            // damage its guarded melee would have dealt to driven world-NPC copies;
            // the HOST applies it to the real body (blood + a frontal flesh wound),
            // which the vitals stream then mirrors back. Decouples the join PC's
            // damage from its disrupted (position-driven) copy animation.
            if (g_cfg.isHost)
                g_repl.applyCombatHits(gw, g_inbound);
            else
                g_repl.publishCombatHits(gw, g_net, g_net.localId());
        }
        // Character stats sync (protocol 17): owner-authoritative CharStats
        // stream for player-squad members, both directions. publishStats
        // streams OUR members' stats (change-gated, reliable); applyStats
        // writes received snapshots onto the peer copies we drive. Ordered
        // after publishOwned (they use the ownHands_ set it refreshes).
        if (g_cfg.statsSync) {
            g_repl.publishStats(gw, g_net, g_net.localId());
            g_repl.applyStats(gw, g_inbound);
        }
        // Shared money pool (protocol 52): Kenshi keeps ONE player wallet, so
        // both players spend from one pool with the host as authority. Publish
        // samples the wallet and reports any local movement (join: a signed
        // delta, host: the authoritative total); apply folds deltas / adopts the
        // total. Ordered after publishOwned so isHostRole() reflects this tick's
        // ownership partition.
        if (g_cfg.moneySync) {
            g_repl.publishMoneyPool(replCtx(gw));
            g_repl.applyMoneyPool(replCtx(gw));
        }


    // Change-gated sampled channels (Phase 6c): faction relations (protocol 24),
    // baked doors (26), placed buildings (27), placed-building doors (28),
    // production machines (33), and research (38). Each is a self-contained
    // publish/apply pair sharing the ChangeGate policy + SyncContext; the
    // channel-descriptor registry inside driveSampledChannels owns their
    // per-channel enable, direction (symmetric detector vs host-authoritative),
    // and cadence order, so adding a sampled channel is one table row there -
    // not an edit to this tick. Ordered after recruit/squad (ownership pins)
    // and before stealth/speed/time, exactly as the explicit blocks were.
    g_repl.driveSampledChannels(replCtx(gw));
        // Stealth sync (protocol 20): the HOST is the world-detection authority
        // - it streams each DRIVEN sneaker's whoSeesMeSneaking back to the
        // sneaker's owner; every client replays received snapshots onto the
        // bodies it OWNS (the indicators render on the owner's screen). The
        // posture half lives inside applyTargets (continuous BODY_SNEAK apply).
        if (g_cfg.stealthSync) {
            if (g_cfg.isHost)
                g_repl.publishStealth(gw, g_net, g_net.localId());
            g_repl.applyStealthFeedback(gw, g_inbound);
        }
        // Game-speed sync: detect local speed clicks as REQUESTS; the host
        // last-write-wins the multiplier and an independent pause flag, then
        // broadcasts SET. Combat is sampled for diagnostics only (no 1x cap).
        // Runs after publishOwned (the combat flag samples the ownHands_ set).
        if (g_cfg.speedSync)
            g_repl.syncSpeed(gw, g_inbound, g_net, g_net.localId(), g_cfg.isHost);
        // Phase 6 (6a evidence spike): env-gated ([shackledbg]) per-character
        // shackle/lock trace. No-op unless KENSHICOOP_DEBUG_SHACKLE=1, so it is
        // free to leave in the tick for manual-session characterization.
        coop::engine::shackleDbgTick(gw, g_cfg.isHost);
        // Game-clock sync (protocol 25): the host broadcasts its absolute
        // in-game clock ~1 Hz; the join measures the offset and SLEWS - a
        // multiplier the speed layer's quiet writes fold in on top of the
        // last-write-wins effective. AFTER syncSpeed so a slew change
        // applies against this tick's speed state.
        if (g_cfg.timeSync)
            g_repl.syncTime(gw, g_inbound, g_net, g_net.localId(), g_cfg.isHost);
        // Runtime-spawn proxy replication (protocol 21): the join asks about
        // streamed hands it couldn't resolve last tick (host RUNTIME spawns)
        // and mints local proxy bodies from the host's replies; the host
        // answers requests. BEFORE the engine tick so a proxy bound this
        // frame is driven by this frame's applyTargets.
        if (g_cfg.spawnSync)
            g_repl.syncSpawns(gw, g_inbound, g_net, g_net.localId(), g_cfg.isHost);
    }
}

// Coordinated save + load (protocols 31/32) run under g_gameStarted, NOT
// worldLive: they must keep pumping DURING a world swap (the join drains the
// host's LOAD_GO and issues its own load; the host's fallback transfer and the
// deferred-signal state advance) and they only touch net packets, file IO and
// the load/save ENTRY points - never a cached world pointer the swap invalidates.
void tickCoordinatedSaveLoad(GameWorld* gw) {
    if (g_gameStarted) {
        // Coordinated save + session resume (protocol 31): host-arbitrated
        // save edges, folder-quiescence completion, paced in-band folder
        // transfer, staged+verified commit on the join.
        if (g_cfg.saveSync)
            driveSaveSync();
        // Coordinated load (protocol 32): host-arbitrated load edges,
        // fingerprint-verified join follow, SaveXfer fallback on divergence.
        if (g_cfg.loadSync)
            driveLoadSync(gw);
    }
}

void tickProceduralWorld(GameWorld* gw,bool worldLive) {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    coop::engine::NativeEmptyNestReadFrame rootReadFrame(worldLive?gw:0);
#endif
    const coop::u32 load=g_cfg.isHost ? g_loadIdOut :
        (g_session.pendingReadyLoadId ? g_session.pendingReadyLoadId : g_session.readyLoadId);
    COOP_COST_BEGIN(procedural);
    g_procedural.update(gw,g_net,g_inbound,g_cfg.isHost,load,
        worldLive && (g_cfg.isHost || g_session.proceduralLive));
    COOP_COST_END(procedural);
    // Actor/load scopes were installed before the native tick. Capture and
    // reconciliation run after its real background-work wait, never before it.
    if (environmentItemsEnabled()) {
        COOP_COST_BEGIN(envBindings);
        g_repl.beginEnvironmentActorBindings();
        COOP_COST_END(envBindings);
        COOP_COST_BEGIN(envUpdate);
        g_environment.update(gw,g_net,g_inbound,g_cfg.isHost,g_net.localId(),
            g_net.currentWorldToken(),load,worldLive && (g_cfg.isHost || g_session.proceduralLive));
        COOP_COST_END(envUpdate);
        // Scope retirement revokes native pickup authority before the following
        // engine tick; the post-engine pump also applies resulting commits.
        COOP_COST_BEGIN(envPickup);
        g_repl.updateEnvironmentPickups(gw,g_net,g_cfg.invSync);
        COOP_COST_END(envPickup);
    }
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    if (worldLive)
        coop::engine::traceNativeEnvironmentNestRegistry(gw,"post_native");
#endif
    if (!g_cfg.isHost && g_session.pendingReadyLoadId) {
        static DWORD lastBlockerLog=0;
        const DWORD now=GetTickCount();
        if (now-lastBlockerLog>=5000u) {
            lastBlockerLog=now;
            coop::i32 bx=0,bz=0;
            const char* env=environmentItemsEnabled()?g_environment.readinessBlocker(&bx,&bz):"disabled";
            char b[256];
            _snprintf(b,sizeof(b)-1,
                "[boot] READY-WAIT loadId=%u live=%d issued=%d procedural=%d environment=%s region=%d,%d",
                (unsigned)g_session.pendingReadyLoadId,g_session.proceduralLive?1:0,
                g_session.pendingReadyLoadIssued?1:0,g_procedural.allLoadedRegionsReady()?1:0,env,(int)bx,(int)bz);
            b[sizeof(b)-1]='\0'; coopLog(b);
        }
    }
    if (!g_cfg.isHost && g_session.proceduralLive && g_session.pendingReadyLoadId &&
        g_session.pendingReadyLoadIssued && g_procedural.allLoadedRegionsReady() &&
        (!environmentItemsEnabled() || g_environment.allLoadedRegionsReady())) {
        g_session.readyLoadId=g_session.pendingReadyLoadId;
        g_net.queueWorldReady(g_session.readyLoadId);
        g_session.pendingReadyLoadId=0;
        g_session.pendingReadyLoadIssued=false;
        g_session.worldFromHost=true;
        char ready[128];
        _snprintf(ready,sizeof(ready)-1,
            "[boot] READY->host loadId=%u completed-world-live procedural-regions-reconciled",
            (unsigned)g_session.readyLoadId);
        ready[sizeof(ready)-1]='\0'; coopLog(ready);
    }
}

// Scenario onStart (harness) fires once, BEFORE the engine tick, so a host-issued
// move order takes effect this frame.
//
// Legacy diagnostics arm on an entity witness OR timeout. Paired-world cases
// opt into current completed-world admission; timeout then means terminal FAIL.
// Pre-arm fixture preparation still runs while native gameplay is safe.
#ifdef KENSHICOOP_HARNESS
bool scenarioPairedSessionReady(const coop::ScenarioContext& ctx,const coop::NetStatus& ns) {
    // Current transport/membership/completed-load scalars only. Regional
    // reconciliation and native gameplay safety remain separate gates.
    if (!g_net.isRunning() || !ctx.worldToken || !ctx.loadId) return false;
    if (ns.host!=ctx.isHost || ctx.localId>=coop::MAX_PLAYERS ||
        !(ns.memberMask & (1u<<ctx.localId))) return false;
    if (!ctx.isHost)
        return ctx.localId!=0 && ns.phase==coop::NET_CONNECTED &&
            (ns.memberMask&1u) &&
            g_session.worldFromHost && g_session.proceduralLive &&
            g_session.readyLoadId==ctx.loadId && !g_session.pendingReadyLoadId &&
            !g_session.pendingReadyLoadIssued;
    if (ctx.localId!=0 || ns.phase!=coop::NET_LISTENING || g_bootstrapArmed) return false;
    bool havePeer=false;
    for (coop::u32 id=1;id<coop::MAX_PLAYERS;++id) {
        if (!(ns.memberMask&(1u<<id))) continue;
        havePeer=true;
        if (!g_session.connected[id] || !g_session.expectedLoadId[id] ||
            g_session.expectedLoadId[id]!=ctx.loadId ||
            g_repl.peerReadyLoadId(id)!=ctx.loadId) return false;
    }
    return havePeer;
}

bool scenarioPairedWorldReady(const coop::ScenarioContext& ctx,const coop::NetStatus& ns) {
    if (!ctx.gameplayLive || !ctx.peerReady || !ctx.pairedSessionReady ||
        !g_procedural.allLoadedRegionsReady() ||
        (environmentItemsEnabled() && !g_environment.allLoadedRegionsReady())) return false;
    if (ctx.isHost) {
        for (coop::u32 id=1;id<coop::MAX_PLAYERS;++id) {
            if (!(ns.memberMask&(1u<<id))) continue;
            if (!g_procedural.peerReady(id) ||
                (environmentItemsEnabled() && !g_environment.peerReady(id))) return false;
        }
    }
    return true;
}

void initializeScenarioContext(coop::ScenarioContext& ctx,GameWorld* gw,unsigned long elapsed,
                               unsigned int tick,bool peerReady) {
    ctx.gw=gw;ctx.isHost=g_cfg.isHost;ctx.localId=g_net.localId();
    ctx.worldToken=g_net.currentWorldToken();
    ctx.loadId=g_cfg.isHost ? g_loadIdOut :
        (g_session.pendingReadyLoadId ? g_session.pendingReadyLoadId : g_session.readyLoadId);
    ctx.elapsedMs=elapsed;ctx.tick=tick;ctx.peerReady=peerReady;
    ctx.scenarioStartTick=g_scenarioStartTick;
    ctx.gameplayLive=gw && !g_swapStartTick && !g_loadPumpArmTick &&
        coop::engine::gameplayLive(gw);
    ctx.hostLoadNativeLive=ctx.gameplayLive && ctx.worldToken && ctx.loadId &&
        (ctx.isHost || (g_session.proceduralLive &&
            ((g_session.pendingReadyLoadIssued && g_session.pendingReadyLoadId==ctx.loadId) ||
             (g_session.worldFromHost && !g_session.pendingReadyLoadId &&
              !g_session.pendingReadyLoadIssued && g_session.readyLoadId==ctx.loadId))));
    ctx.pairedSessionReady=false;ctx.pairedWorldReady=false;
    if (g_scenario && g_scenario->requiresPairedWorld()) {
        coop::NetStatus ns;g_net.copyStatus(&ns);
        ctx.pairedSessionReady=scenarioPairedSessionReady(ctx,ns);
        ctx.pairedWorldReady=scenarioPairedWorldReady(ctx,ns);
    }
    ctx.pickMintedProxy=&coopScenarioPickMintedProxy;
    ctx.queryItemWitness=&coopScenarioQueryItemWitness;
    ctx.queryProceduralBed=&coopScenarioQueryProceduralBed;
    ctx.queryProceduralRegion=&coopScenarioQueryProceduralRegion;
    ctx.queryEnvironmentRegion=&coopScenarioQueryEnvironmentRegion;
    ctx.queryEnvironmentItem=&coopScenarioQueryEnvironmentItem;
    ctx.queryEnvironmentGroup=&coopScenarioQueryEnvironmentGroup;
    ctx.queryEnvironmentScope=&coopScenarioQueryEnvironmentScope;
    ctx.queryEnvironmentPickupHandoff=&coopScenarioQueryEnvironmentPickupHandoff;
    ctx.queryEnvironmentHostNativePickup=&coopScenarioQueryEnvironmentHostNativePickup;
    ctx.queryClaimedActor=&coopScenarioQueryClaimedActor;
    ctx.queryInventoryRoot=&coopScenarioQueryInventoryRoot;
    ctx.queryBodyBinding=&coopScenarioQueryBodyBinding;
    ctx.querySpeedConsensus=&coopScenarioQuerySpeedConsensus;
    ctx.reconnectSession=&coopScenarioReconnectSession;
}

static bool coopScenarioQueryEnvironmentHostNativePickup(const coop::InvXferPacket& expected,
    const unsigned int oldChildHand[5],coop::InvXferPacket& admitted) {
    coop::ScenarioContext current;
    initializeScenarioContext(current,g_lastGw,0,0,g_inbound.sawRemoteEntity());
    return environmentItemsEnabled() && current.isHost && current.hostLoadNativeLive &&
        current.pairedSessionReady && current.worldToken==expected.worldToken &&
        current.loadId==expected.worldLoadId &&
        g_repl.queryScenarioEnvironmentHostNativePickup(current.gw,expected,oldChildHand,admitted);
}

static bool coopScenarioQueryBodyBinding(GameWorld* gw,coop::u64 world,coop::u32 load,
    const unsigned int local[5],unsigned int canonical[5]) {
    // Rebuild admission from the live session, not a cached scenario identity.
    coop::ScenarioContext current;
    initializeScenarioContext(current,g_lastGw,0,0,g_inbound.sawRemoteEntity());
    return gw && gw==current.gw && world && load &&
        current.gameplayLive && current.pairedWorldReady &&
        current.worldToken==world && current.loadId==load &&
        g_repl.queryScenarioBodyBinding(gw,local,canonical);
}

static bool coopScenarioQuerySpeedConsensus(GameWorld* gw,coop::u64 world,coop::u32 load,
    float* consensus,float* lastApplied,bool* consensusPaused) {
    coop::ScenarioContext current;
    initializeScenarioContext(current,g_lastGw,0,0,g_inbound.sawRemoteEntity());
    bool appliedPaused=true;
    return gw && gw==current.gw && world && load &&
        current.gameplayLive && current.pairedWorldReady &&
        current.worldToken==world && current.loadId==load &&
        g_repl.queryScenarioSpeedConsensus(consensus,consensusPaused) &&
        coop::engine::readLastQuietGameSpeedWrite(gw,lastApplied,&appliedPaused) && !appliedPaused;
}
#endif

void tickScenarioStart(GameWorld* gw) {
#ifdef KENSHICOOP_HARNESS
    if (!g_scenario || !g_gameStarted || g_scenarioStarted || g_scenarioDoneTick) return;
    const bool strict=g_scenario->requiresPairedWorld();
    const DWORD waitedMs=GetTickCount()-g_gameStartTick;
    const bool deadline=g_cfg.scenarioArmTimeoutMs==0 ||
        waitedMs>=(DWORD)g_cfg.scenarioArmTimeoutMs;
    coop::ScenarioContext ctx;
    initializeScenarioContext(ctx,gw,waitedMs,g_scenarioTick,g_inbound.sawRemoteEntity());
    // Keep the established pre-transfer player-bed seed and fixture pinning.
    // Never dispatch native preparation against a missing/tearing-down world.
    if (ctx.gameplayLive) g_scenario->onGameplay(ctx);
    // Preparation can change the native registry; sample readiness afterwards.
    initializeScenarioContext(ctx,gw,waitedMs,g_scenarioTick,g_inbound.sawRemoteEntity());
    const bool fixtureReady=strict && ctx.pairedWorldReady && g_scenario->readyToStart(ctx);
    if (strict && !fixtureReady) {
        if (!deadline) return;
        coop::NetStatus ns;
        g_net.copyStatus(&ns);
        char line[512];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO admission FAIL reason=paired_world_not_ready role=%s local=%u members=%u phase=%d running=%d nativeLive=%d peerWitness=%d world=%I64u load=%u readyLoad=%u pendingLoad=%u pendingIssued=%d procedural=%d environment=%d paired=%d fixture=%d waitedMs=%lu",
            ctx.isHost?"HOST":"JOIN",ctx.localId,ns.memberMask,(int)ns.phase,g_net.isRunning()?1:0,
            ctx.gameplayLive?1:0,ctx.peerReady?1:0,ctx.worldToken,ctx.loadId,
            g_session.readyLoadId,g_session.pendingReadyLoadId,g_session.pendingReadyLoadIssued?1:0,
            g_procedural.allLoadedRegionsReady()?1:0,
            !environmentItemsEnabled() || g_environment.allLoadedRegionsReady()?1:0,
            ctx.pairedWorldReady?1:0,fixtureReady?1:0,(unsigned long)waitedMs);
        line[sizeof(line)-1]=0; coopLog(line);
        if (ctx.isHost) for (coop::u32 id=1;id<coop::MAX_PLAYERS;++id) {
            if (!(ns.memberMask&(1u<<id)) && !g_session.connected[id]) continue;
            _snprintf(line,sizeof(line)-1,
                "SCENARIO admission peer=%u member=%d connected=%d expectedLoad=%u actualReadyLoad=%u procedural=%d environment=%d",
                id,(ns.memberMask&(1u<<id))?1:0,g_session.connected[id]?1:0,
                g_session.expectedLoadId[id],g_repl.peerReadyLoadId(id),
                g_procedural.peerReady(id)?1:0,
                !environmentItemsEnabled() || g_environment.peerReady(id)?1:0);
            line[sizeof(line)-1]=0; coopLog(line);
        }
        g_scenarioAdmissionFailed=true;
        g_scenario->onAdmissionFailed(ctx);
        coopLog("SCENARIO RESULT FAIL");
        g_scenarioDoneTick=GetTickCount();
        if (!g_scenarioDoneTick) g_scenarioDoneTick=1;
        return;
    }
    if (!ctx.gameplayLive || (!strict && !ctx.peerReady && !deadline)) return;
    g_scenarioStarted=true;
    g_scenarioStartTick=GetTickCount();
    ctx.elapsedMs=0;
    ctx.scenarioStartTick=g_scenarioStartTick;
    char line[200];
    _snprintf(line,sizeof(line)-1,"SCENARIO arm trigger=%s waitedMs=%lu",
        strict?"paired-world-ready":(ctx.peerReady?"peer-ready":"timeout"),(unsigned long)waitedMs);
    line[sizeof(line)-1]=0; coopLog(line);
    _snprintf(line,sizeof(line)-1,"SCENARIO %s start",g_scenario->name());
    line[sizeof(line)-1]=0; coopLog(line);
    g_scenario->onStart(ctx);
#endif // KENSHICOOP_HARNESS
}

// Replication apply (post-engine) so our transform is the last word the renderer
// samples (the local AI re-decides at the start of the next tick). Both clients
// drive the PEER's owned bodies; applyTargets skips our OWN owned hands. Re-sample
// live: the engine tick may have STARTED a swap (gameplay just went non-live), in
// which case the caches are now stale - skip apply this tick too (the reset runs
// next tick's top on the reload edge).
void trackMove(GameWorld* gw);   // KENSHICOOP_TRACK_MOVE route recorder (below)

void tickReplicateApply(GameWorld* gw, bool worldLive) {
    if (worldLive && coop::engine::gameplayLive(gw)) {
        COOP_COST_BEGIN(targets);
        g_repl.applyTargets(gw);
        COOP_COST_END(targets);
        COOP_COST_BEGIN(inventory);
        // Preserve native DROP/PICKUP order before stale inventory snapshots
        // can remove or fabricate the conserved physical item.
        if (g_cfg.worldSync)
            g_repl.applyGroundGear(gw, g_inbound);
        // Protocol 37: relocate our copy of any cross-owner TRADED item between the
        // two containers BEFORE the inventory reconcile, so the conservation move
        // beats the stale-snapshot dupe/wipe (and traded gear survives - no
        // fabrication on this path).
        const bool legacyTransfers=g_cfg.xferSync || (g_cfg.invSync && (g_cfg.moneySync || g_cfg.storeSync));
        if (legacyTransfers)
            g_repl.detectAndPublishTransfers(gw,g_net,g_net.localId());
        if (legacyTransfers || environmentItemsEnabled())
            g_repl.applyTransfers(gw,g_inbound,g_net,g_net.localId(),legacyTransfers);
        // Also drain irrelevant verdicts when transfer sync is disabled.
        g_repl.applyXferAcks(gw, g_net.localId());
        // Phase 4a: reconcile any peer-owned container we received a fresh snapshot
        // for (the join applies the host's container; the host skips its own).
        g_repl.applyInventories(gw);
        if (environmentItemsEnabled()) g_repl.updateEnvironmentPickups(gw,g_net,g_cfg.invSync);
        COOP_COST_END(inventory);
        COOP_COST_BEGIN(worldItems);
        // Phase W1 (bidirectional): BOTH clients spawn/update/cull local proxies for
        // the peer's streamed ground items, keyed (ownerId, netId) so the per-sender
        // netId spaces never collide.
        if (g_cfg.worldSync) {
            g_repl.applyWorldItems(gw, g_inbound);
            // Protocol 47: a peer consumed a proxy it held for one of OUR ground items,
            // so destroy our real copy. Runs AFTER applyWorldItems so a snapshot and the
            // claim that retires it in the same batch resolve in authored order.
            g_repl.applyWorldClaims(gw, g_inbound, g_net.localId());
        }
        COOP_COST_END(worldItems);
        COOP_COST_BEGIN(authority);
        // Host-authoritative world: only the JOIN hides/freezes any local NPC the
        // host isn't streaming (so the join can't run a divergent copy). The host IS
        // the world authority, so it never suppresses.
        // NPC existence census (protocol 36): the host broadcasts its 1 Hz
        // wide-radius hand list; the join drains it and lets the wide-radius
        // pass in enforceHostAuthority cull local-only ghosts at render range.
        // Under presence authority both halves run on BOTH sides: each client
        // authors the cells it stands in and judges its local copies of the
        // other's. With cellAuth off the two conditions collapse to today's
        // exclusive split, which is what makes the fail-open A/B meaningful.
        if (!g_cfg.isHost || g_cfg.cellAuth) {
            g_repl.applyNpcCensus(gw, g_inbound);
            g_repl.enforceHostAuthority(gw, g_net.localId());
        }
        if (g_cfg.isHost || g_cfg.cellAuth) {
            g_repl.publishNpcCensus(gw, g_net, g_net.localId());
        }
        // Camera-anchored interest (protocol 43): both sides publish their
        // LOCAL camera to the engine's anchor store, ship its center to the
        // peer at ~1 Hz, and fold a fresh peer hint into interestCenters.
        // Runs even with CAM_INTEREST off (the engine-side knob makes
        // interestCenters ignore the anchors) so an A/B toggle needs no
        // session restart logic.
        g_repl.syncCamHint(gw, g_inbound, g_net, g_net.localId());
        g_repl.syncCellClaims(gw, g_inbound, g_net, g_net.localId());
        trackMove(gw);
        COOP_COST_END(authority);
    }
}

// KENSHICOOP_TRACK_MOVE=1: log one line per player squad TAB per second - where
// its first member is and whether it is moving. Log-only; gates nothing.
//
// It exists because the cell claims are far too sparse to reconstruct a walked
// route. A claim fires when a tab crosses a 4608 u cell boundary, so a 99,600 u
// crossing left 29 points, and run_apart's attempt to walk between consecutive
// ones wedged the pair at -48980,-5670: a straight line between two cell-crossing
// points is not a path, because the human who produced them walked AROUND
// whatever sits between. A 1 Hz track is ~500 points over the same crossing,
// which is a route, and it also shows plainly whether a single distant click
// routes across the map at all - the question run_apart is currently guessing at.
void trackMove(GameWorld* gw) {
    if (!g_cfg.trackMove || !gw) return;
    static DWORD lastTick = 0;
    const DWORD now = GetTickCount();
    if (lastTick != 0 && (now - lastTick) < 1000) return;
    lastTick = now;

    const unsigned int MAXB = 32;
    coop::EntityState sq[MAXB];
    unsigned int n = coop::engine::captureSquad(gw, false, sq, MAXB);
    // One line per tab, keyed on the container hand: every squad member would be
    // six lines a second of the same information.
    unsigned int seenC[8], seenS[8];
    unsigned int nSeen = 0;
    for (unsigned int i = 0; i < n && nSeen < 8; ++i) {
        bool dup = false;
        for (unsigned int k = 0; k < nSeen; ++k)
            if (seenC[k] == (unsigned int)sq[i].hContainer &&
                seenS[k] == (unsigned int)sq[i].hContainerSerial)
                dup = true;
        if (dup) continue;
        seenC[nSeen] = (unsigned int)sq[i].hContainer;
        seenS[nSeen] = (unsigned int)sq[i].hContainerSerial;
        ++nSeen;
        int cx = 0, cz = 0;
        int haveCell = coop::engine::cellAt(gw, sq[i].x, sq[i].z, &cx, &cz) ? 1 : 0;
        char b[224];
        _snprintf(b, sizeof(b) - 1,
                  "[track] tab=%u,%u pos=%.0f,%.0f,%.0f moving=%u speed=%.1f "
                  "cell=%d(%d,%d)",
                  (unsigned)sq[i].hContainer, (unsigned)sq[i].hContainerSerial,
                  sq[i].x, sq[i].y, sq[i].z, (unsigned)sq[i].cMoving, sq[i].cSpeed,
                  haveCell, cx, cz);
        b[sizeof(b) - 1] = '\0';
        coop::logLine(b);
    }
}

// Coordinated load (protocol 32): deferred-signal backstop. The engine usually
// consumes the LOADGAME signal on its own within ~0.5 s (load_probe run 2), but
// run 1 saw it sit forever - if the swap hasn't begun after the grace window,
// pump SaveManager::execute() once from this end-of-tick context (the engine tick
// above is done with the world).
void tickLoadPumpBackstop(GameWorld* gw) {
    if (g_loadPumpArmTick != 0 && g_cfg.loadSync) {
        if (g_swapStartTick != 0) {
            g_loadPumpArmTick = 0; // the swap started on its own
        } else if (GetTickCount() - g_loadPumpArmTick >= LOAD_PUMP_GRACE_MS) {
            g_loadPumpArmTick = 0;
            int delay = -1;
            int sig = coop::engine::saveMgrSignal(&delay);
            if (sig == 2 /*LOADGAME*/) {
                bool ok = coop::engine::saveMgrExecute();
                int sigAfter = coop::engine::saveMgrSignal(0);
                char b[144];
                _snprintf(b, sizeof(b) - 1,
                          "[load] EXEC pumped (deferred LOADGAME stalled) ok=%d sigAfter=%d",
                          ok ? 1 : 0, sigAfter);
                b[sizeof(b) - 1] = '\0'; coopLog(b);
                // If execute() swapped the world SYNCHRONOUSLY (signal consumed
                // and we're still live), the reload-edge detector never saw a
                // non-live frame, so it won't run the session reset - force it
                // here. The caches from the OLD world are dangling right now.
                if (ok && sigAfter != 2 && g_swapStartTick == 0 &&
                    coop::engine::gameplayLive(gw)) {
                    coopLog("[load] synchronous execute swap - forcing session reset");
                    sessionResetForWorldReload();
                    noteJoinWorldLive();
                }
            }
        }
    } else if (g_loadPumpArmTick != 0) {
        g_loadPumpArmTick = 0;
    }
}

// Scenario onTick (harness) AFTER apply, so a join's RECV line reflects the
// applied pos; on completion it emits the smoothness summary + verdict and begins
// the capture hold.
void tickScenarioTick(GameWorld* gw) {
#ifdef KENSHICOOP_HARNESS
    if (g_scenario && g_gameStarted && g_scenarioStarted && g_scenarioDoneTick == 0 &&
        (gw || g_scenario->requiresPairedWorld())) {
        coop::ScenarioContext ctx;
        initializeScenarioContext(ctx,gw,GetTickCount()-g_scenarioStartTick,++g_scenarioTick,
                                  g_inbound.sawRemoteEntity());
        if (g_scenario->onTick(ctx)) {
            // Stage 2: the receiver emits its interpolation smoothness summary
            // alongside the verdict so the runner can assert per-frame gliding.
            if (!g_cfg.isHost) g_repl.logSmoothSummary();
            bool ok = g_scenario->passed();
            char m[48];
            _snprintf(m, sizeof(m) - 1, "SCENARIO RESULT %s", ok ? "PASS" : "FAIL");
            m[sizeof(m) - 1] = '\0';
            coopLog(m);
            g_scenarioDoneTick = GetTickCount(); // begin the capture hold
        }
    }
#endif // KENSHICOOP_HARNESS
}

#ifdef KENSHICOOP_HARNESS
static bool proceduralQueueDiagnosticEnabled() {
    static int enabled=-1;
    if (enabled<0) {
        const char* value=getenv("KENSHICOOP_PROC_QUEUE_DIAG");
        enabled=value && strcmp(value,"1")==0 ? 1 : 0;
    }
    return enabled!=0;
}

// One complete phase tuple per sampled tick; disabled costs only a cached gate.
static bool proceduralQueueDiagnosticTick(coop::u64* tick) {
    static DWORD last=0;
    static bool sampled=false;
    static coop::u64 sequence=0;
    if (!proceduralQueueDiagnosticEnabled()) return false;
    *tick=++sequence;
    const DWORD now=GetTickCount();
    if (sampled && now-last<1000) return false;
    sampled=true; last=now; return true;
}

static void observeProceduralMessagePhase(coop::u64 tick,const char* phase,
                                          unsigned int mainThread) {
    coop::engine::ProceduralMessageHookObservation o;
    coop::engine::observeProceduralMessageHooks(&o);
    const char* installation=!o.installAttempted?"not_attempted_inconclusive":
        !o.installFinished?"installing_inconclusive":
        o.installedMask==coop::engine::PROCEDURAL_MESSAGE_HOOK_MASK?"all_installed":
        "partial_inconclusive";
    char line[1024];
    _snprintf(line,sizeof(line)-1,
        "[procqueue-hooks] tick=%I64u mainThread=%u phase=%s role=%s installedMask=%u requiredMask=%u installation=%s counterSnapshot=available sysMessageHookCalls=%I64u urgentHookCalls=%I64u noDuplicatesHookCalls=%I64u consumerEntryHookCalls=%I64u consumerNormalReturnHookCalls=%I64u entryAvailable=%d entryThread=%u entryNativeWorld=%p returnAvailable=%d returnThread=%u returnNativeWorld=%p counts=hook_calls_nested_may_double_observe consumerReturn=not_drained queueAssociation=UNPROVEN completeness=UNPROVEN diagnostic=INCONCLUSIVE",
        tick,mainThread,phase,g_cfg.isHost?"HOST":"JOIN",o.installedMask,
        coop::engine::PROCEDURAL_MESSAGE_HOOK_MASK,installation,
        o.producerHookCalls[0],o.producerHookCalls[1],o.producerHookCalls[2],
        o.consumerEntryHookCalls,o.consumerNormalReturnHookCalls,
        o.consumerEntryHookCalls?1:0,o.consumerEntryThreadId,o.consumerEntryWorld,
        o.consumerNormalReturnHookCalls?1:0,o.consumerReturnThreadId,o.consumerReturnWorld);
    line[sizeof(line)-1]=0; coopLog(line);
    const coop::engine::ProceduralMessageProducerSnapshot& last=o.lastProducer;
    const char* method=last.method==1?"sysMessage":last.method==2?"sysMessageUrgent":
        last.method==3?"sysMessage_noDuplicates":"unavailable";
    if (last.state==coop::engine::PROC_MESSAGE_COMPLETE) {
        const coop::engine::ProceduralMessageArgument& a=last.argument;
        _snprintf(line,sizeof(line)-1,
            "[procqueue-argument] tick=%I64u mainThread=%u phase=%s role=%s status=complete argumentSnapshot=borrowed lastMethod=%s lastThread=%u lastNativeWorld=%p lastUptimeMs=%I64u enum=%d target=%u,%u,%u,%u,%u from=%u,%u,%u,%u,%u on=%d number=%.9g dataPresent=%d identity=raw_untrusted queueAssociation=UNPROVEN completeness=UNPROVEN",
            tick,mainThread,phase,g_cfg.isHost?"HOST":"JOIN",method,
            last.threadId,last.nativeWorld,last.uptimeMs,a.message,
            a.target[0],a.target[1],a.target[2],a.target[3],a.target[4],
            a.from[0],a.from[1],a.from[2],a.from[3],a.from[4],
            a.on?1:0,(double)a.number,a.dataPresent?1:0);
    } else if (last.state==coop::engine::PROC_MESSAGE_FAULT) {
        _snprintf(line,sizeof(line)-1,
            "[procqueue-argument] tick=%I64u mainThread=%u phase=%s role=%s status=fault argumentSnapshot=borrowed lastMethod=%s lastThread=%u lastNativeWorld=%p lastUptimeMs=%I64u enum=unavailable target=unavailable from=unavailable on=unavailable number=unavailable dataPresent=unavailable identity=raw_untrusted queueAssociation=UNPROVEN completeness=UNPROVEN",
            tick,mainThread,phase,g_cfg.isHost?"HOST":"JOIN",method,
            last.threadId,last.nativeWorld,last.uptimeMs);
    } else {
        _snprintf(line,sizeof(line)-1,
            "[procqueue-argument] tick=%I64u mainThread=%u phase=%s role=%s status=unavailable argumentSnapshot=borrowed lastMethod=unavailable lastThread=unavailable lastNativeWorld=unavailable lastUptimeMs=unavailable enum=unavailable target=unavailable from=unavailable on=unavailable number=unavailable dataPresent=unavailable identity=raw_untrusted queueAssociation=UNPROVEN completeness=UNPROVEN",
            tick,mainThread,phase,g_cfg.isHost?"HOST":"JOIN");
    }
    line[sizeof(line)-1]=0; coopLog(line);
    const coop::engine::ProceduralMessageNodeBirthSnapshot& node=o.lastNodeBirth;
    if (node.state==coop::engine::PROC_MESSAGE_COMPLETE) {
        const coop::engine::ProceduralMessageArgument& a=node.argument;
        _snprintf(line,sizeof(line)-1,
            "[procqueue-node-birth] tick=%I64u mainThread=%u phase=%s role=%s nativeImage=%p calls=%I64u status=complete nativeList=%p lastThread=%u lastUptimeMs=%I64u enum=%d target=%u,%u,%u,%u,%u from=%u,%u,%u,%u,%u on=%d number=%.9g dataPresent=%d callerCount=%u caller0=%p caller1=%p caller2=%p caller3=%p caller4=%p caller5=%p caller6=%p caller7=%p event=pre_link_construction_attempt queueAssociation=UNPROVEN completeness=UNPROVEN",
            tick,mainThread,phase,g_cfg.isHost?"HOST":"JOIN",GetModuleHandleW(0),o.nodeBirthHookCalls,
            node.nativeList,node.threadId,node.uptimeMs,a.message,
            a.target[0],a.target[1],a.target[2],a.target[3],a.target[4],
            a.from[0],a.from[1],a.from[2],a.from[3],a.from[4],
            a.on?1:0,(double)a.number,a.dataPresent?1:0,node.callerCount,
            node.callers[0],node.callers[1],node.callers[2],node.callers[3],
            node.callers[4],node.callers[5],node.callers[6],node.callers[7]);
    } else {
        _snprintf(line,sizeof(line)-1,
            "[procqueue-node-birth] tick=%I64u mainThread=%u phase=%s role=%s nativeImage=%p calls=%I64u status=%s nativeList=%p lastThread=%u lastUptimeMs=%I64u enum=unavailable target=unavailable from=unavailable on=unavailable number=unavailable dataPresent=unavailable callerCount=%u event=pre_link_construction_attempt queueAssociation=UNPROVEN completeness=UNPROVEN",
            tick,mainThread,phase,g_cfg.isHost?"HOST":"JOIN",GetModuleHandleW(0),o.nodeBirthHookCalls,
            node.state==coop::engine::PROC_MESSAGE_FAULT?"fault":"unavailable",
            node.nativeList,node.threadId,node.uptimeMs,node.callerCount);
    }
    line[sizeof(line)-1]=0; coopLog(line);
}

static void observeProceduralQueuePhase(GameWorld* gw, bool tickLive,
                                        coop::u64 tick, const char* phase) {
    // JOIN can queue a deferred load after this tick's edge drain, before the
    // pump latch is armed. proceduralLive clears on GO and only a real native
    // world-live edge restores it; pending target load IDs are not native scope.
    const bool allowed=tickLive && g_gameStarted && !g_swapStartTick &&
        !g_loadPumpArmTick && (g_cfg.isHost || g_session.proceduralLive);
    const bool live=allowed && coop::engine::gameplayLive(gw);
    const coop::u32 load=g_cfg.isHost ? g_loadIdOut :
        (g_session.pendingReadyLoadId ? g_session.pendingReadyLoadId : g_session.readyLoadId);
    coop::engine::ProceduralQueueObservation o;
    memset(&o,0,sizeof(o));
    if (live) coop::engine::observeProceduralQueue(gw,&o);
    const unsigned int mainThread=GetCurrentThreadId();
    char line[1024];
    _snprintf(line,sizeof(line)-1,
        "[procqueue] tick=%I64u ms=%lu mainThread=%u phase=%s role=%s world=%I64u nativeWorld=%p load=%u revision=%I64u tickLive=%d gameplay=%s swap=%lu loadPending=%lu proceduralLive=%d status=%s countBefore=%I64u countAfter=%I64u unstable=%d fault=%d overflow=%d paused=%d frameSpeed=%.9g flagsAvailable=%d rows=unavailable reason=%s enum=unavailable target=unavailable from=unavailable on=unavailable number=unavailable dataPresent=unavailable truncated=unavailable",
        tick,(unsigned long)GetTickCount(),mainThread,phase,g_cfg.isHost?"HOST":"JOIN",
        g_net.currentWorldToken(),gw,load,coop::engine::proceduralOriginRevision(),
        tickLive?1:0,allowed?(live?"1":"0"):"unavailable",
        (unsigned long)g_swapStartTick,(unsigned long)g_loadPumpArmTick,g_session.proceduralLive?1:0,
        !live?"unavailable":o.fault?"fault":o.overflow?"overflow":o.unstable?"unstable":"count_only",
        o.countBefore,o.countAfter,o.unstable?1:0,o.fault?1:0,o.overflow?1:0,
        o.paused?1:0,(double)o.frameSpeed,live && !o.fault?1:0,
        live?"traversal_ownership_unproven":"unsafe_gameplay_or_world_swap");
    line[sizeof(line)-1]=0; coopLog(line);
    // Scalar ABI evidence only. Native head is logged as an address value;
    // no list node or SysMessage row is read without ownership proof.
    if (live && !o.fault) {
        _snprintf(line,sizeof(line)-1,
            "[procqueue-layout] tick=%I64u phase=%s role=%s world=%I64u nativeWorld=%p load=%u status=%s sdkListOffset=%#x sdkListBytes=%u sdkMessageBytes=%u nativeHeadOffset=0x5c8 nativeCountOffset=0x5d0 nativeHead=%p nativeCount=%I64u sdkCountBefore=%I64u sdkCountAfter=%I64u scalarLayoutConsistent=%d sampledRows=0 expectedRows=%I64u rowsUnavailable=ownership_unproven truncated=unavailable completeness=UNPROVEN diagnostic=INCONCLUSIVE",
            tick,phase,g_cfg.isHost?"HOST":"JOIN",g_net.currentWorldToken(),gw,load,
            o.unstable?"unstable":o.scalarLayoutConsistent?"scalar_consistent":"scalar_mismatch",
            o.sdkListOffset,o.sdkListBytes,o.sdkMessageBytes,o.nativeHeadSlot,
            o.nativeCountSlot,o.countBefore,o.countAfter,o.scalarLayoutConsistent?1:0,
            o.countAfter);
    } else {
        _snprintf(line,sizeof(line)-1,
            "[procqueue-layout] tick=%I64u phase=%s role=%s world=%I64u nativeWorld=%p load=%u status=%s sdkListOffset=unavailable sdkListBytes=unavailable sdkMessageBytes=unavailable nativeHeadOffset=0x5c8 nativeCountOffset=0x5d0 nativeHead=unavailable nativeCount=unavailable sdkCountBefore=unavailable sdkCountAfter=unavailable scalarLayoutConsistent=unavailable sampledRows=0 expectedRows=unavailable rowsUnavailable=ownership_unproven truncated=unavailable completeness=UNPROVEN diagnostic=INCONCLUSIVE",
            tick,phase,g_cfg.isHost?"HOST":"JOIN",g_net.currentWorldToken(),gw,load,
            live?"fault":"unsafe_gameplay_or_world_swap");
    }
    line[sizeof(line)-1]=0; coopLog(line);
    // This copies observer-owned POD only, even when native queue reads are unsafe.
    observeProceduralMessagePhase(tick,phase,mainThread);
}
#endif

void mainLoop_hook(GameWorld* gw, float dt) {
    pumpNetworkingMainThread();
    ++g_tick;
    g_lastGw = gw; // cache for the argument-less F2 UI callbacks

#ifdef KENSHICOOP_HARNESS
    // TEST-ONLY (KENSHICOOP_TEST_CRASH=<seconds>): fault on purpose, to prove the
    // crash-dump filter actually produces a dump with our frames in it. A crash
    // handler nobody has ever seen fire is a coin flip, and the run it would waste
    // is a human reproducing a rare bug. Deliberately NOT wrapped in SEH.
    {
        static int crashAfter = -1;
        if (crashAfter < 0) {
            const char* e = getenv("KENSHICOOP_TEST_CRASH");
            crashAfter = e ? atoi(e) : 0;
        }
        if (crashAfter > 0 && g_gameStarted &&
            (GetTickCount() - g_gameStartTick) >= (DWORD)(crashAfter * 1000)) {
            coopLog("[crash] TEST-CRASH: faulting on purpose now");
            volatile int* p = (int*)0x80; // same shape as the 2026-08-03 fault
            *p = 1;
        }
    }
#endif

    coopPanelDrive();

    // Protocol 32 world-swap edge detection + session reset. Runs FIRST so the
    // reload edge lands before any sync code touches pointers from the torn-down
    // world this tick.
    tickWorldSwapEdge(gw);

    if (!g_gameStarted && coop::engine::gameplayLive(gw)) {
        g_gameStarted   = true;
        g_gameStartTick = GetTickCount();
        coopLog("KenshiCoop: gameplay started");
        noteJoinWorldLive(); // a title-screen join's host-world load completing
        // Coordinated load (protocol 32): the title-screen auto-load fired the
        // load detour BEFORE gameplay - discard its queued edge here, or the
        // first driveLoadSync tick (g_gameStarted now true) would mistake it
        // for a mid-session host load and broadcast a spurious PKT_LOAD_GO.
        {
            coop::engine::LoadEdge stale[8];
            unsigned int n = coop::engine::drainLoadEdges(stale, 8);
            if (n > 0) {
                char b[112];
                _snprintf(b, sizeof(b) - 1,
                          "[load] %u pre-gameplay load edge(s) discarded (title-screen auto-load)",
                          n);
                b[sizeof(b) - 1] = '\0'; coopLog(b);
            }
        }
        // Speed-intent capture (vote/effective decoupling): detour the engine's
        // speed setters so every USER action (button, keyboard pause, simulated
        // click) registers as a vote, while our own quiet applies stay invisible.
        // Installed at gameplay start so the seed reads the save's live speed.
        if (coop::engine::installSpeedIntentHooks(gw))
            coopLog("[speed] intent hooks installed (setGameSpeed/userPause/togglePause)");
        else
            coopLog("[speed] FAILED to install intent hooks (vote capture degraded)");
        // "Multiplayer+ (Wanderer x2)" start: give both wanderers the stat line the start
        // promises. Raise-only, so it is a FLOOR at 50 - it re-runs on every load
        // of such a world and is a no-op once the characters have trained past it.
        //
        // Gated on having no peer: buffAllPlayerStats walks EVERY squad tab, which
        // on a connected join includes the host's bodies, and writing those fights
        // the owner-authoritative stats channel (protocol 17). Solo at gameplay
        // start the write is purely local, and the join receives it as part of the
        // host's world through the connect-push below.
        if (!g_peerPresent &&
            coop::engine::playerSquadHasTemplate(gw, WPX2_MARKER_SID)) {
            unsigned int nb = coop::engine::buffAllPlayerStats(gw, WPX2_STAT_LEVEL);
            char b[128];
            _snprintf(b, sizeof(b) - 1,
                      "[start] Multiplayer+ (Wanderer x2): raised %u PC(s) to %d in every stat",
                      nb, (int)WPX2_STAT_LEVEL);
            b[sizeof(b) - 1] = '\0'; coopLog(b);
        }
        // Push-save-on-connect ordering: if a peer connected while we were still
        // at the menu / loading, its connect edge could not bake a save (no live
        // world yet). Now that gameplay is live, arm the connect-push so the
        // waiting join gets pulled into this world.
        if (g_cfg.isHost && g_cfg.saveSync && g_peerPresent)
            armConnectPush();
    }

    // Manual-validation helper (host only): KENSHICOOP_AUTORECRUIT=N seconds -
    // ONCE, N s after gameplay settles, programmatically recruit the nearest
    // non-player world NPC. probeRecruit -> recruitNpc -> g_recruitFn is the
    // SAME PlayerInterface::recruit the dialog "join me" outcome hits, so
    // recruit_hook authors the edge and the whole recruit-sync path runs. Lets
    // us exercise recruit on any populated save (camp/squad1) with no dialog-
    // hireable NPC. OFF by default (0 = no-op, zero cost).
    if (g_cfg.isHost && g_gameStarted) {
        static int  autoRecruitS    = -1;
        static bool autoRecruitDone = false;
        if (autoRecruitS < 0) {
            const char* e = std::getenv("KENSHICOOP_AUTORECRUIT");
            autoRecruitS = e ? std::atoi(e) : 0;
        }
        if (autoRecruitS > 0 && !autoRecruitDone &&
            (GetTickCount() - g_gameStartTick) >= (DWORD)autoRecruitS * 1000u) {
            autoRecruitDone = true;
            unsigned int hb[5], ha[5];
            // Wide reach (600u): a caged/imprisoned player squad (the camp save)
            // sits well beyond the scenario's 60u nearest-NPC probe from the
            // guards/prisoners it should recruit.
            int res = coop::engine::probeRecruit(gw, false, hb, ha, 600.0f);
            char b[192];
            _snprintf(b, sizeof(b) - 1,
                "[recruit] AUTORECRUIT res=%d before=%u,%u,%u,%u,%u "
                "after=%u,%u,%u,%u,%u", res, hb[0], hb[1], hb[2], hb[3], hb[4],
                ha[0], ha[1], ha[2], ha[3], ha[4]);
            b[sizeof(b) - 1] = '\0'; coopLog(b);
        }
    }

    // Test-runner self-exit: quit cleanly after the configured duration so
    // unattended runs terminate on their own and flush their logs. Also a hard
    // backstop for a scenario that never reports completion.
    DWORD testStart = g_gameStartTick;
    bool testArmed = g_gameStarted;
#ifdef KENSHICOOP_HARNESS
    if (g_scenario) { testStart = g_scenarioStartTick; testArmed = g_scenarioStarted; }
#endif
    if (g_cfg.testSeconds > 0 && testArmed &&
        (GetTickCount() - testStart) >= (DWORD)g_cfg.testSeconds * 1000u) {
        coopLog("KenshiCoop: test duration elapsed; exiting");
        coop::logClose();
        // TerminateProcess (not ExitProcess): we're inside the live game loop
        // with GPU/audio/net threads running; orderly teardown deadlocks on the
        // loader lock. Our log is already flushed/closed above.
        TerminateProcess(GetCurrentProcess(), 0);
    }

    processNetEvents(gw);

    // Coordinated load (protocol 32): the JOIN never loads locally while a
    // peer is connected under the gate - the host arbitrates; a manual load
    // press forwards as PKT_LOAD_REQ. Evaluated per tick (not just on the
    // connect edge) so the title-screen auto-load - which precedes gameplay -
    // is never swallowed.
    {
        bool want = !g_cfg.isHost && g_cfg.loadSync && g_peerPresent && g_gameStarted;
        if (want != g_loadSuppressOn) {
            g_loadSuppressOn = want;
            coop::engine::setLoadSuppress(want);
            coopLog(want ? "[load] JOIN load suppression ON (host arbitrates loads)"
                         : "[load] JOIN load suppression OFF");
        }
    }

    // Test-scene setup: host spawns the controlled scene ONCE, a few seconds
    // after gameplay starts, then leaves the game running so the user can arrange
    // the pose and SAVE (baking save-stable hands that resolve on both clients).
    tickSetupScene(gw);

    // Join: a single-tab save leaves ownRanks_ pointing at an empty rank, so the
    // friend is connected (world streamed) but cannot issue orders. After the
    // world settles, claim one body into a new tab; protocol 35 carries it.
    tickEnsureJoinSquadTab(gw);
    tickApplyPlayerNicks(gw);

    // Deferred auto-bake: write the fixture save once the armed settle window
    // elapses (one-shot); the self-exit timer then ends the bake run.
    tickAutoBake();

    // Host re-arm + inventory-owner registration: keep craft/down scenes on task
    // across save/load drift and (re)resolve the owned container for invSync.
    tickHostRearm(gw);

    // Scenario completion hold: once a verdict is logged, keep driving the synced
    // bodies on screen for the capture window, then self-exit cleanly. (harness)
    tickScenarioHold();

    // Coordinated load (protocol 32): while a world swap is in progress the
    // OLD world is being torn down under us - every cached Character*/
    // RootObject* is dangling, and mainLoop_hook keeps ticking throughout
    // (~500 ticks across a ~4 s load). Touching those pointers mid-swap is a
    // pure-virtual-call crash (a virtual on a half-destroyed object). Skip
    // ALL replication until the reload edge (gameplay live again) runs the
    // session reset at the top of the hook, which clears the stale caches -
    // the next live tick then resumes replication with a fresh world.
    // Sampled ONCE (pre-engine): if the engine tick below completes the
    // reload, the reset still runs first NEXT tick, so we stay hands-off this
    // tick either way. Before first gameplay this is simply false (no caches
    // yet). driveLoadSync itself is NOT gated on this - it only touches net
    // packets + file IO + loadSave, never cached world pointers.
    const bool worldLive = g_gameStarted && coop::engine::gameplayLive(gw);

    // Build capture runs inside an engine factory call, not on our tick, so it
    // needs worldLive handed to it: a world load creates every building in the
    // save through that same factory and none of them are player placements.
    coop::engine::setBuildCaptureArmed(worldLive);
#ifdef KENSHICOOP_HARNESS
    coop::u64 queueDiagnosticTick=0;
    const bool queueDiagnostic=proceduralQueueDiagnosticTick(&queueDiagnosticTick);
    if (queueDiagnostic)
        observeProceduralQueuePhase(gw,worldLive,queueDiagnosticTick,"pre_procedural");
#ifdef KENSHICOOP_NET_DIAG
    coop::engine::observeNativeWorldItemWorkBoundary(gw,"pre_environment");
#endif
#endif
    const coop::u32 proceduralLoad=g_cfg.isHost ? g_loadIdOut :
        (g_session.pendingReadyLoadId ? g_session.pendingReadyLoadId : g_session.readyLoadId);
    const bool proceduralLive=worldLive && (g_cfg.isHost || g_session.proceduralLive);
    coop::engine::setProceduralWorldJoin(!g_cfg.isHost && g_peerPresent && g_net.isRunning());
    const bool environmentLive=environmentItemsEnabled() && proceduralLive &&
        g_net.currentWorldToken() && proceduralLoad && coop::engine::environmentItemHooksReady();
    coop::engine::setEnvironmentJoin(environmentLive && !g_cfg.isHost,false);
    coop::engine::setEnvironmentLoadedSerialiseScope(environmentLive ? gw : 0,
        g_cfg.isHost,environmentLive ? g_net.currentWorldToken() : 0,
        environmentLive ? proceduralLoad : 0);
    g_repl.setEnvironmentActorScope(gw,g_net.currentWorldToken(),proceduralLoad,
        g_cfg.isHost,environmentItemsEnabled() && proceduralLive);
    bool joinHold=hostWaitingForJoinLoad();
    const bool joinReconciliation=!g_cfg.isHost && g_session.proceduralLive &&
        g_session.pendingReadyLoadId && g_session.pendingReadyLoadIssued;
    if (!coop::engine::setNativeBootstrapWorldWork(gw,
            worldLive && g_peerPresent && (joinHold || joinReconciliation))) {
        failWorldSync("[boot] native paused-world loading phase could not be installed");
        joinHold=false;
    }
    static bool wasJoinHold = false;
    if (joinHold != wasJoinHold) {
        char line[120];
        _snprintf(line, sizeof(line) - 1,
                  "[boot] HOST %s while join loads (consensus speed unchanged)",
                  joinHold ? "PAUSED" : "RESUMED");
        line[sizeof(line) - 1] = '\0'; coopLog(line);
        wasJoinHold = joinHold;
    }
    g_repl.setBootstrapHold(joinHold);
    g_repl.setReadyLoadId(g_cfg.isHost ? 0 : g_session.readyLoadId);

    // Replication publish (pre-engine, worldLive-gated): ingest received targets,
    // then stream every owned channel so applied state is current this tick.
    tickReplicatePublish(gw, worldLive);

    // Coordinated save + load (protocols 31/32): run under g_gameStarted (NOT
    // worldLive) so they keep pumping DURING a world swap - they only touch net
    // packets, file IO and the load/save ENTRY points, never a cached world ptr.
    tickCoordinatedSaveLoad(gw);

    // Scenario onStart (harness): safe fixture preparation + opted-in admission,
    // once BEFORE the engine tick so a host-issued order takes effect this frame.
    tickScenarioStart(gw);

#ifdef KENSHICOOP_HARNESS
    if (queueDiagnostic)
        observeProceduralQueuePhase(gw,worldLive,queueDiagnosticTick,"pre_original");
#ifdef KENSHICOOP_NET_DIAG
    coop::engine::observeNativeWorldItemWorkBoundary(gw,"pre_original");
#endif
#endif
    COOP_COST_BEGIN(native);
    g_mainLoop_orig(gw, dt); // run the engine (incl. local AI)
    COOP_COST_END(native);
#ifdef KENSHICOOP_HARNESS
    if (queueDiagnostic)
        observeProceduralQueuePhase(gw,worldLive,queueDiagnosticTick,"post_original");
#ifdef KENSHICOOP_NET_DIAG
    coop::engine::observeNativeWorldItemWorkBoundary(gw,"post_original");
#endif
#endif
    // The original engine has now performed its render-worker wait and native
    // deferred-world phase. Never serialize source groups from the pre-wait hook.
    // HOST's connect-push backstop does not load its own world or revoke aliases.
    const bool postWorldLive=g_gameStarted && !g_swapStartTick &&
        (g_cfg.isHost || !g_loadPumpArmTick) &&
        coop::engine::gameplayLive(gw);
    if (postWorldLive) bakeConnectPushAfterNativeWork(gw);
    tickProceduralWorld(gw,postWorldLive);

    // Replication apply (post-engine): our transform is the last word the renderer
    // samples. Re-checks gameplayLive so a swap STARTED by this engine tick skips
    // apply (its caches are now stale; the reset runs next tick's reload edge).
    tickReplicateApply(gw, worldLive);
#ifdef KENSHICOOP_HARNESS
    flushFrameCosts(postWorldLive,g_net.currentWorldToken(),proceduralLoad);
    if (queueDiagnostic)
        observeProceduralQueuePhase(gw,worldLive,queueDiagnosticTick,"post_apply");
#ifdef KENSHICOOP_NET_DIAG
    coop::engine::observeNativeWorldItemWorkBoundary(gw,"post_apply");
#endif
#endif

    // Coordinated load deferred-signal backstop: if the LOADGAME signal stalls
    // past the grace window, pump SaveManager::execute() once from end-of-tick.
    tickLoadPumpBackstop(gw);

    // Scenario onTick (harness) AFTER apply, so a join's RECV line reflects the
    // applied pos; latches the verdict + begins the capture hold on completion.
    tickScenarioTick(gw);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    tickOfflineRestore(gw);
#endif
}

// Title-screen update hook: a safe main-thread point every frame the menu is up.
// Wait g_cfg.autoLoadDelayMs after the first title frame AND until the save
// subsystem reports ready, then issue the deferred load once.
// SEH-guarded so a fault in the (title-screen-untested) GUI stack can never
// abort titleUpdate_hook before the bootstrap pump runs. No C++ unwind objects
// live in titleUpdate_hook, but coopPanelDrive uses std::string internally, so
// the guarded call lives in its own function (C2712).
void coopPanelDriveSeh() {
    __try { coopPanelDrive(); }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        static bool s_warned = false;
        if (!s_warned) { s_warned = true;
            coopErr("[coop-ui] panel tick FAULTED at title screen (guarded)"); }
    }
}

void titleUpdate_hook(TitleScreen* self) {
    pumpNetworkingMainThread();
    g_titleUpdate_orig(self);
#ifdef KENSHICOOP_HARNESS
    // A previously live strict case can reach its deadline back at the menu.
    // No native callbacks are dispatched with this null world.
    if (g_scenario && g_scenario->requiresPairedWorld()) tickScenarioStart(0);
    tickScenarioHold();
#endif

    // Bring-up trace: log once on the first title tick, then only when the
    // online state flips (the moment the user toggles ONLINE via F2), so the log
    // shows the menu hook is live and pinpoints the connect edge without spam.
    {
        static int s_lastRunning = -1;
        int running = g_net.isRunning() ? 1 : 0;
        if (running != s_lastRunning) {
            s_lastRunning = running;
            char b[176];
            _snprintf(b, sizeof(b) - 1,
                      "[boot] title-tick running=%d host=%d started=%d saveEmpty=%d",
                      running, g_cfg.isHost ? 1 : 0, g_gameStarted ? 1 : 0,
                      g_cfg.save.empty() ? 1 : 0);
            b[sizeof(b) - 1] = '\0'; coopLog(b);
        }
    }

    // Push-save-on-connect (join, main menu). A join that has gone ONLINE must
    // drain the connect edge, receive the host's pushed save, and load it while
    // still at the title screen - work that normally only runs in-game from
    // mainLoop_hook (gated on g_gameStarted). Pump the join half FIRST (before
    // the panel) so a GUI fault can never block it. gw is null: processNetEvents
    // only touches it under a gw&& guard, and the JOIN branches of driveSaveSync/
    // driveLoadSync never deref it. Wait for the SaveManager singleton, NOT for
    // local saves: a fresh join must process LOAD_GO and NACK a missing copy
    // before the host can stream it. The receiver still commits chunks to disk.
    if (g_net.isRunning() && !g_cfg.isHost && !g_gameStarted) {
        processNetEvents(0);
        if (g_cfg.saveSync) driveSaveSync();
        if (g_cfg.loadSync && coop::engine::savesReady()) driveLoadSync(0);
        // F2 panel + status banner while the join waits at the menu (guarded; the
        // host's world is the destination, so we skip the config auto-load for a
        // join session).
        coopPanelDriveSeh();
        return;
    }

    // Co-op panel (F2) at the main menu for the HOST / offline case: lets a user
    // toggle ONLINE and paste a Steam ID before any save is loaded. Guarded
    // because the title-screen GUI stack is otherwise unexercised.
    coopPanelDriveSeh();
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    tickOfflineRestore(0);
#endif

    if (g_autoLoadDone || g_cfg.save.empty()) return;

    DWORD now = GetTickCount();
    if (g_titleFirstTick == 0) { g_titleFirstTick = now; return; }
    if ((now - g_titleFirstTick) < g_cfg.autoLoadDelayMs) return;
    if (!coop::engine::savesReady()) return;

    bool loadIssued = false;
#ifdef KENSHICOOP_HARNESS
    // Lifecycle checks reload the saved world, including native-town fixtures.
    // Selecting a public-town target must not regenerate its native layout.
    const bool freshBeds=g_cfg.scenario=="procedural_beds";
    if (freshBeds || g_cfg.scenario == "critical_shops_squin" || g_cfg.scenario == "critical_shops_waystation") {
        loadIssued = coop::engine::probeImportFixture(g_cfg.save.c_str());
        if (freshBeds) coopLog(loadIssued ? "PROCBED IMPORT fresh native world issued"
                                        : "PROCBED IMPORT fixture preparation FAILED");
        else coopLog(loadIssued ? "CRITSHOP IMPORT fixture world NPCs issued"
                               : "CRITSHOP IMPORT fixture preparation FAILED");
    } else
#endif
    {
        loadIssued = coop::engine::loadSave(g_cfg.save);
    }
    if (loadIssued) {
        g_autoLoadDone = true;
        char m[128];
        _snprintf(m, sizeof(m) - 1,
                  "KenshiCoop: auto-load issued for save '%s' (after %lu ms settle)",
                  g_cfg.save.c_str(), (unsigned long)(now - g_titleFirstTick));
        m[sizeof(m) - 1] = '\0';
        coopLog(m);
    }
}

void startNetworking() {
    // Debug WAN simulation: when configured, hold/drop inbound entity batches so the
    // loopback harness exercises the real-latency path (interp + local enforcement)
    // instead of the ~0 ms same-frame delivery we'd otherwise validate against.
    g_net.setLocalName(g_cfg.playerName.c_str());

    if (g_cfg.netSimDelayMs || g_cfg.netSimJitterMs || g_cfg.netSimLossPct) {
        g_net.setNetSim(g_cfg.netSimDelayMs, g_cfg.netSimJitterMs, g_cfg.netSimLossPct);
        char b[128];
        _snprintf(b, sizeof(b) - 1,
                  "KenshiCoop: NET SIM on - delay=%ums jitter=+/-%ums loss=%u%%",
                  g_cfg.netSimDelayMs, g_cfg.netSimJitterMs, g_cfg.netSimLossPct);
        b[sizeof(b) - 1] = '\0';
        coopLog(b);
    }

    if (g_net.isRunning()) return; // selected provider/role are immutable until Disconnect
    coop::updater::RuntimeImageLoadGuard runtimeStart;
    if (!runtimeStart.allowed()) {
        g_panelStartError = "Runtime updated; restart Kenshi before starting a session.";
        coopErr(g_panelStartError.c_str());
        return;
    }
    g_panelStartError.clear();
    coop::NetStartOptions options;
    options.isHost = g_cfg.isHost;
    options.transport = g_cfg.transport == "steam" ? coop::NET_TRANSPORT_STEAM : coop::NET_TRANSPORT_UDP;
    options.port = g_cfg.port;
    if (g_cfg.transport != "steam" && g_cfg.transport != "udp") {
        g_panelStartError = "Unknown transport; choose Steam or UDP."; return;
    }
    if (g_cfg.port < 1 || g_cfg.port > 65535) {
        g_panelStartError = "UDP port must be between 1 and 65535."; return;
    }
    if (options.transport == coop::NET_TRANSPORT_STEAM) {
        if (!g_cfg.isHost && !coop::validSteamPeerId(g_cfg.steamPeer)) {
            g_panelStartError = "Enter the host's individual SteamID64."; return;
        }
        if (!g_cfg.isHost) options.remoteSteamId = g_cfg.steamPeer;
    } else if (!g_cfg.isHost) {
        std::string ip; int port = 0;
        if (!coop::parseUdpEndpoint(g_cfg.ip, ip, port)) {
            g_panelStartError = "Enter a numeric IPv4/IPv6 host endpoint."; return;
        }
        options.address = ip;
        if (port) options.port = port;
    }
    coopLog(g_cfg.isHost ? "KenshiCoop: starting native HOST" : "KenshiCoop: starting native CLIENT");
    bool ok = g_net.start(options, &g_inbound);
    coop::engine::configureInventoryTransactions(g_cfg.isHost,
        ok && g_cfg.invSync && (g_cfg.moneySync || g_cfg.storeSync),
        ok && g_cfg.invSync && g_cfg.moneySync);
    if (!ok) coopErr("KenshiCoop: selected native networking failed to start (no fallback)");
}

// Session handlers retain the world/save/bootstrap reset ordering. A live session
// cannot be switched/restarted by a UI draft or later lobby membership.
//
// applyUiSettings: while a session is live or launching (lockSession), its
// role, transport and endpoint belong to that session, not to the panel's
// toggles. Rewriting g_cfg.isHost under a running session flipped every
// role-keyed path (net events, save/load direction) to the other side. Only the
// nick is always taken - pushed to NetLink for the next HELLO/WELCOME. The UI is
// a separate module, so the nick and UDP host are re-validated here with the
// same parsers the panel uses; invalid values leave the config unchanged.
void applyUiSettings(const CoopUiSettings& s, bool lockSession) {
    if (!lockSession && !s.useSteam && g_cfg.transport == "steam")
        coop::steaminvite::reset(); // release borrowed metadata BEFORE selecting UDP
    if (!lockSession) {
        g_cfg.isHost    = s.isHost != 0;
        g_cfg.transport = s.useSteam ? "steam" : "udp";
        g_cfg.steamPeer = s.hostSteamId;
        if (s.udpIp[0]) {
            std::string ip;
            int port = 0;
            if (coop::parseUdpEndpoint(s.udpIp, ip, port)) g_cfg.ip = ip;
            else coopErr("[coop-ui] ignored an invalid UDP host from the panel");
        }
        if (s.udpPort >= 1 && s.udpPort <= 65535) g_cfg.port = s.udpPort;
    }
    if (s.playerName[0]) {
        std::string nick;
        if (coop::parsePlayerNick(s.playerName, nick) && !coop::isPoisonedNick(nick))
            g_cfg.playerName = nick;
        else
            coopErr("[coop-ui] ignored an invalid nick from the panel");
    }
}


// Push the nick to NetLink and write the connection memory to coop_config.json.
void persistConnectMemory(bool sessionKept) {
    g_net.setLocalName(g_cfg.playerName.c_str());
    coop::saveConnectMemory(g_cfg);
    char b[192];
    _snprintf(b, sizeof(b) - 1,
              "[coop-ui] remembered role=%s transport=%s peer=%llu ip=%s port=%d nick=%s%s",
              g_cfg.isHost ? "HOST" : "JOIN", g_cfg.transport.c_str(),
              (unsigned long long)g_cfg.steamPeer, g_cfg.ip.c_str(), g_cfg.port,
              g_cfg.playerName.empty() ? "-" : g_cfg.playerName.c_str(),
              sessionKept ? " (session live: role/transport/endpoint kept)" : "");
    b[sizeof(b) - 1] = '\0';
    coopLog(b);
}

void rememberUiSettings(const CoopUiSettings& ui) {
    const bool busy = g_net.isRunning();
    applyUiSettings(ui, busy);
    persistConnectMemory(busy);
}

// peerId: a Steam ID resolved by an invite (0 = none). ui: the panel's settings
// when the panel asked (0 for an invite).
void coopUiConnect(bool isHost, bool useSteam, unsigned long long peerId,
                   const CoopUiSettings* ui, bool reuseSessionSettings) {
    if (g_net.isRunning()) return;
    if (coop::updater::restartRequired()) {
        g_panelStartError = "Runtime updated; restart Kenshi before connecting.";
        coopErr(g_panelStartError.c_str());
        return;
    }
    g_net.stop(); // reap a failed worker before a new explicit connect
    if (!useSteam) coop::steaminvite::reset();
    // World is live here (reconnect from within a running game): despawn minted
    // proxies before clearing maps so a re-connect leaves no orphaned duplicates.
    sessionResetForUi();

    g_cfg.isHost    = isHost;
    g_cfg.transport = useSteam ? "steam" : "udp";

    // Point the log at the role this session ACTUALLY plays. The file name was
    // chosen at load time from coop_config.json "role", which defaults to "host"
    // and is only a remembered intent - so a fresh install that joins wrote its
    // whole session into KenshiCoop_host.log, and the join log players kept being
    // asked for had never been created under that name. Re-emit the banner after
    // the switch: build stamp, effective config and CAPS are the first things
    // wanted from a log, and without this they would be stranded in the file
    // nobody sends. No-op when the name already matches; skipped entirely when
    // KENSHICOOP_LOG is set, because the harness names its own files.
    if (getenv("KENSHICOOP_LOG") == 0) {
        const char* want = isHost ? "KenshiCoop_host.log" : "KenshiCoop_join.log";
        if (coop::logRetarget(want, isHost ? "HOST" : "JOIN"))
            logStartupBanner(); // only on a real switch - not once per Connect
    }

    // A harness reconnect must reuse the live target (including any inline
    // UDP port), not read or overwrite the player's remembered settings.
    if (!reuseSessionSettings) {
        // Panel Connect picks up file edits; invite and panel values win.
        coop::reloadPeerFromFile(g_cfg);
        if (peerId != 0) g_cfg.steamPeer = peerId;
        if (ui) applyUiSettings(*ui, false);
        persistConnectMemory(false);
    }
    // Host streams world NPCs; join drives. Under presence authority both do,
    // each for the cells it claims.
    g_repl.setStreamNpcs(isHost || g_cfg.cellAuth);
    // Ownership ranks must follow the role chosen in the panel. Only an explicit
    // KENSHICOOP_OWN_SQUAD override is preserved; otherwise recompute the default
    // (host owns {0}, join owns {1}). Without this, a session launched as HOST
    // that switches to JOIN keeps rank {0} and wrongly claims the host's player
    // squad, so that unit never moves on the client (unowned NPCs still sync).
    coop::resolveOwnRanks(g_cfg.ownRanks, isHost, g_cfg.ownRanksFromEnv);
    g_repl.setOwnRanks(g_cfg.ownRanks);

    std::string ranks;
    for (std::set<unsigned int>::const_iterator it = g_cfg.ownRanks.begin();
         it != g_cfg.ownRanks.end(); ++it) {
        char n[16]; _snprintf(n, sizeof(n) - 1, "%u", *it); n[sizeof(n) - 1] = '\0';
        if (!ranks.empty()) ranks += ",";
        ranks += n;
    }
    char b[176];
    _snprintf(b, sizeof(b) - 1,
              "[coop-ui] connect: role=%s transport=%s peer=%llu ownRanks={%s} src=%s",
              isHost ? "HOST" : "JOIN", g_cfg.transport.c_str(),
              (unsigned long long)g_cfg.steamPeer, ranks.c_str(),
              g_cfg.ownRanksFromEnv ? "env" : "role");
    b[sizeof(b) - 1] = '\0';
    coopLog(b);
    startNetworking();
}

// Called only after callback pumps return, and never destroys a live session.
void steamInviteConnect(unsigned long long peerId) {
    if (!g_net.isRunning() && g_cfg.transport == "steam")
        coopUiConnect(false, true, peerId, 0);
}

void coopUiDisconnect() {
    coopLog("[coop-ui] disconnect");
    g_net.stop(); // unconditional: a failed start leaves no live worker but a status
    coop::engine::configureInventoryTransactions(g_cfg.isHost,false,false);
    g_panelStartError.clear();
    coop::steaminvite::reset(); // leave any Steam lobby
    // World stays live on a manual disconnect: despawn minted proxies before
    // clearing maps so nothing lingers as a duplicate or gets baked into a save.
    sessionResetForUi();
}

#ifdef KENSHICOOP_HARNESS
static bool coopScenarioReconnectSession() {
    if (g_cfg.isHost || !g_net.isRunning()) return false;
    const bool steam=g_cfg.transport=="steam";
    coopUiDisconnect();
    coopUiConnect(false, steam, 0, 0, /*reuseSessionSettings=*/true);
    return g_net.isRunning();
}
#endif


// RE_Kenshi resolves the entry by its C++-mangled name (?startPlugin@@YAXXZ), so
// this must NOT be extern "C".
// ---------------------------------------------------------------------------
// PluginHooks (Phase 3): startPlugin's install wall, split into named phases.
// Each was lifted VERBATIM from startPlugin, so load-time behavior + ordering
// are unchanged; startPlugin now reads as loadConfig -> banner -> hook -> wire.
// ---------------------------------------------------------------------------

// Startup log roster: load banner, fake-skew notice, build stamp, role line,
// and the effective (resolved) config summary. Answerable from the log alone.
void logStartupBanner() {
    coopLog("KenshiCoop loaded! (clean rebuild)");
    if (g_cfg.fakeClockSkewMs != 0) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "KenshiCoop: FAKE clock skew injected: %+ld ms",
                  g_cfg.fakeClockSkewMs);
        b[sizeof(b) - 1] = '\0';
        coopLog(b);
    }
    // Build stamp: changes every compile, so the test runner can confirm a fresh
    // DLL is actually deployed (anti-stale guard) rather than an old cached copy.
    {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "KenshiCoop: build %s %s", __DATE__, __TIME__);
        b[sizeof(b) - 1] = '\0';
        coopLog(b);
    }
    {
        char b[128];
        _snprintf(b, sizeof(b) - 1,
                  "KenshiCoop: role=%s proto=v%u port=%d save='%s'",
                  g_cfg.isHost ? "HOST" : "JOIN", (unsigned)coop::PROTOCOL_VERSION,
                  g_cfg.port, g_cfg.save.c_str());
        b[sizeof(b) - 1] = '\0';
        coopLog(b);
    }
    // Effective (resolved) config roster: which sync channels are actually on/off
    // for THIS run + the key tuning knobs. Answerable from the log alone.
    coopLog(coop::describeConfig(g_cfg).c_str());
}
} // namespace

// Main-thread tick hook. GameWorld exposes both the virtual and the non-virtual
// _NV_mainLoop_GPUSensitiveStuff (same RVA); GetRealAddress only works on the
// _NV_ variant. Returns false (caller aborts startup) if the hook can't install.
bool installMainLoopHook() {
    if (KenshiLib::SUCCESS !=
        KenshiLib::AddHook(
            KenshiLib::GetRealAddress(&GameWorld::_NV_mainLoop_GPUSensitiveStuff),
            &mainLoop_hook, &g_mainLoop_orig)) {
        coopErr("KenshiCoop: could not install main-loop hook!");
        return false;
    }
    return true;
}

// Resolve engine symbols and apply every replicator configuration knob (stream
// scope, ownership ranks, interp/drive/combat tuning, audit rows, and the
// channel enables that are pure config - the detour-backed channels are wired in
// installEngineDetours).
void configureReplicator() {
    g_repl.setProceduralWorld(&g_procedural);
    coop::engine::configureInventoryTransactions(g_cfg.isHost,
        g_net.isRunning() && g_cfg.invSync && (g_cfg.moneySync || g_cfg.storeSync),
        g_net.isRunning() && g_cfg.invSync && g_cfg.moneySync);
    coop::engine::setEnvironmentActorResolvers(&coopEncodeEnvironmentActor,&coopResolveEnvironmentActor);
    g_repl.bindEnvironmentPickups(&g_environment);
    coop::engine::resolve();

    // Stage 4: the host streams nearby world NPCs (host-authoritative) in addition
    // to its squad; the join resolves each by hand and drives it like a squad body.
    if (g_cfg.isHost || g_cfg.cellAuth) g_repl.setStreamNpcs(true);

    // Bidirectional presence: this client owns (controls + streams) a disjoint set of
    // the shared squad chosen by save-stable hand-rank; it drives the peer's owned
    // members from their stream. Default leader-first: host {0}, join {1}.
    g_repl.setOwnRanks(g_cfg.ownRanks);
    {
        std::string ranks;
        for (std::set<unsigned int>::const_iterator it = g_cfg.ownRanks.begin();
             it != g_cfg.ownRanks.end(); ++it) {
            char num[16]; _snprintf(num, sizeof(num) - 1, "%u", *it); num[sizeof(num)-1] = '\0';
            if (!ranks.empty()) ranks += ",";
            ranks += num;
        }
        std::string m = "KenshiCoop: ownership ranks = {" + ranks + "} (bidirectional presence)";
        coopLog(m.c_str());
    }

    // Protocol 36 movement-smoothness knobs (KENSHICOOP_INTERP_* / _CATCHUP_K /
    // _SNAP_DIST): live-tune the interp window and the walk-drive gains for WAN
    // A/B runs. Defaults reproduce the historical constants exactly.
    {
        coop::InterpConfig ic;
        ic.minDelayMs  = g_cfg.interpMinDelayMs;
        ic.maxDelayMs  = g_cfg.interpMaxDelayMs;
        ic.maxExtrapMs = g_cfg.interpMaxExtrapMs;
        ic.staleMs     = g_cfg.interpStaleMs;
        ic.snapDistSq  = g_cfg.interpSnapDist * g_cfg.interpSnapDist;
        ic.cadenceDelayK     = g_cfg.interpCadenceK;
        ic.maxCadenceDelayMs = g_cfg.interpMaxCadenceDelayMs;
        g_repl.setInterpConfig(ic);
        g_repl.setDriveTuning(g_cfg.catchupK, g_cfg.snapDist, g_cfg.snapSeconds);
        g_repl.setCombatTuning(g_cfg.combatSoftDist, g_cfg.combatSnapDist,
                               g_cfg.combatBigSnapDist, g_cfg.combatSlideMax,
                               g_cfg.combatConvergeMs);
        g_repl.setSendStamp(g_cfg.sendStamp);
        g_repl.setCensusRadius(g_cfg.censusRadius);
        g_repl.setSpawnMintRadius(g_cfg.spawnMintRadius);
        g_repl.setAdoptRadius(g_cfg.adoptRadius);
        g_repl.setCensusParkDist(g_cfg.censusParkDist);
        g_repl.setCensusWalkDist(g_cfg.censusWalkDist);
        g_repl.setCensusFreezeAi(g_cfg.censusFreezeAi);
        g_repl.setAttentionRadius(g_cfg.attentionRadius);
        g_repl.setCellAuth(g_cfg.cellAuth);
        g_repl.setCellCollapse(g_cfg.cellCollapse);
        g_repl.setSpeedCombatCap(g_cfg.speedCombatCap);
        g_repl.setStarveHold(g_cfg.starveHoldMs);
        // Camera-anchored interest (protocol 43): engine-side master enable
        // for the camera anchors in interestCenters.
        coop::engine::setCamInterest(g_cfg.camInterest);
        // travel_parity needs the 5 s SCENARIO WORLD/WNPC worldstate rows on
        // both sides; npc_sync feeds the same rows to the anti-zombie oracle
        // (Phase 2 mid-band tier: a populated town run has moving census-band
        // NPCs, which the hop corridor mostly lacks). Every other scenario
        // stays quiet (log volume).
        // run_apart joins them because the population question it exists to ask
        // - who holds a body while the two squads are 146,000 u apart and one
        // camera is on the other's town - can only be answered by cross-matching
        // the two sides' enumerated sets, hand by hand, with the authority class
        // each side assigned. The aggregate counters cannot: a creature visible
        // on one client and absent on the other leaves every bucket balanced.
        g_repl.setAuditRows(g_cfg.scenario == "travel_parity" ||
                            g_cfg.scenario == "split_far" ||
                            g_cfg.scenario == "run_apart" ||
                            g_cfg.scenario == "npc_sync" ||
                            g_cfg.scenario == "ambient_pose" ||
                            g_cfg.scenario == "world_parity" ||
                            g_cfg.scenario == "escape_cohesion" ||
                            g_cfg.scenario == "jail_probe" ||
                            g_cfg.scenario == "jail_soak" ||
                            g_cfg.jailProbe);  // manual -JailProbe: no scenario name
        char b[260];
        _snprintf(b, sizeof(b) - 1,
                  "KenshiCoop: interp delay=%u-%ums extrap=%ums stale=%ums snap=%.0fu "
                  "drive catchupK=%.2f snapDist=%.1fu snapSec=%.2f sendStamp=%d "
                  "census=%.0fu mint=%.0fu park=%.0fu walk=%.0fu starveHold=%ums",
                  g_cfg.interpMinDelayMs, g_cfg.interpMaxDelayMs,
                  g_cfg.interpMaxExtrapMs, g_cfg.interpStaleMs, g_cfg.interpSnapDist,
                  g_cfg.catchupK, g_cfg.snapDist, g_cfg.snapSeconds,
                  g_cfg.sendStamp ? 1 : 0,
                  g_cfg.censusRadius, g_cfg.spawnMintRadius, g_cfg.censusParkDist,
                  g_cfg.censusWalkDist, g_cfg.starveHoldMs);
        b[sizeof(b) - 1] = '\0';
        coopLog(b);
    }

    // Carried-body sync (protocol 18, default ON): reliable pickup/drop edges +
    // self-healing carried state. KENSHICOOP_CARRY_SYNC=0 is the A/B escape hatch.
    g_repl.setCarrySync(g_cfg.carrySync);

    // Furniture occupancy sync (protocol 19, default ON): reliable bed/cage
    // enter/exit edges + self-healing occupancy state. KENSHICOOP_FURN_SYNC=0
    // is the A/B escape hatch.
    g_repl.setFurnSync(g_cfg.furnSync);
    g_repl.setChainSync(g_cfg.chainSync);
    g_repl.setStealthSync(g_cfg.stealthSync);

    // Prone posture sync (protocol 53, default ON): driven copies are posed with
    // the owner's exact ProneState so an injured crawler is not walk-driven
    // upright. KENSHICOOP_PRONE_SYNC=0 is the A/B escape hatch.
    g_repl.setProneSync(g_cfg.proneSync);

    // Shared money pool (protocol 52, default ON): one host-authoritative purse
    // both players spend from. KENSHICOOP_MONEY_SYNC=0 is the A/B escape hatch
    // (and the shop_probe baseline).
    g_repl.setMoneySync(g_cfg.moneySync);

    // Runtime-spawn proxy replication (protocol 21, default ON): the join mints
    // local proxy bodies for host runtime spawns it cannot resolve by hand.
    // KENSHICOOP_SPAWN_SYNC=0 is the A/B escape hatch (spawn_probe forces off).
    g_repl.setSpawnSync(g_cfg.spawnSync);

    // AI-gating probe (join side): recruit diverged NPCs to test the inhabit lever.
    if (!g_cfg.isHost && g_cfg.probeRecruit) g_repl.setProbeRecruit(true);
}

// Install every engine detour + set the detour-backed channel enables (AI
// suspend, task-select spike, jail probes, damage guard, shop, trade veto, item
// drop, recruit/squad/faction/build/dismantle, coordinated save/load).
void installEngineDetours() {
#ifdef KENSHICOOP_HARNESS
    // configureReplicator has resolved the SDK before this optional installation.
    if (proceduralQueueDiagnosticEnabled()) {
        const unsigned int mask=coop::engine::installProceduralMessageDiagnosticHooks();
        char line[320];
        _snprintf(line,sizeof(line)-1,
            "[procqueue-hooks] install installedMask=%u requiredMask=%u bits=1:sysMessage,2:urgent,4:noDuplicates,8:processSysMessages,16:nodeBirth installation=%s diagnostic=INCONCLUSIVE queueAssociation=UNPROVEN completeness=UNPROVEN",
            mask,coop::engine::PROCEDURAL_MESSAGE_HOOK_MASK,
            mask==coop::engine::PROCEDURAL_MESSAGE_HOOK_MASK?"all_installed":"partial_inconclusive");
        line[sizeof(line)-1]=0; coopLog(line);
    }
#endif
    // AI-suspend (BOTH roles, DEFAULT ON): detour Character::periodicUpdate so
    // any body a client DRIVES from the peer's stream stops self-tasking (decision
    // layer off) while still animating. Faction is untouched - we hold the body's
    // current action instead of letting the AI re-decide and wander/thrash. This
    // is the universal QUIETING layer (doctrine 15 amendment); per-class APPLY
    // levers sit on top. KENSHICOOP_AI_SUSPEND=0 disables (A/B escape hatch).
    //
    // Phase 1b: enabled on the HOST too (was join-only). The host drives nothing
    // in the classic host-authoritative single-direction case (it owns every
    // NPC), so this is a no-op there. But once a recruit is TRANSFERRED into the
    // join's tab, control flips to the join and the HOST must now drive that
    // peer-owned squad member - without suspend it self-follows the host's leader
    // and shows the same slow-walk/snap artifact the join had. applyTargets only
    // ever suspends bodies we drive (peer-owned), so a host-owned NPC/leader is
    // never quieted by this.
    if (g_cfg.aiSuspend) {
        if (coop::engine::installAiSuspendHook()) {
            g_repl.setAiSuspend(true);
            coopLog("[ai] periodicUpdate detour installed; AI-suspend ON (default)");
        } else {
            coopLog("[ai] FAILED to install periodicUpdate detour; AI-suspend disabled");
        }
    }
    // Task-selection observation spike (KENSHICOOP_TASK_SPIKE, off by default):
    // passive detour on CharBody::setCurrentAction to prove the selection seam is
    // hookable in isolation and log the chosen task tuple per body. No behavior
    // change - a diagnostic for the "stream selection, not motion" direction.
    if (g_cfg.taskSelectSpike) {
        if (coop::engine::installTaskSelectSpikeHook()) {
            coop::engine::setTaskSelectSpike(true);
            coopLog("[spike] setCurrentAction detour installed; task-select observation ON (KENSHICOOP_TASK_SPIKE)");
        } else {
            coopLog("[spike] FAILED to install setCurrentAction detour (seam unresolved)");
        }
    }
    // Jail put-to-work desync spike: correlated [jail] STATE traces (read-only).
    g_repl.setJailProbe(g_cfg.jailProbe);
    if (g_cfg.jailProbe)
        coopLog("[jail] KENSHICOOP_JAIL_PROBE=1: captive-state [jail] STATE tracing ON");
    // Jail put-to-work observation spike (Phase A): host runs the captive
    // unopposed and logs its trajectory ([jail] OBSERVE) to classify intent.
    g_repl.setJailObserve(g_cfg.jailObserve);
    if (g_cfg.jailObserve)
        coopLog("[jail] KENSHICOOP_JAIL_OBSERVE=1: captive drive/suspend/self-heal OFF; [jail] OBSERVE tracing ON");
    // Step-2 experiment: sitter no-detach A/B (manual runs only; off by default).
    if (!g_cfg.isHost && g_cfg.noDetach) {
        g_repl.setNoDetach(true);
        coopLog("[quiet] KENSHICOOP_NO_DETACH=1: sitter detachFromTownAI SKIPPED (experiment)");
    }

    // Divergence-gated authority (join side, DEFAULT ON since the step-4 A/B):
    // trust world NPCs whose local AI sustainedly agrees with the host; drive
    // only divergence. KENSHICOOP_GATE_AUTHORITY=0 disables (A/B escape hatch).
    if (!g_cfg.isHost && g_cfg.gateAuthority) {
        g_repl.setGateAuthority(true);
        coopLog("[trust] divergence-gated authority ON (default; KENSHICOOP_GATE_AUTHORITY=0 disables)");
    }

    // Damage guard (BOTH sides, DEFAULT ON): locally-simulated melee hits on
    // driven bodies are suppressed (HIT_MISSED) so cosmetic fights cannot diverge
    // the local-only medical model. The guard set is "every body this client
    // drives": the peer's world-NPC copies on the join, the peer's SQUAD-member
    // copies on the host (host-side extension 2026-07-06 - phase-1 player_combat
    // measured the host's copy of a join victim bleeding 40+ blood while the
    // join's guarded copies stayed at 0). KENSHICOOP_DAMAGE_GUARD=0 disables.
    if (g_cfg.damageGuard) {
        if (coop::engine::installDamageGuardHook()) {
            g_repl.setDamageGuard(true);
            // Join-dealt authoritative damage report (protocol 45): only the JOIN
            // reports (the HOST owns + simulates world NPCs, so its own swings land
            // natively). Enabling report mode on the join makes the guard accumulate
            // the damage its player-squad melee WOULD have dealt to driven world-NPC
            // copies; publishCombatHits forwards it and the host wounds the real body.
            // Both sides accumulate guarded hits: join→NPC wounds (host applies
            // HP) and hits on a driven peer-squad body (owner shows a floater).
            g_repl.setReportCombat(true);
            coopLog(g_cfg.isHost
                ? "[dmg] hitByMeleeAttack detour installed; damage guard ON + hit report ON (host)"
                : "[dmg] hitByMeleeAttack detour installed; damage guard ON + combat-hit report ON (join)");
        } else {
            coopLog("[dmg] FAILED to install hitByMeleeAttack detour; damage guard disabled");
        }
    }

    // Purchase observability (protocol 52 groundwork): log every real trade-UI
    // purchase ("[shop] BUY-LOCAL"), the field evidence for the vendor-stock
    // mirror design. Rides the money-sync gate.
    if (g_cfg.invSync && g_cfg.moneySync) {
        if (coop::engine::installShopHook())
            coopLog("[shop] native player commerce and quote guards installed");
        else
            coopLog("[shop] FAILED to install native player commerce hooks");
    }

    // Exact completed native inventory/equipment moves; the trade veto remains opt-in.
    coop::engine::setInvOwnerClassifier(&coopInvOwnerClass, &coopInvAuthority);
    coop::engine::setBlockXfer(g_cfg.blockXfer);
    const bool captureInventoryTransfers=g_cfg.xferSync || g_cfg.worldSync ||
        (g_cfg.invSync && (g_cfg.moneySync || g_cfg.storeSync));
    bool inventoryGuardReady=false;
    if (captureInventoryTransfers || environmentItemsEnabled()) {
        inventoryGuardReady=coop::engine::installXferBlockHook(captureInventoryTransfers);
        if (inventoryGuardReady)
            coopLog(!captureInventoryTransfers
                ? "[environment] inventory freeze detours installed; legacy transfer capture OFF"
                : g_cfg.blockXfer
                    ? "[xfer] drag detours installed; cross-owner trade veto ON (drop to transfer)"
                    : "[xfer] drag/equipment detours installed; completed transfers captured");
        else
            coopLog("[xfer] FAILED to install drag detours; cross-owner trade veto degraded");
    }

    // ENV needs positive native drop origin even when the legacy world-item
    // channel is disabled. Only that channel owns/drains published drop edges.
    bool itemDropHookReady=false;
    if (g_cfg.worldSync || environmentItemsEnabled()) {
        itemDropHookReady=coop::engine::installItemDropHook(g_cfg.worldSync);
        if (itemDropHookReady)
            coopLog(g_cfg.worldSync
                ? "[wi] dropItem detour installed; query-free drop capture ON"
                : "[environment] dropItem detour installed; ordinary drop origin ON; legacy edge publication OFF");
        else
            coopLog("[wi/environment] FAILED to install dropItem detour; native drop observation unavailable");
    }

    // Recruitment sync (protocol 23, default ON): detour PlayerInterface::
    // recruit so every successful local recruit (dialog or programmatic)
    // authors a reliable EVT_RECRUIT; the peer re-keys its local copy of the
    // recruited body to the new stream key. KENSHICOOP_RECRUIT_SYNC=0 is the
    // A/B escape hatch (recruit_probe forces it off to keep the unsynced
    // baseline measurable).
    g_repl.setRecruitSync(g_cfg.recruitSync);
    // Squad management sync (protocol 35, default ON): pointer-diff move
    // edges -> EVT_SQUAD_MOVE re-keys + the container-rank latch (mid-session
    // tabs append instead of reshuffling ownership). KENSHICOOP_SQUAD_SYNC=0
    // is the A/B escape hatch (squad_probe forces it off to keep the unsynced
    // baseline measurable).
    g_repl.setSquadSync(g_cfg.squadSync);
    g_repl.setFactionSync(g_cfg.factionSync);
    g_repl.setTimeSync(g_cfg.timeSync);
    g_repl.setTimeBrake(g_cfg.timeBrake);
    g_repl.setDoorSync(g_cfg.doorSync);
    g_repl.setBuildSync(g_cfg.buildSync);
    g_repl.setBdoorSync(g_cfg.bdoorSync);
    g_repl.setHungerSync(g_cfg.hungerSync);
    g_repl.setProdSync(g_cfg.prodSync);
    g_repl.setResearchSync(g_cfg.researchSync);
    g_repl.setDeedSync(g_cfg.deedSync);
    g_repl.setFixtureSync(g_cfg.fixtureSync);
    // Protocol 34: the HOST authors every storage/machine container near the
    // interest centers (the ~1 Hz census inside publishInventories); the join
    // reconciles via the translated key. Host-only flag - the join must never
    // census-author (host-authoritative world containers). Layered on invSync
    // (publishInventories is the carrier and is gated on it below).
    g_repl.setStoreSync(g_cfg.storeSync);
    if (g_cfg.recruitSync) {
        if (coop::engine::installRecruitHook())
            coopLog("[recruit] recruit detour installed; recruitment sync ON");
        else
            coopLog("[recruit] FAILED to install recruit detour; recruitment sync degraded (no local-edge detection)");
    }

    // Build-placement observability (protocol 27): detour RootObjectFactory::
    // createBuilding so every REAL build-mode commit logs its template +
    // transform + runtime hand ("[build] LOCAL-PLACE") and queues an edge for
    // the sync layer. Installed for the sync AND for build_probe (which
    // measures the unsynced baseline but wants the placement evidence).
    if (coop::engine::installBuildHook())
        coopLog("[build] createBuilding capture installed; procedural provenance enabled before world load");
    else
        coopLog("[build] FAILED to install placement/procedural capture");
    const bool groundItemIdentityReady=coop::engine::installGroundItemIdentityHooks();
    if (!coop::engine::installProceduralWorldHooks())
        coopErr("[procworld] required native hooks unavailable; procedural READY remains blocked");
    if (!coop::engine::setNativeBootstrapWorldWork(0,false))
        coopErr("[boot] native paused-world/background population boundary unavailable; world sync remains blocked");
    if (environmentItemsEnabled()) {
        if (!inventoryGuardReady || !itemDropHookReady || !coop::engine::installEnvironmentItemHooks())
            coopErr("[environment] native origin/interaction hooks unavailable; experimental reconciliation remains pending");
    }
#ifdef KENSHICOOP_HARNESS
    else if (!coop::engine::installEnvironmentItemTraceHooks())
        coopErr("[environment] diagnostic-only trace hooks unavailable; authority remains OFF");
#endif
    // A native NEWGAME does not pass through either SaveManager::load hook.
    // Arm its first identity/source epoch before any world objects are created;
    // later admitted loads still advance and clear it at the existing boundary.
    if (groundItemIdentityReady && !coop::engine::groundItemIdentityGeneration())
        coop::engine::clearGroundItemIdentityRecords();

    // Dismantle observability (protocol 28): detour Building::
    // notifyConstructionDismantling so every UI dismantle logs its hand
    // ("[build] LOCAL-DISMANTLE") and queues a removal edge for the sync
    // layer. Installed for the sync AND for bdoor_probe (unsynced baseline,
    // but the edge evidence is the finding).
    if (g_cfg.bdoorSync || g_cfg.scenario == "bdoor_probe") {
        if (coop::engine::installDismantleHook())
            coopLog("[build] dismantle detour installed; removal logging ON");
        else
            coopLog("[build] FAILED to install dismantle detour; removal logging degraded");
    }

    // Faction-relation observability (protocol 24): detour both affectRelations
    // overloads so every REAL relation mutation logs its cause ("[fac] AFFECT")
    // and records a delta for the sync layer. Installed for the sync AND for
    // faction_probe (which measures the unsynced baseline but needs the
    // cause-attribution evidence).
    if (g_cfg.factionSync || g_cfg.scenario == "faction_probe") {
        if (coop::engine::installFactionHooks())
            coopLog("[fac] affectRelations detours installed; relation logging ON");
        else
            coopLog("[fac] FAILED to install affectRelations detours; relation logging degraded");
    }

    // Coordinated save (protocol 31): detour SaveManager::save so every local
    // save (menu, quicksave, autosave timer, programmatic bake) logs its
    // "[save] LOCAL-SAVE" edge and queues a SaveEdge - the trigger for the
    // host-authoritative save transfer (and the join's REQ forwarding).
    // save_probe installs it too but measures the raw behaviour alone
    // (saveSync forced off - no coordination on top).
    if (g_cfg.saveSync || g_cfg.scenario == "save_probe") {
        if (coop::engine::installSaveHook())
            coopLog(g_cfg.saveSync
                ? "[save] save detour installed; coordinated save ON"
                : "[save] save detour installed; save-edge logging ON");
        else
            coopLog("[save] FAILED to install save detour; coordinated save degraded");
    }

    // Coordinated load (protocol 32): detour SaveManager::load so every local
    // load (menu, title screen, programmatic) logs its "[load] LOCAL-LOAD"
    // edge and queues a LoadEdge - the trigger for the host-authoritative
    // load broadcast (and the join's REQ forwarding / suppression).
    // load_probe installs it too but measures the raw world swap alone
    // (loadSync forced off - no coordination on top).
    bool observeLoads=g_cfg.loadSync || g_cfg.scenario == "load_probe";
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    // Offline restores need the same genuine load epoch/lifetime reset, not
    // a fabricated generation increment or network synchronization.
    observeLoads=observeLoads || offlineRestoreDiagnostic();
#endif
    if (observeLoads) {
        if (coop::engine::installLoadHook())
            coopLog(g_cfg.loadSync
                ? "[load] load detour installed; coordinated load ON"
                : "[load] load detour installed; load-edge logging ON");
        else
            coopLog("[load] FAILED to install load detour; coordinated load degraded");
    }
}

// Always install the context-free MAIN pump at the title screen, including a
// harness with no configured save. GUI, auto-load and bootstrap have their own
// gates inside the hook; none may prevent selected Steam callback pumping.
void installTitleHook() {
        if (KenshiLib::SUCCESS !=
            KenshiLib::AddHook(
                KenshiLib::GetRealAddress(&TitleScreen::_NV_update),
                &titleUpdate_hook, &g_titleUpdate_orig)) {
            coopErr("KenshiCoop: could not install title-screen hook (native MAIN pump + F2/bootstrap/auto-load disabled here)");
        } else if (!g_cfg.save.empty()) {
            std::string m = "KenshiCoop: title hook armed (auto-load save '" + g_cfg.save + "')";
            coopLog(m.c_str());
        } else {
            coopLog("KenshiCoop: title hook armed (F2 panel + push-on-connect at menu; no auto-load save)");
        }
}

__declspec(dllexport) void startPlugin() {
    coop::loadConfig(g_cfg);
    // The fake clock skew must be armed BEFORE the first log line so every
    // timestamp in this run (and every time-sync packet) shares the skewed clock.
    coop::logSetFakeSkewMs(g_cfg.fakeClockSkewMs);
    coop::logInit(g_cfg.logPath.c_str(), g_cfg.isHost ? "HOST" : "JOIN");

    // Fault-time crash dumps, installed before anything else can fault. RE_Kenshi's
    // own dump is written from a late filter and carries no usable frames, which is
    // where the 2026-08-03 crash investigation dead-ended; ours chains to RE_Kenshi's
    // filter afterwards, so its emergency save is unaffected. See core/CrashDump.h.
    {
        std::string dir = g_cfg.logPath;
        size_t cut = dir.find_last_of("\\/");
        dir = (cut == std::string::npos) ? std::string(".") : dir.substr(0, cut);
        coop::crashdump::install(dir.c_str(), g_cfg.isHost ? "host" : "join");
    }

    logStartupBanner();

    // Recover the complete native DLL set BEFORE hooks can load UI/providers.
    // Recovery may restore an older core on disk while this image remains mapped;
    // continuing would mix that mapped core with restored companions.
    if (!coop::updater::sweepOldImage()) {
        coopErr("KenshiCoop: native update recovery requires restart/inspection; initialization stopped");
        return;
    }
#if !defined(KENSHICOOP_HARNESS) && !defined(KENSHICOOP_NET_DIAG) && !defined(_DEBUG)
    coop::updater::start(coop::updater::settingsFromConfig(),
                         coop::COOP_BUILD_VERSION, (unsigned)coop::PROTOCOL_VERSION);
#endif // private sweep only inspects markers; private builds never start updates

    // Hook the main-thread tick FIRST (early-return on failure), then wire the
    // replicator, engine detours and UI hooks as named install phases.
    if (!installMainLoopHook())
        return;

    configureReplicator();

    installEngineDetours();

    installTitleHook();

    if (g_cfg.testSeconds > 0) {
        char b[96];
        _snprintf(b, sizeof(b) - 1,
                  "KenshiCoop: test mode - self-exit %d s after scenario arm/gameplay starts",
                  g_cfg.testSeconds);
        b[sizeof(b) - 1] = '\0';
        coopLog(b);
    }

    // Scenario harness: build the selected scenario (both host & join run it; it
    // branches on host/join internally). Unknown names are logged and ignored.
    // Harness/Debug only - the shipped Release DLL has no scenario runner.
#ifdef KENSHICOOP_HARNESS
    if (!g_cfg.scenario.empty()) {
        g_scenario = coop::makeScenario(g_cfg.scenario);
        if (g_scenario) {
            std::string m = "KenshiCoop: scenario armed '" + g_cfg.scenario + "'";
            coopLog(m.c_str());
        } else {
            std::string m = "KenshiCoop: unknown scenario '" + g_cfg.scenario + "'";
            coopErr(m.c_str());
        }
    }
#endif

    // Session start policy (in-game panel, 2026-07-14): the unattended harness
    // (a scenario or a self-exit timer) ALWAYS auto-starts - it never touches the
    // F2 panel. An interactive install DEFERS the session to the panel's Connect
    // unless KENSHICOOP_AUTOCONNECT=1 restores load-time auto-start from the
    // env/config role+transport+peer (the legacy launcher behaviour).
    bool autoStart = g_cfg.autoConnect || !g_cfg.scenario.empty() || g_cfg.testSeconds > 0;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    // Explicit offline diagnostics suppress only implicit unattended startup.
    if (offlineRestoreDiagnostic()) {
        autoStart = g_cfg.autoConnect;
        coopLog("OFFLINE_RESTORE enabled=1 implicitScenarioTimerNetworkStart=0");
    }
#endif

    // Metadata and native callbacks run only at the MAIN hooks and only for the
    // selected Steam mode. UDP never acquires/initializes/pumps game Steam.

    if (autoStart) {
        startNetworking();
    } else {
        coopLog("KenshiCoop: session DEFERRED - press F2 in-game to pick role/transport, "
                "enter the friend's Steam ID, and check CONNECTED");
    }
}

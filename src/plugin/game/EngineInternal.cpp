// EngineInternal.cpp (formerly Engine.cpp - monolith split, 2026-07-12). This
// file owns the shared engine-access substrate for every Engine*.cpp domain TU:
//   * the g_* resolved-function-pointer registry + hook trampolines/queues
//     (declared extern in EngineInternal.h - this is their ONE definition
//     point; the documentation for each lives here, with its definition);
//   * engine::resolve() - all KenshiLib::GetRealAddress resolution;
//   * hook detour bodies + install* entry points;
//   * Stage-0 runtime (gameplay-live gate, save/load coordination);
//   * shared internal helpers used by more than one domain TU.
// Domain operations live in the Engine*.cpp TUs (see resources/CODE_MAP.md).
// The include prelude (Boost guards first) rides EngineInternal.h.

#include "EngineInternal.h"
#include <intrin.h>
#include "InventoryTransactionBridge.h"
#include "EngineEnvironmentItems.h"
#include <kenshi/gui/InventoryGUI.h>
#include <kenshi/ShopTraderInventory.h>
#ifdef KENSHICOOP_HARNESS
#include <kenshi/SaveFileSystem.h>
#endif

namespace coop {
namespace engine {

// ---- Phase 5c: typed, throttled SEH-fault accounting ------------------------
// Per-op counter + last-log timestamp. Main-thread only (engine invariant), so
// plain statics need no locking. Declarations live in EngineFaults.h.
namespace {
struct FaultState { unsigned int count; unsigned long lastMs; };
FaultState g_faults[FAULT_OP_COUNT] = { { 0, 0 } };
const char* const kFaultNames[FAULT_OP_COUNT] = {
    "resolve_char",   // FAULT_RESOLVE_CHAR
    "resolve_object", // FAULT_RESOLVE_OBJECT
    "hand_read",      // FAULT_HAND_READ
    "inv_of",         // FAULT_INV_OF
    "capture",        // FAULT_CAPTURE
    "apply",          // FAULT_APPLY
    "other"           // FAULT_OTHER
};
} // namespace

const char* faultOpName(FaultOp op) {
    if ((unsigned)op >= (unsigned)FAULT_OP_COUNT) return "unknown";
    return kFaultNames[op];
}

unsigned int faultCount(FaultOp op) {
    if ((unsigned)op >= (unsigned)FAULT_OP_COUNT) return 0;
    return g_faults[op].count;
}

void noteFault(FaultOp op) {
    if ((unsigned)op >= (unsigned)FAULT_OP_COUNT) return;
    FaultState& s = g_faults[op];
    ++s.count;
    unsigned long now = coop::wallClockMs();
    if (faultShouldLog(s.count, now, &s.lastMs, 1000)) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "[engine] FAULT op=%s n=%u",
                  faultOpName(op), s.count);
        b[sizeof(b) - 1] = '\0';
        coop::logLine(b);
    }
}

// SaveManager entry points, resolved at load. getSingleton is a static member;
// load(name) is __thiscall (passed via __fastcall self in RCX).
typedef SaveManager* (__fastcall* SaveMgrGetFn)();
typedef void         (__fastcall* SaveMgrLoadNameFn)(SaveManager* self, const std::string* name);
typedef void         (__fastcall* SaveMgrSaveNameFn)(SaveManager* self, const std::string* name,
                                                     bool autosave);

SaveMgrGetFn        g_getFn        = 0;
SaveMgrLoadNameFn   g_loadFn       = 0;
SaveMgrSaveNameFn   g_saveFn       = 0;

// Protocol 31 (coordinated save): SaveManager::getCurrentGame / getSavePath.
// Both return `const std::string&` - a member returning a reference puts `this`
// in RCX and the referent's ADDRESS in RAX, so model them as pointer-returning
// (the TaskerDescFn precedent). Spike 39 quoted their RVAs from SaveManager.h
// but they were never called at runtime until now (save_probe validates them).
typedef const std::string* (__fastcall* SaveMgrStrFn)(SaveManager* self);
SaveMgrStrFn g_saveMgrCurGameFn = 0;
SaveMgrStrFn g_saveMgrPathFn    = 0;

// Protocol 32: SaveManager::execute - the deferred-signal consumer (performs
// the actual save/load/import/new-game named by the pending signal). The
// title-screen loop calls it; mid-session nothing does, so the coordinated
// load pumps it manually from the end of the main-loop tick.
typedef void (__fastcall* SaveMgrExecFn)(SaveManager* self);
SaveMgrExecFn g_saveMgrExecFn = 0;
#ifdef KENSHICOOP_HARNESS
typedef SaveFileSystem* (__fastcall* FileSystemGetFn)();
typedef void (__fastcall* FileSystemSyncFn)(SaveFileSystem*);
static FileSystemGetFn g_saveFileSystemGet=0;
static FileSystemSyncFn g_saveFileSystemSyncOrig=0;
static bool g_saveSyncHookAttempted=false,g_saveSyncHookReady=false;
struct NativeSaveCompletion {
    SaveManager* manager;
    SaveFileSystem* fileSystem;
    unsigned __int64 token;
    unsigned int identityGeneration;
    DWORD thread;
    bool armed,accepted,complete,failed;
    char name[coop::SAVE_NAME_LEN],folder[2048];
};
static NativeSaveCompletion g_nativeSaveCompletion={};
static unsigned __int64 g_nativeSaveToken=0;
static bool nativeSaveNameEquals(const std::string& value,const char* expected) {
    const size_t length=strlen(expected);
    return value.size()==length && !memcmp(value.data(),expected,length);
}
static bool canonicalNativeSavePath(const char* input,char* output,unsigned int capacity) {
    if (!input || !input[0] || !output || capacity<4) return false;
    DWORD length=GetFullPathNameA(input,capacity,output,0);
    if (!length || length>=capacity) return false;
    for (DWORD i=0;i<length;++i) if (output[i]=='/') output[i]='\\';
    while (length>3 && output[length-1]=='\\') output[--length]=0;
    return true;
}
static bool nativeSavePathMatches(const std::string& value,const char* expected) {
    if (value.empty() || value.size()>=2048 || memchr(value.data(),0,value.size())) return false;
    char path[2048];
    return canonicalNativeSavePath(value.c_str(),path,sizeof(path)) && !_stricmp(path,expected);
}
static void __fastcall saveFileSystemSync_hook(SaveFileSystem* self) {
    const unsigned __int64 token=g_nativeSaveCompletion.token;
    bool observed=false,copyFailed=false;
    __try {
        NativeSaveCompletion& pending=g_nativeSaveCompletion;
        if (pending.armed && pending.accepted && !pending.complete && !pending.failed &&
            self==pending.fileSystem && self->state==SaveFileSystem::COMPLETE &&
            pending.manager->signal==0) {
            if (pending.thread!=GetCurrentThreadId() ||
                pending.identityGeneration!=groundItemIdentityGeneration() ||
                !nativeSaveNameEquals(pending.manager->name,pending.name) ||
                !nativeSavePathMatches(self->currentSave,pending.folder)) pending.failed=true;
            else { observed=true;copyFailed=!self->failedToCopyError.empty(); }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (g_nativeSaveCompletion.armed) g_nativeSaveCompletion.failed=true;
    }
    // Observe the existing engine call only. Native exceptions and side effects
    // remain native; no extra sync, worker wait or queue drain is introduced.
    g_saveFileSystemSyncOrig(self);
    if (!observed || !g_nativeSaveCompletion.armed || token!=g_nativeSaveCompletion.token) return;
    __try {
        NativeSaveCompletion& pending=g_nativeSaveCompletion;
        if (pending.failed || self!=pending.fileSystem || self->state!=SaveFileSystem::NORMAL ||
            pending.manager->signal!=0 || pending.identityGeneration!=groundItemIdentityGeneration() ||
            !nativeSaveNameEquals(pending.manager->name,pending.name)) pending.failed=true;
        else { pending.failed=copyFailed;pending.complete=!copyFailed; }
        char line[176];
        _snprintf(line,sizeof(line)-1,
            "[environment-save] NATIVE-COMPLETE token=%I64u success=%d copyFailed=%d observedSync=1",
            token,(int)pending.complete,(int)copyFailed);
        line[sizeof(line)-1]=0;coop::logLine(line);
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_nativeSaveCompletion.failed=true; }
}
static bool installNativeSaveCompletionObserver() {
    if (g_saveSyncHookAttempted) return g_saveSyncHookReady;
    g_saveSyncHookAttempted=true;
    const intptr_t address=KenshiLib::GetRealAddress(&SaveFileSystem::sync);
    MEMORY_BASIC_INFORMATION page={};
    if (!address || VirtualQuery((const void*)address,&page,sizeof(page))!=sizeof(page) ||
        page.State!=MEM_COMMIT || page.AllocationBase!=GetModuleHandleW(0) ||
        (page.Protect&(PAGE_GUARD|PAGE_NOACCESS)) ||
        !(page.Protect&(PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY))) return false;
    g_saveSyncHookReady=KenshiLib::AddHook(address,(void*)&saveFileSystemSync_hook,
        (void**)&g_saveFileSystemSyncOrig)==KenshiLib::SUCCESS && g_saveFileSystemSyncOrig;
    return g_saveSyncHookReady;
}
#endif

// Protocol 31: SaveManager::save detour. save(name, autosave) is the ONE entry
// every save takes - the in-game save menu, quicksave, the autosave timer AND
// the mod's own saveGameAs (KenshiLib's inline patch means even the direct
// g_saveFn call re-enters the detour; the trampoline below is the real body).
// Every call queues a SaveEdgeRec the Plugin drains once per tick (engine tick
// and plugin tick share the main thread - no lock, the recruit-edge pattern).
// g_saveSuppressAll (JOIN under save-sync): the local write is SKIPPED - the
// host's save is authoritative and arrives via the in-band transfer; a manual
// edge is forwarded to the host as PKT_SAVE_REQ by the Plugin instead.
std::vector<SaveEdgeRec> g_saveEdges;
bool g_saveSuppressAll = false;
SaveMgrSaveNameFn g_saveHookOrig = 0;

void __fastcall saveMgrSave_hook(SaveManager* self, const std::string* name,
                                 bool autosave) {
    char nm[48];
    nm[0] = '\0';
    __try {
        if (name) {
            strncpy(nm, name->c_str(), sizeof(nm) - 1);
            nm[sizeof(nm) - 1] = '\0';
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { nm[0] = '\0'; }
    const bool suppress = g_saveSuppressAll;
#ifdef KENSHICOOP_HARNESS
    const unsigned __int64 completionToken=g_nativeSaveCompletion.token;
    bool completionCandidate=false;
    __try {
        if (g_nativeSaveCompletion.armed) {
            completionCandidate=!suppress && !g_nativeSaveCompletion.accepted &&
                self==g_nativeSaveCompletion.manager && self->signal==0 && name &&
                nativeSaveNameEquals(*name,g_nativeSaveCompletion.name);
            if (!completionCandidate) g_nativeSaveCompletion.failed=true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_nativeSaveCompletion.failed=true; }
#endif
    if (!suppress) g_saveHookOrig(self, name, autosave);
#ifdef KENSHICOOP_HARNESS
    __try {
        if (completionCandidate && g_nativeSaveCompletion.armed &&
            completionToken==g_nativeSaveCompletion.token) {
            g_nativeSaveCompletion.accepted=self->signal==SaveManager::SAVEGAME &&
                nativeSaveNameEquals(self->name,g_nativeSaveCompletion.name);
            if (!g_nativeSaveCompletion.accepted) g_nativeSaveCompletion.failed=true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_nativeSaveCompletion.failed=true; }
#endif
    __try {
        SaveEdgeRec r;
        memset(&r, 0, sizeof(r));
        strncpy(r.name, nm, sizeof(r.name) - 1);
        r.autosave   = autosave ? 1 : 0;
        r.suppressed = suppress ? 1 : 0;
        if (g_saveEdges.size() < 8) g_saveEdges.push_back(r);
        char b[144];
        _snprintf(b, sizeof(b) - 1,
                  "[save] LOCAL-SAVE name='%s' autosave=%d suppressed=%d",
                  r.name, r.autosave, r.suppressed);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Protocol 32: SaveManager::load detours. There are TWO public load entries
// and every trigger takes one of them: load(name) - the title screen's
// auto-load and the mod's own loadSave (KenshiLib's inline patch means even
// the direct g_loadFn call re-enters the detour; the trampoline below is the
// real body) - and load(SaveInfo&, resetPos) - the IN-GAME LOAD MENU (field
// evidence 2026-07-09: a menu load produced a world swap with NO edge from
// the name detour, so the menu never funnels through load(name)). BOTH are
// detoured into the same edge/suppression logic; a reentry latch keeps one
// overload calling the other (either direction) from double-counting the
// edge. The engine's load is DEFERRED (sets LOADGAME; the world swaps a few
// frames later), so passing it through is safe from the hook context - the
// probe validates the mid-session case. g_loadSuppressAll (JOIN under
// load-sync): the local load is SWALLOWED - the host arbitrates and the
// edge forwards as PKT_LOAD_REQ. g_loadBypassOnce lets the join's own
// coordinated load (issued on PKT_LOAD_GO) pass through while suppression
// is armed.
std::vector<LoadEdgeRec> g_loadEdges;
bool g_loadSuppressAll = false;
bool g_loadBypassOnce  = false;
bool g_inLoadDetour    = false; // reentry latch (outer hook owns the edge)
SaveMgrLoadNameFn g_loadHookOrig = 0;
typedef void (__fastcall* SaveMgrLoadInfoFn)(SaveManager* self, const SaveInfo* info,
                                             bool resetPos);
SaveMgrLoadInfoFn g_loadInfoHookOrig = 0;

// Adopt the name a load just took as SaveManager::currentGame. The engine does
// NOT do this itself on either load entry, so currentGame keeps naming whatever
// was last SAVED, and the host connect-push (armConnectPush -> saveGameAs of
// saveInfo's answer) then writes the freshly loaded world into that unrelated
// folder. loadSave() has done this since the pole1 clobber, but only for the
// mod's own programmatic load - a human loading from the title screen or the
// in-game menu never went through it. Field evidence 2026-08-03: a manual
// session loaded 'buff1' from the menu, and on the join's connect the host baked
// its live world over the squad1 FIXTURE, which a previous regression had left
// as the last-saved name. Doing it here covers both overloads at the one point
// they share, and only when the load is really proceeding - a SUPPRESSED load
// (the join under load-sync) changes no world, so it must not rename one.
static void adoptLoadedName(const char* nm) {
    if (!nm || !nm[0]) return;
    setCurrentGameName(std::string(nm));
}

// Shared edge/suppression body. Returns true when the original must run
// (i.e. the load was NOT suppressed). 'via' tags the log with the entry.
static bool loadDetourEdge(const char* nm, const char* via) {
    const bool bypass   = g_loadBypassOnce;
    const bool suppress = g_loadSuppressAll && !bypass;
    g_loadBypassOnce = false;
    __try {
        LoadEdgeRec r;
        memset(&r, 0, sizeof(r));
        strncpy(r.name, nm, sizeof(r.name) - 1);
        r.suppressed = suppress ? 1 : 0;
        if (g_loadEdges.size() < 8) g_loadEdges.push_back(r);
        char b[160];
        _snprintf(b, sizeof(b) - 1,
                  "[load] LOCAL-LOAD name='%s' suppressed=%d bypass=%d via=%s",
                  r.name, r.suppressed, bypass ? 1 : 0, via);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return !suppress;
}

static void clearCapturedGroundEdges();
void __fastcall saveMgrLoad_hook(SaveManager* self, const std::string* name) {
    if (g_inLoadDetour) { g_loadHookOrig(self, name); return; }
    char nm[48];
    nm[0] = '\0';
    __try {
        if (name) {
            strncpy(nm, name->c_str(), sizeof(nm) - 1);
            nm[sizeof(nm) - 1] = '\0';
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { nm[0] = '\0'; }
    if (loadDetourEdge(nm, "name")) {
        resetProceduralWorldRecords();
        resetEnvironmentItemRecords();
        clearGroundItemIdentityRecords();
        clearMaterializedPoseFixtures();
        clearCapturedGroundEdges();
        clearInventoryTransactionState();
        g_inLoadDetour = true;
        g_loadHookOrig(self, name);
        g_inLoadDetour = false;
        adoptLoadedName(nm);
    }
}

// The in-game load menu's entry: load(SaveInfo&, resetPos).
void __fastcall saveMgrLoadInfo_hook(SaveManager* self, const SaveInfo* info,
                                     bool resetPos) {
    if (g_inLoadDetour) { g_loadInfoHookOrig(self, info, resetPos); return; }
    char nm[48];
    nm[0] = '\0';
    __try {
        if (info) {
            strncpy(nm, info->name.c_str(), sizeof(nm) - 1);
            nm[sizeof(nm) - 1] = '\0';
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { nm[0] = '\0'; }
    if (loadDetourEdge(nm, "menu")) {
        resetProceduralWorldRecords();
        resetEnvironmentItemRecords();
        clearGroundItemIdentityRecords();
        clearMaterializedPoseFixtures();
        clearCapturedGroundEdges();
        clearInventoryTransactionState();
        g_inLoadDetour = true;
        g_loadInfoHookOrig(self, info, resetPos);
        g_inLoadDetour = false;
        adoptLoadedName(nm);
    }
}

// hand::getCharacter resolves a save-stable handle back to the local Character*.
// The 5-arg hand constructor builds a proper hand (sets the vptr) from received
// fields so getCharacter() can be called on it.
typedef Character* (__fastcall* HandGetCharFn)(const hand* self);
typedef hand*      (__fastcall* HandCtorFn)(hand* self, unsigned int index,
                                            unsigned int serial, itemType type,
                                            unsigned int container,
                                            unsigned int containerSerial);

HandGetCharFn g_handGetCharFn = 0;
HandCtorFn    g_handCtorFn    = 0;

// Character::setDestination(pos, shift) is the PLAYER move-order path (what
// click-to-move issues); unlike CharMovement::setDestination it actually moves a
// player-controlled character. Non-virtual, so resolved at runtime.
typedef void (__fastcall* CharSetDestFn)(Character* self, const Ogre::Vector3* pos, bool shift);
CharSetDestFn g_charSetDestFn = 0;

// Stage 4 NPC replication: nearby-character interest query + AI quieting.
// getCharactersWithinSphere fills a lektor with nearby characters (as RootObject*
// base pointers); clearAllAIGoals stops a character pathing autonomously.
typedef void (__fastcall* GetCharsInSphereFn)(
    GameWorld* self, lektor<RootObject*>* results, const Ogre::Vector3* pos,
    float farRadius, float nearRadius, float always, int maxFar, int maxNear,
    RootObject* skip);
// getObjectsWithinSphere fills a lektor with nearby objects of a given itemType
// (BUILDING etc.). Used by craft re-arm to find a baked work fixture by SEARCH,
// so a reloaded scene needs no sidecar to relocate the dummy/machine.
typedef void (__fastcall* GetObjsInSphereFn)(
    GameWorld* self, lektor<RootObject*>* results, const Ogre::Vector3* pos,
    float radius, itemType type, int maxNumber, RootObject* skip);
typedef void (__fastcall* ClearGoalsFn)(Character* self);
typedef void (__fastcall* UpdateListFn)(GameWorld* self, Character* c);

GetCharsInSphereFn g_getCharsFn    = 0;
GetObjsInSphereFn  g_getObjsFn     = 0;
ClearGoalsFn       g_clearGoalsFn  = 0;
UpdateListFn       g_removeUpdateFn = 0;
UpdateListFn       g_addUpdateFn    = 0;

// Stage 5 rest-pose reproduction. Tasker::key() reads the current TaskType;
// hand::getRootObject resolves a task's subject hand to its world fixture;
// CharBody::_NV_setCurrentAction(TaskType,target) commits the body to that task.
typedef int         (__fastcall* TaskerKeyFn)(const void* self);
// Tasker::getDescription() -> const std::string&. A member returning a reference
// puts `this` in RCX and returns the referent's address in RAX, so model it as a
// pointer-returning fn. Used purely as a diagnostic to self-document task keys.
typedef const std::string* (__fastcall* TaskerDescFn)(const void* self);
typedef RootObject* (__fastcall* HandGetRootFn)(const hand* self);
typedef bool        (__fastcall* SetActionFn)(void* charBody, int taskType, RootObject* target);
// Character::addGoal(TaskType, RootObjectBase*): adds a PERSISTENT AI goal to
// perform the task at the subject. Unlike setCurrentAction (a transient body
// action the player-char AI overwrites within a frame), a goal is what actually
// holds a body seated/operating - it survives because the AI now owns the intent.
typedef void        (__fastcall* AddGoalFn)(Character* self, int taskType, RootObject* subject);
// I9: the PLAYER-ORDER path. addOrder/addJob take an explicit world LOCATION, so
// (unlike the autonomous SIT_AROUND goal, which re-runs a local seat search and
// wanders ~50 m) they pin the body to THIS fixture at THIS spot - the same path a
// player click-to-sit issues. separateIntoMyOwnSquad detaches the NPC from its
// town/faction so nothing auto-assigns it tasks (a "squad-like" inert puppet that
// only the host's order drives). location is a const-ref -> passed as a pointer.
typedef void      (__fastcall* AddOrderFn)(Character* self, Building* dest, int t,
                                           RootObject* subject, bool shift, bool clear,
                                           const Ogre::Vector3* location);
typedef void      (__fastcall* AddJobFn)(Character* self, int t, RootObject* subject,
                                         bool shift, bool addDontClear,
                                         const Ogre::Vector3* location);
typedef Platoon*  (__fastcall* SeparateSquadFn)(Character* self, bool permanent);
// CharBody::endAction() ends the body's CURRENT action. A node-anchored stander
// (STAND_AT_NODE) suspended mid-walk keeps EXECUTING its walk-to-node action, so
// held in place it marches; ending the action drops it to idle (the standing
// analog of pinning a seat).
typedef void      (__fastcall* EndActionFn)(void* charBody);
// Character::ragdollMode(bool on, RagdollPart::Enum part): drop the body into (or
// out of) ragdoll. Used to manufacture/reproduce a "down" body for Stage 2.
typedef void      (__fastcall* RagdollModeFn)(Character* self, bool on, int part);
// MedicalSystem::knockout(skill01) / knockoutForceTimer(seconds): a REAL knockout.
// Unlike a bare ragdoll (which a healthy loaded NPC instantly fights out of), the KO
// timer collapses the body AND holds it down, so it stays cleanly on the ground.
typedef void      (__fastcall* MedFloatFn)(MedicalSystem* self, float v);
// Limb-loss replication (protocol 16): the engine's own limb-loss paths, so a
// replicated amputation runs the full effect chain (mesh detach, bleed, stats).
// amputate takes the force by const& (== a pointer at the ABI level).
typedef void      (__fastcall* MedAmputateFn)(MedicalSystem* self, int limb,
                                              bool createSeveredItem,
                                              const Ogre::Vector3* force);
typedef void      (__fastcall* MedCrushLimbFn)(MedicalSystem* self, int limb);
typedef void      (__fastcall* MedSetRobotLimbFn)(MedicalSystem* self, int limb,
                                                  Item* item, bool isLoadingASave);
// MedicalSystem::getLimbState: the engine's own accessor. MUST be used instead of
// robotLimbs->states[] - robotLimbs is allocated LAZILY (null on any character
// that never lost a limb), and reading through it made every healthy character
// report 0xFF "unknown" limb states (the limb_loss ok=0 bug).
typedef int       (__fastcall* MedGetLimbStateFn)(const MedicalSystem* self, int limb);
// Character stats sync (protocol 17): CharStats::getStatRef(StatsEnumerated)
// returns the RAW stat slot by enum (float& == float* at the ABI level), so we
// need no per-field offsets; CharStats::periodicUpdate (via the public _NV_
// wrapper) recalculates the derived caches (attack/block speed, run speed,
// encumbrance) after a write.
typedef float*    (__fastcall* StatsGetRefFn)(CharStats* self, int what);
typedef void      (__fastcall* StatsRecalcFn)(CharStats* self);
// Carried-body sync (protocol 18): pickupObject runs the engine's full pickup
// chain on the CARRIER (carry-mode ragdoll on `who`, shoulder bone attach,
// carry animation, transform-follow); dropCarriedObject is its inverse
// (ragdollHim = drop the body limp on the ground, removeOnly = detach without
// the physical drop - we always pass false).
typedef void      (__fastcall* PickupObjectFn)(Character* self, Character* who);
typedef void      (__fastcall* DropCarriedFn)(Character* self, bool ragdollHim,
                                              bool removeOnly);
// Furniture occupancy (protocol 19): setBedMode/setPrisonMode run the engine's
// full placement chain on the OCCUPANT (in-bed/in-cage pose, furniture attach,
// inSomething/inWhat bookkeeping). Same signature for both.
typedef void      (__fastcall* SetFurnModeFn)(Character* self, bool on,
                                              UseableStuff* h);
// Chained/pole prisoner (protocol 41): setChainedMode runs the engine's full
// shackle chain on the OCCUPANT (isChained/slaveOwner bookkeeping + shackle
// item + slave AI job). It is a Kenshi member `void setChainedMode(bool on,
// const hand& owner)`, so the x64 ABI passes the owner hand by hidden
// reference - the raw binding takes a `const hand*`. Reproduces a captive on
// a prisoner POLE (a different engine system from the cage's setPrisonMode).
typedef void      (__fastcall* SetChainedModeFn)(Character* self, bool on,
                                                 const hand* owner);
// Phase 6 shackle read lever: Character::getChainedModeShackles() (RVA
// 0x5C8290) returns the equipped LockedArmour* (the shackle item) or null. A
// non-null return with a non-null LockedArmour::lock (0x2F0) is a locked
// shackle. Read-only; used by readShackle() for the 6a evidence spike.
typedef LockedArmour* (__fastcall* GetShacklesFn)(Character* self);
// Stealth (protocol 20): setStealthMode runs the engine's full sneak chain on
// the LOCAL body (sneak-walk pose, stealthUpdate scanning, stealth skill use).
// notifyICanSeeYouSneaking updates the sneaker's whoSeesMeSneaking map + the
// marker arrows exactly as a seer's own vision check would. YesNoMaybe has
// user-declared constructors, so the x64 ABI passes it by hidden reference -
// the raw binding takes an int* to its ynm key.
typedef void      (__fastcall* SetStealthModeFn)(Character* self, bool on);
typedef void      (__fastcall* NotifySeeSneakFn)(Character* self, Character* who,
                                                 const int* seeingYnm, float prog01);

TaskerKeyFn   g_taskerKeyFn   = 0;
TaskerDescFn  g_taskerDescFn  = 0;
HandGetRootFn g_handGetRootFn = 0;
SetActionFn   g_setActionFn   = 0;
AddGoalFn     g_addGoalFn     = 0;
AddOrderFn      g_addOrderFn      = 0;
AddJobFn        g_addJobFn        = 0;
SeparateSquadFn g_separateSquadFn = 0;
EndActionFn     g_endActionFn     = 0;
RagdollModeFn   g_ragdollModeFn   = 0;
MoveRestoreFn   g_moveRestoreFn   = 0;
MedFloatFn      g_knockoutFn      = 0;
MedFloatFn      g_knockoutForceFn = 0;
MedAmputateFn     g_medAmputateFn     = 0;
MedCrushLimbFn    g_medCrushLimbFn    = 0;
MedSetRobotLimbFn g_medSetRobotLimbFn = 0;
MedGetLimbStateFn g_medGetLimbStateFn = 0;
StatsGetRefFn     g_statsGetRefFn     = 0;
StatsRecalcFn     g_statsRecalcFn     = 0;
PickupObjectFn    g_pickupObjectFn    = 0;
DropCarriedFn     g_dropCarriedFn     = 0;
SetFurnModeFn     g_setBedModeFn      = 0;
SetFurnModeFn     g_setPrisonModeFn   = 0;
SetChainedModeFn  g_setChainedModeFn  = 0;
GetShacklesFn     g_getShacklesFn     = 0;
GetLockpickChanceFn g_getLockpickChanceFn = 0;
IsSlaveFn         g_isSlaveFn         = 0;
SetStealthModeFn  g_setStealthModeFn  = 0;
NotifySeeSneakFn  g_notifySeeSneakFn  = 0;
CamGetCenterFn    g_camGetCenterFn    = 0;
CamIsInitFn       g_camIsInitFn       = 0;
CamFocusFn        g_camFocusFn        = 0;

// Limb state with the engine's null policy: robotLimbs is lazily allocated, and
// a null robotLimbs means "no limb ever lost/replaced" == ORIGINAL on all four.
// Caller holds SEH.
unsigned char limbStateOf(MedicalSystem* med, int limb) {
    if (g_medGetLimbStateFn) return (unsigned char)g_medGetLimbStateFn(med, limb);
    RobotLimbs* rl = med ? med->robotLimbs : 0;
    return rl ? (unsigned char)rl->states[limb] : (unsigned char)LIMB_ORIGINAL;
}

// Consensus game-speed sync: the engine's own speed setters.
// GameWorld::setGameSpeed(speed, click) drives frameSpeedMult AND updates the
// UI speed buttons (the loud path a real click takes); userPause(p) drives the
// user-pause flag (0x8B9) independent of the multiplier; togglePause(on) is
// the keyboard-pause entry; setFrameSpeedMultiplier(m) is the bare multiplier
// setter (no UI notify) - the QUIET path the arbitrated effective rides so
// the buttons keep showing the player's VOTE.
typedef void (__fastcall* SetGameSpeedFn)(GameWorld* self, float speed, bool click);
typedef void (__fastcall* UserPauseFn)(GameWorld* self, bool p);
typedef void (__fastcall* SetFrameSpeedMultFn)(GameWorld* self, float m);
SetGameSpeedFn      g_setGameSpeedFn      = 0;
UserPauseFn         g_userPauseFn         = 0;
UserPauseFn         g_togglePauseFn       = 0;
SetFrameSpeedMultFn g_setFrameSpeedMultFn = 0;

// Door/gate state (protocol 26). DoorStuff : Building carries the whole door
// model: `state` (DoorState, animates through OPENING/CLOSING), a DoorLock,
// and the engine's own action entries - openDoor/closeDoor (the polite path:
// animation, navmesh, sound; returns false when refused) with
// _forceDoorOpenUT/_forceDoorClosedUT as the blunt fallback, and
// lockDoor/unlockDoor for the lock bit. Doors are found among BUILDING
// spatial-query results by the Building::imADoor member (0x1A0).
typedef bool (__fastcall* DoorBoolFn)(const DoorStuff* self);
typedef bool (__fastcall* DoorActFn)(DoorStuff* self);
typedef void (__fastcall* DoorVoidFn)(DoorStuff* self);
DoorBoolFn g_doorIsOpenFn      = 0;
DoorBoolFn g_doorIsLockedFn    = 0;
DoorActFn  g_doorOpenFn        = 0;
DoorActFn  g_doorCloseFn       = 0;
DoorActFn  g_doorForceOpenFn   = 0;
DoorActFn  g_doorForceCloseFn  = 0;
DoorVoidFn g_doorLockFn        = 0;
DoorVoidFn g_doorUnlockFn      = 0;

// Placed-building construction levers (protocol 27). Building carries a public
// ConstructionState `_buildState` at 0x160 (isComplete + constructionProgress
// float); the engine's own progress entries (used by builder labor) are the
// write levers - notifyConstructionComplete finishes a site natively
// (scaffold off, materials restored, pathfinding updated).
typedef void (__fastcall* BuildProgFn)(Building* self, float amount);
typedef void (__fastcall* BuildDoneFn)(Building* self);
BuildProgFn g_buildSetProgFn  = 0;
BuildProgFn g_buildAddProgFn  = 0;
BuildDoneFn g_buildNotifyDoneFn = 0;

// Production machine levers (protocol 33). All machine classes derive from
// UseableStuff (power bit @0x3B5, switchPowerOn = the engine's own toggle);
// production classes add productionState @0x468, the output ConsumptionItem*
// @0x448 and the consumptionItems lektor @0x478 (plain members - direct
// reads). setProductionItem is the native output-buffer write lever; operate()
// is the worker-production entry, resolved PER OVERRIDE because we call the
// non-virtual addresses (classType selects which one - the same dispatch the
// vtable would do). getPowerOutput has a generator override (base returns the
// consumer-side draw), picked via the engine's own isGenerator().
typedef void  (__fastcall* MachPowerSetFn)(UseableStuff* self, bool on);
typedef float (__fastcall* MachPowerOutFn)(const UseableStuff* self);
typedef bool  (__fastcall* MachIsGenFn)(const UseableStuff* self);
typedef void  (__fastcall* MachSetProdItemFn)(ProductionBuilding* self,
                                              GameData* item, int stack,
                                              float progress01);
typedef int   (__fastcall* MachTechLvlFn)(ResearchBuilding* self);
typedef void  (__fastcall* MachOperateFn)(Building* self, Character* who,
                                          float amount);
MachPowerSetFn    g_machPowerFn          = 0;
MachPowerOutFn    g_machPowerOutBaseFn   = 0;
MachPowerOutFn    g_machPowerOutGenFn    = 0;
MachIsGenFn       g_machIsGenFn          = 0;
MachSetProdItemFn g_machSetProdItemFn    = 0;
MachTechLvlFn     g_machTechLvlFn        = 0;
MachOperateFn     g_machOperateProdFn    = 0; // ProductionBuilding (generator/drill/base)
MachOperateFn     g_machOperateCraftFn   = 0; // CraftingBuilding override
MachOperateFn     g_machOperateFarmFn    = 0; // FarmBuilding override
MachOperateFn     g_machOperateResearchFn = 0; // ResearchBuilding override
// getProductionItemData: the TEMPLATE the machine produces (available even
// while productionItem is still null - the buffer only materializes on the
// first actual production tick, a prod_probe run-151948 finding). Per-class
// overrides resolved like operate().
typedef GameData* (__fastcall* MachProdItemDataFn)(Building* self);
MachProdItemDataFn g_machProdDataBaseFn  = 0; // StorageBuilding base
MachProdItemDataFn g_machProdDataCraftFn = 0; // CraftingBuilding override

// Game-clock read (protocol 25). GameWorld::getTimeStamp_inGameHours returns
// TimeOfDay BY VALUE, and TimeOfDay has user-declared constructors + copy
// assignment - NON-trivial for the MSVC x64 return ABI, so it comes back via
// a hidden retbuf pointer with `this` staying in RCX (the documented
// getPositionBip01 hazard: model as fn(self, retbuf), NEVER as a by-value
// return). TimeOfDay is one double (total in-game hours) at offset 0, so the
// retbuf is modeled as a raw double. getLengthOfHourInRealSeconds gives the
// real-seconds-per-game-hour conversion (a plain float return).
typedef double* (__fastcall* GetTimeHoursFn)(GameWorld* self, double* ret);
typedef float   (__fastcall* GetHourLenFn)(GameWorld* self);
GetTimeHoursFn g_getTimeHoursFn = 0;
GetHourLenFn   g_getHourLenFn   = 0;

// Speed-intent capture: setGameSpeed and userPause record user requests,
// including same-value clicks. togglePause is also called by the engine
// when a deferred save completes; it explains an engine-state change,
// not a new player vote. Main-thread only.
SetGameSpeedFn g_setGameSpeedOrig = 0;
UserPauseFn    g_userPauseOrig    = 0;
UserPauseFn    g_togglePauseOrig  = 0;
bool  g_speedGuardWrite   = false; // reentrancy guard: quiet writes are not intent
bool  g_speedIntentFresh  = false; // set by the hooks, cleared by consumeSpeedIntent
float g_speedIntentMult   = 1.0f;  // requested multiplier (pause preserves it)
bool  g_speedIntentPaused = false; // requested pause state
int   g_speedIntentKind   = SPEED_INTENT_LEVEL;
bool  g_speedIntentSeeded = false; // first consume seeds from live engine state

// Last QUIET write (the arbitrated effective we applied). The poll-based
// intent fallback compares the live engine against THIS to detect real UI
// clicks: the MainBar click handler writes the speed inline (manual-session
// finding 2026-07-08 - it does NOT call the hooked setGameSpeed), so an
// unexplained engine change can only be the user.
bool  g_quietHave   = false;
float g_quietMult   = 1.0f;
bool  g_quietPaused = false;

// Vote-highlight snapshot. The speed_probe spike proved setFrameSpeedMultiplier
// is silent BUT userPause re-highlights the MainBar buttons from the EFFECTIVE
// state (pause lights the pause button; unpause re-selects the current
// multiplier's button) - which would wipe the player's vote position on every
// enforced pause/resume. So: right after each REAL user action (the engine has
// just highlighted the clicked button), snapshot the button states; the quiet
// writer restores that snapshot after its guarded userPause. The buttons then
// always show the last thing the USER did, never the arbitrated effective.
char g_voteBtn[15]; int g_voteBtnN = 0;

// Phase 5 spike state: combat-cap hint (set by syncSpeed) + env gate.
bool g_speedCombatHint = false;

bool speedDbgOn() {
    static int on = -1;
    if (on < 0) { const char* e = getenv("KENSHICOOP_DEBUG_SPEED"); on = (e && e[0] == '1') ? 1 : 0; }
    return on == 1;
}

void setSpeedCombatHint(bool inCombat) { g_speedCombatHint = inCombat; }

// One-liner used by the speed-setter diagnostics: dumps the current button
// highlight so the log shows whether the engine moved the indicator.
static void speedDbgLog(const char* what, float f, int i,
                        GameWorld* self = 0, const void* caller = 0) {
    char btn[16]; if (readSpeedButtons(btn, sizeof(btn)) <= 0) btn[0] = '\0';
    float mult = 0.0f; bool paused = false;
    bool have = self && readGameSpeed(self, &mult, &paused);
    char b[320];
    _snprintf(b, sizeof(b) - 1,
        "[speeddbg] %s v=%.2f i=%d guard=%d combat=%d btn=%s vote=%.*s "
        "live=%d mult=%.4f paused=%d quiet=%d qMult=%.4f qPaused=%d fresh=%d kind=%d caller=%p",
        what, f, i, g_speedGuardWrite ? 1 : 0, g_speedCombatHint ? 1 : 0,
        btn, g_voteBtnN, g_voteBtn, have ? 1 : 0, mult, paused ? 1 : 0,
        g_quietHave ? 1 : 0, g_quietMult, g_quietPaused ? 1 : 0,
        g_speedIntentFresh ? 1 : 0, g_speedIntentKind, caller);
    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
}

// Capture the current speed-button highlight as the vote display. Guard: a
// BLANK read (no button selected) is never a valid vote - it is the transient
// dehighlight setGameSpeed leaves behind on a programmatic / denied write
// (spike 2026-07-17: the tier button is only reselected by the inline UI click
// handler, never by setGameSpeed). Storing that blank would wipe the indicator,
// so keep the last real selection instead.
void snapshotVoteButtons() {
    char buf[16];
    int n = readSpeedButtons(buf, sizeof(buf));
    if (n <= 0) return;
    bool anySel = false;
    for (int i = 0; i < n; ++i) if (buf[i] == '1') { anySel = true; break; }
    if (!anySel) return;
    memcpy(g_voteBtn, buf, n); g_voteBtnN = n;
}

void __fastcall setGameSpeed_hook(GameWorld* self, float speed, bool click) {
    if (speedDbgOn()) speedDbgLog("setGameSpeed.before", speed, click ? 1 : 0, self, _ReturnAddress());
    if (!g_speedGuardWrite && (speed > 0.0f || (click && speed == 0.0f))) {
        // MainBar pause calls setGameSpeed(0, true), not userPause.
        // Preserve the requested speed tier while capturing its pause command.
        if (speed > 0.0f) g_speedIntentMult = speed;
        g_speedIntentPaused = speed == 0.0f;
        g_speedIntentKind = g_speedIntentPaused ? SPEED_INTENT_PAUSE : SPEED_INTENT_LEVEL;
        g_speedIntentFresh  = true;
    }
    g_setGameSpeedOrig(self, speed, click);
    // snapshotVoteButtons ignores the blank dehighlight setGameSpeed leaves
    // behind (spike 2026-07-17), so this keeps the last real tier selection.
    if (!g_speedGuardWrite) snapshotVoteButtons();
    if (speedDbgOn()) speedDbgLog("setGameSpeed.after", speed, click ? 1 : 0, self, _ReturnAddress());
}

void __fastcall userPause_hook(GameWorld* self, bool p) {
    if (speedDbgOn()) speedDbgLog("userPause.before", 0.0f, p ? 1 : 0, self, _ReturnAddress());
    if (!g_speedGuardWrite) {
        g_speedIntentPaused = p;
        // A speed-tier click often calls userPause(false) after setGameSpeed.
        // Do not demote LEVEL to UNPAUSE or LWW keeps the old 5x forever.
        if (p)
            g_speedIntentKind = SPEED_INTENT_PAUSE;
        else if (!g_speedIntentFresh || g_speedIntentKind != SPEED_INTENT_LEVEL)
            g_speedIntentKind = SPEED_INTENT_UNPAUSE;
        g_speedIntentFresh = true;
    }
    g_userPauseOrig(self, p);
    if (!g_speedGuardWrite) snapshotVoteButtons();
    if (speedDbgOn()) speedDbgLog("userPause.after", 0.0f, p ? 1 : 0, self, _ReturnAddress());
}

void __fastcall togglePause_hook(GameWorld* self, bool p) {
    if (speedDbgOn()) speedDbgLog("togglePause.before", 0.0f, p ? 1 : 0, self, _ReturnAddress());
    g_togglePauseOrig(self, p);
    // Save completion can release the engine pause without a user action.
    // Explain that change to the poll fallback, retaining any real intent
    // already captured by the enclosing userPause/setGameSpeed hook.
    float mult = 0.0f; bool paused = false;
    if (readGameSpeed(self, &mult, &paused)) {
        g_quietHave = true;
        g_quietPaused = paused;
        if (!paused && mult > 0.0f) g_quietMult = mult;
    }
    // Native streaming/save pauses also move the button highlight. Restore
    // the last player vote so the button-only fallback cannot turn that
    // explained engine change into a new pause request. Enclosing real-action
    // hooks retain their own highlight and snapshot it after the native call.
    if (!g_speedGuardWrite && !g_speedIntentFresh) restoreVoteButtons();
    if (speedDbgOn()) speedDbgLog("togglePause.after", 0.0f, p ? 1 : 0, self, _ReturnAddress());
}

// Re-apply the vote snapshot after a quiet write's userPause disturbed the
// highlight. SEH-guarded, pure UI (setStateSelected touches no engine state).
void restoreVoteButtons() {
    if (g_voteBtnN <= 0) return;
    __try {
        if (!gui || !gui->mainbar) return;
        Ogre::FastArray<MyGUI::Button*>& btns = gui->mainbar->speedButtons;
        int n = (int)btns.size();
        if (n > g_voteBtnN) n = g_voteBtnN;
        for (int i = 0; i < n; ++i)
            if (btns[i]) btns[i]->setStateSelected(g_voteBtn[i] == '1');
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Phase 5 continuous reconcile: force the MyGUI speed buttons back onto the
// captured vote whenever the live highlight has drifted off it (an engine
// dialog auto-pause re-highlight, a combat cap, or a click=false dehighlight).
// Only restores on a real mismatch so we don't hammer MyGUI every tick. The
// caller gates this on "no user acted this tick" so a genuine same-frame click
// is never fought.
void reconcileVoteButtons() {
    if (g_voteBtnN <= 0) return;
    char cur[16];
    int n = readSpeedButtons(cur, sizeof(cur));
    if (n <= 0 || n != g_voteBtnN) return;
    if (memcmp(cur, g_voteBtn, n) != 0) restoreVoteButtons();
}

// Money + vendor trading (protocol 52 pool). The player's cats are a SINGLE
// wallet hanging off the player Faction (factionOwnerships) - the save stores
// one `player money` value. Character::getPlatoon gives the body's ActivePlatoon
// (its squad-tab container) and ActivePlatoon::me the persistent Platoon, whose
// Ownerships block holds that SQUAD's wallet - real, but an NPC/town-squad
// concept that reads 0 for the player's own tabs (wallet_probe), which is why
// the old per-tab money channel replicated a field the economy never reads.
// getMoney/setMoney are the engine's own accessors, shared by both wallets
// (never raw offsets); Inventory::buyItem is the real purchase path
// (wallet debit + vendor stock mutation + item transfer), called on the VENDOR
// inventory with sendingTo = the buyer.
typedef ActivePlatoon* (__fastcall* GetPlatoonFn)(const Character* self);
typedef int   (__fastcall* OwnGetMoneyFn)(const Ownerships* self);
typedef void  (__fastcall* OwnSetMoneyFn)(Ownerships* self, int amount);
typedef Item* (__fastcall* BuyItemFn)(Inventory* self, Item* itemToBuy,
                                      RootObject* sendingTo);
// ActivePlatoon::refreshInventory(firstTime): the engine's own trader-stock
// builder (scheduled off Platoon::traderInventoryRefreshTime). A ShopTrader's
// Inventory member is LAZY (null until the shop UI first opens - shop_probe run
// 101952 finding: every vendor read stock=-1), so the probe forces it via the
// TRADER's platoon before a programmatic purchase - what opening the trade
// window would have done. (ShopTrader::updateInventory itself is private.)
typedef void  (__fastcall* PlatoonRefreshInvFn)(ActivePlatoon* self, bool firstTime);
// ShopTrader::getTrader accessor - the raw `trader` member read null on every
// enumerated vendor (run 103547), so the engine's own accessor is the fallback
// (it may resolve the trader lazily / from a different field).
typedef Character* (__fastcall* ShopGetTraderFn)(const ShopTrader* self);
GetPlatoonFn  g_getPlatoonFn  = 0;
OwnGetMoneyFn g_ownGetMoneyFn = 0;
OwnSetMoneyFn g_ownSetMoneyFn = 0;
BuyItemFn     g_buyItemFn     = 0;
PlatoonRefreshInvFn g_platoonRefreshInvFn = 0;
ShopGetTraderFn     g_shopGetTraderFn     = 0;

// Property deeds (protocol 54). Buying a house/shop adds the building's hand to
// the PLAYER FACTION's owned-object set (Faction::factionOwnerships) and moves
// the building's owner faction; these are the set half. The faction half is
// RootObjectBase::setFaction, which is virtual and needs no resolved pointer.
OwnAddObjFn   g_ownAddObjFn   = 0;
OwnRemObjFn   g_ownRemObjFn   = 0;
OwnIsOwnedFn  g_ownIsOwnedFn  = 0;
OwnCanUseBldFn      g_ownCanUseBldFn      = 0;
BldIsThePlayerFn    g_bldIsThePlayerFn    = 0;
BldResidentLeaderFn g_bldResidentLeaderFn = 0;
BldNumInternalFn    g_bldNumInternalFn    = 0;
BldNotifyChangeFn   g_bldNotifyChangeFn   = 0;
BldGetRealTownFn     g_bldGetRealTownFn     = 0;
TownSetPlayerBldgsFn g_townSetPlayerBldgsFn = 0;
TownRecalcLevelFn    g_townRecalcLevelFn    = 0;
TownIsPlayerBldgsFn  g_townIsPlayerBldgsFn  = 0;

// RMB and drag have separate native payment paths. JOIN intercepts both before
// payment; a drag first returns the cursor's detached stack to its source.

namespace {
typedef InventoryGUI::TradeResult* (__fastcall *PlayerTradeFn)(
    InventoryGUI*,InventoryGUI::TradeResult*,const std::string*,int,int,
    InventoryGUI*,bool,bool);
typedef int (__fastcall *TradePriceFn)(const InventoryItemBase*,bool);
typedef int (__fastcall *TradeMoneyFn)(const Inventory*);
PlayerTradeFn playerTradeOriginal=0;
TradePriceFn tradePriceOriginal=0;
TradeMoneyFn tradeMoneyOriginal=0;

// VC10 passes these by-value strings as caller-allocated temporaries owned by
// the callee. Forward the SAME temporary to a trampoline, or destroy it here
// on a consumed path; declaring it const std::string& leaks its allocation.
typedef bool (__fastcall *NativePickupFn)(InventoryGUI*,std::string*);
typedef bool (__fastcall *NativePlaceFn)(InventoryGUI*,std::string*,
    const MyGUI::types::TPoint<int>*);
typedef void (__fastcall *NativeCursorFn)(void*);
typedef void (__fastcall *MerchantRemoveFn)(ShopTraderInventory*,Item*);
typedef void (__fastcall *MerchantUpdateFn)(ShopTraderInventory*,Item*,int);
NativePickupFn nativePickupOriginal=0;
NativePlaceFn nativePlaceOriginal=0;
NativeCursorFn nativeReturnOriginal=0,nativeClear=0;
MerchantRemoveFn merchantRemoveOriginal=0;
MerchantUpdateFn merchantUpdateOriginal=0;
void** nativeCursorSlot=0;
bool* nativeMerchantUpdating=0;
bool nativeDragReady=false;

struct NativeDragSource {
    bool valid;
    InventoryGUI* gui;
    Inventory* inventory;
    InventorySection* section;
    unsigned int originalHand[5],owner[5],root[5];
    bool ownerKnown,rootKnown;
    InvItemEntry metadata;
    int x,y;
    unsigned __int64 matchingUnits;
};
NativeDragSource nativeDrag={0};

void* inventoryCursor() { return nativeCursorSlot ? *nativeCursorSlot : 0; }
Item* cursorHeld(void* cursor) {
    return cursor ? *reinterpret_cast<Item**>(static_cast<char*>(cursor)+0x30) : 0;
}
InventoryGUI* cursorSource(void* cursor) {
    return cursor ? *reinterpret_cast<InventoryGUI**>(static_cast<char*>(cursor)+0x68) : 0;
}
bool cursorOwnerPending(const unsigned int owner[5]);
bool __fastcall nativePickupHook(InventoryGUI*,std::string*);
bool __fastcall nativePlaceHook(InventoryGUI*,std::string*,const MyGUI::types::TPoint<int>*);
void __fastcall nativeReturnHook(void*);
void __fastcall merchantRemoveHook(ShopTraderInventory*,Item*);
void __fastcall merchantUpdateHook(ShopTraderInventory*,Item*,int);

const unsigned char* nativeBranch(const unsigned char* code) {
    return code && code[0]==0xe9 ?
        code+5+*reinterpret_cast<const int*>(code+1) : code;
}
const unsigned char* nativeCall(const unsigned char* code) {
    return code && code[0]==0xe8 ?
        nativeBranch(code+5+*reinterpret_cast<const int*>(code+1)) : 0;
}

bool resolveNativeDrag(intptr_t pickupAddress,intptr_t placeAddress,
    intptr_t removeAddress,intptr_t updateAddress) {
    __try {
        if (sizeof(std::string)!=0x28) return false;
        const unsigned char* pickup=reinterpret_cast<const unsigned char*>(pickupAddress);
        const unsigned char* place=reinterpret_cast<const unsigned char*>(placeAddress);
        const unsigned char* remove=reinterpret_cast<const unsigned char*>(removeAddress);
        const unsigned char* update=reinterpret_cast<const unsigned char*>(updateAddress);
        if (!pickup || !place || !remove || !update ||
            memcmp(pickup,"\x40\x55\x56\x57\x41\x54\x41\x55",8) ||
            memcmp(place,"\x40\x55\x56\x57\x41\x54\x41\x55",8)) return false;
        // Derive the cursor global from the real pickup singleton call and
        // cross-check it against BOTH RIP references in that singleton.
        const unsigned char* singleton=nativeCall(pickup+0x2c0);
        if (!singleton || memcmp(singleton+0x3e,"\x48\x89\x05",3) ||
            memcmp(singleton+0x47,"\x48\x8b\x05",3) ||
            memcmp(singleton+0x20,"\xb9\xc0\x00\x00\x00",5)) return false;
        const unsigned char* slot=singleton+0x4e+*reinterpret_cast<const int*>(singleton+0x4a);
        if (slot!=singleton+0x45+*reinterpret_cast<const int*>(singleton+0x41) ||
            memcmp(place+0x8a,"\x4c\x8b\x35",3) ||
            slot!=place+0x91+*reinterpret_cast<const int*>(place+0x8d)) return false;
        const unsigned char* returning=nativeCall(place+0x139);
        if (!returning || memcmp(returning+6,"\x48\x83\x79\x68\x00",5) ||
            memcmp(returning+0x10,"\x48\x83\x79\x30\x00",5) ||
            nativeCall(returning+0x32)!=reinterpret_cast<const unsigned char*>(
                KenshiLib::GetRealAddress(&InventoryGUI::returnItem))) return false;
        const unsigned char* clear=nativeCall(returning+0x3a);
        if (!clear || memcmp(clear+0xd,"\x48\x8b\x49\x38",4) ||
            memcmp(clear+0x28,"\x48\x89\x7b\x30\x48\x89\x7b\x68",8)) return false;
        // ShopTraderInventory::Updating suppresses BACKING stock callbacks,
        // not the native display section bookkeeping. Verify independent refs.
        if (memcmp(remove+0x15,"\x80\x3d",2) || remove[0x1b]!=0 ||
            memcmp(update+0x1d,"\x80\x3d",2) || update[0x23]!=0) return false;
        const unsigned char* updating=remove+0x1c+*reinterpret_cast<const int*>(remove+0x17);
        if (updating!=update+0x24+*reinterpret_cast<const int*>(update+0x1f)) return false;
        nativeCursorSlot=reinterpret_cast<void**>(const_cast<unsigned char*>(slot));
        nativeMerchantUpdating=reinterpret_cast<bool*>(const_cast<unsigned char*>(updating));
        nativeClear=reinterpret_cast<NativeCursorFn>(const_cast<unsigned char*>(clear));
        return KenshiLib::AddHook(reinterpret_cast<intptr_t>(returning),
            (void*)&nativeReturnHook,(void**)&nativeReturnOriginal)==KenshiLib::SUCCESS;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

InventoryGUI::TradeResult* __fastcall playerTradeHook(InventoryGUI* self,
    InventoryGUI::TradeResult* result,const std::string* section,int x,int y,
    InventoryGUI* destination,bool thieveryChecks,bool first) {
    if (!g_inventoryBookkeepingThread)
        return playerTradeOriginal(self,result,section,x,y,destination,thieveryChecks,first);
    if (!g_invVetoSuspend && self && destination && section) {
        Inventory* source=self->getInventory();
        InventorySection* slots=source ? source->getSection(*section) : 0;
        Item* item=slots ? slots->getItemAt(x,y) : 0;
        if (deferNativeShopTransaction(source,item,destination->getInventory(),1)) {
            result->value=InventoryGUI::TradeResult::ERROR_INVALID;
            return result;
        }
    }
    return playerTradeOriginal(self,result,section,x,y,destination,thieveryChecks,first);
}

int __fastcall tradePriceHook(const InventoryItemBase* item,bool player) {
    return observeNativeTradePrice(tradePriceOriginal(item,player));
}
int __fastcall tradeMoneyHook(const Inventory* inventory) {
    return constrainNativeTradeFunds(const_cast<Inventory*>(inventory),
        tradeMoneyOriginal(inventory));
}
}

bool nativePlayerTradeReady() {
    return playerTradeOriginal && tradePriceOriginal && tradeMoneyOriginal;
}

bool nativeInventoryCursorActive() {
    __try { return cursorHeld(inventoryCursor())!=0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return true; }
}

// ---- Cross-owner trade veto (block direct squad-to-squad transfers) --------
// A UI inventory drag has no single engine entry point; it is remove-then-add:
// Inventory::removeItemDontDestroy_returnsItem on the SOURCE (the item lands on
// the mouse cursor) then Inventory::tryAddItem on the DESTINATION. We detour the
// _NV_ twins of BOTH (hooking the real body catches virtual + direct calls) and
// REFUSE the add when the source and destination squad characters are owned by
// DIFFERENT clients - the item stays on the cursor / in the source bag, so a
// player can only hand items to the peer's squad by dropping them on the ground.
// Purely LOCAL: only the dragging client runs this, so no packet is involved.
//
// The source is identified two ways (belt + suspenders): the exact remove/add
// pairing captured here (g_pendRem*), and the item's own _whosInventoryWeAreIn
// hand (still the source until the destination add rewrites it) as the fallback
// for a cross-tick mouse-item drag. g_invVetoSuspend is the reentrancy guard the
// Replicator's own sanctioned relocations raise so they are never refused.
typedef Item* (__fastcall* RemoveDontDestroyFn)(Inventory* self, Item* it,
                                                int howmany, bool returnCopyIfSomeLeft);
typedef bool  (__fastcall* TryAddItemFn)(Inventory* self, Item* item, int quantity);
RemoveDontDestroyFn g_removeDontDestroyOrig = 0;
TryAddItemFn        g_tryAddItemOrig        = 0;
typedef bool (__fastcall* EquipItemFn)(Inventory* self, Item* item);
static EquipItemFn g_equipItemOrig = 0;
typedef bool (__fastcall* RemoveAutoDestroyFn)(Inventory* self,Item* item,int quantity);
static RemoveAutoDestroyFn g_removeAutoDestroyOrig=0;

// Only threads running the plugin's inventory configuration own the player
// queues/maps below. Native CharBody workers retain the real primitives except
// for synchronized exact ENV actor/source holds; they never read the shared veto.
__declspec(thread) bool g_inventoryBookkeepingThread = false;
#ifdef KENSHICOOP_HARNESS
static volatile LONG g_nativeRemovalTraceCount=0;
static void traceNativeWorkerRemoval(Inventory* source,Item* item,int quantity,
    bool copy,Item* removed,void* caller) {
    if (InterlockedCompareExchange(&g_nativeRemovalTraceCount,0,0)>=16) return;
    const LONG sample=InterlockedIncrement(&g_nativeRemovalTraceCount);
    if (sample>16) return;
    char line[256];
    _snprintf(line,sizeof(line)-1,
        "[test] NATIVE_WORKER_REMOVE n=%ld thread=%lu caller=%p source=%p item=%p quantity=%d copy=%d returned=%p",
        sample,GetCurrentThreadId(),caller,source,item,quantity,copy?1:0,removed);
    line[sizeof(line)-1]=0;coop::logLine(line);
}
static volatile LONG g_nativeEnvironmentAddTraceCount=0;
static void traceNativeEnvironmentInsertionDenial(Inventory* inventory,Item* item,int quantity,bool equip) {
    if (InterlockedCompareExchange(&g_nativeEnvironmentAddTraceCount,0,0)>=32) return;
    const LONG sample=InterlockedIncrement(&g_nativeEnvironmentAddTraceCount);
    if (sample>32) return;
    unsigned int owner[5]={0},child[5]={0};
    bool ownerRead=false,childRead=false;
    __try {
        ownerRead=inventory && inventory->owner && readPhysicalInventoryRootOwner(inventory->owner,owner);
        childRead=item && readObjectHand(item,child);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    char line[512];
    _snprintf(line,sizeof(line)-1,
        "[environment-native] INSERTION-DENIED n=%ld generation=%u thread=%lu bookkeeping=%d replay=%d ownerRead=%d owner=%u,%u,%u,%u,%u childRead=%d child=%u,%u,%u,%u,%u quantity=%d equip=%d",
        sample,groundItemIdentityGeneration(),GetCurrentThreadId(),g_inventoryBookkeepingThread?1:0,
        g_invVetoSuspend?1:0,ownerRead?1:0,owner[0],owner[1],owner[2],owner[3],owner[4],
        childRead?1:0,child[0],child[1],child[2],child[3],child[4],quantity,equip?1:0);
    line[sizeof(line)-1]=0;coop::logLine(line);
}
#endif
bool g_invVetoSuspend = false;            // Replicator's own move in progress (extern)
static bool           g_blockXfer   = false;
static bool g_captureInventoryTransfers=false;
static InvOwnerClassFn g_invOwnerClass = 0;
static InvAuthorityFn g_invAuthority = 0;
struct PendingRemoval {
    Item* item;
    Inventory* inventory;
    unsigned int owner[5],itemHand[5];
    bool hasItemHand;
    bool wasEquipped;
    InvItemEntry sourceItem;
    unsigned int sourceRoot[5];
    bool sourceMetadataValid, sourceRootKnown;
    unsigned __int64 stamp;
};
static PendingRemoval g_pendingRemovals[256];
static unsigned int g_pendingRemovalCount=0;
static unsigned __int64 g_pendingRemovalStamp=0;

static void erasePendingRemoval(unsigned int i) {
    g_pendingRemovals[i]=g_pendingRemovals[--g_pendingRemovalCount];
}

static void erasePendingStamp(unsigned __int64 stamp) {
    for (unsigned int i=0;i<g_pendingRemovalCount;++i)
        if (g_pendingRemovals[i].stamp==stamp) { erasePendingRemoval(i); return; }
}

static int pendingRemovalFor(Item* item) {
    if (!item) return -1;
    __try {
        for (unsigned int i=0;i<g_pendingRemovalCount;++i) {
            if (g_pendingRemovals[i].item!=item) continue;
            if (g_pendingRemovals[i].hasItemHand) {
                unsigned int hand[5];
                if (!readObjectHand(static_cast<RootObject*>(item),hand) ||
                    memcmp(hand,g_pendingRemovals[i].itemHand,sizeof(hand))!=0) continue;
            }
            return (int)i;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return -1;
}
static ItemTransferEdge g_itemTransfers[256];
static unsigned int g_itemTransferCount = 0;
static std::vector<InvItemEntry> g_transferContents[256];
static bool g_transferContentsUsed[256] = { false };
struct PendingVerdict {
    unsigned __int64 token;
    unsigned int destination[5];
    char stringID[48];
    unsigned int itemType;
    Item* bag; // only bags: a loose Item* may be destroyed by stack merging
};
static PendingVerdict g_pendingVerdicts[256];
static unsigned int g_pendingVerdictCount = 0;
static unsigned __int64 g_verdictSerial = 0;

void takeItemTransferContents(unsigned int slot, std::vector<InvItemEntry>& contents) {
    if (slot >= 256) return;
    contents.swap(g_transferContents[slot]);
    g_transferContentsUsed[slot] = false;
}

void finishItemTransfer(unsigned __int64 token) {
    if (!token) return;
    for (unsigned int i = 0; i < g_pendingVerdictCount; ++i)
        if (g_pendingVerdicts[i].token == token) {
            g_pendingVerdicts[i] = g_pendingVerdicts[--g_pendingVerdictCount];
            return;
        }
}



unsigned int drainItemTransfers(ItemTransferEdge* out, unsigned int maxOut) {
    unsigned int n = g_itemTransferCount < maxOut ? g_itemTransferCount : maxOut;
    if (!out) return 0;
    if (n) memcpy(out, g_itemTransfers, n * sizeof(*out));
    g_itemTransferCount -= n;
    if (g_itemTransferCount)
        memmove(g_itemTransfers, g_itemTransfers + n,
                g_itemTransferCount * sizeof(g_itemTransfers[0]));
    return n;
}

void clearItemTransfers() {
    g_itemTransferCount = 0;
    g_pendingRemovalCount=0;
    g_pendingVerdictCount = 0;
    for (unsigned int i = 0; i < 256; ++i) {
        g_transferContents[i].clear();
        g_transferContentsUsed[i] = false;
    }
}

bool itemTransferPending(const unsigned int ownerHand[5]) {
    if (cursorOwnerPending(ownerHand)) return true;
    for (unsigned int i=0;i<g_pendingRemovalCount;++i)
        if (memcmp(ownerHand,g_pendingRemovals[i].owner,sizeof(g_pendingRemovals[i].owner))==0)
            return true;
    for (unsigned int i=0;i<g_itemTransferCount;++i)
        if (memcmp(ownerHand,g_itemTransfers[i].src,sizeof(g_itemTransfers[i].src))==0 ||
            memcmp(ownerHand,g_itemTransfers[i].dst,sizeof(g_itemTransfers[i].dst))==0)
            return true;
    for (unsigned int i=0;i<g_pendingVerdictCount;++i)
        if (memcmp(ownerHand,g_pendingVerdicts[i].destination,
                   sizeof(g_pendingVerdicts[i].destination))==0)
            return true;
    return false;
}

// KENSHICOOP_INV_DUMP diagnostic gate (read once). When on, EVERY squad<->squad
// drag logs a "[xfer] DRAG" line (src/dst owner class + block decision) - the A1
// evidence for the drag call sequence, thread-affinity and refused-add behaviour.
static int xferDumpFlag() {
    static int v = -1;
    if (v < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); v = (e && e[0] == '1') ? 1 : 0; }
    return v;
}

// Read the owner (character/container) hand behind an Inventory into out[5]
// (readObjectHand layout). Caller holds SEH.
static bool ownerHandOfInventory(Inventory* inv, unsigned int out[5]) {
    if (!inv) return false;
    RootObject* o = inv->owner;
    for (unsigned int depth = 0; o && depth < 3; ++depth) {
        if (!isContainerItemType((unsigned int)o->getDataType()))
            return readObjectHand(o, out);
        const hand& h = static_cast<Item*>(o)->_whosInventoryWeAreIn;
        unsigned int carrier[5] = {(unsigned int)h.type,h.container,h.containerSerial,h.index,h.serial};
        o = resolveObjectByHand(carrier);
    }
    return false;
}
bool transferVerdictPending(Inventory* inventory, Item* item) {
    if (!g_pendingVerdictCount || !inventory || !item) return false;
    __try {
        unsigned int owner[5];
        bool haveOwner = ownerHandOfInventory(inventory, owner);
        GameData* gd = item->getGameData();
        for (unsigned int i = 0; i < g_pendingVerdictCount; ++i) {
            const PendingVerdict& p = g_pendingVerdicts[i];
            if (p.bag) {
                if (p.bag == item || inventory->owner == p.bag) return true;
                continue;
            }
            if (!haveOwner || memcmp(owner, p.destination, sizeof(owner)) != 0) continue;
            if (gd && p.itemType == (unsigned int)gd->type &&
                gd->stringID == p.stringID) return true;
            if (gd && isContainerItemType((unsigned int)gd->type)) {
                Inventory* sub = item->getInventory();
                if (!sub) continue;
                lektor<Item*>& contents = sub->_allItems;
                unsigned int count = contents.size();
                for (unsigned int c = 0; c < count; ++c) {
                    Item* child = contents[c];
                    if (!child) continue;
                    GameData* childData = child->getGameData();
                    if (childData && p.itemType == (unsigned int)childData->type &&
                        childData->stringID == p.stringID) return true;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return true; }
    return false;
}

// A trader aggregate can remove from a shelf's actual inventory. Preserve that
// item's real parent, not the aggregate's transient/empty owner handle.
static bool sourceHandOfItem(Item* item,unsigned int out[5]) {
    if (!item) return false;
    const hand& h=item->_whosInventoryWeAreIn;
    unsigned int raw[5]={(unsigned int)h.type,h.container,h.containerSerial,h.index,h.serial};
    if (!(raw[1] || raw[2] || raw[3] || raw[4])) return false;
    RootObject* owner=resolveObjectByHand(raw);
    return owner && ownerHandOfInventory(invOf(owner),out);
}

namespace {
bool sameDragItem(const InvItemEntry& a,const InvItemEntry& b) {
    return a.itemType==b.itemType && a.quality==b.quality && a.level==b.level &&
        !strcmp(a.stringID,b.stringID) && !strcmp(a.manufacturer,b.manufacturer) &&
        !strcmp(a.material,b.material);
}

bool dragSectionUnits(InventorySection* section,const InvItemEntry& identity,
    unsigned __int64* total,Item** restored,unsigned int quantity) {
    *total=0;
    if (restored) *restored=0;
    if (!section || section->items.size()>65535) return false;
    for (size_t i=0;i<section->items.size();++i) {
        Item* item=section->items[i].item;
        InvItemEntry row; unsigned int key[5];
        if (!readPhysicalItemMetadata(item,&row,key)) return false;
        if (!sameDragItem(row,identity)) continue;
        *total+=row.quantity;
        if (restored && !*restored && row.quantity>=quantity) *restored=item;
    }
    return true;
}

bool cursorOwnerPending(const unsigned int owner[5]) {
    __try {
        void* cursor=inventoryCursor();
        if (!cursorHeld(cursor)) return false;
        if (nativeDrag.valid && cursorSource(cursor)==nativeDrag.gui &&
            ((nativeDrag.ownerKnown && !memcmp(owner,nativeDrag.owner,sizeof(nativeDrag.owner))) ||
             (nativeDrag.rootKnown && !memcmp(owner,nativeDrag.root,sizeof(nativeDrag.root)))))
            return true;
        // Also protect HOST/non-commerce drags and native cursor entry points
        // other than pickupItemToMouse. Held does not mean "on the floor".
        InventoryGUI* source=cursorSource(cursor);
        Inventory* inventory=source ? source->getInventory() : 0;
        unsigned int key[5];
        if (inventory && inventory->owner &&
            ((readObjectHand(inventory->owner,key) && !memcmp(owner,key,sizeof(key))) ||
             (readPhysicalInventoryRootOwner(inventory->owner,key) &&
                !memcmp(owner,key,sizeof(key))))) return true;
        RootObject* callback=source ? source->getCallbackObject() : 0;
        if (callback && readObjectHand(callback,key) && !memcmp(owner,key,sizeof(key)))
            return true;
        Character* actor=source ? source->getCallbackCharacter() : 0;
        return actor && readObjectHand(actor,key) && !memcmp(owner,key,sizeof(key));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return true; }
}

bool captureNativeDrag(InventoryGUI* gui,const std::string* name) {
    nativeDrag.valid=false;
    if (!gui || !name || cursorHeld(inventoryCursor())) return false;
    Inventory* inventory=gui->getInventory();
    InventorySection* section=inventory ? inventory->getSection(*name) : 0;
    // HOVER is used only BEFORE pickup. Thereafter only cursor+0x30 owns held.
    Item* item=gui->getMouseItem();
    if (!section || !item || !section->hasItem(item) ||
        !inventoryCheckpointReady(inventory) || transferVerdictPending(inventory,item) ||
        !readPhysicalItemMetadata(item,&nativeDrag.metadata,nativeDrag.originalHand))
        return false;
    nativeDrag.gui=gui; nativeDrag.inventory=inventory; nativeDrag.section=section;
    nativeDrag.x=item->inventoryPos.x; nativeDrag.y=item->inventoryPos.y;
    nativeDrag.ownerKnown=inventory->owner &&
        readObjectHand(inventory->owner,nativeDrag.owner);
    nativeDrag.rootKnown=inventory->owner &&
        readPhysicalInventoryRootOwner(inventory->owner,nativeDrag.root);
    RootObject* callback=gui->getCallbackObject();
    if (!nativeDrag.rootKnown && callback)
        nativeDrag.rootKnown=readObjectHand(callback,nativeDrag.root);
    if (!dragSectionUnits(section,nativeDrag.metadata,&nativeDrag.matchingUnits,0,0))
        return false;
    nativeDrag.valid=true;
    return true;
}

bool __fastcall nativePickupHook(InventoryGUI* self,std::string* section) {
    if (!g_inventoryBookkeepingThread) return nativePickupOriginal(self,section);
    if (g_invVetoSuspend || !nativeShopTransactionsDeferred())
        return nativePickupOriginal(self,section);
    if (!nativeDragReady && !InventoryGUI::isTradingForMoney_static())
        return nativePickupOriginal(self,section);
    bool captured=false;
    __try { captured=nativeDragReady && captureNativeDrag(self,section); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (!captured) {
        if (section) section->~basic_string();
        return false;
    }
    bool ok=nativePickupOriginal(self,section); // native owns the string now
    if (!cursorHeld(inventoryCursor())) nativeDrag.valid=false;
    return ok;
}

// JOIN merchant views are projections, never write-through authorities.
// Scope every native callback, rather than relying on pickup's duration.
// Base display bookkeeping still runs; backing stock mutations do not.
void __fastcall merchantRemoveHook(ShopTraderInventory* self,Item* item) {
    if (!g_inventoryBookkeepingThread) { merchantRemoveOriginal(self,item); return; }
    const bool defer=nativeShopTransactionsDeferred();
    const bool saved=*nativeMerchantUpdating;
    if (defer) *nativeMerchantUpdating=true;
    __try { merchantRemoveOriginal(self,item); }
    __finally { if (defer) *nativeMerchantUpdating=saved; }
}
void __fastcall merchantUpdateHook(ShopTraderInventory* self,Item* item,int previous) {
    if (!g_inventoryBookkeepingThread) { merchantUpdateOriginal(self,item,previous); return; }
    const bool defer=nativeShopTransactionsDeferred();
    const bool saved=*nativeMerchantUpdating;
    if (defer) *nativeMerchantUpdating=true;
    __try { merchantUpdateOriginal(self,item,previous); }
    __finally { if (defer) *nativeMerchantUpdating=saved; }
}

Item* restoreNativeDrag(void* cursor,unsigned int* selected) {
    *selected=0;
    if (!nativeDrag.valid || cursorSource(cursor)!=nativeDrag.gui ||
        !nativeClear || !nativeMerchantUpdating) return 0;
    Item* held=cursorHeld(cursor);
    InvItemEntry identity; unsigned int heldHand[5];
    if (!held || !readPhysicalItemMetadata(held,&identity,heldHand) ||
        !sameDragItem(identity,nativeDrag.metadata)) return 0;
    const unsigned int quantity=identity.quantity;
    InventorySection* section=nativeDrag.section;
    const std::string* sourceName=reinterpret_cast<const std::string*>(
        static_cast<char*>(cursor)+0x40);
    if (nativeDrag.gui->getInventory()!=nativeDrag.inventory ||
        nativeDrag.inventory->getSection(*sourceName)!=section) return 0;
    unsigned __int64 units=0;
    if (!dragSectionUnits(section,identity,&units,0,0)) return 0;
    const bool alreadyReturned=section->hasItem(held);
    if ((!alreadyReturned && units+quantity!=nativeDrag.matchingUnits) ||
        (alreadyReturned && units!=nativeDrag.matchingUnits)) return 0;
    bool added=alreadyReturned,insertionFault=false;
    const bool saved=g_invVetoSuspend,updating=*nativeMerchantUpdating;
    g_invVetoSuspend=true; *nativeMerchantUpdating=true;
    __try {
        __try {
            if (!added) {
                // Exact empty footprint avoids auto-equipping and merging.
                // Otherwise use native section insertion, never returnItem's
                // floor-drop fallback. Native false retains any unmerged
                // quantity in the same held object.
                if (section->canItemGoHere(held,nativeDrag.x,nativeDrag.y) &&
                    !section->existsItemInFootprint(held,nativeDrag.x,nativeDrag.y)) {
                    section->_addItem(held,nativeDrag.x,nativeDrag.y);
                    added=section->hasItem(held);
                } else {
                    added=section->addItem(held,1);
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            insertionFault=true;
            coop::logLine("[shop] REFUSE drag insertion fault");
        }
    } __finally {
        *nativeMerchantUpdating=updating;
        g_invVetoSuspend=saved;
    }
    // Native false positively retains the unmerged remainder. Do not clear
    // that live cursor or discard its origin, even if its hand is unregistered.
    if (!added && !insertionFault) return 0;
    // Successful add owns held, which may already be freed by merging. Clear
    // the icon before readback can fault; never dereference that old pointer.
    if (added) nativeClear(cursor);
    Item* restored=0;
    const bool complete=dragSectionUnits(section,identity,&units,&restored,quantity) &&
        units==nativeDrag.matchingUnits;
    // After an exception, only complete source ownership licenses a clear.
    // Registry absence is not destruction evidence for native display copies.
    if (!added && !complete) return 0;
    if (!added) nativeClear(cursor);
    for (unsigned int i=0;i<g_pendingRemovalCount;)
        if (g_pendingRemovals[i].item==held) erasePendingRemoval(i); else ++i;
    nativeDrag.valid=false;
    nativeDrag.gui->needItemsUpdate=true;
    if (!complete) {
        coop::logLine("[shop] REFUSE drag source readback incomplete");
        return 0;
    }
    // Prefer the original source row when native merging preserved it. Resolve
    // the saved hand afresh; an old Item* is never a lifetime proof.
    Item* original=static_cast<Item*>(resolveObjectByHand(nativeDrag.originalHand));
    InvItemEntry originalMetadata; unsigned int originalHand[5];
    if (original && section->hasItem(original) &&
        readPhysicalItemMetadata(original,&originalMetadata,originalHand) &&
        sameDragItem(originalMetadata,identity) && originalMetadata.quantity>=quantity)
        restored=original;
    *selected=quantity;
    return restored;
}

void __fastcall nativeReturnHook(void* cursor) {
    if (!g_inventoryBookkeepingThread) { nativeReturnOriginal(cursor); return; }
    if (!nativeShopTransactionsDeferred()) {
        nativeReturnOriginal(cursor);
        return;
    }
    __try {
        if (!nativeDrag.valid || cursorSource(cursor)!=nativeDrag.gui) {
            InventoryGUI* source=cursorSource(cursor);
            Inventory* inventory=source ? source->getInventory() : 0;
            const bool merchant=inventory && inventory->owner &&
                inventory->owner->getDataType()==SHOP_TRADER_CLASS;
            if (cursorHeld(cursor) &&
                (merchant || InventoryGUI::isTradingForMoney_static())) {
                coop::logLine("[shop] REFUSE untracked cursor return; item retained");
                return;
            }
            nativeReturnOriginal(cursor);
            return;
        }
        unsigned int selected;
        if (!restoreNativeDrag(cursor,&selected) && cursorHeld(cursor))
            coop::logLine("[shop] REFUSE cursor return; source unavailable, item retained");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[shop] REFUSE cursor return; item retained");
    }
}

bool __fastcall nativePlaceHook(InventoryGUI* self,std::string* section,
    const MyGUI::types::TPoint<int>* mouse) {
    if (!g_inventoryBookkeepingThread) return nativePlaceOriginal(self,section,mouse);
    if (g_invVetoSuspend || !nativeShopTransactionsDeferred())
        return nativePlaceOriginal(self,section,mouse);
    bool consume=false;
    __try {
        void* cursor=inventoryCursor();
        InventoryGUI* source=cursorSource(cursor);
        const bool paid=self && source && self->isTradingForMoney(source);
        // Merchant projection drags cannot fall through to an unpriced native
        // transfer. Ordinary non-commerce inventory rearrangement stays native.
        Inventory* from=source ? source->getInventory() : 0;
        Inventory* to=self ? self->getInventory() : 0;
        const bool merchantSource=from && from->owner &&
            from->owner->getDataType()==SHOP_TRADER_CLASS;
        const bool merchantDestination=to && to->owner &&
            to->owner->getDataType()==SHOP_TRADER_CLASS;
        consume=paid || merchantSource || merchantDestination;
        if (consume) {
            unsigned int quantity=0;
            Item* restored=restoreNativeDrag(cursor,&quantity);
            if (paid && restored)
                deferNativeShopTransaction(from,restored,to,quantity);
            else if (cursorHeld(cursor))
                coop::logLine("[shop] REFUSE drag; source unavailable, item retained");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        consume=true; // never retry a possibly paid native drop
        coop::logLine("[shop] REFUSE invalid drag; cursor retained");
    }
    if (!consume) return nativePlaceOriginal(self,section,mouse);
    if (section) section->~basic_string();
    return false;
}
}

Item* __fastcall removeDontDestroy_hook(Inventory* self,Item* item,int quantity,bool copy) {
    if (!g_inventoryBookkeepingThread) {
        if (environmentPickupInventoryPending(self)) return 0;
        Item* removed=g_removeDontDestroyOrig(self,item,quantity,copy);
#ifdef KENSHICOOP_HARNESS
        traceNativeWorkerRemoval(self,item,quantity,copy,removed,_ReturnAddress());
#endif
        return removed;
    }
    if (!g_invVetoSuspend && (!inventoryCheckpointReady(self) ||
        !inventoryTransactionRemovalReady(self))) return 0;
    if (!g_captureInventoryTransfers) return g_removeDontDestroyOrig(self,item,quantity,copy);
    unsigned int source[5]={0,0,0,0,0};
    bool known=false;
    bool wasEquipped = false;
    InvItemEntry sourceItem; memset(&sourceItem,0,sizeof(sourceItem));
    unsigned int sourceRoot[5]={0}; bool sourceMetadataValid=false, sourceRootKnown=false;
    if (!g_invVetoSuspend) {
        __try {
            if (transferVerdictPending(self, item)) return 0;
            wasEquipped = item && item->isEquipped;
            known=sourceHandOfItem(item,source) || ownerHandOfInventory(self,source);
            unsigned int beforeHand[5];
            sourceMetadataValid=item && readPhysicalItemMetadata(item,&sourceItem,beforeHand);
            sourceRootKnown=self && self->owner && readPhysicalInventoryRootOwner(self->owner,sourceRoot);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        // No silent overflow: a refused native remove leaves the item in its source.
        if (known && g_pendingRemovalCount==256) return 0;
    }
    Item* removed=g_removeDontDestroyOrig(self,item,quantity,copy);
    if (known && removed) {
        __try {
            PendingRemoval& p=g_pendingRemovals[g_pendingRemovalCount];
            p.item=removed;p.inventory=self;memcpy(p.owner,source,sizeof(source));
            p.wasEquipped = wasEquipped;
            p.sourceItem=sourceItem; p.sourceMetadataValid=sourceMetadataValid;
            p.sourceRootKnown=sourceRootKnown; memcpy(p.sourceRoot,sourceRoot,sizeof(sourceRoot));
            p.hasItemHand=readObjectHand(static_cast<RootObject*>(removed),p.itemHand) &&
                          (p.itemHand[3]!=0 || p.itemHand[4]!=0);
            p.stamp=++g_pendingRemovalStamp;
            ++g_pendingRemovalCount;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return removed;
}

bool __fastcall removeAutoDestroy_hook(Inventory* self,Item* item,int quantity) {
    if (!g_inventoryBookkeepingThread)
        return environmentPickupInventoryPending(self)?false:g_removeAutoDestroyOrig(self,item,quantity);
    if (!g_invVetoSuspend && (!inventoryCheckpointReady(self) ||
        transferVerdictPending(self, item))) return false;
    unsigned __int64 before=g_pendingRemovalStamp;
    bool ok=g_removeAutoDestroyOrig(self,item,quantity);
    for (unsigned int i=0;i<g_pendingRemovalCount;)
        if (g_pendingRemovals[i].item==item ||
            (g_pendingRemovals[i].stamp>before && g_pendingRemovals[i].inventory==self))
            erasePendingRemoval(i);
        else ++i;
    return ok;
}

std::deque<ItemDropEdge> g_dropEdges;
static bool g_publishItemDropEdges=false; // startup policy; only worldSync owns the queue
static void clearCapturedGroundEdges() { g_dropEdges.clear(); }
static unsigned int g_nativeItemCaptureDepth=0;

// Native provenance is independent of the bookkeeping queues. All native reads
// stay outside the environment journal Guard; only exact positive witnesses enter it.
struct InventoryOriginWitness {
    u32 generation;
    unsigned int identityGeneration;
    unsigned int itemHand[5],ownerHand[5],rootHand[5];
    RootObject* owner;
    RootObject* root;
    bool registeredItem;
    bool valid;
};

enum InventoryOriginOperation { INVENTORY_ORIGIN_ADD,INVENTORY_ORIGIN_EQUIP,INVENTORY_ORIGIN_DROP };
#ifdef KENSHICOOP_HARNESS
static void traceInventoryOrigin(InventoryOriginOperation operation,const InventoryOriginWitness& before,
                                 const unsigned int current[5],bool excluded) {
    static volatile LONG added=0,dropped=0;
    const bool dropping=operation==INVENTORY_ORIGIN_DROP;
    volatile LONG* counter=dropping?&dropped:&added;
    if (InterlockedCompareExchange(counter,0,0)>=24) return;
    const LONG sample=InterlockedIncrement(counter);
    if (sample>24) return;
    __try {
        char line[1024];
        _snprintf(line,sizeof(line)-1,
            "[environment-native] INVENTORY-ORIGIN operation=%s n=%ld generation=%u identityGeneration=%u thread=%lu bookkeeping=%d nativeCalls=1 registeredBefore=%d before=%u,%u,%u,%u,%u current=%u,%u,%u,%u,%u immediateOwner=%u,%u,%u,%u,%u rootOwner=%u,%u,%u,%u,%u positiveMembership=1 membershipPhase=%s positiveGround=%d excluded=%d parityCertified=0",
            dropping?"drop":(operation==INVENTORY_ORIGIN_EQUIP?"equip":"add"),sample,
            before.generation,before.identityGeneration,GetCurrentThreadId(),g_inventoryBookkeepingThread?1:0,
            before.registeredItem?1:0,
            before.itemHand[0],before.itemHand[1],before.itemHand[2],before.itemHand[3],before.itemHand[4],
            current[0],current[1],current[2],current[3],current[4],
            before.ownerHand[0],before.ownerHand[1],before.ownerHand[2],before.ownerHand[3],before.ownerHand[4],
            before.rootHand[0],before.rootHand[1],before.rootHand[2],before.rootHand[3],before.rootHand[4],
            dropping?"before":"after",dropping?1:0,excluded?1:0);
        line[sizeof(line)-1]=0;coop::logLine(line);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
#endif

static bool inventoryOriginOwnerMatches(Inventory* self,const InventoryOriginWitness& before) {
    unsigned int owner[5],root[5];
    return self && self->owner==before.owner && invOf(before.owner)==self &&
        readObjectHand(before.owner,owner) &&
        !memcmp(owner,before.ownerHand,sizeof(owner)) &&
        resolveObjectByHand(owner)==before.owner &&
        readPhysicalInventoryRootOwner(before.owner,root) &&
        !memcmp(root,before.rootHand,sizeof(root)) &&
        resolveObjectByHand(root)==before.root;
}

static bool inventoryOriginMember(Inventory* self,Item* item,const unsigned int itemHand[5],
                                  const unsigned int rootHand[5]) {
    if (!item->isInInventory) return false;
    const hand& immediate=item->_whosInventoryWeAreIn;
    unsigned int owner[5]={(unsigned int)immediate.type,immediate.container,
        immediate.containerSerial,immediate.index,immediate.serial};
    RootObject* container=resolveObjectByHand(owner);
    if (!container || container!=self->owner || invOf(container)!=self) return false;
    unsigned int root[5]; bool inInventory=false; void* physical=0;
    // This helper checks actual inventoryContainsPhysicalItem membership, not
    // merely the item's potentially stale native owner hand.
    return readPhysicalItemLocation(itemHand,root,&inInventory,&physical) &&
        inInventory && physical==item && !memcmp(root,rootHand,sizeof(root));
}

static void captureInventoryOrigin(Inventory* self,Item* item,bool dropping,
                                   InventoryOriginWitness* out) {
    memset(out,0,sizeof(*out));
    out->generation=environmentInventoryOriginGeneration();
    if (!out->generation || !self || !item) return;
    out->identityGeneration=groundItemIdentityGeneration();
    if (!out->identityGeneration) return;
    __try {
        if (!item->typeIsAnItem() || !readObjectHand(item,out->itemHand)) return;
        out->registeredItem=(out->itemHand[3]!=0 || out->itemHand[4]!=0);
        if (out->registeredItem && resolveObjectByHand(out->itemHand)!=item) return;
        out->owner=self->owner;
        if (!out->owner || invOf(out->owner)!=self ||
            !readObjectHand(out->owner,out->ownerHand) ||
            resolveObjectByHand(out->ownerHand)!=out->owner ||
            !readPhysicalInventoryRootOwner(out->owner,out->rootHand)) return;
        out->root=resolveObjectByHand(out->rootHand);
        if (!out->root || (dropping && (!out->registeredItem ||
            !inventoryOriginMember(self,item,out->itemHand,out->rootHand)))) return;
        out->valid=inventoryOriginOwnerMatches(self,*out) &&
            out->identityGeneration==groundItemIdentityGeneration() &&
            out->generation==environmentInventoryOriginGeneration();
    } __except (EXCEPTION_EXECUTE_HANDLER) { out->valid=false; }
}

static void recordInventoryOrigin(Inventory* self,Item* item,InventoryOriginOperation operation,
                                  const InventoryOriginWitness& before) {
    if (!before.valid || before.identityGeneration!=groundItemIdentityGeneration()) return;
    const bool dropping=operation==INVENTORY_ORIGIN_DROP;
    unsigned int current[5]={0},verified[5]={0};
    __try {
        if (!inventoryOriginOwnerMatches(self,before) || !item->typeIsAnItem() ||
            !readObjectHand(item,current) || !(current[3] || current[4]) ||
            resolveObjectByHand(current)!=item) return;
        if (before.registeredItem) {
            // Native re-containering may change the container words, never use
            // a recycled pointer with a different native index/serial as proof.
            if (before.itemHand[0]!=current[0] || before.itemHand[3]!=current[3] ||
                before.itemHand[4]!=current[4]) return;
            RootObject* old=resolveObjectByHand(before.itemHand);
            if (old && old!=item) return;
        }
        if (dropping) {
            unsigned int owner[5]; bool inInventory=false; void* physical=0;
            if (item->isInInventory || item->isEquipped || !physicalItemIsOnGround(item) ||
                !readPhysicalItemLocation(current,owner,&inInventory,&physical) ||
                inInventory || physical!=item) return;
        } else if (!inventoryOriginMember(self,item,current,before.rootHand)) return;
        if (!readObjectHand(item,verified) || memcmp(current,verified,sizeof(current)) ||
            resolveObjectByHand(current)!=item || !inventoryOriginOwnerMatches(self,before) ||
            before.identityGeneration!=groundItemIdentityGeneration()) return;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    // No pre-insertion identity exists for a newly registered native item.
    const bool excluded=environmentExcludeInventoryOrigin(before.generation,
        before.registeredItem?before.itemHand:current,current);
#ifdef KENSHICOOP_HARNESS
    traceInventoryOrigin(operation,before,current,excluded);
#else
    (void)excluded;
#endif
}

static bool addItemWithCapture(Inventory* self, Item* item, int quantity, bool equip) {
    const bool bookkeeping=g_inventoryBookkeepingThread;
    const int environmentAdd=(bookkeeping && g_invVetoSuspend)?0:environmentPickupInsertionAllowed(self,item);
    if (environmentAdd<0) {
#ifdef KENSHICOOP_HARNESS
        traceNativeEnvironmentInsertionDenial(self,item,quantity,equip);
#endif
        return false;
    }
    if (!bookkeeping) {
        InventoryOriginWitness origin;
        captureInventoryOrigin(self,item,false,&origin);
        const bool ok=equip ? g_equipItemOrig(self,item) : g_tryAddItemOrig(self,item,quantity);
        if (ok) recordInventoryOrigin(self,item,equip?INVENTORY_ORIGIN_EQUIP:INVENTORY_ORIGIN_ADD,origin);
        return ok;
    }
    if (!g_invVetoSuspend && environmentAdd!=1 && !inventoryCheckpointReady(self)) return false;
    ItemTransferEdge edge;
    bool capture = false;
    bool needsVerdict = false;
    ItemDropEdge pickup; memset(&pickup,0,sizeof(pickup));
    bool capturePickup=false;
    if (!g_invVetoSuspend && self && item) {
        __try {
            pickup.kind=2; pickup.physicalItem=item;
            pickup.metadataValid=readPhysicalItemMetadata(item,&pickup.item,pickup.beforeItemHand);
            const bool ownerKnown=pickup.metadataValid && self->owner &&
                readPhysicalInventoryRootOwner(self->owner,pickup.ownerHand);
            capturePickup=ownerKnown && isConservedItemType(pickup.item.itemType) &&
                physicalItemIsOnGround(item);
            if (capturePickup && g_publishItemDropEdges) {
                float p[3];
                pickup.positionValid=itemWorldPos(item,p) &&
                    !(p[0]==0.0f && p[1]==0.0f && p[2]==0.0f);
                if (pickup.positionValid) { pickup.x=p[0]; pickup.y=p[1]; pickup.z=p[2]; }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { capturePickup=false; }
    }
    int pending=g_invVetoSuspend ? -1 : pendingRemovalFor(item);
    unsigned __int64 pendingStamp=pending>=0 ? g_pendingRemovals[pending].stamp : 0;
    if (g_captureInventoryTransfers && !g_invVetoSuspend && self && item) {
        int decision = 0; // 1 = block
        int srcClass = 0, dstClass = 0;
        bool haveSrc = false, haveDst = false;
        unsigned int dstHand[5] = { 0, 0, 0, 0, 0 };
        unsigned int srcHand[5] = { 0, 0, 0, 0, 0 };
        __try {
            haveDst = ownerHandOfInventory(self, dstHand);
            if (pending>=0) {
                memcpy(srcHand,g_pendingRemovals[pending].owner,sizeof(srcHand));haveSrc=true;
            }
            if (haveDst && haveSrc && g_invOwnerClass) {
                dstClass = g_invOwnerClass(dstHand);
                srcClass = g_invOwnerClass(srcHand);
                if ((srcClass == 1 && dstClass == 2) || (srcClass == 2 && dstClass == 1))
                    decision = 1;
            }
            if (haveSrc && haveDst && (srcClass == 1 || dstClass == 1) &&
                memcmp(srcHand, dstHand, sizeof(srcHand)) != 0) {
                GameData* gd = item->getGameData();
                if (gd && gd->stringID.size() < sizeof(edge.item.stringID)) {
                    memset(&edge, 0, sizeof(edge));
                    edge.contentsSlot = 256;
                    edge.transferredItem = item;
                    memcpy(edge.src, srcHand, sizeof(srcHand));
                    memcpy(edge.dst, dstHand, sizeof(dstHand));
                    strcpy(edge.item.stringID, gd->stringID.c_str());
                    edge.item.itemType = (unsigned int)gd->type;
                    int q = quantity > 0 ? quantity : item->quantity;
                    edge.item.quantity = (u16)(q > 65535 ? 65535 : q);
                    edge.item.quality = qualityBucketOf(item->quality);
                    edge.item.level = gradeLevelOf(item);
                    fillItemProvenance(item, edge.item);
                    capture = q > 0;
                    needsVerdict = capture && g_invAuthority &&
                        (!g_invAuthority(srcHand) || !g_invAuthority(dstHand));
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { decision = 0; capture = false; }
        // Diagnostic (A1): under dump, log every add that touches a squad member on
        // EITHER end (srcClass||dstClass) - including the misses (class 0 / unresolved
        // hand), so a cross-squad drag that fails to block is no longer silent.
        if (xferDumpFlag() && (srcClass || dstClass || haveSrc || haveDst)) {
            __try {
                char sid[48]; sid[0] = '\0';
                GameData* gd = item->getGameData();
                if (gd) { strncpy(sid, gd->stringID.c_str(), sizeof(sid) - 1); sid[sizeof(sid) - 1] = '\0'; }
                char b[240];
                _snprintf(b, sizeof(b) - 1,
                          "[xfer] DRAG sid='%s' src=%d dst=%d block=%d haveSrc=%d haveDst=%d "
                          "srcH=%u,%u,%u,%u,%u dstH=%u,%u,%u,%u,%u", sid,
                          srcClass, dstClass, decision, haveSrc ? 1 : 0, haveDst ? 1 : 0,
                          srcHand[0], srcHand[1], srcHand[2], srcHand[3], srcHand[4],
                          dstHand[0], dstHand[1], dstHand[2], dstHand[3], dstHand[4]);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        bool bagUnavailable = false;
        if (capture && isContainerItemType(edge.item.itemType) &&
            !(g_blockXfer && decision == 1) && g_itemTransferCount < 256) {
            unsigned int slot = 0;
            while (slot < 256 && g_transferContentsUsed[slot]) ++slot;
            bagUnavailable = slot == 256;
            if (!bagUnavailable) {
                bagUnavailable = !captureBagContents(item, g_transferContents[slot]);
                if (!bagUnavailable) {
                    edge.contentsSlot = slot;
                    g_transferContentsUsed[slot] = true;
                }
            }
        }
        if ((g_blockXfer && decision == 1) || (capture && g_itemTransferCount == 256) ||
            (needsVerdict && g_pendingVerdictCount == 256) || bagUnavailable ||
            (environmentAdd!=1 && !inventoryCheckpointReady(self)) ||
            (pending>=0 && !inventoryCheckpointReady(g_pendingRemovals[pending].inventory))) {
            if (capture && edge.contentsSlot < 256) {
                g_transferContents[edge.contentsSlot].clear();
                g_transferContentsUsed[edge.contentsSlot] = false;
            }
            __try {
                char sid[48]; sid[0] = '\0';
                GameData* gd = item->getGameData();
                if (gd) { strncpy(sid, gd->stringID.c_str(), sizeof(sid) - 1); sid[sizeof(sid) - 1] = '\0'; }
                char b[176];
                _snprintf(b, sizeof(b) - 1,
                          "[xfer] BLOCK cross-owner drag sid='%s' src=%d dst=%d (drop on the ground to transfer)",
                          sid, srcClass, dstClass);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            // Cancel the drag CLEANLY: put the item back into its SOURCE inventory
            // (veto suspended so our own re-add is not itself vetoed). Merely
            // returning false strands the item on the cursor with the source count
            // still decreased - which the gear-drop detector then mistakes for a
            // DROP and leaks the item to the peer as a ground item (observed bug).
            // Restoring the count in the same frame also keeps the detector quiet.
            bool restored = false;
            Inventory* src=pending>=0 ? g_pendingRemovals[pending].inventory : 0;
            if (src && item) {
                bool sav = g_invVetoSuspend; g_invVetoSuspend = true;
                __try {
                    if (pending >= 0 && g_pendingRemovals[pending].wasEquipped)
                        restored = g_equipItemOrig(src, item);
                    if (!restored) restored = g_tryAddItemOrig(src, item, quantity);
                }
                __except (EXCEPTION_EXECUTE_HANDLER) { restored = false; }
                g_invVetoSuspend = sav;
            }
            if (restored && pendingStamp) erasePendingStamp(pendingStamp);
            // If we returned it to the source, report the destination add as handled
            // so the engine clears the cursor (item safe in source, nothing crossed).
            // If the source was unresolved, refuse (item stays on cursor) rather than
            // risk a duplicate.
            return restored ? true : false;
        }
    }
    bool saved = g_invVetoSuspend;
    InventoryOriginWitness origin; memset(&origin,0,sizeof(origin));
    if (!saved) captureInventoryOrigin(self,item,false,&origin);
    if (!saved) ++g_nativeItemCaptureDepth;
    g_invVetoSuspend = true; // one logical add may recurse into a carried bag
    bool ok = false;
    __try { ok = equip ? g_equipItemOrig(self,item) : g_tryAddItemOrig(self,item,quantity); }
    __finally {
        g_invVetoSuspend=saved;
        if (!saved) --g_nativeItemCaptureDepth;
    }
    if (ok) recordInventoryOrigin(self,item,equip?INVENTORY_ORIGIN_EQUIP:INVENTORY_ORIGIN_ADD,origin);
    if (ok && capture) {
        if (needsVerdict) {
            PendingVerdict& p = g_pendingVerdicts[g_pendingVerdictCount++];
            p.token = ++g_verdictSerial;
            memcpy(p.destination, edge.dst, sizeof(p.destination));
            memcpy(p.stringID, edge.item.stringID, sizeof(p.stringID));
            p.itemType = edge.item.itemType;
            p.bag = isContainerItemType(edge.item.itemType) ? item : 0;
            edge.verdictToken = p.token;
        }
        g_itemTransfers[g_itemTransferCount++] = edge;
    } else if (capture && edge.contentsSlot < 256) {
        g_transferContents[edge.contentsSlot].clear();
        g_transferContentsUsed[edge.contentsSlot] = false;
    }
    if (ok && !saved && pendingStamp) erasePendingStamp(pendingStamp);
    if (ok && capturePickup) {
        bool inInventory=false; void* physical=0; unsigned int actualOwner[5];
        if (readObjectHand(static_cast<RootObject*>(item),pickup.itemHand) &&
            (pickup.itemHand[3]!=0 || pickup.itemHand[4]!=0) &&
            readPhysicalItemLocation(pickup.itemHand,actualOwner,&inInventory,&physical) &&
            inInventory && physical==item &&
            memcmp(actualOwner,pickup.ownerHand,sizeof(actualOwner))==0) {
            if (capturePickup && g_publishItemDropEdges) g_dropEdges.push_back(pickup);
        }
    }
    return ok;
}

bool __fastcall tryAddItem_hook(Inventory* self, Item* item, int quantity) {
    return addItemWithCapture(self,item,quantity,false);
}

bool __fastcall equipItem_hook(Inventory* self, Item* item) {
    return addItemWithCapture(self,item,1,true);
}

// ---- Phase W1b: query-free ground-drop capture -----------------------------
// Detour Inventory::dropItem (the _NV_ twin: hooking the real body catches the
// virtual dispatch AND our own dropItemFromInventory / relocateWeaponToGround
// calls). Every drop records the grounded Item* + owner + description + position
// so the Replicator discovers town drops without the spatial sphere query. We
// call the original FIRST so the engine has already grounded + positioned the
// item when we read itemWorldPos. Same main-thread edge-queue pattern as the
// recruit/save detours (engine tick + plugin tick share the thread; no lock).
typedef void (__fastcall* DropItemFn)(Inventory* self, Item* it);
DropItemFn g_dropItemOrig = 0;

void __fastcall dropItem_hook(Inventory* self, Item* it) {
    if (!g_inventoryBookkeepingThread) {
        if (environmentPickupInventoryPending(self)) return;
        InventoryOriginWitness origin;
        captureInventoryOrigin(self,it,true,&origin);
        g_dropItemOrig(self,it);
        recordInventoryOrigin(self,it,INVENTORY_ORIGIN_DROP,origin);
        return;
    }
    if (!g_invVetoSuspend && (!inventoryCheckpointReady(self) ||
        transferVerdictPending(self, it))) return;
    const bool captureNative=!g_invVetoSuspend || g_nativeItemCaptureDepth!=0;
    // Suppress replica packet echoes, not proven native inventory provenance.
    InventoryOriginWitness origin;
    captureInventoryOrigin(self,it,true,&origin);
    const bool wasOnGround=captureNative && it && physicalItemIsOnGround(it);
    bool ownerKnown=false;
    ItemDropEdge e; memset(&e,0,sizeof(e));
    e.kind=1; e.physicalItem=it;
    __try {
        if (captureNative && self && self->owner)
            ownerKnown=readPhysicalInventoryRootOwner(self->owner,e.ownerHand);
        if (captureNative && it) {
            e.metadataValid=readPhysicalItemMetadata(it,&e.item,e.itemHand);
            memcpy(e.beforeItemHand,e.itemHand,sizeof(e.beforeItemHand));
            const int pending=pendingRemovalFor(it);
            if (pending>=0 && g_pendingRemovals[pending].hasItemHand) {
                const PendingRemoval& removed=g_pendingRemovals[pending];
                if (removed.sourceMetadataValid) {
                    if (!e.metadataValid) { e.item=removed.sourceItem; e.metadataValid=true; }
                    else {
                        e.item.equipped=removed.sourceItem.equipped;
                        e.item.slot=removed.sourceItem.slot;
                        e.item.section=removed.sourceItem.section;
                    }
                }
                if (removed.sourceRootKnown) {
                    memcpy(e.ownerHand,removed.sourceRoot,sizeof(e.ownerHand)); ownerKnown=true;
                }
            }
            if (e.metadataValid) {
                memcpy(e.stringID,e.item.stringID,sizeof(e.stringID));
                e.itemType=e.item.itemType; e.quantity=e.item.quantity; e.quality=e.item.quality;
            } else {
                GameData* gd=it->getGameData();
                if (gd) {
                    strncpy(e.stringID,gd->stringID.c_str(),sizeof(e.stringID)-1);
                    e.itemType=(unsigned int)gd->type;
                }
                int qty=it->quantity; if (qty<1) qty=1;
                e.quantity=(unsigned short)(qty>0xFFFF ? 0xFFFF : qty);
                e.quality=qualityBucketOf(it->quality);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { e.metadataValid=false; }
    unsigned __int64 before=g_pendingRemovalStamp;
    g_dropItemOrig(self, it);
    recordInventoryOrigin(self,it,INVENTORY_ORIGIN_DROP,origin);
    // Retire only this drop, not another player's item still held on the cursor.
    for (unsigned int i=0;i<g_pendingRemovalCount;)
        if (g_pendingRemovals[i].item==it ||
            (g_pendingRemovals[i].stamp>before && g_pendingRemovals[i].inventory==self))
            erasePendingRemoval(i);
        else ++i;
    if (!captureNative) return;
    __try {
        if (ownerKnown && !wasOnGround && it &&
            physicalItemIsOnGround(it) &&
            readObjectHand(static_cast<RootObject*>(it),e.itemHand) &&
            (e.itemHand[3]!=0 || e.itemHand[4]!=0)) {
            if (!g_publishItemDropEdges) return;
            float p[3] = { 0, 0, 0 };
            bool haveP = itemWorldPos(it, p) &&
                         !(p[0] == 0.0f && p[1] == 0.0f && p[2] == 0.0f);
            if (!haveP && self && self->owner) {
                // A town item often reports its transform as origin the frame it
                // grounds (the exact town-scan failure). Fall back to the dropping
                // character's feet so the peer proxy lands where the player is, not
                // at world (0,0,0) - which is off in the void and looks "missing".
                Ogre::Vector3 op = self->owner->getPosition();
                p[0] = op.x; p[1] = op.y; p[2] = op.z;
                haveP = !(p[0] == 0.0f && p[1] == 0.0f && p[2] == 0.0f);
            }
            if (haveP) { e.x = p[0]; e.y = p[1]; e.z = p[2]; }
            e.positionValid=haveP;
            g_dropEdges.push_back(e);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
bool hasPendingPhysicalGroundEdges() { return !g_dropEdges.empty(); }
bool physicalGroundMutationPending(const unsigned int ownerHand[5]) {
    for (std::deque<ItemDropEdge>::const_iterator it=g_dropEdges.begin();it!=g_dropEdges.end();++it)
        if (memcmp(it->ownerHand,ownerHand,sizeof(it->ownerHand))==0) return true;
    return false;
}

// AI-gating probe lever: PlayerInterface::recruit(Character*, bool) adds an NPC
// to the local player's squad (the "inhabit" path). A recruited body stops
// self-assigning town tasks (player chars idle until ordered) and obeys our
// drive, so we can mirror the host without replicating animation data.
typedef bool (__fastcall* RecruitFn)(PlayerInterface* self, Character* c, bool editor);
RecruitFn g_recruitFn = 0;

// Recruitment edge detour (protocol 23). PlayerInterface::recruit is the ONE
// engine path that turns a world NPC into a player-squad member (the dialog
// "join me" outcome and our own programmatic recruits both land here). The
// recruit RE-CONTAINERS the body - its hand changes (recruit_probe: container
// always changes; baked subjects keep their serial, runtime ones keep the
// whole tail) - so the peer can never resolve the NEW hand from its save. The
// detour captures the before/after hand pair of every SUCCESSFUL recruit into
// a small queue the Replicator drains once per tick into EVT_RECRUIT. Engine
// tick and plugin tick share the main thread, so the queue needs no lock.
std::vector<RecruitEdgeRec> g_recruitEdges;
RecruitFn g_recruitHookOrig = 0;
bool __fastcall recruit_hook(PlayerInterface* self, Character* c, bool editor) {
    unsigned int hb[5] = { 0, 0, 0, 0, 0 };
    bool haveBefore = false;
    __try {
        if (c) { readObjectHand(static_cast<RootObject*>(c), hb); haveBefore = true; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    bool ok = g_recruitHookOrig(self, c, editor);
    if (ok && haveBefore) {
        __try {
            RecruitEdgeRec e;
            memcpy(e.before, hb, sizeof(hb));
            memset(e.after, 0, sizeof(e.after));
            readObjectHand(static_cast<RootObject*>(c), e.after);
            if (g_recruitEdges.size() < 64) g_recruitEdges.push_back(e);
            char b[176];
            _snprintf(b, sizeof(b) - 1,
                      "[recruit] LOCAL before=%u,%u,%u,%u,%u after=%u,%u,%u,%u,%u",
                      e.before[0], e.before[1], e.before[2], e.before[3], e.before[4],
                      e.after[0], e.after[1], e.after[2], e.after[3], e.after[4]);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return ok;
}

// Squad-move edge detection (protocol 35). A squad-tab MOVE re-containers the
// body exactly like a recruit, but there is no single engine function to
// detour for the UI drag - so the roster is POLLED instead: the Character*
// pointer survives re-containering (the protocol-23 re-key evidence), so a
// pointer -> hand baseline diff catches every move flavor. Exits report the
// STORED hand with a zeroed after (never dereferencing the possibly-freed
// pointer); brand-new pointers just seed the baseline (recruit ENTRY is the
// protocol-23 detour's story - double-reporting it here would race the
// EVT_RECRUIT re-key on the peer).
std::map<Character*, SquadHandRec> g_squadRoster;
std::vector<SquadMoveEdge> g_squadMoveEdges;

// Programmatic squad-move levers (probe tier). PlayerInterface::getFaction
// feeds Character::setFaction(faction, targetPlatoon) - the header-documented
// re-platoon path; ActivePlatoon::addCharacterAt is the raw container insert
// fallback. Both non-fatal: unresolved -> lever returns -1 and the probe logs
// the gap.
typedef Faction* (__fastcall* PlayerFactionFn)(const PlayerInterface* self);
typedef void     (__fastcall* AddCharacterAtFn)(ActivePlatoon* self,
                                                RootObject* c, int index);
PlayerFactionFn  g_playerFactionFn = 0;
AddCharacterAtFn g_addCharacterAtFn = 0;

// Build-placement edge capture (protocol 27). A placed building is a RUNTIME
// object (host-only hand - the protocol-21 identity problem for structures), so
// the peer can never resolve it from its save; capture describes every local
// placement (template sid + landed transform + the placer's local hand as the
// wire key) into a small queue the Replicator drains once per tick into
// PKT_BUILD_PLACE. Engine tick and plugin tick share the main thread - no lock.
std::vector<BuildEdgeRec> g_buildEdges;

// Set from the plugin tick to the same worldLive it gates replication on, so
// capture is deaf during world load and world swaps (when the engine creates
// every building in the save) and awake only during live gameplay.
bool g_buildCaptureArmed = false;
void setBuildCaptureArmed(bool armed) { g_buildCaptureArmed = armed; }

// Creating ONE building can create more: a multi-storey commit nests a
// createBuilding per floor inside the outermost call. Only the outermost is the
// player's intent - the peer's engine performs the identical nesting when it
// mints, so capturing the inner ones too would mint them a second time.
int g_buildCaptureDepth = 0;
// Non-zero while WE are the ones creating (a peer-driven mint, or a probe
// placement that queues its own edge). Our top-level call already bypasses the
// hook via the trampoline, but the engine's NESTED calls re-enter it, and those
// are what echoed a minted building straight back to the placer.
int g_buildCaptureSuppress = 0;

// Describe a building that was just created locally. Reads the LANDED transform
// off the object itself rather than whatever was requested, so the peer aims at
// where the building really ended up. Caller holds SEH.
static void queueLocalBuildEdge(Building* b, int floorNum) {
    BuildEdgeRec e;
    memset(&e, 0, sizeof(e));
    RootObject* ro = static_cast<RootObject*>(b);
    GameData* gd = ro->getGameData();
    if (gd) {
        strncpy(e.sid, gd->stringID.c_str(), sizeof(e.sid) - 1);
        e.sid[sizeof(e.sid) - 1] = '\0';
    }
    // Every way capture can decline to stream gets its own line: a player who
    // built something the peer never saw must be diagnosable from one log.
    if (!readObjectHand(ro, e.hand)) {
        char nb[176];
        _snprintf(nb, sizeof(nb) - 1,
                  "[build] LOCAL-PLACE-NOHAND sid='%s' "
                  "(hand unreadable - no wire key, nothing can stream)",
                  e.sid);
        nb[sizeof(nb) - 1] = '\0'; coop::logLine(nb);
        return;
    }
    Ogre::Vector3 p = ro->getPosition();
    e.x = p.x; e.y = p.y; e.z = p.z;
    e.yaw = ro->getOrientation().getYaw().valueRadians();
    e.floorNum = floorNum;
    e.fromUi = 1;
    if (g_buildEdges.size() >= 32) {
        coop::logLine("[build] LOCAL-PLACE-DROP edge queue full (32) "
                      "- this placement will never stream");
        return;
    }
    g_buildEdges.push_back(e);
    char lb[240];
    _snprintf(lb, sizeof(lb) - 1,
              "[build] LOCAL-PLACE ui=1 sid='%s' hand=%u.%u.%u.%u.%u "
              "pos=%.1f,%.1f,%.1f yaw=%.2f floor=%d",
              e.sid, e.hand[0], e.hand[1], e.hand[2], e.hand[3], e.hand[4],
              e.x, e.y, e.z, e.yaw, e.floorNum);
    lb[sizeof(lb) - 1] = '\0'; coop::logLine(lb);
}

// RootObjectFactory::createBuilding is the choke point EVERY building creation
// passes through, which is why capture lives here: it needs no PreviewBuilding
// field offsets. The previous capture point (the placeFinalPreviewBuilding
// detour, reading PreviewBuilding::justBeenBuilt) read 0 for placements that
// visibly succeeded on screen, so every real player build was silently dropped
// and nothing ever streamed - see placeFinal_hook below.
// Provenance is observed before the unrelated local construction-site filters.
CreateBuildingFn g_createBldgOrig = 0;
Building* __fastcall createBuilding_hook(
    RootObjectFactory* self, GameData* data, Ogre::Vector3 position, TownBase* t,
    Faction* owner, Ogre::Quaternion rotation, FactoryCallbackInterface* cb,
    Layout* furnitureOf, Building* isDoorOf, GameSaveState* saveState,
    Building* isIndoorsOf, bool invisible, bool completed, bool isFoliage,
    int floorNumber, bool isOutsideFurniture) {
    ProceduralBedBirth birth=captureProceduralBedBirth(saveState);
#ifdef KENSHICOOP_HARNESS
    captureProceduralBedBirthSource(saveState,data,birth);
    birth.factoryReferenceMask=(cb!=0?1u:0u)|(isDoorOf!=0?2u:0u)|(furnitureOf!=0?4u:0u);
#endif
    ++g_buildCaptureDepth;
    Building* b = g_createBldgOrig(self, data, position, t, owner, rotation, cb,
                                   furnitureOf, isDoorOf, saveState, isIndoorsOf,
                                   invisible, completed, isFoliage, floorNumber,
                                   isOutsideFurniture);
    --g_buildCaptureDepth;
    recordProceduralBedBirth(b, birth, cb != 0 || isDoorOf != 0 || furnitureOf != 0);
    __try {
        // A player's build-mode commit is the creation that is a BRAND-NEW
        // VISIBLE construction site: buildings restored from the save carry a
        // saveState, finished structures arrive completed, and foliage and
        // invisible helpers are not things a peer places.
        if (!b || saveState || completed || invisible || isFoliage ||
            !g_buildCaptureArmed)
            return b;
        // Depth 0 here means the call we just ran was the OUTERMOST one, so
        // this is the commit itself and not a floor the engine nested inside
        // it. Suppression covers the creations we drive ourselves.
        if (g_buildCaptureDepth != 0 || g_buildCaptureSuppress) return b;
        queueLocalBuildEdge(b, floorNumber);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return b;
}

// Diagnostic ONLY - capture moved to createBuilding_hook. This still marks the
// player's build-mode commit in the log next to the edge the factory hook
// queued, and reports whether justBeenBuilt was readable, so the layout
// assumption that broke placement sync stays visible instead of being
// rediscovered later.
typedef void (__fastcall* PlaceFinalFn)(PreviewBuilding* self);
PlaceFinalFn g_placeFinalOrig = 0;
void __fastcall placeFinal_hook(PreviewBuilding* self) {
    g_placeFinalOrig(self);
    __try {
        if (!self) return;
        char b[112];
        _snprintf(b, sizeof(b) - 1, "[build] UI-COMMIT justBeenBuilt=%d",
                  self->justBeenBuilt ? 1 : 0);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Dismantle edge detour (protocol 28). Building::notifyConstructionDismantling
// is the engine's dismantle-complete notification (the counterpart of
// notifyConstructionComplete). Capturing the hand here catches the UI
// dismantle path; the probe's programmatic destroy queues its edge manually
// (GameWorld::destroy never passes through this notification). The Replicator
// drains the queue into PKT_BUILD_REMOVE and only acts on hands it PLACED -
// baked-building dismantles log but never stream.
std::vector<unsigned int> g_removeEdges; // flat, 5 u32 per edge
typedef void (__fastcall* DismantleFn)(Building* self);
DismantleFn g_dismantleOrig = 0;
static void pushRemoveEdge(const unsigned int h[5]) {
    if (g_removeEdges.size() >= 5 * 32) return;
    for (int i = 0; i < 5; ++i) g_removeEdges.push_back(h[i]);
}
void __fastcall dismantle_hook(Building* self) {
    unsigned int h[5] = { 0, 0, 0, 0, 0 };
    bool haveHand = false;
    __try {
        // Read the hand BEFORE the original runs: the notification may tear
        // the building down and the hand is unreadable afterwards.
        if (self) haveHand = readObjectHand(static_cast<RootObject*>(self), h);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    g_dismantleOrig(self);
    if (haveHand) {
        __try {
            pushRemoveEdge(h);
            char b[128];
            _snprintf(b, sizeof(b) - 1,
                      "[build] LOCAL-DISMANTLE hand=%u.%u.%u.%u.%u",
                      h[0], h[1], h[2], h[3], h[4]);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

// AI decision-layer detour. Character::periodicUpdate() is the per-character AI
// "think" tick that re-scores/re-assigns autonomous town tasks (and thus keeps
// overwriting whatever pose we set). Detouring it lets us SUSPEND just the
// decision layer for host-driven NPCs while CharBody::update (animation + action
// execution) keeps running - the body still animates, it just stops self-tasking.
// The suspended set is keyed by Character* and only ever touched on the main
// thread (the detour fires during the engine tick; the set is rebuilt after it).
typedef void (__fastcall* PeriodicUpdateFn)(Character* self);
PeriodicUpdateFn      g_periodicOrig = 0;
std::set<Character*>  g_aiSuspended;

// The detour never dereferences 'self' (it is only compared as a key), so a
// stale/odd pointer cannot fault here; no SEH frame needed.
void __fastcall periodicUpdate_hook(Character* self) {
    if (!g_aiSuspended.empty() &&
        g_aiSuspended.find(self) != g_aiSuspended.end()) {
        return; // decision layer suspended: host drives the task, AI stays quiet
    }
    g_periodicOrig(self);
}


// ---- Task-selection observation spike (KENSHICOOP_TASK_SPIKE) --------------
// The theoretical AI cut point (design chat 2026-07-18): CharBody::setCurrentAction
// is the ONE seam every task-SELECTION result (AI scorer OR player order) flows
// through before the body EXECUTES it - virtual vtable 0x18 / RVA 0x5C6740, wholly
// separate from the whole-brain Character::_NV_periodicUpdate we suspend today. If
// this passive detour fires, it proves the seam is hookable INDEPENDENTLY of the
// periodic-update hook (the open spike question) and that "which task won" is
// interceptable in isolation - the precondition for streaming selection instead of
// suppressing the brain wholesale. It changes NOTHING: it reads the incoming
// Tasker's (task key, subject, location) tuple and calls the original. Logging is
// globally throttled; off by default (log volume). Members are read raw (no engine
// calls) under SEH so a torn Tasker/CharBody can never fault the engine tick.
typedef bool (__fastcall* SetCurrentActionFn)(CharBody* self, Tasker* t);
SetCurrentActionFn g_setActionOrig    = 0;
bool               g_taskSelectSpike  = false;
unsigned long      g_taskSelectFires  = 0; // total detour fires (reachability proof)

bool __fastcall setCurrentAction_hook(CharBody* self, Tasker* t) {
    if (g_taskSelectSpike && self && t) {
        __try {
            ++g_taskSelectFires;
            Character* c   = self->character;                 // CharBody 0x18
            TaskData*  td  = t->taskData;                     // Tasker  0x70
            int        key = td ? (int)td->key : -1;          // TaskData 0x44
            hand       subj = t->subject;                     // Tasker  0x10
            Ogre::Vector3 loc = t->location;                  // Tasker  0x58
            char nm[40]; nm[0] = '\0';
            if (c) charName(c, nm, sizeof(nm));
            static unsigned long logTick = 0; // ~4 lines/s across all bodies
            unsigned long now = GetTickCount();
            if ((now - logTick) >= 250) {
                logTick = now;
                char b[192];
                _snprintf(b, sizeof(b) - 1,
                    "[spike] SELECT body='%s' task=%d subj=%u,%u loc=%.0f,%.0f,%.0f fires=%lu",
                    nm, key, subj.index, subj.serial,
                    loc.x, loc.y, loc.z, g_taskSelectFires);
                b[sizeof(b) - 1] = '\0';
                coop::logLine(b);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            // read fault: skip logging, still fall through to the original below
        }
    }
    return g_setActionOrig(self, t);
}

// Join-side damage guard. Character::hitByMeleeAttack is where a landed melee
// swing applies its Damages to the victim (wounds, blood loss, KO math). On the
// join, fights involving host-authoritative bodies are COSMETIC - intent
// replication makes the copies swing at each other so the fight renders, but the
// outcome (KO/death) arrives from the host as reliable events. Without this
// detour the cosmetic swings apply REAL local damage to the join's copies, and
// Kenshi's medical model is local-only (spikes 21-27: blood/limbs/bleed never
// cross the wire), so that damage silently diverges forever. For guarded victims
// we skip the engine's hit path entirely and report HIT_MISSED - no damage, no
// wound, no local KO; posture/outcome remain host-authoritative.
// Same safety shape as periodicUpdate_hook: 'self' is only compared as a key.
typedef HitMaterialType (__fastcall* HitByMeleeFn)(
    Character* self, CutDirection dir, Damages& damage, Character* who,
    CombatTechniqueData* attack, int comboID);
HitByMeleeFn          g_hitByMeleeOrig = 0;
std::set<Character*>  g_damageGuarded;
unsigned long         g_dmgGuardedHits = 0; // swings intercepted (conformance signal)
unsigned long         g_dmgPassedHits  = 0; // swings passed through to the engine

// Join-dealt authoritative damage report (protocol 45). When ON (join only), a
// suppressed swing BY a report-attacker (owned player squad) ON a guarded NPC
// copy accumulates the damage it would have dealt, keyed by the victim copy, for
// the replicator to forward to the host (which owns the real NPC's health).
struct ReportedDmg { float flesh; float blood; ReportedDmg() : flesh(0.0f), blood(0.0f) {} };
std::map<Character*, ReportedDmg> g_reportedDmg;
std::set<Character*>              g_reportAttackers;
bool                              g_combatReport = false;

HitMaterialType __fastcall hitByMelee_hook(Character* self, CutDirection dir,
                                           Damages& damage, Character* who,
                                           CombatTechniqueData* attack, int comboID) {
    bool guarded = !g_damageGuarded.empty() &&
        g_damageGuarded.find(self) != g_damageGuarded.end();
    bool whoOurs = who && !g_reportAttackers.empty() &&
        g_reportAttackers.find(who) != g_reportAttackers.end();
    bool selfOurs = self && !g_reportAttackers.empty() &&
        g_reportAttackers.find(self) != g_reportAttackers.end();
    float tot = damage.total();
    // Split dealt vs received: join's squad is g_reportAttackers.
    //   guard=1 whoOurs=1  -> join DEALT (victim is a driven/guarded copy)
    //   guard=0 selfOurs=1 -> join RECEIVED (orig will run on our body)
    //   guard=1 selfOurs=1 -> should not happen (we do not guard our own)
    if (guarded || whoOurs || selfOurs) {
        char sn[48], an[48];
        charName(self, sn, sizeof(sn));
        charName(who, an, sizeof(an));
        char b[280];
        _snprintf(b, sizeof(b) - 1,
                  "[dmg] HIT guard=%d dealt=%d recv=%d total=%.2f "
                  "cut=%.1f blunt=%.1f pierce=%.1f stun=%.1f "
                  "self='%s' who='%s'",
                  guarded ? 1 : 0, (guarded && whoOurs) ? 1 : 0,
                  (!guarded && selfOurs) ? 1 : 0, tot,
                  damage.cut, damage.blunt, damage.pierce, damage.extraStun,
                  sn, an);
        b[sizeof(b) - 1] = '\0';
        coop::logLine(b);
    }
    if (guarded) {
        ++g_dmgGuardedHits;
        // Report path (join): the local swing never lands here, but if a player-
        // squad attacker dealt it, accumulate so the host wounds the real NPC.
        // flesh ~ solid impact (cut+blunt+pierce+stun); blood ~ bleeding sources
        // (cut+pierce, plus the bleed multiplier). Absolute deltas, host-applied.
        if (g_combatReport) {
            ReportedDmg& rd = g_reportedDmg[self];
            rd.flesh += damage.cut + damage.blunt + damage.pierce + damage.extraStun;
            rd.blood += (damage.cut + damage.pierce) * 0.5f + damage.bleedMult;
        }
        // HIT_FLESH so the join sees a landed swing (no floating MISS) while
        // skipping the engine hit path — blood/KO still come from the host.
        float amt = tot;
        if (amt < 0.05f)
            amt = damage.cut + damage.blunt + damage.pierce + damage.extraStun;
        spawnDamageFloater(self, amt);
        return HIT_FLESH;
    }
    ++g_dmgPassedHits;
    return g_hitByMeleeOrig(self, dir, damage, who, attack, comboID);
}

// Test-scene spawning. createRandomCharacter / createBuilding take Vector3 (and
// Quaternion) BY VALUE; declaring the typedef with the exact by-value signature
// lets the compiler emit the correct x64 ABI (large structs passed by hidden
// reference), mirroring the legacy monolith's proven spawn typedef.
typedef RootObject* (__fastcall* CreateCharFn)(
    RootObjectFactory* self, Faction* faction, Ogre::Vector3 position,
    RootObjectContainer* owner, GameData* characterTemplate, Building* home, float age);
typedef Building* (__fastcall* CreateBuildingFn)(
    RootObjectFactory* self, GameData* data, Ogre::Vector3 position, TownBase* t,
    Faction* owner, Ogre::Quaternion rotation, FactoryCallbackInterface* cb,
    Layout* furnitureOf, Building* isDoorOf, GameSaveState* saveState,
    Building* isIndoorsOf, bool invisible, bool completed, bool isFoliage,
    int floorNumber, bool isOutsideFurniture);
// Terrain height under an x/z. createBuilding treats position.y as an offset
// ABOVE this, so a peer minting the placer's absolute Y must subtract it.
// Static (not a member), so it resolves and calls like a plain function.
typedef float (*TerrainHeightFn)(float x, float z);
typedef void (__fastcall* GetDataOfTypeFn)(
    GameDataContainer* self, lektor<GameData*>* list, itemType type);
// RootObjectFactory::create - the GENERIC "spawn any RootObject into the world at a
// position" path (createBuilding/createRandomCharacter are specialized wrappers). Used
// (Phase W1) to spawn a JOIN-side ground-item proxy from an item template at a world
// position. Same by-value Vector3/Quaternion ABI as createBuilding (large structs go by
// hidden reference). Returns the spawned object as RootObjectBase* (== the Item address).
typedef RootObjectBase* (__fastcall* CreateObjFn)(
    RootObjectFactory* self, GameData* data, Ogre::Vector3 position,
    bool isFromActiveLevelMod, Faction* owner, Ogre::Quaternion rotation,
    FactoryCallbackInterface* cb, RootObjectContainer* certainContainer,
    GameSaveState* state, bool invisible, Building* homeBuilding, float age);
// GameWorld::destroy(RootObject*, justUnloaded, debugInfo) - engine removal of a dynamic
// object (overloaded, so resolve via an explicit member-pointer cast). justUnloaded=false
// = true destruction. Used to CULL a join-side world-item proxy on despawn. After this
// the pointer is DEAD.
typedef bool (__fastcall* DestroyObjFn)(
    GameWorld* self, RootObject* obj, bool justUnloaded, const char* debugInfo);
// RootObjectFactory::createItem (NON-virtual; resolve via GetRealAddress like
// createBuilding). The `const hand&` argument is passed by reference == a pointer.
typedef Item* (__fastcall* CreateItemFn)(
    RootObjectFactory* self, GameData* gd, const hand* handle, GameData* weaponMesh,
    GameData* matData, int levelOverride, Faction* flagUniform);
// Inventory::equipItem (NON-virtual) - move a loose item into its equipment slot.
typedef bool (__fastcall* EquipItemFn)(Inventory* self, Item* item);
// Inventory::getAllSections (NON-virtual): the canonical list of EVERY inventory
// section. Worn gear lives in the equip SECTIONS (one per slot: each weapon, each
// armour piece, belt, backpack, ...), NOT in the loose _allItems list. Walking all
// sections and keeping the ones flagged isAnEquippedItemSection captures every
// equippable slot uniformly - the old per-getter approach (getEquippedArmour/
// getEquippedWeapons) silently missed slots such as the weapon holster.
typedef lektor<InventorySection*>* (__fastcall* GetAllSectionsFn)(Inventory* self);
// Inventory::getPrimaryWeapon / getSecondaryWeapon (NON-virtual): worn weapons do NOT
// live in any getAllSections() section - the engine keeps them in these dedicated
// accessors. We must read them explicitly to capture equipped weapons. Weapon derives
// from Item via a single-inheritance chain (InventoryItemBase->Item->Gear->Weapon), so
// a Weapon* is numerically an Item* and can be used wherever an Item* is expected.
typedef Item* (__fastcall* GetWeaponFn)(Inventory* self);
// Inventory::getInventoryGUI (NON-virtual): the OPEN loot/inventory window for this
// inventory, or null when no panel has it. This is the only reliable way to ask
// "is a GUI holding pointers into this container right now" - and it has to be
// asked, because removeItemAutoDestroy frees an Item the open window still lists
// in its InventoryIcon set. The engine never revalidates those icons, so the next
// GUI repaint dereferences the freed stack on the RENDER thread, where no __except
// of ours is on the stack (host run 20:21:48: three first-chance READs of -1 inside
// our capture, swallowed, then a fatal READ of -1 at kenshi_x64.exe+0x74898f).
typedef InventoryGUI* (__fastcall* GetInvGuiFn)(Inventory* self);
// Protocol 21 runtime-spawn proxies: FactionManager::getFactionByStringID gives
// the join a LIVE Faction* from the wire's faction stringID; Faction::getData
// gives the host that stringID off a runtime spawn's live faction (both
// non-virtual, so resolved like every other engine call).
typedef Faction*  (__fastcall* FacBySidFn)(FactionManager* self, const std::string* sid);
typedef GameData* (__fastcall* FacGetDataFn)(const Faction* self);
// Protocol 24 faction-relation sync: read/write the relation table between the
// player faction and world factions. All non-virtual (or called via their _NV_
// RVA), resolved like every other engine call. setRelation writes the raw
// relation float on ONE side's table; isEnemy/isAlly are the derived flags the
// AI actually consults.
typedef float (__fastcall* RelGetFn)(FactionRelations* self, Faction* p);
typedef void  (__fastcall* RelSetFn)(FactionRelations* self, Faction* who, float setTo);
typedef bool  (__fastcall* RelBoolFn)(FactionRelations* self, Faction* c);

CreateCharFn     g_createCharFn   = 0;
CreateBuildingFn g_createBldgFn   = 0;
TerrainHeightFn  g_terrainHeightFn = 0;
CreateObjFn      g_createObjFn    = 0; // Phase W1 world-item proxy spawn
DestroyObjFn     g_destroyObjFn   = 0; // Phase W1 world-item proxy cull
GetDataOfTypeFn  g_getDataOfTypeFn = 0;
CreateItemFn     g_createItemFn   = 0;
EquipItemFn      g_equipItemFn    = 0;
GetAllSectionsFn g_getSectionsFn  = 0;
GetInvGuiFn      g_getInvGuiFn    = 0; // open-window probe (loot-GUI UAF guard)
InvGuiRefreshFn  g_invGuiRefreshFn = 0; // rebuild an open panel's icons
GetWeaponFn      g_getPrimaryWeaponFn   = 0;
GetWeaponFn      g_getSecondaryWeaponFn = 0;
FacBySidFn       g_facBySidFn     = 0; // protocol 21 proxy spawn (join)
FacGetDataFn     g_facGetDataFn   = 0; // protocol 21 describe (host)
RelGetFn         g_relGetFn       = 0; // protocol 24 relation read
RelSetFn         g_relSetFn       = 0; // protocol 24 relation write
RelBoolFn        g_relIsEnemyFn   = 0; // protocol 24 derived hostility flag
RelBoolFn        g_relIsAllyFn    = 0; // protocol 24 derived alliance flag

// The faction's GameData stringID - the save-stable cross-client identity
// (protocol 21 already round-trips it for proxy spawns). "" when unreadable.
void facSidOf(Faction* f, char* out, unsigned int outLen) {
    if (!out || outLen == 0) return;
    out[0] = '\0';
    if (!f || !g_facGetDataFn) return;
    __try {
        GameData* gd = g_facGetDataFn(f);
        if (gd) {
            strncpy(out, gd->stringID.c_str(), outLen - 1);
            out[outLen - 1] = '\0';
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = '\0'; }
}

// Faction-relation mutation detours (protocol 24). FactionRelations::
// affectRelations is the engine's own relation-change path and has TWO
// overloads: the EVENT one (cause enum -> computed amount) and the raw AMOUNT
// one (dialog effects, direct adjustments). Both are detoured: each fires a
// "[fac] AFFECT-EV/AMT" log line (cause-attribution evidence) and records a
// delta the Replicator can drain (the join forwards its local mutations to
// the host, the treatments pattern). If one overload calls the other
// internally the log exposes the call graph - the forwarder dedupes by only
// draining what the sync layer decides to forward.
std::vector<FactionDeltaRec> g_facDeltas;
typedef void (__fastcall* AffectRelEvFn)(FactionRelations* self, Faction* p, int e, float mult);
typedef void (__fastcall* AffectRelAmtFn)(FactionRelations* self, Faction* p, float amount, float mult);
AffectRelEvFn  g_affectEvOrig  = 0;
AffectRelAmtFn g_affectAmtOrig = 0;

// Per-pair log debounce (2026-07-11 field session: an NPC-vs-NPC wildlife war
// on the join fired 1,840 AFFECT lines in minutes - two factions re-asserting
// an already-clamped relation every engine tick). The DELTA RECORDING is
// untouched (the sync layer drains g_facDeltas); only the log line is gated:
// each (me, whom) pair logs at most once per 5 s, with the skipped count
// carried into the next emitted line. POD-only (SEH legal), oldest-slot reuse.
FacLogGate g_facLogGates[16];

void recordFactionDelta(FactionRelations* self, Faction* p, int isEvent,
                        int ev, float amount, float mult) {
    __try {
        FactionDeltaRec r;
        memset(&r, 0, sizeof(r));
        facSidOf(self ? self->me : 0, r.meSid, sizeof(r.meSid));
        facSidOf(p, r.whomSid, sizeof(r.whomSid));
        r.isEvent = isEvent; r.ev = ev; r.amount = amount; r.mult = mult;
        r.after = -999.0f;
        if (self && p && g_relGetFn) r.after = g_relGetFn(self, p);
        if (g_facDeltas.size() < 64) g_facDeltas.push_back(r);
        unsigned long now = GetTickCount();
        FacLogGate* gate = 0;
        FacLogGate* oldest = &g_facLogGates[0];
        for (int gi = 0; gi < 16; ++gi) {
            FacLogGate* g = &g_facLogGates[gi];
            if (g->lastMs != 0 && strcmp(g->meSid, r.meSid) == 0 &&
                strcmp(g->whomSid, r.whomSid) == 0) { gate = g; break; }
            if (g->lastMs < oldest->lastMs) oldest = g;
        }
        if (!gate) {
            gate = oldest;
            strncpy(gate->meSid, r.meSid, sizeof(gate->meSid) - 1);
            gate->meSid[sizeof(gate->meSid) - 1] = '\0';
            strncpy(gate->whomSid, r.whomSid, sizeof(gate->whomSid) - 1);
            gate->whomSid[sizeof(gate->whomSid) - 1] = '\0';
            gate->lastMs = 0; gate->skipped = 0;
        }
        if (gate->lastMs != 0 && (now - gate->lastMs) < 5000) {
            ++gate->skipped;
            return;
        }
        gate->lastMs = now ? now : 1;
        char b[224];
        if (isEvent) {
            _snprintf(b, sizeof(b) - 1,
                      "[fac] AFFECT-EV me='%s' whom='%s' event=%d mult=%.3f after=%.2f skipped=%lu",
                      r.meSid, r.whomSid, ev, mult, r.after, gate->skipped);
        } else {
            _snprintf(b, sizeof(b) - 1,
                      "[fac] AFFECT-AMT me='%s' whom='%s' amount=%.3f mult=%.3f after=%.2f skipped=%lu",
                      r.meSid, r.whomSid, amount, mult, r.after, gate->skipped);
        }
        gate->skipped = 0;
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void __fastcall affectRelEv_hook(FactionRelations* self, Faction* p, int e, float mult) {
    g_affectEvOrig(self, p, e, mult);
    recordFactionDelta(self, p, 1, e, 0.0f, mult);
}

void __fastcall affectRelAmt_hook(FactionRelations* self, Faction* p, float amount, float mult) {
    g_affectAmtOrig(self, p, amount, mult);
    recordFactionDelta(self, p, 0, 0, amount, mult);
}

// Honest pose oracle. getPositionBip01 is non-virtual (no vtable), so it must be
// resolved + called through a pointer (returns Ogre::Vector3 BY VALUE). isIdle /
// isCrouched are non-virtual bool reads on CharBody.
//
// CRITICAL ABI: for an MSVC x64 MEMBER function returning a struct by value, the
// `this` pointer stays in RCX and the hidden return-buffer pointer is passed in
// RDX (this-first, NOT retbuf-first as for free functions). So we must model it as
// `Vector3* fn(Character* this, Vector3* retbuf)` and call fn(c, &out) - declaring
// it `Vector3 fn(Character*)` makes the compiler put the retbuf in RCX and `this`
// in RDX, which writes through the wrong pointer and FAULTS.
typedef Ogre::Vector3* (__fastcall* GetBip01Fn)(Character* self, Ogre::Vector3* ret);
typedef bool           (__fastcall* CharBodyBoolFn)(const void* self);
// getBoneWorldPosition(const std::string&) - animated skeleton bone in WORLD space
// (this is the one that actually drops when seated). Same member-struct-return ABI
// (this=RCX, retbuf=RDX) plus the string-by-pointer arg in R8.
typedef Ogre::Vector3* (__fastcall* GetBoneWorldPosFn)(Character* self, Ogre::Vector3* ret,
                                                       const std::string* name);

GetBip01Fn       g_getBip01Fn      = 0;
GetBoneWorldPosFn g_getBoneWorldFn = 0;
CharBodyBoolFn   g_isIdleFn        = 0;
CharBodyBoolFn   g_isCrouchedFn    = 0;
// Body-state reads (Stage 2): direct non-virtual bool getters on Character, same
// thiscall ABI as the CharBody getters (this=RCX, returns bool), so we reuse the
// CharBodyBoolFn type and pass the Character* as self.
CharBodyBoolFn   g_isDownFn        = 0;
CharBodyBoolFn   g_isRagdollFn     = 0;
CharBodyBoolFn   g_isDeadCharFn    = 0;
CharBodyBoolFn   g_isCrawlFn       = 0;
// Carried-body sync (protocol 18): Character::isBeingCarried, same bare bool
// getter ABI as the body-state reads above.
CharBodyBoolFn   g_isBeingCarriedFn = 0;

// Combat reads (L5 probe, Phase 3c). getAttackTarget returns a `hand` BY VALUE, so
// it uses the same member-struct-return ABI as getBoneWorldPosition: this=RCX,
// hidden return-buffer pointer=RDX (model it as `hand* fn(Character*, hand*)`).
// isInCombatMode(melee, ranged) takes two bools; the remaining flags are bare bool
// getters that reuse CharBodyBoolFn (this=RCX, returns bool).
typedef hand* (__fastcall* GetAttackTargetFn)(Character* self, hand* ret);
typedef bool  (__fastcall* InCombatModeFn)(Character* self, bool melee, bool ranged);
typedef CombatClass* (__fastcall* GetCombatClassFn)(Character* self);
GetAttackTargetFn g_getAttackTargetFn = 0;
InCombatModeFn    g_inCombatModeFn    = 0;
GetCombatClassFn  g_getCombatClassFn  = 0;
AttackTargetFn    g_attackTargetFn    = 0;
CharBodyBoolFn    g_inRangedModeFn    = 0;
CharBodyBoolFn    g_underMeleeFn      = 0;
CharBodyBoolFn    g_fleeingFn         = 0;

lektor<GameData*> g_dataScratch; // reused seat-template scan buffer (main thread)

// One reused scratch buffer for the interest query (main thread only).
lektor<RootObject*> g_npcQuery;

// ---- Phase 5d: owned capability registry ----------------------------------
// Per-capability availability, folded from the CapRow table at the END of
// resolve(). Fail-closed: all false until g_capsEvaluated flips, so capAvailable
// reports "off" for the whole window before resolution has actually happened.
static bool g_capAvail[CAP_COUNT] = { false };
static bool g_capsEvaluated = false;

bool capAvailable(Capability c) {
    if (!g_capsEvaluated || c < 0 || c >= CAP_COUNT) return false;
    return g_capAvail[c];
}

void resolve() {
    g_getFn  = (SaveMgrGetFn)KenshiLib::GetRealAddress(&SaveManager::getSingleton);
    g_loadFn = (SaveMgrLoadNameFn)KenshiLib::GetRealAddress(
        static_cast<void (SaveManager::*)(const std::string&)>(&SaveManager::load));
    g_saveFn = (SaveMgrSaveNameFn)KenshiLib::GetRealAddress(&SaveManager::save);
    g_saveMgrExecFn = (SaveMgrExecFn)KenshiLib::GetRealAddress(&SaveManager::execute);
#ifdef KENSHICOOP_HARNESS
    g_saveFileSystemGet=(FileSystemGetFn)KenshiLib::GetRealAddress(&SaveFileSystem::getSingleton);
#endif
    // Protocol 31: locate the active save on disk (spike 39 RVAs, runtime-
    // validated by save_probe). Non-fatal: saveInfo falls back to the
    // %LOCALAPPDATA%\kenshi\save convention the harness already assumes.
    g_saveMgrCurGameFn = (SaveMgrStrFn)KenshiLib::GetRealAddress(&SaveManager::getCurrentGame);
    g_saveMgrPathFn    = (SaveMgrStrFn)KenshiLib::GetRealAddress(&SaveManager::getSavePath);
    // Entity resolve path: hand->Character lookup and the 5-arg hand ctor
    // (overloaded, so disambiguate via an explicit member-pointer cast).
    g_handGetCharFn = (HandGetCharFn)KenshiLib::GetRealAddress(&hand::getCharacter);
    g_handCtorFn = (HandCtorFn)KenshiLib::GetRealAddress(
        static_cast<hand* (hand::*)(unsigned int, unsigned int, itemType,
                                    unsigned int, unsigned int)>(&hand::_CONSTRUCTOR));
    g_charSetDestFn = (CharSetDestFn)KenshiLib::GetRealAddress(
        static_cast<void (Character::*)(const Ogre::Vector3&, bool)>(
            &Character::setDestination));

    // Stage 4 NPC replication. Non-fatal: if unresolved, NPC streaming/quieting
    // is simply skipped (squad sync still works).
    g_getCharsFn = (GetCharsInSphereFn)KenshiLib::GetRealAddress(
        &GameWorld::getCharactersWithinSphere);
    g_getObjsFn = (GetObjsInSphereFn)KenshiLib::GetRealAddress(
        &GameWorld::getObjectsWithinSphere);
    g_clearGoalsFn = (ClearGoalsFn)KenshiLib::GetRealAddress(&Character::clearAllAIGoals);
    g_removeUpdateFn = (UpdateListFn)KenshiLib::GetRealAddress(&GameWorld::removeFromUpdateListMain);
    g_addUpdateFn    = (UpdateListFn)KenshiLib::GetRealAddress(&GameWorld::addToUpdateListMain);
    // Stage 5 pose reproduction. Non-fatal: if unresolved, rest NPCs idle-park.
    g_taskerKeyFn = (TaskerKeyFn)KenshiLib::GetRealAddress(&Tasker::key);
    g_taskerDescFn = (TaskerDescFn)KenshiLib::GetRealAddress(&Tasker::getDescription);
    g_handGetRootFn = (HandGetRootFn)KenshiLib::GetRealAddress(&hand::getRootObject);
    g_setActionFn = (SetActionFn)KenshiLib::GetRealAddress(
        static_cast<bool (CharBody::*)(TaskType, RootObject*)>(
            &CharBody::_NV_setCurrentAction));
    g_addGoalFn = (AddGoalFn)KenshiLib::GetRealAddress(&Character::addGoal);
    g_addOrderFn = (AddOrderFn)KenshiLib::GetRealAddress(&Character::addOrder);
    g_addJobFn   = (AddJobFn)KenshiLib::GetRealAddress(&Character::addJob);
    g_separateSquadFn = (SeparateSquadFn)KenshiLib::GetRealAddress(
        &Character::separateIntoMyOwnSquad);
    g_endActionFn = (EndActionFn)KenshiLib::GetRealAddress(&CharBody::endAction);
    g_ragdollModeFn = (RagdollModeFn)KenshiLib::GetRealAddress(&Character::ragdollMode);
    // Protocol 53: re-create a driven crawler's physics side. The engine DESTROYS
    // the movement controller's HavokCharacter when a body collapses and re-creates
    // it when the body recovers - measured on the owner, which reports hk=0 for
    // exactly the 5 samples it spent in PS_KO and hk=1 for the 120 after. A driven
    // copy is AI-suspended, so its recovery never runs: it keeps hk=0 forever, and
    // since the MODEL follows the physics character while getPosition follows
    // CharMovement::pos, the mesh stays where the body collapsed while the nametag
    // walks away with the stream.
    g_moveRestoreFn = (MoveRestoreFn)KenshiLib::GetRealAddress(&CharMovement::restore);
    g_knockoutFn      = (MedFloatFn)KenshiLib::GetRealAddress(&MedicalSystem::knockout);
    g_knockoutForceFn = (MedFloatFn)KenshiLib::GetRealAddress(&MedicalSystem::knockoutForceTimer);

    // Limb-loss replication (protocol 16; non-fatal: unresolved -> limb sync off).
    g_medAmputateFn  = (MedAmputateFn)KenshiLib::GetRealAddress(&MedicalSystem::amputate);
    g_medCrushLimbFn = (MedCrushLimbFn)KenshiLib::GetRealAddress(&MedicalSystem::crushLimb);
    g_medSetRobotLimbFn = (MedSetRobotLimbFn)KenshiLib::GetRealAddress(
        &MedicalSystem::setRobotLimbItem);
    g_medGetLimbStateFn = (MedGetLimbStateFn)KenshiLib::GetRealAddress(
        &MedicalSystem::getLimbState);
    // Character stats sync (protocol 17; non-fatal: unresolved -> stats sync off).
    g_statsGetRefFn = (StatsGetRefFn)KenshiLib::GetRealAddress(&CharStats::getStatRef);
    g_statsRecalcFn = (StatsRecalcFn)KenshiLib::GetRealAddress(&CharStats::_NV_periodicUpdate);
    // Carried-body sync (protocol 18; non-fatal: unresolved -> carry sync off).
    g_pickupObjectFn = (PickupObjectFn)KenshiLib::GetRealAddress(&Character::pickupObject);
    g_dropCarriedFn  = (DropCarriedFn)KenshiLib::GetRealAddress(&Character::dropCarriedObject);
    g_isBeingCarriedFn = (CharBodyBoolFn)KenshiLib::GetRealAddress(&Character::isBeingCarried);
    // Furniture occupancy (protocol 19; non-fatal: unresolved -> occupancy sync off).
    g_setBedModeFn    = (SetFurnModeFn)KenshiLib::GetRealAddress(&Character::setBedMode);
    g_setPrisonModeFn = (SetFurnModeFn)KenshiLib::GetRealAddress(&Character::setPrisonMode);
    // Chained/pole prisoner (protocol 41; non-fatal: unresolved -> chain sync off).
    g_setChainedModeFn = (SetChainedModeFn)KenshiLib::GetRealAddress(&Character::setChainedMode);
    // Phase 6 shackle read lever (non-fatal: unresolved -> readShackle reports
    // only Character::isChained, no shackle-item/lock discrimination).
    g_getShacklesFn = (GetShacklesFn)KenshiLib::GetRealAddress(&Character::getChainedModeShackles);
    // Lockpick chance read (non-fatal: unresolved -> readShackle reports
    // lockpickChance < 0, i.e. "not measured" rather than "zero chance").
    g_getLockpickChanceFn =
        (GetLockpickChanceFn)KenshiLib::GetRealAddress(&Character::getLockpickChance);
    // Jail-probe slave-state read (non-fatal: unresolved -> readSlaveState = -1).
    g_isSlaveFn = (IsSlaveFn)KenshiLib::GetRealAddress(&Character::isSlave);
    // Stealth sync (protocol 20; non-fatal: unresolved -> stealth sync off).
    g_setStealthModeFn = (SetStealthModeFn)KenshiLib::GetRealAddress(&Character::setStealthMode);
    g_notifySeeSneakFn = (NotifySeeSneakFn)KenshiLib::GetRealAddress(&Character::notifyICanSeeYouSneaking);
    // Camera-anchored interest (spike 35; non-fatal: unresolved -> camera
    // anchor off, interest falls back to squad-tab leaders only).
    g_camGetCenterFn = (CamGetCenterFn)KenshiLib::GetRealAddress(&CameraClass::getCenter);
    g_camIsInitFn    = (CamIsInitFn)KenshiLib::GetRealAddress(&CameraClass::isInitialised);
    // Camera placement (non-fatal: unresolved -> cameraFocusOn no-ops and a
    // scenario simply runs with the camera wherever the save left it).
    g_camFocusFn =
        (CamFocusFn)KenshiLib::GetRealAddress(&CameraClass::focusCameraOnObject);
    // Consensus game-speed sync (non-fatal: unresolved -> speed sync off).
    g_setGameSpeedFn = (SetGameSpeedFn)KenshiLib::GetRealAddress(&GameWorld::setGameSpeed);
    g_userPauseFn    = (UserPauseFn)KenshiLib::GetRealAddress(&GameWorld::userPause);    g_togglePauseFn = (UserPauseFn)KenshiLib::GetRealAddress(&GameWorld::togglePause);
    g_setFrameSpeedMultFn =
        (SetFrameSpeedMultFn)KenshiLib::GetRealAddress(&GameWorld::setFrameSpeedMultiplier);
    // Door/gate state (protocol 26; non-fatal: unresolved -> door sync off).
    g_doorIsOpenFn     = (DoorBoolFn)KenshiLib::GetRealAddress(&DoorStuff::isOpen);
    g_doorIsLockedFn   = (DoorBoolFn)KenshiLib::GetRealAddress(&DoorStuff::isLocked);
    g_doorOpenFn       = (DoorActFn)KenshiLib::GetRealAddress(&DoorStuff::openDoor);
    g_doorCloseFn      = (DoorActFn)KenshiLib::GetRealAddress(&DoorStuff::closeDoor);
    g_doorForceOpenFn  = (DoorActFn)KenshiLib::GetRealAddress(&DoorStuff::_forceDoorOpenUT);
    g_doorForceCloseFn = (DoorActFn)KenshiLib::GetRealAddress(&DoorStuff::_forceDoorClosedUT);
    g_doorLockFn       = (DoorVoidFn)KenshiLib::GetRealAddress(&DoorStuff::lockDoor);
    g_doorUnlockFn     = (DoorVoidFn)KenshiLib::GetRealAddress(&DoorStuff::unlockDoor);
    // Construction progress (protocol 27; non-fatal: unresolved -> build sync off).
    g_buildSetProgFn = (BuildProgFn)KenshiLib::GetRealAddress(
        &Building::_NV_setConstructionProgress);
    g_buildAddProgFn = (BuildProgFn)KenshiLib::GetRealAddress(
        &Building::_NV_addConstructionProgress);
    g_buildNotifyDoneFn = (BuildDoneFn)KenshiLib::GetRealAddress(
        &Building::_NV_notifyConstructionComplete);
    // Production machine levers (protocol 33; non-fatal: unresolved -> prod sync off).
    g_machPowerFn        = (MachPowerSetFn)KenshiLib::GetRealAddress(
        &UseableStuff::_NV_switchPowerOn);
    g_machPowerOutBaseFn = (MachPowerOutFn)KenshiLib::GetRealAddress(
        &UseableStuff::_NV_getPowerOutput);
    g_machPowerOutGenFn  = (MachPowerOutFn)KenshiLib::GetRealAddress(
        &GeneratorBuilding::_NV_getPowerOutput);
    g_machIsGenFn        = (MachIsGenFn)KenshiLib::GetRealAddress(
        &UseableStuff::isGenerator);
    g_machSetProdItemFn  = (MachSetProdItemFn)KenshiLib::GetRealAddress(
        &ProductionBuilding::_NV_setProductionItem);
    g_machTechLvlFn      = (MachTechLvlFn)KenshiLib::GetRealAddress(
        &ResearchBuilding::_NV_getTechLevel);
    g_machOperateProdFn  = (MachOperateFn)KenshiLib::GetRealAddress(
        &ProductionBuilding::_NV_operate);
    g_machOperateCraftFn = (MachOperateFn)KenshiLib::GetRealAddress(
        &CraftingBuilding::_NV_operate);
    g_machOperateFarmFn  = (MachOperateFn)KenshiLib::GetRealAddress(
        &FarmBuilding::_NV_operate);
    g_machOperateResearchFn = (MachOperateFn)KenshiLib::GetRealAddress(
        &ResearchBuilding::_NV_operate);
    g_machProdDataBaseFn  = (MachProdItemDataFn)KenshiLib::GetRealAddress(
        &StorageBuilding::_NV_getProductionItemData);
    g_machProdDataCraftFn = (MachProdItemDataFn)KenshiLib::GetRealAddress(
        &CraftingBuilding::_NV_getProductionItemData);
    // Game-clock reads (protocol 25; non-fatal: unresolved -> time sync off).
    g_getTimeHoursFn = (GetTimeHoursFn)KenshiLib::GetRealAddress(
        &GameWorld::getTimeStamp_inGameHours);
    g_getHourLenFn = (GetHourLenFn)KenshiLib::GetRealAddress(
        &GameWorld::getLengthOfHourInRealSeconds);
    // AI-gating probe lever (non-fatal: only used when the probe is enabled).
    g_recruitFn = (RecruitFn)KenshiLib::GetRealAddress(
        static_cast<bool (PlayerInterface::*)(Character*, bool)>(&PlayerInterface::recruit));

    // Squad-move probe levers (protocol 35; non-fatal: unresolved -> the
    // probeMoveSquadMember lever returns -1 and squad_probe logs the gap).
    g_playerFactionFn = (PlayerFactionFn)KenshiLib::GetRealAddress(
        &PlayerInterface::getFaction);
    g_addCharacterAtFn = (AddCharacterAtFn)KenshiLib::GetRealAddress(
        &ActivePlatoon::addCharacterAt);

    // Money + vendor trading (protocol 22 groundwork; non-fatal: unresolved ->
    // wallet reads return -1 and the shop_probe logs the gap).
    g_getPlatoonFn  = (GetPlatoonFn)KenshiLib::GetRealAddress(&Character::getPlatoon);
    g_ownGetMoneyFn = (OwnGetMoneyFn)KenshiLib::GetRealAddress(&Ownerships::getMoney);
    g_ownSetMoneyFn = (OwnSetMoneyFn)KenshiLib::GetRealAddress(&Ownerships::setMoney);
    g_buyItemFn     = (BuyItemFn)KenshiLib::GetRealAddress(&Inventory::buyItem);
    g_platoonRefreshInvFn =
        (PlatoonRefreshInvFn)KenshiLib::GetRealAddress(&ActivePlatoon::refreshInventory);
    g_shopGetTraderFn = (ShopGetTraderFn)KenshiLib::GetRealAddress(&ShopTrader::getTrader);
    // Property deeds (protocol 54; non-fatal: unresolved -> CAP_DEED off and the
    // deed channel refuses to write, which the deed_probe reports).
    g_ownAddObjFn  = (OwnAddObjFn)KenshiLib::GetRealAddress(&Ownerships::addOwnedObject);
    g_ownRemObjFn  = (OwnRemObjFn)KenshiLib::GetRealAddress(&Ownerships::removeOwnedObject);
    g_ownIsOwnedFn = (OwnIsOwnedFn)KenshiLib::GetRealAddress(&Ownerships::isOwned);
    g_ownCanUseBldFn =
        (OwnCanUseBldFn)KenshiLib::GetRealAddress(&Ownerships::canIUseThisBuilding);
    g_bldIsThePlayerFn =
        (BldIsThePlayerFn)KenshiLib::GetRealAddress(&Building::isThePlayer);
    g_bldResidentLeaderFn =
        (BldResidentLeaderFn)KenshiLib::GetRealAddress(&Building::getResidentSquadLeader);
    g_bldNumInternalFn =
        (BldNumInternalFn)KenshiLib::GetRealAddress(&Building::getNumInternalBuildings);
    g_bldNotifyChangeFn =
        (BldNotifyChangeFn)KenshiLib::GetRealAddress(&Building::notifyChange);
    g_bldGetRealTownFn =
        (BldGetRealTownFn)KenshiLib::GetRealAddress(&Building::getRealTown);
    g_townSetPlayerBldgsFn =
        (TownSetPlayerBldgsFn)KenshiLib::GetRealAddress(&Town::setPlayerBuildingsInThisTown);
    g_townRecalcLevelFn =
        (TownRecalcLevelFn)KenshiLib::GetRealAddress(&Town::recalculatePlayerTownLevel);
    g_townIsPlayerBldgsFn =
        (TownIsPlayerBldgsFn)KenshiLib::GetRealAddress(&Town::isPlayerBuildingsInThisTown);
    // Test-scene spawn fns (non-fatal: only used by the host-side setup step).
    g_createCharFn = (CreateCharFn)KenshiLib::GetRealAddress(
        &RootObjectFactory::createRandomCharacter);
    g_createBldgFn = (CreateBuildingFn)KenshiLib::GetRealAddress(
        &RootObjectFactory::createBuilding);
    // Non-fatal: unresolved -> peer mints fall back to grounding at x/z, which
    // is right on flat terrain and drops the copy low on a slope.
    g_terrainHeightFn = (TerrainHeightFn)KenshiLib::GetRealAddress(
        &UtilityT::getTerrainHeight);
    // Phase W1 world-item proxy spawn/cull (non-fatal: unresolved -> world-item sync off).
    g_createObjFn = (CreateObjFn)KenshiLib::GetRealAddress(&RootObjectFactory::create);
    g_destroyObjFn = (DestroyObjFn)KenshiLib::GetRealAddress(
        static_cast<bool (GameWorld::*)(RootObject*, bool, const char*)>(&GameWorld::destroy));
    // Phase 1 spawn parity (non-fatal: unresolved -> far minting stays
    // radius-gated). Lives in game/ZoneQuery.cpp (header-collision quarantine).
    resolveZoneQuery();
    g_getDataOfTypeFn = (GetDataOfTypeFn)KenshiLib::GetRealAddress(
        &GameDataContainer::getDataOfType);
    // Phase 4a inventory: createItem is overloaded, so disambiguate the 6-arg form.
    g_createItemFn = (CreateItemFn)KenshiLib::GetRealAddress(
        static_cast<Item* (RootObjectFactory::*)(GameData*, const hand&, GameData*,
                                                 GameData*, int, Faction*)>(
            &RootObjectFactory::createItem));
    // Equipped-gear sync: equipItem is non-virtual, single overload.
    g_equipItemFn = (EquipItemFn)KenshiLib::GetRealAddress(&Inventory::equipItem);
    // Worn gear lives in equip sections, not _allItems: enumerate ALL sections and
    // keep the equipped ones (covers every slot, incl. weapons + worn backpack).
    g_getSectionsFn = (GetAllSectionsFn)KenshiLib::GetRealAddress(&Inventory::getAllSections);
    // Open-window probe: gates the destructive half of the inventory reconcile.
    g_getInvGuiFn = (GetInvGuiFn)KenshiLib::GetRealAddress(&Inventory::getInventoryGUI);
    // Lets a reconcile run LIVE under an open panel instead of being deferred.
    g_invGuiRefreshFn = (InvGuiRefreshFn)KenshiLib::GetRealAddress(
        &InventoryGUI::refreshAllSections);
    // Worn weapons are NOT in any section: read the dedicated weapon accessors directly.
    g_getPrimaryWeaponFn   = (GetWeaponFn)KenshiLib::GetRealAddress(&Inventory::getPrimaryWeapon);
    g_getSecondaryWeaponFn = (GetWeaponFn)KenshiLib::GetRealAddress(&Inventory::getSecondaryWeapon);
    // Protocol 21 runtime-spawn proxies (non-fatal: unresolved -> spawn sync off).
    g_facBySidFn   = (FacBySidFn)KenshiLib::GetRealAddress(
        &FactionManager::getFactionByStringID);
    g_facGetDataFn = (FacGetDataFn)KenshiLib::GetRealAddress(&Faction::getData);

    // Faction-relation accessors (protocol 24 groundwork; non-fatal: unresolved
    // -> relation reads return sentinel -999 and the faction_probe logs the gap).
    g_relGetFn     = (RelGetFn)KenshiLib::GetRealAddress(&FactionRelations::getFactionRelation);
    g_relSetFn     = (RelSetFn)KenshiLib::GetRealAddress(&FactionRelations::setRelation);
    g_relIsEnemyFn = (RelBoolFn)KenshiLib::GetRealAddress(&FactionRelations::isEnemy);
    g_relIsAllyFn  = (RelBoolFn)KenshiLib::GetRealAddress(&FactionRelations::isAlly);
    // Honest pose oracle reads (non-fatal).
    g_getBip01Fn   = (GetBip01Fn)KenshiLib::GetRealAddress(&Character::getPositionBip01);
    g_getBoneWorldFn = (GetBoneWorldPosFn)KenshiLib::GetRealAddress(&Character::getBoneWorldPosition);
    g_isIdleFn     = (CharBodyBoolFn)KenshiLib::GetRealAddress(&CharBody::isIdle);
    g_isCrouchedFn = (CharBodyBoolFn)KenshiLib::GetRealAddress(&CharBody::isCrouched);

    // Body-state reads (non-fatal: unresolved -> bodyState stays 0 = upright).
    g_isDownFn     = (CharBodyBoolFn)KenshiLib::GetRealAddress(&Character::isDown);
    g_isRagdollFn  = (CharBodyBoolFn)KenshiLib::GetRealAddress(&Character::isRagdoll);
    g_isDeadCharFn = (CharBodyBoolFn)KenshiLib::GetRealAddress(
        static_cast<bool (Character::*)() const>(&Character::isDead));
    g_isCrawlFn    = (CharBodyBoolFn)KenshiLib::GetRealAddress(
        &Character::isStealthModeOrCrawling);

    // Combat reads (Phase 3c probe; non-fatal: unresolved -> zeros).
    g_getAttackTargetFn = (GetAttackTargetFn)KenshiLib::GetRealAddress(
        &Character::getAttackTarget);
    g_inCombatModeFn = (InCombatModeFn)KenshiLib::GetRealAddress(&Character::isInCombatMode);
    g_getCombatClassFn = (GetCombatClassFn)KenshiLib::GetRealAddress(
        &Character::getCombatClass);
    g_inRangedModeFn = (CharBodyBoolFn)KenshiLib::GetRealAddress(
        &Character::isInRangedCombatMode);
    g_underMeleeFn   = (CharBodyBoolFn)KenshiLib::GetRealAddress(
        &Character::isLiterallyUnderMeleeAttackRightNowForSure);
    g_fleeingFn      = (CharBodyBoolFn)KenshiLib::GetRealAddress(&Character::isFleeing);
    // Engagement escalation: the AI's own commit-an-attack entry (non-fatal:
    // unresolved -> escalation degrades to the goal/order paths).
    g_attackTargetFn = (AttackTargetFn)KenshiLib::GetRealAddress(&Character::attackTarget);

    // ---- Phase 5d: fold the resolved pointers into the capability registry ---
    // ONE table naming which resolved slots back each engine capability. The
    // typed GetRealAddress(&Class::method) assignments stay inline above (a
    // member-function pointer is a heterogeneous compile-time type that can't
    // live in a uniform C++03 array), but their success/failure is now judged
    // and REPORTED here in one place instead of scattered hand-written null
    // checks. A missing REQUIRED slot fails its whole capability and logs a
    // named "[engine] CAP-MISS op=<name> cap=<cap>" line the oracles can watch;
    // the "[engine] CAPS <name>=<0|1> ..." fingerprint records the full picture.
    {
        static const CapRow kCapRows[] = {
            { (void**)&g_getFn,             "SaveManager::get",              CAP_SAVELOAD,      true },
            { (void**)&g_loadFn,            "SaveManager::load",             CAP_SAVELOAD,      true },
            { (void**)&g_saveMgrCurGameFn,  "SaveManager::getCurrentGame",   CAP_SAVEPATH,      true },
            { (void**)&g_saveMgrPathFn,     "SaveManager::getSavePath",      CAP_SAVEPATH,      true },
            { (void**)&g_handGetCharFn,     "hand::getCharacter",            CAP_HAND_RESOLVE,  true },
            { (void**)&g_handCtorFn,        "hand::ctor5",                   CAP_HAND_RESOLVE,  true },
            { (void**)&g_getCharsFn,        "getCharactersWithinSphere",     CAP_NPC_STREAM,    true },
            { (void**)&g_medAmputateFn,     "MedicalSystem::amputate",       CAP_LIMB,          true },
            { (void**)&g_medCrushLimbFn,    "MedicalSystem::crushLimb",      CAP_LIMB,          true },
            { (void**)&g_statsGetRefFn,     "CharStats::getStatRef",         CAP_STATS,         true },
            { (void**)&g_pickupObjectFn,    "Character::pickupObject",       CAP_CARRY,         true },
            { (void**)&g_dropCarriedFn,     "Character::dropCarriedObject",  CAP_CARRY,         true },
            { (void**)&g_setBedModeFn,      "Character::setBedMode",         CAP_FURNITURE,     true },
            { (void**)&g_setPrisonModeFn,   "Character::setPrisonMode",      CAP_FURNITURE,     true },
            { (void**)&g_setChainedModeFn,  "Character::setChainedMode",     CAP_CHAIN,         true },
            { (void**)&g_getShacklesFn,     "Character::getChainedShackles", CAP_SHACKLE,       true },
            { (void**)&g_getLockpickChanceFn,"Character::getLockpickChance", CAP_SHACKLE,      false },
            { (void**)&g_isSlaveFn,         "Character::isSlave",            CAP_SLAVE,         true },
            { (void**)&g_setStealthModeFn,  "Character::setStealthMode",     CAP_STEALTH,       true },
            { (void**)&g_notifySeeSneakFn,  "Character::notifySeeSneaking",  CAP_STEALTH,       true },
            { (void**)&g_camGetCenterFn,    "CameraClass::getCenter",        CAP_CAMERA,        true },
            { (void**)&g_camIsInitFn,       "CameraClass::isInitialised",    CAP_CAMERA,        true },
            { (void**)&g_setGameSpeedFn,    "GameWorld::setGameSpeed",       CAP_SPEED,         true },
            { (void**)&g_userPauseFn,       "GameWorld::userPause",          CAP_SPEED,         true },
            { (void**)&g_setFrameSpeedMultFn,"GameWorld::setFrameSpeedMult", CAP_QUIET_SPEED,   true },
            { (void**)&g_doorIsOpenFn,      "DoorStuff::isOpen",             CAP_DOOR,          true },
            { (void**)&g_doorOpenFn,        "DoorStuff::openDoor",           CAP_DOOR,          true },
            { (void**)&g_doorCloseFn,       "DoorStuff::closeDoor",          CAP_DOOR,          true },
            { (void**)&g_buildSetProgFn,    "Building::setConstructionProg", CAP_BUILD,         true },
            { (void**)&g_buildAddProgFn,    "Building::addConstructionProg", CAP_BUILD,         true },
            { (void**)&g_machPowerFn,       "UseableStuff::switchPowerOn",   CAP_MACHINE,       true },
            { (void**)&g_machSetProdItemFn, "ProductionBuilding::setProdItem",CAP_MACHINE,      true },
            { (void**)&g_machOperateProdFn, "ProductionBuilding::operate",   CAP_MACHINE,       true },
            { (void**)&g_getTimeHoursFn,    "GameWorld::getTimeStampHours",  CAP_TIME,          true },
            { (void**)&g_getHourLenFn,      "GameWorld::getHourLenSeconds",  CAP_TIME,          true },
            { (void**)&g_getPlatoonFn,      "Character::getPlatoon",         CAP_WALLET,        true },
            { (void**)&g_ownGetMoneyFn,     "Ownerships::getMoney",          CAP_WALLET,        true },
            { (void**)&g_ownSetMoneyFn,     "Ownerships::setMoney",          CAP_WALLET,        true },
            { (void**)&g_relGetFn,          "FactionRelations::getRelation", CAP_FACTION,       true },
            { (void**)&g_relSetFn,          "FactionRelations::setRelation", CAP_FACTION,       true },
            { (void**)&g_attackTargetFn,    "Character::attackTarget",       CAP_COMBAT_ESCALATE,true },
            { (void**)&g_moveRestoreFn,     "CharMovement::restore",         CAP_MOVE_RESTORE,  true },
            { (void**)&g_ownAddObjFn,       "Ownerships::addOwnedObject",    CAP_DEED,          true },
            { (void**)&g_ownRemObjFn,       "Ownerships::removeOwnedObject", CAP_DEED,          true },
            { (void**)&g_ownIsOwnedFn,      "Ownerships::isOwned",           CAP_DEED,          true },
            { (void**)&g_getInvGuiFn,       "Inventory::getInventoryGUI",    CAP_INV_GUI,       true },
            // Audit-only: diagnostic depth, never a gate on the write path.
            { (void**)&g_ownCanUseBldFn,    "Ownerships::canIUseThisBuilding",CAP_DEED,         false },
            { (void**)&g_bldIsThePlayerFn,  "Building::isThePlayer",         CAP_DEED,          false },
            { (void**)&g_bldResidentLeaderFn,"Building::getResidentSquadLeader",CAP_DEED,       false },
            { (void**)&g_bldNumInternalFn,  "Building::getNumInternalBuildings",CAP_DEED,       false },
            { (void**)&g_bldNotifyChangeFn, "Building::notifyChange",         CAP_DEED,          false },
            // The town half of a purchase: REQUIRED, because without it the peer
            // owns a building that never becomes part of a base (the field
            // report - no research level, no power, no panel).
            { (void**)&g_bldGetRealTownFn,  "Building::getRealTown",         CAP_DEED,          true },
            { (void**)&g_townSetPlayerBldgsFn,"Town::setPlayerBuildingsHere", CAP_DEED,         true },
            { (void**)&g_townRecalcLevelFn, "Town::recalcPlayerTownLevel",   CAP_DEED,          true },
            { (void**)&g_townIsPlayerBldgsFn,"Town::isPlayerBuildingsHere",  CAP_DEED,          false }
        };
        const int nRows = (int)(sizeof(kCapRows) / sizeof(kCapRows[0]));
        capEvaluate(kCapRows, nRows, g_capAvail);
        g_capsEvaluated = true;

        char capLine[192];
        for (int i = 0; i < nRows; ++i) {
            if (kCapRows[i].required && !capRowResolved(kCapRows[i])) {
                _snprintf(capLine, sizeof(capLine) - 1,
                          "[engine] CAP-MISS op=%s cap=%s",
                          kCapRows[i].name, capName(kCapRows[i].cap));
                capLine[sizeof(capLine) - 1] = '\0';
                coop::logLine(capLine);
            }
        }
        // One-line availability fingerprint for the oracle/diagnostic surface.
        std::string caps = "[engine] CAPS";
        for (int c = 0; c < CAP_COUNT; ++c) {
            caps += ' ';
            caps += capName((Capability)c);
            caps += g_capAvail[c] ? "=1" : "=0";
        }
        coop::logLine(caps.c_str());
        if (!capCoreOk(g_capAvail))
            coop::logLine("[engine] CAPS INCOMPATIBLE - core hand-resolve missing "
                          "(runtime image unsupported)");
    }

    // Spike 402: prove which executable is actually mapped and record the
    // KenshiLib-remapped entry points for the native save/object-serialisation
    // pipeline.  This is deliberately address-only: no serialiser is invoked.
    const char* spikeId = std::getenv("KENSHICOOP_SPIKE");
    if (spikeId && strcmp(spikeId, "402") == 0) {
        const unsigned __int64 base =
            (unsigned __int64)GetModuleHandleA(NULL);
        char modulePath[MAX_PATH];
        modulePath[0] = '\0';
        GetModuleFileNameA(NULL, modulePath, MAX_PATH);
        modulePath[MAX_PATH - 1] = '\0';

        typedef void (RootObjectContainer::*SerialiseThingsAllMemFn)(
            GameData*, GameDataContainer*, PosRotPair*, const std::string&);
        typedef void (RootObjectContainer::*SerialiseThingsSomeMemFn)(
            const lektor<RootObject*>&, GameData*, GameDataContainer*,
            PosRotPair*, const std::string&);

        struct AddrProbe {
            const char* name;
            unsigned __int64 address;
        };
        const AddrProbe probes[] = {
            { "RootObjectContainer::serialiseThings(all)",
              (unsigned __int64)KenshiLib::GetRealAddress(
                  static_cast<SerialiseThingsAllMemFn>(
                      &RootObjectContainer::serialiseThings)) },
            { "RootObjectContainer::serialiseThings(list)",
              (unsigned __int64)KenshiLib::GetRealAddress(
                  static_cast<SerialiseThingsSomeMemFn>(
                      &RootObjectContainer::serialiseThings)) },
            { "Character::serialise",
              (unsigned __int64)KenshiLib::GetRealAddress(
                  &Character::_NV_serialise) },
            { "Character::loadFromSerialise",
              (unsigned __int64)KenshiLib::GetRealAddress(
                  &Character::_NV_loadFromSerialise) },
            { "Building::serialise",
              (unsigned __int64)KenshiLib::GetRealAddress(
                  &Building::_NV_serialise) },
            { "Building::loadFromSerialise",
              (unsigned __int64)KenshiLib::GetRealAddress(
                  &Building::_NV_loadFromSerialise) },
            { "Item::serialise",
              (unsigned __int64)KenshiLib::GetRealAddress(
                  &Item::_NV_serialise) },
            { "Item::loadFromSerialise",
              (unsigned __int64)KenshiLib::GetRealAddress(
                  &Item::_NV_loadFromSerialise) },
            { "GameDataContainer::save",
              (unsigned __int64)KenshiLib::GetRealAddress(
                  &GameDataContainer::save) },
            { "GameDataContainer::load",
              (unsigned __int64)KenshiLib::GetRealAddress(
                  &GameDataContainer::load) }
        };

        char line[480];
        _snprintf(line, sizeof(line) - 1,
                  "[r402] module='%s' base=%016llx", modulePath, base);
        line[sizeof(line) - 1] = '\0';
        coop::logLine(line);
        for (unsigned int i = 0;
             i < sizeof(probes) / sizeof(probes[0]); ++i) {
            const unsigned __int64 rva =
                probes[i].address && probes[i].address >= base
                    ? probes[i].address - base : 0;
            _snprintf(line, sizeof(line) - 1,
                      "[r402] %-48s addr=%016llx rva=%08llx",
                      probes[i].name, probes[i].address, rva);
            line[sizeof(line) - 1] = '\0';
            coop::logLine(line);
        }
    }
}

bool gameplayLive(GameWorld* gw) {
    __try {
        return gw && gw->player && gw->player->playerCharacters.size() > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// probeNativeSnapshot (the spike-402 native-snapshot round-trip probe) moved to
// EngineProbe.cpp (Phase 5e, HARNESS-ONLY). It uses the external leader(); the
// spike-402 ADDRESS-only trace above stays here (it runs from installEngineDetours
// at startup, gated by KENSHICOOP_SPIKE=402).

// Overwrite SaveManager::currentGame in place. getCurrentGame() returns a
// reference to the member (modelled as a pointer via g_saveMgrCurGameFn), so we
// write straight through it. Field evidence: SaveManager::load(name) does NOT
// update currentGame, so after a programmatic load getCurrentGame()/saveInfo()
// keep reporting the STALE name (whatever the in-game menu / persisted config
// left there). Left unfixed, the host connect-push (armConnectPush ->
// saveGameAs(saveInfo)) writes the freshly-loaded world over an UNRELATED save
// folder - the fixture-clobber that corrupted pole1 mid-regression. Caller
// (loadSave) sets it to the name we just asked the engine to load so the
// connect-push and any coordinated save target the correct slot.
bool setCurrentGameName(const std::string& name) {
    if (!g_getFn || !g_saveMgrCurGameFn) return false;
    __try {
        SaveManager* mgr = g_getFn();
        if (!mgr) return false;
        const std::string* cur = g_saveMgrCurGameFn(mgr);
        if (!cur) return false;
        *const_cast<std::string*>(cur) = name;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool loadSave(const std::string& name) {
    if (!g_getFn || !g_loadFn) return false;
    __try {
        SaveManager* mgr = g_getFn();
        if (!mgr) return false;
        g_loadFn(mgr, &name); // deferred: sets LOADGAME, engine loads a few frames later
        // The engine's own load does NOT refresh currentGame, so set it here to
        // the save we just issued. Keeps getCurrentGame()/saveInfo() truthful so
        // the connect-push (armConnectPush) targets THIS save, never a stale one.
        setCurrentGameName(name);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int saveMgrSignal(int* outDelay) {
    if (outDelay) *outDelay = -1;
    if (!g_getFn) return -1;
    __try {
        SaveManager* mgr = g_getFn();
        if (!mgr) return -1;
        if (outDelay) *outDelay = mgr->delay;
        return mgr->signal;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

bool saveMgrExecute() {
    if (!g_getFn || !g_saveMgrExecFn) return false;
    __try {
        SaveManager* mgr = g_getFn();
        if (!mgr) return false;
        g_saveMgrExecFn(mgr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool savesReady() {
    if (!g_getFn) return false;
    __try {
        // A fresh JOIN has no local saves until it receives the host's world.
        // savesExist() reports content, not whether the manager can load it.
        return g_getFn() != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool saveGameAs(const std::string& name) {
    if (!g_getFn || !g_saveFn) return false;
    __try {
        SaveManager* mgr = g_getFn();
        if (!mgr) return false;
        g_saveFn(mgr, &name, /*autosave*/false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool beginNativeSaveCompletion(const char* expectedName,const char* expectedFolder) {
#ifdef KENSHICOOP_HARNESS
    if (!expectedName || !expectedName[0] || strlen(expectedName)>=sizeof(g_nativeSaveCompletion.name) ||
        !g_getFn || !g_saveFileSystemGet || !g_saveHookOrig || g_nativeSaveCompletion.armed ||
        g_nativeSaveToken==~(unsigned __int64)0 || !installNativeSaveCompletionObserver()) return false;
    __try {
        NativeSaveCompletion next={};
        if (!canonicalNativeSavePath(expectedFolder,next.folder,sizeof(next.folder))) return false;
        next.manager=g_getFn();next.fileSystem=g_saveFileSystemGet();
        next.identityGeneration=groundItemIdentityGeneration();
        if (!next.manager || !next.fileSystem || !next.identityGeneration) return false;
        strcpy(next.name,expectedName);next.token=++g_nativeSaveToken;
        next.thread=GetCurrentThreadId();next.armed=true;g_nativeSaveCompletion=next;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
#else
    (void)expectedName;(void)expectedFolder;return false;
#endif
}
void abortNativeSaveCompletion() {
#ifdef KENSHICOOP_HARNESS
    memset(&g_nativeSaveCompletion,0,sizeof(g_nativeSaveCompletion));
#endif
}

bool readNativeSaveCompletion(const char* expectedName,bool* busy,bool* complete,bool* failed) {
    if (busy) *busy=true;
    if (complete) *complete=false;
    if (failed) *failed=false;
    if (!expectedName || !expectedName[0] || !busy || !complete || !failed) return false;
#ifdef KENSHICOOP_HARNESS
    __try {
        const NativeSaveCompletion& pending=g_nativeSaveCompletion;
        if (!pending.armed || !pending.accepted || pending.thread!=GetCurrentThreadId() ||
            strcmp(expectedName,pending.name) || pending.manager!=g_getFn() ||
            pending.fileSystem!=g_saveFileSystemGet() ||
            pending.identityGeneration!=groundItemIdentityGeneration()) return false;
        *failed=pending.failed;
        if (pending.complete && (pending.manager->signal!=0 ||
            !nativeSaveNameEquals(pending.manager->name,pending.name))) *failed=true;
        *complete=pending.complete && !*failed;
        *busy=!*complete && !*failed;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
#else
    return false;
#endif
}

bool saveInfo(char* curGame, unsigned int curLen,
              char* savePath, unsigned int pathLen) {
    if (curGame && curLen)   curGame[0]  = '\0';
    if (savePath && pathLen) savePath[0] = '\0';
    if (!g_getFn) return false;
    bool any = false;
    __try {
        SaveManager* mgr = g_getFn();
        if (!mgr) return false;
        if (curGame && curLen && g_saveMgrCurGameFn) {
            const std::string* s = g_saveMgrCurGameFn(mgr);
            if (s) {
                strncpy(curGame, s->c_str(), curLen - 1);
                curGame[curLen - 1] = '\0';
                any = true;
            }
        }
        if (savePath && pathLen && g_saveMgrPathFn) {
            const std::string* s = g_saveMgrPathFn(mgr);
            if (s) {
                strncpy(savePath, s->c_str(), pathLen - 1);
                savePath[pathLen - 1] = '\0';
                any = true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return any;
}

bool installSaveHook() {
    intptr_t addr = KenshiLib::GetRealAddress(&SaveManager::save);
    if (!addr) return false;
    return KenshiLib::AddHook(addr, (void*)&saveMgrSave_hook,
                              (void**)&g_saveHookOrig) == KenshiLib::SUCCESS;
}

void setSaveSuppress(bool on) { g_saveSuppressAll = on; }

unsigned int drainSaveEdges(SaveEdge* out, unsigned int maxOut) {
    unsigned int n = 0;
    for (unsigned int i = 0; i < g_saveEdges.size() && n < maxOut; ++i, ++n) {
        memcpy(out[n].name, g_saveEdges[i].name, sizeof(out[n].name));
        out[n].autosave   = g_saveEdges[i].autosave;
        out[n].suppressed = g_saveEdges[i].suppressed;
    }
    g_saveEdges.clear();
    return n;
}

bool installLoadHook() {
    // Both public load entries (field evidence: the in-game load menu takes
    // the SaveInfo overload and never funnels through load(name)).
    intptr_t addrName = KenshiLib::GetRealAddress(
        static_cast<void (SaveManager::*)(const std::string&)>(&SaveManager::load));
    intptr_t addrInfo = KenshiLib::GetRealAddress(
        static_cast<void (SaveManager::*)(const SaveInfo&, bool)>(&SaveManager::load));
    if (!addrName || !addrInfo) return false;
    if (KenshiLib::AddHook(addrName, (void*)&saveMgrLoad_hook,
                           (void**)&g_loadHookOrig) != KenshiLib::SUCCESS)
        return false;
    return KenshiLib::AddHook(addrInfo, (void*)&saveMgrLoadInfo_hook,
                              (void**)&g_loadInfoHookOrig) == KenshiLib::SUCCESS;
}

void setLoadSuppress(bool on) { g_loadSuppressAll = on; }
void setLoadBypassOnce()      { g_loadBypassOnce = true; }

unsigned int drainLoadEdges(LoadEdge* out, unsigned int maxOut) {
    unsigned int n = 0;
    for (unsigned int i = 0; i < g_loadEdges.size() && n < maxOut; ++i, ++n) {
        memcpy(out[n].name, g_loadEdges[i].name, sizeof(out[n].name));
        out[n].suppressed = g_loadEdges[i].suppressed;
    }
    g_loadEdges.clear();
    return n;
}


bool installAiSuspendHook() {
    intptr_t addr = KenshiLib::GetRealAddress(&Character::_NV_periodicUpdate);
    if (!addr) return false;
    return KenshiLib::AddHook(addr, (void*)&periodicUpdate_hook,
                             (void**)&g_periodicOrig) == KenshiLib::SUCCESS;
}

bool installTaskSelectSpikeHook() {
    // Disambiguate the two setCurrentAction overloads: hook the Tasker* twin
    // (the one every scorer/order result funnels through), not the
    // (TaskType, RootObject*) convenience overload.
    intptr_t addr = KenshiLib::GetRealAddress(
        static_cast<bool (CharBody::*)(Tasker*)>(&CharBody::_NV_setCurrentAction));
    if (!addr) return false;
    return KenshiLib::AddHook(addr, (void*)&setCurrentAction_hook,
                              (void**)&g_setActionOrig) == KenshiLib::SUCCESS;
}
void setTaskSelectSpike(bool on) { g_taskSelectSpike = on; }

void clearAiSuspend()           { g_aiSuspended.clear(); }
void addAiSuspend(Character* c) { if (c) g_aiSuspended.insert(c); }
unsigned int aiSuspendCount()   { return (unsigned int)g_aiSuspended.size(); }

bool installDamageGuardHook() {
    intptr_t addr = KenshiLib::GetRealAddress(&Character::_NV_hitByMeleeAttack);
    if (!addr) return false;
    return KenshiLib::AddHook(addr, (void*)&hitByMelee_hook,
                              (void**)&g_hitByMeleeOrig) == KenshiLib::SUCCESS;
}

bool installShopHook() {
    struct TradeAccess : InventoryGUI { using InventoryGUI::RClickAutoTrade; };
    typedef InventoryGUI::TradeResult (InventoryGUI::*MemberTradeFn)(
        const std::string&,int,int,InventoryGUI*,bool,bool);
    MemberTradeFn trade=static_cast<MemberTradeFn>(&TradeAccess::RClickAutoTrade);
    intptr_t player=KenshiLib::GetRealAddress(trade);
    intptr_t price=KenshiLib::GetRealAddress(&InventoryItemBase::_NV_getValueAll);
    intptr_t money=KenshiLib::GetRealAddress(&Inventory::getMoney);
    if (!player || !price || !money) return false;
    if (KenshiLib::AddHook(price,(void*)&tradePriceHook,
            (void**)&tradePriceOriginal)!=KenshiLib::SUCCESS) return false;
    if (KenshiLib::AddHook(money,(void*)&tradeMoneyHook,
            (void**)&tradeMoneyOriginal)!=KenshiLib::SUCCESS) return false;
    if (KenshiLib::AddHook(player,(void*)&playerTradeHook,
            (void**)&playerTradeOriginal)!=KenshiLib::SUCCESS) return false;
    // Keep the already-working RMB adapter independent of drag validation.
    // No address below is a translated SDK/version RVA.
    intptr_t pickup=KenshiLib::GetRealAddress(&InventoryGUI::pickupItemToMouse);
    intptr_t place=KenshiLib::GetRealAddress(&InventoryGUI::placeItemFromMouse);
    intptr_t remove=KenshiLib::GetRealAddress(&ShopTraderInventory::_NV__sectionRemoveItemCallback);
    intptr_t update=KenshiLib::GetRealAddress(&ShopTraderInventory::_NV__sectionUpdateItemCallback);
    bool drag=resolveNativeDrag(pickup,place,remove,update);
    if (drag) drag=KenshiLib::AddHook(remove,(void*)&merchantRemoveHook,
        (void**)&merchantRemoveOriginal)==KenshiLib::SUCCESS;
    if (drag) drag=KenshiLib::AddHook(update,(void*)&merchantUpdateHook,
        (void**)&merchantUpdateOriginal)==KenshiLib::SUCCESS;
    if (drag) drag=KenshiLib::AddHook(place,(void*)&nativePlaceHook,
        (void**)&nativePlaceOriginal)==KenshiLib::SUCCESS;
    // Even an unsupported adapter must refuse merchant pickup before native
    // source mutation, while leaving RMB and non-commerce management usable.
    const bool pickupHook=pickup && KenshiLib::AddHook(pickup,(void*)&nativePickupHook,
        (void**)&nativePickupOriginal)==KenshiLib::SUCCESS;
    drag=drag && pickupHook;
    nativeDragReady=drag;
    coop::logLine(drag ? "[shop] native drag adapter ready" :
        "[shop] native drag adapter unavailable; RMB adapter retained");
    return true;
}

// Cross-owner trade veto: detour the _NV_ twins of the drag primitives (hooking
// the real body catches virtual dispatch AND direct calls). Both must install or
// the pairing is incomplete, so a partial success is reported as failure.
bool installXferBlockHook(bool captureTransfers) {
    g_captureInventoryTransfers=captureTransfers;
    intptr_t addRem = KenshiLib::GetRealAddress(
        &Inventory::_NV_removeItemDontDestroy_returnsItem);
    intptr_t addAdd = KenshiLib::GetRealAddress(&Inventory::_NV_tryAddItem);
    intptr_t addEquip = KenshiLib::GetRealAddress(&Inventory::equipItem);
    intptr_t addDestroy=KenshiLib::GetRealAddress(&Inventory::_NV_removeItemAutoDestroy);
    if (!addRem || !addAdd || !addEquip || !addDestroy) return false;
    if (KenshiLib::AddHook(addRem, (void*)&removeDontDestroy_hook,
                           (void**)&g_removeDontDestroyOrig) != KenshiLib::SUCCESS)
        return false;
    if (KenshiLib::AddHook(addAdd,(void*)&tryAddItem_hook,(void**)&g_tryAddItemOrig) != KenshiLib::SUCCESS)
        return false;
    if (KenshiLib::AddHook(addDestroy,(void*)&removeAutoDestroy_hook,
                         (void**)&g_removeAutoDestroyOrig)!=KenshiLib::SUCCESS) return false;
    return KenshiLib::AddHook(addEquip,(void*)&equipItem_hook,
                              (void**)&g_equipItemOrig) == KenshiLib::SUCCESS;
}

void setBlockXfer(bool on)                    { g_blockXfer = on; }
void setInvOwnerClassifier(InvOwnerClassFn fn, InvAuthorityFn authority) {
    g_invOwnerClass = fn; g_invAuthority = authority;
}
int inventoryOwnerClass(const unsigned int h[5]) {
    return g_invOwnerClass ? g_invOwnerClass(h) : 0;
}

// Observe native drop origin; only the enabled legacy channel publishes edges.
bool installItemDropHook(bool publishEdges) {
    g_publishItemDropEdges=publishEdges;
    installGroundItemIdentityHooks(); // identity diagnostics cannot disable real drop capture
    intptr_t addr = KenshiLib::GetRealAddress(&Inventory::_NV_dropItem);
    if (!addr) return false;
    return KenshiLib::AddHook(addr, (void*)&dropItem_hook,
                              (void**)&g_dropItemOrig) == KenshiLib::SUCCESS;
}

unsigned int drainItemDrops(ItemDropEdge* out, unsigned int maxOut) {
    unsigned int n = 0;
    while (!g_dropEdges.empty() && n < maxOut) {
        ItemDropEdge& edge=g_dropEdges.front();
        if (edge.kind==1 && !edge.positionValid) {
            RootObject* current=resolveObjectByHand(edge.itemHand);
            float p[3];
            if (current==static_cast<RootObject*>(static_cast<Item*>(edge.physicalItem)) &&
                physicalItemIsOnGround(static_cast<Item*>(edge.physicalItem)) &&
                itemWorldPos(edge.physicalItem,p) &&
                !(p[0]==0.0f && p[1]==0.0f && p[2]==0.0f)) {
                edge.x=p[0]; edge.y=p[1]; edge.z=p[2]; edge.positionValid=true;
            }
        }
        out[n++] = g_dropEdges.front();
        g_dropEdges.pop_front();
    }
    return n;
}

void returnItemDrops(const ItemDropEdge* edges,unsigned int count) {
    while (count) g_dropEdges.push_front(edges[--count]);
}

bool installRecruitHook() {
    intptr_t addr = KenshiLib::GetRealAddress(
        static_cast<bool (PlayerInterface::*)(Character*, bool)>(&PlayerInterface::recruit));
    if (!addr) return false;
    return KenshiLib::AddHook(addr, (void*)&recruit_hook,
                              (void**)&g_recruitHookOrig) == KenshiLib::SUCCESS;
}

bool installBuildHook() {
    // The FUNCTIONAL capture is the factory choke point; the preview detour is
    // diagnostic only. Point our own createBuilding calls at the trampoline so
    // peer-side mints and probe placements bypass the hook entirely - that is
    // the echo suppression, and it needs no in-flight flag.
    intptr_t cAddr = KenshiLib::GetRealAddress(&RootObjectFactory::createBuilding);
    bool captured = false;
    if (cAddr &&
        KenshiLib::AddHook(cAddr, (void*)&createBuilding_hook,
                           (void**)&g_createBldgOrig) == KenshiLib::SUCCESS &&
        g_createBldgOrig) {
        g_createBldgFn = g_createBldgOrig;
        captured = true;
    }
    intptr_t addr = KenshiLib::GetRealAddress(
        &PreviewBuilding::_NV_placeFinalPreviewBuilding);
    if (addr)
        KenshiLib::AddHook(addr, (void*)&placeFinal_hook,
                           (void**)&g_placeFinalOrig);
    return captured;
}

bool installDismantleHook() {
    intptr_t addr = KenshiLib::GetRealAddress(
        &Building::_NV_notifyConstructionDismantling);
    if (!addr) return false;
    return KenshiLib::AddHook(addr, (void*)&dismantle_hook,
                              (void**)&g_dismantleOrig) == KenshiLib::SUCCESS;
}

unsigned int drainRemoveEdges(unsigned int (*out)[5], unsigned int maxOut) {
    unsigned int n = 0;
    for (unsigned int i = 0; i + 5 <= g_removeEdges.size() && n < maxOut; i += 5, ++n)
        for (int j = 0; j < 5; ++j) out[n][j] = g_removeEdges[i + j];
    g_removeEdges.clear();
    return n;
}

void queueRemoveEdge(const unsigned int bHand[5]) {
    if (bHand) pushRemoveEdge(bHand);
}

unsigned int drainBuildEdges(BuildEdge* out, unsigned int maxOut) {
    unsigned int n = 0;
    for (unsigned int i = 0; i < g_buildEdges.size() && n < maxOut; ++i, ++n) {
        memcpy(out[n].hand, g_buildEdges[i].hand, sizeof(out[n].hand));
        out[n].x = g_buildEdges[i].x;
        out[n].y = g_buildEdges[i].y;
        out[n].z = g_buildEdges[i].z;
        out[n].yaw = g_buildEdges[i].yaw;
        out[n].floorNum = g_buildEdges[i].floorNum;
        out[n].fromUi = g_buildEdges[i].fromUi;
        memcpy(out[n].sid, g_buildEdges[i].sid, sizeof(out[n].sid));
    }
    g_buildEdges.clear();
    return n;
}

unsigned int drainRecruitEdges(RecruitEdge* out, unsigned int maxOut) {
    unsigned int n = 0;
    for (unsigned int i = 0; i < g_recruitEdges.size() && n < maxOut; ++i, ++n) {
        memcpy(out[n].before, g_recruitEdges[i].before, sizeof(out[n].before));
        memcpy(out[n].after,  g_recruitEdges[i].after,  sizeof(out[n].after));
    }
    g_recruitEdges.clear();
    return n;
}

// SEH-guarded roster snapshot into POD arrays (the map diff below must live
// OUTSIDE the SEH frame - C2712). readObjectHand carries its own SEH.
static unsigned int snapshotRoster(GameWorld* gw, Character** outC,
                                   unsigned int (*outH)[5], unsigned int maxOut) {
    unsigned int n = 0;
    __try {
        if (!gw->player) return 0;
        unsigned int size = (unsigned int)gw->player->playerCharacters.size();
        for (unsigned int i = 0; i < size && n < maxOut; ++i) {
            Character* c = gw->player->playerCharacters[i];
            if (!c) continue;
            if (!readObjectHand(static_cast<RootObject*>(c), outH[n])) continue;
            outC[n] = c;
            ++n;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return n; }
    return n;
}

void pollSquadRoster(GameWorld* gw) {
    if (!gw) return;
    const unsigned int MAXR = 160; // matches publishOwned's MAX_PUBLISH bound
    static Character*   cs[MAXR];    // main-thread only
    static unsigned int hs[MAXR][5];
    unsigned int n = snapshotRoster(gw, cs, hs, MAXR);
    if (n == 0) return; // mid-load/world-swap: never sweep a whole squad out
    // Mark: diff each surviving pointer's hand against the baseline.
    for (unsigned int i = 0; i < n; ++i) {
        std::map<Character*, SquadHandRec>::iterator it = g_squadRoster.find(cs[i]);
        if (it == g_squadRoster.end()) {
            // New pointer: seed only. A recruit ENTRY is the protocol-23
            // detour's edge; a session-start census is not an edge at all.
            SquadHandRec r;
            memcpy(r.h, hs[i], sizeof(r.h));
            g_squadRoster[cs[i]] = r;
            continue;
        }
        if (memcmp(it->second.h, hs[i], sizeof(hs[i])) != 0) {
            if (g_squadMoveEdges.size() < 64) {
                SquadMoveEdge e;
                memcpy(e.before, it->second.h, sizeof(e.before));
                memcpy(e.after, hs[i], sizeof(e.after));
                g_squadMoveEdges.push_back(e);
            }
            memcpy(it->second.h, hs[i], sizeof(it->second.h));
        }
    }
    // Sweep: pointers gone from the roster (dismissed/dead). Report the STORED
    // hand only - the pointer may already be freed. Linear membership scan is
    // fine (a squad is tens of bodies at 1 Hz).
    for (std::map<Character*, SquadHandRec>::iterator it = g_squadRoster.begin();
         it != g_squadRoster.end(); ) {
        bool present = false;
        for (unsigned int i = 0; i < n; ++i)
            if (cs[i] == it->first) { present = true; break; }
        if (present) { ++it; continue; }
        if (g_squadMoveEdges.size() < 64) {
            SquadMoveEdge e;
            memcpy(e.before, it->second.h, sizeof(e.before));
            memset(e.after, 0, sizeof(e.after));
            g_squadMoveEdges.push_back(e);
        }
        g_squadRoster.erase(it++);
    }
}

void clearSquadRoster() {
    g_squadRoster.clear();
    g_squadMoveEdges.clear();
}

unsigned int drainSquadMoveEdges(SquadMoveEdge* out, unsigned int maxOut) {
    unsigned int n = 0;
    for (unsigned int i = 0; i < g_squadMoveEdges.size() && n < maxOut; ++i, ++n) {
        memcpy(out[n].before, g_squadMoveEdges[i].before, sizeof(out[n].before));
        memcpy(out[n].after,  g_squadMoveEdges[i].after,  sizeof(out[n].after));
    }
    g_squadMoveEdges.clear();
    return n;
}

int probeMoveSquadMember(GameWorld* gw, const unsigned int mHand[5],
                         const unsigned int tHand[5], int lever,
                         unsigned int outBefore[5], unsigned int outAfter[5]) {
    if (outBefore) memset(outBefore, 0, 5 * sizeof(unsigned int));
    if (outAfter)  memset(outAfter, 0, 5 * sizeof(unsigned int));
    if (!gw || !mHand) return -1;
    // Wire layout [type, container, containerSerial, index, serial] ->
    // resolveCharByHand(index, serial, type, container, containerSerial).
    Character* c = resolveCharByHand(mHand[3], mHand[4], mHand[0], mHand[1], mHand[2]);
    if (!c) return -1;
    Character* t = 0;
    if (lever != 0) {
        if (!tHand) return -1;
        t = resolveCharByHand(tHand[3], tHand[4], tHand[0], tHand[1], tHand[2]);
        if (!t) return -1;
    }
    __try {
        unsigned int hb[5];
        if (!readObjectHand(static_cast<RootObject*>(c), hb)) return -1;
        if (outBefore) memcpy(outBefore, hb, sizeof(hb));
        if (lever == 0) {
            if (!g_separateSquadFn) return -1;
            g_separateSquadFn(c, true);
        } else {
            if (!g_getPlatoonFn || !gw->player) return -1;
            ActivePlatoon* ap = g_getPlatoonFn(t);
            if (!ap) return -1;
            if (lever == 1) {
                if (!g_playerFactionFn) return -1;
                Faction* f = g_playerFactionFn(gw->player);
                if (!f) return -1;
                // Virtual (vtable slot 0 per the header) - dispatch directly.
                c->setFaction(f, ap);
            } else {
                if (!g_addCharacterAtFn) return -1;
                // Index semantics are the probe's question; a large index is
                // the safest "append" guess (the engine clamps list inserts).
                g_addCharacterAtFn(ap, static_cast<RootObject*>(c), 999);
            }
        }
        unsigned int ha[5];
        if (!readObjectHand(static_cast<RootObject*>(c), ha)) return -1;
        if (outAfter) memcpy(outAfter, ha, sizeof(ha));
        return (memcmp(hb, ha, sizeof(hb)) != 0) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

void clearDamageGuard()           { g_damageGuarded.clear(); }
void addDamageGuard(Character* c) { if (c) g_damageGuarded.insert(c); }
unsigned int damageGuardCount()   { return (unsigned int)g_damageGuarded.size(); }
void damageGuardStats(unsigned long* outGuarded, unsigned long* outPassed) {
    if (outGuarded) *outGuarded = g_dmgGuardedHits;
    if (outPassed)  *outPassed  = g_dmgPassedHits;
}

void setCombatReport(bool on) {
    g_combatReport = on;
    if (!on) g_reportedDmg.clear();
}
void clearReportAttackers()          { g_reportAttackers.clear(); }
void addReportAttacker(Character* c)  { if (c) g_reportAttackers.insert(c); }
bool takeReportedDamage(Character* c, float* outFlesh, float* outBlood) {
    std::map<Character*, ReportedDmg>::iterator it = g_reportedDmg.find(c);
    if (it == g_reportedDmg.end()) return false;
    if (outFlesh) *outFlesh = it->second.flesh;
    if (outBlood) *outBlood = it->second.blood;
    g_reportedDmg.erase(it);
    return true;
}

bool readBloodByHand(const unsigned int hand[5], float* outBlood) {
    if (!outBlood) return false;
    Character* c = resolveCharByHand(hand[3], hand[4], hand[0], hand[1], hand[2]);
    if (!c) return false;
    __try {
        *outBlood = c->medical.blood;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace engine
} // namespace coop

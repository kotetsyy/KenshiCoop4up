// EngineWorld.cpp - world economy + structures (monolith split from
// EngineInternal.cpp, 2026-07-12): protocol 52 money pool + vendor trading,
// protocol 23 recruitment probe, protocol 24 faction relations read/write,
// protocol 26 door/gate state, protocols 27/28 placed-building sync +
// dismantle, protocol 33 production machines, protocol 34 storage/machine
// containers.
//
// Owner state: section-private statics/anon-namespace helpers only (wallet/
// trader resolvers, fill*Read shims, class-type predicates).
// Must NOT: define g_* engine pointers (EngineInternal.cpp owns them - EngineInternal.h
// declares them; the faction/shop hook BODIES live in EngineInternal.cpp), or change
// any log string - log phrasing is the API consumed by the PowerShell oracles
// (see resources/CODE_MAP.md).

#include "EngineInternal.h"
#include <float.h>
#include "EngineLockScenario.h"
#include "EngineProcedural.h"
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
#include "NativeWorldItemCensus.h"
#endif

namespace coop {
namespace engine {

namespace {
// Main-game-thread only; the serial distinguishes disable/re-enable of an
// otherwise identical owner while a native callback is on the stack.
struct NativeBootstrapWorldWorkScope {
    GameWorld* world;
    unsigned int generation,threadId;
    u64 serial;
    bool completed;
};
NativeBootstrapWorldWorkScope nativeBootstrapWorldWorkScope={0};
typedef void (__fastcall* NativeBootstrapPausedFn)(GameWorld*);
NativeBootstrapPausedFn nativeBootstrapPausedOriginal=0;
int nativeBootstrapPausedInstallState=0; // 0 unattempted, 1 ready, 2 unavailable
bool nativeBootstrapPausedDispatching=false;
// This producer runs on the native render-time worker, outside the main-thread
// paused callback. Hold new population simulation, not loading/queued factories.
typedef void (__fastcall* NativeBootstrapPopulationFn)(ZoneManager*,int);
NativeBootstrapPopulationFn nativeBootstrapPopulationOriginal=0;
volatile LONG nativeBootstrapPopulationHold=0;
volatile LONG nativeBootstrapPopulationActive=0;
volatile LONG nativeBootstrapPopulationSkipped=0;
struct NativeBootstrapPopulationFlight {
    NativeBootstrapPopulationFlight() { InterlockedIncrement(&nativeBootstrapPopulationActive); }
    ~NativeBootstrapPopulationFlight() { InterlockedDecrement(&nativeBootstrapPopulationActive); }
};
void __fastcall nativeBootstrapPopulationHook(ZoneManager* zones,int area) {
    NativeBootstrapPopulationFlight flight;
    if (InterlockedCompareExchange(&nativeBootstrapPopulationHold,0,0)) {
        InterlockedIncrement(&nativeBootstrapPopulationSkipped);
        return;
    }
    nativeBootstrapPopulationOriginal(zones,area);
}
struct NativeBootstrapDispatchGuard {
    NativeBootstrapDispatchGuard() { nativeBootstrapPausedDispatching=true; }
    ~NativeBootstrapDispatchGuard() { nativeBootstrapPausedDispatching=false; }
};

bool nativeBootstrapScopeMatches(GameWorld* world,const NativeBootstrapWorldWorkScope& scope) {
    return world && scope.world==world && scope.threadId==GetCurrentThreadId() &&
        scope.serial==nativeBootstrapWorldWorkScope.serial &&
        scope.world==nativeBootstrapWorldWorkScope.world &&
        scope.threadId==nativeBootstrapWorldWorkScope.threadId &&
        scope.generation==nativeBootstrapWorldWorkScope.generation &&
        scope.generation==groundItemIdentityGeneration();
}

void __fastcall nativeBootstrapPausedHook(GameWorld* world) {
    const NativeBootstrapWorldWorkScope scope=nativeBootstrapWorldWorkScope;
    const bool run=!nativeBootstrapPausedDispatching &&
        nativeBootstrapScopeMatches(world,scope) && world->paused;
    if (!run) {
        nativeBootstrapPausedOriginal(world);
        return;
    }
    nativeBootstrapWorldWorkScope.completed=false;
    {
        NativeBootstrapDispatchGuard dispatch;
        // Enter through the SDK so real consumer observers remain in the chain.
        // No exception is swallowed and no normal AI/clock tick is invoked.
        world->processSysMessages();
        // The engine's separate delayed-generation consumer gates its own work
        // on actual zone/navmesh readiness. Its return is NOT an idle proof.
        // Never run the containing ordinary AI/clock update to reach this work.
        TownBase::delayedSpawningChecks();
        nativeBootstrapPausedOriginal(world);
    }
    if (run && nativeBootstrapScopeMatches(world,scope))
        nativeBootstrapWorldWorkScope.completed=true;
}
} // namespace

bool setNativeBootstrapWorldWork(GameWorld* world,bool enabled) {
    // Install before the first world starts: otherwise an already-entered
    // original producer would be invisible to the in-flight counter.
    if (nativeBootstrapPausedInstallState!=1) {
        if (nativeBootstrapPausedInstallState) return false;
        nativeBootstrapPausedInstallState=2;
        typedef void (GameWorld::*PausedMemberFn)();
        const intptr_t paused=KenshiLib::GetRealAddress(
            static_cast<PausedMemberFn>(&GameWorld::charsUpdatePaused));
        const intptr_t population=nativeBootstrapPopulationEntry();
        if (!paused || !population || !KenshiLib::GetRealAddress(&GameWorld::processSysMessages) ||
            !KenshiLib::GetRealAddress(&TownBase::delayedSpawningChecks) ||
            KenshiLib::AddHook(paused,(void*)&nativeBootstrapPausedHook,
                (void**)&nativeBootstrapPausedOriginal)!=KenshiLib::SUCCESS ||
            !nativeBootstrapPausedOriginal ||
            KenshiLib::AddHook(population,(void*)&nativeBootstrapPopulationHook,
                (void**)&nativeBootstrapPopulationOriginal)!=KenshiLib::SUCCESS ||
            !nativeBootstrapPopulationOriginal)
            return false;
        nativeBootstrapPausedInstallState=1;
    }
    if (!enabled) {
        InterlockedExchange(&nativeBootstrapPopulationHold,0);
        ++nativeBootstrapWorldWorkScope.serial;
        nativeBootstrapWorldWorkScope.world=0;
        nativeBootstrapWorldWorkScope.generation=0;
        nativeBootstrapWorldWorkScope.threadId=0;
        nativeBootstrapWorldWorkScope.completed=false;
        return true;
    }
    const unsigned int generation=groundItemIdentityGeneration();
    if (!world || !generation || !proceduralWorldHooksReady() ||
        !KenshiLib::GetRealAddress(&TownBase::delayedSpawningChecks)) return false;
    InterlockedExchange(&nativeBootstrapPopulationHold,1);
    if (nativeBootstrapScopeMatches(world,nativeBootstrapWorldWorkScope)) return true;
    ++nativeBootstrapWorldWorkScope.serial;
    nativeBootstrapWorldWorkScope.world=world;
    nativeBootstrapWorldWorkScope.generation=generation;
    nativeBootstrapWorldWorkScope.threadId=GetCurrentThreadId();
    nativeBootstrapWorldWorkScope.completed=false;
    return true;
}

bool nativeBootstrapWorldWorkCompleted(GameWorld* world) {
    if (!nativeBootstrapWorldWorkScope.completed ||
        !nativeBootstrapScopeMatches(world,nativeBootstrapWorldWorkScope)) return false;
    if (!InterlockedCompareExchange(&nativeBootstrapPopulationHold,0,0) ||
        InterlockedCompareExchange(&nativeBootstrapPopulationActive,0,0)) return false;
    unsigned int pending=~0u;
    const bool idle=proceduralBootstrapGenerationIdle(world,&pending) &&
        !InterlockedCompareExchange(&nativeBootstrapPopulationActive,0,0);
#ifdef KENSHICOOP_HARNESS
    static unsigned int reports=0;
    if (reports<32) {
        ++reports;char line[240];
        _snprintf(line,sizeof(line)-1,
            "[boot] NATIVE-GENERATION-CUT idle=%u deferred=%u paused=%u ordinaryAiTick=0 clockStep=0 populationActive=%ld populationSkipped=%ld",
            idle?1u:0u,pending,world->paused?1u:0u,
            InterlockedCompareExchange(&nativeBootstrapPopulationActive,0,0),
            InterlockedCompareExchange(&nativeBootstrapPopulationSkipped,0,0));
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
#endif
    return idle;
}

#ifdef KENSHICOOP_HARNESS
namespace {
SRWLOCK proceduralMessageLock=SRWLOCK_INIT;
ProceduralMessageHookObservation proceduralMessageObservation={0};
// x64: RCX is this; RDX is the borrowed const-reference address, not a value copy.
typedef void (__fastcall* ProceduralMessageProducerFn)(GameWorld*,const GameWorld::SysMessage&);
typedef void (__fastcall* ProceduralMessageConsumerFn)(GameWorld*);
ProceduralMessageProducerFn proceduralMessageOriginal=0;
ProceduralMessageProducerFn proceduralMessageUrgentOriginal=0;
ProceduralMessageProducerFn proceduralMessageNoDuplicatesOriginal=0;
ProceduralMessageConsumerFn proceduralMessageConsumerOriginal=0;
typedef void* (__fastcall* ProceduralMessageNodeBirthFn)(
    void*,void*,void*,const GameWorld::SysMessage&);
ProceduralMessageNodeBirthFn proceduralMessageNodeBirthOriginal=0;

ProceduralMessageSnapshotState readProceduralMessageArgument(
    const GameWorld::SysMessage& m,ProceduralMessageArgument* out) {
    // Borrowed invocation storage only; no native constructors, hand helpers,
    // payload/pointee reads, GameWorld access, or queue traversal.
    __try {
        out->message=(int)m.msg;
        out->target[0]=(unsigned int)m.target.type;
        out->target[1]=m.target.container;
        out->target[2]=m.target.containerSerial;
        out->target[3]=m.target.index;
        out->target[4]=m.target.serial;
        out->from[0]=(unsigned int)m.from.type;
        out->from[1]=m.from.container;
        out->from[2]=m.from.containerSerial;
        out->from[3]=m.from.index;
        out->from[4]=m.from.serial;
        out->on=m.on;
        out->number=m.number;
        out->dataPresent=m.data!=0;
        return PROC_MESSAGE_COMPLETE;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        memset(out,0,sizeof(*out));
        return PROC_MESSAGE_FAULT;
    }
}

bool proceduralMessageBody(const unsigned char* code,size_t size,u64 expected) {
    MEMORY_BASIC_INFORMATION page={0};
    if (!code || !size ||
        VirtualQuery(code,&page,sizeof(page))!=sizeof(page) ||
        page.State!=MEM_COMMIT || page.AllocationBase!=GetModuleHandleW(0) ||
        (page.Protect&(PAGE_GUARD|PAGE_NOACCESS)) ||
        !(page.Protect&(PAGE_EXECUTE|PAGE_EXECUTE_READ|
                        PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY)) ||
        size>page.RegionSize ||
        (uintptr_t)code-(uintptr_t)page.BaseAddress>page.RegionSize-size)
        return false;
    __try {
        u64 hash=14695981039346656037ui64;
        for (size_t i=0;i<size;++i) {
            hash^=code[i]; hash*=1099511628211ui64;
        }
        return hash==expected;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}

const unsigned char* proceduralMessageRelative(const unsigned char* instruction) {
    int displacement=0;
    memcpy(&displacement,instruction+1,sizeof(displacement));
    return instruction+5+displacement;
}

intptr_t proceduralMessageNodeBirthAddress(intptr_t normal,intptr_t urgent) {
    // Resolve only exact reference bodies/edges from SDK entry points, before
    // installing their detours. Never chase foreign detours or guessed RVAs.
    const unsigned char* back=reinterpret_cast<const unsigned char*>(normal);
    const unsigned char* front=reinterpret_cast<const unsigned char*>(urgent);
    if (!proceduralMessageBody(back,12,0x12b511cbc7d49f49ui64) ||
        !proceduralMessageBody(front,12,0x031693a77cf90325ui64)) return 0;
    const unsigned char* backThunk=proceduralMessageRelative(back+7);
    const unsigned char* frontThunk=proceduralMessageRelative(front+7);
    if (!proceduralMessageBody(backThunk,5,0xd91254c5d4c0fcb6ui64) ||
        !proceduralMessageBody(frontThunk,5,0x07afd297896ce984ui64)) return 0;
    back=proceduralMessageRelative(backThunk);
    front=proceduralMessageRelative(frontThunk);
    if (!proceduralMessageBody(back,110,0xf3c7701c7fb4c7b4ui64) ||
        !proceduralMessageBody(front,113,0x112df6c72a10cb14ui64)) return 0;
    const unsigned char* nodeThunk=proceduralMessageRelative(back+0x1f);
    if (nodeThunk!=proceduralMessageRelative(front+0x22) ||
        !proceduralMessageBody(nodeThunk,5,0x212453a7e2fd2761ui64)) return 0;
    const unsigned char* node=proceduralMessageRelative(nodeThunk);
    if (!proceduralMessageBody(node,113,0xf5a4326540d5dca2ui64)) return 0;
    // The common builder forwards its borrowed R9 as source R8 to this exact
    // adapter, which copies all native SysMessage primitive fields and hand
    // storage. This pins the source layout for bypassing callers too.
    const unsigned char* constructThunk=proceduralMessageRelative(node+0x54);
    if (!proceduralMessageBody(constructThunk,5,0x6aa4c4d7be974260ui64) ||
        !proceduralMessageBody(proceduralMessageRelative(constructThunk),
            120,0x47fa593830b356b7ui64)) return 0;
    return reinterpret_cast<intptr_t>(node);
}

void* __fastcall proceduralMessageNodeBirthHook(void* list,void* next,void* previous,
                                                const GameWorld::SysMessage& m) {
    ProceduralMessageNodeBirthSnapshot snapshot={0};
    snapshot.nativeList=list;
    snapshot.threadId=GetCurrentThreadId();
    snapshot.uptimeMs=GetTickCount64();
    snapshot.state=readProceduralMessageArgument(m,&snapshot.argument);
    snapshot.callerCount=CaptureStackBackTrace(1,8,snapshot.callers,0);
    AcquireSRWLockExclusive(&proceduralMessageLock);
    ++proceduralMessageObservation.nodeBirthHookCalls;
    proceduralMessageObservation.lastNodeBirth=snapshot;
    ReleaseSRWLockExclusive(&proceduralMessageLock);
    // Allocation/construction can throw; linking/count publication happens in
    // the caller later. Preserve all arguments, pointer result and exceptions.
    return proceduralMessageNodeBirthOriginal(list,next,previous,m);
}

void recordProceduralMessageProducer(GameWorld* gw,const GameWorld::SysMessage& m,
                                     unsigned int method) {
    ProceduralMessageProducerSnapshot snapshot={0};
    snapshot.method=method;
    snapshot.threadId=GetCurrentThreadId();
    snapshot.nativeWorld=gw;
    snapshot.uptimeMs=GetTickCount64();
    snapshot.state=readProceduralMessageArgument(m,&snapshot.argument);
    AcquireSRWLockExclusive(&proceduralMessageLock);
    ++proceduralMessageObservation.producerHookCalls[method-1];
    // Publish one whole POD snapshot (or explicit fault), never partial fields.
    // Last means publication order, not native queue/admission order.
    proceduralMessageObservation.lastProducer=snapshot;
    ReleaseSRWLockExclusive(&proceduralMessageLock);
}

void __fastcall proceduralMessageHook(GameWorld* gw,const GameWorld::SysMessage& m) {
    recordProceduralMessageProducer(gw,m,1);
    proceduralMessageOriginal(gw,m);
}
void __fastcall proceduralMessageUrgentHook(GameWorld* gw,const GameWorld::SysMessage& m) {
    recordProceduralMessageProducer(gw,m,2);
    proceduralMessageUrgentOriginal(gw,m);
}
void __fastcall proceduralMessageNoDuplicatesHook(GameWorld* gw,const GameWorld::SysMessage& m) {
    recordProceduralMessageProducer(gw,m,3);
    proceduralMessageNoDuplicatesOriginal(gw,m);
}

void recordProceduralMessageConsumer(GameWorld* gw,bool returned) {
    const unsigned int threadId=GetCurrentThreadId();
    AcquireSRWLockExclusive(&proceduralMessageLock);
    if (returned) {
        ++proceduralMessageObservation.consumerNormalReturnHookCalls;
        proceduralMessageObservation.consumerReturnThreadId=threadId;
        proceduralMessageObservation.consumerReturnWorld=gw;
    } else {
        ++proceduralMessageObservation.consumerEntryHookCalls;
        proceduralMessageObservation.consumerEntryThreadId=threadId;
        proceduralMessageObservation.consumerEntryWorld=gw;
    }
    ReleaseSRWLockExclusive(&proceduralMessageLock);
}
void __fastcall proceduralMessageConsumerHook(GameWorld* gw) {
    recordProceduralMessageConsumer(gw,false);
    // Originals are outside every observation lock and exception fence. Never
    // manufacture processing, catch native exceptions, or infer queue drainage.
    proceduralMessageConsumerOriginal(gw);
    recordProceduralMessageConsumer(gw,true);
}
} // namespace

unsigned int installProceduralMessageDiagnosticHooks() {
    AcquireSRWLockExclusive(&proceduralMessageLock);
    if (proceduralMessageObservation.installAttempted) {
        const unsigned int mask=proceduralMessageObservation.installedMask;
        ReleaseSRWLockExclusive(&proceduralMessageLock);
        return mask;
    }
    proceduralMessageObservation.installAttempted=true;
    ReleaseSRWLockExclusive(&proceduralMessageLock);
    const intptr_t addresses[4]={
        KenshiLib::GetRealAddress(&GameWorld::sysMessage),
        KenshiLib::GetRealAddress(&GameWorld::sysMessageUrgent),
        KenshiLib::GetRealAddress(&GameWorld::sysMessage_noDuplicates),
        KenshiLib::GetRealAddress(&GameWorld::processSysMessages)
    };
    const intptr_t nodeBirth=proceduralMessageNodeBirthAddress(addresses[0],addresses[1]);
    void* detours[4]={(void*)&proceduralMessageHook,(void*)&proceduralMessageUrgentHook,
        (void*)&proceduralMessageNoDuplicatesHook,(void*)&proceduralMessageConsumerHook};
    void** originals[4]={(void**)&proceduralMessageOriginal,(void**)&proceduralMessageUrgentOriginal,
        (void**)&proceduralMessageNoDuplicatesOriginal,(void**)&proceduralMessageConsumerOriginal};
    for (unsigned int i=0;i<4;++i) {
        if (addresses[i] &&
            KenshiLib::AddHook(addresses[i],detours[i],originals[i])==KenshiLib::SUCCESS) {
            AcquireSRWLockExclusive(&proceduralMessageLock);
            proceduralMessageObservation.installedMask|=1u<<i;
            ReleaseSRWLockExclusive(&proceduralMessageLock);
        }
    }
    if (nodeBirth &&
        KenshiLib::AddHook(nodeBirth,(void*)&proceduralMessageNodeBirthHook,
            (void**)&proceduralMessageNodeBirthOriginal)==KenshiLib::SUCCESS &&
        proceduralMessageNodeBirthOriginal) {
        AcquireSRWLockExclusive(&proceduralMessageLock);
        proceduralMessageObservation.installedMask|=16;
        ReleaseSRWLockExclusive(&proceduralMessageLock);
    }
    AcquireSRWLockExclusive(&proceduralMessageLock);
    proceduralMessageObservation.installFinished=true;
    const unsigned int mask=proceduralMessageObservation.installedMask;
    ReleaseSRWLockExclusive(&proceduralMessageLock);
    return mask;
}

void observeProceduralMessageHooks(ProceduralMessageHookObservation* out) {
    if (!out) return;
    AcquireSRWLockExclusive(&proceduralMessageLock);
    *out=proceduralMessageObservation;
    ReleaseSRWLockExclusive(&proceduralMessageLock);
}

void observeProceduralQueue(GameWorld* gw, ProceduralQueueObservation* out) {
    if (!out) return;
    memset(out,0,sizeof(*out));
    if (!gw) { out->fault=true; return; }
    // Installed native processSysMessages uses head [world+0x5c8] and count
    // [world+0x5d0]. Read those slots only; never follow the head or a node.
    // This checks scalar SDK layout, not concurrent ownership or row safety.
    const unsigned char* bytes=reinterpret_cast<const unsigned char*>(gw);
    __try {
        out->sdkListOffset=(unsigned int)(
            reinterpret_cast<const unsigned char*>(&gw->sysMessageList)-bytes);
        out->sdkListBytes=(unsigned int)sizeof(gw->sysMessageList);
        out->sdkMessageBytes=(unsigned int)sizeof(GameWorld::SysMessage);
        out->countBefore=(u64)gw->sysMessageList.size();
        out->nativeHeadSlot=*reinterpret_cast<void* const*>(bytes+0x5c8);
        out->nativeCountSlot=*reinterpret_cast<const u64*>(bytes+0x5d0);
        out->frameSpeed=gw->frameSpeedMult;
        out->paused=gw->paused;
        out->countAfter=(u64)gw->sysMessageList.size();
        out->unstable=out->countBefore!=out->countAfter;
        out->overflow=out->countBefore>0xffffffffULL || out->countAfter>0xffffffffULL;
        out->scalarLayoutConsistent=out->sdkListOffset==0x5c8 &&
            out->nativeHeadSlot!=0 && out->nativeCountSlot==out->countBefore &&
            out->nativeCountSlot==out->countAfter;
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->fault=true; }
}
#endif

// ---- Money + vendor trading (protocol 52 pool) -------------------------------

namespace {
// The PLAYER's wallet: the single pool the HUD shows and the economy spends
// from, which hangs off the player FACTION rather than any squad (see the
// Engine.h note - the per-platoon wallet below reads 0 for player tabs).
// Caller holds SEH.
Ownerships* playerWalletOf(GameWorld* gw) {
    if (!gw || !gw->player) return 0;
    Faction* f = gw->player->getFaction();
    if (!f) return 0;
    return f->factionOwnerships;
}

// Ownerships block (the wallet) of the platoon containing 'c', or 0. The chain
// Character -> ActivePlatoon (getPlatoon) -> Platoon (::me) -> Ownerships is all
// engine-owned pointers; caller holds SEH.
Ownerships* walletOf(Character* c) {
    if (!c || !g_getPlatoonFn) return 0;
    ActivePlatoon* ap = g_getPlatoonFn(c);
    if (!ap) return 0;
    Platoon* p = ap->me;
    if (!p) return 0;
    return &p->ownerships;
}

// The vendor's trader Character: the raw member first, the engine accessor as
// fallback (the member read null on every enumerated vendor, run 103547).
// Caller holds SEH.
Character* traderOf(ShopTrader* st) {
    if (!st) return 0;
    Character* t = st->trader;
    if (!t && g_shopGetTraderFn) t = g_shopGetTraderFn(st);
    return t;
}
} // namespace

unsigned int listVendorsNear(GameWorld* gw, VendorRead* out, unsigned int maxOut,
                             float radius) {
    if (!gw || !gw->player || !out || maxOut == 0 || !g_getObjsFn) return 0;
    unsigned int n = 0;
    __try {
        if (gw->player->playerCharacters.size() == 0) return 0;
        Character* ld = gw->player->playerCharacters[0];
        if (!ld) return 0;
        Ogre::Vector3 center = ld->getPosition();
        g_npcQuery.clear();
        g_getObjsFn(gw, &g_npcQuery, &center, radius, SHOP_TRADER_CLASS, 64, 0);
        unsigned int total = g_npcQuery.size();
        for (unsigned int i = 0; i < total && n < maxOut; ++i) {
            RootObject* o = g_npcQuery[i]; if (!o) continue;
            VendorRead& v = out[n];
            memset(&v, 0, sizeof(v));
            if (!readObjectHand(o, v.hand)) continue;
            v.money = -1; v.stock = -1; v.qty = -1; v.src = 0;
            __try { v.money = o->getMoney(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            __try {
                Ogre::Vector3 p = o->getPosition();
                v.x = p.x; v.y = p.y; v.z = p.z;
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            __try {
                // Two candidate stock containers (run 101952/103018 finding): the
                // ShopTrader's own aggregated Inventory is LAZY (null until the
                // trade UI opens), while the trader CHARACTER's inventory is a
                // regular, always-present container. Read whichever answers; the
                // trader's save-stable hand is also the cross-client vendor
                // identity (the ShopTrader wrapper's serial is runtime-minted).
                ShopTrader* st = static_cast<ShopTrader*>(o);
                GameData* gd = 0;
                __try { gd = o->getGameData(); } __except (EXCEPTION_EXECUTE_HANDLER) { gd = 0; }
                if (gd) {
                    strncpy(v.sid, gd->stringID.c_str(), sizeof(v.sid) - 1);
                    v.sid[sizeof(v.sid) - 1] = '\0';
                }
                Inventory* inv = invOf(o);
                if (inv) v.src = 1;
                Character* trader = traderOf(st);
                if (trader) {
                    readObjectHand(static_cast<RootObject*>(trader), v.traderHand);
                    if (!inv) {
                        inv = invOf(static_cast<RootObject*>(trader));
                        if (inv) v.src = 2;
                    }
                }
                if (inv) {
                    InvItemEntry ent[96];
                    unsigned int ne = readInvItems(inv, ent, 0, 96);
                    int q = 0;
                    for (unsigned int e = 0; e < ne; ++e)
                        q += (ent[e].quantity < 1) ? 1 : (int)ent[e].quantity;
                    v.stock = (int)ne; v.qty = q;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            ++n;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return n; }
    return n;
}

bool readPlayerWallet(GameWorld* gw, int* outMoney) {
    if (outMoney) *outMoney = -1;
    if (!gw || !outMoney || !g_ownGetMoneyFn) return false;
    __try {
        Ownerships* ow = playerWalletOf(gw);
        if (!ow) return false;
        *outMoney = g_ownGetMoneyFn(ow);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool writePlayerWallet(GameWorld* gw, int money) {
    if (!gw || money < 0 || !g_ownSetMoneyFn) return false;
    __try {
        Ownerships* ow = playerWalletOf(gw);
        if (!ow) return false;
        g_ownSetMoneyFn(ow, money);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool readWalletByHand(const unsigned int mHand[5], int* outMoney) {
    if (outMoney) *outMoney = -1;
    if (!mHand || !outMoney || !g_ownGetMoneyFn) return false;
    Character* c = resolveCharByHand(mHand[3], mHand[4], mHand[0], mHand[1], mHand[2]);
    if (!c) return false;
    __try {
        Ownerships* ow = walletOf(c);
        if (!ow) return false;
        *outMoney = g_ownGetMoneyFn(ow);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool writeWalletByHand(const unsigned int mHand[5], int money) {
    if (!mHand || money < 0 || !g_ownSetMoneyFn) return false;
    Character* c = resolveCharByHand(mHand[3], mHand[4], mHand[0], mHand[1], mHand[2]);
    if (!c) return false;
    __try {
        Ownerships* ow = walletOf(c);
        if (!ow) return false;
        g_ownSetMoneyFn(ow, money);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ---- Protocol 23 phase 0: recruitment probe ---------------------------------

int probeRecruit(GameWorld* gw, bool runtimeSubject,
                 unsigned int outHandBefore[5], unsigned int outHandAfter[5],
                 float radius) {
    if (outHandBefore) memset(outHandBefore, 0, 5 * sizeof(unsigned int));
    if (outHandAfter)  memset(outHandAfter,  0, 5 * sizeof(unsigned int));
    if (!gw || !gw->player) return -1;
    Character* subject = 0;
    if (runtimeSubject) {
        // A recruit fixture must begin outside the player faction. The generic
        // editor spawn can already belong to the player's default platoon.
        unsigned int fresh[1][5] = { 0 };
        if (spawnRuntimeSquad(gw, 1, fresh) == 1)
            subject = resolveCharByHand(fresh[0][3], fresh[0][4], fresh[0][0],
                fresh[0][1], fresh[0][2]);
        if (subject && isPlayerSquad(gw, static_cast<RootObject*>(subject))) {
            coop::logLine("[recruit] probe fixture refused player-faction spawn");
            return 0;
        }
    } else {
        // Baked leg: the nearest world NPC (save-stable hand both clients
        // share - the bar-recruit regime). First non-player body in 60 u.
        if (!g_getCharsFn) return -1;
        __try {
            if (gw->player->playerCharacters.size() == 0) return -1;
            Character* ld = gw->player->playerCharacters[0];
            if (!ld) return -1;
            Ogre::Vector3 center = ld->getPosition();
            g_npcQuery.clear();
            g_getCharsFn(gw, &g_npcQuery, &center, radius, radius, 30.0f, 32, 32, 0);
            unsigned int total = g_npcQuery.size();
            for (unsigned int i = 0; i < total; ++i) {
                RootObject* o = g_npcQuery[i];
                if (!o || isPlayerSquad(gw, o)) continue;
                // Never pick a PEER-DRIVEN body (it sits in the AI-suspend set
                // every driven tick): with recruit sync on, the deterministic
                // nearest-NPC pick would otherwise select the same bar NPC the
                // peer already recruited - its local copy is re-keyed to the
                // peer's stream hand here, and double-recruiting it collides
                // both sides' ownership on one hand (run 120738).
                if (g_aiSuspended.find(static_cast<Character*>(o)) != g_aiSuspended.end())
                    continue;
                subject = static_cast<Character*>(o);
                break;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    }
    if (!subject) {
        if (runtimeSubject) {
            coop::logLine("[recruit] probe no-subject (spawn failed)");
        } else {
            char b[80]; _snprintf(b, sizeof(b) - 1,
                "[recruit] probe no-subject (no world NPC in %.0fu)", radius);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        return 0;
    }
    __try {
        if (outHandBefore) readObjectHand(static_cast<RootObject*>(subject), outHandBefore);
        bool ok = recruitNpc(gw, subject);
        // The AFTER hand is the identity evidence: recruit re-containers the
        // body into a player platoon, so the CONTAINER fields change - the
        // question is whether index/serial survive (peer-resolvable) or not.
        if (outHandAfter) readObjectHand(static_cast<RootObject*>(subject), outHandAfter);
        return ok ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[recruit] probe SEH-except");
        return -1;
    }
}

bool joinPlayerSquadAt(GameWorld* gw, Character* c, const unsigned int newHand[5]) {
    if (!gw || !gw->player || !c || !newHand ||
        !g_playerFactionFn || !g_getPlatoonFn)
        return false;
    __try {
        // Idempotent, but tab-aware: skip only when the body is ALREADY a member
        // AND already sits in the target tab (echoed edge / already inserted). A
        // transfer moves an existing member to a DIFFERENT tab, so a bare
        // "already a member" guard would wrongly skip the re-container.
        unsigned int ch[5];
        if (readObjectHand(static_cast<RootObject*>(c), ch) &&
            ch[1] == newHand[1] && ch[2] == newHand[2] &&
            isPlayerSquad(gw, static_cast<RootObject*>(c)))
            return true;
        Faction* f = g_playerFactionFn(gw->player);
        if (!f) return false;
        // Case A (the norm - recruit_sync showed tabKnown=1): resolve the target
        // platoon by the reported container serial among existing squad members,
        // so the inserted body lands in the SAME tab the recruiter used and its
        // hand container matches the streamed key.
        ActivePlatoon* target = 0;
        unsigned int pc = gw->player->playerCharacters.size();
        for (unsigned int i = 0; i < pc; ++i) {
            Character* m = gw->player->playerCharacters[i];
            if (!m) continue;
            unsigned int mh[5];
            if (!readObjectHand(static_cast<RootObject*>(m), mh)) continue;
            if (mh[1] == newHand[1] && mh[2] == newHand[2]) {
                target = g_getPlatoonFn(m);
                break;
            }
        }
        // No leader-tab dump. Dumping a peer-owned body into Безымянные_0
        // is how dismissing someone else's unit "gives" them to player 1/2.
        if (!target) return false;
        // setFaction (probe lever 1, the header-documented re-platoon path):
        // moves 'c' into the player faction + target platoon WITHOUT touching
        // PlayerInterface::recruit, so the recruit detour never fires and no
        // spurious edge echoes back to the author. PlayerInterface::
        // playerCharacters refreshes on a later engine tick, so DON'T re-check
        // isPlayerSquad here (it reads false the same frame - a misleading
        // false negative); reaching setFaction with a resolved platoon IS the
        // success signal.
        c->setFaction(f, target);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool leavePlayerSquad(GameWorld* gw, Character* c) {
    if (!gw || !c) return false;
    __try {
        if (!isPlayerSquad(gw, static_cast<RootObject*>(c))) return true;
        Faction* other = findNearbyNonPlayerFaction(gw);
        if (!other) return false;
        c->setFaction(other, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

unsigned int listPlayerRelations(GameWorld* gw, FactionRead* out, unsigned int maxOut) {
    if (!gw || !out || maxOut == 0 || !g_relGetFn) return 0;
    unsigned int n = 0;
    __try {
        if (!gw->player || !gw->factionMgr) return 0;
        Faction* pf = gw->player->getFaction();
        if (!pf || !pf->relations) return 0;
        lektor<Faction*>& all = gw->factionMgr->participants;
        unsigned int total = all.size();
        for (unsigned int i = 0; i < total && n < maxOut; ++i) {
            Faction* f = all[i];
            if (!f || f == pf || f->notARealFaction || !f->relations) continue;
            FactionRead& r = out[n];
            memset(&r, 0, sizeof(r));
            facSidOf(f, r.sid, sizeof(r.sid));
            if (r.sid[0] == '\0') continue; // no GameData = not addressable cross-client
            strncpy(r.name, f->name.c_str(), sizeof(r.name) - 1);
            r.name[sizeof(r.name) - 1] = '\0';
            // BOTH rows: the player's table toward them AND their table toward
            // the player - the probe must show which side guard aggro consults
            // (and whether the engine keeps them mirrored).
            r.usToThem = g_relGetFn(pf->relations, f);
            r.themToUs = g_relGetFn(f->relations, pf);
            r.enemy      = g_relIsEnemyFn ? (g_relIsEnemyFn(pf->relations, f) ? 1 : 0) : -1;
            r.enemyRecip = g_relIsEnemyFn ? (g_relIsEnemyFn(f->relations, pf) ? 1 : 0) : -1;
            r.ally       = g_relIsAllyFn  ? (g_relIsAllyFn(pf->relations, f)  ? 1 : 0) : -1;
            ++n;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return n; }
    return n;
}

// std::string construction cannot share a frame with __try (C2712), so the
// sid -> Faction* lookup lives in this unguarded shim (the callee is guarded).
static Faction* factionBySidC(GameWorld* gw, const char* sid) {
    std::string s(sid);
    return factionBySidGuarded(gw, &s);
}

bool readRelationBySid(GameWorld* gw, const char* sid, float* outUs, float* outThem) {
    if (outUs)   *outUs   = -999.0f;
    if (outThem) *outThem = -999.0f;
    if (!gw || !sid || !g_relGetFn) return false;
    __try {
        if (!gw->player) return false;
        Faction* pf = gw->player->getFaction();
        if (!pf || !pf->relations) return false;
        Faction* f = factionBySidC(gw, sid);
        if (!f || !f->relations) return false;
        if (outUs)   *outUs   = g_relGetFn(pf->relations, f);
        if (outThem) *outThem = g_relGetFn(f->relations, pf);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool writeRelationBySid(GameWorld* gw, const char* sid, float value, bool reciprocal,
                        float* outBefore, float* outAfter) {
    if (outBefore) *outBefore = -999.0f;
    if (outAfter)  *outAfter  = -999.0f;
    if (!gw || !sid || !g_relGetFn || !g_relSetFn) return false;
    __try {
        if (!gw->player) return false;
        Faction* pf = gw->player->getFaction();
        if (!pf || !pf->relations) return false;
        Faction* f = factionBySidC(gw, sid);
        if (!f || !f->relations) return false;
        if (outBefore) *outBefore = g_relGetFn(pf->relations, f);
        g_relSetFn(pf->relations, f, value);
        // The reciprocal row (their table toward the player) is what THEIR AI
        // consults; the probe writes both so the evidence covers either design.
        if (reciprocal) g_relSetFn(f->relations, pf, value);
        if (outAfter) *outAfter = g_relGetFn(pf->relations, f);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[fac] write SEH-except");
        return false;
    }
}

bool installFactionHooks() {
    typedef void (FactionRelations::*EvMemFn)(Faction*, FactionRelations::FactionEvent, float);
    typedef void (FactionRelations::*AmtMemFn)(Faction*, float, float);
    intptr_t evAddr = KenshiLib::GetRealAddress(
        static_cast<EvMemFn>(&FactionRelations::_NV_affectRelations));
    intptr_t amtAddr = KenshiLib::GetRealAddress(
        static_cast<AmtMemFn>(&FactionRelations::_NV_affectRelations));
    bool ok = true;
    if (!evAddr || KenshiLib::AddHook(evAddr, (void*)&affectRelEv_hook,
                                      (void**)&g_affectEvOrig) != KenshiLib::SUCCESS)
        ok = false;
    if (!amtAddr || KenshiLib::AddHook(amtAddr, (void*)&affectRelAmt_hook,
                                       (void**)&g_affectAmtOrig) != KenshiLib::SUCCESS)
        ok = false;
    return ok;
}

unsigned int drainFactionDeltas(FactionDelta* out, unsigned int maxOut) {
    unsigned int n = 0;
    for (unsigned int i = 0; i < g_facDeltas.size() && n < maxOut; ++i, ++n) {
        const FactionDeltaRec& r = g_facDeltas[i];
        memcpy(out[n].meSid,   r.meSid,   sizeof(out[n].meSid));
        memcpy(out[n].whomSid, r.whomSid, sizeof(out[n].whomSid));
        out[n].isEvent = r.isEvent; out[n].ev = r.ev;
        out[n].amount = r.amount; out[n].mult = r.mult; out[n].after = r.after;
    }
    g_facDeltas.clear();
    return n;
}

// ---- Protocol 26: door/gate state --------------------------------------------

// DoorLock is opaque in KenshiLib. Derive its engaged-flag offset from the
// resolved native unlockDoor entry instead of assuming a chest is DoorStuff.
// Kenshi 1.0.65: mov rax,[rcx+370h]; mov byte ptr [rax+20h],0.
// Reject a different instruction layout rather than writing an unverified ABI.
static int buildingLockFlagOffset() {
    static int offset = -2;
    if (offset != -2) return offset;
    if (!g_doorUnlockFn) return -1;
    const unsigned char* code = reinterpret_cast<const unsigned char*>(g_doorUnlockFn);
    static const unsigned char receiver[] = { 0x48, 0x8b, 0x81, 0x70, 0x03, 0, 0 };
    offset = -1;
    if (memcmp(code, receiver, sizeof(receiver)) == 0 &&
        code[7] == 0xc6 && code[8] == 0x40 && code[10] == 0)
        offset = code[9];
    else
        coop::logLine("[door] container lock ABI unavailable: native unlock layout differs");
    return offset;
}

static DoorLock* containerDoorLock(Building* b) {
    if (!b || b->imADoor || buildingLockFlagOffset() < 0) return 0;
    DoorLock* lock = b->getDoorLock();
    // Native DoorStuff::isLocked also requires positive lock difficulty.
    return lock && *reinterpret_cast<const int*>(lock) > 0 ? lock : 0;
}

// One row for the door/lock channel. Only real doors have openness, a door
// index, or a DoorStuff layout; a chest carries just its native DoorLock.
// Callers hold the SEH frame.
static void fillDoorRead(Building* b, DoorRead* r, DoorLock* containerLock = 0) {
    memset(r, 0, sizeof(*r));
    readObjectHand(static_cast<RootObject*>(b), r->hand);
    Ogre::Vector3 p = b->getPosition();
    r->x = p.x; r->y = p.y; r->z = p.z;
    r->state = -1;
    r->doorIndex = -1;
    if (b->imADoor) {
        DoorStuff* d = static_cast<DoorStuff*>(b);
        DoorState st = d->state;
        r->state = (int)st;
        r->open = (st == DOORSTATE_OPEN || st == DOORSTATE_OPENING) ? 1 : 0;
        r->hasLock = d->doorLock ? 1 : 0;
        r->locked = (r->hasLock && g_doorIsLockedFn && g_doorIsLockedFn(d)) ? 1 : 0;
        Building* par = d->parent;
        if (par) {
            readObjectHand(static_cast<RootObject*>(par), r->parentHand);
            unsigned int nd = par->doors.size();
            for (unsigned int i = 0; i < nd; ++i) {
                if (par->doors[i] == b) {
                    r->doorIndex = (int)i;
                    break;
                }
            }
        }
    } else if (containerLock) {
        r->hasLock = 1;
        r->locked = reinterpret_cast<const unsigned char*>(containerLock)[buildingLockFlagOffset()] ? 1 : 0;
    }
    GameData* gd = b->getGameData();
    if (gd) {
        strncpy(r->name, gd->name.c_str(), sizeof(r->name) - 1);
        r->name[sizeof(r->name) - 1] = '\0';
        // Town gates are DoorStuff too; the name carries the distinction well
        // enough for diagnostics without touching the isGate vtable slot.
        r->gate = b->imADoor && ciContains(r->name, "gate") ? 1 : 0;
    }
}

static void appendDoorRead(Building* b, bool doorsOnly, DoorRead* out,
                           unsigned int maxOut, unsigned int* count) {
    if (!b || *count >= maxOut || (doorsOnly && !b->imADoor)) return;
    DoorLock* lock = b->imADoor ? 0 : containerDoorLock(b);
    if (!b->imADoor && !lock) return;
    unsigned int h[5];
    if (!readObjectHand(static_cast<RootObject*>(b), h)) return;
    for (unsigned int k = 0; k < *count; ++k)
        if (memcmp(out[k].hand, h, sizeof(h)) == 0) return;
    fillDoorRead(b, &out[*count], lock);
    ++*count;
}

unsigned int enumDoorsNear(GameWorld* gw, float radius, DoorRead* out, unsigned int maxOut,
                           bool doorsOnly) {
    if (!gw || !out || maxOut == 0 || !g_getObjsFn || !g_doorIsLockedFn) return 0;
    unsigned int n = 0;
    __try {
        Ogre::Vector3 centers[4];
        unsigned int nc = interestCenters(gw, centers);
        if (nc == 0) return 0;
        for (unsigned int ci = 0; ci < nc; ++ci) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &centers[ci], radius, BUILDING, 256, 0);
            unsigned int total = g_npcQuery.size();
            for (unsigned int i = 0; i < total && n < maxOut; ++i) {
                RootObject* o = g_npcQuery[i];
                if (!o) continue;
                Building* b = static_cast<Building*>(o);
                appendDoorRead(b, doorsOnly, out, maxOut, &n);
                // Native doors are children of the queried building and need
                // not themselves be returned by the spatial BUILDING query.
                if (!b->imADoor) {
                    unsigned int nd = b->doors.size();
                    for (unsigned int di = 0; di < nd && n < maxOut; ++di)
                        appendDoorRead(b->doors[di], doorsOnly, out, maxOut, &n);
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return n; }
    return n;
}

bool readDoorByHand(const unsigned int dHand[5], DoorRead* out) {
    if (!dHand || !out || dHand[0] != (unsigned int)BUILDING) return false;
    RootObject* ro = resolveObjectByHand(dHand);
    if (!ro) return false;
    __try {
        Building* b = static_cast<Building*>(ro);
        DoorLock* lock = b->imADoor ? 0 : containerDoorLock(b);
        if (!b->imADoor && !lock) return false;
        fillDoorRead(b, out, lock);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool writeDoorByHand(const unsigned int dHand[5], int wantOpen, int wantLocked,
                     DoorRead* outAfter) {
    if (outAfter) memset(outAfter, 0, sizeof(*outAfter));
    if (!dHand || dHand[0] != (unsigned int)BUILDING) return false;
    RootObject* ro = resolveObjectByHand(dHand);
    if (!ro) return false;
    __try {
        Building* b = static_cast<Building*>(ro);
        if (!b->imADoor) {
            DoorLock* lock = containerDoorLock(b);
            if (!lock || wantLocked < 0) return false;
            reinterpret_cast<unsigned char*>(lock)[buildingLockFlagOffset()] = wantLocked ? 1 : 0;
            if (outAfter) fillDoorRead(b, outAfter, lock);
            return true;
        }
        if (!g_doorOpenFn || !g_doorCloseFn) return false;
        DoorStuff* d = static_cast<DoorStuff*>(b);
        if (wantLocked >= 0 && d->doorLock && g_doorLockFn && g_doorUnlockFn) {
            int curLocked = (g_doorIsLockedFn && g_doorIsLockedFn(d)) ? 1 : 0;
            if (wantLocked != curLocked) {
                if (wantLocked) g_doorLockFn(d); else g_doorUnlockFn(d);
            }
        }
        DoorState st = d->state;
        int curOpen = (st == DOORSTATE_OPEN || st == DOORSTATE_OPENING) ? 1 : 0;
        if (wantOpen >= 0 && wantOpen != curOpen) {
            // The native open action accepts CLOSED, not CLOSING. Its force-open
            // fallback changes only the amount: resetting it while CLOSING
            // prevents native update from ever finishing. Complete that close
            // through the native API, then start an ordinary opening.
            bool ok = wantOpen ? g_doorOpenFn(d) : g_doorCloseFn(d);
            if (!ok) {
                if (wantOpen && st == DOORSTATE_CLOSING) {
                    if (g_doorForceCloseFn && g_doorForceCloseFn(d))
                        g_doorOpenFn(d);
                } else if (wantOpen && g_doorForceOpenFn) g_doorForceOpenFn(d);
                else if (!wantOpen && g_doorForceCloseFn) g_doorForceCloseFn(d);
            }
        }
        if (outAfter) fillDoorRead(d, outAfter);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[door] write SEH-except");
        return false;
    }
}

#ifdef KENSHICOOP_HARNESS
bool prepareNativeLockpickFixture(GameWorld* gw, Character* actor,
    const unsigned int target[5], unsigned int parent[5], bool stageActor) {
    if (parent) memset(parent, 0, sizeof(unsigned int) * 5);
    if (!gw || !actor || !target || target[0] != (unsigned int)BUILDING) return false;
    RootObject* object = resolveObjectByHand(target);
    if (!object) return false;
    __try {
        Building* chest = static_cast<Building*>(object);
        if (!containerDoorLock(chest)) return false;
        Faction* player = gw->player ? gw->player->getFaction() : 0;
        if (!player) return false;
        // Both ownership boundaries matter: an owned chest inside an NPC home
        // still makes the actor trespass. No relations or NPC AI are changed.
        const hand& inside = chest->isIndoors();
        unsigned int insideHand[5] = { (unsigned int)inside.type, inside.container,
            inside.containerSerial, inside.index, inside.serial };
        if (inside.index || inside.serial) {
            RootObject* enclosing = resolveObjectByHand(insideHand);
            if (!enclosing || inside.type != BUILDING) return false;
            DeedRead deed;
            if (!writeDeedByHand(gw, insideHand, 1, "", &deed) || !deed.owned ||
                static_cast<Building*>(enclosing)->owner != player) return false;
            if (parent) memcpy(parent, insideHand, sizeof(insideHand));
        }
        DeedRead deed;
        if (!writeDeedByHand(gw, target, 1, "", &deed) || !deed.owned ||
            chest->owner != player) return false;
        if (stageActor) {
            if (!actor->body) return false;
            const u16 state = readBodyState(actor);
            if (bodyDownNotCrawling(state) || bodyIsCarried(state) ||
                bodyInFurniture(state) || bodyProne(state) == PRONE_PLAYING_DEAD ||
                bodyProne(state) == PRONE_KO) return false;
            Ogre::Vector3 position = chest->getPosition();
            clearGoals(actor);
            if (!park(actor, position.x + 3.0f, position.y, position.z + 3.0f, 0.0f))
                return false;
        }
        cameraFocusOn(gw, actor);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Character::getLockpickChance is a zero-returning stub in native 1.0.65,
// despite its SDK name. It cannot certify or reject a real PICK_LOCK order.
bool orderNativeLockpick(Character* actor, const unsigned int target[5]) {
    if (!actor || !target || !g_addOrderFn) return false;
    RootObject* object = resolveObjectByHand(target);
    if (!object || target[0] != (unsigned int)BUILDING) return false;
    __try {
        if (!actor->body) return false;
        const u16 state = readBodyState(actor);
        if (bodyDownNotCrawling(state) || bodyIsCarried(state) ||
            bodyInFurniture(state) || bodyProne(state) == PRONE_PLAYING_DEAD ||
            bodyProne(state) == PRONE_KO) return false;
        Building* b = static_cast<Building*>(object);
        DoorLock* lock = b->getDoorLock();
        if (!lock) return false;
        DoorRead before;
        if (!readDoorByHand(target, &before) || !before.hasLock || before.locked != 1)
            return false;
        Ogre::Vector3 position = b->getPosition();
        g_addOrderFn(actor, b, PICK_LOCK, object, false, true, &position);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#endif

// ---- Protocol 54: property-deed (building ownership) sync -----------------

namespace {

// The PLAYER's faction (the owner pointer a bought building is moved to).
// Caller holds SEH.
Faction* playerFactionOf(GameWorld* gw) {
    if (!gw || !gw->player) return 0;
    return gw->player->getFaction();
}

// Does the player own this building? Two independent witnesses, either of which
// is sufficient: the building's owner FACTION pointer, and membership in the
// player faction's owned-object SET. The engine's buy path writes both, but a
// half-applied state (our own apply faulting between the two writes, or a mod
// touching one) must read as owned rather than silently un-owning it back.
// Caller holds SEH.
bool deedOwnedFlag(GameWorld* gw, Building* b) {
    if (!b) return false;
    Faction* pf = playerFactionOf(gw);
    if (pf && b->owner == pf) return true;
    if (g_ownIsOwnedFn) {
        Ownerships* ow = playerWalletOf(gw);
        if (ow && g_ownIsOwnedFn(ow, &b->handle)) return true;
    }
    return false;
}

// Fill the detail (non-identity) half of a DeedRead from a live Building.
// Caller holds SEH.
void fillDeedDetail(GameWorld* gw, Building* b, DeedRead* r) {
    RootObject* ro = static_cast<RootObject*>(b);
    r->resolved = 1;
    Ogre::Vector3 p = ro->getPosition();
    r->x = p.x; r->y = p.y; r->z = p.z;
    r->forSale = b->isForSale() ? 1 : 0;
    r->shop    = b->isAShop()   ? 1 : 0;
    if (b->owner) facSidOf(b->owner, r->ownerSid, sizeof(r->ownerSid));
    GameData* gd = ro->getGameData();
    if (gd) {
        strncpy(r->name, gd->name.c_str(), sizeof(r->name) - 1);
        r->name[sizeof(r->name) - 1] = '\0';
    }
}

// Fill a whole DeedRead from a live Building. Caller holds SEH.
void fillDeedRead(GameWorld* gw, Building* b, DeedRead* r) {
    memset(r, 0, sizeof(*r));
    r->forSale = -1; r->shop = -1;
    readObjectHand(static_cast<RootObject*>(b), r->hand);
    fillDeedDetail(gw, b, r);
    r->owned = deedOwnedFlag(gw, b) ? 1 : 0;
}

} // namespace

unsigned int enumOwnedBuildings(GameWorld* gw, DeedRead* out, unsigned int maxOut) {
    if (!gw || !out || maxOut == 0) return 0;
    unsigned int n = 0;
    __try {
        Ownerships* ow = playerWalletOf(gw);
        if (!ow) return 0;
        // Ownerships::stuff is the owned-object hand list add/removeOwnedObject
        // maintain and serialise() bakes into the save. It holds every owned
        // object kind, so filter to BUILDINGs by the hand's own type field - no
        // resolve needed, which is what lets an unloaded building still publish.
        unsigned int total = ow->stuff.size();
        for (unsigned int i = 0; i < total && n < maxOut; ++i) {
            const hand& h = ow->stuff[i];
            if (h.type != BUILDING) continue;
            DeedRead& r = out[n];
            memset(&r, 0, sizeof(r));
            r.hand[0] = (unsigned int)h.type;
            r.hand[1] = h.container;
            r.hand[2] = h.containerSerial;
            r.hand[3] = h.index;
            r.hand[4] = h.serial;
            // Set membership IS the ownership here; the detail fields are
            // best-effort and stay at their sentinels for an unloaded building.
            r.owned = 1; r.forSale = -1; r.shop = -1; r.resolved = 0;
            RootObject* ro = resolveObjectByHand(r.hand);
            if (ro) fillDeedDetail(gw, static_cast<Building*>(ro), &r);
            ++n;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return n; }
    return n;
}

unsigned int enumBuildingsNear(GameWorld* gw, float radius, DeedRead* out,
                               unsigned int maxOut) {
    if (!gw || !out || maxOut == 0 || !g_getObjsFn) return 0;
    unsigned int n = 0;
    __try {
        Ogre::Vector3 centers[4];
        unsigned int nc = interestCenters(gw, centers);
        if (nc == 0) return 0;
        for (unsigned int ci = 0; ci < nc; ++ci) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &centers[ci], radius, BUILDING, 256, 0);
            unsigned int total = g_npcQuery.size();
            for (unsigned int i = 0; i < total && n < maxOut; ++i) {
                RootObject* o = g_npcQuery[i];
                if (!o) continue;
                Building* b = static_cast<Building*>(o);
                // Doors are Buildings too and ride protocol 26; furniture and
                // interior props are never bought. Only whole structures.
                if (b->imADoor || b->isAnInteriorObject) continue;
                unsigned int h[5];
                if (!readObjectHand(o, h)) continue;
                bool dup = false; // the two interest spheres can overlap
                for (unsigned int k = 0; k < n; ++k)
                    if (out[k].hand[3] == h[3] && out[k].hand[4] == h[4] &&
                        out[k].hand[1] == h[1]) { dup = true; break; }
                if (dup) continue;
                fillDeedRead(gw, b, &out[n]);
                ++n;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return n; }
    return n;
}

bool readDeedByHand(GameWorld* gw, const unsigned int bHand[5], DeedRead* out) {
    if (!gw || !bHand || !out) return false;
    RootObject* ro = resolveObjectByHand(bHand);
    if (!ro) return false;
    __try {
        Building* b = static_cast<Building*>(ro);
        if (b->imADoor) return false;
        fillDeedRead(gw, b, out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool writeDeedByHand(GameWorld* gw, const unsigned int bHand[5], int wantOwned,
                     const char* ownerSid, DeedRead* outAfter) {
    if (outAfter) memset(outAfter, 0, sizeof(*outAfter));
    if (!gw || !bHand || !g_ownAddObjFn || !g_ownRemObjFn) return false;
    RootObject* ro = resolveObjectByHand(bHand);
    if (!ro) return false;
    __try {
        Building* b = static_cast<Building*>(ro);
        if (b->imADoor) return false;
        Ownerships* ow = playerWalletOf(gw);
        if (!ow) return false;
        Faction* target = 0;
        if (wantOwned) {
            target = playerFactionOf(gw);
            if (!target) return false;
        } else if (ownerSid && ownerSid[0]) {
            // Un-own restores the seller named on the wire. An unresolvable sid
            // leaves the faction alone rather than guessing - dropping the deed
            // from the owned set is still the half that matters.
            target = factionBySidC(gw, ownerSid);
        }
        if (target && b->owner != target)
            b->setFaction(target, 0); // virtual; Building overrides it
        if (wantOwned) g_ownAddObjFn(ow, &b->handle);
        else           g_ownRemObjFn(ow, &b->handle);
        // The TOWN half. Owning the building is what the market reads; what makes
        // it a BASE - the settlement panel with its research level, power grid
        // and battery - is town state, and the buy path recomputes it for the
        // buyer only. Without this the peer owns a house that never comes online
        // (the 2026-08-05 field report). setPlayerBuildingsInThisTown has no
        // clearing counterpart, so a sale only re-derives the level: leaving the
        // flag on costs a settlement panel, clearing it wrongly would take the
        // base away from buildings still owned there.
        if (g_bldGetRealTownFn) {
            Town* t = g_bldGetRealTownFn(b);
            if (t) {
                if (wantOwned && g_townSetPlayerBldgsFn) g_townSetPlayerBldgsFn(t);
                if (g_townRecalcLevelFn) g_townRecalcLevelFn(t);
            }
        }
        // A purchase happens inside a UI click, so the datapanel is rebuilt as a
        // side effect; a deed that arrives on the wire has no click behind it,
        // and a peer whose ownership state is right while its panel still reads
        // "for sale" is what the field report describes. This is the engine's
        // own change signal, not a poke at the GUI.
        if (g_bldNotifyChangeFn) g_bldNotifyChangeFn(b);
        if (outAfter) fillDeedRead(gw, b, outAfter);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[deed] write SEH-except");
        return false;
    }
}

namespace {

bool handSet(const hand& h) { return h.index != 0 || h.serial != 0; }

bool handEq(const hand& h, const unsigned int w[5]) {
    return (unsigned int)h.type == w[0] && h.container == w[1] &&
           h.containerSerial == w[2] && h.index == w[3] && h.serial == w[4];
}

} // namespace

bool auditDeed(GameWorld* gw, const unsigned int bHand[5], DeedAudit* out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (bHand) for (unsigned int i = 0; i < 5; ++i) out->hand[i] = bHand[i];
    out->isPlayer = out->ownedSet = out->forSale = out->shop = -1;
    out->isPublic = out->designation = out->canUse = -1;
    out->internals = out->wallet = -1;
    out->curOwn = out->curHome = -1;
    out->townPlayer = out->townLevel = -1;
    if (!gw || !bHand) return false;
    RootObject* ro = resolveObjectByHand(bHand);
    if (!ro) return false;
    __try {
        Building* b = static_cast<Building*>(ro);
        out->resolved = 1;
        Faction* pf = playerFactionOf(gw);
        Ownerships* ow = playerWalletOf(gw);
        if (b->owner) facSidOf(b->owner, out->ownerSid, sizeof(out->ownerSid));
        GameData* gd = ro->getGameData();
        if (gd) {
            strncpy(out->name, gd->name.c_str(), sizeof(out->name) - 1);
            out->name[sizeof(out->name) - 1] = '\0';
        }
        out->forSale     = b->isForSale() ? 1 : 0;
        out->shop        = b->isAShop()   ? 1 : 0;
        out->isPublic    = b->isPublic()  ? 1 : 0;
        out->designation = (int)b->designation;
        out->interior    = b->myInterior      ? 1 : 0;
        out->townMgr     = b->buildingsManager ? 1 : 0;
        out->townHand    = handSet(b->_town)   ? 1 : 0;
        out->residentHand = handSet(b->residentSquad) ? 1 : 0;
        if (g_bldIsThePlayerFn)      out->isPlayer  = g_bldIsThePlayerFn(b) ? 1 : 0;
        if (g_bldNumInternalFn)      out->internals = g_bldNumInternalFn(b);
        if (g_bldResidentLeaderFn)
            out->residentLeader = g_bldResidentLeaderFn(b) ? 1 : 0;
        if (ow) {
            if (g_ownIsOwnedFn)   out->ownedSet = g_ownIsOwnedFn(ow, &b->handle) ? 1 : 0;
            if (g_ownGetMoneyFn)  out->wallet   = g_ownGetMoneyFn(ow);
            out->stuffSize = (int)ow->stuff.size();
            out->homeSet    = handSet(ow->_homeBuilding) ? 1 : 0;
            out->homeIsThis = handEq(ow->_homeBuilding, bHand) ? 1 : 0;
            out->homeTown   = ow->_homeTown ? 1 : 0;
            if (g_ownCanUseBldFn && gw->player &&
                gw->player->playerCharacters.size() > 0) {
                Character* me = gw->player->playerCharacters[0];
                if (me) out->canUse = g_ownCanUseBldFn(ow, b, me) ? 1 : 0;
            }
        }
        // The town/base state - the half the field report says never arrives.
        if (g_bldGetRealTownFn) {
            Town* t = g_bldGetRealTownFn(b);
            if (t) {
                out->townLevel = t->playerTownLevel;
                if (g_townIsPlayerBldgsFn)
                    out->townPlayer = g_townIsPlayerBldgsFn(t) ? 1 : 0;
            }
        }
        // The per-squad blocks. Platoons are reached through their members
        // (Character -> ActivePlatoon -> Platoon::ownerships), deduped by
        // pointer; the CURRENT platoon is reported separately because it is the
        // one a UI click would have acted through.
        if (gw->player && g_ownIsOwnedFn) {
            Ownerships* seen[8];
            unsigned int ns = 0;
            unsigned int pc = gw->player->playerCharacters.size();
            for (unsigned int i = 0; i < pc && ns < 8; ++i) {
                Ownerships* so = walletOf(gw->player->playerCharacters[i]);
                if (!so) continue;
                bool dup = false;
                for (unsigned int k = 0; k < ns; ++k)
                    if (seen[k] == so) { dup = true; break; }
                if (dup) continue;
                seen[ns++] = so;
                ++out->squads;
                if (g_ownIsOwnedFn(so, &b->handle)) ++out->squadsOwn;
                if (handEq(so->_homeBuilding, bHand)) ++out->squadsHome;
            }
            Platoon* cur = gw->player->currentPlatoon;
            if (cur) {
                out->curOwn  = g_ownIsOwnedFn(&cur->ownerships, &b->handle) ? 1 : 0;
                out->curHome = handEq(cur->ownerships._homeBuilding, bHand) ? 1 : 0;
            }
        }
        // The door group: a door is its own Building with its own owner, so a
        // purchase that only re-factions the shell would leave the peer locked
        // out of a building it owns.
        unsigned int nd = b->doors.size();
        for (unsigned int i = 0; i < nd; ++i) {
            Building* d = b->doors[i];
            if (!d) continue;
            ++out->doors;
            if (pf && d->owner == pf) ++out->doorsPlayer;
            if (ow && g_ownIsOwnedFn && g_ownIsOwnedFn(ow, &d->handle))
                ++out->doorsSet;
        }
        // The furniture/interior group (research bench, storage, counters): the
        // things the field report says never came online on the peer.
        if (g_getObjsFn) {
            Ogre::Vector3 c = ro->getPosition();
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &c, 30.0f, BUILDING, 256, 0);
            unsigned int total = g_npcQuery.size();
            for (unsigned int i = 0; i < total; ++i) {
                RootObject* o = g_npcQuery[i];
                if (!o || o == ro) continue;
                Building* f = static_cast<Building*>(o);
                if (f->imADoor) continue; // counted above
                if (!f->isAnInteriorObject && !f->isFurnitureOf) continue;
                ++out->furn;
                if (pf && f->owner == pf) ++out->furnPlayer;
                if (ow && g_ownIsOwnedFn && g_ownIsOwnedFn(ow, &f->handle))
                    ++out->furnSet;
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ---- Protocol 27: placed-building sync -----------------------------------

// Fill a BuildRead from a live Building. Callers hold the SEH frame.
static void fillBuildRead(Building* b, BuildRead* r) {
    memset(r, 0, sizeof(*r));
    RootObject* ro = static_cast<RootObject*>(b);
    readObjectHand(ro, r->hand);
    Ogre::Vector3 p = ro->getPosition();
    r->x = p.x; r->y = p.y; r->z = p.z;
    r->progress = b->_buildState.constructionProgress;
    r->complete = b->_buildState.isComplete ? 1 : 0;
    GameData* gd = ro->getGameData();
    if (gd) {
        strncpy(r->sid, gd->stringID.c_str(), sizeof(r->sid) - 1);
        r->sid[sizeof(r->sid) - 1] = '\0';
        strncpy(r->name, gd->name.c_str(), sizeof(r->name) - 1);
        r->name[sizeof(r->name) - 1] = '\0';
    }
}

unsigned int enumSitesNear(GameWorld* gw, float radius, BuildRead* out, unsigned int maxOut) {
    if (!gw || !out || maxOut == 0 || !g_getObjsFn) return 0;
    unsigned int n = 0;
    __try {
        Ogre::Vector3 centers[4];
        unsigned int nc = interestCenters(gw, centers);
        if (nc == 0) return 0;
        for (unsigned int ci = 0; ci < nc; ++ci) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &centers[ci], radius, BUILDING, 256, 0);
            unsigned int total = g_npcQuery.size();
            for (unsigned int i = 0; i < total && n < maxOut; ++i) {
                RootObject* o = g_npcQuery[i];
                if (!o) continue;
                Building* b = static_cast<Building*>(o);
                // Only sites UNDER CONSTRUCTION: complete/baked buildings are
                // legion (whole towns) and never stream through this channel.
                if (b->_buildState.isComplete) continue;
                unsigned int h[5];
                if (!readObjectHand(o, h)) continue;
                bool dup = false; // the two interest spheres can overlap
                for (unsigned int k = 0; k < n; ++k)
                    if (out[k].hand[3] == h[3] && out[k].hand[4] == h[4] &&
                        out[k].hand[1] == h[1]) { dup = true; break; }
                if (dup) continue;
                fillBuildRead(b, &out[n]);
                ++n;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return n; }
    return n;
}

bool readBuildingByHand(const unsigned int bHand[5], BuildRead* out) {
    if (!bHand || !out) return false;
    RootObject* ro = resolveObjectByHand(bHand);
    if (!ro) return false;
    __try {
        fillBuildRead(static_cast<Building*>(ro), out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool writeBuildProgressByHand(const unsigned int bHand[5], float progress,
                              bool markComplete, BuildRead* outAfter) {
    if (outAfter) memset(outAfter, 0, sizeof(*outAfter));
    if (!bHand || !g_buildSetProgFn) return false;
    RootObject* ro = resolveObjectByHand(bHand);
    if (!ro) return false;
    __try {
        Building* b = static_cast<Building*>(ro);
        bool wasComplete = b->_buildState.isComplete;
        if (!wasComplete) {
            g_buildSetProgFn(b, progress);
            // If the engine's setter does not self-complete, fire the
            // completion notification exactly once ourselves so the site
            // finishes NATIVELY (scaffold off, navmesh, materials).
            //
            // Only the CALLER decides that. constructionProgress is an absolute
            // amount measured against the building's own total, NOT a 0..1
            // fraction - a real site passes 1.0 and keeps going (a two-storey
            // was still building at 2.005) - so completing here at a hardcoded
            // 1.0 finished every peer's copy roughly when the placer's was a
            // fifth of the way up.
            if (markComplete && !b->_buildState.isComplete && g_buildNotifyDoneFn)
                g_buildNotifyDoneFn(b);
        }
        if (outAfter) fillBuildRead(b, outAfter);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[build] progress-write SEH-except");
        return false;
    }
}

bool terrainHeightAt(float x, float z, float* outY) {
    if (!outY || !g_terrainHeightFn) return false;
    __try {
        *outY = g_terrainHeightFn(x, z);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

int placeBuildingAt(GameWorld* gw, const char* sid, float x, float y, float z,
                    float heading, bool completed, unsigned int outHand[5]) {
    if (outHand) memset(outHand, 0, 5 * sizeof(unsigned int));
    if (!gw || !gw->theFactory || !g_createBldgFn || !sid || !sid[0]) return 0;
    GameData* tmpl = findItemTemplateImpl(gw, sid, (unsigned int)BUILDING);
    if (!tmpl) {
        char b[128];
        _snprintf(b, sizeof(b) - 1, "[build] mint template MISS sid='%s'", sid);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        return 0;
    }
    __try {
        Ogre::Quaternion rot(Ogre::Radian(heading), Ogre::Vector3::UNIT_Y);
        // createBuilding ADDS the terrain height to position.y rather than
        // replacing it, so the Y we pass is an offset ABOVE ground, not an
        // absolute (the seat/machine spawns pass 0 for this reason). The wire
        // carries the placer's ABSOLUTE Y, and grounding at x/z instead is not
        // good enough: a player placing on a slope or a foundation commits a
        // building tens of units above the bare terrain, so grounding drops the
        // peer's copy below the placer's. Subtracting the terrain height turns
        // the absolute back into the offset the factory wants.
        float ground = 0.0f;
        bool haveGround = false;
        if (g_terrainHeightFn) {
            ground = g_terrainHeightFn(x, z);
            haveGround = true;
        }
        Ogre::Vector3 pos(x, haveGround ? (y - ground) : 0.0f, z);
        // Our own creations must not be captured as local placements, and the
        // engine NESTS a createBuilding per extra floor inside this call - those
        // nested ones re-enter the capture hook and would echo this mint back.
        ++g_buildCaptureSuppress;
        Building* bld = g_createBldgFn(
            gw->theFactory, tmpl, pos, /*town*/0, /*owner*/0, rot, /*cb*/0,
            /*furnitureOf*/0, /*isDoorOf*/0, /*saveState*/0, /*isIndoorsOf*/0,
            /*invisible*/false, completed, /*isFoliage*/false,
            /*floor*/0, /*isOutsideFurniture*/false);
        --g_buildCaptureSuppress;
        if (!bld) {
            char b[160];
            _snprintf(b, sizeof(b) - 1,
                      "[build] mint REFUSED sid='%s' pos=%.1f,%.1f,%.1f (factory null)",
                      sid, x, y, z);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            return 0;
        }
        RootObject* ro = static_cast<RootObject*>(bld);
        unsigned int h[5] = { 0, 0, 0, 0, 0 };
        bool haveHand = readObjectHand(ro, h);
        if (outHand && haveHand) memcpy(outHand, h, sizeof(h));
        Ogre::Vector3 ap = ro->getPosition();
        // dy is the whole ballgame for cross-client visibility: the caller asked
        // for an absolute Y and this is where we landed. They should agree, and
        // a building the peer cannot see is a building whose dy ran away.
        // ground is logged alongside so a dy that DOES run away says whether the
        // terrain query or the factory's own placement was responsible.
        char b[300];
        _snprintf(b, sizeof(b) - 1,
                  "[build] mint OK sid='%s' completed=%d hand=%u.%u.%u.%u.%u(%d) "
                  "pos=%.1f,%.1f,%.1f wantY=%.1f dy=%.1f ground=%.1f(%d) prog=%.3f",
                  sid, completed ? 1 : 0, h[0], h[1], h[2], h[3], h[4],
                  haveHand ? 1 : 0, ap.x, ap.y, ap.z, y, ap.y - y,
                  ground, haveGround ? 1 : 0,
                  bld->_buildState.constructionProgress);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[build] mint FAULTED");
        return -1;
    }
}

// Deterministic small BUILDING template for the probe's programmatic
// placement: buildable, tiny footprint, no power/inputs. Caller holds SEH.
// wantDoor selects the shack class instead (a real walk-in building whose
// template mints DoorStuff children - the protocol-28 subject).
static GameData* findBuildTemplate(GameWorld* gw, bool wantDoor) {
    if (!gw || !g_getDataOfTypeFn) return 0;
    g_dataScratch.clear();
    g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, BUILDING);
    unsigned int n = g_dataScratch.size();
    const char* fixturePrefs[] = { "training dummy", "camp bed", "storage", "well" };
    const char* doorPrefs[]    = { "small shack", "shack", "storm house", "small house" };
    const char** prefs = wantDoor ? doorPrefs : fixturePrefs;
    for (unsigned int k = 0; k < 4; ++k) {
        for (unsigned int i = 0; i < n; ++i) {
            GameData* gd = g_dataScratch[i];
            if (gd && ciContains(gd->name.c_str(), prefs[k])) return gd;
        }
    }
    return 0;
}

int probePlaceBuilding(GameWorld* gw, float fwd, float side, bool wantDoor,
                       unsigned int outHand[5], char* outSid, unsigned int sidLen,
                       float* outX, float* outY, float* outZ, float* outYaw) {
    if (outSid && sidLen) outSid[0] = '\0';
    if (!gw) return 0;
    GameData* tmpl = 0;
    Ogre::Vector3 pos(0, 0, 0); float yaw = 0.0f; bool anchored = false;
    __try {
        tmpl = findBuildTemplate(gw, wantDoor);
        anchored = leaderAnchor(gw, fwd, side, &pos, &yaw);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    if (!tmpl || !anchored) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "[build] probe-place no %s",
                  tmpl ? "leader anchor" : "template");
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        return 0;
    }
    const char* sid = 0;
    __try { sid = tmpl->stringID.c_str(); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    if (outSid && sidLen) {
        strncpy(outSid, sid, sidLen - 1);
        outSid[sidLen - 1] = '\0';
    }
    if (outYaw) *outYaw = yaw;
    unsigned int localHand[5] = { 0, 0, 0, 0, 0 };
    // placeBuildingAt takes an ABSOLUTE Y. pos is the leader's anchor, tens of
    // units above the ground the building should sit on, so ask for the terrain
    // height instead - otherwise the probe's site floats at head height.
    float groundY = pos.y;
    if (terrainHeightAt(pos.x, pos.z, &groundY)) pos.y = groundY;
    int rc = placeBuildingAt(gw, sid, pos.x, pos.y, pos.z, yaw,
                             /*completed*/false, localHand);
    if (outHand) memcpy(outHand, localHand, sizeof(localHand));
    // A successful PROGRAMMATIC placement queues the same edge the UI detour
    // would (fromUi=0), so the sync layer announces it. Peer-side MINTS call
    // placeBuildingAt directly and never land here - echo-free.
    if (rc == 1) {
        // Announce where the building ACTUALLY landed, not where it was asked
        // to go. The placement grounds to terrain and the anchor's Y is the
        // LEADER's, tens of units off the ground the building sits on; the UI
        // detour reports the real object position, so a probe that announced
        // its request would aim the peer at a height the placer never used and
        // make the programmatic path unrepresentative of the player's.
        BuildRead landed;
        if (readBuildingByHand(localHand, &landed)) {
            pos.x = landed.x; pos.y = landed.y; pos.z = landed.z;
        }
        BuildEdgeRec e;
        memset(&e, 0, sizeof(e));
        memcpy(e.hand, localHand, sizeof(e.hand));
        strncpy(e.sid, sid, sizeof(e.sid) - 1);
        e.sid[sizeof(e.sid) - 1] = '\0';
        e.x = pos.x; e.y = pos.y; e.z = pos.z; e.yaw = yaw;
        e.fromUi = 0;
        if (g_buildEdges.size() < 32) g_buildEdges.push_back(e);
    }
    if (outX) *outX = pos.x;
    if (outY) *outY = pos.y;
    if (outZ) *outZ = pos.z;
    return rc;
}

// ---- Protocol 28: placed-building doors + dismantle ------------------------

bool readDoorOfBuilding(const unsigned int bHand[5], unsigned int doorIndex,
                        DoorRead* out) {
    if (!bHand || !out) return false;
    RootObject* ro = resolveObjectByHand(bHand);
    if (!ro) return false;
    __try {
        Building* b = static_cast<Building*>(ro);
        if (doorIndex >= b->doors.size()) return false;
        Building* db = b->doors[doorIndex];
        if (!db || !db->imADoor) return false;
        fillDoorRead(static_cast<DoorStuff*>(db), out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool destroyBuildingByHand(GameWorld* gw, const unsigned int bHand[5]) {
    if (!gw || !bHand || !g_destroyObjFn) return false;
    RootObject* ro = resolveObjectByHand(bHand);
    if (!ro) return false;
    __try {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        const char* previousOrigin=beginNativeWorldItemWorkOrigin("building_destroy_by_hand");
        __try {
#endif
        return g_destroyObjFn(gw, ro, /*justUnloaded*/false, "coop-build-remove");
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[build] destroy FAULTED");
        return false;
    }
}

// ---- Protocol 33: production machine sync ---------------------------------

// Machine-class filter for the census. STORAGE is excluded (containers ride
// the container-inventory channel); TURRET/WALL/DOOR/FLUFF are not machines.
static bool isMachineClassType(int t) {
    return t == (int)BCTYPE_PRODUCTION || t == (int)BCTYPE_CRAFTING ||
           t == (int)BCTYPE_ITEM_FURNACE || t == (int)BCTYPE_FARM ||
           t == (int)BCTYPE_RESEARCH;
}

// True when the classType is ProductionBuilding-derived (has productionState /
// output buffer / input lektor). RESEARCH is UseableStuff-derived - power and
// tech level only.
static bool isProductionClassType(int t) {
    return t == (int)BCTYPE_PRODUCTION || t == (int)BCTYPE_CRAFTING ||
           t == (int)BCTYPE_ITEM_FURNACE || t == (int)BCTYPE_FARM;
}

// Fill a ProdRead from a live machine Building. Callers hold the SEH frame
// and have already verified isMachineClassType(b->classType).
static void fillProdRead(Building* b, ProdRead* r) {
    memset(r, 0, sizeof(*r));
    RootObject* ro = static_cast<RootObject*>(b);
    readObjectHand(ro, r->hand);
    Ogre::Vector3 p = ro->getPosition();
    r->x = p.x; r->y = p.y; r->z = p.z;
    r->classType = (int)b->classType;
    r->complete  = b->_buildState.isComplete ? 1 : 0;
    // sentinels: "not this class / no buffer"
    r->powerOn = -1; r->powerOutput = -1.0f; r->productionState = -1;
    r->miningLevel = -1.0f; r->outAmount = -1.0f; r->outCap = -1;
    r->nInputs = 0; r->inAmount[0] = -1.0f; r->inAmount[1] = -1.0f;
    r->techLevel = -1;
    r->grown = -1.0f; r->died = -1.0f; r->growStart = -1.0f; r->harvested = -1;
    // Every machine class derives from UseableStuff: power bit is a plain
    // member (0x3B5), output watts via the engine's own getter (generator
    // override reports production, the base reports the consumer draw).
    UseableStuff* us = static_cast<UseableStuff*>(b);
    r->powerOn = us->powerOn ? 1 : 0;
    if (g_machPowerOutBaseFn) {
        bool gen = g_machIsGenFn ? g_machIsGenFn(us) : false;
        r->powerOutput = (gen && g_machPowerOutGenFn)
            ? g_machPowerOutGenFn(us) : g_machPowerOutBaseFn(us);
    }
    if (r->classType == (int)BCTYPE_RESEARCH && g_machTechLvlFn)
        r->techLevel = g_machTechLvlFn(static_cast<ResearchBuilding*>(b));
    if (isProductionClassType(r->classType)) {
        ProductionBuilding* pb = static_cast<ProductionBuilding*>(b);
        r->productionState = (int)pb->productionState;
        r->miningLevel     = pb->_resourceMiningLevel;
        StorageBuilding::ConsumptionItem* outBuf = pb->productionItem;
        if (outBuf) {
            r->outAmount = outBuf->amount;
            r->outCap    = outBuf->maxCapacity;
            if (outBuf->item) {
                strncpy(r->outSid, outBuf->item->stringID.c_str(),
                        sizeof(r->outSid) - 1);
                r->outSid[sizeof(r->outSid) - 1] = '\0';
            }
        }
        // The buffer only materializes on the first production tick; until
        // then report the TEMPLATE the machine produces (run-151948 finding:
        // out='' outAmt=-1 on a freshly minted bench).
        if (r->outSid[0] == '\0') {
            MachProdItemDataFn pf = (r->classType == (int)BCTYPE_CRAFTING &&
                                     g_machProdDataCraftFn)
                ? g_machProdDataCraftFn : g_machProdDataBaseFn;
            GameData* pd = pf ? pf(b) : 0;
            if (pd) {
                strncpy(r->outSid, pd->stringID.c_str(), sizeof(r->outSid) - 1);
                r->outSid[sizeof(r->outSid) - 1] = '\0';
            }
        }
        unsigned int ni = pb->consumptionItems.size();
        for (unsigned int i = 0; i < ni && i < 2; ++i) {
            StorageBuilding::ConsumptionItem& ci = pb->consumptionItems[i];
            r->inAmount[i] = ci.amount;
            if (ci.item) {
                strncpy(r->inSid[i], ci.item->stringID.c_str(),
                        sizeof(r->inSid[i]) - 1);
                r->inSid[i][sizeof(r->inSid[i]) - 1] = '\0';
            }
            r->nInputs = (int)(i + 1);
        }
    }
    if (r->classType == (int)BCTYPE_FARM) {
        FarmBuilding* fb = static_cast<FarmBuilding*>(b);
        r->grown     = fb->grown;
        r->died      = fb->died;
        r->growStart = fb->growStart;
        r->harvested = fb->harvested;
    }
    GameData* gd = ro->getGameData();
    if (gd) {
        strncpy(r->sid, gd->stringID.c_str(), sizeof(r->sid) - 1);
        r->sid[sizeof(r->sid) - 1] = '\0';
        strncpy(r->name, gd->name.c_str(), sizeof(r->name) - 1);
        r->name[sizeof(r->name) - 1] = '\0';
    }
}

unsigned int enumMachinesNear(GameWorld* gw, float radius, ProdRead* out,
                              unsigned int maxOut) {
    if (!gw || !out || maxOut == 0 || !g_getObjsFn) return 0;
    unsigned int n = 0;
    __try {
        Ogre::Vector3 centers[4];
        unsigned int nc = interestCenters(gw, centers);
        if (nc == 0) return 0;
        for (unsigned int ci = 0; ci < nc; ++ci) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &centers[ci], radius, BUILDING, 256, 0);
            unsigned int total = g_npcQuery.size();
            for (unsigned int i = 0; i < total && n < maxOut; ++i) {
                RootObject* o = g_npcQuery[i];
                if (!o) continue;
                Building* b = static_cast<Building*>(o);
                if (!isMachineClassType((int)b->classType)) continue;
                // Incomplete sites ride protocol 27 until finished.
                if (!b->_buildState.isComplete) continue;
                unsigned int h[5];
                if (!readObjectHand(o, h)) continue;
                bool dup = false; // the two interest spheres can overlap
                for (unsigned int k = 0; k < n; ++k)
                    if (out[k].hand[3] == h[3] && out[k].hand[4] == h[4] &&
                        out[k].hand[1] == h[1]) { dup = true; break; }
                if (dup) continue;
                fillProdRead(b, &out[n]);
                ++n;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return n; }
    return n;
}

bool readMachineByHand(const unsigned int mHand[5], ProdRead* out) {
    if (!mHand || !out) return false;
    RootObject* ro = resolveObjectByHand(mHand);
    if (!ro) return false;
    __try {
        Building* b = static_cast<Building*>(ro);
        if (!isMachineClassType((int)b->classType)) return false;
        fillProdRead(b, out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool writeMachineByHand(const unsigned int mHand[5], int wantPower,
                        float outAmount, bool useSetItem,
                        const float inAmount[2], const float farm[4],
                        ProdRead* outAfter) {
    if (outAfter) memset(outAfter, 0, sizeof(*outAfter));
    if (!mHand) return false;
    RootObject* ro = resolveObjectByHand(mHand);
    if (!ro) return false;
    __try {
        Building* b = static_cast<Building*>(ro);
        int ct = (int)b->classType;
        if (!isMachineClassType(ct)) return false;
        UseableStuff* us = static_cast<UseableStuff*>(b);
        if (wantPower >= 0 && g_machPowerFn) {
            int cur = us->powerOn ? 1 : 0;
            if (wantPower != cur) g_machPowerFn(us, wantPower != 0);
        }
        if (isProductionClassType(ct)) {
            ProductionBuilding* pb = static_cast<ProductionBuilding*>(b);
            StorageBuilding::ConsumptionItem* outBuf = pb->productionItem;
            if (outAmount >= 0.0f) {
                if (useSetItem && g_machSetProdItemFn) {
                    // The native lever: item template stays the machine's own
                    // (buffer item when materialized, else the machine's
                    // production template), amount splits into whole stack +
                    // fractional progress. setProductionItem is also the
                    // buffer-materializing path.
                    GameData* item = (outBuf && outBuf->item) ? outBuf->item : 0;
                    if (!item) {
                        MachProdItemDataFn pf = (ct == (int)BCTYPE_CRAFTING &&
                                                 g_machProdDataCraftFn)
                            ? g_machProdDataCraftFn : g_machProdDataBaseFn;
                        item = pf ? pf(b) : 0;
                    }
                    if (item) {
                        int stack = (int)outAmount;
                        float prog = outAmount - (float)stack;
                        g_machSetProdItemFn(pb, item, stack, prog);
                    }
                } else if (outBuf) {
                    outBuf->amount = outAmount; // direct write (clamp probe)
                }
            }
            if (inAmount) {
                unsigned int ni = pb->consumptionItems.size();
                for (unsigned int i = 0; i < ni && i < 2; ++i)
                    if (inAmount[i] >= 0.0f)
                        pb->consumptionItems[i].amount = inAmount[i];
            }
        }
        if (ct == (int)BCTYPE_FARM && farm) {
            FarmBuilding* fb = static_cast<FarmBuilding*>(b);
            if (farm[0] >= 0.0f) fb->grown     = farm[0];
            if (farm[1] >= 0.0f) fb->died      = farm[1];
            if (farm[2] >= 0.0f) fb->growStart = farm[2];
            if (farm[3] >= 0.0f) fb->harvested = (int)farm[3];
        }
        if (outAfter) fillProdRead(b, outAfter);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[prod] write SEH-except");
        return false;
    }
}

bool operateMachineByHand(GameWorld* gw, const unsigned int mHand[5], float amount) {
    if (!gw || !mHand) return false;
    RootObject* ro = resolveObjectByHand(mHand);
    if (!ro) return false;
    __try {
        if (!gw->player || gw->player->playerCharacters.size() == 0) return false;
        Character* worker = gw->player->playerCharacters[0];
        if (!worker) return false;
        Building* b = static_cast<Building*>(ro);
        int ct = (int)b->classType;
        if (!isMachineClassType(ct)) return false;
        // The vtable's dispatch, done by hand: we call resolved NON-virtual
        // addresses, so classType picks the right override.
        MachOperateFn fn = g_machOperateProdFn;
        if (ct == (int)BCTYPE_CRAFTING && g_machOperateCraftFn)  fn = g_machOperateCraftFn;
        if (ct == (int)BCTYPE_FARM && g_machOperateFarmFn)       fn = g_machOperateFarmFn;
        if (ct == (int)BCTYPE_RESEARCH && g_machOperateResearchFn) fn = g_machOperateResearchFn;
        if (!fn) return false;
        fn(b, worker, amount);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[prod] operate SEH-except");
        return false;
    }
}

// Deterministic machine template for the probe's programmatic placement.
// kind 0 = power generator (BCTYPE_PRODUCTION, has getPowerOutput), kind 1 =
// crafting bench (BCTYPE_CRAFTING, has input/output buffers), kind 2 =
// storage container (BCTYPE_STORAGE - protocol 34's chest subject), kind 3 =
// research bench (BCTYPE_RESEARCH - spike 401's subject; NOT reachable through
// findMachineTemplate, whose preference order tops out at training dummies). `skip`
// selects the skip-th DISTINCT candidate in preference order: a template's
// NAME does not reveal its BuildingClassType (run-170508: the first
// "general storage" match placed as a non-STORAGE class), so the kind-2
// caller places candidates in turn and verifies the LIVE building's class,
// destroying rejects. All candidates buildable anywhere - drills/farms need
// terrain resources so the probe never spawns them. Caller holds SEH.
static GameData* findProdTemplate(GameWorld* gw, int kind, int skip) {
    if (!gw || !g_getDataOfTypeFn) return 0;
    g_dataScratch.clear();
    g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, BUILDING);
    unsigned int n = g_dataScratch.size();
    const char* genPrefs[]   = { "small wind generator", "wind generator",
                                 "small generator", "generator" };
    const char* craftPrefs[] = { "armour crafting bench", "weapon smithing bench",
                                 "weapon smith", "engineering bench" };
    const char* storePrefs[] = { "general storage", "storage box", "storage chest",
                                 "chest", "storage" };
    const char* resPrefs[]   = { "small research bench", "research bench",
                                 "research" };
    const char** prefs;
    unsigned int nPrefs;
    if (kind == 0)      { prefs = genPrefs;   nPrefs = 4; }
    else if (kind == 2) { prefs = storePrefs; nPrefs = 5; }
    else if (kind == 3) { prefs = resPrefs;   nPrefs = 3; }
    else                { prefs = craftPrefs; nPrefs = 4; }
    GameData* seen[16];
    unsigned int nSeen = 0;
    for (unsigned int k = 0; k < nPrefs; ++k) {
        for (unsigned int i = 0; i < n; ++i) {
            GameData* gd = g_dataScratch[i];
            if (!gd || !ciContains(gd->name.c_str(), prefs[k])) continue;
            bool dup = false; // a name can match several prefs
            for (unsigned int s = 0; s < nSeen; ++s)
                if (seen[s] == gd) { dup = true; break; }
            if (dup) continue;
            if ((int)nSeen == skip) return gd;
            if (nSeen < 16) seen[nSeen++] = gd;
        }
    }
    return 0;
}

// SEH-guarded: the live Building's classType at the hand, or -1.
static int readBuildingClassByHand(const unsigned int h[5]) {
    RootObject* ro = resolveObjectByHand(h);
    if (!ro) return -1;
    __try {
        return (int)static_cast<Building*>(ro)->classType;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int probePlaceMachine(GameWorld* gw, float fwd, float side, int kind,
                      unsigned int outHand[5], char* outSid, unsigned int sidLen) {
    if (outSid && sidLen) outSid[0] = '\0';
    if (!gw) return 0;
    Ogre::Vector3 pos(0, 0, 0); float yaw = 0.0f; bool anchored = false;
    __try {
        anchored = leaderAnchor(gw, fwd, side, &pos, &yaw);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    if (!anchored) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "[prod] probe-place kind=%d no leader anchor",
                  kind);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        return 0;
    }
    // A template NAME does not reveal its BuildingClassType (run-170508: the
    // first "general storage" name-match placed as a non-STORAGE class the
    // container census rightly skipped), so walk the preference-ordered
    // candidates: place, verify the LIVE building's class, destroy + retry on
    // mismatch. kinds 0/1 accept any machine class (the original behaviour);
    // kind 2 demands BCTYPE_STORAGE, kind 3 demands BCTYPE_RESEARCH.
    const int MAX_CANDIDATES = 8;
    for (int cand = 0; cand < MAX_CANDIDATES; ++cand) {
        GameData* tmpl = 0;
        __try {
            tmpl = findProdTemplate(gw, kind, cand);
        } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
        if (!tmpl) {
            char b[96];
            _snprintf(b, sizeof(b) - 1,
                      "[prod] probe-place kind=%d no template (tried %d)",
                      kind, cand);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            return 0;
        }
        const char* sid = 0;
        __try { sid = tmpl->stringID.c_str(); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
        unsigned int localHand[5] = { 0, 0, 0, 0, 0 };
        // Absolute Y, and pos is the leader's anchor - ground it (see the same
        // step in probePlaceBuilding).
        float machineGroundY = pos.y;
        if (terrainHeightAt(pos.x, pos.z, &machineGroundY)) pos.y = machineGroundY;
        int rc = placeBuildingAt(gw, sid, pos.x, pos.y, pos.z, yaw,
                                 /*completed*/false, localHand);
        if (rc != 1) {
            if (outHand) memcpy(outHand, localHand, sizeof(localHand));
            if (outSid && sidLen) {
                strncpy(outSid, sid, sidLen - 1);
                outSid[sidLen - 1] = '\0';
            }
            return rc;
        }
        int liveClass = readBuildingClassByHand(localHand);
        bool classOk = true;
        if (kind == 2) classOk = (liveClass == (int)BCTYPE_STORAGE);
        if (kind == 3) classOk = (liveClass == (int)BCTYPE_RESEARCH);
        if (!classOk) {
            char b[160];
            _snprintf(b, sizeof(b) - 1,
                      "[prod] probe-place kind=%d REJECT sid='%s' class=%d "
                      "(want %s) - destroy + next candidate",
                      kind, sid, liveClass,
                      kind == 3 ? "RESEARCH" : "STORAGE");
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            destroyBuildingByHand(gw, localHand);
            continue;
        }
        if (outHand) memcpy(outHand, localHand, sizeof(localHand));
        if (outSid && sidLen) {
            strncpy(outSid, sid, sidLen - 1);
            outSid[sidLen - 1] = '\0';
        }
        // Queue the protocol-27 edge so the peer mints the same site (the
        // probe then ramps it complete through writeBuildProgressByHand).
        // Announce the LANDED transform, not the anchor we asked for - see the
        // same step in probePlaceBuilding.
        Ogre::Vector3 at = pos;
        BuildRead landed;
        if (readBuildingByHand(localHand, &landed)) {
            at.x = landed.x; at.y = landed.y; at.z = landed.z;
        }
        BuildEdgeRec e;
        memset(&e, 0, sizeof(e));
        memcpy(e.hand, localHand, sizeof(e.hand));
        strncpy(e.sid, sid, sizeof(e.sid) - 1);
        e.sid[sizeof(e.sid) - 1] = '\0';
        e.x = at.x; e.y = at.y; e.z = at.z; e.yaw = yaw;
        e.fromUi = 0;
        if (g_buildEdges.size() < 32) g_buildEdges.push_back(e);
        return 1;
    }
    char b[96];
    _snprintf(b, sizeof(b) - 1,
              "[prod] probe-place kind=%d no class-matching candidate", kind);
    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    return 0;
}

// ---- Protocol 34: storage/machine container sync ---------------------------

// Shop shelves use USABLE, not STORAGE. Include only inventory-bearing usable
// furniture in the census below; beds/seats keep their existing pose identities.
static bool isContainerClassType(int t) {
    return t == (int)BCTYPE_STORAGE || t == (int)BCTYPE_USABLE || isMachineClassType(t);
}

// Every player-squad body (not just two tab leaders) plus camera anchors.
// Does NOT change interestCenters (NPC stream / combat stay as they were).
static unsigned int lootCenters(GameWorld* gw, Ogre::Vector3* outC,
                                unsigned int maxC) {
    unsigned int nc = 0;
    PlayerInterface* pl = gw->player;
    if (!pl) return 0;
    unsigned int total = (unsigned int)pl->playerCharacters.size();
    for (unsigned int i = 0; i < total && nc < maxC; ++i) {
        Character* m = pl->playerCharacters[i];
        if (!m) continue;
        Ogre::Vector3 p = m->getPosition();
        bool dup = false;
        for (unsigned int k = 0; k < nc && !dup; ++k) {
            float dx = outC[k].x - p.x, dy = outC[k].y - p.y, dz = outC[k].z - p.z;
            dup = (dx * dx + dy * dy + dz * dz) <= 25.0f * 25.0f;
        }
        if (dup) continue;
        outC[nc++] = p;
    }
    if (nc == 0) return 0;
    Ogre::Vector3 extra[4];
    unsigned int ne = interestCenters(gw, extra);
    for (unsigned int i = 0; i < ne && nc < maxC; ++i) {
        bool dup = false;
        for (unsigned int k = 0; k < nc && !dup; ++k) {
            float dx = outC[k].x - extra[i].x;
            float dy = outC[k].y - extra[i].y;
            float dz = outC[k].z - extra[i].z;
            dup = (dx * dx + dy * dy + dz * dz) <= 100.0f * 100.0f;
        }
        if (dup) continue;
        outC[nc++] = extra[i];
    }
    return nc;
}

static float minDist2ToCenters(float x, float y, float z,
                               const Ogre::Vector3* centers, unsigned int nc) {
    float best = 1.0e30f;
    for (unsigned int i = 0; i < nc; ++i) {
        float dx = x - centers[i].x, dy = y - centers[i].y, dz = z - centers[i].z;
        float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < best) best = d2;
    }
    return best;
}

struct ContCand { ContRead r; float d2; };
static int contCandCmp(const void* a, const void* b) {
    float da = ((const ContCand*)a)->d2, db = ((const ContCand*)b)->d2;
    return (da < db) ? -1 : (da > db) ? 1 : 0;
}

static void fillInvSummary(RootObject* ro, ContRead* r) {
    Inventory* inv = invOf(ro);
    r->hasInv = inv ? 1 : 0;
    if (!inv) return;
    InvItemEntry ent[64];
    unsigned int n = readInvItems(inv, ent, 0, 64);
    r->nEntries = (int)n;
    unsigned int h = 0; int qt = 0;
    for (unsigned int i = 0; i < n; ++i) {
        h += invEntryHash(ent[i]);
        qt += (int)ent[i].quantity;
    }
    r->hash = h; r->qtyTotal = qt;
    if (n > 0) {
        strncpy(r->firstSid, ent[0].stringID, sizeof(r->firstSid) - 1);
        r->firstSid[sizeof(r->firstSid) - 1] = '\0';
        r->firstQty = (int)ent[0].quantity;
    }
}

// Fill a ContRead from a live container-bearing Building. Callers hold the
// SEH frame and have already verified isContainerClassType(b->classType).
static GameData* fillContRead(Building* b, ContRead* r) {
    memset(r, 0, sizeof(*r));
    RootObject* ro = static_cast<RootObject*>(b);
    readObjectHand(ro, r->hand);
    Ogre::Vector3 p = ro->getPosition();
    r->x = p.x; r->y = p.y; r->z = p.z;
    r->classType = (int)b->classType;
    r->complete  = b->_buildState.isComplete ? 1 : 0;
    fillInvSummary(ro, r);
    GameData* gd = ro->getGameData();
    if (gd) {
        strncpy(r->sid, gd->stringID.c_str(), sizeof(r->sid) - 1);
        r->sid[sizeof(r->sid) - 1] = '\0';
        strncpy(r->name, gd->name.c_str(), sizeof(r->name) - 1);
        r->name[sizeof(r->name) - 1] = '\0';
    }
    return gd;
}

static void fillContReadFromChar(Character* ch, ContRead* r) {
    memset(r, 0, sizeof(*r));
    RootObject* ro = static_cast<RootObject*>(ch);
    readObjectHand(ro, r->hand);
    Ogre::Vector3 p = ch->getPosition();
    r->x = p.x; r->y = p.y; r->z = p.z;
    r->classType = -1; // corpse, not a BuildingClassType
    r->complete  = 1;
    fillInvSummary(ro, r);
    GameData* gd = ro->getGameData();
    if (gd) {
        strncpy(r->sid, gd->stringID.c_str(), sizeof(r->sid) - 1);
        r->sid[sizeof(r->sid) - 1] = '\0';
        strncpy(r->name, gd->name.c_str(), sizeof(r->name) - 1);
        r->name[sizeof(r->name) - 1] = '\0';
    }
}

static unsigned int enumFixturesOrContainersNear(GameWorld* gw, float radius,
                                                ContRead* out, unsigned int maxOut,
                                                bool includeInventoryless) {
    if (!gw || !out || maxOut == 0 || !g_getObjsFn) return 0;
    static ContCand cand[256]; // main-thread only
    unsigned int nCand = 0;
    __try {
        Ogre::Vector3 centers[8];
        unsigned int nc = lootCenters(gw, centers, 8);
        if (nc == 0) return 0;
        for (unsigned int ci = 0; ci < nc; ++ci) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &centers[ci], radius, BUILDING, 512, 0);
            unsigned int total = g_npcQuery.size();
            for (unsigned int i = 0; i < total && nCand < 256; ++i) {
                RootObject* o = g_npcQuery[i];
                if (!o) continue;
                Building* b = static_cast<Building*>(o);
                if (!isContainerClassType((int)b->classType)) continue;
                if (!includeInventoryless && b->classType == BCTYPE_USABLE && !invOf(o))
                    continue;
                if (!b->_buildState.isComplete) continue;
                unsigned int h[5];
                if (!readObjectHand(o, h)) continue;
                bool dup = false;
                for (unsigned int k = 0; k < nCand; ++k)
                    if (cand[k].r.hand[3] == h[3] && cand[k].r.hand[4] == h[4] &&
                        cand[k].r.hand[1] == h[1]) { dup = true; break; }
                if (dup) continue;
                fillContRead(b, &cand[nCand].r);
                cand[nCand].d2 = minDist2ToCenters(cand[nCand].r.x, cand[nCand].r.y,
                                                   cand[nCand].r.z, centers, nc);
                ++nCand;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (nCand > 1) std::qsort(cand, nCand, sizeof(cand[0]), contCandCmp);
    unsigned int n = (nCand < maxOut) ? nCand : maxOut;
    for (unsigned int i = 0; i < n; ++i) out[i] = cand[i].r;
    return n;
}

unsigned int enumContainersNear(GameWorld* gw, float radius, ContRead* out,
                                unsigned int maxOut) {
    return enumFixturesOrContainersNear(gw, radius, out, maxOut, false);
}

unsigned int enumFixturesNear(GameWorld* gw, float radius, ContRead* out,
                              unsigned int maxOut) {
    return enumFixturesOrContainersNear(gw, radius, out, maxOut, true);
}
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
// Keep SEH out of the caller's native-function lookup initialization (VC100).
static void initializeLootTraderStockObserved(ActivePlatoon* ap) {
    const char* previousOrigin=beginNativeWorldItemWorkOrigin("platoon_stock_initialize");
    __try { g_platoonRefreshInvFn(ap, true); }
    __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
}
#endif
typedef bool (__fastcall* TraderCheckFn)(const Character*);
static bool isTraderCharacterSeh(Character* ch, TraderCheckFn isTrader) {
    __try { return isTrader(ch); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool isTraderCharacter(Character* ch) {
    if (!ch) return false;
    static TraderCheckFn isTrader = (TraderCheckFn)KenshiLib::GetRealAddress(&Character::isATrader);
    return isTrader && isTraderCharacterSeh(ch, isTrader);
}

bool isLivingNonPlayerCharacter(GameWorld* gw, const unsigned int cHand[5]) {
    if (!gw || !cHand || cHand[0] != (unsigned int)CHARACTER) return false;
    RootObject* actor = resolveObjectByHand(cHand);
    if (!actor || isPlayerSquad(gw, actor)) return false;
    __try {
        return !bodyIsDown(readBodyState(static_cast<Character*>(actor)));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool initializeLootTrader(Character* ch, bool initializeStock) {
    typedef bool (__fastcall* IsUnsetFn)(const TimeOfDay*);
    static IsUnsetFn isUnset = (IsUnsetFn)KenshiLib::GetRealAddress(&TimeOfDay::isUnset);
    if (!isTraderCharacter(ch)) return false;
    // Native refresh time distinguishes an uninitialized shop from exhausted stock.
    if (initializeStock && isUnset && g_getPlatoonFn && g_platoonRefreshInvFn) {
        ActivePlatoon* ap = g_getPlatoonFn(ch);
        if (ap && ap->me && isUnset(&ap->me->traderInventoryRefreshTime)) {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
            initializeLootTraderStockObserved(ap);
#else
            g_platoonRefreshInvFn(ap, true);
#endif
        }
    }
    return true;
}

unsigned int enumLootInventoriesNear(GameWorld* gw, float radius,
                                     ContRead* out, unsigned int maxOut, bool initializeStock) {
    if (!gw || !out || maxOut == 0 || !g_getCharsFn) return 0;
    static ContCand cand[128]; // main-thread only
    unsigned int nCand = 0;
    __try {
        Ogre::Vector3 centers[8];
        unsigned int nc = lootCenters(gw, centers, 8);
        if (nc == 0) return 0;
        for (unsigned int ci = 0; ci < nc; ++ci) {
            g_npcQuery.clear();
            g_getCharsFn(gw, &g_npcQuery, &centers[ci], radius, radius, radius,
                         512, 512, 0);
            unsigned int total = g_npcQuery.size();
            for (unsigned int i = 0; i < total && nCand < 128; ++i) {
                RootObject* o = g_npcQuery[i];
                if (!o) continue;
                if (isPlayerSquad(gw, o)) continue;
                Character* ch = static_cast<Character*>(o);
                unsigned short bs = readBodyState(ch);
                bool trader = initializeLootTrader(ch, initializeStock);
                if (!bodyIsDown(bs) && !trader) continue;
                unsigned int h[5];
                if (!readObjectHand(o, h)) continue;
                bool dup = false;
                for (unsigned int k = 0; k < nCand; ++k)
                    if (cand[k].r.hand[3] == h[3] && cand[k].r.hand[4] == h[4] &&
                        cand[k].r.hand[1] == h[1]) { dup = true; break; }
                if (dup) continue;
                fillContReadFromChar(ch, &cand[nCand].r);
                cand[nCand].r.isTrader = trader ? 1 : 0;
                cand[nCand].r.isDown = bodyIsDown(bs) ? 1 : 0;
                if (!cand[nCand].r.hasInv) continue;
                cand[nCand].d2 = minDist2ToCenters(cand[nCand].r.x, cand[nCand].r.y,
                                                   cand[nCand].r.z, centers, nc);
                ++nCand;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (nCand > 1) std::qsort(cand, nCand, sizeof(cand[0]), contCandCmp);
    unsigned int n = (nCand < maxOut) ? nCand : maxOut;
    for (unsigned int i = 0; i < n; ++i) out[i] = cand[i].r;
    return n;
}

bool readContainerByHand(const unsigned int cHand[5], ContRead* out) {
    if (!cHand || !out) return false;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return false;
    __try {
        Building* b = static_cast<Building*>(ro);
        if (!isContainerClassType((int)b->classType)) return false;
        fillContRead(b, out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

namespace {
bool poseHandSet(const unsigned int h[5]) {
    return h[0] != (unsigned int)NULL_ITEM && (h[0] | h[1] | h[2] | h[3] | h[4]) != 0;
}

void copyPoseHand(const hand& h, unsigned int out[5]) {
    out[0] = (unsigned int)h.type; out[1] = h.container;
    out[2] = h.containerSerial; out[3] = h.index; out[4] = h.serial;
}

RootObject* poseDirectParent(const unsigned int h[5]) {
    if (!poseHandSet(h)) return 0;
    RootObject* parent = 0;
    if (h[0] == (unsigned int)TOWN || h[0] == (unsigned int)NEST) {
        // Direct TownBase handles can have zero index/serial. Do not use
        // Building::getTown, which can substitute the nearest town.
        hand native(h[3], h[4], (itemType)h[0], h[1], h[2]);
        TownBase* base = native.getTown();
        if (!base || !base->isValid() || base->isDead()) return 0;
        parent = base;
    } else if (h[0] == (unsigned int)BUILDING) {
        parent = resolveObjectByHand(h);
    } else return 0;
    unsigned int actual[5];
    return parent && (unsigned int)parent->getDataType() == h[0] &&
        readObjectHand(parent, actual) && memcmp(actual, h, sizeof(actual)) == 0 ? parent : 0;
}

bool poseAnchorMatches(RootObject* o, unsigned int type, const char* sid,
                       float x, float y, float z) {
    if (!o || !sid || !sid[0]) return false;
    unsigned int h[5];
    if (!readObjectHand(o, h) || h[0] != type) return false;
    GameData* gd = o->getGameData();
    if (!gd || strcmp(gd->stringID.c_str(), sid) != 0) return false;
    Ogre::Vector3 p = o->getPosition();
    float dx = p.x - x, dy = p.y - y, dz = p.z - z;
    return dx * dx + dy * dy + dz * dz <= 25.0f;
}

bool readPoseAnchor(RootObject* o, char sid[48], float* x, float* y, float* z) {
    if (!o) return false;
    GameData* gd = o->getGameData();
    if (!gd || gd->stringID.empty() || gd->stringID.size() >= 48) return false;
    strcpy(sid, gd->stringID.c_str());
    Ogre::Vector3 p = o->getPosition();
    *x = p.x; *y = p.y; *z = p.z;
    return true;
}

struct PoseMint {
    GameWorld* world;
    RootObject* object;
    u32 sourceOwner;
    unsigned int wire[5], local[5];
    char sid[48];
};
std::vector<PoseMint> poseMints;

bool poseMintStillOurs(const PoseMint& m) {
    __try {
        RootObject* o = resolveObjectByHand(m.local);
        if (!o || o != m.object) return false;
        unsigned int h[5];
        if (!readObjectHand(o, h) || memcmp(h, m.local, sizeof(h)) != 0) return false;
        GameData* gd = o->getGameData();
        return gd && strcmp(gd->stringID.c_str(), m.sid) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool queuePoseMintRemoval(const PoseMint& m) {
    if (!poseMintStillOurs(m)) return true; // gone/replaced: never remove the replacement
    __try {
        // destroy schedules native kill-list removal. Already queued is safe;
        // attempting it again must not turn a false return into a new deletion.
        if (m.world->getIsInKillList(m.object)) return true;
        if (destroyBuildingByHand(m.world, m.local)) return true;
        return m.world->getIsInKillList(m.object);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool poseMintReusable(const PoseMint& m, const PoseFixtureRead& want) {
    if (!poseMintStillOurs(m)) return false;
    __try {
        return !m.world->getIsInKillList(m.object) && poseFixtureMatches(m.local, want);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

int findPoseParent(GameWorld* gw, unsigned int type, const char* sid,
                   float x, float y, float z, const unsigned int preferred[5],
                   RootObject** out) {
    *out = 0;
    unsigned int hands[256][5];
    bool complete = false;
    unsigned int n = listLoadedObjectHands(gw, type, x, y, z, 5.0f,
                                           hands, 256, &complete);
    if (!complete) return -1;
    __try {
        RootObject* unique = 0;
        bool ambiguous = false;
        for (unsigned int i = 0; i < n; ++i) {
            RootObject* o = poseDirectParent(hands[i]);
            if (!o) return -1;
            if (gw->getIsInKillList(o) || !poseAnchorMatches(o, type, sid, x, y, z))
                continue;
            // A verified full native/build mapping is stronger than geometry.
            if (preferred && memcmp(preferred, hands[i], sizeof(hands[i])) == 0) {
                *out = o; return 1;
            }
            if (unique && unique != o) ambiguous = true;
            unique = o;
        }
        if (ambiguous) return -1;
        *out = unique;
        return unique ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
} // namespace

// -1 unreadable metadata, 0 known-ineligible root, 1 complete usable descriptor.
// A metadata fault must not become "absent" in the creation census.
static int readPoseFixtureState(const unsigned int h[5], PoseFixtureRead* out) {
    if (!h || !out) return -1;
    if (h[0] != (unsigned int)BUILDING) return 0;
    memset(out, 0, sizeof(*out));
    RootObject* ro = resolveObjectByHand(h);
    if (!ro) return -1;
    __try {
        Building* b = static_cast<Building*>(ro);
        // A missing ambient usable can be reproduced without duplicating any
        // inventory. Containers and production machines use their existing paths.
        if (b->classType != BCTYPE_USABLE || !b->_buildState.isComplete ||
            b->getInventory()) return 0;
        GameData* gd = fillContRead(b, &out->fixture);
        if (!gd || gd->stringID.empty()) return -1;
        // Only a fully representable template id can describe a real fixture;
        // truncation must never mint a different template sharing its prefix.
        if (gd->stringID.size() >= sizeof(out->fixture.sid)) return 0;
        out->heading = b->getOrientation().getYaw().valueRadians();
        if (!_finite(out->fixture.x) || !_finite(out->fixture.y) ||
            !_finite(out->fixture.z) || !_finite(out->heading)) return -1;
        out->floor = b->floorNum;
        out->ownerPresent = b->owner != 0;
        out->outsideFurniture = b->isOutsideFurniture;
        facSidOf(b->owner, out->ownerSid, sizeof(out->ownerSid));
        if (out->ownerPresent && !out->ownerSid[0]) return -1;
        unsigned int parent[5];
        copyPoseHand(b->_town, parent);
        if (poseHandSet(parent)) {
            memcpy(out->town, parent, sizeof(parent));
            if (!readPoseAnchor(poseDirectParent(parent), out->townSid,
                    &out->townX, &out->townY, &out->townZ)) return -1;
        }
        copyPoseHand(b->isInsideBuilding, parent);
        if (poseHandSet(parent)) {
            if (parent[0] != (unsigned int)BUILDING) return -1;
            memcpy(out->inside, parent, sizeof(parent));
            if (!readPoseAnchor(poseDirectParent(parent), out->insideSid,
                    &out->insideX, &out->insideY, &out->insideZ)) return -1;
        }
        return out->fixture.sid[0] ? 1 : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

bool readPoseFixtureByHand(const unsigned int h[5], PoseFixtureRead* out) {
    return readPoseFixtureState(h, out) == 1;
}

static bool poseDescriptorsMatch(const PoseFixtureRead& got, const PoseFixtureRead& want) {
    if (!_finite(want.fixture.x) || !_finite(want.fixture.y) ||
        !_finite(want.fixture.z) || !_finite(want.heading) ||
        fabs((double)want.heading) > 3.141593) return false;
    if (!_finite(got.fixture.x) || !_finite(got.fixture.y) ||
        !_finite(got.fixture.z) || !_finite(got.heading)) return false;
    float dx = got.fixture.x - want.fixture.x, dy = got.fixture.y - want.fixture.y;
    float dz = got.fixture.z - want.fixture.z;
    float yaw = got.heading - want.heading;
    if (yaw > 3.14159265f) yaw -= 6.28318531f;
    else if (yaw < -3.14159265f) yaw += 6.28318531f;
    if (got.fixture.classType != want.fixture.classType ||
        strcmp(got.fixture.sid, want.fixture.sid) != 0 ||
        dx * dx + dy * dy + dz * dz > 25.0f ||
        fabs((double)yaw) > 0.05 || got.floor != want.floor ||
        got.outsideFurniture != want.outsideFurniture ||
        got.ownerPresent != want.ownerPresent ||
        strcmp(got.ownerSid, want.ownerSid) != 0 ||
        poseHandSet(got.town) != poseHandSet(want.town) ||
        poseHandSet(got.inside) != poseHandSet(want.inside)) return false;
    if (poseHandSet(want.town)) {
        dx = got.townX - want.townX; dy = got.townY - want.townY; dz = got.townZ - want.townZ;
        if (strcmp(got.townSid, want.townSid) != 0 ||
            dx * dx + dy * dy + dz * dz > 25.0f) return false;
    }
    if (poseHandSet(want.inside)) {
        dx = got.insideX - want.insideX; dy = got.insideY - want.insideY;
        dz = got.insideZ - want.insideZ;
        if (strcmp(got.insideSid, want.insideSid) != 0 ||
            dx * dx + dy * dy + dz * dz > 25.0f) return false;
    }
    return true;
}

bool poseFixtureMatches(const unsigned int local[5], const PoseFixtureRead& want) {
    PoseFixtureRead got;
    return readPoseFixtureState(local, &got) == 1 && poseDescriptorsMatch(got, want);
}

// Rejections must expose the exact compared metadata before the owned mint is
// destroyed. A partial native read is diagnostic only, never a usable descriptor.
static void logPoseMintDescriptor(const char* side, const PoseFixtureRead& d) {
    char line[1024];
    _snprintf(line, sizeof(line) - 1,
        "[posefixture] mint-descriptor side=%s hand=%u.%u.%u.%u.%u sid='%s' pos=%.3f,%.3f,%.3f yaw=%.6f class=%d inv=%d complete=%d ownerSet=%d owner='%s' floor=%d outside=%d town=%u.%u.%u.%u.%u townSid='%s' townPos=%.3f,%.3f,%.3f inside=%u.%u.%u.%u.%u insideSid='%s' insidePos=%.3f,%.3f,%.3f",
        side, d.fixture.hand[0], d.fixture.hand[1], d.fixture.hand[2],
        d.fixture.hand[3], d.fixture.hand[4], d.fixture.sid,
        d.fixture.x, d.fixture.y, d.fixture.z, d.heading, d.fixture.classType,
        d.fixture.hasInv, d.fixture.complete, d.ownerPresent ? 1 : 0,
        d.ownerSid, d.floor, d.outsideFurniture ? 1 : 0,
        d.town[0], d.town[1], d.town[2], d.town[3], d.town[4], d.townSid,
        d.townX, d.townY, d.townZ,
        d.inside[0], d.inside[1], d.inside[2], d.inside[3], d.inside[4], d.insideSid,
        d.insideX, d.insideY, d.insideZ);
    line[sizeof(line) - 1] = '\0'; coop::logLine(line);
}

#ifdef KENSHICOOP_HARNESS
// Evidence only; caller reserves one of 32 process-wide attempt slots.
// Never a readiness/authority witness: pair and persistent use remain separate.
static void logPoseOwnerSetter(const char* phase, GameWorld* gw,
    Building* fresh, Building* parent, const unsigned int local[5],
    const PoseFixtureRead& want, int state, const PoseFixtureRead& native) {
    __try {
        unsigned int actual[5] = { 0 }, parentHand[5] = { 0 };
        bool handRead = readObjectHand(fresh, actual);
        bool exact = handRead && memcmp(actual, local, sizeof(actual)) == 0 &&
            resolveObjectByHand(local) == fresh;
        bool parentRead = parent && readObjectHand(parent, parentHand);
        char parentOwner[48] = { 0 };
        facSidOf(parent ? parent->owner : 0, parentOwner, sizeof(parentOwner));
        Ogre::Vector3 p = parent ? parent->getPosition() : Ogre::Vector3::ZERO;
        Ogre::Quaternion q = parent ? parent->getOrientation() : Ogre::Quaternion::IDENTITY;
        Ogre::Quaternion fq = fresh->getOrientation();
        GameData* gd = parent ? parent->getGameData() : 0;
        char line[1536];
        _snprintf(line, sizeof(line) - 1,
            "[posefixture] owner-setter phase=%s author=%u wire=%u.%u.%u.%u.%u local=%u.%u.%u.%u.%u actual=%u.%u.%u.%u.%u object=%p exact=%d killed=%d nativeState=%d strict=%d doors=%u ownInterior=%d quat=%.9g,%.9g,%.9g,%.9g parent=%u.%u.%u.%u.%u parentObject=%p parentRead=%d parentKilled=%d parentSid='%s' parentOwnerSet=%d parentOwner='%s' parentPos=%.9g,%.9g,%.9g parentQuat=%.9g,%.9g,%.9g,%.9g",
            phase, want.sourceOwner, want.fixture.hand[0], want.fixture.hand[1],
            want.fixture.hand[2], want.fixture.hand[3], want.fixture.hand[4],
            local[0], local[1], local[2], local[3], local[4],
            actual[0], actual[1], actual[2], actual[3], actual[4],
            static_cast<void*>(fresh), exact ? 1 : 0,
            gw->getIsInKillList(fresh) ? 1 : 0, state,
            state == 1 && poseDescriptorsMatch(native, want) ? 1 : 0,
            (unsigned int)fresh->doors.size(), fresh->myInterior ? 1 : 0,
            fq.w, fq.x, fq.y, fq.z,
            parentHand[0], parentHand[1], parentHand[2], parentHand[3], parentHand[4],
            static_cast<void*>(parent), parentRead ? 1 : 0,
            parent && gw->getIsInKillList(parent) ? 1 : 0, gd ? gd->stringID.c_str() : "",
            parent && parent->owner ? 1 : 0, parentOwner, p.x, p.y, p.z,
            q.w, q.x, q.y, q.z);
        line[sizeof(line) - 1] = '\0'; coop::logLine(line);
        logPoseMintDescriptor(phase, native);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // Diagnostic failure must not change the native creation outcome.
        coop::logLine("[posefixture] owner-setter evidence unreadable");
    }
}
#endif

int findPoseFixtureByDescriptor(GameWorld* gw, const PoseFixtureRead& want,
                                unsigned int out[5]) {
    if (!gw || !out) return -1;
    memset(out, 0, 5 * sizeof(unsigned int));
    unsigned int hands[256][5];
    bool complete = false;
    unsigned int n = listLoadedObjectHands(gw, (unsigned int)BUILDING,
        want.fixture.x, want.fixture.y, want.fixture.z, 5.0f, hands, 256, &complete);
    if (!complete) return -1; // a partial registry proves neither absence nor uniqueness
    __try {
        bool found = false;
        for (unsigned int i = 0; i < n; ++i) {
            RootObject* o = resolveObjectByHand(hands[i]);
            if (!o) return -1;
            if (gw->getIsInKillList(o)) continue;
            PoseFixtureRead got;
            int state = readPoseFixtureState(hands[i], &got);
            if (state < 0) return -1;
            if (state == 0) continue;
            if (!poseDescriptorsMatch(got, want)) {
                // A conflicting native root is not proof of absence. As in
                // procedural bed creation, never cover an existing same-place
                // fixture with a new copy merely because its metadata differs.
                if (strcmp(got.fixture.sid, want.fixture.sid) == 0 &&
                    got.floor == want.floor &&
                    fabs(got.fixture.x - want.fixture.x) <= 0.005f &&
                    fabs(got.fixture.y - want.fixture.y) <= 0.005f &&
                    fabs(got.fixture.z - want.fixture.z) <= 0.005f) {
                    // Only our same-author/full-wire replica may be replaced
                    // by materializePoseFixture's owned retirement path.
                    bool ownedReplacement = false;
                    for (unsigned int j = 0; j < poseMints.size(); ++j) {
                        const PoseMint& m = poseMints[j];
                        if (m.world == gw && m.sourceOwner == want.sourceOwner &&
                            m.object == o &&
                            memcmp(m.wire, want.fixture.hand, sizeof(m.wire)) == 0 &&
                            poseMintStillOurs(m)) {
                            ownedReplacement = true; break;
                        }
                    }
                    if (!ownedReplacement) return -1;
                }
                continue;
            }
            if (found && memcmp(out, hands[i], sizeof(hands[i])) != 0) return -1;
            memcpy(out, hands[i], sizeof(hands[i])); found = true;
        }
        return found ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int materializePoseFixture(GameWorld* gw, const PoseFixtureRead& want,
                           const unsigned int localInside[5], unsigned int out[5]) {
    if (out) memset(out, 0, 5 * sizeof(unsigned int));
    if (!gw || !out || !gw->theFactory || !g_createBldgFn || !g_terrainHeightFn ||
        !g_destroyObjFn || !want.fixture.complete || want.fixture.hasInv ||
        want.fixture.classType != (int)BCTYPE_USABLE || !want.fixture.sid[0] ||
        (want.ownerPresent && !want.ownerSid[0]) ||
        !_finite(want.fixture.x) || !_finite(want.fixture.y) ||
        !_finite(want.fixture.z) || !_finite(want.heading) ||
        fabs((double)want.heading) > 3.141593) return 0;
    // Only the same authenticated origin/wire subject can reuse our creation.
    unsigned int replacement = (unsigned int)poseMints.size();
    for (unsigned int i = 0; i < poseMints.size(); ++i) {
        if (poseMints[i].world != gw || poseMints[i].sourceOwner != want.sourceOwner ||
            memcmp(poseMints[i].wire, want.fixture.hand, sizeof(poseMints[i].wire)) != 0)
            continue;
        if (poseMintReusable(poseMints[i], want)) {
            memcpy(out, poseMints[i].local, sizeof(poseMints[i].local));
            return 1;
        }
        replacement = i;
        break;
    }
    Faction* owner = want.ownerPresent ? factionBySidC(gw, want.ownerSid) : 0;
    if (want.ownerPresent && !owner) return 0; // unknown != player/default ownership
    char ownerSid[sizeof(want.ownerSid) + 1];
    facSidOf(owner, ownerSid, sizeof(ownerSid));
    if (want.ownerPresent && strcmp(ownerSid, want.ownerSid) != 0) return 0;
    GameData* tmpl = findItemTemplateImpl(gw, want.fixture.sid, (unsigned int)BUILDING);
    if (!tmpl) return 0;
    Building* created = 0;
    int suppression = g_buildCaptureSuppress;
    __try {
        TownBase* town = 0;
        if (poseHandSet(want.town)) {
            if (want.town[0] != (unsigned int)TOWN) return 0;
            RootObject* parent = 0;
            if (findPoseParent(gw, TOWN, want.townSid, want.townX, want.townY,
                               want.townZ, 0, &parent) != 1) return 0;
            town = static_cast<TownBase*>(parent);
        }
        Building* inside = 0;
        if (poseHandSet(want.inside)) {
            if (want.inside[0] != (unsigned int)BUILDING) return 0;
            RootObject* parent = 0;
            if (findPoseParent(gw, BUILDING, want.insideSid, want.insideX, want.insideY,
                               want.insideZ, localInside, &parent) != 1) return 0;
            inside = static_cast<Building*>(parent);
        }
        // Proof immediately before creation: a failed, partial, ambiguous or
        // now-matching registry is never permission to duplicate a native root.
        unsigned int present[5];
        if (findPoseFixtureByDescriptor(gw, want, present) != 0) return 0;
        if (replacement < poseMints.size()) {
            if (!queuePoseMintRemoval(poseMints[replacement])) {
                coop::logLine("[posefixture] replacement refused: owned removal enqueue failed");
                return 0;
            }
            poseMints.erase(poseMints.begin() + replacement);
        }
        float ground = g_terrainHeightFn(want.fixture.x, want.fixture.z);
        // An interior-linked prop is based on its native parent's elevation,
        // not terrain. Subtracting terrain applied the foundation twice.
        float baseY = inside ? inside->getPosition().y : ground;
        Ogre::Vector3 pos(want.fixture.x, want.fixture.y - baseY, want.fixture.z);
        Ogre::Quaternion rot(Ogre::Radian(want.heading), Ogre::Vector3::UNIT_Y);
        ++g_buildCaptureSuppress;
        created = g_createBldgFn(gw->theFactory, tmpl, pos, town, owner, rot,
            /*callback*/0, /*layout: never guessed*/0, /*doorOf*/0, /*state*/0,
            inside, /*invisible*/false, /*complete*/true, /*foliage*/false,
            want.floor, want.outsideFurniture);
        g_buildCaptureSuppress = suppression;
        if (!created) return 0;
        unsigned int h[5] = { 0 };
        bool handRead = readObjectHand(static_cast<RootObject*>(created), h);
        PoseFixtureRead got; memset(&got, 0, sizeof(got));
        int nativeState = handRead ? readPoseFixtureState(h, &got) : -1;
        __try {
            // createBuilding can replace the requested faction with a parent's
            // or nofac, including outdoors. Restore only this same fresh live
            // childless mint: setFaction propagates to doors and its own interior.
            if (nativeState == 1 && owner && created->owner != owner &&
                memcmp(got.fixture.hand, h, sizeof(h)) == 0 &&
                resolveObjectByHand(h) == created && !gw->getIsInKillList(created) &&
                !created->imADoor && created->doors.size() == 0 && !created->myInterior) {
#ifdef KENSHICOOP_HARNESS
                // Never reset across worlds: repeated failed native mints must
                // not turn the proof logger into an unbounded retry log.
                static unsigned int ownerSetterProofAttempts = 0;
                const bool logOwnerSetter = ownerSetterProofAttempts < 32;
                if (logOwnerSetter) {
                    ++ownerSetterProofAttempts;
                    logPoseMintDescriptor("OWNER_SET_WANT", want);
                    logPoseOwnerSetter("OWNER_SET_BEFORE", gw, created, inside, h,
                        want, nativeState, got);
                }
#endif
                created->setFaction(owner, 0);
                nativeState = readPoseFixtureState(h, &got);
#ifdef KENSHICOOP_HARNESS
                if (logOwnerSetter)
                    logPoseOwnerSetter("OWNER_SET_AFTER", gw, created, inside, h,
                        want, nativeState, got);
#endif
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            nativeState = -1; // the existing rejection path removes our failed mint
        }
        if (nativeState != 1 || !poseDescriptorsMatch(got, want)) {
            __try {
                char rejection[640];
                _snprintf(rejection, sizeof(rejection) - 1,
                    "[posefixture] mint rejected native descriptor mismatch author=%u wire=%u.%u.%u.%u.%u local=%u.%u.%u.%u.%u handRead=%d nativeState=%d ground=%.3f rawClass=%d rawInv=%d rawComplete=%d rawTown=%u.%u.%u.%u.%u rawInside=%u.%u.%u.%u.%u",
                    want.sourceOwner, want.fixture.hand[0], want.fixture.hand[1],
                    want.fixture.hand[2], want.fixture.hand[3], want.fixture.hand[4],
                    h[0], h[1], h[2], h[3], h[4], handRead ? 1 : 0, nativeState, ground,
                    (int)created->classType, created->getInventory() ? 1 : 0,
                    created->_buildState.isComplete ? 1 : 0,
                    (u32)created->_town.type, created->_town.container, created->_town.containerSerial,
                    created->_town.index, created->_town.serial,
                    (u32)created->isInsideBuilding.type, created->isInsideBuilding.container,
                    created->isInsideBuilding.containerSerial, created->isInsideBuilding.index,
                    created->isInsideBuilding.serial);
                rejection[sizeof(rejection) - 1] = '\0'; coop::logLine(rejection);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                coop::logLine("[posefixture] mint rejected native descriptor mismatch: raw metadata unreadable");
            }
            logPoseMintDescriptor("WANT", want);
            logPoseMintDescriptor("NATIVE", got);
            if (g_destroyObjFn) {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                const char* previousOrigin=beginNativeWorldItemWorkOrigin("building_rejected_pose_fixture_destroy");
                __try {
#endif
                g_destroyObjFn(gw, static_cast<RootObject*>(created), false, "coop-pose-reject");
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
            }
            return 0;
        }
        PoseMint m;
        m.world = gw; m.object = static_cast<RootObject*>(created);
        m.sourceOwner = want.sourceOwner;
        memcpy(m.wire, want.fixture.hand, sizeof(m.wire));
        memcpy(m.local, h, sizeof(m.local));
        strncpy(m.sid, want.fixture.sid, sizeof(m.sid) - 1); m.sid[sizeof(m.sid) - 1] = '\0';
        poseMints.push_back(m);
        memcpy(out, h, sizeof(h));
        char line[320];
        _snprintf(line, sizeof(line) - 1,
            "[posefixture] mint wire=%u.%u.%u.%u.%u local=%u.%u.%u.%u.%u sid='%s' owner='%s' pos=%.2f,%.2f,%.2f yaw=%.4f floor=%d outside=%d",
            m.wire[0], m.wire[1], m.wire[2], m.wire[3], m.wire[4],
            h[0], h[1], h[2], h[3], h[4], m.sid, want.ownerSid,
            want.fixture.x, want.fixture.y, want.fixture.z, want.heading,
            want.floor, want.outsideFurniture ? 1 : 0);
        line[sizeof(line) - 1] = '\0'; coop::logLine(line);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_buildCaptureSuppress = suppression;
        coop::logLine("[posefixture] native mint faulted");
        return -1;
    }
}

void clearMaterializedPoseFixtures() {
    unsigned int owned = 0, queued = 0, failed = 0, lostIdentity = 0;
    for (unsigned int i = 0; i < poseMints.size(); ++i) {
        if (!poseMintStillOurs(poseMints[i])) { ++lostIdentity; continue; }
        ++owned;
        if (queuePoseMintRemoval(poseMints[i])) ++queued;
        else ++failed;
    }
    // Called BEFORE admitted native loads while the old world is alive.
    // Never carry pointer-derived ownership into the next world's allocations,
    // even when an enqueue failed: native teardown owns that old-world object.
    poseMints.clear();
    if (owned || lostIdentity) {
        char line[160];
        _snprintf(line, sizeof(line) - 1,
            "[posefixture] clear owned=%u queued=%u failed=%u lostIdentity=%u",
            owned, queued, failed, lostIdentity);
        line[sizeof(line) - 1] = '\0'; coop::logLine(line);
    }
}

// Find the resource MINE nearest the leader. Matched on CLASS, not template
// name the way findWorkFixtureNear matches a bench: a mine is named for the ore
// it yields ('Copper Resource', 'Iron Resource', ...), so there is no shared
// substring to key on, while BCTYPE_PRODUCTION picks it out exactly.
//
// The radius is wide on purpose. A mine's ORIGIN can sit far from the spot a
// miner actually occupies - 38.9 m on the mine1 copper node - which is the same
// offset that exempts work fixtures from the seat distance gate. A 60 u search
// like the bench one would miss a mine the leader is standing at.
RootObject* findMineNear(GameWorld* gw) {
    if (!gw || !g_getObjsFn || !gw->player) return 0;
    if (gw->player->playerCharacters.size() == 0) return 0;
    __try {
        Character* leader = gw->player->playerCharacters[0];
        if (!leader) return 0;
        Ogre::Vector3 center = leader->getPosition();
        g_npcQuery.clear();
        g_getObjsFn(gw, &g_npcQuery, &center, 150.0f, BUILDING, 256, 0);
        unsigned int total = g_npcQuery.size();
        RootObject* best = 0; float bestD2 = 1e18f;
        for (unsigned int i = 0; i < total; ++i) {
            RootObject* o = g_npcQuery[i];
            if (!o) continue;
            Building* b = static_cast<Building*>(o);
            if ((int)b->classType != (int)BCTYPE_PRODUCTION) continue;
            if (!b->_buildState.isComplete) continue;
            Ogre::Vector3 p = o->getPosition();
            float dx = p.x - center.x, dz = p.z - center.z;
            float d2 = dx * dx + dz * dz;
            if (d2 < bestD2) { bestD2 = d2; best = o; }
        }
        return best;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// ---- Protocol 55: runtime-fixture identity ---------------------------------

// Horizontal search radius (world units) for pairing a peer's fixture row to a
// local building. See findFixtureByPosSid for why this is loose.
static const float FIXTURE_MATCH_DIST = 5.0f;

// Match a peer's fixture description to the LOCAL object that is the same
// physical thing. Used only when the peer's hand does not resolve here, which
// for a terrain-node mine is always: each client instantiates its own building
// for the node, so the hands differ while the POSITION is terrain-anchored and
// agrees to the decimetre (measured -51566.5,-2515.7 on both clients for the
// same mine). Position is therefore the match key; the template sid and the
// class are guards, so a co-located building of a different kind can never be
// paired. Nearest wins among the candidates that pass both guards.
//
// FIXTURE_MATCH_DIST is generous relative to the observed agreement because the
// cost of a miss is high (no pairing = the original bug) while a false pair is
// prevented by the guards, not by the radius: two DIFFERENT instances of the
// same template within a few metres of each other do not occur for the machine
// classes this channel announces.
bool findFixtureByPosSid(GameWorld* gw, float x, float y, float z,
                         const char* sid, int classType, unsigned int out[5]) {
    if (!gw || !out || !sid || !sid[0]) return false;
    unsigned int hands[256][5]; bool complete=false;
    unsigned int count=listLoadedObjectHands(gw,BUILDING,x,y,z,FIXTURE_MATCH_DIST,hands,256,&complete);
    if (!complete) return false;
    bool found=false;
    __try {
        for (unsigned int i=0;i<count;++i) {
            RootObject* root=resolveObjectByHand(hands[i]);
            if (!root) return false;
            Building* building=static_cast<Building*>(root);
            if (classType>=0 && (int)building->classType!=classType) continue;
            GameData* data=root->getGameData();
            if (!data) return false;
            if (strcmp(data->stringID.c_str(),sid)!=0) continue;
            if (!building->_buildState.isComplete) return false;
            Ogre::Vector3 position=root->getPosition();
            const float dx=position.x-x,dy=position.y-y,dz=position.z-z;
            if (dx*dx+dz*dz>FIXTURE_MATCH_DIST*FIXTURE_MATCH_DIST || fabs((double)dy)>0.5) continue;
            if (found) return false; // no nearest-node alias across adjacent or stacked fixtures
            memcpy(out,hands[i],sizeof(hands[i])); found=true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return found;
}

int ensureVendorStock(GameWorld* gw, const unsigned int vHand[5]) {
    (void)gw;
    if (!vHand) return -1;
    RootObject* ro = resolveObjectByHand(vHand);
    if (!ro) return -1;
    __try {
        Inventory* inv = invOf(ro);
        if (inv) return 1;
        if (!g_getPlatoonFn || !g_platoonRefreshInvFn) {
            coop::logLine("[shop] ensure-stock fns-unresolved"); return 0;
        }
        // The hand enumerated under SHOP_TRADER_CLASS, so this IS a ShopTrader.
        ShopTrader* st = static_cast<ShopTrader*>(ro);
        Character* trader = traderOf(st);
        if (!trader) { coop::logLine("[shop] ensure-stock trader-null"); return 0; }
        ActivePlatoon* ap = g_getPlatoonFn(trader);
        if (!ap) { coop::logLine("[shop] ensure-stock platoon-null"); return 0; }
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        const char* previousOrigin=beginNativeWorldItemWorkOrigin("platoon_stock_ensure_vendor");
        __try {
#endif
        g_platoonRefreshInvFn(ap, /*firstTime=*/true);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
        inv = invOf(ro);
        if (!inv) coop::logLine("[shop] ensure-stock refresh-ran inv-still-null");
        return inv ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int probeVendorBuy(GameWorld* gw, const unsigned int vHand[5],
                   const unsigned int buyerHand[5],
                   char* outSid, unsigned int sidLen) {
    if (outSid && sidLen) outSid[0] = '\0';
    if (!gw || !vHand || !buyerHand || !g_buyItemFn) return -1;
    RootObject* vendor = resolveObjectByHand(vHand);
    Character*  buyer  = resolveCharByHand(buyerHand[3], buyerHand[4], buyerHand[0],
                                           buyerHand[1], buyerHand[2]);
    if (!vendor || !buyer) {
        char b[96];
        _snprintf(b, sizeof(b) - 1, "[shop] probe-buy unresolved vendor=%d buyer=%d",
                  vendor ? 1 : 0, buyer ? 1 : 0);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        return -1;
    }
    __try {
        // Same stock-container pick as listVendorsNear: the ShopTrader's own
        // (lazy) Inventory first, else the trader CHARACTER's - whether buyItem
        // works against the character container is itself probe evidence.
        int src = 0;
        Inventory* vinv = invOf(vendor);
        if (vinv) src = 1;
        if (!vinv) {
            Character* trader = traderOf(static_cast<ShopTrader*>(vendor));
            if (trader) {
                vinv = invOf(static_cast<RootObject*>(trader));
                if (vinv) src = 2;
            }
        }
        if (!vinv) { coop::logLine("[shop] probe-buy vendor-inv-null"); return -1; }
        {
            char sb[64];
            _snprintf(sb, sizeof(sb) - 1, "[shop] probe-buy inv-src=%d", src);
            sb[sizeof(sb) - 1] = '\0'; coop::logLine(sb);
        }
        // Pick the first LOOSE stack in the vendor's stock as the purchase subject.
        InvItemEntry ent[96];
        Item* items[96];
        unsigned int ne = readInvItems(vinv, ent, items, 96);
        Item* pick = 0; int pickIdx = -1;
        for (unsigned int i = 0; i < ne; ++i) {
            if (!items[i] || ent[i].equipped) continue;
            pick = items[i]; pickIdx = (int)i; break;
        }
        if (!pick) { coop::logLine("[shop] probe-buy no-stock"); return 0; }
        if (outSid && sidLen) {
            strncpy(outSid, ent[pickIdx].stringID, sidLen - 1);
            outSid[sidLen - 1] = '\0';
        }
        // BEFORE / AFTER evidence: vendor cash + stock, buyer tab wallet. What one
        // local buyItem mutates (and what, if anything, crosses today) IS the probe
        // deliverable - the oracle only requires the pair of lines to exist.
        int vMoney0 = -1, vMoney1 = -1, w0 = -1, w1 = -1;
        __try { vMoney0 = vendor->getMoney(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        Ownerships* ow = walletOf(buyer);
        if (ow && g_ownGetMoneyFn) w0 = g_ownGetMoneyFn(ow);
        char b[224];
        _snprintf(b, sizeof(b) - 1,
                  "[shop] BUY-BEFORE sid='%s' type=%u qty=%u vendorMoney=%d stock=%u wallet=%d",
                  ent[pickIdx].stringID, ent[pickIdx].itemType,
                  (unsigned int)ent[pickIdx].quantity, vMoney0, ne, w0);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        Item* got = g_buyItemFn(vinv, pick, static_cast<RootObject*>(buyer));
        unsigned int ne1 = readInvItems(vinv, ent, 0, 96);
        __try { vMoney1 = vendor->getMoney(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (ow && g_ownGetMoneyFn) w1 = g_ownGetMoneyFn(ow);
        _snprintf(b, sizeof(b) - 1,
                  "[shop] BUY-AFTER ok=%d vendorMoney=%d stock=%u wallet=%d",
                  got ? 1 : 0, vMoney1, ne1, w1);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        return got ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[shop] probe-buy SEH-except");
        return -1;
    }
}



} // namespace engine
} // namespace coop

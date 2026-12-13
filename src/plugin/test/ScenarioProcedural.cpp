#include "ScenarioSupport.h"
#include "../sync/ProceduralWorldSync.h"
#include "../game/EngineEnvironmentItems.h"
#include <core/Functions.h>
#include <kenshi/Building/UseableStuff.h>
#include <kenshi/Character.h>
#include <kenshi/Item.h>
#include <kenshi/CharBody.h>
#include <kenshi/Tasker.h>
#include <kenshi/AI/AITaskSystem.h>
#include <kenshi/AI/AI.h>
#include <kenshi/GameWorld.h>
#include <kenshi/Globals.h>
#include <kenshi/PlayerInterface.h>
#include <kenshi/Enums.h>
#include <kenshi/Town.h>
#include <kenshi/Faction.h>
#include <kenshi/FactionRelations.h>
#include <bitset>
#include <vector>
#include <windows.h>
#ifdef KENSHICOOP_HARNESS
#include <intrin.h>
#include <kenshi/Platoon.h>
#pragma intrinsic(_ReturnAddress)
#endif

namespace coop { namespace {
// Keep native dereferences in a POD-only SEH leaf, not the vector-owning caller.
bool nativeOccupant(const unsigned int bed[5], unsigned int out[5]) {
    RootObject* object = engine::resolveObjectByHand(bed);
    typedef const hand& (__fastcall* OccupantFn)(const UseableStuff*);
    OccupantFn fn = reinterpret_cast<OccupantFn>(KenshiLib::GetRealAddress(&UseableStuff::getOccupant));
    if (!object || !fn) return false;
    __try {
        const hand& h = fn(reinterpret_cast<const UseableStuff*>(object));
        out[0]=(unsigned int)h.type; out[1]=h.container; out[2]=h.containerSerial;
        out[3]=h.index; out[4]=h.serial;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Read native eligibility without reserving, operating or releasing a slot.
bool nativeBedAccess(const unsigned int bed[5], const unsigned int actor[5],
                     bool* freeSlot, bool* couldOperate, int* cost=0, bool* power=0) {
    RootObject* object=engine::resolveObjectByHand(bed);
    if (!object) return false;
    __try {
        hand who(actor[3],actor[4],(itemType)actor[0],actor[1],actor[2]);
        UseableStuff* furniture=reinterpret_cast<UseableStuff*>(object);
        *freeSlot=furniture->isFreeSlot(who);
        *couldOperate=furniture->couldIOperate(who);
        // Explicit preparation diagnostic only; ordinary passive trace callers
        // leave these null and never re-evaluate the native cost policy.
        if (cost || power) {
            Character* c=engine::resolveCharByHand(actor[3],actor[4],actor[0],actor[1],actor[2]);
            if (!c) return false;
            if (power) *power=furniture->hasPower();
            if (cost) *cost=furniture->getCostToUse(c);
        }
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Passive SDK task state only. Never evaluate requirements, score a goal,
// reserve furniture, complete a task or dereference a previous-frame action.
struct NativeBedTaskRead {
    int action,order,completed,impossible,jobs,idle,requirements,results;
    unsigned int subject[5];
    int requirement[11][3],result[11][3];
};
typedef Tasker* (__fastcall* FirstOrderFn)(OrdersReceiver*);
FirstOrderFn nativeFirstOrderReader() {
    static FirstOrderFn firstOrder=reinterpret_cast<FirstOrderFn>(
        KenshiLib::GetRealAddress(&OrdersReceiver::getFirstOrder));
    return firstOrder;
}
bool nativeBedTaskState(Character* c,NativeBedTaskRead* out,FirstOrderFn firstOrder) {
    memset(out,0,sizeof(*out)); out->action=out->order=65535;
    if (!c || !firstOrder) return false;
    __try {
        CharBody* body=c->body;
        AI* ai=c->ai;
        AITaskSytem* tasks=ai?ai->taskSystemAI:0;
        if (!body || !ai || !tasks || body->ai!=ai || ai->me!=c ||
            ai->body!=body || tasks->character!=c || tasks->body!=body) return false;
        out->completed=tasks->_taskCompletedFlag?1:0;
        out->impossible=tasks->_taskImpossibleFlag?1:0;
        out->jobs=tasks->doJobsEnabled?1:0; out->idle=body->amIdle?1:0;
        Tasker* action=body->currentAction;
        Tasker* order=firstOrder(tasks);
        if (order && order->taskData) {
            out->order=(int)order->taskData->key;
            const hand& h=order->subject;
            out->subject[0]=(unsigned int)h.type; out->subject[1]=h.container;
            out->subject[2]=h.containerSerial; out->subject[3]=h.index; out->subject[4]=h.serial;
        }
        if (action && action->taskData) {
            const TaskData* data=action->taskData;
            out->action=(int)data->key;
            if (data->numRequirements<0 || data->numRequirements>11 ||
                data->numResults<0 || data->numResults>11) return false;
            out->requirements=data->numRequirements; out->results=data->numResults;
            for (int i=0;i<data->numRequirements;++i) {
                out->requirement[i][0]=(int)data->requirements[i].key;
                out->requirement[i][1]=data->requirements[i].val?1:0;
                out->requirement[i][2]=data->requirements[i].progressionOnly?1:0;
            }
            for (int i=0;i<data->numResults;++i) {
                out->result[i][0]=(int)data->results[i].key;
                out->result[i][1]=data->results[i].val?1:0;
                out->result[i][2]=data->results[i].progressionOnly?1:0;
            }
        }
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Read the engine's cached plan context, never evaluate or repair that plan.
struct NativeBedPlanRead {
    unsigned int indoor[5],copied;
    unsigned __int64 length;
    int walls;
    char reason[256];
};
bool nativeBedPlan(Character* c,NativeBedPlanRead* out) {
    memset(out,0,sizeof(*out));
    if (!c) return false;
    __try {
        CharBody* body=c->body; AI* ai=c->ai;
        AITaskSytem* tasks=ai?ai->taskSystemAI:0;
        if (!body || !ai || !tasks || body->ai!=ai || ai->me!=c ||
            ai->body!=body || tasks->character!=c || tasks->body!=body) return false;
        const hand& h=c->_destinationInsideBuilding;
        out->indoor[0]=(unsigned int)h.type; out->indoor[1]=h.container;
        out->indoor[2]=h.containerSerial; out->indoor[3]=h.index; out->indoor[4]=h.serial;
        out->walls=c->_destinationInsideWalls;
        const std::string& reason=tasks->failedGOAPGoalDebugString;
        const size_t length=reason.size();
        if (length>reason.capacity()) return false;
        out->length=(unsigned __int64)length;
        out->copied=length<sizeof(out->reason)-1?(unsigned int)length:sizeof(out->reason)-1;
        const char* data=reason.data();
        if (out->copied && !data) return false;
        for (unsigned int i=0;i<out->copied;++i) out->reason[i]=data[i];
        out->reason[out->copied]=0;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        memset(out,0,sizeof(*out));
        return false;
    }
}
#ifdef KENSHICOOP_HARNESS
// Opt-in passive observation only. Native pointers below are numeric identities,
// never retained references to resolve/dereference on a later scenario tick.
enum { BED_TRACE_STATES=24, BED_TRACE_QUEUE=32, BED_TRACE_KEYS=64 };
enum NativeBedTraceReceiver { BED_TRACE_AI, BED_TRACE_BODY, BED_TRACE_FIXTURE };
struct NativeBedTraceScope {
    ULONG_PTR owner,character,ai,body,tasks,fixture;
    u64 world,id,publishedMs,expiresMs,windowEndMs;
    u32 load,epoch,localId,generation;
    int regionX,regionZ;
    unsigned long elapsedMs;
    unsigned int actor[5],canonical[5],bed[5];
};
struct NativeBedTraceAction {
    int read,task,hasAction,mode,startTime,endTime;
    ULONG_PTR tasker,vtable,runAction,endAction,function;
    unsigned int subject[5],subTarget[5],furniture[5];
    float location[3];
};
struct NativeBedTraceState {
    u64 enteredMs,returnedMs;
    ULONG_PTR caller;
    int read,key,desired,progression,result;
    unsigned int target[5];
    float location[3];
};
struct NativeBedTraceEvent {
    NativeBedTraceScope scope;
    NativeBedTraceAction action,afterAction;
    NativeBedTraceState states[BED_TRACE_STATES];
    u64 call,parent,enteredMs,returnedMs;
    ULONG_PTR receiver,caller,stack[6];
    unsigned int thread,depth,stateCount,statesOmitted,statesScopeDropped,stackCount;
    int kind,task,inputRead,subAfterRead,autoTarget,result;
    int impossibleBeforeRead,impossibleBefore,impossibleAfterRead,impossibleAfter;
    int nativeValueRead,nativeValue;
    ULONG_PTR nativeFixture,nativeActor;
    unsigned int target[5],subTarget[5],subAfter[5];
    float location[3],nativeDelta;
};
struct NativeBedTraceStateKey {
    int read,key,desired,progression,result;
    unsigned int target[5];
};
struct NativeBedTraceKey {
    NativeBedTraceScope scope;
    ULONG_PTR caller;
    int kind,task,inputRead,subAfterRead,autoTarget,result,actionRead,actionTask;
    int impossibleBeforeRead,impossibleBefore,impossibleAfterRead,impossibleAfter;
    int nativeValueRead,nativeValue;
    ULONG_PTR nativeReceiver,nativeFixture,nativeActor;
    unsigned int target[5],subTarget[5],subAfter[5],subject[5],actionSubTarget[5];
    int actionHasAction,actionMode,afterRead,afterTask,afterHasAction,afterMode;
    ULONG_PTR actionFunction,afterFunction;
    ULONG_PTR actionVtable,actionRunAction,actionEndAction,afterVtable,afterRunAction,afterEndAction;
    int actionIdentityChanged;
    unsigned int furniture[5],afterSubject[5],afterSubTarget[5],afterFurniture[5];
    unsigned int stateCount,statesOmitted,statesScopeDropped;
    NativeBedTraceStateKey states[BED_TRACE_STATES];
};
SRWLOCK nativeBedTraceLock=SRWLOCK_INIT;
NativeBedTraceScope nativeBedTraceScope={0};
NativeBedTraceEvent nativeBedTraceQueue[4][BED_TRACE_QUEUE];
NativeBedTraceKey nativeBedTraceKeys[4][BED_TRACE_KEYS];
unsigned int nativeBedTraceHead[4]={0},nativeBedTraceCount[4]={0},nativeBedTraceSeen[4]={0};
u64 nativeBedTraceCalls[4]={0},nativeBedTraceDedup[4]={0};
u64 nativeBedTraceQueueDropped[4]={0},nativeBedTraceBudgetDropped[4]={0};
const unsigned int nativeBedTraceBudget[4]={32,64,64,32};
ULONG_PTR nativeBedTraceOwner=0;
u32 nativeBedTraceGeneration=0;
bool nativeBedTraceAttempted=false;
unsigned int nativeBedTraceInstalledMask=0;
volatile LONG nativeBedTraceActive=0,nativeBedTraceScopeBusy=0,nativeBedTraceRecordBusy=0;
volatile LONG nativeBedTraceExpired=0,nativeBedTraceStaleDropped=0;
// Never reset while an admitted callback may still return from the engine.
volatile LONG nativeBedTraceInFlight=0;
__declspec(align(8)) volatile LONG64 nativeBedTraceCallId=0;
__declspec(thread) NativeBedTraceEvent* nativeBedTraceNested=0;
typedef bool (__fastcall* NativeBedRequirementsFn)(TaskData*,AI*,const hand&,
    const Ogre::Vector3&,hand&,bool,StateType&);
typedef bool (__fastcall* NativeBedStateFn)(AI*,const TaskStateData&,const hand&,const Ogre::Vector3&);
typedef void (__fastcall* NativeBedImpossibleFn)(CharBody*);
NativeBedRequirementsFn nativeBedRequirementsOriginal=0;
NativeBedStateFn nativeBedStateOriginal=0;
NativeBedImpossibleFn nativeBedImpossibleOriginal=0;
typedef void (__fastcall* NativeBedUpdateFn)(CharBody*,float);
NativeBedUpdateFn nativeBedUpdateOriginal=0;
NativeBedImpossibleFn nativeBedEndOriginal=0;
typedef void (__fastcall* NativeBedTaskImpossibleFn)(AITaskSytem*);
NativeBedTaskImpossibleFn nativeBedTaskImpossibleOriginal=0;
typedef bool (__fastcall* NativeBedPowerFn)(UseableStuff*);
typedef int (__fastcall* NativeBedCostFn)(UseableStuff*,Character*);
typedef bool (__fastcall* NativeBedPermissionFn)(Ownerships*,Building*,Character*);
NativeBedPowerFn nativeBedPowerOriginal=0;
NativeBedCostFn nativeBedCostOriginal=0;
NativeBedPermissionFn nativeBedPermissionOriginal=0;

void nativeBedTraceHand(const hand& h,unsigned int out[5]) {
    out[0]=(unsigned int)h.type; out[1]=h.container; out[2]=h.containerSerial;
    out[3]=h.index; out[4]=h.serial;
}
bool nativeBedTraceIdentity(Character* c,NativeBedTraceScope* out) {
    __try {
        AI* ai=c?c->ai:0; CharBody* body=c?c->body:0;
        AITaskSytem* tasks=ai?ai->taskSystemAI:0;
        if (!ai || !body || !tasks || ai->me!=c || ai->body!=body || body->ai!=ai ||
            body->character!=c || tasks->character!=c || tasks->body!=body) return false;
        out->character=(ULONG_PTR)c; out->ai=(ULONG_PTR)ai;
        out->body=(ULONG_PTR)body; out->tasks=(ULONG_PTR)tasks;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void nativeBedTraceAction(AI* ai,const NativeBedTraceScope& scope,NativeBedTraceAction* out) {
    out->task=-1; out->hasAction=-1;
    __try {
        CharBody* body=ai->body;
        if ((ULONG_PTR)ai!=scope.ai || (ULONG_PTR)ai->me!=scope.character ||
            (ULONG_PTR)body!=scope.body || !body || body->ai!=ai ||
            (ULONG_PTR)body->character!=scope.character ||
            (ULONG_PTR)ai->taskSystemAI!=scope.tasks) return;
        out->mode=(int)body->character->inSomething;
        nativeBedTraceHand(body->character->inWhat,out->furniture);
        Tasker* action=body->currentAction;
        if (action) {
            out->tasker=(ULONG_PTR)action;
            const unsigned char* table=0; memcpy(&table,action,sizeof(table));
            out->vtable=(ULONG_PTR)table;
            if (table) {
                // SDK Tasker slots: destructor, start, run, end, finished.
                // Read identities only; never invoke slots or saved Taskers.
                memcpy(&out->runAction,table+2*sizeof(void*),sizeof(out->runAction));
                memcpy(&out->endAction,table+3*sizeof(void*),sizeof(out->endAction));
            }
            if (action->taskData) {
                out->task=(int)action->taskData->key;
                out->hasAction=action->taskData->hasAction?1:0;
                out->function=(ULONG_PTR)action->taskData->scoreFunction;
            }
            out->startTime=action->startTime; out->endTime=action->endTime;
            nativeBedTraceHand(action->subject,out->subject);
            nativeBedTraceHand(action->currentSubTarget,out->subTarget);
            out->location[0]=action->location.x; out->location[1]=action->location.y;
            out->location[2]=action->location.z;
        }
        out->read=1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->read=0; }
}
void nativeBedTraceBodyAction(CharBody* body,const NativeBedTraceScope& scope,NativeBedTraceAction* out) {
    out->task=-1;
    __try {
        if ((ULONG_PTR)body==scope.body && body && (ULONG_PTR)body->ai==scope.ai)
            nativeBedTraceAction(body->ai,scope,out);
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->read=0; }
}
bool nativeBedTraceImpossible(CharBody* body,const NativeBedTraceScope& scope,int* out) {
    __try {
        if ((ULONG_PTR)body!=scope.body || !body || (ULONG_PTR)body->ai!=scope.ai ||
            (ULONG_PTR)body->character!=scope.character) return false;
        AI* ai=body->ai; AITaskSytem* tasks=ai->taskSystemAI;
        if (ai->body!=body || (ULONG_PTR)ai->me!=scope.character ||
            (ULONG_PTR)tasks!=scope.tasks || !tasks ||
            tasks->body!=body || (ULONG_PTR)tasks->character!=scope.character) return false;
        *out=tasks->_taskImpossibleFlag?1:0;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool nativeBedTraceCurrent(ULONG_PTR identity,NativeBedTraceReceiver receiver,NativeBedTraceScope* out,
                           bool enter=false,ULONG_PTR actor=0) {
    if (!InterlockedCompareExchange(&nativeBedTraceActive,0,0)) return false;
    if (!TryAcquireSRWLockShared(&nativeBedTraceLock)) {
        InterlockedIncrement(&nativeBedTraceScopeBusy); return false;
    }
    const u64 now=GetTickCount64();
    const ULONG_PTR expected=receiver==BED_TRACE_FIXTURE?nativeBedTraceScope.fixture:
        receiver==BED_TRACE_BODY?nativeBedTraceScope.body:nativeBedTraceScope.ai;
    const bool matches=identity && identity==expected &&
        (!actor || actor==nativeBedTraceScope.character);
    const bool current=nativeBedTraceScope.owner && matches &&
        now>=nativeBedTraceScope.publishedMs && now<nativeBedTraceScope.expiresMs;
    if (current) {
        *out=nativeBedTraceScope;
        if (enter) InterlockedIncrement(&nativeBedTraceInFlight);
    }
    else if (nativeBedTraceScope.owner && matches)
        InterlockedIncrement(&nativeBedTraceExpired);
    ReleaseSRWLockShared(&nativeBedTraceLock);
    return current;
}
void nativeBedTraceClear(const void* owner) {
    AcquireSRWLockExclusive(&nativeBedTraceLock);
    if (nativeBedTraceOwner==(ULONG_PTR)owner) {
        InterlockedExchange(&nativeBedTraceActive,0);
        memset(&nativeBedTraceScope,0,sizeof(nativeBedTraceScope));
    }
    ReleaseSRWLockExclusive(&nativeBedTraceLock);
}
void nativeBedTracePublish(const void* owner,const ScenarioContext& ctx,
    const ProceduralBedBinding& bed,const unsigned int actor[5],const unsigned int canonical[5],
    Character* c,RootObject* fixture) {
    NativeBedTraceScope scope; memset(&scope,0,sizeof(scope));
    const u64 now=GetTickCount64();
    const DWORD elapsed=(DWORD)now-ctx.scenarioStartTick;
    if (ctx.elapsedMs<14000 || ctx.elapsedMs>=45000 || elapsed<14000 || elapsed>=45000 ||
        !nativeBedTraceIdentity(c,&scope)) {
        nativeBedTraceClear(owner); return;
    }
    scope.owner=(ULONG_PTR)owner; scope.fixture=(ULONG_PTR)fixture;
    scope.world=bed.world; scope.load=bed.loadId;
    scope.regionX=bed.regionX; scope.regionZ=bed.regionZ; scope.epoch=bed.epoch; scope.id=bed.id;
    scope.localId=ctx.localId; scope.elapsedMs=elapsed; scope.publishedMs=now;
    // Use the pump's original clock origin, including DWORD uptime wrap. Slow
    // validation must not move the absolute 45-second end or freshness window.
    scope.windowEndMs=now+(45000-elapsed);
    scope.expiresMs=now+1500<scope.windowEndMs?now+1500:scope.windowEndMs;
    memcpy(scope.actor,actor,sizeof(scope.actor)); memcpy(scope.canonical,canonical,sizeof(scope.canonical));
    memcpy(scope.bed,bed.hand,sizeof(scope.bed));
    AcquireSRWLockExclusive(&nativeBedTraceLock);
    if (nativeBedTraceOwner==(ULONG_PTR)owner) {
        scope.generation=nativeBedTraceGeneration; nativeBedTraceScope=scope;
        InterlockedExchange(&nativeBedTraceActive,1);
    }
    ReleaseSRWLockExclusive(&nativeBedTraceLock);
}
void nativeBedTraceRecord(const NativeBedTraceEvent& event) {
    NativeBedTraceKey key; memset(&key,0,sizeof(key));
    key.scope=event.scope; key.scope.publishedMs=key.scope.expiresMs=0; key.scope.elapsedMs=0;
    key.caller=event.caller; key.kind=event.kind; key.task=event.task;
    key.inputRead=event.inputRead; key.subAfterRead=event.subAfterRead;
    key.autoTarget=event.autoTarget; key.result=event.result;
    key.nativeValueRead=event.nativeValueRead; key.nativeValue=event.nativeValue;
    key.nativeReceiver=event.kind>=5?event.receiver:0;
    key.nativeFixture=event.nativeFixture; key.nativeActor=event.nativeActor;
    key.actionRead=event.action.read; key.actionTask=event.action.task;
    key.impossibleBeforeRead=event.impossibleBeforeRead; key.impossibleBefore=event.impossibleBefore;
    key.impossibleAfterRead=event.impossibleAfterRead; key.impossibleAfter=event.impossibleAfter;
    memcpy(key.target,event.target,sizeof(key.target)); memcpy(key.subTarget,event.subTarget,sizeof(key.subTarget));
    memcpy(key.subAfter,event.subAfter,sizeof(key.subAfter)); memcpy(key.subject,event.action.subject,sizeof(key.subject));
    memcpy(key.actionSubTarget,event.action.subTarget,sizeof(key.actionSubTarget));
    key.actionHasAction=event.action.hasAction; key.actionMode=event.action.mode;
    key.actionFunction=event.action.function; key.afterFunction=event.afterAction.function;
    key.actionIdentityChanged=event.action.read && event.afterAction.read &&
        event.action.tasker!=event.afterAction.tasker?1:0;
    key.actionVtable=event.action.vtable; key.actionRunAction=event.action.runAction;
    key.actionEndAction=event.action.endAction; key.afterVtable=event.afterAction.vtable;
    key.afterRunAction=event.afterAction.runAction; key.afterEndAction=event.afterAction.endAction;
    key.afterRead=event.afterAction.read; key.afterTask=event.afterAction.task;
    key.afterHasAction=event.afterAction.hasAction; key.afterMode=event.afterAction.mode;
    memcpy(key.furniture,event.action.furniture,sizeof(key.furniture));
    memcpy(key.afterSubject,event.afterAction.subject,sizeof(key.afterSubject));
    memcpy(key.afterSubTarget,event.afterAction.subTarget,sizeof(key.afterSubTarget));
    memcpy(key.afterFurniture,event.afterAction.furniture,sizeof(key.afterFurniture));
    key.stateCount=event.stateCount; key.statesOmitted=event.statesOmitted;
    key.statesScopeDropped=event.statesScopeDropped;
    for (unsigned int i=0;i<event.stateCount;++i) {
        const NativeBedTraceState& s=event.states[i]; NativeBedTraceStateKey& k=key.states[i];
        k.read=s.read; k.key=s.key; k.desired=s.desired; k.progression=s.progression; k.result=s.result;
        memcpy(k.target,s.target,sizeof(k.target));
    }
    // Sleeping(258) failures and body boundaries have independent budgets/queues:
    // repeated early AT_LOCATION failures cannot consume their reserved storage.
    const unsigned int category=event.kind?3:(event.result==1?0:(event.task==258?2:1));
    if (!TryAcquireSRWLockExclusive(&nativeBedTraceLock)) {
        InterlockedIncrement(&nativeBedTraceRecordBusy); return;
    }
    if (event.scope.owner==nativeBedTraceOwner && event.scope.generation==nativeBedTraceGeneration) {
        ++nativeBedTraceCalls[category];
        unsigned int i=0;
        for (;i<nativeBedTraceSeen[category];++i)
            if (memcmp(&key,&nativeBedTraceKeys[category][i],sizeof(key))==0) break;
        if (i<nativeBedTraceSeen[category]) ++nativeBedTraceDedup[category];
        else if (nativeBedTraceSeen[category]>=nativeBedTraceBudget[category])
            ++nativeBedTraceBudgetDropped[category];
        else if (nativeBedTraceCount[category]>=BED_TRACE_QUEUE) ++nativeBedTraceQueueDropped[category];
        else {
            nativeBedTraceKeys[category][nativeBedTraceSeen[category]++]=key;
            const unsigned int slot=(nativeBedTraceHead[category]+nativeBedTraceCount[category]++)%BED_TRACE_QUEUE;
            nativeBedTraceQueue[category][slot]=event;
        }
    } else InterlockedIncrement(&nativeBedTraceStaleDropped);
    ReleaseSRWLockExclusive(&nativeBedTraceLock);
}
void nativeBedTraceInputs(TaskData* data,const hand& target,const Ogre::Vector3& location,
    const hand& subTarget,NativeBedTraceEvent* event) {
    event->task=-1;
    __try {
        event->task=(int)data->key; nativeBedTraceHand(target,event->target);
        nativeBedTraceHand(subTarget,event->subTarget);
        event->location[0]=location.x; event->location[1]=location.y; event->location[2]=location.z;
        event->inputRead=1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { event->inputRead=0; }
}
void nativeBedTraceSubAfter(const hand& subTarget,NativeBedTraceEvent* event) {
    __try { nativeBedTraceHand(subTarget,event->subAfter); event->subAfterRead=1; }
    __except(EXCEPTION_EXECUTE_HANDLER) { event->subAfterRead=0; }
}
bool __fastcall nativeBedRequirementsHook(TaskData* data,AI* ai,const hand& target,
    const Ogre::Vector3& location,hand& subTarget,bool autoTargetFinder,StateType& failedOn) {
    NativeBedTraceEvent event;
    NativeBedTraceScope scope;
    NativeBedTraceEvent* previous=nativeBedTraceNested;
    const bool observe=nativeBedTraceCurrent((ULONG_PTR)ai,BED_TRACE_AI,&scope,true);
    if (observe) {
        memset(&event,0,sizeof(event)); event.scope=scope;
        event.call=(u64)InterlockedIncrement64(&nativeBedTraceCallId);
        event.parent=previous?previous->call:0; event.depth=previous?previous->depth+1:1;
        event.thread=GetCurrentThreadId(); event.enteredMs=GetTickCount64();
        event.receiver=(ULONG_PTR)data; event.caller=(ULONG_PTR)_ReturnAddress();
        event.autoTarget=autoTargetFinder?1:0; event.result=-1;
        nativeBedTraceInputs(data,target,location,subTarget,&event);
        nativeBedTraceAction(ai,event.scope,&event.action);
    }
    // Even an unobserved nested aggregate masks its parent's state collector.
    nativeBedTraceNested=observe?&event:0;
    bool result=false;
    __try {
        // failedOn is forwarded untouched; no path guarantees initialization.
        result=nativeBedRequirementsOriginal(data,ai,target,location,subTarget,autoTargetFinder,failedOn);
        if (observe) { event.result=result?1:0; nativeBedTraceSubAfter(subTarget,&event); }
    } __finally {
        nativeBedTraceNested=previous;
        if (observe) { event.returnedMs=GetTickCount64(); nativeBedTraceRecord(event); }
        if (observe) InterlockedDecrement(&nativeBedTraceInFlight);
    }
    return result;
}
void nativeBedTraceStateInput(const TaskStateData& state,const hand& target,
    const Ogre::Vector3& location,NativeBedTraceState* out) {
    __try {
        out->key=(int)state.key; out->desired=state.val?1:0; out->progression=state.progressionOnly?1:0;
        nativeBedTraceHand(target,out->target);
        out->location[0]=location.x; out->location[1]=location.y; out->location[2]=location.z; out->read=1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->read=0; }
}
bool __fastcall nativeBedStateHook(AI* ai,const TaskStateData& state,const hand& target,const Ogre::Vector3& location) {
    NativeBedTraceEvent* aggregate=nativeBedTraceNested;
    NativeBedTraceState* observed=0;
    if (aggregate && aggregate->scope.ai==(ULONG_PTR)ai) {
        NativeBedTraceScope current;
        if (!nativeBedTraceCurrent((ULONG_PTR)ai,BED_TRACE_AI,&current) ||
            current.owner!=aggregate->scope.owner || current.generation!=aggregate->scope.generation ||
            current.world!=aggregate->scope.world || current.load!=aggregate->scope.load ||
            current.epoch!=aggregate->scope.epoch || current.id!=aggregate->scope.id ||
            current.body!=aggregate->scope.body || current.tasks!=aggregate->scope.tasks) {
            ++aggregate->statesScopeDropped;
        } else if (aggregate->stateCount<BED_TRACE_STATES) {
            observed=&aggregate->states[aggregate->stateCount++];
            observed->enteredMs=GetTickCount64(); observed->caller=(ULONG_PTR)_ReturnAddress();
            observed->result=-1; nativeBedTraceStateInput(state,target,location,observed);
        } else ++aggregate->statesOmitted;
    }
    bool result=false;
    __try {
        result=nativeBedStateOriginal(ai,state,target,location);
        if (observed) observed->result=result?1:0;
    } __finally { if (observed) observed->returnedMs=GetTickCount64(); }
    // This is native desired-state satisfaction, NOT the raw predicate value.
    return result;
}
void nativeBedTraceStack(NativeBedTraceEvent* event) {
    __try {
        void* frames[6]; event->stackCount=CaptureStackBackTrace(2,6,frames,0);
        for (unsigned int i=0;i<event->stackCount;++i) event->stack[i]=(ULONG_PTR)frames[i];
    } __except(EXCEPTION_EXECUTE_HANDLER) { event->stackCount=0; }
}
bool nativeBedTraceBodyBegin(CharBody* body,int kind,ULONG_PTR caller,NativeBedTraceEvent* event,
                             UseableStuff* fixture=0,Character* actor=0) {
    NativeBedTraceScope scope;
    if (!nativeBedTraceCurrent(fixture?(ULONG_PTR)fixture:(ULONG_PTR)body,
            fixture?BED_TRACE_FIXTURE:BED_TRACE_BODY,&scope,true,(ULONG_PTR)actor)) return false;
    body=(CharBody*)scope.body;
    memset(event,0,sizeof(*event)); event->scope=scope;
    event->kind=kind; event->task=-1; event->result=-1;
    event->call=(u64)InterlockedIncrement64(&nativeBedTraceCallId);
    NativeBedTraceEvent* aggregate=nativeBedTraceNested;
    event->parent=aggregate?aggregate->call:0; event->depth=aggregate?aggregate->depth+1:1;
    event->thread=GetCurrentThreadId(); event->enteredMs=GetTickCount64();
    event->receiver=(ULONG_PTR)body; event->caller=caller;
    nativeBedTraceBodyAction(body,scope,&event->action);
    event->task=event->action.task; event->inputRead=event->action.read;
    memcpy(event->target,event->action.subject,sizeof(event->target));
    memcpy(event->subTarget,event->action.subTarget,sizeof(event->subTarget));
    memcpy(event->location,event->action.location,sizeof(event->location));
    event->impossibleBeforeRead=nativeBedTraceImpossible(body,scope,&event->impossibleBefore)?1:0;
    if (kind!=2) nativeBedTraceStack(event);
    return true;
}
void nativeBedTraceBodyReturned(CharBody* body,NativeBedTraceEvent* event) {
    event->result=1; // A void native call returned normally, not proof of bed use.
    nativeBedTraceBodyAction(body,event->scope,&event->afterAction);
    event->impossibleAfterRead=nativeBedTraceImpossible(body,event->scope,&event->impossibleAfter)?1:0;
    if (event->kind==2 && event->action.read && event->afterAction.read &&
        (event->action.tasker!=event->afterAction.tasker || event->action.task!=event->afterAction.task ||
         event->action.vtable!=event->afterAction.vtable || event->action.runAction!=event->afterAction.runAction ||
         event->action.endAction!=event->afterAction.endAction || event->action.function!=event->afterAction.function ||
         event->action.hasAction!=event->afterAction.hasAction || event->action.mode!=event->afterAction.mode ||
         memcmp(event->action.furniture,event->afterAction.furniture,sizeof(event->action.furniture))!=0 ||
         (event->impossibleBeforeRead && event->impossibleAfterRead &&
          event->impossibleBefore!=event->impossibleAfter))) nativeBedTraceStack(event);
}
void nativeBedTraceBodyEnd(NativeBedTraceEvent* event) {
    event->returnedMs=GetTickCount64(); nativeBedTraceRecord(*event);
    InterlockedDecrement(&nativeBedTraceInFlight);
}
void __fastcall nativeBedImpossibleHook(CharBody* body) {
    NativeBedTraceEvent event;
    const bool observe=nativeBedTraceBodyBegin(body,1,(ULONG_PTR)_ReturnAddress(),&event);
    __try {
        nativeBedImpossibleOriginal(body);
        if (observe) nativeBedTraceBodyReturned(body,&event);
    } __finally { if (observe) nativeBedTraceBodyEnd(&event); }
}
void __fastcall nativeBedUpdateHook(CharBody* body,float time) {
    NativeBedTraceEvent event;
    const bool observe=nativeBedTraceBodyBegin(body,2,(ULONG_PTR)_ReturnAddress(),&event);
    if (observe) event.nativeDelta=time;
    __try {
        nativeBedUpdateOriginal(body,time);
        if (observe) nativeBedTraceBodyReturned(body,&event);
    } __finally { if (observe) nativeBedTraceBodyEnd(&event); }
}
void __fastcall nativeBedEndHook(CharBody* body) {
    NativeBedTraceEvent event;
    const bool observe=nativeBedTraceBodyBegin(body,3,(ULONG_PTR)_ReturnAddress(),&event);
    __try {
        nativeBedEndOriginal(body);
        if (observe) nativeBedTraceBodyReturned(body,&event);
    } __finally { if (observe) nativeBedTraceBodyEnd(&event); }
}
CharBody* nativeBedTraceTaskBody(AITaskSytem* tasks) {
    __try {
        CharBody* body=tasks?tasks->body:0;
        AI* ai=body?body->ai:0;
        return ai && ai->taskSystemAI==tasks && tasks->character==body->character &&
            ai->me==body->character && ai->body==body?body:0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void __fastcall nativeBedTaskImpossibleHook(AITaskSytem* tasks) {
    NativeBedTraceEvent event;
    CharBody* body=InterlockedCompareExchange(&nativeBedTraceActive,0,0)?nativeBedTraceTaskBody(tasks):0;
    const bool observe=body && nativeBedTraceBodyBegin(body,4,(ULONG_PTR)_ReturnAddress(),&event);
    if (observe) event.receiver=(ULONG_PTR)tasks;
    __try {
        nativeBedTaskImpossibleOriginal(tasks);
        if (observe) nativeBedTraceBodyReturned(body,&event);
    } __finally { if (observe) nativeBedTraceBodyEnd(&event); }
}
bool __fastcall nativeBedPowerHook(UseableStuff* fixture) {
    NativeBedTraceEvent event;
    const bool observe=nativeBedTraceBodyBegin(0,5,(ULONG_PTR)_ReturnAddress(),&event,fixture);
    if (observe) { event.receiver=(ULONG_PTR)fixture; event.nativeFixture=(ULONG_PTR)fixture; }
    bool result=false;
    __try {
        result=nativeBedPowerOriginal(fixture);
        if (observe) {
            event.nativeValueRead=1; event.nativeValue=result?1:0;
            nativeBedTraceBodyReturned((CharBody*)event.scope.body,&event);
        }
    } __finally { if (observe) nativeBedTraceBodyEnd(&event); }
    return result;
}
int __fastcall nativeBedCostHook(UseableStuff* fixture,Character* actor) {
    NativeBedTraceEvent event;
    const bool observe=actor && nativeBedTraceBodyBegin(0,6,(ULONG_PTR)_ReturnAddress(),&event,fixture,actor);
    NativeBedTraceEvent* previous=nativeBedTraceNested;
    nativeBedTraceNested=observe?&event:0;
    if (observe) {
        event.receiver=(ULONG_PTR)fixture; event.nativeFixture=(ULONG_PTR)fixture;
        event.nativeActor=(ULONG_PTR)actor;
    }
    int result=0;
    __try {
        result=nativeBedCostOriginal(fixture,actor);
        if (observe) {
            event.nativeValueRead=1; event.nativeValue=result;
            nativeBedTraceBodyReturned((CharBody*)event.scope.body,&event);
        }
    } __finally {
        nativeBedTraceNested=previous;
        if (observe) nativeBedTraceBodyEnd(&event);
    }
    return result;
}
bool __fastcall nativeBedPermissionHook(Ownerships* ownership,Building* fixture,Character* actor) {
    NativeBedTraceEvent event;
    const bool observe=actor && nativeBedTraceBodyBegin(0,7,(ULONG_PTR)_ReturnAddress(),&event,
        reinterpret_cast<UseableStuff*>(fixture),actor);
    if (observe) {
        event.receiver=(ULONG_PTR)ownership; event.nativeFixture=(ULONG_PTR)fixture;
        event.nativeActor=(ULONG_PTR)actor;
    }
    bool result=false;
    __try {
        result=nativeBedPermissionOriginal(ownership,fixture,actor);
        if (observe) {
            event.nativeValueRead=1; event.nativeValue=result?1:0;
            nativeBedTraceBodyReturned((CharBody*)event.scope.body,&event);
        }
    } __finally { if (observe) nativeBedTraceBodyEnd(&event); }
    return result;
}
void nativeBedTraceBegin(const void* owner) {
    AcquireSRWLockExclusive(&nativeBedTraceLock);
    nativeBedTraceOwner=(ULONG_PTR)owner; ++nativeBedTraceGeneration;
    memset(&nativeBedTraceScope,0,sizeof(nativeBedTraceScope)); InterlockedExchange(&nativeBedTraceActive,0);
    memset(nativeBedTraceHead,0,sizeof(nativeBedTraceHead)); memset(nativeBedTraceCount,0,sizeof(nativeBedTraceCount));
    memset(nativeBedTraceSeen,0,sizeof(nativeBedTraceSeen)); memset(nativeBedTraceCalls,0,sizeof(nativeBedTraceCalls));
    memset(nativeBedTraceDedup,0,sizeof(nativeBedTraceDedup)); memset(nativeBedTraceQueueDropped,0,sizeof(nativeBedTraceQueueDropped));
    memset(nativeBedTraceBudgetDropped,0,sizeof(nativeBedTraceBudgetDropped));
    InterlockedExchange(&nativeBedTraceScopeBusy,0); InterlockedExchange(&nativeBedTraceRecordBusy,0);
    InterlockedExchange(&nativeBedTraceExpired,0); InterlockedExchange(&nativeBedTraceStaleDropped,0);
    const bool install=!nativeBedTraceAttempted; nativeBedTraceAttempted=true;
    ReleaseSRWLockExclusive(&nativeBedTraceLock);
    if (install) {
        const intptr_t address[9]={KenshiLib::GetRealAddress(&TaskData::_isRequirementsComplete),
            KenshiLib::GetRealAddress(&AI::_NV_stateIsTrue),KenshiLib::GetRealAddress(&CharBody::_NV_notifyTaskImpossible),
            KenshiLib::GetRealAddress(&CharBody::_NV_update),KenshiLib::GetRealAddress(&CharBody::endAction),
            KenshiLib::GetRealAddress(&AITaskSytem::taskImpossible),KenshiLib::GetRealAddress(&UseableStuff::hasPower),
            KenshiLib::GetRealAddress(&UseableStuff::_NV_getCostToUse),KenshiLib::GetRealAddress(&Ownerships::canIUseThisBuilding)};
        void* detour[9]={(void*)&nativeBedRequirementsHook,(void*)&nativeBedStateHook,(void*)&nativeBedImpossibleHook,
            (void*)&nativeBedUpdateHook,(void*)&nativeBedEndHook,(void*)&nativeBedTaskImpossibleHook,
            (void*)&nativeBedPowerHook,(void*)&nativeBedCostHook,(void*)&nativeBedPermissionHook};
        void** original[9]={(void**)&nativeBedRequirementsOriginal,(void**)&nativeBedStateOriginal,(void**)&nativeBedImpossibleOriginal,
            (void**)&nativeBedUpdateOriginal,(void**)&nativeBedEndOriginal,(void**)&nativeBedTaskImpossibleOriginal,
            (void**)&nativeBedPowerOriginal,(void**)&nativeBedCostOriginal,(void**)&nativeBedPermissionOriginal};
        const char* name[9]={"requirements","state","notify_impossible","body_update","end_action","task_impossible",
            "bed_power","bed_cost_base","bed_permission"};
        for (unsigned int i=0;i<9;++i) {
            const bool added=address[i] && KenshiLib::AddHook(address[i],detour[i],original[i])==KenshiLib::SUCCESS;
            if (added && *original[i]) nativeBedTraceInstalledMask|=1u<<i;
            char line[384];
            _snprintf(line,sizeof(line)-1,"SCENARIO PROCTASKHOOK method=%s address=%p add=%d trampoline=%p installed=%d diagnosticOnly=1",
                name[i],(void*)address[i],added?1:0,*original[i],added && *original[i]?1:0);
            line[sizeof(line)-1]=0; logLine(line);
        }
    }
    char status[384];
    _snprintf(status,sizeof(status)-1,"SCENARIO PROCTASKHOOKSTATUS attempted=1 installedMask=%u requiredMask=59 "
        "requirementsAndStateReady=%d actionBoundariesReady=%d taskImpossibleReady=%d policyRequiredMask=448 bedPolicyReady=%d "
        "imageBase=%p sdkBase=%p coreBase=%p diagnosticOnly=1",
        nativeBedTraceInstalledMask,(nativeBedTraceInstalledMask&3)==3?1:0,(nativeBedTraceInstalledMask&24)==24?1:0,
        (nativeBedTraceInstalledMask&32)==32?1:0,(nativeBedTraceInstalledMask&448)==448?1:0,
        (void*)GetModuleHandleW(0),(void*)GetModuleHandleW(L"KenshiLib.dll"),(void*)GetModuleHandleW(L"KenshiCoop.dll"));
    status[sizeof(status)-1]=0; logLine(status);
    logLine("SCENARIO PROCTASKTRACE enabled=1 optIn=KENSHICOOP_BED_TASK_TRACE scope=outside_host_initial_14_to_45s freshnessMs=1500 "
        "statesPerCall=24 queues=32,32,32,32 uniqueBudgets=32,64,64,32 categories=success,other_failure,Sleeping258_failure,body_boundary "
        "dedup=callsite_task_action_hands_condition_sequence_result xyzNotDedupKey=1 failedOnRead=0 stateResult=desired_satisfaction "
        "notificationAllWriters=0 policyPredicateReexecution=0 costBaseOnly=1 powerActorArgument=0 diagnosticOnly=1");
}
void nativeBedTracePrint(const NativeBedTraceEvent& e) {
    char line[2304];
    _snprintf(line,sizeof(line)-1,
        "SCENARIO PROCTASKNATIVE kind=%s call=%I64u parent=%I64u depth=%u thread=%u enteredMs=%I64u returnedMs=%I64u "
        "publishedMs=%I64u expiresMs=%I64u windowEndMs=%I64u scopeT=%lu generation=%u world=%I64u load=%u region=%d,%d epoch=%u id=%I64u owner=%u "
        "actor=%u.%u.%u.%u.%u canonical=%u.%u.%u.%u.%u bed=%u.%u.%u.%u.%u character=%p ai=%p body=%p tasks=%p "
        "receiver=%p caller=%p task=%d inputRead=%d target=%u.%u.%u.%u.%u subTarget=%u.%u.%u.%u.%u location=%.9g,%.9g,%.9g "
        "targetMatchesBed=%d subMatchesBed=%d autoTarget=%d subAfterRead=%d subAfter=%u.%u.%u.%u.%u "
        "actionRead=%d action=%d actionSubject=%u.%u.%u.%u.%u actionSubTarget=%u.%u.%u.%u.%u actionLocation=%.9g,%.9g,%.9g "
        "normalReturn=%d result=%d states=%u statesOmitted=%u statesScopeDropped=%u impossibleBeforeRead=%d impossibleBefore=%d impossibleAfterRead=%d impossibleAfter=%d "
        "fixtureNative=%p nativeFixture=%p nativeActor=%p nativeValueRead=%d nativeValue=%d failedOnRead=0",
        e.kind==1?"notification":e.kind==2?"body_update":e.kind==3?"end_action":e.kind==4?"task_impossible":
            e.kind==5?"bed_power":e.kind==6?"bed_cost_base":e.kind==7?"bed_permission":"requirements",
        e.call,e.parent,e.depth,e.thread,e.enteredMs,e.returnedMs,
        e.scope.publishedMs,e.scope.expiresMs,e.scope.windowEndMs,e.scope.elapsedMs,e.scope.generation,e.scope.world,e.scope.load,
        e.scope.regionX,e.scope.regionZ,e.scope.epoch,e.scope.id,e.scope.localId,
        e.scope.actor[0],e.scope.actor[1],e.scope.actor[2],e.scope.actor[3],e.scope.actor[4],
        e.scope.canonical[0],e.scope.canonical[1],e.scope.canonical[2],e.scope.canonical[3],e.scope.canonical[4],
        e.scope.bed[0],e.scope.bed[1],e.scope.bed[2],e.scope.bed[3],e.scope.bed[4],
        (void*)e.scope.character,(void*)e.scope.ai,(void*)e.scope.body,(void*)e.scope.tasks,(void*)e.receiver,(void*)e.caller,
        e.task,e.inputRead,e.target[0],e.target[1],e.target[2],e.target[3],e.target[4],
        e.subTarget[0],e.subTarget[1],e.subTarget[2],e.subTarget[3],e.subTarget[4],e.location[0],e.location[1],e.location[2],
        e.inputRead && memcmp(e.target,e.scope.bed,sizeof(e.target))==0?1:0,
        e.inputRead && memcmp(e.subTarget,e.scope.bed,sizeof(e.subTarget))==0?1:0,e.autoTarget,e.subAfterRead,
        e.subAfter[0],e.subAfter[1],e.subAfter[2],e.subAfter[3],e.subAfter[4],e.action.read,e.action.task,
        e.action.subject[0],e.action.subject[1],e.action.subject[2],e.action.subject[3],e.action.subject[4],
        e.action.subTarget[0],e.action.subTarget[1],e.action.subTarget[2],e.action.subTarget[3],e.action.subTarget[4],
        e.action.location[0],e.action.location[1],e.action.location[2],e.result>=0?1:0,e.result,e.stateCount,e.statesOmitted,e.statesScopeDropped,
        e.impossibleBeforeRead,e.impossibleBefore,e.impossibleAfterRead,e.impossibleAfter,
        (void*)e.scope.fixture,(void*)e.nativeFixture,(void*)e.nativeActor,e.nativeValueRead,e.nativeValue);
    line[sizeof(line)-1]=0; logLine(line);
    for (unsigned int side=0;side<(e.kind?2u:1u);++side) {
        const NativeBedTraceAction& a=side?e.afterAction:e.action;
        _snprintf(line,sizeof(line)-1,
            "SCENARIO PROCTASKACTION call=%I64u side=%s read=%d task=%d tasker=%p vtable=%p runAction=%p endAction=%p "
            "function=%p hasAction=%d startTime=%d endTime=%d mode=%d fixture=%u.%u.%u.%u.%u "
            "subject=%u.%u.%u.%u.%u subTarget=%u.%u.%u.%u.%u location=%.9g,%.9g,%.9g nativeDelta=%.9g metadataOnly=1",
            e.call,side?"after":"before",a.read,a.task,(void*)a.tasker,(void*)a.vtable,(void*)a.runAction,(void*)a.endAction,
            (void*)a.function,a.hasAction,a.startTime,a.endTime,a.mode,a.furniture[0],a.furniture[1],a.furniture[2],a.furniture[3],a.furniture[4],
            a.subject[0],a.subject[1],a.subject[2],a.subject[3],a.subject[4],
            a.subTarget[0],a.subTarget[1],a.subTarget[2],a.subTarget[3],a.subTarget[4],
            a.location[0],a.location[1],a.location[2],e.nativeDelta);
        line[sizeof(line)-1]=0; logLine(line);
    }
    for (unsigned int i=0;i<e.stateCount;++i) {
        const NativeBedTraceState& s=e.states[i];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO PROCTASKSTATE call=%I64u index=%u thread=%u enteredMs=%I64u returnedMs=%I64u caller=%p "
            "read=%d state=%d desired=%d progression=%d target=%u.%u.%u.%u.%u location=%.9g,%.9g,%.9g "
            "targetMatchesBed=%d normalReturn=%d satisfied=%d rawPredicateNotObserved=1",
            e.call,i,e.thread,s.enteredMs,s.returnedMs,(void*)s.caller,s.read,s.key,s.desired,s.progression,
            s.target[0],s.target[1],s.target[2],s.target[3],s.target[4],s.location[0],s.location[1],s.location[2],
            s.read && memcmp(s.target,e.scope.bed,sizeof(s.target))==0?1:0,s.result>=0?1:0,s.result);
        line[sizeof(line)-1]=0; logLine(line);
    }
    if (e.stackCount) {
        _snprintf(line,sizeof(line)-1,"SCENARIO %s call=%I64u count=%u frames=%p,%p,%p,%p,%p,%p allWriters=0",
            e.kind==1?"PROCTASKNOTIFYSTACK":"PROCTASKACTIONSTACK",
            e.call,e.stackCount,(void*)e.stack[0],(void*)e.stack[1],(void*)e.stack[2],
            (void*)e.stack[3],(void*)e.stack[4],(void*)e.stack[5]);
        line[sizeof(line)-1]=0; logLine(line);
    }
}
void nativeBedTraceDrain(const void* owner,unsigned long elapsedMs,bool summary) {
    // Pump only: callbacks never allocate, format, log, resolve or query registries.
    LONG inFlightAtStart=0; u32 generationAtStart=0; bool quiescentAtStart=false;
    if (summary) {
        // Capture quiescence before draining or formatting any category totals.
        // A callback finishing during output must not make stale totals final.
        AcquireSRWLockExclusive(&nativeBedTraceLock);
        generationAtStart=nativeBedTraceGeneration;
        inFlightAtStart=InterlockedCompareExchange(&nativeBedTraceInFlight,0,0);
        quiescentAtStart=nativeBedTraceOwner==(ULONG_PTR)owner &&
            !InterlockedCompareExchange(&nativeBedTraceActive,0,0) && inFlightAtStart==0;
        ReleaseSRWLockExclusive(&nativeBedTraceLock);
    }
    for (unsigned int category=0;category<4;++category) {
        for (unsigned int n=0;n<BED_TRACE_QUEUE;++n) {
            NativeBedTraceEvent event;
            AcquireSRWLockExclusive(&nativeBedTraceLock);
            const bool have=nativeBedTraceOwner==(ULONG_PTR)owner && nativeBedTraceCount[category];
            if (have) {
                event=nativeBedTraceQueue[category][nativeBedTraceHead[category]];
                nativeBedTraceHead[category]=(nativeBedTraceHead[category]+1)%BED_TRACE_QUEUE;
                --nativeBedTraceCount[category];
            }
            ReleaseSRWLockExclusive(&nativeBedTraceLock);
            if (!have) break;
            nativeBedTracePrint(event);
        }
    }
    if (!summary) return;
    for (unsigned int category=0;category<4;++category) {
        char line[512]; u64 calls=0,dedup=0,queueDropped=0,budgetDropped=0; unsigned int unique=0,pending=0;
        AcquireSRWLockExclusive(&nativeBedTraceLock);
        if (nativeBedTraceOwner==(ULONG_PTR)owner) {
            calls=nativeBedTraceCalls[category]; dedup=nativeBedTraceDedup[category];
            queueDropped=nativeBedTraceQueueDropped[category]; budgetDropped=nativeBedTraceBudgetDropped[category];
            unique=nativeBedTraceSeen[category]; pending=nativeBedTraceCount[category];
        }
        ReleaseSRWLockExclusive(&nativeBedTraceLock);
        _snprintf(line,sizeof(line)-1,"SCENARIO PROCTASKTRACESTATS t=%lu category=%u calls=%I64u dedup=%I64u unique=%u budget=%u "
            "queueDropped=%I64u budgetDropped=%I64u saturated=%d pending=%u scopeBusyDropped=%ld recordBusyDropped=%ld "
            "expiredScopeSkipped=%ld staleGenerationDropped=%ld diagnosticOnly=1",
            elapsedMs,category,calls,dedup,unique,nativeBedTraceBudget[category],queueDropped,budgetDropped,
            unique>=nativeBedTraceBudget[category]?1:0,pending,InterlockedCompareExchange(&nativeBedTraceScopeBusy,0,0),
            InterlockedCompareExchange(&nativeBedTraceRecordBusy,0,0),
            InterlockedCompareExchange(&nativeBedTraceExpired,0,0),InterlockedCompareExchange(&nativeBedTraceStaleDropped,0,0));
        line[sizeof(line)-1]=0; logLine(line);
    }
    // Closure never waits for engine callbacks: that could deadlock their
    // calling threads. Report any unfinished or unflushed evidence explicitly.
    const LONG inFlight=InterlockedCompareExchange(&nativeBedTraceInFlight,0,0);
    unsigned int pending=0; bool sameOwner=false,sameGeneration=false;
    AcquireSRWLockExclusive(&nativeBedTraceLock);
    sameOwner=nativeBedTraceOwner==(ULONG_PTR)owner;
    sameGeneration=nativeBedTraceGeneration==generationAtStart;
    if (sameOwner && sameGeneration) for (unsigned int i=0;i<4;++i) pending+=nativeBedTraceCount[i];
    const bool closed=!InterlockedCompareExchange(&nativeBedTraceActive,0,0);
    ReleaseSRWLockExclusive(&nativeBedTraceLock);
    char closure[384];
    _snprintf(closure,sizeof(closure)-1,
        "SCENARIO PROCTASKTRACECLOSE t=%lu sameOwner=%d generationStart=%u sameGeneration=%d scopeClosed=%d "
        "inFlightAtDrainStart=%ld inFlight=%ld pending=%u finalDrainComplete=%d diagnosticOnly=1",
        elapsedMs,sameOwner?1:0,generationAtStart,sameGeneration?1:0,closed?1:0,inFlightAtStart,inFlight,pending,
        quiescentAtStart && sameOwner && sameGeneration && closed && inFlight==0 && pending==0?1:0);
    closure[sizeof(closure)-1]=0; logLine(closure);
}
#endif
// A partial captureSquad/listPlayerChars result cannot authorize scene relocation.
bool fixturePlayers(GameWorld* gw, Character** out, unsigned int* count) {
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
bool fixtureFactoryReady(GameWorld* gw) {
    __try { return gw && gw->theFactory; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
typedef void (__fastcall* FixtureRelocateFn)(Character*,const Ogre::Vector3&);
bool invokeFixtureRelocation(FixtureRelocateFn fn,Character* c,const Ogre::Vector3& delta) {
    __try { fn(c,delta); return true; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool relocateFixture(Character* c,float x,float y,float z) {
    static FixtureRelocateFn fn=(FixtureRelocateFn)KenshiLib::GetRealAddress(&Character::relocationTeleport);
    float bx=0,by=0,bz=0;
    if (!fn || !engine::readPos(c,&bx,&by,&bz)) return false;
    Ogre::Vector3 delta(x-bx,y-by,z-bz);
    // Application only; the caller must independently read native positions.
    return invokeFixtureRelocation(fn,c,delta);
}
struct FixtureMember {
    unsigned int hand[5];
    float x,y,z,yaw;
};
// Exact saved local membership is checked before any actor is moved.
const char* fixtureRoster(const ScenarioContext& ctx,const std::vector<FixtureMember>& owned,
                          Character** players,unsigned int* n) {
    if (owned.empty() || !fixturePlayers(ctx.gw,players,n) || *n!=owned.size())
        return "complete_player_fixture_census_changed";
    for (unsigned int i=0;i<*n;++i) {
        unsigned int h[5],matches=0;
        if (!engine::readObjectHand(players[i],h)) return "current_player_hand_unreadable";
        for (unsigned int j=0;j<owned.size();++j)
            if (memcmp(h,owned[j].hand,sizeof(h))==0) ++matches;
        if (matches!=1) return "exact_player_fixture_membership_changed";
    }
    return 0;
}
bool relocateFixturePlayer(Character* c,float x,float y,float z) {
    engine::clearGoals(c);
    engine::endAction(c);
    if (!relocateFixture(c,x,y,z)) return false;
    // Replace a persistent native order without touching any furniture.
    return engine::orderMoveTo(c,x,y,z);
}
struct PublicTownTarget {
    unsigned int hand[5];
    float x,y,z;
    char name[64];
};
bool readPublicTownTarget(GameWorld* gw,const unsigned int key[5],PublicTownTarget* out) {
    __try {
        if (!gw || !gw->player) return false;
        RootObject* object=engine::resolveObjectByHand(key);
        if (!object || object->getDataType()!=TOWN) return false;
        TownBase* town=static_cast<TownBase*>(object);
        if (!town->isPublic() || town->isDead() ||
            (town->townType!=TOWN_TOWN && town->townType!=TOWN_VILLAGE && town->townType!=TOWN_OUTPOST))
            return false;
        Faction* player=gw->player->getFaction();
        Faction* owner=town->getFaction();
        if (!player || !owner || owner==player || owner->isThePlayer() ||
            !player->relations || !owner->relations ||
            owner->relations->isEnemy(player) || player->relations->isEnemy(owner)) return false;
        unsigned int current[5];
        if (!engine::readObjectHand(object,current) || memcmp(current,key,sizeof(current))!=0)
            return false;
        Ogre::Vector3 p=town->getPosition();
        if (!procedural::detail::finite(p.x) || !procedural::detail::finite(p.y) ||
            !procedural::detail::finite(p.z)) return false;
        memcpy(out->hand,key,sizeof(out->hand));
        out->x=p.x; out->y=p.y; out->z=p.z;
        _snprintf(out->name,sizeof(out->name)-1,"%s",object->displayName.c_str());
        out->name[sizeof(out->name)-1]=0;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Native evidence only: callers own their fixture state, timing and verdicts.
bool logProceduralCensus(const ScenarioContext& ctx,i32 targetX,i32 targetZ,
    u64& census_,ProceduralBedBinding& scope_,bool& registryComplete_,bool& hubLoaded_,
    std::vector<engine::ProceduralBedRead>& preservedNow_,std::vector<ProceduralObject>& objects_,
    engine::ProceduralRegionRead* regions_,engine::ProceduralBedRead* beds_,
    ProceduralBedBinding* capturedScope=0,std::vector<engine::ProceduralBedRead>* targetRows=0) {
        const u64 revision=engine::proceduralOriginRevision();
        bool all=false;
        unsigned int nr=engine::enumerateProceduralRegions(ctx.gw,regions_,PROCEDURAL_OBJECTS_MAX+1,&all);
        registryComplete_=all && nr<=PROCEDURAL_OBJECTS_MAX && nr>0;
        if (nr>PROCEDURAL_OBJECTS_MAX+1) nr=PROCEDURAL_OBJECTS_MAX+1;
        hubLoaded_=false;
        for (unsigned int i=0;i<nr;++i) {
            if (!regions_[i].complete) registryComplete_=false;
            if (regions_[i].x==targetX && regions_[i].z==targetZ) hubLoaded_=true;
        }
        bool ok=registryComplete_;
        // Capture every native loaded region, not a coordinate allowlist or a
        // fixed-size sample. An empty managed set is not this fixture's proof.
        unsigned int enabled=0;
        for (unsigned int i=0;i<nr;++i)
            if (procedural::managedBedRegion(regions_[i].x,regions_[i].z)) regions_[enabled++]=regions_[i];
        nr=enabled; if (!nr) ok=false;
        // Process-wide identity also distinguishes repeated scenario instances.
        static u64 nextCensus=0;
        census_=++nextCensus;
        ProceduralBedBinding censusScope=scope_;
        if (nr) {
            memset(&censusScope,0,sizeof(censusScope));
            if (ctx.queryProceduralRegion)
                ctx.queryProceduralRegion(regions_[0].x,regions_[0].z,&censusScope);
        }
        if (!censusScope.world || !censusScope.loadId) ok=false;
        if (capturedScope) *capturedScope=censusScope;
        char line[1536];
        _snprintf(line,sizeof(line)-1,"[procworld] CENSUSBEGIN role=%s world=%I64u load=%u census=%I64u count=%u source=native",
            ctx.isHost?"HOST":"JOIN",censusScope.world,censusScope.loadId,census_,nr);
        line[sizeof(line)-1]=0; logLine(line);
        unsigned int total=0,preservedTotal=0;
        std::vector<ProceduralObject> fixtureObjects;
        ProceduralBedBinding fixtureScope; memset(&fixtureScope,0,sizeof(fixtureScope));
        preservedNow_.clear();
        if (targetRows) targetRows->clear();
        for (unsigned int r=0;r<nr;++r) {
            ProceduralBedBinding scope; memset(&scope,0,sizeof(scope));
            bool scoped=ctx.queryProceduralRegion && ctx.queryProceduralRegion(regions_[r].x,regions_[r].z,&scope);
            if (!scoped || scope.world!=censusScope.world || scope.loadId!=censusScope.loadId) ok=false;
            bool complete=false;
            unsigned int n=engine::captureProceduralBeds(ctx.gw,regions_[r].x,regions_[r].z,beds_,PROCEDURAL_OBJECTS_MAX+1,&complete);
            if (n>PROCEDURAL_OBJECTS_MAX+1) { n=PROCEDURAL_OBJECTS_MAX+1; complete=false; }
            objects_.clear(); unsigned int preserved=0;
            std::bitset<PROCEDURAL_OBJECTS_MAX+1> managedRows;
            for (unsigned int i=0;i<n;++i) {
                ProceduralObject object=beds_[i].object;
                ProceduralBedBinding binding; memset(&binding,0,sizeof(binding));
                const bool bound=ctx.queryProceduralBed && ctx.queryProceduralBed(beds_[i].hand,&binding) && binding.ready &&
                    scoped && binding.world==scope.world && binding.loadId==scope.loadId && binding.epoch==scope.epoch &&
                    binding.regionX==regions_[r].x && binding.regionZ==regions_[r].z;
                // Saved origin alone is not JOIN authority: require the exact
                // current HOST binding, while retaining every native baseline.
                if (!beds_[i].procedural && !beds_[i].replica && !(beds_[i].saved && bound)) {
                    ++preserved; preservedNow_.push_back(beds_[i]);
                    if (targetRows && regions_[r].x==targetX && regions_[r].z==targetZ)
                        targetRows->push_back(beds_[i]);
                    continue;
                }
                managedRows.set(i);
                if (!bound) complete=false;
                else if (!beds_[i].procedural && (beds_[i].saved ||
                    (beds_[i].replica && engine::proceduralBedOrigin(beds_[i].hand)==0)))
                    preservedNow_.push_back(beds_[i]);
                object.id=binding.id; objects_.push_back(object);
            }
            complete=complete && all && regions_[r].complete && scoped && scope.ready && objects_.size()<=PROCEDURAL_OBJECTS_MAX;
            if (!complete) ok=false;
            total+=(unsigned int)objects_.size();
            preservedTotal+=preserved;
            _snprintf(line,sizeof(line)-1,"[procworld] CATALOG role=%s world=%I64u load=%u census=%I64u region=%d,%d epoch=%u complete=%d count=%u preserved=%u digest=%08x source=native",
                ctx.isHost?"HOST":"JOIN",scope.world,scope.loadId,census_,regions_[r].x,regions_[r].z,scope.epoch,complete?1:0,
                (unsigned int)objects_.size(),preserved,procedural::snapshotDigest(objects_));
            line[sizeof(line)-1]=0; logLine(line);
            for (unsigned int i=0;i<objects_.size();++i) {
                const ProceduralObject& o=objects_[i];
                _snprintf(line,sizeof(line)-1,"[procworld] OBJECT role=%s world=%I64u load=%u census=%I64u region=%d,%d epoch=%u id=%I64u category=%u sid='%s' pos=%.9g,%.9g,%.9g yaw=%.9g rotationX=%.9g rotationY=%.9g rotationZ=%.9g rotationW=%.9g floor=%d flags=%u function=%u state=%u progress=%.9g owner='%s' town='%s' townPos=%.9g,%.9g,%.9g inside='%s' insidePos=%.9g,%.9g,%.9g source=native",
                    ctx.isHost?"HOST":"JOIN",scope.world,scope.loadId,census_,regions_[r].x,regions_[r].z,scope.epoch,o.id,(unsigned int)o.category,o.sid,
                    o.x,o.y,o.z,o.heading,o.rotationX,o.rotationY,o.rotationZ,o.rotationW,o.floor,(unsigned int)o.flags,o.buildingFunction,o.stateFlags,o.constructionProgress,
                    o.ownerSid,o.townSid,o.townX,o.townY,o.townZ,o.insideSid,o.insideX,o.insideY,o.insideZ);
                line[sizeof(line)-1]=0; logLine(line);
            }
            for (unsigned int i=0;i<n;++i) {
                if (managedRows.test(i)) continue;
                const ProceduralObject& o=beds_[i].object; const unsigned int* h=beds_[i].hand;
                _snprintf(line,sizeof(line)-1,"[procworld] PRESERVED role=%s world=%I64u load=%u census=%I64u region=%d,%d epoch=%u hand=%u.%u.%u.%u.%u category=%u sid='%s' pos=%.9g,%.9g,%.9g yaw=%.9g rotationX=%.9g rotationY=%.9g rotationZ=%.9g rotationW=%.9g floor=%d flags=%u function=%u state=%u progress=%.9g owner='%s' town='%s' townPos=%.9g,%.9g,%.9g inside='%s' insidePos=%.9g,%.9g,%.9g source=native",
                    ctx.isHost?"HOST":"JOIN",scope.world,scope.loadId,census_,regions_[r].x,regions_[r].z,scope.epoch,
                    h[0],h[1],h[2],h[3],h[4],(unsigned int)o.category,o.sid,o.x,o.y,o.z,o.heading,
                    o.rotationX,o.rotationY,o.rotationZ,o.rotationW,o.floor,(unsigned int)o.flags,o.buildingFunction,o.stateFlags,o.constructionProgress,
                    o.ownerSid,o.townSid,o.townX,o.townY,o.townZ,o.insideSid,o.insideX,o.insideY,o.insideZ);
                line[sizeof(line)-1]=0; logLine(line);
#ifdef KENSHICOOP_HARNESS
                if (beds_[i].identityTrace) {
                    const engine::ProceduralBedRead& identity=beds_[i];
                    char uidHex[sizeof(identity.instanceUid)*2+1]={0},layoutHex[sizeof(identity.layoutIdentity)*2+1]={0};
                    const char hex[]="0123456789abcdef";
                    for (unsigned int j=0;j<sizeof(identity.instanceUid)-1 && j<identity.instanceUidLength;++j) {
                        const unsigned char c=(unsigned char)identity.instanceUid[j];
                        uidHex[j*2]=hex[c>>4]; uidHex[j*2+1]=hex[c&15];
                    }
                    for (unsigned int j=0;j<sizeof(identity.layoutIdentity)-1 && j<identity.layoutLength;++j) {
                        const unsigned char c=(unsigned char)identity.layoutIdentity[j];
                        layoutHex[j*2]=hex[c>>4]; layoutHex[j*2+1]=hex[c&15];
                    }
                    _snprintf(line,sizeof(line)-1,"[procworld] PERSISTENT_ID role=%s world=%I64u load=%u census=%I64u region=%d,%d epoch=%u hand=%u.%u.%u.%u.%u sid='%s' function=%u identityRead=%d baseIndex=%d modIndex=%d modified=%d uidLength=%I64u uidTruncated=%d uidHex='%s' layoutLength=%I64u layoutTruncated=%d layoutHex='%s' sourceGeneration=%u sourceBirthSamples=%u source=native objectAddress=%p identityAddress=%p",
                        ctx.isHost?"HOST":"JOIN",scope.world,scope.loadId,census_,regions_[r].x,regions_[r].z,scope.epoch,
                        h[0],h[1],h[2],h[3],h[4],o.sid,o.buildingFunction,identity.identityRead?1:0,
                        identity.instanceBase,identity.instanceMod,identity.instanceModified,identity.instanceUidLength,
                        identity.instanceUidLength>=sizeof(identity.instanceUid)?1:0,uidHex,identity.layoutLength,
                        identity.layoutLength>=sizeof(identity.layoutIdentity)?1:0,layoutHex,identity.sourceGeneration,identity.sourceBirthSamples,
                        identity.identityObjectAddress,identity.identityMemberAddress);
                    line[sizeof(line)-1]=0; logLine(line);
                    if (identity.parentTrace) {
                        char parentUidHex[sizeof(identity.parentUid)*2+1]={0};
                        char parentLayoutHex[sizeof(identity.parentLayout)*2+1]={0};
                        char parentSidHex[sizeof(identity.parentSid)*2+1]={0};
                        const char* buffers[]={identity.parentUid,identity.parentLayout,identity.parentSid};
                        const u64 lengths[]={identity.parentUidLength,identity.parentLayoutLength,identity.parentSidLength};
                        const unsigned int bounds[]={sizeof(identity.parentUid),sizeof(identity.parentLayout),sizeof(identity.parentSid)};
                        char* encoded[]={parentUidHex,parentLayoutHex,parentSidHex};
                        for (unsigned int k=0;k<3;++k)
                            for (unsigned int j=0;j<bounds[k]-1 && j<lengths[k];++j) {
                                const unsigned char c=(unsigned char)buffers[k][j];
                                encoded[k][j*2]=hex[c>>4]; encoded[k][j*2+1]=hex[c&15];
                            }
                        const unsigned int* p=identity.parentHand;
                        const unsigned int* inside=identity.parentInsideHand;
                        const bool finite=identity.parentX>=-3.402823466e38 && identity.parentX<=3.402823466e38 &&
                            identity.parentY>=-3.402823466e38 && identity.parentY<=3.402823466e38 &&
                            identity.parentZ>=-3.402823466e38 && identity.parentZ<=3.402823466e38;
                        char parentLine[2048];
                        const int written=_snprintf(parentLine,sizeof(parentLine),
                            "[procworld] PARENT_ID role=%s world=%I64u load=%u census=%I64u region=%d,%d epoch=%u hand=%u.%u.%u.%u.%u sid='%s' function=%u parentTrace=1 parentExists=%d parentRead=%d parentHandRead=%d parentCurrent=%d parentInsideRead=%d parentInsideMatches=%d parentOwnerPlayer=%d parentHand=%u.%u.%u.%u.%u parentInsideHand=%u.%u.%u.%u.%u parentBase=%d parentMod=%d parentModified=%d parentPositionFinite=%d parentPos=%.9g,%.9g,%.9g parentSidLength=%I64u parentSidTruncated=%d parentSidHex='%s' parentUidLength=%I64u parentUidTruncated=%d parentUidHex='%s' parentLayoutLength=%I64u parentLayoutTruncated=%d parentLayoutHex='%s' source=native",
                            ctx.isHost?"HOST":"JOIN",scope.world,scope.loadId,census_,regions_[r].x,regions_[r].z,scope.epoch,
                            h[0],h[1],h[2],h[3],h[4],o.sid,o.buildingFunction,
                            identity.parentExists?1:0,identity.parentRead?1:0,identity.parentHandRead?1:0,identity.parentCurrent?1:0,
                            identity.parentInsideRead?1:0,identity.parentInsideMatches?1:0,identity.parentOwnerPlayer?1:0,
                            p[0],p[1],p[2],p[3],p[4],inside[0],inside[1],inside[2],inside[3],inside[4],
                            identity.parentBase,identity.parentMod,identity.parentModified,finite?1:0,
                            finite?identity.parentX:0.0f,finite?identity.parentY:0.0f,finite?identity.parentZ:0.0f,
                            identity.parentSidLength,identity.parentSidLength>=sizeof(identity.parentSid)?1:0,parentSidHex,
                            identity.parentUidLength,identity.parentUidLength>=sizeof(identity.parentUid)?1:0,parentUidHex,
                            identity.parentLayoutLength,identity.parentLayoutLength>=sizeof(identity.parentLayout)?1:0,parentLayoutHex);
                        if (written<0 || (unsigned int)written>=sizeof(parentLine))
                            logLine("[procworld] PARENT_ID_ERROR reason=formatter_overflow source=native");
                        else logLine(parentLine);
                    }
                }
#endif
            }
            _snprintf(line,sizeof(line)-1,"[procworld] REGIONEND role=%s world=%I64u load=%u census=%I64u region=%d,%d epoch=%u count=%u preserved=%u source=native",
                ctx.isHost?"HOST":"JOIN",scope.world,scope.loadId,census_,regions_[r].x,regions_[r].z,scope.epoch,(unsigned int)objects_.size(),preserved);
            line[sizeof(line)-1]=0; logLine(line);
            if (regions_[r].x==targetX && regions_[r].z==targetZ) {
                fixtureObjects=objects_; fixtureScope=scope;
            }
        }
        if (revision!=engine::proceduralOriginRevision()) ok=false;
        _snprintf(line,sizeof(line)-1,"[procworld] CENSUSEND role=%s world=%I64u load=%u census=%I64u complete=%d count=%u beds=%u preserved=%u source=native",
            ctx.isHost?"HOST":"JOIN",censusScope.world,censusScope.loadId,census_,ok?1:0,nr,total,preservedTotal);
        line[sizeof(line)-1]=0; logLine(line);
        if (ok && hubLoaded_) { scope_=fixtureScope; objects_=fixtureObjects; }
        return ok;
    }
// Opt in before launching the existing procedural_region_demand scenario:
// PowerShell: $env:KENSHICOOP_ENV_LIFECYCLE_DIAG='1'
// Evidence only. Never call captureEnvironmentItems here: its publication can
// revoke coordinator readiness. These native readers grant no mutation authority.
// Four subsequent sampled game updates are observations, NOT a settling delay.
class NativeRegionLifecycleDiagnostic {
    struct Region {
        i32 x,z;
        int member;
        bool observed,complete,ready,sourceComplete;
        unsigned followups;
        u32 digest;
        u64 proceduralRevision,environmentRevision;
        Region(i32 px,i32 pz):x(px),z(pz),member(-1),observed(false),complete(false),
            ready(false),sourceComplete(false),followups(0),digest(0),proceduralRevision(0),environmentRevision(0) {}
    };
    struct ItemRow {
        engine::NativeEnvironmentGroupChildState native;
        const char* provenance;
        bool onGround;
    };
    bool enabled_,announced_,limited_,membershipKnown_,sampled_;
    u64 world_;
    u32 load_,generation_,sequence_,captures_,rows_,lastSampleMs_;
    std::vector<Region> regions_;
    std::vector<engine::GroundItemRow> candidates_;
    std::vector<engine::NativeEnvironmentGroupRead> groups_;
    std::vector<u32> fingerprints_;
    std::vector<ItemRow> itemRows_;
    std::vector<engine::GroundItemRow> unreadableRows_;
    enum { CaptureLimit=256, RowLimit=8192, Followups=4 };
    static std::string hex(const void* value,size_t size) {
        static const char digits[]="0123456789abcdef";
        const unsigned char* bytes=static_cast<const unsigned char*>(value);
        std::string out(size*2,'0');
        for (size_t i=0;i<size;++i) { out[i*2]=digits[bytes[i]>>4];out[i*2+1]=digits[bytes[i]&15]; }
        return out;
    }
    static EnvironmentGroupDescriptor groupDescriptor(const engine::NativeEnvironmentGroupRead& g) {
        EnvironmentGroupDescriptor out={};out.present=1;out.occupied=g.hasChild?1:0;
        out.placement=g.source.placement;
        memcpy(out.sid,g.source.groupSID,sizeof(out.sid));
        memcpy(out.source,g.source.sourceName,sizeof(out.source));
        memcpy(out.instance,g.source.instanceID,sizeof(out.instance));
        out.x=g.x;out.y=g.y;out.z=g.z;out.rotationW=g.rotationW;
        out.rotationX=g.rotationX;out.rotationY=g.rotationY;out.rotationZ=g.rotationZ;
        out.respawnTime=g.respawnTime;
        return out;
    }
    void emit(const char* line) {
        if (rows_<RowLimit) { ++rows_;logLine(line); }
    }
    static void normalizeRotation(EnvironmentItemObject& o) {
        ProceduralObject rotation={};
        rotation.rotationW=o.rotationW;rotation.rotationX=o.rotationX;
        rotation.rotationY=o.rotationY;rotation.rotationZ=o.rotationZ;
        signed __int64 q[4];procedural::detail::rotation(rotation,q);
        o.rotationW=(float)(q[0]/10000.0);o.rotationX=(float)(q[1]/10000.0);
        o.rotationY=(float)(q[2]/10000.0);o.rotationZ=(float)(q[3]/10000.0);
        if (o.group.present) {
            rotation.rotationW=o.group.rotationW;rotation.rotationX=o.group.rotationX;
            rotation.rotationY=o.group.rotationY;rotation.rotationZ=o.group.rotationZ;
            procedural::detail::rotation(rotation,q);
            o.group.rotationW=(float)(q[0]/10000.0);o.group.rotationX=(float)(q[1]/10000.0);
            o.group.rotationY=(float)(q[2]/10000.0);o.group.rotationZ=(float)(q[3]/10000.0);
        }
    }
    void item(const ScenarioContext& ctx,const Region& r,const char* category,
              const EnvironmentItemObject& raw,const unsigned int hand[5],
              const unsigned int parent[5],const unsigned int owner[5],const unsigned int persistent[5],
              const char* provenance,bool details) {
        if (!details) {
            EnvironmentItemObject normalized=raw;normalized.id=1;
            normalizeRotation(normalized);
            // Reuse production quantization/descriptor hashing, excluding local hands.
            fingerprints_.push_back(environment::nativeFingerprint(normalized));
            return;
        }
        if (rows_>=RowLimit) return;
        char line[4096];
        const std::string descriptor=hex(&raw,sizeof(raw));
        _snprintf(line,sizeof(line)-1,
            "[env-lifecycle] OBJECT role=%s world=%I64u load=%u identityGeneration=%u seq=%u region=%d,%d category=%s sid='%.47s' pos=%.9g,%.9g,%.9g rotationWXYZ=%.9g,%.9g,%.9g,%.9g floor=%d provenance=%s descriptorHex=%s parentsInDescriptor=unknown source=native observationOnly=1",
            ctx.isHost?"HOST":"JOIN",ctx.worldToken,ctx.loadId,generation_,sequence_,r.x,r.z,
            category,raw.item.stringID,raw.x,raw.y,raw.z,raw.rotationW,raw.rotationX,raw.rotationY,raw.rotationZ,
            raw.floor,provenance,descriptor.c_str());
        line[sizeof(line)-1]=0;emit(line);
        const std::string h=hex(hand,20),p=hex(parent,20),o=hex(owner,20),s=hex(persistent,20);
        _snprintf(line,sizeof(line)-1,
            "[env-lifecycle] LOCAL_WITNESS role=%s seq=%u region=%d,%d handHex=%s parentHandHex=%s ownerHandHex=%s persistentHandHex=%s localOnly=1 peerIdentity=0",
            ctx.isHost?"HOST":"JOIN",sequence_,r.x,r.z,h.c_str(),p.c_str(),o.c_str(),s.c_str());
        line[sizeof(line)-1]=0;emit(line);
    }
    void capture(const ScenarioContext& ctx,Region& r,bool registryComplete,bool nativeComplete,
                 int oldMember,bool transition,engine::ProceduralBedRead* beds,
                 unsigned candidateCount,const engine::GroundItemCensusStatus& candidates,
                 bool groupsComplete) {
        const u64 procBefore=engine::proceduralOriginRevision(),envBefore=engine::environmentOriginRevision();
        const bool idleBefore=engine::proceduralRegionGenerationIdle(ctx.gw,r.x,r.z);
        bool bedsComplete=false;
        unsigned count=engine::captureProceduralBeds(ctx.gw,r.x,r.z,beds,PROCEDURAL_OBJECTS_MAX+1,&bedsComplete);
        if (count>PROCEDURAL_OBJECTS_MAX+1) { count=PROCEDURAL_OBJECTS_MAX+1;bedsComplete=false; }
        ProceduralBedBinding scope={};
        const bool scoped=ctx.queryProceduralRegion && ctx.queryProceduralRegion(r.x,r.z,&scope) &&
            scope.world==ctx.worldToken && scope.loadId==ctx.loadId;
        u32 envEpoch=0,envDigest=0;unsigned envCount=0;
        const bool envReady=ctx.queryEnvironmentRegion &&
            ctx.queryEnvironmentRegion(r.x,r.z,&envEpoch,&envDigest,&envCount);
        const bool ready=scoped && scope.ready;
        fingerprints_.clear();
        unsigned generated=0,replicas=0,saved=0,unknown=0,unreadable=0,items=0,roots=0,empty=0;
        // Details are emitted on transitions and actual observed set changes.
        // A bounded second formatting pass uses this same capture, not native reads.
        itemRows_.clear();unreadableRows_.clear();
        for (unsigned i=0;i<count;++i) {
            const engine::ProceduralBedRead& bed=beds[i];const ProceduralObject& o=bed.object;
            generated+=bed.procedural?1:0;replicas+=bed.replica?1:0;saved+=bed.saved?1:0;
            if (!bed.procedural && !bed.replica && !bed.saved) ++unknown;
            if (!procedural::detail::validDescriptorFields(o) || o.constructionProgress>9.0e14f) { ++unreadable;continue; }
            fingerprints_.push_back(procedural::detail::fields(fnv1aInit(),o));
        }
        // Native candidates include unknown/unmanaged non-ground world items.
        // No coordinator catalogue, ACK, or origin classification substitutes for them.
        for (unsigned i=0;i<candidateCount;++i) {
            const engine::GroundItemRow& candidate=candidates_[i];
            if (candidate.zoneX!=r.x || candidate.zoneY!=r.z) continue;
            ++items;
            engine::NativeEnvironmentGroupChildState state={};
            if (!engine::readEnvironmentGroupChildState(
                    reinterpret_cast<Item*>(engine::resolveObjectByHand(candidate.hand)),&state) ||
                memcmp(state.hand,candidate.hand,sizeof(state.hand))) {
                ++unreadable;unreadableRows_.push_back(candidate);continue;
            }
            bool known=false;
            for (unsigned g=0;g<groups_.size();++g)
                if (groups_[g].hasChild && !memcmp(groups_[g].child.hand,state.hand,sizeof(state.hand)) &&
                    groups_[g].source.complete && groups_[g].source.identityGeneration==generation_) {
                    known=true;state.state.group=groupDescriptor(groups_[g]);break;
                }
            engine::NativeLoadedWorldItemSource loaded={};
            const bool loadedKnown=engine::readNativeZoneLoadedItemSource(
                reinterpret_cast<Item*>(engine::resolveObjectByHand(candidate.hand)),&loaded);
            if (!known && !loadedKnown) ++unknown;
            // Exact native loaded provenance, not procedural/mutation authority.
            if (loadedKnown) {
                state.state.loadedSource.present=1;
                memcpy(state.state.loadedSource.source,loaded.sourceName,sizeof(loaded.sourceName));
                memcpy(state.state.loadedSource.instance,loaded.stateUid,sizeof(loaded.stateUid));
                state.state.loadedSource.zoneX=loaded.zoneX;state.state.loadedSource.zoneZ=loaded.zoneZ;
            }
            item(ctx,r,"world_item",state.state,state.hand,state.parent,state.owner,state.persistent,
                known?"native_group":loadedKnown?"native_zone_load":"unknown",false);
            ItemRow captured;captured.native=state;captured.onGround=candidate.nativeOnGround;
            captured.provenance=known?"native_group":loadedKnown?"native_zone_load":"unknown";
            itemRows_.push_back(captured);
        }
        for (unsigned i=0;i<groups_.size();++i) {
            const engine::NativeEnvironmentGroupRead& g=groups_[i];
            int x=0,z=0;if (!engine::cellAt(ctx.gw,g.x,g.z,&x,&z)) { ++unreadable;continue; }
            if (x!=r.x || z!=r.z) continue;
            ++roots;if (!g.hasChild) ++empty;
            EnvironmentItemObject o={};o.id=1;
            o.x=g.x;o.y=g.y;o.z=g.z;o.rotationW=g.rotationW;o.rotationX=g.rotationX;
            o.rotationY=g.rotationY;o.rotationZ=g.rotationZ;
            o.group=groupDescriptor(g);
            if (!g.source.complete || g.source.identityGeneration!=generation_ ||
                !environment::groupValid(o.group)) { ++unreadable;continue; }
            normalizeRotation(o);
            fingerprints_.push_back(environment::nativeFingerprint(o));
        }
        std::sort(fingerprints_.begin(),fingerprints_.end());
        u32 digest=procedural::detail::integer(fnv1aInit(),fingerprints_.size());
        for (unsigned i=0;i<fingerprints_.size();++i) digest=procedural::detail::integer(digest,fingerprints_[i]);
        const bool idleAfter=engine::proceduralRegionGenerationIdle(ctx.gw,r.x,r.z);
        const u64 procAfter=engine::proceduralOriginRevision(),envAfter=engine::environmentOriginRevision();
        const bool stable=procBefore && envBefore && procBefore==procAfter && envBefore==envAfter &&
            generation_==engine::groundItemIdentityGeneration();
        const bool complete=registryComplete && nativeComplete && bedsComplete && candidates.complete &&
            groupsComplete && idleBefore && idleAfter && stable && !unreadable;
        const bool changed=r.observed && digest!=r.digest;
        const bool details=transition || !r.observed || changed;
        ++sequence_;++captures_;
        char line[2048];
        _snprintf(line,sizeof(line)-1,
            "[env-lifecycle] REGION role=%s world=%I64u load=%u identityGeneration=%u seq=%u tick=%u t=%lu region=%d,%d nativeRegionKey=grid:%d,%d oldNativeMember=%d newNativeMember=1 transition=%d followupRemaining=%u registryComplete=%d nativeComplete=%d bedCensusComplete=%d itemCensusComplete=%d groupCensusComplete=%d generationIdle=%d/%d generationComplete=unknown sourceStable=%d observedCensusComplete=%d proceduralRevision=%I64u/%I64u environmentRevision=%I64u/%I64u beds=%u generated=%u replicas=%u saved=%u worldItems=%u groupRoots=%u emptyGroups=%u unknown=%u unreadable=%u normalizedObservedSetDigest=%08x changed=%d lateChangeAfterReady=%s birthAfterAck=unknown proceduralReady=%d epoch=%u environmentReady=%d environmentEpoch=%u catalogueCount=%u catalogueDigest=%08x coverage=bed_and_loaded_world_item_and_registered_group_subset parentsDigestCoverage=bed_descriptors_only nativeLoadStart=unknown nativeLoadEnd=unknown admission=unchanged observationOnly=1",
            ctx.isHost?"HOST":"JOIN",ctx.worldToken,ctx.loadId,generation_,sequence_,ctx.tick,ctx.elapsedMs,
            r.x,r.z,r.x,r.z,oldMember,transition?1:0,r.followups,registryComplete?1:0,nativeComplete?1:0,
            bedsComplete?1:0,candidates.complete?1:0,groupsComplete?1:0,idleBefore?1:0,idleAfter?1:0,
            stable?1:0,complete?1:0,procBefore,procAfter,envBefore,envAfter,count,generated,replicas,saved,
            items,roots,empty,unknown,unreadable,digest,changed?1:0,
            changed && r.complete && complete && r.ready?"witnessed_change_not_birth":"unknown",
            ready?1:0,scoped?scope.epoch:0,envReady?1:0,envEpoch,envCount,envDigest);
        line[sizeof(line)-1]=0;emit(line);
        if (details) {
            for (unsigned i=0;i<itemRows_.size();++i) {
                const ItemRow& row=itemRows_[i];const engine::NativeEnvironmentGroupChildState& n=row.native;
                item(ctx,r,row.onGround?"ground_world_item":"non_ground_world_item",n.state,n.hand,n.parent,n.owner,
                    n.persistent,row.provenance,true);
            }
            for (unsigned i=0;i<unreadableRows_.size();++i) {
                const engine::GroundItemRow& row=unreadableRows_[i];
                const std::string hand=hex(row.hand,sizeof(row.hand));
                _snprintf(line,sizeof(line)-1,
                    "[env-lifecycle] UNREADABLE role=%s seq=%u region=%d,%d category=world_item pos=%.9g,%.9g,%.9g floor=%d nativeOnGround=%d localHandHex=%s localOnly=1 peerIdentity=0 sid=unknown pose=unknown parents=unknown provenance=unknown reason=native_child_scalar_reader_unsupported_or_unreadable observationOnly=1",
                    ctx.isHost?"HOST":"JOIN",sequence_,r.x,r.z,row.x,row.y,row.z,row.floor,row.nativeOnGround?1:0,hand.c_str());
                line[sizeof(line)-1]=0;emit(line);
                engine::GroundItemIdentityRow identity={};
                const bool identityRead=engine::readGroundItemIdentity(row.hand,&identity);
                _snprintf(line,sizeof(line)-1,
                    "[env-lifecycle] UNREADABLE_IDENTITY role=%s seq=%u region=%d,%d identityRead=%d sid='%.47s' type=%u source='%.255s' instance='%.255s' savedInput=%d firstTime=%d identityTruncated=%d rawLoadedInput=%d rawSource='%.255s' rawState='%.255s' rawInputTruncated=%d rawInputFault=%d rawInputOverflow=%d scalarMetadataReadAfterCensus=1 pose=unknown peerIdentity=0 observationOnly=1",
                    ctx.isHost?"HOST":"JOIN",sequence_,r.x,r.z,identityRead?1:0,identity.item.stringID,identity.item.itemType,
                    identity.sourceName,identity.instanceID,identity.savedInput?1:0,identity.firstTime?1:0,
                    identity.identityTruncated?1:0,identity.rawLoadedInput?1:0,identity.rawSourceName,identity.rawStateID,
                    identity.rawInputTruncated?1:0,identity.rawInputFault?1:0,identity.rawInputOverflow?1:0);
                line[sizeof(line)-1]=0;emit(line);
            }
            for (unsigned i=0;i<count;++i) {
                const engine::ProceduralBedRead& b=beds[i];const ProceduralObject& o=b.object;
                const std::string descriptor=hex(&o,sizeof(o)),hand=hex(b.hand,sizeof(b.hand));
                _snprintf(line,sizeof(line)-1,
                    "[env-lifecycle] BED role=%s seq=%u region=%d,%d category=%u sid='%.47s' pos=%.9g,%.9g,%.9g rotationWXYZ=%.9g,%.9g,%.9g,%.9g floor=%d procedural=%d replica=%d saved=%d descriptorHex=%s localHandHex=%s localHandPeerIdentity=0 descriptorIdPeerIdentity=0 source=native observationOnly=1",
                    ctx.isHost?"HOST":"JOIN",sequence_,r.x,r.z,o.category,o.sid,o.x,o.y,o.z,
                    o.rotationW,o.rotationX,o.rotationY,o.rotationZ,o.floor,b.procedural?1:0,b.replica?1:0,
                    b.saved?1:0,descriptor.c_str(),hand.c_str());
                line[sizeof(line)-1]=0;emit(line);
            }
            // Already captured group child descriptors expose all supported pose,
            // recipe and local parent witnesses without a second native traversal.
            for (unsigned i=0;i<groups_.size();++i) {
                const engine::NativeEnvironmentGroupRead& g=groups_[i];int x=0,z=0;
                if (!engine::cellAt(ctx.gw,g.x,g.z,&x,&z) || x!=r.x || z!=r.z) continue;
                const std::string source=hex(&g.source.placement,sizeof(g.source.placement));
                _snprintf(line,sizeof(line)-1,
                    "[env-lifecycle] GROUP role=%s seq=%u region=%d,%d sid='%.127s' source='%.127s' instance='%.127s' firstTime=%d sourceComplete=%d sourceGeneration=%u occupied=%d pos=%.9g,%.9g,%.9g rotationWXYZ=%.9g,%.9g,%.9g,%.9g respawnTime=%.9g placementHex=%s observationOnly=1",
                    ctx.isHost?"HOST":"JOIN",sequence_,r.x,r.z,g.source.groupSID,g.source.sourceName,
                    g.source.instanceID,g.source.firstTime?1:0,g.source.complete?1:0,g.source.identityGeneration,
                    g.hasChild?1:0,g.x,g.y,g.z,g.rotationW,g.rotationX,g.rotationY,g.rotationZ,g.respawnTime,source.c_str());
                line[sizeof(line)-1]=0;emit(line);
                const std::string groupHand=hex(g.source.groupHand,sizeof(g.source.groupHand));
                const std::string home=hex(g.source.homeHand,sizeof(g.source.homeHand));
                const std::string inside=hex(g.insideBuilding,sizeof(g.insideBuilding));
                _snprintf(line,sizeof(line)-1,
                    "[env-lifecycle] LOCAL_GROUP_WITNESS role=%s seq=%u region=%d,%d groupHandHex=%s producerHomeHandHex=%s currentInsideHandHex=%s localOnly=1 peerIdentity=0",
                    ctx.isHost?"HOST":"JOIN",sequence_,r.x,r.z,groupHand.c_str(),home.c_str(),inside.c_str());
                line[sizeof(line)-1]=0;emit(line);
                if (g.hasChild && environment::valid(g.child.state))
                    item(ctx,r,"group_child",g.child.state,g.child.hand,g.child.parent,g.child.owner,g.child.persistent,
                        g.source.complete?"native_group":"unknown",true);
            }
        }
        r.observed=true;r.digest=digest;r.complete=complete;r.ready=ready;
        r.proceduralRevision=procAfter;r.environmentRevision=envAfter;
        r.sourceComplete=nativeComplete;
        if (changed) r.followups=Followups+1; // caller consumes this observation
    }
public:
    NativeRegionLifecycleDiagnostic():enabled_(false),announced_(false),limited_(false),membershipKnown_(false),sampled_(false),world_(0),
        load_(0),generation_(0),sequence_(0),captures_(0),rows_(0),lastSampleMs_(0) {
        char option[2]={0};
        enabled_=GetEnvironmentVariableA("KENSHICOOP_ENV_LIFECYCLE_DIAG",option,sizeof(option))==1 && option[0]=='1';
    }
    bool enabled() const { return enabled_; }
    bool sampleDue(u32 elapsedMs) {
        if (!enabled_ || (sampled_ && elapsedMs-lastSampleMs_<1000)) return false;
        sampled_=true;lastSampleMs_=elapsedMs;
        return true;
    }
    void observe(const ScenarioContext& ctx,const engine::ProceduralRegionRead* native,unsigned count,
                 bool registryComplete,engine::ProceduralBedRead* beds) {
        if (!enabled_) return;
        if (!announced_) {
            announced_=true;
            logLine("[env-lifecycle] CONFIG optIn=KENSHICOOP_ENV_LIFECYCLE_DIAG=1 scenarios=procedural_region_demand_and_bed_lifecycle sampleCadenceMs=1000 followupObservations=4 captureLimit=256 rowLimit=8192 observationOnly=1 nativeGenerationCompletion=unknown ackTiming=unknown nativeRegionIdentity=enumerated_grid_coordinates nativeOpaqueRegionId=unavailable omittedCategories=other_furniture_and_unregistered_roots worldItemCoverage=loaded_zone_candidates_not_independent_global_union normalizedDigest=sorted_production_descriptor_fingerprints_not_full_world_acceptance");
        }
        if (captures_>=CaptureLimit || rows_>=RowLimit) {
            if (!limited_) { limited_=true;logLine("[env-lifecycle] LIMIT furtherObservations=unknown admission=unchanged observationOnly=1"); }
            return;
        }
        const u32 generation=engine::groundItemIdentityGeneration();
        if (world_!=ctx.worldToken || load_!=ctx.loadId || generation_!=generation) {
            regions_.clear();world_=ctx.worldToken;load_=ctx.loadId;generation_=generation;
            membershipKnown_=false;
            logLine("[env-lifecycle] SCOPE_RESET previousMembershipRetired=1 nativeUnload=unknown observationOnly=1");
        }
        for (unsigned i=0;i<count;++i) {
            bool found=false;
            for (unsigned j=0;j<regions_.size();++j)
                if (regions_[j].x==native[i].x && regions_[j].z==native[i].z) { found=true;break; }
            if (!found) {
                regions_.push_back(Region(native[i].x,native[i].z));
                if (membershipKnown_) regions_.back().member=0;
            }
        }
        bool capturedCommon=false,groupsComplete=false;unsigned candidates=0;
        engine::GroundItemCensusStatus status={};
        u64 commonProceduralRevision=0,commonEnvironmentRevision=0;
        for (unsigned i=0;i<regions_.size() && captures_<CaptureLimit && rows_<RowLimit;++i) {
            Region& r=regions_[i];bool present=false,nativeComplete=false;
            for (unsigned j=0;j<count;++j) if (r.x==native[j].x && r.z==native[j].z) {
                present=true;nativeComplete=native[j].complete;break;
            }
            const int oldMember=r.member;
            const int member=present?1:registryComplete?0:-1;
            if (member<0) continue; // Partial enumeration cannot prove unloading.
            const bool transition=member!=r.member;
            if (transition) r.followups=Followups;
            r.member=member;
            if (!present) {
                if (transition) {
                    char line[512];_snprintf(line,sizeof(line)-1,
                        "[env-lifecycle] MEMBERSHIP role=%s world=%I64u load=%u identityGeneration=%u region=%d,%d nativeRegionKey=grid:%d,%d oldNativeMember=%d newNativeMember=0 registryComplete=1 tick=%u nativeDestruction=unknown observationOnly=1",
                        ctx.isHost?"HOST":"JOIN",ctx.worldToken,ctx.loadId,generation_,r.x,r.z,r.x,r.z,oldMember,ctx.tick);
                    line[sizeof(line)-1]=0;emit(line);
                }
                r.observed=false;r.complete=false;r.ready=false;continue;
            }
            ProceduralBedBinding currentScope={};
            const bool currentReady=ctx.queryProceduralRegion &&
                ctx.queryProceduralRegion(r.x,r.z,&currentScope) &&
                currentScope.world==ctx.worldToken && currentScope.loadId==ctx.loadId && currentScope.ready;
            if (!transition && !r.followups && r.sourceComplete==nativeComplete && r.ready==currentReady &&
                r.proceduralRevision==engine::proceduralOriginRevision() &&
                r.environmentRevision==engine::environmentOriginRevision()) continue;
            if (!capturedCommon) {
                const u64 procBefore=engine::proceduralOriginRevision(),envBefore=engine::environmentOriginRevision();
                commonProceduralRevision=procBefore;commonEnvironmentRevision=envBefore;
                candidates_.resize(ENVIRONMENT_ITEMS_MAX);
                candidates=engine::captureLoadedEnvironmentItemCandidates(ctx.gw,&candidates_[0],ENVIRONMENT_ITEMS_MAX,&status);
                if (candidates>ENVIRONMENT_ITEMS_MAX) { candidates=ENVIRONMENT_ITEMS_MAX;status.complete=false; }
                groups_.clear();groupsComplete=engine::captureNativeEnvironmentGroups(ctx.gw,groups_);
                if (!procBefore || !envBefore || procBefore!=engine::proceduralOriginRevision() ||
                    envBefore!=engine::environmentOriginRevision() || generation_!=engine::groundItemIdentityGeneration()) {
                    status.complete=false;groupsComplete=false;
                }
                char line[768];_snprintf(line,sizeof(line)-1,
                    "[env-lifecycle] SOURCE_CENSUS role=%s world=%I64u load=%u identityGeneration=%u activeZones=%u loadedZones=%u loadingZones=%u noContentZones=%u registryItems=%u written=%u overflow=%u unresolved=%u unavailable=%d fault=%d complete=%d groups=%u groupComplete=%d proceduralRevision=%I64u environmentRevision=%I64u observationOnly=1",
                    ctx.isHost?"HOST":"JOIN",ctx.worldToken,ctx.loadId,generation_,status.activeZones,
                    status.loadedZones,status.loadingZones,status.noContentZones,status.registryItems,status.written,
                    status.overflow,status.unresolved,status.unavailable?1:0,status.fault?1:0,status.complete?1:0,
                    (unsigned)groups_.size(),groupsComplete?1:0,procBefore,envBefore);
                line[sizeof(line)-1]=0;emit(line);
                capturedCommon=true;
            }
            if (commonProceduralRevision!=engine::proceduralOriginRevision() ||
                commonEnvironmentRevision!=engine::environmentOriginRevision()) {
                status.complete=false;groupsComplete=false;
            }
            capture(ctx,r,registryComplete,nativeComplete,oldMember,transition,beds,candidates,status,groupsComplete);
            if (!transition && r.followups) --r.followups;
        }
        if (registryComplete) membershipKnown_=true;
    }
};

class ProceduralScenario : public TimedScenario {
public:
    explicit ProceduralScenario(bool lifecycle,bool outside=false,bool preparation=false,bool regionDemand=false) : TimedScenario(regionDemand?"procedural_region_demand":(preparation?"procedural_beds_outside_prepare":(outside?"procedural_beds_outside_lifecycle":(lifecycle?"procedural_beds_lifecycle":"procedural_beds"))),1000),
        regionDemand_(regionDemand),preparation_(preparation),saveIssued_(false),preparedAt_(0),outside_(outside),staged_(!outside),lifecycle_(lifecycle), ordered_(false), observed_(false), censusOk_(false), haveActor_(false),
        census_(0), selectedId_(0), initialUse_(false), postOrdered_(false), unloaded_(false),
        reloaded_(false), reconnectAttempted_(false), reconnected_(false), failed_(false),
        baselineCaptured_(false), createAttempted_(false), createdOk_(false), oldLoad_(0),
        world_(0), lastEpoch_(0), registryComplete_(false), hubLoaded_(false), movedAll_(false),
        returnedAll_(false), nextMotion_(0), finalPreserved_(false), finalUse_(false), initialChecked_(false),
        unloadChecked_(false), reloadChecked_(false), reconnectChecked_(false),
        hostUse_(false),hostReleased_(false),clientOrdered_(false),
        outsideOrderPending_(false),outsideOrderAt_(0),nativeOrderSampleAt_(0),
        publicTownTarget_(false),targetSelected_(false),outsideInitialCaptured_(false),targetRegionX_(21),targetRegionZ_(30),
        targetX_(-47490.0f),targetY_(1280.0f),targetZ_(-6900.0f) {
        memset(actor_,0,sizeof(actor_)); memset(&scope_,0,sizeof(scope_)); memset(&created_,0,sizeof(created_));
        memset(clientActor_,0,sizeof(clientActor_));
        memset(&nativeOrderBed_,0,sizeof(nativeOrderBed_));
        memset(nativeOrderActor_,0,sizeof(nativeOrderActor_));
        memset(nativeOrderCanonical_,0,sizeof(nativeOrderCanonical_));
        memset(&nativeTaskPrevious_,0,sizeof(nativeTaskPrevious_));
        nativeTaskHave_=nativeTaskRead_=false; nativeTaskSamples_=0;
        nativeOrderIssued_=false;
        memset(&demand_,0,sizeof(demand_)); demand_.x=demand_.z=-1;
        memset(&preparedBed_,0,sizeof(preparedBed_));
        preparedBedInputReady_=preparationBedChosen_=preparationOrdered_=preparationObserved_=false;
        preparationParticipant_=0;
        char descriptorPath[MAX_PATH]={0};
        SetLastError(ERROR_SUCCESS);
        DWORD descriptorLength=GetEnvironmentVariableA("KENSHICOOP_OUTSIDE_NATIVE_BED_DESCRIPTOR",
            descriptorPath,sizeof(descriptorPath));
        const bool descriptorPresent=descriptorLength!=0 || GetLastError()!=ERROR_ENVVAR_NOT_FOUND;
        char publicTown[2]={0};
        publicTownTarget_=outside_ && GetEnvironmentVariableA("KENSHICOOP_OUTSIDE_NATIVE_TOWN",publicTown,sizeof(publicTown))==1 &&
            publicTown[0]=='1';
        targetSelected_=!publicTownTarget_;
        preparedBedInputRequested_=publicTownTarget_ && descriptorPresent;
        if (preparedBedInputRequested_ && descriptorLength<sizeof(descriptorPath))
            preparedBedPath_=descriptorPath;
        if (publicTownTarget_ && !preparation_ && !preparedBedPath_.empty())
            preparedBedInputReady_=readPreparedBedDescriptor();
#ifdef KENSHICOOP_HARNESS
        nativeTraceEnabled_=nativeTraceClosed_=false; nativeTraceLastMs_=nativeTraceRefreshAt_=0;
#endif
    }
    virtual ~ProceduralScenario() {
#ifdef KENSHICOOP_HARNESS
        if (nativeTraceEnabled_) {
            nativeBedTraceClear(this);
            nativeBedTraceDrain(this,nativeTraceLastMs_,true);
        }
#endif
    }
    virtual bool requiresPairedWorld() const { return !preparation_; }
    virtual bool readyToStart(const ScenarioContext& ctx) {
        if (preparation_) return ctx.gameplayLive && ctx.isHost;
        if (!ctx.gameplayLive || !ctx.pairedWorldReady || failed_) return false;
        if (regionDemand_ && (!demand_.baseline ||
            (ctx.isHost ? !demand_.expanded :
                (!demand_.chosen || !demand_.targetLoaded || !demand_.targetReady)))) return false;
        latchActors(ctx);
        if (!haveActor_ || (lifecycle_ && (!staged_ || owned_.empty() ||
            !clientActor_[0] || !baselineCaptured_ || (ctx.isHost && !createdOk_)))) return false;
        ProceduralBedBinding binding; memset(&binding,0,sizeof(binding));
        if (!ctx.queryProceduralRegion ||
            !ctx.queryProceduralRegion(fixtureRegionX(),fixtureRegionZ(),&binding) || !binding.ready ||
            !binding.world || !binding.loadId || !binding.epoch ||
            binding.regionX!=fixtureRegionX() || binding.regionZ!=fixtureRegionZ() ||
            binding.world!=ctx.worldToken || binding.loadId!=ctx.loadId) return false;
        ProceduralBedBinding bed; memset(&bed,0,sizeof(bed));
        if (!pickHubBed(ctx,&bed) || bed.world!=binding.world ||
            bed.loadId!=binding.loadId || bed.epoch!=binding.epoch) return false;
        censusOk_=logCensus(ctx);
        return censusOk_ && hubLoaded_ && scope_.world==ctx.worldToken &&
            scope_.loadId==ctx.loadId && scope_.epoch==binding.epoch && !failed_ &&
            (!lifecycle_ || preserved(ctx));
    }
    virtual void onAdmissionFailed(const ScenarioContext& ctx) {
        passed_=false;
        if (regionDemand_) regionDemandLine(ctx,"admission_failed",0,false,-1,false);
        if (lifecycle_) {
            // Declaration is required even when no executable timeline starts.
            phase(ctx,"required",true,"native_lifecycle");
            fail(ctx,"readiness","paired_world_or_native_fixture_not_ready");
        }
        logLine("SCENARIO PROCEDURAL admission=FAIL reason=paired_world_or_native_fixture_not_ready");
    }
    virtual void onGameplay(const ScenarioContext& ctx) {
        if (regionDemand_) prepareRegionDemand(ctx,false);
        if (!lifecycle_) return;
        if (preparation_) return; // Explicit diagnostic preparation runs only after onStart.
        latchActors(ctx);
        if (outside_ && !staged_) { staged_=stageOutside(ctx); if (!staged_) return; }
        captureBaseline(ctx);
        if (ctx.isHost && !createAttempted_ && baselineCaptured_ && !owned_.empty() &&
            fixtureFactoryReady(ctx.gw)) createPlayerBed(ctx);
        captureBaseline(ctx);
    }
    virtual void onStart(const ScenarioContext& ctx) {
#ifdef KENSHICOOP_HARNESS
        char trace[2]={0};
        nativeTraceEnabled_=outside_ && lifecycle_ && !preparation_ && ctx.isHost &&
            GetEnvironmentVariableA("KENSHICOOP_BED_TASK_TRACE",trace,sizeof(trace))==1 && trace[0]=='1';
        if (nativeTraceEnabled_) nativeBedTraceBegin(this);
#endif
        if (preparation_) {
            char name[64]={0};
            DWORD n=GetEnvironmentVariableA("KENSHICOOP_OUTSIDE_PREPARE_SAVE",name,sizeof(name));
            if (n!=44 || strncmp(name,"outsidecamp-",12)!=0) {
                fail(ctx,"prepare","fresh_outsidecamp_guid_save_name_required"); return;
            }
            for (unsigned int i=12;i<44;++i)
                if (!((name[i]>='0' && name[i]<='9') || (name[i]>='a' && name[i]<='f'))) {
                    fail(ctx,"prepare","save_name_requires_32_lowercase_hex_digits"); return;
                }
            preparationSave_=name;
            if (!freshPreparationSave()) fail(ctx,"prepare","save_root_unreadable_or_target_already_exists");
            return;
        }
        if (regionDemand_) {
            demand_.armed=true;
            regionDemandLine(ctx,"armed",demand_.nativeCount,demand_.registryComplete,
                ctx.isHost?-1:(demand_.targetLoaded?1:0),demand_.targetReady);
        }
        latchActors(ctx);
        if (lifecycle_) {
            captureBaseline(ctx);
            phase(ctx,"required",true,"native_lifecycle");
            if (owned_.empty()) fail(ctx,"setup","complete_player_fixture_missing");
            if (ctx.isHost && !createdOk_) fail(ctx,"setup","prearm_player_bed_missing");
        } else if (!regionDemand_) logLine("SCENARIO PROCEDURAL reconnect=NOT_PERFORMED unload=NOT_PERFORMED");
    }
    virtual bool onTick(const ScenarioContext& ctx) {
#ifdef KENSHICOOP_HARNESS
        if (nativeTraceEnabled_) {
            nativeTraceLastMs_=ctx.elapsedMs;
            if (failed_ || initialUse_ || !ctx.isHost || !ctx.gameplayLive || !ctx.pairedWorldReady ||
                ctx.elapsedMs<14000 || ctx.elapsedMs>=45000 ||
                ctx.worldToken!=nativeOrderBed_.world || ctx.loadId!=nativeOrderBed_.loadId)
                nativeBedTraceClear(this);
        }
#endif
        const bool done=tickProcedural(ctx);
#ifdef KENSHICOOP_HARNESS
        if (nativeTraceEnabled_) {
            const bool close=done || failed_ || initialUse_ || ctx.elapsedMs>=45000;
            if (close) nativeBedTraceClear(this);
            nativeBedTraceDrain(this,ctx.elapsedMs,close && !nativeTraceClosed_);
            if (close) nativeTraceClosed_=true;
        }
#endif
        return done;
    }
    bool tickProcedural(const ScenarioContext& ctx) {
        if (regionDemand_) prepareRegionDemand(ctx,true);
        if (failed_) { passed_=false; return true; }
        if (preparation_) return prepareOutside(ctx);
        if (lifecycle_ && world_ && ctx.worldToken && ctx.worldToken!=world_) {
            if (!outside_ && nativeOrderBed_.id)
                nativeOrderSample(ctx,"unavailable",ctx.isHost?postOrdered_:clientOrdered_);
            fail(ctx,"scope","current_host_world_changed_before_native_access");
            return true;
        }
        if (lifecycle_ && reconnected_ && !ctx.pairedSessionReady) {
            if (!outside_ && nativeOrderBed_.id)
                nativeOrderSample(ctx,"unavailable",ctx.isHost?postOrdered_:clientOrdered_);
            fail(ctx,"scope","session_lost_after_completed_reconnect");
            return true;
        }
        // Observe streaming independently of paired readiness. Otherwise a
        // safely blocked new region freezes diagnostics at the old native set
        // and makes a real unload indistinguishable from an unobserved one.
        // This bounded opt-in reader grants no census/phase/mutation authority.
        if (lifecycle_ && !regionDemand_ && nativeLifecycleDiagnostic_.enabled() &&
            ctx.gw && ctx.gameplayLive && (ctx.isHost || ctx.hostLoadNativeLive) &&
            ctx.worldToken && ctx.loadId && nativeLifecycleDiagnostic_.sampleDue(ctx.elapsedMs)) {
            const u64 revision=engine::proceduralOriginRevision();
            bool complete=false;
            unsigned n=engine::enumerateProceduralRegions(ctx.gw,regions_,PROCEDURAL_OBJECTS_MAX+1,&complete);
            complete=complete && revision && revision==engine::proceduralOriginRevision() &&
                n>0 && n<=PROCEDURAL_OBJECTS_MAX;
            if (n>PROCEDURAL_OBJECTS_MAX+1) n=PROCEDURAL_OBJECTS_MAX+1;
            std::bitset<64*64> members;
            for (unsigned i=0;i<n;++i) {
                const engine::ProceduralRegionRead& r=regions_[i];
                if (r.x<0 || r.x>=64 || r.z<0 || r.z>=64) { complete=false;continue; }
                if (members.test(r.x*64+r.z) || !r.complete) complete=false;
                members.set(r.x*64+r.z);
            }
            nativeLifecycleDiagnostic_.observe(ctx,regions_,n,complete,beds_);
        }
        if (outside_ && outsideOrderPending_) {
            if (!ctx.gameplayLive || !ctx.pairedWorldReady ||
                ctx.worldToken!=nativeOrderBed_.world || ctx.loadId!=nativeOrderBed_.loadId) {
                fail(ctx,"order_scope","current_scope_lost_before_native_bed_use_observation");
                return true; // No native dereference under the lost scope.
            }
            if (GetTickCount64()-outsideOrderAt_>=20000) {
                if (!nativeOrderSample(ctx,"deadline",true)) return true;
                fail(ctx,"order_readback","same_bed_native_occupant_pose_not_observed_within_20000ms");
                return true;
            }
        }
        if (!ctx.gameplayLive || !ctx.pairedWorldReady || !ctx.worldToken || !ctx.loadId) {
            // Loads/reconnect deliberately become unready. Keep deadlines alive
            // without native dereferences or reusing the last census as proof.
            censusOk_=false;
            if (!outside_ && nativeOrderBed_.id && ctx.elapsedMs-nativeOrderSampleAt_>=1000)
                nativeOrderSample(ctx,"unavailable",ctx.isHost?postOrdered_:clientOrdered_);
            if (lifecycle_) observeLifecycle(ctx,false);
            passed_=false;
            return failed_ || ctx.elapsedMs>=(lifecycle_?340000:60000);
        }
        latchActors(ctx);
        ProceduralBedBinding selected; memset(&selected,0,sizeof(selected));
        if (ctx.isHost && !ordered_ && haveActor_ && ctx.elapsedMs>=14000 &&
            (!lifecycle_ || ctx.elapsedMs<45000) && pickHubBed(ctx,&selected)) {
            ordered_=orderBed(ctx,selected,actor_);
            if (ordered_) selectedId_=selected.id;
        }
        if (lifecycle_) {
            // Controlled scene-streaming setup moves the complete saved player
            // fixture in BOTH processes, not an unsupported network long warp.
            if (initialUse_ && ctx.elapsedMs>=60000 && ctx.elapsedMs<120000 && ctx.elapsedMs>=nextMotion_) {
                nextMotion_=ctx.elapsedMs+2000;
                movedAll_=moveOwned(ctx,true);
            }
            if (ctx.elapsedMs>=120000 && ctx.elapsedMs<150000 && ctx.elapsedMs>=nextMotion_) {
                nextMotion_=ctx.elapsedMs+2000;
                returnedAll_=moveOwned(ctx,false);
            }
            if (ctx.isHost && ctx.elapsedMs>=265000 && hostUse_ && !hostReleased_)
                hostReleased_=releaseHostBed(ctx);
            if (!ctx.isHost && ctx.elapsedMs>=270000 && !clientOrdered_ && reconnected_ &&
                hostUse_ && postOrdered_ && clientActor_[0] && pickHubBed(ctx,&selected,true)) {
                clientOrdered_=orderBed(ctx,selected,clientActor_);
            }
            if (unloaded_ && reloaded_ && oldLoad_ && ctx.pairedWorldReady &&
                ctx.loadId==oldLoad_ && ctx.elapsedMs>=180000 && !reconnectAttempted_ && !ctx.isHost) {
                reconnectAttempted_=true;
                if (ctx.reconnectSession && ctx.reconnectSession())
                    phase(ctx,"reconnect_requested",true,"native_disconnect_connect_accepted");
                else fail(ctx,"reconnect_requested","native_disconnect_connect_rejected");
                censusOk_=false;
                return failed_; // The callback invalidates this tick's native context.
            }
            if (ctx.isHost && ctx.elapsedMs>=220000 && !postOrdered_ && reconnected_ &&
                pickHubBed(ctx,&selected)) {
                postOrdered_=orderBed(ctx,selected,actor_);
                if (postOrdered_) selectedId_=selected.id;
            }
        }
        if (outside_ && reconnected_ &&
            ((ctx.isHost && ctx.elapsedMs>=225000 && !postOrdered_) ||
             (!ctx.isHost && ctx.elapsedMs>=275000 && !clientOrdered_))) {
            fail(ctx,"order_selection",ctx.isHost?"current_host_bed_not_orderable_by225s":
                "host_use_or_current_same_bed_not_observed_for_join_by275s");
            return true;
        }
        observeInitialNativeTask(ctx);
        const bool scheduledEvidence=evidenceDue(ctx.elapsedMs) || (lifecycle_ && ctx.elapsedMs>=340000);
        // Do not alias a real bed-entry transition with the bulk reporting tick.
        // The quiet probe only triggers a fresh census; it cannot certify use.
        const bool initialUseEvidence=!scheduledEvidence && lifecycle_ && !initialUse_ &&
            ctx.elapsedMs>=14000 && ctx.elapsedMs<45000 && logUse(ctx,actor_,true);
        if (scheduledEvidence || initialUseEvidence) {
            censusOk_=logCensus(ctx);
            if (outside_ && outsideOrderPending_ && !nativeOrderSample(ctx,"readback",true))
                return true;
            if (!outside_ && nativeOrderBed_.id)
                nativeOrderSample(ctx,"readback",ctx.isHost?postOrdered_:clientOrdered_);
            if (ctx.isHost && lifecycle_ && !initialUse_ && ordered_ &&
                ctx.elapsedMs>=14000 && ctx.elapsedMs<45000 && nativeOrderBed_.id)
                nativeOrderSample(ctx,"initial_readback",true,true);
            bool usingBed=logUse(ctx,lifecycle_ && ctx.elapsedMs>=270000 ? clientActor_ : actor_);
            if (lifecycle_) observeLifecycle(ctx,usingBed);
        }
        if (failed_) { passed_=false; return true; }
        if (ctx.elapsedMs<(lifecycle_?340000:60000)) return false;
        passed_=censusOk_ && observed_ && (ctx.isHost ? ordered_ : true);
        if (regionDemand_ && !ctx.isHost)
            passed_=passed_ && demand_.loaded && demand_.ready && demand_.held && demand_.released &&
                demand_.expired && !demand_.targetLoaded && !demand_.targetReady;
        if (lifecycle_) passed_=passed_ && !failed_ && initialUse_ && unloaded_ && reloaded_ &&
            reconnected_ && returnedAll_ && (ctx.isHost ? postOrdered_ && createdOk_ : reconnectAttempted_) &&
            hostUse_ && (ctx.isHost?hostReleased_:clientOrdered_) && finalPreserved_ && finalUse_;
        return true;
    }
private:
    // The legacy camp remains available; public-town diagnostics pin native
    // coordinates and use the same target for every query, census and phase.
    i32 fixtureRegionX() const { return outside_?targetRegionX_:20; }
    i32 fixtureRegionZ() const { return outside_?targetRegionZ_:32; }
    typedef FixtureMember Member;
    void phase(const ScenarioContext& ctx,const char* name,bool ok,const char* reason) {
        char line[512];
        const unsigned int* participant=lifecycle_ && ctx.elapsedMs>=270000?clientActor_:actor_;
        _snprintf(line,sizeof(line)-1,"SCENARIO PROCLIFE role=%s phase=%s ok=%d world=%I64u load=%u census=%I64u region=%d,%d epoch=%u oldLoad=%u baseline=%u player=%d id=%I64u actor=%u.%u.%u.%u.%u reason=%s t=%lu outside=%d",
            ctx.isHost?"HOST":"JOIN",name,ok?1:0,scope_.world,scope_.loadId,census_,fixtureRegionX(),fixtureRegionZ(),scope_.epoch,
            oldLoad_,(unsigned int)baseline_.size(),createdOk_?1:0,selectedId_,
            participant[0],participant[1],participant[2],participant[3],participant[4],reason,ctx.elapsedMs,outside_?1:0);
        line[sizeof(line)-1]=0; logLine(line);
    }
    void fail(const ScenarioContext& ctx,const char* name,const char* reason) {
#ifdef KENSHICOOP_HARNESS
        if (nativeTraceEnabled_) nativeBedTraceClear(this);
#endif
        failed_=true; phase(ctx,name,false,reason);
    }
    void latchActors(const ScenarioContext& ctx) {
        if (haveActor_ && (!lifecycle_ || (!owned_.empty() && clientActor_[0]))) return;
        EntityState sq[129]; unsigned int n=engine::captureSquad(ctx.gw,false,sq,129);
        if (n>=129) return; // A truncated ownership census cannot authorize a move.
        int leader=tabLeaderIdx(sq,n,0);
        if (!haveActor_ && leader>=0) { handFromEntity(sq[leader],actor_); haveActor_=true; }
        if (lifecycle_ && !clientActor_[0]) {
            int client=tabLeaderIdx(sq,n,1);
            if (client>=0) handFromEntity(sq[client],clientActor_);
        }
        if (!lifecycle_ || !owned_.empty()) return;
        int ownLeader=tabLeaderIdx(sq,n,ctx.isHost?0:1);
        if (ownLeader<0) return;
        Character* players[128]; unsigned int count=0;
        if (!fixturePlayers(ctx.gw,players,&count) || count!=n) return;
        handFromEntity(sq[ownLeader],camera_);
        for (unsigned int i=0;i<count;++i) {
            Character* c=players[i]; Member m;
            if (!engine::readObjectHand(c,m.hand) ||
                !engine::readPose(c,&m.x,&m.y,&m.z,&m.yaw) ||
                !procedural::detail::finite(m.x) || !procedural::detail::finite(m.y) ||
                !procedural::detail::finite(m.z)) { owned_.clear(); return; }
            for (unsigned int j=0;j<owned_.size();++j)
                if (memcmp(m.hand,owned_[j].hand,sizeof(m.hand))==0) { owned_.clear(); return; }
            owned_.push_back(m);
        }
        for (unsigned int i=0;i<owned_.size();++i) {
            if (memcmp(owned_[i].hand,camera_,sizeof(camera_))!=0) continue;
            Member first=owned_[0]; owned_[0]=owned_[i]; owned_[i]=first;
            break;
        }
    }
    const Member* outsideAnchor() const {
        if (owned_.empty()) return 0;
        if (!publicTownTarget_) return &owned_[0];
        // Both peers choose from the HOST leader's saved pose, not whichever
        // local squad happened to be reordered first for camera ownership.
        for (unsigned int i=0;i<owned_.size();++i)
            if (memcmp(owned_[i].hand,actor_,sizeof(actor_))==0) return &owned_[i];
        return 0;
    }
    bool selectOutsideTarget(const ScenarioContext& ctx) {
        if (targetSelected_) return true;
        const Member* anchor=outsideAnchor();
        if (!publicTownTarget_ || !anchor) return false;
        if (preparation_ && !outsideInitialCaptured_) {
            bool complete=false;
            unsigned int n=engine::enumerateProceduralRegions(ctx.gw,regions_,PROCEDURAL_OBJECTS_MAX+1,&complete);
            if (!complete || !n || n>PROCEDURAL_OBJECTS_MAX) return false;
            std::bitset<64*64> initial;
            for (unsigned int i=0;i<n;++i) {
                const engine::ProceduralRegionRead& r=regions_[i];
                if (!r.complete || r.x<0 || r.x>=64 || r.z<0 || r.z>=64 ||
                    initial.test(r.x*64+r.z)) return false;
                initial.set(r.x*64+r.z);
            }
            outsideInitialRegions_=initial; outsideInitialCaptured_=true;
            char line[256];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO OUTSIDE_INITIAL role=%s phase=begin count=%u complete=1 source=native",
                ctx.isHost?"HOST":"JOIN",n);
            line[sizeof(line)-1]=0; logLine(line);
            for (unsigned int i=0;i<n;++i) {
                _snprintf(line,sizeof(line)-1,
                    "SCENARIO OUTSIDE_INITIAL role=%s phase=member region=%d,%d source=native",
                    ctx.isHost?"HOST":"JOIN",regions_[i].x,regions_[i].z);
                line[sizeof(line)-1]=0; logLine(line);
            }
            _snprintf(line,sizeof(line)-1,
                "SCENARIO OUTSIDE_INITIAL role=%s phase=end count=%u complete=1 source=native",
                ctx.isHost?"HOST":"JOIN",n);
            line[sizeof(line)-1]=0; logLine(line);
        }
        unsigned int towns[512][5];
        bool complete=false;
        unsigned int n=engine::listLoadedObjectHands(ctx.gw,TOWN,
            anchor->x,anchor->y,anchor->z,200000.0f,towns,512,&complete);
        if (!complete || !n) return false;
        PublicTownTarget best; memset(&best,0,sizeof(best));
        bool found=false;
        double nearest=0;
        int regionX=0,regionZ=0;
        for (unsigned int i=0;i<n;++i) {
            PublicTownTarget candidate; memset(&candidate,0,sizeof(candidate));
            int x=0,z=0;
            if (!readPublicTownTarget(ctx.gw,towns[i],&candidate) ||
                !engine::cellAt(ctx.gw,candidate.x,candidate.z,&x,&z) ||
                x<0 || x>=64 || z<0 || z>=64 || (x==20 && z==32)) continue;
            if (preparation_ && outsideInitialRegions_.test(x*64+z)) continue;
            if (preparation_ && outsideRejectedRegions_.test(x*64+z)) continue;
            if (!preparation_ && preparedBedInputReady_) {
                int bx=0,bz=0;
                if (!engine::cellAt(ctx.gw,preparedBed_.object.x,preparedBed_.object.z,&bx,&bz) ||
                    x!=bx || z!=bz) continue;
            }
            const double dx=(double)candidate.x-anchor->x,dz=(double)candidate.z-anchor->z;
            const double distance=dx*dx+dz*dz;
            // Native full hands are process-local, so never use them to break
            // a cross-peer distance tie.
            if (found && (distance>nearest || (distance==nearest &&
                (candidate.x>best.x || (candidate.x==best.x && candidate.z>=best.z))))) continue;
            found=true; nearest=distance; best=candidate; regionX=x; regionZ=z;
        }
        if (!found) return false;
        int savedX=0,savedZ=0;
        if (!preparation_ && (!engine::cellAt(ctx.gw,anchor->x,anchor->z,&savedX,&savedZ) ||
            savedX!=regionX || savedZ!=regionZ)) {
            if (!failed_) fail(ctx,"saved_target","saved_host_anchor_not_in_prepared_town_region");
            return false;
        }
        targetX_=best.x; targetY_=best.y; targetZ_=best.z;
        targetRegionX_=regionX; targetRegionZ_=regionZ; targetSelected_=true;
        char line[512];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO OUTSIDE_TARGET role=%s mode=native_public_town region=%d,%d pos=%.9g,%.9g,%.9g hand=%u.%u.%u.%u.%u name='%s' complete=1 public=1 ownerEnemy=0 initiallyAbsent=%d source=native",
            ctx.isHost?"HOST":"JOIN",targetRegionX_,targetRegionZ_,targetX_,targetY_,targetZ_,
            best.hand[0],best.hand[1],best.hand[2],best.hand[3],best.hand[4],best.name,preparation_?1:-1);
        line[sizeof(line)-1]=0; logLine(line);
        return true;
    }
    bool stageOutside(const ScenarioContext& ctx) {
        if (failed_ || owned_.empty() || !selectOutsideTarget(ctx)) return false;
        int rx,rz;
        if (!engine::cellAt(ctx.gw,targetX_,targetZ_,&rx,&rz) ||
            rx!=fixtureRegionX() || rz!=fixtureRegionZ()) return false;
        const Member* anchor=outsideAnchor();
        if (!anchor) return false;
        if (publicTownTarget_ && !preparation_) {
            // The verified saved fixture is already staged. Never manufacture
            // agreement by relocating an arbitrary input save to another town.
            for (unsigned int i=0;i<owned_.size();++i) {
                int x=0,z=0;
                if (!engine::cellAt(ctx.gw,owned_[i].x,owned_[i].z,&x,&z) ||
                    x!=fixtureRegionX() || z!=fixtureRegionZ()) {
                    fail(ctx,"saved_target","saved_roster_not_in_prepared_region"); return false;
                }
            }
            Character* lead=engine::resolveCharByHand(camera_[3],camera_[4],camera_[0],camera_[1],camera_[2]);
            return lead && engine::cameraFocusOn(ctx.gw,lead);
        }
        const float dx=targetX_-anchor->x,dz=targetZ_-anchor->z;
        // Do not teleport to an assumed elevation in an unloaded public town.
        // Normal native loading and terrain readback must precede every move.
        float heights[128];
        if (publicTownTarget_) {
            bool complete=false;
            engine::captureProceduralBeds(ctx.gw,rx,rz,beds_,PROCEDURAL_OBJECTS_MAX+1,&complete);
            if (!complete) {
                engine::refreshProceduralRegionDemand(ctx.gw,rx,rz);
                return false;
            }
            bool terrainReady=true;
            for (unsigned int i=0;i<owned_.size();++i) {
                if (!engine::terrainHeightAt(owned_[i].x+dx,owned_[i].z+dz,&heights[i]) ||
                    !procedural::detail::finite(heights[i])) terrainReady=false;
            }
            if (!terrainReady) {
                engine::refreshProceduralRegionDemand(ctx.gw,rx,rz);
                return false;
            }
        }
        bool ok=true;
        for (unsigned int i=0;i<owned_.size();++i) {
            Member& m=owned_[i];
            Character* c=engine::resolveCharByHand(m.hand[3],m.hand[4],m.hand[0],m.hand[1],m.hand[2]);
            float x=m.x+dx,z=m.z+dz,y=targetY_,ax=0,ay=0,az=0;
            if (publicTownTarget_) y=heights[i];
            else if (!engine::terrainHeightAt(x,z,&y))
                y=targetY_; // Legacy observed camp approach, unchanged.
            engine::FurnitureRead furniture; memset(&furniture,0,sizeof(furniture));
            bool ready=c && engine::readFurniture(c,&furniture) && furniture.valid;
            if (ready && furniture.kind) ready=engine::applyFurniture(ctx.gw,c,furniture.furn,furniture.kind,false);
            if (ready) { engine::clearGoals(c); engine::endAction(c); }
            if (!ready || !relocateFixture(c,x,y,z) || !engine::orderMoveTo(c,x,y,z) ||
                !engine::readPos(c,&ax,&ay,&az) || !procedural::detail::finite(ax) ||
                !procedural::detail::finite(ay) || !procedural::detail::finite(az) ||
                (ax-x)*(ax-x)+(ay-y)*(ay-y)+(az-z)*(az-z)>25.0f) ok=false;
        }
        if (!ok) return false;
        for (unsigned int i=0;i<owned_.size();++i) {
            Member& m=owned_[i];
            Character* c=engine::resolveCharByHand(m.hand[3],m.hand[4],m.hand[0],m.hand[1],m.hand[2]);
            if (!c || !engine::readPose(c,&m.x,&m.y,&m.z,&m.yaw)) return false;
        }
        Character* lead=engine::resolveCharByHand(camera_[3],camera_[4],camera_[0],camera_[1],camera_[2]);
        return lead && engine::cameraFocusOn(ctx.gw,lead);
    }
    bool freshPreparationSave() {
        char current[96]={0},root[512]={0};
        if (preparationSave_.empty() || !engine::saveInfo(current,sizeof(current),root,sizeof(root)) ||
            !root[0] || _stricmp(current,preparationSave_.c_str())==0) return false;
        DWORD attrs=GetFileAttributesA(root);
        if (attrs==INVALID_FILE_ATTRIBUTES || !(attrs&FILE_ATTRIBUTE_DIRECTORY)) return false;
        std::string folder=root;
        if (folder[folder.size()-1]!='\\' && folder[folder.size()-1]!='/') folder+='\\';
        folder+=preparationSave_;
        if (GetFileAttributesA(folder.c_str())!=INVALID_FILE_ATTRIBUTES) return false;
        DWORD error=GetLastError();
        return error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND;
    }
    // Private test input, produced and consumed by the exact same pinned Harness
    // ABI. This is a full native descriptor, never a wire ID or a PASS receipt.
    bool readPreparedBedDescriptor() {
        HANDLE file=CreateFileA(preparedBedPath_.c_str(),GENERIC_READ,FILE_SHARE_READ,0,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,0);
        if (file==INVALID_HANDLE_VALUE) return false;
        DWORD high=0,bytes=0,size=GetFileSize(file,&high);
        bool ok=!high && size==sizeof(preparedBed_.object) &&
            ReadFile(file,&preparedBed_.object,sizeof(preparedBed_.object),&bytes,0)!=0 &&
            bytes==sizeof(preparedBed_.object);
        CloseHandle(file);
        return ok && procedural::validDescriptor(preparedBed_.object) &&
            (preparedBed_.object.stateFlags&PROC_COMPLETE) &&
            !(preparedBed_.object.stateFlags&PROC_DISMANTLED);
    }
    bool writePreparedBedDescriptor() {
        if (preparedBedPath_.empty()) return false;
        HANDLE file=CreateFileA(preparedBedPath_.c_str(),GENERIC_WRITE,0,0,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,0);
        if (file==INVALID_HANDLE_VALUE) return false;
        DWORD bytes=0;
        bool ok=WriteFile(file,&preparedBed_.object,sizeof(preparedBed_.object),&bytes,0)!=0 &&
            bytes==sizeof(preparedBed_.object) && FlushFileBuffers(file)!=0;
        return CloseHandle(file)!=0 && ok;
    }
    bool prepareNativeBedUse(const ScenarioContext& ctx) {
        RootObject* bed=engine::resolveObjectByHand(preparedBed_.hand);
        engine::ProceduralBedRead native; memset(&native,0,sizeof(native));
        if (!bed ||
            !engine::readProceduralBedNative(ctx.gw,bed,&native) || !native.procedural || native.replica ||
            !procedural::sameNativeState(native.object,preparedBed_.object)) {
            fail(ctx,"prepare","selected_generated_bed_changed_no_save_issued"); return false;
        }
        if (preparationParticipant_==2) return true;
        const unsigned int* participant=preparationParticipant_ ? clientActor_ : actor_;
        Character* c=engine::resolveCharByHand(participant[3],participant[4],participant[0],participant[1],participant[2]);
        if (!c || !engine::isPlayerSquad(ctx.gw,c)) {
            fail(ctx,"prepare","original_actor_unavailable_no_save_issued"); return false;
        }
        if (!preparationOrdered_) {
            // Preparation owns this single diagnostic HOST. Request normal
            // PLAY through the loud native setters, so the speed authority
            // records the intent instead of restoring an earlier pause.
            if (!engine::writeGameSpeed(ctx.gw,1.0f,false)) {
                fail(ctx,"prepare","normal_play_request_failed_no_save_issued"); return false;
            }
            if (!engine::orderWorkAt(c,bed,(int)USE_BED_ORDER)) {
                fail(ctx,"prepare","ordinary_bed_order_rejected_no_save_issued"); return false;
            }
            preparationOrdered_=true;
            nativeOrderSampleAt_=ctx.elapsedMs;
            char line[512];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO OUTSIDE_PREP_ORDER ordinal=%u actor=%u.%u.%u.%u.%u bed=%u.%u.%u.%u.%u normalPlayRequested=1 issued=1 t=%lu",
                preparationParticipant_,participant[0],participant[1],participant[2],participant[3],participant[4],
                preparedBed_.hand[0],preparedBed_.hand[1],preparedBed_.hand[2],preparedBed_.hand[3],preparedBed_.hand[4],ctx.elapsedMs);
            line[sizeof(line)-1]=0; logLine(line);
            return false; // A dispatched command is not accepted native use.
        }
        engine::FurnitureRead furniture; memset(&furniture,0,sizeof(furniture));
        unsigned int occupant[5]={0,0,0,0,0};
        float x=0,y=0,z=0;
        if (!engine::readFurniture(c,&furniture) || !furniture.valid ||
            !nativeOccupant(preparedBed_.hand,occupant) || !engine::readPos(c,&x,&y,&z) ||
            !procedural::detail::finite(x) || !procedural::detail::finite(y) || !procedural::detail::finite(z)) return false;
        int pose=engine::readTaskKey(c);
        bool sameOccupant=memcmp(participant,occupant,sizeof(actor_))==0;
        if (ctx.elapsedMs>=nativeOrderSampleAt_) {
            nativeOrderSampleAt_=ctx.elapsedMs+5000;
            float mult=0,hourLength=0; bool paused=false; double hours=0;
            bool speedRead=engine::readGameSpeed(ctx.gw,&mult,&paused);
            bool clockRead=engine::readGameClock(ctx.gw,&hours,&hourLength);
            char line[768];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO OUTSIDE_PREP_WAIT ordinal=%u actor=%u.%u.%u.%u.%u pose=%d furniture=%u occupant=%u.%u.%u.%u.%u pos=%.9g,%.9g,%.9g bedPos=%.9g,%.9g,%.9g speedRead=%d mult=%.9g paused=%d clockRead=%d hours=%.12g t=%lu",
                preparationParticipant_,participant[0],participant[1],participant[2],participant[3],participant[4],
                pose,(unsigned int)furniture.kind,occupant[0],occupant[1],occupant[2],occupant[3],occupant[4],
                x,y,z,native.object.x,native.object.y,native.object.z,
                speedRead?1:0,mult,paused?1:0,clockRead?1:0,hours,ctx.elapsedMs);
            line[sizeof(line)-1]=0; logLine(line);
        }
        if (!preparationObserved_) {
            if (furniture.kind!=1 || memcmp(furniture.furn,preparedBed_.hand,sizeof(preparedBed_.hand))!=0 ||
                !sameOccupant || !engine::taskIsBedPose(pose) ||
                fabs(x-native.object.x)>0.01f || fabs(y-native.object.y)>0.01f || fabs(z-native.object.z)>0.01f) return false;
            char line[512];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO OUTSIDE_PREP_USE phase=observed ordinal=%u actor=%u.%u.%u.%u.%u bed=%u.%u.%u.%u.%u pose=%d pos=%.9g,%.9g,%.9g t=%lu",
                preparationParticipant_,participant[0],participant[1],participant[2],participant[3],participant[4],
                preparedBed_.hand[0],preparedBed_.hand[1],preparedBed_.hand[2],preparedBed_.hand[3],preparedBed_.hand[4],pose,x,y,z,ctx.elapsedMs);
            line[sizeof(line)-1]=0; logLine(line);
            // Normal native task cancellation/movement only; no forced
            // furniture attachment, occupant write, rental or wallet override.
            engine::clearGoals(c); engine::endAction(c);
            if (!engine::orderMoveTo(c,native.object.x+2.0f,native.object.y,native.object.z)) {
                fail(ctx,"prepare","ordinary_bed_release_order_rejected_no_save_issued"); return false;
            }
            preparationObserved_=true;
            return false;
        }
        if (furniture.kind || sameOccupant || engine::taskIsBedPose(pose) ||
            fabs(x-native.object.x)>4.0f || fabs(y-native.object.y)>4.0f || fabs(z-native.object.z)>4.0f) return false;
        bool savedPose=false;
        for (unsigned int i=0;i<owned_.size();++i) {
            if (memcmp(owned_[i].hand,participant,sizeof(actor_))!=0) continue;
            if (!engine::readPose(c,&owned_[i].x,&owned_[i].y,&owned_[i].z,&owned_[i].yaw)) return false;
            savedPose=true; break;
        }
        if (!savedPose) { fail(ctx,"prepare","released_actor_not_original_owned_member"); return false; }
        char line[256];
        _snprintf(line,sizeof(line)-1,"SCENARIO OUTSIDE_PREP_USE phase=released ordinal=%u pos=%.9g,%.9g,%.9g t=%lu",
            preparationParticipant_,x,y,z,ctx.elapsedMs);
        line[sizeof(line)-1]=0; logLine(line);
        ++preparationParticipant_; preparationOrdered_=preparationObserved_=false;
        return preparationParticipant_==2;
    }
    bool prepareOutside(const ScenarioContext& ctx) {
        // A save request is deliberately NOT a persisted witness or a QA PASS.
        passed_=false;
        if (!ctx.isHost) { fail(ctx,"prepare","host_only_diagnostic"); return true; }
        // Never self-exit an issued deferred save. Parent owns completion/exit.
        if (saveIssued_) return false;
        if (ctx.elapsedMs>=180000) {
            fail(ctx,"prepare","preparation_deadline_no_save_issued"); return true;
        }
        if (!ctx.gameplayLive) return false;
        if (publicTownTarget_ && preparedBedPath_.empty()) {
            fail(ctx,"prepare","missing_fresh_native_bed_descriptor_path"); return true;
        }
        latchActors(ctx);
        if (!haveActor_ || !clientActor_[0] || owned_.empty()) return false;
        if (!staged_) { staged_=stageOutside(ctx); if (!staged_) return false; }
        bool complete=false;
        unsigned int n=engine::captureProceduralBeds(ctx.gw,fixtureRegionX(),fixtureRegionZ(),beds_,PROCEDURAL_OBJECTS_MAX+1,&complete);
        if (!complete || n>PROCEDURAL_OBJECTS_MAX) return false;
        unsigned int generated=0;
        for (unsigned int i=0;i<n;++i)
            if (beds_[i].procedural && !beds_[i].replica) ++generated;
        if (!publicTownTarget_ && !generated) return false; // Legacy camp preparation is unchanged.
        if (publicTownTarget_ && !preparationBedChosen_) {
            for (unsigned int i=0;i<n;++i) {
                if (!beds_[i].procedural || beds_[i].replica ||
                    !procedural::validDescriptor(beds_[i].object) ||
                    !(beds_[i].object.stateFlags&PROC_COMPLETE) ||
                    (beds_[i].object.stateFlags&PROC_DISMANTLED)) continue;
                bool eligible=true;
                int costs[2]={0,0};
                for (unsigned int a=0;a<2;++a) {
                    bool freeSlot=false,couldOperate=false,power=false;
                    const unsigned int* who=a ? clientActor_ : actor_;
                    if (!nativeBedAccess(beds_[i].hand,who,&freeSlot,&couldOperate,&costs[a],&power)) {
                        fail(ctx,"prepare","native_candidate_policy_unreadable_no_save_issued"); return true;
                    }
                    // An outdoor negative cost can be a native free bed.
                    // Indoors negative means refusal; positive needs rental.
                    if (!freeSlot || !couldOperate || !power || costs[a]>0 ||
                        (costs[a]<0 && (beds_[i].object.flags&PROC_INSIDE))) eligible=false;
                }
                if (!eligible) continue;
                preparedBed_=beds_[i]; preparationBedChosen_=true;
                char line[512];
                _snprintf(line,sizeof(line)-1,
                    "SCENARIO OUTSIDE_PREP_CANDIDATE bed=%u.%u.%u.%u.%u cost0=%d cost1=%d inside=%d source=native t=%lu",
                    preparedBed_.hand[0],preparedBed_.hand[1],preparedBed_.hand[2],preparedBed_.hand[3],preparedBed_.hand[4],
                    costs[0],costs[1],(preparedBed_.object.flags&PROC_INSIDE)?1:0,ctx.elapsedMs);
                line[sizeof(line)-1]=0; logLine(line);
                break;
            }
            if (!preparationBedChosen_) {
                char line[256];
                _snprintf(line,sizeof(line)-1,"SCENARIO OUTSIDE_PREP_REJECT region=%d,%d generated=%u reason=no_available_no_charge_candidate t=%lu",
                    fixtureRegionX(),fixtureRegionZ(),generated,ctx.elapsedMs);
                line[sizeof(line)-1]=0; logLine(line);
                outsideRejectedRegions_.set(fixtureRegionX()*64+fixtureRegionZ());
                targetSelected_=staged_=false;
                return false; // No order issued; try another genuine native town.
            }
        }
        if (publicTownTarget_ && !prepareNativeBedUse(ctx)) return failed_;
        if (!createAttempted_ && fixtureFactoryReady(ctx.gw)) {
            createPlayerBed(ctx);
            if (createAttempted_ && !createdOk_) {
                fail(ctx,"prepare","native_witness_creation_failed_no_save_issued"); return true;
            }
            if (createdOk_) preparedAt_=ctx.elapsedMs;
            return false;
        }
        if (!createdOk_ || ctx.elapsedMs-preparedAt_<8000) return false;
        engine::ProceduralBedRead witness; memset(&witness,0,sizeof(witness));
        engine::DeedRead deed; memset(&deed,0,sizeof(deed));
        int rx=0,rz=0;
        bool found=false;
        for (unsigned int i=0;i<n;++i)
            if (memcmp(beds_[i].hand,created_.hand,sizeof(created_.hand))==0 &&
                !beds_[i].procedural && !beds_[i].replica) found=true;
        if (!found || !engine::readProceduralBedNative(ctx.gw,engine::resolveObjectByHand(created_.hand),&witness) ||
            witness.procedural || witness.replica || engine::proceduralBedOrigin(witness.hand)!=0 ||
            !procedural::sameNativeState(created_.object,witness.object) ||
            !engine::cellAt(ctx.gw,witness.object.x,witness.object.z,&rx,&rz) ||
            rx!=fixtureRegionX() || rz!=fixtureRegionZ() ||
            !engine::readDeedByHand(ctx.gw,witness.hand,&deed) || !deed.owned) {
            fail(ctx,"prepare","same_cell_protected_witness_changed_no_save_issued"); return true;
        }
        if (!freshPreparationSave()) {
            fail(ctx,"prepare","save_target_no_longer_fresh_no_save_issued"); return true;
        }
        if (publicTownTarget_ && !writePreparedBedDescriptor()) {
            fail(ctx,"prepare","fresh_native_bed_descriptor_write_failed_no_save_issued"); return true;
        }
        saveIssued_=engine::saveGameAs(preparationSave_);
        const ProceduralObject& o=witness.object; const unsigned int* h=witness.hand;
        char line[1024];
        _snprintf(line,sizeof(line)-1,"SCENARIO OUTSIDEPREP save='%s' issued=%d persisted=UNVERIFIED reload=NOT_PERFORMED region=%d,%d generated=%u hand=%u.%u.%u.%u.%u sid='%s' pos=%.9g,%.9g,%.9g yaw=%.9g rotation=%.9g,%.9g,%.9g,%.9g floor=%d flags=%u function=%u state=%u progress=%.9g owner='%s' town='%s' inside='%s' t=%lu",
            preparationSave_.c_str(),saveIssued_?1:0,fixtureRegionX(),fixtureRegionZ(),generated,
            h[0],h[1],h[2],h[3],h[4],o.sid,o.x,o.y,o.z,o.heading,
            o.rotationX,o.rotationY,o.rotationZ,o.rotationW,o.floor,(unsigned int)o.flags,
            o.buildingFunction,o.stateFlags,o.constructionProgress,o.ownerSid,o.townSid,o.insideSid,ctx.elapsedMs);
        line[sizeof(line)-1]=0; logLine(line);
        if (!saveIssued_) { fail(ctx,"prepare","native_save_request_rejected"); return true; }
        return false;
    }
    void captureBaseline(const ScenarioContext& ctx) {
        if (baselineCaptured_) return;
        bool complete=false;
        unsigned int n=engine::captureProceduralBeds(ctx.gw,fixtureRegionX(),fixtureRegionZ(),beds_,PROCEDURAL_OBJECTS_MAX+1,&complete);
        if (!complete || n>PROCEDURAL_OBJECTS_MAX) return;
        baseline_.clear();
        for (unsigned int i=0;i<n;++i)
            if (!beds_[i].procedural && !beds_[i].replica) baseline_.push_back(beds_[i]);
        // Retry an empty pre-arm census, rather than inventing a preservation witness.
        baselineCaptured_=!baseline_.empty();
    }
    void createPlayerBed(const ScenarioContext& ctx) {
        const Member& m=owned_[0]; float y=0;
        const float x=m.x+(preparation_?32.0f:12.0f),z=m.z+(preparation_?24.0f:8.0f);
        int rx=0,rz=0;
        if ((outside_ && (!engine::cellAt(ctx.gw,x,z,&rx,&rz) || rx!=fixtureRegionX() || rz!=fixtureRegionZ())) ||
            !engine::terrainHeightAt(x,z,&y)) return;
        createAttempted_=true;
        unsigned int h[5]={0,0,0,0,0};
        int rc=engine::placeBuildingAt(ctx.gw,"16845-nodes_otto1.mod",x,y,z,m.yaw,true,h);
        engine::DeedRead deed; memset(&deed,0,sizeof(deed));
        createdOk_=rc==1 && engine::writeDeedByHand(ctx.gw,h,1,"",&deed) && deed.owned &&
            engine::readProceduralBedNative(ctx.gw,engine::resolveObjectByHand(h),&created_) &&
            !created_.procedural && !created_.replica && engine::proceduralBedOrigin(h)==0 &&
            (created_.object.flags&PROC_OWNER) && (created_.object.stateFlags&PROC_COMPLETE);
        phase(ctx,preparation_?"prepare_witness_created":"player_created",createdOk_,createdOk_?"native_completed_player_owned":"native_place_ownership_or_provenance_failed");
    }
    bool moveOwned(const ScenarioContext& ctx,bool away) {
        const char* phaseName=away?"move_away":"move_return";
        Character* players[128]; unsigned int n=0;
        const char* rosterFailure=fixtureRoster(ctx,owned_,players,&n);
        if (rosterFailure) { phase(ctx,phaseName,false,rosterFailure); return false; }
        bool ok=true;
        for (unsigned int i=0;i<owned_.size();++i) {
            const Member& m=owned_[i];
            Character* c=engine::resolveCharByHand(m.hand[3],m.hand[4],m.hand[0],m.hand[1],m.hand[2]);
            float px=m.x,py=m.y,pz=m.z,ax=0,ay=0,az=0;
            bool applied=false;
            bool ready=c && engine::isPlayerSquad(ctx.gw,c);
            if (away) {
                px+=60000.0f;
                ready=ready && engine::terrainHeightAt(px,pz,&py);
            }
            engine::FurnitureRead furniture; memset(&furniture,0,sizeof(furniture));
            ready=ready && engine::readFurniture(c,&furniture) && furniture.valid;
            if (ready && furniture.kind)
                ready=engine::applyFurniture(ctx.gw,c,furniture.furn,furniture.kind,false);
            if (ready) applied=relocateFixturePlayer(c,px,py,pz);
            bool read=c && engine::readPos(c,&ax,&ay,&az);
            bool observed=read && procedural::detail::finite(ax) &&
                procedural::detail::finite(ay) && procedural::detail::finite(az) &&
                (ax-px)*(ax-px)+(ay-py)*(ay-py)+(az-pz)*(az-pz)<=25.0f;
            if (!ready || !applied || !observed) ok=false;
            char line[512];
            _snprintf(line,sizeof(line)-1,"SCENARIO LIFEMOVE role=%s away=%d hand=%u.%u.%u.%u.%u target=%.9g,%.9g,%.9g observed=%.9g,%.9g,%.9g read=%d applied=%d ok=%d t=%lu",
                ctx.isHost?"HOST":"JOIN",away?1:0,m.hand[0],m.hand[1],m.hand[2],m.hand[3],m.hand[4],
                px,py,pz,ax,ay,az,read?1:0,applied?1:0,observed && ready && applied?1:0,ctx.elapsedMs);
            line[sizeof(line)-1]=0; logLine(line);
        }
        // Re-read the WHOLE native set after the last relocation, not just each
        // actor immediately after its own call (which may affect other actors).
        Character* afterPlayers[128]; unsigned int afterCount=0;
        if (!fixturePlayers(ctx.gw,afterPlayers,&afterCount) || afterCount!=n) ok=false;
        for (unsigned int i=0;i<owned_.size();++i) {
            const Member& m=owned_[i]; unsigned int matches=0;
            for (unsigned int j=0;j<afterCount;++j) {
                unsigned int h[5];
                if (engine::readObjectHand(afterPlayers[j],h) &&
                    memcmp(h,m.hand,sizeof(h))==0) ++matches;
            }
            Character* c=engine::resolveCharByHand(m.hand[3],m.hand[4],m.hand[0],m.hand[1],m.hand[2]);
            float px=m.x+(away?60000.0f:0.0f),py=m.y,pz=m.z,ax=0,ay=0,az=0;
            bool target=!away || engine::terrainHeightAt(px,pz,&py);
            bool read=c && engine::readPos(c,&ax,&ay,&az);
            bool observed=matches==1 && target && read && procedural::detail::finite(ax) &&
                procedural::detail::finite(ay) && procedural::detail::finite(az) &&
                (ax-px)*(ax-px)+(ay-py)*(ay-py)+(az-pz)*(az-pz)<=25.0f;
            if (!observed) ok=false;
            char line[512];
            _snprintf(line,sizeof(line)-1,"SCENARIO LIFEMOVEVERIFY role=%s away=%d hand=%u.%u.%u.%u.%u target=%.9g,%.9g,%.9g observed=%.9g,%.9g,%.9g read=%d matches=%u ok=%d t=%lu",
                ctx.isHost?"HOST":"JOIN",away?1:0,m.hand[0],m.hand[1],m.hand[2],m.hand[3],m.hand[4],
                px,py,pz,ax,ay,az,read?1:0,matches,observed?1:0,ctx.elapsedMs);
            line[sizeof(line)-1]=0; logLine(line);
        }
        Character* lead=engine::resolveCharByHand(camera_[3],camera_[4],camera_[0],camera_[1],camera_[2]);
        if (!lead || !engine::cameraFocusOn(ctx.gw,lead)) ok=false;
        phase(ctx,phaseName,ok,ok?"complete_fixture_native_positions_observed":"fixture_native_relocation_or_observation_failed");
        return ok;
    }
    bool orderBed(const ScenarioContext& ctx,const ProceduralBedBinding& selected,const unsigned int participant[5]) {
        const bool sample=lifecycle_ && !preparation_ && ctx.elapsedMs>=220000;
        // Initial samples observe the unchanged order; they cannot gate it
        // or turn native command dispatch into accepted bed use.
        const bool initialSample=lifecycle_ && !preparation_ && ctx.isHost &&
            ctx.elapsedMs>=14000 && ctx.elapsedMs<45000;
        if (sample || initialSample) {
            nativeOrderIssued_=false;
            nativeOrderBed_=selected;
            memcpy(nativeOrderActor_,participant,sizeof(nativeOrderActor_));
            bool eligible=nativeOrderSample(ctx,initialSample?"initial_before":"before",false,initialSample);
            if (outside_ && sample && !eligible) return false;
        }
        if (outside_ && sample) {
            Character* c=engine::resolveCharByHand(participant[3],participant[4],
                participant[0],participant[1],participant[2]);
            RootObject* bed=engine::resolveObjectByHand(selected.hand);
            bool issued=c && bed && engine::orderWorkAt(c,bed,(int)USE_BED_ORDER);
            nativeOrderIssued_=issued;
            if (!nativeOrderSample(ctx,"after",issued)) return false;
            if (!issued) {
                fail(ctx,"order_attempt","native_use_bed_order_wrapper_rejected"); return false;
            }
            outsideOrderAt_=GetTickCount64(); outsideOrderPending_=true;
            engine::cameraFocusOn(ctx.gw,c);
            return true; // Issued only; bounded real readback must still follow.
        }
        Character* c=engine::resolveCharByHand(participant[3],participant[4],participant[0],participant[1],participant[2]);
        RootObject* bed=engine::resolveObjectByHand(selected.hand);
        bool ok=c && bed && engine::isPlayerSquad(ctx.gw,c) &&
            engine::orderWorkAt(c,bed,(int)USE_BED_ORDER);
        if (sample || initialSample) nativeOrderIssued_=ok;
        if (sample || initialSample) nativeOrderSample(ctx,initialSample?"initial_after":"after",ok,initialSample);
        if (ok && !regionDemand_) engine::cameraFocusOn(ctx.gw,c);
        return ok;
    }
    void observeInitialNativeTask(const ScenarioContext& ctx) {
#ifdef KENSHICOOP_HARNESS
        if (nativeTaskSamples_>=64 && !nativeTraceEnabled_) return;
#else
        if (nativeTaskSamples_>=64) return;
#endif
        if (!ctx.isHost || !lifecycle_ || preparation_ || !ordered_ || initialUse_ ||
            ctx.elapsedMs<14000 || ctx.elapsedMs>=45000) {
#ifdef KENSHICOOP_HARNESS
            if (nativeTraceEnabled_) nativeBedTraceClear(this);
#endif
            return;
        }
        ProceduralBedBinding current; memset(&current,0,sizeof(current));
        unsigned int canonical[5]={0,0,0,0,0},owner=0;
        bool safe=ctx.gameplayLive && ctx.pairedWorldReady &&
            ctx.worldToken==nativeOrderBed_.world && ctx.loadId==nativeOrderBed_.loadId &&
            ctx.queryProceduralBed && ctx.queryProceduralBed(nativeOrderBed_.hand,&current) &&
            current.ready && current.world==nativeOrderBed_.world &&
            current.loadId==nativeOrderBed_.loadId && current.epoch==nativeOrderBed_.epoch &&
            current.id==nativeOrderBed_.id && current.regionX==nativeOrderBed_.regionX &&
            current.regionZ==nativeOrderBed_.regionZ &&
            memcmp(current.hand,nativeOrderBed_.hand,sizeof(current.hand))==0 &&
            ctx.queryClaimedActor && ctx.queryClaimedActor(nativeOrderActor_,&owner,canonical) &&
            owner==ctx.localId && memcmp(canonical,nativeOrderCanonical_,sizeof(canonical))==0;
        Character* c=safe?engine::resolveCharByHand(nativeOrderActor_[3],nativeOrderActor_[4],
            nativeOrderActor_[0],nativeOrderActor_[1],nativeOrderActor_[2]):0;
        unsigned int actual[5]={0,0,0,0,0};
        NativeBedTaskRead now; memset(&now,0,sizeof(now));
        bool read=c && engine::isPlayerSquad(ctx.gw,c) && engine::readObjectHand(c,actual) &&
            memcmp(actual,nativeOrderActor_,sizeof(actual))==0 &&
            nativeBedTaskState(c,&now,nativeFirstOrderReader());
#ifdef KENSHICOOP_HARNESS
        // Cheap current-scope checks revoke immediately; the quiet 500-ms
        // refresh below repeats nativeOrderSample's full validation.
        if (nativeTraceEnabled_ && (!outside_ || !safe || !read)) nativeBedTraceClear(this);
        if (nativeTraceEnabled_ && outside_ && safe && read && ctx.elapsedMs>=nativeTraceRefreshAt_)
            nativeOrderSample(ctx,"initial_trace_refresh",false,true,true);
#endif
        if (nativeTaskSamples_>=64) return;
        if (nativeTaskHave_ && read==nativeTaskRead_ &&
            memcmp(&now,&nativeTaskPrevious_,sizeof(now))==0) return;
        nativeTaskHave_=true; nativeTaskRead_=read; nativeTaskPrevious_=now; ++nativeTaskSamples_;
        char line[768];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO PROCTASK role=HOST t=%lu sampleMs=%I64u sample=%u read=%d safe=%d "
            "world=%I64u load=%u region=%d,%d epoch=%u id=%I64u actor=%u.%u.%u.%u.%u "
            "action=%d order=%d orderSubject=%u.%u.%u.%u.%u completed=%d impossible=%d jobs=%d idle=%d requirements=%d results=%d",
            ctx.elapsedMs,GetTickCount64(),nativeTaskSamples_,read?1:0,safe?1:0,
            nativeOrderBed_.world,nativeOrderBed_.loadId,nativeOrderBed_.regionX,nativeOrderBed_.regionZ,
            nativeOrderBed_.epoch,nativeOrderBed_.id,nativeOrderActor_[0],nativeOrderActor_[1],
            nativeOrderActor_[2],nativeOrderActor_[3],nativeOrderActor_[4],now.action,now.order,
            now.subject[0],now.subject[1],now.subject[2],now.subject[3],now.subject[4],
            now.completed,now.impossible,now.jobs,now.idle,now.requirements,now.results);
        line[sizeof(line)-1]=0; logLine(line);
        if (read) for (int kind=0;kind<2;++kind) {
            const int count=kind?now.results:now.requirements;
            for (int i=0;i<count;++i) {
                const int* condition=kind?now.result[i]:now.requirement[i];
                _snprintf(line,sizeof(line)-1,
                    "SCENARIO PROCTASKCOND role=HOST t=%lu sample=%u kind=%s index=%d state=%d desired=%d progression=%d evaluated=0",
                    ctx.elapsedMs,nativeTaskSamples_,kind?"result":"requirement",i,
                    condition[0],condition[1],condition[2]);
                line[sizeof(line)-1]=0; logLine(line);
            }
        }
        nativeOrderSample(ctx,"initial_task_transition",true,true);
    }
    // Harness diagnostic only: orderWorkAt returning normally means issued,
    // not accepted or in use. Outside retains its eligibility/deadline checks;
    // Hub samples never change native orders, lifecycle timing or pass/fail.
    bool nativeOrderSample(const ScenarioContext& ctx,const char* phaseName,bool issued,
                           bool observationOnly=false,bool scopeOnly=false) {
        if (!scopeOnly) nativeOrderSampleAt_=ctx.elapsedMs;
        ProceduralBedBinding current; memset(&current,0,sizeof(current));
        bool safe=ctx.gameplayLive && ctx.pairedWorldReady &&
            (outside_ || (ctx.gw && ctx.pairedSessionReady)) && ctx.worldToken==nativeOrderBed_.world &&
            ctx.loadId==nativeOrderBed_.loadId && ctx.queryProceduralBed &&
            ctx.queryProceduralBed(nativeOrderBed_.hand,&current) && current.ready &&
            current.world==nativeOrderBed_.world && current.loadId==nativeOrderBed_.loadId &&
            current.epoch==nativeOrderBed_.epoch && current.id==nativeOrderBed_.id &&
            current.regionX==fixtureRegionX() && current.regionZ==fixtureRegionZ() &&
            memcmp(current.hand,nativeOrderBed_.hand,sizeof(current.hand))==0;
        unsigned int canonical[5]={0,0,0,0,0}; u32 owner=0;
        bool claimRead=safe && ctx.queryClaimedActor &&
            ctx.queryClaimedActor(nativeOrderActor_,&owner,canonical);
        bool claimed=claimRead && owner==ctx.localId;
        bool before=strcmp(phaseName,"before")==0 || strcmp(phaseName,"initial_before")==0;
        if (claimed && before) memcpy(nativeOrderCanonical_,canonical,sizeof(canonical));
        claimed=claimed && memcmp(canonical,nativeOrderCanonical_,sizeof(canonical))==0;
        Character* c=claimed?engine::resolveCharByHand(nativeOrderActor_[3],nativeOrderActor_[4],
            nativeOrderActor_[0],nativeOrderActor_[1],nativeOrderActor_[2]):0;
        unsigned int actual[5]={0,0,0,0,0},occupant[5]={0,0,0,0,0},subject[5]={0,0,0,0,0};
        bool actor=c && engine::isPlayerSquad(ctx.gw,c) && engine::readObjectHand(c,actual) &&
            memcmp(actual,nativeOrderActor_,sizeof(actual))==0;
        engine::MedicalRead medical; memset(&medical,0,sizeof(medical));
        engine::FurnitureRead furniture; memset(&furniture,0,sizeof(furniture));
        bool med=actor && engine::readMedical(c,&medical) && medical.valid;
        bool furn=actor && engine::readFurniture(c,&furniture) && furniture.valid;
        unsigned short body=actor?engine::readBodyState(c):0;
        int task=actor?engine::readTaskKey(c):-1;
        ObjectHand taskSubject;
        bool hasSubject=actor && engine::readTaskSubject(c,taskSubject);
        if (hasSubject) taskSubject.toObjOrder(subject);
        float x=0,y=0,z=0;
        bool position=actor && engine::readPos(c,&x,&y,&z) &&
            procedural::detail::finite(x) && procedural::detail::finite(y) && procedural::detail::finite(z);
        engine::ProceduralBedRead native; memset(&native,0,sizeof(native));
        RootObject* nativeFixture=actor?engine::resolveObjectByHand(current.hand):0;
        bool bed=actor && engine::readProceduralBedNative(ctx.gw,nativeFixture,&native) &&
            memcmp(native.hand,current.hand,sizeof(current.hand))==0;
        bool descriptor=false;
        for (unsigned int i=0;bed && i<objects_.size();++i)
            if (objects_[i].id==current.id && procedural::sameObject(objects_[i],native.object)) {
                descriptor=true; break;
            }
        bool occupied=bed && nativeOccupant(current.hand,occupant);
        bool freeSlot=false,couldOperate=false;
        bool access=bed && descriptor && nativeBedAccess(current.hand,nativeOrderActor_,&freeSlot,&couldOperate);
        bool other=occupied && (occupant[3] || occupant[4]) &&
            memcmp(occupant,nativeOrderActor_,sizeof(occupant))!=0;
        const char* reason="eligible_native_readback";
        if (!safe) reason="current_native_bed_scope_missing_or_changed";
        else if (!claimed) reason="claimed_actor_owner_or_full_canonical_changed";
        else if (!actor || !position || task<0) reason="native_actor_identity_pose_or_task_unreadable";
        else if (!med) reason="native_medical_unreadable";
        else if (medical.dead) reason="native_actor_dead";
        else if (medical.unconscious) reason="native_actor_unconscious";
        else if (!furn) reason="native_furniture_unreadable";
        else if (bodyIsCarried(body)) reason="native_actor_carried";
        else if (furniture.kind==2 || furniture.kind==3 || bodyChained(body)) reason="native_actor_captive";
        else if (bodyDownNotCrawling(body) && furniture.kind!=1) reason="native_actor_down_not_crawling";
        else if (!bed || !descriptor) reason="current_native_bed_descriptor_missing_or_changed";
        else if (!occupied) reason="native_bed_occupant_unreadable";
        else if (other) reason="native_bed_occupied_by_different_full_actor";
        bool eligible=strcmp(reason,"eligible_native_readback")==0;
#ifdef KENSHICOOP_HARNESS
        if (nativeTraceEnabled_ && observationOnly) {
            nativeTraceRefreshAt_=ctx.elapsedMs+500;
            if (!failed_ && !initialUse_ && ctx.isHost && ctx.elapsedMs>=14000 && ctx.elapsedMs<45000 &&
                eligible && current.id==nativeOrderBed_.id && current.regionX==nativeOrderBed_.regionX &&
                current.regionZ==nativeOrderBed_.regionZ)
                nativeBedTracePublish(this,ctx,current,nativeOrderActor_,canonical,c,nativeFixture);
            else nativeBedTraceClear(this);
        }
#endif
        // Quiet refresh shares all native validation but emits no extra evidence
        // or lifecycle outcome and never changes the original sampling cadence.
        if (scopeOnly) return eligible;
        const char* moveHint="unavailable_scope_binding_or_actor_claim";
        if (actor && bed && descriptor) {
#ifdef KENSHICOOP_NET_DIAG
            moveHint="posemotion";
#else
            moveHint="unavailable_net_diag_disabled";
#endif
        }
        char line[2048];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO PROCORDER role=%s phase=%s t=%lu sampleMs=%I64u world=%I64u load=%u "
            "region=%d,%d epoch=%u id=%I64u safe=%d actor=%u.%u.%u.%u.%u "
            "canonical=%u.%u.%u.%u.%u owner=%u claimed=%d resolved=%d claimRead=%d localId=%u "
            "actual=%u.%u.%u.%u.%u "
            "body=%u prone=%u med=%d dead=%d unconscious=%d blood=%.9g "
            "task=%d subject=%u.%u.%u.%u.%u subjectRead=%d furniture=%d furn=%u.%u.%u.%u.%u "
            "target=%u.%u.%u.%u.%u native=%d descriptor=%d occupantRead=%d "
            "occupant=%u.%u.%u.%u.%u actorPos=%.9g,%.9g,%.9g bedPos=%.9g,%.9g,%.9g "
            "positionRead=%d nativeAccessRead=%d freeSlot=%d couldOperate=%d issued=%d eligible=%d reason=%s outside=%d moveHint=%s "
            "chosenWorld=%I64u chosenLoad=%u chosenRegion=%d,%d chosenEpoch=%u chosenId=%I64u",
            ctx.isHost?"HOST":"JOIN",phaseName,ctx.elapsedMs,GetTickCount64(),ctx.worldToken,ctx.loadId,
            current.regionX,current.regionZ,current.epoch,current.id,safe?1:0,
            nativeOrderActor_[0],nativeOrderActor_[1],nativeOrderActor_[2],nativeOrderActor_[3],nativeOrderActor_[4],
            canonical[0],canonical[1],canonical[2],canonical[3],canonical[4],owner,claimed?1:0,actor?1:0,
            claimRead?1:0,ctx.localId,actual[0],actual[1],actual[2],actual[3],actual[4],
            (unsigned int)body,(unsigned int)bodyProne(body),med?1:0,medical.dead?1:0,
            medical.unconscious?1:0,medical.blood,task,subject[0],subject[1],subject[2],subject[3],subject[4],hasSubject?1:0,
            furn?furniture.kind:-1,furniture.furn[0],furniture.furn[1],furniture.furn[2],furniture.furn[3],furniture.furn[4],
            nativeOrderBed_.hand[0],nativeOrderBed_.hand[1],nativeOrderBed_.hand[2],nativeOrderBed_.hand[3],nativeOrderBed_.hand[4],
            bed?1:0,descriptor?1:0,occupied?1:0,occupant[0],occupant[1],occupant[2],occupant[3],occupant[4],
            x,y,z,native.object.x,native.object.y,native.object.z,position?1:0,access?1:0,freeSlot?1:0,couldOperate?1:0,issued?1:0,eligible?1:0,reason,
            outside_?1:0,moveHint,nativeOrderBed_.world,nativeOrderBed_.loadId,nativeOrderBed_.regionX,
            nativeOrderBed_.regionZ,nativeOrderBed_.epoch,nativeOrderBed_.id);
        line[sizeof(line)-1]=0; logLine(line);
        NativeBedPlanRead plan; memset(&plan,0,sizeof(plan));
        bool planRead=actor && bed && descriptor && nativeBedPlan(c,&plan);
        // Only sanitize the owned copy. The native cache is not a failed-
        // requirement verdict and may describe an earlier planning attempt.
        for (unsigned int i=0;i<plan.copied;++i) {
            const unsigned char ch=(unsigned char)plan.reason[i];
            if (ch<32 || ch==127 || ch=='\'' || ch=='\\') plan.reason[i]=' ';
        }
        _snprintf(line,sizeof(line)-1,
            "SCENARIO PROCNATIVEPLAN role=%s phase=%s t=%lu sampleMs=%I64u read=%d "
            "world=%I64u load=%u region=%d,%d epoch=%u id=%I64u actor=%u.%u.%u.%u.%u "
            "target=%u.%u.%u.%u.%u destinationIndoor=%u.%u.%u.%u.%u destinationWalls=%d "
            "cachedGoalLength=%I64u copied=%u truncated=%d cachedGoal='%s' cached=1 evaluated=0",
            ctx.isHost?"HOST":"JOIN",phaseName,ctx.elapsedMs,GetTickCount64(),planRead?1:0,
            current.world,current.loadId,current.regionX,current.regionZ,current.epoch,current.id,
            nativeOrderActor_[0],nativeOrderActor_[1],nativeOrderActor_[2],nativeOrderActor_[3],nativeOrderActor_[4],
            nativeOrderBed_.hand[0],nativeOrderBed_.hand[1],nativeOrderBed_.hand[2],nativeOrderBed_.hand[3],nativeOrderBed_.hand[4],
            plan.indoor[0],plan.indoor[1],plan.indoor[2],plan.indoor[3],plan.indoor[4],plan.walls,
            plan.length,plan.copied,plan.length>plan.copied?1:0,plan.reason);
        line[sizeof(line)-1]=0; logLine(line);
#ifdef KENSHICOOP_NET_DIAG
        if (actor && bed && descriptor) {
            // Local diagnostic values only, not a received packet or queued-order
            // verdict. Reuse the verified destination/pathDestination reader.
            EntityState nativeSample={};
            nativeSample.hType=canonical[0]; nativeSample.hContainer=canonical[1];
            nativeSample.hContainerSerial=canonical[2]; nativeSample.hIndex=canonical[3]; nativeSample.hSerial=canonical[4];
            nativeSample.rawTask=(u16)(task<0?TASK_NONE:task); nativeSample.task=nativeSample.rawTask;
            nativeSample.sType=subject[0]; nativeSample.sContainer=subject[1];
            nativeSample.sContainerSerial=subject[2]; nativeSample.sIndex=subject[3]; nativeSample.sSerial=subject[4];
            char side[96];
            _snprintf(side,sizeof(side)-1,"PROCORDER_NATIVE_%s_%s_t%lu",ctx.isHost?"HOST":"JOIN",phaseName,ctx.elapsedMs);
            side[sizeof(side)-1]=0;
            engine::logPoseObservation(side,nativeSample,c);
        }
#endif
        if (outside_ && !eligible && !observationOnly) fail(ctx,"native_order_fixture",reason);
        return eligible;
    }
    bool releaseHostBed(const ScenarioContext& ctx) {
        if (owned_.empty() || memcmp(owned_[0].hand,actor_,sizeof(actor_))!=0) return false;
        Character* c=engine::resolveCharByHand(actor_[3],actor_[4],actor_[0],actor_[1],actor_[2]);
        engine::FurnitureRead furniture; memset(&furniture,0,sizeof(furniture));
        if (!c || !engine::isPlayerSquad(ctx.gw,c) || !engine::readFurniture(c,&furniture) || !furniture.valid) return false;
        if (furniture.kind && !engine::applyFurniture(ctx.gw,c,furniture.furn,furniture.kind,false)) return false;
        engine::clearGoals(c); engine::endAction(c);
        return engine::orderMoveTo(c,owned_[0].x,owned_[0].y,owned_[0].z);
    }
    bool pickHubBed(const ScenarioContext& ctx, ProceduralBedBinding* out,bool exact=false) {
        // Select real native furniture in the scenario's loaded cell.
        bool complete=false;
        unsigned int n=engine::captureProceduralBeds(ctx.gw,fixtureRegionX(),fixtureRegionZ(),beds_,PROCEDURAL_OBJECTS_MAX+1,&complete);
        if (!complete || n>PROCEDURAL_OBJECTS_MAX || !ctx.queryProceduralBed || (exact && !selectedId_)) return false;
        if (preparedBedInputRequested_ && !preparedBedInputReady_) return false;
        if (preparedBedInputReady_) {
            unsigned int matches=0;
            for (unsigned int i=0;i<n;++i)
                if ((beds_[i].procedural || beds_[i].replica || beds_[i].saved) &&
                    procedural::sameNativeState(beds_[i].object,preparedBed_.object)) ++matches;
            if (matches!=1) return false; // Never guess among missing/duplicate targets.
        }
        bool found=false;
        for (unsigned int i=0;i<n;++i) {
            if (!beds_[i].procedural && !beds_[i].replica && !beds_[i].saved) continue;
            if (preparedBedInputReady_ && !procedural::sameNativeState(beds_[i].object,preparedBed_.object)) continue;
            ProceduralBedBinding binding; memset(&binding,0,sizeof(binding));
            if (!ctx.queryProceduralBed(beds_[i].hand,&binding) || !binding.ready ||
                !binding.world || !binding.loadId || !binding.epoch || !binding.id ||
                binding.world!=ctx.worldToken || binding.loadId!=ctx.loadId ||
                binding.regionX!=fixtureRegionX() || binding.regionZ!=fixtureRegionZ()) continue;
            if (lifecycle_ && selectedId_ && binding.id==selectedId_) { *out=binding; return true; }
            if (!exact && (!found || binding.id<out->id)) { *out=binding; found=true; }
        }
        return found;
    }
    bool logCensus(const ScenarioContext& ctx) {
        const bool ok=logProceduralCensus(ctx,fixtureRegionX(),fixtureRegionZ(),census_,scope_,
            registryComplete_,hubLoaded_,preservedNow_,objects_,regions_,beds_);
        if (ok && hubLoaded_ && lifecycle_) checkLogicalContinuity(ctx);
        return ok;
    }
    bool logUse(const ScenarioContext& ctx,const unsigned int participant[5],bool probeOnly=false) {
        if (!haveActor_ || !participant[0]) return false;
        Character* c=engine::resolveCharByHand(participant[3],participant[4],participant[0],participant[1],participant[2]);
        engine::FurnitureRead furniture; memset(&furniture,0,sizeof(furniture));
        bool read=c && engine::readFurniture(c,&furniture) && furniture.valid;
        ProceduralBedBinding binding; memset(&binding,0,sizeof(binding));
        bool mapped=read && furniture.kind==1 && ctx.queryProceduralBed && ctx.queryProceduralBed(furniture.furn,&binding) && binding.ready;
        unsigned int occupant[5]={0,0,0,0,0};
        bool occupied=mapped && nativeOccupant(furniture.furn,occupant) && memcmp(participant,occupant,sizeof(actor_))==0;
        int pose=c ? engine::readTaskKey(c) : -1;
        float ax=0,ay=0,az=0;
        engine::ProceduralBedRead native; memset(&native,0,sizeof(native));
        bool positions=c && engine::readPos(c,&ax,&ay,&az) && mapped &&
            engine::readProceduralBedNative(ctx.gw,engine::resolveObjectByHand(furniture.furn),&native);
        bool good=occupied && engine::taskIsBedPose(pose) && positions &&
            procedural::detail::finite(ax) && procedural::detail::finite(ay) && procedural::detail::finite(az) &&
            fabs(ax-native.object.x)<=0.01f && fabs(ay-native.object.y)<=0.01f && fabs(az-native.object.z)<=0.01f;
        if (preparedBedInputRequested_)
            good=good && preparedBedInputReady_ && procedural::sameNativeState(native.object,preparedBed_.object);
        // Pin a successfully dispatched LOCAL attempt, not a remote actor's
        // observation (HOST later observes JOIN; JOIN initially observes HOST).
        if (good && preparedBedInputReady_ && nativeOrderIssued_ &&
            memcmp(participant,nativeOrderActor_,sizeof(nativeOrderActor_))==0)
            good=binding.world==nativeOrderBed_.world && binding.loadId==nativeOrderBed_.loadId &&
                binding.epoch==nativeOrderBed_.epoch && binding.id==nativeOrderBed_.id &&
                binding.regionX==nativeOrderBed_.regionX && binding.regionZ==nativeOrderBed_.regionZ &&
                memcmp(binding.hand,nativeOrderBed_.hand,sizeof(binding.hand))==0;
        if ((lifecycle_ || regionDemand_) && good) {
            bool current=censusOk_ && hubLoaded_ && binding.world==scope_.world &&
                binding.loadId==scope_.loadId && binding.epoch==scope_.epoch;
            bool descriptor=false;
            for (unsigned int i=0;i<objects_.size();++i)
                if (objects_[i].id==binding.id && procedural::sameObject(objects_[i],native.object)) {
                    descriptor=true; break;
                }
            current=current && descriptor;
            if (probeOnly)
                return current && binding.id && (!selectedId_ || binding.id==selectedId_);
            if (current && !selectedId_ && ctx.elapsedMs<45000) selectedId_=binding.id;
            // A regenerated layout may retire the initial bed. Latch the HOST's
            // first actual post-reconnect bed once; the JOIN must then use it.
            if (current && !ctx.isHost && reconnected_ && ctx.elapsedMs>=220000 && !postOrdered_) {
                selectedId_=binding.id; postOrdered_=true;
            }
            good=current && selectedId_ && binding.id==selectedId_;
            if (outside_ && outsideOrderPending_ && good &&
                memcmp(participant,nativeOrderActor_,sizeof(nativeOrderActor_))==0 &&
                binding.world==nativeOrderBed_.world && binding.loadId==nativeOrderBed_.loadId &&
                binding.epoch==nativeOrderBed_.epoch && binding.id==nativeOrderBed_.id &&
                memcmp(binding.hand,nativeOrderBed_.hand,sizeof(binding.hand))==0) {
                outsideOrderPending_=false;
                phase(ctx,"native_order_observed",true,"actual_same_bed_actor_occupant_pose_and_position");
            }
        }
        if (probeOnly) return false;
        if (good) {
            observed_=true;
            if (!regionDemand_ && (!lifecycle_ || ctx.elapsedMs<60000 || ctx.elapsedMs>=120000))
                engine::cameraFocusOn(ctx.gw,c);
        }
        char line[768];
        _snprintf(line,sizeof(line)-1,"SCENARIO PROCBEDUSE role=%s world=%I64u load=%u census=%I64u region=%d,%d epoch=%u id=%I64u actor=%u.%u.%u.%u.%u actorPos=%.9g,%.9g,%.9g bedPos=%.9g,%.9g,%.9g inBed=%d pose=%d occupant=%u.%u.%u.%u.%u ok=%d t=%lu",
            ctx.isHost?"HOST":"JOIN",binding.world,binding.loadId,census_,binding.regionX,binding.regionZ,binding.epoch,binding.id,
            participant[0],participant[1],participant[2],participant[3],participant[4],ax,ay,az,native.object.x,native.object.y,native.object.z,
            read && furniture.kind==1?1:0,pose,occupant[0],occupant[1],occupant[2],occupant[3],occupant[4],good?1:0,ctx.elapsedMs);
        line[sizeof(line)-1]=0; logLine(line);
        return good;
    }
    void checkLogicalContinuity(const ScenarioContext& ctx) {
        if (!world_) world_=scope_.world;
        else if (world_!=scope_.world) {
            if (!failed_) fail(ctx,"scope","host_world_token_changed");
            return;
        }
        if (lastEpoch_) {
            bool changed=previous_.size()!=objects_.size();
            for (unsigned int i=0;i<previous_.size();++i) {
                bool found=false;
                for (unsigned int j=0;j<objects_.size();++j) {
                    if (!procedural::sameObject(previous_[i],objects_[j])) continue;
                    found=true;
                    if (previous_[i].id!=objects_[j].id && !failed_)
                        fail(ctx,"identity","unchanged_descriptor_changed_logical_id");
                    break;
                }
                if (!found) changed=true;
            }
            if ((scope_.epoch<lastEpoch_ || (changed && scope_.epoch<=lastEpoch_)) && !failed_)
                fail(ctx,"identity","changed_layout_without_newer_epoch");
        }
        previous_=objects_;
        lastEpoch_=scope_.epoch;
    }
    bool preserved(const ScenarioContext& ctx) {
        if (!baselineCaptured_ || baseline_.empty() || preservedNow_.empty()) return false;
        for (unsigned int i=0;i<baseline_.size();++i) {
            bool found=false;
            for (unsigned int j=0;j<preservedNow_.size();++j)
                if (memcmp(baseline_[i].hand,preservedNow_[j].hand,sizeof(baseline_[i].hand))==0 &&
                    procedural::sameNativeState(baseline_[i].object,preservedNow_[j].object)) { found=true; break; }
            if (!found) return false;
        }
        if (ctx.isHost) {
            if (!createdOk_) return false;
            bool found=false;
            for (unsigned int j=0;j<preservedNow_.size();++j)
                if (memcmp(created_.hand,preservedNow_[j].hand,sizeof(created_.hand))==0 &&
                    procedural::sameNativeState(created_.object,preservedNow_[j].object) &&
                    engine::proceduralBedOrigin(preservedNow_[j].hand)==0) { found=true; break; }
            if (!found) return false;
            engine::DeedRead deed; memset(&deed,0,sizeof(deed));
            if (!engine::readDeedByHand(ctx.gw,created_.hand,&deed) || !deed.owned) return false;
        }
        return true;
    }
    void observeLifecycle(const ScenarioContext& ctx,bool usingBed) {
        // Armed wall-clock phases: sleep 14..45 s; away 60..120 s;
        // reload 120..180 s; reconnect 180..220 s; host sleep then release;
        // JOIN's own native order at 270 s uses the same bed; final 340 s.
        if (ctx.elapsedMs>=14000 && ctx.elapsedMs<45000 && usingBed) initialUse_=true;
        if (ctx.elapsedMs>=45000 && !initialChecked_) {
            initialChecked_=true;
            if (!initialUse_) fail(ctx,"initial_use","native_sleep_not_observed_14_to_45s");
        }
        if (ctx.elapsedMs>=60000 && ctx.elapsedMs<120000 && !unloaded_ &&
            movedAll_ && registryComplete_ && !hubLoaded_ && censusOk_) {
            unloaded_=true; phase(ctx,"unloaded",true,"complete_native_registry_excludes_fixture_cell");
        }
        if (ctx.elapsedMs>=120000 && !unloadChecked_) {
            unloadChecked_=true;
            if (!unloaded_) fail(ctx,"unloaded","fixture_cell_absence_not_observed_during_away_dwell");
        }
        if (ctx.elapsedMs>=120000 && ctx.elapsedMs<180000 && !reloaded_ && unloaded_ &&
            returnedAll_ && censusOk_ && hubLoaded_ && scope_.ready && scope_.world==world_) {
            reloaded_=true; oldLoad_=scope_.loadId;
            phase(ctx,"reloaded",true,"complete_native_census_and_region_ready");
            if (!preserved(ctx)) fail(ctx,"reload_preservation","native_hand_descriptor_or_player_provenance_changed");
        }
        if (ctx.elapsedMs>=180000 && !reloadChecked_) {
            reloadChecked_=true;
            if (!reloaded_) fail(ctx,"reloaded","native_reload_reconciliation_not_observed");
        }
        if (ctx.elapsedMs>=180000 && !reconnected_ && reloaded_ && censusOk_ && hubLoaded_ &&
            scope_.ready && scope_.world==world_ && oldLoad_ && scope_.loadId && scope_.loadId!=oldLoad_ &&
            (ctx.isHost || reconnectAttempted_)) {
            reconnected_=true; phase(ctx,"reconnected",true,"new_native_load_same_host_world");
        }
        if (ctx.elapsedMs>=220000 && !reconnectChecked_) {
            reconnectChecked_=true;
            if (!reconnected_) fail(ctx,"reconnected","new_ready_native_load_scope_not_observed");
        }
        if (ctx.elapsedMs>=220000 && ctx.elapsedMs<265000 && reconnected_ && usingBed && !hostUse_) {
            hostUse_=true; phase(ctx,"host_use",true,"native_host_player_occupied_current_bed");
        }
        if (ctx.elapsedMs>=340000) {
            finalPreserved_=reconnected_ && censusOk_ && hubLoaded_ && scope_.ready && preserved(ctx);
            if (!finalPreserved_) fail(ctx,"preserved","final_native_hand_descriptor_or_player_provenance_failed");
            else phase(ctx,"preserved",true,"baseline_full_native_hands_and_descriptors_unchanged");
            finalUse_=finalPreserved_ && hostUse_ && usingBed && (ctx.isHost?hostReleased_:clientOrdered_);
            if (!finalUse_) fail(ctx,"post_reconnect_use","final_current_census_native_same_bed_sleep_missing");
            else phase(ctx,"post_reconnect_use",true,"current_native_actor_occupant_pose_and_same_logical_bed");
        }
    }
    struct RegionDemandProbe {
        u64 world,sampleAt,rowsAt,releasedAt;
        u32 load,baselineCount,nativeCount,refreshCalls,targetEpoch;
        i32 x,z;
        bool sampled,baseline,chosen,loaded,ready,held,released,expired,armed,expanded;
        bool targetLoaded,targetReady,callCompleted,registryComplete;
    };
    void regionDemandLine(const ScenarioContext& ctx,const char* phaseName,
                          size_t count,bool complete,int loaded,bool ready) {
        char line[768];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO REGION_DEMAND role=%s phase=%s world=%I64u load=%u target=%d,%d region=%d,%d "
            "baselineCount=%u baselineTarget=%d nativeCount=%u registryComplete=%d complete=%d contains=%d "
            "targetLoaded=%d targetReady=%d epoch=%u seenLoaded=%d seenReady=%d held=%d released=%d nativeExpired=%d expanded=%d "
            "refreshCalls=%u callCompleted=%d nativeLive=%d hostLoadNativeLive=%d pairedSession=%d pairedWorld=%d paired=%d "
            "sampleMs=%I64u releasedMs=%I64u t=%lu source=native",
            ctx.isHost?"HOST":"JOIN",phaseName,demand_.world,demand_.load,demand_.x,demand_.z,demand_.x,demand_.z,
            demand_.baselineCount,demand_.chosen?0:-1,(unsigned int)count,complete?1:0,complete?1:0,loaded,
            loaded,ready?1:0,demand_.targetEpoch,demand_.loaded?1:0,demand_.ready?1:0,
            demand_.held?1:0,demand_.released?1:0,demand_.expired?1:0,demand_.expanded?1:0,
            demand_.refreshCalls,demand_.callCompleted?1:0,ctx.gameplayLive?1:0,ctx.hostLoadNativeLive?1:0,
            ctx.pairedSessionReady?1:0,ctx.pairedWorldReady?1:0,ctx.pairedWorldReady?1:0,
            demand_.sampleAt,demand_.releasedAt,ctx.elapsedMs);
        line[sizeof(line)-1]=0; logLine(line);
    }
    void regionDemandMember(const ScenarioContext& ctx,const char* phaseName,
                            i32 x,i32 z,bool present,bool complete) {
        ProceduralBedBinding binding; memset(&binding,0,sizeof(binding));
        const bool scoped=ctx.queryProceduralRegion && ctx.queryProceduralRegion(x,z,&binding) &&
            binding.world==ctx.worldToken && binding.loadId==ctx.loadId;
        char line[512];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO REGION_DEMAND role=%s phase=%s world=%I64u load=%u region=%d,%d "
            "nativeMember=%d nativeComplete=%d baselineMember=%d nativeCount=%u registryComplete=%d "
            "regionScoped=%d regionReady=%d epoch=%u pairedWorld=%d sampleMs=%I64u t=%lu source=native",
            ctx.isHost?"HOST":"JOIN",phaseName,demand_.world,demand_.load,x,z,present?1:0,complete?1:0,
            demandBaseline_.test(x*64+z)?1:0,demand_.nativeCount,demand_.registryComplete?1:0,
            scoped?1:0,scoped && binding.ready?1:0,scoped?binding.epoch:0,
            ctx.pairedWorldReady?1:0,demand_.sampleAt,ctx.elapsedMs);
        line[sizeof(line)-1]=0; logLine(line);
    }
    void prepareRegionDemand(const ScenarioContext& ctx,bool runtime) {
        // No native pointers survive ticks. A host-issued load/world change
        // discards every membership/target witness before another native access.
        if (demand_.world!=ctx.worldToken || demand_.load!=ctx.loadId) {
            const bool armed=demand_.armed;
            memset(&demand_,0,sizeof(demand_)); demand_.x=demand_.z=-1;
            demand_.world=ctx.worldToken; demand_.load=ctx.loadId;
            demandBaseline_.reset(); demandNative_.reset();
            if (armed) failed_=true;
            regionDemandLine(ctx,"scope_reset",0,false,-1,false);
        }
        const u64 now=GetTickCount64();
        if (demand_.sampled && now-demand_.sampleAt<1000) return;
        demand_.sampled=true; demand_.sampleAt=now;
        demand_.callCompleted=false; demand_.targetLoaded=false; demand_.targetReady=false;
        demand_.targetEpoch=0; demand_.nativeCount=0; demand_.registryComplete=false;
        if (failed_ || !ctx.gw || !ctx.gameplayLive || !ctx.worldToken || !ctx.loadId) {
            regionDemandLine(ctx,"unavailable",0,false,-1,false); return;
        }
        // Current native host-load completion is distinct from region readiness.
        // Never gate injection on pairedSessionReady or pairedWorldReady, and
        // never carry a completed-load latch across an unsafe native tick.
        if (!ctx.isHost && !ctx.hostLoadNativeLive) {
            regionDemandLine(ctx,"await_host_load_scope",0,false,-1,false); return;
        }
        bool all=false;
        unsigned int n=engine::enumerateProceduralRegions(ctx.gw,regions_,PROCEDURAL_OBJECTS_MAX+1,&all);
        bool complete=all && n>0 && n<=PROCEDURAL_OBJECTS_MAX;
        if (n>PROCEDURAL_OBJECTS_MAX+1) n=PROCEDURAL_OBJECTS_MAX+1;
        std::bitset<64*64> native;
        for (unsigned int i=0;i<n;++i) {
            const engine::ProceduralRegionRead& r=regions_[i];
            if (r.x<0 || r.x>=64 || r.z<0 || r.z>=64) { complete=false; continue; }
            if (native.test(r.x*64+r.z) || !r.complete) complete=false;
            native.set(r.x*64+r.z);
        }
        nativeLifecycleDiagnostic_.observe(ctx,regions_,n,complete,beds_);
        demand_.nativeCount=n; demand_.registryComplete=complete;
        const bool baselineNow=!demand_.baseline && complete;
        if (baselineNow) {
            demandBaseline_=native; demand_.baseline=true; demand_.baselineCount=n;
        }
        if (ctx.isHost && complete && (native & ~demandBaseline_).any()) demand_.expanded=true;
        if (!ctx.isHost && !demand_.chosen && complete && ctx.pairedWorldReady) {
            failed_=true;
            regionDemandLine(ctx,"selection_too_late",n,complete,-1,false);
            return; // A post-READY injection is not this regression's proof.
        }
        if (!ctx.isHost && demand_.baseline && !demand_.chosen && complete) {
            // Deterministic boundary neighbour, never a fixed assumed 3x3 grid.
            static const i32 directions[4][2]={{1,0},{-1,0},{0,1},{0,-1}};
            for (i32 x=63;x>=0 && !demand_.chosen;--x)
                for (i32 z=63;z>=0 && !demand_.chosen;--z) {
                    if (!native.test(x*64+z)) continue;
                    for (unsigned int d=0;d<4;++d) {
                        const i32 tx=x+directions[d][0],tz=z+directions[d][1];
                        if (tx<0 || tx>=64 || tz<0 || tz>=64 ||
                            native.test(tx*64+tz) || demandBaseline_.test(tx*64+tz)) continue;
                        demand_.x=tx; demand_.z=tz; demand_.chosen=true; break;
                    }
                }
            if (demand_.chosen) regionDemandLine(ctx,"selected",n,complete,0,false);
        }
        const bool rows=baselineNow || (complete && native!=demandNative_) || now-demand_.rowsAt>=5000;
        if (rows) {
            demand_.rowsAt=now;
            for (unsigned int i=0;i<n;++i) {
                const engine::ProceduralRegionRead& r=regions_[i];
                if (r.x>=0 && r.x<64 && r.z>=0 && r.z<64)
                    regionDemandMember(ctx,baselineNow?"baseline_member":"member",r.x,r.z,true,r.complete);
            }
            if (complete) for (unsigned int i=0;i<64*64;++i)
                if (demandNative_.test(i) && !native.test(i))
                    regionDemandMember(ctx,"native_removed",i/64,i%64,false,true);
        }
        if (complete) demandNative_=native; // Partial enumeration never proves absence.
        if (!ctx.isHost && demand_.chosen) {
            demand_.targetLoaded=native.test(demand_.x*64+demand_.z);
            bool nativeComplete=false;
            for (unsigned int i=0;i<n;++i)
                if (regions_[i].x==demand_.x && regions_[i].z==demand_.z)
                    nativeComplete=regions_[i].complete;
            ProceduralBedBinding binding; memset(&binding,0,sizeof(binding));
            demand_.targetReady=demand_.targetLoaded && nativeComplete &&
                ctx.queryProceduralRegion && ctx.queryProceduralRegion(demand_.x,demand_.z,&binding) &&
                binding.ready && binding.world==ctx.worldToken && binding.loadId==ctx.loadId && binding.epoch;
            if (demand_.targetReady) demand_.targetEpoch=binding.epoch;
            if (demand_.targetLoaded && !demand_.loaded) {
                demand_.loaded=true;
                regionDemandLine(ctx,"loaded",n,complete,1,demand_.targetReady);
            }
            if (runtime && demand_.targetReady && ctx.pairedWorldReady) demand_.ready=true;
            if (runtime && demand_.targetReady && ctx.pairedWorldReady && censusOk_ && observed_ && !demand_.held) {
                demand_.held=true;
                regionDemandLine(ctx,"hold",n,complete,1,true);
            }
            if (runtime && ctx.elapsedMs>=30000 && demand_.held && ctx.pairedWorldReady &&
                demand_.targetReady && !demand_.released) {
                demand_.released=true; demand_.releasedAt=now;
                regionDemandLine(ctx,"release",n,complete,1,true);
            }
            if (!demand_.released) {
                ++demand_.refreshCalls;
                // Normal exact-cell/player lease only. This result is not
                // loaded/COMPLETE/READY evidence, including already-active calls.
                demand_.callCompleted=engine::refreshProceduralRegionDemand(ctx.gw,demand_.x,demand_.z);
            }
            if (demand_.released && complete && !demand_.targetLoaded && !demand_.targetReady && !demand_.expired) {
                demand_.expired=true; // Observe native absence; RETIRE is production-only.
                regionDemandLine(ctx,"native_expired",n,true,0,false);
            }
        }
        regionDemandLine(ctx,baselineNow?"baseline":"sample",n,complete,
            ctx.isHost || !demand_.chosen?-1:(demand_.targetLoaded?1:(complete?0:-1)),demand_.targetReady);
    }
    bool regionDemand_;
    RegionDemandProbe demand_;
    std::bitset<64*64> demandBaseline_,demandNative_;
    NativeRegionLifecycleDiagnostic nativeLifecycleDiagnostic_;
    bool preparation_,saveIssued_;
    unsigned long preparedAt_;
    std::string preparationSave_;
    std::string preparedBedPath_;
    engine::ProceduralBedRead preparedBed_;
    bool preparedBedInputRequested_,preparedBedInputReady_,preparationBedChosen_,preparationOrdered_,preparationObserved_;
    unsigned int preparationParticipant_;
    bool outside_,staged_;
    bool lifecycle_,ordered_,observed_,censusOk_,haveActor_;
    unsigned int actor_[5];
    unsigned int camera_[5];
    unsigned int clientActor_[5];
    u64 census_,selectedId_;
    bool initialUse_,postOrdered_,unloaded_,reloaded_,reconnectAttempted_,reconnected_,failed_;
    bool baselineCaptured_,createAttempted_,createdOk_;
    u32 oldLoad_;
    u64 world_;
    u32 lastEpoch_;
    bool registryComplete_,hubLoaded_,movedAll_,returnedAll_;
    unsigned long nextMotion_;
    bool finalPreserved_,finalUse_,initialChecked_,unloadChecked_,reloadChecked_,reconnectChecked_;
    bool hostUse_,hostReleased_,clientOrdered_;
    ProceduralBedBinding scope_;
    engine::ProceduralBedRead created_;
    std::vector<Member> owned_;
    std::vector<engine::ProceduralBedRead> baseline_,preservedNow_;
    std::vector<ProceduralObject> previous_;
    engine::ProceduralRegionRead regions_[PROCEDURAL_OBJECTS_MAX+1];
    engine::ProceduralBedRead beds_[PROCEDURAL_OBJECTS_MAX+1];
    std::vector<ProceduralObject> objects_;
    bool outsideOrderPending_;
    u64 outsideOrderAt_;
    unsigned long nativeOrderSampleAt_;
    ProceduralBedBinding nativeOrderBed_;
    unsigned int nativeOrderActor_[5],nativeOrderCanonical_[5];
    NativeBedTaskRead nativeTaskPrevious_;
    bool nativeTaskHave_,nativeTaskRead_,nativeOrderIssued_;
    unsigned int nativeTaskSamples_;
#ifdef KENSHICOOP_HARNESS
    bool nativeTraceEnabled_,nativeTraceClosed_;
    unsigned long nativeTraceLastMs_,nativeTraceRefreshAt_;
#endif
    bool publicTownTarget_,targetSelected_,outsideInitialCaptured_;
    std::bitset<64*64> outsideInitialRegions_,outsideRejectedRegions_;
    i32 targetRegionX_,targetRegionZ_;
    float targetX_,targetY_,targetZ_;
};
#ifdef KENSHICOOP_HARNESS
bool parentIdentityCandidate(const engine::ProceduralBedRead& row) {
    const ProceduralObject& o=row.object;
    const bool subset=(strcmp(o.sid,"3460-otto.mod")==0 && o.buildingFunction==6) ||
        (strcmp(o.sid,"64614-rebirth.mod")==0 && o.buildingFunction==25);
    return subset && row.identityTrace && row.identityRead && row.sourceGeneration && row.sourceBirthSamples<128 &&
        row.instanceUidLength==0 &&
        row.layoutLength>0 && row.layoutLength<sizeof(row.layoutIdentity) && row.parentTrace && row.parentExists &&
        row.parentRead && row.parentHandRead && row.parentCurrent && row.parentInsideRead &&
        row.parentInsideMatches && row.parentSidLength>0 && row.parentSidLength<sizeof(row.parentSid) &&
        row.parentUidLength>0 && row.parentUidLength<sizeof(row.parentUid) &&
        row.parentLayoutLength<sizeof(row.parentLayout) &&
        procedural::detail::finite(row.parentX) && procedural::detail::finite(row.parentY) &&
        procedural::detail::finite(row.parentZ) && procedural::sameNativeState(o,o);
}
struct ParentIdentitySample {
    engine::ProceduralBedRead row;
    engine::ProceduralBedSourceIdentity source;
};
bool sameParentCandidateIdentity(const ParentIdentitySample& a,const ParentIdentitySample& b) {
    return strcmp(a.row.object.sid,b.row.object.sid)==0 &&
        a.row.object.buildingFunction==b.row.object.buildingFunction &&
        a.source.canonical && b.source.canonical &&
        strcmp(a.source.sourceName,b.source.sourceName)==0 &&
        strcmp(a.source.layoutUid,b.source.layoutUid)==0 &&
        strcmp(a.source.parentSid,b.source.parentSid)==0 &&
        strcmp(a.source.parentUid,b.source.parentUid)==0;
}
bool sameParentIdentityCandidate(const ParentIdentitySample& a,const ParentIdentitySample& b) {
    return sameParentCandidateIdentity(a,b) && a.source.generation==b.source.generation &&
        memcmp(a.row.hand,b.row.hand,sizeof(a.row.hand))==0 &&
        procedural::sameNativeState(a.row.object,b.row.object) &&
        a.row.parentOwnerPlayer==b.row.parentOwnerPlayer &&
        a.row.parentX==b.row.parentX && a.row.parentY==b.row.parentY && a.row.parentZ==b.row.parentZ;
}
// A separate passive identity case. It never borrows the bed-use fixture,
// mutates furniture, or interprets a new local hand as proof of native birth.
class ProceduralParentIdentityScenario : public TimedScenario {
public:
    ProceduralParentIdentityScenario() : TimedScenario("procedural_parent_identity_lifecycle",1000),
        world_(0),load_(0),census_(0),registryComplete_(false),targetLoaded_(false),
        first_(false),absent_(false),reentered_(false),failed_(false),nextMotion_(10000),
        nextBlockedCensus_(220000) {
        memset(camera_,0,sizeof(camera_));
        memset(&scope_,0,sizeof(scope_));
    }
    virtual bool requiresPairedWorld() const { return true; }
    virtual void onGameplay(const ScenarioContext& ctx) {
        // Admission flags are current witnesses, never an ever-live latch.
        if (!ctx.gw || !ctx.gameplayLive || !ctx.pairedWorldReady || !ctx.worldToken || !ctx.loadId) return;
        if (!world_) { world_=ctx.worldToken; load_=ctx.loadId; }
        if (!nativeReady(ctx)) return;
        captureFixture(ctx);
    }
    virtual bool readyToStart(const ScenarioContext& ctx) {
        onGameplay(ctx);
        return !failed_ && nativeReady(ctx) && !owned_.empty();
    }
    virtual void onAdmissionFailed(const ScenarioContext& ctx) {
        fail(ctx,"paired_world_or_complete_saved_roster_not_ready");
    }
    virtual void onStart(const ScenarioContext& ctx) {
        if (!nativeReady(ctx) || owned_.empty()) {
            fail(ctx,"admitted_fixture_scope_missing"); return;
        }
        // Native streaming queues physical creation while paused. Exercise
        // ordinary PLAY, as the save-preparation scenario does, rather than
        // forcing its consumer or treating a retained message as quiescence.
        if (!engine::writeGameSpeed(ctx.gw,1.0f,false)) {
            fail(ctx,"normal_play_request_failed"); return;
        }
        char line[256];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO PARENTLIFE_PLAY_REQUEST role=%s world=%I64u load=%u mult=1 paused=0 t=%lu",
            ctx.isHost?"HOST":"JOIN",world_,load_,ctx.elapsedMs);
        line[sizeof(line)-1]=0; logLine(line);
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (failed_) return true;
        if (!world_ || !load_ || ctx.worldToken!=world_ || ctx.loadId!=load_) {
            fail(ctx,"fixed_world_or_load_changed"); return true;
        }
        // These scalar deadlines continue through lost native readiness.
        if (ctx.elapsedMs>100000 && !first_) { fail(ctx,"first_entry_deadline"); return true; }
        if (ctx.elapsedMs>220000 && !absent_) { fail(ctx,"departure_deadline"); return true; }
        if (ctx.elapsedMs>330000 && !reentered_) { fail(ctx,"reentry_deadline"); return true; }
        if (!nativeReady(ctx)) {
            // Observe the returned native set even if reconciliation holds
            // paired READY. These rows never produce a lifecycle receipt.
            if (ctx.gw && ctx.gameplayLive && ctx.elapsedMs>=nextBlockedCensus_) {
                nextBlockedCensus_=ctx.elapsedMs+10000;
                char line[384];
                _snprintf(line,sizeof(line)-1,
                    "SCENARIO PARENTLIFE_UNREADY_OBSERVATION role=%s world=%I64u load=%u t=%lu pairedWorldReady=%d acceptance=0",
                    ctx.isHost?"HOST":"JOIN",world_,load_,ctx.elapsedMs,ctx.pairedWorldReady?1:0);
                line[sizeof(line)-1]=0; logLine(line);
                logProceduralCensus(ctx,25,34,census_,scope_,registryComplete_,targetLoaded_,
                    preserved_,objects_,regions_,beds_,0,&targetRows_);
            }
            if (ctx.elapsedMs>=340000) { fail(ctx,"final_current_readiness_missing"); return true; }
            return false;
        }
        const bool entering=ctx.elapsedMs<100000 || ctx.elapsedMs>=220000;
        const bool movementWindow=ctx.elapsedMs>=10000 && ctx.elapsedMs<330000;
        if (movementWindow && ctx.elapsedMs>=nextMotion_) {
            nextMotion_=ctx.elapsedMs+2000;
            if (!moveFixture(ctx,entering)) { fail(ctx,"complete_fixture_relocation_or_readback_failed"); return true; }
        }
        if (evidenceDue(ctx.elapsedMs)) {
            ProceduralBedBinding capturedScope; memset(&capturedScope,0,sizeof(capturedScope));
            if (!nativeReady(ctx)) return false;
            const bool complete=logProceduralCensus(ctx,25,34,census_,scope_,registryComplete_,targetLoaded_,
                preserved_,objects_,regions_,beds_,&capturedScope,&targetRows_);
            const bool current=complete && registryComplete_ && capturedScope.world==world_ &&
                capturedScope.loadId==load_;
            if (current && targetLoaded_ && scope_.world==world_ && scope_.loadId==load_ && scope_.epoch) {
                if ((!first_ && ctx.elapsedMs>=10000 && ctx.elapsedMs<=100000) ||
                    (first_ && absent_ && !reentered_ && ctx.elapsedMs>=220000 && ctx.elapsedMs<=330000)) {
                    if (collectCandidates(ctx)) {
                        if (!first_) {
                            initial_.swap(candidates_); first_=true;
                            receipt(ctx,"first_entry",scope_.epoch,(unsigned int)initial_.size());
                        } else {
                            if (!sameCandidateSet()) { fail(ctx,"reentry_full_candidate_descriptor_set_changed"); return true; }
                            reentered_=true;
                            receipt(ctx,"reentered",scope_.epoch,(unsigned int)candidates_.size());
                        }
                    }
                }
            } else if (current && !targetLoaded_ && first_ && !absent_ &&
                       ctx.elapsedMs>=100000 && ctx.elapsedMs<=220000) {
                // Complete, nonempty ALL-loaded-region enumeration excludes
                // the target. No empty target capture or failed resolve counts.
                absent_=true;
                receipt(ctx,"absent",0,0);
            }
        }
        if (ctx.elapsedMs<340000) return false;
        passed_=first_ && absent_ && reentered_ && !failed_;
        return true;
    }
private:
    bool nativeReady(const ScenarioContext& ctx) const {
        return !failed_ && ctx.gw && ctx.gameplayLive && ctx.pairedWorldReady &&
            world_ && load_ && ctx.worldToken==world_ && ctx.loadId==load_;
    }
    void fail(const ScenarioContext& ctx,const char* reason) {
        failed_=true; passed_=false;
        char line[384];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO PARENTLIFE_ERROR role=%s world=%I64u load=%u reason=%s t=%lu",
            ctx.isHost?"HOST":"JOIN",world_,load_,reason,ctx.elapsedMs);
        line[sizeof(line)-1]=0; logLine(line);
    }
    void receipt(const ScenarioContext& ctx,const char* phase,u32 epoch,unsigned int subset) {
        char line[384];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO PARENTLIFE role=%s phase=%s ok=1 world=%I64u load=%u census=%I64u region=25,34 epoch=%u subset=%u t=%lu source=native",
            ctx.isHost?"HOST":"JOIN",phase,world_,load_,census_,epoch,subset,ctx.elapsedMs);
        line[sizeof(line)-1]=0; logLine(line);
    }
    void captureFixture(const ScenarioContext& ctx) {
        if (!nativeReady(ctx) || !owned_.empty()) return;
        EntityState squad[129]; const unsigned int n=engine::captureSquad(ctx.gw,false,squad,129);
        if (!n || n>=129) return;
        const int leader=tabLeaderIdx(squad,n,ctx.isHost?0:1);
        if (leader<0) return;
        Character* players[128]; unsigned int count=0;
        if (!fixturePlayers(ctx.gw,players,&count) || count!=n) return;
        handFromEntity(squad[leader],camera_);
        for (unsigned int i=0;i<count;++i) {
            FixtureMember m;
            if (!engine::readObjectHand(players[i],m.hand) ||
                !engine::readPose(players[i],&m.x,&m.y,&m.z,&m.yaw) ||
                !procedural::detail::finite(m.x) || !procedural::detail::finite(m.y) ||
                !procedural::detail::finite(m.z) || !procedural::detail::finite(m.yaw)) {
                owned_.clear(); return;
            }
            for (unsigned int j=0;j<owned_.size();++j)
                if (memcmp(m.hand,owned_[j].hand,sizeof(m.hand))==0) { owned_.clear(); return; }
            owned_.push_back(m);
        }
        // The complete saved local hand set, not a partial network squad list,
        // owns movement. Only value data survives this callback.
        if (fixtureRoster(ctx,owned_,players,&count)) owned_.clear();
    }
    bool moveFixture(const ScenarioContext& ctx,bool entering) {
        if (!nativeReady(ctx)) return false;
        Character* players[128]; unsigned int n=0;
        if (fixtureRoster(ctx,owned_,players,&n)) return false;
        FixtureMember targets[128];
        // Validate every actor, hand, pose and target before moving the first.
        // Furniture occupancy rejects movement; never release an unverified bed.
        for (unsigned int i=0;i<n;++i) {
            targets[i]=owned_[i];
            FixtureMember& target=targets[i];
            Character* c=engine::resolveCharByHand(target.hand[3],target.hand[4],target.hand[0],target.hand[1],target.hand[2]);
            unsigned int h[5]; float x=0,y=0,z=0,yaw=0;
            engine::FurnitureRead furniture; memset(&furniture,0,sizeof(furniture));
            if (!c || !engine::isPlayerSquad(ctx.gw,c) || !engine::readObjectHand(c,h) ||
                memcmp(h,target.hand,sizeof(h))!=0 || !engine::readPose(c,&x,&y,&z,&yaw) ||
                !procedural::detail::finite(x) || !procedural::detail::finite(y) ||
                !procedural::detail::finite(z) || !procedural::detail::finite(yaw) ||
                !engine::readFurniture(c,&furniture) || !furniture.valid || furniture.kind) return false;
            if (entering) {
                target.x+=60000.0f;
                if (!engine::terrainHeightAt(target.x,target.z,&target.y)) return false;
            }
            if (!procedural::detail::finite(target.x) || !procedural::detail::finite(target.y) ||
                !procedural::detail::finite(target.z)) return false;
        }
        bool ok=true;
        for (unsigned int i=0;i<n;++i) {
            const FixtureMember& target=targets[i];
            if (!nativeReady(ctx)) return false;
            Character* c=engine::resolveCharByHand(target.hand[3],target.hand[4],target.hand[0],target.hand[1],target.hand[2]);
            if (!c || !engine::isPlayerSquad(ctx.gw,c) ||
                !relocateFixturePlayer(c,target.x,target.y,target.z)) ok=false;
        }
        // One final complete roster/pose read follows the LAST native move.
        unsigned int afterCount=0;
        if (!nativeReady(ctx) || fixtureRoster(ctx,owned_,players,&afterCount)) return false;
        for (unsigned int i=0;i<n;++i) {
            const FixtureMember& target=targets[i];
            if (!nativeReady(ctx)) return false;
            Character* c=engine::resolveCharByHand(target.hand[3],target.hand[4],target.hand[0],target.hand[1],target.hand[2]);
            float x=0,y=0,z=0,yaw=0;
            const bool read=c && engine::readPose(c,&x,&y,&z,&yaw);
            const bool observed=read && procedural::detail::finite(x) && procedural::detail::finite(y) &&
                procedural::detail::finite(z) && procedural::detail::finite(yaw) &&
                (x-target.x)*(x-target.x)+(y-target.y)*(y-target.y)+(z-target.z)*(z-target.z)<=25.0f;
            if (!observed) ok=false;
            char line[512];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO PARENTMOVEVERIFY role=%s entering=%d hand=%u.%u.%u.%u.%u target=%.9g,%.9g,%.9g observed=%.9g,%.9g,%.9g read=%d ok=%d t=%lu",
                ctx.isHost?"HOST":"JOIN",entering?1:0,target.hand[0],target.hand[1],target.hand[2],target.hand[3],target.hand[4],
                target.x,target.y,target.z,x,y,z,read?1:0,observed?1:0,ctx.elapsedMs);
            line[sizeof(line)-1]=0; logLine(line);
        }
        if (!nativeReady(ctx)) return false;
        Character* lead=engine::resolveCharByHand(camera_[3],camera_[4],camera_[0],camera_[1],camera_[2]);
        if (!lead || !engine::isPlayerSquad(ctx.gw,lead) ||
            !engine::cameraFocusOn(ctx.gw,lead)) ok=false;
        return ok;
    }
    static void sourceHex(const char* text,unsigned int capacity,char* out) {
        static const char hex[]="0123456789abcdef";
        unsigned int i=0;
        for (;i+1<capacity && text[i];++i) {
            const unsigned char c=(unsigned char)text[i];
            out[i*2]=hex[c>>4]; out[i*2+1]=hex[c&15];
        }
        out[i*2]=0;
    }
    void logSourceIdentity(const ScenarioContext& ctx,const ParentIdentitySample& sample) const {
        const engine::ProceduralBedSourceIdentity& source=sample.source;
        char name[sizeof(source.sourceName)*2+1],layout[sizeof(source.layoutUid)*2+1];
        char parentSid[sizeof(source.parentSid)*2+1],parentUid[sizeof(source.parentUid)*2+1];
        char savedUid[sizeof(source.savedUid)*2+1];
        sourceHex(source.sourceName,sizeof(source.sourceName),name);
        sourceHex(source.layoutUid,sizeof(source.layoutUid),layout);
        sourceHex(source.parentSid,sizeof(source.parentSid),parentSid);
        sourceHex(source.parentUid,sizeof(source.parentUid),parentUid);
        sourceHex(source.savedUid,sizeof(source.savedUid),savedUid);
        const unsigned int* h=sample.row.hand;
        char line[1536];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO PARENTORIGIN role=%s world=%I64u load=%u census=%I64u region=25,34 epoch=%u "
            "hand=%u.%u.%u.%u.%u sid='%s' function=%u generation=%u canonical=%d savedAlias=%d savedReload=%d "
            "sourceNameHex='%s' originLayoutHex='%s' originParentSidHex='%s' originParentUidHex='%s' "
            "savedUidHex='%s' source=native_member_alias ownership=UNPROVEN mutationPermission=0",
            ctx.isHost?"HOST":"JOIN",world_,load_,census_,scope_.epoch,
            h[0],h[1],h[2],h[3],h[4],sample.row.object.sid,sample.row.object.buildingFunction,
            source.generation,source.canonical?1:0,source.savedAlias?1:0,source.savedReload?1:0,
            name,layout,parentSid,parentUid,savedUid);
        line[sizeof(line)-1]=0; logLine(line);
    }
    bool collectCandidates(const ScenarioContext& ctx) {
        candidates_.clear();
        for (unsigned int i=0;i<targetRows_.size();++i) {
            const engine::ProceduralBedRead& row=targetRows_[i];
            const ProceduralObject& o=row.object;
            if (!((strcmp(o.sid,"3460-otto.mod")==0 && o.buildingFunction==6) ||
                  (strcmp(o.sid,"64614-rebirth.mod")==0 && o.buildingFunction==25))) continue;
            if (!row.identityTrace || !row.identityRead) return false;
            if (!first_ && row.instanceUidLength) continue;
            ParentIdentitySample candidate;
            candidate.row=row;
            const bool traced=engine::copyProceduralBedSourceIdentity(row,&candidate.source);
            if (!first_) {
                if (!parentIdentityCandidate(row) || !traced) return false;
            } else {
                bool originalHand=false,originalSource=false;
                for (unsigned int j=0;j<initial_.size();++j) {
                    if (memcmp(row.hand,initial_[j].row.hand,sizeof(row.hand))==0) originalHand=true;
                    if (traced && sameParentCandidateIdentity(candidate,initial_[j])) originalSource=true;
                }
                if (!traced) {
                    if (originalHand || !row.instanceUidLength) return false;
                    continue; // unrelated, positively saved row; not the initial cohort
                }
                if (!originalSource) {
                    if (originalHand) return false;
                    continue;
                }
                // A new UID is accepted only through the observed owning
                // member save AND the subsequent saved factory birth.
                if (!row.instanceUidLength || !candidate.source.savedAlias ||
                    !candidate.source.savedReload) return false;
            }
            for (unsigned int j=0;j<candidates_.size();++j)
                if (memcmp(row.hand,candidates_[j].row.hand,sizeof(row.hand))==0 ||
                    sameParentCandidateIdentity(candidate,candidates_[j])) return false;
            candidates_.push_back(candidate);
        }
        if (candidates_.empty() || candidates_.size()>PROCEDURAL_OBJECTS_MAX) return false;
        for (unsigned int i=0;i<candidates_.size();++i) logSourceIdentity(ctx,candidates_[i]);
        return true;
    }
    bool sameCandidateSet() const {
        if (initial_.size()!=candidates_.size()) return false;
        std::bitset<PROCEDURAL_OBJECTS_MAX+1> matched;
        for (unsigned int i=0;i<initial_.size();++i) {
            unsigned int matches=0,index=0;
            for (unsigned int j=0;j<candidates_.size();++j)
                if (sameParentIdentityCandidate(initial_[i],candidates_[j])) { ++matches; index=j; }
            if (matches!=1 || matched.test(index)) return false;
            matched.set(index);
        }
        return true;
    }
    u64 world_;
    u32 load_;
    u64 census_;
    bool registryComplete_,targetLoaded_,first_,absent_,reentered_,failed_;
    unsigned long nextMotion_,nextBlockedCensus_;
    unsigned int camera_[5];
    ProceduralBedBinding scope_;
    std::vector<FixtureMember> owned_;
    std::vector<engine::ProceduralBedRead> preserved_,targetRows_;
    std::vector<ParentIdentitySample> candidates_,initial_;
    std::vector<ProceduralObject> objects_;
    engine::ProceduralRegionRead regions_[PROCEDURAL_OBJECTS_MAX+1];
    engine::ProceduralBedRead beds_[PROCEDURAL_OBJECTS_MAX+1];
};

// Coverage diagnostic only: actor entry is not native graph repair evidence.
// Armed windows: 0..50s 22,32; 50..100s 34,33; 100..145s 22,32;
// 145..180s exact fixture; reconnect/new READY by 240s; 240..280s 22,32;
// 280..320s 34,33; exact fixture through 355s (+ default 4s completion hold).
class NativeNestRegionsScenario : public TimedScenario {
public:
    NativeNestRegionsScenario() : TimedScenario("native_nest_regions",1000),
        world_(0),load_(0),initialLoad_(0),phase_(0),targetsReady_(false),moved_(false),
        complete_(false),failed_(false),reconnectAttempted_(false),reconnected_(false),
        dwellAt_(0),lastObservation_(0),samples_(0) {}
    virtual bool requiresPairedWorld() const { return true; }
    virtual void onGameplay(const ScenarioContext& ctx) {
        if (world_ || !ctx.gameplayLive || !ctx.pairedWorldReady || !ctx.worldToken ||
            !ctx.loadId || !liveWorld(ctx.gw)) return;
        Character* players[128]; unsigned int n=0;
        if (!fixturePlayers(ctx.gw,players,&n)) return;
        for (unsigned int i=0;i<n;++i) {
            FixtureMember m;
            if (!engine::readObjectHand(players[i],m.hand) ||
                !engine::readPose(players[i],&m.x,&m.y,&m.z,&m.yaw) ||
                !finitePose(m)) { owned_.clear(); return; }
            owned_.push_back(m);
        }
        if (fixtureRoster(ctx,owned_,players,&n)) { owned_.clear(); return; }
        world_=ctx.worldToken; load_=initialLoad_=ctx.loadId;
    }
    virtual bool readyToStart(const ScenarioContext& ctx) {
        onGameplay(ctx);
        return ctx.pairedWorldReady && rosterReady(ctx);
    }
    virtual void onAdmissionFailed(const ScenarioContext& ctx) {
        fail(ctx,"paired_world_or_exact_saved_roster_not_ready");
    }
    virtual void onStart(const ScenarioContext& ctx) {
        if (!rosterReady(ctx) || (ctx.isHost && !engine::writeGameSpeed(ctx.gw,1.0f,false))) {
            fail(ctx,"safe_fixture_or_normal_play_unavailable"); return;
        }
        event(ctx,"clock",ctx.isHost?"host_native_play_requested":"join_clock_unchanged_host_authority");
        logLine("SCENARIO NESTREGIONS_BEGIN diagnosticOnly=1 graphRepair=0 graphPass=0 durationMs=355000 dwellMs=12000");
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (failed_) return true;
        if (ctx.worldToken && ctx.worldToken!=world_) {
            fail(ctx,"host_world_changed"); return true;
        }
        // Absolute deadlines never move, including during lost READY or loading.
        static const unsigned long deadlines[7]={50000,100000,145000,180000,280000,320000,355000};
        static const unsigned long starts[7]={0,50000,100000,145000,240000,280000,320000};
        if (ctx.elapsedMs>=deadlines[phase_] && !complete_) {
            fail(ctx,"actual_complete_roster_dwell_deadline"); return true;
        }
        if (ctx.elapsedMs>=355000) {
            if (!reconnected_ || (!ctx.isHost && !reconnectAttempted_) || !rosterReady(ctx) ||
                !observe(ctx,true) || samples_<13 || ctx.elapsedMs-dwellAt_<12000) {
                fail(ctx,"final_return_or_reconnect_scope_missing"); return true;
            }
            passed_=true;
            event(ctx,"terminal","route_coverage_only_not_graph_repair");
            return true;
        }
        if (phase_<6 && ctx.elapsedMs>=starts[phase_+1]) {
            if (!complete_ || (phase_==3 && !reconnected_)) {
                fail(ctx,"previous_dwell_or_new_ready_reconnect_missing"); return true;
            }
            ++phase_; targetsReady_=moved_=complete_=false;
            resetDwell();
        }
        if (ctx.loadId && ctx.loadId!=load_) {
            if (phase_!=3 || !complete_ || ctx.elapsedMs<175000 ||
                reconnected_ || (!ctx.isHost && !reconnectAttempted_)) {
                fail(ctx,"unexpected_native_load_change"); return true;
            }
            // Validate the NEW scope before accepting any native pointer from it.
            if (ctx.hostLoadNativeLive && ctx.peerReady && ctx.pairedSessionReady &&
                ctx.worldToken==world_ && liveWorld(ctx.gw)) {
                Character* players[128]; unsigned int n=0;
                if (fixtureRoster(ctx,owned_,players,&n)) {
                    fail(ctx,"new_ready_load_saved_roster_changed"); return true;
                }
                load_=ctx.loadId; reconnected_=true; resetDwell();
                event(ctx,"reconnected","new_completed_load_same_host_world_exact_roster_regions_unproven");
            }
        }
        if (!rosterReady(ctx)) {
            resetDwell();
            if (evidenceDue(ctx.elapsedMs)) event(ctx,"unavailable","no_native_access_or_dwell_credit");
            return false;
        }
        if (phase_==3 && ctx.elapsedMs>=180000 && !reconnected_) {
            // HOST remains at the original fixture; only JOIN calls real reconnect.
            if (!ctx.isHost && !reconnectAttempted_) {
                if (!observe(ctx,true) || !complete_ || samples_<13 || ctx.elapsedMs-dwellAt_<12000) return false;
                reconnectAttempted_=true;
                event(ctx,"reconnect_requested","real_join_disconnect_connect_once");
                if (!ctx.reconnectSession || !ctx.reconnectSession())
                    fail(ctx,"native_reconnect_callback_rejected");
                return failed_; // Callback invalidates every native pointer this tick.
            }
            return false;
        }
        if (!targetsReady_ && !makeTargets(ctx)) {
            fail(ctx,"native_cell_geometry_or_fixture_span_invalid"); return true;
        }
        const bool emit=evidenceDue(ctx.elapsedMs);
        if (!moved_) {
            // Exact-cell native demand prepares terrain; it NEVER counts as entry.
            if (!emit) return false;
            if (!prepareTerrain(ctx)) return failed_;
            if (!move(ctx)) { fail(ctx,"safe_native_roster_relocation_failed"); return true; }
            moved_=true; resetDwell();
            event(ctx,"relocated","await_actual_actor_cell_dwell");
        }
        observe(ctx,emit);
        return failed_;
    }
private:
    static bool liveWorld(GameWorld* gw) {
        __try {
            return gw && gw==::ou && !gw->gameResetting &&
                !gw->isLoadingFromASaveGame() && gw->theFactory;
        } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    static bool finitePose(const FixtureMember& m) {
        return procedural::detail::finite(m.x) && procedural::detail::finite(m.y) &&
            procedural::detail::finite(m.z) && procedural::detail::finite(m.yaw);
    }
    // This diagnostic only stages owned actors and observes native registries.
    // Regional reconciliation may fail during the very transitions it diagnoses;
    // that is not a native-load safety failure or permission to use furniture.
    // Initial arming still requires pairedWorldReady; production READY is untouched.
    bool nativeReady(const ScenarioContext& ctx) const {
        return !failed_ && world_ && load_ && ctx.worldToken==world_ && ctx.loadId==load_ &&
            ctx.hostLoadNativeLive && ctx.gameplayLive && ctx.peerReady &&
            ctx.pairedSessionReady && liveWorld(ctx.gw);
    }
    bool rosterReady(const ScenarioContext& ctx) const {
        if (!nativeReady(ctx)) return false;
        Character* players[128]; unsigned int n=0;
        return !fixtureRoster(ctx,owned_,players,&n);
    }
    Character* actor(const ScenarioContext& ctx,unsigned int i) const {
        if (!rosterReady(ctx)) return 0;
        const unsigned int* h=owned_[i].hand;
        Character* c=engine::resolveCharByHand(h[3],h[4],h[0],h[1],h[2]);
        unsigned int actual[5];
        return c && engine::isPlayerSquad(ctx.gw,c) && engine::readObjectHand(c,actual) &&
            memcmp(h,actual,sizeof(actual))==0 ? c : 0;
    }
    bool returning() const { return phase_==3 || phase_==6; }
    const char* phaseName() const {
        static const char* names[7]={"first_22_32","first_34_33","second_22_32","original",
            "reconnect_22_32","reconnect_34_33","final_original"};
        return names[phase_];
    }
    void resetDwell() { dwellAt_=lastObservation_=0; samples_=0; }
    void event(const ScenarioContext& ctx,const char* kind,const char* reason) const {
        char line[640];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO NESTREGIONS role=%s phase=%s event=%s world=%I64u load=%u initialLoad=%u "
            "currentWorld=%I64u currentLoad=%u reason=%s t=%lu gameplayLive=%d nativeLoadLive=%d "
            "peerReady=%d sessionReady=%d regionsReady=%d diagnosticOnly=1 graphRepair=0 graphPass=0",
            ctx.isHost?"HOST":"JOIN",phaseName(),kind,world_,load_,initialLoad_,
            ctx.worldToken,ctx.loadId,reason,ctx.elapsedMs,ctx.gameplayLive?1:0,
            ctx.hostLoadNativeLive?1:0,ctx.peerReady?1:0,ctx.pairedSessionReady?1:0,
            ctx.pairedWorldReady?1:0);
        line[sizeof(line)-1]=0; logLine(line);
    }
    void fail(const ScenarioContext& ctx,const char* reason) {
        failed_=true; passed_=false; event(ctx,"error",reason);
    }
    // Walk measured cell boundaries, including the native axis orientation.
    // The 1-unit inset is only a boundary probe, never an assumed cell size.
    bool axisCenter(const ScenarioContext& ctx,bool axisX,float fixed,float start,
                    int wanted,float* result) const {
        float v=start;
        for (unsigned int step=0;step<64;++step) {
            if (!rosterReady(ctx)) return false;
            int x=0,z=0;
            if (!cellAtAxis(ctx.gw,axisX,fixed,v,&x,&z)) return false;
            const int current=axisX?x:z;
            float lo=0,hi=0;
            if (current==wanted) {
                if (!findCellEdge(ctx.gw,axisX,fixed,v,-1,&lo) ||
                    !findCellEdge(ctx.gw,axisX,fixed,v,1,&hi)) return false;
                *result=lo+(hi-lo)*0.5f;
                return cellAtAxis(ctx.gw,axisX,fixed,*result,&x,&z) &&
                    (axisX?x:z)==wanted;
            }
            if (!findCellEdge(ctx.gw,axisX,fixed,v,1,&hi) ||
                !cellAtAxis(ctx.gw,axisX,fixed,hi+1.0f,&x,&z)) return false;
            const int positive=axisX?x:z;
            if (positive==current) return false;
            const float dir=(wanted>current)==(positive>current)?1.0f:-1.0f;
            if (dir<0 && !findCellEdge(ctx.gw,axisX,fixed,v,-1,&lo)) return false;
            v=dir>0?hi+1.0f:lo-1.0f;
        }
        return false;
    }
    bool makeTargets(const ScenarioContext& ctx) {
        if (!rosterReady(ctx)) return false;
        float minX=owned_[0].x,maxX=minX,minZ=owned_[0].z,maxZ=minZ;
        for (unsigned int i=0;i<owned_.size();++i) {
            const FixtureMember& m=owned_[i];
            if (m.x<minX) minX=m.x; if (m.x>maxX) maxX=m.x;
            if (m.z<minZ) minZ=m.z; if (m.z>maxZ) maxZ=m.z;
        }
        float dx=0,dz=0;
        const int tx=(phase_==1 || phase_==5)?34:22;
        const int tz=(phase_==1 || phase_==5)?33:32;
        if (!returning()) {
            float x=0,z=0;
            if (!axisCenter(ctx,true,owned_[0].z,owned_[0].x,tx,&x) ||
                !axisCenter(ctx,false,x,owned_[0].z,tz,&z)) return false;
            dx=x-(minX+(maxX-minX)*0.5f); dz=z-(minZ+(maxZ-minZ)*0.5f);
        }
        for (unsigned int i=0;i<owned_.size();++i) {
            targets_[i]=owned_[i]; targets_[i].x+=dx; targets_[i].z+=dz;
            if (!rosterReady(ctx) ||
                !engine::cellAt(ctx.gw,targets_[i].x,targets_[i].z,&targetX_[i],&targetZ_[i]) ||
                (!returning() && (targetX_[i]!=tx || targetZ_[i]!=tz))) return false;
        }
        targetsReady_=true; return true;
    }
    bool census(const ScenarioContext& ctx,std::bitset<64*64>& members) {
        members.reset();
        if (!rosterReady(ctx)) return false;
        const u64 revision=engine::proceduralOriginRevision();
        bool all=false;
        const unsigned int n=engine::enumerateProceduralRegions(ctx.gw,regions_,PROCEDURAL_OBJECTS_MAX+1,&all);
        bool complete=all && n>0 && n<=PROCEDURAL_OBJECTS_MAX;
        for (unsigned int i=0;i<n && i<PROCEDURAL_OBJECTS_MAX+1;++i) {
            const engine::ProceduralRegionRead& r=regions_[i];
            if (r.x<0 || r.x>=64 || r.z<0 || r.z>=64) { complete=false; continue; }
            if (!r.complete || members.test(r.x*64+r.z)) complete=false;
            members.set(r.x*64+r.z);
        }
        return complete && revision && revision==engine::proceduralOriginRevision() && rosterReady(ctx);
    }
    bool prepareTerrain(const ScenarioContext& ctx) {
        if (!rosterReady(ctx)) return false;
        std::bitset<64*64> requested;
        for (unsigned int i=0;i<owned_.size();++i) {
            const int key=targetX_[i]*64+targetZ_[i];
            if (targetX_[i]<0 || targetX_[i]>=64 || targetZ_[i]<0 || targetZ_[i]>=64) {
                fail(ctx,"target_cell_outside_native_grid"); return false;
            }
            if (!requested.test(key)) {
                if (!rosterReady(ctx)) return false;
                engine::refreshProceduralRegionDemand(ctx.gw,targetX_[i],targetZ_[i]);
                requested.set(key);
            }
        }
        std::bitset<64*64> members;
        bool ready=census(ctx,members);
        float dy=0;
        for (unsigned int i=0;i<owned_.size();++i) {
            float height=0;
            if (!rosterReady(ctx)) return false;
            // Native actor staging is not interaction with target furniture.
            // Procedural reconciliation READY remains production-owned and is
            // deliberately not a terrain/route-coverage witness.
            if (!members.test(targetX_[i]*64+targetZ_[i]) ||
                !engine::terrainHeightAt(targets_[i].x,targets_[i].z,&height) ||
                !procedural::detail::finite(height)) { ready=false; continue; }
            if (i==0 || height-owned_[i].y>dy) dy=height-owned_[i].y;
        }
        if (!ready) { event(ctx,"terrain_wait","complete_native_membership_and_finite_terrain_required"); return false; }
        // One translation preserves the saved roster's relative XYZ offsets.
        // Returning uses the exact saved elevation (including indoor/bed Y).
        for (unsigned int i=0;i<owned_.size();++i)
            targets_[i].y=owned_[i].y+(returning()?0:dy);
        return true;
    }
    bool move(const ScenarioContext& ctx) {
        // Preflight every current actor/furniture read before the first release.
        for (unsigned int i=0;i<owned_.size();++i) {
            Character* c=actor(ctx,i);
            engine::FurnitureRead furniture; memset(&furniture,0,sizeof(furniture));
            float x=0,y=0,z=0;
            if (!c || !engine::readPos(c,&x,&y,&z) || !procedural::detail::finite(x) ||
                !procedural::detail::finite(y) || !procedural::detail::finite(z) ||
                !finitePose(targets_[i]) || !engine::readFurniture(c,&furniture) || !furniture.valid) return false;
        }
        for (unsigned int i=0;i<owned_.size();++i) {
            Character* c=actor(ctx,i);
            engine::FurnitureRead furniture; memset(&furniture,0,sizeof(furniture));
            if (!c || !engine::readFurniture(c,&furniture) || !furniture.valid) return false;
            if (furniture.kind && (!rosterReady(ctx) ||
                !engine::applyFurniture(ctx.gw,c,furniture.furn,furniture.kind,false))) return false;
            c=actor(ctx,i);
            if (!c || !relocateFixturePlayer(c,targets_[i].x,targets_[i].y,targets_[i].z)) return false;
        }
        Character* lead=actor(ctx,0);
        return lead && engine::cameraFocusOn(ctx.gw,lead) && rosterReady(ctx);
    }
    bool observe(const ScenarioContext& ctx,bool emit) {
        std::bitset<64*64> members;
        const bool registry=census(ctx,members);
        FixtureMember actual[128]; int cx[128],cz[128]; bool read[128],inside[128];
        const bool roster=rosterReady(ctx);
        bool all=roster && registry;
        for (unsigned int i=0;i<owned_.size();++i) {
            memset(&actual[i],0,sizeof(actual[i])); cx[i]=cz[i]=-1;
            Character* c=actor(ctx,i);
            read[i]=c && engine::readPose(c,&actual[i].x,&actual[i].y,&actual[i].z,&actual[i].yaw) &&
                finitePose(actual[i]) && engine::cellAt(ctx.gw,actual[i].x,actual[i].z,&cx[i],&cz[i]);
            const float dx=actual[i].x-targets_[i].x,dy=actual[i].y-targets_[i].y,dz=actual[i].z-targets_[i].z;
            inside[i]=read[i] && cx[i]==targetX_[i] && cz[i]==targetZ_[i] &&
                (!returning() || dx*dx+dy*dy+dz*dz<=25.0f);
            if (!inside[i] || !registry || !members.test(targetX_[i]*64+targetZ_[i])) all=false;
        }
        all=all && rosterReady(ctx);
        if (!all || (samples_ && ctx.elapsedMs-lastObservation_>2000)) {
            if (samples_) emit=true;
            resetDwell();
        }
        if (all) {
            // The independent oracle must observe the actual start, not infer it
            // from a later sample's dwell counter between periodic log ticks.
            if (!samples_) { dwellAt_=ctx.elapsedMs; emit=true; }
            lastObservation_=ctx.elapsedMs; ++samples_;
        }
        const unsigned long dwell=all?ctx.elapsedMs-dwellAt_:0;
        if (all && dwell>=12000 && samples_>=13 && !complete_) {
            complete_=true; emit=true; event(ctx,"dwell_complete","entire_saved_roster_actual_cells_sustained");
        }
        if (emit) for (unsigned int i=0;i<owned_.size();++i) {
            const unsigned int* h=owned_[i].hand;
            char line[768];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO NESTREGIONS_ACTOR role=%s phase=%s world=%I64u load=%u hand=%u.%u.%u.%u.%u rosterCount=%u "
                "targetCell=%d,%d actualCell=%d,%d actualXYZ=%.9g,%.9g,%.9g fixtureXYZ=%.9g,%.9g,%.9g read=%d inTarget=%d "
                "allRosterComplete=%d allActorsInTarget=%d loadedRegistryComplete=%d nativeMember=%d dwellMs=%lu observations=%u "
                "t=%lu gameplayLive=%d nativeLoadLive=%d peerReady=%d sessionReady=%d regionsReady=%d "
                "diagnosticOnly=1 graphRepair=0 graphPass=0",
                ctx.isHost?"HOST":"JOIN",phaseName(),world_,load_,h[0],h[1],h[2],h[3],h[4],
                (unsigned int)owned_.size(),targetX_[i],targetZ_[i],cx[i],cz[i],
                actual[i].x,actual[i].y,actual[i].z,owned_[i].x,owned_[i].y,owned_[i].z,
                read[i]?1:0,inside[i]?1:0,roster?1:0,all?1:0,registry?1:0,
                registry?(members.test(targetX_[i]*64+targetZ_[i])?1:0):-1,dwell,samples_,ctx.elapsedMs,
                ctx.gameplayLive?1:0,ctx.hostLoadNativeLive?1:0,ctx.peerReady?1:0,
                ctx.pairedSessionReady?1:0,ctx.pairedWorldReady?1:0);
            line[sizeof(line)-1]=0; logLine(line);
        }
        return all;
    }
    u64 world_;
    u32 load_,initialLoad_;
    unsigned int phase_;
    bool targetsReady_,moved_,complete_,failed_,reconnectAttempted_,reconnected_;
    unsigned long dwellAt_,lastObservation_;
    unsigned int samples_;
    std::vector<FixtureMember> owned_;
    FixtureMember targets_[128];
    int targetX_[128],targetZ_[128];
    engine::ProceduralRegionRead regions_[PROCEDURAL_OBJECTS_MAX+1];
};
#endif
} // namespace
Scenario* makeProceduralScenario(const std::string& name) {
#ifdef KENSHICOOP_HARNESS
    if (name=="native_nest_regions") return new NativeNestRegionsScenario();
    if (name=="procedural_parent_identity_lifecycle") return new ProceduralParentIdentityScenario();
#endif
    if (name=="procedural_region_demand") return new ProceduralScenario(false,false,false,true);
    if (name=="procedural_beds") return new ProceduralScenario(false);
    if (name=="procedural_beds_outside_prepare") return new ProceduralScenario(true,true,true);
    if (name=="procedural_beds_outside_lifecycle") return new ProceduralScenario(true,true);
    return name=="procedural_beds_lifecycle" ? new ProceduralScenario(true) : 0;
}
} // namespace coop

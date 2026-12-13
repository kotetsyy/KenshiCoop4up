#include "ScenarioSupport.h"
#include "../game/NativeWorldItemCensus.h"
#include "../game/EngineProcedural.h"
#include <core/Functions.h>
#include <kenshi/PlayerInterface.h>
#include <kenshi/Building/Building.h>
#include <kenshi/Building/DoorStuff.h>
#include <kenshi/GameData.h>
#include <deque>
#include <kenshi/AI/AI.h>
#include <kenshi/AI/AITaskSystem.h>
#include <kenshi/Tasker.h>
#include <kenshi/CharBody.h>
#include <kenshi/CharMovement.h>
#include <kenshi/HavokCharacter.h>
#include <kenshi/NavMesh.h>
#include <algorithm>
#include <cstring>
#include <windows.h>

namespace coop { namespace {
const unsigned int visitRoom[5]={0,2069,11111,95,2594726656u};
const unsigned visitRosterCap=128;
const unsigned long visitLimitMs=40000;

void visitHand(const hand& h,unsigned int out[5]) {
    out[0]=(unsigned)h.type;out[1]=h.container;out[2]=h.containerSerial;
    out[3]=h.index;out[4]=h.serial;
}
// Opt-in, read-only witness around the engine's existing completion consumer.
// The consumer still runs exactly once; this never pops, posts, or retries a path.
typedef void (__fastcall *VisitPathCompletionFn)(NavMesh*);
VisitPathCompletionFn visitPathCompletionOriginal=0;
struct VisitPathWatch {
    NavMesh* nav;HavokCharacter* native;unsigned int hand[5],generation;
    DWORD thread,started;bool armed;
};
VisitPathWatch visitPathWatch={};
struct VisitPathResult {
    unsigned char bytes[160];unsigned int hand[5];
    const void* message;int before,after;bool captured,stable;
};
void visitCapturePathResult(NavMesh* nav,VisitPathResult* result) {
    __try {
        unsigned int actual[5];visitHand(visitPathWatch.native->handle,actual);
        if (memcmp(actual,visitPathWatch.hand,sizeof(actual))) return;
        result->before=(int)visitPathWatch.native->pathState;
        typedef MessageQueue<HavokCharacterMessage*>::Node Node;
        Node* const split=nav->completedMessages.split;
        Node* const back=nav->completedMessages.back;
        Node* node=split;
        for (unsigned n=0;node && node!=back && n<64;++n) {
            Node* next=node->next;if (!next || next==node) break;node=next;
            const unsigned char* message=reinterpret_cast<const unsigned char*>(node->value);
            if (!message) continue;
            // Native consumer resolves the full SDK hand at message+8, not five
            // packed words. Keep the result opaque; interpret only pinned images.
            visitHand(*reinterpret_cast<const hand*>(message+8),result->hand);
            if (memcmp(result->hand,visitPathWatch.hand,sizeof(result->hand))) continue;
            memcpy(result->bytes,message,sizeof(result->bytes));
            result->message=message;result->captured=true;break;
        }
        result->stable=split==nav->completedMessages.split && back==nav->completedMessages.back;
    } __except(EXCEPTION_EXECUTE_HANDLER) { result->captured=false;result->stable=false; }
}
void visitLogPathResult(VisitPathResult* result) {
    __try {
        unsigned int actual[5];visitHand(visitPathWatch.native->handle,actual);
        if (memcmp(actual,visitPathWatch.hand,sizeof(actual))) return;
        result->after=(int)visitPathWatch.native->pathState;
        char hex[321],line[1024];static const char digits[]="0123456789abcdef";
        for (unsigned n=0;n<sizeof(result->bytes);++n) {
            hex[n*2]=digits[result->bytes[n]>>4];hex[n*2+1]=digits[result->bytes[n]&15];
        }
        hex[320]=0;unsigned int word28=0,word90=0;
        memcpy(&word28,result->bytes+0x28,sizeof(word28));
        memcpy(&word90,result->bytes+0x90,sizeof(word90));
        _snprintf(line,sizeof(line)-1,
            "SCENARIO ENVVISIT PATH-RESULT observeOnly=1 originalCalls=1 queueMutations=0 commandIssued=0 generation=%u thread=%lu ageMs=%lu hand=%u,%u,%u,%u,%u native=%p message=%p before=%d after=%d captured=%d stable=%d rawWord28=%u rawWord90=%u bytes=%s",
            visitPathWatch.generation,GetCurrentThreadId(),DWORD(GetTickCount()-visitPathWatch.started),
            actual[0],actual[1],actual[2],actual[3],actual[4],visitPathWatch.native,result->message,
            result->before,result->after,result->captured?1:0,result->stable?1:0,word28,word90,hex);
        line[sizeof(line)-1]=0;logLine(line);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
void __fastcall visitPathCompletionHook(NavMesh* nav) {
    const bool observe=visitPathWatch.armed && nav==visitPathWatch.nav &&
        GetCurrentThreadId()==visitPathWatch.thread &&
        engine::groundItemIdentityGeneration()==visitPathWatch.generation &&
        DWORD(GetTickCount()-visitPathWatch.started)<1500;
    if (!observe) { visitPathCompletionOriginal(nav);return; }
    VisitPathResult result={};visitCapturePathResult(nav,&result);
    visitPathCompletionOriginal(nav);
    if (result.captured) {
        visitPathWatch.armed=false;
        if (engine::groundItemIdentityGeneration()==visitPathWatch.generation) visitLogPathResult(&result);
    }
}
bool visitPoint(float x,float y,float z) {
    return _finite(x) && _finite(y) && _finite(z) &&
        fabs(x)<10000000.0f && fabs(y)<10000000.0f && fabs(z)<10000000.0f;
}
struct VisitActor {
    Character* native;
    unsigned int local[5],canonical[5],inside[5];
    u32 owner;
    float x,y,z;
};
struct VisitRoster {
    VisitActor actors[visitRosterCap];
    unsigned count,inside,participants;
};
bool visitActorLess(const VisitActor& a,const VisitActor& b) {
    return a.owner!=b.owner?a.owner<b.owner:
        std::lexicographical_compare(a.canonical,a.canonical+5,b.canonical,b.canonical+5);
}
// A complete playerCharacters walk, never a fixed actor count or a nearby census.
// Keep the SEH frame POD-only; MSVC cannot unwind C++ temporaries inside __try.
bool visitReadRoster(const ScenarioContext& ctx,VisitRoster* out,const char** reason) {
    out->count=out->inside=out->participants=0;
    *reason="complete_current_claimed_native_player_roster_required";
    __try {
        if (!ctx.gw || !ctx.gw->player || !ctx.queryClaimedActor) return false;
        const unsigned count=(unsigned)ctx.gw->player->playerCharacters.size();
        if (!count || count>visitRosterCap) return false;
        bool owners[MAX_PLAYERS]={false};
        for (unsigned i=0;i<count;++i) {
            VisitActor& a=out->actors[i];a.native=ctx.gw->player->playerCharacters[i];
            if (!a.native || !engine::isPlayerSquad(ctx.gw,a.native) ||
                !engine::readObjectHand(a.native,a.local) || a.local[0]!=(unsigned)CHARACTER ||
                !(a.local[3] || a.local[4]) ||
                engine::resolveObjectByHand(a.local)!=a.native ||
                !ctx.queryClaimedActor(a.local,&a.owner,a.canonical) || a.owner>=MAX_PLAYERS ||
                a.canonical[0]!=(unsigned)CHARACTER || !(a.canonical[3] || a.canonical[4]) ||
                a.native->isDead() || !engine::readPos(a.native,&a.x,&a.y,&a.z) ||
                !visitPoint(a.x,a.y,a.z)) return false;
            visitHand(a.native->isInsideBuilding,a.inside);
            if (!memcmp(a.inside,visitRoom,sizeof(visitRoom))) ++out->inside;
            owners[a.owner]=true;
            for (unsigned j=0;j<i;++j) {
                const VisitActor& b=out->actors[j];
                if (a.native==b.native || !memcmp(a.local,b.local,sizeof(a.local)) ||
                    !memcmp(a.canonical,b.canonical,sizeof(a.canonical))) return false;
            }
        }
        for (unsigned owner=0;owner<MAX_PLAYERS;++owner) if (owners[owner]) ++out->participants;
        *reason="exactly_two_claimed_participants_in_complete_roster_required";
        if (ctx.localId>=MAX_PLAYERS || !owners[ctx.localId] || out->participants!=2) return false;
        if ((unsigned)ctx.gw->player->playerCharacters.size()!=count) return false;
        out->count=count;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *reason="native_player_roster_read_fault";return false; }
    std::sort(out->actors,out->actors+out->count,visitActorLess);
    return true;
}
bool visitSameRoster(const VisitRoster& a,const VisitRoster& b) {
    if (a.count!=b.count || a.participants!=b.participants) return false;
    for (unsigned i=0;i<a.count;++i) {
        const VisitActor& x=a.actors[i];const VisitActor& y=b.actors[i];
        if (x.native!=y.native || x.owner!=y.owner || memcmp(x.local,y.local,sizeof(x.local)) ||
            memcmp(x.canonical,y.canonical,sizeof(x.canonical))) return false;
    }
    return true;
}
// Uses the live virtual table waypoint, not table-top Y or an invented door point.
bool visitWaypoint(RootObject* table,const VisitActor& from,float out[3],const char** reason) {
    *reason="native_table_waypoint_unhelpful_or_implausible";
    __try {
        const Ogre::Vector3 origin(from.x,from.y,from.z);
        const Ogre::Vector3 point=table->getPositionForWaypoint(origin);
        const Ogre::Vector3 tablePosition=table->getPosition();
        if (!visitPoint(point.x,point.y,point.z) ||
            fabs(point.x-tablePosition.x)>1000.0f || fabs(point.z-tablePosition.z)>1000.0f ||
            fabs(point.y-tablePosition.y)>100.0f) return false;
        out[0]=point.x;out[1]=point.y;out[2]=point.z;return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *reason="native_table_waypoint_read_fault";return false; }
}
// The approved first leg uses the exact room's native outside-door waypoint.
// No guessed offset, nearest building, door operation or navigation mutation.
bool visitReadEntrance(const float tablePosition[3],DoorStuff** out,unsigned int identity[5],
                       float position[3],const char** reason,const unsigned int targetRoom[5]=visitRoom) {
    *reason="exact_native_room_door_and_outside_waypoint_required";
    __try {
        RootObject* room=engine::resolveObjectByHand(targetRoom);unsigned int actual[5];
        if (!room || room->getDataType()!=BUILDING || !engine::readObjectHand(room,actual) ||
            memcmp(actual,targetRoom,20)) return false;
        DoorStuff* door=static_cast<Building*>(room)->getDoor();
        if (static_cast<Building*>(room)->imADoor || !door || !door->imADoor ||
            !door->isSetupComplete || door->getDataType()!=BUILDING || door->doorParentBuilding()!=room ||
            !engine::readObjectHand(door,actual) || actual[0]!=(unsigned)BUILDING ||
            !(actual[3] || actual[4]) || engine::resolveObjectByHand(actual)!=door) return false;
        const Ogre::Vector3& p=door->getDoorPosOutside();
        if (!visitPoint(p.x,p.y,p.z) || fabs(p.x-tablePosition[0])>1000.0f ||
            fabs(p.z-tablePosition[2])>1000.0f || fabs(p.y-tablePosition[1])>100.0f) return false;
        *out=door;memcpy(identity,actual,sizeof(actual));
        position[0]=p.x;position[1]=p.y;position[2]=p.z;return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *reason="native_room_door_or_waypoint_read_fault";return false; }
}
// Location bounds alone can match while the first user move is still active.
// Observe its natural completion before submitting the second and final leg;
// never cancel, retry or replace it merely because the actor is near the door.
// Controller GOAL_REACHED remains diagnostic, not an arrival certificate.
int visitEntranceArrival(const VisitActor& actor,const float destination[3],int* controllerReached) {
    __try {
        CharMovement* movement=actor.native?actor.native->movement:0;
        AI* ai=actor.native?actor.native->ai:0;
        if (!movement || !movement->havokCharacter || !ai || ai->me!=actor.native) return -1;
        unsigned int identity[5];visitHand(movement->havokCharacter->handle,identity);
        if (memcmp(identity,actor.local,sizeof(identity))) return -1;
        if (movement->pathFailed()) return 0;
        const double dx=double(actor.x)-destination[0],dy=double(actor.y)-destination[1],
            dz=double(actor.z)-destination[2];
        if (dx*dx+dz*dz>=144.0 || fabs(dy)>=20.0) return 0;
        const hand subject(0,0,NULL_ITEM,0,0);
        const Ogre::Vector3 point(destination[0],destination[1],destination[2]);
        if (!ai->_NV_isAtLocation(subject,point)) return 0;
        AITaskSytem* tasks=ai->taskSystemAI;
        CharBody* body=actor.native->body;
        if (!tasks || !body) return -1;
        Tasker* action=body->currentAction;
        if (!tasks->orders.list.empty() || movement->currentlyMoving || !movement->officiallyStopped ||
            (action && action->taskData &&
             (action->taskData->key==MOVE_ON_FREE_WILL || action->taskData->key==MOVE_CUS_ORDERED))) return 0;
        *controllerReached=movement->isDestinationReached()?1:0;
        return 1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
// Bounded read-only snapshots of the local claimed actor; no queue walk or writes.
// The post-engine phase follows BOTH native update and replication apply, not between them.
void visitObserveTask(const char* prefix,const char* kind,Tasker* task) {
    char line[1024];
    __try {
        if (!task) _snprintf(line,sizeof(line)-1,"%s kind=%s read=1 present=0",prefix,kind);
        else {
            unsigned int subject[5];visitHand(task->subject,subject);
            _snprintf(line,sizeof(line)-1,
                "%s kind=%s read=1 present=1 task=%p data=%p key=%d subject=%u,%u,%u,%u,%u location=%.9g,%.9g,%.9g",
                prefix,kind,task,task->taskData,task->taskData?(int)task->taskData->key:-1,
                subject[0],subject[1],subject[2],subject[3],subject[4],
                task->location.x,task->location.y,task->location.z);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        _snprintf(line,sizeof(line)-1,"%s kind=%s read=0 reason=native_task_read_fault",prefix,kind);
    }
    line[sizeof(line)-1]=0;logLine(line);
}
void visitObserveNativeCommand(const ScenarioContext& ctx,const VisitActor& actor,const char* phase,
                               const float waypoint[3]) {
    char prefix[512],line[1024];
    _snprintf(prefix,sizeof(prefix)-1,
        "SCENARIO ENVVISIT COMMAND-STATE side=%s phase=%s t=%lu tick=%lu world=%I64u load=%u gen=%u thread=%lu owner=%u actor=%p local=%u,%u,%u,%u,%u canonical=%u,%u,%u,%u,%u observeOnly=1",
        ctx.isHost?"HOST":"JOIN",phase,ctx.elapsedMs,GetTickCount(),ctx.worldToken,ctx.loadId,
        engine::groundItemIdentityGeneration(),GetCurrentThreadId(),actor.owner,actor.native,
        actor.local[0],actor.local[1],actor.local[2],actor.local[3],actor.local[4],
        actor.canonical[0],actor.canonical[1],actor.canonical[2],actor.canonical[3],actor.canonical[4]);
    prefix[sizeof(prefix)-1]=0;
    __try {
        AI* ai=actor.native->ai;AITaskSytem* tasks=ai?ai->taskSystemAI:0;
        if (!tasks) _snprintf(line,sizeof(line)-1,"%s kind=AI read=1 present=0 ai=%p",prefix,ai);
        else {
            _snprintf(line,sizeof(line)-1,
                "%s kind=AI read=1 present=1 ai=%p system=%p orders=%Iu goalData=%p goalKey=%d needGOAP=%d choosingGoal=%d completed=%d impossible=%d",
                prefix,ai,tasks,tasks->orders.list.size(),tasks->currentGoal.taskData,
                tasks->currentGoal.taskData?(int)tasks->currentGoal.taskData->key:-1,
                tasks->needGOAP?1:0,tasks->choosingGoalMode?1:0,
                tasks->_taskCompletedFlag?1:0,tasks->_taskImpossibleFlag?1:0);
        }
        line[sizeof(line)-1]=0;logLine(line);
        visitObserveTask(prefix,"FIRST-ORDER",tasks && !tasks->orders.list.empty()?tasks->orders.list.front():0);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        _snprintf(line,sizeof(line)-1,"%s kind=AI read=0 reason=native_queue_read_fault",prefix);
        line[sizeof(line)-1]=0;logLine(line);
    }
    __try {
        visitObserveTask(prefix,"CURRENT-ACTION",actor.native->body?actor.native->body->currentAction:0);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        _snprintf(line,sizeof(line)-1,"%s kind=CURRENT-ACTION read=0 reason=native_body_read_fault",prefix);
        line[sizeof(line)-1]=0;logLine(line);
    }
    __try {
        CharMovement* movement=actor.native->movement;
        if (!movement) _snprintf(line,sizeof(line)-1,"%s kind=MOVEMENT read=1 present=0",prefix);
        else _snprintf(line,sizeof(line)-1,
            "%s kind=MOVEMENT read=1 present=1 movement=%p officiallyStopped=%d destination=%.9g,%.9g,%.9g pathDestination=%.9g,%.9g,%.9g moving=%d speed=%.9g pathOk=%d pathFailed=%d destinationReached=%d",
            prefix,movement,movement->officiallyStopped?1:0,
            movement->destination.x,movement->destination.y,movement->destination.z,
            movement->pathDestination.x,movement->pathDestination.y,movement->pathDestination.z,
            movement->currentlyMoving?1:0,movement->currentSpeed,
            movement->pathOk()?1:0,movement->pathFailed()?1:0,movement->isDestinationReached()?1:0);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        _snprintf(line,sizeof(line)-1,"%s kind=MOVEMENT read=0 reason=native_movement_read_fault",prefix);
    }
    line[sizeof(line)-1]=0;logLine(line);
    __try {
        NavMesh* nav=ctx.gw?ctx.gw->navmesh:0;
        const bool targetRead=waypoint && visitPoint(waypoint[0],waypoint[1],waypoint[2]);
        const Ogre::Vector3 origin(actor.x,actor.y,actor.z);
        const bool originValid=nav && nav->getPositionValid(origin);
        const bool targetValid=nav && targetRead &&
            nav->getPositionValid(Ogre::Vector3(waypoint[0],waypoint[1],waypoint[2]));
        CharMovement* movement=actor.native->movement;
        HavokCharacter* native=movement?movement->havokCharacter:0;
        // One read-only connectivity query; never submit or repair a path.
        const int route=nav && native && targetRead && !strcmp(phase,"BEFORE-CALL") ?
            nav->pathExists(native,Ogre::Vector3(waypoint[0],waypoint[1],waypoint[2])) : -2;
        _snprintf(line,sizeof(line)-1,
            "%s kind=NAVIGATION read=1 present=%d generating=%d originValid=%d targetRead=%d targetValid=%d target=%.9g,%.9g,%.9g nativeRoute=%d admission=unchanged commandIssued=0",
            prefix,nav?1:0,nav && nav->isGenerating()?1:0,originValid?1:0,
            targetRead?1:0,targetValid?1:0,targetRead?waypoint[0]:0.0f,
            targetRead?waypoint[1]:0.0f,targetRead?waypoint[2]:0.0f,route);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        _snprintf(line,sizeof(line)-1,"%s kind=NAVIGATION read=0 reason=native_navigation_read_fault admission=unchanged commandIssued=0",prefix);
    }
    line[sizeof(line)-1]=0;logLine(line);
    __try {
        CharMovement* movement=actor.native->movement;
        HavokCharacter* native=movement?movement->havokCharacter:0;
        NavMesh* nav=ctx.gw?ctx.gw->navmesh:0;
        if (!native) _snprintf(line,sizeof(line)-1,"%s kind=HAVOK read=1 present=0",prefix);
        else {
            unsigned int nativeHand[5];visitHand(native->handle,nativeHand);
            float position[4],goal[4];
            memcpy(position,&native->position,sizeof(position));
            memcpy(goal,&native->goal,sizeof(goal));
            _snprintf(line,sizeof(line)-1,
                "%s kind=HAVOK read=1 present=1 native=%p hand=%u,%u,%u,%u,%u state=%d pathState=%d currentFace=%u currentFaceValid=%d startingFace=%u radius=%.9g nativePosition=%.9g,%.9g,%.9g nativeGoal=%.9g,%.9g,%.9g admission=unchanged commandIssued=0",
                prefix,native,nativeHand[0],nativeHand[1],nativeHand[2],nativeHand[3],nativeHand[4],
                (int)native->characterState,(int)native->pathState,native->currentFace,
                nav?(nav->validateFaceKey(native->currentFace)?1:0):-1,
                native->startingFace,native->radius,position[0],position[1],position[2],
                goal[0],goal[1],goal[2]);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        _snprintf(line,sizeof(line)-1,"%s kind=HAVOK read=0 reason=native_havok_read_fault admission=unchanged commandIssued=0",prefix);
    }
    line[sizeof(line)-1]=0;logLine(line);
}
int visitQueuedOrderState(const VisitActor& actor) {
    __try {
        AI* ai=actor.native?actor.native->ai:0;
        AITaskSytem* tasks=ai?ai->taskSystemAI:0;
        return tasks?(tasks->orders.list.empty()?0:1):-1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
int visitMoveActionState(const VisitActor& actor) {
    __try {
        Tasker* task=actor.native && actor.native->body?actor.native->body->currentAction:0;
        return task && task->taskData &&
            (task->taskData->key==MOVE_ON_FREE_WILL || task->taskData->key==MOVE_CUS_ORDERED)?1:0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
typedef void (__fastcall* VisitPlayerOrderFn)(Character*,Building*,TaskType,RootObject*,bool,bool,const Ogre::Vector3*);
void visitObserveCommandBinding() {
    __try {
        const unsigned char* entry=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(
            &Character::addOrder));
        if (!entry) return;
        char line[320];_snprintf(line,sizeof(line)-1,
            "SCENARIO ENVVISIT NATIVE-BINDING observeOnly=1 api=Character::addOrder function=%p image=%p entry=%02x%02x%02x%02x%02x%02x%02x%02x commandIssued=0 admission=unchanged",
            entry,GetModuleHandle(0),entry[0],entry[1],entry[2],entry[3],entry[4],entry[5],entry[6],entry[7]);
        line[sizeof(line)-1]=0;logLine(line);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
void visitArmPathResult(const ScenarioContext& ctx,const VisitActor& actor) {
    char enabled[4]={};
    if (GetEnvironmentVariableA("KENSHICOOP_ENV_VISIT_PATH_TRACE",enabled,sizeof(enabled))!=1 || enabled[0]!='1') return;
    __try {
        NavMesh* nav=ctx.gw?ctx.gw->navmesh:0;
        HavokCharacter* native=actor.native && actor.native->movement?actor.native->movement->havokCharacter:0;
        unsigned int actual[5];if (!nav || !native) return;visitHand(native->handle,actual);
        if (memcmp(actual,actor.local,sizeof(actual))) return;
        if (!visitPathCompletionOriginal && KenshiLib::AddHook(
            KenshiLib::GetRealAddress(&NavMesh::processCompletedCharacterMessages),
            reinterpret_cast<void*>(&visitPathCompletionHook),&visitPathCompletionOriginal)!=KenshiLib::SUCCESS) return;
        if (!visitPathCompletionOriginal) return;
        visitPathWatch.nav=nav;visitPathWatch.native=native;memcpy(visitPathWatch.hand,actual,sizeof(actual));
        visitPathWatch.generation=engine::groundItemIdentityGeneration();
        visitPathWatch.thread=GetCurrentThreadId();visitPathWatch.started=GetTickCount();visitPathWatch.armed=true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
bool visitOwnedCommandActor(const ScenarioContext& ctx,const VisitActor& actor) {
    if (!ctx.gameplayLive || !ctx.pairedSessionReady || !ctx.gw || !ctx.gw->player ||
        !ctx.queryClaimedActor || ctx.localId>=MAX_PLAYERS || actor.owner!=ctx.localId || !actor.native) return false;
    unsigned int actual[5],canonical[5];u32 owner=MAX_PLAYERS;
    AI* ai=actor.native->ai;AITaskSytem* tasks=ai?ai->taskSystemAI:0;
    return engine::isPlayerSquad(ctx.gw,actor.native) && !actor.native->isDead() &&
        engine::readObjectHand(actor.native,actual) && !memcmp(actual,actor.local,sizeof(actual)) &&
        engine::resolveObjectByHand(actual)==actor.native &&
        ctx.queryClaimedActor(actual,&owner,canonical) && owner==ctx.localId &&
        !memcmp(canonical,actor.canonical,sizeof(canonical)) &&
        ai && ai->me==actor.native && tasks && tasks->me==actor.native && tasks->aiImplementation==ai;
}
bool visitMatchingPlayerOrder(AITaskSytem* tasks,const float point[3]) {
    if (!tasks || tasks->orders.list.size()!=1) return false;
    const Tasker* order=tasks->orders.list.front();
    // Native hand::isNull tests type==NULL_ITEM; the remaining words of a
    // native null subject are unspecified. Never reinterpret a packed wire hand.
    return order && order->taskData && order->taskData->key==MOVE_CUS_ORDERED &&
        order->subject.type==NULL_ITEM && order->location.x==point[0] &&
        order->location.y==point[1] && order->location.z==point[2];
}
bool visitSubmitDestination(const ScenarioContext& ctx,const VisitActor& observed,const float point[3],
                            const unsigned int destinationRoom[5]=0) {
    // PlayerInterface::playerMove dispatches MOVE_CUS_ORDERED through
    // playerMoveOrderDefault -> Character::addOrder. Character::setDestination
    // instead submits MOVE_ON_FREE_WILL, not the direct player move task.
    // Use the native per-actor entry: no selected-character/UI mutation, and let
    // it construct the full native subject hand and update destination metadata.
    Character* actor=observed.native;const char* reason="native_player_order_binding_unavailable";
    bool issued=false,accepted=false;unsigned int subject[5]={},inside[5]={};const void* function=0;
    __try {
        VisitPlayerOrderFn fn=reinterpret_cast<VisitPlayerOrderFn>(KenshiLib::GetRealAddress(&Character::addOrder));
        function=reinterpret_cast<const void*>(fn);
        if (fn) {
            RootObject* room=destinationRoom?engine::resolveObjectByHand(destinationRoom):0;
            unsigned int roomHand[5];
            const bool roomValid=!destinationRoom || (room && room->getDataType()==BUILDING &&
                !static_cast<Building*>(room)->imADoor && engine::readObjectHand(room,roomHand) &&
                !memcmp(roomHand,destinationRoom,sizeof(roomHand)));
            reason="current_locally_owned_native_order_actor_and_exact_destination_room_required";
            if (point && visitPoint(point[0],point[1],point[2]) && roomValid && visitOwnedCommandActor(ctx,observed)) {
                AITaskSytem* tasks=actor->ai->taskSystemAI;
                const unsigned generation=engine::groundItemIdentityGeneration();
                const DWORD thread=GetCurrentThreadId();
                reason="matching_native_player_order_already_present";
                if (!visitMatchingPlayerOrder(tasks,point)) {
                    const unsigned char* entry=reinterpret_cast<const unsigned char*>(fn);
                    char binding[448];_snprintf(binding,sizeof(binding)-1,
                        "SCENARIO ENVVISIT NATIVE-BINDING observeOnly=1 api=Character::addOrder actor=%p function=%p image=%p taskBefore=%d entry=%02x%02x%02x%02x%02x%02x%02x%02x commandIssued=0 noFallback=1",
                        actor,fn,GetModuleHandle(0),engine::readTaskKey(actor),
                        entry[0],entry[1],entry[2],entry[3],entry[4],entry[5],entry[6],entry[7]);
                    binding[sizeof(binding)-1]=0;logLine(binding);
                    const Ogre::Vector3 destination(point[0],point[1],point[2]);
                    visitArmPathResult(ctx,observed);
                    visitObserveNativeCommand(ctx,observed,"BEFORE-CALL",point);
                    reason="native_order_actor_changed_before_call";
                    if (visitOwnedCommandActor(ctx,observed) && actor->ai->taskSystemAI==tasks &&
                        engine::groundItemIdentityGeneration()==generation && GetCurrentThreadId()==thread) {
                        issued=true;
                        fn(actor,static_cast<Building*>(room),MOVE_CUS_ORDERED,0,false,true,&destination);
                        visitObserveNativeCommand(ctx,observed,"AFTER-CALL",point);
                        reason="exact_native_player_order_not_observed";
                        accepted=visitOwnedCommandActor(ctx,observed) && actor->ai->taskSystemAI==tasks &&
                            engine::groundItemIdentityGeneration()==generation && GetCurrentThreadId()==thread &&
                            visitMatchingPlayerOrder(tasks,point);
                        if (accepted) {
                            visitHand(tasks->orders.list.front()->subject,subject);
                            visitHand(actor->_destinationInsideBuilding,inside);
                            accepted=destinationRoom ?
                                !memcmp(inside,destinationRoom,sizeof(inside)) &&
                                    engine::resolveObjectByHand(destinationRoom)==room :
                                inside[0]==(unsigned)NULL_ITEM;
                            reason=accepted?"exact_native_player_order_queued":"native_order_destination_room_not_observed";
                        }
                    }
                }
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { accepted=false;reason="native_player_order_fault"; }
    char proof[896];_snprintf(proof,sizeof(proof)-1,
        "SCENARIO ENVVISIT NATIVE-COMMAND api=Character::addOrder side=%s actor=%p owner=%u function=%p image=%p taskType=%d shift=0 clear=1 commandIssued=%d accepted=%d exactQueuedOrder=%d subject=%u,%u,%u,%u,%u destinationInside=%u,%u,%u,%u,%u noFallback=1 arrivalAcceptance=0 reason=%s",
        ctx.isHost?"HOST":"JOIN",actor,observed.owner,function,GetModuleHandle(0),(int)MOVE_CUS_ORDERED,
        issued?1:0,accepted?1:0,accepted?1:0,subject[0],subject[1],subject[2],subject[3],subject[4],
        inside[0],inside[1],inside[2],inside[3],inside[4],reason);
    proof[sizeof(proof)-1]=0;logLine(proof);
    return accepted;
}
// Failure diagnostics only: do not start/credit the room observer or change the
// approved native walk, shared deadline, readiness, or terminal verdict.
void visitObserveFailedCensus(const ScenarioContext& ctx) {
    engine::GlobalWorldItemCensusStatus status={};
    engine::captureGlobalEnvironmentItemCandidates(ctx.gw,0,0,&status);
    char line[512];_snprintf(line,sizeof(line)-1,
        "SCENARIO ENVVISIT FAILURE-CENSUS observeOnly=1 counting=1 complete=%d closed=%d unresolved=%u physical=%u overflow=%u fault=%d unstable=%d reason=%s roomSamples=0 pickupAcceptance=0 admission=unchanged",
        status.complete?1:0,status.exactClosure?1:0,status.unresolved,status.physicalWorldItems,
        status.overflow,status.fault?1:0,status.unstable?1:0,status.reason?status.reason:"unknown");
    line[sizeof(line)-1]=0;logLine(line);
}

class EnvironmentVisitScenario:public Scenario {
public:
    explicit EnvironmentVisitScenario(bool joinPickup=false):observer_(makeEnvironmentItemsScenario("environment_items_full_room")),
        pickupObserver_(joinPickup?makeEnvironmentItemPickupObserver():0),joinPickup_(joinPickup),arrived_(false),
        world_(0),load_(0),generation_(0),gw_(0),table_(0),door_(0),thread_(0),localId_(MAX_PLAYERS),
        localIndex_(0),started_(false),observing_(false),done_(false),pass_(false),
        orders_(0),entryReached_(false),submitted_(false),camera_(false),commandWitnessPending_(false),queuedOrderSeen_(false),moveActionWitness_(0),lastLog_(0),haveLog_(false),
        ownTiming_(0),peerTiming_(0),timingSignaled_(false) {
        memset(&baseline_,0,sizeof(baseline_));memset(tablePosition_,0,sizeof(tablePosition_));
        memset(destination_,0,sizeof(destination_));memset(doorHand_,0,sizeof(doorHand_));
        memset(tableHand_,0,sizeof(tableHand_));
        memset(entryPosition_,0,sizeof(entryPosition_));
        memset(timingNonce_,0,sizeof(timingNonce_));
        visitObserveCommandBinding();
    }
    virtual ~EnvironmentVisitScenario() {
        if (ownTiming_) { ResetEvent(ownTiming_);CloseHandle(ownTiming_); }
        if (peerTiming_) CloseHandle(peerTiming_);
        delete pickupObserver_;delete observer_;
    }
    virtual const char* name() const { return joinPickup_?"environment_items_join_pickup":"environment_items_full_room_visit"; }
    virtual bool requiresPairedWorld() const { return true; }
    virtual bool readyToStart(const ScenarioContext& ctx) {
        return observer_ && observer_->readyToStart(ctx);
    }
    virtual void onGameplay(const ScenarioContext& ctx) {
        if (observer_) observer_->onGameplay(ctx);
        if (joinPickup_ && observing_ && pickupObserver_) pickupObserver_->onGameplay(ctx);
    }
    virtual void onAdmissionFailed(const ScenarioContext& ctx) {
        if (observer_) observer_->onAdmissionFailed(ctx);
        visitObserveFailedCensus(ctx);
        finish(ctx,false,"original_observer_admission_failed");
    }
    virtual void onStart(const ScenarioContext& ctx) {
        started_=true;world_=ctx.worldToken;load_=ctx.loadId;gw_=ctx.gw;
        generation_=engine::groundItemIdentityGeneration();thread_=GetCurrentThreadId();localId_=ctx.localId;
        const char* reason="paired_live_native_world_required";
        if (!openTiming(ctx)) { finish(ctx,false,"fresh_private_pair_timing_setup_failed");return; }
        if (!current(ctx) || !visitReadRoster(ctx,&baseline_,&reason) ||
            !readReportedEnvironmentTable(ctx.gw,tableHand_,&table_,tablePosition_,&reason)) {
            finish(ctx,false,reason);return;
        }
        localIndex_=baseline_.count;
        for (unsigned i=0;i<baseline_.count;++i) if (baseline_.actors[i].owner==localId_) { localIndex_=i;break; }
        if (localIndex_==baseline_.count) { finish(ctx,false,"current_locally_owned_native_actor_missing");return; }
        if (!KenshiLib::GetRealAddress(&DoorStuff::getDoorPosOutside) ||
            !KenshiLib::GetRealAddress(&AI::_NV_isAtLocation) ||
            !KenshiLib::GetRealAddress(&CharMovement::_NV_pathFailed)) {
            finish(ctx,false,"native_door_or_arrival_binding_unavailable");return;
        }
        if (!visitReadEntrance(tablePosition_,&door_,doorHand_,entryPosition_,&reason)) {
            finish(ctx,false,reason);return;
        }
        memcpy(destination_,entryPosition_,sizeof(destination_));
        VisitRoster closing;
        if (!capture(ctx,&closing,&reason)) { finish(ctx,false,reason);return; }
        logRoster(ctx,closing,"BEFORE-ORDER");
        if (!submitLeg(ctx,closing,"ENTRY",&reason)) { finish(ctx,false,reason);return; }
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (done_) return true;
        const char* reason="visit_not_started";VisitRoster roster;
        if (!started_ || !capture(ctx,&roster,&reason)) return finish(ctx,false,reason);
        if (commandWitnessPending_) {
            commandWitnessPending_=false;
            visitObserveNativeCommand(ctx,roster.actors[localIndex_],"FIRST-POST-ENGINE-APPLY",destination_);
        }
        if (queuedOrderSeen_ && visitQueuedOrderState(roster.actors[localIndex_])==0) {
            queuedOrderSeen_=false;
            visitObserveNativeCommand(ctx,roster.actors[localIndex_],"FIRST-ORDER-REMOVED",destination_);
        }
        const int moveAction=visitMoveActionState(roster.actors[localIndex_]);
        if (!moveActionWitness_ && moveAction==1) moveActionWitness_=1;
        else if (moveActionWitness_==1 && moveAction==0) {
            moveActionWitness_=2;
            visitObserveNativeCommand(ctx,roster.actors[localIndex_],"FIRST-MOVE-ACTION-END",destination_);
        }
        if (!haveLog_ || ctx.elapsedMs-lastLog_>=1000) {
            logRoster(ctx,roster,observing_?"OBSERVE":"APPROACH");lastLog_=ctx.elapsedMs;haveLog_=true;
        }
        if (!observing_) {
            if (!arrived_) {
                if (ctx.elapsedMs>=visitLimitMs) {
                    visitObserveNativeCommand(ctx,roster.actors[localIndex_],"APPROACH-DEADLINE",destination_);
                    finish(ctx,false,"normal_visit_40000ms_deadline_exceeded");
                    visitObserveFailedCensus(ctx);
                    return true;
                }
                if (!entryReached_) {
                    int controllerReached=0;
                    const int arrival=visitEntranceArrival(roster.actors[localIndex_],entryPosition_,&controllerReached);
                    if (arrival<0) return finish(ctx,false,"native_entry_arrival_read_fault");
                    if (!arrival) return false;
                    logEntrance(ctx,roster.actors[localIndex_],controllerReached);entryReached_=true;
                    if (!visitWaypoint(table_,roster.actors[localIndex_],destination_,&reason) ||
                        !submitLeg(ctx,roster,"ROOM",&reason)) return finish(ctx,false,reason);
                    // Let the ordinary engine consume the second command before
                    // crediting room entry or starting either original observer.
                    return false;
                }
                const bool eligible=roster.inside==roster.count && ctx.pairedWorldReady &&
                    observer_ && observer_->readyToStart(ctx);
                // Timing only: each process independently satisfies its native
                // admission checks. This never grants runtime or census READY.
                if (!pairTiming(ctx,eligible)) return done_;
                if (!capture(ctx,&roster,&reason)) return finish(ctx,false,reason);
                if (roster.inside!=roster.count)
                    return finish(ctx,false,"native_room_membership_changed_before_observer_start");
                arrived_=true;
                if (joinPickup_) logReady(ctx,roster);
            } else if (roster.inside!=roster.count) {
                return finish(ctx,false,"complete_native_room_membership_lost_during_source_setup");
            }
            if (joinPickup_) {
                // One owned observer retains its real sentinel/setup state across
                // reconciliation. Do not prepare a source until ordinary entry.
                if (!pickupObserver_) return finish(ctx,false,"pickup_observer_missing");
                if (ctx.elapsedMs>=(ctx.isHost?70000ul:60000ul))
                    return finish(ctx,false,"pickup_observer_admission_absolute_deadline");
                pickupObserver_->onGameplay(ctx);
                if (!pickupObserver_->readyToStart(ctx)) return false;
                if (!capture(ctx,&roster,&reason)) return finish(ctx,false,reason);
                if (roster.inside!=roster.count)
                    return finish(ctx,false,"native_room_membership_changed_before_observer_start");
            }
            observing_=true;
            logRoster(ctx,roster,"OBSERVER-START");
            if (!joinPickup_) logReady(ctx,roster);
            // Keep the ORIGINAL absolute origin and elapsed time. No per-peer rebasing:
            // ENVROOM timestamps and native clocks remain real and pairable.
            activeObserver()->onStart(ctx);
        } else if (!joinPickup_ && (!ctx.pairedWorldReady || roster.inside!=roster.count)) {
            // Fullroom parity requires continued room entry. A real pickup may
            // move the actor; its observer still proves the loaded source room,
            // complete claimed inventory roster and both conservation planes.
            return finish(ctx,false,"paired_readiness_or_complete_native_room_membership_lost");
        }
        if (activeObserver()->onTick(ctx)) return finish(ctx,activeObserver()->passed(),
            joinPickup_?(activeObserver()->passed()?"original_pickup_observer_passed":"original_pickup_observer_failed"):
            (observer_->passed()?"original_full_room_observer_passed":"original_full_room_observer_failed"));
        return false;
    }
    virtual bool passed() const { return done_ && pass_; }
    virtual unsigned long completionHoldMs() const { return activeObserver()?activeObserver()->completionHoldMs():4000; }
private:
    Scenario* observer_;
    // Admission remains read-only fullroom readiness; the separate pickup owner
    // is prepared only after the ordinary native visit and is never recreated.
    Scenario* pickupObserver_;
    bool joinPickup_,arrived_;
    Scenario* activeObserver() const { return joinPickup_?pickupObserver_:observer_; }
    void logReady(const ScenarioContext& ctx,const VisitRoster& roster) const {
            char line[768];_snprintf(line,sizeof(line)-1,
                "SCENARIO ENVVISIT READY side=%s t=%lu tick=%lu startTick=%lu world=%I64u load=%u gen=%u count=%u inside=%u participants=%u expectedParticipants=2 room=0,2069,11111,95,2594726656 rosterComplete=1 localNativeRoom=1 runtimePeerRoomAck=0 pairedWorld=1 attempts=%u submitted=1 pickupAcceptance=0 acceptance=pending",
                ctx.isHost?"HOST":"JOIN",ctx.elapsedMs,GetTickCount(),ctx.scenarioStartTick,
                world_,load_,generation_,roster.count,roster.inside,roster.participants,orders_);
            line[sizeof(line)-1]=0;logLine(line);
    }
    u64 world_;u32 load_;unsigned generation_;
    GameWorld* gw_;RootObject* table_;DoorStuff* door_;DWORD thread_;u32 localId_;unsigned localIndex_;
    VisitRoster baseline_;float tablePosition_[3],destination_[3],entryPosition_[3];
    unsigned int doorHand_[5],tableHand_[5];
    bool started_,observing_,done_,pass_;unsigned orders_;
    bool entryReached_,submitted_,camera_,commandWitnessPending_,queuedOrderSeen_;
    unsigned moveActionWitness_;
    unsigned long lastLog_;bool haveLog_;
    HANDLE ownTiming_,peerTiming_;bool timingSignaled_;char timingNonce_[33];
    void timingName(const ScenarioContext& ctx,bool own,char name[192]) const {
        const bool host=own?ctx.isHost:!ctx.isHost;
        _snprintf(name,191,"Local\\KenshiCoop.EnvVisit.%s.%I64u.%u.%s",
            timingNonce_,world_,load_,host?"HOST":"JOIN");
        name[191]=0;
    }
    bool openTiming(const ScenarioContext& ctx) {
        // Same existing private-pair convention as the native lock lifecycle:
        // a fresh runner-owned GUID, exact world/load, no default or reuse.
        if (GetEnvironmentVariableA("KENSHICOOP_ENV_VISIT_PAIR_NONCE",timingNonce_,sizeof(timingNonce_))!=32) return false;
        for (unsigned i=0;i<32;++i) {
            const char c=timingNonce_[i];
            if (!((c>='0' && c<='9') || (c>='a' && c<='f') || (c>='A' && c<='F'))) return false;
        }
        char name[192];timingName(ctx,true,name);SetLastError(ERROR_SUCCESS);
        ownTiming_=CreateEventA(0,TRUE,FALSE,name);
        return ownTiming_ && GetLastError()!=ERROR_ALREADY_EXISTS;
    }
    void logTiming(const ScenarioContext& ctx,const char* phase,bool peer) const {
        char line[512];_snprintf(line,sizeof(line)-1,
            "SCENARIO ENVVISIT BARRIER side=%s phase=%s nonce=%s t=%lu tick=%lu startTick=%lu world=%I64u load=%u own=%d peer=%d source=private_pair_timing_only runtimePeerRoomAck=0 acceptance=none",
            ctx.isHost?"HOST":"JOIN",phase,timingNonce_,ctx.elapsedMs,GetTickCount(),ctx.scenarioStartTick,
            world_,load_,timingSignaled_?1:0,peer?1:0);
        line[sizeof(line)-1]=0;logLine(line);
    }
    bool pairTiming(const ScenarioContext& ctx,bool eligible) {
        if (!eligible) {
            if (timingSignaled_) {
                if (!ResetEvent(ownTiming_)) { finish(ctx,false,"private_pair_timing_reset_failed");return false; }
                timingSignaled_=false;logTiming(ctx,"REVOKED",false);
            }
            return false;
        }
        if (!timingSignaled_) {
            if (!SetEvent(ownTiming_)) { finish(ctx,false,"private_pair_timing_signal_failed");return false; }
            timingSignaled_=true;logTiming(ctx,"CANDIDATE",false);
        }
        if (!peerTiming_) {
            char name[192];timingName(ctx,false,name);
            peerTiming_=OpenEventA(SYNCHRONIZE,FALSE,name);
            if (!peerTiming_) {
                if (GetLastError()!=ERROR_FILE_NOT_FOUND) finish(ctx,false,"private_pair_timing_open_failed");
                return false;
            }
        }
        const DWORD state=WaitForSingleObject(peerTiming_,0);
        if (state==WAIT_FAILED) { finish(ctx,false,"private_pair_timing_wait_failed");return false; }
        if (state!=WAIT_OBJECT_0) return false;
        logTiming(ctx,"MATCHED",true);return true;
    }
    bool submitLeg(const ScenarioContext& ctx,const VisitRoster& roster,const char* stage,const char** reason) {
        *reason="resolved_native_player_order_unavailable_faulted_or_not_accepted";
        if (orders_>=2) { *reason="native_visit_stage_resubmission_forbidden";return false; }
        ++orders_;submitted_=visitSubmitDestination(ctx,roster.actors[localIndex_],destination_,
            !strcmp(stage,"ROOM")?visitRoom:0);
        commandWitnessPending_=submitted_;
        queuedOrderSeen_=submitted_ && visitQueuedOrderState(roster.actors[localIndex_])==1;
        moveActionWitness_=0;
        if (!submitted_) return false;
        VisitRoster closing;
        if (!capture(ctx,&closing,reason)) return false;
        // Ordinary actor-follow only, unchanged from the single-leg route.
        if (!camera_) camera_=engine::cameraFocusOn(ctx.gw,closing.actors[localIndex_].native);
        const VisitActor& actor=closing.actors[localIndex_];char line[1024];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO ENVVISIT ORDER side=%s stage=%s t=%lu tick=%lu startTick=%lu world=%I64u load=%u gen=%u owner=%u actor=%u,%u,%u,%u,%u table=%u,%u,%u,%u,%u room=0,2069,11111,95,2594726656 door=%u,%u,%u,%u,%u waypoint=%.9g,%.9g,%.9g nativeDoorOutside=%d nativePlayerOrder=1 exactQueuedOrder=1 shift=0 attempts=%u submitted=1 cameraFollow=%d arrivalAcceptance=0 pickupAcceptance=0",
            ctx.isHost?"HOST":"JOIN",stage,ctx.elapsedMs,GetTickCount(),ctx.scenarioStartTick,
            world_,load_,generation_,localId_,actor.local[0],actor.local[1],actor.local[2],actor.local[3],actor.local[4],
            tableHand_[0],tableHand_[1],tableHand_[2],tableHand_[3],tableHand_[4],
            doorHand_[0],doorHand_[1],doorHand_[2],doorHand_[3],doorHand_[4],
            destination_[0],destination_[1],destination_[2],orders_==1?1:0,orders_,camera_?1:0);
        line[sizeof(line)-1]=0;logLine(line);return true;
    }
    void logEntrance(const ScenarioContext& ctx,const VisitActor& actor,int controllerReached) const {
        char line[1024];_snprintf(line,sizeof(line)-1,
            "SCENARIO ENVVISIT ENTRY side=%s t=%lu tick=%lu startTick=%lu world=%I64u load=%u gen=%u owner=%u actor=%u,%u,%u,%u,%u room=0,2069,11111,95,2594726656 door=%u,%u,%u,%u,%u waypoint=%.9g,%.9g,%.9g pos=%.9g,%.9g,%.9g nativeDoorOutside=1 nativeLocationReached=1 nativeControllerReached=%d nativeOrdersEmpty=1 nativeMoveIdle=1 reached=1",
            ctx.isHost?"HOST":"JOIN",ctx.elapsedMs,GetTickCount(),ctx.scenarioStartTick,
            world_,load_,generation_,localId_,actor.local[0],actor.local[1],actor.local[2],actor.local[3],actor.local[4],
            doorHand_[0],doorHand_[1],doorHand_[2],doorHand_[3],doorHand_[4],
            entryPosition_[0],entryPosition_[1],entryPosition_[2],actor.x,actor.y,actor.z,controllerReached);
        line[sizeof(line)-1]=0;logLine(line);
    }
    bool current(const ScenarioContext& ctx) const {
        // Scalar gate precedes every native read, including changed-world failures.
        return ctx.gameplayLive && ctx.pairedSessionReady && ctx.gw && ctx.gw==gw_ &&
            ctx.worldToken && ctx.worldToken==world_ && ctx.loadId && ctx.loadId==load_ &&
            ctx.localId==localId_ && GetCurrentThreadId()==thread_ &&
            engine::groundItemIdentityGeneration()==generation_;
    }
    bool capture(const ScenarioContext& ctx,VisitRoster* roster,const char** reason) const {
        *reason="world_load_generation_thread_or_paired_readiness_changed";
        if (!current(ctx)) return false;
        if (!visitReadRoster(ctx,roster,reason)) return false;
        *reason="native_player_roster_hands_owners_or_claims_changed";
        if (!visitSameRoster(baseline_,*roster)) return false;
        RootObject* table=0;float position[3];unsigned int identityTable[5];
        if (!readReportedEnvironmentTable(ctx.gw,identityTable,&table,position,reason)) return false;
        *reason="exact_native_table_identity_or_pose_changed";
        if (table!=table_ || memcmp(identityTable,tableHand_,sizeof(identityTable)) ||
            memcmp(position,tablePosition_,sizeof(position))) return false;
        DoorStuff* door=0;unsigned int identity[5];float entrance[3];
        if (!visitReadEntrance(tablePosition_,&door,identity,entrance,reason)) return false;
        *reason="exact_native_door_identity_parent_or_outside_waypoint_changed";
        if (door!=door_ || memcmp(identity,doorHand_,sizeof(identity)) ||
            memcmp(entrance,entryPosition_,sizeof(entrance))) return false;
        *reason="closing_world_load_generation_thread_or_paired_readiness_changed";
        return current(ctx);
    }
    void logRoster(const ScenarioContext& ctx,const VisitRoster& roster,const char* phase) const {
        char line[768];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO ENVVISIT ROSTER side=%s phase=%s t=%lu tick=%lu startTick=%lu world=%I64u load=%u gen=%u count=%u inside=%u participants=%u expectedParticipants=2 complete=1 room=0,2069,11111,95,2594726656 pairedWorld=%d pickupAcceptance=0",
            ctx.isHost?"HOST":"JOIN",phase,ctx.elapsedMs,GetTickCount(),ctx.scenarioStartTick,
            world_,load_,generation_,roster.count,roster.inside,roster.participants,ctx.pairedWorldReady?1:0);
        line[sizeof(line)-1]=0;logLine(line);
        for (unsigned i=0;i<roster.count;++i) {
            const VisitActor& a=roster.actors[i];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO ENVVISIT ACTOR side=%s phase=%s t=%lu ordinal=%u owner=%u local=%u,%u,%u,%u,%u canonical=%u,%u,%u,%u,%u inside=%u,%u,%u,%u,%u pos=%.9g,%.9g,%.9g exactRoom=%d live=1 claimed=1",
                ctx.isHost?"HOST":"JOIN",phase,ctx.elapsedMs,i+1,a.owner,
                a.local[0],a.local[1],a.local[2],a.local[3],a.local[4],
                a.canonical[0],a.canonical[1],a.canonical[2],a.canonical[3],a.canonical[4],
                a.inside[0],a.inside[1],a.inside[2],a.inside[3],a.inside[4],a.x,a.y,a.z,
                memcmp(a.inside,visitRoom,sizeof(visitRoom))?0:1);
            line[sizeof(line)-1]=0;logLine(line);
            bool moving=false;float speed=0;
            const bool motion=engine::readMotion(a.native,&moving,&speed);
            _snprintf(line,sizeof(line)-1,
                "SCENARIO ENVVISIT NATIVE-ACTION side=%s phase=%s t=%lu owner=%u actor=%u,%u,%u,%u,%u task=%d body=%u motionRead=%d moving=%d speed=%.9g observeOnly=1",
                ctx.isHost?"HOST":"JOIN",phase,ctx.elapsedMs,a.owner,
                a.local[0],a.local[1],a.local[2],a.local[3],a.local[4],
                engine::readTaskKey(a.native),(unsigned)engine::readBodyState(a.native),
                motion?1:0,moving?1:0,speed);
            line[sizeof(line)-1]=0;logLine(line);
        }
    }
    bool finish(const ScenarioContext& ctx,bool success,const char* reason) {
        if (done_) return true;
        // A timing candidate expires on every terminal, including admission
        // failure. A peer handle must never retain a terminated owner's signal.
        if (ownTiming_ && !ResetEvent(ownTiming_)) {
            success=false;reason="private_pair_timing_terminal_reset_failed";
        }
        timingSignaled_=false;
        Scenario* active=activeObserver();
        done_=true;pass_=success && observing_ && active && active->passed();
        char line[512];_snprintf(line,sizeof(line)-1,
            "SCENARIO ENVVISIT TERMINAL side=%s pass=%d t=%lu attempts=%u submitted=%d observerStarted=%d observerPass=%d pickupAcceptance=%d reason=%s",
            ctx.isHost?"HOST":"JOIN",pass_?1:0,ctx.elapsedMs,orders_,submitted_?1:0,
            observing_?1:0,observing_ && active && active->passed()?1:0,joinPickup_ && pass_?1:0,reason);
        line[sizeof(line)-1]=0;logLine(line);return true;
    }
};
// A separate opt-in journey. The first world point is a user-observed Squin
// ground destination, not a teleport or a fabricated sample. Every next leg is
// resolved only after ordinary native movement has streamed the destination.
class EnvironmentSquinVisitScenario:public Scenario {
public:
    EnvironmentSquinVisitScenario():observer_(makeEnvironmentItemsScenario("environment_items_squin_full_room")),
        stage_(0),world_(0),load_(0),generation_(0),gw_(0),local_(MAX_PLAYERS),started_(false),
        done_(false),pass_(false),next_(0),own_(0),peer_(0),signaled_(false) {
        memset(room_,0,sizeof(room_));memset(furnishing_,0,sizeof(furnishing_));
        memset(entrance_,0,sizeof(entrance_));memset(nonce_,0,sizeof(nonce_));
        memset(&baseline_,0,sizeof(baseline_));memset(destinations_,0,sizeof(destinations_));
    }
    virtual ~EnvironmentSquinVisitScenario() {
        if (own_) { ResetEvent(own_);CloseHandle(own_); }if (peer_) CloseHandle(peer_);delete observer_;
    }
    virtual const char* name() const { return "environment_items_squin_full_room_visit"; }
    virtual bool requiresPairedWorld() const { return true; }
    virtual bool readyToStart(const ScenarioContext& ctx) {
        VisitRoster roster;const char* reason=0;
        return ctx.gameplayLive && ctx.pairedWorldReady && ctx.worldToken && ctx.loadId &&
            visitReadRoster(ctx,&roster,&reason) && allRegion(roster,20,32);
    }
    virtual void onAdmissionFailed(const ScenarioContext& ctx) { finish(ctx,false,"initial_paired_Hub_roster_required"); }
    virtual void onStart(const ScenarioContext& ctx) {
        world_=ctx.worldToken;load_=ctx.loadId;generation_=engine::groundItemIdentityGeneration();
        gw_=ctx.gw;local_=ctx.localId;started_=true;
        const char* reason=0;
        if (!visitReadRoster(ctx,&baseline_,&reason) || !allRegion(baseline_,20,32) || !openTiming(ctx)) {
            finish(ctx,false,"initial_native_Hub_roster_or_private_pair_nonce_missing");return;
        }
        log(ctx,"START","initialRegion=20,32 destination=-62176.2,368.1,16461.9 nativeMovementOnly=1");
        if (!logActors(ctx,baseline_,"START")) { finish(ctx,false,"initial_actor_region_read_failed");return; }
        const float destination[3]={-62176.2f,368.1f,16461.9f};
        if (!submit(ctx,baseline_,destination,"TRAVEL")) finish(ctx,false,"native_travel_order_failed");
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (done_) return true;
        if (!started_ || ctx.gw!=gw_ || !ctx.gameplayLive || !ctx.pairedSessionReady ||
            ctx.worldToken!=world_ || ctx.loadId!=load_ || ctx.localId!=local_ ||
            engine::groundItemIdentityGeneration()!=generation_)
            return finish(ctx,false,"world_load_generation_or_live_session_changed");
        if (ctx.elapsedMs>=240000) return finish(ctx,false,"native_journey_240000ms_deadline");
        VisitRoster roster;const char* reason=0;
        if (!visitReadRoster(ctx,&roster,&reason) || !visitSameRoster(baseline_,roster))
            return finish(ctx,false,"complete_native_claim_roster_changed");
        if (stage_==0) {
            if (!allRegion(roster,18,35) || !localArrived(roster)) return false;
            if (ctx.elapsedMs<next_) return false;next_=ctx.elapsedMs+1000;
            RootObject* target=0;float position[3];
            if (!readStreamedSquinEnvironmentTarget(ctx,room_,furnishing_,&target,position,&reason)) return false;
            DoorStuff* door=0;unsigned int doorHand[5];
            if (!visitReadEntrance(position,&door,doorHand,entrance_,&reason,room_)) return false;
            log(ctx,"ARRIVED","region=18,35 nativeLocationReached=1 nativeOrdersEmpty=1");
            if (!logActors(ctx,roster,"ARRIVED")) return finish(ctx,false,"arrived_actor_region_read_failed");
            stage_=1;
            if (!submit(ctx,roster,entrance_,"ENTRY")) return finish(ctx,false,"native_entry_order_failed");
            return false;
        }
        if (stage_==1) {
            if (!localArrived(roster)) return false;
            RootObject* target=0;float position[3];unsigned int room[5],furnishing[5];
            if (!readStreamedSquinEnvironmentTarget(ctx,room,furnishing,&target,position,&reason) ||
                memcmp(room,room_,20) || memcmp(furnishing,furnishing_,20))
                return finish(ctx,false,"loaded_Squin_native_fixture_changed");
            log(ctx,"ENTRY","nativeLocationReached=1 nativeOrdersEmpty=1");
            stage_=2;
            if (!submit(ctx,roster,0,"ROOM",target)) return finish(ctx,false,"native_room_waypoint_order_failed");
            return false;
        }
        if (stage_==2) {
            if (ctx.elapsedMs<next_) return false;next_=ctx.elapsedMs+500;
            bool inside=true;
            for (unsigned i=0;i<roster.count;++i)
                if (memcmp(roster.actors[i].inside,room_,20)) inside=false;
            const bool eligible=inside && localArrived(roster) && ctx.pairedWorldReady &&
                observer_ && observer_->readyToStart(ctx);
            if (!pairTiming(ctx,eligible)) return done_;
            if (!eligible) return false;
            if (!logActors(ctx,roster,"READY")) return finish(ctx,false,"ready_actor_region_read_failed");
            log(ctx,"READY","region=18,35 allNativeInside=1 rosterComplete=1 pairedWorld=1 nativeLocationReached=1 nativeOrdersEmpty=1");
            stage_=3;observer_->onStart(ctx);
        }
        if (stage_==3) {
            for (unsigned i=0;i<roster.count;++i)
                if (memcmp(roster.actors[i].inside,room_,20)) return finish(ctx,false,"native_room_membership_lost");
            if (observer_->onTick(ctx)) return finish(ctx,observer_->passed(),"physical_Squin_observer_terminal");
        }
        return false;
    }
    virtual bool passed() const { return done_ && pass_; }
private:
    Scenario* observer_;unsigned stage_;u64 world_;u32 load_;unsigned generation_;GameWorld* gw_;u32 local_;
    bool started_,done_,pass_;unsigned long next_;VisitRoster baseline_;
    unsigned int room_[5],furnishing_[5];float entrance_[3],destinations_[visitRosterCap][3];
    HANDLE own_,peer_;bool signaled_;char nonce_[33];
    static bool allRegion(const VisitRoster& roster,i32 x,i32 z) {
        for (unsigned i=0;i<roster.count;++i) {
            i32 actualX=0,actualZ=0;
            if (!engine::proceduralRegionAtObject(roster.actors[i].native,&actualX,&actualZ) ||
                actualX!=x || actualZ!=z) return false;
        }return roster.count!=0;
    }
    bool localArrived(const VisitRoster& roster) const {
        bool any=false;
        for (unsigned i=0;i<roster.count;++i) if (roster.actors[i].owner==local_) {
            int reached=0;any=true;
            if (visitEntranceArrival(roster.actors[i],destinations_[i],&reached)!=1) return false;
        }return any;
    }
    bool submit(const ScenarioContext& ctx,const VisitRoster& roster,const float point[3],
            const char* phase,RootObject* waypoint=0) {
        for (unsigned i=0;i<roster.count;++i) if (roster.actors[i].owner==local_) {
            if (waypoint) {
                const char* reason=0;
                if (!visitWaypoint(waypoint,roster.actors[i],destinations_[i],&reason)) return false;
            } else memcpy(destinations_[i],point,sizeof(destinations_[i]));
            if (!visitSubmitDestination(ctx,roster.actors[i],destinations_[i],waypoint?room_:0)) return false;
            const VisitActor& a=roster.actors[i];char payload[512];
            _snprintf(payload,sizeof(payload),
                "stage=%s owner=%u actor=%u,%u,%u,%u,%u waypoint=%.9g,%.9g,%.9g nativePlayerOrder=1 exactQueuedOrder=1 taskType=29 shift=0 submitted=1 attempts=1",
                phase,a.owner,a.canonical[0],a.canonical[1],a.canonical[2],a.canonical[3],a.canonical[4],
                destinations_[i][0],destinations_[i][1],destinations_[i][2]);
            log(ctx,"ORDER",payload);
            if (stage_==0) engine::cameraFocusOn(ctx.gw,a.native);
        }return true;
    }
    bool logActors(const ScenarioContext& ctx,const VisitRoster& roster,const char* phase) const {
        for (unsigned i=0;i<roster.count;++i) {
            const VisitActor& a=roster.actors[i];i32 x=0,z=0;
            if (!engine::proceduralRegionAtObject(a.native,&x,&z)) return false;
            char payload[768];_snprintf(payload,sizeof(payload),
                "phase=%s ordinal=%u owner=%u actor=%u,%u,%u,%u,%u local=%u,%u,%u,%u,%u inside=%u,%u,%u,%u,%u region=%d,%d pos=%.9g,%.9g,%.9g live=1 claimed=1",
                phase,i+1,a.owner,a.canonical[0],a.canonical[1],a.canonical[2],a.canonical[3],a.canonical[4],
                a.local[0],a.local[1],a.local[2],a.local[3],a.local[4],
                a.inside[0],a.inside[1],a.inside[2],a.inside[3],a.inside[4],x,z,a.x,a.y,a.z);
            log(ctx,"ACTOR",payload);
        }return true;
    }
    void log(const ScenarioContext& ctx,const char* kind,const char* payload) const {
        char line[1536];_snprintf(line,sizeof(line)-1,
            "SCENARIO ENVSQUIN %s side=%s t=%lu tick=%lu startTick=%lu world=%I64u load=%u gen=%u count=%u localOwner=%u room=%u,%u,%u,%u,%u %s",
            kind,ctx.isHost?"HOST":"JOIN",ctx.elapsedMs,GetTickCount(),ctx.scenarioStartTick,
            world_,load_,generation_,baseline_.count,local_,room_[0],room_[1],room_[2],room_[3],room_[4],payload);
        line[sizeof(line)-1]=0;logLine(line);
    }
    void eventName(const ScenarioContext& ctx,bool own,char out[192]) const {
        _snprintf(out,192,"Local\\KenshiCoop.EnvSquin.%s.%I64u.%u.%s",nonce_,world_,load_,
            (own?ctx.isHost:!ctx.isHost)?"HOST":"JOIN");
    }
    bool openTiming(const ScenarioContext& ctx) {
        if (GetEnvironmentVariableA("KENSHICOOP_ENV_VISIT_PAIR_NONCE",nonce_,sizeof(nonce_))!=32) return false;
        for (unsigned i=0;i<32;++i)
            if (!((nonce_[i]>='0' && nonce_[i]<='9') || (nonce_[i]>='a' && nonce_[i]<='f') ||
                (nonce_[i]>='A' && nonce_[i]<='F'))) return false;
        char name[192];eventName(ctx,true,name);SetLastError(ERROR_SUCCESS);
        own_=CreateEventA(0,TRUE,FALSE,name);return own_ && GetLastError()!=ERROR_ALREADY_EXISTS;
    }
    bool pairTiming(const ScenarioContext& ctx,bool eligible) {
        if (!eligible) {
            if (signaled_ && !ResetEvent(own_)) finish(ctx,false,"pair_timing_reset_failed");
            signaled_=false;return false;
        }
        if (!signaled_) {
            if (!SetEvent(own_)) { finish(ctx,false,"pair_timing_signal_failed");return false; }
            signaled_=true;
        }
        if (!peer_) {
            char name[192];eventName(ctx,false,name);peer_=OpenEventA(SYNCHRONIZE,FALSE,name);
            if (!peer_) { if (GetLastError()!=ERROR_FILE_NOT_FOUND) finish(ctx,false,"pair_timing_open_failed");return false; }
        }
        const DWORD state=WaitForSingleObject(peer_,0);
        if (state==WAIT_FAILED) finish(ctx,false,"pair_timing_wait_failed");
        return state==WAIT_OBJECT_0;
    }
    bool finish(const ScenarioContext& ctx,bool success,const char* reason) {
        if (done_) return true;
        if (own_ && !ResetEvent(own_)) success=false;
        done_=true;pass_=success && stage_==3 && observer_ && observer_->passed();
        char payload[256];_snprintf(payload,sizeof(payload),"pass=%d observerStarted=%d observerPass=%d nativeMovementOnly=1 reason=%s",
            pass_?1:0,stage_==3?1:0,observer_ && observer_->passed()?1:0,reason);
        log(ctx,"TERMINAL",payload);return true;
    }
};
} // namespace
Scenario* makeEnvironmentVisitScenario(const std::string& name) {
    if (name=="environment_items_join_pickup") return new EnvironmentVisitScenario(true);
    if (name=="environment_items_squin_full_room_visit") return new EnvironmentSquinVisitScenario();
    return name=="environment_items_full_room_visit"?new EnvironmentVisitScenario():0;
}
} // namespace coop

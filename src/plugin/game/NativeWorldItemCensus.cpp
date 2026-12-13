#include "NativeWorldItemCensus.h"
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
#include "NativeEnvironmentRootState.h"
#endif
#include "../CoopLog.h"
#include <stdio.h>

#include <windows.h>
#include <float.h>
#include <string.h>
#include <core/Functions.h>
#include <kenshi/GameWorld.h>
#include <kenshi/HandleManager.h>
#include <kenshi/Item.h>
#include <kenshi/GameData.h>
#include <kenshi/ZoneManager.h>
#include <kenshi/ZoneMapContent.h>
#include <kenshi/Building/Building.h>
#include <kenshi/Character.h>
#include <kenshi/Platoon.h>
#include <kenshi/Town.h>
#include <kenshi/Faction.h>
#ifdef KENSHICOOP_NET_DIAG
#include <intrin.h>
#pragma intrinsic(_ReturnAddress)
#endif

namespace coop { namespace engine {
namespace {
enum { SLOT_LIMIT=1048576, LIVE_LIMIT=65536, SID_LIMIT=128 };
typedef RootObjectBase* (__fastcall* GetFn)(const HandleList*,const hand*);
typedef unsigned int (__fastcall* IndexFn)(const HandleList*,const hand*);
typedef bool (__fastcall* CompareFn)(const HandleList*,const hand*,const hand*);

// Complete statically matched native bodies. Only the explicitly named RIP
// displacements/external call relocation are masked; internal branches are exact.
const unsigned char itemBody[]=
    "\x8b\x41\x08\x83\xf8\x04\x74\x26\x83\xf8\x02\x74\x21\x83\xf8\x03\x74\x1c\x83\xf8\x2e\x74\x17\x83"
    "\xf8\x56\x74\x12\x83\xf8\x66\x74\x0d\x83\xf8\x6b\x74\x08\x83\xf8\x6f\x74\x03\x33\xc0\xc3\x48\x8b"
    "\x05\x00\x00\x00\x00\x48\x8b\xd1\x48\x8d\x0d\x00\x00\x00\x00\x48\xff\x60\x20";
const unsigned char getBody[]=
    "\x48\x89\x74\x24\x20\x57\x48\x83\xec\x20\x8b\x41\x10\x48\x8b\xf2\x48\x8b\xf9\x39\x42\x14\x72\x0d"
    "\x33\xc0\x48\x8b\x74\x24\x48\x48\x83\xc4\x20\x5f\xc3\xe8\x00\x00\x00\x00\x48\x85\xc0\x0f\x85\xb7"
    "\x00\x00\x00\x8b\x46\x14\x48\x89\x5c\x24\x40\x48\x8b\x5f\x08\x48\x83\x3c\xc3\x00\x0f\x84\x99\x00"
    "\x00\x00\x8b\x56\x18\x48\x8b\x4f\x40\x48\xc1\xe0\x20\x48\x0b\xd0\x48\x8b\x41\x08\x80\x78\x29\x00"
    "\x75\x18\x48\x39\x50\x18\x73\x06\x48\x8b\x40\x10\xeb\x06\x48\x8b\xc8\x48\x8b\x00\x80\x78\x29\x00"
    "\x74\xe8\x48\x8b\x47\x40\x48\x89\x4c\x24\x30\x48\x3b\xc8\x74\x0d\x48\x3b\x51\x18\x72\x07\x48\x8d"
    "\x44\x24\x30\xeb\x0a\x48\x89\x44\x24\x38\x48\x8d\x44\x24\x38\x48\x8b\x00\x48\x3b\x47\x40\x74\x3b"
    "\x8b\x48\x20\x48\x8d\x15\x00\x00\x00\x00\x48\x8b\x1c\xcb\x48\x85\xdb\x74\x04\x48\x8d\x53\x58\x4c"
    "\x8b\x0f\x4c\x8b\xc6\x48\x8b\xcf\x41\xff\x51\x60\x84\xc0\x74\x13\x48\x8b\xc3\x48\x8b\x5c\x24\x40"
    "\x48\x8b\x74\x24\x48\x48\x83\xc4\x20\x5f\xc3\x48\x8b\x5c\x24\x40\x33\xc0\x48\x8b\x74\x24\x48\x48"
    "\x83\xc4\x20\x5f\xc3";
const unsigned char baseGetBody[]=
    "\x48\x89\x5c\x24\x10\x56\x48\x83\xec\x20\x83\x7a\x08\x0b\x48\x8b\xf2\x48\x8b\xd9\x75\x0d\x33\xc0"
    "\x48\x8b\x5c\x24\x38\x48\x83\xc4\x20\x5e\xc3\x48\x8b\x01\xff\x50\x50\x3b\x43\x10\x73\xe8\x48\x63"
    "\xc8\x48\x8b\x43\x08\x48\x89\x7c\x24\x30\x48\x8b\x3c\xc8\x48\x85\xff\x74\x34\x48\x3b\x3d\x00\x00"
    "\x00\x00\x74\x2b\x48\x8b\x03\x48\x8d\x57\x58\x4c\x8b\xc6\x48\x8b\xcb\xff\x50\x60\x33\xc9\x84\xc0"
    "\x48\x0f\x45\xcf\x48\x8b\x7c\x24\x30\x48\x8b\xc1\x48\x8b\x5c\x24\x38\x48\x83\xc4\x20\x5e\xc3\x48"
    "\x8b\x7c\x24\x30\x48\x8b\x5c\x24\x38\x33\xc0\x48\x83\xc4\x20\x5e\xc3";
const unsigned char unloadBody[]=
    "\x48\x89\x5c\x24\x10\x56\x48\x83\xec\x20\x48\x8b\x01\x48\x8b\xf2\x48\x8b\xd9\xff\x50\x50\x3b\x43"
    "\x10\x77\x47\x48\x89\x7c\x24\x30\x8b\xf8\x48\x8b\x43\x08\x48\x83\x3c\xf8\x00\x74\x24\x48\x8b\x04"
    "\xf8\x48\x8d\x15\x00\x00\x00\x00\x48\x85\xc0\x74\x04\x48\x8d\x50\x58\x48\x8b\x03\x4c\x8b\xc6\x48"
    "\x8b\xcb\xff\x50\x60\x84\xc0\x74\x0c\x48\x8b\x43\x08\x48\xc7\x04\xf8\x00\x00\x00\x00\x48\x8b\x7c"
    "\x24\x30\x48\x8b\x5c\x24\x38\x48\x83\xc4\x20\x5e\xc3";
const unsigned char baseUnloadBody[]=
    "\x40\x53\x48\x83\xec\x20\x48\x8b\x01\x48\x8b\xd9\xff\x50\x50\x48\x8b\x4b\x08\x8b\xd0\x48\x8b\x05"
    "\x00\x00\x00\x00\x48\x89\x04\xd1\x48\x83\xc4\x20\x5b\xc3";
const unsigned char destroyBody[]=
    "\x40\x53\x48\x83\xec\x20\x48\x8b\x01\x48\x8b\xd9\xff\x50\x50\x8b\xd0\x48\x8b\x43\x08\x48\xc7\x04"
    "\xd0\x00\x00\x00\x00\x48\x83\xc4\x20\x5b\xc3";

bool readable(const void* ptr,size_t bytes,bool image,bool execute) {
    if (!ptr || !bytes) return false;
    const unsigned char* p=static_cast<const unsigned char*>(ptr);
    if (reinterpret_cast<size_t>(p)>~size_t(0)-bytes) return false;
    const unsigned char* end=p+bytes;
    while (p<end) {
        MEMORY_BASIC_INFORMATION m={0};
        if (VirtualQuery(p,&m,sizeof(m))!=sizeof(m) || m.State!=MEM_COMMIT ||
            (m.Protect&(PAGE_GUARD|PAGE_NOACCESS)) ||
            (image && m.AllocationBase!=GetModuleHandleW(0))) return false;
        const DWORD access=m.Protect&0xff;
        if (access!=PAGE_READONLY && access!=PAGE_READWRITE && access!=PAGE_WRITECOPY &&
            access!=PAGE_EXECUTE_READ && access!=PAGE_EXECUTE_READWRITE && access!=PAGE_EXECUTE_WRITECOPY)
            return false;
        if (execute && access!=PAGE_EXECUTE_READ && access!=PAGE_EXECUTE_READWRITE &&
            access!=PAGE_EXECUTE_WRITECOPY) return false;
        const unsigned char* next=static_cast<const unsigned char*>(m.BaseAddress)+m.RegionSize;
        if (next<=p) return false;
        p=next<end?next:end;
    }
    return true;
}
bool bodyMatches(const unsigned char* code,const unsigned char* expected,size_t bytes,
                 unsigned int relocation1,unsigned int relocation2,
                 GlobalWorldItemCensusStatus* status,const char* stage) {
    status->bindingStage=stage;status->bindingAddress=code;
    status->bindingMismatch=~0u;status->bindingExpected=status->bindingActual=0;
    if (!readable(code,bytes,true,true)) return false;
    for (unsigned int i=0;i<bytes;++i) {
        if ((i>=relocation1 && i-relocation1<4) || (i>=relocation2 && i-relocation2<4)) continue;
        if (code[i]!=expected[i]) {
            status->bindingMismatch=i;status->bindingExpected=expected[i];status->bindingActual=code[i];return false;
        }
    }
    return true;
}
const unsigned char* relative(const unsigned char* displacement) {
    int value=0;memcpy(&value,displacement,sizeof(value));
    return displacement+4+value;
}
bool nativeEntryMatches(const void* entry,const unsigned char* validatedBody) {
    const unsigned char* code=static_cast<const unsigned char*>(entry);
    // Supported native vtables store direct entries or one linker E9 thunk.
    // The destination's entire body was validated above; never chase detours.
    return code==validatedBody ||
        (readable(code,5,true,true) && code[0]==0xe9 && relative(code+1)==validatedBody);
}
struct Binding {
    const unsigned char* itemCode;
    ItemHandleList* list;
    RootObjectBase* const* sentinel;
    GetFn get;
    IndexFn index;
    CompareFn compare;
    HandleManager* characterManager;
    const unsigned char *characterTypeCode,*platoonTypeCode,*nonItemCode;
    HandleManager* buildingManager;
    const unsigned char* buildingTypeCode;
    const void* dummyVtable;
};

bool bind(Binding* b,GlobalWorldItemCensusStatus* status) {
    memset(b,0,sizeof(*b));
    b->itemCode=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&hand::getItem));
    const unsigned char* get=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&HandleList::_NV_get));
    const unsigned char* baseGet=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&HandleListBase::_NV_get));
    const unsigned char* index=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&HandleList::_NV_getIndex));
    const unsigned char* compare=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&HandleList::_NV_compareSerials));
    const unsigned char* unload=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&ItemHandleList::_NV_setUnloaded));
    const unsigned char* baseUnload=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&HandleListBase::_NV_setUnloaded));
    const unsigned char* destroy=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&HandleListBase::_NV_destroy));
    const unsigned char* add=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&HandleList::_NV_add));
    const unsigned char* existing=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&HandleList::_NV_addExisting));
    if (!bodyMatches(b->itemCode,itemBody,sizeof(itemBody)-1,49,59,status,"unsupported-hand-item-body") ||
        !bodyMatches(get,getBody,sizeof(getBody)-1,38,174,status,"unsupported-list-get-body") ||
        !bodyMatches(baseGet,baseGetBody,sizeof(baseGetBody)-1,70,~0u,status,"unsupported-base-get-body") ||
        !bodyMatches(index,reinterpret_cast<const unsigned char*>("\x8b\x42\x14\xc3"),4,~0u,~0u,status,"unsupported-index-body") ||
        !bodyMatches(compare,reinterpret_cast<const unsigned char*>("\x41\x8b\x48\x18\x39\x4a\x18\x0f\x94\xc0\xc3"),11,~0u,~0u,status,"unsupported-serial-compare-body") ||
        !bodyMatches(unload,unloadBody,sizeof(unloadBody)-1,52,~0u,status,"unsupported-item-unload-body") ||
        !bodyMatches(baseUnload,baseUnloadBody,sizeof(baseUnloadBody)-1,24,~0u,status,"unsupported-base-unload-body") ||
        !bodyMatches(destroy,destroyBody,sizeof(destroyBody)-1,~0u,~0u,status,"unsupported-destroy-body")) return false;
    // The complete get body calls base get via one linker E9 thunk on this
    // supported image. No arbitrary detour chasing or private-layout fallback.
    status->bindingStage="unsupported-base-get-call-edge";status->bindingAddress=get+37;
    const unsigned char* baseCall=relative(get+38);
    if (baseCall!=baseGet) {
        if (!readable(baseCall,5,true,true) || baseCall[0]!=0xe9 || relative(baseCall+1)!=baseGet)
            return false;
    }
    const unsigned char* list=relative(b->itemCode+59);
    status->bindingStage="unsupported-global-list-location";status->bindingAddress=list;
    if (relative(b->itemCode+49)!=list || !readable(list,sizeof(ItemHandleList),true,false)) return false;
    b->list=reinterpret_cast<ItemHandleList*>(const_cast<unsigned char*>(list));
    b->sentinel=reinterpret_cast<RootObjectBase* const*>(relative(baseGet+70));
    status->bindingStage="unsupported-native-sentinel-location";status->bindingAddress=b->sentinel;
    if (reinterpret_cast<const void*>(b->sentinel)!=relative(baseUnload+24) ||
        !readable(b->sentinel,sizeof(*b->sentinel),true,false)) return false;
    const void* const* vtable=*reinterpret_cast<const void* const* const*>(list);
    status->bindingStage="unsupported-native-list-virtuals";status->bindingAddress=vtable;
    if (!readable(vtable,13*sizeof(void*),true,false) ||
        !nativeEntryMatches(vtable[4],get) || !nativeEntryMatches(vtable[8],unload) ||
        !nativeEntryMatches(vtable[6],add) || !nativeEntryMatches(vtable[7],existing) ||
        !nativeEntryMatches(vtable[10],index) || !nativeEntryMatches(vtable[12],compare)) return false;
    b->get=reinterpret_cast<GetFn>(const_cast<unsigned char*>(get));
    b->index=reinterpret_cast<IndexFn>(const_cast<unsigned char*>(index));
    b->compare=reinterpret_cast<CompareFn>(const_cast<unsigned char*>(compare));
    status->bindingStage="supported-native-binding";
    return true;
}
bool bindGuarded(Binding* b,GlobalWorldItemCensusStatus* status) {
    __try { return bind(b,status); } __except(EXCEPTION_EXECUTE_HANDLER) { status->fault=true;return false; }
}

void copyHand(const hand& h,unsigned int out[5]) {
    out[0]=static_cast<unsigned int>(h.type);out[1]=h.container;out[2]=h.containerSerial;
    out[3]=h.index;out[4]=h.serial;
}
void digest(unsigned __int64* value,const void* data,size_t bytes) {
    const unsigned char* p=static_cast<const unsigned char*>(data);
    for (size_t i=0;i<bytes;++i) { *value^=p[i];*value*=1099511628211ui64; }
}

enum { LIFETIME_LIMIT=65536, LIFETIME_PROBES=128 };
struct Lifetime {
    RootObjectBase* object;
    unsigned __int64 retirement;
    DWORD thread;
    unsigned int identityGeneration;
};
Lifetime lifetimes[LIFETIME_LIMIT];
volatile LONG lifetimeGate=0,lifetimeFailed=0;
bool lifetimeReady=false,lifetimeAttempted=false;
unsigned int lifetimeCount=0,lifetimeActive=0;
unsigned __int64 lifetimeRevision=0;
struct LifetimeCode { intptr_t address;unsigned int size;unsigned __int64 hash; };
LifetimeCode lifetimeCode[7];
// These are the *lowered native Win64 ABI*, not C++ aggregate signatures:
// ctor R9 is the caller's 32-byte BY-VALUE hand temporary; registry aggregate
// returns use explicit RDX output, moving the object to R8. Forward unchanged.
typedef RootObjectBase* (__fastcall* RootCtorFn)(RootObjectBase*,GameData*,Faction*,const void*);
typedef void (__fastcall* RootDtorFn)(RootObjectBase*);
typedef void* (__fastcall* ListAddFn)(HandleListBase*,void*,RootObjectBase*);
typedef void* (__fastcall* ListExistingFn)(HandleListBase*,void*,RootObjectBase*,const hand*);
typedef unsigned int (__fastcall* AddToListFn)(HandleListBase*,RootObjectBase*,bool,unsigned int);
RootCtorFn rootCtorOriginal=0;
RootDtorFn rootDtorOriginal=0,objectDtorOriginal=0;
ListAddFn listAddOriginal=0;
ListExistingFn listExistingOriginal=0,baseExistingOriginal=0;
AddToListFn addToListOriginal=0;
static_assert(sizeof(hand)==32,"native lifetime observer requires Win64 SDK hand");
#ifdef KENSHICOOP_NET_DIAG
void recordLifetimeTrace(RootObjectBase* object,unsigned __int64 token,bool completed,
    bool retired,const char* operation,unsigned __int64 issued,
    const void* registry,const hand* output,const void* caller);
void logLifetimeTraceWitness(const RootObjectBase* object,unsigned int sample);
#endif

bool lockLifetimes() {
    if (InterlockedCompareExchange(&lifetimeGate,1,0)==0) return true;
    // Never wait in a native hook or lose a registration invalidation.
    InterlockedExchange(&lifetimeFailed,1);return false;
}
void unlockLifetimes() { InterlockedExchange(&lifetimeGate,0); }
Lifetime* findLifetime(RootObjectBase* object,bool insert) {
    const size_t hash=(reinterpret_cast<size_t>(object)>>4)*size_t(11400714819323198485ui64);
    for (unsigned int i=0;i<LIFETIME_PROBES;++i) {
        Lifetime& row=lifetimes[(hash+i)&(LIFETIME_LIMIT-1)];
        if (row.object==object) return &row;
        if (!row.object) {
            if (!insert) return 0;
            row.object=object;++lifetimeCount;return &row;
        }
    }
    InterlockedExchange(&lifetimeFailed,1);return 0;
}
unsigned __int64 beginLifetimeCall(RootObjectBase* object,bool unregisteredBirth=false) {
    if (!lockLifetimes()) return 0;
    unsigned __int64 token=0;
    if (object && lifetimeRevision!=~0ui64) {
        token=++lifetimeRevision;++lifetimeActive;
        Lifetime* row=findLifetime(object,false);
        // The pinned base constructor writes only its own allocation, not a
        // registry slot. Old raw aliases still name the retired registered
        // incarnation until any registration entry revokes the proof.
        if (row && !unregisteredBirth) row->retirement=0;
    } else InterlockedExchange(&lifetimeFailed,1);
    unlockLifetimes();return token;
}
void finishLifetimeCall(RootObjectBase* object,unsigned __int64 token,bool completed,bool retired,
        const char* operation,const void* registry=0,const hand* output=0,const void* caller=0) {
    if (!token) return;
    if (!lockLifetimes()) return;
    if (!completed) InterlockedExchange(&lifetimeFailed,1);
    unsigned __int64 issued=0;
    // Any intervening constructor/registration/retirement (including nested
    // address reuse) cancels this certificate. Missing observations never help.
    if (completed && retired && lifetimeReady && lifetimeActive==1 &&
        token==lifetimeRevision && !InterlockedCompareExchange(&lifetimeFailed,0,0)) {
        Lifetime* row=findLifetime(object,true);
        if (row) {
            row->retirement=token;row->thread=GetCurrentThreadId();
            row->identityGeneration=groundItemIdentityGeneration();
            issued=token;
        }
    }
#ifdef KENSHICOOP_NET_DIAG
    recordLifetimeTrace(object,token,completed,retired,operation,issued,registry,output,caller);
#else
    (void)operation;(void)issued;(void)registry;(void)output;(void)caller;
#endif
    --lifetimeActive;
    unlockLifetimes();
}
RootObjectBase* __fastcall rootCtorHook(RootObjectBase* self,GameData* data,Faction* owner,const void* valueHand) {
#ifdef KENSHICOOP_NET_DIAG
    forgetProceduralNestChildOrigin(self);
#endif
    const unsigned __int64 token=beginLifetimeCall(self,true);
    RootObjectBase* result=0;bool completed=false;
    __try { result=rootCtorOriginal(self,data,owner,valueHand);completed=true; }
    __finally { finishLifetimeCall(self,token,completed,false,"base_constructor"); }
    return result;
}
void __fastcall rootDtorHook(RootObjectBase* self) {
#ifdef KENSHICOOP_NET_DIAG
    forgetProceduralNestChildOrigin(self);
#endif
    const unsigned __int64 token=beginLifetimeCall(self);
    bool completed=false;
    __try { rootDtorOriginal(self);completed=true; }
    __finally { finishLifetimeCall(self,token,completed,true,"base_destructor"); }
}
void __fastcall objectDtorHook(RootObjectBase* self) {
#ifdef KENSHICOOP_NET_DIAG
    forgetProceduralNestChildOrigin(self);
#endif
    const unsigned __int64 token=beginLifetimeCall(self);
    bool completed=false;
    __try { objectDtorOriginal(self);completed=true; }
    __finally { finishLifetimeCall(self,token,completed,true,"object_destructor"); }
}
void* __fastcall listAddHook(HandleListBase* self,void* result,RootObjectBase* object) {
#ifdef KENSHICOOP_NET_DIAG
    forgetProceduralNestChildOrigin(object);
#endif
    const void* caller=0;
    #ifdef KENSHICOOP_NET_DIAG
    caller=_ReturnAddress();
    #endif
    const unsigned __int64 token=beginLifetimeCall(object);
    void* returned=0;bool completed=false;
    __try { returned=listAddOriginal(self,result,object);completed=true; }
    __finally { finishLifetimeCall(object,token,completed,false,"list_add",self,
        completed?static_cast<const hand*>(result):0,caller); }
    return returned;
}
void* runExisting(ListExistingFn original,HandleListBase* self,void* result,RootObjectBase* object,const hand* h) {
#ifdef KENSHICOOP_NET_DIAG
    forgetProceduralNestChildOrigin(object);
#endif
    const unsigned __int64 token=beginLifetimeCall(object);
    void* returned=0;bool completed=false;
    __try { returned=original(self,result,object,h);completed=true; }
    __finally { finishLifetimeCall(object,token,completed,false,
        original==listExistingOriginal?"list_add_existing":"base_add_existing",self,
        completed?static_cast<const hand*>(result):0); }
    return returned;
}
void* __fastcall listExistingHook(HandleListBase* self,void* result,RootObjectBase* object,const hand* h) {
    return runExisting(listExistingOriginal,self,result,object,h);
}
void* __fastcall baseExistingHook(HandleListBase* self,void* result,RootObjectBase* object,const hand* h) {
    return runExisting(baseExistingOriginal,self,result,object,h);
}
unsigned int __fastcall addToListHook(HandleListBase* self,RootObjectBase* object,bool reload,unsigned int id) {
#ifdef KENSHICOOP_NET_DIAG
    forgetProceduralNestChildOrigin(object);
#endif
    const unsigned __int64 token=beginLifetimeCall(object);
    unsigned int result=0;bool completed=false;
    __try { result=addToListOriginal(self,object,reload,id);completed=true; }
    __finally { finishLifetimeCall(object,token,completed,false,"base_add_to_list",self); }
    return result;
}
bool lifetimeBody(intptr_t address,size_t size,unsigned __int64 expected) {
    if (!readable(reinterpret_cast<const void*>(address),size,true,true)) return false;
    unsigned __int64 actual=14695981039346656037ui64;
    digest(&actual,reinterpret_cast<const void*>(address),size);
    return actual==expected;
}

#ifdef KENSHICOOP_NET_DIAG
// Independent, optional observer: it never touches lifetime records/readiness.
// Raw pointers and entry events are not identity, category, enqueue success or
// completed death. Only scalar sizes are sampled; no root or queue-node probes.
enum { WORK_ORIGIN_CAP=128, WORK_BOUNDARY_CAP=64, WORK_PENDING_CAP=8 };
typedef bool (__fastcall* WorkDestroyFn)(GameWorld*,RootObject*,bool,const char*);
WorkDestroyFn workDestroyOriginal=0;
volatile LONG workEnabled=0,workArmed=0,workMismatches=0,workRecursive=0,workFaults=0;
bool workInstallAttempted=false;
int workHook=0; // 0=not-attempted, 1=unsupported, 2=install-failed, 3=ready, 4=fault
GameWorld* workWorld=0;
DWORD workThread=0;
unsigned int workGeneration=0,workOrigins=0,workBoundaries=0,workPending=0;
unsigned __int64 workFrame=0,workLastSizes[3]={0};
bool workHaveSizes=false;
const char* workPhase="armed_after_room_end";
const char* workLastPhase="unobserved";
unsigned __int64 workLastFrame=0;
__declspec(thread) const char* workOrigin=0;
__declspec(thread) bool workDiagnosticActive=false;

// Bounded hook-return metadata only, under lifetimeGate. No native object reads,
// new hooks, allocations or certificate authority. The existing explicit process
// opt-in enables history from installation; room-only work tracing stays unchanged.
enum { LIFETIME_TRACE_CAP=32768, LIFETIME_TRACE_WITNESS_CAP=32 };
struct LifetimeTrace {
    const RootObjectBase* object;
    const char* operation;
    unsigned __int64 token,revision,issued;
    DWORD thread;
    unsigned int generation,active;
    const void* registry;
    const hand* output;
    const void* caller;
    unsigned int outputHand[5];
    bool outputCaptured;
    bool completed,retired;
};
LifetimeTrace lifetimeTrace[LIFETIME_TRACE_CAP];
unsigned int lifetimeTraceCount=0;
bool lifetimeTraceOverflow=false;
bool captureLifetimeOutput(const hand* output,unsigned int words[5]) {
    if (!output) return false;
    __try { copyHand(*output,words);return true; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void recordLifetimeTrace(RootObjectBase* object,unsigned __int64 token,bool completed,
        bool retired,const char* operation,unsigned __int64 issued,
        const void* registry,const hand* output,const void* caller) {
    if (InterlockedCompareExchange(&workEnabled,0,0)!=2) return;
    if (lifetimeTraceCount==LIFETIME_TRACE_CAP) { lifetimeTraceOverflow=true;return; }
    LifetimeTrace& event=lifetimeTrace[lifetimeTraceCount++];
    event.object=object;event.operation=operation;event.token=token;
    event.revision=lifetimeRevision;event.issued=issued;
    event.thread=GetCurrentThreadId();event.generation=groundItemIdentityGeneration();
    event.active=lifetimeActive;event.completed=completed;event.retired=retired;
    event.registry=registry;event.output=output;event.caller=caller;
    memset(event.outputHand,0,sizeof(event.outputHand));
    event.outputCaptured=captureLifetimeOutput(output,event.outputHand);
}
void logLifetimeTraceWitness(const RootObjectBase* object,unsigned int sample) {
    if (InterlockedCompareExchange(&workEnabled,0,0)!=2) return;
    unsigned int matches=0;
    for (unsigned int i=0;i<lifetimeTraceCount;++i)
        if (lifetimeTrace[i].object==object || !lifetimeTrace[i].object) ++matches;
    char line[768];_snprintf(line,sizeof(line)-1,
        "[environment-native] GLOBAL-LIFETIME-HISTORY observeOnly=1 sample=%u object=%p events=%u capacity=%u overflow=%d matches=%u rowCap=%u hookReturnsOnly=1 nativeObjectReads=0 admission=unchanged mutationAuthority=0",
        sample,object,lifetimeTraceCount,(unsigned int)LIFETIME_TRACE_CAP,
        lifetimeTraceOverflow?1:0,matches,(unsigned int)LIFETIME_TRACE_WITNESS_CAP);
    line[sizeof(line)-1]=0;logLine(line);
    unsigned int written=0;
    for (unsigned int i=0;i<lifetimeTraceCount && written<LIFETIME_TRACE_WITNESS_CAP;++i) {
        const LifetimeTrace& event=lifetimeTrace[i];
        if (event.object!=object && event.object) continue;
        ++written;
        _snprintf(line,sizeof(line)-1,
            "[environment-native] GLOBAL-LIFETIME-HISTORY-RETURN observeOnly=1 sample=%u row=%u sequence=%u object=%p operation=%s token=%I64u revision=%I64u issuedRetirement=%I64u thread=%lu generation=%u activeBeforeFinish=%u completed=%d retiredCall=%d fault=%ld list=%p output=%p outputCaptured=%d outputHand=%u,%u,%u,%u,%u caller=%p image=%p admission=unchanged mutationAuthority=0",
            sample,written,i,event.object,event.operation,event.token,event.revision,event.issued,
            event.thread,event.generation,event.active,event.completed?1:0,event.retired?1:0,
            InterlockedCompareExchange(&lifetimeFailed,0,0),event.registry,event.output,
            event.outputCaptured?1:0,event.outputHand[0],event.outputHand[1],event.outputHand[2],
            event.outputHand[3],event.outputHand[4],event.caller,GetModuleHandleW(0));
        line[sizeof(line)-1]=0;logLine(line);
    }
}

void workSizes(GameWorld* world,unsigned __int64 sizes[3]) {
    sizes[0]=static_cast<unsigned __int64>(world->killListPhase0.size());
    sizes[1]=static_cast<unsigned __int64>(world->killListPhase1.size());
    sizes[2]=static_cast<unsigned __int64>(world->killListPhase2.size());
}
bool workMatches(GameWorld* world) {
    if (InterlockedCompareExchange(&workArmed,0,0)!=1) return false;
    if (world!=workWorld || GetCurrentThreadId()!=workThread ||
        groundItemIdentityGeneration()!=workGeneration) {
        InterlockedIncrement(&workMismatches);return false;
    }
    return true;
}
// Borrow no more than 95 native bytes, only while protected by the diagnostic
// fence. Do not retain debugInfo or dereference the raw root passed to destroy.
void workDebugText(const char* text,char out[96],int* fault,int* truncated) {
    unsigned int i=0;out[0]=0;*fault=0;*truncated=0;
    if (!text) return;
    __try {
        for (;i<95;++i) {
            const unsigned char c=static_cast<unsigned char>(text[i]);
            if (!c) break;
            out[i]=(c>=32 && c<=126 && c!='"' && c!='\\')?static_cast<char>(c):'_';
        }
        if (i==95) *truncated=1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *fault=1; }
    out[i]=0;
}
void workOriginEntry(GameWorld* world,RootObject* object,bool unloaded,
                     const char* debugInfo,const void* caller) {
    if (!workMatches(world) || workOrigins>=WORK_ORIGIN_CAP) return;
    const unsigned int sample=++workOrigins;
    char text[96];int textFault=0,textTruncated=0;
    workDebugText(debugInfo,text,&textFault,&textTruncated);
    MEMORY_BASIC_INFORMATION info={0};
    const bool callerMapped=VirtualQuery(caller,&info,sizeof(info))==sizeof(info);
    const void* allocationBase=callerMapped?info.AllocationBase:0;
    const size_t callerRva=allocationBase?
        reinterpret_cast<size_t>(caller)-reinterpret_cast<size_t>(allocationBase):0;
    const bool callerNative=allocationBase && allocationBase==GetModuleHandleW(0);
    char line[1792];_snprintf(line,sizeof(line)-1,
        "[environment-native] GLOBAL-WORK-ORIGIN observeOnly=1 sample=%u cap=128 exhausted=%d world=%p thread=%lu generation=%u tick=%lu frame=%I64u phase=%s origin=%s rawObject=%p justUnloaded=%d debugInfo=\"%s\" debugFault=%d debugTruncated=%d caller=%p callerMapped=%d callerAllocationBase=%p callerRva=0x%I64x callerNative=%d boundarySamples=%u boundaryCap=64 boundaryExhausted=%d pendingSamples=%u pendingCap=8 pendingExhausted=%d mismatchesUnknown=%ld recursiveUnknown=%ld identity=unknown category=unknown event=entry-only enqueue=unknown completedDeath=unknown rootProbes=0 queueIteration=0 admission=unchanged mutationAuthority=0",
        sample,sample==WORK_ORIGIN_CAP?1:0,world,workThread,workGeneration,GetTickCount(),
        workFrame,workPhase,workOrigin?workOrigin:"unattributed",object,unloaded?1:0,
        text,textFault,textTruncated,caller,callerMapped?1:0,allocationBase,
        static_cast<unsigned __int64>(callerRva),callerNative?1:0,
        workBoundaries,workBoundaries==WORK_BOUNDARY_CAP?1:0,
        workPending,workPending==WORK_PENDING_CAP?1:0,
        InterlockedCompareExchange(&workMismatches,0,0),InterlockedCompareExchange(&workRecursive,0,0));
    line[sizeof(line)-1]=0;logLine(line);
}
void workOriginGuarded(GameWorld* world,RootObject* object,bool unloaded,
                       const char* debugInfo,const void* caller) {
    if (InterlockedCompareExchange(&workEnabled,0,0)!=2) return;
    if (workDiagnosticActive) { InterlockedIncrement(&workRecursive);return; }
    workDiagnosticActive=true;
    __try {
        __try { workOriginEntry(world,object,unloaded,debugInfo,caller); }
        __except(EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&workFaults); }
    } __finally { workDiagnosticActive=false; }
}
bool __fastcall workDestroyHook(GameWorld* world,RootObject* object,bool unloaded,const char* debugInfo) {
    const void* caller=_ReturnAddress();
    const DWORD lastError=GetLastError();
    workOriginGuarded(world,object,unloaded,debugInfo,caller);
    SetLastError(lastError);
    // Original outside diagnostic SEH: unchanged arguments/return, exactly one
    // forwarding call, no swallowed native exceptions or retirement certificate.
    return workDestroyOriginal(world,object,unloaded,debugInfo);
}
void installWorkTrace() {
    if (workInstallAttempted) return;
    workInstallAttempted=true;
    char enabled[2]={0};
    const DWORD length=GetEnvironmentVariableA("KENSHICOOP_NATIVE_WORK_TRACE",enabled,sizeof(enabled));
    InterlockedExchange(&workEnabled,length==1 && enabled[0]=='1'?2:1);
    if (InterlockedCompareExchange(&workEnabled,0,0)!=2) return;
    // Explicit typed overload, never the historic SDK comment RVA. Retained
    // supported RE_Kenshi reference: entire 3133 bytes, SHA256
    // edad6b22352e10ddc9fa6dfbe9eb5427a30db5e4e165cc480f26fd95946ddcae.
    const intptr_t address=KenshiLib::GetRealAddress(
        static_cast<bool (GameWorld::*)(RootObject*,bool,const char*)>(&GameWorld::destroy));
    workHook=1;
    if (!lifetimeBody(address,3133,0x0f11a9e415771550ui64)) return;
    workHook=2;
    if (KenshiLib::AddHook(address,(void*)&workDestroyHook,(void**)&workDestroyOriginal)==KenshiLib::SUCCESS &&
        workDestroyOriginal) workHook=3;
}
void installWorkTraceGuarded() {
    const DWORD lastError=GetLastError();
    __try { installWorkTrace(); }
    __except(EXCEPTION_EXECUTE_HANDLER) { workHook=4; }
    SetLastError(lastError);
}
void workBoundary(GameWorld* world,const char* phase) {
    if (!workMatches(world)) return;
    workPhase=phase?phase:"unknown";
    if (phase && !strcmp(phase,"pre_environment")) ++workFrame;
    if (workBoundaries>=WORK_BOUNDARY_CAP) return;
    unsigned __int64 sizes[3];workSizes(world,sizes);
    const bool changed=workHaveSizes && memcmp(sizes,workLastSizes,sizeof(sizes))!=0;
    if (workHaveSizes && !changed) {
        workLastPhase=workPhase;workLastFrame=workFrame;return;
    }
    const unsigned int sample=++workBoundaries;
    char line[1152];_snprintf(line,sizeof(line)-1,
        "[environment-native] GLOBAL-WORK-BOUNDARY observeOnly=1 sample=%u cap=64 exhausted=%d world=%p thread=%lu generation=%u tick=%lu frame=%I64u phase=%s baseline=%d changed=%d previousPhase=%s previousFrame=%I64u previous=%I64u,%I64u,%I64u current=%I64u,%I64u,%I64u originSamples=%u originCap=128 originExhausted=%d pendingSamples=%u pendingCap=8 pendingExhausted=%d mismatchesUnknown=%ld recursiveUnknown=%ld rootProbes=0 queueIteration=0 identity=unknown category=unknown admission=unchanged mutationAuthority=0",
        sample,sample==WORK_BOUNDARY_CAP?1:0,world,workThread,workGeneration,GetTickCount(),workFrame,
        workPhase,workHaveSizes?0:1,changed?1:0,workLastPhase,workLastFrame,
        workLastSizes[0],workLastSizes[1],workLastSizes[2],
        sizes[0],sizes[1],sizes[2],workOrigins,workOrigins==WORK_ORIGIN_CAP?1:0,
        workPending,workPending==WORK_PENDING_CAP?1:0,
        InterlockedCompareExchange(&workMismatches,0,0),InterlockedCompareExchange(&workRecursive,0,0));
    memcpy(workLastSizes,sizes,sizeof(sizes));workHaveSizes=true;
    workLastPhase=workPhase;workLastFrame=workFrame;
    line[sizeof(line)-1]=0;logLine(line);
}
void workPendingWitness(GameWorld* world,const GlobalWorldItemCensusStatus& s) {
    if (!workMatches(world) || workPending>=WORK_PENDING_CAP ||
        (!s.pendingMessagesBefore && !s.pendingMessagesAfter && !s.pendingKillsBefore && !s.pendingKillsAfter)) return;
    const unsigned int sample=++workPending;
    char line[1408];_snprintf(line,sizeof(line)-1,
        "[environment-native] GLOBAL-WORK-PENDING observeOnly=1 sample=%u cap=8 exhausted=%d world=%p thread=%lu generation=%u tick=%lu frame=%I64u phase=%s phaseBefore=%I64u,%I64u,%I64u phaseAfter=%I64u,%I64u,%I64u phaseObserved=%d,%d messages=%I64u,%I64u kills=%I64u,%I64u originHook=%d originArmed=1 originSamples=%u originCap=128 originExhausted=%d boundarySamples=%u boundaryCap=64 boundaryExhausted=%d mismatchesUnknown=%ld recursiveUnknown=%ld diagnosticFaultsUnknown=%ld exactClosure=%d complete=%d lifetimeReady=%d lifetimeFault=%d lifetimeActive=%u rootProbes=0 queueIteration=0 identity=unknown category=unknown admission=unchanged mutationAuthority=0",
        sample,sample==WORK_PENDING_CAP?1:0,world,workThread,workGeneration,GetTickCount(),workFrame,workPhase,
        s.pendingKillPhasesBefore[0],s.pendingKillPhasesBefore[1],s.pendingKillPhasesBefore[2],
        s.pendingKillPhasesAfter[0],s.pendingKillPhasesAfter[1],s.pendingKillPhasesAfter[2],
        s.pendingKillPhasesBeforeCaptured?1:0,s.pendingKillPhasesAfterCaptured?1:0,
        s.pendingMessagesBefore,s.pendingMessagesAfter,s.pendingKillsBefore,s.pendingKillsAfter,workHook,
        workOrigins,workOrigins==WORK_ORIGIN_CAP?1:0,workBoundaries,workBoundaries==WORK_BOUNDARY_CAP?1:0,
        InterlockedCompareExchange(&workMismatches,0,0),InterlockedCompareExchange(&workRecursive,0,0),
        InterlockedCompareExchange(&workFaults,0,0),
        s.exactClosure?1:0,s.complete?1:0,s.lifetimeObserversReady?1:0,s.lifetimeFault?1:0,s.lifetimeActive);
    line[sizeof(line)-1]=0;logLine(line);
}
void workPendingGuarded(GameWorld* world,const GlobalWorldItemCensusStatus& s) {
    if (InterlockedCompareExchange(&workEnabled,0,0)!=2 || workDiagnosticActive) return;
    const DWORD lastError=GetLastError();workDiagnosticActive=true;
    __try {
        __try { workPendingWitness(world,s); }
        __except(EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&workFaults); }
    } __finally { workDiagnosticActive=false;SetLastError(lastError); }
}
#endif

// Optional positive cross-registry route. Pin the complete actual native bodies,
// including getAnything's split unwind ranges and both switch tables. Failure
// leaves global Items usable, but cannot certify any cross-registry occurrence.
bool bindCharacterRegistry(Binding* b) {
    const intptr_t root=KenshiLib::GetRealAddress(&hand::getRootObjectBase);
    const intptr_t anything=KenshiLib::GetRealAddress(&HandleManager::getAnything);
    const intptr_t character=KenshiLib::GetRealAddress(&hand::getCharacter);
    const intptr_t platoon=KenshiLib::GetRealAddress(&hand::getPlatoon);
    const intptr_t nested=KenshiLib::GetRealAddress(&PlatoonHandleContainerList::getCharacterOrPlatoon);
    const intptr_t index=KenshiLib::GetRealAddress(&HandleContainerList::_NV_getIndex);
    const intptr_t compare=KenshiLib::GetRealAddress(&HandleContainerList::_NV_compareSerials);
    const intptr_t characterType=KenshiLib::GetRealAddress(&Character::_NV_getDataType);
    const intptr_t platoonType=KenshiLib::GetRealAddress(&Platoon::_NV_getDataType);
    const intptr_t nonItem=KenshiLib::GetRealAddress(&RootObjectBase::_NV_typeIsAnItem);
    if (!lifetimeBody(root,18,0x5c9a4db45f034f9dui64) ||
        !lifetimeBody(anything,564,0x4952799fd4d231b4ui64) ||
        !lifetimeBody(character,276,0x5e86bb49ae5437b6ui64) ||
        !lifetimeBody(platoon,37,0x3af2cb48e5063086ui64) ||
        !lifetimeBody(nested,109,0x5fd426066517bdedui64) ||
        !lifetimeBody(index,4,0x0349fbf6f0b4902dui64) ||
        !lifetimeBody(compare,11,0xc0d95c9fb196a224ui64) ||
        !lifetimeBody(characterType,6,0x31b5d0af35a4361fui64) ||
        !lifetimeBody(platoonType,6,0xbae254d462406882ui64) ||
        !lifetimeBody(nonItem,64,0x81f2f7f734f78357ui64)) return false;
    const unsigned char* rootCode=reinterpret_cast<const unsigned char*>(root);
    const unsigned char* characterCode=reinterpret_cast<const unsigned char*>(character);
    const unsigned char* platoonCode=reinterpret_cast<const unsigned char*>(platoon);
    const unsigned char* anythingCode=reinterpret_cast<const unsigned char*>(anything);
    if (!nativeEntryMatches(relative(rootCode+14),reinterpret_cast<const unsigned char*>(anything)) ||
        !nativeEntryMatches(relative(characterCode+131),reinterpret_cast<const unsigned char*>(nested)) ||
        !nativeEntryMatches(relative(anythingCode+71),reinterpret_cast<const unsigned char*>(nested)))
        return false;
    HandleManager* manager=reinterpret_cast<HandleManager*>(const_cast<unsigned char*>(relative(rootCode+6)));
    if (!readable(manager,sizeof(HandleManager),true,false) || &manager->items!=b->list ||
        relative(characterCode+126)!=reinterpret_cast<const unsigned char*>(&manager->platoons) ||
        relative(platoonCode+19)!=reinterpret_cast<const unsigned char*>(&manager->platoons) ||
        relative(platoonCode+29)!=reinterpret_cast<const unsigned char*>(&manager->platoons))
        return false;
    const unsigned char* baseGet=reinterpret_cast<const unsigned char*>(
        KenshiLib::GetRealAddress(&HandleListBase::_NV_get));
    const void* const* vtable=*reinterpret_cast<const void* const* const*>(&manager->platoons);
    if (!readable(vtable,13*sizeof(void*),true,false) ||
        !nativeEntryMatches(vtable[4],baseGet) ||
        !nativeEntryMatches(vtable[10],reinterpret_cast<const unsigned char*>(index)) ||
        !nativeEntryMatches(vtable[12],reinterpret_cast<const unsigned char*>(compare))) return false;
    b->characterManager=manager;
    b->characterTypeCode=reinterpret_cast<const unsigned char*>(characterType);
    b->platoonTypeCode=reinterpret_cast<const unsigned char*>(platoonType);
    b->nonItemCode=reinterpret_cast<const unsigned char*>(nonItem);
    return true;
}
void bindCharacterRegistryGuarded(Binding* b) {
    __try { bindCharacterRegistry(b); }
    __except(EXCEPTION_EXECUTE_HANDLER) { b->characterManager=0; }
}

// Supported native BUILDING lookup is zone-owned, not GLOBAL ItemHandleList:
// hand -> manager.zones -> HandleDummy.me -> ZoneMapContent.myHandles.
// Exact PE/map/full-body evidence: native-zone-owned-building-proof-
// 20261024T030849313344Z.json in the retained world-props fix artifacts.
bool bindBuildingRegistry(Binding* b) {
    if (!b->characterManager) return false;
    const intptr_t typed=KenshiLib::GetRealAddress(&hand::getBuilding);
    const intptr_t managerGet=KenshiLib::GetRealAddress(&HandleManager::getBuilding);
    const intptr_t objectGet=KenshiLib::GetRealAddress(&ZoneMapHandleContainerList::getObject);
    const intptr_t zoneGet=KenshiLib::GetRealAddress(&ZoneMapHandleContainerList::getZoneMap);
    const intptr_t listGet=KenshiLib::GetRealAddress(&ZoneMapHandleContainerList::getCorrectHandleList);
    const intptr_t dummyCtor=KenshiLib::GetRealAddress(&ZoneMapContent::HandleDummy::_CONSTRUCTOR);
    const intptr_t dummyType=KenshiLib::GetRealAddress(&ZoneMapContent::HandleDummy::_NV_getDataType);
    const intptr_t buildingType=KenshiLib::GetRealAddress(&RootObjectBase::_NV_getDataType);
    if (!lifetimeBody(typed,24,0xa18f46f01d0b91fcui64) ||
        !lifetimeBody(managerGet,18,0x202cdef19a9ff83bui64) ||
        !lifetimeBody(objectGet,86,0x0fadbc8625b2c9d2ui64) ||
        !lifetimeBody(zoneGet,40,0xaec9dfd5126af754ui64) ||
        !lifetimeBody(listGet,52,0xab5d548a6b14158fui64) ||
        !lifetimeBody(dummyCtor,91,0xb91da97716d79835ui64) ||
        !lifetimeBody(dummyType,6,0x711ebe83a82eba28ui64) ||
        !lifetimeBody(buildingType,8,0x3858f2a008a905b3ui64)) return false;
    const unsigned char* typedCode=reinterpret_cast<const unsigned char*>(typed);
    const unsigned char* managerCode=reinterpret_cast<const unsigned char*>(managerGet);
    const unsigned char* objectCode=reinterpret_cast<const unsigned char*>(objectGet);
    const unsigned char* anythingCode=reinterpret_cast<const unsigned char*>(
        KenshiLib::GetRealAddress(&HandleManager::getAnything));
    if (relative(typedCode+12)!=reinterpret_cast<const unsigned char*>(b->characterManager) ||
        !nativeEntryMatches(relative(typedCode+17),managerCode) ||
        !nativeEntryMatches(relative(managerCode+11),objectCode) ||
        !nativeEntryMatches(relative(anythingCode+257),objectCode) ||
        relative(objectCode+23)!=reinterpret_cast<const unsigned char*>(b->sentinel) ||
        relative(objectCode+64)!=reinterpret_cast<const unsigned char*>(b->sentinel) ||
        relative(reinterpret_cast<const unsigned char*>(zoneGet)+18)!=
            reinterpret_cast<const unsigned char*>(b->sentinel) ||
        relative(reinterpret_cast<const unsigned char*>(listGet)+18)!=
            reinterpret_cast<const unsigned char*>(b->sentinel)) return false;
    const unsigned char* baseGet=reinterpret_cast<const unsigned char*>(
        KenshiLib::GetRealAddress(&HandleListBase::_NV_get));
    const unsigned char* index=reinterpret_cast<const unsigned char*>(
        KenshiLib::GetRealAddress(&HandleContainerList::_NV_getIndex));
    const unsigned char* compare=reinterpret_cast<const unsigned char*>(
        KenshiLib::GetRealAddress(&HandleContainerList::_NV_compareSerials));
    const void* const* vtable=*reinterpret_cast<const void* const* const*>(&b->characterManager->zones);
    const void* const* dummyVtable=reinterpret_cast<const void* const*>(
        relative(reinterpret_cast<const unsigned char*>(dummyCtor)+66));
    if (!readable(vtable,13*sizeof(void*),true,false) ||
        !nativeEntryMatches(vtable[4],baseGet) ||
        !nativeEntryMatches(vtable[10],index) || !nativeEntryMatches(vtable[12],compare) ||
        !readable(dummyVtable,6*sizeof(void*),true,false) ||
        !nativeEntryMatches(dummyVtable[4],reinterpret_cast<const unsigned char*>(dummyType)) ||
        !nativeEntryMatches(dummyVtable[5],b->nonItemCode)) return false;
    b->buildingManager=b->characterManager;
    b->buildingTypeCode=reinterpret_cast<const unsigned char*>(buildingType);
    b->dummyVtable=dummyVtable;
    return true;
}
void bindBuildingRegistryGuarded(Binding* b) {
    __try { bindBuildingRegistry(b); }
    __except(EXCEPTION_EXECUTE_HANDLER) { b->buildingManager=0; }
}
bool lifetimeHooksIntact() {
    for (unsigned int i=0;i<7;++i)
        if (!lifetimeBody(lifetimeCode[i].address,lifetimeCode[i].size,lifetimeCode[i].hash)) return false;
    return true;
}
bool installLifetimes() {
    if (lifetimeAttempted) return lifetimeReady;
    lifetimeAttempted=true;
    const intptr_t ctor=KenshiLib::GetRealAddress(&RootObjectBase::_CONSTRUCTOR);
    const intptr_t dtor=KenshiLib::GetRealAddress(&RootObjectBase::_DESTRUCTOR);
    const intptr_t objectDtor=KenshiLib::GetRealAddress(&RootObject::_DESTRUCTOR);
    const intptr_t add=KenshiLib::GetRealAddress(&HandleList::_NV_add);
    const intptr_t existing=KenshiLib::GetRealAddress(&HandleList::_NV_addExisting);
    const intptr_t baseExisting=KenshiLib::GetRealAddress(&HandleListBase::_NV_addExisting);
    const intptr_t addToList=KenshiLib::GetRealAddress(&HandleListBase::addToList);
    // Complete unmodified RE_Kenshi reference bodies, including every relative
    // edge: no guessed RVA, shifted SDK comment, partial prologue or detour chase.
    const LifetimeCode code[7]={
        {ctor,186,0xe32b75c5f13c0094ui64},{dtor,68,0xed1312c107c6bc10ui64},
        {objectDtor,118,0x3422dd36ca900483ui64},{add,212,0x368bcaf9670c8ffaui64},
        {existing,402,0x814fc76c997f04acui64},{baseExisting,282,0x6e1ddfa73ee7b80aui64},
        {addToList,145,0x2dd6a2e3be28f37fui64}};
    memcpy(lifetimeCode,code,sizeof(code));
    if (!lifetimeHooksIntact()) return false;
    // Partial installation is permanent and fail-closed. Installed detours keep
    // forwarding exactly once, but can issue no retirement certificates.
    if (KenshiLib::AddHook(ctor,(void*)&rootCtorHook,(void**)&rootCtorOriginal)!=KenshiLib::SUCCESS || !rootCtorOriginal ||
        KenshiLib::AddHook(add,(void*)&listAddHook,(void**)&listAddOriginal)!=KenshiLib::SUCCESS || !listAddOriginal ||
        KenshiLib::AddHook(existing,(void*)&listExistingHook,(void**)&listExistingOriginal)!=KenshiLib::SUCCESS || !listExistingOriginal ||
        KenshiLib::AddHook(baseExisting,(void*)&baseExistingHook,(void**)&baseExistingOriginal)!=KenshiLib::SUCCESS || !baseExistingOriginal ||
        KenshiLib::AddHook(addToList,(void*)&addToListHook,(void**)&addToListOriginal)!=KenshiLib::SUCCESS || !addToListOriginal ||
        KenshiLib::AddHook(dtor,(void*)&rootDtorHook,(void**)&rootDtorOriginal)!=KenshiLib::SUCCESS || !rootDtorOriginal ||
        KenshiLib::AddHook(objectDtor,(void*)&objectDtorHook,(void**)&objectDtorOriginal)!=KenshiLib::SUCCESS || !objectDtorOriginal)
        return false;
    // Pin our installed detours as well: losing any invalidation hook must
    // invalidate every certificate before the next raw walk can consume one.
    for (unsigned int i=0;i<7;++i) {
        lifetimeCode[i].hash=14695981039346656037ui64;
        digest(&lifetimeCode[i].hash,reinterpret_cast<const void*>(lifetimeCode[i].address),lifetimeCode[i].size);
    }
    lifetimeReady=true;return true;
}
struct BuildingOwnerState {
    ZoneMapContent::HandleDummy* dummy;
    ZoneMapContent* content;
    HandleList* list;
    RootObjectBase **containerStorage,**childStorage;
    const void *containerVtable,*dummyVtable,*listVtable,*dummyData;
    unsigned int ownerHand[5],listHand[5];
    unsigned int containerMax,containerLast,childMax,childLast;
    int dummyKey;
};
struct State {
    RootObjectBase* object;
    unsigned __int64 retirement;
    const void* data;
    const void* group;
    const void* parentObject;
    const void* parentData;
    ZoneMap* zone;
    ZoneMapContent* content;
    // Native CHARACTER/PLATOON owner path, retained in both snapshots/digests.
    Platoon* platoon;
    ActivePlatoon* activePlatoon;
    HandleList* characterRegistry;
    RootObjectBase **platoonStorage,**characterStorage;
    const void *rootVtable,*platoonVtable,*ownerRegistryVtable;
    const void* platoonData;
    unsigned int platoonHand[5],containerHand[5];
    unsigned int platoonMax,platoonLast,characterMax,characterLast;
    int platoonKey;
    bool crossRegistry;
    BuildingOwnerState buildingOwner;
    unsigned int h[5],parent[5],properOwner[5],inventoryOwner[5],persistent[5];
    unsigned int slot,type,itemType;
    int validKey,quantity,floor,zoneX,zoneY;
    float x,y,z,charges,quality;
    bool item,inventory,equipped,physical,creatingPhysical,shouldPhysical,onGround;
    bool zoneLoaded,zoneLoading,contentLoaded,parentValid,finite;
    bool handCaptured;
    char sid[SID_LIMIT];
    const char* failure;
    char parentSid[SID_LIMIT];
};
// Every raw occurrence retains exact pointer/scalar closure. Global Items must
// occupy their own canonical direct slot; a positively resolved CHARACTER,
// PLATOON or BUILDING occupies its actual native owner registry's direct slot.
RootObjectBase* slotSnapshot[SLOT_LIMIT];
State liveSnapshot[LIVE_LIMIT];
volatile LONG inCapture=0;

bool rejectState(State* state,const char* reason) {
    state->failure=reason;return false;
}
bool readPlatoonState(const Binding& b,RootObjectBase* object,const hand& query,State* s) {
    if (!b.characterManager) return rejectState(s,"cross-platoon-binding-unsupported");
    if (!readable(object,sizeof(Platoon),false,false))
        return rejectState(s,"cross-platoon-root-unreadable");
    const void* const* rootVtable=*reinterpret_cast<const void* const* const*>(object);
    if (!readable(rootVtable,6*sizeof(void*),true,false) ||
        !nativeEntryMatches(rootVtable[4],b.platoonTypeCode) ||
        !nativeEntryMatches(rootVtable[5],b.nonItemCode))
        return rejectState(s,"cross-platoon-root-virtuals");
    PlatoonHandleContainerList& containers=b.characterManager->platoons;
    s->platoonStorage=containers.objects;s->platoonMax=containers.maxSize;s->platoonLast=containers.lastID;
    s->ownerRegistryVtable=*reinterpret_cast<const void* const*>(&containers);
    if (!s->platoonMax || s->platoonMax>SLOT_LIMIT || query.container>=s->platoonMax ||
        !readable(s->platoonStorage,size_t(s->platoonMax)*sizeof(RootObjectBase*),false,false) ||
        containers._NV_getIndex(query)!=query.container)
        return rejectState(s,"cross-platoon-container-shape");
    if (s->platoonStorage[query.container]!=object ||
        !containers._NV_compareSerials(query,object->handle) || containers._NV_get(query)!=object)
        return rejectState(s,"cross-platoon-canonical-identity");
    // Type34 generic and typed bodies both use this direct container get, not
    // the CHARACTER nested/death/redirect route. Invalid roots stay unresolved.
    if (object->validKey!=123456) return rejectState(s,"cross-platoon-native-key");
    RootObjectBase* generic=query.getRootObjectBase();
    unsigned int genericHand[5],typedHand[5];
    if (generic!=object) return rejectState(s,"cross-platoon-generic-roundtrip");
    copyHand(generic->getHandle(),genericHand);
    Platoon* typed=query.getPlatoon();
    if (typed!=object) return rejectState(s,"cross-platoon-typed-roundtrip");
    copyHand(typed->getHandle(),typedHand);
    if (memcmp(genericHand,s->h,sizeof(genericHand)) || memcmp(typedHand,s->h,sizeof(typedHand)))
        return rejectState(s,"cross-platoon-full-hand-roundtrip");
    s->type=static_cast<unsigned int>(object->getDataType());s->item=object->typeIsAnItem();
    s->validKey=object->validKey;s->data=object->data;s->rootVtable=rootVtable;
    s->platoon=typed;s->platoonVtable=rootVtable;s->platoonKey=s->validKey;s->platoonData=s->data;
    copyHand(object->handle,s->platoonHand);
    if (s->type!=PLATOON || s->item || s->validKey!=123456 || object->validKey!=123456 ||
        memcmp(s->platoonHand,s->h,sizeof(s->platoonHand)) ||
        *reinterpret_cast<const void* const*>(object)!=rootVtable ||
        *reinterpret_cast<const void* const*>(&containers)!=s->ownerRegistryVtable ||
        containers.objects!=s->platoonStorage || containers.maxSize!=s->platoonMax ||
        containers.lastID!=s->platoonLast || containers.objects[query.container]!=object ||
        containers._NV_getIndex(query)!=query.container ||
        !containers._NV_compareSerials(query,object->handle) || containers._NV_get(query)!=object ||
        query.getRootObjectBase()!=object || query.getPlatoon()!=object)
        return rejectState(s,"cross-platoon-closing-identity");
    unsigned int after[5];copyHand(object->handle,after);
    if (object->validKey!=123456 || memcmp(after,s->h,sizeof(after)))
        return rejectState(s,"cross-platoon-closing-hand");
    s->crossRegistry=true;return true;
}
bool readCharacterState(const Binding& b,RootObjectBase* object,const hand& query,State* s) {
    if (!b.characterManager) return rejectState(s,"cross-character-binding-unsupported");
    const void* const* rootVtable=*reinterpret_cast<const void* const* const*>(object);
    if (!readable(rootVtable,6*sizeof(void*),true,false) ||
        !nativeEntryMatches(rootVtable[4],b.characterTypeCode) ||
        !nativeEntryMatches(rootVtable[5],b.nonItemCode))
        return rejectState(s,"cross-character-root-virtuals");
    PlatoonHandleContainerList& containers=b.characterManager->platoons;
    s->platoonStorage=containers.objects;s->platoonMax=containers.maxSize;s->platoonLast=containers.lastID;
    if (!s->platoonMax || s->platoonMax>SLOT_LIMIT || query.container>=s->platoonMax ||
        !readable(s->platoonStorage,size_t(s->platoonMax)*sizeof(RootObjectBase*),false,false) ||
        containers._NV_getIndex(query)!=query.container)
        return rejectState(s,"cross-character-container-shape");
    RootObjectBase* owner=s->platoonStorage[query.container];
    if (!owner || owner==*b.sentinel || !readable(owner,sizeof(Platoon),false,false))
        return rejectState(s,"cross-character-owner-unreadable");
    const void* const* ownerVtable=*reinterpret_cast<const void* const* const*>(owner);
    if (!readable(ownerVtable,6*sizeof(void*),true,false) ||
        !nativeEntryMatches(ownerVtable[4],b.platoonTypeCode) ||
        !nativeEntryMatches(ownerVtable[5],b.nonItemCode) ||
        !containers._NV_compareSerials(query,owner->handle) || containers._NV_get(query)!=owner)
        return rejectState(s,"cross-character-owner-identity");
    copyHand(owner->handle,s->platoonHand);
    if (s->platoonHand[0]!=PLATOON || s->platoonHand[1]!=query.container ||
        s->platoonHand[2]!=query.containerSerial || owner->getDataType()!=PLATOON || owner->typeIsAnItem())
        return rejectState(s,"cross-character-owner-type");
    s->platoon=static_cast<Platoon*>(owner);s->activePlatoon=s->platoon->activePlatoon;
    if (!s->activePlatoon || !readable(s->activePlatoon,sizeof(ActivePlatoon),false,false) ||
        s->activePlatoon->me!=s->platoon)
        return rejectState(s,"cross-character-active-owner");
    s->characterRegistry=s->activePlatoon->characterHandles;
    if (!s->characterRegistry || !readable(s->characterRegistry,sizeof(HandleList),false,false))
        return rejectState(s,"cross-character-registry-unreadable");
    HandleList* list=s->characterRegistry;
    const void* const* listVtable=*reinterpret_cast<const void* const* const*>(list);
    if (!readable(listVtable,13*sizeof(void*),true,false) ||
        !nativeEntryMatches(listVtable[4],reinterpret_cast<const unsigned char*>(b.get)) ||
        !nativeEntryMatches(listVtable[10],reinterpret_cast<const unsigned char*>(b.index)) ||
        !nativeEntryMatches(listVtable[12],reinterpret_cast<const unsigned char*>(b.compare)))
        return rejectState(s,"cross-character-registry-virtuals");
    s->characterStorage=list->objects;s->characterMax=list->maxSize;s->characterLast=list->lastID;
    copyHand(list->containerHandle,s->containerHand);
    if (memcmp(s->containerHand,s->platoonHand,sizeof(s->containerHand)) ||
        !s->characterMax || s->characterMax>SLOT_LIMIT || query.index>=s->characterMax ||
        !readable(s->characterStorage,size_t(s->characterMax)*sizeof(RootObjectBase*),false,false) ||
        b.index(list,&query)!=query.index || s->characterStorage[query.index]!=object ||
        !b.compare(list,&query,&object->handle) || b.get(list,&query)!=object)
        return rejectState(s,"cross-character-canonical-identity");
    // Only after direct native owner lookup succeeded may the generic/typed
    // routes run: their failed-lookup death/redirect fallbacks are not evidence.
    if (!readable(object,sizeof(Character),false,false) ||
        static_cast<Character*>(object)->platoon!=s->activePlatoon)
        return rejectState(s,"cross-character-active-backref");
    if (object->validKey!=123456)
        return rejectState(s,"cross-character-native-key");
    RootObjectBase* generic=query.getRootObjectBase();
    unsigned int genericHand[5],typedHand[5];
    if (generic!=object) return rejectState(s,"cross-character-generic-roundtrip");
    copyHand(generic->getHandle(),genericHand);
    Character* typed=query.getCharacter();
    if (typed!=object) return rejectState(s,"cross-character-typed-roundtrip");
    copyHand(typed->getHandle(),typedHand);
    if (memcmp(genericHand,s->h,sizeof(genericHand)) || memcmp(typedHand,s->h,sizeof(typedHand)))
        return rejectState(s,"cross-character-full-hand-roundtrip");
    s->type=static_cast<unsigned int>(object->getDataType());s->item=object->typeIsAnItem();
    s->validKey=object->validKey;s->data=object->data;
    s->platoonKey=owner->validKey;s->platoonData=owner->data;
    s->rootVtable=rootVtable;s->platoonVtable=ownerVtable;s->ownerRegistryVtable=listVtable;
    unsigned int after[5],ownerAfter[5],containerAfter[5];
    copyHand(object->handle,after);copyHand(owner->handle,ownerAfter);copyHand(list->containerHandle,containerAfter);
    if (s->type!=CHARACTER || s->item || s->validKey!=123456 || object->validKey!=123456 ||
        memcmp(after,s->h,sizeof(after)) ||
        memcmp(ownerAfter,s->platoonHand,sizeof(ownerAfter)) ||
        memcmp(containerAfter,s->containerHand,sizeof(containerAfter)) ||
        containers.objects!=s->platoonStorage || containers.maxSize!=s->platoonMax ||
        containers.lastID!=s->platoonLast || containers.objects[query.container]!=owner ||
        s->platoon->activePlatoon!=s->activePlatoon || s->activePlatoon->me!=s->platoon ||
        s->activePlatoon->characterHandles!=list || static_cast<Character*>(object)->platoon!=s->activePlatoon ||
        list->objects!=s->characterStorage || list->maxSize!=s->characterMax || list->lastID!=s->characterLast ||
        list->objects[query.index]!=object || b.get(list,&query)!=object ||
        containers._NV_get(query)!=owner || query.getRootObjectBase()!=object || query.getCharacter()!=object)
        return rejectState(s,"cross-character-closing-identity");
    copyHand(object->handle,after);
    if (memcmp(after,s->h,sizeof(after))) return rejectState(s,"cross-character-closing-hand");
    s->crossRegistry=true;return true;
}
bool readBuildingState(const Binding& b,RootObjectBase* object,const hand& query,State* s) {
    if (!b.buildingManager) return rejectState(s,"cross-building-binding-unsupported");
    if (!readable(object,sizeof(Building),false,false))
        return rejectState(s,"cross-building-root-unreadable");
    const void* const* rootVtable=*reinterpret_cast<const void* const* const*>(object);
    if (!readable(rootVtable,6*sizeof(void*),true,false) ||
        !nativeEntryMatches(rootVtable[4],b.buildingTypeCode) ||
        !nativeEntryMatches(rootVtable[5],b.nonItemCode))
        return rejectState(s,"cross-building-root-virtuals");
    BuildingOwnerState& owner=s->buildingOwner;
    ZoneMapHandleContainerList& containers=b.buildingManager->zones;
    const void* const* containerVtable=*reinterpret_cast<const void* const* const*>(&containers);
    const unsigned char* baseGet=reinterpret_cast<const unsigned char*>(
        KenshiLib::GetRealAddress(&HandleListBase::_NV_get));
    const unsigned char* containerIndex=reinterpret_cast<const unsigned char*>(
        KenshiLib::GetRealAddress(&HandleContainerList::_NV_getIndex));
    const unsigned char* containerCompare=reinterpret_cast<const unsigned char*>(
        KenshiLib::GetRealAddress(&HandleContainerList::_NV_compareSerials));
    if (!readable(containerVtable,13*sizeof(void*),true,false) ||
        !nativeEntryMatches(containerVtable[4],baseGet) ||
        !nativeEntryMatches(containerVtable[10],containerIndex) ||
        !nativeEntryMatches(containerVtable[12],containerCompare))
        return rejectState(s,"cross-building-container-virtuals");
    owner.containerVtable=containerVtable;
    owner.containerStorage=containers.objects;
    owner.containerMax=containers.maxSize;owner.containerLast=containers.lastID;
    if (!owner.containerMax || owner.containerMax>SLOT_LIMIT || query.container>=owner.containerMax ||
        !readable(owner.containerStorage,size_t(owner.containerMax)*sizeof(RootObjectBase*),false,false) ||
        containers._NV_getIndex(query)!=query.container)
        return rejectState(s,"cross-building-container-shape");
    RootObjectBase* dummy=owner.containerStorage[query.container];
    if (!dummy || dummy==*b.sentinel ||
        !readable(dummy,sizeof(ZoneMapContent::HandleDummy),false,false))
        return rejectState(s,"cross-building-owner-unreadable");
    owner.dummyVtable=*reinterpret_cast<const void* const*>(dummy);
    if (owner.dummyVtable!=b.dummyVtable || dummy->validKey!=123456 ||
        !containers._NV_compareSerials(query,dummy->handle) || containers._NV_get(query)!=dummy)
        return rejectState(s,"cross-building-owner-identity");
    copyHand(dummy->handle,owner.ownerHand);
    if (owner.ownerHand[0]!=ZONE_MAP || owner.ownerHand[1]!=query.container ||
        owner.ownerHand[2]!=query.containerSerial ||
        dummy->getDataType()!=ZONE_MAP || dummy->typeIsAnItem())
        return rejectState(s,"cross-building-owner-type");
    owner.dummy=static_cast<ZoneMapContent::HandleDummy*>(dummy);
    owner.dummyKey=dummy->validKey;owner.dummyData=dummy->data;
    owner.content=owner.dummy->me;
    if (!owner.content || !readable(owner.content,sizeof(ZoneMapContent),false,false) ||
        owner.content->handleDummy!=owner.dummy)
        return rejectState(s,"cross-building-owner-backref");
    owner.list=owner.content->myHandles;
    if (!owner.list || !readable(owner.list,sizeof(HandleList),false,false))
        return rejectState(s,"cross-building-registry-unreadable");
    HandleList* list=owner.list;
    const void* const* listVtable=*reinterpret_cast<const void* const* const*>(list);
    if (!readable(listVtable,13*sizeof(void*),true,false) ||
        !nativeEntryMatches(listVtable[4],reinterpret_cast<const unsigned char*>(b.get)) ||
        !nativeEntryMatches(listVtable[10],reinterpret_cast<const unsigned char*>(b.index)) ||
        !nativeEntryMatches(listVtable[12],reinterpret_cast<const unsigned char*>(b.compare)))
        return rejectState(s,"cross-building-registry-virtuals");
    owner.listVtable=listVtable;owner.childStorage=list->objects;
    owner.childMax=list->maxSize;owner.childLast=list->lastID;
    copyHand(list->containerHandle,owner.listHand);
    if (memcmp(owner.listHand,owner.ownerHand,sizeof(owner.listHand)) ||
        !owner.childMax || owner.childMax>SLOT_LIMIT || query.index>=owner.childMax ||
        !readable(owner.childStorage,size_t(owner.childMax)*sizeof(RootObjectBase*),false,false) ||
        b.index(list,&query)!=query.index || owner.childStorage[query.index]!=object ||
        !b.compare(list,&query,&object->handle) || b.get(list,&query)!=object)
        return rejectState(s,"cross-building-canonical-identity");
    // No generic/typed lookup before the direct owner and child proofs above.
    // Neither a BUILDING type word nor a failed GLOBAL Item lookup is evidence.
    if (object->validKey!=123456 || !object->data ||
        !readable(object->data,sizeof(GameData),false,false))
        return rejectState(s,"cross-building-native-key-or-data");
    s->validKey=object->validKey;s->data=object->data;s->rootVtable=rootVtable;
    s->type=static_cast<unsigned int>(object->getDataType());s->item=object->typeIsAnItem();
    if (s->type!=BUILDING || s->item)
        return rejectState(s,"cross-building-native-type");
    RootObjectBase* generic=query.getRootObjectBase();
    if (generic!=object) return rejectState(s,"cross-building-generic-roundtrip");
    unsigned int genericHand[5],typedHand[5];
    copyHand(generic->getHandle(),genericHand);
    Building* typed=query.getBuilding();
    if (typed!=object) return rejectState(s,"cross-building-typed-roundtrip");
    copyHand(typed->getHandle(),typedHand);
    if (memcmp(genericHand,s->h,sizeof(genericHand)) || memcmp(typedHand,s->h,sizeof(typedHand)) ||
        containers.getZoneMap(query)!=owner.content || containers.getCorrectHandleList(query)!=list ||
        containers.getObject(query)!=object)
        return rejectState(s,"cross-building-full-hand-roundtrip");
    unsigned int after[5],ownerAfter[5],listAfter[5];
    copyHand(object->handle,after);copyHand(dummy->handle,ownerAfter);copyHand(list->containerHandle,listAfter);
    if (memcmp(after,s->h,sizeof(after)) || memcmp(ownerAfter,owner.ownerHand,sizeof(ownerAfter)) ||
        memcmp(listAfter,owner.listHand,sizeof(listAfter)) ||
        *reinterpret_cast<const void* const*>(object)!=rootVtable ||
        *reinterpret_cast<const void* const*>(dummy)!=owner.dummyVtable ||
        *reinterpret_cast<const void* const*>(&containers)!=owner.containerVtable ||
        *reinterpret_cast<const void* const*>(list)!=owner.listVtable ||
        !nativeEntryMatches(rootVtable[4],b.buildingTypeCode) ||
        !nativeEntryMatches(rootVtable[5],b.nonItemCode) ||
        !nativeEntryMatches(listVtable[4],reinterpret_cast<const unsigned char*>(b.get)) ||
        !nativeEntryMatches(listVtable[10],reinterpret_cast<const unsigned char*>(b.index)) ||
        !nativeEntryMatches(listVtable[12],reinterpret_cast<const unsigned char*>(b.compare)) ||
        containers.objects!=owner.containerStorage || containers.maxSize!=owner.containerMax ||
        containers.lastID!=owner.containerLast || containers.objects[query.container]!=dummy ||
        containers._NV_getIndex(query)!=query.container ||
        !containers._NV_compareSerials(query,dummy->handle) || containers._NV_get(query)!=dummy ||
        owner.dummy->me!=owner.content || owner.content->handleDummy!=owner.dummy ||
        owner.content->myHandles!=list || dummy->validKey!=123456 ||
        dummy->validKey!=owner.dummyKey || dummy->data!=owner.dummyData ||
        dummy->getDataType()!=ZONE_MAP || dummy->typeIsAnItem() ||
        list->objects!=owner.childStorage || list->maxSize!=owner.childMax || list->lastID!=owner.childLast ||
        list->objects[query.index]!=object || b.index(list,&query)!=query.index ||
        !b.compare(list,&query,&object->handle) || b.get(list,&query)!=object ||
        object->validKey!=123456 || object->data!=s->data ||
        object->getDataType()!=BUILDING || object->typeIsAnItem() ||
        containers.getZoneMap(query)!=owner.content || containers.getCorrectHandleList(query)!=list ||
        query.getRootObjectBase()!=object || query.getBuilding()!=object)
        return rejectState(s,"cross-building-closing-identity");
    copyHand(object->handle,after);copyHand(dummy->handle,ownerAfter);copyHand(list->containerHandle,listAfter);
    if (memcmp(after,s->h,sizeof(after)) || memcmp(ownerAfter,owner.ownerHand,sizeof(ownerAfter)) ||
        memcmp(listAfter,owner.listHand,sizeof(listAfter)))
        return rejectState(s,"cross-building-closing-hand");
    s->crossRegistry=true;return true;
}
bool readState(const Binding& b,RootObjectBase* object,unsigned int slot,State* s) {
    memset(s,0,sizeof(*s));s->object=object;s->slot=slot;
    // Both raw walks own lifetimeGate. A completed registered incarnation may
    // leave aliases even after its bytes host an unregistered object. Every
    // supported registration entry revokes that proof before native insertion.
    if (lifetimeReady && !lifetimeActive && !InterlockedCompareExchange(&lifetimeFailed,0,0)) {
        Lifetime* retired=findLifetime(object,false);
        if (retired && retired->retirement && retired->thread==GetCurrentThreadId() &&
            retired->identityGeneration==groundItemIdentityGeneration()) {
            s->retirement=retired->retirement;return true;
        }
    }
    if (!readable(object,sizeof(RootObjectBase),false,false)) return rejectState(s,"root-unreadable");
    const hand& h=object->getHandle();
    copyHand(h,s->h);
    s->handCaptured=true;
    if (h.type==NULL_ITEM) return rejectState(s,"null-hand");
    // Native owner routes, not coincidental GLOBAL index matches, must certify
    // every CHARACTER/PLATOON/BUILDING occurrence. The type word only selects proof.
    if (h.type==CHARACTER || h.type==PLATOON) {
        const hand query(h);
        return h.type==CHARACTER?readCharacterState(b,object,query,s):readPlatoonState(b,object,query,s);
    }
    if (h.type==BUILDING) {
        const hand query(h);
        return readBuildingState(b,object,query,s);
    }
    if (h.index>=b.list->maxSize || b.index(b.list,&h)!=h.index ||
        b.list->objects[h.index]!=object) return rejectState(s,"canonical-slot");
    if (!b.compare(b.list,&h,&object->handle)) return rejectState(s,"serial-comparison");
    if (b.get(b.list,&h)!=object) return rejectState(s,"native-list-roundtrip");
    if (h.getRootObjectBase()!=object) return rejectState(s,"generic-root-roundtrip");
    // Both serial and all other hand words must survive native roundtrip.
    unsigned int after[5];copyHand(object->getHandle(),after);
    if (memcmp(after,s->h,sizeof(after))) return rejectState(s,"full-hand-changed");
    s->validKey=object->validKey;
    s->type=static_cast<unsigned int>(object->getDataType());
    s->data=object->data;
    s->item=object->typeIsAnItem();
    if (!s->item) return true;
    if (!readable(object,sizeof(Item),false,false)) return rejectState(s,"item-unreadable");
    Item* item=static_cast<Item*>(object);
    // Native item resolution is an additional identity proof, not a type filter
    // applied before the registry walk. objectType (food/container/etc.) is kept.
    if (h.getItem()!=item) return rejectState(s,"typed-item-roundtrip");
    s->itemType=static_cast<unsigned int>(item->objectType);
    s->inventory=item->isInInventory;s->equipped=item->isEquipped;
    s->physical=item->isPhysical();s->creatingPhysical=item->creatingPhysical;
    s->shouldPhysical=item->physicalShouldExist;
    s->group=item->itemGroup;s->quantity=item->quantity;
    s->charges=item->chargesLeft;s->quality=item->quality;
    copyHand(item->isInsideBuilding,s->parent);copyHand(item->properOwner,s->properOwner);
    copyHand(item->_whosInventoryWeAreIn,s->inventoryOwner);copyHand(item->persistant,s->persistent);
    if (!item->data || !readable(item->data,sizeof(GameData),false,false) ||
        item->data->stringID.empty() || item->data->stringID.size()>=SID_LIMIT) return rejectState(s,"item-data-identity");
    memcpy(s->sid,item->data->stringID.c_str(),item->data->stringID.size());
    // Inventory/equipment/nonphysical still get exact scalar closure, but their
    // absent spatial state is legitimate, not a loaded-world candidate.
    if (s->inventory || s->equipped || !s->physical) return true;
    s->onGround=item->onGround();
    const Ogre::Vector3 position=item->getPosition();
    s->x=position.x;s->y=position.y;s->z=position.z;s->floor=item->floorNum;
    s->finite=_finite(s->x)!=0 && _finite(s->y)!=0 && _finite(s->z)!=0;
    s->parentValid=item->isInsideBuilding.type==NULL_ITEM;
    if (!s->parentValid) {
        Building* parent=item->isInsideBuilding.getBuilding();
        unsigned int actual[5]={0};
        if (parent) {
            copyHand(parent->getHandle(),actual);
            s->parentObject=parent;s->parentData=parent->data;
            if (!parent->data || !readable(parent->data,sizeof(GameData),false,false) ||
                parent->data->stringID.empty() || parent->data->stringID.size()>=SID_LIMIT) return rejectState(s,"parent-data-identity");
            memcpy(s->parentSid,parent->data->stringID.c_str(),parent->data->stringID.size());
        }
        s->parentValid=parent && !memcmp(actual,s->parent,sizeof(actual));
    }
    s->zone=item->getZoneMapLocation();
    if (s->zone) {
        s->zoneLoaded=s->zone->isLoadedMT();s->zoneLoading=s->zone->isBeingLoadedMT();
        s->content=s->zone->mapContent;s->zoneX=s->zone->coordinates.x;s->zoneY=s->zone->coordinates.y;
        s->contentLoaded=s->content && s->content->loaded;
    }
    copyHand(item->getHandle(),after);
    if (memcmp(after,s->h,sizeof(after)) || b.get(b.list,&h)!=object)
        return rejectState(s,"closing-item-roundtrip");
    return true;
}
bool readStateGuarded(const Binding& b,RootObjectBase* object,unsigned int slot,State* s,bool* fault) {
    __try { return readState(b,object,slot,s); }
    __except(EXCEPTION_EXECUTE_HANDLER) { *fault=true;return rejectState(s,"native-read-fault"); }
}

void capturePass(GameWorld* gw,const Binding& b,GroundItemRow* rows,unsigned int capacity,
                 GlobalWorldItemCensusStatus* s,bool closing,const void* observedGroup) {
    unsigned int live=0;
    unsigned __int64& ids=closing?s->identityDigestAfter:s->identityDigestBefore;
    unsigned __int64& states=closing?s->stateDigestAfter:s->stateDigestBefore;
    ids=states=14695981039346656037ui64;
    for (unsigned int i=0;i<s->maxSize;++i) {
        RootObjectBase* object=b.list->objects[i];
        digest(&ids,&i,sizeof(i));digest(&ids,&object,sizeof(object));
        if (closing) {
            ++s->closingSlotsVisited;
            if (slotSnapshot[i]!=object) { ++s->changedSlots;continue; }
        } else { ++s->slotsVisited;slotSnapshot[i]=object; }
        if (!object) { if (!closing) ++s->nullNonliveSlots;continue; }
        // Restore reserves logical IDs with one shared UNLOADED_NOT_DEAD
        // marker. It is not an Item pointer or proof that a saved object died.
        // Its exact value/storage and every target slot are closed below.
        if (object==s->sentinelValue) {
            if (!closing) ++s->sentinelSlots;
            continue;
        }
        if (closing) ++s->closingLiveSlots;else ++s->liveSlots;
        if (live>=LIVE_LIMIT) { if (!closing) ++s->liveOverflow;continue; }
        State current;
        State* observed=closing?&current:&liveSnapshot[live];
        if (!readStateGuarded(b,object,i,observed,&s->fault)) {
            ++s->unresolved;++s->identityConflicts;
            if (!closing && !s->firstIdentityFailure) {
                s->firstIdentityFailure=observed->failure;
                s->firstFailureObject=object;s->firstFailureSlot=i;
                memcpy(s->firstFailureHand,observed->h,sizeof(s->firstFailureHand));
                s->firstFailureHandCaptured=observed->handCaptured;
                __try {
                    if (readable(object,sizeof(RootObjectBase),false,false)) {
                        const hand& h=object->getHandle();
                        s->firstFailureNativeMatch=b.get(b.list,&h)==object?1:0;
                        if (h.type!=CHARACTER && h.type!=PLATOON && h.type!=BUILDING)
                            s->firstFailureGenericMatch=h.getRootObjectBase()==object?1:0;
                    }
                } __except(EXCEPTION_EXECUTE_HANDLER) {}
            }
            // Preserve the slot in snapshot order even when state is unreadable.
            ++live;continue;
        }
        digest(&ids,observed->h,sizeof(observed->h));
        digest(&states,observed,sizeof(*observed));
        if (observed->retirement) {
            if (closing) {
                ++s->closingRetiredAliases;
                if (memcmp(observed,&liveSnapshot[live],sizeof(*observed))) ++s->changedStates;
            } else {
                ++s->retiredAliases;
                if (!s->firstRetirement) {
                    s->firstRetiredObject=object;s->firstRetiredSlot=i;s->firstRetirement=observed->retirement;
                }
            }
            ++live;continue;
        }
        if (observed->crossRegistry) {
            if (closing) {
                ++s->closingCrossRegistryAliases;
                if (memcmp(observed,&liveSnapshot[live],sizeof(*observed))) ++s->changedStates;
            } else {
                if (!s->crossRegistryAliases) {
                    s->firstCrossRegistrySlot=i;s->firstCrossRegistryObject=object;
                    s->firstCrossRegistryOwner=observed->type==BUILDING?
                        static_cast<const void*>(observed->buildingOwner.dummy):observed->platoon;
                    s->firstCrossRegistryList=observed->type==BUILDING?
                        observed->buildingOwner.list:observed->type==PLATOON?
                        static_cast<const void*>(&b.characterManager->platoons):observed->characterRegistry;
                    memcpy(s->firstCrossRegistryHand,observed->h,sizeof(s->firstCrossRegistryHand));
                    memcpy(s->firstCrossRegistryOwnerHand,observed->type==BUILDING?
                        observed->buildingOwner.ownerHand:observed->platoonHand,sizeof(s->firstCrossRegistryOwnerHand));
                }
                ++s->crossRegistryAliases;++s->nonItems;
            }
            ++live;continue;
        }
        // Backref evidence must include inventory/equipment/nonphysical Items,
        // not just the spatial candidates emitted below. Count canonical slots.
        if (observedGroup && observed->item && i==observed->h[3] && observed->group==observedGroup) {
            if (closing) ++s->closingGroupMatches;
            else {
                ++s->groupMatches;
                if (s->groupMemberRows<8) {
                    GlobalWorldItemGroupMember& member=s->groupMembers[s->groupMemberRows++];
                    memcpy(member.hand,observed->h,sizeof(member.hand));
                    memcpy(member.sid,observed->sid,sizeof(member.sid));
                    member.inventory=observed->inventory;member.equipped=observed->equipped;
                    member.physical=observed->physical;member.creatingPhysical=observed->creatingPhysical;
                    member.shouldPhysical=observed->shouldPhysical;
                }
            }
        }
        if (closing) {
            if (memcmp(observed,&liveSnapshot[live],sizeof(*observed))) ++s->changedStates;
            ++live;continue;
        }
        ++live;
        if (i!=observed->h[3]) { ++s->canonicalAliases;continue; }
        if (!observed->item) { ++s->nonItems;continue; }
        ++s->itemSlots;
        if (observed->creatingPhysical || (observed->shouldPhysical && !observed->physical)) ++s->queuedItems;
        if (observed->inventory) { ++s->inventoryItems;continue; }
        if (observed->equipped) { ++s->equippedItems;continue; }
        if (!observed->physical) { ++s->nonphysicalItems;continue; }
        ++s->physicalWorldItems;
        if (!observed->finite) { ++s->nonFinite;++s->unresolved;continue; }
        if (!observed->parentValid) { ++s->unresolved;continue; }
        if (!observed->zone || !observed->zoneLoaded) { ++s->unloadedZones;continue; }
        if (observed->zoneLoading) { ++s->loadingZones;continue; }
        if (!observed->contentLoaded) { ++s->noContentZones;continue; }
        if (observed->onGround) ++s->groundItems;else ++s->notGround;
        if (s->written>=capacity) { ++s->overflow;continue; }
        GroundItemRow& row=rows[s->written++];memset(&row,0,sizeof(row));
        memcpy(row.hand,observed->h,sizeof(row.hand));
        row.zoneX=observed->zoneX;row.zoneY=observed->zoneY;row.floor=observed->floor;
        row.x=observed->x;row.y=observed->y;row.z=observed->z;row.nativeOnGround=observed->onGround;
    }
    (void)gw;
}

void lookupIdentityWitness(const Binding& b,const RootObjectBase* root,
        unsigned int queryHand[5],int* captured,RootObjectBase** native,int* completed) {
    const hand query(root->handle);
    copyHand(query,queryHand);*captured=1;
    *native=b.get(b.list,&query);*completed=1;
}
// A readable nonnull raw slot need not still own a RootObject lifetime:
// native add can leave old aliases, while destroy clears only the current
// index. Never classify a failed roundtrip as absence from these bytes.
void logIdentityWitness(const Binding& b,const GlobalWorldItemCensusStatus& s) {
    static unsigned int emitted=0;
    if (!s.firstIdentityFailure || s.unstable || emitted>=4) return;
    ++emitted;
    const RootObjectBase* root=static_cast<const RootObjectBase*>(s.firstFailureObject);
    const bool canonicalSelected=s.firstFailureHandCaptured && s.firstFailureHand[3]<s.maxSize;
    RootObjectBase* canonical=canonicalSelected?slotSnapshot[s.firstFailureHand[3]]:0;
    RootObjectBase* native=0;
    const void *rootVtable=0,*canonicalVtable=0;
    int rootKey=0,canonicalKey=0,rootReadable=0,canonicalReadable=0,nativeRead=0;
    int rootFault=0,canonicalFault=0,nativeFault=0,queryCaptured=0;
    unsigned int canonicalHand[5]={0},queryHand[5]={0},occurrences=0;
    for (unsigned int i=0;i<s.maxSize;++i)
        if (slotSnapshot[i]==root) ++occurrences;
    __try {
        if (readable(root,sizeof(RootObjectBase),false,false)) {
            rootReadable=1;rootKey=root->validKey;
            rootVtable=*reinterpret_cast<const void* const*>(root);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { rootFault=1; }
    __try {
        if (canonical && canonical!=s.sentinelValue &&
            readable(canonical,sizeof(RootObjectBase),false,false)) {
            canonicalKey=canonical->validKey;
            canonicalVtable=*reinterpret_cast<const void* const*>(canonical);
            copyHand(canonical->handle,canonicalHand);canonicalReadable=1;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { canonicalFault=1; }
    __try {
        if (rootReadable) lookupIdentityWitness(b,root,queryHand,&queryCaptured,&native,&nativeRead);
    } __except(EXCEPTION_EXECUTE_HANDLER) { nativeFault=1; }
    char line[1792];_snprintf(line,sizeof(line)-1,
        "[environment-native] GLOBAL-IDENTITY-WITNESS observeOnly=1 postCapture=1 sample=%u cap=4 generation=%u slot=%u object=%p stage=%s openingHandCaptured=%d openingHand=%u,%u,%u,%u,%u rawOccurrences=%u rootReadable=%d rootVtable=%p rootValidKey=%d rootFault=%d queryCaptured=%d queryHand=%u,%u,%u,%u,%u queryMatchesOpening=%d nativeRead=%d nativeObject=%p nativeFault=%d openingCanonicalSelected=%d openingCanonical=%p canonicalReadable=%d canonicalVtable=%p canonicalValidKey=%d canonicalHand=%u,%u,%u,%u,%u canonicalFault=%d classification=unknown admission=unchanged",
        emitted,s.generationBefore,s.firstFailureSlot,root,s.firstIdentityFailure,s.firstFailureHandCaptured?1:0,
        s.firstFailureHand[0],s.firstFailureHand[1],s.firstFailureHand[2],s.firstFailureHand[3],s.firstFailureHand[4],
        occurrences,rootReadable,rootVtable,rootKey,rootFault,queryCaptured,
        queryHand[0],queryHand[1],queryHand[2],queryHand[3],queryHand[4],
        queryCaptured && s.firstFailureHandCaptured && !memcmp(queryHand,s.firstFailureHand,sizeof(queryHand))?1:0,
        nativeRead,native,nativeFault,canonicalSelected?1:0,canonical,canonicalReadable,canonicalVtable,canonicalKey,
        canonicalHand[0],canonicalHand[1],canonicalHand[2],canonicalHand[3],canonicalHand[4],canonicalFault);
    line[sizeof(line)-1]=0;logLine(line);
    // The capture still owns lifetimeGate. Read only: findLifetime can latch a
    // failure on probe exhaustion, so diagnostics must not call it or insert.
    const Lifetime* certificate=0;
    const size_t hash=(reinterpret_cast<size_t>(root)>>4)*size_t(11400714819323198485ui64);
    unsigned int probes=0;bool lookupComplete=false;
    for (unsigned int i=0;i<LIFETIME_PROBES;++i) {
        ++probes;
        const Lifetime& row=lifetimes[(hash+i)&(LIFETIME_LIMIT-1)];
        if (row.object==root) { certificate=&row;lookupComplete=true;break; }
        if (!row.object) { lookupComplete=true;break; }
    }
    // A missing/invalidated certificate is not evidence of death, and native
    // key123456 or a null canonical slot cannot replace observed completion.
    const unsigned __int64 retirement=certificate?certificate->retirement:0;
    const DWORD retirementThread=certificate?certificate->thread:0;
    const unsigned int retirementGeneration=certificate?certificate->identityGeneration:0;
    _snprintf(line,sizeof(line)-1,
        "[environment-native] GLOBAL-IDENTITY-LIFETIME-WITNESS observeOnly=1 postCapture=1 sample=%u cap=4 generation=%u thread=%u slot=%u object=%p lookupComplete=%d lookupProbes=%u recordPresent=%d completedRetirement=%I64u retirementThread=%lu retirementGeneration=%u threadMatches=%d generationMatches=%d ready=%d fault=%ld active=%u revision=%I64u unresolved=%u exactClosure=%d complete=%d classification=unknown admission=unchanged mutationAuthority=0",
        emitted,s.generationBefore,s.threadId,s.firstFailureSlot,root,lookupComplete?1:0,probes,
        certificate?1:0,retirement,retirementThread,retirementGeneration,
        certificate && retirementThread==s.threadId?1:0,
        certificate && retirementGeneration==s.generationBefore?1:0,
        lifetimeReady?1:0,InterlockedCompareExchange(&lifetimeFailed,0,0),lifetimeActive,lifetimeRevision,
        s.unresolved,s.exactClosure?1:0,s.complete?1:0);
    line[sizeof(line)-1]=0;logLine(line);
    #ifdef KENSHICOOP_NET_DIAG
    logLifetimeTraceWitness(root,emitted);
    #endif
}

void capture(GameWorld* gw,GroundItemRow* rows,unsigned int capacity,GlobalWorldItemCensusStatus* s,
             const void* observedGroup) {
    Binding b;
    if (lifetimeReady && !lifetimeHooksIntact()) InterlockedExchange(&lifetimeFailed,1);
    if (!bindGuarded(&b,s)) { s->unavailable=true;s->reason=s->bindingStage?s->bindingStage:"unsupported-native-binding-contract";return; }
    bindCharacterRegistryGuarded(&b);
    bindBuildingRegistryGuarded(&b);
    s->bindingSupported=true;s->registryBinding=b.list;s->sentinelSlot=b.sentinel;s->sentinelValue=*b.sentinel;
    if (!s->sentinelValue) { s->unavailable=true;s->reason="native-marker-unavailable";return; }
    s->registryStorage=b.list->objects;s->maxSize=b.list->maxSize;s->lastIdBefore=b.list->lastID;
    if (!s->maxSize || s->maxSize>SLOT_LIMIT) {
        s->overflow=s->maxSize>SLOT_LIMIT?s->maxSize-SLOT_LIMIT:0;
        s->unavailable=true;s->reason="registry-size-unsupported";return;
    }
    if (!readable(s->registryStorage,size_t(s->maxSize)*sizeof(RootObjectBase*),false,false)) {
        s->fault=true;s->reason="registry-storage-unreadable";return;
    }
    s->storageReadable=true;s->generationBefore=groundItemIdentityGeneration();
    ZoneManager* manager=gw->zoneMgr;
    if (!manager) { s->unavailable=true;s->reason="zone-manager-unavailable";return; }
    s->pendingMessagesBefore=gw->sysMessageList.size();
    s->pendingKillPhasesBefore[0]=static_cast<unsigned __int64>(gw->killListPhase0.size());
    s->pendingKillPhasesBefore[1]=static_cast<unsigned __int64>(gw->killListPhase1.size());
    s->pendingKillPhasesBefore[2]=static_cast<unsigned __int64>(gw->killListPhase2.size());
    s->pendingKillPhasesBeforeCaptured=true;
    s->pendingKillsBefore=s->pendingKillPhasesBefore[0]+s->pendingKillPhasesBefore[1]+s->pendingKillPhasesBefore[2];
    if (gw->isLoadingFromASaveGame() || manager->isLoading()) ++s->loadingZones;
    capturePass(gw,b,rows,capacity,s,false,observedGroup);
    // No yield, native mutation, queue processing or externally-owned collection
    // iteration between passes. Check storage BEFORE starting the closing walk.
    if (b.list->objects!=s->registryStorage || b.list->maxSize!=s->maxSize || *b.sentinel!=s->sentinelValue) {
        s->unstable=true;s->reason="registry-shape-changed";return;
    }
    capturePass(gw,b,rows,capacity,s,true,observedGroup);
    Binding after;
    const bool rebound=bindGuarded(&after,s);
    if (rebound) { bindCharacterRegistryGuarded(&after);bindBuildingRegistryGuarded(&after); }
    if (!rebound || after.characterManager!=b.characterManager || after.buildingManager!=b.buildingManager ||
        after.dummyVtable!=b.dummyVtable || after.buildingTypeCode!=b.buildingTypeCode || after.itemCode!=b.itemCode ||
        after.list!=b.list || after.sentinel!=b.sentinel ||
        b.list->objects!=s->registryStorage || b.list->maxSize!=s->maxSize || *b.sentinel!=s->sentinelValue ||
        gw->zoneMgr!=manager) s->unstable=true;
    if (lifetimeReady && !lifetimeHooksIntact()) InterlockedExchange(&lifetimeFailed,1);
    s->lastIdAfter=b.list->lastID;s->generationAfter=groundItemIdentityGeneration();
    s->pendingMessagesAfter=gw->sysMessageList.size();
    s->pendingKillPhasesAfter[0]=static_cast<unsigned __int64>(gw->killListPhase0.size());
    s->pendingKillPhasesAfter[1]=static_cast<unsigned __int64>(gw->killListPhase1.size());
    s->pendingKillPhasesAfter[2]=static_cast<unsigned __int64>(gw->killListPhase2.size());
    s->pendingKillPhasesAfterCaptured=true;
    s->pendingKillsAfter=s->pendingKillPhasesAfter[0]+s->pendingKillPhasesAfter[1]+s->pendingKillPhasesAfter[2];
    if (gw->isLoadingFromASaveGame() || manager->isLoading()) ++s->loadingZones;
    s->unstable=s->unstable || s->lastIdBefore!=s->lastIdAfter ||
        s->generationBefore!=s->generationAfter || s->changedSlots || s->changedStates ||
        s->identityDigestBefore!=s->identityDigestAfter || s->stateDigestBefore!=s->stateDigestAfter;
    s->lifetimeRevisionAfter=lifetimeRevision;
    s->lifetimeFault=InterlockedCompareExchange(&lifetimeFailed,0,0)!=0;
    s->exactClosure=!s->unstable && s->slotsVisited==s->maxSize && s->closingSlotsVisited==s->maxSize &&
        s->liveSlots==s->closingLiveSlots && !s->liveOverflow && !s->unresolved && !s->fault &&
        s->lifetimeObserversReady && !s->lifetimeFault && !s->lifetimeActive &&
        s->lifetimeRevisionBefore==s->lifetimeRevisionAfter && s->retiredAliases==s->closingRetiredAliases &&
        s->crossRegistryAliases==s->closingCrossRegistryAliases;
    s->complete=s->exactClosure && !s->unavailable && !s->overflow && !s->queuedItems &&
        !s->unloadedZones && !s->loadingZones && !s->noContentZones && !s->nonFinite &&
        !s->pendingMessagesBefore && !s->pendingMessagesAfter && !s->pendingKillsBefore && !s->pendingKillsAfter;
    s->reason=s->complete?"complete-global-item-registry":s->fault?"native-read-fault":
        !s->lifetimeObserversReady?"native-lifetime-observers-unavailable":
        s->lifetimeFault?"native-lifetime-observation-failed":
        s->lifetimeActive?"native-lifetime-invocation-active":
        s->unstable?"native-state-changed":s->overflow || s->liveOverflow?"census-capacity-exceeded":
        s->unresolved?"unresolved-native-identity-or-state":s->queuedItems?"physical-transition-pending":
        s->pendingMessagesBefore || s->pendingMessagesAfter || s->pendingKillsBefore || s->pendingKillsAfter?
        "native-work-pending":"native-zone-state-incomplete";
    logIdentityWitness(b,*s);
    static unsigned int crossRegistryWitnesses=0;
    if (s->crossRegistryAliases && crossRegistryWitnesses<8) {
        ++crossRegistryWitnesses;
        const unsigned int *h=s->firstCrossRegistryHand,*owner=s->firstCrossRegistryOwnerHand;
        char line[1024];_snprintf(line,sizeof(line)-1,
            "[environment-native] GLOBAL-CROSS-REGISTRY-CLOSURE observeOnly=1 sample=%u cap=8 generation=%u nativeOwner=%s aliases=%u,%u slot=%u object=%p hand=%u,%u,%u,%u,%u owner=%p ownerHand=%u,%u,%u,%u,%u ownerRegistry=%p genericTypedFullHand=1 nonItem=1 unresolved=%u changedStates=%u exactClosure=%d complete=%d mutationAuthority=0",
            crossRegistryWitnesses,s->generationBefore,h[0]==PLATOON?"manager-platoons":"platoon-character-handles",
            s->crossRegistryAliases,s->closingCrossRegistryAliases,
            s->firstCrossRegistrySlot,s->firstCrossRegistryObject,h[0],h[1],h[2],h[3],h[4],
            s->firstCrossRegistryOwner,owner[0],owner[1],owner[2],owner[3],owner[4],s->firstCrossRegistryList,
            s->unresolved,s->changedStates,s->exactClosure?1:0,s->complete?1:0);
        line[sizeof(line)-1]=0;logLine(line);
    }
    static unsigned int retirementWitnesses=0;
    if (s->retiredAliases && retirementWitnesses<8) {
        ++retirementWitnesses;
        char line[768];_snprintf(line,sizeof(line)-1,
            "[environment-native] GLOBAL-LIFETIME-CLOSURE observeOnly=1 sample=%u cap=8 generation=%u ready=%d fault=%d active=%u records=%u capacity=%u revision=%I64u,%I64u retired=%u,%u firstSlot=%u firstObject=%p completedRetirement=%I64u unresolved=%u exactClosure=%d complete=%d mutationAuthority=0",
            retirementWitnesses,s->generationBefore,s->lifetimeObserversReady?1:0,s->lifetimeFault?1:0,
            s->lifetimeActive,s->lifetimeRecords,s->lifetimeCapacity,s->lifetimeRevisionBefore,s->lifetimeRevisionAfter,
            s->retiredAliases,s->closingRetiredAliases,s->firstRetiredSlot,s->firstRetiredObject,s->firstRetirement,
            s->unresolved,s->exactClosure?1:0,s->complete?1:0);
        line[sizeof(line)-1]=0;logLine(line);
    }
}
void captureGuarded(GameWorld* gw,GroundItemRow* rows,unsigned int capacity,GlobalWorldItemCensusStatus* s,
                    const void* observedGroup) {
    __try { capture(gw,rows,capacity,s,observedGroup); }
    __except(EXCEPTION_EXECUTE_HANDLER) { s->fault=true;s->complete=false;s->exactClosure=false;s->reason="native-read-fault"; }
}
    #ifdef KENSHICOOP_NET_DIAG
struct NestOwnerPass {
    RootObjectBase* const* storage;
    unsigned max,last,live,sentinels,matches,active,unloaded,logged;
    unsigned __int64 digest;
    bool observed,shapeStable;
    const char* failure;
};
void observeNestOwnerPass(const Binding& b,const void* town,unsigned event,
        unsigned pass,NestOwnerPass* out) {
    out->failure="platoon-binding-unavailable";
    if (!b.characterManager) return;
    PlatoonHandleContainerList& list=b.characterManager->platoons;
    out->storage=list.objects;out->max=list.maxSize;out->last=list.lastID;
    out->failure="platoon-storage-unreadable";
    if (!out->max || out->max>SLOT_LIMIT ||
        !readable(out->storage,size_t(out->max)*sizeof(RootObjectBase*),false,false)) return;
    RootObjectBase* const marker=*b.sentinel;
    if (!marker) { out->failure="platoon-marker-unavailable";return; }
    out->digest=14695981039346656037ui64;
    for (unsigned i=0;i<out->max;++i) {
        RootObjectBase* object=out->storage[i];
        digest(&out->digest,&i,sizeof(i));digest(&out->digest,&object,sizeof(object));
        if (!object) continue;
        if (object==marker) { ++out->sentinels;continue; }
        ++out->live;
        if (!readable(object,sizeof(Platoon),false,false)) {
            out->failure="platoon-object-unreadable";return;
        }
        State state={};copyHand(object->handle,state.h);
        if (state.h[0]!=(unsigned)PLATOON || state.h[1]!=i) {
            out->failure="platoon-slot-not-canonical";return;
        }
        hand query(state.h[3],state.h[4],(itemType)state.h[0],state.h[1],state.h[2]);
        if (!readPlatoonState(b,object,query,&state)) { out->failure=state.failure;return; }
        Platoon* p=state.platoon;
        const void* home=p->ownerships._homeTown;
        ActivePlatoon* active=p->activePlatoon;
        UnloadedPlatoon* unloaded=p->unloadedPlatoon;
        GameData* data=p->data;
        const int current=p->_characterCountCurrent,original=p->_characterCountOriginal;
        const int squad=(int)p->squadType;
        digest(&out->digest,state.h,sizeof(state.h));
        digest(&out->digest,&home,sizeof(home));digest(&out->digest,&active,sizeof(active));
        digest(&out->digest,&unloaded,sizeof(unloaded));digest(&out->digest,&data,sizeof(data));
        digest(&out->digest,&current,sizeof(current));digest(&out->digest,&original,sizeof(original));
        digest(&out->digest,&squad,sizeof(squad));
        if (home!=town) continue;
        ++out->matches;if (active) ++out->active;if (unloaded) ++out->unloaded;
        if (!pass && out->logged<16) {
            ++out->logged;
            const void* source=0;
            if (data && readable(data,sizeof(GameData),false,false)) source=data->sourceContainer;
            char line[768];_snprintf(line,sizeof(line)-1,
                "[environment-native] NEST-DEPENDENCY-PLATOON observeOnly=1 event=%u slot=%u root=%p platoon=%p hand=%u,%u,%u,%u,%u home=%p squad=%d active=%p unloaded=%p declaredCurrent=%d declaredOriginal=%d savedData=%p savedSource=%p graphComplete=0 authority=none",
                event,i,town,p,state.h[0],state.h[1],state.h[2],state.h[3],state.h[4],
                home,squad,active,unloaded,current,original,data,source);
            line[sizeof(line)-1]=0;logLine(line);
        }
    }
    out->shapeStable=list.objects==out->storage && list.maxSize==out->max && list.lastID==out->last;
    out->observed=true;out->failure=out->shapeStable?"none":"platoon-registry-shape-changed";
}
void observeNestOwners(GameWorld* world,const void* town,const unsigned int ownerHand[5],unsigned event) {
    Binding b={};GlobalWorldItemCensusStatus status={};NestOwnerPass passes[2]={};
    bool fault=false,rootCurrent=false;
    const unsigned generation=groundItemIdentityGeneration();
    __try {
        if (bindGuarded(&b,&status)) {
            bindCharacterRegistryGuarded(&b);
            observeNestOwnerPass(b,town,event,0,&passes[0]);
            observeNestOwnerPass(b,town,event,1,&passes[1]);
            hand owner(ownerHand[3],ownerHand[4],(itemType)ownerHand[0],ownerHand[1],ownerHand[2]);
            rootCurrent=owner.getTown()==town && generation==groundItemIdentityGeneration();
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { fault=true; }
    const bool stable=!fault && !status.fault && rootCurrent && passes[0].observed && passes[1].observed &&
        passes[0].shapeStable && passes[1].shapeStable && passes[0].storage==passes[1].storage &&
        passes[0].max==passes[1].max && passes[0].last==passes[1].last &&
        passes[0].digest==passes[1].digest;
    char line[1152];_snprintf(line,sizeof(line)-1,
        "[environment-native] NEST-DEPENDENCY-CENSUS observeOnly=1 event=%u generation=%u world=%p root=%p hand=%u,%u,%u,%u,%u slots=%u,%u live=%u,%u markers=%u,%u homeMatches=%u,%u activeMatches=%u,%u unloadedMatches=%u,%u logged=%u truncated=%d rootCurrent=%d fault=%d observed=%d,%d shapeStable=%d,%d stable=%d digest=%I64u,%I64u reason=%s,%s graphComplete=0 authority=none",
        event,generation,world,town,ownerHand[0],ownerHand[1],ownerHand[2],ownerHand[3],ownerHand[4],
        passes[0].max,passes[1].max,passes[0].live,passes[1].live,passes[0].sentinels,passes[1].sentinels,
        passes[0].matches,passes[1].matches,passes[0].active,passes[1].active,
        passes[0].unloaded,passes[1].unloaded,passes[0].logged,passes[0].matches>passes[0].logged?1:0,
        rootCurrent?1:0,fault || status.fault?1:0,passes[0].observed?1:0,passes[1].observed?1:0,
        passes[0].shapeStable?1:0,passes[1].shapeStable?1:0,stable?1:0,passes[0].digest,passes[1].digest,
        passes[0].failure?passes[0].failure:"not-observed",passes[1].failure?passes[1].failure:"not-observed");
    line[sizeof(line)-1]=0;logLine(line);
}

// Pinned original PE 504b362c...02cd3e. These are complete native
// bodies, including relocations (RIP-relative within the same main image).
// 92d300 allocates 188, calls 94bc40, publishes TownBase+E0, then passes
// r8=town to 8f8a00, whose [rcx+178]=r8 establishes the manager back-owner.
// 94bc40 constructs THREE 78-byte states at +10; 94bcc0 is the complete
// accessor (this+10+i*78). 8fa3f0 clears state+38 via 573e50, whose
// size_t count is +20: state+58. 8fa160 saves +8 as an integer converted
// to float, but +C is already FLOAT (also proven by MOVSS in 92d300).
// These declarations are planned/saved state, NOT membership: 8fd7e0 fills
// template descriptors separately from the actor reference set; 8f5b70 sums
// actual Platoon::getCharacterCount over that set, and 929150 uses +C minus
// actual population as replenishment budget. Preserve the native declarations.
bool bindEmptyNestPopulation(const unsigned char** image,const char** failure) {
    const unsigned char* base=reinterpret_cast<const unsigned char*>(GetModuleHandleW(0));
    struct Body { unsigned rva,size;unsigned __int64 hash; };
    static const Body bodies[]={
        {0x791de0,147,0x397f6fd14a18efa0ui64},
        {0x92d300,724,0x349f251ffe477baaui64},
        {0x8f8a00,889,0xdbf7d17285de88efui64},
        {0x94bc40,98,0x76622ce7b34ed6faui64},
        {0x94a340,87,0x8e141174fdd4e4e1ui64},
        {0x94bcc0,13,0xb17071cc8a1863e5ui64},
        {0x8f3d10,50,0x33c258115a5c09c2ui64},
        {0x8fa160,639,0x3bdbe2a5206e6e30ui64},
        {0x8fa3f0,691,0x29e13b3d19393a6eui64},
        {0x8fd7e0,1088,0xa7a897d91521928dui64},
        {0x8f5b70,188,0x98b6918508f37770ui64},
        {0x929150,586,0xf90cbed348091292ui64},
        {0x573e50,130,0xce490c9a1784b977ui64}
    };
    *failure="empty-nest-native-abi-unsupported";
    if (!base || reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&hand::getTown))!=base+0x791de0)
        return false;
    for (unsigned i=0;i<sizeof(bodies)/sizeof(bodies[0]);++i) {
        const void* body=base+bodies[i].rva;
        if (bodies[i].rva==0x92d300 &&
            nativeNestSetupBodySupported(body,bodies[i].size,bodies[i].hash) &&
            readable(body,bodies[i].size,true,true)) continue;
        if (!lifetimeBody(reinterpret_cast<intptr_t>(body),bodies[i].size,bodies[i].hash))
            return false;
    }
    GlobalWorldItemCensusStatus status={};
    if (!bodyMatches(base+0x9501f0,reinterpret_cast<const unsigned char*>("\xb8\x55\x00\x00\x00\xc3"),
            6,~0u,~0u,&status,"empty-nest-type-unsupported")) return false;
    const void* const* table=reinterpret_cast<const void* const*>(base+0x1733868);
    if (!readable(table,2*sizeof(void*),true,false) || table[1]!=base+0x7ef0 ||
        !nativeEntryMatches(table[1],base+0x94bcc0)) return false;
    *image=base;return true;
}
struct EmptyNestPass {
    TownBase* root;
    const void* manager;
    const void* marker;
    unsigned __int64 rootDigest,managerDigest;
    NativeEmptyNestPopulation population;
    NestOwnerPass owners;
};
bool readEmptyNestPass(GameWorld* world,const Binding& b,const unsigned char* image,
        const unsigned h[5],EmptyNestPass* out,const char** failure) {
    *failure="empty-nest-root-identity";
    hand query(h[3],h[4],(itemType)h[0],h[1],h[2]);
    TownBase* town=query.getTown();
    if (!town || !readable(town,sizeof(TownBase),false,false) || town->validKey!=123456 ||
        query.getRootObjectBase()!=town) return false;
    unsigned actual[5];copyHand(town->handle,actual);
    if (memcmp(actual,h,sizeof(actual))) return false;
    const void* const* table=*reinterpret_cast<const void* const* const*>(town);
    if (!readable(table,6*sizeof(void*),true,false) ||
        !nativeEntryMatches(table[4],image+0x9501f0) ||
        !nativeEntryMatches(table[5],b.nonItemCode) || town->getDataType()!=NEST ||
        town->typeIsAnItem()) return false;
    *failure="empty-nest-root-player-or-nonfinite";
    if ((town->owner && (!readable(town->owner,sizeof(Faction),false,false) || town->owner->isPlayer)) ||
        town->townType!=TOWN_NEST || !_finite(town->pos.x) || !_finite(town->pos.y) ||
        !_finite(town->pos.z)) return false;
    *failure="empty-nest-pending-kills";
    // Conservative read-only veto, not a certificate of global work closure.
    if (!world->killListPhase0.empty() || !world->killListPhase1.empty() ||
        !world->killListPhase2.empty()) return false;
    out->root=town;out->manager=town->population;out->marker=*b.sentinel;
    out->rootDigest=14695981039346656037ui64;
    digest(&out->rootDigest,town,sizeof(TownBase));
    const unsigned char* manager=static_cast<const unsigned char*>(out->manager);
    *failure="empty-nest-manager-unreadable";
    if (!readable(manager,0x188,false,false)) return false;
    const void* const* managerTable=*reinterpret_cast<const void* const* const*>(manager);
    *failure="empty-nest-manager-concrete-owner";
    if (managerTable!=reinterpret_cast<const void* const*>(image+0x1733868) ||
        *reinterpret_cast<const void* const*>(manager+0x178)!=town) return false;
    typedef const unsigned char* (__fastcall* StateFn)(const void*,int);
    const StateFn getState=reinterpret_cast<StateFn>(const_cast<unsigned char*>(image+0x94bcc0));
    for (int i=0;i<3;++i) {
        const unsigned char* state=getState(manager,i);
        *failure="empty-nest-population-state-unreadable";
        if (state!=manager+0x10+i*0x78 || !readable(state,0x78,false,false)) return false;
        const size_t references=*reinterpret_cast<const size_t*>(state+0x58);
        const int current=*reinterpret_cast<const int*>(state+8);
        const float original=*reinterpret_cast<const float*>(state+0xc);
        *failure="empty-nest-population-declaration-invalid";
        // Narrow supported ceiling also keeps the original consumer's signed
        // float-to-int replenishment arithmetic bounded; it is not actor count.
        if (references>SLOT_LIMIT || current<0 || current>LIVE_LIMIT || !_finite(original) ||
            original<0 || original>LIVE_LIMIT) return false;
        *failure="empty-nest-population-nonempty";
        if (references) return false;
        out->population.populationReferences[i]=0;
        out->population.declaredCurrent[i]=current;
        out->population.declaredOriginal[i]=original;
    }
    out->managerDigest=14695981039346656037ui64;
    digest(&out->managerDigest,manager,0x188);
    // Reuse the complete canonical original-platoon walker without logging.
    observeNestOwnerPass(b,town,0,1,&out->owners);
    *failure=out->owners.failure;
    if (!out->owners.observed || !out->owners.shapeStable) return false;
    *failure="empty-nest-platoon-marker-unknown";
    if (out->owners.sentinels) return false;
    *failure="empty-nest-original-platoon-owner-nonempty";
    if (out->owners.matches) return false;
    out->population.originalPlatoonMatches=0;
    copyHand(town->handle,actual);
    *failure="empty-nest-root-changed";
    if (town->validKey!=123456 || memcmp(actual,h,sizeof(actual)) ||
        query.getTown()!=town || query.getRootObjectBase()!=town || town->population!=out->manager)
        return false;
    unsigned __int64 rootAfter=14695981039346656037ui64,managerAfter=rootAfter;
    digest(&rootAfter,town,sizeof(TownBase));digest(&managerAfter,manager,0x188);
    if (rootAfter!=out->rootDigest || managerAfter!=out->managerDigest ||
        *b.sentinel!=out->marker) return false;
    return true;
}
bool captureEmptyNestPopulationGuarded(GameWorld* world,const unsigned h[5],
        NativeEmptyNestPopulation* result,const char** failure) {
    __try {
        Binding binding={},after={};GlobalWorldItemCensusStatus status={};
        const unsigned char* image=0;EmptyNestPass passes[2]={};
        const unsigned generation=groundItemIdentityGeneration();
        if (!bindGuarded(&binding,&status)) {
            *failure=status.fault?"empty-nest-binding-fault":"empty-nest-binding-unsupported";return false;
        }
        bindCharacterRegistryGuarded(&binding);
        if (!binding.characterManager) { *failure="empty-nest-platoon-binding-unsupported";return false; }
        if (!bindEmptyNestPopulation(&image,failure) ||
            !readEmptyNestPass(world,binding,image,h,&passes[0],failure) ||
            !readEmptyNestPass(world,binding,image,h,&passes[1],failure)) return false;
        *failure="empty-nest-population-observation-changed";
        if (passes[0].root!=passes[1].root || passes[0].manager!=passes[1].manager ||
            passes[0].marker!=passes[1].marker || passes[0].rootDigest!=passes[1].rootDigest ||
            passes[0].managerDigest!=passes[1].managerDigest ||
            passes[0].owners.storage!=passes[1].owners.storage ||
            passes[0].owners.max!=passes[1].owners.max || passes[0].owners.last!=passes[1].owners.last ||
            passes[0].owners.live!=passes[1].owners.live ||
            passes[0].owners.digest!=passes[1].owners.digest) return false;
        *failure="empty-nest-binding-or-generation-changed";
        if (!bindGuarded(&after,&status)) return false;
        bindCharacterRegistryGuarded(&after);
        if (after.characterManager!=binding.characterManager || after.list!=binding.list ||
            after.sentinel!=binding.sentinel || *after.sentinel!=passes[0].marker ||
            after.platoonTypeCode!=binding.platoonTypeCode || after.nonItemCode!=binding.nonItemCode ||
            generation!=groundItemIdentityGeneration()) return false;
        passes[0].population.identityGeneration=generation;
        memcpy(passes[0].population.rootHand,h,sizeof(passes[0].population.rootHand));
        *result=passes[0].population;*failure=0;return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *failure="empty-nest-native-read-fault";return false; }
}
    #endif
} // namespace

bool installNativeWorldItemLifetimeObservers() {
    bool installed=false;
    if (!lockLifetimes()) return false;
    __try { installed=installLifetimes(); }
    __except(EXCEPTION_EXECUTE_HANDLER) { InterlockedExchange(&lifetimeFailed,1); }
    unlockLifetimes();
#ifdef KENSHICOOP_NET_DIAG
    // Optional install runs after the existing gate is released; its failure
    // cannot alter installed, lifetimeReady, lifetimeFailed or census admission.
    if (installed) installWorkTraceGuarded();
#endif
    char line[256];_snprintf(line,sizeof(line)-1,
        "[environment-native] NATIVE-LIFETIME-OBSERVERS installed=%d fault=%ld capacity=%u probes=%u retirementSource=completed-root-destructor unobserved=unknown observeOnly=1",
        installed?1:0,InterlockedCompareExchange(&lifetimeFailed,0,0),
        (unsigned int)LIFETIME_LIMIT,(unsigned int)LIFETIME_PROBES);
    line[sizeof(line)-1]=0;logLine(line);return installed;
}
void resetNativeWorldItemLifetimeRecords() {
    if (!lockLifetimes()) return;
    if (lifetimeActive || lifetimeRevision==~0ui64) InterlockedExchange(&lifetimeFailed,1);
    else {
        memset(lifetimes,0,sizeof(lifetimes));lifetimeCount=0;++lifetimeRevision;
        #ifdef KENSHICOOP_NET_DIAG
        recordLifetimeTrace(0,0,true,false,"identity_epoch_reset",0,0,0,0);
        #endif
    }
    unlockLifetimes();
}

#ifdef KENSHICOOP_NET_DIAG
const char* beginNativeWorldItemWorkOrigin(const char* literalOrigin) {
    const char* previous=workOrigin;workOrigin=literalOrigin;return previous;
}
void endNativeWorldItemWorkOrigin(const char* previousOrigin) { workOrigin=previousOrigin; }
void armNativeWorldItemWorkTrace(GameWorld* world) {
    if (!world || InterlockedCompareExchange(&workEnabled,0,0)!=2 ||
        InterlockedCompareExchange(&workArmed,0,0)!=0 || workDiagnosticActive) return;
    const DWORD lastError=GetLastError();workDiagnosticActive=true;
    __try {
        __try {
            // Parent calls only after a fully successful room END sample, on
            // the main game thread. Never auto-arm from a counting census.
            workWorld=world;workThread=GetCurrentThreadId();workGeneration=groundItemIdentityGeneration();
            InterlockedExchange(&workArmed,1);
            char line[768];_snprintf(line,sizeof(line)-1,
                "[environment-native] GLOBAL-WORK-ARM observeOnly=1 enabled=1 immutableProcessOptIn=1 world=%p thread=%lu generation=%u tick=%lu phase=armed_after_room_end originHook=%d hookStates=0:not-attempted,1:unsupported,2:install-failed,3:ready,4:fault originCap=128 boundaryCap=64 pendingCap=8 rootProbes=0 queueIteration=0 identity=unknown category=unknown admission=unchanged mutationAuthority=0",
                world,workThread,workGeneration,GetTickCount(),workHook);
            line[sizeof(line)-1]=0;logLine(line);
        } __except(EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&workFaults); }
    } __finally { workDiagnosticActive=false;SetLastError(lastError); }
}
void observeNativeWorldItemWorkBoundary(GameWorld* world,const char* phase) {
    if (InterlockedCompareExchange(&workEnabled,0,0)!=2 || workDiagnosticActive) return;
    const DWORD lastError=GetLastError();workDiagnosticActive=true;
    __try {
        __try { workBoundary(world,phase); }
        __except(EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&workFaults); }
    } __finally { workDiagnosticActive=false;SetLastError(lastError); }
}
bool captureNativeEmptyNestPopulation(GameWorld* world,const unsigned int rootHand[5],
        NativeEmptyNestPopulation* out,const char** failure) {
    const DWORD lastError=GetLastError();
    const char* reason="empty-nest-invalid-arguments";
    NativeEmptyNestPopulation result={};
    bool success=false;
    if (out) memset(out,0,sizeof(*out));
    if (world && rootHand && out && rootHand[0]==(unsigned)NEST)
        success=captureEmptyNestPopulationGuarded(world,rootHand,&result,&reason);
    if (success) *out=result;
    if (failure) *failure=reason;
    SetLastError(lastError);return success;
}
void traceNativeNestPlatoonOwners(GameWorld* world,const void* town,const unsigned int ownerHand[5]) {
    static int enabled=-1;
    static unsigned observedGeneration=0,count=0,seen[32][5]={};
    static GameWorld* observedWorld=0;
    static bool active=false;
    if (enabled<0) {
        const DWORD lastError=GetLastError();
        char value[4]={};enabled=GetEnvironmentVariableA("KENSHICOOP_ENV_NEST_RESOLVE_TRACE",
            value,sizeof(value))==1 && value[0]=='1'?1:0;
        SetLastError(lastError);
    }
    if (!enabled || !world || !town || !ownerHand || ownerHand[0]!=(unsigned)NEST || active) return;
    const unsigned generation=groundItemIdentityGeneration();
    if (observedWorld!=world || observedGeneration!=generation) {
        observedWorld=world;observedGeneration=generation;count=0;
    }
    for (unsigned i=0;i<count;++i) if (!memcmp(seen[i],ownerHand,sizeof(seen[i]))) return;
    if (count>=32) return;
    memcpy(seen[count],ownerHand,sizeof(seen[count]));const unsigned event=++count;
    const DWORD lastError=GetLastError();active=true;
    __try {
        __try { observeNestOwners(world,town,ownerHand,event); }
        __except(EXCEPTION_EXECUTE_HANDLER) {}
    } __finally { active=false;SetLastError(lastError); }
}
#endif

unsigned int captureGlobalEnvironmentItemCandidates(GameWorld* gw,GroundItemRow* out,
    unsigned int capacity,GlobalWorldItemCensusStatus* status,const void* observedGroup) {
    if (!status) return 0;
    memset(status,0,sizeof(*status));status->threadId=GetCurrentThreadId();
    status->firstFailureNativeMatch=status->firstFailureGenericMatch=-1;
    if (!gw || (!out && capacity)) {
        status->unavailable=true;status->reason="invalid-capture-arguments";return 0;
    }
    if (InterlockedCompareExchange(&inCapture,1,0)!=0) {
        status->unavailable=true;status->unstable=true;status->reason="concurrent-or-reentrant-capture";return 0;
    }
    if (!lockLifetimes()) {
        status->lifetimeFault=true;status->unstable=true;status->reason="concurrent-native-lifetime-observation";
        InterlockedExchange(&inCapture,0);return 0;
    }
    status->lifetimeObserversReady=lifetimeReady;
    status->lifetimeCapacity=LIFETIME_LIMIT;status->lifetimeRecords=lifetimeCount;
    status->lifetimeActive=lifetimeActive;status->lifetimeRevisionBefore=lifetimeRevision;
    captureGuarded(gw,out,capacity,status,observedGroup);
    // A racing event can poison observation even after the inner verdict.
    if (InterlockedCompareExchange(&lifetimeFailed,0,0)) {
        status->lifetimeFault=true;status->complete=false;status->exactClosure=false;
        status->reason="native-lifetime-observation-failed";
    }
    unlockLifetimes();
    InterlockedExchange(&inCapture,0);
#ifdef KENSHICOOP_NET_DIAG
    // Report only after the final unchanged verdict and after releasing the
    // lifetime gate. Diagnostic faults cannot become capture/admission faults.
    workPendingGuarded(gw,*status);
#endif
    return status->written;
}

} }

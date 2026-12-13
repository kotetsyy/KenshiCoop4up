#include "EngineInternal.h"
#include "EngineEnvironmentItems.h"
#include "NativeWorldItemCensus.h"
#include <float.h>
#include <stddef.h>
#include <kenshi/GameDataManager.h>
#include <kenshi/AI/AI.h>
#include <kenshi/AI/AITaskSystem.h>
#include "../core/ProceduralWorldState.h"
#include <stdexcept>
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
#include <xmmintrin.h>
#endif

namespace coop { namespace engine {
extern CreateBuildingFn g_createBldgOrig;
namespace {
const char* const campSid="16845-nodes_otto1.mod";
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
// Copied diagnostic keys, never object leases or cross-peer identity.
struct DeferredLineage { u64 occurrence; unsigned int generation,townHand[5]; const void* message; };
volatile LONG lineageRows=0;
__declspec(align(8)) volatile LONG64 lineageSequence=0;
#endif
struct Origin {
    unsigned int generation; bool generated,bedsOnly;
#ifdef KENSHICOOP_HARNESS
    unsigned int source; bool activeLevel; char workSid[48];
#ifdef KENSHICOOP_NET_DIAG
    DeferredLineage lineage;
    environment::NativeNestBinding nestOrigin;
#endif
#endif
};
__declspec(thread) Origin scopes[64];
__declspec(thread) unsigned int depth=0;
__declspec(thread) unsigned int delayedDepth=0;
unsigned int generation=1;
volatile LONG activeScopes=0;
__declspec(align(8)) volatile LONG64 originRevision=0;
u64 nextJournalId=1;
bool joinWorld=false,processSeam=false,hooksInstalled=false;
#ifdef KENSHICOOP_HARNESS
bool subsetTraceEnabled=false;
volatile LONG subsetBirthSamples=0,subsetInputSamples=0;
volatile LONG subsetSaveSamples=0,subsetSaveCtorSamples=0,subsetLoadSourceSamples=0,subsetLoadInstanceSamples=0;
bool diagnosticBedSubset(const std::string& sid) {
    return sid=="3460-otto.mod" || sid=="64614-rebirth.mod";
}
void captureSourceText(const std::string& value,ProceduralBedBirth::SourceText& out) {
    __try {
        out.length=(unsigned long long)value.size(); out.flags=1;
        const unsigned int count=out.length>160?160:(unsigned int)out.length;
        if (out.length>160) out.flags|=4;
        const char* bytes=value.data();
        static const char hex[]="0123456789abcdef";
        for (unsigned int i=0;i<count;++i) {
            const unsigned char byte=(unsigned char)bytes[i];
            out.hex[i*2]=hex[byte>>4]; out.hex[i*2+1]=hex[byte&15];
            out.copied=i+1; out.hex[(i+1)*2]=0;
        }
        out.flags|=2;
    } __except(EXCEPTION_EXECUTE_HANDLER) { out.flags|=8; }
}
// General source observers borrow arguments only; they do not claim collection
// membership or an exclusion contract for reading live maps.
typedef ProceduralBedBirth::SourceText SourceText;
struct SuppliedCollection {
    unsigned int readFlags; // 1 type, 2 SID, 4 fault; borrowed argument only
    unsigned int sourceRelationFlags; // 1 sourceContainer read, 2 fault
    bool sourceMatches;
    int type;
    SourceText sid;
};
void captureSuppliedCollection(const GameData* collection,const GameDataContainer* source,SuppliedCollection* out) {
    out->type=-1;
    if (!collection) return;
    __try {
        out->type=(int)collection->type; out->readFlags|=1;
        captureSourceText(collection->stringID,out->sid); out->readFlags|=2;
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->readFlags|=4; }
    __try {
        out->sourceMatches=collection->sourceContainer==source;
        out->sourceRelationFlags|=1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->sourceRelationFlags|=2; }
}
// Optional SDK metadata must not share the origin observer's exception boundary.
// No retained SDK pointers, mutating calls, Layout reads, or returned-ID getters.
void captureBirthSource(void* save,void* factoryData,ProceduralBedBirth& birth) {
    if (!subsetTraceEnabled || InterlockedCompareExchange(&subsetBirthSamples,0,0)>=128) return;
    __try {
        GameData* data=static_cast<GameData*>(factoryData);
        if (!data || !diagnosticBedSubset(data->stringID)) return;
        GameSaveState* state=static_cast<GameSaveState*>(save);
        birth.sourceStatePresent=state!=0;
        if (!state) { birth.sourceReadFlags=1; return; }
        birth.sourceInstancePresent=state->instance!=0;
        birth.sourceContainerPresent=state->dataSource!=0;
        birth.sourceBasePresent=state->baseData!=0;
        birth.sourceReadFlags|=1;
        captureSourceText(state->instanceID,birth.sourceInstanceId);
        if (state->dataSource) {
            birth.sourceBaseDatafile=state->dataSource->isBaseDatafile;
            birth.sourceReadonly=state->dataSource->readOnly;
            birth.sourceReadFlags|=2;
            captureSourceText(state->dataSource->name,birth.sourceName);
        }
        if (state->baseData) {
            captureSourceText(state->baseData->stringID,birth.sourceBaseSid);
            birth.sourceReadFlags|=4;
        }
        if (state->instance) {
            birth.sourceCreated=state->instance->created;
            birth.sourceModified=state->instance->modified;
            birth.sourceReadFlags|=8;
            // ObjectInstance.refID is a template reference, not an object identity.
            captureSourceText(state->instance->refID,birth.sourceRefId);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { birth.sourceReadFlags|=16; }
}
#endif
typedef lektor<TownBase::DelayedSpawnMsg*> DeferredQueue;
DeferredQueue* delayedQueue=0;
bool resolveDeferredQueue() {
    // KenshiLib declares this static member but does not bind/export it.
    // Resolve its real data through two SDK-translated native consumers, never
    // a guessed data RVA or a replacement container owned by the plugin.
    const unsigned char* checks=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&TownBase::delayedSpawningChecks));
    const unsigned char* clear=reinterpret_cast<const unsigned char*>(KenshiLib::GetRealAddress(&TownBase::clearDelayedItemLoadingMessages));
    if (!checks || !clear) return false;
    __try {
        const unsigned char checksPrefix[]={0x48,0x83,0xec,0x28,0x8b,0x05};
        const unsigned char clearPrefix[]={0x40,0x53,0x48,0x83,0xec,0x20,0x33,0xdb,0x39,0x1d};
        if (memcmp(checks,checksPrefix,sizeof(checksPrefix)) ||
            checks[10]!=0x85 || checks[11]!=0xc0 ||
            memcmp(clear,clearPrefix,sizeof(clearPrefix)) ||
            clear[32]!=0x48 || clear[33]!=0x8b || clear[34]!=0x0d) return false;
        const unsigned char* count=checks+10+*reinterpret_cast<const i32*>(checks+6);
        const unsigned char* clearCount=clear+14+*reinterpret_cast<const i32*>(clear+10);
        const unsigned char* stuff=clear+39+*reinterpret_cast<const i32*>(clear+35);
        // Native instructions address the count MEMBER, not the lektor base:
        // Ogre's polymorphic allocator precedes count with its vptr.
        DeferredQueue* queue=reinterpret_cast<DeferredQueue*>(const_cast<unsigned char*>(count)-offsetof(DeferredQueue,count));
        if (clearCount!=count || stuff!=reinterpret_cast<const unsigned char*>(&queue->stuff)) return false;
        MEMORY_BASIC_INFORMATION page;
        if (!VirtualQuery(queue,&page,sizeof(page)) || page.State!=MEM_COMMIT ||
            page.AllocationBase!=GetModuleHandleW(0) ||
            (page.Protect&(PAGE_GUARD|PAGE_NOACCESS)) ||
            !(page.Protect&(PAGE_READWRITE|PAGE_WRITECOPY|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY)) ||
            reinterpret_cast<const unsigned char*>(queue)+sizeof(*queue)>
                reinterpret_cast<const unsigned char*>(page.BaseAddress)+page.RegionSize ||
            queue->size()>queue->capacity() || queue->capacity()>1048576) return false;
        delayedQueue=queue; return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
struct Journal {
    Building* object; unsigned int hand[5],generation; GameData* data; u64 id; bool replica,generated,unsafeReferences;
};
// One uncertain birth fences further creation, including across authority
// changes. A known instance may settle on a later complete native census;
// an unknown partial birth stays fenced until the native journal reset.
struct PendingCreation {
    bool active,handKnown;
    Building* object;
    unsigned int hand[5],generation;
    ProceduralObject expected;
    i32 x,z;
};
PendingCreation pendingCreation={0};
struct WorkToken {
    unsigned int generation; GameData* data; GameSaveState* save; FactoryCallbackInterface* callback; Ogre::Vector3 position; bool bedsOnly;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    DeferredLineage lineage;
    environment::NativeNestBinding nestOrigin;
#endif
};
struct DelayedToken {
    unsigned int generation; TownBase* town; GameData* nest; Ogre::Vector3 position; unsigned int townHand[5],inside[5]; bool active;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    u64 diagnosticOccurrence; bool diagnosticActivated;
    environment::NativeNestBinding nestOrigin;
#endif
};
std::map<Building*,Journal> journal;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
environment::NativeNestChildOrigins nestChildOrigins;
#endif
std::map<void*,WorkToken> workTokens;
std::map<void*,DelayedToken> delayedTokens;
std::map<std::pair<i32,i32>,bool> readyRegions;
CRITICAL_SECTION recordsLock;
bool lockInitialized=false;
void lockRecords() { EnterCriticalSection(&recordsLock); }
void unlockRecords() { LeaveCriticalSection(&recordsLock); }
void pushOrigin(bool generated,bool bedsOnly=false) {
    if (depth<64) {
        scopes[depth].generation=generation; scopes[depth].generated=generated;
        scopes[depth].bedsOnly=bedsOnly;
#ifdef KENSHICOOP_HARNESS
        scopes[depth].source=0; scopes[depth].activeLevel=false; scopes[depth].workSid[0]=0;
#ifdef KENSHICOOP_NET_DIAG
        scopes[depth].lineage=DeferredLineage();
        scopes[depth].nestOrigin=environment::NativeNestBinding();
        if (depth && scopes[depth-1].generation==generation) {
            scopes[depth].lineage=scopes[depth-1].lineage;
            scopes[depth].nestOrigin=scopes[depth-1].nestOrigin;
        }
#endif
#endif
    }
    ++depth;
    InterlockedIncrement(&activeScopes);
}
void popOrigin() { if (depth) { --depth; InterlockedDecrement(&activeScopes); } }
bool originActive() { return depth && depth<=64 && scopes[depth-1].generated && scopes[depth-1].generation==generation; }
void copyHand(const hand& h,unsigned int out[5]) { out[0]=(unsigned int)h.type; out[1]=h.container; out[2]=h.containerSerial; out[3]=h.index; out[4]=h.serial; }
#ifdef KENSHICOOP_HARNESS
struct SourceIdentityHand {
    unsigned int words[5];
    explicit SourceIdentityHand(const unsigned int h[5]) { memcpy(words,h,sizeof(words)); }
    bool operator<(const SourceIdentityHand& other) const {
        return memcmp(words,other.words,sizeof(words))<0;
    }
};
struct SourceIdentityTrace {
    ProceduralBedSourceIdentity identity;
    char sid[48],birthSlot[48];
    bool invalid,pendingSavedBirth;
};
std::map<SourceIdentityHand,SourceIdentityTrace> sourceIdentities;
// These are bounded observations, not a native ownership registry. Nothing
// here changes generated/saved classification, READY, or deletion permission.
bool sourceTextBytes(const SourceText& text,char* out,size_t capacity) {
    if (text.flags!=3 || text.copied!=text.length || text.length>=capacity) return false;
    for (unsigned int i=0;i<text.copied;++i) {
        const char hi=text.hex[i*2],lo=text.hex[i*2+1];
        const int h=hi>='0' && hi<='9'?hi-'0':hi>='a' && hi<='f'?hi-'a'+10:-1;
        const int l=lo>='0' && lo<='9'?lo-'0':lo>='a' && lo<='f'?lo-'a'+10:-1;
        if (h<0 || l<0 || !(h || l)) return false;
        out[i]=(char)((h<<4)|l);
    }
    out[text.copied]=0; return true;
}
bool sourceFrameText(const char* text,unsigned long long length,size_t capacity) {
    return length<capacity && text[(size_t)length]==0 && !memchr(text,0,(size_t)length);
}
bool sourceFrameReadable(const ProceduralBedRead& row) {
    return row.identityTrace && row.identityRead && row.parentTrace && row.parentExists &&
        row.parentRead && row.parentHandRead && row.parentCurrent && row.parentInsideRead &&
        row.parentInsideMatches && !row.parentOwnerPlayer &&
        sourceFrameText(row.instanceUid,row.instanceUidLength,sizeof(row.instanceUid)) &&
        sourceFrameText(row.layoutIdentity,row.layoutLength,sizeof(row.layoutIdentity)) &&
        row.parentSidLength && sourceFrameText(row.parentSid,row.parentSidLength,sizeof(row.parentSid)) &&
        row.parentUidLength && sourceFrameText(row.parentUid,row.parentUidLength,sizeof(row.parentUid));
}
void noteSourceBirth(Building* bed,const ProceduralBedBirth& birth) {
    unsigned int h[5];
    if (!subsetTraceEnabled || !readObjectHand(bed,h) || birth.sourceReadFlags!=15 ||
        !birth.sourceStatePresent || !birth.sourceInstancePresent ||
        !birth.sourceContainerPresent || !birth.sourceBasePresent) return;
    char sid[48],uid[80],source[80];
    if (!sourceTextBytes(birth.sourceBaseSid,sid,sizeof(sid)) ||
        !sourceTextBytes(birth.sourceInstanceId,uid,sizeof(uid)) ||
        !sourceTextBytes(birth.sourceName,source,sizeof(source)) ||
        !uid[0] || !source[0]) return;
    const bool initial=birth.origin==1 && birth.scopeGenerated && birth.scopeBedsOnly &&
        birth.sourceBaseDatafile && birth.scopeSource==2 &&
        birth.scopeGeneration==birth.generation && (birth.saveFlags&3)==3;
    lockRecords();
    const SourceIdentityHand key(h);
    std::map<SourceIdentityHand,SourceIdentityTrace>::iterator it=sourceIdentities.find(key);
    if (birth.generation==generation && it==sourceIdentities.end() && initial &&
        sourceIdentities.size()<128 && strlen(uid)<sizeof(SourceIdentityTrace().birthSlot)) {
        SourceIdentityTrace value={};
        value.identity.generation=birth.generation;
        strcpy(value.sid,sid); strcpy(value.birthSlot,uid);
        strcpy(value.identity.sourceName,source);
        sourceIdentities.insert(std::make_pair(key,value));
    } else if (birth.generation==generation && it!=sourceIdentities.end()) {
        SourceIdentityTrace& value=it->second;
        if (value.identity.generation!=generation || strcmp(value.sid,sid)!=0) value.invalid=true;
        else if (birth.origin==0 && (birth.saveFlags&3)==1 && value.identity.savedAlias &&
                 strcmp(uid,value.identity.savedUid)==0) {
            value.pendingSavedBirth=true; value.identity.savedReload=false;
        } else if (!initial || strcmp(uid,value.birthSlot)!=0 ||
                   strcmp(source,value.identity.sourceName)!=0) value.invalid=true;
    }
    unlockRecords();
}
void rememberSourceFrame(const ProceduralBedRead& row) {
    if (!sourceFrameReadable(row)) return;
    lockRecords();
    std::map<SourceIdentityHand,SourceIdentityTrace>::iterator it=sourceIdentities.find(SourceIdentityHand(row.hand));
    if (it!=sourceIdentities.end() && !it->second.invalid && row.sourceGeneration==generation &&
        it->second.identity.generation==generation && strcmp(it->second.sid,row.object.sid)==0) {
        SourceIdentityTrace& value=it->second;
        ProceduralBedSourceIdentity& identity=value.identity;
        if (!identity.canonical && !row.instanceUidLength &&
            strcmp(row.layoutIdentity,value.birthSlot)==0) {
            identity.base=row.instanceBase; identity.mod=row.instanceMod;
            identity.modified=row.instanceModified;
            strcpy(identity.layoutUid,row.layoutIdentity);
            strcpy(identity.parentSid,row.parentSid); strcpy(identity.parentUid,row.parentUid);
            identity.canonical=true;
        } else if (value.pendingSavedBirth && identity.canonical && identity.savedAlias &&
                   row.instanceUidLength && strcmp(row.instanceUid,identity.savedUid)==0 &&
                   strcmp(row.parentSid,identity.parentSid)==0 &&
                   strcmp(row.parentUid,identity.parentUid)==0) {
            identity.savedReload=true; value.pendingSavedBirth=false;
        }
    }
    unlockRecords();
}
bool copySourceIdentity(const ProceduralBedRead& row,ProceduralBedSourceIdentity* out) {
    if (!out) return false;
    memset(out,0,sizeof(*out));
    if (!subsetTraceEnabled || !sourceFrameReadable(row)) return false;
    lockRecords();
    std::map<SourceIdentityHand,SourceIdentityTrace>::const_iterator it=sourceIdentities.find(SourceIdentityHand(row.hand));
    bool valid=it!=sourceIdentities.end() && !it->second.invalid &&
        row.sourceGeneration==generation && it->second.identity.generation==generation;
    if (valid) {
        const SourceIdentityTrace& value=it->second;
        const ProceduralBedSourceIdentity& identity=value.identity;
        valid=identity.canonical && strcmp(value.sid,row.object.sid)==0 &&
            strcmp(identity.parentSid,row.parentSid)==0 && strcmp(identity.parentUid,row.parentUid)==0;
        if (valid && row.instanceUidLength)
            valid=identity.savedAlias && strcmp(identity.savedUid,row.instanceUid)==0;
        else if (valid)
            valid=!identity.savedAlias && row.instanceBase==identity.base &&
                row.instanceMod==identity.mod && row.instanceModified==identity.modified &&
                strcmp(row.layoutIdentity,identity.layoutUid)==0;
        if (valid) *out=identity;
    }
    unlockRecords(); return valid;
}
struct SaveAliasSpan {
    SaveAliasSpan* previous;
    unsigned int generation,hand[5],ctorCount;
    InstanceID* member;
    GameSaveState* output;
    GameDataContainer* source;
    GameData* collection;
    bool ctorValid;
    char uid[80];
    char sid[48];
};
__declspec(thread) SaveAliasSpan* activeSaveAlias=0;
#endif
struct NativeSaveIdentity {
    InstanceID* member;
    std::string uid;
    short base,mod;
    bool modified;
};
#ifdef KENSHICOOP_HARNESS
struct NativeSerializedItemFacts {
    unsigned int read,fault,hand[5],properOwner[5],inventoryOwner[5],inside[5];
    int groupMatches,inInventory,equipped,visible,creatingPhysical,physicalFlag,physical,onGround;
    int ownerPlayer,hasInventory;
};
#endif
struct NativeGroupSaveSpan {
    NativeGroupSaveSpan* previous;
    GameDataContainer* source;
    GameData* base;
    NativeSaveIdentity identity;
    bool captured;
    RootObjectBase* observedGroup; // Borrowed only for this lexical native save.
    NativeEnvironmentGroupSaveWitness* witness;
    bool witnessValid;
#ifdef KENSHICOOP_HARNESS
    unsigned int associationEvents;
    u32 captureTag;
    const char* diagnosticStage;
    unsigned int diagnosticMemberCountBefore;
    int diagnosticType;
    bool diagnosticFailure;
    NativeSerializedItemFacts diagnosticBefore;
#endif
};
__declspec(thread) NativeGroupSaveSpan* nativeGroupSaveSpan=0;
void preserveNativeSaveIdentity(GameDataContainer* source,GameData* base,InstanceID* id) {
    NativeGroupSaveSpan* span=nativeGroupSaveSpan;
    if (!span || source!=span->source) return;
    if (!id || base!=span->base || span->captured)
        throw std::runtime_error("unsupported native group save identity constructor");
    NativeSaveIdentity& saved=span->identity;
    saved.uid=id->uid; // Allocation completes before the native constructor mutates it.
    saved.member=id;saved.base=id->baseIndex;
    saved.mod=id->modIndex;saved.modified=id->modified;
    span->captured=true;
}
void restoreNativeSaveIdentities(NativeGroupSaveSpan* span) {
    if (!span->captured) return;
    NativeSaveIdentity& saved=span->identity;
    saved.member->uid.swap(saved.uid); // No allocation during exception cleanup.
    saved.member->baseIndex=saved.base;saved.member->modIndex=saved.mod;
    saved.member->modified=saved.modified;
}
void invokeNativeGroupSave(RootObjectBase* object,GameDataContainer* source,
        GameData* collection,GameSaveState** out) {
    *out=new GameSaveState(object->serialise(source,collection,0));
}
#ifdef KENSHICOOP_HARNESS
void observeNativeGroupAssociation(NativeGroupSaveSpan* span,const char* phase);
#endif
bool nativeGroupSaveSeh(RootObjectBase* object,GameDataContainer* source,
        GameData* collection,GameSaveState** out,NativeGroupSaveSpan* span) {
    bool completed=false;
    __try {
        nativeGroupSaveSpan=span;
        __try { invokeNativeGroupSave(object,source,collection,out);completed=true; }
        __finally {
            nativeGroupSaveSpan=span->previous;
            #ifdef KENSHICOOP_HARNESS
            // Read preserved UID before restoration swaps in the native output UID.
            observeNativeGroupAssociation(span,"group-exit-before-identity-restore");
            #endif
            restoreNativeSaveIdentities(span);
        }
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { completed=false; }
    return completed;
}
// The SDK's nonvirtual thunk binds the public Item::_serialise signature.
// x64 scalar/pointer return: RCX=Item, RDX=container, R8D=type, RAX=leaf.
typedef GameData* (__fastcall* NativeItemSerialiseFn)(Item*,GameDataContainer*,itemType);
NativeItemSerialiseFn nativeItemSerialiseOriginal=0;
#ifdef KENSHICOOP_HARNESS
void captureNativeSerializedItem(Item*,NativeGroupSaveSpan*,NativeSerializedItemFacts*);
void captureNativeSerializedItemProtected(Item*,NativeGroupSaveSpan*,NativeSerializedItemFacts*);
void observeNativeGroupMemberFailure(NativeGroupSaveSpan*,Item*,GameDataContainer*,GameData*,unsigned int);
#define GROUP_MEMBER_TEST(stage,test) (span->diagnosticStage=stage,(test))
#else
#define GROUP_MEMBER_TEST(stage,test) (test)
#endif
void invalidateNativeGroupMember(NativeGroupSaveSpan* span,Item* item,GameDataContainer* container,
        GameData* leaf,unsigned int exception=0) {
    span->witnessValid=false;
#ifdef KENSHICOOP_HARNESS
    observeNativeGroupMemberFailure(span,item,container,leaf,exception);
#endif
}
bool beginNativeGroupMember(Item* item,GameDataContainer* container,itemType type,
        NativeGroupSaveSpan* span) {
    if (!span || !span->witness) return false;
    __try {
#ifdef KENSHICOOP_HARNESS
        if (!span->diagnosticFailure) span->diagnosticStage="begin.group_backreference";
        span->diagnosticType=(int)type;span->diagnosticMemberCountBefore=span->witness->memberCount;
#endif
        if (!item || static_cast<const void*>(item->itemGroup)!=static_cast<const void*>(span->observedGroup))
            return false;
        NativeEnvironmentGroupSaveWitness& out=*span->witness;
#ifdef KENSHICOOP_HARNESS
        if (span->captureTag && !span->diagnosticFailure)
            captureNativeSerializedItemProtected(item,span,&span->diagnosticBefore);
#endif
        if (GROUP_MEMBER_TEST("begin.second_member",out.memberCount!=0)) {
            out.memberCount=2;invalidateNativeGroupMember(span,item,container,0);return false;
        }
        out.memberCount=1;
        if (GROUP_MEMBER_TEST("begin.container_mismatch",container!=span->source) ||
            GROUP_MEMBER_TEST("begin.type_not_item",type!=ITEM) ||
            GROUP_MEMBER_TEST("begin.child_state",!readEnvironmentGroupChildState(item,&out.before))) {
            invalidateNativeGroupMember(span,item,container,0);return false;
        }
        out.item=item;memcpy(out.hand,out.before.hand,sizeof(out.hand));
        return true;
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        invalidateNativeGroupMember(span,item,container,0,GetExceptionCode());return false;
    }
}
void finishNativeGroupMember(Item* item,GameDataContainer* container,GameData* leaf,
        NativeGroupSaveSpan* span) {
    __try {
        NativeEnvironmentGroupSaveWitness& out=*span->witness;
        if (GROUP_MEMBER_TEST("finish.span_changed",nativeGroupSaveSpan!=span) ||
            GROUP_MEMBER_TEST("finish.item_changed",out.item!=item) ||
            GROUP_MEMBER_TEST("finish.member_count",out.memberCount!=1) ||
            GROUP_MEMBER_TEST("finish.container_mismatch",container!=span->source) ||
            GROUP_MEMBER_TEST("finish.leaf_null",!leaf) ||
            GROUP_MEMBER_TEST("finish.leaf_type_not_item",leaf->type!=ITEM) ||
            GROUP_MEMBER_TEST("finish.leaf_source_mismatch",leaf->sourceContainer!=span->source) ||
            GROUP_MEMBER_TEST("finish.group_backreference",static_cast<const void*>(item->itemGroup)!=static_cast<const void*>(span->observedGroup)) ||
            GROUP_MEMBER_TEST("finish.child_state",!readEnvironmentGroupChildState(item,&out.after)) ||
            GROUP_MEMBER_TEST("finish.child_hand_changed",memcmp(out.hand,out.after.hand,sizeof(out.hand)))) {
            invalidateNativeGroupMember(span,item,container,leaf);return;
        }
#ifdef KENSHICOOP_HARNESS
        span->diagnosticStage="finish.leaf_sid_lookup";
#endif
        const auto& all=span->source->gamedataSID;
        const auto found=all.find(leaf->stringID);
        if (GROUP_MEMBER_TEST("finish.leaf_sid_absent",found==all.end()) ||
            GROUP_MEMBER_TEST("finish.leaf_sid_points_elsewhere",found->second!=leaf)) {
            invalidateNativeGroupMember(span,item,container,leaf);return;
        }
        out.leaf=leaf;
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        invalidateNativeGroupMember(span,item,container,leaf,GetExceptionCode());
    }
}
#undef GROUP_MEMBER_TEST
#ifdef KENSHICOOP_HARNESS
typedef bool (__fastcall* NativeItemPhysicalFn)(const Item*);
typedef bool (__fastcall* NativeItemOnGroundFn)(const InventoryItemBase*);
NativeItemPhysicalFn nativeItemPhysical=0;
NativeItemOnGroundFn nativeItemOnGround=0;
volatile LONG nativeItemAssociationEvents=0; // Process cap; never reset on world/load.
void captureNativeSerializedItem(Item* item,NativeGroupSaveSpan* span,NativeSerializedItemFacts* out) {
    memset(out,0,sizeof(*out));
    out->groupMatches=out->inInventory=out->equipped=out->visible=-1;
    out->creatingPhysical=out->physicalFlag=out->physical=out->onGround=-1;
    out->ownerPlayer=out->hasInventory=-1;
    if (!item) return;
    __try { copyHand(item->getHandle(),out->hand);out->read|=1; }
    __except(EXCEPTION_EXECUTE_HANDLER) { out->fault|=1; }
    // itemGroup stays opaque: no cast, dereference, resolution or registry mutation.
    __try { out->groupMatches=static_cast<const void*>(item->itemGroup)==
        static_cast<const void*>(span->observedGroup)?1:0;out->read|=2; }
    __except(EXCEPTION_EXECUTE_HANDLER) { out->fault|=2; }
    __try {
        out->inInventory=item->isInInventory?1:0;out->equipped=item->isEquipped?1:0;
        out->visible=item->visible?1:0;out->creatingPhysical=item->creatingPhysical?1:0;
        out->physicalFlag=item->_isPhysical?1:0;out->read|=4;
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->fault|=4; }
    __try { copyHand(item->properOwner,out->properOwner);out->read|=8; }
    __except(EXCEPTION_EXECUTE_HANDLER) { out->fault|=8; }
    __try { copyHand(item->_whosInventoryWeAreIn,out->inventoryOwner);out->read|=16; }
    __except(EXCEPTION_EXECUTE_HANDLER) { out->fault|=16; }
    __try { copyHand(item->isInsideBuilding,out->inside);out->read|=32; }
    __except(EXCEPTION_EXECUTE_HANDLER) { out->fault|=32; }
    __try { if (nativeItemPhysical) { out->physical=nativeItemPhysical(item)?1:0;out->read|=64; } }
    __except(EXCEPTION_EXECUTE_HANDLER) { out->fault|=64; }
    __try { if (nativeItemOnGround) { out->onGround=nativeItemOnGround(item)?1:0;out->read|=128; } }
    __except(EXCEPTION_EXECUTE_HANDLER) { out->fault|=128; }
    if (span->captureTag) {
        __try { out->ownerPlayer=item->owner?(item->owner->isPlayer?1:0):0;out->read|=256; }
        __except(EXCEPTION_EXECUTE_HANDLER) { out->fault|=256; }
        __try { out->hasInventory=item->getInventory()?1:0;out->read|=512; }
        __except(EXCEPTION_EXECUTE_HANDLER) { out->fault|=512; }
    }
}
void captureNativeSerializedItemProtected(Item* item,NativeGroupSaveSpan* span,NativeSerializedItemFacts* out) {
    try { captureNativeSerializedItem(item,span,out); } catch (...) {}
}
void logNativeMemberFailureFacts(u32 tag,const char* phase,const NativeSerializedItemFacts& row) {
    char line[1408];_snprintf(line,sizeof(line)-1,
        "[environment-native] GROUP-MEMBER-FIRST-FACTS captureTag=%u phase=%s observeOnly=1 "
        "readMask=%u faultMask=%u unknown=-1 hand=%u,%u,%u,%u,%u groupMatches=%d "
        "isInInventory=%d isEquipped=%d visible=%d creatingPhysical=%d _isPhysical=%d nativePhysical=%d onGround=%d ownerPlayer=%d hasInventory=%d "
        "properOwner=%u,%u,%u,%u,%u inventoryOwner=%u,%u,%u,%u,%u insideBuilding=%u,%u,%u,%u,%u",
        tag,phase,row.read,row.fault,row.hand[0],row.hand[1],row.hand[2],row.hand[3],row.hand[4],
        row.groupMatches,row.inInventory,row.equipped,row.visible,row.creatingPhysical,row.physicalFlag,row.physical,row.onGround,
        row.ownerPlayer,row.hasInventory,
        row.properOwner[0],row.properOwner[1],row.properOwner[2],row.properOwner[3],row.properOwner[4],
        row.inventoryOwner[0],row.inventoryOwner[1],row.inventoryOwner[2],row.inventoryOwner[3],row.inventoryOwner[4],
        row.inside[0],row.inside[1],row.inside[2],row.inside[3],row.inside[4]);
    line[sizeof(line)-1]=0;coop::logLine(line);
}
void observeNativeGroupMemberFailureSeh(NativeGroupSaveSpan* span,Item* item,
        GameDataContainer* container,GameData* leaf,unsigned int exception) {
    __try {
        unsigned int childException=0;
        const char* childReason="not_called";
        if (!strcmp(span->diagnosticStage,"begin.child_state") ||
            !strcmp(span->diagnosticStage,"finish.child_state"))
            childReason=environmentGroupChildReadFailure(&childException);
        NativeSerializedItemFacts after;captureNativeSerializedItem(item,span,&after);
        unsigned int groupHand[5]={0},groupRead=0,groupFault=0;
        __try { copyHand(span->observedGroup->getHandle(),groupHand);groupRead=1; }
        __except(EXCEPTION_EXECUTE_HANDLER) { groupFault=GetExceptionCode(); }
        unsigned int leafRead=0,leafFault=0;int leafType=-1,leafSourceMatches=-1,leafIdentityMatches=-1;
        ULONG_PTR leafSource=0;SourceText sid={};
        if (leaf) {
            __try { leafType=(int)leaf->type;captureSourceText(leaf->stringID,sid);leafRead|=1; }
            __except(EXCEPTION_EXECUTE_HANDLER) { leafFault|=1; }
            __try {
                leafSource=reinterpret_cast<ULONG_PTR>(leaf->sourceContainer);
                leafSourceMatches=leaf->sourceContainer==span->source?1:0;leafRead|=2;
            } __except(EXCEPTION_EXECUTE_HANDLER) { leafFault|=2; }
            __try {
                const auto& all=span->source->gamedataSID;const auto found=all.find(leaf->stringID);
                leafIdentityMatches=found!=all.end() && found->second==leaf?1:0;leafRead|=4;
            } __except(EXCEPTION_EXECUTE_HANDLER) { leafFault|=4; }
        }
        char line[2048];_snprintf(line,sizeof(line)-1,
            "[environment-native] GROUP-MEMBER-FIRST-FAIL captureTag=%u observeOnly=1 stage=%s childReason=%s "
            "exception=%08x childException=%08x group=%p groupHand=%u,%u,%u,%u,%u groupRead=%u groupException=%08x "
            "item=%p witnessItem=%p memberCountBefore=%u memberCount=%u argType=%d container=%p capsuleSource=%p containerMatches=%d "
            "leaf=%p leafReadMask=%u leafFaultMask=%u leafType=%d leafSource=%Ix leafSourceMatches=%d leafIdentityMatches=%d "
            "sidLength=%llu sidFlags=%u sidCopied=%u sidHex=%s textByteCap=160 witnessValid=0 complete=0 admission=unchanged",
            span->captureTag,span->diagnosticStage,childReason,exception,childException,
            span->observedGroup,groupHand[0],groupHand[1],groupHand[2],groupHand[3],groupHand[4],groupRead,groupFault,
            item,span->witness->item,span->diagnosticMemberCountBefore,span->witness->memberCount,span->diagnosticType,
            container,span->source,container==span->source?1:0,
            leaf,leafRead,leafFault,leafType,leafSource,leafSourceMatches,leafIdentityMatches,
            sid.length,sid.flags,sid.copied,sid.hex);
        line[sizeof(line)-1]=0;coop::logLine(line);
        logNativeMemberFailureFacts(span->captureTag,"before",span->diagnosticBefore);
        logNativeMemberFailureFacts(span->captureTag,"after",after);
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {}
}
void observeNativeGroupMemberFailure(NativeGroupSaveSpan* span,Item* item,GameDataContainer* container,
        GameData* leaf,unsigned int exception) {
    if (!span->captureTag || span->diagnosticFailure) return;
    span->diagnosticFailure=true; // Never replace this span's first invalidating predicate.
    if (!claimEnvironmentCaptureWitnessFailure()) return; // At most three lexical rows per opted capture.
    try { observeNativeGroupMemberFailureSeh(span,item,container,leaf,exception); } catch (...) {}
}
void logNativeSerializedItem(unsigned int event,const char* phase,const NativeSerializedItemFacts& row) {
    char line[1408];
    _snprintf(line,sizeof(line)-1,
        "[environment-native] NativeSerializedItemAssociation event=%u phase=%s observeOnly=1 ack=0 eventCap=8 "
        "readMask=%u faultMask=%u unknown=-1 hand=%u.%u.%u.%u.%u groupMatches=%d "
        "isInInventory=%d isEquipped=%d visible=%d creatingPhysical=%d _isPhysical=%d nativePhysical=%d onGround=%d "
        "properOwner=%u.%u.%u.%u.%u inventoryOwner=%u.%u.%u.%u.%u insideBuilding=%u.%u.%u.%u.%u",
        event,phase,row.read,row.fault,row.hand[0],row.hand[1],row.hand[2],row.hand[3],row.hand[4],
        row.groupMatches,row.inInventory,row.equipped,row.visible,row.creatingPhysical,row.physicalFlag,row.physical,row.onGround,
        row.properOwner[0],row.properOwner[1],row.properOwner[2],row.properOwner[3],row.properOwner[4],
        row.inventoryOwner[0],row.inventoryOwner[1],row.inventoryOwner[2],row.inventoryOwner[3],row.inventoryOwner[4],
        row.inside[0],row.inside[1],row.inside[2],row.inside[3],row.inside[4]);
    line[sizeof(line)-1]=0;coop::logLine(line);
}
void observeNativeItemEntry(Item* item,NativeGroupSaveSpan* span,unsigned int event) {
    NativeSerializedItemFacts before;
    captureNativeSerializedItem(item,span,&before);
    span->associationEvents|=1u<<(event-1);
    logNativeSerializedItem(event,"before",before);
}
void captureNativeItemLeaf(GameData* leaf,GameDataContainer* container,NativeGroupSaveSpan* span,
        unsigned int event,itemType type) {
    unsigned int read=0,fault=0;int leafType=-1,sourceMatches=-1,identityMatches=-1;
    ULONG_PTR leafSource=0;SourceText sid={};
    if (leaf) {
        __try { leafType=(int)leaf->type;read|=1;captureSourceText(leaf->stringID,sid); }
        __except(EXCEPTION_EXECUTE_HANDLER) { fault|=1; }
        __try {
            leafSource=reinterpret_cast<ULONG_PTR>(leaf->sourceContainer);
            sourceMatches=leaf->sourceContainer==span->source?1:0;read|=2;
        } __except(EXCEPTION_EXECUTE_HANDLER) { fault|=2; }
        // Exact SID lookup in this capsule's public map, not a recipe/ref guess.
        __try {
            const auto& all=span->source->gamedataSID;
            const auto found=all.find(leaf->stringID);
            identityMatches=found!=all.end() && found->second==leaf?1:0;read|=4;
        } __except(EXCEPTION_EXECUTE_HANDLER) { fault|=4; }
    }
    char line[1408];
    _snprintf(line,sizeof(line)-1,
        "[environment-native] NativeSerializedItemAssociation event=%u phase=leaf observeOnly=1 ack=0 eventCap=8 capReached=%d "
        "argType=%d argContainerMatchesCapsule=%d leaf=%p leafSource=%Ix readMask=%u faultMask=%u unknown=-1 "
        "leafType=%d sourceMatchesCapsule=%d identityMatchesCapsule=%d "
        "sidLength=%llu sidFlags=%u sidCopied=%u sidHex=%s textByteCap=160 truncated=%d",
        event,event==8?1:0,(int)type,container==span->source?1:0,leaf,leafSource,read,fault,
        leafType,sourceMatches,identityMatches,sid.length,sid.flags,sid.copied,sid.hex,(sid.flags&4)?1:0);
    line[sizeof(line)-1]=0;coop::logLine(line);
}
void observeNativeItemReturn(Item* item,GameDataContainer* container,NativeGroupSaveSpan* span,
        unsigned int event,itemType type,GameData* leaf) {
    NativeSerializedItemFacts after;
    captureNativeSerializedItem(item,span,&after);
    logNativeSerializedItem(event,"after",after);
    captureNativeItemLeaf(leaf,container,span,event,type);
}
void observeNativeItemSeh(Item* item,GameDataContainer* container,NativeGroupSaveSpan* span,
        unsigned int event,itemType type,GameData* leaf,bool before) {
    __try {
        if (before) observeNativeItemEntry(item,span,event);
        else observeNativeItemReturn(item,container,span,event,type,leaf);
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {}
}
// Keep C++ exception isolation outside SEH/POD capture frames (MSVC v100).
// Crucially the original call is outside both observer exception boundaries.
#endif
GameData* __fastcall nativeItemSerialiseHook(Item* item,GameDataContainer* container,itemType type) {
    NativeGroupSaveSpan* span=nativeGroupSaveSpan;
    bool member=false;
    try { member=beginNativeGroupMember(item,container,type,span); }
    catch (...) { if (span) invalidateNativeGroupMember(span,item,container,0,0xe06d7363); }
    // Bootstrap needs the native item -> saved UID association in both builds.
    EnvironmentLoadedSerialiseWitness loaded;loaded.captured=false;loaded.captureToken=0;
    try {
        environmentLoadedSerialiseBefore(item,container,(int)type,&loaded);
    } catch (...) {
        abortEnvironmentLoadedSerialiseAliases();loaded.captured=false;
    }
#ifdef KENSHICOOP_HARNESS
    unsigned int event=0;
    if (span) {
        const LONG ticket=InterlockedCompareExchange(&nativeItemAssociationEvents,0,0);
        if (ticket<8 && InterlockedCompareExchange(&nativeItemAssociationEvents,ticket+1,ticket)==ticket)
            event=(unsigned int)ticket+1;
    }
    if (event) { try { observeNativeItemSeh(item,container,span,event,type,0,true); } catch (...) {} }
#endif
    GameData* result=nativeItemSerialiseOriginal(item,container,type);
    if (member) {
        try { finishNativeGroupMember(item,container,result,span); }
        catch (...) { invalidateNativeGroupMember(span,item,container,result,0xe06d7363); }
    }
    if (loaded.captured || loaded.captureToken) {
        try {
            environmentLoadedSerialiseAfter(item,container,(int)type,result,loaded);
        } catch (...) {
            abortEnvironmentLoadedSerialiseAliases();
        }
    }
#ifdef KENSHICOOP_HARNESS
    if (event) { try { observeNativeItemSeh(item,container,span,event,type,result,false); } catch (...) {} }
#endif
    return result;
}
#ifdef KENSHICOOP_HARNESS
void observeNativeGroupAssociationSeh(NativeGroupSaveSpan* span,const char* phase) {
    if (!span->associationEvents) return;
    unsigned int groupHand[5]={0},read=0,fault=0,identityGeneration=0;
    SourceText sid={},source={},instance={};
    __try {
        copyHand(span->observedGroup->getHandle(),groupHand);read|=1;
        if (span->base) captureSourceText(span->base->stringID,sid);
        captureSourceText(span->source->name,source);
        identityGeneration=groundItemIdentityGeneration();read|=2;
        if (span->captured) { captureSourceText(span->identity.uid,instance);read|=4; }
    } __except(EXCEPTION_EXECUTE_HANDLER) { fault|=1; }
    char line[2048];
    _snprintf(line,sizeof(line)-1,
        "[environment-native] NativeSerializedItemAssociation phase=%s eventMask=%u observeOnly=1 ack=0 eventCap=8 textByteCap=160 "
        "group=%p capsuleSource=%p groupHand=%u.%u.%u.%u.%u identityGeneration=%u readMask=%u faultMask=%u "
        "sourceInstanceProof=existing_preserved_native_constructor_uid registeredSourceLookup=not_called "
        "groupSidLength=%llu groupSidFlags=%u groupSidCopied=%u groupSidHex=%s "
        "sourceLength=%llu sourceFlags=%u sourceCopied=%u sourceHex=%s "
        "instanceLength=%llu instanceFlags=%u instanceCopied=%u instanceHex=%s truncated=%d",
        phase,span->associationEvents,span->observedGroup,span->source,
        groupHand[0],groupHand[1],groupHand[2],groupHand[3],groupHand[4],identityGeneration,read,fault,
        sid.length,sid.flags,sid.copied,sid.hex,source.length,source.flags,source.copied,source.hex,
        instance.length,instance.flags,instance.copied,instance.hex,
        ((sid.flags|source.flags|instance.flags)&4)?1:0);
    line[sizeof(line)-1]=0;coop::logLine(line);
}
void observeNativeGroupAssociationProtected(NativeGroupSaveSpan* span,const char* phase) {
    __try { observeNativeGroupAssociationSeh(span,phase); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {}
}
void observeNativeGroupAssociation(NativeGroupSaveSpan* span,const char* phase) {
    try { observeNativeGroupAssociationProtected(span,phase); } catch (...) {}
}
#endif
bool nativeItemAssociationAddressSupported(intptr_t address) {
#ifdef _M_X64
    MEMORY_BASIC_INFORMATION info={};
    if (!address || VirtualQuery(reinterpret_cast<const void*>(address),&info,sizeof(info))!=sizeof(info) ||
        info.State!=MEM_COMMIT || (info.Protect&(PAGE_GUARD|PAGE_NOACCESS))) return false;
    const DWORD protection=info.Protect&0xff;
    return protection==PAGE_EXECUTE || protection==PAGE_EXECUTE_READ ||
        protection==PAGE_EXECUTE_READWRITE || protection==PAGE_EXECUTE_WRITECOPY;
#else
    return false;
#endif
}
#ifdef KENSHICOOP_HARNESS
void captureBedIdentity(Building* bed,ProceduralBedRead* out) {
    out->identityTrace=true;
    lockRecords();
    out->sourceGeneration=generation;
    out->sourceBirthSamples=(unsigned int)InterlockedCompareExchange(&subsetBirthSamples,0,0);
    unlockRecords();
    __try {
        out->identityObjectAddress=bed;
        out->identityMemberAddress=&bed->instanceID;
        const InstanceID& identity=bed->instanceID;
        out->instanceBase=identity.baseIndex; out->instanceMod=identity.modIndex;
        out->instanceModified=identity.modified?1:0;
        out->instanceUidLength=identity.uid.size(); out->layoutLength=bed->layoutInstanceID.size();
        const size_t uidBytes=identity.uid.size()<sizeof(out->instanceUid)-1?identity.uid.size():sizeof(out->instanceUid)-1;
        const size_t layoutBytes=bed->layoutInstanceID.size()<sizeof(out->layoutIdentity)-1?bed->layoutInstanceID.size():sizeof(out->layoutIdentity)-1;
        memcpy(out->instanceUid,identity.uid.c_str(),uidBytes); out->instanceUid[uidBytes]=0;
        memcpy(out->layoutIdentity,bed->layoutInstanceID.c_str(),layoutBytes); out->layoutIdentity[layoutBytes]=0;
        out->identityRead=true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->identityRead=false; }
}
void captureParentIdentity(GameWorld* world,Building* bed,ProceduralBedRead* out) {
    out->parentTrace=true;
    __try {
        copyHand(bed->isInsideBuilding,out->parentInsideHand);
        out->parentInsideRead=true;
        Building* parent=bed->furnitureParentBuilding();
        out->parentExists=parent!=0;
        if (!parent) { out->parentRead=true; return; }
        out->parentHandRead=readObjectHand(parent,out->parentHand);
        if (!out->parentHandRead || resolveObjectByHand(out->parentHand)!=parent ||
            world->getIsInKillList(parent)) return;
        out->parentCurrent=true;
        out->parentInsideMatches=resolveObjectByHand(out->parentInsideHand)==parent;
        const InstanceID& identity=parent->instanceID;
        out->parentBase=identity.baseIndex; out->parentMod=identity.modIndex;
        out->parentModified=identity.modified?1:0;
        out->parentUidLength=identity.uid.size(); out->parentLayoutLength=parent->layoutInstanceID.size();
        const size_t uidBytes=identity.uid.size()<sizeof(out->parentUid)-1?identity.uid.size():sizeof(out->parentUid)-1;
        const size_t layoutBytes=parent->layoutInstanceID.size()<sizeof(out->parentLayout)-1?parent->layoutInstanceID.size():sizeof(out->parentLayout)-1;
        memcpy(out->parentUid,identity.uid.c_str(),uidBytes); out->parentUid[uidBytes]=0;
        memcpy(out->parentLayout,parent->layoutInstanceID.c_str(),layoutBytes); out->parentLayout[layoutBytes]=0;
        GameData* data=parent->getGameData();
        if (!data) return;
        out->parentSidLength=data->stringID.size();
        const size_t sidBytes=data->stringID.size()<sizeof(out->parentSid)-1?data->stringID.size():sizeof(out->parentSid)-1;
        memcpy(out->parentSid,data->stringID.c_str(),sidBytes); out->parentSid[sidBytes]=0;
        const Ogre::Vector3 position=parent->getPosition();
        if (!_finite(position.x) || !_finite(position.y) || !_finite(position.z)) return;
        out->parentX=position.x; out->parentY=position.y; out->parentZ=position.z;
        out->parentOwnerPlayer=parent->owner && parent->owner->isPlayer;
        out->parentRead=true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->parentRead=false; }
}
// Native x64 member aggregate return: RCX=Building, RDX=caller-owned result,
// R8=container, R9=collection, fifth stack argument=offset. Do not let a free
// C++ by-value return insert another hidden result argument.
typedef GameSaveState* (__fastcall* BedSerialiseFn)(Building*,GameSaveState*,GameDataContainer*,GameData*,PosRotPair*);
BedSerialiseFn bedSerialiseOriginal=0;
struct BedSaveIdentity {
    bool selected,read,current,parentRead,parentCurrent,insideMatches;
    unsigned int generation,hand[5],parentHand[5];
    int base,mod,modified,parentBase,parentMod,parentModified;
    unsigned int function;
    ProceduralBedBirth::SourceText sid,uid,layout,parentSid,parentUid,parentLayout;
};
void captureBedSaveFields(Building* bed,BedSaveIdentity* out) {
    __try {
        GameData* data=bed->getGameData();
        if (!data || !diagnosticBedSubset(data->stringID)) return;
        out->selected=true;
        captureSourceText(data->stringID,out->sid);
        out->function=(unsigned int)bed->specialFunction;
        if (!readObjectHand(bed,out->hand)) return;
        out->current=resolveObjectByHand(out->hand)==bed;
        const InstanceID& id=bed->instanceID;
        out->base=id.baseIndex; out->mod=id.modIndex; out->modified=id.modified?1:0;
        captureSourceText(id.uid,out->uid);
        captureSourceText(bed->layoutInstanceID,out->layout);
        out->read=true;
        Building* parent=bed->furnitureParentBuilding();
        if (!parent || !readObjectHand(parent,out->parentHand)) return;
        out->parentCurrent=resolveObjectByHand(out->parentHand)==parent;
        unsigned int inside[5]; copyHand(bed->isInsideBuilding,inside);
        out->insideMatches=memcmp(inside,out->parentHand,sizeof(inside))==0;
        const InstanceID& parentId=parent->instanceID;
        out->parentBase=parentId.baseIndex; out->parentMod=parentId.modIndex;
        out->parentModified=parentId.modified?1:0;
        captureSourceText(parentId.uid,out->parentUid);
        captureSourceText(parent->layoutInstanceID,out->parentLayout);
        GameData* parentData=parent->getGameData();
        if (!parentData) return;
        captureSourceText(parentData->stringID,out->parentSid);
        out->parentRead=true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        out->read=false; out->parentRead=false;
    }
}
void captureBedSaveIdentity(Building* bed,BedSaveIdentity* out) {
    memset(out,0,sizeof(*out));
    lockRecords(); out->generation=generation; unlockRecords();
    captureBedSaveFields(bed,out);
    // Every field-capture exit, including missing parents and read faults,
    // passes this epoch fence before the snapshot can be paired with a save.
    lockRecords();
    if (out->generation!=generation) { out->read=false; out->parentRead=false; }
    unlockRecords();
}
void logBedSaveIdentity(const char* phase,unsigned int sample,const BedSaveIdentity& o) {
    char line[4096];
    const int n=_snprintf(line,sizeof(line),
        "[procworld] SAVE_ID phase=%s generation=%u sample=%u thread=%lu read=%d current=%d hand=%u.%u.%u.%u.%u function=%u base=%d mod=%d modified=%d "
        "sidLength=%llu sidFlags=%u sidCopied=%u sidHex='%s' uidLength=%llu uidFlags=%u uidCopied=%u uidHex='%s' layoutLength=%llu layoutFlags=%u layoutCopied=%u layoutHex='%s' "
        "parentRead=%d parentCurrent=%d insideMatches=%d parentHand=%u.%u.%u.%u.%u parentBase=%d parentMod=%d parentModified=%d "
        "parentSidLength=%llu parentSidFlags=%u parentSidCopied=%u parentSidHex='%s' parentUidLength=%llu parentUidFlags=%u parentUidCopied=%u parentUidHex='%s' "
        "parentLayoutLength=%llu parentLayoutFlags=%u parentLayoutCopied=%u parentLayoutHex='%s' parentKillList=unavailable identity=local_event_only safeMutation=UNPROVEN",
        phase,o.generation,sample,(unsigned long)GetCurrentThreadId(),o.read?1:0,o.current?1:0,
        o.hand[0],o.hand[1],o.hand[2],o.hand[3],o.hand[4],o.function,o.base,o.mod,o.modified,
        o.sid.length,o.sid.flags,o.sid.copied,o.sid.hex,o.uid.length,o.uid.flags,o.uid.copied,o.uid.hex,
        o.layout.length,o.layout.flags,o.layout.copied,o.layout.hex,
        o.parentRead?1:0,o.parentCurrent?1:0,o.insideMatches?1:0,
        o.parentHand[0],o.parentHand[1],o.parentHand[2],o.parentHand[3],o.parentHand[4],
        o.parentBase,o.parentMod,o.parentModified,
        o.parentSid.length,o.parentSid.flags,o.parentSid.copied,o.parentSid.hex,
        o.parentUid.length,o.parentUid.flags,o.parentUid.copied,o.parentUid.hex,
        o.parentLayout.length,o.parentLayout.flags,o.parentLayout.copied,o.parentLayout.hex);
    if (n>=0 && (size_t)n<sizeof(line)) coop::logLine(line);
    else coop::logLine("[procworld] SAVE_ID_FORMAT_ERROR bounded row exceeded buffer");
}
void rememberSavedAlias(const SaveAliasSpan& span,const BedSaveIdentity& before,
        const BedSaveIdentity& after,const ProceduralBedBirth& saved,bool outputMatches,bool sourceMatches) {
    if (!outputMatches || !sourceMatches || saved.sourceReadFlags!=3 || !saved.sourceInstancePresent ||
        !span.ctorValid || span.ctorCount!=1 || !before.read || !before.current ||
        !after.read || !after.current || !before.parentRead || !before.parentCurrent ||
        !before.insideMatches || !after.parentRead || !after.parentCurrent || !after.insideMatches ||
        before.generation!=after.generation || memcmp(before.hand,after.hand,sizeof(before.hand)) ||
        memcmp(before.parentHand,after.parentHand,sizeof(before.parentHand))) return;
    char beforeUid[80],afterUid[80],savedUid[80],layout[48],parentSid[48],parentUid[80],sid[48];
    char afterParentSid[48],afterParentUid[80];
    if (!sourceTextBytes(before.uid,beforeUid,sizeof(beforeUid)) ||
        !sourceTextBytes(after.uid,afterUid,sizeof(afterUid)) ||
        !sourceTextBytes(saved.sourceInstanceId,savedUid,sizeof(savedUid)) ||
        !sourceTextBytes(before.layout,layout,sizeof(layout)) ||
        !sourceTextBytes(before.parentSid,parentSid,sizeof(parentSid)) ||
        !sourceTextBytes(before.parentUid,parentUid,sizeof(parentUid)) ||
        !sourceTextBytes(after.parentSid,afterParentSid,sizeof(afterParentSid)) ||
        !sourceTextBytes(after.parentUid,afterParentUid,sizeof(afterParentUid)) ||
        strcmp(parentSid,afterParentSid) || strcmp(parentUid,afterParentUid) ||
        !sourceTextBytes(before.sid,sid,sizeof(sid)) ||
        !savedUid[0] || strcmp(afterUid,savedUid) || strcmp(span.uid,savedUid)) return;
    lockRecords();
    std::map<SourceIdentityHand,SourceIdentityTrace>::iterator it=sourceIdentities.find(SourceIdentityHand(span.hand));
    if (it!=sourceIdentities.end() && !it->second.invalid && generation==span.generation &&
        before.generation==generation && it->second.identity.generation==generation) {
        SourceIdentityTrace& value=it->second;
        ProceduralBedSourceIdentity& identity=value.identity;
        const bool previous=identity.savedAlias?strcmp(beforeUid,identity.savedUid)==0:
            !beforeUid[0] && before.base==identity.base && before.mod==identity.mod &&
            before.modified==identity.modified && strcmp(layout,identity.layoutUid)==0;
        if (identity.canonical && previous && strcmp(value.sid,sid)==0 &&
            strcmp(parentSid,identity.parentSid)==0 && strcmp(parentUid,identity.parentUid)==0) {
            if (strcmp(identity.savedUid,savedUid)!=0) {
                identity.savedReload=false; value.pendingSavedBirth=false;
            }
            strcpy(identity.savedUid,savedUid); identity.savedAlias=true;
        }
    }
    unlockRecords();
}
GameSaveState* __fastcall bedSerialiseHook(Building* bed,GameSaveState* output,
        GameDataContainer* container,GameData* collection,PosRotPair* offset) {
    if (!subsetTraceEnabled || !lockInitialized ||
        InterlockedCompareExchange(&subsetSaveSamples,0,0)>=128)
        return bedSerialiseOriginal(bed,output,container,collection,offset);
    BedSaveIdentity before;
    captureBedSaveIdentity(bed,&before);
    if (!before.selected) return bedSerialiseOriginal(bed,output,container,collection,offset);
    unsigned int sample=0;
    lockRecords();
    if (before.generation==generation && subsetSaveSamples<128)
        sample=(unsigned int)InterlockedIncrement(&subsetSaveSamples);
    unlockRecords();
    if (!sample) return bedSerialiseOriginal(bed,output,container,collection,offset);
    logBedSaveIdentity("entry",sample,before);
    SuppliedCollection supplied={};
    captureSuppliedCollection(collection,container,&supplied);
    SaveAliasSpan span={};
    span.previous=activeSaveAlias; span.generation=before.generation;
    memcpy(span.hand,before.hand,sizeof(span.hand));
    span.member=&bed->instanceID; span.output=output;
    span.source=container; span.collection=collection;
    sourceTextBytes(before.sid,span.sid,sizeof(span.sid));
    // A typed member-save span ties the nested constructor's InstanceID* to
    // this receiver's member. It conveys no collection/deletion authority.
    activeSaveAlias=&span;
    GameSaveState* returned=0;
    __try { returned=bedSerialiseOriginal(bed,output,container,collection,offset); }
    __finally { activeSaveAlias=span.previous; }
    BedSaveIdentity after;
    captureBedSaveIdentity(bed,&after);
    logBedSaveIdentity("return",sample,after);
    ProceduralBedBirth saved={};
    bool sourceMatches=false;
    void* savedInstancePointer=0;
    __try {
        if (returned==output && output) {
            captureSourceText(output->instanceID,saved.sourceInstanceId);
            saved.sourceStatePresent=true;
            saved.sourceInstancePresent=output->instance!=0;
            savedInstancePointer=output->instance;
            saved.sourceContainerPresent=output->dataSource!=0;
            sourceMatches=output->dataSource==container;
            saved.sourceReadFlags=1;
            if (output->dataSource) {
                captureSourceText(output->dataSource->name,saved.sourceName);
                saved.sourceReadFlags|=2;
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { saved.sourceReadFlags|=16; }
    rememberSavedAlias(span,before,after,saved,returned==output,sourceMatches);
    char line[3072];
    const int n=_snprintf(line,sizeof(line),
        "[procworld] SAVE_EDGE generation=%u generationAfter=%u sample=%u thread=%lu normalReturn=1 outputMatches=%d sourceMatches=%d collectionPresent=%d readFlags=%u state=%d instance=%d container=%d "
        "sourceNameLength=%llu sourceNameFlags=%u sourceNameCopied=%u sourceNameHex='%s' savedUidLength=%llu savedUidFlags=%u savedUidCopied=%u savedUidHex='%s' "
        "ownership=UNPROVEN globalLifetime=UNPROVEN safeMutation=UNPROVEN "
        "sourceStatePtr=%p sourceInstancePtr=%p suppliedCollectionPtr=%p suppliedCollectionReadFlags=%u suppliedCollectionType=%d suppliedCollectionSourceRelationFlags=%u suppliedCollectionSourceMatchesArg=%d "
        "suppliedCollectionSidLength=%llu suppliedCollectionSidFlags=%u suppliedCollectionSidCopied=%u suppliedCollectionSidHex='%s' "
        "collectionMembership=unsupported collectionSourceRelation=unproved saveContainerMatchesState=%d collectionProof=borrowed_argument_only",
        before.generation,after.generation,sample,(unsigned long)GetCurrentThreadId(),returned==output?1:0,
        sourceMatches?1:0,collection?1:0,
        saved.sourceReadFlags,saved.sourceStatePresent?1:0,saved.sourceInstancePresent?1:0,saved.sourceContainerPresent?1:0,
        saved.sourceName.length,saved.sourceName.flags,saved.sourceName.copied,saved.sourceName.hex,
        saved.sourceInstanceId.length,saved.sourceInstanceId.flags,saved.sourceInstanceId.copied,saved.sourceInstanceId.hex,
        output,savedInstancePointer,collection,supplied.readFlags,supplied.type,
        supplied.sourceRelationFlags,supplied.sourceMatches?1:0,
        supplied.sid.length,supplied.sid.flags,supplied.sid.copied,supplied.sid.hex,
        sourceMatches?1:0);
    if (n>=0 && (size_t)n<sizeof(line)) coop::logLine(line);
    else coop::logLine("[procworld] SAVE_EDGE_FORMAT_ERROR bounded row exceeded buffer");
    return returned;
}
struct SourceCallObservation {
    unsigned int entryFlags,returnFlags; // entry 1 source,2 base,4 collection,8 UID,16 refID,32 fault
                                    // return 1 state,2 state source,4 instance,8 state UID,
                                    // 16 ctor ID output or loaded base,32 fault
    void* stateInstance;
    bool sourceMatches,instanceMatches;
    SourceText sourceName,baseSid,refId,inputUid,returnUid,stateUid;
    SuppliedCollection supplied;
};
bool diagnosticBase(GameData* base) {
    __try { return base && diagnosticBedSubset(base->stringID); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool diagnosticLoadedInstance(GameData::ObjectInstance* instance) {
    __try { return instance && diagnosticBedSubset(instance->refID); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
unsigned int reserveSourceCall(volatile LONG* samples,unsigned int* epoch) {
    unsigned int sample=0;
    lockRecords();
    *epoch=generation;
    if (*samples<128) sample=(unsigned int)InterlockedIncrement(samples);
    unlockRecords();
    return sample;
}
bool sourceCallEpochCurrent(unsigned int epoch) {
    lockRecords(); const bool current=epoch==generation; unlockRecords();
    return current;
}
void captureCtorEntry(GameDataContainer* source,GameData* base,GameData* collection,
        InstanceID* id,SourceCallObservation* out) {
    captureSuppliedCollection(collection,source,&out->supplied);
    __try {
        if (source) { captureSourceText(source->name,out->sourceName); out->entryFlags|=1; }
        if (base) { captureSourceText(base->stringID,out->baseSid); out->entryFlags|=2; }
        if (collection) out->entryFlags|=4;
        if (id) { captureSourceText(id->uid,out->inputUid); out->entryFlags|=8; }
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->entryFlags|=32; }
}
void captureCtorReturn(GameSaveState* state,GameDataContainer* source,
        InstanceID* id,SourceCallObservation* out) {
    __try {
        if (state) {
            out->returnFlags|=1;
            out->sourceMatches=state->dataSource==source; out->returnFlags|=2;
            out->stateInstance=state->instance; out->returnFlags|=4;
            captureSourceText(state->instanceID,out->stateUid); out->returnFlags|=8;
        }
        if (id) { captureSourceText(id->uid,out->returnUid); out->returnFlags|=16; }
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->returnFlags|=32; }
}
void captureLoadEntry(GameDataContainer* source,GameData::ObjectInstance* instance,
        const std::string* id,SourceCallObservation* out) {
    __try {
        if (source) { captureSourceText(source->name,out->sourceName); out->entryFlags|=1; }
        if (instance) { captureSourceText(instance->refID,out->refId); out->entryFlags|=16; }
        if (id) { captureSourceText(*id,out->inputUid); out->entryFlags|=8; }
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->entryFlags|=32; }
}
void captureLoadReturn(GameSaveState* state,GameDataContainer* source,
        GameData::ObjectInstance* input,SourceCallObservation* out) {
    __try {
        if (!state) return;
        out->returnFlags|=1;
        out->sourceMatches=state->dataSource==source; out->returnFlags|=2;
        out->stateInstance=state->instance; out->instanceMatches=state->instance==input;
        out->returnFlags|=4;
        captureSourceText(state->instanceID,out->stateUid); out->returnFlags|=8;
        if (state->baseData) {
            captureSourceText(state->baseData->stringID,out->baseSid); out->returnFlags|=16;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->returnFlags|=32; }
}
#endif
// Native x64 member ABI: RCX=this, RDX=source, R8=base, R9=collection;
// remaining pointer/reference arguments occupy the stack. This constructor
// returns its receiver in RAX; it has no aggregate hidden result.
typedef GameSaveState* (__fastcall* SaveStateCtorFn)(GameSaveState*,GameDataContainer*,
        GameData*,GameData*,const PosRotPair*,PosRotPair*,InstanceID*);
SaveStateCtorFn saveStateCtorOriginal=0;
GameSaveState* __fastcall saveStateCtorHook(GameSaveState* self,GameDataContainer* source,
        GameData* base,GameData* collection,const PosRotPair* pos,PosRotPair* offset,InstanceID* id) {
    preserveNativeSaveIdentity(source,base,id);
#ifdef KENSHICOOP_HARNESS
    const void* caller=_ReturnAddress();
    SaveAliasSpan* span=activeSaveAlias;
    const bool owningMember=span && id==span->member;
    if (owningMember) { ++span->ctorCount; span->ctorValid=false; }
    if (!subsetTraceEnabled || !lockInitialized || !diagnosticBase(base) ||
        InterlockedCompareExchange(&subsetSaveCtorSamples,0,0)>=128)
        return saveStateCtorOriginal(self,source,base,collection,pos,offset,id);
    unsigned int epoch=0;
    const unsigned int sample=reserveSourceCall(&subsetSaveCtorSamples,&epoch);
    if (!sample) return saveStateCtorOriginal(self,source,base,collection,pos,offset,id);
    SourceCallObservation observed={};
    captureCtorEntry(source,base,collection,id,&observed);
    GameSaveState* result=saveStateCtorOriginal(self,source,base,collection,pos,offset,id);
    captureCtorReturn(self,source,id,&observed);
    if (!sourceCallEpochCurrent(epoch)) return result;
    if (owningMember) {
        char uid[80],stateUid[80],sid[48],collectionSid[48];
        span->ctorValid=epoch==span->generation && self==span->output && result==self &&
            source==span->source && collection==span->collection && observed.entryFlags==15 &&
            observed.returnFlags==31 && observed.sourceMatches && observed.stateInstance &&
            observed.supplied.readFlags==3 && observed.supplied.type==(int)INSTANCE_COLLECTION &&
            observed.supplied.sourceRelationFlags==1 && observed.supplied.sourceMatches &&
            sourceTextBytes(observed.supplied.sid,collectionSid,sizeof(collectionSid)) &&
            strcmp(collectionSid,"0-buildinglist")==0 &&
            sourceTextBytes(observed.baseSid,sid,sizeof(sid)) && strcmp(sid,span->sid)==0 &&
            sourceTextBytes(observed.returnUid,uid,sizeof(uid)) &&
            sourceTextBytes(observed.stateUid,stateUid,sizeof(stateUid)) &&
            uid[0] && strcmp(uid,stateUid)==0;
        if (span->ctorValid) strcpy(span->uid,uid);
    }
    char line[4096];
    const int n=_snprintf(line,sizeof(line),
        "[procworld] SAVE_SOURCE_CTOR generation=%u sample=%u thread=%lu caller=%p imageBase=%p receiver=%p result=%p resultMatches=%d sourceArg=%p baseArg=%p collectionArg=%p idArg=%p "
        "entryFlags=%u returnFlags=%u stateInstancePtr=%p stateSourceMatchesArg=%d suppliedCollectionReadFlags=%u suppliedCollectionType=%d suppliedCollectionSourceRelationFlags=%u suppliedCollectionSourceMatchesArg=%d "
        "sourceNameLength=%llu sourceNameFlags=%u sourceNameCopied=%u sourceNameHex='%s' baseSidLength=%llu baseSidFlags=%u baseSidCopied=%u baseSidHex='%s' "
        "suppliedCollectionSidLength=%llu suppliedCollectionSidFlags=%u suppliedCollectionSidCopied=%u suppliedCollectionSidHex='%s' "
        "entryUidLength=%llu entryUidFlags=%u entryUidCopied=%u entryUidHex='%s' returnUidLength=%llu returnUidFlags=%u returnUidCopied=%u returnUidHex='%s' "
        "stateUidLength=%llu stateUidFlags=%u stateUidCopied=%u stateUidHex='%s' collectionMembership=unsupported collectionProof=native_constructor_arguments_only",
        epoch,sample,(unsigned long)GetCurrentThreadId(),caller,GetModuleHandleW(0),
        self,result,result==self?1:0,source,base,collection,id,
        observed.entryFlags,observed.returnFlags,observed.stateInstance,observed.sourceMatches?1:0,
        observed.supplied.readFlags,observed.supplied.type,
        observed.supplied.sourceRelationFlags,observed.supplied.sourceMatches?1:0,
        observed.sourceName.length,observed.sourceName.flags,observed.sourceName.copied,observed.sourceName.hex,
        observed.baseSid.length,observed.baseSid.flags,observed.baseSid.copied,observed.baseSid.hex,
        observed.supplied.sid.length,observed.supplied.sid.flags,observed.supplied.sid.copied,observed.supplied.sid.hex,
        observed.inputUid.length,observed.inputUid.flags,observed.inputUid.copied,observed.inputUid.hex,
        observed.returnUid.length,observed.returnUid.flags,observed.returnUid.copied,observed.returnUid.hex,
        observed.stateUid.length,observed.stateUid.flags,observed.stateUid.copied,observed.stateUid.hex);
    if (n>=0 && (size_t)n<sizeof(line)) coop::logLine(line);
    else coop::logLine("[procworld] SAVE_SOURCE_CTOR_FORMAT_ERROR bounded row exceeded buffer");
    return result;
#else
    return saveStateCtorOriginal(self,source,base,collection,pos,offset,id);
#endif
}
#ifdef KENSHICOOP_HARNESS
// Native x64 member ABI: RCX=this, RDX=source, R8=borrowed instance,
// R9=borrowed UID string. The native method returns void.
typedef void (__fastcall* LoadSourceFn)(GameSaveState*,GameDataContainer*,
        GameData::ObjectInstance*,const std::string*);
LoadSourceFn loadSourceOriginal=0;
void __fastcall loadSourceHook(GameSaveState* self,GameDataContainer* source,
        GameData::ObjectInstance* instance,const std::string* id) {
    if (!subsetTraceEnabled || !lockInitialized || !diagnosticLoadedInstance(instance) ||
        InterlockedCompareExchange(&subsetLoadSourceSamples,0,0)>=128) {
        loadSourceOriginal(self,source,instance,id); return;
    }
    unsigned int epoch=0;
    const unsigned int sample=reserveSourceCall(&subsetLoadSourceSamples,&epoch);
    if (!sample) { loadSourceOriginal(self,source,instance,id); return; }
    SourceCallObservation observed={};
    captureLoadEntry(source,instance,id,&observed);
    loadSourceOriginal(self,source,instance,id);
    captureLoadReturn(self,source,instance,&observed);
    if (!sourceCallEpochCurrent(epoch)) return;
    char line[4096];
    const int n=_snprintf(line,sizeof(line),
        "[procworld] LOAD_SOURCE_CREATE generation=%u sample=%u thread=%lu receiver=%p sourceArg=%p instanceArg=%p uidArg=%p "
        "entryFlags=%u returnFlags=%u stateInstancePtr=%p stateInstanceMatchesArg=%d stateSourceMatchesArg=%d "
        "sourceNameLength=%llu sourceNameFlags=%u sourceNameCopied=%u sourceNameHex='%s' refIdLength=%llu refIdFlags=%u refIdCopied=%u refIdHex='%s' "
        "inputUidLength=%llu inputUidFlags=%u inputUidCopied=%u inputUidHex='%s' baseSidLength=%llu baseSidFlags=%u baseSidCopied=%u baseSidHex='%s' "
        "stateUidLength=%llu stateUidFlags=%u stateUidCopied=%u stateUidHex='%s' collectionMembership=unsupported collectionProof=no_loaded_owner_argument",
        epoch,sample,(unsigned long)GetCurrentThreadId(),self,source,instance,id,
        observed.entryFlags,observed.returnFlags,observed.stateInstance,
        observed.instanceMatches?1:0,observed.sourceMatches?1:0,
        observed.sourceName.length,observed.sourceName.flags,observed.sourceName.copied,observed.sourceName.hex,
        observed.refId.length,observed.refId.flags,observed.refId.copied,observed.refId.hex,
        observed.inputUid.length,observed.inputUid.flags,observed.inputUid.copied,observed.inputUid.hex,
        observed.baseSid.length,observed.baseSid.flags,observed.baseSid.copied,observed.baseSid.hex,
        observed.stateUid.length,observed.stateUid.flags,observed.stateUid.copied,observed.stateUid.hex);
    if (n>=0 && (size_t)n<sizeof(line)) coop::logLine(line);
    else coop::logLine("[procworld] LOAD_SOURCE_CREATE_FORMAT_ERROR bounded row exceeded buffer");
}
// This typed entry is reached from the native collection traversal at the
// guarded loadToReality callsite. It carries the current borrowed state and
// receiver, but not the traversal's R14 collection; do not reconstruct R14
// from an opaque frame or infer it from names.
struct LoaderAccess : RootObjectContainer {
    using RootObjectContainer::_NV_loadInstance;
    using RootObjectContainer::_NV_loadToReality;
};
typedef void (__fastcall* LoadInstanceFn)(RootObjectContainer*,GameSaveState*,bool,
    const Ogre::Vector3*,const Ogre::Quaternion*,FactoryCallbackInterface*,const Ogre::Vector3*);
LoadInstanceFn loadInstanceOriginal=0;
intptr_t loadRealityAddress=0;
#if defined(KENSHICOOP_NET_DIAG)
bool savedNestRestoreEnabled=false;
volatile LONG savedNestSourceSamples=0;
typedef void (__fastcall* LoadRealityFn)(RootObjectContainer*,bool,const Ogre::Vector3*,
    const Ogre::Quaternion*,FactoryCallbackInterface*,const std::string*,GameDataContainer*,
    RootObjectContainer::SpecificItemLoadFirst*);
LoadRealityFn loadRealityOriginal=0;
struct SavedNestSourceScope {
    RootObjectContainer* receiver; GameDataContainer* source; GameData* collection;
    unsigned int identityGeneration,thread; const char* reason;
    char sid[128];
};
struct SavedNestInstanceScope {
    SavedNestSourceScope* source;
    NativeSavedNestRestoreInput input;
    const char* reason;
};
__declspec(thread) SavedNestSourceScope* savedNestSourceScope=0;
__declspec(thread) SavedNestInstanceScope* savedNestInstanceScope=0;
const std::string savedNestIsNestKey("is nest"),savedNestFactionKey("faction");
const std::string savedNestHandKeys[5]={"handTYPE","handC","handCS","handI","handS"};
bool savedNestReject(const char** reason,const char* value) { *reason=value;return false; }
bool savedNestText(const std::string& value,char out[128]) {
    const size_t n=value.size();
    if (!n || n>=128 || memchr(value.data(),0,n)) return false;
    memcpy(out,value.data(),n);out[n]=0;return true;
}
bool savedNestSourceCurrent(SavedNestSourceScope* scope,const char** reason) {
    if (!scope || scope->reason) return savedNestReject(reason,scope?scope->reason:"source_scope_absent");
    if (scope!=savedNestSourceScope || scope->thread!=GetCurrentThreadId() ||
        !scope->identityGeneration || scope->identityGeneration!=groundItemIdentityGeneration())
        return savedNestReject(reason,"source_lifetime_changed");
    GameData* collection=scope->collection;
    if (!collection || collection->stringID.size()!=strlen(scope->sid))
        return savedNestReject(reason,"collection_identity_changed");
    const auto registered=scope->source->gamedataSID.find(collection->stringID);
    if (registered==scope->source->gamedataSID.end() || registered->second!=collection ||
        collection->stringID!=scope->sid || collection->sourceContainer!=scope->source ||
        collection->type!=GAMESTATE_TOWN_INSTANCE_LIST)
        return savedNestReject(reason,"collection_registration_changed");
    return true;
}
bool savedNestSourceEntry(SavedNestSourceScope* scope,RootObjectContainer* receiver,bool skip,
        const Ogre::Vector3* moved,const Ogre::Quaternion* rotation,FactoryCallbackInterface* callback,
        const std::string* sid,GameDataContainer* source,RootObjectContainer::SpecificItemLoadFirst* skipper,
        const void* caller,const char** reason) {
    if (!savedNestRestoreEnabled) return savedNestReject(reason,"restore_disabled");
    const ULONG_PTR base=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
    if (caller!=reinterpret_cast<const void*>(base+0x93431b))
        return savedNestReject(reason,"outer_caller_not_saved_world_init");
    if (!receiver || receiver->selfType!=DataObjectContainer::TYPE_TOWNLIST || skip ||
        !source || callback || skipper) return savedNestReject(reason,"outer_receiver_or_mode");
    if (!moved || moved->x!=0 || moved->y!=0 || moved->z!=0 || !rotation ||
        rotation->w!=1 || rotation->x!=0 || rotation->y!=0 || rotation->z!=0)
        return savedNestReject(reason,"outer_nonidentity_transform");
    if (!sid || !savedNestText(*sid,scope->sid)) return savedNestReject(reason,"collection_sid_unreadable_or_long");
    const auto registered=source->gamedataSID.find(*sid);
    if (registered==source->gamedataSID.end() || !registered->second)
        return savedNestReject(reason,"collection_sid_unregistered");
    GameData* collection=registered->second;
    if (collection->type!=GAMESTATE_TOWN_INSTANCE_LIST || collection->stringID!=*sid ||
        collection->sourceContainer!=source) return savedNestReject(reason,"collection_category_or_source");
    scope->receiver=receiver;scope->source=source;scope->collection=collection;
    scope->identityGeneration=groundItemIdentityGeneration();scope->thread=GetCurrentThreadId();
    if (!scope->identityGeneration) return savedNestReject(reason,"identity_generation_zero");
    return true;
}
void savedNestSourceEntryGuarded(SavedNestSourceScope* scope,RootObjectContainer* receiver,bool skip,
        const Ogre::Vector3* moved,const Ogre::Quaternion* rotation,FactoryCallbackInterface* callback,
        const std::string* sid,GameDataContainer* source,RootObjectContainer::SpecificItemLoadFirst* skipper,
        const void* caller) {
    __try { savedNestSourceEntry(scope,receiver,skip,moved,rotation,callback,sid,source,skipper,caller,&scope->reason); }
    __except(EXCEPTION_EXECUTE_HANDLER) { scope->reason="outer_source_read_fault"; }
}
void savedNestSourceLog(const char* phase,const char* reason,const NativeSavedNestRestoreInput* input) {
    if (!savedNestRestoreEnabled || InterlockedIncrement(&savedNestSourceSamples)>128) return;
    char line[768];_snprintf(line,sizeof(line)-1,
        "[environment-native] NEST-RESTORE-SOURCE phase=%s accepted=%d reason=%s thread=%lu generation=%u collection='%s' instance='%s' state='%s'",
        phase,reason?0:1,reason?reason:"accepted",GetCurrentThreadId(),input?input->identityGeneration:0,
        input?input->collectionSID:"",input?input->instanceID:"",input?input->stateSID:"");
    line[sizeof(line)-1]=0;coop::logLine(line);
}
void __fastcall loadRealityHook(RootObjectContainer* receiver,bool skip,const Ogre::Vector3* moved,
        const Ogre::Quaternion* rotation,FactoryCallbackInterface* callback,const std::string* sid,
        GameDataContainer* source,RootObjectContainer::SpecificItemLoadFirst* skipper) {
    SavedNestSourceScope frame={};SavedNestSourceScope* previous=savedNestSourceScope;
    SavedNestInstanceScope* previousInstance=savedNestInstanceScope;
    savedNestSourceEntryGuarded(&frame,receiver,skip,moved,rotation,callback,sid,source,skipper,_ReturnAddress());
    savedNestSourceScope=&frame;savedNestInstanceScope=0;
    savedNestSourceLog("outer",frame.reason,0);
    __try { loadRealityOriginal(receiver,skip,moved,rotation,callback,sid,source,skipper); }
    __finally { savedNestSourceScope=previous;savedNestInstanceScope=previousInstance; }
}
Faction* savedNestFaction(const std::string& sid,const char** reason) {
    if (!::ou || !::ou->factionMgr) { savedNestReject(reason,"native_faction_manager_unknown");return 0; }
    Faction* faction=factionBySidGuarded(::ou,&sid);
    if (!faction) { savedNestReject(reason,"native_saved_faction_unknown");return 0; }
    if (faction->isPlayer) { savedNestReject(reason,"native_saved_faction_player");return 0; }
    GameData* data=faction->getData();
    if (!data || data->type!=FACTION || data->stringID!=sid || data->sourceContainer!=&::ou->gamedata) {
        savedNestReject(reason,"native_saved_faction_fallback_or_source");return 0;
    }
    const auto registered=::ou->gamedata.gamedataSID.find(sid);
    if (registered==::ou->gamedata.gamedataSID.end() || registered->second!=data) {
        savedNestReject(reason,"native_saved_faction_unregistered");return 0;
    }
    return faction;
}
bool savedNestInstanceEntry(SavedNestInstanceScope* frame,RootObjectContainer* receiver,GameSaveState* state,
        bool skip,const Ogre::Vector3* pos,const Ogre::Quaternion* rot,FactoryCallbackInterface* callback,
        const Ogre::Vector3* moved,const void* caller,const char** reason) {
    SavedNestSourceScope* source=savedNestSourceScope;
    if (!savedNestSourceCurrent(source,reason)) return false;
    if (caller!=reinterpret_cast<const void*>(loadRealityAddress+0x40e))
        return savedNestReject(reason,"instance_caller_not_native_traversal");
    if (receiver!=source->receiver || skip || callback || !state || state->firstTime ||
        state->dataSource!=source->source || !state->instance || !state->baseData)
        return savedNestReject(reason,"instance_receiver_state_or_mode");
    if (!moved || moved->x!=0 || moved->y!=0 || moved->z!=0)
        return savedNestReject(reason,"instance_position_offset");
    if (!savedNestText(state->instanceID,frame->input.instanceID))
        return savedNestReject(reason,"instance_identity_unreadable_or_long");
    const auto slot=source->collection->instances.find(state->instanceID);
    if (slot==source->collection->instances.end() || &slot->second!=state->instance)
        return savedNestReject(reason,"instance_not_exact_collection_slot");
    GameData::ObjectInstance* instance=state->instance;GameData* recipe=state->baseData;
    if (!savedNestText(recipe->stringID,frame->input.recipeSID) ||
        instance->refID.size()!=recipe->stringID.size())
        return savedNestReject(reason,"instance_recipe_identity_unreadable_or_long");
    if (recipe->type!=TOWN || instance->refID!=recipe->stringID)
        return savedNestReject(reason,"instance_recipe_ref");
    if (!pos || !rot || memcmp(pos,&instance->pos,12) || memcmp(pos,&state->pos,12) ||
        memcmp(rot,&instance->rot,16) || memcmp(rot,&state->rot,16) ||
        !_finite(pos->x) || !_finite(pos->y) || !_finite(pos->z))
        return savedNestReject(reason,"instance_pose_not_serialized");
    if (state->states.size()!=1 || instance->stateIDs.size()!=1)
        return savedNestReject(reason,"instance_additional_or_missing_state");
    const auto attached=state->states.find(GAMESTATE_TOWN);
    if (attached==state->states.end() || !attached->second)
        return savedNestReject(reason,"instance_state_not_town94");
    GameData* selected=attached->second;
    if (!savedNestText(instance->stateIDs[0],frame->input.stateSID) ||
        selected->stringID.size()!=instance->stateIDs[0].size())
        return savedNestReject(reason,"linked_state_identity_unreadable_or_long");
    const auto registered=source->source->gamedataSID.find(instance->stateIDs[0]);
    if (registered==source->source->gamedataSID.end() || registered->second!=selected ||
        selected->stringID!=instance->stateIDs[0] || selected->sourceContainer!=source->source ||
        selected->type!=GAMESTATE_TOWN)
        return savedNestReject(reason,"state_not_exact_linked_source_record");
    const auto isNest=selected->bdata.find(savedNestIsNestKey);
    if (isNest==selected->bdata.end() || !isNest->second)
        return savedNestReject(reason,"state_is_nest_not_explicit");
    const auto faction=selected->sdata.find(savedNestFactionKey);
    if (faction==selected->sdata.end() || faction->second.empty() || faction->second.size()>=128)
        return savedNestReject(reason,"saved_faction_unknown");
    if (!savedNestFaction(faction->second,reason)) return false;
    NativeSavedNestRestoreInput& out=frame->input;
    for (unsigned int i=0;i<5;++i) {
        const auto word=selected->idata.find(savedNestHandKeys[i]);
        if (word==selected->idata.end()) return savedNestReject(reason,"saved_hand_incomplete");
        out.savedHand[i]=(unsigned int)word->second;
    }
    if (out.savedHand[0]!=(unsigned int)NEST) return savedNestReject(reason,"saved_hand_not_nest85");
    if (!savedNestText(source->collection->stringID,out.collectionSID) ||
        !savedNestText(state->instanceID,out.instanceID) || !savedNestText(recipe->stringID,out.recipeSID) ||
        !savedNestText(selected->stringID,out.stateSID))
        return savedNestReject(reason,"instance_identity_unreadable_or_long");
    out.source=source->source;out.collection=source->collection;out.instance=instance;out.state=state;
    out.receiver=receiver;out.recipe=recipe;out.identityGeneration=source->identityGeneration;
    out.thread=source->thread;memcpy(out.position,pos,12);frame->source=source;
    return true;
}
void savedNestInstanceEntryGuarded(SavedNestInstanceScope* frame,RootObjectContainer* receiver,GameSaveState* state,
        bool skip,const Ogre::Vector3* pos,const Ogre::Quaternion* rot,FactoryCallbackInterface* callback,
        const Ogre::Vector3* moved,const void* caller) {
    __try { savedNestInstanceEntry(frame,receiver,state,skip,pos,rot,callback,moved,caller,&frame->reason); }
    __except(EXCEPTION_EXECUTE_HANDLER) { frame->reason="instance_source_read_fault"; }
}
bool savedNestWorkInput(void* opaque,NativeSavedNestRestoreInput* out,const char** reason) {
    SavedNestInstanceScope* frame=savedNestInstanceScope;
    if (!savedNestRestoreEnabled) return savedNestReject(reason,"restore_disabled");
    if (!frame || frame->reason) return savedNestReject(reason,frame?frame->reason:"instance_scope_absent");
    if (!savedNestSourceCurrent(frame->source,reason)) return false;
    RootObjectFactory::CreatelistItem* work=static_cast<RootObjectFactory::CreatelistItem*>(opaque);
    const NativeSavedNestRestoreInput& input=frame->input;
    if (!work || work->saveState!=input.state || work->container!=input.receiver ||
        work->data!=input.recipe || work->callbackObject || work->homeBuilding ||
        memcmp(&work->position,input.position,12))
        return savedNestReject(reason,"original_work_state_container_pose_or_parent");
    SavedNestInstanceScope current={};
    GameSaveState* state=work->saveState;
    if (!savedNestInstanceEntry(&current,work->container,state,false,&work->position,&work->rotation,
        work->callbackObject,&Ogre::Vector3::ZERO,reinterpret_cast<const void*>(loadRealityAddress+0x40e),reason))
        return false;
    if (memcmp(&current.input,&input,sizeof(input))) return savedNestReject(reason,"saved_input_changed");
    // loadInstance may pass no explicit owner. Resolve the serialized faction
    // through the existing typed native lookup and reject its nofac fallback.
    const auto selected=state->states.find(GAMESTATE_TOWN);
    const auto faction=selected->second->sdata.find(savedNestFactionKey);
    Faction* owner=savedNestFaction(faction->second,reason);
    if (!owner) return false;
    if (work->faction && work->faction!=owner)
        return savedNestReject(reason,"original_work_faction_not_saved_faction");
    *out=input;return true;
}
#endif
struct LoaderObservation {
    unsigned int readFlags; // 1 receiver, 2 state, 4 source, 8 instance, 16 base, 32 fault
    int groupType;
    bool objectDatasMatchesSource;
    void* source; void* instance; void* objectDatas;
    SourceText dataFile,sourceName,stateUid,baseSid,refId;
    ProceduralLoaderRegionRead region;
};
bool diagnosticLoaderState(GameSaveState* state) {
    __try { return state && (diagnosticBase(state->baseData) ||
                            diagnosticLoadedInstance(state->instance)); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void captureLoaderEntry(RootObjectContainer* receiver,GameSaveState* state,LoaderObservation* out) {
    out->groupType=-1;
    __try {
        if (receiver) {
            out->groupType=(int)receiver->selfType;
            out->objectDatas=receiver->objectDatas;
            captureSourceText(receiver->datasFile,out->dataFile);
            out->readFlags|=1;
        }
        if (state) {
            out->source=state->dataSource;
            out->instance=state->instance;
            captureSourceText(state->instanceID,out->stateUid);
            out->readFlags|=2;
            if (receiver) out->objectDatasMatchesSource=receiver->objectDatas==state->dataSource;
            if (state->dataSource) {
                captureSourceText(state->dataSource->name,out->sourceName);
                out->readFlags|=4;
            }
            if (state->instance) {
                captureSourceText(state->instance->refID,out->refId);
                out->readFlags|=8;
            }
            if (state->baseData) {
                captureSourceText(state->baseData->stringID,out->baseSid);
                out->readFlags|=16;
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->readFlags|=32; }
    captureProceduralLoaderRegion(receiver,&out->region);
}
void loadInstanceObserved(RootObjectContainer* receiver,GameSaveState* state,bool skip,
        const Ogre::Vector3* pos,const Ogre::Quaternion* rot,
        FactoryCallbackInterface* callback,const Ogre::Vector3* moved,const void* caller) {
    if (!subsetTraceEnabled || !lockInitialized ||
        caller!=reinterpret_cast<const void*>(loadRealityAddress+0x40e) ||
        InterlockedCompareExchange(&subsetLoadInstanceSamples,0,0)>=128 ||
        !diagnosticLoaderState(state)) {
        loadInstanceOriginal(receiver,state,skip,pos,rot,callback,moved); return;
    }
    unsigned int epoch=0;
    const unsigned int sample=reserveSourceCall(&subsetLoadInstanceSamples,&epoch);
    if (!sample) { loadInstanceOriginal(receiver,state,skip,pos,rot,callback,moved); return; }
    LoaderObservation observed={};
    captureLoaderEntry(receiver,state,&observed);
    // Native behavior runs exactly once, outside observer locks and SEH.
    loadInstanceOriginal(receiver,state,skip,pos,rot,callback,moved);
    if (!sourceCallEpochCurrent(epoch)) return;
    char line[4096];
    const int n=_snprintf(line,sizeof(line),
        "[procworld] LOAD_INSTANCE_SOURCE generation=%u sample=%u thread=%lu caller=%p receiver=%p state=%p source=%p instance=%p objectDatas=%p "
        "readFlags=%u groupType=%d objectDatasMatchesSource=%d "
        "dataFileLength=%llu dataFileFlags=%u dataFileCopied=%u dataFileHex='%s' "
        "sourceNameLength=%llu sourceNameFlags=%u sourceNameCopied=%u sourceNameHex='%s' "
        "stateUidLength=%llu stateUidFlags=%u stateUidCopied=%u stateUidHex='%s' "
        "baseSidLength=%llu baseSidFlags=%u baseSidCopied=%u baseSidHex='%s' "
        "refIdLength=%llu refIdFlags=%u refIdCopied=%u refIdHex='%s' "
        "collectionSid=unavailable collectionMembership=unavailable zoneRegionFlags=%u zoneRegion=%d,%d "
        "zoneProof=borrowed_backlink_only activeRegistryMembership=unproved "
        "sourceProof=typed_state_and_receiver_only pointerLifetime=invocation_only",
        epoch,sample,(unsigned long)GetCurrentThreadId(),caller,receiver,state,
        observed.source,observed.instance,observed.objectDatas,
        observed.readFlags,observed.groupType,observed.objectDatasMatchesSource?1:0,
        observed.dataFile.length,observed.dataFile.flags,observed.dataFile.copied,observed.dataFile.hex,
        observed.sourceName.length,observed.sourceName.flags,observed.sourceName.copied,observed.sourceName.hex,
        observed.stateUid.length,observed.stateUid.flags,observed.stateUid.copied,observed.stateUid.hex,
        observed.baseSid.length,observed.baseSid.flags,observed.baseSid.copied,observed.baseSid.hex,
        observed.refId.length,observed.refId.flags,observed.refId.copied,observed.refId.hex,
        observed.region.flags,observed.region.x,observed.region.z);
    if (n>=0 && (size_t)n<sizeof(line)) coop::logLine(line);
    else coop::logLine("[procworld] LOAD_INSTANCE_SOURCE_FORMAT_ERROR bounded row exceeded buffer");
}
void __fastcall loadInstanceHook(RootObjectContainer* receiver,GameSaveState* state,bool skip,
        const Ogre::Vector3* pos,const Ogre::Quaternion* rot,
        FactoryCallbackInterface* callback,const Ogre::Vector3* moved) {
    const void* caller=_ReturnAddress();
#if defined(KENSHICOOP_NET_DIAG)
    SavedNestInstanceScope frame={};SavedNestInstanceScope* previous=savedNestInstanceScope;
    savedNestInstanceEntryGuarded(&frame,receiver,state,skip,pos,rot,callback,moved,caller);
    savedNestInstanceScope=&frame;
    savedNestSourceLog("instance",frame.reason,&frame.input);
    __try { loadInstanceObserved(receiver,state,skip,pos,rot,callback,moved,caller); }
    __finally { savedNestInstanceScope=previous; }
#else
    loadInstanceObserved(receiver,state,skip,pos,rot,callback,moved,caller);
#endif
}
// Observe public typed arguments without casting opaque Layout pointers.
// The default observer is invocation-only. Explicit Harness replay borrows a
// typed receiver only inside the supported enclosing population call below.
CreateObjFn typedFactoryOriginal=0;
volatile LONG typedFactorySamples=0;
bool captureTypedFactoryResultHand(const RootObjectBase* result,unsigned int out[5]) {
    __try {
        if (!result) return false;
        copyHand(result->handle,out);
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
struct TypedFactoryRegistryObservation {
    unsigned int readFlags,count,capacity,countAfter,matches;
    bool sampled,dataMatches,furnitureMatches;
};
void captureTypedFactoryRegistry(RootObjectContainer* container,RootObjectBase* result,
        GameData* data,const unsigned int handWords[5],TypedFactoryRegistryObservation* out) {
    out->sampled=true;
    __try {
        if (!container || !result ||
            container->selfType!=DataObjectContainer::TYPE_BUILDING_INTERIOR) return;
        out->readFlags|=1;
        out->dataMatches=result->data==data;
        if (!out->dataMatches || handWords[0]!=(unsigned int)BUILDING) return;
        // The exact factory dispatch and native BUILDING handle identify this
        // result. Compare the opaque furniture pointer; never cast through it.
        const Building* bed=static_cast<const Building*>(result);
        out->furnitureMatches=static_cast<const void*>(bed->isFurnitureOf)==container;
        out->readFlags|=2;
        RootObject** const entries=container->things.stuff;
        out->count=container->things.count;
        out->capacity=container->things.maxSize;
        if (out->count>4096 || out->count>out->capacity || (out->count && !entries)) return;
        out->readFlags|=4;
        for (unsigned int i=0;i<out->count;++i)
            if (entries[i]==result) ++out->matches;
        out->countAfter=container->things.count;
        if (out->countAfter==out->count && container->things.maxSize==out->capacity &&
            container->things.stuff==entries) out->readFlags|=8;
        // A stable borrowed vector observation is not an exclusion lease,
        // source-slot ownership, or permission for later native mutation.
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->readFlags|=16; }
}
// A controlled Harness source-recipe smoke, bounded by the enclosing supported
// populateBuilding call. Nothing here grants the production mutation guard.
struct TypedSourceReplayRecord {
    GameData::ObjectInstance instance;
    GameSaveState state;
    RootObjectFactory* factory;
    GameData* data;
    RootObjectContainer* container;
    RootObjectBase* original;
    Ogre::Vector3 position;
    Ogre::Quaternion rotation;
    Faction* owner;
    Building* home;
    float age;
    bool activeLevel,invisible;
    unsigned int epoch,sample,hand[5];
    LoaderObservation input;
    TypedSourceReplayRecord(GameSaveState* source):instance(*source->instance),state(*source) {
        state.instance=&instance;
    }
};
struct TypedSourceReplayPopulation {
    GameWorld* world;
    RootObjectFactory* factory;
    Building* parent;
    unsigned int epoch;
    TypedSourceReplayRecord* record;
};
__declspec(thread) TypedSourceReplayPopulation* typedSourceReplayPopulation=0;
bool typedSourceReplayEnabled=false;
DWORD typedSourceReplayThread=0;
volatile LONG typedSourceReplayAttempted=0;
volatile LONG typedSourceReplayAdmissionSamples=0;
volatile LONG typedSourceMapAttempted=0; // Process-wide; never reset on a world change.
char typedSourceReplayName[81]={0},typedSourceReplayUid[81]={0},typedSourceReplaySid[48]={0};
float typedSourceReplayX=0,typedSourceReplayZ=0;
bool replayEnvironment(const char* key,char* value,DWORD capacity) {
    const DWORD count=GetEnvironmentVariableA(key,value,capacity);
    return count && count<capacity;
}
void configureTypedSourceReplay() {
    char enabled[4]={0},position[96]={0},tail=0;
    typedSourceReplayThread=GetCurrentThreadId();
    typedSourceReplayEnabled=GetEnvironmentVariableA("KENSHICOOP_PROC_SOURCE_REPLAY",enabled,sizeof(enabled))==1 &&
        enabled[0]=='1' &&
        replayEnvironment("KENSHICOOP_PROC_REPLAY_SOURCE",typedSourceReplayName,sizeof(typedSourceReplayName)) &&
        replayEnvironment("KENSHICOOP_PROC_REPLAY_UID",typedSourceReplayUid,sizeof(typedSourceReplayUid)) &&
        replayEnvironment("KENSHICOOP_PROC_REPLAY_SID",typedSourceReplaySid,sizeof(typedSourceReplaySid)) &&
        replayEnvironment("KENSHICOOP_PROC_REPLAY_POS",position,sizeof(position)) &&
        sscanf(position,"%f,%f%c",&typedSourceReplayX,&typedSourceReplayZ,&tail)==2 &&
        _finite(typedSourceReplayX) && _finite(typedSourceReplayZ);
    ProceduralBedBirth::SourceText name={},uid={},sid={};
    captureSourceText(std::string(typedSourceReplayName),name);
    captureSourceText(std::string(typedSourceReplayUid),uid);
    captureSourceText(std::string(typedSourceReplaySid),sid);
    char line[1536];
    _snprintf(line,sizeof(line)-1,
        "[procworld] TYPED_SOURCE_REPLAY_CONFIG enabled=%d initThread=%lu sourceNameHex='%s' stateUidHex='%s' baseSidHex='%s' "
        "targetX=%.9g targetZ=%.9g mode=controlled_fresh_source_replacement pointerLifetime=parent_population_invocation",
        typedSourceReplayEnabled?1:0,(unsigned long)typedSourceReplayThread,name.hex,uid.hex,sid.hex,
        typedSourceReplayX,typedSourceReplayZ);
    line[sizeof(line)-1]=0; coop::logLine(line);
}
bool replaySourceTextMatches(const SourceText& text,const char* expected) {
    const size_t length=strlen(expected);
    if (text.flags!=3 || text.length!=length || text.copied!=length) return false;
    static const char hex[]="0123456789abcdef";
    for (size_t i=0;i<length;++i) {
        const unsigned char byte=(unsigned char)expected[i];
        if (text.hex[i*2]!=hex[byte>>4] || text.hex[i*2+1]!=hex[byte&15]) return false;
    }
    return true;
}
enum { SOURCE_MAP_COLLECTION_LIMIT=262144, SOURCE_MAP_INSTANCE_LIMIT=1048576 };
struct TypedSourceMapObservation {
    const char* status;
    unsigned int readFlags; // 1 exact input, 2 count before, 4 traversal end, 8 stable counts, 16 fault
    unsigned int collectionsVisited,instancesVisited,pointerMatches,exactMatches;
    unsigned long long collectionCount,collectionCountAfter,declaredInstances,lastCollectionInstances;
    GameDataContainer* source;
    GameData::ObjectInstance* instance;
    const GameData* collection;
    const GameData::ObjectInstance* slot;
    GameDataContainer* collectionSource;
    bool sourceMatches,uidMatches,refMatches,inputStable;
    SourceText collectionSid,slotUid,slotRef;
};
// Iterator destruction stays outside the v100 SEH wrapper, as in the existing
// group observer. Cardinality checks are observations, not an exclusion lease.
void scanTypedSourceMap(GameSaveState* state,const LoaderObservation& input,
        TypedSourceMapObservation* out) {
    out->status="input_changed";
    out->source=state->dataSource; out->instance=state->instance;
    if (!out->source || !out->instance || out->source!=input.source || out->instance!=input.instance ||
        out->source->name!=typedSourceReplayName || state->instanceID!=typedSourceReplayUid ||
        out->instance->refID!=typedSourceReplaySid) return;
    out->readFlags|=1;
    const auto& entries=out->source->mainList;
    out->collectionCount=entries.size(); out->readFlags|=2;
    for (auto collectionIt=entries.begin();collectionIt!=entries.end();++collectionIt) {
        if (out->collectionsVisited==SOURCE_MAP_COLLECTION_LIMIT) {
            out->status="collection_bound"; return;
        }
        ++out->collectionsVisited;
        const GameData* collection=*collectionIt;
        if (!collection) { out->status="null_collection"; return; }
        const auto& instances=collection->instances;
        const unsigned long long count=instances.size();
        out->lastCollectionInstances=count;
        if (count>SOURCE_MAP_INSTANCE_LIMIT-out->instancesVisited) {
            out->status="instance_bound"; return;
        }
        out->declaredInstances+=count;
        const unsigned int before=out->instancesVisited;
        for (auto it=instances.begin();it!=instances.end();++it) {
            if (out->instancesVisited==SOURCE_MAP_INSTANCE_LIMIT) {
                out->status="instance_bound"; return;
            }
            ++out->instancesVisited;
            if (&it->second!=out->instance) continue;
            ++out->pointerMatches;
            const bool sourceMatches=collection->sourceContainer==out->source;
            const bool uidMatches=it->first==state->instanceID;
            const bool refMatches=it->second.refID==typedSourceReplaySid;
            if (sourceMatches && uidMatches && refMatches) ++out->exactMatches;
            if (out->pointerMatches==1) {
                out->collection=collection; out->slot=&it->second;
                out->collectionSource=collection->sourceContainer;
                out->sourceMatches=sourceMatches; out->uidMatches=uidMatches; out->refMatches=refMatches;
                captureSourceText(collection->stringID,out->collectionSid);
                captureSourceText(it->first,out->slotUid);
                captureSourceText(it->second.refID,out->slotRef);
                if (out->collectionSid.flags!=3 || out->slotUid.flags!=3 || out->slotRef.flags!=3) {
                    out->status="match_text_incomplete"; return;
                }
            }
        }
        if (instances.size()!=count || out->instancesVisited-before!=count) {
            out->status="instance_count_changed"; return;
        }
    }
    out->readFlags|=4;
    out->collectionCountAfter=entries.size();
    if (out->collectionCountAfter!=out->collectionCount ||
        out->collectionsVisited!=out->collectionCount) {
        out->status="collection_count_changed"; return;
    }
    out->inputStable=state->dataSource==out->source && state->instance==out->instance &&
        out->source->name==typedSourceReplayName && state->instanceID==typedSourceReplayUid &&
        out->instance->refID==typedSourceReplaySid;
    if (!out->inputStable) { out->status="input_changed"; return; }
    out->readFlags|=8;
    out->status=!out->pointerMatches?"no_slot_match":out->pointerMatches!=1?"multiple_slot_matches":
        out->exactMatches!=1?"slot_relation_mismatch":"observed_unique_slot";
}
void observeTypedSourceMap(const TypedSourceReplayPopulation* frame,RootObjectFactory* factory,
        GameSaveState* state,unsigned int epoch,unsigned int sample,const LoaderObservation& input) {
    if (!frame || frame!=typedSourceReplayPopulation || !frame->world || frame->world!=ou ||
        frame->factory!=factory || frame->world->theFactory!=factory || frame->epoch!=epoch ||
        GetCurrentThreadId()!=typedSourceReplayThread || !sourceCallEpochCurrent(epoch) ||
        !replaySourceTextMatches(input.refId,typedSourceReplaySid) ||
        InterlockedCompareExchange(&typedSourceMapAttempted,1,0)) return;
    TypedSourceMapObservation observed={};
    __try { scanTypedSourceMap(state,input,&observed); }
    __except(EXCEPTION_EXECUTE_HANDLER) { observed.readFlags|=16; observed.status="read_fault"; }
    const bool contextCurrent=frame==typedSourceReplayPopulation && frame->world==ou &&
        frame->factory==factory && frame->world->theFactory==factory && frame->epoch==epoch &&
        GetCurrentThreadId()==typedSourceReplayThread && sourceCallEpochCurrent(epoch);
    if (!contextCurrent) observed.status="context_changed";
    const bool complete=contextCurrent && observed.readFlags==15 && observed.inputStable;
    const bool unique=complete && observed.pointerMatches==1 && observed.exactMatches==1;
    char line[4096];
    const int n=_snprintf(line,sizeof(line),
        "[procworld] TYPED_SOURCE_MAP generation=%u originalFactorySample=%u thread=%lu status=%s readFlags=%u "
        "contextCurrent=%d complete=%d uniqueSlotObserved=%d source=%p instance=%p "
        "collectionLimit=%u instanceLimit=%u collectionCount=%llu collectionCountAfter=%llu collectionsVisited=%u "
        "declaredInstances=%llu lastCollectionInstances=%llu instancesVisited=%u pointerMatches=%u exactMatches=%u "
        "collection=%p collectionSource=%p slot=%p sourceMatches=%d uidMatches=%d refMatches=%d inputStable=%d "
        "sourceNameHex='%s' originalUidHex='%s' originalRefIdHex='%s' "
        "collectionSidLength=%llu collectionSidFlags=%u collectionSidCopied=%u collectionSidHex='%s' "
        "slotUidLength=%llu slotUidFlags=%u slotUidCopied=%u slotUidHex='%s' "
        "slotRefLength=%llu slotRefFlags=%u slotRefCopied=%u slotRefHex='%s' "
        "registry=source_mainList observerOnly=1 pointerLifetime=invocation_only "
        "parentOwnership=UNPROVEN globalLifetime=UNPROVEN exclusivity=UNPROVEN safeMutation=UNPROVEN replayAdmission=unchanged",
        epoch,sample,(unsigned long)GetCurrentThreadId(),observed.status,observed.readFlags,
        contextCurrent?1:0,complete?1:0,unique?1:0,observed.source,observed.instance,
        (unsigned int)SOURCE_MAP_COLLECTION_LIMIT,(unsigned int)SOURCE_MAP_INSTANCE_LIMIT,
        observed.collectionCount,observed.collectionCountAfter,observed.collectionsVisited,
        observed.declaredInstances,observed.lastCollectionInstances,observed.instancesVisited,
        observed.pointerMatches,observed.exactMatches,observed.collection,observed.collectionSource,observed.slot,
        observed.sourceMatches?1:0,observed.uidMatches?1:0,observed.refMatches?1:0,observed.inputStable?1:0,
        input.sourceName.hex,input.stateUid.hex,input.refId.hex,
        observed.collectionSid.length,observed.collectionSid.flags,observed.collectionSid.copied,observed.collectionSid.hex,
        observed.slotUid.length,observed.slotUid.flags,observed.slotUid.copied,observed.slotUid.hex,
        observed.slotRef.length,observed.slotRef.flags,observed.slotRef.copied,observed.slotRef.hex);
    if (n>=0 && (size_t)n<sizeof(line)) coop::logLine(line);
    else coop::logLine("[procworld] TYPED_SOURCE_MAP_FORMAT_ERROR bounded row exceeded buffer");
}
void logTypedSourceReplayAdmission(const char* reason,unsigned int epoch,unsigned int sample,
        const TypedSourceReplayPopulation* frame,RootObjectFactory* factory,
        FactoryCallbackInterface* callback,GameSaveState* state,RootObjectBase* result,
        const unsigned int h[5],const LoaderObservation& input,
        const TypedFactoryRegistryObservation& registry,const Ogre::Vector3* actual) {
    char line[2048];
    const int n=_snprintf(line,sizeof(line),
        "[procworld] TYPED_SOURCE_REPLAY_ADMISSION generation=%u originalFactorySample=%u thread=%lu initThread=%lu "
        "reason=%s framePresent=%d frameRecordPresent=%d frameEpoch=%u frameWorld=%p currentWorld=%p "
        "frameFactory=%p factory=%p parent=%p attempted=%ld callback=%p state=%p result=%p hand=%u.%u.%u.%u.%u "
        "readFlags=%u groupType=%d registryReadFlags=%u registryMatches=%u registryDataMatches=%d registryFurnitureMatches=%d "
        "positionRead=%d actualX=%.9g actualZ=%.9g targetX=%.9g targetZ=%.9g "
        "sourceNameHex='%s' stateUidHex='%s' baseSidHex='%s' "
        "checks=ordered_short_circuit observerOnly=1 pointerLifetime=invocation_only safeMutation=UNPROVEN",
        epoch,sample,(unsigned long)GetCurrentThreadId(),(unsigned long)typedSourceReplayThread,
        reason,frame?1:0,frame && frame->record?1:0,frame?frame->epoch:0,frame?frame->world:0,ou,
        frame?frame->factory:0,factory,frame?frame->parent:0,
        InterlockedCompareExchange(&typedSourceReplayAttempted,0,0),callback,state,result,h[0],h[1],h[2],h[3],h[4],
        input.readFlags,input.groupType,registry.readFlags,registry.matches,registry.dataMatches?1:0,
        registry.furnitureMatches?1:0,actual?1:0,actual?actual->x:0,actual?actual->z:0,
        typedSourceReplayX,typedSourceReplayZ,input.sourceName.hex,input.stateUid.hex,input.baseSid.hex);
    if (n>=0 && (size_t)n<sizeof(line)) coop::logLine(line);
    else coop::logLine("[procworld] TYPED_SOURCE_REPLAY_ADMISSION_FORMAT_ERROR bounded row exceeded buffer");
}
void captureTypedSourceReplay(RootObjectFactory* factory,GameData* data,
        const Ogre::Vector3& position,bool activeLevel,Faction* owner,const Ogre::Quaternion& rotation,
        FactoryCallbackInterface* callback,RootObjectContainer* container,GameSaveState* state,
        bool invisible,Building* home,float age,RootObjectBase* result,unsigned int epoch,
        unsigned int sample,const unsigned int h[5],const LoaderObservation& input,
        const TypedFactoryRegistryObservation& registry) {
    TypedSourceReplayPopulation* frame=typedSourceReplayPopulation;
    // Exact configured source key only; the diagnostic quota never admits a replay.
    const bool traceAdmission=typedSourceReplayEnabled &&
        replaySourceTextMatches(input.sourceName,typedSourceReplayName) &&
        replaySourceTextMatches(input.stateUid,typedSourceReplayUid) &&
        replaySourceTextMatches(input.baseSid,typedSourceReplaySid) &&
        InterlockedCompareExchange(&typedSourceReplayAdmissionSamples,0,0)<8 &&
        InterlockedIncrement(&typedSourceReplayAdmissionSamples)<=8;
    const Ogre::Vector3* observedPosition=0;
#define PROC_REPLAY_ADMISSION_LOG(reason) \
    if (traceAdmission) logTypedSourceReplayAdmission(reason,epoch,sample,frame,factory,callback,state,result,h,input,registry,observedPosition)
#define PROC_REPLAY_REQUIRE(condition,reason) \
    if (!(condition)) { PROC_REPLAY_ADMISSION_LOG(reason); return; }
    // Preserve the original admission predicates and their short-circuit order.
    PROC_REPLAY_REQUIRE(frame,"no_population_frame");
    PROC_REPLAY_REQUIRE(!frame->record,"population_record_already_captured");
    PROC_REPLAY_REQUIRE(typedSourceReplayEnabled,"replay_disabled");
    PROC_REPLAY_REQUIRE(!InterlockedCompareExchange(&typedSourceReplayAttempted,0,0),"already_attempted");
    PROC_REPLAY_REQUIRE(GetCurrentThreadId()==typedSourceReplayThread,"wrong_thread");
    PROC_REPLAY_REQUIRE(frame->world,"population_world_missing");
    PROC_REPLAY_REQUIRE(frame->world==ou,"population_world_changed");
    PROC_REPLAY_REQUIRE(frame->world->theFactory==factory,"world_factory_mismatch");
    PROC_REPLAY_REQUIRE(frame->factory==factory,"population_factory_mismatch");
    PROC_REPLAY_REQUIRE(frame->epoch==epoch,"population_epoch_mismatch");
    PROC_REPLAY_REQUIRE(state,"state_missing");
    PROC_REPLAY_REQUIRE(state->instance,"instance_missing");
    PROC_REPLAY_REQUIRE(input.readFlags==31,"input_read_flags");
    PROC_REPLAY_REQUIRE(input.groupType==DataObjectContainer::TYPE_BUILDING_INTERIOR,"not_building_interior");
    PROC_REPLAY_REQUIRE(registry.readFlags==15,"registry_read_flags");
    PROC_REPLAY_REQUIRE(registry.matches==1,"registry_not_unique");
    PROC_REPLAY_REQUIRE(registry.dataMatches,"registry_data_mismatch");
    PROC_REPLAY_REQUIRE(registry.furnitureMatches,"registry_furniture_mismatch");
    PROC_REPLAY_REQUIRE(h[0]==(unsigned int)BUILDING,"not_building");
    PROC_REPLAY_REQUIRE(result,"result_missing");
    PROC_REPLAY_REQUIRE(!callback,"callback_present");
    PROC_REPLAY_REQUIRE(state->firstTime,"state_not_first_time");
    if (traceAdmission) observeTypedSourceMap(frame,factory,state,epoch,sample,input);
    PROC_REPLAY_REQUIRE(state->dataSource==&frame->world->gamedata,"source_not_world_gamedata");
    PROC_REPLAY_REQUIRE(state->baseData==data,"base_data_mismatch");
    PROC_REPLAY_REQUIRE(state->states.empty(),"state_map_not_empty");
    PROC_REPLAY_REQUIRE(!state->instance->stateIDs.size(),"instance_state_ids_not_empty");
    PROC_REPLAY_REQUIRE(state->dataSource->name==typedSourceReplayName,"source_name_mismatch");
    PROC_REPLAY_REQUIRE(state->instanceID==typedSourceReplayUid,"source_uid_mismatch");
    PROC_REPLAY_REQUIRE(data->stringID==typedSourceReplaySid,"base_sid_mismatch");
    Building* bed=static_cast<Building*>(result);
    const Ogre::Vector3 actual=bed->getPosition();
    observedPosition=&actual;
    PROC_REPLAY_REQUIRE(_finite(actual.x) && _finite(actual.z),"position_not_finite");
    PROC_REPLAY_REQUIRE(fabs(actual.x-typedSourceReplayX)<=0.05f &&
        fabs(actual.z-typedSourceReplayZ)<=0.05f,"position_mismatch");
    PROC_REPLAY_REQUIRE(!bed->owner || !bed->owner->isPlayer,"player_owner");
    PROC_REPLAY_REQUIRE(bed->instanceID.uid.empty(),"world_uid_not_empty");
    PROC_REPLAY_REQUIRE(bed->layoutInstanceID==state->instanceID,"layout_uid_mismatch");
    PROC_REPLAY_REQUIRE(resolveObjectByHand(h)==bed,"result_not_current");
    TypedSourceReplayRecord* record=new TypedSourceReplayRecord(state);
    record->factory=factory; record->data=data; record->container=container; record->original=result;
    record->position=position; record->rotation=rotation; record->activeLevel=activeLevel;
    record->owner=owner; record->home=home; record->age=age; record->invisible=invisible;
    record->epoch=epoch; record->sample=sample; memcpy(record->hand,h,sizeof(record->hand));
    record->input=input;
    frame->record=record;
    PROC_REPLAY_ADMISSION_LOG("captured");
#undef PROC_REPLAY_REQUIRE
#undef PROC_REPLAY_ADMISSION_LOG
}
void rejectTypedSourceReplay(const TypedSourceReplayRecord& record,const char* reason) {
    char line[256];
    _snprintf(line,sizeof(line)-1,
        "[procworld] TYPED_SOURCE_REPLAY_REJECT generation=%u thread=%lu originalFactorySample=%u reason=%s",
        record.epoch,(unsigned long)GetCurrentThreadId(),record.sample,reason);
    line[sizeof(line)-1]=0; coop::logLine(line);
}
void captureTypedRegistryPointerCount(RootObjectContainer* container,const void* pointer,
        TypedFactoryRegistryObservation* out) {
    __try {
        if (!container || container->selfType!=DataObjectContainer::TYPE_BUILDING_INTERIOR) return;
        out->readFlags|=1;
        RootObject** const entries=container->things.stuff;
        out->count=container->things.count; out->capacity=container->things.maxSize;
        if (out->count>4096 || out->count>out->capacity || (out->count && !entries)) return;
        out->readFlags|=4;
        for (unsigned int i=0;i<out->count;++i) if (entries[i]==pointer) ++out->matches;
        out->countAfter=container->things.count;
        if (out->countAfter==out->count && container->things.maxSize==out->capacity &&
            container->things.stuff==entries) out->readFlags|=8;
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->readFlags|=16; }
}
void runTypedSourceReplay(TypedSourceReplayPopulation& frame) {
    TypedSourceReplayRecord& record=*frame.record;
    if (InterlockedCompareExchange(&typedSourceReplayAttempted,1,0)) return;
    if (!sourceCallEpochCurrent(record.epoch) || frame.world!=ou ||
        frame.world->theFactory!=record.factory || GetCurrentThreadId()!=typedSourceReplayThread ||
        resolveObjectByHand(record.hand)!=record.original) {
        rejectTypedSourceReplay(record,"population_context_changed"); return;
    }
    Building* bed=static_cast<Building*>(record.original);
    unsigned int parentHand[5];
    unsigned int insideHand[5]; copyHand(bed->isInsideBuilding,insideHand);
    if (!frame.parent || !readObjectHand(frame.parent,parentHand) ||
        resolveObjectByHand(parentHand)!=frame.parent || memcmp(insideHand,parentHand,sizeof(insideHand)) ||
        bed->classType!=BCTYPE_USABLE || bed->specialFunction!=BF_BED ||
        bed->getInventory() || bed->myInterior || (bed->owner && bed->owner->isPlayer) ||
        !bed->instanceID.uid.empty() || bed->layoutInstanceID!=record.state.instanceID) {
        rejectTypedSourceReplay(record,"fresh_parent_or_bed_changed"); return;
    }
    UseableStuff* use=static_cast<UseableStuff*>(bed);
    if (!use->currentOperators.empty() || use->getOccupant().index || use->getOccupant().serial) {
        rejectTypedSourceReplay(record,"fresh_bed_occupied"); return;
    }
    TypedFactoryRegistryObservation before={};
    captureTypedFactoryRegistry(record.container,record.original,record.data,record.hand,&before);
    if (before.readFlags!=15 || !before.dataMatches || !before.furnitureMatches ||
        before.matches!=1 || !before.count) {
        rejectTypedSourceReplay(record,"borrowed_registry_changed"); return;
    }
    ProceduralBedBirth::SourceText oldLayout={},oldUid={};
    captureSourceText(bed->layoutInstanceID,oldLayout); captureSourceText(bed->instanceID.uid,oldUid);
    char line[2048];
    _snprintf(line,sizeof(line)-1,
        "[procworld] TYPED_SOURCE_REPLAY_BEGIN generation=%u thread=%lu originalFactorySample=%u originalResult=%p container=%p source=%p "
        "originalHand=%u.%u.%u.%u.%u sourceNameHex='%s' stateUidHex='%s' baseSidHex='%s' oldLayoutHex='%s' oldWorldUidHex='%s' "
        "cloneInstanceShared=0 cloneStateCount=0 sourceRecordStateCount=0 firstTime=1 callbackPresent=0 oldResolved=1 "
        "registryReadFlags=%u registryCount=%u registryCapacity=%u registryMatches=%u registryFurnitureMatches=%d",
        record.epoch,(unsigned long)GetCurrentThreadId(),record.sample,record.original,record.container,record.state.dataSource,
        record.hand[0],record.hand[1],record.hand[2],record.hand[3],record.hand[4],
        record.input.sourceName.hex,record.input.stateUid.hex,record.input.baseSid.hex,oldLayout.hex,oldUid.hex,
        before.readFlags,before.count,before.capacity,before.matches,before.furnitureMatches?1:0);
    line[sizeof(line)-1]=0; coop::logLine(line);
    // This deliberate Harness fault injection uses only the supported engine
    // unload route. Never call destructors, edit a native map, or drain queues.
    const bool accepted=frame.world->destroy(bed,true,"Harness typed source recipe replay");
    const bool oldResolved=resolveObjectByHand(record.hand)!=0;
    TypedFactoryRegistryObservation removed={};
    captureTypedRegistryPointerCount(record.container,record.original,&removed);
    _snprintf(line,sizeof(line)-1,
        "[procworld] TYPED_SOURCE_REPLAY_REMOVE generation=%u thread=%lu originalFactorySample=%u accepted=%d oldResolved=%d "
        "registryReadFlags=%u registryCount=%u registryCapacity=%u registryMatches=%u",
        record.epoch,(unsigned long)GetCurrentThreadId(),record.sample,accepted?1:0,oldResolved?1:0,
        removed.readFlags,removed.count,removed.capacity,removed.matches);
    line[sizeof(line)-1]=0; coop::logLine(line);
    if (!accepted || oldResolved || removed.readFlags!=13 || removed.matches ||
        removed.count+1!=before.count) {
        rejectTypedSourceReplay(record,"native_unload_not_observed"); return;
    }
    const unsigned int sampleBefore=(unsigned int)InterlockedCompareExchange(&typedFactorySamples,0,0);
    RootObjectBase* recreated=record.factory->create(record.data,record.position,record.activeLevel,record.owner,
        record.rotation,0,record.container,&record.state,record.invisible,record.home,record.age);
    const unsigned int replaySample=(unsigned int)InterlockedCompareExchange(&typedFactorySamples,0,0);
    unsigned int h[5]={0,0,0,0,0};
    const bool handRead=captureTypedFactoryResultHand(recreated,h);
    TypedFactoryRegistryObservation after={};
    if (handRead) captureTypedFactoryRegistry(record.container,recreated,record.data,h,&after);
    ProceduralBedBirth::SourceText newLayout={},newUid={},inputUid={};
    if (handRead && h[0]==(unsigned int)BUILDING) {
        Building* replacement=static_cast<Building*>(recreated);
        captureSourceText(replacement->layoutInstanceID,newLayout);
        captureSourceText(replacement->instanceID.uid,newUid);
    }
    captureSourceText(record.state.instanceID,inputUid);
    const bool preserved=inputUid.flags==3 && inputUid.length==record.input.stateUid.length &&
        strcmp(inputUid.hex,record.input.stateUid.hex)==0 &&
        record.state.instance==&record.instance && record.state.dataSource==&frame.world->gamedata &&
        record.state.baseData==record.data && record.state.firstTime &&
        record.state.states.empty() && !record.instance.stateIDs.size();
    const bool newResolved=handRead && resolveObjectByHand(h)==recreated;
    const bool oldStillAbsent=resolveObjectByHand(record.hand)==0;
    const bool complete=sourceCallEpochCurrent(record.epoch) && recreated && handRead && newResolved && oldStillAbsent &&
        memcmp(h,record.hand,sizeof(h)) && preserved && replaySample==sampleBefore+1 &&
        after.readFlags==15 && after.dataMatches && after.furnitureMatches && after.matches==1 &&
        after.count==before.count && newLayout.flags==3 && newUid.flags==3 && !newUid.length &&
        strcmp(newLayout.hex,record.input.stateUid.hex)==0;
    _snprintf(line,sizeof(line)-1,
        "[procworld] TYPED_SOURCE_REPLAY_END generation=%u thread=%lu originalFactorySample=%u completed=%d replayResult=%p replayFactorySample=%u "
        "newHand=%u.%u.%u.%u.%u oldResolved=%d newResolved=%d inputPreserved=%d newLayoutHex='%s' newWorldUidHex='%s' "
        "registryReadFlags=%u registryCount=%u registryCapacity=%u registryMatches=%u registryFurnitureMatches=%d "
        "pointerLifetime=parent_population_invocation sourceSlotOwnership=UNPROVEN safeMutation=UNPROVEN",
        record.epoch,(unsigned long)GetCurrentThreadId(),record.sample,complete?1:0,recreated,replaySample,
        h[0],h[1],h[2],h[3],h[4],oldStillAbsent?0:1,newResolved?1:0,preserved?1:0,newLayout.hex,newUid.hex,
        after.readFlags,after.count,after.capacity,after.matches,after.furnitureMatches?1:0);
    line[sizeof(line)-1]=0; coop::logLine(line);
}
#if defined(KENSHICOOP_NET_DIAG)
typedef GameData* (__fastcall* FreshNestSelectorFn)(RootObjectFactory*,GameData*,
    const std::string&,itemType,int);
FreshNestSelectorFn freshNestSelectorOriginal=0;
bool freshNestTraceEnabled=false;
ULONG_PTR freshNestTraceImage=0;
volatile LONG freshNestSelectionRows=0;
struct FreshNestSelection {
    unsigned int sequence,generation,thread;
    ULONG_PTR factory,selected,entry,node;
    bool originRead;
    char sourceName[128],sourceSid[128];
};
bool copyFreshNestOriginText(const SourceText& text,char (&out)[128]) {
    if (text.flags!=3 || !text.length || text.length>=sizeof(out) ||
        text.copied!=text.length) return false;
    for (unsigned int i=0;i<text.copied;++i) {
        const char high=text.hex[i*2],low=text.hex[i*2+1];
        const unsigned int hi=high<='9'?high-'0':high-'a'+10;
        const unsigned int lo=low<='9'?low-'0':low-'a'+10;
        const unsigned char value=(unsigned char)((hi<<4)|lo);
        if (!value) return false;
        out[i]=(char)value;
    }
    out[text.copied]=0;
    return true;
}
// Only copied source facts and opaque equality tokens survive selector return.
// Never dereference borrowed input afterward or treat origin as a source lease.
__declspec(thread) FreshNestSelection freshNestSelection={};
__declspec(thread) unsigned int freshNestCreateSequence=0;
struct FreshNestEntryObservation {
    ULONG_PTR entry,node,areas;
    int target,sectors,sectorCapacity;
    u64 members;
    unsigned char mode;
    unsigned int flags;
};
bool unwindFreshNestFrame(CONTEXT& context,ULONG_PTR low,ULONG_PTR high) {
    if (context.Rsp<low || context.Rsp>high-sizeof(ULONG_PTR) || (context.Rsp&7)) return false;
    DWORD64 image=0;
    PRUNTIME_FUNCTION function=RtlLookupFunctionEntry(context.Rip,&image,0);
    if (!function) return false; // Unknown metadata is not an assumed leaf.
    const DWORD64 oldStack=context.Rsp;
    PVOID handlerData=0;DWORD64 establisher=0;
    RtlVirtualUnwind(0 /* UNW_FLAG_NHANDLER, absent from SDK 7.1 */,image,context.Rip,function,&context,
        &handlerData,&establisher,0);
    return context.Rip && context.Rsp>oldStack && context.Rsp>=low &&
        context.Rsp<=high-sizeof(ULONG_PTR) && !(context.Rsp&7);
}
void captureFreshNestEntry(ULONG_PTR image,GameData* source,FreshNestEntryObservation& out) {
    __try {
        CONTEXT context;RtlCaptureContext(&context);
        const NT_TIB* tib=reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
        const ULONG_PTR low=reinterpret_cast<ULONG_PTR>(tib->StackLimit);
        const ULONG_PTR high=reinterpret_cast<ULONG_PTR>(tib->StackBase);
        if (high<=low || high-low<sizeof(ULONG_PTR)) return;
        bool reached=false;
        for (unsigned int depth=0;depth<16;++depth) {
            if (context.Rip==image+0x8f6543) { reached=true;break; }
            if (!unwindFreshNestFrame(context,low,high)) return;
        }
        if (!reached) return;
        // Exact producer caller registers, not this compiler frame's RDI/RBX.
        out.entry=context.Rdi;out.node=context.Rbx;
        if (!unwindFreshNestFrame(context,low,high) || context.Rip!=image+0x8f8420) return;
        out.flags=1;
        out.areas=*reinterpret_cast<const ULONG_PTR*>(image+0x2133098);
        if (!out.entry || !out.node || !out.areas ||
            *reinterpret_cast<const ULONG_PTR*>(out.node+0x10)!=out.entry ||
            *reinterpret_cast<GameData* const*>(out.entry+0x10)!=source) return;
        out.target=*reinterpret_cast<const int*>(out.entry);
        out.mode=*reinterpret_cast<const unsigned char*>(out.entry+4);
        out.sectorCapacity=*reinterpret_cast<const int*>(out.entry+0x24);
        out.sectors=*reinterpret_cast<const int*>(out.entry+0x20);
        out.members=*reinterpret_cast<const u64*>(out.entry+0x40);
        if (out.target<0 || out.mode>1 || out.sectors<0 ||
            out.sectorCapacity<out.sectors || out.sectorCapacity>1048576 || out.members>1048576) return;
        out.flags|=2;
        if (!source || !source->sourceContainer) return;
        const auto& all=source->sourceContainer->gamedataSID;
        const auto found=all.find(source->stringID);
        if (found!=all.end() && found->second==source) out.flags|=4;
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
bool freshNestEntryUnchanged(ULONG_PTR image,GameData* source,const FreshNestEntryObservation& before) {
    if (before.flags!=7) return false;
    __try {
        const auto& all=source->sourceContainer->gamedataSID;
        const auto found=all.find(source->stringID);
        return found!=all.end() && found->second==source &&
            *reinterpret_cast<const ULONG_PTR*>(image+0x2133098)==before.areas &&
            *reinterpret_cast<const ULONG_PTR*>(before.node+0x10)==before.entry &&
            *reinterpret_cast<GameData* const*>(before.entry+0x10)==source &&
            *reinterpret_cast<const int*>(before.entry)==before.target &&
            *reinterpret_cast<const unsigned char*>(before.entry+4)==before.mode &&
            *reinterpret_cast<const int*>(before.entry+0x24)==before.sectorCapacity &&
            *reinterpret_cast<const int*>(before.entry+0x20)==before.sectors &&
            *reinterpret_cast<const u64*>(before.entry+0x40)==before.members;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}

struct FreshNestListObservation {
    u64 digest,count,copied;
    int present;
    bool complete;
};
void captureFreshNestList(GameData* source,const std::string& name,LONG sequence,
        unsigned int currentGeneration,bool emit,FreshNestListObservation& out) {
    out.digest=14695981039346656037ui64;out.present=-1;
    __try {
        if (!source) return;
        const auto found=source->objectReferences.find(name);
        out.present=found!=source->objectReferences.end()?1:0;
        if (!out.present) { out.complete=true;return; }
        const auto& refs=found->second;out.count=refs.size();
        out.complete=out.count<=64;
        for (unsigned int i=0;i<out.count && i<64;++i) {
            const GameDataReference& ref=refs[i];
            SourceText sid={};captureSourceText(ref.sid,sid);
            if (sid.flags!=3 || !sid.length) out.complete=false;
            for (unsigned int byte=0;byte<8;++byte) {
                out.digest^=(sid.length>>(byte*8))&255;
                out.digest*=1099511628211ui64;
            }
            for (unsigned int byte=0;byte<sid.copied*2;++byte) {
                out.digest^=(unsigned char)sid.hex[byte];out.digest*=1099511628211ui64;
            }
            for (unsigned int value=0;value<3;++value)
                for (unsigned int byte=0;byte<4;++byte) {
                    out.digest^=((unsigned int)ref.values.value[value]>>(byte*8))&255;
                    out.digest*=1099511628211ui64;
                }
            out.copied=i+1;
            if (emit) {
                char line[768];_snprintf(line,sizeof(line)-1,
                    "[environment-native] NEST-SOURCE-LIST-ROW sequence=%ld generation=%u "
                    "index=%u sidHex='%s' sidRead=%u values=%d,%d,%d authority=none",
                    sequence,currentGeneration,i,sid.hex,sid.flags,
                    ref.values.value[0],ref.values.value[1],ref.values.value[2]);
                line[sizeof(line)-1]=0;coop::logLine(line);
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { out.complete=false; }
}

GameData* __fastcall freshNestSelectorHook(RootObjectFactory* factory,GameData* source,
        const std::string& listName,itemType materialType,int useVal) {
    const ULONG_PTR image=freshNestTraceImage;
    if (reinterpret_cast<ULONG_PTR>(_ReturnAddress())!=image+0x8f6543)
        return freshNestSelectorOriginal(factory,source,listName,materialType,useVal);
    const DWORD inputError=GetLastError();const unsigned int inputMxcsr=_mm_getcsr();
    freshNestSelection=FreshNestSelection();
    const LONG sequence=InterlockedIncrement(&freshNestSelectionRows);
    const unsigned int currentGeneration=groundItemIdentityGeneration();
    SourceText sourceSid={},sourceName={},list={},selectedSid={};
    int sourceType=-1,selectedType=-1;
    FreshNestEntryObservation entry={};
    FreshNestListObservation listBefore={},listAfter={};
    if (sequence<=128) captureFreshNestList(source,listName,sequence,currentGeneration,true,listBefore);
    if (sequence>0) captureFreshNestEntry(image,source,entry);
    __try {
        if (source) {
            sourceType=(int)source->type;
            captureSourceText(source->stringID,sourceSid);
            if (source->sourceContainer) captureSourceText(source->sourceContainer->name,sourceName);
        }
        captureSourceText(listName,list);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    _mm_setcsr(inputMxcsr);SetLastError(inputError);
    // The original selector, including its RNG and native exceptions, runs once.
    GameData* selected=freshNestSelectorOriginal(factory,source,listName,materialType,useVal);
    const DWORD outputError=GetLastError();const unsigned int outputMxcsr=_mm_getcsr();
    __try {
        if (selected) {
            selectedType=(int)selected->type;
            captureSourceText(selected->stringID,selectedSid);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    if (sequence<=128) captureFreshNestList(source,listName,sequence,currentGeneration,false,listAfter);
    if (sequence>0 && currentGeneration==groundItemIdentityGeneration()) {
        const bool complete=sourceSid.flags==3 && sourceSid.length &&
            list.flags==3 && list.length && (!selected || selectedSid.flags==3);
        const bool entryStable=freshNestEntryUnchanged(image,source,entry);
        if (selected && selectedType==(int)TOWN) {
            freshNestSelection.sequence=(unsigned int)sequence;
            freshNestSelection.generation=currentGeneration;
            freshNestSelection.thread=GetCurrentThreadId();
            freshNestSelection.factory=reinterpret_cast<ULONG_PTR>(factory);
            freshNestSelection.selected=reinterpret_cast<ULONG_PTR>(selected);
            freshNestSelection.entry=entryStable?entry.entry:0;
            freshNestSelection.node=entryStable?entry.node:0;
            if (complete && entryStable && entry.flags==7 && sourceType==(int)BIOME_GROUP &&
                materialType==TOWN && useVal==0 && listName=="nests") {
                freshNestSelection.originRead=
                    copyFreshNestOriginText(sourceName,freshNestSelection.sourceName) &&
                    copyFreshNestOriginText(sourceSid,freshNestSelection.sourceSid);
            }
        }
        // The diagnostic budget must not truncate retained birth provenance.
        if (sequence<=128) {
            char line[2048];_snprintf(line,sizeof(line)-1,
                "[environment-native] NEST-SOURCE-SELECT sequence=%ld generation=%u thread=%lu "
                "factory=%p source=%p sourceType=%d sourceSidHex='%s' sourceNameHex='%s' "
                "listHex='%s' materialType=%d useVal=%d selected=%p selectedType=%d selectedSidHex='%s' "
                "sourceRead=%u nativeCallerRva=8f6543 observationOnly=1 authority=none",
                sequence,currentGeneration,GetCurrentThreadId(),factory,source,sourceType,
                sourceSid.hex,sourceName.hex,list.hex,(int)materialType,useVal,selected,selectedType,
                selectedSid.hex,complete?1u:0u);
            line[sizeof(line)-1]=0;coop::logLine(line);
            _snprintf(line,sizeof(line)-1,
                "[environment-native] NEST-SOURCE-ENTRY sequence=%ld generation=%u thread=%lu "
                "entry=%p node=%p sampledAreas=%p readFlags=%u stable=%u target=%d mode=%u "
                "sectors=%d sectorCapacity=%d members=%I64u nativeProducerCallerRva=8f8420 "
                "identity=invocation_local_observation receiverLease=unproven savedIdentity=unproven authority=none",
                sequence,currentGeneration,GetCurrentThreadId(),reinterpret_cast<void*>(entry.entry),
                reinterpret_cast<void*>(entry.node),reinterpret_cast<void*>(entry.areas),entry.flags,
                entryStable?1u:0u,entry.target,(unsigned int)entry.mode,entry.sectors,entry.sectorCapacity,entry.members);
            line[sizeof(line)-1]=0;coop::logLine(line);
            _snprintf(line,sizeof(line)-1,
                "[environment-native] NEST-SOURCE-LIST sequence=%ld generation=%u "
                "present=%d count=%I64u copied=%I64u complete=%u digest=%016I64x "
                "afterPresent=%d afterCount=%I64u afterComplete=%u afterDigest=%016I64x "
                "stable=%u scope=raw_ordered_references resolvedGraphComplete=0 authority=none",
                sequence,currentGeneration,listBefore.present,listBefore.count,
                listBefore.copied,listBefore.complete?1u:0u,listBefore.digest,
                listAfter.present,listAfter.count,listAfter.complete?1u:0u,listAfter.digest,
                listBefore.complete && listAfter.complete && listBefore.present==listAfter.present &&
                    listBefore.count==listAfter.count && listBefore.digest==listAfter.digest?1u:0u);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
    }
    if (sequence==129) {
        coop::logLine("[environment-native] NEST-SOURCE-TRUNCATED cap=128 budget=process authority=none");
    }
    _mm_setcsr(outputMxcsr);SetLastError(outputError);
    return selected;
}

bool freshNestCreateCaller() {
    void* callers[16]={};
    const USHORT count=CaptureStackBackTrace(0,16,callers,0);
    const ULONG_PTR expected=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0))+0x8f664b;
    for (USHORT i=0;i<count;++i)
        if (reinterpret_cast<ULONG_PTR>(callers[i])==expected) return true;
    return false;
}
RootObjectBase* traceFreshNestCreate(RootObjectFactory* self,GameData* data,
        Ogre::Vector3 position,bool activeLevel,Faction* owner,Ogre::Quaternion rotation,
        FactoryCallbackInterface* callback,RootObjectContainer* container,
        GameSaveState* state,bool invisible,Building* home,float age) {
    const DWORD inputError=GetLastError();const unsigned int inputMxcsr=_mm_getcsr();
    const FreshNestSelection selected=freshNestSelection;
    freshNestSelection=FreshNestSelection();
    const unsigned int previous=freshNestCreateSequence;
    freshNestCreateSequence=selected.sequence;
    if (selected.sequence<=128) {
        unsigned int bits[3];memcpy(bits,&position,sizeof(bits));
        char line[768];_snprintf(line,sizeof(line)-1,
            "[environment-native] NEST-SOURCE-CREATE phase=enter sequence=%u generation=%u thread=%lu "
            "factory=%p data=%p statePresent=%u posBits=%08x,%08x,%08x entry=%p node=%p "
            "nativeCallerRva=8f664b observationOnly=1 authority=none",
            selected.sequence,selected.generation,GetCurrentThreadId(),self,data,state?1u:0u,
            bits[0],bits[1],bits[2],reinterpret_cast<void*>(selected.entry),reinterpret_cast<void*>(selected.node));
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
    _mm_setcsr(inputMxcsr);SetLastError(inputError);
    RootObjectBase* result=0;
    __try {
        result=typedFactoryOriginal(self,data,position,activeLevel,owner,rotation,callback,
            container,state,invisible,home,age);
    } __finally { freshNestCreateSequence=previous; }
    const DWORD outputError=GetLastError();const unsigned int outputMxcsr=_mm_getcsr();
    unsigned int words[5]={};const bool read=captureTypedFactoryResultHand(result,words);
    if (selected.sequence<=128) {
        char line[768];_snprintf(line,sizeof(line)-1,
            "[environment-native] NEST-SOURCE-CREATE phase=return sequence=%u generation=%u thread=%lu "
            "result=%p handRead=%u hand=%u,%u,%u,%u,%u observationOnly=1 authority=none",
            selected.sequence,selected.generation,GetCurrentThreadId(),result,read?1u:0u,
            words[0],words[1],words[2],words[3],words[4]);
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
    if (read && words[0]==(unsigned int)NEST && selected.originRead && !state &&
        selected.factory==reinterpret_cast<ULONG_PTR>(self) &&
        selected.selected==reinterpret_cast<ULONG_PTR>(data)) {
        recordEnvironmentFreshNestOrigin(ou,static_cast<RootObject*>(result),
            selected.generation,selected.sequence,data,selected.sourceName,selected.sourceSid);
    }
    _mm_setcsr(outputMxcsr);SetLastError(outputError);
    return result;
}
bool freshNestSelectorAbiSupported(intptr_t selector) {
    const ULONG_PTR image=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
    const unsigned char entry[]={0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c,0x24,0x10,
        0x48,0x89,0x74,0x24,0x18,0x57,0x48,0x83,0xec,0x30,0x48,0x8b,0xda,0x48,
        0x8b,0xe9,0x49,0x8b,0xd0,0x48,0x8b,0xcb};
    __try {
        if ((ULONG_PTR)selector!=image+0x57f880 ||
            memcmp(reinterpret_cast<const void*>(selector),entry,sizeof(entry))) return false;
        const unsigned char* producer=reinterpret_cast<const unsigned char*>(image+0x8f6440);
        const unsigned char caller[]={0x48,0x8b,0x0d,0x7d,0xac,0x83,0x01,0xe8,0xdd,0x7a,0x75,0xff};
        const unsigned char thunk[]={0xe9,0x3e,0x65,0x8a,0x00};
        if (memcmp(reinterpret_cast<const void*>(image+0x8f8414),caller,sizeof(caller)) ||
            memcmp(reinterpret_cast<const void*>(image+0x4fefd),thunk,sizeof(thunk))) return false;
        u64 hash=14695981039346656037ULL;
        for (unsigned int i=0;i<907;++i) { hash^=producer[i];hash*=1099511628211ULL; }
        return hash==0x7f5bf3be38d4455eULL;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#endif

RootObjectBase* __fastcall typedFactoryHook(RootObjectFactory* self,GameData* data,
        Ogre::Vector3 position,bool activeLevel,Faction* owner,Ogre::Quaternion rotation,
        FactoryCallbackInterface* callback,RootObjectContainer* container,
        GameSaveState* state,bool invisible,Building* home,float age) {
#if defined(KENSHICOOP_NET_DIAG)
    if (freshNestTraceEnabled && freshNestSelection.sequence &&
        freshNestSelection.factory==reinterpret_cast<ULONG_PTR>(self) &&
        freshNestSelection.selected==reinterpret_cast<ULONG_PTR>(data) &&
        freshNestSelection.generation==groundItemIdentityGeneration() &&
        freshNestSelection.thread==GetCurrentThreadId()) {
        const DWORD lastError=GetLastError();const unsigned int mxcsr=_mm_getcsr();
        const bool observed=freshNestCreateCaller();
        _mm_setcsr(mxcsr);SetLastError(lastError);
        if (observed)
            return traceFreshNestCreate(self,data,position,activeLevel,owner,rotation,callback,
                container,state,invisible,home,age);
    }
#endif
    unsigned int epoch=0;
    const unsigned int sample=subsetTraceEnabled && lockInitialized && diagnosticBase(data)?
        reserveSourceCall(&typedFactorySamples,&epoch):0;
    if (!sample)
        return typedFactoryOriginal(self,data,position,activeLevel,owner,rotation,callback,
                                    container,state,invisible,home,age);
    LoaderObservation observed={};
    captureLoaderEntry(container,state,&observed);
    char line[4096];
    const unsigned long thread=(unsigned long)GetCurrentThreadId();
    const int n=_snprintf(line,sizeof(line),
        "[procworld] TYPED_FACTORY_BEGIN generation=%u sample=%u thread=%lu factory=%p data=%p state=%p container=%p "
        "groupType=%d readFlags=%u objectDatas=%p source=%p objectDatasMatchesSource=%d "
        "dataFileLength=%llu dataFileFlags=%u dataFileCopied=%u dataFileHex='%s' "
        "sourceNameLength=%llu sourceNameFlags=%u sourceNameCopied=%u sourceNameHex='%s' "
        "stateUidLength=%llu stateUidFlags=%u stateUidCopied=%u stateUidHex='%s' "
        "baseSidLength=%llu baseSidFlags=%u baseSidCopied=%u baseSidHex='%s' "
        "refIdLength=%llu refIdFlags=%u refIdCopied=%u refIdHex='%s' "
        "pointerLifetime=invocation_only membership=unproved",
        epoch,sample,thread,self,data,state,container,
        observed.groupType,observed.readFlags,observed.objectDatas,observed.source,observed.objectDatasMatchesSource?1:0,
        observed.dataFile.length,observed.dataFile.flags,observed.dataFile.copied,observed.dataFile.hex,
        observed.sourceName.length,observed.sourceName.flags,observed.sourceName.copied,observed.sourceName.hex,
        observed.stateUid.length,observed.stateUid.flags,observed.stateUid.copied,observed.stateUid.hex,
        observed.baseSid.length,observed.baseSid.flags,observed.baseSid.copied,observed.baseSid.hex,
        observed.refId.length,observed.refId.flags,observed.refId.copied,observed.refId.hex);
    if (n>=0 && (size_t)n<sizeof(line)) coop::logLine(line);
    else coop::logLine("[procworld] TYPED_FACTORY_FORMAT_ERROR bounded input row exceeded buffer");
    // Forward unchanged exactly once. Native exceptions propagate unchanged;
    // an interrupted call deliberately has no successful END observation.
    RootObjectBase* result=typedFactoryOriginal(self,data,position,activeLevel,owner,rotation,
        callback,container,state,invisible,home,age);
    if (!sourceCallEpochCurrent(epoch)) return result;
    unsigned int h[5]={0,0,0,0,0};
    const bool handRead=captureTypedFactoryResultHand(result,h);
    TypedFactoryRegistryObservation registry={};
    if (handRead && observed.groupType==DataObjectContainer::TYPE_BUILDING_INTERIOR &&
        observed.readFlags==31)
        captureTypedFactoryRegistry(container,result,data,h,&registry);
    const int endLength=_snprintf(line,sizeof(line),
        "[procworld] TYPED_FACTORY_END generation=%u sample=%u thread=%lu result=%p handRead=%d hand=%u.%u.%u.%u.%u "
        "returned=1 pointerLifetime=invocation_only registrySampled=%d registryReadFlags=%u "
        "registryDataMatches=%d registryFurnitureMatches=%d registryCount=%u registryCapacity=%u "
        "registryCountAfter=%u registryMatches=%u registryProof=borrowed_vector_only",
        epoch,sample,thread,result,handRead?1:0,h[0],h[1],h[2],h[3],h[4],
        registry.sampled?1:0,registry.readFlags,registry.dataMatches?1:0,registry.furnitureMatches?1:0,
        registry.count,registry.capacity,registry.countAfter,registry.matches);
    if (endLength>=0 && (size_t)endLength<sizeof(line)) coop::logLine(line);
    else coop::logLine("[procworld] TYPED_FACTORY_FORMAT_ERROR bounded result row exceeded buffer");
    if (handRead)
        captureTypedSourceReplay(self,data,position,activeLevel,owner,rotation,callback,container,state,
            invisible,home,age,result,epoch,sample,h,observed,registry);
    return result;
}
bool typedFactoryAbiSupported(intptr_t address) {
    const unsigned char entry[]={0x40,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
        0x48,0x8d,0x6c,0x24,0xa0,0x48,0x81,0xec,0x60,0x01,0x00,0x00};
    const unsigned char selector[]={0x33,0xff,0x48,0x85,0xc0,0x74,0x08,0x83,0x78,0x40,0x05,0x48,0x0f,0x44,0xf8};
    __try {
        const unsigned char* p=reinterpret_cast<const unsigned char*>(address);
        return p && !memcmp(p,entry,sizeof(entry)) && !memcmp(p+0x89,selector,sizeof(selector));
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool loadInstanceAbiSupported(intptr_t instanceAddress,intptr_t realityAddress) {
    const unsigned char entry[]={0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x81,0xec,0x90,0,0,0,
        0x48,0x83,0x3a,0,0x48,0x8b,0xda,0x48,0x8b,0xf9};
    const unsigned char source[]={0x49,0x8b,0x74,0x24,0x10,0x48,0x85,0xff,
        0x48,0x0f,0x45,0xf7,0x48,0x89,0x74,0x24,0x60};
    const unsigned char state[]={0x4c,0x8d,0x63,0x40,0x49,0x8d,0x54,0x24,0x20,
        0x48,0x8d,0x0d,0x75,0x57,0xdc,0x01,0xe8,0x30,0x6e,0xca,0xff,
        0x48,0x89,0x45,0xa0,0x48,0x89,0x75,0xa8,0x4c,0x89,0x65,0xb8};
    const unsigned char dispatch[]={0x4d,0x8b,0xcc,0x45,0x0f,0xb6,0xc7,
        0x48,0x8d,0x55,0xa0,0x41,0xff,0x52,0x38};
    __try {
        const unsigned char* p=reinterpret_cast<const unsigned char*>(instanceAddress);
        const unsigned char* q=reinterpret_cast<const unsigned char*>(realityAddress);
        return p && q && !memcmp(p,entry,sizeof(entry)) &&
            !memcmp(q+0x81,source,sizeof(source)) &&
            !memcmp(q+0x2ab,state,sizeof(state)) &&
            !memcmp(q+0x3ff,dispatch,sizeof(dispatch));
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#if defined(KENSHICOOP_NET_DIAG)
bool savedNestRealityAbiSupported(intptr_t address) {
    const ULONG_PTR base=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
    const unsigned char entry[]={0x48,0x8b,0xc4,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
        0x48,0x8d,0x6c,0x24,0x90,0x48,0x81,0xec,0x70,0x01,0,0};
    // TownList::loadAllTowns_worldInit: same selected record SID, explicit
    // save source, null callback/skipper, skip=false, virtual slot 0x30.
    const unsigned char dispatch[]={0x48,0x8b,0x0c,0x07,0x48,0x83,0xc1,0x58,
        0x48,0x89,0x5c,0x24,0x38,0x4c,0x89,0x6c,0x24,0x30,0x48,0x89,0x4c,0x24,0x28,
        0x48,0x89,0x5c,0x24,0x20,0x4c,0x8b,0x0d,0x6d,0x2a,0x91,0x01,
        0x4c,0x8b,0x05,0x56,0x29,0x91,0x01,0x33,0xd2,0x49,0x8b,0xcc,0x41,0xff,0x52,0x30};
    __try {
        return (ULONG_PTR)address==base+0x36d6a0 &&
            !memcmp(reinterpret_cast<const void*>(address),entry,sizeof(entry)) &&
            !memcmp(reinterpret_cast<const void*>(base+0x9342e8),dispatch,sizeof(dispatch));
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#endif
#endif
bool saveStateCtorAbiSupported(intptr_t address) {
    const unsigned char entry[]={0x48,0x89,0x4c,0x24,0x08,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x48,0x83,0xec,0x30};
    const unsigned char arguments[]={0x49,0x8b,0xf1,0x48,0x8b,0xd9,0x4c,0x89,0x01,0x48,0x89,0x51,0x08};
    const unsigned char result[]={0x48,0x8b,0xc3,0x48,0x8b,0x5c,0x24,0x68};
    __try {
        const unsigned char* p=reinterpret_cast<const unsigned char*>(address);
        return p && !memcmp(p,entry,sizeof(entry)) &&
            !memcmp(p+0x2a,arguments,sizeof(arguments)) &&
            !memcmp(p+0x189,result,sizeof(result));
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#ifdef KENSHICOOP_HARNESS
bool loadSourceAbiSupported(intptr_t address) {
    const unsigned char entry[]={0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x57,0x48,0x83,0xec,0x20};
    const unsigned char arguments[]={0x48,0x8b,0xda,0x48,0x8b,0xe9,0x49,0x8d,0x50,0x20};
    const unsigned char receiver[]={0x48,0x89,0x5d,0x08,0x48,0x89,0x45,0x00,0x48,0x89,0x75,0x18};
    const unsigned char result[]={0x48,0x83,0xc4,0x20,0x5f,0xc3};
    __try {
        const unsigned char* p=reinterpret_cast<const unsigned char*>(address);
        return p && !memcmp(p,entry,sizeof(entry)) &&
            !memcmp(p+0x14,arguments,sizeof(arguments)) &&
            !memcmp(p+0x3e,receiver,sizeof(receiver)) &&
            !memcmp(p+0xb8,result,sizeof(result));
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool bedSerialiseAbiSupported(intptr_t address) {
    // Exact-image .pdata-bounded review: entry saves RDX as the result and RCX
    // as receiver; normal return restores that result in RAX. Refuse a different
    // native body instead of guessing the aggregate-return ABI.
    const unsigned char arguments[]={0x48,0x8b,0xf2,0x48,0x89,0x54,0x24,0x58,0x48,0x8b,0xf9};
    const unsigned char result[]={0x48,0x8b,0xc3};
    __try {
        const unsigned char* p=reinterpret_cast<const unsigned char*>(address);
        return p && memcmp(p+0x3f,arguments,sizeof(arguments))==0 &&
            memcmp(p+0x81c,result,sizeof(result))==0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#endif
bool text(char* out,const std::string& value) { if (value.empty() || value.size()>=48) return false; strcpy(out,value.c_str()); return true; }
#ifdef KENSHICOOP_HARNESS
void captureWorkScope(RootObjectFactory::CreatelistItem* work) {
        __try {
            if (depth && depth<=64) {
                scopes[depth-1].source=1; scopes[depth-1].activeLevel=work->isFromActiveLevelMod;
                if (work->data) text(scopes[depth-1].workSid,work->data->stringID);
            }
        } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
#endif
bool persistedState(const GameSaveState* state) {
    return state && !state->firstTime && state->dataSource &&
        !state->dataSource->name.empty() && !state->instanceID.empty();
}
bool anchor(RootObject* object,char* sid,float* x,float* y,float* z) {
    if (!object || !object->getGameData() || !text(sid,object->getGameData()->stringID)) return false;
    Ogre::Vector3 p=object->getPosition(); *x=p.x; *y=p.y; *z=p.z;
    return _finite(p.x) && _finite(p.y) && _finite(p.z);
}
bool nativeNullParent(const unsigned int h[5]) {
    if (!(h[0]|h[1]|h[2]|h[3]|h[4])) return true;
    if (h[0]!=(unsigned int)NULL_ITEM) return false;
    hand native(h[3],h[4],(itemType)h[0],h[1],h[2]);
    return native.isNull();
}
// Protected links remain observable in the preserved census, never placeable.
RootObject* proceduralParent(GameWorld* world,const unsigned int h[5],bool allowPlayer=false) {
    if (!world || nativeNullParent(h)) return 0;
    RootObject* parent=0;
    if (h[0]==(unsigned int)TOWN || h[0]==(unsigned int)NEST) {
        // Resolve the direct native TownBase link, never Building::getTown's
        // nearest-town fallback. NEST links can have zero index and serial.
        hand native(h[3],h[4],(itemType)h[0],h[1],h[2]);
        TownBase* base=native.getTown();
        if (!base || (unsigned int)base->getDataType()!=h[0] || !base->isValid() || base->isDead()) return 0;
        Faction* faction=base->getFaction();
        if (!allowPlayer && faction && faction->isPlayer) return 0;
        parent=base;
    } else if (h[0]==(unsigned int)BUILDING) {
        parent=resolveObjectByHand(h);
    } else return 0;
    unsigned int actual[5];
    if (!parent || (unsigned int)parent->getDataType()!=h[0] ||
        !readObjectHand(parent,actual) || memcmp(actual,h,sizeof(actual)) ||
        world->getIsInKillList(parent) || (!allowPlayer && parent->owner && parent->owner->isPlayer)) return 0;
    return parent;
}
bool currentJournal(Building* b,const unsigned int h[5],Journal* out) {
    GameData* data=b->getGameData();
    lockRecords();
    std::map<Building*,Journal>::const_iterator it=journal.find(b);
    bool found=it!=journal.end() && it->second.generation==generation && it->second.data==data && memcmp(it->second.hand,h,20)==0;
    if (found) *out=it->second;
    unlockRecords(); return found;
}
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
bool currentNestBinding(const environment::NativeNestBinding& binding) {
    if (!binding.token) return false;
    environment::NativeNestOrigin current;
    return readEnvironmentNestOrigin(ou,binding.hand,&current) &&
        environment::sameNativeNestBinding(binding,current);
}
bool captureNestBinding(TownBase* town,environment::NativeNestBinding* out) {
    *out=environment::NativeNestBinding();
    const DWORD error=GetLastError();const unsigned csr=_mm_getcsr();
    bool captured=false;
    __try {
        unsigned h[5]={0};
        environment::NativeNestOrigin origin;
        if (town && readObjectHand(town,h) && h[0]==(unsigned)NEST &&
            readEnvironmentNestOrigin(ou,h,&origin) && origin.object==town)
            captured=environment::makeNativeNestBinding(origin,out);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    _mm_setcsr(csr);SetLastError(error);
    return captured;
}
bool nestBindingParent(const environment::NativeNestBinding& binding,Building* bed) {
    unsigned parent[5];copyHand(bed->_town,parent);
    return binding.token && !memcmp(binding.hand,parent,sizeof(parent)) &&
        currentNestBinding(binding);
}
// Only a newly returned native object may inherit a pre-call input witness.
// This helper does not classify beds, adopt saved objects or change readiness.
void rememberNestChildBirth(Building* building,const void* inputRecipe,
        unsigned inputGeneration,const environment::NativeNestBinding& parent) {
    const DWORD error=GetLastError();const unsigned csr=_mm_getcsr();
    __try {
        if (lockInitialized && building && inputRecipe && parent.token &&
            inputGeneration==generation && building->getGameData()==inputRecipe &&
            !(building->owner && building->owner->isPlayer)) {
            environment::NativeNestChildOrigin child;
            child.generation=inputGeneration;child.object=building;
            child.recipe=inputRecipe;child.parent=parent;
            if (readObjectHand(building,child.hand) && child.hand[0]==(unsigned)BUILDING &&
                resolveObjectByHand(child.hand)==building && nestBindingParent(parent,building)) {
                lockRecords();
                if (inputGeneration==generation) nestChildOrigins.observe(child);
                unlockRecords();
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    _mm_setcsr(csr);SetLastError(error);
}
#endif
typedef void (__fastcall* NestFn)(TownBase*,GameData*,const Ogre::Vector3*,Building*);
NestFn nestOriginal=0,nestEntryOriginal=0;
typedef void (__fastcall* PopulateFn)(RootObjectFactory*,Building*);
PopulateFn populateOriginal=0;
typedef RootObjectFactory::CreatelistItem* (__fastcall* WorkCtorFn)(RootObjectFactory::CreatelistItem*,GameData*,Ogre::Vector3,bool,Faction*,Ogre::Quaternion,FactoryCallbackInterface*,GameSaveState*,RootObjectContainer*,Building*,float);
WorkCtorFn workCtorOriginal=0;
typedef TownBase::DelayedSpawnMsg* (__fastcall* DelayedCtorFn)(TownBase::DelayedSpawnMsg*,TownBase*,GameData*,const Ogre::Vector3*,const hand*);
DelayedCtorFn delayedCtorOriginal=0;
typedef int (__fastcall* DelayedChecksFn)();
DelayedChecksFn delayedChecksOriginal=0;
typedef bool (__fastcall* OperateFn)(UseableStuff*,const hand*);
OperateFn operateOriginal=0,couldOperateOriginal=0;
SetFurnModeFn bedModeOriginal=0;
bool samePosition(const Ogre::Vector3& a,const Ogre::Vector3& b) { return a.x==b.x && a.y==b.y && a.z==b.z; }
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
DeferredLineage delayedLineage(const DelayedToken& token,const void* message) {
    DeferredLineage out={0}; out.occurrence=token.diagnosticOccurrence;
    out.generation=token.generation; out.message=message;
    memcpy(out.townHand,token.townHand,sizeof(out.townHand)); return out;
}
void traceRootLineage(const char* event,const DeferredLineage& key,const void* work,
        unsigned flags,const unsigned int* object=0) {
    if (!freshNestTraceEnabled || !key.occurrence) return;
    const DWORD error=GetLastError(); const unsigned int mxcsr=_mm_getcsr();
    const LONG row=InterlockedIncrement(&lineageRows);
    if (row<=512) {
        static const unsigned int absent[5]={0};
        const unsigned int* h=key.townHand; const unsigned int* b=object?object:absent;
        char line[640];
        const int n=_snprintf(line,sizeof(line),
            "[procworld] NEST-LINEAGE event=%s generation=%u occurrence=%llu thread=%lu msg=%p work=%p "
            "root=%u,%u,%u,%u,%u flags=%u object=%u,%u,%u,%u,%u observeOnly=1 authority=none graphComplete=0",
            event,key.generation,key.occurrence,(unsigned long)GetCurrentThreadId(),key.message,work,
            h[0],h[1],h[2],h[3],h[4],flags,b[0],b[1],b[2],b[3],b[4]);
        if (n>=0 && (size_t)n<sizeof(line)) coop::logLine(line);
        else coop::logLine("[procworld] NEST-LINEAGE formatFault=1 authority=none");
    } else if (row==513) {
        coop::logLine("[procworld] NEST-LINEAGE truncated=1 limit=512 authority=none graphComplete=0");
    }
    _mm_setcsr(mxcsr); SetLastError(error);
}
#endif
bool delayedOrigin(TownBase* town,GameData* nest,const Ogre::Vector3* p,Building* inside) {
    // Native absent parents use NULL_ITEM, not a zero-filled wire sentinel.
    unsigned int h[5]={(unsigned int)NULL_ITEM,0,0,0,0};
    if (inside && !readObjectHand(inside,h)) return false;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    DeferredLineage consumed={0};
    environment::NativeNestBinding consumedOrigin;
#endif
    bool found=false; lockRecords();
    for (std::map<void*,DelayedToken>::iterator it=delayedTokens.begin();it!=delayedTokens.end();++it) {
        const DelayedToken& t=it->second;
        if (t.active && t.generation==generation && t.town==town && t.nest==nest && samePosition(t.position,*p) && memcmp(t.inside,h,20)==0) {
            found=true; pushOrigin(true);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
            consumed=delayedLineage(t,it->first);
            consumedOrigin=t.nestOrigin;
            if (depth<=64) scopes[depth-1].lineage=consumed;
#endif
            delayedTokens.erase(it); break;
        }
    }
    unlockRecords();
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    if (found && depth<=64) {
        scopes[depth-1].nestOrigin=environment::NativeNestBinding();
        if (consumedOrigin.object==town && currentNestBinding(consumedOrigin))
            scopes[depth-1].nestOrigin=consumedOrigin;
    }
    if (found) traceRootLineage("delayed_consume",consumed,0,1);
#endif
    return found;
}
#ifdef KENSHICOOP_HARNESS
void nativeBirthCallers(char* out,unsigned int capacity) {
    out[0]=0;
    __try {
        void* frames[12]; const USHORT n=CaptureStackBackTrace(0,12,frames,0);
        const ULONG_PTR base=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
        const IMAGE_DOS_HEADER* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const IMAGE_NT_HEADERS* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(base+dos->e_lfanew);
        unsigned int used=0;
        for (USHORT i=0;i<n && used+20<capacity;++i) {
            const ULONG_PTR pc=reinterpret_cast<ULONG_PTR>(frames[i]);
            if (pc<base || pc-base>=nt->OptionalHeader.SizeOfImage) continue;
            const int written=_snprintf(out+used,capacity-used-1,
                "%s%Ix",used?",":"",pc-base);
            if (written>0) used+=(unsigned int)written;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
void traceDeferredMiss(const Ogre::Vector3* p) {
        unsigned int tracked=0,active=0; lockRecords();
        tracked=(unsigned int)delayedTokens.size();
        for (std::map<void*,DelayedToken>::const_iterator it=delayedTokens.begin();it!=delayedTokens.end();++it)
            if (it->second.active) ++active;
        unlockRecords();
        char line[256]; _snprintf(line,sizeof(line)-1,
            "[procworld] DEFERRED_MISS tracked=%u active=%u depth=%u delayedDepth=%u pos=%.2f,%.2f,%.2f",
            tracked,active,depth,delayedDepth,p->x,p->y,p->z);
        line[sizeof(line)-1]=0; coop::logLine(line);
}
#endif
void runNest(NestFn original,TownBase* town,GameData* nest,const Ogre::Vector3* p,Building* inside) {
    const bool inherited=originActive();
    const bool deferred=delayedDepth && !inherited && delayedOrigin(town,nest,p,inside);
#ifdef KENSHICOOP_HARNESS
    if (delayedDepth && !deferred && !inherited) traceDeferredMiss(p);
#endif
    // Consume at the first observed entry, including direct deferred virtual
    // dispatch. Nested implementations inherit the same positive scope.
    if (!deferred) pushOrigin(inherited || !delayedDepth);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    if (depth<=64) {
        environment::NativeNestBinding& binding=scopes[depth-1].nestOrigin;
        if (inherited || deferred) {
            // Never turn a stale queued parent into a newly born incarnation.
            if (binding.object!=town || !currentNestBinding(binding))
                binding=environment::NativeNestBinding();
        } else if (!delayedDepth) captureNestBinding(town,&binding);
    }
    DeferredLineage trace={0};
    if (freshNestTraceEnabled && depth<=64) {
        const DWORD error=GetLastError(); const unsigned int mxcsr=_mm_getcsr();
        if (!scopes[depth-1].lineage.occurrence) {
            unsigned h[5]={0};
            if (readObjectHand(town,h)) {
                trace.occurrence=(u64)InterlockedIncrement64(&lineageSequence);
                trace.generation=generation; memcpy(trace.townHand,h,sizeof(h));
                scopes[depth-1].lineage=trace;
            }
        }
        trace=scopes[depth-1].lineage;
        traceRootLineage("nest_enter",trace,0,(inherited?1:0)|(deferred?2:0));
        _mm_setcsr(mxcsr); SetLastError(error);
    }
#endif
    __try { original(town,nest,p,inside); } __finally { popOrigin(); }
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    // The copied key remains safe even if native work retired the root.
    traceRootLineage("nest_return",trace,0,1);
#endif
}
void __fastcall nestEntryHook(TownBase* town,GameData* nest,const Ogre::Vector3* p,Building* inside) {
    runNest(nestEntryOriginal,town,nest,p,inside);
}
void __fastcall nestHook(TownBase* town,GameData* nest,const Ogre::Vector3* p,Building* inside) {
    runNest(nestOriginal,town,nest,p,inside);
}
void __fastcall populateHook(RootObjectFactory* factory,Building* building) {
    // Native layout population is a distinct, proven birth source. Do not
    // enable unverified ground-item categories through this bed-only scope.
    const bool bedsOnly=!originActive() || scopes[depth-1].bedsOnly;
    pushOrigin(true,bedsOnly);
#ifdef KENSHICOOP_HARNESS
    if (depth<=64) scopes[depth-1].source=2;
#endif
#ifdef KENSHICOOP_HARNESS
    TypedSourceReplayPopulation replay={};
    TypedSourceReplayPopulation* previousReplay=typedSourceReplayPopulation;
    const bool replayScope=typedSourceReplayEnabled &&
        GetCurrentThreadId()==typedSourceReplayThread &&
        !InterlockedCompareExchange(&typedSourceReplayAttempted,0,0);
    if (replayScope) {
        replay.world=ou; replay.factory=factory; replay.parent=building; replay.epoch=generation;
        typedSourceReplayPopulation=&replay;
    }
    __try {
        populateOriginal(factory,building);
        if (replayScope && replay.record) runTypedSourceReplay(replay);
    } __finally {
        if (replayScope) {
            typedSourceReplayPopulation=previousReplay;
            delete replay.record;
        }
        popOrigin();
    }
#else
    __try { populateOriginal(factory,building); } __finally { popOrigin(); }
#endif
}
RootObjectFactory::CreatelistItem* __fastcall workCtorHook(RootObjectFactory::CreatelistItem* self,GameData* data,Ogre::Vector3 p,bool active,Faction* owner,Ogre::Quaternion rotation,FactoryCallbackInterface* callback,GameSaveState* save,RootObjectContainer* container,Building* home,float age) {
    RootObjectFactory::CreatelistItem* result=workCtorOriginal(self,data,p,active,owner,rotation,callback,save,container,home,age);
    if (result==self && environmentItemHooksReady())
        environmentFactoryQueued(self,originActive() && !scopes[depth-1].bedsOnly);
    lockRecords(); workTokens.erase(self);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    DeferredLineage trace={0};
#endif
    if (originActive() && result==self) {
        WorkToken t; t.generation=generation; t.data=data; t.save=save; t.callback=callback; t.position=p;
        t.bedsOnly=scopes[depth-1].bedsOnly;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        t.lineage=scopes[depth-1].lineage; trace=t.lineage;
        t.nestOrigin=scopes[depth-1].nestOrigin;
#endif
        workTokens[self]=t;
        // Queued work can outlive its nest scope. Revoke the previous READY
        // before the first bed birth, and fence a census crossing this enqueue.
        readyRegions.clear(); InterlockedIncrement64(&originRevision);
    }
    unlockRecords();
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    traceRootLineage("work_enqueue",trace,self,1);
#endif
    return result;
}
unsigned int captureDelayedToken(TownBase::DelayedSpawnMsg* msg,TownBase* town,GameData* nest,DelayedToken* out) {
    unsigned int proof=0;
    __try {
        if (!msg || !town || !nest) return proof;
        if (msg->nestData==nest) proof|=1;
        if (!msg->item) proof|=2;
        unsigned int actual[5],parent[5]; copyHand(msg->parentTown,parent);
        if (readObjectHand(town,actual) && !memcmp(actual,parent,sizeof(actual))) proof|=4;
        if (_finite(msg->pos.x) && _finite(msg->pos.y) && _finite(msg->pos.z)) proof|=8;
        if (proof!=15) return proof;
        out->generation=generation; out->town=town; out->nest=nest; out->position=msg->pos;
        memcpy(out->townHand,parent,sizeof(parent)); copyHand(msg->insideBuilding,out->inside);
        out->active=false;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        out->diagnosticOccurrence=freshNestTraceEnabled?(u64)InterlockedIncrement64(&lineageSequence):0;
        out->diagnosticActivated=false;
        captureNestBinding(town,&out->nestOrigin);
#endif
    } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return proof;
}
bool delayedPayloadMatches(const DelayedToken* token,TownBase::DelayedSpawnMsg* msg) {
    __try {
        unsigned int parent[5],actual[5],inside[5];
        copyHand(msg->parentTown,parent); copyHand(msg->insideBuilding,inside);
        return msg->nestData==token->nest && !msg->item && samePosition(msg->pos,token->position) &&
            !memcmp(inside,token->inside,sizeof(inside)) &&
            !memcmp(parent,token->townHand,sizeof(parent)) &&
            readObjectHand(token->town,actual) && !memcmp(actual,parent,sizeof(actual));
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
TownBase::DelayedSpawnMsg* __fastcall delayedCtorHook(TownBase::DelayedSpawnMsg* self,TownBase* town,GameData* nest,const Ogre::Vector3* p,const hand* inside) {
    TownBase::DelayedSpawnMsg* result=delayedCtorOriginal(self,town,nest,p,inside);
    DelayedToken token;
    const unsigned int proof=captureDelayedToken(self,town,nest,&token);
#ifdef KENSHICOOP_HARNESS
    char line[160]; _snprintf(line,sizeof(line)-1,
        "[procworld] DELAYED_BIRTH proof=%u returnSelf=%d generation=%u",
        proof,result==self?1:0,generation);
    line[sizeof(line)-1]=0; coop::logLine(line);
#endif
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    if (proof==15) traceRootLineage("delayed_birth",delayedLineage(token,self),0,proof);
#endif
    lockRecords(); delayedTokens.erase(self);
    // The observed native constructor and its initialized payload establish
    // provenance. A C++ constructor's return register is not a lifetime token.
    if (proof==15) {
        delayedTokens[self]=token;
        readyRegions.clear(); InterlockedIncrement64(&originRevision);
    }
    unlockRecords(); return result;
}
void prepareDelayedTokens() {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    DeferredLineage activated[64],overflow={0}; unsigned activatedCount=0; bool truncated=false;
#endif
    lockRecords();
    for (std::map<void*,DelayedToken>::iterator it=delayedTokens.begin();it!=delayedTokens.end();++it) {
        DelayedToken& token=it->second; token.active=false;
        if (token.generation!=generation) continue;
        for (unsigned int i=0;i<delayedQueue->size();++i) {
            TownBase::DelayedSpawnMsg* msg=(*delayedQueue)[i];
            if (msg!=it->first) continue;
            token.active=delayedPayloadMatches(&token,msg);
        }
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        if (freshNestTraceEnabled && token.active && !token.diagnosticActivated) {
            token.diagnosticActivated=true;
            if (activatedCount<64) activated[activatedCount++]=delayedLineage(token,it->first);
            else { truncated=true; overflow=delayedLineage(token,it->first); }
        }
#endif
    }
    unlockRecords();
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    for (unsigned i=0;i<activatedCount;++i) traceRootLineage("delayed_active",activated[i],0,1);
    if (truncated) traceRootLineage("activation_truncated",overflow,0,64);
#endif
}
int __fastcall delayedChecksHook() {
    if (!delayedDepth) prepareDelayedTokens();
    ++delayedDepth; int result=0;
    __try { result=delayedChecksOriginal(); } __finally { --delayedDepth; }
    return result;
}
bool regionReady(i32 x,i32 z) {
    lockRecords(); std::map<std::pair<i32,i32>,bool>::const_iterator it=readyRegions.find(std::make_pair(x,z));
    bool ready=it!=readyRegions.end() && it->second; unlockRecords(); return ready;
}
bool workMatches(const WorkToken* token,RootObjectFactory::CreatelistItem* work) {
    __try { return token->generation==generation && token->data==work->data && token->save==work->saveState && token->callback==work->callbackObject && samePosition(token->position,work->position); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool interactionAllowed(UseableStuff* bed) {
    if (!joinWorld) return true;
    __try {
        GameData* data=bed->getGameData();
        if (!data || data->stringID!=campSid || bed->specialFunction!=BF_BED) return true;
        i32 x,z; if (!proceduralRegionAtObject(bed,&x,&z)) return false;
        if (!procedural::managedBedRegion(x,z)) return true;
        if (bed->owner && bed->owner->isPlayer) return true;
        unsigned int h[5]; Journal j;
        if (!readObjectHand(bed,h)) return false;
        bool traced=currentJournal(bed,h,&j);
        if (!traced) return false;
        // A saved bed may be adopted by the HOST snapshot; restoration alone
        // cannot authorize use before this region has actually reconciled.
        return regionReady(x,z);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool __fastcall operateHook(UseableStuff* self,const hand* h) { return interactionAllowed(self) && operateOriginal(self,h); }
bool __fastcall couldOperateHook(UseableStuff* self,const hand* h) { return interactionAllowed(self) && couldOperateOriginal(self,h); }
void __fastcall bedModeHook(Character* character,bool on,UseableStuff* bed) {
    if (!on || (bed && interactionAllowed(bed))) bedModeOriginal(character,on,bed);
}
bool hook(intptr_t address,void* replacement,void** original) { return *original || (address && KenshiLib::AddHook(address,replacement,original)==KenshiLib::SUCCESS && *original); }
bool installNativeItemAssociationSeh() {
    __try {
        const intptr_t itemAddress=KenshiLib::GetRealAddress(static_cast<
            GameData* (Item::*)(GameDataContainer*,itemType)>(&Item::_NV__serialise));
        const bool supported=nativeItemAssociationAddressSupported(itemAddress);
#ifdef KENSHICOOP_HARNESS
        const intptr_t physicalAddress=KenshiLib::GetRealAddress(&Item::_NV_isPhysical);
        const intptr_t groundAddress=KenshiLib::GetRealAddress(&InventoryItemBase::onGround);
        nativeItemPhysical=nativeItemAssociationAddressSupported(physicalAddress)?
            (NativeItemPhysicalFn)physicalAddress:0;
        nativeItemOnGround=nativeItemAssociationAddressSupported(groundAddress)?
            (NativeItemOnGroundFn)groundAddress:0;
#endif
        const bool installed=supported &&
            hook(itemAddress,(void*)&nativeItemSerialiseHook,(void**)&nativeItemSerialiseOriginal);
#ifdef KENSHICOOP_HARNESS
        char line[384];_snprintf(line,sizeof(line)-1,
            "[environment-native] NativeSerializedItemAssociation hookSupported=%d installed=%d nativePhysicalSupported=%d onGroundSupported=%d observeOnly=1 ack=0 eventCap=8 textByteCap=160",
            supported?1:0,installed?1:0,nativeItemPhysical?1:0,nativeItemOnGround?1:0);
        line[sizeof(line)-1]=0;coop::logLine(line);
#else
        if (!installed) coop::logLine("[environment-native] GROUP-SAVE item membership hook unavailable");
#endif
        return true;
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void logNativeItemAssociationUnavailableSeh() {
    __try {
        coop::logLine("[environment-native] NativeSerializedItemAssociation unavailable=observer_install_exception observeOnly=1 ack=0 eventCap=8");
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {}
}
void installNativeItemAssociation() {
    bool completed=false;
    try { completed=installNativeItemAssociationSeh(); } catch (...) {}
    if (!completed) { try { logNativeItemAssociationUnavailableSeh(); } catch (...) {} }
}
// RootObjectBase::serialise has the same native x64 aggregate-return ABI as
// bedSerialiseHook: RCX=receiver, RDX=caller-owned output, then save arguments.
typedef GameSaveState* (__fastcall* ObservedGroupSerialiseFn)(RootObjectBase*,
    GameSaveState*,GameDataContainer*,GameData*,PosRotPair*);
ObservedGroupSerialiseFn observedGroupSerialiseOriginal=0;
volatile LONG observedGroupSerialiseInstall=0,observedContainerSaveInstall=0;
// SDK bool member return on x64: RCX=container, RDX=&filename, R8=moreData.
typedef bool (__fastcall* ObservedContainerSaveFn)(GameDataContainer*,const std::string&,Serialisable*);
ObservedContainerSaveFn observedContainerSaveOriginal=0;
#ifdef KENSHICOOP_HARNESS
volatile LONG observedGroupSerialiseSamples=0,observedContainerSaveSamples=0;
#endif
struct ObservedGroupSave {
    unsigned int generation,hand[5];
    GameData* base;
    float x,y,z,savedX,savedY,savedZ;
    bool current,outputMatches,sourceMatches,collectionMatches,textComplete,firstTime;
    char sid[128],source[128],uid[128];
};
bool groupSaveText(char out[128],const std::string& value) {
    if (value.empty() || value.size()>=128 || memchr(value.data(),0,value.size())) return false;
    memcpy(out,value.data(),value.size());out[value.size()]=0;return true;
}
void captureObservedGroupSave(RootObjectBase* object,GameSaveState* output,
        GameSaveState* returned,GameDataContainer* container,GameData* collection,
        ObservedGroupSave* out,bool after) {
    const bool beforeCurrent=out->current;
    if (after) out->current=false;
    __try {
        if (!object || object->getDataType()!=ITEM_PLACEMENT_GROUP) return;
        const hand& h=object->getHandle();
        if (h.isNull() || h.getRootObjectBase()!=object) return;
        unsigned int words[5]={(unsigned int)h.type,h.container,h.containerSerial,h.index,h.serial};
        GameData* data=object->getGameData();
        if (!data || data->type!=ITEM_PLACEMENT_GROUP) return;
        if (!after) {
            out->generation=groundItemIdentityGeneration();
            out->base=data;
            memcpy(out->hand,words,sizeof(words));
            out->x=object->pos.x;out->y=object->pos.y;out->z=object->pos.z;
            out->textComplete=groupSaveText(out->sid,data->stringID);
            out->current=true;return;
        }
        out->current=beforeCurrent && out->generation && out->generation==groundItemIdentityGeneration() &&
            data==out->base && !memcmp(out->hand,words,sizeof(words)) && data->stringID==out->sid;
        out->outputMatches=output && returned==output;
        if (!out->outputMatches) return;
        out->sourceMatches=container && output->dataSource==container &&
            output->baseData==data && output->instance;
        out->firstTime=output->firstTime;
        out->savedX=output->pos.x;out->savedY=output->pos.y;out->savedZ=output->pos.z;
        out->textComplete=groupSaveText(out->uid,output->instanceID) && out->textComplete;
        if (collection && container && collection->type==INSTANCE_COLLECTION &&
                collection->getSourceContainer()==container) {
            const auto member=collection->instances.find(output->instanceID);
            out->collectionMatches=member!=collection->instances.end() &&
                &member->second==output->instance && member->second.refID==data->stringID;
        }
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        out->current=false;
    }
}
#ifdef KENSHICOOP_HARNESS
void captureObservedGroupWriterName(GameDataContainer* container,ObservedGroupSave* out) {
    __try { if (container) groupSaveText(out->source,container->name); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {}
}
#endif
// Observation failures poison only the pending alias transaction. The engine's
// arguments, return values and native exception unwinding remain untouched.
void rejectObservedGroupSaveSeh() {
    __try { rejectNativeEnvironmentGroupSavedAliases(); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {}
}
void rejectObservedGroupSave() {
    try { rejectObservedGroupSaveSeh(); } catch (...) {}
}
bool observedGroupAliasesActiveSeh() {
    __try { return nativeEnvironmentGroupSavedAliasesActive(); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        rejectObservedGroupSave();return false;
    }
}
bool observedGroupAliasesActive() {
    try { return observedGroupAliasesActiveSeh(); }
    catch (...) { rejectObservedGroupSave();return false; }
}
void stageObservedGroupSaveSeh(RootObjectBase* object,GameDataContainer* container,
        const ObservedGroupSave& observed) {
    __try {
        stageNativeEnvironmentGroupSavedIdentity(object,observed.hand,observed.generation,
            container,observed.sid,observed.uid,observed.current && observed.outputMatches &&
            observed.sourceMatches && observed.collectionMatches && observed.textComplete);
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        rejectObservedGroupSave();
    }
}
GameSaveState* forwardObservedGroupSerialise(RootObjectBase* object,GameSaveState* output,
        GameDataContainer* container,GameData* collection,PosRotPair* offset,bool collect) {
    GameSaveState* returned=0;bool completed=false;
    __try {
        returned=observedGroupSerialiseOriginal(object,output,container,collection,offset);
        completed=true;
    } __finally {
        if (collect && !completed) rejectObservedGroupSave();
    }
    return returned;
}
GameSaveState* __fastcall observedGroupSerialiseHook(RootObjectBase* object,
        GameSaveState* output,GameDataContainer* container,GameData* collection,PosRotPair* offset) {
    // Plugin-owned capsule saves are not persisted world-save evidence.
    if (nativeGroupSaveSpan)
        return observedGroupSerialiseOriginal(object,output,container,collection,offset);
    const bool collect=observedGroupAliasesActive();
    bool diagnostic=false;
#ifdef KENSHICOOP_HARNESS
    if (InterlockedCompareExchange(&observedGroupSerialiseSamples,0,0)<512 &&
            InterlockedIncrement(&observedGroupSerialiseSamples)<=512) diagnostic=true;
#endif
    if (!collect && !diagnostic)
        return observedGroupSerialiseOriginal(object,output,container,collection,offset);
    ObservedGroupSave observed={};
    try { captureObservedGroupSave(object,0,0,0,0,&observed,false); }
    catch (...) { observed.current=false;if (collect) rejectObservedGroupSave(); }
    GameSaveState* returned=forwardObservedGroupSerialise(object,output,container,collection,offset,collect);
    try {
        captureObservedGroupSave(object,output,returned,container,collection,&observed,true);
        if (collect) stageObservedGroupSaveSeh(object,container,observed);
    } catch (...) { if (collect) rejectObservedGroupSave(); }
#ifdef KENSHICOOP_HARNESS
    if (diagnostic) {
        try {
            captureObservedGroupWriterName(container,&observed);
            char line[1536];_snprintf(line,sizeof(line)-1,
                "[environment-native] GROUP-ENGINE-SAVE observeOnly=1 generation=%u hand=%u,%u,%u,%u,%u "
                "sid='%.127s' pos=%.9g,%.9g,%.9g savedPos=%.9g,%.9g,%.9g source='%.127s' uid='%.127s' "
                "current=%d outputMatches=%d sourceMatches=%d collectionMatches=%d textComplete=%d firstTime=%d "
                "offsetPresent=%d cap=512 admission=unchanged ack=0",
                observed.generation,observed.hand[0],observed.hand[1],observed.hand[2],observed.hand[3],observed.hand[4],
                observed.sid,observed.x,observed.y,observed.z,observed.savedX,observed.savedY,observed.savedZ,
                observed.source,observed.uid,observed.current?1:0,observed.outputMatches?1:0,
                observed.sourceMatches?1:0,observed.collectionMatches?1:0,observed.textComplete?1:0,
                observed.firstTime?1:0,offset?1:0);
            line[sizeof(line)-1]=0;coop::logLine(line);
        } catch (...) {}
    }
#endif
    return returned;
}
bool captureObservedSaveLeaf(const std::string& filename,char leaf[128]) {
    __try {
        // Bound observation only; never truncate, normalize or rewrite the path.
        const size_t length=filename.size();
        if (!length || length>32767 || memchr(filename.data(),0,length)) return false;
        size_t start=length;
        while (start && filename[start-1]!='/' && filename[start-1]!='\\') --start;
        const size_t count=length-start;
        if (!count || count>=128 || memchr(filename.data()+start,':',count)) return false;
        if ((count==1 && filename[start]=='.') ||
                (count==2 && filename[start]=='.' && filename[start+1]=='.')) return false;
        memcpy(leaf,filename.data()+start,count);leaf[count]=0;
        return true;
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool forwardObservedContainerSave(GameDataContainer* container,const std::string& filename,
        Serialisable* moreData,bool collect) {
    bool returned=false,completed=false;
    __try {
        returned=observedContainerSaveOriginal(container,filename,moreData);completed=true;
    } __finally {
        if (collect && !completed) rejectObservedGroupSave();
    }
    return returned;
}
void confirmObservedContainerSaveSeh(GameDataContainer* container,const char* leaf,
        bool succeeded,unsigned int identityGeneration) {
    __try {
        if (!identityGeneration || identityGeneration!=groundItemIdentityGeneration()) {
            rejectObservedGroupSave();return;
        }
        confirmNativeEnvironmentGroupSavedContainer(container,leaf,succeeded);
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        rejectObservedGroupSave();
    }
}
bool __fastcall observedContainerSaveHook(GameDataContainer* container,const std::string& filename,
        Serialisable* moreData) {
    const bool collect=!nativeGroupSaveSpan && observedGroupAliasesActive();
    char leaf[128]={0};bool complete=false;unsigned int identityGeneration=0;
    if (collect) {
        try {
            identityGeneration=groundItemIdentityGeneration();
            complete=captureObservedSaveLeaf(filename,leaf);
            if (!complete) rejectObservedGroupSave();
        } catch (...) { rejectObservedGroupSave(); }
    }
    const bool returned=forwardObservedContainerSave(container,filename,moreData,collect);
    if (collect && complete) {
        try { confirmObservedContainerSaveSeh(container,leaf,returned,identityGeneration); }
        catch (...) { rejectObservedGroupSave(); }
    }
#ifdef KENSHICOOP_HARNESS
    if (collect && InterlockedCompareExchange(&observedContainerSaveSamples,0,0)<512 &&
            InterlockedIncrement(&observedContainerSaveSamples)<=512) {
        try {
            char line[384];_snprintf(line,sizeof(line)-1,
                "[environment-native] GROUP-CONTAINER-SAVE observeOnly=1 container=%p generation=%u "
                "savedFileLeaf='%.127s' leafComplete=%d saveSucceeded=%d cap=512",
                container,identityGeneration,leaf,complete?1:0,returned?1:0);
            line[sizeof(line)-1]=0;coop::logLine(line);
        } catch (...) {}
    }
#endif
    return returned;
}
void installNativeGroupSavedIdentityObserversSeh(RootObjectBase* object) {
    __try {
        if (!object || object->getDataType()!=ITEM_PLACEMENT_GROUP ||
                object->getHandle().getRootObjectBase()!=object) return;
        // Public SDK RootObjectBase::serialise virtual slot, not a guessed
        // concrete function RVA or an assumed BuildingItemGroup memory layout.
        const intptr_t serialiseAddress=(intptr_t)(*reinterpret_cast<void***>(object))[0x88/sizeof(void*)];
        const intptr_t saveAddress=KenshiLib::GetRealAddress(static_cast<
            bool (GameDataContainer::*)(const std::string&,Serialisable*)>(&GameDataContainer::save));
        MEMORY_BASIC_INFORMATION memory={};
        if (!nativeItemAssociationAddressSupported(serialiseAddress) ||
                !VirtualQuery((const void*)serialiseAddress,&memory,sizeof(memory)) ||
                memory.AllocationBase!=GetModuleHandleW(0) || memory.Type!=MEM_IMAGE ||
                !nativeItemAssociationAddressSupported(saveAddress)) return;
        // States: 0 unattempted, 1 installing, 2 installed, 3 failed. Publish
        // readiness only after AddHook supplies each original trampoline.
        if (InterlockedCompareExchange(&observedGroupSerialiseInstall,1,0)==0) {
            const bool installed=hook(serialiseAddress,(void*)&observedGroupSerialiseHook,
                (void**)&observedGroupSerialiseOriginal);
            InterlockedExchange(&observedGroupSerialiseInstall,installed?2:3);
#ifdef KENSHICOOP_HARNESS
            char line[256];_snprintf(line,sizeof(line)-1,
                "[environment-native] GROUP-ENGINE-SAVE-HOOK installed=%d sdkVirtualSlot=136 observeOnly=1 savedAliasProducer=1",
                installed?1:0);
            line[sizeof(line)-1]=0;coop::logLine(line);
#endif
        }
        if (InterlockedCompareExchange(&observedContainerSaveInstall,1,0)==0) {
            const bool installed=hook(saveAddress,(void*)&observedContainerSaveHook,
                (void**)&observedContainerSaveOriginal);
            InterlockedExchange(&observedContainerSaveInstall,installed?2:3);
#ifdef KENSHICOOP_HARNESS
            char line[256];_snprintf(line,sizeof(line)-1,
                "[environment-native] GROUP-CONTAINER-SAVE-HOOK installed=%d typedSDK=1 observeOnly=1 savedAliasProducer=1",
                installed?1:0);
            line[sizeof(line)-1]=0;coop::logLine(line);
#endif
        }
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {}
}
}
void installNativeGroupSavedIdentityObservers(RootObjectBase* object) {
    if (nativeGroupSavedIdentityObserversReady()) return;
    try { installNativeGroupSavedIdentityObserversSeh(object); } catch (...) {}
}
bool nativeGroupSavedIdentityObserversReady() {
    return InterlockedCompareExchange(&observedGroupSerialiseInstall,0,0)==2 &&
        InterlockedCompareExchange(&observedContainerSaveInstall,0,0)==2;
}
bool serialiseNativeEnvironmentGroup(RootObjectBase* object,GameDataContainer* source,
        GameData* collection,GameSaveState** out,NativeEnvironmentGroupSaveWitness* witness) {
    if (!out || !witness) return false;
    *out=0;memset(witness,0,sizeof(*witness));
    if (!object || !source || !collection || !saveStateCtorOriginal || !nativeItemSerialiseOriginal) return false;
    NativeGroupSaveSpan span;
    span.previous=nativeGroupSaveSpan;span.source=source;span.base=object->getGameData();
    span.captured=false;span.observedGroup=object;span.witness=witness;span.witnessValid=true;
#ifdef KENSHICOOP_HARNESS
    span.associationEvents=0;
    span.captureTag=environmentCaptureFailureTag();span.diagnosticStage="begin.group_backreference";
    span.diagnosticFailure=false;memset(&span.diagnosticBefore,0,sizeof(span.diagnosticBefore));
    span.diagnosticType=-1;span.diagnosticMemberCountBefore=0;
#endif
    bool saved=false;
    try { saved=nativeGroupSaveSeh(object,source,collection,out,&span); }
    catch (...) { saved=false; }
    witness->complete=saved && span.captured && *out && span.witnessValid;
    if (saved && span.captured && *out) return true;
    char line[192];_snprintf(line,sizeof(line),
        "[environment-native] GROUP-SAVE failed=identity_guard serialised=%d ctorCaptured=%d envelope=%d ack=0",
        saved?1:0,span.captured?1:0,*out?1:0);coop::logLine(line);
    delete *out;*out=0;
    return false;
}
bool captureNativeSavedNestRestoreInput(void* work,NativeSavedNestRestoreInput* out,const char** reason) {
    const char* rejected=0;bool accepted=false;
    if (!out) { if (reason) *reason="output_absent";return false; }
    memset(out,0,sizeof(*out));
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    __try { accepted=savedNestWorkInput(work,out,&rejected); }
    __except(EXCEPTION_EXECUTE_HANDLER) { rejected="original_work_read_fault"; }
    savedNestSourceLog("original_work",rejected,out);
#else
    rejected="restore_requires_harness_net_diag";
#endif
    if (!accepted) memset(out,0,sizeof(*out));
    if (reason) *reason=rejected;
    return accepted;
}
void proceduralFactoryProcessSeamReady(bool ready) { processSeam=ready; }
bool proceduralBedTemplate(const char* sid) { return sid && strcmp(sid,campSid)==0; }
int proceduralBedOrigin(const unsigned int h[5]) {
    if (!lockInitialized || !h || h[0]!=(unsigned int)BUILDING) return -1;
    __try {
        RootObject* object=resolveObjectByHand(h); unsigned int actual[5];
        if (!object || !readObjectHand(object,actual) || memcmp(actual,h,20)!=0) return -1;
        Building* bed=static_cast<Building*>(object);
        GameData* data=bed->getGameData();
        if (!data) return -1;
        if (data->stringID!=campSid || bed->specialFunction!=BF_BED) return 0;
        // Ownership can be assigned after the native factory returns.
        if (bed->owner && bed->owner->isPlayer) return 0;
        Journal record;
        return currentJournal(bed,h,&record)?(record.generated?1:0):-1;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
void proceduralFactoryWorkEnter(void* opaque) {
    bool generated=false;
    bool bedsOnly=originActive() && scopes[depth-1].bedsOnly;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    DeferredLineage trace={0};
    environment::NativeNestBinding queuedOrigin;
#endif
    if (lockInitialized) {
        RootObjectFactory::CreatelistItem* work=static_cast<RootObjectFactory::CreatelistItem*>(opaque);
        lockRecords(); std::map<void*,WorkToken>::iterator it=workTokens.find(work);
        if (it!=workTokens.end()) {
            const WorkToken& t=it->second;
            generated=workMatches(&t,work);
            if (generated) bedsOnly=t.bedsOnly;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
            if (generated) trace=t.lineage;
            if (generated) queuedOrigin=t.nestOrigin;
#endif
            workTokens.erase(it);
        }
        pushOrigin(generated || originActive(),bedsOnly);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        if (generated && depth<=64) scopes[depth-1].lineage=trace;
#endif
        unlockRecords();
#ifdef KENSHICOOP_HARNESS
        captureWorkScope(work);
#endif
    } else pushOrigin(false);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    if (depth<=64) {
        scopes[depth-1].nestOrigin=environment::NativeNestBinding();
        if (generated && currentNestBinding(queuedOrigin))
            scopes[depth-1].nestOrigin=queuedOrigin;
    }
    traceRootLineage("work_enter",trace,opaque,generated?1:0);
#endif
}
void proceduralFactoryWorkLeave() { popOrigin(); }
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
unsigned int nativeFreshNestSelectionSequence() { return freshNestCreateSequence; }
bool readProceduralNestChildBinding(void* opaque,environment::NativeNestBinding* out) {
    if (!out) return false;
    *out=environment::NativeNestBinding();
    if (!opaque || !lockInitialized) return false;
    const DWORD error=GetLastError();const unsigned csr=_mm_getcsr();
    bool found=false;
    __try {
        Building* building=static_cast<Building*>(opaque);
        unsigned h[5]={0};environment::NativeNestBinding parent;
        GameData* recipe=building->getGameData();
        if (recipe && !(building->owner && building->owner->isPlayer) &&
            readObjectHand(building,h) && h[0]==(unsigned)BUILDING &&
            resolveObjectByHand(h)==building) {
            lockRecords();
            const bool recorded=nestChildOrigins.read(generation,h,building,recipe,&parent);
            unlockRecords();
            if (recorded && nestBindingParent(parent,building)) {
                *out=parent;found=true;
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    _mm_setcsr(csr);SetLastError(error);
    if (!found) *out=environment::NativeNestBinding();
    return found;
}
void forgetProceduralNestChildOrigin(const void* object) {
    if (!object || !lockInitialized) return;
    const DWORD error=GetLastError();const unsigned csr=_mm_getcsr();
    lockRecords();nestChildOrigins.invalidate(object);unlockRecords();
    _mm_setcsr(csr);SetLastError(error);
}
#endif
bool proceduralEnvironmentGenerationActive() {
    return lockInitialized && originActive() && !scopes[depth-1].bedsOnly;
}
bool installProceduralWorldHooks() {
    if (hooksInstalled) return proceduralWorldHooksReady();
    if (!lockInitialized) {
        InitializeCriticalSection(&recordsLock);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        nestChildOrigins.reset(generation);
#endif
        lockInitialized=true;
    }
    if (!installNativeWorldItemLifetimeObservers())
        coop::logLine("[environment-native] native lifetime observers unavailable; complete global census blocked");
#ifdef KENSHICOOP_HARNESS
    char trace[4]={0};
    subsetTraceEnabled=GetEnvironmentVariableA("KENSHICOOP_BED_TASK_TRACE",trace,sizeof(trace))==1 && trace[0]=='1';
#if defined(KENSHICOOP_NET_DIAG)
    char restore[4]={0};
    savedNestRestoreEnabled=GetEnvironmentVariableA("KENSHICOOP_ENV_NEST_RESTORE_SAVED_Y",restore,sizeof(restore))==1 &&
        restore[0]=='1';
    char freshTrace[4]={0};
    freshNestTraceEnabled=GetEnvironmentVariableA("KENSHICOOP_ENV_NEST_RESOLVE_TRACE",
        freshTrace,sizeof(freshTrace))==1 && freshTrace[0]=='1';
#endif
#endif
    if (!g_createBldgOrig) return false;
    if (!delayedQueue && !resolveDeferredQueue()) {
        coop::logLine("[procworld] unsupported native deferred queue accessors; procedural readiness blocked");
        return false;
    }
    // Resolve typed SDK members; Steam/GOG address translation belongs to KenshiLib.
    const intptr_t entryAddress=KenshiLib::GetRealAddress(&TownBase::_NV_nestUpThisSpot);
    const intptr_t nestedAddress=KenshiLib::GetRealAddress(&TownBase::_NV__nestUpThisSpot);
    bool ok=entryAddress!=nestedAddress &&
        hook(entryAddress,(void*)&nestEntryHook,(void**)&nestEntryOriginal);
    ok=hook(nestedAddress,(void*)&nestHook,(void**)&nestOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(&RootObjectFactory::populateBuilding),(void*)&populateHook,(void**)&populateOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(&RootObjectFactory::CreatelistItem::_CONSTRUCTOR),(void*)&workCtorHook,(void**)&workCtorOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(static_cast<TownBase::DelayedSpawnMsg* (TownBase::DelayedSpawnMsg::*)(TownBase*,GameData*,const Ogre::Vector3&,const hand&)>(&TownBase::DelayedSpawnMsg::_CONSTRUCTOR)),(void*)&delayedCtorHook,(void**)&delayedCtorOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(&TownBase::delayedSpawningChecks),(void*)&delayedChecksHook,(void**)&delayedChecksOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(&UseableStuff::_NV_tryOperate),(void*)&operateHook,(void**)&operateOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(&UseableStuff::_NV_couldIOperate),(void*)&couldOperateHook,(void**)&couldOperateOriginal) && ok;
    ok=hook(KenshiLib::GetRealAddress(&Character::setBedMode),(void*)&bedModeHook,(void**)&bedModeOriginal) && ok;
    // The group save bridge needs this typed constructor guard in both builds.
    const intptr_t ctorAddress=KenshiLib::GetRealAddress(static_cast<
        GameSaveState* (GameSaveState::*)(GameDataContainer*,GameData*,GameData*,
            const PosRotPair&,PosRotPair*,InstanceID*)>(&GameSaveState::_CONSTRUCTOR));
    const bool ctorSupported=saveStateCtorAbiSupported(ctorAddress);
    const bool ctorObserved=ctorSupported &&
        hook(ctorAddress,(void*)&saveStateCtorHook,(void**)&saveStateCtorOriginal);
    if (!ctorObserved)
        coop::logLine("[environment-native] GROUP-SAVE constructor hook unavailable; native group save disabled");
    hooksInstalled=ok;
    char line[256];
    _snprintf(line,sizeof(line)-1,
        "[procworld] HOOKS nestEntry=%d nest=%d populate=%d workCtor=%d delayedCtor=%d delayedChecks=%d operate=%d couldOperate=%d bedMode=%d process=%d queue=%p ready=%d",
        nestEntryOriginal!=0,nestOriginal!=0,populateOriginal!=0,workCtorOriginal!=0,delayedCtorOriginal!=0,delayedChecksOriginal!=0,
        operateOriginal!=0,couldOperateOriginal!=0,bedModeOriginal!=0,processSeam?1:0,delayedQueue,proceduralWorldHooksReady()?1:0);
    line[sizeof(line)-1]=0; coop::logLine(line);
    // Positive native membership is required in both builds, not just tracing.
    installNativeItemAssociation();
#ifdef KENSHICOOP_HARNESS
    const ULONG_PTR base=reinterpret_cast<ULONG_PTR>(GetModuleHandleW(0));
    _snprintf(line,sizeof(line)-1,
        "[procworld] NATIVE_ENTRIES nest=%Ix entry=%Ix delayed=%Ix",
        (ULONG_PTR)nestedAddress-base,(ULONG_PTR)entryAddress-base,
        (ULONG_PTR)KenshiLib::GetRealAddress(&TownBase::delayedSpawningChecks)-base);
    line[sizeof(line)-1]=0; coop::logLine(line);
    bool needLoadInstance=subsetTraceEnabled;
#if defined(KENSHICOOP_NET_DIAG)
    needLoadInstance=needLoadInstance || savedNestRestoreEnabled;
#endif
    if (needLoadInstance) {
        const intptr_t instanceAddress=KenshiLib::GetRealAddress(&LoaderAccess::_NV_loadInstance);
        const intptr_t realityAddress=KenshiLib::GetRealAddress(&LoaderAccess::_NV_loadToReality);
        const bool instanceSupported=loadInstanceAbiSupported(instanceAddress,realityAddress);
        loadRealityAddress=instanceSupported?realityAddress:0;
        const bool instanceObserved=instanceSupported &&
            hook(instanceAddress,(void*)&loadInstanceHook,(void**)&loadInstanceOriginal);
        _snprintf(line,sizeof(line)-1,
            "[procworld] LOAD_INSTANCE_SOURCE_HOOK supported=%d installed=%d native=%Ix caller=%Ix observerOnly=1",
            instanceSupported?1:0,instanceObserved?1:0,(ULONG_PTR)instanceAddress-base,
            instanceSupported?(ULONG_PTR)(realityAddress-base+0x40e):0);
        line[sizeof(line)-1]=0;coop::logLine(line);
#if defined(KENSHICOOP_NET_DIAG)
        if (savedNestRestoreEnabled) {
            const bool supported=instanceObserved && (ULONG_PTR)instanceAddress==base+0x36b000 &&
                savedNestRealityAbiSupported(realityAddress);
            const bool installed=supported &&
                hook(realityAddress,(void*)&loadRealityHook,(void**)&loadRealityOriginal);
            _snprintf(line,sizeof(line)-1,
                "[environment-native] NEST-RESTORE-SOURCE-HOOK supported=%d installed=%d native=%Ix outerCaller=93431b",
                supported?1:0,installed?1:0,(ULONG_PTR)realityAddress-base);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
#endif
    }
    if (subsetTraceEnabled) {
        configureTypedSourceReplay();
        const intptr_t saveAddress=KenshiLib::GetRealAddress(&Building::_NV_serialise);
        const bool supported=bedSerialiseAbiSupported(saveAddress);
        const bool observed=supported && hook(saveAddress,(void*)&bedSerialiseHook,(void**)&bedSerialiseOriginal);
        _snprintf(line,sizeof(line)-1,
            "[procworld] SAVE_EDGE_HOOK supported=%d installed=%d native=%Ix observerOnly=1 aggregateResult=explicit_RDX",
            supported?1:0,observed?1:0,(ULONG_PTR)saveAddress-base);
        line[sizeof(line)-1]=0; coop::logLine(line);
        _snprintf(line,sizeof(line)-1,
            "[procworld] SAVE_SOURCE_CTOR_HOOK supported=%d installed=%d native=%Ix result=this",
            ctorSupported?1:0,ctorObserved?1:0,(ULONG_PTR)ctorAddress-base);
        line[sizeof(line)-1]=0; coop::logLine(line);
        const intptr_t loadAddress=KenshiLib::GetRealAddress(&GameSaveState::createFromSerialisedInstanceData);
        const bool loadSupported=loadSourceAbiSupported(loadAddress);
        const bool loadObserved=loadSupported &&
            hook(loadAddress,(void*)&loadSourceHook,(void**)&loadSourceOriginal);
        _snprintf(line,sizeof(line)-1,
            "[procworld] LOAD_SOURCE_CREATE_HOOK supported=%d installed=%d native=%Ix observerOnly=1 result=void",
            loadSupported?1:0,loadObserved?1:0,(ULONG_PTR)loadAddress-base);
        line[sizeof(line)-1]=0; coop::logLine(line);
        const intptr_t factoryAddress=KenshiLib::GetRealAddress(&RootObjectFactory::create);
        const bool factorySupported=typedFactoryAbiSupported(factoryAddress);
        const bool factoryObserved=factorySupported &&
            hook(factoryAddress,(void*)&typedFactoryHook,(void**)&typedFactoryOriginal);
        _snprintf(line,sizeof(line)-1,
            "[procworld] TYPED_FACTORY_HOOK supported=%d installed=%d native=%Ix observerOnly=1 pointerLifetime=invocation_only",
            factorySupported?1:0,factoryObserved?1:0,(ULONG_PTR)factoryAddress-base);
        line[sizeof(line)-1]=0; coop::logLine(line);
    }
#if defined(KENSHICOOP_NET_DIAG)
    if (freshNestTraceEnabled) {
        freshNestTraceImage=base;
        const intptr_t selectorAddress=KenshiLib::GetRealAddress(&RootObjectFactory::chooseDataFromList);
        const bool supported=freshNestSelectorAbiSupported(selectorAddress);
        if (supported && !typedFactoryOriginal) {
            const intptr_t factoryAddress=KenshiLib::GetRealAddress(&RootObjectFactory::create);
            if (typedFactoryAbiSupported(factoryAddress))
                hook(factoryAddress,(void*)&typedFactoryHook,(void**)&typedFactoryOriginal);
        }
        const bool installed=supported && typedFactoryOriginal &&
            hook(selectorAddress,(void*)&freshNestSelectorHook,(void**)&freshNestSelectorOriginal);
        _snprintf(line,sizeof(line)-1,
            "[environment-native] NEST-SOURCE-HOOK supported=%u installed=%u selectorRva=%Ix "
            "selectorCallerRva=8f6543 createCallerRva=8f664b observeOnly=1 authority=none",
            supported?1u:0u,installed?1u:0u,(ULONG_PTR)selectorAddress-base);
        line[sizeof(line)-1]=0;coop::logLine(line);
        if (!installed) freshNestTraceEnabled=false;
    }
#endif
#endif
    return proceduralWorldHooksReady();
}
bool proceduralNativeHooksReady() { return hooksInstalled && processSeam && g_createBldgOrig && delayedQueue; }
bool proceduralWorldHooksReady() { return proceduralNativeHooksReady(); }
bool proceduralRegionGenerationIdle(GameWorld* world,i32 x,i32 z) {
    if (!world || !lockInitialized || !proceduralWorldHooksReady() ||
        InterlockedCompareExchange(&activeScopes,0,0)!=0) return false;
    struct Pending { Ogre::Vector3 position; void* delayed; };
    Pending pending[1024]; unsigned int n=0; bool bounded=true;
    lockRecords();
    for (std::map<void*,WorkToken>::const_iterator it=workTokens.begin();it!=workTokens.end();++it) {
        if (it->second.generation!=generation) continue;
        if (n==1024) { bounded=false; break; }
        pending[n].position=it->second.position; pending[n++].delayed=0;
    }
    if (bounded) for (std::map<void*,DelayedToken>::const_iterator it=delayedTokens.begin();it!=delayedTokens.end();++it) {
        if (it->second.generation!=generation) continue;
        if (n==1024) { bounded=false; break; }
        pending[n].position=it->second.position; pending[n++].delayed=it->first;
    }
    unlockRecords();
    if (!bounded) return false;
    // No native calls while holding the journal lock: native factory code can
    // itself enter these hooks while holding its own registry/queue locks.
    for (unsigned int i=0;i<n;++i) {
        if (pending[i].delayed) {
            bool queued=false;
            for (unsigned int j=0;j<delayedQueue->size();++j)
                if ((*delayedQueue)[j]==pending[i].delayed) { queued=true; break; }
            if (!queued) continue;
        }
        int rx,rz;
        if (!cellAt(world,pending[i].position.x,pending[i].position.z,&rx,&rz) || (rx==x && rz==z)) return false;
    }
    return InterlockedCompareExchange(&activeScopes,0,0)==0;
}
static bool bootstrapNativeQueuesIdle(GameWorld* world,unsigned int* pending) {
    __try {
        if (!world || !world->theFactory || !delayedQueue) return false;
        const unsigned int count=delayedQueue->size(),capacity=delayedQueue->capacity();
        if (pending) *pending=count;
        if (count>capacity || capacity>1048576 || (count && !delayedQueue->valid()) ||
            count || !world->theFactory->todoList.empty() || !world->sysMessageList.empty()) return false;
        return delayedQueue->size()==count && delayedQueue->capacity()==capacity;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool proceduralBootstrapGenerationIdle(GameWorld* world,unsigned int* deferredCount) {
    if (deferredCount) *deferredCount=~0u;
    if (!world || !lockInitialized || !proceduralWorldHooksReady() ||
        InterlockedCompareExchange(&activeScopes,0,0)!=0) return false;
    const u64 revision=proceduralOriginRevision();
    lockRecords();
    const unsigned int currentGeneration=generation;
    bool pending=false;
    for (std::map<void*,WorkToken>::const_iterator it=workTokens.begin();it!=workTokens.end();++it)
        if (it->second.generation==currentGeneration) { pending=true;break; }
    unlockRecords();
    const bool queuesIdle=bootstrapNativeQueuesIdle(world,deferredCount);
    return !pending && queuesIdle && currentGeneration==generation &&
        revision==proceduralOriginRevision() && InterlockedCompareExchange(&activeScopes,0,0)==0;
}
u64 proceduralOriginRevision() { return (u64)InterlockedCompareExchange64(&originRevision,0,0); }
void resetProceduralWorldRecords() {
    if (!lockInitialized) return;
    lockRecords(); ++generation; if (!generation) ++generation;
    journal.clear(); workTokens.clear(); delayedTokens.clear(); readyRegions.clear();
    pendingCreation.active=false;
#ifdef KENSHICOOP_HARNESS
    sourceIdentities.clear();
    InterlockedExchange(&subsetBirthSamples,0); InterlockedExchange(&subsetInputSamples,0);
    InterlockedExchange(&subsetSaveSamples,0);
    InterlockedExchange(&subsetSaveCtorSamples,0);
    InterlockedExchange(&subsetLoadSourceSamples,0);
    InterlockedExchange(&subsetLoadInstanceSamples,0);
    InterlockedExchange(&typedFactorySamples,0);
#endif
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    nestChildOrigins.reset(generation);
    InterlockedExchange(&lineageRows,0); InterlockedExchange64(&lineageSequence,0);
#endif
    InterlockedIncrement64(&originRevision);
    unlockRecords();
}
void setProceduralWorldJoin(bool enabled) {
    if (joinWorld!=enabled) { joinWorld=enabled; clearProceduralRegionReadiness(); }
}
void setProceduralRegionReady(i32 x,i32 z,bool ready) { if (!lockInitialized) return; lockRecords(); readyRegions[std::make_pair(x,z)]=ready; unlockRecords(); }
void clearProceduralRegionReadiness() { if (!lockInitialized) return; lockRecords(); readyRegions.clear(); unlockRecords(); }
ProceduralBedBirth captureProceduralBedBirth(void* save) {
    ProceduralBedBirth birth={}; birth.generation=generation; birth.origin=-1;
#ifdef KENSHICOOP_HARNESS
    birth.saveFlags=0;
    birth.scopeDepth=depth; birth.scopeDelayedDepth=delayedDepth;
    const Origin* capturedScope=depth && depth<=64?&scopes[depth-1]:0;
    birth.scopeGeneration=capturedScope?capturedScope->generation:0;
    birth.scopeSource=capturedScope?capturedScope->source:0;
    birth.scopeGenerated=capturedScope && capturedScope->generated;
    birth.scopeActiveLevel=capturedScope && capturedScope->activeLevel;
    birth.scopeBedsOnly=capturedScope && capturedScope->bedsOnly;
    memset(birth.scopeWorkSid,0,sizeof(birth.scopeWorkSid));
    if (capturedScope) strncpy(birth.scopeWorkSid,capturedScope->workSid,sizeof(birth.scopeWorkSid)-1);
#ifdef KENSHICOOP_NET_DIAG
    if (capturedScope) birth.nestOrigin=capturedScope->nestOrigin;
#endif
#endif
    if (!lockInitialized) return birth;
    __try {
#ifdef KENSHICOOP_HARNESS
        GameSaveState* state=static_cast<GameSaveState*>(save);
        if (state) {
            birth.saveFlags=1|(state->firstTime?2:0)|
                (state->dataSource && !state->dataSource->name.empty()?4:0)|
                (!state->instanceID.empty()?8:0);
        }
#endif
        if (persistedState(static_cast<GameSaveState*>(save))) birth.origin=0;
        else if (originActive()) birth.origin=1;
#ifdef KENSHICOOP_HARNESS
        GameSaveState* input=static_cast<GameSaveState*>(save);
        if (birth.origin<0 && input && input->baseData &&
            (input->baseData->stringID==campSid || (subsetTraceEnabled &&
             diagnosticBedSubset(input->baseData->stringID) && InterlockedIncrement(&subsetInputSamples)<=128))) {
            char line[768];
            _snprintf(line,sizeof(line)-1,
                "[procworld] UNKNOWN_INPUT generation=%u firstTime=%d instance=%d states=%u source='%.160s' sourceBase=%d sourceReadonly=%d instanceId='%.160s' baseSid='%.47s'",
                generation,input->firstTime?1:0,input->instance?1:0,(unsigned int)input->states.size(),
                input->dataSource?input->dataSource->name.c_str():"",
                input->dataSource && input->dataSource->isBaseDatafile?1:0,
                input->dataSource && input->dataSource->readOnly?1:0,input->instanceID.c_str(),input->baseData->stringID.c_str());
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
#endif
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    return birth;
}
#ifdef KENSHICOOP_HARNESS
void captureProceduralBedBirthSource(void* save,void* factoryData,ProceduralBedBirth& birth) {
#ifdef KENSHICOOP_NET_DIAG
    birth.nativeFactoryData=factoryData;
#endif
    captureBirthSource(save,factoryData,birth);
}
bool copyProceduralBedSourceIdentity(const ProceduralBedRead& row,ProceduralBedSourceIdentity* out) {
    return lockInitialized && copySourceIdentity(row,out);
}
#endif
void recordProceduralBedBirth(void* opaque,const ProceduralBedBirth& birth,bool unsafeReferences) {
    if (!lockInitialized || !opaque || birth.generation!=generation) return;
    __try {
        Building* b=static_cast<Building*>(opaque); GameData* data=b->getGameData();
        if (!data) return;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        rememberNestChildBirth(b,birth.nativeFactoryData,birth.generation,birth.nestOrigin);
#endif
#ifdef KENSHICOOP_HARNESS
        if (subsetTraceEnabled && diagnosticBedSubset(data->stringID) && InterlockedIncrement(&subsetBirthSamples)<=128) {
            unsigned int h[5]={0,0,0,0,0}; const bool handRead=readObjectHand(b,h);
            // Bounded source fields; reject a clipped row.
            char line[4096],callers[192]; nativeBirthCallers(callers,sizeof(callers));
            const int lineLength=_snprintf(line,sizeof(line),
                "[procworld] SUBSET_BIRTH generation=%u thread=%lu origin=%d saveFlags=%u sid='%s' function=%u handRead=%d hand=%u.%u.%u.%u.%u "
                "scopeDepth=%u deferredDepth=%u scopeGeneration=%u scopeSource=%u scopeGenerated=%d scopeActiveLevel=%d scopeBedsOnly=%d workSid='%s' ownerPlayer=%d unsafeReferences=%d nativeCallers=%s "
                "refmask=%u sourceReadFlags=%u sourceState=%d sourceInstance=%d sourceContainer=%d sourceBase=%d sourceBaseDatafile=%d sourceReadonly=%d sourceCreated=%d sourceModified=%d "
                "sourceNameLength=%llu sourceNameFlags=%u sourceNameCopied=%u sourceNameHex='%s' "
                "sourceBaseSidLength=%llu sourceBaseSidFlags=%u sourceBaseSidCopied=%u sourceBaseSidHex='%s' "
                "sourceInstanceIdLength=%llu sourceInstanceIdFlags=%u sourceInstanceIdCopied=%u sourceInstanceIdHex='%s' "
                "sourceRefIdLength=%llu sourceRefIdFlags=%u sourceRefIdCopied=%u sourceRefIdHex='%s' collectionMembership=unsupported collectionProof=no_loaded_owner_argument",
                birth.generation,(unsigned long)GetCurrentThreadId(),birth.origin,birth.saveFlags,data->stringID.c_str(),(unsigned int)b->specialFunction,handRead?1:0,
                h[0],h[1],h[2],h[3],h[4],birth.scopeDepth,birth.scopeDelayedDepth,birth.scopeGeneration,birth.scopeSource,
                birth.scopeGenerated?1:0,birth.scopeActiveLevel?1:0,birth.scopeBedsOnly?1:0,birth.scopeWorkSid,
                b->owner && b->owner->isPlayer?1:0,unsafeReferences?1:0,callers,
                birth.factoryReferenceMask,birth.sourceReadFlags,birth.sourceStatePresent?1:0,birth.sourceInstancePresent?1:0,
                birth.sourceContainerPresent?1:0,birth.sourceBasePresent?1:0,birth.sourceBaseDatafile?1:0,birth.sourceReadonly?1:0,
                (int)birth.sourceCreated,(int)birth.sourceModified,
                birth.sourceName.length,birth.sourceName.flags,birth.sourceName.copied,birth.sourceName.hex,
                birth.sourceBaseSid.length,birth.sourceBaseSid.flags,birth.sourceBaseSid.copied,birth.sourceBaseSid.hex,
                birth.sourceInstanceId.length,birth.sourceInstanceId.flags,birth.sourceInstanceId.copied,birth.sourceInstanceId.hex,
                birth.sourceRefId.length,birth.sourceRefId.flags,birth.sourceRefId.copied,birth.sourceRefId.hex);
            if (lineLength>=0 && (size_t)lineLength<sizeof(line)) coop::logLine(line);
            else coop::logLine("[procworld] SUBSET_BIRTH_FORMAT_ERROR bounded row exceeded buffer");
        }
        if (subsetTraceEnabled && diagnosticBedSubset(data->stringID)) noteSourceBirth(b,birth);
#endif
        if (data->stringID!=campSid) return;
        if (birth.origin<0 && !(b->owner && b->owner->isPlayer)) {
#ifdef KENSHICOOP_HARNESS
            char line[512],callers[192]; nativeBirthCallers(callers,sizeof(callers));
            const Origin* scope=depth && depth<=64?&scopes[depth-1]:0;
            _snprintf(line,sizeof(line)-1,
                "[procworld] BIRTH_UNKNOWN saveFlags=%u function=%u nest=%d unsafeReferences=%d depth=%u delayedDepth=%u generation=%u scopeGen=%u scopeSource=%u activeLevel=%d workSid='%s' nativeCallers=%s",
                birth.saveFlags,(unsigned)b->specialFunction,b->isNestItem?1:0,
                unsafeReferences?1:0,depth,delayedDepth,generation,scope?scope->generation:0,
                scope?scope->source:0,scope && scope->activeLevel?1:0,
                scope?scope->workSid:"",callers);
            line[sizeof(line)-1]=0; coop::logLine(line);
#endif
            return;
        }
        Journal j; j.object=b; j.data=data; j.generation=generation; j.replica=false;
        j.generated=birth.origin==1 && !(b->owner && b->owner->isPlayer); j.unsafeReferences=unsafeReferences;
        if (!readObjectHand(b,j.hand) || resolveObjectByHand(j.hand)!=b) return;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        if (depth && depth<=64)
            traceRootLineage("bed_birth",scopes[depth-1].lineage,0,j.generated?1:0,j.hand);
#endif
        lockRecords(); j.id=j.generated?nextJournalId++:0; journal[b]=j; unlockRecords();
        InterlockedIncrement64(&originRevision);
        if (j.generated) { i32 x,z; if (proceduralRegionAtObject(b,&x,&z)) setProceduralRegionReady(x,z,false); else clearProceduralRegionReadiness(); }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
namespace {
bool handEquals(const hand& h,const unsigned int key[5]) { unsigned int got[5]; copyHand(h,got); return memcmp(got,key,20)==0; }
bool taskClear(const Tasker* task,const unsigned int h[5]) { return !task || (!handEquals(task->subject,h) && !handEquals(task->currentSubTarget,h)); }
bool tasksClear(const lektor<Tasker*>& tasks,const unsigned int h[5]) {
    if (tasks.size()>65536) return false;
    for (unsigned int i=0;i<tasks.size();++i) if (!taskClear(tasks[i],h)) return false;
    return true;
}
bool dequeClear(const ActionDeque& tasks,const unsigned int h[5]) {
    if (tasks.list.size()>65536) return false;
    for (std::deque<Tasker*>::const_iterator it=tasks.list.begin();it!=tasks.list.end();++it) if (!taskClear(*it,h)) return false;
    return true;
}
bool characterClear(Character* c,const unsigned int h[5]) {
    if (!c || handEquals(c->inWhat,h) || handEquals(c->_destinationInsideBuilding,h)) return false;
    if (c->body && (handEquals(c->body->target,h) || !taskClear(c->body->currentAction,h))) return false;
    if (!c->ai || !c->ai->taskSystemAI) return false;
    AITaskSytem* t=c->ai->taskSystemAI;
    if (handEquals(t->mainGoalTarget,h) || handEquals(t->currentGoal.subject,h) || handEquals(t->currentGoal.subtarget,h) ||
        !dequeClear(t->orders,h) || !dequeClear(t->actions,h) || !dequeClear(t->actionsTryList,h) ||
        !tasksClear(t->jobs,h) || !tasksClear(t->permajobs,h) || !tasksClear(t->requestsList,h) ||
        !taskClear(t->holdPositionOrders,h) || !taskClear(t->currentlySubTasking,h)) return false;
    if (!taskClear(t->autoSleepTask,h) || !taskClear(t->autoGetupTask,h) || !taskClear(t->autoDitchTask,h) ||
        !taskClear(t->autoSitTask,h) || !taskClear(t->autoEjectEnemiesTask1,h) || !taskClear(t->autoEjectEnemiesTask2,h) ||
        handEquals(c->ai->centerOfMovementTarget,h)) return false;
    for (int i=0;i<5;++i) if (!tasksClear(t->goals[i],h) || !tasksClear(t->squadAIPackage[i],h)) return false;
    for (unsigned int i=0;i<t->slaveJobs.size();++i) if (!t->slaveJobs[i] || handEquals(t->slaveJobs[i]->subject,h)) return false;
    typedef std::map<float,Tasker*,std::less<float>,Ogre::STLAllocator<std::pair<float const,Tasker*>,Ogre::GeneralAllocPolicy> > OrderedTasks;
    for (OrderedTasks::const_iterator it=t->orderedGoals.begin();it!=t->orderedGoals.end();++it)
        if (!taskClear(it->second,h)) return false;
    typedef std::map<TaskMatch,TargetWithScore,std::less<TaskMatch>,Ogre::STLAllocator<std::pair<TaskMatch const,TargetWithScore>,Ogre::GeneralAllocPolicy> > TargetCache;
    for (TargetCache::const_iterator it=c->ai->resultsCache.targetFindersCache.begin();it!=c->ai->resultsCache.targetFindersCache.end();++it)
        if (handEquals(it->first.subject,h) || handEquals(it->first.subtarget,h) || handEquals(it->second.target,h)) return false;
    typedef std::map<GameData*,hand,std::less<GameData*>,std::allocator<std::pair<GameData* const,hand> > > ResourceCache;
    for (ResourceCache::const_iterator it=c->ai->resultsCache.resourceSourceCache.begin();it!=c->ai->resultsCache.resourceSourceCache.end();++it)
        if (handEquals(it->second,h)) return false;
    return true;
}
bool eligibleBed(GameWorld* world,Building* bed,const unsigned int h[5]
#ifdef KENSHICOOP_HARNESS
        ,const char** blocker=0
#endif
        ) {
    // One predicate sequence for both builds; diagnostics never evaluate a
    // later guard after rejection (notably native occupant/faction calls).
#ifdef KENSHICOOP_HARNESS
#define PROC_BED_GUARD(condition,reason) do { if (condition) { if (blocker) *blocker=reason; return false; } } while (0)
#else
#define PROC_BED_GUARD(condition,reason) do { if (condition) return false; } while (0)
#endif
    PROC_BED_GUARD(!proceduralWorldHooksReady(),"hooks_not_ready");
    PROC_BED_GUARD(bed->classType!=BCTYPE_USABLE,"type_not_usable");
    PROC_BED_GUARD(bed->getInventory(),"inventory_present");
    PROC_BED_GUARD(bed->myInterior,"interior_present");
    PROC_BED_GUARD(bed->isFurnitureOf,"furniture_parent_present");
    PROC_BED_GUARD(!world->player,"player_missing");
    PROC_BED_GUARD(!g_playerFactionFn,"player_faction_hook_missing");
    PROC_BED_GUARD(bed->owner==g_playerFactionFn(world->player),"player_faction");
    UseableStuff* use=static_cast<UseableStuff*>(bed);
    PROC_BED_GUARD(!use->currentOperators.empty(),"operators_present");
    PROC_BED_GUARD(use->getOccupant().index,"occupant_index_present");
    PROC_BED_GUARD(use->getOccupant().serial,"occupant_serial_present");
    i32 x,z; PROC_BED_GUARD(!proceduralRegionAtObject(bed,&x,&z),"region_unavailable");
    PROC_BED_GUARD(!world->theFactory,"factory_missing");
    PROC_BED_GUARD(!world->theFactory->todoList.empty(),"factory_queue_nonempty");
    PROC_BED_GUARD(!world->sysMessageList.empty(),"system_messages_nonempty");
#undef PROC_BED_GUARD
    return true;
}
bool safeBed(GameWorld* world,Building* bed,const unsigned int h[5]) {
    if (!eligibleBed(world,bed,h)) return false;
    const ogre_unordered_set<Character*>::type& characters=world->charUpdateListMain;
    const size_t before=characters.size();
    for (ogre_unordered_set<Character*>::type::const_iterator it=characters.begin();it!=characters.end();++it)
        if (!characterClear(*it,h)) return false;
    for (ogre_unordered_map<hand,Character*>::type::const_iterator it=world->deathParade.begin();it!=world->deathParade.end();++it)
        if (!characterClear(it->second,h)) return false;
    if (before!=characters.size() || !world->sysMessageList.empty()) return false;
    return proceduralLoadedReferencesClear(world,bed);
}
}
bool proceduralCharacterReferencesClear(void* character,const unsigned int h[5]) {
    __try { return characterClear(static_cast<Character*>(character),h); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool readProceduralBedNative(GameWorld* world,void* opaque,ProceduralBedRead* out) {
    if (!world || !opaque || !out || !lockInitialized) return false;
    __try {
        Building* b=static_cast<Building*>(opaque); memset(out,0,sizeof(*out));
        if (!readObjectHand(b,out->hand) || resolveObjectByHand(out->hand)!=b) return false;
        if (world->getIsInKillList(b)) return false;
        ProceduralObject& o=out->object; GameData* data=b->getGameData();
        if (!data || !text(o.sid,data->stringID)) return false;
        o.category=PROC_CATEGORY_CAMP_BED;
        Ogre::Vector3 p=b->getPosition(); o.x=p.x; o.y=p.y; o.z=p.z;
        const Ogre::Quaternion rotation=b->getOrientation();
        o.heading=rotation.getYaw().valueRadians();
        o.rotationX=rotation.x; o.rotationY=rotation.y; o.rotationZ=rotation.z; o.rotationW=rotation.w;
        if (!_finite(o.x) || !_finite(o.y) || !_finite(o.z) || !_finite(o.heading) ||
            !_finite(o.rotationX) || !_finite(o.rotationY) || !_finite(o.rotationZ) || !_finite(o.rotationW)) return false;
        o.floor=b->floorNum; o.buildingFunction=(u32)b->specialFunction;
        o.stateFlags=(b->_buildState.isComplete?PROC_COMPLETE:0)|(b->_buildState.isPaused?PROC_PAUSED:0)|(b->_buildState.isDismantled?PROC_DISMANTLED:0)|(b->isNestItem?PROC_NEST:0);
        o.constructionProgress=b->_buildState.constructionProgress;
        if (!_finite(o.constructionProgress)) return false;
        if (b->isOutsideFurniture) o.flags|=PROC_OUTSIDE;
        if (b->owner) { o.flags|=PROC_OWNER; GameData* owner=b->owner->getData(); if (!owner || !text(o.ownerSid,owner->stringID)) return false; }
        unsigned int townHand[5]; copyHand(b->_town,townHand);
        if (!nativeNullParent(townHand)) {
            if (townHand[0]!=(unsigned int)TOWN && townHand[0]!=(unsigned int)NEST) return false;
            o.flags|=PROC_TOWN;
            if (!anchor(proceduralParent(world,townHand,true),o.townSid,&o.townX,&o.townY,&o.townZ)) return false;
        }
        unsigned int insideHand[5]; copyHand(b->isInsideBuilding,insideHand);
        if (!nativeNullParent(insideHand)) {
            if (insideHand[0]!=(unsigned int)BUILDING) return false;
            o.flags|=PROC_INSIDE;
            if (!anchor(proceduralParent(world,insideHand,true),o.insideSid,&o.insideX,&o.insideY,&o.insideZ)) return false;
        }
        Journal j;
#ifdef KENSHICOOP_HARNESS
        out->creationUnsafe=-1;
        out->removalBlocker="non_generated_protection";
#endif
        if (!(b->owner && b->owner->isPlayer) && data->stringID==campSid && b->specialFunction==BF_BED && currentJournal(b,out->hand,&j)) {
            o.id=j.id; out->procedural=j.generated; out->replica=j.replica;
            out->saved=!j.generated && !j.replica;
#ifdef KENSHICOOP_HARNESS
            out->creationUnsafe=j.unsafeReferences?1:0;
            if (out->procedural)
                out->removalBlocker=j.unsafeReferences?"creation_unsafe_references":"none";
#endif
        }
        out->safeToRemove=out->procedural && !j.unsafeReferences && eligibleBed(world,b,out->hand
#ifdef KENSHICOOP_HARNESS
            ,&out->removalBlocker
#endif
            );
#ifdef KENSHICOOP_HARNESS
        if (subsetTraceEnabled && diagnosticBedSubset(data->stringID)) {
            captureBedIdentity(b,out);
            captureParentIdentity(world,b,out);
            rememberSourceFrame(*out);
        }
#endif
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool adoptSavedProceduralBed(GameWorld* world,const unsigned int h[5],const ProceduralObject& wanted) {
    if (!world || !h || !lockInitialized || !procedural::validObject(wanted)) return false;
    RootObject* object=resolveObjectByHand(h);
    ProceduralBedRead row;
    if (!readProceduralBedNative(world,object,&row) || row.procedural ||
        (!row.saved && !row.replica) || !procedural::sameObject(row.object,wanted)) return false;
    lockRecords();
    std::map<Building*,Journal>::iterator it=journal.find(static_cast<Building*>(object));
    const bool current=it!=journal.end() && it->second.generation==generation &&
        memcmp(it->second.hand,h,sizeof(it->second.hand))==0 && !it->second.generated;
    const bool changed=current && !it->second.replica;
    if (current) it->second.replica=true;
    unlockRecords();
    if (changed) InterlockedIncrement64(&originRevision);
    // This changes only bookkeeping; generated stays false, so even an adopted
    // saved bed cannot pass the native destruction preflight.
    return current;
}
bool removeProceduralBed(GameWorld* world,const unsigned int h[5]) {
    if (!world || !h || h[0]!=(unsigned int)BUILDING) return false;
    ProceduralBedRead row; RootObject* object=resolveObjectByHand(h);
    if (!readProceduralBedNative(world,object,&row) || !row.procedural || !row.safeToRemove) return false;
    i32 x,z;
    if (!proceduralRegionAtObject(object,&x,&z) || !procedural::managedBedRegion(x,z)) return false;
    __try { if (!safeBed(world,static_cast<Building*>(object),h)) return false; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    return destroyBuildingByHand(world,h);
}
static Faction* proceduralOwner(GameWorld* world,const char* sid) {
    std::string value(sid);
    Faction* owner=factionBySidGuarded(world,&value);
    if (owner && owner->getData() && owner->getData()->stringID==value)
        return owner->isPlayer?0:owner;
    return 0; // Never substitute the native "nofac" lookup fallback.
}
namespace {
bool proceduralBedPlacement(GameWorld* world,const ProceduralObject& object,
        TownBase** town,Building** inside,i32* rx,i32* rz,const char** failureReason) {
#define PROC_PLACEMENT_REQUIRE(condition,reason) do { if (!(condition)) { if (failureReason) *failureReason=reason; return false; } } while (0)
    *town=0; *inside=0;
    PROC_PLACEMENT_REQUIRE(world && proceduralWorldHooksReady() && procedural::validObject(object) &&
        strcmp(object.sid,campSid)==0 && object.buildingFunction==(u32)BF_BED,"placement/invalid");
    const char* sid[2]={object.townSid,object.insideSid};
    const float x[2]={object.townX,object.insideX},y[2]={object.townY,object.insideY},z[2]={object.townZ,object.insideZ};
    for (int parent=0;parent<2;++parent) {
        if (!(object.flags&(parent?PROC_INSIDE:PROC_TOWN))) continue;
        RootObject* found=0;
        const unsigned int types[2]={parent?(unsigned int)BUILDING:(unsigned int)TOWN,(unsigned int)NEST};
        for (unsigned int scan=0;scan<(parent?1u:2u);++scan) {
            unsigned int hands[256][5]; bool complete=false;
            const unsigned int type=types[scan];
            const unsigned int n=listLoadedObjectHands(world,type,x[parent],y[parent],z[parent],5.0f,hands,256,&complete);
            PROC_PLACEMENT_REQUIRE(complete && n<=256,"parent/capture_incomplete");
            for (unsigned int i=0;i<n;++i) {
                PROC_PLACEMENT_REQUIRE(hands[i][0]==type,"parent/unreadable_candidate");
                RootObject* candidate=proceduralParent(world,hands[i]);
                PROC_PLACEMENT_REQUIRE(candidate && candidate->getGameData(),"parent/unreadable_candidate");
                Ogre::Vector3 p=candidate->getPosition();
                PROC_PLACEMENT_REQUIRE(_finite(p.x) && _finite(p.y) && _finite(p.z),"parent/position_unavailable");
                if (candidate->getGameData()->stringID!=sid[parent] || fabs(p.x-x[parent])>0.005f ||
                    fabs(p.y-y[parent])>0.005f || fabs(p.z-z[parent])>0.005f) continue;
                PROC_PLACEMENT_REQUIRE(!found,"parent/ambiguous"); found=candidate;
            }
        }
        PROC_PLACEMENT_REQUIRE(found,"parent/unresolved");
        if (parent) *inside=static_cast<Building*>(found); else *town=static_cast<TownBase*>(found);
    }
    int px,pz;
    PROC_PLACEMENT_REQUIRE(cellAt(world,object.x,object.z,&px,&pz),"placement/region_unavailable");
    *rx=px; *rz=pz;
    if (*inside) {
        PROC_PLACEMENT_REQUIRE(proceduralRegionAtObject(*inside,rx,rz),"parent/region_unavailable");
        unsigned int insideTown[5]; copyHand((*inside)->_town,insideTown);
        PROC_PLACEMENT_REQUIRE(!*town || proceduralParent(world,insideTown)==*town,"parent/town_mismatch");
        if (*rx!=px || *rz!=pz) {
            // A real parent anchor cannot justify placing a remote child in
            // another cell. Only its finite native world bounds supply that
            // extra placement proof; never enlarge them from wire values.
            const Ogre::Aabb& bounds=(*inside)->getAABB();
            PROC_PLACEMENT_REQUIRE(_finite(bounds.mCenter.x) && _finite(bounds.mCenter.y) &&
                _finite(bounds.mCenter.z) && _finite(bounds.mHalfSize.x) &&
                _finite(bounds.mHalfSize.y) && _finite(bounds.mHalfSize.z) &&
                bounds.mHalfSize.x>0 && bounds.mHalfSize.y>0 && bounds.mHalfSize.z>0 &&
                bounds.contains(Ogre::Vector3(object.x,object.y,object.z)),"parent/placement_unproven");
        }
    }
    return true;
#undef PROC_PLACEMENT_REQUIRE
}
bool resolvePendingCreation(GameWorld* world,ProceduralBedRead* rows) {
    if (!pendingCreation.active) return true;
    if (!pendingCreation.handKnown || pendingCreation.generation!=generation ||
        resolveObjectByHand(pendingCreation.hand)!=pendingCreation.object) return false;
    bool complete=false;
    const unsigned int n=captureProceduralBeds(world,pendingCreation.x,pendingCreation.z,
        rows,PROCEDURAL_OBJECTS_MAX,&complete);
    if (!complete || n>PROCEDURAL_OBJECTS_MAX) return false;
    for (unsigned int i=0;i<n;++i) {
        if (memcmp(rows[i].hand,pendingCreation.hand,sizeof(pendingCreation.hand))) continue;
        i32 x,z;
        if (!rows[i].procedural || !rows[i].replica ||
            !procedural::sameObject(rows[i].object,pendingCreation.expected) ||
            !proceduralRegionAtObject(pendingCreation.object,&x,&z) ||
            x!=pendingCreation.x || z!=pendingCreation.z) return false;
        // Release only this exact factory instance, never an authority-ID
        // substitution. The caller still validates its current full snapshot.
        pendingCreation.active=false;
        return true;
    }
    return false;
}
}
bool proceduralBedCreationRegion(GameWorld* world,const ProceduralObject& object,i32* rx,i32* rz,
                                 const char** failureReason) {
    if (failureReason) *failureReason="placement/exception";
    if (!rx || !rz) return false;
    __try {
        TownBase* town=0; Building* inside=0;
        return proceduralBedPlacement(world,object,&town,&inside,rx,rz,failureReason);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool createProceduralBed(GameWorld* world,const ProceduralObject& object,
        const procedural::RegionSnapshot& authority,u64 token,unsigned int out[5],
        const char** failureReason) {
    const char* stage="input/exception";
    if (failureReason) *failureReason=stage;
#define PROC_CREATE_REQUIRE(condition,reason) do { if (!(condition)) { if (failureReason) *failureReason=reason; return false; } } while (0)
    if (out) memset(out,0,20);
    PROC_CREATE_REQUIRE(world && out && token && object.id && proceduralWorldHooksReady() &&
        procedural::validObject(object) && strcmp(object.sid,campSid)==0 &&
        object.category==PROC_CATEGORY_CAMP_BED && object.buildingFunction==(u32)BF_BED,"input/invalid_or_hooks_not_ready");
    PROC_CREATE_REQUIRE(authority.complete(),"authority/incomplete");
    PROC_CREATE_REQUIRE(world->theFactory && g_createBldgFn && g_terrainHeightFn,"factory/unavailable");
    const u32 epoch=authority.epoch();
    __try {
        ProceduralBedRead rows[PROCEDURAL_OBJECTS_MAX];
        stage="pending_creation/exception";
        PROC_CREATE_REQUIRE(resolvePendingCreation(world,rows),"factory/previous_creation_unresolved");
        stage="parent/exception";
        TownBase* town=0; Building* inside=0;
        i32 rx,rz;
        if (!proceduralBedPlacement(world,object,&town,&inside,&rx,&rz,failureReason)) return false;
        stage="owner/exception";
        Faction* owner=0;
        if (object.flags&PROC_OWNER) {
            owner=proceduralOwner(world,object.ownerSid);
            PROC_CREATE_REQUIRE(owner,"owner/unresolved");
        }
        stage="template/exception";
        GameData* data=findItemTemplateImpl(world,object.sid,BUILDING);
        PROC_CREATE_REQUIRE(data,"template/unresolved");
        stage="native_capture/exception";
        PROC_CREATE_REQUIRE(procedural::managedBedRegion(rx,rz) &&
            authority.inScope(token,rx,rz),"authority/scope_mismatch");
        bool complete=false;
        unsigned int n=captureProceduralBeds(world,rx,rz,rows,PROCEDURAL_OBJECTS_MAX,&complete);
        PROC_CREATE_REQUIRE(complete && n<=PROCEDURAL_OBJECTS_MAX,"native_capture/incomplete");
        procedural::CreationColocation placement(authority,object);
        for (unsigned int i=0;i<n;++i)
            PROC_CREATE_REQUIRE(placement.observe(rows[i].object,
                rows[i].procedural || rows[i].replica || rows[i].saved),placement.rejection());
        PROC_CREATE_REQUIRE(placement.canCreate(),placement.rejection());
        stage="placement/height_exception";
        float base=inside?inside->getPosition().y:g_terrainHeightFn(object.x,object.z);
        PROC_CREATE_REQUIRE(_finite(base),"placement/height_unavailable");
        Ogre::Vector3 p(object.x,object.y-base,object.z);
        // Preserve the native HOST quaternion. Renormalizing float components
        // can move the engine-derived yaw across the canonical 1e-4 boundary.
        Ogre::Quaternion rotation(object.rotationW,object.rotationX,object.rotationY,object.rotationZ);
        stage="factory/exception";
        pendingCreation.object=0; pendingCreation.handKnown=false;
        pendingCreation.generation=generation; pendingCreation.expected=object;
        pendingCreation.x=rx; pendingCreation.z=rz; pendingCreation.active=true;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        // Peer-side mints deliberately call the original trampoline, bypassing
        // the interception hook. Capture the explicit input parent BEFORE that
        // call; never reconstruct ancestry from an existing result afterward.
        const unsigned birthGeneration=generation;
        environment::NativeNestBinding birthParent={};
        captureNestBinding(town,&birthParent);
#endif
        Building* bed=g_createBldgFn(world->theFactory,data,p,town,owner,rotation,0,0,0,0,inside,false,(object.stateFlags&PROC_COMPLETE)!=0,false,object.floor,(object.flags&PROC_OUTSIDE)!=0);
        pendingCreation.object=bed;
        PROC_CREATE_REQUIRE(bed,"factory/create_failed");
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        rememberNestChildBirth(bed,data,birthGeneration,birthParent);
#endif
        stage="readback/exception";
        Journal record; record.object=bed; record.data=data; record.generation=generation; record.replica=true; record.generated=true; record.unsafeReferences=false;
        PROC_CREATE_REQUIRE(readObjectHand(bed,record.hand) &&
            resolveObjectByHand(record.hand)==bed,"readback/hand_unresolved");
        memcpy(pendingCreation.hand,record.hand,sizeof(record.hand));
        pendingCreation.handKnown=true;
        lockRecords(); record.id=nextJournalId++; journal[bed]=record; unlockRecords();
        InterlockedIncrement64(&originRevision);
        setProceduralRegionReady(rx,rz,false);
        bed->_buildState.isPaused=(object.stateFlags&PROC_PAUSED)!=0;
        bed->_buildState.isDismantled=(object.stateFlags&PROC_DISMANTLED)!=0;
        bed->_buildState.constructionProgress=object.constructionProgress;
        bed->isNestItem=(object.stateFlags&PROC_NEST)!=0;
        bed->updatePhysicalWithProgress();
        // The factory's standalone-furniture path can finish with its neutral
        // owner even when given the camp faction. Restore the snapshot owner
        // through the native ownership/list bookkeeping, not a raw field write.
        if (bed->owner!=owner) bed->setFaction(owner,0);
        ProceduralBedRead got;
        // Never adopt an approximate native result or blindly destroy it.
        const bool readable=readProceduralBedNative(world,bed,&got);
        if (!readable || !procedural::sameObject(got.object,object)) {
            char line[1200];
            _snprintf(line,sizeof(line)-1,
                "[procworld] CREATE_MISMATCH world=%I64u epoch=%u id=%I64u read=%d "
                "wantPos=%.9g,%.9g,%.9g gotPos=%.9g,%.9g,%.9g "
                "wantRot=%.9g,%.9g,%.9g,%.9g gotRot=%.9g,%.9g,%.9g,%.9g "
                "wantFloor=%d gotFloor=%d wantFlags=%u gotFlags=%u "
                "wantState=%u gotState=%u wantProgress=%.9g gotProgress=%.9g "
                "wantOwner='%s' gotOwner='%s' wantTown='%s' gotTown='%s' "
                "wantInside='%s' gotInside='%s'",
                token,epoch,object.id,readable?1:0,
                object.x,object.y,object.z,readable?got.object.x:0,readable?got.object.y:0,readable?got.object.z:0,
                object.rotationX,object.rotationY,object.rotationZ,object.rotationW,
                readable?got.object.rotationX:0,readable?got.object.rotationY:0,
                readable?got.object.rotationZ:0,readable?got.object.rotationW:0,
                (int)object.floor,readable?(int)got.object.floor:-1,
                (unsigned)object.flags,readable?(unsigned)got.object.flags:0,
                (unsigned)object.stateFlags,readable?(unsigned)got.object.stateFlags:0,
                object.constructionProgress,readable?got.object.constructionProgress:0,
                object.ownerSid,readable?got.object.ownerSid:"",
                object.townSid,readable?got.object.townSid:"",
                object.insideSid,readable?got.object.insideSid:"");
            line[sizeof(line)-1]=0;coop::logLine(line);
            if (failureReason) *failureReason=readable?"readback/descriptor_mismatch":"readback/capture_failed";
            return false;
        }
        i32 actualX,actualZ;
        PROC_CREATE_REQUIRE(proceduralRegionAtObject(bed,&actualX,&actualZ),"readback/region_unavailable");
        setProceduralRegionReady(actualX,actualZ,false);
        PROC_CREATE_REQUIRE(actualX==rx && actualZ==rz,"readback/region_mismatch");
        if (failureReason) *failureReason="none";
        memcpy(out,record.hand,20);
        pendingCreation.active=false; return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        if (failureReason) *failureReason=stage;
        return false;
    }
#undef PROC_CREATE_REQUIRE
}
} }

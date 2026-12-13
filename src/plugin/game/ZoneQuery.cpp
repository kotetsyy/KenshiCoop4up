// ZoneQuery.cpp - the zone-loaded query (Phase 1 spawn parity) and the sector
// mappings behind it (engine::cellProbe), quarantined in its own TU because
// kenshi/ZoneManager.h redefines ParticlePool (also defined by
// kenshi/CombatClass.h, which EngineInternal.cpp needs) - the two vendored
// headers cannot share a translation unit.
//
// Why the query exists: within a locally LOADED world block, every baked
// (shared-save) NPC resolves by hand. So an unresolvable census hand whose
// host-reported position sits in a loaded block is a genuine host RUNTIME
// spawn - safe to proxy-mint at any distance without duplicate risk. This
// generalizes the fixed spawnMintRadius_ gate (a cheap stand-in for "the
// block here is certainly loaded") to the engine's own answer.

// ZoneManager.h pulls boost/thread headers (shared_mutex members), whose
// auto-link pragma demands libboost_thread-*.lib. We only form member-function
// pointers on the class (never instantiate it), so no boost code is generated -
// suppress the auto-link instead of shipping the library.
#define BOOST_ALL_NO_LIB

#include <windows.h>
#include <stdio.h>
#include <string.h>             // memset (CellProbe zero-fill)
#include <stdlib.h>             // getenv (ground diagnostic gate)
#include <float.h>              // finite native transforms before absence verdicts
#include <map>

#include <core/Functions.h>     // KenshiLib::GetRealAddress
#include <kenshi/GameWorld.h>   // GameWorld::zoneMgr
#include <kenshi/ZoneManager.h> // ZoneManager::_NV_isZoneLoadedT / _NV_isZoneBeingLoadedT
#include <kenshi/Item.h>
#include <kenshi/GameData.h>
#include <kenshi/GameDataManager.h>
#include <kenshi/ZoneMapContent.h>
#include <kenshi/Building/Building.h>
#include <kenshi/SharedKing.h>
#include <kenshi/Town.h>
#include <kenshi/Faction.h>

#include "Engine.h"             // coop::engine::CellProbe (POD; pulls no kenshi headers)
#include "EngineProcedural.h"
#include "../core/EnvironmentItemsState.h"
#ifdef KENSHICOOP_NET_DIAG
#include <kenshi/util/lektor.h>
#endif
#include "../CoopLog.h"         // the sector-call shape tripwire
// Globals.h's foliage namespace conflicts with ZoneMapContent's SDK class.
// Import only the native globals this isolated registry TU actually consumes.
__declspec(dllimport) extern SharedKing* shou;
__declspec(dllimport) extern GameWorld* ou;

namespace coop {
namespace engine {

// SDK isolation: ZoneManager.h cannot be included by EngineWorld.cpp.
intptr_t nativeBootstrapPopulationEntry() {
    return KenshiLib::GetRealAddress(&ZoneManager::spawnChecksUpdateThreaded);
}

#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
// Keep the SDK's conflicting foliage declarations out of EngineInternal's TU.
const char* nativeNestChildZoneContent(const RootObjectBase* dummy,unsigned* read,
        unsigned* loaded,unsigned* active) {
    static_assert(offsetof(ZoneMapContent::HandleDummy,me)==0x78,"Native zone dummy moved");
    static_assert(offsetof(ZoneMapContent,myHandles)==0x98,"Native zone handles moved");
    static_assert(offsetof(ZoneMapContent,loaded)==0xd8,"Native zone loaded flag moved");
    static_assert(offsetof(ZoneMapContent,activationFlag)==0x108,"Native zone active flag moved");
    const ZoneMapContent* content=static_cast<const ZoneMapContent::HandleDummy*>(dummy)->me;
    if (!content) return "zone_content_missing";
    *read=1;*loaded=content->loaded?1u:0u;*active=content->activationFlag?1u:0u;
    return content->myHandles?"local_handle_rejected":"zone_handles_missing";
}
#endif

#ifdef KENSHICOOP_HARNESS
void traceNativeBootstrapZoneFrontier(GameWorld* world) {
    __try {
        ZoneManager* zones=world?world->zoneMgr:0;
        char line[320];
        _snprintf(line,sizeof(line)-1,
            "[environment-native] NEST-PRE-SAVE-FRONTIER observeOnly=1 generation=%u "
            "zoneManager=%p loadingPhase=%d activeZones=%d pendingActivationZones=%u "
            "closure=unproven admission=unchanged authority=none",
            groundItemIdentityGeneration(),zones,zones?zones->isLoading():-1,
            zones?zones->getNumActiveZones():-1,
            zones?(unsigned)zones->processingNewActiveZones.size():0u);
        line[sizeof(line)-1]=0;coop::logLine(line);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[environment-native] NEST-PRE-SAVE-FRONTIER observeOnly=1 fault=1 closure=unproven");
    }
}
#endif

namespace {
enum { NATIVE_WORLD_SOURCE_MAX=65536, NATIVE_WORLD_ZONES_MAX=4096 };
#ifdef KENSHICOOP_HARNESS
enum { ZONE_ITEM_ENTRY_MAX=128, ZONE_ITEM_TRACE_MAX=128 };
struct ZoneItemEntryRow { GameData* state;char uid[128]; };
struct ZoneItemEntrySnapshot {
    GameDataContainer* source;
    ZoneItemEntryRow* rows; // borrowed state pointers and copied UIDs, freed after loadItems
    const char* reason;
    unsigned int count,copied,observations,generation;
    LONG row;
    int x,y;
    bool complete;
};
SRWLOCK zoneItemEntryLock=SRWLOCK_INIT;
lektor<GameData*> zoneItemEntryScratch;
void captureZoneItemEntry(ZoneItemEntrySnapshot* entry) {
    entry->reason="no-source";
    if (!entry->source) return;
    AcquireSRWLockExclusive(&zoneItemEntryLock);
    __try {
      __try {
        zoneItemEntryScratch.clear();
        entry->source->getDataOfType(zoneItemEntryScratch,ITEM);
        entry->count=zoneItemEntryScratch.size();
        entry->reason=entry->count>ZONE_ITEM_ENTRY_MAX?"over-cap":"complete";
        if (entry->count<=ZONE_ITEM_ENTRY_MAX) {
            if (!entry->count) entry->complete=true;
            else {
                entry->rows=(ZoneItemEntryRow*)HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,
                    sizeof(ZoneItemEntryRow)*entry->count);
                if (!entry->rows) entry->reason="allocation-failed";
                else {
                    entry->complete=true;
                    for (unsigned int i=0;i<entry->count;++i) {
                        GameData* state=zoneItemEntryScratch[i];
                        entry->rows[i].state=state;
                        if (!state || !state->stringID.size() ||
                            state->stringID.size()>=sizeof(entry->rows[i].uid) ||
                            memchr(state->stringID.data(),0,state->stringID.size())) {
                            entry->complete=false;entry->reason="uid-incomplete";continue;
                        }
                        const size_t n=state->stringID.size();
                        memcpy(entry->rows[i].uid,state->stringID.data(),n);
                        entry->rows[i].uid[n]=0;++entry->copied;
                    }
                }
            }
        }
      } __except(EXCEPTION_EXECUTE_HANDLER) {
        entry->complete=false;entry->reason="fault";
      }
    } __finally {
        ReleaseSRWLockExclusive(&zoneItemEntryLock);
    }
    if (entry->generation!=groundItemIdentityGeneration()) {
        entry->complete=false;entry->reason="generation-changed";
    }
}
#endif
struct NativeWorldHand {
    unsigned int value[5];
    explicit NativeWorldHand(const unsigned int h[5]) { memcpy(value,h,sizeof(value)); }
    bool operator<(const NativeWorldHand& other) const {
        return memcmp(value,other.value,sizeof(value))<0;
    }
};
struct NativeWorldRecord {
    NativeLoadedWorldItemSource source;
    unsigned long long zoneEpoch;
    u64 recordToken;
    bool conflicted;
    Item* item; // borrowed process-local revocation key; never dereferenced from this record
};
SRWLOCK nativeWorldSourceLock=SRWLOCK_INIT;
std::map<NativeWorldHand,NativeWorldRecord> nativeWorldSources;
std::map<Item*,NativeWorldHand> nativeWorldItemKeys;
std::map<std::pair<int,int>,unsigned long long> nativeWorldZoneEpochs;
unsigned long long nextNativeWorldZoneEpoch=0;
bool nativeWorldSourceCorrupt=false;
unsigned long long nativeWorldSourceRevision=1;
void nativeWorldChanged() {
    if (!++nativeWorldSourceRevision) nativeWorldSourceCorrupt=true;
}
bool eraseNativeWorldSource(const NativeWorldHand& key) { // caller holds exclusive lock
    std::map<NativeWorldHand,NativeWorldRecord>::iterator row=nativeWorldSources.find(key);
    if (row==nativeWorldSources.end()) return false;
    std::map<Item*,NativeWorldHand>::iterator pointer=nativeWorldItemKeys.find(row->second.item);
    if (pointer!=nativeWorldItemKeys.end() &&
        !memcmp(pointer->second.value,key.value,sizeof(key.value))) nativeWorldItemKeys.erase(pointer);
    nativeWorldSources.erase(row);nativeWorldChanged();return true;
}
unsigned long long enterNativeWorldZone(int x,int z) {
    if (x<0 || z<0 || x>=64 || z>=64) return 0;
    AcquireSRWLockExclusive(&nativeWorldSourceLock);
    const std::pair<int,int> key(x,z);
    unsigned long long epoch=0;
    if (!nativeWorldSourceCorrupt &&
        (nativeWorldZoneEpochs.count(key) || nativeWorldZoneEpochs.size()<NATIVE_WORLD_ZONES_MAX)) {
        epoch=++nextNativeWorldZoneEpoch;
        if (!epoch) nativeWorldSourceCorrupt=true;
        else nativeWorldZoneEpochs[key]=epoch;
    } else nativeWorldSourceCorrupt=true;
    nativeWorldChanged();
    const bool valid=!nativeWorldSourceCorrupt;
    ReleaseSRWLockExclusive(&nativeWorldSourceLock);
    return valid?epoch:0;
}
u64 readNativeWorldZoneEpoch(i32 x,i32 z) {
    if (x<0 || z<0 || x>=64 || z>=64) return 0;
    AcquireSRWLockShared(&nativeWorldSourceLock);
    const std::map<std::pair<int,int>,unsigned long long>::const_iterator epoch=
        nativeWorldZoneEpochs.find(std::make_pair(x,z));
    const u64 result=!nativeWorldSourceCorrupt && epoch!=nativeWorldZoneEpochs.end()?epoch->second:0;
    ReleaseSRWLockShared(&nativeWorldSourceLock);
    return result;
}
void reapNativeWorldSources() {
    for (std::map<NativeWorldHand,NativeWorldRecord>::iterator it=nativeWorldSources.begin();
         it!=nativeWorldSources.end();) {
        const std::pair<int,int> zone(it->second.source.zoneX,it->second.source.zoneZ);
        std::map<std::pair<int,int>,unsigned long long>::const_iterator epoch=
            nativeWorldZoneEpochs.find(zone);
        if (it->second.source.identityGeneration!=groundItemIdentityGeneration() ||
            epoch==nativeWorldZoneEpochs.end() || epoch->second!=it->second.zoneEpoch) {
            const NativeWorldHand key=it++->first;
            eraseNativeWorldSource(key);
        }
        else ++it;
    }
}
typedef bool (__fastcall* ZoneItemsLoadFn)(ZoneMapContent*,GameDataContainer*);
ZoneItemsLoadFn zoneItemsLoadOriginal=0;
LONG zoneItemsLoadRows=0;
__declspec(thread) GameDataContainer* currentItemSource=0;
__declspec(thread) unsigned int currentItemSourceDepth=0;
__declspec(thread) int currentItemZoneX=0,currentItemZoneY=0;
__declspec(thread) unsigned long long currentItemZoneEpoch=0;
#ifdef KENSHICOOP_HARNESS
__declspec(thread) ZoneItemEntrySnapshot* currentItemEntry=0;
bool readNativeZoneLifecycleSetting() {
    char value[4]={0};
    return GetEnvironmentVariableA("KENSHICOOP_ENV_LIFECYCLE_DIAG",value,sizeof(value))==1 && value[0]=='1';
}
bool nativeZoneLifecycleEnabled() {
    static const bool enabled=readNativeZoneLifecycleSetting();
    return enabled;
}
struct NativeZoneLifecycleRead {
    ZoneMapContent* content;
    ZoneMap* zone; // localOnly: diagnostic witness, never a network identity
    GameDataContainer* source;
    const char* sourceName;
    u64 epoch;
    unsigned int identityGeneration;
    DWORD beginTick,endTick;
    int x,z;
    bool zoneReadable,firstTime,hasFile,returned,result;
};
void logNativeZoneLifecycleLine(const char* line) {
    try { coop::logLine(line); } catch (...) {}
}
void traceNativeZoneLifecycle(const NativeZoneLifecycleRead* read,const char* phase) {
    __try {
        char line[1024];_snprintf(line,sizeof(line)-1,
            "[environment-native] ZONE-LOAD-ITEMS phase=%s observeOnly=1 thread=%lu "
            "zone=%d,%d zoneReadable=%d sourceLoadEpoch=%llu identityGeneration=%u "
            "beginGetTickCount=%lu endGetTickCount=%lu newGameFirstTimeLoaded=%d hasFile=%d "
            "sourceName='%.255s' contentLocalOnly=%p zoneLocalOnly=%p sourceLocalOnly=%p "
            "returned=%d result=%s generationComplete=unknown admission=unchanged",
            phase,(unsigned long)GetCurrentThreadId(),read->x,read->z,read->zoneReadable?1:0,
            read->epoch,read->identityGeneration,(unsigned long)read->beginTick,
            (unsigned long)read->endTick,read->firstTime?1:0,read->hasFile?1:0,
            read->sourceName,read->content,read->zone,read->source,read->returned?1:0,
            read->returned?(read->result?"true":"false"):"unknown");
        line[sizeof(line)-1]=0;logNativeZoneLifecycleLine(line);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
#endif
bool __fastcall zoneItemsLoadHook(ZoneMapContent* content,GameDataContainer* source) {
    GameDataContainer* previous=currentItemSource;
#ifdef KENSHICOOP_HARNESS
    ZoneItemEntrySnapshot* previousEntry=currentItemEntry;
#endif
    const unsigned int priorDepth=currentItemSourceDepth;
    const int priorX=currentItemZoneX,priorY=currentItemZoneY;
    const unsigned long long priorEpoch=currentItemZoneEpoch;
    int x=0,y=0;bool zoneReadable=false,firstTime=false,hasFile=false;
    ZoneMap* localZone=0;
    char name[256]={0};
#ifdef KENSHICOOP_HARNESS
    const bool lifecycleEnabled=nativeZoneLifecycleEnabled();
#endif
    __try {
        if (content && content->zoneMap && content->zoneMap->mapContent==content) {
            x=content->zoneMap->coordinates.x;y=content->zoneMap->coordinates.y;
            localZone=content->zoneMap;
            firstTime=content->newGameFirstTimeLoaded;
            hasFile=content->zoneMap->hasFile;
            zoneReadable=true;
        }
        if (source) strncpy(name,source->name.c_str(),sizeof(name)-1);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    const LONG row=InterlockedIncrement(&zoneItemsLoadRows);
    currentItemSource=source;currentItemSourceDepth=priorDepth+1;
    currentItemZoneX=x;currentItemZoneY=y;
    currentItemZoneEpoch=zoneReadable?enterNativeWorldZone(x,y):0;
#ifdef KENSHICOOP_HARNESS
    ZoneItemEntrySnapshot entry={};
    entry.source=source;entry.row=row;entry.x=x;entry.y=y;
    entry.generation=groundItemIdentityGeneration();
    currentItemEntry=&entry;
#endif
    bool result=false;
#ifdef KENSHICOOP_HARNESS
    NativeZoneLifecycleRead lifecycle={};
    bool lifecycleStarted=false;
    if (lifecycleEnabled) {
        lifecycle.content=content;lifecycle.zone=localZone;lifecycle.source=source;
        lifecycle.sourceName=name;lifecycle.epoch=currentItemZoneEpoch;
        lifecycle.identityGeneration=entry.generation;lifecycle.x=x;lifecycle.z=y;
        lifecycle.zoneReadable=zoneReadable;lifecycle.firstTime=firstTime;lifecycle.hasFile=hasFile;
    }
#endif
    __try {
#ifdef KENSHICOOP_HARNESS
        if (row>0 && row<=512) {
            captureZoneItemEntry(&entry);
            char line[640];_snprintf(line,sizeof(line)-1,
                "[environment-native] ZONE-ITEM-ENTRY observeOnly=1 row=%ld thread=%lu source=%p sourceName='%.255s' zone=%d,%d zoneReadable=%d identityGeneration=%u zoneEpoch=%llu count=%u copied=%u complete=%d reason=%s cap=%u phase=before-original",
                row,(unsigned long)GetCurrentThreadId(),source,name,x,y,zoneReadable?1:0,
                entry.generation,currentItemZoneEpoch,entry.count,entry.copied,
                entry.complete?1:0,entry.reason,(unsigned int)ZONE_ITEM_ENTRY_MAX);
            line[sizeof(line)-1]=0;coop::logLine(line);
            for (unsigned int i=0;entry.rows && i<entry.count && i<ZONE_ITEM_ENTRY_MAX;++i) {
                _snprintf(line,sizeof(line)-1,
                    "[environment-native] ZONE-ITEM-ENTRY-ROW observeOnly=1 row=%ld index=%u source=%p zone=%d,%d identityGeneration=%u state=%p uid='%.127s' uidCopied=%d complete=%d phase=before-original",
                    row,i,source,x,y,entry.generation,entry.rows[i].state,entry.rows[i].uid,
                    entry.rows[i].uid[0]?1:0,entry.complete?1:0);
                line[sizeof(line)-1]=0;coop::logLine(line);
            }
        }
        if (lifecycleEnabled) {
            lifecycle.beginTick=GetTickCount();lifecycleStarted=true;
            traceNativeZoneLifecycle(&lifecycle,"begin");
        }
#endif
        result=zoneItemsLoadOriginal(content,source);
#ifdef KENSHICOOP_HARNESS
        if (lifecycleStarted) {
            lifecycle.endTick=GetTickCount();lifecycle.returned=true;lifecycle.result=result;
            traceNativeZoneLifecycle(&lifecycle,"return");
        }
#endif
    }
    __finally {
#ifdef KENSHICOOP_HARNESS
        if (lifecycleStarted && !lifecycle.returned) lifecycle.endTick=GetTickCount();
#endif
        currentItemSource=previous;currentItemSourceDepth=priorDepth;
        currentItemZoneX=priorX;currentItemZoneY=priorY;
        currentItemZoneEpoch=priorEpoch;
#ifdef KENSHICOOP_HARNESS
        currentItemEntry=previousEntry;
        if (entry.rows) HeapFree(GetProcessHeap(),0,entry.rows);
        // Original exceptions keep propagating after the unchanged TLS/snapshot cleanup.
        // Returning from loadItems does not certify all delayed world generation.
        if (lifecycleStarted) traceNativeZoneLifecycle(&lifecycle,"end");
#endif
    }
#ifdef KENSHICOOP_HARNESS
    if (row<=512) {
        char line[640];_snprintf(line,sizeof(line)-1,
            "[environment-native] ZONE-ITEM-SOURCE observeOnly=1 row=%ld thread=%lu content=%p source=%p zone=%d,%d zoneReadable=%d newGameFirstTimeLoaded=%d hasFile=%d sourceName='%.255s' result=%d originProof=none admission=unchanged",
            row,(unsigned long)GetCurrentThreadId(),content,source,x,y,zoneReadable?1:0,
            firstTime?1:0,hasFile?1:0,name,result?1:0);
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
#endif
    return result;
}
}
bool currentNativeZoneItemSource(GameDataContainer* source,int* x,int* y) {
    if (!source || !currentItemSourceDepth || currentItemSourceDepth>64 ||
        currentItemSource!=source) return false;
    if (x) *x=currentItemZoneX;if (y) *y=currentItemZoneY;
    return true;
}
bool installNativeZoneItemSourceTrace() {
    if (zoneItemsLoadOriginal) return true;
    const intptr_t address=KenshiLib::GetRealAddress(&ZoneMapContent::loadItems);
    const bool installed=address && KenshiLib::AddHook(address,(void*)&zoneItemsLoadHook,
        (void**)&zoneItemsLoadOriginal)==KenshiLib::SUCCESS && zoneItemsLoadOriginal;
    char line[192];_snprintf(line,sizeof(line)-1,
        "[environment-native] ZONE-ITEM-SOURCE-HOOK installed=%d observeOnly=1 cap=512",
        installed?1:0);line[sizeof(line)-1]=0;coop::logLine(line);
    return installed;
}
void resetNativeZoneItemSourceTrace() {
    InterlockedExchange(&zoneItemsLoadRows,0);
}

namespace {
bool copyNativeWorldInput(GameDataContainer* source,GameData* state,
                          NativeLoadedWorldItemSource* out,const char** reason) {
    __try {
        if (!source) { *reason="input-no-source";return false; }
        if (!state) { *reason="input-no-state";return false; }
        if (state->type!=ITEM) { *reason="input-type";return false; }
        if (state->sourceContainer!=source) { *reason="input-source-container";return false; }
        if (source->getData(state->id)!=state) { *reason="input-id-lookup";return false; }
        const size_t a=source->name.size(),b=state->stringID.size();
        if (!a || a>=sizeof(out->sourceName) || memchr(source->name.data(),0,a)) {
            *reason="input-source-name";return false;
        }
        if (!b || b>=sizeof(out->stateUid) || memchr(state->stringID.data(),0,b)) {
            *reason="input-state-uid";return false;
        }
        memcpy(out->sourceName,source->name.data(),a);out->sourceName[a]=0;
        memcpy(out->stateUid,state->stringID.data(),b);out->stateUid[b]=0;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *reason="input-fault";return false; }
}
void traceZoneItemObservation(Item* item,GameDataContainer* source,GameData* state,
                              const char* reason) {
#ifdef KENSHICOOP_HARNESS
    ZoneItemEntrySnapshot* entry=currentItemEntry;
    if (!entry || entry->row<=0 || entry->row>512 ||
        entry->observations>=ZONE_ITEM_TRACE_MAX) return;
    const unsigned int ordinal=++entry->observations;
    char uid[128]={0};bool uidReadable=false;
    __try {
        if (state && state->stringID.size() && state->stringID.size()<sizeof(uid) &&
            !memchr(state->stringID.data(),0,state->stringID.size())) {
            const size_t n=state->stringID.size();
            memcpy(uid,state->stringID.data(),n);uid[n]=0;uidReadable=true;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    bool uidMatch=false,pointerMatch=false;
    if (source==entry->source && entry->rows) {
        for (unsigned int i=0;i<entry->count && i<ZONE_ITEM_ENTRY_MAX;++i) {
            if (entry->rows[i].state==state) pointerMatch=true;
            if (uidReadable && entry->rows[i].uid[0] && !strcmp(entry->rows[i].uid,uid))
                uidMatch=true;
        }
    }
    const bool sameSnapshot=source==entry->source &&
        entry->generation==groundItemIdentityGeneration();
    const char* verdict=sameSnapshot && uidMatch?"uid-present-at-entry":
        sameSnapshot && pointerMatch?"entry-pointer-uid-unverified":
        sameSnapshot && entry->complete && uidReadable?"absent-at-entry":"unknown";
    char line[768];_snprintf(line,sizeof(line)-1,
        "[environment-native] ZONE-ITEM-OBSERVE observeOnly=1 row=%ld ordinal=%u thread=%lu item=%p source=%p state=%p zone=%d,%d scopeDepth=%u scopeSourceMatch=%d zoneEpoch=%llu identityGeneration=%u entryGeneration=%u entryCount=%u entryComplete=%d entryReason=%s uid='%.127s' uidReadable=%d entryUidMatch=%d entryPointerMatch=%d entryVerdict=%s metadataGuard=%s",
        entry->row,ordinal,(unsigned long)GetCurrentThreadId(),item,source,state,
        entry->x,entry->y,currentItemSourceDepth,source==entry->source?1:0,
        currentItemZoneEpoch,groundItemIdentityGeneration(),entry->generation,entry->count,
        entry->complete?1:0,entry->reason?entry->reason:"not-captured",uid,
        uidReadable?1:0,uidMatch?1:0,pointerMatch?1:0,
        verdict,reason);
    line[sizeof(line)-1]=0;coop::logLine(line);
    if (ordinal==ZONE_ITEM_TRACE_MAX) {
        _snprintf(line,sizeof(line)-1,
            "[environment-native] ZONE-ITEM-OBSERVE-LIMIT observeOnly=1 row=%ld cap=%u furtherObservations=unknown",
            entry->row,(unsigned int)ZONE_ITEM_TRACE_MAX);
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
#else
    (void)item;(void)source;(void)state;(void)reason;
#endif
}
bool currentNativeWorldItem(Item* item,NativeLoadedWorldItemSource* out) {
    __try {
        if (!item || !readObjectHand(item,out->hand) ||
            !environment::protectedLoadedTypeValid(out->hand[0]) ||
            resolveObjectByHand(out->hand)!=item ||
            (u32)item->getDataType()!=out->hand[0] || !item->typeIsAnItem() ||
            item->itemGroup || item->isInInventory || item->isEquipped ||
            !item->getInventoryWeAreIn().isNull()) return false;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool registeredNativeWorldHand(Item* item,unsigned int out[5]) {
    __try {
        return item && readObjectHand(item,out) && environment::protectedLoadedTypeValid(out[0]) &&
            resolveObjectByHand(out)==item && (u32)item->getDataType()==out[0] && item->typeIsAnItem();
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void invalidateNativeWorldHand(const unsigned int h[5]) {
    AcquireSRWLockExclusive(&nativeWorldSourceLock);
    eraseNativeWorldSource(NativeWorldHand(h));
    ReleaseSRWLockExclusive(&nativeWorldSourceLock);
}
}
void revokeNativeZoneLoadedItemBeforeReload(Item* item) {
    if (!item) return;
    AcquireSRWLockExclusive(&nativeWorldSourceLock);
    std::map<Item*,NativeWorldHand>::iterator pointer=nativeWorldItemKeys.find(item);
    if (pointer!=nativeWorldItemKeys.end()) {
        const NativeWorldHand key=pointer->second;
        std::map<NativeWorldHand,NativeWorldRecord>::const_iterator row=nativeWorldSources.find(key);
        if (row!=nativeWorldSources.end() && row->second.item==item)
            eraseNativeWorldSource(key);
        else nativeWorldItemKeys.erase(pointer);
    }
    ReleaseSRWLockExclusive(&nativeWorldSourceLock);
}
bool observeNativeZoneLoadedItem(Item* item,GameDataContainer* source,GameData* state) {
    unsigned int registered[5];
    if (!registeredNativeWorldHand(item,registered)) {
        traceZoneItemObservation(item,source,state,"registered-hand");return false;
    }
    int x=0,z=0;
    if (!currentNativeZoneItemSource(source,&x,&z)) {
        invalidateNativeWorldHand(registered);
        traceZoneItemObservation(item,source,state,"source-scope");return false;
    }
    if (!currentItemZoneEpoch) {
        invalidateNativeWorldHand(registered);
        traceZoneItemObservation(item,source,state,"zone-epoch");return false;
    }
    NativeWorldRecord row={};
    const unsigned int before=groundItemIdentityGeneration();
    const char* reason="accepted";
    bool inputValid=false;
    if (!before) reason="identity-generation-zero";
    else if (!copyNativeWorldInput(source,state,&row.source,&reason)) {}
    else if (!currentNativeWorldItem(item,&row.source)) reason="world-item-guard";
    else if (memcmp(registered,row.source.hand,sizeof(registered))) reason="hand-changed";
    else inputValid=true;
    if (!inputValid) {
        invalidateNativeWorldHand(registered);
        traceZoneItemObservation(item,source,state,reason);return false;
    }
    row.source.identityGeneration=before;
    row.source.zoneX=x;row.source.zoneZ=z;
    row.zoneEpoch=currentItemZoneEpoch;
    row.item=item;
    if (before!=groundItemIdentityGeneration()) {
        invalidateNativeWorldHand(registered);
        traceZoneItemObservation(item,source,state,"identity-generation-changed");return false;
    }
    AcquireSRWLockExclusive(&nativeWorldSourceLock);
    const std::pair<int,int> zone(x,z);
    std::map<std::pair<int,int>,unsigned long long>::const_iterator epoch=
        nativeWorldZoneEpochs.find(zone);
    bool accepted=!nativeWorldSourceCorrupt && epoch!=nativeWorldZoneEpochs.end() &&
        epoch->second==row.zoneEpoch && before==groundItemIdentityGeneration();
    if (!accepted) {
        reason=nativeWorldSourceCorrupt?"registry-corrupt":
            epoch==nativeWorldZoneEpochs.end()?"registry-zone-missing":
            epoch->second!=row.zoneEpoch?"registry-zone-epoch":"registry-generation";
        eraseNativeWorldSource(NativeWorldHand(registered));
    }
    if (accepted) {
        const NativeWorldHand key(row.source.hand);
        std::map<NativeWorldHand,NativeWorldRecord>::iterator found=nativeWorldSources.find(key);
        if (found!=nativeWorldSources.end() &&
            (found->second.zoneEpoch!=row.zoneEpoch ||
             found->second.source.identityGeneration!=row.source.identityGeneration)) {
            eraseNativeWorldSource(key);found=nativeWorldSources.end();
        }
        if (found!=nativeWorldSources.end()) {
            if (found->second.item!=item) {
                if (!found->second.conflicted) { found->second.conflicted=true;nativeWorldChanged(); }
                accepted=false;reason="registry-item-conflict";
            } else if (found->second.conflicted ||
                memcmp(&found->second.source,&row.source,sizeof(row.source))) {
                if (!found->second.conflicted) { found->second.conflicted=true;nativeWorldChanged(); }
                accepted=false;reason="registry-source-conflict";
            }
        } else {
            if (nativeWorldSources.size()>=NATIVE_WORLD_SOURCE_MAX) reapNativeWorldSources();
            if (nativeWorldSources.size()>=NATIVE_WORLD_SOURCE_MAX) {
                nativeWorldSourceCorrupt=true;accepted=false;reason="registry-cap";
            }
            else {
                std::map<Item*,NativeWorldHand>::iterator prior=nativeWorldItemKeys.find(item);
                if (prior!=nativeWorldItemKeys.end()) {
                    const NativeWorldHand oldKey=prior->second;
                    std::map<NativeWorldHand,NativeWorldRecord>::const_iterator old=nativeWorldSources.find(oldKey);
                    if (old!=nativeWorldSources.end() && old->second.item==item)
                        eraseNativeWorldSource(oldKey);
                    else nativeWorldItemKeys.erase(prior);
                }
                row.recordToken=nativeWorldSourceRevision;
                nativeWorldSources.insert(std::make_pair(key,row));
                nativeWorldItemKeys.insert(std::make_pair(item,key));
                nativeWorldChanged();
            }
        }
    }
    ReleaseSRWLockExclusive(&nativeWorldSourceLock);
    traceZoneItemObservation(item,source,state,reason);
    return accepted;
}
bool readNativeZoneLoadedItemSource(Item* item,NativeLoadedWorldItemSource* out,u64* recordToken) {
    if (recordToken) *recordToken=0;
    if (!out) return false;
    memset(out,0,sizeof(*out));
    if (!item) return false;
    NativeWorldRecord row={};bool found=false;
    unsigned long long revision=0;
    AcquireSRWLockShared(&nativeWorldSourceLock);
    std::map<Item*,NativeWorldHand>::const_iterator pointer=nativeWorldItemKeys.find(item);
    std::map<NativeWorldHand,NativeWorldRecord>::const_iterator it=nativeWorldSources.end();
    if (pointer!=nativeWorldItemKeys.end()) it=nativeWorldSources.find(pointer->second);
    if (it!=nativeWorldSources.end() && it->second.item==item &&
        !it->second.conflicted && !nativeWorldSourceCorrupt) {
        row=it->second;revision=nativeWorldSourceRevision;found=true;
    }
    ReleaseSRWLockShared(&nativeWorldSourceLock);
    if (!found || row.source.identityGeneration!=groundItemIdentityGeneration() ||
        resolveObjectByHand(row.source.hand)!=item) return false;
    NativeLoadedWorldItemSource identity={};
    if (!currentNativeWorldItem(item,&identity) ||
        memcmp(identity.hand,row.source.hand,sizeof(identity.hand))) return false;
    AcquireSRWLockShared(&nativeWorldSourceLock);
    const std::pair<int,int> zone(row.source.zoneX,row.source.zoneZ);
    const std::map<std::pair<int,int>,unsigned long long>::const_iterator epoch=
        nativeWorldZoneEpochs.find(zone);
    it=nativeWorldSources.find(NativeWorldHand(identity.hand));
    pointer=nativeWorldItemKeys.find(item);
    const bool stillCurrent=!nativeWorldSourceCorrupt &&
        revision==nativeWorldSourceRevision &&
        epoch!=nativeWorldZoneEpochs.end() && epoch->second==row.zoneEpoch &&
        pointer!=nativeWorldItemKeys.end() &&
        !memcmp(pointer->second.value,identity.hand,sizeof(identity.hand)) &&
        it!=nativeWorldSources.end() && !it->second.conflicted && it->second.item==item &&
        it->second.zoneEpoch==row.zoneEpoch &&
        it->second.recordToken==row.recordToken && row.recordToken &&
        !memcmp(&it->second.source,&row.source,sizeof(row.source)) &&
        row.source.identityGeneration==groundItemIdentityGeneration();
    ReleaseSRWLockShared(&nativeWorldSourceLock);
    if (!stillCurrent) return false;
    *out=row.source;
    if (recordToken) *recordToken=row.recordToken;
    return true;
}
void resetNativeZoneLoadedItemSources() {
    AcquireSRWLockExclusive(&nativeWorldSourceLock);
    nativeWorldSources.clear();nativeWorldItemKeys.clear();nativeWorldZoneEpochs.clear();
    nativeWorldChanged();
    // Keep the nonce: an in-flight pre-reset loader must never match a new
    // zone epoch, even if identity generation has not advanced yet.
    // An epoch overflow is permanent non-certification for this process.
    ReleaseSRWLockExclusive(&nativeWorldSourceLock);
}
u64 nativeLoadedWorldItemSourceRevision() {
    AcquireSRWLockShared(&nativeWorldSourceLock);
    const u64 revision=nativeWorldSourceCorrupt?0:nativeWorldSourceRevision;
    ReleaseSRWLockShared(&nativeWorldSourceLock);
    return revision;
}

namespace {
// this=RCX, const Ogre::Vector3& = pointer in RDX.
typedef bool (__fastcall* ZoneLoadedFn)(ZoneManager* self, const Ogre::Vector3* pos);
ZoneLoadedFn g_zoneLoadedFn      = 0;
ZoneLoadedFn g_zoneBeingLoadedFn = 0;
// this=RCX, const iVector2& = pointer in RDX; bool returns directly (no sret).
typedef bool (__fastcall* ActivateZoneFn)(ZoneManager*, const iVector2*, int,
                                         ZoneActivationType, bool);
ActivateZoneFn g_activateZoneFn = 0;
// Main-thread loaded-zone registry census, independent of the spatial query.
// getAllActiveZones writes into the caller's lektor. Keep the buffer across
// samples: lektor has no owning destructor, so a temporary would leak storage.
typedef void (__fastcall* ActiveZonesFn)(ZoneManager*, lektor<ZoneMap*>*);
ActiveZonesFn g_activeZonesFn = 0;
typedef bool (__fastcall* ZoneStateFn)(ZoneMap*);
ZoneStateFn g_zoneIsLoadedFn = 0;
ZoneStateFn g_zoneIsLoadingFn = 0;
typedef bool (__fastcall* GroundOnGroundFn)(const InventoryItemBase*);
GroundOnGroundFn g_groundOnGroundFn = 0;
typedef int (__fastcall* GlobalZoneLoadingFn)(ZoneManager*);
GlobalZoneLoadingFn g_globalZoneLoadingFn = 0;
typedef lektor<RootObject*>* (__fastcall* AllNativeTownsFn)(TownList*);
AllNativeTownsFn g_allNativeTownsFn = 0;

// The vendored CategorisedSet<BuildingFunction, Building*> spells its set
// element T2* (Building**), although the actual registry stores Building*
// pointer values. Reinterpret the VALUE only, never dereference that extra *.
typedef std::set<Building**, std::less<Building**>,
                 Ogre::STLAllocator<Building**, Ogre::GeneralAllocPolicy> > BedSet;
typedef std::map<BuildingFunction, BedSet, std::less<BuildingFunction>,
                 Ogre::STLAllocator<std::pair<BuildingFunction const, BedSet>,
                                    Ogre::GeneralAllocPolicy> > BedMap;
#ifdef KENSHICOOP_NET_DIAG

struct BedRow {
    unsigned int hand[5], inside[5];
    int zoneX, zoneY, zoneFile, fun, floor, complete, visibleFlag, visibleGet, interiorVisible, interior, ownerSet;
    int baseIndex, modIndex, modified;
    float x, y, z, yaw;
    char sid[48], uid[80], layout[48];
};

void copyBedText(char* dst, unsigned int cap, const std::string& src) {
    strncpy(dst, src.c_str(), cap - 1);
    dst[cap - 1] = '\0';
}

void fillBedRow(Building* b, ZoneMap* zone, BuildingFunction fun, BedRow* row) {
    memset(row, 0, sizeof(*row));
    const hand& h = b->handle;
    row->hand[0] = (unsigned int)h.type;
    row->hand[1] = h.container; row->hand[2] = h.containerSerial;
    row->hand[3] = h.index; row->hand[4] = h.serial;
    const hand& in = b->isInsideBuilding;
    row->inside[0] = (unsigned int)in.type;
    row->inside[1] = in.container; row->inside[2] = in.containerSerial;
    row->inside[3] = in.index; row->inside[4] = in.serial;
    row->zoneX = zone->coordinates.x; row->zoneY = zone->coordinates.y;
    row->zoneFile = zone->hasFile ? 1 : 0;
    row->fun = (int)fun;
    row->floor = b->floorNum; row->complete = b->_buildState.isComplete ? 1 : 0;
    row->visibleFlag = b->visible ? 1 : 0;
    row->visibleGet = b->getVisible() ? 1 : 0;
    row->interiorVisible = b->interiorVisibility ? 1 : 0;
    row->interior = b->isAnInteriorObject ? 1 : 0;
    row->ownerSet = b->owner ? 1 : 0;
    row->baseIndex = b->instanceID.baseIndex;
    row->modIndex = b->instanceID.modIndex;
    row->modified = b->instanceID.modified ? 1 : 0;
    const Ogre::Vector3 p = b->getPosition();
    row->x = p.x; row->y = p.y; row->z = p.z;
    row->yaw = b->getOrientation().getYaw().valueRadians();
    GameData* d = b->getGameData();
    if (d) copyBedText(row->sid, sizeof(row->sid), d->stringID);
    copyBedText(row->uid, sizeof(row->uid), b->instanceID.uid);
    copyBedText(row->layout, sizeof(row->layout), b->layoutInstanceID);
}
#endif

// Sector mappings, for cell authority (engine::cellAt) and its measurement
// (engine::cellProbe). Measured 2026-08-03: getMapSector at (-51178, 2655)
// returns (20,32) and the save folder holds zone.20.32.zone - the mapping IS
// the zone-file coordinate.
//
// The hidden return-buffer pointer is spelled out ON PURPOSE. iVector2 declares
// its own constructors, and MSVC returns EVERY class with a non-trivial
// constructor through a caller-provided buffer regardless of size - the "8 bytes
// so it comes back in RAX" rule only holds for trivially copyable PODs. This
// file used to carry the by-value spelling, which looked right and even READ
// right, and was corrupting the engine on every call: spelled by-value, MSVC
// passed OUR buffer in RCX and zm in RDX, while the real member wants `this` in
// RCX and the buffer in RDX. So getMapSector wrote its answer over the first
// qword of the ZoneManager - a class with pure-virtual bases, so that qword is
// its VTABLE POINTER - then returned that same address in RAX, from which we
// copied the correct sector. Right answer, stomped engine object, which is
// exactly why it survived the cell_probe validation.
// Field evidence 2026-08-03: with cellAuth on, both clients faulted at the
// identical instruction inside ZoneManager's own code (kenshi_x64.exe+0xa137b3,
// the 0xA0-0xA1 band these methods live in) reading 0x0000001F00000025 - a
// packed (x,y) sector pair whose y matched each client's own camera cell
// exactly, 31 on the host and 30 on the join.
typedef iVector2* (__fastcall* SectorXZFn)(ZoneManager* self, iVector2* ret,
                                           float x, float z);
SectorXZFn g_mapSectorFn = 0;
SectorXZFn g_subSectorFn = 0;
SectorXZFn g_resCoordFn  = 0;

// One sector call, plus a standing tripwire on the object's first qword. The
// buffer is a bare int pair so we never have to construct an iVector2 (its
// constructors live in the engine); the layout is {int x; int y} at offset 0.
// The tripwire is not paranoia - it is the specific check that would have caught
// the bug above at its first call instead of as an access violation minutes
// later in unrelated engine code, and it is what makes a future re-spelling of
// SectorXZFn fail loudly. Caller is inside SEH.
bool sectorCall(SectorXZFn fn, ZoneManager* zm, float x, float z,
                int* outX, int* outY) {
    if (!fn || !zm) return false;
    void* head = *(void**)zm;              // vptr; never a legal write target
    int ret[2] = { 0, 0 };
    fn(zm, (iVector2*)ret, x, z);
    if (*(void**)zm != head) {
        static bool told = false;
        if (!told) {
            told = true;
            coop::logLine("[cell] SHAPE getMapSector wrote through the "
                          "ZoneManager instead of the return buffer - the "
                          "calling convention is wrong (see SectorXZFn); "
                          "cell authority disabled to stop the corruption");
        }
        return false;
    }
    if (outX) *outX = ret[0];
    if (outY) *outY = ret[1];
    return true;
}

// getZoneBoundsT is deliberately NOT bound. It would hand back a cell's rect in
// one call, but it returns a 16-byte class through a hidden buffer pointer, and
// nothing in the headers says whether that pointer or `this` takes RCX. Both
// spellings were tried on 2026-08-03: the by-value typedef produced four
// identical junk floats and the explicit pointer form failed the "does the rect
// contain the point I asked about" check, i.e. neither convention matched.
//
// It is not needed. Walking getMapSector until the coord changes measures the
// same geometry using only an int pair in RAX, and the cell_probe scenario did
// exactly that: 4608 x 4608 u cells on an origin of -147456 (= -32 cells), with
// the predicted coord matching the engine's on both axes. A rect is a
// convenience; a wrong rect used to decide what is inside a cell is a bug.
} // namespace

// Called from engine::resolve(). Resolved via the _NV_ non-virtual aliases
// (concrete RVAs; the virtual names resolve to vtable thunks).
void resolveZoneQuery() {
    g_zoneLoadedFn = (ZoneLoadedFn)KenshiLib::GetRealAddress(
        &ZoneManager::_NV_isZoneLoadedT);
    g_zoneBeingLoadedFn = (ZoneLoadedFn)KenshiLib::GetRealAddress(
        &ZoneManager::_NV_isZoneBeingLoadedT);

    g_activeZonesFn = (ActiveZonesFn)KenshiLib::GetRealAddress(
        &ZoneManager::getAllActiveZones);
    g_zoneIsLoadedFn = (ZoneStateFn)KenshiLib::GetRealAddress(
        &ZoneMap::isLoadedMT);
    g_zoneIsLoadingFn = (ZoneStateFn)KenshiLib::GetRealAddress(
        &ZoneMap::isBeingLoadedMT);
    g_groundOnGroundFn = (GroundOnGroundFn)KenshiLib::GetRealAddress(
        &InventoryItemBase::onGround);
    g_globalZoneLoadingFn = (GlobalZoneLoadingFn)KenshiLib::GetRealAddress(
        &ZoneManager::isLoading);
    g_allNativeTownsFn = (AllNativeTownsFn)KenshiLib::GetRealAddress(
        &TownList::getAllTowns);

    // Non-virtual, so the member pointer is the real address (the RootObjectFactory
    // ::createItem precedent). getMapSector is overloaded, so it needs a typed
    // member pointer to pick the (float,float) one.
    iVector2 (ZoneManager::*pMap)(float, float) const = &ZoneManager::getMapSector;
    g_mapSectorFn = (SectorXZFn)KenshiLib::GetRealAddress(pMap);
    g_subSectorFn = (SectorXZFn)KenshiLib::GetRealAddress(&ZoneManager::getSubMapSector);
    g_resCoordFn  = (SectorXZFn)KenshiLib::GetRealAddress(
        &ZoneManager::getZoneMapFromResolutionCoord);
    bool (ZoneManager::*pActivate)(const iVector2&, int, ZoneActivationType, bool) =
        &ZoneManager::activateZoneMap;
    g_activateZoneFn = (ActivateZoneFn)KenshiLib::GetRealAddress(pActivate);
#ifdef KENSHICOOP_NET_DIAG
    static bool demandResolverLogged = false;
    if (!demandResolverLogged) {
        demandResolverLogged = true;
        char line[192];
        _snprintf(line, sizeof(line) - 1,
                  "[proc] DEMAND-RESOLVE activateZoneMap=%p status=%s",
                  (void*)g_activateZoneFn, g_activateZoneFn ? "resolved" : "unavailable");
        line[sizeof(line) - 1] = '\0'; coop::logLine(line);
    }
#endif

}

bool refreshProceduralRegionDemand(GameWorld* gw, i32 x, i32 z) {
    ZoneManager* zm = 0;
    bool called = false;
    int nativeResult = -1;
    const char* status = "unavailable";
    if (x < 0 || x > 63 || z < 0 || z > 63) {
        status = "invalid_coordinate";
    } else if (gw && g_activateZoneFn) {
        __try {
            zm = gw->zoneMgr;
            if (zm) {
                // Same raw int-pair layout as sectorCall; no engine constructors.
                const int coordinates[2] = { x, z };
                // Inclusive range 0 touches only this coordinate. The native
                // wrapper's timer 0 renews the default player lease (6 seconds),
                // even when its bool result is false because the zone is active.
                nativeResult = g_activateZoneFn(zm, (const iVector2*)coordinates, 0,
                                               ACTIVATION_PLAYER_CHARACTER, false) ? 1 : 0;
                called = true;
                status = "called";
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            status = "exception";
        }
    }
#ifdef KENSHICOOP_NET_DIAG
    static unsigned int callLogs = 0, failureLogs = 0;
    unsigned int& logs = called ? callLogs : failureLogs;
    if (logs < (called ? 32u : 8u)) {
        ++logs;
        char line[320];
        _snprintf(line, sizeof(line) - 1,
                  "[proc] DEMAND-CALL activateZoneMap=%p zone=%d,%d manager=%p "
                  "range=0 activation=%d backThread=0 status=%s nativeResult=%d called=%d",
                  (void*)g_activateZoneFn, (int)x, (int)z, zm,
                  (int)ACTIVATION_PLAYER_CHARACTER, status, nativeResult, called ? 1 : 0);
        line[sizeof(line) - 1] = '\0'; coop::logLine(line);
    }
#endif
    // Completion of activation is not loaded/captured/reconciled readiness.
    return called;
}

bool isZoneLoadedAt(GameWorld* gw, float x, float y, float z) {
    if (!gw || !g_zoneLoadedFn) return false;
    __try {
        ZoneManager* zm = gw->zoneMgr;
        if (!zm) return false;
        Ogre::Vector3 p(x, y, z);
        if (!g_zoneLoadedFn(zm, &p)) return false;
        // A block MID-LOAD hasn't materialized its baked NPCs yet - treating it
        // as loaded would far-mint a duplicate of a body about to appear.
        if (g_zoneBeingLoadedFn && g_zoneBeingLoadedFn(zm, &p)) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool cellAt(GameWorld* gw, float x, float z, int* outCx, int* outCz) {
    if (!gw || !g_mapSectorFn) return false;
    __try {
        ZoneManager* zm = gw->zoneMgr;
        if (!zm) return false;
        return sectorCall(g_mapSectorFn, zm, x, z, outCx, outCz);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool cellProbe(GameWorld* gw, float x, float y, float z, CellProbe* out) {
    if (!gw || !out) return false;
    memset(out, 0, sizeof(*out));
    __try {
        ZoneManager* zm = gw->zoneMgr;
        if (!zm) return false;
        if (sectorCall(g_mapSectorFn, zm, x, z, &out->mapX, &out->mapY))
            out->haveMap = 1;
        if (sectorCall(g_subSectorFn, zm, x, z, &out->subX, &out->subY))
            out->haveSub = 1;
        if (sectorCall(g_resCoordFn, zm, x, z, &out->resX, &out->resY))
            out->haveRes = 1;
        (void)y;   // the sector grid is 2D; y is accepted only to match callers
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

namespace {
struct LoadedObjectHandScan {
    GameWorld* world;
    unsigned int nativeType,capacity,written;
    unsigned int (*out)[5];
    float x,y,z,radius;
    bool complete;
};

TownBase* loadedNestByHand(GameWorld* world,RootObject* object,const unsigned int key[5]) {
    if (key[0]!=(unsigned int)NEST) return 0;
    // getTown resolves TownBase, including typed zero-index NEST hands.
    // Its mutable native cache belongs only to this stack-local hand.
    hand native(key[3],key[4],(itemType)key[0],key[1],key[2]);
    TownBase* base=native.getTown();
    unsigned int actual[5];
    if (!base || static_cast<RootObject*>(base)!=object ||
        base->getDataType()!=NEST || !base->isNest() || base->isTown() ||
        !base->isValid() || base->isDead() || world->getIsInKillList(base) ||
        !readObjectHand(base,actual) || memcmp(actual,key,sizeof(actual))) return 0;
    return base;
}

void appendLoadedObjectHand(LoadedObjectHandScan* scan,RootObject* object) {
    if (!object || (unsigned int)object->getDataType()!=scan->nativeType) {
        if (scan->nativeType==(unsigned int)NEST) scan->complete=false;
        return;
    }
    unsigned int key[5];
    if (!readObjectHand(object,key)) {
        scan->complete=false; return;
    }
    if (scan->nativeType==(unsigned int)NEST) {
        TownBase* base=loadedNestByHand(scan->world,object,key);
        if (!base) { scan->complete=false; return; }
        Faction* faction=base->getFaction();
        if ((base->owner && base->owner->isPlayer) || (faction && faction->isPlayer)) return;
    } else if (resolveObjectByHand(key)!=object) {
        scan->complete=false; return;
    }
    Ogre::Vector3 p=object->getPosition();
    if (!_finite(p.x) || !_finite(p.y) || !_finite(p.z)) {
        scan->complete=false; return;
    }
    if (scan->nativeType==(unsigned int)NEST) {
        TownBase* base=loadedNestByHand(scan->world,object,key);
        if (!base) { scan->complete=false; return; }
        Faction* faction=base->getFaction();
        if ((base->owner && base->owner->isPlayer) || (faction && faction->isPlayer)) return;
    }
    float dx=p.x-scan->x,dy=p.y-scan->y,dz=p.z-scan->z;
    if (dx*dx+dy*dy+dz*dz>scan->radius*scan->radius) return;
    // The near-point result is bounded; duplicate native category/zone
    // registrations must not turn one physical fixture into an ambiguity.
    for (unsigned int i=0;i<scan->written;++i)
        if (memcmp(scan->out[i],key,sizeof(key))==0) return;
    if (scan->written>=scan->capacity) { scan->complete=false; return; }
    memcpy(scan->out[scan->written++],key,sizeof(key));
}

void collectLoadedBuildingHands(GameWorld* gw,LoadedObjectHandScan* scan) {
    ZoneManager* zm=gw->zoneMgr;
    int minX,minY,maxX,maxY;
    if (!zm || !cellAt(gw,scan->x-scan->radius,scan->z-scan->radius,&minX,&minY) ||
        !cellAt(gw,scan->x+scan->radius,scan->z+scan->radius,&maxX,&maxY) ||
        minX<0 || minY<0 || maxX>=64 || maxY>=64 || minX>maxX || minY>maxY) {
        scan->complete=false; return;
    }
    static lektor<ZoneMap*> zones;
    zones.clear();
    g_activeZonesFn(zm,&zones);
    if (zones.size()>4096) { scan->complete=false; return; }
    unsigned int loaded=0;
    for (unsigned int zi=0;zi<zones.size();++zi) {
        ZoneMap* zone=zones[zi];
        if (!zone) { scan->complete=false; continue; }
        if (zone->coordinates.x<minX || zone->coordinates.x>maxX ||
            zone->coordinates.y<minY || zone->coordinates.y>maxY) continue;
        if (!g_zoneIsLoadedFn(zone) || g_zoneIsLoadingFn(zone)) {
            scan->complete=false; continue;
        }
        ZoneMapContent* content=zone->mapContent;
        if (!content || !content->loaded) { scan->complete=false; continue; }
        ++loaded;
        const BedMap& registry=content->buildingList.list;
        const size_t before=registry.size();
        for (BedMap::const_iterator cat=registry.begin();cat!=registry.end();++cat) {
            const size_t categoryBefore=cat->second.size();
            for (BedSet::const_iterator it=cat->second.begin();it!=cat->second.end();++it) {
                if (!*it) { scan->complete=false; continue; }
                // BF_ANY can repeat a pointer in its functional category.
                // Consult previous native sets without allocating a copied set.
                bool seen=false;
                for (BedMap::const_iterator prior=registry.begin();prior!=cat;++prior)
                    if (prior->second.find(*it)!=prior->second.end()) { seen=true; break; }
                if (!seen)
                    appendLoadedObjectHand(scan,reinterpret_cast<Building*>(*it));
            }
            if (categoryBefore!=cat->second.size()) scan->complete=false;
        }
        if (before!=registry.size() || !content->loaded ||
            !g_zoneIsLoadedFn(zone) || g_zoneIsLoadingFn(zone)) scan->complete=false;
    }
    const unsigned int expected=(unsigned int)((maxX-minX+1)*(maxY-minY+1));
    if (loaded!=expected) scan->complete=false;
}

void collectLoadedTownHands(GameWorld* gw,LoadedObjectHandScan* scan) {
    if (!gw->zoneMgr || !::shou || !::shou->townList) {
        scan->complete=false; return;
    }
    // Town root objects remain native/identifiable when the town is inactive.
    // Do not equate inactivity or an unloaded town-center terrain cell with
    // absence. Global save/world initialization still forbids absence verdicts.
    if (g_globalZoneLoadingFn(gw->zoneMgr)) scan->complete=false;
    lektor<RootObject*>* towns=g_allNativeTownsFn(::shou->townList);
    if (!towns) { scan->complete=false; return; }
    const unsigned int before=towns->size();
    for (unsigned int i=0;i<before;++i) appendLoadedObjectHand(scan,(*towns)[i]);
    if (before!=towns->size() || g_globalZoneLoadingFn(gw->zoneMgr)) scan->complete=false;
}

void collectLoadedNestHands(GameWorld* gw,LoadedObjectHandScan* scan) {
    SharedKing* king=::shou;
    ZoneManager* zones=gw->zoneMgr;
    if (gw!=::ou || gw->gameResetting || gw->isLoadingFromASaveGame() ||
        !zones || !king || !king->townList || g_globalZoneLoadingFn(zones)) {
        scan->complete=false; return;
    }
    TownList* list=king->townList;
    const lektor<RootObject*>& nests=list->nests;
    const unsigned int count=nests.size(),capacity=nests.capacity();
    RootObject* const* entries=nests.begin();
    if (count>4096 || count>capacity || capacity>1048576 ||
        (count && !nests.valid())) {
        scan->complete=false; return;
    }
    for (unsigned int i=0;i<count;++i) {
        if (::shou!=king || king->townList!=list || nests.size()!=count ||
            nests.capacity()!=capacity || nests.begin()!=entries ||
            (count && !nests.valid())) {
            scan->complete=false; return;
        }
        RootObject* object=nests[i];
        appendLoadedObjectHand(scan,object);
        if (::shou!=king || king->townList!=list || nests.size()!=count ||
            nests.capacity()!=capacity || nests.begin()!=entries ||
            (count && !nests.valid()) || nests[i]!=object) {
            scan->complete=false; return;
        }
    }
    // Registry completeness is only a direct parent-placement witness, not
    // authority to import, move, or recreate the native NEST graph.
    if (gw!=::ou || gw->gameResetting || gw->isLoadingFromASaveGame() ||
        gw->zoneMgr!=zones || ::shou!=king || king->townList!=list ||
        nests.size()!=count || nests.capacity()!=capacity || nests.begin()!=entries ||
        (count && !nests.valid()) || g_globalZoneLoadingFn(zones))
        scan->complete=false;
}

bool collectLoadedObjectHandsGuarded(GameWorld* gw,LoadedObjectHandScan* scan) {
    __try {
        if (scan->nativeType==(unsigned int)BUILDING) collectLoadedBuildingHands(gw,scan);
        else if (scan->nativeType==(unsigned int)NEST) collectLoadedNestHands(gw,scan);
        else collectLoadedTownHands(gw,scan);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Observation of rejected registry occurrences, never an admitted ground set.
// Only the existing INV_DUMP call supplies this optional bounded collector.
enum { REJECTED_ZONE_ITEMS_MAX=128 };
struct RejectedZoneItem {
    GroundItemRow location;
    unsigned int registryOrdinal,type,properOwner[5],inventoryOwner[5],insideBuilding[5];
    char sid[48];
    bool inventory,equipped,onGround,metadataReadable,positionReadable,positionFinite;
    bool zoneReadable,identityStable,truncated,fault,readable;
};
struct RejectedZoneItemStatus {
    unsigned int seen,written,overflow,readable,truncated,errors,faults;
    unsigned int metadataFailures,positionFailures,nonFinite,identityUnverified;
};
struct RejectedZoneItems {
    RejectedZoneItemStatus status;
    RejectedZoneItem rows[REJECTED_ZONE_ITEMS_MAX];
};

bool readRejectedZoneItemGuarded(ZoneMap* zone,Item* item,RejectedZoneItem* out) {
    // POD locals only: optional diagnostic faults must not escape into the
    // registry walk or require STL unwinding in a v100 SEH frame.
    __try {
        out->location.zoneX=zone->coordinates.x;
        out->location.zoneY=zone->coordinates.y;
        out->zoneReadable=true;
        GroundItemIdentityRow identity;
        out->metadataReadable=readGroundItemIdentity(out->location.hand,&identity);
        if (out->metadataReadable) {
            out->type=identity.item.itemType;
            memcpy(out->sid,identity.item.stringID,sizeof(out->sid));
            memcpy(out->properOwner,identity.properOwner,sizeof(out->properOwner));
            memcpy(out->inventoryOwner,identity.inventoryOwner,sizeof(out->inventoryOwner));
            memcpy(out->insideBuilding,identity.insideBuilding,sizeof(out->insideBuilding));
            out->truncated=identity.identityTruncated;
        }
        const Ogre::Vector3 p=item->getPosition();
        out->location.floor=item->floorNum;
        out->location.x=p.x;out->location.y=p.y;out->location.z=p.z;
        out->positionReadable=true;
        out->positionFinite=_finite(p.x) && _finite(p.y) && _finite(p.z);
        unsigned int actual[5];
        out->identityStable=readObjectHand(item,actual) &&
            !memcmp(actual,out->location.hand,sizeof(actual)) &&
            resolveObjectByHand(actual)==item;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void appendRejectedZoneItem(RejectedZoneItems* rejected,ZoneMap* zone,Item* item,
                            const unsigned int actual[5],unsigned int registryOrdinal,
                            bool inventory,bool equipped,bool onGround) {
    RejectedZoneItemStatus& status=rejected->status;
    ++status.seen;
    if (status.written>=REJECTED_ZONE_ITEMS_MAX) { ++status.overflow;return; }
    RejectedZoneItem& row=rejected->rows[status.written++];
    memset(&row,0,sizeof(row));
    memcpy(row.location.hand,actual,sizeof(row.location.hand));
    row.registryOrdinal=registryOrdinal;
    // These are the actual values just consumed by the native rejection branch.
    row.inventory=inventory;row.equipped=equipped;row.onGround=onGround;
    row.location.nativeOnGround=onGround;
    row.fault=!readRejectedZoneItemGuarded(zone,item,&row);
    if (!row.metadataReadable) ++status.metadataFailures;
    if (!row.positionReadable) ++status.positionFailures;
    if (row.positionReadable && !row.positionFinite) ++status.nonFinite;
    if (!row.identityStable) ++status.identityUnverified;
    if (row.truncated) ++status.truncated;
    if (row.fault) ++status.faults;
    const bool error=row.fault || !row.zoneReadable || !row.metadataReadable ||
        !row.positionReadable || !row.positionFinite || !row.identityStable;
    if (error) ++status.errors;
    row.readable=!error && !row.truncated;
    if (row.readable) ++status.readable;
}

void collectGroundRows(GameWorld* gw,GroundItemRow* rows,unsigned int capacity,
                       GroundItemCensusStatus* status,RejectedZoneItems* rejected,bool includeNonGround) {
    ZoneManager* zm=gw->zoneMgr;
    if (!zm) { status->unavailable=true; return; }
    // getAllActiveZones appends to caller-owned storage. Retain its native
    // lektor buffer (which has no owning destructor), and never copy registries.
    static lektor<ZoneMap*> zones;
    zones.clear();
    g_activeZonesFn(zm,&zones);
    status->activeZones=zones.size();
    if (status->activeZones>4096) { status->fault=true; return; }
    for (unsigned int zi=0;zi<status->activeZones;++zi) {
        ZoneMap* zone=zones[zi];
        if (!zone) { ++status->noContentZones; continue; }
        if (!g_zoneIsLoadedFn(zone) || g_zoneIsLoadingFn(zone)) {
            ++status->loadingZones; continue;
        }
        ZoneMapContent* content=zone->mapContent;
        if (!content || !content->loaded) { ++status->noContentZones; continue; }
        ++status->loadedZones;
        const ogre_unordered_set<hand>::type& items=content->items;
        const size_t before=items.size();
        for (ogre_unordered_set<hand>::type::const_iterator it=items.begin();it!=items.end();++it) {
            ++status->registryItems;
            const hand& h=*it;
            unsigned int key[5]={(unsigned int)h.type,h.container,h.containerSerial,h.index,h.serial};
            RootObject* object=resolveObjectByHand(key);
            unsigned int actual[5];
            if (!object || !object->typeIsAnItem() ||
                !readObjectHand(object,actual) || memcmp(key,actual,sizeof(key))!=0) {
                ++status->unresolved; continue;
            }
            Item* item=static_cast<Item*>(object);
            // Both modes exclude inventory/equipment; only the environment
            // coverage census retains non-ground candidates, without origin proof.
            const bool inventory=item->isInInventory;
            if (inventory) { ++status->inventoryItems; continue; }
            const bool equipped=item->isEquipped;
            if (equipped) { ++status->equippedItems; continue; }
            const bool onGround=g_groundOnGroundFn(item);
            if (!onGround) {
                ++status->notGround;
                if (rejected)
                    appendRejectedZoneItem(rejected,zone,item,actual,status->registryItems,
                        inventory,equipped,onGround);
                if (!includeNonGround) continue;
            } else ++status->groundItems;
            if (status->written>=capacity) { ++status->overflow; continue; }
            Ogre::Vector3 position=item->getPosition();
            const int floor=item->floorNum;
            GroundItemRow& row=rows[status->written];
            memcpy(row.hand,actual,sizeof(row.hand));
            row.zoneX=zone->coordinates.x; row.zoneY=zone->coordinates.y;
            row.floor=floor;
            row.x=position.x; row.y=position.y; row.z=position.z;
            row.nativeOnGround=onGround;
            ++status->written;
        }
        if (before!=items.size()) status->fault=true;
        if (!g_zoneIsLoadedFn(zone) || g_zoneIsLoadingFn(zone) || !content->loaded)
            ++status->loadingZones;
    }
}
bool collectGroundRowsGuarded(GameWorld* gw,GroundItemRow* rows,unsigned int capacity,
                              GroundItemCensusStatus* status,RejectedZoneItems* rejected,bool includeNonGround) {
    // STL iterator unwinding must stay out of this SEH wrapper on v100.
    __try {
        collectGroundRows(gw,rows,capacity,status,rejected,includeNonGround);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

unsigned int captureGroundRows(GameWorld* gw,GroundItemRow* rows,unsigned int capacity,
                               GroundItemCensusStatus* status,RejectedZoneItems* rejected,bool includeNonGround) {
    if (!status) return 0;
    memset(status,0,sizeof(*status));
    if (!gw || (!rows && capacity) || !g_activeZonesFn ||
        !g_zoneIsLoadedFn || !g_zoneIsLoadingFn || !g_groundOnGroundFn) {
        status->unavailable=true; return 0;
    }
    if (!collectGroundRowsGuarded(gw,rows,capacity,status,rejected,includeNonGround)) status->fault=true;
    status->complete=status->activeZones>0 && !status->unavailable && !status->fault &&
        !status->loadingZones && !status->noContentZones && !status->unresolved && !status->overflow;
    return status->written;
}

void logRejectedZoneItems(const RejectedZoneItems& rejected,const GroundItemCensusStatus& census,
                          GameWorld* gw,unsigned int id,unsigned long beginMs,unsigned long endMs,
                          unsigned int identityBefore,unsigned int identityAfter,
                          char* line,unsigned int capacity) {
    const RejectedZoneItemStatus& s=rejected.status;
    // "complete" covers only observations of the same registry rejection branch.
    // It is never a native ground-set, saved-origin, or admission certificate.
    const bool complete=census.complete && identityBefore==identityAfter &&
        s.seen==census.notGround && s.written==s.seen && !s.overflow && !s.errors && !s.truncated;
    _snprintf(line,capacity-1,
        "[wi] ZONE-ITEM-REJECT-SUMMARY observeOnly=1 diagCensus=%u nativeWorld=%p beginMs=%lu endMs=%lu "
        "localIdentityGeneration=%u,%u reason=notGround scope=local-native-registry-occurrences walk=shared "
        "registry=%u nativeNotGround=%u observed=%u cap=%u rows=%u readable=%u truncated=%u "
        "overflow=%u errors=%u faults=%u metadataFailures=%u positionFailures=%u nonFinite=%u "
        "identityUnverified=%u censusComplete=%d complete=%d originProof=none admission=unchanged",
        id,gw,beginMs,endMs,identityBefore,identityAfter,census.registryItems,census.notGround,
        s.seen,(unsigned int)REJECTED_ZONE_ITEMS_MAX,s.written,s.readable,s.truncated,s.overflow,
        s.errors,s.faults,s.metadataFailures,s.positionFailures,s.nonFinite,s.identityUnverified,
        census.complete?1:0,complete?1:0);
    line[capacity-1]=0;coop::logLine(line);
    for (unsigned int i=0;i<s.written;++i) {
        const RejectedZoneItem& r=rejected.rows[i];
        const GroundItemRow& p=r.location;
        _snprintf(line,capacity-1,
            "[wi] ZONE-ITEM-REJECT observeOnly=1 diagCensus=%u ordinal=%u reason=notGround "
            "zone=%d,%d floor=%d hand=%u.%u.%u.%u.%u pos=%.9g,%.9g,%.9g "
            "type=%u sid='%s' inventory=%d equipped=%d nativeOnGround=%d flagsAtReject=1 "
            "readable=%d zoneRead=%d metadataRead=%d positionRead=%d positionFinite=%d identityStable=%d "
            "truncated=%d fault=%d properOwner=%u.%u.%u.%u.%u "
            "inventoryOwner=%u.%u.%u.%u.%u inside=%u.%u.%u.%u.%u originProof=none",
            id,r.registryOrdinal,p.zoneX,p.zoneY,p.floor,p.hand[0],p.hand[1],p.hand[2],p.hand[3],p.hand[4],
            p.x,p.y,p.z,r.type,r.sid,r.inventory?1:0,r.equipped?1:0,r.onGround?1:0,
            r.readable?1:0,r.zoneReadable?1:0,r.metadataReadable?1:0,r.positionReadable?1:0,r.positionFinite?1:0,
            r.identityStable?1:0,r.truncated?1:0,r.fault?1:0,
            r.properOwner[0],r.properOwner[1],r.properOwner[2],r.properOwner[3],r.properOwner[4],
            r.inventoryOwner[0],r.inventoryOwner[1],r.inventoryOwner[2],r.inventoryOwner[3],r.inventoryOwner[4],
            r.insideBuilding[0],r.insideBuilding[1],r.insideBuilding[2],r.insideBuilding[3],r.insideBuilding[4]);
        line[capacity-1]=0;coop::logLine(line);
    }
}
} // namespace

unsigned int captureLoadedGroundItems(GameWorld* gw,GroundItemRow* rows,unsigned int capacity,
                                     GroundItemCensusStatus* status) {
    return captureGroundRows(gw,rows,capacity,status,0,false);
}

unsigned int captureLoadedEnvironmentItemCandidates(GameWorld* gw,GroundItemRow* rows,unsigned int capacity,
                                                    GroundItemCensusStatus* status) {
    return captureGroundRows(gw,rows,capacity,status,0,true);
}

void logLoadedGroundItems(GameWorld* gw) {
    const char* enabled=getenv("KENSHICOOP_INV_DUMP");
    if (!gw || !enabled || enabled[0]!='1') return;
    static unsigned long lastMs=0;
    unsigned long now=GetTickCount();
    if (lastMs && now-lastMs<15000) return;
    lastMs=now;
    static GroundItemRow rows[1024];
    static RejectedZoneItems rejected;
    static unsigned int diagnosticCensus=0;
    const unsigned int id=++diagnosticCensus;
    const unsigned int identityBefore=groundItemIdentityGeneration();
    memset(&rejected.status,0,sizeof(rejected.status));
    GroundItemCensusStatus status;
    unsigned int count=captureGroundRows(gw,rows,1024,&status,&rejected,false);
    const unsigned long endMs=GetTickCount();
    const unsigned int identityAfter=groundItemIdentityGeneration();
    char line[4096];
    _snprintf(line,sizeof(line)-1,
        "[wi] GROUND-CENSUS active=%u loaded=%u loading=%u noContent=%u registry=%u "
        "ground=%u logged=%u overflow=%u unresolved=%u notGround=%u inventory=%u equipped=%u "
        "unavailable=%d fault=%d complete=%d diagCensus=%u nativeWorld=%p beginMs=%lu endMs=%lu "
        "localIdentityGeneration=%u,%u",
        status.activeZones,status.loadedZones,status.loadingZones,status.noContentZones,
        status.registryItems,status.groundItems,status.written,status.overflow,status.unresolved,
        status.notGround,status.inventoryItems,status.equippedItems,
        status.unavailable ? 1 : 0,status.fault ? 1 : 0,status.complete ? 1 : 0,
        id,gw,now,endMs,identityBefore,identityAfter);
    line[sizeof(line)-1]='\0'; coop::logLine(line);
    logRejectedZoneItems(rejected,status,gw,id,now,endMs,identityBefore,identityAfter,line,sizeof(line));
    for (unsigned int i=0;i<count;++i) {
        GroundItemIdentityRow identity;
        bool readable=readGroundItemIdentity(rows[i].hand,&identity);
        const GroundItemRow& row=rows[i];
        _snprintf(line,sizeof(line)-1,
            "[wi] GROUND-ROW zone=%d,%d floor=%d hand=%u.%u.%u.%u.%u pos=%.3f,%.3f,%.3f "
            "read=%d sid='%s' type=%u qty=%u condition=%.3f grade=%u maker='%s' material='%s' "
            "charges=%.3f/%.3f saved=%d firstTime=%d truncated=%d "
            "instance='%s' source='%s' ref='%s' base='%s' "
            "properOwner=%u.%u.%u.%u.%u inventoryOwner=%u.%u.%u.%u.%u inside=%u.%u.%u.%u.%u",
            row.zoneX,row.zoneY,row.floor,row.hand[0],row.hand[1],row.hand[2],row.hand[3],row.hand[4],
            row.x,row.y,row.z,readable ? 1 : 0,identity.item.stringID,identity.item.itemType,
            (unsigned int)identity.item.quantity,identity.condition,(unsigned int)identity.item.level,
            identity.item.manufacturer,identity.item.material,identity.charges,identity.fullCharge,
            identity.savedInput ? 1 : 0,identity.firstTime ? 1 : 0,identity.identityTruncated ? 1 : 0,
            identity.instanceID,identity.sourceName,identity.instanceRef,identity.baseSID,
            identity.properOwner[0],identity.properOwner[1],identity.properOwner[2],
            identity.properOwner[3],identity.properOwner[4],identity.inventoryOwner[0],
            identity.inventoryOwner[1],identity.inventoryOwner[2],identity.inventoryOwner[3],
            identity.inventoryOwner[4],identity.insideBuilding[0],identity.insideBuilding[1],
            identity.insideBuilding[2],identity.insideBuilding[3],identity.insideBuilding[4]);
        line[sizeof(line)-1]='\0'; coop::logLine(line);
    }
}
#ifdef KENSHICOOP_NET_DIAG
struct BedCensusSample {
    enum { ROWS = 32 };
    BedRow rows[ROWS];
    float anchors[12];
    unsigned int na, active, loaded, loading, noContent, allBeds, nearBeds, written;
    bool fault;
};

static void collectBedRows(GameWorld* gw, BedCensusSample* s) {
    static lektor<ZoneMap*> zones; // reuse engine-allocated storage
    s->na = interestAnchors(gw, s->anchors);
    ZoneManager* zm = gw->zoneMgr;
    if (!zm) { s->fault = true; return; }
    zones.clear();
    g_activeZonesFn(zm, &zones);
    s->active = zones.size();
    if (s->active > 4096) { s->fault = true; s->active = 0; return; }
    for (unsigned int zi = 0; zi < s->active; ++zi) {
        ZoneMap* zone = zones[zi];
        if (!zone) continue;
        if (!g_zoneIsLoadedFn(zone) || g_zoneIsLoadingFn(zone)) {
            ++s->loading;
            continue;
        }
        ZoneMapContent* content = zone->mapContent;
        if (!content || !content->loaded) { ++s->noContent; continue; }
        ++s->loaded;
        const BedMap& bm = content->buildingList.list;
        const BuildingFunction kinds[2] = { BF_BED, BF_SKELETON_BED };
        for (int ki = 0; ki < 2; ++ki) {
            BedMap::const_iterator cat = bm.find(kinds[ki]);
            if (cat == bm.end()) continue;
            for (BedSet::const_iterator it = cat->second.begin();
                 it != cat->second.end(); ++it) {
                Building* b = reinterpret_cast<Building*>(*it);
                if (!b) continue;
                ++s->allBeds;
                Ogre::Vector3 p = b->getPosition();
                bool insideRadius = false;
                for (unsigned int ai = 0; ai < s->na; ++ai) {
                    float dx = p.x - s->anchors[3 * ai];
                    float dz = p.z - s->anchors[3 * ai + 2];
                    if (dx * dx + dz * dz <= 120.0f * 120.0f) {
                        insideRadius = true;
                        break;
                    }
                }
                if (!insideRadius) continue;
                ++s->nearBeds;
                if (s->written < BedCensusSample::ROWS) {
                    fillBedRow(b, zone, kinds[ki], &s->rows[s->written]);
                    ++s->written;
                }
            }
        }
    }
}

// v100 cannot put SEH in a function with STL iterator unwinding.
static bool collectBedRowsGuarded(GameWorld* gw, BedCensusSample* sample) {
    __try {
        collectBedRows(gw, sample);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void logBedCensus(GameWorld* gw) {
    if (!gw) return;
    static unsigned long lastMs = 0;
    const unsigned long now = GetTickCount();
    if (lastMs && now - lastMs < 15000) return;
    lastMs = now;
    if (!g_activeZonesFn || !g_zoneIsLoadedFn || !g_zoneIsLoadingFn) {
        coop::logLine("[bed] CENSUS unavailable: zone registry/state functions unresolved");
        return;
    }

    BedCensusSample sample = { 0 };
    if (!collectBedRowsGuarded(gw, &sample)) sample.fault = true;

    char line[768];
    _snprintf(line, sizeof(line) - 1,
              "[bed] CENSUS active=%u loaded=%u pending=%u noContent=%u "
              "all=%u near120=%u logged=%u anchors=%u fault=%d",
              sample.active, sample.loaded, sample.loading, sample.noContent,
              sample.allBeds, sample.nearBeds, sample.written, sample.na,
              sample.fault ? 1 : 0);
    line[sizeof(line) - 1] = '\0'; coop::logLine(line);
    for (unsigned int ai = 0; ai < sample.na; ++ai) {
        int cellX = 0, cellY = 0;
        bool haveCell = cellAt(gw, sample.anchors[ai * 3],
                               sample.anchors[ai * 3 + 2], &cellX, &cellY);
        bool zoneLoaded = isZoneLoadedAt(gw, sample.anchors[ai * 3],
                                        sample.anchors[ai * 3 + 1],
                                        sample.anchors[ai * 3 + 2]);
        _snprintf(line, sizeof(line) - 1,
                  "[bed] ANCHOR i=%u pos=%.1f,%.1f,%.1f cell=%d,%d mapped=%d loaded=%d",
                  ai, sample.anchors[ai * 3], sample.anchors[ai * 3 + 1],
                  sample.anchors[ai * 3 + 2], cellX, cellY, haveCell ? 1 : 0,
                  zoneLoaded ? 1 : 0);
        line[sizeof(line) - 1] = '\0'; coop::logLine(line);
    }
    for (unsigned int i = 0; i < sample.written; ++i) {
        const BedRow& r = sample.rows[i];
        _snprintf(line, sizeof(line) - 1,
                  "[bed] ROW zone=%d,%d zoneFile=%d fun=%d hand=%u.%u.%u.%u.%u "
                  "inside=%u.%u.%u.%u.%u pos=%.2f,%.2f,%.2f yaw=%.3f "
                  "floor=%d complete=%d visibleFlag=%d visibleGet=%d interiorVisible=%d "
                  "interior=%d ownerSet=%d base=%d mod=%d modified=%d "
                  "sid='%s' uid='%s' layout='%s'",
                  r.zoneX, r.zoneY, r.zoneFile, r.fun, r.hand[0], r.hand[1],
                  r.hand[2], r.hand[3], r.hand[4], r.inside[0], r.inside[1],
                  r.inside[2], r.inside[3], r.inside[4], r.x, r.y, r.z, r.yaw,
                  r.floor, r.complete, r.visibleFlag, r.visibleGet,
                  r.interiorVisible, r.interior, r.ownerSet, r.baseIndex,
                  r.modIndex, r.modified, r.sid, r.uid, r.layout);
        line[sizeof(line) - 1] = '\0'; coop::logLine(line);
    }
}
#endif

unsigned int listLoadedObjectHands(GameWorld* gw,unsigned int nativeType,
                                   float x,float y,float z,float radius,
                                   unsigned int (*out)[5],unsigned int maxOut,bool* complete) {
    if (complete) *complete=false;
    if (!complete || !gw || (!out && maxOut) || radius<0 ||
        !_finite(x) || !_finite(y) || !_finite(z) || !_finite(radius)) return 0;
    if (nativeType==(unsigned int)BUILDING) {
        if (!g_activeZonesFn || !g_zoneIsLoadedFn || !g_zoneIsLoadingFn) return 0;
    } else if (nativeType==(unsigned int)TOWN) {
        if (!g_allNativeTownsFn || !g_globalZoneLoadingFn) return 0;
    } else if (nativeType==(unsigned int)NEST) {
        if (!g_globalZoneLoadingFn) return 0;
    } else return 0;
    LoadedObjectHandScan scan;
    scan.world=gw;
    scan.nativeType=nativeType; scan.out=out; scan.capacity=maxOut; scan.written=0;
    scan.x=x; scan.y=y; scan.z=z; scan.radius=radius; scan.complete=true;
    if (!collectLoadedObjectHandsGuarded(gw,&scan)) scan.complete=false;
    *complete=scan.complete;
    return scan.written;
}
namespace {
unsigned int proceduralZones(GameWorld* world,ProceduralRegionRead* out,unsigned int cap,bool* complete) {
    static lektor<ZoneMap*> zones;
    zones.clear(); g_activeZonesFn(world->zoneMgr,&zones);
    if (zones.size()>4096) { *complete=false; return 0; }
    unsigned int n=0;
    for (unsigned int i=0;i<zones.size();++i) {
        ZoneMap* zone=zones[i];
        if (!zone) { *complete=false; continue; }
        if (!g_zoneIsLoadedFn(zone) || g_zoneIsLoadingFn(zone)) { *complete=false; continue; }
        if (n==cap) { *complete=false; continue; }
        out[n].x=zone->coordinates.x; out[n].z=zone->coordinates.y;
        out[n].complete=zone->mapContent && zone->mapContent->loaded;
        out[n].sourceLoadEpoch=0;
        // The registry lock covers only this copied invocation witness, never SDK calls.
        out[n].sourceLoadEpoch=readNativeWorldZoneEpoch(out[n].x,out[n].z);
        if (!out[n].complete) *complete=false;
        ++n;
    }
    return n;
}
unsigned int proceduralBeds(GameWorld* world,i32 x,i32 z,ProceduralBedRead* out,unsigned int cap,bool* complete) {
    static lektor<ZoneMap*> zones;
    zones.clear(); g_activeZonesFn(world->zoneMgr,&zones);
    if (zones.size()>4096) { *complete=false; return 0; }
    unsigned int n=0,matched=0;
    for (unsigned int i=0;i<zones.size();++i) {
        ZoneMap* zone=zones[i];
        if (!zone) { *complete=false; continue; }
        if (zone->coordinates.x!=x || zone->coordinates.y!=z) continue;
        ++matched;
        if (!g_zoneIsLoadedFn(zone) || g_zoneIsLoadingFn(zone) || !zone->mapContent || !zone->mapContent->loaded) { *complete=false; continue; }
        ZoneMapContent* content=zone->mapContent;
        const BedMap& registry=content->buildingList.list;
        const BuildingFunction kinds[2]={BF_BED,BF_SKELETON_BED};
        for (int kind=0;kind<2;++kind) {
            BedMap::const_iterator category=registry.find(kinds[kind]);
            if (category==registry.end()) continue;
            const size_t before=category->second.size();
            for (BedSet::const_iterator it=category->second.begin();it!=category->second.end();++it) {
                Building* bed=reinterpret_cast<Building*>(*it);
                if (!bed) { *complete=false; continue; }
                ProceduralBedRead row;
                if (!readProceduralBedNative(world,bed,&row)) { *complete=false; continue; }
                if (proceduralBedTemplate(row.object.sid) && proceduralBedOrigin(row.hand)<0) *complete=false;
                bool duplicate=false;
                for (unsigned int j=0;j<n;++j) if (memcmp(out[j].hand,row.hand,20)==0) { duplicate=true; break; }
                if (duplicate) continue;
                if (n==cap) { *complete=false; continue; }
                out[n++]=row;
            }
            if (before!=category->second.size()) *complete=false;
        }
        if (!content->loaded || !g_zoneIsLoadedFn(zone) || g_zoneIsLoadingFn(zone)) *complete=false;
    }
    if (matched!=1) *complete=false;
    return n;
}
}
unsigned int enumerateProceduralRegions(GameWorld* world,ProceduralRegionRead* out,unsigned int cap,bool* complete) {
    if (complete) *complete=false;
    if (!complete || !world || !world->zoneMgr || (!out && cap) || !g_activeZonesFn || !g_zoneIsLoadedFn || !g_zoneIsLoadingFn || !g_globalZoneLoadingFn) return 0;
    unsigned int n=0;
    __try { *complete=!g_globalZoneLoadingFn(world->zoneMgr); n=proceduralZones(world,out,cap,complete); }
    __except(EXCEPTION_EXECUTE_HANDLER) { *complete=false; }
    return n;
}
unsigned int captureProceduralBeds(GameWorld* world,i32 x,i32 z,ProceduralBedRead* out,unsigned int cap,bool* complete) {
    if (complete) *complete=false;
    if (!complete || !world || !world->zoneMgr || (!out && cap) || !g_activeZonesFn || !g_zoneIsLoadedFn || !g_zoneIsLoadingFn || !g_globalZoneLoadingFn) return 0;
    unsigned int n=0;
    bool hooks=false,loading=true,idle=false,stable=false;
    __try {
        const u64 revision=proceduralOriginRevision();
        hooks=proceduralWorldHooksReady();
        loading=g_globalZoneLoadingFn(world->zoneMgr);
        idle=proceduralRegionGenerationIdle(world,x,z);
        *complete=hooks && !loading && idle;
        n=proceduralBeds(world,x,z,out,cap,complete);
        stable=revision==proceduralOriginRevision();
        idle=idle && proceduralRegionGenerationIdle(world,x,z);
        if (!stable || !idle) *complete=false;
    }
    __except(EXCEPTION_EXECUTE_HANDLER) { *complete=false; }
#ifdef KENSHICOOP_HARNESS
    struct CensusDiagnostic { i32 x,z; DWORD at; bool used,complete; };
    static CensusDiagnostic diagnostics[32]={};
    static unsigned int nextDiagnostic=0;
    CensusDiagnostic* diagnostic=0;
    for (unsigned int i=0;i<32;++i)
        if (diagnostics[i].used && diagnostics[i].x==x && diagnostics[i].z==z) { diagnostic=&diagnostics[i]; break; }
    if (!diagnostic) {
        diagnostic=&diagnostics[nextDiagnostic++%32];
        diagnostic->used=false;
    }
    const DWORD now=GetTickCount();
    if (!diagnostic->used || diagnostic->complete!=*complete || (!*complete && now-diagnostic->at>=2000)) {
        unsigned int generated=0,replicas=0,unknown=0;
        for (unsigned int i=0;i<n;++i) {
            if (out[i].procedural) ++generated;
            if (out[i].replica) ++replicas;
            if (proceduralBedTemplate(out[i].object.sid) && proceduralBedOrigin(out[i].hand)<0) ++unknown;
        }
        char line[256];
        _snprintf(line,sizeof(line)-1,
            "[procworld] NATIVE region=%d,%d complete=%d beds=%u generated=%u replicas=%u unknown=%u hooks=%d loading=%d idle=%d stable=%d",
            x,z,*complete?1:0,n,generated,replicas,unknown,hooks?1:0,loading?1:0,idle?1:0,stable?1:0);
        line[sizeof(line)-1]=0; coop::logLine(line);
        diagnostic->x=x; diagnostic->z=z; diagnostic->at=now;
        diagnostic->used=true; diagnostic->complete=*complete;
    }
#endif
    return n;
}
#ifdef KENSHICOOP_HARNESS
void captureProceduralLoaderRegion(const void* opaque,ProceduralLoaderRegionRead* out) {
    if (!out) return;
    out->flags=0; out->x=out->z=-1;
    if (!opaque) return;
    __try {
        const RootObjectContainer* root=static_cast<const RootObjectContainer*>(opaque);
        if (root->selfType!=DataObjectContainer::TYPE_ZONEMAP) return;
        out->flags|=1;
        const ZoneMapContent* content=static_cast<const ZoneMapContent*>(root);
        const ZoneMap* zone=content->zoneMap;
        if (!zone) return;
        out->flags|=2;
        if (zone->mapContent!=content) return;
        out->flags|=4;
        out->x=zone->coordinates.x; out->z=zone->coordinates.y;
        out->flags|=8;
    } __except(EXCEPTION_EXECUTE_HANDLER) { out->flags|=16; }
}
#endif
bool nativeZoneOwnsItemSave(Item* item,GameDataContainer* destination,i32 x,i32 z) {
    __try {
        if (!item || !destination || !g_zoneIsLoadedFn || !g_zoneIsLoadingFn) return false;
        ZoneMap* zone=item->getZoneMapLocation();
        if (!zone || zone->coordinates.x!=x || zone->coordinates.y!=z ||
            !g_zoneIsLoadedFn(zone) || g_zoneIsLoadingFn(zone)) return false;
        ZoneMapContent* content=zone->mapContent;
        return content && content->loaded && content->zoneMap==zone &&
            content->selfType==DataObjectContainer::TYPE_ZONEMAP && content->objectDatas==destination;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool proceduralRegionAtObject(void* opaque,i32* x,i32* z) {
    if (!opaque || !x || !z) return false;
    __try {
        ZoneMap* zone=static_cast<Building*>(opaque)->getZoneMapLocation();
        if (!zone || !g_zoneIsLoadedFn || !g_zoneIsLoadingFn || !g_zoneIsLoadedFn(zone) || g_zoneIsLoadingFn(zone) || !zone->mapContent || !zone->mapContent->loaded) return false;
        *x=zone->coordinates.x; *z=zone->coordinates.y; return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
namespace {
bool loadedReferencesClear(GameWorld* world,Building* bed) {
    unsigned int h[5]; if (!readObjectHand(bed,h)) return false;
    static lektor<ZoneMap*> zones;
    zones.clear(); g_activeZonesFn(world->zoneMgr,&zones);
    if (zones.size()>4096 || g_globalZoneLoadingFn(world->zoneMgr)) return false;
    for (unsigned int i=0;i<zones.size();++i) {
        ZoneMap* zone=zones[i];
        if (!zone || !g_zoneIsLoadedFn(zone) || g_zoneIsLoadingFn(zone) || !zone->mapContent || !zone->mapContent->loaded) return false;
        ZoneMapContent* content=zone->mapContent;
        const BedMap& registry=content->buildingList.list;
        for (BedMap::const_iterator cat=registry.begin();cat!=registry.end();++cat)
            for (BedSet::const_iterator it=cat->second.begin();it!=cat->second.end();++it) {
                Building* other=reinterpret_cast<Building*>(*it);
                if (!other) return false;
                if (other==bed) continue;
                const hand& inside=other->isInsideBuilding;
                unsigned int parent[5]={(unsigned int)inside.type,inside.container,inside.containerSerial,inside.index,inside.serial};
                if (memcmp(parent,h,20)==0 || other->furnitureParentBuilding()==bed) return false;
            }
        const unsigned int before=content->things.size();
        if (before>65536) return false;
        for (unsigned int j=0;j<before;++j) {
            RootObject* object=content->things[j];
            if (!object) return false;
            if (object->getDataType()==CHARACTER && !proceduralCharacterReferencesClear(object,h)) return false;
        }
        if (before!=content->things.size() || !content->loaded || g_zoneIsLoadingFn(zone)) return false;
    }
    return true;
}
}
bool proceduralLoadedReferencesClear(GameWorld* world,void* bed) {
    if (!world || !world->zoneMgr || !bed || !g_activeZonesFn || !g_globalZoneLoadingFn || !g_zoneIsLoadedFn || !g_zoneIsLoadingFn) return false;
    __try { return loadedReferencesClear(world,static_cast<Building*>(bed)); }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace engine
} // namespace coop

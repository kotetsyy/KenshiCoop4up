#include <string.h>
#include "NativeEnvironmentRootState.h"
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
#include "EngineProcedural.h"
#include "../CoopLog.h"
#include <windows.h>
#include <float.h>
#include <stdio.h>
#include <memory>
#include <core/Functions.h>
#include <kenshi/GameWorld.h>
#include <kenshi/GameData.h>
#include <kenshi/GameDataManager.h>
#include <kenshi/GameSaveState.h>
#include <kenshi/RootObjectFactory.h>
#include <kenshi/Town.h>
#include <kenshi/Faction.h>
#include <kenshi/Globals.h>
#include <kenshi/SharedKing.h>
#include <kenshi/ThreadClass.h>

namespace coop { namespace engine {
namespace {
enum { ROOT_BYTE_LIMIT=65536, ROOT_REGISTRY_LIMIT=4096, ROOT_ZONE_LIMIT=512 };

bool reject(const char** failure,const char* reason) {
    if (failure) *failure=reason;
    return false;
}
__declspec(thread) GameWorld* rootReadWorld=0;
__declspec(thread) unsigned rootReadDepth=0;

// Exact installed 1.0.65 worker protocol, not the unrelated BirdManager worker.
// The original GPU pump waits for completion; holding its completion mutex
// additionally prevents startRunning from publishing another background run.
bool rootWorkerBody(const unsigned char* image,unsigned rva,unsigned size,u64 expected) {
    MEMORY_BASIC_INFORMATION page={0};
    const unsigned char* code=image+rva;
    if (!VirtualQuery(code,&page,sizeof(page)) || page.AllocationBase!=image ||
        page.Type!=MEM_IMAGE || page.State!=MEM_COMMIT || (page.Protect&PAGE_GUARD) ||
        !(page.Protect&(PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY)) ||
        code+size>static_cast<const unsigned char*>(page.BaseAddress)+page.RegionSize) return false;
    u64 hash=14695981039346656037ui64;
    for (unsigned i=0;i<size;++i) { hash^=code[i];hash*=1099511628211ui64; }
    return hash==expected;
}
bool rootWorkerABI(const unsigned char* image,ThreadClass* worker) {
    static_assert(sizeof(boost::shared_mutex)==32,"Native shared_mutex layout changed");
    static_assert(offsetof(ThreadClass,runMute)==0x48,"Native run mutex moved");
    static_assert(offsetof(ThreadClass,lockedWhileRunningMute)==0x68,"Native completion mutex moved");
    if (!image || !worker || *reinterpret_cast<const void* const*>(worker)!=image+0x17214b8)
        return false;
    const size_t* table=reinterpret_cast<const size_t*>(image+0x17214b8);
    if (table[1]!=reinterpret_cast<size_t>(image+0x158b1) ||
        table[2]!=reinterpret_cast<size_t>(image+0x39482) ||
        table[3]!=reinterpret_cast<size_t>(image+0x42c30)) return false;
    return rootWorkerBody(image,0x3bed70,160,0x656bbebe4f5d99cbui64) &&
        rootWorkerBody(image,0x25f8c0,75,0x67b9b03646b6d565ui64) &&
        rootWorkerBody(image,0x25fca0,389,0xbae7dfeba73a2023ui64) &&
        rootWorkerBody(image,0x25fbe0,17,0xac3b10f0c7b2c0f5ui64) &&
        rootWorkerBody(image,0x25c3d0,165,0x624f33decb0891b2ui64) &&
        rootWorkerBody(image,0x786e00,799,0xd1301bcf196d28ecui64);
}
class RootWorkerReadLease {
    ThreadClass* worker;
    RootWorkerReadLease(const RootWorkerReadLease&);
    RootWorkerReadLease& operator=(const RootWorkerReadLease&);
    bool enterBody(GameWorld* world,const char** failure) {
        const unsigned char* image=reinterpret_cast<const unsigned char*>(GetModuleHandleA(0));
        if (!world || rootReadDepth!=1 || rootReadWorld!=world || world!=::ou ||
            reinterpret_cast<const void*>(world)!=image+0x21330b0)
            return reject(failure,"nest-capture-outside-native-read-frame");
        ThreadClass* current=reinterpret_cast<ThreadClass*>(world->_AINonRenderThread);
        if (!rootWorkerABI(image,current))
            return reject(failure,"nest-capture-world-worker-abi");
        if (!current->lockedWhileRunningMute.try_lock())
            return reject(failure,"nest-capture-world-worker-busy");
        worker=current;
        return currentBody(world,failure);
    }
    bool currentBody(GameWorld* world,const char** failure) const {
        if (!worker || rootReadDepth!=1 || rootReadWorld!=world || world!=::ou ||
            reinterpret_cast<ThreadClass*>(world->_AINonRenderThread)!=worker)
            return reject(failure,"nest-capture-world-worker-changed");
        if (!worker->runMute.try_lock_shared())
            return reject(failure,"nest-capture-world-worker-start-pending");
        const bool running=worker->_running;
        worker->runMute.unlock_shared();
        return !running || reject(failure,"nest-capture-world-worker-running");
    }
public:
    RootWorkerReadLease():worker(0) {}
    ~RootWorkerReadLease() { if (worker) worker->lockedWhileRunningMute.unlock(); }
    bool enter(GameWorld* world,const char** failure) {
        __try { return enterBody(world,failure); }
        __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
            return reject(failure,"nest-capture-world-worker-fault");
        }
    }
    bool current(GameWorld* world,const char** failure) const {
        __try { return currentBody(world,failure); }
        __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
            return reject(failure,"nest-capture-world-worker-fault");
        }
    }
};

void words(const hand& h,unsigned int out[5]) {
    out[0]=(unsigned int)h.type;out[1]=h.container;out[2]=h.containerSerial;
    out[3]=h.index;out[4]=h.serial;
}
bool textValid(const std::string& value,size_t limit) {
    return !value.empty() && value.size()<limit && !memchr(value.data(),0,value.size());
}
// These containers and the save envelopes are exclusively ours. A copied native
// GameSaveState is only an envelope: its records/instance stay in this source.
// This capture never invokes a native load into a live object.
struct RootCapsule {
    GameDataContainer source;
    std::auto_ptr<GameSaveState> save; // Must die before source.
};
struct RootFence {
    GameWorld* world;
    RootObjectFactory* factory;
    TownList* list;
    const RootObject* const* entries;
    unsigned count,capacity,generation;
    u64 environmentRevision,proceduralRevision;
};
bool fenceBody(GameWorld* world,const EnvironmentGroupCensus& groups,RootFence* out,
        const char** failure) {
    if (!world || world!=::ou || world->gameResetting || world->isLoadingFromASaveGame() ||
        !world->theFactory || !environmentItemHooksReady() || !::shou || !::shou->townList)
        return reject(failure,"nest-capture-current-world");
    const unsigned generation=groundItemIdentityGeneration();
    const u64 env=environmentOriginRevision(),proc=proceduralOriginRevision();
    if (!generation || !env || !proc || groups.world!=world ||
        groups.identityGeneration!=generation || !groups.census.current(env) ||
        groups.rows.size()>ENVIRONMENT_ITEMS_MAX || nativeEnvironmentGroupSavedAliasesActive() ||
        environmentLoadedSerialiseAliasesArmed())
        return reject(failure,"nest-capture-census-source");
    unsigned delayed=~0u;
    // This reads the actual resolved lektor<DelayedSpawnMsg*> in the existing
    // native generation adapter. Zero closes EVERY typed delayed message, not
    // merely messages whose possibly-unresolved parent happens to match us.
    if (!proceduralBootstrapGenerationIdle(world,&delayed) || delayed ||
        !world->theFactory->todoList.empty() || !world->sysMessageList.empty())
        return reject(failure,"nest-capture-native-work");
    if (!world->killListPhase0.empty() || !world->killListPhase1.empty() ||
        !world->killListPhase2.empty()) return reject(failure,"nest-capture-pending-root-kills");
    if (world->dynamicDestroyBuildingsList.size() || !world->destroyListTBM.empty())
        return reject(failure,"nest-capture-pending-building-removal");
    if (!world->nestBatcherKillList.empty()) return reject(failure,"nest-capture-pending-batcher-removal");
    if (world->mainUpdateListRemovalQueue.size()) return reject(failure,"nest-capture-pending-character-removal");
    TownList* list=::shou->townList;
    const lektor<RootObject*>& nests=list->nests;
    const unsigned count=nests.size(),capacity=nests.capacity();
    if (count>ROOT_REGISTRY_LIMIT || count>capacity || capacity>1048576 ||
        (count && !nests.valid())) return reject(failure,"nest-capture-registry-shape");
    out->world=world;out->factory=world->theFactory;out->list=list;
    out->entries=nests.begin();out->count=count;out->capacity=capacity;
    out->generation=generation;out->environmentRevision=env;out->proceduralRevision=proc;
    if (env!=environmentOriginRevision() || proc!=proceduralOriginRevision() ||
        generation!=groundItemIdentityGeneration()) return reject(failure,"nest-capture-fence-changed");
    return true;
}
bool readFence(GameWorld* world,const EnvironmentGroupCensus& groups,RootFence* out,
        const char** failure) {
    __try { return fenceBody(world,groups,out,failure); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return reject(failure,"nest-capture-fence-fault");
    }
}
bool sameFence(const RootFence& a,const RootFence& b) {
    return a.world==b.world && a.factory==b.factory && a.list==b.list && a.entries==b.entries &&
        a.count==b.count && a.capacity==b.capacity && a.generation==b.generation &&
        a.environmentRevision==b.environmentRevision && a.proceduralRevision==b.proceduralRevision;
}
bool sameGroupSources(const EnvironmentGroupCensus& a,const EnvironmentGroupCensus& b) {
    if (a.world!=b.world || a.identityGeneration!=b.identityGeneration || a.rows.size()!=b.rows.size())
        return false;
    for (unsigned i=0;i<a.rows.size();++i) {
        const NativeEnvironmentGroupSource& x=a.rows[i].source;
        const NativeEnvironmentGroupSource& y=b.rows[i].source;
        if (!x.complete || !y.complete || x.identityGeneration!=y.identityGeneration ||
            x.firstTime!=y.firstTime || memcmp(x.groupHand,y.groupHand,20) ||
            memcmp(x.homeHand,y.homeHand,20) || strncmp(x.groupSID,y.groupSID,128) ||
            strncmp(x.sourceName,y.sourceName,128) || strncmp(x.instanceID,y.instanceID,128)) return false;
    }
    return true;
}
bool immutableFaction(GameWorld* world,Faction* faction) {
    if (!faction || faction->isPlayer) return false;
    GameData* data=faction->getData();
    return data && data->type==FACTION && textValid(data->stringID,128) &&
        world->gamedata.getData(data->stringID)==data && data->getSourceContainer()==&world->gamedata;
}
bool rootOnlyLiveBody(GameWorld* world,TownBase* root,const unsigned int h[5],
        const EnvironmentGroupCensus& groups,const char** failure) {
    hand native(h[3],h[4],(itemType)h[0],h[1],h[2]);
    unsigned int actual[5]={0};
    if (h[0]!=(unsigned int)NEST || native.getTown()!=root || !root ||
        root->getDataType()!=NEST || !root->isNest() || root->isTown() ||
        !root->isValid() || root->isDead() || world->getIsInKillList(root))
        return reject(failure,"nest-capture-native-roundtrip");
    words(root->getHandle(),actual);
    if (memcmp(h,actual,20) || (root->owner && !immutableFaction(world,root->owner)))
        return reject(failure,"nest-capture-owner-or-handle");
    GameData* recipe=root->getGameData();
    if (!recipe || !textValid(recipe->stringID,128) ||
        world->gamedata.getData(recipe->stringID)!=recipe ||
        recipe->getSourceContainer()!=&world->gamedata ||
        (recipe->type!=TOWN && recipe->type!=NEST))
        return reject(failure,"nest-capture-immutable-template");
    if (root->nestBatcher) return reject(failure,"nest-capture-nest-batcher-dependency");
    if (root->townType!=TOWN_NEST || !root->isInsideBuilding.isNull() || root->getInventory() ||
        root->getOwnerships() || !root->occupiers.empty() || root->artifacts.size() ||
        root->residentsSpawned.size() || root->residentsSpawned_BarsOrSomething.size() ||
        root->defaultResident || !root->buildingsManager.buildingEntities.empty() ||
        !root->buildingsManager.instancesManagers.empty() || root->buildingsManager.signs.size())
        return reject(failure,"nest-capture-mutable-root-dependency");
    if (root->myZoneCoverage.size()>ROOT_ZONE_LIMIT || root->factionsResidentHere.size()>64)
        return reject(failure,"nest-capture-native-metadata-cap");
    for (auto i=root->factionsResidentHere.begin();i!=root->factionsResidentHere.end();++i)
        if (!immutableFaction(world,*i)) return reject(failure,"nest-capture-resident-faction");
    for (unsigned i=0;i<groups.rows.size();++i) {
        const NativeEnvironmentGroupSource& source=groups.rows[i].source;
        if (!source.complete || source.identityGeneration!=groups.identityGeneration)
            return reject(failure,"nest-capture-group-source-incomplete");
        if (!memcmp(source.homeHand,h,20))
            return reject(failure,"nest-capture-owned-item-group");
        if (nativeEnvironmentGroupMutationUnresolved(world,source))
            return reject(failure,"nest-capture-group-mutation");
    }
    return true;
}
bool rootOnlyLive(GameWorld* world,TownBase* root,const unsigned int h[5],
        const EnvironmentGroupCensus& groups,const char** failure) {
    __try { return rootOnlyLiveBody(world,root,h,groups,failure); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return reject(failure,"nest-capture-root-read-fault");
    }
}
bool resolveRootBody(GameWorld* world,const EnvironmentAnchor& wanted,const RootFence& fence,
        TownBase** out,unsigned int h[5],const char** failure) {
    unsigned matches=0;TownBase* selected=0;
    const lektor<RootObject*>& nests=fence.list->nests;
    for (unsigned i=0;i<fence.count;++i) {
        RootObject* candidate=nests[i];unsigned int current[5]={0};EnvironmentAnchor got={};
        if (!candidate || candidate->getDataType()!=NEST)
            return reject(failure,"nest-capture-registry-entry");
        words(candidate->getHandle(),current);
        if (!readEnvironmentTownIdentity(world,current,&got))
            return reject(failure,"nest-capture-registry-identity");
        hand native(current[3],current[4],(itemType)current[0],current[1],current[2]);
        if (native.getTown()!=candidate) return reject(failure,"nest-capture-registry-roundtrip");
        if (!strcmp(got.sid,wanted.sid) && got.x==wanted.x && got.y==wanted.y && got.z==wanted.z) {
            if (memcmp(&got,&wanted,sizeof(got))) return reject(failure,"nest-capture-anchor-conflict");
            selected=static_cast<TownBase*>(candidate);memcpy(h,current,20);++matches;
        }
    }
    if (matches!=1) return reject(failure,matches?"nest-capture-anchor-ambiguous":"nest-capture-anchor-missing");
    if (!::shou || ::shou->townList!=fence.list || nests.size()!=fence.count ||
        nests.capacity()!=fence.capacity || nests.begin()!=fence.entries)
        return reject(failure,"nest-capture-registry-changed");
    *out=selected;return true;
}
bool resolveRoot(GameWorld* world,const EnvironmentAnchor& wanted,const RootFence& fence,
        TownBase** out,unsigned int h[5],const char** failure) {
    __try { return resolveRootBody(world,wanted,fence,out,h,failure); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return reject(failure,"nest-capture-registry-fault");
    }
}
bool traceRootAnchor(GameWorld* world,const RootFence& fence,unsigned index,EnvironmentAnchor* out) {
    __try {
        const lektor<RootObject*>& nests=fence.list->nests;
        if (index>=fence.count || nests.size()!=fence.count || nests.capacity()!=fence.capacity ||
            nests.begin()!=fence.entries || groundItemIdentityGeneration()!=fence.generation) return false;
        RootObject* candidate=nests[index];
        if (!candidate || candidate->getDataType()!=NEST) return false;
        unsigned h[5]={0};words(candidate->getHandle(),h);
        return readEnvironmentTownIdentity(world,h,out);
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool nativeEntry(const void* entry,intptr_t expected) {
    const unsigned char* code=static_cast<const unsigned char*>(entry);
    if ((intptr_t)entry==expected) return true;
    if (!code || code[0]!=0xe9) return false;
    int displacement=0;memcpy(&displacement,code+1,4);
    return (intptr_t)(code+5+displacement)==expected;
}
bool serializerBody(TownBase* root,const char** failure) {
    const intptr_t serialise=KenshiLib::GetRealAddress(&TownBase::_NV_serialise);
    const intptr_t saveState=KenshiLib::GetRealAddress(&TownBase::_NV_saveState);
    const void* const* table=*reinterpret_cast<const void* const* const*>(root);
    const unsigned char serialiseEntry[]={0x40,0x55,0x53,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56};
    const unsigned char saveEntry[]={0x48,0x8b,0xc4,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57};
    if (!serialise || !saveState || memcmp((const void*)serialise,serialiseEntry,sizeof(serialiseEntry)) ||
        memcmp((const void*)saveState,saveEntry,sizeof(saveEntry)) ||
        !nativeEntry(table[0x88/8],serialise) || !nativeEntry(table[0x2a8/8],saveState))
        return reject(failure,"nest-capture-native-serializer-contract");
    return true;
}
void invokeSave(TownBase* root,GameDataContainer* source,GameData* collection,GameSaveState** out) {
    // Original TownBase.serialise (mapped 36e7b0), not updateFrom, a clone of a
    // live save graph, or hand-authored zero population state.
    *out=new GameSaveState(root->_NV_serialise(source,collection,0));
}
bool serialiseRoot(TownBase* root,RootCapsule& capsule,const std::string& name,
        const std::string& collectionID,const std::string& empty,const char** failure) {
    __try {
        if (!serializerBody(root,failure)) return false;
        capsule.source.setName(name);
        GameData* collection=capsule.source.createNewData(INSTANCE_COLLECTION,collectionID,empty);
        if (!collection) return reject(failure,"nest-capture-collection-create");
        GameSaveState* saved=0;
        invokeSave(root,&capsule.source,collection,&saved);
        capsule.save.reset(saved);
        return saved!=0 || reject(failure,"nest-capture-native-save-envelope");
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return reject(failure,"nest-capture-native-serialize-fault");
    }
}

template<class Map> const typename Map::mapped_type* value(const Map& map,const char* key) {
    for (typename Map::const_iterator i=map.begin();i!=map.end();++i)
        if (i->first==key) return &i->second;
    return 0;
}
bool indexed(const std::string& key,const char* prefix,unsigned* index) {
    const size_t n=strlen(prefix);
    if (key.size()<=n || memcmp(key.data(),prefix,n)) return false;
    if (key.size()>n+1 && key[n]=='0') return false;
    unsigned number=0;
    for (size_t i=n;i<key.size();++i) {
        if (key[i]<'0' || key[i]>'9' || number>ROOT_REGISTRY_LIMIT/10) return false;
        number=number*10+(unsigned)(key[i]-'0');
    }
    if (number>=ROOT_REGISTRY_LIMIT) return false;
    *index=number;return true;
}
bool commonRecord(GameDataContainer& source,GameWorld* world,GameData* data,const char** failure) {
    if (!data || data->getSourceContainer()!=&source || !textValid(data->stringID,256) ||
        source.getData(data->stringID)!=data || world->gamedata.getData(data->stringID) ||
        !data->objectReferences.empty() || !data->filesdata.empty() ||
        !data->vecdata.empty() || !data->quatdata.empty())
        return reject(failure,"nest-capture-owned-record-or-unsupported-edge");
    return true;
}
bool validateState(GameWorld* world,GameData* state,const unsigned int h[5],
        const NativeEmptyNestPopulation& population,const char** failure) {
    if (!state->instances.empty() || state->idata.size()>6+2*ROOT_ZONE_LIMIT ||
        state->sdata.size()>65 || state->bdata.size()!=6 || state->fdata.size()!=5)
        return reject(failure,"nest-capture-root-state-shape");
    static const char* handKeys[]={"handTYPE","handC","handCS","handI","handS"};
    for (unsigned i=0;i<5;++i) {
        const int* word=value(state->idata,handKeys[i]);
        if (!word || (unsigned int)*word!=h[i]) return reject(failure,"nest-capture-saved-self-hand");
    }
    const int* artifacts=value(state->idata,"artifacts count");
    if (!artifacts || *artifacts) return reject(failure,"nest-capture-saved-artifacts");
    unsigned zoneX=0,zoneY=0,maxX=0,maxY=0;
    for (auto i=state->idata.begin();i!=state->idata.end();++i) {
        bool known=i->first=="artifacts count";
        for (unsigned j=0;j<5;++j) if (i->first==handKeys[j]) known=true;
        unsigned index=0;
        if (indexed(i->first,"zzX",&index)) { ++zoneX;if (index>maxX) maxX=index;known=true; }
        if (indexed(i->first,"zzY",&index)) { ++zoneY;if (index>maxY) maxY=index;known=true; }
        if (!known) return reject(failure,"nest-capture-unknown-saved-handle-or-integer");
    }
    if (zoneX!=zoneY || zoneX>ROOT_ZONE_LIMIT ||
        (zoneX && (maxX+1!=zoneX || maxY+1!=zoneY)))
        return reject(failure,"nest-capture-zone-metadata-closure");
    static const char* boolKeys[]={"is nest","discovered","recently discovered","explored","ded","started"};
    for (unsigned i=0;i<6;++i)
        if (!value(state->bdata,boolKeys[i])) return reject(failure,"nest-capture-unknown-saved-boolean");
    if (!*value(state->bdata,"is nest")) return reject(failure,"nest-capture-not-native-nest-state");
    if (population.identityGeneration!=groundItemIdentityGeneration() ||
        memcmp(population.rootHand,h,20) || population.originalPlatoonMatches ||
        population.populationReferences[0] || population.populationReferences[1] ||
        population.populationReferences[2])
        return reject(failure,"nest-capture-population-witness");
    // Ctor94bc40 ->94a340 ->8f3d10 initializes state 0 declarations to +0;
    // NEST setup only seeds states 1/2. State 0 has no original save edge, so
    // reject any runtime deviation instead of silently losing unsaved state.
    const float initialOriginal=0.0f;
    if (population.declaredCurrent[0]!=0 ||
        memcmp(&population.declaredOriginal[0],&initialOriginal,sizeof(float)))
        return reject(failure,"nest-capture-unsaved-population-state-zero");
    // The original writer persists states 1/2 declarations, including positive
    // planned targets. Actual emptiness is supplied by reference/home closure,
    // never by manufacturing zero plans in these native save fields.
    static const char* floatKeys[]={"tod","popd","pop","popd2","pop2"};
    const float plans[]={0.0f,(float)population.declaredCurrent[1],population.declaredOriginal[1],
        (float)population.declaredCurrent[2],population.declaredOriginal[2]};
    for (unsigned i=0;i<5;++i) {
        const float* number=value(state->fdata,floatKeys[i]);
        if (!number || !_finite(*number) || (i && memcmp(number,&plans[i],sizeof(float))))
            return reject(failure,"nest-capture-saved-population-or-float");
    }
    unsigned factions=0,maxFaction=0;
    for (auto i=state->sdata.begin();i!=state->sdata.end();++i) {
        unsigned index=0;
        if (i->first!="faction" && !indexed(i->first,"factions here",&index))
            return reject(failure,"nest-capture-unknown-saved-string-edge");
        if (i->first!="faction") { ++factions;if (index>maxFaction) maxFaction=index; }
        if (i->second.empty()) {
            if (i->first!="faction") return reject(failure,"nest-capture-empty-faction-reference");
        } else {
            GameData* faction=world->gamedata.getData(i->second);
            if (!faction || faction->type!=FACTION || faction->getSourceContainer()!=&world->gamedata)
                return reject(failure,"nest-capture-missing-faction-record");
        }
    }
    if (!value(state->sdata,"faction") || (factions && maxFaction+1!=factions))
        return reject(failure,"nest-capture-faction-reference-closure");
    return true;
}
bool validateGraphBody(GameWorld* world,RootCapsule& capsule,GameData* recipe,
        const EnvironmentAnchor& anchor,const unsigned int h[5],
        const NativeEmptyNestPopulation& population,const char** failure) {
    GameSaveState* save=capsule.save.get();
    if (!save || save->dataSource!=&capsule.source || save->baseData!=recipe ||
        save->firstTime || !save->instance || !textValid(save->instanceID,256) ||
        save->states.size()!=1 || capsule.source._getAllData().size()!=2)
        return reject(failure,"nest-capture-root-envelope-closure");
    GameData* state=0;GameData* collection=0;
    for (auto i=capsule.source._getAllData().begin();i!=capsule.source._getAllData().end();++i) {
        GameData* data=i->second;
        if (!commonRecord(capsule.source,world,data,failure)) return false;
        if (data->type==GAMESTATE_TOWN && !state) state=data;
        else if (data->type==INSTANCE_COLLECTION && !collection) collection=data;
        else return reject(failure,"nest-capture-extra-owned-record");
    }
    if (!state || !collection || collection->instances.size()!=1 ||
        !collection->bdata.empty() || !collection->sdata.empty() ||
        !collection->idata.empty() || !collection->fdata.empty())
        return reject(failure,"nest-capture-collection-closure");
    const auto instance=collection->instances.begin();
    const auto savedState=save->states.begin();
    if (&instance->second!=save->instance || instance->first!=save->instanceID ||
        instance->second.refID!=recipe->stringID || savedState->first!=GAMESTATE_TOWN ||
        savedState->second!=state || instance->second.stateIDs.size()!=1 ||
        instance->second.stateIDs[0]!=state->stringID)
        return reject(failure,"nest-capture-missing-owned-state-or-instance");
    const Ogre::Vector3& pos=instance->second.pos;
    const Ogre::Quaternion& rot=instance->second.rot;
    if (!_finite(pos.x) || !_finite(pos.y) || !_finite(pos.z) ||
        pos.x!=anchor.x || pos.y!=anchor.y || pos.z!=anchor.z ||
        !_finite(rot.w) || !_finite(rot.x) || !_finite(rot.y) || !_finite(rot.z) ||
        // Original TownBase::serialise copies Ogre::Quaternion::ZERO from its
        // actual import at native RVA 0x2247f80. Preserve that native root-save
        // sentinel; it is not an oriented physical Item and must not be
        // rewritten to IDENTITY.
        rot.w!=0.0f || rot.x!=0.0f || rot.y!=0.0f || rot.z!=0.0f)
        return reject(failure,"nest-capture-native-pose");
    return validateState(world,state,h,population,failure);
}
bool validateGraph(GameWorld* world,RootCapsule& capsule,GameData* recipe,
        const EnvironmentAnchor& anchor,const unsigned int h[5],
        const NativeEmptyNestPopulation& population,const char** failure) {
    __try { return validateGraphBody(world,capsule,recipe,anchor,h,population,failure); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return reject(failure,"nest-capture-owned-graph-fault");
    }
}

bool exactValue(float a,float b) { return memcmp(&a,&b,sizeof(a))==0; }
template<class T> bool exactValue(const T& a,const T& b) { return a==b; }
template<class Map> bool sameMap(const Map& a,const Map& b) {
    if (a.size()!=b.size()) return false;
    for (typename Map::const_iterator i=a.begin();i!=a.end();++i) {
        const typename Map::const_iterator found=b.find(i->first);
        if (found==b.end() || !exactValue(i->second,found->second)) return false;
    }
    return true;
}
bool sameContainerBody(GameDataContainer& a,GameDataContainer& b,const char** failure,bool fileReadback) {
    if (a._getAllData().size()!=b._getAllData().size()) return reject(failure,"nest-capture-codec-record-count");
    for (auto i=a._getAllData().begin();i!=a._getAllData().end();++i) {
        const GameData* x=i->second;GameData* y=x?b.getData(x->stringID):0;
        if (!x || !y) return reject(failure,"nest-capture-codec-record-missing");
        if (x->getSourceContainer()!=&a || y->getSourceContainer()!=&b)
            return reject(failure,"nest-capture-codec-source-container-mismatch");
        // The native file loader preserves SIDs but allocates new container-local
        // numeric IDs. Prove both indexes and the complete SID bijection instead
        // of treating the producer's integer as a cross-container identity.
        if (i->first!=x->id || a.getData(x->id)!=x || a.getData(x->stringID)!=x ||
            b.getData(y->id)!=y || b.getData(y->stringID)!=y)
            return reject(failure,"nest-capture-codec-record-index-mismatch");
        if (x->type!=y->type) return reject(failure,"nest-capture-codec-record-type-mismatch");
        // Independent native producers must still agree exactly. Only genuine
        // file readback may use the native reader's proved index reconstruction.
        if (!fileReadback && x->id!=y->id) return reject(failure,"nest-capture-codec-record-id-mismatch");
        if (x->currentID!=y->currentID) return reject(failure,"nest-capture-codec-record-current-id-mismatch");
        if (x->name!=y->name) return reject(failure,"nest-capture-codec-record-name-mismatch");
        if (x->stringID!=y->stringID) return reject(failure,"nest-capture-codec-record-string-id-mismatch");
        if (!sameMap(x->bdata,y->bdata)) return reject(failure,"nest-capture-codec-bool-data-mismatch");
        if (!sameMap(x->sdata,y->sdata)) return reject(failure,"nest-capture-codec-string-data-mismatch");
        if (!sameMap(x->idata,y->idata)) return reject(failure,"nest-capture-codec-int-data-mismatch");
        if (!sameMap(x->fdata,y->fdata)) return reject(failure,"nest-capture-codec-float-data-mismatch");
        if (!sameMap(x->filesdata,y->filesdata)) return reject(failure,"nest-capture-codec-file-data-mismatch");
        if (!sameMap(x->vecdata,y->vecdata)) return reject(failure,"nest-capture-codec-vector-data-mismatch");
        if (!sameMap(x->quatdata,y->quatdata)) return reject(failure,"nest-capture-codec-quaternion-data-mismatch");
        if (!x->objectReferences.empty() || !y->objectReferences.empty())
            return reject(failure,"nest-capture-codec-object-reference-mismatch");
        if (x->instances.size()!=y->instances.size())
            return reject(failure,"nest-capture-codec-instance-count-mismatch");
        for (auto j=x->instances.begin();j!=x->instances.end();++j) {
            const auto k=y->instances.find(j->first);
            if (k==y->instances.end() || j->second.refID!=k->second.refID ||
                memcmp(&j->second.pos,&k->second.pos,12) || memcmp(&j->second.rot,&k->second.rot,16) ||
                j->second.stateIDs.size()!=k->second.stateIDs.size())
                return reject(failure,"nest-capture-codec-full-instance-mismatch");
            // Version-15 files do not store these provenance words. A fresh
            // native read with loadFile's explicit modIndex=0 assigns both zero;
            // this is a checked codec transformation, not an ignored mismatch.
            const bool provenanceMatches=fileReadback ?
                k->second.created==0 && k->second.modified==0 :
                j->second.created==k->second.created && j->second.modified==k->second.modified;
            if (!provenanceMatches)
                return reject(failure,"nest-capture-codec-instance-provenance-mismatch");
            for (unsigned n=0;n<j->second.stateIDs.size();++n)
                if (j->second.stateIDs[n]!=k->second.stateIDs[n])
                    return reject(failure,"nest-capture-codec-state-id-mismatch");
        }
    }
    return true;
}
bool sameContainer(GameDataContainer& a,GameDataContainer& b,const char** failure,bool fileReadback=false) {
    __try { return sameContainerBody(a,b,failure,fileReadback); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return reject(failure,"nest-capture-codec-readback-fault");
    }
}

// An exclusive private directory, never a game/save path. No recursive cleanup:
// only the single file and directory whose creation succeeded here are removed.
struct RootTemporaryFile {
    char directory[MAX_PATH],file[MAX_PATH];
    HANDLE directoryHandle,readHandle;
    bool ownsDirectory,ownsFile;
    RootTemporaryFile():directoryHandle(INVALID_HANDLE_VALUE),readHandle(INVALID_HANDLE_VALUE),
        ownsDirectory(false),ownsFile(false) { directory[0]=file[0]=0; }
    ~RootTemporaryFile() {
        if (readHandle!=INVALID_HANDLE_VALUE) CloseHandle(readHandle);
        if (ownsFile) DeleteFileA(file);
        if (directoryHandle!=INVALID_HANDLE_VALUE) CloseHandle(directoryHandle);
        if (ownsDirectory) RemoveDirectoryA(directory);
    }
    bool create(const char* sourceName) {
        char parent[MAX_PATH]={0};const DWORD count=GetTempPathA(sizeof(parent),parent);
        if (!count || count>=sizeof(parent)) return false;
        static volatile LONG next=0;
        for (unsigned attempt=0;attempt<64;++attempt) {
            const int n=_snprintf(directory,sizeof(directory),"%sKenshiCoop-nest-%08lx-%08lx-%08lx",
                parent,(unsigned long)GetCurrentProcessId(),(unsigned long)GetTickCount(),
                (unsigned long)InterlockedIncrement(&next));
            if (n<0 || (unsigned)n>=sizeof(directory)) return false;
            if (CreateDirectoryA(directory,0)) { ownsDirectory=true;break; }
            if (GetLastError()!=ERROR_ALREADY_EXISTS) return false;
        }
        if (!ownsDirectory) return false;
        directoryHandle=CreateFileA(directory,FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
            0,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,0);
        BY_HANDLE_FILE_INFORMATION info={0};
        if (directoryHandle==INVALID_HANDLE_VALUE || !GetFileInformationByHandle(directoryHandle,&info) ||
            !(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) ||
            (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        const int n=_snprintf(file,sizeof(file),"%s\\%s",directory,sourceName);
        if (n<0 || (unsigned)n>=sizeof(file)) return false;
        HANDLE created=CreateFileA(file,GENERIC_WRITE,0,0,CREATE_NEW,FILE_ATTRIBUTE_TEMPORARY,0);
        if (created==INVALID_HANDLE_VALUE) return false;
        ownsFile=true;CloseHandle(created);return true;
    }
    bool read(std::vector<u8>& bytes) {
        readHandle=CreateFileA(file,GENERIC_READ,FILE_SHARE_READ,0,OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT,0);
        BY_HANDLE_FILE_INFORMATION info={0};LARGE_INTEGER size={0};
        if (readHandle==INVALID_HANDLE_VALUE || !GetFileInformationByHandle(readHandle,&info) ||
            (info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)) ||
            !GetFileSizeEx(readHandle,&size) || size.QuadPart<=0 || size.QuadPart>ROOT_BYTE_LIMIT) return false;
        bytes.resize((size_t)size.QuadPart);DWORD got=0;
        return ReadFile(readHandle,&bytes[0],(DWORD)bytes.size(),&got,0)!=0 && got==bytes.size();
    }
};
bool saveFile(GameDataContainer& source,const std::string& path,const char** failure) {
    __try {
        return source.save(path,0) || reject(failure,"nest-capture-native-file-save");
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return reject(failure,"nest-capture-native-file-save-fault");
    }
}
bool loadFile(GameDataContainer& source,const std::string& path,const std::string& name,
        const char** failure) {
    __try {
        // Like the producer, the independent owned reader has an explicit native
        // namespace; the private temporary pathname is not source identity.
        source.setName(name);
        // loadGameDataReturn defaults keepDeleted=false. Use the original FULL
        // file reader explicitly; no updateFrom/partial instance reconstruction.
        if (!source.load(path,name,0,0,true))
            return reject(failure,"nest-capture-native-file-readback");
        return source.name==name || reject(failure,"nest-capture-readback-source-namespace");
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return reject(failure,"nest-capture-native-file-readback-fault");
    }
}
bool readSavedEnvelopeBody(RootCapsule& producer,GameDataContainer& readback,
        const std::string& collectionID,const char** failure) {
    const unsigned char* image=reinterpret_cast<const unsigned char*>(GetModuleHandleA(0));
    if (KenshiLib::GetRealAddress(&GameSaveState::createFromSerialisedInstanceData)!=
            reinterpret_cast<intptr_t>(image+0x36c7d0) ||
        !rootWorkerBody(image,0x36c7d0,190,0x8024aa5987216325ui64) ||
        !rootWorkerBody(image,0xd5d80,168,0x027ac3fe3894087dui64))
        return reject(failure,"nest-capture-native-envelope-reader-abi");
    GameSaveState* expected=producer.save.get();
    GameData* collection=readback.getData(collectionID);
    if (!expected || !collection || collection->type!=INSTANCE_COLLECTION ||
        collection->instances.size()!=1 || expected->states.size()!=1)
        return reject(failure,"nest-capture-native-envelope-input");
    const auto instance=collection->instances.begin();
    // This original reader borrows its instance/state and does not reset an
    // existing envelope. A fresh native stack envelope dies before readback.
    GameSaveState restored;
    if (restored.firstTime || !restored.states.empty() || restored.instance ||
        restored.baseData || restored.dataSource)
        return reject(failure,"nest-capture-native-envelope-constructor");
    restored.createFromSerialisedInstanceData(&readback,&instance->second,instance->first);
    if (restored.firstTime || restored.baseData!=expected->baseData ||
        restored.dataSource!=&readback || restored.instance!=&instance->second ||
        restored.instanceID!=instance->first || restored.instanceID!=expected->instanceID ||
        memcmp(&restored.pos,&expected->pos,12) || memcmp(&restored.rot,&expected->rot,16) ||
        restored.states.size()!=1)
        return reject(failure,"nest-capture-native-envelope-readback");
    const auto state=restored.states.begin(),original=expected->states.begin();
    if (state->first!=original->first || state->second!=readback.getData(original->second->stringID))
        return reject(failure,"nest-capture-native-envelope-state-owner");
    return sameContainer(producer.source,readback,failure,true);
}
bool readSavedEnvelope(RootCapsule& producer,GameDataContainer& readback,
        const std::string& collectionID,const char** failure) {
    __try { return readSavedEnvelopeBody(producer,readback,collectionID,failure); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        return reject(failure,"nest-capture-native-envelope-reader-fault");
    }
}
void sourceNamespace(const EnvironmentAnchor& anchor,char out[128]) {
    // Namespace only, never a cross-peer handle. Fixed ASCII avoids path/control
    // characters even when a legitimate native SID contains punctuation.
    u64 hash=14695981039346656037ui64;
    const unsigned char* bytes=reinterpret_cast<const unsigned char*>(&anchor);
    for (size_t i=0;i<sizeof(anchor);++i) { hash^=bytes[i];hash*=1099511628211ui64; }
    _snprintf(out,128,"coop-empty-nest-%08x%08x.zone",(unsigned)(hash>>32),(unsigned)hash);
    out[127]=0;
}
bool rootSnapshotTraceEnabled() {
    const DWORD lastError=GetLastError();
    char flag[4]={0};
    const DWORD count=GetEnvironmentVariableA("KENSHICOOP_ENV_NEST_RESOLVE_TRACE",flag,sizeof(flag));
    SetLastError(lastError);
    return count==1 && flag[0]=='1';
}
} // namespace
NativeEmptyNestReadFrame::NativeEmptyNestReadFrame(GameWorld* world):previous(rootReadWorld) {
    rootReadWorld=world;++rootReadDepth;
}
NativeEmptyNestReadFrame::~NativeEmptyNestReadFrame() {
    --rootReadDepth;rootReadWorld=previous;
}


// This narrow read lease excludes the actual native world-worker during native
// serialization and codec readback. It grants no root import, retirement,
// nonempty graph authority, JOIN identity or READY permission.
bool captureNativeEmptyNestSnapshot(GameWorld* world,const EnvironmentAnchor& anchor,
        const EnvironmentGroupCensus& groups,NativeEmptyNestSnapshot& out,const char** failure) {
    memset(&out.root,0,sizeof(out.root));memset(out.sourceName,0,sizeof(out.sourceName));out.bytes.clear();
    out.origin=environment::NativeNestOrigin();
    if (failure) *failure=0;
    if (anchor.type!=(u32)NEST || !environment::persistentAnchorValid(anchor))
        return reject(failure,"nest-capture-invalid-anchor");
    try {
        RootWorkerReadLease lease;
        if (!lease.enter(world,failure)) return false;
        RootFence before={0},after={0};TownBase* root=0;unsigned int h[5]={0};
        if (!readFence(world,groups,&before,failure)) return false;
        EnvironmentGroupCensus openingGroups,closingGroups;
        // A retained revision certificate alone cannot observe an in-flight
        // environment callback. The existing full census checks active work=0.
        if (!captureEnvironmentGroupCensus(world,openingGroups) || !sameGroupSources(groups,openingGroups))
            return reject(failure,"nest-capture-opening-group-census");
        if (!resolveRoot(world,anchor,before,&root,h,failure) ||
            !rootOnlyLive(world,root,h,openingGroups,failure)) return false;
        environment::NativeNestOrigin originBefore,originAfter;
        if (!readEnvironmentNestOrigin(world,h,&originBefore))
            return reject(failure,"nest-capture-retained-origin-required");
        NativeEmptyNestPopulation populationBefore={0},populationAfter={0};
        if (!captureNativeEmptyNestPopulation(world,h,&populationBefore,failure)) return false;
        char source[128]={0};sourceNamespace(anchor,source);
        const std::string name(source),collectionID("0-buildinglist"),empty;
        RootCapsule capsule,closing;
        if (!serialiseRoot(root,capsule,name,collectionID,empty,failure)) return false;
        GameData* recipe=capsule.save.get()?capsule.save->baseData:0;
        if (!validateGraph(world,capsule,recipe,anchor,h,populationBefore,failure)) return false;
        RootTemporaryFile file;
        if (!file.create(source)) return reject(failure,"nest-capture-exclusive-temporary-file");
        const std::string path(file.file);
        if (!saveFile(capsule.source,path,failure)) return false;
        std::vector<u8> bytes;
        if (!file.read(bytes)) return reject(failure,"nest-capture-native-blob-bound-or-read");
        GameDataContainer readback;
        if (!loadFile(readback,path,name,failure) || !sameContainer(capsule.source,readback,failure,true)) return false;
        if (!readSavedEnvelope(capsule,readback,collectionID,failure)) return false;
        // A second genuine producer closes the complete saved root state across
        // file IO, not merely its population counters or serialized record count.
        if (!rootOnlyLive(world,root,h,openingGroups,failure) ||
            !serialiseRoot(root,closing,name,collectionID,empty,failure) ||
            !validateGraph(world,closing,recipe,anchor,h,populationBefore,failure) ||
            !sameContainer(capsule.source,closing.source,failure) ||
            !captureNativeEmptyNestPopulation(world,h,&populationAfter,failure)) return false;
        if (memcmp(&populationBefore,&populationAfter,sizeof(populationBefore)))
            return reject(failure,"nest-capture-population-changed");
        if (!captureEnvironmentGroupCensus(world,closingGroups) || !sameGroupSources(openingGroups,closingGroups))
            return reject(failure,"nest-capture-closing-group-census");
        TownBase* finalRoot=0;unsigned int finalHand[5]={0};
        if (!readFence(world,groups,&after,failure)) return false;
        if (!sameFence(before,after)) return reject(failure,"nest-capture-closing-fences-changed");
        if (!resolveRoot(world,anchor,after,&finalRoot,finalHand,failure)) return false;
        if (finalRoot!=root || memcmp(finalHand,h,20))
            return reject(failure,"nest-capture-closing-root-changed");
        if (!rootOnlyLive(world,root,h,closingGroups,failure)) return false;
        if (!lease.current(world,failure)) return false;
        if (!readEnvironmentNestOrigin(world,h,&originAfter) ||
            originBefore.token!=originAfter.token ||
            originBefore.occurrence!=originAfter.occurrence ||
            originBefore.generation!=originAfter.generation ||
            originBefore.kind!=originAfter.kind ||
            originBefore.object!=originAfter.object || originBefore.recipe!=originAfter.recipe ||
            memcmp(originBefore.hand,originAfter.hand,sizeof(originBefore.hand)) ||
            memcmp(originBefore.inputHand,originAfter.inputHand,sizeof(originBefore.inputHand)) ||
            memcmp(originBefore.recipeSid,originAfter.recipeSid,sizeof(originBefore.recipeSid)) ||
            memcmp(originBefore.source,originAfter.source,sizeof(originBefore.source)) ||
            memcmp(originBefore.sourceKey,originAfter.sourceKey,sizeof(originBefore.sourceKey)) ||
            memcmp(originBefore.instance,originAfter.instance,sizeof(originBefore.instance)) ||
            memcmp(originBefore.state,originAfter.state,sizeof(originBefore.state)))
            return reject(failure,"nest-capture-retained-origin-changed");
        out.origin=originAfter;
        out.root=anchor;memcpy(out.sourceName,source,strlen(source)+1);out.bytes.swap(bytes);
        if (failure) *failure=0;
        return true;
    } catch (...) {
        memset(&out.root,0,sizeof(out.root));memset(out.sourceName,0,sizeof(out.sourceName));out.bytes.clear();
        out.origin=environment::NativeNestOrigin();
        return reject(failure,"nest-capture-cpp-fault");
    }
}
void traceNativeEmptyNestSnapshots(GameWorld* world,const EnvironmentGroupCensus& groups) {
    struct ErrorScope {
        DWORD value;
        ErrorScope():value(GetLastError()) {}
        ~ErrorScope() { SetLastError(value); }
    } errorScope;
    static const bool enabled=rootSnapshotTraceEnabled();
    if (!enabled) return;
    static GameWorld* observedWorld=0;
    static unsigned observedGeneration=0,seenCount=0;
    static EnvironmentAnchor seen[32];
    const unsigned generation=groundItemIdentityGeneration();
    if (!generation || !world || groups.world!=world || groups.identityGeneration!=generation) return;
    RootFence fence={0};const char* gateFailure=0;
    if (!readFence(world,groups,&fence,&gateFailure)) return;
    if (observedWorld!=world || observedGeneration!=generation) {
        observedWorld=world;observedGeneration=generation;seenCount=0;
    }
    // Include genuine roots without current item rows: they exercise the native
    // empty-graph producer without fabricating a root or deleting its actors.
    for (unsigned i=0;i<fence.count && seenCount<32;++i) {
        EnvironmentAnchor root={0};
        if (!traceRootAnchor(world,fence,i,&root)) return;
        unsigned j=0;for (;j<seenCount;++j) if (!memcmp(&seen[j],&root,sizeof(root))) break;
        if (j<seenCount) continue;
        seen[seenCount++]=root;
        NativeEmptyNestSnapshot snapshot;
        const char* failure=0;
        const bool captured=captureNativeEmptyNestSnapshot(world,root,groups,snapshot,&failure);
        char line[1024];
        _snprintf(line,sizeof(line)-1,
            "[environment-native] NEST-SNAPSHOT-CAPTURE sid='%.127s' pos=%.9g,%.9g,%.9g generation=%u captured=%u bytes=%u originKind=%u originToken=%I64u hand=%u,%u,%u,%u,%u reason='%s' graphAuthority=none readyAuthority=none",
            root.sid,root.x,root.y,root.z,generation,captured?1u:0u,(unsigned)snapshot.bytes.size(),
            (unsigned)snapshot.origin.kind,snapshot.origin.token,
            snapshot.origin.hand[0],snapshot.origin.hand[1],snapshot.origin.hand[2],
            snapshot.origin.hand[3],snapshot.origin.hand[4],
            failure?failure:"native-owned-graph-and-codec-roundtrip");
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
}
} }
#endif

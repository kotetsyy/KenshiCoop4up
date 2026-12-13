#ifndef COOP_ENVIRONMENT_ITEMS_STATE_H
#define COOP_ENVIRONMENT_ITEMS_STATE_H
#include "../../netproto/EnvironmentItems.h"
#include "ProceduralWorldState.h"
#include "InventoryTransactionRules.h"
#include <map>
#include <cstring>
#include <algorithm>
#include <vector>
#include <cstddef>
#include <cstdio>
namespace coop { namespace environment {
enum NativeNestOriginKind { NATIVE_NEST_SAVED=1,NATIVE_NEST_FRESH=2 };
// Positive native birth evidence only: process-local identities and copied
// source bytes are not JOIN identity, graph closure or mutation permission.
struct NativeNestOrigin {
    u64 token,occurrence;
    u32 generation,hand[5],inputHand[5];
    const void* object;
    const void* recipe;
    u8 kind;
    char recipeSid[48],source[128],sourceKey[128],instance[128],state[128];
    NativeNestOrigin() { std::memset(this,0,sizeof(*this)); }
};
// Copied birth stamp for nested/deferred creation; no borrowed source text.
// POD: native MSVC-2010 thread-local scope arrays require constant initialization.
struct NativeNestBinding {
    u64 token,occurrence;
    u32 generation,hand[5];
    const void* object;
    const void* recipe;
    u8 kind;
};
inline bool makeNativeNestBinding(const NativeNestOrigin& origin,NativeNestBinding* out) {
    if (!out) return false;
    std::memset(out,0,sizeof(*out));
    if (!origin.token || !origin.occurrence || !origin.generation || origin.hand[0]!=85 ||
        !origin.object || !origin.recipe ||
        (origin.kind!=NATIVE_NEST_SAVED && origin.kind!=NATIVE_NEST_FRESH)) return false;
    out->token=origin.token;out->occurrence=origin.occurrence;out->generation=origin.generation;
    std::memcpy(out->hand,origin.hand,sizeof(out->hand));
    out->object=origin.object;out->recipe=origin.recipe;out->kind=origin.kind;
    return true;
}
inline bool sameNativeNestBinding(const NativeNestBinding& binding,const NativeNestOrigin& origin) {
    return binding.token && binding.occurrence && binding.generation && binding.hand[0]==85 &&
        binding.object && binding.recipe &&
        (binding.kind==NATIVE_NEST_SAVED || binding.kind==NATIVE_NEST_FRESH) &&
        binding.token==origin.token && binding.occurrence==origin.occurrence &&
        binding.generation==origin.generation && binding.object==origin.object &&
        binding.recipe==origin.recipe && binding.kind==origin.kind &&
        !std::memcmp(binding.hand,origin.hand,sizeof(binding.hand));
}
class NativeNestOrigins {
    struct Key {
        u32 hand[5];
        explicit Key(const u32* value) { std::memcpy(hand,value,sizeof(hand)); }
        bool operator<(const Key& other) const {
            for (unsigned i=0;i<5;++i) {
                if (hand[i]!=other.hand[i]) return hand[i]<other.hand[i];
            }
            return false;
        }
    };
    struct Entry {
        NativeNestOrigin origin;
        bool poisoned;
        explicit Entry(const NativeNestOrigin& value):origin(value),poisoned(false) {}
    };
    typedef std::map<Key,Entry> Rows;
    u32 generation_;
    u64 lastToken_;
    Rows rows_;
    template<std::size_t N> static bool text(const char (&value)[N]) {
        return value[0] && std::memchr(value,0,N);
    }
    bool valid(const NativeNestOrigin& value) const {
        if (!generation_ || value.generation!=generation_ || value.token ||
            !value.occurrence || value.hand[0]!=85 || !value.object || !value.recipe ||
            !text(value.recipeSid) || !text(value.source) || !text(value.sourceKey)) return false;
        if (value.kind==NATIVE_NEST_SAVED)
            return value.inputHand[0]==85 && text(value.instance) && text(value.state);
        static const u32 noHand[5]={0};
        return value.kind==NATIVE_NEST_FRESH && !value.instance[0] && !value.state[0] &&
            !std::memcmp(value.inputHand,noHand,sizeof(noHand));
    }
    static bool sameBirth(const NativeNestOrigin& a,const NativeNestOrigin& b) {
        return a.occurrence==b.occurrence && a.generation==b.generation &&
            a.object==b.object && a.recipe==b.recipe && a.kind==b.kind &&
            !std::memcmp(a.hand,b.hand,sizeof(a.hand)) &&
            !std::memcmp(a.inputHand,b.inputHand,sizeof(a.inputHand)) &&
            !std::memcmp(a.recipeSid,b.recipeSid,sizeof(a.recipeSid)) &&
            !std::memcmp(a.source,b.source,sizeof(a.source)) &&
            !std::memcmp(a.sourceKey,b.sourceKey,sizeof(a.sourceKey)) &&
            !std::memcmp(a.instance,b.instance,sizeof(a.instance)) &&
            !std::memcmp(a.state,b.state,sizeof(a.state));
    }
public:
    NativeNestOrigins():generation_(0),lastToken_(0) {}
    void reset(u32 generation) {
        generation_=generation;rows_.clear();
        // Tokens never rewind, including reset to the same generation.
    }
    bool observe(const NativeNestOrigin& value,NativeNestOrigin* out=0) {
        // Malformed or stale facts cannot poison an existing valid birth.
        if (!valid(value)) return false;
        const Key key(value.hand);
        Rows::iterator found=rows_.find(key);
        if (found!=rows_.end()) {
            if (found->second.poisoned) return false;
            if (!sameBirth(found->second.origin,value)) {
                // Keep the original incarnation solely for exact retirement;
                // neither conflicting claimant receives readable evidence.
                found->second.poisoned=true;return false;
            }
            if (out) *out=found->second.origin;
            return true;
        }
        if (rows_.size()>=65536 || lastToken_==~(u64)0) return false;
        Entry entry(value);entry.origin.token=lastToken_+1;
        found=rows_.insert(Rows::value_type(key,entry)).first;
        lastToken_=entry.origin.token;
        if (out) *out=found->second.origin;
        return true;
    }
    bool read(u32 generation,const u32 hand[5],const void* object,
            const void* recipe,NativeNestOrigin* out) const {
        if (!generation || generation!=generation_ || !hand || hand[0]!=85 ||
            !object || !recipe || !out) return false;
        Rows::const_iterator found=rows_.find(Key(hand));
        if (found==rows_.end() || found->second.poisoned ||
            found->second.origin.object!=object || found->second.origin.recipe!=recipe) return false;
        *out=found->second.origin;return true;
    }
    bool retire(u32 generation,const u32 hand[5],const void* object,const void* recipe) {
        if (!generation || generation!=generation_ || !hand || hand[0]!=85 ||
            !object || !recipe) return false;
        Rows::iterator found=rows_.find(Key(hand));
        if (found==rows_.end() || found->second.origin.object!=object ||
            found->second.origin.recipe!=recipe) return false;
        rows_.erase(found);return true;
    }
};
// Process-local positive Building birth metadata only; never mutation authority.
// Unlike NativeNestBinding this is not stored in native thread-local arrays.
struct NativeNestChildOrigin {
    u32 generation,hand[5];
    const void* object;
    const void* recipe;
    NativeNestBinding parent;
    NativeNestChildOrigin() { std::memset(this,0,sizeof(*this)); }
};
class NativeNestChildOrigins {
    struct Entry {
        NativeNestChildOrigin origin;
        bool poisoned;
        explicit Entry(const NativeNestChildOrigin& value):origin(value),poisoned(false) {}
    };
    typedef std::map<const void*,Entry> Rows;
    u32 generation_;
    Rows rows_;
    static bool validParent(const NativeNestBinding& parent) {
        return parent.token && parent.occurrence && parent.generation &&
            parent.hand[0]==85 && parent.object && parent.recipe &&
            (parent.kind==NATIVE_NEST_SAVED || parent.kind==NATIVE_NEST_FRESH);
    }
    static bool sameParent(const NativeNestBinding& a,const NativeNestBinding& b) {
        return a.token==b.token && a.occurrence==b.occurrence &&
            a.generation==b.generation && a.object==b.object &&
            a.recipe==b.recipe && a.kind==b.kind &&
            !std::memcmp(a.hand,b.hand,sizeof(a.hand));
    }
    static bool sameBirth(const NativeNestChildOrigin& a,const NativeNestChildOrigin& b) {
        return a.generation==b.generation && a.object==b.object && a.recipe==b.recipe &&
            !std::memcmp(a.hand,b.hand,sizeof(a.hand)) && sameParent(a.parent,b.parent);
    }
public:
    NativeNestChildOrigins():generation_(0) {}
    void reset(u32 generation) { generation_=generation;rows_.clear(); }
    bool observe(const NativeNestChildOrigin& value) {
        // Parent generation is native identity generation, not procedural scope.
        // Reject malformed/stale evidence before it can poison a valid birth.
        if (!generation_ || value.generation!=generation_ || value.hand[0]!=0 ||
            !value.object || !value.recipe || !validParent(value.parent)) return false;
        Rows::iterator found=rows_.find(value.object);
        if (found!=rows_.end()) {
            if (found->second.poisoned) return false;
            if (!sameBirth(found->second.origin,value)) {
                found->second.poisoned=true;return false;
            }
            return true;
        }
        if (rows_.size()>=65536) return false;
        try { rows_.insert(Rows::value_type(value.object,Entry(value))); }
        catch (...) { return false; }
        return true;
    }
    bool read(u32 generation,const u32 hand[5],const void* object,
            const void* recipe,NativeNestBinding* out) const {
        if (!out) return false;
        std::memset(out,0,sizeof(*out));
        if (!generation || generation!=generation_ || !hand || hand[0]!=0 ||
            !object || !recipe) return false;
        Rows::const_iterator found=rows_.find(object);
        if (found==rows_.end() || found->second.poisoned ||
            found->second.origin.recipe!=recipe ||
            std::memcmp(found->second.origin.hand,hand,sizeof(found->second.origin.hand))) return false;
        *out=found->second.origin.parent;return true;
    }
    void invalidate(const void* object) {
        if (object) rows_.erase(object);
    }
};
// Only actual native input/source changes participate in a census revision.
// Publishing or revoking a regional observation must not change these domains.
inline u64 sourceRevision(u64 journal,u64 loaded,u64 groups) {
    const u64 maximum=~(u64)0;
    if (!loaded || !groups || journal>maximum-loaded) return 0;
    const u64 items=journal+loaded;
    return items<=maximum-groups?items+groups:0;
}
// Native completeness and reconciliation must refer to the same current journal,
// not merely to cached ready bits or a complete transferred snapshot.
inline bool reconciledCensusCurrent(bool complete,bool reconciled,
        const procedural::NativeCensusFence& census,u64 revision) {
    return revision && complete && reconciled && census.current(revision);
}
// A cell handoff changes who streams an NPC, not which saved character owns
// the goods. Only an independently proved HOST key can use its namespace.
inline u32 savedNpcCatalogOwner(u32 stream,const u32 local[5],const u32 wire[5],
                                bool playerClaim,bool hostIdentity) {
    return hostIdentity && !playerClaim && stream<MAX_PLAYERS && local[0]==1 &&
        (local[3] || local[4]) && !std::memcmp(local,wire,5*sizeof(u32)) ? 0 : stream;
}
inline bool anchorValid(const EnvironmentAnchor& a) {
    static const EnvironmentAnchor absent={0};
    if (!a.present) return !std::memcmp(&a,&absent,sizeof(a));
    if (a.present!=1 || !a.sid[0] || !std::memchr(a.sid,0,sizeof(a.sid)) ||
        !std::memchr(a.instance,0,sizeof(a.instance)) ||
        !procedural::detail::coordinate(a.x) || !procedural::detail::coordinate(a.y) ||
        !procedural::detail::coordinate(a.z)) return false;
    if (a.type==0 || a.type==13) // public SDK BUILDING/TOWN
        return (a.type!=13 || a.instance[0]) &&
            !(a.actorOwner|a.actorKey[0]|a.actorKey[1]|a.actorKey[2]|a.actorKey[3]|a.actorKey[4]);
    return a.type==1 && a.actorOwner<MAX_PLAYERS && a.actorKey[0]==1 &&
        (a.actorKey[3] || a.actorKey[4]);
}
template<std::size_t N> inline bool canonicalLoadedText(const char (&text)[N]) {
    const char* end=(const char*)std::memchr(text,0,sizeof(text));
    if (!text[0] || !end) return false;
    for (const char* p=end+1;p<text+sizeof(text);++p) if (*p) return false;
    return true;
}
// NEST may persistently own a standalone generated or protected loaded item.
// Its address is full public SID + exact XYZ; include the actual public UID
// when available, otherwise all UID bytes must be zero (never a wildcard).
inline bool persistentAnchorValid(const EnvironmentAnchor& a) {
    if (anchorValid(a)) return true;
    static const char noInstance[sizeof(a.instance)]={0};
    return a.present==1 && a.type==85 && canonicalLoadedText(a.sid) &&
        (a.instance[0] ? canonicalLoadedText(a.instance) :
            !std::memcmp(a.instance,noInstance,sizeof(a.instance))) &&
        !(a.actorOwner|a.actorKey[0]|a.actorKey[1]|a.actorKey[2]|a.actorKey[3]|a.actorKey[4]) &&
        procedural::detail::coordinate(a.x) && procedural::detail::coordinate(a.y) &&
        procedural::detail::coordinate(a.z);
}
inline bool loadedSourceValid(const EnvironmentLoadedSourceDescriptor& s) {
    static const EnvironmentLoadedSourceDescriptor absent={0};
    if (!s.present) return !std::memcmp(&s,&absent,sizeof(s));
    return s.present==1 && canonicalLoadedText(s.source) &&
        canonicalLoadedText(s.instance) && s.zoneX>=0 && s.zoneX<64 &&
        s.zoneZ>=0 && s.zoneZ<64;
}
inline bool loadedSerialiseZoneMatches(const EnvironmentLoadedSourceDescriptor& source,
        const char* containerName,std::size_t nameSize) {
    if (source.present!=1 || !loadedSourceValid(source) || !containerName) return false;
    // The native zone writer uses distinct file and UID-container namespaces.
    // loadedSourceValid bounds both indices to 0..63; these buffers include NUL.
    char file[16],name[10];
    std::sprintf(file,"zone.%d.%d.zone",source.zoneX,source.zoneZ);
    const int length=std::sprintf(name,"zone%d.%d",source.zoneX,source.zoneZ);
    return !std::strcmp(file,source.source) && nameSize==(std::size_t)length &&
        !std::memcmp(containerName,name,nameSize);
}
inline bool sameLoadedKey(const EnvironmentLoadedSourceDescriptor& a,
                          const EnvironmentLoadedSourceDescriptor& b) {
    return a.present==1 && b.present==1 && a.zoneX==b.zoneX &&
        a.zoneZ==b.zoneZ && !std::strcmp(a.source,b.source) &&
        !std::strcmp(a.instance,b.instance);
}
inline bool sameLoadedNative(const EnvironmentLoadedSourceDescriptor& a,
                             const EnvironmentLoadedSourceDescriptor& b) {
    return !std::memcmp(&a,&b,sizeof(a));
}
inline bool groupPlacementValid(const EnvironmentGroupPlacement& p) {
    static const EnvironmentGroupPlacement absent={0};
    if (!p.present) return !std::memcmp(&p,&absent,sizeof(p));
    const double q=(double)p.rotationW*p.rotationW+(double)p.rotationX*p.rotationX+
        (double)p.rotationY*p.rotationY+(double)p.rotationZ*p.rotationZ;
    return p.present==1 &&
        procedural::detail::coordinate(p.x) && procedural::detail::coordinate(p.y) &&
        procedural::detail::coordinate(p.z) &&
        procedural::detail::finite(p.rotationW) && procedural::detail::finite(p.rotationX) &&
        procedural::detail::finite(p.rotationY) && procedural::detail::finite(p.rotationZ) &&
        q>0.99 && q<1.01;
}
// Native constructor inputs at birth, before it applies the containing
// building's transform. NULL is a positively observed no-parent argument;
// an unknown parent is not a world-space placement.
inline bool composeGroupPlacement(const EnvironmentGroupPlacement& local,
        const EnvironmentGroupPlacement* parent,EnvironmentGroupPlacement& out) {
    if (local.present!=1 || !groupPlacementValid(local)) return false;
    EnvironmentGroupPlacement world=local;
    if (parent) {
        if (parent->present!=1 || !groupPlacementValid(*parent)) return false;
        const float w=parent->rotationW,x=parent->rotationX,
            y=parent->rotationY,z=parent->rotationZ;
        const float uvx=y*local.z-z*local.y,uvy=z*local.x-x*local.z,
            uvz=x*local.y-y*local.x;
        const float uuvx=y*uvz-z*uvy,uuvy=z*uvx-x*uvz,uuvz=x*uvy-y*uvx;
        const float twiceW=2.0f*w;
        world.x=((local.x+uvx*twiceW)+uuvx*2.0f)+parent->x;
        world.y=((local.y+uvy*twiceW)+uuvy*2.0f)+parent->y;
        world.z=((local.z+uvz*twiceW)+uuvz*2.0f)+parent->z;
        world.rotationW=w*local.rotationW-x*local.rotationX-y*local.rotationY-z*local.rotationZ;
        world.rotationX=w*local.rotationX+x*local.rotationW+y*local.rotationZ-z*local.rotationY;
        world.rotationY=w*local.rotationY+y*local.rotationW+z*local.rotationX-x*local.rotationZ;
        world.rotationZ=w*local.rotationZ+z*local.rotationW+x*local.rotationY-y*local.rotationX;
        if (!groupPlacementValid(world)) return false;
    }
    out=world;
    return true;
}
// Validated immutable factory bytes, including the saved/template mode, are an
// exact key. Never quantize them or substitute the group's current pose.
inline int compareGroupPlacement(const EnvironmentGroupPlacement& a,const EnvironmentGroupPlacement& b) {
    return std::memcmp(&a,&b,sizeof(a));
}
inline int compareGroupKey(const EnvironmentGroupDescriptor& a,const EnvironmentGroupDescriptor& b) {
    int order=std::strcmp(a.source,b.source);if (order) return order;
    order=std::strcmp(a.instance,b.instance);if (order) return order;
    order=std::strcmp(a.sid,b.sid);return order?order:compareGroupPlacement(a.placement,b.placement);
}
inline bool sameGroupKey(const EnvironmentGroupDescriptor& a,const EnvironmentGroupDescriptor& b) {
    return a.present==1 && b.present==1 && !compareGroupKey(a,b);
}
inline bool groupValid(const EnvironmentGroupDescriptor& g) {
    static const EnvironmentGroupDescriptor absent={0};
    if (!g.present) return !std::memcmp(&g,&absent,sizeof(g));
    const double q=(double)g.rotationW*g.rotationW+(double)g.rotationX*g.rotationX+
        (double)g.rotationY*g.rotationY+(double)g.rotationZ*g.rotationZ;
    return g.present==1 && groupPlacementValid(g.placement) && g.occupied<=1 && g.sid[0] && g.source[0] && g.instance[0] &&
        std::memchr(g.sid,0,sizeof(g.sid)) && std::memchr(g.source,0,sizeof(g.source)) &&
        std::memchr(g.instance,0,sizeof(g.instance)) &&
        procedural::detail::coordinate(g.x) && procedural::detail::coordinate(g.y) && procedural::detail::coordinate(g.z) &&
        procedural::detail::finite(g.rotationW) && procedural::detail::finite(g.rotationX) &&
        procedural::detail::finite(g.rotationY) && procedural::detail::finite(g.rotationZ) && q>0.99 && q<1.01 &&
        procedural::detail::finite(g.respawnTime) && std::fabs(g.respawnTime)<9.0e14f;
}
inline bool sameGroupNative(const EnvironmentGroupDescriptor& a,const EnvironmentGroupDescriptor& b) {
    if (a.present!=b.present) return false;
    if (!a.present) return true;
    return a.occupied==b.occupied && sameGroupKey(a,b) &&
        std::fabs(a.x-b.x)<0.01f && std::fabs(a.y-b.y)<0.01f && std::fabs(a.z-b.z)<0.01f &&
        std::fabs(a.rotationW-b.rotationW)<0.0001f && std::fabs(a.rotationX-b.rotationX)<0.0001f &&
        std::fabs(a.rotationY-b.rotationY)<0.0001f && std::fabs(a.rotationZ-b.rotationZ)<0.0001f &&
        std::fabs(a.respawnTime-b.respawnTime)<0.001f;
}
// A saved ITEM leaf can restore a different live subtype. Proving that
// immutable row must not grant procedural, repair or pickup permissions.
inline bool protectedLoadedTypeValid(u32 type) {
    return type==4 || type==2;
}
inline bool loadedItemTypeValid(u32 type) {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    return protectedLoadedTypeValid(type);
#else
    return type==4;
#endif
}
inline bool valid(const EnvironmentItemObject& o) {
    const double q=(double)o.rotationW*o.rotationW+(double)o.rotationX*o.rotationX+
        (double)o.rotationY*o.rotationY+(double)o.rotationZ*o.rotationZ;
    static const InvItemEntry absentItem={0};
    const bool empty=o.group.present && !o.group.occupied;
    const bool itemValid=empty ? !std::memcmp(&o.item,&absentItem,sizeof(o.item)) &&
        !o.condition && !o.charges && !o.fullCharge && !o.flags &&
        o.x==o.group.x && o.y==o.group.y && o.z==o.group.z &&
        o.rotationW==o.group.rotationW && o.rotationX==o.group.rotationX &&
        o.rotationY==o.group.rotationY && o.rotationZ==o.group.rotationZ :
        o.item.quantity && !o.item.equipped && !o.item.parentIdx && !o.item.locked &&
        (o.item.itemType==2 || o.item.itemType==3 || o.item.itemType==4 || o.item.itemType==46) &&
        (!o.group.present || o.item.itemType==4) &&
        procedural::detail::text(o.item.stringID) && o.item.stringID[0] &&
        procedural::detail::text(o.item.manufacturer) && procedural::detail::text(o.item.material);
    return o.id && groupValid(o.group) && loadedSourceValid(o.loadedSource) &&
        !(o.group.present && o.loadedSource.present) &&
        (!o.loadedSource.present || protectedLoadedTypeValid(o.item.itemType)) && itemValid &&
        procedural::detail::coordinate(o.x) && procedural::detail::coordinate(o.y) && procedural::detail::coordinate(o.z) &&
        procedural::detail::finite(o.rotationW) && procedural::detail::finite(o.rotationX) &&
        procedural::detail::finite(o.rotationY) && procedural::detail::finite(o.rotationZ) && q>0.99 && q<1.01 &&
        procedural::detail::finite(o.condition) && o.condition>=0 && o.condition<=100 &&
        procedural::detail::finite(o.charges) && procedural::detail::finite(o.fullCharge) &&
        std::fabs(o.charges)<9.0e14f && std::fabs(o.fullCharge)<9.0e14f && !(o.flags&~255u) &&
        anchorValid(o.parent) && anchorValid(o.properOwner) &&
        (o.group.present ? anchorValid(o.persistentOwner) : persistentAnchorValid(o.persistentOwner));
}
// The caller owns one synchronous, read-only binding pass and clears this
// borrowed-pointer set before capture/mutation, every return and every new tick.
// Exact full anchors only: a wire alias or another incarnation still needs its
// own native uniqueness/liveness/ownership proof. Never retain failed proofs.
template<class Resolve> bool bindCharacterActors(const EnvironmentItemObject& object,
        std::vector<const EnvironmentAnchor*>& proved,Resolve resolve) {
    if (!valid(object)) return false;
    const EnvironmentAnchor* anchors[3]={&object.parent,&object.properOwner,&object.persistentOwner};
    for (unsigned i=0;i<3;++i) {
        const EnvironmentAnchor& wanted=*anchors[i];
        if (!wanted.present || wanted.type!=1) continue;
        if (!wanted.sid[0] || !wanted.instance[0]) return false;
        bool known=false;
        for (std::size_t n=0;n<proved.size();++n)
            if (!std::memcmp(proved[n],&wanted,sizeof(wanted))) { known=true;break; }
        if (known) continue;
        if (!resolve(wanted)) return false;
        // Saturation preserves the full native path rather than granting trust.
        if (proved.size()<16384) proved.push_back(&wanted);
    }
    return true;
}
inline bool mutableStandalone(const EnvironmentItemObject& o) {
    return valid(o) && !o.group.present && !o.loadedSource.present;
}
inline bool same(const EnvironmentItemObject& a,const EnvironmentItemObject& b) {
    return std::memcmp(&a.item,&b.item,sizeof(a)-sizeof(a.id))==0;
}
inline bool sameAnchor(const EnvironmentAnchor& a,const EnvironmentAnchor& b) {
    // A NEST's exact descriptor is its identity, not roundable placement.
    if (a.type==85 || b.type==85) return !std::memcmp(&a,&b,sizeof(a));
    return a.present==b.present && a.type==b.type && a.actorOwner==b.actorOwner &&
        !std::memcmp(a.actorKey,b.actorKey,sizeof(a.actorKey)) && !std::strcmp(a.sid,b.sid) && !std::strcmp(a.instance,b.instance) &&
        std::fabs(a.x-b.x)<0.01f && std::fabs(a.y-b.y)<0.01f && std::fabs(a.z-b.z)<0.01f;
}
inline bool sameNative(const EnvironmentItemObject& a,const EnvironmentItemObject& b) {
    if (std::memcmp(&a.item,&b.item,sizeof(a.item)) || a.flags!=b.flags || a.floor!=b.floor ||
        !sameAnchor(a.parent,b.parent) || !sameAnchor(a.properOwner,b.properOwner) ||
        !sameAnchor(a.persistentOwner,b.persistentOwner) || !sameGroupNative(a.group,b.group) ||
        !sameLoadedNative(a.loadedSource,b.loadedSource)) return false;
    return std::fabs(a.x-b.x)<0.01f && std::fabs(a.y-b.y)<0.01f && std::fabs(a.z-b.z)<0.01f &&
        std::fabs(a.rotationW-b.rotationW)<0.0001f && std::fabs(a.rotationX-b.rotationX)<0.0001f &&
        std::fabs(a.rotationY-b.rotationY)<0.0001f && std::fabs(a.rotationZ-b.rotationZ)<0.0001f &&
        std::fabs(a.condition-b.condition)<0.001f && std::fabs(a.charges-b.charges)<0.001f && std::fabs(a.fullCharge-b.fullCharge)<0.001f;
}
// Compare stripped child scalars only. Group membership, deadline and genuine
// owner handles must still be proved by the native adapter.
inline bool groupChildVisibilityOnly(const EnvironmentItemObject& local,const EnvironmentItemObject& wanted) {
    if ((local.flags^wanted.flags)!=ENV_VISIBLE || local.group.present || local.loadedSource.present ||
        local.item.itemType!=4 || !valid(local)) return false;
    EnvironmentItemObject adjusted=local;adjusted.flags=wanted.flags;
    return same(adjusted,wanted);
}
// Permission only to attempt native fixed-position restoration, never a match
// or mutable-loaded policy. Require the actual same saved key and exact bytes
// everywhere except the peer-local row ID and the single ENV_FIXED bit.
inline bool protectedLoadedFixedPositionRepair(const EnvironmentItemObject& wanted,
                                               const EnvironmentItemObject& local) {
    return loadedItemTypeValid(wanted.item.itemType) &&
        valid(wanted) && valid(local) && wanted.loadedSource.present==1 &&
        local.loadedSource.present==1 && !wanted.group.present && !local.group.present &&
        sameLoadedKey(wanted.loadedSource,local.loadedSource) &&
        (wanted.flags^local.flags)==ENV_FIXED &&
        !std::memcmp(&wanted.item,&local.item,
            offsetof(EnvironmentItemObject,flags)-offsetof(EnvironmentItemObject,item)) &&
        !std::memcmp(&wanted.parent,&local.parent,
            sizeof(EnvironmentItemObject)-offsetof(EnvironmentItemObject,parent));
}
// Only for establishing a read-only binding to a proven native-loaded row.
// All native bytes remain exact; only the peer-local serialized UID differs.
// Callers must prove native provenance, bidirectional uniqueness and freshness.
inline bool sameProtectedLoadedWitness(const EnvironmentItemObject& host,
                                      const EnvironmentItemObject& local) {
    return valid(host) && valid(local) && host.loadedSource.present==1 &&
        local.loadedSource.present==1 && !host.group.present && !local.group.present &&
        !std::memcmp(&host.item,&local.item,
            offsetof(EnvironmentItemObject,loadedSource)-offsetof(EnvironmentItemObject,item)) &&
        host.loadedSource.zoneX==local.loadedSource.zoneX &&
        host.loadedSource.zoneZ==local.loadedSource.zoneZ &&
        !std::memcmp(host.loadedSource.source,local.loadedSource.source,sizeof(host.loadedSource.source));
}
// Process-local proof only. The raw local UID stays in EnvironmentNativeRow::object.
struct ProtectedLoadedWitness {
    unsigned int hand[5],identityGeneration;
    u64 sourceRevision,sourceRecordToken;
    bool nativeOnGround;
};
// Positive runtime birth proof, never serialized or used as a saved source UID.
// The borrowed object pointer is compared only; retirement may invalidate it.
struct RuntimeProceduralWitness {
    unsigned int hand[5],identityGeneration,environmentGeneration;
    u64 worldToken,birthRevision;
    u32 load;
    const void* object;
    bool nativeOnGround;
};
// Save timing does not supply provenance: the native adapter must independently
// prove the exact live procedural birth and the sealed world/load/physical census.
// A real saved output always wins and must retain its strict saved-input alias.
inline bool runtimeProceduralBirthWithoutSavedOutput(u64 birthRevision,u64 captureRevision,
        u64 currentRevision,bool savedOutput) {
    return birthRevision && captureRevision<=currentRevision &&
        birthRevision<=currentRevision && !savedOutput;
}
inline bool protectedLoadedReadbackCurrent(const ProtectedLoadedWitness& before,
        const ProtectedLoadedWitness& after,u32 identityGeneration,u64 sourceRevision) {
    return identityGeneration && sourceRevision && protectedLoadedTypeValid(before.hand[0]) &&
        (before.hand[3] || before.hand[4]) &&
        before.identityGeneration==identityGeneration && after.identityGeneration==identityGeneration &&
        before.sourceRevision==sourceRevision && after.sourceRevision==sourceRevision &&
        before.sourceRecordToken==after.sourceRecordToken &&
        !std::memcmp(before.hand,after.hand,sizeof(before.hand)) &&
        before.nativeOnGround==after.nativeOnGround;
}
inline bool projectProtectedLoadedReadback(const EnvironmentItemObject& before,
        const EnvironmentItemObject& after,const ProtectedLoadedWitness& beforeWitness,
        const ProtectedLoadedWitness& afterWitness,u32 identityGeneration,u64 sourceRevision,
        u64 canonicalId,const EnvironmentLoadedSourceDescriptor& canonicalSource,
        EnvironmentItemObject& out) {
    if (!canonicalId || beforeWitness.hand[0]!=before.item.itemType ||
        !sameProtectedLoadedWitness(before,after) || !same(before,after) ||
        !protectedLoadedReadbackCurrent(beforeWitness,afterWitness,identityGeneration,sourceRevision) ||
        canonicalSource.present!=1 || !loadedSourceValid(canonicalSource) ||
        canonicalSource.zoneX!=after.loadedSource.zoneX || canonicalSource.zoneZ!=after.loadedSource.zoneZ ||
        std::memcmp(canonicalSource.source,after.loadedSource.source,sizeof(canonicalSource.source))) return false;
    out=after;out.id=canonicalId;out.loadedSource=canonicalSource;
    return true;
}
#ifdef KENSHICOOP_HARNESS
// Evidence-only copy for a blocked JOIN capture after its runtime HOST alias
// was revoked. Prove the same exact local physical record and native bytes;
// an older baseline revision is history, never a refreshed native certificate.
inline bool projectProtectedLoadedHandoffEvidence(const EnvironmentItemObject& beforeCanonical,
        const EnvironmentLoadedSourceDescriptor& beforeLocal,const EnvironmentItemObject& actualRaw,
        const EnvironmentLoadedSourceDescriptor& actualLocal,const ProtectedLoadedWitness& beforeWitness,
        const ProtectedLoadedWitness& actualWitness,u32 identityGeneration,u64 sourceRevision,
        EnvironmentItemObject& out) {
    if (!sameProtectedLoadedWitness(beforeCanonical,actualRaw) ||
        !loadedSourceValid(beforeLocal) || beforeLocal.present!=1 ||
        !sameLoadedNative(beforeLocal,actualLocal) || !sameLoadedNative(actualRaw.loadedSource,actualLocal) ||
        !beforeWitness.sourceRevision || beforeWitness.sourceRevision>sourceRevision ||
        !beforeWitness.sourceRecordToken || beforeWitness.sourceRecordToken!=actualWitness.sourceRecordToken ||
        beforeWitness.identityGeneration!=identityGeneration ||
        beforeWitness.nativeOnGround!=actualWitness.nativeOnGround ||
        std::memcmp(beforeWitness.hand,actualWitness.hand,sizeof(beforeWitness.hand)) ||
        !protectedLoadedReadbackCurrent(actualWitness,actualWitness,identityGeneration,sourceRevision)) return false;
    EnvironmentItemObject rawBefore=beforeCanonical;rawBefore.loadedSource=beforeLocal;
    if (!same(rawBefore,actualRaw)) return false;
    out=actualRaw;out.id=beforeCanonical.id;out.loadedSource=beforeCanonical.loadedSource;
    return true; // Baseline identity/hash projection only, never an alias/binding publication.
}
#endif
// A serializer observation is evidence for one save only, never canonical
// authority by itself. Native callers additionally fence the save/world/peer.
class ProtectedLoadedSerialiseAliases {
    struct Row {
        EnvironmentItemObject object;
        ProtectedLoadedWitness witness;
        EnvironmentLoadedSourceDescriptor alias;
    };
    std::vector<Row> rows_;
    bool failed_;
    unsigned pending_;
public:
    ProtectedLoadedSerialiseAliases():failed_(false),pending_(0) {}
    void clear() { rows_.clear();failed_=false;pending_=0; }
    void swap(ProtectedLoadedSerialiseAliases& other) {
        rows_.swap(other.rows_);std::swap(failed_,other.failed_);
        std::swap(pending_,other.pending_);
    }
    void reject() { failed_=true; }
    bool valid() const { return !failed_; }
    bool complete() const { return valid() && !pending_; }
    bool beginObservation() {
        if (failed_ || pending_>=ENVIRONMENT_ITEMS_MAX) { reject();return false; }
        ++pending_;return true;
    }
    bool endObservation() {
        if (failed_ || !pending_) { reject();return false; }
        --pending_;return true;
    }
    bool add(const EnvironmentItemObject& before,const EnvironmentItemObject& after,
            const ProtectedLoadedWitness& beforeWitness,const ProtectedLoadedWitness& afterWitness,
            const EnvironmentLoadedSourceDescriptor& alias) {
        if (failed_) return false;
        if (!beforeWitness.sourceRecordToken || beforeWitness.hand[0]!=before.item.itemType ||
            !sameProtectedLoadedWitness(before,after) || !same(before,after) ||
            !protectedLoadedReadbackCurrent(beforeWitness,afterWitness,
                beforeWitness.identityGeneration,beforeWitness.sourceRevision) ||
            !loadedSourceValid(alias) || alias.present!=1 ||
            alias.zoneX!=before.loadedSource.zoneX || alias.zoneZ!=before.loadedSource.zoneZ ||
            std::memcmp(alias.source,before.loadedSource.source,sizeof(alias.source))) {
            reject();return false;
        }
        for (unsigned i=0;i<rows_.size();++i) {
            const Row& row=rows_[i];
            const bool sameHand=!std::memcmp(row.witness.hand,beforeWitness.hand,sizeof(row.witness.hand));
            if (!sameHand && !sameLoadedKey(row.object.loadedSource,before.loadedSource) &&
                !sameLoadedKey(row.alias,alias)) continue;
            if (sameHand && same(row.object,before) && sameLoadedNative(row.alias,alias) &&
                protectedLoadedReadbackCurrent(row.witness,beforeWitness,
                    beforeWitness.identityGeneration,beforeWitness.sourceRevision)) return true;
            reject();return false;
        }
        if (rows_.size()>=ENVIRONMENT_ITEMS_MAX) { reject();return false; }
        Row row;row.object=before;row.witness=beforeWitness;row.alias=alias;rows_.push_back(row);
        return true;
    }
    bool find(const EnvironmentItemObject& object,const ProtectedLoadedWitness& witness,
            EnvironmentLoadedSourceDescriptor* out) const {
        if (out) std::memset(out,0,sizeof(*out));
        if (!complete() || !out || !sameProtectedLoadedWitness(object,object) ||
            !witness.identityGeneration || !witness.sourceRevision || !witness.sourceRecordToken ||
            witness.hand[0]!=object.item.itemType || (!witness.hand[3] && !witness.hand[4])) return false;
        bool known=false;
        for (unsigned i=0;i<rows_.size();++i) {
            const Row& row=rows_[i];
            if (!sameLoadedKey(row.object.loadedSource,object.loadedSource) &&
                !sameLoadedKey(row.alias,object.loadedSource) &&
                std::memcmp(row.witness.hand,witness.hand,sizeof(witness.hand))) continue;
            known=true;
            // Identity aliases outlive an unrelated zone's census change, but
            // never a reload/revocation of this exact native source record.
            if (row.witness.sourceRecordToken!=witness.sourceRecordToken ||
                row.witness.identityGeneration!=witness.identityGeneration ||
                std::memcmp(row.witness.hand,witness.hand,sizeof(witness.hand)) ||
                row.witness.nativeOnGround!=witness.nativeOnGround ||
                !same(row.object,object)) continue;
            *out=row.alias;return true;
        }
        // Unchanged native zones may be copied without reserializing their items.
        // Keep their proven raw UID; full bidirectional peer matching still applies.
        // A known but stale/contradictory alias must never take this path.
        if (!known) { *out=object.loadedSource;return true; }
        return false;
    }
};
// Separate from native loaded provenance: the caller must positively witness
// procedural birth, world-space/noninventory ownership, the exact native zone
// serializer call/result, and a completed save/world/load seal before publishing.
// A missing raw source or matching recipe/placement never supplies that proof.
struct SerializedProceduralWitness {
    unsigned int hand[5],identityGeneration,environmentGeneration;
    u64 captureToken;
    bool nativeOnGround;
};
class SerializedProceduralAliases {
    struct Row {
        EnvironmentItemObject object;
        SerializedProceduralWitness witness;
        EnvironmentLoadedSourceDescriptor alias;
    };
    std::vector<Row> rows_;
    bool failed_;
    static bool witnessValid(const SerializedProceduralWitness& w) {
        return (w.hand[0]==2 || w.hand[0]==3 || w.hand[0]==4 || w.hand[0]==46) &&
            (w.hand[3] || w.hand[4]) && w.identityGeneration &&
            w.environmentGeneration && w.captureToken;
    }
    static bool sameScope(const SerializedProceduralWitness& a,const SerializedProceduralWitness& b) {
        return a.identityGeneration==b.identityGeneration &&
            a.environmentGeneration==b.environmentGeneration && a.captureToken==b.captureToken;
    }
    static bool sameWitness(const SerializedProceduralWitness& a,const SerializedProceduralWitness& b) {
        return sameScope(a,b) && !std::memcmp(a.hand,b.hand,sizeof(a.hand)) &&
            a.nativeOnGround==b.nativeOnGround;
    }
    static bool sameSlot(const SerializedProceduralWitness& a,const SerializedProceduralWitness& b) {
        // Native hand: type/container/containerSerial/index/serial. A reused
        // slot with another serial contradicts this capture, never a new alias.
        return !std::memcmp(a.hand,b.hand,4*sizeof(a.hand[0]));
    }
    static bool savedZoneValid(const EnvironmentLoadedSourceDescriptor& source) {
        if (source.present!=1 || !loadedSourceValid(source)) return false;
        char file[16];std::sprintf(file,"zone.%d.%d.zone",source.zoneX,source.zoneZ);
        return !std::strcmp(file,source.source);
    }
public:
    SerializedProceduralAliases():failed_(false) {}
    void clear() { rows_.clear();failed_=false; }
    void swap(SerializedProceduralAliases& other) {
        rows_.swap(other.rows_);std::swap(failed_,other.failed_);
    }
    void reject() { failed_=true; }
    bool valid() const { return !failed_; }
    bool add(const EnvironmentItemObject& before,const EnvironmentItemObject& after,
            const SerializedProceduralWitness& beforeWitness,const SerializedProceduralWitness& afterWitness,
            const EnvironmentLoadedSourceDescriptor& savedOutput) {
        if (failed_) return false;
        if (!mutableStandalone(before) || !mutableStandalone(after) || !same(before,after) ||
            !loadedItemTypeValid(before.item.itemType) || beforeWitness.hand[0]!=before.item.itemType ||
            !witnessValid(beforeWitness) || !witnessValid(afterWitness) ||
            !sameWitness(beforeWitness,afterWitness) || !savedZoneValid(savedOutput) ||
            (!rows_.empty() && !sameScope(rows_[0].witness,beforeWitness))) {
            reject();return false;
        }
        for (unsigned i=0;i<rows_.size();++i) {
            const Row& row=rows_[i];
            if (!sameSlot(row.witness,beforeWitness) && !sameLoadedKey(row.alias,savedOutput)) continue;
            if (sameWitness(row.witness,beforeWitness) && same(row.object,before) &&
                sameLoadedNative(row.alias,savedOutput)) return true;
            reject();return false;
        }
        if (rows_.size()>=ENVIRONMENT_ITEMS_MAX) { reject();return false; }
        Row row;row.object=before;row.witness=beforeWitness;row.alias=savedOutput;
        rows_.push_back(row);return true;
    }
    // 0: no identity in this capture; 1: exact immutable projection;
    // -1: rejected capture or known contradictory scope, native identity or alias.
    int find(const EnvironmentItemObject& raw,const SerializedProceduralWitness& witness,
            EnvironmentLoadedSourceDescriptor* out) const {
        if (out) std::memset(out,0,sizeof(*out));
        if (failed_ || !out) return -1;
        if (!rows_.empty() && !sameScope(rows_[0].witness,witness)) return -1;
        for (unsigned i=0;i<rows_.size();++i) {
            const Row& row=rows_[i];
            const bool knownSlot=sameSlot(row.witness,witness);
            const bool knownAlias=loadedSourceValid(raw.loadedSource) &&
                sameLoadedKey(row.alias,raw.loadedSource);
            if (!knownSlot && !knownAlias) continue;
            if (!mutableStandalone(raw) || !witnessValid(witness) ||
                !sameWitness(row.witness,witness) || !same(row.object,raw)) return -1;
            *out=row.alias;return 1;
        }
        return 0;
    }
};
inline float rounded(float value,double scale) { return (float)(procedural::detail::quantize(value,scale)/scale); }
inline void canonicalAnchor(EnvironmentAnchor& a) {
    a.x=rounded(a.x,100);a.y=rounded(a.y,100);a.z=rounded(a.z,100);
}
inline u32 nativeFingerprint(const EnvironmentItemObject& value) {
    EnvironmentItemObject o=value;o.id=1;
    o.x=rounded(o.x,100);o.y=rounded(o.y,100);o.z=rounded(o.z,100);
    o.rotationW=rounded(o.rotationW,10000);o.rotationX=rounded(o.rotationX,10000);
    o.rotationY=rounded(o.rotationY,10000);o.rotationZ=rounded(o.rotationZ,10000);
    o.condition=rounded(o.condition,1000);o.charges=rounded(o.charges,1000);o.fullCharge=rounded(o.fullCharge,1000);
    canonicalAnchor(o.parent);canonicalAnchor(o.properOwner);canonicalAnchor(o.persistentOwner);
    if (o.group.present) {
        o.group.x=rounded(o.group.x,100);o.group.y=rounded(o.group.y,100);o.group.z=rounded(o.group.z,100);
        o.group.rotationW=rounded(o.group.rotationW,10000);o.group.rotationX=rounded(o.group.rotationX,10000);
        o.group.rotationY=rounded(o.group.rotationY,10000);o.group.rotationZ=rounded(o.group.rotationZ,10000);
        o.group.respawnTime=rounded(o.group.respawnTime,1000);
    }
    return fnv1aUpdate(fnv1aInit(),&o,sizeof(o));
}
typedef std::map<u64,EnvironmentItemObject> Objects;
inline bool pickupCommitRecipient(const InvXferPacket& command,u32 authenticatedSender,u32 recipient) {
    return !authenticatedSender && recipient>0 && recipient<MAX_PLAYERS &&
        command.operation==INV_OP_WORLD_PICKUP && command.ownerId==recipient;
}
// Wire classification only, never native creation/pickup authority. Runtime
// leaves additionally require a positive local birth and complete native proof.
inline bool runtimePickupSource(const EnvironmentItemObject& source) {
    return mutableStandalone(source) && loadedItemTypeValid(source.item.itemType);
}
inline bool pickupSourceValid(const EnvironmentItemObject& source) {
    return valid(source) && (source.group.present ? source.group.occupied!=0 : loadedItemTypeValid(source.item.itemType));
}
inline bool relocatablePickupSource(const EnvironmentItemObject& source) {
    return pickupSourceValid(source) && !source.group.present;
}
// Canonical catalogue keys only. Unbound native rows use peer-local IDs;
// their identity must instead be proven by the exact native hand and witness.
inline bool samePickupSourceKey(const EnvironmentItemObject& a,const EnvironmentItemObject& b) {
    if (a.loadedSource.present || b.loadedSource.present)
        return !a.group.present && !b.group.present && sameLoadedKey(a.loadedSource,b.loadedSource);
    if (a.group.present || b.group.present) return sameGroupKey(a.group,b.group);
    return a.id && a.id==b.id && runtimePickupSource(a) && runtimePickupSource(b);
}
inline bool pickupSourceAfterimage(const Objects& observed,const EnvironmentItemObject& source,bool consumed) {
    if (!pickupSourceValid(source)) return false;
    const bool relocatable=!source.group.present;
    if (relocatable && consumed && observed.count(source.id)) return false;
    unsigned matches=0;
    for (Objects::const_iterator it=observed.begin();it!=observed.end();++it) {
        // Even a malformed/cross-kind row cannot conceal an existing source key.
        const bool identity=source.loadedSource.present
            ? sameLoadedKey(source.loadedSource,it->second.loadedSource)
            : source.group.present ? sameGroupKey(source.group,it->second.group) : source.id==it->second.id;
        if (!identity) continue;
        if (++matches!=1 || (consumed ? relocatable ||
            !valid(it->second) || it->second.group.occupied : !sameNative(source,it->second))) return false;
    }
    return relocatable && consumed ? matches==0 : matches==1;
}
// Read-only selection over the COMPLETE opposite-side census, never unused rows.
// An exact saved-source key wins only with its full semantic witness. Any
// duplicate or contradictory exact key blocks cross-UID fallback; without an
// exact key, the semantic witness must be genuinely unique. Run both directions.
class ProtectedLoadedMatch {
    const EnvironmentItemObject& target_;
    const EnvironmentItemObject* exact_;
    const EnvironmentItemObject* semantic_;
    unsigned exactCount_,semanticCount_,size_,exactIndex_,semanticIndex_;
    bool exactWitness_;
public:
    explicit ProtectedLoadedMatch(const EnvironmentItemObject& target):target_(target),
        exact_(0),semantic_(0),exactCount_(0),semanticCount_(0),size_(0),
        exactIndex_(0),semanticIndex_(0),exactWitness_(false) {}
    void add(const EnvironmentItemObject& candidate) {
        const bool witness=sameProtectedLoadedWitness(target_,candidate);
        if (sameLoadedKey(target_.loadedSource,candidate.loadedSource)) {
            ++exactCount_;exact_=&candidate;exactIndex_=size_;exactWitness_=witness;
        }
        if (witness) {
            ++semanticCount_;semantic_=&candidate;semanticIndex_=size_;
        }
        ++size_;
    }
    unsigned matches(bool remapped=false) const {
        return remapped ? semanticCount_ :
            exactCount_ ? (exactCount_==1 && !exactWitness_ ? 0u : exactCount_) : semanticCount_;
    }
    const EnvironmentItemObject* unique(bool remapped=false) const {
        return matches(remapped)==1 ? (!remapped && exactCount_ ? exact_ : semantic_) : 0;
    }
    unsigned index(bool remapped=false) const {
        return matches(remapped)==1 ? (!remapped && exactCount_ ? exactIndex_ : semanticIndex_) : size_;
    }
};
inline const EnvironmentItemObject* uniqueProtectedLoadedHost(const Objects& host,
        const EnvironmentItemObject& local,bool remapped=false) {
    ProtectedLoadedMatch match(local);
    for (Objects::const_iterator it=host.begin();it!=host.end();++it) match.add(it->second);
    return match.unique(remapped);
}
// A reserialized native state-record UID is not a cross-peer identity. A
// contradictory exact key can be bypassed for READ-ONLY association only after
// the complete protected subsets form a unique full-state bijection. Only the
// peer-local saved UID and row ID are excluded; duplicate keys/witnesses stay unsafe.
template<class NativeRow>
inline bool protectedLoadedRemapComplete(const Objects& host,const std::vector<NativeRow>& native) {
    unsigned hostCount=0,nativeCount=0;
    for (unsigned i=0;i<native.size();++i) if (native[i].object.loadedSource.present) {
        if (!valid(native[i].object)) return false;
        ++nativeCount;
        for (unsigned j=0;j<i;++j)
            if (sameLoadedKey(native[i].object.loadedSource,native[j].object.loadedSource)) return false;
    }
    for (Objects::const_iterator it=host.begin();it!=host.end();++it) if (it->second.loadedSource.present) {
        if (!valid(it->second)) return false;
        ++hostCount;
        for (Objects::const_iterator prior=host.begin();prior!=it;++prior)
            if (sameLoadedKey(it->second.loadedSource,prior->second.loadedSource)) return false;
        ProtectedLoadedMatch match(it->second);
        for (unsigned j=0;j<native.size();++j) match.add(native[j].object);
        if (match.matches(true)!=1 ||
            uniqueProtectedLoadedHost(host,native[match.index(true)].object,true)!=&it->second) return false;
    }
    return hostCount && hostCount==nativeCount;
}
// remap is local to this complete physical census: -1 untested, 0 refused,
// 1 proven. Peer-local row IDs are not physical state. Never retain the proof
// across updates, snapshots, native mutations or recaptures.
template<class NativeRow>
inline unsigned protectedLoadedCensusIndex(const Objects& host,const std::vector<NativeRow>& native,
        const EnvironmentItemObject& target,int& remap) {
    ProtectedLoadedMatch match(target);
    for (unsigned j=0;j<native.size();++j) match.add(native[j].object);
    unsigned found=match.index();
    if (found<native.size() && uniqueProtectedLoadedHost(host,native[found].object)==&target) return found;
    if (remap<0) remap=protectedLoadedRemapComplete(host,native)?1:0;
    if (!remap) return (unsigned)native.size();
    found=match.index(true);
    return found<native.size() && uniqueProtectedLoadedHost(host,native[found].object,true)==&target
        ? found : (unsigned)native.size();
}
struct GroupKeyLess {
    bool operator()(const EnvironmentGroupDescriptor* a,const EnvironmentGroupDescriptor* b) const {
        return compareGroupKey(*a,*b)<0;
    }
};
struct LoadedKeyLess {
    bool operator()(const EnvironmentLoadedSourceDescriptor* a,
                    const EnvironmentLoadedSourceDescriptor* b) const {
        int order=std::strcmp(a->source,b->source);if (order) return order<0;
        order=std::strcmp(a->instance,b->instance);if (order) return order<0;
        return a->zoneX!=b->zoneX?a->zoneX<b->zoneX:a->zoneZ<b->zoneZ;
    }
};
inline u32 digest(const Objects& rows) {
    if (rows.size()>ENVIRONMENT_ITEMS_MAX) return 0;
    u32 h=procedural::detail::integer(fnv1aInit(),rows.size());
    const EnvironmentGroupDescriptor* groups[ENVIRONMENT_ITEMS_MAX];unsigned groupCount=0;
    const EnvironmentLoadedSourceDescriptor* loaded[ENVIRONMENT_ITEMS_MAX];unsigned loadedCount=0;
    for (Objects::const_iterator it=rows.begin();it!=rows.end();++it) {
        if (it->first!=it->second.id || !valid(it->second)) return 0;
        if (it->second.group.present) groups[groupCount++]=&it->second.group;
        if (it->second.loadedSource.present) loaded[loadedCount++]=&it->second.loadedSource;
        // Packed fixed-width wire payload: snapshot digest validates the exact
        // transmitted bytes, not a recomputed native floating-point approximation.
        h=fnv1aUpdate(h,&it->second,sizeof(it->second));
    }
    std::sort(groups,groups+groupCount,GroupKeyLess());
    for (unsigned i=1;i<groupCount;++i) if (sameGroupKey(*groups[i-1],*groups[i])) return 0;
    std::sort(loaded,loaded+loadedCount,LoadedKeyLess());
    for (unsigned i=1;i<loadedCount;++i) if (sameLoadedKey(*loaded[i-1],*loaded[i])) return 0;
    return h?h:1;
}
// One immutable catalogue timeline per region. Unchanged rows are shared by
// epochs; a pickup normally retains only one removal, not another full set.
// Capacity exhaustion rejects new authority, never evicts a live obligation.
class PickupCatalogueHistory {
    struct Version { u32 epoch;bool present;EnvironmentItemObject object; };
    struct Epoch { u32 count,checksum; };
    struct Backfill { u64 id;const EnvironmentItemObject* desired;bool restore,eraseNext; };
    std::map<u64,std::vector<Version> > rows_;
    std::map<u32,Epoch> epochs_;
    unsigned versions_;
public:
    PickupCatalogueHistory():versions_(0) {}
    bool remember(u32 epoch,const Objects& rows) {
        const u32 checksum=digest(rows);if (!epoch || !checksum) return false;
        std::map<u32,Epoch>::const_iterator old=epochs_.find(epoch);
        if (old!=epochs_.end()) {
            Objects exact;
            if (!materialize(epoch,checksum,exact) || exact.size()!=rows.size()) return false;
            for (Objects::const_iterator i=rows.begin();i!=rows.end();++i)
                if (exact.find(i->first)==exact.end() || !same(exact.find(i->first)->second,i->second)) return false;
            return true;
        }
        if (epochs_.size()>=4096) return false;
        if (!epochs_.empty() && epoch<epochs_.rbegin()->first) {
            // A reload can first need an older source catalogue after a newer
            // live pickup was seen. Insert only changed rows and restore the
            // next known epoch; never rewrite any already authenticated view.
            const u32 next=epochs_.upper_bound(epoch)->first;
            std::vector<Backfill> changes;unsigned additions=0;
            std::map<u64,std::vector<Version> >::const_iterator saved=rows_.begin();
            Objects::const_iterator incoming=rows.begin();
            while (saved!=rows_.end() || incoming!=rows.end()) {
                const u64 id=saved==rows_.end()?incoming->first:
                    incoming==rows.end()?saved->first:(saved->first<incoming->first?saved->first:incoming->first);
                const std::vector<Version>* versions=saved!=rows_.end() && saved->first==id?&saved->second:0;
                const EnvironmentItemObject* desired=incoming!=rows.end() && incoming->first==id?&incoming->second:0;
                const Version* before=0;const Version* successor=0;
                if (versions) for (unsigned n=0;n<versions->size();++n) {
                    if ((*versions)[n].epoch<=epoch) before=&(*versions)[n];
                    if ((*versions)[n].epoch==next) successor=&(*versions)[n];
                }
                const bool present=before && before->present;
                if (present!=(desired!=0) || (present && desired && !same(before->object,*desired))) {
                    Backfill change;change.id=id;change.desired=desired;change.restore=successor==0;
                    change.eraseNext=successor && successor->present==(desired!=0) &&
                        (!desired || same(successor->object,*desired));
                    changes.push_back(change);additions+=change.eraseNext?0:change.restore?2:1;
                }
                if (versions) ++saved;
                if (desired) ++incoming;
            }
            if (versions_+additions>ENVIRONMENT_ITEMS_MAX*16) return false;
            for (unsigned n=0;n<changes.size();++n) {
                const Backfill& change=changes[n];std::vector<Version>& versions=rows_[change.id];
                Version restore={};restore.epoch=next;
                if (change.restore) for (unsigned v=0;v<versions.size() && versions[v].epoch<=epoch;++v)
                    restore=versions[v];
                restore.epoch=next;
                if (change.eraseNext)
                    for (std::vector<Version>::iterator v=versions.begin();v!=versions.end();++v)
                        if (v->epoch==next) { versions.erase(v);break; }
                Version inserted={};inserted.epoch=epoch;inserted.present=change.desired!=0;
                if (change.desired) inserted.object=*change.desired;
                std::vector<Version>::iterator at=versions.begin();
                while (at!=versions.end() && at->epoch<epoch) ++at;
                versions.insert(at,inserted);
                if (change.restore) {
                    at=versions.begin();while (at!=versions.end() && at->epoch<next) ++at;
                    versions.insert(at,restore);
                }
            }
            versions_+=additions;Epoch e;e.count=(u32)rows.size();e.checksum=checksum;epochs_[epoch]=e;
            return true;
        }
        unsigned additions=0;
        for (Objects::const_iterator i=rows.begin();i!=rows.end();++i) {
            std::map<u64,std::vector<Version> >::const_iterator prior=rows_.find(i->first);
            if (prior==rows_.end() || !prior->second.back().present ||
                !same(prior->second.back().object,i->second)) ++additions;
        }
        for (std::map<u64,std::vector<Version> >::const_iterator i=rows_.begin();i!=rows_.end();++i)
            if (i->second.back().present && !rows.count(i->first)) ++additions;
        if (versions_+additions>ENVIRONMENT_ITEMS_MAX*16) return false;
        for (Objects::const_iterator i=rows.begin();i!=rows.end();++i) {
            std::vector<Version>& versions=rows_[i->first];
            if (!versions.empty() && versions.back().present && same(versions.back().object,i->second)) continue;
            Version v;v.epoch=epoch;v.present=true;v.object=i->second;versions.push_back(v);
        }
        for (std::map<u64,std::vector<Version> >::iterator i=rows_.begin();i!=rows_.end();++i)
            if (i->second.back().present && !rows.count(i->first)) {
                Version v={};v.epoch=epoch;v.present=false;i->second.push_back(v);
            }
        versions_+=additions;Epoch e;e.count=(u32)rows.size();e.checksum=checksum;epochs_[epoch]=e;
        return true;
    }
    bool materialize(u32 epoch,u32 checksum,Objects& out) const {
        std::map<u32,Epoch>::const_iterator known=epochs_.find(epoch);
        if (known==epochs_.end() || known->second.checksum!=checksum) return false;
        out.clear();
        for (std::map<u64,std::vector<Version> >::const_iterator i=rows_.begin();i!=rows_.end();++i)
            for (unsigned n=(unsigned)i->second.size();n;--n) if (i->second[n-1].epoch<=epoch) {
                if (i->second[n-1].present) out[i->first]=i->second[n-1].object;
                break;
            }
        return out.size()==known->second.count && digest(out)==checksum;
    }
    const EnvironmentItemObject* sourceAt(u32 epoch,u32 checksum,u64 id) const {
        std::map<u32,Epoch>::const_iterator known=epochs_.find(epoch);
        std::map<u64,std::vector<Version> >::const_iterator row=rows_.find(id);
        if (known==epochs_.end() || known->second.checksum!=checksum || row==rows_.end()) return 0;
        for (unsigned n=(unsigned)row->second.size();n;--n) if (row->second[n-1].epoch<=epoch)
            return row->second[n-1].present && relocatablePickupSource(row->second[n-1].object)?&row->second[n-1].object:0;
        return 0;
    }
    bool sourceAbsent(u32 epoch,u32 checksum,u64 id,const Objects& current,EnvironmentItemObject& out) const {
        const EnvironmentItemObject* source=sourceAt(epoch,checksum,id);
        if (!source || !pickupSourceAfterimage(current,*source,true)) return false;
        out=*source;return true;
    }
    bool removalRevoked(u32 epoch,u32 checksum,u64 id,const Objects& current) const {
        const EnvironmentItemObject* source=sourceAt(epoch,checksum,id);
        return source && !pickupSourceAfterimage(current,*source,true);
    }
};
// Historical evidence never replaces a CURRENT row, even on a network-id
// collision. Scope/authenticated grant checks belong to the runtime caller.
inline bool pickupHistoricalSource(const PickupCatalogueHistory& history,const Objects& current,
        u32 currentEpoch,const InvXferPacket& grant,EnvironmentItemObject& out) {
    EnvironmentItemObject source={};
    if (grant.operation!=INV_OP_WORLD_PICKUP || !currentEpoch || currentEpoch<=grant.sourceRevision ||
        current.count(grant.worldObjectId) ||
        !history.sourceAbsent(grant.sourceRevision,grant.worldDigest,grant.worldObjectId,current,source)) return false;
    const InvItemEntry& item=source.item;
    if (item.quantity!=grant.quantity || item.itemType!=grant.itemType || item.quality!=grant.quality ||
        item.level!=grant.level || std::strcmp(item.stringID,grant.stringID) ||
        std::strcmp(item.manufacturer,grant.manufacturer) || std::strcmp(item.material,grant.material)) return false;
    out=source;return true;
}
// Full, bidirectionally unique CURRENT + explicitly granted historical census.
// The only non-exact rows permitted are CURRENT groups already independently
// native-preflighted at these exact capture indices. This is progress authority
// only: with an empty group list it also proves historical pickup closure;
// with allowed==current it requires full CURRENT closure, never READY by itself.
template<class NativeRow>
inline bool accountPickupCensus(const Objects& current,const Objects& allowed,
        const std::vector<NativeRow>& native,
        const std::vector<std::pair<unsigned,const EnvironmentItemObject*> >& preflightedGroups,
        std::map<u64,unsigned>& matched) {
    matched.clear();
    if (!digest(allowed)) return false;
    for (Objects::const_iterator row=current.begin();row!=current.end();++row) {
        Objects::const_iterator canonical=allowed.find(row->first);
        if (canonical==allowed.end() || !same(row->second,canonical->second)) return false;
    }
    for (Objects::const_iterator row=allowed.begin();row!=allowed.end();++row)
        if (!current.count(row->first) && !relocatablePickupSource(row->second)) return false;
    int protectedRemap=-1;
    for (unsigned n=0;n<native.size();++n) {
        const EnvironmentItemObject& local=native[n].object;
        if (!valid(local)) return false;
        const EnvironmentItemObject* canonical=0;
        if (local.loadedSource.present) {
            canonical=uniqueProtectedLoadedHost(allowed,local);
            if (!canonical) canonical=uniqueProtectedLoadedHost(allowed,local,true);
            if (!canonical || protectedLoadedCensusIndex(allowed,native,*canonical,protectedRemap)!=n) return false;
        } else {
            for (Objects::const_iterator row=allowed.begin();row!=allowed.end();++row) {
                bool matches=sameNative(row->second,local);
                if (!matches && sameGroupKey(row->second.group,local.group)) {
                    Objects::const_iterator target=current.find(row->first);
                    for (unsigned j=0;target!=current.end() && j<preflightedGroups.size();++j)
                        if (preflightedGroups[j].first==n && preflightedGroups[j].second==&target->second)
                            matches=true;
                }
                if (!matches) continue;
                if (canonical) return false;
                canonical=&row->second;
            }
        }
        if (!canonical || !matched.insert(std::make_pair(canonical->id,n)).second) return false;
    }
    for (Objects::const_iterator row=current.begin();row!=current.end();++row)
        if (!matched.count(row->first)) return false;
    return true;
}
inline bool pickupReplicaCommand(const InvXferPacket& request,u32 peer,u32 load,u32 scope,u32 checkpoint,
        InvXferPacket& out) {
    if (!peer || peer>=MAX_PLAYERS || !load || !scope || !checkpoint ||
        request.operation!=INV_OP_WORLD_PICKUP || !request.worldToken) return false;
    out=request;out.ownerId=peer;out.worldLoadId=load;out.worldScopeId=scope;
    out.xferId=out.actorRevision=checkpoint;return true;
}
class PickupObserverScopes {
    u32 loads_[MAX_PLAYERS],scopes_[MAX_PLAYERS],checkpoints_[MAX_PLAYERS],epochs_[MAX_PLAYERS],digests_[MAX_PLAYERS];
public:
    PickupObserverScopes() {
        memset(loads_,0,sizeof(loads_));memset(scopes_,0,sizeof(scopes_));memset(checkpoints_,0,sizeof(checkpoints_));
        memset(epochs_,0,sizeof(epochs_));memset(digests_,0,sizeof(digests_));
    }
    bool needs(u32 peer,u32 load,u32 scope,u32 epoch=0,u32 digest=0) const {
        return peer>0 && peer<MAX_PLAYERS && load && scope &&
            (loads_[peer]!=load || scopes_[peer]!=scope || !checkpoints_[peer] ||
             (epoch && (epochs_[peer]!=epoch || digests_[peer]!=digest)));
    }
    void sent(u32 peer,u32 load,u32 scope,u32 checkpoint,u32 epoch=0,u32 digest=0) {
        if (peer>0 && peer<MAX_PLAYERS) {
            loads_[peer]=load;scopes_[peer]=scope;checkpoints_[peer]=checkpoint;epochs_[peer]=epoch;digests_[peer]=digest;
        }
    }
    void retire(u32 peer) { if (peer<MAX_PLAYERS) loads_[peer]=scopes_[peer]=checkpoints_[peer]=epochs_[peer]=digests_[peer]=0; }
    bool acknowledge(u32 peer,u32 checkpoint) const {
        return peer>0 && peer<MAX_PLAYERS && checkpoint && checkpoints_[peer]==checkpoint;
    }
};
class PickupNativeConservation {
    EnvironmentItemObject source_;
    ProtectedLoadedWitness witness_;
    RuntimeProceduralWitness runtimeWitness_;
    std::vector<InvItemEntry> before_;
    bool bound_,attempted_,proven_,keepBefore_;
public:
    PickupNativeConservation():bound_(false),attempted_(false),proven_(false),keepBefore_(false) {
        memset(&source_,0,sizeof(source_));memset(&witness_,0,sizeof(witness_));
        memset(&runtimeWitness_,0,sizeof(runtimeWitness_));
    }
    bool matches(const ProtectedLoadedWitness& witness) const {
        return bound_ && source_.loadedSource.present && witness.identityGeneration==witness_.identityGeneration &&
            witness.sourceRecordToken && witness.sourceRecordToken==witness_.sourceRecordToken &&
            !memcmp(witness.hand,witness_.hand,sizeof(witness.hand));
    }
    bool bind(const EnvironmentItemObject& source,const ProtectedLoadedWitness& witness,
            const InvItemEntry* before,unsigned count,bool keepBefore=false) {
        if (bound_) return !attempted_ && matches(witness) && same(source_,source) &&
            before_.size()==count && (!count || (before && !memcmp(&before_[0],before,count*sizeof(InvItemEntry))));
        if (!pickupSourceValid(source) || !source.loadedSource.present || !witness.sourceRecordToken ||
            !witness.identityGeneration || !witness.nativeOnGround ||
            !inventory_transaction::checkpointParentsValid(before,count)) return false;
        source_=source;witness_=witness;before_.clear();if (count) before_.assign(before,before+count);
        bound_=true;keepBefore_=keepBefore;return true;
    }
    bool attempt(const ProtectedLoadedWitness& witness) {
        if (!matches(witness) || attempted_) return false;
        attempted_=true;return true;
    }
    bool matches(const RuntimeProceduralWitness& witness) const {
        return bound_ && !source_.loadedSource.present && !source_.group.present &&
            witness.identityGeneration && witness.identityGeneration==runtimeWitness_.identityGeneration &&
            witness.environmentGeneration && witness.environmentGeneration==runtimeWitness_.environmentGeneration &&
            witness.worldToken && witness.worldToken==runtimeWitness_.worldToken &&
            witness.birthRevision && witness.birthRevision==runtimeWitness_.birthRevision &&
            witness.load && witness.load==runtimeWitness_.load &&
            witness.object && witness.object==runtimeWitness_.object &&
            witness.nativeOnGround==runtimeWitness_.nativeOnGround &&
            !memcmp(witness.hand,runtimeWitness_.hand,sizeof(witness.hand));
    }
    bool bind(const EnvironmentItemObject& source,const RuntimeProceduralWitness& witness,
            const InvItemEntry* before,unsigned count,bool keepBefore=false) {
        if (bound_) return !attempted_ && matches(witness) && source_.id==source.id && same(source_,source) &&
            before_.size()==count && (!count || (before && !memcmp(&before_[0],before,count*sizeof(InvItemEntry))));
        if (!runtimePickupSource(source) || !loadedItemTypeValid(witness.hand[0]) ||
            (!witness.hand[3] && !witness.hand[4]) || !witness.identityGeneration ||
            !witness.environmentGeneration || !witness.worldToken || !witness.birthRevision ||
            !witness.load || !witness.object ||
            !inventory_transaction::checkpointParentsValid(before,count)) return false;
        source_=source;runtimeWitness_=witness;before_.clear();if (count) before_.assign(before,before+count);
        bound_=true;keepBefore_=keepBefore;return true;
    }
    bool attempt(const RuntimeProceduralWitness& witness) {
        if (!matches(witness) || attempted_) return false;
        attempted_=true;return true;
    }
    bool observe(InvItemEntry* actual,unsigned count,bool consumed) {
        if (proven_) return true; // historical observation is immutable, not a demand to recreate that kit
        if (!attempted_ || !consumed || !inventory_transaction::pickupConserved(
            before_.empty()?0:&before_[0],(unsigned)before_.size(),actual,count,source_.item,source_.item.quantity)) return false;
        proven_=true;if (!keepBefore_) std::vector<InvItemEntry>().swap(before_);return true;
    }
    bool preservesOwnedKit(InvItemEntry* wanted,unsigned count) const {
        return proven_ && keepBefore_ &&
            (inventory_transaction::equivalentCheckpoint(before_.empty()?0:&before_[0],(unsigned)before_.size(),wanted,count) ||
             inventory_transaction::pickupConserved(before_.empty()?0:&before_[0],(unsigned)before_.size(),
                 wanted,count,source_.item,source_.item.quantity));
    }
    void finishCheckpoint() { keepBefore_=false;std::vector<InvItemEntry>().swap(before_); }
    bool attempted() const { return attempted_; }
    bool proven() const { return proven_; }
};
class Snapshot {
public:
    Snapshot():world_(0),load_(0),scope_(0),rx_(0),rz_(0),epoch_(0),count_(0),digest_(0),begun_(false),bad_(false),complete_(false) {}
    void reset(u64 w,u32 l,i32 x,i32 z,u32 scope) { *this=Snapshot();world_=w;load_=l;scope_=scope;rx_=x;rz_=z; }
    bool accept(const EnvironmentItemPacket& p) {
        if (!world_ || !scope_ || p.worldToken!=world_ || p.loadId!=load_ || p.scopeId!=scope_ || p.regionX!=rx_ || p.regionZ!=rz_ || !p.epoch || p.epoch<epoch_) return false;
        if (p.operation!=ENV_BEGIN && p.operation!=ENV_ROW && p.operation!=ENV_END) return false;
        if (p.operation==ENV_BEGIN && p.epoch>epoch_) {
            epoch_=p.epoch;count_=p.count;digest_=p.digest;rows_.clear();begun_=true;bad_=complete_=false;
        }
        if (!begun_ || bad_ || p.epoch!=epoch_) return false;
        if (p.count>ENVIRONMENT_ITEMS_MAX || p.count!=count_ || !p.digest || p.digest!=digest_) return invalidate();
        if (p.operation==ENV_BEGIN) return true;
        if (p.operation==ENV_ROW) {
            if (!valid(p.object) || (p.object.loadedSource.present &&
                (p.object.loadedSource.zoneX!=rx_ || p.object.loadedSource.zoneZ!=rz_)))
                return invalidate();
            Objects::const_iterator it=rows_.find(p.object.id);
            if (it!=rows_.end()) return same(it->second,p.object) ? true : invalidate();
            if (complete_ || rows_.size()>=count_) return invalidate();
            rows_[p.object.id]=p.object; return true;
        }
        if (rows_.size()!=count_) return false;
        if (digest(rows_)!=digest_) return invalidate();
        complete_=true;return true;
    }
    bool complete() const { return complete_ && !bad_; }
    u32 epoch() const { return epoch_; }
    u32 checksum() const { return digest_; }
    const Objects& rows() const { return rows_; }
private:
    bool invalidate() { bad_=true;complete_=false;return false; }
    u64 world_;u32 load_,scope_;i32 rx_,rz_;u32 epoch_,count_,digest_;
    bool begun_,bad_,complete_;Objects rows_;
};
#ifdef KENSHICOOP_HARNESS
// Denial-only classification of one source-only authenticated HOST catalogue
// transition, not evidence of an actor grant, recipient authorization or native
// closure. The old applied catalogue remains authoritative until reconciliation.
// The harness still needs its real attempted mutation and full fenced native/
// actor conservation proof; this helper cannot certify READY or acknowledge it.
inline bool pickupHandoffTarget(const Objects& applied,u32 appliedEpoch,const Snapshot& snapshot,
        const InvXferPacket& expected,const EnvironmentItemPacket& target) {
    if (expected.type!=PKT_INV_XFER || expected.operation!=INV_OP_WORLD_PICKUP || expected.xferId ||
        !expected.ownerId || expected.ownerId>=MAX_PLAYERS || !expected.worldToken ||
        !expected.worldLoadId || !expected.worldScopeId || !expected.worldObjectId ||
        !expected.sourceRevision || !expected.worldDigest || expected.dType!=1 ||
        !(expected.dIndex|expected.dSerial) || appliedEpoch!=expected.sourceRevision ||
        digest(applied)!=expected.worldDigest || !snapshot.complete() ||
        snapshot.epoch()<=appliedEpoch || snapshot.rows().size()!=applied.size()) return false;
    static const EnvironmentItemObject noObject={0};
    if (target.type!=PKT_ENVIRONMENT_ITEMS || target.operation!=ENV_END || target.ownerId ||
        target.targetId!=expected.ownerId || target.worldToken!=expected.worldToken ||
        target.loadId!=expected.worldLoadId || target.scopeId!=expected.worldScopeId ||
        target.regionX!=expected.worldRegionX || target.regionZ!=expected.worldRegionZ ||
        target.epoch!=snapshot.epoch() || target.count!=snapshot.rows().size() ||
        target.digest!=snapshot.checksum() || !target.digest ||
        std::memcmp(&target.object,&noObject,sizeof(noObject))) return false;
    Objects::const_iterator selected=applied.find(expected.worldObjectId);
    if (selected==applied.end() || !pickupSourceValid(selected->second) ||
        !selected->second.group.present || !selected->second.group.occupied) return false;
    const EnvironmentItemObject& source=selected->second;
    const InvItemEntry& item=source.item;
    if (item.itemType!=expected.itemType || item.quantity!=expected.quantity ||
        item.quality!=expected.quality || item.level!=expected.level ||
        std::memcmp(item.stringID,expected.stringID,sizeof(item.stringID)) ||
        std::memcmp(item.manufacturer,expected.manufacturer,sizeof(item.manufacturer)) ||
        std::memcmp(item.material,expected.material,sizeof(item.material))) return false;
    for (Objects::const_iterator row=applied.begin();row!=applied.end();++row) {
        Objects::const_iterator after=snapshot.rows().find(row->first);
        if (after==snapshot.rows().end()) return false;
        if (row!=selected) {
            if (!same(row->second,after->second)) return false;
            continue;
        }
        // Empty native group slots retain the exact root/room, not the removed
        // child's kit, owner, flags or pose. Only its respawn clock may advance.
        EnvironmentItemObject consumed={};consumed.id=source.id;consumed.parent=source.parent;
        consumed.group=source.group;consumed.group.occupied=0;
        consumed.group.respawnTime=after->second.group.respawnTime;
        consumed.x=source.group.x;consumed.y=source.group.y;consumed.z=source.group.z;
        consumed.rotationW=source.group.rotationW;consumed.rotationX=source.group.rotationX;
        consumed.rotationY=source.group.rotationY;consumed.rotationZ=source.group.rotationZ;
        if (!same(consumed,after->second)) return false;
    }
    return true;
}
// PowerShell's independent FNV deadline projection depends on this exact packed
// suffix: immutable placement then loaded source. Keep the VC100 guards beside
// the HARNESS proof so a layout change cannot silently omit identity bytes.
typedef char PickupEmptyLoadedSuffixSize[(sizeof(EnvironmentLoadedSourceDescriptor)==268)?1:-1];
typedef char PickupEmptyDeadlineFloatSize[(sizeof(float)==4)?1:-1];
typedef char PickupEmptyPlacementSize[(sizeof(EnvironmentGroupPlacement)==32)?1:-1];
typedef char PickupEmptyPlacementOffset[(offsetof(EnvironmentGroupDescriptor,placement)==
    offsetof(EnvironmentGroupDescriptor,respawnTime)+sizeof(float))?1:-1];
typedef char PickupEmptyPlacementEnd[(sizeof(EnvironmentGroupDescriptor)==
    offsetof(EnvironmentGroupDescriptor,placement)+sizeof(EnvironmentGroupPlacement))?1:-1];
typedef char PickupEmptyLoadedSuffixOffset[(offsetof(EnvironmentItemObject,loadedSource)==
    offsetof(EnvironmentItemObject,group)+sizeof(EnvironmentGroupDescriptor))?1:-1];
typedef char PickupEmptyLoadedSuffixEnd[(sizeof(EnvironmentItemObject)==
    offsetof(EnvironmentItemObject,loadedSource)+sizeof(EnvironmentLoadedSourceDescriptor))?1:-1];
struct PickupEmptyTransitionProof {
    u32 emptyExpectedNative,targetNative;
    float targetRespawn;
};
// Comparison evidence only. Neither positively witnessed native phase implies
// catalogue publication, READY or an actor grant. Missing/contradictory phases fail.
inline bool pickupEmptyTransition(const EnvironmentItemObject& source,
        const EnvironmentItemObject& target,const EnvironmentItemObject& actual,
        bool currentComplete,bool nativeOperationPending,bool nativeOperationComplete,
        double nativeHours,PickupEmptyTransitionProof& proof) {
    if (!currentComplete || nativeOperationPending==nativeOperationComplete ||
        (nativeOperationComplete && actual.group.respawnTime!=target.group.respawnTime) ||
        !procedural::detail::finite(nativeHours) ||
        !pickupSourceValid(source) || !source.group.present || !source.group.occupied ||
        target.id!=source.id ||
        !valid(target) || !target.group.present || target.group.occupied ||
        !(target.group.respawnTime>nativeHours) || !(actual.group.respawnTime>nativeHours)) return false;
    EnvironmentItemObject consumed={};consumed.id=source.id;consumed.parent=source.parent;
    consumed.group=source.group;consumed.group.occupied=0;
    consumed.group.respawnTime=target.group.respawnTime;
    consumed.x=source.group.x;consumed.y=source.group.y;consumed.z=source.group.z;
    consumed.rotationW=source.group.rotationW;consumed.rotationX=source.group.rotationX;
    consumed.rotationY=source.group.rotationY;consumed.rotationZ=source.group.rotationZ;
    if (std::memcmp(&consumed,&target,sizeof(target))) return false;
    // Derive from the authenticated object; replace ONLY the observed deadline.
    EnvironmentItemObject expected=target;expected.group.respawnTime=actual.group.respawnTime;
    EnvironmentItemObject observed=actual;observed.id=source.id;
    if (!valid(expected) || !valid(observed) || std::memcmp(&expected,&observed,sizeof(expected)) ||
        nativeFingerprint(expected)!=nativeFingerprint(actual)) return false;
    PickupEmptyTransitionProof result={nativeFingerprint(expected),nativeFingerprint(target),target.group.respawnTime};
    proof=result;return true;
}
#endif
// HISTORY has its own assembler and cannot be fed to the CURRENT consumer.
class PickupHistorySnapshot {
    Snapshot snapshot_;
public:
    void reset(u64 world,u32 load,i32 x,i32 z,u32 scope) { snapshot_.reset(world,load,x,z,scope); }
    bool accept(const EnvironmentItemPacket& packet) {
        EnvironmentItemPacket p=packet;
        if (p.operation==ENV_HISTORY_BEGIN) p.operation=ENV_BEGIN;
        else if (p.operation==ENV_HISTORY_ROW) p.operation=ENV_ROW;
        else if (p.operation==ENV_HISTORY_END) p.operation=ENV_END;
        else return false;
        return snapshot_.accept(p);
    }
    bool complete() const { return snapshot_.complete(); }
    u32 epoch() const { return snapshot_.epoch(); }
    const Objects& rows() const { return snapshot_.rows(); }
};
struct PickupActorKey {
    u32 words[5];
    explicit PickupActorKey(const u32* key) { memcpy(words,key,sizeof(words)); }
    bool operator<(const PickupActorKey& other) const { return memcmp(words,other.words,sizeof(words))<0; }
};
inline bool pickupActorCheckpointValid(const EnvironmentItemPacket& packet) {
    const EnvironmentAnchor& actor=packet.object.parent;
    if (packet.type!=PKT_ENVIRONMENT_ITEMS || packet.operation!=ENV_ACTOR_CHECKPOINT || packet.ownerId ||
        !packet.targetId || packet.targetId>=MAX_PLAYERS || !packet.worldToken || !packet.loadId || !packet.scopeId ||
        !packet.epoch || !packet.digest || packet.count>ENVIRONMENT_ITEMS_MAX ||
        !packet.object.id || packet.object.id>0xffffffffu || !anchorValid(actor) ||
        actor.type!=1 || !canonicalLoadedText(actor.sid) || !canonicalLoadedText(actor.instance) ||
        actor.x!=0 || actor.y!=0 || actor.z!=0) return false;
    EnvironmentItemObject expected={};expected.id=packet.object.id;expected.parent=actor;
    return !memcmp(&packet.object,&expected,sizeof(expected));
}
class PickupActorCheckpoint {
    EnvironmentItemPacket packet_;
    u64 world_;u32 load_,scope_;i32 x_,z_;bool admitted_;
public:
    PickupActorCheckpoint():world_(0),load_(0),scope_(0),x_(0),z_(0),admitted_(false) { memset(&packet_,0,sizeof(packet_)); }
    void reset(u64 world,u32 load,i32 x,i32 z,u32 scope) {
        world_=world;load_=load;x_=x;z_=z;scope_=scope;admitted_=false;memset(&packet_,0,sizeof(packet_));
    }
    bool accept(const EnvironmentItemPacket& packet) {
        if (!pickupActorCheckpointValid(packet) || packet.worldToken!=world_ || packet.loadId!=load_ ||
            packet.scopeId!=scope_ || packet.regionX!=x_ || packet.regionZ!=z_) return false;
        if (admitted_) {
            if (memcmp(&packet_.object.parent,&packet.object.parent,sizeof(EnvironmentAnchor)) ||
                packet.object.id<packet_.object.id || packet.epoch<packet_.epoch || packet.targetId!=packet_.targetId) return false;
            if (packet.epoch==packet_.epoch &&
                (packet.digest!=packet_.digest || packet.count!=packet_.count)) return false;
            if (packet.object.id==packet_.object.id && packet.epoch==packet_.epoch)
                return !memcmp(&packet_,&packet,sizeof(packet));
        }
        packet_=packet;admitted_=true;return true;
    }
    bool current(const Snapshot& snapshot) const {
        return admitted_ && snapshot.complete() && snapshot.epoch()==packet_.epoch &&
            snapshot.checksum()==packet_.digest && snapshot.rows().size()==packet_.count;
    }
    // Pending is a hold only, never permission to install an actor inventory.
    bool pending(const Snapshot& snapshot) const {
        return admitted_ && (snapshot.epoch()<packet_.epoch ||
            (snapshot.epoch()==packet_.epoch && !snapshot.complete()));
    }
    u32 checkpoint() const { return (u32)packet_.object.id; }
    const EnvironmentAnchor& anchor() const { return packet_.object.parent; }
};
} }
#endif

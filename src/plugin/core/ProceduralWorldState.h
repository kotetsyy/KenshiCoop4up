#ifndef KENSHICOOP_PROCEDURAL_WORLD_STATE_H
#define KENSHICOOP_PROCEDURAL_WORLD_STATE_H

#include "../../netproto/Wire.h"
#include "../../netproto/ContentHash.h"
#include <vector>
#include <cmath>
#include <cfloat>
#include <cstring>
#include <map>
#include <utility>

namespace coop { namespace procedural {
// BED is enabled wherever the native loaded-region registry supplies a complete
// census. Coordinates are not policy; provenance and category remain mandatory.
inline bool managedBedRegion(i32,i32) { return true; }
namespace detail {
inline bool finite(float x) { return x >= -FLT_MAX && x <= FLT_MAX; }
inline bool text(const char* s) { return std::memchr(s, 0, 48) != 0; }
inline bool parent(unsigned flags, unsigned flag, const char* sid) {
    return text(sid) && (((flags & flag) != 0) == (sid[0] != 0));
}
// Quantize into explicit integers, never hash floating representation or padding.
// The bound keeps every conversion inside signed 64-bit range on v100.
inline bool coordinate(float x) { return finite(x) && x >= -9.0e15f && x <= 9.0e15f; }
inline signed __int64 quantize(double x, double scale) {
    double n = x * scale;
    return (signed __int64)(n < 0 ? std::ceil(n - 0.5) : std::floor(n + 0.5));
}
inline bool rotationValid(const ProceduralObject& o) {
    return finite(o.rotationW) && finite(o.rotationX) && finite(o.rotationY) && finite(o.rotationZ) &&
        (o.rotationW != 0 || o.rotationX != 0 || o.rotationY != 0 || o.rotationZ != 0);
}
// Valid nonzero float components cannot overflow/underflow this double norm.
// Canonical order is W,X,Y,Z; select sign AFTER quantizing to handle near pi.
inline void rotation(const ProceduralObject& o, signed __int64 (&q)[4]) {
    const double w = o.rotationW, x = o.rotationX, y = o.rotationY, z = o.rotationZ;
    const double norm = std::sqrt(w*w + x*x + y*y + z*z);
    q[0] = quantize(w/norm,10000); q[1] = quantize(x/norm,10000);
    q[2] = quantize(y/norm,10000); q[3] = quantize(z/norm,10000);
    for (unsigned i = 0; i < 4; ++i) {
        if (!q[i]) continue;
        if (q[i] < 0) for (unsigned j = 0; j < 4; ++j) q[j] = -q[j];
        break;
    }
}
inline signed __int64 angle(float x) {
    const double turn = 6.28318530717958647692;
    double n = std::fmod((double)x, turn); if (n < 0) n += turn;
    signed __int64 q = quantize(n, 10000.0);
    return q >= 62832 ? 0 : q;
}
inline u32 integer(u32 h, u64 n) {
    for (unsigned i = 0; i < 8; ++i) { const u8 byte = (u8)(n & 255); h = fnv1aUpdate(h,&byte,1); n >>= 8; }
    return h;
}
inline u32 string(u32 h, const char* s) {
    for (unsigned i = 0; i < 48; ++i) { h = fnv1aUpdate(h,s+i,1); if (!s[i]) break; }
    return h;
}
inline u32 fields(u32 h, const ProceduralObject& o) {
    h = integer(h,o.category); h = integer(h,o.flags); h = string(h,o.sid);
    h = integer(h,(u64)quantize(o.x,100)); h = integer(h,(u64)quantize(o.y,100)); h = integer(h,(u64)quantize(o.z,100));
    h = integer(h,(u64)angle(o.heading));
    signed __int64 q[4]; rotation(o,q);
    for (unsigned i = 0; i < 4; ++i) h = integer(h,(u64)q[i]);
    h = integer(h,(u64)(signed __int64)o.floor);
    h = integer(h,o.buildingFunction); h = integer(h,o.stateFlags); h = integer(h,(u64)quantize(o.constructionProgress,10000));
    h = string(h,o.ownerSid); h = string(h,o.townSid); h = string(h,o.insideSid);
    h = integer(h,(u64)quantize(o.townX,100)); h = integer(h,(u64)quantize(o.townY,100)); h = integer(h,(u64)quantize(o.townZ,100));
    h = integer(h,(u64)quantize(o.insideX,100)); h = integer(h,(u64)quantize(o.insideY,100)); h = integer(h,(u64)quantize(o.insideZ,100));
    return h;
}
inline bool validDescriptorFields(const ProceduralObject& o) {
    return o.category == PROC_CATEGORY_CAMP_BED && text(o.sid) && o.sid[0] &&
        !(o.flags & ~(PROC_OWNER|PROC_TOWN|PROC_INSIDE|PROC_OUTSIDE)) &&
        !(o.stateFlags & ~(PROC_COMPLETE|PROC_PAUSED|PROC_DISMANTLED|PROC_NEST)) &&
        parent(o.flags,PROC_OWNER,o.ownerSid) && parent(o.flags,PROC_TOWN,o.townSid) &&
        parent(o.flags,PROC_INSIDE,o.insideSid) &&
        coordinate(o.x) && coordinate(o.y) && coordinate(o.z) && finite(o.heading) &&
        rotationValid(o) &&
        coordinate(o.townX) && coordinate(o.townY) && coordinate(o.townZ) &&
        coordinate(o.insideX) && coordinate(o.insideY) && coordinate(o.insideZ) &&
        finite(o.constructionProgress) && o.constructionProgress >= 0;
}
inline bool sameDescriptorFields(const ProceduralObject& a, const ProceduralObject& b) {
    signed __int64 aq[4], bq[4]; rotation(a,aq); rotation(b,bq);
    for (unsigned i = 0; i < 4; ++i) if (aq[i] != bq[i]) return false;
    return a.category == b.category && a.flags == b.flags && std::strcmp(a.sid,b.sid) == 0 &&
        quantize(a.x,100) == quantize(b.x,100) &&
        quantize(a.y,100) == quantize(b.y,100) &&
        quantize(a.z,100) == quantize(b.z,100) && angle(a.heading) == angle(b.heading) &&
        a.floor == b.floor && a.buildingFunction == b.buildingFunction && a.stateFlags == b.stateFlags &&
        quantize(a.constructionProgress,10000) == quantize(b.constructionProgress,10000) &&
        std::strcmp(a.ownerSid,b.ownerSid) == 0 && std::strcmp(a.townSid,b.townSid) == 0 && std::strcmp(a.insideSid,b.insideSid) == 0 &&
        quantize(a.townX,100) == quantize(b.townX,100) &&
        quantize(a.townY,100) == quantize(b.townY,100) &&
        quantize(a.townZ,100) == quantize(b.townZ,100) &&
        quantize(a.insideX,100) == quantize(b.insideX,100) &&
        quantize(a.insideY,100) == quantize(b.insideY,100) &&
        quantize(a.insideZ,100) == quantize(b.insideZ,100);
}
}

inline bool validDescriptor(const ProceduralObject& o) {
    return detail::validDescriptorFields(o) && o.constructionProgress <= 1;
}

inline bool validObject(const ProceduralObject& o) {
    return o.id != 0 && validDescriptor(o);
}

inline bool sameObject(const ProceduralObject& a, const ProceduralObject& b) {
    return validDescriptor(a) && validDescriptor(b) && detail::sameDescriptorFields(a,b);
}
// Mutable construction state changes the snapshot revision, not placement ID.
inline bool samePlacement(const ProceduralObject& a,const ProceduralObject& b) {
    if (!validDescriptor(a) || !validDescriptor(b)) return false;
    ProceduralObject left=a,right=b;
    left.stateFlags=right.stateFlags=0;
    left.constructionProgress=right.constructionProgress=0;
    return detail::sameDescriptorFields(left,right);
}

// Protected saved beds are native state, not managed Camp Bed wire payloads.
// Keep their raw progress (observed as 5) while retaining the same full geometry
// and state comparison. Bound it before the signed 64-bit canonical conversion.
inline bool sameNativeState(const ProceduralObject& a, const ProceduralObject& b) {
    return detail::validDescriptorFields(a) && detail::validDescriptorFields(b) &&
        a.constructionProgress <= 9.0e14f && b.constructionProgress <= 9.0e14f &&
        detail::sameDescriptorFields(a,b);
}

inline u32 snapshotDigest(const std::vector<ProceduralObject>& objects) {
    if (objects.size() > PROCEDURAL_OBJECTS_MAX) return 0;
    unsigned indices[PROCEDURAL_OBJECTS_MAX];
    for (unsigned i = 0; i < objects.size(); ++i) {
        if (!validObject(objects[i])) return 0;
        unsigned j = i;
        while (j && objects[indices[j-1]].id > objects[i].id) { indices[j] = indices[j-1]; --j; }
        indices[j] = i;
    }
    u32 h = detail::integer(fnv1aInit(),(u64)objects.size());
    for (unsigned i = 0; i < objects.size(); ++i) {
        const ProceduralObject& o = objects[indices[i]];
        if (i && objects[indices[i-1]].id == o.id) return 0;
        h = detail::fields(detail::integer(h,o.id),o);
    }
    return h ? h : 1;
}

// A wire ACK/commit cannot outlive the native census that justified it. Native
// enqueue/birth/reset hooks advance the revision before the next sync scan.
class NativeCensusFence {
public:
    NativeCensusFence():revision_(0),complete_(false) {}
    void reset() { revision_=0; complete_=false; }
    void begin(u64 revision) { revision_=revision; complete_=false; }
    void finish(bool complete,u64 revision) { complete_=complete && revision_==revision; }
    bool current(u64 revision) const { return complete_ && revision_==revision; }
private:
    u64 revision_;
    bool complete_;
};

// Native loadItems epochs are local witnesses, never HOST catalog identities.
// Keep the nonce floor through absence; only a new incarnation consumes a nonce.
class LocalRegionScope {
public:
    LocalRegionScope():source_(0),scope_(0),present_(false),exhausted_(false) {}
    bool observe(bool present,u64 source) {
        if (!present) { const bool changed=present_; present_=false; return changed; }
        if (present_ && source_==source) return false;
        source_=source; present_=true;
        if (scope_==~u32(0)) exhausted_=true;
        else if (!exhausted_) ++scope_;
        return true;
    }
    u32 current() const { return present_ && !exhausted_ ? scope_ : 0; }
    u32 floor() const { return scope_; }
private:
    u64 source_;
    u32 scope_;
    bool present_,exhausted_;
};

// Reliable-lane membership barrier, including retained retired nonce floors.
// The commit digest identifies coordinates AND incarnations, not just set size.
class PeerScope {
public:
    PeerScope():world_(0),load_(0),count_(0),committed_(false) {}
    void reset(u64 world,u32 load) {
        world_=world; load_=load; count_=0; committed_=false; regions_.clear();
    }
    void clearMembership() {
        for (Entries::iterator it=regions_.begin();it!=regions_.end();++it) it->second.active=false;
        count_=0; committed_=false;
    }
    bool accept(const ProceduralPacket& p) {
        if (!inScope(p)) return false;
        if (p.operation==PROC_SCOPE_COMMIT) {
            if (p.scopeId || p.epoch || p.regionX || p.regionZ || p.count!=count_ || p.digest!=digest()) return false;
            committed_=true; return true;
        }
        if (!p.scopeId || p.epoch || p.count || p.digest ||
            (p.operation!=PROC_REQUEST && p.operation!=PROC_RETIRE)) return false;
        const std::pair<i32,i32> key(p.regionX,p.regionZ);
        Entries::iterator found=regions_.find(key);
        if (p.operation==PROC_REQUEST) {
            if (found!=regions_.end()) {
                if (p.scopeId<found->second.scope) return false;
                if (p.scopeId==found->second.scope) return found->second.active;
                if (!found->second.active && count_>=256) return false;
                if (!found->second.active) ++count_;
                found->second=Entry(p.scopeId,true);
            } else {
                if (count_>=256) return false;
                regions_.insert(std::make_pair(key,Entry(p.scopeId,true))); ++count_;
            }
        } else {
            if (found==regions_.end() || p.scopeId!=found->second.scope) return false;
            if (!found->second.active) return true;
            found->second.active=false; --count_;
        }
        committed_=false; return true;
    }
    bool matches(const ProceduralPacket& p) const {
        if (!inScope(p) || !p.scopeId) return false;
        Entries::const_iterator found=regions_.find(std::make_pair(p.regionX,p.regionZ));
        return found!=regions_.end() && found->second.active && found->second.scope==p.scopeId;
    }
    u32 digest() const {
        u32 h=detail::integer(fnv1aInit(),count_);
        for (Entries::const_iterator it=regions_.begin();it!=regions_.end();++it) {
            if (!it->second.active) continue;
            h=detail::integer(h,(u64)(signed __int64)it->first.first);
            h=detail::integer(h,(u64)(signed __int64)it->first.second);
            h=detail::integer(h,it->second.scope);
        }
        return h ? h : 1;
    }
    bool committed() const { return committed_; }
private:
    struct Entry {
        u32 scope; bool active;
        Entry(u32 s,bool a):scope(s),active(a) {}
    };
    typedef std::map<std::pair<i32,i32>,Entry> Entries;
    bool inScope(const ProceduralPacket& p) const {
        return world_ && load_ && p.type==PKT_PROCEDURAL && p.worldToken==world_ && p.loadId==load_;
    }
    u64 world_;
    u32 load_,count_;
    bool committed_;
    Entries regions_;
};

class RegionSnapshot {
public:
    RegionSnapshot() { reset(0,0,0,0,0); }
    void reset(u64 world, u32 load, i32 rx, i32 rz, u32 scope) {
        world_ = world; load_ = load; scope_ = scope; rx_ = rx; rz_ = rz; epoch_ = count_ = digest_ = 0;
        begun_ = invalid_ = complete_ = acknowledged_ = false; objects_.clear();
    }
    bool accept(const ProceduralPacket& p) {
        // Unrelated/stale traffic must not corrupt a newer valid assembly.
        if (!world_ || !load_ || !scope_ || p.ownerId || p.type != PKT_PROCEDURAL || p.worldToken != world_ || p.loadId != load_ ||
            p.scopeId != scope_ || p.regionX != rx_ || p.regionZ != rz_ || !p.epoch || p.epoch < epoch_) return false;
        if (p.operation != PROC_BEGIN && p.operation != PROC_ROW && p.operation != PROC_END) return false;
        if (p.operation == PROC_BEGIN && p.epoch > epoch_) {
            epoch_ = p.epoch; count_ = p.count; digest_ = p.digest; objects_.clear();
            begun_ = true; invalid_ = complete_ = acknowledged_ = false;
        }
        if (!begun_ || p.epoch != epoch_) return false;
        if (invalid_) return false;
        if (p.count > PROCEDURAL_OBJECTS_MAX || !p.digest || p.count != count_ || p.digest != digest_) return invalidate();
        if (p.operation == PROC_BEGIN) { objects_.reserve(count_); return true; }
        if (p.operation == PROC_ROW) {
            if (!validObject(p.object)) return invalidate();
            for (unsigned i = 0; i < objects_.size(); ++i) {
                if (objects_[i].id == p.object.id) return sameObject(objects_[i],p.object) ? true : invalidate();
            }
            if (complete_ || objects_.size() >= count_) return invalidate();
            objects_.push_back(p.object); return true;
        }
        // A premature END cannot make partial data ready. A retransmitted END
        // may finish once the missing reliable rows have arrived.
        if (objects_.size() != count_) return false;
        if (snapshotDigest(objects_) != digest_) return invalidate();
        // Reliable queue acceptance is not remote processing. An exact completed
        // END retry asks the coordinator to queue the exact ACK again.
        complete_ = true; acknowledged_ = false; return true;
    }
    bool complete() const { return complete_ && !invalid_; }
    bool acknowledged() const { return acknowledged_ && complete(); }
    void markAcknowledged() { if (complete()) acknowledged_ = true; }
    u32 epoch() const { return epoch_; }
    u32 digest() const { return digest_; }
    u32 count() const { return count_; }
    bool inScope(u64 world,i32 rx,i32 rz) const { return world_==world && rx_==rx && rz_==rz; }
    bool matchesScope(u64 world,u32 load,i32 rx,i32 rz,u32 scope) const {
        return world && load && scope && world_==world && load_==load &&
            rx_==rx && rz_==rz && scope_==scope;
    }
    const std::vector<ProceduralObject>& objects() const { return objects_; }
private:
    bool invalidate() { invalid_ = true; complete_ = acknowledged_ = false; return false; }
    u64 world_; u32 load_,scope_; i32 rx_,rz_; u32 epoch_,count_,digest_;
    bool begun_,invalid_,complete_,acknowledged_;
    std::vector<ProceduralObject> objects_;
};

// Creation consumes a fresh native census, never reconcile's earlier matching
// result. Every co-located neighbour needs positive provenance and its own full
// HOST descriptor slot; only an unused target-equivalent slot permits mutation.
// References plus bounded byte scratch: no heap allocation or descriptor copy.
class CreationColocation {
public:
    CreationColocation(const RegionSnapshot& authority,const ProceduralObject& target)
        :rows_(authority.objects()),target_(target),reason_("authority/incomplete") {
        std::memset(used_,0,sizeof(used_));
        if (!authority.complete() || rows_.size()>PROCEDURAL_OBJECTS_MAX) return;
        reason_="authority/target_missing";
        for (unsigned i=0;i<rows_.size();++i)
            if (rows_[i].id==target_.id && sameObject(rows_[i],target_)) { reason_=0; break; }
    }
    bool observe(const ProceduralObject& existing,bool traced) {
        if (reason_) return false;
        // Position only selects neighbours; SID/floor/rotation/state/parents
        // still require a full authority match. Canonical equivalence can
        // straddle the raw 5mm boundary and must also consume a slot.
        const bool colocated=sameObject(existing,target_) ||
            (std::fabs(existing.x-target_.x)<=0.005f &&
             std::fabs(existing.y-target_.y)<=0.005f && std::fabs(existing.z-target_.z)<=0.005f);
        if (!colocated) return true;
        if (!traced) { reason_="placement/untraced_neighbor"; return false; }
        for (unsigned i=0;i<rows_.size();++i)
            if (!used_[i] && sameObject(existing,rows_[i])) { used_[i]=1; return true; }
        reason_="placement/conflicting_or_excess_neighbor"; return false;
    }
    bool canCreate() const {
        if (reason_) return false;
        for (unsigned i=0;i<rows_.size();++i)
            if (!used_[i] && sameObject(rows_[i],target_)) return true;
        return false;
    }
    const char* rejection() const { return reason_?reason_:"placement/target_multiplicity_satisfied"; }
private:
    const std::vector<ProceduralObject>& rows_;
    const ProceduralObject& target_;
    unsigned char used_[PROCEDURAL_OBJECTS_MAX];
    const char* reason_;
};

} }
#endif

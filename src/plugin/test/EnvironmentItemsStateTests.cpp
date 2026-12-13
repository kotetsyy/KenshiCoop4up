#include "../core/EnvironmentItemsState.h"
#include <cassert>
#include <cstring>
#include <limits>
#include <cstdio>
using namespace coop;
static EnvironmentItemObject row(u64 id,const char* sid,float x) {
    EnvironmentItemObject o;memset(&o,0,sizeof(o));o.id=id;
    strcpy(o.item.stringID,sid);o.item.itemType=4;o.item.quantity=1;o.item.quality=10000;o.item.level=255;
    o.x=x;o.rotationW=1;o.condition=100;o.flags=ENV_VISIBLE|ENV_FIXED;return o;
}
static EnvironmentItemPacket packet(u8 op,u32 epoch,const environment::Objects& rows) {
    EnvironmentItemPacket p;memset(&p,0,sizeof(p));p.operation=op;p.worldToken=42;p.loadId=7;p.scopeId=3;
    p.regionX=22;p.regionZ=32;p.epoch=epoch;p.count=(u32)rows.size();p.digest=environment::digest(rows);return p;
}
struct NativeOwnerProof {
    bool live;
    bool operator()(const EnvironmentAnchor& a) const {
        return live && a.actorOwner==0 && a.actorKey[4]==17 &&
            !strcmp(a.instance,"shopkeeper-save-uid");
    }
};
static environment::NativeNestOrigin nestBirth(u8 kind=environment::NATIVE_NEST_FRESH) {
    static int object,recipe;
    environment::NativeNestOrigin birth;
    birth.generation=7;birth.occurrence=1;birth.kind=kind;
    birth.hand[0]=85;birth.hand[1]=11;birth.hand[2]=12;
    birth.hand[3]=13;birth.hand[4]=14;
    birth.object=&object;birth.recipe=&recipe;
    strcpy(birth.recipeSid,"native-nest-recipe");
    strcpy(birth.source,"native-zone-source");
    strcpy(birth.sourceKey,"native-source-list");
    if (kind==environment::NATIVE_NEST_SAVED) {
        birth.inputHand[0]=85;birth.inputHand[1]=21;birth.inputHand[2]=22;
        birth.inputHand[3]=23;birth.inputHand[4]=24;
        strcpy(birth.sourceKey,"native-saved-collection");
        strcpy(birth.instance,"native-saved-instance");
        strcpy(birth.state,"native-saved-state");
    }
    return birth;
}
static bool queuedNestBindingCurrent(const environment::NativeNestOrigins& origins,
        const environment::NativeNestBinding& queued) {
    environment::NativeNestOrigin current;
    return origins.read(queued.generation,queued.hand,queued.object,queued.recipe,&current) &&
        environment::sameNativeNestBinding(queued,current);
}
static environment::NativeNestChildOrigin nestChildBirth() {
    static int object,recipe,parentObject,parentRecipe;
    environment::NativeNestChildOrigin birth;
    birth.generation=19;birth.hand[1]=31;birth.hand[4]=32;
    birth.object=&object;birth.recipe=&recipe;
    birth.parent.token=41;birth.parent.occurrence=42;birth.parent.generation=7;
    birth.parent.hand[0]=85;birth.parent.hand[1]=43;
    birth.parent.object=&parentObject;birth.parent.recipe=&parentRecipe;
    birth.parent.kind=environment::NATIVE_NEST_FRESH;
    return birth;
}
static void assertNoNestParent(const environment::NativeNestBinding& parent) {
    assert(!parent.token && !parent.occurrence && !parent.generation &&
        !parent.object && !parent.recipe && !parent.kind);
    for (unsigned i=0;i<5;++i) assert(!parent.hand[i]);
}
static void nativeNestChildrenRequireExactBirthAndClearFailedReads() {
    environment::NativeNestChildOrigins origins;
    environment::NativeNestChildOrigin birth=nestChildBirth();
    environment::NativeNestBinding parent=birth.parent;
    assert(!origins.observe(birth));
    origins.reset(19);
    assert(!origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
    assertNoNestParent(parent);
    assert(origins.observe(birth));
    assert(origins.observe(birth));
    assert(origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
    assert(parent.token==41 && parent.occurrence==42 && parent.generation==7 &&
        parent.hand[0]==85 && parent.hand[1]==43 && parent.object==birth.parent.object &&
        parent.recipe==birth.parent.recipe && parent.kind==environment::NATIVE_NEST_FRESH);
    static int other;
    for (unsigned field=0;field<12;++field) {
        environment::NativeNestChildOrigin query=birth;
        const u32* hand=query.hand;
        switch (field) {
        case 0: query.generation=0;break;
        case 1: query.generation=18;break;
        case 2: hand=0;break;
        case 3: query.object=0;break;
        case 4: query.object=&other;break;
        case 5: query.recipe=0;break;
        case 6: query.recipe=&other;break;
        default: ++query.hand[field-7];break;
        }
        parent=birth.parent;
        assert(!origins.read(query.generation,hand,query.object,query.recipe,&parent));
        assertNoNestParent(parent);
    }
    assert(!origins.read(19,birth.hand,birth.object,birth.recipe,0));
    origins.invalidate(0);
    assert(origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
    origins.invalidate(birth.object);
    origins.invalidate(birth.object);
    assert(!origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
    assertNoNestParent(parent);
}
static void nativeNestChildrenRejectMalformedWithoutPoisoning() {
    for (unsigned field=0;field<14;++field) {
        environment::NativeNestChildOrigins origins;origins.reset(19);
        environment::NativeNestChildOrigin birth=nestChildBirth(),bad=birth;
        environment::NativeNestBinding parent;
        assert(origins.observe(birth));
        switch (field) {
        case 0: bad.generation=0;break;
        case 1: bad.generation=18;break;
        case 2: bad.hand[0]=4;break;
        case 3: bad.object=0;break;
        case 4: bad.recipe=0;break;
        case 5: bad.parent.token=0;break;
        case 6: bad.parent.occurrence=0;break;
        case 7: bad.parent.generation=0;break;
        case 8: bad.parent.hand[0]=0;break;
        case 9: bad.parent.object=0;break;
        case 10: bad.parent.recipe=0;break;
        case 11: bad.parent.kind=0;break;
        case 12: bad.parent.kind=3;break;
        case 13: bad.generation=20;++bad.parent.token;break;
        }
        assert(!origins.observe(bad));
        assert(origins.observe(birth));
        assert(origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
        assert(parent.token==41 && parent.generation==7);
    }
}
static void nativeNestChildrenConflictsRequireLifetimeInvalidation() {
    static int otherRecipe,otherParentObject,otherParentRecipe;
    for (unsigned field=0;field<15;++field) {
        environment::NativeNestChildOrigins origins;origins.reset(19);
        environment::NativeNestChildOrigin birth=nestChildBirth(),changed=birth;
        environment::NativeNestBinding parent=birth.parent;
        assert(origins.observe(birth));
        switch (field) {
        case 0: changed.recipe=&otherRecipe;break;
        case 1: ++changed.parent.token;break;
        case 2: ++changed.parent.occurrence;break;
        case 3: ++changed.parent.generation;break;
        case 4: changed.parent.object=&otherParentObject;break;
        case 5: changed.parent.recipe=&otherParentRecipe;break;
        case 6: changed.parent.kind=environment::NATIVE_NEST_SAVED;break;
        default:
            if (field<11) ++changed.hand[field-6];
            else ++changed.parent.hand[field-10];
            break;
        }
        assert(!origins.observe(changed));
        assert(!origins.observe(birth));
        assert(!origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
        assertNoNestParent(parent);
        assert(!origins.read(19,changed.hand,changed.object,changed.recipe,&parent));
        origins.invalidate(birth.object);
        assert(origins.observe(changed));
        assert(origins.read(19,changed.hand,changed.object,changed.recipe,&parent));
        assert(parent.token==changed.parent.token && parent.recipe==changed.parent.recipe);
    }
}
static void nativeNestChildrenResetAndZeroHandsFenceReuse() {
    environment::NativeNestChildOrigins origins;origins.reset(19);
    environment::NativeNestChildOrigin birth=nestChildBirth();
    std::memset(birth.hand,0,sizeof(birth.hand));
    std::memset(birth.parent.hand+1,0,sizeof(birth.parent.hand)-sizeof(u32));
    environment::NativeNestBinding parent;
    assert(origins.observe(birth));
    assert(origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
    assert(parent.token==41 && parent.hand[0]==85 && !parent.hand[4]);
    origins.invalidate(birth.object);
    assert(!origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
    ++birth.parent.token; // same child address, recipe and all five hand words
    assert(origins.observe(birth));
    assert(origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
    assert(parent.token==42);
    origins.reset(19);
    assert(!origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
    assert(origins.observe(birth));
    origins.reset(20);
    assert(!origins.observe(birth));
    assert(!origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
    birth.generation=20;
    assert(origins.observe(birth));
    assert(origins.read(20,birth.hand,birth.object,birth.recipe,&parent));
    assert(parent.generation==7); // native and procedural generations are distinct
    origins.reset(0);birth.generation=0;
    assert(!origins.observe(birth));
}
static void nativeNestChildrenCapacityPreservesExistingAncestry() {
    static int objects[65537];
    environment::NativeNestChildOrigins origins;origins.reset(19);
    environment::NativeNestChildOrigin birth=nestChildBirth();
    environment::NativeNestBinding parent;
    for (unsigned i=0;i<65536;++i) {
        birth.object=&objects[i];birth.hand[4]=i;
        assert(origins.observe(birth));
    }
    birth.object=&objects[65536];birth.hand[4]=65536;
    assert(!origins.observe(birth));
    assert(!origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
    for (unsigned i=0;i<65536;++i) {
        birth.object=&objects[i];birth.hand[4]=i;
        assert(origins.observe(birth));
        assert(origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
        assert(parent.token==41);
    }
    origins.invalidate(&objects[0]);
    birth.object=&objects[65536];birth.hand[4]=65536;
    assert(origins.observe(birth));
    assert(origins.read(19,birth.hand,birth.object,birth.recipe,&parent));
}
static void nativeNestBindingsRequireExactCompactStamp() {
    static int otherObject,otherRecipe;
    for (u8 kind=environment::NATIVE_NEST_SAVED;kind<=environment::NATIVE_NEST_FRESH;++kind) {
        environment::NativeNestOrigins origins;origins.reset(7);
        environment::NativeNestOrigin birth=nestBirth(kind),current;
        birth.hand[3]=birth.hand[4]=0;
        assert(origins.observe(birth));
        assert(origins.read(7,birth.hand,birth.object,birth.recipe,&current));
        environment::NativeNestBinding queued={};
        assert(!environment::sameNativeNestBinding(queued,current));
        assert(environment::makeNativeNestBinding(current,&queued));
        assert(queued.token==current.token && queued.occurrence==1 && queued.generation==7);
        assert(queued.hand[0]==85 && queued.hand[1]==11 && queued.hand[2]==12 &&
            !queued.hand[3] && !queued.hand[4]);
        assert(queued.object==birth.object && queued.recipe==birth.recipe && queued.kind==kind);
        assert(queuedNestBindingCurrent(origins,queued));
        for (unsigned field=0;field<11;++field) {
            environment::NativeNestOrigin changed=current;
            environment::NativeNestBinding changedBinding=queued;
            switch (field) {
            case 0: ++changed.token;++changedBinding.token;break;
            case 1: ++changed.occurrence;++changedBinding.occurrence;break;
            case 2: ++changed.generation;++changedBinding.generation;break;
            case 3: changed.object=&otherObject;changedBinding.object=&otherObject;break;
            case 4: changed.recipe=&otherRecipe;changedBinding.recipe=&otherRecipe;break;
            case 5:
                changed.kind=changedBinding.kind=kind==environment::NATIVE_NEST_SAVED?
                    environment::NATIVE_NEST_FRESH:environment::NATIVE_NEST_SAVED;break;
            default: ++changed.hand[field-6];++changedBinding.hand[field-6];break;
            }
            assert(!environment::sameNativeNestBinding(queued,changed));
            assert(!environment::sameNativeNestBinding(changedBinding,current));
        }
    }
}
static void nativeNestBindingsRejectUnknownAndMalformedStamps() {
    environment::NativeNestOrigins origins;origins.reset(7);
    environment::NativeNestOrigin birth=nestBirth(),current;
    assert(origins.observe(birth));
    assert(origins.read(7,birth.hand,birth.object,birth.recipe,&current));
    environment::NativeNestBinding valid;
    assert(environment::makeNativeNestBinding(current,&valid));
    assert(!environment::makeNativeNestBinding(current,0));
    for (unsigned field=0;field<9;++field) {
        environment::NativeNestOrigin malformed=current;
        environment::NativeNestBinding matching=valid,cleared=valid;
        switch (field) {
        case 0: malformed=environment::NativeNestOrigin();matching=environment::NativeNestBinding();break;
        case 1: malformed.token=matching.token=0;break;
        case 2: malformed.occurrence=matching.occurrence=0;break;
        case 3: malformed.generation=matching.generation=0;break;
        case 4: malformed.hand[0]=matching.hand[0]=4;break;
        case 5: malformed.object=matching.object=0;break;
        case 6: malformed.recipe=matching.recipe=0;break;
        case 7: malformed.kind=matching.kind=0;break;
        case 8: malformed.kind=matching.kind=3;break;
        }
        assert(!environment::sameNativeNestBinding(matching,malformed));
        assert(!environment::sameNativeNestBinding(valid,malformed));
        assert(!environment::sameNativeNestBinding(matching,current));
        assert(!environment::makeNativeNestBinding(malformed,&cleared));
        assert(!cleared.token && !cleared.occurrence && !cleared.generation &&
            !cleared.object && !cleared.recipe && !cleared.kind);
        for (unsigned word=0;word<5;++word) assert(!cleared.hand[word]);
    }
}
static void nativeNestDeferredBindingCannotAliasReusedBirth() {
    for (u8 kind=environment::NATIVE_NEST_SAVED;kind<=environment::NATIVE_NEST_FRESH;++kind) {
        environment::NativeNestOrigins origins;origins.reset(7);
        environment::NativeNestOrigin birth=nestBirth(kind),current;
        environment::NativeNestBinding queued,replacement,resetBinding;
        assert(origins.observe(birth,&current));
        assert(environment::makeNativeNestBinding(current,&queued));
        assert(queuedNestBindingCurrent(origins,queued));
        assert(origins.retire(7,birth.hand,birth.object,birth.recipe));
        assert(!queuedNestBindingCurrent(origins,queued));
        assert(origins.observe(birth,&current)); // identical pointers, full hand and occurrence
        assert(!environment::sameNativeNestBinding(queued,current));
        assert(!queuedNestBindingCurrent(origins,queued));
        assert(environment::makeNativeNestBinding(current,&replacement));
        assert(queuedNestBindingCurrent(origins,replacement));
        origins.reset(7);
        assert(!queuedNestBindingCurrent(origins,replacement));
        assert(origins.observe(birth,&current));
        assert(!queuedNestBindingCurrent(origins,queued));
        assert(!queuedNestBindingCurrent(origins,replacement));
        assert(environment::makeNativeNestBinding(current,&resetBinding));
        assert(queuedNestBindingCurrent(origins,resetBinding));
        origins.reset(8);
        assert(!queuedNestBindingCurrent(origins,resetBinding));
        assert(!origins.observe(birth));
        birth.generation=8;
        assert(origins.observe(birth,&current));
        assert(!environment::sameNativeNestBinding(resetBinding,current));
        assert(!queuedNestBindingCurrent(origins,queued));
        assert(!queuedNestBindingCurrent(origins,replacement));
        assert(!queuedNestBindingCurrent(origins,resetBinding));
        assert(environment::makeNativeNestBinding(current,&replacement));
        assert(queuedNestBindingCurrent(origins,replacement));
    }
}
static void nativeNestQueuedBindingFailsClosedOnValidConflict() {
    environment::NativeNestOrigins origins;origins.reset(7);
    environment::NativeNestOrigin birth=nestBirth(),current,conflict=birth;
    environment::NativeNestBinding queued,replacement;
    assert(origins.observe(birth,&current));
    assert(environment::makeNativeNestBinding(current,&queued));
    conflict.sourceKey[0]='X'; // valid different birth, but identical compact native identity
    assert(!origins.observe(conflict));
    assert(!queuedNestBindingCurrent(origins,queued));
    assert(!origins.observe(birth));
    assert(!origins.read(7,birth.hand,birth.object,birth.recipe,&current));
    assert(origins.retire(7,birth.hand,birth.object,birth.recipe));
    assert(origins.observe(conflict,&current));
    assert(!environment::sameNativeNestBinding(queued,current));
    assert(!queuedNestBindingCurrent(origins,queued));
    assert(environment::makeNativeNestBinding(current,&replacement));
    assert(queuedNestBindingCurrent(origins,replacement));
}
static void nativeNestQueuedBindingSurvivesUnrelatedObservations() {
    environment::NativeNestOrigins origins;origins.reset(7);
    environment::NativeNestOrigin birth=nestBirth(),current,unrelated=birth;
    environment::NativeNestBinding queued;
    assert(origins.observe(birth,&current));
    assert(environment::makeNativeNestBinding(current,&queued));
    for (unsigned word=1;word<5;++word) {
        unrelated=birth;++unrelated.hand[word];
        assert(origins.observe(unrelated));
        assert(queuedNestBindingCurrent(origins,queued));
        environment::NativeNestOrigin conflict=unrelated;conflict.source[0]='X';
        assert(!origins.observe(conflict));
        assert(queuedNestBindingCurrent(origins,queued));
        assert(origins.retire(7,unrelated.hand,unrelated.object,unrelated.recipe));
        assert(queuedNestBindingCurrent(origins,queued));
    }
    environment::NativeNestOrigin stale=birth;stale.generation=6;stale.source[0]='X';
    assert(!origins.observe(stale));
    assert(queuedNestBindingCurrent(origins,queued));
    assert(origins.observe(birth,&current));
    assert(environment::sameNativeNestBinding(queued,current));
}
static void nativeNestOriginsRequireBirthAndExactIncarnation() {
    environment::NativeNestOrigins origins;
    environment::NativeNestOrigin birth=nestBirth(),first,again;
    assert(!origins.observe(birth)); // a caller cannot establish the current scope
    origins.reset(7);
    assert(!origins.read(7,birth.hand,birth.object,birth.recipe,&first));
    assert(origins.observe(birth,&first));
    assert(first.token && first.generation==7 && first.occurrence==1);
    assert(first.kind==environment::NATIVE_NEST_FRESH);
    assert(!strcmp(first.sourceKey,"native-source-list") && !first.inputHand[0]);
    assert(origins.observe(birth,&again) && again.token==first.token);
    assert(origins.read(7,birth.hand,birth.object,birth.recipe,&again));
    assert(again.token==first.token && again.object==birth.object && again.recipe==birth.recipe);
    static int otherObject,otherRecipe;
    assert(!origins.read(7,birth.hand,&otherObject,birth.recipe,&again));
    assert(!origins.read(7,birth.hand,birth.object,&otherRecipe,&again));
    assert(!origins.read(7,0,birth.object,birth.recipe,&again));
    assert(!origins.read(7,birth.hand,0,birth.recipe,&again));
    assert(!origins.read(7,birth.hand,birth.object,0,&again));
    assert(!origins.read(7,birth.hand,birth.object,birth.recipe,0));
    for (unsigned word=1;word<5;++word) {
        environment::NativeNestOrigin separate=birth;
        ++separate.hand[word];
        assert(!origins.read(7,separate.hand,birth.object,birth.recipe,&again));
        assert(origins.observe(separate,&again) && again.token!=first.token);
        assert(origins.read(7,birth.hand,birth.object,birth.recipe,&again) && again.token==first.token);
    }
}
static void nativeNestOriginsResetAndRetirementFenceReuse() {
    environment::NativeNestOrigins origins;origins.reset(7);
    environment::NativeNestOrigin birth=nestBirth(),first,next;
    assert(origins.observe(birth,&first));
    static int otherObject,otherRecipe;
    assert(!origins.retire(7,birth.hand,&otherObject,birth.recipe));
    assert(!origins.retire(7,birth.hand,birth.object,&otherRecipe));
    assert(!origins.retire(7,0,birth.object,birth.recipe));
    assert(origins.read(7,birth.hand,birth.object,birth.recipe,&next) && next.token==first.token);
    assert(origins.retire(7,birth.hand,birth.object,birth.recipe));
    assert(!origins.retire(7,birth.hand,birth.object,birth.recipe));
    assert(!origins.read(7,birth.hand,birth.object,birth.recipe,&next));
    assert(origins.observe(birth,&next) && next.token>first.token); // pointer + UID ABA
    first=next;
    origins.reset(7); // even an explicit same-generation reset revokes old certificates
    assert(!origins.read(7,birth.hand,birth.object,birth.recipe,&next));
    assert(origins.observe(birth,&next) && next.token>first.token);
    first=next;
    origins.reset(8);
    assert(!origins.observe(birth)); // stale facts neither reset scope nor poison it
    assert(!origins.read(7,birth.hand,birth.object,birth.recipe,&next));
    birth.generation=8;
    assert(origins.observe(birth,&next) && next.token>first.token);
    first=next;
    environment::NativeNestOrigin stale=birth;stale.generation=7;stale.object=&otherObject;
    assert(!origins.observe(stale));
    assert(!origins.retire(7,birth.hand,birth.object,birth.recipe));
    assert(!origins.read(7,birth.hand,birth.object,birth.recipe,&next));
    assert(origins.read(8,birth.hand,birth.object,birth.recipe,&next) && next.token==first.token);
    origins.reset(0);
    assert(!origins.observe(birth));
    assert(!origins.read(8,birth.hand,birth.object,birth.recipe,&next));
    origins.reset(8);
    assert(origins.observe(birth,&next) && next.token>first.token);
}
static void nativeNestOriginsConflictsPoisonUntilExactRetirement() {
    static int otherObject,otherRecipe;
    for (unsigned field=0;field<12;++field) {
        environment::NativeNestOrigins origins;origins.reset(7);
        environment::NativeNestOrigin birth=nestBirth(environment::NATIVE_NEST_SAVED),first,next;
        assert(origins.observe(birth,&first));
        environment::NativeNestOrigin conflict=birth;
        switch (field) {
        case 0: conflict.object=&otherObject;break;
        case 1: conflict.recipe=&otherRecipe;break;
        case 2: ++conflict.occurrence;break;
        case 3: conflict.recipeSid[0]='X';break;
        case 4: conflict.source[0]='X';break;
        case 5: conflict.sourceKey[0]='X';break;
        case 6: conflict.instance[0]='X';break;
        case 7: conflict.state[0]='X';break;
        case 8: ++conflict.inputHand[1];break;
        case 9: ++conflict.inputHand[3];break;
        case 10: conflict.source[sizeof(conflict.source)-1]='X';break;
        case 11:
            conflict.kind=environment::NATIVE_NEST_FRESH;
            memset(conflict.inputHand,0,sizeof(conflict.inputHand));
            memset(conflict.instance,0,sizeof(conflict.instance));
            memset(conflict.state,0,sizeof(conflict.state));break;
        }
        assert(!origins.observe(conflict));
        assert(!origins.observe(birth));
        assert(!origins.read(7,birth.hand,birth.object,birth.recipe,&next));
        assert(!origins.read(7,conflict.hand,conflict.object,conflict.recipe,&next));
        if (field<2) assert(!origins.retire(7,conflict.hand,conflict.object,conflict.recipe));
        assert(origins.retire(7,birth.hand,birth.object,birth.recipe));
        assert(origins.observe(conflict,&next) && next.token>first.token);
    }
}
static void nativeNestOriginsRejectMalformedFactsWithoutPoisoning() {
    for (unsigned field=0;field<22;++field) {
        environment::NativeNestOrigins origins;origins.reset(7);
        environment::NativeNestOrigin birth=nestBirth(),first,next,invalid=birth;
        assert(origins.observe(birth,&first));
        environment::NativeNestBinding queued;
        assert(environment::makeNativeNestBinding(first,&queued));
        switch (field) {
        case 0: invalid.token=1;break;
        case 1: invalid.occurrence=0;break;
        case 2: invalid.generation=0;break;
        case 3: invalid.hand[0]=4;break;
        case 4: invalid.object=0;break;
        case 5: invalid.recipe=0;break;
        case 6: invalid.kind=0;break;
        case 7: invalid.kind=3;break;
        case 8: invalid.recipeSid[0]=0;break;
        case 9: memset(invalid.recipeSid,'x',sizeof(invalid.recipeSid));break;
        case 10: invalid.source[0]=0;break;
        case 11: memset(invalid.source,'x',sizeof(invalid.source));break;
        case 12: invalid.sourceKey[0]=0;break;
        case 13: memset(invalid.sourceKey,'x',sizeof(invalid.sourceKey));break;
        case 14: invalid.inputHand[4]=1;break;
        case 15: strcpy(invalid.instance,"unattested-instance");break;
        case 16: strcpy(invalid.state,"unattested-state");break;
        default:
            invalid=nestBirth(environment::NATIVE_NEST_SAVED);
            switch (field) {
            case 17: invalid.inputHand[0]=4;break;
            case 18: invalid.instance[0]=0;break;
            case 19: invalid.state[0]=0;break;
            case 20: memset(invalid.instance,'x',sizeof(invalid.instance));break;
            case 21: memset(invalid.state,'x',sizeof(invalid.state));break;
            }
        }
        assert(!origins.observe(invalid));
        assert(origins.read(7,birth.hand,birth.object,birth.recipe,&next) && next.token==first.token);
        assert(origins.observe(birth,&next) && next.token==first.token);
        assert(queuedNestBindingCurrent(origins,queued));
        assert(origins.retire(7,birth.hand,birth.object,birth.recipe));
        assert(!origins.observe(invalid));
        assert(!origins.read(7,birth.hand,birth.object,birth.recipe,&next));
    }
}
static void nativeNestOriginsAcceptNativeZeroIndexAndSerial() {
    environment::NativeNestOrigins origins;origins.reset(7);
    environment::NativeNestOrigin birth=nestBirth(environment::NATIVE_NEST_SAVED),saved,fresh;
    birth.hand[3]=birth.hand[4]=birth.inputHand[3]=birth.inputHand[4]=0;
    assert(origins.observe(birth,&saved));
    assert(saved.kind==environment::NATIVE_NEST_SAVED && saved.inputHand[0]==85);
    assert(!saved.hand[3] && !saved.hand[4] && !saved.inputHand[3] && !saved.inputHand[4]);
    assert(!strcmp(saved.sourceKey,"native-saved-collection") &&
        !strcmp(saved.instance,"native-saved-instance") && !strcmp(saved.state,"native-saved-state"));
    assert(origins.retire(7,birth.hand,birth.object,birth.recipe));
    birth=nestBirth();birth.hand[3]=birth.hand[4]=0;
    assert(origins.observe(birth,&fresh) && fresh.token>saved.token);
}
static void nativeNestOriginsBoundDeniesOnlyNewLiveBindings() {
    environment::NativeNestOrigins origins;origins.reset(7);
    environment::NativeNestOrigin birth=nestBirth(),first,last,overflow;
    for (u32 i=0;i<65536;++i) {
        birth.hand[3]=i;
        assert(origins.observe(birth,&last));
        if (!i) first=last;
    }
    birth.hand[3]=65536;
    assert(!origins.observe(birth,&overflow));
    assert(!origins.read(7,birth.hand,birth.object,birth.recipe,&overflow));
    birth.hand[3]=0;
    assert(origins.observe(birth,&overflow) && overflow.token==first.token);
    assert(origins.read(7,birth.hand,birth.object,birth.recipe,&overflow) && overflow.token==first.token);
    assert(origins.retire(7,birth.hand,birth.object,birth.recipe));
    birth.hand[3]=65536;
    assert(origins.observe(birth,&overflow) && overflow.token>last.token);
    assert(origins.read(7,last.hand,last.object,last.recipe,&overflow) && overflow.token==last.token);
}
static void savedNpcCatalogOwnerHandoff() {
    EnvironmentItemObject item=row(12,"cup",0);
    EnvironmentAnchor& a=item.properOwner;
    a.present=1;a.type=1;
    strcpy(a.sid,"1187-gamedata.base");strcpy(a.instance,"17:40551-rebirth.mod:14:Trade Ninjas_0:0");
    const u32 local[]={1,8,3252197376u,1,2590331904u};
    memcpy(a.actorKey,local,sizeof(local));
    environment::Objects before,after;before[item.id]=item;
    a.actorOwner=1;after[item.id]=item;
    assert(environment::digest(before)!=environment::digest(after));
    assert(environment::savedNpcCatalogOwner(1,local,a.actorKey,true,true)==1);
    assert(environment::savedNpcCatalogOwner(1,local,a.actorKey,false,false)==1);
    ++a.actorKey[4];assert(environment::savedNpcCatalogOwner(1,local,a.actorKey,false,true)==1);
    --a.actorKey[4];
    a.actorOwner=environment::savedNpcCatalogOwner(a.actorOwner,local,a.actorKey,false,true);
    after[item.id]=item;
    assert(environment::digest(before)==environment::digest(after));
}
static void actorBindingPassCannotBorrowAnotherIdentityOrTick() {
    EnvironmentItemObject object=row(1,"cup",0);
    EnvironmentAnchor& owner=object.properOwner;
    owner.present=1;owner.type=1;
    strcpy(owner.sid,"native-trader");strcpy(owner.instance,"shopkeeper-save-uid");
    owner.actorKey[0]=1;owner.actorKey[3]=12;owner.actorKey[4]=17;
    std::vector<const EnvironmentAnchor*> proved;
    NativeOwnerProof proof={true};
    assert(environment::bindCharacterActors(object,proved,proof));
    EnvironmentItemObject other=object;other.id=2;other.x=3;
    assert(environment::bindCharacterActors(other,proved,proof));
    other.properOwner.actorKey[4]=18;
    assert(!environment::bindCharacterActors(other,proved,proof)); // another incarnation
    other=object;other.properOwner.actorOwner=1;
    assert(!environment::bindCharacterActors(other,proved,proof)); // player/stream alias
    other=object;strcpy(other.properOwner.instance,"another-save-uid");
    assert(!environment::bindCharacterActors(other,proved,proof));
    other=object;other.item.quantity=0;
    assert(!environment::bindCharacterActors(other,proved,proof)); // per-item validity
    other=object;other.properOwner.instance[0]=0;
    assert(!environment::bindCharacterActors(other,proved,proof));
    proved.clear();proof.live=false; // a new pass must re-prove native liveness
    assert(!environment::bindCharacterActors(object,proved,proof));
    proof.live=true;
    assert(environment::bindCharacterActors(object,proved,proof)); // failed proof was not retained
}
static void nativeCensusReadiness() {
    procedural::NativeCensusFence census;
    assert(!environment::reconciledCensusCurrent(true,true,census,10));
    census.begin(10); // capture has started, but has not proved a complete set
    assert(!environment::reconciledCensusCurrent(true,true,census,10));
    census.finish(true,10);
    assert(environment::reconciledCensusCurrent(true,true,census,10));
    assert(!environment::reconciledCensusCurrent(false,true,census,10));
    assert(!environment::reconciledCensusCurrent(true,false,census,10));

    // A birth/enqueue/exclusion/removal after capture cannot be blessed by
    // finishing reconciliation against the newer journal revision.
    census.begin(10);census.finish(true,10); // capture returned a complete certificate
    census.finish(true,11); // reconciliation cannot refresh that old certificate
    assert(!environment::reconciledCensusCurrent(true,true,census,11));
    census.begin(11);census.finish(true,11);
    assert(environment::reconciledCensusCurrent(true,true,census,11));
    const procedural::NativeCensusFence published=census; // native interaction keeps the same proof
    assert(published.current(11));
    // The cached ready bit and a previously complete census cannot outlive
    // another native mutation, even before the next coordinator update.
    assert(!environment::reconciledCensusCurrent(true,true,census,12));
    assert(!published.current(12)); // copying a certificate cannot turn it into a cached permission bit

    census.begin(12);census.finish(false,12); // partial/failed native census
    assert(!environment::reconciledCensusCurrent(true,true,census,12));
    census.begin(12);census.finish(true,12);
    assert(environment::reconciledCensusCurrent(true,true,census,12));
    census.begin(12); // a new failed capture must revoke the previous proof
    assert(!environment::reconciledCensusCurrent(true,true,census,12));
    census.reset();
    assert(!environment::reconciledCensusCurrent(true,true,census,12));
    assert(!environment::reconciledCensusCurrent(true,true,census,0));
    census.begin(13);census.finish(true,13);
    assert(environment::reconciledCensusCurrent(true,true,census,13));

    environment::Objects empty;
    environment::Snapshot transferred;transferred.reset(42,7,22,32,3);
    EnvironmentItemPacket p=packet(ENV_BEGIN,1,empty);assert(transferred.accept(p));
    p.operation=ENV_END;assert(transferred.accept(p));assert(transferred.complete());
    census.reset();
    assert(!environment::reconciledCensusCurrent(transferred.complete(),true,census,13));
}
static void sourcePublicationRevokesEmptySnapshotNativeReadiness() {
    environment::Objects empty;
    environment::Snapshot snapshot;snapshot.reset(42,7,22,32,3);
    EnvironmentItemPacket p=packet(ENV_BEGIN,1,empty);assert(snapshot.accept(p));
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());
    procedural::NativeCensusFence census;
    u64 revision=environment::sourceRevision(0,4,6);
    census.begin(revision);census.finish(true,revision);
    assert(environment::reconciledCensusCurrent(snapshot.complete(),true,census,revision));

    const u64 publications[][3]={
        {0,4,7}, // group-only publication, without a native item journal entry
        {0,4,8}, // another group publication may still contain no occupied slots
        {1,4,8}, // actual native journal mutation
        {1,5,8}  // loaded-source publication
    };
    for (unsigned i=0;i<sizeof(publications)/sizeof(publications[0]);++i) {
        revision=environment::sourceRevision(publications[i][0],publications[i][1],publications[i][2]);
        // The unchanged, complete empty transfer cannot authorize old physical proof.
        assert(!environment::reconciledCensusCurrent(snapshot.complete(),true,census,revision));
        census.finish(true,revision); // reconciliation alone is not native recapture
        assert(!environment::reconciledCensusCurrent(snapshot.complete(),true,census,revision));
        census.begin(revision);
        assert(!environment::reconciledCensusCurrent(snapshot.complete(),true,census,revision));
        census.finish(false,revision);
        assert(!environment::reconciledCensusCurrent(snapshot.complete(),true,census,revision));
        census.begin(revision);census.finish(true,revision);
        assert(environment::reconciledCensusCurrent(snapshot.complete(),true,census,revision));
    }
}
static void unavailableSourceRevisionCannotAuthorizeNativeReadiness() {
    environment::Objects empty;
    environment::Snapshot snapshot;snapshot.reset(42,7,22,32,3);
    EnvironmentItemPacket p=packet(ENV_BEGIN,1,empty);assert(snapshot.accept(p));
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());
    const u64 max=std::numeric_limits<u64>::max();
    const u64 unavailable[][3]={
        {0,0,1}, // absent loaded source
        {0,1,0}, // absent group source
        {max,1,1}, // overflow while adding the loaded source
        {max-1,1,1}, // overflow only when adding the group source
        {max-2,1,3} // overflow must not wrap to a usable nonzero revision
    };
    for (unsigned i=0;i<sizeof(unavailable)/sizeof(unavailable[0]);++i) {
        procedural::NativeCensusFence census;
        const u64 current=environment::sourceRevision(max-2,1,1); // exact upper bound is valid
        census.begin(current);census.finish(true,current);
        assert(environment::reconciledCensusCurrent(snapshot.complete(),true,census,current));
        const u64 revision=environment::sourceRevision(unavailable[i][0],unavailable[i][1],unavailable[i][2]);
        assert(!environment::reconciledCensusCurrent(snapshot.complete(),true,census,revision));
        // Even a nominally completed capture cannot certify unavailable sources.
        census.begin(revision);census.finish(true,revision);
        assert(!environment::reconciledCensusCurrent(snapshot.complete(),true,census,revision));
    }
}
static void nativeGroupChildVisibility() {
    EnvironmentItemObject visible=row(1,"native-cup",10),hidden=visible;
    hidden.flags^=ENV_VISIBLE;
    assert(!environment::sameNative(visible,hidden));
    assert(environment::groupChildVisibilityOnly(visible,hidden));
    assert(environment::groupChildVisibilityOnly(hidden,visible));
    assert(!environment::groupChildVisibilityOnly(visible,visible));
    EnvironmentItemObject other=hidden;other.flags^=ENV_FIXED;
    assert(!environment::groupChildVisibilityOnly(visible,other));
    other=hidden;other.item.quantity++;
    assert(!environment::groupChildVisibilityOnly(visible,other));
    other=hidden;other.x+=0.0001f;
    assert(!environment::groupChildVisibilityOnly(visible,other));
    hidden.loadedSource.present=1;
    strcpy(hidden.loadedSource.source,"zone.20.32.zone");
    strcpy(hidden.loadedSource.instance,"saved-child");
    hidden.loadedSource.zoneX=20;hidden.loadedSource.zoneZ=32;
    visible.loadedSource=hidden.loadedSource;
    assert(environment::valid(hidden));
    assert(!environment::groupChildVisibilityOnly(visible,hidden));
}
static void nativeGroupSlots() {
    EnvironmentItemObject occupied=row(7,"native-cup",10);
    occupied.group.present=occupied.group.occupied=1;
    strcpy(occupied.group.sid,"native-placement-group");
    strcpy(occupied.group.source,"zone-native-fixture");
    strcpy(occupied.group.instance,"placed-on-table");
    occupied.group.x=occupied.x;occupied.group.rotationW=1;
    occupied.group.respawnTime=75.25f;
    assert(environment::valid(occupied));
    EnvironmentItemObject vacant=occupied;
    vacant.group.occupied=0;
    memset(&vacant.item,0,sizeof(vacant.item));
    vacant.condition=vacant.charges=vacant.fullCharge=0;vacant.flags=0;
    assert(environment::valid(vacant));
    assert(environment::sameGroupKey(occupied.group,vacant.group));
    assert(!environment::sameNative(occupied,vacant));
    environment::Objects full,emptySlot;full[7]=occupied;emptySlot[7]=vacant;
    assert(environment::digest(full)!=environment::digest(emptySlot));
    EnvironmentItemObject invalid=vacant;invalid.item.quantity=1;
    assert(!environment::valid(invalid)); // no ghost item hidden in an empty slot
    invalid=occupied;invalid.group.occupied=2;assert(!environment::valid(invalid));
    invalid=occupied;memset(invalid.group.instance,'x',sizeof(invalid.group.instance));
    assert(!environment::valid(invalid));
    invalid=occupied;invalid.group.source[0]=0;assert(!environment::valid(invalid));
    invalid=occupied;invalid.group.rotationW=0;assert(!environment::valid(invalid));
    invalid=occupied;invalid.group.respawnTime=std::numeric_limits<float>::infinity();
    assert(!environment::valid(invalid));
    EnvironmentItemObject changed=occupied;changed.group.respawnTime+=1;
    assert(!environment::sameNative(changed,occupied));
    changed=occupied;strcpy(changed.group.instance,"different-table-slot");
    assert(!environment::sameNative(changed,occupied));
    changed=occupied;changed.id=8;full[8]=changed;
    assert(!environment::digest(full)); // two network ids cannot denote one native slot
    changed.group.instance[0]='D';full[8]=changed;
    assert(environment::digest(full)); // same recipe in two genuine slots is valid
    environment::Snapshot snapshot;snapshot.reset(42,7,22,32,3);
    EnvironmentItemPacket p=packet(ENV_BEGIN,1,emptySlot);assert(snapshot.accept(p));
    p.operation=ENV_END;assert(!snapshot.accept(p));assert(!snapshot.complete());
    p.operation=ENV_ROW;p.object=vacant;assert(snapshot.accept(p));assert(snapshot.accept(p));
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());
    p=packet(ENV_BEGIN,2,emptySlot);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=vacant;assert(snapshot.accept(p));
    p.object.group.respawnTime+=1;
    assert(!snapshot.accept(p));assert(!snapshot.complete()); // conflicting clock retry poisons epoch
}
static void streamedGroupTemplateIdentity() {
    EnvironmentItemObject first=row(71,"random-food",10);
    first.group.present=first.group.occupied=1;
    strcpy(first.group.sid,"12614-nodes_otto.mod");
    strcpy(first.group.source,"rebirth");
    strcpy(first.group.instance,"134920-base-INGAME");
    first.group.x=first.x;first.group.rotationW=1;
    first.group.placement.present=1;
    first.group.placement.x=10;first.group.placement.rotationW=1;
    EnvironmentItemObject second=first;second.id=72;
    second.x=second.group.x=20;second.group.placement.x=20;
    assert(environment::valid(first) && environment::valid(second));
    // Distinct genuine factory slots may reuse the same template tuple.
    assert(!environment::sameGroupKey(first.group,second.group));
    environment::Objects rows;rows[first.id]=first;rows[second.id]=second;
    assert(environment::digest(rows));
    environment::Snapshot snapshot;snapshot.reset(42,7,22,32,3);
    EnvironmentItemPacket p=packet(ENV_BEGIN,1,rows);
    assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=second;assert(snapshot.accept(p));assert(snapshot.accept(p));
    p.operation=ENV_END;assert(!snapshot.accept(p));assert(!snapshot.complete());
    p.operation=ENV_ROW;p.object=first;assert(snapshot.accept(p));
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());
    assert(snapshot.rows().size()==2 && snapshot.checksum()==environment::digest(rows));
    // Identical epoch retries preserve completeness, but a changed immutable
    // birth placement for the same row ID poisons that epoch.
    p.operation=ENV_ROW;p.object=first;assert(snapshot.accept(p));
    p.object.group.placement.x=11;assert(!snapshot.accept(p));assert(!snapshot.complete());
    p=packet(ENV_BEGIN,2,rows);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=first;assert(snapshot.accept(p));
    p.object=second;assert(snapshot.accept(p));
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());
    p.epoch=1;assert(!snapshot.accept(p));assert(snapshot.complete());
    // Even an advertised nonzero checksum cannot bless a full-key collision.
    p=packet(ENV_BEGIN,3,rows);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=first;assert(snapshot.accept(p));
    p.object.id=second.id;assert(snapshot.accept(p));
    p.operation=ENV_END;assert(!snapshot.accept(p));assert(!snapshot.complete());
    second=first;second.id=72;rows[72]=second;
    assert(!environment::digest(rows)); // same full birth placement is ambiguous
    EnvironmentItemObject changed=first;
    changed.group.x+=1;changed.group.respawnTime+=20;
    strcpy(changed.item.stringID,"another-random-food");
    assert(environment::sameGroupKey(first.group,changed.group)); // mutable state is not identity
    rows[changed.id]=changed;changed.id=72;rows[changed.id]=changed;
    assert(!environment::digest(rows)); // current pose/recipe cannot disambiguate a collision
    changed=first;changed.group.placement.present=0;
    assert(!environment::valid(changed)); // absent placement must be entirely zero
    memset(&changed.group.placement,0,sizeof(changed.group.placement));
    assert(environment::valid(changed));
    assert(!environment::sameGroupKey(first.group,changed.group)); // saved UID != template key
    rows.clear();rows[first.id]=first;changed.id=73;rows[changed.id]=changed;
    assert(environment::digest(rows)); // same raw tuple, different identity modes
    p=packet(ENV_BEGIN,4,rows);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=changed;assert(snapshot.accept(p));
    p.object=first;assert(snapshot.accept(p));
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());
    assert(environment::compareGroupKey(first.group,changed.group)>0);
    assert(environment::compareGroupKey(changed.group,first.group)<0);
    changed=first;changed.group.placement.rotationW=0;
    assert(!environment::valid(changed));
    changed=first;changed.group.placement.x=std::numeric_limits<float>::infinity();
    assert(!environment::valid(changed));
    changed=first;changed.group.placement.present=2;assert(!environment::valid(changed));
    changed=first;changed.group.placement.z=9.1e15f;assert(!environment::valid(changed));
    changed=first;changed.group.placement.rotationY=std::numeric_limits<float>::quiet_NaN();
    assert(!environment::valid(changed));
    changed=first;changed.group.placement.rotationW=2;assert(!environment::valid(changed));
    // No epsilon or quaternion sign equivalence is allowed in a birth key.
    changed=first;const u32 adjacentX=0x41200001u;
    memcpy(&changed.group.placement.x,&adjacentX,sizeof(adjacentX));
    assert(environment::valid(changed));
    assert(!environment::sameGroupKey(first.group,changed.group));
    assert(!environment::sameGroupNative(first.group,changed.group));
    environment::Objects original,adjacent;original[first.id]=first;adjacent[changed.id]=changed;
    assert(environment::digest(original)!=environment::digest(adjacent));
    changed=first;changed.group.placement.rotationW=-1;
    assert(environment::valid(changed) && !environment::sameGroupKey(first.group,changed.group));
    // Raw byte ordering is strict and deterministic, including signed zero.
    EnvironmentGroupDescriptor keys[3]={first.group,changed.group,first.group};
    keys[2].placement.y=-0.0f;
    assert(environment::groupPlacementValid(keys[2].placement));
    assert(!environment::sameGroupKey(keys[0],keys[2]));
    for (unsigned a=0;a<3;++a) for (unsigned b=0;b<3;++b) {
        const int ab=environment::compareGroupKey(keys[a],keys[b]);
        const int ba=environment::compareGroupKey(keys[b],keys[a]);
        assert((ab==0 && ba==0) || (ab<0 && ba>0) || (ab>0 && ba<0));
        for (unsigned c=0;c<3;++c)
            if (ab<0 && environment::compareGroupKey(keys[b],keys[c])<0)
                assert(environment::compareGroupKey(keys[a],keys[c])<0);
    }
    EnvironmentGroupPlacement absent={0};assert(environment::groupPlacementValid(absent));
    absent.y=-0.0f;assert(!environment::groupPlacementValid(absent));
}
static void repeatedLocalTemplateNeedsNativeParentPlacement() {
    EnvironmentItemObject first=row(71,"random-food",0);
    first.group.present=first.group.occupied=1;
    strcpy(first.group.sid,"12614-nodes_otto.mod");
    strcpy(first.group.source,"rebirth");
    strcpy(first.group.instance,"134920-base-INGAME");
    first.group.rotationW=1;
    EnvironmentGroupPlacement local={0},parent={0};
    local.present=parent.present=1;
    local.x=-181.521362f;local.y=28.2927246f;local.z=-29.3285141f;
    local.rotationW=0.357885629f;local.rotationX=-0.0150466487f;
    local.rotationY=0.933643579f;local.rotationZ=0.00101671927f;
    parent.x=-62000;parent.y=370;parent.z=16500;parent.rotationW=1;
    assert(environment::composeGroupPlacement(local,&parent,first.group.placement));
    EnvironmentItemObject second=first;second.id=72;
    parent.x-=500;
    assert(environment::composeGroupPlacement(local,&parent,second.group.placement));
    assert(!environment::sameGroupKey(first.group,second.group));
    environment::Objects rows;rows[first.id]=first;rows[second.id]=second;
    assert(environment::digest(rows));
    environment::Snapshot snapshot;snapshot.reset(42,7,22,32,3);
    EnvironmentItemPacket p=packet(ENV_BEGIN,1,rows);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=first;assert(snapshot.accept(p));
    p.object=second;assert(snapshot.accept(p));assert(snapshot.accept(p));
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());
    EnvironmentGroupPlacement repeated={0};
    assert(environment::composeGroupPlacement(local,&parent,repeated));
    assert(!environment::compareGroupPlacement(repeated,second.group.placement));
    rows[first.id].group.placement=repeated;
    assert(!environment::digest(rows)); // Actual same-parent occurrence is still ambiguous.
}
static void nativeParentPlacementUsesRotationThenWorldTranslation() {
    EnvironmentGroupPlacement local={0},parent={0},world={0};
    local.present=parent.present=1;
    local.x=1;local.y=2;local.z=3;local.rotationX=1;
    parent.x=100;parent.y=200;parent.z=300;parent.rotationY=1;
    assert(environment::composeGroupPlacement(local,&parent,world));
    assert(world.x==99 && world.y==202 && world.z==297);
    assert(world.rotationW==0 && world.rotationX==0 &&
        world.rotationY==0 && world.rotationZ==-1);
    EnvironmentGroupPlacement alias=parent;
    assert(environment::composeGroupPlacement(local,&alias,alias));
    assert(!environment::compareGroupPlacement(alias,world));
    assert(environment::composeGroupPlacement(local,0,world));
    assert(!environment::compareGroupPlacement(world,local)); // Positive no-parent constructor.
}
static void unknownOrInvalidParentCannotPublishPlacement() {
    EnvironmentGroupPlacement local={0},parent={0},out={0};
    local.present=1;local.rotationW=1;
    out.present=1;out.x=9;out.y=11;out.z=13;out.rotationW=1;
    const EnvironmentGroupPlacement before=out;
    assert(!environment::composeGroupPlacement(local,&parent,out)); // Unknown is not no-parent.
    assert(!environment::compareGroupPlacement(out,before));
    parent.present=1;parent.rotationW=1;
    parent.x=std::numeric_limits<float>::infinity();
    assert(!environment::composeGroupPlacement(local,&parent,out));
    assert(!environment::compareGroupPlacement(out,before));
    parent.x=8.0e15f;local.x=8.0e15f;
    assert(environment::groupPlacementValid(parent) && environment::groupPlacementValid(local));
    assert(!environment::composeGroupPlacement(local,&parent,out)); // Invalid composed world bounds.
    assert(!environment::compareGroupPlacement(out,before));
    memset(&local,0,sizeof(local));
    assert(!environment::composeGroupPlacement(local,0,out));
    assert(!environment::compareGroupPlacement(out,before)); // Saved-ID mode has no local birth pose.
}
static void nativeLoadedReadOnly() {
    EnvironmentItemObject loaded=row(31,"world-cup",10);
    loaded.loadedSource.present=1;
    strcpy(loaded.loadedSource.source,"zone.20.32.zone");
    strcpy(loaded.loadedSource.instance,"113432-zone20.32-INGAME");
    loaded.loadedSource.zoneX=20;loaded.loadedSource.zoneZ=32;
    assert(environment::valid(loaded));
    assert(!environment::mutableStandalone(loaded));
    environment::Objects wanted;wanted[loaded.id]=loaded;
    environment::Snapshot wrongRegion;wrongRegion.reset(42,7,22,32,3);
    EnvironmentItemPacket boundary=packet(ENV_BEGIN,1,wanted);
    assert(wrongRegion.accept(boundary));
    boundary.operation=ENV_ROW;boundary.object=loaded;
    assert(!wrongRegion.accept(boundary));
    assert(!wrongRegion.complete());
    EnvironmentItemObject observed=loaded;
    observed.id=91; // network ids do not identify a native loaded object
    assert(environment::same(loaded,observed));
    EnvironmentItemObject changed=loaded;
    changed.item.quantity=2;
    assert(!environment::same(loaded,changed));
    environment::Objects changedSet;changedSet[changed.id]=changed;
    assert(environment::digest(wanted)!=environment::digest(changedSet));
    changed=loaded;changed.properOwner.present=1;changed.properOwner.type=0;
    strcpy(changed.properOwner.sid,"town-table-owner");
    assert(!environment::same(loaded,changed));
    changedSet[changed.id]=changed;
    assert(environment::digest(wanted)!=environment::digest(changedSet));
    changed=loaded;strcpy(changed.loadedSource.instance,"different-native-instance");
    assert(!environment::sameLoadedKey(loaded.loadedSource,changed.loadedSource));
    assert(!environment::same(loaded,changed));
    changedSet[changed.id]=changed;
    assert(environment::digest(wanted)!=environment::digest(changedSet));
    changed=loaded;changed.id=32;wanted[32]=changed;
    assert(!environment::digest(wanted)); // duplicate source, even with two ids
    changed=loaded;changed.loadedSource.present=0;
    assert(!environment::valid(changed)); // absent is all zero
    changed=loaded;changed.loadedSource.present=2;
    assert(!environment::valid(changed));
    changed=loaded;changed.loadedSource.zoneX=64;
    assert(!environment::valid(changed));
    changed=loaded;changed.loadedSource.instance[0]=0;
    assert(!environment::valid(changed));
    changed=loaded;memset(changed.loadedSource.source,'x',sizeof(changed.loadedSource.source));
    assert(!environment::valid(changed));
    changed=loaded;changed.loadedSource.source[strlen(changed.loadedSource.source)+1]='x';
    assert(!environment::valid(changed)); // canonical trailing bytes
    changed=loaded;changed.group.present=changed.group.occupied=1;
    strcpy(changed.group.sid,"group");strcpy(changed.group.source,"zone");
    strcpy(changed.group.instance,"slot");changed.group.rotationW=1;
    assert(!environment::valid(changed)); // a native load is never a group slot
    changed=loaded;changed.persistentOwner.present=1;changed.persistentOwner.type=13;
    strcpy(changed.persistentOwner.sid,"native-town");
    strcpy(changed.persistentOwner.instance,"town-uid");
    assert(environment::valid(changed));
    changed.persistentOwner.instance[0]=0;
    assert(!environment::valid(changed)); // a Town cannot be an anonymous owner
}
static void nativeLoadedWeaponReadOnly() {
    EnvironmentItemObject weapon=row(32,"903-gamedata.base",10);
    weapon.item.itemType=2;
    weapon.loadedSource.present=1;
    strcpy(weapon.loadedSource.source,"zone.20.32.zone");
    strcpy(weapon.loadedSource.instance,"5-zone20.32-INGAME");
    weapon.loadedSource.zoneX=20;weapon.loadedSource.zoneZ=32;
    environment::Objects wanted;wanted[weapon.id]=weapon;
    environment::Snapshot snapshot;snapshot.reset(42,7,20,32,3);
    EnvironmentItemPacket p=packet(ENV_BEGIN,1,wanted);p.regionX=20;
    assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=weapon;assert(snapshot.accept(p));
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());
    assert(!environment::mutableStandalone(snapshot.rows().find(32)->second));
#if !defined(KENSHICOOP_HARNESS) || !defined(KENSHICOOP_NET_DIAG)
    assert(!environment::pickupSourceValid(weapon));
    memset(&weapon.loadedSource,0,sizeof(weapon.loadedSource));
    assert(!environment::runtimePickupSource(weapon));
#endif
}
static void generatedNestPersistentOwner() {
    EnvironmentItemObject generated=row(52,"901-gamedata.base",10);
    generated.item.itemType=2;
    generated.persistentOwner.present=1;generated.persistentOwner.type=85;
    strcpy(generated.persistentOwner.sid,"native-nest");
    generated.persistentOwner.x=100;generated.persistentOwner.y=25;generated.persistentOwner.z=200;
    assert(!environment::anchorValid(generated.persistentOwner));
    const u32 standaloneTypes[]={2,3,4,46};
    for (unsigned i=0;i<sizeof(standaloneTypes)/sizeof(standaloneTypes[0]);++i) {
        EnvironmentItemObject typed=generated;typed.item.itemType=standaloneTypes[i];
        assert(environment::valid(typed));assert(environment::mutableStandalone(typed));
    }
    EnvironmentItemObject identified=generated;
    strcpy(identified.persistentOwner.instance,"native-nest-uid");
    assert(environment::valid(identified));assert(environment::mutableStandalone(identified));
    assert(!environment::sameNative(generated,identified)); // empty UID is not a wildcard
    for (unsigned withUid=0;withUid<2;++withUid) {
        const EnvironmentItemObject& owner=withUid ? identified : generated;
        for (unsigned axis=0;axis<3;++axis) {
            EnvironmentItemObject shifted=owner;
            if (axis==0) shifted.persistentOwner.x+=0.0001f;
            else if (axis==1) shifted.persistentOwner.y+=0.0001f;
            else shifted.persistentOwner.z+=0.0001f;
            assert(environment::valid(shifted));
            assert(!environment::sameNative(owner,shifted));
        }
    }
    environment::Objects wanted;wanted[generated.id]=generated;
    environment::Objects withUid;withUid[identified.id]=identified;
    assert(environment::digest(wanted)!=environment::digest(withUid));
    environment::Snapshot snapshot;snapshot.reset(42,7,22,32,3);
    EnvironmentItemPacket p=packet(ENV_BEGIN,1,withUid);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=identified;assert(snapshot.accept(p));
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());
    assert(environment::same(snapshot.rows().find(52)->second,identified));
    p=packet(ENV_BEGIN,2,wanted);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=identified;assert(snapshot.accept(p));
    p.operation=ENV_END;assert(!snapshot.accept(p));assert(!snapshot.complete());
    p=packet(ENV_BEGIN,3,withUid);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=generated;assert(snapshot.accept(p));
    p.operation=ENV_END;assert(!snapshot.accept(p));assert(!snapshot.complete());

    EnvironmentItemObject changed=generated;
    changed.parent=generated.persistentOwner;assert(!environment::valid(changed));
    changed=generated;changed.properOwner=generated.persistentOwner;
    assert(!environment::valid(changed));
    changed=generated;changed.persistentOwner.instance[1]='x';
    assert(!environment::valid(changed)); // empty UID requires all zero bytes
    changed=identified;changed.persistentOwner.instance[strlen(changed.persistentOwner.instance)+1]='x';
    assert(!environment::valid(changed));
    changed=generated;changed.persistentOwner.sid[strlen(changed.persistentOwner.sid)+1]='x';
    assert(!environment::valid(changed)); // reject a noncanonical SID alias
    changed=generated;changed.persistentOwner.actorKey[3]=1;
    assert(!environment::valid(changed));
    changed=generated;changed.persistentOwner.z=std::numeric_limits<float>::quiet_NaN();
    assert(!environment::valid(changed));
}
static void loadedNestPersistentOwner() {
    EnvironmentItemObject loaded=row(51,"world-tool",10);
    loaded.loadedSource.present=1;loaded.loadedSource.zoneX=22;loaded.loadedSource.zoneZ=32;
    strcpy(loaded.loadedSource.source,"zone.22.32.zone");
    strcpy(loaded.loadedSource.instance,"saved-tool-uid");
    loaded.persistentOwner.present=1;loaded.persistentOwner.type=85;
    strcpy(loaded.persistentOwner.sid,"native-nest");
    loaded.persistentOwner.x=100;loaded.persistentOwner.y=25;loaded.persistentOwner.z=200;
    assert(!environment::anchorValid(loaded.persistentOwner));
    assert(environment::valid(loaded));
    assert(!environment::mutableStandalone(loaded));
    environment::Objects wanted;wanted[loaded.id]=loaded;
    environment::Snapshot snapshot;snapshot.reset(42,7,22,32,3);
    EnvironmentItemPacket p=packet(ENV_BEGIN,1,wanted);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=loaded;assert(snapshot.accept(p));assert(!snapshot.complete());
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());
    assert(environment::same(snapshot.rows().find(51)->second,loaded));

    EnvironmentItemObject changed=loaded;
    changed.parent=loaded.persistentOwner;memset(&changed.persistentOwner,0,sizeof(changed.persistentOwner));
    assert(!environment::valid(changed));
    changed=loaded;changed.properOwner=loaded.persistentOwner;
    memset(&changed.persistentOwner,0,sizeof(changed.persistentOwner));
    assert(!environment::valid(changed));
    changed=loaded;memset(&changed.loadedSource,0,sizeof(changed.loadedSource));
    assert(environment::valid(changed));assert(environment::mutableStandalone(changed));
    changed.group.present=changed.group.occupied=1;
    strcpy(changed.group.sid,"native-slot");strcpy(changed.group.source,"zone.22.32.zone");
    strcpy(changed.group.instance,"slot-uid");changed.group.rotationW=1;
    assert(!environment::valid(changed));
    memset(&changed.persistentOwner,0,sizeof(changed.persistentOwner));
    assert(environment::valid(changed)); // the group itself is otherwise valid
    const u32 nonLoadedTypes[]={3,46};
    for (unsigned i=0;i<sizeof(nonLoadedTypes)/sizeof(nonLoadedTypes[0]);++i) {
        changed=loaded;changed.item.itemType=nonLoadedTypes[i];
        assert(!environment::valid(changed));assert(!environment::mutableStandalone(changed));
    }
    changed=loaded;changed.persistentOwner.actorOwner=1;assert(!environment::valid(changed));
    for (unsigned i=0;i<5;++i) {
        changed=loaded;changed.persistentOwner.actorKey[i]=1;
        assert(!environment::valid(changed));
    }
    changed=loaded;changed.persistentOwner.present=2;assert(!environment::valid(changed));
    changed=loaded;changed.persistentOwner.type=86;assert(!environment::valid(changed));
    changed=loaded;memset(changed.persistentOwner.sid,0,sizeof(changed.persistentOwner.sid));
    assert(!environment::valid(changed));
    changed=loaded;memset(changed.persistentOwner.sid,'x',sizeof(changed.persistentOwner.sid));
    assert(!environment::valid(changed));
    changed=loaded;memset(changed.persistentOwner.instance,'x',sizeof(changed.persistentOwner.instance));
    assert(!environment::valid(changed));
    changed=loaded;changed.persistentOwner.sid[strlen(changed.persistentOwner.sid)+1]='x';
    assert(!environment::valid(changed));
    changed=loaded;changed.persistentOwner.instance[strlen(changed.persistentOwner.instance)+1]='x';
    assert(!environment::valid(changed)); // absent public UID must be entirely zero
    changed=loaded;strcpy(changed.persistentOwner.instance,"native-nest-uid");
    changed.persistentOwner.instance[strlen(changed.persistentOwner.instance)+1]='x';
    assert(!environment::valid(changed));
    changed=loaded;changed.persistentOwner.x=std::numeric_limits<float>::infinity();
    assert(!environment::valid(changed));
    changed=loaded;changed.persistentOwner.y=std::numeric_limits<float>::quiet_NaN();
    assert(!environment::valid(changed));
    changed=loaded;changed.persistentOwner.z=-std::numeric_limits<float>::infinity();
    assert(!environment::valid(changed));
    changed=loaded;changed.loadedSource.present=2;assert(!environment::valid(changed));
    changed=loaded;changed.loadedSource.zoneX=64;assert(!environment::valid(changed));
    changed=loaded;memset(changed.loadedSource.instance,0,sizeof(changed.loadedSource.instance));
    assert(!environment::valid(changed));
    changed=loaded;memset(changed.loadedSource.source,'x',sizeof(changed.loadedSource.source));
    assert(!environment::valid(changed));
    changed=loaded;changed.loadedSource.source[strlen(changed.loadedSource.source)+1]='x';
    assert(!environment::valid(changed));
    changed=loaded;changed.group.present=changed.group.occupied=1;
    strcpy(changed.group.sid,"native-slot");strcpy(changed.group.source,"zone.22.32.zone");
    strcpy(changed.group.instance,"slot-uid");changed.group.rotationW=1;
    assert(!environment::valid(changed)); // loaded provenance and groups cannot coexist

    // A valid optional UID participates in the complete snapshot and exact witness.
    EnvironmentItemObject identified=loaded;
    strcpy(identified.persistentOwner.instance,"native-nest-uid");
    assert(environment::valid(identified));assert(!environment::mutableStandalone(identified));
    environment::Objects withUid;withUid[identified.id]=identified;
    assert(environment::digest(wanted)!=environment::digest(withUid));
    assert(!environment::same(loaded,identified));
    assert(!environment::sameNative(loaded,identified));
    assert(!environment::sameProtectedLoadedWitness(loaded,identified));
    assert(!environment::sameProtectedLoadedWitness(identified,loaded));
    p=packet(ENV_BEGIN,2,withUid);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=identified;assert(snapshot.accept(p));assert(!snapshot.complete());
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());
    assert(environment::same(snapshot.rows().find(51)->second,identified));

    // Empty is not a wildcard in either direction of snapshot checksum validation.
    p=packet(ENV_BEGIN,3,wanted);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=identified;assert(snapshot.accept(p));
    p.operation=ENV_END;assert(!snapshot.accept(p));assert(!snapshot.complete());
    p=packet(ENV_BEGIN,4,withUid);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=loaded;assert(snapshot.accept(p));
    p.operation=ENV_END;assert(!snapshot.accept(p));assert(!snapshot.complete());
    p=packet(ENV_BEGIN,5,wanted);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=loaded;p.object.persistentOwner.instance[1]='x';
    assert(!snapshot.accept(p));assert(!snapshot.complete());
    p.operation=ENV_END;assert(!snapshot.accept(p));assert(!snapshot.complete());

    EnvironmentItemObject local=loaded;strcpy(local.loadedSource.instance,"other-local-saved-uid");
    assert(environment::sameProtectedLoadedWitness(loaded,local));
    environment::Objects host;host[loaded.id]=loaded;
    assert(environment::uniqueProtectedLoadedHost(host,local)==&host.find(51)->second);
    changed=local;strcpy(changed.persistentOwner.sid,"different-nest");
    assert(!environment::sameProtectedLoadedWitness(loaded,changed));
    assert(!environment::uniqueProtectedLoadedHost(host,changed));
    changed=local;changed.persistentOwner.x+=0.0001f;
    assert(!environment::sameProtectedLoadedWitness(loaded,changed));
    changed=local;changed.persistentOwner.y+=0.0001f;
    assert(!environment::sameProtectedLoadedWitness(loaded,changed));
    changed=local;changed.persistentOwner.z+=0.0001f;
    assert(!environment::sameProtectedLoadedWitness(loaded,changed));
    local=identified;strcpy(local.loadedSource.instance,"other-local-saved-uid");
    assert(environment::sameProtectedLoadedWitness(identified,local));
    strcpy(local.persistentOwner.instance,"other-nest-uid");
    assert(!environment::sameProtectedLoadedWitness(identified,local));
    assert(!environment::sameNative(identified,local));
    environment::Objects other;other[local.id]=local;
    assert(environment::digest(withUid)!=environment::digest(other));
}
static void protectedLoadedCanonicalWitness() {
    EnvironmentItemObject host=row(41,"world-dish",10);
    host.loadedSource.present=1;
    strcpy(host.loadedSource.source,"zone.20.32.zone");
    strcpy(host.loadedSource.instance,"113440-zone20.32-INGAME");
    host.loadedSource.zoneX=20;host.loadedSource.zoneZ=32;
    host.parent.present=1;strcpy(host.parent.sid,"table");strcpy(host.parent.instance,"table-uid");
    host.properOwner.present=1;host.properOwner.type=1;strcpy(host.properOwner.sid,"resident");
    host.properOwner.actorOwner=1;host.properOwner.actorKey[0]=1;host.properOwner.actorKey[4]=17;
    host.persistentOwner.present=1;host.persistentOwner.type=13;
    strcpy(host.persistentOwner.sid,"town");strcpy(host.persistentOwner.instance,"town-uid");
    EnvironmentItemObject local=host;local.id=1;
    strcpy(local.loadedSource.instance,"different-local-saved-uid");
    assert(environment::sameProtectedLoadedWitness(host,local));
    assert(!environment::same(host,local));
    assert(!environment::sameNative(host,local));
    assert(!environment::sameLoadedKey(host.loadedSource,local.loadedSource));
    assert(!environment::mutableStandalone(local));
    // Only the serialized UID may differ: no tolerances for physical or owner state.
    EnvironmentItemObject changed=local;changed.item.quantity=2;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;strcpy(changed.item.stringID,"world-food");
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;strcpy(changed.item.material,"steel");
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;strcpy(changed.item.manufacturer,"maker");
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;++changed.item.quality;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;--changed.item.level;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.x+=0.0001f;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.y+=0.0001f;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.z+=0.0001f;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.rotationW-=0.00001f;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.rotationX+=0.00001f;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.rotationY+=0.00001f;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.rotationZ+=0.00001f;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;++changed.floor;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.condition-=0.0001f;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.charges+=0.0001f;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.fullCharge+=0.0001f;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.flags^=ENV_VISIBLE;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;changed.parent.x+=0.0001f;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;strcpy(changed.parent.instance,"different-table");
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;++changed.properOwner.actorOwner;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;++changed.properOwner.actorKey[4];
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;strcpy(changed.persistentOwner.instance,"different-town");
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;strcpy(changed.loadedSource.source,"different-zone.zone");
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;++changed.loadedSource.zoneZ;
    assert(!environment::sameProtectedLoadedWitness(host,changed));
    changed=local;memset(&changed.loadedSource,0,sizeof(changed.loadedSource));
    assert(!environment::sameProtectedLoadedWitness(host,changed)); // unknown origin
    changed=local;changed.group.present=1;
    assert(!environment::sameProtectedLoadedWitness(host,changed)); // other source category
    changed=local;changed.loadedSource.instance[0]=0;
    assert(!environment::sameProtectedLoadedWitness(host,changed)); // missing local provenance
    environment::Objects authoritative;authoritative[host.id]=host;
    assert(environment::uniqueProtectedLoadedHost(authoritative,local)==&authoritative.find(41)->second);
    changed=host;changed.id=42;strcpy(changed.loadedSource.instance,"another-host-saved-uid");
    authoritative[changed.id]=changed;
    assert(environment::digest(authoritative)); // distinct source IDs, but indistinguishable witnesses
    assert(!environment::uniqueProtectedLoadedHost(authoritative,local));
    authoritative.erase(42);local.x+=1;
    assert(!environment::uniqueProtectedLoadedHost(authoritative,local));
}
static EnvironmentItemObject protectedLoadedRow(u64 id,const char* instance) {
    EnvironmentItemObject o=row(id,"world-dish",10);
    o.loadedSource.present=1;o.loadedSource.zoneX=20;o.loadedSource.zoneZ=32;
    strcpy(o.loadedSource.source,"zone.20.32.zone");
    strcpy(o.loadedSource.instance,instance);return o;
}
static unsigned protectedLoadedIndex(const std::vector<EnvironmentItemObject>& rows,
        const EnvironmentItemObject& target) {
    environment::ProtectedLoadedMatch match(target);
    for (unsigned i=0;i<rows.size();++i) match.add(rows[i]);
    return match.index();
}
static void fixedPositionRepairRejected(const EnvironmentItemObject& wanted,
        const EnvironmentItemObject& local) {
    assert(!environment::protectedLoadedFixedPositionRepair(wanted,local));
    assert(!environment::protectedLoadedFixedPositionRepair(local,wanted));
}
static void protectedLoadedFixedPositionPolicy() {
    EnvironmentItemObject wanted=protectedLoadedRow(74,"3-zone19.33-INGAME");
    wanted.loadedSource.zoneX=19;wanted.loadedSource.zoneZ=33;
    strcpy(wanted.loadedSource.source,"zone.19.33.zone");
    strcpy(wanted.item.stringID,"12617-nodes_otto.mod");
    wanted.flags=0xAC;
    EnvironmentItemObject local=wanted;local.id=1;local.flags=0xAD;
    assert(environment::valid(wanted) && environment::valid(local));
    assert(environment::protectedLoadedFixedPositionRepair(wanted,local));
    assert(environment::protectedLoadedFixedPositionRepair(local,wanted));
    // Permission is not a binding or READY witness before native reconciliation.
    assert(!environment::sameProtectedLoadedWitness(wanted,local));
    environment::ProtectedLoadedMatch match(wanted);match.add(local);
    assert(!match.unique());
    EnvironmentItemObject reconciled=local;reconciled.flags=wanted.flags;
    assert(environment::sameProtectedLoadedWitness(wanted,reconciled));
    environment::ProtectedLoadedMatch exact(wanted);exact.add(reconciled);
    assert(exact.unique()==&reconciled);
    fixedPositionRepairRejected(wanted,reconciled);
    fixedPositionRepairRejected(local,local);

    EnvironmentItemObject changed=local;
    strcpy(changed.loadedSource.instance,"other-saved-uid");
    fixedPositionRepairRejected(wanted,changed); // same recipe/pose is not authority
    changed=local;strcpy(changed.loadedSource.source,"other.zone");
    fixedPositionRepairRejected(wanted,changed);
    changed=local;++changed.loadedSource.zoneX;fixedPositionRepairRejected(wanted,changed);
    changed=local;++changed.loadedSource.zoneZ;fixedPositionRepairRejected(wanted,changed);
    changed=local;changed.flags^=ENV_VISIBLE;fixedPositionRepairRejected(wanted,changed);
    changed=local;changed.flags=wanted.flags^ENV_VISIBLE;fixedPositionRepairRejected(wanted,changed);

    // Each remaining semantic segment must stay byte-exact, even below native tolerances.
    EnvironmentItemObject changes[18];
    for (unsigned i=0;i<18;++i) changes[i]=local;
    ++changes[0].item.quantity;
    strcpy(changes[1].item.stringID,"other-sid");
    strcpy(changes[2].item.manufacturer,"other-maker");
    strcpy(changes[3].item.material,"other-material");
    ++changes[4].item.quality;--changes[5].item.level;
    changes[6].x+=0.0001f;changes[7].y+=0.0001f;changes[8].z+=0.0001f;
    changes[9].rotationW-=0.00001f;changes[10].rotationX+=0.00001f;
    changes[11].rotationY+=0.00001f;changes[12].rotationZ+=0.00001f;
    changes[13].condition-=0.0001f;changes[14].charges+=0.0001f;
    changes[15].fullCharge+=0.0001f;++changes[16].floor;
    changes[17].properOwner.present=1;changes[17].properOwner.type=0;
    strcpy(changes[17].properOwner.sid,"owner-building");
    for (unsigned i=0;i<18;++i) {
        assert(environment::valid(changes[i]));
        fixedPositionRepairRejected(wanted,changes[i]);
    }
    changed=local;changed.parent=changes[17].properOwner;fixedPositionRepairRejected(wanted,changed);
    changed=local;changed.persistentOwner=changes[17].properOwner;fixedPositionRepairRejected(wanted,changed);
}
static void protectedLoadedFixedPositionValidityBoundary() {
    const EnvironmentItemObject base=protectedLoadedRow(74,"actual-saved-uid");
    EnvironmentItemObject invalid[15];
    for (unsigned i=0;i<15;++i) invalid[i]=base;
    invalid[0].id=0;invalid[1].item.quantity=0;invalid[2].item.equipped=1;
    invalid[3].item.parentIdx=1;invalid[4].item.locked=1;invalid[5].item.itemType=3;
    invalid[6].loadedSource.present=2;invalid[7].loadedSource.instance[0]=0;
    invalid[8].loadedSource.source[127]='x';invalid[9].loadedSource.zoneX=64;
    invalid[10].rotationW=0;invalid[11].condition=-1;invalid[12].flags|=256;
    invalid[13].group.present=1;invalid[14].group.sid[0]='x';
    for (unsigned i=0;i<15;++i) {
        assert(!environment::valid(invalid[i]));
        EnvironmentItemObject other=invalid[i];other.flags^=ENV_FIXED;
        fixedPositionRepairRejected(invalid[i],other); // equal manufactured invalid bytes cannot authorize repair
        other=base;other.flags^=ENV_FIXED;
        fixedPositionRepairRejected(invalid[i],other);
    }
    EnvironmentItemObject generated=base;
    memset(&generated.loadedSource,0,sizeof(generated.loadedSource));
    EnvironmentItemObject other=generated;other.flags^=ENV_FIXED;
    assert(environment::valid(generated) && environment::valid(other));
    fixedPositionRepairRejected(generated,other);
    fixedPositionRepairRejected(base,other);
    for (unsigned type=2;type<=46;++type) {
        EnvironmentItemObject wanted=base;wanted.item.itemType=type;
        other=wanted;other.flags^=ENV_FIXED;
        bool supported=type==4;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        supported=supported || type==2;
#endif
        if (supported) {
            assert(environment::protectedLoadedFixedPositionRepair(wanted,other));
        } else fixedPositionRepairRejected(wanted,other);
    }
}
static void protectedLoadedExactIdentity() {
    EnvironmentItemObject a=protectedLoadedRow(41,"saved-a"),b=protectedLoadedRow(42,"saved-b");
    environment::Objects host;host[a.id]=a;host[b.id]=b;
    assert(environment::digest(host)); // co-located equal state, separate saved identities
    std::vector<EnvironmentItemObject> local;local.push_back(b);local.push_back(a);
    local[0].id=1;local[1].id=2; // local/net row IDs never choose the saved identity
    assert(protectedLoadedIndex(local,a)==1);
    assert(protectedLoadedIndex(local,b)==0);
    assert(environment::uniqueProtectedLoadedHost(host,local[0])==&host.find(42)->second);
    assert(environment::uniqueProtectedLoadedHost(host,local[1])==&host.find(41)->second);
    std::swap(local[0],local[1]);
    assert(protectedLoadedIndex(local,a)==0);
    assert(protectedLoadedIndex(local,b)==1);
    assert(environment::uniqueProtectedLoadedHost(host,local[0])==&host.find(41)->second);
    assert(environment::uniqueProtectedLoadedHost(host,local[1])==&host.find(42)->second);
}
static void protectedLoadedContradictoryIdentity() {
    const EnvironmentItemObject a=protectedLoadedRow(41,"saved-a"),b=protectedLoadedRow(42,"saved-b");
    environment::Objects host;host[a.id]=a;host[b.id]=b;
    std::vector<EnvironmentItemObject> local;local.push_back(a);local.push_back(b);
    // An exact saved key with different state blocks the compatible cross-UID row.
    local[0].item.quantity=2;
    assert(protectedLoadedIndex(local,a)==local.size());
    host[a.id].item.quantity=2;
    assert(!environment::uniqueProtectedLoadedHost(host,a));
    // A second occurrence of the same saved key is ambiguous even if only one
    // has matching state. Never hide it behind validation of the full witness.
    local[0]=a;local[1]=a;local[1].id=99;
    assert(protectedLoadedIndex(local,a)==local.size());
    local[1].item.quantity=2;
    assert(protectedLoadedIndex(local,a)==local.size());
    host.clear();host[a.id]=a;host[99]=a;host[99].id=99;
    assert(!environment::uniqueProtectedLoadedHost(host,a));
    host[99].item.quantity=2;
    assert(!environment::uniqueProtectedLoadedHost(host,a));
}
static void protectedLoadedCrossUidUniqueness() {
    const EnvironmentItemObject a=protectedLoadedRow(41,"saved-a");
    EnvironmentItemObject other=protectedLoadedRow(1,"peer-local");
    environment::Objects host;host[a.id]=a;
    std::vector<EnvironmentItemObject> local;local.push_back(other);
    assert(protectedLoadedIndex(local,a)==0);
    assert(environment::uniqueProtectedLoadedHost(host,other)==&host.find(41)->second);
    // Native-side ambiguity cannot be resolved by the unique host row.
    other.id=2;strcpy(other.loadedSource.instance,"another-peer-local");local.push_back(other);
    assert(protectedLoadedIndex(local,a)==local.size());
    assert(environment::uniqueProtectedLoadedHost(host,local[0])==&host.find(41)->second);
    // Host-side ambiguity cannot be resolved by the unique native row.
    local.pop_back();other=a;other.id=42;strcpy(other.loadedSource.instance,"saved-b");host[42]=other;
    assert(protectedLoadedIndex(local,a)==0);
    assert(!environment::uniqueProtectedLoadedHost(host,local[0]));
    // Reserving an exact row for one peer does not make a different peer's
    // cross-UID match unique: every selection scans the complete unfiltered set.
    local.push_back(a);
    assert(protectedLoadedIndex(local,a)==1);
    assert(protectedLoadedIndex(local,other)==local.size());
    assert(!environment::uniqueProtectedLoadedHost(host,local[0]));
    // A genuine state difference can distinguish otherwise different UIDs.
    local.pop_back();host[42].item.quantity=2;
    assert(environment::uniqueProtectedLoadedHost(host,local[0])==&host.find(41)->second);
    host[a.id].item.quantity=2;
    assert(!environment::uniqueProtectedLoadedHost(host,local[0]));
}
static environment::ProtectedLoadedWitness serialiseWitness(unsigned hand,unsigned itemType=4) {
    environment::ProtectedLoadedWitness witness={};
    witness.hand[0]=itemType;witness.hand[3]=hand;witness.hand[4]=9;
    witness.identityGeneration=7;witness.sourceRevision=19;witness.nativeOnGround=true;
    witness.sourceRecordToken=hand;
    return witness;
}
static void protectedLoadedSerialiseAliasProof(unsigned itemType=4) {
    EnvironmentItemObject a=protectedLoadedRow(41,"raw-a"),b=protectedLoadedRow(42,"raw-b");
    a.item.itemType=b.item.itemType=itemType;
    const environment::ProtectedLoadedWitness wa=serialiseWitness(1,itemType),wb=serialiseWitness(2,itemType);
    EnvironmentLoadedSourceDescriptor aa=a.loadedSource,ab=b.loadedSource,out={};
    strcpy(aa.instance,"saved-a");strcpy(ab.instance,"saved-b");
    // Native save can copy an unchanged zone without invoking any item serializer.
    environment::ProtectedLoadedSerialiseAliases copied;
    assert(copied.find(a,wa,&out) && environment::sameLoadedNative(out,a.loadedSource));
    environment::ProtectedLoadedWitness otherType=wa;otherType.hand[0]=itemType==4?2:4;
    assert(!copied.find(a,otherType,&out));
    environment::ProtectedLoadedSerialiseAliases wrongType;
    assert(!wrongType.add(a,a,otherType,otherType,aa));
    environment::ProtectedLoadedWitness missingRecord=wa;missingRecord.sourceRecordToken=0;
    assert(!copied.find(a,missingRecord,&out));
    assert(copied.beginObservation());
    assert(!copied.find(a,wa,&out)); // an incomplete capture cannot publish even a raw identity
    assert(copied.endObservation());
    copied.reject();assert(!copied.find(a,wa,&out));
    environment::ProtectedLoadedSerialiseAliases aliases;
    assert(aliases.add(a,a,wa,wa,aa));
    EnvironmentItemObject projectedA=a,projectedB=b;
    assert(aliases.find(a,wa,&projectedA.loadedSource));
    assert(aliases.find(b,wb,&projectedB.loadedSource));
    environment::Objects mixed; mixed[a.id]=projectedA;mixed[b.id]=projectedB;
    std::vector<EnvironmentItemObject> peer;peer.push_back(projectedB);peer.push_back(projectedA);
    peer[0].id=1;peer[1].id=2;
    assert(protectedLoadedIndex(peer,projectedA)==1 && protectedLoadedIndex(peer,projectedB)==0);
    assert(environment::uniqueProtectedLoadedHost(mixed,peer[0])==&mixed.find(b.id)->second);
    assert(environment::uniqueProtectedLoadedHost(mixed,peer[1])==&mixed.find(a.id)->second);
    assert(aliases.add(b,b,wb,wb,ab));
    assert(aliases.find(a,wa,&out) && environment::sameLoadedNative(out,aa));
    assert(aliases.find(b,wb,&out) && environment::sameLoadedNative(out,ab));
    assert(!strcmp(a.loadedSource.instance,"raw-a")); // no saved-original mutation
    assert(aliases.add(a,a,wa,wa,aa)); // repeated identical native observation is idempotent
    EnvironmentItemObject changed=a;changed.item.quantity=2;
    assert(!aliases.find(changed,wa,&out)); // UID alone never establishes a current semantic witness
    environment::ProtectedLoadedWitness stale=wa;++stale.sourceRevision;
    assert(aliases.find(a,stale,&out)); // unrelated zone changes only the global census revision
    stale=wa;++stale.sourceRecordToken;assert(!aliases.find(a,stale,&out)); // exact native reload revokes identity
    stale=wa;stale.sourceRecordToken=0;assert(!aliases.find(a,stale,&out));
    stale=wa;++stale.identityGeneration;assert(!aliases.find(a,stale,&out));
    stale=wa;stale.nativeOnGround=false;assert(!aliases.find(a,stale,&out));
    stale=wa;++stale.hand[4];assert(!aliases.find(a,stale,&out));
    environment::ProtectedLoadedSerialiseAliases mismatch;
    assert(!mismatch.add(a,changed,wa,wa,aa));
    assert(!mismatch.add(a,a,wa,wa,aa)); // failed captures cannot later recover partial authority
    environment::ProtectedLoadedSerialiseAliases reloaded;
    changed=a;strcpy(changed.loadedSource.instance,"reloaded-a");
    assert(!reloaded.add(a,changed,wa,wa,aa));
    environment::ProtectedLoadedSerialiseAliases sourceMismatch;
    EnvironmentLoadedSourceDescriptor wrong=aa;++wrong.zoneX;
    assert(!sourceMismatch.add(a,a,wa,wa,wrong));
    environment::ProtectedLoadedSerialiseAliases duplicateAlias;
    assert(duplicateAlias.add(a,a,wa,wa,aa));
    assert(!duplicateAlias.add(b,b,wb,wb,aa)); // two native hands cannot share one output identity
    assert(!duplicateAlias.find(a,wa,&out));
    environment::ProtectedLoadedSerialiseAliases duplicateRaw;
    assert(duplicateRaw.add(a,a,wa,wa,aa));
    assert(!duplicateRaw.add(a,a,wb,wb,ab)); // duplicate raw identity is not disambiguated by output UID
    environment::ProtectedLoadedSerialiseAliases contradictoryAlias;
    assert(contradictoryAlias.add(a,a,wa,wa,aa));
    assert(!contradictoryAlias.add(a,a,wa,wa,ab)); // one capture cannot choose the latest output UID
}
static void protectedLoadedSerialiseAliasOverflow() {
    environment::ProtectedLoadedSerialiseAliases aliases;
    EnvironmentItemObject object=protectedLoadedRow(1,"raw");
    EnvironmentLoadedSourceDescriptor alias=object.loadedSource,out={};
    for (unsigned i=0;i<ENVIRONMENT_ITEMS_MAX;++i) {
        std::sprintf(object.loadedSource.instance,"raw-%u",i);
        std::sprintf(alias.instance,"saved-%u",i);
        const environment::ProtectedLoadedWitness witness=serialiseWitness(i+1);
        assert(aliases.add(object,object,witness,witness,alias));
    }
    strcpy(object.loadedSource.instance,"overflow");strcpy(alias.instance,"overflow-saved");
    const environment::ProtectedLoadedWitness overflow=serialiseWitness(ENVIRONMENT_ITEMS_MAX+1);
    assert(!aliases.add(object,object,overflow,overflow,alias));
    strcpy(object.loadedSource.instance,"raw-0");
    assert(!aliases.find(object,serialiseWitness(1),&out)); // overflow revokes the whole capture
}
static void protectedLoadedSerialiseIncompleteObservation() {
    environment::ProtectedLoadedSerialiseAliases aliases;
    const EnvironmentItemObject object=protectedLoadedRow(1,"raw-a");
    const environment::ProtectedLoadedWitness witness=serialiseWitness(1);
    EnvironmentLoadedSourceDescriptor alias=object.loadedSource,out={};
    strcpy(alias.instance,"saved-a");
    assert(aliases.add(object,object,witness,witness,alias));
    assert(aliases.beginObservation());
    assert(!aliases.complete()); // a native original that throws never supplies After
    assert(!aliases.find(object,witness,&out)); // a prior row cannot certify an incomplete capture
    assert(aliases.endObservation());
    assert(aliases.complete());
    assert(aliases.find(object,witness,&out) && environment::sameLoadedNative(out,alias));
    assert(aliases.beginObservation());
    assert(!aliases.complete()); // unmatched positive Before blocks seal
    environment::ProtectedLoadedSerialiseAliases orphanAfter;
    assert(!orphanAfter.endObservation());
    assert(!orphanAfter.complete());
}
static environment::SerializedProceduralWitness proceduralSerialiseWitness(unsigned hand) {
    environment::SerializedProceduralWitness witness={};
    witness.hand[0]=4;witness.hand[1]=2;witness.hand[2]=3;witness.hand[3]=hand;witness.hand[4]=9;
    witness.identityGeneration=7;witness.environmentGeneration=11;witness.captureToken=19;
    witness.nativeOnGround=true;return witness;
}
static void proceduralBirthTimingDoesNotInventSavedIdentity() {
    // A positively witnessed native nest item can predate bootstrap without
    // having a zone-save output. It must remain publishable as a runtime row,
    // not acquire a fabricated saved UID or block the entire region's READY.
    assert(environment::runtimeProceduralBirthWithoutSavedOutput(8726,9000,10000,false));
    assert(environment::runtimeProceduralBirthWithoutSavedOutput(9000,9000,10000,false));
    assert(environment::runtimeProceduralBirthWithoutSavedOutput(9001,9000,10000,false));
    assert(!environment::runtimeProceduralBirthWithoutSavedOutput(8726,9000,10000,true));
    assert(!environment::runtimeProceduralBirthWithoutSavedOutput(9001,9000,10000,true));
    assert(!environment::runtimeProceduralBirthWithoutSavedOutput(0,9000,10000,false));
    assert(!environment::runtimeProceduralBirthWithoutSavedOutput(10001,9000,10000,false));
    assert(!environment::runtimeProceduralBirthWithoutSavedOutput(8726,10001,10000,false));
}
static void generatedNestSaveHandoff() {
    // Real bootstrap failure: a live standalone ITEM has no loaded UID
    // until the host's zone serializer writes it for the first time.
    EnvironmentItemObject raw=row(1,"42319-changes_otto.mod",10);
    raw.flags=172;raw.condition=raw.charges=raw.fullCharge=1;
    raw.rotationW=0.973961234f;raw.rotationX=-0.217502609f;raw.rotationZ=0.0639713556f;
    raw.persistentOwner.present=1;raw.persistentOwner.type=85;
    strcpy(raw.persistentOwner.sid,"native-nest");
    raw.persistentOwner.x=100;raw.persistentOwner.y=25;raw.persistentOwner.z=200;
    const environment::SerializedProceduralWitness witness=proceduralSerialiseWitness(1);
    const EnvironmentLoadedSourceDescriptor saved=protectedLoadedRow(1,"new-zone-uid").loadedSource;
    environment::SerializedProceduralAliases aliases;
    assert(aliases.add(raw,raw,witness,witness,saved));
    EnvironmentItemObject projected=raw;
    assert(aliases.find(raw,witness,&projected.loadedSource)==1);
    assert(environment::valid(projected) && !environment::mutableStandalone(projected));
    assert(environment::sameLoadedNative(projected.loadedSource,saved));
    EnvironmentItemObject changed=raw;changed.persistentOwner.z+=0.0001f;
    EnvironmentLoadedSourceDescriptor out={};
    assert(aliases.find(changed,witness,&out)==-1 && !out.present);
    assert(!aliases.add(raw,changed,witness,witness,saved));
    changed=raw;changed.persistentOwner.sid[0]=0;
    assert(!environment::valid(changed));
    changed=raw;changed.properOwner=raw.persistentOwner;
    assert(!environment::valid(changed));
}
static void serializedProceduralAliasProof() {
    const EnvironmentItemObject raw=row(1,"generated-cup",10);
    const environment::SerializedProceduralWitness witness=proceduralSerialiseWitness(1);
    const EnvironmentLoadedSourceDescriptor saved=protectedLoadedRow(1,"saved-generated").loadedSource;
    EnvironmentLoadedSourceDescriptor out=saved,empty={};
    environment::SerializedProceduralAliases aliases;
    assert(aliases.find(raw,witness,&out)==0 && !memcmp(&out,&empty,sizeof(out)));
    assert(aliases.add(raw,raw,witness,witness,saved));
    assert(aliases.add(raw,raw,witness,witness,saved)); // exact replay is idempotent
    assert(aliases.find(raw,witness,&out)==1 && !memcmp(&out,&saved,sizeof(out)));
    EnvironmentItemObject renumbered=raw;renumbered.id=99;
    assert(aliases.find(renumbered,witness,&out)==1); // native describe uses a placeholder row ID
    environment::SerializedProceduralWitness unrelated=proceduralSerialiseWitness(2);
    assert(aliases.find(raw,unrelated,&out)==0 && !memcmp(&out,&empty,sizeof(out)));
    EnvironmentItemObject aliasInput=raw;aliasInput.loadedSource=saved;
    assert(aliases.find(aliasInput,unrelated,&out)==-1 && !memcmp(&out,&empty,sizeof(out)));
    environment::SerializedProceduralWitness grounded=witness;grounded.nativeOnGround=false;
    environment::SerializedProceduralAliases onTable;
    assert(onTable.add(raw,raw,grounded,grounded,saved));
    assert(onTable.find(raw,grounded,&out)==1); // native caller independently proves world-space ownership
    assert(onTable.find(raw,witness,&out)==-1);
    aliases.clear();
    assert(aliases.valid() && aliases.find(raw,witness,&out)==0);
    environment::SerializedProceduralWitness next=witness;++next.captureToken;
    assert(aliases.add(raw,raw,next,next,saved));
    assert(aliases.find(raw,witness,&out)==-1); // retired save cannot reuse the new capture
    assert(aliases.find(raw,next,&out)==1);
    aliases.reject();assert(!aliases.valid());
    assert(aliases.find(raw,next,&out)==-1 && !memcmp(&out,&empty,sizeof(out)));
    assert(!aliases.add(raw,raw,next,next,saved));
    aliases.clear();assert(aliases.add(raw,raw,witness,witness,saved));
}
static void serializedProceduralDescriptorChanges() {
    const EnvironmentItemObject raw=row(1,"generated-cup",10);
    const environment::SerializedProceduralWitness witness=proceduralSerialiseWitness(1);
    const EnvironmentLoadedSourceDescriptor saved=protectedLoadedRow(1,"saved-generated").loadedSource;
    EnvironmentItemObject changes[14];
    for (unsigned i=0;i<14;++i) changes[i]=raw;
    strcpy(changes[0].item.stringID,"other-recipe");
    strcpy(changes[1].item.material,"steel");
    strcpy(changes[2].item.manufacturer,"other-maker");
    ++changes[3].item.quantity;--changes[4].item.quality;--changes[5].item.level;
    changes[6].condition-=0.0001f;changes[7].charges+=0.0001f;
    changes[8].fullCharge+=0.0001f;changes[9].flags^=ENV_VISIBLE;
    changes[10].x+=0.0001f;changes[11].rotationX+=0.00001f;
    changes[12].parent.present=1;changes[12].parent.type=0;strcpy(changes[12].parent.sid,"table");
    ++changes[13].floor;
    for (unsigned i=0;i<14;++i) {
        assert(environment::valid(changes[i]));
        environment::SerializedProceduralAliases aliases;
        assert(aliases.add(raw,raw,witness,witness,saved));
        EnvironmentLoadedSourceDescriptor out=saved,empty={};
        assert(aliases.find(changes[i],witness,&out)==-1 && !memcmp(&out,&empty,sizeof(out)));
        assert(!aliases.add(raw,changes[i],witness,witness,saved));
        assert(!aliases.valid() && aliases.find(raw,witness,&out)==-1);
    }
}
static void serializedProceduralWitnessChanges() {
    const EnvironmentItemObject raw=row(1,"generated-cup",10);
    const environment::SerializedProceduralWitness witness=proceduralSerialiseWitness(1);
    const EnvironmentLoadedSourceDescriptor saved=protectedLoadedRow(1,"saved-generated").loadedSource;
    environment::SerializedProceduralWitness changes[12];
    for (unsigned i=0;i<12;++i) changes[i]=witness;
    for (unsigned i=0;i<5;++i) ++changes[i].hand[i];
    ++changes[5].identityGeneration;++changes[6].environmentGeneration;++changes[7].captureToken;
    changes[8].nativeOnGround=false;changes[9].identityGeneration=0;
    changes[10].environmentGeneration=0;changes[11].captureToken=0;
    for (unsigned i=0;i<12;++i) {
        environment::SerializedProceduralAliases aliases;
        assert(!aliases.add(raw,raw,witness,changes[i],saved) && !aliases.valid());
        aliases.clear();assert(aliases.add(raw,raw,witness,witness,saved));
        EnvironmentLoadedSourceDescriptor out={};
        // A different full native allocation is absent, not matched by recipe.
        // Serial reuse of the known slot, or a changed capture/lifetime, contradicts it.
        assert(aliases.find(raw,changes[i],&out)==(i<4 ? 0 : -1));
    }
    for (unsigned i=9;i<12;++i) {
        environment::SerializedProceduralAliases aliases;
        assert(!aliases.add(raw,raw,changes[i],changes[i],saved));
    }
    environment::SerializedProceduralWitness emptyHand=witness;emptyHand.hand[3]=emptyHand.hand[4]=0;
    environment::SerializedProceduralAliases aliases;
    assert(!aliases.add(raw,raw,emptyHand,emptyHand,saved));
    environment::SerializedProceduralWitness wrongKind=witness;wrongKind.hand[0]=2;
    aliases.clear();
    assert(!aliases.add(raw,raw,wrongKind,wrongKind,saved));
    const unsigned unsupportedKinds[]={3,46};
    for (unsigned i=0;i<2;++i) {
        const unsigned kind=unsupportedKinds[i];
        EnvironmentItemObject unsupported=raw;unsupported.item.itemType=kind;
        assert(environment::valid(unsupported));
        environment::SerializedProceduralWitness unsupportedWitness=witness;unsupportedWitness.hand[0]=kind;
        aliases.clear();
        assert(!aliases.add(unsupported,unsupported,unsupportedWitness,unsupportedWitness,saved));
    }
}
static void serializedProceduralSourceAndIdentityConflicts() {
    const EnvironmentItemObject raw=row(1,"generated-cup",10);
    const environment::SerializedProceduralWitness witness=proceduralSerialiseWitness(1);
    const environment::SerializedProceduralWitness other=proceduralSerialiseWitness(2);
    const EnvironmentLoadedSourceDescriptor saved=protectedLoadedRow(1,"saved-generated").loadedSource;
    EnvironmentLoadedSourceDescriptor another=saved;strcpy(another.instance,"saved-other");
    EnvironmentItemObject loaded=raw;loaded.loadedSource=saved;
    EnvironmentItemObject grouped=raw;grouped.group.present=grouped.group.occupied=1;
    strcpy(grouped.group.sid,"placement");strcpy(grouped.group.source,"zone");
    strcpy(grouped.group.instance,"group");grouped.group.x=raw.x;grouped.group.rotationW=1;
    assert(environment::valid(loaded) && environment::valid(grouped));
    EnvironmentItemObject rejected[5]={loaded,grouped,raw,raw,raw};
    rejected[2].item.equipped=1;rejected[3].item.parentIdx=1;rejected[4].item.locked=1;
    for (unsigned i=0;i<5;++i) {
        environment::SerializedProceduralAliases aliases;
        assert(!aliases.add(rejected[i],rejected[i],witness,witness,saved));
        assert(!aliases.valid());
    }
    EnvironmentLoadedSourceDescriptor bad[4]={saved,saved,saved,saved};
    memset(&bad[0],0,sizeof(bad[0]));strcpy(bad[1].source,"not-a-zone.zone");
    ++bad[2].zoneX;bad[3].instance[0]=0;
    for (unsigned i=0;i<4;++i) {
        environment::SerializedProceduralAliases aliases;
        assert(!aliases.add(raw,raw,witness,witness,bad[i]) && !aliases.valid());
    }
    environment::SerializedProceduralAliases collision;
    assert(collision.add(raw,raw,witness,witness,saved));
    assert(!collision.add(raw,raw,other,other,saved)); // distinct hand, same saved identity
    EnvironmentLoadedSourceDescriptor out={};assert(collision.find(raw,witness,&out)==-1);
    collision.clear();assert(collision.add(raw,raw,witness,witness,saved));
    assert(!collision.add(raw,raw,witness,witness,another)); // conflicting replay
    collision.clear();assert(collision.add(raw,raw,witness,witness,saved));
    environment::SerializedProceduralWitness reused=witness;++reused.hand[4];
    assert(!collision.add(raw,raw,reused,reused,another)); // native slot reused
    collision.clear();assert(collision.add(raw,raw,witness,witness,saved));
    environment::SerializedProceduralWitness newScope=other;++newScope.captureToken;
    assert(!collision.add(raw,raw,newScope,newScope,another)); // no mixed save scopes
}
static void serializedProceduralAliasOverflow() {
    environment::SerializedProceduralAliases aliases;
    const EnvironmentItemObject raw=row(1,"generated-cup",10);
    EnvironmentLoadedSourceDescriptor saved=protectedLoadedRow(1,"saved").loadedSource,out={};
    for (unsigned i=0;i<ENVIRONMENT_ITEMS_MAX;++i) {
        std::sprintf(saved.instance,"saved-%u",i);
        const environment::SerializedProceduralWitness witness=proceduralSerialiseWitness(i+1);
        assert(aliases.add(raw,raw,witness,witness,saved));
    }
    const environment::SerializedProceduralWitness overflow=proceduralSerialiseWitness(ENVIRONMENT_ITEMS_MAX+1);
    strcpy(saved.instance,"overflow");
    assert(!aliases.add(raw,raw,overflow,overflow,saved) && !aliases.valid());
    assert(aliases.find(raw,proceduralSerialiseWitness(1),&out)==-1);
}
static void protectedLoadedReadbackFreshness(unsigned itemType=4) {
    environment::ProtectedLoadedWitness before={};
    before.hand[0]=itemType;before.hand[1]=2;before.hand[2]=3;before.hand[3]=4;before.hand[4]=5;
    before.identityGeneration=7;before.sourceRevision=19;before.nativeOnGround=true;
    environment::ProtectedLoadedWitness after=before;
    assert(environment::protectedLoadedReadbackCurrent(before,after,7,19));
    for (unsigned i=0;i<5;++i) {
        after=before;++after.hand[i];
        assert(!environment::protectedLoadedReadbackCurrent(before,after,7,19));
    }
    after=before;++after.identityGeneration;
    assert(!environment::protectedLoadedReadbackCurrent(before,after,7,19));
    after=before;++after.sourceRevision;
    assert(!environment::protectedLoadedReadbackCurrent(before,after,7,19));
    after=before;after.nativeOnGround=false;
    assert(!environment::protectedLoadedReadbackCurrent(before,after,7,19));
    assert(!environment::protectedLoadedReadbackCurrent(before,before,8,19));
    assert(!environment::protectedLoadedReadbackCurrent(before,before,7,20));
    before.sourceRevision=0;
    assert(!environment::protectedLoadedReadbackCurrent(before,before,7,0));
    before.sourceRevision=19;before.identityGeneration=0;
    assert(!environment::protectedLoadedReadbackCurrent(before,before,0,19));
    before.identityGeneration=7;before.hand[3]=before.hand[4]=0;
    assert(!environment::protectedLoadedReadbackCurrent(before,before,7,19));
    before.hand[3]=4;after=before;
    EnvironmentItemObject local=row(1,"world-dish",10);
    local.item.itemType=itemType;
    local.loadedSource.present=1;local.loadedSource.zoneX=20;local.loadedSource.zoneZ=32;
    strcpy(local.loadedSource.source,"zone.20.32.zone");
    strcpy(local.loadedSource.instance,"local-saved-uid");
    EnvironmentLoadedSourceDescriptor hostSource=local.loadedSource;
    strcpy(hostSource.instance,"host-saved-uid");
    EnvironmentItemObject projected={};
    assert(environment::projectProtectedLoadedReadback(local,local,before,after,7,19,41,hostSource,projected));
    assert(projected.id==41 && !strcmp(projected.loadedSource.instance,"host-saved-uid"));
    assert(projected.x==10 && projected.item.quantity==1 && !strcmp(projected.item.stringID,"world-dish"));
    assert(!strcmp(local.loadedSource.instance,"local-saved-uid")); // raw provenance is immutable
    EnvironmentItemObject fresh=local;strcpy(fresh.loadedSource.instance,"reloaded-local-uid");
    assert(!environment::projectProtectedLoadedReadback(local,fresh,before,after,7,19,41,hostSource,projected));
    fresh=local;fresh.charges=1;
    assert(!environment::projectProtectedLoadedReadback(local,fresh,before,after,7,19,41,hostSource,projected));
    assert(!environment::projectProtectedLoadedReadback(local,local,before,after,7,20,41,hostSource,projected));
    ++hostSource.zoneX;
    assert(!environment::projectProtectedLoadedReadback(local,local,before,after,7,19,41,hostSource,projected));
}
#ifdef KENSHICOOP_HARNESS
static void protectedLoadedHandoffEvidence(unsigned itemType=4) {
    // A blocked region loses its runtime HOST alias. The same untouched JOIN
    // physical record must still map through its saved local UID, not HOST UID.
    EnvironmentItemObject canonical=protectedLoadedRow(41,"host-canonical-uid");
    canonical.item.itemType=itemType;
    EnvironmentLoadedSourceDescriptor local=canonical.loadedSource;
    std::memset(local.instance,0,sizeof(local.instance));
    strcpy(local.instance,"join-native-uid");
    EnvironmentItemObject raw=canonical;raw.id=1;raw.loadedSource=local;
    const environment::ProtectedLoadedWitness before=serialiseWitness(5,itemType);
    environment::ProtectedLoadedWitness current=before;current.sourceRevision=20;
    EnvironmentItemObject evidence={};
    assert(environment::projectProtectedLoadedHandoffEvidence(
        canonical,local,raw,local,before,current,7,20,evidence));
    assert(evidence.id==41 && environment::same(evidence,canonical));
    assert(environment::nativeFingerprint(evidence)==environment::nativeFingerprint(canonical));
    assert(strcmp(raw.loadedSource.instance,canonical.loadedSource.instance));
    assert(!strcmp(raw.loadedSource.instance,"join-native-uid") && before.sourceRevision==19);
    assert(environment::projectProtectedLoadedHandoffEvidence(
        canonical,local,raw,local,before,before,7,19,evidence));
    assert(!environment::projectProtectedLoadedHandoffEvidence(
        canonical,local,raw,local,before,current,7,19,evidence));
    assert(!environment::projectProtectedLoadedHandoffEvidence(
        canonical,local,raw,local,current,before,7,19,evidence));
    assert(!environment::projectProtectedLoadedHandoffEvidence(
        canonical,local,raw,local,before,current,7,21,evidence));
    assert(!environment::projectProtectedLoadedHandoffEvidence(
        canonical,local,raw,local,before,current,8,20,evidence));
    for (unsigned field=0;field<9;++field) {
        environment::ProtectedLoadedWitness changed=current;
        if (field<5) ++changed.hand[field];
        if (field==5) ++changed.identityGeneration;
        if (field==6) ++changed.sourceRecordToken;
        if (field==7) changed.sourceRecordToken=0;
        if (field==8) changed.nativeOnGround=false;
        assert(!environment::projectProtectedLoadedHandoffEvidence(
            canonical,local,raw,local,before,changed,7,20,evidence));
    }
    environment::ProtectedLoadedWitness invalid=before;invalid.sourceRevision=0;
    assert(!environment::projectProtectedLoadedHandoffEvidence(
        canonical,local,raw,local,invalid,current,7,20,evidence));
    invalid=before;invalid.sourceRecordToken=0;
    current=invalid;current.sourceRevision=20;
    assert(!environment::projectProtectedLoadedHandoffEvidence(
        canonical,local,raw,local,invalid,current,7,20,evidence));
    // Tabletop roots may report onGround()==false; the exact value must persist.
    invalid=before;invalid.nativeOnGround=false;current=invalid;current.sourceRevision=20;
    assert(environment::projectProtectedLoadedHandoffEvidence(
        canonical,local,raw,local,invalid,current,7,20,evidence));
    current=before;current.sourceRevision=20;
    for (unsigned field=0;field<8;++field) {
        EnvironmentItemObject changed=raw;
        if (field==0) ++changed.item.quantity;
        if (field==1) changed.flags^=ENV_FIXED;
        if (field==2) changed.charges=1;
        if (field==3) changed.x+=0.001f; // native tolerance is not exact evidence
        if (field==4) changed.parent.present=1;
        if (field==5) strcpy(changed.item.manufacturer,"changed-maker");
        if (field==6) strcpy(changed.loadedSource.instance,"another-join-uid");
        if (field==7) strcpy(changed.loadedSource.source,"another-zone-source");
        assert(!environment::projectProtectedLoadedHandoffEvidence(
            canonical,local,changed,local,before,current,7,20,evidence));
    }
    EnvironmentLoadedSourceDescriptor changedLocal=local;
    strcpy(changedLocal.instance,"another-join-uid");
    EnvironmentItemObject changedRaw=raw;changedRaw.loadedSource=changedLocal;
    assert(!environment::projectProtectedLoadedHandoffEvidence(
        canonical,local,changedRaw,changedLocal,before,current,7,20,evidence));
    assert(!environment::projectProtectedLoadedHandoffEvidence(
        canonical,changedLocal,raw,local,before,current,7,20,evidence));
    changedLocal=local;++changedLocal.zoneX;changedRaw=raw;changedRaw.loadedSource=changedLocal;
    assert(!environment::projectProtectedLoadedHandoffEvidence(
        canonical,changedLocal,changedRaw,changedLocal,before,current,7,20,evidence));
}
#endif
static void loadedSerialiseZoneNamespace() {
    EnvironmentLoadedSourceDescriptor source={};
    source.present=1;source.zoneX=20;source.zoneZ=32;
    strcpy(source.source,"zone.20.32.zone");
    strcpy(source.instance,"111720-zone20.32-INGAME");
    const char correct[]="zone20.32",wrongZone[]="zone21.32";
    assert(environment::loadedSerialiseZoneMatches(source,correct,sizeof(correct)-1));
    assert(!environment::loadedSerialiseZoneMatches(source,wrongZone,sizeof(wrongZone)-1));
    assert(!environment::loadedSerialiseZoneMatches(source,source.source,strlen(source.source)));
    ++source.zoneX;
    assert(!environment::loadedSerialiseZoneMatches(source,correct,sizeof(correct)-1));
    memset(&source,0,sizeof(source));source.present=1;
    strcpy(source.source,"zone.0.0.zone");strcpy(source.instance,"1-zone0.0-INGAME");
    assert(environment::loadedSerialiseZoneMatches(source,"zone0.0",7));
    source.zoneX=source.zoneZ=63;
    memset(source.source,0,sizeof(source.source));strcpy(source.source,"zone.63.63.zone");
    assert(environment::loadedSerialiseZoneMatches(source,"zone63.63",9));
    ++source.zoneX;
    assert(!environment::loadedSerialiseZoneMatches(source,"zone63.63",9));
}
static void pickupSourceAfterimages() {
    EnvironmentItemObject loaded=protectedLoadedRow(41,"saved-pickup");
    environment::Objects observed;observed[loaded.id]=loaded;
    assert(environment::pickupSourceValid(loaded));
    assert(environment::pickupSourceAfterimage(observed,loaded,false));
    assert(!environment::pickupSourceAfterimage(observed,loaded,true));
    observed.erase(loaded.id);
    assert(environment::pickupSourceAfterimage(observed,loaded,true));
    assert(!environment::pickupSourceAfterimage(observed,loaded,false));
    // An ID change cannot hide the exact saved source, even with altered state.
    EnvironmentItemObject sameSource=loaded;sameSource.id=99;sameSource.item.quantity=2;
    observed[99]=sameSource;
    assert(!environment::pickupSourceAfterimage(observed,loaded,true));
    observed.clear();
    EnvironmentItemObject unrelated=protectedLoadedRow(42,"unrelated-saved-neighbor");
    observed[42]=unrelated;
    assert(environment::pickupSourceAfterimage(observed,loaded,true));
    assert(!environment::mutableStandalone(unrelated)); // absence grants no general mutation
    EnvironmentItemObject group=row(7,"native-cup",10);
    group.group.present=group.group.occupied=1;group.group.rotationW=1;
    group.group.x=group.x;
    strcpy(group.group.sid,"group");strcpy(group.group.source,"zone");
    strcpy(group.group.instance,"slot");
    assert(environment::pickupSourceValid(group));
    assert(!environment::runtimePickupSource(group) && !environment::relocatablePickupSource(group));
    EnvironmentItemObject groupAlias=group;groupAlias.id=99;
    assert(environment::samePickupSourceKey(group,groupAlias));
    assert(!environment::samePickupSourceKey(loaded,group));
    observed.clear();observed[7]=group;
    assert(environment::pickupSourceAfterimage(observed,group,false));
    assert(!environment::pickupSourceAfterimage(observed,group,true));
    observed[7].group.occupied=0;memset(&observed[7].item,0,sizeof(group.item));
    observed[7].condition=observed[7].charges=observed[7].fullCharge=0;observed[7].flags=0;
    assert(environment::pickupSourceAfterimage(observed,group,true));
    observed.clear();
    assert(!environment::pickupSourceAfterimage(observed,group,true)); // a root cannot vanish
    InvXferPacket commit={};commit.operation=INV_OP_WORLD_PICKUP;commit.ownerId=3;
    commit.dType=1;commit.dIndex=91;commit.dSerial=2;
    assert(environment::pickupCommitRecipient(commit,0,3));
    assert(!environment::pickupCommitRecipient(commit,3,3)); // payload is not authentication
    assert(!environment::pickupCommitRecipient(commit,0,1)); // not the requester/other observer
    assert(!environment::pickupCommitRecipient(commit,0,0));
    // Destination actor remains independently resolved: HOST/peer1 actors both
    // address observer3. No target-peer inference from any actor hand word.
    commit.dContainer=0;assert(environment::pickupCommitRecipient(commit,0,3));
    commit.dContainer=1;assert(environment::pickupCommitRecipient(commit,0,3));
    commit.operation=INV_OP_TRANSFER;assert(!environment::pickupCommitRecipient(commit,0,3));
}
// A post-save birth is process-local evidence, not a fabricated saved UID.
// The conservation journal must reject wire shape alone and every other birth.
static void runtimePickupNativeConservation() {
    const EnvironmentItemObject source=row(86,"post-save-loose",10);
    int nativeObject=0,otherObject=0;
    environment::RuntimeProceduralWitness physical={};
    physical.hand[0]=4;physical.hand[1]=3;physical.hand[2]=2;physical.hand[3]=91;physical.hand[4]=7;
    physical.identityGeneration=5;physical.environmentGeneration=6;
    physical.worldToken=42;physical.birthRevision=21;physical.load=7;
    physical.object=&nativeObject;physical.nativeOnGround=true;
    InvItemEntry before=row(1,"owned-kit",0).item;
    InvItemEntry after[2]={before,source.item};
    environment::PickupNativeConservation move;
    environment::RuntimeProceduralWitness absent={};
    assert(!move.bind(source,absent,&before,1)); // valid wire row is not native birth authority
    assert(move.bind(source,physical,&before,1,true));
    assert(move.bind(source,physical,&before,1,true));
    EnvironmentItemObject changed=source;++changed.id;
    assert(!move.bind(changed,physical,&before,1,true)); // identical leaves do not share canonical IDs
    changed=source;++changed.item.quantity;
    assert(!move.bind(changed,physical,&before,1,true));
    InvItemEntry changedBefore=before;++changedBefore.quantity;
    assert(!move.bind(source,physical,&changedBefore,1,true));
    for (unsigned field=0;field<20;++field) {
        environment::RuntimeProceduralWitness stale=physical;
        switch (field) {
        case 0: ++stale.hand[0];break;
        case 1: ++stale.hand[1];break;
        case 2: ++stale.hand[2];break;
        case 3: ++stale.hand[3];break;
        case 4: ++stale.hand[4];break;
        case 5: ++stale.identityGeneration;break;
        case 6: ++stale.environmentGeneration;break;
        case 7: ++stale.worldToken;break;
        case 8: ++stale.birthRevision;break;
        case 9: ++stale.load;break;
        case 10: stale.object=&otherObject;break;
        case 11: stale.nativeOnGround=false;break;
        case 12: stale.identityGeneration=0;break;
        case 13: stale.environmentGeneration=0;break;
        case 14: stale.worldToken=0;break;
        case 15: stale.birthRevision=0;break;
        case 16: stale.load=0;break;
        case 17: stale.object=0;break;
        case 18: stale.hand[0]=0;break;
        case 19: stale.hand[3]=stale.hand[4]=0;break;
        }
        assert(!move.matches(stale) && !move.attempt(stale));
        assert(!move.bind(source,stale,&before,1,true));
        if (field>=12) {
            environment::PickupNativeConservation invalid;
            assert(!invalid.bind(source,stale,&before,1));
        }
    }
    environment::RuntimeProceduralWitness fixed=physical;fixed.nativeOnGround=false;
    environment::PickupNativeConservation fixedMove;
    assert(fixedMove.bind(source,fixed,&before,1) && fixedMove.attempt(fixed));
    assert(fixedMove.observe(after,2,true)); // positive physical table/camp birth need not be on ground
    const EnvironmentItemObject loaded=protectedLoadedRow(41,"saved-source");
    environment::ProtectedLoadedWitness saved=serialiseWitness(5);
    environment::PickupNativeConservation loadedMove;
    assert(loadedMove.bind(loaded,saved,&before,1));
    assert(!loadedMove.matches(physical) && !loadedMove.attempt(physical));
    assert(!loadedMove.bind(source,physical,&before,1));
    assert(!move.matches(saved) && !move.attempt(saved));
    assert(!move.bind(loaded,saved,&before,1));
    environment::PickupNativeConservation wrongKind;
    assert(!wrongKind.bind(loaded,physical,&before,1));
    assert(!wrongKind.bind(source,saved,&before,1));
    EnvironmentItemObject unsupported=source;unsupported.item.itemType=46;
    assert(!wrongKind.bind(unsupported,physical,&before,1));
    assert(!move.observe(after,2,true)); // no observation before the one native attempt
    assert(move.attempt(physical) && !move.attempt(physical));
    assert(!move.bind(source,physical,&before,1,true));
    assert(!move.observe(after,2,false)); // actor delta is not global source absence
    assert(!move.observe(&before,1,true)); // source absence is not actor conservation
    after[0].quantity=2;assert(!move.observe(after,2,true));
    after[0]=before;after[1].quantity=2;assert(!move.observe(after,2,true));
    after[1]=source.item;
    assert(move.observe(after,2,true) && move.proven());
    assert(after[0].quantity==1 && after[1].quantity==1);
    assert(move.preservesOwnedKit(&before,1) && move.preservesOwnedKit(after,2));
    assert(!move.preservesOwnedKit(&after[1],1));
    assert(!move.attempt(physical)); // replay cannot perform another native move
    move.finishCheckpoint();
    assert(move.proven() && !move.attempt(physical));
}
static void runtimePickupAfterimagesAndHistory() {
    const EnvironmentItemObject source=row(86,"post-save-loose",10);
    EnvironmentItemObject neighbor=source;neighbor.id=87;
    assert(environment::runtimePickupSource(source) && environment::relocatablePickupSource(source));
    assert(environment::samePickupSourceKey(source,source));
    assert(!environment::samePickupSourceKey(source,neighbor));
    EnvironmentItemObject zero=source;zero.id=0;
    assert(!environment::samePickupSourceKey(zero,zero));
    EnvironmentItemObject unsupported=source;unsupported.item.itemType=46;
    assert(environment::valid(unsupported) && !environment::pickupSourceValid(unsupported));
    const EnvironmentItemObject loaded=protectedLoadedRow(41,"saved-source");
    EnvironmentItemObject savedAlias=loaded;savedAlias.id=99;
    assert(environment::relocatablePickupSource(loaded) && !environment::runtimePickupSource(loaded));
    assert(environment::samePickupSourceKey(loaded,savedAlias));
    assert(!environment::samePickupSourceKey(source,loaded));
    environment::Objects original,current,out;
    original[source.id]=source;original[neighbor.id]=neighbor;
    assert(environment::pickupSourceAfterimage(original,source,false));
    assert(!environment::pickupSourceAfterimage(original,source,true));
    current[neighbor.id]=neighbor;
    assert(environment::pickupSourceAfterimage(current,source,true));
    assert(!environment::pickupSourceAfterimage(current,source,false));
    assert(!environment::pickupSourceAfterimage(current,neighbor,true));
    environment::PickupCatalogueHistory history;
    assert(history.remember(8,original) && history.remember(9,current));
    assert(history.sourceAt(8,environment::digest(original),86));
    assert(!history.sourceAt(9,environment::digest(current),86));
    assert(!history.sourceAt(8,environment::digest(current),86));
    EnvironmentItemObject retained={};
    assert(history.sourceAbsent(8,environment::digest(original),86,current,retained) && retained.id==86);
    assert(!history.sourceAbsent(8,environment::digest(original),87,current,retained));
    assert(!history.removalRevoked(8,environment::digest(original),86,current));
    assert(history.removalRevoked(8,environment::digest(original),87,current));
    InvXferPacket grant={};grant.operation=INV_OP_WORLD_PICKUP;
    grant.sourceRevision=8;grant.worldDigest=environment::digest(original);grant.worldObjectId=86;
    grant.quantity=1;grant.itemType=4;grant.quality=10000;grant.level=255;
    strcpy(grant.stringID,"post-save-loose");
    assert(environment::pickupHistoricalSource(history,current,9,grant,retained) && retained.id==86);
    assert(!environment::pickupHistoricalSource(history,current,8,grant,retained));
    ++grant.quantity;assert(!environment::pickupHistoricalSource(history,current,9,grant,retained));--grant.quantity;
    environment::Objects collision=current;collision[86]=loaded;collision[86].id=86;
    assert(!environment::pickupSourceAfterimage(collision,source,true));
    assert(!environment::pickupSourceAfterimage(collision,source,false));
    assert(!history.sourceAbsent(8,environment::digest(original),86,collision,retained));
    assert(!environment::pickupHistoricalSource(history,collision,9,grant,retained));
    collision[86]=source;collision[86].item.quantity=2;
    assert(!history.sourceAbsent(8,environment::digest(original),86,collision,retained));
    assert(history.removalRevoked(8,environment::digest(original),86,collision));
    assert(!history.remember(8,collision)); // no rewriting an authenticated runtime beforeimage
    environment::Objects empty;
    environment::PickupCatalogueHistory reverse;
    assert(reverse.remember(10,empty) && reverse.remember(9,current) && reverse.remember(8,original));
    assert(reverse.materialize(8,environment::digest(original),out) && out.size()==2 && out.count(86) && out.count(87));
    assert(reverse.materialize(9,environment::digest(current),out) && out.size()==1 && out.count(87));
    assert(reverse.materialize(10,environment::digest(empty),out) && out.empty());
    assert(reverse.sourceAbsent(8,environment::digest(original),86,current,retained) && retained.id==86);
    assert(!reverse.sourceAbsent(8,environment::digest(original),87,current,retained));
}
// These are the production journals consumed by ENV/Replicator, not a model
// of the SDK. Native insertion/readback itself still needs a real game proof.
static void pickupObserverRecoveryAndIncarnations() {
    for (unsigned actorOwner=0;actorOwner<2;++actorOwner) {
        environment::PickupObserverScopes observers;
        assert(observers.needs(2,7,3));
        observers.sent(2,7,3,90);
        assert(!observers.needs(2,7,3));
        assert(!observers.acknowledge(2,89));
        observers.retire(2);
        assert(observers.needs(2,7,3)); // same-load reconnect must get a fresh actor checkpoint
        observers.sent(2,7,3,91);
        assert(observers.acknowledge(2,91));
        observers.sent(2,7,3,91,10,123);
        assert(!observers.needs(2,7,3,10,123));
        assert(observers.needs(2,7,3,11,123));
        assert(observers.needs(2,7,3,10,124));
        observers.sent(2,7,3,91,11,124); // unchanged native image reuses the real checkpoint
        assert(observers.acknowledge(2,91) && !observers.needs(2,7,3,11,124));
        assert(observers.needs(2,7,4)); // region reload is a new physical scope
        InvXferPacket request={};request.operation=INV_OP_WORLD_PICKUP;
        request.ownerId=actorOwner;request.dType=1;request.dContainer=actorOwner;
        request.dIndex=100+actorOwner;request.dSerial=1;request.worldToken=42;
        InvXferPacket grant={};
        assert(environment::pickupReplicaCommand(request,2,7,4,92,grant));
        assert(grant.ownerId==2 && grant.dContainer==actorOwner && grant.dIndex==100+actorOwner);
        assert(grant.worldScopeId==4 && grant.actorRevision==92 && grant.xferId==92);
    }
    const EnvironmentItemObject source=protectedLoadedRow(41,"host-source");
    environment::ProtectedLoadedWitness physical=serialiseWitness(5);
    environment::PickupNativeConservation move;
    InvItemEntry before=row(1,"owned-newer-kit",0).item,after[2]={before,source.item};
    assert(move.bind(source,physical,&before,1));
    InvItemEntry changedBefore=before;changedBefore.quantity=2;
    assert(!move.bind(source,physical,&changedBefore,1)); // frozen actor beforeimage is immutable too
    assert(move.attempt(physical));
    assert(!move.attempt(physical)); // lost WORLD_AFTER never retries SDK insertion
    assert(!move.observe(after,2,false));
    assert(move.observe(after,2,true));
    assert(move.proven() && move.matches(physical));
    assert(!move.attempt(physical)); // completed old-scope command is still single-use
    environment::ProtectedLoadedWitness reloaded=physical;++reloaded.sourceRecordToken;
    assert(!move.matches(reloaded)); // same saved UID/hand is not the same loaded record
    environment::PickupNativeConservation fresh;
    assert(fresh.bind(source,reloaded,&before,1) && fresh.attempt(reloaded));
    assert(fresh.observe(after,2,true));
    assert(after[0].quantity==before.quantity && after[1].quantity==source.item.quantity);
    EnvironmentItemObject conflict=source;conflict.item.quantity=2;
    assert(!move.bind(conflict,physical,&before,1)); // immutable admitted source cannot change
    after[0].quantity=2;
    environment::PickupNativeConservation wrongActor;
    assert(wrongActor.bind(source,physical,&before,1) && wrongActor.attempt(physical));
    assert(!wrongActor.observe(after,2,true)); // source absence alone is never conservation
    // Historical native conservation is an observed fact, not a demand that
    // later real trades/use reproduce an old actor kit. Final native checkpoint
    // equivalence is separately required against fresh HOST truth.
    assert(move.observe(after,2,true));
    assert(!inventory_transaction::equivalentCheckpoint(&before,1,after,2));
    environment::PickupNativeConservation owned;
    after[0]=before;
    assert(owned.bind(source,physical,&before,1,true) && owned.attempt(physical));
    assert(owned.observe(after,2,true));
    assert(owned.preservesOwnedKit(&before,1) && owned.preservesOwnedKit(after,2));
    assert(!owned.preservesOwnedKit(&after[1],1)); // fresh authority cannot erase an unrelated owned kit
    assert(after[1].quantity==source.item.quantity);
    owned.finishCheckpoint();
    assert(owned.proven() && !owned.preservesOwnedKit(&before,1) && !owned.attempt(physical));
}
static void pickupLateCatalogueHistory() {
    environment::PickupCatalogueHistory history;
    environment::Objects original,current,out;
    original[41]=protectedLoadedRow(41,"first-source");
    original[42]=protectedLoadedRow(42,"second-source");original[42].x+=20;
    assert(history.remember(8,original));
    current=original;current.erase(41);
    assert(history.remember(9,current));
    current.erase(42);
    assert(history.remember(10,current));
    assert(history.materialize(8,environment::digest(original),out) && out.size()==2);
    assert(out.find(41)!=out.end() && out.find(42)!=out.end());
    assert(history.materialize(10,environment::digest(current),out) && out.empty());
    environment::Objects conflict=original;conflict[41].item.quantity=2;
    assert(!history.remember(8,conflict)); // retry cannot rewrite original before catalogue
    assert(history.materialize(8,environment::digest(original),out) && out[41].item.quantity==1);
    assert(!history.materialize(8,environment::digest(conflict),out));
    EnvironmentItemObject authority={};
    assert(history.sourceAbsent(8,environment::digest(original),41,current,authority));
    assert(authority.id==41 && authority.item.quantity==1);
    assert(!history.sourceAbsent(8,environment::digest(original),41,original,authority));
    environment::Objects dropped=current;
    EnvironmentItemObject reappeared=original[41];reappeared.id=99;reappeared.x+=5;reappeared.item.quantity=2;
    dropped[99]=reappeared;
    assert(!history.sourceAbsent(8,environment::digest(original),41,dropped,authority));
    assert(history.removalRevoked(8,environment::digest(original),41,dropped));
    assert(!history.removalRevoked(8,environment::digest(original),41,current));
    assert(!history.removalRevoked(7,environment::digest(original),41,dropped)); // unknown history cannot retire a grant
    // An old region scope may have seen a newer live pickup first. Historical
    // backfill must preserve every later authenticated catalogue, not demand a
    // fresh full catalogue copy for each observer/operation.
    environment::PickupCatalogueHistory reverse;
    environment::Objects second=original;second.erase(41);
    assert(reverse.remember(10,current) && reverse.remember(9,second) && reverse.remember(8,original));
    assert(reverse.materialize(10,environment::digest(current),out) && out.empty());
    assert(reverse.materialize(9,environment::digest(second),out) && out.size()==1 && out.count(42));
    assert(reverse.materialize(8,environment::digest(original),out) && out.size()==2);
    environment::Objects earlier=original;earlier[41].item.quantity=2;
    assert(reverse.remember(7,earlier) && reverse.remember(6,second));
    assert(reverse.materialize(7,environment::digest(earlier),out) && out[41].item.quantity==2);
    assert(reverse.materialize(8,environment::digest(original),out) && out[41].item.quantity==1);
    assert(reverse.materialize(9,environment::digest(second),out) && !out.count(41));
    assert(!reverse.remember(7,original));
    // A genuine current key, under a different network ID/state, revokes all
    // historical removal permission without rewriting the retained catalogue.
    assert(history.materialize(8,environment::digest(original),out) && out[41].item.quantity==1);
    // Historical assembly is a different consumer; its END cannot make CURRENT ready.
    environment::Snapshot present;environment::PickupHistorySnapshot historical;
    present.reset(42,7,20,32,4);historical.reset(42,7,20,32,4);
    EnvironmentItemPacket p=packet(ENV_HISTORY_BEGIN,8,original);p.regionX=20;p.scopeId=4;
    assert(!present.accept(p));
    EnvironmentItemPacket stale=p;stale.worldToken=43;assert(!historical.accept(stale));
    stale=p;stale.loadId=8;assert(!historical.accept(stale));stale=p;stale.scopeId=3;assert(!historical.accept(stale));
    assert(historical.accept(p));p.operation=ENV_HISTORY_END;assert(!historical.accept(p));assert(!historical.complete());
    p.operation=ENV_HISTORY_ROW;p.object=original[41];assert(historical.accept(p));
    p.object=original[42];assert(historical.accept(p));p.operation=ENV_HISTORY_END;assert(historical.accept(p));
    assert(historical.complete() && !present.complete());
    p=packet(ENV_BEGIN,10,current);p.regionX=20;p.scopeId=4;assert(present.accept(p));
    p.operation=ENV_END;assert(present.accept(p));assert(present.complete() && present.rows().empty());
    assert(!present.accept(packet(ENV_END,8,original)));
    for (u32 epoch=11;epoch<4104;++epoch) assert(history.remember(epoch,current));
    assert(!history.remember(4104,current)); // capacity refuses new authority, never evicts old evidence
    assert(history.materialize(8,environment::digest(original),out) && out.size()==2);
}
struct PickupCensusRow { EnvironmentItemObject object; };
static void protectedLoadedReserialisedCensusIdentity() {
    EnvironmentItemObject a=protectedLoadedRow(41,"27-zone20.32-INGAME");
    EnvironmentItemObject b=protectedLoadedRow(42,"28-zone20.32-INGAME");
    strcpy(a.item.stringID,"42319-changes_otto.mod");
    strcpy(b.item.stringID,"42317-changes_otto.mod");b.x=20;
    environment::Objects host;host[a.id]=a;host[b.id]=b;
    std::vector<PickupCensusRow> native(2);
    native[0].object=a;native[1].object=b;
    native[0].object.id=1;native[1].object.id=2;
    // A native reserialization can recycle the other peer's state-record UID.
    // Actual types, poses, source containers and every game-state byte still agree.
    strcpy(native[0].object.loadedSource.instance,b.loadedSource.instance);
    strcpy(native[1].object.loadedSource.instance,a.loadedSource.instance);
    const std::vector<PickupCensusRow> original=native;
    const std::vector<std::pair<unsigned,const EnvironmentItemObject*> > noGroupChanges;
    std::map<u64,unsigned> matched;
    assert(environment::accountPickupCensus(host,host,native,noGroupChanges,matched));
    assert(matched.size()==2 && matched.find(a.id)->second==0 && matched.find(b.id)->second==1);
    std::swap(native[0],native[1]);
    assert(environment::accountPickupCensus(host,host,native,noGroupChanges,matched));
    assert(matched.find(a.id)->second==1 && matched.find(b.id)->second==0);
    for (unsigned field=0;field<8;++field) {
        native=original;
        if (field==0) ++native[0].object.item.quantity;
        if (field==1) native[0].object.x+=0.0001f;
        if (field==2) native[0].object.rotationX+=0.0001f;
        if (field==3) ++native[0].object.floor;
        if (field==4) native[0].object.flags^=ENV_FIXED;
        if (field==5) strcpy(native[0].object.loadedSource.source,"different.zone");
        if (field==6) ++native[0].object.loadedSource.zoneZ;
        if (field==7) strcpy(native[0].object.loadedSource.instance,native[1].object.loadedSource.instance);
        assert(!environment::accountPickupCensus(host,host,native,noGroupChanges,matched));
    }
    native=original;native.pop_back();
    assert(!environment::accountPickupCensus(host,host,native,noGroupChanges,matched));
    native=original;native.push_back(original[0]);
    strcpy(native.back().object.loadedSource.instance,"extra-saved-record");
    assert(!environment::accountPickupCensus(host,host,native,noGroupChanges,matched));
    // Without comparable keys, equal physical witnesses cannot identify a remap.
    native=original;native[1].object=native[0].object;
    strcpy(native[0].object.loadedSource.instance,"peer-local-a");
    strcpy(native[1].object.loadedSource.instance,"peer-local-b");
    host[b.id]=a;host[b.id].id=b.id;strcpy(host[b.id].loadedSource.instance,b.loadedSource.instance);
    assert(!environment::accountPickupCensus(host,host,native,noGroupChanges,matched));
}
static void pickupHistoricalGroupProgress() {
    // Rejecting every historical extra deadlocks A behind CURRENT's changed G;
    // accepting one without full accounting would normalize unknown saved state.
    const EnvironmentItemObject source=protectedLoadedRow(41,"saved-loose-a");
    EnvironmentItemObject occupied=row(7,"native-cup",10);
    occupied.group.present=occupied.group.occupied=1;
    strcpy(occupied.group.sid,"native-placement-group");
    strcpy(occupied.group.source,"zone-native-fixture");
    strcpy(occupied.group.instance,"placed-on-table");
    occupied.group.x=occupied.x;occupied.group.rotationW=1;occupied.group.respawnTime=75.25f;
    EnvironmentItemObject vacant=occupied;vacant.group.occupied=0;
    memset(&vacant.item,0,sizeof(vacant.item));
    vacant.condition=vacant.charges=vacant.fullCharge=0;vacant.flags=0;
    environment::Objects before,current,allowed;
    before[source.id]=source;before[occupied.id]=occupied;current[vacant.id]=vacant;
    environment::PickupCatalogueHistory history;assert(history.remember(8,before));
    InvXferPacket grant={};grant.operation=INV_OP_WORLD_PICKUP;
    grant.sourceRevision=8;grant.worldDigest=environment::digest(before);grant.worldObjectId=41;
    grant.quantity=source.item.quantity;grant.itemType=source.item.itemType;
    grant.quality=source.item.quality;grant.level=source.item.level;
    strcpy(grant.stringID,source.item.stringID);
    EnvironmentItemObject retained={};
    assert(environment::pickupHistoricalSource(history,current,9,grant,retained));
    allowed=current;allowed[retained.id]=retained;
    std::vector<PickupCensusRow> native(2);native[0].object=source;native[1].object=occupied;
    std::vector<std::pair<unsigned,const EnvironmentItemObject*> > groups;
    std::map<u64,unsigned> matched;
    assert(!environment::accountPickupCensus(current,allowed,native,groups,matched));
    // Only the exact CURRENT slot independently approved by native preflight
    // may differ. This grants group progress, not a historical pickup or READY.
    groups.push_back(std::make_pair(1,&current.find(7)->second));
    assert(environment::accountPickupCensus(current,allowed,native,groups,matched));
    assert(matched.size()==2 && matched[41]==0 && matched[7]==1);
    assert(!environment::accountPickupCensus(current,current,native,groups,matched));
    // A changed source, ownership/parent, duplicate, or unknown extra blocks
    // even this progress-only stage.
    native[0].object.item.quantity=2;
    assert(!environment::accountPickupCensus(current,allowed,native,groups,matched));
    native[0].object=source;native[0].object.parent.present=1;
    strcpy(native[0].object.parent.sid,"different-parent");
    assert(!environment::accountPickupCensus(current,allowed,native,groups,matched));
    native[0].object=source;native.push_back(native[0]);
    assert(!environment::accountPickupCensus(current,allowed,native,groups,matched));
    native.back().object=protectedLoadedRow(99,"unknown-source");native.back().object.x+=30;
    assert(!environment::accountPickupCensus(current,allowed,native,groups,matched));
    native.back().object=row(99,"unknown-loose",100);
    assert(!environment::accountPickupCensus(current,allowed,native,groups,matched));
    native.back().object=occupied;
    assert(!environment::accountPickupCensus(current,allowed,native,groups,matched));
    native.pop_back();strcpy(native[1].object.group.instance,"unknown-group");
    assert(!environment::accountPickupCensus(current,allowed,native,groups,matched));
    native[1].object=occupied;groups[0].first=0; // approval is for the exact captured row
    assert(!environment::accountPickupCensus(current,allowed,native,groups,matched));
    groups.clear();
    assert(!environment::accountPickupCensus(current,allowed,native,groups,matched));
    native[1].object=vacant; // normal native group mutation has completed
    assert(environment::accountPickupCensus(current,allowed,native,groups,matched));
    assert(!environment::accountPickupCensus(current,current,native,groups,matched)); // A still prevents READY
    native.erase(native.begin()); // exact native pickup moves A, not generic reconciliation
    assert(environment::accountPickupCensus(current,current,native,groups,matched));
    native[0].object.group.respawnTime+=1;
    assert(!environment::accountPickupCensus(current,current,native,groups,matched)); // final full agreement
    environment::Objects reappeared=current;
    EnvironmentItemObject returned=source;returned.id=99;returned.item.quantity=2;
    reappeared[99]=returned;
    assert(!environment::pickupHistoricalSource(history,reappeared,10,grant,retained));
    assert(!environment::pickupHistoricalSource(history,current,8,grant,retained));
    InvXferPacket changed=grant;changed.quantity=2;
    assert(!environment::pickupHistoricalSource(history,current,9,changed,retained));
    changed=grant;changed.worldDigest^=1;
    assert(!environment::pickupHistoricalSource(history,current,9,changed,retained));
    environment::Objects collision=current;collision[41]=row(41,"different-current-row",100);
    assert(!environment::pickupHistoricalSource(history,collision,9,grant,retained));
}
static void runtimePickupHistoricalCensus() {
    const EnvironmentItemObject source=row(86,"post-save-loose",10);
    const EnvironmentItemObject neighbor=row(87,"neighbor-loose",20);
    environment::Objects current,allowed;
    current[neighbor.id]=neighbor;allowed=current;allowed[source.id]=source;
    std::vector<PickupCensusRow> native(2);
    native[0].object=source;native[1].object=neighbor;
    native[0].object.id=native[1].object.id=1; // raw census IDs are not authoritative keys
    const std::vector<std::pair<unsigned,const EnvironmentItemObject*> > noGroups;
    std::map<u64,unsigned> matched;
    assert(environment::accountPickupCensus(current,allowed,native,noGroups,matched));
    assert(matched.size()==2 && matched[86]==0 && matched[87]==1);
    assert(!environment::accountPickupCensus(current,current,native,noGroups,matched));
    native[0].object.item.quantity=2;
    assert(!environment::accountPickupCensus(current,allowed,native,noGroups,matched));
    native[0].object=source;strcpy(native[0].object.item.material,"different-native-material");
    assert(!environment::accountPickupCensus(current,allowed,native,noGroups,matched));
    native[0].object=source;native.push_back(native[0]);
    assert(!environment::accountPickupCensus(current,allowed,native,noGroups,matched));
    native.back().object=row(1,"unknown-extra",30);
    assert(!environment::accountPickupCensus(current,allowed,native,noGroups,matched));
    native.pop_back();native.pop_back(); // complete CURRENT set is mandatory too
    assert(!environment::accountPickupCensus(current,allowed,native,noGroups,matched));
    native[0].object=neighbor;
    assert(environment::accountPickupCensus(current,current,native,noGroups,matched));
    // Canonical IDs distinguish history, not ambiguous native semantic twins.
    EnvironmentItemObject twin=neighbor;twin.id=88;current[twin.id]=twin;
    assert(!environment::accountPickupCensus(current,current,native,noGroups,matched));
}
#ifdef KENSHICOOP_HARNESS
static environment::Snapshot pickupHandoffSnapshot(const environment::Objects& rows,u32 epoch,bool finish=true) {
    environment::Snapshot snapshot;snapshot.reset(42,7,22,32,3);
    EnvironmentItemPacket p=packet(ENV_BEGIN,epoch,rows);assert(snapshot.accept(p));
    p.operation=ENV_ROW;
    for (environment::Objects::const_iterator it=rows.begin();it!=rows.end();++it) {
        p.object=it->second;assert(snapshot.accept(p));
    }
    if (finish) { p.operation=ENV_END;assert(snapshot.accept(p)); }
    return snapshot;
}
static void pickupHandoffExactTarget() {
    // Removing the whole-catalogue, complete-END, source or scope checks must
    // admit one of these otherwise plausible but unrelated HOST catalogue views.
    EnvironmentItemObject source=row(7,"native-cup",10);
    source.group.present=source.group.occupied=1;
    strcpy(source.group.sid,"native-placement-group");
    strcpy(source.group.source,"zone-native-fixture");
    strcpy(source.group.instance,"placed-on-table");
    source.group.x=source.x;source.group.rotationW=1;source.group.respawnTime=75.25f;
    source.parent.present=1;source.parent.type=0;strcpy(source.parent.sid,"bar-building");
    source.properOwner=source.parent;
    EnvironmentItemObject vacant={};vacant.id=7;vacant.parent=source.parent;
    vacant.group=source.group;vacant.group.occupied=0;vacant.group.respawnTime=90.5f;
    vacant.x=source.group.x;vacant.rotationW=1;
    environment::Objects before,after;
    before[7]=source;before[8]=row(8,"untouched-cup",20);
    after=before;after[7]=vacant;
    InvXferPacket expected={};expected.type=PKT_INV_XFER;expected.operation=INV_OP_WORLD_PICKUP;
    expected.ownerId=2;expected.worldToken=42;expected.worldLoadId=7;expected.worldScopeId=3;
    expected.worldRegionX=22;expected.worldRegionZ=32;expected.worldObjectId=7;
    expected.sourceRevision=8;expected.worldDigest=environment::digest(before);
    expected.dType=1;expected.dIndex=91;expected.dSerial=2;
    expected.itemType=source.item.itemType;expected.quantity=source.item.quantity;
    expected.quality=source.item.quality;expected.level=source.item.level;
    memcpy(expected.stringID,source.item.stringID,sizeof(expected.stringID));
    EnvironmentItemPacket target=packet(ENV_END,9,after);
    target.type=PKT_ENVIRONMENT_ITEMS;target.targetId=2;
    environment::Snapshot snapshot=pickupHandoffSnapshot(after,9);
    assert(environment::pickupHandoffTarget(before,8,snapshot,expected,target));
    assert(!environment::pickupHandoffTarget(before,7,snapshot,expected,target));
    assert(!environment::pickupHandoffTarget(before,8,pickupHandoffSnapshot(after,9,false),expected,target));
    // A later partial BEGIN revokes the previously complete target immediately.
    environment::Snapshot advancing=snapshot;
    EnvironmentItemPacket later=packet(ENV_BEGIN,10,after);assert(advancing.accept(later));
    assert(!environment::pickupHandoffTarget(before,8,advancing,expected,target));
    environment::Snapshot unchanged=pickupHandoffSnapshot(before,9);
    assert(!environment::pickupHandoffTarget(before,8,unchanged,expected,target));
    assert(!environment::pickupHandoffTarget(before,8,pickupHandoffSnapshot(after,8),expected,target));
    InvXferPacket changed=expected;changed.sourceRevision=7;
    assert(!environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    changed=expected;changed.worldDigest^=1;
    assert(!environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    changed=expected;changed.worldObjectId=8;
    assert(!environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    changed=expected;changed.worldScopeId=4;
    assert(!environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    changed=expected;changed.worldLoadId=8;
    assert(!environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    changed=expected;changed.worldToken=43;
    assert(!environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    changed=expected;changed.quantity=2;
    assert(!environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    changed=expected;changed.xferId=92;
    assert(!environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    changed=expected;changed.quality=0;
    assert(!environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    changed=expected;changed.dType=0;
    assert(!environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    changed=expected;changed.dIndex=changed.dSerial=0;
    assert(!environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    // A well-formed different actor is not authenticated by a world catalogue.
    // Only the harness's separate real request/native inventory proof can do so.
    changed=expected;changed.dSerial=3;
    assert(environment::pickupHandoffTarget(before,8,snapshot,changed,target));
    for (unsigned field=0;field<11;++field) {
        EnvironmentItemPacket stale=target;
        if (field==0) stale.scopeId=4;
        if (field==1) stale.loadId=8;
        if (field==2) stale.worldToken=43;
        if (field==3) stale.targetId=3;
        if (field==4) stale.ownerId=1;
        if (field==5) stale.operation=ENV_HISTORY_END;
        if (field==6) stale.digest^=1;
        if (field==7) stale.type=PKT_INV_XFER;
        if (field==8) stale.count=1;
        if (field==9) stale.epoch=10;
        if (field==10) stale.regionX=23;
        assert(!environment::pickupHandoffTarget(before,8,snapshot,expected,stale));
    }
    for (unsigned field=0;field<9;++field) {
        environment::Objects unrelated=after;
        if (field==0) unrelated[8].flags^=ENV_FIXED;
        if (field==1) unrelated[8].item.quantity=2;
        if (field==2) unrelated[8].x+=1;
        if (field==3) unrelated[8].parent=source.parent;
        if (field==4) unrelated.erase(8);
        if (field==5) unrelated[9]=row(9,"unexpected-cup",30);
        if (field==6) unrelated[7].parent=EnvironmentAnchor();
        if (field==7) unrelated[7].group.x=unrelated[7].x=11;
        if (field==8) strcpy(unrelated[7].group.instance,"different-slot");
        EnvironmentItemPacket header=packet(ENV_END,9,unrelated);
        header.type=PKT_ENVIRONMENT_ITEMS;header.targetId=2;
        assert(!environment::pickupHandoffTarget(before,8,pickupHandoffSnapshot(unrelated,9),expected,header));
    }
    // Classification changes neither the applied source catalogue nor target,
    // and grants no actor authorization or native closure.
    assert(before[7].group.occupied && before[7].item.quantity==1);
    assert(snapshot.complete() && snapshot.epoch()==9);
}
static void pickupEmptyDeadlineEvidence() {
    // Removing positive mutually-exclusive phase evidence, exact completed
    // deadline equality or any source byte check admits a damaged observation.
    EnvironmentItemObject source=row(11,"native-cup",10);
    source.group.present=source.group.occupied=1;
    strcpy(source.group.sid,"12608-nodes_otto.mod");
    strcpy(source.group.source,"zone.20.32.zone");
    strcpy(source.group.instance,"111594-zone20.32-INGAME");
    source.group.x=10;source.group.rotationW=1;
    source.parent.present=1;strcpy(source.parent.sid,"bar-building");
    EnvironmentItemObject target={};target.id=source.id;target.parent=source.parent;
    target.group=source.group;target.group.occupied=0;target.group.respawnTime=61.4381638f;
    target.x=10;target.rotationW=1;
    EnvironmentItemObject actual=target;actual.id=1;actual.group.respawnTime=64.4427338f;
    const EnvironmentItemObject original=actual;
    environment::PickupEmptyTransitionProof proof={};
    assert(environment::pickupEmptyTransition(source,target,actual,true,true,false,34.4561024,proof));
    assert(proof.emptyExpectedNative==environment::nativeFingerprint(actual));
    assert(proof.targetNative==environment::nativeFingerprint(target));
    assert(proof.emptyExpectedNative!=proof.targetNative && proof.targetRespawn==target.group.respawnTime);
    assert(!memcmp(&actual,&original,sizeof(actual))); // Evidence never rewrites the raw row.
    assert(!environment::pickupEmptyTransition(source,target,actual,false,true,false,34,proof));
    assert(!environment::pickupEmptyTransition(source,target,actual,true,false,false,34,proof));
    assert(!environment::pickupEmptyTransition(source,target,actual,true,true,true,34,proof));
    assert(!environment::pickupEmptyTransition(source,target,actual,true,false,true,34,proof));
    EnvironmentItemObject completed=target;completed.id=1;
    const EnvironmentItemObject completedOriginal=completed;
    assert(environment::pickupEmptyTransition(source,target,completed,true,false,true,34,proof));
    assert(proof.emptyExpectedNative==proof.targetNative && proof.targetRespawn==61.4381638f);
    // The deadline projection preserves every immutable template-placement byte.
    // Valid but different placements must fail too, not only malformed input.
    EnvironmentItemObject templateSource=source,templateTarget=target,templateActual=actual,templateCompleted=completed;
    EnvironmentGroupPlacement placement={};placement.present=1;placement.x=10;placement.rotationW=1;
    templateSource.group.placement=templateTarget.group.placement=
        templateActual.group.placement=templateCompleted.group.placement=placement;
    assert(environment::pickupEmptyTransition(templateSource,templateTarget,templateActual,true,true,false,34,proof));
    assert(environment::pickupEmptyTransition(templateSource,templateTarget,templateCompleted,true,false,true,34,proof));
    for (unsigned field=0;field<4;++field) {
        EnvironmentGroupPlacement damaged=placement;
        if (field==0) damaged.x+=1;
        if (field==1) damaged.rotationW=-1;
        if (field==2) memset(&damaged,0,sizeof(damaged));
        if (field==3) damaged.present=0; // dirty absent mode
        EnvironmentItemObject badActual=templateActual;badActual.group.placement=damaged;
        assert(!environment::pickupEmptyTransition(templateSource,templateTarget,badActual,true,true,false,34,proof));
        badActual=templateCompleted;badActual.group.placement=damaged;
        assert(!environment::pickupEmptyTransition(templateSource,templateTarget,badActual,true,false,true,34,proof));
        EnvironmentItemObject badTarget=templateTarget;badTarget.group.placement=damaged;
        assert(!environment::pickupEmptyTransition(templateSource,badTarget,templateActual,true,true,false,34,proof));
        EnvironmentItemObject badSource=templateSource;badSource.group.placement=damaged;
        assert(!environment::pickupEmptyTransition(badSource,templateTarget,templateActual,true,true,false,34,proof));
    }
    assert(!environment::pickupEmptyTransition(source,target,completed,false,false,true,34,proof));
    assert(!environment::pickupEmptyTransition(source,target,completed,true,false,false,34,proof));
    assert(!environment::pickupEmptyTransition(source,target,completed,true,true,true,34,proof));
    assert(!environment::pickupEmptyTransition(source,target,completed,true,false,true,62,proof));
    assert(!environment::pickupEmptyTransition(source,target,actual,true,true,false,61.4381638,proof));
    assert(!environment::pickupEmptyTransition(source,target,actual,true,true,false,64.4427338,proof));
    assert(!environment::pickupEmptyTransition(source,target,actual,true,true,false,
        std::numeric_limits<double>::quiet_NaN(),proof));
    for (unsigned field=0;field<13;++field) {
        EnvironmentItemObject damaged=actual;
        if (field==0) damaged.group.occupied=1;
        if (field==1) damaged.item.quantity=1;
        if (field==2) damaged.properOwner=source.parent;
        if (field==3) damaged.parent.x+=0.001f; // Below nativeFingerprint quantization still fails.
        if (field==4) damaged.group.x=damaged.x=11;
        if (field==5) damaged.group.instance[0]='X';
        if (field==6) damaged.group.source[0]='X';
        if (field==7) damaged.group.sid[0]='X';
        if (field==8) damaged.floor=1;
        if (field==9) damaged.flags=ENV_VISIBLE;
        if (field==10) damaged.loadedSource.present=1;
        if (field==11) damaged.group.respawnTime=std::numeric_limits<float>::infinity();
        if (field==12) damaged.persistentOwner=source.parent;
        assert(!environment::pickupEmptyTransition(source,target,damaged,true,true,false,34,proof));
        if (field!=11) damaged.group.respawnTime=target.group.respawnTime;
        assert(!environment::pickupEmptyTransition(source,target,damaged,true,false,true,34,proof));
    }
    EnvironmentItemObject wrong=target;wrong.id=12;
    assert(!environment::pickupEmptyTransition(source,wrong,actual,true,true,false,34,proof));
    assert(!environment::pickupEmptyTransition(source,wrong,completed,true,false,true,34,proof));
    wrong=target;wrong.group.respawnTime=33;
    assert(!environment::pickupEmptyTransition(source,wrong,actual,true,true,false,34,proof));
    assert(!environment::pickupEmptyTransition(source,wrong,completed,true,false,true,34,proof));
    wrong=target;wrong.group.respawnTime=62;
    assert(!environment::pickupEmptyTransition(source,wrong,completed,true,false,true,34,proof));
    wrong=target;wrong.parent.x+=1;
    assert(!environment::pickupEmptyTransition(source,wrong,actual,true,true,false,34,proof));
    assert(!environment::pickupEmptyTransition(source,wrong,completed,true,false,true,34,proof));
    wrong=source;wrong.group.occupied=0;
    assert(!environment::pickupEmptyTransition(wrong,target,actual,true,true,false,34,proof));
    assert(!environment::pickupEmptyTransition(wrong,target,completed,true,false,true,34,proof));
    wrong=actual;wrong.id=12; // A local catalogue placeholder is not native source identity.
    assert(environment::pickupEmptyTransition(source,target,wrong,true,true,false,34,proof));
    wrong=actual;wrong.group.respawnTime=33; // Interim expired while authenticated target is future.
    assert(!environment::pickupEmptyTransition(source,target,wrong,true,true,false,34,proof));
    wrong=completed;wrong.group.respawnTime+=0.00001f; // A near future deadline is not exact completion.
    assert(!environment::pickupEmptyTransition(source,target,wrong,true,false,true,34,proof));
    wrong=target;wrong.group.occupied=1;
    assert(!environment::pickupEmptyTransition(source,wrong,actual,true,true,false,34,proof));
    wrong=target;wrong.item.quantity=1;
    assert(!environment::pickupEmptyTransition(source,wrong,actual,true,true,false,34,proof));
    proof.emptyExpectedNative=0x12345678;proof.targetNative=0x87654321;proof.targetRespawn=99;
    assert(!environment::pickupEmptyTransition(source,target,completed,true,false,false,34,proof));
    assert(proof.emptyExpectedNative==0x12345678 && proof.targetNative==0x87654321 && proof.targetRespawn==99);
    assert(!memcmp(&actual,&original,sizeof(actual)));
    assert(!memcmp(&completed,&completedOriginal,sizeof(completed)));
}
#endif
static void pickupScopedActorCheckpoints() {
    environment::Objects empty;
    EnvironmentItemPacket p=packet(ENV_ACTOR_CHECKPOINT,10,empty);
    p.type=PKT_ENVIRONMENT_ITEMS;p.ownerId=0;p.targetId=2;p.regionX=20;p.scopeId=4;
    p.object.id=92;p.object.parent.present=1;p.object.parent.type=1;
    strcpy(p.object.parent.sid,"actual-native-actor");strcpy(p.object.parent.instance,"actual-native-uid");
    p.object.parent.actorKey[0]=1;p.object.parent.actorKey[3]=100;p.object.parent.actorKey[4]=1;
    environment::PickupActorCheckpoint actor;
    actor.reset(42,7,20,32,4);
    EnvironmentItemPacket stale=p;stale.scopeId=3;assert(!actor.accept(stale));
    stale=p;stale.loadId=6;assert(!actor.accept(stale));
    stale=p;stale.worldToken=41;assert(!actor.accept(stale));
    assert(actor.accept(p) && actor.checkpoint()==92 && actor.anchor().actorOwner==0);
    environment::Snapshot current;current.reset(42,7,20,32,4);
    assert(!actor.current(current) && actor.pending(current));
    EnvironmentItemPacket catalogue=packet(ENV_BEGIN,10,empty);catalogue.regionX=20;catalogue.scopeId=4;
    assert(current.accept(catalogue) && actor.pending(current));
    catalogue.operation=ENV_END;assert(current.accept(catalogue));
    assert(actor.current(current) && !actor.pending(current)); // complete CURRENT, never HISTORY
    environment::PickupActorCheckpoint future=actor;
    stale=p;stale.epoch=11;assert(future.accept(stale));
    assert(!future.current(current) && future.pending(current));
    environment::Objects conflict;conflict[9]=row(9,"different-current-set",5);
    environment::Snapshot mismatch;mismatch.reset(42,7,20,32,4);
    EnvironmentItemPacket different=packet(ENV_BEGIN,10,conflict);different.regionX=20;different.scopeId=4;
    assert(mismatch.accept(different));different.operation=ENV_ROW;different.object=conflict[9];
    assert(mismatch.accept(different));different.operation=ENV_END;assert(mismatch.accept(different));
    assert(!actor.current(mismatch) && !actor.pending(mismatch));
    stale=p;++stale.object.id;stale.digest^=1;assert(!actor.accept(stale));
    stale=p;++stale.object.id;++stale.count;assert(!actor.accept(stale));
    stale=p;stale.targetId=3;assert(!actor.accept(stale));
    stale=p;stale.object.parent.actorOwner=1;assert(!actor.accept(stale));
    stale=p;strcpy(stale.object.parent.instance,"conflicting-native-uid");assert(!actor.accept(stale));
    stale=p;stale.object.item.quantity=1;assert(!environment::pickupActorCheckpointValid(stale));
    stale=p;stale.object.id=(u64(1)<<32)|92;assert(!environment::pickupActorCheckpointValid(stale));
    stale=p;stale.object.parent.instance[0]=0;assert(!environment::pickupActorCheckpointValid(stale));
    // A successor catalogue revokes old final-actor authority until HOST supplies
    // a fresh scoped checkpoint. No old kit is replayed over newer world truth.
    catalogue=packet(ENV_BEGIN,11,empty);catalogue.regionX=20;catalogue.scopeId=4;
    assert(current.accept(catalogue));catalogue.operation=ENV_END;assert(current.accept(catalogue));
    assert(!actor.current(current) && !actor.pending(current));
    p.epoch=11;assert(actor.accept(p) && actor.current(current) && actor.checkpoint()==92);
    // A new CURRENT catalogue can reattest an unchanged real actor checkpoint;
    // an equal point cannot rewrite that catalogue's immutable count/digest.
    stale=p;++stale.object.id;stale.digest^=1;assert(!actor.accept(stale));
    p.object.id=93;assert(actor.accept(p) && actor.current(current));
    environment::PickupActorCheckpoint other;
    other.reset(42,7,20,32,4);p.object.parent.actorOwner=1;p.object.parent.actorKey[3]=101;
    assert(other.accept(p) && other.anchor().actorOwner==1 && p.targetId==2);
    actor.reset(42,8,20,32,1);
    assert(!actor.current(current) && !actor.pending(current)); // retired load cannot hold ordinary inventory
}
int main() {
    environment::Objects objects;objects[1]=row(1,"native-food",10);objects[2]=row(2,"native-tool",20);
    environment::Snapshot snapshot;snapshot.reset(42,7,22,32,3);
    EnvironmentItemPacket p=packet(ENV_ROW,1,objects);p.object=objects[1];
    assert(!snapshot.accept(p));assert(!snapshot.complete()); // no BEGIN, no destructive permission
    p=packet(ENV_BEGIN,1,objects);assert(snapshot.accept(p));
    p.operation=ENV_END;assert(!snapshot.accept(p));assert(!snapshot.complete());
    p.operation=ENV_ROW;p.object=objects[2];assert(snapshot.accept(p));
    assert(snapshot.accept(p)); // exact duplicate delivery
    p.object=objects[1];assert(snapshot.accept(p)); // row arrival order is irrelevant
    p.operation=ENV_BEGIN;assert(snapshot.accept(p)); // BEGIN retry cannot erase rows
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());assert(snapshot.rows().size()==2);
    assert(snapshot.accept(p));assert(snapshot.complete()); // END retry permits ACK re-send
    p=packet(ENV_BEGIN,2,objects);EnvironmentItemPacket stale=p;stale.scopeId=2;
    assert(!snapshot.accept(stale));assert(snapshot.complete()); // stale zone load cannot revoke current assembly
    stale=p;stale.loadId=6;assert(!snapshot.accept(stale));assert(snapshot.complete());
    stale=p;stale.worldToken=41;assert(!snapshot.accept(stale));assert(snapshot.complete());
    stale=p;stale.regionX=20;assert(!snapshot.accept(stale));assert(snapshot.complete());
    assert(snapshot.accept(p));assert(!snapshot.complete());
    stale=packet(ENV_END,1,objects);assert(!snapshot.accept(stale));assert(!snapshot.complete());
    p.operation=ENV_ROW;p.object=objects[1];assert(snapshot.accept(p));
    p.object.item.quantity=2;assert(!snapshot.accept(p)); // conflicting duplicate poisons epoch
    p=packet(ENV_END,2,objects);assert(!snapshot.accept(p));assert(!snapshot.complete());
    // A later epoch recovers; incomplete data never authorizes an empty set.
    environment::Objects empty;p=packet(ENV_BEGIN,3,empty);assert(snapshot.accept(p));assert(!snapshot.complete());
    p.operation=ENV_END;assert(snapshot.accept(p));assert(snapshot.complete());assert(snapshot.rows().empty());
    p=packet(ENV_BEGIN,4,objects);assert(snapshot.accept(p));
    p.operation=ENV_ROW;p.object=objects[1];assert(snapshot.accept(p));p.object=objects[2];assert(snapshot.accept(p));
    p.operation=ENV_END;p.digest^=1;assert(!snapshot.accept(p));assert(!snapshot.complete());
    p=packet(ENV_BEGIN,5,objects);p.count=ENVIRONMENT_ITEMS_MAX+1;assert(!snapshot.accept(p));assert(!snapshot.complete());
    snapshot.reset(42,7,22,32,4);p=packet(ENV_BEGIN,6,objects);assert(!snapshot.accept(p)); // unload/reload request fence
    p.scopeId=4;assert(snapshot.accept(p));
    EnvironmentItemObject invalid=objects[1];invalid.item.quantity=0;assert(!environment::valid(invalid));
    invalid=objects[1];memset(invalid.item.manufacturer,'x',sizeof(invalid.item.manufacturer));assert(!environment::valid(invalid));
    invalid=objects[1];invalid.rotationW=0;assert(!environment::valid(invalid));
    invalid=objects[1];invalid.item.equipped=1;assert(!environment::valid(invalid));
    invalid=objects[1];invalid.item.parentIdx=1;assert(!environment::valid(invalid));
    invalid=objects[1];invalid.item.itemType=0;assert(!environment::valid(invalid)); // never fabricate buildings from an item packet
    invalid=objects[1];invalid.charges=-1;invalid.fullCharge=-1;assert(environment::valid(invalid)); // preserve finite native sentinels
    invalid=objects[1];invalid.parent.present=1;invalid.parent.type=0;strcpy(invalid.parent.sid,"native-building");
    assert(environment::valid(invalid)); // SDK BUILDING is zero, not an absence sentinel
    EnvironmentItemObject changed=invalid;changed.properOwner=invalid.parent;
    assert(!environment::sameNative(changed,invalid)); // ownership is part of full native state
    changed=invalid;changed.rotationX=0.1f;assert(!environment::sameNative(changed,invalid));
    changed=invalid;changed.fullCharge=2;assert(!environment::sameNative(changed,invalid));
    changed=invalid;strcpy(changed.item.material,"different-native-material");assert(!environment::sameNative(changed,invalid));
    changed=invalid;changed.id=999;
    assert(environment::sameNative(changed,invalid)); // native identity != network id
    assert(environment::nativeFingerprint(changed)==environment::nativeFingerprint(invalid));
    changed=invalid;changed.properOwner.present=1;changed.properOwner.type=1;strcpy(changed.properOwner.sid,"native-actor");
    changed.properOwner.actorOwner=1;changed.properOwner.actorKey[0]=1;changed.properOwner.actorKey[3]=10;changed.properOwner.actorKey[4]=20;
    assert(environment::valid(changed));assert(!environment::sameNative(changed,invalid));
    invalid=changed;changed.properOwner.actorOwner=2;assert(!environment::sameNative(changed,invalid)); // authenticated source is part of actor identity
    changed=invalid;changed.properOwner.actorKey[4]=21;assert(!environment::sameNative(changed,invalid)); // incarnation fence
    changed=invalid;changed.properOwner.actorKey[3]=0;assert(environment::valid(changed)); // native slot zero with a live serial is valid
    changed.properOwner.actorKey[4]=0;assert(!environment::valid(changed)); // empty actor identity is not an owner
    assert(environment::digest(objects)!=environment::digest(empty));
    nativeCensusReadiness();
    sourcePublicationRevokesEmptySnapshotNativeReadiness();
    unavailableSourceRevisionCannotAuthorizeNativeReadiness();
    nativeNestBindingsRequireExactCompactStamp();
    nativeNestBindingsRejectUnknownAndMalformedStamps();
    nativeNestDeferredBindingCannotAliasReusedBirth();
    nativeNestQueuedBindingFailsClosedOnValidConflict();
    nativeNestQueuedBindingSurvivesUnrelatedObservations();
    nativeNestOriginsRequireBirthAndExactIncarnation();
    nativeNestOriginsResetAndRetirementFenceReuse();
    nativeNestOriginsConflictsPoisonUntilExactRetirement();
    nativeNestOriginsRejectMalformedFactsWithoutPoisoning();
    nativeNestOriginsAcceptNativeZeroIndexAndSerial();
    nativeNestOriginsBoundDeniesOnlyNewLiveBindings();
    nativeNestChildrenRequireExactBirthAndClearFailedReads();
    nativeNestChildrenRejectMalformedWithoutPoisoning();
    nativeNestChildrenConflictsRequireLifetimeInvalidation();
    nativeNestChildrenResetAndZeroHandsFenceReuse();
    nativeNestChildrenCapacityPreservesExistingAncestry();
    savedNpcCatalogOwnerHandoff();
    actorBindingPassCannotBorrowAnotherIdentityOrTick();
    nativeGroupSlots();
    nativeGroupChildVisibility();
    streamedGroupTemplateIdentity();
    repeatedLocalTemplateNeedsNativeParentPlacement();
    nativeParentPlacementUsesRotationThenWorldTranslation();
    unknownOrInvalidParentCannotPublishPlacement();
    nativeLoadedReadOnly();
    nativeLoadedWeaponReadOnly();
    generatedNestPersistentOwner();
    loadedNestPersistentOwner();
    protectedLoadedCanonicalWitness();
    protectedLoadedFixedPositionPolicy();
    protectedLoadedFixedPositionValidityBoundary();
    protectedLoadedExactIdentity();
    protectedLoadedContradictoryIdentity();
    protectedLoadedCrossUidUniqueness();
    protectedLoadedSerialiseAliasProof();
    protectedLoadedSerialiseAliasOverflow();
    protectedLoadedSerialiseIncompleteObservation();
    protectedLoadedReadbackFreshness();
#ifdef KENSHICOOP_HARNESS
    protectedLoadedHandoffEvidence();
#if defined(KENSHICOOP_NET_DIAG)
    protectedLoadedHandoffEvidence(2);
#endif
#endif
    generatedNestSaveHandoff();
    serializedProceduralAliasProof();
    proceduralBirthTimingDoesNotInventSavedIdentity();
    serializedProceduralDescriptorChanges();
    serializedProceduralWitnessChanges();
    serializedProceduralSourceAndIdentityConflicts();
    serializedProceduralAliasOverflow();
    protectedLoadedSerialiseAliasProof(2);
    protectedLoadedReadbackFreshness(2);
    loadedSerialiseZoneNamespace();
    pickupSourceAfterimages();
    runtimePickupNativeConservation();
    runtimePickupAfterimagesAndHistory();
    pickupObserverRecoveryAndIncarnations();
    pickupLateCatalogueHistory();
    pickupHistoricalGroupProgress();
    runtimePickupHistoricalCensus();
    protectedLoadedReserialisedCensusIdentity();
#ifdef KENSHICOOP_HARNESS
    pickupHandoffExactTarget();
    pickupEmptyDeadlineEvidence();
#endif
    pickupScopedActorCheckpoints();
    return 0;
}

#include "ScenarioSupport.h"
#include "../game/EngineEnvironmentItems.h"
#include "../game/EngineProcedural.h"
#include "../game/EngineNativeEnvironmentGroups.h"
#include "../game/NativeWorldItemCensus.h"
#include "../core/EnvironmentItemsState.h"
#include "../core/InventoryTransactionRules.h"
#include <core/Functions.h>
#include <kenshi/PlayerInterface.h>
#include <kenshi/Item.h>
#include <kenshi/Inventory.h>
#include <kenshi/Gear.h>
#include <kenshi/InstanceID.h>
#include <kenshi/Building/Building.h>
#include <kenshi/util/hand.h>
#include <algorithm>
#include <set>
#include <utility>
#include <windows.h>

namespace coop {
namespace { void rawNativeHand(const ::hand&,unsigned int out[5]); }
bool readReportedEnvironmentTable(GameWorld* world,unsigned int nativeHand[5],
        RootObject** selected,float position[3],const char** reason) {
    *selected=0;memset(nativeHand,0,20);
    const unsigned generation=engine::groundItemIdentityGeneration();
    const unsigned capacity=2048;
    unsigned int before[capacity][5],after[capacity][5];
    bool complete=false;
    *reason="reported_bar_complete_native_building_registry_required";
    const unsigned count=engine::listLoadedObjectHands(world,(unsigned)BUILDING,
        -51177.2f,1581.0f,2624.7f,400.0f,before,capacity,&complete);
    if (!complete) return false;
    __try {
        unsigned matches=0;
        for (unsigned i=0;i<count;++i) {
            RootObject* root=engine::resolveObjectByHand(before[i]);unsigned int checked[5];
            if (!root || root->getDataType()!=BUILDING || !engine::readObjectHand(root,checked) ||
                memcmp(checked,before[i],sizeof(checked))) return false;
            Building* building=static_cast<Building*>(root);GameData* data=root->getGameData();
            const Ogre::Vector3 p=root->getPosition();
            if (!data || strcmp(data->stringID.c_str(),"3472-otto.mod") || building->imADoor ||
                !building->isAnInteriorObject || !_finite(p.x) || !_finite(p.y) || !_finite(p.z) ||
                fabs(p.x+51177.2f)>0.2f || fabs(p.z-2624.7f)>0.2f || fabs(p.y-1581.0f)>50.0f) continue;
            const hand& parent=root->isIndoors();unsigned int inside[5],reported[5];
            rawNativeHand(parent,inside);rawNativeHand(root->isInsideBuilding,reported);
            RootObject* room=engine::resolveObjectByHand(inside);
            if (parent.isNull() || memcmp(inside,reported,sizeof(inside)) || !room ||
                room->getDataType()!=BUILDING || !engine::readObjectHand(room,checked) ||
                memcmp(inside,checked,sizeof(checked))) return false;
            InstanceID* roomId=room->getInstanceID();GameData* roomData=room->getGameData();
            if (!roomId || roomId->uid!="4933-Newwworld-INGAME" || !roomData ||
                roomData->stringID!="3384-TwoStorey.mod") continue;
            InstanceID* id=root->getInstanceID();
            if (!id || id->uid.empty()) return false;
            ++matches;*selected=root;memcpy(nativeHand,before[i],20);
            position[0]=p.x;position[1]=p.y;position[2]=p.z;
        }
        *reason="reported_bar_unique_exact_native_table_required";
        if (matches!=1) return false;
        const unsigned closingCount=engine::listLoadedObjectHands(world,(unsigned)BUILDING,
            -51177.2f,1581.0f,2624.7f,400.0f,after,capacity,&complete);
        *reason="reported_bar_native_fixture_registry_changed";
        if (!complete || closingCount!=count || memcmp(before,after,count*sizeof(before[0])) ||
            generation!=engine::groundItemIdentityGeneration() ||
            engine::resolveObjectByHand(nativeHand)!=*selected) return false;
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        *reason="reported_bar_native_fixture_registry_read_fault";return false;
    }
}
namespace {
struct FixtureActor { unsigned int hand[5];float x,y,z; };
struct FixtureRosterTrace { const char* boundary;unsigned count,index; };
bool fixtureActors(GameWorld* world,Character** out,unsigned* count,FixtureRosterTrace* trace=0) {
    *count=0;
    __try {
        if (trace) trace->boundary="world_or_player";
        if (!world || !world->player) return false;
        unsigned n=(unsigned)world->player->playerCharacters.size();
        if (trace) { trace->count=n;trace->boundary="native_count"; }
        if (!n || n>128) return false;
        for (unsigned i=0;i<n;++i) {
            if (trace) { trace->index=i;trace->boundary="null_player"; }
            out[i]=world->player->playerCharacters[i];if (!out[i]) return false;
            if (trace) trace->boundary="player_squad";
            if (!engine::isPlayerSquad(world,out[i])) return false;
            if (trace) trace->boundary="duplicate_player";
            for (unsigned j=0;j<i;++j) if (out[i]==out[j]) return false;
        }
        *count=n;if (trace) trace->boundary="ok";return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { if (trace) trace->boundary="exception";return false; }
}
struct PickupActor {
    unsigned int hand[5],key[5];u32 owner,units;
};
bool actorLess(const PickupActor& a,const PickupActor& b) {
    return a.owner!=b.owner?a.owner<b.owner:std::lexicographical_compare(a.key,a.key+5,b.key,b.key+5);
}
bool sameActor(const PickupActor& a,const PickupActor& b) {
    return a.owner==b.owner && !memcmp(a.key,b.key,sizeof(a.key));
}
bool claimedActors(const ScenarioContext& ctx,std::vector<PickupActor>& out) {
    out.clear();
    Character* chars[128];unsigned n=0;
    if (!ctx.queryClaimedActor || !fixtureActors(ctx.gw,chars,&n)) return false;
    for (unsigned i=0;i<n;++i) {
        PickupActor actor;memset(&actor,0,sizeof(actor));
        if (!engine::readObjectHand(chars[i],actor.hand) ||
            actor.hand[0]!=(unsigned)CHARACTER || !(actor.hand[3] || actor.hand[4]) ||
            engine::resolveObjectByHand(actor.hand)!=chars[i] ||
            !ctx.queryClaimedActor(actor.hand,&actor.owner,actor.key) || actor.owner>=MAX_PLAYERS ||
            actor.key[0]!=1 || !(actor.key[3] || actor.key[4])) return false;
        for (unsigned j=0;j<i;++j)
            if (!memcmp(actor.hand,out[j].hand,sizeof(actor.hand))) return false;
        out.push_back(actor);
    }
    std::sort(out.begin(),out.end(),actorLess);
    for (unsigned i=1;i<out.size();++i) if (sameActor(out[i-1],out[i])) return false;
    return !out.empty();
}
bool samePickupRecipe(const InvItemEntry& a,const InvItemEntry& b) {
    return !strcmp(a.stringID,b.stringID) && a.itemType==b.itemType && a.quality==b.quality &&
        a.locked==b.locked && a.level==b.level && !strcmp(a.manufacturer,b.manufacturer) &&
        !strcmp(a.material,b.material);
}
struct PickupInventoryCheckpoint {
    std::vector<engine::NativeEnvironmentInventoryRow> native;
    std::vector<InvItemEntry> items;
};
struct PickupHandLess {
    bool operator()(const unsigned int* a,const unsigned int* b) const {
        return std::lexicographical_compare(a,a+5,b,b+5);
    }
};
bool pickupInventoryTextComplete(const InvItemEntry& item) {
    return item.stringID[0] && memchr(item.stringID,0,sizeof(item.stringID)) &&
        memchr(item.manufacturer,0,sizeof(item.manufacturer)) && memchr(item.material,0,sizeof(item.material));
}
template<size_t N> bool pickupLogText(const char (&value)[N],char* out) {
    if (!memchr(value,0,N)) { *out=0;return false; }
    static const char hex[]="0123456789ABCDEF";
    for (size_t i=0;value[i];++i) {
        const unsigned char c=(unsigned char)value[i];
        if (c=='\'' || c=='%' || c<0x20 || c>=0x7f) {
            *out++='%';*out++=hex[c>>4];*out++=hex[c&15];
        } else *out++=(char)c;
    }
    *out=0;return true; // Caller supplies 3*sizeof(value); at most N-1 source bytes.
}
bool captureClaimedInventories(const ScenarioContext& ctx,const InvItemEntry& recipe,
        std::vector<PickupActor>& actors,std::vector<PickupInventoryCheckpoint>& checkpoints) {
    checkpoints.clear();
    if (!pickupInventoryTextComplete(recipe) || !claimedActors(ctx,actors)) return false;
    checkpoints.resize(actors.size());
    for (unsigned a=0;a<actors.size();++a) {
        PickupInventoryCheckpoint& checkpoint=checkpoints[a];
        if (!engine::captureEnvironmentPickupInventory(ctx.gw,actors[a].hand,checkpoint.native) ||
            checkpoint.native.size()>INV_SNAPSHOT_ITEMS_MAX) return false;
        checkpoint.items.reserve(checkpoint.native.size());actors[a].units=0;
        for (unsigned i=0;i<checkpoint.native.size();++i) {
            const engine::NativeEnvironmentInventoryRow& row=checkpoint.native[i];
            if (!(row.hand[3] || row.hand[4]) || !pickupInventoryTextComplete(row.item) ||
                !row.item.quantity || row.item.equipped>1 || row.item.locked>1) return false;
            checkpoint.items.push_back(row.item);
            if (samePickupRecipe(row.item,recipe)) {
                if (row.item.quantity>~(u32)0-actors[a].units) return false;
                actors[a].units+=row.item.quantity;
            }
        }
        if (!inventory_transaction::checkpointParentsValid(
                checkpoint.items.empty()?0:&checkpoint.items[0],(unsigned)checkpoint.items.size())) return false;
    }
    size_t count=0;
    for (unsigned a=0;a<checkpoints.size();++a) count+=checkpoints[a].native.size();
    std::vector<const unsigned int*> physical;physical.reserve(count);
    for (unsigned a=0;a<checkpoints.size();++a)
        for (unsigned i=0;i<checkpoints[a].native.size();++i)
            physical.push_back(checkpoints[a].native[i].hand);
    std::sort(physical.begin(),physical.end(),PickupHandLess());
    for (size_t i=1;i<physical.size();++i)
        if (!memcmp(physical[i-1],physical[i],5*sizeof(unsigned int))) return false;
    std::vector<PickupActor> closing;
    if (!claimedActors(ctx,closing) || closing.size()!=actors.size()) return false;
    for (unsigned a=0;a<actors.size();++a)
        if (!sameActor(actors[a],closing[a]) || memcmp(actors[a].hand,closing[a].hand,sizeof(actors[a].hand))) return false;
    return true;
}
typedef void (__fastcall* RelocateFn)(Character*,const Ogre::Vector3*);
bool callRelocation(RelocateFn fn,Character* c,const Ogre::Vector3& delta) {
    __try { fn(c,&delta);return true; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool invokeRelocation(Character* c,float x,float y,float z) {
    static RelocateFn fn=(RelocateFn)KenshiLib::GetRealAddress(&Character::relocationTeleport);
    float ax,ay,az;if (!fn || !engine::readPos(c,&ax,&ay,&az)) return false;
    Ogre::Vector3 delta(x-ax,y-ay,z-az);
    return callRelocation(fn,c,delta);
}
bool savedEnvelope(const engine::GroundItemIdentityRow& row) {
    return !row.identityTruncated && row.savedInput && !row.firstTime &&
        row.instanceID[0] && row.sourceName[0] && row.baseSID[0] && !strcmp(row.baseSID,row.item.stringID);
}
const char* savedKitInputFailure(const engine::GroundItemIdentityRow& row) {
    if (row.identityTruncated) return "kit_saved_identity_truncated";
    if (row.rawInputTruncated) return "kit_raw_input_truncated";
    if (row.rawInputFault) return "kit_raw_input_fault";
    if (row.rawInputOverflow) return "kit_raw_input_registry_overflow";
    if (savedEnvelope(row)) return 0;
    // Typed raw inventory serialization stays distinct from GameSaveState;
    // no instanceID or firstTime is inferred from its source/state strings.
    if (!row.rawLoadedInput) return "kit_native_saved_input_witness_missing";
    if (row.rawStateType!=(int)INVENTORY_ITEM_STATE) return "kit_raw_state_not_inventory_item_state";
    if (!row.rawStateID[0] || !row.rawSourceName[0]) return "kit_raw_source_or_state_missing";
    if (!strcmp(row.rawStateID,row.item.stringID)) return "kit_raw_state_is_base_template_sid";
    return 0;
}
bool savedKitInput(const engine::GroundItemIdentityRow& row) { return !savedKitInputFailure(row); }
bool savedIdentity(const engine::GroundItemIdentityRow& a,const engine::GroundItemIdentityRow& b) {
    return !memcmp(a.hand,b.hand,sizeof(a.hand)) && a.savedInput==b.savedInput && a.firstTime==b.firstTime &&
        !strcmp(a.instanceID,b.instanceID) && !strcmp(a.sourceName,b.sourceName) &&
        !strcmp(a.instanceRef,b.instanceRef) && !strcmp(a.baseSID,b.baseSID) &&
        a.rawLoadedInput==b.rawLoadedInput && a.rawStateType==b.rawStateType &&
        a.rawInputTruncated==b.rawInputTruncated && a.rawInputFault==b.rawInputFault &&
        a.rawInputOverflow==b.rawInputOverflow && !strcmp(a.rawStateID,b.rawStateID) &&
        !strcmp(a.rawSourceName,b.rawSourceName);
}
// RAW observations never enter the managed census, READY, or pickup oracle.
struct RawEnvironmentMember {
    engine::GroundItemIdentityRow identity;
    unsigned int persistentOwner[5];
    const void* group;
    float rotation[4];
    unsigned int flags;
    bool physical,inventory,equipped;
};
void rawNativeHand(const ::hand& native,unsigned int out[5]) {
    out[0]=(unsigned int)native.type;out[1]=native.container;out[2]=native.containerSerial;
    out[3]=native.index;out[4]=native.serial;
}
bool readRawEnvironmentMember(const engine::GroundItemRow& candidate,RawEnvironmentMember* out,
        const char** failure=0) {
    memset(out,0,sizeof(*out));
    const char* ignored=0;if (!failure) failure=&ignored;
    __try {
        *failure="raw-root-or-identity";
        RootObject* root=engine::resolveObjectByHand(candidate.hand);
        if (!root || !root->typeIsAnItem() ||
            !engine::readGroundItemIdentity(candidate.hand,&out->identity)) return false;
        Item* item=static_cast<Item*>(root);InvItemEntry metadata;unsigned int actual[5];
        // This strict reader propagates recipe read faults instead of accepting
        // fillItemProvenance's best-effort empty strings as a native observation.
        *failure="raw-physical-recipe";
        if (!engine::readPhysicalItemMetadata(item,&metadata,actual) ||
            memcmp(actual,candidate.hand,sizeof(actual)) ||
            !samePickupRecipe(metadata,out->identity.item) ||
            metadata.quantity!=out->identity.item.quantity) return false;
        LockedArmour* locked=item->isLockedArmour();
        out->identity.item.locked=locked && locked->lock?1:0;
        *failure="raw-gear-grade";
        const bool gear=item->isGear()!=0;const int nativeGrade=gear?item->getLevel():-1;
        if (gear && (nativeGrade<0 || nativeGrade>254 ||
            (unsigned)nativeGrade!=(unsigned)metadata.level)) return false;
        out->physical=item->isPhysical();out->inventory=item->isInInventory;out->equipped=item->isEquipped;
        out->flags=(item->fixedPhysicalPosition?ENV_FIXED:0)|(item->useDynamicPhysics?ENV_DYNAMIC:0)|
            (item->visible?ENV_VISIBLE:0)|(item->isPersistant()?ENV_PERSISTENT:0)|(item->isUnique?ENV_UNIQUE:0)|
            (item->isTradeItem?ENV_TRADE:0)|(item->deathItem?ENV_DEATH:0)|(item->existAsBareWeapon?ENV_BARE:0);
        const Ogre::Vector3 p=item->getPosition();const Ogre::Quaternion q=item->getOrientation();
        const float rotationNorm=q.Norm();
        out->rotation[0]=q.w;out->rotation[1]=q.x;out->rotation[2]=q.y;out->rotation[3]=q.z;
        rawNativeHand(item->persistant,out->persistentOwner);
        // Copy/compare only. BuildingItemGroup is opaque in the public SDK.
        out->group=item->itemGroup;
        *failure="raw-pose-floor-or-state";
        if (out->identity.identityTruncated || out->inventory || out->equipped ||
            memcmp(out->identity.hand,candidate.hand,sizeof(actual)) ||
            p.x!=candidate.x || p.y!=candidate.y || p.z!=candidate.z ||
            item->floorNum!=candidate.floor || item->getFloor()!=candidate.floor ||
            !_finite(p.x) || !_finite(p.y) || !_finite(p.z) ||
            !_finite(q.w) || !_finite(q.x) || !_finite(q.y) || !_finite(q.z) ||
            !_finite(rotationNorm) || rotationNorm<=0 ||
            !_finite(out->identity.condition) || !_finite(out->identity.charges) || !_finite(out->identity.fullCharge) ||
            out->identity.condition<0 || out->identity.condition>100 ||
            (!q.w && !q.x && !q.y && !q.z)) return false;
        *failure="raw-closing-hand";
        return engine::readObjectHand(item,actual) && !memcmp(actual,candidate.hand,sizeof(actual)) &&
            engine::resolveObjectByHand(actual)==root;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *failure="raw-native-read-fault";return false; }
}
bool rawCandidateLess(const engine::GroundItemRow& a,const engine::GroundItemRow& b) {
    return std::lexicographical_compare(a.hand,a.hand+5,b.hand,b.hand+5);
}
bool sameRawCandidate(const engine::GroundItemRow& a,const engine::GroundItemRow& b) {
    return !memcmp(a.hand,b.hand,sizeof(a.hand)) && a.zoneX==b.zoneX && a.zoneY==b.zoneY &&
        a.floor==b.floor && a.x==b.x && a.y==b.y && a.z==b.z && a.nativeOnGround==b.nativeOnGround;
}
struct ProtectedGroundItem {
    engine::GroundItemRow row;RawEnvironmentMember raw;
    bool nullLink[4],semanticLinks;
    EnvironmentAnchor links[4];
    char nativeInstance[sizeof(((EnvironmentAnchor*)0)->instance)];
};
bool sameProtectedLink(const ProtectedGroundItem& a,const ProtectedGroundItem& b,unsigned link,
        const unsigned int ah[5],const unsigned int bh[5]) {
    return a.nullLink[link]==b.nullLink[link] &&
        (a.nullLink[link] || !memcmp(ah,bh,5*sizeof(unsigned int)));
}
bool protectedText(char* out,unsigned capacity,const std::string& text) {
    if (text.empty() || text.size()>=capacity || memchr(text.data(),0,text.size())) return false;
    memcpy(out,text.data(),text.size());out[text.size()]=0;return true;
}
bool readProtectedLink(const ScenarioContext& ctx,const hand& native,const unsigned int observed[5],
        bool semantic,bool* nullLink,EnvironmentAnchor* out) {
    memset(out,0,sizeof(*out));*nullLink=native.isNull();
    if (*nullLink) return true; // Inactive null payload is not an owner identity.
    unsigned int actual[5];rawNativeHand(native,actual);
    if (memcmp(actual,observed,sizeof(actual))) return false;
    if (!semantic) return true;
    // Town has a native instanceID field; generic getInstanceID is not its UID.
    // NEST remains opaque and requires its existing typed registry witness.
    if (actual[0]==(unsigned)TOWN || actual[0]==(unsigned)NEST)
        return engine::readEnvironmentTownIdentity(ctx.gw,actual,out);
    RootObject* root=engine::resolveObjectByHand(actual);
    unsigned int checked[5];
    if (!root || !engine::readObjectHand(root,checked) || memcmp(actual,checked,sizeof(actual)) ||
        root->getDataType()!=(itemType)actual[0]) return false;
    GameData* data=root->getGameData();
    if (!data) return false;
    out->present=1;out->type=actual[0];
    if (actual[0]==(unsigned)CHARACTER) {
        if (ctx.queryClaimedActor && ctx.queryClaimedActor(actual,&out->actorOwner,out->actorKey))
            return out->actorOwner<MAX_PLAYERS && out->actorKey[0]==1 &&
                (out->actorKey[3] || out->actorKey[4]) &&
                protectedText(out->sid,sizeof(out->sid),data->stringID);
        return engine::readEnvironmentActorIdentity(ctx.gw,actual,out);
    }
    // A nonnull non-actor link needs its real persistent UID, not a template
    // or nearest-object lookup. Unsupported/UID-less relations fail closed.
    InstanceID* instance=root->getInstanceID();
    const Ogre::Vector3 position=root->getPosition();
    if (!instance || !data || !protectedText(out->instance,sizeof(out->instance),instance->uid) ||
        !protectedText(out->sid,sizeof(out->sid),data->stringID) ||
        !_finite(position.x) || !_finite(position.y) || !_finite(position.z)) return false;
    out->x=position.x;out->y=position.y;out->z=position.z;
    return engine::resolveObjectByHand(actual)==root;
}
bool readProtectedGround(const ScenarioContext& ctx,const engine::GroundItemRow& row,
        bool semantic,ProtectedGroundItem* out,const char** failure=0) {
    memset(out,0,sizeof(*out));out->row=row;
    const char* ignored=0;if (!failure) failure=&ignored;
    if (!readRawEnvironmentMember(row,&out->raw,failure)) return false;
    __try {
        RootObject* root=engine::resolveObjectByHand(row.hand);
        *failure="protected-root";
        if (!root || !root->typeIsAnItem()) return false;
        Item* item=static_cast<Item*>(root);
        if (semantic) {
            *failure="protected-native-instance";
            const InstanceID* instance=root->getInstanceID();
            if (instance && !instance->uid.empty() &&
                !protectedText(out->nativeInstance,sizeof(out->nativeInstance),instance->uid)) return false;
        }
        *failure="protected-proper-owner";
        if (!readProtectedLink(ctx,item->properOwner,out->raw.identity.properOwner,semantic,&out->nullLink[0],&out->links[0])) return false;
        *failure="protected-inventory-owner";
        if (!readProtectedLink(ctx,item->getInventoryWeAreIn(),out->raw.identity.inventoryOwner,semantic,&out->nullLink[1],&out->links[1])) return false;
        *failure="protected-inside-building";
        if (!readProtectedLink(ctx,item->isInsideBuilding,out->raw.identity.insideBuilding,semantic,&out->nullLink[2],&out->links[2])) return false;
        *failure="protected-persistent-owner";
        if (!readProtectedLink(ctx,item->persistant,out->raw.persistentOwner,semantic,&out->nullLink[3],&out->links[3])) return false;
        out->semanticLinks=semantic;
        unsigned int actual[5];
        *failure="protected-closing-hand";
        return engine::readObjectHand(item,actual) && !memcmp(actual,row.hand,sizeof(actual)) &&
            engine::resolveObjectByHand(actual)==root;
    } __except(EXCEPTION_EXECUTE_HANDLER) { *failure="protected-native-read-fault";return false; }
}
bool sameProtectedGround(const ProtectedGroundItem& a,const ProtectedGroundItem& b) {
    return sameRawCandidate(a.row,b.row) && savedIdentity(a.raw.identity,b.raw.identity) &&
        !strcmp(a.nativeInstance,b.nativeInstance) &&
        !memcmp(&a.raw.identity.item,&b.raw.identity.item,sizeof(a.raw.identity.item)) &&
        a.raw.identity.condition==b.raw.identity.condition && a.raw.identity.charges==b.raw.identity.charges &&
        a.raw.identity.fullCharge==b.raw.identity.fullCharge &&
        sameProtectedLink(a,b,0,a.raw.identity.properOwner,b.raw.identity.properOwner) &&
        sameProtectedLink(a,b,1,a.raw.identity.inventoryOwner,b.raw.identity.inventoryOwner) &&
        sameProtectedLink(a,b,2,a.raw.identity.insideBuilding,b.raw.identity.insideBuilding) &&
        sameProtectedLink(a,b,3,a.raw.persistentOwner,b.raw.persistentOwner) &&
        !memcmp(a.raw.rotation,b.raw.rotation,sizeof(a.raw.rotation)) && a.raw.flags==b.raw.flags &&
        a.raw.group==b.raw.group && a.raw.physical==b.raw.physical &&
        a.raw.inventory==b.raw.inventory && a.raw.equipped==b.raw.equipped;
}
bool savedGroundInput(const engine::GroundItemIdentityRow& row) {
    // Current typed zone serialization is not an inventory state or an inferred
    // GameSaveState envelope. Only this observation's native producer is named.
    return !row.identityTruncated && !row.rawInputTruncated && !row.rawInputFault && !row.rawInputOverflow &&
        (savedEnvelope(row) || (row.rawLoadedInput && row.rawStateType!=(int)INVENTORY_ITEM_STATE &&
            (row.rawStateType==(int)ITEM || row.rawStateType==(int)row.item.itemType) &&
            row.rawSourceName[0] && row.rawStateID[0] && strcmp(row.rawStateID,row.item.stringID)));
}
bool sameProtectedSemantic(const ProtectedGroundItem& a,const ProtectedGroundItem& b) {
    if (!a.semanticLinks || !b.semanticLinks ||
        strcmp(a.nativeInstance,b.nativeInstance) ||
        a.row.zoneX!=b.row.zoneX || a.row.zoneY!=b.row.zoneY || a.row.floor!=b.row.floor ||
        a.row.x!=b.row.x || a.row.y!=b.row.y || a.row.z!=b.row.z || a.row.nativeOnGround!=b.row.nativeOnGround ||
        memcmp(&a.raw.identity.item,&b.raw.identity.item,sizeof(a.raw.identity.item)) ||
        a.raw.identity.condition!=b.raw.identity.condition || a.raw.identity.charges!=b.raw.identity.charges ||
        a.raw.identity.fullCharge!=b.raw.identity.fullCharge ||
        memcmp(a.raw.rotation,b.raw.rotation,sizeof(a.raw.rotation)) || a.raw.flags!=b.raw.flags ||
        a.raw.group || b.raw.group || !a.raw.physical || !b.raw.physical ||
        a.raw.inventory || b.raw.inventory || a.raw.equipped || b.raw.equipped) return false;
    for (unsigned i=0;i<4;++i) {
        const EnvironmentAnchor& x=a.links[i];const EnvironmentAnchor& y=b.links[i];
        if (a.nullLink[i]!=b.nullLink[i] || x.present!=y.present || x.type!=y.type ||
            x.actorOwner!=y.actorOwner || memcmp(x.actorKey,y.actorKey,sizeof(x.actorKey)) ||
            strcmp(x.sid,y.sid) || strcmp(x.instance,y.instance) ||
            x.x!=y.x || x.y!=y.y || x.z!=y.z) return false;
    }
    // When both observations actually have save envelopes, retain their saved
    // identity too. Never equate raw zone/inventory strings to envelope fields.
    const engine::GroundItemIdentityRow& x=a.raw.identity;const engine::GroundItemIdentityRow& y=b.raw.identity;
    return !savedEnvelope(x) || !savedEnvelope(y) ||
        (!strcmp(x.instanceID,y.instanceID) && !strcmp(x.sourceName,y.sourceName) &&
         !strcmp(x.instanceRef,y.instanceRef) && !strcmp(x.baseSID,y.baseSID));
}
bool readSavedKit(const engine::NativeEnvironmentInventoryRow& row,const unsigned int owner[5],
        engine::GroundItemIdentityRow* identity,void** physical,const char** reason=0) {
    unsigned int root[5],actual[5];bool inventory=false;InvItemEntry metadata;
    if (reason) *reason="kit_native_identity_unreadable";
    if (!engine::readGroundItemIdentity(row.hand,identity)) return false;
    const char* invalid=savedKitInputFailure(*identity);
    if (invalid) { if (reason) *reason=invalid;return false; }
    if (reason) *reason="kit_exact_local_inventory_membership_unproven";
    if (!engine::readPhysicalItemLocation(row.hand,root,&inventory,physical) || !inventory ||
        memcmp(root,owner,sizeof(root))) return false;
    if (reason) *reason="kit_full_recipe_hand_equipment_or_quantity_unreadable";
    if (!engine::readPhysicalItemMetadata(static_cast<Item*>(*physical),&metadata,actual) ||
        memcmp(actual,row.hand,sizeof(actual)) || !samePickupRecipe(metadata,row.item) ||
        metadata.quantity!=row.item.quantity || metadata.equipped!=row.item.equipped ||
        metadata.slot!=row.item.slot || metadata.section!=row.item.section ||
        !samePickupRecipe(identity->item,row.item) || identity->item.quantity!=row.item.quantity ||
        identity->item.equipped!=row.item.equipped || !_finite(identity->condition) ||
        identity->condition<0 || identity->condition>100 || !_finite(identity->charges) ||
        !_finite(identity->fullCharge)) return false;
    if (reason) *reason="kit_native_grade_or_source_context_unreadable";
    __try {
        Item* item=static_cast<Item*>(*physical);const int grade=item->getLevel();
        return item->isGear() && grade>=0 && grade<=254 && grade==(int)metadata.level &&
            !item->itemGroup && !item->getInventory();
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool dropSavedKit(const unsigned int owner[5],const engine::NativeEnvironmentInventoryRow& row,void* physical) {
    // One exact native call; no SID search, fabrication, visibility/position
    // writes, veto suspension or direct inventory membership mutation.
    __try {
        RootObject* actor=engine::resolveObjectByHand(owner);
        Item* item=static_cast<Item*>(physical);unsigned int holder[5],actual[5];
        if (!actor || !item || engine::resolveObjectByHand(row.hand)!=item ||
            !engine::readObjectHand(item,actual) || memcmp(actual,row.hand,sizeof(actual))) return false;
        rawNativeHand(item->getInventoryWeAreIn(),holder);
        Inventory* inventory=actor->getInventory();
        if (memcmp(holder,owner,sizeof(holder)) || !inventory || inventory->owner!=actor ||
            !item->isInInventory || item->isEquipped!=(row.item.equipped!=0) ||
            item->quantity!=(int)row.item.quantity || item->itemGroup || item->getInventory()) return false;
        inventory->dropItem(item);
        return true; // Submission only; complete later native reads prove the move.
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool roomNativeAnchor(const ScenarioContext&,unsigned int room[5],EnvironmentAnchor*,
    EnvironmentAnchor*,i32*,i32*,const char**,unsigned int tableHand[5]=0);
bool savedPropKnown(const engine::EnvironmentNativeRow& row) {
    // Tabletop props can be physical world roots with onGround()==false.
    // sourcePhysicalCensus proves loose world membership independently.
    return !row.object.group.present && row.object.loadedSource.present==1 &&
        environment::loadedSourceValid(row.object.loadedSource) && row.localLoadedSource.present==1 &&
        environment::loadedSourceValid(row.localLoadedSource) && row.loadedWitness.sourceRecordToken &&
        !memcmp(row.hand,row.loadedWitness.hand,sizeof(row.hand)) &&
        environment::protectedLoadedReadbackCurrent(row.loadedWitness,row.loadedWitness,
            engine::groundItemIdentityGeneration(),engine::nativeLoadedWorldItemSourceRevision());
}
bool savedPropPhysicalKey(const engine::GroundItemRow& row,
        const EnvironmentLoadedSourceDescriptor& key) {
    __try {
        RootObject* root=engine::resolveObjectByHand(row.hand);
        if (!root || !root->typeIsAnItem()) return false;
        engine::NativeLoadedWorldItemSource source={};
        return engine::readNativeZoneLoadedItemSource(static_cast<Item*>(root),&source) &&
            source.zoneX==key.zoneX && source.zoneZ==key.zoneZ &&
            !strcmp(source.sourceName,key.source) && !strcmp(source.stateUid,key.instance);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
class EnvironmentItemsScenario:public TimedScenario {
public:
    explicit EnvironmentItemsScenario(bool lifecycle,bool joinPickup=false):
        TimedScenario(lifecycle?"environment_items_lifecycle":joinPickup?"environment_items_join_pickup":"environment_items",1000),
        lifecycle_(lifecycle),joinPickup_(joinPickup),roomPinned_(false),baseline_(false),mutated_(false),requestAttempted_(false),
        changed_(false),unloaded_(false),returned_(false),reconnectAttempted_(false),reconnected_(false),failed_(false),
        x_(0),z_(0),initialEpoch_(0),initialLoad_(0),selectedId_(0),baselineWorldUnits_(0),recipient_(0),nextTravel_(0),nextProbe_(0),
        nextPrepare_(0),nextAdmission_(0),nextRawCensus_(0),sourceSelectionStartedMs_(0),rawGeneration_(0),rawCensuses_(0),samples_(0),postSamples_(0),emptyParentSeen_(false),
        sentinelAttempted_(false),sentinelPrepared_(false),sentinelStable_(false),sentinelWorld_(0),sentinelLoad_(0),sentinelGeneration_(0),
        sentinelStableMs_(0),fixtureLogMs_(0),fixtureLogs_(0),fixtureReason_("not_observed"),fixturePhase_("admission"),sentinelFailure_("native_drop_not_proven"),
        sentinelScopeRetired_(false),returnRebound_(false),reconnectAccepted_(false),reconnectLost_(false),reconnectRebound_(false),sentinelZoneInput_(false),awayConfirmed_(false) {
        memset(&regionActor_,0,sizeof(regionActor_));memset(&selected_,0,sizeof(selected_));memset(&emptyParent_,0,sizeof(emptyParent_));
        memset(&pickupRoom_,0,sizeof(pickupRoom_));memset(&selectedPhysical_,0,sizeof(selectedPhysical_));
        memset(&sentinelActor_,0,sizeof(sentinelActor_));memset(&sentinelItem_,0,sizeof(sentinelItem_));
        memset(&sentinelIdentity_,0,sizeof(sentinelIdentity_));memset(&sentinelGround_,0,sizeof(sentinelGround_));
        memset(travelTraceAttempts_,0,sizeof(travelTraceAttempts_));
        memset(&pickupBefore_,0,sizeof(pickupBefore_));
    }
    virtual bool requiresPairedWorld() const { return true; }
    virtual void onGameplay(const ScenarioContext& ctx) {
        if (ctx.elapsedMs>=nextPrepare_) { nextPrepare_=ctx.elapsedMs+1000;pin(ctx); }
        if (ctx.gameplayLive && ctx.elapsedMs>=nextProbe_) probe(ctx);
    }
    virtual bool readyToStart(const ScenarioContext& ctx) {
        if (ctx.elapsedMs<nextAdmission_) return false;
        nextAdmission_=ctx.elapsedMs+500;
        if (!ctx.gameplayLive) return rejectFixture(ctx,"admission","gameplay_not_live");
        if (!ctx.pairedWorldReady) return rejectFixture(ctx,"admission","paired_world_not_ready");
        if (!ctx.worldToken || !ctx.loadId) return rejectFixture(ctx,"admission","world_or_load_missing");
        if (!regionCurrent(ctx)) return rejectFixture(ctx,"admission","current_canonical_actor_region_missing");
        unsigned int room[5];EnvironmentAnchor anchor,target;i32 roomX=0,roomZ=0;const char* reason=0;
        if (!roomNativeAnchor(ctx,room,&anchor,&target,&roomX,&roomZ,&reason))
            return rejectFixture(ctx,"admission",reason);
        if (roomX!=x_ || roomZ!=z_) return rejectFixture(ctx,"admission","reported_bar_outside_current_claimed_actor_region");
        std::vector<engine::EnvironmentNativeRow> native;
        if (!engine::captureEnvironmentItems(ctx.gw,x_,z_,native))
            return rejectFixture(ctx,"admission","native_region_capture_incomplete");
        if (native.empty()) return rejectFixture(ctx,"admission","native_region_empty");
        if (!prepareSentinel(ctx)) return false;
        return protectedState(ctx,native,true);
    }
    virtual void onAdmissionFailed(const ScenarioContext& ctx) {
        passed_=false;
        rejectFixture(ctx,fixturePhase_,fixtureReason_,true);
    }
    virtual void onStart(const ScenarioContext& ctx) {
        sourceSelectionStartedMs_=ctx.elapsedMs;
        memset(travelTraceAttempts_,0,sizeof(travelTraceAttempts_));
        if (lifecycle_) actors_.clear();pin(ctx); // latch the actual post-arm player handles
        logLine("SCENARIO ENVIRONMENT required=native_claimed_actor_region_with_saved_unknown_ground_sentinel no_mock=1 commerce=0");
        probe(ctx);
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        // Intentional reconnect can synchronously retire the native scope.
        // Observe loss using scalars; never run native probes on a stale ctx.
        if (lifecycle_ && returnRebound_ && ctx.elapsedMs>=135000 &&
            ((!ctx.pairedSessionReady || !ctx.gameplayLive) ||
             (ctx.worldToken==sentinelWorld_ && ctx.loadId && ctx.loadId!=sentinelLoad_ &&
              (ctx.isHost || reconnectAccepted_))))
            reconnectLost_=true; // A completed new native load also positively proves scope retirement.
        const bool nativeSafe=ctx.gameplayLive && (!lifecycle_ || ctx.pairedSessionReady);
        if (!lifecycle_ && baseline_ && !nativeSafe) {
            failed_=true;rejectFixture(ctx,"sample","postbaseline_gameplay_not_live");
        }
        if (nativeSafe) {
            pin(ctx);
            if (ctx.elapsedMs>=nextProbe_) probe(ctx);
        }
        if (!roomPinned_ || !ctx.queryEnvironmentRegion || !ctx.queryEnvironmentItem || !ctx.queryEnvironmentScope) {
            if ((!lifecycle_ && baseline_) || ctx.elapsedMs>=15000) failed_=true;
        } else if (nativeSafe) {
            const bool current=!lifecycle_ || lifecycle(ctx);
            const bool away=lifecycle_ && ctx.elapsedMs>=40000 && ctx.elapsedMs<80000;
            if (current && (!lifecycle_ || ctx.pairedWorldReady) && evidenceDue(ctx.elapsedMs) && !away) sample(ctx);
        }
        const unsigned long duration=lifecycle_?(ctx.isHost?200000ul:190000ul):(ctx.isHost?70000ul:60000ul);
        if (ctx.elapsedMs<duration) return false;
        passed_=!failed_ && baseline_ && changed_ && postSamples_>=8 && !protected_.empty() && (pickupSide(ctx)?mutated_:true);
        if (lifecycle_) passed_=passed_ && unloaded_ && returned_ && returnRebound_ && !sentinelScopeRetired_ &&
            reconnected_ && ctx.pairedWorldReady && sentinelContext(ctx) &&
            (ctx.isHost || (reconnectAttempted_ && reconnectAccepted_ && reconnectRebound_));
        char line[640];_snprintf(line,sizeof(line)-1,
            "SCENARIO ENVIRONMENT TERMINAL side=%s t=%lu pass=%d failed=%d baseline=%d baselineRequires=nonempty_region_and_saved_sentinel protected=%u changed=%d mutated=%d completeCensuses=%u postSamples=%u requiredPostSamples=8 lifecycle=%d unloaded=%d returned=%d reconnectAttempted=%d reconnected=%d",
            ctx.isHost?"HOST":"JOIN",ctx.elapsedMs,passed_?1:0,failed_?1:0,baseline_?1:0,(unsigned)protected_.size(),
            changed_?1:0,mutated_?1:0,samples_,postSamples_,lifecycle_?1:0,unloaded_?1:0,returned_?1:0,reconnectAttempted_?1:0,reconnected_?1:0);
        line[sizeof(line)-1]=0;logLine(line);
        return true;
    }
private:
    bool lifecycle_,joinPickup_,roomPinned_,baseline_,mutated_,requestAttempted_,changed_,unloaded_,returned_,reconnectAttempted_,reconnected_,failed_;
    PickupActor regionActor_;i32 x_,z_;u32 initialEpoch_,initialLoad_;
    u64 selectedId_,baselineWorldUnits_;engine::EnvironmentNativeRow selected_;unsigned recipient_;
    unsigned long nextTravel_,nextProbe_,nextPrepare_,nextAdmission_,nextRawCensus_,sourceSelectionStartedMs_;
    unsigned rawGeneration_,rawCensuses_,samples_,postSamples_;
    EnvironmentAnchor emptyParent_;bool emptyParentSeen_;
    EnvironmentAnchor pickupRoom_;ProtectedGroundItem selectedPhysical_;
    std::vector<PickupActor> baselineActors_,scopedActors_;
    std::vector<std::vector<InvItemEntry> > baselineInventories_;
    InvXferPacket pickupBefore_;
    std::vector<engine::EnvironmentNativeRow> baselineNative_;
    std::vector<FixtureActor> actors_;
    std::vector<ProtectedGroundItem> protected_;
    bool sentinelAttempted_,sentinelPrepared_,sentinelStable_;
    u64 sentinelWorld_;u32 sentinelLoad_;unsigned sentinelGeneration_;
    DWORD sentinelStableMs_,fixtureLogMs_;unsigned fixtureLogs_;
    const char* fixtureReason_;const char* fixturePhase_;const char* sentinelFailure_;
    PickupActor sentinelActor_;engine::NativeEnvironmentInventoryRow sentinelItem_;
    engine::GroundItemIdentityRow sentinelIdentity_;ProtectedGroundItem sentinelGround_;
    bool sentinelScopeRetired_,returnRebound_,reconnectAccepted_,reconnectLost_,reconnectRebound_,sentinelZoneInput_,awayConfirmed_;
    unsigned travelTraceAttempts_[2];
    bool rejectFixture(const ScenarioContext& ctx,const char* phaseName,const char* reason,bool terminal=false) {
        fixturePhase_=phaseName;fixtureReason_=reason;const DWORD now=GetTickCount();
        if (sentinelAttempted_ && !sentinelPrepared_ && !strcmp(phaseName,"prepare")) sentinelFailure_=reason;
        if (terminal || (fixtureLogs_<32 && (!fixtureLogs_ || now-fixtureLogMs_>=5000))) {
            ++fixtureLogs_;fixtureLogMs_=now;char line[2048];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO ENVIRONMENT FIXTURE-REJECT side=%s phase=%s reason=%s terminal=%d t=%lu paired=%d world=%I64u load=%u identityGeneration=%u region=%d,%d attempted=%d prepared=%d actorOwner=%u itemHand=%u,%u,%u,%u,%u sid='%s' qty=%u equipped=%u savedInput=%d rawLoadedInput=%d rawStateType=%d rawState='%s' rawSource='%s' rawTruncated=%d rawFault=%d rawOverflow=%d",
                ctx.isHost?"HOST":"JOIN",phaseName,reason,terminal?1:0,ctx.elapsedMs,ctx.pairedWorldReady?1:0,
                ctx.worldToken,ctx.loadId,engine::groundItemIdentityGeneration(),x_,z_,sentinelAttempted_?1:0,
                sentinelPrepared_?1:0,sentinelActor_.owner,sentinelItem_.hand[0],sentinelItem_.hand[1],
                sentinelItem_.hand[2],sentinelItem_.hand[3],sentinelItem_.hand[4],sentinelItem_.item.stringID,
                (unsigned)sentinelItem_.item.quantity,(unsigned)sentinelItem_.item.equipped,sentinelIdentity_.savedInput?1:0,
                sentinelIdentity_.rawLoadedInput?1:0,sentinelIdentity_.rawStateType,sentinelIdentity_.rawStateID,
                sentinelIdentity_.rawSourceName,sentinelIdentity_.rawInputTruncated?1:0,sentinelIdentity_.rawInputFault?1:0,
                sentinelIdentity_.rawInputOverflow?1:0);
            line[sizeof(line)-1]=0;logLine(line);
        }
        return false;
    }
    bool sentinelContext(const ScenarioContext& ctx) {
        u32 owner=MAX_PLAYERS;unsigned int key[5];
        return !sentinelScopeRetired_ && ctx.worldToken==sentinelWorld_ && ctx.loadId==sentinelLoad_ &&
            engine::groundItemIdentityGeneration()==sentinelGeneration_ && regionCurrent(ctx) &&
            ctx.queryClaimedActor && ctx.queryClaimedActor(sentinelActor_.hand,&owner,key) &&
            owner==ctx.localId && owner==sentinelActor_.owner && !memcmp(key,sentinelActor_.key,sizeof(key));
    }
    bool rebindProtected(const ScenarioContext& ctx,const std::vector<engine::EnvironmentNativeRow>& managed,
            const procedural::NativeCensusFence* proof) {
        const unsigned generation=engine::groundItemIdentityGeneration();
        const bool returning=!returnRebound_ && unloaded_ && returned_ &&
            ctx.elapsedMs>=80000 && ctx.elapsedMs<135000 && ctx.loadId==sentinelLoad_ &&
            generation==sentinelGeneration_;
        const bool reconnecting=returnRebound_ && !reconnectRebound_ && ctx.elapsedMs>=135000 &&
            ctx.loadId!=sentinelLoad_ && (ctx.isHost?reconnectLost_:reconnectAccepted_);
        if (!lifecycle_ || !baseline_ || !sentinelScopeRetired_ || protected_.empty() ||
            (!returning && !reconnecting) || !ctx.gameplayLive || !ctx.pairedWorldReady ||
            ctx.worldToken!=sentinelWorld_ || !ctx.loadId || !proof ||
            !proof->current(engine::environmentOriginRevision()))
            return rejectFixture(ctx,"rebind","intentional_transition_or_fresh_scope_proof_missing");
        u64 world=0;u32 load=0,scope=0,epoch=0,digest=0;unsigned count=0;
        if (!ctx.queryEnvironmentScope(x_,z_,&world,&load,&scope) ||
            !ctx.queryEnvironmentRegion(x_,z_,&epoch,&digest,&count) ||
            world!=ctx.worldToken || load!=ctx.loadId || !scope || !epoch || !digest || count!=managed.size())
            return rejectFixture(ctx,"rebind","current_complete_authority_region_missing");
        std::vector<PickupActor> claims;
        if (!regionCurrent(ctx) || !claimedActors(ctx,claims) || claims.size()!=baselineActors_.size())
            return rejectFixture(ctx,"rebind","complete_canonical_claim_roster_missing");
        unsigned actor=(unsigned)claims.size(),sentinel=(unsigned)protected_.size();
        for (unsigned i=0;i<claims.size();++i) {
            if (!sameActor(claims[i],baselineActors_[i]))
                return rejectFixture(ctx,"rebind","canonical_actor_role_or_identity_changed");
            Character* current=engine::resolveCharByHand(claims[i].hand[3],claims[i].hand[4],
                claims[i].hand[0],claims[i].hand[1],claims[i].hand[2]);
            unsigned int actual[5];
            if (!current || !engine::readObjectHand(current,actual) || memcmp(actual,claims[i].hand,sizeof(actual)))
                return rejectFixture(ctx,"rebind","current_actor_native_roundtrip_failed");
            if (sameActor(claims[i],sentinelActor_)) actor=i;
        }
        for (unsigned i=0;i<protected_.size();++i)
            if (!memcmp(protected_[i].row.hand,sentinelItem_.hand,sizeof(sentinelItem_.hand))) sentinel=i;
        if (actor==claims.size() || claims[actor].owner!=ctx.localId || sentinel==protected_.size())
            return rejectFixture(ctx,"rebind","original_local_actor_or_sentinel_witness_missing");
        static engine::GroundItemRow rows[ENVIRONMENT_ITEMS_MAX],closing[ENVIRONMENT_ITEMS_MAX];
        engine::GroundItemCensusStatus before,end;
        const unsigned n=engine::captureLoadedGroundItems(ctx.gw,rows,ENVIRONMENT_ITEMS_MAX,&before);
        if (!before.complete || before.written!=n || n>=ENVIRONMENT_ITEMS_MAX)
            return rejectFixture(ctx,"rebind","fresh_exhaustive_ground_census_incomplete");
        std::sort(rows,rows+n,rawCandidateLess);
        std::vector<ProtectedGroundItem> matched(protected_.size());
        std::vector<unsigned> hits(protected_.size(),0);
        for (unsigned i=0;i<n;++i) {
            if (i && !memcmp(rows[i-1].hand,rows[i].hand,sizeof(rows[i].hand)))
                return rejectFixture(ctx,"rebind","fresh_census_duplicate_full_hand");
            if (rows[i].zoneX!=x_ || rows[i].zoneY!=z_) continue;
            bool known=false;
            for (unsigned j=0;j<managed.size();++j)
                if (!memcmp(rows[i].hand,managed[j].hand,sizeof(rows[i].hand))) { known=true;break; }
            if (known) continue;
            engine::GroundItemIdentityRow identity;
            if (!engine::readGroundItemIdentity(rows[i].hand,&identity) || identity.identityTruncated)
                return rejectFixture(ctx,"rebind","unknown_current_identity_unreadable");
            bool possible=savedEnvelope(identity);
            for (unsigned j=0;j<protected_.size();++j)
                if (samePickupRecipe(identity.item,protected_[j].raw.identity.item) &&
                    rows[i].x==protected_[j].row.x && rows[i].y==protected_[j].row.y && rows[i].z==protected_[j].row.z)
                    possible=true;
            if (!possible) continue; // Discovery only; final match uses ALL state and typed links.
            ProtectedGroundItem member;
            if (!readProtectedGround(ctx,rows[i],true,&member))
                return rejectFixture(ctx,"rebind","complete_physical_or_typed_persistent_owner_witness_missing");
            unsigned match=(unsigned)protected_.size(),matches=0;
            for (unsigned j=0;j<protected_.size();++j)
                if (sameProtectedSemantic(protected_[j],member)) { match=j;++matches; }
            if (!matches && !savedEnvelope(identity)) continue;
            if (matches!=1 || ++hits[match]!=1)
                return rejectFixture(ctx,"rebind","prior_saved_unknown_set_changed_or_semantically_ambiguous");
            const bool retained=savedIdentity(protected_[match].raw.identity,member.raw.identity);
            if ((!retained && !savedGroundInput(member.raw.identity)) ||
                (retained && !savedGroundInput(member.raw.identity) && !savedKitInput(member.raw.identity)))
                return rejectFixture(ctx,"rebind","current_typed_saved_ground_input_missing");
            u64 id=0;u32 itemEpoch=0,itemDigest=0;
            if (ctx.queryEnvironmentItem(rows[i].hand,&id,&itemEpoch,&itemDigest) ||
                engine::environmentItemInteraction(rows[i].hand)!=0)
                return rejectFixture(ctx,"rebind","prior_unknown_now_has_env_authority");
            matched[match]=member;
        }
        for (unsigned i=0;i<hits.size();++i)
            if (hits[i]!=1) return rejectFixture(ctx,"rebind","original_protected_set_or_exact_sentinel_missing");
        const unsigned closed=engine::captureLoadedGroundItems(ctx.gw,closing,ENVIRONMENT_ITEMS_MAX,&end);
        if (!end.complete || end.written!=closed || closed!=n ||
            generation!=engine::groundItemIdentityGeneration() ||
            before.registryItems!=end.registryItems || before.activeZones!=end.activeZones ||
            before.loadedZones!=end.loadedZones || before.groundItems!=end.groundItems ||
            before.notGround!=end.notGround || before.inventoryItems!=end.inventoryItems ||
            before.equippedItems!=end.equippedItems)
            return rejectFixture(ctx,"rebind","fresh_ground_census_closure_failed");
        std::sort(closing,closing+closed,rawCandidateLess);
        for (unsigned i=0;i<n;++i)
            if (!sameRawCandidate(rows[i],closing[i]))
                return rejectFixture(ctx,"rebind","fresh_full_ground_set_changed_during_match");
        for (unsigned i=0;i<matched.size();++i) {
            ProtectedGroundItem again;u64 id=0;u32 itemEpoch=0,itemDigest=0;
            if (!readProtectedGround(ctx,matched[i].row,true,&again) ||
                !sameProtectedGround(matched[i],again) || !sameProtectedSemantic(matched[i],again) ||
                ctx.queryEnvironmentItem(again.row.hand,&id,&itemEpoch,&itemDigest) ||
                engine::environmentItemInteraction(again.row.hand)!=0)
                return rejectFixture(ctx,"rebind","fresh_full_witness_or_unknown_authority_changed_during_match");
        }
        std::vector<PickupActor> confirmed;
        if (!claimedActors(ctx,confirmed) || confirmed.size()!=claims.size())
            return rejectFixture(ctx,"rebind","closing_claim_roster_incomplete");
        for (unsigned i=0;i<claims.size();++i)
            if (!sameActor(claims[i],confirmed[i]) || memcmp(claims[i].hand,confirmed[i].hand,sizeof(claims[i].hand)))
                return rejectFixture(ctx,"rebind","closing_claim_identity_changed");
        u64 checkedWorld=0;u32 checkedLoad=0,checkedScope=0,checkedEpoch=0,checkedDigest=0;unsigned checkedCount=0;
        if (!ctx.queryEnvironmentScope(x_,z_,&checkedWorld,&checkedLoad,&checkedScope) ||
            !ctx.queryEnvironmentRegion(x_,z_,&checkedEpoch,&checkedDigest,&checkedCount) ||
            checkedWorld!=world || checkedLoad!=load || checkedScope!=scope ||
            checkedEpoch!=epoch || checkedDigest!=digest || checkedCount!=count ||
            generation!=engine::groundItemIdentityGeneration() ||
            !proof->current(engine::environmentOriginRevision()) || !regionCurrent(ctx))
            return rejectFixture(ctx,"rebind","closing_authority_scope_region_or_generation_changed");
        const engine::GroundItemIdentityRow& fresh=matched[sentinel].raw.identity;
        char line[4096];const int length=_snprintf(line,sizeof(line)-1,
            "SCENARIO ENVIRONMENT SENTINEL-REBIND side=%s transition=%s world=%I64u oldLoad=%u load=%u oldGeneration=%u identityGeneration=%u scope=%u epoch=%u digest=%08x protected=%u priorSetBijection=1 semanticStateUnchanged=1 censusClosed=1 oldHand=%u,%u,%u,%u,%u hand=%u,%u,%u,%u,%u oldSavedInput=%d savedInput=%d oldRawStateType=%d rawStateType=%d oldRawState='%s' oldRawSource='%s' rawState='%s' rawSource='%s' oldNativeInstance='%s' nativeInstance='%s' envAuthority=none",
            ctx.isHost?"HOST":"JOIN",returning?"native_unload_return":"native_reconnect_new_load",
            world,sentinelLoad_,load,sentinelGeneration_,generation,scope,epoch,digest,(unsigned)matched.size(),
            sentinelItem_.hand[0],sentinelItem_.hand[1],sentinelItem_.hand[2],sentinelItem_.hand[3],sentinelItem_.hand[4],
            matched[sentinel].row.hand[0],matched[sentinel].row.hand[1],matched[sentinel].row.hand[2],
            matched[sentinel].row.hand[3],matched[sentinel].row.hand[4],sentinelIdentity_.savedInput?1:0,
            fresh.savedInput?1:0,sentinelIdentity_.rawStateType,fresh.rawStateType,
            sentinelIdentity_.rawStateID,sentinelIdentity_.rawSourceName,fresh.rawStateID,fresh.rawSourceName,
            protected_[sentinel].nativeInstance,matched[sentinel].nativeInstance);
        if (length<0 || length>=(int)sizeof(line)-1)
            return rejectFixture(ctx,"rebind","complete_rebind_evidence_exceeds_bound");
        line[sizeof(line)-1]=0;
        // Commit only the bijective match of the ENTIRE previous set. No
        // expected physical state, role, quantity or saved envelope is reset.
        sentinelActor_=claims[actor];regionActor_=claims[0];
        memcpy(sentinelItem_.hand,matched[sentinel].row.hand,sizeof(sentinelItem_.hand));
        sentinelIdentity_=matched[sentinel].raw.identity;sentinelGround_=matched[sentinel];
        sentinelZoneInput_=!savedKitInput(sentinelIdentity_);
        sentinelLoad_=load;sentinelGeneration_=generation;sentinelScopeRetired_=false;
        sentinelStable_=true;sentinelStableMs_=GetTickCount();postSamples_=0;
        protected_.swap(matched);
        scopedActors_.swap(claims);
        if (returning) returnRebound_=true;else reconnectRebound_=true;
        logLine(line);
        phase(ctx,returning?"protected_set_rebound_after_native_return":"protected_set_rebound_after_native_reconnect",true);
        return rejectFixture(ctx,"stabilize","rebound_full_set_awaiting_fresh_unchanged_sample");
    }
    bool prepareSentinel(const ScenarioContext& ctx) {
        if (sentinelAttempted_) {
            if (!sentinelPrepared_) return rejectFixture(ctx,"prepare",sentinelFailure_);
            return sentinelContext(ctx) || rejectFixture(ctx,"prepare","sentinel_world_load_generation_or_owner_changed");
        }
        std::vector<PickupActor> claims;
        if (!claimedActors(ctx,claims)) return rejectFixture(ctx,"prepare","full_claim_roster_missing");
        bool local=false,other=false;u32 otherOwner=MAX_PLAYERS;
        for (unsigned i=0;i<claims.size();++i) {
            if (claims[i].owner==ctx.localId) local=true;
            else if (!other) { other=true;otherOwner=claims[i].owner; }
            else if (claims[i].owner!=otherOwner) return rejectFixture(ctx,"prepare","more_than_two_claim_owners");
        }
        if (!local || !other) return rejectFixture(ctx,"prepare","both_real_claim_owners_required");
        unsigned gear=0;const char* kitReason="kit_native_saved_input_witness_missing";
        for (unsigned a=0;a<claims.size();++a) {
            if (claims[a].owner!=ctx.localId) continue;
            Character* actor=engine::resolveCharByHand(claims[a].hand[3],claims[a].hand[4],
                claims[a].hand[0],claims[a].hand[1],claims[a].hand[2]);
            i32 x=0,z=0;
            if (!actor || !engine::proceduralRegionAtObject(actor,&x,&z) || x!=x_ || z!=z_) continue;
            std::vector<engine::NativeEnvironmentInventoryRow> before;
            if (!engine::captureEnvironmentPickupInventory(ctx.gw,claims[a].hand,before) ||
                before.size()>=INV_SNAPSHOT_ITEMS_MAX) return rejectFixture(ctx,"prepare","local_inventory_tree_incomplete");
            for (unsigned i=0;i<before.size();++i) {
                const engine::NativeEnvironmentInventoryRow& row=before[i];
                if ((row.item.itemType!=(u32)WEAPON && row.item.itemType!=(u32)ARMOUR) ||
                    row.item.quantity!=1 || row.item.parentIdx || row.item.locked) continue;
                ++gear;sentinelActor_=claims[a];sentinelItem_=row;
                void* physical=0;
                if (!readSavedKit(row,claims[a].hand,&sentinelIdentity_,&physical,&kitReason)) continue;
                sentinelWorld_=ctx.worldToken;sentinelLoad_=ctx.loadId;
                sentinelGeneration_=engine::groundItemIdentityGeneration();
                std::vector<PickupActor> closing;
                if (!claimedActors(ctx,closing) || closing.size()!=claims.size())
                    return rejectFixture(ctx,"prepare","claim_roster_changed_before_drop");
                for (unsigned c=0;c<claims.size();++c)
                    if (!sameActor(claims[c],closing[c]) || memcmp(claims[c].hand,closing[c].hand,sizeof(claims[c].hand)))
                        return rejectFixture(ctx,"prepare","claim_identity_changed_before_drop");
                engine::GroundItemIdentityRow checked;void* checkedPhysical=0;
                if (!sentinelContext(ctx) || !readSavedKit(row,claims[a].hand,&checked,&checkedPhysical) ||
                    checkedPhysical!=physical || !savedIdentity(sentinelIdentity_,checked) ||
                    checked.condition!=sentinelIdentity_.condition || checked.charges!=sentinelIdentity_.charges ||
                    checked.fullCharge!=sentinelIdentity_.fullCharge || !sentinelContext(ctx))
                    return rejectFixture(ctx,"prepare","saved_kit_exact_readback_changed_before_drop");
                // Never retry a submitted native drop, including a fault or an
                // inconclusive readback. A second attempt could move another item.
                sentinelAttempted_=true;
                if (!dropSavedKit(claims[a].hand,row,physical))
                    return rejectFixture(ctx,"prepare","native_exact_drop_rejected_or_faulted");
                std::vector<engine::NativeEnvironmentInventoryRow> after;
                if (!engine::captureEnvironmentPickupInventory(ctx.gw,claims[a].hand,after) ||
                    after.size()+1!=before.size())
                    return rejectFixture(ctx,"prepare","post_drop_inventory_tree_or_cardinality_changed");
                for (unsigned b=0;b<before.size();++b) {
                    if (b==i) continue;
                    unsigned found=0;
                    for (unsigned c=0;c<after.size();++c) if (!memcmp(before[b].hand,after[c].hand,sizeof(row.hand))) {
                        InvItemEntry old=before[b].item,current=after[c].item;
                        const unsigned int* oldParent=old.parentIdx?before[old.parentIdx-1].hand:claims[a].hand;
                        const unsigned int* newParent=current.parentIdx?after[current.parentIdx-1].hand:claims[a].hand;
                        if (memcmp(oldParent,newParent,sizeof(row.hand)))
                            return rejectFixture(ctx,"prepare","post_drop_other_item_parent_changed");
                        old.parentIdx=current.parentIdx=0;
                        if (memcmp(&old,&current,sizeof(old)))
                            return rejectFixture(ctx,"prepare","post_drop_other_item_recipe_equipment_or_quantity_changed");
                        ++found;
                    }
                    if (found!=1) return rejectFixture(ctx,"prepare","post_drop_other_item_full_hand_missing_or_duplicate");
                }
                for (unsigned c=0;c<after.size();++c) if (!memcmp(row.hand,after[c].hand,sizeof(row.hand)))
                    return rejectFixture(ctx,"prepare","dropped_item_still_in_inventory");
                engine::GroundItemIdentityRow grounded;unsigned int root[5];bool inventory=true;void* dropped=0;
                if (!engine::readPhysicalItemLocation(row.hand,root,&inventory,&dropped) || inventory || dropped!=physical ||
                    !engine::readGroundItemIdentity(row.hand,&grounded) || !savedKitInput(grounded) ||
                    !savedIdentity(sentinelIdentity_,grounded) || !samePickupRecipe(row.item,grounded.item) ||
                    grounded.item.quantity!=1 || grounded.item.equipped ||
                    grounded.condition!=sentinelIdentity_.condition || grounded.charges!=sentinelIdentity_.charges ||
                    grounded.fullCharge!=sentinelIdentity_.fullCharge || !sentinelContext(ctx))
                    return rejectFixture(ctx,"prepare","native_ground_saved_identity_or_quantity_conservation_unproven");
                sentinelPrepared_=true;
                char line[2048];_snprintf(line,sizeof(line)-1,
                    "SCENARIO ENVIRONMENT SENTINEL-DROP side=%s world=%I64u load=%u identityGeneration=%u owner=%u actorKey=%u,%u,%u,%u,%u hand=%u,%u,%u,%u,%u sid='%s' qty=1 beforeEquipped=%u inventoryBefore=%u inventoryAfter=%u savedEnvelope=%d rawLoadedInput=%d rawStateType=%d rawState='%s' rawSource='%s' instance='%s' source='%s' firstTimeKnown=%d nativeDropCalls=1",
                    ctx.isHost?"HOST":"JOIN",sentinelWorld_,sentinelLoad_,sentinelGeneration_,sentinelActor_.owner,
                    sentinelActor_.key[0],sentinelActor_.key[1],sentinelActor_.key[2],sentinelActor_.key[3],sentinelActor_.key[4],
                    row.hand[0],row.hand[1],row.hand[2],row.hand[3],row.hand[4],row.item.stringID,(unsigned)row.item.equipped,
                    (unsigned)before.size(),(unsigned)after.size(),savedEnvelope(grounded)?1:0,grounded.rawLoadedInput?1:0,
                    grounded.rawStateType,grounded.rawStateID,grounded.rawSourceName,grounded.instanceID,grounded.sourceName,grounded.savedInput?1:0);
                line[sizeof(line)-1]=0;logLine(line);
                return true;
            }
        }
        return rejectFixture(ctx,"prepare",!gear?"no_exact_local_top_level_single_weapon_or_armour":kitReason);
    }
    void phase(const ScenarioContext& ctx,const char* name,bool ok) {
        char b[256];_snprintf(b,sizeof(b)-1,"SCENARIO ENVIRONMENT PHASE side=%s name=%s ok=%d t=%lu",ctx.isHost?"HOST":"JOIN",name,ok?1:0,ctx.elapsedMs);b[sizeof(b)-1]=0;logLine(b);
    }
    unsigned stage(unsigned long t) const {
        return !lifecycle_?(t>=sourceSelectionStartedMs_ && t-sourceSelectionStartedMs_<10000?0:1):
            (t<10000?0:t<40000?1:t<80000?2:t<135000?3:4);
    }
    bool pickupSide(const ScenarioContext& ctx) const { return joinPickup_?!ctx.isHost:ctx.isHost; }
    void pin(const ScenarioContext& ctx) {
        if (!roomPinned_) {
            std::vector<PickupActor> current;
            if (!claimedActors(ctx,current)) return;
            Character* actor=engine::resolveCharByHand(current[0].hand[3],current[0].hand[4],
                current[0].hand[0],current[0].hand[1],current[0].hand[2]);
            if (!actor || !engine::proceduralRegionAtObject(actor,&x_,&z_)) return;
            regionActor_=current[0];roomPinned_=true;
        }
        if (!lifecycle_ || !actors_.empty()) return;
        Character* chars[128];unsigned n=0;if (!fixtureActors(ctx.gw,chars,&n)) return;
        std::vector<FixtureActor> captured;
        for (unsigned i=0;i<n;++i) {
            FixtureActor actor;
            if (!engine::readObjectHand(chars[i],actor.hand) || !engine::readPos(chars[i],&actor.x,&actor.y,&actor.z)) return;
            captured.push_back(actor);
        }
        actors_.swap(captured);
    }
    bool regionCurrent(const ScenarioContext& ctx) {
        std::vector<PickupActor> current;
        if (!roomPinned_ || !claimedActors(ctx,current) || !sameActor(current[0],regionActor_)) return false;
        Character* actor=engine::resolveCharByHand(current[0].hand[3],current[0].hand[4],
            current[0].hand[0],current[0].hand[1],current[0].hand[2]);
        i32 x=0,z=0;return actor && engine::proceduralRegionAtObject(actor,&x,&z) && x==x_ && z==z_;
    }
    void probe(const ScenarioContext& ctx) {
        nextProbe_=ctx.elapsedMs+5000;
        const unsigned generation=engine::groundItemIdentityGeneration();const DWORD beginMs=GetTickCount();
        static engine::GroundItemRow rows[ENVIRONMENT_ITEMS_MAX];engine::GroundItemCensusStatus status;
        const unsigned n=engine::captureLoadedEnvironmentItemCandidates(ctx.gw,rows,ENVIRONMENT_ITEMS_MAX,&status);
        char line[4096];_snprintf(line,sizeof(line)-1,
            "SCENARIO ENVIRONMENT FIXTURE side=%s t=%lu roomPinned=%d roomSelection=lowest_current_claimed_owner_and_canonical_key hooks=%d rawComplete=%d registry=%u candidates=%u ground=%u notGround=%u inventory=%u equipped=%u unresolved=%u loading=%u noContent=%u overflow=%u unavailable=%d fault=%d",
            ctx.isHost?"HOST":"JOIN",ctx.elapsedMs,roomPinned_?1:0,engine::environmentItemHooksReady()?1:0,status.complete?1:0,
            status.registryItems,n,status.groundItems,status.notGround,status.inventoryItems,status.equippedItems,status.unresolved,status.loadingZones,status.noContentZones,
            status.overflow,status.unavailable?1:0,status.fault?1:0);line[sizeof(line)-1]=0;logLine(line);
        // Compact discovery retains its five-second cadence. Full dumps are
        // bounded to three per native identity generation, at least 15s apart.
        if (rawGeneration_!=generation) { rawGeneration_=generation;rawCensuses_=0;nextRawCensus_=0; }
        if (rawCensuses_>=3 || ctx.elapsedMs<nextRawCensus_ || !n) return;
        nextRawCensus_=ctx.elapsedMs+15000;
        const unsigned census=++rawCensuses_;
        std::sort(rows,rows+n,rawCandidateLess);
        _snprintf(line,sizeof(line)-1,
            "SCENARIO ENVIRONMENT RAW-BEGIN side=%s census=%u t=%lu observeOnly=1 admission=unchanged acceptance=none nativeWorld=%p world=%I64u load=%u identityGeneration=%u scope=all_loaded_native_world_candidates cap=%u candidates=%u registryComplete=%d",
            ctx.isHost?"HOST":"JOIN",census,ctx.elapsedMs,ctx.gw,ctx.worldToken,ctx.loadId,generation,
            (unsigned)ENVIRONMENT_ITEMS_MAX,n,status.complete?1:0);
        line[sizeof(line)-1]=0;logLine(line);
        unsigned readable=0,unknown=0,groupMembers=0,groupSources=0,duplicates=0,formatErrors=0;
        for (unsigned i=0;i<n;++i) {
            if (i && !memcmp(rows[i-1].hand,rows[i].hand,sizeof(rows[i].hand))) ++duplicates;
            RawEnvironmentMember member;const bool nativeRead=readRawEnvironmentMember(rows[i],&member);
            const engine::GroundItemIdentityRow& identity=member.identity;
            if (nativeRead) ++readable;
            engine::NativeEnvironmentGroupSource source;memset(&source,0,sizeof(source));
            const bool groupKnown=nativeRead && member.group &&
                engine::readNativeEnvironmentGroupSource(member.group,&source) && source.complete &&
                source.identityGeneration==generation;
            if (!groupKnown) memset(&source,0,sizeof(source));
            if (nativeRead && member.group) { ++groupMembers;if (groupKnown) ++groupSources; }
            const bool savedKnown=nativeRead && identity.savedInput && !identity.identityTruncated &&
                identity.instanceID[0] && identity.sourceName[0] && identity.baseSID[0];
            const bool provenanceKnown=groupKnown || savedKnown;
            if (!provenanceKnown) ++unknown;
            int length=_snprintf(line,sizeof(line)-1,
                "SCENARIO ENVIRONMENT RAW side=%s census=%u ordinal=%u observeOnly=1 nativeReadable=%d region=%d,%d hand=%u,%u,%u,%u,%u sid='%s' type=%u qty=%u quality=%u locked=%u manufacturer='%s' material='%s' grade=%u condition=%.9g charges=%.9g/%.9g pos=%.9g,%.9g,%.9g rot=%.9g,%.9g,%.9g,%.9g floor=%d nativeOnGround=%d physical=%d inventory=%d equipped=%d flags=%u truncated=%d",
                ctx.isHost?"HOST":"JOIN",census,i+1,nativeRead?1:0,rows[i].zoneX,rows[i].zoneY,
                rows[i].hand[0],rows[i].hand[1],rows[i].hand[2],rows[i].hand[3],rows[i].hand[4],
                identity.item.stringID,identity.item.itemType,(unsigned)identity.item.quantity,(unsigned)identity.item.quality,
                (unsigned)identity.item.locked,identity.item.manufacturer,identity.item.material,(unsigned)identity.item.level,
                identity.condition,identity.charges,identity.fullCharge,rows[i].x,rows[i].y,rows[i].z,
                member.rotation[0],member.rotation[1],member.rotation[2],member.rotation[3],rows[i].floor,
                rows[i].nativeOnGround?1:0,member.physical?1:0,member.inventory?1:0,member.equipped?1:0,member.flags,identity.identityTruncated?1:0);
            if (length<0) ++formatErrors;line[sizeof(line)-1]=0;logLine(line);
            length=_snprintf(line,sizeof(line)-1,
                "SCENARIO ENVIRONMENT RAW-IDENTITY side=%s census=%u ordinal=%u observeOnly=1 nativeReadable=%d insideBuilding=%u,%u,%u,%u,%u properOwner=%u,%u,%u,%u,%u persistentOwner=%u,%u,%u,%u,%u inventoryOwner=%u,%u,%u,%u,%u provenance=%s savedInput=%d firstTime=%s instance='%s' source='%s' ref='%s' base='%s' rawLoadedInput=%d rawStateType=%d rawState='%s' rawSource='%s' rawTruncated=%d rawFault=%d rawOverflow=%d",
                ctx.isHost?"HOST":"JOIN",census,i+1,nativeRead?1:0,
                identity.insideBuilding[0],identity.insideBuilding[1],identity.insideBuilding[2],identity.insideBuilding[3],identity.insideBuilding[4],
                identity.properOwner[0],identity.properOwner[1],identity.properOwner[2],identity.properOwner[3],identity.properOwner[4],
                member.persistentOwner[0],member.persistentOwner[1],member.persistentOwner[2],member.persistentOwner[3],member.persistentOwner[4],
                identity.inventoryOwner[0],identity.inventoryOwner[1],identity.inventoryOwner[2],identity.inventoryOwner[3],identity.inventoryOwner[4],
                provenanceKnown?"native-observed":"unknown",identity.savedInput?1:0,savedKnown?(identity.firstTime?"true":"false"):"unknown",
                identity.instanceID,identity.sourceName,identity.instanceRef,identity.baseSID,identity.rawLoadedInput?1:0,identity.rawStateType,
                identity.rawStateID,identity.rawSourceName,identity.rawInputTruncated?1:0,identity.rawInputFault?1:0,identity.rawInputOverflow?1:0);
            if (length<0) ++formatErrors;line[sizeof(line)-1]=0;logLine(line);
            length=_snprintf(line,sizeof(line)-1,
                "SCENARIO ENVIRONMENT RAW-GROUP side=%s census=%u ordinal=%u observeOnly=1 membership=%s opaqueGroup=%p opaqueGroupDereferenced=0 provenance=%s complete=%d identityGeneration=%u groupHand=%u,%u,%u,%u,%u homeHand=%u,%u,%u,%u,%u groupSID='%s' source='%s' instance='%s' firstTime=%s originProof=none admission=unchanged",
                ctx.isHost?"HOST":"JOIN",census,i+1,nativeRead?(member.group?"member":"none"):"unknown",member.group,
                groupKnown?"native-factory-observed":"unknown",groupKnown?1:0,source.identityGeneration,
                source.groupHand[0],source.groupHand[1],source.groupHand[2],source.groupHand[3],source.groupHand[4],
                source.homeHand[0],source.homeHand[1],source.homeHand[2],source.homeHand[3],source.homeHand[4],
                source.groupSID,source.sourceName,source.instanceID,groupKnown?(source.firstTime?"true":"false"):"unknown");
            if (length<0) ++formatErrors;line[sizeof(line)-1]=0;logLine(line);
        }
        static engine::GroundItemRow closing[ENVIRONMENT_ITEMS_MAX];engine::GroundItemCensusStatus end;
        const unsigned closed=engine::captureLoadedEnvironmentItemCandidates(ctx.gw,closing,ENVIRONMENT_ITEMS_MAX,&end);
        const unsigned endGeneration=engine::groundItemIdentityGeneration();
        std::sort(closing,closing+closed,rawCandidateLess);
        bool closure=status.complete && end.complete && generation==endGeneration && n==closed &&
            status.registryItems==end.registryItems && status.activeZones==end.activeZones &&
            status.loadedZones==end.loadedZones && status.groundItems==end.groundItems &&
            status.notGround==end.notGround && status.inventoryItems==end.inventoryItems && status.equippedItems==end.equippedItems;
        for (unsigned i=0;closure && i<n;++i) closure=sameRawCandidate(rows[i],closing[i]);
        const bool nativeComplete=closure && readable==n && !duplicates && !formatErrors;
        const bool provenanceComplete=!unknown && groupSources==groupMembers;
        _snprintf(line,sizeof(line)-1,
            "SCENARIO ENVIRONMENT RAW-END side=%s census=%u t=%lu observeOnly=1 admission=unchanged acceptance=none nativeWorld=%p world=%I64u load=%u beginMs=%lu endMs=%lu identityGeneration=%u,%u candidates=%u emitted=%u closingCandidates=%u nativeReadable=%u duplicates=%u formatErrors=%u groupMembers=%u groupSources=%u unknownProvenance=%u registryComplete=%d,%d closureComplete=%d nativeComplete=%d provenanceComplete=%d complete=%d overflow=%u,%u unresolved=%u,%u loading=%u,%u noContent=%u,%u unavailable=%d,%d fault=%d,%d originProof=none",
            ctx.isHost?"HOST":"JOIN",census,ctx.elapsedMs,ctx.gw,ctx.worldToken,ctx.loadId,beginMs,GetTickCount(),generation,endGeneration,
            n,n,closed,readable,duplicates,formatErrors,groupMembers,groupSources,unknown,status.complete?1:0,end.complete?1:0,
            closure?1:0,nativeComplete?1:0,provenanceComplete?1:0,nativeComplete && provenanceComplete?1:0,
            status.overflow,end.overflow,status.unresolved,end.unresolved,status.loadingZones,end.loadingZones,status.noContentZones,end.noContentZones,
            status.unavailable?1:0,end.unavailable?1:0,status.fault?1:0,end.fault?1:0);
        line[sizeof(line)-1]=0;logLine(line);
    }
    bool protectedState(const ScenarioContext& ctx,const std::vector<engine::EnvironmentNativeRow>& managed,bool capture,
            const procedural::NativeCensusFence* proof=0) {
        if (lifecycle_ && baseline_ && sentinelScopeRetired_) return rebindProtected(ctx,managed,proof);
        if (!sentinelPrepared_ || !sentinelContext(ctx))
            return rejectFixture(ctx,"protected","prepared_sentinel_world_load_generation_or_owner_missing");
        static engine::GroundItemRow rows[ENVIRONMENT_ITEMS_MAX],closing[ENVIRONMENT_ITEMS_MAX];
        engine::GroundItemCensusStatus status,end;const unsigned generation=engine::groundItemIdentityGeneration();
        const unsigned n=engine::captureLoadedGroundItems(ctx.gw,rows,ENVIRONMENT_ITEMS_MAX,&status);
        if (!status.complete || status.overflow || status.unresolved || status.loadingZones || status.noContentZones ||
            status.unavailable || status.fault || status.written!=n || n>=ENVIRONMENT_ITEMS_MAX)
            return rejectFixture(ctx,"protected",status.fault?"ground_census_fault":status.overflow?"ground_census_overflow":
                status.unresolved?"ground_census_unresolved":status.loadingZones?"ground_census_loading":
                status.noContentZones?"ground_census_no_content":status.unavailable?"ground_census_unavailable":"ground_census_incomplete");
        std::sort(rows,rows+n,rawCandidateLess);
        std::vector<ProtectedGroundItem> unknown;unsigned sentinelMatches=0;
        for (unsigned i=0;i<n;++i) {
            if (i && !memcmp(rows[i-1].hand,rows[i].hand,sizeof(rows[i].hand)))
                return rejectFixture(ctx,"protected","ground_census_duplicate_full_hand");
            if (rows[i].zoneX!=x_ || rows[i].zoneY!=z_) continue;
            const bool sentinel=!memcmp(rows[i].hand,sentinelItem_.hand,sizeof(rows[i].hand));
            bool known=false;for (unsigned j=0;j<managed.size();++j)
                if (!memcmp(rows[i].hand,managed[j].hand,sizeof(rows[i].hand))) { known=true;break; }
            if (known) {
                if (sentinel) return rejectFixture(ctx,"protected","prepared_sentinel_became_managed");
                continue;
            }
            engine::GroundItemIdentityRow identity;
            if (!engine::readGroundItemIdentity(rows[i].hand,&identity) || identity.identityTruncated)
                return rejectFixture(ctx,"protected","unknown_ground_identity_unreadable_or_truncated");
            // Raw serialization belongs only to the exact original kit or an
            // already validated full-set rebind, never to an arbitrary prop.
            bool tracked=sentinel;
            if (lifecycle_ && baseline_) for (unsigned j=0;j<protected_.size();++j)
                if (!memcmp(rows[i].hand,protected_[j].row.hand,sizeof(rows[i].hand))) tracked=true;
            if (!savedEnvelope(identity) && !tracked) continue;
            ProtectedGroundItem member;
            if (!rows[i].nativeOnGround || !readProtectedGround(ctx,rows[i],lifecycle_,&member) || !member.raw.physical ||
                member.raw.group || member.raw.identity.rawInputTruncated || member.raw.identity.rawInputFault ||
                member.raw.identity.rawInputOverflow)
                return rejectFixture(ctx,"protected","saved_unknown_full_physical_metadata_unreadable");
            u64 id=0;u32 epoch=0,digest=0;
            if (!ctx.queryEnvironmentItem || ctx.queryEnvironmentItem(rows[i].hand,&id,&epoch,&digest) ||
                engine::environmentItemInteraction(rows[i].hand)!=0)
                return rejectFixture(ctx,"protected","saved_unknown_has_env_binding_or_interaction_authority");
            if (sentinel) {
                ++sentinelMatches;
                const engine::GroundItemIdentityRow& grounded=member.raw.identity;
                if (!(sentinelZoneInput_?savedGroundInput(grounded):savedKitInput(grounded)) || !savedIdentity(sentinelIdentity_,grounded) ||
                    !samePickupRecipe(sentinelItem_.item,grounded.item) || grounded.item.quantity!=1 ||
                    grounded.condition!=sentinelIdentity_.condition || grounded.charges!=sentinelIdentity_.charges ||
                    grounded.fullCharge!=sentinelIdentity_.fullCharge)
                    return rejectFixture(ctx,"protected","prepared_sentinel_saved_witness_or_quantity_changed");
                if (!sentinelStable_) {
                    sentinelGround_=member;sentinelStableMs_=GetTickCount();sentinelStable_=true;
                    return rejectFixture(ctx,"stabilize","awaiting_second_unchanged_native_ground_sample");
                }
                if (!sameProtectedGround(sentinelGround_,member)) {
                    if (baseline_) return rejectFixture(ctx,"protected","prepared_sentinel_physical_state_changed");
                    sentinelGround_=member;sentinelStableMs_=GetTickCount();
                    return rejectFixture(ctx,"stabilize","native_ground_state_still_settling");
                }
                if (GetTickCount()-sentinelStableMs_<500)
                    return rejectFixture(ctx,"stabilize","native_ground_stability_interval_incomplete");
            }
            unknown.push_back(member);
        }
        if (sentinelMatches!=1) return rejectFixture(ctx,"protected","exact_prepared_sentinel_missing_from_canonical_region");
        const unsigned closed=engine::captureLoadedGroundItems(ctx.gw,closing,ENVIRONMENT_ITEMS_MAX,&end);
        if (!end.complete || end.overflow || end.unresolved || end.loadingZones || end.noContentZones ||
            end.unavailable || end.fault || end.written!=closed || closed!=n ||
            generation!=engine::groundItemIdentityGeneration() || status.registryItems!=end.registryItems ||
            status.activeZones!=end.activeZones || status.loadedZones!=end.loadedZones ||
            status.groundItems!=end.groundItems || status.notGround!=end.notGround ||
            status.inventoryItems!=end.inventoryItems || status.equippedItems!=end.equippedItems)
            return rejectFixture(ctx,"protected","ground_census_closure_incomplete_or_generation_changed");
        std::sort(closing,closing+closed,rawCandidateLess);
        for (unsigned i=0;i<n;++i) if (!sameRawCandidate(rows[i],closing[i]))
            return rejectFixture(ctx,"protected","ground_census_full_set_changed_during_read");
        if (capture && protected_.empty()) {
            const RawEnvironmentMember& raw=sentinelGround_.raw;const InvItemEntry& item=raw.identity.item;
            const engine::GroundItemRow& row=sentinelGround_.row;char line[2048];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO ENVIRONMENT SENTINEL-STABLE side=%s world=%I64u load=%u identityGeneration=%u region=%d,%d hand=%u,%u,%u,%u,%u unknownToEnv=1 physical=1 inventory=0 equipped=0 group=none sid='%s' type=%u qty=%u quality=%u locked=%u manufacturer='%s' material='%s' grade=%u condition=%.9g charges=%.9g/%.9g pos=%.9g,%.9g,%.9g rot=%.9g,%.9g,%.9g,%.9g floor=%d flags=%u properOwner=%u,%u,%u,%u,%u persistentOwner=%u,%u,%u,%u,%u inventoryOwner=%u,%u,%u,%u,%u insideBuilding=%u,%u,%u,%u,%u stabilityMs=%lu censusClosed=1",
                ctx.isHost?"HOST":"JOIN",ctx.worldToken,ctx.loadId,generation,x_,z_,
                row.hand[0],row.hand[1],row.hand[2],row.hand[3],row.hand[4],item.stringID,item.itemType,
                (unsigned)item.quantity,(unsigned)item.quality,(unsigned)item.locked,item.manufacturer,item.material,(unsigned)item.level,
                raw.identity.condition,raw.identity.charges,raw.identity.fullCharge,row.x,row.y,row.z,
                raw.rotation[0],raw.rotation[1],raw.rotation[2],raw.rotation[3],row.floor,raw.flags,
                raw.identity.properOwner[0],raw.identity.properOwner[1],raw.identity.properOwner[2],raw.identity.properOwner[3],raw.identity.properOwner[4],
                raw.persistentOwner[0],raw.persistentOwner[1],raw.persistentOwner[2],raw.persistentOwner[3],raw.persistentOwner[4],
                raw.identity.inventoryOwner[0],raw.identity.inventoryOwner[1],raw.identity.inventoryOwner[2],raw.identity.inventoryOwner[3],raw.identity.inventoryOwner[4],
                raw.identity.insideBuilding[0],raw.identity.insideBuilding[1],raw.identity.insideBuilding[2],raw.identity.insideBuilding[3],raw.identity.insideBuilding[4],
                GetTickCount()-sentinelStableMs_);
            line[sizeof(line)-1]=0;logLine(line);
        }
        if (capture) { protected_.swap(unknown);return !protected_.empty(); }
        if (unknown.size()!=protected_.size())
            return rejectFixture(ctx,"protected","saved_unknown_full_set_cardinality_changed");
        for (unsigned i=0;i<protected_.size();++i) {
            unsigned found=0;
            for (unsigned j=0;j<unknown.size();++j)
                if (sameProtectedGround(protected_[i],unknown[j])) ++found;
            if (found!=1) return rejectFixture(ctx,"protected","saved_unknown_full_state_or_position_or_ownership_changed");
        }
        return !protected_.empty();
    }
    bool sourcePhysicalCensus(const ScenarioContext& ctx,unsigned* instances) {
        *instances=0;
        const unsigned generation=engine::groundItemIdentityGeneration();
        const u64 revision=engine::nativeLoadedWorldItemSourceRevision();
        static engine::GroundItemRow rows[ENVIRONMENT_ITEMS_MAX];
        engine::GlobalWorldItemCensusStatus status;
        const unsigned n=engine::captureGlobalEnvironmentItemCandidates(ctx.gw,rows,ENVIRONMENT_ITEMS_MAX,&status);
        if (!status.complete || !status.exactClosure || status.overflow || status.unresolved ||
            status.fault || status.unstable || status.unavailable) return false;
        for (unsigned i=0;i<n;++i) {
            const bool sameHand=!memcmp(rows[i].hand,selected_.hand,sizeof(selected_.hand));
            if (!sameHand && !savedPropPhysicalKey(rows[i],selected_.localLoadedSource)) continue;
            ProtectedGroundItem physical;
            if (!readProtectedGround(ctx,rows[i],true,&physical) || !physical.raw.physical ||
                physical.raw.inventory || physical.raw.equipped || physical.raw.group) return false;
            ++*instances;
            if (!baseline_) selectedPhysical_=physical;
            else if (!sameProtectedGround(selectedPhysical_,physical)) return false;
        }
        return generation==engine::groundItemIdentityGeneration() &&
            revision==engine::nativeLoadedWorldItemSourceRevision();
    }
    bool observeHandoff(const ScenarioContext& ctx,EnvironmentItemPacket& target,
            EnvironmentItemObject& desired,bool& nativeOperationPending,bool& nativeOperationComplete) const {
        return !lifecycle_ && !ctx.isHost && baseline_ && requestAttempted_ && mutated_ &&
            selected_.object.group.present && stage(ctx.elapsedMs)==1 && ctx.elapsedMs<60000 &&
            ctx.worldToken==pickupBefore_.worldToken && ctx.loadId==pickupBefore_.worldLoadId &&
            ctx.queryEnvironmentPickupHandoff &&
            ctx.queryEnvironmentPickupHandoff(pickupBefore_,selected_.hand,target,desired,nativeOperationPending,nativeOperationComplete);
    }
    bool observeHostNativePickup(const ScenarioContext& ctx,InvXferPacket& admitted) const {
        return !lifecycle_ && ctx.isHost && baseline_ && selected_.object.group.present &&
            stage(ctx.elapsedMs)==1 && ctx.elapsedMs<60000 &&
            ctx.worldToken==pickupBefore_.worldToken && ctx.loadId==pickupBefore_.worldLoadId &&
            ctx.queryEnvironmentHostNativePickup &&
            ctx.queryEnvironmentHostNativePickup(pickupBefore_,selected_.hand,admitted);
    }
    const engine::EnvironmentNativeRow* baselineNativeMatch(const engine::EnvironmentNativeRow& row,
            unsigned identityGeneration,u64 sourceRevision,EnvironmentItemObject& evidence) const {
        const engine::EnvironmentNativeRow* matched=0;
        for (unsigned i=0;i<baselineNative_.size();++i) {
            const engine::EnvironmentNativeRow& before=baselineNative_[i];
            EnvironmentItemObject projected;
            const bool same=before.object.group.present
                ? environment::sameGroupKey(before.object.group,row.object.group)
                : before.object.loadedSource.present
                    ? !memcmp(before.hand,row.hand,sizeof(row.hand)) &&
                        !memcmp(before.hand,before.loadedWitness.hand,sizeof(before.hand)) &&
                        !memcmp(row.hand,row.loadedWitness.hand,sizeof(row.hand)) &&
                        environment::projectProtectedLoadedHandoffEvidence(before.object,before.localLoadedSource,
                            row.object,row.localLoadedSource,before.loadedWitness,row.loadedWitness,
                            identityGeneration,sourceRevision,projected)
                    : !memcmp(before.hand,row.hand,sizeof(row.hand));
            if (!same) continue;
            if (matched) return 0;
            matched=&before;
            if (before.object.loadedSource.present) evidence=projected;
        }
        return matched;
    }
    void sample(const ScenarioContext& ctx) {
        const unsigned long sampleTick=GetTickCount();
        const unsigned identityGeneration=engine::groundItemIdentityGeneration();
        unsigned int room[5];EnvironmentAnchor anchor,target;i32 roomX=0,roomZ=0;const char* roomReason=0;
        if (!roomNativeAnchor(ctx,room,&anchor,&target,&roomX,&roomZ,&roomReason)) {
            if (baseline_ && !lifecycle_) failed_=true;
            rejectFixture(ctx,"source_room",roomReason);return;
        }
        if (roomX!=x_ || roomZ!=z_ || (baseline_ && !environment::sameAnchor(pickupRoom_,anchor))) {
            if (baseline_ && !lifecycle_) failed_=true;
            rejectFixture(ctx,"source_room","reported_bar_anchor_or_region_changed");return;
        }
        std::vector<engine::EnvironmentNativeRow> native;procedural::NativeCensusFence census;
        if (!engine::captureEnvironmentItems(ctx.gw,x_,z_,native,&census,0,true,true)) {
            if (baseline_ && !lifecycle_) failed_=true;
            rejectFixture(ctx,"sample","native_region_capture_incomplete");return;
        }
        const u64 loadedSourceRevision=engine::nativeLoadedWorldItemSourceRevision();
        u64 world=0;u32 load=0,scope=0,epoch=0,digest=0;unsigned count=0;
        const bool ready=ctx.queryEnvironmentScope(x_,z_,&world,&load,&scope) && ctx.queryEnvironmentRegion(x_,z_,&epoch,&digest,&count);
        EnvironmentItemPacket handoffTarget={0};EnvironmentItemObject handoffDesired={};
        bool nativeOperationPending=false,nativeOperationComplete=false;InvXferPacket admittedNativePickup={};
        const bool hostNativePending=!ready && observeHostNativePickup(ctx,admittedNativePickup);
        const bool handoff=hostNativePending ||
            (!ready && observeHandoff(ctx,handoffTarget,handoffDesired,nativeOperationPending,nativeOperationComplete));
        if (hostNativePending) nativeOperationPending=true;
        if (handoff) {
            world=pickupBefore_.worldToken;load=pickupBefore_.worldLoadId;scope=pickupBefore_.worldScopeId;
            epoch=pickupBefore_.sourceRevision;digest=pickupBefore_.worldDigest;count=(unsigned)baselineNative_.size();
        }
        double nativeHours=0;float nativeHourLength=0;
        const bool clockRead=engine::readGameClock(ctx.gw,&nativeHours,&nativeHourLength) &&
            _finite(nativeHours) && _finite(nativeHourLength) && nativeHourLength>0;
        bool complete=(ready || handoff) && clockRead && world==ctx.worldToken && load==ctx.loadId && scope && epoch && digest && count==native.size();
        bool nativeEmptyProved=false;
        std::vector<u64> ids;unsigned lowest=(unsigned)native.size();u64 lowestId=0;
        std::set<const EnvironmentGroupDescriptor*,environment::GroupKeyLess> groupKeys;
        std::vector<u32> fingerprints;
        for (unsigned i=0;i<native.size();++i) {
            const EnvironmentItemObject& o=native[i].object;
            const bool group=o.group.present==1,occupied=!group || o.group.occupied==1;
            static const InvItemEntry noItem={0};static const EnvironmentAnchor noAnchor={0};
            static const unsigned int noHand[5]={0,0,0,0,0};
            const bool empty=group && !occupied;
            EnvironmentItemObject checked=o;checked.id=1;
            if (!environment::valid(checked) || (empty && (memcmp(native[i].hand,noHand,sizeof(noHand)) ||
                    memcmp(&o.item,&noItem,sizeof(noItem)) || o.floor ||
                    memcmp(&o.properOwner,&noAnchor,sizeof(noAnchor)) ||
                    memcmp(&o.persistentOwner,&noAnchor,sizeof(noAnchor)))) ||
                (occupied && !native[i].hand[3] && !native[i].hand[4])) complete=false;
            if (group && !groupKeys.insert(&o.group).second) complete=false;
            u64 id=0;u32 itemEpoch=0,itemDigest=0;
            bool bound=group ? ctx.queryEnvironmentGroup &&
                ctx.queryEnvironmentGroup(o.group,&id,&itemEpoch,&itemDigest) :
                ctx.queryEnvironmentItem && ctx.queryEnvironmentItem(native[i].hand,&id,&itemEpoch,&itemDigest);
            const engine::EnvironmentNativeRow* baselineMatch=0;EnvironmentItemObject baselineEvidence={};
            if (handoff) {
                baselineMatch=baselineNativeMatch(native[i],identityGeneration,loadedSourceRevision,baselineEvidence);
                id=baselineMatch?baselineMatch->object.id:0;itemEpoch=epoch;itemDigest=digest;bound=false;
            }
            complete=complete && (bound || handoff) && id && itemEpoch==epoch && itemDigest==digest;
            const int interaction=handoff && occupied?engine::environmentItemInteraction(native[i].hand):0;
            if (handoff && !hostNativePending && occupied && interaction!=-1) complete=false;
            ids.push_back(id);
            const bool eligible=occupied && environment::sameAnchor(o.parent,anchor) &&
                ((group && o.group.occupied==1) || savedPropKnown(native[i]));
            if (bound && id && itemEpoch==epoch && itemDigest==digest && eligible && (!lowestId || id<lowestId)) {
                lowest=i;lowestId=id;
            }
            u32 fingerprint=environment::nativeFingerprint(o);fingerprints.push_back(fingerprint);
            char itemSID[3*sizeof(o.item.stringID)],itemMaker[3*sizeof(o.item.manufacturer)],itemMaterial[3*sizeof(o.item.material)];
            complete=pickupLogText(o.item.stringID,itemSID) && complete;
            complete=pickupLogText(o.item.manufacturer,itemMaker) && complete;
            complete=pickupLogText(o.item.material,itemMaterial) && complete;
            char placement[sizeof(o.group.placement)*2+1];
            const unsigned char* placementBytes=(const unsigned char*)&o.group.placement;
            static const char hex[]="0123456789abcdef";
            for (unsigned p=0;p<sizeof(o.group.placement);++p) {
                placement[p*2]=hex[placementBytes[p]>>4];
                placement[p*2+1]=hex[placementBytes[p]&15];
            }
            placement[sizeof(placement)-1]=0;
            char line[4096];const int itemLen=_snprintf(line,sizeof(line)-1,
                "SCENARIO ENVIRONMENT ITEM side=%s stage=%u t=%lu world=%I64u load=%u scope=%u region=%d,%d epoch=%u id=%I64u bound=%d native=%08x hand=%u,%u,%u,%u,%u sid='%s' type=%u qty=%u condition=%.9g charges=%.9g/%.9g manufacturer='%s' material='%s' grade=%u level=%u pos=%.9g,%.9g,%.9g rot=%.9g,%.9g,%.9g,%.9g floor=%d flags=%u parent='%s' parentSID='%s' parentPresent=%u parentType=%u parentOwner=%u parentKey=%u,%u,%u,%u,%u parentPos=%.9g,%.9g,%.9g owner='%s' persistent='%s' ownerSID='%s' ownerStream=%u ownerKey=%u,%u,%u,%u,%u persistentSID='%s' persistentStream=%u persistentKey=%u,%u,%u,%u,%u quality=%u locked=%u groupPresent=%u groupOccupied=%u groupSID='%s' groupSource='%s' groupInstance='%s' groupPos=%.9g,%.9g,%.9g groupRot=%.9g,%.9g,%.9g,%.9g groupRespawn=%.9g",
                ctx.isHost?"HOST":"JOIN",stage(ctx.elapsedMs),ctx.elapsedMs,world,load,scope,x_,z_,epoch,id,bound?1:0,fingerprint,
                native[i].hand[0],native[i].hand[1],native[i].hand[2],native[i].hand[3],native[i].hand[4],itemSID,o.item.itemType,
                (unsigned)o.item.quantity,o.condition,o.charges,o.fullCharge,itemMaker,itemMaterial,(unsigned)o.item.level,(unsigned)o.item.level,
                o.x,o.y,o.z,o.rotationW,o.rotationX,o.rotationY,o.rotationZ,o.floor,o.flags,o.parent.instance,o.parent.sid,
                o.parent.present,o.parent.type,o.parent.actorOwner,o.parent.actorKey[0],o.parent.actorKey[1],o.parent.actorKey[2],o.parent.actorKey[3],o.parent.actorKey[4],o.parent.x,o.parent.y,o.parent.z,
                o.properOwner.instance,o.persistentOwner.instance,
                o.properOwner.sid,o.properOwner.actorOwner,o.properOwner.actorKey[0],o.properOwner.actorKey[1],o.properOwner.actorKey[2],o.properOwner.actorKey[3],o.properOwner.actorKey[4],
                o.persistentOwner.sid,o.persistentOwner.actorOwner,o.persistentOwner.actorKey[0],o.persistentOwner.actorKey[1],o.persistentOwner.actorKey[2],o.persistentOwner.actorKey[3],o.persistentOwner.actorKey[4],
                (unsigned)o.item.quality,(unsigned)o.item.locked,o.group.present,o.group.occupied,
                o.group.sid,o.group.source,o.group.instance,o.group.x,o.group.y,o.group.z,
                o.group.rotationW,o.group.rotationX,o.group.rotationY,o.group.rotationZ,o.group.respawnTime);
            if (itemLen<0 || itemLen>=(int)sizeof(line)-1) complete=false;
            else {
                const EnvironmentLoadedSourceDescriptor& source=o.loadedSource;
                const int extra=_snprintf(line+itemLen,sizeof(line)-itemLen-1,
                    " groupPlacement='%s' loadedPresent=%u loadedSource='%s' loadedInstance='%s' loadedZone=%d,%d loadedKnown=%d loadedLocalSource='%s' loadedLocalInstance='%s' loadedToken=%I64u loadedGeneration=%u loadedRevision=%I64u loadedOnGround=%u",
                    placement,source.present,source.source,source.instance,source.zoneX,source.zoneZ,savedPropKnown(native[i])?1:0,
                    native[i].localLoadedSource.source,native[i].localLoadedSource.instance,native[i].loadedWitness.sourceRecordToken,
                    native[i].loadedWitness.identityGeneration,native[i].loadedWitness.sourceRevision,
                    native[i].loadedWitness.nativeOnGround?1u:0u);
                if (extra<0 || extra>=(int)(sizeof(line)-itemLen-1)) complete=false;
            }
            line[sizeof(line)-1]=0;
            if (handoff) {
                const size_t used=strlen(line);
                const int extra=_snprintf(line+used,sizeof(line)-used-1," interaction=%d",interaction);
                if (extra<0 || extra>=(int)(sizeof(line)-used-1)) complete=false;
            }
            if (handoff && empty && id==selectedId_) {
                environment::PickupEmptyTransitionProof proof={};
                // HOST's observed deadline is not a published catalogue target.
                EnvironmentItemObject hostObserved;
                if (hostNativePending) { hostObserved=o;hostObserved.id=selectedId_; }
                const EnvironmentItemObject& nativeTarget=hostNativePending?hostObserved:handoffDesired;
                if (environment::pickupEmptyTransition(selected_.object,nativeTarget,o,
                        complete && clockRead && census.current(engine::environmentOriginRevision()),
                        nativeOperationPending,nativeOperationComplete,nativeHours,proof)) {
                    nativeEmptyProved=true;
                    const size_t used=strlen(line);
                    const int extra=hostNativePending
                        ? _snprintf(line+used,sizeof(line)-used-1,
                            " hostNativeEmpty=1 hostEmptyExpectedNative=%08x hostObservedNative=%08x hostObservedRespawn=%.9g nativeOperationPending=1",
                            proof.emptyExpectedNative,proof.targetNative,proof.targetRespawn)
                        : nativeOperationComplete
                            ? _snprintf(line+used,sizeof(line)-used-1,
                                " emptyTransition=1 emptyExpectedNative=%08x targetNative=%08x targetRespawn=%.9g nativeOperationPending=0 nativeOperationComplete=1",
                                proof.emptyExpectedNative,proof.targetNative,proof.targetRespawn)
                            : _snprintf(line+used,sizeof(line)-used-1,
                                " emptyTransition=1 emptyExpectedNative=%08x targetNative=%08x targetRespawn=%.9g nativeOperationPending=1",
                                proof.emptyExpectedNative,proof.targetNative,proof.targetRespawn);
                    if (extra<0 || extra>=(int)(sizeof(line)-used-1)) complete=false;
                } else complete=false; // An unproven empty transition is not a complete native checkpoint.
            }
            if (handoff && o.loadedSource.present) {
                if (!baselineMatch || !baselineMatch->object.loadedSource.present) complete=false;
                else {
                    // Separate baseline-identity evidence only: leave actual
                    // object/source/witness/native hash untouched and unbound.
                    const EnvironmentLoadedSourceDescriptor& prior=baselineEvidence.loadedSource;
                    const size_t used=strlen(line);
                    const int extra=_snprintf(line+used,sizeof(line)-used-1,
                        " baselineNative=%08x baselineLoadedSource='%s' baselineLoadedInstance='%s' baselineLoadedZone=%d,%d",
                        environment::nativeFingerprint(baselineEvidence),prior.source,prior.instance,prior.zoneX,prior.zoneZ);
                    if (extra<0 || extra>=(int)(sizeof(line)-used-1)) complete=false;
                }
            }
            line[sizeof(line)-1]=0;logLine(line);
            native[i].object.id=id; // Baseline identity evidence during HANDOFF; bound stays false.
        }
        if (handoff && nativeOperationComplete && !nativeEmptyProved) complete=false;
        std::sort(ids.begin(),ids.end());
        for (unsigned i=1;i<ids.size();++i) if (ids[i-1]==ids[i]) complete=false;
        bool preserved=false;
        const bool retiring=lifecycle_ && sentinelScopeRetired_;
        if (complete) preserved=protectedState(ctx,native,!baseline_,&census);
        if (retiring && !preserved) complete=false; // Pending rebind is NOT a complete/conserved sample.
        if (!selectedId_ && complete && preserved && lowestId &&
            ctx.elapsedMs>=sourceSelectionStartedMs_ && ctx.elapsedMs-sourceSelectionStartedMs_<10000) {
            selectedId_=lowestId;selected_=native[lowest];
        }
        if (!selectedId_) rejectFixture(ctx,"source_selection",!complete?"current_full_catalog_binding_incomplete":
            !preserved?"protected_saved_gear_not_stable":"no_bound_occupied_group_or_authenticated_saved_prop_in_reported_bar");
        std::vector<PickupActor> current;
        std::vector<PickupInventoryCheckpoint> inventories;
        bool inventoryComplete=selectedId_ && captureClaimedInventories(ctx,selected_.object.item,current,inventories);
        bool haveLocal=false,haveOther=false,twoOwners=true;
        u32 otherOwner=MAX_PLAYERS;
        for (unsigned i=0;i<current.size();++i) {
            if (current[i].owner==ctx.localId) haveLocal=true;
            else if (!haveOther) { haveOther=true;otherOwner=current[i].owner; }
            else if (current[i].owner!=otherOwner) twoOwners=false;
        }
        inventoryComplete=inventoryComplete && haveLocal && haveOther && twoOwners;
        if (baseline_) {
            inventoryComplete=inventoryComplete && current.size()==baselineActors_.size() &&
                inventories.size()==baselineInventories_.size() && (!lifecycle_ || current.size()==scopedActors_.size());
            for (unsigned i=0;inventoryComplete && i<current.size();++i)
                if (!sameActor(current[i],baselineActors_[i]) ||
                    memcmp(current[i].hand,lifecycle_?scopedActors_[i].hand:baselineActors_[i].hand,sizeof(current[i].hand)))
                    inventoryComplete=false;
        }
        complete=complete && inventoryComplete && census.current(engine::environmentOriginRevision()) &&
            identityGeneration==engine::groundItemIdentityGeneration();
        if (selectedId_ && !inventoryComplete)
            rejectFixture(ctx,"source_inventory","full_claimed_actor_inventory_or_current_roster_incomplete");
        unsigned sourceInstances=0;
        const bool standalone=selectedId_ && !selected_.object.group.present && selected_.object.loadedSource.present;
        const bool sourceCensus=!standalone || sourcePhysicalCensus(ctx,&sourceInstances);
        complete=complete && sourceCensus;
        unsigned int closingRoom[5];EnvironmentAnchor closingAnchor,closingTarget;i32 closingX=0,closingZ=0;
        complete=complete && roomNativeAnchor(ctx,closingRoom,&closingAnchor,&closingTarget,&closingX,&closingZ,&roomReason) &&
            !memcmp(room,closingRoom,sizeof(room)) && environment::sameAnchor(anchor,closingAnchor) &&
            environment::sameAnchor(target,closingTarget) && closingX==roomX && closingZ==roomZ;
        complete=complete && census.current(engine::environmentOriginRevision()) &&
            identityGeneration==engine::groundItemIdentityGeneration();
        if (hostNativePending) {
            InvXferPacket closingNativePickup={};
            complete=complete && observeHostNativePickup(ctx,closingNativePickup) &&
                !memcmp(&admittedNativePickup,&closingNativePickup,sizeof(admittedNativePickup));
        } else if (handoff) {
            EnvironmentItemPacket closingTarget={0};EnvironmentItemObject closingDesired={};
            bool closingNativeOperationPending=false,closingNativeOperationComplete=false;
            complete=complete && observeHandoff(ctx,closingTarget,closingDesired,
                    closingNativeOperationPending,closingNativeOperationComplete) &&
                !memcmp(&handoffTarget,&closingTarget,sizeof(handoffTarget)) &&
                !memcmp(&handoffDesired,&closingDesired,sizeof(handoffDesired)) &&
                nativeOperationPending==closingNativeOperationPending &&
                nativeOperationComplete==closingNativeOperationComplete;
        } else {
            u64 checkedWorld=0;u32 checkedLoad=0,checkedScope=0,checkedEpoch=0,checkedDigest=0;unsigned checkedCount=0;
            complete=complete && ctx.queryEnvironmentScope(x_,z_,&checkedWorld,&checkedLoad,&checkedScope) &&
                ctx.queryEnvironmentRegion(x_,z_,&checkedEpoch,&checkedDigest,&checkedCount) &&
                world==checkedWorld && load==checkedLoad && scope==checkedScope &&
                epoch==checkedEpoch && digest==checkedDigest && count==checkedCount;
        }
        if (!sourceCensus) rejectFixture(ctx,"source_physical","exact_saved_source_global_physical_census_incomplete_or_changed");
        else if (standalone && !baseline_ && sourceInstances!=1)
            rejectFixture(ctx,"source_physical","selected_saved_source_requires_exactly_one_physical_instance");
        u64 worldUnits=0;bool selectedOccupied=false,selectedEmpty=false,sourceExact=false;
        unsigned selectedSlots=0;float selectedRespawn=0;EnvironmentAnchor selectedParent={0};
        for (unsigned i=0;i<native.size();++i) {
            if ((!native[i].object.group.present || native[i].object.group.occupied) &&
                samePickupRecipe(native[i].object.item,selected_.object.item)) worldUnits+=native[i].object.item.quantity;
            if (native[i].object.group.present && native[i].object.id==selectedId_) {
                ++selectedSlots;
                const EnvironmentItemObject& o=native[i].object;
                const EnvironmentGroupDescriptor& a=selected_.object.group,&b=o.group;
                const bool sameRoot=environment::sameGroupKey(a,b) && a.x==b.x && a.y==b.y && a.z==b.z &&
                    a.rotationW==b.rotationW && a.rotationX==b.rotationX && a.rotationY==b.rotationY && a.rotationZ==b.rotationZ;
                selectedOccupied=o.group.occupied==1;
                selectedEmpty=sameRoot && !selectedOccupied;
                selectedRespawn=o.group.respawnTime;
                selectedParent=o.parent;
                sourceExact=sameRoot && selectedOccupied &&
                    !memcmp(native[i].hand,selected_.hand,sizeof(selected_.hand)) &&
                    environment::sameNative(o,selected_.object);
            }
            if (standalone && !native[i].object.group.present &&
                (environment::sameLoadedKey(native[i].object.loadedSource,selected_.object.loadedSource) ||
                 !memcmp(native[i].hand,selected_.hand,sizeof(selected_.hand)))) {
                ++selectedSlots;selectedOccupied=true;
                sourceExact=savedPropKnown(native[i]) && sourceInstances==1 &&
                    !memcmp(native[i].hand,selected_.hand,sizeof(selected_.hand)) &&
                    environment::sameNative(native[i].object,selected_.object) &&
                    environment::sameLoadedNative(native[i].localLoadedSource,selected_.localLoadedSource) &&
                    native[i].loadedWitness.sourceRecordToken==selected_.loadedWitness.sourceRecordToken &&
                    native[i].loadedWitness.nativeOnGround==selected_.loadedWitness.nativeOnGround;
            }
        }
        if (complete && baseline_ && selectedSlots==1 && selectedEmpty && epoch>initialEpoch_) {
            if (!emptyParentSeen_) { emptyParent_=selectedParent;emptyParentSeen_=true; }
            else if (!environment::sameAnchor(emptyParent_,selectedParent)) { complete=false;failed_=true; }
        }
        unsigned recipient=(unsigned)current.size();
        const u32 recipientOwner=pickupSide(ctx)?ctx.localId:otherOwner;
        for (unsigned i=0;i<current.size();++i) if (current[i].owner==recipientOwner) { recipient=i;break; }
        if (!baseline_ && complete && preserved && selectedSlots==1 && sourceExact && selected_.object.item.quantity &&
            recipient<current.size() && regionCurrent(ctx) && ctx.elapsedMs>=sourceSelectionStartedMs_ &&
            ctx.elapsedMs-sourceSelectionStartedMs_<10000) {
            baseline_=true;initialEpoch_=epoch;initialLoad_=load;baselineActors_=current;
            baselineNative_=native;
            memset(&pickupBefore_,0,sizeof(pickupBefore_));
            pickupBefore_.type=PKT_INV_XFER;pickupBefore_.operation=INV_OP_WORLD_PICKUP;
            pickupBefore_.ownerId=current[recipient].owner;pickupBefore_.sourceRevision=epoch;
            pickupBefore_.worldToken=world;pickupBefore_.worldLoadId=load;pickupBefore_.worldScopeId=scope;
            pickupBefore_.worldRegionX=x_;pickupBefore_.worldRegionZ=z_;
            pickupBefore_.worldObjectId=selectedId_;pickupBefore_.worldDigest=digest;
            pickupBefore_.dType=current[recipient].key[0];pickupBefore_.dContainer=current[recipient].key[1];
            pickupBefore_.dContainerSerial=current[recipient].key[2];pickupBefore_.dIndex=current[recipient].key[3];
            pickupBefore_.dSerial=current[recipient].key[4];
            const InvItemEntry& recipe=selected_.object.item;
            memcpy(pickupBefore_.stringID,recipe.stringID,sizeof(pickupBefore_.stringID));
            pickupBefore_.itemType=recipe.itemType;pickupBefore_.quantity=recipe.quantity;
            pickupBefore_.quality=recipe.quality;pickupBefore_.level=recipe.level;
            memcpy(pickupBefore_.manufacturer,recipe.manufacturer,sizeof(pickupBefore_.manufacturer));
            memcpy(pickupBefore_.material,recipe.material,sizeof(pickupBefore_.material));
            baselineInventories_.resize(inventories.size());
            for (unsigned i=0;i<inventories.size();++i) baselineInventories_[i]=inventories[i].items;
            pickupRoom_=anchor;
            if (lifecycle_) scopedActors_=current;
            baselineWorldUnits_=worldUnits;recipient_=recipient;phase(ctx,"baseline",true);
        }
        const bool futureRespawn=selectedEmpty && clockRead && selectedRespawn>nativeHours;
        const bool sourceConsumed=standalone?(selectedSlots==0 && sourceCensus && sourceInstances==0):
            (selectedSlots==1 && !selectedOccupied && futureRespawn);
        const bool afterCheckpoint=sourceConsumed && (epoch>initialEpoch_ || hostNativePending);
        std::vector<unsigned char> inventoryConserved(current.size(),0);
        for (unsigned i=0;baseline_ && inventoryComplete && i<current.size();++i) {
            const std::vector<InvItemEntry>& before=baselineInventories_[i];
            std::vector<InvItemEntry>& after=inventories[i].items;
            const InvItemEntry* beforeRows=before.empty()?0:&before[0];
            InvItemEntry* afterRows=after.empty()?0:&after[0];
            const bool sameBefore=inventory_transaction::equivalentCheckpoint(
                beforeRows,(unsigned)before.size(),afterRows,(unsigned)after.size());
            const bool sameAfter=i==recipient_ && inventory_transaction::pickupConserved(
                beforeRows,(unsigned)before.size(),afterRows,(unsigned)after.size(),
                selected_.object.item,selected_.object.item.quantity);
            inventoryConserved[i]=(i==recipient_ && handoff && !hostNativePending ? (sameBefore || sameAfter) :
                (i==recipient_ && afterCheckpoint ? sameAfter : sameBefore))?1:0;
            // A complete old-epoch stage-1 image may straddle native pickup/grant.
            // Only the exact selected delta may be in flight, never other items.
            const bool unexpected=i==recipient_?(!sameBefore && !sameAfter):!sameBefore;
            if (!lifecycle_ && complete && (unexpected || (afterCheckpoint && !inventoryConserved[i]) ||
                    (stage(ctx.elapsedMs)==0 && !sameBefore))) {
                failed_=true;rejectFixture(ctx,"source_inventory","full_claimed_actor_inventory_not_conserved");
            }
        }
        bool conserved=baseline_ && complete && !handoff && sourceConsumed &&
            epoch>initialEpoch_ &&
            baselineWorldUnits_>=selected_.object.item.quantity &&
            worldUnits==baselineWorldUnits_-selected_.object.item.quantity;
        u64 beforeTotal=baselineWorldUnits_,afterTotal=worldUnits;
        for (unsigned i=0;baseline_ && inventoryComplete && i<current.size();++i) {
            beforeTotal+=baselineActors_[i].units;afterTotal+=current[i].units;
            const u64 expected=(u64)baselineActors_[i].units+(i==recipient_?selected_.object.item.quantity:0);
            conserved=conserved && current[i].units==expected;
            conserved=conserved && inventoryConserved[i]!=0;
        }
        conserved=conserved && beforeTotal==afterTotal;
        if (complete && !handoff) changed_=conserved;
        if (baseline_ && complete && !preserved) failed_=true;
        if (baseline_ && !lifecycle_ && !complete) {
            failed_=true;rejectFixture(ctx,"sample","postbaseline_native_scope_or_inventory_incomplete");
        }
        // Inventory observations close under exactly the same native scope as ITEM.
        // An incomplete tree never emits a guessed zero or a complete row.
        if (complete) for (unsigned i=0;i<current.size();++i) {
            const PickupActor& actor=current[i];const PickupInventoryCheckpoint& inventory=inventories[i];
            char line[1536];bool emitted=true;
            for (unsigned r=0;r<inventory.native.size();++r) {
                const engine::NativeEnvironmentInventoryRow& row=inventory.native[r];const InvItemEntry& item=row.item;
                char sid[3*sizeof(item.stringID)],maker[3*sizeof(item.manufacturer)],material[3*sizeof(item.material)];
                pickupLogText(item.stringID,sid);pickupLogText(item.manufacturer,maker);pickupLogText(item.material,material);
                const int length=_snprintf(line,sizeof(line)-1,
                    "SCENARIO ENVIRONMENT INVROW side=%s stage=%u t=%lu world=%I64u load=%u scope=%u region=%d,%d epoch=%u id=%I64u actorOwner=%u actorKey=%u,%u,%u,%u,%u ordinal=%u parentIdx=%u hand=%u,%u,%u,%u,%u sid='%s' type=%u qty=%u quality=%u level=%u equipped=%u slot=%u locked=%u section=%u manufacturer='%s' material='%s'",
                    ctx.isHost?"HOST":"JOIN",stage(ctx.elapsedMs),ctx.elapsedMs,world,load,scope,x_,z_,epoch,selectedId_,
                    actor.owner,actor.key[0],actor.key[1],actor.key[2],actor.key[3],actor.key[4],r+1,(unsigned)item.parentIdx,
                    row.hand[0],row.hand[1],row.hand[2],row.hand[3],row.hand[4],sid,item.itemType,
                    (unsigned)item.quantity,(unsigned)item.quality,(unsigned)item.level,(unsigned)item.equipped,
                    (unsigned)item.slot,(unsigned)item.locked,(unsigned)item.section,maker,material);
                if (length<0 || length>=(int)sizeof(line)-1) { emitted=false;break; }
                line[sizeof(line)-1]=0;logLine(line);
            }
            // A zero-count summary is positive evidence only after a full native capture.
            const int length=emitted?_snprintf(line,sizeof(line)-1,
                "SCENARIO ENVIRONMENT INVENTORY side=%s stage=%u t=%lu world=%I64u load=%u scope=%u region=%d,%d epoch=%u id=%I64u actorOwner=%u actorKey=%u,%u,%u,%u,%u qty=%u complete=1 inventoryCount=%u inventoryComplete=1 inventoryConserved=%u",
                ctx.isHost?"HOST":"JOIN",stage(ctx.elapsedMs),ctx.elapsedMs,world,load,scope,x_,z_,epoch,selectedId_,
                actor.owner,actor.key[0],actor.key[1],actor.key[2],actor.key[3],actor.key[4],actor.units,
                (unsigned)inventory.native.size(),(unsigned)inventoryConserved[i]):-1;
            if (length<0 || length>=(int)sizeof(line)-1) {
                complete=false;inventoryComplete=false;
                if (baseline_ && !lifecycle_) failed_=true;
                rejectFixture(ctx,"sample","full_inventory_evidence_exceeds_bound");break;
            }
            line[sizeof(line)-1]=0;logLine(line);
        }
        if (complete && !handoff) ++samples_;
        if (complete && conserved && preserved && ctx.elapsedMs>=20000) ++postSamples_;
        if (lifecycle_ && reconnectAttempted_ && reconnectRebound_ && complete && preserved &&
            ctx.peerReady && load!=initialLoad_ && ctx.elapsedMs>=150000) reconnected_=true;
        if (lifecycle_ && ctx.isHost && ctx.elapsedMs>=150000 && complete && preserved && ctx.peerReady) reconnected_=true;
        std::sort(fingerprints.begin(),fingerprints.end());u32 content=fnv1aInit();
        for (unsigned i=0;i<fingerprints.size();++i) content=procedural::detail::integer(content,fingerprints[i]);
        char line[1024];_snprintf(line,sizeof(line)-1,
            "SCENARIO ENVIRONMENT SAMPLE side=%s stage=%u t=%lu tick=%lu startTick=%lu world=%I64u load=%u scope=%u region=%d,%d room='%s' roomSID='%s' epoch=%u count=%u nativeCount=%u digest=%08x nativeDigest=%08x ready=%d protected=%u preserved=%d localId=%u actorCount=%u rosterComplete=%d clock=%.9g selectedId=%I64u sourceKind=%s sourceInstances=%u sourceCensus=%d identityGeneration=%u",
            ctx.isHost?"HOST":"JOIN",stage(ctx.elapsedMs),ctx.elapsedMs,sampleTick,ctx.scenarioStartTick,world,load,scope,x_,z_,anchor.instance,anchor.sid,epoch,count,(unsigned)native.size(),digest,content,
            complete && !handoff?1:0,(unsigned)protected_.size(),preserved?1:0,ctx.localId,(unsigned)current.size(),inventoryComplete?1:0,nativeHours,
            selectedId_,standalone?"standalone":"group",standalone?sourceInstances:selectedSlots,sourceCensus?1:0,identityGeneration);
        if (handoff && complete && preserved) {
            const size_t used=strlen(line);
            const int extra=hostNativePending
                ? _snprintf(line+used,sizeof(line)-used-1,
                    " pending=1 authority=none handoffBasis=host_native_before_publish hostNativePending=1 nativeOperationPending=1 interactionPolicy=host_authority nativeRequestOwner=%u nativeRequestId=%u",
                    admittedNativePickup.ownerId,admittedNativePickup.xferId)
                : nativeOperationComplete
                    ? _snprintf(line+used,sizeof(line)-used-1,
                        " pending=1 authority=none handoffBasis=host_catalogue interactionsBlocked=1 targetEpoch=%u targetDigest=%08x nativeOperationPending=0 nativeOperationComplete=1",
                        handoffTarget.epoch,handoffTarget.digest)
                    : _snprintf(line+used,sizeof(line)-used-1,
                        " pending=1 authority=none handoffBasis=host_catalogue interactionsBlocked=1 targetEpoch=%u targetDigest=%08x",
                        handoffTarget.epoch,handoffTarget.digest);
            if (extra<0 || extra>=(int)(sizeof(line)-used-1)) {
                failed_=true;rejectFixture(ctx,"sample","handoff_evidence_exceeds_bound");
            }
        }
        line[sizeof(line)-1]=0;logLine(line);
        if (pickupSide(ctx) && baseline_ && !failed_ && !requestAttempted_ && complete && preserved && sourceExact &&
            std::find(inventoryConserved.begin(),inventoryConserved.end(),(unsigned char)0)==inventoryConserved.end() &&
            epoch==initialEpoch_ && load==initialLoad_ && ctx.elapsedMs>=sourceSelectionStartedMs_ &&
            ctx.elapsedMs-sourceSelectionStartedMs_>=10000 && ctx.elapsedMs-sourceSelectionStartedMs_<30000)
            pickup(ctx,current,world,load,scope,epoch);
    }
    void pickup(const ScenarioContext& ctx,const std::vector<PickupActor>& current,u64 world,u32 load,u32 scope,u32 epoch) {
        if (recipient_>=current.size() || current[recipient_].owner!=ctx.localId) return;
        for (unsigned i=0;i<current.size();++i) if (current[i].units!=baselineActors_[i].units) return;
        const PickupActor& actor=current[recipient_];u32 owner=MAX_PLAYERS;unsigned int key[5];
        if (!ctx.queryClaimedActor(actor.hand,&owner,key) || owner!=ctx.localId ||
            owner!=actor.owner || memcmp(key,actor.key,sizeof(key))) return;
        requestAttempted_=true;
        const unsigned long pickupTick=GetTickCount();
        mutated_=engine::requestEnvironmentItemPickup(ctx.gw,actor.hand,selected_.hand);
        if (!mutated_) failed_=true;
        char line[768];_snprintf(line,sizeof(line)-1,
            "SCENARIO ENVIRONMENT PICKUP side=%s t=%lu tick=%lu startTick=%lu world=%I64u load=%u scope=%u region=%d,%d epoch=%u id=%I64u sourceHand=%u,%u,%u,%u,%u actorOwner=%u actorKey=%u,%u,%u,%u,%u qty=%u beforeUnits=%u nativeSubmitted=%d localId=%u",
            ctx.isHost?"HOST":"JOIN",ctx.elapsedMs,pickupTick,ctx.scenarioStartTick,world,load,scope,x_,z_,epoch,selectedId_,
            selected_.hand[0],selected_.hand[1],selected_.hand[2],selected_.hand[3],selected_.hand[4],
            actor.owner,actor.key[0],actor.key[1],actor.key[2],actor.key[3],actor.key[4],
            (unsigned)selected_.object.item.quantity,actor.units,mutated_?1:0,ctx.localId);
        line[sizeof(line)-1]=0;logLine(line);
    }
    struct TravelActorTrace {
        int live,squad,terrain,furnitureRead,furnitureValid,furnitureKind,relocation,move,position,bounds;
        int finalLive,finalTerrain,finalPosition,finalBounds;
        float x,y,z,ax,ay,az,distance2,finalY,finalX,finalObservedY,finalZ,finalDistance2;
    };
    struct TravelIdentityTrace { unsigned hand[5],matches;int read; };
    struct TravelTrace {
        FixtureRosterTrace roster;
        TravelActorTrace actor[128];TravelIdentityTrace identity[128];
        const char* boundary;unsigned currentCount,identityRows;
        int fixture,beforeCamera,leaderRead,leaderPresent,focus;
    };
    void logTravelTrace(const ScenarioContext& ctx,bool away,unsigned attempt,const TravelTrace& trace,bool ok) {
        char line[1536];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO ENVIRONMENT TRAVEL-TRACE side=%s away=%d attempt=%u t=%lu world=%I64u load=%u localId=%u savedCount=%u currentCount=%u fixture=%d censusBoundary=%s censusCount=%u censusIndex=%u identityRows=%u boundary=%s ok=%d unchecked=-1",
            ctx.isHost?"HOST":"JOIN",away?1:0,attempt,ctx.elapsedMs,ctx.worldToken,ctx.loadId,ctx.localId,
            (unsigned)actors_.size(),trace.currentCount,trace.fixture,trace.roster.boundary,trace.roster.count,
            trace.roster.index,trace.identityRows,trace.boundary,ok?1:0);
        line[sizeof(line)-1]=0;logLine(line);
        for (unsigned i=0;i<trace.identityRows;++i) {
            const TravelIdentityTrace& r=trace.identity[i];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO ENVIRONMENT TRAVEL-IDENTITY side=%s away=%d attempt=%u t=%lu index=%u hand=%u,%u,%u,%u,%u read=%d savedMatches=%u",
                ctx.isHost?"HOST":"JOIN",away?1:0,attempt,ctx.elapsedMs,i,
                r.hand[0],r.hand[1],r.hand[2],r.hand[3],r.hand[4],r.read,r.matches);
            line[sizeof(line)-1]=0;logLine(line);
        }
        for (unsigned i=0;i<actors_.size() && i<128;++i) {
            const FixtureActor& a=actors_[i];const TravelActorTrace& r=trace.actor[i];
            u32 owner=MAX_PLAYERS;unsigned key[5]={0,0,0,0,0};
            // Existing authenticated read adapter only; claim results never gate movement.
            const bool claimed=ctx.queryClaimedActor && ctx.queryClaimedActor(a.hand,&owner,key);
            const char* first=r.live<0?"not_reached":!r.live?"resolve":!r.squad?"player_squad":
                r.terrain==0?"terrain":!r.furnitureRead?"furniture_read":!r.furnitureValid?"furniture_valid":
                r.furnitureKind?"furniture_kind":!r.relocation?"relocation":!r.move?"move_order":
                !r.position?"position_read":!r.bounds?"position_bounds":"ok";
            _snprintf(line,sizeof(line)-1,
                "SCENARIO ENVIRONMENT TRAVEL-ACTOR side=%s away=%d attempt=%u t=%lu index=%u hand=%u,%u,%u,%u,%u claim=%d owner=%u localId=%u localOwner=%d canonical=%u,%u,%u,%u,%u live=%d squad=%d terrain=%d furnitureRead=%d furnitureValid=%d furnitureKind=%d relocation=%d move=%d positionRead=%d bounds=%d target=%.9g,%.9g,%.9g actual=%.9g,%.9g,%.9g distance2=%.9g first=%s",
                ctx.isHost?"HOST":"JOIN",away?1:0,attempt,ctx.elapsedMs,i,
                a.hand[0],a.hand[1],a.hand[2],a.hand[3],a.hand[4],claimed?1:0,owner,ctx.localId,
                claimed?(owner==ctx.localId?1:0):-1,key[0],key[1],key[2],key[3],key[4],
                r.live,r.squad,r.terrain,r.furnitureRead,r.furnitureValid,r.furnitureKind,r.relocation,r.move,
                r.position,r.bounds,r.x,r.y,r.z,r.ax,r.ay,r.az,r.distance2,first);
            line[sizeof(line)-1]=0;logLine(line);
            _snprintf(line,sizeof(line)-1,
                "SCENARIO ENVIRONMENT TRAVEL-FINAL side=%s away=%d attempt=%u t=%lu index=%u hand=%u,%u,%u,%u,%u live=%d terrain=%d positionRead=%d bounds=%d target=%.9g,%.9g,%.9g actual=%.9g,%.9g,%.9g distance2=%.9g",
                ctx.isHost?"HOST":"JOIN",away?1:0,attempt,ctx.elapsedMs,i,
                a.hand[0],a.hand[1],a.hand[2],a.hand[3],a.hand[4],r.finalLive,r.finalTerrain,
                r.finalPosition,r.finalBounds,r.x,r.finalY,r.z,r.finalX,r.finalObservedY,r.finalZ,r.finalDistance2);
            line[sizeof(line)-1]=0;logLine(line);
        }
        _snprintf(line,sizeof(line)-1,
            "SCENARIO ENVIRONMENT TRAVEL-CAMERA side=%s away=%d attempt=%u t=%lu beforeCamera=%d leaderRead=%d leaderPresent=%d focus=%d ok=%d",
            ctx.isHost?"HOST":"JOIN",away?1:0,attempt,ctx.elapsedMs,trace.beforeCamera,
            trace.leaderRead,trace.leaderPresent,trace.focus,ok?1:0);
        line[sizeof(line)-1]=0;logLine(line);
    }
    bool travel(const ScenarioContext& ctx,bool away) {
        unsigned& attempts=travelTraceAttempts_[away?0:1];const bool observe=attempts<8;
        if (observe) ++attempts;
        TravelTrace trace;
        if (observe) {
            memset(&trace,0,sizeof(trace));trace.roster.boundary="not_called";trace.boundary="saved_roster_empty";
            trace.fixture=trace.beforeCamera=trace.leaderRead=trace.leaderPresent=trace.focus=-1;
            for (unsigned i=0;i<128;++i) {
                TravelActorTrace& r=trace.actor[i];
                r.live=r.squad=r.terrain=r.furnitureRead=r.furnitureValid=r.furnitureKind=
                    r.relocation=r.move=r.position=r.bounds=r.finalLive=r.finalTerrain=r.finalPosition=r.finalBounds=-1;
                r.distance2=r.finalDistance2=-1;
            }
        }
        Character* players[128];unsigned n=0;
        if (actors_.empty()) { if (observe) logTravelTrace(ctx,away,attempts,trace,false);return false; }
        const bool fixture=fixtureActors(ctx.gw,players,&n,observe?&trace.roster:0);
        if (observe) { trace.fixture=fixture?1:0;trace.currentCount=n;trace.boundary=fixture?"roster_count":"fixture_census"; }
        if (!fixture || n!=actors_.size()) { if (observe) logTravelTrace(ctx,away,attempts,trace,false);return false; }
        // Check the whole exact saved fixture before moving any body.
        for (unsigned i=0;i<n;++i) {
            unsigned int h[5];const bool read=engine::readObjectHand(players[i],h);
            if (observe) {
                trace.identityRows=i+1;trace.identity[i].read=read?1:0;trace.boundary="roster_hand_read";
                if (read) memcpy(trace.identity[i].hand,h,sizeof(h));
            }
            if (!read) { if (observe) logTravelTrace(ctx,away,attempts,trace,false);return false; }
            unsigned matches=0;for (unsigned j=0;j<actors_.size();++j) if (!memcmp(h,actors_[j].hand,20)) ++matches;
            if (observe) { trace.identity[i].matches=matches;trace.boundary="roster_hand_membership"; }
            if (matches!=1) { if (observe) logTravelTrace(ctx,away,attempts,trace,false);return false; }
        }
        if (observe) trace.boundary="travel_predicates";
        bool ok=true;
        for (unsigned i=0;i<actors_.size();++i) {
            const FixtureActor& a=actors_[i];Character* c=engine::resolveCharByHand(a.hand[3],a.hand[4],a.hand[0],a.hand[1],a.hand[2]);
            float x=a.x+(away?60000.0f:0),y=a.y,z=a.z,ax=0,ay=0,az=0;
            TravelActorTrace& r=trace.actor[i];r.live=c?1:0;
            engine::FurnitureRead furniture;memset(&furniture,0,sizeof(furniture));
            // Assign only when the original short-circuit expression evaluates that operand.
            bool valid=c && (r.squad=engine::isPlayerSquad(ctx.gw,c)) && (!away || (r.terrain=engine::terrainHeightAt(x,z,&y))) &&
                (r.furnitureRead=engine::readFurniture(c,&furniture)) && (r.furnitureValid=furniture.valid) && !(r.furnitureKind=furniture.kind);
            if (valid) { engine::clearGoals(c);engine::endAction(c);valid=(r.relocation=invokeRelocation(c,x,y,z)) && (r.move=engine::orderMoveTo(c,x,y,z)); }
            valid=valid && (r.position=engine::readPos(c,&ax,&ay,&az)) &&
                (r.bounds=((r.distance2=(ax-x)*(ax-x)+(ay-y)*(ay-y)+(az-z)*(az-z))<=25));
            if (observe) { r.x=x;r.y=y;r.z=z;r.ax=ax;r.ay=ay;r.az=az; }
            ok=ok && valid;
        }
        // Later relocations must not have displaced an earlier fixture member.
        for (unsigned i=0;i<actors_.size();++i) {
            const FixtureActor& a=actors_[i];Character* c=engine::resolveCharByHand(a.hand[3],a.hand[4],a.hand[0],a.hand[1],a.hand[2]);
            float x=a.x+(away?60000.0f:0),y=a.y,ax=0,ay=0,az=0;
            TravelActorTrace& r=trace.actor[i];r.finalLive=c?1:0;
            const bool terrain=!away || (r.finalTerrain=engine::terrainHeightAt(x,a.z,&y));
            ok=terrain && (r.finalPosition=engine::readPos(c,&ax,&ay,&az)) &&
                (r.finalBounds=((r.finalDistance2=(ax-x)*(ax-x)+(ay-y)*(ay-y)+(az-a.z)*(az-a.z))<=25)) && ok;
            if (observe) { r.finalY=y;r.finalX=ax;r.finalObservedY=ay;r.finalZ=az; }
        }
        if (observe) trace.beforeCamera=ok?1:0;
        Character* lead=engine::leader(ctx.gw);
        if (observe) { trace.leaderRead=1;trace.leaderPresent=lead?1:0; }
        ok=ok && lead && (trace.focus=engine::cameraFocusOn(ctx.gw,lead));
        if (observe) logTravelTrace(ctx,away,attempts,trace,ok);
        phase(ctx,away?"travel_away":"travel_return",ok);return ok;
    }
    bool lifecycle(const ScenarioContext& ctx) {
        if (ctx.worldToken!=sentinelWorld_ || !ctx.loadId) return false;
        if (ctx.elapsedMs>=40000 && ctx.elapsedMs<80000 && ctx.elapsedMs>=nextTravel_) {
            nextTravel_=ctx.elapsedMs+3000;if (travel(ctx,true)) awayConfirmed_=true;
        }
        if (ctx.elapsedMs>=80000 && ctx.elapsedMs<115000 && ctx.elapsedMs>=nextTravel_) { nextTravel_=ctx.elapsedMs+3000;returned_=travel(ctx,false); }
        engine::ProceduralRegionRead regions[256];bool complete=false;
        unsigned n=engine::enumerateProceduralRegions(ctx.gw,regions,256,&complete);bool present=false;
        for (unsigned i=0;i<n && i<256;++i) if (regions[i].x==x_ && regions[i].z==z_) present=true;
        if (!unloaded_ && awayConfirmed_ && ctx.elapsedMs>=45000 && ctx.elapsedMs<80000 && complete && n<256 && !present) {
            unloaded_=true;sentinelScopeRetired_=true;postSamples_=0;phase(ctx,"native_region_unloaded",true);
        }
        if (returnRebound_ && !reconnectRebound_ && ctx.elapsedMs>=135000 &&
            ctx.loadId!=sentinelLoad_ && (ctx.isHost?reconnectLost_:reconnectAccepted_))
            sentinelScopeRetired_=true;
        if (!ctx.isHost && !reconnectAttempted_ && ctx.elapsedMs>=135000) {
            reconnectAttempted_=true;
            reconnectAccepted_=ctx.reconnectSession && ctx.reconnectSession();
            // The callback may synchronously destroy every native binding.
            sentinelScopeRetired_=true;postSamples_=0;
            phase(ctx,"native_reconnect_requested",reconnectAccepted_);if (!reconnectAccepted_) failed_=true;
            return false;
        }
        return true;
    }
};
// Local SDK contract evidence deliberately stays outside ENV publication/READY.
// Canonical hex contains explicit scalar fields, never SDK object layouts/padding.
void groupHex(std::string& out,const void* bytes,size_t n) {
    static const char digits[]="0123456789abcdef";const unsigned char* p=(const unsigned char*)bytes;
    for (size_t i=0;i<n;++i) { out+=digits[p[i]>>4];out+=digits[p[i]&15]; }
}
template<class T> void groupScalar(std::string& out,const T& value) { groupHex(out,&value,sizeof(value)); }
std::string groupFloatHex(float value) { std::string out;groupScalar(out,value);return out; }
void groupText(std::string& out,const char* value) {
    const unsigned n=(unsigned)strlen(value);groupScalar(out,n);groupHex(out,value,n);
}
std::string groupHand(const unsigned int h[5]) {
    char text[80];_snprintf(text,sizeof(text),"%u.%u.%u.%u.%u",h[0],h[1],h[2],h[3],h[4]);return text;
}
std::string groupRecipe(const InvItemEntry& item) {
    std::string out;groupText(out,item.stringID);groupScalar(out,item.itemType);groupScalar(out,item.quantity);
    groupScalar(out,item.quality);groupScalar(out,item.locked);groupScalar(out,item.level);
    groupText(out,item.manufacturer);groupText(out,item.material);return out;
}
std::string groupSource(const engine::NativeEnvironmentGroupSource& source) {
    std::string out;groupHex(out,source.groupHand,sizeof(source.groupHand));groupHex(out,source.homeHand,sizeof(source.homeHand));
    groupScalar(out,source.identityGeneration);groupText(out,source.groupSID);groupText(out,source.sourceName);
    groupText(out,source.instanceID);groupHex(out,&source.placement,sizeof(source.placement));
    const unsigned first=source.firstTime?1:0;groupScalar(out,first);return out;
}
std::string groupPose(const EnvironmentItemObject& s) {
    std::string out;groupScalar(out,s.x);groupScalar(out,s.y);groupScalar(out,s.z);
    groupScalar(out,s.rotationW);groupScalar(out,s.rotationX);groupScalar(out,s.rotationY);groupScalar(out,s.rotationZ);
    groupScalar(out,s.floor);groupScalar(out,s.flags);return out;
}
std::string groupValues(const EnvironmentItemObject& s) {
    std::string out;groupScalar(out,s.condition);groupScalar(out,s.charges);groupScalar(out,s.fullCharge);return out;
}
unsigned groupDigest(const std::string& text) {
    unsigned hash=2166136261u;for (size_t i=0;i<text.size();++i) { hash^=(unsigned char)text[i];hash*=16777619u; }return hash;
}
struct GroupContractMember {
    engine::GroundItemRow row;RawEnvironmentMember raw;
    engine::NativeEnvironmentGroupSource source;engine::NativeEnvironmentGroupChildState child;
    bool known;std::string sourceKey,recipe,pose,values,state;
};
Ogre::Quaternion groupNativeRotation(const float raw[4]) {
    // Match readNativeItemScalars' descriptor convention on a copy only.
    // The original quaternion remains an exact independent closure witness.
    Ogre::Quaternion rotation(raw[0],raw[1],raw[2],raw[3]);rotation.normalise();
    if (rotation.w<0 || (rotation.w==0 && (rotation.x<0 || (rotation.x==0 && (rotation.y<0 || (rotation.y==0 && rotation.z<0)))))) {
        rotation.w=-rotation.w;rotation.x=-rotation.x;rotation.y=-rotation.y;rotation.z=-rotation.z;
    }
    return rotation;
}
bool groupNativeMatches(const GroupContractMember& member) {
    const engine::NativeEnvironmentGroupChildState& c=member.child;
    const engine::GroundItemIdentityRow& r=member.raw.identity;
    const Ogre::Quaternion rotation=groupNativeRotation(member.raw.rotation);
    return member.raw.physical && !memcmp(c.hand,member.row.hand,sizeof(c.hand)) &&
        samePickupRecipe(c.state.item,r.item) && c.state.item.quantity==r.item.quantity &&
        c.state.x==member.row.x && c.state.y==member.row.y && c.state.z==member.row.z &&
        c.state.rotationW==rotation.w && c.state.rotationX==rotation.x &&
        c.state.rotationY==rotation.y && c.state.rotationZ==rotation.z &&
        c.state.floor==member.row.floor && c.state.flags==member.raw.flags &&
        c.state.condition==r.condition && c.state.charges==r.charges && c.state.fullCharge==r.fullCharge &&
        !memcmp(c.parent,r.insideBuilding,sizeof(c.parent)) && !memcmp(c.owner,r.properOwner,sizeof(c.owner)) &&
        !memcmp(c.persistent,member.raw.persistentOwner,sizeof(c.persistent));
}
bool groupToken(const char* value) {
    if (!*value) return false;
    for (const unsigned char* p=(const unsigned char*)value;*p;++p) if (*p<=32 || *p>=127 || *p=='=' || *p=='\'') return false;
    return true;
}
bool groupCapture(GameWorld* world,std::vector<GroupContractMember>& out,const char** reason=0) {
    out.clear();const unsigned generation=engine::groundItemIdentityGeneration();
    if (reason) *reason="baseline_native_census_open";
    static engine::GroundItemRow opening[ENVIRONMENT_ITEMS_MAX],closing[ENVIRONMENT_ITEMS_MAX];
    engine::GroundItemCensusStatus begin,end;
    const unsigned n=engine::captureLoadedEnvironmentItemCandidates(world,opening,ENVIRONMENT_ITEMS_MAX,&begin);
    if (!begin.complete || begin.overflow || begin.unresolved || begin.loadingZones || begin.noContentZones ||
        begin.unavailable || begin.fault || begin.written!=n || !n) return false;
    std::sort(opening,opening+n,rawCandidateLess);
    out.reserve(n);
    for (unsigned i=0;i<n;++i) {
        if (i && !memcmp(opening[i-1].hand,opening[i].hand,sizeof(opening[i].hand))) return false;
        GroupContractMember member;member.row=opening[i];member.known=false;
        memset(&member.source,0,sizeof(member.source));memset(&member.child,0,sizeof(member.child));
        if (reason) *reason="baseline_raw_native_member";
        if (!readRawEnvironmentMember(member.row,&member.raw)) return false;
        const engine::GroundItemIdentityRow& identity=member.raw.identity;
        if (identity.rawInputTruncated || identity.rawInputFault || identity.rawInputOverflow ||
            !groupToken(identity.item.stringID) || !identity.item.quantity) return false;
        if (member.raw.group && engine::readNativeEnvironmentGroupSource(member.raw.group,&member.source)) {
            if (reason) *reason="baseline_native_group_source";
            if (!member.source.complete || member.source.identityGeneration!=generation) return false;
            bool present=false;
            if (reason) *reason="baseline_native_group_sdk_read";
            if (!engine::readNativeEnvironmentGroupChild(world,member.source,&member.child,&present)) return false;
            if (reason) *reason="baseline_native_group_raw_match";
            if (!present || !groupNativeMatches(member)) return false;
            member.known=true;member.sourceKey=groupSource(member.source);
            for (unsigned j=0;j<out.size();++j) if (out[j].known && out[j].sourceKey==member.sourceKey) return false;
        } else member.sourceKey="-";
        EnvironmentItemObject scalar;memset(&scalar,0,sizeof(scalar));
        scalar.item=identity.item;scalar.x=member.row.x;scalar.y=member.row.y;scalar.z=member.row.z;
        const Ogre::Quaternion rotation=groupNativeRotation(member.raw.rotation);
        scalar.rotationW=rotation.w;scalar.rotationX=rotation.x;
        scalar.rotationY=rotation.y;scalar.rotationZ=rotation.z;
        scalar.floor=member.row.floor;scalar.flags=member.raw.flags;
        scalar.condition=identity.condition;scalar.charges=identity.charges;scalar.fullCharge=identity.fullCharge;
        member.recipe=groupRecipe(scalar.item);member.pose=groupPose(scalar);member.values=groupValues(scalar);
        // All readable candidates, including unknown/unmanaged origins, are untouched sentinels.
        std::string& state=member.state;state=member.recipe+member.pose+member.values;
        groupHex(state,identity.properOwner,sizeof(identity.properOwner));groupHex(state,identity.inventoryOwner,sizeof(identity.inventoryOwner));
        groupHex(state,identity.insideBuilding,sizeof(identity.insideBuilding));groupHex(state,member.raw.persistentOwner,sizeof(member.raw.persistentOwner));
        groupScalar(state,member.raw.group);groupScalar(state,member.row.zoneX);groupScalar(state,member.row.zoneY);
        const unsigned physical=member.raw.physical?1:0,ground=member.row.nativeOnGround?1:0;
        groupScalar(state,physical);groupScalar(state,ground);
        const unsigned saved=identity.savedInput?1:0,first=identity.firstTime?1:0,loaded=identity.rawLoadedInput?1:0;
        groupScalar(state,saved);groupScalar(state,first);groupScalar(state,loaded);
        groupText(state,identity.instanceID);groupText(state,identity.sourceName);groupText(state,identity.instanceRef);groupText(state,identity.baseSID);
        groupScalar(state,identity.rawStateType);groupText(state,identity.rawStateID);groupText(state,identity.rawSourceName);
        out.push_back(std::move(member));
    }
    if (reason) *reason="baseline_native_census_close";
    const unsigned closed=engine::captureLoadedEnvironmentItemCandidates(world,closing,ENVIRONMENT_ITEMS_MAX,&end);
    if (!end.complete || end.overflow || end.unresolved || end.loadingZones || end.noContentZones || end.unavailable || end.fault ||
        end.written!=closed || closed!=n || generation!=engine::groundItemIdentityGeneration() ||
        begin.registryItems!=end.registryItems || begin.activeZones!=end.activeZones || begin.loadedZones!=end.loadedZones ||
        begin.groundItems!=end.groundItems || begin.notGround!=end.notGround ||
        begin.inventoryItems!=end.inventoryItems || begin.equippedItems!=end.equippedItems) return false;
    std::sort(closing,closing+closed,rawCandidateLess);
    for (unsigned i=0;i<n;++i) if (!sameRawCandidate(opening[i],closing[i])) return false;
    return true;
}
struct GroupRateRead {
    float consensus,applied,native;
    bool consensusPaused,nativePaused,consensusRead,nativeRead;
    GroupRateRead():consensus(-1),applied(-1),native(-1),
        consensusPaused(true),nativePaused(true),consensusRead(false),nativeRead(false) {}
};
class EnvironmentGroupNativeContractScenario:public TimedScenario {
public:
    EnvironmentGroupNativeContractScenario():TimedScenario("environment_group_native_contract",1000),
        world_(0),load_(0),generation_(0),stage_(0),sequence_(0),observations_(0),next_(0),first_(0),mutationMs_(0),
        requestMs_(0),failed_(false),reconcilePending_(false) {
        memset(&original_,0,sizeof(original_));memset(&replacement_,0,sizeof(replacement_));
        memset(&target_,0,sizeof(target_));memset(&donor_,0,sizeof(donor_));memset(expected_,0,sizeof(expected_));
    }
    virtual bool requiresPairedWorld() const { return true; }
    virtual bool readyToStart(const ScenarioContext& ctx) {
        std::vector<PickupActor> actors;GroupRateRead rates;const char* reason=0;
        return ctx.gameplayLive && ctx.pairedWorldReady && ctx.worldToken && ctx.loadId && claimedActors(ctx,actors) &&
            normalRate(ctx,rates,&reason);
    }
    virtual void onAdmissionFailed(const ScenarioContext&) { passed_=false;logLine("SCENARIO ENVGROUP FAIL reason=genuine_paired_admission_missing"); }
    virtual void onStart(const ScenarioContext& ctx) {
        world_=ctx.worldToken;load_=ctx.loadId;generation_=engine::groundItemIdentityGeneration();
        const char* env=getenv("KENSHICOOP_ENVIRONMENT_ITEMS");const char* trace=getenv("KENSHICOOP_ENV_TRACE_SID");
        if (!env || strcmp(env,"0") || !trace || strcmp(trace,"42309-changes_otto.mod")) { fail("baseline_diagnostic_scope");return; }
        if (!current(ctx)) return;
        const char* reason=0;
        if (!groupCapture(ctx.gw,baseline_,&reason)) { fail(reason?reason:"baseline_native_census_close");return; }
        bool sentinel=false;
        for (unsigned i=0;i<baseline_.size();++i) if (!baseline_[i].known) sentinel=true;
        if (!sentinel) { fail("untouched_unknown_unmanaged_sentinel_missing");return; }
        int selected=-1,donor=-1;
        for (unsigned i=0;i<baseline_.size();++i) {
            const GroupContractMember& m=baseline_[i];
            if (m.known && m.raw.physical && m.child.state.item.itemType==4 &&
                !strcmp(m.child.state.item.stringID,"42309-changes_otto.mod") &&
                engine::environmentObservedGroupChildSafe(ctx.gw,m.source,m.child.hand)) { selected=(int)i;break; }
        }
        for (unsigned i=0;selected>=0 && i<baseline_.size();++i) {
            const GroupContractMember& m=baseline_[i];
            if ((int)i!=selected && m.known && m.raw.physical && m.child.state.item.itemType==4 &&
                strcmp(m.child.state.item.stringID,baseline_[selected].child.state.item.stringID) &&
                engine::environmentObservedGroupChildSafe(ctx.gw,m.source,m.child.hand)) { donor=(int)i;break; }
        }
        if (selected<0 || donor<0) { fail("known_target_and_second_actual_type4_recipe_missing");return; }
        target_=baseline_[selected].source;donor_=baseline_[donor].source;original_=baseline_[selected].child;
        replacement_=original_;replacement_.state.item=baseline_[donor].child.state.item;
        replacement_.state.condition=baseline_[donor].child.state.condition;
        replacement_.state.charges=baseline_[donor].child.state.charges;replacement_.state.fullCharge=baseline_[donor].child.state.fullCharge;
        memcpy(expected_,original_.hand,sizeof(expected_));
        if (!actorState(ctx,actors_)) {
            char line[8192];_snprintf(line,sizeof(line),"SCENARIO ENVGROUP ACTORS role=%s readable=0 before=- after=%s",
                ctx.isHost?"HOST":"JOIN",actors_.c_str());logLine(line);
            fail("complete_actor_inventory_baseline");return;
        }
        if (!observe(ctx,baseline_)) return;
        next_=GetTickCount64();
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (failed_) return finish(ctx,false);
        if (!current(ctx)) return finish(ctx,false);
        if (ctx.elapsedMs>=60000) { fail("native_contract_deadline");return finish(ctx,false); }
        const ULONGLONG now=GetTickCount64();if (now<next_) return false;
        if (reconcilePending_) {
            if (now-requestMs_>=6000) { fail("positive_native_pending_deadline");return finish(ctx,false); }
            mutate(ctx,true);return failed_?finish(ctx,false):false;
        }
        if (!stage_) { mutate(ctx);return failed_?finish(ctx,false):false; }
        std::vector<GroupContractMember> rows;
        const bool beforeMaterialization=!observations_ && stage_!=2;
        const bool captured=beforeMaterialization?materialized(ctx,rows):groupCapture(ctx.gw,rows);
        // SDK load may queue physical creation. Before the first strict AFTER
        // sample only, allow normal ticks to materialize it; never drain/unpause.
        if (beforeMaterialization && !captured) {
            const ULONGLONG pendingMs=GetTickCount64();
            if (pendingMs-mutationMs_>=6000) { fail("normal_sdk_materialization_deadline");return finish(ctx,false); }
            char line[2048];_snprintf(line,sizeof(line),
                "SCENARIO ENVGROUP PENDING role=%s phase=%s ms=%I64u source=%s expected=%s complete=0 preObservation=1",
                ctx.isHost?"HOST":"JOIN",phase(),pendingMs,groupSource(target_).c_str(),groupHand(expected_).c_str());logLine(line);
            next_=pendingMs+250;return false;
        }
        if (!captured || !observe(ctx,rows)) { if (!failed_) fail("full_native_census_incomplete");return finish(ctx,false); }
        next_=GetTickCount64()+1000;
        if (observations_>=8 && GetTickCount64()-first_>=6000 && GetTickCount64()-mutationMs_>=6000) {
            if (stage_==3) return finish(ctx,true);
            mutate(ctx);
        }
        return failed_?finish(ctx,false):false;
    }
    bool materialized(const ScenarioContext& ctx,std::vector<GroupContractMember>& rows) {
        engine::NativeEnvironmentGroupChildState child;bool present=false;
        if (!engine::readNativeEnvironmentGroupChild(ctx.gw,target_,&child,&present) ||
            !present || memcmp(child.hand,expected_,sizeof(expected_))) return false;
        engine::GroundItemRow row;memset(&row,0,sizeof(row));memcpy(row.hand,child.hand,sizeof(row.hand));
        row.x=child.state.x;row.y=child.state.y;row.z=child.state.z;row.floor=child.state.floor;
        RawEnvironmentMember raw;
        if (!readRawEnvironmentMember(row,&raw) || !raw.physical || !groupCapture(ctx.gw,rows)) return false;
        const std::string target=groupSource(target_);
        for (unsigned i=0;i<rows.size();++i) if (rows[i].sourceKey==target)
            return rows[i].known && rows[i].raw.physical && !memcmp(rows[i].row.hand,expected_,sizeof(expected_));
        return false;
    }
private:
    u64 world_;u32 load_;unsigned generation_,stage_,sequence_,observations_;
    ULONGLONG next_,first_,mutationMs_,requestMs_;bool failed_,reconcilePending_;unsigned int expected_[5];
    engine::NativeEnvironmentGroupSource target_,donor_;
    engine::NativeEnvironmentGroupChildState original_,replacement_;
    std::vector<GroupContractMember> baseline_;std::string actors_;
    const char* phase() const { return stage_==0?"baseline":stage_==1?"replace":stage_==2?"remove":"restore"; }
    void fail(const char* reason) {
        failed_=true;passed_=false;char line[256];_snprintf(line,sizeof(line),"SCENARIO ENVGROUP FAIL reason=%s",reason);logLine(line);
    }
    bool normalRate(const ScenarioContext& ctx,GroupRateRead& r,const char** reason) const {
        r.consensusRead=ctx.querySpeedConsensus && ctx.querySpeedConsensus(ctx.gw,ctx.worldToken,ctx.loadId,
            &r.consensus,&r.applied,&r.consensusPaused);
        r.nativeRead=engine::readGameSpeed(ctx.gw,&r.native,&r.nativePaused);
        if (!r.consensusRead) *reason="consensus_or_last_quiet_write_unavailable";
        else if (r.consensus!=1.0f) *reason="consensus_nominal_not_one";
        else if (r.consensusPaused) *reason="consensus_paused";
        else if (!r.nativeRead) *reason="native_speed_read_failed";
        else if (r.nativePaused) *reason="native_paused";
        else if (!_finite(r.native) || r.native<0.05f || r.native>5.0f) *reason="native_speed_out_of_bounds";
        else if (!_finite(r.applied) || r.applied<0.05f || r.applied>5.0f) *reason="applied_speed_out_of_bounds";
        else if (r.native!=r.applied) *reason="native_applied_speed_mismatch";
        else return true;
        return false;
    }
    bool current(const ScenarioContext& ctx,GroupRateRead* out=0) {
        GroupRateRead rates;const char* reason=0;
        const unsigned actualGeneration=engine::groundItemIdentityGeneration();
        if (!ctx.gameplayLive) reason="native_world_not_live";
        else if (!ctx.pairedWorldReady) reason="paired_world_not_ready";
        else if (ctx.worldToken!=world_) reason="world_token_changed";
        else if (ctx.loadId!=load_) reason="load_id_changed";
        else if (actualGeneration!=generation_) reason="native_identity_generation_changed";
        else if (normalRate(ctx,rates,&reason)) { if (out) *out=rates;return true; }
        double hours=-1;float hourLen=-1;
        const bool clockRead=ctx.gameplayLive && engine::readGameClock(ctx.gw,&hours,&hourLen);
        std::string nativeHex,appliedHex,consensusHex;
        groupScalar(nativeHex,rates.native);groupScalar(appliedHex,rates.applied);groupScalar(consensusHex,rates.consensus);
        char line[1024];_snprintf(line,sizeof(line),
            "SCENARIO ENVGROUP CURRENT role=%s reason=%s live=%d paired=%d world=%I64u expectedWorld=%I64u load=%u expectedLoad=%u gen=%u expectedGen=%u clockRead=%d hours=%.9g hourLen=%.9g consensusRead=%d consensus=%.9g consensusHex=%s consensusPaused=%d nativeRead=%d native=%.9g nativeHex=%s nativePaused=%d applied=%.9g appliedHex=%s",
            ctx.isHost?"HOST":"JOIN",reason,ctx.gameplayLive?1:0,ctx.pairedWorldReady?1:0,
            ctx.worldToken,world_,ctx.loadId,load_,actualGeneration,generation_,clockRead?1:0,hours,hourLen,
            rates.consensusRead?1:0,rates.consensus,consensusHex.c_str(),rates.consensusPaused?1:0,
            rates.nativeRead?1:0,rates.native,nativeHex.c_str(),rates.nativePaused?1:0,rates.applied,appliedHex.c_str());
        logLine(line);fail(reason);return false;
    }
    bool actorState(const ScenarioContext& ctx,std::string& out) {
        out.clear();std::vector<PickupActor> actors;if (!claimedActors(ctx,actors)) return false;
        for (unsigned i=0;i<actors.size();++i) {
            Character* actor=engine::resolveCharByHand(actors[i].hand[3],actors[i].hand[4],actors[i].hand[0],actors[i].hand[1],actors[i].hand[2]);
            float x,y,z;u32 original=0,replacement=0;
            if (!actor || !engine::readPos(actor,&x,&y,&z) ||
                !engine::readEnvironmentPickupUnits(ctx.gw,actors[i].hand,original_.state.item,&original) ||
                !engine::readEnvironmentPickupUnits(ctx.gw,actors[i].hand,replacement_.state.item,&replacement)) return false;
            groupHex(out,actors[i].hand,sizeof(actors[i].hand));groupHex(out,actors[i].key,sizeof(actors[i].key));
            groupScalar(out,actors[i].owner);groupScalar(out,x);groupScalar(out,y);groupScalar(out,z);
            groupScalar(out,original);groupScalar(out,replacement);
        }
        return !out.empty();
    }
    std::string childFields(const engine::NativeEnvironmentGroupChildState& child,bool present) {
        static const unsigned int empty[5]={0,0,0,0,0};
        return std::string("hand=")+groupHand(present?child.hand:empty)+" recipe="+(present?groupRecipe(child.state.item):"-")+
            " pose="+(present?groupPose(child.state):"-")+" values="+(present?groupValues(child.state):"-")+
            " parent="+groupHand(present?child.parent:empty)+" owner="+groupHand(present?child.owner:empty)+
            " persistent="+groupHand(present?child.persistent:empty);
    }
    bool observe(const ScenarioContext& ctx,const std::vector<GroupContractMember>& rows) {
        GroupRateRead rates;if (!current(ctx,&rates)) return false;
        std::string actors;engine::NativeEnvironmentGroupChildState child;bool present=false;
        if (!actorState(ctx,actors)) {
            char line[8192];_snprintf(line,sizeof(line),"SCENARIO ENVGROUP ACTORS role=%s readable=0 before=%s after=%s",
                ctx.isHost?"HOST":"JOIN",actors_.c_str(),actors.c_str());logLine(line);
            fail("actor_inventory_read_failed");return false;
        }
        if (actors!=actors_) {
            char line[8192];_snprintf(line,sizeof(line),"SCENARIO ENVGROUP ACTORS role=%s before=%s after=%s",
                ctx.isHost?"HOST":"JOIN",actors_.c_str(),actors.c_str());logLine(line);
            fail("actor_identity_owner_position_or_inventory_changed");return false;
        }
        if (!engine::readNativeEnvironmentGroupChild(ctx.gw,target_,&child,&present)) {
            char line[512];_snprintf(line,sizeof(line),"SCENARIO ENVGROUP CHILD-READ role=%s phase=%s source=%s nativeReadable=0",
                ctx.isHost?"HOST":"JOIN",phase(),groupSource(target_).c_str());logLine(line);
            fail("native_group_child_read_failed");return false;
        }
        if (present!=(stage_!=2)) {
            char line[4096];_snprintf(line,sizeof(line),
                "SCENARIO ENVGROUP PRESENCE role=%s phase=%s expected=%d native=%d count=%u %s",
                ctx.isHost?"HOST":"JOIN",phase(),stage_!=2?1:0,present?1:0,(unsigned)rows.size(),
                childFields(child,present).c_str());
            line[sizeof(line)-1]=0;logLine(line);
            fail("native_group_child_presence_mismatch");return false;
        }
        if (present && memcmp(child.hand,expected_,sizeof(expected_))) {
            char line[256];_snprintf(line,sizeof(line),"SCENARIO ENVGROUP HAND role=%s phase=%s expected=%s native=%s",
                ctx.isHost?"HOST":"JOIN",phase(),groupHand(expected_).c_str(),groupHand(child.hand).c_str());logLine(line);
            fail("native_group_child_hand_mismatch");return false;
        }
        const std::string target=groupSource(target_),donor=groupSource(donor_);
        const engine::NativeEnvironmentGroupChildState& wanted=stage_==1?replacement_:original_;
        unsigned targetCount=0,unrelated=0;
        for (unsigned i=0;i<rows.size();++i) {
            const GroupContractMember& m=rows[i];
            if (m.sourceKey==target) {
                ++targetCount;
                if (!present || !m.known || !groupNativeMatches(m) ||
                    groupRecipe(m.child.state.item)!=groupRecipe(wanted.state.item) ||
                    groupValues(m.child.state)!=groupValues(wanted.state) || groupPose(m.child.state)!=groupPose(original_.state) ||
                    childFields(m.child,true)!=childFields(child,true) ||
                    memcmp(m.child.parent,original_.parent,sizeof(original_.parent)) ||
                    memcmp(m.child.owner,original_.owner,sizeof(original_.owner)) ||
                    memcmp(m.child.persistent,original_.persistent,sizeof(original_.persistent))) {
                    fail("target_recipe_pose_owner_or_full_group_identity");return false;
                }
            } else {
                bool found=false;
                for (unsigned j=0;j<baseline_.size();++j) {
                    const GroupContractMember& old=baseline_[j];
                    if (old.sourceKey!=target && !memcmp(old.row.hand,m.row.hand,sizeof(m.row.hand))) {
                        found=old.state==m.state && old.sourceKey==m.sourceKey &&
                            !memcmp(old.raw.rotation,m.raw.rotation,sizeof(old.raw.rotation));break;
                    }
                }
                if (!found) { fail("unrelated_full_world_identity_or_state");return false; }++unrelated;
            }
        }
        if (targetCount!=(present?1u:0u) || unrelated+1!=baseline_.size() ||
            rows.size()!=baseline_.size()-(present?0u:1u)) { fail("dynamic_full_world_set_count");return false; }
        const ULONGLONG ms=GetTickCount64();char line[8192];++sequence_;
        int length=_snprintf(line,sizeof(line),
            "SCENARIO ENVGROUP BEGIN role=%s seq=%u phase=%s ms=%I64u world=%I64u load=%u gen=%u count=%u complete=1 paired=1 live=1 speed=1 paused=0 actors=%s target=%s donor=%s nativeSpeed=%s appliedSpeed=%s",
            ctx.isHost?"HOST":"JOIN",sequence_,phase(),ms,world_,load_,generation_,(unsigned)rows.size(),actors.c_str(),target.c_str(),donor.c_str(),
            groupFloatHex(rates.native).c_str(),groupFloatHex(rates.applied).c_str());
        if (length<0 || length>=(int)sizeof(line)) { fail("evidence_truncated");return false; }logLine(line);
        std::string digestInput;
        for (unsigned i=0;i<rows.size();++i) {
            const GroupContractMember& m=rows[i];const engine::GroundItemIdentityRow& identity=m.raw.identity;
            length=_snprintf(line,sizeof(line),
                "idx=%u hand=%s source=%s known=%d physical=%d type=%u qty=%u sid=%s recipe=%s pose=%s values=%s parent=%s owner=%s persistent=%s state=%s",
                i+1,groupHand(m.row.hand).c_str(),m.sourceKey.c_str(),m.known?1:0,m.raw.physical?1:0,identity.item.itemType,
                (unsigned)identity.item.quantity,identity.item.stringID,m.recipe.c_str(),m.pose.c_str(),m.values.c_str(),
                groupHand(identity.insideBuilding).c_str(),groupHand(identity.properOwner).c_str(),groupHand(m.raw.persistentOwner).c_str(),m.state.c_str());
            if (length<0 || length>=(int)sizeof(line)-128) { fail("member_evidence_truncated");return false; }
            const std::string payload=line;digestInput+=payload;digestInput+='|';
            _snprintf(line,sizeof(line),"SCENARIO ENVGROUP ROW role=%s seq=%u %s",ctx.isHost?"HOST":"JOIN",sequence_,payload.c_str());logLine(line);
        }
        const std::string fields=childFields(child,present);
        _snprintf(line,sizeof(line),"SCENARIO ENVGROUP CHILD role=%s seq=%u source=%s complete=1 present=%d %s",
            ctx.isHost?"HOST":"JOIN",sequence_,target.c_str(),present?1:0,fields.c_str());logLine(line);
        _snprintf(line,sizeof(line),"SCENARIO ENVGROUP END role=%s seq=%u count=%u digest=%08x complete=1",
            ctx.isHost?"HOST":"JOIN",sequence_,(unsigned)rows.size(),groupDigest(digestInput));logLine(line);
        if (!observations_) first_=ms;++observations_;return true;
    }
    void mutate(const ScenarioContext& ctx,bool retry=false) {
        if (!current(ctx)) return;
        static const unsigned int empty[5]={0,0,0,0,0};
        if (!retry) { ++stage_;requestMs_=GetTickCount64(); }
        else if (!reconcilePending_ || !engine::nativeEnvironmentGroupChildPending(target_)) {
            fail("native_pending_positive_status_lost_no_retry");return;
        }
        // The original child may already have been removed by the owned SDK
        // operation. Only a positive retained operation permits the group guard.
        if (!engine::environmentObservedGroupChildSafe(ctx.gw,target_,retry?empty:expected_)) {
            fail("native_mutation_safety_guard");return;
        }
        unsigned int out[5]={0,0,0,0,0};
        const engine::NativeEnvironmentGroupChildState* wanted=stage_==1?&replacement_:stage_==2?0:&original_;
        const bool ok=engine::reconcileNativeEnvironmentGroupChild(ctx.gw,target_,expected_,wanted,out);
        const ULONGLONG ms=GetTickCount64();char line[4096];
        if (!ok && !memcmp(out,empty,sizeof(out)) && engine::nativeEnvironmentGroupChildPending(target_)) {
            if (ms-requestMs_>=6000 || !engine::environmentObservedGroupChildSafe(ctx.gw,target_,empty)) {
                fail("native_pending_deadline_or_group_safety");return;
            }
            reconcilePending_=true;
            _snprintf(line,sizeof(line),
                "SCENARIO ENVGROUP REQUEST role=%s phase=%s ms=%I64u source=%s expected=%s out=0.0.0.0.0 ok=0 pending=1 complete=0 recipe=%s pose=%s values=%s parent=%s owner=%s persistent=%s",
                ctx.isHost?"HOST":"JOIN",phase(),ms,groupSource(target_).c_str(),groupHand(expected_).c_str(),
                wanted?groupRecipe(wanted->state.item).c_str():"-",wanted?groupPose(wanted->state).c_str():"-",
                wanted?groupValues(wanted->state).c_str():"-",
                wanted?groupHand(wanted->parent).c_str():"0.0.0.0.0",
                wanted?groupHand(wanted->owner).c_str():"0.0.0.0.0",
                wanted?groupHand(wanted->persistent).c_str():"0.0.0.0.0");logLine(line);
            next_=ms+250;return;
        }
        if (ok) {
            engine::NativeEnvironmentGroupChildState actual;bool present=false;
            if (!engine::readNativeEnvironmentGroupChild(ctx.gw,target_,&actual,&present) || present!=(wanted!=0) ||
                (wanted && (memcmp(actual.hand,out,sizeof(out)) ||
                    groupRecipe(actual.state.item)!=groupRecipe(wanted->state.item) ||
                    groupPose(actual.state)!=groupPose(wanted->state) ||
                    groupValues(actual.state)!=groupValues(wanted->state) ||
                    memcmp(actual.parent,wanted->parent,sizeof(actual.parent)) ||
                    memcmp(actual.owner,wanted->owner,sizeof(actual.owner)) ||
                    memcmp(actual.persistent,wanted->persistent,sizeof(actual.persistent)))) ||
                (!wanted && memcmp(out,empty,sizeof(out)))) {
                fail("native_reconcile_full_readback_mismatch");return;
            }
        }
        mutationMs_=GetTickCount64();
        if (mutationMs_-requestMs_>=6000) { fail("native_reconcile_operation_deadline");return; }
        _snprintf(line,sizeof(line),"SCENARIO ENVGROUP MUTATE role=%s phase=%s ms=%I64u source=%s expected=%s out=%s ok=%d",
            ctx.isHost?"HOST":"JOIN",phase(),mutationMs_,groupSource(target_).c_str(),groupHand(expected_).c_str(),groupHand(out).c_str(),ok?1:0);logLine(line);
        if (!ok) { fail("native_reconcile_failed_nonpending_no_retry");return; }
        reconcilePending_=false;memcpy(expected_,out,sizeof(expected_));observations_=0;first_=0;next_=mutationMs_+1000;
    }
    bool finish(const ScenarioContext& ctx,bool pass) {
        passed_=pass && !failed_;char line[192];
        _snprintf(line,sizeof(line),"SCENARIO ENVGROUP TERMINAL role=%s pass=%d sdkOnly=1 networkAcceptance=0 phases=%u",
            ctx.isHost?"HOST":"JOIN",passed_?1:0,stage_);logLine(line);return true;
    }
};

// A separate SDK pickup probe. All rows below are native readbacks; an order or
// a successful tryAddItem return is never counted as a conserved pickup.
struct GroupPickupInventoryItem { std::string key,detail,hand;u32 handRaw[5],quantity; };
struct GroupPickupActor {
    PickupActor claim;std::vector<GroupPickupInventoryItem> items;u32 targetUnits;
};
struct GroupPickupSnapshot {
    std::vector<GroupContractMember> ground;
    std::vector<engine::NativeEnvironmentGroupRead> roots;
    std::vector<GroupPickupActor> actors;
    double hours;
};
std::string groupPickupKey(const InvItemEntry& item) {
    InvItemEntry identity=item;identity.quantity=0;return groupRecipe(identity);
}
std::string groupPickupDetail(const InvItemEntry& item) {
    std::string out;groupScalar(out,item.equipped);groupScalar(out,item.slot);
    groupScalar(out,item.parentIdx);groupScalar(out,item.section);groupScalar(out,item.gridSection);
    groupScalar(out,item.gridX);groupScalar(out,item.gridY);return out;
}
bool groupPickupItemLess(const GroupPickupInventoryItem& a,const GroupPickupInventoryItem& b) {
    if (a.key!=b.key) return a.key<b.key;
    if (a.detail!=b.detail) return a.detail<b.detail;
    if (a.hand!=b.hand) return a.hand<b.hand;
    return a.quantity<b.quantity;
}
bool groupPickupRootLess(const engine::NativeEnvironmentGroupRead& a,const engine::NativeEnvironmentGroupRead& b) {
    return groupSource(a.source)<groupSource(b.source);
}
std::string groupPickupRootPose(const engine::NativeEnvironmentGroupRead& r) {
    std::string out;groupScalar(out,r.x);groupScalar(out,r.y);groupScalar(out,r.z);
    groupScalar(out,r.rotationW);groupScalar(out,r.rotationX);groupScalar(out,r.rotationY);
    groupScalar(out,r.rotationZ);return out;
}
std::string groupPickupRootState(const engine::NativeEnvironmentGroupRead& r) {
    std::string out=groupPickupRootPose(r);
    groupHex(out,r.insideBuilding,sizeof(r.insideBuilding));
    if (r.hasChild) {
        out+=groupHand(r.child.hand);out+=groupRecipe(r.child.state.item);
        out+=groupPose(r.child.state);out+=groupValues(r.child.state);
        out+=groupHand(r.child.parent);out+=groupHand(r.child.owner);
        out+=groupHand(r.child.persistent);
    }
    return out;
}
bool groupPickupCapture(const ScenarioContext& ctx,const InvItemEntry& target,
        GroupPickupSnapshot& out) {
    out=GroupPickupSnapshot();
    if (!groupCapture(ctx.gw,out.ground) ||
        !engine::captureNativeEnvironmentGroups(ctx.gw,out.roots) || out.roots.empty()) return false;
    std::sort(out.roots.begin(),out.roots.end(),groupPickupRootLess);
    for (unsigned i=0;i<out.roots.size();++i) {
        const engine::NativeEnvironmentGroupRead& root=out.roots[i];
        if (!root.source.complete || root.source.identityGeneration!=engine::groundItemIdentityGeneration() ||
            (i && groupSource(out.roots[i-1].source)==groupSource(root.source)) ||
            !_finite(root.respawnTime) || !_finite(root.x) || !_finite(root.y) || !_finite(root.z) ||
            !_finite(root.rotationW) || !_finite(root.rotationX) || !_finite(root.rotationY) || !_finite(root.rotationZ)) return false;
        if (!root.rotationW && !root.rotationX && !root.rotationY && !root.rotationZ) return false;
        unsigned matches=0;
        for (unsigned j=0;j<out.ground.size();++j) if (out.ground[j].sourceKey==groupSource(root.source)) {
            ++matches;
            if (!root.hasChild || !out.ground[j].known || !groupNativeMatches(out.ground[j]) ||
                memcmp(root.child.hand,out.ground[j].child.hand,sizeof(root.child.hand)) ||
                groupRecipe(root.child.state.item)!=groupRecipe(out.ground[j].child.state.item) ||
                groupPose(root.child.state)!=groupPose(out.ground[j].child.state) ||
                groupValues(root.child.state)!=groupValues(out.ground[j].child.state) ||
                memcmp(root.child.parent,out.ground[j].child.parent,sizeof(root.child.parent)) ||
                memcmp(root.child.owner,out.ground[j].child.owner,sizeof(root.child.owner)) ||
                memcmp(root.child.persistent,out.ground[j].child.persistent,sizeof(root.child.persistent))) return false;
        }
        if (matches!=(root.hasChild?1u:0u)) return false;
    }
    for (unsigned j=0;j<out.ground.size();++j) if (out.ground[j].known) {
        unsigned matches=0;for (unsigned i=0;i<out.roots.size();++i)
            if (out.ground[j].sourceKey==groupSource(out.roots[i].source)) ++matches;
        if (matches!=1) return false;
    }
    std::vector<PickupActor> claims;if (!claimedActors(ctx,claims)) return false;
    for (unsigned i=0;i<claims.size();++i) {
        GroupPickupActor actor;actor.claim=claims[i];actor.targetUnits=0;
        Character* character=engine::resolveCharByHand(claims[i].hand[3],claims[i].hand[4],
            claims[i].hand[0],claims[i].hand[1],claims[i].hand[2]);
        unsigned int checked[5];
        if (!character || !engine::isPlayerSquad(ctx.gw,character) ||
            !engine::readObjectHand(character,checked) || memcmp(checked,claims[i].hand,sizeof(checked)) ||
            !engine::containerInventoryAvailable(claims[i].hand)) return false;
        std::vector<engine::NativeEnvironmentInventoryRow> entries;
        if (!engine::captureEnvironmentPickupInventory(ctx.gw,claims[i].hand,entries) ||
            entries.size()>=INV_SNAPSHOT_ITEMS_MAX ||
            !engine::readEnvironmentPickupUnits(ctx.gw,claims[i].hand,target,&actor.targetUnits)) return false;
        u64 targetSum=0;
        for (unsigned j=0;j<entries.size();++j) {
            const InvItemEntry& e=entries[j].item;
            if (!e.quantity || e.quantity==65535 || !groupToken(e.stringID) ||
                strlen(e.stringID)>=sizeof(e.stringID)-1 ||
                !memchr(e.manufacturer,0,sizeof(e.manufacturer)) ||
                !memchr(e.material,0,sizeof(e.material)) ||
                strlen(e.manufacturer)>=sizeof(e.manufacturer)-1 ||
                strlen(e.material)>=sizeof(e.material)-1) return false;
            if (!entries[j].hand[3] && !entries[j].hand[4]) return false;
            GroupPickupInventoryItem item;item.key=groupPickupKey(e);item.detail=groupPickupDetail(e);
            item.hand=groupHand(entries[j].hand);memcpy(item.handRaw,entries[j].hand,sizeof(item.handRaw));
            item.quantity=e.quantity;
            for (unsigned k=0;k<actor.items.size();++k) if (actor.items[k].hand==item.hand) return false;
            for (unsigned a=0;a<out.actors.size();++a)
                for (unsigned k=0;k<out.actors[a].items.size();++k)
                    if (out.actors[a].items[k].hand==item.hand) return false;
            if (item.key==groupPickupKey(target)) targetSum+=item.quantity;
            actor.items.push_back(item);
        }
        if (targetSum!=actor.targetUnits) return false;
        std::sort(actor.items.begin(),actor.items.end(),groupPickupItemLess);
        out.actors.push_back(actor);
    }
    float hourLength=0;
    return engine::readGameClock(ctx.gw,&out.hours,&hourLength) && _finite(out.hours) &&
        _finite(hourLength) && hourLength>0;
}
bool groupPickupCompare(const GroupPickupSnapshot& before,const GroupPickupSnapshot& after,
        const std::string& source,unsigned recipient,u32 quantity) {
    if (before.ground.size()!=after.ground.size()+1 || before.roots.size()!=after.roots.size() ||
        before.actors.size()!=after.actors.size() || recipient>=before.actors.size()) return false;
    unsigned removed=0;
    for (unsigned i=0;i<before.ground.size();++i) {
        const GroupContractMember& old=before.ground[i];
        if (old.sourceKey==source) { ++removed;continue; }
        bool found=false;
        for (unsigned j=0;j<after.ground.size();++j) if (!memcmp(old.row.hand,after.ground[j].row.hand,sizeof(old.row.hand))) {
            found=old.sourceKey==after.ground[j].sourceKey && old.state==after.ground[j].state &&
                !memcmp(old.raw.rotation,after.ground[j].raw.rotation,sizeof(old.raw.rotation));break;
        }
        if (!found) return false;
    }
    if (removed!=1) return false;
    for (unsigned i=0;i<after.ground.size();++i) if (after.ground[i].sourceKey==source) return false;
    for (unsigned i=0;i<before.roots.size();++i) {
        const engine::NativeEnvironmentGroupRead& a=before.roots[i],&b=after.roots[i];
        if (groupSource(a.source)!=groupSource(b.source)) return false;
        if (groupSource(a.source)==source) {
            if (!a.hasChild || b.hasChild || groupPickupRootPose(a)!=groupPickupRootPose(b) ||
                !(b.respawnTime>after.hours)) return false;
        } else if (a.hasChild!=b.hasChild || a.respawnTime!=b.respawnTime ||
            groupPickupRootState(a)!=groupPickupRootState(b)) return false;
    }
    for (unsigned i=0;i<before.actors.size();++i) {
        const GroupPickupActor& a=before.actors[i],&b=after.actors[i];
        if (!sameActor(a.claim,b.claim) || memcmp(a.claim.hand,b.claim.hand,sizeof(a.claim.hand))) return false;
        const u64 wanted=(u64)a.targetUnits+(i==recipient?quantity:0);
        if (b.targetUnits!=wanted) return false;
    }
    return true;
}
class EnvironmentGroupNativePickupScenario:public TimedScenario {
public:
    EnvironmentGroupNativePickupScenario():TimedScenario("environment_group_native_pickup",1000),
        world_(0),load_(0),generation_(0),recipient_(0),sequence_(0),samples_(0),quantity_(0),first_(0),next_(0),
        pickupMs_(0),postRespawn_(-1),failed_(false),submitted_(false),picked_(false),host_(false),
        nativeSequence_(0),nativeSamples_(0),nativeQuantity_(0),nativeFirst_(0),nativePickupMs_(0),
        nativePostRespawn_(-1),nativeAttempted_(false),nativeOldChildReferencesSource_(false),
        nativeOriginalInActor_(false),nativeOriginalPointer_(0) {
        memset(outHand_,0,sizeof(outHand_));memset(&targetSource_,0,sizeof(targetSource_));
        memset(nativeOutHand_,0,sizeof(nativeOutHand_));
        memset(nativeOriginalHand_,0,sizeof(nativeOriginalHand_));
        memset(&nativeSource_,0,sizeof(nativeSource_));
        memset(&nativeChild_,0,sizeof(nativeChild_));
    }
    virtual bool requiresPairedWorld() const { return true; }
    virtual bool readyToStart(const ScenarioContext& ctx) {
        std::vector<PickupActor> actors;float speed=0;bool paused=true;
        return ctx.gameplayLive && ctx.pairedWorldReady && ctx.worldToken && ctx.loadId &&
            claimedActors(ctx,actors) && engine::readGameSpeed(ctx.gw,&speed,&paused) && !paused && speed>0;
    }
    virtual void onAdmissionFailed(const ScenarioContext&) { passed_=false;logLine("SCENARIO ENVGROUP_PICKUP FAIL reason=paired_native_admission_missing"); }
    virtual void onStart(const ScenarioContext& ctx) {
        host_=ctx.isHost;world_=ctx.worldToken;load_=ctx.loadId;generation_=engine::groundItemIdentityGeneration();
        const char* env=getenv("KENSHICOOP_ENVIRONMENT_ITEMS");const char* trace=getenv("KENSHICOOP_ENV_TRACE_SID");
        if (!env || strcmp(env,"0") || !trace || strcmp(trace,"42309-changes_otto.mod")) { fail("diagnostic_scope");return; }
        // Select a genuinely loaded physical child with exact observed native
        // provenance. The fixed SID is the already proven saved fixture witness.
        InvItemEntry wanted;memset(&wanted,0,sizeof(wanted));
        strncpy(wanted.stringID,"42309-changes_otto.mod",sizeof(wanted.stringID)-1);wanted.itemType=4;
        if (!groupPickupCapture(ctx,wanted,baseline_)) { fail("baseline_full_native_census_or_actor_inventory");return; }
        int selected=-1;
        for (unsigned i=0;i<baseline_.ground.size();++i) {
            const GroupContractMember& m=baseline_.ground[i];
            if (m.known && m.raw.physical && m.raw.identity.item.itemType==4 &&
                !strcmp(m.raw.identity.item.stringID,"42309-changes_otto.mod") &&
                engine::environmentObservedGroupChildSafe(ctx.gw,m.source,m.child.hand)) { selected=(int)i;break; }
        }
        if (selected<0) { fail("genuine_safe_original_group_child_missing");return; }
        source_=groupSource(baseline_.ground[selected].source);target_=baseline_.ground[selected].raw.identity.item;
        memcpy(sourceHand_,baseline_.ground[selected].row.hand,sizeof(sourceHand_));quantity_=target_.quantity;
        if (!quantity_ || !groupPickupCapture(ctx,target_,baseline_)) { fail("baseline_target_inventory_readback");return; }
        bool stillObserved=false;
        for (unsigned i=0;i<baseline_.ground.size();++i) {
            const GroupContractMember& m=baseline_.ground[i];
            if (m.sourceKey==source_ && !memcmp(m.row.hand,sourceHand_,sizeof(sourceHand_)) &&
                groupRecipe(m.raw.identity.item)==groupRecipe(target_)) {
                stillObserved=true;targetSource_=m.source;
            }
        }
        if (!stillObserved) { fail("selected_native_child_changed_during_baseline");return; }
        recipient_=(unsigned)baseline_.actors.size();
        for (unsigned i=0;i<baseline_.actors.size();++i)
            if (baseline_.actors[i].claim.owner==ctx.localId) { recipient_=i;break; }
        if (recipient_>=baseline_.actors.size() || !observe(ctx,baseline_,"baseline")) {
            if (!failed_) fail("local_owned_actor_missing");return;
        }
        next_=GetTickCount64();
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (failed_) return finish(false);
        if (!current(ctx)) { fail("native_world_or_rate_changed");return finish(false); }
        if (ctx.elapsedMs>=45000) { fail("pickup_probe_deadline");return finish(false); }
        const ULONGLONG now=GetTickCount64();if (now<next_) return false;
        if (nativeAttempted_) return nativeProbeTick(ctx);
        if (!submitted_) {
            const GroupPickupActor& actor=baseline_.actors[recipient_];u32 owner=MAX_PLAYERS;unsigned key[5];
            if (!ctx.queryClaimedActor || !ctx.queryClaimedActor(actor.claim.hand,&owner,key) ||
                owner!=ctx.localId || owner!=actor.claim.owner || memcmp(key,actor.claim.key,sizeof(key))) {
                fail("recipient_claim_changed");return finish(false);
            }
            GroupPickupSnapshot pre;
            if (!groupPickupCapture(ctx,target_,pre) || !groupPickupCompareBaseline(pre) ||
                !engine::environmentObservedGroupChildSafe(ctx.gw,targetSource_,sourceHand_)) {
                fail("pre_pickup_world_changed");return finish(false);
            }
            submitted_=engine::requestOriginalEnvironmentGroupPickup(ctx.gw,actor.claim.hand,
                sourceHand_,targetSource_);
            pickupMs_=GetTickCount64();
            if (!submitted_) { fail("public_native_pickup_order_rejected");return finish(false); }
            next_=pickupMs_+1000;return false;
        }
        GroupPickupSnapshot sample;
        if (!groupPickupCapture(ctx,target_,sample)) { fail("native_full_set_capture");return finish(false); }
        if (!picked_ && groupPickupCompareBaseline(sample)) {
            next_=GetTickCount64()+1000;return false; // the native order is still pending
        }
        if (!picked_) {
            const std::vector<GroupPickupInventoryItem>& before=baseline_.actors[recipient_].items;
            const std::vector<GroupPickupInventoryItem>& after=sample.actors[recipient_].items;
            unsigned added=0;
            for (unsigned i=0;i<after.size();++i) {
                bool old=false;
                for (unsigned j=0;j<before.size();++j)
                    if (after[i].hand==before[j].hand) { old=true;break; }
                if (!old) {
                    ++added;
                    if (after[i].key!=groupPickupKey(target_) || after[i].quantity!=quantity_)
                        { fail("native_pickup_output_identity");return finish(false); }
                    memcpy(outHand_,after[i].handRaw,sizeof(outHand_));
                }
            }
            if (added!=1) { fail("native_pickup_output_count");return finish(false); }
        }
        if (!groupPickupCompare(baseline_,sample,source_,recipient_,quantity_) ||
            !inventoryConserved(sample)) { fail("native_full_set_or_inventory_conservation");return finish(false); }
        if (!picked_) {
            const GroupPickupActor& actor=baseline_.actors[recipient_];
            char line[1024];_snprintf(line,sizeof(line),
                "SCENARIO ENVGROUP_PICKUP PICKUP role=%s ms=%I64u source=%s hand=%s actor=%s before=%u out=%s ok=1",
                role(ctx),pickupMs_,source_.c_str(),groupHand(sourceHand_).c_str(),
                groupHand(actor.claim.hand).c_str(),actor.targetUnits,groupHand(outHand_).c_str());logLine(line);
            picked_=true;
        }
        bool pickedItemObserved=false;
        for (unsigned i=0;i<sample.actors[recipient_].items.size();++i)
            if (sample.actors[recipient_].items[i].hand==groupHand(outHand_) &&
                sample.actors[recipient_].items[i].key==groupPickupKey(target_)) pickedItemObserved=true;
        if (!pickedItemObserved) { fail("native_pickup_output_missing_from_owned_inventory");return finish(false); }
        bool foundRoot=false;
        for (unsigned i=0;i<sample.roots.size();++i) if (groupSource(sample.roots[i].source)==source_) {
            foundRoot=true;
            if (postRespawn_<0) postRespawn_=sample.roots[i].respawnTime;
            else if (postRespawn_!=sample.roots[i].respawnTime) { fail("native_respawn_clock_drift");return finish(false); }
        }
        if (!foundRoot) { fail("native_root_missing");return finish(false); }
        if (!observe(ctx,sample,"after")) return finish(false);
        ++samples_;if (samples_==1) first_=GetTickCount64();
        next_=GetTickCount64()+1000;
        if (samples_>=8 && GetTickCount64()-first_>=6000 && GetTickCount64()-pickupMs_>=6000) {
            if (!beginNativeProbe(ctx,sample)) return finish(false);
        }
        return false;
    }
private:
    u64 world_;u32 load_;unsigned generation_,recipient_,sequence_,samples_,quantity_;
    ULONGLONG first_,next_,pickupMs_;float postRespawn_;bool failed_,submitted_,picked_,host_;
    unsigned int sourceHand_[5],outHand_[5];std::string source_;InvItemEntry target_;
    engine::NativeEnvironmentGroupSource targetSource_;
    GroupPickupSnapshot baseline_;
    unsigned nativeSequence_,nativeSamples_;u32 nativeQuantity_;
    ULONGLONG nativeFirst_,nativePickupMs_;float nativePostRespawn_;
    bool nativeAttempted_,nativeOldChildReferencesSource_,nativeOriginalInActor_;
    const void* nativeOriginalPointer_;
    unsigned int nativeOutHand_[5],nativeOriginalHand_[5];
    std::string nativeSourceKey_;InvItemEntry nativeTarget_;
    engine::NativeEnvironmentGroupSource nativeSource_;
    engine::NativeEnvironmentGroupChildState nativeChild_;
    GroupPickupSnapshot nativeBaseline_;
    const char* role(const ScenarioContext& ctx) const { return ctx.isHost?"HOST":"JOIN"; }
    void fail(const char* reason) { failed_=true;passed_=false;char line[256];_snprintf(line,sizeof(line),"SCENARIO ENVGROUP_PICKUP FAIL reason=%s",reason);logLine(line); }
    bool beginNativeProbe(const ScenarioContext& ctx,const GroupPickupSnapshot& settled) {
        int selected=-1;
        unsigned safeCandidates=0;
        for (unsigned i=0;i<settled.ground.size();++i) {
            const GroupContractMember& m=settled.ground[i];
            if (m.sourceKey!=source_ && m.known && m.raw.physical &&
                m.raw.identity.item.itemType==4 &&
                !strcmp(m.source.sourceName,targetSource_.sourceName) &&
                engine::environmentObservedGroupChildSafe(ctx.gw,m.source,m.child.hand)) {
                ++safeCandidates;
                const std::string recipe=groupPickupKey(m.raw.identity.item);
                bool alreadyHeld=false;
                for (unsigned a=0;a<settled.actors.size();++a)
                    for (unsigned j=0;j<settled.actors[a].items.size();++j)
                        if (settled.actors[a].items[j].key==recipe) alreadyHeld=true;
                if (alreadyHeld) continue; // a native stack merge cannot prove exact output
                selected=(int)i;break;
            }
        }
        if (selected<0) {
            fail(safeCandidates?"second_original_recipe_already_held":"second_exact_original_group_child_missing");
            return false;
        }
        const GroupContractMember& chosen=settled.ground[selected];
        nativeSourceKey_=chosen.sourceKey;nativeSource_=chosen.source;
        nativeTarget_=chosen.raw.identity.item;nativeQuantity_=nativeTarget_.quantity;
        nativeChild_=chosen.child;
        if (!nativeQuantity_ || !groupPickupCapture(ctx,nativeTarget_,nativeBaseline_) ||
            nativeBaseline_.ground.size()!=settled.ground.size() ||
            nativeBaseline_.roots.size()!=settled.roots.size() ||
            nativeBaseline_.actors.size()!=settled.actors.size()) {
            fail("second_native_baseline_incomplete");return false;
        }
        for (unsigned i=0;i<settled.ground.size();++i)
            if (memcmp(settled.ground[i].row.hand,nativeBaseline_.ground[i].row.hand,20) ||
                settled.ground[i].state!=nativeBaseline_.ground[i].state) {
                fail("second_native_baseline_world_changed");return false;
            }
        for (unsigned i=0;i<settled.roots.size();++i)
            if (groupSource(settled.roots[i].source)!=groupSource(nativeBaseline_.roots[i].source) ||
                settled.roots[i].respawnTime!=nativeBaseline_.roots[i].respawnTime ||
                groupPickupRootState(settled.roots[i])!=groupPickupRootState(nativeBaseline_.roots[i])) {
                fail("second_native_baseline_root_changed");return false;
            }
        for (unsigned i=0;i<settled.actors.size();++i) {
            const GroupPickupActor& a=settled.actors[i],&b=nativeBaseline_.actors[i];
            if (!sameActor(a.claim,b.claim) || memcmp(a.claim.hand,b.claim.hand,20) ||
                a.items.size()!=b.items.size()) {
                fail("second_native_baseline_actor_changed");return false;
            }
            for (unsigned j=0;j<a.items.size();++j)
                if (a.items[j].hand!=b.items[j].hand || a.items[j].key!=b.items[j].key ||
                    a.items[j].detail!=b.items[j].detail || a.items[j].quantity!=b.items[j].quantity) {
                    fail("second_native_baseline_inventory_changed");return false;
                }
        }
        bool selectedStill=false;
        for (unsigned i=0;i<nativeBaseline_.ground.size();++i)
            if (nativeBaseline_.ground[i].sourceKey==nativeSourceKey_ &&
                !memcmp(nativeBaseline_.ground[i].child.hand,nativeChild_.hand,20) &&
                groupRecipe(nativeBaseline_.ground[i].raw.identity.item)==groupRecipe(nativeTarget_))
                selectedStill=true;
        if (!selectedStill) { fail("second_native_child_changed_before_attempt");return false; }
        if (recipient_>=nativeBaseline_.actors.size()) {
            fail("second_recipient_missing_from_baseline");return false;
        }
        const GroupPickupActor& actor=nativeBaseline_.actors[recipient_];
        u32 owner=MAX_PLAYERS;unsigned key[5];
        if (!ctx.queryClaimedActor || !ctx.queryClaimedActor(actor.claim.hand,&owner,key) ||
            owner!=ctx.localId || owner!=actor.claim.owner ||
            memcmp(key,actor.claim.key,sizeof(key))) {
            fail("second_recipient_claim_changed");return false;
        }
        if (!observe(ctx,nativeBaseline_,"baseline",true)) return false;
        engine::OriginalGroupTryAddObservation after;
        const bool attempted=engine::probeOriginalEnvironmentGroupTryAdd(
            ctx.gw,actor.claim.hand,nativeSource_,nativeChild_,&after);
        nativePickupMs_=GetTickCount64();
        char line[1024];_snprintf(line,sizeof(line),
            "SCENARIO ENVGROUP_NATIVE_TRYADD ATTEMPT role=%s ms=%I64u source=%s hand=%s actor=%s before=%u qty=%u called=%d fault=%d nativeReturn=%d sourceReadable=%d occupied=%d respawn=%.9g actorUnitsReadable=%d actorUnits=%u originalInActor=%d originalHand=%s oldChildResolves=%d sourceReferenceReadable=%d oldChildReferencesSource=%d targetReadSafe=%d targetMutationSafe=%d",
            role(ctx),nativePickupMs_,nativeSourceKey_.c_str(),groupHand(nativeChild_.hand).c_str(),
            groupHand(actor.claim.hand).c_str(),actor.targetUnits,nativeQuantity_,attempted?1:0,
            after.fault?1:0,after.nativeReturned?1:0,after.sourceReadable?1:0,after.sourceOccupied?1:0,
            after.sourceRespawnTime,after.actorUnitsReadable?1:0,after.actorUnits,
            after.originalItemInActorInventory?1:0,groupHand(after.originalItemAfterHand).c_str(),
            after.oldChildResolves?1:0,after.sourceReferenceReadable?1:0,
            after.oldChildReferencesSource?1:0,
            after.oldChildReadSafe?1:0,after.oldChildMutationSafe?1:0);
        logLine(line);
        if (after.fault) { fail("native_try_add_fault");return false; }
        if (!attempted) { fail("native_try_add_preflight_refused");return false; }
        if (!after.nativeReturned) { fail("native_try_add_refused");return false; }
        if (!after.originalItemInActorInventory || !after.sourceReferenceReadable ||
            after.oldChildReferencesSource) {
            fail("unsupported_native_transition_original_or_source_reference");return false;
        }
        nativeOriginalInActor_=after.originalItemInActorInventory;
        nativeOriginalPointer_=after.originalItem;
        memcpy(nativeOriginalHand_,after.originalItemAfterHand,sizeof(nativeOriginalHand_));
        nativeOldChildReferencesSource_=after.oldChildReferencesSource;
        nativeAttempted_=true;
        next_=nativePickupMs_+1000;
        return true;
    }
    bool nativeProbeTick(const ScenarioContext& ctx) {
        GroupPickupSnapshot sample;
        if (!groupPickupCapture(ctx,nativeTarget_,sample)) {
            fail("unsupported_native_transition_incomplete_census");return finish(false);
        }
        if (recipient_>=sample.actors.size() || recipient_>=nativeBaseline_.actors.size()) {
            fail("unsupported_native_transition_recipient_missing");return finish(false);
        }
        if (!observe(ctx,sample,"after",true)) return finish(false);
        bool currentReference=false;
        if (!engine::readOriginalEnvironmentGroupItemSourceReference(ctx.gw,
                nativeBaseline_.actors[recipient_].claim.hand,nativeOriginalHand_,
                nativeSource_,nativeTarget_,nativeOriginalPointer_,&currentReference)) {
            fail("unsupported_native_transition_source_reference_unreadable");return finish(false);
        }
        if (currentReference) {
            fail("unsupported_native_transition_source_reference_retained");return finish(false);
        }
        bool sourceGround=false,sourceRoot=false,sourceOccupied=false;
        for (unsigned i=0;i<sample.ground.size();++i)
            if (sample.ground[i].sourceKey==nativeSourceKey_) sourceGround=true;
        for (unsigned i=0;i<sample.roots.size();++i)
            if (groupSource(sample.roots[i].source)==nativeSourceKey_) {
                sourceRoot=true;sourceOccupied=sample.roots[i].hasChild;
                if (nativePostRespawn_<0) nativePostRespawn_=sample.roots[i].respawnTime;
                else if (nativePostRespawn_!=sample.roots[i].respawnTime) {
                    fail("unsupported_native_transition_respawn_drift");return finish(false);
                }
            }
        if (!sourceRoot || sourceGround || sourceOccupied || nativeOldChildReferencesSource_) {
            fail("unsupported_native_transition_source_retained");return finish(false);
        }
        if (!nativeOriginalInActor_) {
            fail("unsupported_native_transition_original_item_not_in_actor");return finish(false);
        }
        const std::vector<GroupPickupInventoryItem>& before=nativeBaseline_.actors[recipient_].items;
        const std::vector<GroupPickupInventoryItem>& after=sample.actors[recipient_].items;
        unsigned added=0;
        for (unsigned i=0;i<after.size();++i) {
            bool old=false;
            for (unsigned j=0;j<before.size();++j)
                if (after[i].hand==before[j].hand) { old=true;break; }
            if (!old) {
                ++added;
                if (after[i].key!=groupPickupKey(nativeTarget_) ||
                    after[i].quantity!=nativeQuantity_) {
                    fail("unsupported_native_transition_output_identity");return finish(false);
                }
                memcpy(nativeOutHand_,after[i].handRaw,sizeof(nativeOutHand_));
            }
        }
        if (added!=1) { fail("unsupported_native_transition_output_count");return finish(false); }
        if (memcmp(nativeOutHand_,nativeOriginalHand_,sizeof(nativeOutHand_))) {
            fail("unsupported_native_transition_original_item_identity");return finish(false);
        }
        if (!groupPickupCompare(nativeBaseline_,sample,nativeSourceKey_,recipient_,nativeQuantity_) ||
            !inventoryConserved(sample,true)) {
            fail("unsupported_native_transition_full_conservation");return finish(false);
        }
        ++nativeSamples_;if (nativeSamples_==1) nativeFirst_=GetTickCount64();
        next_=GetTickCount64()+1000;
        return nativeSamples_>=8 && GetTickCount64()-nativeFirst_>=6000 &&
            GetTickCount64()-nativePickupMs_>=6000 ? finish(true):false;
    }
    bool current(const ScenarioContext& ctx) const {
        float speed=0;bool paused=true;
        return ctx.gameplayLive && ctx.pairedWorldReady && ctx.worldToken==world_ && ctx.loadId==load_ &&
            engine::groundItemIdentityGeneration()==generation_ &&
            engine::readGameSpeed(ctx.gw,&speed,&paused) && !paused && speed>0;
    }
    bool groupPickupCompareBaseline(const GroupPickupSnapshot& sample) const {
        if (sample.ground.size()!=baseline_.ground.size() || sample.roots.size()!=baseline_.roots.size() ||
            sample.actors.size()!=baseline_.actors.size()) return false;
        for (unsigned i=0;i<sample.ground.size();++i)
            if (memcmp(sample.ground[i].row.hand,baseline_.ground[i].row.hand,sizeof(sourceHand_)) ||
                sample.ground[i].state!=baseline_.ground[i].state) return false;
        for (unsigned i=0;i<sample.roots.size();++i)
            if (groupSource(sample.roots[i].source)!=groupSource(baseline_.roots[i].source) ||
                sample.roots[i].respawnTime!=baseline_.roots[i].respawnTime ||
                groupPickupRootState(sample.roots[i])!=groupPickupRootState(baseline_.roots[i])) return false;
        for (unsigned i=0;i<sample.actors.size();++i) {
            const GroupPickupActor& a=sample.actors[i],&b=baseline_.actors[i];
            if (!sameActor(a.claim,b.claim) || memcmp(a.claim.hand,b.claim.hand,sizeof(a.claim.hand)) ||
                a.targetUnits!=b.targetUnits || a.items.size()!=b.items.size()) return false;
            for (unsigned j=0;j<a.items.size();++j)
                if (a.items[j].key!=b.items[j].key || a.items[j].detail!=b.items[j].detail ||
                    a.items[j].hand!=b.items[j].hand ||
                    a.items[j].quantity!=b.items[j].quantity) return false;
        }
        return true;
    }
    bool inventoryConserved(const GroupPickupSnapshot& sample,bool native=false) const {
        const GroupPickupSnapshot& source=native?nativeBaseline_:baseline_;
        const InvItemEntry& target=native?nativeTarget_:target_;
        const unsigned int* output=native?nativeOutHand_:outHand_;
        const u32 quantity=native?nativeQuantity_:quantity_;
        const std::string key=groupPickupKey(target);
        for (unsigned i=0;i<sample.actors.size();++i) {
            const std::vector<GroupPickupInventoryItem>& before=source.actors[i].items;
            const std::vector<GroupPickupInventoryItem>& after=sample.actors[i].items;
            if (after.size()!=before.size()+(i==recipient_?1u:0u)) return false;
            for (unsigned j=0;j<before.size();++j) {
                bool found=false;
                for (unsigned k=0;k<after.size();++k) if (before[j].hand==after[k].hand) {
                    found=before[j].key==after[k].key && before[j].detail==after[k].detail &&
                        before[j].quantity==after[k].quantity;break;
                }
                if (!found) return false;
            }
            unsigned added=0;
            for (unsigned j=0;j<after.size();++j) {
                bool old=false;for (unsigned k=0;k<before.size();++k)
                    if (after[j].hand==before[k].hand) old=true;
                if (!old) {
                    ++added;
                    if (i!=recipient_ || after[j].hand!=groupHand(output) ||
                        after[j].key!=key || after[j].quantity!=quantity) return false;
                }
            }
            if (added!=(i==recipient_?1u:0u)) return false;
        }
        return true;
    }
    bool observe(const ScenarioContext& ctx,const GroupPickupSnapshot& s,const char* phase,bool native=false) {
        if (!current(ctx)) { fail("observation_world_changed");return false; }
        char line[8192];const ULONGLONG ms=GetTickCount64();
        unsigned& sequence=native?nativeSequence_:sequence_;++sequence;
        const char* prefix=native?"SCENARIO ENVGROUP_NATIVE_TRYADD":"SCENARIO ENVGROUP_PICKUP";
        const std::string& source=native?nativeSourceKey_:source_;
        const InvItemEntry& target=native?nativeTarget_:target_;
        const unsigned int* sourceHand=native?nativeChild_.hand:sourceHand_;
        const u32 quantity=native?nativeQuantity_:quantity_;
        const std::string targetKey=groupPickupKey(target);
        int n=_snprintf(line,sizeof(line),
            "%s BEGIN role=%s seq=%u phase=%s ms=%I64u world=%I64u load=%u gen=%u clock=%.9g ground=%u roots=%u actors=%u target=%s hand=%s item=%s qty=%u recipient=%s complete=1 paired=1 live=1 paused=0",
            prefix,role(ctx),sequence,phase,ms,world_,load_,generation_,s.hours,(unsigned)s.ground.size(),
            (unsigned)s.roots.size(),(unsigned)s.actors.size(),source.c_str(),groupHand(sourceHand).c_str(),
            targetKey.c_str(),quantity,groupHand(s.actors[recipient_].claim.hand).c_str());
        if (n<0 || n>=(int)sizeof(line)) { fail("evidence_truncated");return false; }logLine(line);
        std::string digest;
        for (unsigned i=0;i<s.ground.size();++i) {
            const GroupContractMember& m=s.ground[i];
            n=_snprintf(line,sizeof(line),"idx=%u hand=%s source=%s state=%s item=%s qty=%u physical=%d parent=%s owner=%s persistent=%s",
                i+1,groupHand(m.row.hand).c_str(),m.sourceKey.c_str(),m.state.c_str(),
                groupPickupKey(m.raw.identity.item).c_str(),(unsigned)m.raw.identity.item.quantity,
                m.raw.physical?1:0,groupHand(m.raw.identity.insideBuilding).c_str(),
                groupHand(m.raw.identity.properOwner).c_str(),groupHand(m.raw.persistentOwner).c_str());
            if (n<0 || n>=(int)sizeof(line)) { fail("evidence_truncated");return false; }
            digest+=line;digest+='|';logRecord(ctx,"GROUND",line,native);
        }
        for (unsigned i=0;i<s.roots.size();++i) {
            const engine::NativeEnvironmentGroupRead& r=s.roots[i];
            n=_snprintf(line,sizeof(line),"idx=%u source=%s present=%d hand=%s rootPose=%s respawn=%.9g recipe=%s pose=%s values=%s parent=%s owner=%s persistent=%s",
                i+1,groupSource(r.source).c_str(),r.hasChild?1:0,groupHand(r.child.hand).c_str(),
                groupPickupRootPose(r).c_str(),r.respawnTime,r.hasChild?groupRecipe(r.child.state.item).c_str():"-",
                r.hasChild?groupPose(r.child.state).c_str():"-",r.hasChild?groupValues(r.child.state).c_str():"-",
                groupHand(r.child.parent).c_str(),groupHand(r.child.owner).c_str(),groupHand(r.child.persistent).c_str());
            if (n<0 || n>=(int)sizeof(line)) { fail("evidence_truncated");return false; }
            digest+=line;digest+='|';logRecord(ctx,"ROOT",line,native);
        }
        unsigned items=0;
        for (unsigned i=0;i<s.actors.size();++i) {
            const GroupPickupActor& a=s.actors[i];
            n=_snprintf(line,sizeof(line),"idx=%u owner=%u key=%s hand=%s targetUnits=%u count=%u",
                i+1,a.claim.owner,groupHand(a.claim.key).c_str(),groupHand(a.claim.hand).c_str(),
                a.targetUnits,(unsigned)a.items.size());
            if (n<0 || n>=(int)sizeof(line)) { fail("evidence_truncated");return false; }
            digest+=line;digest+='|';logRecord(ctx,"ACTOR",line,native);
            for (unsigned j=0;j<a.items.size();++j) {
                const GroupPickupInventoryItem& item=a.items[j];
                n=_snprintf(line,sizeof(line),"actor=%u idx=%u hand=%s item=%s qty=%u detail=%s",
                    i+1,j+1,item.hand.c_str(),item.key.c_str(),item.quantity,item.detail.c_str());
                if (n<0 || n>=(int)sizeof(line)) { fail("evidence_truncated");return false; }
                digest+=line;digest+='|';logRecord(ctx,"ITEM",line,native);++items;
            }
        }
        n=_snprintf(line,sizeof(line),"%s END role=%s seq=%u ground=%u roots=%u actors=%u items=%u digest=%08x complete=1",
            prefix,role(ctx),sequence,(unsigned)s.ground.size(),(unsigned)s.roots.size(),(unsigned)s.actors.size(),items,groupDigest(digest));
        if (n<0 || n>=(int)sizeof(line)) { fail("evidence_truncated");return false; }
        logLine(line);return true;
    }
    void logRecord(const ScenarioContext& ctx,const char* kind,const char* payload,bool native=false) {
        char line[8192];const int n=_snprintf(line,sizeof(line),"%s %s role=%s seq=%u %s",
            native?"SCENARIO ENVGROUP_NATIVE_TRYADD":"SCENARIO ENVGROUP_PICKUP",
            kind,role(ctx),native?nativeSequence_:sequence_,payload);
        if (n<0 || n>=(int)sizeof(line)) { fail("evidence_truncated");return; }
        logLine(line);
    }
    bool finish(bool success) {
        passed_=success && !failed_;char line[256];
        _snprintf(line,sizeof(line),"SCENARIO ENVGROUP_PICKUP TERMINAL role=%s pass=%d sdkOnly=1 networkAcceptance=0 samples=%u",
            host_?"HOST":"JOIN",passed_?1:0,samples_);
        logLine(line);return true;
    }
};
// A distinct read-only gate: managed catalogue agreement cannot certify every
// native physical prop. Scope is the reported native table fixture's exact
// parent building, all floors, not the actor's room or a nearby merchant.
std::string roomAnchor(const EnvironmentAnchor& a) {
    std::string out;groupScalar(out,a.present);groupScalar(out,a.type);
    groupText(out,a.instance);groupText(out,a.sid);groupScalar(out,a.actorOwner);
    groupHex(out,a.actorKey,sizeof(a.actorKey));
    groupScalar(out,a.x);groupScalar(out,a.y);groupScalar(out,a.z);return out;
}
// Resolve a real streamed-city furnishing and its persistent merchant room.
bool squinFixtureCandidate(const ScenarioContext& ctx,const unsigned int furnishing[5],
        unsigned int room[5],EnvironmentAnchor* anchor,EnvironmentAnchor* target) {
    __try {
        RootObject* root=engine::resolveObjectByHand(furnishing);unsigned int actual[5];
        if (!root || root->getDataType()!=BUILDING || !engine::readObjectHand(root,actual) ||
            memcmp(actual,furnishing,sizeof(actual))) return false;
        Building* building=static_cast<Building*>(root);
        if (building->imADoor || !building->isAnInteriorObject) return false;
        const hand& inside=root->isIndoors();unsigned int raw[5];
        rawNativeHand(inside,room);rawNativeHand(root->isInsideBuilding,raw);
        if (inside.isNull() || room[0]!=(unsigned)BUILDING || memcmp(raw,room,sizeof(raw))) return false;
        bool nullLink=false;
        if (!readProtectedLink(ctx,inside,room,true,&nullLink,anchor) || nullLink ||
            !anchor->instance[0] || !anchor->sid[0]) return false;
        RootObject* parent=engine::resolveObjectByHand(room);i32 x=0,z=0;
        if (!parent || !engine::proceduralRegionAtObject(parent,&x,&z) || x!=18 || z!=35) return false;
        engine::EnvironmentRoomFixtureRead fixture={};
        if (!engine::readEnvironmentMerchantRoomFixture(ctx.gw,*anchor,&fixture) ||
            memcmp(room,fixture.room,sizeof(fixture.room)) || !fixture.interiorPresent ||
            !fixture.entitiesLoaded || fixture.entitiesToLoad) return false;
        const hand native(furnishing[3],furnishing[4],(itemType)furnishing[0],furnishing[1],furnishing[2]);
        return readProtectedLink(ctx,native,furnishing,true,&nullLink,target) && !nullLink &&
            target->instance[0] && target->sid[0];
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool squinNativeAnchor(const ScenarioContext& ctx,unsigned int room[5],EnvironmentAnchor* anchor,
        EnvironmentAnchor* target,i32* x,i32* z,const char** reason,unsigned int furnishing[5]) {
    const unsigned generation=engine::groundItemIdentityGeneration(),capacity=4096;
    static unsigned int before[capacity][5],after[capacity][5];
    bool complete=false;
    *reason="squin_complete_current_native_building_registry_required";
    const unsigned count=engine::listLoadedObjectHands(ctx.gw,(unsigned)BUILDING,
        -62176.2f,368.1f,16461.9f,2000.0f,before,capacity,&complete);
    if (!complete || count>=capacity) return false;
    std::string chosen;unsigned matches=0;
    for (unsigned i=0;i<count;++i) {
        unsigned int candidateRoom[5];EnvironmentAnchor candidateAnchor,candidateTarget;
        if (!squinFixtureCandidate(ctx,before[i],candidateRoom,&candidateAnchor,&candidateTarget)) continue;
        const std::string key=roomAnchor(candidateAnchor)+roomAnchor(candidateTarget);
        if (chosen.empty() || key<chosen) {
            chosen=key;matches=1;memcpy(room,candidateRoom,20);*anchor=candidateAnchor;*target=candidateTarget;
            memcpy(furnishing,before[i],20);
        } else if (key==chosen) ++matches;
    }
    *reason="squin_unique_stable_native_merchant_room_and_interior_furnishing_required";
    if (chosen.empty() || matches!=1) return false;
    const unsigned closing=engine::listLoadedObjectHands(ctx.gw,(unsigned)BUILDING,
        -62176.2f,368.1f,16461.9f,2000.0f,after,capacity,&complete);
    *reason="squin_native_building_registry_or_generation_changed";
    if (!complete || closing!=count || memcmp(before,after,count*sizeof(before[0])) ||
        generation!=engine::groundItemIdentityGeneration()) return false;
    *x=18;*z=35;return true;
}
bool roomNativeAnchor(const ScenarioContext& ctx,unsigned int room[5],
        EnvironmentAnchor* anchor,EnvironmentAnchor* target,i32* x,i32* z,const char** reason,
        unsigned int tableHand[5]) {
    // Original manual HOST/JOIN fixture logs identify this actual Hub-bar table.
    // It is observed, never fabricated; a missing/moved/rebound table fails
    // rather than selecting a different room, merchant, save or nearby prop.
    unsigned int table[5];RootObject* fixtureRoot=0;float fixturePosition[3];
    if (!readReportedEnvironmentTable(ctx.gw,table,&fixtureRoot,fixturePosition,reason)) return false;
    const unsigned generation=engine::groundItemIdentityGeneration();
    __try {
        *reason="reported_bar_exact_native_table_fixture_missing";
        RootObject* root=engine::resolveObjectByHand(table);unsigned int checked[5];
        if (!root || root!=fixtureRoot || root->getDataType()!=BUILDING || !engine::readObjectHand(root,checked) ||
            memcmp(table,checked,sizeof(checked))) return false;
        Building* building=static_cast<Building*>(root);
        GameData* data=root->getGameData();const Ogre::Vector3 position=root->getPosition();
        *reason="reported_bar_native_table_identity_or_reported_position_mismatch";
        if (!data || strcmp(data->stringID.c_str(),"3472-otto.mod") || building->imADoor ||
            !building->isAnInteriorObject || !_finite(position.x) || !_finite(position.y) || !_finite(position.z) ||
            fabs(position.x+51177.2f)>0.2f || fabs(position.z-2624.7f)>0.2f ||
            fabs(position.y-1581.0f)>50.0f) return false;
        bool nullLink=true;
        const hand nativeTable(table[3],table[4],(itemType)table[0],table[1],table[2]);
        if (!readProtectedLink(ctx,nativeTable,table,true,&nullLink,target) || nullLink) return false;
        *reason="reported_bar_table_exact_native_parent_missing_or_ambiguous";
        const hand& inside=root->isIndoors();rawNativeHand(inside,room);
        unsigned int rawParent[5];rawNativeHand(root->isInsideBuilding,rawParent);
        if (inside.isNull() || room[0]!=(unsigned)BUILDING || !memcmp(room,table,sizeof(table)) ||
            memcmp(room,rawParent,sizeof(rawParent)) ||
            !readProtectedLink(ctx,inside,room,true,&nullLink,anchor) || nullLink) return false;
        engine::EnvironmentRoomFixtureRead fixture;
        *reason="reported_bar_exact_nonplayer_native_trader_home_required";
        if (!engine::readEnvironmentMerchantRoomFixture(ctx.gw,*anchor,&fixture) ||
            memcmp(room,fixture.room,sizeof(fixture.room))) return false;
        *reason="reported_bar_native_interior_shell_not_loaded";
        if (!fixture.interiorPresent || !fixture.entitiesLoaded || fixture.entitiesToLoad!=0) return false;
        *reason="reported_bar_native_region_or_generation_changed";
        RootObject* parent=engine::resolveObjectByHand(room);
        const bool regionReady=parent && engine::proceduralRegionAtObject(parent,x,z);
        const bool tableUnchanged=engine::resolveObjectByHand(table)==root;
        const unsigned closingGeneration=engine::groundItemIdentityGeneration();
        if (!regionReady || !tableUnchanged || generation!=closingGeneration) {
            i32 tableX=-1,tableZ=-1;
            const bool tableRegionReady=engine::proceduralRegionAtObject(root,&tableX,&tableZ);
            char line[512];
            _snprintf(line,sizeof(line),"SCENARIO ENVROOM REGION-FAIL parentPresent=%d parentType=%d parentZone=%p tableZone=%p parentReady=%d tableReady=%d tableRegion=%d,%d tableUnchanged=%d generation=%u/%u admission=unchanged",
                parent?1:0,parent?(int)parent->getDataType():-1,
                parent?parent->getZoneMapLocation():0,root->getZoneMapLocation(),
                regionReady?1:0,tableRegionReady?1:0,(int)tableX,(int)tableZ,
                tableUnchanged?1:0,generation,closingGeneration);
            logLine(line);return false;
        }
        if (tableHand) memcpy(tableHand,table,20);
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        *reason="reported_bar_native_table_or_parent_read_fault";return false;
    }
}
bool roomActorFloor(const unsigned int actor[5],int* floor) {
    __try {
        RootObject* root=engine::resolveObjectByHand(actor);unsigned int checked[5];
        if (!root || root->getDataType()!=CHARACTER || !engine::readObjectHand(root,checked) ||
            memcmp(actor,checked,sizeof(checked))) return false;
        *floor=root->getFloor();
        return root->getFloor()==*floor && engine::resolveObjectByHand(actor)==root;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void roomRotationState(std::string& out,const float raw[4]) {
    const Ogre::Quaternion rotation=groupNativeRotation(raw);
    // Numeric equality already equates signed zero; cross-peer hex must too.
    groupScalar(out,rotation.w==0?0.0f:rotation.w);groupScalar(out,rotation.x==0?0.0f:rotation.x);
    groupScalar(out,rotation.y==0?0.0f:rotation.y);groupScalar(out,rotation.z==0?0.0f:rotation.z);
}
std::string roomItemState(const ProtectedGroundItem& p) {
    const RawEnvironmentMember& r=p.raw;const engine::GroundItemIdentityRow& id=r.identity;
    std::string out=groupRecipe(id.item);
    groupScalar(out,p.row.x);groupScalar(out,p.row.y);groupScalar(out,p.row.z);
    roomRotationState(out,r.rotation);groupScalar(out,p.row.floor);groupScalar(out,r.flags);
    groupScalar(out,id.condition);groupScalar(out,id.charges);groupScalar(out,id.fullCharge);
    const unsigned ground=p.row.nativeOnGround?1:0,group=r.group?1:0;
    groupScalar(out,ground);groupScalar(out,group);
    for (unsigned i=0;i<4;++i) out+=roomAnchor(p.links[i]);
    // Local serialization inputs stay in the exact second-census closure.
    // They are not shared game state: protected loaded bindings deliberately
    // preserve each peer's original source UID.
    return out;
}
std::string roomGroupSource(const engine::NativeEnvironmentGroupSource& s) {
    std::string out;groupText(out,s.sourceName);groupText(out,s.instanceID);groupText(out,s.groupSID);
    groupHex(out,&s.placement,sizeof(s.placement));return out;
}
std::string roomGroupState(const engine::NativeEnvironmentGroupRead& r) {
    std::string out;groupScalar(out,r.x);groupScalar(out,r.y);groupScalar(out,r.z);
    const float raw[4]={r.rotationW,r.rotationX,r.rotationY,r.rotationZ};
    roomRotationState(out,raw);
    groupScalar(out,r.respawnTime);const unsigned occupied=r.hasChild?1:0;groupScalar(out,occupied);return out;
}
struct RoomPhysicalRow { ProtectedGroundItem native;std::string state,provenance; };
struct RoomPhysicalSnapshot {
    std::vector<RoomPhysicalRow> items;
    std::vector<engine::NativeEnvironmentGroupRead> groups;
    std::vector<ProtectedGroundItem> all;
    engine::GroundItemCensusStatus census;engine::GlobalWorldItemCensusStatus global;
    unsigned unknown,zoneOnly,globalOnly,both;
    RoomPhysicalSnapshot():unknown(0),zoneOnly(0),globalOnly(0),both(0) {
        memset(&census,0,sizeof(census));memset(&global,0,sizeof(global));
    }
};
bool roomPhysicalCapture(const ScenarioContext& ctx,const unsigned int room[5],
        RoomPhysicalSnapshot& out,const char** reason) {
    static engine::GroundItemRow zone[ENVIRONMENT_ITEMS_MAX],global[ENVIRONMENT_ITEMS_MAX],rows[ENVIRONMENT_ITEMS_MAX];
    static unsigned char coverage[ENVIRONMENT_ITEMS_MAX];out=RoomPhysicalSnapshot();
    const unsigned generation=engine::groundItemIdentityGeneration();
    const unsigned nz=engine::captureLoadedEnvironmentItemCandidates(ctx.gw,zone,ENVIRONMENT_ITEMS_MAX,&out.census);
    *reason="complete_loaded_native_candidate_census_required";
    if (!out.census.complete || out.census.overflow || out.census.unresolved || out.census.loadingZones ||
        out.census.noContentZones || out.census.unavailable || out.census.fault ||
        out.census.written!=nz || nz>=ENVIRONMENT_ITEMS_MAX) return false;
    const unsigned ng=engine::captureGlobalEnvironmentItemCandidates(ctx.gw,global,ENVIRONMENT_ITEMS_MAX,&out.global);
    const engine::GlobalWorldItemCensusStatus& g=out.global;
    char diagnostic[2048];_snprintf(diagnostic,sizeof(diagnostic)-1,
        "SCENARIO ENVROOM GLOBAL side=%s complete=%d closed=%d reason=%s registry=%p storage=%p slots=%u/%u live=%u/%u null=%u sentinel=%u nonItems=%u items=%u inventory=%u equipped=%u nonphysical=%u physical=%u ground=%u notGround=%u written=%u queued=%u unresolved=%u conflicts=%u overflow=%u liveOverflow=%u fault=%d unstable=%d unloaded=%u loading=%u noContent=%u messages=%I64u/%I64u kills=%I64u/%I64u generation=%u/%u identity=%016I64x/%016I64x state=%016I64x/%016I64x aliases=%u observationOnly=1",
        ctx.isHost?"HOST":"JOIN",g.complete?1:0,g.exactClosure?1:0,g.reason?g.reason:"missing",
        g.registryBinding,g.registryStorage,g.slotsVisited,g.closingSlotsVisited,g.liveSlots,g.closingLiveSlots,
        g.nullNonliveSlots,g.sentinelSlots,g.nonItems,g.itemSlots,g.inventoryItems,g.equippedItems,g.nonphysicalItems,
        g.physicalWorldItems,g.groundItems,g.notGround,g.written,g.queuedItems,g.unresolved,g.identityConflicts,
        g.overflow,g.liveOverflow,g.fault?1:0,g.unstable?1:0,g.unloadedZones,g.loadingZones,g.noContentZones,
        g.pendingMessagesBefore,g.pendingMessagesAfter,g.pendingKillsBefore,g.pendingKillsAfter,
        g.generationBefore,g.generationAfter,g.identityDigestBefore,g.identityDigestAfter,g.stateDigestBefore,g.stateDigestAfter,g.canonicalAliases);
    diagnostic[sizeof(diagnostic)-1]=0;logLine(diagnostic);
    if (!g.bindingSupported || g.unstable) {
        _snprintf(diagnostic,sizeof(diagnostic)-1,
            "SCENARIO ENVROOM BINDING side=%s supported=%d stage=%s address=%p mismatch=%u expected=%02x actual=%02x observationOnly=1",
            ctx.isHost?"HOST":"JOIN",g.bindingSupported?1:0,g.bindingStage?g.bindingStage:"missing",
            g.bindingAddress,g.bindingMismatch,g.bindingExpected,g.bindingActual);
        diagnostic[sizeof(diagnostic)-1]=0;logLine(diagnostic);
    }
    if (g.firstIdentityFailure) {
        _snprintf(diagnostic,sizeof(diagnostic)-1,
            "SCENARIO ENVROOM IDENTITY side=%s stage=%s slot=%u object=%p hand=%u,%u,%u,%u,%u nativeMatch=%d genericMatch=%d observationOnly=1",
            ctx.isHost?"HOST":"JOIN",g.firstIdentityFailure,g.firstFailureSlot,g.firstFailureObject,
            g.firstFailureHand[0],g.firstFailureHand[1],g.firstFailureHand[2],
            g.firstFailureHand[3],g.firstFailureHand[4],g.firstFailureNativeMatch,g.firstFailureGenericMatch);
        diagnostic[sizeof(diagnostic)-1]=0;logLine(diagnostic);
    }
    *reason=g.reason?g.reason:"complete_global_native_candidate_census_required";
    if (!g.complete || !g.exactClosure || g.written!=ng || ng>=ENVIRONMENT_ITEMS_MAX ||
        g.generationBefore!=generation || g.generationAfter!=generation) return false;
    std::sort(zone,zone+nz,rawCandidateLess);std::sort(global,global+ng,rawCandidateLess);
    for (unsigned i=1;i<nz;++i) if (!memcmp(zone[i-1].hand,zone[i].hand,sizeof(zone[i].hand))) {
        *reason="zone_candidate_duplicate_native_hand";return false;
    }
    for (unsigned i=1;i<ng;++i) if (!memcmp(global[i-1].hand,global[i].hand,sizeof(global[i].hand))) {
        *reason="global_candidate_duplicate_native_hand";return false;
    }
    unsigned iz=0,ig=0,n=0;
    while (iz<nz || ig<ng) {
        if (n==ENVIRONMENT_ITEMS_MAX) { *reason="zone_global_union_capacity_exceeded";return false; }
        if (ig==ng || (iz<nz && rawCandidateLess(zone[iz],global[ig]))) {
            rows[n]=zone[iz++];coverage[n++]=1;++out.zoneOnly;
        } else if (iz==nz || rawCandidateLess(global[ig],zone[iz])) {
            rows[n]=global[ig++];coverage[n++]=2;++out.globalOnly;
        } else {
            if (!sameRawCandidate(zone[iz],global[ig])) {
                *reason="zone_global_same_hand_native_state_conflict";return false;
            }
            rows[n]=global[ig++];++iz;coverage[n++]=3;++out.both;
        }
    }
    out.all.reserve(n);
    for (unsigned i=0;i<n;++i) {
        *reason="candidate_native_metadata_or_semantic_owner_unreadable";
        ProtectedGroundItem p;
        if (i && !memcmp(rows[i-1].hand,rows[i].hand,sizeof(rows[i].hand))) {
            *reason="candidate_duplicate_native_hand";return false;
        }
        if (!readProtectedGround(ctx,rows[i],true,&p,reason)) {
            char line[768];const unsigned int* h=rows[i].hand;
            _snprintf(line,sizeof(line)-1,
                "SCENARIO ENVROOM READ-FAIL reason=%s hand=%u,%u,%u,%u,%u sid='%.127s' properType=%u inventoryType=%u insideType=%u persistentType=%u physical=%d inventory=%d equipped=%d admission=unchanged",
                *reason,h[0],h[1],h[2],h[3],h[4],p.raw.identity.item.stringID,
                p.raw.identity.properOwner[0],p.raw.identity.inventoryOwner[0],p.raw.identity.insideBuilding[0],
                p.raw.persistentOwner[0],p.raw.physical?1:0,p.raw.inventory?1:0,p.raw.equipped?1:0);
            line[sizeof(line)-1]=0;logLine(line);return false;
        }
        if (p.raw.physical && coverage[i]==1) {
            *reason="zone_physical_item_absent_from_global_registry";return false;
        }
        out.all.push_back(p);
        if (memcmp(p.raw.identity.insideBuilding,room,sizeof(p.raw.identity.insideBuilding)) || !p.raw.physical) continue;
        RoomPhysicalRow item;item.native=p;item.state=roomItemState(p);
        engine::NativeEnvironmentGroupSource source;memset(&source,0,sizeof(source));
        const bool groupKnown=p.raw.group && engine::readNativeEnvironmentGroupSource(p.raw.group,&source) &&
            source.complete && source.identityGeneration==generation;
        item.provenance=groupKnown?"group":savedEnvelope(p.raw.identity)?"saved":"unknown";
        if (groupKnown) item.state+=roomGroupSource(source);
        if (item.provenance=="unknown") ++out.unknown;
        out.items.push_back(std::move(item));
    }
    *reason="native_group_root_census_incomplete";
    std::vector<engine::NativeEnvironmentGroupRead> groups;
    if (!engine::captureNativeEnvironmentGroups(ctx.gw,groups)) return false;
    for (unsigned i=0;i<groups.size();++i) {
        const engine::NativeEnvironmentGroupRead& g=groups[i];
        if (out.items.empty()) {
            const unsigned int* home=g.source.homeHand;const unsigned int* parent=g.child.parent;
            const unsigned int* child=g.child.hand;char line[1024];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO ENVROOM EMPTY-ROOM-GROUP side=%s source='%.127s' instance='%.127s' groupSID='%.127s' home=%u,%u,%u,%u,%u pos=%.9g,%.9g,%.9g occupied=%d child=%u,%u,%u,%u,%u childSID='%.127s' childParent=%u,%u,%u,%u,%u restoredRoom=%u,%u,%u,%u,%u observationOnly=1 acceptance=pending",
                ctx.isHost?"HOST":"JOIN",g.source.sourceName,g.source.instanceID,g.source.groupSID,
                home[0],home[1],home[2],home[3],home[4],g.x,g.y,g.z,g.hasChild?1:0,
                child[0],child[1],child[2],child[3],child[4],g.child.state.item.stringID,
                parent[0],parent[1],parent[2],parent[3],parent[4],
                g.insideBuilding[0],g.insideBuilding[1],g.insideBuilding[2],g.insideBuilding[3],g.insideBuilding[4]);
            line[sizeof(line)-1]=0;logLine(line);
        }
        if (!g.source.complete || g.source.identityGeneration!=generation ||
            !environment::groupPlacementValid(g.source.placement)) {
            *reason="native_group_root_source_incomplete";return false;
        }
        if (memcmp(g.insideBuilding,room,sizeof(g.insideBuilding))) continue;
        const float rotationNorm=g.rotationW*g.rotationW+g.rotationX*g.rotationX+
            g.rotationY*g.rotationY+g.rotationZ*g.rotationZ;
        if (!_finite(g.x) || !_finite(g.y) || !_finite(g.z) || !_finite(g.rotationW) ||
            !_finite(g.rotationX) || !_finite(g.rotationY) || !_finite(g.rotationZ) ||
            !_finite(rotationNorm) || rotationNorm<=0 ||
            !_finite(g.respawnTime) || (!g.rotationW && !g.rotationX && !g.rotationY && !g.rotationZ)) {
            *reason="native_group_root_scalar_invalid";return false;
        }
        unsigned matches=0;
        for (unsigned j=0;j<out.items.size();++j) {
            const ProtectedGroundItem& p=out.items[j].native;
            if (g.hasChild && !memcmp(g.child.hand,p.row.hand,sizeof(g.child.hand))) {
                GroupContractMember member;member.row=p.row;member.raw=p.raw;member.child=g.child;
                if (!groupNativeMatches(member)) {
                    const engine::NativeEnvironmentGroupChildState& child=g.child;
                    const engine::GroundItemIdentityRow& raw=p.raw.identity;
                    const Ogre::Quaternion rotation=groupNativeRotation(p.raw.rotation);
                    char line[1536];_snprintf(line,sizeof(line)-1,
                        "SCENARIO ENVROOM GROUP-MEMBER-MISMATCH side=%s source='%.127s' instance='%.127s' child=%u,%u,%u,%u,%u recipe=%d quantity=%u/%u pos=%d rotation=%d floor=%d/%d flags=%u/%u condition=%.9g/%.9g charges=%.9g/%.9g fullCharge=%.9g/%.9g parent=%d owner=%d persistent=%d physical=%d observeOnly=1 admission=unchanged",
                        ctx.isHost?"HOST":"JOIN",g.source.sourceName,g.source.instanceID,
                        child.hand[0],child.hand[1],child.hand[2],child.hand[3],child.hand[4],
                        samePickupRecipe(child.state.item,raw.item)?1:0,
                        (unsigned)child.state.item.quantity,(unsigned)raw.item.quantity,
                        child.state.x==p.row.x && child.state.y==p.row.y && child.state.z==p.row.z?1:0,
                        child.state.rotationW==rotation.w && child.state.rotationX==rotation.x &&
                        child.state.rotationY==rotation.y && child.state.rotationZ==rotation.z?1:0,
                        child.state.floor,p.row.floor,(unsigned)child.state.flags,(unsigned)p.raw.flags,
                        child.state.condition,raw.condition,child.state.charges,raw.charges,
                        child.state.fullCharge,raw.fullCharge,
                        !memcmp(child.parent,raw.insideBuilding,sizeof(child.parent))?1:0,
                        !memcmp(child.owner,raw.properOwner,sizeof(child.owner))?1:0,
                        !memcmp(child.persistent,p.raw.persistentOwner,sizeof(child.persistent))?1:0,p.raw.physical?1:0);
                    line[sizeof(line)-1]=0;logLine(line);
                    *reason="native_group_member_state_mismatch";return false;
                }
                ++matches;
            }
        }
        if (matches!=(g.hasChild?1u:0u)) {
            const unsigned int* child=g.child.hand;char line[768];
            _snprintf(line,sizeof(line)-1,
                "SCENARIO ENVROOM GROUP-COVERAGE-MISMATCH side=%s source='%.127s' instance='%.127s' child=%u,%u,%u,%u,%u occupied=%d physicalMatches=%u roomPhysicalItems=%u observeOnly=1 admission=unchanged",
                ctx.isHost?"HOST":"JOIN",g.source.sourceName,g.source.instanceID,
                child[0],child[1],child[2],child[3],child[4],g.hasChild?1:0,matches,(unsigned)out.items.size());
            line[sizeof(line)-1]=0;logLine(line);
            *reason="native_group_member_physical_coverage_mismatch";return false;
        }
        for (unsigned j=0;j<out.groups.size();++j)
            if (roomGroupSource(out.groups[j].source)==roomGroupSource(g.source)) {
                *reason="native_group_duplicate_source";return false;
            }
        out.groups.push_back(g);
    }
    // Known room group children cannot vanish from the root census. Unknown
    // sources remain physical rows, explicitly compared, never removal grants.
    for (unsigned i=0;i<out.items.size();++i) if (out.items[i].provenance=="group") {
        unsigned matches=0;
        for (unsigned j=0;j<out.groups.size();++j)
            if (out.groups[j].hasChild && !memcmp(out.groups[j].child.hand,out.items[i].native.row.hand,20)) ++matches;
        if (matches!=1) { *reason="physical_group_child_missing_from_root_census";return false; }
    }
    return generation==engine::groundItemIdentityGeneration();
}
bool roomPhysicalClosed(const RoomPhysicalSnapshot& a,const RoomPhysicalSnapshot& b) {
    // Each reader closes exact slot/scalar snapshots internally. The union's
    // full native rows below close every physical Item across both captures;
    // registry digests are an additional conservative fence, not identity.
    const engine::GlobalWorldItemCensusStatus& x=a.global;
    const engine::GlobalWorldItemCensusStatus& y=b.global;
    if (!x.complete || !y.complete || !x.exactClosure || !y.exactClosure ||
        x.registryBinding!=y.registryBinding || x.registryStorage!=y.registryStorage ||
        x.sentinelSlot!=y.sentinelSlot || x.sentinelValue!=y.sentinelValue || x.maxSize!=y.maxSize ||
        x.lastIdAfter!=y.lastIdBefore || x.generationAfter!=y.generationBefore || x.threadId!=y.threadId ||
        x.identityDigestAfter!=y.identityDigestBefore || x.stateDigestAfter!=y.stateDigestBefore ||
        x.physicalWorldItems!=y.physicalWorldItems || x.written!=y.written ||
        a.zoneOnly!=b.zoneOnly || a.globalOnly!=b.globalOnly || a.both!=b.both) return false;
    if (a.all.size()!=b.all.size() || a.items.size()!=b.items.size() || a.groups.size()!=b.groups.size() ||
        a.unknown!=b.unknown || a.census.registryItems!=b.census.registryItems ||
        a.census.activeZones!=b.census.activeZones || a.census.loadedZones!=b.census.loadedZones ||
        a.census.groundItems!=b.census.groundItems || a.census.notGround!=b.census.notGround ||
        a.census.inventoryItems!=b.census.inventoryItems || a.census.equippedItems!=b.census.equippedItems) return false;
    for (unsigned i=0;i<a.all.size();++i) if (!sameProtectedGround(a.all[i],b.all[i])) return false;
    for (unsigned i=0;i<a.items.size();++i)
        if (a.items[i].state!=b.items[i].state || a.items[i].provenance!=b.items[i].provenance) return false;
    for (unsigned i=0;i<a.groups.size();++i) {
        unsigned matches=0;
        for (unsigned j=0;j<b.groups.size();++j)
            if (groupSource(a.groups[i].source)==groupSource(b.groups[j].source) &&
                roomGroupState(a.groups[i])==roomGroupState(b.groups[j]) &&
                groupPickupRootState(a.groups[i])==groupPickupRootState(b.groups[j])) ++matches;
        if (matches!=1) return false;
    }
    return true;
}
bool roomNativeWorkIdle(GameWorld* world) {
    __try {
        return world && world->sysMessageList.empty() &&
            world->killListPhase0.empty() && world->killListPhase1.empty() &&
            world->killListPhase2.empty();
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
class EnvironmentFullRoomScenario:public TimedScenario {
public:
    explicit EnvironmentFullRoomScenario(bool squin=false):TimedScenario(squin?"environment_items_squin_full_room":"environment_items_full_room",1000),
        squin_(squin),world_(0),load_(0),gen_(0),seq_(0),samples_(0),host_(false),reason_("not_observed"),pinnedFloor_(0),lastClock_(-1) {}
    virtual bool requiresPairedWorld() const { return true; }
    virtual bool readyToStart(const ScenarioContext& ctx) {
        reason_="paired_live_world_and_load_required";
        if (!ctx.gameplayLive || !ctx.pairedWorldReady || !ctx.worldToken || !ctx.loadId) return false;
        // Start only after ordinary native teardown has drained. This grants no
        // identity/death certificate and never skips an incomplete started sample.
        reason_="native_world_work_pending_before_observation";
        if (!roomNativeWorkIdle(ctx.gw)) return false;
        std::vector<PickupActor> actors;unsigned int room[5];EnvironmentAnchor anchor,target;i32 x=0,z=0;
        double hours=0;float hourLength=0,speed=0;
        reason_="complete_claimed_actor_roster_and_running_native_clock_required";
        if (!claimedActors(ctx,actors) || !clock(ctx,&hours,&hourLength,&speed)) return false;
        if (!nativeAnchor(ctx,room,&anchor,&target,&x,&z,&reason_)) return false;
        if (squin_) {
            u64 world=0;u32 load=0,scopeId=0,epoch=0,digest=0;unsigned count=0;
            reason_="squin_current_runtime_authority_scope_epoch_and_complete_native_room_required";
            if (!ctx.queryEnvironmentScope || !ctx.queryEnvironmentRegion ||
                !ctx.queryEnvironmentScope(x,z,&world,&load,&scopeId) || world!=ctx.worldToken ||
                load!=ctx.loadId || !scopeId ||
                !ctx.queryEnvironmentRegion(x,z,&epoch,&digest,&count) || !epoch) return false;
            RoomPhysicalSnapshot physical;
            if (!roomPhysicalCapture(ctx,room,physical,&reason_) || physical.items.empty()) return false;
            bool fresh=false;
            for (unsigned i=0;i<physical.groups.size();++i)
                if (physical.groups[i].source.firstTime && physical.groups[i].source.placement.present==1) fresh=true;
            if (!fresh) { reason_="squin_fresh_template_group_root_required";return false; }
        }
        pinnedRoom_=roomAnchor(anchor);pinnedTarget_=roomAnchor(target);return true;
    }
    virtual void onAdmissionFailed(const ScenarioContext& ctx) {
        host_=ctx.isHost;finish(false);
    }
    virtual void onStart(const ScenarioContext& ctx) {
        host_=ctx.isHost;world_=ctx.worldToken;load_=ctx.loadId;gen_=engine::groundItemIdentityGeneration();
    }
    virtual bool onTick(const ScenarioContext& ctx) {
        if (!ctx.gameplayLive || !ctx.pairedWorldReady || ctx.worldToken!=world_ || ctx.loadId!=load_ ||
            gen_!=engine::groundItemIdentityGeneration()) { reason_="world_load_generation_or_paired_readiness_changed";return finish(false); }
        if (evidenceDue(ctx.elapsedMs) && !sample(ctx)) return finish(false);
        // Count complete samples, not elapsed wall time: a 1001ms cadence must
        // not produce a fifteen-sample terminal against the peer's sixteen.
        return samples_==16 ? finish(true):false;
    }
private:
    bool squin_;
    bool nativeAnchor(const ScenarioContext& ctx,unsigned int room[5],EnvironmentAnchor* anchor,
            EnvironmentAnchor* target,i32* x,i32* z,const char** reason,unsigned int furnishing[5]=0) {
        if (!squin_) return roomNativeAnchor(ctx,room,anchor,target,x,z,reason,furnishing);
        unsigned int selected[5];
        if (!squinNativeAnchor(ctx,room,anchor,target,x,z,reason,selected)) return false;
        std::vector<PickupActor> actors;
        *reason="squin_complete_two_owner_native_roster_inside_exact_merchant_room_required";
        if (!claimedActors(ctx,actors)) return false;
        bool owners[MAX_PLAYERS]={false};unsigned participants=0;
        for (unsigned i=0;i<actors.size();++i) {
            unsigned int inside[5];
            if (!squinActorInside(actors[i],room,inside)) return false;
            if (!owners[actors[i].owner]) { owners[actors[i].owner]=true;++participants; }
        }
        if (participants!=2 || ctx.localId>=MAX_PLAYERS || !owners[ctx.localId]) return false;
        if (furnishing) memcpy(furnishing,selected,20);return true;
    }
    static bool squinActorInside(const PickupActor& actor,const unsigned int room[5],unsigned int inside[5]) {
        __try {
            RootObject* root=engine::resolveObjectByHand(actor.hand);unsigned int checked[5];
            if (!root || root->getDataType()!=CHARACTER || !engine::readObjectHand(root,checked) ||
                memcmp(actor.hand,checked,sizeof(checked))) return false;
            rawNativeHand(root->isInsideBuilding,inside);
            return !memcmp(inside,room,20) && !static_cast<Character*>(root)->isDead();
        } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    u64 world_;u32 load_;unsigned gen_,seq_,samples_;bool host_;const char* reason_;
    std::string pinnedRoom_,pinnedTarget_,pinnedActor_,pinnedActors_;int pinnedFloor_;double lastClock_;
    bool clock(const ScenarioContext& ctx,double* hours,float* hourLength,float* speed) {
        bool paused=true;
        return engine::readGameSpeed(ctx.gw,speed,&paused) && !paused && _finite(*speed) && *speed>0 &&
            engine::readGameClock(ctx.gw,hours,hourLength) && _finite(*hours) && *hours>=0 &&
            _finite(*hourLength) && *hourLength>0;
    }
    bool scope(const ScenarioContext& ctx,i32 x,i32 z,u32* scopeId,u32* epoch,u32* digest,unsigned* count) {
        u64 world=0;u32 load=0;
        return ctx.queryEnvironmentScope && ctx.queryEnvironmentRegion &&
            ctx.queryEnvironmentScope(x,z,&world,&load,scopeId) && world==world_ && load==load_ && *scopeId &&
            ctx.queryEnvironmentRegion(x,z,epoch,digest,count) && *epoch;
    }
    bool sample(const ScenarioContext& ctx) {
        const unsigned long sampleTick=GetTickCount();
        std::vector<PickupActor> actors;unsigned int room[5],closingRoom[5];EnvironmentAnchor anchor,closingAnchor,target,closingTarget;
        unsigned int tableHand[5],closingTableHand[5];
        int floor=0,closingFloor=0;i32 x=0,z=0,endX=0,endZ=0;u32 scopeId=0,epoch=0,digest=0;unsigned count=0;
        double hours=0,endHours=0;float hourLength=0,endHourLength=0,speed=0,endSpeed=0;
        reason_="complete_claimed_roster_or_running_native_clock_missing";
        if (!claimedActors(ctx,actors) || !roomActorFloor(actors[0].hand,&floor) ||
            !clock(ctx,&hours,&hourLength,&speed) || hours<lastClock_) return false;
        if (!nativeAnchor(ctx,room,&anchor,&target,&x,&z,&reason_,tableHand)) return false;
        reason_="reported_bar_anchor_or_environment_scope_changed";
        if (roomAnchor(anchor)!=pinnedRoom_ || roomAnchor(target)!=pinnedTarget_ ||
            !scope(ctx,x,z,&scopeId,&epoch,&digest,&count)) return false;
        std::string actorKey,actorRoster;
        for (unsigned i=0;i<actors.size();++i) {
            groupScalar(actorRoster,actors[i].owner);groupHex(actorRoster,actors[i].key,sizeof(actors[i].key));
        }
        groupScalar(actorKey,actors[0].owner);groupHex(actorKey,actors[0].key,sizeof(actors[0].key));
        if (!samples_) { pinnedActor_=actorKey;pinnedActors_=actorRoster;pinnedFloor_=floor; }
        if (actorKey!=pinnedActor_ || actorRoster!=pinnedActors_ || floor!=pinnedFloor_) return false;
        const u64 revision=engine::environmentOriginRevision();
        RoomPhysicalSnapshot before,after;
        if (!roomPhysicalCapture(ctx,room,before,&reason_) || !roomPhysicalCapture(ctx,room,after,&reason_)) return false;
        char censusLine[512];
        _snprintf(censusLine,sizeof(censusLine)-1,
            "SCENARIO ENVROOM CENSUS side=%s room=%u,%u,%u,%u,%u candidates=%u/%u physicalRoom=%u/%u roots=%u/%u unknown=%u/%u observationOnly=1 acceptance=pending",
            host_?"HOST":"JOIN",room[0],room[1],room[2],room[3],room[4],
            (unsigned)before.all.size(),(unsigned)after.all.size(),
            (unsigned)before.items.size(),(unsigned)after.items.size(),
            (unsigned)before.groups.size(),(unsigned)after.groups.size(),before.unknown,after.unknown);
        censusLine[sizeof(censusLine)-1]=0;logLine(censusLine);
        reason_="second_census_metadata_group_or_scope_generation_fence_failed";
        std::vector<PickupActor> closingActors;u32 endScope=0,endEpoch=0,endDigest=0;unsigned endCount=0;
        if (!roomPhysicalClosed(before,after) || !claimedActors(ctx,closingActors) ||
            closingActors.size()!=actors.size() || !sameActor(actors[0],closingActors[0]) ||
            !roomActorFloor(closingActors[0].hand,&closingFloor)) return false;
        if (!nativeAnchor(ctx,closingRoom,&closingAnchor,&closingTarget,&endX,&endZ,&reason_,closingTableHand)) return false;
        reason_="closing_native_room_or_target_anchor_changed";
        if (memcmp(room,closingRoom,sizeof(room)) || roomAnchor(anchor)!=roomAnchor(closingAnchor) ||
            memcmp(tableHand,closingTableHand,sizeof(tableHand)) ||
            roomAnchor(target)!=roomAnchor(closingTarget) || floor!=closingFloor || endX!=x || endZ!=z) return false;
        reason_="closing_environment_scope_epoch_digest_or_count_changed";
        if (!scope(ctx,x,z,&endScope,&endEpoch,&endDigest,&endCount) || endScope!=scopeId || endEpoch!=epoch ||
            endDigest!=digest || endCount!=count) return false;
        reason_="closing_origin_revision_or_identity_generation_changed";
        if (revision!=engine::environmentOriginRevision() || gen_!=engine::groundItemIdentityGeneration()) return false;
        reason_="reported_bar_complete_native_physical_set_empty";
        if (before.items.empty()) {
            for (unsigned i=0;i<before.all.size();++i) {
                const ProtectedGroundItem& p=before.all[i];const unsigned int* h=p.row.hand;
                const unsigned int* inside=p.raw.identity.insideBuilding;
                char line[768];_snprintf(line,sizeof(line)-1,
                    "SCENARIO ENVROOM EMPTY-ROOM-CANDIDATE side=%s hand=%u,%u,%u,%u,%u sid='%.127s' pos=%.9g,%.9g,%.9g floor=%d physical=%d inside=%u,%u,%u,%u,%u group=%d observationOnly=1 acceptance=failed",
                    host_?"HOST":"JOIN",h[0],h[1],h[2],h[3],h[4],p.raw.identity.item.stringID,
                    p.row.x,p.row.y,p.row.z,p.row.floor,p.raw.physical?1:0,
                    inside[0],inside[1],inside[2],inside[3],inside[4],p.raw.group?1:0);
                line[sizeof(line)-1]=0;logLine(line);
            }
            return false;
        }
        reason_="closing_world_load_live_or_paired_readiness_changed";
        if (!ctx.gameplayLive || !ctx.pairedWorldReady || ctx.worldToken!=world_ || ctx.loadId!=load_) return false;
        reason_="closing_native_clock_hour_length_or_speed_changed";
        if (!clock(ctx,&endHours,&endHourLength,&endSpeed) || endHours<hours ||
            endHourLength!=hourLength || endSpeed!=speed) return false;
        for (unsigned i=0;i<actors.size();++i)
            if (!sameActor(actors[i],closingActors[i]) ||
                memcmp(actors[i].hand,closingActors[i].hand,sizeof(actors[i].hand))) return false;
        unsigned streamedGroups=0;
        for (unsigned i=0;i<before.groups.size();++i)
            if (before.groups[i].source.placement.present==1 && before.groups[i].source.firstTime) ++streamedGroups;
        if (squin_ && !streamedGroups) { reason_="squin_fresh_template_group_physical_root_witness_required";return false; }
        char line[16384];++seq_;
        int length=_snprintf(line,sizeof(line)-1,
            "SCENARIO ENVROOM BEGIN side=%s seq=%u t=%lu tick=%lu startTick=%lu world=%I64u load=%u gen=%u scope=%u epoch=%u region=%d,%d room=%s roomPos=%.9g,%.9g,%.9g target=%s targetPos=%s targetFixture=%u,%u,%u,%u,%u targetSID=%s targetAnchor=%s fixturePos=%.9g,%.9g,%.9g anchorMatches=1 nativeHome=1 actor=%s floor=%d actors=%s actorCount=%u rosterComplete=1 clock=%.17g clockEnd=%.17g hourLength=%.9g speed=%.9g paired=1 live=1 paused=0 managedCount=%u managedDigest=%08x candidates=%u count=%u roots=%u unknown=%u streamedGroups=%u complete=1 coverage=zone_global_union globalComplete=1 observeOnly=1 removalAuthority=none",
            host_?"HOST":"JOIN",seq_,ctx.elapsedMs,sampleTick,ctx.scenarioStartTick,world_,load_,gen_,scopeId,epoch,x,z,pinnedRoom_.c_str(),
            anchor.x,anchor.y,anchor.z,squin_?"streamed_squin_merchant_room":"reported_hub_bar",
            squin_?"-62176.2,368.1,16461.9":"-51190,1581,2640",
            tableHand[0],tableHand[1],tableHand[2],tableHand[3],tableHand[4],target.sid,
            pinnedTarget_.c_str(),target.x,target.y,target.z,
            actorKey.c_str(),floor,actorRoster.c_str(),(unsigned)actors.size(),
            hours,endHours,hourLength,speed,count,digest,(unsigned)before.all.size(),
            (unsigned)before.items.size(),(unsigned)before.groups.size(),before.unknown,streamedGroups);
        if (length<0 || length>=(int)sizeof(line)-1) return false;logLine(line);
        for (unsigned i=0;i<before.items.size();++i) {
            const RoomPhysicalRow& item=before.items[i];const unsigned int* h=item.native.row.hand;
            length=_snprintf(line,sizeof(line)-1,
                "SCENARIO ENVROOM ITEM side=%s seq=%u ordinal=%u hand=%u,%u,%u,%u,%u physical=1 inventory=0 equipped=0 onGround=%d provenance=%s state=%s",
                host_?"HOST":"JOIN",seq_,i+1,h[0],h[1],h[2],h[3],h[4],item.native.row.nativeOnGround?1:0,
                item.provenance.c_str(),item.state.c_str());
            if (length<0 || length>=(int)sizeof(line)-1) { reason_="physical_row_evidence_truncated";return false; }logLine(line);
        }
        for (unsigned i=0;i<before.groups.size();++i) {
            const engine::NativeEnvironmentGroupRead& g=before.groups[i];
            length=_snprintf(line,sizeof(line)-1,"SCENARIO ENVROOM GROUP side=%s seq=%u ordinal=%u source=%s occupied=%d state=%s",
                host_?"HOST":"JOIN",seq_,i+1,roomGroupSource(g.source).c_str(),g.hasChild?1:0,roomGroupState(g).c_str());
            if (length<0 || length>=(int)sizeof(line)-1) { reason_="group_evidence_truncated";return false; }logLine(line);
        }
        _snprintf(line,sizeof(line)-1,
            "SCENARIO ENVROOM END side=%s seq=%u count=%u roots=%u unknown=%u complete=1 censusClosed=1 globalClosed=1 generationClosed=1 scopeClosed=1 anchorClosed=1 rosterClosed=1 clockClosed=1 readinessClosed=1",
            host_?"HOST":"JOIN",seq_,(unsigned)before.items.size(),(unsigned)before.groups.size(),before.unknown);logLine(line);
        lastClock_=endHours;++samples_;
#ifdef KENSHICOOP_NET_DIAG
        if (samples_==1) engine::armNativeWorldItemWorkTrace(ctx.gw);
#endif
        return true;
    }
    bool finish(bool success) {
        passed_=success;char line[512];
        _snprintf(line,sizeof(line)-1,
            "SCENARIO ENVROOM TERMINAL side=%s pass=%d samples=%u observeOnly=1 pickupAcceptance=0 lifecycleAcceptance=0 reason=%s",
            host_?"HOST":"JOIN",passed_?1:0,samples_,success?"complete_loaded_registry_physical_room":reason_);logLine(line);return true;
    }
};
} // namespace
bool readStreamedSquinEnvironmentTarget(const ScenarioContext& ctx,unsigned int room[5],
        unsigned int furnishing[5],RootObject** root,float position[3],const char** reason) {
    EnvironmentAnchor anchor,target;i32 x=0,z=0;
    if (!squinNativeAnchor(ctx,room,&anchor,&target,&x,&z,reason,furnishing)) return false;
    *root=engine::resolveObjectByHand(furnishing);
    position[0]=target.x;position[1]=target.y;position[2]=target.z;return *root!=0;
}
Scenario* makeEnvironmentItemPickupObserver() {
    return new EnvironmentItemsScenario(false,true);
}
Scenario* makeEnvironmentItemsScenario(const std::string& name) {
    if (name=="environment_items_full_room") return new EnvironmentFullRoomScenario();
    if (name=="environment_items_squin_full_room") return new EnvironmentFullRoomScenario(true);
    if (name=="environment_group_native_contract") return new EnvironmentGroupNativeContractScenario();
    if (name=="environment_group_native_pickup") return new EnvironmentGroupNativePickupScenario();
    if (name=="environment_items") return new EnvironmentItemsScenario(false);
    if (name=="environment_items_lifecycle") return new EnvironmentItemsScenario(true);
    return 0;
}
}

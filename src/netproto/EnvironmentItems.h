#ifndef COOP_ENVIRONMENT_ITEMS_WIRE_H
#define COOP_ENVIRONMENT_ITEMS_WIRE_H
#include "Wire.h"
namespace coop {
const unsigned ENVIRONMENT_ITEMS_MAX=1024;
enum EnvironmentOperation { ENV_REQUEST=1, ENV_BEGIN, ENV_ROW, ENV_END, ENV_ACK, ENV_RETIRE, ENV_SCOPE_COMMIT,
    ENV_HISTORY_BEGIN=8, ENV_HISTORY_ROW, ENV_HISTORY_END, ENV_ACTOR_CHECKPOINT=11 };
enum EnvironmentItemFlags { ENV_FIXED=1, ENV_DYNAMIC=2, ENV_VISIBLE=4, ENV_PERSISTENT=8, ENV_UNIQUE=16, ENV_TRADE=32, ENV_DEATH=64, ENV_BARE=128 };
#pragma pack(push,1)
// Anchors are native stable descriptors, never peer-local engine handles.
struct EnvironmentAnchor {
    char sid[48],instance[128];
    u32 present,type;
    u32 actorOwner,actorKey[5];
    float x,y,z;
};
// Immutable constructor world input for a first-time template placement: local
// typed job composed with its positively observed native parent transform.
// Not a saved UID or randomized child recipe. Saved groups use an all-zero
// placement and their genuine source/instance.
struct EnvironmentGroupPlacement {
    u32 present;
    float x,y,z,rotationW,rotationX,rotationY,rotationZ;
};
// One observed native placement slot, including an explicitly empty slot.
// Source/instance/SID + immutable placement are cross-peer identity; current
// pose/occupancy/respawn remain state. Engine handles never enter either key.
struct EnvironmentGroupDescriptor {
    u32 present,occupied;
    char sid[128],source[128],instance[128];
    float x,y,z,rotationW,rotationX,rotationY,rotationZ,respawnTime;
    EnvironmentGroupPlacement placement;
};
// Exact native zone-loaded source identity. Read-only provenance, never
// procedural origin or permission to create, replace, or remove an item.
struct EnvironmentLoadedSourceDescriptor {
    u32 present;
    char source[128],instance[128];
    i32 zoneX,zoneZ;
};
struct EnvironmentItemObject {
    u64 id;
    InvItemEntry item;
    float x,y,z,rotationW,rotationX,rotationY,rotationZ;
    float condition,charges,fullCharge;
    i32 floor;
    u32 flags;
    EnvironmentAnchor parent,properOwner,persistentOwner;
    EnvironmentGroupDescriptor group;
    EnvironmentLoadedSourceDescriptor loadedSource;
};
// ENV_ACTOR_CHECKPOINT is a distinct tagged carrier, not an item row:
// object.id is a nonzero u32 inventory checkpoint, object.parent is the actual
// canonical actor SID/UID + owner/key, and every other object byte is zero.
// Header world/load/scope/region + CURRENT epoch/count/digest scope this actor
// attestation. It grants neither native source movement nor region READY.
struct EnvironmentItemPacket {
    u8 type,operation;
    u32 ownerId,targetId;
    u64 worldToken;
    u32 loadId,scopeId,epoch,count,digest;
    i32 regionX,regionZ;
    EnvironmentItemObject object;
};
#pragma pack(pop)
}
#endif

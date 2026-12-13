// EngineInventory.cpp - inventory + world items (monolith split from
// EngineInternal.cpp, 2026-07-12): Phase 4a container-contents capture/reconcile,
// item template finders + createItemAndAdd, equip/unequip levers, Phase W0/W1
// world-item (ground drop) diagnostics + replication proxies, and the spike-401
// research tech-tree store probe. (The spike-451 weapon-mint recipe trace +
// diagWeaponCreate moved to the harness-only EngineProbe.cpp in Phase 5e.)
//
// Owner state: section-private statics/anon-namespace helpers only (r401 lever
// cache).
// Must NOT: define shared g_* engine pointers (EngineInternal.cpp owns them), or
// change existing oracle log strings. Saved-ground input identity hooks below
// own only their private trampolines/records; no replication verdict uses them
// until actual paired-engine identity evidence establishes a safe namespace.

#include "EngineInternal.h"
#include "EngineProcedural.h"
#include "EngineEnvironmentItems.h"
#include "EngineNativeEnvironmentGroups.h"
#include "NativeWorldItemCensus.h"
#include <kenshi/GameDataManager.h>
#include <kenshi/Building/ProductionBuilding.h>
#include <kenshi/gui/InventoryGUI.h>
#include <kenshi/gui/InventoryTraderGUI.h>
#include <kenshi/ShopTraderInventory.h>
#include <algorithm>
#include <functional>
#include <float.h>
#include <memory>
#include "InventoryTransactionBridge.h"
#include "../core/InventoryTransactionRules.h"
#include "../core/EnvironmentItemsState.h"

namespace coop {
namespace engine {

// ---- Phase 4a: container-contents (inventory) capture / reconcile ----------

RootObject* resolveObjectByHand(const unsigned int cHand[5]) {
    // object-order adapter over the typed resolve: cHand = {type, container,
    // containerSerial, index, serial}. resolveObject (EngineEntity.cpp) owns the
    // native hand-ctor arg order + SEH; this just converts the legacy array.
    if (!cHand) return 0;
    return resolveObject(ObjectHand::fromObjOrder(cHand));
}

namespace {
bool inventoryContainsPhysicalItem(Inventory* inventory,Item* item);

// invEntryHash / sectionNameHash moved to ../../netproto/ContentHash.h (shared
// with the prototest unit layer, which locks their cross-client stability).
using coop::sectionNameHash;
using coop::invEntryHash;

// After removeItemAutoDestroy the loot GUI can leave 0xFFF... in a section
// slot. Walking that Item* is the APPLY-empty crash (READ of -1).
static bool itemPtrLive(Item* it) {
    if (!it) return false;
    unsigned long long p = (unsigned long long)(size_t)it;
    if (p < 0x10000ull) return false;
    if ((p + 1ull) == 0ull) return false;
    return true;
}

// True while an inventory PANEL is open on this container (loot window, trade
// window, a character sheet, an opened backpack). The engine hands every icon in
// that panel a raw Item*, and it never revalidates them: destroying a stack under
// a live window leaves the panel pointing at freed memory, and the next repaint
// dereferences it on the RENDER thread - outside every __except we own. That is
// the APPLY-empty crash, and it is why itemPtrLive/SEH could not fix it: they
// only caught OUR three first-chance reads of -1, while the fatal one belonged to
// kenshi_x64.exe on another thread. So the destructive half of the reconcile asks
// this first and defers instead. Unresolved lever (CAP_INV_GUI off) reports "not
// open": that restores the pre-guard behaviour rather than freezing all looting,
// and the missing lever is already visible in the [engine] CAPS line.
bool inventoryGuiOpen(Inventory* inv) {
    if (!inv || !g_getInvGuiFn) return false;
    __try {
        return g_getInvGuiFn(inv) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Rebuild an open panel's icons from the inventory as it stands now; returns
// whether that actually happened. This is what makes destroying a stack under a
// live window safe: the icons hold raw Item* pointers, and re-making them from
// the current contents before we hand control back leaves nothing stale for the
// render thread to walk. False means we could not refresh (lever unresolved, no
// panel, or a fault) and the caller must not destroy.
bool inventoryGuiRefresh(Inventory* inv) {
    if (!inv || !g_getInvGuiFn || !g_invGuiRefreshFn) return false;
    __try {
        InventoryGUI* g = g_getInvGuiFn(inv);
        if (!g) return false;
        g_invGuiRefreshFn(g);
        g->needItemsUpdate = true; // also ask for the engine's own next pass
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}


} // namespace
// Copy native provenance for reconstruction and identity. For weapons these are
// manufacturer/material records; blueprints carry research and trade goods also
// retain native material data needed for stack compatibility.
void fillItemProvenance(Item* it, InvItemEntry& e) {
    __try {
        GameData* man = it->manufacturerData;
        GameData* mat = it->materialData;
        if (man) { const char* s = man->stringID.c_str(); strncpy(e.manufacturer, s ? s : "", sizeof(e.manufacturer) - 1); }
        if (mat) { const char* s = mat->stringID.c_str(); strncpy(e.material,     s ? s : "", sizeof(e.material) - 1); }
        if (!e.equipped && it->isInInventory &&
            it->inventoryPos.x>=0 && it->inventoryPos.y>=0) {
            e.gridSection=sectionNameHash(it->inventorySection.c_str());
            e.gridX=(unsigned short)it->inventoryPos.x;
            e.gridY=(unsigned short)it->inventoryPos.y;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// SEH-guarded: read a container's contents - both LOOSE items and EQUIPPED gear
// (each tagged with its equipped flag + slot) - into out[] and, when outItems != 0,
// the matching Item* for each entry (used by the reconcile to remove excess stacks).
// Reads template stringID + type + stack quantity + quality bucket off each Item.
// Returns the count written.
//
// CAPTURE ORDER IS LOAD-BEARING: worn gear (equip sections, then the held-weapon
// pointers) is captured BEFORE the loose _allItems list. maxOut is a hard cap, and a
// character carrying more than maxOut loose stacks (routine with a backpack) used to
// fill the buffer with loose items and emit ZERO equipped entries - which the peer's
// reconcile read as desiredEq==0 and answered by stripping the character's entire
// kit. Gear is the irreplaceable part and the smallest set, so it goes first; loose
// clutter is what gets cut when a container overflows.
//
// When *outTruncated is provided it is set true if any qualifying item did NOT fit in
// out[] - the caller must then treat the result as an INCOMPLETE description of the
// container and never let a reconcile delete against it (see applyContainerContents).
//
// includeNested (protocol 48) additionally appends what worn CONTAINERS hold, each tagged
// with parentIdx. It is OFF by default and only the inventory PUBLISHER turns it on, because
// a nested entry does not describe THIS inventory: a caller that counts or reconciles against
// the result would read a bagged item as a loose one. That mistake is not theoretical - the
// top-level reconcile did exactly that, saw every bagged item as surplus, and ran a removal
// for it against the wrong Inventory on every single apply.
// External linkage (EngineInternal.h): the world TU's vendor probe shares it.
static unsigned int readInvItemsRecipe(Inventory* inv, InvItemEntry* out, Item** outItems,
                          unsigned int maxOut, bool* outTruncated, bool includeNested,
                          bool equipmentOnly, bool* incomplete, bool* readFault) {
    if (outTruncated) *outTruncated = false;
    if (!inv || !out || maxOut == 0) return 0;
    unsigned int n = 0;
    bool trunc = false;
    // Full staged snapshots include real merchant stock. Game-thread capture
    // never recurses, so reuse a bounded physical-pointer mirror.
    const unsigned int MIRROR_MAX = INV_SNAPSHOT_ITEMS_MAX;
    static Item* mine[INV_SNAPSHOT_ITEMS_MAX];
    // EQUIPPED gear (Phase 4a equipment sync). Worn items - EVERY equippable slot:
    // weapons, all armour pieces, belt, worn backpack, ... - live in the inventory's
    // equip SECTIONS, not the loose _allItems list. Walk every section and capture the
    // ones flagged isAnEquippedItemSection, tagging each item equipped=1 with the
    // section's slot. This covers all slots uniformly (the prior armour/weapon getters
    // silently missed the weapon holster, so weapon unequips never replicated).
    if (g_getSectionsFn) {
        __try {
            lektor<InventorySection*>* secs = g_getSectionsFn(inv);
            unsigned int ns = secs ? secs->size() : 0;
            if (equipmentOnly && (!secs || ns>64)) {
                if (incomplete) *incomplete=true;
                if (outTruncated) *outTruncated=ns>64;
                return 0;
            }
            for (unsigned int s = 0; s < ns; ++s) {
                InventorySection* sec = (*secs)[s];
                if (equipmentOnly && !sec && incomplete) *incomplete=true;
                if (!sec || !sec->isAnEquippedItemSection) continue;
                if (equipmentOnly && (unsigned int)sec->limitedSlot>255 && incomplete) *incomplete=true;
                const Ogre::vector<InventorySection::SectionItem>::type& its = sec->items;
                unsigned int ni = (unsigned int)its.size();
                if (equipmentOnly && ni>64) {
                    if (outTruncated) *outTruncated=true;
                    if (incomplete) *incomplete=true;
                    return n;
                }
                for (unsigned int i = 0; i < ni; ++i) {
                    Item* it = its[i].item;
                    if (!itemPtrLive(it)) {
                        if (equipmentOnly && incomplete) *incomplete=true;
                        continue;
                    }
                    GameData* gd = it->getGameData();
                    if (!gd) {
                        if (equipmentOnly && incomplete) *incomplete=true;
                        continue;
                    }
                    if (n >= maxOut) { trunc = true; break; }
                    memset(&out[n], 0, sizeof(InvItemEntry));
                    const char* sid = gd->stringID.c_str();
                    strncpy(out[n].stringID, sid ? sid : "", sizeof(out[n].stringID) - 1);
                    out[n].itemType = (unsigned int)gd->type;
                    int q = it->quantity; if (q < 1) q = 1;
                    out[n].quantity = (q > 65535) ? (unsigned short)65535 : (unsigned short)q;
                    out[n].quality = qualityBucketOf(it->quality);
                    out[n].level    = gradeLevelOf(it);
                    out[n].equipped = 1;
                    out[n].slot     = (unsigned char)((unsigned int)sec->limitedSlot & 0xFFu);
                    // Phase 6b: locked shackle bit on the equipped LockedArmour.
                    { LockedArmour* la = it->isLockedArmour(); out[n].locked = (la && la->lock) ? 1 : 0; }
                    // Carry the SECTION identity so the two weapon slots ('hip' vs
                    // 'back', both ATTACH_WEAPON) replicate to the SAME slot on the peer.
                    out[n].section  = sectionNameHash(sec->name.c_str());
                    fillItemProvenance(it, out[n]); // weapon manufacturer/material
                    if (outItems) outItems[n] = it;
                    if (n < MIRROR_MAX) mine[n] = it;
                    ++n;
                }
                if (trunc) break;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            if (readFault) *readFault=true;
            if (outTruncated) *outTruncated = true; // partial read: not a full description
            return n;
        }
    }
    // Worn WEAPONS may not live in any section: a HELD/primary weapon is tracked only by
    // getPrimaryWeapon()/getSecondaryWeapon(). A sheathed weapon often ALSO appears in a
    // 'hip'/'back' equip section (captured above), so dedup by (stringID, itemType) below.
    // Capturing both pointers guarantees equipping/unequipping ANY weapon replicates -
    // without this a re-equipped weapon (routed to the held slot, which is in no section)
    // disappears from the snapshot and the peer never sees it come back.
    if (g_getPrimaryWeaponFn || g_getSecondaryWeaponFn) {
        __try {
            Item* wpns[2];
            wpns[0] = g_getPrimaryWeaponFn ? g_getPrimaryWeaponFn(inv) : 0;
            wpns[1] = g_getSecondaryWeaponFn ? g_getSecondaryWeaponFn(inv) : 0;
            for (int w = 0; w < 2; ++w) {
                Item* it = wpns[w];
                if (!itemPtrLive(it)) {
                    if (equipmentOnly && it && incomplete) *incomplete=true;
                    continue;
                }
                GameData* gd = it->getGameData();
                if (!gd) {
                    if (equipmentOnly && incomplete) *incomplete=true;
                    continue;
                }
                const char* sid = gd->stringID.c_str();
                unsigned int wtype = (unsigned int)gd->type;
                // A section and a held-slot getter may expose the SAME physical
                // weapon. Distinct weapons of one template are never duplicates.
                bool dup=false;
                for (unsigned int j=0;j<n && j<MIRROR_MAX;++j)
                    if (mine[j]==it) { dup=true; break; }
                if (dup) continue;
                if (n >= maxOut) { trunc = true; break; }
                memset(&out[n], 0, sizeof(InvItemEntry));
                strncpy(out[n].stringID, sid ? sid : "", sizeof(out[n].stringID) - 1);
                out[n].itemType = (unsigned int)gd->type;
                int q = it->quantity; if (q < 1) q = 1;
                out[n].quantity = (q > 65535) ? (unsigned short)65535 : (unsigned short)q;
                out[n].quality = qualityBucketOf(it->quality);
                out[n].level    = gradeLevelOf(it);
                out[n].equipped = 1;
                out[n].slot     = (unsigned char)((unsigned int)it->slotType & 0xFFu);
                // Native slot context survives drawing; use the same actual
                // section identity captured by the pre-drop native hook.
                out[n].section=sectionNameHash(it->inventorySection.c_str());
                fillItemProvenance(it, out[n]); // weapon manufacturer/material (required to recreate)
                if (outItems) outItems[n] = it;
                if (n < MIRROR_MAX) mine[n] = it;
                ++n;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            if (readFault) *readFault=true;
            if (outTruncated) *outTruncated = true;
            return n;
        }
    }
    if (equipmentOnly) {
        if (outTruncated) *outTruncated=trunc;
        return n; // Worn containers are gear; never inspect their contents here.
    }
    // LOOSE items last: whatever cap remains after the irreplaceable worn kit.
    __try {
        lektor<Item*>& all = inv->_allItems;
        unsigned int total = all.size();
        for (unsigned int i = 0; i < total; ++i) {
            Item* it = all[i];
            if (!itemPtrLive(it)) continue;
            GameData* gd = it->getGameData();
            if (!gd) continue;
            if (it->isEquipped) continue; // worn gear was captured above, from equip sections
            if (n >= maxOut) { trunc = true; break; }
            memset(&out[n], 0, sizeof(InvItemEntry));
            const char* sid = gd->stringID.c_str();
            strncpy(out[n].stringID, sid ? sid : "", sizeof(out[n].stringID) - 1);
            out[n].itemType = (unsigned int)gd->type;
            int q = it->quantity; if (q < 1) q = 1;
            out[n].quantity = (q > 65535) ? (unsigned short)65535 : (unsigned short)q;
            out[n].quality = qualityBucketOf(it->quality);
            out[n].level    = gradeLevelOf(it);
            out[n].equipped = 0;
            out[n].slot     = (unsigned char)((unsigned int)it->slotType & 0xFFu);
            out[n].section  = 0; // loose: no equip section
            // Phase 6b: locked shackle bit (LockedArmour with a live lock). Direct
            // virtual dispatch (like getGameData above) discriminates the item; the
            // outer __try covers a fault.
            { LockedArmour* la = it->isLockedArmour(); out[n].locked = (la && la->lock) ? 1 : 0; }
            fillItemProvenance(it, out[n]); // weapon manufacturer/material (empty otherwise)
            if (outItems) outItems[n] = it;
            if (n < MIRROR_MAX) mine[n] = it;
            ++n;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outTruncated) *outTruncated = true;
        return n;
    }
    // NESTED CONTAINERS last (protocol 48). A worn backpack owns a PRIVATE Inventory - its
    // contents are in no section of the wearer's own inventory, so everything above missed
    // them entirely and a bagged item was described by no snapshot at all. Each nested item is
    // appended with parentIdx = <its bag's index> + 1 so the peer can put it back INSIDE the
    // right bag rather than merely somewhere on the character.
    //
    // One level only, and deliberately: Kenshi does not nest bags inside bags, and a bounded
    // walk cannot be talked into recursing forever by a malformed object graph. The parent
    // items themselves were captured above, so this scans a snapshot of the count taken BEFORE
    // appending - `nTop` - or it would walk its own output.
    const unsigned int nTop = (n < MIRROR_MAX) ? n : MIRROR_MAX;
    if (includeNested && g_getSectionsFn) {
        // Nested contents come LAST, so on a full inventory they are the part the cap cuts -
        // and then a bag's contents replicate not at all, which looks exactly like the bug this
        // capture exists to fix. Truncation itself is handled (the reconcile degrades to
        // additive-only); say it once per session so it is not a mystery.
        if (n >= maxOut) {
            static bool told = false;
            if (!told) {
                told = true;
                char b[220]; _snprintf(b, sizeof(b) - 1,
                    "[inv] NESTED-CAPPED: the top level already filled the %u-entry snapshot, so "
                    "no container contents fit. Bagged items will not replicate for this "
                    "character until it carries less.", maxOut);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
        }
        for (unsigned int p = 0; p < nTop && !trunc; ++p) {
            Item* parent = mine[p];
            if (!parent) continue;
            __try {
                Inventory* sub = parent->getInventory();
                if (!sub || sub == inv) continue; // not a container item
                lektor<InventorySection*>* subSecs = g_getSectionsFn(sub);
                unsigned int nss = subSecs ? subSecs->size() : 0;
                for (unsigned int s = 0; s < nss && !trunc; ++s) {
                    InventorySection* sec = (*subSecs)[s];
                    if (!sec) continue;
                    const Ogre::vector<InventorySection::SectionItem>::type& its = sec->items;
                    unsigned int ni = (unsigned int)its.size();
                    for (unsigned int i = 0; i < ni; ++i) {
                        Item* it = its[i].item;
                        if (!it) continue;
                        GameData* gd = it->getGameData();
                        if (!gd) continue;
                        if (n >= maxOut) { trunc = true; break; }
                        memset(&out[n], 0, sizeof(InvItemEntry));
                        const char* sid = gd->stringID.c_str();
                        strncpy(out[n].stringID, sid ? sid : "", sizeof(out[n].stringID) - 1);
                        out[n].itemType = (unsigned int)gd->type;
                        int q = it->quantity; if (q < 1) q = 1;
                        out[n].quantity = (q > 65535) ? (unsigned short)65535 : (unsigned short)q;
                        out[n].quality = qualityBucketOf(it->quality);
                        out[n].level     = gradeLevelOf(it);
                        out[n].equipped  = 0;
                        out[n].slot      = (unsigned char)((unsigned int)it->slotType & 0xFFu);
                        out[n].section   = 0;
                        out[n].parentIdx = (unsigned short)(p + 1);
                        fillItemProvenance(it, out[n]);
                        if (outItems) outItems[n] = it;
                        ++n;
                    }
                    if (trunc) break;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                trunc = true; // a bag we could not finish reading is an incomplete description
            }
        }
    }
    if (outTruncated) *outTruncated = trunc;
    return n;
}

unsigned int readInvItems(Inventory* inv, InvItemEntry* out, Item** outItems,
                          unsigned int maxOut, bool* outTruncated, bool includeNested) {
    return readInvItemsRecipe(inv,out,outItems,maxOut,outTruncated,includeNested,false,0,0);
}

#ifdef KENSHICOOP_HARNESS
// Physical Character inventory only: no commerce projection, initialization, or mutation.
void observePersonalEquipment(GameWorld* gw,const unsigned int hand[5],PersonalEquipmentRead* out) {
    if (!out) return;
    memset(out,0,sizeof(*out));
    if (!gw || !hand || !g_getSectionsFn || !g_getPrimaryWeaponFn || !g_getSecondaryWeaponFn) return;
    __try {
        RootObject* ro=resolveObjectByHand(hand);
        Character* character=resolveCharByHand(hand[3],hand[4],hand[0],hand[1],hand[2]);
        if (!ro || !character || ro!=static_cast<RootObject*>(character) ||
            !readObjectHand(ro,out->hand) || memcmp(hand,out->hand,sizeof(out->hand))) return;
        Inventory* inv=invOf(ro);
        if (!inv) return;
        Item* items[PERSONAL_EQUIPMENT_MAX]={0};
        bool incomplete=false,readFault=false;
        out->count=readInvItemsRecipe(inv,out->items,items,PERSONAL_EQUIPMENT_MAX,
            &out->truncated,false,true,&incomplete,&readFault);
        out->readable=!readFault;
        if (out->count>=PERSONAL_EQUIPMENT_MAX) out->truncated=true;
        for (unsigned int i=0;i<out->count;++i) {
            Item* it=items[i];
            GameData* gd=it ? it->getGameData() : 0;
            if (!gd || !readObjectHand(it,out->itemHands[i]) ||
                resolveObjectByHand(out->itemHands[i])!=it) { incomplete=true; continue; }
            for (unsigned int j=0;j<i;++j)
                if (items[j]==it || !memcmp(out->itemHands[i],out->itemHands[j],sizeof(out->itemHands[i])))
                    incomplete=true;
            // The ordinary replication recipe tolerates/clamps bad identity fields.
            // An observation must instead expose any such loss as incomplete.
            if (gd->stringID.empty() || it->quantity<1 ||
                !(it->quality>=0.0f && it->quality<=100.0f)) incomplete=true;
            if (gd->stringID.size()>=sizeof(out->items[i].stringID) || it->quantity>65535)
                out->truncated=true;
            if (it->isGear()) {
                const int level=it->getLevel();
                if (level<0) incomplete=true;
                if (level>254) out->truncated=true;
            }
            if ((it->manufacturerData && it->manufacturerData->stringID.size()>=sizeof(out->items[i].manufacturer)) ||
                (it->materialData && it->materialData->stringID.size()>=sizeof(out->items[i].material)))
                out->truncated=true;
            // Re-read provenance inside this outer fault boundary: the shared
            // publisher helper intentionally swallows faults for production.
            const char* maker=it->manufacturerData ? it->manufacturerData->stringID.c_str() : "";
            const char* material=it->materialData ? it->materialData->stringID.c_str() : "";
            if (strcmp(maker,out->items[i].manufacturer) || strcmp(material,out->items[i].material))
                incomplete=true;
            const char* texts[3]={gd->stringID.c_str(),maker,material};
            for (unsigned int t=0;t<3;++t)
                if (strpbrk(texts[t],"'\\\r\n")) incomplete=true;
        }
        out->complete=out->readable && !incomplete && !out->truncated;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out->readable=false;
        out->complete=false;
    }
}
#endif

// SEH-guarded: find an item template by stringID within its itemType category.
// External linkage (EngineInternal.h): the spawn/combat TU's limb-item mint shares it.
GameData* findItemTemplateImpl(GameWorld* gw, const char* sid, unsigned int typeCat) {
    if (!gw || !g_getDataOfTypeFn || !sid || !sid[0]) return 0;
    __try {
        g_dataScratch.clear();
        g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, (itemType)typeCat);
        unsigned int n = g_dataScratch.size();
        for (unsigned int i = 0; i < n; ++i) {
            GameData* gd = g_dataScratch[i];
            if (gd && strcmp(gd->stringID.c_str(), sid) == 0) return gd;
        }
        static int dbg = -1;
        if (dbg < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); dbg = (e && e[0] == '1') ? 1 : 0; }
        if (dbg) {
            char b[200];
            _snprintf(b, sizeof(b) - 1, "[tmpl] MISS sid='%s' type=%u scanned=%u sample0='%s'",
                sid, typeCat, n, (n > 0 && g_dataScratch[0]) ? g_dataScratch[0]->stringID.c_str() : "(none)");
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return 0;
}

// The material spec is a WEAPON-ONLY argument, and MEASURED to be so. Because
// fillItemProvenance captures materialData for every item type while this lookup only ever
// searched MATERIAL_SPECS_WEAPON, it looked like armour was being rebuilt material-less by
// a category bug. Resolving armour materials under MATERIAL_SPECS_CLOTHING / MATERIAL_SPEC
// and passing them here does resolve them - and produces an item for which isGear() returns
// NULL, i.e. not gear at all, so the rebuilt piece has no craft level, no resistances and
// cannot be worn. The same call with a null material and an explicit level yields a proper
// Gear (that is how mintGradedGearForTest works). So this slot is not "the material" in the
// non-weapon shape, null is the correct value for it, and there was no category bug.
static GameData* findMaterialSpec(GameWorld* gw, const char* sid, unsigned int typeCat) {
    if (!sid || !sid[0]) return 0;
    if ((itemType)typeCat != WEAPON) return 0;
    return findItemTemplateImpl(gw, sid, (unsigned int)MATERIAL_SPECS_WEAPON);
}

// SEH-guarded: a generic WEAPON_MANUFACTURER GameData for weapon fabrication when the
// wire carried no manufacturer sid (spike 451: the manufacturer record is the REQUIRED
// first arg of a weapon createItem - without one the weapon cannot fabricate at all,
// so a generic maker beats a lost weapon). First enumerated record, cached per session.
// External linkage (Phase 5e): declared in EngineInternal.h so the weapon-mint probes
// (now in EngineProbe.cpp) can reuse it.
GameData* fallbackWeaponManufacturer(GameWorld* gw) {
    static GameData* cached = 0;
    if (cached) return cached;
    if (!gw || !g_getDataOfTypeFn) return 0;
    __try {
        g_dataScratch.clear();
        g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, WEAPON_MANUFACTURER);
        if (g_dataScratch.size() > 0) cached = g_dataScratch[0];
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return cached;
}

typedef GameData* (__fastcall* RecordBySidFn)(GameDataContainer*, const std::string&);
static GameData* recordBySidSeh(GameWorld* gw, const std::string& sid, RecordBySidFn get) {
    __try { return gw && get ? get(&gw->gamedata,sid) : 0; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static GameData* recordBySid(GameWorld* gw, const char* sid) {
    if (!sid || !sid[0]) return 0;
    static RecordBySidFn get=(RecordBySidFn)KenshiLib::GetRealAddress(
        static_cast<GameData* (GameDataContainer::*)(const std::string&)>(&GameDataContainer::getData));
    return recordBySidSeh(gw,std::string(sid),get);
}


// Native by-value hand construction needs C++ unwinding outside the SEH caller.
static Item* constructExactSword(GameData* base, GameData* maker, GameData* material,
                                 const hand& handle, int level) {
    return new Sword(base, maker, material, handle, level);
}
// createItem/the exact Sword constructor accept a detached, empty hand.
// Inventory placement does not register it. copyItem is the SDK's native
// creation path that also allocates a live item handle; keep its prototype
// detached and scoped, rather than inserting an unresolvable item into stock.
static Item* registerFabricatedItem(RootObjectFactory* factory,Item* item) {
    std::auto_ptr<Item> prototype(item);
    unsigned int actual[5];
    if (readObjectHand(item,actual) && resolveObjectByHand(actual)==item)
        return prototype.release();
    return factory->copyItem(prototype.get());
}
// Create registered native items off-inventory so layout can be validated before mutation.
static Item* fabricateItem(GameWorld* gw, const char* sid, unsigned int typeCat,
                           int qualityBucket, const char* manufacturer,
                           const char* material, unsigned char level) {
    if (!gw || !gw->theFactory || !g_createItemFn || !sid) return 0;
    static int dbg = -1;
    if (dbg < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); dbg = (e && e[0] == '1') ? 1 : 0; }
    __try {
        GameData* tmpl = findItemTemplateImpl(gw, sid, typeCat);
        if (!tmpl) { if (dbg) coop::logLine("[mk] tmpl-null"); return 0; }
        // Blueprint research and ordinary trade-item provenance use these same
        // native fields; they are not restricted to weapon manufacturers/materials.
        GameData* man=recordBySid(gw,manufacturer);
        GameData* mat=recordBySid(gw,material);
        if ((manufacturer && manufacturer[0] && !man) ||
            (material && material[0] && !mat)) return 0;
        // Condition and native craft level are independent. The procedural weapon
        // factory selects level from the manufacturer's material/model list and
        // ignores levelOverride in its weapon branch. For a known wire level,
        // construct the native Sword directly with the Ogre allocator. Its
        // detached handle is registered through the native copy path below.
        // Unknown levels retain native procedural generation.
        static int lvlOn = -1;
        if (lvlOn < 0) { const char* e = getenv("KENSHICOOP_GEAR_LEVEL"); lvlOn = (e && e[0] == '0') ? 0 : 1; }
        int gradeLevel = -1; // -1 = "no wire grade": use the per-branch engine default
        if (lvlOn && level != GRADE_NA) gradeLevel = (int)level;
        Item* it = 0;
        if ((itemType)typeCat == WEAPON) {
            // KENSHICOOP_WEAPON_FAB=0: escape hatch back to the pre-spike-451 behaviour
            // (weapons never fabricate - conservation-only gear sync). Covers EVERY
            // weapon-fabrication site at once: reconcile CREATE, xfer shortfall, probes.
            static int fabOn = -1;
            if (fabOn < 0) { const char* e = getenv("KENSHICOOP_WEAPON_FAB"); fabOn = (e && e[0] == '0') ? 0 : 1; }
            if (!fabOn) {
                if (dbg) coop::logLine("[mk] weapon-fab disabled (KENSHICOOP_WEAPON_FAB=0)");
                return 0;
            }
            // The procedural weapon factory takes manufacturer FIRST and template
            // THIRD. An exact native constructor instead takes template FIRST.
            if (!man) man = fallbackWeaponManufacturer(gw);
            if (man) {
                char wb[sizeof(hand) + 16];
                memset(wb, 0, sizeof(wb));
                hand* wh = reinterpret_cast<hand*>(wb);
                g_handCtorFn(wh, 0, 0, NULL_ITEM, 0, 0);
                if (gradeLevel >= 0)
                    it = constructExactSword(tmpl, man, mat, *wh, gradeLevel);
                else
                    it = g_createItemFn(gw->theFactory, man, wh, tmpl, mat, 0, 0);
            } else if (dbg) {
                coop::logLine("[mk] weapon manufacturer unresolved (no provenance, no fallback)");
            }
        } else {
            char buf[sizeof(hand) + 16];
            memset(buf, 0, sizeof(buf));
            hand* h = reinterpret_cast<hand*>(buf);
            g_handCtorFn(h, 0, 0, (itemType)typeCat, 0, 0);
            // Native factory makes a BlueprintItem from RESEARCH, not from
            // the shared BLUEPRINT_ITEM display template.
            GameData* recipe=(man && man->type==RESEARCH) ? man : tmpl;
            it = g_createItemFn(gw->theFactory, recipe, h, 0, 0, gradeLevel, 0);
            if (it) {
                // Null means native fabrication without a supplied snapshot.
                // An explicit wire string (including empty) restores provenance.
                if (manufacturer) it->manufacturerData=man;
                if (material) it->materialData=mat;
            }
        }
        if (!it) { if (dbg) { char b[140]; _snprintf(b,sizeof(b)-1,"[mk] createItem-null sid='%s' type=%u man=%d mat=%d",sid,typeCat,man?1:0,mat?1:0); b[sizeof(b)-1]='\0'; coop::logLine(b);} return 0; }
        if (qualityBucket > 0) it->quality = (float)qualityBucket / 100.0f;
        return registerFabricatedItem(gw->theFactory,it);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (dbg) coop::logLine("[mk] SEH-except");
        return 0;
    }
}
Item* fabricateEnvironmentItem(GameWorld* gw,const InvItemEntry& item) {
    return fabricateItem(gw,item.stringID,item.itemType,item.quality,
                         item.manufacturer,item.material,item.level);
}

bool createItemAndAdd(GameWorld* gw, Inventory* inv, const char* sid,
                      unsigned int typeCat, int qty, int qualityBucket, bool equip,
                      const char* manufacturer, const char* material,
                      unsigned char level) {
    if (!inv || qty<=0) return false;
    Item* it=fabricateItem(gw,sid,typeCat,qualityBucket,manufacturer,material,level);
    if (!it) return false;
    __try {
        if (!inv->tryAddItem(it,qty)) return false;
        if (equip && g_equipItemFn) g_equipItemFn(inv,it);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

namespace {

// SEH-guarded: remove up to `qty` units of (sid, typeCat, equipped) by walking the
// captured stacks. removeItemAutoDestroy frees the stack, so items[i] is never
// touched again. `wantEquipped` keeps loose and worn copies of the same item distinct
// (so unequipping/dropping a worn item doesn't accidentally remove the loose one).
int removeByKey(Inventory* inv, Item** items, InvItemEntry* meta, unsigned int n,
                const char* sid, unsigned int typeCat, const char* manufacturer,
                const char* material, int qty, int wantEquipped) {
    if (!inv || !items || !meta || !sid || qty <= 0) return 0;
    int removed = 0;
    __try {
        for (unsigned int i = 0; i < n && removed < qty; ++i) {
            if (!itemPtrLive(items[i])) continue;
            if (meta[i].itemType != typeCat) continue;
            if ((int)meta[i].equipped != wantEquipped) continue;
            if (strcmp(meta[i].stringID, sid) != 0) continue;
            if ((manufacturer && strcmp(meta[i].manufacturer,manufacturer)!=0) ||
                (material && strcmp(meta[i].material,material)!=0)) continue;
            int have = meta[i].quantity; if (have < 1) have = 1;
            int take = qty - removed; if (take > have) take = have;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
            const char* previousOrigin=beginNativeWorldItemWorkOrigin("inventory_remove_by_key");
            __try {
#endif
            inv->removeItemAutoDestroy(items[i], take); // virtual; destroys the stack
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
            } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
            removed += take;
            meta[i].quantity-=take;
            if (meta[i].quantity==0) items[i]=0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return removed;
    }
    return removed;
}

// SEH-guarded: EQUIP an item the container ALREADY holds loose (move loose -> slot).
// Unlike createItemAndAdd(equip=true) - which fabricates a blank-handle item that the
// engine discards within a tick (d25) - this equips a REAL, already-resolved item, so it
// PERSISTS. This is what makes the re-equip (up) path replicate. Returns 1 on success.
int equipExisting(Inventory* inv, Item* it) {
    if (!inv || !it || !g_equipItemFn) return 0;
    __try {
        return g_equipItemFn(inv, it) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// SEH-guarded: UNEQUIP a worn item back to loose inventory (move slot -> loose) WITHOUT
// destroying it, so its identity/quality survive for a later re-equip. removeItemDontDestroy
// detaches it from its equip section; then we place it into a LOOSE (non-equip) storage
// section DIRECTLY - the inventory-level add (tryAddItem) auto-routes an equippable item
// straight back into its slot (re-equipping the thing we just took off), so we must target
// a loose section's own addItem to keep it off. Returns 1 on success.
int unequipToLoose(Inventory* inv, Item* it) {
    if (!inv || !it) return 0;
    __try {
        Item* taken = inv->removeItemDontDestroy_returnsItem(it, 1, false); // virtual
        if (!taken) return 0;
        GameData* gd = taken->getGameData();
        if (g_getSectionsFn) {
            lektor<InventorySection*>* secs = g_getSectionsFn(inv);
            unsigned int ns = secs ? secs->size() : 0;
            for (unsigned int s = 0; s < ns; ++s) {
                InventorySection* sec = (*secs)[s];
                if (!sec || sec->isAnEquippedItemSection || sec->containerSlot) continue;
                if (gd && !sec->hasRoomForItem(gd, 1)) continue;  // virtual
                if (sec->addItem(taken, 1)) return 1;             // virtual; loose placement
            }
        }
        // Fallback: generic add (may re-equip, but never leak the item).
        return inv->tryAddItem(taken, 1) ? 1 : 0;                 // virtual
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

// SEH-guarded: ensure a WORN weapon of (sid,type) sits in the weapon section whose name
// hashes to wantSection. The two weapon slots ('hip'=Weapon II, 'back'=Weapon I) share
// AttachSlot ATTACH_WEAPON, so equipItem auto-routes to a default slot - it cannot honour
// the author's slot choice. This moves the REAL worn item between the two weapon sections
// (detach + section-level addItem, the same direct placement unequipToLoose uses) so the
// peer mirrors Weapon I vs II. No-op unless wantSection names an EXISTING weapon section,
// the item is worn in a DIFFERENT weapon section, and the target slot doesn't already hold
// it. Armour is never touched (its sections are unique per slot, so they never mismatch).
// Returns 1 if it moved an item, else 0.
int correctWeaponSlot(Inventory* inv, const char* sid, unsigned int type,
                      unsigned short wantSection) {
    if (!inv || !sid || !sid[0] || wantSection == 0 || !g_getSectionsFn) return 0;
    __try {
        lektor<InventorySection*>* secs = g_getSectionsFn(inv);
        unsigned int ns = secs ? secs->size() : 0;
        InventorySection* target = 0;
        Item* srcItem = 0;
        for (unsigned int s = 0; s < ns; ++s) {
            InventorySection* sec = (*secs)[s];
            if (!sec || !sec->isAnEquippedItemSection) continue;
            if ((unsigned int)sec->limitedSlot != (unsigned int)ATTACH_WEAPON) continue;
            unsigned short h = sectionNameHash(sec->name.c_str());
            const Ogre::vector<InventorySection::SectionItem>::type& its = sec->items;
            unsigned int ni = (unsigned int)its.size();
            Item* found = 0;
            for (unsigned int i = 0; i < ni; ++i) {
                Item* it = its[i].item; if (!it) continue;
                GameData* gd = it->getGameData(); if (!gd) continue;
                if ((unsigned int)gd->type != type) continue;
                if (strcmp(gd->stringID.c_str(), sid) != 0) continue;
                found = it; break;
            }
            if (h == wantSection) {
                target = sec;
                if (found) return 0;            // already in the desired slot - nothing to do
            } else if (found && !srcItem) {
                srcItem = found;                // worn in the OTHER weapon slot - candidate to move
            }
        }
        if (!target || !srcItem) return 0;       // target slot unknown, or item not worn elsewhere
        Item* taken = inv->removeItemDontDestroy_returnsItem(srcItem, 1, false); // virtual
        if (!taken) return 0;
        if (target->addItem(taken, 1)) return 1;                  // virtual: direct slot placement
        // Targeted placement failed - re-equip generically so the weapon is never leaked.
        if (g_equipItemFn) g_equipItemFn(inv, taken);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

} // namespace

bool containerInventoryAvailable(const unsigned int cHand[5]) {
    return transactionInventory(cHand)!=0;
}

unsigned int captureContainerContents(GameWorld* gw, const unsigned int cHand[5],
                                      InvItemEntry* out, unsigned int maxOut,
                                      unsigned int* outHash, bool* outTruncated,
                                      bool includeNested) {
    if (outHash) *outHash = 0;
    if (outTruncated) *outTruncated = false;
    if (!gw || !out || maxOut == 0) return 0;
    Inventory* inv = transactionInventory(cHand);
    if (!inv) return 0;
    unsigned int n = readInvItems(inv, out, 0, maxOut, outTruncated, includeNested);
    if (outHash) {
        unsigned int h = 0;
        for (unsigned int i = 0; i < n; ++i) h += invEntryHash(out[i]);
        *outHash = h; // 0 == empty container (a meaningful, distinct fingerprint)
    }
    return n;
}

static bool sameStockItem(const InvItemEntry& a, const InvItemEntry& b) {
    return a.itemType==b.itemType && a.quality==b.quality && a.level==b.level &&
        a.locked==b.locked && strcmp(a.stringID,b.stringID)==0 &&
        strcmp(a.manufacturer,b.manufacturer)==0 && strcmp(a.material,b.material)==0;
}

// Complete stock uses the host's physical stacks and positions, not greedy packing.
// Reuse native items and validate every rectangle before detaching anything.
static bool applyStockLayout(GameWorld* gw, Inventory* inv,
                             const InvItemEntry* desired, unsigned int count,
                             const InvItemEntry* cur, Item** curItems, unsigned int ncur) {
    if (count>INV_SNAPSHOT_ITEMS_MAX || ncur>INV_SNAPSHOT_ITEMS_MAX) return false;
    static Item* placed[INV_SNAPSHOT_ITEMS_MAX];
    static InventorySection* sections[INV_SNAPSHOT_ITEMS_MAX];
    static bool reused[INV_SNAPSHOT_ITEMS_MAX],used[INV_SNAPSHOT_ITEMS_MAX];
    memset(placed,0,count*sizeof(placed[0])); memset(sections,0,count*sizeof(sections[0]));
    memset(reused,0,count*sizeof(reused[0])); memset(used,0,ncur*sizeof(used[0]));
    bool changed=count!=ncur;
    bool valid=true;
    // Snapshot relocation is not a mouse drag or a new transfer intent.
    const bool vetoSaved=g_invVetoSuspend;
    g_invVetoSuspend=true;
    __try {
        lektor<InventorySection*>* all=g_getSectionsFn(inv);
        for (unsigned int i=0; i<count && valid; ++i) {
            const InvItemEntry& e=desired[i];
            if (e.equipped || !e.gridSection || !e.quantity) { valid=false; break; }
            for (unsigned int s=0; all && s<all->size(); ++s) {
                InventorySection* sec=(*all)[s];
                if (sec && !sec->isAnEquippedItemSection &&
                    sectionNameHash(sec->name.c_str())==e.gridSection) {
                    sections[i]=sec; break;
                }
            }
            if (!sections[i]) { valid=false; break; }
            for (unsigned int j=0; j<ncur; ++j) {
                if (!used[j] && !cur[j].equipped && sameStockItem(e,cur[j])) {
                    placed[i]=curItems[j]; reused[i]=true; used[j]=true;
                    if (e.quantity!=cur[j].quantity || e.gridSection!=cur[j].gridSection ||
                        e.gridX!=cur[j].gridX || e.gridY!=cur[j].gridY) changed=true;
                    break;
                }
            }
            if (!placed[i]) {
                changed=true;
                placed[i]=fabricateItem(gw,e.stringID,e.itemType,e.quality,
                                        e.manufacturer,e.material,e.level);
            }
            Item* it=placed[i];
            InventorySection* sec=sections[i];
            if (!it || it->itemWidth<=0 || it->itemHeight<=0 ||
                e.gridX+it->itemWidth>sec->width || e.gridY+it->itemHeight>sec->height ||
                (e.quantity>1 && e.quantity>it->isStackable(sec))) { valid=false; break; }
            for (unsigned int j=0; j<i; ++j) {
                if (sections[j]!=sec) continue;
                if (e.gridX<desired[j].gridX+placed[j]->itemWidth &&
                    desired[j].gridX<e.gridX+it->itemWidth &&
                    e.gridY<desired[j].gridY+placed[j]->itemHeight &&
                    desired[j].gridY<e.gridY+it->itemHeight) { valid=false; break; }
            }
        }
        if (valid && changed) {
            for (unsigned int j=0; j<ncur; ++j) {
                if (used[j]) {
                    if (inv->removeItemDontDestroy_returnsItem(curItems[j],cur[j].quantity,false)
                        !=curItems[j]) { valid=false; break; }
                } else {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                    const char* previousOrigin=beginNativeWorldItemWorkOrigin("inventory_stock_layout_remove");
                    __try {
#endif
                    inv->removeItemAutoDestroy(curItems[j],cur[j].quantity);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                    } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
                }
            }
            if (valid) for (unsigned int i=0; i<count; ++i) {
                placed[i]->quantity=desired[i].quantity;
                sections[i]->_addItem(placed[i],desired[i].gridX,desired[i].gridY);
                if (!inv->hasItem(placed[i])) { valid=false; break; }
                placed[i]=0; // native section callback owns it now
            }
            inventoryGuiRefresh(inv);
        }
        for (unsigned int i=0; i<count; ++i) {
            if (placed[i] && !reused[i]) {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                const char* previousOrigin=beginNativeWorldItemWorkOrigin("inventory_rejected_stock_staging_destroy");
                __try {
#endif
                g_destroyObjFn(gw,placed[i],false,"coop-stock-staging");
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { valid=false; }
    g_invVetoSuspend=vetoSaved;
    if (!valid) coop::logLine("[stock] native layout could not be applied");
    return valid && changed;
}

// The reconcile itself, against ONE inventory. Split out from applyContainerContents so the
// same logic can be pointed at a nested container's private inventory (a worn backpack's
// 'backpack_content'), which is the only way a bagged item can be placed back INSIDE the bag
// rather than merely somewhere on the character. Nothing in here needs the owner's hand.
static bool reconcileInventory(GameWorld* gw, Inventory* inv,
                             const InvItemEntry* items, unsigned int count,
                             bool truncated) {
    if (!gw || !inv || count>INV_SNAPSHOT_ITEMS_MAX || (count && !items)) return false;

    // Snapshot current contents (with parallel Item* for removal). If OUR OWN read
    // overflowed, `cur` undercounts what we hold, so every apparent shortfall might be an
    // item we simply did not look at - creating against that mints duplicates. Treat a
    // truncated local read as "cannot create" the same way a truncated desired list means
    // "cannot delete": for a container neither side can fully describe, the reconcile
    // degrades to moves only rather than guessing in either direction.
    const unsigned int MAXC = INV_SNAPSHOT_ITEMS_MAX;
    static InvItemEntry cur[INV_SNAPSHOT_ITEMS_MAX];
    static Item* curItems[INV_SNAPSHOT_ITEMS_MAX];
    bool curTruncated = false;
    unsigned int ncur = readInvItems(inv, cur, curItems, MAXC, &curTruncated);
    if (inv->owner && inv->owner->getDataType()==BUILDING && !truncated &&
        !curTruncated && count<=INV_SNAPSHOT_ITEMS_MAX && g_getSectionsFn && g_destroyObjFn) {
        if (inventoryGuiOpen(inv) && !g_invGuiRefreshFn) return false;
        return applyStockLayout(gw,inv,items,count,cur,curItems,ncur);
    }

    // Group by template AND native provenance, tracking the EQUIPPED vs LOOSE
    // split separately. A change in the split while the group's TOTAL count is
    // unchanged is an in-place MOVE (equip/unequip an existing item): we transition the
    // REAL item rather than destroy+recreate, so (a) identity/quality survive and (b) the
    // equip PERSISTS - fabricated blank-handle equips are discarded by the engine (d25),
    // which is why the re-equip (up) path used to vanish. Only a genuine total-count
    // change creates (loose) or destroys items. Counts are tiny, so O(k^2) PODs is fine
    // (SEH-safe: engine mutation is confined to the equip/unequip/create/remove helpers).
    struct Grp {
        char sid[48]; unsigned int type;
        int desiredEq, desiredLoose, curEq, curLoose; int qualEq, qualLoose;
        // Craft grade per equip state (protocol 51), so a rebuilt piece is minted at the
        // author's grade instead of the factory default. GRADE_NA = the author had none.
        unsigned char lvlEq, lvlLoose;
        char manufacturer[48]; char material[48]; // weapon provenance (needed to recreate)
    };
    static Grp g[INV_SNAPSHOT_ITEMS_MAX*2];
    unsigned int ng = 0;
    for (unsigned int i = 0; i < count; ++i) {
        unsigned int j = 0;
        for (; j < ng; ++j)
            if (g[j].type == items[i].itemType && strcmp(g[j].sid, items[i].stringID) == 0 &&
                strcmp(g[j].manufacturer,items[i].manufacturer)==0 &&
                strcmp(g[j].material,items[i].material)==0) break;
        if (j == ng && ng < INV_SNAPSHOT_ITEMS_MAX*2) {
            memset(&g[ng], 0, sizeof(Grp));
            g[ng].lvlEq = g[ng].lvlLoose = GRADE_NA; // 0 would mean "mint at level 0"
            strncpy(g[ng].sid, items[i].stringID, sizeof(g[ng].sid) - 1);
            g[ng].type = items[i].itemType; j = ng; ++ng;
        }
        if (j < ng) {
            int q = (items[i].quantity < 1) ? 1 : items[i].quantity;
            if (items[i].equipped) { g[j].desiredEq += q; g[j].qualEq = items[i].quality; g[j].lvlEq = items[i].level; }
            else                   { g[j].desiredLoose += q; g[j].qualLoose = items[i].quality; g[j].lvlLoose = items[i].level; }
            // Immutable provenance distinguishes otherwise identical templates,
            // including different research blueprints.
            if (!g[j].manufacturer[0] && items[i].manufacturer[0])
                strncpy(g[j].manufacturer, items[i].manufacturer, sizeof(g[j].manufacturer) - 1);
            if (!g[j].material[0] && items[i].material[0])
                strncpy(g[j].material, items[i].material, sizeof(g[j].material) - 1);
        }
    }
    for (unsigned int i = 0; i < ncur; ++i) {
        unsigned int j = 0;
        for (; j < ng; ++j)
            if (g[j].type == cur[i].itemType && strcmp(g[j].sid, cur[i].stringID) == 0 &&
                strcmp(g[j].manufacturer,cur[i].manufacturer)==0 &&
                strcmp(g[j].material,cur[i].material)==0) break;
        if (j == ng && ng < INV_SNAPSHOT_ITEMS_MAX*2) {
            memset(&g[ng], 0, sizeof(Grp));
            g[ng].lvlEq = g[ng].lvlLoose = GRADE_NA; // 0 would mean "mint at level 0"
            strncpy(g[ng].sid, cur[i].stringID, sizeof(g[ng].sid) - 1);
            strncpy(g[ng].manufacturer,cur[i].manufacturer,sizeof(g[ng].manufacturer)-1);
            strncpy(g[ng].material,cur[i].material,sizeof(g[ng].material)-1);
            g[ng].type = cur[i].itemType; j = ng; ++ng;
        }
        if (j < ng) {
            int q = (cur[i].quantity < 1) ? 1 : cur[i].quantity;
            if (cur[i].equipped) g[j].curEq += q; else g[j].curLoose += q;
        }
    }

    static int dbg = -1;
    if (dbg < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); dbg = (e && e[0] == '1') ? 1 : 0; }

    // Destroying a stack that an OPEN panel still lists is the loot crash (see
    // inventoryGuiOpen). Read the window state ONCE, up front: the loop below must
    // not change its mind about it half way through a container.
    const bool guiOpen = inventoryGuiOpen(inv);
    // Can the panel's icons be rebuilt after we mutate? If yes the reconcile runs
    // in FULL and loot changes show up live on the other screen; if not it stays
    // additive-only - which is what shipped from 0.1.2 and is exactly why taking
    // an item did not appear on the other side until the window was reopened.
    const bool canRefreshGui = guiOpen && (g_invGuiRefreshFn != 0);

    bool changed = false;
    for (unsigned int k = 0; k < ng; ++k) {
        if (dbg) {
            char b[200];
            _snprintf(b, sizeof(b) - 1,
                "[recon] grp type=%u sid='%s' desire(eq=%d,loose=%d) cur(eq=%d,loose=%d)",
                g[k].type, g[k].sid, g[k].desiredEq, g[k].desiredLoose, g[k].curEq, g[k].curLoose);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        // 1) MOVE UP: equip an existing LOOSE copy when we need more worn AND have loose
        //    to spare. Equipping a real item persists (unlike a fabricated one).
        int upMoves;
        { int needEq = g[k].desiredEq - g[k].curEq, surpLoose = g[k].curLoose - g[k].desiredLoose;
          upMoves = (needEq < surpLoose) ? needEq : surpLoose; if (upMoves < 0) upMoves = 0; }
        for (int m = 0; m < upMoves; ++m) {
            int f = -1;
            for (unsigned int i = 0; i < ncur; ++i) {
                if (!curItems[i] || cur[i].equipped || cur[i].itemType != g[k].type) continue;
                if (strcmp(cur[i].stringID, g[k].sid) != 0) continue;
                if (strcmp(cur[i].manufacturer,g[k].manufacturer)!=0 ||
                    strcmp(cur[i].material,g[k].material)!=0) continue;
                f = (int)i; break;
            }
            int ok = (f < 0) ? -1 : equipExisting(inv, curItems[f]);
            if (dbg) { char b[96]; _snprintf(b, sizeof(b)-1, "[recon]   MOVE-UP f=%d ok=%d", f, ok); b[sizeof(b)-1]='\0'; coop::logLine(b); }
            if (f < 0 || !ok) break;
            curItems[f] = 0;                 // consumed: now worn, not loose
            g[k].curLoose--; g[k].curEq++; changed = true;
        }
        // 2) MOVE DOWN: unequip an existing WORN copy to loose (preserve it) when we need
        //    more loose AND have worn to spare.
        int downMoves;
        { int needLoose = g[k].desiredLoose - g[k].curLoose, surpEq = g[k].curEq - g[k].desiredEq;
          downMoves = (needLoose < surpEq) ? needLoose : surpEq; if (downMoves < 0) downMoves = 0; }
        for (int m = 0; m < downMoves; ++m) {
            int f = -1;
            for (unsigned int i = 0; i < ncur; ++i) {
                if (!curItems[i] || !cur[i].equipped || cur[i].itemType != g[k].type) continue;
                if (strcmp(cur[i].stringID, g[k].sid) != 0) continue;
                if (strcmp(cur[i].manufacturer,g[k].manufacturer)!=0 ||
                    strcmp(cur[i].material,g[k].material)!=0) continue;
                f = (int)i; break;
            }
            int ok = (f < 0) ? -1 : unequipToLoose(inv, curItems[f]);
            if (dbg) { char b[96]; _snprintf(b, sizeof(b)-1, "[recon]   MOVE-DOWN f=%d ok=%d", f, ok); b[sizeof(b)-1]='\0'; coop::logLine(b); }
            if (f < 0 || !ok) break;
            curItems[f] = 0;                 // consumed: now loose, not worn
            g[k].curEq--; g[k].curLoose++; changed = true;
        }
        // 3) RESIDUAL REMOVE (genuine removals; destroy surplus). Moved items were nulled
        //    in curItems above, so removeByKey won't touch them.
        //    SKIPPED ENTIRELY when the desired list is TRUNCATED: an incomplete snapshot
        //    cannot distinguish "the author no longer has this" from "it didn't fit on the
        //    wire", and guessing wrong destroys the peer's items for good. Additive-only
        //    leaves the two containers diverged (recoverable) instead of losing gear.
        if (truncated || curTruncated) {
            if (dbg) { char b[180]; _snprintf(b, sizeof(b) - 1,
                "[recon]   REMOVE-SKIP (truncated desired=%d local=%d) sid='%s' surplusLoose=%d surplusEq=%d",
                truncated ? 1 : 0, curTruncated ? 1 : 0,
                g[k].sid, g[k].curLoose - g[k].desiredLoose, g[k].curEq - g[k].desiredEq);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
            continue;
        }
        //    SKIPPED while a PANEL is open on this container. removeItemAutoDestroy frees a
        //    stack the window still holds an InventoryIcon for, and the engine repaints that
        //    icon on the RENDER thread - a use-after-free none of our __except frames are on
        //    the stack for. Callers that can retry (applyInventories defers the whole
        //    snapshot and re-runs it when the window closes) make this a delay; a caller that
        //    cannot degrades to additive-only, the same recoverable divergence a truncated
        //    snapshot already produces. Never destroy under a live window.
        if (guiOpen && !canRefreshGui &&
            (g[k].curLoose > g[k].desiredLoose || g[k].curEq > g[k].desiredEq)) {
            char b[200]; _snprintf(b, sizeof(b) - 1,
                "[recon]   REMOVE-SKIP-GUI sid='%s' surplusLoose=%d surplusEq=%d (panel open, "
                "no refresh lever; destroying under it is the loot UAF)",
                g[k].sid, g[k].curLoose - g[k].desiredLoose, g[k].curEq - g[k].desiredEq);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            continue;
        }
        if (g[k].curLoose > g[k].desiredLoose) {
            int r = removeByKey(inv, curItems, cur, ncur, g[k].sid, g[k].type,
                            g[k].manufacturer,g[k].material,g[k].curLoose - g[k].desiredLoose, 0);
            if (dbg) { char b[96]; _snprintf(b, sizeof(b)-1, "[recon]   REMOVE-LOOSE n=%d got=%d", g[k].curLoose-g[k].desiredLoose, r); b[sizeof(b)-1]='\0'; coop::logLine(b); }
            if (r > 0) changed = true;
        }
        if (g[k].curEq > g[k].desiredEq) {
            int r = removeByKey(inv, curItems, cur, ncur, g[k].sid, g[k].type,
                            g[k].manufacturer,g[k].material,g[k].curEq - g[k].desiredEq, 1);
            if (dbg) { char b[96]; _snprintf(b, sizeof(b)-1, "[recon]   REMOVE-EQ n=%d got=%d", g[k].curEq-g[k].desiredEq, r); b[sizeof(b)-1]='\0'; coop::logLine(b); }
            if (r > 0) changed = true;
        }
    }
    for (unsigned int k = 0; k < ng; ++k) {
        // 4) RESIDUAL CREATE (genuine additions). ALWAYS create LOOSE - a fabricated loose
        //    item persists, but a fabricated-AND-equipped one is discarded within a tick by
        //    the engine's equipment validation (d25; this is the "picked-up weapon flickers
        //    into slot 1 then vanishes" bug). So any EQUIP shortfall for which we have no
        //    real copy to MOVE-UP is created loose here and equipped on a LATER reconcile
        //    tick: by then the loose copy is a real, established factory item, and MOVE-UP's
        //    equipExisting moves it into its slot persistently (the inv_reequip path).
        //    All removals have already run, so they cannot strip these new items.
        int createLoose = 0;
        if (g[k].desiredLoose > g[k].curLoose) createLoose += g[k].desiredLoose - g[k].curLoose;
        if (g[k].desiredEq    > g[k].curEq)    createLoose += g[k].desiredEq    - g[k].curEq;
        if (createLoose > 0 && curTruncated) {
            if (dbg) { char b[160]; _snprintf(b, sizeof(b) - 1,
                "[recon]   CREATE-SKIP (local truncated) sid='%s' shortfall=%d",
                g[k].sid, createLoose); b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
            createLoose = 0;
        }
        // A complete snapshot includes the bag's children (or explicitly none).
        // applyContainerContents fills them after this top-level creation.
        // An incomplete snapshot cannot safely reconstruct a container.
        if (truncated && isContainerItemType(g[k].type)) createLoose = 0;
        if (createLoose > 0) {
            bool fromEq = (g[k].desiredEq > g[k].curEq);
            int qb = fromEq ? g[k].qualEq : g[k].qualLoose;
            unsigned char lv = fromEq ? g[k].lvlEq : g[k].lvlLoose;
            bool ok = createItemAndAdd(gw, inv, g[k].sid, g[k].type, createLoose, qb, false,
                                       g[k].manufacturer, g[k].material, lv);
            if (dbg) { char b[120]; _snprintf(b, sizeof(b)-1, "[recon]   CREATE-LOOSE n=%d (loose+eqDefer) ok=%d", createLoose, ok?1:0); b[sizeof(b)-1]='\0'; coop::logLine(b); }
            if (ok) changed = true;
        }
    }
    // SLOT-FIDELITY pass (weapons). The count reconcile above equips the right NUMBER of
    // each weapon, but equipItem auto-routes to a default weapon slot, so a weapon the
    // author wears in Weapon I ('back') can land in Weapon II ('hip') on the peer. Both
    // weapon sections share AttachSlot ATTACH_WEAPON (identical `slot`), so we steer by the
    // replicated SECTION hash and move each worn weapon into the slot the author chose.
    for (unsigned int i = 0; i < count; ++i) {
        if (!items[i].equipped || items[i].section == 0) continue;
        if (correctWeaponSlot(inv, items[i].stringID, items[i].itemType, items[i].section)) {
            changed = true;
            if (dbg) { char b[160]; _snprintf(b, sizeof(b)-1,
                "[recon]   SLOT-MOVE sid='%s' -> section=%u", items[i].stringID, items[i].section);
                b[sizeof(b)-1]='\0'; coop::logLine(b); }
        }
    }
    // Rebuild the open panel's icons BEFORE returning to the engine. Every Item*
    // we may have destroyed above is still referenced by an icon until this runs,
    // and the next repaint would walk it on the render thread - the fault that
    // made 0.1.2 defer the whole apply while a window was open. Doing it here, in
    // the same call, means there is no moment where a stale icon is reachable, so
    // loot can change live on both screens instead of only after a reopen.
    if (changed && canRefreshGui) inventoryGuiRefresh(inv);
    return changed;
}

static bool applyToInventory(GameWorld* gw, Inventory* inv,
                             const InvItemEntry* items, unsigned int count,
                             bool truncated) {
    // A native pickup has already detached/split stock but has not chosen its
    // destination. Reconciliation here would repopulate that stock under it.
    if (nativeInventoryCursorActive()) return false;
    // Snapshot moves are not cursor moves. Section-level adds bypass the
    // inventory add hook, so their removals must never enter cursor capture.
    const bool saved = g_invVetoSuspend;
    g_invVetoSuspend = true;
    __try {
        return reconcileInventory(gw, inv, items, count, truncated);
    } __finally {
        g_invVetoSuspend = saved;
    }
}

namespace {
// The private Inventory of the CONTAINER item held at cHand at position `which` in carry
// order (0 = the first one), or 0 when the character carries fewer than which+1 containers.
// The read is top-level by default, so every entry examined here is genuinely this
// character's own - a nested entry would describe a bag's contents, not a bag.
// Caller holds SEH via the public wrappers below.
Inventory* nestedInventoryOf(GameWorld* gw, const unsigned int cHand[5], unsigned int which) {
    if (!gw) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    InvItemEntry cur[INV_ITEMS_MAX];
    Item* curItems[INV_ITEMS_MAX];
    unsigned int n = readInvItems(inv, cur, curItems, INV_ITEMS_MAX, 0);
    unsigned int seen = 0;
    for (unsigned int i = 0; i < n; ++i) {
        if (!curItems[i]) continue;
        Inventory* sub = 0;
        __try { sub = curItems[i]->getInventory(); } __except (EXCEPTION_EXECUTE_HANDLER) { sub = 0; }
        if (!sub || sub == inv) continue;
        if (seen == which) return sub;
        ++seen;
    }
    return 0;
}
} // namespace

// SEH-guarded: how many CONTAINERS the character at cHand carries (worn or loose). The
// two-bag gate needs this to tell "the second bag is not here" apart from "it is here and
// empty" - and same-template bags are exactly the case the apply side can confuse.
int nestedContainerCount(GameWorld* gw, const unsigned int cHand[5]) {
    if (!gw) return -1;
    int total = -1;
    __try {
        RootObject* ro = resolveObjectByHand(cHand);
        if (!ro) return -1;
        Inventory* inv = invOf(ro);
        if (!inv) return -1;
        InvItemEntry cur[INV_ITEMS_MAX];
        Item* curItems[INV_ITEMS_MAX];
        unsigned int n = readInvItems(inv, cur, curItems, INV_ITEMS_MAX, 0);
        total = 0;
        for (unsigned int i = 0; i < n; ++i) {
            if (!curItems[i]) continue;
            Inventory* sub = 0;
            __try { sub = curItems[i]->getInventory(); } __except (EXCEPTION_EXECUTE_HANDLER) { sub = 0; }
            if (sub && sub != inv) ++total;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { total = -1; }
    return total;
}

// SEH-guarded: put `qty` of (sid,type) INSIDE the container the character at cHand carries
// (its worn backpack's private inventory), not merely into the character's own grid. The
// nested-contents gate needs to create exactly the state a player creates by dragging
// something into their bag, and no other primitive can reach that inventory. `which` selects
// among several carried containers in carry order.
int addItemToNestedContainer(GameWorld* gw, const unsigned int cHand[5], const char* sid,
                             unsigned int typeCat, int qty, unsigned int which) {
    if (!gw || !sid || !sid[0] || qty <= 0) return 0;
    int added = 0;
    __try {
        Inventory* sub = nestedInventoryOf(gw, cHand, which);
        if (!sub) return 0;
        if (createItemAndAdd(gw, sub, sid, typeCat, qty, 0, /*equip=*/false)) added = qty;
    } __except (EXCEPTION_EXECUTE_HANDLER) { added = 0; }
    return added;
}

// SEH-guarded: drop `qty` of (sid,type) out of a CARRIED CONTAINER straight onto the ground,
// searching every container the character holds in carry order. This is the reach that
// dropItemFromInventory deliberately lacks - it reads top-level only, because a bagged item
// belongs to a different inventory and must not be counted as this character's loose kit.
//
// The drop MIRROR needs that reach anyway: a peer who hoovers a pile of loot into one character
// overflows the grid, so the engine puts the tail inside the worn backpack. When that character
// later drops such an item, a top-level-only search finds nothing. The former reconstruction
// fallback then minted a duplicate while the saved object remained in the bag.
// Relocating out of the bag conserves the object instead.
int dropItemFromNestedContainer(GameWorld* gw, const unsigned int cHand[5], const char* sid,
                                unsigned int typeCat, int qty, void** outLastDropped) {
    if (outLastDropped) *outLastDropped = 0;
    if (!gw || !sid || !sid[0] || qty <= 0) return 0;
    int dropped = 0;
    __try {
        int bags = nestedContainerCount(gw, cHand);
        for (int which = 0; which >= 0 && which < bags && dropped < qty; ++which) {
            for (;;) {
                // Re-resolve each iteration: dropItem mutates the sub-inventory's item list,
                // so a cached Item* (or Inventory*) could dangle.
                Inventory* sub = nestedInventoryOf(gw, cHand, (unsigned int)which);
                if (!sub) break;
                InvItemEntry cur[INV_ITEMS_MAX];
                Item* curItems[INV_ITEMS_MAX];
                unsigned int n = readInvItems(sub, cur, curItems, INV_ITEMS_MAX, 0);
                Item* victim = 0;
                for (unsigned int i = 0; i < n; ++i) {
                    if (cur[i].itemType != typeCat) continue;
                    if (strcmp(cur[i].stringID, sid) != 0) continue;
                    victim = curItems[i]; break;
                }
                if (!victim) break;
                sub->dropItem(victim);                          // virtual: bag -> ground
                if (outLastDropped) *outLastDropped = victim;    // the now-grounded object
                if (++dropped >= qty) break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return dropped;
}

// SEH-guarded: how many of (sid,type) sit INSIDE the carried container `which` (summed
// quantities). -1 when the character holds no such container, so a gate can tell "the bag is
// not here" apart from "the bag is here and empty" - the difference between an unfinished
// relocation and lost contents.
int countInNestedContainer(GameWorld* gw, const unsigned int cHand[5], const char* sid,
                           unsigned int typeCat, unsigned int which) {
    if (!gw || !sid || !sid[0]) return -1;
    int total = -1;
    __try {
        Inventory* sub = nestedInventoryOf(gw, cHand, which);
        if (!sub) return -1;
        InvItemEntry ent[INV_ITEMS_MAX];
        unsigned int n = readInvItems(sub, ent, 0, INV_ITEMS_MAX, 0);
        total = 0;
        for (unsigned int i = 0; i < n; ++i) {
            if (typeCat != 0 && ent[i].itemType != typeCat) continue;
            if (strcmp(ent[i].stringID, sid) != 0) continue;
            int q = ent[i].quantity; if (q < 1) q = 1;
            total += q;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { total = -1; }
    return total;
}

static bool applyInventoryContents(GameWorld* gw, Inventory* inv,
                                   const InvItemEntry* items, unsigned int count,
                                   bool truncated) {
    if (!gw || !inv || count>INV_SNAPSHOT_ITEMS_MAX || (count && !items)) return false;
    if (nativeInventoryCursorActive()) return false;

    bool changed = false;
    __try {
    // Split the snapshot by its parent reference (protocol 48). The TOP level describes this
    // container; entries with parentIdx > 0 describe what is inside one of those items. They
    // must be reconciled separately or the two would fight: a bagged item counted at the top
    // level looks like a loose item the peer is missing, so the reconcile mints a second copy
    // out on the character and the bag stays empty.
    static InvItemEntry top[INV_SNAPSHOT_ITEMS_MAX];
    static unsigned short topSrcIdx[INV_SNAPSHOT_ITEMS_MAX];
    unsigned int nTop = 0;
    unsigned int nNested = 0;
    for (unsigned int i = 0; i < count && nTop < INV_SNAPSHOT_ITEMS_MAX; ++i) {
        if (items[i].parentIdx != 0) { ++nNested; continue; }
        topSrcIdx[nTop] = (unsigned short)i;
        top[nTop++] = items[i];
    }
    changed = applyToInventory(gw, inv, nTop ? top : 0, nTop, truncated);

    // Re-read AFTER the top-level pass: it may have created or moved the very bag we are about
    // to fill, and a bag identified from the stale read would be the wrong object (or gone).
    static InvItemEntry cur[INV_SNAPSHOT_ITEMS_MAX];
    static Item* curItems[INV_SNAPSHOT_ITEMS_MAX];
    unsigned int ncur = readInvItems(inv, cur, curItems, INV_SNAPSHOT_ITEMS_MAX, 0);

    static int dbg = -1;
    if (dbg < 0) { const char* e = getenv("KENSHICOOP_INV_DUMP"); dbg = (e && e[0] == '1') ? 1 : 0; }

    // Containers already reconciled in this pass. Two bags of the SAME template are otherwise
    // indistinguishable by (sid,type), and a plain first-match rule pointed BOTH parents'
    // contents at whichever we happened to read first: the second apply reconciled away what
    // the first had just placed, and the other bag was never reconciled at all.
    static Inventory* used[INV_SNAPSHOT_ITEMS_MAX];
    unsigned int nUsed = 0;
    unsigned int claimed = 0; // nested entries some parent accounted for

    for (unsigned int t = 0; t < nTop; ++t) {
        if (!isContainerItemType(top[t].itemType)) continue;
        // Gather this parent's children. The wire names the parent by its index in the
        // ORIGINAL entry array, which survives the split via topSrcIdx.
        static InvItemEntry kids[INV_SNAPSHOT_ITEMS_MAX];
        unsigned int nk = 0;
        for (unsigned int i = 0; i < count && nk < INV_SNAPSHOT_ITEMS_MAX; ++i)
            if (items[i].parentIdx == (unsigned short)(topSrcIdx[t] + 1)) kids[nk++] = items[i];
        claimed += nk;

        // Which copy of this template is it, in the SENDER's order? The sender's Nth bag of a
        // template binds to our Nth, so identical bags keep their own contents.
        unsigned int rank = 0;
        for (unsigned int u = 0; u < t; ++u)
            if (top[u].itemType == top[t].itemType &&
                strcmp(top[u].stringID, top[t].stringID) == 0) ++rank;

        // OUR copies of that template, in local carry order. Only an entry that actually owns
        // an inventory qualifies - matching on template alone could hand us a same-sid item
        // that is not a container at all.
        static Inventory* cands[INV_SNAPSHOT_ITEMS_MAX];
        unsigned int ncand = 0;
        for (unsigned int c = 0; c < ncur && ncand < INV_SNAPSHOT_ITEMS_MAX; ++c) {
            if (cur[c].itemType != top[t].itemType) continue;
            if (strcmp(cur[c].stringID, top[t].stringID) != 0) continue;
            if (!curItems[c]) continue;
            Inventory* s = 0;
            __try {
                s = curItems[c]->getInventory();
            } __except (EXCEPTION_EXECUTE_HANDLER) { s = 0; }
            if (s && s != inv) cands[ncand++] = s;
        }
        // Rank-aligned when we can, but NEVER a bag already reconciled this pass: our carry
        // order need not match the sender's, and reconciling one bag against two different
        // desired lists destroys the first list's items.
        Inventory* sub = (rank < ncand) ? cands[rank] : 0;
        for (unsigned int j = 0; j < nUsed; ++j) if (used[j] == sub) { sub = 0; break; }
        if (!sub) {
            for (unsigned int k = 0; k < ncand && !sub; ++k) {
                bool taken = false;
                for (unsigned int j = 0; j < nUsed; ++j) if (used[j] == cands[k]) { taken = true; break; }
                if (!taken) sub = cands[k];
            }
            if (sub && ncand > 1) {
                char b[220]; _snprintf(b, sizeof(b) - 1,
                    "[recon] NESTED-REBIND sid='%s' type=%u rank=%u local=%u (carry order differs "
                    "from the sender's; bound the first bag not already reconciled)",
                    top[t].stringID, top[t].itemType, rank, ncand);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
        }
        if (!sub) {
            // The bag is not here (still relocating over the conservation channel, or this
            // client genuinely lacks it). Its contents are NOT reconciled anywhere else, so
            // say so: silently skipping is how bagged items went missing in the first place.
            char b[220]; _snprintf(b, sizeof(b) - 1,
                "[recon] NESTED-SKIP sid='%s' type=%u kids=%u (no local copy of the container "
                "yet; its contents stay unreconciled until it arrives)",
                top[t].stringID, top[t].itemType, nk);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            continue;
        }
        if (nUsed < INV_SNAPSHOT_ITEMS_MAX) used[nUsed++] = sub;
        if (dbg) { char b[220]; _snprintf(b, sizeof(b) - 1,
            "[recon] NESTED sid='%s' type=%u kids=%u rank=%u local=%u",
            top[t].stringID, top[t].itemType, nk, rank, ncand);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b); }
        if (applyToInventory(gw, sub, kids, nk, truncated)) changed = true;
    }
    // Nested entries no top-level entry claimed. Their parent reference points at nothing we
    // can see, so they are reconciled NOWHERE - the same silent hole as a missing container,
    // and worth the same noise (a mismatched sender/receiver split would show up here).
    if (claimed < nNested) {
        char b[220]; _snprintf(b, sizeof(b) - 1,
            "[recon] NESTED-ORPHAN entries=%u (of %u nested; parentIdx names no top-level item "
            "in this snapshot, so their contents are reconciled nowhere)",
            nNested - claimed, nNested);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return changed;
    }
    return changed;
}

bool applyContainerContents(GameWorld* gw, const unsigned int cHand[5],
                            const InvItemEntry* items, unsigned int count,
                            bool truncated, bool allowLivingNpc) {
    // A shop catalog is a native projection over physical furniture stock.
    // Rewriting it alongside those furniture snapshots creates two writers.
    if (isMerchantInventory(cHand)) return false;
    // Never overwrite a living, standing non-player NPC's personal body
    // inventory from a periodic snapshot: a host shop-catalog snapshot
    // arriving for a minted/unrecognized NPC would strip all worn gear.
    if (!allowLivingNpc && isLivingNonPlayerCharacter(gw, cHand)) return false;
    return applyInventoryContents(gw,transactionInventory(cHand),items,count,truncated);
}

bool captureBagContents(Item* bag, std::vector<InvItemEntry>& contents) {
    contents.clear();
    __try {
        if (!bag || !isContainerItemType((unsigned int)bag->getDataType())) return false;
        Inventory* inv = bag->getInventory();
        if (!inv) return false;
        InvItemEntry items[INV_ITEMS_MAX + 1];
        bool truncated = false;
        unsigned int n = readInvItems(inv, items, 0, INV_ITEMS_MAX + 1, &truncated, true);
        if (truncated || n > INV_ITEMS_MAX) return false;
        contents.assign(items, items + n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool applyTransferredBagContents(GameWorld* gw, Item* bag,
                                  const std::vector<InvItemEntry>& contents) {
    bool saved = g_invVetoSuspend;
    g_invVetoSuspend = true;
    bool valid = false;
    __try {
        if (bag && isContainerItemType((unsigned int)bag->getDataType()) && bag->getInventory()) {
            applyInventoryContents(gw, bag->getInventory(), contents.empty() ? 0 : &contents[0],
                                    (unsigned int)contents.size(), false);
            valid = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    g_invVetoSuspend = saved;
    return valid;
}

// True while ANY inventory panel is open on this container - its own window, or a
// window on a container it carries (an opened backpack is its own panel, and the
// nested reconcile destroys stacks in there too, which is the 5.10 bag surface).
// The replicator asks this BEFORE applying a snapshot so it can defer the whole
// thing rather than half-apply it: a create-now/destroy-later split would leave the
// two sides diverged in a way no later snapshot describes.
bool containerGuiOpen(GameWorld* gw, const unsigned int cHand[5]) {
    if (!gw || !cHand) return false;
    Inventory* inv = transactionInventory(cHand);
    if (!inv) return false;
    if (inventoryGuiOpen(inv)) return true;
    // Carried containers: their private inventories each get their own panel.
    InvItemEntry cur[INV_ITEMS_MAX];
    Item* curItems[INV_ITEMS_MAX];
    unsigned int n = readInvItems(inv, cur, curItems, INV_ITEMS_MAX, 0);
    for (unsigned int i = 0; i < n; ++i) {
        if (!itemPtrLive(curItems[i])) continue;
        Inventory* sub = 0;
        __try { sub = curItems[i]->getInventory(); } __except (EXCEPTION_EXECUTE_HANDLER) { sub = 0; }
        if (!sub || sub == inv) continue;
        if (inventoryGuiOpen(sub)) return true;
    }
    return false;
}

bool containerGuiNeedsDefer(GameWorld* gw, const unsigned int cHand[5]) {
    // With the refresh lever present a live reconcile rebuilds the panel's icons
    // itself, so there is nothing to wait for and loot changes are visible on
    // both screens at once. Without it we are back to the only safe option:
    // leave the container alone until the window closes.
    if (g_invGuiRefreshFn != 0) return false;
    return containerGuiOpen(gw, cHand);
}

namespace {
// Find a "common", general-inventory-friendly item template (stackable trade goods /
// food the player squad's backpack always accepts). Falls back to the first ITEM
// template. Caller holds SEH. Returns the template + writes its itemType category.
GameData* findCommonItemTemplate(GameWorld* gw, unsigned int* outType) {
    if (!gw || !g_getDataOfTypeFn) return 0;
    const char* prefs[] = {
        "iron plate", "copper", "building materials", "raw meat", "dustwich",
        "foodcube", "ration", "rock", "cotton", "fabric"
    };
    const unsigned int np = sizeof(prefs) / sizeof(prefs[0]);
    __try {
        g_dataScratch.clear();
        g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, ITEM);
        unsigned int n = g_dataScratch.size();
        for (unsigned int k = 0; k < np; ++k)
            for (unsigned int i = 0; i < n; ++i) {
                GameData* gd = g_dataScratch[i];
                if (gd && ciContains(gd->name.c_str(), prefs[k])) {
                    if (outType) *outType = (unsigned int)ITEM;
                    return gd;
                }
            }
        for (unsigned int i = 0; i < n; ++i)
            if (g_dataScratch[i]) { if (outType) *outType = (unsigned int)ITEM; return g_dataScratch[i]; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return 0;
}
} // namespace

bool pickInventoryContainer(GameWorld* gw, unsigned int out[5]) {
    if (out) { for (int i = 0; i < 5; ++i) out[i] = 0; }
    if (!gw || !gw->player) return false;
    __try {
        if (gw->player->playerCharacters.size() == 0) return false;
        Character* ld = gw->player->playerCharacters[0];
        if (!ld) return false;
        // v1 anchor: the leader's own inventory - a container that EXISTS in every save
        // (stable character hand, resolves cross-client) and accepts arbitrary items
        // (unlike resource-limited storage buildings). Both setup + resolve agree on it.
        return readObjectHand(static_cast<RootObject*>(ld), out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int addTestItemsToContainer(GameWorld* gw, const unsigned int cHand[5], int qty,
                            char* outStringID, unsigned int outLen) {
    if (outStringID && outLen) outStringID[0] = '\0';
    if (!gw || qty <= 0) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    unsigned int typeCat = 0;
    GameData* gd = findCommonItemTemplate(gw, &typeCat);
    if (!gd) return 0;
    char sid[48]; sid[0] = '\0';
    __try {
        const char* s = gd->stringID.c_str();
        strncpy(sid, s ? s : "", sizeof(sid) - 1); sid[sizeof(sid) - 1] = '\0';
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    if (!sid[0]) return 0;
    if (outStringID && outLen) { strncpy(outStringID, sid, outLen - 1); outStringID[outLen - 1] = '\0'; }
    // createItemAndAdd is SEH-guarded; it re-resolves the template by stringID+type.
    bool ok = createItemAndAdd(gw, inv, sid, typeCat, qty, 0, /*equip=*/false);
    return ok ? qty : 0;
}

int probeAddAnyToContainer(GameWorld* gw, const unsigned int cHand[5], int qty,
                           char* outStringID, unsigned int outLen) {
    if (outStringID && outLen) outStringID[0] = '\0';
    if (!gw || qty <= 0) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    // Storage buildings are usually item-type-LIMITED (run-171231: a Fabric
    // Chest refused the iron-plate sentinel), so walk the common stackables
    // until tryAddItem accepts one. This mirrors the protocol-34 apply path,
    // which only ever fabricates items the AUTHOR's copy of the container
    // already holds - i.e. items the container accepts by definition.
    const char* prefs[] = {
        "iron plate", "copper", "building materials", "raw meat", "dustwich",
        "foodcube", "ration", "rock", "cotton", "fabric"
    };
    const unsigned int np = sizeof(prefs) / sizeof(prefs[0]);
    for (unsigned int k = 0; k < np; ++k) {
        char sid[48]; sid[0] = '\0';
        __try {
            g_dataScratch.clear();
            g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, ITEM);
            unsigned int n = g_dataScratch.size();
            for (unsigned int i = 0; i < n; ++i) {
                GameData* gd = g_dataScratch[i];
                if (gd && ciContains(gd->name.c_str(), prefs[k])) {
                    const char* s = gd->stringID.c_str();
                    strncpy(sid, s ? s : "", sizeof(sid) - 1);
                    sid[sizeof(sid) - 1] = '\0';
                    break;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) { sid[0] = '\0'; }
        if (!sid[0]) continue;
        // createItemAndAdd is SEH-guarded; false = template miss OR the
        // container refused it (type filter) - try the next candidate.
        if (createItemAndAdd(gw, inv, sid, (unsigned int)ITEM, qty, 0,
                             /*equip=*/false)) {
            if (outStringID && outLen) {
                strncpy(outStringID, sid, outLen - 1);
                outStringID[outLen - 1] = '\0';
            }
            return qty;
        }
    }
    return 0;
}

int removeTestItemsFromContainer(GameWorld* gw, const unsigned int cHand[5], int qty) {
    if (!gw || qty <= 0) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    unsigned int typeCat = 0;
    GameData* gd = findCommonItemTemplate(gw, &typeCat);
    if (!gd) return 0;
    char sid[48]; sid[0] = '\0';
    __try {
        const char* s = gd->stringID.c_str();
        strncpy(sid, s ? s : "", sizeof(sid) - 1); sid[sizeof(sid) - 1] = '\0';
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    if (!sid[0]) return 0;
    // Snapshot current contents (with parallel Item* for removal), then remove by key.
    const unsigned int MAXC = 64;
    InvItemEntry cur[64];
    Item* curItems[64];
    unsigned int ncur = readInvItems(inv, cur, curItems, MAXC);
    return removeByKey(inv, curItems, cur, ncur, sid, typeCat, 0, 0, qty, /*wantEquipped=*/0);
}

int commonTestItemSid(GameWorld* gw, char* outSid, unsigned int outLen,
                      unsigned int* outType) {
    if (outSid && outLen) outSid[0] = '\0';
    if (outType) *outType = 0;
    if (!gw || !outSid || outLen == 0) return 0;
    unsigned int typeCat = (unsigned int)ITEM;
    // Both peers may use different languages; template names are localized.
    GameData* gd = findItemTemplateImpl(gw, "42159-gamedata.base", typeCat);
    if (!gd) return 0;
    __try {
        const char* s = gd->stringID.c_str();
        if (!s || !s[0]) return 0;
        strncpy(outSid, s, outLen - 1); outSid[outLen - 1] = '\0';
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    if (outType) *outType = typeCat;
    return 1;
}

int readGearGradeBySid(GameWorld* gw, const unsigned int cHand[5], const char* sid,
                       unsigned int typeCat, int* outBucket, int* outLevel,
                       int* outLevel100) {
    if (outBucket)   *outBucket   = -1;
    if (outLevel)    *outLevel    = -1;
    if (outLevel100) *outLevel100 = -1;
    if (!gw || !sid || !sid[0]) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    const unsigned int MAXC = 64;
    InvItemEntry cur[64];
    Item* curItems[64];
    unsigned int ncur = readInvItems(inv, cur, curItems, MAXC);
    __try {
        for (unsigned int i = 0; i < ncur; ++i) {
            if (!curItems[i]) continue;
            if (cur[i].itemType != typeCat) continue;
            if (strcmp(cur[i].stringID, sid) != 0) continue;
            if (outBucket) *outBucket = (int)cur[i].quality;
            // The craft LEVEL, not the quality float: the wire carries quality and the
            // fabricate path writes it back, so quality agrees across clients by
            // construction. Only getLevel() reveals a copy that was minted at the
            // factory's default grade.
            Gear* g = curItems[i]->isGear();                            // virtual
            if (g) {
                if (outLevel)    *outLevel    = curItems[i]->getLevel(); // virtual
                if (outLevel100) *outLevel100 = g->level_0_100;
            }
            return 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return 0;
}

int addItemsToContainerBySid(GameWorld* gw, const unsigned int cHand[5],
                             const char* sid, unsigned int typeCat, int qty,
                             int qualityBucket, const char* manufacturer,
                             const char* material, unsigned char level) {
    if (!gw || !sid || !sid[0] || qty <= 0) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    bool ok = createItemAndAdd(gw, inv, sid, typeCat, qty, qualityBucket,
                               /*equip=*/false, manufacturer, material, level);
    return ok ? qty : 0;
}

#ifdef KENSHICOOP_HARNESS
Item* holdInventoryBag(GameWorld* gw, const unsigned int source[5], const char* sid) {
    if (!gw || !sid) return 0;
    __try {
        Inventory* inventory = invOf(resolveObjectByHand(source));
        if (!inventory) return 0;
        InvItemEntry rows[INV_ITEMS_MAX]; Item* items[INV_ITEMS_MAX];
        unsigned int count = readInvItems(inventory, rows, items, INV_ITEMS_MAX, 0);
        for (unsigned int i = 0; i < count; ++i)
            if (items[i] && isContainerItemType(rows[i].itemType) &&
                strcmp(rows[i].stringID, sid) == 0)
                return inventory->removeItemDontDestroy_returnsItem(items[i], 1, true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return 0;
}

bool putHeldInventoryBag(GameWorld* gw, const unsigned int destination[5], Item* bag) {
    if (!gw || !bag) return false;
    __try {
        Inventory* inventory = invOf(resolveObjectByHand(destination));
        return inventory && (inventory->tryAddItem(bag, 1) || equipExisting(inventory, bag) != 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

bool inventoryBagHand(GameWorld* gw, const unsigned int carrier[5], unsigned int out[5]) {
    __try {
        Inventory* sub = nestedInventoryOf(gw, carrier, 0);
        return sub && sub->owner && readObjectHand(sub->owner, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}
#endif

int moveItemBetweenContainers(GameWorld* gw, const unsigned int srcHand[5],
                              const unsigned int dstHand[5],
                              const char* sid, unsigned int typeCat, int qty,
                              bool suspendVeto,
                              const std::vector<InvItemEntry>* suppliedBag,
                              std::vector<InvItemEntry>* actualBag,
                              void* exactSourceItem,
                              bool respectReservations) {
    if (!gw || !sid || !sid[0] || qty <= 0) return 0;
    RootObject* srcRo = resolveObjectByHand(srcHand);
    RootObject* dstRo = resolveObjectByHand(dstHand);
    if (!srcRo || !dstRo || srcRo == dstRo) return 0;
    Inventory* src = invOf(srcRo);
    Inventory* dst = invOf(dstRo);
    if (!src || !dst) return 0;
    const unsigned int MAXC = INV_SNAPSHOT_ITEMS_MAX;
    static InvItemEntry cur[INV_SNAPSHOT_ITEMS_MAX];
    static Item* curItems[INV_SNAPSHOT_ITEMS_MAX];
    bool truncatedSource=false;
    unsigned int ncur = readInvItems(src, cur, curItems, MAXC, &truncatedSource, true);
    if (truncatedSource) return 0;
    int moved = 0;
    // Sanctioned sync moves suspend veto/capture, but still respect reservations
    // below unless rollback explicitly opts out. Native UI-like moves leave the
    // hooks active, including their reservation checks.
    bool vetoSav = g_invVetoSuspend; if (suspendVeto) g_invVetoSuspend = true;
    __try {
        // Loose stacks first (the ordinary bag-to-bag drag), then worn copies (the
        // "drag straight out of an equip slot" trade the field report describes).
        for (int pass = 0; pass < 2 && moved < qty; ++pass) {
            for (unsigned int i = 0; i < ncur && moved < qty; ++i) {
                if (!curItems[i]) continue;
                if (exactSourceItem && curItems[i] != exactSourceItem) continue;
                if (cur[i].itemType != typeCat) continue;
                if ((int)cur[i].equipped != pass) continue;
                if (strcmp(cur[i].stringID, sid) != 0) continue;
                int have = cur[i].quantity; if (have < 1) have = 1;
                int take = qty - moved; if (take > have) take = have;
                Inventory* from = src;
                if (cur[i].parentIdx) {
                    unsigned int p = cur[i].parentIdx - 1;
                    if (p >= ncur || !curItems[p]) continue;
                    from = curItems[p]->getInventory();
                    if (!from) continue;
                }
                if (respectReservations && suspendVeto &&
                    transferVerdictPending(from, curItems[i])) continue;
                Item* taken = from->removeItemDontDestroy_returnsItem(curItems[i], take, true);
                if (!taken) continue;
                if (isContainerItemType(typeCat)) {
                    if (suppliedBag && !applyTransferredBagContents(gw, taken, *suppliedBag)) {
                        from->tryAddItem(taken, take);
                        continue;
                    }
                    if (actualBag) captureBagContents(taken, *actualBag);
                }
                bool added = dst->tryAddItem(taken, take);
                if (!added && !isContainerItemType(typeCat)) {
                    static InvItemEntry bags[INV_SNAPSHOT_ITEMS_MAX];
                    static Item* bagItems[INV_SNAPSHOT_ITEMS_MAX];
                    unsigned int nb = readInvItems(dst,bags,bagItems,INV_SNAPSHOT_ITEMS_MAX,0);
                    for (unsigned int b=0;b<nb && !added;++b) {
                        if (!bagItems[b]) continue;
                        Inventory* sub=bagItems[b]->getInventory();
                        if (sub && sub!=dst) added=sub->tryAddItem(taken,take);
                    }
                }
                if (!added && isContainerItemType(typeCat)) added=equipExisting(dst,taken)!=0;
                if (!added) {
                    // Restore the actual object, including contents and its worn slot.
                    g_invVetoSuspend = true;
                    bool restored = cur[i].equipped && equipExisting(from,taken);
                    if (!restored) restored=from->tryAddItem(taken,take);
                    if (!restored) coop::logLine("[xfer] real-item rollback refused");
                    g_invVetoSuspend = vetoSav;
                    return moved;
                }
                curItems[i] = 0; // detached; never touch this stack again
                moved += take;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_invVetoSuspend = vetoSav;
        return moved;
    }
    g_invVetoSuspend = vetoSav;
    return moved;
}

namespace {
struct TransactionHand {
    unsigned int words[5];
    bool operator<(const TransactionHand& other) const {
        for (unsigned int i=0;i<5;++i)
            if (words[i]!=other.words[i]) return words[i]<other.words[i];
        return false;
    }
};
typedef inventory_transaction::Revision TransactionRevision;
std::map<TransactionHand,TransactionRevision> transactionRevisions;
std::map<TransactionHand,TransactionHand> merchantInventoryOwners;
struct MerchantStockRow {
    unsigned int source[5],hand[5],qualityBits,chargeBits,properOwner[5];
    InventorySection* section;
    Item* item;
    Faction* uniform;
    bool unique;
    InvItemEntry metadata;
    bool operator==(const MerchantStockRow& other) const {
        return section==other.section && item==other.item && qualityBits==other.qualityBits &&
            chargeBits==other.chargeBits && unique==other.unique && uniform==other.uniform &&
            !memcmp(source,other.source,sizeof(source)) && !memcmp(hand,other.hand,sizeof(hand)) &&
            !memcmp(properOwner,other.properOwner,sizeof(properOwner)) &&
            !memcmp(&metadata,&other.metadata,sizeof(metadata));
    }
};
struct MerchantStockView {
    ShopTrader* native;
    Inventory* projection;
    bool stockKnown;
    std::vector<MerchantStockRow> stock,observed;
    MerchantStockView():native(0),projection(0),stockKnown(false) {}
};
std::map<TransactionHand,MerchantStockView> merchantViews;
std::set<TransactionHand> inventoryCheckpointsPending;
NativeShopIntent shopIntents[64];
unsigned int shopIntentCount=0;
unsigned long merchantCensusMs=0;
unsigned int merchantHands[64][5],merchantCount=0;
bool transactionHost=true, transactionEnabled=false, transactionCommerce=false;
TransactionHand transactionHand(const unsigned int hand[5]) {
    TransactionHand key; memcpy(key.words,hand,sizeof(key.words)); return key;
}
bool transactionOwner(RootObject* owner,unsigned int out[5]) {
    unsigned int native[5];
    if (!owner || !readObjectHand(owner,native)) return false;
    for (std::map<TransactionHand,TransactionHand>::const_iterator it=merchantInventoryOwners.begin();
         it!=merchantInventoryOwners.end();++it) {
        if (memcmp(native,it->second.words,sizeof(native))) continue;
        // ShopTrader handles are nonphysical and shared by several traders.
        // Resolve the actual backing character, never the first equal handle.
        Character* trader=g_shopGetTraderFn ? g_shopGetTraderFn(static_cast<ShopTrader*>(owner)) : 0;
        return trader && readObjectHand(trader,out) &&
            merchantInventoryOwners.count(transactionHand(out))!=0;
    }
    return readPhysicalInventoryRootOwner(owner,out);
}
// ShopTrader is a nonphysical view over the shop's real furniture inventories.
// Own the view, never its stock; native construction/destruction preserves the
// underlying items just as opening/closing the game's trade window does.
ShopTrader* createMerchantView(Character* trader) { return new ShopTrader(trader); }
void destroyMerchantView(MerchantStockView& view) {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    const char* previousOrigin=beginNativeWorldItemWorkOrigin("merchant_view_destroy");
    __try {
#endif
    delete view.native;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
    } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
    view.native=0; view.projection=0; view.stockKnown=false;
    view.stock.clear(); view.observed.clear();
}
bool captureMerchantSources(ShopTraderInventory* inventory,std::vector<MerchantStockRow>& out) {
    typedef ogre_unordered_map<hand,InventorySection*>::type Sources;
    const Sources& sources=inventory->inventories;
    const size_t sourceCount=sources.size();
    size_t total=0;
    for (Sources::const_iterator it=sources.begin();it!=sources.end();++it) {
        if (!it->second || it->second->items.size()>static_cast<size_t>(-1)-total) return false;
        total+=it->second->items.size();
    }
    out.resize(total); // Retain both buffers; unchanged reads allocate no storage.
    size_t written=0;
    for (Sources::const_iterator it=sources.begin();it!=sources.end();++it) {
        InventorySection* section=it->second;
        const size_t count=section->items.size();
        if (count>total-written) return false;
        for (size_t i=0;i<count;++i) {
            MerchantStockRow& row=out[written++];
            row.source[0]=(unsigned int)it->first.type; row.source[1]=it->first.container;
            row.source[2]=it->first.containerSerial; row.source[3]=it->first.index;
            row.source[4]=it->first.serial;
            row.section=section; row.item=section->items[i].item;
            if (!readPhysicalItemMetadata(row.item,&row.metadata,row.hand)) return false;
            memcpy(&row.qualityBits,&row.item->quality,sizeof(row.qualityBits));
            // Native copyItem also copies remaining charges, uniqueness and
            // ownership; these are not represented by the network entry.
            memcpy(&row.chargeBits,&row.item->chargesLeft,sizeof(row.chargeBits));
            row.unique=row.item->isUnique; row.uniform=row.item->isAFactionUniform();
            const hand& owner=row.item->getProperOwner();
            row.properOwner[0]=(unsigned int)owner.type; row.properOwner[1]=owner.container;
            row.properOwner[2]=owner.containerSerial; row.properOwner[3]=owner.index;
            row.properOwner[4]=owner.serial;
            LockedArmour* locked=row.item->isLockedArmour();
            row.metadata.locked=locked && locked->lock ? 1 : 0;
        }
        if (count!=section->items.size()) return false;
    }
    return written==total && sourceCount==sources.size();
}
Inventory* currentMerchantView(MerchantStockView& view,ShopTrader* native) {
    Inventory* inventory=invOf(native);
    if (!inventory || !captureMerchantSources(static_cast<ShopTraderInventory*>(inventory),view.observed))
        return 0;
    const bool unchanged=view.projection==inventory && view.stockKnown &&
        view.stock.size()==view.observed.size() &&
        std::equal(view.stock.begin(),view.stock.end(),view.observed.begin());
    if (!unchanged) {
        // A native refresh destroys/rebuilds the display's Item copies. Never
        // do that for an unchanged physical stock set, nor use a timer/hash as
        // evidence that the full item identities and properties still match.
        if (inventoryGuiOpen(inventory) && !g_invGuiRefreshFn) return 0;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        const char* previousOrigin=beginNativeWorldItemWorkOrigin("merchant_view_update_inventory");
        __try {
#endif
        native->updateInventory();
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
        inventoryGuiRefresh(inventory);
        view.stock.swap(view.observed); view.projection=inventory; view.stockKnown=true;
    }
    return inventory;
}
CRITICAL_SECTION productionReplicaLock;
bool productionReplicaLockReady=false,productionHookAttempted=false;
volatile LONG productionReplicaActive=0; // Win32 aligned read; configure publishes after initialization.
typedef void (__fastcall* ProductionOutputFn)(ProductionBuilding*,float);
ProductionOutputFn productionOutputOriginal=0;
void* productionOutputHookEntry=0;
std::map<TransactionHand,bool> hostProductionReplicas;

bool productionReplicaHand(Building* building,unsigned int hand[5],bool admitted=false) {
    __try {
        return building && building->classType==BCTYPE_PRODUCTION &&
            building->_buildState.isComplete &&
            (admitted || !(building->owner && building->owner->isPlayer)) &&
            static_cast<ProductionBuilding*>(building)->consumptionItems.size()==0 &&
            readObjectHand(building,hand);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void* productionOutputVirtualEntry(Building* building) {
    __try {
        // ProductionBuilding::updateOutput(float), native 1.0.65 SDK vtable.
        return (*reinterpret_cast<void***>(building))[0x5C0/sizeof(void*)];
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void __fastcall hostProductionReplicaOutput(ProductionBuilding* building,float amount) {
    if (!productionReplicaActive) {
        if (productionOutputOriginal) productionOutputOriginal(building,amount);
        return;
    }
    unsigned int hand[5];bool block=false,first=false;
    // Native work adopts a neutral resource node into the worker's faction.
    // Authority follows the admitted full lifetime hand, not that mutable owner.
    // The map lookup below still excludes every unadmitted/player-built object.
    if (productionReplicaHand(building,hand,true)) {
        EnterCriticalSection(&productionReplicaLock);
        if (transactionEnabled && !transactionHost) {
            std::map<TransactionHand,bool>::iterator found=hostProductionReplicas.find(transactionHand(hand));
            if (found!=hostProductionReplicas.end()) {
                block=true;first=!found->second;found->second=true;
            }
        }
        LeaveCriticalSection(&productionReplicaLock);
    }
    if (first) {
        char line[160];_snprintf(line,sizeof(line)-1,
            "[prod] NATIVE-REPLICA-GUARD hand=%u,%u,%u,%u,%u",
            hand[0],hand[1],hand[2],hand[3],hand[4]);
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
    if (!block && productionOutputOriginal) productionOutputOriginal(building,amount);
}
}

unsigned int enumMerchantInventoryHands(GameWorld* gw,unsigned int (*out)[5],unsigned int capacity) {
    if (!gw || !out || !capacity) return 0;
    if (capacity>64) capacity=64;
    const unsigned long now=GetTickCount();
    if (merchantCensusMs && now-merchantCensusMs<1000) {
        unsigned int count=merchantCount<capacity ? merchantCount : capacity;
        if (count) memcpy(out,merchantHands,count*sizeof(merchantHands[0]));
        return count;
    }
    merchantCensusMs=now;
    unsigned int written=0;
    merchantInventoryOwners.clear();
    __try {
        if (!g_getCharsFn || !g_shopGetTraderFn) return 0;
        static ContRead candidates[128];
        unsigned int count=enumLootInventoriesNear(gw,400.0f,candidates,128,
            transactionHost && transactionEnabled);
        for (unsigned int i=0;i<count && written<64;++i) {
            if (!candidates[i].isTrader || candidates[i].isDown) continue;
            TransactionHand stable=transactionHand(candidates[i].hand),native;
            if (merchantInventoryOwners.count(stable)) continue;
            RootObject* actor=resolveObjectByHand(stable.words);
            if (!actor || isPlayerSquad(gw,actor)) continue;
            MerchantStockView& view=merchantViews[stable];
            if (view.native && g_shopGetTraderFn(view.native)!=actor) destroyMerchantView(view);
            if (!view.native) view.native=createMerchantView(static_cast<Character*>(actor));
            Inventory* shopInv=view.native ? invOf(view.native) : 0;
            if (!shopInv || static_cast<ShopTraderInventory*>(shopInv)->inventories.empty() ||
                !readObjectHand(view.native,native.words)) continue;
            // Refresh at the read boundary: a native purchase can invalidate
            // borrowed item rows between census passes.
            merchantInventoryOwners[stable]=native;
            memcpy(merchantHands[written++],stable.words,sizeof(stable.words));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[shop] census fault: no fabricated merchant stock");
    }
    for (std::map<TransactionHand,MerchantStockView>::iterator it=merchantViews.begin();
         it!=merchantViews.end();) {
        if (merchantInventoryOwners.count(it->first)) { ++it;continue; }
        destroyMerchantView(it->second);
        merchantViews.erase(it++);
    }
    merchantCount=written;
    const unsigned int count=written<capacity ? written : capacity;
    if (count) memcpy(out,merchantHands,count*sizeof(merchantHands[0]));
    return count;
}

Inventory* transactionInventory(const unsigned int hand[5]) {
    std::map<TransactionHand,TransactionHand>::const_iterator it=
        merchantInventoryOwners.find(transactionHand(hand));
    if (it!=merchantInventoryOwners.end()) {
        std::map<TransactionHand,MerchantStockView>::iterator view=merchantViews.find(it->first);
        RootObject* actor=resolveObjectByHand(it->first.words);
        if (view==merchantViews.end() || !view->second.native || !actor ||
            g_shopGetTraderFn(view->second.native)!=actor) return 0;
        __try {
            // Reuse an already-open native trade view so reconciliation sees
            // its GUI and refreshes its icons before deleting a physical item.
            // Looking up a window never opens one or replaces the user's view.
            InventoryGUI* window=::gui ? ::gui->getInventoryWindow(view->second.native->getHandle()) : 0;
            if (window) {
                Inventory* open=window->getInventory();
                unsigned int owner[5];
                if (open && readObjectHand(open->owner,owner) &&
                    !memcmp(owner,it->second.words,sizeof(owner)) &&
                    g_shopGetTraderFn(static_cast<ShopTrader*>(open->owner))==actor)
                    return currentMerchantView(view->second,static_cast<ShopTrader*>(open->owner));
            }
            return currentMerchantView(view->second,view->second.native);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            coop::logLine("[shop] native stock view unavailable; transaction deferred");
            return 0;
        }
    }
    return invOf(resolveObjectByHand(hand));
}
bool isMerchantInventory(const unsigned int hand[5]) {
    TransactionHand key=transactionHand(hand);
    if (merchantInventoryOwners.count(key)) return true;
    for (std::map<TransactionHand,TransactionHand>::const_iterator m=merchantInventoryOwners.begin();
         m!=merchantInventoryOwners.end();++m)
        if (!memcmp(hand,m->second.words,sizeof(m->second.words))) return true;
    return false;
}

void configureInventoryTransactions(bool host,bool enabled,bool commerce) {
    g_inventoryBookkeepingThread=true;
    if (!productionReplicaLockReady) {
        InitializeCriticalSection(&productionReplicaLock);productionReplicaLockReady=true;
    }
    EnterCriticalSection(&productionReplicaLock);
    transactionHost=host; transactionEnabled=enabled; transactionCommerce=commerce;
    if (!enabled || host) hostProductionReplicas.clear();
    productionReplicaActive=(enabled && !host)?1:0;
    LeaveCriticalSection(&productionReplicaLock);
}
bool noteHostProductionReplica(const unsigned int localHand[5]) {
    if (!localHand || localHand[0]!=(unsigned int)BUILDING ||
        !productionReplicaLockReady || !transactionEnabled || transactionHost) return false;
    EnterCriticalSection(&productionReplicaLock);
    const bool admitted=hostProductionReplicas.count(transactionHand(localHand))!=0;
    LeaveCriticalSection(&productionReplicaLock);
    RootObject* root=resolveObjectByHand(localHand);
    unsigned int actual[5];
    if (!root || !productionReplicaHand(static_cast<Building*>(root),actual,admitted) ||
        memcmp(localHand,actual,sizeof(actual))) return false;
    // Admission runs on the game thread. Hook the instance's real virtual entry:
    // the SDK RVA can name a different body in a patched executable.
    void* entry=productionOutputVirtualEntry(static_cast<Building*>(root));
    if (!entry) return false;
    if (!productionHookAttempted) {
        productionHookAttempted=true;
        if (KenshiLib::AddHook(entry,(void*)&hostProductionReplicaOutput,
            (void**)&productionOutputOriginal)==KenshiLib::SUCCESS && productionOutputOriginal) {
            productionOutputHookEntry=entry;
            coop::logLine("[prod] native virtual output authority hook installed");
        } else coop::logLine("[prod] native virtual output hook unavailable; replica production remains unguarded");
    }
    // Do not claim authority over another implementation we have not hooked.
    if (!productionOutputOriginal || entry!=productionOutputHookEntry) return false;
    EnterCriticalSection(&productionReplicaLock);
    const bool enabled=transactionEnabled && !transactionHost;
    const bool inserted=enabled &&
        hostProductionReplicas.insert(std::make_pair(transactionHand(localHand),false)).second;
    LeaveCriticalSection(&productionReplicaLock);
    if (inserted) {
        char line[160];_snprintf(line,sizeof(line)-1,
            "[prod] NATIVE-REPLICA-ADMIT hand=%u,%u,%u,%u,%u",
            localHand[0],localHand[1],localHand[2],localHand[3],localHand[4]);
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
    return enabled;
}
void clearInventoryTransactionState() {
    transactionRevisions.clear(); shopIntentCount=0;
    merchantInventoryOwners.clear();
    for (std::map<TransactionHand,MerchantStockView>::iterator it=merchantViews.begin();
         it!=merchantViews.end();++it) destroyMerchantView(it->second);
    merchantViews.clear();
    inventoryCheckpointsPending.clear();
    if (productionReplicaLockReady) {
        EnterCriticalSection(&productionReplicaLock);
        hostProductionReplicas.clear();
        LeaveCriticalSection(&productionReplicaLock);
    }
    merchantCensusMs=0; merchantCount=0;
}
void setInventoryCheckpointPending(const unsigned int hand[5],bool pending) {
    if (pending) inventoryCheckpointsPending.insert(transactionHand(hand));
    else inventoryCheckpointsPending.erase(transactionHand(hand));
}
bool inventoryCheckpointReady(Inventory* inventory) {
    if (!inventory) return false;
    __try {
        unsigned int actor[5];
        if (inventory->owner && readPhysicalInventoryRootOwner(inventory->owner,actor) &&
            environmentPickupActorPending(actor)) return false;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    if (!transactionEnabled || transactionHost) return true;
    __try {
        unsigned int root[5];
        if (!inventory || !transactionOwner(inventory->owner,root)) return false;
        return inventoryCheckpointsPending.count(transactionHand(root))==0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void noteInventoryRevision(const unsigned int hand[5],unsigned int revision) {
    transactionRevisions[transactionHand(hand)].adopt(revision);
}
void retireInventoryRevision(const unsigned int hand[5]) {
    transactionRevisions[transactionHand(hand)].retire();
    setInventoryCheckpointPending(hand,true);
}
bool inventoryCheckpointPending(const unsigned int hand[5]) {
    return inventoryCheckpointsPending.count(transactionHand(hand))!=0;
}
bool admitInventoryCheckpoint(const unsigned int hand[5],unsigned int revision,
    const InvItemEntry* wanted,unsigned int wantCount,
    const InvItemEntry* actual,unsigned int actualCount,bool wantedTruncated,bool actualTruncated) {
    return inventory_transaction::admitCheckpoint(transactionRevisions[transactionHand(hand)],
        revision,wanted,wantCount,actual,actualCount,wantedTruncated,actualTruncated);
}
unsigned int inventoryRevision(const unsigned int hand[5]) {
    std::map<TransactionHand,TransactionRevision>::const_iterator it=
        transactionRevisions.find(transactionHand(hand));
    return it==transactionRevisions.end() ? 0 : it->second.current();
}
unsigned int observeInventoryRevision(const unsigned int hand[5],unsigned int hash) {
    return transactionRevisions[transactionHand(hand)].observe(hash);
}
unsigned int nextInventoryCheckpoint(const unsigned int hand[5]) {
    return transactionRevisions[transactionHand(hand)].checkpoint();
}

bool inventoryTransactionRemovalReady(Inventory* source) {
    if (!transactionEnabled || transactionHost) return true;
    __try {
        unsigned int hand[5];
        if (!source || !transactionOwner(source->owner,hand)) return false;
        if (inventoryCheckpointsPending.count(transactionHand(hand))) return false;
        if (isMerchantInventory(hand)) return false; // only deferred player commerce may trade
        if (inventoryOwnerClass(hand)!=0) return true; // ordinary squad inventory management
        return inventoryRevision(hand)!=0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
namespace {
struct NativeTradePriceContext {
    Inventory* payer;
    unsigned int operation;
    int quote,quantity,actual;
    bool seen,allowed;
};
__declspec(thread) NativeTradePriceContext* nativeTradePriceContext=0;
int executeNativePlayerTrade(Inventory* source,Inventory* destination,Item* item,
    bool sourceMerchant,bool destinationMerchant,const InvXferPacket& request);
}

int observeNativeTradePrice(int nativePrice) {
    if (nativeTradePriceContext) {
        nativeTradePriceContext->actual=nativePrice;
        nativeTradePriceContext->seen=true;
        nativeTradePriceContext->allowed=inventory_transaction::nativeBatchPriceWithinQuote(
            nativeTradePriceContext->operation,nativePrice,
            nativeTradePriceContext->quantity,nativeTradePriceContext->quote);
    }
    return nativePrice;
}

int constrainNativeTradeFunds(Inventory* payer,int nativeFunds) {
    // Let the native insufficient-funds path restore its own split item before
    // insertion/payment. Never alter prices or funds outside this exact call.
    NativeTradePriceContext* context=nativeTradePriceContext;
    return context && context->payer==payer && context->seen && !context->allowed ?
        -1 : nativeFunds;
}

bool nativeShopTransactionsDeferred() {
    return transactionEnabled && transactionCommerce && !transactionHost;
}

bool deferNativeShopTransaction(Inventory* source,Item* item,Inventory* destination,
    unsigned int quantity) {
    if (!nativeShopTransactionsDeferred()) return false;
    // The native shop call must not run on JOIN, including before stock is
    // certified. A refusal leaves both the purse and physical stock untouched.
    __try {
        if (!source || !source->owner || !destination || !destination->owner) return false;
        NativeShopIntent request; memset(&request,0,sizeof(request));
        if (!transactionOwner(source->owner,request.source) ||
            !transactionOwner(destination->owner,request.destination)) return false;
        if (!isMerchantInventory(request.source) && !isMerchantInventory(request.destination))
            return false;
        // RMB must not publish another drag's detached actor baseline. The drag
        // frontend restores its source and clears the held cursor before enqueue.
        if (nativeInventoryCursorActive()) return true;
        if (!item || !nativePlayerTradeReady()) return true;
        if (inventoryCheckpointsPending.count(transactionHand(request.source)) ||
            inventoryCheckpointsPending.count(transactionHand(request.destination))) return true;
        const int sourceClass=inventoryOwnerClass(request.source);
        const int destinationClass=inventoryOwnerClass(request.destination);
#ifdef KENSHICOOP_HARNESS
        char t[224];_snprintf(t,sizeof(t),
            "[test] NATIVE_TRADE_CLASSES sourceClass=%d destinationClass=%d sourceRevision=%u destinationRevision=%u",
            sourceClass,destinationClass,inventoryRevision(request.source),inventoryRevision(request.destination));
        t[sizeof(t)-1]=0;coop::logLine(t);
#endif
        request.operation=sourceClass==1 && destinationClass==0 ? 2 :
                          sourceClass==0 && destinationClass==1 ? 1 : 0;
        if (!request.operation || shopIntentCount==64) return true;
        request.revision=inventoryRevision(request.source);
        if (!request.revision) {
            coop::logLine("[shop] WAIT authoritative stock revision"); return true;
        }
        unsigned int itemHand[5];
        if (!readPhysicalItemMetadata(item,&request.item,itemHand) ||
            !inventoryContainsPhysicalItem(source,item)) return true;
        if (request.operation==2) {
            unsigned int root[5];bool inInventory=false;void* physical=0;
            if (!readPhysicalItemLocation(itemHand,root,&inInventory,&physical) ||
                !inInventory || physical!=item || memcmp(root,request.source,sizeof(root))) return true;
        }
        // RMB explicitly selects one; drag carries the selected held quantity
        // after restoring/reacquiring the real source stack.
        if (!quantity || quantity>65535 || quantity>request.item.quantity) return true;
        request.item.quantity=(unsigned short)quantity;
        const int unit=item->getValueSingle(sourceClass==1);
        if (unit<0 || unit>INT_MAX/request.item.quantity) return true;
        request.quotedTotal=unit*request.item.quantity;
        shopIntents[shopIntentCount++]=request;
        // Freeze the actor immediately, not only when a HOST checkpoint
        // arrives. Merchant removal already requires this deferred shop path.
        setInventoryCheckpointPending(request.operation==2 ?
            request.source : request.destination,true);
        coop::logLine("[shop] DEFER native trade awaiting host verdict");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[shop] REFUSE invalid native trade");
    }
    return true;
}

unsigned int drainNativeShopTransactions(NativeShopIntent* out,unsigned int capacity) {
    unsigned int count=shopIntentCount<capacity ? shopIntentCount : capacity;
    if (count) memcpy(out,shopIntents,count*sizeof(NativeShopIntent));
    shopIntentCount-=count;
    if (shopIntentCount) memmove(shopIntents,shopIntents+count,
                                shopIntentCount*sizeof(NativeShopIntent));
    return count;
}

int commitNativeShopTransaction(GameWorld* gw,const unsigned int source[5],
    const unsigned int destination[5],const InvXferPacket& request,int* wallet) {
    if (wallet) *wallet=-1;
    if (!transactionEnabled || !transactionCommerce || !transactionHost || !gw || !nativePlayerTradeReady() ||
        (request.operation!=1 && request.operation!=2)) return 0;
    __try {
        Inventory* from=transactionInventory(source); Inventory* to=transactionInventory(destination);
        if (!from || !to || from==to || !from->owner || !to->owner) return 0;
        static InvItemEntry entries[INV_SNAPSHOT_ITEMS_MAX];
        static Item* physical[INV_SNAPSHOT_ITEMS_MAX];
        bool truncated=false;
        unsigned int count=readInvItems(from,entries,physical,INV_SNAPSHOT_ITEMS_MAX,&truncated,true);
        if (truncated) return 0;
        Item* selected=0;
        for (unsigned int i=0;i<count;++i) {
            if (!physical[i] || entries[i].parentIdx ||
                entries[i].itemType!=request.itemType ||
                entries[i].quality!=request.quality || entries[i].level!=request.level ||
                strcmp(entries[i].stringID,request.stringID) ||
                strcmp(entries[i].manufacturer,request.manufacturer) ||
                strcmp(entries[i].material,request.material)) continue;
            // Admit one existing stack for the whole selection. The executor
            // still licenses exactly one unit for every native RClick call.
            if (request.quantity>0 && request.quantity<=entries[i].quantity) {
                selected=physical[i]; break;
            }
        }
        if (!selected) return 0;
        int before=-1; if (!readPlayerWallet(gw,&before)) return 0;
        if (!inventory_transaction::sourceRevisionMatches(
                request.sourceRevision,inventoryRevision(source)) || request.quotedTotal<0)
            return 0;
        const bool saved=g_invVetoSuspend; g_invVetoSuspend=true;
        int received=0;
        __try {
            // Use the real player implementation, including its price, room,
            // legality, split/merge, payment and rollback rules. NPC buyItem is
            // not a player commerce primitive.
            received=executeNativePlayerTrade(from,to,selected,
                isMerchantInventory(source),isMerchantInventory(destination),request);
        } __finally { g_invVetoSuspend=saved; }
        int after=-1; readPlayerWallet(gw,&after);
        if (wallet) *wallet=after;
        char line[224]; _snprintf(line,sizeof(line)-1,
            "[shop] HOST-COMMIT op=%u id=%u owner=%u revision=%u quote=%d wallet=%d->%d ok=%d moved=%d",
            (unsigned)request.operation,request.xferId,request.ownerId,request.sourceRevision,
            request.quotedTotal,before,after,received ? 1 : 0,received);
        line[sizeof(line)-1]=0; coop::logLine(line);
        return received;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[shop] native transaction fault; no synthetic item grant");
        return 0;
    }
}

int commitNativeExtraction(GameWorld* gw,const unsigned int source[5],
    const unsigned int destination[5],const InvXferPacket& request) {
    if (!transactionEnabled || !transactionHost || request.operation!=3) return 0;
    __try {
        Inventory* from=transactionInventory(source),*to=transactionInventory(destination);
        if (!from || !to || from==to) return 0;
        static InvItemEntry rows[INV_SNAPSHOT_ITEMS_MAX];
        static Item* physical[INV_SNAPSHOT_ITEMS_MAX]; bool truncated=false;
        unsigned int count=readInvItems(from,rows,physical,INV_SNAPSHOT_ITEMS_MAX,&truncated,true);
        if (truncated) return 0;
        for (unsigned int i=0;i<count;++i) {
            if (!physical[i] || rows[i].parentIdx || rows[i].itemType!=request.itemType ||
                rows[i].quality!=request.quality || rows[i].level!=request.level ||
                strcmp(rows[i].stringID,request.stringID) ||
                strcmp(rows[i].manufacturer,request.manufacturer) ||
                strcmp(rows[i].material,request.material)) continue;
            if (inventory_transaction::validate(3,request.sourceRevision,inventoryRevision(source),
                    request.quantity,rows[i].quantity,0,request.quotedTotal,0)!=
                    inventory_transaction::VALID) continue;
            if (!to->hasRoomForItem(physical[i]->getGameData())) return 0;
            // One existing source stack, one reversible native move: a short
            // request cannot silently consume several unrelated template matches.
            return moveItemBetweenContainers(gw,source,destination,request.stringID,
                request.itemType,request.quantity,true,0,0,physical[i],true);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return 0;
}

namespace {
typedef std::map<InventoryGUI*,InventoryGUI::InventoryTradeData,
    std::less<InventoryGUI*>,Ogre::STLAllocator<
    std::pair<InventoryGUI* const,InventoryGUI::InventoryTradeData>,
    Ogre::GeneralAllocPolicy> > NativeTradePartners;

NativeTradePartners* nativeTradePartners() {
    // KenshiLib exports the method but not its static map. Verify both native
    // RIP references agree before accessing the supported VC10 map layout.
    const unsigned char* code=reinterpret_cast<const unsigned char*>(
        KenshiLib::GetRealAddress(&InventoryGUI::clearTradePartners));
    if (!code || memcmp(code+10,"\x48\x8b\x05",3) ||
        memcmp(code+36,"\x48\x8d\x0d",3)) return 0;
    const unsigned char* head=code+17+*reinterpret_cast<const int*>(code+13);
    const unsigned char* map=code+43+*reinterpret_cast<const int*>(code+39);
    if (head!=map+8) return 0;
    NativeTradePartners* partners=reinterpret_cast<NativeTradePartners*>(
        const_cast<unsigned char*>(map));
    return partners->size()<=128 ? partners : 0;
}

class NativeTradeContext {
    NativeTradePartners* partners_;
    NativeTradePartners saved_;
    hand town_;
    InventoryGUI* source_;
    InventoryGUI* destination_;
    bool sourceMerchant_,destinationMerchant_;
    NativeTradeContext(const NativeTradeContext&);
    NativeTradeContext& operator=(const NativeTradeContext&);
    InventoryGUI* makeWindow(Inventory* inventory,bool merchant) {
        std::auto_ptr<InventoryLayout> layout(merchant ? static_cast<InventoryLayout*>(
            new TraderInventoryLayout) : inventory->owner->createInventoryLayout());
        if (!layout.get()) return 0;
        std::auto_ptr<InventoryGUI> window(merchant ? static_cast<InventoryGUI*>(
            new InventoryTraderGUI(inventory,layout.get(),inventory->owner)) :
            new InventoryGUI(inventory,layout.get(),inventory->owner));
        layout.release(); // native InventoryGUI owns its layout
        window->show(false);
        return window.release();
    }
public:
    NativeTradeContext(bool sourceMerchant,bool destinationMerchant):
        partners_(nativeTradePartners()),source_(0),destination_(0),
        sourceMerchant_(sourceMerchant),destinationMerchant_(destinationMerchant) {
        if (!partners_) return;
        Town* current=InventoryGUI::getTradingTown();
        if (current) town_=current->getHandle();
        saved_.swap(*partners_);
    }
    bool prepare(Inventory* source,Inventory* destination) {
        if (!partners_) return false;
        source_=makeWindow(source,sourceMerchant_);
        destination_=makeWindow(destination,destinationMerchant_);
        if (!source_ || !destination_) return false;
        RootObject* merchant=sourceMerchant_ ? source->owner : destination->owner;
        TownBase* location=merchant->getCurrentTownLocation();
        Town* town=location ? location->isTown() : 0;
        if (!town) return false;
        InventoryGUI::setTradingTown(town->getHandle());
        InventoryGUI::addTradePartner(source_,true,false,!sourceMerchant_,
            source->owner->getHandle());
        InventoryGUI::addTradePartner(destination_,true,false,!destinationMerchant_,
            destination->owner->getHandle());
        return true;
    }
    ~NativeTradeContext() {
        if (!partners_) return;
        InventoryGUI::clearTradePartners();
        // InventoryTraderGUI normally retires the global UI's ShopTrader.
        // These hidden windows borrow existing native stock views instead.
        if (source_ && sourceMerchant_) source_->callbackObject=0;
        if (destination_ && destinationMerchant_) destination_->callbackObject=0;
        delete source_; delete destination_;
        saved_.swap(*partners_);
        InventoryGUI::setTradingTown(town_);
    }
    bool run(Item* item) {
        if (!partners_ || !source_ || !destination_) return false;
        struct PlayerTradeAccess : InventoryGUI { using InventoryGUI::RClickAutoTrade; };
        typedef InventoryGUI::TradeResult (InventoryGUI::*TradeFn)(
            const std::string&,int,int,InventoryGUI*,bool,bool);
        static TradeFn trade=static_cast<TradeFn>(&PlayerTradeAccess::RClickAutoTrade);
        const InventoryGUI::TradeResult result=(source_->*trade)(
            item->inventorySection,item->inventoryPos.x,item->inventoryPos.y,
            destination_,true,false);
        char line[128];_snprintf(line,sizeof(line)-1,
            "[test] NATIVE_HIDDEN_PLAYER_TRADE result=%d",(int)result.value);
        line[sizeof(line)-1]=0;coop::logLine(line);
        return result.value==InventoryGUI::TradeResult::OK;
    }
};

class NativeTradePriceScope {
    NativeTradePriceContext context_;
    NativeTradePriceContext* previous_;
public:
    NativeTradePriceScope(Inventory* payer,unsigned int operation,int quote,int quantity):
        previous_(nativeTradePriceContext) {
        context_.payer=payer; context_.operation=operation; context_.quote=quote;
        context_.quantity=quantity;
        context_.actual=0; context_.seen=false; context_.allowed=false;
        nativeTradePriceContext=&context_;
    }
    ~NativeTradePriceScope() { nativeTradePriceContext=previous_; }
    bool accepted() const { return context_.seen && context_.allowed; }
};

bool nativeTradeMatches(const InvItemEntry& row,const InvXferPacket& request) {
    return row.itemType==request.itemType && row.quality==request.quality &&
        row.level==request.level && !strcmp(row.stringID,request.stringID) &&
        !strcmp(row.manufacturer,request.manufacturer) && !strcmp(row.material,request.material);
}

struct NativeTradeStock {
    unsigned int rows,units,selectedQuantity,selectedRows;
    unsigned int selectedHand[5];
    bool selectedHandKnown;
};

bool readNativeTradeStock(Inventory* inventory,const InvXferPacket& request,
    Item* selected,NativeTradeStock* stock) {
    static InvItemEntry rows[INV_SNAPSHOT_ITEMS_MAX];
    static Item* physical[INV_SNAPSHOT_ITEMS_MAX];
    bool truncated=false;
    memset(stock,0,sizeof(*stock));
    stock->rows=readInvItems(inventory,rows,physical,INV_SNAPSHOT_ITEMS_MAX,&truncated,true);
    if (truncated) return false;
    unsigned int selectedIndex=INV_SNAPSHOT_ITEMS_MAX;
    for (unsigned int i=0;i<stock->rows;++i) {
        if (nativeTradeMatches(rows[i],request)) {
            // Native auto-placement may put a purchased unit inside a worn
            // backpack. Conservation covers the complete root inventory tree.
            stock->units+=rows[i].quantity;
            if (selected && !rows[i].parentIdx && physical[i]==selected) {
                stock->selectedQuantity=rows[i].quantity; selectedIndex=i;
                // Merchant display copies need not be registered world objects.
                // Membership above licenses this read; registry resolution does not.
                stock->selectedHandKnown=readObjectHand(
                    static_cast<RootObject*>(physical[i]),stock->selectedHand);
            }
        }
    }
    if (selectedIndex!=INV_SNAPSHOT_ITEMS_MAX) {
        stock->selectedRows=1;
        for (unsigned int i=0;i<stock->rows;++i)
            if (rows[i].parentIdx==selectedIndex+1) ++stock->selectedRows;
    }
    return true;
}

// No C++ ownership lives in this SEH boundary. Even a failed native result must
// be read back before deciding what the batch actually committed.
int runNativeTradeUnit(NativeTradeContext& context,Inventory* source,Inventory* destination,
    Item* selected,const NativeTradeStock& original,unsigned int expectedQuantity,
    const InvXferPacket& request,bool* nativeOK) {
    *nativeOK=false;
    __try {
        NativeTradeStock fromBefore,toBefore,fromAfter,toAfter;
        if (!readNativeTradeStock(source,request,selected,&fromBefore) ||
            fromBefore.selectedQuantity!=expectedQuantity ||
            (original.selectedHandKnown && (!fromBefore.selectedHandKnown ||
                memcmp(original.selectedHand,fromBefore.selectedHand,sizeof(original.selectedHand)))) ||
            !inventory_transaction::nativeQuantitySupported(request.operation,1,
                fromBefore.selectedQuantity) ||
            !readNativeTradeStock(destination,request,0,&toBefore) ||
            toBefore.rows+fromBefore.selectedRows>INV_SNAPSHOT_ITEMS_MAX ||
            !destination->hasRoomForItem(selected->getGameData())) return 0;
        if (request.operation==2) {
            unsigned int root[5],owner[5];bool inInventory=false;void* physical=0;
            if (!transactionOwner(source->owner,owner) ||
                !fromBefore.selectedHandKnown ||
                !readPhysicalItemLocation(fromBefore.selectedHand,root,&inInventory,&physical) ||
                !inInventory || physical!=selected || memcmp(root,owner,sizeof(root))) return 0;
        }
        __try { *nativeOK=context.run(selected); }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            coop::logLine("[shop] native trade fault; reading back final physical unit");
        }
        // Native insertion may merge/free the moved item. Never dereference the
        // pre-call pointer again; the next unit reacquires it from source rows.
        if (!readNativeTradeStock(source,request,0,&fromAfter) ||
            !readNativeTradeStock(destination,request,0,&toAfter)) return 0;
        return inventory_transaction::nativeUnitMoved(fromBefore.units,fromAfter.units,
            toBefore.units,toAfter.units);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[shop] native unit fault; stop batch without synthetic grant");
        return 0;
    }
}

int executeNativePlayerTrade(Inventory* source,Inventory* destination,Item* item,
    bool sourceMerchant,bool destinationMerchant,const InvXferPacket& request) {
    NativeTradeStock original;
    if (!readNativeTradeStock(source,request,item,&original) || !request.quantity ||
        request.quantity>original.selectedQuantity) return 0;
    NativeTradeContext context(sourceMerchant,destinationMerchant);
    if (!context.prepare(source,destination)) return 0;
    int moved=0;
    while (moved<request.quantity) {
        // The native implementation quotes the split one-unit copy, checks the
        // destination payer, inserts it, and only then transfers both purses.
        // Never manually debit or invoke the cursor-dependent All/place paths.
        NativeTradePriceScope price(destination,request.operation,request.quotedTotal,
            request.quantity);
        bool nativeOK=false;
        const int actual=runNativeTradeUnit(context,source,destination,item,original,
            original.selectedQuantity-moved,request,&nativeOK);
        moved+=actual;
        if (!actual || !nativeOK || !price.accepted()) break;
    }
    return moved;
}

#ifdef KENSHICOOP_HARNESS
bool exerciseHiddenNativePlayerTrade(Inventory* source,Inventory* destination,
    Item* item,bool sourceMerchant,bool destinationMerchant) {
    NativeTradeContext context(sourceMerchant,destinationMerchant);
    return context.prepare(source,destination) && context.run(item);
}
#endif
}

bool exerciseNativeTransaction(GameWorld* gw,const unsigned int source[5],
    const unsigned int destination[5],const InvItemEntry& item,bool commerce) {
    __try {
        Inventory* from=transactionInventory(source),*to=transactionInventory(destination);
        if (!gw || !from || !to || from==to || !to->owner ||
            !inventoryCheckpointReady(from) || !inventoryCheckpointReady(to)) {
#ifdef KENSHICOOP_HARNESS
            coop::logLine("[test] NATIVE_TRADE_REFUSE inventory/checkpoint");
#endif
            return false;
        }
        static InvItemEntry rows[INV_SNAPSHOT_ITEMS_MAX];
        static Item* physical[INV_SNAPSHOT_ITEMS_MAX]; bool truncated=false;
        unsigned int count=readInvItems(from,rows,physical,INV_SNAPSHOT_ITEMS_MAX,&truncated,true);
        if (truncated) return false;
        for (unsigned int i=0;i<count;++i) {
            if (!physical[i] || rows[i].parentIdx || (!commerce && rows[i].equipped) ||
                (commerce ? !inventory_transaction::nativeQuantitySupported(1,item.quantity,rows[i].quantity) :
                    rows[i].quantity!=item.quantity) || rows[i].itemType!=item.itemType ||
                rows[i].quality!=item.quality || rows[i].level!=item.level ||
                strcmp(rows[i].stringID,item.stringID) ||
                strcmp(rows[i].manufacturer,item.manufacturer) ||
                strcmp(rows[i].material,item.material)) continue;
            if (!commerce)
                return moveItemBetweenContainers(gw,source,destination,item.stringID,
                    item.itemType,item.quantity,false,0,0,physical[i],true)==item.quantity;
#ifdef KENSHICOOP_HARNESS
            if (transactionHost)
                return exerciseHiddenNativePlayerTrade(from,to,physical[i],
                    isMerchantInventory(source),isMerchantInventory(destination));
#endif
            // Player right-click commerce has a different native implementation
            // from Inventory::buyItem (called by NPC shopping AI).
            struct PlayerTradeAccess : InventoryGUI {
                using InventoryGUI::RClickAutoTrade;
            };
            typedef InventoryGUI::TradeResult (InventoryGUI::*PlayerTradeFn)(
                const std::string&,int,int,InventoryGUI*,bool,bool);
            static PlayerTradeFn playerTrade=static_cast<PlayerTradeFn>(&PlayerTradeAccess::RClickAutoTrade);
            const intptr_t entry=KenshiLib::GetRealAddress(playerTrade);
            InventoryGUI* sourceWindow=from->getInventoryGUI();
            InventoryGUI* destinationWindow=to->getInventoryGUI();
            if (!entry || !sourceWindow || !destinationWindow) return false;
            const unsigned int queuedBefore=shopIntentCount;
            InventoryGUI::TradeResult result=(sourceWindow->*playerTrade)(
                physical[i]->inventorySection,physical[i]->inventoryPos.x,
                physical[i]->inventoryPos.y,destinationWindow,true,true);
            char trace[192];_snprintf(trace,sizeof(trace)-1,
                "[test] NATIVE_PLAYER_TRADE entry=%p result=%d source=%p destination=%p",
                (void*)entry,(int)result.value,sourceWindow,destinationWindow);
            trace[sizeof(trace)-1]=0;coop::logLine(trace);
            // An intercepted JOIN call deliberately refuses local mutation.
            // Submission only starts the observation leg; the scenario still
            // requires authoritative stock, actor contents and money to change.
            return result.value==InventoryGUI::TradeResult::OK ||
                shopIntentCount==queuedBefore+1;
        }
#ifdef KENSHICOOP_HARNESS
        coop::logLine("[test] NATIVE_TRADE_REFUSE exact item absent");
#endif
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[native-tx] real native action unavailable/faulted");
    }
    return false;
}

// SEH-guarded DIAGNOSTIC: log the full inventory of the object at cHand - every loose
// _allItems entry and every section (name/slot/equipFlag/containerFlag) with its items
// (type/eqFlag/sid). Lets us see exactly where a worn WEAPON lives: a section flagged
// isAnEquippedItemSection (the snapshot captures it) vs. a dedicated weapon pointer the
// section walk misses (type 0 = WEAPON, 1 = ARMOUR, 2 = ITEM).
void dumpInventory(GameWorld* gw, const unsigned int cHand[5]) {
    if (!gw) return;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return;
    Inventory* inv = invOf(ro);
    if (!inv) return;
    __try {
        lektor<Item*>& all = inv->_allItems;
        unsigned int na = all.size();
        char h[120]; _snprintf(h, sizeof(h) - 1, "DUMP _allItems n=%u", na); h[sizeof(h) - 1] = '\0';
        coop::logLine(h);
        for (unsigned int i = 0; i < na; ++i) {
            Item* it = all[i]; if (!it) continue;
            GameData* gd = it->getGameData(); if (!gd) continue;
            char b[200];
            _snprintf(b, sizeof(b) - 1, "DUMP   loose type=%u eq=%d slot=%u sid='%s'",
                      (unsigned int)gd->type, it->isEquipped ? 1 : 0,
                      (unsigned int)it->slotType, gd->stringID.c_str());
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    __try {
        Item* pw = g_getPrimaryWeaponFn ? g_getPrimaryWeaponFn(inv) : 0;
        Item* sw = g_getSecondaryWeaponFn ? g_getSecondaryWeaponFn(inv) : 0;
        GameData* pgd = pw ? pw->getGameData() : 0;
        GameData* sgd = sw ? sw->getGameData() : 0;
        char b[220];
        _snprintf(b, sizeof(b) - 1, "DUMP weapons primary=%s sid='%s' secondary=%s sid='%s'",
                  pw ? "Y" : "n", pgd ? pgd->stringID.c_str() : "",
                  sw ? "Y" : "n", sgd ? sgd->stringID.c_str() : "");
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (!g_getSectionsFn) return;
    __try {
        lektor<InventorySection*>* secs = g_getSectionsFn(inv);
        unsigned int ns = secs ? secs->size() : 0;
        char h[120]; _snprintf(h, sizeof(h) - 1, "DUMP sections n=%u", ns); h[sizeof(h) - 1] = '\0';
        coop::logLine(h);
        for (unsigned int s = 0; s < ns; ++s) {
            InventorySection* sec = (*secs)[s]; if (!sec) continue;
            const Ogre::vector<InventorySection::SectionItem>::type& its = sec->items;
            unsigned int ni = (unsigned int)its.size();
            char b[220];
            _snprintf(b, sizeof(b) - 1, "DUMP sec='%s' slot=%u equip=%d ctnr=%d items=%u",
                      sec->name.c_str(), (unsigned int)sec->limitedSlot,
                      sec->isAnEquippedItemSection ? 1 : 0, sec->containerSlot ? 1 : 0, ni);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            for (unsigned int i = 0; i < ni; ++i) {
                Item* it = its[i].item; if (!it) continue;
                GameData* gd = it->getGameData(); if (!gd) continue;
                char c[200];
                _snprintf(c, sizeof(c) - 1, "DUMP     type=%u eq=%d sid='%s'",
                          (unsigned int)gd->type, it->isEquipped ? 1 : 0, gd->stringID.c_str());
                c[sizeof(c) - 1] = '\0'; coop::logLine(c);
                // A worn CONTAINER carries its own Inventory, and nothing in the character's
                // own sections describes what is inside it. Recurse one level so the log says
                // plainly where a bagged item lives - the snapshot channel walks only the
                // character's inventory, which is why such an item replicates nowhere.
                Inventory* sub = it->getInventory();
                if (!sub || sub == inv) continue;
                lektor<InventorySection*>* subSecs = g_getSectionsFn(sub);
                unsigned int nss = subSecs ? subSecs->size() : 0;
                char sh[160]; _snprintf(sh, sizeof(sh) - 1,
                    "DUMP     NESTED inventory of '%s': sections=%u",
                    gd->stringID.c_str(), nss);
                sh[sizeof(sh) - 1] = '\0'; coop::logLine(sh);
                for (unsigned int ss = 0; ss < nss; ++ss) {
                    InventorySection* s2 = (*subSecs)[ss]; if (!s2) continue;
                    const Ogre::vector<InventorySection::SectionItem>::type& i2 = s2->items;
                    char sb[220]; _snprintf(sb, sizeof(sb) - 1,
                        "DUMP       nsec='%s' equip=%d ctnr=%d items=%u", s2->name.c_str(),
                        s2->isAnEquippedItemSection ? 1 : 0, s2->containerSlot ? 1 : 0,
                        (unsigned int)i2.size());
                    sb[sizeof(sb) - 1] = '\0'; coop::logLine(sb);
                    for (unsigned int k = 0; k < (unsigned int)i2.size(); ++k) {
                        Item* n2 = i2[k].item; if (!n2) continue;
                        GameData* g2 = n2->getGameData(); if (!g2) continue;
                        char nb[200]; _snprintf(nb, sizeof(nb) - 1,
                            "DUMP         type=%u qty=%d sid='%s'", (unsigned int)g2->type,
                            n2->quantity, g2->stringID.c_str());
                        nb[sizeof(nb) - 1] = '\0'; coop::logLine(nb);
                    }
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// ---- Phase W0: world-item (ground drop) diagnostic hooks -------------------
// These let a scenario drive a DROP and enumerate nearby world items WITHOUT any UI,
// so we can characterize exactly what a Kenshi drop produces (object kind/itemType,
// position, whether getObjectsWithinSphere enumerates it, hand value) before designing
// the world-item replication channel. Mirrors addTestItemsToContainer / dumpInventory.

// SEH-guarded: drop `qty` of the LOOSE (sid,type) the object at cHand holds onto the
// ground. Finds the matching loose Item* and calls Inventory::dropItem (virtual), which
// removes it from the bag and places it as a world object. Returns the number dropped.
int dropItemFromInventory(GameWorld* gw, const unsigned int cHand[5],
                          const char* sid, unsigned int typeCat, int qty,
                          void** outLastDropped, bool allowEquipped) {
    if (outLastDropped) *outLastDropped = 0;
    if (!gw || !sid || !sid[0] || qty <= 0) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    int dropped = 0;
    __try {
        // Re-snapshot each iteration: dropItem mutates _allItems, so a cached Item*
        // could dangle. Find the first LOOSE entry matching (sid,type) and drop it.
        for (int d = 0; d < qty; ++d) {
            const unsigned int MAXC = 64;
            InvItemEntry cur[64];
            Item* curItems[64];
            unsigned int ncur = readInvItems(inv, cur, curItems, MAXC);
            Item* victim = 0;
            // Two passes so a LOOSE copy is always preferred over a worn one: dropping the
            // worn piece when a spare lies in the bag would strip the character needlessly.
            for (unsigned int pass = 0; pass < (allowEquipped ? 2u : 1u) && !victim; ++pass) {
                for (unsigned int i = 0; i < ncur; ++i) {
                    if (pass == 0 && cur[i].equipped) continue;
                    if (cur[i].itemType != typeCat) continue;
                    if (strcmp(cur[i].stringID, sid) != 0) continue;
                    victim = curItems[i]; break;
                }
            }
            if (!victim) break;
            inv->dropItem(victim);                             // virtual: bag -> ground
            if (outLastDropped) *outLastDropped = victim;      // the now-grounded object
            ++dropped;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return dropped;
}

namespace {
// Enumerate world objects of `type` within `radius` of `center` and log one line per
// object (itemType / sid / hand / pos). Returns the count enumerated. Caller holds SEH.
unsigned int dumpWorldItemsOfType(GameWorld* gw, const Ogre::Vector3& center,
                                  float radius, itemType type, const char* label) {
    if (!g_getObjsFn) return 0;
    g_npcQuery.clear();
    g_getObjsFn(gw, &g_npcQuery, &center, radius, type, 256, 0);
    unsigned int n = g_npcQuery.size();
    char h[120];
    _snprintf(h, sizeof(h) - 1, "WORLDITEM scan type=%s(%d) n=%u r=%.1f",
              label, (int)type, n, radius);
    h[sizeof(h) - 1] = '\0'; coop::logLine(h);
    for (unsigned int i = 0; i < n; ++i) {
        RootObject* o = g_npcQuery[i]; if (!o) continue;
        unsigned int hd[5] = {0,0,0,0,0};
        readObjectHand(o, hd);
        Ogre::Vector3 p(0,0,0);
        __try { p = o->getPosition(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        GameData* gd = 0;
        __try { gd = o->getGameData(); } __except (EXCEPTION_EXECUTE_HANDLER) { gd = 0; }
        char b[260];
        _snprintf(b, sizeof(b) - 1,
            "WORLDITEM   %s sid='%s' gdtype=%u hand=%u,%u,%u,%u,%u pos=%.2f,%.2f,%.2f",
            label, gd ? gd->stringID.c_str() : "(no gd)",
            gd ? (unsigned int)gd->type : 0u,
            hd[0], hd[1], hd[2], hd[3], hd[4], p.x, p.y, p.z);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        // A screenshot cannot distinguish a loose Item from a held/equipped
        // visual. Report the actual native inventory flags alongside its hand.
        int inInventory=-1,equipped=-1,quantity=-1;
        __try {
            Item* item=reinterpret_cast<Item*>(o);
            inInventory=item->isInInventory ? 1 : 0;
            equipped=item->isEquipped ? 1 : 0;
            quantity=item->quantity;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        char identity[192]; _snprintf(identity,sizeof(identity)-1,
            "WORLDITEM IDENTITY hand=%u,%u,%u,%u,%u inventory=%d equipped=%d qty=%d",
            hd[0],hd[1],hd[2],hd[3],hd[4],inInventory,equipped,quantity);
        identity[sizeof(identity)-1]='\0'; coop::logLine(identity);
    }
    return n;
}
} // namespace

// SEH-guarded DIAGNOSTIC: enumerate WEAPON/ARMOUR/ITEM/CONTAINER world objects near the
// local leader and log each (so we can see what a dropped item became and whether the
// interest query enumerates it). The log IS the deliverable for the W0 drop_probe.
void dumpWorldItems(GameWorld* gw) {
    if (!gw || !gw->player) return;
    __try {
        if (gw->player->playerCharacters.size() == 0) return;
        Character* ld = gw->player->playerCharacters[0];
        if (!ld) return;
        Ogre::Vector3 center = ld->getPosition();
        const float r = 30.0f;
        dumpWorldItemsOfType(gw, center, r, WEAPON,    "WEAPON");
        dumpWorldItemsOfType(gw, center, r, ARMOUR,    "ARMOUR");
        dumpWorldItemsOfType(gw, center, r, ITEM,      "ITEM");
        dumpWorldItemsOfType(gw, center, r, CONTAINER, "CONTAINER");
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// SEH-guarded: count loose world items (WEAPON+ARMOUR+ITEM) within `radius` of the
// leader. Oracle cross-check that a drop actually produced an enumerable ground item.
int countWorldItemsNear(GameWorld* gw, float radius) {
    if (!gw || !gw->player || !g_getObjsFn) return 0;
    int total = 0;
    __try {
        if (gw->player->playerCharacters.size() == 0) return 0;
        Character* ld = gw->player->playerCharacters[0];
        if (!ld) return 0;
        Ogre::Vector3 center = ld->getPosition();
        const itemType kinds[] = { WEAPON, ARMOUR, ITEM };
        for (int k = 0; k < 3; ++k) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &center, radius, kinds[k], 256, 0);
            total += (int)g_npcQuery.size();
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return total; }
    return total;
}

// ---- Phase W1: world-item (ground drop) replication ------------------------
namespace {
// CONTENT fingerprint of one world item: stringID + type + qty + quality. Position is
// DELIBERATELY excluded - the join may re-ground a spawned proxy's Y slightly, so a
// pos-inclusive hash would never match host vs join. The caller tracks position
// separately (the WorldItemEntry carries x/y/z; the oracle matches pos within tolerance).
unsigned int worldItemHash(const char* sid, unsigned int type, unsigned short qty,
                           unsigned short quality) {
    unsigned int h = 2166136261u;
    if (sid) for (const char* p = sid; *p; ++p) { h ^= (unsigned char)*p; h *= 16777619u; }
    h ^= (unsigned int)type    * 2654435761u;
    h ^= (unsigned int)qty     * 40503u;
    h ^= (unsigned int)quality * 2246822519u;
    return h ? h : 1u;
}
} // namespace

unsigned int captureWorldItems(GameWorld* gw, WorldItemRaw* out, unsigned int maxOut,
                               float radius) {
    if (!gw || !gw->player || !out || maxOut == 0 || !g_getObjsFn) return 0;
    unsigned int n = 0;
    __try {
        if (gw->player->playerCharacters.size() == 0) return 0;
        Character* ld = gw->player->playerCharacters[0];
        if (!ld) return 0;
        Ogre::Vector3 center = ld->getPosition();
        // Category queries overlap. Accept only real free-floor Items and
        // deduplicate their complete registered native hands.
        const itemType kinds[] = { ITEM, WEAPON, ARMOUR };
        for (int k = 0; k < 3 && n < maxOut; ++k) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &center, radius, kinds[k], 256, 0);
            unsigned int total = g_npcQuery.size();
            for (unsigned int i = 0; i < total && n < maxOut; ++i) {
                RootObject* o = g_npcQuery[i];
                if (!o || !o->typeIsAnItem()) continue;
                Item* it = static_cast<Item*>(o);
                if (!physicalItemIsOnGround(it)) continue;
                InvItemEntry metadata;
                unsigned int hd[5] = {0,0,0,0,0};
                if (!readPhysicalItemMetadata(it,&metadata,hd)) continue;
                bool dup = false;
                for (unsigned int j = 0; j < n; ++j)
                    if (memcmp(out[j].hand,hd,sizeof(hd))==0) { dup=true; break; }
                if (dup) continue;
                Ogre::Vector3 p = it->getPosition();
                WorldItemRaw& w = out[n];
                memcpy(w.hand,hd,sizeof(hd));
                memcpy(w.stringID,metadata.stringID,sizeof(w.stringID));
                w.itemType = metadata.itemType;
                w.quantity = metadata.quantity;
                w.quality = metadata.quality;
                w.x = p.x; w.y = p.y; w.z = p.z;
                w.hash = worldItemHash(w.stringID, w.itemType, w.quantity, w.quality);
                ++n;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return n;
    }
    return n;
}

RootObject* spawnWorldItemProxy(GameWorld* gw, const char* sid, unsigned int typeCat,
                                int qty, float x, float y, float z,
                                unsigned int* outHand) {
    if (outHand) for (int i = 0; i < 5; ++i) outHand[i] = 0;
    if (!gw || !gw->theFactory || !g_createObjFn || !sid || !sid[0]) return 0;
    __try {
        GameData* tmpl = findItemTemplateImpl(gw, sid, typeCat);
        if (!tmpl) return 0;
        Ogre::Vector3 pos(x, y, z);
        Ogre::Quaternion rot = Ogre::Quaternion::IDENTITY;
        // owner=0 (unowned ground item), invisible=false (must render), no home building.
        RootObjectBase* ro = g_createObjFn(gw->theFactory, tmpl, pos, /*fromMod*/false,
                                           /*owner*/0, rot, /*cb*/0, /*container*/0,
                                           /*state*/0, /*invisible*/false, /*home*/0,
                                           /*age*/0.0f);
        if (!ro) return 0;
        // RootObjectBase is the topmost base (offset 0), so this is an address no-op
        // (same pattern as createBuilding -> RootObject*).
        RootObject* obj = reinterpret_cast<RootObject*>(ro);
        // Stacks: the factory mints a single unit; set the visible stack quantity.
        if (qty > 1) { __try { reinterpret_cast<Item*>(obj)->quantity = qty; } __except (EXCEPTION_EXECUTE_HANDLER) {} }
        // Round-trip the hand (both helpers carry their own SEH). Storing one that
        // does not resolve back to this object would be worse than storing none:
        // the caller reads an unresolvable hand as "the engine already destroyed
        // it" and drops the mapping, stranding the proxy on the ground forever.
        if (outHand) {
            unsigned int h[5] = { 0, 0, 0, 0, 0 };
            if (readObjectHand(obj, h) && resolveObjectByHand(h) == obj)
                for (int i = 0; i < 5; ++i) outHand[i] = h[i];
        }
        return obj;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void updateWorldItemProxy(RootObject* proxy, float x, float y, float z) {
    if (!proxy) return;
    __try {
        Ogre::Vector3 pos(x, y, z);
        Ogre::Quaternion rot = Ogre::Quaternion::IDENTITY;
        // setPositionRotation is virtual on Item; the proxy IS an Item.
        reinterpret_cast<Item*>(proxy)->setPositionRotation(pos, rot, /*fixedPosition*/true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool removeWorldItemProxy(GameWorld* gw, RootObject* proxy) {
    if (!gw || !proxy || !g_destroyObjFn) return false;
    __try {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        const char* previousOrigin=beginNativeWorldItemWorkOrigin("world_item_proxy_destroy");
        __try {
#endif
        return g_destroyObjFn(gw, proxy, /*justUnloaded*/false, "coop-worlditem-cull");
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int destroyWorldItemsNear(GameWorld* gw, float radius) {
    if (!gw || !gw->player || !g_getObjsFn || !g_destroyObjFn) return 0;
    int destroyed = 0;
    __try {
        if (gw->player->playerCharacters.size() == 0) return 0;
        Character* ld = gw->player->playerCharacters[0];
        if (!ld) return 0;
        Ogre::Vector3 center = ld->getPosition();
        // Collect distinct ground items first (the query enumerates one object under
        // multiple category filters), THEN destroy - destroying mutates the world, so we
        // must not destroy mid-enumeration of the shared scratch buffer.
        RootObject* victims[64]; unsigned int nv = 0;
        const itemType kinds[] = { ITEM, WEAPON, ARMOUR };
        for (int k = 0; k < 3 && nv < 64; ++k) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &center, radius, kinds[k], 256, 0);
            unsigned int total = g_npcQuery.size();
            for (unsigned int i = 0; i < total && nv < 64; ++i) {
                RootObject* o = g_npcQuery[i]; if (!o) continue;
                bool dup = false;
                for (unsigned int j = 0; j < nv; ++j) if (victims[j] == o) { dup = true; break; }
                if (!dup) victims[nv++] = o;
            }
        }
        for (unsigned int i = 0; i < nv; ++i) {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
            const char* previousOrigin=beginNativeWorldItemWorkOrigin("world_item_test_despawn");
            __try {
#endif
            if (g_destroyObjFn(gw, victims[i], /*justUnloaded*/false, "coop-worlditem-test-despawn"))
                ++destroyed;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
            } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return destroyed; }
    return destroyed;
}

// SEH-guarded DIAGNOSTIC: dump every nearby item (across ITEM/WEAPON/ARMOUR queries) so we
// can see what the engine actually reports for a UI-dropped weapon - its gd->type, its
// isInInventory flag, and distance. Used once when a drop-decrease can't be correlated to a
// ground copy, to learn WHY (not enumerated at all? enumerated but flagged in-inventory?).
void diagGroundScan(GameWorld* gw, const unsigned int cHand[5], const char* sid, float radius) {
    if (!gw || !g_getObjsFn) return;
    RootObject* ro = resolveObjectByHand(cHand);
    __try {
        // Resolve both candidate query centers: the OWNED character (what the detector uses)
        // and the player leader (what the working W1 captureWorldItems uses). Log both so we
        // can tell whether the owned-hand position is the problem.
        Ogre::Vector3 cpos(0,0,0); bool haveC = false;
        if (ro) { cpos = ro->getPosition(); haveC = true; }
        Ogre::Vector3 lpos(0,0,0); bool haveL = false;
        if (gw->player && gw->player->playerCharacters.size() > 0 && gw->player->playerCharacters[0]) {
            lpos = gw->player->playerCharacters[0]->getPosition(); haveL = true;
        }
        float dCL = (haveC && haveL)
            ? (float)sqrt((cpos.x-lpos.x)*(cpos.x-lpos.x) + (cpos.y-lpos.y)*(cpos.y-lpos.y) + (cpos.z-lpos.z)*(cpos.z-lpos.z))
            : -1.0f;
        char hb[220]; _snprintf(hb, sizeof(hb) - 1,
            "[wd] scan ownedPos=%.1f,%.1f,%.1f leaderPos=%.1f,%.1f,%.1f apart=%.1f wideR=%.0f",
            cpos.x, cpos.y, cpos.z, lpos.x, lpos.y, lpos.z, dCL, radius * 4.0f);
        hb[sizeof(hb) - 1] = '\0'; coop::logLine(hb);
        // Scan a WIDE radius around the LEADER (the center that works for W1) so a far/cursor
        // drop is still caught. Log every candidate with its distance from BOTH centers.
        Ogre::Vector3 center = haveL ? lpos : cpos;
        float wideR = radius * 4.0f;
        const itemType kinds[] = { ITEM, WEAPON, ARMOUR };
        const char* knm[] = { "ITEM", "WEAPON", "ARMOUR" };
        int logged = 0;
        for (int k = 0; k < 3; ++k) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &center, wideR, kinds[k], 256, 0);
            unsigned int n = g_npcQuery.size();
            char qb[120]; _snprintf(qb, sizeof(qb) - 1, "[wd] scan query=%s found=%u (leader-centered, R=%.0f)", knm[k], n, wideR);
            qb[sizeof(qb) - 1] = '\0'; coop::logLine(qb);
            for (unsigned int i = 0; i < n && logged < 30; ++i) {
                RootObject* o = g_npcQuery[i]; if (!o) continue;
                Item* it = reinterpret_cast<Item*>(o);
                GameData* gd = 0; __try { gd = it->getGameData(); } __except (EXCEPTION_EXECUTE_HANDLER) { gd = 0; }
                if (!gd) continue;
                int inInv = 0; __try { inInv = it->isInInventory ? 1 : 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
                Ogre::Vector3 p(0,0,0); __try { p = it->getPosition(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                float dL = (float)sqrt((p.x-lpos.x)*(p.x-lpos.x)+(p.y-lpos.y)*(p.y-lpos.y)+(p.z-lpos.z)*(p.z-lpos.z));
                float dC = (float)sqrt((p.x-cpos.x)*(p.x-cpos.x)+(p.y-cpos.y)*(p.y-cpos.y)+(p.z-cpos.z)*(p.z-cpos.z));
                char b[240]; _snprintf(b, sizeof(b) - 1,
                    "[wd]   cand sid='%s' type=%u inInv=%d dLeader=%.1f dOwned=%.1f%s",
                    gd->stringID.c_str(), (unsigned)gd->type, inInv, dL, dC,
                    (sid && sid[0] && strcmp(gd->stringID.c_str(), sid) == 0) ? " <== MATCH" : "");
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                ++logged;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// SEH-guarded: count FREE ground items (isInInventory==false) of (sid,type) within radius
// of the object at cHand. "Free" excludes the character's own worn/held copies, which the
// interest query also enumerates - so this isolates the item actually lying on the ground.
int countFreeGroundItemsNear(GameWorld* gw, const unsigned int cHand[5],
                             const char* sid, unsigned int typeCat, float radius) {
    if (!gw || !sid || !sid[0] || !g_getObjsFn) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    int count = 0;
    __try {
        Ogre::Vector3 center = ro->getPosition();
        // A dropped item enumerates under multiple category queries (W0 finding) - a
        // UI-dropped weapon often shows up only under ITEM, not WEAPON. Scan all three
        // and DEDUPE by object pointer so the same ground item isn't counted twice.
        const itemType kinds[] = { ITEM, WEAPON, ARMOUR };
        RootObject* seen[64]; unsigned int ns = 0;
        for (int k = 0; k < 3; ++k) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &center, radius, kinds[k], 256, 0);
            unsigned int n = g_npcQuery.size();
            for (unsigned int i = 0; i < n; ++i) {
                RootObject* o = g_npcQuery[i]; if (!o) continue;
                Item* it = reinterpret_cast<Item*>(o);   // WEAPON/ARMOUR/ITEM objects are Items
                GameData* gd = it->getGameData(); if (!gd) continue;
                if ((unsigned int)gd->type != typeCat) continue;
                if (strcmp(gd->stringID.c_str(), sid) != 0) continue;
                if (it->isInInventory) continue;          // skip the char's own worn/held copies
                bool dup = false;
                for (unsigned int j = 0; j < ns; ++j) if (seen[j] == o) { dup = true; break; }
                if (dup) continue;
                if (ns < 64) seen[ns++] = o;
                ++count;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return count;
}

// SEH-guarded SPIKE: pick up a FREE ground item of (sid,type) near cHand by RELOCATING the
// REAL object into the character's inventory (tryAddItem) - NO createItem. This is the
// conservation primitive that makes weapons work where fabrication fails: the dropped
// weapon already exists as a real object, so we just re-home it. Returns 1 on success.
int pickupWorldItemIntoInventory(GameWorld* gw, const unsigned int cHand[5],
                                 const char* sid, unsigned int typeCat, float radius) {
    if (!gw || !sid || !sid[0] || !g_getObjsFn) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    int picked = 0;
    __try {
        Ogre::Vector3 center = ro->getPosition();
        // Scan all categories (a dropped weapon often enumerates under ITEM, not WEAPON).
        const itemType kinds[] = { ITEM, WEAPON, ARMOUR };
        for (int k = 0; k < 3 && !picked; ++k) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &center, radius, kinds[k], 256, 0);
            unsigned int n = g_npcQuery.size();
            for (unsigned int i = 0; i < n; ++i) {
                RootObject* o = g_npcQuery[i]; if (!o) continue;
                Item* it = reinterpret_cast<Item*>(o);
                GameData* gd = it->getGameData(); if (!gd) continue;
                if ((unsigned int)gd->type != typeCat) continue;
                if (strcmp(gd->stringID.c_str(), sid) != 0) continue;
                if (it->isInInventory) continue;          // only a free ground item
                if (inv->tryAddItem(it, 1)) { picked = 1; break; } // relocate real object: bag <- ground
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return picked;
}

// SEH-guarded: position of the FIRST free ground item of (sid,type) within radius of cHand.
// Fills out[3] and returns 1 if found, else 0. The drop detector uses this to put the
// dropped weapon's world position on the wire so the peer mirrors it.
int firstFreeGroundItemPos(GameWorld* gw, const unsigned int cHand[5],
                           const char* sid, unsigned int typeCat, float radius, float out[3]) {
    if (!gw || !sid || !sid[0] || !g_getObjsFn || !out) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    int found = 0;
    __try {
        Ogre::Vector3 center = ro->getPosition();
        // A UI-dropped weapon often enumerates only under the ITEM category, not WEAPON
        // (W0 finding) - scan all three and filter by gd->type so we still locate it.
        const itemType kinds[] = { ITEM, WEAPON, ARMOUR };
        for (int k = 0; k < 3 && !found; ++k) {
            g_npcQuery.clear();
            g_getObjsFn(gw, &g_npcQuery, &center, radius, kinds[k], 256, 0);
            unsigned int n = g_npcQuery.size();
            for (unsigned int i = 0; i < n; ++i) {
                RootObject* o = g_npcQuery[i]; if (!o) continue;
                Item* it = reinterpret_cast<Item*>(o);
                GameData* gd = it->getGameData(); if (!gd) continue;
                if ((unsigned int)gd->type != typeCat) continue;
                if (strcmp(gd->stringID.c_str(), sid) != 0) continue;
                if (it->isInInventory) continue;
                Ogre::Vector3 p = it->getPosition();
                out[0] = p.x; out[1] = p.y; out[2] = p.z; found = 1; break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return found;
}

// SEH-guarded: world position of the object at hand. Fills out[3], returns 1 on success.
// The drop detector uses this as the drop position when the engine's spatial item query
// can't locate the dropped weapon on the ground (e.g. in towns) - the weapon was dropped at
// the owner's feet anyway, so the owner's position is a faithful mirror target.
int objectWorldPos(const unsigned int hand[5], float out[3]) {
    if (!out) return 0;
    RootObject* ro = resolveObjectByHand(hand);
    if (!ro) return 0;
    int ok = 0;
    __try {
        Ogre::Vector3 p = ro->getPosition();
        out[0] = p.x; out[1] = p.y; out[2] = p.z; ok = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    return ok;
}

// SEH-guarded (Phase W1b): handle-based liveness of a tracked ground item. Resolve the
// item's local engine hand and decide whether it is still a FREE ground item, WITHOUT
// the getObjectsWithinSphere query that fails in towns. Returns 1 (and fills out[3] with
// the current world position) if the item still exists and is NOT inside an inventory;
// returns 0 if it was destroyed (hand no longer resolves) or picked up (isInInventory).
// This replaces the "vanished from the spatial scan" cull, which false-culled town drops.
int groundObjectLiveness(RootObject* ro, float out[3], bool* outPickedUp) {
    if (outPickedUp) *outPickedUp = false;
    if (!ro) return 0;
    int live = 0;
    __try {
        if (!ro->typeIsAnItem()) return 0;
        Item* it = static_cast<Item*>(ro);
        if (it->isInInventory) {
            // Distinguishable from "destroyed": the object still reads, it has just
            // entered a bag. Only THIS case licenses a W1 claim - claiming on a
            // destroyed proxy would delete the author's item for no reason.
            if (outPickedUp) *outPickedUp = true;
            return 0;
        }
        Ogre::Vector3 p = ro->getPosition();
        if (out) { out[0] = p.x; out[1] = p.y; out[2] = p.z; }
        live = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { live = 0; }
    return live;
}

int groundItemLiveness(const unsigned int itemHand[5], float out[3]) {
    RootObject* ro = resolveObjectByHand(itemHand);
    if (!ro) return 0; // destroyed / no longer resolvable
    return groundObjectLiveness(ro, out, 0);
}

namespace {
bool physicalItemOnGround(Item* item) {
    typedef bool (__fastcall* OnGroundFn)(const InventoryItemBase*);
    static OnGroundFn onGround=(OnGroundFn)KenshiLib::GetRealAddress(
        &InventoryItemBase::onGround);
    return onGround && item && !item->isInInventory && !item->isEquipped && onGround(item);
}
bool inventoryContainsPhysicalItem(Inventory* inventory,Item* item) {
    if (!inventory || !item) return false;
    lektor<Item*>& all=inventory->_allItems;
    for (unsigned int i=0;i<all.size();++i) if (all[i]==item) return true;
    lektor<InventorySection*>* sections=g_getSectionsFn ? g_getSectionsFn(inventory) : 0;
    for (unsigned int s=0;sections && s<sections->size();++s) {
        InventorySection* section=(*sections)[s];
        if (!section) continue;
        const Ogre::vector<InventorySection::SectionItem>::type& entries=section->items;
        for (unsigned int i=0;i<entries.size();++i) if (entries[i].item==item) return true;
    }
    return (g_getPrimaryWeaponFn && g_getPrimaryWeaponFn(inventory)==item) ||
           (g_getSecondaryWeaponFn && g_getSecondaryWeaponFn(inventory)==item);
}
}

bool physicalItemIsOnGround(Item* item) {
    if (!item) return false;
    __try {
        unsigned int hand[5];
        RootObject* object=static_cast<RootObject*>(item);
        return object->typeIsAnItem() && readObjectHand(object,hand) &&
            resolveObjectByHand(hand)==object && physicalItemOnGround(item);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool readPhysicalItemMetadata(Item* item,InvItemEntry* out,unsigned int outHand[5]) {
    if (!item || !out || !outHand) return false;
    memset(out,0,sizeof(*out));
    memset(outHand,0,5*sizeof(unsigned int));
    __try {
        RootObject* object=static_cast<RootObject*>(item);
        if (!object->typeIsAnItem() || !readObjectHand(object,outHand) ||
            resolveObjectByHand(outHand)!=object) return false;
        GameData* data=item->getGameData();
        if (!data || data->stringID.empty() ||
            data->stringID.size()>=sizeof(out->stringID) ||
            item->quantity<1 || item->quantity>65535) return false;
        strcpy(out->stringID,data->stringID.c_str());
        out->itemType=(unsigned int)data->type;
        out->quantity=(unsigned short)item->quantity;
        out->quality=qualityBucketOf(item->quality);
        out->level=gradeLevelOf(item);
        out->equipped=item->isEquipped ? 1 : 0;
        out->slot=(unsigned char)((unsigned int)item->slotType&0xffu);
        if (out->equipped) out->section=sectionNameHash(item->inventorySection.c_str());
        GameData* maker=item->manufacturerData;
        GameData* material=item->materialData;
        if ((maker && maker->stringID.size()>=sizeof(out->manufacturer)) ||
            (material && material->stringID.size()>=sizeof(out->material))) return false;
        if (maker) strcpy(out->manufacturer,maker->stringID.c_str());
        if (material) strcpy(out->material,material->stringID.c_str());
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool readPhysicalInventoryRootOwner(RootObject* inventoryOwner,unsigned int out[5]) {
    if (!inventoryOwner || !out) return false;
    memset(out,0,5*sizeof(unsigned int));
    __try {
        RootObject* visited[8];
        unsigned int count=0;
        RootObject* owner=inventoryOwner;
        while (owner && count<8) {
            for (unsigned int i=0;i<count;++i) if (visited[i]==owner) return false;
            visited[count++]=owner;
            unsigned int key[5];
            if (!readObjectHand(owner,key) || resolveObjectByHand(key)!=owner) return false;
            if (!owner->typeIsAnItem()) {
                if (!invOf(owner)) return false;
                memcpy(out,key,sizeof(key));
                return true;
            }
            Item* bag=static_cast<Item*>(owner);
            if (!bag->isInInventory) return false;
            const hand& parent=bag->_whosInventoryWeAreIn;
            unsigned int parentHand[5]={(unsigned int)parent.type,parent.container,
                parent.containerSerial,parent.index,parent.serial};
            owner=resolveObjectByHand(parentHand);
        }
        return false; // no guessed ancestor, cycle, or unbounded container traversal
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool readPhysicalItemLocation(const unsigned int itemHand[5],unsigned int inventoryOwner[5],
                              bool* inInventory,void** outItem) {
    if (inventoryOwner) memset(inventoryOwner,0,5*sizeof(unsigned int));
    if (inInventory) *inInventory=false;
    if (outItem) *outItem=0;
    if (!itemHand || !inventoryOwner || !inInventory || !outItem) return false;
    RootObject* object=resolveObjectByHand(itemHand);
    if (!object) return false; // unloading/unreadable is never a destruction verdict
    __try {
        if (!object->typeIsAnItem()) return false;
        unsigned int actual[5];
        if (!readObjectHand(object,actual) || memcmp(actual,itemHand,sizeof(actual))!=0) return false;
        Item* item=static_cast<Item*>(object);
        if (item->isInInventory) {
            const hand& owner=item->_whosInventoryWeAreIn;
            inventoryOwner[0]=(unsigned int)owner.type;
            inventoryOwner[1]=owner.container; inventoryOwner[2]=owner.containerSerial;
            inventoryOwner[3]=owner.index; inventoryOwner[4]=owner.serial;
            RootObject* container=resolveObjectByHand(inventoryOwner);
            Inventory* inventory=container ? invOf(container) : 0;
            if (!inventory) return false;
            // The native owner hand can remain stale during detachment. Only
            // actual membership licenses a positive pickup transition.
            if (!inventoryContainsPhysicalItem(inventory,item) ||
                !readPhysicalInventoryRootOwner(container,inventoryOwner)) return false;
            *inInventory=true;
        } else if (!physicalItemOnGround(item)) return false;
        *outItem=item;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool describeGroundItem(const unsigned int itemHand[5], InvItemEntry* out, void** outItem) {
    if (outItem) *outItem=0;
    if (!out || !itemHand) return false;
    RootObject* object=resolveObjectByHand(itemHand);
    if (!object) return false;
    Item* item=static_cast<Item*>(object);
    unsigned int actual[5];
    if (!readPhysicalItemMetadata(item,out,actual) ||
        memcmp(actual,itemHand,sizeof(actual))!=0 ||
        !isConservedItemType(out->itemType) || !physicalItemIsOnGround(item)) return false;
    if (outItem) *outItem=item;
    return true;
}

// SEH-guarded (Phase W3): world position of a tracked Item* (as void*). The drop detector
// reads this off the REAL just-dropped object to author the exact cursor-drop location -
// far more accurate than the owner's feet, and it never relies on the (town-unreliable)
// spatial query. Fills out[3], returns 1 on success.
int itemWorldPos(void* item, float out[3]) {
    if (!out || !item) return 0;
    int ok = 0;
    __try {
        Ogre::Vector3 p = reinterpret_cast<Item*>(item)->getPosition();
        out[0] = p.x; out[1] = p.y; out[2] = p.z; ok = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    return ok;
}

namespace {
void rememberScenarioPickup(GameWorld*,void*,const unsigned int before[5],const unsigned int after[5]);
bool samePhysicalItemIdentity(const InvItemEntry& a,const InvItemEntry& b) {
    return a.itemType==b.itemType && a.quality==b.quality && a.level==b.level &&
        strcmp(a.stringID,b.stringID)==0 && strcmp(a.manufacturer,b.manufacturer)==0 &&
        strcmp(a.material,b.material)==0;
}
}

// Relocate only a uniquely identified EXISTING physical item. SID alone must
// never select a spare of another grade, maker, material, or condition.
int relocateWeaponToGround(GameWorld* gw,const unsigned int ownerHand[5],
                           const InvItemEntry& identity,float x,float y,float z,void** outDropped) {
    if (outDropped) *outDropped=0;
    if (!gw || !identity.stringID[0] || !isConservedItemType(identity.itemType)) return 0;
    RootObject* owner=resolveObjectByHand(ownerHand);
    Inventory* inventory=owner ? invOf(owner) : 0;
    if (!inventory) return 0;
    InvItemEntry entries[INV_ITEMS_MAX];
    Item* items[INV_ITEMS_MAX];
    bool truncated=false;
    unsigned int count=readInvItems(inventory,entries,items,INV_ITEMS_MAX,&truncated,true);
    if (truncated || count>=INV_ITEMS_MAX) return 0; // a capped read cannot prove uniqueness
    int chosen=-1;
    unsigned int matches=0;
    for (unsigned int i=0;i<count;++i) {
        if (!items[i] || !samePhysicalItemIdentity(entries[i],identity)) continue;
        if (entries[i].equipped!=identity.equipped ||
            (identity.equipped &&
             (entries[i].slot!=identity.slot || entries[i].section!=identity.section))) continue;
        bool duplicate=false;
        for (unsigned int prior=0;prior<i;++prior)
            if (items[prior]==items[i]) { duplicate=true; break; }
        if (duplicate) continue;
        ++matches; chosen=(int)i;
    }
    if (matches!=1) return 0; // exact source context and physical uniqueness, even for one candidate
    if (chosen<0) return 0;
    Item* victim=items[chosen];
    Inventory* actualInventory=inventory;
    bool nested=entries[chosen].parentIdx!=0;
    int moved=0;
    bool vetoSaved=g_invVetoSuspend; g_invVetoSuspend=true;
    __try {
        if (nested) {
            unsigned int parent=entries[chosen].parentIdx-1;
            if (parent>=count || !items[parent]) actualInventory=0;
            else actualInventory=items[parent]->getInventory();
        }
        InvItemEntry actual;
        unsigned int actualHand[5];
        if (actualInventory && readPhysicalItemMetadata(victim,&actual,actualHand) &&
            samePhysicalItemIdentity(actual,identity)) {
            // Inventory::dropItem accepts the exact loose OR equipped Item*.
            // Do not detach an arbitrary same-SID item through unequip helpers.
            actualInventory->dropItem(victim);
            if (physicalItemOnGround(victim)) {
                unsigned int afterHand[5];
                if (readObjectHand(victim,afterHand) && resolveObjectByHand(afterHand)==victim)
                    rememberScenarioPickup(gw,victim,actualHand,afterHand);
                // Preserve this pointer even if positioning fails. The caller
                // retains the physical track and retries, never drops a second copy.
                if (outDropped) *outDropped=victim;
                Ogre::Vector3 position(x,y,z);
                Ogre::Quaternion rotation=Ogre::Quaternion::IDENTITY;
                victim->setPositionRotation(position,rotation,true);
                Ogre::Vector3 observed=victim->getPosition();
                float dx=observed.x-x,dy=observed.y-y,dz=observed.z-z;
                if (dx*dx+dy*dy+dz*dz<=0.25f) moved=1;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { moved=0; }
    g_invVetoSuspend=vetoSaved;
    if (moved && nested) {
        char line[200]; _snprintf(line,sizeof(line)-1,
            "[wd] RELOCATE-NESTED sid='%s' type=%u (found inside a carried container, "
            "not at top level)",identity.stringID,identity.itemType);
        line[sizeof(line)-1]='\0'; coop::logLine(line);
    }
    return moved;
}

// SEH-guarded (Phase W3): capture the WEAPON items the object at cHand currently holds, with
// their REAL Item* handles. The drop detector remembers these per tick so that when a weapon
// leaves the bag (drop), the prior tick's handle IS the now-grounded object - trackable for a
// later pickup without re-querying the world (the spatial query fails in towns). Fills
// sids[i] (NUL-terminated, <48) and items[i] (Item* as void*); returns the count.
unsigned int captureWeaponPtrs(GameWorld* gw, const unsigned int cHand[5],
                               char (*sids)[48], void** items, unsigned int maxOut) {
    if (!gw || !sids || !items || maxOut == 0) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    const unsigned int MAXC = 64;
    InvItemEntry ent[64];
    Item* its[64];
    unsigned int ncur = readInvItems(inv, ent, its, MAXC);
    unsigned int n = 0;
    for (unsigned int i = 0; i < ncur && n < maxOut; ++i) {
        // Conserved gear only: the conservation channel tracks these by real Item*
        // handle. Stackable items stay on the W1 proxy stream.
        if (!isConservedItemType(ent[i].itemType)) continue;
        strncpy(sids[n], ent[i].stringID, 47); sids[n][47] = '\0';
        items[n] = its[i];
        ++n;
    }
    return n;
}

// SEH-guarded (Phase W3): re-home a tracked ground Item* back into the inventory of the
// object at targetHand (Inventory::tryAddItem of the EXISTING object - no fabrication). This
// is the pickup mirror of relocateWeaponToGround. Returns 1 on success. The caller guarantees
// `item` is a real, still-live object it dropped earlier (conservation); SEH guards a stale
// handle from crashing, but a destroyed object should never be passed.
namespace {
struct ScenarioPickupTransition {
    GameWorld* world; void* item; unsigned int generation,before[5],after[5];
};
ScenarioPickupTransition scenarioPickups[64];
unsigned int scenarioPickupCursor=0;
void rememberScenarioPickup(GameWorld* gw,void* item,const unsigned int before[5],
                            const unsigned int after[5]) {
    ScenarioPickupTransition& row=scenarioPickups[scenarioPickupCursor++%64];
    row.world=gw; row.item=item; row.generation=groundItemIdentityGeneration();
    memcpy(row.before,before,sizeof(row.before)); memcpy(row.after,after,sizeof(row.after));
}
}
bool readScenarioItemAfter(GameWorld* gw,const unsigned int before[5],unsigned int after[5]) {
    unsigned int generation=groundItemIdentityGeneration();
    for (unsigned int n=0;n<64 && n<scenarioPickupCursor;++n) {
        const ScenarioPickupTransition& first=scenarioPickups[(scenarioPickupCursor-1-n)%64];
        if (first.world!=gw || first.generation!=generation ||
            memcmp(before,first.before,sizeof(first.before))!=0) continue;
        unsigned int current[5]; memcpy(current,first.after,sizeof(current));
        for (unsigned int newer=n;newer>0;--newer) {
            const ScenarioPickupTransition& next=scenarioPickups[(scenarioPickupCursor-newer)%64];
            if (next.world!=gw || next.generation!=generation || next.item!=first.item) continue;
            if (memcmp(current,next.before,sizeof(current))!=0) return false;
            memcpy(current,next.after,sizeof(current));
        }
        if (resolveObjectByHand(current)!=first.item) return false;
        memcpy(after,current,sizeof(current)); return true;
    }
    return false;
}

int addItemPtrToInventory(GameWorld* gw, const unsigned int targetHand[5], void* item) {
    if (!gw || !item) return 0;
    RootObject* ro = resolveObjectByHand(targetHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    int ok = 0;
    // Sanctioned conservation pickup (W3): re-homing a REAL tracked ground item
    // whose stale _whosInventoryWeAreIn could otherwise look cross-owner to the
    // trade veto. Suspend it so the sanctioned relocation is never refused.
    bool vetoSav = g_invVetoSuspend; g_invVetoSuspend = true;
    __try {
        Item* physical=reinterpret_cast<Item*>(item);
        InvItemEntry metadata; unsigned int before[5],expectedRoot[5];
        if (readPhysicalItemMetadata(physical,&metadata,before) &&
            physicalItemIsOnGround(physical) && readPhysicalInventoryRootOwner(ro,expectedRoot) &&
            inv->tryAddItem(physical,1)) {
            unsigned int after[5],actualRoot[5]; bool inBag=false; void* actual=0;
            if (readObjectHand(physical,after) &&
                readPhysicalItemLocation(after,actualRoot,&inBag,&actual) && inBag &&
                actual==physical && memcmp(expectedRoot,actualRoot,sizeof(actualRoot))==0) {
                rememberScenarioPickup(gw,physical,before,after);
                ok=1;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    g_invVetoSuspend = vetoSav;
    return ok;
}

// Actual-engine scenario fixture only: one explicit additional loose native
// object. Production DROP application never calls the factory.
bool seedGearIdentityVariant(GameWorld* gw,const unsigned int ownerHand[5],
                              const InvItemEntry& identity,void** outItem) {
    if (outItem) *outItem=0;
    if (!gw || !outItem || identity.quantity!=1 || identity.equipped ||
        !isConservedItemType(identity.itemType)) return false;
    RootObject* owner=resolveObjectByHand(ownerHand);
    Inventory* inventory=owner ? invOf(owner) : 0;
    unsigned int expectedRoot[5];
    if (!inventory || !readPhysicalInventoryRootOwner(owner,expectedRoot)) return false;
    Item* fixture=fabricateItem(gw,identity.stringID,identity.itemType,identity.quality,
                               identity.manufacturer,identity.material,identity.level);
    if (!fixture) return false;
    bool valid=false;
    __try {
        if (inventory->tryAddItem(fixture,1)) {
            // tryAddItem may choose a spare weapon slot. Stage this fixture
            // through the native loose-section path, never forge worn flags.
            if (fixture->isEquipped) unequipToLoose(inventory,fixture);
            InvItemEntry actual; memset(&actual,0,sizeof(actual));
            unsigned int hand[5]={0},root[5]={0}; bool inBag=false; void* physical=0;
            bool metadataRead=readPhysicalItemMetadata(fixture,&actual,hand);
            valid=metadataRead &&
                samePhysicalItemIdentity(actual,identity) && actual.quantity==1 && !actual.equipped &&
                readPhysicalItemLocation(hand,root,&inBag,&physical) && inBag && physical==fixture &&
                memcmp(expectedRoot,root,sizeof(root))==0;
            if (!valid) {
                char b[360]; _snprintf(b,sizeof(b)-1,
                    "[scenario] WIDENT fixture-detail metadata=%d expectedLevel=%u actualLevel=%u "
                    "expectedQuality=%u actualQuality=%u equipped=%u inBag=%d sameObject=%d "
                    "sameIdentity=%d expectedRoot=%u,%u,%u,%u,%u actualRoot=%u,%u,%u,%u,%u",
                    metadataRead ? 1 : 0,(unsigned)identity.level,(unsigned)actual.level,
                    (unsigned)identity.quality,(unsigned)actual.quality,(unsigned)actual.equipped,
                    inBag ? 1 : 0,physical==fixture ? 1 : 0,
                    metadataRead && samePhysicalItemIdentity(actual,identity) ? 1 : 0,
                    expectedRoot[0],expectedRoot[1],expectedRoot[2],expectedRoot[3],expectedRoot[4],
                    root[0],root[1],root[2],root[3],root[4]);
                b[sizeof(b)-1]='\0'; coop::logLine(b);
            }
        }
        if (!valid && fixture->isInInventory) {
            const hand& holder=fixture->_whosInventoryWeAreIn;
            unsigned int key[5]={(unsigned int)holder.type,holder.container,
                holder.containerSerial,holder.index,holder.serial};
            RootObject* actualOwner=resolveObjectByHand(key);
            Inventory* actualInventory=actualOwner ? invOf(actualOwner) : 0;
            if (inventoryContainsPhysicalItem(actualInventory,fixture)) {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                const char* previousOrigin=beginNativeWorldItemWorkOrigin("inventory_rejected_identity_fixture_remove");
                __try {
#endif
                actualInventory->removeItemAutoDestroy(fixture,1);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
            }
        } else if (!valid) removeWorldItemProxy(gw,fixture);
    } __except (EXCEPTION_EXECUTE_HANDLER) { valid=false; }
    if (!valid) {
        coop::logLine("[scenario] WIDENT fixture rejected (actual native grade/provenance/hand/membership not exact)");
        return false;
    }
    *outItem=fixture;
    return true;
}

bool pickScenarioPhysicalItem(GameWorld* gw,const unsigned int owner[5],const char* sid,
                              unsigned int type,unsigned int outHand[5],InvItemEntry* out) {
    if (!gw || !out || !outHand || !containerInventoryAvailable(owner)) return false;
    Inventory* inv=invOf(resolveObjectByHand(owner));
    InvItemEntry rows[INV_ITEMS_MAX]; Item* items[INV_ITEMS_MAX]; bool truncated=false;
    unsigned int n=readInvItems(inv,rows,items,INV_ITEMS_MAX,&truncated,true);
    if (truncated || n>=INV_ITEMS_MAX) return false;
    unsigned int matches=0;
    for (unsigned int i=0;i<n;++i) {
        if (type ? rows[i].itemType!=type : !isConservedItemType(rows[i].itemType)) continue;
        if (sid && sid[0] && strcmp(sid,rows[i].stringID)!=0) continue;
        InvItemEntry actual; unsigned int key[5],root[5]; bool inBag=false; void* physical=0;
        if (!readPhysicalItemMetadata(items[i],&actual,key) ||
            !readPhysicalItemLocation(key,root,&inBag,&physical) || !inBag ||
            physical!=items[i] || memcmp(root,owner,sizeof(root))!=0) return false;
        if (actual.quantity!=1) return false; // never call a whole-stack drop one unit
        if (++matches>1) return false;
        *out=actual; memcpy(outHand,key,sizeof(key));
    }
    return matches==1;
}

namespace {
bool scenarioBagUnits(GameWorld* gw,const unsigned int owner[5],const char* sid,
                       unsigned int type,int* units) {
    *units=0;
    if (!containerInventoryAvailable(owner)) return false;
    InvItemEntry rows[INV_ITEMS_MAX]; Item* items[INV_ITEMS_MAX]; bool truncated=false;
    unsigned int n=readInvItems(invOf(resolveObjectByHand(owner)),rows,items,INV_ITEMS_MAX,&truncated,true);
    if (truncated || n>=INV_ITEMS_MAX) return false;
    for (unsigned int i=0;i<n;++i) {
        InvItemEntry row; unsigned int key[5],root[5]; bool inBag=false; void* physical=0;
        if (!readPhysicalItemMetadata(items[i],&row,key) ||
            !readPhysicalItemLocation(key,root,&inBag,&physical) || !inBag ||
            physical!=items[i] || memcmp(root,owner,sizeof(root))!=0) return false;
        if (row.itemType==type && strcmp(row.stringID,sid)==0) *units+=row.quantity;
    }
    return true;
}
}
bool sampleScenarioItem(GameWorld* gw,const unsigned int bag[5],
                        const unsigned int source[5],const char* sid,unsigned int type,
                        const unsigned int itemHand[5],ScenarioItemSample* out) {
    if (!gw || !sid || !sid[0] || !out) return false;
    memset(out,0,sizeof(*out));
    if (!scenarioBagUnits(gw,bag,sid,type,&out->bag)) return false;
    if (source && !scenarioBagUnits(gw,source,sid,type,&out->source)) return false;
    // Game-thread only; retain a reusable census buffer instead of a large stack allocation.
    static GroundItemRow ground[4096];
    GroundItemCensusStatus status;
    unsigned int n=captureLoadedGroundItems(gw,ground,4096,&status);
    if (!status.complete) return false;
    for (unsigned int i=0;i<n;++i) {
        bool duplicate=false;
        for (unsigned int j=0;j<i;++j)
            if (memcmp(ground[j].hand,ground[i].hand,sizeof(ground[i].hand))==0) {
                duplicate=true; break;
            }
        if (duplicate) continue;
        InvItemEntry row; unsigned int key[5];
        Item* physical=reinterpret_cast<Item*>(resolveObjectByHand(ground[i].hand));
        if (!readPhysicalItemMetadata(physical,&row,key) ||
            memcmp(key,ground[i].hand,sizeof(key))!=0 || !physicalItemIsOnGround(physical))
            return false; // unclassified floor object is not proven irrelevant
        if (row.itemType==type && strcmp(row.stringID,sid)==0) out->ground+=row.quantity;
    }
    if (itemHand && (itemHand[3] || itemHand[4])) {
        unsigned int root[5],actual[5]; bool inBag=false; void* physical=0; InvItemEntry row;
        if (!readPhysicalItemLocation(itemHand,root,&inBag,&physical) ||
            !readPhysicalItemMetadata(reinterpret_cast<Item*>(physical),&row,actual) ||
            memcmp(actual,itemHand,sizeof(actual))!=0 || row.quantity!=1 ||
            row.itemType!=type || strcmp(row.stringID,sid)!=0) return false;
        memcpy(out->itemHand,actual,sizeof(actual));
        out->metadataHash=invEntryHash(row);
        if (!inBag) out->location=1;
        else if (memcmp(root,bag,sizeof(root))==0) out->location=2;
        else if (source && memcmp(root,source,sizeof(root))==0) out->location=3;
        else return false;
    }
    return true;
}

// Use the original native user mutation path, not the mirror's veto suspension.
int dropPhysicalItemByHand(GameWorld* gw,const unsigned int itemHand[5],
                           unsigned int outAfterItemHand[5]) {
    if (!gw || !itemHand || !outAfterItemHand) return 0;
    unsigned int root[5]; bool inBag=false; void* physical=0;
    if (!readPhysicalItemLocation(itemHand,root,&inBag,&physical) || !inBag) return 0;
    Item* item=reinterpret_cast<Item*>(physical);
    int dropped=0;
    __try {
        const hand& holder=item->_whosInventoryWeAreIn;
        unsigned int key[5]={(unsigned int)holder.type,holder.container,
            holder.containerSerial,holder.index,holder.serial};
        RootObject* actualOwner=resolveObjectByHand(key);
        Inventory* inventory=actualOwner ? invOf(actualOwner) : 0;
        if (inventoryContainsPhysicalItem(inventory,item)) {
            inventory->dropItem(item);
            unsigned int after[5];
            if (physicalItemIsOnGround(item) && readObjectHand(item,after)) {
                rememberScenarioPickup(gw,physical,itemHand,after);
                memcpy(outAfterItemHand,after,sizeof(after));
                dropped=1;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { dropped=0; }
    return dropped;
}

int pickupPhysicalItemByHand(GameWorld* gw,const unsigned int ownerHand[5],
                            const unsigned int itemHand[5],unsigned int outAfterItemHand[5]) {
    if (!gw || !ownerHand || !itemHand || !outAfterItemHand) return 0;
    RootObject* owner=resolveObjectByHand(ownerHand);
    Inventory* inventory=owner ? invOf(owner) : 0;
    unsigned int expectedRoot[5],unused[5]; bool inBag=false; void* physical=0;
    if (!inventory || !readPhysicalInventoryRootOwner(owner,expectedRoot) ||
        !readPhysicalItemLocation(itemHand,unused,&inBag,&physical) || inBag) return 0;
    Item* item=reinterpret_cast<Item*>(physical);
    int moved=0;
    __try {
        if (inventory->tryAddItem(item,1)) {
            unsigned int after[5],actualRoot[5]; void* actual=0;
            if (readObjectHand(item,after) &&
                readPhysicalItemLocation(after,actualRoot,&inBag,&actual) && inBag &&
                actual==physical && memcmp(actualRoot,expectedRoot,sizeof(actualRoot))==0) {
                rememberScenarioPickup(gw,physical,itemHand,after);
                memcpy(outAfterItemHand,after,sizeof(after));
                moved=1;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { moved=0; }
    return moved;
}

namespace {
bool appendPickupInventoryItem(Item* item,Item** items,unsigned int* count,
                                unsigned int capacity) {
    if (!itemPtrLive(item) || *count==capacity) return false;
    items[(*count)++]=item;
    return true;
}
bool readPickupInventoryMembers(Inventory* inventory,Item** items,
                                unsigned int capacity,unsigned int* count) {
    *count=0;
    if (!inventory || !g_getSectionsFn || !g_getPrimaryWeaponFn ||
        !g_getSecondaryWeaponFn) return false;
    __try {
        const lektor<Item*>& loose=inventory->_allItems;
        if (loose.size()>capacity) return false;
        for (unsigned int i=0;i<loose.size();++i)
            if (!appendPickupInventoryItem(loose[i],items,count,capacity)) return false;
        lektor<InventorySection*>* sections=g_getSectionsFn(inventory);
        if (!sections || sections->size()>INV_SNAPSHOT_ITEMS_MAX) return false;
        for (unsigned int s=0;s<sections->size();++s) {
            InventorySection* section=(*sections)[s];
            if (!section || section->parentInventory!=inventory) return false;
            const Ogre::vector<InventorySection::SectionItem>::type& entries=section->items;
            if (entries.size()>capacity-*count) return false;
            for (unsigned int i=0;i<entries.size();++i)
                if (!appendPickupInventoryItem(entries[i].item,items,count,capacity)) return false;
        }
        Item* primary=g_getPrimaryWeaponFn(inventory);
        Item* secondary=g_getSecondaryWeaponFn(inventory);
        if (primary && !appendPickupInventoryItem(primary,items,count,capacity)) return false;
        if (secondary && !appendPickupInventoryItem(secondary,items,count,capacity)) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool capturePickupInventoryRows(GameWorld* gw,const unsigned int ownerHand[5],
        NativeEnvironmentInventoryRow* rows,unsigned int* outCount) {
    *outCount=0;
    if (!gw || !ownerHand || !rows) return false;
    RootObject* owner=resolveObjectByHand(ownerHand);
    Inventory* inventory=owner ? invOf(owner) : 0;
    if (!inventory) return false;
    // Game-thread only: this is the exact bounded native inventory tree.
    static Inventory* pending[64];
    static RootObject* holders[64];
    static Item* members[2*INV_SNAPSHOT_ITEMS_MAX+2];
    pending[0]=inventory; holders[0]=owner;
    unsigned int queued=1,totalItems=0;
    __try {
        if (owner->getDataType()!=CHARACTER) return false;
        for (unsigned int q=0;q<queued;++q) {
            Inventory* current=pending[q];
            RootObject* holder=holders[q];
            unsigned int root[5],holderKey[5];
            if (current->owner!=holder || !readObjectHand(holder,holderKey) ||
                resolveObjectByHand(holderKey)!=holder ||
                !readPhysicalInventoryRootOwner(holder,root) ||
                memcmp(root,ownerHand,sizeof(root))!=0) return false;
            unsigned int count=0;
            if (!readPickupInventoryMembers(current,members,
                    (unsigned int)(sizeof(members)/sizeof(members[0])),&count)) return false;
            // Native sections and _allItems legitimately expose the same Item*.
            std::sort(members,members+count,std::less<Item*>());
            count=(unsigned int)(std::unique(members,members+count)-members);
            if (count>INV_SNAPSHOT_ITEMS_MAX-totalItems) return false;
            for (unsigned int i=0;i<count;++i) {
                Item* item=members[i];
                InvItemEntry actual; unsigned int key[5];
                if (!readPhysicalItemMetadata(item,&actual,key) || !item->isInInventory)
                    return false;
                const hand& nativeHolder=item->_whosInventoryWeAreIn;
                unsigned int actualHolder[5]={(unsigned int)nativeHolder.type,
                    nativeHolder.container,nativeHolder.containerSerial,
                    nativeHolder.index,nativeHolder.serial};
                if (memcmp(actualHolder,holderKey,sizeof(actualHolder))!=0) return false;
                LockedArmour* locked=item->isLockedArmour();
                actual.locked=locked && locked->lock ? 1 : 0;
                for (unsigned int prior=0;prior<totalItems;++prior)
                    if (!memcmp(rows[prior].hand,key,20)) return false;
                if (holder!=owner) {
                    unsigned int parent=0;
                    for (unsigned int prior=0;prior<totalItems;++prior)
                        if (!memcmp(rows[prior].hand,holderKey,20)) {
                            parent=prior+1;break;
                        }
                    if (!parent || parent>65535) return false;
                    actual.parentIdx=(unsigned short)parent;
                }
                rows[totalItems].item=actual;
                memcpy(rows[totalItems].hand,key,20);
                ++totalItems;
                Inventory* nested=item->getInventory();
                if (!nested) continue;
                if (queued==sizeof(pending)/sizeof(pending[0])) return false;
                for (unsigned int p=0;p<queued;++p)
                    if (pending[p]==nested) return false; // shared subtree or cycle
                pending[queued]=nested; holders[queued]=item; ++queued;
            }
        }
        for (unsigned int i=0;i<totalItems;++i) {
            RootObject* object=resolveObjectByHand(rows[i].hand);
            if (!object || !object->typeIsAnItem()) return false;
            Item* item=static_cast<Item*>(object);
            InvItemEntry again;unsigned int key[5];
            if (!readPhysicalItemMetadata(item,&again,key) ||
                memcmp(key,rows[i].hand,20) || !item->isInInventory) return false;
            LockedArmour* locked=item->isLockedArmour();
            again.locked=locked && locked->lock ? 1 : 0;
            const InvItemEntry& before=rows[i].item;
            if (!samePhysicalItemIdentity(again,before) ||
                again.quantity!=before.quantity || again.locked!=before.locked ||
                again.equipped!=before.equipped || again.slot!=before.slot ||
                again.section!=before.section) return false;
            const unsigned int* holder=before.parentIdx ?
                rows[before.parentIdx-1].hand : ownerHand;
            const hand& nativeHolder=item->_whosInventoryWeAreIn;
            unsigned int actualHolder[5]={(unsigned int)nativeHolder.type,
                nativeHolder.container,nativeHolder.containerSerial,
                nativeHolder.index,nativeHolder.serial};
            if (memcmp(holder,actualHolder,20)) return false;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    *outCount=totalItems;
    return true;
}
}

bool captureEnvironmentPickupInventory(GameWorld* gw,const unsigned int ownerHand[5],
        std::vector<NativeEnvironmentInventoryRow>& out) {
    out.clear();
    static NativeEnvironmentInventoryRow rows[INV_SNAPSHOT_ITEMS_MAX];
    unsigned int count=0;
    if (!capturePickupInventoryRows(gw,ownerHand,rows,&count)) return false;
    try { out.assign(rows,rows+count);return true; }
    catch (...) { out.clear();return false; }
}
bool relocateEnvironmentPickupReplica(GameWorld* gw,const unsigned int actorHand[5],
        const EnvironmentNativeRow& source) {
    if (!gw || !actorHand || !environmentPickupSourceCurrent(gw,source)) return false;
    __try {
        RootObject* actor=resolveObjectByHand(actorHand);
        RootObject* root=resolveObjectByHand(source.hand);
        Inventory* inventory=actor?invOf(actor):0;
        unsigned int actual[5],holder[5];InvItemEntry metadata;
        if (!actor || actor->getDataType()!=CHARACTER || !inventory || inventory->owner!=actor ||
            !readObjectHand(actor,actual) || memcmp(actual,actorHand,20) ||
            !readPhysicalInventoryRootOwner(actor,holder) || memcmp(holder,actorHand,20) ||
            !root || !root->typeIsAnItem() ||
            !readPhysicalItemMetadata(static_cast<Item*>(root),&metadata,actual) ||
            memcmp(actual,source.hand,20) || !samePhysicalItemIdentity(metadata,source.object.item) ||
            metadata.quantity!=source.object.item.quantity ||
            environmentPickupInsertionAllowed(inventory,static_cast<Item*>(root))!=1) return false;
        // The exact native grant bypasses only this actor's insertion gate.
        // Never retain/dereference the input after a possible native merge.
        return inventory->tryAddItem(static_cast<Item*>(root),source.object.item.quantity);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#ifdef KENSHICOOP_HARNESS

bool readEnvironmentPickupUnits(GameWorld* gw,const unsigned int ownerHand[5],
                                const InvItemEntry& identity,u32* outUnits) {
    if (outUnits) *outUnits=0;
    if (!outUnits || !identity.stringID[0] ||
        !memchr(identity.stringID,0,sizeof(identity.stringID)) ||
        !memchr(identity.manufacturer,0,sizeof(identity.manufacturer)) ||
        !memchr(identity.material,0,sizeof(identity.material))) return false;
    static NativeEnvironmentInventoryRow rows[INV_SNAPSHOT_ITEMS_MAX];
    unsigned int count=0;
    if (!capturePickupInventoryRows(gw,ownerHand,rows,&count)) return false;
    u32 units=0;
    for (unsigned int i=0;i<count;++i) {
        const InvItemEntry& actual=rows[i].item;
        if (samePhysicalItemIdentity(actual,identity) && actual.locked==identity.locked) {
            if (actual.quantity>~(u32)0-units) return false;
            units+=actual.quantity;
        }
    }
    *outUnits=units;
    return true;
}

// tryAddItem may consume or merge its input. Find the original address only
// through a fresh, complete destination inventory census before using it again.
bool readOriginalAfterTryAdd(GameWorld* gw,const unsigned int actorHand[5],
        const InvItemEntry& expected,const void* original,unsigned int outHand[5]) {
    std::vector<NativeEnvironmentInventoryRow> rows;
    if (!original || !captureEnvironmentPickupInventory(gw,actorHand,rows)) return false;
    unsigned matches=0;
    for (unsigned i=0;i<rows.size();++i) {
        RootObject* live=resolveObjectByHand(rows[i].hand);
        if (live!=original) continue;
        unsigned int root[5];bool inInventory=false;void* located=0;
        if (++matches!=1 || !samePhysicalItemIdentity(rows[i].item,expected) ||
            rows[i].item.quantity!=expected.quantity || rows[i].item.locked!=expected.locked ||
            !readPhysicalItemLocation(rows[i].hand,root,&inInventory,&located) ||
            !inInventory || located!=original || memcmp(root,actorHand,sizeof(root))) return false;
        memcpy(outHand,rows[i].hand,5*sizeof(unsigned int));
    }
    return matches==1;
}

bool readOriginalEnvironmentGroupItemSourceReference(GameWorld* gw,
        const unsigned int actorHand[5],const unsigned int itemHand[5],
        const NativeEnvironmentGroupSource& source,const InvItemEntry& expected,
        const void* originalItem,bool* referencesSource) {
    if (referencesSource) *referencesSource=false;
    if (!gw || !actorHand || !itemHand || !referencesSource || !originalItem ||
        !source.complete || source.identityGeneration!=groundItemIdentityGeneration()) return false;
    __try {
        hand groupHand(source.groupHand[3],source.groupHand[4],
            (itemType)source.groupHand[0],source.groupHand[1],source.groupHand[2]);
        RootObjectBase* group=groupHand.getRootObjectBase();
        NativeEnvironmentGroupSource current={};
        unsigned int root[5],actual[5];bool inInventory=false;void* located=0;
        InvItemEntry metadata;
        if (!group || !readNativeEnvironmentGroupSource(group,&current) ||
            memcmp(&current,&source,sizeof(source)) ||
            !readPhysicalItemLocation(itemHand,root,&inInventory,&located) ||
            !inInventory || located!=originalItem || memcmp(root,actorHand,sizeof(root)) ||
            !readPhysicalItemMetadata(static_cast<Item*>(located),&metadata,actual) ||
            memcmp(actual,itemHand,sizeof(actual)) ||
            !samePhysicalItemIdentity(metadata,expected) || metadata.quantity!=expected.quantity)
            return false;
        const void* link=static_cast<Item*>(located)->itemGroup;
        if (link && link!=group) return false; // a different group is not a clean release
        *referencesSource=link==group;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool requestOriginalEnvironmentGroupPickup(GameWorld* gw,const unsigned int ownerHand[5],
        const unsigned int itemHand[5],const NativeEnvironmentGroupSource& source) {
    if (!gw || !gw->player || !ownerHand || !itemHand || !g_addOrderFn ||
        !source.complete || source.identityGeneration!=groundItemIdentityGeneration() ||
        environmentItemInteraction(itemHand)<0) return false;
    RootObject* actor=resolveObjectByHand(ownerHand);
    RootObject* object=resolveObjectByHand(itemHand);
    if (!actor || !object || !invOf(actor)) return false;
    __try {
        if (actor->getDataType()!=CHARACTER || !object->typeIsAnItem()) return false;
        Character* character=static_cast<Character*>(actor);
        bool nativePlayer=false;
        for (unsigned int i=0;i<gw->player->playerCharacters.size();++i)
            if (gw->player->playerCharacters[i]==character) { nativePlayer=true;break; }
        if (!nativePlayer) return false; // scenario also proves current network ownership
        Item* item=static_cast<Item*>(object);
        unsigned int actual[5];
        NativeEnvironmentGroupSource observed;
        NativeEnvironmentGroupChildState child;
        bool hasChild=false;
        if (!readObjectHand(item,actual) || memcmp(actual,itemHand,sizeof(actual)) ||
            !item->itemGroup || !item->isPhysical() || item->isInInventory || item->isEquipped ||
            !readNativeEnvironmentGroupSource(item->itemGroup,&observed) ||
            memcmp(&observed,&source,sizeof(source)) ||
            !readNativeEnvironmentGroupChild(gw,source,&child,&hasChild) || !hasChild ||
            memcmp(child.hand,itemHand,sizeof(child.hand)) ||
            !environmentObservedGroupChildSafe(gw,source,itemHand)) return false;
        Building* destination=0;
        const hand& inside=item->isInsideBuilding;
        if (inside.index || inside.serial) {
            unsigned int parent[5]={(unsigned int)inside.type,inside.container,
                inside.containerSerial,inside.index,inside.serial};
            RootObject* building=resolveObjectByHand(parent);
            if (!building || building->getDataType()!=BUILDING) return false;
            destination=static_cast<Building*>(building);
        }
        const Ogre::Vector3 position=item->getPosition();
        g_addOrderFn(character,destination,(int)PICKUP,item,false,true,&position);
        return true; // native permission and the later complete census decide success
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

#ifdef KENSHICOOP_HARNESS
void logNativeTryAddMismatch(const char* field,const void* actual,const void* expected,size_t size) {
    const unsigned char* a=static_cast<const unsigned char*>(actual);
    const unsigned char* b=static_cast<const unsigned char*>(expected);
    for (size_t i=0;i<size;++i) if (a[i]!=b[i]) {
        char line[192];_snprintf(line,sizeof(line),
            "[environment-native] GROUP-TRYADD MISMATCH field=%s offset=%u actual=%u expected=%u ack=0",
            field,(unsigned)i,(unsigned)a[i],(unsigned)b[i]);
        line[sizeof(line)-1]=0;coop::logLine(line);
        return;
    }
}
#endif
bool probeOriginalEnvironmentGroupTryAdd(GameWorld* gw,const unsigned int actorHand[5],
        const NativeEnvironmentGroupSource& source,const NativeEnvironmentGroupChildState& expected,
        OriginalGroupTryAddObservation* after) {
    if (after) memset(after,0,sizeof(*after));
    if (!gw || !gw->player || !actorHand || !after || !source.complete ||
        source.identityGeneration!=groundItemIdentityGeneration() ||
        !(expected.hand[3] || expected.hand[4])) {
#ifdef KENSHICOOP_HARNESS
        coop::logLine("[environment-native] GROUP-TRYADD PREFLIGHT stage=input_or_generation ack=0");
#endif
        return false;
    }
    NativeEnvironmentGroupRead before={};
    const char* reject=0;
    if (!readNativeEnvironmentGroupByIdentity(gw,source.sourceName,source.instanceID,
            source.groupSID,source.placement,&before)) reject="source_read";
    else if (!before.hasChild) reject="source_empty";
    else if (memcmp(&before.source,&source,sizeof(source))) {
        reject="source_identity";
#ifdef KENSHICOOP_HARNESS
        logNativeTryAddMismatch("source",&before.source,&source,sizeof(source));
#endif
    }
    else if (memcmp(before.child.hand,expected.hand,sizeof(expected.hand))) reject="child_hand";
    else if (memcmp(before.child.parent,expected.parent,sizeof(expected.parent))) reject="child_parent";
    else if (memcmp(before.child.owner,expected.owner,sizeof(expected.owner))) reject="child_owner";
    else if (memcmp(before.child.persistent,expected.persistent,sizeof(expected.persistent))) reject="child_persistent";
    else if (!environment::same(before.child.state,expected.state)) {
        reject="child_state_bytes";
#ifdef KENSHICOOP_HARNESS
        logNativeTryAddMismatch("state_after_id",&before.child.state.item,
            &expected.state.item,sizeof(EnvironmentItemObject)-sizeof(expected.state.id));
#endif
    }
    else if (!environmentObservedGroupChildSafe(gw,source,expected.hand)) reject="child_mutation_guard";
    if (reject) {
#ifdef KENSHICOOP_HARNESS
        char line[256];_snprintf(line,sizeof(line),
            "[environment-native] GROUP-TRYADD PREFLIGHT stage=%s child=%u,%u,%u,%u,%u ack=0",
            reject,expected.hand[0],expected.hand[1],expected.hand[2],expected.hand[3],expected.hand[4]);
        line[sizeof(line)-1]=0;coop::logLine(line);
#endif
        return false;
    }
    RootObject* actor=resolveObjectByHand(actorHand);
    RootObject* physical=resolveObjectByHand(expected.hand);
    if (!actor || !physical) {
#ifdef KENSHICOOP_HARNESS
        coop::logLine(actor ? "[environment-native] GROUP-TRYADD PREFLIGHT stage=item_resolution ack=0" :
            "[environment-native] GROUP-TRYADD PREFLIGHT stage=actor_resolution ack=0");
#endif
        return false;
    }
    __try {
        if (actor->getDataType()!=CHARACTER || !physical->typeIsAnItem()) {
#ifdef KENSHICOOP_HARNESS
            coop::logLine("[environment-native] GROUP-TRYADD PREFLIGHT stage=actor_or_item_type ack=0");
#endif
            return false;
        }
        Character* character=static_cast<Character*>(actor);
        bool nativePlayer=false;
        for (unsigned int i=0;i<gw->player->playerCharacters.size();++i)
            if (gw->player->playerCharacters[i]==character) { nativePlayer=true;break; }
        Inventory* inventory=invOf(actor);
        unsigned int actualActor[5],root[5],actualItem[5];
        InvItemEntry metadata;
        Item* item=static_cast<Item*>(physical);
        NativeEnvironmentGroupSource linkedSource={};
        hand groupHand(source.groupHand[3],source.groupHand[4],
            (itemType)source.groupHand[0],source.groupHand[1],source.groupHand[2]);
        RootObjectBase* group=groupHand.getRootObjectBase();
        reject=0;
        if (!nativePlayer) reject="native_player";
        else if (!isPlayerSquad(gw,character)) reject="player_squad";
        else if (!inventory) reject="actor_inventory";
        else if (inventory->owner!=actor) reject="inventory_owner";
        else if (!readObjectHand(actor,actualActor) || memcmp(actualActor,actorHand,sizeof(actualActor))) reject="actor_hand";
        else if (!readPhysicalInventoryRootOwner(actor,root) || memcmp(root,actorHand,sizeof(root))) reject="actor_root";
        else if (!readPhysicalItemMetadata(item,&metadata,actualItem)) reject="item_metadata";
        else if (memcmp(actualItem,expected.hand,sizeof(actualItem))) reject="item_hand";
        else if (!samePhysicalItemIdentity(metadata,expected.state.item)) reject="item_identity";
        else if (metadata.quantity!=expected.state.item.quantity) reject="item_quantity";
        else if (metadata.equipped || item->isInInventory || !item->isPhysical()) reject="item_physical_state";
        // Native onGround rejects every itemGroup member. A physical group
        // child instead belongs to the exact registered source outside bags.
        else if (item->getInventory() || !item->getInventoryWeAreIn().isNull()) reject="item_location";
        else if (!item->itemGroup) reject="item_group_link";
        else if (!group || static_cast<const void*>(item->itemGroup)!=static_cast<const void*>(group) ||
            !readNativeEnvironmentGroupSource(group,&linkedSource) ||
            memcmp(&linkedSource,&source,sizeof(source))) reject="item_group_source";
        else if (!item->getGameData()) reject="item_recipe";
        else if (!inventory->hasRoomForItem(item->getGameData())) reject="inventory_room";
        if (reject) {
#ifdef KENSHICOOP_HARNESS
            char line[256];_snprintf(line,sizeof(line),
                "[environment-native] GROUP-TRYADD PREFLIGHT stage=%s actor=%u,%u,%u,%u,%u child=%u,%u,%u,%u,%u ack=0",
                reject,actorHand[0],actorHand[1],actorHand[2],actorHand[3],actorHand[4],
                expected.hand[0],expected.hand[1],expected.hand[2],expected.hand[3],expected.hand[4]);
            line[sizeof(line)-1]=0;coop::logLine(line);
#endif
            return false;
        }
        unsigned int beforeUnits=0;
        if (!readEnvironmentPickupUnits(gw,actorHand,expected.state.item,&beforeUnits)) {
#ifdef KENSHICOOP_HARNESS
            coop::logLine("[environment-native] GROUP-TRYADD PREFLIGHT stage=actor_units_census ack=0");
#endif
            return false;
        }
        const bool beforeReadSafe=environmentObservedGroupChildReadSafe(gw,source,expected.hand);
        const bool beforeMutationSafe=environmentObservedGroupChildSafe(gw,source,expected.hand);
        if (!beforeReadSafe || !beforeMutationSafe) {
#ifdef KENSHICOOP_HARNESS
            char line[192];_snprintf(line,sizeof(line),
                "[environment-native] GROUP-TRYADD PREFLIGHT stage=child_safety read=%d mutation=%d ack=0",
                beforeReadSafe?1:0,beforeMutationSafe?1:0);
            line[sizeof(line)-1]=0;coop::logLine(line);
#endif
            return false;
        }
        after->originalItem=item; // address token only after the native add
        char line[768];
        _snprintf(line,sizeof(line)-1,
            "[environment-native] GROUP-TRYADD BEFORE child=%u,%u,%u,%u,%u occupied=1 respawn=%.9g actor=%u,%u,%u,%u,%u units=%u qty=%u targetReadSafe=%d targetMutationSafe=%d",
            expected.hand[0],expected.hand[1],expected.hand[2],expected.hand[3],expected.hand[4],
            before.respawnTime,actorHand[0],actorHand[1],actorHand[2],actorHand[3],actorHand[4],
            beforeUnits,(unsigned)metadata.quantity,beforeReadSafe?1:0,beforeMutationSafe?1:0);
        line[sizeof(line)-1]=0;coop::logLine(line);
        // This is the only mutation in the probe. The native return is evidence,
        // never an accepted pickup until the complete source/actor census agrees.
        after->nativeReturned=inventory->tryAddItem(item,metadata.quantity);
        // The input may have been consumed by a native merge. Establish its
        // current inventory membership and live identity before any later read
        // of the surviving Item or the source's child relationship.
        after->originalItemInActorInventory=readOriginalAfterTryAdd(gw,actorHand,
            expected.state.item,after->originalItem,after->originalItemAfterHand);
        if (!after->originalItemInActorInventory) return true; // caller rejects unsupported transition
        NativeEnvironmentGroupRead observed={};
        after->sourceReadable=readNativeEnvironmentGroupByIdentity(gw,source.sourceName,
            source.instanceID,source.groupSID,source.placement,&observed) &&
            memcmp(&observed.source,&source,sizeof(source))==0;
        if (after->sourceReadable) {
            after->sourceOccupied=observed.hasChild;
            after->sourceRespawnTime=observed.respawnTime;
            if (observed.hasChild)
                memcpy(after->sourceChildHand,observed.child.hand,sizeof(after->sourceChildHand));
        }
        after->actorUnitsReadable=readEnvironmentPickupUnits(gw,actorHand,
            expected.state.item,&after->actorUnits);
        RootObject* oldChild=resolveObjectByHand(expected.hand);
        after->oldChildResolves=oldChild!=0;
        after->sourceReferenceReadable=readOriginalEnvironmentGroupItemSourceReference(
            gw,actorHand,after->originalItemAfterHand,source,expected.state.item,
            after->originalItem,&after->oldChildReferencesSource);
        after->oldChildReadSafe=environmentObservedGroupChildReadSafe(gw,source,expected.hand);
        after->oldChildMutationSafe=environmentObservedGroupChildSafe(gw,source,expected.hand);
        _snprintf(line,sizeof(line)-1,
            "[environment-native] GROUP-TRYADD AFTER child=%u,%u,%u,%u,%u nativeReturn=%d sourceReadable=%d occupied=%d respawn=%.9g currentChild=%u,%u,%u,%u,%u actor=%u,%u,%u,%u,%u unitsReadable=%d units=%u originalInActor=%d originalHand=%u,%u,%u,%u,%u oldChildResolves=%d sourceReferenceReadable=%d oldChildReferencesSource=%d targetReadSafe=%d targetMutationSafe=%d",
            expected.hand[0],expected.hand[1],expected.hand[2],expected.hand[3],expected.hand[4],
            after->nativeReturned?1:0,after->sourceReadable?1:0,after->sourceOccupied?1:0,
            after->sourceRespawnTime,after->sourceChildHand[0],after->sourceChildHand[1],
            after->sourceChildHand[2],after->sourceChildHand[3],after->sourceChildHand[4],
            actorHand[0],actorHand[1],actorHand[2],actorHand[3],actorHand[4],
            after->actorUnitsReadable?1:0,after->actorUnits,
            after->originalItemInActorInventory?1:0,
            after->originalItemAfterHand[0],after->originalItemAfterHand[1],
            after->originalItemAfterHand[2],after->originalItemAfterHand[3],
            after->originalItemAfterHand[4],after->oldChildResolves?1:0,
            after->sourceReferenceReadable?1:0,after->oldChildReferencesSource?1:0,
            after->oldChildReadSafe?1:0,after->oldChildMutationSafe?1:0);
        line[sizeof(line)-1]=0;coop::logLine(line);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        after->fault=true;
        after->nativeReturned=false;
        after->originalItemInActorInventory=false;
        coop::logLine("[environment-native] GROUP-TRYADD fault=1 acceptance=0");
        return false;
    }
}

bool requestEnvironmentItemPickup(GameWorld* gw,const unsigned int ownerHand[5],
                                  const unsigned int itemHand[5]) {
    if (!gw || !gw->player || !ownerHand || !itemHand || !g_addOrderFn ||
        environmentItemInteraction(itemHand)!=1) return false;
    RootObject* actor=resolveObjectByHand(ownerHand);
    RootObject* object=resolveObjectByHand(itemHand);
    if (!actor || !object || !invOf(actor)) return false;
    __try {
        if (actor->getDataType()!=CHARACTER || !object->typeIsAnItem()) return false;
        Character* character=static_cast<Character*>(actor);
        bool nativePlayer=false;
        for (unsigned int i=0;i<gw->player->playerCharacters.size();++i)
            if (gw->player->playerCharacters[i]==character) { nativePlayer=true; break; }
        if (!nativePlayer) return false; // caller additionally proves current network ownership
        Item* item=static_cast<Item*>(object);
        InvItemEntry metadata; unsigned int actual[5];
        if (!readPhysicalItemMetadata(item,&metadata,actual) ||
            memcmp(actual,itemHand,sizeof(actual))!=0 || !item->isPhysical() ||
            item->isInInventory || item->isEquipped) return false;
        Building* destination=0;
        const hand& inside=item->isInsideBuilding;
        if (inside.index || inside.serial) {
            unsigned int parent[5]={(unsigned int)inside.type,inside.container,
                inside.containerSerial,inside.index,inside.serial};
            RootObject* building=resolveObjectByHand(parent);
            if (!building || building->getDataType()!=BUILDING) return false;
            destination=static_cast<Building*>(building);
        }
        const Ogre::Vector3 position=item->getPosition();
        // Same public Character::addOrder boundary as native player pickup, for
        // this actor only. No selection, commerce, inventory insertion or deletion.
        g_addOrderFn(character,destination,(int)PICKUP,item,false,true,&position);
        return true; // only the later real world/inventory census can prove success
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#endif

bool equipPhysicalItemByHand(GameWorld* gw,const unsigned int ownerHand[5],
                             const unsigned int itemHand[5]) {
    if (!gw || !ownerHand || !itemHand || !g_equipItemFn) return false;
    RootObject* owner=resolveObjectByHand(ownerHand);
    Inventory* inventory=owner ? invOf(owner) : 0;
    unsigned int expected[5],root[5]; bool inBag=false; void* physical=0;
    if (!inventory || !readPhysicalInventoryRootOwner(owner,expected) ||
        !readPhysicalItemLocation(itemHand,root,&inBag,&physical) || !inBag ||
        memcmp(root,expected,sizeof(root))!=0) return false;
    __try {
        Item* item=reinterpret_cast<Item*>(physical);
        if (!g_equipItemFn(inventory,item)) return false;
        InvItemEntry row; unsigned int after[5]; void* actual=0;
        return readPhysicalItemMetadata(item,&row,after) && row.equipped &&
            readPhysicalItemLocation(after,root,&inBag,&actual) && inBag && actual==physical &&
            memcmp(root,expected,sizeof(root))==0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool physicalWeaponIsDrawn(GameWorld* gw,const unsigned int ownerHand[5],
                           const unsigned int itemHand[5]) {
    if (!gw || !ownerHand || !itemHand || !g_getSectionsFn) return false;
    RootObject* owner=resolveObjectByHand(ownerHand);
    Inventory* inventory=owner ? invOf(owner) : 0;
    unsigned int expected[5],root[5]; bool inBag=false; void* physical=0;
    if (!inventory || !readPhysicalInventoryRootOwner(owner,expected) ||
        !readPhysicalItemLocation(itemHand,root,&inBag,&physical) || !inBag ||
        memcmp(root,expected,sizeof(root))!=0) return false;
    __try {
        Item* item=reinterpret_cast<Item*>(physical);
        InvItemEntry row; unsigned int actual[5];
        if (!readPhysicalItemMetadata(item,&row,actual) || row.itemType!=2 || !row.equipped) return false;
        bool held=(g_getPrimaryWeaponFn && g_getPrimaryWeaponFn(inventory)==item) ||
                  (g_getSecondaryWeaponFn && g_getSecondaryWeaponFn(inventory)==item);
        if (!held) return false;
        lektor<InventorySection*>* sections=g_getSectionsFn(inventory);
        if (!sections) return false;
        for (unsigned int s=0;s<sections->size();++s) {
            InventorySection* section=(*sections)[s];
            if (!section) continue;
            const Ogre::vector<InventorySection::SectionItem>::type& entries=section->items;
            for (unsigned int i=0;i<entries.size();++i) if (entries[i].item==item) return false;
        }
        return true; // actual held getter AND absent from all native sections
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// SEH-guarded: report the first EQUIPPED item worn by the object at cHand. Writes its
// template stringID + itemType + equipped count, returns 1 if any worn item exists.
// The inv_equip scenario uses this to drive equip/unequip on a KNOWN, race-compatible
// template (the gear the character already wears), so no template-hunting is needed.
int findEquippedItemKey(GameWorld* gw, const unsigned int cHand[5],
                        char* outSid, unsigned int outLen, unsigned int* outType,
                        int* outEquippedCount) {
    if (outEquippedCount) *outEquippedCount = 0;
    if (!gw) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    const unsigned int MAXC = 64;
    InvItemEntry cur[64];
    unsigned int ncur = readInvItems(inv, cur, 0, MAXC);
    int found = 0; int eqCount = 0;
    for (unsigned int i = 0; i < ncur; ++i) {
        if (!cur[i].equipped) continue;
        ++eqCount;
        if (!found) {
            if (outSid && outLen) { strncpy(outSid, cur[i].stringID, outLen - 1); outSid[outLen - 1] = '\0'; }
            if (outType) *outType = cur[i].itemType;
            found = 1;
        }
    }
    if (outEquippedCount) *outEquippedCount = eqCount;
    return found;
}

// SEH-guarded: remove `qty` of the EQUIPPED (sid, type) worn by the object at cHand
// (the "drop/unequip armour" action). Returns the number removed. Used by inv_equip
// to prove that unequipping/removing worn gear propagates cross-client.
int removeEquippedItem(GameWorld* gw, const unsigned int cHand[5],
                       const char* sid, unsigned int typeCat, int qty) {
    if (!gw || !sid || !sid[0] || qty <= 0) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    const unsigned int MAXC = 64;
    InvItemEntry cur[64];
    Item* curItems[64];
    unsigned int ncur = readInvItems(inv, cur, curItems, MAXC);
    return removeByKey(inv, curItems, cur, ncur, sid, typeCat, 0, 0, qty, /*wantEquipped=*/1);
}

// SEH-guarded: create and EQUIP `qty` of (sid, type) onto the object at cHand (the
// "equip armour" action). Returns the number equipped. Used by inv_equip to prove
// that equipping worn gear propagates cross-client.
int addEquippedItem(GameWorld* gw, const unsigned int cHand[5],
                    const char* sid, unsigned int typeCat, int qty) {
    if (!gw || !sid || !sid[0] || qty <= 0) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    return createItemAndAdd(gw, inv, sid, typeCat, qty, 0, /*equip=*/true) ? qty : 0;
}

// SEH-guarded: UNEQUIP `qty` of the worn (sid,type) on the object at cHand to LOOSE
// inventory WITHOUT destroying it (move slot -> loose; the real "drag worn item into
// the bag" action). Unlike removeEquippedItem (which destroys), this PRESERVES the item
// so it can be re-equipped later. Returns how many moved. Used by inv_reequip.
int unequipItemToLoose(GameWorld* gw, const unsigned int cHand[5],
                       const char* sid, unsigned int typeCat, int qty) {
    if (!gw || !sid || !sid[0] || qty <= 0) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    const unsigned int MAXC = 64;
    InvItemEntry cur[64]; Item* curItems[64];
    unsigned int ncur = readInvItems(inv, cur, curItems, MAXC);
    int moved = 0;
    for (unsigned int i = 0; i < ncur && moved < qty; ++i) {
        if (!curItems[i] || !cur[i].equipped || cur[i].itemType != typeCat) continue;
        if (strcmp(cur[i].stringID, sid) != 0) continue;
        if (unequipToLoose(inv, curItems[i])) ++moved;
    }
    return moved;
}

// SEH-guarded: EQUIP `qty` of the LOOSE (sid,type) the object at cHand already holds
// (move loose -> slot; the real "drag item from bag onto the paperdoll" action). Equips
// a REAL item so it persists (fabricated equips are discarded, d25). Returns how many
// equipped. Used by inv_reequip to drive the UP path on save-loaded gear.
int reequipLooseItem(GameWorld* gw, const unsigned int cHand[5],
                     const char* sid, unsigned int typeCat, int qty) {
    if (!gw || !sid || !sid[0] || qty <= 0) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;
    const unsigned int MAXC = 64;
    InvItemEntry cur[64]; Item* curItems[64];
    unsigned int ncur = readInvItems(inv, cur, curItems, MAXC);
    int moved = 0;
    for (unsigned int i = 0; i < ncur && moved < qty; ++i) {
        if (!curItems[i] || cur[i].equipped || cur[i].itemType != typeCat) continue;
        if (strcmp(cur[i].stringID, sid) != 0) continue;
        if (equipExisting(inv, curItems[i])) ++moved;
    }
    return moved;
}

// The spike-451 weapon-mint recipe trace (the mkspy createItem/copyItem/Sword-ctor/
// chooseDataFromList detours + installCreateItemTraceHook, probeReplayWeaponMint,
// probeFabricateWeaponLoose, commonNovelWeaponSid) moved to EngineProbe.cpp (Phase
// 5e) - a HARNESS-ONLY TU, so the shipping Release DLL no longer carries the detour
// trampolines. diagWeaponCreate moved there too. createItemAndAdd +
// fallbackWeaponManufacturer stay here (external linkage) since inventory needs them.

// ---- Spike 401: research tech-tree store probe ------------------------------
// Real-RVA surfaces recovered from the on-disk 1.0.65 exe (string-xref +
// disassembly of the "Research already known" caller at 0x2b65d0 - the research
// UI's click handler: canResearch -> isKnown -> startResearch):
//   0x2134690  .data global whose +0x38 slot is the engine's LIVE Research*
//              (matches PlayerInterface::technology @ 0x38 - the global is the
//              PlayerInterface singleton the UI code reads)
//   0x82f300   Research::isKnown(GameData*) -> bool (special path for type 0x15,
//              else walks a vector reached through the container at this+0x10)
//   0x832fa0   Research::canResearch(GameData*, bool, bool) -> bool (the UI
//              passes false,false)
//   0x834550   Research::startResearch(GameData*) (dedupes the queue at
//              +0x38/+0x58, activates, fires the UI toast natively)
// These are ON-DISK 1.0.65 RVAs from disassembling the installed exe, so the
// only correct base is GetModuleHandle(NULL). Deriving the base from a
// KenshiLib-resolved neighbour (run 211124) crashed BOTH clients through the
// SEH guards - KenshiLib's GetRealAddress space need not be base+headerRVA
// (version remap), and a mid-instruction jump can land on __fastfail, which
// no SEH frame catches. The two bases are logged once for the evidence trail.

namespace {

const unsigned int R401_WIN = 0x800; // Research-object snapshot window (bytes)
unsigned char g_r401Snap[0x800];
bool  g_r401Have = false;
void* g_r401Ptr  = 0;

typedef bool (__fastcall* R401BoolGdFn)(void* research, GameData* gd);
typedef bool (__fastcall* R401CanFn)(void* research, GameData* gd,
                                     bool a, bool b);
typedef void (__fastcall* R401StartFn)(void* research, GameData* gd);

// SEH-guarded prologue compare - a raw-RVA call is only allowed when the live
// bytes are EXACTLY the disassembled function's prologue. A wrong base (or a
// different exe build) fails the compare instead of jumping into garbage,
// where a mid-instruction landing can hit __fastfail - unrecoverable by SEH
// (run 211124 killed both clients that way).
bool r401SigOk(unsigned __int64 addr, const unsigned char* sig,
               unsigned int n) {
    __try {
        return memcmp((const void*)addr, sig, n) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

struct R401Levers {
    R401BoolGdFn isKnown;
    R401CanFn    can;
    R401StartFn  start;
};

unsigned __int64 r401Base() {
    static unsigned __int64 base = 0;
    if (!base) base = (unsigned __int64)GetModuleHandleA(NULL);
    return base;
}

// Scan the running module's .text for a unique byte signature. The on-disk exe
// RVAs do NOT map to the live image by base+RVA (run 212346: klib's getTechLevel
// resolved to base+0x2ADE00, 0x470 past the on-disk 0x2AD990, and the on-disk
// bytes there are unrelated - the executing image differs from the file on
// disk). A prologue scan finds each function at its TRUE runtime address no
// matter the skew (each signature was verified count==1 in the file's .text).
// SEH-guarded page walk; returns 0 if not found.
unsigned __int64 r401ScanText(const unsigned char* sig, unsigned int n) {
    unsigned __int64 base = r401Base();
    if (!base || !sig || n == 0) return 0;
    __try {
        const unsigned char* p = (const unsigned char*)base;
        // PE -> optional header -> section table; find .text.
        unsigned int peOff = *(unsigned int*)(p + 0x3c);
        const unsigned char* pe = p + peOff;
        unsigned short nsec = *(unsigned short*)(pe + 6);
        unsigned short optSz = *(unsigned short*)(pe + 20);
        const unsigned char* sec = pe + 24 + optSz;
        unsigned __int64 txtVa = 0, txtSz = 0;
        for (unsigned short i = 0; i < nsec; ++i) {
            const unsigned char* s = sec + i * 40;
            if (memcmp(s, ".text", 5) == 0) {
                txtVa = *(unsigned int*)(s + 12);
                txtSz = *(unsigned int*)(s + 8);
                break;
            }
        }
        if (!txtVa || txtSz < n) return 0;
        const unsigned char* start = p + txtVa;
        const unsigned char* end = start + txtSz - n;
        unsigned char first = sig[0];
        for (const unsigned char* q = start; q <= end; ++q) {
            if (*q != first) continue;
            if (memcmp(q, sig, n) == 0) return (unsigned __int64)q;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return 0;
}

// Locate the three lever entry points once by prologue scan. All-or-nothing:
// any miss disables every raw call this spike makes.
const R401Levers* r401GetLevers() {
    static R401Levers lv = { 0, 0, 0 };
    static int state = 0; // 0 unresolved, 1 ok, -1 refused
    if (state == 0) {
        state = -1;
        // 24-byte prologues (verified unique in the 1.0.65 .text).
        static const unsigned char sigKnown[] = {
            0x48,0x89,0x54,0x24,0x10,0x53,0x48,0x83,0xEC,0x20,0x48,0x8B,
            0xDA,0x48,0x83,0xC2,0x50,0x83,0x3A,0x15,0x74,0x39,0x48,0x83 };
        static const unsigned char sigCan[] = {
            0x40,0x55,0x56,0x57,0x48,0x8D,0x6C,0x24,0xB9,0x48,0x81,0xEC,
            0xA0,0x00,0x00,0x00,0x48,0xC7,0x45,0xFF,0xFE,0xFF,0xFF,0xFF };
        static const unsigned char sigStart[] = {
            0x48,0x8B,0xC4,0x55,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x48,
            0x8D,0xA8,0x38,0xFE,0xFF,0xFF,0x48,0x81,0xEC,0xA0,0x02,0x00 };
        unsigned __int64 a = r401ScanText(sigKnown, sizeof(sigKnown));
        unsigned __int64 b = r401ScanText(sigCan, sizeof(sigCan));
        unsigned __int64 c = r401ScanText(sigStart, sizeof(sigStart));
        char msg[200];
        _snprintf(msg, sizeof(msg) - 1,
                  "[r401] lever scan isKnown=%016llx can=%016llx start=%016llx",
                  a, b, c);
        msg[sizeof(msg) - 1] = '\0'; coop::logLine(msg);
        if (a && b && c) {
            lv.isKnown = (R401BoolGdFn)a;
            lv.can     = (R401CanFn)b;
            lv.start   = (R401StartFn)c;
            state = 1;
            coop::logLine("[r401] levers located by prologue scan");
        } else {
            coop::logLine("[r401] levers REFUSED (prologue not found)");
        }
    }
    return state == 1 ? &lv : 0;
}

// The live Research* is gw->player->technology (the KenshiLib header member at
// PlayerInterface+0x38). The on-disk-RVA global chain was dropped: the running
// image is base-skewed from the file (see r401ScanText), so a base+RVA global
// read returned null (run 212346). The header member resolved to a real object.
void* r401Research(GameWorld* gw) {
    __try {
        if (gw && gw->player) return gw->player->technology;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return 0;
}

// SEH-guarded lookup of a RESEARCH GameData by sid (main-thread scratch).
GameData* r401FindResearch(GameWorld* gw, const char* sid) {
    if (!gw || !sid || !sid[0] || !g_getDataOfTypeFn) return 0;
    __try {
        g_dataScratch.clear();
        g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, RESEARCH);
        unsigned int n = g_dataScratch.size();
        for (unsigned int i = 0; i < n; ++i) {
            GameData* t = g_dataScratch[i];
            if (!t) continue;
            const char* s = t->stringID.c_str();
            if (s && strcmp(s, sid) == 0) return t;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return 0;
}

// SEH-guarded: true when p reads as a plausible GameData record (small type
// enum + short printable stringID). Bogus pointers fault into the handler or
// fail the plausibility checks - the mkspy classification trick.
bool r401GdProbe(void* p, int* outType, char* outSid, unsigned int outLen) {
    if (!p || ((ULONG_PTR)p & 0x7) || outLen < 2) return false;
    __try {
        GameData* gd = (GameData*)p;
        int t = (int)gd->type;
        if (t < 0 || t > 90) return false;
        const char* s = gd->stringID.c_str();
        if (!s || !s[0]) return false;
        unsigned int i = 0;
        for (; i < outLen - 1 && s[i]; ++i) {
            if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] > 0x7e)
                return false;
            outSid[i] = s[i];
        }
        outSid[i] = '\0';
        *outType = t;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

} // namespace

int probeResearchStore(GameWorld* gw, int phase) {
    if (!gw) return 0;
    unsigned char cur[R401_WIN];
    void* tech = r401Research(gw);
    if (!tech) return 0;
    // The interim out-of-process probing of this object CRASHED the host, so
    // every read stays in-process under its own SEH frame.
    __try {
        memcpy(cur, tech, R401_WIN);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[r401] store read FAULTED");
        return -1;
    }
    char b[240];
    if (tech != g_r401Ptr) { g_r401Ptr = tech; g_r401Have = false; }
    if (phase == 0 || !g_r401Have) {
        memcpy(g_r401Snap, cur, R401_WIN);
        g_r401Have = true;
        _snprintf(b, sizeof(b) - 1, "[r401] store ptr=%p win=0x%x",
                  tech, R401_WIN);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        for (unsigned int off = 0; off < 0x100; off += 32) {
            unsigned __int64 q[4];
            memcpy(q, cur + off, sizeof(q));
            _snprintf(b, sizeof(b) - 1,
                      "[r401] hex 0x%03x: %016llx %016llx %016llx %016llx",
                      off, q[0], q[1], q[2], q[3]);
            b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        }
        for (unsigned int off = 0; off + 8 <= 0x400; off += 8) {
            void* p = 0;
            memcpy(&p, cur + off, sizeof(p));
            int t = -1; char sid[48];
            if (r401GdProbe(p, &t, sid, sizeof(sid))) {
                _snprintf(b, sizeof(b) - 1,
                          "[r401] slot 0x%03x -> GameData type=%d sid='%s'",
                          off, t, sid);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
            }
        }
        return 1;
    }
    int nd = 0;
    for (unsigned int off = 0; off + 4 <= R401_WIN; off += 4) {
        unsigned int a, c;
        memcpy(&a, g_r401Snap + off, 4);
        memcpy(&c, cur + off, 4);
        if (a == c) continue;
        float fa, fc;
        memcpy(&fa, &a, 4); memcpy(&fc, &c, 4);
        _snprintf(b, sizeof(b) - 1,
                  "[r401] diff 0x%03x %08x->%08x (f %.5g->%.5g)",
                  off, a, c, fa, fc);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
        if (++nd >= 40) { coop::logLine("[r401] diff TRUNCATED"); break; }
    }
    if (nd == 0) coop::logLine("[r401] diff none");
    memcpy(g_r401Snap, cur, R401_WIN);
    return 1;
}

int probeCurrentResearchSid(char* outSid, unsigned int outLen) {
    if (outSid && outLen) outSid[0] = '\0';
    // Unresolvable for now: ManagementScreen.h does not compile under VC100
    // (its inline ReorderableList template trips C2065), and the KenshiLib
    // header RVAs (getSingleton 0x2967F0 / singleton 0x212C428) live in
    // GetRealAddress's REMAPPED space, not at base+RVA on the 1.0.65 exe -
    // the on-disk bytes at those offsets are unrelated code (spike-401 run
    // 211124 finding). The current-research identity comes from the store
    // diff instead; a UI read can be re-added if a real on-disk anchor for
    // the ManagementScreen singleton is ever recovered.
    return 0;
}

int researchQueryBySid(GameWorld* gw, const char* sid, int* outKnown,
                       int* outCan) {
    if (outKnown) *outKnown = -1;
    if (outCan)   *outCan   = -1;
    void* res = r401Research(gw);
    const R401Levers* lv = r401GetLevers();
    if (!res || !lv) return 0;
    GameData* gd = r401FindResearch(gw, sid);
    if (!gd) return 0;
    __try {
        if (outKnown) *outKnown = lv->isKnown(res, gd) ? 1 : 0;
        // The research UI's click handler passes (gd, false, false).
        if (outCan)   *outCan   = lv->can(res, gd, false, false) ? 1 : 0;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int researchStartBySid(GameWorld* gw, const char* sid) {
    void* res = r401Research(gw);
    const R401Levers* lv = r401GetLevers();
    if (!res || !lv) return 0;
    GameData* gd = r401FindResearch(gw, sid);
    if (!gd) return 0;
    __try {
        lv->start(res, gd);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int researchPickSubject(GameWorld* gw, char* outSid, unsigned int outLen) {
    if (outSid && outLen) outSid[0] = '\0';
    void* res = r401Research(gw);
    const R401Levers* lv = r401GetLevers();
    if (!gw || !res || !lv || !g_getDataOfTypeFn || !outSid || outLen < 2)
        return 0;
    __try {
        g_dataScratch.clear();
        g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, RESEARCH);
        unsigned int n = g_dataScratch.size();
        for (unsigned int i = 0; i < n; ++i) {
            GameData* t = g_dataScratch[i];
            if (!t) continue;
            if (lv->isKnown(res, t)) continue;
            if (!lv->can(res, t, false, false)) continue;
            const char* s = t->stringID.c_str();
            if (!s || !s[0]) continue;
            strncpy(outSid, s, outLen - 1);
            outSid[outLen - 1] = '\0';
            return 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    return 0;
}

unsigned int probeResearchEnum(GameWorld* gw, unsigned int maxLog) {
    void* res = r401Research(gw);
    const R401Levers* lv = r401GetLevers();
    if (!gw || !res || !lv || !g_getDataOfTypeFn) return 0;
    unsigned int logged = 0, total = 0, known = 0;
    __try {
        g_dataScratch.clear();
        g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, RESEARCH);
        unsigned int n = g_dataScratch.size();
        total = n;
        char b[220];
        for (unsigned int i = 0; i < n; ++i) {
            GameData* t = g_dataScratch[i];
            if (!t) continue;
            bool k = lv->isKnown(res, t);
            if (k) ++known;
            if (logged < maxLog) {
                bool c = lv->can(res, t, false, false);
                _snprintf(b, sizeof(b) - 1,
                          "[r401] research[%u] sid='%s' name='%s' known=%d can=%d",
                          i, t->stringID.c_str(), t->name.c_str(),
                          k ? 1 : 0, c ? 1 : 0);
                b[sizeof(b) - 1] = '\0'; coop::logLine(b);
                ++logged;
            }
        }
        _snprintf(b, sizeof(b) - 1, "[r401] research total=%u known=%u",
                  total, known);
        b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("[r401] enum FAULTED");
        return logged;
    }
    return total;
}

unsigned int researchEnumKnown(GameWorld* gw, char* outSids,
                               unsigned int sidCap, unsigned int maxN) {
    void* res = r401Research(gw);
    const R401Levers* lv = r401GetLevers();
    if (!gw || !res || !lv || !g_getDataOfTypeFn || !outSids || sidCap < 2)
        return 0;
    unsigned int written = 0;
    __try {
        g_dataScratch.clear();
        g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, RESEARCH);
        unsigned int n = g_dataScratch.size();
        for (unsigned int i = 0; i < n && written < maxN; ++i) {
            GameData* t = g_dataScratch[i];
            if (!t) continue;
            if (!lv->isKnown(res, t)) continue;
            const char* s = t->stringID.c_str();
            if (!s || !s[0]) continue;
            char* dst = outSids + (size_t)written * sidCap;
            strncpy(dst, s, sidCap - 1);
            dst[sidCap - 1] = '\0';
            ++written;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return written; }
    return written;
}

int probeResearchBenchRead(const unsigned int mHand[5], int* outTech,
                           float* outProg, int* outPower) {
    if (outTech)  *outTech  = -1;
    if (outProg)  *outProg  = -1.0f;
    if (outPower) *outPower = -1;
    if (!mHand) return 0;
    RootObject* ro = resolveObjectByHand(mHand);
    if (!ro) return 0;
    __try {
        Building* bd = static_cast<Building*>(ro);
        if ((int)bd->classType != (int)BCTYPE_RESEARCH) return 0;
        UseableStuff* us = static_cast<UseableStuff*>(bd);
        if (outProg)  *outProg  = us->progressBarLevel;
        if (outPower) *outPower = us->powerOn ? 1 : 0;
        if (outTech && g_machTechLvlFn)
            *outTech = g_machTechLvlFn(static_cast<ResearchBuilding*>(bd));
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// diagWeaponCreate (the spike-451 weapon-fabrication diagnostic) moved to
// EngineProbe.cpp (Phase 5e, HARNESS-ONLY). It uses the now-external
// fallbackWeaponManufacturer + createItemAndAdd defined above.

// SEH-guarded: find a template the character at cHand can actually WEAR and equip it,
// so the inv_equip scenario has a known worn item to cycle even on a save whose squad
// members start naked. Walks ARMOUR then WEAPON templates, creating+equipping each and
// keeping the first that actually lands in a slot (it->isEquipped); non-wearable trials
// are destroyed so nothing leaks loose. Writes the winning stringID + itemType.
int seedEquippedItem(GameWorld* gw, const unsigned int cHand[5],
                     char* outSid, unsigned int outLen, unsigned int* outType) {
    if (outSid && outLen) outSid[0] = '\0';
    if (outType) *outType = 0;
    if (!gw || !gw->theFactory || !g_createItemFn || !g_handCtorFn ||
        !g_equipItemFn || !g_getDataOfTypeFn) return 0;
    RootObject* ro = resolveObjectByHand(cHand);
    if (!ro) return 0;
    Inventory* inv = invOf(ro);
    if (!inv) return 0;

    const itemType cats[2] = { ARMOUR, WEAPON };
    for (int c = 0; c < 2; ++c) {
        unsigned int n = 0;
        __try {
            g_dataScratch.clear();
            g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, cats[c]);
            n = g_dataScratch.size();
        } __except (EXCEPTION_EXECUTE_HANDLER) { n = 0; }
        unsigned int tried = 0;
        for (unsigned int i = 0; i < n && tried < 120; ++i) {
            GameData* tmpl = 0;
            __try { tmpl = g_dataScratch[i]; } __except (EXCEPTION_EXECUTE_HANDLER) { tmpl = 0; }
            if (!tmpl) continue;
            ++tried;
            int ok = 0;
            char sidbuf[48]; sidbuf[0] = '\0';
            __try {
                char buf[sizeof(hand) + 16];
                memset(buf, 0, sizeof(buf));
                hand* h = reinterpret_cast<hand*>(buf);
                g_handCtorFn(h, 0, 0, cats[c], 0, 0);
                Item* it = g_createItemFn(gw->theFactory, tmpl, h, 0, 0, -1, 0);
                if (it) {
                    if (inv->tryAddItem(it, 1)) {                  // virtual
                        bool eq = g_equipItemFn(inv, it);
                        if (eq && it->isEquipped) {
                            const char* s = tmpl->stringID.c_str();
                            strncpy(sidbuf, s ? s : "", sizeof(sidbuf) - 1);
                            sidbuf[sizeof(sidbuf) - 1] = '\0';
                            ok = sidbuf[0] ? 1 : 0;
                        } else {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                            const char* previousOrigin=beginNativeWorldItemWorkOrigin("inventory_rejected_wearable_remove");
                            __try {
#endif
                            inv->removeItemAutoDestroy(it, 1);     // not wearable here
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
                            } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
                        }
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
            if (ok) {
                if (outSid && outLen) { strncpy(outSid, sidbuf, outLen - 1); outSid[outLen - 1] = '\0'; }
                if (outType) *outType = (unsigned int)cats[c];
                return 1;
            }
        }
    }
    return 0;
}

bool setupInventoryScene(GameWorld* gw, unsigned int outHand[5]) {
    if (outHand) { for (int i = 0; i < 5; ++i) outHand[i] = 0; }
    if (!gw || !gw->player) { coop::logLine("SETUP(inventory): no player interface"); return false; }
    unsigned int ch[5];
    if (!pickInventoryContainer(gw, ch)) {
        coop::logLine("SETUP(inventory): could not resolve leader container");
        return false;
    }
    char sid[48]; sid[0] = '\0';
    int added = addTestItemsToContainer(gw, ch, 2, sid, sizeof(sid));
    char b[220];
    _snprintf(b, sizeof(b) - 1,
        "SETUP(inventory): anchor=leader hand=%u,%u,%u,%u,%u seeded=%d x '%s'",
        ch[0], ch[1], ch[2], ch[3], ch[4], added, sid[0] ? sid : "(none)");
    b[sizeof(b) - 1] = '\0'; coop::logLine(b);
    if (outHand) { for (int i = 0; i < 5; ++i) outHand[i] = ch[i]; }
    return true;
}

bool spawnSeatInFront(GameWorld* gw, float fwd, float side, RootObject** spawned) {
    if (spawned) *spawned = 0;
    if (!gw || !gw->theFactory || !g_createBldgFn) {
        coop::logLine("SETUP: seat spawn skipped (no factory / createBuilding fn)");
        return false;
    }
    __try {
        unsigned int nTemplates = 0;
        if (g_getDataOfTypeFn) {
            g_dataScratch.clear();
            g_getDataOfTypeFn(&gw->gamedata, &g_dataScratch, BUILDING);
            nTemplates = g_dataScratch.size();
        }
        GameData* tmpl = findSeatTemplate(gw);
        {
            char d[200];
            _snprintf(d, sizeof(d) - 1, "SETUP: BUILDING templates=%u seatTemplate='%s'",
                      nTemplates, tmpl ? tmpl->name.c_str() : "(none)");
            d[sizeof(d) - 1] = '\0';
            coop::logLine(d);
        }
        if (!tmpl) return false;
        Ogre::Vector3 pos; float yaw = 0.0f;
        if (!leaderAnchor(gw, fwd, side, &pos, &yaw)) return false;
        {
            char d[160];
            _snprintf(d, sizeof(d) - 1, "SETUP: seat reqPos=%.2f,%.2f,%.2f yaw=%.2f",
                      pos.x, pos.y, pos.z, yaw);
            d[sizeof(d) - 1] = '\0';
            coop::logLine(d);
        }
        // Face the seat back toward the leader so a seated body looks outward.
        Ogre::Quaternion rot(Ogre::Radian(yaw + 3.14159265f), Ogre::Vector3::UNIT_Y);
        // createBuilding adds the terrain height to position.y (a seat passed at the
        // absolute ground Y floats ~terrain-height up). Pass y=0 so it re-grounds.
        Ogre::Vector3 placePos(pos.x, 0.0f, pos.z);
        Building* b = g_createBldgFn(
            gw->theFactory, tmpl, placePos, /*town*/0, /*owner*/0, rot, /*cb*/0,
            /*furnitureOf*/0, /*isDoorOf*/0, /*saveState*/0, /*isIndoorsOf*/0,
            /*invisible*/false, /*completed*/true, /*isFoliage*/false,
            /*floor*/0, /*isOutsideFurniture*/false);
        if (!b) { coop::logLine("SETUP: createBuilding returned null"); return false; }
        // Building's first base is RootObject (offset 0), so this reinterpret is a
        // no-op address-wise - lets us avoid pulling in the heavy Building.h.
        RootObject* ro = reinterpret_cast<RootObject*>(b);
        Ogre::Vector3 ap = ro->getPosition(); // virtual: where it actually landed
        {
            char d[160];
            _snprintf(d, sizeof(d) - 1, "SETUP: seat actualPos=%.2f,%.2f,%.2f visible=%d",
                      ap.x, ap.y, ap.z, ro->getVisible() ? 1 : 0);
            d[sizeof(d) - 1] = '\0';
            coop::logLine(d);
        }
        if (spawned) *spawned = ro;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        coop::logLine("SETUP: createBuilding FAULTED");
        return false;
    }
}

Character* spawnNpcInFront(GameWorld* gw, float fwd, float side) {
    if (!gw || !gw->theFactory || !g_createCharFn) return 0;
    __try {
        Character* ld = (gw->player && gw->player->playerCharacters.size())
                            ? gw->player->playerCharacters[0] : 0;
        if (!ld) return 0;
        Faction* fac = ld->getFaction();
        GameData* tmpl = ld->getGameData();
        if (!fac || !tmpl) return 0;
        Ogre::Vector3 pos; float yaw = 0.0f;
        if (!leaderAnchor(gw, fwd, side, &pos, &yaw)) return 0;
        // owner=0: createRandomCharacter makes its own container; NOT enlisted in
        // the player squad, so the receiver drives it via the NPC path.
        RootObject* r = g_createCharFn(gw->theFactory, fac, pos, 0, tmpl, 0, 25.0f);
        return r ? static_cast<Character*>(r) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Spawn a world character in a GIVEN faction (not the player's), so it is NOT a
// squad member and flows through the host-authoritative world-NPC path. Body uses
// the leader's race template (a valid mesh); only the faction differs. SEH-guarded.
Character* spawnCharInFaction(GameWorld* gw, float fwd, float side, Faction* fac) {
    if (!gw || !gw->theFactory || !g_createCharFn || !fac) return 0;
    __try {
        Character* ld = (gw->player && gw->player->playerCharacters.size())
                            ? gw->player->playerCharacters[0] : 0;
        if (!ld) return 0;
        GameData* tmpl = ld->getGameData();
        if (!tmpl) return 0;
        Ogre::Vector3 pos; float yaw = 0.0f;
        if (!leaderAnchor(gw, fwd, side, &pos, &yaw)) return 0;
        RootObject* r = g_createCharFn(gw->theFactory, fac, pos, 0, tmpl, 0, 25.0f);
        return r ? static_cast<Character*>(r) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}


namespace {
struct SavedGroundKey {
    unsigned int hand[5];
    bool operator<(const SavedGroundKey& other) const {
        return memcmp(hand,other.hand,sizeof(hand))<0;
    }
};
struct SavedGroundInput {
    std::string instanceID,sourceName,instanceRef,baseSID;
    bool firstTime; unsigned int generation;
    SavedGroundInput() : firstTime(false),generation(0) {}
};
typedef void (__fastcall* ItemSavedLoadFn)(Item*,GameSaveState*);
typedef void (__fastcall* ContainerSavedLoadFn)(ContainerItem*,GameSaveState*);
ItemSavedLoadFn savedItemLoadOriginal=0;
ContainerSavedLoadFn savedContainerLoadOriginal=0;
typedef RootObjectBase* (__fastcall* SavedFactoryProcessFn)(RootObjectFactory*,RootObjectFactory::CreatelistItem*);
SavedFactoryProcessFn savedFactoryProcessOriginal=0;
bool savedFactoryProcessInstalled=false;
volatile LONG savedGroundGeneration=0;
bool savedItemLoadInstalled=false;
bool savedContainerLoadInstalled=false;
CRITICAL_SECTION savedGroundLock;
bool savedGroundLockReady=false;
std::map<SavedGroundKey,SavedGroundInput> savedGroundInputs;
struct NativeEnvironmentGroupSavedIdentity {
    const void* container; // Local native-save receiver, never a network identity.
    char sourceName[128],instanceID[128];
    bool staged,confirmed;
};
struct NativeEnvironmentGroupRecord {
    RootObjectBase* object; // Genuine process result, never an opaque itemGroup cast.
    RootObjectFactory* factory; // Observed producer; read-only queries prove same-world ownership.
    NativeEnvironmentGroupSource source;
    // Positive factory provenance survives only raw saved-tuple collisions.
    bool producerComplete;
    NativeEnvironmentGroupSavedIdentity savedIdentity;
};
// Bounded source table. Only a positively absent full native hand can free a row.
NativeEnvironmentGroupRecord nativeGroupSources[coop::ENVIRONMENT_ITEMS_MAX]={0};
unsigned int nativeGroupSourceCount=0;
// Publication is independent of observation caches and readable without taking
// savedGroundLock from an environment journal reader. Never reset this nonce.
__declspec(align(8)) volatile LONG64 nativeGroupSourceRevision=1;
void publishNativeGroupSourceChange() {
    // All source edits are serialized by savedGroundLock. Exhaustion is sticky:
    // a negative value is never advanced back into a certifiable generation.
    if (InterlockedCompareExchange64(&nativeGroupSourceRevision,0,0)>0)
        InterlockedIncrement64(&nativeGroupSourceRevision);
}
bool nativeGroupSourceOverflow=false;
bool nativeGroupEpochArmed=false;
struct NativeEnvironmentGroupSavedAliasCapture {
    GameWorld* world;
    RootObjectFactory* factory;
    unsigned int generation,count;
    u64 revision;
    bool active,rejected;
};
NativeEnvironmentGroupSavedAliasCapture nativeGroupSavedAliases={0};
bool retireNativeGroupRecovery(unsigned int index);
bool nativeGroupObservationReady() {
    if (environmentItemHooksReady()) return true;
#ifdef KENSHICOOP_HARNESS
    return environmentItemTraceHooksReady();
#else
    return false;
#endif
}

// Raw serialisation has a source/state identity, but no GameSaveState envelope.
// Keep it separate: a state SID is not an instanceID and firstTime is unknown.
struct RawLoadedGroundInput {
    Item* object;
    unsigned int generation,token,inputHand[5],objectType;
    bool inputRegistered,inputReadable,inputTruncated,inputFault,readbackLogged;
    int stateType;
    char sourceName[256],stateID[256],baseSID[48];
};
const unsigned int RAW_LOADED_PENDING_MAX=64;
RawLoadedGroundInput rawLoadedPending[RAW_LOADED_PENDING_MAX]={0};
std::map<SavedGroundKey,RawLoadedGroundInput> rawLoadedGroundInputs;
unsigned int rawLoadedToken=0,rawLoadedTraceRows=0,rawLoadedReadbackRows=0;
bool rawLoadedPendingOverflow=false,rawLoadedRegistryOverflow=false;

struct SavedGroundLockGuard {
    SavedGroundLockGuard() { EnterCriticalSection(&savedGroundLock); }
    ~SavedGroundLockGuard() { LeaveCriticalSection(&savedGroundLock); }
};

void copySavedGroundInput(GameSaveState* state,SavedGroundInput* out) {
    out->instanceID=state->instanceID;
    if (state->dataSource) out->sourceName=state->dataSource->name;
    if (state->instance) out->instanceRef=state->instance->refID;
    if (state->baseData) out->baseSID=state->baseData->stringID;
    out->firstTime=state->firstTime;
}
bool readSavedGroundInput(GameSaveState* state,SavedGroundInput* out) {
    if (!state || !out) return false;
    out->generation=groundItemIdentityGeneration();
    // Keep STL unwinding outside the SEH frame on the v100 toolchain.
    __try {
        copySavedGroundInput(state,out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool rememberSavedGroundInput(Item* item,SavedGroundInput& input) {
    SavedGroundKey key;
    RootObject* object=static_cast<RootObject*>(item);
    if (!readObjectHand(object,key.hand) || resolveObjectByHand(key.hand)!=object) return false;
    SavedGroundLockGuard guard;
    if (input.generation!=groundItemIdentityGeneration()) return false;
    SavedGroundInput& stored=savedGroundInputs[key];
    stored.generation=input.generation;
    stored.instanceID.swap(input.instanceID);
    stored.sourceName.swap(input.sourceName);
    stored.instanceRef.swap(input.instanceRef);
    stored.baseSID.swap(input.baseSID);
    stored.firstTime=input.firstTime;
    return true;
}
void logSavedGroundBoundary(const char* boundary,RootObject* object,bool statePresent,
                            bool captured,bool registered,const SavedGroundInput& input) {
    unsigned int hand[5]={0,0,0,0,0};
    if (registered) readObjectHand(object,hand);
    char b[1024]; _snprintf(b,sizeof(b)-1,
        "[wi] SAVE-IDENTITY-BOUNDARY phase=%s generation=%u state=%d captured=%d registered=%d "
        "itemhand=%u,%u,%u,%u,%u instance='%s' source='%s' ref='%s' base='%s' firstTime=%d",
        boundary,groundItemIdentityGeneration(),statePresent ? 1 : 0,captured ? 1 : 0,
        registered ? 1 : 0,hand[0],hand[1],hand[2],hand[3],hand[4],
        input.instanceID.c_str(),input.sourceName.c_str(),input.instanceRef.c_str(),input.baseSID.c_str(),
        input.firstTime ? 1 : 0);
    b[sizeof(b)-1]='\0'; coop::logLine(b);
}
bool savedGroundRegistered(RootObject* object) {
    unsigned int hand[5]; InvItemEntry metadata;
    return object && readPhysicalItemMetadata(reinterpret_cast<Item*>(object),&metadata,hand) &&
        resolveObjectByHand(hand)==object;
}

bool copyRawLoadedText(char* out,unsigned int capacity,const std::string& text,bool* truncated) {
    const std::string::size_type size=text.size();
    const unsigned int count=static_cast<unsigned int>(size<capacity ? size : capacity-1);
    if (size>=capacity) *truncated=true;
    memcpy(out,text.c_str(),count);
    out[count]=0;
    return size!=0 && size<capacity;
}
bool snapshotRawLoadedGroundInput(Item* item,GameDataContainer* source,GameData* state,
                                  RawLoadedGroundInput* out) {
    bool templateReadable=false;
    // Copy the typed producer arguments and physical template before the original.
    // Source/state text alone does not prove a native save or fresh population.
    __try {
        GameData* base=item->getGameData();
        bool templateTruncated=false;
        if (!base || !copyRawLoadedText(out->baseSID,sizeof(out->baseSID),base->stringID,
                                        &templateTruncated)) return false;
        out->objectType=static_cast<unsigned int>(base->type);
        templateReadable=true;
        if (!source || !state) return true;
        out->stateType=static_cast<int>(state->type);
        const bool sourceReadable=copyRawLoadedText(out->sourceName,sizeof(out->sourceName),
                                                    source->name,&out->inputTruncated);
        const bool stateReadable=copyRawLoadedText(out->stateID,sizeof(out->stateID),
                                                   state->stringID,&out->inputTruncated);
        out->inputReadable=sourceReadable && stateReadable;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out->inputFault=true;
        return templateReadable;
    }
}
void logRawLoadedGroundInput(const char* phase,const char* result,
                             const RawLoadedGroundInput& input,const unsigned int hand[5],
                             bool force=false) {
#ifdef KENSHICOOP_HARNESS
    unsigned int& rows=phase[0]=='L' ? rawLoadedReadbackRows : rawLoadedTraceRows;
    if (!force && rows>=128) return;
    ++rows;
    char line[1536];_snprintf(line,sizeof(line)-1,
        "[environment-native] RAW-LOADED-IDENTITY phase=%s observeOnly=1 result=%s generation=%u "
        "inputGeneration=%u token=%u hand=%u,%u,%u,%u,%u inputHand=%u,%u,%u,%u,%u "
        "inputRegistered=%d inputReadable=%d inputTruncated=%d inputFault=%d "
        "source='%s' state='%s' stateType=%d base='%s' objectType=%u "
        "savedEnvelope=0 firstTimeKnown=0 proceduralCertified=0",
        phase,result,groundItemIdentityGeneration(),input.generation,input.token,
        hand[0],hand[1],hand[2],hand[3],hand[4],
        input.inputHand[0],input.inputHand[1],input.inputHand[2],input.inputHand[3],input.inputHand[4],
        input.inputRegistered?1:0,input.inputReadable?1:0,input.inputTruncated?1:0,input.inputFault?1:0,
        input.sourceName,input.stateID,input.stateType,input.baseSID,input.objectType);
    line[sizeof(line)-1]=0;coop::logLine(line);
#else
    (void)phase;(void)result;(void)input;(void)hand;(void)force;
#endif
}
void savedItemLoadScoped(Item* item,GameSaveState* state) {
    const bool environment=environmentItemHooksReady();
    if (environment) environmentSavedLoadEnter();
    __try { savedItemLoadOriginal(item,state); }
    __finally { if (environment) environmentSavedLoadLeave(); }
}
void savedContainerLoadScoped(ContainerItem* item,GameSaveState* state) {
    const bool environment=environmentItemHooksReady();
    if (environment) environmentSavedLoadEnter();
    __try { savedContainerLoadOriginal(item,state); }
    __finally { if (environment) environmentSavedLoadLeave(); }
}
void __fastcall savedItemLoadHook(Item* item,GameSaveState* state) {
    SavedGroundInput input;
    bool captured=readSavedGroundInput(state,&input);
    savedItemLoadScoped(item,state);
    bool registered=savedGroundRegistered(static_cast<RootObject*>(item));
    logSavedGroundBoundary("item-load",static_cast<RootObject*>(item),state!=0,captured,registered,input);
    if (captured && registered) rememberSavedGroundInput(item,input);
    if (environmentItemHooksReady()) environmentSavedItemLoaded(item,captured,input.firstTime);
}
void __fastcall savedContainerLoadHook(ContainerItem* item,GameSaveState* state) {
    SavedGroundInput input;
    bool captured=readSavedGroundInput(state,&input);
    savedContainerLoadScoped(item,state);
    bool registered=savedGroundRegistered(static_cast<RootObject*>(item));
    logSavedGroundBoundary("container-load",static_cast<RootObject*>(item),state!=0,captured,registered,input);
    if (captured && registered) rememberSavedGroundInput(item,input);
    if (environmentItemHooksReady()) environmentSavedItemLoaded(item,captured,input.firstTime);
}
bool readFactorySavedInput(RootObjectFactory::CreatelistItem* work,SavedGroundInput* input,
                           bool* statePresent,bool* itemWork,int* workType) {
    *statePresent=false; *itemWork=false; *workType=-1;
    __try {
        if (!work) return false;
        if (work->data) *workType=(int)work->data->type;
        *itemWork=*workType==ITEM || *workType==WEAPON ||
            *workType==ARMOUR || *workType==CONTAINER;
        *statePresent=work->saveState!=0;
        return readSavedGroundInput(work->saveState,input);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
GameData* findNativeGroupState(const GameSaveState* state) {
    const auto& states=state->states;
    const auto it=states.find(ITEM_PLACEMENT_GROUP);
    return it==states.end() ? 0 : it->second;
}
bool readNativeGroupHand(RootObjectBase* object,unsigned int words[5]) {
    if (!object) return false;
    __try {
        const hand& h=object->getHandle();
        words[0]=(unsigned int)h.type;words[1]=h.container;words[2]=h.containerSerial;
        words[3]=h.index;words[4]=h.serial;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#ifdef KENSHICOOP_HARNESS
unsigned int savedGroupTraceGeneration=0,savedGroupTraceRows=0;
unsigned int reserveSavedGroupTrace(unsigned int generation) {
    // Observe real queued group input without enabling reconciliation or vetoes.
    if ((!environmentItemHooksReady() && !environmentItemTraceHooksReady()) ||
        !savedGroundLockReady) return 0;
    SavedGroundLockGuard guard;
    if (generation!=groundItemIdentityGeneration()) return 0;
    if (savedGroupTraceGeneration!=generation) {
        savedGroupTraceGeneration=generation;
        savedGroupTraceRows=0;
    }
    if (savedGroupTraceRows<128) return ++savedGroupTraceRows;
    if (savedGroupTraceRows==128) {
        ++savedGroupTraceRows;
        char line[256];_snprintf(line,sizeof(line)-1,
            "[environment-native] GROUP-FACTORY-TRUNCATED observeOnly=1 generation=%u cap=128 furtherOccurrencesOmitted=1",generation);
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
    return 0;
}
// All native input reads finish before process consumes work/saveState. These
// POD snapshots are evidence only: neither absent state nor lookup success is
// permission to adopt a group or its children. Bounds are per occurrence.
enum GroupTraceStatus { GROUP_UNREAD, GROUP_OK, GROUP_NULL, GROUP_ABSENT, GROUP_FAULT };
const char* groupTraceStatus(int status) {
    switch (status) {
    case GROUP_OK:return "ok";
    case GROUP_NULL:return "null";
    case GROUP_ABSENT:return "absent";
    case GROUP_FAULT:return "fault";
    default:return "not-read";
    }
}
enum { GROUP_TRACE_CHILDREN=4, GROUP_TRACE_STATES=3 };
struct GroupTraceData {
    GameData* pointer;
    int status,type;
    bool truncated;
    char sid[256];
};
struct GroupTraceState {
    char id[256];
    bool truncated;
    GroupTraceData source;
};
struct GroupTraceChild {
    const void* pointer;
    int status;
    char key[256],ref[256];
    bool truncated,statesTruncated;
    unsigned int stateCount,stateRows;
    GroupTraceData source;
    GroupTraceState states[GROUP_TRACE_STATES];
};
struct GroupTraceInstances {
    int status;
    size_t count;
    unsigned int rows;
    bool truncated;
    GroupTraceChild children[GROUP_TRACE_CHILDREN];
};
struct GroupTraceInput {
    const void* work;
    GameSaveState* state;
    GameDataContainer* source;
    const void* home;
    const void* container;
    const void* callback;
    int workStatus,stateStatus,hasStatus,getStatus,homeStatus;
    bool hasState,firstTime;
    unsigned int homeHand[5];
    GroupTraceData data,nested;
    GroupTraceInstances templateInstances,savedInstances;
};
void copyGroupTraceText(char text[256],const std::string& source,bool* truncated) {
    if (source.size()>=256) *truncated=true;
    strncpy(text,source.c_str(),255);text[255]=0;
}
void readGroupTraceData(GameData* data,GroupTraceData* out) {
    out->pointer=data;out->type=-1;
    if (!data) { out->status=GROUP_NULL;return; }
    __try {
        out->type=(int)data->type;
        copyGroupTraceText(out->sid,data->stringID,&out->truncated);
        out->status=GROUP_OK;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out->status=GROUP_FAULT; }
}
void readGroupTraceSource(GameDataContainer* source,const std::string& id,GroupTraceData* out) {
    out->type=-1;
    if (!source) { out->status=GROUP_ABSENT;return; }
    __try { readGroupTraceData(source->getData(id),out); }
    __except (EXCEPTION_EXECUTE_HANDLER) { out->status=GROUP_FAULT; }
}
void readGroupTraceHand(RootObjectBase* object,unsigned int words[5],int* status) {
    if (!object) { *status=GROUP_NULL;return; }
    __try {
        const hand& h=object->getHandle();
        words[0]=(unsigned int)h.type;words[1]=h.container;words[2]=h.containerSerial;
        words[3]=h.index;words[4]=h.serial;
        *status=GROUP_OK;
    } __except (EXCEPTION_EXECUTE_HANDLER) { *status=GROUP_FAULT; }
}
void readGroupTraceChild(const std::string& key,const GameData::ObjectInstance& instance,
        GameDataContainer* source,GroupTraceChild* out) {
    out->pointer=&instance;
    __try {
        copyGroupTraceText(out->key,key,&out->truncated);
        copyGroupTraceText(out->ref,instance.refID,&out->truncated);
        readGroupTraceSource(source,instance.refID,&out->source);
        out->stateCount=instance.stateIDs.size();
        out->statesTruncated=out->stateCount>GROUP_TRACE_STATES;
        for (unsigned int i=0;i<out->stateCount && i<GROUP_TRACE_STATES;++i) {
            GroupTraceState* state=&out->states[i];
            ++out->stateRows; // Preserve partial rows if a native string faults.
            copyGroupTraceText(state->id,instance.stateIDs[i],&state->truncated);
            readGroupTraceSource(source,instance.stateIDs[i],&state->source);
        }
        out->status=GROUP_OK;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out->status=GROUP_FAULT; }
}
void copyGroupTraceInstances(GameData* data,GameDataContainer* source,GroupTraceInstances* out) {
    out->count=data->instances.size();
    out->truncated=out->count>GROUP_TRACE_CHILDREN;
    // Keep map iterator destruction outside the v100 SEH function.
    for (auto it=data->instances.begin();it!=data->instances.end() &&
            out->rows<GROUP_TRACE_CHILDREN;++it) {
        GroupTraceChild* child=&out->children[out->rows++];
        readGroupTraceChild(it->first,it->second,source,child);
    }
    out->status=GROUP_OK;
}
void readGroupTraceInstances(GameData* data,GameDataContainer* source,GroupTraceInstances* out) {
    if (!data) { out->status=GROUP_NULL;return; }
    __try { copyGroupTraceInstances(data,source,out); }
    __except (EXCEPTION_EXECUTE_HANDLER) { out->status=GROUP_FAULT; }
}
void readFactoryGroupInput(RootObjectFactory::CreatelistItem* work,GroupTraceInput* out) {
    memset(out,0,sizeof(*out));out->work=work;
    out->data.type=out->nested.type=-1;
    if (!work) { out->workStatus=GROUP_NULL;return; }
    __try {
        out->state=work->saveState;
        out->home=work->homeBuilding;out->container=work->container;
        out->callback=work->callbackObject;
        readGroupTraceHand(static_cast<RootObjectBase*>(work->homeBuilding),out->homeHand,&out->homeStatus);
        readGroupTraceData(work->data,&out->data);
        out->workStatus=GROUP_OK;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out->workStatus=GROUP_FAULT;return; }
    if (out->state) {
        __try {
            out->source=out->state->dataSource;
            out->firstTime=out->state->firstTime;
            out->stateStatus=GROUP_OK;
        } __except (EXCEPTION_EXECUTE_HANDLER) { out->stateStatus=GROUP_FAULT; }
        __try {
            out->hasState=out->state->hasState(ITEM_PLACEMENT_GROUP);
            out->hasStatus=GROUP_OK;
        } __except (EXCEPTION_EXECUTE_HANDLER) { out->hasStatus=GROUP_FAULT; }
        __try {
            readGroupTraceData(findNativeGroupState(out->state),&out->nested);
            out->getStatus=GROUP_OK;
        } __except (EXCEPTION_EXECUTE_HANDLER) { out->getStatus=GROUP_FAULT; }
        if (out->hasStatus==GROUP_OK && !out->hasState &&
                out->getStatus==GROUP_OK && !out->nested.pointer)
            out->nested.status=GROUP_ABSENT;
    } else {
        out->stateStatus=GROUP_NULL;
        out->hasStatus=out->getStatus=out->nested.status=GROUP_ABSENT;
    }
    readGroupTraceInstances(out->data.pointer,out->source,&out->templateInstances);
    readGroupTraceInstances(out->nested.pointer,out->source,&out->savedInstances);
}
void readFactoryGroupResult(RootObjectBase* result,unsigned int words[5],
                            int* status,bool* registered) {
    *registered=false;
    readGroupTraceHand(result,words,status);
    if (*status!=GROUP_OK) return;
    __try { *registered=result->getHandle().getRootObjectBase()==result; }
    __except (EXCEPTION_EXECUTE_HANDLER) { *status=GROUP_FAULT; }
}
#endif
bool copyNativeGroupSourceText(char text[128],const std::string& source) {
    const size_t size=source.size();
    if (!size || size>=128 || memchr(source.c_str(),0,size)) return false;
    memcpy(text,source.c_str(),size);
    text[size]=0;
    return true;
}
bool nativeGroupSourceIdentityValid(const NativeEnvironmentGroupSource& source) {
    return source.groupSID[0] && memchr(source.groupSID,0,sizeof(source.groupSID)) &&
        source.sourceName[0] && memchr(source.sourceName,0,sizeof(source.sourceName)) &&
        source.instanceID[0] && memchr(source.instanceID,0,sizeof(source.instanceID)) &&
        environment::groupPlacementValid(source.placement) &&
        (!source.placement.present || source.firstTime);
}
bool sameNativeGroupIdentity(const NativeEnvironmentGroupSource& a,const NativeEnvironmentGroupSource& b) {
    return nativeGroupSourceIdentityValid(a) && nativeGroupSourceIdentityValid(b) &&
        !strcmp(a.groupSID,b.groupSID) && !strcmp(a.sourceName,b.sourceName) &&
        !strcmp(a.instanceID,b.instanceID) &&
        !environment::compareGroupPlacement(a.placement,b.placement);
}
bool nativeGroupHandResolves(const unsigned int words[5],RootObjectBase* object) {
    __try {
        hand recorded(words[3],words[4],(itemType)words[0],words[1],words[2]);
        return object && !recorded.isNull() && recorded.getRootObjectBase()==object;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool nativeGroupHandPositivelyAbsent(const unsigned int words[5]) {
    __try {
        hand recorded(words[3],words[4],(itemType)words[0],words[1],words[2]);
        return !recorded.isNull() && recorded.getRootObjectBase()==0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// BuildingInterior is opaque in the SDK. Observe the Building* actually passed
// by the two native type-83 dispatch branches instead of reading its layout.
typedef RootObjectBase* (__fastcall* NativeGroupConstructFn)(RootObjectBase*,GameData*,
    const hand*,Building*,const Ogre::Vector3*,const Ogre::Quaternion*,void*);
NativeGroupConstructFn nativeGroupConstructOriginal=0;
bool nativeGroupConstructInstalled=false;
const void* nativeGroupConstructParentCaller=0;
const void* nativeGroupConstructWorldCaller=0;
struct NativeGroupConstructionSpan {
    NativeEnvironmentGroupSource* source;
    const GameData* data;
    RootObjectBase* object;
    Building* parent;
    EnvironmentGroupPlacement local,parentPlacement;
    unsigned int parentHand[5],calls;
    const char* rejected;
};
__declspec(thread) NativeGroupConstructionSpan* nativeGroupConstructionSpan=0;
bool captureNativeGroupParent(Building* parent,unsigned int words[5],
        EnvironmentGroupPlacement* placement) {
    __try {
        if (!parent || !readNativeGroupHand(parent,words) ||
            words[0]!=(unsigned int)BUILDING || !nativeGroupHandResolves(words,parent) ||
            parent->getDataType()!=BUILDING) return false;
        const Ogre::Vector3 position=parent->getPosition();
        const Ogre::Quaternion rotation=parent->getOrientation();
        placement->present=1;
        placement->x=position.x;placement->y=position.y;placement->z=position.z;
        placement->rotationW=rotation.w;placement->rotationX=rotation.x;
        placement->rotationY=rotation.y;placement->rotationZ=rotation.z;
        unsigned int closing[5]={0};
        return environment::groupPlacementValid(*placement) &&
            readNativeGroupHand(parent,closing) && !memcmp(words,closing,sizeof(closing)) &&
            nativeGroupHandResolves(words,parent);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void observeNativeGroupConstruction(NativeGroupConstructionSpan* span,RootObjectBase* object,
        GameData* data,Building* parent,const Ogre::Vector3* position,
        const Ogre::Quaternion* rotation,const void* caller) {
    if (!span || !span->source->firstTime) return;
    if (++span->calls!=1) { span->rejected="constructor_occurrence_ambiguous";return; }
    if (span->rejected) return;
    __try {
        if ((caller!=nativeGroupConstructParentCaller && caller!=nativeGroupConstructWorldCaller) ||
            (caller==nativeGroupConstructParentCaller)!=bool(parent) ||
            span->source->identityGeneration!=groundItemIdentityGeneration() ||
            data!=span->data || !position || !rotation ||
            position->x!=span->local.x || position->y!=span->local.y || position->z!=span->local.z ||
            rotation->w!=span->local.rotationW || rotation->x!=span->local.rotationX ||
            rotation->y!=span->local.rotationY || rotation->z!=span->local.rotationZ) {
            span->rejected="constructor_input_mismatch";return;
        }
        span->object=object;span->parent=parent;
        if (parent && !captureNativeGroupParent(parent,span->parentHand,&span->parentPlacement)) {
            span->rejected="constructor_parent_unregistered";return;
        }
        EnvironmentGroupPlacement world={0};
        if (!environment::composeGroupPlacement(span->local,
                parent?&span->parentPlacement:0,world)) {
            span->rejected="constructor_placement_invalid";return;
        }
        span->source->placement=world;
        if (parent) {
            const unsigned int* home=span->source->homeHand;
            if ((home[0]|home[1]|home[2]|home[3]|home[4]) &&
                    memcmp(home,span->parentHand,sizeof(span->parentHand))) {
                span->rejected="constructor_home_mismatch";return;
            }
            memcpy(span->source->homeHand,span->parentHand,sizeof(span->parentHand));
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { span->rejected="constructor_input_fault"; }
}
RootObjectBase* __fastcall nativeGroupConstructHook(RootObjectBase* object,GameData* data,
        const hand* handle,Building* parent,const Ogre::Vector3* position,
        const Ogre::Quaternion* rotation,void* finalArgument) {
    NativeGroupConstructionSpan* span=nativeGroupConstructionSpan;
    observeNativeGroupConstruction(span,object,data,parent,position,rotation,_ReturnAddress());
    // Never catch, retry or veto native construction. All work input was copied
    // before this call; the original producer and return value remain intact.
    RootObjectBase* result=nativeGroupConstructOriginal(object,data,handle,parent,
        position,rotation,finalArgument);
    if (span && span->source->firstTime && !span->rejected) {
        unsigned int closingHand[5]={0};EnvironmentGroupPlacement closing={0};
        if (result!=span->object || span->source->identityGeneration!=groundItemIdentityGeneration())
            span->rejected="constructor_lifetime_changed";
        else if (parent && (!nativeGroupHandResolves(span->parentHand,parent) ||
                !captureNativeGroupParent(parent,closingHand,&closing) ||
                memcmp(closingHand,span->parentHand,sizeof(closingHand)) ||
                memcmp(&closing,&span->parentPlacement,sizeof(closing))))
            span->rejected="constructor_parent_changed";
    }
    return result;
}
intptr_t nativeGroupConstructorAddress(intptr_t process) {
    // Steam 1.0.65: reviewed .pdata factory body 580CE0..5825EA, group
    // constructor 552A60..552DD8. Resolve relative calls, not header RVAs.
    const unsigned char selector[]={0x83,0xfb,0x53,0x0f,0x85,0xbc,0x01,0,0,
        0x49,0x8b,0x04,0x24,0x48,0x85,0xc0,0x0f,0x84,0xcb,0,0,0,
        0x83,0x78,0x40,0x05,0x0f,0x85,0xc1,0,0,0,0x48,0x8b,0xb8,0x90,0,0,0};
    const unsigned char parentArgs[]={0x49,0x8d,0x44,0x24,0x30,0x49,0x8d,0x4c,0x24,0x20,
        0x48,0x89,0x74,0x24,0x30,0x48,0x89,0x44,0x24,0x28,0x48,0x89,0x4c,0x24,0x20,
        0x4c,0x8b,0xcf,0x4c,0x8d,0x45,0xf0,0x49,0x8b,0x54,0x24,0x18,0x49,0x8b,0xcb,0xe8};
    const unsigned char worldArgs[]={0x45,0x33,0xc9,0x4c,0x8d,0x45,0xf0,
        0x49,0x8b,0x54,0x24,0x18,0x49,0x8b,0xcb,0xe8};
    const unsigned char entry[]={0x40,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
        0x48,0x8b,0xec,0x48,0x81,0xec,0x80,0,0,0};
    const unsigned char parentReads[]={0x48,0x8b,0x06,0x48,0x8d,0x55,0xa0,0x48,0x8b,0xce,0xff,0x50,0x40,
        0x4c,0x8b,0x1e,0x48,0x8d,0x55,0xd0,0x48,0x8b,0xce,0x41,0xff,0x93,0xc0,0,0,0};
    __try {
        const unsigned char* p=reinterpret_cast<const unsigned char*>(process);
        if (!p || memcmp(p+0x681,selector,sizeof(selector)) ||
            memcmp(p+0x6f8,parentArgs,sizeof(parentArgs)) ||
            memcmp(p+0x794,parentArgs,25) ||
            memcmp(p+0x7ad,worldArgs,sizeof(worldArgs))) return 0;
        const unsigned char* parentThunk=p+0x725+*reinterpret_cast<const int*>(p+0x721);
        const unsigned char* worldThunk=p+0x7c1+*reinterpret_cast<const int*>(p+0x7bd);
        if (parentThunk!=worldThunk || *parentThunk!=0xe9) return 0;
        const unsigned char* target=parentThunk+5+*reinterpret_cast<const int*>(parentThunk+1);
        if (memcmp(target,entry,sizeof(entry)) ||
            memcmp(target+0x2a4,parentReads,sizeof(parentReads))) return 0;
        nativeGroupConstructParentCaller=p+0x725;
        nativeGroupConstructWorldCaller=p+0x7c1;
        return reinterpret_cast<intptr_t>(target);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
const char* snapshotNativeGroupSource(RootObjectFactory::CreatelistItem* work,
        unsigned int generation,NativeEnvironmentGroupSource* out,NativeGroupConstructionSpan* construction) {
    memset(out,0,sizeof(*out));
    out->identityGeneration=generation;
    // This invocation owns its immutable typed arguments across nested/deferred
    // native work. Never read the consumed queue entry or current group pose.
    __try {
        if (!work || !work->data || work->data->type!=ITEM_PLACEMENT_GROUP)
            return "input_not_typed_group";
        construction->data=work->data;
        if (!copyNativeGroupSourceText(out->groupSID,work->data->stringID))
            return "input_group_sid_invalid";
        GameSaveState* state=work->saveState;
        if (!state || !state->dataSource || !state->baseData)
            return "input_envelope_missing";
        if (state->baseData->type!=ITEM_PLACEMENT_GROUP ||
            state->baseData->stringID!=work->data->stringID ||
            (state->instance && state->instance->refID!=work->data->stringID))
            return "input_envelope_group_mismatch";
        if (!copyNativeGroupSourceText(out->sourceName,state->dataSource->name) ||
            !copyNativeGroupSourceText(out->instanceID,state->instanceID))
            return "input_source_tuple_invalid";
        out->firstTime=state->firstTime;
        if (out->firstTime) {
            out->placement.present=1;
            out->placement.x=work->position.x;
            out->placement.y=work->position.y;
            out->placement.z=work->position.z;
            out->placement.rotationW=work->rotation.w;
            out->placement.rotationX=work->rotation.x;
            out->placement.rotationY=work->rotation.y;
            out->placement.rotationZ=work->rotation.z;
            if (!environment::groupPlacementValid(out->placement))
                return "input_template_placement_invalid";
            // Raw job arguments are only constructor-match evidence. They are
            // not admitted as identity until the actual parent input is observed.
            construction->local=out->placement;
            if (!nativeGroupConstructInstalled) return "constructor_hook_unavailable";
        }
        if (work->homeBuilding) {
            RootObjectBase* home=static_cast<RootObjectBase*>(work->homeBuilding);
            if (!readNativeGroupHand(home,out->homeHand) ||
                !nativeGroupHandResolves(out->homeHand,home)) return "input_home_unregistered";
        }
        out->complete=true;
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out->complete=false;return "input_read_fault"; }
}
bool nativeGroupSourceMatches(RootObjectBase* object,const NativeEnvironmentGroupSource& source) {
    __try {
        // Resolve the stored full native hand BEFORE touching the captured address.
        // A pointer supplied by a caller is never converted to a native object.
        if (!nativeGroupSourceIdentityValid(source) ||
            source.groupHand[0]!=(unsigned int)ITEM_PLACEMENT_GROUP ||
            !nativeGroupHandResolves(source.groupHand,object)) return false;
        unsigned int current[5]={0};
        if (!readNativeGroupHand(object,current) || memcmp(current,source.groupHand,sizeof(current)) ||
            object->getDataType()!=ITEM_PLACEMENT_GROUP) return false;
        GameData* data=object->getGameData();
        return data && data->type==ITEM_PLACEMENT_GROUP &&
            data->stringID.size()==strlen(source.groupSID) &&
            !memcmp(data->stringID.c_str(),source.groupSID,data->stringID.size());
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool readNativeGroupResult(RootObjectBase* result,unsigned int words[5]) {
    if (!readNativeGroupHand(result,words) || words[0]!=(unsigned int)ITEM_PLACEMENT_GROUP ||
        !nativeGroupHandResolves(words,result))
        return false;
    __try {
        GameData* data=result->getGameData();
        return result->getDataType()==ITEM_PLACEMENT_GROUP &&
            data && data->type==ITEM_PLACEMENT_GROUP;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void reapNativeGroupSources() {
    for (unsigned int i=0;i<nativeGroupSourceCount;++i) {
        NativeEnvironmentGroupRecord& row=nativeGroupSources[i];
        if (!row.object || !nativeGroupHandPositivelyAbsent(row.source.groupHand) ||
            !retireNativeGroupRecovery(i)) continue;
        memset(&row,0,sizeof(row));
        publishNativeGroupSourceChange();
    }
    while (nativeGroupSourceCount && !nativeGroupSources[nativeGroupSourceCount-1].object)
        --nativeGroupSourceCount;
}
void logNativeGroupSourceIssue(const NativeEnvironmentGroupSource& source,const char* reason,
        const unsigned int conflict[5]) {
    // Called only at a factory occurrence under savedGroundLock, never from a
    // capture retry. This budget is independent of the initial factory trace.
    static unsigned int generation=0,rows=0;
    if (generation!=source.identityGeneration) { generation=source.identityGeneration;rows=0; }
    if (rows>=64) return;
    ++rows;
    const EnvironmentGroupPlacement& p=source.placement;
    const unsigned int empty[5]={0};
    const unsigned int* other=conflict?conflict:empty;
    char line[1536];_snprintf(line,sizeof(line)-1,
        "[environment-native] GROUP-SOURCE-INCOMPLETE observeOnly=1 reason=%s generation=%u event=%u cap=64 groupHand=%u,%u,%u,%u,%u conflictHand=%u,%u,%u,%u,%u firstTime=%d source='%.127s' instance='%.127s' groupSID='%.127s' placement=%u position=%.9g,%.9g,%.9g rotation=%.9g,%.9g,%.9g,%.9g admission=unchanged ack=0",
        reason?reason:"producer_incomplete",source.identityGeneration,rows,
        source.groupHand[0],source.groupHand[1],source.groupHand[2],source.groupHand[3],source.groupHand[4],
        other[0],other[1],other[2],other[3],other[4],source.firstTime?1:0,
        source.sourceName,source.instanceID,source.groupSID,p.present,
        p.x,p.y,p.z,p.rotationW,p.rotationX,p.rotationY,p.rotationZ);
    line[sizeof(line)-1]=0;
    try { logLine(line); } catch (...) {} // Diagnostics cannot alter provenance.
}
void rememberNativeGroupSource(RootObjectFactory* factory,RootObjectBase* result,
        NativeEnvironmentGroupSource& source,const char* incompleteReason) {
    if (!result || !savedGroundLockReady) return;
    const bool groupResult=readNativeGroupResult(result,source.groupHand);
    if (!incompleteReason && !nativeGroupEpochArmed) incompleteReason="epoch_unarmed";
    if (!incompleteReason && !groupResult) incompleteReason="result_not_registered_group";
    if (!incompleteReason && !nativeGroupSourceMatches(result,source))
        incompleteReason="result_source_mismatch";
    source.complete=source.complete && !incompleteReason;
    bool producerComplete=source.complete;
    if (groupResult) { try { installNativeGroupSavedIdentityObservers(result); } catch (...) {} }
    SavedGroundLockGuard guard;
    if (source.identityGeneration!=groundItemIdentityGeneration()) return;
    reapNativeGroupSources();
    bool seenPointer=false,ambiguous=false;
    unsigned int collisionHand[5]={0};
    for (unsigned int i=0;i<nativeGroupSourceCount;++i) {
        NativeEnvironmentGroupRecord& previous=nativeGroupSources[i];
        if (!previous.object) continue;
        const bool samePointer=previous.object==result;
        const bool sameHand=groupResult &&
            !memcmp(previous.source.groupHand,source.groupHand,sizeof(source.groupHand));
        const bool sameRawIdentity=source.sourceName[0] && source.instanceID[0] && source.groupSID[0] &&
            !strcmp(previous.source.sourceName,source.sourceName) &&
            !strcmp(previous.source.instanceID,source.instanceID) &&
            !strcmp(previous.source.groupSID,source.groupSID);
        // Only validated exact typed placements disambiguate a reused template
        // tuple. Invalid placement evidence must not escape a raw collision.
        const bool sameIdentity=sameRawIdentity &&
            (!environment::groupPlacementValid(previous.source.placement) ||
             !environment::groupPlacementValid(source.placement) ||
             !environment::compareGroupPlacement(previous.source.placement,source.placement));
        if (!samePointer && !sameHand && !sameIdentity) continue;
        // A still-registered duplicate is ambiguous for this generation.
        previous.source.complete=false;
        if (samePointer || sameHand || (sameIdentity &&
            (source.placement.present || previous.source.placement.present))) {
            previous.producerComplete=false;
            producerComplete=false;
        }
        if (!ambiguous) {
            incompleteReason=samePointer?"duplicate_pointer":sameHand?"duplicate_full_hand":
                "duplicate_full_identity";
            memcpy(collisionHand,previous.source.groupHand,sizeof(collisionHand));
        }
        publishNativeGroupSourceChange();
        ambiguous=true;
        seenPointer=seenPointer || samePointer;
    }
    source.complete=source.complete && !ambiguous;
    if (!source.complete) logNativeGroupSourceIssue(source,incompleteReason,collisionHand);
    if (seenPointer || !groupResult || nativeGroupSourceOverflow) return;
    unsigned int slot=0;
    while (slot<nativeGroupSourceCount && nativeGroupSources[slot].object) ++slot;
    if (slot>=coop::ENVIRONMENT_ITEMS_MAX) {
        logNativeGroupSourceIssue(source,"source_table_overflow",0);
        nativeGroupSourceOverflow=true; // All lookups fail until generation reset.
        publishNativeGroupSourceChange();
        return;
    }
    if (slot==nativeGroupSourceCount) ++nativeGroupSourceCount;
    NativeEnvironmentGroupRecord& stored=nativeGroupSources[slot];
    stored.object=result;
    stored.factory=factory;
    stored.source=source;
    stored.producerComplete=producerComplete;
    publishNativeGroupSourceChange();
}
#ifdef KENSHICOOP_HARNESS
void logGroupTraceInstances(const char* kind,const GroupTraceInstances& instances,
        unsigned int generation,unsigned int row) {
    char line[2048];
    _snprintf(line,sizeof(line)-1,
        "[environment-native] GROUP-FACTORY-INSTANCES phase=INPUT observeOnly=1 generation=%u row=%u kind=%s "
        "status=%s count=%Iu rows=%u childCap=%u truncated=%d stateCap=%u",
        generation,row,kind,groupTraceStatus(instances.status),instances.count,instances.rows,
        GROUP_TRACE_CHILDREN,instances.truncated?1:0,GROUP_TRACE_STATES);
    line[sizeof(line)-1]=0;coop::logLine(line);
    for (unsigned int i=0;i<instances.rows;++i) {
        const GroupTraceChild& child=instances.children[i];
        _snprintf(line,sizeof(line)-1,
            "[environment-native] GROUP-FACTORY-CHILD phase=INPUT observeOnly=1 generation=%u row=%u kind=%s child=%u "
            "instance=%p status=%s key='%.255s' ref='%.255s' textTruncated=%d stateCount=%u stateRows=%u statesTruncated=%d "
            "sourceLookup=%s sourceData=%p sourceSID='%.255s' sourceType=%d sourceTextTruncated=%d",
            generation,row,kind,i,child.pointer,groupTraceStatus(child.status),child.key,child.ref,
            child.truncated?1:0,child.stateCount,child.stateRows,child.statesTruncated?1:0,
            groupTraceStatus(child.source.status),child.source.pointer,child.source.sid,
            child.source.type,child.source.truncated?1:0);
        line[sizeof(line)-1]=0;coop::logLine(line);
        for (unsigned int j=0;j<child.stateRows;++j) {
            const GroupTraceState& state=child.states[j];
            _snprintf(line,sizeof(line)-1,
                "[environment-native] GROUP-FACTORY-CHILD-STATE phase=INPUT observeOnly=1 generation=%u row=%u kind=%s child=%u state=%u "
                "id='%.255s' textTruncated=%d sourceLookup=%s sourceData=%p sourceSID='%.255s' sourceType=%d sourceTextTruncated=%d",
                generation,row,kind,i,j,state.id,state.truncated?1:0,groupTraceStatus(state.source.status),
                state.source.pointer,state.source.sid,state.source.type,state.source.truncated?1:0);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
    }
}
void logFactoryGroupBoundary(const char* phase,int workType,RootObjectBase* result,
        bool statePresent,bool captured,const SavedGroundInput& input,
        const GroupTraceInput& native,unsigned int generation,unsigned int row) {
    unsigned int words[5]={0,0,0,0,0};int resultStatus=GROUP_UNREAD;bool registered=false;
    if (result || phase[0]=='R') readFactoryGroupResult(result,words,&resultStatus,&registered);
    const bool textTruncated=native.data.truncated || input.instanceID.size()>255 ||
        input.sourceName.size()>255 || input.instanceRef.size()>255 || input.baseSID.size()>255;
    char line[4096];_snprintf(line,sizeof(line)-1,
        "[environment-native] GROUP-FACTORY phase=%s observeOnly=1 generation=%u currentGeneration=%u inputGeneration=%u row=%u cap=128 "
        "work=%p type=%d sid='%.255s' sidCaptured=%d result=%p group=%p groupHand=%u,%u,%u,%u,%u handRead=%d groupRegistered=%d resultStatus=%s "
        "statePresent=%d captured=%d captureMeaning=plugin-envelope firstTime=%d instance='%.255s' source='%.255s' ref='%.255s' base='%.255s' textTruncated=%d "
        "snapshot=input-before-original sidStatus=%s nativeWorkStatus=%s nativeState=%p nativeStateStatus=%s nativeFirstTime=%d dataSource=%p "
        "hasGroupStateStatus=%s hasGroupState=%d getGroupStateStatus=%s nestedStatus=%s nested=%p nestedSID='%.255s' nestedType=%d nestedTextTruncated=%d "
        "homeBuilding=%p homeHand=%u,%u,%u,%u,%u homeHandStatus=%s container=%p callback=%p originScope=not-observed",
        phase,generation,groundItemIdentityGeneration(),input.generation,row,native.work,workType,
        native.data.sid,native.data.status==GROUP_OK?1:0,result,result,
        words[0],words[1],words[2],words[3],words[4],resultStatus==GROUP_OK?1:0,registered?1:0,groupTraceStatus(resultStatus),
        statePresent?1:0,captured?1:0,input.firstTime?1:0,input.instanceID.c_str(),input.sourceName.c_str(),
        input.instanceRef.c_str(),input.baseSID.c_str(),textTruncated?1:0,
        groupTraceStatus(native.data.status),groupTraceStatus(native.workStatus),native.state,groupTraceStatus(native.stateStatus),native.firstTime?1:0,native.source,
        groupTraceStatus(native.hasStatus),native.hasState?1:0,groupTraceStatus(native.getStatus),
        groupTraceStatus(native.nested.status),native.nested.pointer,native.nested.sid,native.nested.type,native.nested.truncated?1:0,
        native.home,native.homeHand[0],native.homeHand[1],native.homeHand[2],native.homeHand[3],native.homeHand[4],
        groupTraceStatus(native.homeStatus),native.container,native.callback);
    line[sizeof(line)-1]=0;coop::logLine(line);
}
#endif
void publishFactoryGroupSource(RootObjectFactory* factory,RootObjectBase* result,
        NativeGroupConstructionSpan& construction) {
    NativeEnvironmentGroupSource& source=*construction.source;
    // Use only the pre-call source and constructor occurrence: native process
    // has consumed work/saveState. Finish enrollment before its scopes unwind.
    if (!construction.rejected && source.firstTime &&
            (construction.calls!=1 || construction.object!=result))
        construction.rejected="constructor_occurrence_missing";
#ifdef KENSHICOOP_HARNESS
    char lifecycleValue[4]={0};
    const bool lifecycleTrace=GetEnvironmentVariableA("KENSHICOOP_ENV_LIFECYCLE_DIAG",
        lifecycleValue,sizeof(lifecycleValue))==1 && lifecycleValue[0]=='1';
    const u64 groupRevisionBefore=lifecycleTrace?nativeEnvironmentGroupSourceRevision():0;
    const u64 originBefore=lifecycleTrace?environmentOriginRevision():0;
#endif
    rememberNativeGroupSource(factory,result,source,construction.rejected);
#ifdef KENSHICOOP_HARNESS
    if (lifecycleTrace) {
        const u64 groupRevisionAfter=nativeEnvironmentGroupSourceRevision();
        const u64 originAfter=environmentOriginRevision();
        if (groupRevisionBefore!=groupRevisionAfter) {
            char line[1024];_snprintf(line,sizeof(line)-1,
                "[environment-native] GROUP-SOURCE-PUBLISHED observeOnly=1 identityGeneration=%u source='%.127s' instance='%.127s' sid='%.127s' firstTime=%d complete=%d groupRevisionBefore=%I64u groupRevisionAfter=%I64u originBefore=%I64u originAfter=%I64u originInvalidated=%d localWitness=1 hand=%u,%u,%u,%u,%u",
                source.identityGeneration,source.sourceName,source.instanceID,source.groupSID,
                source.firstTime?1:0,source.complete?1:0,groupRevisionBefore,groupRevisionAfter,
                originBefore,originAfter,originBefore!=originAfter?1:0,
                source.groupHand[0],source.groupHand[1],source.groupHand[2],source.groupHand[3],source.groupHand[4]);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
    }
#endif
}
RootObjectBase* processFactoryWithProceduralOrigin(RootObjectFactory* factory,
        RootObjectFactory::CreatelistItem* work,NativeGroupConstructionSpan* construction=0) {
    proceduralFactoryWorkEnter(work);
    RootObjectBase* result=0;
    const bool environmentScope=environmentItemHooksReady();
    const u32 environmentOrigin=environmentFactoryWorkBegin(work);
    NativeGroupConstructionSpan* previous=nativeGroupConstructionSpan;
    nativeGroupConstructionSpan=construction;
    __try {
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        result=observeNativeNestFactoryProcess(factory,work,savedFactoryProcessOriginal);
#else
        result=savedFactoryProcessOriginal(factory,work);
#endif
        environmentFactoryProcessed(result,environmentOrigin);
        if (construction && construction->source) publishFactoryGroupSource(factory,result,*construction);
    }
    __finally {
        nativeGroupConstructionSpan=previous;
        if (environmentScope) environmentFactoryWorkEnd();
        proceduralFactoryWorkLeave();
    }
    return result;
}
#ifdef KENSHICOOP_HARNESS
__declspec(noinline) RootObjectBase* traceFactoryGroupProcess(RootObjectFactory* factory,
        RootObjectFactory::CreatelistItem* work,int workType,bool statePresent,
        bool captured,const SavedGroundInput& input,unsigned int generation,unsigned int row,
        NativeGroupConstructionSpan* construction) {
    // Keep the bounded nested-state snapshot off every non-traced factory frame.
    GroupTraceInput groupInput;
    readFactoryGroupInput(work,&groupInput);
    logFactoryGroupBoundary("INPUT",workType,0,statePresent,captured,input,groupInput,generation,row);
    logGroupTraceInstances("template",groupInput.templateInstances,generation,row);
    logGroupTraceInstances("saved",groupInput.savedInstances,generation,row);
    RootObjectBase* result=processFactoryWithProceduralOrigin(factory,work,construction);
    logFactoryGroupBoundary("RESULT",workType,result,statePresent,captured,input,groupInput,generation,row);
    return result;
}
#endif
void logNativeGroupPlacement(const NativeGroupConstructionSpan& construction) {
#ifdef KENSHICOOP_HARNESS
    const NativeEnvironmentGroupSource& source=*construction.source;
    if (!source.firstTime) return;
    static unsigned int generation=0,rows=0;
    SavedGroundLockGuard guard;
    if (source.identityGeneration!=groundItemIdentityGeneration()) return;
    if (generation!=source.identityGeneration) { generation=source.identityGeneration;rows=0; }
    if (rows>512) return;
    if (++rows==513) {
        coop::logLine("[environment-native] GROUP-PLACEMENT-TRUNCATED observeOnly=1 cap=512 furtherOccurrencesOmitted=1");
        return;
    }
    const EnvironmentGroupPlacement& l=construction.local;
    const EnvironmentGroupPlacement& p=construction.parentPlacement;
    const EnvironmentGroupPlacement& w=source.placement;
    const unsigned int* h=construction.parentHand;
    char line[2048];_snprintf(line,sizeof(line)-1,
        "[environment-native] GROUP-PLACEMENT observeOnly=1 generation=%u event=%u cap=512 firstTime=1 source='%s' instance='%s' groupSID='%s' constructorCalls=%u binding=%s complete=%d parentPresent=%d parentHand=%u,%u,%u,%u,%u localPosition=%.9g,%.9g,%.9g localRotation=%.9g,%.9g,%.9g,%.9g parentPosition=%.9g,%.9g,%.9g parentRotation=%.9g,%.9g,%.9g,%.9g position=%.9g,%.9g,%.9g rotation=%.9g,%.9g,%.9g,%.9g admission=unchanged ack=0",
        generation,rows,source.sourceName,source.instanceID,source.groupSID,construction.calls,
        construction.rejected?construction.rejected:"exact-native-constructor",source.complete?1:0,
        construction.parent?1:0,h[0],h[1],h[2],h[3],h[4],
        l.x,l.y,l.z,l.rotationW,l.rotationX,l.rotationY,l.rotationZ,
        p.x,p.y,p.z,p.rotationW,p.rotationX,p.rotationY,p.rotationZ,
        w.x,w.y,w.z,w.rotationW,w.rotationX,w.rotationY,w.rotationZ);
    line[sizeof(line)-1]=0;coop::logLine(line);
#endif
}
RootObjectBase* __fastcall savedFactoryProcessHook(RootObjectFactory* factory,RootObjectFactory::CreatelistItem* work) {
    SavedGroundInput input; bool statePresent=false,itemWork=false;int workType=-1;
    const unsigned int sourceGeneration=groundItemIdentityGeneration();
    const bool captured=readFactorySavedInput(work,&input,&statePresent,&itemWork,&workType);
    const bool groupWork=workType==ITEM_PLACEMENT_GROUP;
    if (groupWork && nativeGroupObservationReady()) {
        NativeEnvironmentGroupSource source;
        NativeGroupConstructionSpan construction={0};construction.source=&source;
        construction.rejected=snapshotNativeGroupSource(work,sourceGeneration,&source,&construction);
#ifdef KENSHICOOP_HARNESS
        const unsigned int traceRow=reserveSavedGroupTrace(sourceGeneration);
        RootObjectBase* result=traceRow ?
            traceFactoryGroupProcess(factory,work,workType,statePresent,captured,
                input,sourceGeneration,traceRow,&construction) :
            processFactoryWithProceduralOrigin(factory,work,&construction);
#else
        RootObjectBase* result=processFactoryWithProceduralOrigin(factory,work,&construction);
#endif
        logNativeGroupPlacement(construction);
        return result;
    }
    // Observe the exact consumed queue occurrence, preserving native call count and return.
    RootObjectBase* result=processFactoryWithProceduralOrigin(factory,work);
    // A known group is never an Item, even if an Item-shaped read would succeed.
    if (groupWork) return result;
    RootObject* object=reinterpret_cast<RootObject*>(result);
    bool registered=savedGroundRegistered(object);
    if (itemWork || registered) {
        logSavedGroundBoundary("factory-process",object,statePresent,captured,registered,input);
        if (captured && registered) rememberSavedGroundInput(reinterpret_cast<Item*>(object),input);
        // UNKNOWN remains UNKNOWN when registration/input is absent. Never guess a saved id.
    }
    return result;
}
void copyGroundIdentityText(char* dst,unsigned int capacity,
                           const std::string& text,bool* truncated) {
    if (text.size()>=capacity) *truncated=true;
    strncpy(dst,text.c_str(),capacity-1);
    dst[capacity-1]='\0';
}
bool readGroundItemPhysicalIdentity(const unsigned int hand[5],GroundItemIdentityRow* out) {
    RootObject* ro=resolveObjectByHand(hand);
    if (!ro) return false;
    __try {
        if (!ro->typeIsAnItem()) return false;
        if (!readObjectHand(ro,out->hand) ||
            memcmp(hand,out->hand,sizeof(out->hand))!=0) return false;
        Item* item=static_cast<Item*>(ro);
        GameData* gd=item->getGameData();
        if (!gd) return false;
        if (gd->stringID.size()>=sizeof(out->item.stringID)) out->identityTruncated=true;
        strncpy(out->item.stringID,gd->stringID.c_str(),sizeof(out->item.stringID)-1);
        out->item.itemType=(unsigned int)gd->type;
        int quantity=item->quantity;
        if (quantity<0 || quantity>65535) out->identityTruncated=true;
        out->item.quantity=(unsigned short)(quantity<0 ? 0 : (quantity>65535 ? 65535 : quantity));
        out->item.quality=qualityBucketOf(item->quality);
        out->item.level=gradeLevelOf(item);
        out->item.equipped=item->isEquipped ? 1 : 0;
        fillItemProvenance(item,out->item);
        if ((item->manufacturerData &&
             item->manufacturerData->stringID.size()>=sizeof(out->item.manufacturer)) ||
            (item->materialData &&
             item->materialData->stringID.size()>=sizeof(out->item.material)))
            out->identityTruncated=true;
        const ::hand& owner=item->properOwner;
        out->properOwner[0]=(unsigned int)owner.type;
        out->properOwner[1]=owner.container; out->properOwner[2]=owner.containerSerial;
        out->properOwner[3]=owner.index; out->properOwner[4]=owner.serial;
        const ::hand& inventory=item->_whosInventoryWeAreIn;
        out->inventoryOwner[0]=(unsigned int)inventory.type;
        out->inventoryOwner[1]=inventory.container; out->inventoryOwner[2]=inventory.containerSerial;
        out->inventoryOwner[3]=inventory.index; out->inventoryOwner[4]=inventory.serial;
        const ::hand& inside=item->isInsideBuilding;
        out->insideBuilding[0]=(unsigned int)inside.type;
        out->insideBuilding[1]=inside.container; out->insideBuilding[2]=inside.containerSerial;
        out->insideBuilding[3]=inside.index; out->insideBuilding[4]=inside.serial;
        out->condition=item->quality;
        out->charges=item->chargesLeft;
        out->fullCharge=item->originalFullChargeAmount;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace

namespace {
struct NativeGroupCapsule {
    GameDataContainer source;
    std::auto_ptr<GameSaveState> save; // Destroy envelope before its owned source.
    EnvironmentGroupPlacement placement; // Immutable producer binding, not the saved/current pose.
    NativeEnvironmentGroupChildState child;
    unsigned int loadedHand[5];
    Item* loadedObject;
    bool hasChild,activationIssued,loadAttempted;
    NativeGroupCapsule():loadedObject(0),hasChild(false),activationIssued(false),loadAttempted(false) {
        memset(&child,0,sizeof(child));memset(loadedHand,0,sizeof(loadedHand));
        memset(&placement,0,sizeof(placement));
    }
};
struct NativeGroupLoadSpan {
    NativeGroupLoadSpan* previous;
    GameDataContainer* source;
    GameData* raw;
    Item* child;
    unsigned int callbacks,completed,hand[5];
    unsigned int* outHand;
    Item** outChild;
};
__declspec(thread) NativeGroupLoadSpan* nativeGroupLoadSpan=0;
void observeNativeGroupLoadBegin(Item* item,GameDataContainer* source,GameData* raw) {
    NativeGroupLoadSpan* span=nativeGroupLoadSpan;
    if (!span || source!=span->source) return;
    ++span->callbacks;
    if (raw==span->raw && !span->child) {
        span->child=item;
        *span->outChild=item;
        if (item && readObjectHand(item,span->hand) && resolveObjectByHand(span->hand)==item)
            memcpy(span->outHand,span->hand,sizeof(span->hand));
    }
}
void observeNativeGroupLoadEnd(Item* item) {
    NativeGroupLoadSpan* span=nativeGroupLoadSpan;
    if (!span || item!=span->child) return;
    ++span->completed;
    if (!readObjectHand(item,span->hand) || resolveObjectByHand(span->hand)!=item)
        memset(span->hand,0,sizeof(span->hand));
    memcpy(span->outHand,span->hand,sizeof(span->hand));
}
void invokeNativeGroupLoad(RootObjectBase* group,GameSaveState* save,NativeGroupLoadSpan* span) {
    nativeGroupLoadSpan=span;
    __try { group->loadFromSerialise(save); }
    __finally { nativeGroupLoadSpan=span->previous; }
}
struct NativeGroupRecovery {
    NativeGroupCapsule* original;
    NativeGroupCapsule* desired;
    NativeGroupCapsule* prior;
    NativeGroupCapsule* live; // Exact envelope used by the last successful native load.
    GameWorld* world;
    RootObjectBase* group;
    RootObject* retiring; // Opaque identity only after destroy; never dereference it.
    NativeEnvironmentGroupSource source;
    NativeEnvironmentGroupChildState wanted;
    unsigned int expected[5],retiringHand[5];
    float respawnTime;
    bool failed,pending,retirementPending,wantedPresent,authoritative,emptyHandoffLoaded;
#ifdef KENSHICOOP_HARNESS
    // Recent operation receipt, not the rollback base in original (which may
    // revert to prior). Copy before that capsule can be deleted on success.
    NativeEnvironmentGroupChildState emptyCompleteChild;
    float emptyCompleteOriginalRespawn;
    bool emptyComplete;
#endif
};
NativeGroupRecovery nativeGroupRecovery[coop::ENVIRONMENT_ITEMS_MAX]={0};
struct NativeBorrowedEnvelope {
    NativeGroupCapsule* capsule;
    RootObjectBase* group;
    RootObject* child;
    unsigned int groupHand[5],childHand[5];
    bool uncertainChild;
};
// An attempted native load may retain pointers even when our readback fails.
// Reap only after both exact registered objects have gone away.
NativeBorrowedEnvelope nativeBorrowed[coop::ENVIRONMENT_ITEMS_MAX]={0};
unsigned int nativeBorrowedCount=0;
bool nativeBorrowedOverflow=false;
bool reapNativeBorrowed() {
    unsigned int write=0;
    for (unsigned int i=0;i<nativeBorrowedCount;++i) {
        NativeBorrowedEnvelope& row=nativeBorrowed[i];
        if (!row.uncertainChild && !nativeGroupHandResolves(row.groupHand,row.group) &&
            (!row.child || resolveObjectByHand(row.childHand)!=row.child)) {
            delete row.capsule;
            continue;
        }
        if (write!=i) nativeBorrowed[write]=row;
        ++write;
    }
    nativeBorrowedCount=write;
    return write<coop::ENVIRONMENT_ITEMS_MAX;
}
bool retainNativeBorrowed(NativeGroupCapsule*& capsule,RootObjectBase* group,
        const NativeEnvironmentGroupSource& source) {
    if (!capsule) return true;
    if (!capsule->loadAttempted) { delete capsule;capsule=0;return true; }
    if (!reapNativeBorrowed()) {
        if (!nativeBorrowedOverflow) {
            nativeBorrowedOverflow=true;publishNativeGroupSourceChange();
        }
        return false;
    }
    NativeBorrowedEnvelope& row=nativeBorrowed[nativeBorrowedCount++];
    memset(&row,0,sizeof(row));
    row.capsule=capsule;row.group=group;
    memcpy(row.groupHand,source.groupHand,20);
    memcpy(row.childHand,capsule->loadedHand,20);
    row.child=capsule->loadedObject;
    row.uncertainChild=capsule->hasChild &&
        (!row.child || (!row.childHand[3] && !row.childHand[4]));
    capsule=0;
    return true;
}
bool retireNativeGroupRecovery(unsigned int index) {
    NativeGroupRecovery& recovery=nativeGroupRecovery[index];
    if (!retainNativeBorrowed(recovery.desired,recovery.group,recovery.source) ||
        !retainNativeBorrowed(recovery.live,recovery.group,recovery.source)) return false;
    delete recovery.original;
    delete recovery.prior;
    memset(&recovery,0,sizeof(recovery));
    return true;
}
bool nativeBorrowedCapacityForLoad() {
    if (nativeBorrowedOverflow || !reapNativeBorrowed()) return false;
    unsigned int reserved=2; // The requested load and its replaced live envelope.
    for (unsigned int i=0;i<coop::ENVIRONMENT_ITEMS_MAX;++i) {
        const NativeGroupRecovery& recovery=nativeGroupRecovery[i];
        if (recovery.live && recovery.live->loadAttempted) ++reserved;
        if (recovery.desired && recovery.desired->loadAttempted) ++reserved;
        if (reserved>=coop::ENVIRONMENT_ITEMS_MAX) return false;
    }
    return nativeBorrowedCount+reserved<coop::ENVIRONMENT_ITEMS_MAX;
}
void clearNativeGroupRecovery() {
    for (unsigned int i=0;i<coop::ENVIRONMENT_ITEMS_MAX;++i) {
        NativeGroupRecovery& recovery=nativeGroupRecovery[i];
        const bool desiredHeld=retainNativeBorrowed(recovery.desired,recovery.group,recovery.source);
        const bool liveHeld=retainNativeBorrowed(recovery.live,recovery.group,recovery.source);
        delete recovery.original;
        delete recovery.prior;
        recovery.original=recovery.prior=0;
        if (desiredHeld && liveHeld) memset(&recovery,0,sizeof(recovery));
    }
    reapNativeBorrowed();
}
bool sameNativeSource(const NativeEnvironmentGroupSource& a,const NativeEnvironmentGroupSource& b) {
    return a.complete && b.complete && a.identityGeneration==b.identityGeneration &&
        a.firstTime==b.firstTime && !memcmp(a.groupHand,b.groupHand,20) &&
        !memcmp(a.homeHand,b.homeHand,20) && sameNativeGroupIdentity(a,b);
}
RootObjectBase* observedNativeGroup(const NativeEnvironmentGroupSource& source,unsigned int* index) {
    if (!source.complete || !nativeGroupSourceIdentityValid(source) || !savedGroundLockReady) return 0;
    SavedGroundLockGuard guard;
    // Batch capture, registration and saved-alias entry reap stale sources.
    // A point lookup must validate its own full hand below, not sweep all
    // groups again for every member of the same complete capture.
    if (nativeGroupSourceOverflow || nativeBorrowedOverflow ||
        source.identityGeneration!=groundItemIdentityGeneration()) return 0;
    for (unsigned int i=0;i<nativeGroupSourceCount;++i) {
        NativeEnvironmentGroupRecord& record=nativeGroupSources[i];
        if (memcmp(record.source.groupHand,source.groupHand,20)) continue;
        if (!sameNativeSource(record.source,source)) return 0;
        if (!nativeGroupSourceMatches(record.object,record.source)) {
            record.source.complete=false;
            record.producerComplete=false;
            publishNativeGroupSourceChange();
            return 0;
        }
        if (index) *index=i;
        return record.object;
    }
    return 0; // Resolving a caller's unobserved hand never adopts a source.
}
bool sameGroupRecipe(const InvItemEntry& a,const InvItemEntry& b) {
    return a.itemType==(unsigned int)ITEM && b.itemType==(unsigned int)ITEM &&
        !strcmp(a.stringID,b.stringID) && !strcmp(a.manufacturer,b.manufacturer) &&
        !strcmp(a.material,b.material) && a.level==b.level;
}
bool nativeGroupLinkAbsent(const unsigned int h[5]) {
    // Native NULL_ITEM is absent even when setNull left residual payload words.
    // Only the adapter's all-zero sentinel is additionally empty; typed owners stay real.
    if (h[0]==(unsigned int)NULL_ITEM) {
        hand empty(h[3],h[4],(itemType)h[0],h[1],h[2]);
        return empty.isNull();
    }
    return !(h[0]|h[1]|h[2]|h[3]|h[4]);
}
bool sameNativeGroupLink(const unsigned int a[5],const unsigned int b[5]) {
    return !memcmp(a,b,20) || (nativeGroupLinkAbsent(a) && nativeGroupLinkAbsent(b));
}
bool sameGroupChild(const NativeEnvironmentGroupChildState& a,const NativeEnvironmentGroupChildState& b) {
    EnvironmentItemObject x=a.state,y=b.state;
    // Anchors/id are not local authority. Full genuine owner handles are.
    memset(&x.parent,0,sizeof(x.parent));memset(&y.parent,0,sizeof(y.parent));
    memset(&x.properOwner,0,sizeof(x.properOwner));memset(&y.properOwner,0,sizeof(y.properOwner));
    memset(&x.persistentOwner,0,sizeof(x.persistentOwner));memset(&y.persistentOwner,0,sizeof(y.persistentOwner));
    return sameNativeGroupLink(a.parent,b.parent) && sameNativeGroupLink(a.owner,b.owner) &&
        sameNativeGroupLink(a.persistent,b.persistent) && environment::sameNative(x,y);
}
bool nativePlayerOwnedObject(GameWorld* world,RootObject* object) {
    if (!object) return false;
    __try {
        if (object->owner && object->owner->isPlayer) return true;
        if (object->getDataType()==BUILDING)
            return static_cast<Building*>(object)->isThePlayer();
        if (object->getDataType()==CHARACTER)
            return isPlayerSquad(world,static_cast<Character*>(object));
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
    return false;
}
bool nativePlayerOwnedLink(GameWorld* world,const hand& link) {
    const unsigned int words[5]={(unsigned int)link.type,link.container,
        link.containerSerial,link.index,link.serial};
    if (!words[3] && !words[4]) return false;
    RootObject* object=resolveObjectByHand(words);
    unsigned int current[5]={0};
    return object && readObjectHand(object,current) && !memcmp(current,words,20) &&
        nativePlayerOwnedObject(world,object);
}
bool nativePlayerOwnedChild(GameWorld* world,Item* item) {
    if (nativePlayerOwnedObject(world,static_cast<RootObject*>(item))) return true;
    __try {
        return nativePlayerOwnedLink(world,item->properOwner) ||
            nativePlayerOwnedLink(world,item->_whosInventoryWeAreIn) ||
            nativePlayerOwnedLink(world,item->isInsideBuilding);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#ifdef KENSHICOOP_HARNESS
// Bounded rejection receipts for capture and the exact after-respawn admission.
// Copy reader-owned values only; formatting must not probe native objects.
struct NativeGroupReadTrace {
    NativeEnvironmentGroupSource source;
    const char* stage;
    const char* rejected;
    unsigned int censusHand[5],memberHand[5],room[5],savedRoom[5];
    unsigned int exception;
    bool cppException;
};
__declspec(thread) NativeGroupReadTrace* nativeGroupReadTrace=0;
void nativeGroupReadStage(const char* stage) {
    if (nativeGroupReadTrace) nativeGroupReadTrace->stage=stage;
}
GameData* nativeGroupReadRejected() {
    if (nativeGroupReadTrace && !nativeGroupReadTrace->rejected)
        nativeGroupReadTrace->rejected=nativeGroupReadTrace->stage;
    return 0;
}
void nativeGroupReadSource(const NativeEnvironmentGroupSource& source) {
    if (!nativeGroupReadTrace) return;
    nativeGroupReadTrace->source=source;
    memset(nativeGroupReadTrace->censusHand,0,20);
    memset(nativeGroupReadTrace->memberHand,0,20);
    memset(nativeGroupReadTrace->room,0,20);
    memset(nativeGroupReadTrace->savedRoom,0,20);
}
void nativeGroupReadHand(const unsigned int words[5],bool member) {
    if (nativeGroupReadTrace)
        memcpy(member?nativeGroupReadTrace->memberHand:nativeGroupReadTrace->censusHand,words,20);
}
void nativeGroupReadRooms(const unsigned int room[5],const unsigned int saved[5]) {
    if (!nativeGroupReadTrace) return;
    memcpy(nativeGroupReadTrace->room,room,20);
    memcpy(nativeGroupReadTrace->savedRoom,saved,20);
}
struct NativeGroupReadTraceScope {
    NativeGroupReadTrace trace;
    NativeGroupReadTrace* previous;
    bool complete;
    const NativeEnvironmentGroupSource* admissionSource;
    const unsigned int* expected;
    NativeGroupReadTraceScope(const NativeEnvironmentGroupSource* admission=0,const unsigned int* hand=0)
        :previous(nativeGroupReadTrace),complete(false),admissionSource(admission),expected(hand) {
        memset(&trace,0,sizeof(trace));trace.stage="capture.begin";
        nativeGroupReadTrace=&trace;
    }
    ~NativeGroupReadTraceScope() {
        nativeGroupReadTrace=previous;
        if (complete) return;
        if (admissionSource) {
            // Queued retirements are not rejections. Do not restrict diagnostics
            // to one saved source: the first rejected slot can differ by world.
            if (!trace.rejected && !trace.exception && !trace.cppException) return;
            static volatile LONG admissionRows=0; // Process cap; reconnect never resets it.
            const LONG ticket=InterlockedCompareExchange(&admissionRows,0,0);
            if (ticket>=32 || InterlockedCompareExchange(&admissionRows,ticket+1,ticket)!=ticket) return;
            const NativeEnvironmentGroupSource& s=*admissionSource;
            const unsigned int empty[5]={0};
            const unsigned int* h=expected?expected:empty;
            const unsigned int* member=trace.memberHand;
            char line[1536];_snprintf(line,sizeof(line)-1,
                "[environment-native] GROUP-ADMISSION-FAIL observeOnly=1 stage=%s firstRejected=%s exception=%08x cppException=%d event=%ld cap=32 generation=%u groupHand=%u,%u,%u,%u,%u expected=%u,%u,%u,%u,%u member=%u,%u,%u,%u,%u source='%.127s' instance='%.127s' groupSID='%.127s' admission=unchanged ack=0",
                trace.stage,trace.rejected?trace.rejected:"none",trace.exception,trace.cppException?1:0,ticket+1,s.identityGeneration,
                s.groupHand[0],s.groupHand[1],s.groupHand[2],s.groupHand[3],s.groupHand[4],
                h[0],h[1],h[2],h[3],h[4],member[0],member[1],member[2],member[3],member[4],
                s.sourceName,s.instanceID,s.groupSID);
            line[sizeof(line)-1]=0;
            try { logLine(line); } catch (...) {}
            return;
        }
        static volatile LONG observations=0; // Process cap; never reset at reconnect.
        const LONG ticket=InterlockedCompareExchange(&observations,0,0);
        if (ticket>=128 || InterlockedCompareExchange(&observations,ticket+1,ticket)!=ticket) return;
        const NativeEnvironmentGroupSource& s=trace.source;
        const unsigned int* c=trace.censusHand;
        const unsigned int* m=trace.memberHand;
        const unsigned int* r=trace.room;
        const unsigned int* v=trace.savedRoom;
        char line[1536];_snprintf(line,sizeof(line),
            "[environment-native] GROUP-READ-FAIL event=%ld cap=128 observeOnly=1 stage=%s exception=%08x sourceComplete=%d generation=%u groupHand=%u,%u,%u,%u,%u homeHand=%u,%u,%u,%u,%u firstTime=%d source='%.127s' instance='%.127s' groupSID='%.127s' censusHand=%u,%u,%u,%u,%u memberHand=%u,%u,%u,%u,%u room=%u,%u,%u,%u,%u savedRoom=%u,%u,%u,%u,%u admission=unchanged ack=0",
            ticket+1,trace.rejected?trace.rejected:trace.stage,trace.exception,s.complete?1:0,s.identityGeneration,
            s.groupHand[0],s.groupHand[1],s.groupHand[2],s.groupHand[3],s.groupHand[4],
            s.homeHand[0],s.homeHand[1],s.homeHand[2],s.homeHand[3],s.homeHand[4],
            s.firstTime?1:0,s.sourceName,s.instanceID,s.groupSID,
            c[0],c[1],c[2],c[3],c[4],m[0],m[1],m[2],m[3],m[4],
            r[0],r[1],r[2],r[3],r[4],v[0],v[1],v[2],v[3],v[4]);
        line[sizeof(line)-1]=0;
        try { logLine(line); } catch (...) {} // Diagnostics cannot alter admission.
    }
};
#define NG_READ_TEST(stage,expression) (nativeGroupReadStage(stage),(expression))
#define NG_READ_NULL() nativeGroupReadRejected()
#define NG_READ_FAIL() (nativeGroupReadRejected(),false)
#define NG_READ_SOURCE(source) nativeGroupReadSource(source)
#define NG_READ_HAND(words,member) nativeGroupReadHand(words,member)
#define NG_READ_ROOMS(room,saved) nativeGroupReadRooms(room,saved)
#else
#define NG_READ_TEST(stage,expression) (expression)
#define NG_READ_NULL() static_cast<GameData*>(0)
#define NG_READ_FAIL() false
#define NG_READ_SOURCE(source) ((void)0)
#define NG_READ_HAND(words,member) ((void)0)
#define NG_READ_ROOMS(room,saved) ((void)0)
#endif
bool readNativeGroupRoom(RootObjectBase* group,unsigned int room[5]) {
    memset(room,0,20);
    __try {
        // The registered type-83 factory result is RTTI-proven BuildingItemGroup,
        // a RootObject subtype. Never cast an arbitrary Item::itemGroup pointer.
        unsigned int current[5]={0};
        if (NG_READ_TEST("room.group_missing",!group) ||
            NG_READ_TEST("room.group_type",group->getDataType()!=ITEM_PLACEMENT_GROUP) ||
            NG_READ_TEST("room.group_hand_read",!readNativeGroupHand(group,current)) ||
            NG_READ_TEST("room.group_hand_type",current[0]!=(unsigned int)ITEM_PLACEMENT_GROUP) ||
            NG_READ_TEST("room.group_hand_resolution",!nativeGroupHandResolves(current,group))) return NG_READ_FAIL();
        RootObject* root=static_cast<RootObject*>(group);
        const hand& inside=root->isInsideBuilding;
        const hand& indoors=NG_READ_TEST("room.isIndoors",root->isIndoors());
        if (NG_READ_TEST("room.nullness_disagreement",inside.isNull()!=indoors.isNull())) return NG_READ_FAIL();
        if (inside.isNull()) return true;
        const unsigned int a[5]={(unsigned int)inside.type,inside.container,inside.containerSerial,inside.index,inside.serial};
        const unsigned int b[5]={(unsigned int)indoors.type,indoors.container,indoors.containerSerial,indoors.index,indoors.serial};
        RootObject* home=resolveObjectByHand(a);unsigned int checked[5]={0};
        if (NG_READ_TEST("room.handle_disagreement",memcmp(a,b,20)) ||
            NG_READ_TEST("room.home_hand_type",a[0]!=(unsigned int)BUILDING) ||
            NG_READ_TEST("room.home_missing",!home) ||
            NG_READ_TEST("room.home_type",home->getDataType()!=BUILDING) ||
            NG_READ_TEST("room.home_hand_read",!readObjectHand(home,checked)) ||
            NG_READ_TEST("room.home_hand_changed",memcmp(checked,a,20))) return NG_READ_FAIL();
        memcpy(room,a,20);return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
#ifdef KENSHICOOP_HARNESS
        if (nativeGroupReadTrace) nativeGroupReadTrace->exception=GetExceptionCode();
#endif
        memset(room,0,20);return NG_READ_FAIL();
    }
}
bool nativePlayerOwnedGroup(GameWorld* world,RootObjectBase* group,
        const NativeEnvironmentGroupSource& source,bool* complete=0) {
    if (complete) *complete=false;
    __try {
        unsigned int restored[5]={0};
        if (!world || !readNativeGroupRoom(group,restored) ||
            world->getIsInKillList(static_cast<RootObject*>(group))) return true;
        bool owned=group->owner && group->owner->isPlayer;
        const unsigned int* homes[2]={source.homeHand,restored};
        for (unsigned int i=0;i<2;++i) {
            const unsigned int* homeHand=homes[i];
            if (!homeHand[3] && !homeHand[4]) continue;
            RootObject* home=resolveObjectByHand(homeHand);unsigned int current[5]={0};
            if (!home || homeHand[0]!=(unsigned int)BUILDING || home->getDataType()!=BUILDING ||
                !readObjectHand(home,current) || memcmp(current,homeHand,20) ||
                world->getIsInKillList(home)) return true;
            if ((home->owner && home->owner->isPlayer) || static_cast<Building*>(home)->isThePlayer()) owned=true;
        }
        if (complete) *complete=true;
        return owned;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return true; } // Unreadable never permits mutation.
}
bool readNativeItemGroup(Item* item,const void** out) {
    *out=0;
    __try { *out=item->itemGroup;return true; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool nativeGroupSavedMembership(GameWorld* world,RootObjectBase* group,
        const NativeEnvironmentGroupSaveWitness& saved,
        NativeEnvironmentGroupChildState* child,bool* present,
        const GroundItemRow* censusRows=0,unsigned int censusCount=0) {
    // ZoneMapContent::items is a coverage registry, not the group's member list.
    // Only the exact live Item seen by this lexical native save proves membership.
    *present=false;memset(child,0,sizeof(*child));
    if (NG_READ_TEST("membership.save_witness_incomplete",!saved.complete) ||
        NG_READ_TEST("membership.multiple_saved_children",saved.memberCount>1)) return false;
    if (saved.memberCount) {
        NG_READ_HAND(saved.hand,true);
        RootObject* object=NG_READ_TEST("membership.resolve_saved_hand",resolveObjectByHand(saved.hand));
        if (NG_READ_TEST("membership.saved_leaf_missing",!saved.leaf) ||
            NG_READ_TEST("membership.saved_object_missing",!object) ||
            NG_READ_TEST("membership.saved_object_changed",object!=saved.item) ||
            NG_READ_TEST("membership.saved_object_not_item",!object->typeIsAnItem()) ||
            NG_READ_TEST("membership.saved_child_type",object->getDataType()!=ITEM) ||
            NG_READ_TEST("membership.saved_child_excluded",environmentItemExcluded(saved.hand))) return false;
        Item* item=static_cast<Item*>(object);
        const void* memberGroup=0;
        if (NG_READ_TEST("membership.saved_group_unreadable",!readNativeItemGroup(item,&memberGroup)) ||
            NG_READ_TEST("membership.saved_group_changed",memberGroup!=static_cast<const void*>(group)) ||
            NG_READ_TEST("membership.saved_child_inventory",item->isInInventory) ||
            NG_READ_TEST("membership.saved_child_equipped",item->isEquipped) ||
            NG_READ_TEST("membership.saved_before_hand_changed",memcmp(saved.before.hand,saved.hand,20)) ||
            NG_READ_TEST("membership.saved_after_hand_changed",memcmp(saved.after.hand,saved.hand,20)) ||
            NG_READ_TEST("membership.saved_state_changed",!sameGroupChild(saved.before,saved.after)) ||
            NG_READ_TEST("membership.saved_child_state",!readEnvironmentGroupChildState(item,child)) ||
            NG_READ_TEST("membership.saved_child_hand_changed",memcmp(child->hand,saved.hand,20)) ||
            NG_READ_TEST("membership.saved_child_state_changed",!sameGroupChild(*child,saved.after))) return false;
    } else if (NG_READ_TEST("membership.empty_witness_item",saved.item!=0) ||
        NG_READ_TEST("membership.empty_witness_leaf",saved.leaf!=0)) return false;
    // A supplied census is valid only during one read-only full capture.
    // Retain its completeness/contradiction fences, never treat omission as absence.
    static GroundItemRow rows[coop::ENVIRONMENT_ITEMS_MAX];
    GroundItemCensusStatus census={};
    const unsigned int n=censusRows ? censusCount :
        NG_READ_TEST("membership.capture_census",
            captureLoadedEnvironmentItemCandidates(world,rows,coop::ENVIRONMENT_ITEMS_MAX,&census));
    if (NG_READ_TEST("membership.census_capacity",n>=coop::ENVIRONMENT_ITEMS_MAX) ||
        (!censusRows && (NG_READ_TEST("membership.census_incomplete",!census.complete) ||
            NG_READ_TEST("membership.census_overflow",census.overflow) ||
            NG_READ_TEST("membership.census_unresolved",census.unresolved) ||
            NG_READ_TEST("membership.census_fault",census.fault) ||
            NG_READ_TEST("membership.census_unavailable",census.unavailable)))) return false;
    const GroundItemRow* observed=censusRows?censusRows:rows;
    unsigned int count=0;
    for (unsigned int i=0;i<n;++i) {
        NG_READ_HAND(observed[i].hand,false);
        RootObject* object=NG_READ_TEST("membership.resolve_census_hand",resolveObjectByHand(observed[i].hand));
        if (NG_READ_TEST("membership.census_object_missing",!object) ||
            NG_READ_TEST("membership.census_object_not_item",!object->typeIsAnItem())) return false;
        Item* item=static_cast<Item*>(object);
        const void* memberGroup=0;
        if (NG_READ_TEST("membership.item_group_unreadable",!readNativeItemGroup(item,&memberGroup))) return false;
        if (memberGroup!=static_cast<const void*>(group)) continue;
        NG_READ_HAND(observed[i].hand,true);
        if (NG_READ_TEST("membership.multiple_census_children",++count>1) ||
            NG_READ_TEST("membership.census_child_not_serialised",saved.memberCount!=1) ||
            NG_READ_TEST("membership.census_child_changed",memcmp(observed[i].hand,saved.hand,20))) return false;
    }
    *present=saved.memberCount==1;
    return true;
}
// Validate every owned serialized reference against the genuine world template
// registry. No template/reference cached by a loaded Item may point into a capsule.
bool nativeCapsuleReferences(GameWorld* world,NativeGroupCapsule& capsule) {
    const auto& all=capsule.source._getAllData();
    if (NG_READ_TEST("references.no_records",all.empty()) ||
        NG_READ_TEST("references.record_cap",all.size()>128)) return false;
    for (auto it=all.begin();it!=all.end();++it) {
        GameData* data=it->second;
        if (NG_READ_TEST("references.record_missing",!data) ||
            NG_READ_TEST("references.record_not_owned",data->getSourceContainer()!=&capsule.source) ||
            NG_READ_TEST("references.global_id_collision",recordBySid(world,data->stringID.c_str())) ||
            NG_READ_TEST("references.instance_cap",data->instances.size()>1) ||
            NG_READ_TEST("references.list_count_cap",data->objectReferences.size()>64)) {
            coop::logLine("[environment-native] GROUP-CAPSULE failed=owned_record_or_global_id_collision ack=0");return false;
        }
        for (auto instance=data->instances.begin();instance!=data->instances.end();++instance) {
            if (NG_READ_TEST("references.instance_state_cap",instance->second.stateIDs.size()>16)) return false;
            GameData* referenced=capsule.source.getData(instance->second.refID);
            // Saved leaves belong to this capsule; immutable templates remain
            // exclusively in the world's normal data container.
            if (!referenced) referenced=recordBySid(world,instance->second.refID.c_str());
            if (NG_READ_TEST("references.instance_ref_missing",!referenced) ||
                (NG_READ_TEST("references.instance_ref_not_owned",referenced->getSourceContainer()!=&capsule.source) &&
                NG_READ_TEST("references.instance_ref_not_global",recordBySid(world,referenced->stringID.c_str())!=referenced))) {
                char line[256];_snprintf(line,sizeof(line),
                    "[environment-native] GROUP-CAPSULE failed=instance_reference local=%d global=%d ref='%s' ack=0",
                    referenced?1:0,recordBySid(world,instance->second.refID.c_str())?1:0,instance->second.refID.c_str());
                logLine(line);return false;
            }
            for (unsigned int i=0;i<instance->second.stateIDs.size();++i) {
                GameData* state=capsule.source.getData(instance->second.stateIDs[i]);
                if (NG_READ_TEST("references.instance_state_missing",!state) ||
                    NG_READ_TEST("references.instance_state_not_owned",state->getSourceContainer()!=&capsule.source)) return false;
            }
        }
        for (auto list=data->objectReferences.begin();list!=data->objectReferences.end();++list) {
            if (NG_READ_TEST("references.list_entry_cap",list->second.size()>64)) return false;
            for (size_t i=0;i<list->second.size();++i) {
                GameDataReference& reference=list->second[i];
                GameData* resolved=NG_READ_TEST("references.resolve_global",reference.getPtr(&world->gamedata));
                if (NG_READ_TEST("references.global_missing",!resolved) ||
                    NG_READ_TEST("references.global_sid_mismatch",resolved->stringID!=reference.sid) ||
                    NG_READ_TEST("references.global_pointer_mismatch",recordBySid(world,reference.sid.c_str())!=resolved)) {
                    coop::logLine("[environment-native] GROUP-CAPSULE failed=reference_resolution ack=0");
                    return false;
                }
            }
        }
    }
    return true;
}
GameData* nativeCapsuleGroup(NativeGroupCapsule& capsule) {
    if (NG_READ_TEST("capsule.save_missing",!capsule.save.get()) ||
        NG_READ_TEST("capsule.data_source_not_owned",capsule.save->dataSource!=&capsule.source)) return NG_READ_NULL();
    GameData* state=NG_READ_TEST("capsule.find_group_state",findNativeGroupState(capsule.save.get()));
    return NG_READ_TEST("capsule.group_state_missing",state) &&
        NG_READ_TEST("capsule.group_state_type",state->type==ITEM_PLACEMENT_GROUP) &&
        NG_READ_TEST("capsule.group_state_not_owned",state->getSourceContainer()==&capsule.source) ? state : NG_READ_NULL();
}
bool nativeCapsuleClockAndPose(NativeGroupCapsule& capsule,NativeEnvironmentGroupRead* out) {
    GameData* state=nativeCapsuleGroup(capsule);
    if (NG_READ_TEST("clock.group_state_missing",!state) ||
        NG_READ_TEST("clock.instance_missing",!capsule.save->instance)) return false;
    const auto deadline=state->fdata.find("respawn time");
    if (NG_READ_TEST("clock.deadline_missing",deadline==state->fdata.end()) ||
        NG_READ_TEST("clock.deadline_nonfinite",!_finite(deadline->second))) return false;
    const Ogre::Vector3& p=capsule.save->instance->pos;
    const Ogre::Quaternion& q=capsule.save->instance->rot;
    if (NG_READ_TEST("pose.x_nonfinite",!_finite(p.x)) ||
        NG_READ_TEST("pose.y_nonfinite",!_finite(p.y)) ||
        NG_READ_TEST("pose.z_nonfinite",!_finite(p.z)) ||
        NG_READ_TEST("pose.rotation_w_nonfinite",!_finite(q.w)) ||
        NG_READ_TEST("pose.rotation_x_nonfinite",!_finite(q.x)) ||
        NG_READ_TEST("pose.rotation_y_nonfinite",!_finite(q.y)) ||
        NG_READ_TEST("pose.rotation_z_nonfinite",!_finite(q.z))) return false;
    if (out) {
        out->x=p.x;out->y=p.y;out->z=p.z;
        out->rotationW=q.w;out->rotationX=q.x;out->rotationY=q.y;out->rotationZ=q.z;
        out->respawnTime=deadline->second;
    }
    return true;
}
bool setNativeCapsuleDeadline(NativeGroupCapsule& capsule,float deadline) {
    if (!_finite(deadline)) return false;
    GameData* state=nativeCapsuleGroup(capsule);
    if (!state) return false;
    const auto it=state->fdata.find("respawn time");
    if (it==state->fdata.end() || !_finite(it->second)) return false;
    it->second=deadline;
    return true;
}
GameData* nativeCapsuleChild(NativeGroupCapsule& capsule) {
    GameData* state=nativeCapsuleGroup(capsule);
    if (NG_READ_TEST("child.group_state_missing",!state) ||
        NG_READ_TEST("child.instance_count",state->instances.size()!=1)) return NG_READ_NULL();
    GameData* raw=NG_READ_TEST("child.resolve_leaf",capsule.source.getData(state->instances.begin()->second.refID));
    return NG_READ_TEST("child.leaf_missing",raw) &&
        NG_READ_TEST("child.leaf_type",raw->type==ITEM) &&
        NG_READ_TEST("child.leaf_not_owned",raw->getSourceContainer()==&capsule.source) ? raw : NG_READ_NULL();
}
void logNativeGroupClock(const char* phase,GameWorld* world,NativeGroupCapsule& capsule) {
#ifdef KENSHICOOP_HARNESS
    static unsigned int generation=0,samples=0;
    const unsigned int current=groundItemIdentityGeneration();
    if (generation!=current) { generation=current;samples=0; }
    if (samples>=64) return;
    ++samples;
    GameData* state=nativeCapsuleGroup(capsule);
    if (!state) return;
    const auto respawn=state->fdata.find("respawn time");
    double hours=-1;float hourLength=-1;
    const bool clock=readGameClock(world,&hours,&hourLength);
    const int editor=world && world->player ? (world->player->levelEditor?1:0) : -1;
    char line[384];_snprintf(line,sizeof(line),
        "[environment-native] GROUP-CLOCK phase=%s child=%d field=%d respawn=%.9g clock=%d hours=%.9g hourLength=%.9g editor=%d source='%.127s' ack=0",
        phase,capsule.hasChild?1:0,respawn!=state->fdata.end()?1:0,
        respawn!=state->fdata.end()?respawn->second:0.0f,clock?1:0,hours,hourLength,editor,
        capsule.save->instanceID.c_str());
    line[sizeof(line)-1]=0;logLine(line);
#else
    (void)phase;(void)world;(void)capsule;
#endif
}
bool nativeCapsuleEnvelopeOwned(NativeGroupCapsule& capsule,const NativeEnvironmentGroupSource& source) {
    if (NG_READ_TEST("envelope.source_identity_invalid",!nativeGroupSourceIdentityValid(source)) ||
        NG_READ_TEST("envelope.placement_invalid",!environment::groupPlacementValid(capsule.placement)) ||
        NG_READ_TEST("envelope.placement_mismatch",environment::compareGroupPlacement(capsule.placement,source.placement)) ||
        NG_READ_TEST("envelope.instance_missing",!capsule.save->instance) ||
        NG_READ_TEST("envelope.instance_id_empty",capsule.save->instanceID.empty()) ||
        NG_READ_TEST("envelope.state_cap",capsule.save->states.size()>16)) return false;
    for (auto state=capsule.save->states.begin();state!=capsule.save->states.end();++state)
        if (NG_READ_TEST("envelope.state_missing",!state->second) ||
            NG_READ_TEST("envelope.state_not_owned",state->second->getSourceContainer()!=&capsule.source) ||
            NG_READ_TEST("envelope.state_pointer_mismatch",capsule.source.getData(state->second->stringID)!=state->second)) return false;
    const auto& all=capsule.source._getAllData();
    for (auto it=all.begin();it!=all.end();++it) {
        GameData* data=it->second;
        if (!data || data->type!=INSTANCE_COLLECTION || data->instances.size()!=1) continue;
        const auto instance=data->instances.begin();
        if (&instance->second==capsule.save->instance)
            return NG_READ_TEST("envelope.instance_id_mismatch",instance->first==capsule.save->instanceID) &&
                NG_READ_TEST("envelope.instance_ref_mismatch",instance->second.refID==source.groupSID);
    }
    return NG_READ_TEST("envelope.instance_not_in_owned_collection",false);
}
#ifdef KENSHICOOP_HARNESS
void nativeCapsuleTraceText(char out[257],const std::string& text) {
    static const char hex[]="0123456789abcdef";
    const size_t n=text.size()<128?text.size():128;
    for (size_t i=0;i<n;++i) {
        const unsigned char c=(unsigned char)text[i];
        out[i*2]=hex[c>>4];out[i*2+1]=hex[c&15];
    }
    out[n*2]=0;
}
#endif
bool validateNativeCapsule(GameWorld* world,const NativeEnvironmentGroupSource& source,
        NativeGroupCapsule& capsule,bool present) {
    capsule.source.clearAllReferencePtrs(); // Re-resolve copied native leaves, never trust borrowed caches.
    GameData* group=nativeCapsuleGroup(capsule);
    if (NG_READ_TEST("validate.group_state_missing",!group) ||
        NG_READ_TEST("validate.serialized_membership_count",group->instances.size()!=(present?1u:0u)) ||
        NG_READ_TEST("validate.source_name_mismatch",capsule.source.name!=source.sourceName) ||
        NG_READ_TEST("validate.base_missing",!capsule.save->baseData) ||
        NG_READ_TEST("validate.base_mismatch",capsule.save->baseData!=recordBySid(world,source.groupSID))) {
#ifdef KENSHICOOP_HARNESS
        static volatile LONG observationCount=0; // Process cap: no reset on reconnect or identity changes.
        const LONG ticket=InterlockedCompareExchange(&observationCount,0,0);
        if (group && !present && group->instances.size()==1 && ticket<8 &&
            InterlockedCompareExchange(&observationCount,ticket+1,ticket)==ticket) {
            const unsigned int observation=(unsigned int)ticket+1;
            const auto instance=group->instances.begin();
            GameData* base=recordBySid(world,source.groupSID);
            GameData* leaf=capsule.source.getData(instance->second.refID);
            char detail[1024];_snprintf(detail,sizeof(detail),
                "[environment-native] GROUP-CAPSULE-DIAG savedKey='%.127s' savedRef='%.127s' stateIDs=%u leafOwned=%d baseInstances=%u savedInstanceMatches=%d ack=0",
                instance->first.c_str(),instance->second.refID.c_str(),
                (unsigned)instance->second.stateIDs.size(),
                leaf && leaf->getSourceContainer()==&capsule.source?1:0,
                base?(unsigned)base->instances.size():0,
                capsule.save->instance==&instance->second?1:0);
            detail[sizeof(detail)-1]=0;logLine(detail);
            _snprintf(detail,sizeof(detail),
                "[environment-native] GROUP-CAPSULE-SOURCE event=%u observeOnly=1 gen=%u groupHand=%u.%u.%u.%u.%u homeHand=%u.%u.%u.%u.%u firstTime=%d groupSID='%.127s' source='%.127s' instance='%.127s' ack=0",
                observation,source.identityGeneration,
                source.groupHand[0],source.groupHand[1],source.groupHand[2],source.groupHand[3],source.groupHand[4],
                source.homeHand[0],source.homeHand[1],source.homeHand[2],source.homeHand[3],source.homeHand[4],
                source.firstTime?1:0,source.groupSID,source.sourceName,source.instanceID);
            detail[sizeof(detail)-1]=0;logLine(detail);
            char keyHex[257],valueHex[257],typed[1024];
            nativeCapsuleTraceText(keyHex,capsule.source.name);
            _snprintf(typed,sizeof(typed),
                "[environment-native] GROUP-CAPSULE-CONTAINER event=%u nameHex=%s nameLen=%I64u savedFirstTime=%d eventCap=8 rowCap=16 textByteCap=128 ack=0",
                observation,keyHex,(unsigned long long)capsule.source.name.size(),capsule.save->firstTime?1:0);
            typed[sizeof(typed)-1]=0;logLine(typed);
            nativeCapsuleTraceText(keyHex,group->stringID);
            nativeCapsuleTraceText(valueHex,capsule.save->instanceID);
            _snprintf(typed,sizeof(typed),
                "[environment-native] GROUP-CAPSULE-OUTER event=%u stateSIDhex=%s stateSIDlen=%I64u savedInstanceHex=%s savedInstanceLen=%I64u groupOwned=%d dataSourceOwned=%d leafInstanceCreated=%d leafInstanceModified=%d itemHandProof=unavailable ack=0",
                observation,keyHex,(unsigned long long)group->stringID.size(),
                valueHex,(unsigned long long)capsule.save->instanceID.size(),
                group->sourceContainer==&capsule.source?1:0,capsule.save->dataSource==&capsule.source?1:0,
                (int)instance->second.created,(int)instance->second.modified);
            typed[sizeof(typed)-1]=0;logLine(typed);
            if (leaf && leaf->sourceContainer==&capsule.source) {
                nativeCapsuleTraceText(keyHex,leaf->stringID);
                nativeCapsuleTraceText(valueHex,instance->second.refID);
                _snprintf(typed,sizeof(typed),
                    "[environment-native] GROUP-CAPSULE-LEAF event=%u sidHex=%s sidLen=%I64u refHex=%s refLen=%I64u type=%d refMatchesSID=%d sdata=%u idata=%u fdata=%u bdata=%u instances=%u refLists=%u rowCap=16 textByteCap=128 itemHandProof=unavailable ack=0",
                    observation,keyHex,(unsigned long long)leaf->stringID.size(),
                    valueHex,(unsigned long long)instance->second.refID.size(),(int)leaf->type,
                    instance->second.refID==leaf->stringID?1:0,(unsigned)leaf->sdata.size(),
                    (unsigned)leaf->idata.size(),(unsigned)leaf->fdata.size(),(unsigned)leaf->bdata.size(),
                    (unsigned)leaf->instances.size(),(unsigned)leaf->objectReferences.size());
                typed[sizeof(typed)-1]=0;logLine(typed);
                unsigned int rows=0;
                for (auto field=leaf->sdata.begin();field!=leaf->sdata.end() && rows<16;++field) {
                    nativeCapsuleTraceText(keyHex,field->first);nativeCapsuleTraceText(valueHex,field->second);
                    _snprintf(typed,sizeof(typed),
                        "[environment-native] GROUP-CAPSULE-FIELD event=%u map=sdata row=%u keyHex=%s keyLen=%I64u valueHex=%s valueLen=%I64u baseRecipe=%d ack=0",
                        observation,++rows,keyHex,(unsigned long long)field->first.size(),
                        valueHex,(unsigned long long)field->second.size(),field->first=="base data sid"?1:0);
                    typed[sizeof(typed)-1]=0;logLine(typed);
                }
                rows=0;
                for (auto field=leaf->idata.begin();field!=leaf->idata.end() && rows<16;++field) {
                    nativeCapsuleTraceText(keyHex,field->first);
                    _snprintf(typed,sizeof(typed),
                        "[environment-native] GROUP-CAPSULE-FIELD event=%u map=idata row=%u keyHex=%s keyLen=%I64u value=%d bits=%08x ack=0",
                        observation,++rows,keyHex,(unsigned long long)field->first.size(),
                        field->second,(unsigned int)field->second);
                    typed[sizeof(typed)-1]=0;logLine(typed);
                }
                rows=0;
                for (auto field=leaf->fdata.begin();field!=leaf->fdata.end() && rows<16;++field) {
                    nativeCapsuleTraceText(keyHex,field->first);
                    _snprintf(typed,sizeof(typed),
                        "[environment-native] GROUP-CAPSULE-FIELD event=%u map=fdata row=%u keyHex=%s keyLen=%I64u value=%.9g finite=%d ack=0",
                        observation,++rows,keyHex,(unsigned long long)field->first.size(),field->second,
                        _finite(field->second)?1:0);
                    typed[sizeof(typed)-1]=0;logLine(typed);
                }
                rows=0;
                for (auto field=leaf->bdata.begin();field!=leaf->bdata.end() && rows<16;++field) {
                    nativeCapsuleTraceText(keyHex,field->first);
                    _snprintf(typed,sizeof(typed),
                        "[environment-native] GROUP-CAPSULE-FIELD event=%u map=bdata row=%u keyHex=%s keyLen=%I64u value=%d ack=0",
                        observation,++rows,keyHex,(unsigned long long)field->first.size(),field->second?1:0);
                    typed[sizeof(typed)-1]=0;logLine(typed);
                }
            }
        }
#endif
        char line[256];_snprintf(line,sizeof(line),
            "[environment-native] GROUP-CAPSULE failed=state_envelope group=%d instances=%u present=%d sourceMatches=%d baseMatches=%d ack=0",
            group?1:0,group?(unsigned)group->instances.size():0,present?1:0,
            capsule.source.name==source.sourceName?1:0,capsule.save->baseData==recordBySid(world,source.groupSID)?1:0);
        logLine(line);return false;
    }
    if (!nativeCapsuleReferences(world,capsule) || !nativeCapsuleClockAndPose(capsule,0)) return false;
    if (!nativeCapsuleEnvelopeOwned(capsule,source)) {
        coop::logLine("[environment-native] GROUP-CAPSULE failed=owned_envelope ack=0");return false;
    }
    if (!present) return true; // Empty groups still require a real native type83 state.
    GameData* raw=nativeCapsuleChild(capsule);
    if (NG_READ_TEST("validate.child_leaf_missing",!raw) ||
        NG_READ_TEST("validate.child_not_present",!capsule.hasChild) ||
        NG_READ_TEST("validate.child_type",capsule.child.state.item.itemType!=(unsigned int)ITEM)) {
        const auto& child=group->instances.begin()->second;
        char line[384];_snprintf(line,sizeof(line),
            "[environment-native] GROUP-CAPSULE failed=child_state raw=%d present=%d type=%u ref='%.127s' states=%u ack=0",
            raw?1:0,capsule.hasChild?1:0,capsule.child.state.item.itemType,child.refID.c_str(),child.stateIDs.size());
        line[sizeof(line)-1]=0;logLine(line);
        for (unsigned i=0;i<child.stateIDs.size();++i) {
            GameData* state=capsule.source.getData(child.stateIDs[i]);
            _snprintf(line,sizeof(line),"[environment-native] GROUP-CAPSULE childState='%.127s' type=%d owned=%d ack=0",
                child.stateIDs[i].c_str(),state?(int)state->type:-1,state && state->getSourceContainer()==&capsule.source?1:0);
            line[sizeof(line)-1]=0;logLine(line);
        }
        return false;
    }
    GameData* recipe=recordBySid(world,capsule.child.state.item.stringID);
    if (NG_READ_TEST("validate.recipe_missing",!recipe) ||
        NG_READ_TEST("validate.recipe_type",recipe->type!=ITEM)) return false;
    // Native Item::_serialise stores the template SID as a scalar string,
    // not an objectReferences entry. The generated leaf SID identifies state.
    const auto savedRecipe=raw->sdata.find("base data sid");
    const bool foundRecipe=NG_READ_TEST("validate.saved_recipe_missing",savedRecipe!=raw->sdata.end()) &&
        NG_READ_TEST("validate.saved_recipe_sid_mismatch",savedRecipe->second==recipe->stringID) &&
        NG_READ_TEST("validate.saved_recipe_pointer_mismatch",recordBySid(world,savedRecipe->second.c_str())==recipe);
    if (!foundRecipe) {
        char line[256];_snprintf(line,sizeof(line),
            "[environment-native] GROUP-CAPSULE failed=child_recipe field=%d rawType=%d refLists=%u ack=0",
            savedRecipe!=raw->sdata.end()?1:0,(int)raw->type,(unsigned)raw->objectReferences.size());
        line[sizeof(line)-1]=0;logLine(line);
    }
    return foundRecipe;
}
#ifdef KENSHICOOP_HARNESS
void observeMissingNativeGroupMember(GameWorld* world,const NativeEnvironmentGroupSource& source,
        RootObjectBase* group,NativeGroupCapsule& capsule) {
    // Bound work per exact source, not one hardcoded save instance. An unknown
    // first census gets one further observation; exhausted coverage is explicit.
    static NativeEnvironmentGroupSource seen[32];
    static unsigned int attempts[32]={0},sources=0;
    static bool saturated=false;
    unsigned int slot=0;
    while (slot<sources && !sameNativeSource(seen[slot],source)) ++slot;
    if (slot==sources) {
        if (sources==32) {
            if (!saturated) {
                saturated=true;
                logLine("[environment-native] GROUP-GLOBAL-MEMBER observeOnly=1 suppressed=source_capacity sourceCap=32 coverage=unknown admission=unchanged ack=0");
            }
            return;
        }
        seen[sources++]=source;
    }
    if (attempts[slot]>=2) return;
    ++attempts[slot];
    static GroundItemRow rows[coop::ENVIRONMENT_ITEMS_MAX];
    GlobalWorldItemCensusStatus status={};
    const unsigned n=captureGlobalEnvironmentItemCandidates(world,rows,coop::ENVIRONMENT_ITEMS_MAX,&status,group);
    const bool absent=status.complete && status.exactClosure && !status.unavailable && !status.sentinelSlots &&
        !status.groupMatches && !status.closingGroupMatches;
    const char* verdict=status.groupMatches?"positive-exact-backref":absent?"absent-live-backref":"unknown";
    GameData* state=capsule.save.get()?findNativeGroupState(capsule.save.get()):0;
    const char *savedKey="",*savedRef="",*savedRecipe="";
    bool recipePresent=false;
    if (state && state->instances.size()==1) {
        const auto instance=state->instances.begin();
        savedKey=instance->first.c_str();savedRef=instance->second.refID.c_str();
        GameData* leaf=capsule.source.getData(instance->second.refID);
        if (leaf && leaf->getSourceContainer()==&capsule.source) {
            const auto recipe=leaf->sdata.find("base data sid");
            if (recipe!=leaf->sdata.end()) { recipePresent=true;savedRecipe=recipe->second.c_str(); }
        }
    }
    char line[1536];_snprintf(line,sizeof(line)-1,
        "[environment-native] GROUP-GLOBAL-MEMBER observeOnly=1 source='%.127s' instance='%.127s' group=%p matches=%u closingMatches=%u verdict=%s attempt=%u attemptCap=2 sourceCap=32 memberRows=%u memberCap=8 globalRows=%u items=%u inventory=%u equipped=%u nonphysical=%u physical=%u sentinel=%u exactClosure=%d complete=%d reason=%s savedKey='%.127s' savedRef='%.127s' recipePresent=%d savedRecipe='%.127s' serializedItemHandProof=unavailable admission=unchanged ack=0",
        source.sourceName,source.instanceID,group,status.groupMatches,status.closingGroupMatches,verdict,
        attempts[slot],status.groupMemberRows,n,status.itemSlots,status.inventoryItems,status.equippedItems,
        status.nonphysicalItems,status.physicalWorldItems,status.sentinelSlots,status.exactClosure?1:0,
        status.complete?1:0,status.reason?status.reason:"unknown",savedKey,savedRef,recipePresent?1:0,savedRecipe);
    line[sizeof(line)-1]=0;logLine(line);
    for (unsigned i=0;i<status.groupMemberRows;++i) {
        const GlobalWorldItemGroupMember& member=status.groupMembers[i];
        const unsigned int* h=member.hand;
        _snprintf(line,sizeof(line)-1,
            "[environment-native] GROUP-GLOBAL-MEMBER-ITEM observeOnly=1 source='%.127s' instance='%.127s' row=%u hand=%u,%u,%u,%u,%u sid='%.127s' exactBackref=1 inventory=%d equipped=%d physical=%d creatingPhysical=%d shouldPhysical=%d savedRecipeMatches=%d recipeIsNotHandIdentity=1 admission=unchanged ack=0",
            source.sourceName,source.instanceID,i,h[0],h[1],h[2],h[3],h[4],member.sid,
            member.inventory?1:0,member.equipped?1:0,member.physical?1:0,member.creatingPhysical?1:0,
            member.shouldPhysical?1:0,recipePresent && !strcmp(savedRecipe,member.sid)?1:0);
        line[sizeof(line)-1]=0;logLine(line);
    }
}
#endif
bool captureNativeCapsule(GameWorld* world,const NativeEnvironmentGroupSource& source,
        RootObjectBase* group,NativeGroupCapsule& capsule,
        const GroundItemRow* censusRows=0,unsigned int censusCount=0) {
    if (NG_READ_TEST("capsule.world_missing",!world) ||
        NG_READ_TEST("capsule.group_missing",!group) ||
        NG_READ_TEST("capsule.source_changed_before_serialisation",observedNativeGroup(source,0)!=group)) return false;
    capsule.placement=source.placement;
    NG_READ_TEST("capsule.set_source_name",capsule.source.setName(source.sourceName));
    GameData* collection=NG_READ_TEST("capsule.create_collection",
        capsule.source.createNewData(INSTANCE_COLLECTION,"0-buildinglist",""));
    GameSaveState* saved=0;
    NativeEnvironmentGroupSaveWitness witness={};
    if (NG_READ_TEST("capsule.collection_missing",!collection) ||
        NG_READ_TEST("capsule.native_serialisation",!serialiseNativeEnvironmentGroup(group,&capsule.source,collection,&saved,&witness))) {
        coop::logLine("[environment-native] GROUP-CAPSULE failed=guarded_native_serialisation ack=0");return false;
    }
    capsule.save.reset(saved);
    NativeEnvironmentGroupChildState after;bool present=false;
    if (NG_READ_TEST("capsule.source_changed_after_serialisation",observedNativeGroup(source,0)!=group)) {
        logLine("[environment-native] GROUP-CAPSULE failed=source_changed_during_serialise ack=0");return false;
    }
    if (!nativeGroupSavedMembership(world,group,witness,&capsule.child,&capsule.hasChild,censusRows,censusCount)) {
        logLine("[environment-native] GROUP-CAPSULE failed=saved_native_membership ack=0");return false;
    }
    if (!validateNativeCapsule(world,source,capsule,capsule.hasChild)) {
#ifdef KENSHICOOP_HARNESS
        if (!capsule.hasChild) observeMissingNativeGroupMember(world,source,group,capsule);
#endif
        return false;
    }
    if (capsule.hasChild && NG_READ_TEST("capsule.saved_leaf_mismatch",nativeCapsuleChild(capsule)!=witness.leaf)) return false;
    if (!nativeGroupSavedMembership(world,group,witness,&after,&present,censusRows,censusCount) ||
        NG_READ_TEST("capsule.presence_changed_after_serialisation",present!=capsule.hasChild)) {
        logLine("[environment-native] GROUP-CAPSULE failed=membership_changed_during_serialise ack=0");return false;
    }
    if (present && (NG_READ_TEST("capsule.child_hand_changed_after_serialisation",memcmp(after.hand,capsule.child.hand,20)) ||
        NG_READ_TEST("capsule.child_state_changed_after_serialisation",!sameGroupChild(after,capsule.child)))) {
        char line[256];_snprintf(line,sizeof(line),
            "[environment-native] GROUP-CAPSULE failed=child_changed_during_serialise beforeFlags=%u afterFlags=%u beforeQty=%u afterQty=%u ack=0",
            (unsigned)capsule.child.state.flags,(unsigned)after.state.flags,
            capsule.child.state.item.quantity,after.state.item.quantity);
        line[sizeof(line)-1]=0;logLine(line);return false;
    }
    return true;
}
bool nativeGroupMembership(GameWorld* world,const NativeEnvironmentGroupSource& source,
        RootObjectBase* group,NativeEnvironmentGroupChildState* child,bool* present) {
    *present=false;memset(child,0,sizeof(*child));
    // Transaction/retirement checks need fresh positive membership too; no
    // long-lived pointer cache may turn a missing zone row into an empty slot.
    NativeGroupCapsule proof;
    if (!captureNativeCapsule(world,source,group,proof)) return false;
    *child=proof.child;*present=proof.hasChild;
    return true;
}
bool childTemplatesAreGlobal(GameWorld* world,Item* item,const NativeEnvironmentGroupChildState& wanted) {
    return item && item->getDataType()==ITEM &&
        item->getGameData()==recordBySid(world,wanted.state.item.stringID) &&
        (!item->manufacturerData || item->manufacturerData==recordBySid(world,item->manufacturerData->stringID.c_str())) &&
        (!item->materialData || item->materialData==recordBySid(world,item->materialData->stringID.c_str())) &&
        (!item->coloriseData || item->coloriseData==recordBySid(world,item->coloriseData->stringID.c_str()));
}
bool retainedNativeOwnersCurrent(GameWorld* world,const NativeEnvironmentGroupChildState& child) {
    const unsigned int* links[3]={child.parent,child.owner,child.persistent};
    for (unsigned int i=0;i<3;++i) {
        if (nativeGroupLinkAbsent(links[i])) continue;
        RootObject* object=NG_READ_TEST("owners.resolve_link",resolveObjectByHand(links[i]));
        unsigned int current[5]={0};
        if (NG_READ_TEST("owners.link_missing",!object) ||
            NG_READ_TEST("owners.link_hand_unreadable",!readObjectHand(object,current)) ||
            NG_READ_TEST("owners.link_hand_changed",memcmp(current,links[i],20)) ||
            NG_READ_TEST("owners.link_retiring",world->getIsInKillList(object)) ||
            NG_READ_TEST("owners.link_player_owner",object->owner && object->owner->isPlayer)) return NG_READ_FAIL();
        if (object->getDataType()==BUILDING) {
            if (NG_READ_TEST("owners.player_building",static_cast<Building*>(object)->isThePlayer())) return NG_READ_FAIL();
        } else if (object->getDataType()==CHARACTER) {
            if (NG_READ_TEST("owners.player_character",isPlayerSquad(world,static_cast<Character*>(object)))) return NG_READ_FAIL();
        } else { NG_READ_TEST("owners.unsupported_link_type",true);return NG_READ_FAIL(); }
    }
    return true;
}
void logNativeFirstBootstrap(const char* phase,const NativeEnvironmentGroupSource& source,
        const NativeEnvironmentGroupChildState& wanted) {
#ifdef KENSHICOOP_HARNESS
    static volatile LONG observations=0; // Process bound; reconnects do not reset it.
    const LONG ticket=InterlockedCompareExchange(&observations,0,0);
    if (ticket>=32 || InterlockedCompareExchange(&observations,ticket+1,ticket)!=ticket) return;
    char line[1024];_snprintf(line,sizeof(line)-1,
        "[environment-native] GROUP-FIRST-BOOTSTRAP phase=%s event=%ld cap=32 source='%.127s' instance='%.127s' recipe='%.127s' type=%u registration=not_requested activation=not_requested nativeLoad=not_attempted ack=0",
        phase,ticket+1,source.sourceName,source.instanceID,wanted.state.item.stringID,wanted.state.item.itemType);
    line[sizeof(line)-1]=0;logLine(line);
#else
    (void)phase;(void)source;(void)wanted;
#endif
}
// Process lifetime: never reset on reconnect or by an unwinding destructor.
volatile LONG nativeDetachedContractUnresolved=0;
GameData* serialiseDetachedNativeGroupChildImpl(GameWorld* world,
        const NativeEnvironmentGroupSource& source,const NativeEnvironmentGroupChildState& wanted,
        NativeGroupCapsule& desired,bool& uncertain) {
    if (!world || !world->theFactory || !g_createItemFn || !g_handCtorFn ||
        wanted.state.item.itemType!=(unsigned int)ITEM) {
        logNativeFirstBootstrap("factory_unavailable",source,wanted);return 0;
    }
    if (!retainedNativeOwnersCurrent(world,wanted)) {
        logNativeFirstBootstrap("owners_rejected",source,wanted);return 0;
    }
    GameData* recipe=recordBySid(world,wanted.state.item.stringID);
    GameData* manufacturer=recordBySid(world,wanted.state.item.manufacturer);
    GameData* material=recordBySid(world,wanted.state.item.material);
    if (!recipe || recipe->type!=ITEM ||
        (wanted.state.item.manufacturer[0] && !manufacturer) ||
        (wanted.state.item.material[0] && !material) ||
        (manufacturer && manufacturer->type==RESEARCH)) {
        logNativeFirstBootstrap("unsupported_recipe",source,wanted);return 0;
    }
    // Same detached empty-hand contract as registerFabricatedItem, but never
    // call copyItem: only the later native group load may register a live child.
    char buffer[sizeof(hand)+16];memset(buffer,0,sizeof(buffer));
    hand* empty=reinterpret_cast<hand*>(buffer);
    g_handCtorFn(empty,0,0,ITEM,0,0);
    Item* created=g_createItemFn(world->theFactory,recipe,empty,0,0,-1,0);
    if (!created) { logNativeFirstBootstrap("factory_null",source,wanted);return 0; }
    unsigned int h[5]={0};
    if (!readObjectHand(created,h) || h[0]!=(unsigned int)ITEM ||
        h[1] || h[2] || h[3] || h[4] || resolveObjectByHand(h)==created ||
        created->itemGroup || created->isInInventory || created->isEquipped ||
        created->getInventory() || !created->getInventoryWeAreIn().isNull() ||
        created->isPhysical() || created->physicalShouldExist || created->creatingPhysical ||
        created->physical || created->physicalEntity || created->loadingEntity) {
        // An unexpected native live result is not ours to delete.
        uncertain=true; // One uncertain result; never allocate another on retries.
        logNativeFirstBootstrap("factory_not_detached",source,wanted);return 0;
    }
    std::auto_ptr<Item> prototype(created);
    if (!created->typeIsAnItem() || created->getDataType()!=ITEM || created->getClassType()!=ITEM ||
        created->isGear() || created->isWeapon() || created->isArmour() ||
        created->isCrossbow() || created->isLockedArmour()) {
        logNativeFirstBootstrap("unsupported_class",source,wanted);return 0;
    }
    // Ordinary trade goods use these exact global provenance fields, just as
    // fabricateItem does. RESEARCH/gear construction is deliberately unsupported.
    created->manufacturerData=manufacturer;created->materialData=material;
    if (!childTemplatesAreGlobal(world,created,wanted) || gradeLevelOf(created)!=wanted.state.item.level) {
        logNativeFirstBootstrap("prototype_state_rejected",source,wanted);return 0;
    }
    // This helper can turn a native fault into false; a rejection cannot certify
    // that its setters returned normally, even when detached cleanup succeeds.
    uncertain=true;
    if (!applyEnvironmentGroupChildState(created,wanted,false)) {
        logNativeFirstBootstrap("prototype_state_rejected",source,wanted);return 0;
    }
    uncertain=false;
    const hand* links[3]={&created->isInsideBuilding,&created->properOwner,&created->persistant};
    const unsigned int* expected[3]={wanted.parent,wanted.owner,wanted.persistent};
    for (unsigned i=0;i<3;++i) {
        const unsigned int actual[5]={(unsigned int)links[i]->type,links[i]->container,
            links[i]->containerSerial,links[i]->index,links[i]->serial};
        if (!sameNativeGroupLink(actual,expected[i])) {
            logNativeFirstBootstrap("prototype_owner_mismatch",source,wanted);return 0;
        }
    }
    if (created->quantity!=wanted.state.item.quantity || created->quality!=wanted.state.condition ||
        created->chargesLeft!=wanted.state.charges || created->originalFullChargeAmount!=wanted.state.fullCharge ||
        created->floorNum!=wanted.state.floor ||
        created->isPersistant()!=((wanted.state.flags&ENV_PERSISTENT)!=0) ||
        created->isUnique!=((wanted.state.flags&ENV_UNIQUE)!=0) ||
        created->isTradeItem!=((wanted.state.flags&ENV_TRADE)!=0) ||
        created->deathItem!=((wanted.state.flags&ENV_DEATH)!=0)) {
        logNativeFirstBootstrap("prototype_scalar_mismatch",source,wanted);return 0;
    }
    GameData* raw=created->_serialise(&desired.source,ITEM);
    if (!raw || raw->type!=ITEM || raw->getSourceContainer()!=&desired.source) {
        logNativeFirstBootstrap("serialise_rejected",source,wanted);return 0;
    }
    logNativeFirstBootstrap("prototype_serialized",source,wanted);
    return raw;
}
GameData* serialiseDetachedNativeGroupChild(GameWorld* world,
        const NativeEnvironmentGroupSource& source,const NativeEnvironmentGroupChildState& wanted,
        NativeGroupCapsule& desired) {
    if (InterlockedCompareExchange(&nativeDetachedContractUnresolved,1,0)!=0) {
        logNativeFirstBootstrap("detached_contract_blocked",source,wanted);return 0;
    }
    // Arm before every unowned native call/inspection. Escapes from construction,
    // setters, serialization or prototype destruction must leave the latch set.
    bool uncertain=false;
    GameData* raw=serialiseDetachedNativeGroupChildImpl(world,source,wanted,desired,uncertain);
    // The impl's auto_ptr and its native destructor have both returned normally.
    if (!uncertain) InterlockedExchange(&nativeDetachedContractUnresolved,0);
    return raw;
}
bool prepareNativeDesired(GameWorld* world,const NativeEnvironmentGroupSource& source,
        RootObjectBase* group,const NativeEnvironmentGroupChildState* wanted,
        const float* deadline,NativeGroupCapsule& original,NativeGroupCapsule& desired) {
    const bool firstBootstrap=wanted && !original.hasChild;
    if (!NG_READ_TEST("prepare.capture",captureNativeCapsule(world,source,group,desired))) {
        if (firstBootstrap) logNativeFirstBootstrap("capture_rejected",source,*wanted);
        return NG_READ_FAIL();
    }
    GameData* state=nativeCapsuleGroup(desired);
    logNativeGroupClock("prepare",world,desired);
    if (deadline && NG_READ_TEST("prepare.deadline",!setNativeCapsuleDeadline(desired,*deadline))) {
        if (firstBootstrap) logNativeFirstBootstrap("deadline_rejected",source,*wanted);
        return NG_READ_FAIL();
    }
    if (!wanted) {
        state->clearInstances();desired.hasChild=false;
        memset(&desired.child,0,sizeof(desired.child));
        return validateNativeCapsule(world,source,desired,false);
    }
    EnvironmentItemObject scalar=wanted->state;
    if (NG_READ_TEST("prepare.scalar_group_descriptor",scalar.group.present)) {
        if (firstBootstrap) logNativeFirstBootstrap("scalar_group_rejected",source,*wanted);
        return NG_READ_FAIL(); // The local child scalar has no wire group descriptor.
    }
    scalar.id=1;
    memset(&scalar.parent,0,sizeof(scalar.parent));
    memset(&scalar.properOwner,0,sizeof(scalar.properOwner));
    memset(&scalar.persistentOwner,0,sizeof(scalar.persistentOwner));
    if (NG_READ_TEST("prepare.scalar_invalid",!environment::valid(scalar)) ||
        NG_READ_TEST("prepare.scalar_not_item",scalar.item.itemType!=(unsigned int)ITEM)) {
        if (firstBootstrap) logNativeFirstBootstrap("scalar_rejected",source,*wanted);
        return NG_READ_FAIL();
    }
    // A captured member is current local state, not the HOST's desired owner
    // mapping or recipe. Retained capsules certify lifetime/rollback only.
    if (NG_READ_TEST("prepare.source_changed",observedNativeGroup(source,0)!=group) ||
        NG_READ_TEST("prepare.capture_presence_changed",desired.hasChild!=original.hasChild) ||
        (original.hasChild &&
        (NG_READ_TEST("prepare.capture_hand_changed",memcmp(desired.child.hand,original.child.hand,20)) ||
         NG_READ_TEST("prepare.capture_state_changed",!sameGroupChild(desired.child,original.child)) ||
         NG_READ_TEST("prepare.current_owners",!retainedNativeOwnersCurrent(world,original.child)))) ||
        NG_READ_TEST("prepare.wanted_owners",!retainedNativeOwnersCurrent(world,*wanted))) return NG_READ_FAIL();
    // Equivalent absent-link representations may cross this boundary, never
    // an unrelated owner. Full genuine non-null handles must remain identical.
    if (original.hasChild &&
        (NG_READ_TEST("prepare.shape_parent_mismatch",!sameNativeGroupLink(wanted->parent,original.child.parent)) ||
         NG_READ_TEST("prepare.shape_owner_mismatch",!sameNativeGroupLink(wanted->owner,original.child.owner)) ||
         NG_READ_TEST("prepare.shape_persistent_mismatch",!sameNativeGroupLink(wanted->persistent,original.child.persistent)))) {
#ifdef KENSHICOOP_HARNESS
        static LONG failures=0;const LONG row=InterlockedIncrement(&failures);
        if (row<=16) {
            const unsigned int* parent=wanted->parent;const unsigned int* oldParent=original.child.parent;
            const unsigned int* owner=wanted->owner;const unsigned int* oldOwner=original.child.owner;
            const unsigned int* p=wanted->persistent;const unsigned int* actual=original.child.persistent;
            char line[1536];_snprintf(line,sizeof(line)-1,
                "[environment-native] GROUP-SHAPE-LINK-REJECT observeOnly=1 authority=none row=%ld cap=16 group=%u,%u,%u,%u,%u child=%u,%u,%u,%u,%u wantedParent=%u,%u,%u,%u,%u currentParent=%u,%u,%u,%u,%u wantedOwner=%u,%u,%u,%u,%u currentOwner=%u,%u,%u,%u,%u wantedPersistent=%u,%u,%u,%u,%u currentPersistent=%u,%u,%u,%u,%u admission=unchanged",
                row,source.groupHand[0],source.groupHand[1],source.groupHand[2],source.groupHand[3],source.groupHand[4],
                original.child.hand[0],original.child.hand[1],original.child.hand[2],original.child.hand[3],original.child.hand[4],
                parent[0],parent[1],parent[2],parent[3],parent[4],oldParent[0],oldParent[1],oldParent[2],oldParent[3],oldParent[4],
                owner[0],owner[1],owner[2],owner[3],owner[4],oldOwner[0],oldOwner[1],oldOwner[2],oldOwner[3],oldOwner[4],
                p[0],p[1],p[2],p[3],p[4],actual[0],actual[1],actual[2],actual[3],actual[4]);
            line[sizeof(line)-1]=0;coop::logLine(line);
        }
#endif
        return NG_READ_FAIL();
    }
    // Serialize the actual detached desired native state. Copying an old leaf
    // or changing a donor's recipe SID preserves unrelated links/scalars.
    GameData* raw=serialiseDetachedNativeGroupChild(world,source,*wanted,desired);
    if (NG_READ_TEST("prepare.leaf_missing",!raw) ||
        NG_READ_TEST("prepare.leaf_type",raw->type!=ITEM) ||
        NG_READ_TEST("prepare.leaf_container",raw->getSourceContainer()!=&desired.source)) return NG_READ_FAIL();
    GameData::ObjectInstance instance;
    if (original.hasChild) instance=state->instances.begin()->second;
    if (NG_READ_TEST("prepare.shape_has_states",instance.stateIDs.size())) return NG_READ_FAIL();
    instance.refID=raw->stringID;
    instance.pos=Ogre::Vector3(wanted->state.x,wanted->state.y,wanted->state.z);
    instance.rot=Ogre::Quaternion(wanted->state.rotationW,wanted->state.rotationX,wanted->state.rotationY,wanted->state.rotationZ);
    state->clearInstances();
    if (NG_READ_TEST("prepare.native_add_instance",!state->addANewInstancedObject(&instance))) {
        if (firstBootstrap) logNativeFirstBootstrap("native_add_instance_rejected",source,*wanted);
        return NG_READ_FAIL();
    }
    desired.child=*wanted;desired.hasChild=true;
    const bool valid=validateNativeCapsule(world,source,desired,true);
    if (firstBootstrap) logNativeFirstBootstrap(valid?"desired_validated":"desired_rejected",source,*wanted);
    return valid ? true : NG_READ_FAIL();
}
void logNativeGroupRetirement(const char* phase,const unsigned int h[5],int queued,const char* reason) {
    char line[320];_snprintf(line,sizeof(line),
        "[environment-native] GROUP-RETIRE phase=%s old=%u.%u.%u.%u.%u queued=%d reason=%s backupRetained=1 ack=0",
        phase,h[0],h[1],h[2],h[3],h[4],queued,reason);
    line[sizeof(line)-1]=0;logLine(line);
}
bool beginNativeGroupRetirement(GameWorld* world,const NativeEnvironmentGroupSource& source,
        NativeGroupRecovery& recovery) {
    const unsigned int* h=recovery.original->child.hand;
    __try {
        if (!environmentObservedGroupChildSafe(world,source,h)) return false;
        RootObject* object=resolveObjectByHand(h);
        unsigned int current[5]={0};
        if (!object || !object->typeIsAnItem() || object->getDataType()!=ITEM ||
            !readObjectHand(object,current) || memcmp(current,h,20)) return false;
        recovery.retiring=object;
        memcpy(recovery.retiringHand,h,20);
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        const char* previousOrigin=beginNativeWorldItemWorkOrigin("native_environment_group_child_retire");
        __try {
#endif
        if (!world->destroy(object,false,"Native environment group child contract") ||
            !world->getIsInKillList(object)) return false;
#if defined(KENSHICOOP_HARNESS) && defined(KENSHICOOP_NET_DIAG)
        } __finally { endNativeWorldItemWorkOrigin(previousOrigin); }
#endif
        recovery.retirementPending=true; // A positive queue observation survives later queue removal.
        logNativeGroupRetirement("begin",h,1,"normal_native_queue");
        return true;
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return false; }
}
enum NativeGroupRetirementPoll { GROUP_RETIRE_BLOCKED,GROUP_RETIRE_QUEUED,GROUP_RETIRE_COMPLETE };
NativeGroupRetirementPoll pollNativeGroupRetirement(GameWorld* world,
        const NativeEnvironmentGroupSource& source,NativeGroupRecovery& recovery,const char** reason) {
    __try {
        if (world!=recovery.world || !sameNativeSource(source,recovery.source) ||
            observedNativeGroup(source,0)!=recovery.group || !recovery.retiring ||
            !recovery.original || !recovery.desired || !recovery.original->hasChild ||
            memcmp(recovery.retiringHand,recovery.original->child.hand,20)) {
            *reason="source_or_world_changed";return GROUP_RETIRE_BLOCKED;
        }
        if (world->getIsInKillList(recovery.retiring)) return GROUP_RETIRE_QUEUED;
        NativeEnvironmentGroupChildState child;bool present=false;
        if (!nativeGroupMembership(world,source,recovery.group,&child,&present)) {
            *reason="membership_fault";return GROUP_RETIRE_BLOCKED;
        }
        if (present && (memcmp(child.hand,recovery.retiringHand,20) ||
            !sameGroupChild(child,recovery.original->child))) {
            *reason="unexpected_current_child";return GROUP_RETIRE_BLOCKED;
        }
        if (resolveObjectByHand(recovery.retiringHand) || present) {
            *reason="old_hand_or_group_not_quiescent";return GROUP_RETIRE_BLOCKED;
        }
        const unsigned int empty[5]={0};
        if (!environmentObservedGroupChildSafe(world,source,empty) ||
            (recovery.wantedPresent && !retainedNativeOwnersCurrent(world,recovery.desired->child))) {
            *reason="current_safety_or_owner_failed";return GROUP_RETIRE_BLOCKED;
        }
        return GROUP_RETIRE_COMPLETE;
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
        *reason="native_fault";return GROUP_RETIRE_BLOCKED;
    }
}
bool loadNativeCapsule(GameWorld* world,const NativeEnvironmentGroupSource& source,
        RootObjectBase* group,NativeGroupCapsule& capsule,unsigned int out[5],
        const NativeGroupRecovery* retirement=0) {
    if (observedNativeGroup(source,0)!=group || !validateNativeCapsule(world,source,capsule,capsule.hasChild)) return false;
    const unsigned int empty[5]={0};
    if (!environmentObservedGroupChildSafe(world,source,empty)) return false;
    NativeGroupCapsule emptyProof;
    if (!captureNativeCapsule(world,source,group,emptyProof) || emptyProof.hasChild) return false;
    logNativeGroupClock("before-load",world,emptyProof);
    if (retirement) {
        GameData* state=nativeCapsuleGroup(capsule);
        if (!state) return false;
        const auto deadline=state->fdata.find("respawn time");
        double hours=-1;
        // destroy(false) already unlinks the old hand, but its native object
        // remains queued. Only this exact retained authoritative empty contract
        // may consume the zero-instance loader before that object's destructor.
        if (world!=retirement->world || group!=retirement->group ||
            !sameNativeSource(source,retirement->source) ||
            !retirement->failed || !retirement->retirementPending ||
            !retirement->authoritative || retirement->wantedPresent ||
            !retirement->retiring || !retirement->original ||
            !retirement->original->hasChild || retirement->desired!=&capsule ||
            capsule.hasChild || capsule.loadAttempted ||
            memcmp(retirement->expected,retirement->retiringHand,20) ||
            memcmp(retirement->retiringHand,retirement->original->child.hand,20) ||
            deadline==state->fdata.end() || !_finite(deadline->second) ||
            deadline->second!=retirement->respawnTime ||
            !readGameClock(world,&hours,0) || !_finite(hours) || hours<0 ||
            deadline->second<=static_cast<float>(hours) ||
            resolveObjectByHand(retirement->retiringHand) ||
            !world->getIsInKillList(retirement->retiring) ||
            !retainedNativeOwnersCurrent(world,retirement->original->child)) return false;
    }
    // Close native empty membership above with the original source and mutation
    // guards immediately before invoking the supported native consumer.
    if (observedNativeGroup(source,0)!=group ||
        !environmentObservedGroupChildSafe(world,source,empty)) return false;
    NativeGroupLoadSpan loaded={0};
    loaded.previous=nativeGroupLoadSpan;loaded.source=&capsule.source;
    loaded.raw=capsule.hasChild?nativeCapsuleChild(capsule):0;
    loaded.outHand=capsule.loadedHand;
    loaded.outChild=&capsule.loadedObject;
    memset(capsule.loadedHand,0,sizeof(capsule.loadedHand));
    capsule.loadedObject=0;
    capsule.loadAttempted=true;
    invokeNativeGroupLoad(group,capsule.save.get(),&loaded);
    NativeEnvironmentGroupChildState actual;
    const bool present=loaded.callbacks==1 && loaded.completed==1 && loaded.child &&
        resolveObjectByHand(loaded.hand)==loaded.child &&
        static_cast<const void*>(loaded.child->itemGroup)==static_cast<const void*>(group) &&
        readEnvironmentGroupChildState(loaded.child,&actual);
    if (present!=capsule.hasChild || loaded.callbacks!=(capsule.hasChild?1u:0u) ||
        (!capsule.hasChild && (loaded.completed || loaded.child || capsule.loadedObject))) return false;
    if (!present) {
        std::auto_ptr<NativeGroupCapsule> proof(new NativeGroupCapsule);
        const bool captured=captureNativeCapsule(world,source,group,*proof);
        if (captured) logNativeGroupClock("loaded-empty",world,*proof);
        return captured && !proof->hasChild;
    }
    RootObject* object=resolveObjectByHand(actual.hand);
    if (!object || !object->typeIsAnItem()) return false;
    Item* item=static_cast<Item*>(object);
    if (!childTemplatesAreGlobal(world,item,capsule.child) ||
        !sameGroupRecipe(actual.state.item,capsule.child.state.item) ||
        !applyEnvironmentGroupChildState(item,capsule.child,false)) return false;
    if (!applyEnvironmentGroupChildState(item,capsule.child,true)) return false;
    capsule.activationIssued=true;
    std::auto_ptr<NativeGroupCapsule> proof(new NativeGroupCapsule);
    if (!captureNativeCapsule(world,source,group,*proof) || !proof->hasChild ||
        memcmp(proof->child.hand,actual.hand,20) ||
        !sameGroupChild(proof->child,capsule.child) ||
        !environmentObservedGroupChildSafe(world,source,proof->child.hand)) return false;
    memcpy(out,proof->child.hand,20);
    return true;
}
bool loadNativeCapsuleSeh(GameWorld* world,const NativeEnvironmentGroupSource& source,
        RootObjectBase* group,NativeGroupCapsule* capsule,unsigned int out[5],
        const NativeGroupRecovery* retirement=0) {
    __try { return loadNativeCapsule(world,source,group,*capsule,out,retirement); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool readNativeGroupChildImpl(GameWorld* world,const NativeEnvironmentGroupSource& source,
        NativeEnvironmentGroupChildState* out,bool* hasChild) {
    RootObjectBase* group=observedNativeGroup(source,0);
    const unsigned int empty[5]={0};
    if (!group || !environmentObservedGroupChildReadSafe(world,source,empty)) {
        coop::logLine("[environment-native] GROUP-READ failed=source_or_group_safety ack=0");return false;
    }
    NativeGroupCapsule capsule;
    if (!captureNativeCapsule(world,source,group,capsule)) {
        coop::logLine("[environment-native] GROUP-READ failed=native_owned_capsule ack=0");return false;
    }
    if (capsule.hasChild && !environmentObservedGroupChildReadSafe(world,source,capsule.child.hand)) {
        coop::logLine("[environment-native] GROUP-READ failed=native_child_safety ack=0");return false;
    }
    *out=capsule.child;*hasChild=capsule.hasChild;
    return true;
}
bool readNativeGroupReadImpl(GameWorld* world,const NativeEnvironmentGroupSource& source,
        NativeEnvironmentGroupRead* out,const GroundItemRow* censusRows=0,unsigned int censusCount=0) {
    NG_READ_SOURCE(source);
    RootObjectBase* group=NG_READ_TEST("read.resolve_observed_group",observedNativeGroup(source,0));
    const unsigned int empty[5]={0};unsigned int room[5]={0},closingRoom[5]={0};
    if (NG_READ_TEST("read.observed_group_missing",!group) ||
        NG_READ_TEST("read.group_safety",!environmentObservedGroupChildReadSafe(world,source,empty)) ||
        !readNativeGroupRoom(group,room)) return false;
    NG_READ_ROOMS(room,empty);
    NativeGroupCapsule capsule;
    if (!captureNativeCapsule(world,source,group,capsule,censusRows,censusCount) ||
        !nativeCapsuleClockAndPose(capsule,out) ||
        !readNativeGroupRoom(group,closingRoom) ||
        NG_READ_TEST("read.room_changed_during_serialisation",memcmp(room,closingRoom,20))) return false;
    GameData* state=nativeCapsuleGroup(capsule);hand savedRoom;
    static const std::string insideField("isInsideBuilding");
    const bool hasSavedRoom=state && NG_READ_TEST("read.saved_room_handle",state->getHandle(savedRoom,insideField));
    unsigned int savedWords[5]={0};
    if (hasSavedRoom && !savedRoom.isNull()) {
        savedWords[0]=(unsigned int)savedRoom.type;savedWords[1]=savedRoom.container;
        savedWords[2]=savedRoom.containerSerial;savedWords[3]=savedRoom.index;savedWords[4]=savedRoom.serial;
    }
    NG_READ_ROOMS(room,savedWords);
    if (NG_READ_TEST("read.serialized_room_mismatch",memcmp(room,savedWords,20))) return false;
    memcpy(out->insideBuilding,room,20);
    if (capsule.hasChild && NG_READ_TEST("read.child_safety",
        !environmentObservedGroupChildReadSafe(world,source,capsule.child.hand))) return false;
    if (NG_READ_TEST("read.child_has_group_descriptor",capsule.child.state.group.present)) return false;
    out->source=source;out->child=capsule.child;out->hasChild=capsule.hasChild;
    return NG_READ_TEST("read.source_changed_at_close",observedNativeGroup(source,0)==group);
}
bool readNativeGroupReadSeh(GameWorld* world,const NativeEnvironmentGroupSource& source,
        NativeEnvironmentGroupRead* out,const GroundItemRow* censusRows=0,unsigned int censusCount=0) {
    __try { return readNativeGroupReadImpl(world,source,out,censusRows,censusCount); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
#ifdef KENSHICOOP_HARNESS
        if (nativeGroupReadTrace) nativeGroupReadTrace->exception=GetExceptionCode();
#endif
        return false;
    }
}
bool readNativeGroupChildSeh(GameWorld* world,const NativeEnvironmentGroupSource& source,
        NativeEnvironmentGroupChildState* out,bool* hasChild) {
    __try { return readNativeGroupChildImpl(world,source,out,hasChild); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool observedLoadedNativeChild(RootObjectBase* group,const NativeGroupCapsule& capsule) {
    RootObject* object=resolveObjectByHand(capsule.loadedHand);
    if (!object || !object->typeIsAnItem()) return false;
    unsigned int current[5]={0};
    return readObjectHand(object,current) && !memcmp(current,capsule.loadedHand,20) &&
        static_cast<const void*>(static_cast<Item*>(object)->itemGroup)==static_cast<const void*>(group);
}
bool finishPendingNativeGroup(GameWorld* world,const NativeEnvironmentGroupSource& source,
        NativeGroupRecovery& recovery,const unsigned int expected[5],
        const NativeEnvironmentGroupChildState* wanted,const float* deadline,unsigned int out[5]) {
    if (world!=recovery.world || !sameNativeSource(source,recovery.source) ||
        observedNativeGroup(source,0)!=recovery.group ||
        memcmp(expected,recovery.expected,20) || !wanted || !recovery.wantedPresent ||
        !recovery.desired || !recovery.desired->activationIssued ||
        memcmp(wanted,&recovery.wanted,sizeof(*wanted)) ||
        (deadline!=0)!=recovery.authoritative ||
        (deadline && *deadline!=recovery.respawnTime)) {
        recovery.pending=false; // A mismatched retry cannot keep mutation authority.
        return false;
    }
    NativeEnvironmentGroupRead read={};
    if (deadline && (!readNativeGroupReadSeh(world,source,&read) ||
        read.respawnTime!=*deadline)) return false;
    NativeEnvironmentGroupChildState actual;bool present=false;
    if (!readNativeGroupChildSeh(world,source,&actual,&present) || !present ||
        memcmp(actual.hand,recovery.desired->loadedHand,20) || !sameGroupChild(actual,*wanted)) return false;
    NativeEnvironmentGroupChildState after;
    if (!readNativeGroupChildSeh(world,source,&after,&present) || !present ||
        memcmp(actual.hand,after.hand,20) || !sameGroupChild(after,*wanted)) {
        recovery.pending=false; // Unknown post-load state is blocked, not a creation retry.
        return false;
    }
    // Logical readback may precede the native physical callback. Keep the same
    // pending load and its borrowed capsule until the actual child is safe.
    if (!environmentObservedGroupChildSafe(world,source,after.hand)) return false;
    // The loaded child may still borrow from its exact input envelope.
    NativeGroupCapsule* retiredLive=recovery.live;
    recovery.live=recovery.desired;recovery.desired=0;recovery.pending=false;
    if (recovery.prior) { delete recovery.original;recovery.original=recovery.prior; }
    recovery.prior=0;recovery.failed=false;
    retainNativeBorrowed(retiredLive,recovery.group,source);
    memcpy(out,after.hand,20);
    return true;
}
bool reconcileNativeGroupChildImpl(GameWorld* world,const NativeEnvironmentGroupSource& source,
        const unsigned int expected[5],const NativeEnvironmentGroupChildState* wanted,
        const float* deadline,unsigned int out[5]) {
    unsigned int index=0;
    const unsigned int empty[5]={0};
    NG_READ_SOURCE(source);
    RootObjectBase* group=NG_READ_TEST("admit.resolve_observed_group",observedNativeGroup(source,&index));
    if (NG_READ_TEST("admit.group_missing",!group) ||
        NG_READ_TEST("admit.expected_missing",!expected) ||
        NG_READ_TEST("admit.observation_unready",!nativeGroupObservationReady()) ||
        (deadline && NG_READ_TEST("admit.deadline_nonfinite",!_finite(*deadline))) ||
        NG_READ_TEST("admit.borrowed_capacity",!nativeBorrowedCapacityForLoad())) return NG_READ_FAIL();
    NativeGroupRecovery& recovery=nativeGroupRecovery[index];
    bool retirementComplete=false;
    if (recovery.retirementPending) {
        if (world!=recovery.world || group!=recovery.group ||
            !sameNativeSource(source,recovery.source) ||
            memcmp(expected,recovery.expected,20) ||
            (wanted!=0)!=recovery.wantedPresent ||
            (wanted && memcmp(wanted,&recovery.wanted,sizeof(*wanted))) ||
            (deadline!=0)!=recovery.authoritative ||
            (deadline && *deadline!=recovery.respawnTime)) {
            recovery.retirementPending=false;
            logNativeGroupRetirement("blocked",recovery.retiringHand,-1,"retry_mismatch");
            return false;
        }
        const char* reason="unknown";
        NativeGroupRetirementPoll status=GROUP_RETIRE_BLOCKED;
        try { status=pollNativeGroupRetirement(world,source,recovery,&reason); }
        catch (...) { reason="native_exception"; }
        if (status==GROUP_RETIRE_QUEUED) return false;
        recovery.retirementPending=false;
        if (status!=GROUP_RETIRE_COMPLETE) {
            logNativeGroupRetirement("blocked",recovery.retiringHand,0,reason);
            return false;
        }
        logNativeGroupRetirement("complete",recovery.retiringHand,0,"hand_absent_census_empty_safe");
        retirementComplete=true;
    } else {
        if (NG_READ_TEST("admit.group_safety",!environmentObservedGroupChildSafe(world,source,empty))) return NG_READ_FAIL();
        if (recovery.pending) return finishPendingNativeGroup(world,source,recovery,expected,wanted,deadline,out);
    }
    if (NG_READ_TEST("admit.unresolved_effects",recovery.failed && !retirementComplete)) return NG_READ_FAIL(); // Never clear the latch.
    if (!retirementComplete) {
        if (recovery.live && (NG_READ_TEST("admit.live_world_changed",world!=recovery.world) ||
            NG_READ_TEST("admit.live_group_changed",group!=recovery.group) ||
            NG_READ_TEST("admit.live_source_changed",!sameNativeSource(source,recovery.source)))) return NG_READ_FAIL();
        std::auto_ptr<NativeGroupCapsule> original(new NativeGroupCapsule);
        if (!NG_READ_TEST("admit.capture_original",captureNativeCapsule(world,source,group,*original))) return NG_READ_FAIL();
        // live retains borrowed native save data, not permanent authority over
        // the slot's old child. Normal native respawn may have replaced it.
        // Only the freshly captured member matching expected below may change;
        // pending/failed operations and source identity remain separate guards.
        if (original->hasChild && NG_READ_TEST("admit.current_child_safety",
            !environmentObservedGroupChildSafe(world,source,original->child.hand))) return NG_READ_FAIL();
        // A completed null-wanted retry may succeed only for the still-empty
        // same source. Never treat its old hand as authority over a new child.
        if (!deadline && !wanted && !recovery.failed && !recovery.retirementPending &&
            !recovery.pending && !recovery.wantedPresent && !recovery.live &&
            recovery.world==world && recovery.group==group &&
            sameNativeSource(source,recovery.source) &&
            (recovery.retiringHand[3] || recovery.retiringHand[4]) &&
            !memcmp(expected,recovery.expected,20) &&
            !memcmp(expected,recovery.retiringHand,20)) {
            NativeEnvironmentGroupChildState after;bool present=false;
            return !original->hasChild && !resolveObjectByHand(expected) &&
                environmentObservedGroupChildSafe(world,source,empty) &&
                readNativeGroupChildSeh(world,source,&after,&present) && !present;
        }
        NativeEnvironmentGroupRead beforeRead={};
        if (deadline && !NG_READ_TEST("admit.original_clock",nativeCapsuleClockAndPose(*original,&beforeRead))) return NG_READ_FAIL();
        if (!recovery.failed && !recovery.pending && !recovery.retirementPending &&
            recovery.world==world && recovery.group==group &&
            sameNativeSource(source,recovery.source) &&
            !memcmp(expected,recovery.expected,20) &&
            (wanted!=0)==recovery.wantedPresent &&
            (!wanted || !memcmp(wanted,&recovery.wanted,sizeof(*wanted))) &&
            (deadline!=0)==recovery.authoritative &&
            (!deadline || (recovery.respawnTime==*deadline && beforeRead.respawnTime==*deadline)) &&
            ((!expected[3] && !expected[4]) || !resolveObjectByHand(expected)) &&
            original->hasChild==(wanted!=0) &&
            (!wanted || (recovery.live &&
                !memcmp(original->child.hand,recovery.live->loadedHand,20) &&
                sameGroupChild(original->child,*wanted)))) {
            if (wanted) memcpy(out,original->child.hand,20);
            return true;
        }
        if (NG_READ_TEST("admit.expected_child_mismatch",memcmp(expected,original->hasChild?original->child.hand:empty,20)) ||
            NG_READ_TEST("admit.expected_child_safety",
                !environmentObservedGroupChildSafe(world,source,original->hasChild?original->child.hand:empty))) return NG_READ_FAIL();
        if (original->hasChild && wanted && sameGroupChild(original->child,*wanted) &&
            (!deadline || beforeRead.respawnTime==*deadline)) {
            memcpy(out,original->child.hand,20);return true;
        }
        if (!original->hasChild && !wanted &&
            (!deadline || beforeRead.respawnTime==*deadline)) return true;
        // Room visibility can change for many slots at once. Do not retire a
        // live child just to toggle it, or fall through to replacement on error.
        if (deadline && beforeRead.respawnTime==*deadline && original->hasChild && wanted &&
            environment::groupChildVisibilityOnly(original->child.state,wanted->state)) {
            NativeEnvironmentGroupChildState adjusted=original->child;
            adjusted.state.flags=wanted->state.flags;
            if (sameGroupChild(adjusted,*wanted)) {
                if (!retainedNativeOwnersCurrent(world,*wanted) || observedNativeGroup(source,0)!=group ||
                    !environmentObservedGroupChildSafe(world,source,expected)) return false;
                RootObject* root=resolveObjectByHand(expected);
                if (!root || root->getDataType()!=ITEM || !root->typeIsAnItem()) return false;
                static_cast<Item*>(root)->setVisible((wanted->state.flags&ENV_VISIBLE)!=0);
                NativeEnvironmentGroupRead after={};
                if (!readNativeGroupReadSeh(world,source,&after) || after.respawnTime!=*deadline ||
                    !after.hasChild || memcmp(after.child.hand,expected,20) ||
                    !sameGroupChild(after.child,*wanted) || !environment::same(after.child.state,wanted->state) ||
                    observedNativeGroup(source,0)!=group || resolveObjectByHand(expected)!=root ||
                    !environmentObservedGroupChildSafe(world,source,expected)) return false;
                memcpy(out,expected,20);return true;
            }
        }
        std::auto_ptr<NativeGroupCapsule> desired(new NativeGroupCapsule);
        if (!NG_READ_TEST("admit.prepare_desired",prepareNativeDesired(world,source,group,wanted,deadline,*original,*desired)) ||
            NG_READ_TEST("admit.post_prepare_child_safety",
                !environmentObservedGroupChildSafe(world,source,original->hasChild?original->child.hand:empty)) ||
            NG_READ_TEST("admit.post_prepare_source_changed",observedNativeGroup(source,0)!=group)) return NG_READ_FAIL();
        NativeEnvironmentGroupChildState unchanged;bool stillPresent=false;
        if (!NG_READ_TEST("admit.final_membership",nativeGroupMembership(world,source,group,&unchanged,&stillPresent)) ||
            NG_READ_TEST("admit.final_presence_changed",stillPresent!=original->hasChild) || (stillPresent &&
            (NG_READ_TEST("admit.final_hand_changed",memcmp(unchanged.hand,original->child.hand,20)) ||
             NG_READ_TEST("admit.final_state_changed",!sameGroupChild(unchanged,original->child)))) ||
            (wanted && !NG_READ_TEST("admit.wanted_owners",retainedNativeOwnersCurrent(world,*wanted)))) return NG_READ_FAIL();
#ifdef KENSHICOOP_HARNESS
        recovery.emptyComplete=false; // A new admitted operation invalidates old evidence.
#endif
        // Own both validated native envelopes before the first destructive call.
        if (!NG_READ_TEST("admit.retain_previous_desired",retainNativeBorrowed(recovery.desired,recovery.group,recovery.source))) return NG_READ_FAIL();
        recovery.desired=desired.release();
        recovery.prior=recovery.original;
        recovery.original=original.release();
#ifdef KENSHICOOP_HARNESS
        if (deadline && !wanted && recovery.original->hasChild) {
            recovery.emptyCompleteChild=recovery.original->child;
            recovery.emptyCompleteOriginalRespawn=beforeRead.respawnTime;
        } else memset(&recovery.emptyCompleteChild,0,sizeof(recovery.emptyCompleteChild));
#endif
        recovery.world=world;recovery.group=group;recovery.source=source;
        memcpy(recovery.expected,expected,20);
        recovery.wantedPresent=wanted!=0;
        recovery.authoritative=deadline!=0;
        recovery.respawnTime=deadline?*deadline:0;
        if (wanted) memcpy(&recovery.wanted,wanted,sizeof(*wanted));
        else memset(&recovery.wanted,0,sizeof(recovery.wanted));
        recovery.retiring=0;memset(recovery.retiringHand,0,20);
        recovery.emptyHandoffLoaded=false;
        recovery.failed=true; // Any escaping native fault retains all three capsules.
        if (recovery.original->hasChild) {
            if (!beginNativeGroupRetirement(world,source,recovery)) {
                logNativeGroupRetirement("blocked",recovery.original->child.hand,-1,"destroy_or_queue_unproved");
            } else if (deadline && !wanted) {
                // Native serialise can see EMPTY as soon as destroy unlinks the
                // child, before group update initializes its empty clock. The
                // genuine zero-instance loader consumes the owned HOST deadline
                // now, without a child factory call or a native update/queue pump.
                try {
                    const bool loaded=loadNativeCapsuleSeh(world,source,group,recovery.desired,out,&recovery);
                    NativeEnvironmentGroupRead read={};
                    recovery.emptyHandoffLoaded=loaded &&
                        readNativeGroupReadSeh(world,source,&read) && !read.hasChild &&
                        read.respawnTime==*deadline && observedNativeGroup(source,0)==group &&
                        !resolveObjectByHand(recovery.retiringHand) &&
                        world->getIsInKillList(recovery.retiring) &&
                        retainedNativeOwnersCurrent(world,recovery.original->child) &&
                        environmentObservedGroupChildSafe(world,source,empty);
                } catch (...) { recovery.emptyHandoffLoaded=false; }
            }
            return false; // Keep every capsule and await real native queue completion; no early ACK.
        }
    }
    if (retirementComplete && !wanted && !deadline) {
        // Native update owns the post-retirement respawn deadline. Reloading
        // the earlier empty capsule would restore its stale type83 clock.
        std::auto_ptr<NativeGroupCapsule> emptyProof(new NativeGroupCapsule);
        NativeEnvironmentGroupChildState after;bool present=false;
        bool preserved=false;
        try {
            preserved=observedNativeGroup(source,0)==group &&
                !resolveObjectByHand(recovery.retiringHand) &&
                environmentObservedGroupChildSafe(world,source,empty) &&
                retainedNativeOwnersCurrent(world,recovery.original->child) &&
                captureNativeCapsule(world,source,group,*emptyProof) && !emptyProof->hasChild;
            if (preserved) {
                preserved=readNativeGroupChildSeh(world,source,&after,&present) && !present &&
                    !resolveObjectByHand(recovery.retiringHand) &&
                    environmentObservedGroupChildSafe(world,source,empty);
                if (preserved) logNativeGroupClock("retired-empty",world,*emptyProof);
            }
        } catch (...) { preserved=false; }
        if (!preserved) {
            coop::logLine("[environment-native] GROUP-RECONCILE failed=empty_retirement_readback backupRetained=1 blocked=1 ack=0");
            return false;
        }
        NativeGroupCapsule* retiredLive=recovery.live;
        recovery.live=0;
        delete recovery.desired;recovery.desired=0; // This pre-retirement capsule was never loaded.
        if (recovery.prior) { delete recovery.original;recovery.original=recovery.prior; }
        recovery.prior=0;recovery.failed=false;
        retainNativeBorrowed(retiredLive,group,source);
        return true;
    }
    bool applied=false;
    try {
        if (retirementComplete && recovery.desired->loadAttempted) {
            // An early empty load is consumed once. A fault/uncertain readback
            // cannot become permission to reload it or complete the operation.
            applied=!wanted && deadline && recovery.emptyHandoffLoaded &&
                retainedNativeOwnersCurrent(world,recovery.original->child) &&
                environmentObservedGroupChildSafe(world,source,empty);
        } else applied=loadNativeCapsuleSeh(world,source,group,recovery.desired,out);
    } catch (...) { applied=false; }
    if (!applied && recovery.desired && observedLoadedNativeChild(group,*recovery.desired)) {
        NativeEnvironmentGroupChildState deferred;
        RootObject* registered=resolveObjectByHand(recovery.desired->loadedHand);
        recovery.pending=recovery.desired->activationIssued && registered &&
            readEnvironmentGroupChildState(static_cast<Item*>(registered),&deferred) &&
            sameGroupChild(deferred,recovery.desired->child) &&
            childTemplatesAreGlobal(world,static_cast<Item*>(registered),recovery.desired->child);
        coop::logLine(recovery.pending ?
            "[environment-native] GROUP-RECONCILE pending=1 backupRetained=1 ack=0" :
            "[environment-native] GROUP-RECONCILE failed=1 childRegistered=1 backupRetained=1 blocked=1 ack=0");
        return false; // Never recreate over a registered/deferred native child.
    }
    if (applied) {
        NativeEnvironmentGroupChildState after;bool present=false;
        try {
            applied=readNativeGroupChildSeh(world,source,&after,&present) && present==(wanted!=0) &&
                (!wanted || (sameGroupChild(after,*wanted) && !memcmp(after.hand,out,20)));
            NativeEnvironmentGroupRead read={};
            if (applied && deadline)
                applied=readNativeGroupReadSeh(world,source,&read) && read.respawnTime==*deadline;
        } catch (...) { applied=false; }
    }
    if (applied) {
#ifdef KENSHICOOP_HARNESS
        // Only the real successful retirement/load/readback branch can close
        // this receipt. No extra native read or call changes completion semantics.
        recovery.emptyComplete=retirementComplete && deadline && !wanted &&
            recovery.original && recovery.original->hasChild && recovery.desired &&
            !memcmp(recovery.expected,recovery.retiringHand,20) &&
            !memcmp(recovery.expected,recovery.original->child.hand,20) &&
            !memcmp(recovery.expected,recovery.emptyCompleteChild.hand,20);
#endif
        NativeGroupCapsule* retiredLive=recovery.live;
        recovery.live=recovery.desired;recovery.desired=0;
        if (recovery.prior) {
            delete recovery.original;recovery.original=recovery.prior;
        }
        recovery.prior=0;recovery.failed=false;
        retainNativeBorrowed(retiredLive,group,source);
        return true;
    }
    // Native loading may have registered a child before failing. Retain all
    // source envelopes; an automatic destroy/reload would start another queue.
    recovery.failed=true;
    coop::logLine("[environment-native] GROUP-RECONCILE failed=1 backupRetained=1 blocked=1 ack=0");
    memset(out,0,20);return false;
}
bool reconcileNativeGroupChildSeh(GameWorld* world,const NativeEnvironmentGroupSource& source,
        const unsigned int expected[5],const NativeEnvironmentGroupChildState* wanted,
        const float* deadline,unsigned int out[5]) {
    __try { return reconcileNativeGroupChildImpl(world,source,expected,wanted,deadline,out); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) {
#ifdef KENSHICOOP_HARNESS
        if (nativeGroupReadTrace) nativeGroupReadTrace->exception=GetExceptionCode();
#endif
        return false;
    }
}
bool nativeGroupMutationUnresolvedSeh(GameWorld* world,const NativeEnvironmentGroupSource& source) {
    __try {
        if (InterlockedCompareExchange(&nativeDetachedContractUnresolved,0,0)!=0 ||
            !world || !world->theFactory || !source.complete || !nativeGroupEpochArmed ||
            !savedFactoryProcessInstalled || !nativeGroupObservationReady() ||
            nativeGroupSourceOverflow || nativeBorrowedOverflow ||
            nativeGroupSourceCount>coop::ENVIRONMENT_ITEMS_MAX ||
            nativeBorrowedCount>coop::ENVIRONMENT_ITEMS_MAX ||
            source.identityGeneration!=groundItemIdentityGeneration() ||
            source.groupHand[0]!=(unsigned int)ITEM_PLACEMENT_GROUP ||
            !nativeGroupSourceIdentityValid(source)) return true;
        unsigned int index=0,matches=0;
        RootObjectBase* group=0;
        // Do not call observedNativeGroup: it reaps records and mutates authority.
        for (unsigned int i=0;i<nativeGroupSourceCount;++i) {
            const NativeEnvironmentGroupRecord& row=nativeGroupSources[i];
            if (!row.object) continue;
            if (!nativeGroupSourceIdentityValid(row.source)) return true;
            const bool sameHand=!memcmp(row.source.groupHand,source.groupHand,20);
            const bool sameIdentity=sameNativeGroupIdentity(row.source,source);
            if (!sameHand && !sameIdentity) continue;
            if (++matches!=1 || !sameNativeSource(row.source,source) ||
                row.factory!=world->theFactory || !nativeGroupSourceMatches(row.object,row.source)) return true;
            index=i;group=row.object;
        }
        if (matches!=1 || !group) return true;
        const NativeGroupRecovery& recovery=nativeGroupRecovery[index];
        if (recovery.failed || recovery.pending || recovery.retirementPending ||
            recovery.desired || recovery.prior) return true;
        if ((recovery.world || recovery.group || recovery.original || recovery.live) &&
            (recovery.world!=world || recovery.group!=group ||
             !sameNativeSource(recovery.source,source))) return true;
        for (unsigned int i=0;i<nativeBorrowedCount;++i) {
            const NativeBorrowedEnvelope& row=nativeBorrowed[i];
            if (row.uncertainChild &&
                (row.group==group || !memcmp(row.groupHand,source.groupHand,20))) return true;
        }
        // A completed live capsule retains borrowed data, not unresolved effects.
        return InterlockedCompareExchange(&nativeDetachedContractUnresolved,0,0)!=0 ||
            source.identityGeneration!=groundItemIdentityGeneration();
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return true; }
}
void clearNativeGroupSavedAliases() {
    memset(&nativeGroupSavedAliases,0,sizeof(nativeGroupSavedAliases));
    for (unsigned int i=0;i<nativeGroupSourceCount;++i)
        memset(&nativeGroupSources[i].savedIdentity,0,sizeof(nativeGroupSources[i].savedIdentity));
}
bool nativeGroupSavedAliasTextValid(const char* text) {
    return text && text[0] && memchr(text,0,128)!=0;
}
bool nativeGroupSavedAliasLeafValid(const char* text) {
    return nativeGroupSavedAliasTextValid(text) && !strpbrk(text,"/\\:") &&
        strcmp(text,".") && strcmp(text,"..");
}
bool nativeGroupSavedAliasScopeMatches() {
    return nativeGroupSavedAliases.active && !nativeGroupSavedAliases.rejected &&
        nativeGroupSavedAliases.world && nativeGroupSavedAliases.factory &&
        nativeGroupSavedAliases.world->theFactory==nativeGroupSavedAliases.factory &&
        nativeGroupSavedAliases.generation &&
        nativeGroupSavedAliases.generation==groundItemIdentityGeneration() &&
        nativeGroupSavedAliases.revision==nativeEnvironmentGroupSourceRevision() &&
        nativeGroupSavedAliases.count==nativeGroupSourceCount &&
        nativeGroupSourceCount<=coop::ENVIRONMENT_ITEMS_MAX &&
        !nativeGroupSourceOverflow && !nativeBorrowedOverflow && nativeGroupEpochArmed &&
        savedFactoryProcessInstalled && nativeGroupObservationReady() &&
        nativeGroupSavedIdentityObserversReady();
}
bool nativeGroupSavedAliasSetMatches(bool requireSaved) {
    __try {
        if (!nativeGroupSavedAliasScopeMatches() ||
            !nativeGroupSavedAliases.factory->todoList.empty() ||
            !nativeGroupSavedAliases.world->sysMessageList.empty()) return false;
        for (unsigned int i=0;i<nativeGroupSourceCount;++i) {
            const NativeEnvironmentGroupRecord& row=nativeGroupSources[i];
            if (!row.object) continue;
            if (!row.producerComplete || row.factory!=nativeGroupSavedAliases.factory ||
                row.source.identityGeneration!=nativeGroupSavedAliases.generation ||
                !nativeGroupSavedAliasTextValid(row.source.groupSID) ||
                !nativeGroupSavedAliasTextValid(row.source.sourceName) ||
                !nativeGroupSavedAliasTextValid(row.source.instanceID) ||
                !nativeGroupSourceMatches(row.object,row.source)) return false;
            const NativeEnvironmentGroupSavedIdentity& saved=row.savedIdentity;
            if (requireSaved && (!saved.staged || !saved.confirmed || !saved.container ||
                !nativeGroupSavedAliasLeafValid(saved.sourceName) ||
                !nativeGroupSavedAliasTextValid(saved.instanceID))) return false;
            // ponytail: bounded 1024-row transaction; no heap index to maintain.
            for (unsigned int j=0;j<i;++j) {
                const NativeEnvironmentGroupRecord& other=nativeGroupSources[j];
                if (!other.object) continue;
                if (other.object==row.object ||
                    !memcmp(other.source.groupHand,row.source.groupHand,sizeof(row.source.groupHand)))
                    return false;
                if (requireSaved && !strcmp(other.savedIdentity.sourceName,saved.sourceName) &&
                    !strcmp(other.savedIdentity.instanceID,saved.instanceID) &&
                    !strcmp(other.source.groupSID,row.source.groupSID)) return false;
            }
        }
        return nativeGroupSavedAliasScopeMatches();
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool beginNativeGroupSavedAliasesSeh(GameWorld* world) {
    __try {
        if (!world || !world->theFactory) return false;
        nativeGroupSavedAliases.world=world;nativeGroupSavedAliases.factory=world->theFactory;
        nativeGroupSavedAliases.generation=groundItemIdentityGeneration();
        nativeGroupSavedAliases.revision=nativeEnvironmentGroupSourceRevision();
        nativeGroupSavedAliases.count=nativeGroupSourceCount;
        nativeGroupSavedAliases.active=true;
        return nativeGroupSavedAliasSetMatches(false);
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool stageNativeGroupSavedIdentitySeh(const void* object,const unsigned int groupHand[5],
        unsigned int identityGeneration,const void* container,const char* groupSID,
        const char* instanceID,bool complete) {
    __try {
        if (!complete || !nativeGroupSavedAliasScopeMatches() || !object || !groupHand ||
            !container || identityGeneration!=nativeGroupSavedAliases.generation ||
            !nativeGroupSavedAliasTextValid(groupSID) ||
            !nativeGroupSavedAliasTextValid(instanceID)) return false;
        NativeEnvironmentGroupRecord* match=0;
        for (unsigned int i=0;i<nativeGroupSourceCount;++i) {
            NativeEnvironmentGroupRecord& row=nativeGroupSources[i];
            if (!row.object) continue;
            const bool sameObject=row.object==object;
            const bool sameHand=!memcmp(row.source.groupHand,groupHand,sizeof(row.source.groupHand));
            if (!sameObject && !sameHand) continue;
            if (match || !sameObject || !sameHand) return false;
            match=&row;
        }
        if (!match || !match->producerComplete || match->savedIdentity.staged ||
            match->factory!=nativeGroupSavedAliases.factory ||
            match->source.identityGeneration!=identityGeneration ||
            strcmp(match->source.groupSID,groupSID) ||
            !nativeGroupSourceMatches(match->object,match->source)) return false;
        NativeEnvironmentGroupSavedIdentity& saved=match->savedIdentity;
        memcpy(saved.instanceID,instanceID,strlen(instanceID)+1);
        saved.container=container;saved.staged=true;
        return nativeGroupSavedAliasScopeMatches();
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool confirmNativeGroupSavedContainerSeh(const void* container,const char* savedFileLeaf,
        bool saveSucceeded) {
    __try {
        if (!nativeGroupSavedAliasScopeMatches() || !container) return false;
        bool found=false;
        for (unsigned int i=0;i<nativeGroupSourceCount;++i) {
            const NativeEnvironmentGroupSavedIdentity& saved=nativeGroupSources[i].savedIdentity;
            if (!saved.staged || saved.container!=container) continue;
            if (saved.confirmed) return false;
            found=true;
        }
        // Other native containers are irrelevant unless they overwrite a witnessed namespace.
        if (!saveSucceeded || !nativeGroupSavedAliasLeafValid(savedFileLeaf)) return false;
        for (unsigned int i=0;i<nativeGroupSourceCount;++i) {
            const NativeEnvironmentGroupSavedIdentity& saved=nativeGroupSources[i].savedIdentity;
            if (saved.confirmed && saved.container!=container &&
                !strcmp(saved.sourceName,savedFileLeaf)) return false;
        }
        if (!found) return true;
        const size_t leafBytes=strlen(savedFileLeaf)+1;
        for (unsigned int i=0;i<nativeGroupSourceCount;++i) {
            NativeEnvironmentGroupSavedIdentity& saved=nativeGroupSources[i].savedIdentity;
            if (!saved.staged || saved.container!=container) continue;
            memcpy(saved.sourceName,savedFileLeaf,leafBytes);
            saved.confirmed=true;
        }
        return nativeGroupSavedAliasScopeMatches();
    } __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}
u64 nativeEnvironmentGroupSourceRevision() {
    const LONG64 revision=InterlockedCompareExchange64(&nativeGroupSourceRevision,0,0);
    return revision>0?(u64)revision:0;
}
bool beginNativeEnvironmentGroupSavedAliases(GameWorld* world) {
    if (!savedGroundLockReady) return false;
    SavedGroundLockGuard guard;
    if (nativeGroupSavedAliases.active) {
        nativeGroupSavedAliases.rejected=true;return false;
    }
    clearNativeGroupSavedAliases();
    bool begun=false;
    try {
        reapNativeGroupSources();
        begun=beginNativeGroupSavedAliasesSeh(world);
    } catch (...) {}
    if (!begun) clearNativeGroupSavedAliases();
    return begun;
}
void abortNativeEnvironmentGroupSavedAliases() {
    if (!savedGroundLockReady) return;
    SavedGroundLockGuard guard;
    if (nativeGroupSavedAliases.active) clearNativeGroupSavedAliases();
}
bool nativeEnvironmentGroupSavedAliasesActive() {
    if (!savedGroundLockReady) return false;
    SavedGroundLockGuard guard;
    return nativeGroupSavedAliases.active;
}
void rejectNativeEnvironmentGroupSavedAliases() {
    if (!savedGroundLockReady) return;
    SavedGroundLockGuard guard;
    if (nativeGroupSavedAliases.active) nativeGroupSavedAliases.rejected=true;
}
void stageNativeEnvironmentGroupSavedIdentity(const void* object,const unsigned int groupHand[5],
        unsigned int identityGeneration,const void* container,const char* groupSID,
        const char* instanceID,bool complete) {
    if (!savedGroundLockReady) return;
    SavedGroundLockGuard guard;
    if (!nativeGroupSavedAliases.active || nativeGroupSavedAliases.rejected) return;
    bool staged=false;
    try {
        staged=stageNativeGroupSavedIdentitySeh(object,groupHand,identityGeneration,
            container,groupSID,instanceID,complete);
    } catch (...) {}
    if (!staged) nativeGroupSavedAliases.rejected=true;
}
void confirmNativeEnvironmentGroupSavedContainer(const void* container,const char* savedFileLeaf,
        bool saveSucceeded) {
    if (!savedGroundLockReady) return;
    SavedGroundLockGuard guard;
    if (!nativeGroupSavedAliases.active || nativeGroupSavedAliases.rejected) return;
    bool confirmed=false;
    try { confirmed=confirmNativeGroupSavedContainerSeh(container,savedFileLeaf,saveSucceeded); }
    catch (...) {}
    if (!confirmed) nativeGroupSavedAliases.rejected=true;
}
bool sealNativeEnvironmentGroupSavedAliases(GameWorld* world) {
    if (!savedGroundLockReady) return false;
    SavedGroundLockGuard guard;
    bool complete=false;
    try {
        complete=world==nativeGroupSavedAliases.world && nativeGroupSavedAliasSetMatches(true);
    } catch (...) {}
    if (!complete) {
        if (nativeGroupSavedAliases.active) nativeGroupSavedAliases.rejected=true;
        return false;
    }
    // Every fallible/native read and the entire uniqueness pass precede promotion.
    // The lock excludes registry edits; firstTime, hands, SID and factory stay provenance.
    for (unsigned int i=0;i<nativeGroupSourceCount;++i) {
        NativeEnvironmentGroupRecord& row=nativeGroupSources[i];
        if (!row.object) continue;
        memcpy(row.source.sourceName,row.savedIdentity.sourceName,sizeof(row.source.sourceName));
        memcpy(row.source.instanceID,row.savedIdentity.instanceID,sizeof(row.source.instanceID));
        memset(&row.source.placement,0,sizeof(row.source.placement));
        row.source.complete=true;
    }
    // Reset invalidates the epoch before taking this lock. Old-scoped records
    // cannot certify that new epoch, even if reset crossed the allocation-free copy.
    if (nativeGroupSavedAliases.generation!=groundItemIdentityGeneration() ||
        nativeGroupSavedAliases.revision!=nativeEnvironmentGroupSourceRevision() ||
        nativeGroupSavedAliases.count!=nativeGroupSourceCount) {
        nativeGroupSavedAliases.rejected=true;return false;
    }
    publishNativeGroupSourceChange();
    clearNativeGroupSavedAliases();
    return true;
}
bool readNativeEnvironmentGroupChild(GameWorld* world,const NativeEnvironmentGroupSource& source,
        NativeEnvironmentGroupChildState* out,bool* hasChild) {
    if (out) memset(out,0,sizeof(*out));
    if (hasChild) *hasChild=false;
    if (!out || !hasChild) return false;
    bool read=false;
    try { read=readNativeGroupChildSeh(world,source,out,hasChild); } catch (...) {}
    if (!read) { memset(out,0,sizeof(*out));*hasChild=false; }
    return read;
}
bool captureNativeEnvironmentGroups(GameWorld* world,std::vector<NativeEnvironmentGroupRead>& out) {
#ifdef KENSHICOOP_HARNESS
    NativeGroupReadTraceScope trace;
#endif
    out.clear();
    if (NG_READ_TEST("capture.world_missing",!world) ||
        NG_READ_TEST("capture.saved_lock_unready",!savedGroundLockReady) ||
        NG_READ_TEST("capture.factory_hook_unready",!savedFactoryProcessInstalled) ||
        NG_READ_TEST("capture.epoch_unarmed",!nativeGroupEpochArmed) ||
        NG_READ_TEST("capture.observation_unready",!nativeGroupObservationReady()) ||
        NG_READ_TEST("capture.factory_missing",!world->theFactory) ||
        NG_READ_TEST("capture.borrowed_capacity",!reapNativeBorrowed())) return false;
    static GroundItemRow rows[coop::ENVIRONMENT_ITEMS_MAX];
    GroundItemCensusStatus census;
    const unsigned int n=NG_READ_TEST("capture.initial_census",
        captureLoadedEnvironmentItemCandidates(world,rows,coop::ENVIRONMENT_ITEMS_MAX,&census));
    if (NG_READ_TEST("capture.census_incomplete",!census.complete) ||
        NG_READ_TEST("capture.census_overflow",census.overflow) ||
        NG_READ_TEST("capture.census_unresolved",census.unresolved) ||
        NG_READ_TEST("capture.census_fault",census.fault) ||
        NG_READ_TEST("capture.census_unavailable",census.unavailable) ||
        NG_READ_TEST("capture.census_capacity",n>=coop::ENVIRONMENT_ITEMS_MAX)) return false;
    std::vector<NativeEnvironmentGroupSource> sources;
    std::vector<RootObjectBase*> excluded;
    unsigned int generation=0,count=0;
    u64 revision=0;
    {
        SavedGroundLockGuard guard;
        reapNativeGroupSources();
        if (NG_READ_TEST("capture.source_overflow",nativeGroupSourceOverflow) ||
            NG_READ_TEST("capture.borrowed_overflow",nativeBorrowedOverflow) ||
            NG_READ_TEST("capture.borrowed_count_cap",nativeBorrowedCount>=coop::ENVIRONMENT_ITEMS_MAX)) return false;
        generation=groundItemIdentityGeneration();count=nativeGroupSourceCount;
        if (NG_READ_TEST("capture.source_count_cap",count>coop::ENVIRONMENT_ITEMS_MAX)) return false;
        sources.reserve(count);
        excluded.reserve(count);
        // Resolve each census child once, not once for every observed group.
        // This index lives only for this capture; the closing census and live
        // ownership/membership checks below still certify the complete result.
        static const void* playerOwnedChildGroups[coop::ENVIRONMENT_ITEMS_MAX];
        unsigned int playerOwnedChildGroupCount=0;
        for (unsigned int j=0;j<n;++j) {
            NG_READ_HAND(rows[j].hand,false);
            RootObject* object=NG_READ_TEST("capture.ownership_resolve_child",resolveObjectByHand(rows[j].hand));
            if (NG_READ_TEST("capture.ownership_child_missing",!object) ||
                NG_READ_TEST("capture.ownership_child_not_item",!object->typeIsAnItem())) return false;
            Item* item=static_cast<Item*>(object);
            const void* memberGroup=0;
            if (NG_READ_TEST("capture.ownership_item_group_read",!readNativeItemGroup(item,&memberGroup))) return false;
            if (memberGroup && NG_READ_TEST("capture.child_ownership",nativePlayerOwnedChild(world,item)))
                playerOwnedChildGroups[playerOwnedChildGroupCount++]=memberGroup;
        }
        std::sort(playerOwnedChildGroups,playerOwnedChildGroups+playerOwnedChildGroupCount,
            std::less<const void*>());
        for (unsigned int i=0;i<count;++i) {
            const NativeEnvironmentGroupRecord& row=nativeGroupSources[i];
            if (!row.object) continue;
            NG_READ_SOURCE(row.source);
            if (NG_READ_TEST("capture.source_hand_resolution",!nativeGroupHandResolves(row.source.groupHand,row.object))) return false;
            bool ownershipComplete=false;
            bool playerOwned=NG_READ_TEST("capture.group_ownership",
                nativePlayerOwnedGroup(world,row.object,row.source,&ownershipComplete));
            if (NG_READ_TEST("capture.group_ownership_incomplete",!ownershipComplete)) return false;
            if (!playerOwned)
                playerOwned=std::binary_search(playerOwnedChildGroups,
                    playerOwnedChildGroups+playerOwnedChildGroupCount,
                    static_cast<const void*>(row.object),std::less<const void*>());
            if (playerOwned) { excluded.push_back(row.object);continue; }
            if (NG_READ_TEST("capture.source_incomplete",!row.source.complete) ||
                NG_READ_TEST("capture.source_identity_invalid",!nativeGroupSourceIdentityValid(row.source)) ||
                NG_READ_TEST("capture.source_generation_changed",row.source.identityGeneration!=generation)) return false;
            sources.push_back(row.source);
        }
        revision=nativeEnvironmentGroupSourceRevision();
    }
    try {
        std::vector<NativeEnvironmentGroupRead> reads;
        reads.reserve(sources.size());
        for (size_t i=0;i<sources.size();++i) {
            NativeEnvironmentGroupRead read={};
            // Reuse only this invocation's complete bounded census. Each native
            // read still checks live handles, member state and capsule ownership.
            if (!readNativeGroupReadSeh(world,sources[i],&read,rows,n)) return false;
            for (size_t j=0;j<reads.size();++j)
                if (NG_READ_TEST("capture.duplicate_saved_identity",
                    sameNativeGroupIdentity(read.source,reads[j].source))) return false;
            reads.push_back(read);
        }
        static GroundItemRow confirmed[coop::ENVIRONMENT_ITEMS_MAX];
        GroundItemCensusStatus finalCensus;
        const unsigned int finalCount=NG_READ_TEST("capture.final_census",
            captureLoadedEnvironmentItemCandidates(world,confirmed,coop::ENVIRONMENT_ITEMS_MAX,&finalCensus));
        if (NG_READ_TEST("closure.census_incomplete",!finalCensus.complete) ||
            NG_READ_TEST("closure.census_overflow",finalCensus.overflow) ||
            NG_READ_TEST("closure.census_unresolved",finalCensus.unresolved) ||
            NG_READ_TEST("closure.census_fault",finalCensus.fault) ||
            NG_READ_TEST("closure.census_unavailable",finalCensus.unavailable) ||
            NG_READ_TEST("closure.census_count_changed",finalCount!=n) ||
            NG_READ_TEST("closure.active_zones_changed",finalCensus.activeZones!=census.activeZones) ||
            NG_READ_TEST("closure.loaded_zones_changed",finalCensus.loadedZones!=census.loadedZones) ||
            NG_READ_TEST("closure.loading_zones_changed",finalCensus.loadingZones!=census.loadingZones) ||
            NG_READ_TEST("closure.no_content_zones_changed",finalCensus.noContentZones!=census.noContentZones) ||
            NG_READ_TEST("closure.registry_items_changed",finalCensus.registryItems!=census.registryItems) ||
            NG_READ_TEST("closure.ground_items_changed",finalCensus.groundItems!=census.groundItems) ||
            NG_READ_TEST("closure.not_ground_changed",finalCensus.notGround!=census.notGround) ||
            NG_READ_TEST("closure.inventory_items_changed",finalCensus.inventoryItems!=census.inventoryItems) ||
            NG_READ_TEST("closure.equipped_items_changed",finalCensus.equippedItems!=census.equippedItems)) return false;
        for (unsigned int i=0;i<n;++i) {
            const GroundItemRow& before=rows[i];
            const GroundItemRow& after=confirmed[i];
            NG_READ_HAND(before.hand,false);
            if (NG_READ_TEST("closure.census_hand_changed",memcmp(before.hand,after.hand,20)) ||
                NG_READ_TEST("closure.census_zone_x_changed",before.zoneX!=after.zoneX) ||
                NG_READ_TEST("closure.census_zone_y_changed",before.zoneY!=after.zoneY) ||
                NG_READ_TEST("closure.census_floor_changed",before.floor!=after.floor) ||
                NG_READ_TEST("closure.census_x_changed",before.x!=after.x) ||
                NG_READ_TEST("closure.census_y_changed",before.y!=after.y) ||
                NG_READ_TEST("closure.census_z_changed",before.z!=after.z) ||
                NG_READ_TEST("closure.census_on_ground_changed",before.nativeOnGround!=after.nativeOnGround)) return false;
        }
        const unsigned int empty[5]={0};
        for (size_t i=0;i<reads.size();++i) {
            NG_READ_SOURCE(sources[i]);
            RootObjectBase* group=NG_READ_TEST("closure.resolve_group",observedNativeGroup(sources[i],0));
            const unsigned int* childHand=reads[i].hasChild?reads[i].child.hand:empty;
            unsigned int room[5]={0};
            NG_READ_HAND(childHand,true);
            if (NG_READ_TEST("closure.group_missing",!group) ||
                NG_READ_TEST("closure.group_player_owned_or_unreadable",nativePlayerOwnedGroup(world,group,sources[i])) ||
                !readNativeGroupRoom(group,room)) return false;
            NG_READ_ROOMS(room,reads[i].insideBuilding);
            if (NG_READ_TEST("closure.group_room_changed",memcmp(room,reads[i].insideBuilding,20)) ||
                NG_READ_TEST("closure.child_safety",!environmentObservedGroupChildReadSafe(world,sources[i],childHand))) return false;
            if (!reads[i].hasChild) continue;
            RootObject* current=resolveObjectByHand(childHand);
            NativeEnvironmentGroupChildState actual;
            if (NG_READ_TEST("closure.child_missing",!current) ||
                NG_READ_TEST("closure.child_type",current->getDataType()!=ITEM) ||
                NG_READ_TEST("closure.child_not_item",!current->typeIsAnItem()) ||
                NG_READ_TEST("closure.child_state",!readEnvironmentGroupChildState(static_cast<Item*>(current),&actual)) ||
                NG_READ_TEST("closure.child_state_changed",!sameGroupChild(actual,reads[i].child))) return false;
        }
        // Every current group child in the complete loaded item census must
        // correspond to one of these exact factory results.
        for (unsigned int i=0;i<n;++i) {
#ifdef KENSHICOOP_HARNESS
            NativeEnvironmentGroupSource unknown={};
            NG_READ_SOURCE(unknown);
#endif
            NG_READ_HAND(confirmed[i].hand,false);
            RootObject* object=NG_READ_TEST("closure.coverage_resolve_child",resolveObjectByHand(confirmed[i].hand));
            if (NG_READ_TEST("closure.coverage_child_missing",!object) ||
                NG_READ_TEST("closure.coverage_child_not_item",!object->typeIsAnItem())) return false;
            Item* item=static_cast<Item*>(object);
            const void* memberGroup=0;
            if (NG_READ_TEST("closure.coverage_item_group_read",!readNativeItemGroup(item,&memberGroup))) return false;
            if (!memberGroup) continue;
            if (nativePlayerOwnedChild(world,item)) continue;
            bool playerGroup=false;
            for (size_t j=0;j<excluded.size();++j)
                if (memberGroup==static_cast<const void*>(excluded[j])) {
                    playerGroup=true;break;
                }
            if (playerGroup) continue;
            NativeEnvironmentGroupSource source={};
            if (NG_READ_TEST("closure.coverage_source_read",!readNativeEnvironmentGroupSource(memberGroup,&source))) return false;
            NG_READ_SOURCE(source);
            NG_READ_HAND(confirmed[i].hand,true);
            bool matched=false;
            for (size_t j=0;j<reads.size();++j)
                if (sameNativeSource(source,reads[j].source) && reads[j].hasChild &&
                    !memcmp(confirmed[i].hand,reads[j].child.hand,20)) { matched=true;break; }
            if (NG_READ_TEST("closure.group_child_not_covered",!matched)) return false;
        }
        if (NG_READ_TEST("closure.identity_generation_changed",groundItemIdentityGeneration()!=generation) ||
            NG_READ_TEST("closure.source_count_changed",nativeGroupSourceCount!=count) ||
            NG_READ_TEST("closure.source_revision_changed",nativeEnvironmentGroupSourceRevision()!=revision) ||
            NG_READ_TEST("closure.source_overflow",nativeGroupSourceOverflow) ||
            NG_READ_TEST("closure.factory_work_pending",!world->theFactory->todoList.empty()) ||
            NG_READ_TEST("closure.system_messages_pending",!world->sysMessageList.empty())) return false;
        out.swap(reads);
#ifdef KENSHICOOP_HARNESS
        trace.complete=true;
#endif
        return true;
    } catch (...) { out.clear();return false; }
}
#undef NG_READ_TEST
#undef NG_READ_NULL
#undef NG_READ_FAIL
#undef NG_READ_SOURCE
#undef NG_READ_HAND
#undef NG_READ_ROOMS
bool readNativeEnvironmentGroupByIdentity(GameWorld* world,const char* sourceName,
        const char* instanceID,const char* groupSID,const EnvironmentGroupPlacement& placement,
        NativeEnvironmentGroupRead* out) {
    if (out) memset(out,0,sizeof(*out));
    if (!world || !out || !sourceName || !instanceID || !groupSID || !sourceName[0] ||
        !instanceID[0] || !groupSID[0] || !memchr(sourceName,0,128) ||
        !memchr(instanceID,0,128) || !memchr(groupSID,0,128) ||
        !environment::groupPlacementValid(placement) ||
        !savedGroundLockReady || !savedFactoryProcessInstalled ||
        !nativeGroupEpochArmed || !nativeGroupObservationReady() ||
        !world->theFactory || !world->theFactory->todoList.empty() ||
        !world->sysMessageList.empty() || !reapNativeBorrowed()) return false;
    NativeEnvironmentGroupSource selected={};
    RootObjectBase* object=0;
    unsigned int count=0,generation=0,matches=0,index=0;
    u64 revision=0;
    {
        SavedGroundLockGuard guard;
        reapNativeGroupSources();
        if (nativeGroupSourceOverflow || nativeBorrowedOverflow) return false;
        generation=groundItemIdentityGeneration();
        count=nativeGroupSourceCount;
        revision=nativeEnvironmentGroupSourceRevision();
        for (unsigned int i=0;i<count;++i) {
            const NativeEnvironmentGroupRecord& row=nativeGroupSources[i];
            if (!row.object) continue;
            if (!nativeGroupSourceIdentityValid(row.source)) return false;
            if (strcmp(row.source.sourceName,sourceName) ||
                strcmp(row.source.instanceID,instanceID) ||
                strcmp(row.source.groupSID,groupSID) ||
                environment::compareGroupPlacement(row.source.placement,placement)) continue;
            if (++matches!=1 || !row.source.complete ||
                row.source.identityGeneration!=generation ||
                !nativeGroupHandResolves(row.source.groupHand,row.object) ||
                !nativeGroupSourceMatches(row.object,row.source) ||
                nativePlayerOwnedGroup(world,row.object,row.source)) return false;
            selected=row.source;object=row.object;index=i;
        }
    }
    bool read=false;
    try { read=matches==1 && readNativeGroupReadSeh(world,selected,out); }
    catch (...) { read=false; }
    if (!read) {
        memset(out,0,sizeof(*out));return false;
    }
    {
        unsigned int room[5]={0};
        if (!readNativeGroupRoom(object,room) || memcmp(room,out->insideBuilding,20)) {
            memset(out,0,sizeof(*out));return false;
        }
        SavedGroundLockGuard guard;
        if (groundItemIdentityGeneration()!=generation ||
            nativeGroupSourceCount!=count || nativeEnvironmentGroupSourceRevision()!=revision ||
            nativeGroupSourceOverflow || nativeBorrowedOverflow ||
            index>=nativeGroupSourceCount || nativeGroupSources[index].object!=object ||
            !sameNativeSource(nativeGroupSources[index].source,selected) ||
            !nativeGroupSourceMatches(object,selected) ||
            nativePlayerOwnedGroup(world,object,selected) ||
            !world->theFactory->todoList.empty() || !world->sysMessageList.empty()) {
            memset(out,0,sizeof(*out));return false;
        }
    }
    return true;
}
bool reconcileNativeEnvironmentGroupChild(GameWorld* world,const NativeEnvironmentGroupSource& source,
        const unsigned int expected[5],const NativeEnvironmentGroupChildState* wanted,unsigned int out[5]) {
    if (!out) return false;
    memset(out,0,20);
    bool reconciled=false;
    try { reconciled=reconcileNativeGroupChildSeh(world,source,expected,wanted,0,out); } catch (...) {}
    if (!reconciled) {
        memset(out,0,20);
        coop::logLine("[environment-native] GROUP-RECONCILE result=failed ack=0");
    }
    return reconciled;
}
bool reconcileAuthoritativeNativeEnvironmentGroup(GameWorld* world,
        const NativeEnvironmentGroupSource& source,const unsigned int expected[5],
        const NativeEnvironmentGroupChildState* wanted,float respawnTime,unsigned int out[5]) {
#ifdef KENSHICOOP_HARNESS
    NativeGroupReadTraceScope trace(&source,expected);
#endif
    if (!out) return false;
    memset(out,0,20);
    if (!_finite(respawnTime) || (wanted && wanted->state.group.present)) {
#ifdef KENSHICOOP_HARNESS
        nativeGroupReadStage(!_finite(respawnTime)?"adapter.deadline_nonfinite":"adapter.child_group_descriptor");
        nativeGroupReadRejected();
#endif
        return false;
    }
    bool reconciled=false;
    try { reconciled=reconcileNativeGroupChildSeh(world,source,expected,wanted,&respawnTime,out); }
    catch (...) {
#ifdef KENSHICOOP_HARNESS
        trace.trace.cppException=true;
#endif
    }
    if (!reconciled) memset(out,0,20);
#ifdef KENSHICOOP_HARNESS
    trace.complete=reconciled;
#endif
    return reconciled;
}
bool nativeEnvironmentGroupChildPending(const NativeEnvironmentGroupSource& source) {
    __try {
        unsigned int index=0;
        RootObjectBase* group=observedNativeGroup(source,&index);
        if (!group || (group->owner && group->owner->isPlayer)) return false;
        const NativeGroupRecovery& recovery=nativeGroupRecovery[index];
        if (recovery.retirementPending)
            return recovery.failed && recovery.world && recovery.group==group &&
                sameNativeSource(source,recovery.source) && recovery.retiring &&
                recovery.original && recovery.desired && recovery.original->hasChild &&
                !memcmp(recovery.retiringHand,recovery.original->child.hand,20);
        if (!recovery.pending || !recovery.original || !recovery.desired ||
            recovery.group!=group || !sameNativeSource(source,recovery.source) ||
            !recovery.desired->activationIssued || !observedLoadedNativeChild(group,*recovery.desired)) return false;
        RootObject* object=resolveObjectByHand(recovery.desired->loadedHand);
        NativeEnvironmentGroupChildState actual;
        return object && !(object->owner && object->owner->isPlayer) &&
            readEnvironmentGroupChildState(static_cast<Item*>(object),&actual) &&
            sameGroupChild(actual,recovery.desired->child);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
#ifdef KENSHICOOP_HARNESS
static bool observeNativeEnvironmentGroupEmptyPendingImpl(GameWorld* world,const NativeEnvironmentGroupSource& source,
        const unsigned int expected[5],const EnvironmentItemObject& desired) {
        unsigned int index=0;
        RootObjectBase* group=observedNativeGroup(source,&index);
        if (!world || !expected || !(expected[3]|expected[4]) || !group ||
            !nativeEnvironmentGroupChildPending(source)) return false;
        const NativeGroupRecovery& recovery=nativeGroupRecovery[index];
        if (!recovery.retirementPending || !recovery.failed || recovery.world!=world ||
            recovery.group!=group || !sameNativeSource(source,recovery.source) ||
            !recovery.authoritative || recovery.wantedPresent || !recovery.retiring ||
            !recovery.original || !recovery.original->hasChild || !recovery.desired ||
            recovery.desired->hasChild ||
            (recovery.desired->loadAttempted && !recovery.emptyHandoffLoaded) ||
            memcmp(expected,recovery.expected,20) || memcmp(expected,recovery.retiringHand,20) ||
            memcmp(expected,recovery.original->child.hand,20) ||
            !desired.group.present || desired.group.occupied ||
            strcmp(desired.group.source,source.sourceName) || strcmp(desired.group.instance,source.instanceID) ||
            strcmp(desired.group.sid,source.groupSID) ||
            !environment::groupPlacementValid(desired.group.placement) ||
            environment::compareGroupPlacement(desired.group.placement,source.placement) ||
            recovery.respawnTime!=desired.group.respawnTime) return false;
        // Pending describes the retained adapter operation, not just the native
        // kill queue. After native disposal but before normal finalization, a
        // loaded capsule still needs fresh full membership/pose/clock proof.
        NativeGroupCapsule& capsule=*recovery.desired;
        const bool queued=world->getIsInKillList(recovery.retiring);
        if (!queued && !capsule.loadAttempted) return false;
        if (!capsule.save.get() || capsule.save->dataSource!=&capsule.source || !capsule.save->instance ||
            capsule.source.name!=source.sourceName) return false;
        GameData* state=findNativeGroupState(capsule.save.get());
        if (!state || state->type!=ITEM_PLACEMENT_GROUP ||
            state->getSourceContainer()!=&capsule.source || !state->instances.empty()) return false;
        if (capsule.loadAttempted) {
            const unsigned int empty[5]={0};
            NativeEnvironmentGroupRead actual={};
            if (!nativeCapsuleEnvelopeOwned(capsule,source) ||
                capsule.activationIssued || capsule.loadedObject || memcmp(capsule.loadedHand,empty,20) ||
                resolveObjectByHand(expected) ||
                !readNativeGroupReadSeh(world,source,&actual) || actual.hasChild ||
                actual.respawnTime!=desired.group.respawnTime ||
                actual.x!=desired.group.x || actual.y!=desired.group.y || actual.z!=desired.group.z ||
                actual.rotationW!=desired.group.rotationW || actual.rotationX!=desired.group.rotationX ||
                actual.rotationY!=desired.group.rotationY || actual.rotationZ!=desired.group.rotationZ ||
                observedNativeGroup(source,0)!=group || resolveObjectByHand(expected) ||
                world->getIsInKillList(recovery.retiring)!=queued ||
                !retainedNativeOwnersCurrent(world,recovery.original->child) ||
                !environmentObservedGroupChildReadSafe(world,source,empty) ||
                (!queued && !environmentObservedGroupChildSafe(world,source,empty))) return false;
        }
        const auto deadline=state->fdata.find("respawn time");
        const Ogre::Vector3& p=capsule.save->instance->pos;
        const Ogre::Quaternion& q=capsule.save->instance->rot;
        const bool closed=deadline!=state->fdata.end() && _finite(deadline->second) &&
            deadline->second==desired.group.respawnTime &&
            p.x==desired.group.x && p.y==desired.group.y && p.z==desired.group.z &&
            q.w==desired.group.rotationW && q.x==desired.group.rotationX &&
            q.y==desired.group.rotationY && q.z==desired.group.rotationZ;
        if (closed && !queued) {
            static unsigned int witnessed=0;
            if (witnessed<8) {
                ++witnessed;
                logNativeGroupRetirement("adapter_pending_native_closed",expected,0,
                    "loaded_empty_capsule_fresh_membership_pose_clock_safe");
            }
        }
        return closed;
}
static bool observeNativeEnvironmentGroupEmptyPendingSeh(GameWorld* world,const NativeEnvironmentGroupSource& source,
        const unsigned int expected[5],const EnvironmentItemObject& desired) {
    __try { return observeNativeEnvironmentGroupEmptyPendingImpl(world,source,expected,desired); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool observeNativeEnvironmentGroupEmptyPending(GameWorld* world,const NativeEnvironmentGroupSource& source,
        const unsigned int expected[5],const EnvironmentItemObject& desired) {
    try { return observeNativeEnvironmentGroupEmptyPendingSeh(world,source,expected,desired); }
    catch (...) { return false; }
}
static bool observeNativeEnvironmentGroupEmptyCompleteImpl(GameWorld* world,const EnvironmentItemObject& original,
        const unsigned int expected[5],const EnvironmentItemObject& desired) {
    if (!world || !world->theFactory || !expected || !(expected[3]|expected[4]) ||
        !savedGroundLockReady || !nativeGroupEpochArmed || !savedFactoryProcessInstalled ||
        !nativeGroupObservationReady() || nativeGroupSourceOverflow || nativeBorrowedOverflow ||
        nativeGroupSourceCount>coop::ENVIRONMENT_ITEMS_MAX ||
        !world->theFactory->todoList.empty() || !world->sysMessageList.empty() ||
        !environment::pickupSourceValid(original) || !original.group.present || !original.group.occupied ||
        !environment::valid(desired) || !desired.group.present || desired.group.occupied ||
        !environment::sameGroupKey(original.group,desired.group)) return false;
    const unsigned int generation=groundItemIdentityGeneration();
    const unsigned int count=nativeGroupSourceCount;
    const u64 revision=nativeEnvironmentGroupSourceRevision();
    const u64 origin=environmentOriginRevision();
    unsigned int index=0,matches=0;
    // Inspection must neither reap a recovery/capsule nor invalidate a source.
    // Locate the exact still-registered original binding; ambiguity fails closed.
    for (unsigned int i=0;i<count;++i) {
        const NativeEnvironmentGroupRecord& row=nativeGroupSources[i];
        if (!row.object) continue;
        if (!nativeGroupSourceIdentityValid(row.source)) return false;
        if (strcmp(row.source.sourceName,original.group.source) ||
            strcmp(row.source.instanceID,original.group.instance) ||
            strcmp(row.source.groupSID,original.group.sid) ||
            environment::compareGroupPlacement(row.source.placement,original.group.placement)) continue;
        if (++matches!=1 || !row.source.complete || row.source.identityGeneration!=generation ||
            row.factory!=world->theFactory || !nativeGroupSourceMatches(row.object,row.source)) return false;
        index=i;
    }
    if (matches!=1) return false;
    const NativeEnvironmentGroupRecord& record=nativeGroupSources[index];
    const NativeEnvironmentGroupSource source=record.source;
    RootObjectBase* const group=record.object;
    const NativeGroupRecovery& recovery=nativeGroupRecovery[index];
    if (nativeGroupMutationUnresolvedSeh(world,source) || !recovery.emptyComplete ||
        recovery.world!=world || recovery.group!=group || !sameNativeSource(recovery.source,source) ||
        !recovery.authoritative || recovery.wantedPresent || !recovery.retiring ||
        !recovery.live || recovery.live->hasChild || !recovery.live->loadAttempted ||
        recovery.live->activationIssued || recovery.live->loadedObject ||
        recovery.respawnTime!=desired.group.respawnTime ||
        recovery.emptyCompleteOriginalRespawn!=original.group.respawnTime ||
        memcmp(expected,recovery.expected,20) || memcmp(expected,recovery.retiringHand,20) ||
        memcmp(expected,recovery.emptyCompleteChild.hand,20)) return false;
    const unsigned int empty[5]={0};
    if (memcmp(recovery.live->loadedHand,empty,20) || resolveObjectByHand(expected) ||
        world->getIsInKillList(recovery.retiring) ||
        !retainedNativeOwnersCurrent(world,recovery.emptyCompleteChild)) return false;
    // The genuine consumed child's scalars survive prior rollback-base restoration.
    // Parent/owner anchors are cross-peer descriptors, not native handle authority.
    EnvironmentItemObject before=original,consumed=recovery.emptyCompleteChild.state;
    before.id=consumed.id=0;
    memset(&before.group,0,sizeof(before.group));
    memset(&before.parent,0,sizeof(before.parent));memset(&consumed.parent,0,sizeof(consumed.parent));
    memset(&before.properOwner,0,sizeof(before.properOwner));memset(&consumed.properOwner,0,sizeof(consumed.properOwner));
    memset(&before.persistentOwner,0,sizeof(before.persistentOwner));memset(&consumed.persistentOwner,0,sizeof(consumed.persistentOwner));
    if (!environment::sameNative(before,consumed)) return false;
    NativeGroupCapsule& live=*recovery.live;
    NativeEnvironmentGroupRead loaded={};
    if (!live.save.get() || live.save->dataSource!=&live.source ||
        live.source.name!=source.sourceName || !nativeCapsuleEnvelopeOwned(live,source) ||
        !nativeCapsuleClockAndPose(live,&loaded)) return false;
    GameData* liveState=nativeCapsuleGroup(live);
    if (!liveState || !liveState->instances.empty()) return false;
    // A fresh genuine native save + complete current membership census closes the
    // retained receipt. Never reuse its empty bytes as the live native read.
    unsigned int room[5]={0},closingRoom[5]={0};
    bool ownershipComplete=false;
    if (!readNativeGroupRoom(group,room) || !sameNativeGroupLink(room,recovery.emptyCompleteChild.parent) ||
        nativePlayerOwnedGroup(world,group,source,&ownershipComplete) || !ownershipComplete) return false;
    NativeGroupCapsule fresh;fresh.source.setName(source.sourceName);
    fresh.placement=source.placement;
    GameData* collection=fresh.source.createNewData(INSTANCE_COLLECTION,"0-buildinglist","");
    GameSaveState* saved=0;NativeEnvironmentGroupSaveWitness witness={};
    if (!collection || !serialiseNativeEnvironmentGroup(group,&fresh.source,collection,&saved,&witness)) return false;
    fresh.save.reset(saved);
    bool present=false;NativeEnvironmentGroupChildState child={};
    NativeEnvironmentGroupRead actual={};
    if (!fresh.save.get() || fresh.save->dataSource!=&fresh.source ||
        fresh.save->baseData!=recordBySid(world,source.groupSID) ||
        !nativeCapsuleEnvelopeOwned(fresh,source) ||
        !nativeGroupSavedMembership(world,group,witness,&child,&present) || present ||
        !nativeCapsuleClockAndPose(fresh,&actual)) return false;
    GameData* state=nativeCapsuleGroup(fresh);
    hand savedRoom;
    static const std::string insideField("isInsideBuilding");
    if (!state || !state->instances.empty()) return false;
    unsigned int savedWords[5]={0};
    if (state->getHandle(savedRoom,insideField) && !savedRoom.isNull()) {
        savedWords[0]=(unsigned int)savedRoom.type;savedWords[1]=savedRoom.container;
        savedWords[2]=savedRoom.containerSerial;savedWords[3]=savedRoom.index;savedWords[4]=savedRoom.serial;
    }
    double hours=0;
    if (memcmp(room,savedWords,20) || !readGameClock(world,&hours,0) || !_finite(hours) ||
        !(desired.group.respawnTime>hours) ||
        loaded.respawnTime!=desired.group.respawnTime || actual.respawnTime!=desired.group.respawnTime ||
        loaded.x!=desired.group.x || actual.x!=desired.group.x ||
        loaded.y!=desired.group.y || actual.y!=desired.group.y ||
        loaded.z!=desired.group.z || actual.z!=desired.group.z ||
        loaded.rotationW!=desired.group.rotationW || actual.rotationW!=desired.group.rotationW ||
        loaded.rotationX!=desired.group.rotationX || actual.rotationX!=desired.group.rotationX ||
        loaded.rotationY!=desired.group.rotationY || actual.rotationY!=desired.group.rotationY ||
        loaded.rotationZ!=desired.group.rotationZ || actual.rotationZ!=desired.group.rotationZ) return false;
    return generation==groundItemIdentityGeneration() && origin==environmentOriginRevision() &&
        count==nativeGroupSourceCount && revision==nativeEnvironmentGroupSourceRevision() &&
        record.object==group && sameNativeSource(record.source,source) &&
        nativeGroupSourceMatches(group,source) && !nativeGroupMutationUnresolvedSeh(world,source) &&
        recovery.emptyComplete && recovery.live==&live &&
        !resolveObjectByHand(expected) && !world->getIsInKillList(recovery.retiring) &&
        readNativeGroupRoom(group,closingRoom) && !memcmp(room,closingRoom,20) &&
        world->theFactory->todoList.empty() && world->sysMessageList.empty();
}
static bool observeNativeEnvironmentGroupEmptyCompleteSeh(GameWorld* world,const EnvironmentItemObject& original,
        const unsigned int expected[5],const EnvironmentItemObject& desired) {
    __try { return observeNativeEnvironmentGroupEmptyCompleteImpl(world,original,expected,desired); }
    __except(GetExceptionCode()==0xe06d7363 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool observeNativeEnvironmentGroupEmptyComplete(GameWorld* world,const EnvironmentItemObject& original,
        const unsigned int expected[5],const EnvironmentItemObject& desired) {
    if (!savedGroundLockReady) return false;
    try {
        SavedGroundLockGuard guard;
        return observeNativeEnvironmentGroupEmptyCompleteSeh(world,original,expected,desired);
    } catch (...) { return false; }
}
#endif
bool nativeEnvironmentGroupMutationUnresolved(GameWorld* world,const NativeEnvironmentGroupSource& source) {
    if (!savedGroundLockReady) return true;
    try {
        SavedGroundLockGuard guard;
        // Native faults return through the inner SEH frame so this lock is released.
        return nativeGroupMutationUnresolvedSeh(world,source);
    } catch (...) { return true; }
}
bool readNativeEnvironmentGroupSource(const void* opaqueGroup,NativeEnvironmentGroupSource* out) {
    if (!out) return false;
    memset(out,0,sizeof(*out));
    if (!opaqueGroup || !savedGroundLockReady) return false;
    SavedGroundLockGuard guard;
    // As in observedNativeGroup, validate this source without a global sweep;
    // the capture/registration boundaries own registry retirement.
    if (nativeGroupSourceOverflow) return false;
    for (unsigned int i=0;i<nativeGroupSourceCount;++i) {
        NativeEnvironmentGroupRecord& record=nativeGroupSources[i];
        if (!record.object) continue;
        if (opaqueGroup!=record.object) continue; // Comparison only, never a cast.
        if (!record.source.complete ||
            record.source.identityGeneration!=groundItemIdentityGeneration()) return false;
        if (!nativeGroupSourceMatches(record.object,record.source)) {
            record.source.complete=false; // Unregister/rekey/reuse cannot revive it.
            record.producerComplete=false;
            publishNativeGroupSourceChange();
            return false;
        }
        if (record.source.identityGeneration!=groundItemIdentityGeneration()) return false;
        *out=record.source;
        return true;
    }
    return false;
}

// Called by the one existing raw Item-load detour, never a competing detour.
// A token identifies this exact nested native invocation, not an Item lifetime.
unsigned int beginRawLoadedGroundItemInput(Item* item,GameDataContainer* source,GameData* state) {
    observeNativeGroupLoadBegin(item,source,state);
    if (!item || !savedGroundLockReady || !environmentItemHooksReady()) return 0;
    RawLoadedGroundInput input={0};
    input.object=item;
    input.generation=groundItemIdentityGeneration();
    input.stateType=-1;
    RootObject* object=static_cast<RootObject*>(item);
    input.inputRegistered=readObjectHand(object,input.inputHand) &&
        resolveObjectByHand(input.inputHand)==object;
    const bool captured=snapshotRawLoadedGroundInput(item,source,state,&input);
    SavedGroundLockGuard guard;
    if (input.generation!=groundItemIdentityGeneration()) return 0;
    if (input.inputRegistered) {
        SavedGroundKey key;memcpy(key.hand,input.inputHand,sizeof(key.hand));
        std::map<SavedGroundKey,RawLoadedGroundInput>::iterator previous=rawLoadedGroundInputs.find(key);
        if (previous!=rawLoadedGroundInputs.end() && previous->second.object==item &&
            previous->second.generation==input.generation) rawLoadedGroundInputs.erase(previous);
    } else {
        // An unreadable current hand cannot justify retaining an older input
        // for this physical address. Discard only; never transfer identity.
        std::map<SavedGroundKey,RawLoadedGroundInput>::iterator previous=rawLoadedGroundInputs.begin();
        while (previous!=rawLoadedGroundInputs.end()) {
            if (previous->second.object==item) rawLoadedGroundInputs.erase(previous++);
            else ++previous;
        }
    }
    // A new native load invalidates the old observation even if this input is
    // unreadable or exceeds a bound. Never fall back to the old input's identity.
    if (!captured) {
        logRawLoadedGroundInput("RESULT","input-template-unavailable",input,input.inputHand);
        return 0;
    }
    for (unsigned int i=0;i<RAW_LOADED_PENDING_MAX;++i) {
        if (rawLoadedPending[i].token) continue;
        // Low bits identify the slot, so wrapping cannot alias another live slot.
        rawLoadedToken+=RAW_LOADED_PENDING_MAX;
        input.token=rawLoadedToken|i;
        if (!input.token) {
            rawLoadedToken+=RAW_LOADED_PENDING_MAX;
            input.token=rawLoadedToken;
        }
        rawLoadedPending[i]=input;
        return input.token;
    }
    if (!rawLoadedPendingOverflow)
        logRawLoadedGroundInput("RESULT","pending-cap",input,input.inputHand,true);
    rawLoadedPendingOverflow=true;
    return 0;
}

void finishRawLoadedGroundItemInput(Item* item,unsigned int token) {
    observeNativeGroupLoadEnd(item);
    if (!token || !savedGroundLockReady) return;
    RawLoadedGroundInput input={0};
    {
        SavedGroundLockGuard guard;
        RawLoadedGroundInput& pending=rawLoadedPending[token&(RAW_LOADED_PENDING_MAX-1)];
        if (pending.token!=token) return;
        input=pending;
        pending.token=0;
    }
    if (input.object!=item) return;
    InvItemEntry metadata;
    SavedGroundKey key={0};
    const bool registered=readPhysicalItemMetadata(item,&metadata,key.hand) &&
        resolveObjectByHand(key.hand)==static_cast<RootObject*>(item);
    SavedGroundLockGuard guard;
    if (input.generation!=groundItemIdentityGeneration()) {
        logRawLoadedGroundInput("RESULT","epoch-changed",input,key.hand);
        return;
    }
    if (!input.inputRegistered) {
        logRawLoadedGroundInput("RESULT","input-unregistered",input,key.hand);
        return;
    }
    if (!registered) {
        // Never retain a bare pointer for a future tick or join by a template SID.
        logRawLoadedGroundInput("RESULT","unregistered",input,key.hand);
        return;
    }
    if (input.objectType!=metadata.itemType || strcmp(input.baseSID,metadata.stringID)) {
        logRawLoadedGroundInput("RESULT","template-changed",input,key.hand);
        return;
    }
    if (memcmp(input.inputHand,key.hand,sizeof(key.hand))) {
        // No established native destruction/version invalidation seam exists.
        // A recycled address or an unproven rekey cannot inherit raw provenance.
        logRawLoadedGroundInput("RESULT","hand-version-changed",input,key.hand);
        return;
    }
    if (rawLoadedGroundInputs.size()>=coop::ENVIRONMENT_ITEMS_MAX &&
        rawLoadedGroundInputs.find(key)==rawLoadedGroundInputs.end()) {
        if (!rawLoadedRegistryOverflow)
            logRawLoadedGroundInput("RESULT","registry-cap",input,key.hand,true);
        rawLoadedRegistryOverflow=true;
        return;
    }
    // Exact native handle/version from both sides of this one load only.
    // Late registration/rekey requires a separately proven lifetime seam.
    rawLoadedGroundInputs[key]=input;
    logRawLoadedGroundInput("RESULT","retained",input,key.hand);
}

bool installGroundItemIdentityHooks() {
    if (!savedGroundLockReady) {
        InitializeCriticalSection(&savedGroundLock);
        savedGroundLockReady=true;
    }
    if (!savedItemLoadInstalled) {
        intptr_t address=KenshiLib::GetRealAddress(&Item::_NV_loadFromSerialise);
        if (address)
            savedItemLoadInstalled=KenshiLib::AddHook(address,(void*)&savedItemLoadHook,
                (void**)&savedItemLoadOriginal)==KenshiLib::SUCCESS;
    }
    if (!savedContainerLoadInstalled) {
        intptr_t address=KenshiLib::GetRealAddress(&ContainerItem::_NV_loadFromSerialise);
        if (address)
            savedContainerLoadInstalled=KenshiLib::AddHook(address,(void*)&savedContainerLoadHook,
                (void**)&savedContainerLoadOriginal)==KenshiLib::SUCCESS;
    }
    if (!nativeGroupConstructInstalled) {
        const intptr_t process=KenshiLib::GetRealAddress(&RootObjectFactory::process);
        const intptr_t address=nativeGroupConstructorAddress(process);
        nativeGroupConstructInstalled=address &&
            KenshiLib::AddHook(address,(void*)&nativeGroupConstructHook,
                (void**)&nativeGroupConstructOriginal)==KenshiLib::SUCCESS;
        char line[256];_snprintf(line,sizeof(line)-1,
            "[environment-native] GROUP-CONSTRUCTOR-HOOK supported=%d installed=%d native=%Ix parentCaller=%Ix worldCaller=%Ix firstTimeUnknownFailsClosed=1 savedAliasesUnchanged=1",
            address?1:0,nativeGroupConstructInstalled?1:0,
            address?address-(intptr_t)GetModuleHandleW(0):0,
            nativeGroupConstructParentCaller?(intptr_t)nativeGroupConstructParentCaller-(intptr_t)GetModuleHandleW(0):0,
            nativeGroupConstructWorldCaller?(intptr_t)nativeGroupConstructWorldCaller-(intptr_t)GetModuleHandleW(0):0);
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
    if (!savedFactoryProcessInstalled) {
        intptr_t address=KenshiLib::GetRealAddress(&RootObjectFactory::process);
        if (address)
            savedFactoryProcessInstalled=KenshiLib::AddHook(address,(void*)&savedFactoryProcessHook,
                (void**)&savedFactoryProcessOriginal)==KenshiLib::SUCCESS;
    }
    proceduralFactoryProcessSeamReady(savedFactoryProcessInstalled);
    char line[128]; _snprintf(line,sizeof(line)-1,
        "[wi] SAVE-IDENTITY-HOOK item=%d container=%d factoryProcess=%d generation=%u",
        savedItemLoadInstalled ? 1 : 0,savedContainerLoadInstalled ? 1 : 0,
        savedFactoryProcessInstalled ? 1 : 0,groundItemIdentityGeneration());
    line[sizeof(line)-1]='\0'; coop::logLine(line);
    return savedItemLoadInstalled && savedContainerLoadInstalled;
}

void clearGroundItemIdentityRecords() {
    scenarioPickupCursor=0;
    InterlockedIncrement(&savedGroundGeneration);
    resetNativeWorldItemLifetimeRecords();
    if (!savedGroundLockReady) return;
    SavedGroundLockGuard guard;
#ifdef KENSHICOOP_HARNESS
    if (environmentItemHooksReady()) {
        char line[256];_snprintf(line,sizeof(line)-1,
            "[environment-native] IDENTITY-RESET observeOnly=1 generation=%u savedInputs=%Iu rawLoadedInputs=%Iu rawOverflow=%d phase=before-clear",
            groundItemIdentityGeneration(),savedGroundInputs.size(),rawLoadedGroundInputs.size(),
            (rawLoadedPendingOverflow || rawLoadedRegistryOverflow)?1:0);
        line[sizeof(line)-1]=0;coop::logLine(line);
    }
#endif
    clearNativeGroupRecovery();
    memset(&nativeGroupSavedAliases,0,sizeof(nativeGroupSavedAliases));
    memset(nativeGroupSources,0,sizeof(nativeGroupSources));
    nativeGroupSourceCount=0;
    publishNativeGroupSourceChange();
    nativeGroupSourceOverflow=nativeBorrowedOverflow;
    nativeGroupEpochArmed=savedFactoryProcessInstalled &&
        nativeGroupObservationReady();
    savedGroundInputs.clear();
    rawLoadedGroundInputs.clear();
    memset(rawLoadedPending,0,sizeof(rawLoadedPending));
    rawLoadedTraceRows=rawLoadedReadbackRows=0;
    rawLoadedPendingOverflow=rawLoadedRegistryOverflow=false;
}

unsigned int groundItemIdentityGeneration() {
    return (unsigned int)InterlockedCompareExchange(&savedGroundGeneration,0,0);
}

bool readGroundItemIdentity(const unsigned int hand[5],GroundItemIdentityRow* out) {
    if (!hand || !out) return false;
    memset(out,0,sizeof(*out));
    out->rawStateType=-1;
    if (!readGroundItemPhysicalIdentity(hand,out)) return false;
    if (!savedGroundLockReady) return true;
    SavedGroundKey key;
    memcpy(key.hand,hand,sizeof(key.hand));
    SavedGroundLockGuard guard;
    out->rawInputOverflow=rawLoadedPendingOverflow || rawLoadedRegistryOverflow;
    std::map<SavedGroundKey,RawLoadedGroundInput>::iterator rawIt=rawLoadedGroundInputs.find(key);
    if (rawIt!=rawLoadedGroundInputs.end()) {
        RawLoadedGroundInput& raw=rawIt->second;
        if (raw.generation==groundItemIdentityGeneration() &&
            raw.inputRegistered && !memcmp(raw.inputHand,hand,sizeof(raw.inputHand)) &&
            resolveObjectByHand(hand)==static_cast<RootObject*>(raw.object) &&
            raw.objectType==out->item.itemType && !strcmp(raw.baseSID,out->item.stringID)) {
            out->rawLoadedInput=raw.inputReadable && !raw.inputTruncated && !raw.inputFault;
            out->rawInputTruncated=raw.inputTruncated;
            out->rawInputFault=raw.inputFault;
            out->rawStateType=raw.stateType;
            memcpy(out->rawSourceName,raw.sourceName,sizeof(out->rawSourceName));
            memcpy(out->rawStateID,raw.stateID,sizeof(out->rawStateID));
            if (!raw.readbackLogged) {
                raw.readbackLogged=true;
                logRawLoadedGroundInput("LOOKUP","exact-live-identity",raw,hand);
            }
        }
    }
    std::map<SavedGroundKey,SavedGroundInput>::const_iterator it=savedGroundInputs.find(key);
    if (it==savedGroundInputs.end()) return true;
    const SavedGroundInput& input=it->second;
    if (input.generation!=groundItemIdentityGeneration()) return true;
    out->savedInput=true; out->firstTime=input.firstTime;
    copyGroundIdentityText(out->instanceID,sizeof(out->instanceID),input.instanceID,&out->identityTruncated);
    copyGroundIdentityText(out->sourceName,sizeof(out->sourceName),input.sourceName,&out->identityTruncated);
    copyGroundIdentityText(out->instanceRef,sizeof(out->instanceRef),input.instanceRef,&out->identityTruncated);
    copyGroundIdentityText(out->baseSID,sizeof(out->baseSID),input.baseSID,&out->identityTruncated);
    return true;
}

} // namespace engine
} // namespace coop

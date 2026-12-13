# RE_Kenshi / KenshiLib API Reference

> **Purpose.** A dense, model-facing technical reference for the documented
> interfaces KenshiCoop4up can use to *control Kenshi*. It covers (a) the
> RE_Kenshi / KenshiLib plugin framework (loading, hooking, address resolution),
> (b) the reverse-engineered Kenshi engine control surface, and (c) this repo's
> live layers: `game/Engine`, transport `net/NetLink`, the main-thread bridge
> `core/Inbound`, `netproto/Wire.h`, the Harness-only scenario runner in
> `src/plugin/test/Scenario.h`, `CoopLog`, and the native UI companion C ABI.
>
> It is a *directory of functions*, not a tutorial. Engine SDK signatures come
> from `third_party/KenshiLib_deps/KenshiLib/Include/`; project interfaces come
> from the linked, checked-in sources below. This checked-in reference is the
> authoritative public documentation for the interfaces it documents; source
> wins if a declaration or lifecycle description conflicts with it.
>
> KenshiCoop4up is independently maintained by kotetsyy, based on
> [KenshiCoop by nhoral](https://github.com/nhoral/KenshiCoop), not an assertion
> of original authorship. The mod remains experimental, with a two-player
> validation focus; the four-slot wire/UI capacity does not establish that
> three- or four-player gameplay has been validated.

---

## Table of contents

1. [Concepts & load model](#1-concepts--load-model)
2. [Calling conventions & safety rules](#2-calling-conventions--safety-rules)
3. [KenshiLib framework API](#3-kenshilib-framework-api)
   - [Plugin entry point](#31-plugin-entry-point)
   - [Address resolution (`core/Functions.h`)](#32-address-resolution-corefunctionsh)
   - [Hooking (`core/Functions.h`)](#33-hooking-corefunctionsh)
   - [Pattern scanning (`core/Scanner.h`)](#34-pattern-scanning-corescannerh)
   - [RVA helpers (`core/RVA.h`)](#35-rva-helpers-corervah)
   - [Logging (`Debug.h`)](#36-logging-debugh)
   - [Version (`kenshi/Kenshi.h`)](#37-version-kenshikenshih)
4. [Global accessors (`kenshi/Globals.h`)](#4-global-accessors-kenshiglobalsh)
5. [Engine control surface](#5-engine-control-surface)
   - [`GameWorld`](#51-gameworld)
   - [`PlayerInterface`](#52-playerinterface)
   - [`RootObjectBase` / `RootObject`](#53-rootobjectbase--rootobject)
   - [`Character`](#54-character)
   - [`AbstractMovementBase` / `CharMovement`](#55-abstractmovementbase--charmovement)
   - [`CharBody`](#56-charbody)
   - [`Tasker`](#57-tasker)
   - [`hand`](#58-hand)
   - [`lektor<T>`](#59-lektort)
   - [`RootObjectFactory`](#510-rootobjectfactory)
   - [`SaveManager`](#511-savemanager)
   - [`GameDataManager` / `GameData`](#512-gamedatamanager--gamedata)
   - [`Faction`](#513-faction)
6. [Key enums](#6-key-enums)
7. [Proven engine-call recipes (this repo)](#7-proven-engine-call-recipes-this-repo)
8. [Project engine facade](#8-project-engine-facade)
9. [Harness scenario interface](#9-harness-scenario-interface)
10. [Wire protocol (`netproto/Wire.h`)](#10-wire-protocol-netprotowireh)
11. [`NetLink`](#11-netlink)
12. [`Inbound`](#12-inbound)
13. [`CoopLog`](#13-cooplog)
14. [Runtime configuration (environment variables)](#14-runtime-configuration-environment-variables)
15. [Ogre / MyGUI / OIS — the underlying engine layer](#15-ogre--mygui--ois--the-underlying-engine-layer)
    - [Accessibility & shipping status](#151-accessibility--shipping-status)
    - [Reaching live Ogre objects from the game](#152-reaching-live-ogre-objects-from-the-game)
    - [Ogre math / value types (safe, ubiquitous)](#153-ogre-math--value-types-safe-ubiquitous)
    - [Ogre scene graph & rendering](#154-ogre-scene-graph--rendering)
    - [MyGUI (3.2.3)](#155-mygui-323)
    - [Kenshi-side GUI windows (`kenshi/gui`)](#156-kenshi-side-gui-windows-kenshigui)
    - [OIS input](#157-ois-input)
16. [Native UI companion C ABI](#16-native-ui-companion-c-abi)

---

## 1. Concepts & load model

- **RE_Kenshi** is a Nexus mod (0.3.1+) that, among other features, loads native
  Ogre/Kenshi plugin DLLs. It reads a `RE_Kenshi.json` placed in a normal Kenshi
  mod folder and loads every DLL it lists. The JSON is just:
  `{ "Plugins" : [ "KenshiCoop.dll" ] }`.
- **KenshiLib** is the library a plugin links against. It provides the
  function-hooking API, runtime address resolution against the loaded
  `Kenshi_x64.exe`, and a large set of **reverse-engineered game class layouts**
  (the `kenshi/` headers). You include these headers to get correct struct
  offsets, vtable indices, and the runtime addresses (`RVA = 0x...`) of the
  engine's own functions.
- **Plugin lifecycle.** RE_Kenshi calls the exported `startPlugin()` once after
  the game's launcher window is dismissed and RE_Kenshi has loaded. From there a
  plugin installs hooks; the only safe place to mutate game state is on the main
  thread inside a hooked engine tick.
- **The model used in this repo:** hook `GameWorld::mainLoop_GPUSensitiveStuff`
  (the main-thread tick), reach the live `GameWorld`, and drive the game through
  resolved engine function pointers, guarded by SEH.

---

## 2. Calling conventions & safety rules

These constraints apply to *every* engine call and are the difference between
"controls Kenshi" and "crashes Kenshi":

- **x64 single calling convention.** All engine functions are effectively
  `__fastcall`. For member functions, `this` is the **first argument**.
  References in the C++ signature are passed as **pointers**; by-value PODs with
  trivial destructors (e.g. `Ogre::Vector3`, `Ogre::Quaternion`) are passed by
  value exactly as the game's ABI does.
- **Resolve non-virtual member functions with `GetRealAddress`.** Cast the
  resolved address to a hand-written `typedef ... (__fastcall*)(Self*, ...)`.
  Example: `g_spawnFn = (SpawnFn)KenshiLib::GetRealAddress(&RootObjectFactory::createRandomCharacter);`
- **`GetRealAddress` does NOT work on virtual functions.** For a virtual you
  either (a) call it normally through a live object pointer (a real virtual
  dispatch), or (b) to hook it, resolve the header's `_NV_<name>` twin, which
  shares the same RVA and is directly addressable.
- **Disambiguate overloads** with an explicit `static_cast` to the exact member
  pointer type before passing to `GetRealAddress` (see `GameWorld::destroy`,
  `PlayerInterface::recruit`, `GameDataManager::getData`, `SaveManager::load`,
  `CharBody::_NV_setCurrentAction` in this repo).
- **Main thread only.** Kenshi's engine (ancient Ogre 2.0 "Tindalos") is
  single-threaded and not thread-safe. All game mutation must happen inside the
  main-loop hook. Cross-thread data (e.g. from the net thread) must be marshalled
  through [`core/Inbound`](../src/plugin/core/Inbound.h) and applied on the main thread.
- **Wrap every engine call in SEH** (`__try/__except`). These functions run
  deep, version-specific engine code; a defensive guard turns a bad call into a
  recoverable failure instead of a process crash. SEH frames must contain **no
  C++ objects needing unwinding** (so keep `std::string`/non-trivial locals in a
  caller frame and pass them in by pointer/reference).
- **`hand` identity is save-stable and cross-machine.** A `hand` resolves to the
  same logical entity on any machine that loaded the same save — the foundation
  for replication.

---

## 3. KenshiLib framework API

### 3.1 Plugin entry point

```cpp
__declspec(dllexport) void startPlugin();
```

- **Purpose.** The single symbol RE_Kenshi calls when the plugin loads. RE_Kenshi
  resolves it by its **C++-mangled** name (`?startPlugin@@YAXXZ`), so it must
  **not** be `extern "C"` (that would export plain `startPlugin` and RE_Kenshi
  would fail with "Could not initialize plugin"). Install hooks and resolve
  function addresses here.
- **Args / Return.** None / `void`.

### 3.2 Address resolution (`core/Functions.h`)

```cpp
namespace KenshiLib {
  KLIB_EXPORT intptr_t GetRealAddress(void* fun);
  template<typename T> intptr_t GetRealAddress(T fun);     // GetRealAddress(&Class::fn)
  template<typename T> T        GetRealFunction(T fun);    // returns a callable of the same type
}
```

- **`GetRealAddress(fun)`** — Map a KenshiLib-reconstructed symbol (member or free
  function pointer) to its real runtime address in the loaded `Kenshi_x64.exe`.
  - *Arg* `fun`: a function/member pointer, e.g. `&Character::clearAllAIGoals`.
  - *Returns*: the absolute runtime address as `intptr_t` (0 if it could not be
    resolved). **Does not work for virtual functions.**
- **`GetRealFunction(fun)`** — Convenience: same as `GetRealAddress` but returns a
  pointer already cast back to `T`, so it is directly callable.
  - *Returns*: `T` (a callable function pointer), or null on failure.

### 3.3 Hooking (`core/Functions.h`)

```cpp
namespace KenshiLib {
  enum HookStatus { SUCCESS, FAIL };
  KLIB_EXPORT HookStatus AddHook(void* target, void* detour, void** original);
  template<typename T>            HookStatus AddHook(intptr_t target, void* detour, T** original);
  template<typename T1,typename T2> HookStatus AddHook(T1* target, void* detour, T2** original);
}
```

- **`AddHook(target, detour, original)`** — Install a detour over an engine
  function (MinHook-style trampoline under the hood).
  - *Arg* `target`: address (or resolved member-pointer address) of the engine
    function to intercept. For a virtual, pass the resolved `_NV_` twin address.
  - *Arg* `detour`: pointer to your replacement function (same ABI/signature).
  - *Arg* `original`: out-param; receives a callable pointer to the original
    function so your detour can call through.
  - *Returns*: `KenshiLib::SUCCESS` or `FAIL`.
- **`HookStatus`** — `SUCCESS` / `FAIL` result enum.

### 3.4 Pattern scanning (`core/Scanner.h`)

```cpp
uintptr_t FindPatternMask(const char* byteMask, const char* checkMask,
                          uintptr_t address, size_t len, int instance);
void      GetModuleCodeRegion(const char* moduleName, uintptr_t* o_base, size_t* o_size);
uintptr_t FindPattern(const std::string& pattern, const char* moduleName, int instance);
uintptr_t FindPattern(const std::string& pattern, uintptr_t address, size_t len, int instance);
uintptr_t FollowRelativeAddress(uintptr_t adr, int trail);
```

- **`FindPatternMask`** — Scan raw memory for `byteMask` filtered by `checkMask`.
  - *Args*: `byteMask` (bytes to match), `checkMask` (which positions are
    significant, typically `x`/`?`), `address`+`len` (region to scan), `instance`
    (which match to return, 0-based). *Returns*: address of the match, or 0.
- **`GetModuleCodeRegion`** — Get the `.text` base/size of a loaded module.
  - *Args*: `moduleName`, out-pointers `o_base`/`o_size`. *Returns*: `void`.
- **`FindPattern(pattern, moduleName, instance)`** — Find an IDA-style byte
  pattern string (e.g. `"48 8B ? ? E8"`) inside a named module.
  - *Returns*: match address, or 0.
- **`FindPattern(pattern, address, len, instance)`** — Same, but over an explicit
  region. *Returns*: match address, or 0.
- **`FollowRelativeAddress(adr, trail)`** — Resolve a relative call/jump operand
  to its absolute target.
  - *Args*: `adr` (start of the instruction), `trail` (bytes of trailing operand).
  - *Returns*: absolute target address.

### 3.5 RVA helpers (`core/RVA.h`)

```cpp
class RVACore { RVACore(offset_t rva); uintptr_t GetUIntPtr() const; };
template<typename T> class RVAPtr : public RVACore {
  operator T*() const; T* operator->() const; T* GetPtr() const; const T* GetConst() const;
};
uintptr_t ProtectedDeref(uintptr_t addr);
uintptr_t ProtectedDerefRel(uintptr_t addr);
```

- **`RVACore(rva)`** — Resolve a static relative virtual address against the
  module base at runtime (SKSE/F4SE-style). `GetUIntPtr()` returns the absolute
  address.
- **`RVAPtr<T>`** — Typed pointer wrapper over an RVA; dereference/`->`/`GetPtr()`
  give a `T*` at that runtime address.
- **`ProtectedDeref(addr)`** — Safely read a pointer at `addr` (guards against a
  fault). *Returns*: the dereferenced value.
- **`ProtectedDerefRel(addr)`** — Safely follow a relative reference; `addr` is the
  start of the instruction (IDA-friendly). *Returns*: absolute target.

### 3.6 Logging (`Debug.h`)

```cpp
KLIB_EXPORT void DebugLog(const std::wstring&); // + std::string + const char* overloads
KLIB_EXPORT void ErrorLog(const std::wstring&); // + std::string + const char* overloads
KLIB_EXPORT std::string GetDebugLog();
KLIB_EXPORT std::string GetLastErrorStdStr();
std::string GetModuleName(void* address);
```

- **`DebugLog(msg)` / `ErrorLog(msg)`** — Write an info/error line to RE_Kenshi's
  debug log (`kenshi.log`). **Not thread-safe / main-thread only.** Args: message
  (`wstring`/`string`/`const char*`). Return: `void`.
- **`GetDebugLog()`** — Return the accumulated debug log text. Return: `std::string`.
- **`GetLastErrorStdStr()`** — Return WinAPI `GetLastError()` rendered as a string.
- **`GetModuleName(address)`** — Return the module that owns `address`.

### 3.7 Version (`kenshi/Kenshi.h`)

```cpp
namespace KenshiLib {
  class BinaryVersion {
    enum KenshiPlatform { GOG, STEAM, UNKNOWN };
    KenshiPlatform GetPlatform(); std::string GetPlatformStr();
    std::string GetBinaryName();  std::string GetVersion(); std::string ToString();
  };
  KLIB_EXPORT BinaryVersion GetKenshiVersion();
}
```

- **`GetKenshiVersion()`** — Identify the running build (platform + version). Use
  to gate version-specific behavior. *Returns*: a `BinaryVersion`.
- **`BinaryVersion::GetBinaryName()`** — `"Kenshi_x64.exe"` (Steam) /
  `"Kenshi_GOG_x64.exe"` (GOG). Other getters return platform/version strings.

---

## 4. Global accessors (`kenshi/Globals.h`)

The engine exposes a handful of process-global pointers (imported from the exe).
The most important is `ou`, the live `GameWorld`.

```cpp
__declspec(dllimport) GameWorld*       ou;       // THE active game world
__declspec(dllimport) GlobalConstants* con;      // tunable global constants
__declspec(dllimport) InputHandler*    key;      // input state
__declspec(dllimport) OptionsHolder*   options;  // game options
__declspec(dllimport) ForgottenGUI*    gui;      // top-level GUI

void  showErrorMessage();
float modMedicalSkill(float skill, Item* equipment, float frameTIME);
void  getFoliageRotation(FoliageSystem::EntData* data, float x, float z, Ogre::Quaternion& rotation);
GameData* getBuildingCollection(GameDataContainer& c);
void  increaseStat(float& stat, float amount, float UPPER_LIMIT);
```

- **`ou`** — Pointer to the active `GameWorld`. In this repo the `GameWorld*` is
  instead taken from the main-loop hook argument (equivalent and avoids relying on
  the import), but `ou` is the canonical global. May be null before a world loads.
- **`con` / `key` / `options` / `gui`** — Global subsystem pointers (constants,
  input, options, GUI root).
- **`increaseStat(stat, amount, UPPER_LIMIT)`** — Raise a skill/stat `stat` by
  `amount`, clamped to `UPPER_LIMIT`. *Returns*: `void`.

---

## 5. Engine control surface

> Below, each class lists the members most useful for *reading and controlling*
> the game. Inline annotations from the headers give each function's RVA and (for
> virtuals) vtable offset. Member-variable offsets are listed where a field is the
> intended access path (e.g. `Character::movement`). `_NV_<name>` twins (same RVA,
> non-virtual address) exist for nearly every virtual and are what you hook.

**Procedural streaming adapter** (`src/plugin/game/EngineProcedural.h`):
`coop::engine::refreshProceduralRegionDemand(GameWorld*, i32 x, i32 z)` refreshes
one bounded native cell lease on the main thread. It resolves the typed
`ZoneManager::activateZoneMap` entry from KenshiLib's runtime map and uses normal
player-character activation, not a fixed SDK RVA or private loading internals.
`true` means the native call completed; it does **not** mean the cell loaded,
its procedural snapshot is complete, or regional READY is allowed. Stop
refreshing to release this demand; never force a native cell unload.

### 5.1 `GameWorld`

The root of a loaded game. Hold a `GameWorld*` and you can reach the player,
factory, factions, and the spatial query/AI-membership APIs.

**Key members (fields):**
- `PlayerInterface* player` (0x580) — the local player (squad, selection, camera).
- `RootObjectFactory* theFactory` (0x4A0) — spawns world objects/characters.
- `FactionManager* factionMgr` (0x4A8); `NavMesh* navmesh` (0x4B0).
- `GameDataManager gamedata` (0x20) — the active game-data DB (template lookup).
- `bool paused` (0x8B9); `ZoneManager* zoneMgr` (0x8B0).

**Spatial queries & object lifecycle:**
- `void getCharactersWithinSphere(lektor<RootObject*>& results, const Ogre::Vector3& spherePos, float farRadius, float nearRadius, float always, int maxFar, int maxNear, RootObject* skip)` — Interest query: fill `results` with characters near `spherePos`. `farRadius`/`nearRadius`/`always` are tiered distances; `maxFar`/`maxNear` cap counts; `skip` is excluded. Return: `void`. *(This repo's NPC interest engine.)*
- `void getObjectsWithinSphere(lektor<RootObject*>& results, const Ogre::Vector3& spherePos, float radius, itemType type, int maxNumber, RootObject* skip)` — Like above but for any `itemType` within `radius`.
- `void getObjectsWithinBox(lektor<RootObject*>& results, const Ogre::Vector3& pos, const Ogre::Vector3& size, const Ogre::Quaternion& rot, itemType type, int maxNumber, RootObject* skip)` — Box-shaped query.
- `bool destroy(RootObject* obj, bool justUnloaded, const char* debugInfo)` — Engine removal request. `justUnloaded=false` requests true destruction; `debugInfo` is a log tag. Completion can be deferred: a successful return or detached handle does **not** prove completed native destruction. Do not reuse the borrowed pointer without independent current lifetime, membership and queue/safety evidence. *(Overloaded; cast to this exact signature to resolve.)*
- `void destroy(...)` overloads exist for `MovableObject*`, `AttachedEntity*`, `TownBuildingsManager*`, `NestBatcher*`, `GameData*`.
- `bool findValidSpawnPos(Ogre::Vector3& pos, const Ogre::Vector3& centerArea)` — Find a navmesh-valid spawn point near `centerArea`; writes `pos`. Return: success.
- `bool fixNaNPosition(Ogre::Vector3& pos) const` — Repair a NaN position in place.

**AI update-list membership (suppress/restore local simulation):**
- `void removeFromUpdateListMain(Character* character)` — Pull a character out of the engine's main AI update so it stops simulating locally (you then drive it). Return: `void`.
- `void addToUpdateListMain(Character* character)` — Re-enroll a character into local AI. Return: `void`.
- `const ogre_unordered_set<Character*>::type& getCharacterUpdateList() const` — The current AI update set.

**Pause / speed / camera:**
- `void togglePause(bool on)`; `void userPause(bool p)`; `bool isPaused() const`.
- `void setGameSpeed(float speed, bool click)`; `void setFrameSpeedMultiplier(float m)`; `float getFrameSpeedMultiplier() const`.
- `const Ogre::Vector3 getCameraCenter() const`; `const Ogre::Vector3 getCameraPos() const`.

**Messaging / time:**
- `void showPlayerAMessage(const std::string& message, bool queued)` — On-screen message to the player. (`_withLog` / `D` variants also exist.)
- `void playNotification(const char* sound) const` — Play a notification sound.
- `double getTimeStamp()`; `TimeOfDay getTimeStamp_inGameHours()`; `float getLengthOfHourInRealSeconds()`.

**Main tick (hook target):**
- `virtual void mainLoop_GPUSensitiveStuff(float time)` / `void _NV_mainLoop_GPUSensitiveStuff(float time)` (RVA 0x7877A0) — The per-frame main-thread tick. **Hook the `_NV_` address.** `time` is the frame delta.

### 5.2 `PlayerInterface`

The local player's controller: squad roster, selection, camera, orders. Reach via
`gw->player`.

**Squad / characters:**
- `lektor<Character*> playerCharacters` (0x2B0) — the player's controllable squad. `playerCharacters[0]` is the primary/leader character used as the local-player position source.
- `const lektor<Character*>& getAllPlayerCharacters() const` — the squad roster.
- `void getAllPlayerCharacters(lektor<RootObject*>& list)` — fill a list with the squad.
- `Character* getAnyPlayerCharacter() const` — any squad member, or null.
- `bool recruit(Character* character, bool editor)` — enlist `character` into the player squad. `editor=false` for normal play. Return: success. *(Overloaded; a `lektor<Character*>` variant also exists — cast to disambiguate.)*
- `Faction* getFaction() const`; `void setFaction(Faction* f)` — the player's faction.
- `ActivePlatoon* createSquad()` — make a new empty squad.

**Selection & camera:**
- `void selectObject(RootObject* obj, bool modifier)`; `void unselectAll()`; `void selectAll()`.
- `void selectPlayerCharacter(int index, bool modifier, bool track)`.
- `void getAllSelectedObjects(lektor<RootObject*>& out, itemType type)`.
- `Character* getNearestCharacterTo(const Ogre::Vector3& pos)` / `getNearestSelectedCharacterTo(...)`.
- `void focusCamera(const Ogre::Vector3& pos)`; `void startTrackCharacter(RootObject* target)`; `void stopTrackCharacter()`.

**Orders (issue tasks to selected characters):**
- `void newPlayerTaskSelectedCharacters(TaskType t, const hand& targetH, Building* destinationIndoors, const Ogre::Vector3& clickpos, bool addDontClear)` — issue a player task to the current selection.
- `void addOrderSelectedCharacters(Building* destinationIndoors, TaskType task, RootObject* subject, bool shift, bool addDontClear, const Ogre::Vector3& location)`.
- `void addJobSelectedCharacters(TaskType task, RootObject* subject, bool shift, bool add, const Ogre::Vector3& location)`; `void removeJobSelectedCharacters(TaskType t)`.
- `void setOrderSelectedCharacters(MessageForB::StandingOrder order)`.
- `void stopCharactersMovement()`.

### 5.3 `RootObjectBase` / `RootObject`

The common base of all world objects (characters, buildings, items). Provides the
universal read accessors.

**`RootObjectBase` (key virtuals + fields):**
- `virtual Ogre::Vector3 getPosition()` (vt 0x40) — world position.
- `virtual std::string getName() const` (vt 0x8) / `virtual void setName(const std::string& name)` (vt 0x10).
- `virtual GameData* getGameData() const` (vt 0x18) — the object's template/definition.
- `virtual itemType getDataType() const` (vt 0x20) — the object's type tag (e.g. `CHARACTER`). Use to safely downcast query results.
- `virtual Faction* getFaction() const` (vt 0x58); `bool hasFaction() const`.
- `const hand& getHandle() const` — the object's save-stable `hand`.
- Fields: `Faction* owner` (0x10), `GameData* data` (0x40), `Ogre::Vector3 pos` (0x48), `hand handle` (0x58).

**`RootObject` (adds):**
- `virtual Ogre::Quaternion getOrientation() const` (vt 0xC0) — world orientation; `getOrientation().getYaw().valueRadians()` is the heading used on the wire.
- `RootObjectContainer* container` — the object's container; for a player character this *is* its active-squad container (what spawn borrows to enlist into the squad).
- `virtual void select()` / `unselect()`; `virtual void setVisible(bool)` / `getVisible()`.
- `virtual bool giveItem(Item*, bool dropOnFail, bool destroyOnFail)`; `virtual Inventory* getInventory() const`.

### 5.4 `Character`

A living entity (`extends RootObject`). The richest control surface. Many methods
are virtual — call through the object; hook via the `_NV_` twin.

SDK/header RVAs are build/map-specific, not universal runtime addresses. Resolve
the matching platform map through the SDK; the verified Steam 1.0.65 teleport
bindings differ from the header's GOG RVAs.

**Transform / read:**
- `virtual Ogre::Vector3 getPosition()` (vt, RVA 0x5CDF00) — live world position.
- `Ogre::Vector3 _getRawPosition() const`; `Ogre::Vector3 getRawEntityPosition()`.
- `virtual float getMovementSpeed() const`; `virtual Ogre::Vector3 getMovementDirection() const`.
- `Ogre::Vector3 getPredictedPosition(float secondsInFuture)`.
- `Ogre::Vector3 getBoneWorldPosition(const std::string& name)`.
- `getRagdollPhysicsRootPos()` — may return the movement position when its native physical-root branch is unavailable. A successful guarded call alone does not identify a physical-only sample.

**Movement / teleport (high-level; prefer `CharMovement` for precise control):**
- `void teleport(const Ogre::Vector3& to, const Ogre::Quaternion& rot)` / `void teleport(const Ogre::Vector3& to)` — absolute position in the verified Steam 1.0.65 implementation, despite the SDK header's `moveBy` parameter name. Neither overload is a proven whole-ragdoll translator.
- `void relocationTeleport(const Ogre::Vector3& moveBy)` adds an offset to character/movement storage; `void teleportVisuallyOnly(const Ogre::Vector3& to, const Ogre::Quaternion& rot)` writes character/animation state. Neither establishes articulated-physics placement.
- `void setDestination(const Ogre::Vector3& pos, bool shift)` — order a walk to `pos`.
- `void lookatPosition(const Ogre::Vector3& v, bool fullbodyFacing)`.
- `CharMovement* getMovement()` / field `CharMovement* movement` (0x640) — locomotion/Havok controller (see §5.5). Its position can differ from `Character::getPosition()` and the ragdoll-root getter while down; a successful movement write alone does not prove body placement.

**AI / tasks / orders:**
- `void clearAllAIGoals()` — drop autonomous goals (quiet the character). Return: `void`.
- `void addGoal(TaskType t, RootObjectBase* subject)`; `void addJob(TaskType t, RootObject* subject, bool shift, bool addDontClear, const Ogre::Vector3& location)`; `void removeJob(TaskType t)`.
- `void addOrder(Building* dest, TaskType t, RootObject* subject, bool shift, bool clear, const Ogre::Vector3& location)`.
- `void reThinkCurrentAIAction()`; `void endCombatMode()`.
- `void setStandingOrder(MessageForB::StandingOrder orderID, bool on)`; `bool getStandingOrder(...) const`.
- `CharBody* getBody()` / field `CharBody* body` (0x648) — the task/animation body (see §5.6).
- `AI* getAI()` / field `AI* ai` (0x650).

**Squad / faction / platoon:**
- `Platoon* separateIntoMyOwnSquad(bool permanent)` — eject from current squad into its own (used to remove a spawned body from the player's controllable party). Return: the new `Platoon*` (often ignored).
- `void setSquadMemberType(SquadMemberType memType)`; `int squadMemberID` (0x418).
- `virtual void setFaction(Faction* p, ActivePlatoon* a)`; `RaceData* getRace() const`; `virtual void setRace(GameData* r)`.
- `ActivePlatoon* getPlatoon() const`; `Character* getSquadLeader()`; `bool isPlayerCharacter() const`.

**Combat / state / health:**
- `void attackTarget(Character* who)`; `hand getAttackTarget() const`; `bool isInCombatMode(bool melee, bool ranged) const`.
- `void healCompletely()`; `bool isDead() const`; `virtual bool isUnconcious() const`; `bool isDown()`.
- `void ragdollMode(bool on, RagdollPart::Enum part)`; `bool isRagdoll() const`; `virtual void setProneState(ProneState p)`.
- `void declareDead()`; `MedicalSystem* getMedical()`; `CharStats* getStats()`; `CombatClass* getCombatClass() const`.

**Inventory / items / money:**
- `virtual bool giveItem(Item* item, bool dropOnFail, bool destroyOnFail)`; `Inventory* inventory` (0x2E8).
- `virtual void equipItem(const std::string& sectionName, Item* item)` / `unequipItem(...)`.
- `virtual int getMoney() const`; `virtual bool takeMoney(int n)`.

**Misc control:**
- `virtual void setName(const std::string& name)`; `void setNameTagVisible(bool value)`.
- `virtual void say(const std::string& s)`; `void sayALine(const std::string& line, bool force)`.
- `void runSlaveAnim(const std::string& anim, float speed, float sync)` — play a named animation clip (this repo hooks it to learn clip↔task mapping). `endSlaveAnim(name)` ends it.
- `void setStealthMode(bool on)`; `bool isStealthMode() const`.
- `const hand& handle` / `virtual void setHandle(const hand& h)` — the save-stable identity.

### 5.5 `AbstractMovementBase` / `CharMovement`

The locomotion controller (`Character::movement`). `CharMovement` extends
`AbstractMovementBase`; most control methods are virtual and called directly.
Movement is not a universal position authority for active ragdolls. Validate
native pose and ragdoll-root readback separately from movement and walking Havok.

**Positioning / teleport:**
- `virtual void _setPositionDirectionAndTeleport(const Ogre::Vector3& position, const Ogre::Quaternion& orientation)` (RVA 0x65E260) — the repo's precise locomotion teleport primitive; successful return does not certify active ragdoll placement.
- `virtual void _setPositionAndTeleport(const Ogre::Vector3& p, int floor)`; `virtual void _setPositionSimple(const Ogre::Vector3& p)`.
- `void teleportCollisionHull(const Ogre::Vector3& _pos)`.

**Destinations / speed:**
- `virtual void setDestination(const Ogre::Vector3& dest, UpdatePriority priority, bool notVertical)` (RVA 0x660AF0) — order locomotion to `dest`. Overloads target a `Character*`, `Building*`, or `RootObjectBase*`.
- `virtual void setDesiredSpeed(MoveSpeed speed)` (+ `float` overload); `void setDesiredSpeedOrders(MoveSpeed)`; `void restoreDesiredSpeed()`.
- `void setMaxSpeed(float ms)`; `float getMaxSpeed() const`; `void setStandardWalkSpeed(float s)`.
- `virtual void halt()` (RVA 0x65F4F0) — stop locomotion **and reset the animation phase** (calling every frame freezes the body on frame 0 — use once to settle, then teleport without halting).
- `void invalidatePath()`; `virtual void manualMovement(const Ogre::Vector3& v)`; `void setDirectMovement(const Ogre::Vector3& d, float limit)`; `void setMovementMode(MovementMode mode)`.
- `virtual void faceDirection(const Ogre::Vector3& dir)`; `virtual void lookatPosition(const Ogre::Vector3& pos)`.

**State read (these drive animation selection):**
- `bool currentlyMoving` (0x24); `float currentSpeed` (0xB8); `float desiredSpeed` (0xBC); `Ogre::Vector3 currentMotion` (0xA8). The engine's `AnimationClass` picks walk/idle/run from these — mirroring them onto a remote copy makes its locomotion clip match the source.
- `bool isCurrentlyMoving() const`; `float getCurrentSpeed() const`; `Ogre::Vector3 getCurrentMotion() const`; `virtual bool isDestinationReached() const`; `virtual bool isIdle() const`.
- `Ogre::Vector3 predictNextPosition(bool accurate)`; `bool isRunning()`.
- `Character* getCharacter()`; `int getCurrentFloor() const`; `bool isIndoors() const`.

### 5.6 `CharBody`

The task/animation body (`Character::body`). Owns the **current action** — this is
how you reproduce another machine's pose (sit/operate at the same fixture).

- `virtual bool setCurrentAction(TaskType t, RootObject* target)` / `_NV_setCurrentAction(TaskType, RootObject*)` (RVA 0x5C5F00) — commit the body to task `t` targeting `target`. The repo's pose-reproduction primitive. **Passing a null `target` for a target-needing task makes the engine auto-pick a nearby fixture and walk there** — only commit when the subject resolves locally. *(Overloaded with a `Tasker*` form — cast to disambiguate.)*
- `Tasker* getCurrentAction()` / field `Tasker* currentAction` (0x68) — the active task object (read its `key()` to learn the `TaskType`).
- `void endAction()`; `bool isIdle() const`; `hand getCurrentSubject() const`; `hand target` (0x28).
- `Character* getCharacter()`; `Faction* getFaction() const`; `Platoon* getPlatoon() const`.

### 5.7 `Tasker`

A single AI task instance (what a `CharBody::currentAction` points at).

- `TaskType key() const` (RVA 0x2680D0) — the task's type (e.g. `SIT_AROUND`, `OPERATE_MACHINERY`). The repo streams this to reproduce poses. Return: `TaskType`.
- `hand subject` (0x10) — the object the task targets (the fixture). Streamed alongside `key()`.
- `Ogre::Vector3 getLocation() const` / `void setLocation(const Ogre::Vector3& loc)`.
- `hand getNextSubTarget(AI* ai)`; `const std::string& getDescription() const`; `bool needsSubjectOrLocation() const`.
- `taskPriority priority` (0x8); `TaskData* taskData` (0x70); `const TaskData* const getTaskData() const`.

Supporting types in the same header: `TaskData` (static per-task definition:
requirements/results/permajob info), the `StateType` enum (AI world-state
predicates), and `taskPriority` / `PermajobType` enums.

### 5.8 `hand`

A 20-byte, **save-stable, cross-machine composite key** identifying any world
object. The cornerstone of replication: the same `hand` resolves to the same
logical entity on every machine that loaded the same save.

**Fields:** `itemType type` (0x8), `unsigned container` (0xC),
`unsigned containerSerial` (0x10), `unsigned index` (0x14), `unsigned serial` (0x18).

**Construction (resolve via `GetRealAddress`, build in a zeroed scratch buffer so
the layout is valid):**
- `hand(unsigned index, unsigned serial, itemType type, unsigned container, unsigned containerSerial)` (RVA 0xCCFF0) — build from raw fields (the repo's wire→hand path). Note the **argument order**: index, serial, type, container, containerSerial.
- `hand(RootObjectBase* from)`; `hand(GameData* fromLoadedState, itemType typ)`; `hand()` (null).

**Resolution (handle → live pointer; returns null if not loaded here):**
- `Character* getCharacter() const` (RVA 0x796E30).
- `RootObject* getRootObject() const`; `RootObjectBase* getRootObjectBase() const`.
- `Building* getBuilding() const`; `Item* getItem() const`; `Platoon* getPlatoon() const`; `ActivePlatoon* getActivePlatoon() const`; `TownBase* getTown() const`.

**Utility:**
- `std::string toString() const` / `void fromString(const std::string& str)` — serialize/parse.
- `bool isNull() const`; `bool isValid() const`; `void setNull()`; `operator bool() const`.
- `bool operator<(const hand&) const`; `operator==` / `operator!=`; `bool squadMatch(const hand&) const`.
- `static const hand NULL_HAND`.

### 5.9 `lektor<T>`

The engine's lightweight vector (used for all query out-params and the squad
roster). Header-only reconstruction.

- `T& operator[](uint32_t i)` / `T& at(uint32_t i)` — element access (asserts in-range).
- `uint32_t size() const` (field `count`) — element count.
- `uint32_t capacity() const` (field `maxSize`).
- `void clear()` — reset count to 0 (reuse the buffer across queries to avoid reallocations).
- `iterator begin()/end()`; `bool valid() const`.
- Raw fields: `uint32_t count`, `uint32_t maxSize`, `T* stuff`.

### 5.10 `RootObjectFactory`

Creates world objects/characters (`gw->theFactory`). The spawn entry points are
the repo's "make a body" primitives.

- `RootObject* createRandomCharacter(Faction* faction, Ogre::Vector3 position, RootObjectContainer* owner, GameData* characterTemplate, Building* home, float age)` (RVA 0x582F60) — spawn a character. `owner` may be **null** (the factory makes a free body); passing the player's squad container enlists it into the player squad. `characterTemplate` may be the player's own `GameData`. Return: the new `RootObject*` (cast to `Character*`), or null.
- `RootObjectBase* create(GameData* data, Ogre::Vector3 position, bool isFromActiveLevelMod, Faction* owner, Ogre::Quaternion rotation, FactoryCallbackInterface* callbackObject, RootObjectContainer* certainContainer, GameSaveState* state, bool invisible, Building* homeBuilding, float age)` — general object create.
- `Building* createBuilding(...)`; `LocationNode* createLocationNode(...)`.
- `Item* createItem(GameData* gd, const hand& handle, GameData* weaponMesh, GameData* matData, int levelOverride, Faction* flagUniform)` / `Item* createItem(GameData* itemState)`; `Item* copyItem(Item* from)`.
- `Platoon* createRandomSquad(...)` — spawn a whole AI squad.
- `void mainThreadUpdate()` — flush the factory's deferred create list (runs on the main thread).

### 5.11 `SaveManager`

Save/load orchestration (singleton). Used here to auto-load a save from the title
screen.

- `static SaveManager* getSingleton()` (RVA 0x37D7E0) — the singleton (may be null before the save subsystem is up).
- `void load(const std::string& name)` (RVA 0x47AD00) — **deferred** load by save folder name. Sets the `LOADGAME` signal and returns immediately; the engine's `execute()` performs the load a few frames later. **Must only be issued after the menu/save subsystem has settled**, else the deferred load crashes. *(Overloaded with `load(const SaveInfo&, bool)` — cast to disambiguate.)*
- `void newGame(const std::string& startId)`; `void save(const std::string& s, bool autosave)`; `void import(const SaveInfo& s, int flags)`.
- `bool savesExist()` (RVA 0x36B160) — reports local save existence, **not subsystem readiness**. Do not gate JOIN bootstrap on it: a fresh client must process `LOAD_GO`, NACK the missing copy, then receive the host's world. `engine::savesReady()` checks the singleton instead.
- `bool saveExists(const std::string& location, const std::string& name)`.
- `int scanGames(lektor<SaveInfo>& list, bool loadDetails)`; `bool loadInfo(SaveInfo& info)`; `bool checkVersion(const SaveInfo& info)`.
- `const std::string& getCurrentGame()`; `const std::string& getSavePath() const`.
- `enum Flags { RESET_POSITION, IMPORT_SQUAD, IMPORT_BUILDINGS, IMPORT_RESEARCH, IMPORT_NPC_STATES, IMPORT_RELATIONS }`; `enum Signal { SAVEGAME, LOADGAME, IMPORTGAME, NEWGAME }`.

### 5.12 `GameDataManager` / `GameData`

`GameDataManager` is the game-data database (`gw->gamedata`). `GameData` is a
single definition/template (a race, item, character, building type, etc.).

- `GameData* getData(const std::string& sid, itemType category)` (RVA 0x6BF420) — look up a definition by its **string id** filtered by `category` (e.g. `CHARACTER`). The repo's template lookup. *(Overloaded with `getData(sid)` and `getData(int id)` — cast to disambiguate.)* Return: the `GameData*` or null.
- `GameData* getData(const std::string& sid)` — lookup by string id, any type.
- `GameData* getData(int id)` — lookup by numeric id.
- `GameData* getDataByName(const std::string& dataName, itemType category)` — by display name.
- `void getDataOfType(lektor<GameData*>& list, itemType type)` — enumerate all of a type.

A `GameData*` obtained from `Character::getGameData()` is a guaranteed-valid
template for that character (the repo uses the player's own template as a spawn
fallback).

### 5.13 `Faction`

A faction (`Character::getFaction()` / `gw->player->getFaction()`). Constructed
from a name; large surface for relations, towns, and squads. Most control flows
take a `Faction*` you already have (the player's). Key entry points include
faction relations, town/squad management, and AI player config; for spawning you
generally pass the player's faction straight through to
`createRandomCharacter`.

**Money lives here, not on the squad.** `Faction::factionOwnerships` is an
`Ownerships*` whose `getMoney()`/`setMoney(int)` are the cats the player actually
spends — one value per save, matching the single `player money` field the save
file stores. `Platoon::ownerships` reached via `Character::getPlatoon()` ->
`ActivePlatoon::me` is a real per-squad wallet, but it is an NPC/town-squad
concept and reads 0 for the player's own tabs (measured: `wallet_probe` samples
every tab at 1 Hz and reported `tabNonZero=0/80`), so a mod that writes it will
change nothing the HUD or a vendor sees. `Character::getMoney()` is likewise not
the purse.

---

## 6. Key enums

From `kenshi/Enums.h` and related headers. Use the symbolic names (ordinals vary
across versions).

- **`MoveSpeed`** `{ WALK, JOG, RUN, GROUPED, NO_SPEED_CHANGE }` — locomotion speed band for `setDesiredSpeed`.
- **`UpdatePriority`** `{ LOW_PRIORITY, MED_PRIORITY, HIGH_PRIORITY }` — `setDestination` priority.
- **`TaskType`** — large enum of AI tasks. Frequently relevant values: `IDLE`, `HOLD_POSITION`, `STAND_STILL`, `STAND_AT_NODE`, `STAND_AT_SHOPKEEPER_NODE`, `WANDER_TOWN`, `OPERATE_MACHINERY`, `REST`, `SIT_AROUND`, `RELAX_IN_TOWN_PACKAGE`, `SIT_ON_THRONE`, `GO_TO_THE_BAR_AND_DRINK`, `USE_BED`, `USE_BED_ORDER`, `SLEEP_ON_FLOOR`, `MELEE_ATTACK`, `CHASE`, `RUN_AWAY`, `FOLLOW_PLAYER_ORDER`, `MOVE_CUS_ORDERED`, `NULL_TASK`. *(This repo uses `STAND_STILL` as a self-contained idle for at-rest replicated NPCs.)*
- **`itemType`** — the data-type tag returned by `getDataType()`; `CHARACTER` is the value used to filter characters out of spatial query results, and is the `category` passed to `getData` for character templates.
- **`SquadMemberType`** `{ SQUAD_1, SQUAD_2, SQUAD_LEADER, SQUAD_SIGNALS_PLAN, SQUAD_SLAVE }`.
- **`ProneState`** `{ PS_NORMAL, PS_STAYING_LOW, PS_CRIPPLED, PS_PLAYING_DEAD, PS_KO }`.
- **`RagdollPart::Enum`** `{ NONE, WHOLE, RIGHT_ARM, LEFT_ARM, HEAD, RIGHT_LEG, LEFT_LEG, CARRY_MODE, ARMS, LEGS, ALL }`.
- **`MovementMode`** `{ MOVE_NORMAL, MOVE_COMBAT, MOVE_DIRECTION }`.
- **`SaveManager::Flags`** / **`SaveManager::Signal`** — see §5.11.
- **`taskPriority`** `{ TP_JUST_ACTION, TP_FLUFF, TP_NON_URGENT, TP_URGENT, TP_OBEDIENCE, TP_MAX_SIZE }`.

---

## 7. Proven engine-call recipes (this repo)

These are the exact resolved function pointers and SEH-guarded call shapes the
plugin uses today — the *practical, verified* "what is allowed" for controlling
Kenshi. All are resolved once in `resolveGhostFns()` / `resolveSaveFns()` and
called only on the main thread inside `__try/__except`.

| Capability | Resolved member | Typedef'd call shape |
|---|---|---|
| Spawn a character | `&RootObjectFactory::createRandomCharacter` | `RootObject* (__fastcall*)(RootObjectFactory*, Faction*, Ogre::Vector3, RootObjectContainer*, GameData*, Building*, float)` |
| Quiet AI goals | `&Character::clearAllAIGoals` | `void (__fastcall*)(Character*)` |
| Eject to own squad | `&Character::separateIntoMyOwnSquad` | `void* (__fastcall*)(Character*, bool)` |
| Destroy an object | `&GameWorld::destroy` *(cast to `(RootObject*,bool,const char*)`)* | `bool (__fastcall*)(GameWorld*, RootObject*, bool, const char*)` |
| Interest query | `&GameWorld::getCharactersWithinSphere` | `void (__fastcall*)(GameWorld*, lektor<RootObject*>*, const Ogre::Vector3*, float, float, float, int, int, RootObject*)` |
| Suppress local AI | `&GameWorld::removeFromUpdateListMain` | `void (__fastcall*)(GameWorld*, Character*)` |
| Restore local AI | `&GameWorld::addToUpdateListMain` | `void (__fastcall*)(GameWorld*, Character*)` |
| Resolve hand→char | `&hand::getCharacter` | `Character* (__fastcall*)(const hand*)` |
| Build a hand | `&hand::_CONSTRUCTOR` *(5-arg overload)* | `hand* (__fastcall*)(hand*, unsigned, unsigned, itemType, unsigned, unsigned)` |
| Read current task | `&Tasker::key` | `int (__fastcall*)(const void*)` |
| Resolve hand→object | `&hand::getRootObject` | `RootObject* (__fastcall*)(const hand*)` |
| Commit a task/pose | `&CharBody::_NV_setCurrentAction` *(cast to `(TaskType,RootObject*)`)* | `bool (__fastcall*)(void* charBody, int taskType, RootObject*)` |
| Recruit to squad | `&PlayerInterface::recruit` *(cast to `(Character*,bool)`)* | `bool (__fastcall*)(PlayerInterface*, Character*, bool)` |
| Lookup template | `&GameDataManager::getData` *(cast to `(const std::string&, itemType)`)* | `GameData* (__fastcall*)(GameDataManager*, const std::string*, itemType)` |
| Save singleton | `&SaveManager::getSingleton` | `SaveManager* (__fastcall*)()` |
| Load a save | `&SaveManager::load` *(cast to `(const std::string&)`)* | `void (__fastcall*)(SaveManager*, const std::string*)` |

**Called directly through live objects (virtual dispatch, no resolve needed):**
- `Character::getPosition()`, `Character::getOrientation().getYaw().valueRadians()`.
- `Character::movement` → `CharMovement::_setPositionDirectionAndTeleport(pos, rot)`, `::halt()`, `::setDestination(dest, HIGH_PRIORITY, false)`, `::setDesiredSpeed(RUN)`.
- `CharMovement` fields `currentlyMoving` / `currentSpeed` / `desiredSpeed` / `currentMotion` (read for capture, write to mirror locomotion/animation).
- `Character::body` → `CharBody::currentAction` → `Tasker::subject` (capture the task subject).
- `Character::handle` (the 5-field `hand` read for identity).

**Hooks installed (via `AddHook` on resolved `_NV_` addresses):**
- `GameWorld::_NV_mainLoop_GPUSensitiveStuff` — the per-frame main-thread tick.
- `TitleScreen::_NV_update` — safe point to trigger an auto-load (only when `KENSHICOOP_SAVE` is set).
- `Character::runSlaveAnim` — discovery hook to harvest clip↔task names.

---

## 8. Project engine facade

The current guarded engine surface is namespace `coop::engine` in
[`src/plugin/game/Engine.h`](../src/plugin/game/Engine.h), not the removed
`ScenarioApi`. Use the declarations and per-call failure contracts there:

- `void resolve()` — Resolve engine function addresses once at plugin load.
- `bool gameplayLive(GameWorld* gw)` — Guarded local-gameplay readiness probe.
- `bool loadSave(const std::string& name)` — Request a deferred save load;
  returns false if the save subsystem is not ready or the call faults.
- `unsigned int captureSquad(GameWorld* gw, bool leaderOnly, EntityState* out, unsigned int maxOut)` — Capture up to `maxOut` squad entities; return the number written.

Deterministic scene setup/re-arm helpers are in
[`game/EngineScenario.h`](../src/plugin/game/EngineScenario.h); remaining
scenario-related operations are also declared in `Engine.h`. Scenario domain
files share logging and factory helpers through
[`test/ScenarioSupport.h`](../src/plugin/test/ScenarioSupport.h).
Engine calls remain main-thread-only and SEH-guarded; these facades do not make
engine pointers safe to retain across loads or usable from the network thread.

Door replication must use the native animation state, not just the open amount.
`DoorStuff::openDoor` cannot reverse `CLOSING`; the adapter completes that close
with `forceClosed` before calling `openDoor` again. `forceOpen` changes the open
amount without changing `CLOSING`, so retrying it can prevent closure from ever
finishing. A successful `writeDoorByHand` call is not proof of animation or
passage completion; inspect the resulting native state separately.

## 9. Harness scenario interface

[`src/plugin/test/Scenario.h`](../src/plugin/test/Scenario.h) — namespace `coop`.
Scenarios are deterministic, time-gated state machines compiled into the
**Harness** build, not the public Release. Both clients select the same scenario
and branch on `ctx.isHost`; log oracles compare their observations.

With `KENSHICOOP_PROC_QUEUE_DIAG=1`, Harness also emits one `[frame-cost]`
rollup per second of a live network world. QPC timers accumulate **every**
invocation of the native engine, procedural reconciliation, actor-binding epoch
setup (`envBindings`), environment reconciliation (`envUpdate`), the separate
early pickup pump (`envPickup`), actor targets, transfers/inventory/late pickup
pump, world items, and NPC authority/camera/cell work. Each stage reports
`calls/total/max` in microseconds. These are inclusive wall durations (including
native waits), not CPU samples. Uninstrumented pre-engine work is not included.
Separate `renderLastMs`, `renderAvgMs`, and `renderAvgFps` values come from Ogre's
actual `Root::getFrameStats()` (rolling engine-render frames, not hook frequency
or OS presentation timestamps). Check `renderAvailable` before using them.
Measurement windows reset on loss of gameplay or a world/load/local-owner change;
startup and other sessions are not combined with the current live measurements.
The timer gate changes no replication cadence, native state, readiness or
interaction policy; Release contains no frame-cost instrumentation.

`ScenarioContext` contains:

- `GameWorld* gw`, `bool isHost`, `u32 localId` — Live world, role and assigned network player id.
- `unsigned long elapsedMs` — Before arming, milliseconds since local gameplay
  start; after arming, milliseconds since `onStart`.
- `unsigned int tick` — Scenario tick counter, incremented for each armed `onTick`.
- `bool peerReady` — Generation-scoped latch that an owned-entity batch was
  received. It is a streaming witness, not proof of current membership or READY.
- `u64 worldToken`, `u32 loadId` — Coordinator scope. On JOIN, `loadId` can name
  a pending load during preparation/transitions; nonzero alone is not admission.
- `bool gameplayLive` — Current safe native world, with no active/pending swap.
- `bool pairedWorldReady` — For opted-in cases, current accepted membership,
  live native gameplay, a nonzero completed host-issued load, full current
  procedural reconciliation, and environment readiness when enabled. HOST
  requires the accepted JOIN's actual READY for its current expected load and
  current procedural scope ACK/commit; JOIN requires completed READY with no
  pending load. The entity witness remains an additional prerequisite.
- `bool (*pickMintedProxy)(const unsigned int refHand[5], unsigned int outLocal[5], unsigned int outCanon[5], float* outDist)` — Optional replicator adapter for
  the minted proxy nearest a reference body. Check the pointer and return value;
  the local hand is for local orders, the canonical hand identifies its stream.

`class Scenario` has a virtual destructor and these callbacks:

- `virtual const char* name() const = 0` — Stable scenario id.
- `virtual bool requiresPairedWorld() const { return false; }` — Opt into strict
  paired-world admission. The procedural bed and lifecycle cases opt in;
  existing solo diagnostics retain peer-witness OR timeout admission.
- `virtual bool readyToStart(const ScenarioContext&) { return true; }` — Extra
  current native fixture check, called only with strict paired-world readiness.
  Procedural cases require the complete native census, target region/bed in the
  same nonzero world/load/epoch, and lifecycle participants/preserved fixture.
- `virtual void onAdmissionFailed(const ScenarioContext&) {}` — Terminal,
  native-pointer-free failure notification. Lifecycle cases still emit their
  required declaration and failed readiness phase when never started.
- `virtual void onGameplay(const ScenarioContext&) {}` — Optional pre-arm
  callback on safe native gameplay ticks, including the arming tick. Pin/hold
  baked subjects and prepare pre-transfer fixtures here; the lifecycle HOST
  player-bed seed intentionally precedes bootstrap save transfer.
- `virtual void onStart(const ScenarioContext& ctx) = 0` — Called once, **before
  the engine tick**, after admission. Legacy cases use the first owned-entity
  batch OR timeout (zero permits immediate admission). Strict cases require
  current paired-world readiness AND their fixture check; the same timeout,
  including zero, is instead a rejection deadline. Rejection logs one terminal
  `SCENARIO RESULT FAIL` and uses the normal bounded hold/self-exit without
  `onStart` or `onTick`; later READY cannot resurrect the case.
  `elapsedMs` is zero at executable start.
- `virtual bool onTick(const ScenarioContext& ctx) = 0` — Called **after
  replication apply** while armed. Return true to finish; the caller reads
  `passed()`, logs `SCENARIO RESULT PASS|FAIL`, then begins the capture hold.
  Completion does not itself exit the process.
  Strict procedural ticks keep phase deadlines running through intentional
  unload/reconnect transitions without unsafe native dereferences; they do not
  require initial paired readiness continuously or reuse stale census proof.
- `virtual bool passed() const = 0` — Final in-plugin verdict.

The lifecycle is implemented in
[`Plugin.cpp`](../src/plugin/Plugin.cpp) (`tickScenarioStart` / `tickScenarioTick`).
`Scenario* makeScenario(const std::string& name)` returns an allocated scenario,
or zero for an unknown name. The registry in
[`test/Scenario.cpp`](../src/plugin/test/Scenario.cpp) chains the probe, movement,
NPC, combat, medical, inventory, world-item, character-state, building and
session domain factories. Each domain's maker contains its current names:
for example, `leader_move` in
[`ScenarioMovement.cpp`](../src/plugin/test/ScenarioMovement.cpp) and
`inv_regear` / `inv_nested_bag` in
[`ScenarioInventory.cpp`](../src/plugin/test/ScenarioInventory.cpp).
Use that registry rather than a historical two-scenario list.

## 10. Wire protocol (`netproto/Wire.h`)

[`src/netproto/Wire.h`](../src/netproto/Wire.h) — namespace `coop`. Plain C++03,
little-endian, one-byte-packed structs sent as raw bytes. The handshake checks
`PROTOCOL_VERSION`: Release uses **88**; Harness with
`KENSHICOOP_NET_DIAG` uses **91**. The native transport/provider ABI remains **3**.
Mismatched protocols are rejected; the build/release version is a separate axis.

The live packet set covers owner-tagged entity batches and transition events,
inventory/equipment snapshots, cross-owner transfer intents and verdicts,
bidirectional world items, medical/stats/stealth state, buildings/production,
money/faction/time/speed, coordinated save/load streaming, NPC census and player
rosters. `Wire.h` defines the current tags, fixed headers, trailing payloads,
limits and per-packet authority contracts; the removed protocol-5 packet list
is not a compatible interface.

Inventory transfers carry complete bag children (or an explicit empty bag),
and successful ACKs carry the contents actually captured from the source.
ACK quantities never include a fabricated source shortfall. Spawn descriptions
also carry a merchant's five-field `shopHome` handle for binding the native
shop's furniture inventory, not merely copying NPC pockets.

Complete inventory snapshots are revisioned, digest-checked assemblies of up to
4096 entries, in frames of at most 64 entries. `parentIdx` names the particular
container instance; equal bag templates do not make their contents interchangeable.
Native commerce/extraction intents carry operation IDs and source revisions;
commerce additionally binds an actor revision and a native price quote. HOST
verdicts and exact actor checkpoint acknowledgments fence further mutations.
Checkpoint ACKs and non-transfer operation requests terminate at HOST, never
relay to unrelated JOINs. Merchant drag selections retain their selected quantity;
HOST executes native one-unit player trades and acknowledges only conserved
source/destination units, including a partial result. The full-selection quote
constrains each native price. Held native cursor state defers reconciliation and
commerce admission until the physical source baseline is restored. Native drag,
refusal recovery and nested-bag gameplay still require paired in-game verification.

Procedural scene controls use the selected native provider's reliable gameplay
lane. `ProceduralObject` is a packed 274-byte descriptor; its control packet is
316 bytes. World/load/region/incarnation/epoch fencing, explicit snapshot
BEGIN/ROW/END, count/digest checks and committed current membership prevent
partial or stale snapshots from satisfying readiness. Regional packets echo
JOIN's positive `scopeId`; retries retain it, while unload/re-entry or a changed
native load invocation consumes a new nonce. Delayed catalogs, ACKs and RETIREs
from a retired scope cannot authorize the replacement, even at the same HOST
catalog epoch. JOIN sends ACK only after the complete native set matches.
Rotation comparison normalizes the full quaternion, including equivalent
`q`/`-q`; yaw alone is insufficient for beds placed on slopes.
Scope membership includes only enabled regions, not every native loaded cell.
`PROC_SCOPE_COMMIT` uses scope zero and the count plus a nonzero digest of the
exact sorted active coordinate/scope membership; equal counts alone do not
identify a load incarnation. An empty scope likewise needs its empty-set digest
and a complete native registry. Pending retirements must be queued first, and
actual membership loss revokes the cached JOIN commit before publishing its
replacement. JOIN local READY waits for successful commit queuing.

`ProceduralRegionRead::sourceLoadEpoch` is a local native `loadItems` invocation
witness, not a network ID or proof that delayed generation has finished. It is
zero when unavailable and currently comes from the Harness native source registry.
Native source/provenance, complete repeated readback and live mutation fences
remain mandatory; observing a load invocation grants no creation/deletion authority.

Only positively identified procedural Camp Beds are managed across loaded
regions. Saved/player-built beds, including beds currently owned by the player
despite an older procedural birth record, are not deletion candidates. Unknown
provenance keeps that region incomplete and blocks READY; it must not be
silently reclassified or omitted to pass an admission test. Native creation
input provenance is captured before the factory consumes or mutates save state.
Native deferred creation, complete zone census, occupancy and AI/reference
safety checks belong to the engine adapter, not packet validation.
`procedural_beds_outside_lifecycle` extends the Hub full-set/use probes to
streamed regions; existence of the scenario is not a passing native result.

Loose environment reconciliation remains Harness-only. Harness freeplay enables
it by default; scripted scenarios opt in with `KENSHICOOP_ENVIRONMENT_ITEMS=1`.
Release keeps it disabled. `readNativeEnvironmentGroupSource` identifies
only independently observed, still-registered factory group roots, their full
native handles, source namespace/instance and current identity generation.
The opaque `itemGroup` pointer is compared, never cast or dereferenced; missing,
ambiguous or truncated provenance stays protected. A null native home is observed
absence, not missing provenance. Observation alone does not adopt or delete saved
children. Character-owned anchors require authenticated actor bindings and fresh
full-hand validation. Typed active-platoon membership can resolve a still-live
owner omitted from the main character update list; this does not grant READY.
JOIN seeds byte-identical CHARACTER owner anchors once per synchronous read-only
snapshot-binding pass, not once per item referring to that owner. Every item
still validates independently; distinct stream owner, full hand, SID or saved
instance takes the original native uniqueness/liveness/ownership path. Only
successful proofs are shared, and only until the end of that pass, before any
capture/reconciliation or native mutation. Borrowed anchor storage is cleared
each pass (capacity retained); a native origin-revision change during seeding
revokes readiness. Nothing is trusted across frames, loads or reconnects.
This experimental path is not a completed fix for all saved-world items.
Restored group roots retain their constructor provenance separately from their
current native `insideBuilding` link. The reader checks the latter against the
native saved capsule before using it as a parent; a null constructor home is not
evidence that a restored group currently belongs outdoors.

Public90/private93 keeps the 32-byte `EnvironmentGroupPlacement` layout but
changes its meaning to immutable constructor **world** placement. Public89/
private92 used raw factory XYZ/quaternion; those arguments are building-local
for interior groups, so repeated templates in different buildings collided.
The validated native `BuildingItemGroup` constructor hook observes its actual
parent argument, including an explicitly null parent on the outdoor call path.
For a proven parent, placement follows Kenshi/Ogre:
`worldPosition = parentRotation * localPosition + parentPosition` and
`worldRotation = parentRotation * localRotation`. The full registered parent
hand and transform must remain valid across the one original constructor call.
Local input is copied before native work is consumed, with nested/deferred
factory spans isolated. Unknown parents, unsupported native call sites and
ambiguous constructor bindings fail closed; they never fall back to a raw
local key. Placement is not current pose, randomized contents, a local handle
or a synthesized UID. Genuine saved identities still use an entirely zero
placement, and atomic saved-alias promotion still clears it.
Exact full-key collisions and malformed/unproven inputs remain fail-closed.
Lookup, restoration capsules, empty-slot receipts and pickup bindings retain
the full key and existing ownership/lifetime/generation fences.

Current HOST/JOIN snapshots, digests and independent physical-room source
records include placement. Both peers therefore need the same protocol version.
Pickup diagnostics carry `groupPlacement` as exact32-byte hex; independent
deadline-fingerprint projection undoes/reapplies those actual bytes rather than
assuming a zero suffix. JOIN does not allow interaction with an unresolved
group merely because its source lookup is incomplete. UI readiness now consults
current loaded-region proofs and current peer ACKs, not just the bootstrap
save/READY latch; this change does not add a new live-world time-hold policy.

The parent-composition regression cases cover repeated local templates,
noncommuting rotations, idempotent complete snapshots, unknown-parent rejection
and composed world bounds. A separate smoke linked to the installed Ogre DLL
matched five parent transforms byte-for-byte. These checks do not certify
first streamed-city HOST/JOIN parity, pickup, reconnect or unload/reload in
Kenshi; that acceptance remains open until exercised on the candidate.

Full-room certification additionally requires the actual current-load JOIN
`READY->host`, the latest corresponding HOST `READY<-join` and automatic
`HOST RESUMED` before all sixteen physical observations. A later bootstrap
hold or a different-load READY cannot reuse an earlier release. Scenario
readiness markers and successful save delivery alone do not satisfy this gate.

Fresh loose Item births may also occur inside the typed native nest-generation
scope without passing through `RootObjectFactory::create`. Their provenance is
captured at native creation/activation from that positive current scope, not
from a null save pointer. Nested unknown work shadows the outer generation
scope; saved-load and replica guards remain in force. Deferred creation retains
its exact source ticket. These witnesses do not grant authority over previously
unclassified saved objects.

A bootstrap zone save is not a procedural birth boundary. A positively witnessed
loose birth without an observed saved output retains its real runtime identity
whether it predates, coincides with or follows that save. The sealed world/load,
nonzero bounded birth revision, exact native incarnation, generation, ownership
and complete physical census remain mandatory. An actual serialized output
always takes precedence and still requires its strict saved-input alias; missing
output alone never supplies procedural provenance or a fabricated saved UID.

The Harness-only `captureGlobalEnvironmentItemCandidates` is an independent
read-only Item-registry census, not creation or deletion authority. Every raw
slot must close unchanged; a repeated pointer emits only from its directly
validated current canonical slot. The native reserved-slot marker is not a
physical Item. Unknown live identity, pending native work and incomplete coverage
prevent certification. This census is excluded from Release.

`readNativeZoneLoadedItemSource` separately reports copied provenance observed
inside the native `ZoneMapContent::loadItems` scope. Reload revocation and
full-hand, borrowed-pointer, generation, zone-epoch and revision checks guard
those process-local records; they are not proof of current physical membership.
The complete native census and its before/after fence bind that membership.
`loadedSource` rows retain their raw local saved UID and are never procedural
creation/deletion authority. Native save serialization can renumber those UIDs
without changing the objects. A cross-peer association permits only that UID
difference after a bidirectionally unique match of all remaining descriptor
fields and a fresh readback of the same full native handle, identity generation,
source revision and ground membership. Only a complete, matching set/digest
publishes the read-only HOST UID/network-ID projection; ordinary capture must
revalidate the raw objects before applying it. Scope changes or failed capture
revoke readiness and aliases, invalidate previous census fences, and cannot be
undone by a later successful ordinary capture alone.

Native NPC squad separation can change the saved platoon/member descriptor
without replacing the registered Character. `detachFromTownAI(GameWorld*, Character*)`
captures that body's genuine local source descriptor before the original native
call. Subsequent environment-owner reads retain it only while the same complete
registered hand, SID, faction, world and identity generation still validate.
World/generation changes clear the bounded cache; a failed capture does not
suppress native squad separation. Received canonical keys never create these
local provenance records, and the existing unique-owner resolution and exact
descriptor/key roundtrip remain mandatory.

Pickup additionally requires the exact captured hand, current region, generation,
fence and freshly matching item/ground state. Missing or changed rows block
readiness; a successful save transfer alone cannot certify them.

Native inventory provenance is recorded only after a successful original add/equip
with positive physical membership, or after a drop with positive membership
before and physical ground membership after. The witness closes the immediate
inventory, root owner, full item handle and both identity generations; a stale
world transition rejects the journal update. This tracking also covers native
inventory callbacks outside the bookkeeping thread without publishing transfer
edges from that thread. Repeating an already recorded exclusion is idempotent
and does not revoke readiness again. Neither a null save-state pointer nor an
activation caller address grants this provenance. Native off-thread/drop
coverage and full physical-room/pickup acceptance still require gameplay proof.

Original-world pickup uses `INV_OP_WORLD_PICKUP`, not a merchant-stock operation.
Admission binds the exact source hand and complete source epoch/digest to a
frozen full actor BEFORE checkpoint. JOIN defers its native order; HOST performs
the native pickup once and publishes the conserved actor/source outcomes.
`INV_FLAG_WORLD_BEFORE` and `INV_FLAG_WORLD_AFTER` distinguish those checkpoints
from ordinary inventory refreshes. Ordinary inventory synchronization retains
its publisher; the environment-only path publishes only when that publisher is
disabled. A failed same-generation partial actor installation must recover its
immutable preimage before a terminal rejection releases the mutation fence.
Operation journals and pending state use owner/world/load/transfer-ID keys.
Both accepted and rejected world ACKs echo the world token and HOST-issued load
ID, preventing a fresh JOIN's reused local counter from accepting an old verdict.
Reservation proof and release use the same load fence. Public88/private91 uses
the 257-byte request and 49-byte ACK; ordinary ACK world/load fields must be zero.
Claimed-player checkpoints resolve the exact full current player hand through the
unique live owned squad roster, including matching faction/platoon membership;
NPC-only identity helpers do not admit a player pickup checkpoint. HOST checkpoint
publication, JOIN installation/readback and retained bindings share this rule.
The transport/provider ABI remains3; older wire formats are rejected, not adapted.

With both `KENSHICOOP_HARNESS` and `KENSHICOOP_NET_DIAG`, a standalone
procedurally generated Item may retain its real `NEST` persistent owner;
a protected zone-loaded ITEM may describe the same owner without becoming
mutable. NEST parent/proper-owner anchors and group-owned NEST links remain
unsupported. The adapter uses the public `hand::getTown`/`TownBase` interface,
checks the exact full local handle and nonplayer/liveness state, and requires
a real nonempty SID plus exact finite XYZ as the owner address. A real public
instance UID is included when available; an actual null/empty SDK UID is an
entirely zero-filled field, never a wildcard. Complete public nest-registry
enumeration must find exactly one matching address with the same full
descriptor, local pointer and full handle, followed by fresh registry/owner
readback. Ambiguity, unreadable entries or changed state keep the region
incomplete. Native creation resolves that exact current owner and preserves it;
it does not create, remove, activate or reassign the nest. A present native
TOWN/NEST handle must not be mistaken for absence because its index/serial
words are zero.
Existing generated-row matching also compares the complete NEST descriptor
exactly; ordinary native placement tolerance must not merge distinct owners.
The actual private88 run confirmed the typed accessor succeeds but public UID
is unavailable for the affected owner. Private89 absent/present UID snapshots,
exact witnesses and all four build-macro combinations pass portable checks.
Private89 native runs reached complete current-scope reconciliation and client
READY, including matching four-record snapshots for region 19,31, but the first
HOST pickup did not reach JOIN's mirror of the recipient inventory.
After the original-world checkpoint bridge, separate private90 native cases
passed both HOST-initiated pickup (43 complete paired observations) and
JOIN-initiated pickup (39). These compared complete current HOST/JOIN native
sets and actor inventories, including source disappearance and conserved units;
they are actual gameplay results, not protocol-only tests.
The same-build lifecycle case still failed: guards knocked out and carried
the actors after the pickup, so native departure, unload/return and fresh-load
reconnect proofs were absent. Startup serialized-child/live-census disagreement
also resolved before admission in the successful cases; it is not by itself
proof of a corrupt save or permission to normalize a group to guessed emptiness.
The later public88/private91 reconnect-key correction has a reproduced
old-helper conflict/new-helper admission result and passing packet assertions in
both build modes. Earlier private91 native runs with ordinary inventory
synchronization observed ON at both peers passed HOST pickup (41 complete
paired observations, 40 AFTER) and JOIN pickup (39 paired, 38 AFTER).
For the tested original quantity-one child, the current region's physical
units changed from 59 to 58, only the recipient gained one, and the empty source
group remained explicit. The catalogue's 69 rows include empty groups; neither
69 nor the 128-row loaded-region catalogue is a physical-prop count.
The later `d3efd997` Harness code and prepared-launch runner also passed fresh
HOST-pickup (37 paired observations) and JOIN-pickup (38 paired observations)
runs with ordinary inventory synchronization ON. Both used the original full
region set, unchanged deadlines and native pickup orders; neither exercised
region unload/return or retained-journal reconnect.
Neighbor and zero-region transport coverage is not complete paired physical
inventory proof for every neighbor, nor permission to adopt unknown objects.

The private91 lifecycle run remains RED. Its bounded travel trace confirms
matching full actor identities and successful terrain/furniture/call guards,
but actual position readback fails the destination bounds on both peers.
Native unload/return is therefore unproven. JOIN did reconnect into load2, but
repeated serialized-child/live-census disagreement prevented final readmission.
Offline full-log tracing attributes all 53 failing paired AFTER observations to
29 unrelated group children clearing `ENV_VISIBLE` and changing their native
fingerprints identically on both peers. Actor identities and recipe units remain
conserved (recipient 0→1, other actor 0→0, total 1→1). The cause of that visibility
transition and validity of exact baseline immutability remain unresolved; no
comparison guard has been relaxed.
Do not replace a supported movement contract with private ragdoll calls,
fixture normalization, shortened actor rosters or fabricated phase success.
Full acceptance, including SDK group operations and retained-journal reconnect,
remains withheld. ENV authority remains opt-in and defaults OFF in Release.
The empty-census/one-serialized-leaf rejection has an observation-only Harness
dump capped at eight events per process, sixteen rows per typed scalar map and
128 bytes per dynamic string. It records source/container ownership and actual
leaf fields; serialized IDs are not treated as proof of a live Item hand.
The typed Item-serializer hook provides scoped native membership evidence in
both Release and Harness; it is not a Harness-only diagnostic prerequisite.
It binds the current full live hand, exact group and returned leaf to the same
capsule. The original serializer executes once with unchanged arguments and
return. Missing or ambiguous membership fails closed. Harness diagnostic output
is separately capped at eight events and 160 bytes of dynamic identity text.
The preserved constructor UID is not a new registered-source lookup.
Actual dual-window execution installed the optional typed hook on both peers
and produced fault-free full-handle/group/returned-leaf associations within
the eight-event cap. The initial JOIN rejection correlated with the same live
Item before/during physical creation (`_isPhysical=0`), not an invented empty
group or a held-inventory item. Once physical creation completed, the same hand
entered the complete set and was subsequently picked up by JOIN with conserved
units. Physical shelf props still reported `onGround=0`; that predicate alone
must not classify them as absent. This boot-time observation does not certify
later lifecycle/readmission behavior.

The bounded opt-in ENV lifecycle observer also samples live native membership
during bed-lifecycle readiness loss, subject to the current completed HOST load,
positive native revision and complete bounded registry checks. This prevents a
stopped paired-ready scenario census from being mistaken for current streaming
state. These records cannot authorize a census, phase, mutation, or READY.
Diagnostic sampling has its own clock; it must not consume the stateful scenario
evidence timer or suppress the formal lifecycle census.

Logical group serialization may precede physical creation. A complete occupied
region row additionally requires the exact current child to be native-physical;
an incomplete row cannot be omitted or treated as an empty slot. A pending
native load retains its exact borrowed capsule until physical/mutation safety
is proven rather than starting another creation. Logical/counted agreement alone
does not establish full-room acceptance: independently captured native physical
sets and ordinary pickup conservation are separate requirements.

Protected zone-loaded items use the exact saved source key before any read-only
cross-UID association. Distinct saved keys may legitimately have identical type,
quantity, pose and ownership; equal physical state is not an identity collision.
A native load can reserialize these UIDs differently on each peer, including a
permutation that gives an equal UID to a different physical item. Read-only
association may bypass such a contradictory key only when the complete protected
subsets have equal dynamic counts, unique local saved keys, and a unique
byte-exact full-state witness for every row in both directions. Source file and
zone must still match. Missing, extra, ambiguous or changed saved objects reject
this proof; no template, native UID or arbitrary state is rewritten. The proof is
local to one physical census and is recomputed after native mutation/recapture.
HOST ID retention, JOIN reconciliation, binding publication and pickup accounting
share this rule. HOST retains an existing live saved-item binding through ordinary
state changes; after a reload it cannot reuse an ID solely from a colliding UID.
Restoring a single `ENV_FIXED` mismatch requires one exact saved key in each full
HOST/native set, byte-exact remaining state, distinct native handles/source tokens,
current world/load/region/epoch witnesses and native ownership/liveness checks.
Only `fixedPhysicalPosition` changes. Every actual write invalidates the census
and readiness; binding and ACK still require a fresh complete readback.
This does not authorize creating a missing `NEST`, dropping its population graph,
or accepting a region whose native root/dependent objects have not reconciled.
A matching saved source key alone does not authorize changing its base template
or arbitrary serialized fields. Differences outside the verified `ENV_FIXED`
repair remain `protected_loaded_state` and cannot authorize regional READY.
The session can therefore remain unready after a successful native bed ACK;
that ACK does not certify the independent environment lane.

Native owner links use the engine's null-hand contract consistently in anchor
capture, group safety, child-state application and pickup admission: `NULL_ITEM`
plus native `hand::isNull()` is absent even if `setNull()` retained payload words.
Zero index/serial alone is not absence for a typed `TOWN`/`NEST`. Real owners still
require full handle identity, native liveness, non-player ownership and the
existing complete-source/census checks; this is not an ownership-check bypass.
The integrated native lifecycle run observed both actual region unloads and
new-epoch READY after returning, then refused reconnect READY when saved-item
persistent-owner `NEST` coordinates differed. Those parent-state differences are
not normalized away or repaired by changing a saved item's template.

The independent global Item census closes two complete native raw-registry walks.
A positive completed native destructor may certify aliases of a retired registered
incarnation. Reuse of its allocation by the byte-pinned base constructor alone does
not register a replacement and therefore does not revoke that proof. Every supported
add/addExisting/addToList entry revokes it before forwarding, including rejected,
nested, cross-registry and zero-index intermediate insertion paths. Constructor
calls still participate in revision/active fencing and cannot restore revoked proof.
Thread, world-generation, reset, hook-integrity and sticky-fault checks remain
mandatory. Type, vtable, invalid-key or null-canonical observations alone never
authorize omission. This covers the four pinned registration bodies, not arbitrary
unobserved/inlined writes by other native code. The census grants no mutation
authority and still requires empty native pending-message and kill queues.

Harness/NET_DIAG with `KENSHICOOP_NATIVE_WORK_TRACE=1` retains at most 32768
hook-return metadata events and prints at most 32 matching events at an existing
bounded first identity failure. `HandleList::add` records the actual list,
guardedly copied caller-owned output hand and native caller/image addresses;
constructors, registrations and completed destructor returns remain distinct.
Overflow, failed output capture and absent history provide no identity proof.
Recording does not change lifetime certificates, forwarding or admission.

`setNativeBootstrapWorldWork` installs the native paused-work and typed
`ZoneManager::spawnChecksUpdateThreaded` boundaries before the first world.
During bootstrap/reconciliation, an atomic hold stops new ordinary background
population simulation; calls already inside the original population function
must return before `nativeBootstrapWorldWorkCompleted` can certify the save cut.
The existing world/generation, origin and deferred-queue fences remain mandatory.
Native zone loading and deferred creation still run; the paused path processes
native system messages and delayed spawning without injecting normal AI or a
clock step. Clearing the hold restores ordinary population forwarding.
This closes population creation racing the HOST bootstrap save while JOIN loads;
it does not authorize importing arbitrary later NEST graphs, removing unknown
objects or acknowledging an incomplete region.

Harness/NET_DIAG with `KENSHICOOP_ENV_NEST_RESOLVE_TRACE=1` additionally observes
at most 32 distinct typed native NEST roots per world/identity generation. Two
bounded full original-platoon registry walks report actual `_homeTown` matches,
active/unloaded representations and declared character counts; at most 16 matching
rows are printed per root without truncating the counts. Stable observations,
including zero matches, are not complete population graphs or proof of NPC absence:
every row explicitly retains `graphComplete=0 authority=none`. These diagnostics
do not authorize root creation, item deletion, interaction, READY or ACK.

The same opt-in fresh-selection trace uses bounded Windows x64 unwinding at
the pinned selector/producer call edge to observe the actual producer's
entry/node registers. Unknown unwind metadata, a different caller, invalid
entry fields or changed source registration make that observation unavailable.
It records native target/mode, the `AreaSector*` list count/capacity and the
64-bit native membership count without calling placement or the RNG again.
These are candidate sectors, not persistent individual NEST placement markers.
Only copied producer-source strings and opaque entry/node tokens accompany
the matching synchronous factory call; borrowed pointers are not queued.
The sampled AreasList global is not a retained receiver lease, and the local
observation is neither a saved cross-peer identity nor mutation authority.

The selector trace also records the source's raw `objectReferences[listName]`:
ordered reference SIDs and all three `TripleInt` values, at most 64 entries per
observed call. Missing lists, empty lists, truncation and faults are distinct.
A second bounded read compares list presence, size and a diagnostic checksum;
it excludes lazy pointer caches and does not resolve references, invoke getters,
or make additional RNG calls. `stable=1` covers those raw fields only, not
resolved template graphs, cross-peer source identity, a lifetime lease or mutation
authority. Cross-peer comparison must inspect the copied rows, not trust the
checksum as an identity certificate.

Harness/NET_DIAG retains native NEST birth provenance separately from these
diagnostic sampling budgets. Saved births require the existing opt-in saved-Y
path's genuine owning category-38 load/instance scope, consumed native setup,
and unchanged source input after normal factory return. Fresh births require the
pinned producer/selector call edge, unchanged positive entry observation,
`BIOME_GROUP`/`nests` selection of `TOWN`, and its matching synchronous native
factory return. A null save-state pointer alone is insufficient. Source namespace,
record keys and template SID are copied; source/entry pointers confer no lease.
Fresh-origin capture continues after the 128-call source-log limit.

The bounded ledger admits at most 65,536 current native identities. It binds the
world/identity generation, complete five-word native hand, exact object and
canonical recipe to an occurrence and monotonic process-local token. Native zero
index/serial values remain valid. Identical observations are idempotent; conflicting
valid births poison the binding until exact retirement or generation reset.
Malformed/stale observations do not invalidate an existing binding. Native
`TownList::destroy` retires the exact incarnation before forwarding destruction;
an unavailable pinned retirement hook prevents admission. Connection-only resets
do not discard the HOST's still-current native births.

The original root-only NEST codec additionally requires the same retained token
and complete copied birth evidence before and after native serialization. Unknown,
retired or changed origins reject capture; existing worker, population, child,
source and readback fences remain mandatory. The current smoke producer runs
only in HOST snapshot capture; JOIN birth observation is not JOIN codec execution.
These historical tokens and native save-record keys are not cross-peer logical
identities, complete procedural graphs, root-import/deletion permissions or READY
authority. This does not enable reconstruction of dependent furniture or NPCs.

For certified NEST ancestry, a compact POD `NativeNestBinding` retains the exact
birth token/occurrence, native identity generation, complete hand, object/recipe
comparison tokens and kind. Nested procedural scopes copy it; delayed messages
and matching factory work retain their enqueue-time copy. Every factory-work
entry clears ambient parent evidence and restores only its own matched, still-
current queued binding. Unknown or stale queues cannot adopt a newer root
incarnation merely because its current native hand or parent address matches.
The native identity generation is distinct from the procedural scope generation.

The native Building factory captures this binding and its canonical input recipe
before the original call. A separate child-origin ledger retains the result only
when the exact returned Building/recipe/hand and native `_town` match that still-
current root birth. This observes all Building templates without enrolling them
in the legacy bed journal, generated-object IDs or reconciliation permissions.
Native constructor, destructor and registration hooks invalidate the raw child
address before their original call, outside the native lifetime gate. Conflicting
valid births poison ancestry until invalidation/reset; stale or malformed evidence
cannot poison an existing record. The ledger is capped at 65,536 entries.

The bounded NEST child census consumes this historical ledger in both read/fence
passes and checks the actual census root, full parent hand and native generation.
Copied rows expose `parentOriginKnown`, token, occurrence, kind, generation and
root-match status; reporting never dereferences retained pointers. Player-owned
children are not admitted or returned as qualified procedural ancestry, including
after ownership changes. Restoration outside a certified creation chain and
unknown/re-registered children remain unproved. Inspecting a current parent alone
cannot backfill missing historical evidence. Metadata lookup allocates nothing.

Callback/Layout/door references retain their existing destruction restrictions
but do not erase an otherwise proven read-only parent-source witness. These
bindings grant no removal, interaction, unsupported-category, full-graph or READY
authority. The child census continues to report `graphComplete=0`.

This flag also emits bounded, read-only `NEST-LINEAGE` events through the
existing delayed-message and factory-work provenance seams. A generation-local
occurrence, opaque message/work token and copied full native parent hand join
birth, first queue activation, matching consumption, nest entry/normal return,
queued work and bed birth. Nested scopes and matched work inherit only this
diagnostic key; provenance eligibility and queue operations are unchanged.
Logging restores LastError/MXCSR, never reads a retired root and stops after
512 rows per world generation (explicit truncation); activation batches cap at
64 rows. These events do not establish complete dependency or unload coverage,
source-owned import identity, mutation authority or READY.

`scripts/run_test.ps1 -ArchiveNativeSave` optionally retains the last completed
ordinary native HOST transfer after both owned games have exited cleanly,
before the unchanged fixture rollback. It correlates the current save request,
native save completion, settled folder and successful transfer ACK, then uses
the existing transactional copy and SHA-256 inventory checks for both owned
save trees. The actual output name must belong to the run's rollback scope;
the receipt distinguishes it from the input fixture name (the ordinary
scenario can save as `coopresume`). File payloads must match each other and the transferred file count
and byte count; empty directories are recorded independently. Evidence goes
to a new `OutDir/native-save-output/{host,join}` directory and a separate
`native-save-archive.json` receipt. Existing evidence and save/fixture/rollback
roots cannot be overwritten. This option does not change the scenario or
gameplay verdict, promote an output into a fixture, replay native load state,
or certify a full graph, cross-peer identity, READY or mutation authority.

`KENSHICOOP_ENV_NEST_CHILD_TRACE=1` adds a separate passive Harness/NET_DIAG
observation of each NEST's `TownBuildingsManager::buildingEntities` keys.
It samples at most once per ten seconds and 32 times per identity generation,
with bounds of 4096 roots and 4096 total keys. Two passes fence registry and
map storage, entries, native handles, raw poses, parent links and entity-array
shapes. Invalid entries remain visible and make that observation incomplete;
overflow, truncation and read faults also prevent a complete observation.
Capture-exclusive scratch pointers are cleared on every exit.
`complete=1` certifies this bounded manager-map observation only: the map is
not a complete persistent/live child census, and every result still carries
`graphComplete=0 authority=none`. It neither changes READY nor mutates roots,
buildings, native handles, UID values or manager membership.

Failed native child roundtrips also report `lookupFailure`: a different returned
building is distinguished from a null result. Null-result diagnostics pin the
original resolver and global zone-list accessors before inspecting the zone
slot, unloaded sentinel, container serial and local handle-list presence.
`zoneContentRead=0` means the loaded/active fields were not read, not that the
zone is known inactive. SDK zone-content inspection stays in `ZoneQuery.cpp`
because its foliage declarations conflict with the general engine headers.
`local_handle_rejected` does not reproduce historical handle-shift lookup or
establish destruction, stale ownership, permission to delete, or graph closure.

Harness scenario `native_nest_regions` is a separate, input-free actor-coverage
diagnostic for `(22,32)`, `(34,33)`, returns to the original fixture and a real
JOIN reconnect. It preserves the existing bed lifecycle scenario and its deadlines.
Initial arming requires paired world readiness. Subsequent staging of the exact
saved player roster requires current native gameplay, a completed paired-session
load, matching world/load scope and a live native GameWorld; regional reconciliation
is observed separately and is never promoted by the diagnostic. Target-furniture
use is not issued. Actor witnesses include full native handles, original XYZ,
actual XYZ and cells, complete native loaded-region membership and safety flags.
The driver emits each actual dwell start and observed interruption as well as
periodic samples; the oracle does not backdate a dwell from native counters.
The dedicated oracle requires every actor over all seven phases, sustained
12-second/13-sample dwells, a new completed reconnect load and the final 3D return.
Its verdict certifies route coverage only, not root agreement, bed parity, AI,
navigation, collision safety, `graphComplete`, READY or permission to mutate NEST.

Bed catalogues and native pose-fixture descriptors preserve the actual direct
`TOWN`/`NEST` parent rather than a nearest-town fallback. Native parent handles
can have zero index and serial: their presence is not inferred from those two
fields. Resolution requires the expected native type and an exact full-handle
roundtrip through the native accessor. The adapter's all-zero sentinel and
native `NULL_ITEM` remain absent; a parent descriptor also requires its SID.
Missing-bed admission still requires a unique resolved parent and the current
complete region snapshot before any removal or creation. A freshly generated
HOST NEST absent on JOIN therefore remains an unresolved dependency, not an
orphan-bed creation or permission to send READY/ACK.

`NativeEnvironmentRootState.h` additionally exposes a Harness/NET_DIAG-only
native **root-only source capture**, not a live JOIN importer. It serializes a
genuine owned collection/root-state graph through the original engine writer,
limits the complete file blob to 64 KiB, independently reads the full native
container and compares every saved record and instance, then repeats the native
serialization under unchanged world, identity, registry and source fences.
All three actual population-reference sets and the complete canonical original
home-platoon census must be empty. Native integer/float population declarations
can be positive planned budgets: they are preserved, never fabricated as zero.
Unsaved state-zero metadata, NPC ownership, native batchers, building/resident
dependencies and unresolved native work reject capture. Bootstrap alias capture
also vetoes this unrelated serialization, including a loaded-alias arm left
pending after a failed seal. The same opt-in trace attempts at most 32 distinct
genuine roots per world/identity generation, including roots without item rows.
Successful source capture grants no object creation, graph completeness, region
READY or ACK; full ENV item closure and a proven native consumer remain separate.

The population ABI gate also recognizes the accepted saved-Y adapter's own
`Nest::setup` entry detour. Admission requires the original pinned body before
installation, the exact owned E9/MinHook relay destination, an unchanged
remaining body and executable-image memory. The full patched-body fingerprint
and relay are rechecked at capture time; foreign or modified hooks still reject.
This compatibility exception grants no import, retirement or READY authority.

Native empty-root capture now requires the non-reentrant post-original
`NativeEmptyNestReadFrame`. For the pinned 1.0.65 image it validates the actual
`GameWorld::_AINonRenderThread` (`RenderTimeBackthread`, not `BirdManager`),
the native dispatch/start/stop/force-loop bodies and the SDK Boost mutex layout.
It retains the worker's completion mutex across both native producers, codec
readback and owned-source destruction. Admission and the final running-state
check only try locks; a busy worker or pending start rejects capture rather
than waiting or resuming simulation. This is a narrow read/native-save fence,
not exclusion of every engine writer or permission to import or retire roots.
The native HOST/JOIN lifecycle regression passed with 60/60 current beds,
unload/return/reconnect and same-bed use; 16 empty-root captures succeeded,
while three native-batcher dependencies remained rejected. Full dynamic-root
and child-graph reconciliation is not established by these results.

The native file reader reconstructs container-local numeric record IDs; these
are not cross-container identities. Codec comparison instead requires the full
exact-SID bijection and both containers' actual SID/numeric indexes and owners.
The independent producer-to-producer fence still requires identical numeric IDs.
Record `currentID`, gameplay maps, native handle fields, complete instance
topology and instance provenance remain checked; the numeric-ID distinction
does not authorize dropping any of them. Field-specific rejection reasons
identify the first failed native readback invariant.
Version-15 native files omit the instance `created`/`modified` provenance words.
The fresh native reader invoked with explicit `modIndex=0` must reconstruct both
as zero; codec comparison verifies that precise transformation. The independent
producer fence still compares both original words exactly. Record allocator
cursors are not covered by either transformation and must still agree.

After full-file comparison, capture also exercises the original
`GameSaveState::createFromSerialisedInstanceData` on the loaded collection's
actual instance, using a fresh native stack envelope. The pinned reader does
not clear reused state or set `firstTime`; its native constructor and reader
bodies are checked before use. Validation requires the exact canonical world
recipe, private source/instance/state pointers, copied instance key and pose
bits, including the native zero quaternion. A second full source comparison
rejects mutation by readback; the envelope dies before its owning container.
This is envelope reconstruction only: no factory, live `Nest::loadState`,
runtime-handle rewriting, root publication or READY permission is granted.

The native root-source codec roundtrip has been exercised on live empty NEST
roots with the independent producer fence intact. Roots with a `NestBatcher` or
other unsupported dependencies remain rejected. This experimental source capture
stays opt-in and grants neither graph-creation nor READY authority; it is not a
live root importer. A diagnostic-off room/pickup comparison does not prove one.

Native empty owner links follow `hand::isNull`: `NULL_ITEM` is absent even when
its payload retains old words. The adapter's separate all-zero sentinel remains
empty; other typed handles, including zero-index owners, are not discarded.
The same rule applies to standalone anchors and retained native group owners.

Harness with NET_DIAG also recognizes a saved native `ITEM` leaf that restores
a live `WEAPON` subtype, using the exact qualified source, live full handle and
actual object type. Snapshot validation, serializer aliases and readback
witnesses share that gated type policy. These loaded objects remain read-only:
recognition does not authorize replacement or removal. Release keeps the prior
loaded-ITEM-only policy; ARMOUR and CONTAINER are not activated by this change.

Room rotation comparisons project copied quaternions without changing native
state. The physical-room oracle decodes the complete typed record and compares
only its finite, near-unit WXYZ rotation using a sign-invariant normalized chord
bound of `4u/(1-u) + 32*epsilon64`, where `u=2^-24`. All other bytes and complete
one-to-one item/group multiplicities remain exact. Same-peer closure, including
untouched members in group mutation and pickup checks, still compares raw
rotation bytes exactly. Side-free binding/path diagnostics are not visit proof;
movement, roster, actor, READY and terminal records require the correct peer.
Historical native run101 on the constructor-ledger repair completed sixteen
paired physical-room observations across the original fifteen-second span
after one normal approach per peer. Each observed room contained 30 physical
items and 30 roots, with no unknown rows; these are observed counts, not a
fixed expected fixture. Both full-capacity global captures completed with
zero unresolved identities. This is evidence for that DLL/run, not final-DLL
pickup or reconnect/lifecycle acceptance.
Historical core103 control114, with INV/WORLD/CELL/ENV enabled and optional queue
diagnostic hooks disabled, completed both normal approaches and twelve paired
physical-room comparisons. HOST then encountered a readable raw alias whose
canonical native lookup failed while 92 native destructions were pending.
The exact hand had previously been witnessed in an NPC inventory. Null lookup,
old inventory provenance and a pending-kill count do not certify destruction;
the census correctly remained incomplete. No unresolved object was deleted,
ignored or credited as a complete physical observation.
Historical core103 run104 passed 21 paired native pickup comparisons only in the
isolated INV/WORLD/CELL-disabled profile. It is not ordinary-session acceptance.
Full-profile pickup115, also without optional queue diagnostic hooks, stopped
before interaction when HOST's ordinary native path failed4/detail4. Thus the
path failure is not established as a queue-diagnostic-hook effect.
A separate pinned native solver observation correlated status3/reason3
(search-state storage exhaustion) with native completed-message consumption;
it did not identify the originating production cause. The external debugger's
handled-detach correction was separately proven by a real 64-operation worker
and native game completion after detach; this is diagnostic correctness, not
a gameplay fix. No forced queue consumption, weaker census, extended deadline
or unverified navigation change is an accepted substitute.
Full-profile physical-room parity and ordinary pickup on the final DLL remain
open, as do reconnect/lifecycle checks. No release or user archive is certified
by the partial comparisons or isolated-profile result.

The approved native visit route now has two ordinary stages: a pinned outside
door waypoint, a native arrival witness, then the existing table waypoint.
`ENVVISIT ORDER` carries stage `ENTRY`/`ROOM`, attempts1/2, original timing,
world/load/generation, local actor and exact door identity. Exactly one
`ENVVISIT ENTRY` must occur between the orders, with `nativeLocationReached=1`
from the actual native AI query and diagnostic `nativeControllerReached=0|1`.
Current feet must independently satisfy horizontal distance squared strictly
below 144 and absolute height difference below 20 from the submitted outside
point. These are the supported native GOAP location bounds, not the controller's
separate transient `GOAL_REACHED` condition. Read-only native run121 captured
`AITaskSytem::chooseGoal` halting the exact local actor while its controller was
still `FOLLOWING_PATH`, before resetting the original destination; the original
Euclidean-three-units/controller-only approach gate was not the native move
completion contract. Run121 remained a failed visit with no physical samples.
READY and the wrapper terminal require both submissions; neither stage resets
the original 40-second approach bound. Correcting route evidence alone does not
certify physical parity or pickup.

The table fixture is resolved from the complete closed native BUILDING registry,
its original SID/pose and actual persistent room parent, rather than a five-word
hand copied from another save. Both native movement submissions and every
physical sample must retain that exact observed incarnation; both peers must
also agree on it. Harness-only `ARM_ENVIRONMENT_VISIT` on the existing ordinary
bootstrap command mailbox can arm this same observer before native gameplay
and networking start. It does not reset the native admission clock or enable
autoload/autoconnect. Physical parity alone does not cover a changed NPC owner:
that regression additionally requires a real pre/post-native-detach identity
change for an owner present in the actual observed room.

Native run124 on build122 passed 16 complete paired physical room samples over
15 seconds, but the subsequent full-profile pickup run125 stopped before its
observer admission: a peer-replicated inventory drop became an unclassified
display object and revoked regional readiness. `dropItem_hook` must collect and
commit its exact pre-inventory/post-ground provenance even while `g_invVetoSuspend`
suppresses packet echoes. The existing full owner/item hand round trips,
membership, generation and post-drop ground checks remain mandatory; the
outbound edge capture policy is unchanged. A packet or matching SID alone does
not classify an object, and full-room parity alone does not certify pickup.

The full-room observer's initial admission also requires an empty native
`sysMessageList` and all three `killListPhase0/1/2` queues. Native run128 entered
JOIN's first census with aggregate pending-kill occupancy343 and868 failed
identity checks across both passes, not868 proven distinct dead objects.
That failed run is not parity proof. This guard waits for the selected native
work queues to be observed empty before the existing40-second approach deadline.
It never drains work,
certifies a missing lifetime record, skips an unknown object, or discards a
failed sample after observation starts. Every one of the sixteen full physical
samples must still close independently with zero pending work and unresolved
identities.

Private same-machine visit runs receive a fresh runner-owned
`KENSHICOOP_ENV_VISIT_PAIR_NONCE`. Separate HOST/JOIN manual-reset events are
scoped to that nonce, authoritative world and load. Each signal follows that
process's current native room/admission checks, is withdrawn on candidate loss,
and expires on every terminal. The events coordinate observation timing only:
they never grant runtime READY, a native census certificate or a peer-room ACK,
and never rebase either clock or reset the original deadline. Native run130
produced16 complete physical observations on each peer with zero unknowns, but
its observation windows started about7.3 seconds apart; the paired gate correctly
failed. No wider timing tolerance or parity success is inferred from that run.

`environment_items_squin_full_room_visit` is a separate opt-in native journey:
Hub20,32 to the user-observed Squin18,35 destination, a real loaded merchant
room's door, then its native furnishing waypoint. Every local destination must
naturally finish before paired observation begins; indoor membership alone is
insufficient. The observer-only `environment_items_squin_full_room` requires
both claimed owners in that exact room, a positive newly streamed template root,
current runtime scope/epoch and the unchanged complete16-pair physical oracle.
A save that already contains the Squin region cannot substitute for late
generation. The original Hub fixture and its admission guards are unchanged.

The native visit now submits the actual direct player task through the SDK
`Character::addOrder(..., MOVE_CUS_ORDERED, ...)`, not
`Character::setDestination`'s free-will task. Submission requires the current
locally owned native/canonical actor and exact destination-room identity;
the observer requires both `nativePlayerOrder=1` and `exactQueuedOrder=1`.
This queue witness does not certify movement, arrival, room membership or pickup.
The existing arrival checks, complete roster/physical comparison, deadline,
clock policy and no-global-input restriction remain unchanged.

On2026-10-26 the reported JOIN log contained10,633 rejected pose-fixture
creations for11 full wire identities: SID`16851-gamedata.base`, requested owner
`200-gamedata.base`, native owner`nofac`, floor0, outsideFurniture=false and no
town/room parent. `materializePoseFixture` now restores the already-resolved
requested faction only on the same fresh, live full-native-hand object, with
no door, attached doors or own interior. Complete native descriptor reread and
strict rejection/owned cleanup remain mandatory; no retries, readiness bypass
or replication-rate changes were added. The bounded Harness owner logger is
also safe when the parent is null.

The opt-in `pose_fixture_outdoor_owner` native regression passed on both peers
with the current core/UI build (`reported-room-pose_fixture_outdoor_owner-20261026T1840589662147Z`).
It selected a real loaded SID16851 template, created an absent parentless
floor0/outside=false object for native faction200, then proved actual descriptor,
unique physical root, later reuse of the same full hand/object and unchanged
nearby fixture snapshots (36 HOST,26 JOIN). Engine integrity and owned-process
cleanup passed; the original save was unchanged. This fixture proves nearby-Hub
creation/reuse, not Squin room acceptance. A subsequent native Hub-to-Squin
journey (`reported-room-environment_items_squin_full_room_visit-20261026T1848260439064Z`)
also exercised the actual outdoor-camp owner correction:12 fresh objects changed
from native`nofac` to the requested faction, each passed strict descriptor reread
and minted once, with no rejected or repeated creations.
Neither result alone proves that the reported3FPS in Squin has been eliminated.

The environment performance fix resolves child ownership once per complete
capture, rather than scanning every native child again for each source group.
Point lookups still validate their selected full native hand; registry retirement
remains at capture, registration and saved-alias boundaries. Group preflight
requires the same update's complete, current census: exact matches select one
full-hand/source/child witness instead of serializing that group and enumerating
the whole world again. Live physical, template, all three unique-anchor,
generation and revision checks remain mandatory. Changed groups retain strict
native-save preflight and fresh post-mutation observation; no prior-update
census, reduced scan frequency or READY bypass is used.

The bounded comparison against
`reported-room-environment_items_squin_full_room_visit-20261026T2132057169720Z`
uses each peer's first Squin18,35 acknowledgement and the next eight seconds of
actual Ogre rolling frame statistics. Both runtime catalogues acknowledged299
objects with digest`eca90e5d`; the fixed internal100ms ENV ceiling passed.

| Measured JOIN streaming-phase metric | Before | Candidate |
| --- | ---: | ---: |
| Maximum ENV update, ms |155.1663|93.0757|
| Minimum rolling-average FPS |28.97|59.99|
| Median rolling-average FPS |50.235|104.775|
| Inclusive ENV work, ms per wall second |435.2578|245.3408|

These are eight logged windows per JOIN run, not independent frames or a
controlled identical-seed benchmark. The candidate had no rejected/faulted
fixture creations. The unchanged physical Squin journey still failed its
240-second deadline before room observation (zero physical pairs); streaming
catalogue agreement and this performance guard do not certify room interaction,
pickup, unload/reload or elimination of the original user's3FPS reproduction.

The same candidate passed the fresh
`reported-room-environment_items_full_room_visit-20261026T2138289667688Z`
regression:16 paired independent complete physical-room comparisons in Hub,
native health/integrity and owned-process cleanup passed, and the original save
was unchanged. This does not certify Squin interaction, pickup or lifecycle.

The first private92 native journey on2026-10-25 failed: the engine accepted one
normal destination order per local actor, but neither actor left Hub before the
240-second scenario deadline. Complete engine archives reported no double
destruction or dangling zone entries; the original user save remained unchanged.
There were zero Squin physical samples, so late-streamed parity, cross-peer
factory-placement stability and Squin pickup/reload acceptance remain unproven.
Successful packet/state tests are not a substitute for that gameplay result.

The final private92 core/UI rebuild passed the original native Hub visit on
2026-10-25 (`reported-room-environment_items_full_room_visit-20261025T2159070482767Z`):
both actors entered normally, and16 paired complete observations agreed on the
room's full30 physical items and30 procedural roots with zero unknowns. Engine
integrity and owned-process cleanup passed; the user save was unchanged. During
the fully contained14 one-second observation windows, median Ogre rolling
average FPS was158.50 HOST and153.19 JOIN; these are not independent frame counts
or a controlled before/after benchmark. Inclusive ENV work was35.87 and212.05
milliseconds per second respectively. This is saved-Hub regression evidence,
not evidence of successful Squin generation, pickup or region reload.
The final v100 packet runner passed605/605 checks; native frame/state/NPC
assertions, HARNESS placement assertions, real GNS core consumers and both
full-room/seven-sync semantic regression families passed. The earlier aggregate
verification run failed on unmigrated pickup fixtures; the corrected family was
rerun independently and passed, rather than rewriting that failed receipt.

Pickup evidence includes a complete native inventory checkpoint for every
current claimed actor, not only a sum for the selected recipe. Scoped `INVROW`
records carry each physical hand, ordinal, parent index, item identity, quantity,
quality/level, equipment slot/section and lock/metadata state. The `INVENTORY`
closure explicitly supplies `inventoryCount`, `inventoryComplete` and
`inventoryConserved`; zero rows require a positively captured empty inventory.
Metadata apostrophes, percent signs, control and non-ASCII bytes use lossless
percent encoding in both world-item and inventory rows.
The native comparator and independent oracle conserve every identity/container
subtree, allowing native stack packing/reordering while permitting only the
selected pickup delta for its recipient. Deeper-than-supported parent trees,
duplicate hands, partial checkpoints and failed non-lifecycle post-baseline
observations fail closed. Native run127's old gate checked selected-recipe
totals and skipped incomplete samples; its actual pickup and one-time native
recipient proof are not sustained full-inventory acceptance of this contract.

Same-machine paired acceptance records the actual `GetTickCount()` at entry to
each physical-room/pickup sample and immediately before a native pickup call as
`tick`, alongside unchanged `startTick` and local elapsed `t`. The consumer
requires all three, checks the original elapsed timeline (including uint32
rollover), and compares peers and pickup ordering using the absolute tick.
The existing 1500-ms skew, 1000-ms collection window, local cadence, six-second
pickup interval and original scenario deadlines are unchanged. Windows ticks
are not a clock-synchronization mechanism between different computers.
Native run133 exposed the former oracle defect: READY ticks differed by 16 ms
while local elapsed values differed by 5891 ms; its sixteen item/group
comparisons agreed, but its existing FAIL receipt is not rewritten as PASS.
The new diagnostic schema requires a new compiled run.

Every complete pickup observation must conserve the world as well as full actor
inventories, including observations with no eligible peer-time match. An
unchanged old-epoch source may precede replication; a consumed source must obey
the existing exact native group/standalone transition. Unrelated world objects
cannot change merely because that observation is unpaired. Lifecycle-only
pending rebind observations require the explicit native rebind/stabilization
witness for that transition and never count as complete AFTER samples.

Ordinary JOIN-owned group pickup additionally distinguishes an authenticated
source-only HOST catalogue transition from a failed native capture. The
Harness-only `observePickupHandoff` adapter is read-only; it cannot grant READY,
acknowledge a snapshot or authorize another pickup. A pending checkpoint retains
the real last-applied epoch/digest and uses `pending=1 authority=none`,
`handoffBasis=host_catalogue`, actual `targetEpoch/targetDigest` and native
`identityGeneration`. Every native row has baseline evidence identity with
`bound=0`; each occupied row separately reports `interaction=-1`. Complete
native world/protected-set/all-actor inventory closures remain mandatory.
The independent consumer conserves all unrelated objects and nonrecipient
inventories, allowing only the selected source removal and selected recipient
gain while this operation is in flight. Pending checkpoints are not CURRENT or
AFTER acceptance: closure and all eight conserved AFTER pairs must match the
exact advertised target on both HOST and JOIN before the unchanged deadlines.
Sample generation is pinned to the actual native visit ROSTER and RAW-BEGIN.
An empty selected group may expose a different native respawn deadline while
its exact authoritative retirement operation is still retained. Normally the
old child remains in the native queue; after native disposal, a pending observer
instead requires an already-loaded zero-instance capsule, fresh native serialized
empty membership, exact source/pose/clock/parent owners, mutation safety and an
unchanged queue state. This bridges adapter-publication latency without declaring
completion, changing recovery, granting READY/ACK or counting an AFTER pair.
The real pickup regression exercised this nonqueued branch and passed 33 paired
full scoped world/all-claimed-actor inventory comparisons. A separate intermittent
raw-alias admission failure remains unresolved; this result does not certify it.
Such a row requires
positive retained-operation evidence and explicit `emptyTransition=1`,
`emptyExpectedNative`, `targetNative`, `targetRespawn` and
`nativeOperationPending=1`. The producer derives the exact intermediate object
from the authenticated target, changing only its observed deadline; the
consumer independently projects the FNV fingerprint across only that
quantized float and the zero loaded-source suffix. The projected signature and
deadline must match the real paired target. Raw state stays unchanged and
unbound; arbitrary hash differences, unknown operations and incomplete
captures still fail. No replica inventory grant or actor checkpoint is
inferred: group pickups do not publish the loaded-source relocation grant.
For unrelated saved props, the pending capture keeps actual raw JOIN source
UIDs and native hashes. A separate baseline-alias evidence copy is permitted
only for the same exact local source, full physical handle, generation, record
token, native-ground membership and unchanged native semantics, with a current
readback revision no older than the baseline. The consumer validates
`baselineNative/baselineLoadedSource/baselineLoadedInstance/baselineLoadedZone`
against the admitted baseline and compares copies without rewriting the raw
pending rows. This evidence never restores a runtime alias, binding or READY.

Only the Harness scenario's full capture opts into bounded per-invocation
failure diagnostics. `CAPTURE-ATTEMPT-FAIL` reports the actual reject reason
despite ordinary deduplication; `GROUP-MEMBER-FIRST-FAIL` and its guarded fact
rows identify the first serializer-witness predicate using the same
`captureTag`. These observations do not admit a failed capture, refresh its
certificate or change native serialization, retirement, READY or ACK.
Publishing a complete native observation may update this region's group/loaded
cache, revoking its readiness, acknowledged groups and canonical bindings. That
metadata-only publication or failed-capture revocation does not advance the native
mutation revision or rebase the shared census used by sibling regions.
`environmentOriginRevision` includes the native work/birth/exclusion journal,
loaded-item source revision and independent 64-bit group-source publication
revision, including empty groups, retirement, invalidation and overflow transitions.
The group scalar is read atomically without taking the saved-ground lock.
Unavailable/exhausted source revisions cannot certify READY. Factory work publishes
paired entry/exit revisions, with group enrollment completed before its active
scope unwinds; no new provenance is inferred from these fences.
Coordinator READY/ACK/send/pickup admission also consults the current engine
regional certificate, rather than only its cached coordinator flag. Fresh complete
capture/reconciliation remains independent of existing READY, avoiding a circular
admission requirement. None of these metadata rules permits deleting unknown,
saved or player-built objects, reissuing an old certificate, or admitting partial
native readback.

The separate `environment_group_native_contract` scenario exercises original
native group children through replacement, removal and restoration, checking
the complete live set and protected objects repeatedly. Retirement uses the
normal native kill queue; borrowed save envelopes survive until positive
retirement and full readback. Empty reconciliation preserves the live native
respawn deadline instead of reloading a pre-retirement zero deadline. A completed
empty retry cannot acknowledge a newly respawned child. Running this SDK probe
alone does not establish HOST/JOIN parity, network pickup or reconnect acceptance.
The current unchanged private91 SDK contract run also remains RED: JOIN's
normal native retirement was still pending at the six-second operation deadline;
HOST completed replacement/removal but then lost the failed peer. The terminal
`positive_native_pending_deadline` labels an elapsed pending-operation timeout,
not proof of an invalid respawn clock. No forced queue drain or relaxed deadline
is an accepted substitute for completing the native operation.

`environment_group_native_pickup` is a separate native capability probe, not
multiplayer pickup acceptance. It first requests the real
`Character::addOrder(PICKUP)`, then tries native `Inventory::tryAddItem` on a
different original child whose recipe is absent from all captured actor
inventories. Each phase preserves the complete ground/source/claimed-actor
inventory census and requires eight independent post samples. The second phase
also re-resolves the surviving physical Item and checks its current source-group
reference at every sample. Native return values or partial post-call observations
cannot pass; unreadable state, exceptions, missing candidates, retained source
references, respawn or conservation drift fail within the unchanged deadline.
Paired native runs have passed the real `PICKUP` phase with eight post samples
on each side. The raw `tryAddItem` phase still fails source readback and
original-source-reference checks despite returning success; that return value
must not authorize a network commit. These SDK capability results alone do not
prove network-authoritative pickup. Paired environment acceptance requires
complete native BEFORE/AFTER witnesses and a protected saved unknown sentinel.
The former happy-path probe deliberately submitted an incomplete capture and
revoked real regional readiness after its baseline; it is no longer injected
into ordinary pickup measurement. Actual capture failures and unclassified
readiness loss still fail rather than being hidden by later successful samples;
only a fully inspected source-only handoff can be classified as pending.

Before `environment_items` admission, fixture preparation may move one exact
preexisting local-owned saved WEAPON/ARMOUR from inventory using the public
`Inventory::dropItem(Item*)` once. No item or saved identity is fabricated.
Complete inventory conservation, stable physical ground state and absence of
ENV binding/interaction authority must be proved. A precise preobserved raw
`INVENTORY_ITEM_STATE` witness remains distinct from `GameSaveState` identity;
missing or changed evidence fails closed. Preparation is not a pickup proof
and does not extend the scenario deadlines or remove its unknown-sentinel gate.

ENV authority installs the native ordinary-drop origin observer independently of
legacy world-item networking; a missing observer prevents ENV hooks from being
enabled. Positive inventory-to-ground origin proof still uses the actual native
drop and exact full handles. With `worldSync` disabled, this observer does not
publish legacy drop/pickup edges or accumulate an unused legacy edge queue.
The paired native run exercised this ENV-only mode and recovered complete scope
readiness after both saved-kit drops. A newly keyed or reloaded saved drop is not
automatically covered by the old full-hand exclusion: unload/return and reconnect
still require fresh native proof of preserved unknown provenance and inventory
conservation. The lifecycle fixture retains the entire prior protected set and
permits a semantic rebind only after a positively observed native transition,
unique full-state matching and fresh complete authority; it does not synthesize
an exclusion, reset the conservation baseline or waive the eight post samples.

Environment control packets (`BEGIN`, `END`, `ACK`, `REQUEST`, `RETIRE`,
`SCOPE_COMMIT`) carry an all-zero object tail; only `ROW` may contain an object.
The actual framing-validator regression checks every object byte for all six
controls, in addition to the existing direction, length and row validation.

- `u8 packetType(const void* data, unsigned int len)` — First byte/type tag,
  or zero for null/empty input.
- `template<typename T> bool readPacket(const void* data, unsigned int len, T* out)` — Copy the fixed struct if pointers are non-null and the buffer is at least
  `sizeof(T)`. This helper does not validate a type tag or a trailing payload.

[`src/prototest/main.cpp`](../src/prototest/main.cpp) contains the wire layout
and round-trip assertions; those declarations/assertions, not a duplicated
historical packet table, define the precise packet shapes.

## 11. `NetLink`

[`src/plugin/net/NetLink.h`](../src/plugin/net/NetLink.h) — namespace `coop`.
Owns only the selected real `KenshiCoopNetSteam.dll` or `KenshiCoopNetUDP.dll`
through `src/transport/TransportApi.h` ABI3 on a dedicated worker. There is no
ENet shim or fallback. Inbound carries owned validated messages to the game.

- `bool start(const NetStartOptions&, Inbound*)` — Stop/reap the previous worker
  and asynchronously start the selected provider. Options contain role,
  transport, numeric UDP address/port or remote SteamID64. No invitation/profile
  or allow-list is supplied. True means **launch accepted**, not native connection,
  gameplay handshake or world READY.
- `bool pumpMainThread()` — Steam provider callback pump on the main game thread
  only, outside GUI/scenario/title/loading early-return gates; UDP does not pump Steam.
- `void stop()` — Stop/reap/reset lifecycle.
- `void copyStatus(NetStatus*) const` — Coherent transport/lifecycle/membership,
  session generation and Steam identity/auth/relay facts. Direct UDP reports no
  authenticated principal. Raw native connections are not accepted gameplay players.
- `void setOwnedEntities(u32, const EntityState*, unsigned)` — Locked snapshot publication.
- `void queueEvent(const EventPacket&)` — Reliable one-shot publication.
- `bool isRunning() const`, `u32 localId() const` — Worker state/assigned player ID,
  not world readiness.
- `void copyDebugStats(NetDebugStats*) const` — Per-lane pending reliable/state/bulk
  and unacknowledged reliable bytes; stop resets facts, missing metrics stay unknown.

UDP requires only numeric address and port. The native provider uses original
pinned GNS with `IP_AllowWithoutAuth=2` and `Unencrypted=0`; negotiated unencrypted
or relayed direct-UDP peers are rejected. Connection handles distinguish guests
from the same IP; only Steam deduplicates authenticated principals. Encryption
does not authenticate UDP identity or prevent an active intermediary. Reachable
strangers can occupy a free seat; the host+3 bound and wire/READY checks remain.

GAME_RELIABLE, GAME_STATE and SAVE_BULK are independent native lanes. Reliable
control has higher priority; state and bulk share the next priority with weights
2:1, so continuous 100 Hz state cannot starve a save. State admission returns
BACKPRESSURE before message allocation/copy when its native lane queue estimate
reaches 200 ms; the core uses the next capture and rotates the first entity batch
each tick so a congested link cannot permanently starve tail entities.
Provider BACKPRESSURE retains reliable per-recipient progress/FIFO; bounded
reliable exhaustion is an explicit failure, never silent event loss.
Connection/session incarnation, accepted origin and host-coordinated world token
fence messages before dispatch/relay and after simulated delay. Entity/stream
chronology is not a single global unreliable sequence. LOAD_GO/READY still
refer to the specific completed world load, not merely native connection.
NPC census is bidirectional under presence authority: each accepted gameplay owner
may publish its own census, and the host relays guest census with the original
owner intact. An empty census clears that owner's prior existence claim; it is
not a protocol error. Owner/origin equality, reliable lane, exact row lengths,
bounded count and finite positions remain mandatory.

The header also declares the domain-specific reliable queue methods for
inventory, world items, save/load and other replicated state. Their full
signatures and ordering contracts live there.

### Updater and distribution

`net/UpdatePackage.h/.cpp` is the production schema parser and four-image disk
transaction used by Updater and disposable `updater_tests.exe`. Schema2/ABI3
requires all core/UI/Steam/UDP hashes and exact fixed release URLs; legacy
`sha256`/`url`, duplicate/unknown keys and malformed version/hash/URL reject
before fetch/mutation. Same-version checks compare all four. Flushed/rehashed
stages precede a durable journal, checked promotion/rollback and verified
next-launch cleanup. Incomplete rollback preserves backups and reports failure.
Harness/Debug update `start` is unconditionally disabled.

`net/RuntimeImages.h` owns one core-wide Win32 lifecycle gate. UI/provider loads
and session starts take `RuntimeImageLoadGuard`; the first UI attempt (including
failure or intentional omission) settles the updater prerequisite. The apply
guard waits without holding the lock, then fences new loads before the first
rename and owns the entire transaction. Success/unresolved recovery requires
restart; only verified complete rollback reopens loads. Already mapped UI and
active providers remain usable. Native mapped-PE race and isolated lifecycle/
rollback fixtures exercise this without launching Kenshi.

The first native upgrade uses the full exact six-file kit, preserving local
config/saves/credentials. RE_Kenshi JSON loads only the core. Core/UI source
receipts and native logical-configuration/source/hash receipts prevent stale or
installed/newest fallback. `publish_release.ps1 -Local/-WhatIf` is non-mutating;
the existing stable feed and release notes remain protected.


## 12. `Inbound`

[`src/plugin/core/Inbound.h`](../src/plugin/core/Inbound.h) — namespace `coop`.
The Win32 `CRITICAL_SECTION`-protected network-to-game bridge. The network thread
queues owned packet data, never engine memory; the safe main-thread tick drains
it. Variable-length messages own copied payload vectors rather than borrowing
network buffers.

- `InboundEntity { u32 ownerId; u32 sendMs; EntityState e; SourceCapture source; }`
  — Owner-tagged real entity with mapped capture time and authenticated source
  chronology. `InboundNpcCensus` and `InboundSpawnInfo` retain the same provenance.
- `void pushConnect(u32 id)` / `void pushLeave(u32 id)` — Network-thread presence edges.
- `void pushEntity(u32 ownerId, u32 sendMs, const EntityState& e,
  const SourceCapture& source)` — Queue an entity and latch peer readiness.
  Entity, census and spawn-info pushes require valid matching-owner provenance;
  immediate and delayed delivery preserve it without changing wire packets.
  `SourceCapture` uses world/owner/origin incarnation plus the shared source
  capture sequence, not a per-hop lane sequence. Epoch zero is valid; an epoch
  bump within the same incarnation does not restart this sequence.
- `void drainConnects(std::deque<u32>& out)` / `void drainLeaves(std::deque<u32>& out)`
  / `void drainEntities(std::deque<InboundEntity>& out)` — Main-thread swaps;
  output deques must be empty on entry.
- `void actorSourceSnapshot(SourceCapture out[MAX_PLAYERS])` — Read the current
  authenticated actor-source domains under the enqueue lock. A consumer checks
  this after draining; a drained or cached row cannot restore a retired source.
  `flushOwnerWorld(owner)` retires that owner's domain and queued world data
  atomically. `flushWorldState()` retires every actor domain.
- `bool sawRemoteEntity()` — Whether a peer entity has arrived in the current world.
- `u32 sessionGeneration()` — Generation for rejecting stale captured references.
- `void flushWorldState()` — Clear registered world-state queues, reset peer
  readiness and increment the generation after reload/reconnect/disconnect.
  Session-preserving presence and coordinated save/load handshake queues survive.

Domain-specific push/drain methods are declared in the header. Inventory
snapshots and transfer verdicts drain together under one lock; save
BEGIN/FILE/DONE also drain together so a completion cannot overtake its payload.
Latest-state mailboxes have bounded drop-oldest storage; do not apply that policy
to reliable transaction events.

Entity interpolation, NPC census corrections and spawn placement share source
chronology, not mapped arrival time. After a successful native placement,
`EntityInterp::commitPosition(source)` retains an inclusive sequence floor and
invalidates older pose history without synthesizing an entity/task snapshot.
Only a newer real entity sample resumes interpolation. Ordinary `clear()` keeps
the floor; `retireSource()` is the explicit source/world retirement operation.
Failed native walk/park/mint operations must not advance the placement floor.

## 13. `CoopLog`

`src/plugin/CoopLog.h` — namespace `coop`. A tiny thread-safe file logger
(timestamped, per-line-flushed, host/join tagged) separate from `kenshi.log` so an
automated runner can parse it. Guards a `FILE*` with a `CRITICAL_SECTION` so the
net thread can write too.

- `void logInit(const char* path, const char* modeTag)` — Open the log at `path` (truncating any prior run) and remember a short tag (`"HOST"`/`"JOIN"`). Call once at load.
- `void logLine(const char* msg)` — Append one timestamped/tagged INFO line and flush. Thread-safe.
- `void logErrLine(const char* msg)` — Same, as an ERROR line.
- `void logClose()` — Flush and close (called right before `TerminateProcess` on test self-exit).

> In the plugin, `coopLog()` / `coopErr()` wrappers call **both** `CoopLog` and
> KenshiLib's `DebugLog`/`ErrorLog`, so events land in both logs.

## 14. Runtime configuration (environment variables)

Read once in `startPlugin()`; no recompile needed to change role/behavior.

- `KENSHICOOP_MODE` — `host` (default) or `join`.
- `KENSHICOOP_IP` — host IP when joining (default `127.0.0.1`).
- `KENSHICOOP_PORT` — UDP port (default `27800`).
- `KENSHICOOP_SAVE` — existing save folder name to auto-load from the title screen (default empty = manual). Auto-loading a non-existent save crashes the game.
- `KENSHICOOP_AUTOLOAD_DELAY_MS` — settle time before issuing the deferred load (default `5000`).
- `KENSHICOOP_TEST_SECONDS` — if >0, self-exit (via `TerminateProcess`) this many seconds after gameplay starts (default `0` = never). Used by the test runner.
- `KENSHICOOP_LOG` — path to the dedicated coop log (default `KenshiCoop_host.log` / `KenshiCoop_join.log`).
- `KENSHICOOP_SCENARIO` — name of a compiled scenario to run after load (default empty = normal co-op tick).
- `KENSHICOOP_AUTOSPAWN` — host-only manual-validation helper: spawn N distinct-hand units into the squad once after gameplay settles.
- `KENSHICOOP_OWN_INDICES` — squad ownership partition for the inhabit model: `""` = own all (default); `"0"` = own only index 0; `"~0"` = own all except 0; `"1,3"` = own indices 1 and 3.

---

## 15. Ogre / MyGUI / OIS — the underlying engine layer

**Short answer: yes, all three are accessible and worth documenting.** Kenshi is
built on **Ogre 2.0 "Tindalos"** (a custom Ogre 2.x fork), with **MyGUI 3.2.3**
for its UI and **OIS** for raw input. KenshiLib ships the *complete upstream
headers* for all three under `third_party/KenshiLib_deps/KenshiLib/Include/`:
`ogre/` (270 headers), `mygui/` (182 headers), and `ois/`. Unlike the `kenshi/`
headers (which are reverse-engineered struct reconstructions), these are the
**genuine library headers** — full class declarations, doc comments, and inline
implementations.

### 15.1 Accessibility & shipping status

- **Headers:** included on the compile path already (`KenshiCoop.vcxproj` adds
  `$(KENSHILIB_DIR)/Include`). You can `#include <ogre/OgreSceneNode.h>`,
  `<mygui/MyGUI.h>`, `<ois/OIS.h>` today.
- **Linking:** `OgreMain_x64.lib` is linked, so Ogre exported symbols (singletons,
  scene/resource managers, math out-of-line helpers) are **directly callable**.
  `MyGUIEngine_x64.lib` is linked by both native projects. F2 widgets and font
  resources are owned by `KenshiCoopUI.dll`; OIS is exercised through Kenshi's
  own input layer rather than linked directly.
- **ABI caveat (important).** The shipped headers are **stock upstream** Ogre 2.0 /
  MyGUI 3.2.3. Kenshi ships a *modified* build of these libraries, so while the
  public **API surface** matches, exact **struct layouts / vtable orders / private
  behavior may diverge** from stock. Practical guidance:
  - **Math / value types are safe** — they are header-inline PODs with stable
    layouts (`Vector3`, `Quaternion`, etc.). Use freely.
  - For **heavyweight managers/singletons and scene-graph mutation**, prefer
    reaching the **live objects the game hands you** (see §15.2) and treat
    constructing/owning Ogre resources yourself as higher-risk. When in doubt,
    trust the `kenshi/` reconstructions (authoritative for the *modified* engine)
    over assumptions about stock Ogre internals.
- **Thread-safety:** the same main-thread-only rule applies. Scene-graph and GUI
  mutation must happen on the render/main thread (inside the main-loop hook), never
  the net thread.

### 15.2 Reaching live Ogre objects from the game

The Kenshi structures expose live Ogre pointers — the safest way in:

- **`CameraClass`** (`gw->player->getCamera()`): `Ogre::Camera* camera` (0x68),
  `Ogre::SceneNode* getCameraNode()`, `Ogre::SceneNode* getCenterNode()`,
  `Ogre::SceneNode* node`/`center`. The whole player camera rig as Ogre objects.
- **`ResourceLoader`**: `Ogre::SceneManager* sceneManager` (0x98) — the active
  scene manager (create nodes/lights, run scene queries through it).
- **`GameWorld::render`** — `RendererT*`, the engine's renderer wrapper (owns the
  render window / scene setup).
- **Ogre singletons** (via `OgreMain_x64.lib`): `Ogre::Root::getSingletonPtr()`,
  then `Root::getSceneManager(name)`, `Root::getAutoCreatedWindow()`, and the
  resource singletons (`MeshManager`, `MaterialManager`, `TextureManager`,
  `ResourceGroupManager`) — each an `Ogre::Singleton<T>` with
  `getSingleton()`/`getSingletonPtr()`.

### 15.3 Ogre math / value types (safe, ubiquitous)

These are the types that appear all over the `kenshi/` API (positions,
orientations, bounds). Header-inline, no linking needed, layout-stable.

- **`Ogre::Vector3` / `Vector2` / `Vector4`** — `Real x,y,z[,w]`. Full operator set,
  `length()`, `squaredLength()`, `normalise()`, `dotProduct()`, `crossProduct()`,
  `distance()`, `Vector3::ZERO` / `UNIT_X/Y/Z`. The world-coordinate workhorse.
- **`Ogre::Quaternion`** — orientation. `Quaternion(const Radian& angle, const Vector3& axis)`,
  `getYaw()/getPitch()/getRoll()` → `Radian`, `*` (compose/rotate), `Slerp()`,
  `Quaternion::IDENTITY`. Heading on the wire is `getOrientation().getYaw().valueRadians()`.
- **`Ogre::Radian` / `Ogre::Degree`** — strongly-typed angles; `valueRadians()`,
  `valueDegrees()`. **`Ogre::Math`** — `Math::Sqrt`, `Sin/Cos/ATan2`, `Math::PI`,
  `RangeRandom`, `Clamp`.
- **`Ogre::Matrix3` / `Matrix4`** — rotation/transform matrices; `*`,
  `inverse()`, `transpose()`, `makeTransform()`.
- **`Ogre::ColourValue`** — `r,g,b,a`; `ColourValue::White/Black/Red/...`.
- **`Ogre::AxisAlignedBox` / `Ogre::Aabb`** — bounds; `intersects()`, `contains()`,
  `getCenter()`, `getMinimum()/getMaximum()`. (`Character::getAABB()` returns an `Aabb`.)
- **`Ogre::Ray`** — `Ray(origin, direction)`, `getPoint(t)`, `intersects(...)` — for
  picking/line-of-sight math.
- **`Ogre::Plane`**, **`Ogre::Sphere`**, **`Ogre::PlaneBoundedVolume`** — geometric
  primitives used by selection/queries (e.g. `PlayerInterface::SelectionBox`).

### 15.4 Ogre scene graph & rendering

Real classes; call through **live pointers** obtained per §15.2. (Most node
methods are tagged `virtual_l1`/`virtual_l2` in Tindalos — call them normally on
the object.) Higher-risk than math types — prefer reading/transforming objects the
game created over creating your own.

- **`Ogre::Root`** *(singleton)* — `getSingletonPtr()`, `getSceneManager(const String&)`,
  `createSceneManager(...)`, `getAutoCreatedWindow()`, `renderOneFrame()`.
- **`Ogre::SceneManager`** — `getRootSceneNode(SceneMemoryMgrTypes)`,
  `createSceneNode(...)`, `createEntity(meshName)`, `createLight()`,
  `createCamera(name)`, `createManualObject()`, `destroySceneNode/destroyEntity`,
  scene queries (`createRayQuery`, `createSphereQuery`).
- **`Ogre::Node` / `Ogre::SceneNode`** — transform & hierarchy:
  `setPosition(const Vector3&)`, `setOrientation(const Quaternion&)`,
  `setScale(...)`, `translate(...)`, `yaw/pitch/roll(const Radian&)`,
  `_getDerivedPosition()`, `_getDerivedPositionUpdated()`,
  `attachObject(MovableObject*)`, `detachObject(...)`, `detachAllObjects()`,
  `createChildSceneNode(...)`, `numAttachedObjects()`, `getAttachedObject(index)`.
- **`Ogre::MovableObject`** (base of `Entity`, `Light`, `Camera`, `ParticleSystem`,
  `BillboardSet`) — `setVisible(bool)`, `getVisible()`, `setQueryFlags(...)`,
  `getParentSceneNode()`, `getName()`, `setRenderQueueGroup(...)`.
- **`Ogre::Entity`** (v1 mesh instance; Tindalos has no `Item`) — `getSubEntity(i)`,
  `getNumSubEntities()`, `setMaterialName(...)`, `getSkeleton()`, animation state.
  `Ogre::SubEntity` — `setMaterialName(...)`, `setMaterial(...)`.
- **`Ogre::Camera`** — `setPosition/lookAt`, `getDerivedPosition/Orientation`,
  `getCameraToViewportRay(x,y)` (screen→world picking).
- **`Ogre::Light`** — `setType(LT_DIRECTIONAL/POINT/SPOTLIGHT)`,
  `setDiffuseColour/SpecularColour`, `setPowerScale(...)`.
- **`Ogre::ManualObject`** — draw custom lines/geometry (debug overlays):
  `begin(material, OT_LINE_LIST)`, `position(...)`, `colour(...)`, `end()`.
- **`Ogre::BillboardSet`**, **`Ogre::ParticleSystem`** — sprites/effects.
- **Resources:** `Ogre::MeshManager`, `MaterialManager`, `TextureManager`,
  `ResourceGroupManager` (each a singleton) — load/lookup meshes, materials, textures.
- **`Ogre::SharedPtr<T>`** — Ogre's intrusive shared pointer (e.g.
  `CharMovement::speedGroup` is `Ogre::SharedPtr<SpeedGroup>`).

### 15.5 MyGUI (3.2.3)

Kenshi's UI toolkit. Reach the singleton with `MyGUI::Gui::getInstancePtr()` (add
`MyGUIEngine_x64.lib` to link MyGUI calls directly). Use raw MyGUI to add your own
windows/overlays; use the `kenshi/gui` wrappers (§15.6) to drive Kenshi's existing UI.

- **`MyGUI::Gui`** *(singleton)* — `getInstancePtr()`;
  `Widget* createWidgetT(const std::string& type, const std::string& skin, const IntCoord& coord, Align align, const std::string& layer, const std::string& name = "")`
  (and `int left,top,width,height` / `createWidgetReal*` variants);
  `destroyWidget(Widget*)`, `destroyWidgets(...)`.
- **`MyGUI::Widget`** — base UI element: `setPosition/setSize/setCoord`,
  `setVisible(bool)`, `setEnabled(bool)`, `setUserString(...)`, `eventMouseButtonClick`
  and other delegate events, `castType<T>()`.
- **Common widget types** (each its own header): `Button`, `EditBox`, `TextBox`,
  `ListBox`, `ComboBox`, `ImageBox`, `Window`, `ScrollBar`, `ProgressBar`,
  `ScrollView`, `TabControl`, `MenuBar`, `Canvas`.
- **Managers:** `MyGUI::LayoutManager` (load `.layout` files),
  `PointerManager`, `InputManager`, `LayerManager`, `WidgetManager`,
  `ResourceManager`. **Value types:** `IntPoint`, `IntSize`, `IntCoord`,
  `Colour`, `Align`, `UString`.

### 15.6 Kenshi-side GUI windows (`kenshi/gui`)

Reverse-engineered wrappers (with RVAs) around Kenshi's own MyGUI screens — the
**safer** way to interact with existing UI than raw MyGUI. Notables:

- `TitleScreen` — main menu; `_NV_update` is the auto-load hook point used by this repo.
- `MainBarGUI` — the bottom action bar. `DatapanelGUI` / `DataPanelLine` — the
  selected-character info panel. `OrdersPanel` — squad orders.
- `InventoryGUI` / `InventoryTraderGUI` / `CharacterTradingWindow` — inventory & trade.
- `MessageBoxManager` — modal message boxes. `ToolTip`, `ScreenLabel` — overlays/labels.
- `MapScreen`, `SquadManagementScreen`, `ManagementScreen`, `FactionsScreen`,
  `CharacterStatsWindow`, `CharacterEditWindow`, `DialogueWindow`, `LoadSaveWindow`,
  `NewGameWindow`/`NewGameOptionsWindow`, `OptionsWindow`, `BuildModeWindow`,
  `LevelEditor`, `GameDataEditorWindow`, `LoadingWindow`/`SplashScreen`,
  `PortraitManager`, `ProspectingWindow`, `TutorialGUI`, `TransformWindow`.
- `ForgottenGUI` — the top-level GUI root (global `gui` in `Globals.h`).

### 15.7 OIS input

Raw input library (`ois/OIS.h`). Kenshi already wraps input in its own
`InputHandler` (global `key` in `Globals.h`), which is the preferred path for
in-game input; OIS is the lower layer beneath it.

- **`OIS::InputManager`** — `createInputObject(...)`, device enumeration.
- **`OIS::Keyboard`** — `isKeyDown(KeyCode)`, `KeyCode` enum (`KC_W`, `KC_ESCAPE`, ...),
  buffered `KeyListener`.
- **`OIS::Mouse`** — `MouseState` (abs/rel axes, buttons), `MouseButtonID`
  (`MB_Left`, `MB_Right`, ...), buffered `MouseListener`.
- **`OIS::JoyStick`** — gamepad/joystick state and listeners.

## 16. Native UI companion C ABI

[`src/ui/CoopUiApi.h`](../src/ui/CoopUiApi.h) is a Windows x64 POD C contract, API version 4, with
explicit 8-byte packing and `__cdecl`. No STL, engine pointers, ownership
transfer or network hooks cross this boundary.

- `KenshiCoopUI_GetApi(requestedVersion, apiSize, api)` is the single C export.
  Unsupported versions or undersized API tables are rejected.
- `CoopUiHost` carries size, version and a UTF-8 log callback.
- `CoopUiSnapshot` carries the requested/actual transport, network/world phases,
  busy state, endpoint, error/diagnostics strings, transfer bytes and four player
  rows. Borrowed strings are valid during `tick` only; retained text is copied.
  Player membership is independent of whether a nickname has arrived. Unknown
  world readiness is not treated as ready.
- `CoopUiCommand` returns at most one `NONE`, `REMEMBER`, `CONNECT` or `DISCONNECT`.
  Commands and snapshots retain session generation; Settings contain only the
  ordinary endpoint, role, transport and nickname, with no invitation or allow-list.
  UDP host requires its listening port; UDP join requires a numeric endpoint.
  Widget callbacks only queue POD actions; core executes after tick on main thread.
  Live sessions reject a new CONNECT and changes to role/transport/endpoint.
- `shutdown` hides the UI and blocks later ticks; it never disconnects or
  destroys the native widget hierarchy.

`src/plugin/core/UiModule.cpp` loads exactly the companion beside the core,
validates the table and pins it for process lifetime. Missing, incompatible or
faulted providers are logged and disabled without stopping networking.
`RE_Kenshi.json` continues to list only `KenshiCoop.dll`. No hot reload.

The window, Cyrillic font, clipboard and connection banner live in
`src/ui/CoopUi.cpp`; `src/ui/NativeEdit.h` adapts engine-exported MyGUI text
and focus methods. It never copies the engine's internal `UString` layout.
Fields hold editable drafts; valid drafts are committed on blur, hide or start.
Both UDP forms mirror one canonical port because the C ABI/config expose one.
The nick editor permits overflow so input longer than the 63-byte UTF-8
limit can be rejected before parsing would truncate it. It has no Paste button;
native Ctrl+V is available. Paste buttons belong to the Steam host ID and UDP
endpoint/port fields and normalize input using those fields' parsers.
Tab/Shift+Tab cycle visible fields; Enter queues a validated start. Focus holds
an `InputHandler::controlEnabled` lease, released on hide/reset/shutdown without
enabling game controls over another native EditBox's focus. F2/Esc act only in
the foreground game process.

`createDatapanel` already registers the frame in ForgottenGUI's owning list.
Do not call `addDatapanelToUpdateList` again: shutdown would delete it twice.
The GUI owns teardown; an unlink/reset drops cached pointers, not possibly
recycled entries in the GUI's list.

`game/EngineUi.cpp` retains only the entity marker/damage HUD; the old
`EngineUi.h` panel facade is removed. Widgets refresh at 10 Hz without rewriting
active text/carets. The two-column panel shows real network/world milestones,
bounded transfer progress and accepted players. Diagnostics open in a separate
movable native window with a scrollbar for the full redacted payload; Copy report
provides a redacted diagnostic export. Network traffic rates are sampled about
once per second. Updater messages have their own secondary section.


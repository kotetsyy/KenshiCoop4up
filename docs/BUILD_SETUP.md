# Build setup

## Scope: native gameplay transport

This checkout targets **0.2.1** (unreleased dev; `README.md` and `dist/RELEASE_NOTES.md`
still document the published `v0.2.1` release on protocol **82**/**83**), Release protocol **91**, private
Harness protocol **94** (authoritative source: `src/netproto/Wire.h`). The selected real native provider carries gameplay:
Steamworks P2P or encrypted direct UDP, never ENet or an automatic fallback.
Migration from v0.2.0 requires manual installation of all six runtime files;
its updater rejects ABI3. Publication does not certify two-account Steam:
**real two-account Steam P2P remains unverified**.
Provider tests/interface acquisition do not establish gameplay or Internet reachability.

## Prerequisites

- Windows x64; VC++2010 x64/v100, Windows SDK7.1 and KB2519277 for engine core/UI.
- VS2022 Build Tools, v143 x64 and Windows SDK10 for the isolated providers/tools.
- CMake >=3.24, Git, `tar.exe`, PowerShell, network access to pinned archives.
  If CMake is absent, `build_transports.ps1` can use installed `uv`/CMake4.4.4.
- Git LFS and the external KenshiLib/Boost dependencies below.
- `KENSHILIB_DIR` = `third_party\KenshiLib_deps\KenshiLib` and
  `BOOST_INCLUDE_PATH` = `third_party\KenshiLib_deps\boost_1_60_0`.

VS2022 orchestrates MSBuild, not the engine C++ ABI. Core/UI remain v100 with
the game-compatible release STL/CRT layout. No STL, exceptions, SDK objects or
cross-CRT frees cross `CoopUiApi.h` (API4) or `TransportApi.h` (ABI3).
The providers use v143 **static CRT**, with pinned static GNS/protobuf contained
in the UDP DLL. No modern runtime/dependency DLL accompanies the runtime kit.

## Restore external engine dependencies

Check out the exact source revision you intend to build; never dependency `latest`.

```bat
git clone https://github.com/BFrizzleFoShizzle/KenshiLib_Examples_deps.git third_party/KenshiLib_deps
git -C third_party/KenshiLib_deps checkout b566d74bf3d74629cc2fb632a97595b8202993f1
git -C third_party/KenshiLib_deps apply ../vc10_compat/kenshilib-v100.patch
git -C third_party/KenshiLib_deps lfs pull
tar -xf third_party/KenshiLib_deps/boost_1_60_0/boost.zip --directory third_party/KenshiLib_deps/boost_1_60_0
```

The tracked v100 compatibility patch guards the shared enum and supplies a
`CraftingItem` placeholder for a by-value container declaration; it is **not**
a recovered native crafting ABI. Do not construct/access native crafting objects
using that placeholder. ENet/tunnel build sources are no longer used.

## Exact native provider build and receipts

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build_transports.ps1 -Configuration Release
# Optional clean source build outside the checkout:
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build_transports.ps1 -Configuration Harness -BuildRoot C:\CoopNativeClean
```

The build clears inherited v100/compiler SDK variables and selects the VS2022
v143 x64 generator explicitly. `build_plugin.cmd` runs this independent modern
build **before** entering `v100_env.cmd`. Optional `-CMake` selects an explicit
executable; `-Jobs` is 1..64. Default root is
`%LOCALAPPDATA%\KenshiCoop\native-build`. Outputs are exactly
`providers-v143-<checkout-path-id>-<Release|Harness>\bin`; CMake's physical Release
configuration is separate from the recorded **logical** configuration.
Debug core/UI uses native Harness, not a Debug provider CRT.

`NativeBuild.ps1` explicitly imports this engine's Utility module. A Windows
PowerShell 5.1 child of PowerShell 7 otherwise inherits a module search path that
can select incompatible PS7 hashing/JSON commands and prevent real native builds.

`src/transport/dependencies.json` pins:

| Input | Revision | Archive SHA-256 |
|---|---|---|
| GameNetworkingSockets | 1.6.1 / `d534c19aa760df3fb75fd20db13ba1932b8a5463` | `099d4b0ff1837f0f27c83d4ce05869ec1d32136866f69a3336cc137e951189ab` |
| protobuf | 21.12 / `f0dc78d7e6e331b8c6bb2d5283e06aa26883ca7c` | `d594b561fb41bf243233d8f411c7f2b7d913e5c9c1be4ca439baf7e48384c893` |

Archive hashes verify before extraction. GNS uses the original pinned archive,
without the former authenticated-IP patch. Original source trees use a separate
`-original` cache namespace; older patched caches are preserved, never silently
reused or repaired. Cached dependencies are private build inputs, not ZIP extras.

The output contains two providers, the sanctioned Steam probe and real
`transport_integration.exe`; no credential tool is built. A `native-build.json`
receipt records checkout, logical configuration, source digest, pins, ABI and
hashes of providers/controller.
`NativeBuild.ps1` resolves only that canonical output or an explicit `-NativeBin`;
it rejects missing/mismatched receipts, changed sources and changed DLLs.
It never picks the newest directory or an installed DLL. Receipts are not shipped.

The actual-DLL regression `transport_integration.exe --controller --udp
<exact-bin>\KenshiCoopNetUDP.dll --bulk-throughput` transfers 8 MiB in each
direction over direct loopback between independent processes. Every accepted
record must arrive in order, byte-for-byte, within a single 20-second
per-direction budget; backpressured records are retried without advancing their
sequence. Outstanding application records stay bounded to 1 MiB. The default
controller also runs this case before its existing impaired-network,
backpressure, lane-priority and lifetime checks. This is transport proof, not
a Kenshi reconnect, same-bed-use or clean-exit certificate.

## Core/UI build without touching the game

```bat
scripts\build_plugin.cmd Release
scripts\build_plugin.cmd Harness
scripts\build_plugin.cmd Debug
```

The core and UI outputs are canonical `src\plugin\x64\<Config>\KenshiCoop.dll`
and `src\ui\x64\<Config>\KenshiCoopUI.dll`. A source snapshot taken before
compilation must still match afterward; `dist\build-receipts\core-<Config>.json`
records source/configuration and both hashes. Kits/deploy/publication reject stale
or independently replaced outputs. Release excludes the scenario runner;
Harness/Debug keep it and forcibly disable the updater in `start`, regardless
of config or caller-provided settings. `build_ui.cmd` remains an iteration tool,
not a way to create an installable matching runtime. No UI-only deploy exists.

RE_Kenshi loads **only** KenshiCoop.dll. Core loads/pins UI and dynamically loads
only the selected transport beside itself. Steam borrows the game's already
initialized `steam_api64.dll`; it neither loads/replaces/initializes/shuts down
another Steam context nor substitutes UDP if interface/authentication fails.
Steam callback dispatch runs on the main game thread: the game's
`SteamAPI_RunCallbacks` serves lobby callbacks, followed by an explicit sockets
`RunCallbacks` drain. The legacy Steam API did not deliver callbacks configured on
the borrowed `SteamNetworkingSockets012` interface in the actual game probe;
native timeout state alone must not be mistaken for a delivered disconnect.
Provider startup and teardown are fenced against the mod's pump.
Direct UDP never loads Steam, uses no Steam IDs/relay/NAT service, and requires a
reachable numeric IPv4/IPv6 host endpoint, firewall allowance and any necessary
router port forwarding.

## Connections and F2

Steam HOST shares its own SteamID64; no guest ID list or Allow command is required.
Up to three guests may connect using authenticated, encrypted Steam identities.
JOIN still verifies the expected host identity. Native connection is separate
from the gameplay handshake and load-specific READY barrier.

UDP HOST selects its listening port; JOIN enters a numeric IPv4/IPv6 endpoint.
No private profile, invitation, credential file, password or allow-list is used.
Removed controls and request/state APIs are not retained as compatibility shims.
GNS requires encryption, but UDP identities are unauthenticated: encryption does
not establish a trusted host identity or protect against an active intermediary.
Anyone who can reach the listening port can join an available seat. Internet
UDP still needs firewall/router reachability; it does not bypass CGNAT.

Both providers explicitly set GNS `SendRateMin` and `SendRateMax` to
1,048,576 bytes/s per connection. The pinned GNS 1.6.1 API requires equal
clamps for a manually selected rate; raising only the maximum does not
establish adaptive bandwidth estimation. This replaces the previous native
256 KiB/s default, not the protocol, queue budgets, lane priorities or READY
barrier. Three saturated outbound peers can require about 25.17 Mbit/s before
additional network overhead. Slower WAN links are not automatically assigned
a lower rate; a higher ceiling alone does not certify WAN or Steam performance.
Save enqueue completion is not delivery or world-load completion.

Install the complete matching six-file kit on every peer with Kenshi closed.
Native ABI3/UI API4 and the current wire protocol cannot be mixed with v0.2.0 DLLs.
The ABI2 updater in v0.2.0 rejects an ABI3 manifest, so this transition requires
manual full-kit installation rather than an automatic in-place ABI migration.
Old private files are neither required nor deleted; config and saves are preserved.

## Unified game-independent verification

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/verify.ps1 -Configuration Release -NativeBin C:\exact\bin
# Reuse artifacts only after their integrated build:
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/verify.ps1 -SkipBuild -Configuration Harness -NativeBin C:\exact\Harness\bin -CoreRunner C:\exact\core_native_tests.exe
```

The gate retains wire/save/interpolation units, scenario/contract drift fixtures
and oracle fixtures. It additionally runs actual C++ updater parser/transaction
code in disposable installs, production six-file ZIP/publisher/preflight tests,
the real separate-process native controller, and the real separate-process
NetLink consumer (`core_native_tests.exe --controller --udp ... --steam ...`).
Missing native/core runners fail; no mock replaces them. `build_prototest.cmd`
builds `prototest.exe`, `updater_tests.exe` and actual `native_frame_tests.exe`; the parent-owned
`build_core_native_tests.cmd` builds the core consumer. Verification does not
launch Kenshi. No historical test count is proof of this checkout's result.

Steam inspect/host/join remains a separate installed-game probe:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/run_steam_probe.ps1 -ProbeDll C:\exact\bin\KenshiCoopSteamProbe.dll -GameRoot D:\Kenshi -Role inspect
# Different real users, concurrently on their own machines:
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/run_steam_probe.ps1 -ProbeDll C:\exact\bin\KenshiCoopSteamProbe.dll -GameRoot D:\Kenshi -Role host -Seconds 145
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/run_steam_probe.ps1 -ProbeDll C:\exact\bin\KenshiCoopSteamProbe.dll -GameRoot D:\Kenshi -Role join -PeerSteamId '<real-host-SteamID64>' -Seconds 145
```

Exercise actual Steam allocated-message ownership without another account:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/run_steam_probe.ps1 -ProbeDll C:\exact\bin\KenshiCoopSteamProbe.dll -GameRoot D:\Kenshi -Role loopback -Seconds 45
```

This uses the borrowed native Steam library's network-loopback socket pair,
not the standalone UDP provider. It calls the production sender with delayed
delivery in both directions on all three lanes, compares exact payload bytes
and lane IDs, rejects duplicates, and checks recovery after an invalid send.
The runner requires the current PID's fresh `LOOPBACK PASS` record; a stale
appended log or merely surviving the timer cannot pass. It still refuses an
existing game and restores the original loader/probe/display configuration.
This does not exercise Steam P2P admission, remote routing or reconnect and is
not certification of a distinct-account HOST/JOIN session.

Only actual distinct-account payload/identity/route evidence certifies Steam
P2P. Interface acquisition and relay availability alone do not. Visible game
checks must fail closed without the non-primary monitor; no primary fallback.
Preserve user config/save/display, restore loader changes and terminate only
owned process trees. Reported trade/merchant/time/bed/combat issues are not
claimed fixed by transport or build checks.

`run_test.ps1` retains each window watcher's exact PID/start-time identity,
target incarnations and stderr in a unique `watcher-*` directory under its output
directory, referenced by `run.json`. A caught watcher failure writes `failure.json`
with the original exception and owned-process stop decision before the unchanged
fail-closed cleanup. `replacement.json` records an intentional watcher replacement,
not a watcher failure or proof that termination succeeded.

### Procedural Hub beds: native reconciliation

Only the verified Hub region `(20,32)` and Camp Bed template are enabled.
Native generation is not suppressed. Birth scopes and deferred native work
record positive provenance; unknown provenance blocks reconciliation instead
of authorizing deletion. Other categories and regions remain native-only.

The reliable gameplay lane carries complete region/epoch snapshots with an
explicit end marker. JOIN acknowledges only after a fresh native census equals
HOST, including full quaternion, floor, parents, ownership and native state.
`WORLD_READY` also requires current **enabled** region membership and these
acknowledgements, followed by a successfully queued reliable scope commit.
A complete native registry with no enabled region uses an explicit zero-count
commit, after any pending retirements. Unknown or incomplete native registries
cannot certify an empty scope. JOIN never waits for snapshots of native-only
regions which HOST has not loaded.
Unreconciled procedural beds reject native interaction. Removal requires fresh
positive procedural provenance and native occupancy/AI/reference safety checks.
No raw network handle or approximate nearest-object lookup authorizes removal.

`procedural_beds` exercises the basic native vertical slice; its first successful
local run is `tools/test-runs/procedural-beds-native-20261015-3`. It matched
20 procedural beds per peer and actual native sleep occupancy. That result does
not certify reconnect, unload/reload, player construction or arbitrary AI/nav
behavior. `procedural_beds_lifecycle` is the separate extended native check;
game-independent oracles cannot substitute for its actual engine evidence.

Native creation checks co-location against the **complete current authoritative
snapshot**, not XYZ alone. Every positively classified local neighbour must
consume a distinct matching full-descriptor slot; only an unfilled authoritative
slot permits creation. Different rotations and intentional multiplicity are
therefore representable without accepting unknown/protected conflicts or
creating extra copies on retry. The caller retains world/load/region/epoch
fences. Factory success and matched readback still require a fresh complete
native recapture before binding/ACK; they do not grant READY.

The private `seven-bugs-colocation-queue-phases-native-20261017-qa417` run passed
the full Hub lifecycle gate, including unload/reload, reconnect and native
same-bed use. Its final comparison contained40 managed and19 protected objects
per peer across9 regions; those observed counts are **not** acceptance constants.
This does not certify outside-Hub camps, other procedural categories or broad
AI/navigation behavior. Captured cameras were foliage-occluded, not visual bed-use
proof; the accepted use evidence came from the native lifecycle oracle.

`KENSHICOOP_PROC_QUEUE_DIAG=1` is an explicit private Harness-only opt-in.
It records the native message-list stored count before procedural reconciliation,
before/after the original native tick and after apply, with shared tick,
world/load, paused/speed and availability fields. Pending JOIN loads remain
unavailable until actual native world-live, even before the deferred-load pump
latch arms. No iterator, message target/payload or message type is inspected:
`rows=unavailable` is intentional because traversal ownership is unproven.
Count observations never authorize draining the queue, removing objects,
changing reconciliation scheduling or bypassing a safety/READY check.

The same opt-in separately observes the three declared native message-producer
entries and the native consumer's entry/normal-return counters. Producer snapshots
copy only named primitive fields from an argument borrowed during that callback;
they never inspect the stored list or retain native message/payload pointers.
An installation mask is not invocation coverage. Producer entry is not queue
admission, consumer return is not drainage, and a historical nonzero counter is
not progress in a later blocked window. Correlate actual counter deltas with the
same tick, thread/world and availability fields; stored-message identity and
queue ownership remain unproven.
`KENSHICOOP_NATIVE_WORK_TRACE=1` separately enables a bounded, log-only trace in
builds containing both Harness and NET_DIAG. It pins the full supported native
`GameWorld::destroy` body before installing its optional entry observer, and arms
only after the first complete physical-room sample. The trace is restricted to
that world, thread and identity generation: at most128 destroy-entry records,
64 changed phase-size boundaries and8 pending-census witnesses. Raw root pointers
are not dereferenced and stored native queues are not traversed or drained.
An origin label is a borrowed native-call scope, not proof of enqueue or completed
destruction; a boundary label names the last observed frame edge, not the producer.
Unsupported installation never relaxes census closure. The Harness runner clears
this flag before the next scenario or free-play run.


All procedural bed acceptance cases opt into strict Harness paired-world admission.
Before their executable clock starts, both the current accepted session and
local native gameplay must be live, the current host-issued load must have
completed, and the complete current procedural registry must be reconciled.
HOST additionally requires actual JOIN READY for its expected current load and
current region ACK/scope commit; an entity-ever witness or listening socket
alone is insufficient. Enabled environment readiness is also required. The
scenario checks the full current native census and target world/load/epoch,
plus lifecycle participants, protected baseline and HOST-created player bed.
The established pre-arm player-bed fixture seed remains before save transfer.

For these opted-in cases `-ArmTimeoutMs` is an admission deadline, not the old
peer-ready OR timeout permission (zero does not bypass readiness). Missing
prerequisites produce one terminal FAIL, lifecycle-required/readiness-failed
evidence, and the existing four-second self-exit hold, with no executable
`onStart`/`onTick` actions. Existing non-opted-in solo diagnostics keep their
timeout fallback. Native lifecycle phases still need actual initial use before
moving away, and observed unload/ready reload before requesting reconnect.

Periodic Harness evidence uses an explicit initialized flag: elapsed time `0`
is a real first sample, not an unset timestamp. Repeated frames at `0` cannot
count as independent samples; subsequent evidence retains its configured cadence.
The compiled native item regression covers duplicate zero timestamps and both
zero/nonzero first-sample cadence boundaries without changing pass predicates.

`run_test.ps1` prepares the validated Harness runtime once before launching the
timed HOST/JOIN pair. Each launch still checks all six source and installed
files against copied SHA-256 pins, rejects pending deployment and binds the
proof to that owned run, checkout, native output and game directories. Full
receipt/source validation is not repeated between HOST and JOIN; the existing
45-second paired-world readiness deadline is unchanged.

Harness environment fixtures pin the region of the lowest currently claimed
owner/canonical actor key. They compare the complete current native world-prop
set and loaded-region scope, including neighboring and empty regions; they do
not open a merchant inventory or choose shop stock as a substitute.
`environment_items` requests a real HOST pickup; `environment_items_join_pickup`
requests it from JOIN. Both require full source/actor conservation and eight
distinct post-pickup observations, with genuine saved unknown witnesses and
failed-capture readiness revocation. Catalogue counts include empty native group
records and must not be interpreted as the number of physical items.
`environment_items_lifecycle` additionally requires actual full-roster departure,
native region unload/return and a fresh JOIN load. Successful pickup alone does
not satisfy those phases; a downed or carried actor cannot stand in for travel.
Harness `TRAVEL-TRACE` is observational and bounded to eight attempts per
away/return leg, covering the complete roster up to 128 actors. It records
identity/census boundaries, individual native-call predicates and actual final
positions without changing travel or readiness gates. A guarded SDK call
returning successfully is not physical placement, native unload or test success.
The raw Item-load observer retains copied typed source/state metadata only for
the same registered full native handle/version, physical address, template and
identity epoch before and after the original call. Late registration and rekeys
remain unknown. This metadata is **not** a saved envelope or procedural origin;
it does not enable reconciliation, removal or READY.

`environment_items_full_room` compares sixteen paired physical-room samples,
including non-ground objects, native parents, owners, poses and item state.
Its independent global Item-registry scan supplements the zone registry;
catalogue ACKs or empty placement-group roots cannot substitute for real props.
`environment_items_full_room_visit` uses two approved ordinary native destinations
for one locally claimed actor per peer: the exact room's `DoorStuff::getDoorPosOutside()`,
then the original table's live waypoint. The door's native parent, full hand and
outside point remain pinned. The second order requires the actual native AI
location query and current feet within its supported 1.0.65 bounds: horizontal
distance squared strictly below 144 and absolute height difference below 20.
Location bounds alone do not finish the first leg: its native order queue must
be empty, its move action must have ended and native movement must be stopped.
The second leg never replaces an in-flight first move merely because it entered
the location tolerance; no extra order or cancellation is issued.
The transient controller `GOAL_REACHED` flag is diagnostic, not a durable move
receipt: the native planner can consume the order and halt while it is still
following the path. Missing/mismatched movement, controller or AI cannot certify
arrival. No mouse input, teleport, door manipulation, navigation mutation,
fallback or repeated order is permitted.
Both stages share the original absolute 40-second approach bound; it is not
reset between orders. The oracle requires ENTRY order, witnessed ENTRY arrival,
ROOM order and the complete current claimed roster inside the target room.
Native readiness must recover before observation and remain valid through all
sixteen samples. A fresh run-owned `KENSHICOOP_ENV_VISIT_PAIR_NONCE` coordinates
the two local observers only after their independent native admission checks.
It does not acknowledge runtime readiness, widen the1500ms pairing tolerance,
change clocks, or reset a deadline. Own signals are withdrawn on admission loss
and terminal completion. The original45-second paired admission and90-second
visit deadline remain enforced. Neither observer certifies pickup: ordinary
pickup, full all-identity claimed-actor inventory conservation and lifecycle
checks are separate requirements.
Current failed native runs remain failures; successful parser fixtures do not
establish that the reported bar-item discrepancy is fixed.
For these same-machine pairs, native `ENVROOM BEGIN`, pickup `SAMPLE` and
`PICKUP` evidence must include raw `tick` and original `startTick` alongside
unchanged elapsed `t`. Cross-peer skew and request ordering use uint32-aware
absolute ticks, not independent scenario elapsed times. Missing clock fields,
changed origins or elapsed disagreement fail closed; old logs do not receive
synthetic timestamps. The 1500-ms skew and all existing cadence/deadline checks
remain unchanged. Do not apply this Windows-local clock comparison to peers on
different computers.

An ordinary JOIN pickup may observe a complete, authenticated newer HOST
catalogue while Kenshi is still retiring that exact selected group child.
The Harness can classify this as `pending=1 authority=none` only after its own
real one-shot pickup request, with a source-only catalogue transition, unchanged
world/load/scope/generation/room and fully closed native world, protected-set and
all-player inventory observations. Every occupied pending Item must report the
actual `interaction=-1`; baseline IDs are evidence only (`bound=0`), not READY.
The oracle independently checks every pending checkpoint, permits only the
selected world removal and recipient gain, and requires real complete paired
HOST/JOIN target AFTER observations before the original deadlines. All eight
conserved AFTER pairs must use that target; pending rows supply none of them.
Identity generation must also agree with the native visit ROSTER/RAW-BEGIN.
Saved props retain raw JOIN UIDs and hashes during handoff. Only exact
same-local-record evidence permits a separate baseline-alias comparison copy;
full handles, source tokens, generation, `loadedOnGround`, native semantics and
current readback revision remain checked. Raw pending evidence is not rewritten.
Group transitions use `handoffBasis=host_catalogue`: this does not invent an
inventory grant/checkpoint which the group protocol does not send. Unclassified
readiness loss, incomplete capture, unrelated changes or a transition that
never closes still fail.
An empty pending group needs positive exact retained native-operation evidence.
Its actual intermediate respawn deadline and raw hash are retained, while
`emptyExpectedNative/targetNative/targetRespawn` must prove a deadline-only
transition to the real paired target. The consumer verifies that fingerprint
projection independently; it never ignores arbitrary native-hash differences.
Opted scenario captures emit bounded correlated `captureTag` failure receipts
and first-invalidating group-witness facts without changing capture admission.
Harness `SUBMIT-REJECT` receipts distinguish an authoritative pickup's unchanged
submission guards from a caught native fault (128 failures per process maximum).
An `original-group-ready` refusal also includes that invocation's literal
`originalGroupReason` and fault code. This thread-local diagnostic is not retained
authority, a readiness certificate, or permission to retry the native order.

Optional `KENSHICOOP_ENV_TRACE_SID` filters the private raw-load/activation trace
by one exact native template SID (1–127 bytes), selected before the original
callback. Unrelated templates do not consume either selected 128-observation
budget. Unreadable or invalid selection stays unavailable rather than falling
back to a broad trace; an unset selector retains the existing broad budget only
when the full experimental environment hooks were explicitly enabled.
An exact selector includes positional activation with either
`createPhysical=true` or `false`; the legacy broad mode still records only
physical activation. A callback must actually appear to certify that branch:
ordinary native trade429 passed but recorded no selected nonphysical activation
and no full-handle overlap with its shop display objects.
Callback totals and selected counts remain separate. A RESULT cannot select an
earlier INPUT retroactively, and a matching SID or source/state name is still not
positive saved/procedural provenance. The existing Harness environment reset
clears this selector before subsequent runs.
Selected INPUT activations also log bounded main-image caller RVAs and the native
inventory-bookkeeping thread flag. These records identify the genuine creator
path; they never grant origin, exclusion, interaction permission or readiness.
With environment authority OFF, an explicit valid selector can install only the
Harness raw-load and activation observers. Require `TRACE-HOOKS` with successful
activation/raw installation and `authority=none interactionHooks=0` in both
startup logs; compilation alone does not prove that installation ran. This path
does not enable origin hooks, population/deferred capture, interaction vetoes,
birth/exclusion records or region readiness. Absent/invalid selectors install no
observer hooks in this mode. The ordinary `native_trade_watch` plus inventory
dump can therefore observe the stock/window path without opting into world
reconciliation; any target still needs current-run full-handle correlation.

`KENSHICOOP_INV_DUMP=1` also enables a bounded, read-only
`ZONE-ITEM-REJECT-SUMMARY` / `ZONE-ITEM-REJECT` observation of native zone-registry
items excluded by `onGround == false`, after inventory/equipment exclusions.
These rows share the ground census's local observation identity, not a network
world/load epoch. They do not change capture filters or prove procedural origin,
safe removal, reconciliation, READY or a complete world-object set.

`KENSHICOOP_NATIVE_MERCHANT_BODY_OBSERVE=1` opts the native transaction watcher
into a separate read-only physical worn/held equipment observation. It is off by
default and does not read the shop assortment as a substitute for personal gear.
The opt-in watcher emits explicit `NATIVE_BODY PREPARE` / `NATIVE_BODY ADMIT`
before its observation interval, requiring a fresh physical body binding in the
current world/load within the existing 30-second preparation budget. Every
subsequent sample queries that binding again; later missing identities remain
visible failures rather than being filtered out. A pending shop-stock checkpoint
does not replace or invalidate a separately established physical body identity.
`Test-NativeMerchantBody` requires complete paired observations, preserved item
multiplicity and an actual HOST garment witness; empty, truncated, unmatched or
weapon-only fixtures fail. Its `sampleMs` pairing assumes the private HOST/JOIN
pair shares one Windows boot clock. A passing stock/coins test does not certify
personal equipment, and matching equipment data does not certify rendered meshes.

#### Outside camp: private saved-witness preparation

The observed `mine1` generated camp is **21,30**, not the empty old22,32
target. Approved02/sequential native mining logs show14/13 generated beds
respectively, with SID `16845-nodes_otto1.mod`; layouts vary. The three protected
beds reported in21,31 are unrelated and cannot satisfy this same-cell fixture.
The outside lifecycle now stages the complete saved player roster at
XZ=(-47490,-6900), using native terrain height (initial streaming fallback1280),
and uses21,30 consistently for readiness, capture, selection and phase evidence.

Use a private `mine1` copy containing both player squad tabs. If no genuinely
saved protected witness exists in21,30, prepare one **before** attempting
`procedural_beds_outside_lifecycle`:

1. In a single private HOST using the exact Harness build and an independently
   owned save root, select `KENSHICOOP_SCENARIO=procedural_beds_outside_prepare`
   and `KENSHICOOP_SAVE=mine1`. Clear `KENSHICOOP_SETUP` and
   `KENSHICOOP_BAKESAVE`; disable save/load synchronization and start no JOIN.
   Set `KENSHICOOP_OUTSIDE_PREPARE_SAVE` to a caller-generated fresh name:
   `'outsidecamp-' + [guid]::NewGuid().ToString('N')` (44 characters).
   Supply that exact output name explicitly; there is no default save name.
   Use the parent's approved owned-game launcher/safety observer, not an
   untracked process launch. Do not use `bake_scene.ps1`: its supported setup
   list/completion contract does not include this diagnostic.
2. Preparation rejects an unreadable native save root or any existing output
   file/directory, both before relocation and immediately before save issue.
   It moves the full roster, waits for a complete nonempty **real generated**
   camp capture and native factory readiness, then uses the existing native
   builder/deed APIs to create one completed player-owned protected bed at
   lead-offset(32,24). After eight seconds it requires the same exact native
   hand/state, protected origin, ownership and21,30 census membership.
   It never creates, relabels or adopts the generated camp beds.
3. `SCENARIO OUTSIDEPREP` records the exact requested name, hand/descriptor,
   generated count and `issued=1 persisted=UNVERIFIED reload=NOT_PERFORMED`.
   This is **only a native save request**, not a disk-commit/reload result.
   It always leaves `passed=false`. Before save issue it has a180-second
   preparation deadline; after issue it never self-exits the deferred save.
   Parent owns actual completion observation and clean exit, with a sufficient
   external lifetime. A pre-issue deadline failure establishes no fixture;
   use a new fresh name on retry. This diagnostic is never lifecycle acceptance.
4. Parent must observe actual native save completion and stable on-disk
   `quick.save`/platoon/zone output at the exact native root/name, preserve its
   inventory/hashes, exit cleanly, then reload that exact output with the
   preparation scenario/environment **cleared**. Observe the witness's exact
   native hand and full descriptor as protected in21,30 on both roles, and a
   complete nonempty genuine generated set. An issued request or neighboring
   saved bed is insufficient. Do not promote an unverified output to fixtures.
5. Only then run `procedural_beds_outside_lifecycle -Save <verified-fresh-name>`
   through the paired native harness. The newly created lifecycle sentinel
   remains separate at lead-offset(12,8); do not use it as the pre-existing
   saved baseline. Retain every full-set, descriptor, world/load/epoch, actual
   native sleep/occupant, baseline/sentinel preservation, unload/reload and
   reconnect check. No fixed14/13 count is an acceptance shortcut.

For slow native admission/screenshots use explicit long waits, e.g.
`-ScenarioWaitSec 900 -JoinAnchorTimeoutSec 300`, in addition to the parent's
chosen arm deadline and lifecycle duration. The launcher must preserve explicit
HOST/JOIN wait arguments over manifest screenshot defaults. A225219ms strict
HOST admission was observed; an early or wall-occluded screenshot is not useful
native use evidence. Source preparation support does not certify save persistence
or any outside lifecycle phase; those remain parent-run native requirements.

The outside post-reconnect order records `SCENARIO PROCORDER` native actor,
medical/task, bed descriptor and occupant evidence before issue and during
readback. An unconscious/dead/carried/captive actor or another bed occupant is
an explicit fixture failure, not a successful sleep order. `orderWorkAt` returning
does not prove use: require the current same-bed native occupant/task/position
within 20 seconds. The captured outside camp has actually knocked out the HOST
actor during this window; matching full sets across reload/reconnect did not
make that full lifecycle test pass. Use a genuinely suitable saved fixture;
do not heal, force poses or change NPC factions to manufacture acceptance.

#### Outside public town: private initially-absent-region fixture

The Harness-only `KENSHICOOP_OUTSIDE_NATIVE_TOWN=1` selects an alternative
fixture for both `procedural_beds_outside_prepare` and
`procedural_beds_outside_lifecycle`; the default camp path above is unchanged.
The selector belongs to the Harness-managed diagnostic environment: a paired
`-DiagEnvOverride` may enable it, and the next scenario or free-play transition
must clear it. It is not a network admission or invitation control.
Preparation first captures a complete actual native loaded-region membership,
then selects a native public town outside that entire membership and outside
Hub20,32. `SCENARIO OUTSIDE_INITIAL` delimits every initial member;
`SCENARIO OUTSIDE_TARGET` records the actual target, native position and town
handle. There is no assumed nine-region membership or fixed bed count.
Town ownership must be non-player and nonenemy in both faction directions.
That ownership check does **not** prove that every nearby NPC is harmless.

The native region must finish loading and supply readable terrain before
relocation; this mode has no guessed terrain-height fallback. Only genuine
native generated beds satisfy preparation. The separate protected witness,
unique output name, deferred-save completion, stable disk inventory, clean
exit and exact-output reload requirements above still apply. On reload the
saved HOST anchor and full roster must already occupy the selected region;
the lifecycle must not silently relocate an arbitrary save to make it fit.
Native handles are process-local: preserve each role's full current handles
and compare the saved witness's persistent descriptor and protected provenance.

New positive native-town fixtures require
`KENSHICOOP_OUTSIDE_NATIVE_BED_DESCRIPTOR` to name a fresh private `.bin` file
outside the game/save directories. Preparation screens the complete genuine
non-replica bed census for both original actors using signed native costs,
power and slot access. It skips towns with no currently available no-charge
candidate before issuing any bed order. Negative indoor cost is rejected;
negative outdoor cost is only a candidate, not proof of native acceptance.
Neither town publicity nor a successful cost query counts as accepted use.
After choosing a bed, preparation never substitutes another on native refusal.
Both original actors must ordinarily use that exact bed, one after the other:
native occupant, bed pose and physical XYZ must agree within0.01, followed by
normal task cancellation/movement and observed release. No generated-bed
ownership, occupant, rental, wallet or AI acceptance state is forced.
The single-HOST preparer requests ordinary1x PLAY through the existing loud
native speed setters before each participant's order. An earlier pause must not
leave a frozen attempt unexamined. `OUTSIDE_PREP_ORDER` records
dispatch only; bounded five-second `OUTSIDE_PREP_WAIT` samples expose actual
speed, pause, clock, pose, occupancy and positions. Neither is accepted use.
This diagnostic request does not alter production pause/speed arbitration.

Only then may preparation create the separate protected PLAYER witness,
write/flush the full native descriptor with `CREATE_NEW`, and request the
fresh save. The descriptor is a private test input bound to the exact same
pinned Harness ABI, **not** a network format, persisted-save certificate or
QA PASS. Supply the same immutable file to both lifecycle processes.
Initial selection must find exactly one current native bed with the full
descriptor; missing, duplicate or unreadable input cannot choose a fallback.
The subsequent14–45-second native-use oracle, full dynamic HOST/JOIN sets,
protected witness, unload/reload and reconnect checks remain unchanged.
The Harness environment manager clears the descriptor selector between runs.
Older failed fixtures/evidence must remain intact and be reported separately.

The saved public-town lifecycle uses ordinary `loadSave`, not the native
`probeImportFixture` path. `KENSHICOOP_OUTSIDE_NATIVE_TOWN` selects the test
target only; it must not regenerate the saved native layout. Verify the
actual engine `Loading game` record for the exact fixture name before
certifying ordinary reload. A separate preparation/import experiment is
not a substitute for that evidence. Preserve the full saved native state and
protected witness; do not relabel restored beds as newly generated to admit
the scenario. Connect-push reads the actual loaded save name/root through
the existing normal path; there is no import-specific name adoption.
The supported Camp Bed HOST catalog also includes positively journaled,
saved non-PLAYER beds. Authority membership does not change their saved
birth provenance or make them removable. JOIN admits a saved bed only
through its exact current HOST binding. The native census keeps every
original saved baseline, including the original PLAYER witness, under
preservation checks independently of authority membership; removal still
requires genuinely generated, safely removable provenance.
On JOIN, keep the original pre-adoption native baseline. A restored bed
positively adopted into a current HOST binding must still retain its exact
native handle and full state; changing classification alone is not deletion.
Region ownership is read from Kenshi's native object/parent membership, not
inferred solely from the bed's positional cell. A nested bed may cross that
cell boundary without leaving its native owning region. Existing adoption
requires a one-to-one full native descriptor match and resolved ownership.
Before any mutation, every missing row must pass the shared native placement
preflight. A cross-cell placement needs a uniquely resolved, live native
inside-parent in the authoritative region and finite native world bounds
containing the requested point; claimed anchors or town membership alone
cannot authorize it. Creation repeats that preflight and checks the created
object's actual native region before success. Unresolved ownership remains
pending, never an implicit READY or permission to remove a saved/PLAYER bed.
A materialized but unverified creation fences subsequent factory calls.
The single bounded pending record can recover only from a complete native
census proving the original instance's handle, journal generation, full
expected state and owning region. Changing wire identities cannot bypass
it; an unknown partial birth remains fenced until the native-world reset.
This fence never substitutes for current snapshot validation or READY.
The initial-entry quiet observer covers Hub and outside lifecycle alike.
It only requests a fresh full census after actual native occupancy, pose
and physical position match; it does not issue orders or relax deadlines.
Initial HOST order diagnostics also record the current full actor claim,
medical state, task subject, occupancy and native const `isFreeSlot` /
`couldIOperate` results before dispatch and on the existing evidence ticks.
These initial samples are observation-only: they do not reserve a slot,
change eligibility, reissue commands or alter the14–45-second use window.
The same initial window samples SDK-declared body/task-system fields and
the native first-order getter on state changes, capped at64 records.
`PROCTASK` distinguishes queued order, active action and completion /
impossibility flags; `PROCTASKCOND` records static requirement/result
definitions with `evaluated=0`. It does not run requirement checks, score
goals, clear tasks, retain action pointers or promote a brief task into
accepted use. Initial diagnostic changes never extend the use window.
Existing order-evidence ticks also record the declared native indoor
destination and a bounded copy of `failedGOAPGoalDebugString`.
`PROCNATIVEPLAN` distinguishes unreadable, empty and truncated cached text;
only its owned copy is sanitized. The cache may describe an earlier attempt,
so it is not an evaluated requirement or proof of the rejection's cause.
With `KENSHICOOP_BED_TASK_TRACE=1`, Harness additionally observes
`3460-otto.mod` and `64614-rebirth.mod` on both roles. `SUBSET_BIRTH` joins the
post-construction full native handle to origin, save flags and nested/deferred
scope captured **before** the native factory call; at most 128 births and 128
additional unknown-input rows are emitted per world generation. Complete native
censuses add `PERSISTENT_ID` rows with the full current handle and the public
`InstanceID`/layout fields. UID/layout bytes are hex-encoded with their original
lengths and explicit truncation/read status. Empty, truncated or unreadable IDs
are not identity evidence. These observations do not enroll either template in
authority, normalize its construction progress, change READY, or authorize
deletion. Native handles remain process-local; matching geometry or the first
four handle components is not a substitute for verified persistent identity.

The same birth row also records pre-factory reference presence in `refmask`
(callback=1, door=2, Layout=4), without retaining or dereferencing those pointers.
Typed input metadata records source/container/base/instance presence and the
source name, base SID, `GameSaveState.instanceID` and `ObjectInstance.refID`.
Each text field carries its original length, copied-byte count and read,
truncation and fault flags; at most 160 bytes per field are hex-encoded.
Source metadata has a separate exception boundary from origin classification.
The checked 4096-byte row formatter reports an explicit format error instead
of silently clipping evidence. Input keys and template references do not imply
global identity, Layout ownership, safe callback replay or mutation permission.

Harness-only `PARENT_ID` observations use the typed furniture-parent getter,
resolve the parent's complete local handle back to the same current object,
and independently verify the child's containing-building relation. Records
include bounded parent instance namespace/UID/layout/template bytes and position,
with explicit presence, read, current-object, relation and truncation flags.
These observations can test parent-scoped source-member identity candidates;
they do not establish global lifetime identity, region-recreation continuity,
safe Layout ownership/removal, or permission to mutate unverified furniture.

The separate Harness case `procedural_parent_identity_lifecycle` observes
region `25,34` through `first_entry`, `absent`, and `reentered` receipts.
Each receipt must bind to a complete current native census; absence requires a
nonempty complete active-region registry excluding the target. The case moves
the complete saved player fixture through the existing controlled native
relocation path; it does not create, remove or operate unverified furniture.
Its oracle compares every discovered candidate and full descriptor, distinguishing
retained local objects from an actual new native birth after certified absence.
Neither path alone certifies global lifetime identity or safe Layout mutation.
The original outside-lifecycle case retains its own deadlines and criteria and
must also pass after changes to their shared capture or fixture-movement helpers.

A complete native absence retires the HOST region incarnation even when its
returned descriptors are unchanged. The next complete HOST catalog advances
the epoch and clears peer acknowledgements while retaining logical object IDs.
An incomplete registry does not prove absence, and an incomplete returned
census must not consume a pending epoch renewal.

Current `PERSISTENT_ID` rows also bind source observations to the native record
generation and birth counter captured with that object. The identity oracle
requires a complete matching source prefix and rejects saturated tracing
(128 or more births), stale generations and unreadable history. Repeated births
of unrelated objects do not invalidate a candidate; competing births for its
complete local handle, including different templates/functions, remain ambiguous.
An initially complete nonempty saved UID excludes an unrelated row from the
initial empty-UID cohort; it must not exclude a returning original member.
Missing or truncated identity evidence cannot establish that exclusion.

Native sector save/reload can replace an initially empty child UID and populated
layout identity with a saved UID, a different signed namespace and an empty
layout identity. The Harness source tracker retains the original source bytes
and namespace, layout slot and full parent identity through this transition.
`PARENTORIGIN` binds that original key to a fresh current native census row.
A saved alias requires the actual owning `instanceID` member in the serializer,
one unambiguous nested constructor, the exact output state and literal assigned
UID, and a subsequent matching saved factory birth. Every same-member
constructor is counted, including calls outside the diagnostic sampling cap.
Changing the literal saved UID invalidates prior reload proof. Local saved UIDs
and all five local handle words remain intact; neither filename normalization
nor a process-local pointer defines a cross-peer key. These observations do not
authorize furniture mutation or certify ordinary bed use and reconnection.

The same opt-in Harness trace observes naturally occurring
`Building::_NV_serialise` calls with paired `SAVE_ID` entry/return rows and
`SAVE_EDGE` assignment rows. The supported native member-return ABI uses an
explicit hidden output argument; mismatched native byte guards refuse this
observer, not ordinary procedural hooks. The original serializer runs exactly
once, outside observer locks and exception boundaries. At most 128 calls are
sampled per world generation, with generation-fenced publication and bounded
child/parent identity fields. Observing the engine assign a saved UID proves
that individual call's transition only: collection ownership, save-to-load
continuity, returned current state and mutation safety require separate evidence.
A failed lifecycle remains failed even when a natural assignment was observed.

Additional byte-guarded `SAVE_SOURCE_CTOR` and `LOAD_SOURCE_CREATE` observers
record natural `GameSaveState` construction, borrowed input IDs and returned
source/instance pointer agreement. Each is capped at 128 samples per generation.
The constructor returns its receiver; the load-source method returns void.
Neither observer walks native source registries or instance maps. Supplied
collection metadata and process-local pointers are correlation evidence, not
verified collection membership or global identity.
Constructor rows also include the captured native `caller` and `imageBase` for
offline call-site correlation; neither grants permission to dereference an
inferred receiver or establishes an owning collection.
`LOAD_INSTANCE_SOURCE` additionally observes the byte-guarded native
`RootObjectContainer::_NV_loadInstance` callback from its exact supported
`loadToReality` caller. It copies the borrowed state UID, receiver/source
relationship, and a typed zone/backlink observation through the isolated
`ZoneQuery.cpp` bridge. It does not reconstruct the caller's collection register,
walk an instance map, retain borrowed pointers, or certify active-registry
membership. `PERSISTENT_ID` object/member addresses and constructor collection
source equality are process-local correlation only, never network identities.

The same opt-in Harness trace byte-guards the public
`RootObjectFactory::create` entry and records `TYPED_FACTORY_BEGIN/END` around
its natural invocation, including the typed `RootObjectContainer*`, group type,
borrowed source metadata and returned full native handle. `SUBSET_BIRTH` carries
the thread ID so nested births can be correlated to those call intervals.
The original call runs once with unchanged arguments; native exceptions still
propagate. Observations are capped at 128 per generation, reset with the other
source counters, and do not retain SDK pointers beyond the invocation.
These rows do not infer a container from an opaque `Layout*`, authorize replay,
or change provenance classification, category activation, mutation or READY.
For a typed initial building-interior receiver, the END row also copies a bounded
SDK `things` vector observation and compares the returned building's furniture
pointer with that receiver. Registry read bits are 1 for the current typed
receiver, 2 for the verified building/data and furniture read, 4 for bounded
vector storage (at most 4096 entries), 8 for unchanged pointer/count/capacity
after the scan, and 16 for a guarded read fault. No element is dereferenced.
`registryMatches` reports occurrences of the exact returned object, not source
ownership. This read is invocation-only and does not establish atomicity,
an exclusion lease, or lifetime after the original factory callback.

An additional, default-off Harness source-replay smoke is enabled only by
`KENSHICOOP_PROC_SOURCE_REPLAY=1` together with `KENSHICOOP_PROC_REPLAY_SOURCE`,
`KENSHICOOP_PROC_REPLAY_UID`, `KENSHICOOP_PROC_REPLAY_SID` and
`KENSHICOOP_PROC_REPLAY_POS` (`x,z`). It selects one fresh, unoccupied bed by its
observed original source key and position. During the supported native
`populateBuilding` invocation it owns copies of the source state and instance;
after normal parent population completes, it checks the current parent and full
native handle, then exercises SDK unload and typed creation with the unchanged
recipe. Typed receiver pointers never survive that enclosing invocation.
Separate `TYPED_SOURCE_REPLAY_*` rows expose the controlled operation, native
handles and dynamic borrowed-registry counts; the normal factory observer still
forwards each original call once. This is a fault-injection prerequisite for
missing-object recovery, not production reconciliation or a global lifetime
certificate. It does not relax mutation, category, source-ownership, complete-set
or READY checks. Same-bed use, reconnect and AI/navigation safety require their
own native acceptance evidence.

`TYPED_SOURCE_REPLAY_ADMISSION` reports the first failed prerequisite in its
original short-circuit order, or `captured`, for at most eight exact-source
observations per process. These diagnostics do not bypass admission or prove
that replay, source ownership or reconciliation succeeded.

Saved NEST height restoration is a separate, experimental
`Harness && KENSHICOOP_NET_DIAG` path. Enable
`KENSHICOOP_ENV_NEST_RESTORE_SAVED_Y=1` before process startup; it is off by default
and unavailable in production builds. Saved Y is an explicit restoration policy,
not a guarantee made by the stock engine: ordinary cold loading preserves it when
the real terrain query returns `-99`, whereas a warm renderer can reproject it.

Admission follows the current saved collection (type 38), its actual instance-map
value and linked saved NEST state (type 94), through the enclosing source load,
factory work, derived NEST setup and base setup. It verifies the native saved
handle, recipe, owning collection, non-player faction, invocation generation and
thread, input pose and the unpublished native construction state. `firstTime`,
UID or XYZ alone never authorize restoration. Nested callbacks shadow the
invocation-local certificate; unknown, ambiguous, player-owned or already
published graphs fail closed. Finite saved Y greater than 1 is required because
the native position accessor can itself reproject lower heights.

For the pinned Kenshi 1.0.65 executable, a byte-guarded adapter at the single
`TownBase::setup` height-query call forwards the original query exactly once,
then selects the admitted saved Y before the native Y store and subsequent
spatial initialization. The global terrain observer remains observational.
There is no artificial `-99`, post-setup root movement, pointer/UID rewrite or
parent-graph recreation. Unsupported bytes or late installation refuse the
adapter. `NEST-SAVED-RESTORE` records admission, original/selected/saved height
bits and the source occurrence; `NEST-TERRAIN` still reports the real query result.

The ordinary diagnostic command `NEST_RESTORE_OFF` disables further saved-Y
selection immediately, without uninstalling hooks or moving existing objects.
The following native setup then follows the original height result. For isolated
load controls, `KENSHICOOP_HARNESS_OFFLINE_RESTORE=1` allows ordinary diagnostic
`LOAD_SAVE <name>` only while networking is idle. `OFFLINE_RESTORE ... WORLD_LIVE`
requires a real native load-generation transition; it is not a READY or graph
acceptance receipt. Clear both opt-in environment variables after the experiment;
the harness managed-environment cleanup includes them.

Native evidence for this prototype covers cold HOST/JOIN and warm JOIN setup for
NEST regions `19,33`, `20,33`, `21,33`, plus actual unload/return, reconnect and two
different actors using the same bed. The unchanged paired bed oracle compared
the full current 56-bed HOST/JOIN sets, including descriptors and multiplicity,
not a fixed count as the acceptance rule. A separate ordinary offline run covered
cold load, warm reload and live disable followed by another warm reload.
READY, identity checks and network transport were not relaxed. These results do
not certify every attached furniture/item graph or general AI/navigation safety;
the separate missing-root report for `34,33` remains unresolved. Keep the policy
opt-in until those wider cases have their own native evidence.



After the return window opens, `PARENTLIFE_UNREADY_OBSERVATION` can request a
native census every ten seconds while gameplay is live but paired READY is held.
It never emits a successful lifecycle receipt or changes the original deadlines;
the census retains its existing region-completeness and binding checks.
`procqueue-layout` similarly reports scalar SDK/native layout consistency only:
current queue-node traversal remains unavailable without an ownership proof.
The parent-lifecycle Harness scenario requests ordinary PLAY once at start so
the engine can consume its own queued physical work before departure. It does
not force the queue consumer, bypass pauses in production, relax READY, or extend
the unload/return deadlines. A matching physical return census still cannot
replace the saved-UID lifetime and real-interaction checks.

The native `togglePause` hook explains engine streaming/save pause changes and,
when no enclosing player command or quiet write owns the call, restores the last
player vote highlight. A native highlight change must not become a button-only
network pause request. Enclosing `userPause`/`setGameSpeed` commands retain their
own highlight snapshots; this does not unpause the engine or bypass READY.


The native-set oracle separates identity domains. Across HOST/JOIN, managed
`OBJECT` rows must retain HOST network IDs and every physical descriptor field.
Unmanaged `PRESERVED` rows compare as a case-sensitive multiset of all descriptor
fields, including multiplicity, raw progress and parent/state fields; local
engine handles are not network IDs. Within each role, lifecycle preservation
still requires the complete five-field native handle and unchanged descriptors.
Physical parity does not establish persistent identity, interaction safety,
READY eligibility or permission to delete an unmanaged object. Historical
raw-handle comparison failures remain diagnostic evidence, not rewritten results.

For private outside-bed diagnosis, Harness accepts explicit
`KENSHICOOP_BED_TASK_TRACE=1` in `DiagEnv`; the shared environment applier
clears it before the next ordinary run. Only the outside lifecycle HOST
installs the typed native observers. `PROCTASKHOOK` reports installation;
`PROCTASKNATIVE` and nested `PROCTASKSTATE` report naturally occurring
requirement results, supplied targets, action context and impossibility
notifications. `PROCTASKACTION` records live before/after action identities,
native task metadata, furniture mode/hand and untouched native update delta.
The typed `CharBody::_NV_update(float)` and public `endAction()` observers
distinguish an action transition inside those calls. The typed
`AITaskSytem::taskImpossible()` observer records direct API writes and their
natural callers, including writes that bypass `CharBody::notifyTaskImpossible`.
Its installation status is separate; inline/alias writes remain uncovered.
Natural `UseableStuff::hasPower()`, base `getCostToUse(Character*)` and
`Ownerships::canIUseThisBuilding(Building*,Character*)` calls are observed only
for the freshly validated bed pointer; cost/permission also require the
published actor argument. `nativeValueRead/nativeValue` preserve signed cost
separately from normal-return status, including a legitimate negative cost.
Policy-hook installation has a separate mask. A missing base-cost event does
not establish that virtual overrides were covered or that cost was zero.
Power has no actor argument: its published actor is scope context, not an
argument supplied by the engine. Caller/action identity remains necessary.
No power, cost or permission predicate is re-evaluated by these observers.
Vtable/function addresses are identities
only: no slot or task function is invoked to diagnose it. Saved Tasker pointers
are never dereferenced after a native call can destroy them. Timer fields are
raw native integers, not wall-clock deadlines. No evaluator is called again,
and native arguments, outputs,
results and exceptions are preserved. In particular, `failedOn` is never read
or initialized: cached-false and missing-subtarget returns need not write it.
State results mean desired-state satisfaction, not the raw predicate value.
The normal pump refreshes the fully validated actor/bed scope every 500 ms,
with a 1500-ms maximum freshness. Its absolute 45-second end uses the pump's
original monotonic clock origin, not elapsed time sampled before validation.
Callback records are bounded and semantically deduplicated without XYZ/timestamps.
The key retains Tasker-identity transitions and before/after virtual targets
without turning allocator-address churn or raw timer updates into new events.
The normal pump drains records; `PROCTASKTRACESTATS` exposes omissions and
saturation. `PROCTASKTRACECLOSE` reports in-flight calls at drain start and end,
scope/generation identity, and pending records. A callback finishing during the
drain can change already-printed totals even when it adds no unique record;
therefore only an already-quiescent, closed scope can certify a final drain.
Closure never waits on engine threads. Observing these boundaries or a
notification is not proof that every action/flag writer was seen.
This diagnostic does not establish a gameplay fix or change the lifecycle
oracle; runtime hook coverage and actual native use must still be verified.

Do not assume a saved or reset camera view exposes the target bed. Native
`focusCameraOnObject` applies its own zoom preset and can replace the camera
orientation, so resetting immediately before focus does not establish useful
framing. The unsuccessful reset experiment was removed; capture the actual
owned view before ordinary UI interaction. Neither camera framing nor input
delivery establishes accepted use. The actor, target, readiness gates and
14–45-second native-use window remain unchanged.

Outside lifecycle consumers validate numeric grid coordinates in0..63 and
reject Hub even when spelled `020,032`. Both the shared lifecycle oracle and
the outside wrapper enforce this rule; complete sets, native occupancy,
unload/reload, reconnect and the340-second final phase remain mandatory.
Successful compilation or fixture preparation alone does not certify the
outside lifecycle; retain the actual parent-run HOST/JOIN evidence.


The native `chest_lock` driver now arms only in a current paired world and
follows actual locked/unlocked transitions rather than absolute action windows.
It issues two real HOST lockpick orders, permits up to 180 seconds per pick,
relocks only after observing the first unlock, and holds the final unlock for
30 seconds on both roles. The manifest allows 540 seconds; screenshot anchors
require the actual second unlock. Every accepted native sample must retain a
bound five-word `canonical5` chest root in the current world/load; local handles
may differ across peers, but the canonical roots must match in every phase.
Missing/rebound roots, duplicate clock samples, discontinuous current-world
evidence and a JOIN ending after only ten final seconds fail. The driver processes
each elapsed native clock tick once, including phase transitions. Native
replay/reconnect/unload coverage remains separate from this basic two-unlock case.

`chest_lock_lifecycle` is a separate opt-in private paired case (`sync`,
900 seconds), not additional coverage implied by `chest_lock`. The runner
creates a fresh `KENSHICOOP_LOCK_LIFECYCLE_NONCE` automatically and restores the
launch environment afterward. The nonce/event handshakes only coordinate timing;
they cannot prove native unload, reload, lock state or completed reconnection.
The independent `ChestLockLifecycle.ps1` consumer requires the full saved player
roster and canonical chest root, six fresh registry-absence/roster-away samples
over five seconds, actual native return/rebind, real transport departure and a
new host-issued completed load, then at least 31 paired native final readbacks
over 30 seconds. Local handles may legitimately change on the new load.

`LOCKLIFE-native-lifecycle-2` distinguishes scalar `pairedSessionReady` from
full `pairedWorldReady`. The former proves current transport membership and
completed authoritative load only; it never grants native access. Controlled
Baseline/Away/Reload streaming waits keep the original deadlines, perform no
native dereferences and must re-establish fresh native proof after readiness
returns. A peer may already relocate while the other still awaits the basic
barrier; baseline resume requires a fresh native unlocked-root read before
the local unload stage. An intact session is not a native-read permission.
Only the actual paired reload boundary permits a pointer-free transition into
controlled reconnect. A peer returning early may invalidate the remaining
away proof and conservatively fail; never replace that proof with an event.
Parser regressions are not a native lifecycle PASS.

Native merchant/stack/mining watch cases likewise require the actual current
paired world before their executable clock or fixture mutations. A historical
post-READY membership loss is not repaired merely by rejecting an unsafe test
start. Reproduce it with the bounded `NATIVE_DROP` diagnostics before assigning
a transport cause.

`mint_aggro` also pins the complete authenticated participant claims and current
paired world/load before any scenario NPC/AI action. It rejects a lost scope
before further native actions. Successful HOST/JOIN observation windows remain
85/76 seconds, followed by a 30-second completion hold on each role; failed cases
retain the four-second hold. Admission or a scenario `RESULT PASS` does not
override independent drift/combat gates.

`mint_aggro_scope_loss` separately exercises loss *after* native admission and
fixture observation. The runner reserves a fresh absolute
`KENSHICOOP_NATIVE_AGGRO_SCOPE_BARRIER` receipt base. Both roles must independently
observe the exact HOST-minted native NPC binding before the real JOIN disconnect/
reconnect callback. After each role observes actual scope loss, the consumer
requires at least three seconds of advancing rejected samples with frozen native
call counters and no native operations. It also binds the original admission,
scoped departure and subsequent transport records causally; duplicate/stale or
unrelated records fail. WELCOME proves transport reconnection only, **not** a
completed new-world READY. `SevenSyncNativeRegression.Tests.ps1` includes both
legal reused-slot and fresh-slot reconnects and rejects mismatched identities.

The procedural lifecycle driver likewise stops native work under an unready
current context and returns immediately after invoking its reconnect callback;
the old tick's context cannot authorize subsequent census/order reads. Do not
reinterpret an incomplete/zero-scope census as a successful current-world sample.

The native paired runner archives engine/render/save/loader logs in `finally`,
including early failure, only for roles actually launched and files fresh since
their native launch. An early owned-process exit is distinct from a startup
budget expiration; preserve its observed exit code and the configured deadline.


An incomplete native census remains an invalidating attempt, not usable proof.
`queryRegion=false` clears its output: zero world/load in those records does
not establish that the production coordinator reset, nor that physical beds
were absent. Current logging combines physical capture and reconciliation
completeness; separate raw physical diagnostics are not implemented here.
Do not substitute an older complete census for a newer incomplete attempt or
relax full native object-set, scope, epoch, occupancy or preservation checks.

The full native census also records protected saved/player-built beds by their
complete native handles, separately from procedural IDs. Compare their raw
native states: existing saved beds can have construction progress `5`; it is
not a normalized fraction and must not be clipped to `1`. The first extended
run matched 18 procedural plus 6 protected beds per peer, but correctly failed
because its movement scaffold never proved native region unload. A stale bed
task immediately after native release is not occupied-bed position evidence.

The extended native run
`tools/test-runs/procedural-beds-lifecycle-native-20261015-3` passed on two owned
Steam 1.0.65 installations on the secondary monitor. Before reconciliation JOIN
had 24 procedural beds versus HOST's 23; native removal and creation completed
before ACK, scope commit and `WORLD_READY`. Both complete current sets matched.
Actual native unload/reload changed HOST's layout to 19 procedural beds in epoch
2; JOIN adopted that complete set, rather than retaining a fixed expected count.
After a real disconnect and forced streamed-save reconnect, both peers retained
the same 19 logical IDs and 6 protected native handles/descriptors. Distinct HOST
and JOIN characters then occupied logical bed `24` in turn, as observed in both
native processes. Native path orders, occupancy, player-built ownership and
engine-integrity gates passed; no global AI/navigation guarantee is implied.

Full native XYZ, type, floor, parent and gameplay-state fields matched; quaternion
components differed by at most `1.19e-7` after native normalization, below the
canonical comparison precision. Protected saved/player-built states were
unchanged. Screenshot timing reported `captureOk=false`; PNGs exist, but HOST's
camera was occluded, so they are not full visual layout proof. Loopback evidence
does not certify WAN, separate-account Steam P2P, GOG or other procedural categories.

Run owned, separate game installations on the non-primary monitor with the same
exact Harness build and independent save roots. Force save streaming when
testing bootstrap; a copied fixture is not proof of network transfer. Do not
publish these local builds or replace the stable release feed.


## Local audit integration checks

Run `scripts/tests/AuditIntegration.Tests.ps1` with both Windows PowerShell 5.1
and PowerShell 7. It exercises environment cleanup, scenario precedence,
byte-preserving configuration changes, save transactions and failed restoration
without launching Kenshi or changing system settings. Free play removes
diagnostic overrides; only scripted entries pin `CELL_AUTH=0`. An absent
environment variable must be passed as `[NullString]::Value`: PowerShell `$null`
leaves an empty variable in the .NET setter under PowerShell 7.

`scripts/verify.ps1 -SkipBuild` also runs the crawl and audit integration fixtures.
Build current native/protocol/core consumer artifacts first. Run the two shells
sequentially because they share build outputs. Crawl coordinates use invariant
formatting, independently of the Windows locale. These checks do not certify
floor-item identity, NPC poses, engine pause or disconnect recovery in Kenshi.

Source receipts use ordinal path ordering: Windows PowerShell's NLS collation
and PowerShell 7's ICU collation otherwise hash the same SDK files in different
orders. `NativeBuild.ps1` also puts the running engine's built-in modules first
for child processes while retaining external module paths. This prevents a
Windows PS5.1 child of `pwsh` from binding incompatible PS7 Utility modules.
`BuildDistributionRegression.Tests.ps1` exercises both real engines against the
same consumed-input tree and rejects stale receipts after a header change.

Each consumed file is still SHA-256 hashed on every validation; there is no
mtime/size cache or skipped provenance check. The digest reuses one .NET SHA-256
instance across read-only file streams instead of invoking `Get-FileHash` for
every SDK header. Ordinal path ordering, normalized paths, UTF-8 encoding and
newline separators are unchanged. This reduces inter-launch preflight overhead
without changing paired-READY deadlines or allowing a partial world comparison.

`kit_preflight.ps1` applies the same engine-local builtin resolution before
standalone harness consumers run, not only after native-build helpers load.
This also covers `HarnessSafetyRegression.Tests.ps1` launched directly by a
PS7 parent: Get-FileHash and native input boundary compilation run in PS5.1.
`Publisher.Tests.ps1` initializes the native-build helper before its first fixture
hash, so standalone PS5.1 execution also works with an inherited PS7 module path.
The native item witness is compiled in `verify.ps1` through `v100_env.cmd`; it
does not require a caller-preconfigured `cl.exe` in PATH.

`Clear-CoopRunEnvironment` treats an absent or empty preservation list as
preserve-nothing. Explicit scenario keys restore only their captured values;
stale credentials do not survive implicitly. Both engines exercise this against
the real process environment before any game launch.

Physical W1/W2 oracles consume the emitted full before/after item handles,
recipient container, item type, occurrence ID and simultaneous bag/ground
quantities. Host seat `0` is valid; a missing occurrence ID is not. A successful
parser fixture does not certify the native item transition in Kenshi.
Floor screenshot anchors use `WPMIRROR`/`WGRP` startup records instead of
unrelated movement markers, so captures happen while both owned games are live.
For a run without a named scenario, `run_test.ps1` starts its screenshot clock
at the first observed HOST gameplay entry, before launching JOIN. Time consumed
by the staggered JOIN startup is deducted rather than slept a second time.

`world_pickup_mirror` seeds its material through the registered world-object
factory, then moves that exact object into the source bag before measuring the
baseline. Detached inventory fabrication produces a `4,0,0,0,0` handle and cannot
prove a physical transition; do not bypass handle resolution to make it pass.
The real owned HOST/JOIN run covers the full spawn/pickup/claim transaction,
not initial-world parity or simultaneous pickup arbitration.
`speed_pause_ui` defaults to the tracked `squad1` fixture, not an installation's
untracked `autosave0`. Its observer requires four actual host/client UI or
keyboard transitions and eight-second engine-clock holds; direct speed setters
cannot satisfy the scenario.
The observer first requires one uninterrupted second in the requested state:
local UI prediction may briefly revert before the host's reply. Only this settle
period restarts; a relapse during the subsequent strict eight-second hold is
still a failure, and the 45-second phase deadline is unchanged. MainBar's
`setGameSpeed(0, true)` is captured as a pause command while preserving the
previous speed tier; automatic/guarded zero writes do not create user votes.
The actual owned HOST/JOIN run passed all four transitions (eight peer holds),
with zero clock advance during both pause phases. This does not certify NPC
animation or all time-speed combinations.


During the STOP audit, the primary checkout at
`C:\Users\kotetsy\source\KenshiCoop` rebuilt v100 core/UI and v143 providers;
current checkout/configuration/source/output receipts validated in PS5.1 and PS7.
Both sequential `verify.ps1 -SkipBuild -Configuration Harness` runs passed:
543 protocol checks, production updater transactions, native frame checks,
filesystem/harness/oracle regressions, the real UDP controller and the real
NetLink host-plus-three consumer. The latter exercised READY load tokens, pause
heartbeat precedence, exact reliable/bulk delivery, world/session replay fences
and reconnect. These primary-build/consumer results alone do **not** prove
that floor items, NPC poses, engine pause or four Kenshi worlds agree. The
separate real-UI pause proof is described above.

The current protocol must be checked on both participants; old proto73 archives
are not current artifacts. To exercise the bounded menu/provider smoke with the
user's game closed, use the freshly built exact six-file Harness kit:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/run_native_smoke.ps1 -Kit C:\Downloads\KenshiCoop-dev-kit.zip -GameRoot D:\Kenshi -NativeBin C:\exact\Harness\bin -AutoConnect -Seconds 120
```

This uses the installed sanctioned loader, a private host profile and the shared
owned-process/non-primary-monitor guard. It does not select a user's save or
certify Internet reachability. In-world HOST/JOIN and two-account Steam P2P
require separate observed verification.


## Exact six-file distribution and safe deploy

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/make_mod_kit.ps1 -SkipBuild -Configuration Release -NativeBin C:\exact\bin
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/make_mod_kit.ps1 -SkipBuild -Configuration Harness -NativeBin C:\exact\Harness\bin -OutputZip C:\Downloads\KenshiCoop-local.zip
```

The ZIP has exactly `KenshiCoop/` entries: **KenshiCoop.dll, KenshiCoopUI.dll,
KenshiCoopNetSteam.dll, KenshiCoopNetUDP.dll, KenshiCoop.mod, RE_Kenshi.json**.
JSON `Plugins` lists only the core. Canonical core/UI and native receipts must
match current source/configuration; all ZIP hashes match those inputs. No
config, secret, launcher, provenance, source, probe, test or document is included.

```bat
scripts\deploy.cmd "D:\explicit\Kenshi" Harness nomirror "C:\exact\Harness\bin"
```

Deploy requires an explicit installation and defaults to **no mirror**. `mirror`
in the third argument explicitly adds `%USERPROFILE%\Kenshi-Join`; the fourth
argument supplies the exact native bin. The helper preflights all six inputs
and every destination before copying, propagates copy/hash failures, and never
copies/removes user config, saves or credentials. Keep the games closed.
The initial migration must be installed as the full kit, not through an old updater.

## Four-component updater and non-mutating publisher

Schema2 requires `transportAbi=3`, `version`, and all four
`coreSha256/coreUrl`, `uiSha256/uiUrl`, `steamSha256/steamUrl`,
`udpSha256/udpUrl` pairs. **No legacy sha256/url fields**: the published old
parser rejects before fetching/replacing the core. Hashes are lowercase SHA-256;
URLs are exactly the fixed repository/release/version/component asset paths.
Duplicate/unknown fields, malformed versions, hashes and URLs reject before
payload fetch or disk mutation. Same-version comparison checks all four images.

All four payloads validate before mutation; each stage write, flush and on-disk
hash must succeed before the durable recovery journal. Backup and promotion
failures check reverse rollback. Incomplete rollback preserves journal/backups
and cannot report success. A verified committed marker allows next-launch
cleanup only after all four live hashes match; incomplete transactions recover
before companions load. Recovery changing the currently mapped core blocks
startup until restart. Private Harness/Debug never sweeps public recovery files;
it fails closed without mutation when any are pending. Orphaned/corrupt recovery
data is preserved, never blindly deleted. Config/save/profile files are outside
the transaction.

Runtime application also owns the shared `RuntimeImages.h` lifecycle barrier:
the first UI attempt must settle before replacement, UI/provider loaders cannot
overlap renames, and new companion loads/session starts are refused after apply
until Kenshi restarts. Intentionally omitted/failed UI attempts settle too.
Complete verified rollback reopens loading; pending recovery never does. This
is separate from disk crash recovery and keeps a mapped old core from loading
new companions during the current process.

`dist\updater_tests.exe --child-fixtures` runs the focused real-process
mapped-image recovery and UI/companion lifecycle cases, not the full verification
suite. The gate test bounds actual ready/fenced admission at 10 seconds; it does
not mistake filesystem transaction latency for a loader deadlock. A delayed
post-admission case waits 12 seconds before the real install/readback/recovery;
this is injected fixture delay, not a reproduction of an OS I/O stall. The
unchanged 30-second child deadline still determines success. A missed admission
atomically prevents an unclaimed worker from starting a transaction; an already
claimed worker or overdue child is safely harvested without terminating its
writer, and the original timeout still fails the test.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/publish_release.ps1 -NativeBin C:\exact\bin -Local
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/publish_release.ps1 -NativeBin C:\exact\bin -WhatIf
```

Both modes and the default are read-only. The helper validates source receipts
and exact six-file kit hashes, prints schema2 and **unexecuted** five-asset upload
commands (kit plus four DLLs), and never uploads/tags/pushes. Explicit
`-WriteManifest -Out <new-non-stable-file>` can create a new local candidate;
`-Local`/`-WhatIf` still suppress it. Stable `dist/UPDATE.txt` and notes cannot be
written by the publisher. Publication requires explicit maintainer authorization.
After authorization, publish the matching source/tag and complete five-asset
release, verify downloaded hashes, then advance public `main` and its schema2
feed with a normal fast-forward. Never point the stable feed at missing assets
or merge the divergent private debug history over public history.

## Source and license obligations

Preserve nhoral's original authorship and AGPL-3.0; KenshiLib/RE_Kenshi GPL,
Boost, Valve GameNetworkingSockets BSD-3-Clause, protobuf BSD and all applicable
linked dependency notices. The release source revision and pinned fetch/patch
instructions are part of corresponding-source availability; do not assume a
precompiled bundle or automatic project source ZIP alone satisfies obligations.
Do not attach a separate player-facing source ZIP or put notices/source extras
inside the exact six-file runtime kit. Make applicable notices and sources
available with the source/release documentation instead.

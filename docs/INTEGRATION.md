# Source integration

Consume an immutable reviewed revision of `Guffawaffle/stfc-profiles`:

```lua
includes("<pinned-source>/xmake/library.lua")
target("your-product")
    add_deps("stfc-profiles-core")
target_end()
```

The reusable static core supplies the directory catalog, metadata and lifecycle
operations, process/session evidence, installation exclusion and protected
preferences. The JSON dependency and platform system links are transitive.
Consumers select compatible C++23/compiler/runtime settings. The separate
`examples/consumer` project verifies that the source library can be consumed
without importing the profile product's bootstrap or tests.

## Shared ownership and native API

The [canonical catalog contract](PROFILE_CATALOG_CONTRACT.md) owns per-user
paths, immutable IDs, metadata and archive/restore. Bridge and the CLI invoke
`ExecuteCatalogRequest` through the same source implementation. Native clients
may use the versioned C ABI in `include/stfc_profiles/c_api.h` and must release
responses through the matching module allocator. They must not persist a second
authoritative profile index or derive account identity from display names or
installation folders.

Game inspection and update requests follow the
[installation contract](GAME_INSTALLATION_CONTRACT.md). Clients select the
installation; the shared component owns admission, download/application and
recovery. CLI integration is documented in [runtime and CLI](RUNTIME_AND_CLI.md).

### Launcher consumers

API 2 `launcher-state` returns the catalog projection, sessions and per-profile
`activity` together under the catalog lock. Activity is `stopped`, `running`,
`unavailable`, or `ordinary`. Ordinary sessions have no isolation receipt, so
their absence never proves the game stopped. Issues remain visible. Snapshots
are advisory; launching always revalidates the requested immutable ID.
The Windows view explicitly requests `ensureDefault: true` for metadata-only
creation when Default is absent. If the catalog cannot safely admit that
identity, the response keeps the healthy profiles and a `default_unavailable`
issue. It never guesses a new Default identity past damaged metadata.

Without a selector, `ordinaryActivity` remains `ordinary`. Supplying
`gameDirectory` scopes the check to that installation. On macOS,
`allGames: true` instead checks the current user's game processes across
installations because ordinary launches share one login. Omit both
`gameDirectory` and `installationId` in this mode. Only a matching ready
session establishes a named launch. An ordinary process yields `running`,
and unresolved game activity yields `unavailable` if none is confirmed ordinary.

`launcher-launch` requires an explicit `id` and `gameDirectory` or
`installationId`. It dispatches by catalog kind through the existing ordinary
or isolated launch owner. It never uses a saved installation preference in place
of this explicit selection. macOS isolated launch still requires its runtime
and optional browser inputs. A macOS launcher that chose an app from a profile
snapshot can pass that profile's `revision` as `expectedRevision`. The catalog
checks it under lock before resolving the explicit installation and returns
`stale_revision` if it differs. A catalog-wide revision cannot authorize launch.
This checked launch also requires a canonical game path matching the saved
directory when one exists. A redirect or mismatch returns `installation_changed`.
macOS ordinary app preparation remains host-owned.
Both operations are also CLI commands with the same names.

The optional `stfc-profiles-windows-launcher` native views are built from
`adapters/windows_launcher/launcher.cc` and `maintenance.cc`. For the picker, a
producer supplies the installation and a runtime-admission callback through
`windows_launcher.h`. The picker retains the returned admission through launch
readiness. The producer owns its binary
trust checks; the shared core owns catalog and session admission. This adapter
has no dependency on mod settings, feature globals or logging.
`windows_maintenance.h` supplies the session-maintenance view and authenticated
producer callbacks described in [session maintenance](SESSION_MAINTENANCE.md).
The optional `WindowsLauncherAppearance` carries the producer's icon resource
module/ID and taskbar application identity. The view applies native small/large
window icons and sets the taskbar identity before showing UI. Artwork stays with
the producer; the shared adapter contains no product branding or asset paths.

Configuration Save/Restore and runtime configuration writes need the separate
[canonical writer admission contract](CONFIGURATION_WRITER_CONTRACT.md), including
durable reservations that survive process death before or after kernel execution
admission. That implementation/API is pending. Shared data/installation leases
and session preference-writer ownership do not provide document writer admission.

## Game host interface

Compile the sources in `adapters/community_mod/` exactly once and link the
shared core, pinned SPUD and spdlog. The adapter resolves its minimal required
IL2CPP API dynamically and validates complete managed method signatures. It
imports no full-mod helper, EASTL, feature configuration, GameAssembly import
library or logging singleton owned by the host.

A named host owns one early `il2cpp_init` hook:

1. Parse exactly one explicit `-stfc-profile <immutable-id>` before account
   startup. Install the platform process-admission hook for this named request.
2. Before the original initializer, acquire `SessionLease(root, id)` and retain
   it until process exit. Select the store mode under that lease. Initialized
   metadata or the initialization flag requires `Existing`; an uninitialized
   profile with a committed bin uses `Resume`; only an untouched catalog profile
   uses `New`.
3. Call `PrepareProfile(root, id, mode, lease)` before the original initializer.
   A corrupt/missing established store, conflicting writer or mismatched lease
   stops the process.
4. Check the original initializer's integer return value. After success, call
   `InstallProfileHooks()` before account startup resumes. It installs every
   required preference/browser hook, commits first-use preferences, then marks
   the exact session ready. The host must not publish readiness separately.
5. An ordinary launch invokes none of these profile functions and retains
   ordinary OS-user state.

Readiness confirms that isolation was installed for the requested process and
ID. It does not prove that the user signed into the intended account. Missing
established data never selects another identity or creates a replacement account.

## Browser guardian and product bootstrap

Both distributions use the same adapter. On Windows the isolated Edge directory
is inside the profile's `browser/` folder. The current runtime exports
`STFCProfilesBrowserLaunchW`; its adapter starts the same DLL through native
System32 `rundll32.exe`. That guardian acquires `BrowserLease` before starting
Edge, owns the entire child tree in a kill-on-close Job, and retains exclusion
until the tree is empty. Catalog moves and deletion require both the stopped
writer and exclusive browser-data admission.

The Mac adapter requires the `stfc-profiles` CLI beside the runtime library for
its internal browser guardian. Explicit Mac launch choices use JSON `browser`
(`chrome` or `edge`) and optional `browserMode` (`isolated`, the default, or
`incognito-test`). Both omitted preserves the legacy Edge-first isolated path.
The CLI uses `--browser` and `--browser-mode`; the coordinator passes the closed
values as `-stfc-profile-browser` and `-stfc-profile-browser-mode` game arguments.
The guardian reads those arguments and passes them to the helper, without an
environment selector or a new account callback router. Explicit choices require
both native uint32 capability sections `__stfc_profile=1` and `__stfc_browser=1`.
An older runtime is refused before launch rather than silently ignoring a choice.

Isolated mode uses only the selected Chrome or Edge app in `/Applications`,
rejects a `UserDataDir` policy override and retains the existing browser lease
and process-group protection. Explicit Chrome and Edge stores are separately
named `browser-chrome/` and `browser-edge/`; the legacy `browser/` is untouched.
The consumer resolves its default HTTPS app before launch and asks for an
explicit supported alternative if needed. The helper never changes that choice.

`incognito-test` is an opt-in experiment using `/usr/bin/open -n -a` with the
selected fixed app and its private-window switch. It omits a custom data folder
so Chromium may use its usual shared private session. The helper refuses a
disabled, malformed or unreadable Chrome `IncognitoModeAvailability` or Edge
`InPrivateModeAvailability` policy instead of risking an ordinary window. The
helper takes no browser
or data lease, publishes no owned browser group and never kills that tree.
Its readiness byte means only that the opener exited successfully, not that a
private window, an isolated session, a login or the intended account was verified.
Game preference isolation and the game's original callback remain separate.
Existing private windows, concurrent profile logins and return to the intended
game require human verification; ordinary browser cookies are not test fixtures.

Native build, Keychain sharing/consent, browser containment,
callback behavior and crash/lifecycle qualification remain open; Windows build
success is not Mac qualification.

`stfc-profiles-runtime` is the minimal profile-only bootstrap; on Windows its
output is `version.dll`. It forwards the OS version API and installs its one early
initializer only for explicit named launches. The full mod supplies its existing
bootstrap and invokes the same adapter. Users install one runtime distribution
per installation.

## Verification boundary

Native Windows core, CLI, adapter and standalone bootstrap compilation and
synthetic preference/catalog/CLI tests are available. They do not qualify live
accounts, game login callbacks, browser crash ordering or updated-client hook
compatibility. Record the exact source revision, dirty state, toolchain and any
explicit development source override. Release dependencies must remain immutable;
no binary release is qualified solely by these source/build checks.

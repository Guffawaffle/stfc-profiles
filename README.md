# STFC Profiles

Shared STFC profiles, protected account preferences, runtime isolation and game
installation coordination. This is development source. Windows builds and
synthetic tests are available; live account/update and macOS qualification remain
in progress.

## Components

- `stfc-profiles-core`: shared directory catalog, immutable IDs, encrypted
  preference storage and lifetime profile/data/installation exclusion.
- `stfc-profiles`: CLI for catalog operations, Windows user import, launch, shortcuts and game updates.
- `stfc-profiles-native`: versioned UTF-8 JSON API used by Bridge.
- Community-mod adapter: takes a profile ID and store mode explicitly from its
  host, then installs preference and browser hooks through IL2CPP/SPUD.
- Shared profile catalog and CLI: owned by this repository; the accepted directory
  layout, metadata and archive lifecycle are recorded in the
  [canonical contract](docs/PROFILE_CATALOG_CONTRACT.md).
- Bridge: consumes the shared catalog operations and supplies the requested ID
  at launch. Selection is private UI state, separate from the shared catalog.
- Game installation/update operations: part of the Profiles MVP, shared with
  Bridge under the [installation contract](docs/GAME_INSTALLATION_CONTRACT.md).
- `stfc-profiles-runtime`: standalone bootstrap supplying profile isolation.
- `stfc-profiles-windows-launcher`: native picker and session-maintenance views
  over the shared catalog and coordinator. Consumers supply their own artwork
  and runtime trust checks. See [session maintenance](docs/SESSION_MAINTENANCE.md).

The profile-only tool and community mod are mutually exclusive distributions in
one game installation. Both compile the same pinned library into their
single bootstrap DLL. Installing capability does not activate a profile;
ordinary launches retain ordinary state and named launches isolate or fail.
Shared [catalog recovery](docs/CATALOG_RECOVERY.md) and
[preference backup restoration](docs/PREFERENCE_RECOVERY.md) preserve damaged
data and remain reachable independently of ordinary profile discovery.
The explicit Mac `incognito-test` experiment retains game preference isolation
but uses the usual shared private browser session; it does not claim browser
cookie isolation or ownership of the ordinary browser.

The installation-marker selector, path-bound enrollment receipts and compatibility
wrapper have been deleted. No migration or fallback implementation is retained.
The host must supply the requested profile ID and an explicit `New`, `Resume` or
`Existing` store mode. An existing store is not silently replaced by a new one.

## Build

Use native Windows XMake, Visual Studio C++ and PowerShell 7:

```powershell
pwsh -NoLogo -NoProfile -File .\scripts\Test.ps1
```

Identity/store/catalog/CLI checks and a separate consumer project use synthetic
account data. Installation coordination may create only neutral per-user lock
files. Adapter and standalone builds use repository-owned dependencies and do
not require mod headers. An explicit consumer root can be recorded for evidence:

```powershell
pwsh -NoLogo -NoProfile -File .\scripts\Test.ps1 -CommunityModRoot D:/dev/stfc-mod
```

The native Windows picker and session-maintenance fixtures are opt-in local
checks. They use disposable catalog/process sinks and do not operate an installed
game. Optional `-Capture` saves fixture images alongside source, binary and
command evidence in `artifacts/windows-launcher-tests/`:

```powershell
pwsh -NoLogo -NoProfile -File .\scripts\Test-WindowsLauncher.ps1 -Capture
```

## Manage profiles on Windows

On **Play**, choose **Active** or **Archived**. Select a named profile and
choose **Open profile folder** to see its files in File Explorer. With Default
or no profile selected, **Open Profiles folder** opens the shared folder at
`%LOCALAPPDATA%\STFC Profiles`. Default uses the existing Windows login.

Close the profile's game before moving or deleting it.

- **Archive profile** keeps the login, settings, logs and browser data together.
- Under **Archived**, **Restore profile** moves it back to **Active** so you can play.
- **Delete permanently** is available only for an archived profile. Check the
  profile ID and type the exact name to confirm. This deletes local data and
  cannot be undone.

Compact windows use shorter button labels.

## Build verification

Adapter archive compilation does not qualify a game runtime. See
[integration](docs/INTEGRATION.md) and [remaining work](docs/ROADMAP.md).
macOS storage/loading qualification remains open.

Mac launch can select Chrome or Edge with `--browser chrome|edge` and
`--browser-mode isolated|incognito-test`. Isolated mode is the default and keeps
separate browser data; the experimental mode only reports opener acceptance.
See the [browser handoff contract](docs/INTEGRATION.md#browser-guardian-and-product-bootstrap)
for capability requirements and the remaining native test boundaries.

## License and source

Derived from [Guffawaffle/stfc-mod](https://github.com/Guffawaffle/stfc-mod) at
`323fb857f51f4cb08231d4b150ea8b5bb59340d1`. License text and attribution are retained.
[Provenance](docs/PROVENANCE.json) records the historical extraction's file identities;
[source provenance](docs/SOURCE_PROVENANCE.md) records later derivations.
[LICENSE](LICENSE) contains GPL version 3 terms.

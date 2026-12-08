# Catalog and journal recovery

Recovery belongs to the shared Profiles owner. Hosts can open the Windows
Profiles **Repair** view without first discovering a healthy catalog. The Mod
maintenance panel exposes the same view through **Repair profile data**.
Nothing is deleted or silently reset. Each mutation needs a fresh revision and
explicit confirmation; live profile writers, browsers and pending game requests
remain excluded.

`inspect-recovery` returns active/archived entries, parse problems, validated
pending metadata candidates and retained entries. `repair-catalog` accepts:

- `keep-current`: retain interrupted writes and keep readable published metadata.
- `restore-metadata`: publish one explicitly selected validated candidate after
  preserving the original primary and pending bytes.
- `complete-creation`: finish a staged creation using its original immutable ID.
  Imported profiles also require authenticated initialized preferences.
- `quarantine`: retain the complete entry under `recovery/<recoveryId>/entry`,
  outside the active/archive discovery trees. Unexpected plain files and
  oversized damaged metadata remain retainable without parsing them.
- `restore-entry`: move a retained entry back to its original location, refusing
  occupied or duplicate identities. This preserves damaged data; it does not
  certify that the restored metadata is healthy.
- `retain-stale-receipts`: preserve stale/corrupt session evidence after fresh
  global game-request and browser-group checks. This action changes no profile
  data. A subsequent repair performs its own inactivity checks again.

Original evidence stays under `recovery`; it is never replayed as session
authority. If preservation is interrupted, inspect remaining state and retry.
Unsafe links, denied access or unobservable processes are reported explicitly.

## CLI

```text
stfc-profiles recovery inspect --json
stfc-profiles recovery repair --scope profiles --entry ENTRY --action keep-current --expected-revision REVISION --confirm
stfc-profiles recovery restore --recovery-id ID --expected-revision REVISION --confirm
stfc-profiles recovery preferences --profile ID --json
stfc-profiles recovery restore-preferences --profile ID --expected-revision REVISION --confirm
```

Inspection does not depend on normal list/select success. `--root PATH` selects
an explicit disposable or operational catalog; it never selects an account.
Preference restoration is described in [preference recovery](PREFERENCE_RECOVERY.md).

## Official game update journals

The initial journal is written durably in an inert sibling preparation directory
before the active transaction is published. Killing initialization before that
rename cannot block launching the unchanged game.

Older pre-image interruptions containing only `journal.json.writing` can be
retained through `stfc-profiles game recover --game PATH`. Empty and truncated
first writes are supported; ordinary baseline and exclusive installation checks
still apply. A journal-less directory containing stage, backup or unknown files
is refused because it could represent image changes. A valid interrupted commit
uses the existing recorded rollback and verifies the restored image. This shared
official-game updater is separate from the Mod DLL replacement transaction.

Windows disposable tests cover metadata/staging repair, retained identity,
stale/active refusal, first-journal publication interruptions and existing commit
and rollback checkpoints. Mac catalog/preference branches require native Mac
qualification; Windows evidence does not establish it.

The explicit local owner-death fixture pauses the production catalog immediately
after process creation, kills that disposable owner and checks that its ordinary
or named child can proceed. Named state still requires the normal immutable-ID
lease and protected-store admission. Run this separately from product targets:

```text
xmake f -P tests -F launch_owner_fixture.lua -p windows -a x64 -m release -o ../artifacts/launch-owner/build -y
xmake build -P tests -F launch_owner_fixture.lua -y
xmake run -P tests -F launch_owner_fixture.lua launch-owner-death-tests PATH_TO_DISPOSABLE_PROFILE_RUNTIME_DLL
```

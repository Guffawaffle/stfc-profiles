# Installation session maintenance

One maintenance operation coordinates the running sessions of one physical
installation. A session is an exact process identity, not a saved profile entry.
The snapshot includes named sessions and ordinary Windows launches, including
their supported configuration route and working directory. Saved profiles that
were not running are never added to a restart plan.

This is an explicitly confirmed operation. Existing game update and recovery
requests retain their stopped-installation requirement and never close a game
merely to acquire access. Normally a producer presents the captured sessions, then calls
`Reserve` only after the player confirms which sessions will close and whether
to reopen them. The producer must accept the full plan before an initiating game
exits. Any change to the session set before reservation requires a refreshed
confirmation.

A Windows update producer may use `confirmed_ordinary_update` after the player
has already confirmed that update and automatic reopening. Only a sole ordinary
session matching the authenticated initiating PID and creation time can reuse
that confirmation. Reservation still revalidates the complete session set.
Named sessions, additional sessions, mismatched identities and inspection or
reservation failures retain visible review. Refresh never repeats automatic
acceptance. Explicit restart-all review retains its normal confirmation.

`MaintenanceCoordinator` owns the inventory, reservation, normal close requests,
stopped-installation callback and sequential restart queue. The producer owns
the action executed while installation access is exclusive: for example, the
community mod's signed payload verification and replacement. Profile and game
updaters share the same session coordination rather than implementing their own
lists of games to close.

An update producer can set `WindowsMaintenanceOptions.reopen_available` to false
when the verified target cannot reopen sessions automatically. The native view
keeps the existing layout, disables and clears the reopening choice, and permits
installation without reopening. Optional post-install setup must return normally
with start-the-game guidance when unsupported. A failed apply can still reopen
through the unchanged original runtime; a committed update never falls back to
that old runtime's launch code.
These targets always retain visible review and the manual-start warning, even
when there is only one ordinary session. Their completed results remain visible.

## Coordination and failure behavior

The pending maintenance gate is separate from session lifetime installation
leases. Acquiring the gate excludes competing maintenance and new coordinated
admissions while allowing already admitted sessions to drain. Normal close
requests target only the captured PID, creation time and executable. A close
timeout never forces termination and never counts a still-running game as
stopped. A new or uninspectable game remains a blocker at the final process and
exclusive-installation checks.

On Windows, a confirmed close writes best-effort JSON lines to
`session-close.log` in the catalog root (normally `%LOCALAPPDATA%\STFC Profiles`).
The installed worker writes the log. A download that has yet to install cannot
change the behavior of that worker. Previewing sessions sends no close requests.

Match the UTC millisecond timestamp and game PID to the attempt. A `request`
counts matching top-level windows, visible windows, owned windows, eligible
windows (visible and unowned), and successfully posted `WM_CLOSE` messages.
The first 16 matching windows have individual flags and any posting error.
Totals, the first posting error and any enumeration error cover the full scan.
A successful post means Windows queued the request. Look for `exited`,
`timeout` or `wait-failed` to see what happened next. A game that had already
exited when checked gets an `already-exited` record.

The log omits window titles, account and profile identifiers, arguments, paths
and recovery data. A new group starts a fresh log when it has reached 1 MiB.
An unavailable or unsafe log is skipped. The coordinator never reads this
diagnostic file to decide which games to close or reopen.

Working directories and their ancestor namespaces remain pinned through the
operation, preserving relative `-ccm` routes. Named launches retain only
`-stfc-profile`, `-ccm` and `-logFile` operands. Ordinary launches also retain the
official launcher's validated `--tracking_payload` and `--xsolla-locale` operands.
Unknown or unobservable launch routes produce
a generic needs-attention row before closure; raw unsupported arguments are
not retained in plans or errors. No preferences, browser data or account identity
are inspected.

Named relaunches use the captured immutable ID and explicit original
installation, not a possibly changed next-launch preference. Ordinary launches
remain ordinary. Their installation admission is confirmed through a private
child event; this does not claim isolated profile readiness. The queue starts
one session at a time. Successful rows are retained on partial failure, and
retrying failed rows refuses to duplicate a prior child that is still live.

After a failed operation, the explicit `Reopen stopped sessions` recovery action
can select stopped targets even if automatic reopening was originally unchecked.
This changes the reopening choice for those captured targets; it never adds saved
profiles or duplicates a session that is already running.

The results window can retain its display after `Release` ends the reservation.
Failed restarts retain the reservation until retry or explicit window closure.
Closing the owner invalidates any continuation; every queued launch checks that
the exclusive maintenance gate and its exact owning process are still live.

## Interrupted session reopening

Before the first close request, the Windows coordinator durably retains the
exact captured group under an opaque recovery ID. The record is authenticated
and encrypted for the current OS user and physical installation. It contains
bounded launch intent and progress, without the reservation token. Separate
operations retain separate records, so a later update cannot overwrite an
older interrupted group. Successful or explicitly dismissed records are retained
as non-actionable evidence.

`InterruptedReopenIntents` lists retained groups, including explicit diagnostics
for damaged records. `ReviewInterruptedReopen(id)` authenticates one group and
observes current sessions. A named profile already running remains running;
ordinary sessions match their supported argument route and working directory.
Only missing members of that captured group are offered. A changed physical
installation or working-directory identity is rejected. Saved profiles that
were not captured are never added.

The host presents this fresh preview and obtains explicit confirmation before
calling `ReserveReopenRecovery`. That call acquires a new reservation with a
new token and rechecks the record and live identities. Changes require another
review. This reservation permits reopening only: `Close`, installation callbacks,
continuation adoption and plan import cannot turn retained intent into authority
to shut down games or replace files. The queue rechecks for existing live
members before launching, preserving progress after partial closure or reopening.

Ordinary replacement children enter a private startup job atomically with process
creation. If the controller dies before admission, Windows closes only that owned,
unadmitted child instead of leaving an invisible suspended process. The job's
termination policy is disabled after the child's installation admission succeeds.
This does not change close-timeout behavior for pre-existing game sessions.

`DiscardInterruptedReopen(id)` is an explicit preserve-first dismissal. It requires
that no maintenance owner is active and retains the original file under a
non-actionable name. Damaged or unauthenticatable data is never treated as a
command, a default profile selection or permission to terminate a process.

The Windows Mod tab can use `InspectWindowsInterruptedReopen` to show how many
games from the latest unfinished restart are already open. The **Reopen games**
action reviews that exact group again, then reopens only the missing games the
player confirms. Older groups and damaged records remain available for inspection
through the Play tab's repair action.

## Producer handoff after an update

Plans use the bounded `stfc-profiles-maintenance/v1` schema. A serialized plan
contains restart intent and progress, not authority to act. A trusted producer
must authenticate the transport and bind it to the exact installation, new
runtime, parent and child processes before using `AdoptContinuation` and
`ImportPlan`. The original coordinator stays alive while the new installed host
restarts sessions. Imported progress cannot change confirmed targets, arguments,
working directories or reopen selection.

The continuation is the only durable progress writer during this handoff. It
retains each snapshot before reporting it. The original confirmed controller
receives those authenticated snapshots through `ImportContinuationResult`, which
validates the same captured targets and updates its display without rewriting
recovery data. A delayed display result cannot rewind or recreate a completed
recovery record. General `ImportPlan` retains its existing persistence behavior.

Continuation authorization is installation-specific and tied to a live
reservation owner. Only explicitly admitted child environments receive it;
ordinary installation admission does not infer authority from an environment
variable. Producer bootstrap code reads that child input explicitly and passes
it to `InstallationLease` and, for named sessions, `SessionLease`.

Confirmation validates the immutable restart intent before publishing admission
or sending a close request. Intent is limited to 1 MiB; bounded progress,
replacement process IDs and per-session diagnostics have a separate 8 MiB
snapshot budget. Producer framing must also allow for JSON escaping that snapshot.

## Windows presentation stability

`WindowsMaintenancePresentation` registers a producer's native view using an
explicit physical installation and bounded kind, such as `repair` or `sessions`.
It observes and retains the directory namespace directly; presentation works
without a Profiles catalog or usable installed DLL. Its volume/file-ID SHA-256
identity uses the same representation as installation admission, but the view
registration grants no installation access or permission to repair anything.
The producer constructs it before window creation, checks `Existing()`, attaches
its own UI-thread window after controls are ready, forwards `HandleMessage`
including `WM_NCDESTROY`, and uses `Present()` for the first display. An optional
refit callback lets the producer retain its layout during an explicit reveal;
the shared adapter also clamps the window to the current monitor's work area.

`ShowExistingWindowsMaintenanceView` is a reveal-only operation for that view
kind and physical installation. `ShowExistingWindowsMaintenance` selects the
shared `sessions` kind. It checks the controller's current Windows
user and process creation identity before sending a bounded presentation request;
the receiving view also checks its own process and captured physical installation.
Callers can bind an exact PID and creation time, supplied together. A stale,
unrelated, inaccessible or unresponsive controller returns false without claiming
installation custody. The protocol cannot confirm, cancel, install or restart.
Older views without this protocol do not acknowledge this operation.

An acknowledged reveal restores a hidden or minimized window and fits an
off-screen window to its nearest current monitor's work area. Windows may still
decline foreground focus; the view flashes its taskbar button. Opening the same
installation/kind again reveals the existing view and reports `Existing()`, with
no producer callbacks. The session view also returns `existing` in its result.
A per-user physical-installation/kind gate prevents another view
from starting while the first endpoint is being created; an unresponsive owner
produces an explicit error rather than a second maintenance operation.

The optional `presented` callback runs once on the UI thread, after visibility
has been observed. It must not throw and reports presentation only. It supplies
no evidence of consent, reservation, installation or successful foreground focus.

The picker and maintenance view share the Mac launcher's pale/navy surfaces,
cyan primary action, system-font hierarchy and 24-pixel logical spacing.
They follow the Windows application theme and retain native accessible controls.
Producer-supplied artwork remains outside the shared component.
Both windows use the same copyable game-folder line in the footer, below the
action buttons, including their compact layouts. Its slot is reserved at creation.

The picker observes session activity automatically while idle. Background reads
preserve the selected profile, typed name, focus and control geometry. Updates
that would rebuild an open profile menu wait until it closes, preserving the
player's browsing selection. Refresh remains available for an explicit reload.

The Windows picker scopes both refresh and idle observation to **Active** or
**Archived**. Only an explicit active refresh may ensure Default. Named folder
access refreshes the advisory label using the selected ID, revision and archive
state, then opens the catalog-returned directory. Default and an empty selection
open the Profiles root. The copyable footer still identifies the game installation.

Archive and restore follow the same ID into the other view. Returning from
Archived remembers the prior active selection when available. Archived profiles
cannot launch. Choosing Archived manually or deleting a profile leaves no
archive selected. Archive and permanent deletion default to Cancel and display
the selected name and immutable ID. Deletion also requires the exact name.
The catalog rechecks the captured revision and session exclusion before a move
or deletion. The picker never moves or deletes files itself.

The preferred client areas are 620 by 566 logical pixels for the picker and
900 by 636 for maintenance. A compact layout fits smaller monitor work areas,
including their taskbar and current DPI. The layout is chosen at creation and
reconsidered only for monitor, DPI or system-setting changes. Content never
chooses a layout. At creation, work areas below 440 by 288 logical client pixels
report an error before any session is closed. Same-DPI monitor moves also refit; unchanged
work-area position notifications do not. A rejected DPI transition leaves the
existing control rectangles and font resources intact. Fonts retain their normal readable sizes;
compact table and diagnostic viewports scroll instead of pushing actions away.
Headers, cards, diagnostics, progress and footer controls keep their
reserved rectangles through loading, empty data, selection, progress, errors,
retry and completion. Alternate action labels never resize a button. Long text
scrolls or truncates inside its existing slot. Table columns never auto-size;
progress updates preserve selection and the top visible row. The table and
diagnostics reserve the same width for scrolling even when their contents are
short. Text controls only show a scrollbar when the wrapped text overflows.
The dropdown paints the selection and chevron together. Keyboard focus
strengthens the outer border without covering the arrow. Text and table
scrollbars use the matching palette while Windows retains their native
scrolling and accessibility behavior; high contrast uses system scrollbar paint.

Only a deliberate monitor/DPI change rescales the logical layout. Status or
content changes never resize or recenter a window. The initial native table
header layout is finalized before inspection starts, including its font metrics.
Readonly diagnostics support keyboard traversal and copying without trapping Tab.

Native fixtures compare outer/client and descendant control rectangles, table
columns and scroll/selection state across the operation's states, including 34
mixed sessions and long Unicode names/errors. They also exercise real keyboard
navigation and primary/cancel activation. These are disposable presentation
fixtures, separate from game-session or signed-update qualification.

## Shared installation panel

`windows_maintenance_panel.h` provides producer-neutral installation controls.
`ShowWindowsMaintenancePanel` opens a standalone repair view. The optional fourth
argument to `ShowWindowsLauncher` embeds the same implementation in a Mod tab.
Omitting it preserves the original picker API, controls and geometry. Opening the
tab performs inspection, without launching a game or installing a package.

The producer supplies UTF-8 installed/details text, opaque choice keys and labels,
notes, action labels, confirmation text, and an optional backup key/confirmation.
Use `summary` for a short next step and `warning` for a condition that needs
attention. The main page falls back to `details` when `summary` is empty.
Each choice can supply an inline `hint`, such as a prerelease warning. Mark local
backups with `published = false` and leave `notes` empty for releases without
published notes. Neither condition disables an otherwise available action.

**Release notes** opens the selected published version's notes when available.
**Installation details** shows the installed state, operation result, summary and
full inspection details, including errors that exceed the inline status area.
Both use the same page in the current window. Focus moves to one scrollable,
selectable read-only text field. **Back to Mod** or Escape restores the selected
version, status and focus on the button that opened the reader. Reading performs
no inspection. While reading, the main controls are hidden, navigation is locked
and Enter can only activate Back. Neither reader is available during an operation.

The SDK never interprets a version, discovers a release, verifies a signature or
trusts these keys as authorization. Its inspect/install/restore callbacks retain
all package and installation policy, including revalidation before applying any
change and the shared session-review/coordinator flow when games must close.
The panel confirms an installation or restoration before invoking its callback.
Refresh and external reveal never imply consent.

One owned worker serializes producer callbacks. Child panels never start a nested
message loop. After an operation, even a failed one, the worker re-inspects
unless cancelled so the panel can offer current recovery actions. A failed
inspection clears stale choices and backup authority. A producer should return
verified local state and backup availability when only online discovery fails.
Cancellation is advisory, and Close retains the parent until the worker reaches a
safe completion. A callback that owns a session-review window must handle its own
safe cancellation and return. The panel cannot destroy that window for it.

While a producer operation or confirmation is pending, the launcher blocks tab
changes, hidden Play/Enter and profile mutation. Existing profile launch admission
and immutable catalog identity checks remain unchanged. The embedded Mod tab uses
the same physical-installation `repair` presentation gate as standalone recovery.
An external reveal selects the existing tab and reveals its parent. This protocol
still grants no authority to install or close sessions.

The embedded page reserves a permanent navigation strip and fits the existing
440 by 288 minimum logical launcher frame with a 440 by 252 content viewport.
Standalone installation controls prefer 886 by 576. Both presentations use the
shared theme, native controls and a copyable footer path. The main page has no
permanent scrolling text areas. Selection, reading, inspection, empty or offline
results, long diagnostics, cancellation and completion leave the frame and
control positions unchanged. Disposable native fixtures check both pages at
100% through 200% scaling and exercise keyboard navigation in both hosts.
Signed package and live game qualification remain separate.

## Current validation boundary

The Windows implementation has disposable native fixtures covering twelve
synthetic named sessions plus one ordinary launch, custom ordinary configuration
and working directory preservation, contention, immutable plans, graceful close,
stopped callbacks, continuation, ordinary startup admission and duplicate retry
prevention. These tests do not use or copy real account preferences. Live product
smoke and signed update qualification remain separate evidence. macOS explicitly
refuses this operation until its native process and lifecycle adapter is
implemented and qualified.

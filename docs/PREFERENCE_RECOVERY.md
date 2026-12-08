# Isolated preference backup recovery

An established profile never silently starts over when its preferences cannot
be decrypted or decoded. A healthy encrypted `player_prefs.bin.bak` can be
restored explicitly under the original immutable profile ID.

The host acquires `ProfileRepairLease(root, id)` before calling
`ProfilePrefsStore::InspectRecovery` or `RestoreBackup`. This lease excludes
game writers and catalog moves without publishing a new game session. Repair
does not require a launch-ready game installation. The lease must remain alive
until the recovery call completes.

Inspection authenticates and decodes the primary and backup independently. It
reports their presence, validity, diagnostic failures and whether they contain
the same preferences. Inspection neither opens the runtime store nor cleans up
files. The host shows these results and obtains explicit confirmation before
restoring a different version or replacing a damaged primary.

Restoration authenticates the backup and its embedded profile identity before
creating any output. A backup belonging to another profile is rejected, even
when its bytes can be decrypted by the same OS user. A healthy primary already
matching the backup is a no-op error.

The repair creates a fresh `player_prefs.recovery.*` directory inside the same
profile. It retains the original encrypted backup as `backup.bin` and the
original primary, when present, as `primary.bin`. A durably staged encrypted
copy of the backup atomically replaces the primary. The source `.bak` remains
available until the normal store next opens; the separate evidence directory
survives that normal cleanup. No recovery operation selects a different ID,
deletes the damaged primary or initializes empty preferences.

If staging or replacement fails, the original files and any created recovery
evidence remain in place. Resolve the reported filesystem problem and retry
under fresh repair exclusion. For example, a file opened without replacement
sharing can prevent repair on Windows. A process death before publication
leaves the original primary; a process death after publication leaves the
restored primary and retained evidence. Recovery directories contain account
state and must be handled like the profile's other protected files.

The platform's original encryption key is still required. A backup cannot
recover preferences if the corresponding DPAPI or Keychain key is unavailable.
Successful Windows tests do not establish macOS runtime qualification.

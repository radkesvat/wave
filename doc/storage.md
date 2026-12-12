# JSON storage and recovery

Wave keeps panel settings, account data and WaterWall configurations in JSON.
The panel needs no database service. Keep the installation directory private.
Primary files, recovery copies and damaged files can contain account passwords,
administrator credential hashes, session data and signing keys.

| Primary file | Recovery file | Contents after a successful save |
| --- | --- | --- |
| `wave-db.json` | `wave-db.json.backup` | Latest committed panel settings and workspace registry |
| `configs/<storage-id>/config.json` | `.wave-config.json.backup` in the same folder | Latest committed configuration, including Wave metadata |
| A managed AuthenticationServer database | The database path followed by `.backup` | Previous committed database, following WaterWall's recovery convention |

## Saving settings and configurations

Wave prepares a private copy of the proposed JSON beside the primary. It
writes and syncs that copy under the recovery filename with a `.pending`
suffix before replacing the primary. After the primary commits, Wave
promotes the pending copy to the recovery filename. The manager's
**Edit settings** command takes the same writer lock and follows this
sequence. If the copy cannot be staged, the save fails before replacing
the primary.

The current panel settings must survive recovery. Reverting one revision
could re-enable a revoked session or restore a deleted configuration's
registry entry. A leftover `.pending` file signals an interrupted update.
With a valid primary, startup rebuilds the mirror from that primary. If
the primary is damaged or missing, Wave cannot safely choose between the
other two files. It leaves them in place for inspection.

## Saving AuthenticationServer accounts

Wave stages both the edited JSON and an exact copy of the previous committed
file. It syncs the copies, rechecks the signed-in session, database mapping,
core run and on-disk files, and publishes the backup before replacing the
primary. Staging is per file. Account edits to one file wait for each
other without holding the workspace lock during the JSON work.

An account deletion or password change can leave its previous value in
the private `.backup` until the next successful save. Workspace ZIPs can
contain both files. Keep them private.

## At startup

- A valid primary takes precedence. Wave initializes or refreshes the
  private panel and configuration copies from the saved bytes. Check
  commands such as `--check-settings` leave the files untouched.
- If the panel database or a registered configuration is missing or
  contains malformed JSON, Wave checks its recovery copy. Before replacing
  a damaged file it writes the original bytes to a new private sibling
  named `<primary>.corrupt-<id>`. It logs the archive and the recovery.
  Recovery never uses those archives as input or prunes them.
- A permission failure, unsafe path, oversized configuration, unsupported
  WaterWall syntax, or a well-formed panel object with invalid settings
  requires operator attention. Wave also leaves files with duplicate keys,
  escaped NUL characters, nesting beyond 64 levels or numbers outside
  the parser's supported range in place. Raw zero bytes indicate corruption.
  An invalid panel database prevents startup. A broken configuration
  leaves the rest of the panel accessible.
- Review recovered configurations and accounts before starting WaterWall.
  An automatic launch that needs a recovered configuration stays stopped.
  An AuthenticationServer recovery can lose recent changes, including
  account removals. Wave checks the databases referenced by registered
  configurations, including those too large for the graph editor. It
  clears a pending automatic launch before restoring an older account file
  used by that launch. Check account access and traffic counters, then
  start WaterWall manually to establish a new healthy launch.

Keep a separate [workspace backup](building.md#workspace-backup-and-restore)
for historical recovery and moving between servers. Restoring a workspace
regenerates its configuration mirrors locally in the same transaction. The
download excludes panel recovery copies, configuration mirrors, corrupt
archives and draft files. Drafts and in-progress restore or restart journals
keep their existing atomic writes and explicit recovery flows.

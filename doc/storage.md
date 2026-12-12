# JSON storage and recovery

Wave keeps panel settings, account data and WaterWall configurations in JSON.
The panel needs no database service. Keep the installation directory private.
Primary files, recovery copies and damaged files can contain account passwords,
administrator credential hashes, session data and signing keys.

| Primary file | Recovery file | Contents after a successful save |
| --- | --- | --- |
| `wave-db.json` | `wave-db.json.backup` | Latest committed panel settings and workspace registry |
| `configs/<storage-id>/config.json` | `.wave-config.json.backup` in the same folder | Latest committed configuration, including Wave metadata |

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
- Review recovered configurations before starting WaterWall.
  An automatic launch that needs a recovered configuration stays stopped.

Keep a separate [workspace backup](building.md#workspace-backup-and-restore)
for historical recovery and moving between servers. Restoring a workspace
regenerates its configuration mirrors locally in the same transaction. The
download excludes panel recovery copies, configuration mirrors, corrupt
archives and draft files. Drafts and in-progress restore or restart journals
keep their existing atomic writes and explicit recovery flows.

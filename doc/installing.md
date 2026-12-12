# Install and manage a Wave release

Wave publishes one ZIP for Linux `x86_64` and one for Linux `aarch64`. Each
contains the native backend, the WebAssembly site, the instance manager, and
license notices. The release workflow builds and tests both packages on
Ubuntu 22.04. Use that runtime baseline or a compatible system with glibc
2.35 or newer, systemd, OpenSSL 3, and a compatible libstdc++.
For older packages, see the installation guide at their release tag.
The installer uses Bash, `curl`, Python 3.9 or later, and `flock`. Run it as
root or as a regular user with `sudo` access. The installer registers Wave
as a root systemd service. If `unzip` is missing, the installer installs it
with the system's APT, DNF, YUM, Zypper, or Pacman package manager so Wave
can download and unpack WaterWall. On other systems, install it manually.
[Installation command](../README.md#install)

## Install an instance

1. Enter an exact release tag or press Enter for the latest stable package.
   If only a beta is available, the installer offers it for confirmation.
2. Choose the instance directory. The default is the first available name
   among `/opt/wave`, `/opt/wave2`, `/opt/wave3`, and so on. A custom absolute
   path must have an existing parent on persistent storage outside other Wave
   installations. Choose a root-owned directory tree, such as `/opt`, that
   only root can write. The installer reserves `/var/lib/wave/metrics/` and
   `/run/wave/` for the shared recorder, so paths that overlap these
   directories are unavailable for new installations. The installer uses
   `sudo` when run as a regular user.
3. Choose a port. The installer suggests the first available port
   starting at `2045`. Each running instance needs its own port.
4. Start Wave when prompted, then open the complete setup URL from your browser.
   Wave listens on `0.0.0.0` by default. Use the server’s
   reachable IPv4 address in the URL and keep the `#setup=…` key private.
   Choose the panel base path and create the administrator in the same tab.
   [Administrator setup](authentication.md#set-up-the-administrator)

The first setup connection uses HTTP. Use a trusted network for setup and
configure HTTPS for continued remote access.
[HTTPS configuration](authentication.md#configure-tls)

If you need the setup link again, the private `wave-db.json` holds the
`setup_token` until the administrator is created. Open
`http://SERVER_IP:PORT/#setup=TOKEN` with that value.

Each instance owns its own `wave-db.json`, `configs/`, `waterwall_bin/`, and
WaterWall logs beside `wave-backend`. Panel logs go to the systemd journal.
Wave starts WaterWall as root. Use **Start core** in Panel Controls with an
enabled config to launch WaterWall, including listeners on privileged ports
such as 900.

The manager command goes in `/usr/local/bin` by default. Set `XDG_BIN_HOME`
to use another root-controlled directory. The installer prints the full
command path if that directory is outside your `PATH`. Systemd starts each
enabled instance after a reboot. `--no-start` defers the initial start.
New installations enable **Resume WaterWall when Wave starts**. When you leave
WaterWall running, Wave attempts to start the last launched configuration
when Wave starts or restarts, including after a host reboot. Manage the preference
and see the latest startup result under **Settings → Panel → WaterWall startup**.
Use **Stop core** before planned maintenance if WaterWall should stay stopped afterward.
[WaterWall lifecycle and startup resume](building.md#panel-controls-and-versioning)

Installed Wave instances on the host share the Server Status history in
`/var/lib/wave/metrics/`. One backend holds the recorder lock in
`/run/wave/metrics.lock` and samples every 500 ms. A backend checks the lock
at startup, including after an update, and retries every five minutes while
another backend owns it. Wave writes [binary samples and minute summaries](host-metrics.md)
to files named by UTC date and still reads older NDJSON archives.
The panel serves the last 30 days, and the recorder
removes daily files once they are entirely outside that range. Stopping or
uninstalling an instance leaves the shared history in place. If no backend
is recording, the charts show the gap when collection resumes.
[Server Status graphs](building.md#server-status-history)

If an older installation contains either shared directory, Wave keeps Live
readings available and pauses history recording. The manager refuses to
update, revert, or uninstall that instance while shared metrics files are
inside it. To move the installation, export a workspace backup and stop all
Wave backends. Move all dated history files (`.v1.bin`, `.v1.minutes.bin`,
`.ndjson` and `.minutes.ndjson`) to a
private root-owned directory outside the installation. Move `metrics.lock`,
`latest.json`, and `.latest.tmp` aside if they exist inside the installation.
Wave recreates these runtime files. After uninstalling the old instance,
put the dated files back under `/var/lib/wave/metrics/`, install in a
directory such as `/opt/wave`, and restore the workspace before starting
WaterWall.

The installer also accepts flags for automated or offline use. Download the
release's `install.sh`, `SHA256SUMS`, and the ZIP for your architecture to the
same directory. Use the installer attached to the release you want. Replace
`TAG` with that release's tag. The installer verifies the ZIP before extracting
it. For a completely offline installation, install `unzip` beforehand so the
installer does not need to access package repositories. You can also provision
WaterWall offline.
[WaterWall versions and offline provisioning](building.md#panel-controls-and-versioning)

```bash
bash install.sh --yes --version TAG --from-dir "$PWD" \
  --path /opt/wave-test --port 2045 --no-start
```

## Manage an instance

Run `wave` as root for an interactive menu, or give it a command. From a
regular account, use `sudo wave`. Use the name of the instance directory for
other installs, such as `wave2 status`.

| Command | What it does |
| --- | --- |
| `wave status` | Shows whether the instance is running, its active panel URL, and whether systemd starts it at boot. |
| `wave start` | Starts the systemd service and waits for the panel listener. |
| `wave stop` | Stops the instance until you start it again or reboot. Wave gives a running WaterWall process time to shut down and save before exiting. |
| `wave restart` | Stops the instance and starts it with its saved listener settings. Start WaterWall again from Panel Controls when needed. |
| `wave settings` | Shows saved settings including the listener address, port, TLS, base path, administrator username, and selected WaterWall release. |
| `wave edit-settings` | Opens `wave-db.json` in GNU nano and offers to restart the panel after saving changes. |
| `wave logs panel` | Shows recent panel events and startup output from the systemd journal. Add `--follow` to watch the log. |
| `wave logs core` | Shows the configured WaterWall log files. |
| `wave update` | Verifies and installs a newer release, then starts the panel. |
| `wave revert` | Restores the saved pre-update installation and starts the panel. |
| `wave uninstall` | Offers time to back up the workspace, then stops and removes the confirmed instance, its systemd service, and its command link. |

Use **Settings → Panel → Panel port** to change the listener port. Enter a
port from 1 to 65535 and select **Save port**, then **Change port** to confirm.
Wave reserves the new port before saving and opens the current tab on the new
address. WaterWall keeps running during the listener switch. Check **Logs**
if Wave cannot bind to the requested port.

Use the browser panel to edit the base path, TLS, and administrator.
Choose **Edit settings** to edit a private copy of `wave-db.json` in GNU nano.
Before saving, Wave checks the panel settings, administrator and session records,
enabled TLS files, WaterWall version format, and config registry. The check runs
without binding a port or loading the release cache and config files.
If the database changed during editing, reopen the editor to work from the
latest settings. If you decline the restart,
the saved listener changes take effect the next time Wave starts. Compare
`wave settings` with the active URL from `wave status`.

Before uninstalling, open **Panel Controls → Backup** and save
the workspace ZIP outside the instance directory. Copy any separately supplied
TLS certificates or config dependencies you want to keep.
[Workspace backup and restore](building.md#workspace-backup-and-restore)

## Update or revert Wave

Make your own workspace backup before updating. Copy any TLS files and
other resources you supply outside the instance separately. Run
`wave update` for the latest stable release, with a beta fallback when
there is no stable package. Use `wave update --version TAG` to choose a
specific newer release.
For offline updates, keep the matching ZIP and `SHA256SUMS` in the same
directory and pass `--version TAG --from-dir DIR`. The manager verifies the
package before asking you to confirm that you have a backup.

Wave stops the panel, saves the instance and its systemd files and command
link in a private recovery ZIP, and replaces the old release files. The
update carries over saved settings, configs, and the panel address. If the
new panel fails to start, the manager restores the previous release.

### Ordered upgrades

The target release runs each outstanding step in release order, including
when you skip versions. A beta and stable release of the same version share
the same storage format. The updater runs the target's packaged helper
against the stopped candidate before exchanging directories. On older
installations the new service launcher finishes any steps the installed
updater did not know about, before starting the backend.

| First release | Upgrade step | Completion marker under `.wave-run/` |
| --- | --- | --- |
| 0.0.24 | Move registered configuration directories and rewrite paths | `config-storage-v1` |
| 0.0.26 | Seed private JSON recovery copies from the resulting files | `json-recovery-v1` |

An upgrade from 0.0.25 runs the second step. An upgrade from 0.0.23 or
earlier runs both steps. Each step records completion only after success.
Retrying checks those records and resumes unfinished work. A completed
installation no longer needs the temporary recovery ZIP to start.

The second step copies the exact bytes of `wave-db.json` and each registered
`config.json` into private recovery files. It leaves WaterWall's own
databases and backups in place. A conflicting file at a new recovery path
stops the update. Preserve it and resolve the conflict before retrying.
See [JSON storage and recovery](storage.md) for the filenames and how to
review recovered accounts. Existing [metrics history](host-metrics.md)
remains readable and expires normally. New samples use the embedded binary
format. Older releases cannot display those new samples after a revert.

For future releases, append each format change to `MIGRATIONS` in
[`scripts/update_archive.py`](../scripts/update_archive.py). Keep the
`migrate-config-storage` command for older managers. Add direct, skipped
and interrupted upgrade cases and run `python3 -B release/test-config-storage-migration.py`.

### Configuration storage migration (0.0.23 and older)

When updating from Wave 0.0.23 or earlier (including beta releases) to a
release newer than 0.0.23, Wave automatically migrates registered config
folders to immutable random identifiers (`configs/cfg-<32 hex digits>/`).
There is no additional confirmation. The migration runs after the ordinary
update confirmation and recovery ZIP creation, while WaterWall and Wave are
stopped. For an older installed updater, the new service launcher performs
the same migration before starting the backend.

The migration preserves config names and metadata, IDs, enabled flags, saved
drafts, account databases, auxiliary files and permissions. It rewrites known
path-valued JSON references to moved directories, updates matching saved draft
and resume revisions, and leaves unregistered folders alone. It refuses to
guess how to migrate malformed JSON or unresolved draft/restore recovery.
Paths referenced by external scripts and previously issued signed User Stats
links may need to be updated or regenerated.

Any migration error fails the update. Read the migration error and
`wave logs panel`, resolve the reported problem manually, and retry the update.
The old release and its original files are restored automatically when the
update rolls back. The recovery ZIP remains available; use `wave revert` when
its selected recovery ZIP is the intended pre-update snapshot. Do not revert
an unrelated earlier update. Keep the printed recovery ZIP if manual recovery
is needed.

Open the panel and check the update. To return to the previous release, run
`wave revert` and confirm. This restores the pre-update snapshot, including
settings and configs, so save any changes you made while testing first.
The recovery ZIP contains private data. Wave prints its path under
`/var/tmp`. Copy it to a private location if you need to retain it beyond
the system's temporary file cleanup.

The Wave v0.0.5-beta updater requires `wave-root-core-service`. Wave v0.0.6-beta
launches WaterWall directly as root, so its ZIP omits that helper. The old
updater reports `Wave release ZIP is missing the update payload.` during
verification, before stopping the installed panel.

To move from Wave v0.0.5-beta or earlier, export a workspace backup, uninstall
using the existing manager, and install the new release. Restore the workspace
in Panel Controls before starting WaterWall.
If a separate WaterWall service uses the same listener, stop it before
starting WaterWall from Wave.
[Workspace backup and restore](building.md#workspace-backup-and-restore)

## Package a release

Set the Wave version and channel in `CMakeLists.txt` and use the matching tag.
The **Wave release packages** GitHub Actions workflow
builds the web site once. On the native Ubuntu 24.04 runners, it builds each
backend in an Ubuntu 22.04 container with CMake 4.5.1 and checks the package
in a separate Ubuntu 22.04 container running systemd with the distro libraries.
The smoke tests check the packaged musl notice, installation under
inherited directory permissions, boot enablement, the setup key, and the
served WebAssembly. They also check installation from a root or regular-user
session, update and revert, graceful WaterWall shutdown, and binding a low
TCP port when Wave launches WaterWall as root.

A manual workflow run produces a downloadable `release-bundle` artifact. A
version-tag push also stages a draft GitHub Release after both smoke tests
pass. Review the draft and publish it to make the ZIPs, `SHA256SUMS`, and
`install.sh` available. Beta tags are staged as prereleases.

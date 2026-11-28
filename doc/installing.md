# Install and manage a Wave release

Wave publishes one ZIP for Linux `x86_64` and one for Linux `aarch64`. Each
contains the native backend, the WebAssembly site, the instance manager, and
license notices. The release workflow builds and tests both packages on
Ubuntu 24.04. Use that runtime baseline or a compatible glibc-based system
with systemd, OpenSSL 3, and libstdc++. The installer uses Bash, `curl`,
Python 3.9 or later, and `flock`. Run it as root or as a regular user with
`sudo` access. Root installations require Wave v0.0.2-beta or later and use
`useradd`, `userdel`, `nologin`, and `setpriv`.
[Installation command](../README.md#install)

## Install an instance

1. Enter an exact tag, such as `v0.0.4-beta`, or press Enter for the latest
   stable package. If only a beta is available, the interactive installer
   offers it for confirmation.
2. Choose the instance directory. The default is the first available name
   among `/opt/wave`, `/opt/wave2`, `/opt/wave3`, and so on. A custom absolute
   path must have an existing parent on persistent storage outside other Wave
   installations. When run as a regular user, the installer uses `sudo` to
   register the service and to create the instance when the parent directory
   requires it. For root installations, use root-owned parent directories the
   service account can traverse, such as `/opt`.
3. Choose a port. The installer suggests the first available port
   starting at `2045`. Each running instance needs its own port.
4. Start Wave when prompted, then open the complete setup URL from your browser.
   Wave v0.0.4-beta and later listen on `0.0.0.0` by default. Use the server’s
   reachable IPv4 address in the URL and keep the `#setup=…` key private.
   Choose the panel base path and create the administrator in the same tab.
   Earlier packages use the printed loopback or SSH forwarding instructions.
   [Administrator setup](authentication.md#set-up-the-administrator)

The first setup connection uses HTTP. Use a trusted network for setup and
configure HTTPS for continued remote access.
[HTTPS configuration](authentication.md#configure-tls)

If you need the setup link again, the private `wave-db.json` holds the
`setup_token` until the administrator is created. Open
`http://SERVER_IP:PORT/#setup=TOKEN` with that value.

Each instance owns its own `wave-db.json`, `configs/`, `waterwall_bin/`, and
WaterWall logs beside `wave-backend`. Panel logs go to the systemd journal.
Regular-user installations run Wave as that user and put the command link in
`~/.local/bin` by default. Root installations create a dedicated unprivileged
system account for each instance and place the backend and its writable files
in `.wave-data/` under the instance directory. The command link goes in
`/usr/local/bin` by default and is managed from the root account.

Set `XDG_BIN_HOME` to override the command directory. For root installations,
it must be in a root-owned directory tree. The installer prints the full command
path if that directory is outside your `PATH`. Systemd starts each enabled
instance after a reboot. `--no-start` defers the initial start.

The installer also accepts flags for automated or offline use. Download the
release's `install.sh`, `SHA256SUMS`, and the ZIP for your architecture to the
same directory. The installer verifies the ZIP before extracting it. Wave
uses `unzip` for automatic WaterWall downloads. You can also provision
WaterWall offline.
[WaterWall versions and offline provisioning](building.md#panel-controls-and-versioning)

```bash
bash install.sh --yes --version v0.0.4-beta --from-dir "$PWD" \
  --path /opt/wave-test --port 2045 --no-start
```

## Manage an instance

Run `wave` for an interactive menu, or give it a command. Use the name of the
instance directory for other installs, such as `wave2 status`.

| Command | What it does |
| --- | --- |
| `wave status` | Shows whether the instance is running, its active panel URL, and whether systemd starts it at boot. |
| `wave start` | Starts the systemd service and waits for the panel listener. |
| `wave stop` | Stops the instance until you start it again or reboot. Wave gives a running WaterWall process time to shut down and save before exiting. |
| `wave restart` | Stops the instance and starts it with its saved listener settings. Start WaterWall again from Panel Controls when needed. |
| `wave settings` | Shows saved settings including the listener address, port, TLS, base path, administrator username, and selected WaterWall release. |
| `wave logs panel` | Shows recent panel events and startup output from the systemd journal. Add `--follow` to watch the log. |
| `wave logs core` | Shows the configured log files for a Wave-launched core. An attached root service logs to its systemd journal. |
| `wave root-core attach UNIT` | Connects a root-installed Wave instance to a root-owned WaterWall service. Start or restart Wave to apply. |
| `wave root-core detach` | Removes access to the root-owned WaterWall service. Restart Wave to apply. |
| `wave update` | Verifies and installs a newer release, then starts the panel. |
| `wave revert` | Restores the saved pre-update installation and starts the panel. |
| `wave uninstall` | Offers time to back up the workspace, then stops and removes the confirmed instance, its systemd service, and its command link. |

When run as a regular user, the manager uses `sudo` for systemd lifecycle
actions and panel journal access. For a root installation, run the manager as
root. Uninstalling removes the instance's service account.

Use the panel to edit the base path, TLS, and administrator. If saved listener
settings need a restart, compare `wave settings` with the active URL from
`wave status`. Before uninstalling, open **Panel Controls → Backup** and save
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

For a regular-user installation, the updater checks that the account can
preserve the ownership of the instance files before proceeding.

Wave stops the panel, saves the instance and its systemd files and command
link in a private recovery ZIP, and replaces the old release files. The
update carries over saved settings and configs and uses the same service
account, panel address, and root WaterWall attachment. If the new panel
fails to start, the manager restores the previous release. Back up separately
the executable and files deployed to a root-managed WaterWall service.

Open the panel and check the update. To return to the previous release, run
`wave revert` and confirm. This restores the pre-update snapshot, including
settings and configs, so save any changes you made while testing first.
The recovery ZIP contains private data. Wave prints its path under
`/var/tmp`. Copy it to a private location if you need to retain it beyond
the system's temporary file cleanup.

These commands are available on installations that ship an update-capable
Wave manager.

## Run WaterWall as root

Install Wave as root with `--no-start` to attach a WaterWall systemd service
before the panel starts. A root-managed WaterWall can use privileged TCP
ports such as 900.

As server root, put a verified WaterWall executable and your reviewed
`core.json`, node configs, and their dependencies in a root-controlled
directory such as `/etc/waterwall`. List the node config files in
`core.json` under `configs`. Keep the executable, configuration, log
directory and referenced resources outside directories writable by Wave
or by other unprivileged accounts.
[WaterWall core settings](https://github.com/radkesvat/WaterWall/blob/v1.6.0/core/readme.md)

For example, create `/etc/systemd/system/waterwall.service` with the following
unit. You can give each instance its own unit name such as
`waterwall-edge.service`.

```ini
[Unit]
Description=WaterWall
After=network.target

[Service]
User=root
WorkingDirectory=/etc/waterwall
ExecStart=/etc/waterwall/Waterwall --config:/etc/waterwall/core.json
UMask=0077
Restart=on-failure
SuccessExitStatus=143

[Install]
WantedBy=multi-user.target
```

```bash
systemctl daemon-reload
wave root-core attach waterwall.service
wave start
```

Use **Start core**, **Stop core**, and **Restart core** in Panel Controls.
Systemd starts the WaterWall instance at boot if you enable its service with
`systemctl enable waterwall.service`. The server root account deploys changes
to the executable and configurations. Configs, user edits, and backups in Wave
refer to its draft workspace. Review and deploy any changes to the service
files as root. Use `journalctl -u waterwall.service` for the root service logs.

The attachment limits service control to the dedicated Wave instance account.
Stopping, restarting, or uninstalling Wave leaves the attached WaterWall
service running. To remove the attachment, run `wave root-core detach` and
`wave restart`. Wave uses its regular service account for WaterWall when
there is no attachment.

## Package a release

Set the Wave version and channel in `CMakeLists.txt` and use the matching tag,
such as `v0.0.4-beta`. The **Wave release packages** GitHub Actions workflow
builds the web site once and uses native x86-64 and ARM64 runners for the two
backends. The smoke tests check the packaged musl notice, installation under
inherited directory permissions, boot enablement, the setup key, and the
served WebAssembly. They also check root and regular-user management, update
and revert, graceful WaterWall shutdown, and control of an attached UID 0
service on a low TCP port.

A manual workflow run produces a downloadable `release-bundle` artifact. A
version-tag push also stages a draft GitHub Release after both smoke tests
pass. Review the draft and publish it to make the ZIPs, `SHA256SUMS`, and
`install.sh` available. Beta tags are staged as prereleases.

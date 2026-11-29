# Wave

Wave is a web panel for managing [WaterWall](https://github.com/radkesvat/WaterWall) on Linux. You can connect nodes to build a configuration, manage users, and watch WaterWall’s logs as it runs.

Want to see what it looks like first? [Jump to the screenshots](#screenshots).

## Install

Wave is still in beta, so it helps to be comfortable with Linux and networking. Both Wave and WaterWall run as root.

to install run this as root or from an account with `sudo` access.

```bash
(
  installer=$(mktemp) &&
  trap 'rm -f -- "$installer"' EXIT &&
  curl -q --proto '=https' --proto-redir '=https' -fsSL \
    https://raw.githubusercontent.com/radkesvat/wave/main/scripts/install.sh \
    -o "$installer" &&
  bash "$installer"
)
```

The installer asks which version to install, where to put it, and which port to use. 

Start Wave when prompted, then open the **full setup URL** it prints. The link contains a private setup key. Use it 
on a trusted network to choose your panel’s URL path and create your administrator account.

The panel supports both Http or enabling Tls to use Https. using Https is recommended for most usecases but there is no force. enable tls in the pnael under **Settings → Panel → TLS**  more info: [HTTPS setup](doc/authentication.md#configure-tls)

- [Installation and management](doc/installing.md)
- [Build from source](doc/building.md)

### Updating Wave

To update Wave to the latest version, run the following command:

```bash
sudo wave update
```

This command automatically creates a backup before updating. However, it is strongly recommended to get your own backup as an additional precaution.

> **Note:** If anything goes wrong during the update, you can easily revert the update using the `sudo wave revert` command.

This is the recommended method for updating Wave. Alternatively, you can uninstall Wave, install the newer version, and restore your backup, but this involves unnecessary extra steps.

The Waterwall core version is managed directly through the panel's UI. Waterwall versions and updates are independent of Wave versions and updates, meaning you can select a newer version of Waterwall regardless of your installed Wave version.

Keeping Wave up to date is highly recommended, as the panel is under active development and frequently receives new features, improvements, and bug fixes.



## Useful stuff to know

- **Managing Wave.** Type `sudo wave` in your terminal to open the management menu, or just `wave` if you’re already root. You can also go straight to a command. For example, `sudo wave status` shows whether the panel is running and the URL to open.

- **Where things live.** By default, the first instance keeps its settings, configs, and WaterWall files in `/opt/wave`. The installer also creates a systemd service and a `wave` command. When you’re ready to remove that instance, `sudo wave uninstall` takes care of all three.

- **Running a second panel.** Run the same installer again. If `/opt/wave` is taken, it suggests `/opt/wave2` and a free port. Accept those defaults and `sudo wave2` opens the menu for the second panel. The same idea works for `wave3`, `wave4`, and so on.

- **Before an update or uninstall.** Stop WaterWall in **Panel Controls**, then choose **Backup** and save the ZIP somewhere private outside the install directory. Keep a separate copy of any TLS certificates and keys. For most upgrades, run `sudo wave update`. If you’re upgrading from v0.0.5-beta or earlier, follow the [reinstall instructions](doc/installing.md#update-or-revert-wave), then use **Restore** to bring your workspace back. [Backup and restore](doc/building.md#workspace-backup-and-restore)

## Contributing

I built Wave because it’s the panel I wanted for WaterWall. I work on it in my spare time, and I’d like it to grow in small steps. If you send a pull request, please keep it focused on one problem, explain what the change solves, and use the simplest implementation that does the job. That makes it easier for me to review and maintain.

If you enjoy using Wave and want to support the time I spend on it, you can also [donate to the project](https://radkesvat-support.vercel.app/).

## Screenshots

**VLESS configuration**

![VLESS server node graph with live WaterWall logs](doc/screenshots/vless-configuration.png)

**User management**

![AuthenticationServer user roster with account controls and traffic usage](doc/screenshots/authentication-users.png)

**Configuration graph**

![Zoomed-out view of a WaterWall configuration with multiple branches](doc/screenshots/configuration-graph.png)

**Saved configuration JSON**

![Saved WaterWall configuration open in the JSON viewer](doc/screenshots/saved-configuration-json.png)

**Browser console**

![GNU nano running in Wave's browser console](doc/screenshots/browser-console.png)

**Sign-in**

![Wave sign-in form](doc/screenshots/sign-in.png)

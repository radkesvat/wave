# Wave

Wave is a web panel for configuring and managing WaterWall on Linux.

## Install

Run this in a terminal as root or as a regular user with sudo access. Wave publishes packages for Linux x86-64 and ARM64.

```bash
( installer=$(mktemp) && trap 'rm -f -- "$installer"' EXIT && curl -q --proto '=https' --proto-redir '=https' -fsSL https://raw.githubusercontent.com/radkesvat/wave/main/scripts/install.sh -o "$installer" && bash "$installer" )
```

The installer asks for a version, directory, and port. Open the printed setup
URL to create your administrator. Select **Start core** in Panel Controls to
launch WaterWall as root, including when its configuration uses a privileged
port such as 900. Systemd starts the Wave panel after a reboot.

- [Installation and management](doc/installing.md)
- [Build from source](doc/building.md)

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

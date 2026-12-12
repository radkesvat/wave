#!/usr/bin/env bash
set -euo pipefail

if (( $# != 2 )); then
    printf 'Run with systemd as root or a user with non-interactive sudo: smoke.sh RELEASE_ASSETS TAG\n' >&2
    exit 1
fi

fail() {
    printf 'Wave release smoke test: %s\n' "$*" >&2
    exit 1
}

assets=$(realpath -e -- "$1")
tag=$2
systemctl show --property=Version >/dev/null || fail 'A running systemd system manager is required.'
admin=()
if (( EUID != 0 )); then
    admin=(sudo -n --)
    "${admin[@]}" true || fail 'Authenticate sudo before running this smoke test.'
fi
work_dir=$(mktemp -d)
work_dir=$(realpath -e -- "$work_dir")
# A hosted runner can have a user-owned /opt. Use a trusted system directory.
install_base=$("${admin[@]}" mktemp -d -- /var/lib/.wave-release-smoke.XXXXXXXX)
install_parent="$install_base/instances with % and \$"
export XDG_BIN_HOME="$install_base/bin"
first_name=wave-smoke-${install_base##*.}
second_name=$first_name-2
first_install="$install_parent/$first_name"
second_install="$install_parent/$second_name"
first_unit="wave-instance-$(systemd-escape --path -- "$first_install").service"
second_unit="wave-instance-$(systemd-escape --path -- "$second_install").service"
system_units=/etc/systemd/system

manage() {
    local name=$1
    shift
    "${admin[@]}" "$XDG_BIN_HOME/$name" "$@"
}

cleanup() {
    local result=$?
    local name unit
    for name in "$first_name" "$second_name"; do
        if [[ -L $XDG_BIN_HOME/$name ]]; then
            if (( result != 0 )); then
                manage "$name" logs panel >&2 || true
            fi
            printf '%s\n' "$name" | manage "$name" uninstall || result=1
        fi
    done
    for unit in "$first_unit" "$second_unit"; do
        if [[ -e $system_units/$unit ]]; then
            "${admin[@]}" systemctl disable --now "$unit" || result=1
            "${admin[@]}" rm -f -- "$system_units/$unit" || result=1
            "${admin[@]}" systemctl daemon-reload || result=1
        fi
    done
    "${admin[@]}" rm -rf --one-file-system -- "$install_base" || result=1
    rm -rf --one-file-system -- "$work_dir" || result=1
    exit "$result"
}
trap cleanup EXIT

"${admin[@]}" chmod 0755 -- "$install_base"
"${admin[@]}" install -d -m 0755 -- "$XDG_BIN_HOME" "$install_parent"
"${admin[@]}" chmod g+s -- "$install_parent"
"${admin[@]}" setfacl -m d:g::rx -- "$install_parent"
if (( EUID == 0 )); then
    cat > "$work_dir/sudo" <<'BASH'
#!/usr/bin/env bash
printf 'A root invocation tried to use sudo.\n' >&2
exit 1
BASH
    chmod 0700 -- "$work_dir/sudo"
    export PATH="$work_dir:$PATH"
fi

read -r first_port second_port < <(python3 <<'PY'
from socket import socket

with socket() as first, socket() as second:
    for listener in (first, second):
        listener.bind(("0.0.0.0", 0))
    print(first.getsockname()[1], second.getsockname()[1])
PY
)

curl_local() {
    curl -q --fail --silent --show-error --noproxy '*' --max-time 8 "$@"
}

check_setup() {
    local instance=$1 port=$2
    local url="http://127.0.0.2:$port"
    curl_local --location "$url/" --output "$work_dir/setup.html"
    "${admin[@]}" cmp -- "$instance/site/index.html" "$work_dir/setup.html"
    curl_local "$url/_wave-setup/index.wasm" --output "$work_dir/setup.wasm"
    "${admin[@]}" cmp -- "$instance/site/index.wasm" "$work_dir/setup.wasm"
}

install_wave() {
    local input=$1 instance=$2 port=$3 output
    shift 3
    output=$(SSH_CONNECTION='198.51.100.10 12345 192.0.2.10 22' \
        bash "$assets/install.sh" --from-dir "$input" --version "$tag" --yes \
        --path "$install_parent/$instance" --port "$port" "$@") || return
    "${admin[@]}" python3 -c '
import json
import re
import sys

with open(sys.argv[1], encoding="utf-8") as settings:
    database = json.load(settings)
port = int(sys.argv[2])
token = database.get("setup_token")
if database.get("listen") != {"host": "0.0.0.0", "port": port}:
    raise SystemExit("Expected a wildcard setup listener.")
if not isinstance(token, str) or not re.fullmatch(r"[0-9a-f]{64}", token):
    raise SystemExit("Expected an installation setup token.")
link = f"First setup URL: http://192.0.2.10:{port}/#setup={token}"
if link not in sys.stdin.read().splitlines():
    raise SystemExit("The installer did not print the remote setup link.")
' "$install_parent/$instance/wave-db.json" "$port" <<< "$output"
}

check_boot_service() {
    local instance=$1 unit=$2 record
    for record in "$instance" "$instance/.wave-run" "$instance/wave-backend" "$instance/${instance##*/}"; do
        [[ $("${admin[@]}" stat -c '%u:%a' -- "$record") == 0:700 ]] \
            || fail "$record is not privately owned by root."
    done
    for record in wave-db.json .wave-run/command-link .wave-run/systemd-unit; do
        [[ $("${admin[@]}" stat -c '%u:%a' -- "$instance/$record") == 0:600 ]] \
            || fail "$record does not have root ownership and mode 0600."
    done
    systemctl is-enabled --quiet "$unit" || fail "$unit is not enabled."
    [[ $system_units/$unit -ef $system_units/multi-user.target.wants/$unit ]] \
        || fail "$unit is missing its persistent boot target link."
    [[ $(systemctl show --value --property=User "$unit") == root ]] \
        || fail "$unit is not configured to run as root."
    [[ $("${admin[@]}" cat -- "$instance/.wave-run/systemd-unit") == "$unit" ]] \
        || fail 'The installation did not record its system service.'
}

check_running_service() {
    local unit=$1 pid
    systemctl is-active --quiet "$unit" || fail "$unit is not active."
    pid=$(systemctl show --value --property=MainPID "$unit")
    [[ $pid =~ ^[1-9][0-9]*$ && $("${admin[@]}" stat -c '%u' "/proc/$pid") == 0 ]] \
        || fail "$unit is not running as root."
}

check_removed_service() {
    local unit=$1
    if [[ -e $system_units/$unit || -L $system_units/multi-user.target.wants/$unit ]] ||
        systemctl is-enabled --quiet "$unit" >/dev/null 2>&1 || systemctl is-active --quiet "$unit"; then
        fail "Uninstall or a refused installation left $unit behind."
    fi
}

check_settings_editor() {
    local editor_dir=$work_dir/editor database=$first_install/wave-db.json
    local pid checksum settings
    local -a edit=("${admin[@]}" /usr/bin/env "PATH=$editor_dir:$PATH")
    mkdir -- "$editor_dir"
    cat > "$editor_dir/nano" <<'PY'
#!/usr/bin/python3
import json
import os
import sys
from pathlib import Path

draft = Path(sys.argv[-1])
assert draft.name == "wave-db.json"
mode = os.environ["WAVE_SMOKE_EDIT"]
if mode == "invalid":
    draft.write_text("{", encoding="utf-8")
elif mode != "unchanged":
    settings = json.loads(draft.read_text(encoding="utf-8"))
    settings["session_expiry_days"] = int(mode)
    draft.write_text(json.dumps(settings) + "\n", encoding="utf-8")
PY
    chmod 0700 -- "$editor_dir/nano"

    pid=$(systemctl show --value --property=MainPID "$first_unit")
    checksum=$("${admin[@]}" sha256sum -- "$database")
    printf 'y\n' | "${edit[@]}" WAVE_SMOKE_EDIT=unchanged "$XDG_BIN_HOME/$first_name" edit-settings
    [[ $(systemctl show --value --property=MainPID "$first_unit") == "$pid" ]] \
        || fail 'Closing the settings editor without changes restarted Wave.'
    if printf 'y\n' | "${edit[@]}" WAVE_SMOKE_EDIT=invalid "$XDG_BIN_HOME/$first_name" edit-settings; then
        fail 'The settings editor accepted invalid JSON.'
    fi
    [[ $("${admin[@]}" sha256sum -- "$database") == "$checksum" ]] \
        || fail 'Closing the editor without valid changes modified the database.'

    printf '\n' | "${edit[@]}" WAVE_SMOKE_EDIT=4 "$XDG_BIN_HOME/$first_name" edit-settings
    [[ $(systemctl show --value --property=MainPID "$first_unit") == "$pid" ]] \
        || fail 'Declining the settings restart restarted Wave.'
    settings=$(manage "$first_name" settings)
    [[ $settings == *'Session expiry: 4 days'* ]] || fail 'Declining the restart lost the saved settings.'
    "${admin[@]}" cmp -s -- "$database" "$database.backup" \
        || fail 'Editing settings left a stale database recovery copy.'
    [[ $("${admin[@]}" stat -c '%u:%a' -- "$database.backup") == 0:600 ]] \
        || fail 'The database recovery copy must remain private.'

    printf '11\nyes\n0\n' | "${edit[@]}" WAVE_SMOKE_EDIT=6 "$XDG_BIN_HOME/$first_name"
    check_running_service "$first_unit"
    [[ $(systemctl show --value --property=MainPID "$first_unit") != "$pid" ]] \
        || fail 'Confirming the settings restart did not restart Wave.'
    settings=$(manage "$first_name" settings)
    [[ $settings == *'Session expiry: 6 days'* ]] || fail 'The restart lost the saved settings.'
    [[ $("${admin[@]}" stat -c '%u:%a' -- "$database") == 0:600 ]] \
        || fail 'Editing settings changed database permissions.'
}

archive="wave-$tag-linux-$(uname -m).zip"
tampered="$work_dir/tampered-assets"
mkdir -- "$tampered"
cp -- "$assets/$archive" "$assets/SHA256SUMS" "$tampered/"
printf 'x' >> "$tampered/$archive"
if install_wave "$tampered" "$first_name" "$first_port" --no-start; then
    fail 'The installer accepted a ZIP with a mismatched checksum.'
fi
[[ ! -e $first_install && ! -L $XDG_BIN_HOME/$first_name ]] || fail 'Checksum rejection left files behind.'
check_removed_service "$first_unit"

incomplete="$work_dir/incomplete-assets"
mkdir -- "$incomplete"
cp -- "$assets/$archive" "$incomplete/"
(cd -- "$incomplete" && zip -qd "$archive" SOURCE.txt wave-updater && sha256sum -- "$archive" > SHA256SUMS)
if message=$(install_wave "$incomplete" "$first_name" "$first_port" --no-start 2>&1); then
    fail 'The installer accepted a ZIP with missing files.'
fi
[[ $message == *"$archive is missing required files (SOURCE.txt, wave-updater)."* ]] \
    || fail "Incorrect missing-file diagnostic. $message"
[[ ! -e $first_install && ! -L $XDG_BIN_HOME/$first_name ]] || fail 'Incomplete package rejection left files behind.'
check_removed_service "$first_unit"

legacy="$work_dir/legacy-assets"
mkdir -- "$legacy"
python3 - "$assets/$archive" "$legacy/$archive" <<'PY'
from sys import argv
from zipfile import ZipFile

with ZipFile(argv[1]) as source, ZipFile(argv[2], "w") as target:
    for entry in source.infolist():
        content = source.read(entry)
        if entry.filename == "wave-manager":
            content = content.replace(b"# Wave requires a root service", b"# Supports root installation", 1)
        target.writestr(entry, content)
PY
(cd -- "$legacy" && sha256sum -- "$archive" > SHA256SUMS)
if message=$(install_wave "$legacy" "$first_name" "$first_port" --no-start 2>&1); then
    fail 'The installer accepted a package for the previous service layout.'
fi
[[ $message == *'lacks the required root service layout. Choose Wave v0.0.6-beta or later.'* &&
    ! -e $first_install && ! -L $XDG_BIN_HOME/$first_name ]] \
    || fail 'The installer did not reject the previous service layout cleanly.'
check_removed_service "$first_unit"

untrusted="$work_dir/unsafe"
mkdir -- "$untrusted"
if bash "$assets/install.sh" --from-dir "$assets" --version "$tag" --yes \
    --path "$untrusted/$first_name" --port "$first_port" --no-start; then
    fail 'The installer accepted an untrusted installation parent.'
fi
if XDG_BIN_HOME="$untrusted" install_wave "$assets" "$first_name" "$first_port" --no-start; then
    fail 'The installer accepted an untrusted command directory.'
fi
[[ ! -e $first_install && ! -e $untrusted/$first_name ]] || fail 'A refused installation left files behind.'

install_wave "$assets" "$first_name" "$first_port" --no-start
[[ $(readlink -- "$XDG_BIN_HOME/$first_name") == "$first_install/$first_name" ]]
"${admin[@]}" test -s "$first_install/site/licenses/musl.txt" || fail 'The release ZIP did not include the musl copyright notice.'
check_boot_service "$first_install" "$first_unit"
if systemctl is-active --quiet "$first_unit"; then
    fail 'Wave started despite --no-start.'
fi
manage "$first_name" start
check_running_service "$first_unit"
status=$(manage "$first_name" status)
[[ $status == *"http://127.0.0.1:$first_port/"* ]] || fail 'Status did not report the listening URL.'
check_setup "$first_install" "$first_port"

for reserved in /var/lib/wave /var/lib/wave/metrics "/run/wave/$second_name"; do
    if message=$(bash "$assets/install.sh" --from-dir "$assets" --version "$tag" --yes \
            --path "$reserved" --port "$first_port" --no-start 2>&1); then
        fail "The installer accepted reserved metrics path $reserved."
    fi
    [[ $message == *'outside the shared Wave metrics path'* ]] || fail "$message"
done
if message=$(XDG_BIN_HOME=/run/wave install_wave "$assets" "$second_name" "$first_port" --no-start 2>&1); then
    fail 'The installer allowed an installed command inside the shared metrics directory.'
fi
[[ $message == *'outside the shared Wave metrics path'* ]] || fail "$message"

if install_wave "$assets" "$first_name/$second_name" "$second_port" --no-start; then
    fail 'The installer allowed one Wave instance inside another.'
fi
if "${admin[@]}" test -e "$first_install/$second_name" || [[ -L $XDG_BIN_HOME/$second_name ]]; then
    fail 'Nested installation left files behind.'
fi

if install_wave "$assets" "$second_name" "$first_port" --no-start; then
    fail 'The installer accepted a port already in use.'
fi
[[ ! -e $second_install && ! -L $XDG_BIN_HOME/$second_name ]] || fail 'A refused installation left files behind.'
check_removed_service "$second_unit"
install_wave "$assets" "$second_name" "$second_port"
[[ $(readlink -- "$XDG_BIN_HOME/$second_name") == "$second_install/$second_name" ]]
check_boot_service "$second_install" "$second_unit"
check_running_service "$second_unit"
check_setup "$second_install" "$second_port"

manage "$first_name" stop
if systemctl is-active --quiet "$first_unit" ||
    curl -q --silent --noproxy '*' --max-time 1 \
    "http://127.0.0.1:$first_port/" >/dev/null 2>&1; then
    fail 'Stopped instance still accepts requests.'
fi
systemctl is-enabled --quiet "$first_unit" || fail 'Stopping Wave disabled its boot service.'
check_running_service "$second_unit"
check_setup "$second_install" "$second_port"
manage "$first_name" start
old_pid=$(systemctl show --value --property=MainPID "$first_unit")
manage "$first_name" restart
check_running_service "$first_unit"
[[ $(systemctl show --value --property=MainPID "$first_unit") != "$old_pid" ]] || fail 'Wave retained its old process after restart.'
check_setup "$first_install" "$first_port"
settings=$(manage "$first_name" settings)
[[ $settings == *"Port: $first_port"* && $settings == *'TLS: disabled'* ]] || fail 'Settings did not show the port and TLS.'
check_settings_editor
panel_logs=$(manage "$first_name" logs panel)
[[ $panel_logs == *'Wave started.'* ]] || fail 'The panel log did not contain the startup event.'
manage "$first_name" logs core
printf '\n' | manage "$second_name" uninstall
check_boot_service "$second_install" "$second_unit"
check_setup "$second_install" "$second_port"
printf '%s\n' "$second_name" | "${admin[@]}" "$second_install/$second_name" uninstall
[[ ! -e $second_install && ! -L $XDG_BIN_HOME/$second_name ]] || fail 'Uninstall left the instance or command link.'
check_removed_service "$second_unit"
check_setup "$first_install" "$first_port"
# The core shutdown checks start a new test phase on this fixture unit.
"${admin[@]}" systemctl reset-failed "$first_unit"
"${admin[@]}" "${WAVE_SMOKE_NODE:-$(command -v node)}" \
    "$(dirname -- "${BASH_SOURCE[0]}")/smoke-core.cjs" "$first_install" "$first_port"
printf '%s\n' "$first_name" | manage "$first_name" uninstall
[[ ! -e $first_install && ! -L $XDG_BIN_HOME/$first_name ]] || fail 'Uninstall left the first instance or command link.'
check_removed_service "$first_unit"

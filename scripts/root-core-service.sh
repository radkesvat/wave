#!/usr/bin/env bash
# Wave root WaterWall control

set -euo pipefail
umask 077

export PATH=/usr/sbin:/usr/bin:/sbin:/bin
export LC_ALL=C

marker='# Wave root WaterWall control'
unit_dir=/etc/systemd/system

usage() {
    printf 'Usage: %s attach WAVE_UNIT WATERWALL_UNIT\n       %s detach WAVE_UNIT\n' "$0" "$0" >&2
}

fail() {
    printf 'Wave root WaterWall control: %s\n' "$*" >&2
    exit 1
}

systemctl_local() {
    /usr/bin/timeout --kill-after=1s 5s /usr/bin/systemctl --system --no-ask-password "$@"
}

trusted_directory() {
    local directory=$1 owner mode
    [[ $directory == /* ]] || return 1
    while :; do
        [[ -d $directory && ! -L $directory ]] || return 1
        IFS=: read -r owner mode < <(/usr/bin/stat -c '%u:%a' -- "$directory") || return 1
        [[ $owner == 0 && $((8#$mode & 8#022)) == 0 ]] || return 1
        [[ $directory == / ]] && return 0
        directory=${directory%/*}
        directory=${directory:-/}
    done
}

trusted_file() {
    local file=$1 owner mode
    [[ -f $file && ! -L $file ]] && trusted_directory "${file%/*}" || return 1
    IFS=: read -r owner mode < <(/usr/bin/stat -c '%u:%a' -- "$file") || return 1
    [[ $owner == 0 && $((8#$mode & 8#022)) == 0 ]]
}

quote_systemd_word() {
    local value=${1//\\/\\\\}
    value=${value//\"/\\\"}
    value=${value//%/%%}
    printf '"%s"' "$value"
}

read_unit() {
    local unit=$1 operation=${2:-} properties key value path dropins
    trusted_file "$unit_dir/$unit" || return 1
    properties=$(systemctl_local show -p Id,FragmentPath,LoadState,NeedDaemonReload,DropInPaths,User,Group,DynamicUser,NoNewPrivileges,WorkingDirectory,RootDirectory,RootImage,ActiveState,MainPID,Job -- "$unit") || return 1
    unit_info=()
    while IFS='=' read -r key value; do
        [[ -n $key ]] || continue
        unit_info[$key]=$value
    done <<< "$properties"
    [[ ${unit_info[Id]:-} == "$unit" && ${unit_info[FragmentPath]:-} == "$unit_dir/$unit" &&
       ${unit_info[LoadState]:-} == loaded && ( $operation == detach || ${unit_info[NeedDaemonReload]:-} == no ) &&
       ${unit_info[DynamicUser]:-} == no ]] || return 1
    [[ -n ${unit_info[DropInPaths]:-} ]] || return 0
    # systemctl quotes paths that contain literal backslashes, including escaped unit names.
    dropins=$(/usr/bin/python3 -IS -c '
import shlex
import sys

paths = shlex.split(sys.argv[1])
if not paths or any(not path.startswith("/") or any(ord(char) < 32 for char in path) for path in paths):
    sys.exit(1)
print("\n".join(paths))
' "${unit_info[DropInPaths]}") || return 1
    while IFS= read -r path; do
        trusted_file "$path" || return 1
    done <<< "$dropins"
}

read_core_unit() {
    local unit=$1 pid effective key
    [[ ${#unit} -le 255 && $unit =~ ^[Ww]ater[Ww]all([-_.][a-zA-Z0-9_.-]+)?\.service$ ]] || return 1
    read_unit "$unit" || return 1
    case ${unit_info[User]:-root} in root|0) ;; *) return 1 ;; esac
    if [[ -n ${unit_info[WorkingDirectory]:-} ]]; then
        trusted_directory "${unit_info[WorkingDirectory]}" || return 1
    fi
    pid=${unit_info[MainPID]:-0}
    if [[ $pid =~ ^[1-9][0-9]*$ ]]; then
        while read -r key _ effective _; do
            if [[ $key == Uid: ]]; then
                [[ $effective == 0 ]]
                return
            fi
        done < "/proc/$pid/status"
        return 1
    fi
    [[ $pid == 0 && ${unit_info[ActiveState]:-} != active ]]
}

check_core_executable() {
    local command executable tail
    local prefix='^\{ path=(/[a-zA-Z0-9_.+:/-]+) ; argv\[\]='
    [[ -z ${unit_info[RootImage]:-} && ${unit_info[RootDirectory]:-/} == / ]] || return 1
    command=$(systemctl_local show -p ExecStart --value -- "$1") || return 1
    # Require one executable with an unambiguous path in systemctl's property output.
    [[ $command != *$'\n'* && $command =~ $prefix ]] || return 1
    executable=${BASH_REMATCH[1]}
    tail=${command#*' ; argv[]='}
    [[ $tail != *' ; argv[]='* && $tail != *'{ path='* ]] || return 1
    /usr/bin/python3 -IS - "$executable" <<'PY'
import stat
import sys
from pathlib import Path


def trusted_path(path, links=0):
    if path.parent != path:
        path = trusted_path(path.parent, links) / path.name
    info = path.lstat()
    if info.st_uid != 0:
        raise ValueError("The path is not owned by root")
    if stat.S_ISLNK(info.st_mode):
        if links >= 40:
            raise ValueError("Too many links")
        return trusted_path(path.parent / path.readlink(), links + 1)
    if info.st_mode & 0o022:
        raise ValueError("The path is writable by other accounts")
    return path


try:
    mode = trusted_path(Path(sys.argv[1])).stat().st_mode
    sys.exit(0 if stat.S_ISREG(mode) and mode & 0o111 else 1)
except (OSError, ValueError, RecursionError):
    sys.exit(1)
PY
}

read_wave_unit() {
    local header user uid gid
    [[ ${#wave_unit} -le 255 && $wave_unit =~ ^wave-instance-[a-zA-Z0-9_.:\\-]+\.service$ ]] || return 1
    read_unit "$wave_unit" "$1" || return 1
    IFS= read -r header < "$unit_dir/$wave_unit" || return 1
    user=${unit_info[User]:-}
    [[ $header == '# Wave instance service' && $user =~ ^wave-[a-z0-9]{8}$ &&
       ${unit_info[Group]:-$user} == "$user" && ${unit_info[NoNewPrivileges]:-} == yes ]] || return 1
    uid=$(/usr/bin/id -u -- "$user") && gid=$(/usr/bin/id -g -- "$user") || return 1
    [[ $uid != 0 && $gid != 0 && $(/usr/bin/id -gn -- "$user") == "$user" ]] || return 1
    bridge=wave-root-core-${user#wave-}
    wave_group=$user
    socket_path=/run/$bridge.sock
    socket_file=$unit_dir/$bridge.socket
    service_file=$unit_dir/$bridge.service
    dropin_dir=$unit_dir/$wave_unit.d
    dropin_file=$dropin_dir/40-wave-root-core.conf
}

serve() {
    exec /usr/bin/python3 -IS -c '
import os
import socket
import subprocess
import sys
import time

if os.environ.get("LISTEN_PID") != str(os.getpid()) or os.environ.get("LISTEN_FDS") != "1":
    sys.exit("WaterWall control requires one listening socket from systemd.")
replies = (b"OK\n", b"running\n", b"stopped\n", b"starting\n", b"stopping\n", b"failed\n", b"unavailable\n")


def read_request(connection):
    deadline = time.monotonic() + 0.5
    data = b""
    while len(data) < 8:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            return None
        connection.settimeout(remaining)
        chunk = connection.recv(8 - len(data))
        if not chunk:
            return None
        data += chunk
        if b"\n" in data:
            if data in (b"status\n", b"start\n", b"stop\n", b"restart\n"):
                return data[:-1].decode("ascii")
            return None
    return None


with socket.socket(fileno=3) as listener:
    if not listener.getsockopt(socket.SOL_SOCKET, socket.SO_ACCEPTCONN):
        sys.exit("The systemd WaterWall control socket is not listening.")
    while True:
        with listener.accept()[0] as connection:
            response = b"ERR\n"
            try:
                action = read_request(connection)
                if action is not None:
                    result = subprocess.run(
                        ["/bin/bash", sys.argv[1], "command", sys.argv[2], action],
                        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, timeout=5,
                    )
                    if result.returncode == 0 and result.stdout in replies:
                        response = result.stdout
            except (OSError, subprocess.TimeoutExpired):
                pass
            try:
                connection.settimeout(0.5)
                connection.sendall(response)
            except OSError:
                pass
' "${BASH_SOURCE[0]}" "$1"
}

request_core() {
    local core_unit=$1 request=$2 jobs job unit type
    case $request in status|start|stop|restart) ;; *) return 1 ;; esac
    if ! read_core_unit "$core_unit"; then
        [[ $request == status ]] || return 1
        printf 'unavailable\n'
        return 0
    fi
    if [[ $request != status ]]; then
        if [[ $request != stop ]]; then
            check_core_executable "$core_unit" || return 1
        fi
        systemctl_local --no-block "$request" -- "$core_unit" </dev/null >&2 || return 1
        printf 'OK\n'
        return 0
    fi
    if [[ ${unit_info[Job]:-0} =~ ^[1-9][0-9]*$ ]]; then
        jobs=$(systemctl_local list-jobs --no-legend --plain --no-pager --full) || return 1
        while read -r job unit type _; do
            [[ $job == "${unit_info[Job]}" && $unit == "$core_unit" ]] || continue
            case $type in
                stop) printf 'stopping\n'; return 0 ;;
                start|restart) printf 'starting\n'; return 0 ;;
            esac
        done <<< "$jobs"
    fi
    case ${unit_info[ActiveState]:-} in
        active|reloading) printf 'running\n' ;;
        inactive) printf 'stopped\n' ;;
        activating) printf 'starting\n' ;;
        deactivating) printf 'stopping\n' ;;
        failed) printf 'failed\n' ;;
        *) printf 'unavailable\n' ;;
    esac
}

bridge_file() {
    local file=$1 header
    trusted_file "$file" || return 1
    IFS= read -r header < "$file" && [[ $header == "$marker" ]]
}

attach() {
    local core_unit=$1 file source socket_load_state
    if [[ ${BASH_SOURCE[0]} =~ [[:cntrl:]] ]] ||
        ! source=$(/usr/bin/realpath -e -- "${BASH_SOURCE[0]}") ||
        [[ $source =~ [[:cntrl:]] ]] || ! trusted_file "$source"; then
        fail 'Use the installed root-owned Wave helper to attach WaterWall.'
    fi
    read_core_unit "$core_unit" || fail 'Choose a root-owned, loaded waterwall.service or waterwall-NAME.service with User=root.'
    check_core_executable "$core_unit" || fail 'Use one root-owned absolute ExecStart executable in a root-owned directory.'
    socket_load_state=$(systemctl_local show -p LoadState --value -- "$bridge.socket")
    [[ $socket_load_state == not-found ]] || fail "The systemd socket $bridge.socket is already configured."
    if [[ -e $dropin_dir || -L $dropin_dir ]]; then
        trusted_directory "$dropin_dir" || fail "Cannot use $dropin_dir."
    else
        /usr/bin/install -d -m 0755 -- "$dropin_dir"
    fi
    for file in "$socket_file" "$service_file" "$dropin_file" "$socket_path"; do
        [[ ! -e $file && ! -L $file ]] || fail "Already exists: $file. Detach before attaching another core."
    done
    trap 'rollback_attach' EXIT
    /usr/bin/install -m 0644 /dev/stdin "$socket_file" <<EOF
$marker
[Unit]
Description=Wave control socket for $core_unit

[Socket]
ListenStream=$socket_path
Accept=no
SocketUser=root
SocketGroup=$wave_group
SocketMode=0660
RemoveOnStop=yes
Backlog=8

[Install]
WantedBy=sockets.target
EOF
    /usr/bin/install -m 0644 /dev/stdin "$service_file" <<EOF
$marker
[Unit]
Description=Wave lifecycle control for $core_unit
PartOf=$bridge.socket
RequiresMountsFor=$(quote_systemd_word "$source")

[Service]
Type=exec
User=root
ExecStart=:/bin/bash $(quote_systemd_word "$source") serve $core_unit
StandardInput=null
StandardOutput=journal
StandardError=journal
Restart=on-failure
TimeoutStopSec=2s
NoNewPrivileges=true
ProtectSystem=strict
ProtectHome=read-only
PrivateTmp=true
RestrictAddressFamilies=AF_UNIX
EOF
    /usr/bin/install -m 0644 /dev/stdin "$dropin_file" <<EOF
$marker
[Service]
Environment=WAVE_WATERWALL_SOCKET=$socket_path
EOF
    systemctl_local daemon-reload
    systemctl_local enable --now -- "$bridge.socket"
    trap - EXIT
    printf 'Attached %s to %s. Restart %s to use the root WaterWall service.\n' "$core_unit" "$wave_unit" "$wave_unit"
}

rollback_attach() {
    systemctl_local disable --now -- "$bridge.socket" >/dev/null 2>&1 || :
    /usr/bin/rm -f -- "$socket_file" "$service_file" "$dropin_file"
    /usr/bin/rmdir -- "$dropin_dir" 2>/dev/null || :
    systemctl_local daemon-reload || :
}

detach() {
    local file fragment
    local -a present=()
    for file in "$socket_file" "$service_file" "$dropin_file"; do
        [[ -e $file || -L $file ]] || continue
        bridge_file "$file" || fail "Cannot verify generated file $file."
        present+=("$file")
    done
    if [[ -f $socket_file ]]; then
        fragment=$(systemctl_local show -p FragmentPath --value -- "$bridge.socket")
        [[ ! $fragment || $fragment == "$socket_file" ]] || fail "The loaded socket differs from $socket_file."
        systemctl_local disable --now -- "$bridge.socket"
    fi
    if [[ -e $socket_path || -L $socket_path ]]; then
        fail "The systemd socket at $socket_path is still present."
    fi
    (( ${#present[@]} )) || return 0
    /usr/bin/rm -- "${present[@]}"
    /usr/bin/rmdir -- "$dropin_dir" 2>/dev/null || :
    systemctl_local daemon-reload
    printf 'Detached the root WaterWall service. Restart %s to apply.\n' "$wave_unit"
}

(( EUID == 0 )) || fail 'Run this command as root.'
declare -A unit_info=()
case $#:${1:-} in
    2:serve) serve "$2" ;;
    3:command) request_core "$2" "$3" || printf 'ERR\n'; exit ;;
    3:attach|2:detach) wave_unit=$2 ;;
    *) usage; exit 2 ;;
esac

trusted_directory /run || fail 'Cannot use /run for root WaterWall control.'
lock=/run/wave-root-core-management.lock
if [[ -e $lock || -L $lock ]]; then
    trusted_file "$lock" || fail "Cannot use $lock."
fi
exec 9>>"$lock"
/usr/bin/flock -x 9
read_wave_unit "$1" || fail 'Choose the systemd unit of a Wave instance installed as root.'
if [[ $1 == attach ]]; then
    attach "$3"
else
    detach
fi

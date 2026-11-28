#!/usr/bin/env bash
# Loaded by the Wave manager while holding the instance lock.
# shellcheck disable=SC2154

release_confirm() {
    local answer
    printf 'Type %s to continue, or press Enter to cancel. ' "$instance_name"
    IFS= read -r answer && [[ $answer == "$instance_name" ]]
}

release_newer() {
    python3 -I - "$1" "$2" <<'PY'
import re
import sys

def version(value):
    match = re.fullmatch(r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-beta)?", value)
    if not match:
        sys.exit(2)
    return (*map(int, match.groups()[:3]), match[4] is None)

sys.exit(0 if version(sys.argv[1]) > version(sys.argv[2]) else 1)
PY
}

release_exchange() {
    if (( ${#parent_admin[@]} == 0 )); then
        python3 -I "$archive_tool" exchange "$instance_dir" "$candidate"
    else
        # Only perform the fixed rename under sudo. Installed helpers run as their owner.
        "${parent_admin[@]}" /usr/bin/python3 -I - "$instance_dir" "$candidate" <<'PY'
import ctypes
import os
import sys

renameat2 = ctypes.CDLL(None, use_errno=True).renameat2
if renameat2(-100, os.fsencode(sys.argv[1]), -100, os.fsencode(sys.argv[2]), 2) != 0:
    sys.exit("Could not exchange Wave directories: " + os.strerror(ctypes.get_errno()))
PY
    fi
}

release_restart_bridge() {
    if (( EUID == 0 )) && root_core_attached; then
        systemctl --system try-restart -- "wave-root-core-${service_user#wave-}.service"
    fi
}

release_start() {
    "${admin[@]}" systemctl --system reset-failed -- "$service_unit" || return 1
    change_service start
}

release_check_owners() {
    local foreign group group_ids
    local -a groups=() other_groups=()
    if (( EUID == 0 )); then
        return 0
    fi
    group_ids=$(id -G) || return 1
    read -r -a groups <<< "$group_ids"
    for group in "${groups[@]}"; do
        other_groups+=('!' -gid "$group")
    done
    foreign=$(find "$instance_dir" -xdev '(' ! -uid "$EUID" -o '(' "${other_groups[@]}" ')' ')' -print -quit) ||
        return 1
    if [[ -n $foreign ]]; then
        fail "Wave cannot preserve ownership of $foreign. Ask its owner to back up or relocate it first."
        return 1
    fi
}

release_cleanup() {
    local result=$1 identity resume=false
    trap - EXIT
    trap '' INT TERM
    if [[ -n $database_fd ]]; then
        exec {database_fd}<&-
    fi
    if ! $committed && $stopping; then
        identity=$(stat -c '%d:%i' -- "$instance_dir") || identity=
        if [[ $identity != "$original_identity" ]]; then
            if [[ -z $identity ]] || ! change_service stop || ! release_exchange; then
                fail "Wave could not restore the previous directory. Keep $transaction and the recovery ZIP."
                exit 1
            fi
            release_restart_bridge || result=1
        fi
        resume=$was_running
    fi
    if [[ -n $transaction ]]; then
        if (( ${#parent_admin[@]} == 0 )); then
            rm -rf --one-file-system -- "$transaction" || result=1
        else
            find "$transaction" -xdev -mindepth 1 -delete &&
                "${parent_admin[@]}" rmdir -- "$transaction" || result=1
        fi
    fi
    if $resume; then
        if release_start; then
            printf 'Wave restarted with the previous release.\n' >&2
        else
            fail 'Wave restored the previous files. Check the panel journal for the startup failure.'
            result=1
        fi
    fi
    if [[ -n $backup_dir ]]; then
        if [[ -f $backup_dir/backup.zip ]]; then
            printf 'Recovery ZIP %s\n' "$backup_dir/backup.zip"
        else
            rmdir -- "$backup_dir" || result=1
        fi
    fi
    exit "$result"
}

release_backup() {
    local link enabled path bridge
    local -a extras=()
    link=$(instance_command_link) || return 1
    [[ -n $link ]] || { fail 'Wave needs its installed command link to create a complete backup.'; return 1; }
    enabled=$(service_enablement_link) || return 1
    if [[ -n $enabled ]]; then
        extras+=("$enabled")
    fi
    for path in "$unit_file.d/"*.conf "/run/systemd/system/$service_unit.d/"*.conf; do
        if [[ -f $path ]]; then
            extras+=("$path")
        fi
    done
    if (( EUID == 0 )) && root_core_attached; then
        bridge=wave-root-core-${service_user#wave-}
        for path in "/etc/systemd/system/$bridge.service" "/etc/systemd/system/$bridge.socket" \
                "/etc/systemd/system/sockets.target.wants/$bridge.socket"; do
            if [[ -e $path || -L $path ]]; then
                extras+=("$path")
            fi
        done
    fi
    backup_dir=$(mktemp -d -- /var/tmp/wave-backup.XXXXXXXX) || return 1
    chmod 0700 -- "$backup_dir" || return 1
    python3 -I "$archive_tool" create "$backup_dir/backup.zip" "$instance_dir" "$unit_file" "$link" "${extras[@]}"
}

release_probe() {
    local executable=$package/wave-backend actual
    if (( EUID == 0 )); then
        executable=$transaction/wave-backend
        install -m 0750 -g "$service_gid" -- "$package/wave-backend" "$executable" || return 1
        chgrp -- "$service_gid" "$transaction" && chmod 0710 -- "$transaction" || return 1
    fi
    actual=$("${as_service[@]}" "$executable" --version) || actual=
    chmod 0700 -- "$transaction" || return 1
    [[ -n $actual && v$actual == "$target" ]] || {
        fail "The staged backend does not report $target under the Wave service account."
        return 1
    }
}

release_install_candidate() {
    local candidate_data=$candidate helper item
    local -a payload=(wave-backend site LICENSE SOURCE.txt licenses)
    cp -ax -- "$instance_dir" "$candidate" || return 1
    if (( EUID == 0 )); then
        candidate_data=$candidate/.wave-data
    fi
    for item in "${payload[@]}" wave-root-core-service; do
        rm -rf --one-file-system -- "${candidate_data:?}/$item" || return 1
    done
    mv -t "$candidate_data" -- "${payload[@]/#/$package/}" || return 1
    chmod 0700 -- "$candidate_data/wave-backend" || return 1
    if (( EUID == 0 )); then
        chown -R --no-dereference -- "$service_uid:$service_gid" "${payload[@]/#/$candidate_data/}" || return 1
        install -m 0750 -g "$service_gid" -- "$package/wave-manager" "$candidate/$instance_name" || return 1
        install -m 0700 -- "$package/wave-root-core-service" "$candidate/.wave-run/root-core-service" || return 1
    else
        install -m 0700 -- "$package/wave-manager" "$candidate/$instance_name" || return 1
    fi
    for helper in release-preparer updater update-archive; do
        install -m 0700 -- "$package/wave-$helper" "$candidate/.wave-run/$helper" || return 1
    done
    rm -f -- "$candidate/.wave-run/revert-archive" &&
        printf '%s\n' "$backup_dir/backup.zip" > "$candidate/.wave-run/revert-archive" &&
        chmod 0600 -- "$candidate/.wave-run/revert-archive"
}

release_operation() (
    local operation=$1 version=latest from_dir='' target current old_archive
    local transaction='' candidate package archive_tool backup_dir='' original_identity database_fd=''
    local service_uid service_gid parent=${instance_dir%/*}
    local committed=false stopping=false was_running=false
    local -a parent_admin=() prepare_options=() previous=()
    shift
    if [[ $operation == update ]]; then
        while (( $# > 0 )); do
            case $1 in
                --version|--from-dir)
                    if [[ $# -lt 2 || -z $2 || $2 == --* ]]; then
                        fail "Missing value for $1."
                        return 1
                    fi
                    if [[ $1 == --version ]]; then version=$2; else from_dir=$2; fi
                    shift 2
                    ;;
                *) fail "Unknown update option $1."; return 1 ;;
            esac
        done
        if [[ -n $from_dir ]]; then
            prepare_options+=(--from-dir "$from_dir")
        fi
    elif (( $# != 0 )); then
        fail 'Run wave revert without arguments.'
        return 1
    fi

    if has_mounts; then
        fail "Unmount filesystems under $instance_dir before $operation."
        return 1
    fi
    release_check_owners || return 1
    read_service_status || return 1
    if (( EUID == 0 )); then
        service_uid=$(id -u -- "$service_user") || return 1
        service_gid=$(id -g -- "$service_user") || return 1
    else
        sudo -v || return 1
    fi
    parent=${parent:-/}
    if [[ ! -w $parent ]]; then
        parent_admin=("${admin[@]}")
    fi
    original_identity=$(stat -c '%d:%i' -- "$instance_dir") || return 1
    trap 'release_cleanup "$?"' EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM
    transaction=$("${parent_admin[@]}" mktemp -d -- "$parent/.wave-update.XXXXXXXX") || return 1
    if (( ${#parent_admin[@]} != 0 )); then
        "${parent_admin[@]}" chown -- "$EUID:$(id -g)" "$transaction" || return 1
    fi
    chmod 0700 -- "$transaction" || return 1
    candidate=$transaction/instance
    package=$transaction/package
    archive_tool=$transaction/archive-tool
    cp -- "$state_dir/update-archive" "$archive_tool" || return 1

    if [[ $operation == update ]]; then
        mkdir -m 0700 -- "$package" || return 1
        target=$(/bin/bash "$state_dir/release-preparer" --prepare-release "$package" --version "$version" --yes \
            "${prepare_options[@]}") || return 1
        current=$("${as_service[@]}" "$backend" --version) || return 1
        if [[ $target == "v$current" ]]; then
            printf 'Wave %s is already installed.\n' "$target"
            return 0
        fi
        release_newer "$target" "v$current" || { fail "$target is not newer than the installed v$current."; return 1; }
        release_probe || return 1
        printf 'Update Wave from v%s to %s. The panel will be stopped during the update.\n' "$current" "$target"
        printf 'Confirm you have a separate backup of Wave and any external files before proceeding.\n'
    else
        if ! private_update_file "$state_dir/revert-archive" 600 ||
            ! mapfile -t previous < "$state_dir/revert-archive" || (( ${#previous[@]} != 1 )); then
            fail 'This instance has no saved recovery ZIP.'
            return 1
        fi
        old_archive=${previous[0]}
        if [[ ! $old_archive =~ ^/var/tmp/wave-backup\.[[:alnum:]]{8}/backup\.zip$ ]] ||
            [[ ! -d ${old_archive%/*} || -L ${old_archive%/*} || ! -O ${old_archive%/*} ||
               $(stat -c %a -- "${old_archive%/*}") != 700 ]] || ! private_update_file "$old_archive" 600; then
            fail 'The recovery ZIP is missing or has unsafe permissions.'
            return 1
        fi
        printf 'Revert Wave using %s. Settings and files changed after the update will be rolled back.\n' "$old_archive"
        printf 'Confirm you have backed up any changes you want to keep.\n'
    fi
    if ! release_confirm; then
        printf '%s canceled.\n' "$operation"
        return 0
    fi
    if [[ $operation == revert ]]; then
        mkdir -m 0700 -- "$candidate" || return 1
        python3 -I "$archive_tool" restore "$old_archive" "$instance_dir" "$unit_file" "$candidate" || return 1
    fi

    if has_mounts; then
        fail "Unmount filesystems under $instance_dir before $operation."
        return 1
    fi
    read_service_status || return 1
    case $service_state in active|activating|reloading) was_running=true ;; esac
    stopping=true
    change_service stop || return 1
    if ! exec {database_fd}<"$data_dir" || ! flock -n "$database_fd"; then
        fail 'The instance database is still in use.'
        return 1
    fi
    if [[ $operation == update ]]; then
        release_check_owners && release_backup && release_install_candidate || return 1
    fi
    if has_mounts; then
        fail "Unmount filesystems under $instance_dir before $operation."
        return 1
    fi

    # Keep a single manager lock inode on either side of the atomic exchange.
    rm -f -- "$candidate/.wave-run/manager.lock" &&
        ln -- "$state_dir/manager.lock" "$candidate/.wave-run/manager.lock" || return 1
    release_exchange || return 1
    exec {database_fd}<&-
    database_fd=
    release_restart_bridge && release_start || return 1
    committed=true
    if [[ $operation == update ]]; then
        printf 'Wave %s is ready to check in the browser. Run %q revert to restore the recovery ZIP.\n' \
            "$target" "$instance_name"
    else
        printf 'Wave reverted from %s.\n' "$old_archive"
    fi
)

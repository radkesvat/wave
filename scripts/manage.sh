#!/usr/bin/env bash
# Wave requires a root service

set -uo pipefail
umask 077

usage() {
    printf 'Usage: %s [status|start|stop|restart|settings|edit-settings|logs panel [--follow]|logs core|uninstall]\n' "$1"
    printf 'Releases: %s update [--version TAG] [--from-dir DIR] or %s revert\n' "$1" "$1"
    printf 'Run without arguments to open the instance menu.\n'
}

fail() {
    printf '%s\n' "$*" >&2
    return 1
}

if [[ ${1:-} == --help || ${1:-} == -h ]]; then
    usage "${0##*/}"
    exit 0
fi

if (( EUID != 0 )); then
    fail 'Run the Wave manager as root or with sudo.'
    exit 1
fi

manager=$(readlink -f -- "$0") || exit 1
instance_dir=${manager%/*}
instance_name=${instance_dir##*/}
backend=$instance_dir/wave-backend
site_dir=$instance_dir/site
state_dir=$instance_dir/.wave-run
command_file=$state_dir/command-link
service_file=$state_dir/systemd-unit
ready_file=$state_dir/ready
temporary_dir=$state_dir/tmp

check_instance() {
    if [[ ${manager##*/} != "$instance_name" || $(stat -c '%u:%a' -- "$instance_dir") != 0:700 ||
          ! -f $backend || -L $backend || ! -O $backend || ! -x $backend ]]; then
        fail 'Cannot find a private root-owned Wave installation beside this manager.'
        return 1
    fi
    if [[ -L $state_dir || ! -d $state_dir || ! -O $state_dir || $(stat -c %a -- "$state_dir") != 700 ]]; then
        fail 'Wave management files need a root-owned mode-0700 directory.'
        return 1
    fi
}

read_service_unit() {
    local escaped
    local -a recorded
    if [[ ! -f $service_file || -L $service_file || ! -O $service_file ||
          $(stat -c %a -- "$service_file") != 600 ]] ||
        ! mapfile -t recorded < "$service_file" ||
        ! escaped=$(systemd-escape --path -- "$instance_dir") ||
        [[ $escaped == */* || ${recorded[0]:-} != "wave-instance-$escaped.service" || ${#recorded[@]} != 1 ]]; then
        fail 'The systemd service record does not match this Wave installation.'
        return 1
    fi
    service_unit=${recorded[0]}
    unit_file=/etc/systemd/system/$service_unit
}

with_manager_lock() (
    local lock_path=$state_dir/manager.lock
    if [[ -L $lock_path || ( -e $lock_path && ( ! -f $lock_path || ! -O $lock_path ) ) ]]; then
        fail 'Cannot use the Wave manager lock file.'
        return 1
    fi
    exec 9>>"$lock_path" || return 1
    flock -x 9 || return 1
    check_instance || return 1
    "$@"
)

check_shared_metrics() {
    local archive runtime path
    archive=$(realpath -m -- /var/lib/wave/metrics) || return 1
    runtime=$(realpath -m -- /run/wave) || return 1
    for path in "$archive"/????-??-??.ndjson "$archive"/????-??-??.minutes.ndjson \
                "$archive"/????-??-??.v1.bin "$archive"/????-??-??.v1.minutes.bin \
                "$runtime"/metrics.lock "$runtime"/latest.json "$runtime"/.latest.tmp; do
        if [[ $path == "$instance_dir/"* && ( -f $path || -L $path ) ]]; then
            fail "Shared Wave metrics at $path are inside this installation.
Stop all Wave backends and move the shared metrics outside the installation before continuing."
            return 1
        fi
    done
}

with_instance_tree_lock() {
    check_shared_metrics || return 1
    with_manager_lock "$@"
}

check_unit_file() {
    local marker
    if [[ ! -f $unit_file || -L $unit_file || $(stat -c '%u:%a' -- "$unit_file") != 0:644 ]] ||
        ! IFS= read -r marker < "$unit_file" || [[ $marker != '# Wave instance service' ]]; then
        fail "Cannot verify the Wave service file at $unit_file."
        return 1
    fi
}

read_service_status() {
    local properties key value fragment='' account=''
    check_unit_file || return 1
    properties=$(systemctl --system show --property=ActiveState,MainPID,UnitFileState,FragmentPath,User \
        "$service_unit") || return 1
    service_state=unknown
    service_boot=unknown
    process_pid=0
    while IFS='=' read -r key value; do
        case $key in
            ActiveState) service_state=$value ;;
            MainPID) process_pid=$value ;;
            UnitFileState) service_boot=$value ;;
            FragmentPath) fragment=$value ;;
            User) account=$value ;;
        esac
    done <<< "$properties"
    if [[ $fragment != "$unit_file" || $account != root ]]; then
        fail "The loaded systemd service must match this Wave installation and use User=root."
        return 1
    fi
}

service_panel_ready() {
    [[ $service_state == active && $process_pid =~ ^[1-9][0-9]*$ ]] || return 1
    # Keep readiness bounded even if the file is replaced while it is read.
    # shellcheck disable=SC2016
    panel_url=$(timeout 1 /bin/bash -c '
        [[ /proc/$1/exe -ef $2 && -f $3 && ! -L $3 && -O $3 ]] || exit 1
        { IFS= read -r pid && IFS= read -r url; } < "$3" || exit 1
        [[ $pid == "$1" && $url =~ ^https?://[^[:space:][:cntrl:]]+$ ]] || exit 1
        printf "%s\n" "$url"
    ' wave-readiness "$process_pid" "$backend" "$ready_file")
}

show_status() {
    read_service_status || return 1
    if service_panel_ready; then
        printf 'Wave is running (PID %s).\nPanel URL %s\n' "$process_pid" "$panel_url"
    else
        case $service_state in
            inactive) printf 'Wave is stopped.\n' ;;
            active|activating) printf 'Wave is starting.\n' ;;
            failed) printf 'Wave failed to start. Run %s logs panel for details.\n' "$instance_name" ;;
            *) printf 'Wave service state is %s.\n' "$service_state" ;;
        esac
    fi
    printf 'Systemd service %s (%s at boot).\n' "$service_unit" "$service_boot"
}

show_settings() {
    if ! show_status; then
        printf 'Wave service status is unavailable. Saved settings follow.\n' >&2
    fi
    "$backend" --local-settings
}

edit_settings() (
    local database=$instance_dir/wave-db.json work original draft answer
    if ! command -v nano >/dev/null; then
        fail 'Install GNU nano to edit Wave settings.'
        return 1
    fi
    if ! private_update_file "$database" 600; then
        fail 'Cannot open the private Wave database (wave-db.json).'
        return 1
    fi

    work=$(mktemp -d -- "$instance_dir/.wave-settings.XXXXXXXX") || return 1
    trap 'rm -rf --one-file-system -- "$work"' EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM
    original=$work/original.json
    draft=$work/wave-db.json
    cp -- "$database" "$original" && cp -- "$original" "$draft" || return 1
    nano --ignorercfiles --nonewlines -- "$draft" 9>&- || return 1
    if cmp -s -- "$original" "$draft"; then
        printf 'Wave settings are unchanged.\n'
        return 0
    fi

    # The backend checks the database beside its executable.
    if ! private_update_file "$draft" 600 || ! cp -- "$backend" "$work/wave-backend" ||
        ! "$work/wave-backend" --check-settings --site-dir "$site_dir" >/dev/null; then
        fail 'Wave could not save the edited settings.'
        return 1
    fi
    (
        flock -x 8 || return 1
        if ! private_update_file "$database" 600 || ! cmp -s -- "$original" "$database"; then
            fail 'Wave settings changed while Nano was open. Reopen Edit settings to try again.'
            return 1
        fi
        # Match the backend's backup-first commit while holding its writer lock.
        local backup=$database.backup pending=$database.backup.pending file
        for file in "$backup" "$pending"; do
            if [[ -e $file || -L $file ]] && ! private_update_file "$file" 600; then
                fail 'Wave requires private recovery files beside wave-db.json.'
                return 1
            fi
        done
        cp -- "$draft" "$work/recovery" && chmod 0600 "$work/recovery" &&
            sync -- "$draft" "$work/recovery" &&
            mv -fT -- "$work/recovery" "$pending" && sync -- "$instance_dir" &&
            mv -fT -- "$draft" "$database" && sync -- "$instance_dir" &&
            mv -fT -- "$pending" "$backup" && sync -- "$instance_dir"
    ) 8<"$state_dir" || return 1

    printf 'Wave settings saved.\n'
    if read -r -p 'Restart the panel now? [y/N] ' answer && [[ ${answer,,} == y || ${answer,,} == yes ]]; then
        change_service restart
    else
        printf 'Saved settings will be used the next time Wave starts.\n'
    fi
)

migrate_updated_config_storage() {
    # A <=0.0.23 manager has already installed this new manager before starting
    # the service, but its old updater cannot call the new migration step.
    # Use its authenticated recovery record to identify the source version.
    if [[ -e $state_dir/config-storage-v1 || -L $state_dir/config-storage-v1 ]]; then
        if ! private_update_file "$state_dir/config-storage-v1" 600 ||
            [[ $(cat -- "$state_dir/config-storage-v1") != 1 ]]; then
            fail 'Invalid configuration storage migration marker.'
            return 1
        fi
        return 0
    fi
    [[ -e $state_dir/revert-archive || -L $state_dir/revert-archive ]] || return 0
    local target archive
    local -a previous=()
    target=$("$backend" --version) || return 1
    # The boundary excludes 0.0.23 itself (both stable and beta).
    if [[ $target =~ ^0[.]0[.](0|[1-9][0-9]?)(-beta)?$ ]] &&
        (( 10#${BASH_REMATCH[1]} <= 23 )); then
        return 0
    fi
    if ! private_update_file "$state_dir/revert-archive" 600 ||
        ! mapfile -t previous < "$state_dir/revert-archive" || (( ${#previous[@]} != 1 )) ||
        ! private_update_file "$state_dir/update-archive" 700; then
        fail 'Cannot verify the recovery record for the configuration storage migration.'
        return 1
    fi
    archive=${previous[0]}
    if [[ ! $archive =~ ^/var/tmp/wave-backup\.[[:alnum:]]{8}/backup\.zip$ ]] ||
        ! private_update_file "$archive" 600; then
        fail 'Configuration storage migration needs the private pre-update recovery ZIP.'
        return 1
    fi
    if ! python3 -I "$state_dir/update-archive" migrate-config-storage "$instance_dir" "v$target" \
        --recovery-zip "$archive"; then
        fail "Configuration migration failed. Update cannot start Wave. Review the error in the panel journal, repair the storage manually and retry, or restore the pre-update recovery ZIP. The updater will attempt automatic rollback; use $instance_name revert only if the intended recovery ZIP is still selected."
        return 1
    fi
}

run_systemd_wave() {
    if [[ -L $site_dir || ! -f $site_dir/index.wasm ]]; then
        fail 'Cannot find the packaged site directory beside Wave.'
        return 1
    fi
    if [[ -L $temporary_dir ]] || ! mkdir -p -- "$temporary_dir"; then
        fail 'Cannot prepare the instance temporary directory.'
        return 1
    fi
    rm -f -- "$ready_file" || return 1
    migrate_updated_config_storage || return 1
    cd -- "$instance_dir" || return 1
    export HISTFILE="$state_dir/console.history" TMPDIR="$temporary_dir"
    exec "$backend" --site-dir "$site_dir" --ready-file "$ready_file" </dev/null
}

change_service() {
    local action=$1 attempt
    read_service_status || return 1
    if [[ $action == start ]] && service_panel_ready; then
        printf 'Wave is running (PID %s).\nPanel URL %s\n' "$process_pid" "$panel_url"
        return 0
    fi
    if [[ $action == stop && $service_state == inactive ]]; then
        printf 'Wave is stopped.\n'
        return 0
    fi
    systemctl --system "$action" "$service_unit" || return 1
    if [[ $action == stop ]]; then
        printf 'Wave is stopped.\n'
        return 0
    fi
    for (( attempt = 0; attempt < 150; ++attempt )); do
        read_service_status || return 1
        if service_panel_ready; then
            printf 'Wave is running (PID %s).\nPanel URL %s\n' "$process_pid" "$panel_url"
            return 0
        fi
        if [[ $service_state == failed || $service_state == inactive ]]; then
            fail "Wave exited before opening the panel. Run $instance_name logs panel for details."
            return 1
        fi
        sleep 0.1
    done
    fail 'Wave did not report a listener within 15 seconds. Use status and logs panel to check startup.'
}

show_panel_logs() {
    local -a options=(--no-pager --quiet --lines=100 --unit="$service_unit")
    read_service_status || return 1
    if [[ ${1:-} == --follow ]]; then
        options+=(--follow)
    fi
    journalctl "${options[@]}"
}

instance_command_link() {
    local candidate
    if [[ -f $command_file && ! -L $command_file && -O $command_file ]] &&
        IFS= read -r candidate < "$command_file" && [[ $candidate == /* &&
        ${candidate##*/} == "$instance_name" && -L $candidate &&
        $(readlink -- "$candidate") == "$manager" ]]; then
        printf '%s\n' "$candidate"
    fi
}

has_mounts() {
    local mount
    while read -r _ _ _ _ mount _; do
        mount=${mount//\\040/ }
        mount=${mount//\\011/$'\t'}
        mount=${mount//\\012/$'\n'}
        mount=${mount//\\134/\\}
        if [[ $mount == "$instance_dir" || $mount == "$instance_dir/"* ]]; then
            return 0
        fi
    done < /proc/self/mountinfo
    return 1
}

service_enablement_link() {
    local path=/etc/systemd/system/multi-user.target.wants/$service_unit
    local target
    if [[ ! -e $path && ! -L $path ]]; then
        return 0
    fi
    if [[ ! -L $path ]] || ! target=$(readlink -- "$path") ||
        [[ $target != "$unit_file" && $target != "../$service_unit" ]]; then
        fail "Cannot verify the Wave service enablement link at $path."
        return 1
    fi
    printf '%s\n' "$path"
}

private_update_file() {
    [[ -f $1 && ! -L $1 && -O $1 && $(stat -c %a -- "$1") == "$2" ]]
}

manage_release() {
    local helper
    for helper in release-preparer updater update-archive; do
        if ! private_update_file "$state_dir/$helper" 700; then
            fail 'Wave update files are missing or have unsafe permissions.'
            return 1
        fi
    done
    # shellcheck source=scripts/update.sh
    source "$state_dir/updater" || return 1
    release_operation "$@"
}

uninstall_wave() {
    local confirmation link database_fd enablement_link
    printf 'This will remove %s and its Wave command.\n' "$instance_dir"
    printf 'The systemd service %s will also be removed.\n' "$service_unit"
    printf 'To keep a workspace backup, use Backup in the browser panel before continuing.\n'
    read -r -p "Type $instance_name to uninstall, or press Enter to cancel. " confirmation || return 1
    if [[ $confirmation != "$instance_name" ]]; then
        printf 'Uninstall canceled.\n'
        return 0
    fi
    if has_mounts; then
        fail "Unmount filesystems under $instance_dir before uninstalling."
        return 1
    fi
    link=$(instance_command_link)
    enablement_link=$(service_enablement_link) || return 1
    if [[ -e $unit_file || -L $unit_file ]]; then
        read_service_status || return 1
        systemctl --system disable --now "$service_unit" || return 1
    fi
    exec {database_fd}<"$instance_dir" || return 1
    if ! flock -n "$database_fd"; then
        fail 'The instance database is still in use.'
        return 1
    fi
    if has_mounts; then
        fail "Unmount filesystems under $instance_dir before uninstalling."
        return 1
    fi
    check_shared_metrics || return 1
    if [[ -e $unit_file || -L $unit_file ]]; then
        check_unit_file || return 1
        rm -- "$unit_file" || return 1
    elif [[ -n $enablement_link && -L $enablement_link ]]; then
        unlink -- "$enablement_link" || return 1
    fi
    systemctl --system daemon-reload || return 1
    rm -rf --one-file-system -- "$instance_dir" || return 1
    if [[ -n $link && -L $link && $(readlink -- "$link") == "$manager" ]]; then
        rm -- "$link" || return 1
    fi
    printf 'Removed %s.\n' "$instance_dir"
}

menu() {
    local answer
    while true; do
        printf '\nWave instance %s\n' "$instance_name"
        printf '1) Status\n2) Start\n3) Stop\n4) Restart\n5) Settings\n6) Panel logs\n7) Core logs\n8) Uninstall\n9) Update\n10) Revert\n11) Edit settings\n0) Exit\n'
        read -r -p 'Choose an action. ' answer || return 0
        case $answer in
            1) show_status ;;
            2) with_manager_lock change_service start ;;
            3) with_manager_lock change_service stop ;;
            4) with_manager_lock change_service restart ;;
            5) show_settings ;;
            6) show_panel_logs ;;
            7) "$backend" --local-core-logs ;;
            8) with_instance_tree_lock uninstall_wave; [[ -d $instance_dir ]] || return 0 ;;
            9) with_instance_tree_lock manage_release update ;;
            10) with_instance_tree_lock manage_release revert ;;
            11) with_manager_lock edit_settings ;;
            0|q|Q) return 0 ;;
            *) printf 'Choose a number from the menu.\n' ;;
        esac
    done
}

check_instance && read_service_unit || exit 1
if [[ ${1:-} == update || ${1:-} == revert ]]; then
    with_instance_tree_lock manage_release "$@"
    exit $?
fi
case $#:${1:-}:${2:-}:${3:-} in
    0:::) menu ;;
    1:status::) show_status ;;
    1:start::|1:stop::|1:restart::) with_manager_lock change_service "$1" ;;
    1:settings::) show_settings ;;
    1:edit-settings::) with_manager_lock edit_settings ;;
    2:logs:panel:|3:logs:panel:--follow) show_panel_logs "${3:-}" ;;
    2:logs:core:) "$backend" --local-core-logs ;;
    1:uninstall::) with_instance_tree_lock uninstall_wave ;;
    1:__run-service::) run_systemd_wave ;;
    *) usage "$instance_name" >&2; exit 2 ;;
esac

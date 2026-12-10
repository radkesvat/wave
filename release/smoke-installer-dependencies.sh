#!/usr/bin/env bash
set -euo pipefail

# Exercise the real installer preflight in an isolated PATH. No package manager,
# service, or download on the test host is invoked.
(( EUID == 0 )) || { echo 'Run the installer dependency smoke test as root.' >&2; exit 1; }
repo_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

run_case() {
    local name=$1 manager=$2 expected_calls=$3 expected_message=$4
    shift 4
    local bin=$work/$name/bin calls=$work/$name/calls output tool
    mkdir -p -- "$bin" "$work/$name/empty"
    : > "$calls"
    for tool in uname python3 realpath mktemp rm; do
        ln -s -- "$(command -v "$tool")" "$bin/$tool"
    done
    for tool in curl flock systemctl systemd-escape journalctl; do
        ln -s -- /bin/true "$bin/$tool"
    done
    if [[ $manager == present ]]; then
        ln -s -- /bin/true "$bin/unzip"
        manager=apt-get
    fi
    if [[ -n $manager ]]; then
        cat > "$bin/$manager" <<'STUB'
#!/bin/bash
printf '%s %s\n' "${0##*/}" "$*" >> "$CALLS"
if [[ ${FAIL_INSTALL:-0} == 1 ]]; then exit 1; fi
if [[ ${1:-} != update && ${NO_UNZIP:-0} != 1 ]]; then
    /bin/ln -s /bin/true "$FAKE_BIN/unzip"
fi
STUB
        chmod 0700 -- "$bin/$manager"
    fi
    if output=$(PATH="$bin" CALLS="$calls" FAKE_BIN="$bin" \
        FAIL_INSTALL="${FAIL_INSTALL:-0}" NO_UNZIP="${NO_UNZIP:-0}" \
        /bin/bash "$repo_dir/scripts/install.sh" --yes --version v0.0.23-beta \
        --from-dir "$work/$name/empty" "$@" 2>&1); then
        printf 'Unexpected successful installation (%s).\n' "$name" >&2
        exit 1
    fi
    if [[ $output != *"$expected_message"* || $(cat -- "$calls") != "$expected_calls" ]]; then
        printf 'Failed %s:\n%s\nPackage manager calls:\n%s\n' "$name" "$output" "$(cat -- "$calls")" >&2
        exit 1
    fi
    printf 'Passed: %s\n' "$name"
}

run_case installed present '' 'Could not read wave-'
run_case apt apt-get $'apt-get update\napt-get install -y --no-install-recommends unzip' 'Could not read wave-'
run_case dnf dnf 'dnf -y install unzip' 'Could not read wave-'
run_case yum yum 'yum -y install unzip' 'Could not read wave-'
run_case zypper zypper 'zypper --non-interactive install unzip' 'Could not read wave-'
run_case pacman pacman 'pacman -S --needed --noconfirm unzip' 'Could not read wave-'
run_case unsupported '' '' 'No supported package manager found.'
FAIL_INSTALL=1 run_case update-failure apt-get 'apt-get update' 'Could not install unzip.'
FAIL_INSTALL=1 run_case install-failure dnf 'dnf -y install unzip' 'Could not install unzip.'
NO_UNZIP=1 run_case missing-after-install dnf 'dnf -y install unzip' 'unzip is still unavailable on PATH.'
run_case prepare-release apt-get '' 'Could not read wave-' --prepare-release "$work"

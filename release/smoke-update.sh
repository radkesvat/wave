#!/usr/bin/env bash
set -euo pipefail

if (( $# != 2 )); then
    printf 'Run with systemd as root or a user with non-interactive sudo: smoke-update.sh RELEASE_ASSETS TAG\n' >&2
    exit 2
fi

fail() {
    printf 'Wave update smoke test: %s\n' "$*" >&2
    exit 1
}

assets=$(realpath -e -- "$1")
tag=$2
work_dir=$(mktemp -d)
work_dir=$(realpath -e -- "$work_dir")
admin=()
if (( EUID != 0 )); then
    admin=(sudo -n --)
fi
install_parent=$("${admin[@]}" mktemp -d -- /var/lib/.wave-update-smoke.XXXXXXXX)
"${admin[@]}" chmod 0755 -- "$install_parent"
suffix=${install_parent##*.}
name=wave-update-${suffix,,}
instance="$install_parent/$name"
unit="wave-instance-$(systemd-escape --path -- "$instance").service"
unit_file="/etc/systemd/system/$unit"
log="$work_dir/update.log"
archive_log="$work_dir/archives.log"
export XDG_BIN_HOME="$install_parent/bin"
"${admin[@]}" install -d -m 0755 -- "$XDG_BIN_HOME"
manager="$XDG_BIN_HOME/$name"

cleanup() {
    local result=$? archive
    if (( result != 0 )) && [[ -f $log ]]; then
        cat -- "$log" >&2
    fi
    if [[ -L $manager ]]; then
        if ! printf '%s\n' "$name" | "${admin[@]}" "$manager" uninstall; then
            result=1
        fi
    fi
    if [[ -f $unit_file ]]; then
        "${admin[@]}" systemctl disable --now -- "$unit" || result=1
        "${admin[@]}" rm -- "$unit_file" || result=1
        "${admin[@]}" systemctl daemon-reload || result=1
    fi
    if [[ -f $archive_log ]]; then
        while IFS= read -r archive; do
            if [[ $archive =~ ^/var/tmp/wave-backup\.[a-zA-Z0-9]+/backup\.zip$ ]] &&
                "${admin[@]}" test -O "$archive"; then
                "${admin[@]}" rm -- "$archive" || result=1
                "${admin[@]}" rmdir -- "${archive%/*}" || result=1
            fi
        done < <(sort -u -- "$archive_log")
    fi
    "${admin[@]}" rm -rf --one-file-system -- "$install_parent" || result=1
    rm -rf --one-file-system -- "$work_dir" || result=1
    exit "$result"
}
trap cleanup EXIT

port=$(python3 - <<'PY'
from socket import socket

with socket() as listener:
    listener.bind(("0.0.0.0", 0))
    print(listener.getsockname()[1])
PY
)
target=$(python3 - "$tag" <<'PY'
import re
import sys

major, minor, patch, channel = re.fullmatch(r"v(\d+)\.(\d+)\.(\d+)(-beta)?", sys.argv[1]).groups()
print(f"v{major}.{minor}.{int(patch) + 1}{channel or ''}")
PY
)

cat > "$work_dir/backend.c" <<'C'
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--version")) {
        puts(FIXTURE_VERSION);
        return 0;
    }
    if (geteuid() != 0) {
        fputs("The updated backend must start as root.\n", stderr);
        return 1;
    }
    if (FAIL_START) {
        fputs("Intentional smoke test startup failure.\n", stderr);
        return 1;
    }

    const char *ready_file = NULL;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--ready-file")) {
            ready_file = argv[i + 1];
        }
    }
    const struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(FIXTURE_PORT),
        .sin_addr = {.s_addr = htonl(INADDR_LOOPBACK)},
    };
    const int listener = socket(AF_INET, SOCK_STREAM, 0);
    const int reuse = 1;
    if (!ready_file || listener < 0 ||
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) ||
        bind(listener, (const struct sockaddr *)&address, sizeof(address)) ||
        listen(listener, 8)) {
        return 1;
    }
    FILE *ready = fopen(ready_file, "w");
    if (!ready) {
        return 1;
    }
    fprintf(ready, "%ld\nhttp://127.0.0.1:%d/\n", (long)getpid(), FIXTURE_PORT);
    if (fclose(ready)) {
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    const char response[] = "HTTP/1.1 200 OK\r\nContent-Length: 15\r\nConnection: close\r\n\r\nupdated fixture";
    for (;;) {
        const int client = accept(listener, NULL, NULL);
        if (client < 0) {
            return 1;
        }
        char request[256];
        if (read(client, request, sizeof(request)) > 0 &&
            write(client, response, sizeof(response) - 1) < 0) {
            close(client);
            continue;
        }
        close(client);
    }
}
C

original_asset="wave-$tag-linux-$(uname -m).zip"
target_asset="wave-$target-linux-$(uname -m).zip"

make_candidate() {
    local destination=$1 fail_start=$2
    mkdir -- "$destination"
    cc -std=c11 -Wall -Wextra -Werror -O2 \
        "-DFIXTURE_VERSION=\"${target#v}\"" "-DFIXTURE_PORT=$port" "-DFAIL_START=$fail_start" \
        "$work_dir/backend.c" -o "$destination/backend"
    python3 - "$assets/$original_asset" "$destination/$target_asset" "$destination/backend" <<'PY'
from pathlib import Path
from sys import argv
from zipfile import ZIP_DEFLATED, ZipFile

original, candidate, binary = map(Path, argv[1:])
with ZipFile(original) as source, ZipFile(candidate, "w", ZIP_DEFLATED) as target:
    for entry in source.infolist():
        content = binary.read_bytes() if entry.filename == "wave-backend" else source.read(entry)
        target.writestr(entry, content)
    target.writestr("site/update-smoke.txt", b"new release")
PY
    (cd -- "$destination" && sha256sum -- "$target_asset" > SHA256SUMS)
}

candidate="$work_dir/candidate"
invalid="$work_dir/invalid"
broken="$work_dir/broken"
make_candidate "$candidate" 0
make_candidate "$broken" 1
mkdir -- "$invalid"
cp -- "$candidate/$target_asset" "$candidate/SHA256SUMS" "$invalid/"
printf 'x' >> "$invalid/$target_asset"

bash "$assets/install.sh" --from-dir "$assets" --version "$tag" --yes \
    --path "$instance" --port "$port" >/dev/null

property() {
    systemctl --system show --value --property="$1" -- "$unit"
}

previous_pid=$(property MainPID)
[[ $previous_pid =~ ^[1-9][0-9]*$ ]]
cp -- "$unit_file" "$work_dir/original.service"
enabled_state=$(property UnitFileState)
link_target=$(readlink -- "$manager")
curl_local() {
    curl -q --fail --silent --show-error --noproxy '*' --max-time 5 "$@"
}
previous_page="http://127.0.0.1:$port/_wave-setup/base-path"
current_page="http://127.0.0.1:$port/"
curl_local "$previous_page" --output "$work_dir/original.html"

"${admin[@]}" mkdir -p -m 0700 -- "$instance/configs/Update fixture"
saved_file="$instance/configs/Update fixture/saved"
printf 'saved before update\n' | "${admin[@]}" tee "$saved_file" >/dev/null
"${admin[@]}" chmod 0600 -- "$saved_file"
"${admin[@]}" ln -s -- saved "${saved_file%/*}/alias"

remember_archives() {
    grep -oE '/var/tmp/wave-backup\.[a-zA-Z0-9]+/backup\.zip' "$log" >> "$archive_log" || :
}

update_wave() {
    local input=$1 confirmation=$2 result=0
    printf '%s\n' "$confirmation" | "${admin[@]}" "$manager" update --version "$target" --from-dir "$input" >"$log" 2>&1 || result=$?
    remember_archives
    return "$result"
}

check_identity() {
    local pid
    pid=$(property MainPID)
    [[ $pid =~ ^[1-9][0-9]*$ && $("${admin[@]}" stat -c '%u' -- "/proc/$pid") == 0 ]] \
        || fail 'The service is not running as root.'
    [[ $(property User) == root && $(property UnitFileState) == "$enabled_state" ]] \
        || fail 'The service registration changed.'
    [[ $(readlink -- "$manager") == "$link_target" ]] || fail 'The Wave command target changed.'
    cmp -- "$unit_file" "$work_dir/original.service"
}

if update_wave "$invalid" "$name"; then
    fail 'The updater accepted a package with the wrong checksum.'
fi
[[ $(property MainPID) == "$previous_pid" ]] || fail 'Checksum rejection interrupted Wave.'

update_wave "$candidate" '' || :
[[ $(property MainPID) == "$previous_pid" ]] || fail 'Canceling the update interrupted Wave.'
if "${admin[@]}" test -e "$instance/.wave-run/revert-archive"; then
    fail 'A refused update created a revert record.'
fi

if update_wave "$broken" "$name"; then
    fail 'An update that failed to start was reported as successful.'
fi
check_identity
curl_local "$previous_page" --output "$work_dir/recovered.html"
cmp -- "$work_dir/original.html" "$work_dir/recovered.html"
[[ $("${admin[@]}" "$instance/wave-backend" --version) == "${tag#v}" ]] \
    || fail 'A failed update left its backend installed.'
[[ $("${admin[@]}" cat -- "$saved_file") == 'saved before update' ]] || fail 'A failed update changed the workspace.'

update_wave "$candidate" "$name"
check_identity
[[ $("${admin[@]}" "$instance/wave-backend" --version) == "${target#v}" ]] || fail 'The update kept the old backend.'
[[ $(curl_local "$current_page") == 'updated fixture' ]] || fail 'The new panel did not accept connections.'
[[ $("${admin[@]}" cat -- "$instance/site/update-smoke.txt") == 'new release' ]] || fail 'The update kept the old site.'
[[ $("${admin[@]}" cat -- "$saved_file") == 'saved before update' && \
    $("${admin[@]}" readlink -- "${saved_file%/*}/alias") == saved ]] \
    || fail 'The update lost workspace files or a symlink.'
[[ $("${admin[@]}" stat -c '%u:%a' -- "$saved_file") == 0:600 ]] || fail 'The update changed workspace file permissions.'

recovery=$("${admin[@]}" cat -- "$instance/.wave-run/revert-archive")
[[ $recovery =~ ^/var/tmp/wave-backup\.[a-zA-Z0-9]+/backup\.zip$ ]] || fail 'The updater did not retain its recovery ZIP.'
printf '%s\n' "$recovery" >> "$archive_log"
[[ $("${admin[@]}" stat -c '%u:%a' -- "${recovery%/*}") == 0:700 && \
   $("${admin[@]}" stat -c '%u:%a' -- "$recovery") == 0:600 ]] || fail 'Recovery ZIP permissions are unsafe.'
"${admin[@]}" python3 - "$recovery" "$unit_file" "$manager" <<'PY'
from pathlib import Path
from sys import argv
from tarfile import open as open_tar
from zipfile import ZipFile

with ZipFile(argv[1]) as archive:
    assert {"metadata.json", "instance.tar", "service.tar"} <= set(archive.namelist())
    assert archive.testzip() is None
    with open_tar(fileobj=archive.open("instance.tar"), mode="r|") as snapshot:
        assert any(item.name.endswith("/configs/Update fixture/saved") for item in snapshot)
    with open_tar(fileobj=archive.open("service.tar"), mode="r|") as snapshot:
        files = {item.name.removeprefix("./").lstrip("/") for item in snapshot}
    assert {str(Path(path)).lstrip("/") for path in argv[2:]} <= files
PY

printf 'edited while checking the update\n' | "${admin[@]}" tee "$saved_file" >/dev/null
updated_pid=$(property MainPID)
printf '\n' | "${admin[@]}" "$manager" revert >"$log" 2>&1 || :
[[ $(property MainPID) == "$updated_pid" ]] || fail 'Canceling the revert interrupted Wave.'
printf '%s\n' "$name" | "${admin[@]}" "$manager" revert >"$log" 2>&1
check_identity
curl_local "$previous_page" --output "$work_dir/reverted.html"
cmp -- "$work_dir/original.html" "$work_dir/reverted.html"
[[ $("${admin[@]}" "$instance/wave-backend" --version) == "${tag#v}" ]] || fail 'Revert kept the newer backend.'
[[ $("${admin[@]}" cat -- "$saved_file") == 'saved before update' && \
    $("${admin[@]}" readlink -- "${saved_file%/*}/alias") == saved ]] \
    || fail 'Revert did not restore the pre-update workspace.'
[[ $("${admin[@]}" stat -c '%u:%a' -- "$saved_file") == 0:600 ]] || fail 'Revert changed workspace file permissions.'
printf 'Wave update and revert smoke test passed.\n'

#!/usr/bin/env python3
"""Create and restore a Wave release recovery ZIP."""

import argparse
import ctypes
import fcntl
import hashlib
import json
import os
import re
import secrets
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import zipfile
import zlib


TAR_OPTIONS = ("--numeric-owner", "--acls", "--xattrs")
MEMBERS = {"metadata.json", "instance.tar", "service.tar"}
CHUNK_SIZE = 1024 * 1024
METADATA_LIMIT = 16 * 1024


def absolute_path(value):
    if not os.path.isabs(value) or ".." in Path(value).parts:
        raise argparse.ArgumentTypeError("An absolute path without parent components is required.")
    return Path(value)


def owned_directory(path):
    info = path.lstat()
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.geteuid() or info.st_mode & 0o022:
        raise ValueError(f"Unsafe Wave directory: {path}.")


def identify(instance, unit_file):
    return {"format": 1, "instance": str(instance), "unit_file": str(unit_file)}


def verify(archive):
    names = archive.namelist()
    if len(names) != len(MEMBERS) or set(names) != MEMBERS:
        raise ValueError("The recovery ZIP has unexpected entries.")
    if archive.getinfo("metadata.json").file_size > METADATA_LIMIT:
        raise ValueError("The recovery ZIP metadata is too large.")
    bad_entry = archive.testzip()
    if bad_entry is not None:
        raise ValueError(f"The recovery ZIP failed its integrity check for {bad_entry}.")


def tar_environment():
    # An inherited TAR_OPTIONS can change the archive traversal or extraction.
    environment = os.environ.copy()
    environment.pop("TAR_OPTIONS", None)
    return environment


def write_tar(archive, name, directory, options, paths):
    command = ["/usr/bin/tar", *TAR_OPTIONS, *options, "-C", directory, "-cf", "-", "--", *paths]
    with archive.open(name, "w", force_zip64=True) as entry:
        with subprocess.Popen(command, stdout=subprocess.PIPE, env=tar_environment()) as tar:
            try:
                shutil.copyfileobj(tar.stdout, entry, CHUNK_SIZE)
            except BaseException:
                tar.kill()
                raise
            if tar.wait() != 0:
                raise ValueError(f"Could not archive {name}.")


def create_backup(destination, instance, unit_file, command_link, extra_files):
    owned_directory(instance)
    if destination.parent.resolve(strict=True).is_relative_to(instance.resolve(strict=True)):
        raise ValueError("Keep the recovery ZIP outside the Wave instance.")
    service_files = [unit_file, command_link, *extra_files]
    metadata = identify(instance, unit_file)
    metadata["command_link"] = str(command_link)
    metadata["service_files"] = list(map(str, service_files))

    handle, temporary_path = tempfile.mkstemp(prefix=".wave-recovery-", dir=destination.parent)
    try:
        with os.fdopen(handle, "w+b") as backup:
            with zipfile.ZipFile(backup, "w", compression=zipfile.ZIP_DEFLATED) as archive:
                archive.writestr("metadata.json", json.dumps(metadata) + "\n")
                write_tar(archive, "instance.tar", instance, ("--one-file-system", "--sparse"), ["."])
                relative_files = list(dict.fromkeys(str(path.relative_to("/")) for path in service_files))
                write_tar(archive, "service.tar", "/", ("--no-recursion",), relative_files)
            with zipfile.ZipFile(backup) as archive:
                verify(archive)
            os.fsync(backup.fileno())
        os.link(temporary_path, destination)
        directory = os.open(destination.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    finally:
        os.unlink(temporary_path)


def extract_instance(archive, stage):
    command = ["/usr/bin/tar", *TAR_OPTIONS, "--same-owner", "--same-permissions", "-C", stage, "-xf", "-"]
    with archive.open("instance.tar") as entry:
        with subprocess.Popen(command, stdin=subprocess.PIPE, env=tar_environment()) as tar:
            try:
                shutil.copyfileobj(entry, tar.stdin, CHUNK_SIZE)
                tar.stdin.close()
            except BaseException:
                tar.kill()
                raise
            if tar.wait() != 0:
                raise ValueError("Could not restore the Wave instance from the recovery ZIP.")


def restore_backup(source, instance, unit_file, stage):
    owned_directory(stage)
    if any(stage.iterdir()):
        raise ValueError("The Wave restore staging directory must be empty.")
    handle = os.open(source, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(handle, "rb") as backup:
        info = os.fstat(backup.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.geteuid() or info.st_mode & 0o077:
            raise ValueError("The recovery ZIP must be a private file owned by this account.")
        with zipfile.ZipFile(backup) as archive:
            verify(archive)
            metadata = json.loads(archive.read("metadata.json"))
            identity = identify(instance, unit_file)
            if not isinstance(metadata, dict) or any(metadata.get(key) != value for key, value in identity.items()):
                raise ValueError("The recovery ZIP belongs to a different Wave instance.")
            extract_instance(archive, stage)


def exchange_paths(first, second):
    # Linux renameat2 exchanges two entries in one filesystem transaction.
    try:
        renameat2 = ctypes.CDLL(None, use_errno=True).renameat2
    except AttributeError as error:
        raise ValueError("The Linux C library does not support atomic directory exchange.") from error
    renameat2.argtypes = (ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_uint)
    renameat2.restype = ctypes.c_int
    at_fdcwd = -100
    rename_exchange = 2
    if renameat2(at_fdcwd, os.fsencode(first), at_fdcwd, os.fsencode(second), rename_exchange) != 0:
        error = ctypes.get_errno()
        raise OSError(error, f"Could not exchange Wave directories: {os.strerror(error)}")



# Configuration storage format v1. Keep this subcommand in the existing
# update-archive payload: the <=0.0.23 updater only installs known helpers.
STORAGE_ID = re.compile(r"cfg-[0-9a-f]{32}\Z")
MIGRATION_JOURNAL = ".config-storage-migration.json"
MIGRATION_MARKER = "config-storage-v1"


def release_numbers(value):
    match = re.fullmatch(r"v?(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-beta)?", value)
    if not match:
        raise ValueError(f"Invalid Wave version: {value!r}.")
    return tuple(map(int, match.groups()))


def read_private_text(path):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    with os.fdopen(fd, "r", encoding="utf-8", newline="") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.geteuid() or info.st_mode & 0o022:
            raise ValueError(f"Unsafe Wave file: {path}.")
        return stream.read()


def unique_object(items):
    result = {}
    for key, value in items:
        if key in result:
            raise ValueError("Duplicate JSON key.")
        result[key] = value
    return result


def read_json_document(text, path):
    def invalid_number(_):
        raise ValueError("Non-finite JSON number.")
    try:
        value = json.loads(text.removeprefix("\ufeff"), object_pairs_hook=unique_object, parse_constant=invalid_number)
    except (ValueError, RecursionError) as error:
        raise ValueError(f"Cannot migrate invalid JSON in {path}.") from error
    if not isinstance(value, dict):
        raise ValueError(f"Expected a JSON object in {path}.")
    return value


def json_text(value):
    return json.dumps(value, ensure_ascii=False, allow_nan=False, indent=2) + "\n"


def text_digest(text):
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def sync_directory(path):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def atomic_text(path, text):
    fd, temporary = tempfile.mkstemp(prefix=".wave-migrate-", dir=path.parent)
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="") as stream:
            stream.write(text)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
        sync_directory(path.parent)
    finally:
        if os.path.lexists(temporary):
            os.unlink(temporary)


def safe_storage_component(name):
    return (isinstance(name, str) and 0 < len(name.encode("utf-8")) <= 64
            and name not in (".", "..") and name == name.strip(" ")
            and not any(ch in "/\\" or ord(ch) < 32 or ord(ch) == 127 for ch in name))


def source_version_from_recovery(archive_path, runtime_instance):
    # The legacy updater already created and checked this private recovery ZIP.
    owned_directory(archive_path.parent)
    if stat.S_IMODE(archive_path.parent.lstat().st_mode) != 0o700:
        raise ValueError("The recovery ZIP directory is not private.")
    fd = os.open(archive_path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.geteuid() or info.st_mode & 0o077:
            raise ValueError("The recovery ZIP is not a private Wave file.")
        with zipfile.ZipFile(stream) as archive:
            if set(archive.namelist()) != MEMBERS or len(archive.namelist()) != len(MEMBERS):
                raise ValueError("Unexpected recovery ZIP entries.")
            if archive.getinfo("metadata.json").file_size > METADATA_LIMIT:
                raise ValueError("The recovery ZIP metadata is too large.")
            metadata = json.loads(archive.read("metadata.json"))
            if metadata.get("instance") != str(runtime_instance):
                raise ValueError("The recovery ZIP belongs to another instance.")
            with archive.open("instance.tar") as entries:
                with tarfile.open(fileobj=entries, mode="r|*") as snapshot:
                    for member in snapshot:
                        if member.name not in ("./SOURCE.txt", "SOURCE.txt"):
                            continue
                        if not member.isfile() or member.size > 4096:
                            break
                        with snapshot.extractfile(member) as source:
                            first = source.readline().decode("utf-8")
                        match = re.match(r"Wave (v[0-9]+\.[0-9]+\.[0-9]+(?:-beta)?) for Linux ", first)
                        if match:
                            return match[1]
                        break
    raise ValueError("Could not identify the pre-update Wave release in the recovery ZIP.")


def remap_path(value, names, runtime_instance):
    for old, new in names.items():
        for prefix in ("configs/", "./configs/", str(runtime_instance / "configs") + "/"):
            before, after = prefix + old, prefix + new
            if value == before or value.startswith(before + "/"):
                return after + value[len(before):]
    return value


def remap_json_paths(value, names, runtime_instance, path_value=False):
    # Only rewrite path-bearing properties. Names, credentials and arbitrary
    # metadata are not file paths merely because they contain an old label.
    if isinstance(value, dict):
        for key, child in value.items():
            normalized = key.lower().replace("_", "-")
            is_path = (normalized in ("path", "file", "database", "certificate-chain", "private-key")
                       or normalized.endswith(("-path", "-file", "-directory", "-dir", "-paths", "-files")))
            value[key] = remap_json_paths(child, names, runtime_instance, is_path)
    elif isinstance(value, list):
        return [remap_json_paths(child, names, runtime_instance, path_value) for child in value]
    elif isinstance(value, str) and path_value:
        return remap_path(value, names, runtime_instance)
    return value


def rewrite_graph(text, path, names, runtime_instance):
    graph = read_json_document(text, path)
    if not isinstance(graph.get("nodes"), list) or not isinstance(graph.get("name"), str):
        raise ValueError(f"Invalid configuration name or nodes array in {path}.")
    before = json_text(graph)
    remap_json_paths(graph, names, runtime_instance)
    after = json_text(graph)
    return text if before == after else after


def migration_file(filename, before, after):
    return {"file": filename, "before": text_digest(before), "after": after}


def plan_config_migration(instance, runtime_instance):
    database_path = instance / "wave-db.json"
    database_text = read_private_text(database_path)
    database = read_json_document(database_text, database_path)
    rows = database.get("core_configs", [])
    if not isinstance(rows, list) or len(rows) > 64:
        raise ValueError("Invalid core_configs registry in wave-db.json.")
    root = instance / "configs"
    if os.path.lexists(root):
        owned_directory(root)
    if os.path.lexists(root / ".wave-draft-apply.json"):
        raise ValueError("Resolve the pending WaterWall draft recovery before upgrading.")
    if os.path.lexists(instance / ".wave-restore"):
        raise ValueError("Finish the pending workspace restore before upgrading.")
    if rows:
        owned_directory(root)

    names = {}
    ids = set()
    for row in rows:
        if not isinstance(row, dict):
            raise ValueError("Invalid configuration registry row.")
        old, identifier = row.get("name"), row.get("id")
        if (not safe_storage_component(old) or old in names or type(identifier) is not int
                or not 0 < identifier < 2147483647 or identifier in ids
                or type(row.get("enabled")) is not bool):
            raise ValueError("Invalid or duplicate configuration registry row.")
        ids.add(identifier)
        owned_directory(root / old)
        new = "cfg-" + secrets.token_hex(16)
        while os.path.lexists(root / new) or new in names.values():
            new = "cfg-" + secrets.token_hex(16)
        names[old] = new

    moves = []
    revisions = {}
    for row in rows:
        old = row["name"]
        new = names[old]
        directory = root / old
        config_path = directory / "config.json"
        config = read_private_text(config_path)
        updated = rewrite_graph(config, config_path, names, runtime_instance)
        if len(updated.encode("utf-8")) > 5 * 1024 * 1024:
            raise ValueError(f"Configuration exceeds Wave's launch size limit: {config_path}.")
        files = [migration_file("config.json", config, updated)]
        revisions[(row["id"], old)] = (text_digest(config), text_digest(updated))
        draft_path = directory / ".wave-draft.json"
        if os.path.lexists(draft_path):
            original = read_private_text(draft_path)
            draft = read_json_document(original, draft_path)
            if set(draft) != {"base_revision", "config"} or not isinstance(draft["config"], str):
                raise ValueError(f"Invalid saved draft in {draft_path}.")
            if not isinstance(draft["base_revision"], str) or not re.fullmatch(r"[a-f0-9]{64}", draft["base_revision"]):
                raise ValueError(f"Invalid draft base revision in {draft_path}.")
            draft["config"] = rewrite_graph(draft["config"], draft_path, names, runtime_instance)
            if len(draft["config"].encode("utf-8")) > 256 * 1024:
                raise ValueError(f"Draft exceeds Wave's editing size limit: {draft_path}.")
            if draft["base_revision"] == text_digest(config):
                draft["base_revision"] = text_digest(updated)
            # Do not silently rebase a stale draft.
            files.append(migration_file(".wave-draft.json", original, json_text(draft)))

        # Rename rather than copy, preserving auxiliary files and permissions.
        # Retarget symlinks within registered directories without following them.
        links = []
        for parent, directories, filenames in os.walk(directory, followlinks=False):
            for entry in directories + filenames:
                path = Path(parent) / entry
                if not path.is_symlink():
                    continue
                relative = path.relative_to(directory)
                target = os.readlink(path)
                old_parent = runtime_instance / "configs" / old / relative.parent
                new_parent = runtime_instance / "configs" / new / relative.parent
                absolute_target = os.path.normpath(os.path.join(old_parent, target))
                mapped = remap_path(absolute_target, names, runtime_instance)
                replacement = mapped if os.path.isabs(target) else os.path.relpath(mapped, new_parent)
                if replacement != target:
                    links.append({"path": relative.as_posix(), "before": target, "after": replacement})
        moves.append({"old": old, "new": new, "files": files, "links": links})
        row["name"] = new

    # Preserve the last successful launch only if it still matched the old
    # config bytes. A stale record must remain stale after migration.
    resume = database.get("core_reboot_resume")
    if isinstance(resume, dict) and isinstance(resume.get("launch"), dict):
        launch = resume["launch"]
        for entry in launch.get("configs", []):
            if not isinstance(entry, dict):
                continue
            key = (entry.get("id"), entry.get("name"))
            if key in revisions:
                before, after = revisions[key]
                entry["name"] = names[key[1]]
                if entry.get("revision") == before:
                    entry["revision"] = after
    remap_json_paths(database, names, runtime_instance)
    return {"format": 1, "instance": str(runtime_instance), "moves": moves,
            "database": migration_file("wave-db.json", database_text, json_text(database))}


def apply_migration_file(path, record):
    current = read_private_text(path)
    if current == record["after"]:
        return
    if text_digest(current) != record["before"]:
        raise ValueError(f"File changed after planning the migration: {path}.")
    atomic_text(path, record["after"])


def apply_config_migration(instance, runtime_instance, plan):
    if plan.get("format") != 1 or plan.get("instance") != str(runtime_instance):
        raise ValueError("Invalid configuration storage migration journal.")
    root = instance / "configs"
    database = plan["database"]
    current = read_private_text(instance / "wave-db.json")
    if current != database["after"] and text_digest(current) != database["before"]:
        raise ValueError("wave-db.json changed after planning the migration.")
    for move in plan["moves"]:
        old, new = move["old"], move["new"]
        if not safe_storage_component(old) or not isinstance(new, str) or not STORAGE_ID.fullmatch(new) or old == new:
            raise ValueError("Invalid migration directory identifier.")
        owned_directory(root)
        source, destination = root / old, root / new
        if os.path.lexists(source):
            owned_directory(source)
            if os.path.lexists(destination):
                raise ValueError(f"Migration destination already exists: {destination}.")
            os.rename(source, destination)
            sync_directory(root)
        owned_directory(destination)
        for record in move["files"]:
            if record["file"] not in ("config.json", ".wave-draft.json"):
                raise ValueError("Invalid migration file name.")
            apply_migration_file(destination / record["file"], record)
        for link in move["links"]:
            relative = Path(link["path"])
            if relative.is_absolute() or ".." in relative.parts or not relative.parts:
                raise ValueError("Invalid migration symlink path.")
            path = destination / relative
            parent = path.parent
            while parent != destination:
                owned_directory(parent)
                parent = parent.parent
            target = os.readlink(path)
            if target == link["after"]:
                continue
            if target != link["before"]:
                raise ValueError(f"Symlink changed after planning the migration: {path}.")
            temporary = path.with_name(".wave-migrate-" + secrets.token_hex(8))
            try:
                os.symlink(link["after"], temporary)
                os.replace(temporary, path)
                sync_directory(path.parent)
            finally:
                if os.path.lexists(temporary):
                    os.unlink(temporary)
    # Commit the registry last; a killed migration is resumable.
    apply_migration_file(instance / "wave-db.json", database)


def migrate_config_directories(instance, runtime_instance):
    journal = instance / ".wave-run" / MIGRATION_JOURNAL
    if os.path.lexists(journal):
        plan = read_json_document(read_private_text(journal), journal)
    else:
        plan = plan_config_migration(instance, runtime_instance)
        atomic_text(journal, json_text(plan))
    apply_config_migration(instance, runtime_instance, plan)
    print(f"Configuration storage migration complete ({len(plan['moves'])} configs).", flush=True)


def seed_json_recovery(instance, _runtime_instance):
    # Copy the exact committed bytes, after any directory and path rewrites.
    # Do not rotate WaterWall's own previous-generation recovery files.
    panel = instance / "wave-db.json"
    text = read_private_text(panel)
    rows = read_json_document(text, panel).get("core_configs", [])
    if not isinstance(rows, list) or len(rows) > 64:
        raise ValueError("Invalid core_configs registry in wave-db.json.")
    root = instance / "configs"
    if rows:
        owned_directory(root)
    if os.path.lexists(instance / ".wave-restore") or os.path.lexists(root / ".wave-draft-apply.json"):
        raise ValueError("Finish the pending workspace or draft recovery before upgrading.")

    def seed(path, contents):
        if os.path.lexists(path.with_name(path.name + ".pending")):
            raise ValueError(f"Unfinished recovery write for {path}.")
        if os.path.lexists(path):
            info = path.lstat()
            if (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1
                    or stat.S_IMODE(info.st_mode) != 0o600 or read_private_text(path) != contents):
                raise ValueError(f"Existing recovery file conflicts with the saved data: {path}.")
            return
        atomic_text(path, contents)

    for row in rows:
        if not isinstance(row, dict) or not safe_storage_component(row.get("name")):
            raise ValueError("Invalid configuration registry row.")
        directory = root / row["name"]
        owned_directory(directory)
        path = directory / "config.json"
        graph = read_private_text(path)
        if not isinstance(read_json_document(graph, path).get("nodes"), list):
            raise ValueError(f"Expected a nodes array in {path}.")
        seed(directory / ".wave-config.json.backup", graph)
    seed(instance / "wave-db.json.backup", text)


# First release with each format (beta included), completion marker, step.
# Older updaters only install known helpers and may invoke this by its old name.
MIGRATIONS = (
    ((0, 0, 24), MIGRATION_MARKER, migrate_config_directories),
    ((0, 0, 26), "json-recovery-v1", seed_json_recovery),
)


def migrate_config_storage(instance, target, source=None, recovery=None, runtime_instance=None):
    target_version = release_numbers(target)
    runtime_instance = runtime_instance or instance
    owned_directory(instance)
    state = instance / ".wave-run"
    owned_directory(state)
    fd = os.open(instance, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise ValueError("Stop Wave before migrating its configuration storage.") from error
        for introduced, name, migrate in MIGRATIONS:
            if introduced > target_version:
                break
            marker = state / name
            journal = state / MIGRATION_JOURNAL
            if os.path.lexists(marker):
                if read_private_text(marker) != "1\n":
                    raise ValueError(f"Invalid migration marker: {marker}.")
            else:
                # Read a legacy updater's ZIP only if a step is pending. The ZIP
                # may have aged out by the time the service is restarted later.
                if source is None:
                    source = source_version_from_recovery(recovery, runtime_instance)
                if release_numbers(source) < introduced:
                    print(f"Migrating Wave {name} ({source} -> {target}).", flush=True)
                    migrate(instance, runtime_instance)
                elif name == MIGRATION_MARKER and os.path.lexists(journal):
                    raise ValueError("A previous configuration storage migration still needs attention.")
                atomic_text(marker, "1\n")
            if name == MIGRATION_MARKER and os.path.lexists(journal):
                read_private_text(journal)
                journal.unlink()
                sync_directory(state)
    finally:
        os.close(fd)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    create = commands.add_parser("create")
    restore = commands.add_parser("restore")
    for command in (create, restore):
        command.add_argument("zip", type=absolute_path)
        command.add_argument("instance", type=absolute_path)
        command.add_argument("unit_file", type=absolute_path)
    create.add_argument("command_link", type=absolute_path)
    create.add_argument("extra_files", type=absolute_path, nargs="*")
    restore.add_argument("stage", type=absolute_path)
    exchange = commands.add_parser("exchange")
    exchange.add_argument("first", type=absolute_path)
    exchange.add_argument("second", type=absolute_path)
    migrate = commands.add_parser("migrate-config-storage")
    migrate.add_argument("instance", type=absolute_path)
    migrate.add_argument("target")
    migrate.add_argument("--runtime-instance", type=absolute_path)
    previous = migrate.add_mutually_exclusive_group(required=True)
    previous.add_argument("--from-version")
    previous.add_argument("--recovery-zip", type=absolute_path)
    args = parser.parse_args()
    try:
        if args.command == "migrate-config-storage":
            migrate_config_storage(args.instance, args.target, args.from_version,
                                   args.recovery_zip, args.runtime_instance)
        elif args.command == "create":
            create_backup(args.zip, args.instance, args.unit_file, args.command_link, args.extra_files)
        elif args.command == "restore":
            restore_backup(args.zip, args.instance, args.unit_file, args.stage)
        else:
            exchange_paths(args.first, args.second)
    except (EOFError, OSError, ValueError, RuntimeError, KeyError, TypeError,
            tarfile.TarError, zipfile.BadZipFile, zlib.error) as error:
        prefix = "Wave configuration migration" if args.command == "migrate-config-storage" else "Wave recovery"
        print(f"{prefix}: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

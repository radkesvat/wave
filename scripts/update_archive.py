#!/usr/bin/env python3
"""Create and restore a Wave release recovery ZIP."""

import argparse
import ctypes
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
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
    args = parser.parse_args()
    try:
        if args.command == "create":
            create_backup(args.zip, args.instance, args.unit_file, args.command_link, args.extra_files)
        elif args.command == "restore":
            restore_backup(args.zip, args.instance, args.unit_file, args.stage)
        else:
            exchange_paths(args.first, args.second)
    except (EOFError, OSError, ValueError, RuntimeError, zipfile.BadZipFile, zlib.error) as error:
        print(f"Wave recovery: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

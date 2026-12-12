#!/usr/bin/env python3
# Exercise the exact packaged migration helper on disposable, private fixtures.
import fcntl
import hashlib
import io
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "update_archive.py"
HELPER = runpy.run_path(str(SCRIPT))
STORAGE_ID = HELPER["STORAGE_ID"]
MARKER = HELPER["MIGRATION_MARKER"]
JOURNAL = HELPER["MIGRATION_JOURNAL"]


def write(path, content):
    path.write_text(content, encoding="utf-8")
    path.chmod(0o600)


def dump(value):
    return json.dumps(value, ensure_ascii=False) + "\n"


def digest(value):
    return hashlib.sha256(value.encode("utf-8")).hexdigest()


class MigrationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="wave-config-migration-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.instance = self.root / "instance"
        self.instance.mkdir(mode=0o700)
        self.state = self.instance / ".wave-run"
        self.state.mkdir(mode=0o700)
        self.configs = self.instance / "configs"
        self.configs.mkdir(mode=0o700)
        self.runtime = Path("/opt/wave")
        self.db = self.instance / "wave-db.json"
        self.first = "Old gateway"
        self.second = "Other profile"
        self.bytes = b'{"users":[{"id":9007199254740993,"password":"fixture"}]}\n'
        self.graph = {
            "name": "User-visible / gateway", "author": "Preserve metadata",
            "commits": [{"message": "Do not discard"}],
            "config-version": 3, "custom": {"number": 18446744073709551615},
            "nodes": [{"name": "auth", "type": "AuthenticationServer", "settings": {
                "db-path": f"configs/{self.first}/users.json",
                "cert-file": f"/opt/wave/configs/{self.second}/certificate.pem",
                "password": f"configs/{self.first}/not-a-path",
            }}],
        }
        self.original = dump(self.graph)
        self.other = dump({"name": "Second logical name", "nodes": []})
        for label, graph in ((self.first, self.original), (self.second, self.other)):
            directory = self.configs / label
            directory.mkdir(mode=0o700)
            write(directory / "config.json", graph)
            (directory / "users.json").write_bytes(self.bytes)
            (directory / "users.json").chmod(0o600)
            write(directory / "notes.txt", "auxiliary")
        (self.configs / self.first / "local-link").symlink_to("users.json")
        (self.configs / self.first / "peer-link").symlink_to(f"../{self.second}/notes.txt")
        (self.configs / self.first / "absolute-link").symlink_to(f"/opt/wave/configs/{self.second}/notes.txt")
        self.orphan = self.configs / "Unregistered"
        self.orphan.mkdir(mode=0o700)
        write(self.orphan / "notes.txt", "orphan")
        self.draft = {**self.graph, "name": "Proposed rename"}
        write(self.configs / self.first / ".wave-draft.json", dump({
            "base_revision": digest(self.original), "config": dump(self.draft)}))
        write(self.configs / self.second / ".wave-draft.json", dump({
            "base_revision": "a" * 64, "config": self.other}))
        self.original_db = dump({
            "core_configs": [{"id": 7, "name": self.first, "enabled": True},
                             {"id": 9, "name": self.second, "enabled": False}],
            "core_settings": {"dns": {"hosts-path": f"./configs/{self.second}/hosts"}},
            "core_reboot_resume": {"enabled": True, "launch": {
                "settings": {"misc": {"libs-path": f"configs/{self.first}/libs"}},
                "configs": [{"id": 7, "name": self.first, "revision": digest(self.original)},
                            {"id": 9, "name": self.second, "revision": "b" * 64}]}},
        })
        write(self.db, self.original_db)

    def invoke(self, source="v0.0.23-beta", target="v0.0.24-beta", *extra):
        return subprocess.run(
            [sys.executable, "-I", str(SCRIPT), "migrate-config-storage",
             str(self.instance), target, "--from-version", source,
             "--runtime-instance", str(self.runtime), *extra],
            capture_output=True, text=True, timeout=15)

    def assert_original(self):
        self.assertEqual(self.db.read_text(), self.original_db)
        self.assertTrue((self.configs / self.first).is_dir())
        self.assertTrue((self.configs / self.second).is_dir())
        self.assertFalse((self.state / MARKER).exists())

    def assert_migrated(self):
        database = json.loads(self.db.read_text())
        first, second = [row["name"] for row in database["core_configs"]]
        self.assertTrue(STORAGE_ID.fullmatch(first))
        self.assertTrue(STORAGE_ID.fullmatch(second))
        self.assertNotEqual(first, second)
        self.assertEqual([(row["id"], row["enabled"]) for row in database["core_configs"]],
                         [(7, True), (9, False)])
        self.assertFalse((self.configs / self.first).exists())
        self.assertFalse((self.configs / self.second).exists())
        self.assertEqual((self.orphan / "notes.txt").read_text(), "orphan")
        saved = self.configs / first / "config.json"
        graph = json.loads(saved.read_text())
        expected = json.loads(self.original)
        expected["nodes"][0]["settings"]["db-path"] = f"configs/{first}/users.json"
        expected["nodes"][0]["settings"]["cert-file"] = f"/opt/wave/configs/{second}/certificate.pem"
        self.assertEqual(graph, expected)
        for key in (first, second):
            self.assertEqual((self.configs / key / "users.json").read_bytes(), self.bytes)
            self.assertEqual((self.configs / key / "users.json").stat().st_mode & 0o777, 0o600)
            self.assertEqual((self.configs / key / "notes.txt").read_text(), "auxiliary")
        self.assertEqual(os.readlink(self.configs / first / "local-link"), "users.json")
        self.assertEqual(os.readlink(self.configs / first / "peer-link"), f"../{second}/notes.txt")
        self.assertEqual(os.readlink(self.configs / first / "absolute-link"), f"/opt/wave/configs/{second}/notes.txt")
        draft = json.loads((self.configs / first / ".wave-draft.json").read_text())
        self.assertEqual(draft["base_revision"], digest(saved.read_text()))
        self.assertEqual(json.loads(draft["config"]), {**expected, "name": "Proposed rename"})
        stale = json.loads((self.configs / second / ".wave-draft.json").read_text())
        self.assertEqual(stale["base_revision"], "a" * 64)
        resume = database["core_reboot_resume"]["launch"]
        self.assertEqual(resume["configs"], [
            {"id": 7, "name": first, "revision": digest(saved.read_text())},
            {"id": 9, "name": second, "revision": "b" * 64}])
        self.assertEqual(resume["settings"]["misc"]["libs-path"], f"configs/{first}/libs")
        self.assertEqual(database["core_settings"]["dns"]["hosts-path"], f"./configs/{second}/hosts")
        self.assertEqual((self.state / MARKER).read_text(), "1\n")
        self.assertFalse((self.state / JOURNAL).exists())
        return first, second

    def test_cross_boundary_and_idempotent_retry(self):
        result = self.invoke()
        self.assertEqual(result.returncode, 0, result.stderr)
        keys = self.assert_migrated()
        result = self.invoke()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.assert_migrated(), keys)

    def assert_recovery_copies(self):
        copies = [(self.db, self.instance / "wave-db.json.backup")]
        for row in json.loads(self.db.read_bytes())["core_configs"]:
            folder = self.configs / row["name"]
            copies.append((folder / "config.json", folder / ".wave-config.json.backup"))
            self.assertFalse((folder / "users.json.backup").exists())
        for primary, copy in copies:
            self.assertEqual(copy.read_bytes(), primary.read_bytes())
            self.assertEqual(copy.stat().st_mode & 0o777, 0o600)
            self.assertFalse(copy.samefile(primary))
        self.assertEqual((self.state / "json-recovery-v1").read_text(), "1\n")

    def test_skip_releases_seeds_final_paths_only_once(self):
        result = self.invoke("v0.0.12-beta", "v0.0.26-beta")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertLess(result.stdout.index("config-storage-v1"), result.stdout.index("json-recovery-v1"))
        keys = self.assert_migrated()
        self.assert_recovery_copies()
        stamp = (self.instance / "wave-db.json.backup").stat().st_ino
        retry = self.invoke("v0.0.12-beta", "v0.0.26-beta")
        self.assertEqual(retry.returncode, 0, retry.stderr)
        self.assertEqual(retry.stdout, "")
        self.assertEqual(self.assert_migrated(), keys)
        self.assertEqual((self.instance / "wave-db.json.backup").stat().st_ino, stamp)

    def test_published_version_preserves_bytes_and_does_not_repeat_old_step(self):
        self.assertEqual(self.invoke().returncode, 0)
        keys = self.assert_migrated()
        # A fresh install of the published release may lack the first marker.
        (self.state / MARKER).unlink()
        # A leading BOM and CRLF are accepted by the existing JSON reader.
        for path in (self.db, self.configs / keys[1] / "config.json"):
            path.write_bytes(b"\xef\xbb\xbf" + path.read_bytes().replace(b"\n", b"\r\n"))
        before = self.db.read_bytes()
        result = self.invoke("v0.0.25-beta", "v0.0.26-beta")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("config-storage-v1", result.stdout)
        self.assertEqual(self.db.read_bytes(), before)
        self.assertEqual(tuple(row["name"] for row in json.loads(before)["core_configs"]), keys)
        self.assert_recovery_copies()

    def test_interruption_between_steps_and_unsafe_recovery_destination(self):
        # A pre-existing path must never be followed or silently replaced.
        conflict = self.configs / self.second / ".wave-config.json.backup"
        conflict.symlink_to("notes.txt")
        result = self.invoke("v0.0.21", "v0.0.26-beta")
        self.assertNotEqual(result.returncode, 0)
        keys = self.assert_migrated()
        self.assertFalse((self.state / "json-recovery-v1").exists())
        conflict = self.configs / keys[1] / conflict.name
        self.assertTrue(conflict.is_symlink())
        conflict.unlink()
        retry = self.invoke("v0.0.21", "v0.0.26-beta")
        self.assertEqual(retry.returncode, 0, retry.stderr)
        self.assertEqual(self.assert_migrated(), keys)
        self.assert_recovery_copies()

    def test_migrations_are_declared_in_release_order(self):
        versions, markers, _ = zip(*HELPER["MIGRATIONS"])
        self.assertEqual(list(versions), sorted(versions))
        self.assertEqual(len(markers), len(set(markers)))

    def test_old_target_does_not_migrate(self):
        result = self.invoke("v0.0.22-beta", "v0.0.23")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assert_original()

    def test_new_source_does_not_migrate(self):
        result = self.invoke("v0.0.24-beta", "v0.0.25-beta")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.db.read_text(), self.original_db)
        self.assertTrue((self.configs / self.first).is_dir())

    def test_invalid_config_aborts_before_modification(self):
        write(self.configs / self.second / "config.json", '{"name":"oops","nodes":[],')
        result = self.invoke()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("invalid JSON", result.stderr)
        self.assert_original()
        self.assertFalse((self.state / JOURNAL).exists())

    def test_active_draft_recovery_aborts(self):
        write(self.configs / ".wave-draft-apply.json", "{}")
        result = self.invoke()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("draft recovery", result.stderr)
        self.assert_original()

    def test_busy_instance_aborts(self):
        fd = os.open(self.instance, os.O_RDONLY | os.O_DIRECTORY)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            result = self.invoke()
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Stop Wave", result.stderr)
            self.assert_original()
        finally:
            os.close(fd)

    def test_interrupted_rename_resumes(self):
        plan = HELPER["plan_config_migration"](self.instance, self.runtime)
        write(self.state / JOURNAL, dump(plan))
        first = plan["moves"][0]
        (self.configs / first["old"]).rename(self.configs / first["new"])
        result = self.invoke()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.assert_migrated()[0], first["new"])

    def test_update_hook_aborts_and_selects_recovery(self):
        original_state = self.root / "original-state"
        original_state.mkdir(mode=0o700)
        recovery = self.root / "recovery"
        recovery.mkdir(mode=0o700)
        shutil.copyfile(SCRIPT, self.state / "update-archive")
        write(self.configs / self.first / "config.json", "{broken")
        command = (
            'source "$1"; candidate=$2; instance_dir=$3; state_dir=$4; backup_dir=$5; '
            'target=v0.0.24-beta; current=0.0.23-beta; instance_name=wave; '
            'fail() { printf "%s\n" "$*" >&2; return 1; }; '
            'release_migrate_config_storage'
        )
        result = subprocess.run(
            ["bash", "-c", command, "test", str(ROOT / "scripts" / "update.sh"),
             str(self.instance), str(self.runtime), str(original_state), str(recovery)],
            capture_output=True, text=True, timeout=15)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Update aborted", result.stderr)
        self.assertIn("wave revert", result.stderr)
        self.assertEqual((original_state / "revert-archive").read_text(),
                         str(recovery / "backup.zip") + "\n")
        self.assert_original()

    @unittest.skipUnless(os.geteuid() == 0 and shutil.which("systemd-escape"),
                         "manager requires root and systemd-escape")
    def test_old_updater_service_start_bridge(self):
        self.runtime = self.instance
        manager = self.instance / self.instance.name
        shutil.copyfile(ROOT / "scripts" / "manage.sh", manager)
        manager.chmod(0o700)
        helper = self.state / "update-archive"
        shutil.copyfile(SCRIPT, helper)
        helper.chmod(0o700)
        backend = self.instance / "wave-backend"
        backend.write_text('#!/bin/sh\nif [ "$1" = --version ]; then echo 0.0.26-beta; else echo backend-started; fi\n')
        backend.chmod(0o700)
        site = self.instance / "site"
        site.mkdir()
        (site / "index.wasm").touch()
        escaped = subprocess.check_output(
            ["systemd-escape", "--path", "--", str(self.instance)], text=True).strip()
        write(self.state / "systemd-unit", "wave-instance-" + escaped + ".service\n")
        recovery = Path(subprocess.check_output(
            ["mktemp", "-d", "/var/tmp/wave-backup.XXXXXXXX"], text=True).strip())
        self.addCleanup(shutil.rmtree, recovery)
        archive = recovery / "backup.zip"
        tar = io.BytesIO()
        with tarfile.open(fileobj=tar, mode="w") as snapshot:
            contents = b"Wave v0.0.23-beta for Linux x86_64\n"
            member = tarfile.TarInfo("./SOURCE.txt")
            member.size = len(contents)
            snapshot.addfile(member, io.BytesIO(contents))
        with zipfile.ZipFile(archive, "w") as package:
            package.writestr("metadata.json", dump({"instance": str(self.instance)}))
            package.writestr("instance.tar", tar.getvalue())
            package.writestr("service.tar", b"")
        archive.chmod(0o600)
        write(self.state / "revert-archive", str(archive) + "\n")
        # A bad config must prevent the backend from starting.
        path = self.configs / self.first / "config.json"
        write(path, "{broken")
        result = subprocess.run(["bash", str(manager), "__run-service"],
                                capture_output=True, text=True, timeout=15)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Configuration migration failed", result.stderr)
        self.assertNotIn("backend-started", result.stdout)
        self.assert_original()
        # Fixing the config allows the same launcher to migrate before exec.
        write(path, self.original)
        result = subprocess.run(["bash", str(manager), "__run-service"],
                                capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("backend-started", result.stdout)
        self.assertTrue((self.state / MARKER).is_file())
        first = json.loads(self.db.read_text())["core_configs"][0]["name"]
        self.assertTrue(STORAGE_ID.fullmatch(first))
        migrated = json.loads((self.configs / first / "config.json").read_text())
        self.assertEqual(migrated["name"], self.graph["name"])
        self.assertEqual(migrated["nodes"][0]["settings"]["db-path"],
                         f"configs/{first}/users.json")
        self.assert_recovery_copies()

        # The 0.0.25 updater installs the new launcher but skips its migration
        # hook when upgrading an already migrated configuration directory.
        (self.state / "json-recovery-v1").unlink()
        (self.instance / "wave-db.json.backup").unlink()
        with zipfile.ZipFile(archive) as package:
            entries = {name: package.read(name) for name in package.namelist()}
        with zipfile.ZipFile(archive, "w") as package:
            for name, value in entries.items():
                package.writestr(name, value.replace(b"0.0.23-beta", b"0.0.25-beta"))
        result = subprocess.run(["bash", str(manager), "__run-service"],
                                capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("backend-started", result.stdout)
        self.assertNotIn("Migrating Wave config-storage-v1", result.stdout)
        self.assert_recovery_copies()
        archive.unlink()
        result = subprocess.run(["bash", str(manager), "__run-service"],
                                capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("backend-started", result.stdout)

    def test_legacy_recovery_archive_identifies_source_version(self):
        recovery = self.root / "recovery"
        recovery.mkdir(mode=0o700)
        archive = recovery / "backup.zip"
        tar = io.BytesIO()
        with tarfile.open(fileobj=tar, mode="w") as snapshot:
            contents = b"Wave v0.0.23-beta for Linux x86_64\n"
            member = tarfile.TarInfo("./SOURCE.txt")
            member.size = len(contents)
            snapshot.addfile(member, io.BytesIO(contents))
        with zipfile.ZipFile(archive, "w") as package:
            package.writestr("metadata.json", dump({"instance": str(self.runtime)}))
            package.writestr("instance.tar", tar.getvalue())
            package.writestr("service.tar", b"")
        archive.chmod(0o600)
        result = subprocess.run(
            [sys.executable, "-I", str(SCRIPT), "migrate-config-storage",
             str(self.instance), "v0.0.24-beta", "--runtime-instance", str(self.runtime),
             "--recovery-zip", str(archive)], capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assert_migrated()


if __name__ == "__main__":
    unittest.main(verbosity=2)

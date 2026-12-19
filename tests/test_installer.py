#!/usr/bin/env python3
"""Exercise mock Wine installs, removal and read-only live status."""

import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
import helpers
from helpers import (BUILD, DEFAULT_GAME, DEFAULT_PREFIX, OVERRIDE, OVERRIDE_KEY, ROOT,
                     WineRegistry, execute, isolated_proton, saved_override, snapshot)


CLI = ROOT / "ddsfctl"


def setUpModule():
    helpers.ensure_test_build()


MOCK_WINE = r'''#!/usr/bin/env python3
import json
import os
from pathlib import Path
import sys

prefix = Path(os.environ["WINEPREFIX"])
assert prefix == Path(__file__).resolve().parents[2] / "pfx"
exe, action, key, flag, name, *options = sys.argv[1:]
assert exe == r"C:\windows\system32\reg.exe"
assert key == r"HKCU\Software\Wine\AppDefaults\Darkest.exe\DllOverrides"
assert (flag, name) == ("/v", "winmm")
file = prefix / "user.reg"
header, _, row = file.read_text().rpartition("]\n")
header += "]\n"
value = json.loads(row.split("=", 1)[1]) if row else None
if action == "query":
    if os.environ.get("MOCK_ERROR") == "query":
        print("reg: Access denied")
        sys.exit(1)
    if value is None:
        print("reg: Unable to find the specified registry value")
        sys.exit(1)
    print("\n" + key.replace("HKCU", "HKEY_CURRENT_USER"))
    print("    winmm    REG_SZ    " + value + "\n")
elif action == "add":
    assert options == ["/t", "REG_SZ", "/d", options[3], "/f"]
    file.write_text(header + '"winmm"=' + json.dumps(options[3]) + "\n")
    if os.environ.get("MOCK_ERROR") == "after_add" and options[3] == "native,builtin":
        sys.exit(2)
elif action == "delete":
    assert options == ["/f"] and value is not None
    assert (prefix / "drive_c/DDSkinFramework/install.json").is_file()
    file.write_text(header)
    if os.environ.get("MOCK_ERROR") == "after_delete":
        sys.exit(2)
else:
    sys.exit(3)
'''


class InstallerTests(unittest.TestCase):
    HEADER = r"""WINE REGISTRY Version 2
[Software\\Wine\\DllOverrides]
"winmm"="builtin"
[Software\\Wine\\AppDefaults\\DD1 Mod Manager Desktop.exe\\DllOverrides]
"winmm"="native"
[Software\\Wine\\AppDefaults\\Darkest.exe\\DllOverrides]
"""

    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=BUILD)
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.game = root / "测试 Game"
        self.prefix = root / "pfx"
        self.target = self.game / "_windows/win64/winmm.dll"
        self.other = self.game / "_windowsnosteam/win64/winmm.dll"
        for dll in (self.target, self.other):
            dll.parent.mkdir(parents=True)
            (dll.parent / "Darkest.exe").touch()
        self.manifest = self.prefix / "drive_c/DDSkinFramework/install.json"
        self.registry = self.prefix / "user.reg"
        system32 = self.prefix / "drive_c/windows/system32"
        system32.mkdir(parents=True)
        (self.prefix / "system.reg").touch()
        self.set_override(None)
        module = root / "files/lib/wine/x86_64-windows/reg.exe"
        module.parent.mkdir(parents=True)
        module.touch()
        (system32 / "reg.exe").symlink_to(module)
        wine = root / "files/bin/wine"
        wine.parent.mkdir()
        wine.write_text(MOCK_WINE)
        wine.chmod(0o755)

    def set_override(self, value):
        row = "" if value is None else '"winmm"=' + json.dumps(value) + "\n"
        self.registry.write_text(self.HEADER + row)

    def cli(self, command, *args, fail=False, error=""):
        return execute(CLI, command, "--game-dir", self.game,
                       "--prefix", self.prefix, *args, fail=fail, env=dict(os.environ, MOCK_ERROR=error))

    def state(self):
        return snapshot((self.target, self.other, self.registry, self.manifest))

    def test_no_command_shows_help_without_installing(self):
        before = self.state()
        env = dict(os.environ, DD_SKIN_GAME_DIR=str(self.game), DD_SKIN_PREFIX=str(self.prefix))
        self.assertEqual(execute(CLI, env=env), execute(CLI, "--help", env=env))
        self.assertEqual(self.state(), before)

    def test_reject_conflicting_arguments(self):
        before = self.state()
        self.assertIn("uninstall", self.cli("install", "uninstall", fail=True))
        self.assertIn("--dry-run", self.cli("status", "--dry-run", fail=True))
        self.assertEqual(self.state(), before)

    def test_reject_removed_pack_options(self):
        before = self.state()
        for option in ("--link-pack", "--unlink-pack"):
            with self.subTest(option=option):
                error = self.cli("install", option, "example", fail=True)
                self.assertIn(f"unrecognized arguments: {option} example", error)
                self.assertEqual(self.state(), before)

    def test_ignore_legacy_pack_directory(self):
        legacy = self.game / "skin_packs"
        for present in (False, True):
            if present:
                # Make any attempt to open or enumerate the old directory fail.
                legacy.mkdir(mode=0)
            for command in ("status", "install", "status", "uninstall"):
                with self.subTest(present=present, command=command):
                    report = self.cli(command)
                    self.assertNotIn(legacy.name, report)
                    self.assertNotIn("皮肤包", report)
                    self.assertEqual(legacy.exists(), present)

    def test_install_reinstall_conflict_and_restore(self):
        self.set_override("builtin, native")
        original = self.registry.read_bytes()
        before = self.state()
        self.assertIn("未安装", self.cli("status"))
        self.assertIn("只读预演", self.cli("install", "--dry-run"))
        self.assertEqual(self.state(), before)
        self.cli("install")
        dll = (BUILD / "winmm.dll").read_bytes()
        self.assertEqual(self.target.read_bytes(), dll)
        self.assertEqual(json.loads(self.manifest.read_text()), {
            "version": 1, "sha256": hashlib.sha256(dll).hexdigest(), "target": str(self.target),
            "override_key": OVERRIDE_KEY, "previous_override": "builtin, native",
        })
        self.assertEqual(saved_override(self.prefix), OVERRIDE)
        installed = self.state()
        self.assertIn("已安装", self.cli("status"))
        self.assertIn("已更新", self.cli("install"))
        self.assertIn("builtin, native", self.cli("uninstall", "--dry-run"))
        self.assertEqual(self.state(), installed)
        self.target.write_bytes(b"foreign replacement")
        foreign = self.state()
        for command in ("install", "uninstall"):
            self.assertIn("SHA-256", self.cli(command, fail=True))
            self.assertEqual(self.state(), foreign)
        self.target.write_bytes(dll)
        self.cli("uninstall")
        self.assertFalse(self.target.exists())
        self.assertFalse(self.manifest.exists())
        self.assertEqual(self.registry.read_bytes(), original)

    def test_nosteam_missing_override_and_wrong_target(self):
        self.cli("install", "--nosteam")
        self.assertTrue(self.other.is_file())
        self.assertFalse(self.target.exists())
        self.assertIsNone(json.loads(self.manifest.read_text())["previous_override"])
        before = self.state()
        for command in ("install", "uninstall"):
            self.assertIn("其他目标", self.cli(command, fail=True))
        self.assertEqual(self.state(), before)
        self.cli("uninstall", "--nosteam")
        self.assertFalse(self.other.exists())
        self.assertFalse(self.manifest.exists())
        self.assertEqual(self.registry.read_text(), self.HEADER)

    def test_empty_override_is_distinct_from_missing(self):
        self.set_override("")
        original = self.registry.read_text()
        self.cli("install")
        self.cli("uninstall")
        self.assertEqual(self.registry.read_text(), original)

    def test_unowned_dll_case_collision_and_symlink(self):
        self.target.write_bytes(b"foreign")
        for args in (("install",), ("uninstall",), ("install", "--dry-run")):
            self.assertIn("不属于", self.cli(*args, fail=True))
        upper = self.target.with_name("WINMM.DLL")
        self.target.rename(upper)
        self.assertIn("大小写", self.cli("install", fail=True))
        upper.rename(self.other)
        self.target.symlink_to(self.other)
        self.assertIn("符号链接", self.cli("uninstall", fail=True))
        self.assertTrue(self.target.is_symlink())
        self.assertEqual(self.other.read_bytes(), b"foreign")
        self.assertFalse(self.manifest.exists())

    def test_external_override_change(self):
        self.cli("install")
        self.set_override("builtin")
        before = self.state()
        for command in ("install", "uninstall"):
            self.assertIn("其他程序修改", self.cli(command, fail=True))
        self.assertEqual(self.state(), before)

    def test_registry_errors_and_rollback(self):
        self.set_override("native")
        original = self.registry.read_bytes()
        for error in ("query", "after_add"):
            self.assertIn("reg.exe", self.cli("install", fail=True, error=error))
            self.assertEqual(self.registry.read_bytes(), original)
            self.assertFalse(self.manifest.parent.exists())
            self.assertFalse(self.target.exists())

    def test_uninstall_failure_keeps_recovery_state(self):
        self.cli("install")
        manifest = self.manifest.read_bytes()
        dll = self.target.read_bytes()
        self.assertIn("reg.exe delete", self.cli("uninstall", error="after_delete", fail=True))
        self.assertEqual(self.manifest.read_bytes(), manifest)
        self.assertEqual(self.target.read_bytes(), dll)
        self.assertEqual(saved_override(self.prefix), OVERRIDE)
        self.cli("uninstall")
        self.assertEqual(self.registry.read_text(), self.HEADER)

    def test_invalid_manifest_cannot_authorize_removal(self):
        self.cli("install")
        data = json.loads(self.manifest.read_text())
        data["override_key"] = r"HKCU\Software\Wine\DllOverrides"
        self.manifest.write_text(json.dumps(data))
        before = self.state()
        self.assertIn("清单无效", self.cli("uninstall", fail=True))
        self.assertEqual(self.state(), before)


class ReadOnlyTests(unittest.TestCase):
    def test_real_status_and_dry_run(self):
        manifest = DEFAULT_PREFIX / "drive_c/DDSkinFramework/install.json"
        targets = {DEFAULT_GAME / subdir / "win64/winmm.dll": options
                   for subdir, options in (("_windows", ()), ("_windowsnosteam", ("--nosteam",)))}
        paths = [manifest, *targets, *(dll.with_name("Darkest.exe") for dll in targets)]
        paths.extend(DEFAULT_PREFIX / name for name in ("system.reg", "user.reg", "userdef.reg"))
        before = snapshot(paths)
        installed = Path(json.loads(manifest.read_bytes())["target"]) if manifest.exists() else None
        if installed:
            self.assertIn(installed, targets)
        # Cross-check the saved setting with a real reg.exe query. Never boot the live prefix.
        with isolated_proton(registry_snapshot=True) as (_, wine, env):
            actual = WineRegistry(wine, env).get()
            self.assertEqual(actual, saved_override(DEFAULT_PREFIX))
            for target, options in targets.items():
                for command in (("status",), ("install", "--dry-run")):
                    args = (CLI, *command, *options)
                    if installed and installed != target:
                        # One prefix owns one target. Verify the conflict, then exercise
                        # the other executable with the isolated registry snapshot.
                        error = execute(*args, fail=True)
                        self.assertIn("已记录其他目标", error)
                        self.assertIn(str(installed), error)
                        args += ("--prefix", env["WINEPREFIX"])
                    report = execute(*args)
                    self.assertIn(str(target), report)
                    self.assertIn(f"{OVERRIDE_KEY}  winmm = {actual!r}", report)
                    if "--dry-run" in command:
                        self.assertIn("只读预演", report)
                        self.assertIn(OVERRIDE, report)
        self.assertEqual(snapshot(paths), before)


if __name__ == "__main__":
    unittest.main(verbosity=2)

#!/usr/bin/env python3
"""Check native and Win32 pack loading and the workspace ZIMIK manifests."""

import os
from pathlib import Path
import sys
import unittest

sys.dont_write_bytecode = True
import helpers
from helpers import BUILD, execute, isolated_proton


GIT_METADATA = {".git", ".gitignore", ".gitattributes", ".gitmodules"}


def setUpModule():
    helpers.ensure_test_build()


def manifest_entries(pack):
    for directory, dirs, files in os.walk(pack):
        if ".git" in dirs:
            dirs.remove(".git")
        for name in files:
            if name in GIT_METADATA or name in ("modfiles.txt", "project.xml"):
                continue
            path = Path(directory) / name
            if path.is_file():
                yield f"{path.relative_to(pack).as_posix()} {path.stat().st_size}"


class SkinPackTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.skins_root = helpers.require_skins_root()

    def check_mod_results(self, output):
        self.assertIn("recolours inherit skeletons and keep identical logical slots across MODs PASS",
                      output)
        self.assertIn("independent FX and Art without custom animation PASS", output)
        self.assertIn("broken optional layers reject only their own candidate PASS", output)
        self.assertIn("ZIMIK 18/18 single-slot packs PASS", output)
        self.assertIn("relative and absolute MOD roots, priority gaps and shared logical palettes PASS",
                      output)
        self.assertIn("skin pack tests PASS", output)

    def test_skin_packs(self):
        output = execute(BUILD / "skin_pack_test",
                         env=dict(os.environ, DD_SKIN_ZIMIK_ROOT=str(self.skins_root)))
        self.check_mod_results(output)
        self.assertIn("class suffix, arbitrary prefixes and uppercase slot letters PASS", output)
        self.assertIn("identical slots, independent texture paths and cleanup PASS", output)
        self.assertIn("class definitions, portrait-only slots and slotless global edits skipped PASS",
                      output)
        self.assertIn("mixed MOD classification and atomic class validation PASS", output)
        self.assertIn("MOD prefix included in resource and directory limits PASS", output)

    def test_skin_packs_win32(self):
        with isolated_proton() as (root, wine, env):
            packs = root / "测试 Game/mods"
            (packs / "UI").mkdir(parents=True)
            for pack in self.skins_root.glob("ZIMIK-SKIN-*"):
                if pack.is_dir():
                    (packs / pack.name).symlink_to(pack, target_is_directory=True)
            workshop = root / "workshop/content/262060/12345"
            workshop.parent.mkdir(parents=True)
            workshop.symlink_to(self.skins_root / "ZIMIK-SKIN-Crusader", target_is_directory=True)
            output = helpers.run_host(root, wine, env, "skin_pack_test.exe")
            self.check_mod_results(output)
            self.assertFalse((root / "dd_skin_framework.log").exists())

    def test_zimik_manifests(self):
        packs = sorted(p for p in self.skins_root.glob("ZIMIK-SKIN-*") if p.is_dir())
        self.assertEqual(len(packs), 18)
        for pack in packs:
            with self.subTest(pack=pack.name):
                hero, = (p for p in (pack / "heroes").iterdir() if p.name not in GIT_METADATA)
                slots = {p.name for p in hero.iterdir() if p.is_dir() and p.name not in ("anim", "fx", ".git")}
                self.assertEqual(slots, {f"ZIMIK_{hero.name}_A"})
                self.assertCountEqual((pack / "modfiles.txt").read_text().splitlines(), manifest_entries(pack))


if __name__ == "__main__":
    unittest.main(verbosity=2)

#!/usr/bin/env python3
"""Exercise the hook engine, runtime attach and prologue restoration under Proton."""

import shutil
import sys
import unittest

sys.dont_write_bytecode = True
import helpers
from helpers import BUILD, DEFAULT_GAME, execute, isolated_proton


def setUpModule():
    helpers.ensure_test_build()


class HookTests(unittest.TestCase):
    def test_runtime_attach(self):
        with isolated_proton() as (root, wine, env):
            exe = root / "runtime_attach_test.exe"
            shutil.copyfile(BUILD / exe.name, exe)
            game = root / "测试 Game"
            (game / "heroes").mkdir(parents=True)
            log = root / "attach.log"
            env["DD_SKIN_LOG_PATH"] = "Z:" + str(log).replace("/", "\\")

            def check(variant, mode, expected, **overrides):
                log.unlink(missing_ok=True)
                output = execute(wine, exe, variant, mode, cwd=root, env=dict(env, **overrides))
                self.assertIn("runtime attach PASS", output)
                report = log.read_text(encoding="utf-8")
                self.assertIn(expected, report)
                self.assertNotIn("campaign mounted", report)
                if mode == "fail":
                    self.assertIn("hook failed Darkest::UnloadCampaign", report)
                if mode == "on":
                    self.assertIn("native palette vector, portraits, cycling and save routines PASS",
                                  output.splitlines())
                    self.assertIn("[skin] installed runtime hooks=22", report.splitlines())

            for variant in ("_windows", "_windowsnosteam"):
                image = game / variant / "win64/Darkest.exe"
                image.parent.mkdir(parents=True)
                shutil.copyfile(DEFAULT_GAME / variant / "win64/Darkest.exe", image)
            check("_windows", "off", "DD_SKIN_PROBE_ONLY=1", DD_SKIN_PROBE_ONLY="1")
            check("_windows", "fail", "rollback complete")
            check("_windowsnosteam", "fail", "rollback complete")
            check("_windows", "on", "runtime ready verbose=0", DD_SKIN_VERBOSE="0")
            check("_windowsnosteam", "on", "runtime ready verbose=1", DD_SKIN_VERBOSE="1")
            (game / "heroes").rename(game / "missing")
            check("_windows", "on", "runtime ready verbose=0")

    def test_hook_engine(self):
        with isolated_proton() as (root, wine, env):
            output = helpers.run_host(root, wine, env, "hook_test.exe")
            self.assertIn("hook tests PASS", output)
            self.assertFalse((root / "dd_skin_framework.log").exists())

    def check_prologues(self, variant):
        with isolated_proton() as (root, wine, env):
            exe = root / "runtime_attach_test.exe"
            shutil.copyfile(BUILD / exe.name, exe)
            game = root / "测试 Game"
            image = game / variant / "win64/Darkest.exe"
            image.parent.mkdir(parents=True)
            shutil.copyfile(DEFAULT_GAME / variant / "win64/Darkest.exe", image)
            (game / "heroes").mkdir()
            log = root / "retry.log"
            env["DD_SKIN_LOG_PATH"] = "Z:" + str(log).replace("/", "\\")
            output = execute(wine, exe, variant, "retry", cwd=root, env=env)
            self.assertIn(f"{variant} rollback, reinstall and restore 22 prologues and protections PASS",
                          output.splitlines())
            report = log.read_text(encoding="utf-8")
            self.assertIn("hook failed Darkest::UnloadCampaign", report)
            self.assertIn("[skin] rollback complete", report)
            self.assertEqual(report.count("[skin] installed runtime hooks=22"), 1, report)
            self.assertLess(report.index("rollback complete"), report.index("installed runtime hooks"))

    def test_steam_hook_prologues_and_rollback(self):
        self.check_prologues("_windows")

    def test_nosteam_hook_prologues_and_rollback(self):
        self.check_prologues("_windowsnosteam")


if __name__ == "__main__":
    unittest.main(verbosity=2)

#!/usr/bin/env python3
"""Check WINMM imports, exports, forwarding and probe logging."""

import os
import re
import sys
import unittest

sys.dont_write_bytecode = True
import helpers
from helpers import (BUILD, EXPECTED_FUNCTIONS, EXPECTED_GLOBALS, EXPECTED_SYMBOLS, ROOT,
                     WINMM_ORDINAL_ONLY, WINMM_ORDINALS, execute, isolated_proton)


def setUpModule():
    helpers.ensure_test_build()


class WinmmProxyTests(unittest.TestCase):
    def test_proxy_imports_and_all_exports(self):
        table = execute("objdump", "-p", BUILD / "winmm.dll", env=dict(os.environ, LC_ALL="C"))
        self.assertEqual(re.findall(r"DLL Name: (\S+)", table), ["KERNEL32.dll"])
        for name in ("VirtualAlloc", "VirtualFree", "VirtualProtect", "FlushInstructionCache",
                     "FindFirstFileW", "FindNextFileW", "CreateFileW", "HeapAlloc", "HeapFree"):
            self.assertIn(name, table)
        ordinals = re.findall(r"\+base\[\s*(\d+)\]\s+[0-9a-f]+\s+Export RVA", table)
        self.assertEqual(list(map(int, ordinals)), list(WINMM_ORDINALS))
        expected = re.findall(r"^\s+(\w+) @\d+$", (ROOT / "src/winmm.def").read_text(), re.M)
        self.assertEqual(len(expected), len(WINMM_ORDINALS) - WINMM_ORDINAL_ONLY)
        for name in expected:
            self.assertRegex(table, rf"(?m)\]\s+(?:[0-9a-f]+\s+)?{name}$")

    def test_host_static_imports(self):
        table = execute("objdump", "-p", BUILD / "winmm_test_host.exe", env=dict(os.environ, LC_ALL="C"))
        winmm = table.split("DLL Name: WINMM.dll", 1)[1].split("DLL Name:", 1)[0]
        for name in ("timeBeginPeriod", "timeGetTime", "timeEndPeriod",
                     "waveOutGetNumDevs", "waveInGetNumDevs"):
            self.assertIn(name, winmm)

    def check_host(self, force):
        with isolated_proton() as (root, wine, env):
            log = root / "probe.log"
            env["DD_SKIN_LOG_PATH"] = "Z:" + str(log).replace("/", "\\")
            if force:
                env["DD_SKIN_FORCE_PROBE"] = "1"
            output = helpers.run_host(root, wine, env, "winmm_test_host.exe", proxy=True)
            self.assertIn("WINMM forwarding PASS", output)
            self.assertEqual(re.findall(r"period=(\d+) begin=0 end=0", output), ["7", "1", "2", "7"])
            self.assertFalse((root / "dd_skin_framework.log").exists())
            if not force:
                self.assertFalse(log.exists())
                return
            report = log.read_text(encoding="utf-8")
            self.assertRegex(report, r"\[probe\] host=.*winmm_test_host\.exe")
            self.assertRegex(report, r"module_base=0x[0-9A-Fa-f]+")
            self.assertIn("probe_ready=yes", report)
            self.assertRegex(report, r"timestamp=0x[0-9a-f]+ .*pdata_count=[1-9]\d*")
            self.assertEqual(report.count("[MISS] "), EXPECTED_SYMBOLS)
            self.assertIn(f"[probe] summary resolved=0/{EXPECTED_FUNCTIONS} "
                          f"globals=0/{EXPECTED_GLOBALS} status=FAIL", report)
            self.assertNotIn("[skin]", report)

    def test_forwarding_without_probe(self):
        self.check_host(False)

    def test_forwarding_with_forced_probe(self):
        self.check_host(True)


if __name__ == "__main__":
    unittest.main(verbosity=2)

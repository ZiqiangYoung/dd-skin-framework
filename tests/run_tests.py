#!/usr/bin/env python3
"""Run all framework tests or select functional suites by name."""

import argparse
import os
import sys
import unittest

sys.dont_write_bytecode = True
import helpers


SUITES = {
    "winmm_proxy": "WINMM imports, exports, forwarding and probe logs",
    "pe_targets": "Native PE scanner and Steam and NoSteam target resolution",
    "hooks": "Hook engine, runtime attach, rollback and prologue restoration",
    "skin_packs": "Native and Win32 pack loading and ZIMIK manifests",
    "installer": "Proxy installation, removal and read-only live checks",
    "runtime_core": "Skin coexistence, live swaps, FX and campaign reloads",
    "combat_skills": "Combat animations, FX, skill offsets and friendly attacks",
    "roster_scenes": "Roster previews, dead heroes and prisoner scenes",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("suites", nargs="*", metavar="suite", help="suite names (default: all)")
    parser.add_argument("--list", action="store_true", help="list suites and exit")
    parser.add_argument("--skip-build", action="store_true", help="use existing test binaries")
    parser.add_argument("--skins-root", metavar="PATH", help="directory containing the ZIMIK-SKIN-* packs")
    args = parser.parse_args()
    for name in args.suites:
        if name not in SUITES:
            parser.error(f"unknown suite {name!r}. Use --list to see available suites.")
    if args.list:
        for name, description in SUITES.items():
            print(f"{name:16} {description}")
        return 0

    if args.skins_root is not None:
        os.environ["DD_SKIN_ZIMIK_ROOT"] = args.skins_root
    before = helpers.live_state()
    try:
        if args.skip_build:
            os.environ["DD_SKIN_SKIP_BUILD"] = "1"
        else:
            helpers.ensure_test_build()
        names = dict.fromkeys(args.suites) or SUITES
        tests = unittest.defaultTestLoader.loadTestsFromNames([f"test_{name}" for name in names])
        result = unittest.TextTestRunner(verbosity=2).run(tests)
    finally:
        helpers.assert_live_paths_unchanged(*before)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())

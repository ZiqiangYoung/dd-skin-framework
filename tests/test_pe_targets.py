#!/usr/bin/env python3
"""Verify the native scanner and resolve targets in both game builds."""

import re
import sys
import unittest

sys.dont_write_bytecode = True
import helpers
from helpers import (BUILD, DEFAULT_GAME, EXPECTED_FUNCTIONS, EXPECTED_GLOBALS,
                     EXPECTED_SYMBOLS, execute)


def setUpModule():
    helpers.ensure_test_build()


class PETargetTests(unittest.TestCase):
    def test_scanner(self):
        self.assertIn("scanner tests PASS", execute(BUILD / "scanner_test"))

    def check_game(self, subdir):
        output = execute(BUILD / "offline_probe", DEFAULT_GAME / subdir / "win64/Darkest.exe")
        rows = re.findall(r"^\[OK\] (\S+) rva=0x([0-9a-f]+) ", output, re.M)
        self.assertEqual(len(rows), EXPECTED_SYMBOLS)
        self.assertEqual(len({name for name, _ in rows}), EXPECTED_SYMBOLS)
        self.assertEqual(len({rva for _, rva in rows if rva != "0"}), EXPECTED_SYMBOLS)
        self.assertEqual(output.count(" size=0x"), EXPECTED_FUNCTIONS)
        for name in ("Vector512::PushBack", "ResourceHandle::Get", "ResourceHandle::Release",
                     "SpineSprite::SetAnimation", "Combat::PlayFxOnSprite", "g_HeroUIAssetsMap",
                     "g_SpineSpriteDestroyQueue", "g_FxManager", "g_ResourceManager",
                     "GetBattleTimeline", "Darkest::UnloadCampaign", "SpineEventMap::TryEmplace",
                     "SpineCallbackVector::EmplaceReallocate", "g_HeroStepHash",
                     "HeroStepCallback::vftable", "ActOut::PlayFriendlyAttackFx",
                     "Combat::StartTeleportZoom", "Combat::StartSkillZoom",
                     "Combat::PerformFriendlySkillPresentationAndEffects",
                     "Darkest::MountCampaignMods", "Darkest::UnmountCampaignMods",
                     "StorageManager::AddAlternateDirectory", "StorageManager::FindFilesInAltDir",
                     "StorageManager::ResolveFile", "VfsTree::Lookup"):
            self.assertIn(name, dict(rows))
        for label in ("unload", "mount_mods", "unmount_mods", "add_alt_dir",
                      "find_files_alt_dir", "resolve_file", "vfs_tree_lookup"):
            self.assertIn(f"[probe] {label}_hook_prefix=PASS", output)
        self.assertIn("campaign_offsets=PASS storage_offsets=PASS", output)
        self.assertIn("command_rtti_rebase=PASS campaign_conflict=PASS", output)
        self.assertIn("step_vtable_rebase=PASS", output)
        self.assertIn("palette_portraits=PASS", output)
        self.assertIn("teleport_offsets=PASS skill_offsets=PASS act_out_fields=PASS", output)
        self.assertIn("mapped_consistency=PASS", output)
        self.assertIn(f"[probe] summary resolved={EXPECTED_FUNCTIONS}/{EXPECTED_FUNCTIONS} "
                      f"globals={EXPECTED_GLOBALS}/{EXPECTED_GLOBALS} status=PASS", output)

    def test_steam_functions_and_globals(self):
        self.check_game("_windows")

    def test_nosteam_functions_and_globals(self):
        self.check_game("_windowsnosteam")


if __name__ == "__main__":
    unittest.main(verbosity=2)

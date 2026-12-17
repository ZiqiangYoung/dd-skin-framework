#!/usr/bin/env python3
"""Check roster previews, hero swaps, dead heroes and prisoner scenes under Proton."""

import sys
import unittest

sys.dont_write_bytecode = True
import helpers


def setUpModule():
    helpers.ensure_test_build()


def second_crusader_pack(root, skins_root):
    source = skins_root / "ZIMIK-SKIN-Crusader/heroes/crusader"
    pack = root / "Test-Crusader-Second"
    hero = pack / "heroes/crusader"
    hero.mkdir(parents=True)
    (hero / "anim").symlink_to(source / "anim", target_is_directory=True)
    (hero / "fx").symlink_to(source / "fx", target_is_directory=True)
    (hero / "Test_crusader_A").symlink_to(helpers.slot_a(source), target_is_directory=True)
    (hero / "crusader.art.darkest").write_text(
        'combat_skill: .id "smite" .anim "attack_charge" .fx "SK2FX" '
        '.targfx "inspiring_cry" .targheadfx "stunning_blow_target"\n'
        'combat_skill: .id "bulwark_of_faith" .anim "attack_banner" .fx "inspiring_cry" '
        '.targchestfx "SK2FX"\n',
        encoding="utf-8",
    )
    return pack


def valid_dead_vestal_pack(root, skins_root):
    source = skins_root / "ZIMIK-SKIN-Vestal/heroes/vestal"
    pack = root / "Test-Dead-Valid"
    hero = pack / "heroes/vestal"
    anim = hero / "anim"
    helpers.clone_anim_dir(source / "anim", anim)
    (anim / "vestal.sprite.dead.skel").symlink_to(source / "anim/vestal.sprite.idle.skel")
    (anim / "vestal.sprite.dead.atlas").symlink_to(source / "anim/vestal.sprite.idle.atlas")
    (hero / "DeadValid_vestal_A").symlink_to(helpers.slot_a(source), target_is_directory=True)
    return pack


def broken_dead_highwayman_pack(root, skins_root):
    source = skins_root / "ZIMIK-SKIN-Highwayman/heroes/highwayman"
    pack = root / "Test-Dead-Broken"
    hero = pack / "heroes/highwayman"
    anim = hero / "anim"
    helpers.clone_anim_dir(source / "anim", anim, skip=("highwayman.sprite.dead.skel",))
    (anim / "highwayman.sprite.dead.skel").write_text("BROKEN_SPINE_DEAD_SKELETON", encoding="utf-8")
    (anim / "highwayman.sprite.dead.atlas").symlink_to(source / "anim/highwayman.sprite.idle.atlas")
    (hero / "DeadBroken_highwayman_A").symlink_to(helpers.slot_a(source), target_is_directory=True)
    return pack


def broken_idle_occultist_pack(root, skins_root):
    source = skins_root / "ZIMIK-SKIN-Occultist/heroes/occultist"
    pack = root / "Test-Idle-Broken"
    hero = pack / "heroes/occultist"
    anim = hero / "anim"
    helpers.clone_anim_dir(source / "anim", anim, skip=("occultist.sprite.idle.skel",))
    (anim / "occultist.sprite.idle.skel").write_text("BROKEN_SPINE_IDLE_SKELETON", encoding="utf-8")
    (hero / "IdleBroken_occultist_A").symlink_to(helpers.slot_a(source), target_is_directory=True)
    return pack


def inherited_crusader(root, skins_root, name, *, fx=False, art=False, broken=False):
    pack = root / name
    hero = pack / "heroes/crusader"
    (hero / "crusader_A" / ("Anim" if art else "anim")).mkdir(parents=True)
    source = skins_root / "ZIMIK-SKIN-Crusader/heroes/crusader/fx"
    if broken:
        skel = "crusader.sprite.SK2FX.skel"
        helpers.clone_anim_dir(source, hero / "fx", skip=(skel,))
        (hero / "fx" / skel).write_text("BROKEN_SPINE_FX", encoding="utf-8")
    elif fx:
        (hero / "fx").symlink_to(source)
    if art:
        (hero / "crusader.art.darkest").write_text(
            'combat_skill: .id smite .anim idle .fx smite\n', encoding="utf-8")
    return pack


class RosterScenesTests(unittest.TestCase):
    def test_roster_scenes(self):
        skins_root = helpers.require_skins_root()
        zimik_packs = sorted(p for p in skins_root.glob("ZIMIK-SKIN-*") if p.is_dir())
        self.assertEqual(len(zimik_packs), 18)
        with helpers.isolated_proton() as (root, wine, env):
            synthetic = (
                inherited_crusader(root, skins_root, "Test-Recolour"),
                inherited_crusader(root, skins_root, "Test-FX", fx=True),
                inherited_crusader(root, skins_root, "Test-Art", art=True),
                inherited_crusader(root, skins_root, "Test-ArtFX", fx=True, art=True),
                inherited_crusader(root, skins_root, "Test-BrokenFX", broken=True),
                second_crusader_pack(root, skins_root),
                valid_dead_vestal_pack(root, skins_root),
                broken_dead_highwayman_pack(root, skins_root),
                broken_idle_occultist_pack(root, skins_root),
            )
            mods = root / "mods"
            mods.mkdir()
            for pack in (*zimik_packs, *synthetic):
                (mods / pack.name).symlink_to(pack, target_is_directory=True)
            output = helpers.run_host(root, wine, env, "roster_scenes_test.exe", proxy=True)
            helpers.assert_pass_stages(self, output, (
                "WINMM local proxy attached PASS",
                "All 18 ZIMIK packs simultaneous load and preview PASS",
                "Crusader 3-skeleton coexistence and live swaps PASS",
                "RaidResults::SetupDeadHero end-to-end PASS",
                "PrisonerCurio::SetupHero end-to-end PASS",
                "Recolour, FX and Art share base idle and dead skeletons with slot textures PASS",
                "Preview, dead hero and prisoner restore defaults for disabled or missing slots PASS",
                "roster and scenes PASS",
            ))


if __name__ == "__main__":
    unittest.main(verbosity=2)

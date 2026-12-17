#!/usr/bin/env python3
"""Check combat animations, FX, skill offsets and friendly attacks under Proton."""

import sys
import unittest

sys.dont_write_bytecode = True
import helpers


def setUpModule():
    helpers.ensure_test_build()


PACKS = ("Abomination", "Flagellant", "Houndmaster", "Antiquarian", "Leper", "Man-at-Arms")


def flagellant_pack(root, skins_root, suffix, art):
    # Private Art, read-only links to the same DLC assets as the real pack.
    name = "ZIMIK-SKIN-Flagellant"
    source = skins_root / name / "heroes/flagellant"
    pack = root / f"{name}-{suffix}"
    hero = pack / "heroes/flagellant"
    helpers.link_assets(source, hero)
    (hero / "ZIMIK_flagellant_A").rename(hero / f"{suffix}_flagellant_A")
    (hero / "flagellant.art.darkest").write_text(art, encoding="utf-8")
    return pack


def two_slot_leper(root, skins_root):
    # Two distinct texture paths to the same files must still register independently.
    source = skins_root / "ZIMIK-SKIN-Leper/heroes/leper"
    pack = root / "Test-Leper"
    hero = pack / "heroes/leper"
    hero.mkdir(parents=True)
    (hero / "anim").symlink_to(source / "anim")
    slot = helpers.slot_a(source)
    for letter in "AB":
        (hero / f"Test_leper_{letter}").symlink_to(slot)
    return pack


def inherited_flagellant(root, skins_root, name, *, fx, art):
    pack = root / name
    hero = pack / "heroes/flagellant"
    (hero / "flagellant_A/anim").mkdir(parents=True)
    if fx:
        (hero / "fx").symlink_to(skins_root / "ZIMIK-SKIN-Flagellant/heroes/flagellant/fx")
    if art:
        effect = "redeem_target" if fx else "punish"
        (hero / "flagellant.art.darkest").write_text(
            f'combat_skill: .id exsanguinate .anim idle .fx {effect} .targchestfx {effect} '
            '.misstargheadfx shared_miss .area_pos_offset -12.5 7.25 .target_area_pos_offset 31.75 -4.5\n'
            f'act_out_display: .attack_friendly_anim idle .attack_friendly_fx {effect} '
            '.attack_friendly_targchestfx shared_friendly\n', encoding="utf-8")
    return pack


class CombatSkillsTests(unittest.TestCase):
    def test_combat_skills(self):
        skins_root = helpers.require_skins_root()
        with helpers.isolated_proton() as (root, wine, env):
            custom = flagellant_pack(root, skins_root, "Friendly",
                                     'act_out_display: .attack_friendly_anim "attack_kuxsk5" '
                                     '.attack_friendly_fx "redeem_target" '
                                     '.attack_friendly_targchestfx "custom_global_chest"\n')
            offsets = flagellant_pack(root, skins_root, "Offsets",
                                      'combat_skill: .id "exsanguinate" .area_pos_offset -12.5 7.25 '
                                      '.target_area_pos_offset 31.75 -4.5\n')
            removed = flagellant_pack(root, skins_root, "Removed",
                                      'act_out_display: .attack_friendly_fx "" '
                                      '.attack_friendly_targchestfx ""\n')
            packs = [skins_root / f"ZIMIK-SKIN-{name}" for name in PACKS]
            mods = root / "mods"
            mods.mkdir()
            for pack in (*packs, custom, offsets, removed, two_slot_leper(root, skins_root),
                         inherited_flagellant(root, skins_root, "ArtFX", fx=True, art=True),
                         inherited_flagellant(root, skins_root, "Art", fx=False, art=True),
                         inherited_flagellant(root, skins_root, "FX", fx=True, art=False)):
                (mods / pack.name).symlink_to(pack, target_is_directory=True)
            output = helpers.run_host(root, wine, env, "combat_skills_test.exe", proxy=True)
            helpers.assert_pass_stages(self, output, (
                "WINMM local proxy attached PASS",
                "Abomination palettes, human/beast animation and FX PASS",
                "Flagellant DLC mounting and skill overrides PASS",
                "Offsets three presentations, Win64 arguments, shared pointer and nested restore PASS",
                "Houndmaster non-Art caster recovery and target FX PASS",
                "Antiquarian cower, chest-only flashpowder and fortifying vapours PASS",
                "Leper A/B texture-only live swap and animations PASS",
                "Man-at-Arms typed riposte removal PASS",
                "ActOut friendly animation, caster, shared chest, removal and passthrough PASS",
                "Base skeleton with Art or Art and FX routes skills, offsets and friendly attacks PASS",
                "Independent FX without Art keeps stock names and recovers only FX PASS",
                "Failed slots, wrong skeletons and corpse classes bypass overrides PASS",
                "combat skills PASS",
            ))


if __name__ == "__main__":
    unittest.main(verbosity=2)

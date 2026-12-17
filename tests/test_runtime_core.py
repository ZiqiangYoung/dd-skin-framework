#!/usr/bin/env python3
"""Check skin coexistence, live swaps, FX and campaign reloads under Proton."""

import sys
import unittest

sys.dont_write_bytecode = True
import helpers


def setUpModule():
    helpers.ensure_test_build()


class RuntimeCoreTests(unittest.TestCase):
    def test_runtime_core(self):
        skins_root = helpers.require_skins_root()
        with helpers.isolated_proton() as (root, wine, env):
            crusader = skins_root / "ZIMIK-SKIN-Crusader"
            houndmaster = skins_root / "ZIMIK-SKIN-Houndmaster"
            game = root / "测试 Game"
            (game / "heroes").mkdir(parents=True)
            mods = game / "mods"
            mods.mkdir()
            for pack in (crusader, houndmaster):
                (mods / pack.name).symlink_to(pack, target_is_directory=True)
            # A distinct second pack, sharing only the original read-only assets.
            second = mods / "ZIMIK-SKIN-Crusader-B"
            assets = second / "heroes/crusader"
            helpers.link_assets(crusader / "heroes/crusader", assets)
            (assets / "crusader.art.darkest").write_text(
                'combat_skill: .id "smite" .anim "attack_sword" .fx "SK2FX" '
                '.misstargfx "inspiring_cry" .misstargchestfx "SK2FX" '
                '.misstargheadfx "stunning_blow_target"\n', encoding="utf-8")

            # Use real DLC assets with an uppercase class directory and private Art.
            # Only the six combat targets are missing. The other targets exist in
            # the pack, the class or the shared vector before the first request.
            dlc = mods / "Test-Flagellant"
            flag = dlc / "heroes/FLAGELLANT"
            helpers.link_assets(skins_root / "ZIMIK-SKIN-Flagellant/heroes/flagellant", flag)
            (flag / "FLAGELLANT.art.darkest").write_text(
                'commonfx: .deathfx death_only\n'
                'act_out_display: .attack_friendly_fx friendly_only\n'
                'combat_skill: .id same .anim attack_punish .fx transform '
                '.targfx hit_main .targchestfx hit_chest .targheadfx hit_head '
                '.misstargfx miss_main .misstargchestfx miss_chest .misstargheadfx miss_head\n'
                'combat_move_skill: .id same .anim walk .fx punish .targfx redeem_target\n'
                'riposte_skill: .id same .anim attack_suffer .fx redeem_target '
                '.targfx stock_target .targheadfx already_shared\n', encoding="utf-8")
            slot = helpers.slot_a(crusader / "heroes/crusader")
            for name in ("crusader_A", "Second_crusader_A"):
                (assets / name).symlink_to(slot, target_is_directory=True)
            (assets / "crusader_guild_header.png").touch()
            recolour = mods / "Recolour/heroes/crusader"
            for name in ("crusader_A", "ZIMIK_crusader_A"):
                (recolour / name / "anim").mkdir(parents=True)
            (recolour / "crusader_A/crusader_portrait_roster.png").touch()
            # A class-level edit with no palette stays in native priority order.
            global_fx = mods / "Global/heroes/crusader/fx"
            global_fx.mkdir(parents=True)
            (global_fx / "swing.atlas").touch()
            # Same MOD, other classes. Only the validated Crusader is isolated.
            for parent in (second, mods / "NewHero"):
                custom = parent / "heroes/custom"
                custom.mkdir(parents=True)
                (custom / "custom.info.darkest").touch()
                (custom / "anim").symlink_to(crusader / "heroes/crusader/anim")
                (custom / "custom_A").symlink_to(slot)
            bad = second / "heroes/bad"
            (bad / "anim").mkdir(parents=True)
            (bad / "anim/idle.skel").touch()
            (bad / "bad_A").symlink_to(slot)
            (mods / "NewHero/modfiles.txt").write_text("heroes/custom/custom.info.darkest 0\n")
            layers = mods / "Layers/heroes"
            (layers / "custom").mkdir(parents=True)
            (layers / "custom/custom_A").symlink_to(slot)
            (layers / "custom/anim").symlink_to(crusader / "heroes/crusader/anim")
            (layers / "crusader/crusader_A/anim").mkdir(parents=True)
            (layers / "crusader/fx").symlink_to(crusader / "heroes/crusader/fx")
            (layers / "crusader/crusader.art.darkest").write_text(
                'combat_skill: .id smite .anim attack_sword .fx SK2FX\n', encoding="utf-8")
            for name in ("crusader_A", "crusader_B", "crusader_C", "crusader_D"):
                (mods / "Tint/heroes/crusader" / name / "anim").mkdir(parents=True)

            output = helpers.run_host(root, wine, env, "runtime_core_test.exe")
            helpers.assert_pass_stages(self, output, (
                "TLS mount order excludes DLC, modes and other threads PASS",
                "vanilla B-D hidden, A kept and same-name slots coexist per MOD in campaign order PASS",
                "tree and loose resolution, native priority, base fallback and result ABI PASS",
                "tree and loose enumeration isolate slots and portraits while preserving shared UI and prior results PASS",
                "global edits without palettes remain visible to class enumeration and resolution PASS",
                "campaign reorder and vector relocation keep every physical slot PASS",
                "failed skin falls back to first base slot or minus one PASS",
                "in-flight IO survives standalone unmount and campaign change PASS",
                "empty and recolour-only campaigns register every hero class PASS",
                "Crusader coexistence and preview before raid PASS",
                "deleted caster FX returns UINT32_MAX PASS",
                "animation remap, caster removal and target FX PASS",
                "failed caster rebuild preserves sprite and name, retry replaces both PASS",
                "live vanilla/A/B/vanilla, caster replacement and miss bones PASS",
                "single native step and one clone per live rebuild PASS",
                "FX reload, missing art entry and recycled sprite PASS",
                "Houndmaster without art, pack-first hit and miss FX PASS",
                "init FX failure restores native sprites, palette and step PASS",
                "failed step restore retries animation alone and preserves native FX PASS",
                "live switch rollback on invalid class FX and failed step clone PASS",
                "restore UI, queue each preview once and release only owned handles PASS",
                "same address and hash, reset failed pack and rebase slots from 1 to 2 PASS",
                "six missing targets only, retry failed ensure before shared_ready PASS",
                "safe original directory on load failure, creation failure and invalid index PASS",
                "DLC hero and uppercase pack, monsters excluded, live skin and preview PASS",
                "same ID combat, move and riposte animation, caster and target overrides PASS",
                "same-name recolours change only textures with zero sprite builds or step clones PASS",
                "native append and reset rebase slots while retaining live caches PASS",
                "LoadResources without palettes defers registration and preserves an existing table PASS",
                "FX-only changes and init rollback keep the original animation and step PASS",
                "new hero definition supplies the base and a separate skeleton skin keeps its FX PASS",
                "vanilla/DLC B-D filtering preserves MOD classes, extra slots, guard and idempotency PASS",
                "runtime core PASS",
            ))


if __name__ == "__main__":
    unittest.main(verbosity=2)

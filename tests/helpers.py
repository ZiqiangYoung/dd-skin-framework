"""Common build, filesystem, Proton and skin pack fixtures."""

from contextlib import contextmanager
import hashlib
from itertools import chain
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / ".build"
sys.path.insert(0, str(ROOT))
from runtime import (DEFAULT_GAME, DEFAULT_PREFIX, OVERRIDE, OVERRIDE_KEY,
                     WineRegistry, saved_override, wine_context)


COMMAND_TIMEOUT_SECONDS = 45
BUILD_TIMEOUT_SECONDS = 300
WINESERVER_EXIT_TIMEOUT_SECONDS = 30

# Independent expectations for both game builds and the WINMM export table.
EXPECTED_FUNCTIONS = 45
EXPECTED_GLOBALS = 6
EXPECTED_SYMBOLS = EXPECTED_FUNCTIONS + EXPECTED_GLOBALS
WINMM_ORDINALS = range(2, 191)  # Inclusive ordinals 2 through 190.
WINMM_ORDINAL_ONLY = 3  # The first three exports have no names.


def execute(*args, cwd=ROOT, env=None, timeout=COMMAND_TIMEOUT_SECONDS, fail=False):
    result = subprocess.run(args, cwd=cwd, env=env, timeout=timeout, capture_output=True,
                            encoding="utf-8", errors="replace")
    if (result.returncode != 0) != fail:
        raise AssertionError(f"{args} exited {result.returncode}\n{result.stdout}\n{result.stderr}")
    return result.stderr if fail else result.stdout


_build_ok = None


def ensure_test_build():
    """Share one build across the runner and all unittest module fixtures."""
    global _build_ok
    if os.environ.get("DD_SKIN_SKIP_BUILD") == "1":
        return
    if _build_ok is None:
        # Discovery continues to other modules even if the first build fails.
        _build_ok = False
        execute("bash", ROOT / "build.sh", "--test", timeout=BUILD_TIMEOUT_SECONDS)
        _build_ok = True
    elif not _build_ok:
        raise AssertionError("build.sh --test failed earlier in this process")


def resolve_skins_root():
    """Prefer an explicit location, then the sibling checkout, then the monorepo."""
    configured = os.environ.get("DD_SKIN_ZIMIK_ROOT")
    if configured is not None:
        root = Path(configured).expanduser()
        if not configured or not root.is_dir():
            raise FileNotFoundError(f"DD_SKIN_ZIMIK_ROOT is not a directory: {configured!r}")
        return root.resolve()

    sibling = ROOT.parent / "dd-zimik-skins"
    if sibling.is_dir():
        return sibling
    if any(pack.is_dir() for pack in ROOT.parent.glob("ZIMIK-SKIN-*")):
        return ROOT.parent
    return None


def require_skins_root():
    root = resolve_skins_root()
    if root is None:
        raise FileNotFoundError("ZIMIK skin packs not found. Set DD_SKIN_ZIMIK_ROOT or use --skins-root PATH.")
    return root


def snapshot(paths):
    return {path: (path.stat().st_mtime_ns, hashlib.sha256(path.read_bytes()).hexdigest())
            if path.exists() else None for path in paths}


def live_state():
    # Include additions/removals anywhere under either root, without following links.
    entries = {}
    for root in (DEFAULT_GAME, DEFAULT_PREFIX):
        if not root.is_dir():
            continue
        for path in chain((root,), root.rglob("*")):
            stat = path.lstat()
            entries[path] = (stat.st_ino, stat.st_mode, stat.st_size, stat.st_mtime_ns, stat.st_ctime_ns)
    files = []
    if DEFAULT_PREFIX in entries:
        files.extend(DEFAULT_PREFIX / name for name in ("system.reg", "user.reg", "userdef.reg",
                                                       "drive_c/DDSkinFramework/install.json"))
    if DEFAULT_GAME in entries:
        for variant in ("_windows", "_windowsnosteam"):
            files.extend(DEFAULT_GAME / variant / "win64" / name
                         for name in ("Darkest.exe", "winmm.dll", "dd_skin_framework.log"))
    return entries, snapshot(files)


def assert_live_paths_unchanged(before_entries, before_files):
    entries, files = live_state()
    changed = {path for path in before_entries.keys() | entries.keys()
               if before_entries.get(path) != entries.get(path)}
    changed.update(path for path in before_files if before_files[path] != files.get(path))
    if changed:
        raise AssertionError(f"Live game or prefix changed: {sorted(changed)}")


@contextmanager
def isolated_proton(*, registry_snapshot=False):
    """Use this game's Proton distribution, with a private prefix and server."""
    wine, env = wine_context(DEFAULT_PREFIX)
    files = Path(env["WINEDLLPATH"]).parents[1]
    template = files / "share/default_pfx"
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        root = Path(tmp)
        prefix = root / "pfx"
        shutil.copytree(template, prefix, symlinks=True)
        # The template links to Proton modules relative to its original directory.
        for source in template.rglob("*"):
            if source.is_symlink():
                link = prefix / source.relative_to(template)
                link.unlink()
                link.symlink_to(source.resolve())
        drives = prefix / "dosdevices"
        (drives / "c:").symlink_to("../drive_c")
        (drives / "z:").symlink_to("/")
        if registry_snapshot:
            for name in ("user.reg", "userdef.reg", "system.reg", ".update-timestamp"):
                shutil.copyfile(DEFAULT_PREFIX / name, prefix / name)
        env.update(WINEPREFIX=str(prefix), HOME=tmp, TMPDIR=tmp, XDG_CACHE_HOME=tmp,
                   XDG_RUNTIME_DIR=tmp, WINEDLLOVERRIDES="winmm=n,b")
        for name in ("DD_SKIN_FORCE_PROBE", "DD_SKIN_PROBE_ONLY", "DD_SKIN_VERBOSE", "DD_SKIN_LOG_PATH"):
            env.pop(name, None)
        try:
            yield root, wine, env
        finally:
            # Let the isolated server finish flushing its own registry before cleanup.
            subprocess.run([files / "bin/wineserver", "-w"], env=env,
                           timeout=WINESERVER_EXIT_TIMEOUT_SECONDS, check=True)


def run_host(root, wine, env, filename, *, proxy=False):
    """Run a Windows test host from its private directory."""
    exe = root / filename
    shutil.copyfile(BUILD / filename, exe)
    if proxy:
        shutil.copyfile(BUILD / "winmm.dll", root / "winmm.dll")
    return execute(wine, exe, cwd=root, env=env)


def slot_a(hero):
    """Locate the source slot without assuming a pack-specific prefix."""
    slot, = (path for path in hero.glob(f"*{hero.name}_A") if (path / "anim").is_dir())
    return slot


def link_assets(source, hero):
    """Share the real skeletons and slot, leaving Art private to this fixture."""
    hero.mkdir(parents=True)
    for asset in (source / "anim", source / "fx", slot_a(source)):
        (hero / asset.name).symlink_to(asset, target_is_directory=True)


def clone_anim_dir(source_anim, dest_anim, *, skip=()):
    dest_anim.mkdir(parents=True)
    for item in source_anim.iterdir():
        if item.name not in skip:
            (dest_anim / item.name).symlink_to(item)


def assert_pass_stages(case, output, stages):
    """Check complete host output lines, including the final PASS summary."""
    passed = [line for line in output.splitlines() if line.endswith(" PASS")]
    case.assertCountEqual(passed, stages, msg=output)

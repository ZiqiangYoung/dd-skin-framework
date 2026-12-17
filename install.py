#!/usr/bin/env python3
"""安装、更新或卸载 Darkest.exe 的 WINMM 代理，默认安装或更新。"""

import argparse
from contextlib import ExitStack
from dataclasses import dataclass
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from runtime import (DEFAULT_GAME, DEFAULT_PREFIX, OVERRIDE, OVERRIDE_KEY,
                     WineRegistry, saved_override, wine_context)


BINARY = Path(__file__).resolve().parent / ".build/winmm.dll"
VERSION = 1


def digest(data):
    return hashlib.sha256(data).hexdigest()


def contents(path):
    if path.is_symlink() or (path.exists() and not path.is_file()):
        raise RuntimeError(f"拒绝操作符号链接或非常规文件：{path}")
    return path.read_bytes() if path.exists() else None


def read_manifest(data, target):
    if data is None:
        return None
    entry = json.loads(data)
    if (not isinstance(entry, dict) or entry.get("version") != VERSION
            or entry.get("override_key") != OVERRIDE_KEY
            or not re.fullmatch(r"[0-9a-f]{64}", str(entry.get("sha256")))
            or "previous_override" not in entry
            or (entry["previous_override"] is not None and not isinstance(entry["previous_override"], str))):
        raise RuntimeError("安装清单无效，拒绝修改。")
    if entry.get("target") != str(target):
        raise RuntimeError(f"此 Proton 前缀已记录其他目标，请核对 --game-dir 和 --nosteam：{entry.get('target')}")
    return entry


@dataclass
class FileChange:
    path: Path
    before: bytes | None
    after: bytes | None

    def check(self):
        if contents(self.path) != self.before:
            raise RuntimeError(f"操作期间文件已变化，拒绝修改：{self.path}")

    def write(self):
        if self.after is None:
            self.check()
            self.path.unlink()
            return
        with tempfile.NamedTemporaryFile(dir=self.path.parent, delete=False) as staged:
            temporary = Path(staged.name)
            try:
                staged.write(self.after)
                staged.flush()
                os.fsync(staged.fileno())
                if self.before is None:
                    os.link(temporary, self.path)  # Atomic create, never clobber a new file.
                else:
                    self.check()
                    os.replace(temporary, self.path)
            finally:
                temporary.unlink(missing_ok=True)

    def apply(self, rollback):
        if self.before != self.after:
            self.write()
            rollback.callback(FileChange(self.path, self.after, self.before).write)


def apply_changes(manifest, dll, registry, current, desired):
    def restore_override():
        if registry.get() == desired:
            registry.set(current)

    # Keep the original override on disk until uninstall has been verified.
    with ExitStack() as rollback:
        if manifest.after is not None:
            if not manifest.path.parent.exists():
                manifest.path.parent.mkdir()
                rollback.callback(manifest.path.parent.rmdir)
            manifest.apply(rollback)
        dll.apply(rollback)
        if current != desired:
            rollback.callback(restore_override)
            registry.set(desired)
        if manifest.after is None:
            manifest.apply(rollback)
        rollback.pop_all()


def run(args, prefix):
    game = args.game_dir.expanduser().resolve()
    directory = game / ("_windowsnosteam" if args.nosteam else "_windows") / "win64"
    target = directory / "winmm.dll"
    manifest = prefix / "drive_c/DDSkinFramework/install.json"
    for parent in (directory, manifest.parent):
        if parent.resolve() != parent:
            raise RuntimeError(f"拒绝通过符号链接操作安装目录：{parent}")
    if directory.is_dir():
        for item in directory.iterdir():
            if item.name.lower() == target.name and item.name != target.name:
                raise RuntimeError(f"检测到大小写不同的同名 DLL，拒绝修改：{item}")

    old_manifest = contents(manifest)
    previous = read_manifest(old_manifest, target)
    old_dll = contents(target)
    print(f"目标：{target}")
    print(f"清单：{manifest}（{'存在' if previous else '不存在'}）")
    if args.status or args.dry_run:
        current = saved_override(prefix)
        print(f"{OVERRIDE_KEY}  winmm = {current!r}")
    if old_dll is not None and (not previous or digest(old_dll) != previous["sha256"]):
        raise RuntimeError(f"winmm.dll 不属于本框架或 SHA-256 不匹配，拒绝覆盖或删除：{target}")

    if args.status:
        if not previous:
            print("未安装")
        elif old_dll is None or current != OVERRIDE:
            print("安装不完整：DLL 缺失或加载设置已改变。")
        else:
            print(f"已安装，SHA-256 校验通过：{previous['sha256']}")
        return

    if args.uninstall and not previous:
        print("未安装，无需卸载。")
        return
    if not args.uninstall:
        if not (directory / "Darkest.exe").is_file():
            raise RuntimeError(f"找不到游戏程序：{directory / 'Darkest.exe'}")
        if not BINARY.is_file():
            raise RuntimeError("缺少 .build/winmm.dll，请先运行 build.sh。")
    if not args.dry_run:
        registry = WineRegistry(*wine_context(prefix))
        current = registry.get()
        print(f"{OVERRIDE_KEY}  winmm = {current!r}")
    if previous and current != OVERRIDE:
        raise RuntimeError("winmm 加载设置已被其他程序修改，拒绝覆盖。")
    if args.uninstall:
        desired = previous["previous_override"]
        new_dll = new_manifest = None
        plan = "卸载"
    else:
        new_dll = BINARY.read_bytes()
        desired = OVERRIDE
        entry = {
            "version": VERSION, "sha256": digest(new_dll), "target": str(target),
            "override_key": OVERRIDE_KEY,
            "previous_override": previous["previous_override"] if previous else current,
        }
        new_manifest = (json.dumps(entry, indent=2, ensure_ascii=False) + "\n").encode()
        plan = "更新" if previous else "安装"

    if args.dry_run:
        change = "删除 winmm 值" if desired is None else f"winmm = {desired!r}"
        print(f"只读预演：{plan}代理，{change}。")
        return
    apply_changes(FileChange(manifest, old_manifest, new_manifest),
                  FileChange(target, old_dll, new_dll), registry, current, desired)
    if args.uninstall and not any(manifest.parent.iterdir()):
        manifest.parent.rmdir()
    print(f"已{plan}代理。")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-dir", type=Path, default=DEFAULT_GAME, help="游戏根目录")
    parser.add_argument("--prefix", type=Path, default=DEFAULT_PREFIX, help="Proton 前缀目录（pfx）")
    parser.add_argument("--nosteam", action="store_true", help="选择 _windowsnosteam/win64")
    parser.add_argument("--dry-run", action="store_true", help="只读预演，可与 --uninstall 合用")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--status", action="store_true", help="只读检查代理安装状态和加载设置")
    mode.add_argument("--uninstall", action="store_true", help="卸载代理并恢复原加载设置")
    args = parser.parse_args()
    prefix = args.prefix.expanduser().resolve()
    if not (prefix / "system.reg").is_file() or not (prefix / "user.reg").is_file():
        raise RuntimeError(f"找不到已初始化的 Proton 前缀：{prefix}")
    # Serialize changes within a prefix without creating a lock file on read-only paths.
    fd = os.open(prefix, os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_SH if args.status or args.dry_run else fcntl.LOCK_EX)
        run(args, prefix)
    finally:
        os.close(fd)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        sys.exit(f"错误：{error}")

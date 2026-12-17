"""Locate this prefix's Proton runtime and manage only Darkest.exe's WINMM value."""

import os
from pathlib import Path
import re
import subprocess


STEAMAPPS = Path.home() / ".local/share/Steam/steamapps"


def _default_path(variable, relative):
    override = os.environ.get(variable)
    return Path(override).expanduser().absolute() if override else STEAMAPPS / relative


DEFAULT_GAME = _default_path("DD_SKIN_GAME_DIR", "common/DarkestDungeon")
DEFAULT_PREFIX = _default_path("DD_SKIN_PREFIX", "compatdata/262060/pfx")
OVERRIDE_KEY = r"HKCU\Software\Wine\AppDefaults\Darkest.exe\DllOverrides"
OVERRIDE = "native,builtin"
REG_TIMEOUT_SECONDS = 30  # Allow for Wine startup on the first registry query.


def wine_context(prefix):
    prefix = prefix.resolve()
    system32 = prefix / "drive_c/windows/system32"
    for name in ("reg.exe", "kernel32.dll"):
        modules = (system32 / name).resolve().parent
        if modules.name != "x86_64-windows":
            continue
        for relative in ("../../../bin/wine64", "../../../bin/wine", "../i386-unix/wine64"):
            wine = (modules / relative).resolve()
            if wine.is_file() and os.access(wine, os.X_OK):
                env = os.environ.copy()
                for key in ("WINESERVERSOCKET", "WINESERVER", "WINELOADER", "WINELOADERNOEXEC",
                            "WINEPRELOADRESERVE", "WINEARCH", "LD_PRELOAD"):
                    env.pop(key, None)
                env.update(WINEPREFIX=str(prefix), WINEDLLPATH=str(modules.parent), WINEDEBUG="-all")
                env.setdefault("WINEFSYNC", "1")
                return wine, env
    raise RuntimeError(f"无法从此前缀的 system32 定位对应的 Proton Wine：{prefix}")


def saved_override(prefix):
    """Read the persisted value without starting Wine (even 'reg query' can run wineboot)."""
    section = "[" + OVERRIDE_KEY.partition("\\")[2].replace("\\", "\\\\").lower() + "]"
    with (prefix / "user.reg").open(encoding="utf-8") as registry:
        if registry.readline().rstrip() != "WINE REGISTRY Version 2":
            raise RuntimeError("无法识别此前缀的 user.reg。")
        matched = False
        for line in registry:
            if line.startswith("["):
                matched = line.lower().startswith(section)
            elif matched and line.lower().startswith('"winmm"='):
                value = re.fullmatch(r'"winmm"="([^"\\]*)"', line.rstrip("\r\n"), re.I)
                if not value:
                    raise RuntimeError("winmm 不是可识别的 Wine 加载顺序字符串。")
                return value[1]
    return None


class WineRegistry:
    """Use reg.exe for the live preflight, writes and read-back verification."""

    def __init__(self, wine, environment):
        self.wine = wine
        self.environment = dict(environment, LC_ALL="C.UTF-8")

    def _reg(self, action, *arguments):
        result = subprocess.run(
            [self.wine, r"C:\windows\system32\reg.exe", action, OVERRIDE_KEY, "/v", "winmm", *arguments],
            env=self.environment, capture_output=True, timeout=REG_TIMEOUT_SECONDS,
        )
        if result.returncode:
            # A failed loader, permission error or unknown message must never mean "missing".
            if action == "query" and result.returncode == 1 and result.stdout.strip() in (
                b"reg: Unable to find the specified registry key",
                b"reg: Unable to find the specified registry value",
            ):
                return None
            detail = (result.stdout + result.stderr).decode(errors="replace").strip()
            raise RuntimeError(f"Proton reg.exe {action} 失败（{result.returncode}）：{detail}")
        return result.stdout

    def get(self):
        output = self._reg("query")
        if output is None:
            return None
        # Wine prints four spaces between fields. Keep the data verbatim, including "".
        rows = [row for row in output.splitlines() if row]
        if len(rows) == 2:
            value = re.fullmatch(rb"    winmm    REG_SZ    ([ -~]*)", rows[1], re.I)
            if value:
                return value[1].decode("ascii")
        raise RuntimeError(f"无法无损读取 winmm 的 REG_SZ 值：{output!r}")

    def set(self, value):
        if value is None:
            self._reg("delete", "/f")
        else:
            self._reg("add", "/t", "REG_SZ", "/d", value, "/f")
        if self.get() != value:
            raise RuntimeError("winmm 加载设置写入后校验失败。")

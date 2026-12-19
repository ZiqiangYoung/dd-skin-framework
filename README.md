# DD Skin Framework

## 项目简介与核心功能

DD Skin Framework 是 Linux / Steam Deck 上《暗黑地牢》的可选运行时扩展。框架通过 `Darkest.exe` 的 WINMM 代理加载，只需手动安装或卸载，不出现在游戏的 MOD 管理页面。

- **未安装或已卸载框架时**，皮肤 MOD 仍可独立运行。游戏按原生规则覆盖同职业资源，改骨皮肤可正常显示，原版皮肤可能出现骨骼错乱。
- **安装框架后**，框架为战役中的每个英雄职业登记基座槽位（原版与官方 DLC 职业默认屏蔽 B–D 槽位、仅保留 A，新职业 MOD 的基座槽位不受影响），再按战役挂载顺序追加独立皮肤。普通换色和改骨皮肤的槽位、骨骼、图集、特效和技能演出配置彼此隔离。

游戏沿用原生槽位下标、头像加载和换肤按钮。每名英雄可独立换肤，英雄面板的待机预览同步更新。框架不改写存档。启停 MOD 或调整加载顺序后，同一下标可能对应不同的独立皮肤。

## 支持环境与依赖

- Linux / Steam Deck + Proton，支持 Steam 和 NoSteam 的 Win64 `Darkest.exe`。
- Python 3.10+ 和已初始化的游戏 Proton 前缀。首次使用请先通过 Proton 启动一次游戏。
- 构建需要 Zig。脚本先在 `PATH` 中查找，再检查 `~/.local/bin/zig`。可用 `DD_SKIN_ZIG` 指定其他路径。

## 安装、使用与卸载

### 安装框架

退出游戏和模组管理器，在 `dd-skin-framework` 仓库根目录构建、安装并检查状态。

```bash
./build.sh
./ddsfctl install
./ddsfctl status
```

- 重新构建后，再次运行 `./ddsfctl install` 即可更新代理。
- 默认使用 Steam 版。NoSteam 版在每条子命令后加 `--nosteam`，例如 `./ddsfctl install --nosteam`。
- 非默认位置用 `--game-dir PATH` 指定游戏根目录，用 `--prefix PATH` 指定 Proton 的 `pfx` 目录。
- 安装或卸载时加 `--dry-run` 可只读预演，例如 `./ddsfctl uninstall --dry-run`。
- 直接运行 `./ddsfctl` 查看命令列表，用 `./ddsfctl install --help` 查看安装选项。

### 使用皮肤 MOD

可将标准结构的皮肤 MOD 直接放入游戏的 `mods/` 目录，也可通过 Steam 创意工坊订阅。

在游戏的 MOD 管理页面，可按战役启用或停用皮肤 MOD，并调整加载顺序。进入战役后，用英雄面板原有的换肤按钮选择皮肤。

### 卸载框架

退出游戏后执行以下命令，无需先将英雄换回原版皮肤。卸载会恢复原来的 WINMM 加载设置，保留已安装的 MOD。

```bash
./ddsfctl uninstall
```

## 皮肤 MOD 结构与兼容性

框架按 `heroes/<class>/` 识别独立皮肤，`<class>` 为小写职业 ID。本体、DLC、含职业定义的新职业 MOD 和不含槽位的全局修改 MOD 由游戏按原生规则加载，构成职业基座。

- 皮肤 MOD 的职业目录不含 `<class>.info.darkest`。纯换色沿用基座骨架。若提供职业级 `anim/`，需包含 `idle`、`combat` 和 `walk`，可选配阵亡动画 `dead`。
- 至少提供一个 `<prefix><class>_<A-Z>/` 槽位目录。前缀可为空，末尾为单个大写字母，例如 `crusader_A/` 或 `ZIMIK_crusader_A/`。
- 动画和特效的 `.skel` 与 `.atlas` 必须同名成对。动画 PNG 放在各槽位的 `anim/` 中，特效 PNG 与图集同放在职业目录的 `fx/` 中。文件名须与图集引用完全一致，包括大小写。
- 可在职业目录中添加 `<class>.art.darkest`，为指定技能设置动画和特效。

原版与官方 DLC 的 B–D 槽位默认隐藏，仅保留 A（若异常缺少 A 则保底保留原基座）；新职业 MOD 的全部基座槽位与各独立皮肤 MOD 的同名槽位（含 B–D）不受影响并默认并存。游戏从每个槽位目录读取 `<class>_portrait_roster.png`，缺失时使用原生占位图。`<class>_guild_header.png` 等职业共享界面资源仍按游戏原生 MOD 加载顺序决定优先级。

游戏的资源文件路径和目录路径分别受 256 字节和 512 字节限制，均包含结尾的空字符。

## Steam 启动选项与日志

日志默认写入 `Darkest.exe` 同目录的 `dd_skin_framework.log`。在 Steam 启动选项中将环境变量放在 `%command%` 前，多个变量用空格分隔。

- `DD_SKIN_VERBOSE=1 %command%` 开启详细日志，记录换肤、预览、技能动画和特效。
- `DD_SKIN_PROBE_ONLY=1 %command%` 仅探测游戏兼容性并记录日志，皮肤 MOD 按游戏原生规则加载。
- `DD_SKIN_LOG_PATH='C:\dd_skin.log' %command%` 自定义日志路径。使用 Windows 路径，父目录须已存在。

## 注意事项

- 框架只改变运行时显示，不修改技能数值或存档格式。
- 每个 Proton 前缀只记录一个代理目标。在 Steam 与 NoSteam 之间切换前，先卸载当前版本的代理。
- 阵亡骨架缺失、损坏或囚徒奇物所需的自定义骨架无法加载时，框架会回退到原版显示。
- 安装程序拒绝覆盖或删除不属于本框架的 `winmm.dll`。安装后若其他程序改动了 DLL 加载设置，更新或卸载会停止。

## 构建与测试

- `./build.sh` 构建代理。
- `./build.sh --test` 同时构建测试程序，仅运行纯离线原生测试，无需外部皮肤包。
- `python3 tests/run_tests.py` 运行完整集成测试。
- `python3 tests/run_tests.py --list` 列出可用的功能套件。
- `python3 tests/run_tests.py <suite>` 运行指定套件，将 `<suite>` 替换为列表中的名称。

完整集成测试还需要 GNU `objdump`、Steam 和 NoSteam 游戏程序、已初始化的 Proton 前缀及外部 ZIMIK 皮肤包。

- 用 `python3 tests/run_tests.py --skins-root PATH` 或环境变量 `DD_SKIN_ZIMIK_ROOT` 指定包含 `ZIMIK-SKIN-*` 的 `dd-zimik-skins` 目录。未指定时自动探测同级目录 `../dd-zimik-skins`。
- 用 `DD_SKIN_GAME_DIR` 和 `DD_SKIN_PREFIX` 分别覆盖默认游戏目录和 Proton 前缀（`pfx`）。

测试使用隔离的临时前缀，不修改实际游戏目录或 Proton 前缀。

#!/usr/bin/env bash
set -euo pipefail

framework_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
if [[ -n "${DD_SKIN_ZIG:-}" ]]; then
    zig="$DD_SKIN_ZIG"
elif command -v zig >/dev/null 2>&1; then
    zig="$(command -v zig)"
elif [[ -x "$HOME/.local/bin/zig" ]]; then
    zig="$HOME/.local/bin/zig"
else
    echo "zig not found in PATH or ~/.local/bin/zig (set DD_SKIN_ZIG=/path/to/zig)" >&2
    exit 1
fi

src="$framework_dir/src"
build="$framework_dir/.build"
mkdir -p -- "$build"
export ZIG_GLOBAL_CACHE_DIR="$build/zig-cache"
export ZIG_LOCAL_CACHE_DIR="$build/zig-local-cache"
export TMPDIR="$build"

# Keep the C lookup table and assembly slots in the same order as the .def.
awk '$2 ~ /^@[0-9]+$/ {
    printf "WINMM_EXPORT(%s, %d, %d)\n", $1, slot++, ($3 == "NONAME" ? substr($2, 2) : 0)
}' "$src/winmm.def" > "$build/winmm_exports.inc"

flags=(-O2 -Wall -Wextra -Werror)
cc=("$zig" cc -target x86_64-windows-gnu "${flags[@]}")
scanner=("$src/pe_scanner.c" "$src/targets.c")
skins=("$src/art_parser.c" "$src/skin_pack.c")
runtime=("$src"/skin_{runtime,campaign,registry,sprites,scenes,combat}.c)
runtime_objects=()
for source in "${runtime[@]}"; do
    name="${source##*/}"
    runtime_objects+=("$build/${name%.c}.o")
done
objects=()
for source in "$src/proxy_winmm.c" "$src/probe_main.c" "$src/log.c" "$src/hook.c" "${runtime[@]}" "${scanner[@]}" "${skins[@]}"; do
    name="${source##*/}"
    object="$build/${name%.c}.o"
    "${cc[@]}" -std=c11 -ffreestanding -I"$build" -c "$source" -o "$object"
    objects+=("$object")
done
"${cc[@]}" -I"$build" -c "$src/proxy_winmm_stubs.S" -o "$build/proxy_winmm_stubs.o"
objects+=("$build/proxy_winmm_stubs.o")

# Use the Win32 entry point directly, without CRT startup or TLS callbacks.
"${cc[@]}" -shared -nostdlib -Wl,--entry,DllMain -s \
    "${objects[@]}" "$src/winmm.def" -lkernel32 -o "$build/winmm.dll"

# Use Zig's musl so the native probe is independent of the host glibc version.
native=("$zig" cc -target native-linux-musl -std=c11 "${flags[@]}" -I"$src")
"${native[@]}" "${scanner[@]}" "$framework_dir/tests/offline_probe.c" -o "$build/offline_probe"
if [[ "${1:-}" == --test ]]; then
    "${native[@]}" "${scanner[@]}" "$framework_dir/tests/scanner_test.c" -o "$build/scanner_test"
    "${native[@]}" "${skins[@]}" "$framework_dir/tests/skin_pack_test.c" -o "$build/skin_pack_test"
    "${cc[@]}" -std=c11 "$framework_dir/tests/winmm_test_host.c" -lwinmm -o "$build/winmm_test_host.exe"
    "${cc[@]}" -std=c11 -I"$src" "$framework_dir/tests/hook_test.c" "$build/hook.o" -o "$build/hook_test.exe"
    # Link the same freestanding modules into the DLL and the Win64 mock hosts.
    host_objects=("${runtime_objects[@]}" "$build"/{log,hook,art_parser,skin_pack}.o)
    "${cc[@]}" -std=c11 -I"$src" "$framework_dir/tests/runtime_attach_test.c" \
        "${host_objects[@]}" "$build"/{targets,pe_scanner}.o -o "$build/runtime_attach_test.exe"
    "${cc[@]}" -std=c11 -I"$src" "$framework_dir/tests/runtime_core_test.c" \
        "${host_objects[@]}" -o "$build/runtime_core_test.exe"
    "${cc[@]}" -std=c11 -I"$src" "$framework_dir/tests/combat_skills_test.c" \
        "${host_objects[@]}" -lwinmm -o "$build/combat_skills_test.exe"
    "${cc[@]}" -std=c11 -I"$src" "$framework_dir/tests/roster_scenes_test.c" \
        "${host_objects[@]}" -lwinmm -o "$build/roster_scenes_test.exe"
    "${cc[@]}" -std=c11 -I"$src" "$framework_dir/tests/skin_pack_test.c" \
        "$build/art_parser.o" "$build/skin_pack.o" -o "$build/skin_pack_test.exe"
    "$build/scanner_test"
    "$build/skin_pack_test" --synthetic-only
fi

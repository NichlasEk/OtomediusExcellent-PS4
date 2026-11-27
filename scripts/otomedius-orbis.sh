#!/usr/bin/env bash
set -euo pipefail
if (( $# != 1 )); then
    echo "Usage: $0 directory/from/otomedius-codegen.sh" >&2
    exit 2
fi
run=$(realpath -e -- "$1")
cd "$(dirname "$(realpath "$0")")/../../.."
g="$run/generated"
compilation="$g/otomedius_excellent_register.cpp"
[[ -r "$compilation" && -r "$g/otomedius_excellent_init.cpp" ]] ||
    { echo "Expected generated ReXGlue sources in $g" >&2; exit 1; }

out=$(mktemp -d "$run/orbis.XXXXXXXX")
printf '%s\n' "$out"
export ORBIS_JOBS=${ORBIS_JOBS:-3}
optimization=${OTOMEDIUS_PPC_OPT:-1}
[[ $optimization =~ ^[012]$ ]] || { echo "OTOMEDIUS_PPC_OPT must be 0, 1 or 2" >&2; exit 2; }
compile_seconds=360
if (( optimization )); then compile_seconds=1800; fi
scope=(systemd-run --user --scope --quiet -p MemoryMax=6G -p MemorySwapMax=0 timeout -k 5s "${compile_seconds}s")
"${scope[@]}" scripts/rex-orbis-build.sh --objects "$out" \
    "$g"/otomedius_excellent_recomp.*.cpp "$g/otomedius_excellent_init.cpp" "$compilation" "-O$optimization" \
    > "$out/compile.log" 2>&1

ld.lld -m elf_x86_64 -r "$out"/*.cpp.o -o "$out/otomedius_excellent.o"
llvm-nm --defined-only --format=posix "$out/otomedius_excellent.o" > "$out/defined.txt"
rg -q '^xstart [TW] ' "$out/defined.txt"
llvm-nm --undefined-only --demangle --format=posix "$out/otomedius_excellent.o" > "$out/unresolved.txt"
printf 'Orbis relocatable object: %s/otomedius_excellent.o\n' "$out"
printf 'Runtime and system symbols: %s/unresolved.txt\n' "$out"

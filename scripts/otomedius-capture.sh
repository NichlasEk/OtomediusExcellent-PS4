#!/usr/bin/env bash
set -euo pipefail
if (( $# < 2 || $# > 3 )); then
    echo "Usage: $0 host-title-executable Orbis-object-directory [game-root]" >&2
    exit 2
fi
host=$(realpath -e -- "$1")
obj=$(realpath -e -- "$2")
root=$(realpath -e -- "${3:-/run/media/nichlas/Titan/XBOX360/Otomedius/Otumedius/Otomedius}")
cd "$(dirname "$(realpath "$0")")/../../.."
workspace=$PWD
capture="$workspace/titles/otomedius-excellent/capture-boot.gdb"
expected=8c219e3f5ce77a0efdee8c51f53f40fc33946f48367628ccd77e3c28e7dc3fda
digest=$(sha256sum < "$root/default.xex")
[[ ${digest%% *} == "$expected" ]] || { echo "XEX hash mismatch" >&2; exit 1; }
out=$(mktemp -d "$(dirname "$obj")/boot-input.XXXXXXXX")
mkdir "$out/profile"
printf '%s\n' "$out"
cat > "$out/offsets.cpp" <<'CPP'
#include <cstdio>
#include <cstddef>
#include <rex/ppc/context.h>
int main() {
    std::printf("%zu %zu %zu %zu %zu\n", offsetof(PPCContext, r1), offsetof(PPCContext, r3),
                offsetof(PPCContext, r4), offsetof(PPCContext, r13), offsetof(PPCContext, lr));
}
CPP
clang++ -std=c++23 -I.deps/rexglue-sdk/include -I.deps/rexglue-sdk/thirdparty/simde \
    "$out/offsets.cpp" -o "$out/offsets"
"$out/offsets" > "$out/offsets.txt"
awk '/^__imp__/ {print $1}' "$obj/unresolved.txt" | sort -u > "$out/imports.txt"
nm -D --defined-only "$(dirname "$host")"/librex*.so |
    awk '/__imp__/ {print $NF}' | sort -u > "$out/host-imports.txt"
comm -12 "$out/imports.txt" "$out/host-imports.txt" > "$out/trace-symbols.txt"
cd "$out"
ulimit -c 0
systemd-run --user --scope --quiet -p MemoryMax=4G -p MemorySwapMax=0 \
    timeout -k 3s 45s gdb -nx --batch -x "$capture" --args "$host" \
    --game_data_root="$root" --user_data_root="$out/profile" --title.game_writable=false \
    --ui.driver=none --gpu.driver=null --apu.driver=none --hid.drivers=none > capture.log 2>&1
rg -q '^import 24 ' capture.log

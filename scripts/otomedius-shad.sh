#!/usr/bin/env bash
set -euo pipefail
if (( $# != 1 )); then
    echo "Usage: $0 path/to/eboot.bin" >&2
    exit 2
fi
eboot=$(realpath -e -- "$1")
shad=${SHADPS4:-/home/nichlas/shadPS4/build-validation/shadps4}
out=$(mktemp -d "$(dirname "$(dirname "$eboot")")/shad.XXXXXXXX")
mkdir "$out/profile"
printf '%s\n' "$out/shad.log"
export SDL_VIDEODRIVER=wayland QT_QPA_PLATFORM=wayland
ulimit -c 0
status=0
systemd-run --user --scope --quiet -p MemoryMax=3G -p MemorySwapMax=0 \
    timeout -k 3s 25s "$shad" --override-root "$out/profile" -g "$eboot" \
    > "$out/shad.log" 2>&1 || status=$?
if ! rg -q 'OTOMEDIUS WORKER CHECKPOINT PASS workers=3 waiting=3' "$out/shad.log" ||
   ! rg -q 'OTOMEDIUS XENOS RING gpu=[0-9a-f]+ bytes=32768' "$out/shad.log" ||
   ! rg -q 'OTOMEDIUS XENOS SUBMISSION PASS start=0 end=22 words=22' "$out/shad.log" ||
   ! rg -q 'OTOMEDIUS XENOS SUBMISSION PASS start=22 end=25 words=3 .*masked_points=24' "$out/shad.log" ||
   ! rg -q 'OTOMEDIUS XENOS IRQ RETURN cpu=2' "$out/shad.log" ||
   ! rg -q 'OTOMEDIUS XENOS SWAP QUEUED 1280x720 gpu=[0-9a-f]+ format=6' "$out/shad.log"; then
    tail -25 "$out/shad.log" >&2
    exit 1
fi
rg 'OTOMEDIUS (WORKER CHECKPOINT PASS|XENOS (RING|WRITEBACK|SHADER|SUBMISSION PASS|IRQ RETURN|SWAP))' "$out/shad.log"
printf 'shadPS4 status %s\n' "$status"
if (( status == 133 )); then
    rg -F 'OTOMEDIUS STOP ' "$out/shad.log"
elif (( status != 0 && status != 124 )); then
    exit "$status"
fi

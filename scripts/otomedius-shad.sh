#!/usr/bin/env bash
set -euo pipefail
play=false
if [[ ${1:-} == --play ]]; then
    play=true
    shift
    if (( $# == 0 )); then
        set -- "$(dirname "$(realpath "$0")")/../../../private/otomedius-excellent/play/app/eboot.bin"
    fi
fi
if (( $# != 1 )); then
    echo "Usage: $0 path/to/eboot.bin | $0 --play [path/to/eboot.bin]" >&2
    exit 2
fi
eboot=$(realpath -e -- "$1")
shad=${SHADPS4:-/home/nichlas/shadPS4/build-validation/shadps4}
game_root=${OTOMEDIUS_GAME_ROOT:-/run/media/nichlas/Titan/XBOX360/Otomedius/Otumedius/Otomedius}
game_root=$(realpath -e -- "$game_root")
[[ -f "$game_root/default.xex" ]] || { echo "Missing default.xex in game root" >&2; exit 1; }
save_root=${OTOMEDIUS_SAVE_ROOT:-"$(dirname "$(realpath "$0")")/../../../private/otomedius-excellent/shad-saves"}
save_root=$(realpath -m -- "$save_root")
if [[ "$save_root/" == "$game_root/"* || "$game_root/" == "$save_root/"* ]]; then
    echo "Choose a save directory separate from the game source" >&2
    exit 1
fi
mkdir -p -m 700 -- "$save_root"
# The shad mount exposes files through the kernel ABI but has no statvfs export.
read -r blocks available block_size < <(stat -f --format='%b %a %S' "$save_root")
capacity=$(mktemp "$save_root/.capacity.XXXXXXXX")
printf '%s %s\n' "$((blocks*block_size))" "$((available*block_size))" > "$capacity"
mv -f -- "$capacity" "$save_root/.capacity"
seconds=${OTOMEDIUS_SHAD_SECONDS:-25}
limit=()
if ! "$play"; then
    [[ $seconds =~ ^[1-9][0-9]*$ ]] || { echo "OTOMEDIUS_SHAD_SECONDS must be a positive integer" >&2; exit 2; }
    limit=(timeout -k 3s "${seconds}s")
fi
out=$(mktemp -d "$(dirname "$(dirname "$eboot")")/shad.XXXXXXXX")
mkdir "$out/profile"
printf '%s\n' "$out/shad.log"
export SDL_VIDEODRIVER=wayland QT_QPA_PLATFORM=wayland
ulimit -c 0
status=0
systemd-run --user --scope --quiet -p MemoryMax=3G -p MemorySwapMax=0 \
    "${limit[@]}" "$shad" --override-root "$out/profile" -g "$eboot" --mount "$game_root" /otodata --mount "$save_root" /otosave \
    > "$out/shad.log" 2>&1 || status=$?
if "$play"; then
    if rg -F 'OTOMEDIUS STOP ' "$out/shad.log"; then exit 1; fi
    exit "$status"
fi
rg 'OTOMEDIUS (WORKER CHECKPOINT PASS|XENOS (RING|WRITEBACK|SHADER|SUBMISSION PASS|IRQ RETURN|LINKED LIST|VBLANK PASS|SWAP|FENCE|DRAW)|VIDEOOUT FLIP|PAD (OPEN|STATE PASS)|AUDIO (CLIENT|PCM PASS)|FILE READ PASS)' \
   "$out/shad.log" || true
printf 'shadPS4 status %s\n' "$status"
# The command thread may consume the two startup doorbells in one batch.
startup_packets() {
    rg -q 'OTOMEDIUS XENOS SUBMISSION PASS start=0 end=25 words=25 me_words=18 .*masked_points=24' "$out/shad.log" ||
        { rg -q 'OTOMEDIUS XENOS SUBMISSION PASS start=0 end=22 words=22 me_words=18' "$out/shad.log" &&
          rg -q 'OTOMEDIUS XENOS SUBMISSION PASS start=22 end=25 words=3 .*masked_points=24' "$out/shad.log"; }
}
if ! rg -q 'OTOMEDIUS WORKER CHECKPOINT PASS workers=3 waiting=3' "$out/shad.log" ||
   ! rg -q 'OTOMEDIUS XENOS RING gpu=[0-9a-f]+ bytes=32768' "$out/shad.log" ||
   ! startup_packets ||
   ! rg -q 'OTOMEDIUS XENOS IRQ RETURN cpu=2' "$out/shad.log" ||
   ! rg -q 'OTOMEDIUS XENOS SWAP QUEUED 1280x720 gpu=[0-9a-f]+ format=6' "$out/shad.log" ||
   ! rg -q 'OTOMEDIUS AUDIO PCM PASS frame=[0-9]+ stereo=256 rate=48000' "$out/shad.log" ||
   ! rg -q 'OTOMEDIUS FILE READ PASS handle=[0-9a-f]+ bytes=126 offset=0' "$out/shad.log"; then
    tail -25 "$out/shad.log" >&2
    exit 1
fi
if (( status == 133 )); then
    rg -F 'OTOMEDIUS STOP ' "$out/shad.log"
elif (( status != 0 && status != 124 )); then
    exit "$status"
fi

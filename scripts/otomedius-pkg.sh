#!/usr/bin/env bash
set -euo pipefail
if (( $# < 1 || $# > 2 )); then
    echo "Usage: $0 path/to/eboot.bin [output-dir]" >&2
    exit 2
fi
eboot=$(realpath -e -- "$1")
[[ -f "$eboot" ]] || { echo "Missing eboot.bin: $eboot" >&2; exit 1; }
root=$(realpath "$(dirname "$(realpath "$0")")/../../..")
icon="$root/titles/otomedius-excellent/assets/icon0.png"
[[ -f "$icon" ]] || { echo "Missing icon0.png: $icon" >&2; exit 1; }

export OO_PS4_TOOLCHAIN=${OO_PS4_TOOLCHAIN:-/opt/openorbis/OpenOrbis/PS4Toolchain}
sdk=$OO_PS4_TOOLCHAIN
sample="$sdk/samples/hello_world"
tool="$sdk/bin/linux/PkgTool.Core"

out_dir=${2:-"$(dirname "$(dirname "$eboot")")"}
mkdir -p "$out_dir"
out_dir=$(realpath "$out_dir")

export DOTNET_BUNDLE_EXTRACT_BASE_DIR="$out_dir/.dotnet"
stage=$(mktemp -d "$out_dir/pkg-stage.XXXXXXXX")
trap 'rm -rf "$stage"' EXIT

cd "$stage"
mkdir -p sce_sys/about sce_module
cp "$eboot" eboot.bin
cp "$sample/sce_sys/about/right.sprx" sce_sys/about/
cp "$sample/sce_module/"{libc,libSceFios2}.prx sce_module/
magick "$icon" -resize 512x512! -strip PNG24:sce_sys/icon0.png

title_id="OTMD00001"
content_id="IV0000-${title_id}_00-OTOMEDIUSEXCELL0"
sfo="sce_sys/param.sfo"
"$tool" sfo_new "$sfo"
set_entry() {
    "$tool" sfo_setentry "$sfo" "$1" --type "$2" --maxsize "$3" --value "$4"
}
set_entry APP_TYPE Integer 4 1
set_entry APP_VER Utf8 8 01.00
set_entry ATTRIBUTE Integer 4 0
set_entry CATEGORY Utf8 4 gd
set_entry CONTENT_ID Utf8 48 "$content_id"
set_entry DOWNLOAD_DATA_SIZE Integer 4 0
set_entry SYSTEM_VER Integer 4 0
set_entry TITLE Utf8 128 "Otomedius Excellent"
set_entry TITLE_ID Utf8 12 "$title_id"
set_entry VERSION Utf8 8 01.00

files=(
    eboot.bin
    sce_sys/param.sfo
    sce_sys/icon0.png
    sce_sys/about/right.sprx
    sce_module/libc.prx
    sce_module/libSceFios2.prx
)
"$sdk/bin/linux/create-gp4" -out pkg.gp4 --content-id="$content_id" --files "${files[*]}"
"$tool" pkg_build pkg.gp4 .
pkg="${content_id}.pkg"
"$tool" pkg_validate "$pkg"
"$tool" pkg_extract "$pkg" extracted
for file in eboot.bin sce_module/libc.prx sce_module/libSceFios2.prx sce_sys/about/right.sprx; do
    cmp "$file" "extracted/uroot/$file"
done

dest="$out_dir/$pkg"
mv -f "$pkg" "$dest"
sha256sum "$dest"
echo "$dest"

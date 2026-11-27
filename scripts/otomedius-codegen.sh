#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$(realpath "$0")")/../../.."

backend=${1:-rex}
xex=${2:-'/run/media/nichlas/Titan/XBOX360/Otomedius/Otumedius/Otomedius/default.xex'}
expected=8c219e3f5ce77a0efdee8c51f53f40fc33946f48367628ccd77e3c28e7dc3fda
case "$backend" in
    rex|xenon) ;;
    *) echo "Usage: $0 [rex|xenon] [path/to/default.xex]" >&2; exit 2 ;;
esac

verify_xex() {
    local digest
    digest=$(sha256sum < "$1")
    if [[ ${digest%% *} != "$expected" ]]; then
        echo "Expected Otomedius Excellent USA, media 244A2C90, version 0.0.0.4" >&2
        return 1
    fi
}

verify_xex "$xex"
mkdir -p private/otomedius-excellent
run=$(mktemp -d "$PWD/private/otomedius-excellent/$backend.XXXXXXXX")
cp -- "$xex" "$run/default.xex"
verify_xex "$run/default.xex"
mkdir "$run/generated"
printf '%s\n' "$run"

title=titles/otomedius-excellent
scope=(systemd-run --user --scope --quiet -p MemoryMax=5G -p MemorySwapMax=0 timeout -k 5s 180s)
if [[ $backend == rex ]]; then
    cp "$title/rex_manifest.toml" "$run/otomedius_excellent_manifest.toml"
    "${scope[@]}" .deps/rexglue-sdk/out/linux-amd64/rexglue codegen "$run/otomedius_excellent_manifest.toml" \
        > "$run/codegen.log" 2>&1
else
    cp "$title/xenon.toml" "$run/xenon.toml"
    tool=build/tools/xenon
    "${scope[@]}" "$tool/XenonAnalyse/XenonAnalyse" "$run/default.xex" "$run/switch-tables.toml" \
        > "$run/analyse.log" 2>&1
    "${scope[@]}" "$tool/XenonRecomp/XenonRecomp" "$run/xenon.toml" .deps/xenonrecomp/XenonUtils/ppc_context.h \
        > "$run/codegen.log" 2>&1
    if rg -q '^Unrecognized instruction' "$run/codegen.log"; then
        echo "XenonRecomp reported unsupported PPC instructions. See $run/codegen.log" >&2
        exit 1
    fi
fi

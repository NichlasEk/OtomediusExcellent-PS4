#!/usr/bin/env bash
set -euo pipefail
if (( $# != 2 )); then
    echo "Usage: $0 Orbis-object-directory boot-input-directory" >&2
    exit 2
fi
obj=$(realpath -e -- "$1")
input=$(realpath -e -- "$2")
cd "$(dirname "$(realpath "$0")")/../../.."
sdk=${OO_PS4_TOOLCHAIN:-/opt/openorbis/OpenOrbis/PS4Toolchain}
export OO_PS4_TOOLCHAIN="$sdk"
out=$(mktemp -d "$(dirname "$obj")/boot.XXXXXXXX")
mkdir -p "$out/app/sce_module"
cp "$sdk/samples/hello_world/sce_module/"{libc,libSceFios2}.prx "$out/app/sce_module/"
printf '%s\n' "$out"

# The diagnostic FSELF includes a local title snapshot.
(
    cd "$input"
    ld.lld -m elf_x86_64 -r -b binary image.bin header.bin pcr.bin loader.bin -o "$out/input.o"
)
llvm-objcopy --rename-section .data=.rodata,alloc,load,readonly,data,contents "$out/input.o"

source=titles/otomedius-excellent/orbis-boot.cpp
awk '
  FNR == NR && /^REX_EXTERN\(__imp__[a-zA-Z0-9_]+\)/ {
      name = $0
      sub(/^REX_EXTERN\(/, "", name)
      sub(/\).*/, "", name)
      defined[name] = 1
  }
  FNR != NR && /^__imp__[a-zA-Z0-9_]+ U / && !defined[$1] {
      printf "REX_EXTERN(%s) { unbound(\"%s\", ctx); }\n", $1, $1
  }
' <(cat "$source" titles/otomedius-excellent/orbis-{audio,files,pad,storage}.inc) \
    "$obj/unresolved.txt" > "$out/unbound.inc"
# The SDK file also contains host-only std::format helpers. Compile its standalone
# Xbox error conversion namespace against the Orbis C++ library.
sed -n '/^namespace rex::kernel::xboxkrnl {$/,$p' .deps/rexglue-sdk/src/base/status.cpp > "$out/ntstatus.inc"
grep -q '^u32 RtlNtStatusToDosError(' "$out/ntstatus.inc"
g="$(dirname "$obj")/generated"
rex_src=.deps/rexglue-sdk/src
shader_dir="$out/gpu/xenos/pipeline/shader"
mkdir -p "$shader_dir"
cp "$rex_src"/gpu/xenos/pipeline/shader/interpreter.{cpp,h} "$shader_dir/"
patch --quiet -d "$shader_dir" -p0 < titles/otomedius-excellent/shader-memory.patch
extra_flags=()
extra_libs=(-lc -lkernel -lc++ -lc++abi -lm -lSceAudioOut -lSceVideoOut -lScePad -lSceUserService)
if [[ ${OTOMEDIUS_GNM:-0} == 1 ]]; then
    gnm_root=${OTOMEDIUS_GNM_ROOT:-/run/media/nichlas/Kingston1TB/gears-of-war-2-ps4}
    graphics="$gnm_root/out/ps4/graphics"
    stack="$gnm_root/out/ps4/native"
    extra_flags+=(-DOTOMEDIUS_GNM=1 -I"$gnm_root/ps4/graphics")
    extra_libs=(
        "$graphics/libc_threads.o"
        --wrap=sceVideoOutSubmitFlip --wrap=sceKernelWaitEqueue
        --wrap=sceVideoOutOpen --wrap=sceVideoOutClose
        --start-group
        "$graphics/libgow2-graphics.a"
        "$stack/vulkan-ps4/libvulkan_ps4.a"
        "$stack/opengnm/libopengnm.a"
        "$stack/libpsbc-private.a"
        "$stack/glslang-orbis/libglslang-ps4.a"
        --end-group
        -lc -lkernel -lc++ -lc++abi -lunwind -lm
        -lSceGnmDriver -lSceVideoOut -lSceSysmodule -lSceSystemService
        -lSceUserService -lScePad -lSceAudioOut
    )
fi
scripts/rex-orbis-build.sh --objects "$out" "$source" "$shader_dir/interpreter.cpp" "$rex_src/xenos/ucode.cpp" "$rex_src/xenos/format.cpp" \
    -DNDEBUG -I"$out" -I"$rex_src" \
    -I"$g" -I"$out" "${extra_flags[@]}"
sed -e 's/\*(\.data)/\*(.data .data.*)/' \
    -e 's/\*(\.text \.text\.\*)/*(.text .text.* rexguest)/' "$sdk/link.x" > "$out/link.x"
ld.lld --wrap=memcmp -m elf_x86_64 -pie --script "$out/link.x" --eh-frame-hdr \
    -L"$sdk/lib" "$sdk/lib/crt1.o" "$out/orbis-boot.cpp.o" "$out/interpreter.cpp.o" "$out/ucode.cpp.o" "$out/format.cpp.o" "$obj/otomedius_excellent.o" "$out/input.o" \
    "${extra_libs[@]}" -o "$out/app.elf"
create_fself=${OTOMEDIUS_CREATE_FSELF:-/run/media/nichlas/Kingston1TB/ut99-orbis/build/create-fself-current}
[[ -x "$create_fself" ]] || create_fself="$sdk/bin/linux/create-fself"
"$create_fself" -in="$out/app.elf" -out="$out/app.oelf" \
    --eboot "$out/app/eboot.bin" --paid 0x3800000000000011
sha256sum "$out/app/eboot.bin"

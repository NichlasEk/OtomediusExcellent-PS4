#!/usr/bin/env python3
"""
Builds the Otomedius Excellent EutherPort browser WASM reference toolchain and assets:
  1. otomedius-lifter.{js,wasm} (Emscripten 7.0.5)
  2. fself.js (esbuild bundle of @bjorn3/browser_wasi_shim + convert.mjs)
  3. Clean precompiled PS4 runtime objects (orbis-boot, interpreter, ucode, format)
  4. headers.tar (only public headers for wasm-clang, 0 copyrighted files)
  5. link.tar (only clean PS4 runtime + OpenOrbis libs + link.x, 0 copyrighted files)
  6. Lifts default.xex via otomedius-lifter.wasm -> compiles 77 units via wasm-clang -> objects.tsv
  7. Links app.elf via wasm-ld + converts to FSELF via create-fself.wasm -> fixture/eboot.bin + executable.tsv
"""
import concurrent.futures
import gzip
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tarfile
import time

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
EUTHERPORT_DIR = SCRIPT_DIR.parent
TITLE_DIR = EUTHERPORT_DIR.parent
XENON_ROOT = TITLE_DIR.parent.parent

TOOLS_DIR = pathlib.Path(os.environ.get("EUTHERPORT_TOOLS", "/run/media/nichlas/Kingston1TB/EutherPort/tools"))
EMSDK_DIR = TOOLS_DIR / "emsdk"
WASM_CLANG_DIR = TOOLS_DIR / "wasm-clang"
CLANG8_HEADERS = TOOLS_DIR / "clang8-headers"
CREATE_FSELF_WASM = TOOLS_DIR / "create-fself.wasm"
NODE_TOOLS = TOOLS_DIR / "node-tools"
ESBUILD = NODE_TOOLS / "node_modules/.bin/esbuild"

SDK = pathlib.Path(os.environ.get("OO_PS4_TOOLCHAIN", "/opt/openorbis/OpenOrbis/PS4Toolchain"))
GNM_ROOT = pathlib.Path(os.environ.get("OTOMEDIUS_GNM_ROOT", "/run/media/nichlas/Kingston1TB/gears-of-war-2-ps4"))
XEX_PATH = pathlib.Path(os.environ.get(
    "OTOMEDIUS_XEX",
    str(XENON_ROOT / "private/otomedius-excellent/rex.kEPSYRBy/default.xex"),
))
EXPECTED_XEX_SHA256 = "8c219e3f5ce77a0efdee8c51f53f40fc33946f48367628ccd77e3c28e7dc3fda"

REF_DIR = XENON_ROOT / "private/otomedius-excellent/eutherport-ref"
LIFTER_WASM_BUILD = REF_DIR / "lifter-wasm"
GEN_DIR = REF_DIR / "generated"
BOOT_DIR = REF_DIR / "boot"
OBJ_DIR = REF_DIR / "objects"
RT_DIR = REF_DIR / "runtime"
STAGE_DIR = REF_DIR / "stage"
FIXTURE_DIR = REF_DIR / "fixture"


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run(cmd, cwd=None, env=None):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run(cmd, cwd=cwd, env=env, check=True)


def write_deterministic_tar(tar_path: pathlib.Path, entries: list[tuple[str, bytes]]):
    import io
    entries = sorted(entries, key=lambda kv: kv[0])
    dirs = set()
    for arcname, _ in entries:
        parts = arcname.split("/")
        for i in range(1, len(parts)):
            dirs.add("/".join(parts[:i]))
    with tarfile.open(tar_path, "w", format=tarfile.GNU_FORMAT) as tf:
        for d in sorted(dirs):
            ti = tarfile.TarInfo(name=d)
            ti.type = tarfile.DIRTYPE
            ti.mtime = 0
            ti.mode = 0o755
            ti.uid = 0
            ti.gid = 0
            ti.uname = ""
            ti.gname = ""
            tf.addfile(ti)
        for arcname, data in entries:
            ti = tarfile.TarInfo(name=arcname)
            ti.size = len(data)
            ti.mtime = 0
            ti.mode = 0o644
            ti.uid = 0
            ti.gid = 0
            ti.uname = ""
            ti.gname = ""
            tf.addfile(ti, io.BytesIO(data))


def build_lifter_wasm():
    print("\n=== [1/7] Building otomedius-lifter.wasm (Emscripten) ===", flush=True)
    env = os.environ.copy()
    bash_cmd = (
        f'source "{EMSDK_DIR}/emsdk_env.sh" >/dev/null 2>&1 && '
        f'emcmake cmake -S "{EUTHERPORT_DIR}/lifter" -B "{LIFTER_WASM_BUILD}" -G Ninja && '
        f'cmake --build "{LIFTER_WASM_BUILD}" -j{os.cpu_count() or 8}'
    )
    run(["bash", "-c", bash_cmd], env=env)
    shutil.copy2(LIFTER_WASM_BUILD / "otomedius-lifter.js", STAGE_DIR / "otomedius-lifter.js")
    shutil.copy2(LIFTER_WASM_BUILD / "otomedius-lifter.wasm", STAGE_DIR / "otomedius-lifter.wasm")


def build_fself_bundle():
    print("\n=== [2/7] Bundling fself.js ===", flush=True)
    env = os.environ.copy()
    env["NODE_PATH"] = str(NODE_TOOLS / "node_modules")
    run([
        str(ESBUILD),
        str(SCRIPT_DIR / "convert.mjs"),
        "--bundle",
        "--format=iife",
        "--global-name=OtomediusFself",
        f"--outfile={STAGE_DIR}/fself.js",
    ], env=env)


def lift_xex_in_wasm():
    print("\n=== [3/7] Lifting default.xex inside otomedius-lifter.wasm ===", flush=True)
    if (GEN_DIR / "otomedius_excellent_init.cpp").exists() and (BOOT_DIR / "image.bin").exists():
        print("  (already lifted, skipping)", flush=True)
        return
    digest = sha256_file(XEX_PATH)
    if digest != EXPECTED_XEX_SHA256:
        raise SystemExit(f"default.xex SHA-256 mismatch: {digest} != {EXPECTED_XEX_SHA256}")
    GEN_DIR.mkdir(parents=True, exist_ok=True)
    BOOT_DIR.mkdir(parents=True, exist_ok=True)
    js = r"""
const fs = require('fs'), path = require('path'), vm = require('vm');
const [lifterJs, manifestPath, xexPath, genDir, bootDir] = process.argv.slice(2);
const wasmBytes = fs.readFileSync(lifterJs.replace(/\.js$/, '.wasm'));
vm.runInThisContext(fs.readFileSync(lifterJs, 'utf8') + '\nglobalThis.__OtomediusLifter = OtomediusLifter;');
(async () => {
  const t0 = Date.now();
  const mod = await globalThis.__OtomediusLifter({ locateFile: () => lifterJs.replace(/\.js$/, '.wasm') });
  mod.FS.mkdir('/work');
  mod.FS.mkdir('/work/generated');
  mod.FS.mkdir('/work/boot');
  mod.FS.writeFile('/work/rex_manifest.toml', fs.readFileSync(manifestPath));
  mod.FS.writeFile('/work/default.xex', fs.readFileSync(xexPath));
  const rc = mod.callMain(['/work/rex_manifest.toml', '/work/default.xex', '/work/boot']);
  if (rc !== 0) process.exit(rc);
  for (const f of mod.FS.readdir('/work/generated')) {
    if (f === '.' || f === '..') continue;
    fs.writeFileSync(path.join(genDir, f), mod.FS.readFile('/work/generated/' + f));
  }
  for (const f of mod.FS.readdir('/work/boot')) {
    if (f === '.' || f === '..') continue;
    fs.writeFileSync(path.join(bootDir, f), mod.FS.readFile('/work/boot/' + f));
  }
  console.log('WASM lift finished in ' + ((Date.now() - t0)/1000).toFixed(2) + 's');
})().catch(e => { console.error(e); process.exit(1); });
"""
    run([
        "node", "-e", js, "dummy",
        str(STAGE_DIR / "otomedius-lifter.js"),
        str(TITLE_DIR / "rex_manifest.toml"),
        str(XEX_PATH),
        str(GEN_DIR),
        str(BOOT_DIR),
    ])


def build_runtime_objects():
    print("\n=== [4/7] Compiling clean PS4 runtime objects (GNM + NDEBUG) ===", flush=True)
    RT_DIR.mkdir(parents=True, exist_ok=True)
    # Build unbound.inc from unresolved __imp__ symbols (all public Xbox 360 kernel import names)
    # Use the existing unresolved.txt or scan generated/*.h for DECLARE_REX_FUNC(__imp__*)
    defined = set()
    for p in [
        TITLE_DIR / "orbis-boot.cpp",
        TITLE_DIR / "orbis-audio.inc",
        TITLE_DIR / "orbis-files.inc",
        TITLE_DIR / "orbis-pad.inc",
        TITLE_DIR / "orbis-storage.inc",
    ]:
        for m in re.finditer(r"^REX_EXTERN\((__imp__[a-zA-Z0-9_]+)\)", p.read_text(), re.M):
            defined.add(m.group(1))
    all_imps = set()
    for h in GEN_DIR.glob("otomedius_excellent_funcs*.h"):
        for m in re.finditer(r"DECLARE_REX_FUNC\((__imp__[a-zA-Z0-9_]+)\)", h.read_text()):
            all_imps.add(m.group(1))
        for m in re.finditer(r"REX_EXTERN\((__imp__[a-zA-Z0-9_]+)\)", h.read_text()):
            all_imps.add(m.group(1))
    unbound_lines = [
        f'REX_EXTERN({sym}) {{ unbound("{sym}", ctx); }}\n'
        for sym in sorted(all_imps - defined)
    ]
    (RT_DIR / "unbound.inc").write_text("".join(unbound_lines))

    # Extract ntstatus.inc from rexglue-sdk
    status_cpp = (XENON_ROOT / ".deps/rexglue-sdk/src/base/status.cpp").read_text()
    idx = status_cpp.index("namespace rex::kernel::xboxkrnl {")
    (RT_DIR / "ntstatus.inc").write_text(status_cpp[idx:])

    # Patch shader interpreter
    shader_dir = RT_DIR / "gpu/xenos/pipeline/shader"
    shader_dir.mkdir(parents=True, exist_ok=True)
    rex_src = XENON_ROOT / ".deps/rexglue-sdk/src"
    shutil.copy2(rex_src / "gpu/xenos/pipeline/shader/interpreter.cpp", shader_dir / "interpreter.cpp")
    shutil.copy2(rex_src / "gpu/xenos/pipeline/shader/interpreter.h", shader_dir / "interpreter.h")
    subprocess.run(
        ["patch", "--quiet", "-d", str(shader_dir), "-p0"],
        stdin=(TITLE_DIR / "shader-memory.patch").open("rb"),
        check=True,
    )

    graphics = GNM_ROOT / "out/ps4/graphics"
    run([
        str(XENON_ROOT / "scripts/rex-orbis-build.sh"),
        "--objects", str(RT_DIR),
        str(TITLE_DIR / "orbis-boot.cpp"),
        str(shader_dir / "interpreter.cpp"),
        str(rex_src / "xenos/ucode.cpp"),
        str(rex_src / "xenos/format.cpp"),
        "-DNDEBUG",
        f"-I{RT_DIR}",
        f"-I{rex_src}",
        f"-I{GEN_DIR}",
        "-DOTOMEDIUS_GNM=1",
        f"-I{GNM_ROOT}/ps4/graphics",
    ], cwd=XENON_ROOT)

    for o in ("orbis-boot.cpp.o", "interpreter.cpp.o", "ucode.cpp.o", "format.cpp.o"):
        run(["llvm-strip", "--strip-debug", str(RT_DIR / o)])


def build_headers_and_link_tars():
    print("\n=== [5/7] Packing headers.tar and link.tar (0 copyrighted bytes) ===", flush=True)
    # Prepare patched rex headers (Orbis platform + Jaguar no-op EnableFlushMode/DisableFlushMode)
    patched_rex = REF_DIR / "patched-rex"
    if patched_rex.exists():
        shutil.rmtree(patched_rex)
    shutil.copytree(XENON_ROOT / ".deps/rexglue-sdk/include/rex", patched_rex / "rex")
    plat_h = patched_rex / "rex/platform.h"
    plat_h.write_text(plat_h.read_text().replace(
        "#elif defined(__gnu_linux__)",
        "#elif defined(__ORBIS__)\n#define REX_PLATFORM_ORBIS 1\n#elif defined(__gnu_linux__)",
        1,
    ))
    ctx_h = patched_rex / "rex/ppc/context.h"
    s = ctx_h.read_text()
    s2 = re.sub(r"void EnableFlushMode\(\) noexcept \{[^}]*\{[^}]*\}[^}]*\}", "void EnableFlushMode() noexcept {}", s)
    s2 = re.sub(r"void DisableFlushMode\(\) noexcept \{[^}]*\{[^}]*\}[^}]*\}", "void DisableFlushMode() noexcept {}", s2)
    assert s2 != s, "Failed to patch EnableFlushMode/DisableFlushMode"
    ctx_h.write_text(s2)

    compat_dir = SCRIPT_DIR / "compat"
    inc_dirs = [
        compat_dir,
        patched_rex,
        XENON_ROOT / ".deps/rexglue-sdk/thirdparty/simde",
        SDK / "include/c++/v1",
        SDK / "include",
        CLANG8_HEADERS,
    ]
    # Collect exact header closure for both recomp.0.cpp and init.cpp
    used_headers = {}
    for src in (GEN_DIR / "otomedius_excellent_recomp.0.cpp", GEN_DIR / "otomedius_excellent_init.cpp"):
        cmd = [
            "clang++", "-M", "-target", "x86_64-pc-freebsd12", "-march=btver2", "-std=gnu++2a",
            "-DREX_PHYSICAL_OFFSET_IN_CODE=0", "-D__ORBIS__", "-D_GNU_SOURCE", "-D_LIBCPP_HAS_NO_LOCALE",
            "-nostdinc", "-nostdinc++",
            f"-I{GEN_DIR}",
            *[f"-I{d}" for d in inc_dirs],
            "-include", str(compat_dir / "rex_clang8_compat.h"),
            str(src),
        ]
        out = subprocess.check_output(cmd, text=True).replace("\\\n", " ").split(": ", 1)[1].split()
        for name in out:
            f = pathlib.Path(name).resolve()
            if f.is_relative_to(GEN_DIR.resolve()):
                continue  # NEVER include generated/copyrighted headers!
            for i, d in enumerate(inc_dirs):
                if f.is_relative_to(d.resolve()):
                    arc = f"inc{i}/" + str(f.relative_to(d.resolve()))
                    used_headers[arc] = f.read_bytes()
                    break
    # Always include compat headers explicitly
    for f in compat_dir.rglob("*.h"):
        arc = "inc0/" + str(f.relative_to(compat_dir))
        used_headers[arc] = f.read_bytes()

    assert not any("otomedius_excellent" in k for k in used_headers), "Generated header leaked into headers.tar!"
    write_deterministic_tar(STAGE_DIR / "headers.tar", list(used_headers.items()))
    print(f"headers.tar: {len(used_headers)} public headers, {(STAGE_DIR / 'headers.tar').stat().st_size:,} bytes")

    # Build link.tar with clean runtime + OpenOrbis libs + link.x
    link_x = (SDK / "link.x").read_text()
    link_x = link_x.replace("*(.data)", "*(.data .data.*)").replace("*(.text .text.*)", "*(.text .text.* rexguest)")
    graphics = GNM_ROOT / "out/ps4/graphics"
    stack = GNM_ROOT / "out/ps4/native"

    link_files = {
        "link.x": link_x.encode(),
        "crt1.o": (SDK / "lib/crt1.o").read_bytes(),
        "orbis-boot.cpp.o": (RT_DIR / "orbis-boot.cpp.o").read_bytes(),
        "interpreter.cpp.o": (RT_DIR / "interpreter.cpp.o").read_bytes(),
        "ucode.cpp.o": (RT_DIR / "ucode.cpp.o").read_bytes(),
        "format.cpp.o": (RT_DIR / "format.cpp.o").read_bytes(),
        "libc_threads.o": (graphics / "libc_threads.o").read_bytes(),
        "libgow2-graphics.a": (graphics / "libgow2-graphics.a").read_bytes(),
        "libvulkan_ps4.a": (stack / "vulkan-ps4/libvulkan_ps4.a").read_bytes(),
        "libopengnm.a": (stack / "opengnm/libopengnm.a").read_bytes(),
        "libpsbc-private.a": (stack / "libpsbc-private.a").read_bytes(),
        "libglslang-ps4.a": (stack / "glslang-orbis/libglslang-ps4.a").read_bytes(),
    }
    sdk_libs = [
        "libc.so", "libkernel.so", "libc++.a", "libc++abi.a", "libunwind.a", "libm.a",
        "libSceGnmDriver.so", "libSceVideoOut.so", "libSceSysmodule.so",
        "libSceSystemService.so", "libSceUserService.so", "libScePad.so", "libSceAudioOut.so",
    ]
    for lib in sdk_libs:
        p = SDK / "lib" / lib
        if not p.exists():
            # OpenOrbis uses .so or .a depending on library
            alt = p.with_suffix(".a" if p.suffix == ".so" else ".so")
            if alt.exists():
                p = alt
            else:
                raise SystemExit(f"Missing OpenOrbis lib: {p}")
        link_files["lib/" + p.name] = p.read_bytes()

    write_deterministic_tar(STAGE_DIR / "link.tar", list(link_files.items()))
    print(f"link.tar: {len(link_files)} files, {(STAGE_DIR / 'link.tar').stat().st_size:,} bytes")


def compile_all_units():
    print("\n=== [6/7] Compiling 77 lifted units with wasm-clang (parallel) ===", flush=True)
    OBJ_DIR.mkdir(parents=True, exist_ok=True)
    units = [f"otomedius_excellent_recomp.{i}.cpp" for i in range(76)] + ["otomedius_excellent_init.cpp"]
    compile_js = r"""
const fs = require('fs'), path = require('path'), vm = require('vm');
const [wcDir, headersTar, genDir, objDir, unit] = process.argv.slice(2);
vm.runInThisContext(fs.readFileSync(path.join(wcDir, 'shared.js'), 'utf8') + '\nglobalThis.CompilerAPI=API;');
const api = new CompilerAPI({
  readBuffer: async n => Uint8Array.from(fs.readFileSync(n === 'sysroot.tar' ? headersTar : path.join(wcDir, n))).buffer,
  compileStreaming: async n => WebAssembly.compile(fs.readFileSync(path.join(wcDir, n))),
  hostWrite: s => { if (s.includes('error:')) process.stderr.write(s); }
});
(async () => {
  await api.ready;
  api.memfs.addDirectory('src');
  api.memfs.addFile('src/otomedius_excellent_pch.h', new Uint8Array(fs.readFileSync(path.join(genDir, 'otomedius_excellent_pch.h'))));
  if (unit === 'otomedius_excellent_init.cpp') {
    api.memfs.addFile('src/otomedius_excellent_init.h', new Uint8Array(fs.readFileSync(path.join(genDir, 'otomedius_excellent_init.h'))));
    api.memfs.addFile('src/otomedius_excellent_funcs.h', new Uint8Array(fs.readFileSync(path.join(genDir, 'otomedius_excellent_funcs.h'))));
  } else {
    const idx = unit.split('.')[1];
    const fh = `otomedius_excellent_funcs.${idx}.h`;
    api.memfs.addFile('src/' + fh, new Uint8Array(fs.readFileSync(path.join(genDir, fh))));
  }
  api.memfs.addFile('src/' + unit, new Uint8Array(fs.readFileSync(path.join(genDir, unit))));
  const clang = await api.getModule('clang');
  await api.run(clang, 'clang', '-cc1',
    '-triple', 'x86_64-unknown-freebsd12',
    '-target-cpu', 'btver2',
    '-std=gnu++2a',
    '-Wno-unknown-attributes',
    '-ferror-limit', '5',
    '-emit-obj', '-O2', '-DNDEBUG',
    '-mrelocation-model', 'pic',
    '-DREX_PHYSICAL_OFFSET_IN_CODE=0', '-D__ORBIS__', '-D_GNU_SOURCE', '-D_LIBCPP_HAS_NO_LOCALE',
    '-Isrc', '-Iinc0', '-Iinc1', '-Iinc2', '-Iinc3', '-Iinc4', '-Iinc5',
    '-include', 'rex_clang8_compat.h',
    '-x', 'c++', 'src/' + unit, '-o', 'out.o');
  fs.writeFileSync(path.join(objDir, unit + '.o'), api.memfs.getFileContents('out.o'));
})().catch(e => { console.error(unit, e); process.exit(1); });
"""
    t0 = time.time()
    workers = min(20, os.cpu_count() or 8)

    def compile_one(unit):
        out_o = OBJ_DIR / (unit + ".o")
        if out_o.exists() and out_o.stat().st_size > 0:
            return unit, out_o.stat().st_size, sha256_file(out_o), True
        subprocess.run([
            "node", "-e", compile_js, "dummy",
            str(WASM_CLANG_DIR),
            str(STAGE_DIR / "headers.tar"),
            str(GEN_DIR),
            str(OBJ_DIR),
            unit,
        ], check=True)
        return unit, out_o.stat().st_size, sha256_file(out_o), False

    results = {}
    done = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        futs = {ex.submit(compile_one, u): u for u in units}
        for fut in concurrent.futures.as_completed(futs):
            unit, sz, digest, cached = fut.result()
            results[unit] = (sz, digest)
            done += 1
            if done % 10 == 0 or done == len(units):
                print(f"  compiled {done}/{len(units)} ({time.time() - t0:.1f}s)", flush=True)

    tsv_lines = []
    for u in units:
        sz, digest = results[u]
        tsv_lines.append(f"{u}.o\t{sz}\t{digest}\n")
    (STAGE_DIR / "objects.tsv").write_text("".join(tsv_lines))
    print(f"objects.tsv written ({len(units)} units) in {time.time() - t0:.1f}s")


def link_and_make_fself():
    print("\n=== [7/7] Linking app.elf (wasm-ld) + converting to FSELF (create-fself.wasm) ===", flush=True)
    FIXTURE_DIR.mkdir(parents=True, exist_ok=True)
    units = [f"otomedius_excellent_recomp.{i}.cpp.o" for i in range(76)] + ["otomedius_excellent_init.cpp.o"]
    link_js = r"""
const fs = require('fs'), path = require('path'), vm = require('vm');
const [wcDir, linkTar, fselfJs, fselfWasm, objDir, bootDir, outEboot, unitsJson] = process.argv.slice(2);
const units = JSON.parse(unitsJson);
vm.runInThisContext(fs.readFileSync(path.join(wcDir, 'shared.js'), 'utf8') + '\nglobalThis.CompilerAPI=API;');
vm.runInThisContext(fs.readFileSync(fselfJs, 'utf8'));
const api = new CompilerAPI({
  readBuffer: async n => Uint8Array.from(fs.readFileSync(n === 'sysroot.tar' ? linkTar : path.join(wcDir, n))).buffer,
  compileStreaming: async n => WebAssembly.compile(fs.readFileSync(path.join(wcDir, n))),
  hostWrite: s => process.stdout.write(s)
});
(async () => {
  const t0 = Date.now();
  await api.ready;
  for (const b of ['image.bin', 'header.bin', 'pcr.bin', 'loader.bin']) {
    api.memfs.addFile(b, new Uint8Array(fs.readFileSync(path.join(bootDir, b))));
  }
  const lld = await api.getModule('lld');
  await api.run(lld, 'ld.lld', '-m', 'elf_x86_64', '-r', '-b', 'binary',
    'image.bin', 'header.bin', 'pcr.bin', 'loader.bin', '-o', 'input.o');
  for (const u of units) {
    api.memfs.addFile(u, new Uint8Array(fs.readFileSync(path.join(objDir, u))));
  }
  const args = [
    '--wrap=memcmp',
    '-m', 'elf_x86_64', '-pie', '--script', 'link.x', '--eh-frame-hdr',
    '-Llib', 'crt1.o',
    'orbis-boot.cpp.o', 'interpreter.cpp.o', 'ucode.cpp.o', 'format.cpp.o',
    ...units,
    'input.o',
    'libc_threads.o',
    '--wrap=sceVideoOutSubmitFlip', '--wrap=sceKernelWaitEqueue',
    '--wrap=sceVideoOutOpen', '--wrap=sceVideoOutClose',
    '--start-group',
    'libgow2-graphics.a', 'libvulkan_ps4.a', 'libopengnm.a', 'libpsbc-private.a', 'libglslang-ps4.a',
    '--end-group',
    '-lc', '-lkernel', '-lc++', '-lc++abi', '-lunwind', '-lm',
    '-lSceGnmDriver', '-lSceVideoOut', '-lSceSysmodule', '-lSceSystemService',
    '-lSceUserService', '-lScePad', '-lSceAudioOut',
    '-o', 'app.elf'
  ];
  await api.run(lld, 'ld.lld', ...args);
  const elf = api.memfs.getFileContents('app.elf').slice();
  console.log('Linked app.elf:', elf.length, 'bytes in', ((Date.now() - t0)/1000).toFixed(2) + 's');
  const soNames = [
    'libkernel.so', 'libSceGnmDriver.so', 'libSceVideoOut.so',
    'libSceSysmodule.so', 'libSceSystemService.so', 'libSceUserService.so',
    'libScePad.so', 'libSceAudioOut.so'
  ];
  const libs = soNames.map(n => [n, api.memfs.getFileContents('lib/' + n).slice()]);
  const fselfMod = await WebAssembly.compile(fs.readFileSync(fselfWasm));
  const eboot = await OtomediusFself.convertElf(elf, libs, fselfMod);
  fs.writeFileSync(outEboot, eboot);
  console.log('Created eboot.bin:', eboot.length, 'bytes (total', ((Date.now() - t0)/1000).toFixed(2) + 's)');
})().catch(e => { console.error(e); process.exit(1); });
"""
    eboot_path = FIXTURE_DIR / "eboot.bin"
    run([
        "node", "-e", link_js, "dummy",
        str(WASM_CLANG_DIR),
        str(STAGE_DIR / "link.tar"),
        str(STAGE_DIR / "fself.js"),
        str(CREATE_FSELF_WASM),
        str(OBJ_DIR),
        str(BOOT_DIR),
        str(eboot_path),
        json.dumps(units),
    ])
    digest = sha256_file(eboot_path)
    size = eboot_path.stat().st_size
    (STAGE_DIR / "executable.tsv").write_text(f"eboot.bin\t{size}\t{digest}\n")
    print(f"executable.tsv: {size:,} bytes, sha256={digest}")


def gzip_stage_assets():
    print("\n=== Compressing browser WASM bundle (.gz) ===", flush=True)
    to_copy = [
        (WASM_CLANG_DIR / "clang", "clang"),
        (WASM_CLANG_DIR / "lld", "lld"),
        (WASM_CLANG_DIR / "memfs", "memfs"),
        (WASM_CLANG_DIR / "shared.js", "shared.js"),
        (CREATE_FSELF_WASM, "create-fself.wasm"),
        (TITLE_DIR / "rex_manifest.toml", "rex_manifest.toml"),
    ]
    for src, dst in to_copy:
        shutil.copy2(src, STAGE_DIR / dst)

    gz_targets = [
        "clang", "lld", "memfs", "create-fself.wasm",
        "otomedius-lifter.wasm", "headers.tar", "link.tar",
    ]
    for name in gz_targets:
        src = STAGE_DIR / name
        dst = STAGE_DIR / (name + ".gz")
        with src.open("rb") as fi, gzip.GzipFile(dst, "wb", compresslevel=6, mtime=0) as fo:
            shutil.copyfileobj(fi, fo)
        print(f"  {name}.gz: {src.stat().st_size/1e6:.2f} MB -> {dst.stat().st_size/1e6:.2f} MB")


def main():
    STAGE_DIR.mkdir(parents=True, exist_ok=True)
    build_lifter_wasm()
    build_fself_bundle()
    lift_xex_in_wasm()
    build_runtime_objects()
    build_headers_and_link_tars()
    compile_all_units()
    link_and_make_fself()
    gzip_stage_assets()
    print("\nDONE! Browser reference bundle ready in", STAGE_DIR)


if __name__ == "__main__":
    main()

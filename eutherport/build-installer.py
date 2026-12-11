#!/usr/bin/env python3
"""
Build the complete zero-copyright Otomedius-EutherPort PS4 installer (EPRT00061):
  1. Build reference game PKG (OTMD00001) from WASM-built fixture/eboot.bin + original artwork
  2. Strip eboot.bin via package-recipe.py -> game.recipe (0 copyrighted bytes)
  3. Build host + PS4 installer binaries via CMake
  4. Stage installer PKG directory & build IV0000-EPRT00061_00-OTOMEDIUSINST001.pkg
  5. Validate installer PKG with PkgTool.Core pkg_validate
  6. Run automated host E2E test: verify all /build/* HTTP 200s, /has, /upload/file,
     and POST /upload/eboot.bin -> bit-identical EutherPort-Otomedius.pkg + pkg_validate!
"""
import hashlib
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import urllib.request

EUTHERPORT_DIR = pathlib.Path(__file__).resolve().parent
TITLE_DIR = EUTHERPORT_DIR.parent
XENON_ROOT = TITLE_DIR.parent.parent
ASSETS_DIR = EUTHERPORT_DIR / "assets"
INSTALLER_SRC = EUTHERPORT_DIR / "installer"

PROVISIONER_DIR = pathlib.Path(os.environ.get(
    "ORBIS_PROVISIONER_DIR",
    "/run/media/nichlas/Kingston1TB/EutherPort/PS4/OrbisRecompProvisioner",
))
SDK = pathlib.Path(os.environ.get("OO_PS4_TOOLCHAIN", "/opt/openorbis/OpenOrbis/PS4Toolchain"))
PKGTOOL = SDK / "bin/linux/PkgTool.Core"
CREATE_FSELF = SDK / "bin/linux/create-fself"

REF_DIR = XENON_ROOT / "private/otomedius-excellent/eutherport-ref"
STAGE_DIR = REF_DIR / "stage"
FIXTURE_EBOOT = REF_DIR / "fixture/eboot.bin"
OUT_DIR = REF_DIR / "out"

GAME_CONTENT_ID = "IV0000-OTMD00001_00-OTOMEDIUSEXCELL0"
GAME_TITLE_ID = "OTMD00001"
GAME_TITLE = "Otomedius Excellent"

INST_CONTENT_ID = "IV0000-EPRT00061_00-OTOMEDIUSINST001"
INST_TITLE_ID = "EPRT00061"
INST_TITLE = "Otomedius-EutherPort"


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run(cmd, cwd=None, env=None):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    e = (env or os.environ).copy()
    e.setdefault("DOTNET_BUNDLE_EXTRACT_BASE_DIR", "/tmp/dotnet-pkgtool")
    e.setdefault("OO_PS4_TOOLCHAIN", str(SDK))
    subprocess.run(cmd, cwd=cwd, env=e, check=True)


def build_pkg(app_dir: pathlib.Path, content_id: str, title_id: str, title_name: str,
              icon0: pathlib.Path, pic1: pathlib.Path, out_pkg: pathlib.Path):
    sce_sys = app_dir / "sce_sys"
    sce_about = sce_sys / "about"
    sce_mod = app_dir / "sce_module"
    sce_about.mkdir(parents=True, exist_ok=True)
    sce_mod.mkdir(parents=True, exist_ok=True)

    for prx in ("libc.prx", "libSceFios2.prx"):
        shutil.copy2(SDK / "samples/hello_world/sce_module" / prx, sce_mod / prx)
    shutil.copy2(SDK / "samples/hello_world/sce_sys/about/right.sprx", sce_about / "right.sprx")
    shutil.copy2(icon0, sce_sys / "icon0.png")
    shutil.copy2(pic1, sce_sys / "pic1.png")

    sfo = sce_sys / "param.sfo"
    run([str(PKGTOOL), "sfo_new", str(sfo)])
    entries = [
        ("APP_TYPE", "Integer", "4", "1"),
        ("APP_VER", "Utf8", "8", "01.00"),
        ("ATTRIBUTE", "Integer", "4", "0"),
        ("CATEGORY", "Utf8", "4", "gd"),
        ("CONTENT_ID", "Utf8", "48", content_id),
        ("DOWNLOAD_DATA_SIZE", "Integer", "4", "0"),
        ("FORMAT", "Utf8", "4", "obs"),
        ("PARENTAL_LEVEL", "Integer", "4", "1"),
        ("REMOTE_PLAY_KEY_ASSIGN", "Integer", "4", "0"),
        ("SYSTEM_VER", "Integer", "4", "0"),
        ("TITLE", "Utf8", "128", title_name),
        ("TITLE_ID", "Utf8", "12", title_id),
        ("VERSION", "Utf8", "8", "01.00"),
    ]
    for key, typ, maxsz, val in entries:
        run([str(PKGTOOL), "sfo_setentry", str(sfo), key, "--type", typ, "--maxsize", maxsz, "--value", val])

    rel_files = [
        p.relative_to(app_dir).as_posix()
        for p in sorted(app_dir.rglob("*"))
        if p.is_file()
    ]
    gp4 = app_dir / "pkg.gp4"
    run([
        str(SDK / "bin/linux/create-gp4"),
        "-out", str(gp4),
        f"--content-id={content_id}",
        "--files", " ".join(rel_files),
    ], cwd=app_dir)

    out_pkg.parent.mkdir(parents=True, exist_ok=True)
    run([str(PKGTOOL), "pkg_build", str(gp4), str(out_pkg.parent)], cwd=app_dir)
    gp4.unlink(missing_ok=True)
    built = out_pkg.parent / f"{content_id}.pkg"
    if built != out_pkg:
        shutil.move(built, out_pkg)
    run([str(PKGTOOL), "pkg_validate", str(out_pkg)])
    print(f"Built & validated {out_pkg} ({out_pkg.stat().st_size:,} bytes, sha256={sha256_file(out_pkg)})")


def build_reference_game_pkg_and_recipe() -> tuple[pathlib.Path, pathlib.Path]:
    print("\n=== [1/5] Building reference game PKG (OTMD00001) + game.recipe ===", flush=True)
    if not FIXTURE_EBOOT.exists():
        raise SystemExit(f"Missing {FIXTURE_EBOOT}; run browser/prepare-reference.py first")
    game_app = OUT_DIR / "game-app"
    if game_app.exists():
        shutil.rmtree(game_app)
    game_app.mkdir(parents=True)
    shutil.copy2(FIXTURE_EBOOT, game_app / "eboot.bin")

    ref_pkg = OUT_DIR / f"{GAME_CONTENT_ID}.pkg"
    build_pkg(
        game_app, GAME_CONTENT_ID, GAME_TITLE_ID, GAME_TITLE,
        ASSETS_DIR / "icon0.png", ASSETS_DIR / "pic1.png", ref_pkg,
    )
    recipe = OUT_DIR / "game.recipe"
    run(["python3", str(EUTHERPORT_DIR / "package-recipe.py"), str(ref_pkg), str(FIXTURE_EBOOT), str(recipe)])
    return ref_pkg, recipe


def build_installer_binaries() -> tuple[pathlib.Path, pathlib.Path]:
    print("\n=== [2/5] Building host and PS4 installer binaries ===", flush=True)
    host_build = OUT_DIR / "build-host"
    run([
        "cmake", "-S", str(INSTALLER_SRC), "-B", str(host_build), "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DPROVISIONER_DIR={PROVISIONER_DIR}",
    ])
    run(["cmake", "--build", str(host_build), f"-j{os.cpu_count() or 8}"])

    ps4_build = OUT_DIR / "build-ps4"
    run([
        "cmake", "-S", str(INSTALLER_SRC), "-B", str(ps4_build), "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DCMAKE_TOOLCHAIN_FILE={PROVISIONER_DIR}/cmake/OrbisToolchain.cmake",
        f"-DPROVISIONER_DIR={PROVISIONER_DIR}",
    ])
    run(["cmake", "--build", str(ps4_build), f"-j{os.cpu_count() or 8}"])

    ps4_elf = ps4_build / "otomedius-installer"
    ps4_eboot = ps4_build / "eboot.bin"
    run([
        str(CREATE_FSELF),
        "-in", str(ps4_elf),
        "-out", str(ps4_build / "otomedius-installer.oelf"),
        "--eboot", str(ps4_eboot),
        "--paid", "0x3800000000000011",
    ])
    return host_build / "otomedius-installer", ps4_eboot


def stage_installer_app(ps4_eboot: pathlib.Path, recipe: pathlib.Path) -> pathlib.Path:
    print("\n=== [3/5] Staging zero-copyright installer assets ===", flush=True)
    inst_app = OUT_DIR / "installer-app"
    if inst_app.exists():
        shutil.rmtree(inst_app)
    assets_out = inst_app / "assets"
    assets_out.mkdir(parents=True)
    shutil.copy2(ps4_eboot, inst_app / "eboot.bin")

    # Copy browser UI, scripts, original art/music, recipe, and compressed WASM toolchain
    copies = [
        (INSTALLER_SRC / "site.html", "site.html"),
        (INSTALLER_SRC / "worker.js", "worker.js"),
        (INSTALLER_SRC / "xdvdfs.js", "xdvdfs.js"),
        (ASSETS_DIR / "art.png", "art.png"),
        (ASSETS_DIR / "bg.jpg", "bg.jpg"),
        (ASSETS_DIR / "music.ogg", "music.ogg"),
        (ASSETS_DIR / "starlight-valkyrie.mod", "starlight-valkyrie.mod"),
        (ASSETS_DIR / "installer-art.bgra", "installer-art.bgra"),
        (recipe, "game.recipe"),
        (STAGE_DIR / "shared.js", "shared.js"),
        (STAGE_DIR / "fself.js", "fself.js"),
        (STAGE_DIR / "otomedius-lifter.js", "otomedius-lifter.js"),
        (STAGE_DIR / "rex_manifest.toml", "rex_manifest.toml"),
        (STAGE_DIR / "objects.tsv", "objects.tsv"),
        (STAGE_DIR / "executable.tsv", "executable.tsv"),
        (STAGE_DIR / "clang.gz", "clang.gz"),
        (STAGE_DIR / "lld.gz", "lld.gz"),
        (STAGE_DIR / "memfs.gz", "memfs.gz"),
        (STAGE_DIR / "create-fself.wasm.gz", "create-fself.wasm.gz"),
        (STAGE_DIR / "otomedius-lifter.wasm.gz", "otomedius-lifter.wasm.gz"),
        (STAGE_DIR / "headers.tar.gz", "headers.tar.gz"),
        (STAGE_DIR / "link.tar.gz", "link.tar.gz"),
    ]
    for src, dst in copies:
        if not src.exists():
            raise SystemExit(f"Missing required installer asset: {src}")
        shutil.copy2(src, assets_out / dst)

    # Zero-copyright sanity guard
    for p in assets_out.rglob("*"):
        n = p.name.lower()
        assert "default.xex" not in n and "otomedius_excellent_recomp" not in n and not n.endswith(".xex"), \
            f"Copyrighted file leaked into installer assets: {p}"

    total = sum(p.stat().st_size for p in assets_out.rglob("*") if p.is_file())
    print(f"Staged {len(copies)} zero-copyright installer assets ({total / 1e6:.2f} MB)")
    return inst_app


def run_host_e2e_test(host_bin: pathlib.Path, inst_app: pathlib.Path, ref_pkg: pathlib.Path):
    print("\n=== [5/5] Running automated host E2E verification ===", flush=True)
    port = 18089
    with tempfile.TemporaryDirectory(prefix="otomedius-e2e-") as td:
        td_path = pathlib.Path(td)
        data_dir = td_path / "data"
        pkg_dir = td_path / "pkg"
        env = os.environ.copy()
        env.update({
            "OTOMEDIUS_ASSETS": str(inst_app / "assets"),
            "OTOMEDIUS_DATA": str(data_dir),
            "OTOMEDIUS_PKG_DIR": str(pkg_dir),
            "OTOMEDIUS_PORT": str(port),
            "OTOMEDIUS_HEADLESS": "1",
        })
        proc = subprocess.Popen([str(host_bin)], env=env)
        try:
            # Wait for HTTP server to come up
            base = f"http://127.0.0.1:{port}"
            for _ in range(50):
                try:
                    with urllib.request.urlopen(base + "/status", timeout=1) as r:
                        if r.status == 200:
                            break
                except Exception:
                    time.sleep(0.1)
            else:
                raise RuntimeError("Host installer failed to start HTTP server")

            # 1. Verify all browser assets return 200 OK
            required_urls = [
                "/",
                "/build/worker.js", "/build/xdvdfs.js", "/build/shared.js", "/build/fself.js",
                "/build/otomedius-lifter.js", "/build/otomedius-lifter.wasm",
                "/build/rex_manifest.toml", "/build/objects.tsv", "/build/executable.tsv",
                "/build/clang", "/build/lld", "/build/memfs", "/build/create-fself.wasm",
                "/build/headers.tar", "/build/link.tar",
                "/build/art.png", "/build/bg.jpg", "/build/music.ogg",
            ]
            for u in required_urls:
                with urllib.request.urlopen(base + u, timeout=10) as r:
                    assert r.status == 200, f"GET {u} returned {r.status}"
                    data = r.read(64)
                    assert len(data) > 0, f"GET {u} returned empty body"
            print(f"  HTTP 200 OK verified for all {len(required_urls)} browser assets!")

            # 2. Verify /has + /upload/file
            with urllib.request.urlopen(base + "/has?path=test/hello.bin&size=5") as r:
                assert r.read().decode().strip() == "0"
            req = urllib.request.Request(base + "/upload/file?path=test/hello.bin", data=b"hello", method="POST")
            with urllib.request.urlopen(req) as r:
                assert r.status == 200
            with urllib.request.urlopen(base + "/has?path=test/hello.bin&size=5") as r:
                assert r.read().decode().strip() == "1"
            print("  /has + /upload/file verified!")

            # 3. Upload WASM-built reference eboot.bin -> assemble PKG -> verify bit-identical SHA-256!
            eboot_bytes = FIXTURE_EBOOT.read_bytes()
            req = urllib.request.Request(base + "/upload/eboot.bin", data=eboot_bytes, method="POST")
            with urllib.request.urlopen(req, timeout=60) as r:
                resp = r.read().decode()
                assert r.status == 200, f"POST /upload/eboot.bin failed: {r.status} {resp}"
                print("  POST /upload/eboot.bin ->", resp)

            out_pkg = pkg_dir / "EutherPort-Otomedius.pkg"
            assert out_pkg.exists(), "Assembled PKG missing!"
            got_sha = sha256_file(out_pkg)
            ref_sha = sha256_file(ref_pkg)
            assert got_sha == ref_sha, f"PKG SHA-256 mismatch: {got_sha} != {ref_sha}"
            run([str(PKGTOOL), "pkg_validate", str(out_pkg)])
            print(f"  E2E BIT-IDENTICAL PKG VERIFIED! sha256={got_sha}")
        finally:
            proc.send_signal(signal.SIGTERM)
            proc.wait(timeout=5)


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    ref_pkg, recipe = build_reference_game_pkg_and_recipe()
    host_bin, ps4_eboot = build_installer_binaries()
    inst_app = stage_installer_app(ps4_eboot, recipe)

    print("\n=== [4/5] Building Otomedius-EutherPort installer PKG (EPRT00061) ===", flush=True)
    inst_pkg = OUT_DIR / f"{INST_CONTENT_ID}.pkg"
    build_pkg(
        inst_app, INST_CONTENT_ID, INST_TITLE_ID, INST_TITLE,
        ASSETS_DIR / "icon0-installer.png", ASSETS_DIR / "pic1-installer.png", inst_pkg,
    )

    run_host_e2e_test(host_bin, inst_app, ref_pkg)
    print(f"\nALL DONE! Installer PKG ready: {inst_pkg}")


if __name__ == "__main__":
    main()

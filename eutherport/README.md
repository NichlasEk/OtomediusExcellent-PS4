# Otomedius-EutherPort (`EPRT00061`)

Zero-copyright PS4 browser installer for **Otomedius Excellent** (`OTMD00001`).

## Features
- **0 bytes copyrighted code or game data** in the installer PKG or repository.
- **100% local WebAssembly pipeline** in the player's PC browser:
  1. Streams **Xbox 360 `.iso`** (XDVDFS/XGD2 via `File.slice()`, zero RAM buffering) or an **extracted game folder** (`webkitdirectory`).
  2. Verifies `default.xex` (USA, SHA-256 `8c219e3f5ce77a0efdee8c51f53f40fc33946f48367628ccd77e3c28e7dc3fda`).
  3. Lifts PowerPC → C++ locally in `otomedius-lifter.wasm` (standalone ReXGlue codegen + XEX2/LZX loader).
  4. Compiles all 77 lifted C++ units in parallel Web Workers (`wasm-clang` Clang 8, `-O2 -DNDEBUG -target-cpu btver2`, cached in IndexedDB).
  5. Links `app.elf` (`wasm-ld`) and converts ELF → PS4 FSELF `eboot.bin` (`create-fself.wasm`).
  6. Syncs game files to `/data/otomedius/` with smart `/has` skip and assembles `/data/pkg/EutherPort-Otomedius.pkg` on PS4 via AES-XTS.
- **Bilingual SV / EN** web UI with live Web Audio FFT equalizer and original music (`Starlight Valkyrie`, 4-channel PAL ProTracker `.mod` on PS4 + `music.ogg` in browser, Triangle = mute/unmute on DualShock 4).
- **Original artwork** (`icon0.png`, `pic1.png` with DualShock 4 controls, `installer-art.bgra`, `art.png`, `bg.jpg`).

## Developer Build

Shared WASM tools live in `/run/media/nichlas/Kingston1TB/EutherPort/tools/` (see `EUTHERPORT_GUIDE.md`).

```bash
# 1. Regenerate original music and artwork (optional — checked in under assets/)
python3 titles/otomedius-excellent/eutherport/assets/compose.py
python3 titles/otomedius-excellent/eutherport/assets/generate_art.py

# 2. Build browser WASM toolchain, reference eboot.bin, objects.tsv, executable.tsv
python3 titles/otomedius-excellent/eutherport/browser/prepare-reference.py

# 3. Build game.recipe, host/PS4 installers, EPRT00061 PKG, and run full E2E verification
python3 titles/otomedius-excellent/eutherport/build-installer.py
```

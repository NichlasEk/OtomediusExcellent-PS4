import {WASI, File, OpenFile, ConsoleStdout, PreopenDirectory} from '@bjorn3/browser_wasi_shim';

// LLVM 8 lld (wasm-clang) leaves "--wrap=sce*" undefined dynamic symbols named "__real_sce*"
// instead of "sce*". Advance st_name by 7 bytes in-place so create-fself resolves them in .so libs.
function fixWrappedRealSymbols(elf) {
  const dv = new DataView(elf.buffer, elf.byteOffset, elf.byteLength);
  if (dv.getUint32(0, false) !== 0x7f454c46 || elf[4] !== 2) return; // ELF64
  const shoff = Number(dv.getBigUint64(40, true));
  const shentsize = dv.getUint16(58, true);
  const shnum = dv.getUint16(60, true);
  let dynsymOff = 0, dynsymSize = 0, dynsymEnt = 24, dynstrOff = 0, dynstrSize = 0;
  for (let i = 0; i < shnum; i++) {
    const o = shoff + i * shentsize;
    const type = dv.getUint32(o + 4, true);
    if (type === 11) { // SHT_DYNSYM
      dynsymOff = Number(dv.getBigUint64(o + 24, true));
      dynsymSize = Number(dv.getBigUint64(o + 32, true));
      const strIdx = dv.getUint32(o + 40, true);
      dynsymEnt = Number(dv.getBigUint64(o + 56, true)) || 24;
      const so = shoff + strIdx * shentsize;
      dynstrOff = Number(dv.getBigUint64(so + 24, true));
      dynstrSize = Number(dv.getBigUint64(so + 32, true));
      break;
    }
  }
  if (!dynsymOff || !dynstrOff) return;
  const prefix = '__real_sce';
  for (let off = dynsymOff; off + dynsymEnt <= dynsymOff + dynsymSize; off += dynsymEnt) {
    const stName = dv.getUint32(off, true);
    const stShndx = dv.getUint16(off + 6, true);
    if (stShndx !== 0 || stName + prefix.length >= dynstrSize) continue;
    let match = true;
    for (let k = 0; k < prefix.length; k++) {
      if (elf[dynstrOff + stName + k] !== prefix.charCodeAt(k)) { match = false; break; }
    }
    if (match) dv.setUint32(off, stName + 7, true);
  }
}

export async function convertElf(elf, libraries, module) {
  const fixedElf = elf.slice();
  fixWrappedRealSymbols(fixedElf);
  const work = new PreopenDirectory('/work', [['game', new File(fixedElf)]]);
  const lib = new PreopenDirectory('/sdk/lib', libraries.map(([name, bytes]) => [name, new File(bytes)]));
  const errors = [];
  const wasi = new WASI(
    ['create-fself', '-in', '/work/game', '-out', '/work/game.oelf',
     '--eboot', '/work/eboot.bin', '--paid', '0x3800000000000011'],
    ['OO_PS4_TOOLCHAIN=/sdk'],
    [new OpenFile(new File([])),
     ConsoleStdout.lineBuffered(s => errors.push(s)),
     ConsoleStdout.lineBuffered(s => errors.push(s)),
     work, lib]
  );
  const instance = await WebAssembly.instantiate(module, {wasi_snapshot_preview1: wasi.wasiImport});
  if (wasi.start(instance)) {
    throw new Error(errors.join('\n') || 'create-fself failed');
  }
  return work.dir.contents.get('eboot.bin').data;
}

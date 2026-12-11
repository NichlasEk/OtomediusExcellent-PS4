// EutherPort Otomedius Excellent Web Worker (lift / compile / link + FSELF)
'use strict';

let clangApi = null;
let clangMod = null;

async function fetchBytes(url) {
  const res = await fetch(url, { cache: 'force-cache' });
  if (!res.ok) throw new Error(`HTTP ${res.status} fetching ${url}`);
  return new Uint8Array(await res.arrayBuffer());
}

const SHA256_K = new Uint32Array([
  0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
  0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
  0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
  0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
  0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
  0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
  0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
  0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
]);

function sha256Pure(input) {
  const bytes = input instanceof Uint8Array ? input : new Uint8Array(input);
  const len = bytes.length;
  const total = ((len + 9 + 63) & ~63);
  const buf = new Uint8Array(total);
  buf.set(bytes);
  buf[len] = 0x80;
  const dv = new DataView(buf.buffer);
  const bitLenHi = Math.floor(len / 0x20000000);
  const bitLenLo = (len << 3) >>> 0;
  dv.setUint32(total - 8, bitLenHi, false);
  dv.setUint32(total - 4, bitLenLo, false);
  let h0 = 0x6a09e667, h1 = 0xbb67ae85, h2 = 0x3c6ef372, h3 = 0xa54ff53a;
  let h4 = 0x510e527f, h5 = 0x9b05688c, h6 = 0x1f83d9ab, h7 = 0x5be0cd19;
  const w = new Uint32Array(64);
  for (let off = 0; off < total; off += 64) {
    for (let i = 0; i < 16; i++) w[i] = dv.getUint32(off + i * 4, false);
    for (let i = 16; i < 64; i++) {
      const s0 = ((w[i-15] >>> 7) | (w[i-15] << 25)) ^ ((w[i-15] >>> 18) | (w[i-15] << 14)) ^ (w[i-15] >>> 3);
      const s1 = ((w[i-2] >>> 17) | (w[i-2] << 15)) ^ ((w[i-2] >>> 19) | (w[i-2] << 13)) ^ (w[i-2] >>> 10);
      w[i] = (w[i-16] + s0 + w[i-7] + s1) >>> 0;
    }
    let a = h0, b = h1, c = h2, d = h3, e = h4, f = h5, g = h6, h = h7;
    for (let i = 0; i < 64; i++) {
      const S1 = ((e >>> 6) | (e << 26)) ^ ((e >>> 11) | (e << 21)) ^ ((e >>> 25) | (e << 7));
      const ch = (e & f) ^ (~e & g);
      const t1 = (h + S1 + ch + SHA256_K[i] + w[i]) >>> 0;
      const S0 = ((a >>> 2) | (a << 30)) ^ ((a >>> 13) | (a << 19)) ^ ((a >>> 22) | (a << 10));
      const maj = (a & b) ^ (a & c) ^ (b & c);
      const t2 = (S0 + maj) >>> 0;
      h = g; g = f; f = e; e = (d + t1) >>> 0;
      d = c; c = b; b = a; a = (t1 + t2) >>> 0;
    }
    h0 = (h0 + a) >>> 0; h1 = (h1 + b) >>> 0; h2 = (h2 + c) >>> 0; h3 = (h3 + d) >>> 0;
    h4 = (h4 + e) >>> 0; h5 = (h5 + f) >>> 0; h6 = (h6 + g) >>> 0; h7 = (h7 + h) >>> 0;
  }
  return [h0,h1,h2,h3,h4,h5,h6,h7].map(v => v.toString(16).padStart(8, '0')).join('');
}

async function sha256Hex(bytes) {
  if (typeof crypto !== 'undefined' && crypto.subtle) {
    const digest = await crypto.subtle.digest('SHA-256', bytes);
    return Array.from(new Uint8Array(digest)).map(b => b.toString(16).padStart(2, '0')).join('');
  }
  return sha256Pure(bytes);
}

async function ensureClang() {
  if (clangApi) return;
  importScripts('/build/shared.js');
  const headersTar = await fetchBytes('/build/headers.tar');
  const memfsWasm = await WebAssembly.compile(await fetchBytes('/build/memfs'));
  const clangWasm = await WebAssembly.compile(await fetchBytes('/build/clang'));
  clangApi = new API({
    readBuffer: async (name) => {
      if (name === 'sysroot.tar') return headersTar.slice().buffer;
      return (await fetchBytes('/build/' + name)).buffer;
    },
    compileStreaming: async (name) => {
      if (name === 'memfs') return memfsWasm;
      if (name === 'clang') return clangWasm;
      return WebAssembly.compile(await fetchBytes('/build/' + name));
    },
    hostWrite: (s) => {
      if (s.includes('error:')) postMessage({ log: s });
    }
  });
  await clangApi.ready;
  clangApi.memfs.addDirectory('src');
  clangMod = await clangApi.getModule('clang');
}

async function handleLift(msg) {
  importScripts('/build/otomedius-lifter.js');
  const wasmBytes = await fetchBytes('/build/otomedius-lifter.wasm');
  const manifestBytes = await fetchBytes('/build/rex_manifest.toml');
  const mod = await OtomediusLifter({ wasmBinary: wasmBytes });
  mod.FS.mkdir('/work');
  mod.FS.mkdir('/work/generated');
  mod.FS.mkdir('/work/boot');
  mod.FS.writeFile('/work/rex_manifest.toml', manifestBytes);
  mod.FS.writeFile('/work/default.xex', new Uint8Array(msg.xexBuffer));
  const rc = mod.callMain(['/work/rex_manifest.toml', '/work/default.xex', '/work/boot']);
  if (rc !== 0) throw new Error(`otomedius-lifter exited with code ${rc}`);

  const generated = {};
  const transfer = [];
  for (const name of mod.FS.readdir('/work/generated')) {
    if (name === '.' || name === '..' || name.startsWith('codegen.')) continue;
    const data = mod.FS.readFile('/work/generated/' + name).slice();
    generated[name] = data.buffer;
    transfer.push(data.buffer);
  }
  const boot = {};
  for (const name of ['image.bin', 'header.bin', 'pcr.bin', 'loader.bin']) {
    const data = mod.FS.readFile('/work/boot/' + name).slice();
    boot[name] = data.buffer;
    transfer.push(data.buffer);
  }
  postMessage({ id: msg.id, ok: true, generated, boot }, transfer);
}

async function handleCompile(msg) {
  await ensureClang();
  for (const [name, buf] of Object.entries(msg.files)) {
    clangApi.memfs.addFile('src/' + name, new Uint8Array(buf));
  }
  await clangApi.run(
    clangMod, 'clang', '-cc1',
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
    '-x', 'c++', 'src/' + msg.unit, '-o', 'out.o'
  );
  const obj = clangApi.memfs.getFileContents('out.o').slice();
  const sha256 = await sha256Hex(obj);
  postMessage({ id: msg.id, ok: true, unit: msg.unit, sha256, buffer: obj.buffer }, [obj.buffer]);
}

async function handleLink(msg) {
  importScripts('/build/shared.js', '/build/fself.js');
  const linkTar = await fetchBytes('/build/link.tar');
  const memfsWasm = await WebAssembly.compile(await fetchBytes('/build/memfs'));
  const lldWasm = await WebAssembly.compile(await fetchBytes('/build/lld'));
  const fselfWasm = await WebAssembly.compile(await fetchBytes('/build/create-fself.wasm'));

  const api = new API({
    readBuffer: async (name) => {
      if (name === 'sysroot.tar') return linkTar.slice().buffer;
      return (await fetchBytes('/build/' + name)).buffer;
    },
    compileStreaming: async (name) => {
      if (name === 'memfs') return memfsWasm;
      if (name === 'lld') return lldWasm;
      return WebAssembly.compile(await fetchBytes('/build/' + name));
    },
    hostWrite: (s) => {
      if (s.includes('error:')) postMessage({ log: s });
    }
  });
  await api.ready;
  for (const name of ['image.bin', 'header.bin', 'pcr.bin', 'loader.bin']) {
    api.memfs.addFile(name, new Uint8Array(msg.boot[name]));
  }
  const lld = await api.getModule('lld');
  await api.run(lld, 'ld.lld', '-m', 'elf_x86_64', '-r', '-b', 'binary',
    'image.bin', 'header.bin', 'pcr.bin', 'loader.bin', '-o', 'input.o');

  for (const name of msg.unitOrder) {
    api.memfs.addFile(name, new Uint8Array(msg.objects[name]));
  }
  const args = [
    '--wrap=memcmp',
    '-m', 'elf_x86_64', '-pie', '--script', 'link.x', '--eh-frame-hdr',
    '-Llib', 'crt1.o',
    'orbis-boot.cpp.o', 'interpreter.cpp.o', 'ucode.cpp.o', 'format.cpp.o',
    ...msg.unitOrder,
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
  const soNames = [
    'libkernel.so', 'libSceGnmDriver.so', 'libSceVideoOut.so',
    'libSceSysmodule.so', 'libSceSystemService.so', 'libSceUserService.so',
    'libScePad.so', 'libSceAudioOut.so'
  ];
  const libs = soNames.map(n => [n, api.memfs.getFileContents('lib/' + n).slice()]);
  const eboot = await OtomediusFself.convertElf(elf, libs, fselfWasm);
  const out = new Uint8Array(eboot).slice();
  const sha256 = await sha256Hex(out);
  postMessage({ id: msg.id, ok: true, sha256, buffer: out.buffer }, [out.buffer]);
}

self.onmessage = async (ev) => {
  const msg = ev.data;
  try {
    if (msg.cmd === 'lift') await handleLift(msg);
    else if (msg.cmd === 'compile') await handleCompile(msg);
    else if (msg.cmd === 'link') await handleLink(msg);
    else throw new Error('Unknown command: ' + msg.cmd);
  } catch (err) {
    postMessage({ id: msg.id, ok: false, error: err && err.message ? err.message : String(err) });
  }
};

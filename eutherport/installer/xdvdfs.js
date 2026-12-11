// Zero-RAM streaming XDVDFS / XGD2 Xbox 360 ISO reader using File.slice() / Blob.slice()
(function (root) {
  const SECTOR = 2048;
  const MAGIC = 'MICROSOFT*XBOX*MEDIA';
  const CANDIDATE_OFFSETS = [0x0, 0x0FD90000, 0x02080000, 0x18300000];

  async function readSlice(file, offset, length) {
    const blob = file.slice(offset, offset + length);
    return new Uint8Array(await blob.arrayBuffer());
  }

  function decodeAscii(bytes, start, len) {
    let s = '';
    for (let i = 0; i < len; i++) s += String.fromCharCode(bytes[start + i]);
    return s;
  }

  async function findPartitionOffset(file) {
    for (const off of CANDIDATE_OFFSETS) {
      const volOff = off + 32 * SECTOR;
      if (volOff + 64 > file.size) continue;
      const buf = await readSlice(file, volOff, 64);
      if (decodeAscii(buf, 0, 20) === MAGIC) {
        const dv = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
        const rootSector = dv.getUint32(20, true);
        const rootSize = dv.getUint32(24, true);
        return { partOff: off, rootSector, rootSize };
      }
    }
    return null;
  }

  async function parseXdvdfs(file) {
    const info = await findPartitionOffset(file);
    if (!info) throw new Error('Not a valid Xbox 360 XDVDFS / XGD2 ISO');
    const files = [];
    const queue = [{ sector: info.rootSector, size: info.rootSize, prefix: '' }];

    while (queue.length > 0) {
      const dir = queue.shift();
      if (!dir.sector || !dir.size) continue;
      const buf = await readSlice(file, info.partOff + dir.sector * SECTOR, dir.size);
      const dv = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
      const stack = [0];
      const visited = new Set();

      while (stack.length > 0) {
        const off = stack.pop();
        if (off === 0 && visited.has(0)) continue;
        if (visited.has(off) || off + 14 > buf.length) continue;
        visited.add(off);

        const left = dv.getUint16(off, true);
        const right = dv.getUint16(off + 2, true);
        const sector = dv.getUint32(off + 4, true);
        const size = dv.getUint32(off + 8, true);
        const attr = buf[off + 12];
        const nameLen = buf[off + 13];

        if (right && right !== 0xFFFF) stack.push(right * 4);
        if (left && left !== 0xFFFF) stack.push(left * 4);

        if (nameLen === 0 || off + 14 + nameLen > buf.length) continue;
        const name = decodeAscii(buf, off + 14, nameLen);
        const relPath = dir.prefix ? dir.prefix + '/' + name : name;

        if (attr & 0x10) {
          queue.push({ sector, size, prefix: relPath });
        } else {
          files.push({
            path: relPath,
            offset: info.partOff + sector * SECTOR,
            size,
          });
        }
      }
    }
    files.sort((a, b) => a.offset - b.offset);
    return { partOff: info.partOff, files };
  }

  const api = { parseXdvdfs };
  root.XdvdfsReader = api;
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
})(typeof globalThis !== 'undefined' ? globalThis : self);

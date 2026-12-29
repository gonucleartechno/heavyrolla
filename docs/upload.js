// HEAVY ROLLA beat upload: the SysEx frames for app/bb_upload.c.
// Used by index.html (Web MIDI).
const BBUpload = (() => {
  const HEAD = [0xf0, 0x7d, 0x42, 0x42], SECTOR = 4096, CHUNK = 256;
  const BEGIN = 1, DATA = 2, END = 3;
  const num7 = v => [0, 1, 2, 3, 4].map(i => Math.floor(v / 2 ** (7 * i)) & 0x7f);
  function pack7(bytes) {
    const out = [];
    for (let i = 0; i < bytes.length; i += 7) {
      const group = bytes.slice(i, i + 7);
      out.push(group.reduce((h, b, k) => h | ((b >> 7) << k), 0));
      for (const b of group) out.push(b & 0x7f);
    }
    return out;
  }
  function crc32(bytes) {
    let c = 0xffffffff;
    for (const b of bytes) { c ^= b; for (let k = 0; k < 8; k++) c = (c >>> 1) ^ (0xedb88320 & -(c & 1)); }
    return (c ^ 0xffffffff) >>> 0;
  }
  const frame = (cmd, body) => Uint8Array.from([...HEAD, cmd, ...body, 0xf7]);
  // { begin, sectors: [[frame, ...], ...], end }
  function frames(pack) {
    const sectors = [];
    for (let s = 0; s * SECTOR < pack.length; s++) {
      const list = [];
      for (let o = s * SECTOR; o < Math.min(pack.length, (s + 1) * SECTOR); o += CHUNK)
        list.push(frame(DATA, [...num7(o), ...pack7(pack.subarray(o, Math.min(o + CHUNK, pack.length)))]));
      sectors.push(list);
    }
    return { begin: frame(BEGIN, num7(pack.length)), sectors, end: frame(END, num7(crc32(pack))) };
  }
  // Device replies: { cmd, ok, value } or null.
  function parseReply(m) {
    if (m.length < 12 || m[0] !== 0xf0 || m[1] !== 0x7d || m[2] !== 0x42 || m[3] !== 0x42 || !(m[4] & 0x40)) return null;
    let value = 0;
    for (let i = 0; i < 5; i++) value += m[6 + i] * 2 ** (7 * i);
    return { cmd: m[4] & 0x3f, ok: m[5] === 0, value };
  }
  return { frames, parseReply, crc32, BEGIN, DATA, END };
})();
if (typeof module !== "undefined") module.exports = BBUpload;

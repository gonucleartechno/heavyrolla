// Writes the upload SysEx frames for a pack as length-prefixed records, for
// FM1/firmware/hosttest/bb_upload_host.c.   node upload_frames.js pack.bin out.bin
const fs = require("fs");
const BBUpload = require("../docs/upload.js");
const pack = new Uint8Array(fs.readFileSync(process.argv[2]));
const { begin, sectors, end } = BBUpload.frames(pack);
const parts = [];
for (const f of [begin, ...sectors.flat(), end]) parts.push(Buffer.from([f.length & 255, f.length >> 8]), Buffer.from(f));
fs.writeFileSync(process.argv[3], Buffer.concat(parts));
console.log(`${sectors.flat().length + 2} frames, largest ${Math.max(...sectors.flat().map(f => f.length))} bytes, crc ${BBUpload.crc32(pack).toString(16)}`);

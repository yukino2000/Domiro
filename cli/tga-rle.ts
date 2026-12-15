// True-color TGA type 10. Limit packets to one scanline (TGA 2.0).
// Dimensions, bit depth and top-left orientation have already been checked.
export function validateTgaPackets(data: Buffer, path: string): void {
  const width = data.readUInt16LE(12), height = data.readUInt16LE(14), stride = data[16] / 8;
  let pos = 18 + data[0];
  for (let y = 0; y < height; ++y) {
    for (let remaining = width; remaining > 0;) {
      if (pos >= data.length) throw Error(`${path}: truncated TGA packet`);
      const tag = data[pos++], count = (tag & 127) + 1;
      if (count > remaining) throw Error(`${path}: TGA packet crosses scanline`);
      pos += (tag & 128 ? 1 : count) * stride;
      if (pos > data.length) throw Error(`${path}: truncated TGA packet pixels`);
      remaining -= count;
    }
  }
}

/** Never grow a texture or invalidate offsets in a TGA extension/footer. */
export function compactTga(data: Buffer): Buffer {
  if (data[2] !== 2) return data;
  const width = data.readUInt16LE(12), height = data.readUInt16LE(14), stride = data[16] / 8;
  const start = 18 + data[0];
  if (data.length !== start + width * height * stride) return data;
  const same = (a: number, b: number) => data[a] === data[b] && data[a+1] === data[b+1] &&
    data[a+2] === data[b+2] && (stride === 3 || data[a+3] === data[b+3]);
  const output = Buffer.allocUnsafe(data.length);
  data.copy(output, 0, 0, start);
  output[2] = 10;
  let written = start;
  for (let pos = start; pos < data.length;) {
    const end = pos + width * stride;
    while (pos < end) {
      const first = pos;
      const limit = Math.min(end, first + 128 * stride);
      pos += stride;
      const repeat = pos < limit && same(first, pos);
      if (repeat) {
        while (pos < limit && same(first, pos)) pos += stride;
      } else {
        while (pos < limit && (pos + stride === end || !same(pos, pos + stride))) pos += stride;
      }
      const n = repeat ? stride : pos - first;
      if (written + 1 + n >= data.length) return data;
      output[written++] = (repeat ? 128 : 0) | ((pos - first) / stride - 1);
      data.copy(output, written, first, first + n);
      written += n;
    }
  }
  // Do not retain the full decoded backing store in the asset collection.
  return Buffer.from(output.subarray(0, written));
}

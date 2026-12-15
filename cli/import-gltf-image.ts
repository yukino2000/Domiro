import { crc32, inflateSync } from 'node:zlib';

export const maxPngBytes = 8 * 1024 * 1024;
const maxExtent = 8192;
const signature = Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]);

/** Transcode the supported glTF base-color PNG subset to top-left, straight BGRA TGA. */
export function pngToTga(bytes: Buffer, at: string, remainingPixels = maxExtent * maxExtent): Buffer {
  const fail = (reason: string): never => { throw Error(`${at}: ${reason}`); };
  if (bytes.length > maxPngBytes || bytes.length < 45 || !bytes.subarray(0, 8).equals(signature)) fail('expected a bounded PNG image');
  let cursor = 8, width = 0, height = 0, channels = 0, chunks = 0;
  let dataClosed = false, ended = false, transparentRgb: number[] | undefined;
  const idat: Buffer[] = [];
  while (cursor < bytes.length) {
    if (++chunks > 8192 || bytes.length - cursor < 12) fail('too many PNG chunks or truncated chunk header');
    const size = bytes.readUInt32BE(cursor);
    if (size > bytes.length - cursor - 12) fail('PNG chunk exceeds image bounds');
    const end = cursor + 8 + size;
    const kind = bytes.toString('latin1', cursor + 4, cursor + 8);
    if (!/^[A-Za-z]{4}$/.test(kind) || crc32(bytes.subarray(cursor + 4, end)) !== bytes.readUInt32BE(end)) fail('invalid PNG chunk type or CRC');
    const body = bytes.subarray(cursor + 8, end);
    cursor = end + 4;
    if (chunks === 1 && kind !== 'IHDR') fail('PNG must start with IHDR');
    if (kind === 'IHDR') {
      if (chunks !== 1 || size !== 13) fail('invalid PNG IHDR');
      width = body.readUInt32BE(0);
      height = body.readUInt32BE(4);
      if (width === 0 || height === 0 || width > maxExtent || height > maxExtent) fail(`PNG dimensions must be within 1..${maxExtent}`);
      if (width * height > remainingPixels) fail('converted scene texture pixel budget exceeded');
      if (body[8] !== 8 || (body[9] !== 2 && body[9] !== 6) || body[10] !== 0 || body[11] !== 0 || body[12] !== 0) {
        fail('only non-interlaced 8-bit RGB/RGBA PNG is supported');
      }
      channels = body[9] === 2 ? 3 : 4;
    } else if (kind === 'IDAT') {
      if (dataClosed) fail('PNG IDAT chunks must be consecutive');
      idat.push(body);
    } else if (kind === 'IEND') {
      if (!idat.length || size !== 0 || cursor !== bytes.length) fail('invalid PNG end or trailing data');
      ended = true;
    } else {
      if (idat.length) dataClosed = true;
      if (kind === 'tRNS') {
        if (channels !== 3 || idat.length || size !== 6 || transparentRgb) fail('invalid RGB transparency in PNG');
        transparentRgb = [body.readUInt16BE(0), body.readUInt16BE(2), body.readUInt16BE(4)];
        if (transparentRgb.some(v => v > 255)) fail('invalid 8-bit RGB transparency sample');
      } else if (kind === 'PLTE') {
        if (idat.length || !size || size % 3 !== 0 || size > 768) fail('invalid PNG suggested palette');
      } else if (kind === 'acTL' || kind === 'fcTL' || kind === 'fdAT') {
        fail('animated PNG is not supported');
      } else if (kind[0] >= 'A' && kind[0] <= 'Z') {
        fail(`unsupported critical PNG chunk ${kind}`);
      }
      // glTF defines the texture color space; PNG metadata does not override it.
    }
  }
  if (!ended) fail('missing PNG IEND');
  const rowBytes = width * channels;
  const inflatedLength = (rowBytes + 1) * height;
  let inflated: Buffer;
  try {
    inflated = inflateSync(Buffer.concat(idat), { maxOutputLength: inflatedLength });
  } catch {
    return fail('invalid or oversize PNG deflate stream');
  }
  if (inflated.length !== inflatedLength) fail('PNG scanline length does not match image dimensions');
  const tga = Buffer.alloc(18 + width * height * 4);
  tga[2] = 2;
  tga.writeUInt16LE(width, 12);
  tga.writeUInt16LE(height, 14);
  tga[16] = 32;
  tga[17] = 0x28;
  let prev = Buffer.alloc(rowBytes);
  let row = Buffer.alloc(rowBytes);
  let output = 18;
  for (let y = 0; y < height; ++y) {
    const offset = y * (rowBytes + 1);
    const filter = inflated[offset];
    if (filter > 4) fail('invalid PNG scanline filter');
    for (let x = 0; x < rowBytes; ++x) {
      const a = x < channels ? 0 : row[x - channels];
      const b = prev[x];
      const c = x < channels ? 0 : prev[x - channels];
      let prediction = 0;
      if (filter === 1) prediction = a;
      if (filter === 2) prediction = b;
      if (filter === 3) prediction = (a + b) >>> 1;
      if (filter === 4) {
        const p = a + b - c;
        const da = Math.abs(p - a), db = Math.abs(p - b), dc = Math.abs(p - c);
        prediction = da <= db && da <= dc ? a : db <= dc ? b : c;
      }
      row[x] = (inflated[offset + x + 1] + prediction) & 255;
    }
    for (let x = 0; x < rowBytes; x += channels) {
      const r = row[x], g = row[x + 1], b = row[x + 2];
      tga[output++] = b;
      tga[output++] = g;
      tga[output++] = r;
      tga[output++] = channels === 4 ? row[x + 3] : transparentRgb?.[0] === r && transparentRgb[1] === g && transparentRgb[2] === b ? 0 : 255;
    }
    const swap = prev;
    prev = row;
    row = swap;
  }
  return tga;
}

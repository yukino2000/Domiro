// SPDX-License-Identifier: MIT
import { constants, zstdCompressSync, zstdDecompressSync } from 'node:zlib';

// One checksummed Zstd frame. LE payload: magic, byte lengths of strings and
// indices, length-prefixed UTF-16 strings, u32 indices, then binary64 values.
// UTF-16 preserves even unpaired JS code units. No normalization or rounding:
// this is editable source, not the tessellated/packed render mesh.
const magic = Buffer.from('DMESH001');
const maxBytes = 128 * 1024 * 1024;
const absent = 0xffffffff;
const channels = { color: 4, custom0: 4, custom1: 4, custom2: 4, custom3: 4 };
const vertexFields = Object.entries({ position: 3, ...channels });
const cornerFields = Object.entries({ uv: 2, uv2: 2, normal: 3, ...channels });
const maps = ['weights', 'morphs', 'morphNormals'] as const;
const vertexKeys = ['id', ...vertexFields.map(([k]) => k), ...maps];
const cornerKeys = ['vertex', ...cornerFields.map(([k]) => k)];
type Row = Record<string, unknown>;

function invalid(reason: string): never { throw Error(`binary mesh: ${reason}`); }
function row(value: unknown, at: string, keys?: string[]): Row {
  if (!value || typeof value !== 'object' || Array.isArray(value)) invalid(`${at}: expected an object`);
  if (keys) for (const key of Object.keys(value)) {
    if (!keys.includes(key)) invalid(`${at}: unsupported field ${JSON.stringify(key)}`);
  }
  return value as Row;
}
function list(value: unknown, at: string): unknown[] {
  if (!Array.isArray(value)) invalid(`${at}: expected an array`);
  return value;
}
function id(value: unknown, at: string): string {
  if (typeof value !== 'string' || !value || value.trim() !== value || /[\x00-\x1f\x7f]/.test(value))
    invalid(`${at}: expected a non-empty ID without surrounding whitespace or control characters`);
  return value;
}
function material(value: unknown): string {
  if (typeof value !== 'string' || !value.trim()) invalid('material: expected a non-empty string');
  return value;
}

// Bound expansion into editable JS objects too: indices can reference the same
// attribute row many times. Never allocate arrays from unchecked file counts.
class Budget {
  remaining = 4_000_000;
  take(n: number) {
    this.remaining -= n;
    if (this.remaining < 0) invalid('mesh element limit exceeded');
  }
}

class Writer {
  data = Buffer.allocUnsafe(1024);
  size = 0;
  bytes() { return this.data.subarray(0, this.size); }
  reserve(n: number) {
    const end = this.size + n;
    if (end <= this.data.length) return;
    if (end > maxBytes) invalid('payload size limit exceeded');
    const next = Buffer.allocUnsafe(Math.min(maxBytes, Math.max(end, this.data.length * 2)));
    this.bytes().copy(next);
    this.data = next;
  }
  uint(n: number) {
    this.reserve(4);
    this.size = this.data.writeUInt32LE(n, this.size);
  }
  vector(value: unknown, count: number, at: string) {
    if (!Array.isArray(value) || value.length !== count) invalid(`${at}: expected ${count} finite numbers`);
    this.reserve(count * 8);
    for (const x of value) {
      if (!Number.isFinite(x)) invalid(`${at}: expected ${count} finite numbers`);
      this.size = this.data.writeDoubleLE(x, this.size);
    }
  }
  attributes(obj: Row, fields: [string, number][], at: string) {
    let mask = 0;
    for (let i = 0; i < fields.length; i++) {
      const [name, count] = fields[i];
      if (i && obj[name] === undefined) continue;
      mask |= 1 << i;
      this.vector(obj[name], count, `${at}.${name}`);
    }
    return mask;
  }
}

export function encodeMesh(mesh: unknown): Buffer {
  const source = row(mesh, 'mesh', ['format', 'primitive', 'material', 'vertices', 'faces']);
  if (source.format !== 'domiro.mesh/1') invalid('expected format "domiro.mesh/1"');
  const primitive = [undefined, 'triangles', 'points'].indexOf(source.primitive as string);
  if (primitive < 0) invalid('primitive: expected triangles or points');
  const vertices = list(source.vertices, 'vertices');
  const faces = primitive === 2 && source.faces === undefined ? undefined : list(source.faces, 'faces');
  const budget = new Budget();
  budget.take(vertices.length + (faces?.length ?? 0));
  const strings = new Writer(), indices = new Writer(), values = new Writer(), polygons = new Writer();
  const names = new Map<string, number>();
  function intern(name: string) {
    const found = names.get(name);
    if (found !== undefined) return found;
    const index = names.size;
    names.set(name, index);
    strings.uint(name.length);
    strings.reserve(name.length * 2);
    strings.size += strings.data.write(name, strings.size, name.length * 2, 'utf16le');
    return index;
  }
  const reference = (value: unknown) => value === undefined ? absent : intern(material(value));
  indices.uint(primitive);
  indices.uint(reference(source.material));
  indices.uint(vertices.length);
  indices.uint(faces?.length ?? absent);
  const cornerCountOffset = indices.size;
  indices.uint(0);
  const vertexIds = new Map<string, number>();
  for (const [i, item] of vertices.entries()) {
    const at = `vertices[${i}]`;
    const v = row(item, at, vertexKeys);
    const name = id(v.id, `${at}.id`);
    if (vertexIds.has(name)) invalid(`${at}.id: duplicate ID ${JSON.stringify(name)}`);
    vertexIds.set(name, i);
    indices.uint(intern(name));
    indices.uint(values.attributes(v, vertexFields, at));
    for (const field of maps) {
      if (v[field] === undefined) { indices.uint(absent); continue; }
      const path = `${at}.${field}`;
      const entries = Object.entries(row(v[field], path));
      budget.take(entries.length);
      indices.uint(entries.length);
      for (const [key, value] of entries) {
        indices.uint(intern(id(key, field === 'weights' ? `${path} bone` : `${path} key`)));
        values.vector(field === 'weights' ? [value] : value, field === 'weights' ? 1 : 3, path);
      }
    }
  }
  const faceIds = new Set<string>(), unique = new Map<string, number>();
  for (const [i, item] of (faces ?? []).entries()) {
    const at = `faces[${i}]`;
    const face = row(item, at, ['id', 'material', 'corners']);
    const name = id(face.id, `${at}.id`);
    if (faceIds.has(name)) invalid(`${at}.id: duplicate ID ${JSON.stringify(name)}`);
    faceIds.add(name);
    const corners = list(face.corners, `${at}.corners`);
    if (corners.length < 3) invalid(`${at}: a face needs at least 3 corners`);
    budget.take(corners.length);
    polygons.uint(intern(name));
    polygons.uint(reference(face.material));
    polygons.uint(corners.length);
    const used = new Set<number>();
    for (const [j, entry] of corners.entries()) {
      const path = `${at}.corners[${j}]`;
      const corner = row(entry, path, cornerKeys);
      const vertex = vertexIds.get(id(corner.vertex, `${path}.vertex`));
      if (vertex === undefined) invalid(`${path}.vertex: unknown vertex ID ${JSON.stringify(corner.vertex)}`);
      if (used.has(vertex)) invalid(`${path}.vertex: duplicate ID`);
      used.add(vertex);
      const start = values.size;
      const mask = values.attributes(corner, cornerFields, path);
      // Identity includes authored presence and exact component bits (even -0).
      const key = `${vertex}:${mask}:` + values.data.toString('latin1', start, values.size);
      let index = unique.get(key);
      if (index === undefined) {
        index = unique.size;
        unique.set(key, index);
        indices.uint(vertex);
        indices.uint(mask);
      } else values.size = start;
      polygons.uint(index);
    }
  }
  indices.data.writeUInt32LE(unique.size, cornerCountOffset);
  const header = Buffer.alloc(16);
  magic.copy(header);
  header.writeUInt32LE(strings.size, 8);
  header.writeUInt32LE(indices.size + polygons.size, 12);
  if (16 + strings.size + indices.size + polygons.size + values.size > maxBytes) invalid('payload size limit exceeded');
  const raw = Buffer.concat([header, strings.bytes(), indices.bytes(), polygons.bytes(), values.bytes()]);
  return zstdCompressSync(raw, { pledgedSrcSize: raw.length, params: {
    [constants.ZSTD_c_compressionLevel]: 7, [constants.ZSTD_c_checksumFlag]: 1,
  } });
}

// node:zlib can accept truncated checksums and differs across engines on
// concatenated frames. Require exactly one complete dictionary-free frame
// (RFC 8878 §3.1.1) with a bounded content size before entering zlib.
function unpack(bytes: Buffer) {
  if (bytes.length < 13 || bytes.readUInt32LE(0) !== 0xfd2fb528) invalid('expected a Zstd .mesh file');
  const flags = bytes[4], single = !!(flags & 32), width = flags >>> 6;
  if ((flags & 31) !== 4 || (!single && !width)) invalid('expected Zstd checksum and content size');
  if (width === 3 || (!single && bytes[5] > (17 << 3))) invalid('Zstd size limit exceeded');
  let offset = single ? 5 : 6;
  const length = bytes.readUIntLE(offset, 1 << width) + (width === 1 ? 256 : 0);
  if (!length || length > maxBytes) invalid('Zstd size limit exceeded');
  offset += 1 << width;
  for (;;) {
    if (offset + 3 > bytes.length) invalid('truncated Zstd block');
    const block = bytes.readUIntLE(offset, 3), type = (block >> 1) & 3;
    if (type === 3) invalid('invalid Zstd block');
    offset += 3 + (type === 1 ? 1 : block >>> 3);
    if (block & 1) break;
  }
  if (offset + 4 !== bytes.length) invalid('truncated or trailing Zstd data');
  let raw: Buffer;
  try {
    raw = zstdDecompressSync(bytes, { maxOutputLength: length, params: { [constants.ZSTD_d_windowLogMax]: 27 } });
  } catch (error) { invalid(`Zstd decompression failed: ${String(error)}`); }
  if (raw.length !== length) invalid('Zstd content size mismatch');
  return raw;
}

export function decodeMesh(bytes: Buffer): Record<string, unknown> {
  const raw = unpack(bytes);
  if (raw.length < 16 || !raw.subarray(0, 8).equals(magic)) invalid('invalid mesh header or version');
  const indexStart = 16 + raw.readUInt32LE(8), valueStart = indexStart + raw.readUInt32LE(12);
  if (valueStart > raw.length || (raw.length - valueStart) % 8) invalid('invalid array lengths');
  const names: string[] = [];
  for (let p = 16; p < indexStart;) {
    if (p + 4 > indexStart) invalid('truncated string length');
    const end = p + 4 + raw.readUInt32LE(p) * 2;
    if (end > indexStart || end === p + 4 || names.length >= 4_000_001) invalid('invalid string table');
    names.push(raw.toString('utf16le', p + 4, end));
    p = end;
  }
  let index = indexStart, position = valueStart;
  function uint() {
    if (index + 4 > valueStart) invalid('truncated index array');
    index += 4;
    return raw.readUInt32LE(index - 4);
  }
  function name(i: number) {
    if (i >= names.length) invalid('invalid string index');
    return names[i];
  }
  function readMaterial(target: Row) {
    const i = uint();
    if (i !== absent) target.material = material(name(i));
  }
  function vector(count: number, at: string) {
    if (position + count * 8 > raw.length) invalid(`truncated ${at}`);
    const result: number[] = [];
    for (let i = 0; i < count; i++) {
      const x = raw.readDoubleLE(position);
      if (!Number.isFinite(x)) invalid(`${at}: expected ${count} finite numbers`);
      result.push(x);
      position += 8;
    }
    return result;
  }
  function attributes(target: Row, fields: [string, number][], at: string) {
    const mask = uint();
    if (!(mask & 1) || mask >= (1 << fields.length)) invalid(`${at}: invalid attribute mask`);
    for (const [i, [key, count]] of fields.entries()) {
      if (mask & (1 << i)) target[key] = vector(count, `${at}.${key}`);
    }
  }
  const budget = new Budget(), primitive = uint();
  if (primitive > 2) invalid('invalid primitive');
  const vertices: Row[] = [], faces: Row[] = [];
  const mesh: Row = { format: 'domiro.mesh/1', vertices };
  if (primitive) mesh.primitive = primitive === 1 ? 'triangles' : 'points';
  readMaterial(mesh);
  const vertexCount = uint(), faceCount = uint(), cornerCount = uint();
  if (faceCount !== absent) mesh.faces = faces;
  else if (primitive !== 2) invalid('missing faces');
  budget.take(vertexCount + (faceCount === absent ? 0 : faceCount));
  const ids = new Set<string>();
  for (let i = 0; i < vertexCount; i++) {
    const at = `vertices[${i}]`, key = id(name(uint()), `${at}.id`);
    if (ids.has(key)) invalid(`${at}.id: duplicate ID`);
    ids.add(key);
    const v: Row = { id: key };
    attributes(v, vertexFields, at);
    for (const field of maps) {
      const count = uint();
      if (count === absent) continue;
      budget.take(count);
      const entries = new Map<string, unknown>();
      for (let j = 0; j < count; j++) {
        const k = id(name(uint()), `${at}.${field} key`);
        if (entries.has(k)) invalid(`duplicate ${field} key`);
        entries.set(k, field === 'weights' ? vector(1, field)[0] : vector(3, field));
      }
      v[field] = Object.fromEntries(entries);
    }
    vertices.push(v);
  }
  if (cornerCount > budget.remaining) invalid('invalid corner count');
  const corners: Row[] = [];
  for (let i = 0; i < cornerCount; i++) {
    const vertex = uint();
    if (vertex >= vertices.length) invalid('invalid vertex index');
    const corner = { vertex: vertices[vertex].id };
    attributes(corner, cornerFields, `corners[${i}]`);
    corners.push(corner);
  }
  ids.clear();
  let seen = 0;
  for (let i = 0; faceCount !== absent && i < faceCount; i++) {
    const key = id(name(uint()), `faces[${i}].id`);
    if (ids.has(key)) invalid(`faces[${i}].id: duplicate ID`);
    ids.add(key);
    const polygon: Row[] = [], face = { id: key, corners: polygon };
    readMaterial(face);
    const count = uint();
    if (count < 3) invalid('a face needs at least 3 corners');
    budget.take(count);
    const used = new Set<unknown>();
    for (let j = 0; j < count; j++) {
      const k = uint();
      if (k >= corners.length || k > seen) invalid('invalid corner index');
      const corner = corners[k];
      if (used.has(corner.vertex)) invalid('duplicate vertex in face');
      used.add(corner.vertex);
      // First-use ordering lets the first face own the row. Reused corners
      // need independent arrays so editing one face never edits another.
      if (k === seen) { seen++; polygon.push(corner); }
      else {
        const copy: Row = { vertex: corner.vertex };
        for (const [field] of cornerFields) if (corner[field]) copy[field] = (corner[field] as number[]).slice();
        polygon.push(copy);
      }
    }
    faces.push(face);
  }
  if (seen !== cornerCount || index !== valueStart || position !== raw.length) invalid('unused mesh data');
  return mesh;
}

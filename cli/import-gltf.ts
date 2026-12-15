import fs from 'node:fs';
import { basename, dirname, extname, join, resolve } from 'node:path';
import { triangulate, type Vec2, type Vec3 } from './asset-triangulation';
import { maxPngBytes, pngToTga } from './import-gltf-image';
import { compactTga } from './tga-rle';

type RecordValue = Record<string, unknown>;
type Accessor = {
  count: number; size: number; component: number; type: unknown; normalized: boolean;
  view: Buffer; start: number; stride: number; strided: boolean; target: number | undefined;
};
type Rgba = [number, number, number, number];
type Primitive = {
  positions: Vec3[]; uvs: Vec2[] | undefined; indices: number[]; at: string;
  normals?: Vec3[];
  colors?: Rgba[];
  uv2s?: Vec2[];
  material?: number;
  influences?: { joints: number[]; weights: number[] }[];
  morphs: { positions?: Vec3[]; normals?: Vec3[] }[];
};
type SourceMesh = { primitives: Primitive[]; weights: number[] };
type SourceNode = { mesh?: number; skin?: number; weights?: number[]; local: Matrix; data: RecordValue; children: number[] };
type ImportInstance = { node: number; mesh: number; world: Matrix; skin?: number; weights: number[] };
type Matrix = readonly number[];
type Mesh = {
  format: 'domiro.mesh/1';
  vertices: { id: string; position: Vec3; color?: Rgba; weights?: Record<string, number>;
    morphs?: Record<string, Vec3>; morphNormals?: Record<string, Vec3> }[];
  faces: { id: string; material?: string; corners: { vertex: string; uv: Vec2; uv2?: Vec2; normal?: Vec3 }[] }[];
};
type MaterialAsset = {
  format: 'domiro.material/1'; baseColorFactor: [number, number, number, number];
  alphaMode: 'opaque' | 'blend' | 'mask'; alphaCutoff?: number; baseTexture?: string;
  baseSampler?: ReturnType<typeof baseSampler>;
  vertexColorAsAlbedo?: boolean;
  fragment?: { nodes: [{ id: 'base'; op: 'baseColor' }]; output: 'base' };
};
type SourceMaterial = { path: string; asset: MaterialAsset; baseUv?: 0 | 1; doubleSided: boolean };
type BufferView = { view: Buffer; start: number; stride: number | undefined; target: number | undefined };
type Quat = [number, number, number, number];
type Rest = { translation: Vec3; rotation: Quat; scale: Vec3 };
type RigAsset = { format: 'domiro.rig/1'; id: string; joints: { id: string; parent: string | null; rest?: Rest }[] };
type SkinAsset = { format: 'domiro.skin/1'; rig: string; mesh: string; modelFromRig: Matrix; inverseBind: Record<string, Matrix> };
type Key<T> = { time: number; value: T };
type JointPath = 'translation' | 'rotation' | 'scale';
type JointInterpolation = 'STEP' | 'CUBICSPLINE';
type JointKey<T> = Key<T> & ({ inTangent: T; outTangent: T } | { inTangent?: never; outTangent?: never });
type JointTrack = {
  joint: string; translation?: JointKey<Vec3>[]; rotation?: JointKey<Quat>[]; scale?: JointKey<Vec3>[];
  interpolation?: Partial<Record<JointPath, JointInterpolation>>;
};
type ClipAsset = { format: 'domiro.clip/1' | 'domiro.clip/2'; rig: string; duration: number; tracks: JointTrack[]; morphWeights?: Record<string, Key<number>[]> };
type RigImport = { asset: RigAsset; nodes: Set<number>; slots: string[]; inverseBind: Record<string, Matrix> };
type SceneGraph = { instances: ImportInstance[]; nodes: SourceNode[]; parents: Int32Array; selectedNodes: Set<number> };

const MiB = 1024 * 1024;
const maxJson = 8 * MiB;
const maxBin = 64 * MiB;
const maxRecords = 8192;
const maxVertices = 200_000;
const maxFaces = 200_000;
const maxMorphDeltas = 200_000;
const maxTrackKeys = 200_000;
const maxMorphs = 32;
const identity: Matrix = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1];
const decoder = new TextDecoder('utf-8', { fatal: true });
const jointId = (n: number) => `joint-${n}`;
const morphId = (n: number) => `morph-${n}`;
const unlitExtension = 'KHR_materials_unlit';

function fail(at: string, reason: string): never {
  throw Error(`${at}: ${reason}`);
}

function record(value: unknown, at: string, keys: string): RecordValue {
  if (value === null || typeof value !== 'object' || Array.isArray(value)) fail(at, 'expected a JSON object');
  const accepted = keys.split(' ');
  for (const key of Object.keys(value)) {
    if (key !== 'extras' && !accepted.includes(key)) fail(at, `unsupported field ${JSON.stringify(key)}`);
  }
  return value as RecordValue;
}

function list(value: unknown, at: string, min = 0): unknown[] {
  if (!Array.isArray(value) || value.length < min || value.length > maxRecords) {
    fail(at, `expected an array of ${min} to ${maxRecords} entries`);
  }
  return value;
}

function integer(value: unknown, at: string, min: number, max: number): number {
  if (typeof value !== 'number' || !Number.isSafeInteger(value) || value < min || value > max) {
    fail(at, `expected an integer in [${min}, ${max}]`);
  }
  return value;
}

function index(value: unknown, length: number, at: string): number {
  if (typeof value !== 'number' || !Number.isSafeInteger(value) || value < 0 || value >= length) {
    fail(at, `reference out of range (expected an index into ${length} entries)`);
  }
  return value;
}

function vector(value: unknown, length: number, at: string): number[] {
  if (!Array.isArray(value) || value.length !== length || !value.every(Number.isFinite)) {
    fail(at, `expected ${length} finite numbers`);
  }
  return value;
}

function readBounded(file: string, at: string, min: number, max: number): Buffer {
  if (!fs.lstatSync(file).isFile()) fail(at, 'expected a regular file, not a symlink or special file');
  const { O_RDONLY, O_NOFOLLOW, O_NONBLOCK } = fs.constants;
  const fd = fs.openSync(file, O_RDONLY | (O_NOFOLLOW ?? 0) | (O_NONBLOCK ?? 0));
  try {
    const stat = fs.fstatSync(fd);
    if (!stat.isFile()) fail(at, 'expected a regular file');
    if (stat.size < min || stat.size > max) fail(at, `file size ${stat.size} is outside [${min}, ${max}] bytes`);
    const bytes = Buffer.allocUnsafe(stat.size);
    let offset = 0;
    while (offset < bytes.length) {
      const count = fs.readSync(fd, bytes, offset, bytes.length - offset, offset);
      if (count === 0) fail(at, 'file truncated during read');
      offset += count;
    }
    if (fs.readSync(fd, Buffer.alloc(1), 0, 1, offset) !== 0) fail(at, 'file grew during read');
    return bytes;
  } finally {
    fs.closeSync(fd);
  }
}

function parseJson(bytes: Buffer): unknown {
  if (bytes.length === 0 || bytes.length > maxJson) fail('glTF JSON', `expected 1 to ${maxJson} bytes`);
  try {
    return JSON.parse(decoder.decode(bytes));
  } catch (error) {
    fail('glTF JSON', `invalid UTF-8 or JSON: ${error instanceof Error ? error.message : String(error)}`);
  }
}

function readContainer(input: string): { json: unknown; binary?: Buffer } {
  const extension = extname(input).toLowerCase();
  if (extension === '.gltf') return { json: parseJson(readBounded(input, 'glTF JSON', 1, maxJson)) };
  if (extension !== '.glb') fail('input', 'expected a .glb or .gltf file');
  const bytes = readBounded(input, 'GLB', 12, 28 + maxJson + maxBin + 3);
  if (bytes.readUInt32LE(0) !== 0x46546c67) fail('GLB header', 'invalid magic');
  if (bytes.readUInt32LE(4) !== 2) fail('GLB header', 'only GLB version 2 is supported');
  if (bytes.readUInt32LE(8) !== bytes.length) fail('GLB header', 'declared length does not match file size');
  let cursor = 12;
  const chunk = (type: number, name: string): Buffer => {
    if (bytes.length - cursor < 8) fail(`GLB ${name} chunk`, 'missing or truncated chunk header');
    const length = bytes.readUInt32LE(cursor);
    const actualType = bytes.readUInt32LE(cursor + 4);
    cursor += 8;
    if (actualType !== type) fail(`GLB ${name} chunk`, 'unexpected chunk type');
    if (length % 4 !== 0 || length > bytes.length - cursor) fail(`GLB ${name} chunk`, 'misaligned or out-of-bounds length');
    const result = bytes.subarray(cursor, cursor + length);
    cursor += length;
    return result;
  };
  const json = parseJson(chunk(0x4e4f534a, 'JSON'));
  const binary = cursor < bytes.length ? chunk(0x004e4942, 'BIN') : undefined;
  if (cursor !== bytes.length) fail('GLB', 'unsupported extra chunks');
  return { json, binary };
}

function localResource(root: string, uri: unknown, at: string, kind: 'buffer' | 'image', extension: string): string {
  if (typeof uri !== 'string' || uri.length > 1024) fail(at, `expected a confined local ${kind} URI`);
  const parts = uri.split('/');
  // Reject URI schemes, Windows drive/ADS/UNC syntax, encoding, query/hash,
  // traversal and device names before touching any source-selected path.
  for (const part of parts) {
    if (!/^[a-z0-9._-]{1,255}$/i.test(part) || part.endsWith('.') ||
        /^(con|prn|aux|nul|com[0-9]|lpt[0-9])(?:\.|$)/i.test(part)) {
      fail(at, `expected a confined local ${kind} URI (plain relative path segments only)`);
    }
  }
  if (extname(uri).toLowerCase() !== extension) fail(at, `only local ${extension} ${kind} files are supported`);
  let file = root;
  for (let i = 0; i < parts.length; ++i) {
    file = join(file, parts[i]);
    const entry = fs.lstatSync(file);
    if (entry.isSymbolicLink() || (i < parts.length - 1 ? !entry.isDirectory() : !entry.isFile())) {
      fail(at, 'expected a local regular file without symlinks or junctions');
    }
  }
  return file;
}

function readBuffers(doc: RecordValue, root: string, binary: Buffer | undefined): Buffer[] {
  let total = 0;
  return list(doc.buffers, 'buffers', 1).map((value, i) => {
    const at = `buffers[${i}]`;
    const buffer = record(value, at, 'byteLength uri name');
    const length = integer(buffer.byteLength, `${at}.byteLength`, 1, maxBin);
    total += length;
    if (total > maxBin) fail('buffers', `combined byteLength exceeds ${maxBin} bytes`);
    if (i !== 0 || binary === undefined) {
      if (typeof buffer.uri !== 'string') fail(`${at}.uri`, 'expected a local buffer URI (or GLB BIN for buffer 0)');
      const atUri = `${at}.uri`;
      return readBounded(localResource(root, buffer.uri, atUri, 'buffer', '.bin'), atUri, length, length);
    }
    if (buffer.uri !== undefined) fail(`${at}.uri`, 'buffer 0 must reference the GLB BIN chunk without a URI');
    if (binary.length < length || binary.length - length > 3 || binary.subarray(length).some(byte => byte !== 0)) {
      fail(`${at}.byteLength`, 'does not match GLB BIN chunk and its zero padding');
    }
    return binary.subarray(0, length);
  });
}

function readViews(doc: RecordValue, buffers: Buffer[]): BufferView[] {
  return list(doc.bufferViews, 'bufferViews', 1).map((value, i) => {
    const at = `bufferViews[${i}]`;
    const view = record(value, at, 'buffer byteOffset byteLength byteStride target name');
    const buffer = buffers[index(view.buffer, buffers.length, `${at}.buffer`)];
    const start = view.byteOffset === undefined ? 0 : integer(view.byteOffset, `${at}.byteOffset`, 0, buffer.length);
    const length = integer(view.byteLength, `${at}.byteLength`, 1, buffer.length);
    if (length > buffer.length - start) fail(at, 'range exceeds buffer bounds');
    const stride = view.byteStride === undefined ? undefined : integer(view.byteStride, `${at}.byteStride`, 4, 252);
    if (stride !== undefined && stride % 4 !== 0) fail(`${at}.byteStride`, 'must be divisible by four');
    const target = view.target;
    if (target !== undefined && target !== 34962 && target !== 34963) fail(`${at}.target`, 'unsupported buffer target');
    return { view: buffer.subarray(start, start + length), start, stride, target };
  });
}

function patchSparse(value: unknown, views: BufferView[], at: string, count: number,
                     size: number, element: number, stride: number, dst: Buffer) {
  const sparse = record(value, at, 'count indices values');
  const changes = integer(sparse.count, `${at}.count`, 1, count);
  const indices = record(sparse.indices, `${at}.indices`, 'bufferView byteOffset componentType');
  const values = record(sparse.values, `${at}.values`, 'bufferView byteOffset');
  const kind = indices.componentType;
  const width = kind === 5121 ? 1 : kind === 5123 ? 2 : kind === 5125 ? 4 : 0;
  if (!width) fail(`${at}.indices.componentType`, 'expected unsigned byte, short or int');
  function packed(part: RecordValue, role: string, alignment: number, bytes: number) {
    const path = `${at}.${role}`;
    const view = views[index(part.bufferView, views.length, `${path}.bufferView`)];
    if (view.target !== undefined || view.stride !== undefined) fail(path, 'sparse bufferView cannot have target or byteStride');
    const start = part.byteOffset === undefined ? 0 : integer(part.byteOffset, `${path}.byteOffset`, 0, view.view.length);
    if (start % alignment || (view.start + start) % alignment) fail(path, 'misaligned sparse data');
    if (start + bytes > view.view.length) fail(path, 'sparse range exceeds bufferView bounds');
    return view.view.subarray(start, start + bytes);
  }
  const rows = packed(indices, 'indices', width, changes * width);
  const data = packed(values, 'values', size, changes * element);
  let last = -1;
  for (let i = 0; i < changes; i++) {
    const row = rows.readUIntLE(i * width, width);
    if (row <= last || row >= count) fail(`${at}.indices[${i}]`, 'expected strictly increasing indices within accessor count');
    data.copy(dst, row * stride, i * element, (i + 1) * element);
    last = row;
  }
}

function readAccessors(doc: RecordValue, views: BufferView[]): Accessor[] {
  let expanded = 0;
  return list(doc.accessors, 'accessors', 1).map((value, i) => {
    const at = `accessors[${i}]`;
    const acc = record(value, at, 'bufferView byteOffset count componentType normalized type min max name sparse');
    const view = acc.bufferView === undefined ? undefined : views[index(acc.bufferView, views.length, `${at}.bufferView`)];
    if (!view && acc.byteOffset !== undefined) fail(at, 'byteOffset requires a bufferView');
    const component = acc.componentType;
    const size = component === 5121 ? 1 : component === 5123 ? 2 : component === 5125 || component === 5126 ? 4 : 0;
    if (size === 0) fail(`${at}.componentType`, 'unsupported component type');
    const dimensions = acc.type === 'SCALAR' ? 1 : acc.type === 'VEC2' ? 2 : acc.type === 'VEC3' ? 3 :
      acc.type === 'VEC4' ? 4 : acc.type === 'MAT4' && component === 5126 ? 16 : 0;
    if (dimensions === 0) fail(`${at}.type`, 'expected SCALAR, VEC2, VEC3, VEC4 or FLOAT MAT4');
    if (acc.normalized !== undefined && typeof acc.normalized !== 'boolean') fail(`${at}.normalized`, 'expected a boolean');
    if (acc.normalized === true && component !== 5121 && component !== 5123) fail(`${at}.normalized`, 'unsupported component type for normalization');
    const count = integer(acc.count, `${at}.count`, 1, Math.max(maxVertices, 3 * maxFaces));
    const element = dimensions * size;
    const stride = view?.stride ?? element;
    const start = acc.byteOffset === undefined ? 0 : integer(acc.byteOffset, `${at}.byteOffset`, 0, view!.view.length);
    if (start % size !== 0 || ((view?.start ?? 0) + start) % size !== 0 || stride < element) fail(at, 'invalid component alignment or stride');
    const length = (count - 1) * stride + element;
    if (view && start + length > view.view.length) fail(at, 'range exceeds bufferView bounds');
    let bytes = view?.view;
    if (!bytes || acc.sparse !== undefined) {
      // Accessors can alias an interleaved view. Never patch the shared source.
      expanded += start + length;
      if (expanded > maxBin) fail(at, 'expanded accessor budget exceeds 64 MiB');
      bytes = Buffer.alloc(start + length);
      view?.view.copy(bytes, start, start, start + length);
      if (acc.sparse !== undefined) patchSparse(acc.sparse, views, `${at}.sparse`, count, size, element, stride, bytes.subarray(start));
    }
    const min = acc.min === undefined ? undefined : vector(acc.min, dimensions, `${at}.min`);
    const max = acc.max === undefined ? undefined : vector(acc.max, dimensions, `${at}.max`);
    if (min && max && min.some((entry, n) => entry > max[n])) fail(at, 'min exceeds max');
    // The component check above allows only these four numeric codes.
    return { count, size, component: component as number, type: acc.type, normalized: acc.normalized === true,
      view: bytes, start, stride, strided: view?.stride !== undefined, target: view?.target };
  });
}

const wraps = new Map([
  [10497, 'repeat'], [33648, 'mirroredRepeat'], [33071, 'clampToEdge'],
] as const);
const magnifiers = new Map([[9728, 'nearest'], [9729, 'linear']] as const);
const minifiers = new Map([
  [9728, 'nearest'], [9729, 'linear'],
  [9984, 'nearestMipmapNearest'], [9985, 'linearMipmapNearest'],
  [9986, 'nearestMipmapLinear'], [9987, 'linearMipmapLinear'],
] as const);

function samplerValue<T>(options: ReadonlyMap<number, T>, value: unknown, fallback: number, at: string): T {
  const resolved = value === undefined ? fallback : value;
  const result = typeof resolved === 'number' ? options.get(resolved) : undefined;
  if (result === undefined) fail(at, 'unsupported glTF sampler enum');
  return result;
}

function baseSampler(sampler: RecordValue, at: string) {
  // glTF requires repeat for omitted wraps, but leaves automatic filtering
  // unspecified. Resolve it to linear magnification and trilinear minification.
  return {
    wrapS: samplerValue(wraps, sampler.wrapS, 10497, `${at}.wrapS`),
    wrapT: samplerValue(wraps, sampler.wrapT, 10497, `${at}.wrapT`),
    minFilter: samplerValue(minifiers, sampler.minFilter, 9987, `${at}.minFilter`),
    magFilter: samplerValue(magnifiers, sampler.magFilter, 9729, `${at}.magFilter`),
  };
}

function readMaterials(doc: RecordValue, root: string, views: BufferView[], usedExtensions: ReadonlySet<unknown>, warnings: string[]) {
  const samplers = (doc.samplers === undefined ? [] : list(doc.samplers, 'samplers')).map((value, i) => {
    const at = `samplers[${i}]`;
    return baseSampler(record(value, at, 'name magFilter minFilter wrapS wrapT'), at);
  });
  const automaticSampler = baseSampler({}, 'samplers');
  let remainingPixels = 8192 * 8192;
  const images = (doc.images === undefined ? [] : list(doc.images, 'images')).map((value, i) => {
    const at = `images[${i}]`;
    const image = record(value, at, 'name mimeType uri bufferView');
    if (image.mimeType !== undefined && image.mimeType !== 'image/png') {
      fail(`${at}.mimeType`, 'only image/png is supported; use a PNG source texture and preserve PNG when exporting glTF');
    }
    if ((image.uri === undefined) === (image.bufferView === undefined)) fail(at, 'expected exactly one of uri or bufferView');
    let bytes: Buffer;
    if (image.bufferView !== undefined) {
      const view = views[index(image.bufferView, views.length, `${at}.bufferView`)];
      if (view.stride !== undefined || view.target !== undefined || image.mimeType !== 'image/png') {
        fail(at, 'embedded image requires image/png and a plain bufferView without stride or target');
      }
      bytes = view.view;
    } else if (typeof image.uri === 'string' && image.uri.startsWith('data:image/png;base64,')) {
      const encoded = image.uri.slice('data:image/png;base64,'.length);
      if (encoded.length > 4 * Math.ceil(maxPngBytes / 3) || encoded.length % 4 !== 0 || !/^[A-Za-z0-9+/]+={0,2}$/.test(encoded)) {
        fail(`${at}.uri`, 'invalid or oversized image/png base64 data URI');
      }
      bytes = Buffer.from(encoded, 'base64');
      if (bytes.toString('base64') !== encoded) fail(`${at}.uri`, 'noncanonical image/png base64');
    } else {
      const atUri = `${at}.uri`;
      bytes = readBounded(localResource(root, image.uri, atUri, 'image', '.png'), atUri, 1, maxPngBytes);
    }
    const tga = pngToTga(bytes, at, remainingPixels);
    remainingPixels -= (tga.length - 18) / 4;
    return { path: `textures/image-${i}.tga`, tga: compactTga(tga) };
  });
  const textures = (doc.textures === undefined ? [] : list(doc.textures, 'textures')).map((value, i) => {
    const at = `textures[${i}]`;
    const texture = record(value, at, 'name source sampler');
    const sampler = texture.sampler === undefined ? automaticSampler : samplers[index(texture.sampler, samplers.length, `${at}.sampler`)];
    const image = images[index(texture.source, images.length, `${at}.source`)];
    return { path: image.path, sampler };
  });
  const materials = (doc.materials === undefined ? [] : list(doc.materials, 'materials')).map((value, i): SourceMaterial => {
    const at = `materials[${i}]`;
    const material = record(value, at, 'name pbrMetallicRoughness alphaMode alphaCutoff doubleSided extensions');
    const extensions = material.extensions === undefined ? {} : record(material.extensions, `${at}.extensions`, unlitExtension);
    const unlit = Object.hasOwn(extensions, unlitExtension);
    if (unlit) {
      const where = `${at}.extensions.${unlitExtension}`;
      if (!usedExtensions.has(unlitExtension)) fail(where, 'must be declared in extensionsUsed');
      record(extensions[unlitExtension], where, '');
    }
    if (material.doubleSided !== undefined && typeof material.doubleSided !== 'boolean') {
      fail(`${at}.doubleSided`, 'expected a boolean');
    }
    const doubleSided = material.doubleSided === true;
    if (doubleSided && !unlit) fail(`${at}.doubleSided`, 'double-sided lighting is unsupported; only unlit materials can be double-sided');
    if (material.alphaMode !== undefined && material.alphaMode !== 'OPAQUE' && material.alphaMode !== 'BLEND' &&
        material.alphaMode !== 'MASK') {
      fail(`${at}.alphaMode`, 'only OPAQUE, BLEND, and MASK are supported');
    }
    if (material.alphaCutoff !== undefined &&
        (material.alphaMode === undefined || typeof material.alphaCutoff !== 'number' ||
         !Number.isFinite(material.alphaCutoff) || material.alphaCutoff < 0)) {
      fail(`${at}.alphaCutoff`, 'expected a nonnegative finite number with explicit alphaMode');
    }
    const masked = material.alphaMode === 'MASK';
    const pbrAt = `${at}.pbrMetallicRoughness`;
    const pbr = material.pbrMetallicRoughness === undefined ? {} :
      record(material.pbrMetallicRoughness, pbrAt, 'baseColorFactor baseColorTexture metallicFactor roughnessFactor');
    const mr = ['metallicFactor', 'roughnessFactor'].map(key => {
      const v = pbr[key] === undefined ? 1 : pbr[key];
      if (typeof v !== 'number' || !(v >= 0 && v <= 1)) fail(`${pbrAt}.${key}`, 'expected a number within [0, 1]');
      return v;
    });
    if (!unlit && mr.some(v => v !== 1)) {
      warnings.push(`${pbrAt}: Domiro lighting does not implement metallicFactor (${mr[0]}) or roughnessFactor (${mr[1]}).`);
    }
    const factor = pbr.baseColorFactor === undefined ? [1, 1, 1, 1] : vector(pbr.baseColorFactor, 4, `${pbrAt}.baseColorFactor`);
    if (factor.some(v => v < 0 || v > 1)) fail(`${pbrAt}.baseColorFactor`, 'expected components within [0, 1]');
    const asset: MaterialAsset = {
      format: 'domiro.material/1', baseColorFactor: factor as MaterialAsset['baseColorFactor'],
      alphaMode: masked ? 'mask' : material.alphaMode === 'BLEND' ? 'blend' : 'opaque',
      ...(unlit ? { fragment: { nodes: [{ id: 'base', op: 'baseColor' }], output: 'base' } } : {}),
    };
    // glTF ignores cutoff outside MASK.
    if (masked) {
      const cutoff = typeof material.alphaCutoff === 'number' ? material.alphaCutoff : .5;
      const rounded = Math.fround(cutoff);
      // A cutoff above one discards all fragments. Preserve that result
      // even if float32 rounds it back to one or overflows.
      asset.alphaCutoff = cutoff > 1 && (rounded <= 1 || !Number.isFinite(rounded)) ? 2 : cutoff;
    }
    let baseUv: SourceMaterial['baseUv'];
    if (pbr.baseColorTexture !== undefined) {
      const where = `${pbrAt}.baseColorTexture`;
      const info = record(pbr.baseColorTexture, where, 'index texCoord');
      if (info.texCoord !== undefined && info.texCoord !== 0 && info.texCoord !== 1) {
        fail(`${where}.texCoord`, 'base textures support TEXCOORD_0 or TEXCOORD_1 only');
      }
      baseUv = info.texCoord === 1 ? 1 : 0;
      const texture = textures[index(info.index, textures.length, `${where}.index`)];
      asset.baseTexture = texture.path;
      asset.baseSampler = texture.sampler;
    }
    return { path: `materials/material-${i}.material.json`, asset, baseUv, doubleSided };
  });
  return { materials, images };
}

function componentAt(accessor: Accessor, n: number, c = 0): number {
  const offset = accessor.start + n * accessor.stride + c * accessor.size;
  const bytes = accessor.view;
  switch (accessor.component) {
    case 5121: return accessor.normalized ? bytes[offset] / 255 : bytes[offset];
    case 5123: return bytes.readUInt16LE(offset) / (accessor.normalized ? 65535 : 1);
    case 5125: return bytes.readUInt32LE(offset);
    default: return bytes.readFloatLE(offset);
  }
}

function components(accessor: Accessor, row: number, size: number, at: string): number[] {
  const tuple = Array.from({ length: size }, (_, c) => componentAt(accessor, row, c));
  if (!tuple.every(Number.isFinite)) fail(at, `non-finite component at element ${row}`);
  return tuple;
}

function vertexAccessor(attr: Accessor, at: string): void {
  if (attr.start % 4 !== 0 || attr.stride % 4 !== 0 || (attr.target !== undefined && attr.target !== 34962)) {
    fail(at, 'vertex data requires four-byte accessor alignment and an ARRAY_BUFFER target when specified');
  }
}

function readMeshes(doc: RecordValue, accessors: Accessor[], materials: SourceMaterial[], warnings: string[]): SourceMesh[] {
  let primitiveCount = 0;
  let totalVertices = 0;
  let totalFaces = 0;
  let morphDeltas = 0;
  return list(doc.meshes, 'meshes', 1).map((value, m) => {
    const at = `meshes[${m}]`;
    const mesh = record(value, at, 'name primitives weights');
    const primitives = list(mesh.primitives, `${at}.primitives`, 1).map((value, p): Primitive => {
      const where = `${at}.primitives[${p}]`;
      if (++primitiveCount > maxRecords) fail('meshes', `more than ${maxRecords} primitives`);
      const primitive = record(value, where, 'attributes indices mode targets material');
      if (primitive.mode !== undefined && primitive.mode !== 4) fail(`${where}.mode`, 'only TRIANGLES (4) are supported');
      const attrs = record(primitive.attributes, `${where}.attributes`, 'POSITION NORMAL COLOR_0 TEXCOORD_0 TEXCOORD_1 JOINTS_0 WEIGHTS_0 JOINTS_1 WEIGHTS_1');
      const get = (value: unknown, role: string) => accessors[index(value, accessors.length, `${where}.${role}`)];
      const position = get(attrs.POSITION, 'attributes.POSITION');
      if (position.type !== 'VEC3' || position.component !== 5126 || position.normalized) {
        fail(`${where}.attributes.POSITION`, 'expected a FLOAT VEC3');
      }
      const texcoord = (key: 'TEXCOORD_0' | 'TEXCOORD_1') => {
        if (attrs[key] === undefined) return undefined;
        const location = `${where}.attributes.${key}`;
        const acc = get(attrs[key], `attributes.${key}`);
        if (acc.type !== 'VEC2' || acc.count !== position.count || (acc.component !== 5126 && !acc.normalized)) {
          fail(location, 'expected FLOAT or normalized unsigned byte/short VEC2 matching POSITION count');
        }
        vertexAccessor(acc, location);
        return acc;
      };
      vertexAccessor(position, `${where}.attributes.POSITION`);
      const uv0 = texcoord('TEXCOORD_0');
      const uv1 = texcoord('TEXCOORD_1');
      if (uv1 && !uv0) fail(`${where}.attributes.TEXCOORD_1`, 'indexed UV sets must start with TEXCOORD_0');
      const material = primitive.material === undefined ? undefined : index(primitive.material, materials.length, `${where}.material`);
      const baseUv = material === undefined ? undefined : materials[material].baseUv;
      if ((baseUv === 0 && !uv0) || (baseUv === 1 && !uv1)) {
        fail(where, `base texture requires a TEXCOORD_${baseUv} accessor`);
      }
      if (baseUv === 1) {
        warnings.push(`${where}: TEXCOORD_1 is stored as Domiro uv for base sampling; TEXCOORD_0 is preserved in uv2.`);
      }
      const normal = attrs.NORMAL === undefined ? undefined : get(attrs.NORMAL, 'attributes.NORMAL');
      if (normal) {
        if (normal.type !== 'VEC3' || normal.component !== 5126 || normal.count !== position.count) {
          fail(`${where}.attributes.NORMAL`, 'expected a FLOAT VEC3 matching POSITION count');
        }
        vertexAccessor(normal, `${where}.attributes.NORMAL`);
      }
      const color = attrs.COLOR_0 === undefined ? undefined : get(attrs.COLOR_0, 'attributes.COLOR_0');
      if (color) {
        if ((color.type !== 'VEC3' && color.type !== 'VEC4') || color.count !== position.count ||
            (color.component !== 5126 && !color.normalized)) {
          fail(`${where}.attributes.COLOR_0`, 'expected FLOAT or normalized unsigned byte/short VEC3 or VEC4 matching POSITION count');
        }
        vertexAccessor(color, `${where}.attributes.COLOR_0`);
      }
      const sets: { joints: Accessor; weights: Accessor }[] = [];
      for (let set = 0; set < 2; ++set) {
        const j = `JOINTS_${set}`, w = `WEIGHTS_${set}`;
        if (attrs[j] === undefined && attrs[w] === undefined) continue;
        if (attrs[j] === undefined || attrs[w] === undefined) fail(`${where}.attributes`, `${j} and ${w} must be paired`);
        if (set !== sets.length) fail(`${where}.attributes`, 'joint sets must start with JOINTS_0 and WEIGHTS_0');
        const joints = get(attrs[j], `attributes.${j}`), weights = get(attrs[w], `attributes.${w}`);
        if (joints.type !== 'VEC4' || joints.normalized || ![5121, 5123].includes(joints.component) || joints.count !== position.count) {
          fail(`${where}.attributes.${j}`, 'expected unnormalized UNSIGNED_BYTE or UNSIGNED_SHORT VEC4 matching POSITION count');
        }
        if (weights.type !== 'VEC4' || (weights.component !== 5126 && !weights.normalized) || weights.count !== position.count) {
          fail(`${where}.attributes.${w}`, 'expected FLOAT or normalized unsigned byte/short VEC4 matching POSITION count');
        }
        vertexAccessor(joints, `${where}.attributes.${j}`);
        vertexAccessor(weights, `${where}.attributes.${w}`);
        sets.push({ joints, weights });
      }
      if (primitive.indices === undefined) fail(`${where}.indices`, 'non-indexed primitives are not supported');
      const indices = get(primitive.indices, 'indices');
      if (indices.type !== 'SCALAR' || indices.component === 5126 || indices.normalized || indices.strided ||
          (indices.target !== undefined && indices.target !== 34963) || indices.count % 3 !== 0) {
        fail(`${where}.indices`, 'expected tightly packed unsigned SCALAR indices (three per triangle)');
      }
      totalVertices += position.count;
      totalFaces += indices.count / 3;
      if (totalVertices > maxVertices || totalFaces > maxFaces) fail('meshes', 'decoded geometry exceeds the vertex or triangle budget');
      const targets = primitive.targets === undefined ? [] : list(primitive.targets, `${where}.targets`, 1);
      if (targets.length > maxMorphs) fail(`${where}.targets`, `maximum ${maxMorphs} morph targets`);
      morphDeltas += targets.length * position.count;
      if (morphDeltas > maxMorphDeltas) fail(`${where}.targets`, 'decoded morph delta budget exceeded');
      const morphs = targets.map((value, n) => {
        const role = `targets[${n}]`;
        const target = record(value, `${where}.${role}`, 'POSITION NORMAL');
        if (target.POSITION === undefined && target.NORMAL === undefined) fail(`${where}.${role}`, 'expected POSITION or NORMAL deltas');
        if (target.NORMAL !== undefined && !normal) fail(`${where}.${role}.NORMAL`, 'requires a base NORMAL attribute');
        function deltas(key: 'POSITION' | 'NORMAL') {
          if (target[key] === undefined) return undefined;
          const path = `${where}.${role}.${key}`;
          const acc = get(target[key], `${role}.${key}`);
          if (acc.type !== 'VEC3' || acc.component !== 5126 || acc.count !== position.count) {
            fail(path, 'expected FLOAT VEC3 deltas matching POSITION count');
          }
          vertexAccessor(acc, path);
          return Array.from({ length: acc.count }, (_, row) => components(acc, row, 3, path) as Vec3);
        }
        return { positions: deltas('POSITION'), normals: deltas('NORMAL') };
      });
      const influences = sets.length ? Array.from({ length: position.count }, (_, row) => {
        const rowJoints: number[] = [], rowWeights: number[] = [];
        for (const [i, {joints, weights}] of sets.entries()) {
          rowJoints.push(...components(joints, row, 4, `${where}.attributes.JOINTS_${i}`));
          rowWeights.push(...components(weights, row, 4, `${where}.attributes.WEIGHTS_${i}`));
        }
        const sum = rowWeights.reduce((a, b) => a + b, 0);
        if (rowWeights.some(w => w < 0) || !(sum > 0)) fail(`${where}.attributes.WEIGHTS[${row}]`, 'expected nonnegative weights with positive sum');
        return { joints: rowJoints, weights: rowWeights.map(w => w / sum) };
      }) : undefined;
      const coordinates = (acc: Accessor | undefined, key: string) => acc &&
        Array.from({ length: position.count }, (_, n) => components(acc, n, 2, `${where}.attributes.${key}`) as Vec2);
      const channel0 = coordinates(uv0, 'TEXCOORD_0'), channel1 = coordinates(uv1, 'TEXCOORD_1');
      return {
        positions: Array.from({ length: position.count }, (_, n) => components(position, n, 3, `${where}.attributes.POSITION`) as Vec3),
        uvs: baseUv === 1 ? channel1 : channel0,
        uv2s: baseUv === 1 ? channel0 : channel1,
        colors: color && Array.from({ length: position.count }, (_, n) => {
          const rgba = components(color, n, color.type === 'VEC3' ? 3 : 4, `${where}.attributes.COLOR_0`);
          if (rgba.some(c => c < 0 || c > 1)) fail(`${where}.attributes.COLOR_0[${n}]`, 'expected linear color in [0,1]');
          if (rgba.length === 3) rgba.push(1);
          return rgba as Rgba;
        }),
        normals: normal && Array.from({ length: position.count }, (_, n) => {
          const tuple = components(normal, n, 3, `${where}.attributes.NORMAL`) as Vec3;
          if (Math.abs(Math.hypot(...tuple) - 1) > 1e-4) fail(`${where}.attributes.NORMAL[${n}]`, 'expected unit-length normal');
          return tuple;
        }),
        influences, morphs, material,
        indices: Array.from({ length: indices.count }, (_, n) => {
          const value = componentAt(indices, n);
          if (value >= position.count || value === 2 ** (8 * indices.size) - 1) {
            fail(`${where}.indices[${n}]`, `index ${value} out of range or reserved for primitive restart`);
          }
          return value;
        }),
        at: where,
      };
    });
    const morphCount = primitives[0].morphs.length;
    if (primitives.some(primitive => primitive.morphs.length !== morphCount)) fail(at, 'all primitives must have the same morph target count');
    const weights = mesh.weights === undefined ? Array<number>(morphCount).fill(0) : vector(mesh.weights, morphCount, `${at}.weights`);
    return { primitives, weights };
  });
}

function nodeTransform(node: RecordValue, at: string): Matrix {
  if (node.matrix !== undefined) {
    if (node.translation !== undefined || node.rotation !== undefined || node.scale !== undefined) {
      fail(at, 'matrix and TRS cannot be used together');
    }
    const matrix = vector(node.matrix, 16, `${at}.matrix`);
    if (matrix[3] !== 0 || matrix[7] !== 0 || matrix[11] !== 0 || matrix[15] !== 1) {
      fail(`${at}.matrix`, 'expected an affine column-major matrix');
    }
    return matrix;
  }
  if (node.translation === undefined && node.rotation === undefined && node.scale === undefined) return identity;
  const t = node.translation === undefined ? [0, 0, 0] : vector(node.translation, 3, `${at}.translation`);
  const s = node.scale === undefined ? [1, 1, 1] : vector(node.scale, 3, `${at}.scale`);
  const r = node.rotation === undefined ? [0, 0, 0, 1] : vector(node.rotation, 4, `${at}.rotation`);
  const length = Math.hypot(...r);
  if (Math.abs(length - 1) > 1e-5) fail(`${at}.rotation`, 'expected a unit quaternion');
  const [x, y, z, w] = r.map(value => value / length);
  return [
    (1 - 2 * (y*y + z*z))*s[0], 2*(x*y + z*w)*s[0], 2*(x*z - y*w)*s[0], 0,
    2*(x*y - z*w)*s[1], (1 - 2 * (x*x + z*z))*s[1], 2*(y*z + x*w)*s[1], 0,
    2*(x*z + y*w)*s[2], 2*(y*z - x*w)*s[2], (1 - 2 * (x*x + y*y))*s[2], 0,
    t[0], t[1], t[2], 1,
  ];
}

function compose(parent: Matrix, local: Matrix, at: string): Matrix {
  if (parent === identity) return local;
  if (local === identity) return parent;
  const world = new Array<number>(16);
  for (let c = 0; c < 16; c += 4) {
    for (let r = 0; r < 3; ++r) {
      world[c + r] = parent[r]*local[c] + parent[r + 4]*local[c + 1] + parent[r + 8]*local[c + 2] + parent[r + 12]*local[c + 3];
    }
    world[c + 3] = local[c + 3];
  }
  if (!world.every(Number.isFinite)) fail(at, 'world transform overflows');
  return world;
}

function orientationSign(matrix: Matrix, at: string): number {
  // Scale columns before taking the determinant so handedness is not lost
  // just because the original determinant would overflow or underflow.
  const column = (i: number) => {
    const scale = Math.max(Math.abs(matrix[i]), Math.abs(matrix[i + 1]), Math.abs(matrix[i + 2]));
    if (scale === 0) fail(at, 'singular transform');
    return [matrix[i] / scale, matrix[i + 1] / scale, matrix[i + 2] / scale];
  };
  const [a, d, g] = column(0);
  const [b, e, h] = column(4);
  const [c, f, i] = column(8);
  const sign = Math.sign(a*(e*i - f*h) - b*(d*i - f*g) + c*(d*h - e*g));
  if (sign === 0) fail(at, 'singular transform');
  return sign;
}

function instancesFor(doc: RecordValue, meshes: SourceMesh[], skinCount: number): SceneGraph {
  const values = list(doc.nodes, 'nodes', 1);
  const parents = new Int32Array(values.length).fill(-1);
  const nodes = values.map((value, n): SourceNode => {
    const at = `nodes[${n}]`;
    const node = record(value, at, 'name mesh children matrix translation rotation scale skin weights');
    const mesh = node.mesh === undefined ? undefined : index(node.mesh, meshes.length, `${at}.mesh`);
    const skin = node.skin === undefined ? undefined : index(node.skin, skinCount, `${at}.skin`);
    if (mesh === undefined && (skin !== undefined || node.weights !== undefined)) fail(at, 'skin and weights require a mesh');
    const weights = mesh === undefined ? undefined : node.weights === undefined ?
      meshes[mesh].weights : vector(node.weights, meshes[mesh].weights.length, `${at}.weights`);
    const local = nodeTransform(node, at);
    if (!local.every(Number.isFinite)) fail(at, 'local transform overflows');
    orientationSign(local, at);
    const children = node.children === undefined ? [] : list(node.children, `${at}.children`, 1).map((value, i) => {
      const child = index(value, values.length, `${at}.children[${i}]`);
      if (parents[child] !== -1) fail(`${at}.children[${i}]`, `node ${child} is repeated or has multiple parents`);
      parents[child] = n;
      return child;
    });
    return { mesh, skin, weights, local, data: node, children };
  });
  const roots = nodes.flatMap((_, n) => parents[n] === -1 ? [n] : []);
  let visited = 0;
  while (roots.length) {
    const n = roots.pop()!;
    ++visited;
    for (const child of nodes[n].children) roots.push(child);
  }
  if (visited !== nodes.length) fail('nodes', 'cycle in node hierarchy');
  const scenes = list(doc.scenes, 'scenes', 1);
  let rootCount = 0;
  const sceneRoots = scenes.map((value, s) => {
    const at = `scenes[${s}]`;
    const scene = record(value, at, 'name nodes');
    const seen = new Set<number>();
    return scene.nodes === undefined ? [] : list(scene.nodes, `${at}.nodes`).map((value, r) => {
      if (++rootCount > maxRecords) fail('scenes', 'too many scene root references');
      const root = index(value, nodes.length, `${at}.nodes[${r}]`);
      if (parents[root] !== -1 || seen.has(root)) fail(`${at}.nodes[${r}]`, 'expected a unique root node');
      seen.add(root);
      return root;
    });
  });
  if (doc.scene === undefined && scenes.length !== 1) fail('scene', 'multiple scenes require an explicit default scene');
  const selected = doc.scene === undefined ? 0 : index(doc.scene, scenes.length, 'scene');
  const pending = sceneRoots[selected].map(node => ({ node, parent: identity })).reverse();
  const instances: ImportInstance[] = [];
  const selectedNodes = new Set<number>();
  while (pending.length) {
    const { node, parent } = pending.pop()!;
    selectedNodes.add(node);
    const { mesh, skin, weights, local, children } = nodes[node];
    const world = compose(parent, local, `nodes[${node}]`);
    if (mesh !== undefined) instances.push({ node, mesh, skin, weights: weights!, world });
    for (let i = children.length - 1; i >= 0; --i) pending.push({ node: children[i], parent: world });
  }
  if (instances.length === 0) fail(`scenes[${selected}]`, 'no mesh instances in the selected scene');
  return { instances, nodes, parents, selectedNodes };
}

function rigRest(node: SourceNode, at: string): Rest | undefined {
  if (node.local === identity) return undefined;
  const m = node.local;
  if (node.data.matrix === undefined) {
    const r = (node.data.rotation ?? [0, 0, 0, 1]) as Quat;
    const norm = Math.hypot(...r);
    return { translation: [m[12], m[13], m[14]], rotation: r.map(c => c / norm) as Quat,
      scale: (node.data.scale ?? [1, 1, 1]) as Vec3 };
  }
  const scale: Vec3 = [
    Math.hypot(m[0], m[1], m[2]) * orientationSign(m, at),
    Math.hypot(m[4], m[5], m[6]),
    Math.hypot(m[8], m[9], m[10]),
  ];
  if (!scale.every(Number.isFinite)) fail(at, 'joint matrix scale overflows');
  const a = m[0] / scale[0], d = m[1] / scale[0], g = m[2] / scale[0];
  const b = m[4] / scale[1], e = m[5] / scale[1], h = m[6] / scale[1];
  const c = m[8] / scale[2], f = m[9] / scale[2], i = m[10] / scale[2];
  if (Math.max(Math.abs(a*b + d*e + g*h), Math.abs(a*c + d*f + g*i), Math.abs(b*c + e*f + h*i)) > 1e-7) {
    fail(at, 'sheared joint matrix cannot be represented as rig TRS');
  }
  const trace = a + e + i;
  let r: Quat;
  if (trace > 0) {
    const s = Math.sqrt(trace + 1) * 2;
    r = [(h-f)/s, (c-g)/s, (d-b)/s, s/4];
  } else if (a > e && a > i) {
    const s = Math.sqrt(1 + a - e - i) * 2;
    r = [s/4, (b+d)/s, (c+g)/s, (h-f)/s];
  } else if (e > i) {
    const s = Math.sqrt(1 + e - a - i) * 2;
    r = [(b+d)/s, s/4, (f+h)/s, (c-g)/s];
  } else {
    const s = Math.sqrt(1 + i - a - e) * 2;
    r = [(c+g)/s, (f+h)/s, s/4, (d-b)/s];
  }
  const norm = Math.hypot(...r);
  if (!Number.isFinite(norm) || norm === 0) fail(at, 'cannot recover joint matrix rotation');
  return { translation: [m[12], m[13], m[14]], rotation: r.map(c => c / norm) as Quat, scale };
}

function readRigs(skins: unknown[], graph: SceneGraph, accessors: Accessor[]): RigImport[] {
  const selected = new Set(graph.instances.map(instance => instance.skin));
  let totalJoints = 0;
  return skins.map((value, s) => {
    const at = `skins[${s}]`;
    const skin = record(value, at, 'name joints inverseBindMatrices skeleton');
    const slots = list(skin.joints, `${at}.joints`, 1).map((j, i) => index(j, graph.nodes.length, `${at}.joints[${i}]`));
    if (new Set(slots).size !== slots.length) fail(`${at}.joints`, 'duplicate joint node');
    const root = skin.skeleton === undefined ? undefined : index(skin.skeleton, graph.nodes.length, `${at}.skeleton`);
    const closure = new Set<number>();
    for (const slot of slots) {
      if (selected.has(s) && !graph.selectedNodes.has(slot)) fail(`${at}.joints`, `joint node ${slot} is outside the selected scene`);
      let node = slot;
      while (node >= 0 && !closure.has(node)) {
        if (++totalJoints > maxRecords) fail('skins', `more than ${maxRecords} total rig joints including ancestors`);
        closure.add(node);
        node = graph.parents[node];
      }
    }
    if (root !== undefined) {
      const belowRoot = new Set([root]);
      const pending = [root];
      while (pending.length) for (const child of graph.nodes[pending.pop()!].children) {
        if (closure.has(child)) { belowRoot.add(child); pending.push(child); }
      }
      if (!slots.every(node => belowRoot.has(node))) fail(`${at}.skeleton`, 'must be a common ancestor of the skin joints');
    }
    const matrixAt = `${at}.inverseBindMatrices`;
    const acc = skin.inverseBindMatrices === undefined ? undefined : accessors[index(skin.inverseBindMatrices, accessors.length, matrixAt)];
    if (acc && (acc.type !== 'MAT4' || acc.component !== 5126 || acc.count < slots.length || acc.strided || acc.target !== undefined)) {
      fail(matrixAt, 'expected tightly packed FLOAT MAT4 inverse binds in skin joint order');
    }
    const inverseBind: Record<string, Matrix> = Object.fromEntries([...closure].map(n => [jointId(n), identity]));
    if (acc) slots.forEach((n, slot) => {
      const m = components(acc, slot, 16, matrixAt);
      if (m[3] !== 0 || m[7] !== 0 || m[11] !== 0 || m[15] !== 1) fail(matrixAt, `joint slot ${slot} is not affine`);
      orientationSign(m, `${matrixAt}[${slot}]`);
      // Same column-vector transform, in the native row-major storage order.
      inverseBind[jointId(n)] = [m[0], m[4], m[8], m[12], m[1], m[5], m[9], m[13], m[2], m[6], m[10], m[14], 0, 0, 0, 1];
    });
    const joints = [...closure].sort((a, b) => a - b).map(n => ({
      id: jointId(n), parent: graph.parents[n] < 0 ? null : jointId(graph.parents[n]),
      rest: rigRest(graph.nodes[n], `nodes[${n}] rig rest`),
    }));
    return { asset: { format: 'domiro.rig/1', id: `skin-${s}`, joints }, nodes: closure, slots: slots.map(jointId), inverseBind };
  });
}

function readAnimations(doc: RecordValue, graph: SceneGraph, rigs: RigImport[], accessors: Accessor[]) {
  const rigNodes = new Set<number>();
  const staticAncestors = new Set<number>();
  const morphNodes = new Map<number, number>();
  for (const { node, skin, weights } of graph.instances) {
    if (weights.length !== 0) morphNodes.set(node, weights.length);
    if (skin !== undefined) for (const joint of rigs[skin].nodes) rigNodes.add(joint);
    else for (let n = node; n >= 0 && !staticAncestors.has(n); n = graph.parents[n]) staticAncestors.add(n);
  }
  let totalKeys = 0;
  return (doc.animations === undefined ? [] : list(doc.animations, 'animations')).map((value, a) => {
    const at = `animations[${a}]`;
    const anim = record(value, at, 'name channels samplers');
    const samplers = list(anim.samplers, `${at}.samplers`, 1).map((value, n) => {
      const where = `${at}.samplers[${n}]`;
      const sampler = record(value, where, 'input output interpolation');
      const mode = sampler.interpolation === undefined ? 'LINEAR' : sampler.interpolation;
      if (mode !== 'LINEAR' && mode !== 'STEP' && mode !== 'CUBICSPLINE') {
        fail(`${where}.interpolation`, 'expected LINEAR, STEP or CUBICSPLINE');
      }
      const get = (value: unknown, name: string) => {
        const acc = accessors[index(value, accessors.length, `${where}.${name}`)];
        if (acc.component !== 5126 || acc.strided || acc.target !== undefined) fail(`${where}.${name}`, 'expected tightly packed FLOAT animation accessor');
        return acc;
      };
      const input = get(sampler.input, 'input');
      if (input.type !== 'SCALAR') fail(`${where}.input`, 'expected SCALAR times');
      return { input, output: get(sampler.output, 'output'), mode } as const;
    });
    const tracks = new Map<number, JointTrack>();
    const morphs = new Map<number, Record<string, Key<number>[]>>();
    const seen = new Set<string>();
    let duration = 0;
    list(anim.channels, `${at}.channels`, 1).forEach((value, c) => {
      const where = `${at}.channels[${c}]`;
      const channel = record(value, where, 'sampler target');
      const target = record(channel.target, `${where}.target`, 'node path');
      const node = index(target.node, graph.nodes.length, `${where}.target.node`);
      const path = target.path;
      if (path !== 'translation' && path !== 'rotation' && path !== 'scale' && path !== 'weights') fail(`${where}.target.path`, 'unsupported target path');
      const key = `${node}/${path}`;
      if (seen.has(key)) fail(where, `duplicate channel ${key}`);
      seen.add(key);
      const { input, output, mode } = samplers[index(channel.sampler, samplers.length, `${where}.sampler`)];
      if (path === 'weights' && mode !== 'LINEAR') fail(where, 'morph weights only support LINEAR interpolation');
      const cubic = mode === 'CUBICSPLINE';
      if (cubic && input.count < 2) fail(where, 'CUBICSPLINE requires at least two keys');
      const width = path === 'weights' ? morphNodes.get(node) ?? 0 : 1;
      if (width === 0) fail(where, 'morph animation target is not an imported morph mesh');
      if (path !== 'weights' && (!rigNodes.has(node) || staticAncestors.has(node) || graph.nodes[node].data.matrix !== undefined)) {
        fail(where, 'TRS channels require a rig node with no affected static mesh and no authored matrix');
      }
      const outType = path === 'rotation' ? 'VEC4' : path === 'weights' ? 'SCALAR' : 'VEC3';
      const count = input.count * width * (cubic ? 3 : 1);
      if (output.type !== outType || output.count !== count) fail(where, `expected ${count} ${outType} output elements`);
      totalKeys += output.count;
      if (totalKeys > maxTrackKeys) fail('animations', `more than ${maxTrackKeys} decoded channel keys`);
      let last = -1;
      const times = Array.from({ length: input.count }, (_, row) => {
        const t = componentAt(input, row);
        if (!Number.isFinite(t) || t < 0 || t <= last) fail(where, 'key times must be finite, nonnegative and strictly increasing');
        return last = t;
      });
      duration = Math.max(duration, last);
      if (path === 'weights') {
        const channels = Object.fromEntries(Array.from({ length: width }, (_, j) => [morphId(j), times.map((time, row) => ({
          time, value: components(output, row * width + j, 1, where)[0],
        }))]));
        morphs.set(node, channels);
      } else {
        const track = tracks.get(node) ?? { joint: jointId(node) };
        tracks.set(node, track);
        if (mode !== 'LINEAR') (track.interpolation ??= {})[path] = mode;
        const read = <T extends Vec3 | Quat>(size: number, rotation = false): JointKey<T>[] =>
          times.map((time, row) => {
            const value = components(output, cubic ? row*3 + 1 : row, size, where) as T;
            if (rotation) {
              const norm = Math.hypot(...value);
              if (Math.abs(norm - 1) > 1e-5) fail(where, 'rotation keys must be unit quaternions');
              // Keep original cubic quaternion components and signs for the polynomial.
              if (!cubic) return { time, value: value.map(c => c / norm) as T };
            }
            if (!cubic) return { time, value };
            return { time, value,
              inTangent: components(output, row*3, size, where) as T,
              outTangent: components(output, row*3 + 2, size, where) as T };
          });
        if (path === 'rotation') track.rotation = read<Quat>(4, true);
        else track[path] = read<Vec3>(3);
      }
    });
    return { duration, tracks, morphs };
  });
}

function bake(primitive: Primitive, world: Matrix, flipped: boolean, at: string, rig?: RigImport, material?: string): Mesh {
  let cofactors: Vec3[] | undefined;
  if (primitive.normals) {
    // Normals use A^-T. Cofactor columns give det(A)*A^-T; remove the sign
    // when winding is reversed. A common scale cancels after normalization.
    const s = Math.max(...[0, 1, 2, 4, 5, 6, 8, 9, 10].map(j => Math.abs(world[j])));
    const [a, d, g, b, e, h, c, f, k] = [0, 1, 2, 4, 5, 6, 8, 9, 10].map(j => world[j] / s);
    cofactors = [[e*k - h*f, h*c - b*k, b*f - e*c],
      [f*g - k*d, k*a - c*g, c*d - f*a], [d*h - g*e, g*b - a*h, a*e - d*b]];
  }
  function transformNormal([nx, ny, nz]: Vec3): Vec3 {
    const [x, y, z] = cofactors!;
    return x.map((c, j) => c*nx + y[j]*ny + z[j]*nz) as Vec3;
  }
  const hasNormalTargets = primitive.morphs.some(target => target.normals);
  const normalScales = hasNormalTargets ? new Float64Array(primitive.positions.length) : undefined;
  const cornerNormals = primitive.normals?.map((source, i) => {
    const normal = transformNormal(source);
    const length = Math.hypot(...normal);
    if (!Number.isFinite(length) || length === 0) fail(at, `could not transform normal at vertex ${i}`);
    if (normalScales) normalScales[i] = (flipped ? -1 : 1) / length;
    return normal.map(c => c / (flipped ? -length : length)) as Vec3;
  });
  const vertices = primitive.positions.map(([x, y, z], i): Mesh['vertices'][number] => {
    const position: Vec3 = [
      world[0]*x + world[4]*y + world[8]*z + world[12],
      world[1]*x + world[5]*y + world[9]*z + world[13],
      world[2]*x + world[6]*y + world[10]*z + world[14],
    ];
    if (!position.every(Number.isFinite)) fail(at, `non-finite transformed position at vertex ${i}`);
    const vertex: Mesh['vertices'][number] = { id: `v-${i}`, position };
    if (primitive.colors) vertex.color = primitive.colors[i];
    const row = primitive.influences?.[i];
    if (row && rig) {
      const weights: Record<string, number> = {};
      for (let j = 0; j < row.joints.length; ++j) {
        const id = rig.slots[row.joints[j]];
        if (id === undefined) fail(at, `vertex ${i} joint slot ${row.joints[j]} is out of range`);
        if (row.weights[j] > 0) {
          if (weights[id] !== undefined) fail(at, `vertex ${i} repeats a nonzero joint influence`);
          weights[id] = row.weights[j];
        }
      }
      vertex.weights = weights;
    }
    if (primitive.morphs.length > 0) {
      vertex.morphs = Object.fromEntries(primitive.morphs.map(({ positions, normals }, n) => {
        // Use the same inverse transpose and base length for all targets.
        // Deltas are NOT unit vectors; only normalize after blending.
        if (normals) {
          const d = transformNormal(normals[i]).map(c => c * normalScales![i]) as Vec3;
          if (!d.every(Number.isFinite)) fail(at, `non-finite normal delta at vertex ${i}`);
          if (d.some(c => c !== 0)) (vertex.morphNormals ??= {})[morphId(n)] = d;
        }
        const [dx, dy, dz] = positions ? positions[i] : [0, 0, 0];
        const delta: Vec3 = [
          world[0]*dx + world[4]*dy + world[8]*dz,
          world[1]*dx + world[5]*dy + world[9]*dz,
          world[2]*dx + world[6]*dy + world[10]*dz,
        ];
        if (!delta.every(Number.isFinite)) fail(at, `non-finite morph delta at vertex ${i}`);
        return [morphId(n), delta];
      }));
    }
    return vertex;
  });
  const faces: Mesh['faces'] = [];
  for (let start = 0; start < primitive.indices.length; start += 3) {
    const face = start / 3;
    const a = primitive.indices[start], b = primitive.indices[start + 1], c = primitive.indices[start + 2];
    if (a === b || a === c || b === c) fail(at, `triangle ${face} repeats a vertex index`);
    const order = flipped ? [a, c, b] : [a, b, c];
    // Reuse the editable mesh's geometric acceptance rules before publication.
    triangulate(order.map(i => vertices[i].position), reason => fail(at, `triangle ${face}: ${reason}`));
    const corners = order.map(i => {
      const corner: Mesh['faces'][number]['corners'][number] = { vertex: vertices[i].id, uv: primitive.uvs?.[i] ?? [0, 0] };
      if (primitive.uv2s) corner.uv2 = primitive.uv2s[i];
      if (cornerNormals) corner.normal = cornerNormals[i];
      return corner;
    });
    faces.push({ id: `f-${face}`, ...(material ? { material } : {}), corners });
  }
  return { format: 'domiro.mesh/1', vertices, faces };
}

type BindingRefs = { instance: string; rig: string; skins: { mesh: string; skin: string }[] };
type AuthoredBinding = BindingRefs & { clips: Record<string, string>; restClip: 'rest' };
type ImportBinding = BindingRefs & { clips: string[] };
type ImportResult = {
  projectRoot: string; projectId: string; source: string; deformation?: ImportBinding[]; warnings?: string[];
};

/** Import supported glTF 2.0 geometry and deformation into an editable project. */
export function importGltf(inputFile: string, outputDir: string): ImportResult {
  const input = resolve(inputFile);
  const projectRoot = resolve(outputDir);
  const source = join(projectRoot, 'domiro.project.json');
  const slug = basename(input, extname(input)).toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-+|-+$/g, '');
  const projectId = `domiro.${slug || 'gltf'}`;
  const entryScene = 'scenes/imported.scene.json';
  let staging: string | undefined;
  try {
    const requireFresh = () => {
      if (fs.lstatSync(projectRoot, { throwIfNoEntry: false })) fail(projectRoot, 'expected a new output directory');
    };
    requireFresh();
    const { json, binary } = readContainer(input);
    const doc = record(json, 'glTF', 'asset scene scenes nodes meshes buffers bufferViews accessors animations skins materials textures images samplers cameras extensionsUsed extensionsRequired');
    const asset = record(doc.asset, 'asset', 'version minVersion generator copyright');
    if (asset.version !== '2.0' || (asset.minVersion !== undefined && asset.minVersion !== '2.0')) {
      fail('asset.version', 'only glTF 2.0 is supported');
    }
    if (doc.cameras !== undefined && list(doc.cameras, 'cameras').length !== 0) fail('cameras', 'unsupported by the glTF importer');
    function extensions(field: 'extensionsUsed' | 'extensionsRequired') {
      const entries = doc[field] === undefined ? [] : list(doc[field], field);
      const names = new Set<unknown>();
      for (const name of entries) {
        if (name !== unlitExtension) fail(field, `unsupported extension ${JSON.stringify(name)}`);
        if (names.has(name)) fail(field, `duplicate extension ${JSON.stringify(name)}`);
        names.add(name);
      }
      return names;
    }
    const usedExtensions = extensions('extensionsUsed');
    for (const name of extensions('extensionsRequired')) {
      if (!usedExtensions.has(name)) fail('extensionsRequired', `${name} must also appear in extensionsUsed`);
    }
    const inputRoot = fs.realpathSync.native(dirname(input));
    const buffers = readBuffers(doc, inputRoot, binary);
    const views = readViews(doc, buffers);
    const accessors = readAccessors(doc, views);
    const warnings: string[] = [];
    const { materials, images } = readMaterials(doc, inputRoot, views, usedExtensions, warnings);
    const meshes = readMeshes(doc, accessors, materials, warnings);
    const skins = doc.skins === undefined ? [] : list(doc.skins, 'skins');
    const graph = instancesFor(doc, meshes, skins.length);
    const rigs = readRigs(skins, graph, accessors);
    const animations = readAnimations(doc, graph, rigs, accessors);
    const outputs = new Map<string, object>();
    const emit = (path: string, data: object) => {
      if (outputs.size >= maxRecords) fail('output', `more than ${maxRecords} project files`);
      outputs.set(path, data);
    };
    // Split only materials actually shared by colored and uncolored surfaces.
    const plain = new Set<number>();
    for (const mesh of meshes) for (const primitive of mesh.primitives) {
      if (!primitive.colors && primitive.material !== undefined) plain.add(primitive.material);
    }
    for (const { path, asset } of materials) emit(path, asset);
    for (const { path, tga } of images) emit(path, tga);
    const models = new Map<string, string>();
    const colorVariants = new Map<number | undefined, SourceMaterial>();
    function materialFor(primitive: Primitive): SourceMaterial | undefined {
      const base = primitive.material === undefined ? undefined : materials[primitive.material];
      if (!primitive.colors) return base;
      if (base && primitive.material !== undefined && !plain.has(primitive.material)) {
        base.asset.vertexColorAsAlbedo = true;
        return base;
      }
      const previous = colorVariants.get(primitive.material);
      if (previous) return previous;
      const path = `materials/material-${primitive.material ?? 'default'}-color.material.json`;
      const original: MaterialAsset = base?.asset ?? {
        format: 'domiro.material/1', baseColorFactor: [1, 1, 1, 1], alphaMode: 'opaque',
      };
      const asset = { ...original, vertexColorAsAlbedo: true };
      const variant = { path, asset, doubleSided: base?.doubleSided ?? false };
      colorVariants.set(primitive.material, variant);
      emit(path, asset);
      return variant;
    }
    const deformation: AuthoredBinding[] = [];
    let hasCoreMaterial = false, hasSingleSided = false;
    const morphRig: RigImport = {
      asset: { format: 'domiro.rig/1', id: 'morph-only', joints: [{ id: 'joint-identity', parent: null }] },
      nodes: new Set(), slots: [], inverseBind: { 'joint-identity': identity },
    };
    let vertices = 0, faces = 0, deltas = 0, matrices = 0, keys = 0, clipComparisons = 0;
    const instances = graph.instances.map(({ node, mesh, skin, weights, world }) => {
      const rig = skin !== undefined ? rigs[skin] : weights.length > 0 ? morphRig : undefined;
      const sourceMesh = meshes[mesh];
      const key = rig ? `node-${node}` : JSON.stringify([mesh, world]);
      let model = models.get(key);
      if (model === undefined) {
        model = `models/node-${node}.model.json`;
        // glTF skinned vertices and deltas are in bind coordinates. The rig
        // includes ancestor globals; applying the mesh node world would double-transform.
        const geometryWorld = skin === undefined ? world : identity;
        const flipped = orientationSign(geometryWorld, `nodes[${node}] world transform`) < 0;
        const binding: AuthoredBinding | undefined = rig ? {
          instance: `node-${node}`, rig: `rigs/${rig.asset.id}.rig.json`, skins: [], clips: {}, restClip: 'rest',
        } : undefined;
        if (rig && binding && !outputs.has(binding.rig)) emit(binding.rig, rig.asset);
        const paths = sourceMesh.primitives.map((primitive, p) => {
          const at = `nodes[${node}] / ${primitive.at}`;
          if (Boolean(primitive.influences) !== (skin !== undefined)) {
            fail(at, 'a skinned node requires JOINTS_0/WEIGHTS_0 on every primitive, and joint attributes require a skin');
          }
          vertices += primitive.positions.length;
          faces += primitive.indices.length / 3;
          deltas += primitive.positions.length * primitive.morphs.length;
          if (vertices > maxVertices || faces > maxFaces || deltas > maxMorphDeltas) fail('output', 'expanded geometry exceeds the vertex, triangle or morph delta budget');
          const path = `meshes/node-${node}-primitive-${p}.mesh.json`;
          const sourceMaterial = materialFor(primitive);
          if (!sourceMaterial?.doubleSided) hasSingleSided = true;
          if (!sourceMaterial?.asset.fragment) hasCoreMaterial = true;
          emit(path, bake(primitive, geometryWorld, flipped, at, rig, sourceMaterial?.path));
          if (binding && rig) {
            matrices += rig.asset.joints.length;
            if (matrices > maxMorphDeltas) fail('output', 'inverse bind matrix budget exceeded');
            const skinPath = `skins/node-${node}-primitive-${p}.skin.json`;
            const asset: SkinAsset = { format: 'domiro.skin/1', rig: rig.asset.id, mesh: path, modelFromRig: identity, inverseBind: rig.inverseBind };
            emit(skinPath, asset);
            binding.skins.push({ mesh: path, skin: skinPath });
          }
          return path;
        });
        if (binding && rig) {
          const defaults: Record<string, Key<number>[]> = Object.fromEntries(weights.flatMap((value, n) =>
            value === 0 ? [] : [[morphId(n), [{ time: 0, value }]]]));
          const clip = (name: string, duration: number, tracks: JointTrack[], channels: Record<string, Key<number>[]>) => {
            const path = `clips/node-${node}-${name}.clip.json`;
            keys += Object.values(channels).reduce((sum, channel) => sum + channel.length, 0);
            let format: ClipAsset['format'] = 'domiro.clip/1';
            for (const track of tracks) {
              if (track.interpolation) format = 'domiro.clip/2';
              for (const channel of ['translation', 'rotation', 'scale'] as const) {
                keys += (track[channel]?.length ?? 0) * (track.interpolation?.[channel] === 'CUBICSPLINE' ? 3 : 1);
              }
            }
            if (keys > maxTrackKeys) fail('output', 'expanded animation key budget exceeded');
            const asset: ClipAsset = { format, rig: rig.asset.id, duration, tracks };
            if (Object.keys(channels).length) asset.morphWeights = channels;
            emit(path, asset);
            binding.clips[name] = path;
          };
          clip(binding.restClip, 0, [], defaults);
          animations.forEach((animation, a) => {
            clipComparisons += animation.tracks.size + 1;
            if (clipComparisons > maxTrackKeys) fail('output', 'animation binding budget exceeded');
            const tracks: JointTrack[] = [];
            for (const [n, track] of animation.tracks) if (rig.nodes.has(n)) tracks.push(track);
            const channels = animation.morphs.get(node);
            if (tracks.length || channels) clip(`animation-${a}`, animation.duration, tracks, { ...defaults, ...channels });
          });
          deformation.push(binding);
        }
        emit(model, { format: 'domiro.model/1', meshes: paths });
        models.set(key, model);
      }
      return { id: `node-${node}`, model };
    });
    emit(entryScene, { format: 'domiro.scene/1', instances });
    emit('domiro.project.json', {
      format: 'domiro.project/1',
      application: { id: projectId, entryScene },
      ...(deformation.length ? { deformation } : {}),
    });

    // All input and derived geometry are validated before creating any output.
    staging = fs.mkdtempSync(join(dirname(projectRoot), '.domiro-import-'));
    for (const dir of new Set([...outputs.keys()].map(path => dirname(path)).filter(dir => dir !== '.'))) {
      fs.mkdirSync(join(staging, dir));
    }
    for (const [path, value] of outputs) {
      // Generated meshes repeat the same nesting for every corner; preserve
      // all numbers and editable fields without duplicating indentation.
      const indent = path.endsWith('.mesh.json') ? 0 : 2;
      fs.writeFileSync(join(staging, path), Buffer.isBuffer(value) ? value : `${JSON.stringify(value, null, indent)}\n`, { flag: 'wx' });
    }
    requireFresh();
    if (hasCoreMaterial) warnings.push('Core glTF materials use Domiro base-color lighting, not glTF metallic-roughness shading (even with default PBR factors).');
    if (hasSingleSided) warnings.push('Domiro draws glTF single-sided materials without back-face culling.');
    fs.renameSync(staging, projectRoot);
    staging = undefined;
    return {
      projectRoot, projectId, source,
      ...(deformation.length ? {
        deformation: deformation.map(({ instance, rig, skins, clips }) => ({ instance, rig, skins, clips: Object.values(clips) })),
      } : {}),
      ...(warnings.length ? { warnings } : {}),
    };
  } catch (error) {
    throw Error(`${input}: ${error instanceof Error ? error.message : String(error)}`, { cause: error });
  } finally {
    if (staging !== undefined) fs.rmSync(staging, { recursive: true, force: true });
  }
}

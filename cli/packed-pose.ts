// SPDX-License-Identifier: MIT
const maxAsset = 64 * 1024 * 1024;
const chunkBytes = 48 * 1024; // Multiple of three, so only the last chunk has padding.
type Fields = Record<string, unknown>;

function fail(field: string, reason: string): never {
  throw Error(`packed pose ${field}: ${reason}`);
}
function object(value: unknown, field: string): Fields {
  if (!value || typeof value !== 'object' || Array.isArray(value)) fail(field, 'expected an object');
  return value as Fields;
}
function id(value: unknown, field: string): string {
  if (typeof value !== 'string' || !value || /[\x00-\x1f\x7f\ud800-\udfff]/u.test(value))
    fail(field, 'invalid ID');
  return value;
}
// Match the native JSON object's UTF-8 byte order, including astral code points.
function compareIds(a: string, b: string): number {
  for (let i = 0; i < a.length && i < b.length; ++i) {
    const x = a.codePointAt(i)!, y = b.codePointAt(i)!;
    if (x !== y) return x - y;
    if (x > 0xffff) ++i;
  }
  return a.length - b.length;
}
function numeric(value: unknown, field: string): number {
  if (typeof value !== 'number' || !Number.isFinite(value)) fail(field, 'expected a finite number');
  return value;
}
function delta(value: unknown, field: string, bounded = false): number[] {
  if (!Array.isArray(value) || value.length !== 3) fail(field, 'expected a three-component delta');
  for (const x of value) if (Math.abs(numeric(x, field)) > Number.MAX_SAFE_INTEGER && bounded)
    fail(field, 'outside the safe numeric range');
  return value;
}

class VertexData {
  private readonly chunk = Buffer.allocUnsafe(chunkBytes);
  private readonly segments: string[] = [];
  private offset = 0;
  byte(n: number) {
    if (this.offset === chunkBytes) {
      if ((this.segments.length + 1) * (chunkBytes / 3 * 4) >= maxAsset) fail('vertexData', 'outside size budget');
      this.segments.push(this.chunk.toString('base64'));
      this.offset = 0;
    }
    this.chunk[this.offset++] = n;
  }
  varuint(n: number) {
    while (n >= 128) { this.byte((n & 127) | 128); n >>>= 7; }
    this.byte(n);
  }
  real(n: number) {
    if (this.offset + 8 <= chunkBytes) {
      this.chunk.writeDoubleLE(n,this.offset);
      this.offset += 8;
    } else {
      this.float.writeDoubleLE(n);
      for (const b of this.float) this.byte(b);
    }
  }
  private readonly float = Buffer.allocUnsafe(8);
  finish() {
    this.segments.push(this.chunk.toString('base64',0,this.offset));
    return this.segments.join('');
  }
}

/** Strip geometry from canonical pose/1 or /2; bind compact deformation to one verified shared mesh. */
export function packPose(content: string, geometrySha256: string, meshIndex: number): string {
  if (!/^[a-f0-9]{64}$/.test(geometrySha256)) fail('geometrySha256', 'expected lowercase SHA-256');
  if (!Number.isInteger(meshIndex) || meshIndex < 0 || meshIndex > 0xffffffff) fail('meshIndex', 'expected uint32');
  const envelope = object(JSON.parse(content), 'envelope');
  if (envelope.format !== 'domiro.pose/1' && envelope.format !== 'domiro.pose/2') fail('format', 'expected pose/1 or pose/2');
  const mesh = object(envelope.mesh, 'mesh');
  const path = id(mesh.path,'mesh.path');
  const vertices = mesh.vertices;
  if (!Array.isArray(vertices) || vertices.length > 0xffffffff) fail('mesh.vertices', 'invalid vertex array');
  const joints = object(envelope.rig,'rig').joints;
  if (!Array.isArray(joints) || joints.length > 0x7fffffff) fail('rig.joints', 'invalid joint array');
  const jointIds = joints.map(joint => id(object(joint,'joint').id,'joint.id')).sort(compareIds);
  const jointSlots = new Map(jointIds.map((name,i) => [name,i]));
  if (jointSlots.size !== jointIds.length) fail('rig.joints', 'duplicate joint ID');
  const sources = new Map<string, number>();
  const morphs = new Map<string, number>();
  const data = new VertexData();
  function intern(table: Map<string,number>, name: string): number {
    const prior = table.get(name);
    if (prior !== undefined) return prior;
    const slot = table.size;
    table.set(name,slot);
    return slot;
  }
  for (const input of vertices) {
    const v = object(input,'vertex');
    data.varuint(intern(sources,id(v.sourceVertexId,'sourceVertexId')));
    const weights = Object.hasOwn(v,'weights') ? Object.entries(object(v.weights,'vertex.weights')) : [];
    data.varuint(weights.length);
    weights.sort(([a],[b])=>compareIds(a,b));
    let positive = false;
    for (const [joint,value] of weights) {
      const slot = jointSlots.get(joint);
      if (slot === undefined) fail('vertex.weights','unknown joint ID');
      const weight = numeric(value,'vertex weight');
      if (weight < 0) fail('vertex weight','expected a nonnegative number');
      positive ||= weight > 0;
      data.varuint(slot*2 + Number(weight === 1));
      if (weight !== 1) data.real(weight);
    }
    if (weights.length && !positive) fail('vertex.weights','zero total skin weight');
    const position = Object.hasOwn(v,'morphs') ? object(v.morphs,'vertex.morphs') : undefined;
    const normal = Object.hasOwn(v,'morphNormals') ? object(v.morphNormals,'vertex.morphNormals') : undefined;
    if (normal && envelope.format !== 'domiro.pose/2') fail('vertex.morphNormals','requires pose/2');
    if (normal) for (const name of Object.keys(normal)) {
      if (!position || !Object.hasOwn(position,name)) fail('vertex.morphNormals','missing matching position target');
      const base = delta(v.normal,'vertex.normal');
      if (!base.some(n=>n!==0)) fail('vertex.morphNormals','requires a nonzero base normal');
    }
    const targets = Object.keys(position ?? {}).sort(compareIds);
    data.varuint(targets.length);
    for (const name of targets) {
      data.varuint(intern(morphs,id(name,'morph ID')));
      const p = delta(position![name],'vertex morph delta');
      const n = normal && Object.hasOwn(normal,name) ? delta(normal[name],'vertex morph normal delta',true) : undefined;
      const hasPosition = p.some(x=>x!==0);
      // Bit 0 carries an explicit position delta, bit 1 carries a normal delta.
      // Zero position is implicit, not an absent morph target.
      data.byte(Number(hasPosition) + (n ? 2 : 0));
      if (hasPosition) for (const x of p) data.real(x);
      if (n) for (const x of n) data.real(x);
    }
  }
  const out = JSON.stringify({...envelope,format:'domiro.pose/3',mesh:{path,geometrySha256,meshIndex,
    sourceVertexIds:[...sources.keys()],morphIds:[...morphs.keys()],vertexData:data.finish()}}) + '\n';
  if (Buffer.byteLength(out) > maxAsset) fail('envelope','outside size budget');
  return out;
}

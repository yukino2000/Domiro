// SPDX-License-Identifier: MIT
import { createHash } from 'node:crypto';
import { meshDrawRows, meshVertexChannels, type SceneInspection, type AffineTransform } from './assets';
import { packPose } from './packed-pose';
import type { CompiledPoseAssets } from './pose-assets';

type Mesh = SceneInspection['meshes'][number];
type Bones = readonly [number[],number[]];
type Block = { mesh: Mesh; lanes: number; bones?: Map<number,Bones> };
const header = Buffer.from('DOMIRO_TRIANGLES 2\n');
const maxBytes = 384 * 1024 * 1024;
const zero = [0,0,0,0];
const white = [1,1,1,1];
const wide = (x:number) => x !== Math.fround(x);

// Columns with exact float32 values need no doubles. Never quantize a pose input
// or round local coordinates before evaluating the occurrence transform.
function writeMesh({mesh,lanes,bones}:Block, budget:number) {
  const v = mesh.vertices, rows = meshDrawRows(mesh);
  const normals = v.some(x => x.normal);
  const uv = v.some(x => x.uv.some(Boolean));
  const uv2 = v.some(x => x.uv2?.some(Boolean));
  const p64 = v.some(x => x.position.some(wide));
  const n64 = normals && v.some(x => x.normal?.some(wide));
  const t64 = uv && v.some(x => x.uv.some(wide));
  const flags = +normals | +uv<<1 | +uv2<<2 | +p64<<3 | +n64<<4 | +t64<<5 | +!!mesh.points<<6;
  let stride = (p64?24:12) + (normals?(n64?24:12):0) + (uv?(t64?16:8):0) + (uv2?8:0);
  for(let lane=0;lane<7;lane++) if(lanes & (1<<lane)) stride += lane<5 ? 16 : 8;
  const small = v.length<=65536;
  const size = 16 + v.length*stride + rows.length*(small?6:12);
  if(size>budget) throw Error('indexed geometry exceeds release budget');
  const out=Buffer.allocUnsafe(size);
  let offset=0;
  for(const x of [v.length,rows.length,flags,lanes]) offset=out.writeUInt32LE(x,offset);
  const floats=(values:readonly number[], count:number, double=false) => {
    for(let i=0;i<count;i++) offset=double ? out.writeDoubleLE(values[i]!,offset) : out.writeFloatLE(values[i]!,offset);
  };
  for(const vertex of v) {
    floats(vertex.position,3,p64);
    if(normals) floats(vertex.normal ?? zero,3,n64);
    if(uv) floats(vertex.uv,2,t64);
    if(uv2) floats(vertex.uv2 ?? zero,2);
  }
  for(const [lane,name] of meshVertexChannels.entries()) if(lanes & (1<<lane)) {
    for(const vertex of v) floats(vertex[name] ?? (lane ? zero : white),4);
  }
  for(let lane=0;lane<2;lane++) if(lanes & (32<<lane)) {
    for(let i=0;i<v.length;i++) for(const x of bones?.get(i)?.[lane] ?? zero) offset=out.writeUInt16LE(x,offset);
  }
  for(const row of rows) for(const x of row.indices) offset=small ? out.writeUInt16LE(x,offset) : out.writeUInt32LE(x,offset);
  if(offset!==size) throw Error('inconsistent indexed geometry layout');
  return out;
}

export class PackedGeometry {
  private readonly ids = new Map<string,number>();
  private readonly blocks: Block[] = [];
  private readonly draws: {index:number; transform:AffineTransform; animated:boolean}[] = [];
  private readonly poses = new Map<string,number>();
  private readonly bindings:Map<string,string>;
  private readonly palettes:Set<string>;
  private vertices=0;
  constructor(scene:SceneInspection, bindings:CompiledPoseAssets['bindings']) {
    this.bindings=new Map(bindings.map(row=>[JSON.stringify([row.instance,row.mesh]),row.resource]));
    const materials=new Set(scene.materials?.filter(m=>(m.shader?.vertexChannels ?? 0)&96).map(m=>m.path));
    this.palettes=new Set(materials.size ? scene.meshes.filter(m=>meshDrawRows(m).some(t=>t.material && materials.has(t.material))).map(m=>m.path) : []);
  }
  add(instance:SceneInspection['instances'][number],mesh:Mesh) {
    const pose=this.bindings.get(JSON.stringify([instance.id,mesh.path]));
    // Bone shader indices are palette-relative; two skins may number the same names differently.
    const key=JSON.stringify([mesh.path,this.palettes.has(mesh.path) ? pose : null]);
    let index=this.ids.get(key);
    if(index===undefined) {
      index=this.blocks.length;
      this.ids.set(key,index);
      this.blocks.push({mesh,lanes:0});
    }
    this.vertices+=mesh.vertices.length;
    if(this.vertices>3_000_000) throw Error('expanded geometry vertex budget exceeded');
    if(pose) this.poses.set(pose,index);
    this.draws.push({index,transform:instance.transform,animated:!!pose});
  }
  block(draw:number) { return this.blocks[this.draws[draw]!.index]!; }
  finish() {
    const tail=Buffer.allocUnsafe(104*this.draws.length);
    let offset=0;
    for(const draw of this.draws) {
      offset=tail.writeUInt32LE(draw.index,offset);
      offset=tail.writeUInt32LE(+draw.animated,offset);
      for(const x of draw.transform) offset=tail.writeDoubleLE(x,offset);
    }
    const counts=Buffer.allocUnsafe(8);
    counts.writeUInt32LE(this.blocks.length,0);
    counts.writeUInt32LE(this.draws.length,4);
    let remaining=maxBytes-header.length-8-tail.length;
    const chunks=[header,counts];
    for(const block of this.blocks) {
      const buffer=writeMesh(block,remaining);
      remaining-=buffer.length;
      chunks.push(buffer);
    }
    return Buffer.concat([...chunks,tail]);
  }
  packPoses(resources:CompiledPoseAssets['resources'],digest:string) {
    const names = new Map<string,string>();
    for(const resource of resources) {
      const index=this.poses.get(resource.path);
      if(index===undefined) throw Error('pose does not reference indexed geometry');
      resource.content=packPose(resource.content,digest,index);
      const path=`pose-${createHash('sha256').update(resource.content).digest('hex')}.json`;
      names.set(resource.path,path);
      resource.path=path;
    }
    return names;
  }
}

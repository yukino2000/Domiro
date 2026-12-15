// SPDX-License-Identifier: MIT
import type {SceneInspection, transformPosition} from './assets';
import type {Vec3} from './asset-triangulation';

export type BakedGIRole = 'static' | 'dynamic' | 'occluder';
export type DiffuseGrid = {min:Vec3; max:Vec3; dimensions:Vec3};
export type BakedGISettings = {resolution:number; probes?:DiffuseGrid};
export type DiffuseImage = {width:number; height:number; content:Uint8Array};
export type BakedDiffuse = {maps:Map<string,DiffuseImage>; grid?:DiffuseImage};

type Pair = [number,number];
type Triple<T> = [T,T,T];
const zero:Vec3 = [0,0,0];
const add = (a:Vec3,b:Vec3):Vec3 => [a[0]+b[0],a[1]+b[1],a[2]+b[2]];
const sub = (a:Vec3,b:Vec3):Vec3 => [a[0]-b[0],a[1]-b[1],a[2]-b[2]];
const scale = (a:Vec3,s:number):Vec3 => [a[0]*s,a[1]*s,a[2]*s];
const dot = (a:Vec3,b:Vec3) => a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
const cross = (a:Vec3,b:Vec3):Vec3 => [a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]];
const unit = (a:Vec3,fallback:Vec3=zero) => {
  const length=Math.hypot(...a);
  return length>0 && Number.isFinite(length) ? scale(a,1/length) : fallback;
};
const lerp3 = (row:Triple<Vec3>, a:number,b:number,c:number) => add(add(scale(row[0],a),scale(row[1],b)),scale(row[2],c));
const finiteVec = (input:unknown):input is Vec3 => Array.isArray(input) && input.length===3 &&
  input.every(v=>typeof v==='number' && Number.isFinite(Math.fround(v)) && Math.abs(v)<=10_000);

function closed(raw:unknown, keys:string[], where:string):Record<string,unknown> {
  if (!raw || typeof raw!=='object' || Array.isArray(raw) || Object.keys(raw).some(k=>!keys.includes(k)))
    throw Error(`${where}: expected an object with only ${keys.join(', ')}`);
  return raw as Record<string,unknown>;
}
export function readBakedGI(value:unknown, where:string):BakedGISettings {
  const {resolution=32,probes}=closed(value,['resolution','probes'],where);
  if (resolution!==16 && resolution!==32 && resolution!==64) throw Error(`${where}.resolution: expected 16, 32 or 64`);
  if (probes===undefined) return {resolution};
  const {min,max,dimensions}=closed(probes,['min','max','dimensions'],`${where}.probes`);
  if(!finiteVec(min)||!finiteVec(max)||!min.every((n,i)=>Math.fround(max[i]!)-Math.fround(n)>=.01) ||
      !Array.isArray(dimensions)||dimensions.length!==3||!dimensions.every(v=>Number.isInteger(v)&&v>=2&&v<=6))
    throw Error(`${where}.probes: expected increasing finite min/max XYZ and grid dimensions in [2,6]`);
  return {resolution,probes:{min:min.map(Math.fround) as Vec3,max:max.map(Math.fround) as Vec3,dimensions:dimensions as Vec3}};
}

type Triangle = {
  a:Vec3; e1:Vec3; e2:Vec3; face:Vec3; normals:Triple<Vec3>; uv?:Triple<Pair>; albedo:Vec3;
};
const rays=64;
const directions:Vec3[]=Array.from({length:rays},(_,i)=>{
  const r=Math.sqrt((i+.5)/rays),t=i*2.399963229728653;
  return [Math.cos(t)*r,Math.sin(t)*r,Math.sqrt(1-r*r)];
});
const axes:Vec3[]=[[1,0,0],[-1,0,0],[0,1,0],[0,-1,0],[0,0,1],[0,0,-1]];
const epsilon=.0005;
const defaultDir=unit([-.4,.3,.866025403784]);

function image(width:number,height:number, colors:readonly Vec3[]):DiffuseImage {
  // Canonical raw RGBE; decoding/filtering happens in linear space in the receiver.
  const bytes=new Uint8Array(18+width*height*4);
  const h=new DataView(bytes.buffer);
  bytes[2]=2;h.setUint16(12,width,true);h.setUint16(14,height,true);bytes[16]=32;bytes[17]=0x28;
  for (const [i,c] of colors.entries()) {
    const m=Math.max(...c);
    if (!Number.isFinite(m)||m>65504) throw Error('bakedGI: reflected radiance exceeds finite HDR binary16 range');
    if (m<1e-30) continue;
    const e=Math.floor(Math.log2(m))+1, s=2**(8-e), p=18+i*4;
    bytes[p]=Math.min(255,Math.round(c[2]*s));bytes[p+1]=Math.min(255,Math.round(c[1]*s));
    bytes[p+2]=Math.min(255,Math.round(c[0]*s));bytes[p+3]=e+128;
  }
  return {width,height,content:bytes};
}

export function bakeDiffuse(scene:SceneInspection, position:typeof transformPosition,
  normalFor:(transform:SceneInspection['instances'][number]['transform'])=>(normal:Vec3, where:string)=>Vec3):BakedDiffuse {
  const settings=scene.bakedGI;
  const maps=new Map<string,DiffuseImage>();
  if (!settings) return {maps};
  const models=new Map(scene.models.map(m=>[m.path,m])), meshes=new Map(scene.meshes.map(m=>[m.path,m]));
  const materials=new Map(scene.materials?.map(m=>[m.path,m]));
  const world:Triangle[]=[];
  const charts=new Map<string,Triangle[]>();
  let dynamic=0;
  for(const instance of scene.instances) {
    const mode=instance.bakedGI;
    if (!mode) continue;
    if (mode==='dynamic') ++dynamic;
    if (mode!=='dynamic' && (instance.parent!==undefined || !((instance.renderLayers ?? 1)>0)))
      throw Error(`${instance.id}: bakedGI static participants must be root occurrences with nonzero render layers`);
    const local:Triangle[]=[];
    let receiverTriangles=0;
    const normal=normalFor(instance.transform);
    for(const meshName of models.get(instance.model)!.meshes) {
      const mesh=meshes.get(meshName)!;
      if (mesh.points || !mesh.triangles.length) throw Error(`${instance.id}: bakedGI requires nonempty triangle meshes`);
      if (mode!=='dynamic' && mesh.vertices.some(v=>v.weights || v.morphs)) throw Error(`${instance.id}: bakedGI static mesh cannot be deformed`);
      for(const row of mesh.triangles) {
        const material=row.material===undefined?undefined:materials.get(row.material)!;
        if (material && (material.shader || material.shadowOnly || material.alphaMode!=='opaque' || material.fragment || material.toonRamp ||
            material.lightmap || material.surface || material.toonOutline || material.toonInteriorInk ||
            (mode==='static' && material.baseTexture))) {
          throw Error(`${instance.id}: bakedGI requires an ordinary opaque diffuse material without a legacy lightmap or custom lighting; static albedo must be a constant`);
        }
        if(mode==='dynamic') continue;
        const vertices=row.indices.map(i=>mesh.vertices[i]!) as Triple<(typeof mesh.vertices)[number]>;
        const a=position(instance.transform,vertices[0].position),
          e1=sub(position(instance.transform,vertices[1].position),a),e2=sub(position(instance.transform,vertices[2].position),a);
        const face=unit(cross(e1,e2));
        if (![a,add(a,e1),add(a,e2)].every(finiteVec)||face===zero) throw Error(`${instance.id}: bakedGI geometry exceeds supported extent or is degenerate`);
        const normals=vertices.map(v=>v.normal?normal(v.normal,instance.id):face) as Triple<Vec3>;
        const uv=vertices.map(v=>v.uv2) as Triple<Pair|undefined>;
        if(mode==='static' && !uv.every(p=>p?.every(x=>x>=0&&x<=1))) throw Error(`${instance.id}: bakedGI static triangle requires UV2 inside [0,1]`);
        const albedo:Vec3=mode==='occluder'?zero:material?[material.baseColorFactor[0],material.baseColorFactor[1],material.baseColorFactor[2]]:[1,1,1];
        const item:Triangle={a,e1,e2,face,normals,albedo,...(mode==='static'?{uv:uv as Triple<Pair>}:{})};
        if (world.length>=256) throw Error('bakedGI supports up to 256 fixed transport triangles');
        world.push(item);
        if(mode==='static') {local.push(item);++receiverTriangles;}
      }
    }
    if(receiverTriangles){if(charts.size>=8)throw Error('bakedGI supports up to eight static occurrences');charts.set(instance.id,local);}
  }
  if (!charts.size) throw Error('bakedGI requires at least one static UV2 occurrence');
  if (!!settings.probes!==!!dynamic) throw Error('bakedGI.probes requires dynamic receivers and vice versa');
  const n=settings.resolution, gridCount=settings.probes?.dimensions.reduce((a,b)=>a*b,1)??0;
  if ((n*n*charts.size + gridCount*6)*rays*world.length > 70_000_000)
    throw Error('bakedGI transport budget exceeded; reduce static extents, resolution or probe count');
  const lights=scene.lights ?? [{id:'defaults',type:'directional' as const,direction:defaultDir,color:[1,1,1] as Vec3,intensity:1,shadows:false}];
  // Two-sided occlusion, single-sided diffuse reflection. Realtime castsShadow
  // never erases a fixed opaque wall from offline transport.
  function trace(p:Vec3,d:Vec3,limit=Infinity,skip?:Triangle) {
    let best:Triangle|undefined, u=0, v=0;
    for(const tr of world) {
      if(tr===skip)continue;
      const h=cross(d,tr.e2),det=dot(tr.e1,h);
      if(Math.abs(det)<1e-10)continue;
      const s=sub(p,tr.a),b=dot(s,h)/det;
      if(b<0||b>1)continue;
      const q=cross(s,tr.e1),c=dot(d,q)/det;
      if(c<0||b+c>1)continue;
      const distance=dot(tr.e2,q)/det;
      if(distance>epsilon&&distance<limit){best=tr;limit=distance;u=b;v=c;}
    }
    return best?{tr:best,distance:limit,u,v}:undefined;
  }
  function primary(p:Vec3,n:Vec3,tr:Triangle):Vec3 {
    const result:Vec3=[0,0,0];
    for(const l of lights) {
      if(l.intensity===0)continue;
      let limit=Infinity,weight=1;
      const dir=l.type==='directional'?l.direction:unit(sub(l.position,p));
      if(l.type!=='directional') {
        limit=Math.hypot(...sub(l.position,p));
        if(!(limit>epsilon && limit<l.range))continue;
        const a=limit/l.range;weight=Math.max(0,1-a**4)**2 / Math.max(limit,.0001)**l.decay;
        if(l.type==='spot') {
          const edge=Math.cos(l.spotAngleDegrees*Math.PI/180),cos=dot(scale(dir,-1),l.direction);
          if (cos<=edge)continue;
          weight*=1-(1-(cos-edge)/(1-edge))**l.spotAttenuation;
        }
      }
      const strength=Math.max(0,dot(dir,n))*weight*l.intensity;
      if(strength>0 && !trace(add(p,scale(tr.face,epsilon)),dir,limit,tr)) {
        result[0]+=l.color[0]*strength;result[1]+=l.color[1]*strength;result[2]+=l.color[2]*strength;
      }
    }
    return result;
  }
  function gather(p:Vec3, normal:Vec3, skip?:Triangle):Vec3 {
    const tangent=unit(cross(Math.abs(normal[2])<.9?[0,0,1]:[0,1,0],normal)),bitangent=cross(normal,tangent);
    const sum:Vec3=[0,0,0];
    for(const r of directions) {
      const dir=lerp3([tangent,bitangent,normal],...r);
      const hit=trace(p,dir,Infinity,skip);
      if(!hit||dot(hit.tr.face,dir)>=0||!hit.tr.albedo.some(Boolean))continue;
      const q=add(p,scale(dir,hit.distance));
      const M=unit(lerp3(hit.tr.normals,1-hit.u-hit.v,hit.u,hit.v),hit.tr.face);
      const light=primary(q,M,hit.tr);
      sum[0]+=light[0]*hit.tr.albedo[0];sum[1]+=light[1]*hit.tr.albedo[1];sum[2]+=light[2]*hit.tr.albedo[2];
    }
    return scale(sum,1/rays);
  }
  for(const [id,triangles] of charts) {
    const colors:Vec3[]=Array.from({length:n*n},()=>zero);
    const covered=new Uint8Array(n*n);
    for(const tr of triangles) {
      const [a,b,c]=tr.uv!;
      const dx=b[0]-a[0],dy=b[1]-a[1],ex=c[0]-a[0],ey=c[1]-a[1],area=dx*ey-dy*ex;
      if(Math.abs(area)<1e-9)throw Error(`${id}: bakedGI has degenerate UV2`);
      let hits=0;
      for(let y=0;y<n;++y)for(let x=0;x<n;++x){
        const s=(x+.5)/n-a[0],t=(y+.5)/n-a[1],u=(s*ey-t*ex)/area,v=(dx*t-dy*s)/area,w=1-u-v;
        if(Math.min(u,v,w)<-1e-9)continue;
        ++hits;
        const slot=y*n+x,interior=Math.min(u,v,w)>1e-7;
        if(interior&&covered[slot]===2)throw Error(`${id}: bakedGI UV2 charts overlap`);
        if(covered[slot]&&!interior)continue;
        covered[slot]=interior?2:1;
        const normal=unit(lerp3(tr.normals,w,u,v),tr.face);
        const from=add(add(tr.a,add(scale(tr.e1,u),scale(tr.e2,v))),scale(tr.face,epsilon));
        colors[slot]=gather(from,normal,tr);
      }
      if(!hits)throw Error(`${id}: bakedGI UV2 triangle has no texel centers at resolution ${n}`);
    }
    // Pad chart seams by one texel for bilinear footprint; internal authored
    // UV2 islands still require a gap so they cannot filter each other.
    for(let y=0;y<n;++y)for(let x=0;x<n;++x){
      const slot=y*n+x;if(covered[slot])continue;
      findNeighbor: for(let dy=-1;dy<=1;++dy)for(let dx=-1;dx<=1;++dx){
        const sx=x+dx,sy=y+dy;
        if(sx>=0&&sy>=0&&sx<n&&sy<n&&covered[sy*n+sx]){colors[slot]=colors[sy*n+sx]!;break findNeighbor;}
      }
    }
    maps.set(id,image(n,n,colors));
  }
  const probes=settings.probes;
  if(!probes)return {maps};
  const [nx,ny,nz]=probes.dimensions, colors:Vec3[]=[];
  for(let z=0;z<nz;++z)for(const ax of axes)for(let y=0;y<ny;++y)for(let x=0;x<nx;++x){
    const p=[x,y,z].map((v,i)=>probes.min[i]!+(probes.max[i]!-probes.min[i]!)*v/(probes.dimensions[i]!-1)) as Vec3;
    colors.push(gather(p,ax));
  }
  return {maps,grid:image(nx*ny,nz*6,colors)};
}

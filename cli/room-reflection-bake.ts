// SPDX-License-Identifier: MIT
import {mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import {spawnSync} from 'node:child_process';
import {tmpdir} from 'node:os';
import {join,resolve} from 'node:path';

type Vec3 = readonly [number,number,number];
export type ReflectionBakeOptions = {app:string; output:string; origin:Vec3; player:string};
const side=128,tile=64,layers=8,samples=64;
const forward:readonly Vec3[]=[[1,0,0],[-1,0,0],[0,1,0],[0,-1,0],[0,0,1],[0,0,-1]];
const up:readonly Vec3[]=[[0,1,0],[0,1,0],[0,0,-1],[0,0,1],[0,1,0],[0,1,0]];
const dot=(a:Vec3,b:Vec3)=>a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
const cross=(a:Vec3,b:Vec3):Vec3=>[a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]];
const right=forward.map((axis,i)=>cross(axis,up[i]!));
const normalized=(v:Vec3):Vec3=>{const len=Math.hypot(...v);return [v[0]/len,v[1]/len,v[2]/len];};
const clamp=(v:number,min:number,max:number)=>Math.max(min,Math.min(v,max));
function fromHalf(word:number) {
  const exponent=(word>>>10)&31, fraction=word&1023;
  if (exponent===31 || word&0x8000) return 0;
  return exponent ? (1024+fraction)*2**(exponent-25) : fraction*2**-24;
}
function octahedral(x:number,y:number):Vec3 {
  const scale=1-4/tile;
  let u=(2*(x+.5)/tile-1)/scale, v=(2*(y+.5)/tile-1)/scale;
  const mx=Math.abs(u)>=1,my=Math.abs(v)>=1;
  u=(2*clamp(u,-1,1)-u)*(my?-1:1);
  v=(2*clamp(v,-1,1)-v)*(mx?-1:1);
  const z=1-Math.abs(u)-Math.abs(v);
  if (z<0) {u+=z*(u<0?-1:1);v+=z*(v<0?-1:1);}
  return normalized([u,v,z]);
}
function decodeCube(raw:Buffer) {
  if (raw.length!==6*side*side*8) throw Error('bad FP16 reflection capture size');
  const cube=new Float32Array(6*side*side*3);
  for(let i=0;i<cube.length/3;++i) for(let c=0;c<3;++c) cube[i*3+c]=fromHalf(raw.readUInt16LE(i*8+c*2));
  return cube;
}
function sampleCube(cube:Float32Array,dir:Vec3,sum:number[],weight:number) {
  const [x,y,z]=dir, ax=Math.abs(x),ay=Math.abs(y),az=Math.abs(z);
  const face=ax>=ay&&ax>=az?(x>=0?0:1):ay>=az?(y>=0?2:3):(z>=0?4:5);
  const w=Math.max(ax,ay,az);
  const px=clamp(((dot(right[face]!,dir)/w+1)*.5)*side-.5,0,side-1);
  const py=clamp(((1-dot(up[face]!,dir)/w)*.5)*side-.5,0,side-1);
  const x0=Math.floor(px),y0=Math.floor(py),dx=px-x0,dy=py-y0;
  const x1=Math.min(x0+1,side-1),y1=Math.min(y0+1,side-1), base=face*side*side;
  const p=(base+y0*side+x0)*3,q=(base+y0*side+x1)*3,r=(base+y1*side+x0)*3,s=(base+y1*side+x1)*3;
  for(let c=0;c<3;++c) sum[c]!+=weight*((cube[p+c]!*(1-dx)+cube[q+c]!*dx)*(1-dy)+(cube[r+c]!*(1-dx)+cube[s+c]!*dx)*dy);
}
function reversed(i:number) {
  let v=0;
  for(let bit=0;bit<6;++bit) v=(v<<1)|((i>>bit)&1);
  return v/samples;
}
function prefilter(cube:Float32Array) {
  // The same GGX sample distribution and sqrt(roughness) mapping as the Vulkan sky filter.
  const atlas=Buffer.alloc(18+tile*tile*layers*4);
  atlas[2]=2;atlas.writeUInt16LE(tile,12);atlas.writeUInt16LE(tile*layers,14);atlas[16]=32;atlas[17]=0x28;
  let maxRadiance=0;
  const sum=[0,0,0];
  for(let layer=0;layer<layers;++layer) {
    const a2=(layer/(layers-1))**8;
    const directions=Array.from({length:samples},(_,i)=>{
      const phi=2*Math.PI*i/samples, h=reversed(i);
      const cos=Math.sqrt((1-h)/(1+(a2-1)*h)), sin=Math.sqrt(Math.max(0,1-cos*cos));
      return [Math.cos(phi)*2*sin*cos,Math.sin(phi)*2*sin*cos,2*cos*cos-1] as Vec3;
    });
    for(let y=0;y<tile;++y) for(let x=0;x<tile;++x) {
      const n=octahedral(x,y);let total=1;sum.fill(0);
      if (!layer) sampleCube(cube,n,sum,1);
      else {
        total=0;
        const t=normalized(cross(Math.abs(n[1])<.999?[0,1,0]:[1,0,0],n)), b=cross(n,t);
        for(const [tx,ty,nl] of directions) if(nl>0) {
          sampleCube(cube,[t[0]*tx+b[0]*ty+n[0]*nl,t[1]*tx+b[1]*ty+n[1]*nl,t[2]*tx+b[2]*ty+n[2]*nl],sum,nl);
          total+=nl;
        }
      }
      const peak=Math.max(...sum)/total;
      maxRadiance=Math.max(maxRadiance,peak);
      if (!(peak>=2**-24)) continue;
      const e=Math.floor(Math.log2(peak))+1, f=2**(8-e)/total;
      const i=18+((layer*tile+y)*tile+x)*4;
      atlas[i]=Math.min(255,Math.round(sum[2]!*f));atlas[i+1]=Math.min(255,Math.round(sum[1]!*f));
      atlas[i+2]=Math.min(255,Math.round(sum[0]!*f));atlas[i+3]=e+128;
    }
  }
  return {atlas,maxRadiance};
}

/** Bake an already packed static Domiro scene through the native Vulkan radiance attachment. */
export function bakeRoomReflection(options:ReflectionBakeOptions):{output:string;maxRadiance:number} {
  const {origin}=options;
  if (origin.length!==3 || !origin.every(x=>Number.isFinite(x) && Math.abs(x)<=1_000_000)) throw Error('reflection origin requires three finite world coordinates within +/-1000000');
  const output=resolve(options.output);
  if (!output.toLowerCase().endsWith('.tga')) throw Error('reflection output must end in .tga');
  const temp=mkdtempSync(join(tmpdir(),'domiro-reflection-bake-'));
  try {
    const raw=join(temp,'cube.rgba16f');
    const cmd=[resolve(options.player),'--render-manifest',resolve(options.app),'--backend','gpu','--gpu-backend','vulkan',
      '--reflection-cube',origin.map(n=>String(Math.fround(n))).join(','),'--output',raw];
    const result=spawnSync(cmd[0],cmd.slice(1),{timeout:120000,encoding:'utf8',windowsHide:true});
    if (result.error) throw result.error;
    if (result.status!==0) throw Error(`reflection capture failed: ${result.stderr.trim()||result.status||result.signal}`);
    const {atlas,maxRadiance}=prefilter(decodeCube(readFileSync(raw)));
    writeFileSync(output,atlas,{flag:'wx'});
    return {output,maxRadiance};
  } finally {rmSync(temp,{recursive:true,force:true});}
}

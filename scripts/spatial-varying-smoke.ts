// SPDX-License-Identifier: MIT
// Writes only a temporary author project; GPU execution uses the sealed fixture after source removal.
import assert from 'node:assert/strict';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, unlinkSync, writeFileSync} from 'node:fs';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';
import {createShaderInspector, createShaderPacker} from '../cli/render-shader';

const [player,godot,glslang,...backends]=process.argv.slice(2);
assert(player && godot && glslang && (player==='-' || backends.length) &&
  backends.every(x=>x==='vulkan'||x==='opengl'),
  'usage: bun scripts/spatial-varying-smoke.ts PLAYER|- GODOT_DIR GLSLANG_DIR BACKEND...');
const shaderTools={godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)};
const width=320,height=176,eyeZ=6,orthoHeight=4,fov=60;
const modes=['orthographic','perspective'] as const;
type Projection=typeof modes[number];
type Vec2=readonly [number,number];
const vertices=[
  {position:[-.55,-.65,3.8],uv:[.08,.19]},
  {position:[ .55,-.65,1.0],uv:[.94,.71]},
  {position:[0,.8,2.4],uv:[.27,.94]},
] as const;
const draws=[
  {extension:'shader',translation:-1.05,order:[0,1,2]},
  {extension:'gdshader',translation:1.05,order:[1,2,0]},
] as const;
const litDraws=[
  {name:'red',x:-.9,color:[1,0,0]},
  {name:'green',x:.9,color:[0,1,0]},
] as const;
const litY=-1.56,litZ=1.35;
const litPoints=[[-.28,-.20,0],[.28,-.20,0],[0,.28,0]] as const;
const litCenterY=litY+(litPoints[0][1]+litPoints[1][1]+litPoints[2][1])/3;
const samples=[[.34,.33,.33],[.55,.25,.20],[.23,.48,.29]] as const;
const transfer=(n: number)=>Math.round(255*(n<=.0031308?12.92*n:1.055*n**(1/2.4)-.055));
const varying=([u,v]: Vec2)=>[.1+.75*v,.02+.9*u] as const;
const barycentric=(points: readonly Vec2[],px: number,py: number)=> {
  const [[ax,ay],[bx,by],[cx,cy]]=points as readonly [Vec2,Vec2,Vec2];
  const d=(by-cy)*(ax-cx)+(cx-bx)*(ay-cy);
  const a=((by-cy)*(px-cx)+(cx-bx)*(py-cy))/d;
  const b=((cy-ay)*(px-cx)+(ax-cx)*(py-cy))/d;
  return [a,b,1-a-b];
};
const pixel=(frame: Buffer,x: number,y: number)=> {
  const row=frame[17]!&0x20 ? y : height-1-y;
  const column=frame[17]!&0x10 ? width-1-x : x;
  const index=18+frame[0]!+4*(row*width+column);
  return [frame[index+2]!,frame[index+1]!,frame[index]!,frame[index+3]!];
};
const checkFrame=(frame: Buffer,projection: Projection,backend: string)=> {
  assert.equal(frame[2],2); assert.equal(frame[16],32);
  assert.equal(frame.readUInt16LE(12),width); assert.equal(frame.readUInt16LE(14),height);
  assert.equal(pixel(frame,width/2,4)[3],0,`${backend}: background coverage control failed`);
  for (const {extension,translation,order} of draws) {
    const perspective=projection==='perspective';
    const corners=order.map(i=>vertices[i]);
    const weights=corners.map(({position:[,,z]})=>perspective?1/(eyeZ-z):1);
    const scale=height/2/(perspective?Math.tan(fov*Math.PI/360):orthoHeight/2);
    const points=corners.map(({position:[x,y]},i)=>[width/2+(x+translation)*scale*weights[i]!,
      height/2-y*scale*weights[i]!] as const);
    const channels=corners.map(({uv})=>varying(uv));
    const flat=transfer(corners[0]!.uv[1]); // Cyclic reorder deliberately changes the first corner.
    const combine=(b: readonly number[],component: 0|1)=>transfer(b.reduce((sum,f,i)=>sum+f*channels[i]![component],0));
    let mostCorrection=0;
    for (const seed of samples) {
      const x=Math.floor(seed.reduce((sum,f,i)=>sum+f*points[i]![0],0));
      const y=Math.floor(seed.reduce((sum,f,i)=>sum+f*points[i]![1],0));
      const affine=barycentric(points,x+.5,y+.5);
      assert(Math.min(...affine)>.18,`sampling must remain inside .${extension}`);
      const divided=affine.map((a,i)=>a*weights[i]!);
      const sum=divided.reduce((a,b)=>a+b);
      const interpolated=divided.map(a=>a/sum);
      const want=[combine(interpolated,0),combine(interpolated,1),flat,255];
      const got=pixel(frame,x,y);
      const affineControl=[combine(affine,0),combine(affine,1)];
      mostCorrection=Math.max(mostCorrection,...affineControl.map((n,i)=>Math.abs(n-want[i]!)));
      assert(got[3]===255 && got.every((n,i)=>Math.abs(n-want[i]!)<=2),
        `${backend} ${projection} .${extension} @${x},${y}: RGBA ${got}; expected ${want}; uncorrected smooth=${affineControl}`);
      console.log(`${backend} ${projection} .${extension} @${x},${y}: ${got.join('/')} (expected ${want.join('/')}; affine RG ${affineControl.join('/')})`);
    }
    if (perspective) assert(mostCorrection>=10,`.${extension}: fixture does not discriminate affine perspective interpolation`);
  }
  // These two distinct shader archives use the same fragment-to-light name.
  // WGL links both libraries into one program; their storage must not collide.
  const scale=projection==='perspective'
    ? height/2/(Math.tan(fov*Math.PI/360)*(eyeZ-litZ)) : height/orthoHeight;
  for (const {name,x,color} of litDraws) {
    const px=Math.floor(width/2+x*scale),py=Math.floor(height/2-litCenterY*scale);
    const expected=[...color.map(c=>c*255),255];
    for(let dy=-2;dy<=2;++dy) for(let dx=-2;dx<=2;++dx)
      assert.deepEqual(pixel(frame,px+dx,py+dy),expected,`${backend} ${projection} fragment→light ${name}`);
    console.log(`${backend} ${projection} fragment→light ${name}: ${pixel(frame,px,py).join('/')}`);
  }
};

const output=mkdtempSync(join(os.tmpdir(),'domiro-spatial-varying-'));
const source = join(output,'author');
mkdirSync(source);
const written: string[]=[];
const put=(name: string,value: string|object)=> {
  const path=join(source,name);
  writeFileSync(path,typeof value==='string'?value:fixtureBytes(value),{flag:'wx'});
  written.push(path);
};
const cleanSource=()=> { while(written.length) unlinkSync(written.pop()!); };
const shader=`shader_type spatial;
render_mode unshaded, cull_disabled;
varying smooth vec2 smooth_value;
varying flat float flat_value;
varying flat uint verify_integer;
void vertex() {
  smooth_value = vec2(0.1, 0.02) + UV.yx * vec2(0.75, 0.9);
  flat_value = UV.y;
  verify_integer = 0x80000001u + uint(UV.x > 0.5);
}
void fragment() {
  // A float round-trip would erase both low bits.
  ALBEDO = verify_integer == 0x80000001u + uint(flat_value > 0.5)
    ? vec3(smooth_value, flat_value) : vec3(1.0, 0.0, 1.0);
}
`;
const marker=(projection: Projection)=>({format:'domiro.project/1',
  application:{id:'domiro.conformance.spatial-varying',entryScene:'sv.scene.json'},
  display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
  cameras:[{id:'front',projection,eye:[0,0,eyeZ],target:[0,0,0],up:[0,1,0],
    ...(projection==='perspective'?{fovYDegrees:fov}:{orthoHeight})}],viewports:[{id:'view',camera:'front'}]});
try {
  put('domiro.project.json',marker('orthographic'));
  const instances=[];
  for (const {extension,translation,order} of draws) {
    const base=`sv-${extension}`;
    const path=`sv-witness.${extension}`;
    put(path,shader);
    put(`${base}.material.json`,{format:'domiro.material/1',shader:path});
    put(`${base}.model.json`,{format:'domiro.model/1',meshes:[`${base}.mesh`]});
    put(`${base}.mesh`,{format:'domiro.mesh/1',vertices:vertices.map(({position},i)=>({id:`v${i}`,position})),
      faces:[{id:'triangle',material:`${base}.material.json`,corners:order.map(i=>({vertex:`v${i}`,uv:vertices[i].uv,normal:[0,0,1]}))}]});
    instances.push({id:extension,model:`${base}.model.json`,transform:{translation:[translation,0,0]}});
  }
  for (const {name,x,color} of litDraws) {
    const base=`sv-lit-${name}`;
    put(`${base}.gdshader`,`shader_type spatial;
render_mode ambient_light_disabled, cull_disabled;
varying vec3 route_light;
void fragment() {
  ALBEDO = vec3(1.0);
  route_light = vec3(${color.map(c=>c.toFixed(1)).join(', ')});
}
void light() { DIFFUSE_LIGHT += route_light * ATTENUATION; }
`);
    put(`${base}.material.json`,{format:'domiro.material/1',shader:`${base}.gdshader`});
    put(`${base}.model.json`,{format:'domiro.model/1',meshes:[`${base}.mesh`]});
    put(`${base}.mesh`,{format:'domiro.mesh/1',vertices:litPoints.map((position,i)=>({id:`v${i}`,position})),
      faces:[{id:'lit',material:`${base}.material.json`,corners:[0,1,2].map(i=>({vertex:`v${i}`,uv:[0,0],normal:[0,0,1]}))}]});
    instances.push({id:base,model:`${base}.model.json`,transform:{translation:[x,litY,litZ]}});
  }
  put('sv.scene.json',{format:'domiro.scene/1',instances,
    lights:[{id:'key',type:'directional',direction:[0,0,1],color:[1,1,1],intensity:1}]});
  const packs=modes.map(projection=> {
    writeFileSync(join(source,'domiro.project.json'),JSON.stringify(marker(projection)));
    const {files}=compileScenePackage(source,{shaderTools});
    const dir=join(output,projection);
    for (const [name,content] of files) {
      assert(!/\.(gdshaderinc|gdshader|shader)$/i.test(name),`release contains shader source ${name}`);
      const target=join(dir,name);
      mkdirSync(dirname(target),{recursive:true});
      writeFileSync(target,content,{flag:'wx'});
    }
    return {projection,manifestPath:join(dir,'app.manifest.json')};
  });
  const badPath='sv-negative-matrix.gdshader';
  put(badPath,`shader_type spatial;
render_mode unshaded, cull_disabled;
varying mat3 matrix_value;
void vertex() { matrix_value = mat3(1.0); }
void fragment() { ALBEDO = matrix_value[0]; }
`);
  const inspect=createShaderInspector(source,shaderTools), pack=createShaderPacker(source,shaderTools);
  assert.throws(()=>pack(inspect({path:badPath,absolute:join(source,badPath)},'spatial'),'spatial'),
    (error: Error)=>/varying[^\r\n]*matrix_value/i.test(error.message));
  cleanSource();
  if (player==='-') console.log('Both camera variants packed; matrix varying rejected (pack only)');
  for (const backend of player==='-' ? [] : backends) for (const {projection,manifestPath} of packs) {
    const tga=join(output,`${backend}-${projection}.tga`);
    const p=Bun.spawnSync([resolve(player),'--render-manifest',manifestPath,'--backend','gpu','--gpu-backend',backend,
      '--output',tga],{timeout:60_000});
    const stderr=p.stderr.toString();
    assert.equal(p.exitCode,0,`${p.stdout}\n${stderr}`);
    assert.match(stderr,new RegExp(`^backend=${backend}$`,'m'));
    assert.match(stderr,/^known_software=no$/m);
    assert.match(stderr,/^fallback_reason=$/m);
    console.log(stderr.trim());
    checkFrame(readFileSync(tga),projection,backend);
  }
} finally {
  cleanSource();
  if (process.env.DOMIRO_SPATIAL_VARYING_KEEP_PACK==='1') console.error(`preserved fixture: ${output}`);
  else rmSync(output,{recursive:true,force:true});
}

// SPDX-License-Identifier: MIT
// Exercises source-free packages with the normal GPU entry point.
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {existsSync, mkdirSync, readFileSync, writeFileSync} from 'node:fs';
import {basename, join, resolve} from 'node:path';

const [player, donor, evidence, authoredAlpha] = process.argv.slice(2);
assert(player && donor && evidence,
  'Usage: bun scripts/fog-translucency-smoke.ts PLAYER SEALED_FOG_AND_DISABLE_SKY_APP NEW_EVIDENCE [SEALED_UNSHADED_GREEN_ALPHA_DSH]');
const evidenceDir=resolve(evidence);
mkdirSync(evidenceDir);
const sha=(bytes: string | Uint8Array) => createHash('sha256').update(bytes).digest('hex');
const scene=readFileSync(join(donor,'scene.render'),'utf8').split(/\r?\n/);
const fog=scene.find(line=>line.startsWith('fog_volume red '))?.split(' ')[9];
const sky=scene.find(line=>line.startsWith('sky '))?.split(' ')[1];
assert(fog && sky, 'use the clear-sky package from scripts/fog-shader-smoke.ts');
const all=new Map<string,Uint8Array>();
for (const name of [fog,sky]) all.set(name,readFileSync(join(donor,name)));
const alphaProgram=authoredAlpha && basename(authoredAlpha);
if (alphaProgram) all.set(alphaProgram,readFileSync(authoredAlpha!));
// Optional sealed `left` emitter from the particle smoke. No source or compiler needed.
const particleDir=process.env.DOMIRO_FOG_PARTICLE_APP;
const emitter=particleDir && readFileSync(join(particleDir,'scene.render'),'utf8').split(/\r?\n/).find(x=>x.startsWith('particles left '))?.split(' ');
if (particleDir) {
  assert(emitter && emitter.length===15,'expected the rising particle donor with one tint uniform');
  all.set(emitter[2]!,readFileSync(join(particleDir,emitter[2]!)));
}
for (const [name,bytes] of all) assert.equal(name,`shader-${sha(bytes)}.dsh`);
const withoutFogStage=alphaProgram ? readFileSync(authoredAlpha!,'utf8').replace(/^stage vk fog_fragment [^\r\n]+\r?\n/gm,'') : undefined;
const oldAlphaProgram=withoutFogStage && `shader-${sha(withoutFogStage)}.dsh`;
if (oldAlphaProgram && withoutFogStage) all.set(oldAlphaProgram,new TextEncoder().encode(withoutFogStage));

const width=192,height=128;
type RGBA = [number, number, number, number];
type Piece = {slot:number; points:number[][]};
const quad=(slot:number,z:number,half=1.8):Piece=>({slot,points:[[-half,-1.5,z],[half,-1.5,z],[half,1.5,z],[-half,1.5,z]]});
const base=quad(1,-3), blocker=quad(1,2.6), green=(z:number)=>quad(2,z), blue=(z:number)=>quad(3,z);
const normal=[0,0,1,0,0,0,0];
const linear=(v:number) => {const s=v/255;return s<=0.04045?s/12.92:((s+.055)/1.055)**2.4;};
function layered(foreground:RGBA,background:RGBA,a:number):number[] {
  return [0,1,2].map(k=>a*linear(foreground[k]!)+(1-a)*linear(background[k]!)*(background[3]/255));
}
function close(actual:RGBA, rgb:number[], alpha:number, at:string) {
  assert(Math.abs(actual[3]/255-alpha)<.007,`${at}: alpha ${actual[3]} vs ${alpha}`);
  for (let k=0;k<3;k++) assert(Math.abs(actual[3]/255*linear(actual[k]!)-rgb[k]!)<.012,
    `${at}: RGBA [${actual}] did not match linear premultiplied ${rgb}`);
}
const render=(label:string,pieces:Piece[],withFog=false,withSky=false,shadow=false,authored=false,expected?:RegExp,perspective=false,particleZ?:number,msaa=1)=>{
  const dir=join(evidenceDir,label);
  mkdirSync(dir);
  const programs:string[]=[];
  if(withFog) programs.push(fog);
  if(withSky) programs.push(sky);
  if(particleZ!==undefined) {assert(emitter);programs.push(emitter[2]!);}
  const materialProgram=expected || label==='old-alpha-no-fog' ? oldAlphaProgram : alphaProgram;
  if(authored) {assert(materialProgram);programs.push(materialProgram);}
  for (const name of programs) writeFileSync(join(dir,name),all.get(name)!);
  const spatial=authored ? ` SHADER ${materialProgram} 0` : '';
  const triangles=pieces.flatMap(({slot,points}) => (points.length===4 ? [[0,1,2],[0,2,3]] : [[0,1,2]])
    .map(face => [slot,...face.flatMap(i=>points[i]!.concat(normal))]));
  const wire=['DOMIRO_SCENE 9',`camera ${perspective?'perspective':'ortho'} 0 0 5 0 0 0 0 1 0 ${perspective?42:4} 0.1 14`,
    'light 0 0 1 1 1 1 1',
    'material opaque 1 1 1 1 -1 -1', 'material opaque 0 0 0.3 1 -1 -1',
    `material ${authored?'opaque 1 1 1 1':'blend 0 0.6 0 0.5'} -1 -1${spatial}`,
    'material blend 0 0 0.8 0.5 -1 -1', 'material opaque 0 0.6 0 1 -1 -1',
    'material opaque 0 0 0.8 1 -1 -1',
    ...(withFog ? [`fog_volume mist box 0 0 0 12 6 2 ${fog} 1 0.45`]:[]),
    ...(withSky ? [`sky ${sky} 0`]:[]),
    ...(particleZ!==undefined && emitter ? [`particles particle ${emitter[2]} 1 60 42 ${emitter[6]} 1.5 0 0 ${particleZ} 1 0 1 0`]:[]),
    ...triangles.map(t=>`triangle ${t.join(' ')}`),''].join('\n');
  writeFileSync(join(dir,'scene.render'),wire);
  writeFileSync(join(dir,'scene.tri'),['DOMIRO_TRIANGLES 1',...triangles.map(t=>[1,11,21].flatMap(i=>t.slice(i,i+3)).join(' ')),''].join('\n'));
  const config=JSON.stringify({format:'domiro.app/1',projectId:'test.fog.translucency',scene:'scene.tri',pose:'rest',tools:[],
    revision:sha(wire),renderScene:'scene.render',renderQuality:{msaa,textureFilter:'nearest',...(shadow && {directionalShadows:true})},
    ...(programs.length>0 && {shaderPrograms:{sceneSha256:sha(wire),programs:programs.sort()}}),
    display:{surfaces:[{id:'main',viewport:'desktop',layer:'regular',extent:{mode:'fixed',width,height,unit:'dip'}}]}});
  const manifest=join(dir,'app.manifest.json'), tga=join(dir,'frame.tga');
  writeFileSync(manifest,config);
  const result=Bun.spawnSync([resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend','vulkan','--output',tga],{timeout:30_000});
  const stderr=result.stderr.toString();
  if (expected) { assert.notEqual(result.exitCode,0,stderr);assert.match(stderr,expected);assert(!existsSync(tga));return () => [0,0,0,0] as RGBA; }
  assert.equal(result.exitCode,0,stderr);
  assert.match(stderr,/^backend=vulkan\s*$/m);
  assert.match(stderr,/^known_software=no\s*$/m);
  assert.match(stderr,/^fallback_reason=\s*$/m);
  if (label==='fog-only') console.log(stderr.trim());
  const bytes=readFileSync(tga);
  assert.deepEqual([bytes[2],bytes.readUInt16LE(12),bytes.readUInt16LE(14),bytes[16],bytes[17]],[2,width,height,32,0x28]);
  return (x=width/2+5,y=height/2-5):RGBA => {
    const i=18+(y*width+x)*4;
    return [bytes[i+2]!,bytes[i+1]!,bytes[i]!,bytes[i+3]!];
  };
};

const background=render('fog-backdrop',[base],true)();
const clearBackground=render('clear-backdrop',[base])();
const fogOnly=render('fog-only',[quad(2,-3,0.1)],true)(); // Narrow sheet misses the witness pixel.
const cover=render('glass-only',[green(2)])();
const a=cover[3]/255;
assert(a>.49 && a<.51);
const layeredCases=[];
for (const [name,z] of [['front',2],['middle',0],['back',-2]] as const) {
  const prefix=render(`prefix-${name}`,[quad(4,z)],true)();
  const actual=render(`fog-glass-${name}`,[base,green(z)],true)();
  const clear=render(`clear-glass-${name}`,[base,green(z)])();
  close(actual,layered(prefix,background,a),1,name);
  close(clear,layered(cover,clearBackground,a),1,`${name} no fog`);
  assert.notDeepEqual(actual,clear);
  layeredCases.push({name,prefix,actual,noFog:clear});
}
assert(layeredCases[0]!.actual[1]>layeredCases[1]!.actual[1]+8 && layeredCases[1]!.actual[1]>layeredCases[2]!.actual[1]+8);
assert.deepEqual(render('fog-occluded',[blocker,green(2)],true)(), render('fog-blocker',[blocker],true)());
const open=render('fog-glass-open',[green(0)],true)();
close(open,layered(layeredCases[1]!.prefix,fogOnly,a),a+(1-a)*fogOnly[3]/255,'open background has coverage, not forced opacity');
assert(open[3]>cover[3] && open[3]<255);

const bluePrefix=render('blue-prefix',[quad(5,-2)],true)();
const two=render('two-layers',[green(2),base,blue(-2)],true)(); // Deliberately not in depth order.
const backColor=layered(bluePrefix,background,a);
const twoExpected=layeredCases[0]!.prefix.slice(0,3).map((c,i)=>a*linear(c)+(1-a)*backColor[i]!);
close(two,twoExpected,1,'sorted sheets');

// Two pixels in the *same rasterized triangle* see different depths and hence different fog.
const slope:Piece={slot:2,points:[[-2,-1.5,2],[2,-1.5,-2],[-2,3.5,2]]};
const inclined=render('inclined',[base,slope],true);
const near=inclined(57,75),far=inclined(121,75);
assert(near[1]>far[1]+8,`single triangle must integrate to each actual fragment depth: ${near} vs ${far}`);

const skyPixels=render('sky-clear',[quad(2,-3,0.1)],false,true);
const noSkyFog=render('sky-fog-disabled',[quad(2,-3,0.1)],true,true);
assert.deepEqual(noSkyFog(),skyPixels());
const skyGlass=render('sky-disabled-glass',[green(-2)],true,true)();
close(skyGlass,layered(layeredCases[2]!.prefix,skyPixels(),a),1,'disable_fog excludes only uncovered sky');
const inPerspective=render('perspective',[base,green(0)],true,false,false,false,undefined,true)();
const perspectivePrefix=render('perspective-prefix',[quad(4,0)],true,false,false,false,undefined,true)();
const perspectiveBackdrop=render('perspective-backdrop',[base],true,false,false,false,undefined,true)();
close(inPerspective,layered(perspectivePrefix,perspectiveBackdrop,a),1,'perspective fragment depth');
const shadowed=render('directional-shadow-variant',[base,green(2)],true,false,true)();
assert.deepEqual(shadowed,layeredCases[0]!.actual);
const alpha=alphaProgram ? render('authored-alpha',[base,green(0)],true,false,false,true)() : undefined;
if(alpha) close(alpha,layered(layeredCases[1]!.prefix,background,a),1,'authored ALPHA spatial');
const alphaShadow=alphaProgram ? render('authored-alpha-shadow',[base,green(0)],true,false,true,true)() : undefined;
if(alphaShadow) assert.deepEqual(alphaShadow,alpha);
if(oldAlphaProgram) {
  render('old-alpha-no-fog',[base,green(0)],false,false,false,true);
  render('old-alpha-fog-rejected',[base,green(0)],true,false,false,true,/missing Vulkan translucent fog stage; rebuild the shader package/);
}
console.log(JSON.stringify({background,clearBackground,fogOnly,cover,layeredCases,open,two,near,far,sky:skyPixels(),skyGlass,inPerspective,shadowed,alpha,alphaShadow},null,2));
if (emitter) {
  const sample=(label:string,pieces:Piece[],fogOn:boolean,z?:number)=>render(label,pieces,fogOn,false,false,false,undefined,false,z)();
  const front=sample('particle-fog-front',[base],true,2);
  const rear=sample('particle-fog-rear',[base],true,-2);
  assert(front[1]>rear[1]+30 && front[0]+30<rear[0],`expected medium in front of rear particle only: ${front}, ${rear}`);
  assert.deepEqual(sample('particle-occluded',[blocker],true,0),render('particle-opaque-control',[blocker],true)());
  // Blue sheet at z=0, green particle on either side. In premultiplied linear space the
  // front layer transmits the change from the rear layer over the same background.
  const mixed=[];
  for (const fogOn of [false,true]) {
    const bg=fogOn?background:clearBackground;
    const sheet=sample(`particle-blue-${fogOn}`,[base,blue(0)],fogOn);
    for (const z of [-2,2]) {
      const p=sample(`particle-alone-${fogOn}-${z}`,[base],fogOn,z);
      const actual=sample(`particle-mixed-${fogOn}-${z}`,[base,blue(0)],fogOn,z);
      const [fore,back,through]=z>0 ? [p,sheet,0.25] as const : [sheet,p,0.5] as const;
      const rgb=[0,1,2].map(k=>linear(fore[k]!)+through*(linear(back[k]!)-linear(bg[k]!)));
      close(actual,rgb,1,`particle/mesh order ${fogOn}/${z}`);
      mixed.push({fogOn,z,actual});
    }
  }
  console.log(JSON.stringify({particleFront:front,particleRear:rear,mixed}));
}
// Partial coverage of a foreground blocker must combine covered *unfogged* samples and
// uncovered *fogged* samples, not fog all four using one center/nearest/resolved depth.
const edge:Piece={slot:4,points:[[-1.76,-1.4,2.6],[1.63,-1.4,2.6],[-1.76,1.27,2.6]]};
const ms=(label:string,pieces:Piece[],fogOn:boolean,z?:number)=>render(label,pieces,fogOn,false,false,false,undefined,false,z,4);
const clearEdge=ms('msaa-edge-clear',[base,edge],false);
const fogEdge=ms('msaa-edge-fog',[base,edge],true);
const fogBack4=ms('msaa-fog-reference',[base],true);
const greenFace=clearEdge(55,88), behind=clearBackground;
assert(greenFace[1]>185 && greenFace[2]===0);
let partial=0;
for(let y=50;y<85;y++) for(let x=62;x<135;x++) {
  const c=clearEdge(x,y);
  const coverage=linear(c[1])/linear(greenFace[1]);
  if(coverage<.12 || coverage>.88) continue;
  const a=fogEdge(x,y), frac=Math.round(coverage*4)/4;
  assert(Math.abs(coverage-frac)<.025);
  close(a,layered(greenFace,fogBack4(x,y),frac),1,`individual foreground sample coverage at ${x},${y}`);
  close(c,layered(greenFace,behind,frac),1,'clear edge control');
  partial++;
}
assert(partial>=12,`expected diagonal edge coverage; got ${partial} pixels`);
const mixed4=ms('msaa-translucent',[base,blue(0)],true,emitter ? 2 : undefined)();
const mixed1=emitter ? render('single-translucent-ref',[base,blue(0)],true,false,false,false,undefined,false,2)()
                     : render('single-translucent-ref',[base,blue(0)],true)();
assert.deepEqual(mixed4,mixed1);
console.log(JSON.stringify({fourSampleFogEdgePixels:partial,msaaTranslucent:mixed4}));

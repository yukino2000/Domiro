// SPDX-License-Identifier: MIT
// Capture old installed frontend first:
//   bun scripts/shared-geometry-smoke.ts baseline <old-domiro-exe>
// Then compare and clean that scratch:
//   bun scripts/shared-geometry-smoke.ts compare <candidate-domiro-exe> <baseline-scratch>
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { mkdirSync, mkdtempSync, readFileSync, readdirSync, realpathSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, dirname, join, resolve } from 'node:path';
import { fixtureBytes } from './fixture-bytes';

const [mode, executable, evidence] = process.argv.slice(2);
assert(executable && (mode === 'baseline' ? !evidence : mode === 'compare' && evidence),
  'usage: shared-geometry-smoke.ts baseline OLD_CLI | compare CANDIDATE_CLI BASELINE_SCRATCH');
const cli = resolve(executable);
const prefix = 'domiro-shared-geometry-';
const root = mode === 'baseline' ? mkdtempSync(join(tmpdir(), prefix)) : resolve(evidence!);
assert(basename(root).startsWith(prefix));
assert.equal(dirname(realpathSync(root)),realpathSync(tmpdir()),'expected a direct temporary-directory child');
const exe = process.platform === 'win32' ? '.exe' : '';
const counts = [1, 100] as const;
const width = 800, height = 800, ortho = 20, repetitions = 11;
// Every observation starts a new process. OS caches are deliberately not flushed.
const hash = (a: Uint8Array) => createHash('sha256').update(a).digest('hex');
const mesh = 'grid.mesh', model = 'grid.model.json';
const xCells = 24, yCells = 22, facesPerMesh = 2*xCells*yCells;
const vertex = (x: number, y: number) => `v${x}-${y}`;
const writeJson = (dir: string, name: string, json: unknown) => writeFileSync(join(dir, name), fixtureBytes(json));
const material = (n: number) => `band-${n}.material.json`;
const colors = [[1,.42,.21,1],[.28,.84,.6,1],[.6,.32,1,1]];
const gridPosition = (i: number) => [(i%10-4.5)*1.9,(Math.floor(i/10)-4.5)*1.9];
// XYZW rotation about a normalized tilted axis (1, 2, 4).
function tileRotation(i: number) {
  const half=((i*11)%61-26)*Math.PI/360;
  const sin=Math.sin(half)/Math.sqrt(21);
  return [sin,2*sin,4*sin,Math.cos(half)];
}

function stageSource(dir: string, count: number) {
  mkdirSync(dir);
  writeJson(dir,'domiro.project.json',{
    format:'domiro.project/1', application:{id:'domiro.test.shared-geometry',entryScene:'grid.scene.json'},
    display:{surfaces:[{id:'main',viewport:'fixture',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
    cameras:[{id:'ortho',projection:'orthographic',eye:[0,0,24],target:[0,0,0],up:[0,1,0],orthoHeight:ortho}],
    viewports:[{id:'fixture',camera:'ortho'}],
  });
  const vertices = [], faces = [];
  for (let y=0; y<=yCells; ++y) for (let x=0; x<=xCells; ++x) {
    const u=x/xCells-.5, v=y/yCells-.5;
    vertices.push({id:vertex(x,y),position:[u,v,.18*u-.12*v]});
  }
  for (let y=0; y<yCells; ++y) for (let x=0; x<xCells; ++x) {
    const point = [[x,y],[x+1,y],[x+1,y+1],[x,y+1]];
    // Vertex IDs are shared; per-cell mirror changes source-corner UV at seams.
    const uvs = (x+y)%2 ? [[1,1],[0,1],[0,0],[1,0]] : [[0,1],[1,1],[1,0],[0,0]];
    const corners = point.map(([u,v],i)=>({vertex:vertex(u!,v!),uv:uvs[i],normal:[-.18,.12,1]}));
    for (const [i, order] of [[0,1,2],[0,2,3]].entries())
      faces.push({id:`t${x}-${y}-${i}`,material:material((x+2*y)%3),corners:order.map(k=>corners[k])});
  }
  writeJson(dir,mesh,{format:'domiro.mesh/1',vertices,faces});
  writeJson(dir,model,{format:'domiro.model/1',meshes:[mesh]});
  colors.forEach((baseColorFactor,i)=>writeJson(dir,material(i),{format:'domiro.material/1',
    baseTexture:'uv-pattern.tga',baseColorFactor,
    ...(i===1?{fragment:{nodes:[{id:'base',op:'baseColor'}],output:'base'}}:{})}));
  const tga=Buffer.alloc(34);
  tga[2]=2; tga.writeUInt16LE(2,12); tga.writeUInt16LE(2,14); tga[16]=32; tga[17]=0x28;
  tga.set([27,64,255,255, 81,227,103,255, 221,94,46,255, 181,231,205,255],18);
  writeFileSync(join(dir,'uv-pattern.tga'),tga);
  writeJson(dir,'grid.scene.json',{format:'domiro.scene/1',lights:[{id:'sun',type:'directional',direction:[.1,.17,1]}],
    instances:Array.from({length:count},(_,i)=>({id:`tile-${i}`,model,transform:{
      translation:[...(count===1?[0,0]:gridPosition(i)),(i%9)/13],
      rotation:tileRotation(i),
      scale:[.94+(i%4)*.04,.74+(i%7)*.038,.8+(i%3)*.12],
    }}))});
}
function run(command: string[], cwd=root) {
  const start=performance.now();
  const result=Bun.spawnSync(command,{cwd,stdin:'ignore',stdout:'pipe',stderr:'pipe',timeout:180_000});
  const elapsed=performance.now()-start;
  const output=result.stdout.toString(), message=result.stderr.toString();
  assert.equal(result.exitCode,0,`${command.join(' ')}\n${output}\n${message}`);
  return { elapsed, output, message };
}
function payload(dir: string, sub=''): [string,number][] {
  return readdirSync(join(dir,sub),{withFileTypes:true}).flatMap(entry=>{
    const path=sub?`${sub}/${entry.name}`:entry.name;
    return entry.isDirectory()?payload(dir,path):[[path,statSync(join(dir,path)).size] as [string,number]];
  });
}
function framePixels(file: string) {
  const tga=readFileSync(file);
  assert(tga[1]===0 && tga[2]===2 && tga[16]===32,'uncompressed 32-bit TGA required');
  assert.equal(tga.readUInt16LE(12),width); assert.equal(tga.readUInt16LE(14),height);
  const rgba=Buffer.alloc(width*height*4);
  const off=18+tga[0]!;
  assert(tga.length>=off+rgba.length);
  for (let y=0;y<height;++y) for (let x=0;x<width;++x) {
    const sx=tga[17]!&16 ? width-1-x : x, sy=tga[17]!&32 ? y : height-1-y;
    const src=off+(sy*width+sx)*4, dst=(y*width+x)*4;
    rgba[dst]=tga[src+2]!;rgba[dst+1]=tga[src+1]!;rgba[dst+2]=tga[src]!;rgba[dst+3]=tga[src+3]!;
  }
  return rgba;
}
function checkFrame(rgba: Buffer, count: number) {
  for (let i=0;i<count;++i) {
    const [x,y]=count===1?[0,0]:gridPosition(i);
    const px=Math.floor(width/2+x!*height/ortho), py=Math.floor(height/2-y!*height/ortho);
    assert.equal(rgba[(py*width+px)*4+3],255,`occurrence ${i} missing at ${px},${py}`);
  }
  assert.equal(rgba[3],0,'corner should be clear');
  const colors=new Set<number>();
  for (let i=0;i<rgba.length;i+=4) if (rgba[i+3]) colors.add(rgba.readUInt32LE(i));
  assert(colors.size>=9,`expected visible material and UV-pattern variation, got ${colors.size}`);
}
const app = (label: string, count: number) => join(root,`${label}-${count}`);
const manifest = (dir: string) => join(dir,'app.manifest.json');
const player = (dir: string) => join(dir,`domiro-player${exe}`);
const tga = (label: string, count: number) => join(root,`${label}-${count}.tga`);
const round = (x: number) => Math.round(x*100)/100;
function summarize(times: number[]) {
  const sorted=[...times].sort((a,b)=>a-b), mid=Math.floor(sorted.length/2);
  const mean=times.reduce((a,b)=>a+b,0)/times.length;
  return {samplesMs:times.map(round),medianMs:round(sorted[mid]!),minMs:round(sorted[0]!),maxMs:round(sorted.at(-1)!),
    stddevMs:round(Math.sqrt(times.reduce((acc,x)=>acc+(x-mean)**2,0)/(times.length-1)))};
}
function measure(dir: string, executable=player(dir)) {
  const check = run([executable,'--check-manifest',manifest(dir)]);
  assert.equal(JSON.parse(check.output).format,'domiro.player-check/1');
  return check.elapsed;
}
function geometryPayload(dir: string) {
  // This fixture has only scene/mesh data and one texture; exclude runtime payload and launch support.
  const geometry=payload(dir).filter(([file])=>!/\.(?:exe|dll|so|dylib|tga|cmd|sh)$/i.test(file) &&
    !/^domiro-(?:render|player|host)$/.test(file) && !/LICENSE|NOTICES|^app\.manifest\.json$/.test(file));
  const bytes=geometry.reduce((total,[,n])=>total+n,0);
  assert(bytes>0,`missing geometry in ${dir}`);
  return {geometry,bytes};
}
function build(label: string) {
  // Installed shim exposes --version; a locally compiled frontend need not.
  const version = label==='old' ? run([cli,'--version']).output.trim() : `sha256:${hash(readFileSync(cli))}`;
  const result = counts.map(count=>{
    const dir=app(label,count), source=join(root,`source-${label}-${count}`);
    try {
      stageSource(source,count);
      run([cli,'build','--project',source,'--output',dir]);
    } finally { rmSync(source,{recursive:true,force:true}); }
    const sizes=geometryPayload(dir);
    if (label==='old') for (const [name,row] of [['scene.tri',/^[^A-Za-z\r\n][^\r\n]*$/gm],['scene.render',/^triangle /gm]] as const)
      assert.equal([...readFileSync(join(dir,name),'utf8').matchAll(row)].length,facesPerMesh*count,`old ${name} did not expand instances`);
    if (label==='new' && count===100) {
      const triangles=readFileSync(join(dir,'scene.tri'));
      const magic='DOMIRO_TRIANGLES 2\n';
      assert.equal(triangles.toString('ascii',0,magic.length),magic,'large shared mesh path must activate by default');
      assert.equal(triangles.readUInt32LE(magic.length),1,'one binary mesh for all occurrences');
      assert.equal(triangles.readUInt32LE(magic.length+4),count);
      const scene=readFileSync(join(dir,'scene.render'),'utf8');
      assert(scene.split(/\r?\n/).includes(`geometry ${hash(triangles)}`),'rich scene must reference the actual shared geometry digest');
      assert.match(scene,/^indexed /m);
      assert(sizes.bytes<128*1024,'material span runs should be shared, not copied a hundred times');
    }
    const frame = run([player(dir),'--render-manifest',manifest(dir),'--backend','gpu','--gpu-backend','vulkan','--output',tga(label,count)]);
    assert.match(frame.message,/^backend=vulkan\r?$/m); assert.match(frame.message,/^known_software=no\r?$/m);
    assert.match(frame.message,/^fallback_reason=\r?$/m);
    const rgba=framePixels(tga(label,count)); checkFrame(rgba,count);
    return {count,...sizes,sha256:hash(rgba),device:frame.message.trim(),renderWallMs:round(frame.elapsed)};
  });
  return {version,result};
}

if (mode==='baseline') {
  try {
    const baseline=build('old');
    const checks=counts.map(count=>summarize(Array.from({length:repetitions},()=>measure(app('old',count)))));
    const record={...baseline,checks};
    writeJson(root,'baseline.json',record);
    console.log(JSON.stringify({root,trianglesPerMesh:facesPerMesh,baseline:record},null,2));
  } catch(error) { rmSync(root,{recursive:true,force:true}); throw error; }
} else {
  const baseline=JSON.parse(readFileSync(join(root,'baseline.json'),'utf8')) as ReturnType<typeof build> & {checks:ReturnType<typeof summarize>[]};
  for (const record of baseline.result) Object.assign(record,geometryPayload(app('old',record.count)));
  const candidate=build('new');
  const paired=counts.map((count,i)=>{
    const expected=framePixels(tga('old',count)), actual=framePixels(tga('new',count));
    assert.equal(hash(expected),baseline.result[i]!.sha256,'retained old image must match frozen observation');
    let mismatchedPixels=0, maxChannelDelta=0;
    for (let p=0;p<expected.length;p+=4) if (expected.readUInt32LE(p)!==actual.readUInt32LE(p)) {
      ++mismatchedPixels;
      for (let c=0;c<4;++c) maxChannelDelta=Math.max(maxChannelDelta,Math.abs(expected[p+c]!-actual[p+c]!));
    }
    assert.equal(mismatchedPixels,0,`${count} copies: ${mismatchedPixels} different RGBA pixels, max channel delta ${maxChannelDelta}`);
    // Each release runs the stock Player shipped by its own public frontend.
    const oldDir=app('old',count), newDir=app('new',count);
    measure(oldDir,player(newDir)); // candidate still decodes old releases
    const oldChecks=[], newChecks=[];
    for(let n=0;n<repetitions;++n) {
      if(n%2) { newChecks.push(measure(newDir)); oldChecks.push(measure(oldDir)); }
      else { oldChecks.push(measure(oldDir)); newChecks.push(measure(newDir)); }
    }
    const before=baseline.result[i]!.bytes, after=candidate.result[i]!.bytes;
    if(count===100) assert(after<before/4,`expected substantial declared geometry byte reduction, got ${before} -> ${after}`);
    return {count,mismatchedPixels,maxChannelDelta,before,after,ratio:round(before/after),
      oldFreshProcess:summarize(oldChecks),newFreshProcess:summarize(newChecks)};
  });
  console.log(JSON.stringify({trianglesPerMesh:facesPerMesh,baseline,candidate,paired},null,2));
  rmSync(root,{recursive:true,force:true});
}

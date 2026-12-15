// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {mkdirSync,readFileSync,readdirSync,mkdtempSync,rmSync,writeFileSync} from 'node:fs';
import {dirname,join,resolve} from 'node:path';
import os from 'node:os';
import {compileScenePackage} from '../cli/app-pack';

const [player,output,godot,glslang,mode]=process.argv.slice(2);
assert(player&&output&&godot&&glslang&&(!mode||mode==='--pack-only'||mode==='--render-only'),
  'usage: bun scripts/shader-particle-trail-smoke.ts PLAYER EVIDENCE GODOT_DIR GLSLANG_DIR [--pack-only|--render-only]');
const out=resolve(output), app=join(out,'app');
const sha=(bytes: string|Uint8Array)=>createHash('sha256').update(bytes).digest('hex');
if (mode!=='--render-only') {
  mkdirSync(out);
  const root=mkdtempSync(join(os.tmpdir(),'domiro-trails-author-'));
  const fixture=resolve(import.meta.dir,'../examples/shader-particle-trails');
  try {
    for (const name of readdirSync(fixture,{withFileTypes:true})) if (name.isFile() && !name.name.endsWith('.md')) {
      const path=join(root,name.name);
      writeFileSync(path,readFileSync(join(fixture,name.name)),{flag:'wx'});
    }
    const {files}=compileScenePackage(root,{shaderTools:{godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)}});
    for(const [name,content] of files) {
      assert(!/\.(?:shader|gdshader)$/i.test(name));
      const path=join(app,name); mkdirSync(dirname(path),{recursive:true}); writeFileSync(path,content,{flag:'wx'});
    }
  } finally {rmSync(root,{recursive:true,force:true});}
}
const manifest=join(app,'app.manifest.json'), originalManifest=readFileSync(manifest), digest=sha(originalManifest);
const bytes=readFileSync(join(app,'scene.render'));
const args=(name:string,face:string,t?:string,backend='vulkan')=>[resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,
  '--surface',face,'--output',join(out,name+'.tga'),...(t===undefined?[]:['--sample-time',t])];
const run=(argv:string[], expectedError?:RegExp)=>{
  const result=Bun.spawnSync(argv,{timeout:45_000});
  const report=result.stderr.toString();
  if(expectedError){ assert.notEqual(result.exitCode,0); assert.match(report,expectedError); return report; }
  assert.equal(result.exitCode,0,report);
  assert.match(report,/^backend=vulkan\r?$/m); assert.match(report,/^known_software=no\r?$/m); assert.match(report,/^fallback_reason=\s*$/m);
  return report;
};
if (mode!=='--pack-only') {
  const renderer=run(args('front','front','0.5'));
  for(const face of ['top','back']) run(args(face,face,'0.5'));
  run(args('early','front','0.25'));
  run(args('default','front',undefined));
  run(args('zero','front','0'));
  run(args('repeat','front','0.5'));
  run(args('denied-gl','front','0.5','opengl'),/require.*Vulkan/i);
  run(args('denied-time','front','5.01'),/seconds in \[0,5\]/);
  const scene=join(app,'scene.render'), wire=bytes.toString();
  try {
    writeFileSync(scene,wire.replace(/^(particle_trail_material twist) \d+$/m,'$1 65535'));
    assert.notEqual(readFileSync(scene).toString(),wire);
    run(args('denied-tamper','front','0.5'),/scene.*SHA-256 mismatch/i);
    const original=JSON.parse(originalManifest.toString());
    const malformed=JSON.stringify({...original,shaderPrograms:{...original.shaderPrograms,sceneSha256:sha(readFileSync(scene))}});
    writeFileSync(manifest,malformed);
    run(args('denied-binding','front','0.5'),/invalid particle trail material index/i);
  } finally { writeFileSync(scene,bytes); writeFileSync(manifest,originalManifest); }
  const frame=(name:string)=>readFileSync(join(out,name+'.tga'));
  const front=frame('front'), top=frame('top'), back=frame('back'), early=frame('early'), initial=frame('zero');
  assert.deepEqual(frame('default'),initial,'default export must remain tick zero');
  assert.deepEqual(frame('repeat'),front,'stock fixed-step export must repeat exactly');
  const cyan=(r:number,g:number,b:number,a:number)=>r<60&&g>145&&b>180&&a>95;
  const orange=(r:number,g:number,b:number,a:number)=>r>180&&g>70&&g<220&&b<60&&a>95;
  const green=(r:number,g:number,b:number,a:number)=>r<60&&g>145&&b<60&&a>55;
  const span=(b:Buffer,x:number,y:number,range:number,match:typeof cyan)=>{
    const w=b.readUInt16LE(12),h=b.readUInt16LE(14);
    assert.equal(w,256); assert.equal(h,192); assert.equal(b[16],32);
    let n=0;
    for(let j=y-range;j<=y+range;++j){
      const k=18+b[0]!+4*(w*(b[17]!&32?j:h-j-1)+x);
      n+=Number(match(b[k+2]!, b[k+1]!, b[k]!, b[k+3]!));
    }
    return n;
  };
  const samples=[86,106,126,146,158];
  const frontWidths=samples.map(x=>span(front,x,48,17,cyan));
  const topWidths=samples.map(x=>span(top,x,144,17,cyan));
  const winding=[span(front,146,99,16,orange),span(back,255-146,99,16,orange)];
  const widths=JSON.stringify({frontWidths,topWidths});
  assert(frontWidths[4]!>=16 && frontWidths[0]!<=4 && topWidths[0]!>=8 && topWidths[4]!<=5,widths);
  assert(frontWidths.every((w,i)=>!i||w>frontWidths[i-1]!),widths);
  // Rotated projected widths together are bounded by the author's taper, not just foreshortening the same width.
  assert(Math.hypot(frontWidths[4]!,topWidths[4]!) > 1.5*Math.hypot(frontWidths[0]!,topWidths[0]!),widths);
  assert((winding[0]!>=12 && winding[1]===0)||(winding[1]!>=12 && winding[0]===0),JSON.stringify({winding}));
  assert(span(front,130,144,14,green)>2 && span(front,130,177,5,green)===0,'default ribbon retained; untrailed emitter leaves no ribbon');
  assert(span(early,146,48,17,cyan)===0 && span(front,146,48,17,cyan)>8 && span(initial,86,48,17,cyan)===0,'the authored shape follows committed trail history');
  const summary={renderer,manifestSha256:digest,playerSha256:sha(readFileSync(resolve(player))),frontWidths,topWidths,winding};
  writeFileSync(join(out,'summary.json'),JSON.stringify(summary,null,2)+'\n'); console.log(summary);
}

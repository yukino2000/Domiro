// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdtempSync, mkdirSync, rmSync, writeFileSync, readFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import { fixtureBytes } from './fixture-bytes';
import {join,resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [probe,...backends]=process.argv.slice(2);
assert(probe && backends.length && backends.every(b=>b==='vulkan'||b==='opengl'),
  'usage: bun scripts/resident-texture-smoke.ts PROBE vulkan|opengl ...');
const player=process.env.DOMIRO_RESIDENCY_PLAYER;
const work=mkdtempSync(join(tmpdir(),'domiro-residency-'));
const source=join(work,'author');
const dirs={camera:join(work,'near'),far:join(work,'far'),cut:join(work,'cut'),eager:join(work,'eager')};
const tgaSize=512;
const tga=Buffer.alloc(18+tgaSize*tgaSize*4);
tga[2]=2;
tga.writeUInt16LE(tgaSize,12); tga.writeUInt16LE(tgaSize,14);
tga[16]=32; tga[17]=0x28;
for (let y=0;y<tgaSize;++y) for (let x=0;x<tgaSize;++x) {
  const i=18+4*(y*tgaSize+x),v=((x>>1)^(y>>1))&1 ? 255 : 0;
  tga[i]=tga[i+1]=tga[i+2]=v; tga[i+3]=255;
}
const put=(file:string,value:unknown)=>writeFileSync(join(source,file),fixtureBytes(value));
const pack=(dir:string)=>{
  mkdirSync(dir);
  const {files,manifest}=compileScenePackage(source);
  assert.equal(manifest.textureResidency,dir!==dirs.eager ? true : undefined);
  assert.equal(manifest.shaderPrograms,undefined,'data-only texture unexpectedly requires a shader grant');
  assert.equal(manifest.renderScene,'scene.render');
  for (const [name,bytes] of files) writeFileSync(join(dir,name),bytes);
  return join(dir,manifest.renderScene);
};
try {
  mkdirSync(source);
  const lens={id:'lens',projection:'perspective',eye:[0,0,0.55],target:[0,0,0],
    up:[0,1,0],fovYDegrees:60,near:0.1,far:250};
  const project={format:'domiro.project/1',application:{id:'domiro.residency.smoke',entryScene:'view.scene.json'},
    display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:256,height:256}}]},
    viewports:[{id:'view',camera:'lens'}],cameras:[lens]};
  put('domiro.project.json',project);
  put('view.scene.json',{format:'domiro.scene/1',instances:[{id:'card',model:'card.model.json'}],
    lights:[{id:'sun',type:'directional',direction:[0,0,1]}]});
  put('card.model.json',{format:'domiro.model/1',meshes:['card.mesh']});
  put('card.mesh',{format:'domiro.mesh/1',vertices:[[-1,-1],[1,-1],[1,1],[-1,1]].map(([x,y],i)=>({id:`v${i}`,position:[x,y,0]})),
    faces:[{id:'quad',material:'card.material.json',corners:[[0,1],[1,1],[1,0],[0,0]].map((uv,i)=>({vertex:`v${i}`,uv,normal:[0,0,1]}))}]});
  writeFileSync(join(source,'pattern.tga'),tga);
  const material={format:'domiro.material/1',baseTexture:'pattern.tga'};
  put('card.material.json',{...material,baseTextureResidency:'camera',alphaMode:'mask'});
  assert.throws(()=>compileScenePackage(source),/baseTextureResidency.*opaque/);
  put('card.material.json',{format:material.format,baseTextureResidency:'camera'});
  assert.throws(()=>compileScenePackage(source),/baseTextureResidency.*static baseTexture/);
  put('card.material.json',{...material,baseTextureResidency:'camera'});
  const camera=pack(dirs.camera);
  const leaf=readFileSync(camera,'utf8').match(/^resident_texture (texture-[a-f0-9]{64}\.tga)$/m)?.[1];
  assert(leaf);
  put('domiro.project.json',{...project,cameras:[{...lens,eye:[0,0,128]}]});
  const far=pack(dirs.far);
  put('domiro.project.json',{...project,cameras:[{...lens,cullMask:2}]});
  const cut=pack(dirs.cut);
  put('domiro.project.json',project);
  put('card.material.json',material);
  const eager=pack(dirs.eager);
  rmSync(source,{recursive:true}); // Successful rendering must never reopen author files.
  const manifest=(dir:string)=>join(dir,'app.manifest.json');
  if (player) {
    const admission=Bun.spawnSync([resolve(player),'--check-manifest',manifest(dirs.camera)]);
    assert.equal(admission.exitCode,0,admission.stderr.toString());
    assert.equal(JSON.parse(admission.stdout.toString()).textureResidency,1);
  }
  for (const backend of backends) {
    const run=(resident:string)=> Bun.spawnSync([resolve(probe),resident,far,cut,eager,backend]);
    const positive=run(camera);
    assert.equal(positive.exitCode,0,`${positive.stdout}\n${positive.stderr}`);
    console.log(positive.stdout.toString().trim());
    if (player) {
      const stock=(dir:string,label:string)=>{
        const output=join(work,`${backend}-${label}.tga`);
        const r=Bun.spawnSync([resolve(player),'--render-manifest',manifest(dir),'--output',output,
          '--backend','gpu','--gpu-backend',backend]);
        assert.equal(r.exitCode,0,r.stderr.toString());
        assert.match(r.stderr.toString(),new RegExp(`^backend=${backend}$`,'m'));
        assert.match(r.stderr.toString(),/^known_software=no$/m);
        return readFileSync(output);
      };
      assert.notDeepEqual(stock(dirs.camera,'resident-first'),stock(dirs.eager,'ordinary-first'),
        'stock offscreen Player did not start resident texture coarse');
      console.log(`${backend}: stock Player capability and source-free cold frame passed`);
    }
    const tampered=Buffer.from(tga); tampered[18]^=1;
    writeFileSync(join(dirs.camera,leaf),tampered);
    const bad=run(camera);
    assert.notEqual(bad.exitCode,0,'tampered package reached GPU');
    assert.match(bad.stderr.toString(),/camera-resident TGA SHA-256 mismatch/);
    writeFileSync(join(dirs.camera,leaf),tga);
  }
  console.log('author mask/missing texture and source-free tamper rejection passed');
} finally {
  rmSync(work,{recursive:true,force:true});
}

// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync, mkdtempSync, rmSync, writeFileSync} from 'node:fs';
import {join,resolve} from 'node:path';
import { fixtureBytes } from './fixture-bytes';
import os from 'node:os';
import {compileScenePackage} from '../cli/app-pack';

const [mode,output,...args]=process.argv.slice(2);
assert(output && (mode==='pack'||mode==='render'), 'pack OUTPUT GODOT GLSLANG | render OUTPUT PLAYER PROBE BACKEND...');
if (mode==='pack') {
  const [godot,glslang]=args; assert(godot&&glslang);
  const source=mkdtempSync(join(os.tmpdir(),'domiro-spatial-streaming-'));
  const written:string[]=[];
  const put=(name:string,bytes:string|Buffer)=>{const p=join(source,name);writeFileSync(p,bytes,{flag:'wx'});written.push(p);};
  const json=(name:string,value:unknown)=>put(name,fixtureBytes(value));
  try {
    json('domiro.project.json',{format:'domiro.project/1',application:{id:'domiro.spatial.streaming.smoke',entryScene:'lod-feedback.scene.json'},
      display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width:256,height:256}}]},
      cameras:[{id:'lens',projection:'orthographic',eye:[0,0,4],target:[0,0,0],up:[0,1,0],orthoHeight:2}],viewports:[{id:'view',camera:'lens'}]});
    json('lod-feedback.scene.json',{format:'domiro.scene/1',instances:[{id:'wall',model:'lod-feedback.model.json'}]});
    json('lod-feedback.model.json',{format:'domiro.model/1',meshes:['lod-feedback.mesh']});
    json('lod-feedback.mesh',{format:'domiro.mesh/1',vertices:[[-1,-1],[1,-1],[1,1],[-1,1]].map(([x,y],i)=>({id:`p${i}`,position:[x,y,0]})),
      faces:[{id:'card',material:'lod-feedback.material.json',corners:[[0,1],[1,1],[1,0],[0,0]].map((uv,i)=>({vertex:`p${i}`,uv,normal:[0,0,1]}))}]});
    const n=512,texture=Buffer.alloc(18+4*n*n);texture[2]=2;texture.writeUInt16LE(n,12);texture.writeUInt16LE(n,14);texture[16]=32;texture[17]=0x28;
    for(let y=0;y<n;++y)for(let x=0;x<n;++x){const o=18+4*(y*n+x),v=((x>>1)^(y>>1))&1?255:0;texture[o]=texture[o+1]=texture[o+2]=v;texture[o+3]=255;}
    put('lod-feedback.tga',texture);
    const mat='lod-feedback.material.json';
    const shader=(feedback:boolean)=>`shader_type spatial;
render_mode unshaded, cull_disabled;
uniform sampler2D pattern : source_color, filter_nearest, repeat_enable;
uniform float zoom=1.0;
void fragment() {
  vec2 sample_uv=vec2(0.125)+UV/zoom;
  ${feedback?'STREAMING_LOD = zoom > 1.0 ? 3.0 : 32.0;':''}
  ALBEDO=texture(pattern,sample_uv).rgb;
}
`;
    for (const suffix of ['gdshader','shader','control']) {
      const sourceFile=`lod-feedback-${suffix}.${suffix==='control'?'shader':suffix}`;
      put(sourceFile,shader(suffix!=='control'));
      const material=(stream:boolean)=>({format:'domiro.material/1',shader:sourceFile,
        uniforms:{pattern:stream?{texture:'lod-feedback.tga',residency:'camera'}:'lod-feedback.tga'}});
      if (suffix==='gdshader') {
        json(mat,material(false));
        assert.throws(()=>compileScenePackage(source,{shaderTools:{godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)}}),/STREAMING_LOD requires/);
      }
      if(!written.includes(join(source,mat)))json(mat,material(suffix!=='control'));
      else writeFileSync(join(source,mat),JSON.stringify(material(suffix!=='control')));
      const {files}=compileScenePackage(source,{shaderTools:{godotDirectory:resolve(godot),glslangDirectory:resolve(glslang)}});
      const dest=join(output,suffix);mkdirSync(dest,{recursive:true});
      for(const [name,bytes] of files){
        assert(!/\.(?:gdshader|shader|gdshaderinc)$/.test(name));writeFileSync(join(dest,name),bytes,{flag:'wx'});
      }
    }
  } finally {rmSync(source,{recursive:true,force:true});}
  console.log('both suffixes + non-writer packaged; temporary author project removed');
} else {
  const [player,probe,...backends]=args;assert(player&&probe&&backends.length);
  const control=join(resolve(output),'control','app.manifest.json');
  const frames=mkdtempSync(join(resolve(output),'frames-'));
  try {
    for(const backend of backends) for(const suffix of ['gdshader','shader']){
      const p=join(resolve(output),suffix,'app.manifest.json');
      const frame=join(frames,`${suffix}-${backend}-stock.tga`);
      const stock=Bun.spawnSync([resolve(player),'--render-manifest',p,'--output',frame,'--backend','gpu','--gpu-backend',backend]);
      assert.equal(stock.exitCode,0,stock.stderr.toString()); assert.match(stock.stderr.toString(),/^known_software=no$/m);
      const proof=Bun.spawnSync([resolve(probe),p,control,backend]);
      assert.equal(proof.exitCode,0,`${proof.stdout}\n${proof.stderr}`);console.log(`${suffix} ${proof.stdout.toString().trim()}`);
    }
  } finally {rmSync(frames,{recursive:true,force:true});}
}

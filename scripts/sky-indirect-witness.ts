// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {mkdirSync, readFileSync, writeFileSync} from 'node:fs';
import {dirname, join} from 'node:path';
import { fixtureBytes } from './fixture-bytes';
import {compileScenePackage} from '../cli/app-pack';
import type {ShaderToolOptions} from '../cli/render-shader';

const width=192, height=96;
const srgb=(x:number)=>Math.round(255*(x<.0031308 ? 12.92*Math.max(x,0) : 1.055*Math.min(1,x)**(1/2.4)-.055));
const v=(values:number[])=>values.map(n=>n.toFixed(5)).join(',');
const describe=(base:string,value:unknown)=>writeFileSync(base,fixtureBytes(value));

// Returns a verifier to call only after the caller has removed the author directory.
export function prepareIndirectWitness(source:string, root:string, player:string, shaderTools:ShaderToolOptions) {
  for (const [file,r] of [['east.tga',230],['west.tga',25]] as const) {
    const data=Buffer.alloc(22);
    data[2]=2;data.writeUInt16LE(1,12);data.writeUInt16LE(1,14);data[16]=32;data[17]=0x28;
    data.set([255,128,r,255],18);
    writeFileSync(join(source,file),data);
  }
  const bent=`shader_type spatial;
render_mode specular_disabled;
uniform sampler2D bendTex : filter_nearest, repeat_disable;
void fragment() { ALBEDO=vec3(0.5); SPECULAR=0.0; BENT_NORMAL_MAP=texture(bendTex,UV).rgb; }`;
  const ao=`shader_type spatial;
render_mode specular_disabled;
uniform float amount = 1.0;
uniform float directWeight = 0.0;
void fragment() { ALBEDO=vec3(0.5); SPECULAR=0.0; EMISSION=vec3(0.0,0.0625,0.0); AO=amount; AO_LIGHT_AFFECT=directWeight; }`;
  const overrides=`shader_type spatial;
render_mode specular_disabled, diffuse_toon;
uniform vec4 mainFill;
uniform vec4 gloss;
uniform float metal;
uniform float gain = 1.0;
void fragment() {
  ALBEDO=vec3(0.5); SPECULAR=1.0; METALLIC=metal; ROUGHNESS=0.0;
  IRRADIANCE=vec4(mainFill.rgb * gain, mainFill.a);
  RADIANCE=vec4(gloss.rgb * gain, gloss.a);
}`;
  const noOcclusion=overrides.replace('diffuse_toon;', 'diffuse_toon, specular_occlusion_disabled;');
  for(const [name,code] of [['bent',bent],['ao',ao],['override',overrides],['no-occlusion',noOcclusion]] as const)
    for (const suffix of ['gdshader','shader']) writeFileSync(join(source,`${name}.${suffix}`),code);
  for(const direction of [1,-1])writeFileSync(join(source,`bent-sky-${direction}.gdshader`),
    `shader_type sky;
void sky() { COLOR = vec3(0.35 ${direction > 0 ? '+' : '-'} 0.32 * EYEDIR.x, 0.0, 0.0); }
`);
  const materials=[
    {shader:'bent',uniforms:{bendTex:'east.tga'}}, {shader:'bent',uniforms:{bendTex:'west.tga'}},
    {shader:'ao',uniforms:{amount:1,directWeight:0}}, {shader:'ao',uniforms:{amount:.25,directWeight:0}},
    {shader:'ao',uniforms:{amount:.25,directWeight:1}}, {shader:'ao',uniforms:{amount:.25,directWeight:.5}},
    {shader:'override',uniforms:{mainFill:[.6,0,0,.5],gloss:[0,1,0,0],metal:0}},
    {shader:'override',uniforms:{mainFill:[0,0,.4,1],gloss:[1,0,0,0],metal:0}},
    {shader:'override',uniforms:{mainFill:[.5,.5,.5,1],gloss:[0,.6,0,.5],metal:1}},
    {shader:'override',uniforms:{mainFill:[.5,.5,.5,1],gloss:[.4,0,0,1],metal:1}},
    {shader:'override',uniforms:{mainFill:[.5,.5,.5,1],gloss:[1,1,1,0],metal:1}},
    {shader:'override',uniforms:{mainFill:[4,0,0,1],gloss:[0,0,0,0],metal:0}},
    {shader:'override',uniforms:{mainFill:[0,0,0,0],gloss:[.4,0,0,1],metal:1}},
    {shader:'no-occlusion',uniforms:{mainFill:[0,0,0,0],gloss:[.4,0,0,1],metal:1}},
    {shader:'override',uniforms:{mainFill:[1,1,1,0],gloss:[0,0,0,0],metal:0}},
  ];
  const centers=materials.map((_,i)=>[(-2.25+.9*(i%6)),i<6?.50:i<12?-.50:-1.12] as const);
  const corners=[[-.32,-.25],[-.32,.25],[.32,.25],[.32,-.25]];
  const uv=[[0,1],[0,0],[1,0],[1,1]];
  const vertices=centers.flatMap(([x,y],i)=>corners.map(([u,w],j)=>({id:`c${i}v${j}`,position:[x+u!,y+w!,0]})));
  describe(join(source,'indirect.mesh'),{format:'domiro.mesh/1',vertices,faces:centers.map((_,i)=>({id:`face${i}`,material:`indirect-${i}.material.json`,
    corners:uv.map((p,j)=>({uv:p,vertex:`c${i}v${j}`,normal:[0,0,1]}))}))});
  describe(join(source,'indirect.model.json'),{format:'domiro.model/1',meshes:['indirect.mesh']});
  const project={format:'domiro.project/1',application:{id:'domiro.conformance.indirect-inputs',entryScene:'indirect.scene.json'},
    display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
    viewports:[{id:'view',camera:'cam'}]};
  const camera={id:'cam',projection:'orthographic',eye:[0,0,12],target:[0,0,0],up:[0,1,0],orthoHeight:3};
  const views=[{name:'east',sky:1,exposure:1,gain:1},{name:'west',sky:-1,exposure:1,gain:1},
    {name:'east-disabled',sky:1,exposure:1,gain:1},{name:'no-sky',sky:0,exposure:1,gain:1},
    {name:'no-sky-alias',sky:0,exposure:1,gain:1},{name:'no-sky-zero-weight',sky:0,exposure:1,gain:1},
    {name:'hdr-quarter',sky:0,exposure:.25,gain:1},{name:'linear-quarter',sky:0,exposure:1,gain:.25}];
  const packed=views.map(({name,sky,exposure,gain})=>{
    for(const [i,m] of materials.entries()){
      const alternate = (m.shader==='no-occlusion') !== (name==='no-sky-alias');
      const inactiveChange = name==='no-sky-zero-weight'
        ? i===10 ? {gloss:[.125,.5,.25,0]} : i===14 ? {mainFill:[.25,2,.125,0]} : {} : {};
      describe(join(source,`indirect-${i}.material.json`),{
        format:'domiro.material/1',shader:`${m.shader}.${alternate?'shader':'gdshader'}`,
        uniforms:{...m.uniforms,...inactiveChange,...(i===11?{gain}:{})},
      });
    }
    describe(join(source,'domiro.project.json'),{...project,cameras:[{...camera,...(exposure===1?{}:{exposure})}],
      ...(name==='east-disabled'?{environment:{ambient:{enabled:false}}}:{})});
    describe(join(source,'indirect.scene.json'),{format:'domiro.scene/1',instances:[{id:'cards',model:'indirect.model.json'}],
      lights:[{id:'key',type:'directional',direction:[0,0,1],color:[0,0,1],intensity:.25}],
      ...(sky?{environment:{sky:{shader:`bent-sky-${sky}.gdshader`}}}:{})});
    const build=compileScenePackage(source,{shaderTools});
    const out=join(root,`indirect-${name}`);
    for(const [file,bytes] of build.files){const p=join(out,file);mkdirSync(dirname(p),{recursive:true});writeFileSync(p,bytes);}
    const manifest=join(out,'app.manifest.json');
    return {name,manifest,output:join(out,'frame.tga')};
  });
  return () => {
    const jobs=packed.map(row=>({...row,backend:'vulkan'}));
    if (process.platform==='win32' && process.env.DOMIRO_TEST_SPATIAL_INDIRECT_WGL==='1') {
      const noSky=packed.find(row=>row.name==='no-sky')!;
      jobs.push({...noSky, name:'no-sky-wgl', output:join(dirname(noSky.output),'wgl.tga'), backend:'opengl'});
    }
    const frames=new Map<string,Buffer>();
    const byView=Object.fromEntries(jobs.map(({name,manifest,output,backend})=>{
      const result=Bun.spawnSync([player,'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,'--output',output],{timeout:40_000});
      const stderr=result.stderr.toString();
      assert.equal(result.exitCode,0,stderr);assert.match(stderr,new RegExp(`^backend=${backend}\\s*$`,'m'));
      assert.match(stderr,/^known_software=no\s*$/m);
      const data=readFileSync(output);
      frames.set(name,data);
      assert.equal(data.readUInt16LE(12),width);assert.equal(data.readUInt16LE(14),height);assert.equal(data[16],32);
      const samples=centers.map(([wx,wy])=>{
        const x=Math.round(width/2+32*wx),y=Math.round(height/2-32*wy),row=data[17]!&32 ? y : height-1-y;
        const p=18+data[0]!+4*(row*width+x);
        return [data[p+2]!,data[p+1]!,data[p]!,data[p+3]!];
      });
      console.log(JSON.stringify({indirect:name,device:stderr.trim(),samples}));
      return [name,samples];
    }));
    const east=byView.east!, west=byView.west!, dark=byView['no-sky']!;
    assert.deepEqual(frames.get('no-sky-alias'),frames.get('no-sky'),'same shader bytes under both suffixes');
    assert.deepEqual(frames.get('no-sky-zero-weight'),frames.get('no-sky'),'changing zero-weight override RGB must leave every output byte unchanged');
    assert.deepEqual(byView['east-disabled'],dark,'disabling ambient restores no-sky materials without disabling the visible sky');
    const skyPixel=(frame:Buffer) => {
      const p=18+frame[0]!+(frame[17]!&32 ? 0 : (height-1)*width*4);
      return frame.subarray(p,p+4);
    };
    assert.deepEqual(skyPixel(frames.get('east-disabled')!),skyPixel(frames.get('east')!),'disabling ambient leaves sky background unchanged');
    assert.equal(skyPixel(frames.get('east')!)[3],255);
    assert.equal(skyPixel(frames.get('no-sky')!)[3],0);
    const near=(p:number[],linear:number[],label:string,tolerance=2)=>
      assert(p.every((c,i)=>Math.abs(c-(i===3?255:srgb(linear[i]!)))<=tolerance),`${label}: read ${p}, expected ${v(linear)}`);
    // Cosine integral of linear sky f(d)=.35+.32*d.x is .35+.32*2/3*N.x.
    for (const view of [east,west,dark]) {
      assert(view.every(rgba=>rgba[3]===255),'indirect lighting must not change opacity');
      assert.deepEqual(view.slice(0,2).map(rgba=>rgba[2]),[99,99],'bent normals must not change blue direct light');
    }
    const nx=2*230/255-1;
    for(const [a,b] of [[east[0]!,west[1]!],[west[0]!,east[1]!]])
      assert(a!.every((value,i)=>Math.abs(value-b![i]!)<=1),'reversing sky and bent map reverses the receiver response');
    near(east[0]!,[.5*(.35+.32*2/3*nx),0,.125],'encoded tangent +X from real TGA',3);
    near(east[1]!,[.5*(.35-.32*2/3*nx),0,.125],'encoded tangent -X from real TGA',3);
    for(const [i,factor] of [[2,1],[3,1],[4,.25],[5,.625]]) {
      near(east[i!]!,[.175*(i===2?1:.25),.0625,.125*factor!],`AO controls ${i}`,3);
      near(dark[i!]!,[0,.0625,.125*factor!],`direct-only AO controls ${i}`);
      assert.equal(east[i!]![1],srgb(.0625),'AO must not attenuate emission');
      assert.equal(dark[i!]![1],srgb(.0625),'direct AO must not attenuate emission');
    }
    for (const p of [dark[0]!,dark[1]!])near(p,[0,0,.125],'bent direction leaves direct and alpha unchanged');
    near(dark[6]!,[.15,0,.125],'no-sky computed irradiance half-weight');
    near(dark[7]!,[0,0,.325],'no-sky second material full override');
    near(dark[8]!,[0,.3,0],'no-sky computed radiance half-weight');
    near(dark[9]!,[.4,0,0],'no-sky second metal full override');
    near(dark[10]!,[0,0,0],'radiance alpha=0 remains identity');
    near(dark[12]!,[0,0,0],'default specular occlusion with black ambient');
    near(dark[13]!,[.4,0,0],'specular_occlusion_disabled retains intentional radiance with black ambient');
    const wgl=byView['no-sky-wgl'];
    if (wgl) {
      assert.deepEqual(frames.get('no-sky-wgl'),frames.get('no-sky'),'no-sky Vulkan and WGL surfaces must be byte-identical');
      near(wgl[6]!,[.15,0,.125],'WGL computed irradiance');
      near(wgl[12]!,[0,0,0],'WGL default specular occlusion with black ambient');
      near(wgl[13]!,[.4,0,0],'WGL specular_occlusion_disabled with black ambient');
    }
    const hdr=byView['hdr-quarter']![11]!, ldr=byView['linear-quarter']![11]!;
    near(hdr,[.5,0,.03125],'HDR override is preserved until camera exposure');
    near(ldr,[.5,0,.125],'linear quarter-scaled author control');
    assert.equal(hdr[0],ldr[0],'quarter exposure reaches the same red as quarter author energy');
  };
}

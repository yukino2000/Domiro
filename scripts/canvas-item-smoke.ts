// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {cpSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [player, godotDirectory, glslangDirectory, renderer] = process.argv.slice(2);
assert(process.platform==='win32' && player && godotDirectory && glslangDirectory,
  'usage: bun scripts/canvas-item-smoke.ts PLAYER GODOT_TOOL_DIR GLSLANG_TOOL_DIR [RENDERER]');
const root=mkdtempSync(join(tmpdir(),'domiro-canvas-host-'));
const fixture=resolve(import.meta.dir,'../examples/canvas-item-canvas');
const source=join(root,'source');
const tools={shaderTools:{godotDirectory:resolve(godotDirectory),glslangDirectory:resolve(glslangDirectory)}};
const run=(args:string[], reject?:RegExp)=>{
  const p=Bun.spawnSync(args,{timeout:45_000});
  const error=p.stderr.toString();
  if(reject) {assert.notEqual(p.exitCode,0);assert.match(error,reject);}
  else assert.equal(p.exitCode,0,`${args.join(' ')}\n${error}`);
  return p;
};
try {
  cpSync(fixture,source,{recursive:true});
  const auth=join(source,'domiro.project.json'), raw=readFileSync(auth,'utf8');
  const pack=(variant:string, setup:(doc:any)=>void)=>{
    const doc=JSON.parse(raw);setup(doc);writeFileSync(auth,JSON.stringify(doc));
    const {files}=compileScenePackage(source,tools);
    const app=join(root,variant);mkdirSync(app);
    for(const [name,data] of files) {const path=join(app,name);mkdirSync(dirname(path),{recursive:true});writeFileSync(path,data);}
    return app;
  };
  const a=pack('gdshader',()=>{});
  writeFileSync(join(source,'wave.shader'),readFileSync(join(source,'wave.gdshader')));
  const b=pack('shader',(doc)=>{
    doc.canvasItems[0].shader='wave.shader';doc.ui.panels[0].canvasShaders.surface.shader='wave.shader';
  });
  const control=pack('without-quad',(doc)=>{
    delete doc.canvasItems;doc.propertyClips[0].tracks.shift();
  });
  const dimmed=pack('changed-global',doc=>{doc.shaderGlobals.canvas_gain.value=.5;});
  const withoutNodeShader=(doc:any)=>{
    delete doc.ui.panels[0].canvasShaders;
    doc.propertyClips[0].tracks.pop();
  };
  const quads=pack('quad-only',withoutNodeShader);
  const wave=readFileSync(join(source,'wave.gdshader'),'utf8');
  writeFileSync(join(source,'clock.gdshader'),wave.replace('COLOR.rgb *= canvas_gain;',
    'if (FRAGCOORD.x < 34.0 || FRAGCOORD.y < 124.0) discard;\n    COLOR.rgb *= canvas_gain * (0.55 + 0.45 * sin(TIME * 9.0));'));
  const timed=pack('wgl-run',doc=>{
    withoutNodeShader(doc);
    doc.canvasItems.push({...doc.canvasItems[0],id:'clock',shader:'clock.gdshader',rect:[25,110,100,80],clip:[25,110,97,78]});
  });
  const authoredLight=readFileSync(join(source,'light.gdshader'),'utf8');
  writeFileSync(join(source,'unlit-control.gdshader'),authoredLight.replace('render_mode blend_mix;', 'render_mode unshaded;'));
  writeFileSync(join(source,'light-only.gdshader'),authoredLight.replace('render_mode blend_mix;', 'render_mode light_only;'));
  writeFileSync(join(source,'default-light.gdshader'),`shader_type canvas_item;
global uniform float canvas_gain;
void fragment() { COLOR = vec4(0.08 * canvas_gain, 0.12, 0.16, 1.0); }
`);
  const lightScene=(doc:any, shader='light.gdshader')=>{
    delete doc.ui.panels[0].canvasShaders;
    delete doc.propertyClips;
    doc.presentation.bindings=doc.presentation.bindings.filter((row:any)=>row.op!=='property.play');
    doc.canvasItems=[
      {id:'directional-target',shader,rect:[24,20,84,80],transform:[1,.1,.12,1,0,0],clip:[25,25,80,73],
        lightMask:1,uniforms:{gain:.5}},
      {id:'point-target',shader,rect:[136,20,98,84],transform:[1,-.1,.15,1,0,0],clip:[148,20,84,80],
        lightMask:2,uniforms:{gain:.8}},
      {id:'masked-control',shader,rect:[250,25,72,63],lightMask:0},
    ];
    doc.canvasLights=[
      {id:'cookie',kind:'point',position:[179,56],size:[56,48],texture:'tiles.tga',height:28,
        mask:2,blend:'mix',energy:.9,color:[.9,.7,1,1]},
      {id:'key',kind:'directional',direction:[2,0],height:.4,mask:1,blend:'add',energy:.8,color:[.7,.4,.2,1]},
    ];
  };
  const lit=pack('lit',doc=>lightScene(doc));
  const noLight=pack('lit-control',doc=>{lightScene(doc);delete doc.canvasLights;});
  const unlit=pack('lit-unshaded',doc=>lightScene(doc,'unlit-control.gdshader'));
  const lightOnly=pack('light-only',doc=>lightScene(doc,'light-only.gdshader'));
  const litChanged=pack('lit-changed',doc=>{
    lightScene(doc);
    doc.canvasLights[1].direction=[-2,0];
    doc.canvasLights[0].position=[185,56];
    doc.canvasItems[1].uniforms.gain=.2;
  });
  const defaultLight=pack('default-light',doc=>{
    lightScene(doc,'default-light.gdshader');
    for(const item of doc.canvasItems) delete item.uniforms;
  });
  assert.throws(()=>pack('invalid-light',doc=>{
    lightScene(doc);doc.canvasLights[1].direction=[0,0];
  }),/invalid canvas light vector/);
  const occlusionProject=(doc:any)=>{
    withoutNodeShader(doc);
    doc.canvasProjection={origin:[10,10],zoom:2};
    const shader='occlusion.gdshader';
    doc.canvasItems=[
      {id:'swatch',shader,rect:[20,20,78,53],clip:[20,20,154,104],lightMask:1},
      {id:'second',shader,rect:[120,20,54,50],lightMask:2},
      {id:'sdf',shader,rect:[20,90,80,45],lightMask:0,uniforms:{sdf_view:true}},
      {id:'vertex-cookie',shader,rect:[205,20,20,20],lightMask:4,uniforms:{vertex_cookie:true}},
    ];
    doc.canvasLights=[
      {id:'key',kind:'point',position:[25,35],size:[160,120],color:[.5,.1,.1,1],shadowMask:1,shadowColor:[.3,.3,.3,1]},
      {id:'other',kind:'directional',direction:[-1,0],mask:2,color:[.1,.1,.5,1],shadowMask:2},
      {id:'shifted',kind:'point',position:[226,30],size:[12,40],mask:4,color:[.6,.1,.1,1]},
    ];
    doc.canvasOccluders=[
      {id:'barrier',position:[42,25],points:[[0,0],[8,0],[8,24],[0,24]],mask:1,sdf:false},
      {id:'hole-shape',position:[44,104],points:[[0,0],[26,0],[26,19],[0,19]],mask:0},
    ];
    doc.propertyClips[0].tracks=[
      {target:{canvasOccluder:'barrier',property:'position'},keys:[{time:0,value:[0,0]},{time:.35,value:[0,55]}]},
      {target:{canvasLight:'key',property:'position'},keys:[{time:0,value:[0,0]},{time:.35,value:[7,0]}]},
      {target:{canvasOccluder:'hole-shape',property:'enabled'},keys:[{time:0,value:true},{time:.35,value:false}]},
    ];
    delete doc.shaderGlobals;
  };
  const occlusion=pack('occlusion',occlusionProject);
  const sculpted=pack('sculpted',doc=>{occlusionProject(doc);doc.canvasItems[0].uniforms={shadow_offset:100};});
  const unshiftedCookie=pack('unshifted-cookie',doc=>{
    occlusionProject(doc);delete doc.canvasItems[3].uniforms;
  });
  writeFileSync(join(source,'canvas-maps.gdshader'),`shader_type canvas_item;
render_mode unshaded;
void fragment() {
    vec2 tap=vec2(0.25);
    COLOR=vec4(texture(NORMAL_TEXTURE,tap).r,texture(SPECULAR_SHININESS_TEXTURE,tap).g,SPECULAR_SHININESS.r,1.0);
}
`);
  const mapped=pack('canvas-maps',doc=>{
    occlusionProject(doc);
    doc.canvasItems[2].shader='canvas-maps.gdshader';
    delete doc.canvasItems[2].uniforms;
    doc.canvasItems[2].normalTexture='tiles.tga';
    doc.canvasItems[2].specularTexture='tiles.tga';
    doc.canvasItems[2].specularShininess=[.5,1,1,1];
  });
  const modes=['add','sub','mul','premul_alpha','disabled'] as const;
  for(const mode of modes)
    writeFileSync(join(source,`blend-${mode}.gdshader`),`shader_type canvas_item;
render_mode unshaded, blend_${mode};
uniform vec4 tint;
void fragment() { COLOR=tint; }
`);
  assert.throws(()=>pack('invalid-panel-blend',doc=>{
    doc.ui.panels[0].canvasShaders.surface.shader='blend-add.gdshader';
  }),/canvas destination blend requires the primary viewport/);
  const blendProject=(doc:any)=>{
    withoutNodeShader(doc);
    delete doc.shaderGlobals;
    delete doc.propertyClips;
    doc.presentation.bindings=doc.presentation.bindings.filter((row:any)=>row.op!=='property.play');
    doc.canvasItems=[
      {id:'backdrop',shader:'blend-disabled.gdshader',rect:[10,110,200,35],uniforms:{tint:[.4,.5,.6,.8]}},
      ...modes.map((mode,i)=>({id:`blend-${mode}`,shader:`blend-${mode}.gdshader`,
        rect:[20+30*i,110,24,35],clip:[20+30*i,120,24,10],uniforms:{tint:[.2,.4,.6,.5]}})),
      {id:'erase',shader:'blend-disabled.gdshader',rect:[178,120,20,10],uniforms:{tint:[.4,.2,.8,0]}},
    ];
  };
  const blends=pack('canvas-blends',blendProject);
  writeFileSync(join(source,'blend-reader.gdshader'),`shader_type canvas_item;
render_mode unshaded;
uniform sampler2D view_color : hint_screen_texture, filter_nearest, repeat_disable;
void fragment() { COLOR = vec4(texture(view_color,vec2(30.5,125.5)*SCREEN_PIXEL_SIZE).rgb,1.0); }
`);
  const blendsScreen=pack('canvas-blends-screen',doc=>{
    blendProject(doc);
    doc.canvasItems.push(
      {id:'before-second-blend',shader:'blend-reader.gdshader',rect:[230,120,20,10]},
      {id:'after-snapshot',shader:'blend-disabled.gdshader',rect:[20,120,24,10],uniforms:{tint:[.8,.1,.1,1.0]}},
      {id:'after-second-blend',shader:'blend-reader.gdshader',rect:[260,120,20,10]},
    );
  });
  const topologyShader=(mode:string)=>`shader_type canvas_item;
render_mode unshaded${mode?', '+mode:''};
void vertex() {
    COLOR = vec4(0.1,float(VERTEX_ID == 2),0.2,1.0);
    COLOR.r += (INSTANCE_CUSTOM.x+CUSTOM0.x+CUSTOM1.x+float(INSTANCE_ID))*0.5;
    ${mode==='skip_vertex_transform' ? 'VERTEX += vec2(130.0, 20.0);' : ''}
    ${mode==='world_vertex_coords' ? 'COLOR.r = VERTEX.x/250.0; VERTEX.y += 10.0;' : ''}
}
void fragment() {
    COLOR.b += REGION_RECT.z * 0.3;
}
`;
  for(const [name,mode] of [['indexed',''],['skip','skip_vertex_transform'],['world','world_vertex_coords']])
    writeFileSync(join(source,`${name}.gdshader`),topologyShader(mode!));
  const topology=pack('canvas-topology',doc=>{
    withoutNodeShader(doc);
    delete doc.shaderGlobals;
    delete doc.propertyClips;
    doc.presentation.bindings=doc.presentation.bindings.filter((row:any)=>row.op!=='property.play');
    doc.canvasProjection={origin:[10,10],zoom:2};
    doc.canvasItems=[
      {id:'indexed',shader:'indexed.gdshader',rect:[20,20,40,40]},
      {id:'skip',shader:'skip.gdshader',rect:[70,70,30,30]},
      {id:'world',shader:'world.gdshader',rect:[175,20,40,40],transform:[2,0,0,2,5,0]},
    ];
  });
  rmSync(source,{recursive:true});
  const images:Buffer[]=[];
  const glImages:Buffer[]=[];
  const hardwareWgl=(p: ReturnType<typeof run>)=>{
    const info=p.stderr.toString();
    assert.match(info,/backend=opengl\r?\ninterface=WGL\r?\n/);
    assert.doesNotMatch(info,/known_software=(yes|true|1)/);
  };
  for(const app of [a,b,control,dimmed,quads,timed,lit,noLight,unlit,lightOnly,litChanged,defaultLight,
    occlusion,sculpted,unshiftedCookie,mapped,blends,blendsScreen,topology]) {
    const manifest=join(app,'app.manifest.json');
    const check=JSON.parse(run([resolve(player),'--check-manifest',manifest]).stdout.toString());
    assert.equal(check.canvasItemShader,1);
    const args=[resolve(player),'--render-manifest',manifest,'--backend','gpu'];
    const file=join(app,'sample.tga');
    const result=run([...args,'--gpu-backend','vulkan','--output',file]);
    assert.match(result.stderr.toString(),/backend=vulkan/);
    images.push(readFileSync(file));
    const glFile=join(app,'export-wgl.tga');
    hardwareWgl(run([...args,'--gpu-backend','opengl','--output',glFile]));
    glImages.push(readFileSync(glFile));
  }
  assert.deepEqual(images[0],images[1], 'same unmodified source must export identically with both suffixes');
  const frame=images[0]!, base=images[2]!;
  const width=frame.readUInt16LE(12),height=frame.readUInt16LE(14);
  assert.equal(frame[16],32);
  let changed=0, outside=0;
  for(let y=0;y<height;y++) for(let x=0;x<width;x++) {
    const i=18+(y*width+x)*4;
    if(frame.subarray(i,i+4).equals(base.subarray(i,i+4))) continue;
    ++changed;
    if(x<25||x>=122||y<20||y>=98) ++outside;
  }
  assert(changed>4000 && outside===0,JSON.stringify({changed,outside,width,height}));
  const globalOffset=18+(53*width+65)*4;
  const dimmedFrame=images[3]!;
  for(let k=0;k<3;k++)
    assert(Math.abs(dimmedFrame[globalOffset+k]!-(frame[globalOffset+k]!/2))<=2,
      'reflected canvas global did not change the actual quad RGB independently');
  assert.equal(dimmedFrame[globalOffset+3],frame[globalOffset+3]);
  const pixel=(f:Buffer,x:number,y:number)=>f.subarray(18+(y*width+x)*4,22+(y*width+x)*4);
  const [glFrame,glSuffix,glBase,glDim,glQuad,glTime]=glImages as [Buffer,Buffer,Buffer,Buffer,Buffer,Buffer];
  assert.deepEqual(glFrame,glSuffix,'both authored shader suffixes must yield the same WGL pixels');
  assert.deepEqual(glFrame,glQuad,'the offline quad does not depend on any native UI shader');
  let glChanged=0,glOutside=0,withinTwo=0;
  for(let y=0;y<height;y++) for(let x=0;x<width;x++) {
    const sample=pixel(glFrame,x,y);
    if(sample.equals(pixel(glBase,x,y))) continue;
    ++glChanged;
    if(x<25||x>=122||y<20||y>=98) ++glOutside;
    if(sample.every((c,k)=>Math.abs(c-pixel(frame,x,y)[k]!)<=2)) ++withinTwo;
  }
  assert(glChanged>4000&&glOutside===0&&withinTwo>0.99*glChanged,JSON.stringify({glChanged,glOutside,withinTwo}));
  const glSolid=pixel(glFrame,65,53);
  const glMixed=pixel(glFrame,95,73);
  const glMixedBase=pixel(glBase,95,73);
  // Invert the fixture affine at this pixel center. Its four filter taps
  // include bottom-right alpha 128 and three opaque texels.
  const localX=(95.5-25-.15*(73.5-20))/.985;
  const localY=73.5-20-.1*localX;
  const tx=2*localX/100-.5, ty=2*localY/80-.5;
  const filter=(a:number,b:number,c:number,d:number)=>(a*(1-tx)+b*tx)*(1-ty)+(c*(1-tx)+d*tx)*ty;
  const alpha=Math.round(filter(255,255,255,128));
  const straight=[filter(20,20,200,220)*.8,filter(40,210,40,180)*.9,filter(240,50,30,80)];
  const remainder=255-alpha;
  const compositedAlpha=alpha+Math.round(glMixedBase[3]!*remainder/255);
  assert(Math.abs(glMixed[3]!-compositedAlpha)<=1,'fractional alpha composition');
  for(let k=0;k<3;k++){
    const expected=Math.round((255*Math.round(straight[k]!*alpha/255)+
      Math.round(glMixedBase[k]!*glMixedBase[3]!*remainder/255))/compositedAlpha);
    assert(Math.abs(glMixed[k]!-expected)<=2,`WGL filtered texture/straight-to-premul composition channel ${k}: ${glMixed[k]} != ${expected}`);
  }
  assert.deepEqual(pixel(glFrame,26,21),pixel(glBase,26,21),'transformed away pixel stays untouched');
  assert.deepEqual(pixel(glTime,32,127),pixel(glBase,32,127),'authored discard leaves the background');
  assert.deepEqual(pixel(glTime,54,120),pixel(glBase,54,120),'FRAGCOORD y uses top-left viewport coordinates');
  assert(!pixel(glTime,54,127).equals(pixel(glBase,54,127)),'neighboring non-discarded authored TIME fragment draws');
  for(let k=0;k<3;k++) assert(Math.abs(pixel(glDim,65,53)[k]!-glSolid[k]!/2)<=2,'reflected canvas global must affect WGL output');
  const report=[];
  for(const [backend,outputs] of [['vulkan',images],['opengl',glImages]] as const){
    const litPixels=outputs[6]!, controlPixels=outputs[7]!, unlitPixels=outputs[8]!,
      onlyPixels=outputs[9]!, variedPixels=outputs[10]!;
    const samples=(f:Buffer)=>[[63,53],[176,52],[199,71],[224,52],[274,53]].map(([x,y])=>[...pixel(f,x!,y!)]);
    const litSamples=samples(litPixels), controlSamples=samples(controlPixels), variedSamples=samples(variedPixels);
    assert.deepEqual(unlitPixels,controlPixels,'unshaded canvas must ignore even matched lights');
    const distance=(lhs:number[],rhs:number[])=>lhs.slice(0,3).reduce((sum,v,k)=>sum+Math.abs(v-rhs[k]!),0);
    assert(distance(litSamples[0]!,controlSamples[0]!)>50,'directional context did not produce the authored response');
    assert(distance(litSamples[1]!,controlSamples[1]!)>30,'point context did not produce the authored response');
    assert(distance(litSamples[2]!,litSamples[1]!)>30,'point light footprint should carry the real cookie/geometry variation');
    assert.deepEqual(litSamples.slice(3),controlSamples.slice(3),'point footprint and the masked item must not leak lights');
    assert(distance(variedSamples[0]!,litSamples[0]!)>50,'same shader responds to changed directional vector');
    assert(distance(variedSamples[1]!,litSamples[1]!)>30,'same shader responds to changed point position and per-target gain');
    assert.deepEqual(pixel(onlyPixels,224,52),pixel(glBase,224,52),'light_only pixels outside any light are transparent');
    assert.deepEqual(pixel(onlyPixels,274,53),pixel(glBase,274,53),'light_only mask leaves background');
    const directionalOnly=pixel(outputs[11]!,63,53);
    for(const [i,expected] of [.16*(1+.2*.8),.12*(1+.4*.8),.08*(1+.7*.8)].entries())
      assert(Math.abs(directionalOnly[i]!-Math.round(expected*255))<=1,'default directional color/energy');
    assert.equal(pixel(onlyPixels,63,53)[3],204,'light_only must multiply item alpha by authored light alpha');
    report.push({backend,litSamples,controlSamples,variedSamples,lightOnly:samples(onlyPixels)});
  }
  for(let y=20;y<100;y++) for(let x=24;x<322;x++){
    const vk=pixel(images[6]!,x,y), gl=pixel(glImages[6]!,x,y);
    // Ignore tiny affine edge coverage differences; exact interior samples are checked separately.
    if(vk[3]===gl[3]) assert(vk.every((c,k)=>Math.abs(c-gl[k]!)<=2),`light parity ${x},${y}: VK ${[...vk]} GL ${[...gl]}`);
  }
  for(const [backend,outputs] of [['vulkan',images],['opengl',glImages]] as const){
    const scene=outputs[12]!, sculpt=outputs[13]!, unshifted=outputs[14]!;
    const blocked=pixel(scene,112,50), sculpted=pixel(sculpt,112,50), isolated=pixel(scene,240,50);
    assert(blocked[1]!>95&&blocked[2]!<35&&sculpted[2]!>145,
      `authored shadow modulate and SHADOW_VERTEX geometry (${backend}, blocked ${[...blocked]}, sculpted ${[...sculpted]})`);
    assert.deepEqual(isolated,pixel(sculpt,240,50),'independent light mask unchanged');
    const maps=pixel(outputs[15]!,30,170);
    assert(maps[2]===240&&maps[1]===40&&maps[0]!>=115&&maps[0]!<=120,
      `normal/specular source channels must use real sealed texels: ${backend} ${[...maps]}`);
    assert(pixel(scene,84,203)[2]!>190&&pixel(scene,55,197)[0]!>190,'contour signed distance interior/exterior');
    assert(pixel(scene,397,38)[2]!>160&&pixel(unshifted,397,38)[2]!<35,'point cookie uses post-fragment VERTEX');
    assert.deepEqual(pixel(scene,175,50),pixel(glBase,175,50),'projection retains viewport scissor');
    console.log(JSON.stringify({backend,blocked:[...blocked],sculpted:[...sculpted],isolated:[...isolated],
      sdf:[...pixel(scene,84,203)],postVertexCookie:[...pixel(scene,397,38)]}));
    const expectedBlend=[[230,179,128,255],[77,77,77,140],[92,51,20,102],[230,166,102,230],[153,102,51,128]];
    const unchangedBackdrop=pixel(outputs[16]!,13,116);
    assert(unchangedBackdrop.every((v,k)=>Math.abs(v-[153,128,102,204][k]!)<=1),'known pre-blend backdrop');
    const values=modes.map((_,i)=>[...pixel(outputs[16]!,30+30*i,125)]);
    for(const [i,value] of values.entries()) {
      assert(value.every((v,k)=>Math.abs(v-expectedBlend[i]![k]!)<=1),`${backend} ${modes[i]} produced ${value}`);
      assert.deepEqual(pixel(outputs[16]!,30+30*i,116),unchangedBackdrop,'destination blend must not ignore the scissor');
    }
    assert.deepEqual(pixel(outputs[16]!,215,125),pixel(glBase,215,125),'destination blends must not change unrelated pixels');
    assert.deepEqual([...pixel(outputs[16]!,190,125)],[204,51,102,0],'disabled writes true zero-alpha attachment pixels');
    const screen1=pixel(outputs[17]!,240,125),screen2=pixel(outputs[17]!,270,125);
    assert.deepEqual([...screen1],values[0],'first reader must see actual earlier destination blend');
    assert.deepEqual(screen1,screen2,'later reader must still see the same snapshot after another blend');
    assert(pixel(outputs[17]!,30,125).every((v,k)=>Math.abs(v-[26,26,204,255][k]!)<=1),
      'intermediate edit changed the actual attachment');
    console.log(JSON.stringify({backend,canvasBlend:values,screenSnapshot:[...screen1],normalSpecular:[...maps]}));
    const vertices=outputs[18]!;
    const diagonal=pixel(vertices,60,60), skipped=pixel(vertices,258,30), world=pixel(vertices,360,44);
    assert(diagonal[0]!>=126&&diagonal[0]!<=129&&diagonal[1]!>=126&&diagonal[1]!<=132&&diagonal[2]!>=25&&diagonal[2]!<=26,
      `${backend} GPU ID 2 must interpolate on the upper-left to lower-right diagonal: ${[...diagonal]}`);
    assert(skipped[0]!>=126&&skipped[0]!<=129,'skip mode must still apply the actual main canvas projection');
    assert.deepEqual(pixel(vertices,149,134),pixel(glBase,149,134),'skip mode must not apply the authored model placement');
    assert(world[2]!>=193&&world[2]!<=196,`world mode must expose model-space displacement before authored vertex: ${[...world]}`);
    assert.deepEqual(pixel(vertices,360,30),pixel(glBase,360,30),'world-mode y displacement is applied exactly once');
  }
  console.log(JSON.stringify({authoredCanvasLight:report}));
  const manifest=join(quads,'app.manifest.json');
  const inventory=JSON.parse(readFileSync(manifest,'utf8')).shaderPrograms;
  const artifact=join(quads,inventory.programs[0]);
  const signed=readFileSync(artifact,'utf8');
  const tampered=signed.replace(/(stage gl fragment 0 )([0-9a-f])/,(_m,prefix,d)=>prefix+(d==='0'?'1':'0'));
  assert.notEqual(signed,tampered);
  writeFileSync(artifact,tampered);
  run([resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend','opengl','--output',join(root,'tampered.tga')],/shader program SHA-256 mismatch/i);
  writeFileSync(artifact,signed);
  console.log(JSON.stringify({glChanged,glOutside,withinTwo,glSolid:[...glSolid],glMixed:[...glMixed],integrityRejected:true}));
  console.log(JSON.stringify({deterministicSuffixes:true,changed,outside,width,height,sourceFree:true}));
  if(renderer) {
    for(const [app,expectedVk,expectedGl] of [
      [a,frame,glFrame],[lit,images[6]!,glImages[6]!],[occlusion,images[12]!,glImages[12]!],
      [mapped,images[15]!,glImages[15]!],[blendsScreen,images[17]!,glImages[17]!],[topology,images[18]!,glImages[18]!],
    ] as const) {
      const image=join(root,'renderer.tga');
      for(const [backend,expected] of [['vulkan',expectedVk],['opengl',expectedGl]] as const){
        const result=run([resolve(renderer),'--gpu','--scene','--gpu-backend',backend,join(app,'scene.render'),image,String(width),String(height)]);
        if (backend==='opengl') hardwareWgl(result);
        assert.deepEqual(readFileSync(image),expected,`standalone ${backend} renderer and Player export differ`);
      }
    }
    console.log('standaloneRendererMatchesPlayer=true');
  }
  process.stdout.write(run(['python',resolve(import.meta.dir,'canvas-item-native-smoke.py'),resolve(player),a]).stdout);
  process.stdout.write(run(['python',resolve(import.meta.dir,'canvas-item-native-smoke.py'),resolve(player),timed,'opengl']).stdout);
  process.stdout.write(run(['python',resolve(import.meta.dir,'canvas-item-native-smoke.py'),resolve(player),a,'node-requires-vulkan']).stdout);
  for(const backend of ['vulkan','opengl'])
    process.stdout.write(run(['python',resolve(import.meta.dir,'canvas-item-native-smoke.py'),resolve(player),
      occlusion,backend,'occlusion']).stdout);
} finally {rmSync(root,{recursive:true,force:true}); }

// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {cpSync, mkdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';

const [probe, player, path, godotDirectory, glslangDirectory, mode] = process.argv.slice(2);
const subemitters = mode === '--subemitters';
const attractors = mode === '--attractors';
const drawModels = mode === '--draw';
const moving = mode === '--moving-source';
assert(probe && player && path && godotDirectory && glslangDirectory && (mode === undefined || subemitters || attractors || drawModels || moving),
  'usage: bun scripts/shader-particles-smoke.ts PROBE PLAYER NEW_EVIDENCE_DIR GODOT_TOOL_DIR GLSLANG_TOOL_DIR [--subemitters|--attractors|--draw|--moving-source]');
const out = resolve(path);
mkdirSync(out);
const source = join(out,'source'), app = join(out,'app');
const fogApp = join(out,'fog-app'), fogFrames = join(out,'fog-frames');
const sha256 = (x: Uint8Array | string) => createHash('sha256').update(x).digest('hex');
const opts = {shaderTools: {godotDirectory: resolve(godotDirectory), glslangDirectory: resolve(glslangDirectory)}};

const fixture = moving ? 'shader-particle-source' : drawModels ? 'shader-particle-draw' : subemitters ? 'shader-particle-subemitters' :
  attractors ? 'shader-particle-attractors' : 'shader-particles';
cpSync(resolve(import.meta.dir,'../examples',fixture),source,{recursive:true});
try {
  if (!subemitters && !drawModels && !moving) {
    const authored = join(source,attractors ? 'force.gdshader' : 'rising.shader');
    const valid = readFileSync(authored,'utf8');
    try {
      writeFileSync(authored,'shader_type spatial;\nrender_mode unshaded;\nvoid fragment() { ALBEDO = vec3(1.0); }');
      assert.throws(() => compileScenePackage(source,opts),/expected shader_type particles/i);
      writeFileSync(authored,'shader_type particles;\nvoid start() { VELOCITY += ATTRACTOR_FORCE; }');
      assert.throws(() => compileScenePackage(source,opts),/ATTRACTOR_FORCE/);
    } finally {
      writeFileSync(authored,valid);
    }
  }
  const scenePath = join(source,moving?'mouth.scene.json':'emitters.scene.json'), authoredScene = readFileSync(scenePath,'utf8');
  try {
    const scene = JSON.parse(authoredScene);
    if (subemitters) {
      const find = (id: string) => scene.particles.find((p: {id: string}) => p.id === id);
      find('parent').subEmitter = 'missing';
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/unknown particle subEmitter/);
      find('parent').subEmitter = 'child';
      find('child').emitting = true;
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/requires emitting:false/);
      find('child').emitting = false;
      find('grandchild').subEmitter = 'child';
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/particle subEmitter cycle/);
    } else if (attractors) {
      const fields = scene.particles.find((p: {id: string}) => p.id === 'sphere').attractors;
      const field = fields[0];
      field.shape = 'vector_field';
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/only sphere and box/);
      field.shape = 'sphere';
      field.attenuation = -1;
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/attractors\[0\]\.attenuation/);
      field.attenuation = 2;
      fields.push(...Array(32).fill(field));
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/at most 32|up to 32/);
    } else if (drawModels) {
      const draw = scene.particles[0].draw;
      draw.image = 'stripes.tga';
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/exactly one image, model, or mesh path/);
      delete draw.image;
      const emitter = scene.particles.find((p: {id:string})=>p.id==='curve');
      emitter.trail.length = 1/60;
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/trail\.length/);
    } else if (moving) {
      const attached = scene.particles[0].source;
      attached.instance = 'missing';
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/expected a deformable scene mesh occurrence/);
      attached.instance = 'mouth';
      attached.joint = 'missing';
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/unknown source joint/);
    } else {
      const collider = scene.particles.find((p: {id: string}) => p.id === 'sphere').colliders[0];
      collider.shape = 'sdf';
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/only sphere and box/);
      collider.shape = 'sphere';
      collider.scale = [-1,1,1];
      writeFileSync(scenePath,JSON.stringify(scene));
      assert.throws(() => compileScenePackage(source,opts),/colliders\[0\]\.scale/);
    }
  } finally {
    writeFileSync(scenePath,authoredScene);
  }
  const pack = (target: string) => {
    for (const [name,content] of compileScenePackage(source,opts).files) {
      const file = join(target,name);
      mkdirSync(dirname(file),{recursive:true});
      writeFileSync(file,content,{flag:'wx'});
    }
  };
  pack(app);
  if (drawModels) {
    writeFileSync(join(source,'mist.gdshader'),`shader_type fog;
void fog() {
  DENSITY = 3.0;
  ALBEDO = vec3(1.0,0.0,0.0);
  EMISSION = vec3(0.4,0.0,0.0);
}
`);
    const scene = JSON.parse(authoredScene);
    scene.fogVolumes = [{id:'mist',shape:'box',position:[0,0,0.5],size:[4,3,1.1],shader:'mist.gdshader'}];
    writeFileSync(scenePath,JSON.stringify(scene));
    pack(fogApp);
  }
} finally {
  rmSync(source,{recursive:true,force:true});
}

const manifest = join(app,'app.manifest.json');
const manifestBytes = readFileSync(manifest);
const digest = sha256(manifestBytes);
const exact = (cmd: string[]) => {
  const r = Bun.spawnSync(cmd,{timeout:60_000});
  assert.equal(r.exitCode,0,`${cmd.join(' ')}\n${r.stderr.toString()}`);
  return r.stdout.toString();
};
const renderer = exact([resolve(probe),manifest,out,...(moving?['moving-source']:[])]);
assert.match(renderer,/^backend=vulkan$/m);
assert.match(renderer,/^known_software=no$/m);
assert.match(renderer,/^fallback_reason=\s*$/m);
let fogDigest: string | undefined;
if (drawModels) {
  const manifest = join(fogApp,'app.manifest.json');
  fogDigest = sha256(readFileSync(manifest));
  mkdirSync(fogFrames);
  const fogRenderer = exact([resolve(probe),manifest,fogFrames]);
  assert.match(fogRenderer,/^backend=vulkan$/m);
  assert.match(fogRenderer,/^known_software=no$/m);
}
const stock = (backend: string, file: string) => [resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend',backend,
  '--output',join(out,file)];
if (moving) assert.equal(JSON.parse(exact([resolve(player),'--check-manifest',manifest])).particleSources,1);
exact(stock('vulkan','player.tga'));
const gl = Bun.spawnSync(stock('opengl','denied-gl.tga'),{timeout:60_000});
assert.notEqual(gl.exitCode,0);
assert.match(gl.stderr.toString(),/require.*Vulkan|requires Vulkan/i);
const denied = (cmd: string[], pattern: RegExp) => {
  const r = Bun.spawnSync(cmd,{timeout:60_000});
  assert.notEqual(r.exitCode,0);
  assert.match(r.stderr.toString(),pattern);
};
const parsedManifest = JSON.parse(manifestBytes.toString());
const scenePath = join(app,parsedManifest.renderScene), sealedScene = readFileSync(scenePath,'utf8');
const rejected = (changed: string, malformed: readonly (readonly [string, string, RegExp])[]) => {
  assert.notEqual(changed,sealedScene);
  try {
    writeFileSync(scenePath,changed);
    denied(stock('vulkan','denied-unsealed.tga'),/scene.*SHA-256 mismatch/i);
    // Reseal malformed fixtures to exercise native parsing after content verification.
    for (const [name,invalidScene,error] of malformed) {
      assert.notEqual(invalidScene,sealedScene);
      writeFileSync(scenePath,invalidScene);
      const invalidManifest = JSON.stringify({...parsedManifest,shaderPrograms:{
        ...parsedManifest.shaderPrograms,sceneSha256:sha256(invalidScene)}});
      writeFileSync(manifest,invalidManifest);
      const invalid = stock('vulkan',`denied-${name}.tga`);
      denied(invalid,error);
    }
  } finally {
    writeFileSync(manifest,manifestBytes);
    writeFileSync(scenePath,sealedScene);
  }
};
if (subemitters) {
  const link = 'particle_subemitter parent child';
  assert(sealedScene.includes(link));
  rejected(sealedScene.replace(link,'particle_subemitter parent orphan'),[
    ['target',sealedScene.replace(link,'particle_subemitter parent missing'),/unknown particle subEmitter/i],
    ['duplicate',sealedScene.replace(link,`${link}\n${link}`),/duplicate particle subEmitter/i],
    ['cycle',sealedScene.replace(link,`${link}\nparticle_subemitter grandchild child`),/particle subEmitter cycle/i],
    ['active-child',sealedScene.replace('particle_subemitter child grandchild','particle_subemitter child parent'),/requires emitting:false/i],
  ]);
} else if (attractors) {
  const row = sealedScene.match(/^particle_attractor sphere sphere .+$/m)?.[0];
  assert(row);
  const patchField = (i: number, value: string) => {
    const changed = row.split(' ');
    changed[i] = value;
    return sealedScene.replace(row,changed.join(' '));
  };
  rejected(patchField(13,'7'),[
    ['shape',patchField(2,'vector_field'),/unsupported particle field shape/i],
    ['strength',patchField(13,'129'),/invalid particle attractor/i],
    ['attenuation',patchField(14,'-1'),/invalid particle attractor/i],
    ['directionality',patchField(15,'1.25'),/invalid particle attractor/i],
    ['rotation',patchField(9,'0'),/invalid particle attractor/i],
    ['inventory',sealedScene.replace(row,Array<string>(33).fill(row).join('\n')),/at most 32 attractors/i],
  ]);
} else if (drawModels) {
  const draw = 'particle_draw model model 0', trail = /^particle_trail curve .+$/m;
  assert(sealedScene.includes(draw) && trail.test(sealedScene));
  const unsealed = sealedScene.replace(/^(sealed_texture (.+))$/m,'$1\ntexture $2')
    .replace(/^material opaque 1 1 1 1 0 -1$/m,'material opaque 1 1 1 1 1 -1');
  rejected(sealedScene.replace(draw,'particle_draw model model 1'),[
    ['mesh-index',sealedScene.replace(draw,'particle_draw model model 999'),/unknown mesh/i],
    ['trail-budget',sealedScene.replace(trail,'particle_trail curve 65 0.065'),/invalid particle trail/i],
    ['unsealed-draw-texture',unsealed,/particle draw material needs immutable sealed textures/i],
    ['parameters',sealedScene.replace(/^particle_emitter_params metadata .+$/m,'particle_emitter_params metadata 0 0 0 0 1 1 1 0.5 0.25'),
      /invalid particle emitter parameters/i],
  ]);
} else if (moving) {
  const row=sealedScene.match(/^particle_source zero .+$/m)?.[0];
  assert(row);
  const wrongJoint=row.split(' ').slice(0,-1).concat(Buffer.from('missing').toString('hex')).join(' ');
  rejected(sealedScene.replace(row,wrongJoint),[
    ['source-joint',sealedScene.replace(row,wrongJoint),/unknown particle source joint/i],
  ]);
} else {
  const collisionRow = /^particle_collision moving .+$/m;
  assert.match(sealedScene,collisionRow);
  const colliderRow = sealedScene.match(/^particle_collider moving sphere .+$/m)?.[0];
  assert(colliderRow);
  const changedCollider = colliderRow.split(' ');
  changedCollider[3] = '1.25';
  const invalidTransform = colliderRow.split(' ');
  invalidTransform[9] = '0'; // zero quaternion
  rejected(sealedScene.replace(colliderRow,changedCollider.join(' ')),[
    ['radius',sealedScene.replace(collisionRow,'particle_collision moving -1'),/particle collision.*valid radius/i],
    ['transform',sealedScene.replace(colliderRow,invalidTransform.join(' ')),/invalid particle collider transform/i],
    ['inventory',sealedScene.replace(colliderRow,Array<string>(33).fill(colliderRow).join('\n')),/at most 32 colliders/i],
  ]);
}
const file = (name: string) => readFileSync(join(out,`${name}.tga`));
const initial = file('initial');
assert.deepEqual(initial,file('player'),'stock Player and native probe must agree on tick zero');
assert.deepEqual(file('retry'),file('uninterrupted'),'abandoned GPU command recording must not consume simulation ticks');
const rgba = (bytes: Buffer, x: number,y: number) => {
  const w=bytes.readUInt16LE(12),h=bytes.readUInt16LE(14);
  assert.equal(w,192); assert.equal(h,128); assert.equal(bytes[16],32);
  const i=18+bytes[0]!+(w*((bytes[17]!&32) ? y : h-y-1)+x)*4;
  return [bytes[i+2]!,bytes[i+1]!,bytes[i]!,bytes[i+3]!];
};
const colored = (b: Buffer, x: number,y: number, channel: number, label: string) => {
  const p=rgba(b,x,y);
  assert(p[channel]! > 80 && p.filter((_,k)=>k!==channel && k!==3).every(v=>v<25) && p[3]! > 150,
    `${label}: ${p.join(',')}`);
  return p;
};
const exactColor = (b: Buffer, x: number, y: number, expected: number[], label: string) => {
  const p=rgba(b,x,y);
  assert.deepEqual(p,expected,label);
  return p;
};
const evidenceBase = {manifestSha256:digest,fogManifestSha256:fogDigest,playerSha256:sha256(readFileSync(resolve(player))),renderer};
if (moving) {
  const birth=file('outward-birth'), outward=file('outward'), stopped=file('stopped'), reversed=file('reversed');
  assert.deepEqual(birth,file('same-tick'),'same scene time must neither consume the nonzero velocity sample nor advance GPU state');
  const green = [0,255,0,255], red = [255,0,0,255], blue = [0,0,255,255];
  const pixelX = (x:number) => Math.floor(96+64*x);
  const sample = (frame: Buffer,index: number,lane: number,x: number,color: number[],label: string) => {
    const pixel=[pixelX(x),Math.floor(64-64*(lane+.075*index))] as const;
    return {pixel,rgba:exactColor(frame,...pixel,color,label)};
  };
  const lanes=[.64,.30,-.04], factors=[0,.5,1];
  const jaw = (frame: Buffer, x: number) => {
    const p=rgba(frame,pixelX(x),105);
    assert(p[0]!>80 && p[0]===p[1] && p[0]===p[2] && p[3]===255,`skinned jaw not visible at x=${x}: ${p}`);
    return p;
  };
  const checks={
    geometry:[jaw(initial,-.9),jaw(outward,-.45),jaw(reversed,-.87)],
    first:lanes.map(y=>sample(initial,0,y,-.9,green,'first sampled velocity is zero and joint-local scale is composed')),
    birth:lanes.map(y=>sample(birth,1,y,-.45,red,'start/process see +1.8 units per second at translated jaw')),
    outward:lanes.map((y,i)=>sample(outward,1,y,-.45+.24*factors[i]!,green,'0/half/full distinct positions after source stops')),
    stopped:lanes.map(y=>sample(stopped,2,y,-.45,green,'birth during stationary interval has no inherited velocity')),
    reversed:lanes.map((y,i)=>sample(reversed,3,y,-.63-.24*factors[i]!,blue,'reverse birth inherits negative velocity by factor')),
    independent:lanes.map((y,i)=>sample(reversed,1,y,-.45+1.14*factors[i]!,blue,'previous outward particles continue in world space')),
    noCrosstalk:sample(reversed,3,.30,.9,green,'separate idle jaw remains stationary while first source reverses'),
  };
  const evidence={...evidenceBase,checks};
  writeFileSync(join(out,'summary.json'),JSON.stringify(evidence,null,2)+'\n');
  console.log(evidence);
} else {
const half = file('half'), cycle = file('cycle'), before = file('before-restart'), late = file('late');
assert.deepEqual(initial,file('fresh'),'fresh scoped GPU session must reset the exact authored state');
assert.deepEqual(half,file('same-tick'),'redraw at unchanged time must not advance particle state');
function verifySubemitters() {
  const before = file('before-contact'), contact = file('contact'), after = file('after-contact');
  const blue = [0,0,255,255], magenta = [255,0,255,255], cyan = [0,255,255,255];
  const green = [0,255,0,255], yellow = [255,255,0,255], clear = [0,0,0,0];
  const checks = {
    childFromStart: exactColor(initial,32,20,magenta,'start() emits child; inherited rotation/color and reset position/velocity/custom'),
    parentStartAccepted: exactColor(initial,38,93,blue,'linked parent observed successful start emission'),
    noLinkStart: exactColor(initial,141,93,blue,'unlinked producer observed false in start()'),
    noChildControl: exactColor(initial,171,20,clear,'unlinked non-emitting child stays empty'),
    beforeContact: exactColor(before,96,25,clear,'contact child not born early'),
    capacityAtContact: exactColor(contact,46,93,green,'contact process() accepts one record and rejects overflow'),
    noLinkAtContact: exactColor(contact,149,93,blue,'unlinked producer observed false in process()'),
    childFromContact: exactColor(contact,96,25,cyan,'same-tick child birth inherits position/velocity/custom and resets rotation/color'),
    grandchild: exactColor(contact,115,42,green,'both links drain in topological order on the contact tick'),
    queueReuse: exactColor(after,46,93,yellow,'next tick accepts a fresh submission without blocking parent progress'),
    overflowAbsent: exactColor(contact,176,58,clear,'overflow submission does not draw a second child'),
    liveSlotPreserved: exactColor(after,176,58,clear,'accepted submission cannot replace a live slot'),
    childAdvanced: exactColor(half,101,25,cyan,'child advances with inherited velocity'),
    childExpired: exactColor(file('after-child-expiry'),103,25,clear,'the previous child expired'),
    overflowNotCarried: exactColor(file('after-child-expiry'),176,58,clear,'unconsumed records do not return when the child expires'),
    parentAdvanced: exactColor(file('before-restart'),36,93,yellow,'parent continues moving and processing after queue overflow'),
    tailLastTick: exactColor(file('before-restart'),13,107,[255,255,255,255],'one-shot parent submits successfully on its last tick'),
    tailParentExpired: exactColor(cycle,13,107,clear,'one-shot parent is gone at its lifetime boundary'),
    childOutlivesParent: exactColor(cycle,154,34,green,'late child stays alive after last root expires'),
    tailChildExpired: exactColor(file('after-tail-expiry'),154,34,clear,'live clock reaches the child expiry after the parent stops'),
    retryChild: exactColor(file('retry'),101,25,cyan,'pre-submit abort retries parent output and child birth'),
  };
  return {checks};
}
function verifyAttractors() {
  const blue = [0,0,255,255], green = [0,255,0,255], clear = [0,0,0,0];
  const cyan = [0,255,255,255], yellow = [255,255,0,255];
  const launched = (image: Buffer, tick: number, y: number, color: number[]) => {
    // Force 2, velocity integrates in process, then moves on the next tick.
    const x = 96 + 64 * (-0.80 + (tick * (tick - 1)) / (60 * 60));
    const columns = Array.from({length:192}, (_,i) => i).filter(i => {
      const p = rgba(image,i,y);
      return p.every((v,c) => v === color[c]);
    });
    assert(columns.length > 0,`force trajectory disappeared at tick ${tick}, row ${y}`);
    const center = (columns[0]! + columns.at(-1)! + 1) / 2;
    assert(Math.abs(center-x) <= 0.5,`force trajectory tick ${tick}: expected ${x}, rendered ${center}`);
    return center;
  };
  return {checks:{
    noFields: exactColor(initial,19,20,blue,'no attractor exposes zero force'),
    outside: exactColor(initial,52,20,blue,'outside the sphere exposes zero force'),
    scaledSphereBirth: exactColor(initial,86,20,green,'mean-scaled sphere, quadratic falloff, and start() mass on birth'),
    sphereNoImplicitMotion: exactColor(half,86,20,green,'mass resets and a nonzero force cannot move the particle implicitly'),
    directedBox: exactColor(initial,127,20,green,'rotated nonuniform box and negative local Z force direction'),
    cancelled: exactColor(half,168,20,blue,'opposite field strengths cancel and active integration remains stationary'),
    repelled: exactColor(initial,147,86,green,'negative strength repels'),
    oldOriginClear: exactColor(half,45,55,clear,'authored integration left the old projected position'),
    normalTrajectory: [launched(file('before-contact'),24,55,cyan),launched(half,30,55,cyan)],
    disableForceTrajectory: [launched(file('before-contact'),24,86,yellow),launched(half,30,86,yellow)],
    retry: launched(file('retry'),30,55,cyan),
  }};
}
function verifyCollision() {
const y0=112, left=51, right=141, second=74;
const startRed=colored(initial,left,y0,0,'first start() red');
const startBlue=colored(initial,right,y0,2,'suffix .shader start() blue');
assert.equal(rgba(initial,second,y0)[3],0,'second particle must not start before its scheduled slot');
const yellow = rgba(half,left,80);
assert(yellow[0]!>80&&Math.abs(yellow[0]!-yellow[1]!)<3&&yellow[2]!<25&&yellow[3]!>startRed[3]!,
  `motion, process age and typed half tint: ${yellow}`);
assert.equal(rgba(half,left,y0)[3],0,'moving particle left no obsolete pixels');
const blocked=rgba(half,right,80);
assert(blocked[3]===255&&Math.max(...blocked.slice(0,3))-Math.min(...blocked.slice(0,3))<8,
  `front opaque mesh must hide the blue particle: ${blocked}`);
assert(rgba(half,second,y0)[3]!>150,'second staggered particle must become visible');
colored(file('retry'),left,80,0,'retry must apply the previously unsubmitted motion');
colored(before,right,49,2,'one-shot still alive before lifetime boundary');
colored(cycle,left,y0,1,'natural restart resets transform but uses endpoint uniform');
assert.equal(rgba(cycle,right,49)[3],0,'one-shot ages out at lifetime boundary');
assert.equal(rgba(late,right,y0)[3],0,'one-shot does not emit on next staggered cycle');
assert.deepEqual(rgba(file('second-cycle'),left,y0),rgba(cycle,left,y0),'later cycle restores the same tint and start position');
const contacts = {
  meanScaledSphere: colored(initial,27,21,1,'birth collision against mean-scaled sphere'),
  rotatedBoxInside: colored(initial,64,21,1,'inside rotated and nonuniformly scaled box'),
  rotatedBoxOutside: colored(initial,99,21,1,'outside rotated box with particle collision_use_scale'),
  overlap: colored(initial,38,42,1,'combined overlap returns diagonal normal and resolved depth'),
  grazing: colored(initial,70,42,1,'epsilon contact returns negative signed depth'),
  initialMiss: colored(initial,157,21,2,'initial miss clears normal and depth'),
  before: colored(file('before-contact'),164,21,2,'pre-integration-boundary miss'),
  hit: colored(file('contact'),165,21,1,'collision on the velocity integration tick'),
  after: colored(file('after-contact'),164,21,2,'authored bounce exits on the next tick'),
  stationary: colored(half,27,21,1,'stationary contact not pushed automatically'),
};
return {startRed,startBlue,halfTint:yellow,blocked,contacts, checks:['source-free both suffixes','stagger','velocity','persistent age','uniform animation','one-shot expiry',
    'cycle restart','same-time redraw','retry after an abandoned GPU recording','opaque depth','fresh scoped instance',
    'stock Player parity','OpenGL rejected','sealed collider data and one-shot grant','native invalid radius, transform and count rejected',
    'sphere mean scale','oriented box inside and outside','particle basis scale','contact accumulation','signed epsilon depth',
    'birth contact, integration before contact, authored response, reset on miss, no automatic push']};
}
function verifyDraw() {
  const cyan = [0,255,255,255], magenta = [255,0,255,255], blue = [0,0,255,255], clear = [0,0,0,0];
  const checkTexture = (x:number,y:number,side:'red'|'cyan') => {
    const p=rgba(initial,x,y);
    assert(p[3]===255 && (side==='red' ? p[0]!>90 && p[1]!<70 && p[2]!<70 : p[0]!<70 && p[1]!>90 && p[2]!>90),
      `${side} texture sample at ${x},${y}: ${p}`);
    return p;
  };
  const green = (b:Buffer,x:number,y:number) => {
    const [r,g,bl,a]=rgba(b,x,y);
    return g!>150 && r!<60 && bl!<60 && a!>90;
  };
  const curveY = (x:number) => 64*(1+0.74-1.60*((x/64-1.5+1.18)/1.35)**2);
  const ribbon = (b:Buffer,last:number) => {
    for(let x=29; x<=last; ++x) {
      const y=Math.round(curveY(x+.5));
      assert([y-2,y-1,y,y+1,y+2].some(yy=>green(b,x,yy)),`ribbon gap at ${x},${y}`);
    }
  };
  ribbon(file('before-contact'),53);
  ribbon(half,60);
  assert(!green(file('before-contact'),60,91),'trail has not advanced to its later curved section');
  assert(!green(half,42,99),'ribbon is curved, not a straight start-to-end chord');
  assert.equal(rgba(half,139,105)[3],0,'ordinary particle did not leave history along the same curve');
  assert.equal(rgba(cycle,45,103)[3],0,'ribbon must never connect two births');
  const fogFrame = (name: string) => readFileSync(join(fogFrames,`${name}.tga`));
  const attenuated = (clear: Buffer, fogged: Buffer, x: number,y: number, label: string) => {
    const direct = rgba(clear,x,y), mist = rgba(fogged,x,y);
    assert(direct[1]!>90 && mist[3]!>=direct[3]! && mist[1]!<direct[1]!-18 && mist[0]!>direct[0]!+12,
      `${label} does not composite behind the authored red fog: ${direct} -> ${mist}`);
    return {direct,mist};
  };
  const fog = {
    model: attenuated(initial,fogFrame('initial'),45,16,'opaque model'),
    sprite: attenuated(initial,fogFrame('initial'),162,24,'transparent image'),
    trail: attenuated(half,fogFrame('half'),42,Math.round(curveY(42.5)),'continuous trail'),
  };
  return {checks:{
    rotatedModelTexture:[checkTexture(45,37,'red'),checkTexture(45,27,'cyan')],
    modelSilhouette:exactColor(initial,53,15,clear,'not a square substitute for model geometry'),
    rotatedModelTip:exactColor(initial,45,16,cyan,'authored spatial material reads negative per-slot world origin'),
    secondInstanceTip:exactColor(initial,114,24,magenta,'the same model asset has an independent transform and fragment data'),
    spriteTexture:[checkTexture(151,24,'red'),checkTexture(162,24,'cyan')],
    metadata:exactColor(initial,96,70,blue,'authored amount/interpolate values and static emitter velocity'),
    compositorTime:exactColor(half,96,70,cyan,'process() sees sampled shader time'),
    ordinaryRestart:exactColor(cycle,96,70,magenta,'ordinary re-birth retains all six userdata groups and custom'),
    trailColumnsAt24:25, trailColumnsAt30:32, fog,
  }};
}
const evidence = {...evidenceBase,
  ...(drawModels ? verifyDraw() : subemitters ? verifySubemitters() : attractors ? verifyAttractors() : verifyCollision())};
writeFileSync(join(out,'summary.json'),JSON.stringify(evidence,null,2)+'\n');
console.log(evidence);
}

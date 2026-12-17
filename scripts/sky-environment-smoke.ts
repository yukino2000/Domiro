// SPDX-License-Identifier: MIT
// Run the sealed Player offscreen against Godot Mobile's scene-linear IBL equations.
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import { fixtureBytes } from './fixture-bytes';
import {copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import os from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {compileScenePackage} from '../cli/app-pack';
import {prepareIndirectWitness} from './sky-indirect-witness';

const [player, frontend, glslang, upstreamPath] = process.argv.slice(2);
assert(player && frontend && glslang, 'usage: bun scripts/sky-environment-smoke.ts PLAYER GODOT_TOOL_DIR GLSLANG_DIR [GODOT_REFERENCE_JSON]');
const upstream = upstreamPath ? JSON.parse(readFileSync(upstreamPath,'utf8')) : undefined;
if (upstream) {
  assert.equal(upstream.engine.major,4); assert.equal(upstream.engine.minor,8);
  assert.equal(upstream.engine.status,'rc1');
  assert.equal(upstream.driver,'vulkan'); assert.equal(upstream.renderer,'mobile');
  console.log(JSON.stringify({godot:upstream.engine,driver:upstream.driver,renderer:upstream.renderer,adapter:upstream.adapter}));
}
const tools = {godotDirectory: resolve(frontend), glslangDirectory: resolve(glslang)};
const root = mkdtempSync(join(os.tmpdir(), 'domiro-sky-environment-'));
const source = join(root, 'source');
const sha = (bytes: Uint8Array | string) => createHash('sha256').update(bytes).digest('hex');
const width = 192, height = 96, eye = 6;
type V = [number, number, number];
const dot = (a: V, b: V) => a.reduce((sum, x, i) => sum + x * b[i]!, 0);
const unit = (v: V): V => v.map(x => x / Math.hypot(...v)) as V;
const clamp = (x: number) => Math.min(1, Math.max(0, x));
const encode = (x: number) => Math.round(255 * (x <= .0031308 ? 12.92 * clamp(x) : 1.055 * clamp(x) ** (1/2.4) - .055));
const levels = [0.20, 0.40, 1.45] as const;
const gradient = [0.22, -0.20, 0.05] as const;
const axis: V = [0.6,0,0.8];
const materials = [
  {x: -2.18, y: 0.5, normal: [0,0,1] as V, rough: .5, metal: 0, spec: 0, mode: ''},
  {x: -1.31, y: 0.5, normal: [-.8,0,.6] as V, rough: .5, metal: 0, spec: 0, mode: ''},
  {x: -.44, y: 0.5, normal: [0,0,1] as V, rough: 0, metal: 1, spec: .5, mode: ''},
  {x: .44, y: 0.5, normal: [0,0,1] as V, rough: .36, metal: 1, spec: .5, mode: ''},
  {x: 1.31, y: 0.5, normal: [0,0,1] as V, rough: 1, metal: 1, spec: .5, mode: ''},
  {x: 2.18, y: 0.5, normal: [0,0,1] as V, rough: 0, metal: 1, spec: .5, mode: ''},
  {x: -.44, y: -.5, normal: [0,0,1] as V, rough: .36, metal: 1, spec: .5, mode: 'ambient_light_disabled'},
  {x: .44, y: -.5, normal: [0,0,1] as V, rough: .36, metal: 1, spec: .5, mode: 'unshaded'},
];
const albedo = 0.55;
const emission = [.016,.032,.025];
type Sky = 'none' | 'constant' | 'directional';

// For the linear directional sky the filtered value is base + gradient * axis.dir * M.
// The hemisphere cosine integral has M=2/3. Independently integrate the GGX
// kernel's first moment in 1D using the analytic N.H sampling distribution.
function moment(rough: number) {
  const integrate = (t: number) => {
    if (!t) return 1;
    const a2 = t ** 8;
    let sum = 0, weight = 0;
    // Invert the GGX CDF where the reflected direction reaches the horizon.
    const end = 1 / (1 + a2);
    for (let i = 0; i < 2048; i++) {
      const y = (i + .5) * end / 2048;
      const l = 2 * (1-y) / (1 + (a2-1)*y) - 1;
      sum += l*l;
      weight += l;
    }
    return sum / weight;
  };
  const layer = Math.sqrt(rough) * 7, i = Math.floor(layer), f = layer - i;
  return (1-f) * integrate(i/7) + f * integrate(Math.min(i+1, 7)/7);
}

function expected(sky: Sky, m: typeof materials[number], x: number, y: number) {
  if (m.mode === 'unshaded') return Array(3).fill(encode(albedo));
  if (sky === 'none' || m.mode === 'ambient_light_disabled') return emission.map(encode);
  const N = m.normal, V = unit([-(x+.5-width/2)/32, (y+.5-height/2)/32, eye]);
  const nv = clamp(dot(N,V));
  const R = N.map((n,i) => (-V[i]! + 2*nv*n) * (1-m.rough*m.rough) + n*m.rough*m.rough) as V;
  const horizon = Math.min(1 + dot(R,N), 1);
  const rx = 1-m.rough, ry = .0425-.0275*m.rough, rz = 1.04-.572*m.rough, rw = -.04+.022*m.rough;
  const a004 = Math.min(rx*rx, 2**(-9.28*nv))*rx + ry;
  const f0 = m.metal * albedo + (1-m.metal)*.16*m.spec*m.spec;
  const brdf = (rz-1.04*a004)*f0 + (rw+1.04*a004)*Math.max(m.metal, clamp(50*f0));
  const sourceAt = (i: number, dir: V, amount: number) => sky === 'constant' ? levels[i]! : .25 + gradient[i]! * dot(axis,dir)*amount;
  return emission.map((e,i) => encode(e + sourceAt(i,N,2/3)*albedo*(1-m.metal) +
    sourceAt(i,unit(R),moment(m.rough))*horizon*horizon*brdf));
}

function pixel(data: Buffer, x: number, y: number) {
  assert.equal(data[2], 2, 'uncompressed TGA required');
  assert.equal(data[16], 32);
  assert.equal(data.readUInt16LE(12), width);
  assert.equal(data.readUInt16LE(14), height);
  const row = data[17]! & 32 ? y : height - 1 - y;
  const p = 18 + data[0]! + (row * width + x) * 4;
  return [data[p+2]!,data[p+1]!,data[p]!,data[p+3]!];
}

try {
  const put = (path: string, json: object) => writeFileSync(join(source, path), fixtureBytes(json));
  const names = materials.map((m,i) => {
    const path = `material-${i}`;
    const mode = m.mode ? `render_mode ${m.mode};` : '';
    const shader = `shader_type spatial;\n${mode}\nvoid fragment() { ALBEDO = vec3(${albedo}); EMISSION = vec3(${emission.join(',')});\n` +
      `ROUGHNESS = ${m.rough.toFixed(3)}; METALLIC = ${m.metal.toFixed(3)}; SPECULAR = ${m.spec.toFixed(3)}; }\n`;
    writeFileSync(join(source, `${path}.gdshader`), shader);
    put(`${path}.material.json`, {format: 'domiro.material/1', shader: `${path}.gdshader`});
    return path;
  });
  const constant = `shader_type sky;\nvoid sky() { COLOR = vec3(${levels.join(',')}); }\n`;
  const directional = `shader_type sky;\nvoid sky() { COLOR = vec3(0.25) + vec3(${gradient.join(',')}) * dot(EYEDIR, vec3(${axis.map(v=>v.toFixed(1)).join(',')})); }\n`;
  writeFileSync(join(source, 'constant.gdshader'), constant);
  writeFileSync(join(source, 'directional.gdshader'), directional);
  const shaderFiles = [...names, 'constant', 'directional'];
  const digests = Object.fromEntries(shaderFiles.map(name=>[name,sha(readFileSync(join(source,`${name}.gdshader`)))]));
  if (upstream) assert.deepEqual(upstream.sha256,digests,'Godot must load the exact same shader sources');
  const referenceFixture = process.env.DOMIRO_SKY_ENVIRONMENT_REFERENCE_FIXTURE;
  if (referenceFixture) {
    const directory = resolve(referenceFixture);
    mkdirSync(directory);
    for (const name of shaderFiles)
      copyFileSync(join(source,`${name}.gdshader`),join(directory,`${name}.gdshader`));
    copyFileSync(join(import.meta.dir,'sky-environment-reference.gd'),join(directory,'reference.gd'));
    writeFileSync(join(directory,'fixture.json'),JSON.stringify({width,height,eye,materials}));
  }
  const vertices = materials.flatMap(({x,y},i) => [[-.31,-.25],[-.31,.25],[.31,.25],[.31,-.25]].map(([u,v],j) =>
    ({id: `q${i}v${j}`, position: [x+u!,y+v!,0]})));
  put('cards.mesh', {format: 'domiro.mesh/1', vertices, faces: materials.map(({normal},i) => ({id:`quad${i}`,
    material:`${names[i]}.material.json`, corners:[[0,1],[0,0],[1,0],[1,1]].map((uv,j)=>({vertex:`q${i}v${j}`,normal,uv}))}))});
  put('cards.model.json', {format: 'domiro.model/1', meshes: ['cards.mesh']});
  const cases = [
    {sky:'none', effects:false}, {sky:'constant', effects:false}, {sky:'directional', effects:false},
    {sky:'directional', effects:true},
  ] as const;
  const sealed = cases.map(({sky,effects}) => {
    put('domiro.project.json', {format: 'domiro.project/1',
      application:{id:'domiro.conformance.sky-environment',entryScene:'view.scene.json'},
      display:{surfaces:[{id:'main',viewport:'view',layer:'regular',extent:{mode:'fixed',unit:'dip',width,height}}]},
      cameras:[{id:'camera',projection:'orthographic',eye:[0,0,eye],target:[0,0,0],up:[0,1,0],orthoHeight:3}],
      viewports:[{id:'view',camera:'camera'}],
      ...(effects?{rendering:{directionalShadows:true,temporalAA:true}}:{})});
    put('view.scene.json', {format:'domiro.scene/1', instances:[{id:'cards',model:'cards.model.json'}], lights:[],
      ...(sky === 'none' ? {} : {environment:{sky:{shader:`${sky}.gdshader`}}})});
    const built = compileScenePackage(source,{shaderTools:tools});
    const directory = join(root, `${sky}${effects?'-effects':''}`);
    for (const [name,content] of built.files) {
      const path = join(directory,name);
      mkdirSync(dirname(path),{recursive:true}); writeFileSync(path,content);
    }
    const manifest = join(directory,'app.manifest.json');
    return {sky,effects,directory,manifest};
  });
  const runIndirect = process.env.DOMIRO_TEST_SPATIAL_INDIRECT==='1'
    ? prepareIndirectWitness(source,root,resolve(player),tools) : undefined;
  rmSync(source,{recursive:true});
  runIndirect?.();
  for (const {sky,effects,directory,manifest} of sealed) {
    assert(!existsSync(source), 'player must not read author files');
    const output = join(directory,'frame.tga');
    const run = Bun.spawnSync([resolve(player),'--render-manifest',manifest,'--backend','gpu','--gpu-backend','vulkan',
      '--output',output],{timeout:30000});
    const stderr = run.stderr.toString();
    assert.equal(run.exitCode,0,stderr);
    assert.match(stderr,/^backend=vulkan\s*$/m);
    assert.match(stderr,/^known_software=no\s*$/m);
    assert.match(stderr,/^fallback_reason=\r?$/m);
    const data = readFileSync(output);
    const skyPixel = pixel(data,0,0);
    assert.equal(skyPixel[3], sky === 'none' ? 0 : 255);
    const foreground = materials.map((m, i) => {
      const x = Math.round(width/2 + 32*m.x), y = Math.round(height/2 - 32*m.y);
      const actual = pixel(data,x,y), oracle = expected(sky,m,x,y);
      assert.equal(actual[3],255,`${sky} foreground ${i} must cover (${x},${y})`);
      for (let c = 0; c < 3; c++) assert(Math.abs(actual[c]! - oracle[c]!) <= (sky === 'directional' ? 3 : 1),
        `${sky}${effects?'-effects':''} foreground ${i} (${x},${y}) expected ${oracle} got ${actual}`);
      if (upstream) {
        const upstreamPixel: number[] = upstream.samples[sky][i];
        assert.equal(upstreamPixel[3],255);
        for (let c=0; c<3; c++) assert(Math.abs(actual[c]! - upstreamPixel[c]!) <= (sky === 'directional' ? 4 : 2),
          `${sky} foreground ${i} Godot Mobile ${upstreamPixel}, Domiro ${actual}`);
      }
      return actual;
    });
    console.log(JSON.stringify({sky,effects,device:stderr.trim(),sha256:sky==='none'?null:sha(sky==='constant'?constant:directional),skyPixel,foreground}));
  }
} finally {
rmSync(root,{recursive:true,force:true});
}

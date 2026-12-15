// SPDX-License-Identifier: MIT
import assert from 'node:assert/strict';
import {copyFileSync, mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {basename, dirname, join, resolve} from 'node:path';

const [player, host, codegen, glslang] = process.argv.slice(2).map(path => resolve(path));
assert(player && host && codegen && glslang && process.argv.length === 6,
  'usage: bun scripts/environment-precedence-smoke.ts PLAYER HOST GODOT_SHADER GLSLANG');
const work = mkdtempSync(join(tmpdir(), 'domiro-environment-pixels-'));
const suffix = process.platform === 'win32' ? '.exe' : '';
const source = join(work, 'source');
const profile = join(work, 'profile');
const profileConfig = join(profile, '.domiro', 'config.json');
const cli = join(work, 'domiro_cli.mjs');
const json = (path: string, value: unknown) => writeFileSync(path, JSON.stringify(value));
function execute(argv: string[], reject?: RegExp) {
  const child = Bun.spawnSync(argv, {timeout:120_000});
  const output = `${child.stdout.toString()}\n${child.stderr.toString()}`;
  if (reject) {
    assert.notEqual(child.exitCode, 0, output);
    assert.match(output, reject);
  } else assert.equal(child.exitCode, 0, `${argv.join(' ')}\n${output}`);
  return output;
}
const width = 97, height = 65;
function capture(release: string, surface: string, reject?: RegExp) {
  const manifest = join(release, 'app.manifest.json');
  const output = join(release, `${surface}.tga`);
  const result = execute([join(release, `domiro-player${suffix}`), '--render-manifest', manifest,
    '--backend', 'gpu', '--gpu-backend', 'vulkan', '--output', output, '--surface', surface], reject);
  if (reject) return [];
  assert.match(result, /backend=vulkan/);
  assert.match(result, /known_software=no/);
  const frame = readFileSync(output);
  assert.equal(frame.readUInt16LE(12), width);
  assert.equal(frame.readUInt16LE(14), height);
  const pixel = (x: number, y: number) => {
    const p = 18 + frame[0]! + 4 * ((frame[17]! & 32 ? y : height - 1 - y) * width + x);
    return [frame[p + 2]!, frame[p + 1]!, frame[p]!, frame[p + 3]!];
  };
  return [pixel(48, 32), pixel(5, 32)]; // center geometry and off-geometry background
}
const srgb = (value: number) => Math.round((value <= .0031308 ? value * 12.92 : 1.055 * value ** (1 / 2.4) - .055) * 255);
const approx = (actual: number[], expected: number[], label: string) => assert(
  actual.length === expected.length && actual.every((v, i) => Math.abs(v - expected[i]!) <= 2), `${label}: ${actual} vs ${expected}`);

try {
  mkdirSync(source);
  mkdirSync(dirname(profileConfig),{recursive:true});
  // Use the release layout: CLI module, Player and Host, no separate renderer.
  // Replace only the profile provider in this fixture, never the user's OS profile.
  const bundled = await Bun.build({
    entrypoints: [resolve(import.meta.dir, '../cli/domiro.ts')], target: 'node', format: 'esm', minify: true,
    plugins: [{name:'isolated-profile', setup(builder) {
      builder.onLoad({filter: /[\\/]cli[\\/]trust\.ts$/}, () => ({
        contents:`export function currentUserProfile(){return ${JSON.stringify(realpathSync.native(profile))}}`,
        loader:'ts'
      }));
    }}]
  });
  assert(bundled.success && bundled.outputs.length===1, bundled.logs.join('\n'));
  await Bun.write(cli, bundled.outputs[0]!);
  for (const [path, id] of [[player,'domiro-player'], [host,'domiro-host'],
    [codegen,'domiro-godot-shader'], [glslang,'glslangValidator']] as const) copyFileSync(path, join(work, id + suffix));
  for (const name of ['card.model.json','card.mesh.json']) copyFileSync(resolve(import.meta.dir,'../examples/authored-sky',name), join(source,name));
  json(join(source,'card.material.json'), {format:'domiro.material/1', baseColorFactor:[1,1,1,1]});
  const skyPath = join(source,'ambient.gdshader');
  const scenePath = join(source,'scene.json');
  const projectPath = join(source,'domiro.project.json');
  writeFileSync(skyPath, 'shader_type sky; void sky() { COLOR = vec3(0.0, 0.0, 0.25); }\n');
  const scene = {format:'domiro.scene/1', instances:[{id:'foreground',model:'card.model.json'}], lights:[],
    environment:{sky:{shader:basename(skyPath)}}};
  json(scenePath, scene);
  const camera = {projection:'perspective', eye:[0,0,5], target:[0,0,0], up:[0,1,0], fovYDegrees:60};
  const environment = (ambient: object) => ({environment:{ambient}});
  const project = <Camera extends {id:string}>(cameras: Camera[]) => ({format:'domiro.project/1',
    application:{id:'domiro.test.environment', entryScene:basename(scenePath)}, cameras,
    display:{surfaces:cameras.map(({id},i)=>({id, viewport:i ? id : 'desktop', layer:'regular', extent:{mode:'fixed',unit:'dip',width,height}}))},
    viewports:cameras.map(({id},i)=>({id:i ? id : 'desktop', camera:id}))});
  const config = (ambient: object) => json(profileConfig, {format:'domiro.config/1', ...environment(ambient)});
  config({source:'color',color:[0,0,1],intensity:.5});
  const cameras = [
    {...camera,id:'project'}, {...camera,id:'green',...environment({color:[0,1,0]})},
    {...camera,id:'zero',...environment({intensity:0})}, {...camera,id:'off',...environment({enabled:false})},
    {...camera,id:'sky',...environment({source:'sky'})}, {...camera,id:'sibling'},
  ];
  const pack = (name: string, config: object, reject?: RegExp) => {
    const release = join(work,name);
    json(projectPath,config);
    execute([process.execPath,'--no-env-file',cli,'build','--project',source,'--output',release],reject);
    return release;
  };
  const ambient = pack('ambient',{...project(cameras), ...environment({color:[1,0,0]})});
  const direct = pack('inherited-global',project([cameras[0]!]));
  rmSync(profileConfig);
  const withoutAmbient = pack('no-ambient',project([cameras[0]!,...cameras.slice(1)]));

  const emptyScene = {...scene,instances:[]};
  json(scenePath,emptyScene);
  const grading = {...project([
    {...camera,id:'baseline'}, {...camera,id:'dim',exposure:.5}, {...camera,id:'bright',exposure:2},
  ]), rendering:{viewTransform:'agx'}};
  const exposed = pack('exposed',grading);
  const standard = pack('standard',{...grading,rendering:{viewTransform:'standard'}});
  writeFileSync(skyPath,'shader_type sky; void sky() { COLOR = vec3(0.0, 0.0, 0.5); }');
  const twice = pack('baked-twice',{...project([{...camera,id:'baseline'}]),rendering:{viewTransform:'agx'}});
  writeFileSync(skyPath,'shader_type sky; void sky() { COLOR = vec3(SKY_COORDS, 0.0); }');
  const axes = pack('axes',project([{...camera,id:'plus-x',eye:[0,0,0],target:[1,0,0]},
    {...camera,id:'minus-x',eye:[0,0,0],target:[-1,0,0]}]));
  writeFileSync(skyPath,`shader_type sky;
#define GRADIENT(S,D) textureGrad(S,D,vec3(0.1,0.0,0.0),vec3(0.0,0.1,0.0))
void sky() { COLOR = GRADIENT(RADIANCE,EYEDIR).rgb; }`);
  pack('rejected-gradient',project([cameras[0]!]),/textureGrad\(RADIANCE.*unsupported/);
  json(scenePath,{...scene,environment:undefined});
  pack('rejected-no-sky',{...project([cameras[0]!]),...environment({source:'sky'})}, /sky requires scene\.environment\.sky/);
  pack('rejected-exposure',project([{...camera,id:'bad',exposure:0}]),/exposure/);
  json(join(source,'card.material.json'), {format:'domiro.material/1', shader:'unlit.gdshader'});
  writeFileSync(join(source,'unlit.gdshader'), `shader_type spatial;
render_mode unshaded;
void fragment() { ALBEDO = vec3(0.25); }`);
  const unlitPackage = pack('unlit',{...project([{...camera,id:'unlit'}]), ...environment({color:[0,1,0]})});
  json(join(source,'card.material.json'), {format:'domiro.material/1', alphaMode:'blend', baseColorFactor:[1,1,1,.5]});
  const alpha = pack('alpha',{...project([{...camera,id:'translucent'}, {...camera,id:'translucent-bright',exposure:2}]),
    ...environment({color:[.25,.25,.25]})});
  rmSync(source,{recursive:true});
  config({enabled:false,source:'color',color:[0,0,1],intensity:1}); // Different user config; cannot affect sealed output.

  const red = capture(ambient,'project'), green = capture(ambient,'green'), zero = capture(ambient,'zero'), off = capture(ambient,'off');
  const sky = capture(ambient,'sky');
  approx(red[0]!,[srgb(.5),0,0,255],'project color overrides global, inherits 0.5');
  approx(green[0]!,[0,srgb(.5),0,255],'selected camera overrides only color');
  approx(zero[0]!,[0,0,0,255],'explicit intensity 0');
  assert.deepEqual(off,zero,'explicit enabled:false and zero ambient energy both disable ambient');
  assert.deepEqual(capture(ambient,'sibling'),red,'sibling keeps project values');
  for (const row of [red,green,zero,off,sky]) approx(row[1]!,[0,0,srgb(.25),255],'background is independent');
  assert(sky[0]![2]! > 40 && sky[0]![0] === 0 && sky[0]![1] === 0, `sky must light the standard material: ${sky}`);
  approx(capture(direct,'project')[0]!,[0,0,srgb(.5),255],'global field applies without project or camera override');
  approx(capture(withoutAmbient,'sibling')[0]!,[0,0,0,255],'camera-only author override must not change unauthored siblings');
  for(const [surface,value] of [['baseline',.25],['dim',.125],['bright',.5]] as const)
    approx(capture(standard,surface)[0]!,[0,0,srgb(value),255],`linear exposure ${surface}`);
  const base = capture(exposed,'baseline')[0]!, dim = capture(exposed,'dim')[0]!, bright = capture(exposed,'bright')[0]!;
  approx(bright,capture(twice,'baseline')[0]!,'apply exposure once before AgX');
  assert(dim[2]! < base[2]! && base[2]! < bright[2]! && Math.abs(bright[2]! - Math.min(255,2*base[2]!)) > 5,
    `AgX exposure must not be display multiplication: ${dim} / ${base} / ${bright}`);
  approx(capture(axes,'plus-x')[0]!,[srgb(.25),srgb(.5),0,255],'SKY_COORDS +X');
  approx(capture(axes,'minus-x')[0]!,[srgb(.75),srgb(.5),0,255],'SKY_COORDS -X');
  approx(capture(unlitPackage,'unlit')[0]!,[srgb(.25),srgb(.25),srgb(.25),255],'unshaded ignores green ambient');
  const translucent = capture(alpha,'translucent')[0]!, translucentBright = capture(alpha,'translucent-bright')[0]!;
  approx(translucent,[srgb(.25),srgb(.25),srgb(.25),128],'translucent straight alpha');
  approx(translucentBright,[srgb(.5),srgb(.5),srgb(.5),128],'exposure preserves non-opaque alpha');
  capture(ambient,'unknown',/unknown frame export surface/);
  console.log(JSON.stringify({ambient:{red,green,zero,off,sky},agx:{dim,base,bright},alpha:{translucent,translucentBright}}));
} finally {
  rmSync(work,{force:true,recursive:true});
}

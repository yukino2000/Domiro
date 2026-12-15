import { test, expect } from 'bun:test';
import { existsSync, mkdtempSync, readFileSync, readdirSync, writeFileSync, rmSync } from 'node:fs';
import { join, resolve } from 'node:path'; import { tmpdir } from 'node:os';
import { projectSettings } from './settings';
test('profile overrides only its own keys, preserves project values and distinguishes defaults',()=>{
  const dir=mkdtempSync(join(tmpdir(),'domiro-settings-'));
  try {
    writeFileSync(join(dir,'domiro.project.json'),JSON.stringify({format:'domiro.project/1',application:{id:'pet'},camera:{verticalSize:4},profiles:{release:{camera:{verticalSize:8}},bad:{camera:{verticalSize:-1}}}}));
    expect(projectSettings(dir,'camera.verticalSize')).toMatchObject({source:'project',value:4});
    expect(projectSettings(dir,'camera.verticalSize','release')).toMatchObject({source:'profile:release',value:8});
    expect(projectSettings(dir,'camera.projection','release')).toMatchObject({source:'default',value:'orthographic'});
    expect(()=>projectSettings(dir,undefined,'bad')).toThrow('camera.verticalSize');
    expect(()=>projectSettings(dir,undefined,'unknown')).toThrow('profile');
  }finally{rmSync(dir,{recursive:true,force:true});}
});

test('config discovery works outside projects and describe never follows authored references', () => {
  const cwd = mkdtempSync(join(tmpdir(), 'domiro-config-cli-'));
  const cli = resolve(import.meta.dir, 'domiro.ts');
  const run = (...args: string[]) => Bun.spawnSync([process.execPath, cli, 'config', ...args], { cwd, timeout: 10_000 });
  const json = (...args: string[]) => {
    const reply = run(...args);
    if (reply.exitCode !== 0) throw Error(reply.stderr.toString());
    return JSON.parse(reply.stdout.toString());
  };
  try {
    const catalog = json('schema');
    expect(catalog).toMatchObject({ format: 'domiro.config-schema/1', platform: process.platform });
    expect(catalog.roots).toContain('jointChains');
    expect(catalog.fields['jointChains[].joints']).toMatchObject({
      constraints: { minItems: 1, maxItems: 16, uniqueItems: true },
      conditions: expect.arrayContaining([expect.stringContaining('1e-4')]),
    });
    expect(json('schema','jointChains[0].tip')).toMatchObject({
      constraints: { length: 3, finite: true, vectorLength: { minimum: 1e-6, maximum: 10000 } },
    });
    expect(json('schema','jointChains[0].motion.rotation')).toMatchObject({
      constraints: { ref: 'shaderGlobals.*', shaderType: 'vec4' },
    });
    expect(catalog.roots).toContain('materialUniformOverrides');
    expect(catalog.roots).not.toContain('manifest');
    expect(catalog.fields['rendering.targetFps']).toMatchObject({ default: 60, unit: 'frames/s', allowed: [30, 60, 120] });
    expect(catalog.fields['manifest.revision']).toMatchObject({ access: 'readonly' });
    expect(catalog.resources).toEqual(expect.arrayContaining(['panel','scene','model','mesh','material','texture','rig','skin','clip','action']));
    expect(catalog.limits).toMatchObject({projectIndependent:true,readsResources:false,validatesProject:false});
    expect(json('schema','panel.root.children[0].children[2].scroll.axis')).toMatchObject({
      allowed:['vertical','horizontal','both'],sources:expect.arrayContaining(['ui-panel/panel.cpp']),
    });
    expect(json('schema','material.uniforms.anyAuthorName')).toMatchObject({
      selector:'material.uniforms.*',availability:'conditional',
    });
    expect(json('schema','mcp.tools[].inputSchema.properties.answer.items.enum')).toMatchObject({
      selector:'toolSchema.enum',constraints:{minItems:1,maxItems:256},
    });
    expect(json('schema','events.public[].payloadSchema.additionalProperties')).toMatchObject({allowed:[false]});
    expect(json('schema','action.plan.root.children[].children[].op')).toMatchObject({
      selector:'action.plan.root.op',unsupportedValues:['flyPanel'],
    });
    expect(run('schema','panel.root.children[].unknownOption').exitCode).toBe(1);
    expect(json('schema', 'display.surfaces[].extent.width')).toMatchObject({
      unit: 'DIP', constraints: { integer: true, minimum: 16, maximum: 2048 },
    });
    expect(run('schema', 'no.such.field').exitCode).toBe(1);
    expect(run('list').exitCode).toBe(1);
    expect(readdirSync(cwd)).toEqual([]);

    const marker = join(cwd, 'domiro.project.json');
    const evidence = join(cwd, 'ran.txt');
    writeFileSync(join(cwd, 'effect.js'), `require('fs').writeFileSync(${JSON.stringify(evidence)}, 'executed')`);
    const authored = {
      format: 'domiro.project/1', application: { id: 'inspect-only', entryScene: 'missing.scene.json' },
      camera: { projection: 'perspective' }, rendering: { msaa: 4 },
      profiles: { fast: { rendering: { targetFps: 120 } }, reset: { rendering: {} }, old: { camera: { near: 1 } } },
      ui: { panels: [{ id: 'editor', source: 'missing.panel.json', inSurface: { surface: 'main', rect: [0, 0, 300, 200] } }] },
      display: { surfaces: [{ id: 'main', viewport: 'desktop', layer: 'regular', extent: { mode: 'monitor' } }] },
      presentation: { bindings: [{ op: 'panel.toss' }] },
      behaviors: { modules: [{ model: 'desk', module: 'effect.js' }] },
      shaderGlobals:{wind:{type:'vec2',value:[1,2]}},
      deformation:[{instance:'desk',clips:{'warm.up':'missing.clip.json'}}],
      messages:{inbound:[{type:'demo.add',payloadSchema:{type:'object',additionalProperties:false,properties:{title:{type:'string'}}}}]},
    };
    writeFileSync(marker, JSON.stringify(authored));
    const snapshot = readFileSync(marker, 'utf8');
    expect(json('list').groups.rendering).toEqual({ msaa: 4 });
    expect(json('effective', '--profile', 'fast').settings['rendering.msaa']).toEqual({ source: 'project', value: 4 });
    expect(json('describe', 'application.entryScene')).toMatchObject({ state: 'authored', source: 'project', value: 'missing.scene.json' });
    expect(json('describe', 'rendering.targetFps', '--profile', 'fast')).toMatchObject({ state: 'authored', source: 'profile:fast', value: 120 });
    expect(json('describe', 'rendering.msaa', '--profile', 'reset')).toMatchObject({ state: 'default', source: 'default', value: 1 });
    expect(json('describe', 'camera.near', '--profile', 'old')).toMatchObject({ state: 'authored', source: 'profile:old', availability: 'unsupported' });
    expect(json('describe', 'camera.fovYDegrees')).toMatchObject({ state: 'default', value: 60, unit: 'degree' });
    expect(json('describe', 'camera.verticalSize')).toMatchObject({ state: 'unset', availability: 'not-applicable' });
    expect(json('describe', 'ui.panels[0].transformMode')).toMatchObject({ state: 'default', value: 'live' });
    expect(json('describe', 'ui.panels[0].transform.rotation')).toMatchObject({ state: 'unset', availability: 'unsupported' });
    expect(json('describe', 'ui.panels[8].transformMode')).toMatchObject({ state: 'unset', availability: 'not-applicable' });
    expect(json('describe', 'manifest.revision')).toMatchObject({ state: 'generated', access: 'readonly' });
    expect(json('describe', 'manifest.revision')).not.toHaveProperty('value');
    expect(json('describe', 'presentation.bindings[0].op')).toMatchObject({ state: 'authored', availability: 'unsupported', value: 'panel.toss' });
    expect(json('describe', 'behaviors.modules[0].module')).toMatchObject({ access: 'author', value: 'effect.js' });
    expect(json('describe', 'deformation[0].clips')).toMatchObject({value:{'warm.up':'missing.clip.json'}});
    expect(json('describe', 'messages.inbound[0].payloadSchema.properties.title.type')).toMatchObject({
      selector:'toolSchema.type',state:'authored',value:'string',
    });
    expect(json('describe', 'shaderGlobals.wind.value')).toMatchObject({selector:'shaderGlobals.*.value',value:[1,2]});
    expect(json('describe', 'mesh.faces[].corners[].uv')).toMatchObject({state:'unset',availability:'not-applicable'});
    expect(existsSync(evidence)).toBe(false);
    expect(readFileSync(marker, 'utf8')).toBe(snapshot);
  } finally {
    rmSync(cwd, { recursive: true, force: true });
  }
}, 40_000);

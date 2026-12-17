// SPDX-License-Identifier: MIT
import { expect, test } from 'bun:test';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import { encodeMesh } from './mesh-codec';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { compileScenePackage } from './app-pack';
import { inspectScene } from './assets';
import { compileRenderScene } from './render-scene';
import { createShaderInspector, createShaderPacker } from './render-shader';

const shader = `shader_type spatial;
render_mode unshaded, cull_disabled;
uniform vec3 tint = vec3(0.0, 0.0, 1.0);
instance uniform float gain = 0.5;
vec3 sample_uv(vec2 uv0, vec2 uv1) { return vec3(uv0, uv1.x); }
void fragment() {
    if (gain != 0.0) {
        ALBEDO = mix(tint, sample_uv(UV, UV2), gain);
        EMISSION = vec3(0.1);
    }
}
`;
const material = {format: 'domiro.material/1', shader: 'swatch.gdshader'};

function fixture(run: (project: string, base: string, put: (file: string, data: unknown) => void) => void) {
  const base = fs.realpathSync.native(fs.mkdtempSync(join(tmpdir(), 'domiro-shader-test-')));
  try {
    const project = join(base, 'project');
    fs.mkdirSync(project);
    const put = (file: string, data: unknown) =>
      fs.writeFileSync(join(project, file), file.endsWith('.mesh') ? encodeMesh(data) : JSON.stringify(data));
    put('domiro.project.json', {format: 'domiro.project/1', application: {id: 'shader.test', entryScene: 'view.scene.json'}});
    put('view.scene.json', {format: 'domiro.scene/1', instances: [{id: 'mesh', model: 'shape.model.json'}]});
    put('shape.model.json', {format: 'domiro.model/1', meshes: ['shape.mesh']});
    const vertices = [[0, 0, 0], [1, 0, 0], [0, 1, 0]].map((position, i) => ({id: String(i), position}));
    const corners = vertices.map(({id}) => ({vertex: id, uv: [0, 0], uv2: [0, 0]}));
    put('shape.mesh', {format: 'domiro.mesh/1', vertices, faces: ['a', 'b'].map(id => ({id, material: `${id}.material.json`, corners}))});
    put('a.material.json', material);
    put('b.material.json', {...material, shader: 'swatch.shader'});
    for (const suffix of ['.shader', '.gdshader']) fs.writeFileSync(join(project, `swatch${suffix}`), shader);
    run(project, base, put);
  } finally { fs.rmSync(base, {recursive: true, force: true}); }
}

test('Godot material rejects invalid shader references and fails clearly without a private compiler', () => {
  fixture((project, absentTools, put) => {
    const inspect = () => inspectScene(project, undefined, {godotDirectory: absentTools});
    expect(inspect).toThrow(/swatch\.gdshader: missing Domiro private shader tool .*domiro-godot-shader/);
    put('a.material.json', {...material, shader: '../project/swatch.gdshader'});
    expect(inspect).toThrow(/shader: expected a project-root-relative path/);
    put('a.material.json', {...material, shader: 'shape.model.json'});
    expect(inspect).toThrow(/expected a Godot \.shader or \.gdshader resource/);
    put('a.material.json', {...material, shader: undefined, uniforms: {tint: [1, 0, 0]}});
    expect(inspect).toThrow(/uniforms require a shader/);
    for (const field of ['fragment', 'lightmap', 'baseColorFactor', 'baseTexture', 'toonRamp', 'toonOutline', 'toonInteriorInk']) {
      put('a.material.json', {...material, [field]: {}});
      expect(inspect).toThrow(new RegExp(`${field} cannot be combined with a Godot shader`));
    }
    put('a.material.json', {...material, alphaMode: 'opaque'});
    expect(inspect).toThrow(/alphaMode cannot be combined with a Godot shader/);
  });
});

const suffix = process.platform === 'win32' ? '.exe' : '';
const defaultTools = resolve(import.meta.dir, '../dist');
const godotDirectory = process.env.DOMIRO_TEST_GODOT_SHADER_DIR ?? defaultTools;
const glslangDirectory = process.env.DOMIRO_TEST_GLSLANG_DIR ?? defaultTools;
const haveGodot = process.env.DOMIRO_TEST_GODOT_SHADER_DIR !== undefined || fs.existsSync(join(godotDirectory, `domiro-godot-shader${suffix}`));
const haveGlslang = process.env.DOMIRO_TEST_GLSLANG_DIR !== undefined || fs.existsSync(join(glslangDirectory, `glslangValidator${suffix}`));

test.if(haveGodot)('real Godot codegen validates both suffixes, supported profile, and scoped material overrides', () => {
  fixture((project, _base, put) => {
    const inspect = () => inspectScene(project, undefined, {godotDirectory});
    const metadata = inspect().materials?.map(row => row.shader);
    expect(metadata).toEqual(Array.from({length: 2}, () => ({mode: 'spatial', usesVertex: false, uniforms: [
      {name: 'tint', scope: 'material', type: 'vec3', value: [0, 0, 1]},
      {name: 'gain', scope: 'instance', type: 'float', value: [0.5]},
    ]})));
    expect(() => createShaderPacker(project)(metadata![0]!, 'canvas_item')).toThrow(/expected canvas_item shader metadata, found spatial/);
    put('a.material.json', {...material, uniforms: {tint: [0.25, 1, 0]}});
    expect(inspect().materials?.map(row => row.shader?.uniforms[0]?.value)).toEqual([[0.25, 1, 0], [0, 0, 1]]);
    for (const [uniforms, diagnostic] of [
      [{gain: 0.25}, /instance uniforms cannot be overridden/],
      [{extra: 1}, /no such declared shader uniform/],
      [{tint: [0, 1]}, /expected a vec3 tuple/],
      [{tint: [0, 1, 1e-80]}, /without underflow to zero/],
    ] as const) {
      put('a.material.json', {...material, uniforms});
      expect(inspect).toThrow(diagnostic);
    }
    put('a.material.json', material);
    const invalid = [
      ['shader_type canvas_item;\nvoid fragment() { COLOR = vec4(1.0); }', /expected shader_type spatial/],
      [shader.replace('EMISSION =', 'ALPHA = 0.5; EMISSION =') + '\nvoid vertex() { POSITION = vec4(VERTEX, 1.0); }', /POSITION overrides cannot be combined with ALPHA/],
      [shader.replace('EMISSION =', 'ALPHA = 0.5; EMISSION =') +
        '\nvoid vertex() { PROJECTION_MATRIX[0][0] *= 2.0; }', /matrix overrides cannot be combined with ALPHA/],
      [shader.replace('EMISSION =', 'ALPHA = abs(VIEW.z); EMISSION =') + '\nvoid vertex() { VERTEX.x += gain; }', /view-dependent or lit ALPHA/],
      [shader.replace('unshaded, ', 'ambient_light_disabled, ').replace('EMISSION =', 'ALPHA = 0.5; EMISSION ='), /view-dependent or lit ALPHA/],
      [shader.replace('ALBEDO = mix', 'if (VIEW.x < 0.0) { discard; } ALBEDO = mix'), /discard requires view-independent/],
      [shader.replace('unshaded, ', 'ambient_light_disabled, ').replace('ALBEDO = mix', 'discard; ALBEDO = mix'),
        /discard requires view-independent unshaded/],
      [shader.replace('ALBEDO = mix', 'if (!FRONT_FACING) { discard; } ALBEDO = mix'), /discard requires view-independent/],
      [shader.replace('ALBEDO = mix', 'ALPHA = 0.5; discard; ALBEDO = mix'), /discard does not support ALPHA/],
      [shader.replace('ALBEDO = mix', 'discard; ALBEDO = mix') + '\nvoid vertex() { POSITION = vec4(VERTEX, 1.0); }',
        /discard cannot be combined with a vertex POSITION override/],
      [shader + '\nvoid light() {}', /light/i],
      [shader.replace('void fragment() {', 'void fragment() { return;'), /return.*fragment/i],
      [shader.replace('uniform vec3 tint = vec3(0.0, 0.0, 1.0);', 'global uniform vec3 tint;'), /global|scope/i],
      [shader.replace('uniform vec3 tint = vec3(0.0, 0.0, 1.0);', 'uniform vec3 tint = unknown_name;'), /unknown_name|constant/i],
    ] as const;
    for (const [source, diagnostic] of invalid) {
      fs.writeFileSync(join(project, 'swatch.gdshader'), source);
      expect(inspect).toThrow(diagnostic);
    }
  });
}, 30_000);

const driver = `
import { inspectScene } from ${JSON.stringify(new URL('./assets.ts', import.meta.url).href)};
import { createShaderInspector, createShaderPacker } from ${JSON.stringify(new URL('./render-shader.ts', import.meta.url).href)};
import { canvasShaderWrapper } from ${JSON.stringify(new URL('./render-canvas-shader.ts', import.meta.url).href)};
import { inspectTextureBlits } from ${JSON.stringify(new URL('./render-blit.ts', import.meta.url).href)};
import { compileRenderScene } from ${JSON.stringify(new URL('./render-scene.ts', import.meta.url).href)};
const { project, options, blits, canvas } = JSON.parse(process.env.DOMIRO_SHADER_TEST);
try {
  if (canvas) {
    const absolute = project + '/' + canvas;
    const shader = createShaderInspector(project, options)({path: canvas, absolute}, 'canvas_item');
    const resource = createShaderPacker(project, options, {canvas_item: canvasShaderWrapper})(shader, 'canvas_item');
    console.log(resource.content.toString('utf8'));
  } else {
    const passes = blits ? inspectTextureBlits(project, blits, createShaderInspector(project, options)) : [];
    const result = compileRenderScene(project, inspectScene(project, undefined, options), [], undefined, undefined, options, passes);
    console.log(JSON.stringify({...result, resources: result.resources.map(({path, content}) => [path, content.toString('utf8')])}));
  }
} catch (error) {
  console.error(error.message);
  process.exitCode = 1;
}
`;

test.if(haveGodot && haveGlslang)('packs IN_SHADOW_PASS for actual vertex use and existing shadow fragment coverage', () => {
  fixture((project, base) => {
    const options = {godotDirectory, glslangDirectory};
    const header = 'shader_type spatial; render_mode unshaded;';
    const vertex = 'bool shadow_branch() { return IN_SHADOW_PASS; } void vertex() { if (shadow_branch()) { UV.x += 0.5; } }';
    const fragment = 'void fragment() { ALBEDO = vec3(UV, 1.0); }';
    const writerPath = join(project, 'swatch.gdshader'), readerPath = join(project, 'swatch.shader');
    fs.writeFileSync(readerPath, `${header} void fragment() { if (IN_SHADOW_PASS && UV.x > 0.5) { discard; } ALBEDO = vec3(1.0); }`);
    for (const source of [
      `${header} ${vertex} void fragment() { ALPHA = 0.5; }`,
      `${header} bool shadow_branch() { return IN_SHADOW_PASS; }
       void vertex() { if (shadow_branch()) { VERTEX.xy += VIEWPORT_SIZE; } } ${fragment}`,
      `${header} void vertex() { if (IN_SHADOW_PASS) { POSITION = vec4(VERTEX, 1.0); } } ${fragment}`,
      `${header} void vertex() { if (IN_SHADOW_PASS) { POINT_SIZE = 2.0; } } ${fragment}`,
    ]) {
      fs.writeFileSync(writerPath, source);
      expect(() => inspectScene(project, undefined, options)).toThrow(/vertex IN_SHADOW_PASS requires an authored opaque triangle/);
    }
    fs.writeFileSync(writerPath, `${header} ${vertex} ${fragment}`);
    expect(inspectScene(project, undefined, options).materials!.map(row => row.shader?.shadowVertex)).toEqual([true, undefined]);
    const pack = () => {
      const result = spawnSync(process.execPath, ['--no-env-file', '--eval', driver], {
        cwd: base, encoding: 'utf8', timeout: 70_000, maxBuffer: 4 * 1024 * 1024,
        env: {...process.env, DOMIRO_SHADER_TEST: JSON.stringify({project, options})},
      });
      if (result.status !== 0) throw Error(result.stderr || result.error?.message || String(result.signal));
      const {resources}: {resources: [string, string][]} = JSON.parse(result.stdout);
      return resources.map(([, text]) => text);
    };
    const [vertexProgram, cutoutProgram] = pack();
    expect(vertexProgram).toMatch(/^meta shadow_vertex 1$/m);
    expect(vertexProgram).toMatch(/^stage vk vertex 4 03022307/m);
    expect(vertexProgram).not.toMatch(/^stage vk shadow_fragment /m);
    expect(cutoutProgram).not.toMatch(/^meta shadow_vertex /m);
    expect(cutoutProgram).toMatch(/^stage vk shadow_fragment 0 03022307/m);
    fs.writeFileSync(readerPath, `shader_type spatial; render_mode ambient_light_disabled;
      ${fragment} void light() { if (IN_SHADOW_PASS) { DIFFUSE_LIGHT += ALBEDO; } }`);
    const [, litProgram] = pack();
    expect(litProgram).not.toMatch(/^meta shadow_vertex |^stage vk shadow_fragment /m);
  });
}, 120_000);

test.if(haveGodot && haveGlslang)('packs authored fragment DEPTH for both color and ownership', () => {
  fixture((project, base) => {
    const options = {godotDirectory, glslangDirectory};
    const header = 'shader_type spatial; render_mode unshaded;';
    const path = join(project, 'swatch.gdshader');
    for (const source of [
      `${header} void fragment() { ALBEDO = vec3(DEPTH); }`,
      `${header} void fragment() { DEPTH = abs(VIEW.z); }`,
      `${header} void fragment() { DEPTH = 0.5; ALPHA = 0.5; }`,
      `${header} void vertex() { PROJECTION_MATRIX[0][0] *= 2.0; } void fragment() { DEPTH = 0.5; }`,
      `${header} void vertex() { POSITION = vec4(VERTEX,1.0); } void fragment() { DEPTH = 0.5; }`,
      `${header} void vertex() { if (IN_SHADOW_PASS) { VERTEX.x += 2.0; } } void fragment() { DEPTH = 0.5; }`,
      `${header} uniform sampler2D buffer_tex : hint_screen_texture; void fragment() { DEPTH = texture(buffer_tex, UV).r; }`,
      'shader_type spatial; render_mode unshaded, depth_test_disabled; void fragment() { DEPTH = 0.5; }',
      'shader_type spatial; render_mode unshaded, wireframe; void fragment() { DEPTH = 0.5; }',
    ]) {
      fs.writeFileSync(path, source);
      expect(() => inspectScene(project, undefined, options)).toThrow(/spatial DEPTH requires/);
    }
    fs.writeFileSync(path, `${header}
      uniform float offset = 0.25;
      void fragment() {
        if (UV.y > 0.75) { discard; }
        if (UV.x >= 0.25) { DEPTH = FRAGCOORD.z + offset; }
        ALBEDO = vec3(UV,1.0) + NODE_POSITION_WORLD;
      }`);
    expect(inspectScene(project, undefined, options).materials!.map(m => m.shader?.fragmentDepth)).toEqual([true, undefined]);
    const result = spawnSync(process.execPath, ['--no-env-file', '--eval', driver], {
      cwd: base, encoding: 'utf8', timeout: 70_000, maxBuffer: 4 * 1024 * 1024,
      env: {...process.env, DOMIRO_SHADER_TEST: JSON.stringify({project, options})},
    });
    if (result.status !== 0) throw Error(result.stderr || result.error?.message || String(result.signal));
    const {resources}: {resources: [string, string][]} = JSON.parse(result.stdout);
    const [depth, ordinary] = resources.map(([, text]) => text);
    expect(depth).toMatch(/^meta fragment_depth 1$/m);
    expect(depth).not.toMatch(/^stage \w+ particle(?:_fog)?_fragment /m);
    expect(ordinary).not.toMatch(/^meta fragment_depth /m);
    for (const name of ['fragment', 'pick_fragment']) {
      const hex = depth.match(new RegExp(`^stage vk ${name} 0 ([0-9a-f]+)$`, 'm'))?.[1];
      if (!hex) throw Error(`missing Vulkan ${name} variant 0`);
      const spv = Buffer.from(hex, 'hex');
      let depthReplacing = false, killsFragment = false;
      for (let at = 20; at < spv.length;) {
        const instruction = spv.readUInt32LE(at), words = instruction >>> 16;
        if (!words) throw Error('invalid SPIR-V instruction');
        const op = instruction & 0xffff;
        if (op === 16 && words === 3 && spv.readUInt32LE(at + 8) === 12) depthReplacing = true; // OpExecutionMode DepthReplacing
        if (op === 252) killsFragment = true; // OpKill
        at += words * 4;
      }
      expect([depthReplacing, killsFragment]).toEqual([true, true]);
    }
  });
}, 120_000);

test.if(haveGodot && haveGlslang)('packs spatial stencil groups as metadata only and rejects unrelated pass combinations', () => {
  fixture((project, base, put) => {
    const options = {godotDirectory, glslangDirectory};
    const save = (path: string, source: string) => fs.writeFileSync(join(project, path), source);
    const lower = () => compileRenderScene(project, inspectScene(project, undefined, options), [], undefined, undefined, options);
    const readerBody = 'void fragment() { ALBEDO = vec3(0.0, 0.5, 1.0); ALPHA = 0.75; }';
    const header = 'shader_type spatial; render_mode unshaded;';
    const reader = (ref: number, compare = 'equal') => save('swatch.shader', `${header} stencil_mode read, compare_${compare}, ${ref}; ${readerBody}`);
    save('swatch.gdshader', `${header} stencil_mode write, 7; void fragment() { ALBEDO = vec3(1.0); ALPHA = 0.0; }`);
    reader(8);
    expect(lower).toThrow(/b\.material\.json: spatial stencil reader reference 8 has no matching authored writer/);
    reader(7, 'not_equal');
    const run = () => {
      const result = spawnSync(process.execPath, ['--no-env-file', '--eval', driver], {
        cwd: base, encoding: 'utf8', timeout: 70_000, maxBuffer: 4 * 1024 * 1024,
        env: {...process.env, DOMIRO_SHADER_TEST: JSON.stringify({project, options})},
      });
      if (result.status !== 0) throw Error(result.stderr || result.error?.message || String(result.signal));
      const {resources}: {resources: [string, string][]} = JSON.parse(result.stdout);
      return resources.map(([, text]) => text);
    };
    const archives = run();
    const writeArchive = archives.find(text => text.includes('\nmeta stencil_op write\n'))!;
    const readArchive = archives.find(text => text.includes('\nmeta stencil_op read\n'))!;
    const stencilRows = (text: string) => text.split('\n').filter(row => row.startsWith('meta stencil_')).sort();
    expect(stencilRows(writeArchive)).toEqual(['meta stencil_op write', 'meta stencil_ref 7']);
    expect(stencilRows(readArchive)).toEqual(['meta stencil_compare not_equal', 'meta stencil_op read', 'meta stencil_ref 7']);
    save('swatch.shader', `${header} ${readerBody}`);
    const baseline = run().find(text => !text.includes('\nmeta stencil_'))!;
    const stageKeys = (text: string) => Array.from(text.matchAll(/^stage (\w+ \w+ \d+) /gm), match => match[1]);
    expect(stageKeys(readArchive)).toEqual(stageKeys(baseline));
    expect(stageKeys(writeArchive)).toEqual(stageKeys(baseline));

    const stem = {format: 'domiro.scene/1', instances: [{id: 'mesh', model: 'shape.model.json'}]};
    const rejectScene = () => expect(lower).toThrow(/spatial stencil cannot be combined/);
    save('mist.gdshader', 'shader_type fog; void fog() { DENSITY = 0.5; }');
    save('dust.gdshader', 'shader_type particles; void process() { VELOCITY.x = 0.0; }');
    for (const extra of [
      {fogVolumes: [{id: 'mist', shader: 'mist.gdshader'}]},
      {particles: [{id: 'dust', shader: 'dust.gdshader', amount: 1, lifetime: 1}]},
      {lights: [{id: 'lamp', type: 'omni', position: [0, 0, 1], shadows: true}]},
    ]) {
      put('view.scene.json', {...stem, ...extra});
      rejectScene();
    }
    put('view.scene.json', stem);
    put('dots.mesh', {format: 'domiro.mesh/1', primitive: 'points', vertices: [{id: 'p', position: [0, 0, 0]}]});
    put('shape.model.json', {format: 'domiro.model/1', meshes: ['shape.mesh', 'dots.mesh']});
    rejectScene();
    put('shape.model.json', {format: 'domiro.model/1', meshes: ['shape.mesh']});
    put('b.material.json', {format: 'domiro.material/1', toonOutline: {thickness: 0.125, color: [0, 0, 0]}});
    rejectScene();
    put('b.material.json', {...material, shader: 'swatch.shader'});
    for (const hint of ['hint_screen_texture', 'hint_depth_texture']) {
      save('swatch.shader', `${header} uniform sampler2D viewport : ${hint}, filter_nearest, repeat_disable;
        void fragment() { ALBEDO = texture(viewport, SCREEN_UV).rgb; }`);
      rejectScene();
    }
    reader(7);

    const marker = {format: 'domiro.project/1', application: {id: 'shader.test', entryScene: 'view.scene.json'}};
    for (const rendering of [{directionalShadows: true}, {temporalAA: true}, {msaa: 4}]) {
      put('domiro.project.json', {...marker, profiles: {quality: {rendering}}});
      expect(() => compileScenePackage(project, {profile: 'quality', shaderTools: options}))
        .toThrow(/spatial stencil cannot be combined with directionalShadows, temporalAA, or MSAA > 1/);
    }
  });
}, 120_000);

test.if(haveGodot && haveGlslang)('real pack validates GL, includes four Vulkan variants, and deduplicates shader aliases independently of material values', () => {
  fixture((project, base, put) => {
    const run = (glslangPath: string, blits?: unknown[]) => spawnSync(process.execPath, ['--no-env-file', '--eval', driver], {
      cwd: base, encoding: 'utf8', timeout: 70_000, maxBuffer: 4 * 1024 * 1024,
      env: {...process.env, DOMIRO_SHADER_TEST: JSON.stringify({project, blits, options: {godotDirectory, glslangDirectory: glslangPath}})},
    });
    const missing = run(base);
    expect(missing.status).toBe(1);
    expect(missing.stderr).toMatch(/missing Domiro private shader tool .*glslangValidator/);
    put('a.material.json', {...material, uniforms: {tint: [1, 0, 0]}});
    const pack = () => {
      const result = run(glslangDirectory);
      if (result.status !== 0) throw Error(result.stderr || result.error?.message || `shader pack did not exit successfully: ${result.signal ?? result.status}`);
      return JSON.parse(result.stdout) as {content: string; resources: [string, string][]; materialShader?: true};
    };
    const compiled = pack();
    expect(compiled.materialShader).toBe(true);
    expect(compiled.resources).toHaveLength(1);
    const [[path, text]] = compiled.resources;
    expect(path).toBe(`shader-${createHash('sha256').update(text).digest('hex')}.dsh`);
    expect(compiled.content).toStartWith('DOMIRO_SCENE 7\n');
    expect(compiled.content).toContain(`SHADER ${path} 2 1 0 0 0.5\n`);
    expect(compiled.content).toContain(`SHADER ${path} 2 0 0 1 0.5\n`);
    const [header, mode, cull, alpha, tint, gain, gl, ...variants] = text.trimEnd().split('\n');
    expect([header, mode, cull, alpha, tint, gain]).toEqual([
      'DOMIRO_SHADER 2', 'mode spatial', 'meta cull disabled', 'meta alpha 0', 'uniform tint M 3 0 0 1', 'uniform gain I 1 0.5',
    ]);
    expect(gl).toMatch(/^stage gl fragment 0 (?:[a-f0-9]{2})+$/);
    expect(variants.map(row => row.split(' ', 4).join(' '))).toEqual([
      'stage vk fragment 0', 'stage vk fragment 1', 'stage vk fragment 2', 'stage vk fragment 3',
    ]);
    expect(variants.every(row => row.split(' ')[4].startsWith('03022307'))).toBe(true);
    expect(new Set(variants.map(row => row.split(' ')[4])).size).toBe(4);
    put('a.material.json', {...material, shader: 'swatch.shader', uniforms: {tint: [1, 0, 0]}});
    expect(pack()).toEqual(compiled);
    put('a.material.json', {...material, uniforms: {tint: [1, 0, 0]}});
    fs.writeFileSync(join(project, 'swatch.gdshader'), shader.replace('ALBEDO = mix', 'ALBEDO = ALPHA * mix'));
    fs.writeFileSync(join(project, 'swatch.shader'),
      shader.replace('ALBEDO = mix', 'ALPHA = FRONT_FACING ? 0.75 : 0.25;\n        ALBEDO = mix'));
    const transparent = pack();
    expect(transparent.resources).toHaveLength(2);
    for (const [name, program] of transparent.resources) {
      expect(name).not.toBe(path);
      expect(program).toStartWith('DOMIRO_SHADER 2\nmode spatial\nmeta cull disabled\nmeta alpha 1\n');
      expect(program).toMatch(/^stage vk pick_fragment 0 03022307[0-9a-f]+$/m);
      expect(transparent.content).toContain(`material opaque 1 1 1 1 -1 -1 SHADER ${name} 2`);
    }
    const lit = shader.replace('unshaded, ', 'ambient_light_disabled, ');
    fs.writeFileSync(join(project, 'swatch.gdshader'), lit);
    fs.writeFileSync(join(project, 'swatch.shader'), `${lit}\nvoid light() {
      DIFFUSE_LIGHT += LIGHT_COLOR * ATTENUATION * max(dot(NORMAL, LIGHT), 0.0);
    }`);
    const lighting = pack();
    expect(lighting.resources.map(([, program]) => program.match(/^meta spatial_abi .*$/m)?.[0]))
      .toEqual(['meta spatial_abi view1', 'meta spatial_abi view1']);
    for (const [, program] of lighting.resources) {
      expect(program).not.toContain('stage vk pick_fragment');
      expect([...program.matchAll(/^stage vk fragment ([0-3]) 03022307/gm)].map(match => match[1])).toEqual(['0', '1', '2', '3']);
    }
    const displaced = `${shader}\nvoid vertex() { VERTEX.x += gain; NORMAL = normalize(NORMAL); }`;
    for (const ext of ['.gdshader', '.shader']) fs.writeFileSync(join(project, `swatch${ext}`), displaced);
    const vertexPack = pack();
    expect(vertexPack.content).toStartWith('DOMIRO_SCENE 8\n');
    const [[, vertexProgram]] = vertexPack.resources;
    expect(vertexProgram).toMatch(/^meta vertex 1$/m);
    expect(vertexProgram).toMatch(/^stage gl vertex 0 [0-9a-f]+$/m);
    expect(vertexProgram).toMatch(/^stage vk vertex 0 03022307[0-9a-f]+$/m);
    expect(vertexProgram).toMatch(/^stage vk pick_vertex 0 03022307[0-9a-f]+$/m);
    expect(vertexProgram).toMatch(/^stage vk vertex 4 03022307[0-9a-f]+$/m);
    expect(vertexProgram).not.toContain('stage vk pick_fragment');

    const translucentDisplaced = displaced.replace('ALBEDO = mix', 'ALPHA = UV.x * gain;\n        ALBEDO = mix');
    for (const ext of ['.gdshader', '.shader']) fs.writeFileSync(join(project, `swatch${ext}`), translucentDisplaced);
    const deformedAlpha = pack();
    expect(deformedAlpha.content).toStartWith('DOMIRO_SCENE 8\n');
    const [[deformedAlphaPath, deformedAlphaProgram]] = deformedAlpha.resources;
    expect(deformedAlpha.content).toContain(`SHADER ${deformedAlphaPath} 2 1 0 0 0.5`);
    expect(deformedAlphaProgram).toMatch(/^meta alpha 1$/m);
    expect(deformedAlphaProgram).toMatch(/^meta vertex 1$/m);
    expect(deformedAlphaProgram).not.toContain('meta writes_position');
    for (const stage of ['vertex 4', 'pick_vertex 0', 'pick_fragment 0']) {
      expect(deformedAlphaProgram).toMatch(new RegExp(`^stage vk ${stage} 03022307[0-9a-f]+$`, 'm'));
    }

    const samplerSource = `shader_type spatial;
render_mode unshaded;
uniform sampler2D color_map : source_color, filter_nearest, repeat_disable;
uniform float gain = 1.0;
uniform sampler2D data_map;
vec4 sample_at(sampler2D tex, vec2 uv) { return texture(tex, uv); }
void fragment() {
  vec4 sampled = sample_at(color_map, UV);
  ALBEDO = sampled.rgb * texture(data_map, UV2).rgb * gain;
  ALPHA = sampled.a;
}`;
    for (const ext of ['.gdshader', '.shader']) fs.writeFileSync(join(project, `swatch${ext}`), samplerSource);
    const textureNames = ['color map.tga', 'data.tga'];
    const assets = textureNames.map((name, i) => {
      const bytes = Buffer.from([0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 32, 0x28, 10, 30, 80 + i, 255]);
      fs.writeFileSync(join(project, name), bytes);
      return `texture-${createHash('sha256').update(bytes).digest('hex')}.tga`;
    });
    put('a.material.json', {...material, uniforms: {data_map: 'data.tga', color_map: 'color map.tga', gain: 0.25}});
    put('b.material.json', {...material, shader: 'swatch.shader', uniforms: {color_map: 'data.tga', data_map: 'color map.tga'}});
    const sampled = pack();
    expect(sampled.content).toStartWith('DOMIRO_SCENE 9\n');
    expect(sampled.content.split('\n').filter(line => line.startsWith('sealed_texture '))).toEqual(assets.map(name => `sealed_texture ${name}`));
    const [[sampledPath, samplerProgram]] = sampled.resources.filter(([name]) => name.endsWith('.dsh'));
    expect(sampled.content).toContain(`SHADER ${sampledPath} 1 0.25 SAMPLERS 2 0 1\n`);
    expect(sampled.content).toContain(`SHADER ${sampledPath} 1 1 SAMPLERS 2 1 0\n`);
    expect(samplerProgram).toContain('\nsampler color_map srgb nearest clamp\nsampler data_map data linear_mipmap repeat\n');
    expect(samplerProgram).toMatch(/^stage vk pick_fragment 0 03022307[0-9a-f]+$/m);
    const glSource = Buffer.from(samplerProgram.match(/^stage gl fragment 0 ([0-9a-f]+)$/m)![1]!, 'hex').toString('utf8');
    expect(glSource).not.toContain('uniform sampler2D');

    const cutout = samplerSource.replace('ALPHA = sampled.a;', 'if (sampled.a < 0.5) { discard; }') +
      '\nvoid vertex() { UV += vec2(gain); }';
    fs.writeFileSync(join(project, 'swatch.gdshader'), cutout);
    fs.writeFileSync(join(project, 'swatch.shader'), cutout);
    const cutoutPackage = pack();
    const [[, cutoutProgram]] = cutoutPackage.resources.filter(([name]) => name.endsWith('.dsh'));
    expect(cutoutProgram).toMatch(/^meta discard 1$/m);
    for (const stage of ['shadow_vertex', 'shadow_fragment', 'pick_fragment']) {
      expect(cutoutProgram).toMatch(new RegExp(`^stage vk ${stage} 0 03022307[0-9a-f]+$`, 'm'));
    }

    const inspect = () => inspectScene(project, undefined, {godotDirectory});
    put('a.material.json', {...material, uniforms: {data_map: 'data.tga'}});
    expect(inspect).toThrow(/color_map: missing required spatial sampler binding/);
    put('a.material.json', {...material, uniforms: {color_map: 3, data_map: 'data.tga'}});
    expect(inspect).toThrow(/color_map: expected a non-empty string/);
    put('a.material.json', {...material, uniforms: {color_map: '../color map.tga', data_map: 'data.tga'}});
    expect(inspect).toThrow(/color_map: expected a project-root-relative path/);
    put('a.material.json', {...material, uniforms: {color_map: 'color map.tga', data_map: 'data.tga'}});
    fs.writeFileSync(join(project, 'copy.shader'), 'shader_type texture_blit; void blit() { COLOR0 = vec4(1.0); }');
    const conflict = run(glslangDirectory, [{id: 'copy', shader: 'copy.shader', sources: ['data.tga'], targets: ['color map.tga'], rect: [0, 0, 1, 1]}]);
    expect(conflict.status).toBe(1);
  });
}, 180_000);

test.if(haveGodot && haveGlslang)('packs reject modern calls only in emitted OpenGL GLSL 330 stages', () => {
  fixture((project, base, put) => {
    const run = (canvas?: string) => spawnSync(process.execPath, ['--no-env-file', '--eval', driver], {
      cwd: base, encoding: 'utf8', timeout: 20_000,
      env: {...process.env, DOMIRO_SHADER_TEST: JSON.stringify({project, canvas, options: {godotDirectory, glslangDirectory}})},
    });
    const save = (path: string, source: string | Buffer) => fs.writeFileSync(join(project, path), source);
    const reject = (result: ReturnType<typeof run>, at: RegExp) => {
      expect(result.status).toBe(1);
      expect(result.stderr).toMatch(at);
      expect(result.stderr).toContain('required OpenGL GLSL 330 core stage');
    };
    put('a.material.json', {...material, uniforms: {tex:'data.tga'}});
    save('data.tga', Buffer.from([0,0,2,0,0,0,0,0,0,0,0,0,1,0,1,0,32,0x28,10,30,80,255]));
    const preamble = 'shader_type spatial; render_mode unshaded; uniform sampler2D tex;\n';
    save('helper.gdshaderinc', 'vec2 lod_for(sampler2D image, vec2 uv) { return textureQueryLod(image, uv); }\n');
    save('swatch.gdshader', preamble + '#include "res://helper.gdshaderinc"\nvoid fragment() { ALBEDO = vec3(lod_for(tex, UV),0.0); }\n');
    reject(run(), /swatch\.gdshader: spatial fragment \(variant 0\): textureQueryLod\(\)/);
    save('swatch.gdshader', preamble + 'void fragment() { ALBEDO = vec3(float(textureQueryLevels(tex))); }\n');
    reject(run(), /swatch\.gdshader: spatial fragment \(variant 0\): textureQueryLevels\(\)/);
    save('swatch.gdshader', preamble + 'void vertex() { VERTEX.x = fma(UV.x, VERTEX.x, 0.25); }\nvoid fragment() { ALBEDO = texture(tex,UV).rgb; }');
    reject(run(), /swatch\.gdshader: spatial vertex \(variant 0\): fma\(\)/);
    save('quad.gdshader', 'shader_type canvas_item; void fragment() { COLOR.r = fwidthFine(UV.x); }');
    reject(run('quad.gdshader'), /quad\.gdshader: canvas_item fragment \(variant 0\): fwidthFine\(\)/);
  });
}, 90_000);

test.if(haveGodot)('Godot active includes are confined and invalidate reused shader inspection', () => {
  fixture((project, base) => {
    const inspect = createShaderInspector(project, {godotDirectory});
    const putText = (path: string, source: string) => fs.writeFileSync(join(project, path), source);
    const inspectFile = (path: string) => inspect({path, absolute: join(project, path)}, 'spatial');
    const input = 'sub/preprocess.gdshader';
    const main = `shader_type spatial;
render_mode unshaded;
#define LOAD_COLOR
#ifdef LOAD_COLOR
#include "../defs/shared.gdshaderinc"
#else
#include "../../must-not-read.gdshaderinc"
#endif
void fragment() { ALBEDO = tint; }
`;
    for (const dir of ['sub', 'defs']) fs.mkdirSync(join(project, dir));
    putText(input, main);
    putText('defs/shared.gdshaderinc', '#include "res://defs/leaf.gdshaderinc"\n');
    putText('defs/leaf.gdshaderinc', '#define RGB(a,b,c) vec3(a,b,c)\nuniform vec3 tint = RGB(1.0,0.0,0.0);\n');
    expect(inspectFile(input).uniforms[0]?.value).toEqual([1, 0, 0]);
    putText('defs/leaf.gdshaderinc', '#define RGB(a,b,c) vec3(a,b,c)\nuniform vec3 tint = RGB(0.0,1.0,0.0);\n');
    expect(inspectFile(input).uniforms[0]?.value).toEqual([0, 1, 0]);
    putText('defs/leaf.gdshaderinc', '#include "./shared.gdshaderinc"\n');
    expect(() => inspectFile(input)).toThrow(/cyclic.*include/i);
    const rejected = (target: string, diagnostic: RegExp) => {
      putText(input, `shader_type spatial;\n#include "${target}"\nrender_mode unshaded;\nvoid fragment() { ALBEDO=vec3(1.0); }\n`);
      expect(() => inspectFile(input)).toThrow(diagnostic);
    };
    for (const target of ['../../outside.gdshaderinc', 'https://example.invalid/a.gdshaderinc',
        '/outside.gdshaderinc', 'C:/outside.gdshaderinc', 'res://defs/leaf.shader', 'uid://something.gdshaderinc'])
      rejected(target, /invalid.*(?:path|include)|include.*(?:invalid|escape|project|relative|gdshaderinc)/i);
    rejected('../defs/absent.gdshaderinc', /absent\.gdshaderinc: cannot resolve shader source/);
    fs.mkdirSync(join(base, 'outside'));
    fs.writeFileSync(join(base, 'outside', 'alias.gdshaderinc'), '#error must not reach this file\n');
    fs.symlinkSync(join(base, 'outside'), join(project, 'linked'), process.platform === 'win32' ? 'junction' : 'dir');
    rejected('res://linked/alias.gdshaderinc', /symlink or junction/);
    putText('defs/large.gdshaderinc', ' '.repeat(256 * 1024 + 1));
    rejected('../defs/large.gdshaderinc', /at most 262144 bytes/);
    for (let i = 0; i < 5; ++i) putText(`defs/aggregate-${i}.gdshaderinc`, `// ${i} ${' '.repeat(255 * 1024)}\n`);
    const preamble = 'shader_type spatial;\nrender_mode unshaded;\n';
    const fragment = '\nvoid fragment() { ALBEDO = vec3(1.0); }\n';
    const aggregate = Array.from({length: 5}, (_, i) => `#include "../defs/aggregate-${i}.gdshaderinc"`).join('\n');
    putText(input, preamble + aggregate + fragment);
    expect(() => inspectFile(input)).toThrow(/1 MiB.*budget/);
    const includes = Array.from({length: 33}, (_, i) => {
      putText(`defs/deps-${i}.gdshaderinc`, `// dependency ${i}\n`);
      return `#include "res://defs/deps-${i}.gdshaderinc"`;
    });
    putText(input, preamble + includes.join('\n') + fragment);
    expect(() => inspectFile(input)).toThrow(/include.*(?:file limit|distinct active includes)|32 distinct active includes/i);
  });
}, 60_000);

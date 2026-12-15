import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { mkdirSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { asGlb, texturedSkinFixture } from './imported-gltf-fixture';

const [cliArg, workArg] = process.argv.slice(2);
assert(cliArg && workArg && process.getuid?.() !== 0, 'usage: bun imported-gltf-author.ts <compiled-cli> <new-workdir> (nonroot Linux)');
const cli = resolve(cliArg), work = resolve(workArg);
const source = join(work, 'author'), input = join(work, 'textured-skin.glb'), cache = join(work, 'cache');
const packed = join(work, 'export'), marker = 'app.manifest.json';
mkdirSync(work);
const { doc, binary } = texturedSkinFixture();
writeFileSync(input, asGlb(doc, binary));
function execute(exe: string, ...args: string[]) {
  const result = Bun.spawnSync([exe, ...args], { stdout: 'pipe', stderr: 'pipe', timeout: 25_000 });
  assert.equal(result.exitCode, 0, `${exe} ${args.join(' ')}: ${result.stderr}`);
  return result.stdout.toString();
}
const invoke = (...args: string[]) => JSON.parse(execute(cli, ...args));
const read = (path: string) => JSON.parse(readFileSync(path, 'utf8'));
const save = (path: string, value: unknown) => writeFileSync(path, `${JSON.stringify(value, null, 2)}\n`);
const sha = (bytes: Uint8Array) => createHash('sha256').update(bytes).digest('hex');

const imported = invoke('import', 'gltf', input, source);
assert.match(imported.warnings[0], /geometric face normals/);
const projectPath = join(source, 'domiro.project.json');
const project = read(projectPath);
assert.deepEqual(Object.keys(project.deformation[0].clips).sort(), ['animation-0', 'rest']);
const clipPath = join(source, project.deformation[0].clips['animation-0']);
// Stretch only the authored test clip to leave a wide real-time pixel probe window.
const clip = read(clipPath);
type ClipKey = { time: number; value: unknown };
const stretch = (keys: ClipKey[]) => keys.map(key => ({ ...key, time: key.time * 2 }));
save(clipPath, {
  ...clip, duration: 2, markers: [{ name: 'arrived', time: 2 }],
  tracks: clip.tracks.map(({ joint, ...channels }: { joint: string; [key: string]: unknown }) =>
    ({ joint, ...Object.fromEntries(Object.entries(channels).map(([name, keys]) => [name, stretch(keys as ClipKey[])])) })),
  morphWeights: Object.fromEntries(Object.entries(clip.morphWeights).map(([name, keys]) => [name, stretch(keys as ClipKey[])])),
});
save(join(source, 'move.action.json'), {
  format: 'domiro.action/1', id: 'move', plan: {
    lane: 'foreground', channels: [], root: { op: 'sequence', children: [
      { op: 'playUntilMarker', instance: 'node-0', clip: 'animation-0', marker: 'arrived', timeoutMs: 5000 },
      { op: 'emit', marker: 'settled' },
    ] },
  },
});
save(projectPath, {
  ...project,
  camera: { projection: 'orthographic', eye: [0, 0, 6], target: [0, 0, 0], orthoHeight: 2 },
  display: { surfaces: [{ id: 'main', viewport: 'desktop', layer: 'regular', borderless: true, resizable: false,
    extent: { mode: 'fixed', unit: 'dip', width: 320, height: 240 } }] },
  actions: { sources: ['move.action.json'] },
  mcp: { tools: [{ name: 'move', action: 'move', description: 'Play imported animation to its terminal marker',
    inputSchema: { type: 'object', additionalProperties: false, properties: {} } }] },
  events: { public: [{
    type: 't08.settled.v1', description: 'Both imported surfaces reached the terminal pose',
    visibility: 'public', scope: 'current-user', publisher: { action: 'move', marker: 'settled' },
    payloadSchema: { type: 'object', properties: { result: { enum: ['arrived'] } }, required: ['result'], additionalProperties: false },
    payload: { result: 'arrived' },
  }] },
});

function previewSnapshot() {
  const { directory, revision } = invoke('scene', 'cache', '--project', source, '--output', cache);
  const files = Object.fromEntries(readdirSync(directory).sort().map(path => [path, sha(readFileSync(join(directory, path)))]));
  return { directory, revision, files };
}
const first = previewSnapshot();
rmSync(cache, { recursive: true });
const fresh = previewSnapshot();
assert.deepEqual(first, fresh, 'a cold preview cache should reproduce the same revision bytes');
invoke('build', '--project', source, '--output', packed);
for (const [path, digest] of Object.entries(fresh.files)) assert.equal(sha(readFileSync(join(packed, path))), digest, path);
const manifest = read(join(packed, marker));
assert.equal(manifest.renderScene, 'scene.render');
assert.deepEqual(manifest.deformation.map((d: { triangleOffset: number; triangleCount: number }) =>
  [d.triangleOffset, d.triangleCount]), [[1, 1], [2, 1]]);
assert.equal(Object.keys(fresh.files).filter(name => /^texture-/.test(name)).length, 1);
assert.equal(Object.keys(fresh.files).filter(name => /^pose-/.test(name)).length, 2);
assert.equal(manifest.revision, fresh.revision);
assert.ok(!manifest.behavior && !manifest.nativeFrame, 'must not require execution grants');

const poseTool = join(cli, '..', 'domiro-pose');
for (const { resource } of manifest.deformation) {
  for (const [time, expected] of [[null, [-.9, -.4, .1]], ['1', [-.4, -.4, .2]], ['2', [.1, -.4, .3]]] as const) {
    const pose = JSON.parse(execute(poseTool, '--asset', join(packed, resource), ...(time ? ['--clip', 'animation-0', '--time', time] : [])));
    const point = pose.positions[pose.sourceVertexIds.indexOf('v-0')];
    assert(point.every((v: number, i: number) => Math.abs(v - expected[i]) < 1e-6));
  }
}
const previewFrame = join(work, 'preview.tga'), releaseFrame = join(work, 'release.tga');
const player = join(packed, 'domiro-player');
const denied = Bun.spawnSync([cli, 'scene', 'render', '--project', source, '--backend', 'gpu',
  '--output', join(work, 'default-denied.tga')], { timeout: 25_000 });
assert.notEqual(denied.exitCode, 0);
assert.match(denied.stderr.toString(), /OpenGL driver is software/);
// Independent explicit operator invocations, not a CLI retry.
let gl = '';
for (const [dir, frame] of [[fresh.directory, previewFrame], [packed, releaseFrame]]) {
  const result = Bun.spawnSync([player, '--render-manifest', join(dir, marker), '--backend', 'gpu',
    '--gpu-backend', 'opengl', '--output', frame, '--allow-software-gl'], { timeout: 25_000 });
  gl = result.stderr.toString().trim();
  assert.equal(result.exitCode, 0, gl);
  assert.match(gl, /backend=opengl\ninterface=EGL\//);
  assert.match(gl, /known_software=yes/);
}
const frameSha = sha(readFileSync(previewFrame));
assert.equal(sha(readFileSync(releaseFrame)), frameSha, 'camera images must match');
rmSync(input);
rmSync(source, { recursive: true });
rmSync(cache, { recursive: true });
console.log(JSON.stringify({ revision: manifest.revision, files: fresh.files, frameSha, gl,
  cameraPath: 'fresh preview and release manifests via explicit player software EGL; public CLI default denied',
  numericSurfaces: 2, authorSourcesDeleted: true }));

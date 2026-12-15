// SPDX-License-Identifier: MIT
// From the repo root: bun animation/pose_smoke.ts <domiro-pose> <domiro-render>
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

const [poseProgram, renderProgram] = process.argv.slice(2);
if (!poseProgram || !renderProgram || process.argv.length !== 4) {
  throw Error('Usage: bun animation/pose_smoke.ts <domiro-pose> <domiro-render>');
}
const pose = resolve(poseProgram);
const render = resolve(renderProgram);
const root = resolve(import.meta.dir, '..');
const project = join(import.meta.dir, 'example');
const work = mkdtempSync(join(tmpdir(), 'domiro-pose-smoke-'));
function requireSuccess(...args: string[]) {
  const child = Bun.spawnSync(args, {cwd: root});
  assert.equal(child.exitCode, 0, `${args.join(' ')}: ${child.stderr.toString()}`);
  return child.stdout;
}
function assertNear(got: number[], expected: number[]) {
  assert.equal(got.length, 3);
  assert.ok(got.every((n, i) => Math.abs(n - expected[i]!) < 1e-9), `${got} != ${expected}`);
}
try {
  const compiled = requireSuccess(process.execPath, join(root, 'cli', 'domiro.ts'), 'scene', 'inspect', '--project', project);
  const inspectPath = join(work, 'compiled.json');
  writeFileSync(inspectPath, compiled);
  const mesh = JSON.parse(compiled.toString()).meshes[0];
  const args = ['--mesh', inspectPath, '--mesh-path', 'tail.mesh.json', '--rig', join(project, 'tail.rig.json'),
    '--skin', join(project, 'tail.skin.json'), '--clip', join(project, 'tail.clip.json')];
  const snapshot = (time: string, ...extra: string[]) => JSON.parse(requireSuccess(pose, ...args, '--time', time, ...extra).toString());
  const rest = snapshot('0');
  const half = snapshot('1');
  assert.equal(half.version, 1);
  assert.equal(half.coordinateSystem, 'right-handed-y-up');
  assert.deepEqual(half.triangles, mesh.triangles.map((t: {indices: number[]}) => t.indices));
  assert.deepEqual(half.sourceVertexIds, mesh.vertices.map((v: {sourceVertexId: string}) => v.sourceVertexId));
  const tipSlots: number[] = [];
  for (const [i, vertex] of mesh.vertices.entries()) {
    assertNear(rest.positions[i], vertex.position);
    if (vertex.sourceVertexId === 'tip') {
      tipSlots.push(i);
      assertNear(half.positions[i], [9.75, 25.75, 1]);
    } else {
      assertNear(half.positions[i], vertex.position);
    }
  }
  assert.equal(tipSlots.length, 2, 'fixture must create two compiled UV variants');
  assert.notDeepEqual(mesh.vertices[tipSlots[0]!].uv, mesh.vertices[tipSlots[1]!].uv);
  assert.deepEqual(snapshot('-1', '--loop'), half);

  const unbound = structuredClone(mesh);
  unbound.vertices[tipSlots[0]!].weights.unknown = 1;
  const invalidPath = join(work, 'invalid.json');
  writeFileSync(invalidPath, JSON.stringify(unbound));
  const bad = Bun.spawnSync([pose, '--mesh', invalidPath, ...args.slice(2), '--time', '1'], {cwd: root});
  assert.equal(bad.exitCode, 1);
  assert.match(bad.stderr.toString(), /unknown ID unknown/);
  assert.equal(bad.stdout.length, 0);

  const images = ['0', '1'].map((time) => {
    const triangles = join(work, `pose-${time}.tri`);
    const tga = join(work, `pose-${time}.tga`);
    requireSuccess(pose, ...args, '--time', time, '--format', 'tri', '--output', triangles);
    requireSuccess(render, triangles, tga, '120', '96');
    const image = readFileSync(tga);
    assert.equal(image.readUInt16LE(12), 120);
    assert.equal(image.readUInt16LE(14), 96);
    assert.equal(image[16], 32);
    assert.ok(image.subarray(18).some((v, i) => i % 4 === 3 && v === 255), 'native TGA must contain rendered pixels');
    return createHash('sha256').update(image).digest('hex');
  });
  assert.notEqual(images[0], images[1], 'native renderer must produce different rest and animated images');
  console.log(`Verified reconstructed UV seam, offset bind, two-bone pre-skin morph and native TGA change: ${images.join(' -> ')}`);
} finally {
  rmSync(work, {recursive: true, force: true});
}

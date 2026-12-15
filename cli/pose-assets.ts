import { createHash } from 'node:crypto';
import { readFileSync, realpathSync, statSync } from 'node:fs';
import { isAbsolute, relative, resolve, sep } from 'node:path';
import { meshDrawRows, type AffineTransform, type SceneInspection } from './assets';

type JsonObject = Record<string, unknown>;
type RenderMesh = SceneInspection['meshes'][number];

export type CompiledPoseAssets = {
  resources: { path: string; content: string }[];
  bindings: {
    instance: string;
    mesh: string;
    resource: string;
    transform: AffineTransform;
    clips: string[];
    jointInterpolation?: true;
    skinnedNormals?: true;
    morphNormals?: true;
  }[];
};

const decoder = new TextDecoder('utf-8', { fatal: true });

function fail(where: string, reason: string): never {
  throw Error(`${where}: ${reason}`);
}

function object(value: unknown, where: string, fields?: readonly string[]): JsonObject {
  if (value === null || typeof value !== 'object' || Array.isArray(value)) fail(where, 'expected an object');
  const result = value as JsonObject;
  if (fields) for (const key of Object.keys(result)) {
    if (!fields.includes(key)) fail(where, `unsupported field ${JSON.stringify(key)}`);
  }
  return result;
}

function array(value: unknown, where: string): unknown[] {
  if (!Array.isArray(value)) fail(where, 'expected an array');
  return value;
}

function text(value: unknown, where: string): string {
  if (typeof value !== 'string' || !value || value.trim() !== value || /[\u0000-\u001f\u007f]/.test(value)) {
    fail(where, 'expected a nonempty string without surrounding whitespace or control characters');
  }
  return value;
}

function inputPath(root: string, value: unknown, where: string): string {
  const input = text(value, where).replaceAll('\\', '/');
  if (input.startsWith('/') || input.includes(':') || input.split('/').includes('..')) {
    fail(where, `expected a project-root-relative path without parent traversal, got ${JSON.stringify(value)}`);
  }
  let absolute: string;
  try {
    absolute = realpathSync.native(resolve(root, input));
  } catch (error) {
    fail(where, `cannot resolve ${JSON.stringify(value)}: ${error instanceof Error ? error.message : String(error)}`);
  }
  const canonical = relative(root, absolute);
  if (!canonical || canonical === '..' || canonical.startsWith(`..${sep}`) || isAbsolute(canonical)) {
    fail(where, `reference ${JSON.stringify(value)} must resolve to a file inside the project root`);
  }
  return canonical.split(sep).join('/');
}

function readSidecar(root: string, path: string): JsonObject {
  const absolute = resolve(root, path);
  let value: unknown;
  try {
    if (!statSync(absolute).isFile()) throw Error('expected a regular file');
    value = JSON.parse(decoder.decode(readFileSync(absolute)), (key, item: unknown) => {
      if (typeof item === 'number' && !Number.isFinite(item)) throw Error(`nonfinite number at ${JSON.stringify(key)}`);
      return item;
    });
  } catch (error) {
    fail(path, error instanceof Error ? error.message : String(error));
  }
  return object(value, path);
}

function canonicalJson(input: unknown): string {
  return JSON.stringify(input, (key, value: unknown) => {
    if (typeof value === 'number' && !Number.isFinite(value)) fail(`pose.${key}`, 'expected a finite number');
    if (value === null || typeof value !== 'object' || Array.isArray(value)) return value;
    const record = value as JsonObject;
    return Object.fromEntries(Object.keys(record).sort().map(key => [key, record[key]]));
  });
}

function serializeMeshPose(mesh: RenderMesh, rig: JsonObject, skin: JsonObject, clips: JsonObject, options: JsonObject): string {
  // Array order is semantic; normalize object property order for content-addressed reuse.
  const geometry = mesh.points ? {...mesh, points: undefined,
    triangles: meshDrawRows(mesh).map(({indices}) => ({indices}))} : mesh;
  const format = mesh.vertices.some(vertex => vertex.morphNormals) ? 'domiro.pose/2' : 'domiro.pose/1';
  return canonicalJson({ format, mesh: geometry, rig, skin, clips, ...options }) + '\n';
}

/** Compile the project's authored `deformation` group. AppPack owns publication and native pose validation. */
export function compilePoseAssets(root: string, scene: SceneInspection, deformation: unknown): CompiledPoseAssets {
  const result: CompiledPoseAssets = { resources: [], bindings: [] };
  if (deformation === undefined) return result;
  const source = array(deformation, 'domiro.project.json: deformation');
  if (!source.length) return result;
  root = realpathSync.native(resolve(root));
  const instances = new Map(scene.instances.map(instance => [instance.id, instance]));
  const models = new Map(scene.models.map(model => [model.path, new Set(model.meshes)]));
  const meshes = new Map(scene.meshes.map(mesh => [mesh.path, mesh]));
  const declaredInstances = new Set<string>();
  const documents = new Map<string, JsonObject>();
  const prepared = new Map<string, string>();
  const published = new Set<string>();

  function sidecar(value: unknown, where: string, format: string, newerFormat?: string): { path: string; doc: JsonObject } {
    const path = inputPath(root, value, where);
    let doc = documents.get(path);
    if (!doc) {
      doc = readSidecar(root, path);
      documents.set(path, doc);
    }
    if (doc.format !== format && (newerFormat === undefined || doc.format !== newerFormat)) {
      fail(`${where} (${path})`, `expected format ${JSON.stringify(format)}${newerFormat ? ` or ${JSON.stringify(newerFormat)}` : ''}`);
    }
    return { path, doc };
  }

  for (const [i, declaration] of source.entries()) {
    const where = `domiro.project.json: deformation[${i}]`;
    const binding = object(declaration, where, ['instance', 'rig', 'skins', 'clips', 'restClip', 'graph', 'ik']);
    const id = text(binding.instance, `${where}.instance`);
    const instance = instances.get(id);
    if (!instance) fail(`${where}.instance`, `unknown scene instance ${JSON.stringify(id)}`);
    if (declaredInstances.has(id)) fail(`${where}.instance`, `duplicate deformation binding for ${JSON.stringify(id)}`);
    declaredInstances.add(id);
    const modelMeshes = models.get(instance.model)!;
    const rig = sidecar(binding.rig, `${where}.rig`, 'domiro.rig/1');
    const rigId = text(rig.doc.id, `${rig.path}: id`);
    const inputs = object(binding.clips, `${where}.clips`);
    const names = Object.keys(inputs).sort();
    const restClip = binding.restClip === undefined ? undefined : text(binding.restClip, `${where}.restClip`);
    if (restClip !== undefined && !Object.hasOwn(inputs, restClip)) fail(`${where}.restClip`, 'unknown clip name');
    const options: JsonObject = {};
    if (restClip !== undefined) options.restClip = restClip;
    // Only check transport shape here; the native pose loader validates graph and IK semantics.
    if (Object.hasOwn(binding, 'graph')) options.graph = object(binding.graph, `${where}.graph`);
    if (Object.hasOwn(binding, 'ik')) options.ik = array(binding.ik, `${where}.ik`);
    const optionsKey = canonicalJson(options);
    const clipPaths: string[] = [];
    let jointInterpolation = false;
    const clips = Object.fromEntries(names.map(name => {
      const at = `${where}.clips[${JSON.stringify(name)}]`;
      text(name, at);
      const clip = sidecar(inputs[name], at, 'domiro.clip/1', 'domiro.clip/2');
      if (clip.doc.rig !== rigId) fail(`${clip.path}: rig`, `expected rig ID ${JSON.stringify(rigId)}`);
      if (typeof clip.doc.duration !== 'number' || clip.doc.duration < 0) fail(`${clip.path}: duration`, 'expected a finite nonnegative number');
      clipPaths.push(clip.path);
      if (clip.doc.format === 'domiro.clip/2') jointInterpolation = true;
      return [name, clip.doc];
    }));

    const skins = array(binding.skins, `${where}.skins`);
    if (!skins.length) fail(`${where}.skins`, 'expected at least one mesh/skin binding');
    const bound = new Set<string>();
    for (const [j, input] of skins.entries()) {
      const at = `${where}.skins[${j}]`;
      const entry = object(input, at, ['mesh', 'skin']);
      const meshPath = inputPath(root, entry.mesh, `${at}.mesh`);
      const mesh = meshes.get(meshPath);
      if (!mesh || !modelMeshes.has(meshPath)) fail(`${at}.mesh`, `mesh does not belong to instance ${JSON.stringify(id)}`);
      if (bound.has(meshPath)) fail(`${at}.mesh`, `duplicate skin binding for ${JSON.stringify(meshPath)}`);
      bound.add(meshPath);
      const skin = sidecar(entry.skin, `${at}.skin`, 'domiro.skin/1');
      if (skin.doc.rig !== rigId) fail(`${skin.path}: rig`, `expected rig ID ${JSON.stringify(rigId)}`);
      if (skin.doc.mesh !== meshPath) fail(`${skin.path}: mesh`, `expected canonical compiled mesh path ${JSON.stringify(meshPath)}`);

      const key = JSON.stringify([meshPath, rig.path, skin.path, names, clipPaths, optionsKey]);
      let resource = prepared.get(key);
      if (!resource) {
        const content = serializeMeshPose(mesh, rig.doc, skin.doc, clips, options);
        resource = `pose-${createHash('sha256').update(content).digest('hex')}.json`;
        prepared.set(key, resource);
        if (!published.has(resource)) {
          published.add(resource);
          result.resources.push({ path: resource, content });
        }
      }
      result.bindings.push({ instance: id, mesh: meshPath, resource, transform: instance.transform, clips: names,
        ...(jointInterpolation ? { jointInterpolation: true } : {}),
        ...(mesh.vertices.some(vertex => vertex.morphNormals) && { morphNormals: true }),
        ...(mesh.vertices.some(vertex => vertex.normal !== undefined) && { skinnedNormals: true }) });
    }
  }
  return result;
}

import fs from 'node:fs';
import { basename, dirname, isAbsolute, join, relative, resolve, sep } from 'node:path';
import { compileScenePackage, packageRuntimeFiles, scenePackageFileTree } from './app-pack';
import type { MeshBuildSession } from './assets';
import { captureProjectDirectory } from './project-identity';
import { createFileVerifier, contentDigest, isDigest } from './release-behavior';
import { currentUserProfile } from './trust';

/** Resolve an output that may not exist without creating it or following a later substitution. */
export function canonicalPreviewDestination(path: string): string {
  const suffix: string[] = [];
  let base = resolve(path);
  while (!fs.lstatSync(base, { throwIfNoEntry: false })) {
    suffix.push(basename(base));
    base = dirname(base);
  }
  return join(fs.realpathSync.native(base), ...suffix.reverse());
}

function contains(parent: string, child: string) {
  const path = relative(parent, child);
  return !path || (!isAbsolute(path) && path !== '..' && !path.startsWith(`..${sep}`));
}

function checkPreviewEntry(path: string, isDirectory: boolean, executable = false) {
  const entry = fs.lstatSync(path);
  if ((isDirectory ? !entry.isDirectory() : !entry.isFile()) || fs.realpathSync.native(path) !== path ||
      (executable && (entry.mode & 0o7777) !== 0o500) ||
      (process.platform !== 'win32' && (entry.uid !== process.geteuid?.() || (entry.mode & 0o077) !== 0)))
    throw Error(`unsafe source preview entry: ${JSON.stringify(path)}`);
}

/** Keep the compiled inventory in memory and compare exact bytes after publication. */
export function prepareSourcePreview(requested: string, customCache?: string, meshSession?: MeshBuildSession, settingsProfile?: string) {
  const source = captureProjectDirectory(requested, 'source preview');
  const profile = customCache === undefined ? currentUserProfile() : undefined;
  const defaults = profile ? [join(profile, '.domiro'), join(profile, '.domiro', 'preview-v2')] : [];
  const cache = customCache === undefined ? join(defaults[1]!, contentDigest(source.root)) : canonicalPreviewDestination(customCache);
  const requestedCache = customCache ?? cache;
  if (contains(source.root, cache) || contains(cache, source.root))
    throw Error('source preview cache must be outside the project in a separate directory');
  const revisions = join(cache, 'revisions');
  const stores = [...defaults, cache, revisions];
  const recheck = () => {
    source.recheck();
    if ((profile !== undefined && currentUserProfile() !== profile) || canonicalPreviewDestination(requestedCache) !== cache)
      throw Error('source preview cache or profile changed');
  };
  recheck();
  for (const path of stores) if (fs.lstatSync(path, { throwIfNoEntry: false })) checkPreviewEntry(path, true);
  const compiled = compileScenePackage(source.root, {
    behavior: 'release', nativeFrame: 'preview', indexedGeometry: true, meshSession, profile: settingsProfile,
  });
  recheck();
  const revision = compiled.manifest.revision;
  if (!isDigest(revision) || !compiled.files.has('app.manifest.json')) throw Error('compiler did not produce a valid preview manifest');
  const expected = join(revisions, revision);
  const inventory = [...compiled.files].map(([name, bytes]) => ({
    name, size: typeof bytes === 'string' ? Buffer.byteLength(bytes) : bytes.byteLength, digest: contentDigest(bytes), executable: false,
  }));
  const runtime = packageRuntimeFiles(compiled.manifest, compiled.engine);
  const tree = scenePackageFileTree(compiled.files.keys(), runtime);
  for (const { name, size, digest, executable } of runtime) inventory.push({ name, size, digest, executable });
  function verifyPublishedRevision(directory: string) {
    recheck();
    if (resolve(directory) !== expected) throw Error('preview revision was not published under its selected source cache');
    for (const path of stores) checkPreviewEntry(path, true);
    checkPreviewEntry(expected, true);
    const published = captureProjectDirectory(expected, 'preview verification');
    for (const [name, children] of tree) {
      const path = join(expected, name);
      checkPreviewEntry(path, true);
      const actual = fs.readdirSync(path);
      if (actual.length !== children.size || actual.some(child => !children.has(child)))
        throw Error('published source preview file inventory differs from compiler output');
    }
    const matches = createFileVerifier();
    for (const {name, size, digest, executable} of inventory) {
      const path = join(expected, name);
      checkPreviewEntry(path, false, executable);
      if (!matches(path, size, digest))
        throw Error(`published source preview ${name} differs from compiler output`);
    }
    published.recheck();
    recheck();
  }
  return { cache, package: compiled, verifyPublishedRevision };
}

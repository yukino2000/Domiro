import { realpathSync, statSync, watch } from 'node:fs';
import { isAbsolute, relative, resolve, sep } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { createMeshBuildSession } from './assets';
import { compileScenePackage, validatePlayerManifest } from './app-pack';
import { compilePreview } from './preview-store';
import { canonicalPreviewDestination, prepareSourcePreview } from './preview-trust';
import { startWatchedPreview, type OwnedPreviewRun } from './run-control';

function contains(parent: string, child: string) {
  const rel = relative(parent, child);
  return !rel || (!isAbsolute(rel) && rel !== '..' && !rel.startsWith('..' + sep));
}

function separateStore(root: string, output: string) {
  const store = canonicalPreviewDestination(output);
  if (contains(root, store) || contains(store, root)) throw Error('watch cache must be outside the project in a separate directory');
  return store;
}

async function watchChanges(project: string, signal: AbortSignal,
  attempt: (root: string, checkRoot: () => void) => Promise<void>) {
  if (signal.aborted) return;
  const root = realpathSync.native(project);
  const origin = statSync(root, { bigint: true });
  if (!origin.isDirectory() || origin.ino <= 0n || origin.birthtimeNs <= 0n) {
    throw Error('cannot verify watched project directory identity');
  }
  const checkRoot = () => {
    const same = realpathSync.native(project) === root && realpathSync.native(root) === root;
    const current = statSync(root, { bigint: true });
    if (!same || current.dev !== origin.dev || current.ino !== origin.ino || current.birthtimeNs !== origin.birthtimeNs) {
      throw Error('watched project directory changed');
    }
  };
  let pending = true, failure: Error | undefined, wake: (() => void) | undefined;
  const changed = () => { pending = true; wake?.(); };
  const watcher = watch(root, { recursive: true }, changed);
  watcher.on('error', err => { failure = err; changed(); });
  signal.addEventListener('abort', changed);
  try {
    checkRoot();
    while (!signal.aborted) {
      if (failure) throw failure;
      if (!pending) {
        const next = Promise.withResolvers<void>();
        wake = next.resolve;
        await next.promise;
        wake = undefined;
        continue;
      }
      // Coalesce editor rename/write bursts. Recompile authoritative current bytes, not event filenames.
      await delay(75);
      if (signal.aborted || failure) continue;
      pending = false;
      await attempt(root, checkRoot);
    }
  } finally {
    signal.removeEventListener('abort', changed);
    watcher.close();
  }
}

/** A data-only development command. A watch never starts, stops, or authorizes a Run. */
export async function watchCache(project: string, output: string, player: string, signal: AbortSignal,
  publish: (row: object) => Promise<void>, profile?: string) {
  const source = resolve(project);
  const store = separateStore(realpathSync.native(source), output);
  const session = createMeshBuildSession(source);
  let last: string | undefined, rejected = false;
  await watchChanges(source, signal, async (root, checkRoot) => {
    let row: object;
    try {
      checkRoot();
      if (canonicalPreviewDestination(output) !== store) throw Error('watch directory changed');
      const compiled = compileScenePackage(root, { meshSession: session, profile });
      const built = compilePreview(root, store, (path, manifest) => validatePlayerManifest(player, path, manifest), compiled);
      if (built.revision === last && !rejected) return;
      rejected = false;
      last = built.revision;
      row = { state: 'published', ...built, ...session.lastStats };
    } catch (error) {
      rejected = true;
      row = { state: 'rejected', ...(last && { lastPublished: last }), error: error instanceof Error ? error.message : String(error) };
    }
    if (!signal.aborted) await publish(row);
  });
}

type PreviewRun = OwnedPreviewRun & { revision: string };

export async function watchSourcePreview(project: string, customCache: string | undefined, player: string,
  signal: AbortSignal, publish: (row: object) => Promise<void>, profile?: string) {
  const source = resolve(project), canonical = realpathSync.native(source);
  const session = createMeshBuildSession(canonical);
  const store = customCache === undefined ? undefined : separateStore(canonical, customCache);
  let current: PreviewRun | undefined;
  const owned = new Set<PreviewRun>();
  try {
    await watchChanges(source, signal, async (root, checkRoot) => {
      let candidate: PreviewRun;
      try {
        checkRoot();
        if (customCache !== undefined && canonicalPreviewDestination(customCache) !== store) throw Error('watch cache directory changed');
        const prepared = prepareSourcePreview(root, store, session, profile);
        const cache = separateStore(root, prepared.cache);
        const built = compilePreview(root, cache, (path, manifest) => validatePlayerManifest(player, path, manifest), prepared.package);
        // The immutable size/digest inventory is sufficient before spawn.
        // Do not pin compiled buffers while the previous and new Players overlap.
        prepared.package.files.clear();
        const recheck = () => {
          checkRoot();
          if (canonicalPreviewDestination(prepared.cache) !== cache || realpathSync.native(built.directory) !== built.directory) {
            throw Error('validated preview directory changed');
          }
          prepared.verifyPublishedRevision(built.directory);
        };
        recheck();
        if (current?.revision === built.revision || signal.aborted) return;
        const run = await startWatchedPreview(built.directory, { revision: built.revision, signal, beforeSpawn: recheck });
        candidate = { ...run, revision: built.revision };
        owned.add(candidate);
      } catch (error) {
        if (!signal.aborted) await publish({ state: 'rejected',
          ...(current && { runId: current.runId, loadedRevision: current.revision }),
          error: error instanceof Error ? error.message : String(error) });
        return;
      }
      // The candidate stays owned even if shutdown arrives during publication or prior teardown.
      if (signal.aborted) return;
      const previous = current;
      current = candidate;
      if (previous) {
        await previous.stop();
        owned.delete(previous);
      }
      if (!signal.aborted) await publish({
        state: previous ? 'replaced' : 'started', runId: candidate.runId, loadedRevision: candidate.revision,
        ...(previous && { previousRunId: previous.runId, stateReset: true }), ...session.lastStats,
      });
    });
  } finally {
    const cleanup = await Promise.allSettled([...owned].map(run => run.stop()));
    const errors = cleanup.filter(result => result.status === 'rejected').map(result => result.reason);
    if (errors.length) throw new AggregateError(errors, 'could not stop all watcher-owned desktop Runs');
  }
}

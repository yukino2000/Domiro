// SPDX-License-Identifier: MIT
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import { join } from 'node:path';
import { shaderUniformValue } from './render-shader';
import { supportsDesktopSurfaces } from './runtime-paths';
import { shaderGlobalNamePattern, type ShaderGlobals } from './shader-host-properties';

export const webSurfaceLimit = 8;
export const webSurfaceExtentLimit = 4096;
export const webSurfaceNetworks = ['browser', 'offline'] as const;
export const defaultWebSurfaceNetwork = 'browser';
const maxFiles = 256;
const maxDirectories = 256;
const maxFileSize = 16 * 1024 * 1024;
const maxBundleSize = 64 * 1024 * 1024;
export const webSurfaceIdPattern = /^[A-Za-z0-9._:-]{1,96}$/;

type WebFile = { path: string; size: number; sha256: string };
type LocalDamage = { shaderGlobal: string; equals: [number, number, number, number] };
type WebTarget = { canvasItem: string; spatial?: never; localDamage?: never } |
  { spatial: true; canvasItem?: never; localDamage?: LocalDamage };
export type PackedWebSurface = {
  id: string; entry: string; width: number; height: number; network: typeof webSurfaceNetworks[number]; files: WebFile[];
} & WebTarget;

function portablePart(part: string) {
  return /^[A-Za-z0-9_-][A-Za-z0-9_.-]{0,95}$/.test(part) && !part.endsWith('.') &&
    !/^(?:CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9])(?:\.|$)/i.test(part);
}

/** Packages remain flat except for the reserved, validated web bundle namespace. */
export function isPackageFileName(name: string) {
  if (/^[\w.-]+$/.test(name)) return name !== '.' && name !== '..';
  const [root, index, ...parts] = name.split('/');
  return root === 'web' && /^[0-7]$/.test(index ?? '') && parts.length > 0 &&
    name.length <= 240 && parts.every(portablePart);
}

/** Direct children of each package directory; directories appear parent-first. */
export function packageFileTree(names: Iterable<string>) {
  const tree = new Map<string, Set<string>>([['', new Set()]]);
  for (const name of names) {
    if (!isPackageFileName(name)) throw Error(`compiler produced invalid package file name: ${JSON.stringify(name)}`);
    const parts = name.split('/');
    let parent = '';
    for (let i = 0; i < parts.length; ++i) {
      const part = parts[i]!;
      tree.get(parent)!.add(part);
      if (i === parts.length - 1) break;
      parent = parent ? `${parent}/${part}` : part;
      if (!tree.has(parent)) tree.set(parent, new Set());
    }
  }
  return tree;
}

function failure(at: string, reason: string): never { throw Error(`${at}: ${reason}`); }

function identifier(value: unknown, at: string) {
  if (typeof value !== 'string' || !webSurfaceIdPattern.test(value)) failure(at, 'expected a portable id');
  return value;
}

function localDamage(value: unknown, globals: ShaderGlobals, at: string): LocalDamage {
  if (!value || typeof value !== 'object' || Array.isArray(value) || Object.keys(value).length !== 2 ||
      !Object.hasOwn(value, 'shaderGlobal') || !Object.hasOwn(value, 'equals'))
    failure(at, 'expected exactly shaderGlobal and equals');
  const { shaderGlobal, equals } = value as Record<string, unknown>;
  if (typeof shaderGlobal !== 'string' || !shaderGlobalNamePattern.test(shaderGlobal) || globals.get(shaderGlobal)?.type !== 'vec4')
    failure(`${at}.shaderGlobal`, 'expected the exact name of a project shaderGlobals vec4 uniform');
  return { shaderGlobal, equals: shaderUniformValue('vec4', equals, `${at}.equals`) as LocalDamage['equals'] };
}

function extent(value: unknown, at: string) {
  if (typeof value !== 'number' || !Number.isInteger(value) || value < 1 || value > webSurfaceExtentLimit)
    failure(at, `expected an integer in 1..${webSurfaceExtentLimit}`);
  return value;
}

function localEntry(value: unknown, at: string) {
  if (typeof value !== 'string' || value.length > 240 || !/\.html?$/i.test(value))
    failure(at, 'expected a project-relative .html or .htm entry in a dedicated subdirectory');
  const parts = value.split('/');
  if (parts.length < 2 || !parts.every(portablePart))
    failure(at, 'expected portable slash-separated path segments without links or traversal');
  return { directory: parts.slice(0, -1), file: parts[parts.length - 1]! };
}

function checkedDirectory(path: string, at: string) {
  const entry = fs.lstatSync(path, { bigint: true });
  if (!entry.isDirectory() || fs.realpathSync.native(path) !== path) failure(at, 'expected a directory without links');
  return entry;
}

function sameIdentity(a: fs.BigIntStats, b: fs.BigIntStats) {
  return a.dev === b.dev && a.ino === b.ino && a.birthtimeNs === b.birthtimeNs;
}

function readAsset(path: string, before: fs.BigIntStats, limit: number, at: string) {
  if (!before.isFile() || before.nlink !== 1n || fs.realpathSync.native(path) !== path)
    failure(at, 'expected a regular file without links');
  if (before.size > BigInt(limit)) failure(at, 'web asset exceeds the file or bundle byte limit');
  const fd = fs.openSync(path, fs.constants.O_RDONLY | (fs.constants.O_NOFOLLOW ?? 0) | (fs.constants.O_NONBLOCK ?? 0));
  try {
    const unchanged = (stat: fs.BigIntStats) => stat.isFile() && stat.nlink === 1n && sameIdentity(stat, before) &&
      stat.size === before.size && stat.mtimeNs === before.mtimeNs && stat.ctimeNs === before.ctimeNs;
    if (!unchanged(fs.fstatSync(fd, { bigint: true }))) failure(at, 'web asset changed while opening');
    const size = Number(before.size);
    const bytes = Buffer.allocUnsafe(size + 1);
    let offset = 0;
    while (offset < bytes.length) {
      const count = fs.readSync(fd, bytes, offset, bytes.length - offset, null);
      if (count === 0) break;
      offset += count;
    }
    if (offset !== size || !unchanged(fs.fstatSync(fd, { bigint: true })) ||
        !unchanged(fs.lstatSync(path, { bigint: true })) || fs.realpathSync.native(path) !== path)
      failure(at, 'web asset changed while reading');
    return bytes.subarray(0, size);
  } finally {
    fs.closeSync(fd);
  }
}

/** Bundle raw bytes, never fetch or evaluate page content while compiling. */
export function compileWebSurfaces(root: string, value: unknown, globals: ShaderGlobals) {
  const files = new Map<string, Uint8Array>();
  if (value === undefined) return { files };
  if (!supportsDesktopSurfaces) failure('webSurfaces', 'web surfaces require a Windows or Linux x64 desktop Player');
  if (!Array.isArray(value) || value.length < 1 || value.length > webSurfaceLimit)
    failure('webSurfaces', `expected 1..${webSurfaceLimit} surface declarations`);
  const ids = new Set<string>(), canvasTargets = new Set<string>();
  const bundles = new Map<string, { prefix: string; inventory: WebFile[] }>();
  let totalBytes = 0, totalDirectories = 0;

  function bundle(directory: string[], at: string) {
    const key = directory.join('/');
    const cached = bundles.get(key);
    if (cached) return cached;
    const prefix = `web/${bundles.size}`;
    const inventory: WebFile[] = [];
    const parents = [{ path: root, entry: checkedDirectory(root, at) }];
    for (const part of directory) {
      const path = join(parents[parents.length - 1]!.path, part);
      parents.push({ path, entry: checkedDirectory(path, at) });
    }
    function walk(path: string, relative: string, identity: fs.BigIntStats) {
      if (++totalDirectories > maxDirectories) failure(at, `web bundles support at most ${maxDirectories} directories`);
      if (!sameIdentity(identity, checkedDirectory(path, at))) failure(at, 'web directory changed while opening');
      const children: string[] = [];
      const dir = fs.opendirSync(path);
      try {
        for (let child = dir.readSync(); child; child = dir.readSync()) {
          if (children.length >= maxFiles + maxDirectories) failure(at, 'web directory contains too many entries');
          children.push(child.name);
        }
      } finally {
        dir.closeSync();
      }
      const folded = new Set<string>();
      for (const child of children.sort()) {
        const name = `${relative}/${child}`;
        if (!isPackageFileName(name)) failure(at, `invalid web asset path ${JSON.stringify(name)}`);
        const lower = child.toLowerCase();
        if (folded.has(lower)) failure(at, `case-colliding web asset path ${JSON.stringify(name)}`);
        folded.add(lower);
        const absolute = join(path, child);
        const entry = fs.lstatSync(absolute, { bigint: true });
        if (entry.isDirectory()) {
          walk(absolute, name, entry);
        } else {
          if (files.size >= maxFiles) failure(at, `web bundles support at most ${maxFiles} files`);
          const bytes = readAsset(absolute, entry, Math.min(maxFileSize, maxBundleSize - totalBytes), `${at}: ${name}`);
          totalBytes += bytes.length;
          files.set(name, bytes);
          inventory.push({ path: name, size: bytes.length, sha256: createHash('sha256').update(bytes).digest('hex') });
        }
      }
      const current = checkedDirectory(path, at);
      if (!sameIdentity(identity, current) || current.mtimeNs !== identity.mtimeNs || current.ctimeNs !== identity.ctimeNs)
        failure(at, 'web directory changed while packaging');
    }
    const source = parents[parents.length - 1]!;
    walk(source.path, prefix, source.entry);
    for (const { path, entry } of parents)
      if (!sameIdentity(entry, checkedDirectory(path, at))) failure(at, 'web entry directory changed while packaging');
    const result = { prefix, inventory };
    bundles.set(key, result);
    return result;
  }

  let area = 0;
  const surfaces = value.map((row: unknown, i): PackedWebSurface => {
    const at = `webSurfaces[${i}]`;
    if (row === null || typeof row !== 'object' || Array.isArray(row)) failure(at, 'expected a surface object');
    const fields = row as Record<string, unknown>;
    for (const key of Object.keys(fields))
      if (!['id', 'entry', 'width', 'height', 'network', 'canvasItem', 'spatial', 'localDamage'].includes(key)) failure(`${at}.${key}`, 'unsupported field');
    const id = identifier(fields.id, `${at}.id`);
    if (ids.has(id)) failure(`${at}.id`, 'duplicate web surface id');
    ids.add(id);
    const network = Object.hasOwn(fields, 'network') ? fields.network : defaultWebSurfaceNetwork;
    if (network !== 'browser' && network !== 'offline') failure(`${at}.network`, 'expected browser or offline');
    let target: WebTarget;
    if (Object.hasOwn(fields, 'spatial')) {
      if (fields.spatial !== true || Object.hasOwn(fields, 'canvasItem'))
        failure(at, 'expected exactly one of canvasItem or spatial:true');
      target = { spatial: true };
      if (Object.hasOwn(fields, 'localDamage'))
        target.localDamage = localDamage(fields.localDamage, globals, `${at}.localDamage`);
    } else {
      if (Object.hasOwn(fields, 'localDamage')) failure(`${at}.localDamage`, 'requires spatial:true');
      const canvasItem = identifier(fields.canvasItem, `${at}.canvasItem`);
      if (canvasTargets.has(canvasItem)) failure(`${at}.canvasItem`, 'canvas item already has a web surface');
      canvasTargets.add(canvasItem);
      target = { canvasItem };
    }
    const width = extent(fields.width, `${at}.width`), height = extent(fields.height, `${at}.height`);
    area += width * height;
    if (area > 16 * 1024 * 1024) failure(at, 'combined web viewports exceed 16 Mi pixels');
    const source = localEntry(fields.entry, `${at}.entry`);
    const { prefix, inventory } = bundle(source.directory, `${at}.entry`);
    const entry = `${prefix}/${source.file}`;
    if (!files.has(entry)) failure(`${at}.entry`, 'expected an existing entry file with exact casing');
    return { id, entry, width, height, network, ...target, files: inventory };
  });
  return { files, surfaces };
}

// Canvas slots depend on the packed spatial texture count, so check geometry after scene lowering.
export function validateWebCanvasTargets(surfaces: readonly PackedWebSurface[] | undefined,
    canvasItems: ReadonlyMap<string, { webBindable: boolean; w: number; h: number }>) {
  surfaces?.forEach((page, i) => {
    if (page.spatial) return;
    const at = `webSurfaces[${i}]`;
    const target = canvasItems.get(page.canvasItem);
    if (!target) failure(`${at}.canvasItem`, 'expected a declared primary canvas item');
    if (!target.webBindable) failure(`${at}.canvasItem`, 'web surface canvas item must omit its texture field');
    if (page.width !== target.w || page.height !== target.h) failure(at, 'web viewport must match canvas item size');
  });
}

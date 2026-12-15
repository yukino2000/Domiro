#!/usr/bin/env node
"use strict";

const { createHash } = require("node:crypto");
const { createReadStream } = require("node:fs");
const { stat } = require("node:fs/promises");
const { resolve } = require("node:path");
const inventory = require("./bun-relink-inputs.json");

async function check(root, input) {
  const path = resolve(root, input.localPath);
  try {
    const info = await stat(path);
    if (!info.isFile()) return { path, state: "not-regular" };
    if (input.size !== undefined && info.size !== input.size) {
      return { path, state: "size-mismatch", expected: input.size, observed: info.size };
    }
    const algorithm = input.sha256 ? "sha256" : "sha512";
    const hash = createHash(algorithm);
    for await (const chunk of createReadStream(path)) hash.update(chunk);
    const observed = hash.digest("hex");
    const expected = input[algorithm];
    return observed === expected
      ? { path, state: "verified", [algorithm]: observed }
      : { path, state: "digest-mismatch", algorithm, expected, observed };
  } catch (error) {
    if (error.code === "ENOENT") return { path, state: "missing" };
    throw error;
  }
}

async function main() {
  const [target, root, ...options] = process.argv.slice(2);
  const variant = options.length && !options[0].startsWith("--") ? options.shift() : "default";
  let archiveCache;
  if (options.length === 2 && options[0] === "--archive-cache" && options[1] && !options[1].startsWith("--")) {
    archiveCache = options[1];
    options.length = 0;
  }
  if (!Object.hasOwn(inventory.platforms, target) || !root || options.length) {
    throw new Error("Usage: node packaging/verify-bun-relink.cjs <win32-x64|linux-x64> <inputs-dir> [baseline] [--archive-cache <root>]");
  }
  const { bun, webkit, variants = {}, evidence, missingRelinkInputs } = inventory.platforms[target];
  if (variant !== "default" && !Object.hasOwn(variants, variant)) {
    throw new Error(`Unknown Bun variant for ${target}: ${variant}`);
  }
  const binary = variants[variant]?.bunBinary ?? bun.binary;
  const prebuilt = variants[variant]?.webkitPrebuilt ?? webkit.prebuilt;
  const required = [
    { ...binary, id: "bun-executable", localPath: binary.member },
    { ...binary.archive, id: "bun-release-archive", localPath: `upstream/${binary.archive.fileName}` },
    ...evidence.filter(item => item.id === "bun-notice"),
    ...inventory.terms,
  ];
  const optional = evidence.filter(item => item.localPath && item.id !== "bun-notice");
  const archives = [
    { ...prebuilt, id: "webkit-prebuilt" },
    { ...webkit.icu.archive, id: "icu-source" },
  ];
  const scan = async (inputs, source, required) => Promise.all(inputs.map(async input => ({
    id: input.id,
    required,
    ...await check(source, input),
  })));
  const [requiredChecks, optionalChecks, archiveChecks] = await Promise.all([
    scan(required, root, true),
    scan(optional, root, false),
    scan(archives, archiveCache ?? root, archiveCache !== undefined),
  ]);
  const checks = [...requiredChecks, ...optionalChecks, ...archiveChecks];
  const verified = checks.every(row => row.state === "verified" || (!row.required && row.state === "missing"));
  const cachedArchivesVerified = archiveChecks.every(row => row.state === "verified");
  console.log(JSON.stringify({
    target, variant, bunCommit: bun.commit, webkitCommit: webkit.commit,
    webkitLane: variants[variant]?.webkitLane ?? webkit.lane, checks,
    localInputsVerified: verified, cachedArchivesVerified, releaseQualified: false, missingRelinkInputs,
  }, null, 2));
  if (!verified) process.exitCode = 1;
}

main().catch(error => {
  console.error(error.message);
  process.exitCode = 1;
});

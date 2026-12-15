import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { behaviorCompiler, compilerName } from './behavior-compiler';

// tsc locates its standard library by the adjacent lib.d.ts. ES5 supplies
// the intrinsic types even under --noCheck; target (not lib) controls emit.
const config = JSON.stringify({
  files: ['factory.ts', 'guard.ts'],
  compilerOptions: {
    target: 'esnext', module: 'esnext', moduleDetection: 'legacy', newLine: 'lf', removeComments: true,
    noCheck: true, noEmitOnError: true, noResolve: true, lib: ['es5'], types: [],
  },
});

function emit(compiler: ReadonlyMap<string, Buffer>, expression: string): string {
  const dir = fs.mkdtempSync(join(tmpdir(), 'domiro-ts-'));
  try {
    // Execute only the authenticated snapshot. Never run a project-local
    // launcher, load DLLs from its directory or let tsc discover its config.
    const executable = join(dir, compilerName);
    const write = (file: string, data: string) => fs.writeFileSync(join(dir, file), data, { flag: 'wx', mode: 0o600 });
    for (const [name, bytes] of compiler) {
      fs.writeFileSync(join(dir, name), bytes, { flag: 'wx', mode: name === compilerName ? 0o700 : 0o600 });
    }
    write('tsconfig.json', config);
    write('factory.ts', `throw (\n${expression}\n);`);
    // An input closing the outer '(' to inject more statements cannot also
    // close '['. Parse the second envelope in the same invocation, never run it.
    write('guard.ts', `throw [\n${expression}\n];`);
    const result = spawnSync(executable, ['--project', 'tsconfig.json', '--pretty', 'false'], {
      cwd: dir, windowsHide: true, timeout: 15_000, maxBuffer: 256 * 1024, encoding: 'utf8',
      env: { HOME: dir, TMPDIR: dir, TEMP: dir, TMP: dir, ...(process.platform === 'win32' ? { SystemRoot: process.env.SystemRoot } : {}) },
    });
    if (result.error) throw result.error;
    if (result.status !== 0) throw Error((result.stdout || result.stderr).trim().split('\n')[0] || 'TypeScript compilation failed');
    return fs.readFileSync(join(dir, 'factory.js'), 'utf8');
  } finally { fs.rmSync(dir, { recursive: true, force: true, maxRetries: 3 }); }
}

export function lowerBehaviorTypeScript(source: string, projectRoot?: string): string {
  const compiler = behaviorCompiler(projectRoot);
  const file = source.trimEnd();
  const expression = file.endsWith(';') ? file.slice(0, -1) : file;
  try {
    // Check erased type imports and namespace declarations before emit too.
    if (/\bimport(?:\s|\/\*[\s\S]*?\*\/|\/\/[^\n\r]*)*[.(]|\b(?:namespace|module)\s+[\w$'"\\]/u.test(expression)) {
      throw Error('behavior modules cannot import or declare namespaces');
    }
    const script = emit(compiler, expression).replace(/^"use strict";\n/, '').trimEnd();
    if (!script.startsWith('throw (') || !script.endsWith(');')) throw Error('expected one standalone factory expression');
    const body = script.slice('throw '.length, -1);
    const decoded = body.replace(/\\u(?:\{([a-fA-F0-9]{1,6})\}|([a-fA-F0-9]{4}))|\\x([a-fA-F0-9]{2})/g,
      (_, wide, unit, byte) => String.fromCodePoint(parseInt(wide ?? unit ?? byte, 16)));
    if (/\bimport\s*[.(]|\b(?:require|Bun)\b/.test(decoded)) throw Error('behavior modules cannot import, use require or access Bun');
    return `(\n${body}\n);\n`;
  } catch (error) {
    throw Error(`expected a standalone TypeScript factory expression without imports, exports or namespaces: ${error instanceof Error ? error.message : String(error)}`);
  }
}

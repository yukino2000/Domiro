// SPDX-License-Identifier: MIT
// Run only in a disposable non-root Linux account, with an empty OS profile.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { chmodSync, existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, realpathSync,
  rmSync, statSync, symlinkSync, unlinkSync, writeFileSync } from 'node:fs';
import { tmpdir, userInfo } from 'node:os';
import { dirname, join } from 'node:path';

const repo = dirname(import.meta.dirname);
const run = '00000000-0000-4000-8000-000000000001';
const other = '00000000-0000-4000-8000-000000000002';
const confirm = 'grant event read';

// Node has no built-in PTY. Give the native verifier a second mode that drives
// the real CLI through a controlling terminal, replying only after the prompt.
function buildProbe(temp) {
  const source = join(temp, 'verify.cpp');
  const probe = join(temp, 'verify');
  writeFileSync(source, String.raw`#include "event_grants.hpp"
#include <cerrno>
#include <iostream>
#include <pty.h>
#include <sys/wait.h>
#include <unistd.h>

static int issue(std::string reply, char** cmd) {
    int fd;
    const pid_t pid = forkpty(&fd, nullptr, nullptr, nullptr);
    if (pid < 0) return 2;
    if (pid == 0) {
        execv(cmd[0], cmd);
        _exit(127);
    }
    alarm(20);
    bool sent = false;
    std::string response;
    reply += '\n';
    for (;;) {
        char chunk[8192];
        const ssize_t count = read(fd, chunk, sizeof(chunk));
        if (count == 0 || (count < 0 && errno == EIO)) break;
        if (count < 0 || response.size() + count > 8192) return 2;
        response.append(chunk, count);
        if (!sent && response.find("Type \"grant event read\" to confirm:") != std::string::npos) {
            if (write(fd, reply.data(), reply.size()) != static_cast<ssize_t>(reply.size())) return 2;
            sent = true;
        }
    }
    close(fd);
    int status;
    if (waitpid(pid, &status, 0) != pid || !sent || !WIFEXITED(status)) return 2;
    std::cout << response;
    return WEXITSTATUS(status) == 0 ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc >= 4 && std::string_view(argv[1]) == "--pty") return issue(argv[2], argv + 3);
    std::string ticket;
    if (argc != 2 || !std::getline(std::cin, ticket)) return 2;
    auto result = domiro::event_grants::verify(argv[1], ticket);
    if (result) std::cout << result->permission << ' ' << result->session;
    return result ? 0 : 1;
}
`);
  const result = spawnSync('c++', ['-std=c++17', `-I${import.meta.dirname}`, `-I${join(repo, 'runtime-host/vendor')}`,
    `-I${join(repo, 'js-host')}`, source, join(import.meta.dirname, 'package_verification.cpp'), '-lutil', '-o', probe],
    { stdio: 'inherit' });
  if (result.error) throw result.error;
  assert.equal(result.status, 0, 'Requires a C++17 compiler with Linux PTY support (pty.h, libutil)');
  return probe;
}

// Keep the bearer out of argv, environment and diagnostics even on failure.
function capture(binary, args, input) {
  const result = spawnSync(binary, args, { input });
  if (result.error) throw result.error;
  assert.equal(result.signal, null, result.signal === 'SIGALRM' ? 'PTY timeout' : 'unexpected signal');
  return result;
}

function readResponse(bytes) {
  try {
    return JSON.parse(bytes.toString('utf8'));
  } catch {
    assert.fail('Invalid event grant JSON');
  }
}

function smoke(cli, store, temp) {
  const probe = buildProbe(temp);
  const ticket = join(temp, 'ticket');
  const grant = ['events', 'grant', '--run', run, '--permission', 'weather.read', '--session', 'desk-1', '--output', ticket];
  function issue(reply, success) {
    const result = capture(probe, ['--pty', reply, cli, ...grant]);
    assert.equal(result.status, success ? 0 : 1, 'Unexpected PTY grant result, missing prompt or excess output');
    return result.stdout;
  }

  const refused = capture(cli, grant, `${confirm}\n`);
  assert(refused.status !== 0 && refused.stderr.includes('interactive terminal'));
  assert(!existsSync(ticket) && !existsSync(store));
  issue('not granting', false);
  assert(!existsSync(ticket) && !existsSync(store));
  const output = issue(confirm, true);
  const token = readFileSync(ticket);
  assert(token.length === 64 && /^[0-9a-f]{64}$/.test(token.toString('latin1')) && !output.includes(token));
  const mode = path => statSync(path).mode & 0o7777;
  assert.equal(mode(ticket), 0o600);
  const grantId = createHash('sha256').update(token).digest('hex').slice(0, 32);
  const name = `${grantId}.json`;
  const record = join(store, run, name);
  assert.equal(mode(store), 0o700);
  assert.equal(mode(record), 0o600);
  const recordBytes = readFileSync(record);
  assert(!recordBytes.includes(token) && output.includes(grantId));
  issue(confirm, false); // Existing ticket: neither overwrite nor mint a latent grant.
  assert(readFileSync(ticket).equals(token));
  const records = readdirSync(dirname(record));
  assert(records.length === 1 && records[0] === name);

  function verify({ runId = run, bearer = token, okay = false } = {}) {
    const result = capture(probe, [runId], Buffer.concat([bearer, Buffer.from('\n')]));
    assert.equal(result.status, okay ? 0 : 1);
    assert(result.stdout.equals(Buffer.from(okay ? 'weather.read desk-1' : '')) && result.stderr.length === 0);
  }
  verify({ okay: true });
  verify({ runId: other });
  verify({ bearer: Buffer.alloc(64, 'g') });
  const altered = Buffer.from(token);
  altered[0] = token[0] === 0x61 ? 0x62 : 0x61;
  verify({ bearer: altered });
  const copy = join(store, other, name);
  mkdirSync(dirname(copy), { mode: 0o700 });
  const data = readResponse(recordBytes);
  writeFileSync(copy, JSON.stringify({ ...data, runId: other }));
  chmodSync(copy, 0o600);
  verify({ runId: other }); // Correctly located record with altered Run remains unusable.
  for (const [field, value] of [['permission', 'other.read'], ['session', 'other-session']]) {
    writeFileSync(record, JSON.stringify({ ...data, [field]: value }));
    verify();
  }
  unlinkSync(record);
  symlinkSync(copy, record);
  verify();
  unlinkSync(record);
  writeFileSync(record, recordBytes);
  chmodSync(record, 0o644);
  verify();
  chmodSync(record, 0o600);
  verify({ okay: true });

  function revoke() {
    const result = capture(cli, ['events', 'revoke', '--run', run, '--grant-id', grantId]);
    assert.equal(result.status, 0);
    assert(!Buffer.concat([result.stdout, result.stderr]).includes(token));
    return readResponse(result.stdout).revoked;
  }
  assert.equal(revoke(), true);
  assert(!existsSync(record));
  assert.equal(revoke(), false);
  verify();
  assert(readFileSync(ticket).equals(token)); // Revocation invalidates the verifier, not the user's file.
}

assert.equal(process.platform, 'linux', 'Requires Linux with a disposable non-root account and an empty OS profile');
assert.equal(process.argv.length, 3, 'Usage: node event_grants_smoke.mjs CLI');
const cli = realpathSync(process.argv[2]);
const profile = join(userInfo().homedir, '.domiro'); // OS account database, not $HOME.
assert(process.geteuid() !== 0 && !existsSync(profile), 'Requires empty disposable non-root OS profile');
const temp = mkdtempSync(join(tmpdir(), 'domiro-event-ticket-'));
try {
  smoke(cli, join(profile, 'event-read-v1'), temp);
} finally {
  rmSync(temp, { recursive: true, force: true });
}
console.log('PTY event grant, disclosure, native scope binding, tamper and revoke passed');

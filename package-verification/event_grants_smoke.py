# SPDX-License-Identifier: MIT
"""Run only in a disposable non-root Linux account, with an empty OS profile."""
import errno
import hashlib
import json
import os
import pathlib
import pty
import pwd
import select
import stat
import subprocess
import sys
import tempfile
import time

repo = pathlib.Path(__file__).resolve().parent.parent
profile = pathlib.Path(pwd.getpwuid(os.geteuid()).pw_dir)
store = profile / '.domiro' / 'event-read-v1'
assert os.geteuid() != 0 and not (profile / '.domiro').exists(), 'Requires empty disposable OS profile'
run = '00000000-0000-4000-8000-000000000001'
other = '00000000-0000-4000-8000-000000000002'


def issue(cmd, reply, success):
    pid, fd = pty.fork()
    if pid == 0:
        os.execv(cmd[0], cmd)
    response = b''
    end = time.monotonic() + 20
    try:
        sent = False
        while True:
            left = end - time.monotonic()
            if left <= 0 or not select.select([fd], [], [], left)[0]:
                raise AssertionError('PTY timeout')
            try:
                chunk = os.read(fd, 8192)
            except OSError as error:
                if error.errno != errno.EIO:
                    raise
                break
            if not chunk:
                break
            response += chunk
            assert len(response) <= 8192
            if not sent and b'Type "grant event read" to confirm:' in response:
                os.write(fd, reply + b'\n')
                sent = True
    finally:
        os.close(fd)
        status = os.waitpid(pid, 0)[1]
    assert sent and (status == 0) == success
    return response


with tempfile.TemporaryDirectory(prefix='domiro-event-ticket-') as d:
    temp = pathlib.Path(d)
    probe = temp / 'verify'
    # Keep bearer out of argv, environment, diagnostics and smoke stdout, including on failure.
    source = temp / 'verify.cpp'
    source.write_text('''#include "event_grants.hpp"
#include <iostream>
int main(int argc, char** argv) {
    std::string ticket;
    if (argc != 2 || !std::getline(std::cin, ticket)) return 2;
    auto result = domiro::event_grants::verify(argv[1], ticket);
    if (result) std::cout << result->permission << ' ' << result->session;
    return result ? 0 : 1;
}
''')
    subprocess.run(['c++', '-std=c++17', '-I' + str(repo / 'package-verification'), '-I' + str(repo / 'runtime-host/vendor'),
                    '-I' + str(repo / 'js-host'), str(source), str(repo / 'package-verification/package_verification.cpp'), '-o', str(probe)], check=True)
    cli = sys.argv[1]
    path = temp / 'ticket'
    cmd = [cli, 'events', 'grant', '--run', run, '--permission', 'weather.read', '--session', 'desk-1', '--output', str(path)]
    refused = subprocess.run(cmd, input=b'grant event read\n', capture_output=True)
    assert refused.returncode and b'interactive terminal' in refused.stderr and not path.exists() and not store.exists()
    issue(cmd, b'not granting', False)
    assert not path.exists() and not store.exists()
    output = issue(cmd, b'grant event read', True)
    token = path.read_bytes()
    assert len(token) == 64 and all(c in b'0123456789abcdef' for c in token) and token not in output
    assert stat.S_IMODE(path.stat().st_mode) == 0o600
    grant_id = hashlib.sha256(token).hexdigest()[:32]
    record = store / run / (grant_id + '.json')
    assert stat.S_IMODE(store.stat().st_mode) == 0o700 and stat.S_IMODE(record.stat().st_mode) == 0o600
    record_bytes = record.read_bytes()
    assert token not in record_bytes and grant_id.encode() in output
    issue(cmd, b'grant event read', False)  # Output already exists: do not overwrite or mint a latent grant.
    assert path.read_bytes() == token and list(record.parent.iterdir()) == [record]

    def verify(run_id=run, bearer=token, okay=False):
        result = subprocess.run([probe, run_id], input=bearer + b'\n', capture_output=True)
        assert result.returncode == (0 if okay else 1)
        assert result.stdout == (b'weather.read desk-1' if okay else b'') and not result.stderr

    verify(okay=True)
    verify(other)
    verify(bearer=b'g' * 64)
    verify(bearer=(b'a' if token[:1] != b'a' else b'b') + token[1:])
    copy = store / other / record.name
    copy.parent.mkdir(mode=0o700)
    record_data = json.loads(record_bytes)
    record_data['runId'] = other
    copy.write_text(json.dumps(record_data))
    copy.chmod(0o600)
    verify(other)  # Correctly located record with altered Run remains unusable.
    for field, value in [('permission', 'other.read'), ('session', 'other-session')]:
        record.write_text(json.dumps({**json.loads(record_bytes), field: value}))
        verify()
    record.unlink()
    record.symlink_to(copy)
    verify()
    record.unlink()
    record.write_bytes(record_bytes)
    record.chmod(0o644)
    verify()
    record.chmod(0o600)
    verify(okay=True)
    revoke = [cli, 'events', 'revoke', '--run', run, '--grant-id', grant_id]
    result = subprocess.run(revoke, capture_output=True, check=True)
    assert json.loads(result.stdout)['revoked'] and not record.exists() and token not in result.stdout + result.stderr
    assert not json.loads(subprocess.run(revoke, capture_output=True, check=True).stdout)['revoked']
    verify()
    assert path.read_bytes() == token  # Revocation invalidates the verifier, not the user's output file.
print('PTY event grant, disclosure, native scope binding, tamper and revoke passed')

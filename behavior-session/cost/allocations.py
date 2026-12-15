# SPDX-License-Identifier: MIT
"""Measure the locally built cost fixture only (Linux Valgrind DHAT, fresh process per case)."""
import json
import os
from pathlib import Path
import platform
import re
import subprocess as sp
import sys
import tempfile

MODES = ('direct', 'native-c', 'native-cpp', 'js-source', 'js-item', 'js-bytecode')
TAGS = {re.compile(rf'\bcost_alloc_{name}(?:<|\()'): name for name in ('mount', 'warmup', 'steady')}


def profile(bench, directory, mode, control):
    kind = 'control' if control else 'steady'
    profile_path = directory / f'{mode}-{kind}.json'
    child = sp.run(['valgrind', '--tool=dhat', '--mode=heap', '--num-callers=100',
                    f'--dhat-out-file={profile_path}', str(bench), mode, '--alloc-' + kind],
                   cwd=bench.parent, capture_output=True, text=True, timeout=180)
    if child.returncode:
        raise RuntimeError(f'{mode} {kind} DHAT failed: {child.stderr}\n{child.stdout}')
    fixture = json.loads(child.stdout)
    data = json.loads(profile_path.read_bytes())
    assert data['dhatFileVersion'] == 2 and data['mode'] == 'heap', (mode, data.keys())
    phases = {name: {'allocationEvents': 0, 'requestedBytes': 0}
              for name in ('mount', 'warmup', 'steady', 'outsideTaggedPhases')}
    for point in data['pps']:
        frames = [data['ftbl'][index] for index in point['fs']]
        matched = {name for tag, name in TAGS.items() if any(tag.search(frame) for frame in frames)}
        assert len(matched) <= 1, frames
        bucket = phases[next(iter(matched), 'outsideTaggedPhases')]
        bucket['allocationEvents'] += point['tbk']
        bucket['requestedBytes'] += point['tb']
    totals = {metric: sum(bucket[metric] for bucket in phases.values())
              for metric in ('allocationEvents', 'requestedBytes')}
    summary = re.search(r'Total:\s*([\d,]+) bytes in ([\d,]+) blocks', child.stderr)
    assert summary, child.stderr
    assert [totals['requestedBytes'], totals['allocationEvents']] == [int(n.replace(',', '')) for n in summary.groups()]
    return fixture, phases, totals


def verify(row, mode, samples):
    assert row['format'] == 'domiro.behavior.cost.allocation-fixture/1' and row['mode'] == mode
    assert row['warmupSteps'] == 128 and row['sampleSteps'] == samples and not row['renderOrIPC']
    assert row['pairedBytecodeFromLocalCompiler'] == (mode == 'js-bytecode')
    tick = samples + 128
    probe = ({'model': 'self', 'action': 'observed', 'args': {'tag': 'parity', 'x': tick + 3, 'y': 4 + tick*2}}
             if mode.startswith('js-') else None)
    assert row['parity'] == {'ticks': tick, 'positionEffects': tick*2, 'positions': [[tick+3, 4, 0], [3, 4+tick*2, 0]],
                             'jsActionProbe': probe}, row


def count(bench, counter, mode, samples):
    method = '--alloc-steady' if samples else '--alloc-control'
    child = sp.run([bench, mode, method], env=dict(os.environ, LD_PRELOAD=str(counter)),
                   cwd=bench.parent, capture_output=True, text=True, timeout=30)
    if child.returncode:
        raise RuntimeError(f'{mode} {method}: {child.stderr}')
    row = json.loads(child.stdout)
    verify(row, mode, samples)
    phases = {name: dict(zip(('allocationEvents', 'requestedBytes'), bucket))
              for name, bucket in zip(('setupOutsideMount', 'mount', 'warmup', 'steady'),
                                      row.pop('counterBeforeProbe'), strict=True)}
    return row, phases

def main(bench):
    # This invoke has no arbitrary code/manifest argument; prevent accidental targeting of a production process.
    assert sys.platform == 'linux' and os.getuid() != 0 and bench.name == 'domiro-behavior-cost'
    assert {p.name for p in Path('/sys/class/net').iterdir()} == {'lo'}, 'use the offline benchmark container'
    assert platform.machine() == 'x86_64' and os.confstr('CS_GNU_LIBC_VERSION').startswith('glibc ')
    observations = []
    with tempfile.TemporaryDirectory(prefix='domiro-heap-') as path:
        directory = Path(path)
        counter = directory / 'allocation_counter.so'
        sp.run(['cc', '-std=c11', '-O2', '-shared', '-fPIC', '-o', counter,
                Path(__file__).with_name('allocation_counter.c')], check=True)
        for mode in MODES:
            _, control = count(bench, counter, mode, 0)
            fixture, phases = count(bench, counter, mode, 2000)
            assert control['steady'] == {'allocationEvents': 0, 'requestedBytes': 0}
            assert all(phases[p] == control[p] for p in ('mount', 'warmup')), (mode, phases, control)
            assert phases['mount']['allocationEvents'] > 0
            observation = {'fixture': fixture, 'libcPhasesBeforeProbe': phases,
                           'libcZeroSteadyControl': control,
                           'averagePerSteadyStep': {k: v/2000 for k, v in phases['steady'].items()}}
            if not mode.startswith('js-'):
                cdoc, cbuckets, ctotal = profile(bench, directory, mode, True)
                doc, buckets, total = profile(bench, directory, mode, False)
                verify(cdoc, mode, 0)
                verify(doc, mode, 2000)
                assert cbuckets['steady'] == control['steady']
                assert buckets['steady'] == phases['steady'], (mode, buckets, phases)
                assert all(buckets[p] == cbuckets[p] for p in ('mount', 'warmup', 'outsideTaggedPhases'))
                observation['dhatCalibration'] = {'taggedPhases': buckets, 'wholeProcess': total,
                    'zeroSteadyControl': {'taggedPhases': cbuckets, 'wholeProcess': ctotal}}
            observations.append(observation)
    print(json.dumps({'format': 'domiro.behavior.cost.heap/1',
                      'dhat': sp.check_output(['valgrind', '--version'], text=True).strip(),
                      'dhatScript': 'Not measured: JS modes use the libc interposer without Valgrind',
                      'machine': platform.machine(), 'kernel': platform.release(), 'glibc': os.confstr('CS_GNU_LIBC_VERSION'),
                      'definition': {
                          'allocationEvents': 'Successful intercepted malloc/calloc/realloc/aligned_alloc/memalign/posix_memalign calls in this benchmark child; includes realloc successes (even in place)',
                          'requestedBytes': 'Sum of request sizes, not retained bytes, RSS or a GPU counter',
                          'libcCoverage': 'Calls resolving to the child interposer, including dynamically loaded native or JS modules when they use these libc APIs. Not separate VM/module totals. Excludes internal libc/loader aliases, private suballocations, mmap, failed requests, and probe/output/teardown.',
                          'dhatCalibration': 'Direct/native only, DHAT heap tbk/tb; intercepted allocations over whole process, attributed by stack. Outside phase includes probe/output/teardown and any untagged stacks.',
                          'mount': 'First mount and initial verify in fresh process, not cold OS file cache. Paired metadata decode counted as outside-mount setup; local compilation not profiled.',
                          'warmup': 'First 128 fixed steps plus position/tick parity verification',
                          'steady': '2000 following fixed steps plus verification, no baseline subtraction; average only',
                          'limits': 'No renderer, IPC, GPU or performance timing. Interposer only in isolated benchmark child; no VM or watchdog changes.'},
                      'observations': observations}, sort_keys=True))


if __name__ == '__main__':
    main(Path(sys.argv[1]).resolve(strict=True))

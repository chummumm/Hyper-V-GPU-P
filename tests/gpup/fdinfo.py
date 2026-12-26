#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""On a dedicated guest without monitors, sample VA clients and reuse a DRM file."""
from pathlib import Path
import ctypes as ct
import os
import signal
import subprocess
import time

PARAM = Path('/sys/module/accelp/parameters')
ENCODE = ('accelp-run ffmpeg -nostdin -v error -vaapi_device /dev/dri/renderD128 '
          '-re -f lavfi -i testsrc2=size=1280x720:rate=30 -vf format=nv12,hwupload '
          '-t 16 -an -c:v h264_vaapi -qp 24 -f null -').split()


def counter(name):
    return int((PARAM / name).read_text())


def sample(proc):
    assert proc.poll() is None, 'encoder exited'
    clients = {}
    aliases = 0
    for fd in Path(f'/proc/{proc.pid}/fdinfo').iterdir():
        try:
            data = fd.read_text()
        except FileNotFoundError:
            continue
        if 'gpup-bound-bytes:' not in data:
            continue
        aliases += 1
        fields = {k: v.strip() for k, v in (line.split(':', 1)
                  for line in data.splitlines() if ':' in line)}
        assert fields['gpup-error'] == '0'
        engines = {k: int(v.split()[0]) for k, v in fields.items()
                   if k.startswith('drm-engine-') and v.endswith(' ns')}
        clients[fields['drm-client-id']] = engines
    assert clients and any('drm-engine-video0' in v for v in clients.values()), clients
    return sum(sum(v.values()) for v in clients.values()), set(clients), aliases


def reused_file():
    """A browser can keep one render file across many short GPU sessions."""
    prefix = Path(os.environ.get('ACCELP_PREFIX', '/opt/accelp'))
    lib = ct.CDLL(str(prefix / 'lib/accelp.so'))
    lib.gpup_3d_open.argtypes = [ct.c_int, ct.c_uint32]
    lib.gpup_3d_open.restype = ct.c_void_p
    lib.gpup_3d_close.argtypes = lib.gpup_3d_queue.argtypes = [ct.c_void_p]
    fd = os.open('/dev/dri/renderD128', os.O_RDWR | os.O_CLOEXEC)

    def engine_time():
        lines = Path(f'/proc/self/fdinfo/{fd}').read_text().splitlines()
        return sum(int(line.split()[1]) for line in lines if line.startswith('drm-engine-'))

    total = 0
    try:
        # The second workload is shorter than the first. Merely taking the
        # maximum of two per-session counters would lose its contribution.
        for count in (96, 8, 16):
            dev = lib.gpup_3d_open(fd, 65536)
            if not dev:
                raise RuntimeError('cannot create render workload')
            try:
                for _ in range(count):
                    if lib.gpup_3d_queue(dev):
                        raise RuntimeError('failed to submit marker')
                time.sleep(.15)
                current = engine_time()
                assert current > total, ('stale client counter', total, current)
                total = current
            finally:
                if lib.gpup_3d_close(dev):
                    raise RuntimeError('render device did not close')
            time.sleep(.15)
            queries = counter('stats_queries')
            assert engine_time() == total
            assert counter('stats_queries') == queries, 'sampled a closed device'
        print('DRM file reuse, 3 active periods, no closed-device queries')
    finally:
        os.close(fd)


def main():
    if counter('open_files'):
        raise SystemExit('requires a dedicated idle guest')
    queries = counter('stats_queries')
    errors = counter('stats_errors')
    lost = counter('device_losses')
    children = []
    try:
        for _ in range(2):
            children.append(subprocess.Popen(ENCODE))
        a, b = children
        time.sleep(1.1)
        assert counter('stats_queries') == queries, 'statistics polled without a reader'
        a0, owners, aliases = sample(a)
        a1, _, _ = sample(a)
        delta = counter('stats_queries') - queries
        assert a1 == a0 and 0 < delta <= 2, (a0, a1, delta)
        print('no reader: 0 queries; duplicate reads:', aliases, 'fds,', delta, 'queries')
        b0, others, _ = sample(b)
        assert owners.isdisjoint(others)
        time.sleep(.55)
        assert sample(a)[0] > a1 and sample(b)[0] > b0
        a.send_signal(signal.SIGSTOP)
        time.sleep(.55)
        a2, b2 = sample(a)[0], sample(b)[0]
        time.sleep(.8)
        a3, b3 = sample(a)[0], sample(b)[0]
        print('paused and running client delta (ns):', a3-a2, b3-b2)
        assert a3 == a2 and b3 > b2
        time.sleep(1.5)
        sample(a)
        n = counter('stats_queries')
        time.sleep(.22)
        sample(a)
        assert counter('stats_queries') == n, 'inactive engines still being polled'
        a.send_signal(signal.SIGCONT)
        time.sleep(.65)
        assert sample(a)[0] > a3, 'no activity after resume'
    finally:
        for p in children:
            if p.poll() is None:
                p.send_signal(signal.SIGCONT)
                p.terminate()
                try:
                    p.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait(timeout=4)
    reused_file()
    assert counter('stats_errors') == errors and counter('device_losses') == lost
    assert counter('open_files') == 0 and counter('bound_bytes') == 0
    print('fdinfo: PASS')


if __name__ == '__main__':
    main()

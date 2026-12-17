#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""On a dedicated guest without monitors, sample two of our own VA clients."""
from pathlib import Path
import signal
import subprocess
import time

PARAM = Path('/sys/module/gpup/parameters')
ENCODE = ('gpup-run ffmpeg -nostdin -v error -vaapi_device /dev/dri/renderD128 '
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
    assert counter('stats_errors') == errors and counter('device_losses') == lost
    assert counter('open_files') == 0 and counter('bound_bytes') == 0
    print('fdinfo: PASS')


if __name__ == '__main__':
    main()

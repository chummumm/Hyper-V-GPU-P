#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Bounded client exit test, only signal children started here. Run on an idle guest."""
import argparse
import os
from pathlib import Path
import random
import subprocess as sp
import time

params = Path('/sys/module/accelp/parameters')


COUNTERS = ('open_files', 'bound_bytes', 'device_losses', 'quota_refusals',
            'live_allocations', 'live_fences', 'generation')


def counters():
    return {name: int((params / name).read_text()) for name in COUNTERS}


def active(proc):
    if proc.poll() is not None:
        raise RuntimeError(f'workload exited early ({proc.returncode})')
    nodes = set()
    for f in Path(f'/proc/{proc.pid}/fdinfo').iterdir():
        try:
            for line in f.read_text().splitlines():
                if line.startswith('gpup-jobs-') and int(line.split()[-1]):
                    nodes.add(int(line.split(':')[0][10:]))
        except FileNotFoundError:
            continue
    return nodes


def run(args):
    baseline = counters()
    if any(baseline[k] for k in ('open_files', 'bound_bytes', 'live_allocations', 'live_fences')):
        raise RuntimeError('other GPU users are active')
    randomizer = random.Random(args.seed)
    transcode = [os.getenv('FFMPEG', 'ffmpeg'), '-nostdin', '-v', 'error', '-xerror',
                 '-re', '-hwaccel', 'vaapi', '-hwaccel_device',
                 '/dev/dri/renderD128', '-hwaccel_output_format', 'vaapi', '-i', args.clip,
                 '-vf', 'scale_vaapi=w=960:h=540:format=nv12', '-an', '-c:v',
                 'h264_vaapi', '-g', '30', '-qp', '24', '-f', 'null', '-']
    commands = [transcode, transcode, ['./check-vulkan12', '--core13', '1000000']]
    for i in range(args.rounds):
        children = []
        try:
            for cmd in commands:
                children.append(sp.Popen(cmd, stdout=sp.DEVNULL, stderr=None if os.getenv('GPUP_TEST_VERBOSE') else sp.DEVNULL))
            end = time.monotonic() + 10
            while True:
                engines = [active(p) for p in children]
                if all({0, 1, 4} <= nodes for nodes in engines[:2]) and 0 in engines[2]:
                    break
                if time.monotonic() >= end:
                    raise RuntimeError(f'incomplete engine activity {engines}')
                time.sleep(.025)
            randomizer.shuffle(children)
            for child in children:
                time.sleep(randomizer.uniform(.01, .08))
                child.kill()
                if child.wait(timeout=10) != -9:
                    raise RuntimeError(f'{child.args[0]} exited {child.returncode} before SIGKILL')
        finally:
            for child in children:
                if child.poll() is None:
                    child.kill()
                child.wait(timeout=10)
        end = time.monotonic() + 10
        while counters() != baseline:
            if time.monotonic() >= end:
                raise RuntimeError(f'counter drift from {baseline} to {counters()}')
            time.sleep(.1)
        print('round', i + 1, 'children=3 idle', baseline, flush=True)
    sp.run(['./check-vulkan12', '--core13'], check=True, timeout=20)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('clip', help='H.264 720p, at least four seconds')
    parser.add_argument('--rounds', type=int, default=3)
    parser.add_argument('--seed', type=int, default=17)
    run(parser.parse_args())

#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Opt-in formatting of existing procps top and htop 3.4.1 user configs."""
import argparse
import os
from pathlib import Path
import tempfile

# top interpolates one PID. Do not put any other percent signs in this command.
INSPECT = (
    "pipe\tGPU-P\t/usr/bin/awk '"
    'FNR==1{s=g=0} $1=="drm-driver:"{g=($2=="accelp")} g&&$1=="drm-client-id:"{id=$2;s=!seen[id]++} '
    's&&/^drm-engine-/{print "Client",id,substr($1,12),$2/1000000,"ms"} '
    's&&$1=="gpup-bound-bytes:"{print "Client",id,"bound MiB:",$2/1048576;found=1} '
    's&&$1=="gpup-error:"{print "Error:",$2} '
    's&&/^gpup-jobs-/{print $1,$2} END{if(!found)print "No visible GPU-P client"}'
    "' /proc/%d/fdinfo/* 2>/dev/null"
)


def top(text):
    if not text.startswith("top's Config File"):
        raise ValueError('Save a top configuration with W first')
    for line in text.splitlines():
        if line == INSPECT:
            return text
        if line.split('\t')[1:2] == ['GPU-P']:
            raise ValueError('An unrelated GPU-P inspection entry already exists')
    return text.rstrip('\n') + '\n' + INSPECT + '\n'


def htop(text):
    lines = text.splitlines()
    settings = dict(line.split('=', 1) for line in lines if '=' in line)
    if settings.get('htop_version') != '3.4.1' or 'screen:Main' not in settings:
        raise ValueError('Expected a saved htop 3.4.1 configuration with a Main tab')

    def set_fields(key, values):
        old = key + '=' + settings[key]
        lines[lines.index(old)] = key + '=' + ' '.join(values)

    # Numeric legacy IDs are zero-based. The named screen is used by htop 3.
    for key, cpu, extra in [('fields', '46', ['132', '131']),
                            ('screen:Main', 'PERCENT_CPU', ['GPU_PERCENT', 'GPU_TIME'])]:
        columns = settings[key].split()
        pos = columns.index(cpu) + 1 if cpu in columns else max(0, len(columns)-1)
        columns[pos:pos] = [field for field in extra if field not in columns]
        set_fields(key, columns)
    if not any('GPU' in v.split() for k, v in settings.items() if k.startswith('column_meters_')):
        meter = 'column_meters_0'
        modes = 'column_meter_modes_0'
        if len(settings[meter].split()) != len(settings[modes].split()):
            raise ValueError('Inconsistent meter configuration')
        set_fields(meter, settings[meter].split() + ['GPU'])
        set_fields(modes, settings[modes].split() + ['1'])
    if 'screen:GPU' not in settings:
        lines += ['screen:GPU=PID USER GPU_PERCENT GPU_TIME PERCENT_CPU M_RESIDENT Command',
                  '.sort_key=GPU_PERCENT', '.sort_direction=-1']
    return '\n'.join(lines) + '\n'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('program', choices=['top', 'htop'])
    parser.add_argument('config', type=Path)
    args = parser.parse_args()
    path = args.config
    if path.is_symlink() or not path.is_file() or path.stat().st_uid != os.getuid():
        parser.error('Expected an existing regular configuration owned by the caller')
    original = path.read_text()
    updated = {'top': top, 'htop': htop}[args.program](original)
    if updated == original:
        return
    with tempfile.NamedTemporaryFile(mode='w', dir=path.parent, delete=False) as tmp:
        try:
            tmp.write(updated)
            tmp.close()
            if path.read_text() != original:
                raise RuntimeError('Configuration changed during update')
            os.replace(tmp.name, path)
        finally:
            Path(tmp.name).unlink(missing_ok=True)


if __name__ == '__main__':
    main()

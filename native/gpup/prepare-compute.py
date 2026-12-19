#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build and validate stateless Intel GPU kernels for every supported target."""
from hashlib import sha256
import os
from pathlib import Path
import re
import shlex
from struct import Struct, unpack_from
import subprocess
from tempfile import TemporaryDirectory

src = Path(__file__).resolve().parent
targets = re.findall(r'^\s+X\((\w+),\s+0x([a-f0-9]{4}),\s+(\d+)\)',
                     (src/'intel_targets.h').read_text(), re.M)
kernels = {'plane': 'gpup_plane_xor', 'tile': 'gpup_unpack_tile4',
           'square': 'gpup_square', 'vpp': 'gpup_vpp_stage'}


def compile_all(dest):
    # Use the outer jobserver. Each ocloc instance gets a distinct output.
    compiler = shlex.quote(os.environ.get('OCLOC', 'ocloc')).replace('$', '$$')
    flags = shlex.quote(f'-I"{src}" -cl-std=CL1.2 -cl-intel-greater-than-4GB-buffer-required')
    rules = ['rule ocl', f'  command = {compiler} compile -file $in -device 0x$id -64 '
             f'-options {flags}" $options" -output $name -output_no_suffix -out_dir .',
             '  description = AOT $name']
    for _, device, ver in targets:
        for stem in kernels:
            name = f'{stem}-{device}'
            path = str(src/(stem+'.cl')).replace('$', '$$').replace(' ', '$ ')
            rules += [f'build {name}.bin: ocl {path}', f'  id = {device}', f'  name = {name}']
            if ver == '120':
                rules.append('  options = -DGPUP_Y')
    (dest/'build.ninja').write_text('\n'.join(rules)+'\n')
    subprocess.run(['ninja', '-C', str(dest)], check=True)


def extract(elf, name):
    if not elf.startswith(b'\x7fELF\x02\x01'):
        raise ValueError('Expected a little-endian ELF64 zebin')
    offset, = unpack_from('<Q', elf, 40)
    stride, count, names = unpack_from('<HHH', elf, 58)
    header = Struct('<IIQQQQIIQQ')
    sections = [header.unpack_from(elf, offset+i*stride) for i in range(count)]

    def body(s):
        return elf[s[4]:s[4]+s[5]]

    strings = body(sections[names])
    files = {strings[s[0]:].split(b'\0', 1)[0].decode(): body(s) for s in sections}
    # The only relocation in the software ID prologue is outside the
    # executed code. Xe-LP uses the full, unrelocated entry point.
    text = files['.text.'+name]
    info = files['.ze_info'].decode().split('kernels_misc_info:')[0]
    return text, info


def program(elf, stem, ver):
    text, info = extract(elf, kernels[stem])
    lp = ver == 120
    simd, local = (16, 256) if stem == 'vpp' else (32, 1024)
    skip = 0 if lp else 192 if ver == 125 else 128
    ids = 64 if ver >= 200 else simd*6
    env = dict(re.findall(r'^\s*(\w+):\s+(\d+)$', info, re.M))
    grfs = int(env['grf_count'])
    wide = ver >= 350
    args = ([('indirect_data_pointer', 0, 8), ('scratch_pointer', 8, 8)] if wide else [])
    args.append(('global_id_offset', 16 if wide else 0, 12))
    if lp:
        args.extend([('local_size', 12, 12), ('enqueued_local_size', 32, 12)])
    start = 48 if lp else 32 if wide else 16
    args.extend([('arg_bypointer', start+8*i, 8) for i in range(2)])
    args.extend([('arg_byvalue', start+16+4*i, 4) for i in range(4)])
    args.append(('local_id', 0, ids))
    fields = re.findall(r'arg_type:\s+(\w+)\s+offset:\s+(\d+)\s+size:\s+(\d+)', info)
    if (int(env.get('offset_to_skip_per_thread_data_load', 0)) != skip or
            int(env.get('inline_data_payload_size', 0)) != (0 if lp else 64 if wide else 32) or
            grfs not in ((32, 64, 128) if wide else (64, 128) if ver == 300 else (128,)) or
            int(env['simd_size']) != simd or
            not re.search(r'required_work_group_size:\s+\[ %d, 1, 1 \]' % local, info) or
            [int(i) for i in re.findall(r'arg_index:\s+(\d+)', info)] != list(range(6)) or
            len(re.findall(r'addrmode:\s+stateless', info)) != 2 or
            [(typ, int(off), int(n)) for typ, off, n in fields] != args or
            not 0 < len(text)-skip <= 65536):
        raise ValueError(f'{stem} Gen{ver} payload or instruction size changed')
    # Pinned instructions and payload description, excluding ELF build paths.
    fingerprint = sha256(text + info.encode()).hexdigest()
    return fingerprint, text[skip:], (simd, local, grfs, ids, ver)


def generate(dest):
    expected = dict(line.split()[::-1] for line in (src/'compute.sha256').read_text().splitlines())
    arrays, rows = {}, []
    for target, device, ver in targets:
        for stem in kernels:
            name = f'{stem}-{device}'
            digest, code, params = program((dest/(name+'.bin')).read_bytes(), stem, int(ver))
            if expected.pop(name, None) != digest:
                raise SystemExit(f'Unrecognized {name}. Verify the pinned ocloc and IGC versions.')
            var = arrays.setdefault(code, f'isa_{stem}_{device}')
            rows.append(f' [GPUP_BIN_{target}][GPUP_CS_{stem.upper()}] = '
                        f'{{{var}, sizeof {var}, '+', '.join(map(str, params))+'},')
    if expected or not rows:
        raise SystemExit('Compiler manifest does not match intel_targets.h')
    with Path('compute_programs.inc').open('w') as out:
        for code, name in arrays.items():
            print(f'static const uint8_t {name}[] = {{', file=out)
            for i in range(0, len(code), 32):
                print(','.join(map(str, code[i:i+32]))+',', file=out)
            print('};', file=out)
        print('static const struct gpup_code programs[GPUP_BIN_COUNT][GPUP_CS_COUNT] = {',
              *rows, '};', sep='\n', file=out)


if __name__ == '__main__':
    if test := os.environ.get('GPUP_TEST_ZEBINS'):
        dest = Path(test).resolve()
        dest.mkdir()
        compile_all(dest)
        generate(dest)
    else:
        with TemporaryDirectory(dir='.') as tmp:
            compile_all(Path(tmp))
            generate(Path(tmp))

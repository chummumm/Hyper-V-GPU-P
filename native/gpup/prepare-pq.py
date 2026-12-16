#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the two 7D67 pixel shaders for limited-range BT.2020 PQ to BT.709.

The IGT prologue interpolates normalized UV coordinates for 16 pixels.
Two sampler reads use the same coordinates on the full Y and half UV planes.
All color operations run on the GPU. No runtime compiler or lookup image.
"""
from pathlib import Path
import os
import struct
import subprocess
import sys

prologue = (Path(sys.argv[1]) / 'lib/i915/shaders/ps/gen12p71_render_copy.asm').read_text()
prologue = prologue[:prologue.index('(W)      send.smpl')]
assert prologue.count('mad (8|M0)') == 8
lines = []

def imm(f):
    return f"0x{struct.unpack('<I', struct.pack('<f', f))[0]:08x}:f"

def op(inst, dst, *src, sat=False):
    # Each SIMD16 value uses two GRFs. Integers name registers, floats are constants.
    args = ' '.join(f'r{r}.0<8;8,1>:f' if isinstance(r, int) else imm(r) for r in src)
    lines.append(f"(W) {inst} (16|M0) {'(sat)' if sat else ''}r{dst}.0<1>:f {args}")

def dot(dst, regs, coeff, bias, sat=False):
    op('mul', dst, regs[0], coeff[0])
    for r, factor in zip(regs[1:], coeff[1:]):
        op('mul', 60, r, factor)
        op('add', dst, dst, 60)
    op('add', dst, dst, bias, sat=sat)

def power(r, exponent):
    op('math.log', r, r)
    op('mul', r, r, exponent)
    op('math.exp', r, r)

def pq(r):
    # ST 2084. Output is linear light in units of 10,000 cd/m².
    power(r, 32 / 2523)
    op('mul', 52, r, -2392 / 128)
    op('add', 52, 52, 2413 / 128)
    op('math.inv', 52, 52)
    op('add', r, r, -3424 / 4096, sat=True)
    op('mul', r, r, 52, sat=True)
    power(r, 16384 / 2610)

def maximum(dst, a, b):
    # Values are in [0,1]. max(a,b) = clamp(a-b,0,1)+b.
    op('mul', 52, b, -1.0)
    op('add', dst, a, 52, sat=True)
    op('add', dst, dst, b)

def shader(chroma, blend, p010):
    lines.clear()
    lines.append(prologue)
    # The sampler truncates fractional texel coordinates. Move exact centers
    # just past the boundary to absorb interpolation roundoff (less than
    # 1/512 texel even at width 3840). Edge coordinates are clamped.
    for coord in ([] if p010 else [113, 115]):
        op("add", coord, coord, 2**-21)
    if p010:
        # Filter in UNORM16, then round *once* to ten bits and explicitly
        # clear the low six bits before storing the P010 components.
        lines.append('(W) send.smpl (16|M0) r12 r113 null:0 0x0 0x08840001')
        for dst, reg in [(113,12), (115,14)]:
            op('mul', reg, reg, 65535/64)
            op('rnde', reg, reg)
            op('mul', dst, reg, 64/65535)
        return finish()
    for slot, reg in [(1, 12), (2, 20)]:
        lines.append(f'(W) send.smpl (16|M0) r{reg} r113 null:0 0x0 0x0884000{slot}')
    if blend:
        # Slot 1 is one plane of NV12. Slot 2 is premultiplied BGRA,
        # returned by the sampler as RGBA. Apply limited-range offsets
        # only in proportion to coverage, including on the chroma grid.
        dot(28, [20,22,24], [0.2126,0.7152,0.0722], 0.0)
        op('mul', 30, 26, -1.0)
        op('add', 30, 30, 1.0)
        if chroma:
            for dst, base, component, k in [(113,12,24,0.0722), (115,14,20,0.2126)]:
                gain = 112 / (255 * (1-k))
                dot(dst, [component,28,26], [gain,-gain,128/255], 0.0)
                op('mul', 32, base, 30)
                op('add', dst, dst, 32, sat=True)
        else:
            dot(113, [28,26], [219/255,16/255], 0.0)
            op('mul', 32, 12, 30)
            op('add', 113, 113, 32, sat=True)
            op('mov', 115, 0.0)
        return finish()
    for reg, offset, span in [(12, 64, 876), (20, 512, 896), (22, 512, 896)]:
        op('mul', reg, reg, 65535 / (64 * span))
        op('add', reg, reg, -offset / span)
    # Non-constant luminance BT.2020 Y'CbCr.
    dot(28, [12,22], [1.0,1.4746], 0.0, True)
    dot(30, [12,20,22], [1.0,-0.1645531268,-0.5713531268], 0.0, True)
    dot(32, [12,20], [1.0,1.8814], 0.0, True)
    for channel in [28,30,32]:
        pq(channel)
    # Linear BT.2020 to BT.709 primaries, clip negative/out-of-gamut components.
    dot(34, [28,30,32], [1.660491,-0.587641,-0.072850], 0.0, True)
    dot(36, [28,30,32], [-0.124550,1.132900,-0.008350], 0.0, True)
    dot(38, [28,30,32], [-0.018151,-0.100579,1.118730], 0.0, True)
    # Common shoulder, 100-nit display. Ideal black, display gamma 2.4.
    maximum(40, 34, 36)
    maximum(42, 40, 38)
    op('add', 42, 42, 0.01)
    op('math.inv', 42, 42)
    for channel in [34,36,38]:
        op('mul', channel, channel, 42, sat=True)
        power(channel, 1 / 2.4)
    dot(44, [34,36,38], [0.2126,0.7152,0.0722], 0.0)
    if chroma:
        for dst, color, k in [(113,38,0.0722), (115,34,0.2126)]:
            gain = 112 / (255 * (1-k))
            dot(dst, [color,44], [gain,-gain], 128 / 255)
    else:
        dot(113, [44], [219 / 255], 16 / 255)
        op('mov', 115, 0.0)
    return finish()

def finish():
    op('mov', 117, 0.0)
    op('mov', 119, 1.0)
    lines.append('(W) send.rc (16|M0) null r113 null:0 0x0 0x10031000 {EOT}')
    return '\n'.join(lines)+'\n'

with Path('pq-state.inc').open('w') as out:
    for plane in ['y', 'uv', 'blend_y', 'blend_uv', 'p010']:
        asm = Path(f'pq-{plane}.asm')
        asm.write_text(shader(plane.endswith('uv'), plane.startswith('blend'), plane == 'p010'))
        binary = asm.with_suffix('.bin')
        subprocess.run([os.getenv('IGA64', 'iga64'), '-p=12p71', '-Xauto-deps', '-a',
                        str(asm), '-o', str(binary)], check=True)
        data = binary.read_bytes()
        assert 0 < len(data) <= 4096 and len(data) % 16 == 0
        print(f'static const uint32_t pq_{plane}[][4] = {{',file=out)
        for row in struct.iter_unpack('<4I', data):
            print('   {'+', '.join(hex(x) for x in row)+'},', file=out)
        print('};', file=out)

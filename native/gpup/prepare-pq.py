#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build Xe-LPG shaders for scaling, tone mapping and subtitle compositing.

The IGT prologue interpolates normalized UV coordinates for 16 pixels.
Build only valid stage sequences. Crop constants are filled at submission.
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

# BT.2100 HLG with an ideal black, 1000 cd/m² display and system gamma
# 1.2. Both curve segments meet with the same slope. Use a bounded
# transition narrower than a ten-bit code, without SIMD control flow.
HLG_A, HLG_B, HLG_C = 0.17883277, 0.28466892, 0.55991073
LN2 = 0.6931471805599453

def join_curve(dst, reg, threshold, low, high):
    op('add', 56, reg, -threshold)
    op('mul', 56, 56, 65536.0, sat=True)
    op('mul', 58, low, -1.0)
    op('add', 58, high, 58)
    op('mul', 58, 58, 56)
    op('add', dst, low, 58, sat=True)

def hlg_display():
    # Invert the signal OETF to scene light. The OOTF uses a common
    # luminance gain for all components, not a per-channel gamma.
    for r in (28, 30, 32):
        op('mul', 52, r, r)
        op('mul', 52, 52, 1/3)
        op('add', 54, r, -HLG_C)
        op('mul', 54, 54, 1/(HLG_A*LN2))
        op('math.exp', 54, 54)
        op('add', 54, 54, HLG_B)
        op('mul', 54, 54, 1/12)
        join_curve(r, r, .5, 52, 54)
    dot(46, [28,30,32], [.2627,.6780,.0593], 0.0)
    power(46, .2)
    op('mul', 46, 46, .1)  # Convert to the same 10,000-nit units as PQ.
    for r in (28, 30, 32):
        op('mul', r, r, 46)

def hlg_caption():
    # Inverse OOTF. Bound the luminance at black before the negative power.
    dot(46, [34,36,38], [.2627,.6780,.0593], 1e-10)
    power(46, 1/1.2-1)
    op('mul', 46, 46, (.203)**(1/1.2))
    for dst, r in [(20,34), (22,36), (24,38)]:
        op('mul', r, r, 46, sat=True)
        op('mul', 52, r, 3.0)
        power(52, .5)
        op('add', 54, r, -HLG_B/12, sat=True)
        op('add', 54, 54, 1e-10)
        op('mul', 54, 54, 12.0)
        op('math.log', 54, 54)
        op('mul', 54, 54, HLG_A*LN2)
        op('add', 54, 54, HLG_C)
        join_curve(dst, r, 1/12, 52, 54)
        op('mul', dst, dst, 26)

def hdr_caption(space):
    # Undo coverage before changing primaries. Treat the SDR canvas as
    # gamma 2.2 with 203 cd/m² reference white. Protect transparent pixels.
    op('add', 32, 26, 1e-10)
    op('math.inv', 32, 32)
    for reg in (20, 22, 24):
        op('mul', reg, reg, 32, sat=True)
        power(reg, 2.2)
    # Linear BT.709 to BT.2020, followed by the output transfer function.
    dot(34, [20,22,24], [0.627404,0.329283,0.043313], 0.0)
    dot(36, [20,22,24], [0.069097,0.919540,0.011363], 0.0)
    dot(38, [20,22,24], [0.016391,0.088013,0.895596], 0.0)
    if space == 'SUB_HLG':
        hlg_caption()
        return
    for dst, reg in [(20,34), (22,36), (24,38)]:
        op('mul', reg, reg, 203 / 10000)
        power(reg, 2610 / 16384)
        op('mul', 52, reg, 2392 / 128)
        op('add', 52, 52, 1.0)
        op('math.inv', 52, 52)
        op('mul', reg, reg, 2413 / 128)
        op('add', reg, reg, 3424 / 4096)
        op('mul', reg, reg, 52)
        power(reg, 2523 / 32)
        op('mul', dst, reg, 26)

def round_p010(dst, reg):
    # Saturated colour conversions can reach UNORM 1.0. Clamp to code
    # 1023 before rounding so the low six storage bits are always zero.
    op('mul', reg, reg, 65535/(64*1023), sat=True)
    op('mul', reg, reg, 1023.0)
    op('rnde', reg, reg)
    op('mul', dst, reg, 64/65535)

def map_hdr(color):
    # Non-constant luminance BT.2020 Y'CbCr.
    dot(28, [12,22], [1.0,1.4746], 0.0, True)
    dot(30, [12,20,22], [1.0,-0.1645531268,-0.5713531268], 0.0, True)
    dot(32, [12,20], [1.0,1.8814], 0.0, True)
    if color == 'VIDEO_HLG709':
        hlg_display()
    else:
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

def finish():
    op('mov', 117, 0.0)
    op('mov', 119, 1.0)
    lines.append('(W) send.rc (16|M0) null r113 null:0 0x0 0x10031000 {EOT}')
    return '\n'.join(lines)+'\n'

# The two axes each consume five immediates. Keep output coordinates
# untouched so captions always remain in the output coordinate system.
markers = []

def coefficient():
    v = 1001.0 + len(markers)
    markers.append(struct.pack('<f', v))
    return v

def sample(slot, reg, transform):
    if transform:
        for dst in (80, 82):
            op('mul', dst, 113, coefficient())
            op('mul', 84, 115, coefficient())
            op('add', dst, dst, 84)
            op('add', dst, dst, coefficient(), sat=True)
            op('mul', dst, dst, coefficient())
            op('add', dst, dst, coefficient())
    coord = 80 if transform else 113
    lines.append(f'(W) send.smpl (16|M0) r{reg} r{coord} null:0 0x0 0x0884000{slot}')

BT601 = (0.299, 0.114)
BT709 = (0.2126, 0.0722)
BT2020 = (0.2627, 0.0593)

def unit(ten):
    return 256 / 65535 if ten else 1 / 255

def convert(color, src10, dst10, chroma):
    if color == 'VIDEO_KEEP':
        if src10 != dst10:
            for reg in ([12, 14] if chroma else [12]):
                op('mul', reg, reg, unit(dst10) / unit(src10), sat=True)
        return
    for reg, offset, span in [(12, 16, 219), (20, 128, 224), (22, 128, 224)]:
        op('mul', reg, reg, 1 / (unit(src10) * span))
        op('add', reg, reg, -offset / span)
    if color in ('VIDEO_PQ709', 'VIDEO_HLG709'):
        map_hdr(color)
        kr, kb = BT709
    else:
        kr, kb = BT601 if color == 'VIDEO_601_709' else BT709
        kg = 1 - kr - kb
        dot(34, [12,22], [1.0,2*(1-kr)], 0.0)
        dot(36, [12,20,22], [1.0,-2*kb*(1-kb)/kg,-2*kr*(1-kr)/kg], 0.0)
        dot(38, [12,20], [1.0,2*(1-kb)], 0.0)
        kr, kb = BT709 if color == 'VIDEO_601_709' else BT601
    dot(44, [34,36,38], [kr,1-kr-kb,kb], 0.0)
    u = unit(dst10)
    if chroma:
        for dst, component, k in [(12,38,kb), (14,34,kr)]:
            gain = 112 * u / (1-k)
            dot(dst, [component,44], [gain,-gain], 128*u, True)
    else:
        dot(12, [44], [219*u], 16*u, True)

def composite(space, dst10, chroma):
    # Premultiplied BGRA sampled as RGBA. Apply limited range offsets
    # in proportion to coverage, including on the chroma grid.
    if space in ('SUB_PQ', 'SUB_HLG'):
        hdr_caption(space)
    kr, kb = {'SUB_PQ': BT2020, 'SUB_HLG': BT2020, 'SUB_709': BT709, 'SUB_601': BT601}[space]
    u = unit(dst10)
    dot(28, [20,22,24], [kr,1-kr-kb,kb], 0.0)
    op('mul', 30, 26, -1.0)
    op('add', 30, 30, 1.0)
    if chroma:
        for base, component, k in [(12,24,kb), (14,20,kr)]:
            gain = 112 * u / (1-k)
            dot(32, [component,28,26], [gain,-gain,128*u], 0.0)
            op('mul', base, base, 30)
            op('add', base, base, 32, sat=True)
    else:
        dot(32, [28,26], [219*u,16*u], 0.0)
        op('mul', 12, 12, 30)
        op('add', 12, 12, 32, sat=True)

def shader(color, src10, dst10, space, transform, chroma):
    lines.clear()
    markers.clear()
    lines.append(prologue)
    # Center the sampler bin. Transformed inputs have per-plane offsets.
    if not transform and not dst10:
        for coord in (113, 115):
            op('add', coord, coord, 2**-21)
    sample(1, 12, transform)
    dual = color != 'VIDEO_KEEP'
    if dual:
        sample(2, 20, transform)
    convert(color, src10, dst10, chroma)
    if space != 'SUB_NONE':
        sample(3 if dual else 2, 20, False)
        composite(space, dst10, chroma)
    for dst, reg in [(113, 12), (115, 14)]:
        if dst == 115 and not chroma:
            op('mov', dst, 0.0)
        elif dst10:
            round_p010(dst, reg)
        else:
            op('mov', dst, reg)
    return finish()

def variants():
    from itertools import product
    for color, src10, dst10 in product(
            ['VIDEO_KEEP', 'VIDEO_PQ709', 'VIDEO_HLG709', 'VIDEO_601_709', 'VIDEO_709_601'], range(2), range(2)):
        if color in ('VIDEO_PQ709', 'VIDEO_HLG709') and not src10:
            continue
        spaces = ['SUB_NONE']
        if color != 'VIDEO_709_601':
            spaces.append('SUB_709')
        if color in ('VIDEO_KEEP', 'VIDEO_709_601'):
            spaces.append('SUB_601')
        if color == 'VIDEO_KEEP' and src10 and dst10:
            spaces.extend(['SUB_PQ', 'SUB_HLG'])
        for space, transform, chroma in product(spaces, range(2), range(2)):
            yield color, src10, dst10, space, transform, chroma

def assemble(name, source, out):
    asm = Path(f'{name}.asm')
    asm.write_text(source)
    binary = asm.with_suffix('.bin')
    subprocess.run([os.getenv('IGA64', 'iga64'), '-p=12p71', '-Xauto-deps', '-a',
                    str(asm), '-o', str(binary)], check=True)
    data = binary.read_bytes()
    assert 0 < len(data) <= 4096 and len(data) % 16 == 0
    assert len(markers) in (0, 10, 20)
    offsets = []
    for word in markers:
        assert data.count(word) == 1 and data.index(word) % 16 == 12
        offsets.append(str(data.index(word) // 16))
    print(f'static const uint32_t {name}[][4] = {{', file=out)
    for row in struct.iter_unpack('<4I', data):
        print('   {'+', '.join(hex(x) for x in row)+'},', file=out)
    print('};', file=out)
    return '{'+name+', sizeof '+name+', {'+(', '.join(offsets) or '0')+'}}'

with Path('pq-state.inc').open('w') as out:
    programs = {}
    entries = []
    for variant in variants():
        source = shader(*variant)
        if source not in programs:
            programs[source] = assemble(f'vpp_{len(programs)}', source, out)
        key = ''.join(f'[{i}]' for i in variant)
        entries.append(f'   {key} = {programs[source]},')
    print('static const struct vpp_program programs[VIDEO_COLORS][2][2][SUB_COLORS][2][2] = {', file=out)
    print(*entries, sep='\n', file=out)
    print('};', file=out)

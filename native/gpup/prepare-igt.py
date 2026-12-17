#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Use the upstream IGT 2.0 fixed-function state emitter for render batches.

The enabled paths use uncompressed BGRA, R8, RG8, R16 and RG16 buffers. Do
not generate aux, PXP or fast-clear commands, nor call i915 submission.
"""
from pathlib import Path
import sys
lib = Path(sys.argv[1]) / "lib"
v = (lib / "rendercopy.h").read_text()
s = (lib / "rendercopy_gen9.c").read_text()

def part(start, end):
    return s[s.index(start):s.index(end, s.index(start))]

out = v[v.index('static inline void emit_vertex_2s'):v.index('void mtl_render_clearfunc')]
out += part('#define VERTEX_SIZE', '/* see lib/i915/shaders/ps/blit.g7a */')
out += part('static const uint32_t gen12p71_render_copy', '\n};') + '\n};\n'
out += part('static uint32_t lnl_compression_format', 'static void fast_clear_scale')
out += 'static void fast_clear_scale(const struct intel_buf *b,int *x,int *y){ abort(); }\n'
out += part('static uint32_t\ngen7_fill_vertex_buffer_data', '#define PIPE_CONTROL_RENDER_TARGET_FLUSH')
out += part('#define BATCH_STATE_SPLIT', 'void gen9_render_copyfunc')
assert out.count('_3DPRIM_RECTLIST') == 1
out = out.replace('_3DPRIM_RECTLIST', '(ibb->triangle ? _3DPRIM_TRILIST : _3DPRIM_RECTLIST)')
# The test uses an uncompressed pair with no auxiliary table.
out = out.replace('gen12_create_aux_pgtable_state(ibb, aux_pgtable_buf)', '0')
out = out.replace('gen12_emit_aux_pgtable_state(ibb, aux_pgtable_state, true);', 'assert(!aux_pgtable_state && !aux_pgtable_buf);')
for flag in ['true', 'false']:
    out = out.replace('if (intel_bb_pxp_enabled(ibb))\n\t\tgen12_emit_pxp_state(ibb, '+flag+', pxp_scratch_offset);','')
assert 'gen12_emit_' not in out and 'intel_bb_pxp' not in out
# Drop the optional clear-value store. No unbounded GPU writes are emitted.
out = out[:out.index('if (fast_clear || dst->cc.disable)')] + 'assert(!fast_clear);\n' + out[out.index('gen8_emit_sip(ibb);'):]
out = out[:out.index('intel_bb_emit_bbe(ibb);')] + 'assert(intel_bb_offset(ibb) + 32 < BATCH_STATE_SPLIT);\n}\n'
out = out.replace('static struct {', 'static _Thread_local struct {')
# For a scaled full-source rectangle the source endpoints span the
# texture, independently of the destination rectangle's dimensions.
for axis, dim in [('x', 'width'), ('y', 'height')]:
    token = 'src_' + axis + ' + ' + dim
    assert out.count(token) == (1 if axis == 'x' else 2)
    out = out.replace(token, f'(ibb->scale ? intel_buf_{dim}(src) : {token})')
# The VPP passes sample P010 as normalized words. The fixed shader passes
# R or RG through to an R8 or RG8 target. Keep byte-preserving copies separate.
def replace_exact(token, replacement, count=1):
    global out
    assert out.count(token) == count
    out = out.replace(token, replacement)

# A caller-supplied triangle list uses a dedicated vertex page, separate
# from the fixed three vertices produced by the IGT texture copy path.
replace_exact('offset, ibb->batch_offset);',
              'ibb->vertex_count ? VERTEX_PAGE : offset, ibb->batch_offset);')
replace_exact('intel_bb_out(ibb, 3 * VERTEX_SIZE);',
              'intel_bb_out(ibb, (ibb->vertex_count ? ibb->vertex_count : 3) * VERTEX_SIZE);')
replace_exact('intel_bb_out(ibb, 3);\t/* vertex count */',
              'intel_bb_out(ibb, ibb->vertex_count ? ibb->vertex_count : 3);')
# Center the 8-bit fractional sample bin for bilinear P010.
replace_exact("u.f = f / total;", "u.f = (f + (ibb->p010_filter ? 1.0f/512 : 0.0f)) / total;")
replace_exact('gen4_surface_format(buf->bpp, buf->depth)',
              '(buf->format ? buf->format : gen4_surface_format(buf->bpp, buf->depth))')
replace_exact('igt_assert(src->bpp == dst->bpp);',
              'igt_assert(src->bpp == dst->bpp || ibb->vpp);')
replace_exact('= GEN4_MAPFILTER_NEAREST;',
              '= ibb->linear ? GEN4_MAPFILTER_LINEAR : GEN4_MAPFILTER_NEAREST;', 2)
replace_exact('binding_table[1] = gen9_bind_buf(ibb, src, 0, false);',
              '''binding_table[1] = gen9_bind_buf(ibb, src, 0, false);
        if (ibb->uv)
                binding_table[2] = gen9_bind_buf(ibb, ibb->uv, 0, false);
        if (ibb->caption)
                binding_table[3] = gen9_bind_buf(ibb, ibb->caption, 0, false);''')
replace_exact('2 << GEN6_3DSTATE_WM_BINDING_TABLE_ENTRY_COUNT_SHIFT',
              '(ibb->caption ? 4u : ibb->uv ? 3u : 2u) << GEN6_3DSTATE_WM_BINDING_TABLE_ENTRY_COUNT_SHIFT')
# VPP programs get a dedicated 4 KiB instruction page, separate from
# the 2 KiB of dynamic state and the batch. Y and UV each have their own base.
replace_exact('return intel_bb_copy_data(ibb, kernel, size, 64);',
              '''if (ibb->vpp) {
                assert(size <= 4096);
                memcpy(ibb->mem + PQ_PROGRAM, kernel, size);
                return PQ_PROGRAM;
        }
        return intel_bb_copy_data(ibb, kernel, size, 64);''')
replace_exact('/* intruction buffer size */\n\tintel_bb_out(ibb, 1 << 12 | 1);',
              '/* instruction buffer size */\n\tintel_bb_out(ibb, (ibb->vpp ? PQ_PROGRAM : 0) + 4096 + 1);')
Path('igt-state.inc').write_text(out)

# Only the fixed Xe-LPG square test kernel. Do not accept caller-supplied ISA.
import hashlib
import re
square = (lib / 'intel_compute_square_kernels.c').read_text()
square = square.split('unsigned char xelpg_kernel_square_bin[] = {', 1)[1].split('};', 1)[0]
isa = bytes(int(v, 16) for v in re.findall(r'0x[0-9a-fA-F]{2}', square))
if hashlib.sha256(isa).hexdigest() != '5bc066ce951f21985a555e8a8a63200d1ea70fd5ad7d056b7376be18768948f1':
    raise SystemExit('unrecognized Xe-LPG compute kernel')
Path('square.inc').write_text(','.join(map(str, isa)))

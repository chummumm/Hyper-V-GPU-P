#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Use the upstream IGT 2.0 fixed-function state emitter for an offline test batch.

The enabled paths use uncompressed BGRA, R8 and RG8 buffers. Do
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
Path('igt-state.inc').write_text(out)

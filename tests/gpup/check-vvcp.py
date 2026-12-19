#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare the VVCP subset against an unpacked Intel media-driver 26.3.5."""
import hashlib
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2] / 'native/gpup'
# Sizes, bit ranges, member order, array lengths and DW0 constructor values.
LAYOUT = 'f342a79c762824b863eeda02bd710e8cd689f4495ebafd4316d4e5d703b7c99d'


def read(path):
    text = path.read_text()
    source = path.with_suffix('.cpp').read_text()
    opcodes = dict(re.findall(
        r'Cmd::(VVCP_\w+?)_CMD::\w+\(\)\s*\{\s*DW0.Value\s*=\s*(0x73[0-9a-fA-F]+)', source))
    data = {}
    for name, body, size in re.findall(
            r'\bstruct\s+((?:VVCP_|VD_|MEMORYADDRESSATTRIBUTES|SPLITBASEADDRESS)\w+)'
            r'\s*\{(.*?)static const size_t dwSize\s*=\s*(\d+)', text, re.S):
        name = name.removesuffix('_CMD')
        fields = []
        for part, dw in re.findall(r'\bunion\s*\{(.*?)\}\s*DW(\d+);', body, re.S):
            for key, lo, hi in re.findall(
                    r'uint(?:16|32)_t\s+(\w+)\s*:\s*__CODEGEN_BITFIELD\(\s*(\d+),\s*(\d+)\)', part):
                if not key.lower().startswith('reserved'):
                    fields.append((int(dw), key, int(lo), int(hi)))
        members = re.findall(r'\b([A-Z_0-9]+_CMD)\s+(\w+)(?:\[(\d+)\])?;', body)
        data[name] = (int(size), fields, members, opcodes.get(name))
    return data


def masks(data, name):
    """Generate allowed bits from upstream fields, including nested arrays."""
    size, fields, members, _ = data[name]
    full = 0xffffffff
    # Split addresses are 64-bit unions in Intel's source. Other field
    # definitions use 16/32-bit unions with DWORD indices.
    if name.startswith('SPLITBASEADDRESS'):
        return [0xfffff000 if '4KBYTE' in name else 0xffffffc0, 0x01ffffff]
    # The half-word entries have a dwSize of zero in Intel's definition.
    result = [0] * max(1, size)
    for word, _, lo, hi in fields:
        result[word] |= ((1 << (hi-lo+1)) - 1) << lo
    # Raw scalar words and LMCS coefficients have no C++ bitfields.
    if name == 'VVCP_BSD_OBJECT':
        result[1:3] = [full] * 2
    elif name == 'VVCP_PIPE_MODE_SELECT':
        result[2] = full
    elif name == 'VVCP_SLICE_STATE':
        result[2] = full
        result[10:42] = [full] * 32
    children = []
    for kind, _, count in members:
        item = masks(data, kind.removesuffix('_CMD'))
        n = int(count or 1)
        if kind == 'VVCP_PIC_ALF_PARAMETER_ENTRY_CMD':
            item = [item[0] | (item[0] << 16)]
            n //= 2
        children.extend(item * n)
    if children:
        if len(children) > size or any(result[-len(children):]):
            raise ValueError(f'{name} unexpected nested layout')
        result[-len(children):] = children
    return result


def emit_checker(path, data, used):
    """Only the offline test includes this header, never the driver."""
    with path.open('w') as out:
        print('static unsigned vvcp_validate(const uint32_t *p, unsigned left) {', file=out)
        print('   assert(left);', file=out)
        print('   switch (*p) {', file=out)
        for name, opcode in sorted(used.items()):
            bits = masks(data, name)
            print(f'   case {opcode}: {{', file=out)
            print('      static const uint32_t mask[] = {', file=out)
            for start in range(0, len(bits), 6):
                row = ', '.join(f'0x{value:08x}u' for value in bits[start:start+6])
                print('         ' + row + ',', file=out)
            print('      };', file=out)
            print(f'      assert(left >= {len(bits)});', file=out)
            print(f'      for (unsigned i=0;i<{len(bits)};i++)', file=out)
            print('         if (p[i] & ~mask[i]) {', file=out)
            print(f'            fprintf(stderr, "{name} DW%u reserved bits %08x\\n",i,p[i] & ~mask[i]);', file=out)
            print('            abort();', file=out)
            print('         }', file=out)
            print(f'      return {len(bits)};', file=out)
            print('   }', file=out)
        print('   default: abort();', file=out)
        print('   }', file=out)
        print('}', file=out)


def check(src, output=None):
    headers = sorted((src / 'media_softlet/agnostic').glob('**/mhw_vdbox_vvcp_hwcmd_xe*.h'))
    if len(headers) != 3:
        raise ValueError('expected Intel Xe2, Xe3 and Xe3P VVCP headers')
    used = {}
    for path in [ROOT / 'vvc.h', ROOT / 'vvc_slice.h']:
        for value, name in re.findall(r'dw\[0\]=(0x73[0-9a-f]+);\s*// (VVCP_\w+)', path.read_text()):
            if used.setdefault(name, value) != value:
                raise ValueError(name)
    if len(used) != 12:
        raise ValueError('incomplete VVCP opcode list')
    for path in headers:
        data = read(path)
        for name, header in used.items():
            size, _, _, dw0 = data[name]
            if dw0 != header or size != (int(header, 16) & 4095) + 2:
                raise ValueError(f'{path.name} {name} expected {dw0} ({size} DWORDs), got {header}')
        signature = hashlib.sha256(json.dumps(data, sort_keys=True).encode()).hexdigest()
        fields = sum(len(d[1]) for d in data.values())
        print(f'{path.name} {len(used)} commands, {len(data)} layouts, {fields} fields, {signature}')
        if signature != LAYOUT:
            raise ValueError(f'{path.name} VVCP layout changed')
    if output:
        emit_checker(output, data, used)


if __name__ == '__main__':
    check(Path(sys.argv[1]), Path(sys.argv[2]) if len(sys.argv) > 2 else None)

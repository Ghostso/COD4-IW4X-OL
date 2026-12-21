#!/usr/bin/env python3
"""Generate src/ol_gsc_opmap.inc -- the static GSC VM opcode map.

The CODOL 3.19 image contains a script VM at 0xA41F70:

    0xA41F70  interpreter entry (ecx = thread object)
    0xA41FF0  dispatch loop head
    0xA4200E  jmp dword ptr [ecx*4 + 0xA435F4]   (ecx = opcode - 2)
    0xA435F4  opcode table, 240 entries, opcodes 0x02..0xF1

Each bytecode instruction is one 32-bit word whose low byte is the opcode,
followed by 0..N 32-bit operand words.  The operand count of every opcode is
derived here by walking the handler body (jcc/jmp successors inside the
0xA40000..0xA43700 handler range) and summing `add esi,4` / `lea esi,[esi+N]`
advancements before the handler returns to the dispatch loop.

The table is *generated*, never hand-edited: the C side asserts at runtime
that the live image still matches it (src/ol_gsc.c, OL_GSC_TEST).

Usage:
    python -X utf8 tools/gen_gsc_vm_map.py [image] [out.inc]
"""
import mmap
import os
import struct
import sys

BASE = 0x400000
DISPATCH = 0xA4200E
TABLE = 0xA435F4
FIRST_OP = 0x02
# Handler bodies live between the dispatch loop head (0xA41FF0, which itself
# advances ESI by 4) and the shared epilogue at 0xA43570.  Anything outside
# this range is loop/error machinery, not a handler, and must not contribute
# operand words.
HANDLER_LO = 0xA42015
HANDLER_HI = 0xA43568
HANDLER_EXTRA = {0xA435B5}          # op 0x48 sits inside the epilogue block
MAX_OPS = 0x100


def is_handler(pc):
    return (HANDLER_LO <= pc <= HANDLER_HI) or pc in HANDLER_EXTRA


def load(path):
    with open(path, 'rb') as f:
        return mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)


def opcode_table(img):
    off = TABLE - BASE
    ops = []
    for i in range(MAX_OPS):
        v = struct.unpack_from('<I', img, off + i * 4)[0]
        if not (0xA40000 <= v <= 0xA43700):
            break
        ops.append(v)
    return ops


def operand_words(img, handler):
    """Sum the ESI advance performed by a handler before it jumps back."""
    try:
        import capstone
    except ImportError:
        raise SystemExit('capstone is required (pip install capstone)')
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    seen = set()
    stack = [handler]
    total = 0
    while stack:
        pc = stack.pop()
        if pc in seen:
            continue
        if not is_handler(pc):
            continue
        seen.add(pc)
        off = pc - BASE
        n = 0
        for ins in md.disasm(img[off:off + 0x20], pc):
            n += 1
            m = ins.op_str
            if ins.mnemonic == 'add' and m.startswith('esi,'):
                try:
                    total += int(m.split(',')[1], 0)
                except ValueError:
                    return None
            elif ins.mnemonic == 'lea' and m.startswith('esi, [esi + '):
                try:
                    total += int(m.split('+ ')[1].rstrip(']'), 0)
                except ValueError:
                    return None
            elif ins.mnemonic == 'lea' and m.startswith('esi, ['):
                # Variable advance (jump/switch): operand words are not fixed.
                return None
            if ins.mnemonic == 'jmp':
                # A handler that falls into a shared tail (0xA42069) advances
                # ESI there; a direct jump to the dispatch loop (0xA41FF0)
                # advances by the opcode word only.
                if m.startswith('0x'):
                    stack.append(int(m, 16))
                break
            if ins.mnemonic.startswith('j') and ins.mnemonic != 'jmp':
                if m.startswith('0x'):
                    stack.append(int(m, 16))
                continue
            if ins.mnemonic.startswith('ret'):
                break
            if n > 120:
                return None
    return total // 4


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    proj = os.path.dirname(here)
    image = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        proj, 'engine_319_clean.bin')
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(
        proj, 'src', 'ol_gsc_opmap.inc')
    img = load(image)

    d = bytes(img[DISPATCH - BASE:DISPATCH - BASE + 6])
    if d[0] != 0xFF or d[1] != 0x24 or d[2] != 0x8D:
        raise SystemExit('dispatch at %08X is %s, expected ff 24 8d' %
                         (DISPATCH, d.hex()))
    if struct.unpack_from('<I', img, DISPATCH - BASE + 3)[0] != TABLE:
        raise SystemExit('dispatch table pointer != %08X' % TABLE)

    handlers = opcode_table(img)
    if len(handlers) != 240:
        raise SystemExit('opcode table has %d entries, expected 240' %
                         len(handlers))

    rows = []
    for i, h in enumerate(handlers):
        op = FIRST_OP + i
        words = operand_words(img, h)
        rows.append((op, h, words))
        if words is None:
            print('op 0x%02x handler %08X: variable operand width' % (op, h))

    # FNV-1a over the live table and over the first 8 bytes of every handler:
    # the C side re-reads both from the loaded image and must match, which is
    # what makes this file a *checked* map rather than a copy.
    def fnv(data, h=0x811C9DC5):
        for b in data:
            h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
        return h

    table_hash = fnv(bytes(img[TABLE - BASE:TABLE - BASE + len(rows) * 4]))
    handler_hash = 0x811C9DC5
    for _, h, _ in rows:
        handler_hash = fnv(bytes(img[h - BASE:h - BASE + 8]), handler_hash)

    lines = [
        '/* GENERATED by tools/gen_gsc_vm_map.py -- do not edit.',
        ' * GSC VM opcode map: dispatch 0x%08X, table 0x%08X, opcodes 0x%02X..0x%02X.' %
        (DISPATCH, TABLE, FIRST_OP, FIRST_OP + len(rows) - 1),
        ' * words[i] = 32-bit operand words after the opcode word (0xFF = variable).',
        ' * hoff[i]  = handler VA - 0xA40000 (the whole interpreter lives there).',
        ' * Split into two arrays so the merged tail grows by < 1 KB. */',
        '#define OL_GSC_OP_FIRST 0x%02X' % FIRST_OP,
        '#define OL_GSC_OP_COUNT %d' % len(rows),
        '#define OL_GSC_TABLE_VA 0x%08Xu' % TABLE,
        '#define OL_GSC_DISPATCH_VA 0x%08Xu' % DISPATCH,
        '#define OL_GSC_HANDLER_BASE 0x%08Xu' % 0xA40000,
        '#define OL_GSC_TABLE_HASH 0x%08Xu' % table_hash,
        '#define OL_GSC_HANDLER_HASH 0x%08Xu' % handler_hash,
        'static const unsigned char ol_gsc_words[OL_GSC_OP_COUNT] = {',
    ]
    for i in range(0, len(rows), 16):
        chunk = rows[i:i + 16]
        lines.append('    ' + ' '.join(
            ('0xFF,' if w is None else '%d,' % w) for _, _, w in chunk))
    lines.append('};')
    lines.append('static const unsigned short ol_gsc_hoff[OL_GSC_OP_COUNT] = {')
    for i in range(0, len(rows), 8):
        chunk = rows[i:i + 8]
        lines.append('    ' + ' '.join('0x%04X,' % (h - 0xA40000) for _, h, _ in chunk))
    lines.append('};')
    lines.append('')

    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines))

    handled = sum(1 for _, h, _ in rows if h != 0xA41FF0)
    print('gsc map: %d opcodes, %d handled, %d no-op, %d variable-width' % (
        len(rows), handled, len(rows) - handled,
        sum(1 for _, _, w in rows if w is None)))
    print('written: %s' % out)


if __name__ == '__main__':
    main()

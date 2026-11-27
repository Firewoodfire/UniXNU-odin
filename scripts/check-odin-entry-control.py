#!/usr/bin/env python3
"""Check the *linked* 21H461 mark0..4 control. No device or external tools needed."""
import argparse
import hashlib
import json
import struct
from pathlib import Path


def require(ok, why):
    if not ok:
        raise ValueError(why)


def signed(value, bits):
    return value - (1 << bits) if value & (1 << (bits - 1)) else value


def check(data):
    magic, cpu, _, _, ncmds, cmdbytes, _, _ = struct.unpack_from('<8I', data)
    require((magic, cpu) == (0xfeedfacf, 0x100000c), 'not an arm64 Mach-O')
    pos, end = 32, 32 + cmdbytes
    require(end <= len(data), 'truncated load commands')
    segments, thread_pcs, symtab = [], [], None
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', data, pos)
        require(8 <= size <= end - pos, 'invalid load command')
        if cmd == 0x19:  # LC_SEGMENT_64: only file-backed bytes, not zero-fill
            require(size >= 72, 'short LC_SEGMENT_64')
            va, _, off, length = struct.unpack_from('<4Q', data, pos + 24)
            require(off + length <= len(data), 'truncated segment')
            segments.append((va, off, length))
        elif cmd == 2:
            require(size >= 24, 'short LC_SYMTAB')
            symtab = struct.unpack_from('<4I', data, pos + 8)
        elif cmd == 5:  # LC_UNIXTHREAD, ARM_THREAD_STATE64: x0..x28, fp, lr, sp, pc
            require(size >= 288 and struct.unpack_from('<II', data, pos + 8) == (6, 68),
                    'unexpected initial thread state')
            thread_pcs.append(struct.unpack_from('<Q', data, pos + 16 + 32 * 8)[0])
        pos += size
    require(pos == end and symtab is not None, 'missing symbol table or invalid header')
    off, count, strbase, strsize = symtab
    require(off + 16 * count <= len(data) and strbase + strsize <= len(data), 'truncated symbols')
    names = {}
    for i in range(count):
        idx, typ, _, _, value = struct.unpack_from('<IBBHQ', data, off + 16 * i)
        if typ & 0xe0 or (typ & 0xe) != 0xe:
            continue
        require(idx < strsize, 'invalid symbol string offset')
        start = strbase + idx
        stop = data.find(b'\0', start, strbase + strsize)
        require(stop >= start, 'unterminated symbol name')
        names[data[start:stop]] = value

    def word(va):
        for base, fileoff, length in segments:
            if 0 <= va - base <= length - 4:
                return struct.unpack_from('<I', data, fileoff + va - base)[0]
        raise ValueError(f'no file bytes at {va:#x}')

    marks = [names[f'_odin_entry_mark{i}'.encode()] for i in range(5)]
    extras = sorted(n.decode() for n in names if n.startswith((b'_odin_diag_', b'_odin_hex_', b'_odin_early_exception', b'_odin_c_', b'_odin_entry_mark')) and n not in {f'_odin_entry_mark{i}'.encode() for i in range(5)})
    require(not extras, 'not the isolated control; found ' + ', '.join(extras))
    require(all(a < b for a, b in zip(marks, marks[1:])), 'misordered entry markers')
    entry = names[b'__start']
    require(thread_pcs == [entry], 'initial thread PC differs from __start')
    branch = word(entry)
    require(branch >> 26 == 5 and entry + 4 * signed(branch & 0x3ffffff, 26) == names[b'_start_first_cpu'] == marks[0], 'entry does not branch to mark0')

    # Look at instructions, not the string "start.s" in the symbol table: a
    # badly rebased diagnostic placed a renderer between this ADRP and ADD.
    top = names[b'_excepstack_top']
    pairs = []
    for pc in range(marks[1], marks[2] - 4, 4):
        a, b = word(pc), word(pc + 4)
        if a & 0x9f00001f != 0x90000000 or b & 0xffc003ff != 0x91000000:
            continue
        delta = signed(((a >> 29) & 3) | (((a >> 5) & 0x7ffff) << 2), 21)
        address = (pc & ~0xfff) + (delta << 12) + ((b >> 10) & 0xfff)
        if address == top:
            pairs.append(pc)
    require(len(pairs) == 1, 'missing intact excepstack_top ADRP x0 / ADD x0,x0 pair between mark1 and mark2')

    low = names[b'_LowExceptionVectorBase']
    require(all(word(low + i * 0x80) == 0x14000000 for i in range(16)), 'early vectors are not the native in-page branches')
    switches = [pc for pc in range(marks[4], marks[4] + 0x180, 4)
                if word(pc) == 0xd5181000 and word(pc + 4) == 0xd5033fdf]
    require(len(switches) == 1, 'mark4 not followed by a unique MSR SCTLR_EL1,x0 / ISB')
    return dict(kernel_sha256=hashlib.sha256(data).hexdigest(), entry=hex(entry),
                marks=[hex(v) for v in marks], excepstack_adrp_add=hex(pairs[0]),
                native_vector_slots=16, sctlr_write=hex(switches[0]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('kernel', type=Path, help='kernel.macho (including a copy extracted from FAT)')
    ns = parser.parse_args()
    try:
        report = check(ns.kernel.read_bytes())
    except (KeyError, ValueError, OSError, struct.error) as e:
        parser.exit(1, f'entry-control: FAIL: {e}\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()

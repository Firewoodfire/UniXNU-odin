#!/usr/bin/env python3
"""Check the linked 21H461 mark0..6 image: pre-MMU checkpoints, the frame buffer
identity mapping, and the post-MMU checkpoints. No device or external tools."""
import argparse
import hashlib
import json
import struct
from pathlib import Path

MARKS = 7
ALLOWED = {f'_odin_entry_mark{i}'.encode() for i in range(MARKS)} | {b'_odin_c_entry'}


def require(ok, why):
    if not ok:
        raise ValueError(why)


def signed(value, bits):
    return value - (1 << bits) if value & (1 << (bits - 1)) else value


def load(data):
    magic, cpu, _, _, ncmds, cmdbytes, _, _ = struct.unpack_from('<8I', data)
    require((magic, cpu) == (0xfeedfacf, 0x100000c), 'not an arm64 Mach-O')
    pos, end = 32, 32 + cmdbytes
    require(end <= len(data), 'truncated load commands')
    segments, thread_pcs, symtab = [], [], None
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', data, pos)
        require(8 <= size <= end - pos, 'invalid load command')
        if cmd == 0x19:
            require(size >= 72, 'short LC_SEGMENT_64')
            va, _, off, length = struct.unpack_from('<4Q', data, pos + 24)
            require(off + length <= len(data), 'truncated segment')
            segments.append((va, off, length))
        elif cmd == 2:
            require(size >= 24, 'short LC_SYMTAB')
            symtab = struct.unpack_from('<4I', data, pos + 8)
        elif cmd == 5:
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

    return names, word, thread_pcs


def check(data):
    names, word, thread_pcs = load(data)
    marks = [names[f'_odin_entry_mark{i}'.encode()] for i in range(MARKS)]
    entry_point = names[b'odin_c_entry'] if b'odin_c_entry' in names else names[b'_odin_c_entry']
    extras = sorted(n.decode() for n in names if n.startswith(b'_odin_c_entry_forbidden'))
    require(not extras, 'unexpected helper ' + ', '.join(extras))
    others = sorted(n.decode() for n in names
                    if n.startswith((b'_odin_diag_', b'_odin_hex_', b'_odin_early_exception', b'_odin_c_'))
                    and n not in ALLOWED)
    others = [n for n in others if n != '_odin_c_entry']
    require(not others, 'diagnostic helpers still linked: ' + ', '.join(others))
    require(all(a < b for a, b in zip(marks, marks[1:])), 'misordered entry markers')
    require(names[b'__start'] == thread_pcs[0], 'initial thread PC differs from __start')
    branch = word(names[b'__start'])
    require(branch >> 26 == 5 and names[b'__start'] + 4 * signed(branch & 0x3ffffff, 26) == marks[0],
            'entry does not branch to mark0')

    top = names[b'_excepstack_top']
    pairs, fb_map = [], []
    for pc in range(marks[1], marks[2] - 4, 4):
        a, b = word(pc), word(pc + 4)
        if a & 0x9f00001f != 0x90000000 or b & 0xffc003ff != 0x91000000:
            continue
        delta = signed(((a >> 29) & 3) | (((a >> 5) & 0x7ffff) << 2), 21)
        if (pc & ~0xfff) + (delta << 12) + ((b >> 10) & 0xfff) == top:
            pairs.append(pc)
    require(len(pairs) == 1, 'missing intact excepstack_top ADRP x0 / ADD x0,x0 pair')

    # The frame buffer map must exist before the MMU comes on: one movz of
    # 0xEA600000 followed by the L1 slot test and the block loop.
    for pc in range(marks[3], marks[4] - 4, 4):
        if word(pc) == 0xd2a1d4c9:          # movz x9, #0xEA60, lsl #16
            window = [word(pc + 4 * i) for i in range(1, 30)]
            require(any(w & 0xff00001f == 0xb5000000 for w in window[:6]),
                    'frame buffer map lacks its occupied-slot branch')
            require(any(w & 0xfffffc00 == 0xf8008400 for w in window),
                    'frame buffer map lacks the 64-bit block store')
            require(any(w & 0xffc00000 == 0xb1000000 or w & 0xff800000 == 0xb1000000
                        for w in window), 'frame buffer map lacks its countdown')
            fb_map.append(pc)
    require(len(fb_map) == 1, 'frame buffer identity map is not present exactly once before the MMU')

    switches = [pc for pc in range(marks[4], marks[4] + 0x180, 4)
                if word(pc) == 0xd5181000 and word(pc + 4) == 0xd5033fdf]
    require(len(switches) == 1, 'mark4 not followed by a unique MSR SCTLR_EL1,x0 / ISB')
    require(switches[0] < marks[5], 'mark5 does not follow the MMU enable')
    require(marks[5] - switches[0] <= 0x3c, 'mark5 is not the first checkpoint after the MMU enable')

    low = names[b'_LowExceptionVectorBase']
    require(all(word(low + i * 0x80) == 0x14000000 for i in range(16)),
            'early vectors are not the native in-page branches')

    arm_init = names[b'_arm_init']
    sites = []
    for pc in range(arm_init, arm_init + 0x100, 4):
        w = word(pc)
        if w >> 26 == 0x25:                 # BL
            if pc + 4 * signed(w & 0x3ffffff, 26) == names[b'_odin_c_entry']:
                sites.append(pc)
    require(len(sites) == 1, 'arm_init does not call odin_c_entry exactly once')

    return dict(kernel_sha256=hashlib.sha256(data).hexdigest(),
                entry=hex(names[b'__start']), marks=[hex(v) for v in marks],
                c_entry=hex(names[b'_odin_c_entry']), arm_init_call=hex(sites[0]),
                fb_identity_map=hex(fb_map[0]), sctlr_write=hex(switches[0]),
                excepstack_adrp_add=hex(pairs[0]), native_vector_slots=16)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('kernel', type=Path, help='kernel.macho (including one extracted from FAT)')
    ns = parser.parse_args()
    try:
        report = check(ns.kernel.read_bytes())
    except (KeyError, ValueError, OSError, struct.error) as e:
        parser.exit(1, f'entry-post-mmu: FAIL: {e}\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
"""Check the linked 21H461 odin C-entry experiment against its photographed six-square control.

This is a bounded comparison of executable bytes, not source inspection, a device
operation, or a claim that C ran. No candidate digest can grant a pass.
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
_spec = importlib.util.spec_from_file_location('odin_cold_bytes', Path(__file__).resolve().parent.parent / 'cold-isb' / 'check.py')
six = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(six)
need, sha, sx, field, Stencil = six.need, six.sha, six.sx, six.field, six.Stencil
SIX = '2ba571231b42fba3d606c4a7fa8914cad62e30fce2111a7bc446d1cb43e7b493'
FIVE, REJECTED = six.FIVE, six.BAD
FIRST = six.BASE + 640 * 4
LAST = six.BASE + 63 * six.STRIDE + 704 * 4 - 1
YELLOW = 0xffffff00
PROBE_BYTES = 0xc0
SPLIT = 'c3a2497b94b0d688795d3e605f785c3afa49d141fd6e1440989a0546f8c7019f'  # regression fixture only
MARKS = tuple(f'_odin_entry_mark{i}' for i in range(6))
DIAG_PREFIX = ('_odin_entry_mark', '_odin_hex_', '_odin_diag_', '_odin_c_', '_odin_cold_', '_odin_arm_init_', '_odin_early_exception')


class Mach(six.Mach):
    def __init__(self, data):
        super().__init__(data)
        self._offsets = {}
        self.reverse = {}
        for name, va in self.names.items():
            if self.sectids[name] is not None:
                self.reverse.setdefault(va, name)
        # These have an architectural meaning even if the linker emitted aliases.
        for name in ('__mh_execute_header', '_arm_init', '_bootstrap_pagetables', '_sysreg_restore', '_intstack_top', '_excepstack_top'):
            self.reverse[self.addr(name)] = name
        self._fun_cache = {}

    def word(self, pc):
        off = self._offsets.get(pc)
        if off is None:
            off = self._offsets[pc] = self.offset(pc)
        return struct.unpack_from('<I', self.data, off)[0]

    def function(self, name):
        """Use the real ld64 N_FUN record as a second anchor, not an asm alias."""
        if name not in self._fun_cache:
            off, count, so, ss = self.tab
            match = name.encode() + b'\0'
            found = []
            for p in range(off, off + 16 * count, 16):
                ix, typ, sec, desc, addr = struct.unpack_from('<IBBHQ', self.data, p)
                if typ == 0x24 and ix + len(match) <= ss and self.data[so+ix:so+ix+len(match)] == match:
                    # ld64 emits BNSYM, FUN(name,start), FUN('',size), ENSYM.
                    # Its ENSYM carries the atom's own start (not start+size).
                    need(off+16 <= p and p+48 <= off+16*count, 'truncated function record ' + name)
                    def aux(q):
                        i,t,k,d,v = struct.unpack_from('<IBBHQ', self.data, q)
                        need(i < ss and self.data[so+i] == 0 and d == 0, 'malformed C atom auxiliary record')
                        return t,k,v
                    sid = self.sectids[name] + 1
                    need(aux(p-16) == (0x2e,sid,addr) and aux(p+32) == (0x4e,sid,addr), 'C atom bounds disagree: ' + name)
                    t,k,size = aux(p+16); need((t,k) == (0x24,0) and size > 0 and size % 4 == 0, 'invalid C atom length')
                    found.append((sec, desc, addr, size))
            need(len(found) == 1 and found[0][2] == self.addr(name, True), 'missing or inconsistent N_FUN: ' + name)
            self._fun_cache[name] = found[0]
        return self._fun_cache[name]


def reference(path):
    need(path, 'need frozen cyan FAT kernel (--control or ODIN_SIX_KERNEL)')
    data = Path(path).read_bytes() if isinstance(path, (str, os.PathLike)) else path
    need(sha(data) == SIX, 'not the photographed six-square kernel')
    return Mach(data)


def branch_form(w, literals=False):
    if w & 0x7c000000 == 0x14000000: return 26, 0              # B or BL
    if w & 0xff000010 == 0x54000000: return 19, 5              # B.cond
    if w & 0x7e000000 == 0x34000000: return 19, 5              # CBZ/NZ
    if w & 0x7e000000 == 0x36000000: return 14, 5              # TBZ/NZ
    if literals and w & 0x3b000000 == 0x18000000: return 19, 5 # literal load
    return None


def target(pc, w, form):
    bits, shift = form
    return pc + 4 * sx((w >> shift) & ((1 << bits) - 1), bits)


def adr_target(pc, w):
    imm = sx(((w >> 29) & 3) | (((w >> 5) & 0x7ffff) << 2), 21)
    return (pc & ~4095) + (imm << 12) if w & 0x80000000 else pc + imm


def adr_word(template, pc, dest):
    delta = dest - pc
    if template & 0x80000000:
        need(dest % 4096 == 0, 'non-page ADRP destination')
        delta = (dest - (pc & ~4095)) // 4096
    need(-(1 << 20) <= delta < (1 << 20), 'native ADR/ADRP out of range')
    return (template & 0x9f00001f) | ((delta & 3) << 29) | (((delta >> 2) & 0x7ffff) << 5)


class Native:
    """Translate *reference* destinations. An altered candidate opcode is never a template."""
    def __init__(self, m, r, spans):
        self.m, self.r, self.spans = m, r, spans

    def relocate(self, addr):
        for lo, hi, dest in self.spans:
            if lo <= addr < hi:
                return dest + addr - lo
        name = self.r.reverse.get(addr)
        if name:
            need(self.m.sectids.get(name) is not None, 'lost native target ' + name)
            sa = self.r.sects[self.r.sectids[name]]; sb = self.m.sects[self.m.sectids[name]]
            need(sa[:2] == sb[:2] and sa[5:] == sb[5:], 'native target moved to another section: ' + name)
            return self.m.addr(name)
        # Unnamed destinations do NOT give a free pass to changed immediates.
        return addr

    def compare(self, a, b, size):
        r, m = self.r, self.m
        need(size > 0 and size % 4 == 0, 'invalid comparison range')
        r.offset(a, size); m.offset(b, size)
        p, q = a, b
        while p < a + size:
            w, v = r.word(p), m.word(q)
            want, step = w, 4
            form = branch_form(w, literals=True)
            if form:
                bits, shift = form
                mask = ((1 << bits) - 1) << shift
                want = field(w & ~mask, q, self.relocate(target(p, w, form)), bits, shift)
            elif w & 0x9f000000 == 0x10000000:
                want = adr_word(w, q, self.relocate(adr_target(p, w)))
            elif w & 0x9f000000 == 0x90000000:
                page = adr_target(p, w)
                n = r.word(p + 4) if p + 8 <= a + size else 0
                scale = None
                if (n >> 5) & 31 == w & 31:
                    if n & 0xffc00000 == 0x91000000: scale = 0   # ADD Xt,Xbase,#lo12
                    elif n & 0x3b000000 == 0x39000000:
                        scale = 4 if n & (1 << 26) and n & (1 << 23) else n >> 30
                off = (n >> 10) & 4095
                if scale is not None and (off << scale) < 4096:
                    dest = self.relocate(page + (off << scale)); page = dest & ~4095
                    need(dest % (1 << scale) == 0, 'unaligned relocated operand')
                    next_word = (n & ~(4095 << 10)) | (((dest & 4095) >> scale) << 10)
                    need(m.word(q+4) == next_word, f'native page-offset operand at {q+4:#x}')
                    step = 8
                else:
                    page = self.relocate(page) & ~4095
                want = adr_word(w, q, page)
            need(v == want, f'native mismatch candidate {q:#x}/control {p:#x}: expected {want:08x}, got {v:08x}')
            p += step; q += step


def setup_address(m, pc, reg):
    w, add = m.word(pc), m.word(pc + 4)
    need(w & 0x9f00001f == 0x90000000 | reg and add & 0xffc003ff == 0x91000000 | reg << 5 | reg,
         f'wrong ADRP/ADD x{reg} materialization at {pc:#x}')
    return adr_target(pc, w) + ((add >> 10) & 4095)


def yellow_code(m, probe, mark, park):
    """No store, call, indirect branch, stack access or write to x0/LR can hide in this span."""
    s = Stencil(m, probe)
    fail = lambda: s.branch(0x54000001, park)
    movz = lambda rd, imm: 0xd2800000 | imm << 5 | rd
    movk16 = lambda rd, imm: 0xf2a00000 | imm << 5 | rd
    s.emit(0xd5381009); s.branch(0x36000009, park, 14)                         # M == 1
    s.emit(0xd538a209, six.ubfx(9, 9, 8, 8), six.cmpi(9, 0x44)); fail()      # MAIR[1]
    s.emit(movz(9, FIRST & 65535), movk16(9, FIRST >> 16),
           movz(10, LAST & 65535), movk16(10, LAST >> 16), 0x9274cd4e)
    at = s.pc
    s.emit(0xd5087829, 0xd5033fdf, 0xd538740b); s.branch(0x3700000b, park, 14)
    s.emit(six.ubfx(12,11,12,40), six.lsr(13,9,12), six.cmpreg(12,13)); fail()
    s.emit(six.lsr(12,11,56), six.cmpi(12,0x44)); fail()
    s.emit(six.ubfx(12,11,7,2), six.cmpi(12,2)); fail()
    s.emit(six.cmpreg(9,10)); s.branch(0x54000000, mark)
    s.emit(0x9274cd29, 0x91400529, six.cmpreg(9,14), 0x9a890149); s.branch(0x14000000, at, 26, 0)
    need(s.pc == mark, 'unexpected instructions between C guard and renderer')
    s.emit(movz(13, FIRST & 65535), movk16(13, FIRST >> 16), movz(10, six.STRIDE), movz(11, 64),
           0x5280000c | (YELLOW & 65535) << 5, 0x72a0000c | (YELLOW >> 16) << 5)
    row = s.pc
    s.emit(0xaa0d03ee, movz(15,32)); store = s.pc
    s.emit(0x288131cc, 0xf10005ef); s.branch(0x54000001, store)
    s.emit(0x8b0a01ad, 0xf100056b); s.branch(0x54000001, row); s.emit(0xd5033f9f)
    need(s.pc == park, 'extra instruction before C park'); s.branch(0x14000000, park, 26, 0)
    return at, store


def locate_checkpoint(m, first, end):
    """Search only the real N_FUN atom. A correct renderer elsewhere is not C entry."""
    need(end-first >= PROBE_BYTES, 'checkpoint outside real C function: atom shorter than 0xc0')
    off = m.offset(first,end-first); hi = off+end-first; search = off
    hits = []; why = 'no in-function SCTLR guard'
    anchor = struct.pack('<I',0xd5381009)
    while True:
        ix = m.data.find(anchor,search,hi)
        if ix < 0: break
        search = ix+1; pc = first+ix-off
        if pc%4 or pc+PROBE_BYTES > end: continue
        mark, park = pc+0x80, pc+0xbc
        try: at,store = yellow_code(m,pc,mark,park)
        except ValueError as exc:
            why = str(exc); continue
        need((at,store) == (pc+0x2c,pc+0xa0), 'unexpected C instruction offsets')
        hits.append((pc,mark,park,at,store))
    need(len(hits) == 1, f'expected one complete 0xc0 checkpoint inside real C atom, found {len(hits)} ({why})')
    return hits[0]


def unique_executable_copy(m, probe):
    # These 48 instructions contain only internal relative transfers and no
    # location-dependent relocations. An exact second executable copy is not
    # the single checkpoint under test, even if it has no public symbol.
    off = m.offset(probe,PROBE_BYTES); block = m.data[off:off+PROBE_BYTES]
    count = 0
    for _,_,va,size,start,zero,prot in m.sects:
        if zero or not prot&4: continue
        search = start; end = start+size
        while True:
            ix = m.data.find(block,search,end)
            if ix < 0: break
            search = ix+1; pc = va+ix-start
            if pc%4: continue
            need(pc == probe, f'duplicate executable C checkpoint at {pc:#x}')
            count += 1
    need(count == 1, 'non-unique executable checkpoint mapping')


def inherited_data(m, r):
    for name in ('_excepstack_top','_intstack_top','_bootstrap_pagetables','_sysreg_restore'):
        a, b = r.addr(name), m.addr(name)
        rs, ms = r.sects[r.sectids[name]], m.sects[m.sectids[name]]
        need(rs[:2] == ms[:2] and rs[5:] == ms[5:] and a-rs[2] == b-ms[2], 'wrong native data anchor ' + name)
        if name == '_sysreg_restore':
            need(not ms[5] and b+8 <= ms[2]+ms[3], 'TCR defaults out of bounds')
            ro, mo = rs[4]+a-rs[2], ms[4]+b-ms[2]
            need(r.data[ro:ro+8] == m.data[mo:mo+8], 'TCR default changed')
        if name == '_bootstrap_pagetables':
            need(b%4096 == 0 and b+16*4096 <= ms[2]+ms[3], 'bootstrap pool extent')
    need(m.addr('__mh_execute_header') - r.addr('__mh_execute_header') == 0, 'unexpected Mach header base')


def reject_foreign_edges(m, first, end, bootlo, boothi, cyan, cont, lr):
    """Reject outside direct transfers and ADR / adjacent ADRP+ADD references.

    In particular, a new PC-relative address of the yellow store followed by an
    indirect branch cannot evade the direct-branch scan. An ADRP page alone is
    not an address of this function. This is *not* arbitrary indirect-CFI.
    """
    view = memoryview(m.data)
    protected_pages = set(range(first & ~4095, end, 4096)) | set(range(cyan & ~4095, cont+1, 4096))
    for _, _, va, size, off, zero, prot in m.sects:
        if zero or not prot & 4 or not size: continue
        need(va % 4 == size % 4 == 0, 'unaligned executable section')
        pc = va - 4
        for (w,) in struct.iter_unpack('<I', view[off:off+size]):
            pc += 4
            form = branch_form(w)
            if form:
                dest = target(pc, w, form)
            elif w & 0x9f000000 == 0x10000000:
                dest = adr_target(pc, w)
            elif w & 0x9f000000 == 0x90000000:
                page = adr_target(pc, w)
                if page not in protected_pages or pc+8 > va+size: continue
                add = struct.unpack_from('<I', view, off+pc-va+4)[0]
                if add & 0xffc00000 != 0x91000000 or (add >> 5) & 31 != w & 31: continue
                dest = page + ((add >> 10) & 4095)
                if pc == lr and dest == first: continue  # exact x30 pair independently checked
            else:
                continue
            if first <= dest < end:
                need(first <= pc < end, f'outside reference into C checkpoint at {pc:#x} -> {dest:#x}')
            elif cyan <= dest <= cont:
                need(bootlo <= pc < boothi, f'outside reference into boot checkpoint at {pc:#x} -> {dest:#x}')


def qualify(m, r):
    ci, ce = m.addr('_arm_init',True), m.addr('_io_map_init',True)
    ri, re = r.addr('_arm_init',True), r.addr('_io_map_init',True)
    need(ri < re and ci < ce and m.sectids['_arm_init'] == m.sectids['_io_map_init'], 'invalid adjacent C boundaries')
    for name in ('_arm_init','_io_map_init'):
        need(m.function(name)[:2] == r.function(name)[:2], 'ordinary C function identity changed')
    need(r.function('_arm_init')[3] == re-ri and m.function('_arm_init')[3] == ce-ci and
         m.function('_io_map_init')[3] == r.function('_io_map_init')[3], 'ordinary C atom extent disagrees with adjacent function')
    probe, yellow, cpark, at, store = locate_checkpoint(m,ci,ce)
    prefix = probe-ci
    need(re-ri == 0xad0 and 0x20 <= prefix <= 0x3c and ce-ci == re-ri+PROBE_BYTES, 'real C prologue/body extent changed')
    # The R2 block has numeric assembly labels only. Reject added diagnostic
    # globals, but never use their presence/absence as the proof of placement.
    need({n for n in m.names if n.startswith(DIAG_PREFIX)} == {n for n in r.names if n.startswith(DIAG_PREFIX)}, 'unexpected/missing diagnostic symbol')
    marks = [m.addr(n,True) for n in MARKS]
    r0, m0 = (v.addr('_resume_idle_cpu',True) for v in (r,m)); rp, mp = (v.addr('_odin_cold_park',True) for v in (r,m))
    rend, mend = (v.addr('arm_init_tramp',True)+20 for v in (r,m))
    need(mp-m0 == rp-r0+4 and mend-mp == rend-rp, 'wrong cyan success/park split')
    native = Native(m,r,[(r0,rp,m0),(rp,rend,mp),(ri,ri+prefix,ci),(ri+prefix,re,cpark+4)])
    for n in ('_start_cpu','start_cpu','_start_first_cpu','common_start','arm_init_tramp','_odin_cold_post','_odin_cold_map',*MARKS):
        need(m.addr(n,True) == native.relocate(r.addr(n,True)), 'drifted early symbol ' + n)
    for i,pc in enumerate(marks): Stencil(m,pc).emit(*six.marker(i))
    need(marks[0] == m.addr('_start_first_cpu',True) and m.pcs == [m.addr('__start',True)], 'wrong initial CPU path')
    Stencil(m,m.pcs[0]).branch(0x14000000,marks[0],26,0)
    need(marks[5]+76 == mp-4, 'cyan not immediately before success branch')
    Stencil(m,mp-4).branch(0x14000000,mp+4,26,0)  # ONLY successful draw skips old self-loop
    Stencil(m,mp).emit(0x14000000)
    lr = marks[1]+0xb0
    need(setup_address(m, lr, 30) == ci, 'normalized x30 must designate the start of the real C function')
    need(setup_address(m,lr-48,0) == m.addr('_excepstack_top') and setup_address(m,lr-24,0) == m.addr('_intstack_top'), 'wrong native CPU stacks')
    Stencil(m,lr+8).emit(0x8b1603de,0xcb1703de)
    ret = m.addr('arm_init_tramp',True)-24
    Stencil(m,ret-8).emit(0x8b160280,0xcb170000,0xd65f03c0)  # x20 + x22 - x23, RET x30
    inherited_data(m,r)
    native.compare(r0,m0,rp-r0); native.compare(rp,mp,rend-rp)
    rb, mb = (v.addr('_LowResetVectorBase',True) for v in (r,m))
    need(mb%4096 == 0 and all(m.addr(n,True)-mb == r.addr(n,True)-rb for n in ('__start','_LowResetVectorEnd','_LowExceptionVectorBase','_resume_idle_cpu','_ExceptionVectorsBase')), 'reset/vector geometry')
    for name, length in (('_LowResetVectorBase',r.addr('_LowResetVectorEnd')-rb),('_LowExceptionVectorBase',0x1000),('_ExceptionVectorsBase',0x800)):
        native.compare(r.addr(name,True),m.addr(name,True),length)
    rh, mh = (v.addr('_set_mmu_ttb',True) for v in (r,m))
    end = next((pc+4 for pc in range(rh,rh+256,4) if r.word(pc)==0xd65f03c0),None)
    need(end is not None, 'no control TTBR0 return'); native.compare(rh,mh,end-rh)
    native.compare(ri,ci,prefix); native.compare(ri+prefix,cpark+4,re-ri-prefix)
    unique_executable_copy(m, probe)
    reject_foreign_edges(m, ci, cpark+4, m0, mend, marks[5], mp+4, lr)
    return dict(kernel_sha256=sha(m.data),control_sha256=SIX,entry=hex(m.pcs[0]),
                marks=[hex(a) for a in marks+[yellow]],argb=[hex(x) for x in (*six.COLORS,YELLOW)],
                cyan_success=hex(mp-4),old_park=hex(mp),native_continue=hex(mp+4),lr_setup=hex(lr),
                cold_ret=hex(ret),arm_init=hex(ci),c_probe=hex(probe),at_s1e1w=hex(at),yellow_store=hex(store),
                checked_range=[hex(FIRST),hex(LAST)],pages=(LAST>>12)-(FIRST>>12)+1,yellow_park=hex(cpark),
                scope='offline linked code and direct-edge comparison only; no hardware observation')


def check(data, control):
    ref = control if isinstance(control, Mach) else reference(control)
    need(sha(ref.data) == SIX, 'wrong six-square reference')
    need(sha(data) not in (SIX,FIVE,REJECTED), 'historical kernel is not the C-entry candidate')
    return qualify(Mach(data),ref)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('kernel',type=Path)
    parser.add_argument('--control',type=Path,default=os.environ.get('ODIN_SIX_KERNEL'))
    args = parser.parse_args()
    try: print(json.dumps(check(args.kernel.read_bytes(),reference(args.control)),indent=2))
    except (ValueError,OSError,struct.error) as exc: parser.exit(1,f'arm-init: REFUSE: {exc}\n')

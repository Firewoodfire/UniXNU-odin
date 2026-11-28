#!/usr/bin/env python3
"""Exercise the C-entry gate on a real linked image, four archived kernels and in-memory mutations."""
import argparse
import json
import os
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
import check as gate


def require(ok, msg):
    if not ok: raise ValueError(msg)


def named_record(m, name, stab=False):
    fo,n,so,ss = m.tab; needle = name.encode()+b'\0'; matches = []
    for p in range(fo,fo+16*n,16):
        ix,t,_,_,_ = struct.unpack_from('<IBBHQ',m.data,p)
        if (t == 0x24 if stab else not t&0xe0 and (t&14)==14) and m.data[so+ix:so+ix+len(needle)] == needle:
            matches.append(p)
    require(len(matches)==1,'test requires unique '+name); return matches[0]


def split_cases(r, source, cases):
    """A real failed link: the valid stencil is NOT reachable by C fallthrough.

    Remove the identifying names from the string table, then forge coherent
    debug atoms in memory as negative tests; never persist altered binaries.
    """
    require(gate.sha(source)==gate.SPLIT, 'wrong archived split kernel')
    image = gate.Mach(source)
    arm, nxt = (image.addr(n,True) for n in ('_arm_init','_io_map_init'))
    labels = ('_odin_arm_init_probe','_odin_entry_mark6','_odin_arm_init_park')
    probe, yellow, park = (image.addr(n,True) for n in labels)
    require(image.function('_arm_init')[3] == nxt-arm == 0x34 and probe < arm,
            'not the observed short C / detached atom counterexample')
    require(gate.yellow_code(image,probe,yellow,park) == (probe+0x2c,probe+0xa0), 'split fixture lost its real detached stencil')

    def reject(label, data, expected=None):
        try: gate.check(data,r)
        except (ValueError,struct.error) as exc:
            require(expected is None or expected in str(exc), 'unexpected refusal in '+label+': '+str(exc)); cases.append(label); return
        raise ValueError('FALSE PASS: '+label)

    reject('archived split',source)
    changed = bytearray(source); changed[-1] ^= 1
    reject('archived structure split',changed,'checkpoint outside real C function')
    hidden = bytearray(source); _,_,so,ss = image.tab
    for label in labels:
        word = label.encode()+b'\0'; renamed = b'_r1x_'+word[5:]
        at = so; count = 0
        while True:
            ix = hidden.find(word,at,so+ss)
            if ix < 0: break
            hidden[ix:ix+len(word)] = renamed; at=ix+len(word); count+=1
        require(count,'missing R1 string '+label)
    masked = gate.Mach(hidden)
    require(not any(n in masked.names for n in labels) and masked.function('_arm_init')[3]==0x34 and
            masked.data[:so] == source[:so] and masked.data[so+ss:] == source[so+ss:], 'label concealment changed code, bounds or nlist values')
    reject('split with hidden interior names',hidden,'checkpoint outside real C function')
    # Forge both endpoints, ordinary N_SECT symbols, BNSYM/FUN/size/ENSYM.
    # A stencil found inside this made-up range still has the wrong LR and no
    # original compiler prologue. Restoring just the LR does not solve that.
    fake = bytearray(hidden); fake_arm=probe-0x34; fake_size=r.function('_arm_init')[3]+gate.PROBE_BYTES
    for name,addr,size in (('_arm_init',fake_arm,fake_size),('_io_map_init',fake_arm+fake_size,image.function('_io_map_init')[3])):
        f=named_record(masked,name,True); s=named_record(masked,name)
        for p in (s+8,f-8,f+8,f+40): struct.pack_into('<Q',fake,p,addr)
        struct.pack_into('<Q',fake,f+24,size)
    forged=gate.Mach(fake)
    require(forged.function('_arm_init')[2:] == (fake_arm,fake_size) and
            gate.locate_checkpoint(forged,fake_arm,fake_arm+fake_size)[0] == probe, 'forged case did not exercise a coherent fake atom')
    reject('split with forged atom metadata',fake,'normalized x30')
    lr=forged.addr(gate.MARKS[1],True)+0xb0; off=forged.offset(lr,8)
    struct.pack_into('<II',fake,off,gate.adr_word(0x9000001e,lr,fake_arm&~4095),0x910003de|((fake_arm&4095)<<10))
    require(gate.setup_address(forged,lr,30)==fake_arm, 'forged LR did not address forged atom')
    try:gate.Native(forged,r,[]).compare(r.addr('_arm_init',True),fake_arm,0x34)
    except ValueError:pass
    else:raise ValueError('counterfeit prefix unexpectedly equals native prologue')
    reject('split with forged atom and LR but foreign prologue',fake)


def run(path, control, five, rejected, split):
    r = gate.reference(control)
    original = path.read_bytes()
    digest = gate.sha(original)
    positive = gate.check(original,r)
    require(positive['kernel_sha256'] == digest and positive['control_sha256'] == gate.SIX and
            positive['checked_range'] == ['0xea600a00','0xea64321f'] and positive['pages'] == 68 and
            positive['argb'][-1] == '0xffffff00', 'incomplete positive receipt')
    cases = []

    def negative(label, fn):
        try: fn()
        except (ValueError,struct.error): cases.append(label); return
        raise ValueError('FALSE PASS: ' + label)

    for label, artifact, want in (('six',r.data,gate.SIX),('five',five.read_bytes(),gate.FIVE),
                                   ('031e',rejected.read_bytes(),gate.REJECTED)):
        require(gate.sha(artifact) == want, 'wrong archived ' + label)
        negative('archived '+label,lambda:gate.check(artifact,r))
        # No known-bad SHA match: the contents must still fail the structural gate.
        altered = bytearray(artifact); altered[-1] ^= 1
        negative('archived structure '+label,lambda:gate.check(altered,r))
    del altered, artifact
    split_cases(r,split.read_bytes(),cases)

    data = bytearray(original)
    m = gate.Mach(data)
    marks = [m.addr(n,True) for n in gate.MARKS]
    probe, cpark = (int(positive[k],16) for k in ('c_probe','yellow_park'))
    yellow = int(positive['marks'][-1],16)
    require((yellow-probe,cpark-probe)==(0x80,0xbc),'bad derived C offsets')
    mp, post, park = (m.addr(n,True) for n in ('_odin_cold_map','_odin_cold_post','_odin_cold_park'))
    arm, ce = m.addr('_arm_init',True), m.addr('_io_map_init',True)
    store, lr, ret = (int(positive[k],16) for k in ('yellow_store','lr_setup','cold_ret'))
    require(store == yellow+32 and ret == m.addr('arm_init_tramp',True)-24, 'wrong handoff or write site')

    def mutate(pc, word, label):
        off = m.offset(pc); old = m.word(pc)
        require(word != old, 'no-op test: ' + label)
        try:
            struct.pack_into('<I',data,off,word)
            # Only nlist/geometry are reused; word() always reads current bytes.
            negative(label,lambda:gate.qualify(m,r))
        finally: struct.pack_into('<I',data,off,old)

    def alter(pc, mask, label): mutate(pc,m.word(pc)^mask,label)
    def jump(pc,dest,label): mutate(pc,gate.field(0x14000000,pc,dest,26,0),label)

    # Omit each guard/setup/store/barrier/park independently, even where the
    # other six or seven renderer and system-register signatures remain present.
    for name, lo, hi in (('construction',mp,mp+132),('cyan post',post,park+4),
                         ('native continuation',park+4,ret+4),('C',probe,cpark+4)):
        for pc in range(lo,hi,4): mutate(pc,0xd503201f,f'{name} NOP +{pc-lo:#x}')
    for lo, hi, park_for_guard in ((mp,mp+132,park),(post,marks[5],park),(probe,yellow,cpark)):
        for pc in range(lo,hi,4):
            w = m.word(pc); form = gate.branch_form(w)
            if form and gate.target(pc,w,form) == park_for_guard:
                if (w & 0xff000010) == 0x54000000: alter(pc,1,'reversed condition '+hex(pc))
                elif (w & 0x7e000000) in (0x34000000,0x36000000): alter(pc,1<<24,'inverted zero/bit guard '+hex(pc))
                bits,shift=form; mask=((1<<bits)-1)<<shift
                dest = store if lo == probe else park+4
                mutate(pc,gate.field(w & ~mask,pc,dest,bits,shift),'guard goes to continuation/store '+hex(pc))

    for pc,dest,label in ((park-4,park,'cyan success still goes to rejection park'),(park,park+4,'old reject exits to C'),
                          (park-4,arm,'skip native x0 and RET'),(park-4,yellow,'pre-C fake seventh square'),
                          (post,store,'warm branch draws yellow'),(probe,store,'C skips all validation'),
                          (probe+44,store,'skip point-of-use AT loop'),(probe+56,yellow,'PAR fault draws'),
                          (cpark,ce,'C park escapes to next function'),(cpark,cpark+4,'C park reaches native body'),
                          (arm,store,'C prologue skipped'),(ce-4,store,'modified native C body')):
        jump(pc,dest,label)
    for i,a in enumerate(marks):
        for index,mask,what in ((6,1<<5,'color'),(7,1<<14,'opacity'),(8,1<<10,'x coordinate'),(12,1,'write pair')):
            alter(a+4*index,mask,f'control marker {i}: {what}')
    for index,mask,label in ((8,1<<10,'pool extent'),(15,1<<10,'L1 index'),(19,1<<16,'identity witness'),
                             (26,1<<10,'occupancy'),(28,1<<10,'XN'),(30,1<<6,'physical base'),
                             (31,1<<7,'AttrIndx'),(31,1<<14,'shareability'),(32,1<<10,'descriptor store slot')):
        alter(mp+4*index,mask,'map '+label)
    for index,mask,label in ((1,1<<19,'SCTLR bit'),(3,1<<16,'MAIR slot'),(4,1<<10,'MAIR value'),
                             (6,1<<5,'first byte'),(7,1<<5,'first high lane'),(8,1<<5,'last byte'),(9,1<<5,'last high lane'),
                             (11,1<<5,'AT read instead of write'),(14,1<<19,'PAR fault bit'),
                             (15,1<<10,'output mask width'),(16,1<<16,'wrong VA page'),(19,1<<16,'PAR attr shift'),
                             (20,1<<10,'PAR attr value'),(22,1<<16,'PAR SH position'),(23,1<<10,'PAR SH value'),
                             (25,1<<16,'page finish compare'),(28,1<<10,'page skip'),(30,1<<12,'last byte selection')):
        alter(probe+4*index,mask,'C check '+label)
    for index,mask,label in ((0,1<<5,'pixel offset'),(1,1<<5,'base'),(2,1<<5,'stride'),(3,1<<5,'height'),
                             (4,1<<5,'yellow low'),(5,1<<14,'opacity'),(7,1<<5,'width'),(8,1<<5,'store base'),
                             (8,1,'pixel source'),(10,1,'column loop'),(11,1<<16,'row step'),(13,1,'row loop')):
        alter(yellow+4*index,mask,'yellow '+label)
    for pc,label in ((m.pcs[0],'entry branch'),(marks[0]-4,'warm route'),(marks[1]+80,'boot_args source'),
                     (marks[1]+84,'cold discriminator'),(lr-48,'exception stack address'),(lr-32,'exception SPSel'),
                     (lr-28,'exception sp assignment'),(lr-24,'interrupt stack address'),(lr-8,'interrupt SPSel'),
                     (lr-4,'interrupt sp assignment'),(lr,'x30 C page'),(lr+4,'x30 C offset'),
                     (lr+8,'x30 plus virtBase'),(lr+12,'x30 minus physBase'),(post-8,'native SCTLR'),(post-4,'native ISB'),
                     (ret-12,'cold/warm split'),(ret-8,'boot_args VA addition'),(ret-4,'boot_args PA subtraction'),
                     (ret,'native RET x30'),(ret+4,'warm trampoline page'),(m.addr('arm_init_tramp',True)+8,'warm phystokv'),
                     (m.addr('_LowResetVectorBase',True),'low reset vector'),(m.addr('_LowExceptionVectorBase',True)+0x780,'low exception vector'),
                     (m.addr('_ExceptionVectorsBase',True)+0x780,'normal vector'),(m.addr('_set_mmu_ttb',True),'TTBR0 helper')):
        jump(pc,store,label)
    jump(ce,store,'foreign function branches directly into yellow write')
    mutate(ce,gate.adr_word(0x10000009,ce,store),'foreign ADR of yellow write')
    off=m.offset(ce,12); orig=bytes(data[off:off+12])
    try:
        struct.pack_into('<3I',data,off,gate.adr_word(0x90000009,ce,store & ~4095),
                         0x91000129 | ((store & 4095)<<10), 0xd61f0120)
        negative('foreign ADRP/ADD/BR to guarded store',lambda:gate.qualify(m,r))
    finally: data[off:off+12]=orig
    start=m.offset(probe,gate.PROBE_BYTES); block=bytes(data[start:start+gate.PROBE_BYTES])
    for pc,label in ((cpark+4,'second complete checkpoint inside C atom'),
                     (m.addr('_machine_load_context',True),'detached duplicate stencil in executable text')):
        loc=m.offset(pc,len(block)); saved=bytes(data[loc:loc+len(block)])
        require(saved!=block,'duplicate negative already present')
        try:
            data[loc:loc+len(block)]=block
            negative(label,lambda:gate.qualify(m,r))
        finally:data[loc:loc+len(block)]=saved

    # For corrupted metadata, always parse the changed file afresh. Never let
    # a cached symbol table accidentally qualify a fabricated C or thread entry.
    def patch(off, blob, label):
        saved=bytes(data[off:off+len(blob)]); require(saved!=blob,'no-op metadata test '+label)
        try:
            data[off:off+len(blob)] = blob
            negative(label,lambda:gate.check(data,r))
        finally: data[off:off+len(blob)]=saved
    def u32(x): return struct.pack('<I',x)
    def u64(x): return struct.pack('<Q',x)
    fo,n,so,ss=m.tab
    def nlist(name,stab=False):
        needle=name.encode()+b'\0'; matches=[]
        for p in range(fo,fo+16*n,16):
            idx,t,_,_,_=struct.unpack_from('<IBBHQ',data,p)
            if (t == 0x24 if stab else not t&0xe0 and (t&14)==14) and data[so+idx:so+idx+len(needle)]==needle:
                matches.append(p)
        require(len(matches)==1,'test requires unique '+name); return matches[0]
    p=32; end=32+struct.unpack_from('<I',data,20)[0]
    while p<end:
        cmd,size=struct.unpack_from('<II',data,p)
        if cmd==5: patch(p+272,u64(store),'thread PC on C pixel store')
        if cmd==2: patch(p+8,u32(len(data)-1),'bad symbol table');patch(p+20,u32(0xffffffff),'bad string extent')
        p+=size
    patch(8,u32(2),'wrong arm64 subtype');patch(36,u32(4),'bad command size')
    negative('truncated Mach-O',lambda:gate.check(data[:64],r))
    c=nlist('_arm_init');fun=nlist('_arm_init',True); normal=nlist('_io_map_init')
    patch(c+8,u64(probe),'nlist pretends probe is arm_init');patch(fun+8,u64(probe),'STABS C function moved into probe')
    patch(fun+24,u64(probe-arm),'STABS function truncated before guard');patch(fun+40,u64(probe),'false ENSYM atom anchor')
    name5=so+struct.unpack_from('<I',data,nlist('_odin_entry_mark5'))[0]
    patch(name5,b'_odin_entry_mark6\0','mark6 alias in assembly');patch(c+5,b'\0','C renderer invalid section')
    patch(normal,bytes(data[c:c+4]),'duplicate arm_init name');patch(c,u32(ss),'bad C symbol string index')
    hdr=nlist('__mh_execute_header');patch(hdr+8,u64(m.addr('__mh_execute_header')+4096),'fabricated header anchor')
    require(data==original and gate.sha(path.read_bytes())==digest,'real candidate input was not preserved')
    return dict(kernel_sha256=digest,control_sha256=gate.SIX,positive=True,negatives=len(cases),cases=cases)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('kernel',type=Path)
    p.add_argument('--control',type=Path,default=os.environ.get('ODIN_SIX_KERNEL'))
    p.add_argument('--five',type=Path,required=True);p.add_argument('--rejected-kernel',type=Path,required=True)
    p.add_argument('--split-kernel',type=Path,required=True)
    args=p.parse_args()
    try: print(json.dumps(run(args.kernel,args.control,args.five,args.rejected_kernel,args.split_kernel),indent=2))
    except (OSError,ValueError,struct.error) as exc:p.exit(1,f'arm-init tests: FAIL: {exc}\n')

#!/usr/bin/env python3
"""Exercise the cold gate on real linked bytes; never write input files."""
import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path
sys.dont_write_bytecode = True
import check as gate


def demand(ok, why):
    if not ok:
        raise ValueError(why)


def run(path, five, rejected):
    r=gate.reference(five); source=path.read_bytes(); digest=hashlib.sha256(source).hexdigest()
    report=gate.check(source,r)
    demand(report['kernel_sha256']==digest and report['checked_range']==['0xea600900','0xea64311f'] and report['argb'][-1]=='0xff00ffff' and report['pages']==68,'bad positive receipt')
    bad=rejected.read_bytes(); demand(hashlib.sha256(bad).hexdigest()==gate.BAD,'not archived 031e')
    results=[]
    def negative(label,fn):
        try: fn()
        except (ValueError,struct.error): results.append(label); return
        raise ValueError('FALSE PASS: '+label)
    for b,label in [(r.data,'archived five'),(bad,'archived 031e')]:
        negative(label,lambda:gate.check(b,r))
        # The structural check must also refuse them without a hash match.
        changed=bytearray(b); changed[-1]^=1
        negative(label+' without hash match',lambda:gate.check(changed,r))
    # Reuse parsed, unmodified metadata only for TEXT mutations. This avoids
    # reparsing all symbol names for each independent instruction edit.
    data=bytearray(source); m=gate.Mach(data); mark=[m.addr(f'_odin_entry_mark{i}',True) for i in range(6)]
    mp=m.addr('_odin_cold_map',True); post=m.addr('_odin_cold_post',True); park=m.addr('_odin_cold_park',True)
    def mutate(pc,label,new):
        off=m.offset(pc); old=struct.unpack_from('<I',data,off)[0]; demand(new!=old,'no-op mutation '+label)
        try:
            struct.pack_into('<I',data,off,new); negative(label,lambda:gate.qualify(m,r))
        finally: struct.pack_into('<I',data,off,old)
    def change(pc,label,bits): mutate(pc,label,m.word(pc)^bits)
    def unconditional(pc,target): return 0x14000000|(((target-pc)//4)&0x3ffffff)
    # Replace every guard, operand setup, store and barrier individually.
    for start,end,kind in ((mp,mp+132,'construction'),(post,park+4,'post')):
        for pc in range(start,end,4): mutate(pc,f'{kind} NOP +{pc-start:#x}',0xd503201f)
    # Legal wrong instructions: reverse predicates, or divert to a pixel store
    # while the expected MSR and AT instruction signatures are still present.
    for p,e in ((mp,mp+132),(post,mark[5])):
        for pc in range(p,e,4):
            w=m.word(pc)
            if (w&0xff000010)==0x54000000: change(pc,'reversed condition '+hex(pc),1)
            elif (w&0x7e000000) in (0x34000000,0x36000000): change(pc,'reversed zero/test guard '+hex(pc),1<<24)
    for pc,label in ((mp,'construction skip'),(post,'warm writes'),(post+8,'SCTLR.M bypass'),(post+16*4,'skip all AT'),(post+19*4,'faulting PAR draws')):
        mutate(pc,label,unconditional(pc,mark[5]+48))
    for word,mask,label in ((8,1<<10,'oversized pool'),(12,1<<10,'wrong first L2'),(15,1<<10,'wrong L1 slot'),(19,1<<16,'wrong entry witness index'),(26,1<<10,'wrong occupancy slot'),(28,1<<10,'clear XN bit'),(30,1<<6,'wrong PA'),(31,1<<7,'wrong AttrIndx'),(31,1<<11,'wrong AP'),(31,1<<14,'wrong SH'),(31,1<<15,'missing AF'),(31,1<<6,'table instead of block'),(32,1<<10,'write other L2 slot')):
        change(mp+4*word,label,mask)
    for word,mask,label in ((2,1<<19,'test other SCTLR bit'),(4,1<<16,'read wrong MAIR slot'),(10,1<<5,'wrong first address'),(14,1<<5,'wrong last byte'),(16,1<<5,'AT read instead of write'),(19,1<<19,'test wrong PAR.F bit'),(20,1<<10,'wrong PA mask width'),(21,1<<16,'compare wrong VA page'),(24,1<<16,'wrong attr field'),(25,1<<10,'allow wrong result attr'),(27,1<<16,'wrong PAR SH field'),(28,1<<10,'allow wrong shareability'),(30,1<<16,'premature finish compare'),(33,1<<10,'skip or duplicate pages'),(35,1<<12,'wrong endpoint selection')):
        change(post+4*word,label,mask)
    for i,a in enumerate(mark):
        change(a+24,f'mark{i} wrong RGB',1<<5); change(a+28,f'mark{i} alpha',1<<14); change(a+32,f'mark{i} x-offset',1<<10)
    for word,mask,label in ((4,1<<5,'stride'),(9,1<<5,'height'),(11,1<<5,'width'),(12,1,'pixel source'),(14,1,'column loop'),(17,1,'row loop')):
        change(mark[5]+4*word,'cyan '+label,mask)
    for pc,label in ((m.addr('__start',True),'thread branch'),(mark[0]-4,'warm bypass to map'),(mark[1]+84,'cold discriminator'),(post-8,'native MSR'),(post-4,'native ISB'),(park,'cold fallthrough'),(park+4,'warm continue'),(m.addr('_LowExceptionVectorBase',True)+15*128,'last early vector'),(m.addr('_ExceptionVectorsBase',True),'normal vector'),(m.addr('_arm_init',True),'C entry prologue'),(m.addr('_io_map_init',True)-4,'C entry extent')):
        mutate(pc,label,unconditional(pc,mark[5]+48))
    # Every metadata mutation goes back through the real file parser.
    def patch(off,blob,label):
        saved=bytes(data[off:off+len(blob)]); demand(saved!=blob,'no-op metadata mutation')
        try: data[off:off+len(blob)]=blob; negative(label,lambda:gate.check(data,r))
        finally: data[off:off+len(blob)]=saved
    def u32(x): return struct.pack('<I',x)
    p=32; end=32+struct.unpack_from('<I',data,20)[0]
    while p<end:
        cmd,n=struct.unpack_from('<II',data,p)
        if cmd==5: patch(p+272,struct.pack('<Q',mark[5]),'initial thread PC at renderer')
        if cmd==2: patch(p+8,u32(len(data)-1),'bad symtab offset'); patch(p+20,u32(0xffffffff),'bad string table length')
        p+=n
    patch(36,u32(4),'command size'); patch(20,u32(len(data)),'truncated load commands'); negative('truncated file',lambda:gate.check(data[:48],r))
    fo,count,so,ss=m.tab
    def record(name):
        needle=name.encode()+b'\0'; found=[]
        for p in range(fo,fo+count*16,16):
            ix,typ,sec,_,_=struct.unpack_from('<IBBHQ',data,p)
            if not typ&0xe0 and typ&14==14 and data[so+ix:so+ix+len(needle)]==needle: found.append(p)
        demand(len(found)==1,'no unique test symbol '+name); return found[0]
    hdr=record('__mh_execute_header')
    patch(hdr+8,struct.pack('<Q',m.addr('__mh_execute_header')+0x1000),'fabricated Mach header anchor')
    q=record('_odin_cold_post'); other=record('_odin_entry_mark5')
    patch(q,bytes(data[other:other+4]),'duplicate mark5 symbol'); patch(q+5,b'\x00','invalid n_sect'); patch(q+8,struct.pack('<Q',0x1234),'symbol outside section'); patch(q,u32(ss),'past-end symbol name')
    demand(data==source,'test did not restore candidate bytes')
    return dict(kernel_sha256=digest,positive=True,negatives=len(results),cases=results)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__); p.add_argument('kernel',type=Path)
    p.add_argument('--control',type=Path,required=True); p.add_argument('--rejected-kernel',type=Path,required=True); ns=p.parse_args()
    try: print(json.dumps(run(ns.kernel,ns.control,ns.rejected_kernel),indent=2))
    except (ValueError,OSError,struct.error) as e: p.exit(1,f'cold-isb tests: FAIL: {e}\n')

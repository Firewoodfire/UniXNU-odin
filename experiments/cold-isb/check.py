#!/usr/bin/env python3
"""Read-only linked ARM64 code gate, not a runtime observation."""
import argparse, hashlib, json, struct, sys
from pathlib import Path


def need(ok, why):
    if not ok:
        raise ValueError(why)


def sha(data):
    return hashlib.sha256(data).hexdigest()


class Mach:
    def __init__(self, data):
        self.data = data
        u = lambda fmt, off: struct.unpack_from('<'+fmt, data, off)
        magic,cpu,sub,kind,ncmd,size,_,_ = u('8I',0)
        need((magic,cpu,sub,kind)==(0xfeedfacf,0x100000c,0,2),'expected thin ARM64 MH_EXECUTE')
        end,p=32+size,32
        need(end<=len(data) and 0<ncmd<=size//8,'command bounds')
        self.sects,self.names,self.sectids,self.pcs=[],{},{},[]
        vm,fi,link,tab=[],[],None,None
        for _ in range(ncmd):
            need(p+8<=end,'truncated command header')
            cmd,n=u('II',p); need(8<=n<=end-p and n%8==0,'bad command size')
            if cmd==0x19:
                need(n>=72,'truncated segment')
                name,va,vs,fo,fs,mx,prot,count,flags=u('16s4Q4I',p+8)
                need(n==72+count*80 and fs<=vs and va+vs<=1<<64 and fo+fs<=len(data),'segment bounds')
                for ranges,a,sz in ((vm,va,vs),(fi,fo,fs)):
                    if sz:
                        need(all(a+sz<=b or e<=a for b,e in ranges),'overlapping segments'); ranges.append((a,a+sz))
                if name.rstrip(b'\0')==b'__TEXT':
                    need(not hasattr(self,'header_anchor') and fo==0 and fs>=end and count>0,'wrong Mach-O header segment')
                    self.header_anchor=(va,len(self.sects))
                if name.rstrip(b'\0')==b'__LINKEDIT':
                    need(link is None,'duplicate LINKEDIT'); link=(fo,fo+fs)
                for j in range(count):
                    sn,sg,a,z,o,al,_,_,flags,_,_,_=u('16s16sQQ8I',p+72+80*j)
                    need(sg==name and va<=a<=a+z<=va+vs,'section outside segment')
                    zero=(flags & 255) in (1,12,18)
                    if not zero: need(o==fo+a-va and o+z<=fo+fs,'section/file offset mismatch')
                    self.sects.append((sn.rstrip(b'\0'),sg.rstrip(b'\0'),a,z,o,zero,prot))
            elif cmd==2:
                need(tab is None and n==24,'duplicate or malformed symtab'); tab=u('4I',p+8)
            elif cmd==5:
                need(n==288 and u('II',p+8)==(6,68),'unexpected UNIXTHREAD'); self.pcs.append(u('Q',p+272)[0])
            elif cmd in (4,0x80000028): raise ValueError('alternate entry command')
            p+=n
        need(p==end and len(self.pcs)==1 and tab and link,'incomplete header')
        self.tab=tab; fo,count,so,ss=tab; lo,hi=link
        need(lo<=fo<=fo+count*16<=so and lo<=so<=so+ss<=hi,'symtab/string bounds')
        for i in range(count):
            idx,typ,sect,_,addr=u('IBBHQ',fo+16*i)
            if typ&0xe0 or (typ&14)!=14: continue
            need(0<sect<=len(self.sects) and idx<ss,'bad nlist')
            stop=data.find(b'\0',so+idx,so+ss); need(stop>=so+idx,'unterminated symbol')
            name=data[so+idx:stop].decode('utf8','surrogateescape')
            if name in self.names: self.sectids[name]=None
            else: self.names[name]=addr; self.sectids[name]=sect-1

    def addr(self,name,code=False):
        need(self.sectids.get(name) is not None,'missing/ambiguous symbol '+name)
        s=self.sects[self.sectids[name]]; a=self.names[name]
        if name=='__mh_execute_header':
            # ld assigns this non-code symbol to the first __TEXT section,
            # but its address is the Mach header at offset zero, before it.
            need(not code and getattr(self,'header_anchor',None)==(a,self.sectids[name]) and
                 s[1]==b'__TEXT' and s[2]-a==s[4], 'invalid Mach header anchor')
            return a
        need(s[2]<=a<=s[2]+s[3],'symbol out of bounds: '+name)
        if code: need(s[1] in (b'__TEXT_EXEC',b'__BOOT_EXEC') and s[6]&4 and not s[5] and a<s[2]+s[3] and a%4==0,'non-code symbol '+name)
        return a

    def offset(self,a,n=4):
        s=[s for s in self.sects if not s[5] and s[6]&4 and s[2]<=a<=a+n<=s[2]+s[3]]
        need(len(s)==1,'no unique executable bytes at '+hex(a)); return s[0][4]+a-s[0][2]

    def word(self,a):
        return struct.unpack_from('<I',self.data,self.offset(a))[0]


COLORS = (0xffff0000, 0xffff00ff, 0xff0000ff, 0xffff8000, 0xff808080, 0xff00ffff)
BASE = 0xea600000
STRIDE = 4320
FIRST = BASE + 576 * 4
LAST = BASE + 63 * STRIDE + 640 * 4 - 1
LEAF = (3 << 53) | BASE | (1 << 10) | (2 << 8) | (1 << 2) | 1
FIVE = 'c1095b4c3967ad05ee3d1415e3b1c8de4e5fb895bde694fdfcaeeff96f96081a'
BAD = '031e68771ee54917b8dc1710ebc0978855cd7a8131851f44b3426e0a8352e430'


def mov64(r, k):
    # XNU MOV64 writes *all* lanes from high to low (MOVK, not MOVZ).
    return [0xf2800000 | h << 21 | ((k >> (h*16)) & 65535) << 5 | r for h in (3, 2, 1, 0)]


def marker(i):
    c = COLORS[i]
    return mov64(9, BASE) + [0xd280000a | STRIDE << 5, 0xd280080b, 0x5280000c | (c & 65535) << 5,
        0x72a0000c | (c >> 16) << 5, 0x9100012d | ((4+i)*256) << 10, 0xd280080b, 0xaa0d03ee,
        0xd280040f, 0x288131cc, 0xf10005ef, 0x54ffffc1, 0x8b0a01ad, 0xf100056b, 0x54ffff21, 0xd5033f9f]


def field(base, pc, target, bits, shift):
    delta = target-pc
    need(delta % 4 == 0 and -(1 << (bits-1)) <= delta//4 < (1 << (bits-1)), 'unencodable target')
    return base | ((delta//4) & ((1 << bits)-1)) << shift


def sx(v,n): return (v^(1<<(n-1)))-(1<<(n-1))

def cmpi(n,k): return 0xf100001f | k<<10 | n<<5

def cmpreg(n,m): return 0xeb00001f | m<<16 | n<<5

def ubfx(d,n,b,w): return 0xd3400000 | b<<16 | (b+w-1)<<10 | n<<5 | d

def lsr(d,n,b): return ubfx(d,n,b,64-b)


class Stencil:
    def __init__(self,m,a): self.m,self.pc,self.edges = m,a,[]

    def emit(self,*ws):
        for w in ws:
            actual = self.m.word(self.pc)
            need(actual == w, f'instruction {self.pc:#x}: expected {w:08x}, got {actual:08x}')
            self.pc += 4

    def branch(self,base,target,bits=19,shift=5):
        self.edges.append((hex(self.pc),hex(target)))
        self.emit(field(base,self.pc,target,bits,shift))


def inserted(m,mp,post,marks,park):
    s=Stencil(m,mp); fail=lambda c:s.branch(0x54000000|c,park)
    s.branch(0xb5000015,park)                               # not cold
    s.emit(lsr(9,23,30),cmpi(9,3)); fail(1)                # adjusted header PA belongs to L1[3]
    for r in (25,2): s.emit(0xf2402c1f|r<<5); fail(1)     # both 4 KiB aligned
    s.emit(0xb1400000|16<<10|25<<5|9); fail(2)            # ADDS root+16 pages; b.cs on wrap
    s.emit(cmpreg(2,9)); fail(2)                          # last allocated page < end
    s.emit(0x91400000|2<<10|25<<5|10,cmpreg(10,2)); fail(8) # first V=P L2 <= last
    s.emit(0xf9400000|3<<10|25<<5|11,0xb2400400|10<<5|12,cmpreg(11,12)); fail(1)
    s.emit(ubfx(11,23,21,9),0xf8607800|11<<16|10<<5|11,0x926b6800|23<<5|12,
           0xd280000d|0x601<<5,0xaa0d018c,cmpreg(11,12)); fail(1)
    s.emit(0xf9400000|0x153<<10|10<<5|11); s.branch(0xb500000b,park)
    s.emit(*mov64(12,LEAF),0xf9000000|0x153<<10|10<<5|12)
    map_end=s.pc; edges=s.edges[:]
    s=Stencil(m,post); fail=lambda c:s.branch(0x54000000|c,park)
    s.branch(0xb5000015,park+4); s.emit(0xd5381009); s.branch(0x36000009,park,14)
    s.emit(0xd538a209,ubfx(9,9,8,8),cmpi(9,0x44)); fail(1)
    s.emit(*mov64(9,FIRST),*mov64(10,LAST),0x9274cc00|10<<5|14); at=s.pc
    s.emit(0xd5087829,0xd5033fdf,0xd538740b); s.branch(0x3700000b,park,14)
    s.emit(ubfx(12,11,12,40),lsr(13,9,12),cmpreg(12,13)); fail(1)
    s.emit(lsr(12,11,56),cmpi(12,0x44)); fail(1)
    s.emit(ubfx(12,11,7,2),cmpi(12,2)); fail(1)
    s.emit(cmpreg(9,10)); s.branch(0x54000000,marks[5]); s.emit(0x9274cc00|9<<5|9,0x91400529,cmpreg(9,14),0x9a890149); s.branch(0x14000000,at,26,0)
    need(s.pc==marks[5],'AT path must fall exactly at mark5'); s.emit(*marker(5))
    need(s.pc==park,'park must immediately follow mark5'); s.branch(0x14000000,park,26,0)
    return map_end,at,edges+s.edges


def reference(path):
    need(path, 'frozen FAT control required (--control or ODIN_FIVE_KERNEL)')
    b=Path(path).read_bytes(); need(sha(b)==FIVE,'not the archived FAT five-marker reference')
    return Mach(b)


def native(m,r,mp,map_end,post,park):
    # Only these two insertions are authorized. Verify each native start
    # instruction at a location derived from the insertions, not a nearby match.
    # These anchors precede both insertions. Bind them to the same reset
    # region rather than accepting independently plausible symbol addresses.
    reset=m.addr('_LowResetVectorBase',True); orig_reset=r.addr('_LowResetVectorBase',True)
    need(reset%4096==0,'unaligned reset page')
    for name in ('__start', '_LowResetVectorEnd', '_LowExceptionVectorBase', '_resume_idle_cpu'):
        need(m.addr(name,True)-reset==r.addr(name,True)-orig_reset,'reset geometry drift: '+name)
    r0=r.addr('_resume_idle_cpu',True); m0=m.addr('_resume_idle_cpu',True)
    cut1=r.addr('_odin_entry_mark3',True)+76; cut2=r.addr('_odin_entry_mark4',True)+100
    rend=r.addr('arm_init_tramp',True)+20
    need(mp==m0+cut1-r0 and post==m0+cut2-r0+(map_end-mp),'native insertion point drift')
    def slide(a): return a-r0+m0+(map_end-mp if a>=cut1 else 0)+(park+4-post if a>=cut2 else 0)
    ci=r.addr('_arm_init',True); ce=r.addr('_io_map_init',True); ni=m.addr('_arm_init',True)
    need(ce-ci==0xad0 and m.addr('_io_map_init',True)-ni==ce-ci,'arm_init size/section drift')
    exact={}
    for name,a in r.names.items():
        if r.sectids[name] is not None and m.sectids.get(name) is not None: exact.setdefault(a,name)
    def relocated(a):
        if r0<=a<rend: return slide(a)
        if ci<=a<ce: return ni+(a-ci)
        if a in exact: return m.addr(exact[a])
        # Unnamed external data/code must stay fixed. No symbol is not a license
        # to accept an arbitrary reference to another code/data page.
        return a
    def verify(a,b,length):
        need(length>0 and length%4==0,'bad native extent')
        r.offset(a,length); m.offset(b,length)
        p=a; q=b
        while p<a+length:
            v=r.word(p); w=m.word(q); want=v
            if v&0x9f000000==0x90000000:  # ADRP; check both operands of a following ADD
                imm=((v>>29)&3)|(((v>>5)&0x7ffff)<<2)
                base=(p&~4095)+(sx(imm,21)<<12); pn=(q&~4095)
                if p+8<=a+length and r.word(p+4)&0xffc00000==0x91000000 and (r.word(p+4)>>5)&31==v&31:
                    add=r.word(p+4); dest=relocated(base+((add>>10)&4095))
                    need(m.word(q+4)==((add&~(4095<<10))|((dest&4095)<<10)),f'native ADD target at {q+4:#x}')
                    page=dest&~4095; step=8
                else: page=relocated(base)&~4095; step=4
                delta=(page-pn)//4096; need(-(1<<20)<=delta<1<<20,'ADRP range')
                want=(v&0x9f00001f)|((delta&3)<<29)|(((delta>>2)&0x7ffff)<<5)
            elif v&0x9f000000==0x10000000:
                d=relocated(p+sx(((v>>29)&3)|(((v>>5)&0x7ffff)<<2),21))-q
                need(-(1<<20)<=d<1<<20,'ADR range')
                want=(v&0x9f00001f)|((d&3)<<29)|(((d>>2)&0x7ffff)<<5); step=4
            else:
                form=None; step=4
                if v&0x7c000000==0x14000000: form=(26,0)
                elif v&0xff000010==0x54000000 or v&0x7e000000==0x34000000 or v&0x3b000000==0x18000000: form=(19,5)
                elif v&0x7e000000==0x36000000: form=(14,5)
                if form:
                    bits,sh=form; mask=(1<<bits)-1; target=p+4*sx((v>>sh)&mask,bits)
                    dest=b+target-a if a<=target<a+length else relocated(target)
                    want=field(v&~(mask<<sh),q,dest,bits,sh)
            need(w==want,f'native code mismatch at {q:#x} (control {p:#x}, expected {want:08x}, got {w:08x})')
            p+=step; q+=step
    for start,end in ((r0,cut1),(cut1,cut2),(cut2,rend)): verify(start,slide(start),end-start)
    for sym in ('_start_cpu','start_cpu','_start_first_cpu','arm_init_tramp','common_start',*(f'_odin_entry_mark{i}' for i in range(5))):
        need(m.addr(sym,True)==slide(r.addr(sym,True)), 'native anchor drift '+sym)
    for sym,end in (('_LowResetVectorBase','_LowResetVectorEnd'),('_LowExceptionVectorBase',None),('_ExceptionVectorsBase',None)):
        a=r.addr(sym,True); b=m.addr(sym,True); length=r.addr(end)-a if end else (0x1000 if sym.startswith('_Low') else 0x800)
        if end: need(m.addr(end)-b==length,'reset handler size')
        verify(a,b,length)
    verify(ci,ni,ce-ci)
    helper='_set_mmu_ttb'; a=r.addr(helper,True); b=m.addr(helper,True)
    ret=next((pc for pc in range(a,a+256,4) if r.word(pc)==0xd65f03c0),None)
    need(ret is not None,'no native TTBR0 return'); verify(a,b,ret+4-a)
    def data(m,name,n):
        a=m.addr(name); s=m.sects[m.sectids[name]]
        need(not s[5] and a+n<=s[2]+s[3],name+' outside file bytes')
        o=s[4]+a-s[2]; return m.data[o:o+n]
    need(data(m,'_sysreg_restore',8)==data(r,'_sysreg_restore',8),'TCR_EL1 default drift')
    pool=m.addr('_bootstrap_pagetables'); s=m.sects[m.sectids['_bootstrap_pagetables']]
    need(pool%4096==0 and pool+65536<=s[2]+s[3],'bootstrap pool extent outside reservation section')
    return ni


def qualify(m,r):
    names=[f'_odin_entry_mark{i}' for i in range(6)]; extras={'_odin_cold_map','_odin_cold_post','_odin_cold_park'}
    need(not any(n.startswith(('_odin_entry_mark','_odin_diag_','_odin_hex_','_odin_c_','_odin_cold_','_odin_early_exception')) and n not in set(names)|extras for n in m.names),'unexpected extra diagnostic')
    marks=[m.addr(n,True) for n in names]; mp=m.addr('_odin_cold_map',True); post=m.addr('_odin_cold_post',True); park=m.addr('_odin_cold_park',True)
    entry=m.addr('__start',True)
    need(m.pcs==[entry] and marks[0]==m.addr('_start_first_cpu',True),'entry thread/symbol mismatch')
    Stencil(m,entry).branch(0x14000000,marks[0],26,0)
    for i,a in enumerate(marks): Stencil(m,a).emit(*marker(i))
    need(marks==sorted(set(marks)) and marks[3]+76==mp and marks[4]+100==post,'unexpected marker ordering/adjacency')
    Stencil(m,marks[4]+76).emit(*mov64(0,0x3454593d),0xd5181000,0xd5033fdf)
    end,at,edges=inserted(m,mp,post,marks,park); arm=native(m,r,mp,end,post,park)
    return dict(kernel_sha256=sha(m.data),control_sha256=FIVE,entry=hex(entry),marks=list(map(hex,marks)),argb=list(map(hex,COLORS)),cold_map=hex(mp),descriptor=hex(LEAF),sctlr_write=hex(post-8),cold_post=hex(post),at_s1e1w=hex(at),checked_range=[hex(FIRST),hex(LAST)],pages=(LAST>>12)-(FIRST>>12)+1,warm_continue=hex(park+4),park=hex(park),branch_edges=edges,arm_init=hex(arm),scope='offline stage-1 code contract only; no hardware observation')


def check(data,r):
    need(sha(data) not in (FIVE,BAD),'historical input is not a cold-ISB candidate')
    return qualify(Mach(data),r)


if __name__=='__main__':
    import os
    p=argparse.ArgumentParser(description=__doc__); p.add_argument('kernel',type=Path)
    p.add_argument('--control',type=Path,default=os.environ.get('ODIN_FIVE_KERNEL')); ns=p.parse_args()
    try: print(json.dumps(check(ns.kernel.read_bytes(),reference(ns.control)),indent=2))
    except (ValueError,OSError,struct.error) as e: p.exit(1,f'cold-isb: REFUSE: {e}\n')

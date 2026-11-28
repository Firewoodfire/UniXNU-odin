#!/usr/bin/env python3
"""Use real six/five/rejected XNUs and copies of real images. No device I/O."""
import argparse
import json
from pathlib import Path
import shutil
import struct
import sys
import tempfile

sys.dont_write_bytecode = True
import image as gate


def refuse(fn, why):
    try:
        fn()
    except ValueError as exc:
        if why not in str(exc):
            raise
        print('PASS: refused', why)
    else:
        raise RuntimeError('false positive: ' + why)


def flip(path, off):
    with path.open('r+b') as f:
        f.seek(off); v = f.read(1)[0]; f.seek(off); f.write(bytes([v ^ 1]))


def rewrite_id(path):
    with path.open('r+b') as f:
        f.seek(8); ksize, _, size = struct.unpack('<III', f.read(12))
        f.seek(4096); kernel = f.read(ksize)
        f.seek(gate.six.FAT_OFFSET); fat = f.read(size)
        f.seek(576); f.write(gate.six.v1_id(kernel, fat))


def tests(control, six_kernel, five, bad, split, final=None):
    pinned = {control: gate.CONTROL, six_kernel: gate.SIX, five: gate.six.FIVE,
              bad: gate.six.REJECTED, split: gate.SPLIT}
    wrong_kernels = (six_kernel, five, bad, split)
    gate.need(all(gate.file_sha(path) == h for path, h in pinned.items()), 'wrong historical fixtures')
    info, fat = gate.control_image(control); del fat
    gate.need(info['fat_kernel_sha256'] == gate.SIX and info['fat_sha256'] == gate.CONTROL_FAT, 'not cyan control')
    for k in wrong_kernels:
        refuse(lambda: gate.code_check(k), 'historical kernel')
    print('PASS: intact photographed six is a control, not a C-entry candidate')
    if final:
        image, linked, boot, payload = final
        real = gate.verify(image, linked, boot, payload)
        gate.need(real['fat_kernel_sha256'] == gate.file_sha(linked) == real['entry_code']['kernel_sha256'], 'final positive mismatch')
        base, expected = image, real['fat_kernel_sha256']
    else:
        base, expected = control, gate.SIX
    with tempfile.TemporaryDirectory(prefix='odin-c-entry-image-test-') as td:
        d = Path(td); work = d / 'altered.img'; shutil.copyfile(base, work)
        for pos, why in [(12,'Android header'), (4096+24,'packed BootShim/FD/DTB'), (gate.six.FAT_OFFSET+63,'stale Android v1 image ID')]:
            flip(work, pos); refuse(lambda: gate.six.container(work), why); flip(work, pos)
        drive = f'{work}@@{gate.six.FAT_OFFSET}'
        for i, role in enumerate((gate.six.FILES[1], gate.six.FILES[2])):
            original, tmp = d / f'orig-{i}', d / f'bad-{i}'
            gate.cmd('mcopy','-i',drive,role,str(original)); shutil.copyfile(original,tmp); flip(tmp,0)
            gate.cmd('mcopy','-o','-i',drive,str(tmp),role); rewrite_id(work); gate.six.container(work)
            refuse(lambda: gate.read_fat(work,gate.six.FAT_OFFSET,expected),'FAT menu or ADT changed')
            gate.cmd('mcopy','-o','-i',drive,str(original),role)
        for wrong in (wrong_kernels if final else wrong_kernels[1:]):
            gate.cmd('mcopy','-o','-i',drive,str(wrong.resolve()),gate.six.KERNEL); rewrite_id(work)
            gate.six.container(work)  # deliberately valid envelope and ID
            refuse(lambda: gate.read_fat(work,gate.six.FAT_OFFSET,expected),'FAT Mach-O differs')
        gate.cmd('mcopy','-i',drive,str(tmp),'::/EXTRA.BIN'); rewrite_id(work); gate.six.container(work)
        refuse(lambda: gate.read_fat(work,gate.six.FAT_OFFSET,expected),'unexpected FAT entries')
        if final:
            broken = d / 'receipt.json'
            b = json.loads(boot.read_text()); b['kernel_sha256'] = expected; broken.write_text(json.dumps(b))
            refuse(lambda: gate.verify(image, linked, broken, payload), 'boot manifest disagrees')
            p = json.loads(payload.read_text()); p['control_image_sha256'] = gate.six.CONTROL; broken.write_text(json.dumps(p))
            refuse(lambda: gate.verify(image, linked, boot, broken), 'payload receipt disagrees')
            gate.need(gate.file_sha(image) == real['image_sha256'], 'final input modified')
            print('PASS: independent final FAT extraction and C-entry code', expected)
    gate.need(all(gate.file_sha(path)==h for path,h in pinned.items()),'historical input modified')
    print('PASS: frozen inputs unchanged')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__); p.add_argument('control_image',type=Path)
    p.add_argument('--control',required=True,type=Path,help='six-marker kernel'); p.add_argument('--five',required=True,type=Path)
    p.add_argument('--rejected-kernel',required=True,type=Path); p.add_argument('--split-kernel',required=True,type=Path,help='linked R1 with detached yellow code')
    p.add_argument('--final',nargs=4,type=Path,metavar=('IMAGE','LINKED','BOOT','PAYLOAD'))
    a=p.parse_args(); tests(a.control_image,a.control,a.five,a.rejected_kernel,a.split_kernel,a.final)

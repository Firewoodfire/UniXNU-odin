#!/usr/bin/env python3
"""Exercise the boot-image gate using local real fixtures; never modify the inputs."""
import argparse
from pathlib import Path
import shutil
import struct
import tempfile

import image as gate


def rejects(test, text):
    try:
        test()
    except ValueError as e:
        if text in str(e):
            print('PASS: refused', text)
            return
        raise
    raise RuntimeError('accepted invalid case: ' + text)


def change(path, offset):
    with path.open('r+b') as f:
        f.seek(offset)
        value = f.read(1)[0]
        f.seek(offset)
        f.write(bytes([value ^ 1]))


def update_id(path):
    with path.open('r+b') as f:
        f.seek(8)
        size, _, fat_size = struct.unpack('<III', f.read(12))
        f.seek(4096)
        packed = f.read(size)
        f.seek(gate.FAT_OFFSET)
        fat = f.read(fat_size)
        f.seek(576)
        f.write(gate.v1_id(packed, fat))


def tests(control, rejected):
    report, _ = gate.control_image(control)
    gate.need(report['fat_kernel_sha256'] == gate.FIVE and gate.file_sha(rejected) == gate.REJECTED,
              'incorrect reference fixtures')
    print('PASS: real control, Android ID, FD, DTB, FAT, menu, ADT, five-mark code')
    rejects(lambda: gate.code_check(rejected), 'not the cold-ISB candidate')
    with tempfile.TemporaryDirectory(prefix='odin-image-regression-') as td:
        d = Path(td)
        work = d / 'copy.img'
        shutil.copyfile(control, work)
        change(work, 12)  # kernel address in Android header
        rejects(lambda: gate.container(work), 'Android header')
        change(work, 12)
        change(work, 4096 + 20)
        rejects(lambda: gate.container(work), 'packed BootShim/FD/DTB')
        change(work, 4096 + 20)
        change(work, gate.FAT_OFFSET + gate.FAT_BYTES - 1)
        rejects(lambda: gate.container(work), 'stale Android v1 image ID')
        change(work, gate.FAT_OFFSET + gate.FAT_BYTES - 1)
        # A valid Android checksum alone cannot attest the selected entry or ADT.
        drive = f'{work}@@{gate.FAT_OFFSET}'
        for i, entry in enumerate((gate.FILES[1], gate.FILES[2])):
            original = d / f'original-{i}'
            tampered = d / f'tampered-{i}'
            gate.cmd('mcopy', '-i', drive, entry, str(original))
            shutil.copyfile(original, tampered)
            change(tampered, 0)
            gate.cmd('mcopy', '-o', '-i', drive, str(tampered), entry)
            update_id(work)
            gate.container(work)
            rejects(lambda: gate.fat_files(work, gate.FAT_OFFSET, gate.FIVE, control=True), 'FAT menu or ADT')
            gate.cmd('mcopy', '-o', '-i', drive, str(original), entry)
        # Replace the actual FAT file with the intact archived negative. The
        # container checksum is valid; the verifier must still reject its XNU.
        gold = d / 'control-kernel.macho'
        gate.cmd('mcopy', '-i', f'{control.resolve()}@@{gate.FAT_OFFSET}', gate.KERNEL, str(gold))
        gate.cmd('mcopy', '-o', '-i', drive, str(rejected.resolve()), gate.KERNEL)
        update_id(work)
        gate.container(work)
        rejects(lambda: gate.fat_files(work, gate.FAT_OFFSET, gate.FIVE, control=True), 'FAT Mach-O differs')
        gate.cmd('mcopy', '-o', '-i', drive, str(gold), gate.KERNEL)
        gate.cmd('mcopy', '-i', drive, str(original), '::/EXTRA.BIN')
        update_id(work)
        gate.container(work)
        rejects(lambda: gate.fat_files(work, gate.FAT_OFFSET, gate.FIVE, control=True), 'unexpected FAT entries')
    gate.need(gate.file_sha(control) == gate.CONTROL and gate.file_sha(rejected) == gate.REJECTED, 'fixture changed')
    print('PASS: inputs remained unchanged')


def final_receipts(image, linked, boot, payload):
    """Run against the actual final file. Spoof receipts, never the inputs."""
    import json
    real = gate.verify(image, linked, boot, payload)
    gate.need(real['linked_kernel_sha256'] == real['fat_kernel_sha256'] != gate.FIVE, 'not a positive candidate')
    print('PASS: linked and final FAT extracted code agree:', real['linked_kernel_sha256'])
    with tempfile.TemporaryDirectory(prefix='odin-receipt-regression-') as td:
        tmp = Path(td) / 'bad-receipt.json'
        b = json.loads(boot.read_text())
        # Android's kernel is the firmware transport, not the XNU inside FAT.
        b['kernel_sha256'] = real['linked_kernel_sha256']
        tmp.write_text(json.dumps(b))
        rejects(lambda: gate.verify(image, linked, tmp, payload), 'boot manifest disagrees')
        f = json.loads(payload.read_text())
        f['fat_kernel_sha256'] = gate.FIVE
        tmp.write_text(json.dumps(f))
        rejects(lambda: gate.verify(image, linked, boot, tmp), 'payload receipt disagrees')
    gate.need(gate.file_sha(image) == real['image_sha256'], 'final image changed during negative tests')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('control', type=Path)
    parser.add_argument('--rejected-kernel', required=True, type=Path)
    parser.add_argument('--final', nargs=4, type=Path, metavar=('IMAGE','LINKED','BOOT_JSON','PAYLOAD_JSON'))
    n = parser.parse_args()
    tests(n.control, n.rejected_kernel)
    if n.final:
        final_receipts(*n.final)

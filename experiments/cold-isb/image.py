#!/usr/bin/env python3
"""Offline Android v1/FAT gate for the single odin 21H461 cold-ISB experiment.

prepare-fat takes the payload from the photographed control and replaces ONLY
its kernel file (plus FAT bookkeeping). Reuse the board's normal bootimg tool.
verify reopens the final image and checks its actual files, never a staging dir.
Neither command communicates with a phone. Requires Python >=3.11 and mtools.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import tomllib
import zlib

HERE = Path(__file__).resolve().parent
CONTROL = '4c9e37ec516872072efcc4649cfbd0402e48b6d25311eb6168d0277ca7d8d2ef'
FIVE = 'c1095b4c3967ad05ee3d1415e3b1c8de4e5fb895bde694fdfcaeeff96f96081a'
REJECTED = '031e68771ee54917b8dc1710ebc0978855cd7a8131851f44b3426e0a8352e430'
HEADER = '17e4cc2c8ec23f139600d42fdc4007185b93f703aae0590551a92d8a71fee704'  # mask legacy ID only
TRANSPORT = '753f1c0d0309d1c7b5a4eabfedaae50e0cef9b8f16938c2de4a2efbef648a59f'  # gzip(shim+FD) + DTB
FD = 'fda62ca41e38db1e52dd4e845e1390c2e714390aa2590ad15da81c5cfbc44e27'
DTB = '48cc079cdf347a7281a9c819f3857f4a1e46e9e7155715faece78736460d2696'
ADT = 'dc6fc808c32fb845752a8800fc6f74bdcdc9c7263a402a257cad92e84a7ab65c'
MENU = '4683ed5c3b8ffe010de194d383ee29e0a2e7576fa72f27d0d1f1835834b42d07'
FAT_OFFSET, FAT_BYTES = 0x175000, 80 * 1024 * 1024
ROOT = '::/EFI/UniXNU/'
KERNEL = ROOT + 'Payloads/kernel.macho'
FILES = (KERNEL, KERNEL + '.adt', ROOT + 'unixnu.toml')
DIRS = ('::/EFI/', ROOT, ROOT + 'Payloads/')


def need(condition, why):
    if not condition:
        raise ValueError(why)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def file_sha(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def v1_id(kernel, fat):
    # mkbootimg v1 hashes kernel, ramdisk, second and recovery_dtbo. Each is
    # followed by its little-endian byte count, including the two absent ones.
    h = hashlib.sha1()
    for component in (kernel, fat, b'', b''):
        h.update(component)
        h.update(struct.pack('<I', len(component)))
    return h.digest().ljust(32, b'\0')


def container(path):
    need(path.stat().st_size == FAT_OFFSET + FAT_BYTES, 'unexpected image length')
    image = path.read_bytes()
    size, _, nfat = struct.unpack_from('<III', image, 8)
    page, version = struct.unpack_from('<II', image, 36)
    need(image[:8] == b'ANDROID!' and (page, version) == (4096, 1), 'not the control Android v1 layout')
    header = bytearray(image[:page]); header[576:608] = bytes(32)
    need(sha(header) == HEADER, 'Android header (excluding legacy ID) differs from control')
    offset = page + (size + page - 1) // page * page
    need(offset == FAT_OFFSET and nfat == FAT_BYTES and offset + nfat == len(image), 'incorrect OR trailing payload')
    need(not any(image[page + size:offset]), 'nonzero transport padding')
    kernel, fat = memoryview(image)[page:page + size], memoryview(image)[offset:]
    need(sha(kernel) == TRANSPORT, 'packed BootShim/FD/DTB differs from control')
    need(v1_id(kernel, fat) == image[576:608], 'stale Android v1 image ID')
    g = zlib.decompressobj(31)
    raw = g.decompress(kernel) + g.flush()
    # This instrumented FD uses the odin memory map's 3 MiB region; the
    # earlier board snapshot's 2 MiB FD is not the one that reached mark4.
    need(g.eof and len(raw) == 192 + 0x300000 and sha(raw[192:]) == FD, 'wrong 192-byte shim or 3 MiB FD')
    need(raw[56:60] == b'ARM\x64' and struct.unpack_from('<QQ', raw, 8) == (0x9fc00000, len(raw)),
         'BootShim header does not cover the control FD')
    dtb = g.unused_data
    need(sha(dtb) == DTB and dtb[:4] == bytes.fromhex('d00dfeed') and struct.unpack_from('>I', dtb, 4)[0] == len(dtb), 'wrong Android DTB')
    report = dict(image_sha256=sha(image), image_bytes=len(image), header_version=version, page_bytes=page,
                  linux_transport_sha256=TRANSPORT, fd_sha256=FD, android_dtb_sha256=DTB,
                  fat_offset=offset, fat_bytes=len(fat), fat_sha256=sha(fat), android_id=image[576:596].hex())
    return report, fat


def cmd(*argv):
    result = subprocess.run(argv, capture_output=True, text=True)
    if result.returncode:
        raise ValueError((result.stderr or result.stdout or f'{argv[0]} exited {result.returncode}').strip())
    return result.stdout


def code_check(path, *, control=False):
    program = HERE.parents[1] / 'scripts/check-odin-entry-control.py' if control else HERE / 'check.py'
    digest = file_sha(path)
    if not control:
        need(digest not in (FIVE, REJECTED), 'not the cold-ISB candidate')
    result = json.loads(cmd(sys.executable, str(program), str(path)))
    need(result['kernel_sha256'] == digest, 'machine-code report describes different bytes')
    return result


def fat_files(path, offset, expected_sha, *, control=False):
    drive = f'{path.resolve()}@@{offset}'
    listing = cmd('mdir', '-i', drive, '-/', '-b', '::/').splitlines()
    need(sorted(listing) == sorted((*DIRS, *FILES)), 'unexpected FAT entries or directory layout')
    with tempfile.TemporaryDirectory(prefix='odin-fat-readback-') as tmp:
        k, a, m = [Path(tmp) / f.rpartition('/')[2] for f in FILES]
        for f, out in zip(FILES, (k, a, m)):
            cmd('mcopy', '-i', drive, f, str(out))
        need(file_sha(m) == MENU and file_sha(a) == ADT, 'FAT menu or ADT differs from device-tested control')
        menu = tomllib.loads(m.read_text(encoding='utf-8'))
        entries = [e for e in menu['entry'] if e['id'] == menu['boot']['default']]
        need(len(entries) == 1 and entries[0]['id'] == entries[0]['type'] == 'xnu' and
             entries[0]['path'] == 'Payloads/kernel.macho' and entries[0]['args'] == '-v serial=3' and
             menu['kits']['autoload'] is False, 'wrong selected XNU entry or arguments')
        need(file_sha(k) == expected_sha, 'FAT Mach-O differs from independently supplied linked kernel')
        return dict(adt_sha256=ADT, menu_sha256=MENU, args=entries[0]['args'],
                    fat_kernel_sha256=expected_sha, entry_code=code_check(k, control=control))


def control_image(path):
    report, fat = container(path)
    need(report['image_sha256'] == CONTROL, 'not the photographed control image')
    report.update(fat_files(path, FAT_OFFSET, FIVE, control=True))
    return report, fat


def prepare(control, linked, output):
    need(not output.exists(), 'refusing to overwrite an existing payload')
    _, original = control_image(control)
    linked_sha = code_check(linked)['kernel_sha256']
    # Build and validate privately. Publish with a no-clobber link, *after*
    # checks; a full FAT, bad replacement or a failed check yields no output.
    with tempfile.TemporaryDirectory(dir=output.parent, prefix='.odin-fat-') as d:
        candidate = Path(d) / 'payload.fat'
        candidate.write_bytes(original)
        cmd('mcopy', '-o', '-i', str(candidate), str(linked.resolve()), KERNEL)
        need(candidate.stat().st_size == FAT_BYTES, 'FAT size changed')
        files = fat_files(candidate, 0, linked_sha)
        digest = file_sha(candidate)
        os.link(candidate, output)
    return dict(fat_bytes=FAT_BYTES, fat_sha256=digest, control_image_sha256=CONTROL, **files)


def verify(image, linked, boot_report, payload_report):
    report, _ = container(image)
    linked_code = code_check(linked)
    files = fat_files(image, report['fat_offset'], linked_code['kernel_sha256'])
    need(files['entry_code'] == linked_code, 'linked and final FAT code reports differ')
    boot = json.loads(boot_report.read_text())
    want = dict(image_sha256=report['image_sha256'], image_bytes=report['image_bytes'], kernel_sha256=TRANSPORT,
                header_version=1, shim_bytes=192, fd_sha256=FD, selected_fd_sha256=FD, dtb_sha256=DTB,
                ramdisk_encoding='none', ramdisk_bytes=FAT_BYTES, ramdisk_decoded_bytes=FAT_BYTES)
    need(all(boot.get(k) == v for k, v in want.items()), 'boot manifest disagrees with actual image')
    payload = json.loads(payload_report.read_text())
    want = dict(control_image_sha256=CONTROL, fat_bytes=FAT_BYTES, fat_sha256=report['fat_sha256'], **files)
    need(all(payload.get(k) == v for k, v in want.items()), 'payload receipt disagrees with final FAT')
    return dict(**report, **files, linked_kernel_sha256=linked_code['kernel_sha256'],
                scope='host-only; not a transfer or a hardware observation')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest='op', required=True)
    for name, argv in [('control', ['image']), ('prepare-fat', ['control', 'linked', 'output']),
                       ('verify', ['image', 'linked', 'boot_report', 'payload_report'])]:
        s = sub.add_parser(name)
        for arg in argv:
            s.add_argument(arg, type=Path)
    n = p.parse_args()
    try:
        if n.op == 'control':
            result, _ = control_image(n.image)
        elif n.op == 'prepare-fat':
            result = prepare(n.control, n.linked, n.output)
        else:
            result = verify(n.image, n.linked, n.boot_report, n.payload_report)
        print(json.dumps(result, indent=2))
    except (OSError, ValueError, KeyError, TypeError, struct.error, zlib.error) as e:
        p.exit(1, f'cold-isb image: FAIL: {e}\n')

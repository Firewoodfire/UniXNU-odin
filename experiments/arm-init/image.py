#!/usr/bin/env python3
"""Prepare or independently read back the odin C-entry diagnostic; never access a device.

Reuse the *unchanged* six-square experiment's Android v1/firmware parser. Its
XNU is the source control, never a valid new C-entry candidate. Python 3.11+
with mtools; ODIN_FIVE_KERNEL and ODIN_SIX_KERNEL name the frozen references.
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import tomllib
import zlib

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('odin_six_transport', HERE.parent / 'cold-isb/image.py')
six = importlib.util.module_from_spec(spec)
spec.loader.exec_module(six)
need, file_sha, cmd = six.need, six.file_sha, six.cmd
CONTROL = '9dc1c23436356bad47abb975fffe6a61aa5c3258c366c0032c137d766205eb71'
CONTROL_FAT = '7d1928517cead06d5ba5c355d7889185386ea3d752f837f690c2d2c0e9e1589e'
SIX = '2ba571231b42fba3d606c4a7fa8914cad62e30fce2111a7bc446d1cb43e7b493'
SPLIT = 'c3a2497b94b0d688795d3e605f785c3afa49d141fd6e1440989a0546f8c7019f'
EXPERIMENT = 'odin-21H461-arm-init-entry-yellow-v2'
HISTORICAL = {six.FIVE, six.REJECTED, SIX, SPLIT}


def control_image(path):
    info, fat = six.container(path)
    need((info['image_sha256'], info['fat_sha256']) == (CONTROL, CONTROL_FAT), 'not the photographed six-square image')
    # The previous gate independently checks the actual extracted six against
    # the frozen five-square Mach-O, including its intentional stop after cyan.
    info.update(six.fat_files(path, six.FAT_OFFSET, SIX))
    need(info['entry_code']['kernel_sha256'] == SIX and info['entry_code']['pages'] == 68,
         'wrong six-square control code')
    return info, fat


def code_check(path):
    digest = file_sha(path)
    need(digest not in HISTORICAL, 'historical kernel is not an arm_init candidate')
    ref = os.environ.get('ODIN_SIX_KERNEL')
    need(ref and file_sha(Path(ref)) == SIX, 'need ODIN_SIX_KERNEL from the cyan control')
    code = json.loads(cmd(sys.executable, '-B', str(HERE / 'check.py'), str(path), '--control', ref))
    need(code['kernel_sha256'] == digest and code['control_sha256'] == SIX and
         code['pages'] == 68 and code['checked_range'] == ['0xea600a00', '0xea64321f'] and
         int(code['yellow_store'], 16) > int(code['arm_init'], 16), 'wrong C-entry code receipt')
    return code


def read_fat(path, offset, expected):
    drive = f'{path.resolve()}@@{offset}'
    names = cmd('mdir', '-i', drive, '-/', '-b', '::/').splitlines()
    need(sorted(names) == sorted((*six.DIRS, *six.FILES)), 'unexpected FAT entries')
    with tempfile.TemporaryDirectory(prefix='odin-c-entry-read-') as tmp:
        kernel, adt, menu = [Path(tmp) / p.rpartition('/')[2] for p in six.FILES]
        for src, dst in zip(six.FILES, (kernel, adt, menu)):
            cmd('mcopy', '-i', drive, src, str(dst))
        need(file_sha(adt) == six.ADT and file_sha(menu) == six.MENU, 'FAT menu or ADT changed')
        cfg = tomllib.loads(menu.read_text(encoding='utf-8'))
        entry, = [e for e in cfg['entry'] if e['id'] == cfg['boot']['default']]
        need(entry['id'] == entry['type'] == 'xnu' and entry['path'] == 'Payloads/kernel.macho' and
             entry['args'] == '-v serial=3' and cfg['kits']['autoload'] is False, 'different default entry')
        actual = file_sha(kernel)
        need(actual == expected, 'FAT Mach-O differs from independently linked kernel')
        return dict(adt_sha256=six.ADT, menu_sha256=six.MENU, args=entry['args'],
                    fat_kernel_sha256=actual, entry_code=code_check(kernel))


def prepare(control, linked, output):
    need(not output.exists(), 'refusing to replace existing payload')
    _, original = control_image(control)
    code = code_check(linked)
    with tempfile.TemporaryDirectory(dir=output.parent, prefix='.arm-init-fat-') as tmp:
        fat = Path(tmp) / 'probe.fat'
        fat.write_bytes(original)
        cmd('mcopy', '-o', '-i', str(fat), str(linked.resolve()), six.KERNEL)
        need(fat.stat().st_size == six.FAT_BYTES, 'FAT geometry changed')
        files = read_fat(fat, 0, code['kernel_sha256'])
        need(files['entry_code'] == code, 'staged FAT differs from linked code')
        digest = file_sha(fat)
        os.link(fat, output)  # No overwrite, and only after the FAT passes.
    return dict(experiment=EXPERIMENT, control_image_sha256=CONTROL, control_kernel_sha256=SIX,
                fat_bytes=six.FAT_BYTES, fat_sha256=digest, **files)


def verify(image, linked, boot_report, payload_report):
    report, _ = six.container(image)
    code = code_check(linked)
    files = read_fat(image, report['fat_offset'], code['kernel_sha256'])
    need(files['entry_code'] == code, 'final FAT code report differs from independent link')
    boot = json.loads(boot_report.read_text())
    want = dict(image_sha256=report['image_sha256'], image_bytes=report['image_bytes'], kernel_sha256=six.TRANSPORT,
                header_version=1, shim_bytes=192, fd_sha256=six.FD, selected_fd_sha256=six.FD, dtb_sha256=six.DTB,
                kernel_address='0x8000', tags_address='0x1e00000', ramdisk_encoding='none',
                ramdisk_bytes=six.FAT_BYTES, ramdisk_decoded_bytes=six.FAT_BYTES)
    need(all(boot.get(k) == v for k, v in want.items()), 'boot manifest disagrees with actual image')
    payload = json.loads(payload_report.read_text())
    want = dict(experiment=EXPERIMENT, control_image_sha256=CONTROL, control_kernel_sha256=SIX,
                fat_bytes=six.FAT_BYTES, fat_sha256=report['fat_sha256'], **files)
    need(payload == want, 'payload receipt disagrees with final FAT')
    return dict(**report, **files, experiment=EXPERIMENT, control_image_sha256=CONTROL,
                control_kernel_sha256=SIX, linked_kernel_sha256=code['kernel_sha256'],
                scope='offline image verification; no transfer or panel observation')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest='op', required=True)
    for op, fields in [('control', ['image']), ('prepare-fat', ['control', 'linked', 'output']),
                       ('verify', ['image', 'linked', 'boot', 'payload'])]:
        s = sub.add_parser(op)
        for f in fields:
            s.add_argument(f, type=Path)
    a = p.parse_args()
    try:
        if a.op == 'control':
            result, _ = control_image(a.image)
        elif a.op == 'prepare-fat':
            result = prepare(a.control, a.linked, a.output)
        else:
            result = verify(a.image, a.linked, a.boot, a.payload)
        print(json.dumps(result, indent=2))
    except (OSError, ValueError, KeyError, TypeError, struct.error, zlib.error) as exc:
        p.exit(1, f'arm-init image: REFUSE: {exc}\n')

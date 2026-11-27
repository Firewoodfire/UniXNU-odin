#!/usr/bin/env python3
"""Offline regression for the archived five-marker odin milestone, not a generic boot gate."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

SCRIPTS = Path(__file__).resolve().parent
PATCH = SCRIPTS.parent / 'patches/xnu/odin-early-entry-markers.patch'
PATCH_SHA = 'f0992c151c1dcf970e5f43bb1d7aa0bcb3a19a3e7df64dd009bc9a2f2045f14c'
IMAGE_SHA = '4c9e37ec516872072efcc4649cfbd0402e48b6d25311eb6168d0277ca7d8d2ef'
KERNEL_SHA = 'c1095b4c3967ad05ee3d1415e3b1c8de4e5fb895bde694fdfcaeeff96f96081a'
WIP_SHA = '031e68771ee54917b8dc1710ebc0978855cd7a8131851f44b3426e0a8352e430'


def need(ok, message):
    if not ok:
        raise ValueError(message)


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for block in iter(lambda: f.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()


def checker(name, kernel):
    return subprocess.run([sys.executable, str(SCRIPTS / ('check-odin-entry-' + name + '.py')), str(kernel)],
                          capture_output=True, text=True)


def run(image, rejected):
    need(digest(PATCH) == PATCH_SHA, 'active patch differs from the hardware-tested source')
    series = [s.strip() for s in PATCH.with_name('series').read_text().splitlines() if s.strip() and not s.lstrip().startswith('#')]
    need(series == [PATCH.name], 'unexpected active board patch series')
    need(digest(image) == IMAGE_SHA, 'not the archived 04:22 control image')
    with image.open('rb') as f:
        hdr = f.read(64)
    need(hdr[:8] == b'ANDROID!' and struct.unpack_from('<II', hdr, 36) == (4096, 1), 'not the expected Android v1 header')
    kernel_size = struct.unpack_from('<I', hdr, 8)[0]
    rd = 4096 + ((kernel_size + 4095) // 4096) * 4096
    with tempfile.TemporaryDirectory() as tmp:
        kernel = Path(tmp) / 'control.macho'
        subprocess.run(['mcopy', '-i', f'{image.resolve()}@@{rd}', '::/EFI/UniXNU/Payloads/kernel.macho', str(kernel)], check=True)
        real = checker('control', kernel)
        need(real.returncode == 0, real.stderr)
        r = json.loads(real.stdout)
        need(r['kernel_sha256'] == KERNEL_SHA and len(r['marks']) == 5 and r['native_vector_slots'] == 16
             and r['marks'][4] == '0xfffffff007416470' and r['sctlr_write'] == '0xfffffff0074164cc', 'wrong control or entry sequence')
        post = checker('post-mmu', kernel)
        need(post.returncode == 1 and 'NOT QUALIFIED' in post.stderr, 'pre-MMU evidence accepted as a post-MMU release')
    print(f'PASS: exact patch, FAT offset {rd:#x}, five checkpoints, native vectors, mark4 precedes SCTLR; no post-MMU claim')
    if rejected is not None:
        need(digest(rejected) == WIP_SHA, 'not the rejected candidate named in the review')
        normal, post = checker('control', rejected), checker('post-mmu', rejected)
        need(normal.returncode == 1 and 'not the isolated control' in normal.stderr, 'control checker did not reject WIP')
        need(post.returncode == 1 and f'REJECT {WIP_SHA}' in post.stderr, 'post-MMU release interlock did not reject WIP')
        print('PASS: neither gate accepts the reviewed 031e candidate')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('image', type=Path)
    p.add_argument('--rejected-kernel', type=Path)
    args = p.parse_args()
    try:
        run(args.image, args.rejected_kernel)
    except (ValueError, KeyError, OSError, struct.error, subprocess.CalledProcessError) as e:
        p.exit(1, f'control-regression: FAIL: {e}\n')

#!/usr/bin/env python3
"""Put the SEC entry-argument HOB into the Mu-Silicium checkout this firmware build uses.

UniXNURamDiskDxe finds the payload ramdisk by reading /chosen linux,initrd-start from the device
tree whose physical address ABL leaves in x0 (docs/drivers/darwin-boot.md). BootShim keeps x0, but
upstream Mu-Silicium's SEC drops it: the entry code never stores it and no HOB carries it, so the
driver prints "no entry argument HOB" and the initrd is never published.

The change is five hunks over the shared Silicon/Silicium tree, so it cannot travel in the board
directory - it is carried as Resources/Patches/Sec-EntryArg.patch (written in uefi-odin) and
applied here, against the checkout --uefi names. The content is the sibling SM8350 board's proven
SEC: store x0 in a slot in the entry section, publish it as a BuildGuidDataHob after the platform
HOBs, and replace the FD/stack cache invalidate with write-back-and-invalidate, plus the set/way
clean of the caches the previous stage left. Without the last part the stored value can be lost
with the line it lives in.

    scripts/apply-odin-sec-patch.py [--checkout DIR] [--check-only]
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

# The device repository, not the script's own directory: the build driver copies scripts/ into the
# build tree and runs them there.
ROOT = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])
# The Mu-Silicium revision the patch was generated against; a build on another revision must
# re-derive the patch rather than apply it blindly.
REVISION = 'f971025b5f4478425aa9ef30658102a2506e7f59'
PATCH = 'Resources/Patches/Sec-EntryArg.patch'
# The files the patch owns, so a diff over them is compared with the patch itself.
TARGETS = ('Silicon/Silicium/SiliciumPkg/Sec/AArch64/Helper.S',
           'Silicon/Silicium/SiliciumPkg/Sec/AArch64/ModuleEntryPoint.S',
           'Silicon/Silicium/SiliciumPkg/Sec/Sec.c',
           'Silicon/Silicium/SiliciumPkg/Sec/Sec.inf',
           'Silicon/Silicium/SiliciumPkg/SiliciumPkg.dec')

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--checkout', type=Path, help='Mu-Silicium checkout; defaults to $UNIXNU_UEFI')
parser.add_argument('--check-only', action='store_true',
                    help='report whether the patch applies without touching the tree')
args = parser.parse_args()


def git(checkout, *command, text=True):
    return subprocess.run(['git', '-C', str(checkout), *command], capture_output=True, text=text)


def patch_file(checkout):
    """The patch, preferring the copy installed in the checkout over the one authored in uefi-odin."""
    for candidate in (checkout / PATCH, ROOT.parent / 'uefi-odin' / PATCH):
        if candidate.is_file():
            return candidate
    sys.exit(f'{checkout / PATCH} missing: the firmware overlay must install {PATCH}')


def matches_patch(checkout, path):
    """Whether the working tree of the patched files is exactly what the patch describes."""
    diff = git(checkout, 'diff', '--', *TARGETS)
    if diff.returncode:
        print(f'git diff failed: {diff.stderr.strip()}')
        return False
    return diff.stdout == path.read_text()


checkout = args.checkout or Path(os.environ.get('UNIXNU_UEFI') or '')
if not (checkout / 'Silicon/Silicium/SiliciumPkg/Sec').is_dir():
    sys.exit(f'{checkout or "--checkout/UNIXNU_UEFI"} has no Silicon/Silicium/SiliciumPkg/Sec: '
             'this step needs the Mu-Silicium checkout the firmware builds from, not uefi-odin')
path = patch_file(checkout)

if git(checkout, 'apply', '--reverse', '--check', str(path)).returncode == 0:
    # Already applied, and nothing else has edited the files since.
    if not matches_patch(checkout, path):
        sys.exit(f'{checkout}: the patched SEC files differ from {PATCH}; reset them to '
                 f'{REVISION} plus this patch, or re-derive the patch')
    print(f'apply-odin-sec-patch: already applied in {checkout}')
    sys.exit(0)

check = git(checkout, 'apply', '--check', str(path))
if check.returncode:
    sys.exit(f'apply-odin-sec-patch: {PATCH} does not apply to {checkout} at '
             f'{git(checkout, "rev-parse", "HEAD").stdout.strip()} (authored against {REVISION}):\n'
             f'{check.stdout}{check.stderr}')

if args.check_only:
    print(f'apply-odin-sec-patch: {path.name} applies to {checkout}')
    sys.exit(0)

run = git(checkout, 'apply', str(path))
if run.returncode:
    sys.exit(f'apply-odin-sec-patch: git apply failed: {run.stderr.strip()}')
if not matches_patch(checkout, path):
    sys.exit('apply-odin-sec-patch: the tree does not equal the patch after applying it')

# The three anchors the driver's handoff depends on, checked in the source rather than trusted from
# the patch: without one of them the FD builds but UniXNURamDiskDxe still finds no HOB.
entry = (checkout / TARGETS[1]).read_text()
sec = (checkout / TARGETS[2]).read_text()
inf = (checkout / TARGETS[3]).read_text()
dec = (checkout / TARGETS[4]).read_text()
for what, ok in (('entry stores x0', 'str   x0, [x1]' in entry and 'ASM_PFX (gSecEntryArg0):' in entry),
                 ('SEC publishes the HOB', 'BuildGuidDataHob (&gSiliciumEntryArgHobGuid' in sec),
                 ('Sec.inf claims the GUID', 'gSiliciumEntryArgHobGuid' in inf.split('[Guids]')[1].split('[')[0]),
                 ('package declares the GUID', 'gSiliciumEntryArgHobGuid' in dec)):
    if not ok:
        sys.exit(f'apply-odin-sec-patch: {what} is missing after the apply')

print(f'apply-odin-sec-patch: {path.name} applied to {checkout} '
      f'({git(checkout, "rev-parse", "HEAD").stdout.strip()[:9]})')

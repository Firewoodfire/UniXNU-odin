#!/usr/bin/env python3
"""Install this board's firmware overlay into the Mu-Silicium checkout the build uses.

uefi-odin is the source of truth for odin's firmware files, but EDK II cannot read it as a checkout:
WORKSPACE must be a Mu-Silicium tree, whose layout puts some of those files outside any package
directory. Until now the mapping was a list of manual copies documented in three places, and a
machine that had never done them simply failed - with messages about missing files that did not name
this step as the cause. It is preflight entry one now, and it takes its manifest from the overlay's
own Git index, so a file added to uefi-odin ships without editing this script.

    overlay path                                          checkout path
    BootShim, Resources, Platforms/Xiaomi/odinPkg         same path
    ACPI/Platforms/Xiaomi/odin                            Silicium-ACPI/Platforms/Xiaomi/odin

Nothing else is touched: Binaries/odin belongs to scripts/import-odin-uefi.py (it is generated from
the vendor volume and never committed), and Silicon/Silicium belongs to apply-odin-sec-patch.py, which
runs later in the same list - so this step can never undo the SEC handoff.

    scripts/sync-odin-uefi.py [--overlay DIR] [--checkout DIR] [--check] [--self-test]

--check reports drift and changes nothing, which is what a review machine wants. --self-test runs the
same two paths against a temporary pair of trees and asserts the mapping, the whitelist and the
refusals, so a regression here is caught on the host instead of in a firmware build.
"""
import argparse
import contextlib
import io
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

# The device repository, not the script's own directory: the build driver copies scripts/ into the
# build tree and runs them there.
ROOT = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])

# What actually belongs in the checkout. The overlay repository also carries its own README,
# .gitignore and notes, and those are *not* installed - the checkout has its own, and overwriting a
# third-party repository's README with this board's is not what a sync step is for.
INSTALL = ('BootShim/', 'Resources/Configs/', 'Resources/Scripts/', 'Resources/Patches/',
           'Resources/MuPatches/', 'Platforms/Xiaomi/', 'ACPI/Platforms/')
PREFIX_MAP = (('ACPI/Platforms/', 'Silicium-ACPI/Platforms/'),)


def destination(name):
    for source_prefix, target_prefix in PREFIX_MAP:
        if name.startswith(source_prefix):
            return target_prefix + name[len(source_prefix):]
    return name


def sync(overlay, checkout, check):
    """Copy what the overlay tracks into the checkout; return (tracked, installed, current, drift)."""
    if not (overlay / 'Platforms/Xiaomi/odinPkg/odin.dsc').is_file():
        raise SystemExit(f"sync-odin-uefi: {overlay} is not odin's firmware overlay "
                         "(no Platforms/Xiaomi/odinPkg/odin.dsc)")
    if not (checkout / 'Silicon/Silicium/SiliciumPkg/Sec').is_dir():
        raise SystemExit(f'sync-odin-uefi: {checkout or "--checkout/UNIXNU_UEFI"} has no '
                         'Silicon/Silicium/SiliciumPkg/Sec: this step needs the Mu-Silicium checkout '
                         'the firmware builds from, not uefi-odin')

    listed = subprocess.run(['git', '-C', str(overlay), 'ls-files', '-z'], capture_output=True)
    if listed.returncode:
        raise SystemExit(f'sync-odin-uefi: cannot read {overlay} with git ls-files: '
                         f'{listed.stderr.decode().strip()}')
    files = [name for name in listed.stdout.decode().split('\0') if name.startswith(INSTALL)]
    if not files:
        raise SystemExit(f'sync-odin-uefi: {overlay} tracks no files to install')

    installed = current = 0
    drift = []
    for name in sorted(files):
        source = overlay / name
        target = checkout / destination(name)
        if not source.is_file():
            raise SystemExit(f'sync-odin-uefi: {overlay} lists {name} but the file is gone')
        if target.is_file() and target.read_bytes() == source.read_bytes():
            current += 1
            continue
        drift.append(destination(name))
        if check:
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
        installed += 1

    # Verify by re-reading, not by trusting the copy: a half-installed checkout builds, and the failure
    # then looks like a firmware bug rather than a missing file.
    if not check:
        for name in files:
            target = checkout / destination(name)
            if target.read_bytes() != (overlay / name).read_bytes():
                raise SystemExit(f'sync-odin-uefi: {target} does not match {overlay / name} '
                                 'after installing')
    return files, installed, current, drift


def report(files, installed, current, drift, checkout, check):
    if check:
        if drift:
            print(f'sync-odin-uefi: {len(drift)} of {len(files)} overlay files differ in {checkout}:')
            for name in drift[:20]:
                print(f'  {name}')
            if len(drift) > 20:
                print(f'  … {len(drift) - 20} more')
            return 1
        print(f'sync-odin-uefi: all {len(files)} overlay files installed in {checkout}')
        return 0
    print(f'sync-odin-uefi: {len(files)} overlay files in {checkout}, '
          f'{installed} installed, {current} already current')
    return 0


def self_test():
    """A throwaway overlay/checkout pair, so the mapping and the refusals are checked without a tree."""
    failures = []
    # report() prints what the operator sees; the assertions below only want its exit code.
    quiet = contextlib.redirect_stdout(io.StringIO())

    def check(label, condition, detail=''):
        if not condition:
            print(f'  FAIL {label}: {detail}')
            failures.append(label)

    overlay_files = {
        'BootShim/BootShim.S': b'// shim\n',
        'Resources/Configs/odin.toml': b'[board]\nmodel = "odin"\n',
        'Resources/Patches/Sec-EntryArg.patch': b'--- a\n+++ b\n',
        'Platforms/Xiaomi/odinPkg/odin.dsc': b'[Defines]\n',
        'Platforms/Xiaomi/odinPkg/Include/DXE.inc': b'INF X\n',
        'ACPI/Platforms/Xiaomi/odin/DSDT.aml': b'\x41\x43\x50\x41dsl\n',
        'README.md': b'# odin overlay notes\n',
        '.gitignore': b'/Binaries/\n',
    }

    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        overlay, checkout = work / 'uefi-odin', work / 'Mu-Silicium'
        for name, data in overlay_files.items():
            (overlay / name).parent.mkdir(parents=True, exist_ok=True)
            (overlay / name).write_bytes(data)
        subprocess.run(['git', 'init', '-q', str(overlay)], check=True, capture_output=True)
        subprocess.run(['git', '-C', str(overlay), 'add', '-A'], check=True, capture_output=True)
        (checkout / 'Silicon/Silicium/SiliciumPkg/Sec').mkdir(parents=True)
        (checkout / 'README.md').parent.mkdir(parents=True, exist_ok=True)
        (checkout / 'README.md').write_bytes(b'# Mu-Silicium\n')

        # A checkout that is not the firmware tree must be refused, not synced into.
        try:
            sync(overlay, overlay, False)
            refused = False
        except SystemExit as exc:
            refused = 'Silicon/Silicium/SiliciumPkg/Sec' in str(exc)
        check('refuses a checkout with no Silicon/Silicium SEC', refused)

        files, installed, current, drift = sync(overlay, checkout, True)
        check('manifest is the overlay git index filtered to the install prefixes',
              sorted(files) == sorted(k for k in overlay_files if k.startswith(INSTALL)),
              f'{sorted(files)}')
        check('--check lists every uninstalled file as drift', len(drift) == 6, str(drift))
        check('--check installs nothing', not (checkout / 'BootShim/BootShim.S').exists())
        with quiet:
            exited = report(files, installed, current, drift, checkout, True)
        check('--check exits 1 on drift', exited == 1, str(exited))

        files, installed, current, drift = sync(overlay, checkout, False)
        check('install copies six files', installed == 6, str(installed))
        check('ACPI/Platforms maps to Silicium-ACPI/Platforms',
              (checkout / 'Silicium-ACPI/Platforms/Xiaomi/odin/DSDT.aml').read_bytes()
              == overlay_files['ACPI/Platforms/Xiaomi/odin/DSDT.aml'])
        check('README.md and .gitignore are not installed',
              (checkout / 'README.md').read_bytes() == b'# Mu-Silicium\n'
              and not (checkout / '.gitignore').exists())

        again = sync(overlay, checkout, False)
        check('a second install is a no-op', again[1] == 0 and again[2] == 6, str(again[:3]))
        files, _, _, drift = sync(overlay, checkout, True)
        with quiet:
            exited = report(files, 0, 6, drift, checkout, True)
        check('--check is clean after installing', drift == [] and exited == 0, f'{drift} {exited}')

        # Drift has to be caught byte for byte, not by name or size.
        (checkout / 'Platforms/Xiaomi/odinPkg/Include/DXE.inc').write_bytes(b'INF X\n# local edit\n')
        files, _, _, drift = sync(overlay, checkout, True)
        check('an edited file is reported as drift', drift == ['Platforms/Xiaomi/odinPkg/Include/DXE.inc'],
              str(drift))
        sync(overlay, checkout, False)
        check('install repairs it', (checkout / 'Platforms/Xiaomi/odinPkg/Include/DXE.inc').read_bytes()
              == b'INF X\n')

        # A file added to the overlay ships without editing this script.
        added = overlay / 'Resources/MuPatches/Gic-Spurious.patch'
        added.parent.mkdir(parents=True, exist_ok=True)
        added.write_bytes(b'--- a\n+++ b\n')
        subprocess.run(['git', '-C', str(overlay), 'add', '-A'], check=True, capture_output=True)
        files, installed, _, _ = sync(overlay, checkout, False)
        check('a new overlay file is picked up from the index', installed == 1
              and (checkout / 'Resources/MuPatches/Gic-Spurious.patch').is_file(), str(installed))

    print(f'sync-odin-uefi self-test: {"FAILED " + ", ".join(failures) if failures else "all assertions passed"}')
    return 1 if failures else 0


parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument('--overlay', type=Path, help='uefi-odin checkout; defaults to ../uefi-odin')
parser.add_argument('--checkout', type=Path, help='Mu-Silicium checkout; defaults to $UNIXNU_UEFI')
parser.add_argument('--check', action='store_true', help='report drift without writing anything')
parser.add_argument('--self-test', action='store_true', help='run the assertions against temporary trees')
args = parser.parse_args()

if args.self_test:
    sys.exit(self_test())

overlay = args.overlay or ROOT.parent / 'uefi-odin'
checkout = args.checkout or Path(os.environ.get('UNIXNU_UEFI') or '')
files, installed, current, drift = sync(overlay, checkout, args.check)
sys.exit(report(files, installed, current, drift, checkout, args.check))

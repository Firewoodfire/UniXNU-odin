#!/usr/bin/env python3
"""Preflight for the odin firmware build (docs/porting/uefi-firmware.md#preflight).

Checks the board files, the firmware layout and the extracted vendor inputs before EDK II runs.
Exit status: 0 everything is in place, 1 a board file or a layout agreement is wrong, 2 the vendor
inputs are missing or differ from the pinned digests.

    scripts/check-odin-firmware.py            # uses $UNIXNU_UEFI, else ../uefi-odin

Nothing here flashes or writes to a device. The vendor inputs are produced by
scripts/import-odin-uefi.py and are never committed.
"""
import argparse
import hashlib
import json
import os
import re
import sys
import tomllib
from pathlib import Path

# The device repository, not the script's own directory: the build driver copies scripts/ into the
# build tree and runs them there, so the board's facts/, dts/ and proprietary-files.txt come from here.
ROOT = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])
# This unit's applied device tree: memory@80000000 reg = <0x0 0x80000000 0x0 0x39700000
# 0x0 0xc0000000 0x1 0xc0000000>, so DDR is 0x80000000..0xB9700000 and 0xC0000000..0x280000000
# with a hole in between (FACTS.md, measured 2026-11-05).
DRAM_RANGES = ((0x80000000, 0xB9700000), (0xC0000000, 0x280000000))
PAGE = 4096

failures: list[str] = []
refusals: list[str] = []


def check(condition, message):
    if not condition:
        failures.append(message)
        print(f'FAIL  {message}')


def refuse(condition, message):
    """A missing vendor input is a refusal (exit 2), not a broken board file (exit 1)."""
    if not condition:
        refusals.append(message)
        print(f'MISS  {message}')


def rows(memory_map):
    """Every {name, base, size} entry of the firmware memory map."""
    return [(name, int(base, 16), int(size, 16))
            for name, base, size in re.findall(r'\{\s*"([^"]+)",\s*(0x[0-9A-Fa-f]+),\s*(0x[0-9A-Fa-f]+)',
                                               memory_map.read_text())]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--uefi', type=Path, help='firmware checkout; $UNIXNU_UEFI or ../uefi-odin')
    args = parser.parse_args()

    uefi = args.uefi or Path(os.environ.get('UNIXNU_UEFI') or ROOT.parent / 'uefi-odin')
    package = uefi / 'Platforms/Xiaomi/odinPkg'
    print(f'check: firmware checkout {uefi}')

    config_path = uefi / 'Resources/Configs/odin.toml'
    if not config_path.is_file():
        print(f'FAIL  {config_path} missing: --uefi must be a Mu-Silicium checkout with the odin config')
        return 1
    config = tomllib.loads(config_path.read_text())
    fd = config.get('uefi_fd', {})
    base, size = fd.get('base'), fd.get('size')
    check(isinstance(base, int) and isinstance(size, int), 'odin.toml [uefi_fd] needs base and size')
    if not isinstance(base, int) or not isinstance(size, int):
        return 1
    check(base % PAGE == 0 and size % PAGE == 0, 'the firmware volume must be page aligned')
    check((uefi / 'BootShim/BootShim.S').is_file(), 'BootShim/BootShim.S is missing')
    check((package / 'odin.dsc').is_file(), 'the board DSC is missing')
    check((uefi / 'Resources/Scripts/mkbootimg.py').is_file(), 'Resources/Scripts/mkbootimg.py is missing')
    check((package / 'odin.fdf').is_file(), 'odin.fdf is missing')

    inside = any(start <= base and base + size <= end for start, end in DRAM_RANGES)
    check(inside, f'the firmware volume at {base:#x}+{size:#x} is not inside this unit\'s DDR ranges')

    memory_map = package / 'Library/MemoryMapLib/MemoryMapLib.c'
    if memory_map.is_file():
        entries = rows(memory_map)
        fd_rows = [entry for entry in entries if entry[0] == 'UEFI FD']
        check(bool(fd_rows), 'the memory map must publish the "UEFI FD" region the config names')
        if fd_rows:
            name, map_base, map_size = fd_rows[0]
            check((map_base, map_size) == (base, size),
                  f'odin.toml says {base:#x}+{size:#x} but MemoryMapLib publishes {map_base:#x}+{map_size:#x}')
        for other_name, other_base, other_size in entries:
            if other_name == 'UEFI FD':
                continue
            check(base + size <= other_base or other_base + other_size <= base,
                  f'the firmware volume overlaps the "{other_name}" region at {other_base:#x}')
    else:
        check(False, f'{memory_map} missing')

    for include in ('DXE.inc', 'APRIORI.inc'):
        text = (package / 'Include' / include).read_text()
        wanted = [line.strip()[4:].strip() for line in text.splitlines()
                  if line.strip().startswith('INF Binaries/odin')]
        for path in wanted:
            check((uefi / path).is_file(), f'{include} names {path}, which the checkout does not have')

    manifest_path = uefi / 'Binaries/odin/manifest.json'
    if not manifest_path.is_file():
        refuse(False, 'Binaries/odin is not generated; run '
                      'UNIXNU_UEFI=<checkout> python3 scripts/import-odin-uefi.py --image facts/xbl_a.img')
    else:
        manifest = json.loads(manifest_path.read_text())
        pinned = {}
        for line in (ROOT / 'proprietary-files.txt').read_text().splitlines():
            if '|' in line and not line.strip().startswith('#'):
                name, _, digest = line.strip().partition('|')
                pinned[Path(name).name] = digest
        source = pinned.get('xbl_a.img')
        recorded = manifest.get('source_sha256', '')
        check(source is None or source == recorded or recorded.startswith(source),
              f'the extracted volume came from a different image than proprietary-files.txt pins '
              f'({recorded[:12]}... vs {str(source)[:12]}...)')
        bad = [entry['inf'] for entry in manifest.get('modules', [])
               if not (uefi / 'Binaries/odin' / entry['inf']).is_file()
               or hashlib.sha256((uefi / 'Binaries/odin' / entry['inf'].replace('.inf', '.efi')).read_bytes()
                                 ).hexdigest() != entry['sha256']]
        check(not bad, f'{len(bad)} extracted module(s) do not match their recorded digest, e.g. {bad[:3]}')
        print(f'check: Binaries/odin carries {len(manifest.get("modules", []))} modules and '
              f'{len(manifest.get("raw_files", []))} raw files, source {recorded[:16]}...')
        for name in ('Panel_K8_42_02_0a_amoled_dsc_cmd.xml', 'uefipil.cfg', 'QcomChargerCfg.cfg',
                     'BATTERY.PROVISION', 'SecParti.cfg'):
            refuse((uefi / 'Binaries/odin/RawFiles' / name).is_file(), f'RawFiles/{name} missing')

    if failures:
        print(f'check-odin-firmware: {len(failures)} board file(s) wrong')
        return 1
    if refusals:
        print(f'check-odin-firmware: {len(refusals)} vendor input(s) missing')
        return 2
    print('check-odin-firmware: all checks passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())

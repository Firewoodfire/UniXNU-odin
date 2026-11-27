#!/usr/bin/env python3
"""Check the authored odin DSDT against this unit's own applied device tree."""
import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

# The device repository, not the script's own directory: the build driver copies scripts/ into the
# build tree and runs them there, so the board's facts/, dts/ and proprietary-files.txt come from here.
ROOT = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--uefi', type=Path, help='firmware checkout; defaults to UNIXNU_UEFI or ../uefi-odin')
parser.add_argument('--require', action='store_true',
                    help='treat an absent review input as a failure; the firmware preflight uses this')
args = parser.parse_args()
uefi = args.uefi or Path(os.environ.get('UNIXNU_UEFI') or ROOT.parent / 'uefi-odin')


def acpi_dir():
    """odin's authored table, preferring the copy installed into the firmware checkout.

    uefi-odin/ACPI is where the table is written; the build consumes it from the Silicium-ACPI
    submodule (ACPI/README.md: cp -R into Silicium-ACPI/Platforms/Xiaomi), so checking the
    installed copy first catches a stale overlay.
    """
    for candidate in (uefi / 'Silicium-ACPI/Platforms/Xiaomi/odin', uefi / 'ACPI/Platforms/Xiaomi/odin',
                      ROOT.parent / 'uefi-odin/ACPI/Platforms/Xiaomi/odin'):
        if (candidate / 'DSDT.asl').is_file():
            return candidate
    return uefi / 'ACPI/Platforms/Xiaomi/odin'


table_dir = acpi_dir()
source = table_dir / 'DSDT.asl'
committed = table_dir / 'DSDT.aml'
tree_path = ROOT / 'facts/odin-fdt.dts'
failures = []


def check(condition, message):
    if not condition:
        failures.append(message)
    return condition


def skip(reason):
    """A review input is absent. The committed table stays valid, so this is not a build failure."""
    if args.require:
        print(f'check-odin-dsdt: {reason}')
        raise SystemExit(2)
    print(f'check-odin-dsdt: skipped - {reason}')
    raise SystemExit(0)


if not source.is_file():
    print(f'check-odin-dsdt: {source} is missing (the authored table)')
    raise SystemExit(2)
if not tree_path.is_file():
    skip(f"this unit's applied device tree is not in {tree_path}; run scripts/collect-device-inputs.sh")
try:
    subprocess.run(['iasl', '-h'], capture_output=True, check=True)
except (OSError, subprocess.CalledProcessError):
    skip('iasl is not installed (brew install acpica)')

# --- the device tree: every (address, size) pair a node declares, and the SPI each node requests
tree = tree_path.read_text(errors='replace')
pairs = {}
for match in re.finditer(r'reg = <([^>]*)>', tree):
    words = [int(word, 16) for word in match.group(1).split()]
    for base, size in zip(words[0::2], words[1::2]):
        pairs.setdefault((base, size), 0)
        pairs[(base, size)] += 1
node_spis = {}
lines = tree.splitlines()
for index, line in enumerate(lines):
    node = re.match(r'\s*(?:[\w-]+:\s*)?([-\w,.]+)@([0-9a-f]+) \{', line)
    if not node:
        continue
    window = int(node.group(2), 16)
    own_reg = None
    for offset in range(index + 1, min(index + 26, len(lines))):
        if re.match(r'\s*(?:[\w-]+:\s*)?[-\w,.]+@[0-9a-f]+ \{', lines[offset]):
            break
        if own_reg is None:
            match = re.match(r'\s*reg = <([^>]*)>', lines[offset])
            if match:
                own_reg = int(match.group(1).split()[0], 16)
        interrupt = re.match(r'\s*interrupts = <0x00 (0x[0-9a-f]+) 0x[0-9a-f]+>', lines[offset])
        if interrupt:
            node_spis.setdefault(window, int(interrupt.group(1), 16))
            if own_reg is not None:
                node_spis.setdefault(own_reg, int(interrupt.group(1), 16))
            break
cpu_count = len(re.findall(r'device_type = "cpu"', tree))

# --- the authored source: devices, their windows and their interrupts
asl = source.read_text()
devices = []
for match in re.finditer(r'Device \((\w+)\)\s*\{(.*?)\n        \}', asl, re.S):
    name, body = match.group(1), match.group(2)
    hid = re.search(r'_HID, "([^"]+)"', body)
    windows = [(int(base, 16), int(size, 16))
               for base, size in re.findall(r'Memory32Fixed \(ReadWrite,\s*\n\s*(0x[0-9A-Fa-f]+),.*?\n\s*(0x[0-9A-Fa-f]+),', body)]
    irqs = [int(value, 16) for value in re.findall(r'^\s+(0x[0-9A-F]{8}),$', body, re.M)]
    devices.append({'name': name, 'hid': hid.group(1) if hid else None,
                    'windows': windows, 'irqs': irqs})

cpus = [device for device in devices if device['hid'] == 'ACPI0007']
peripherals = [device for device in devices if device['hid'] != 'ACPI0007']
check(len(cpus) == cpu_count, f'{len(cpus)} CPU devices against {cpu_count} cpu nodes in the tree')
known = {'QCOM24A5', 'QCOM1A09', 'QCOM1A16', 'QCOM1A8B', 'QCOM1A8C', 'QCOM1A36', 'QCOM1A0C'}
for device in peripherals:
    check(device['hid'] in known, f"{device['name']}: {device['hid']} is not a published SM8350 id")
    check(device['windows'], f"{device['name']}: declares no resource window")

# The one window the tree does not state as an address/size pair: the pin control block, which both
# published SM8350 tables declare one megabyte inside the pinctrl node, at the vendor driver's
# REG_BASE offset.
TLMM_PIN_BASE_OFFSET = 0x100000


def in_tree(base, size):
    if (base, size) in pairs:
        return True
    return any(node_base + TLMM_PIN_BASE_OFFSET == base and node_base + node_len >= base + size
               for (node_base, node_len) in pairs)


for device in peripherals:
    for base, size in device['windows']:
        check(in_tree(base, size), f"{device['name']}: {base:#010x}+{size:#x} is not a window this unit's tree declares")
    for irq in device['irqs']:
        node_spi = next((node_spis[window - offset]
                         for window, _ in device['windows'] for offset in (0, TLMM_PIN_BASE_OFFSET)
                         if window - offset in node_spis), None)
        check(node_spi is not None, f"{device['name']}: no device tree interrupt for window {device['windows'][0][0]:#010x}")
        if node_spi is not None:
            check(irq == node_spi + 32,
                  f"{device['name']}: interrupt {irq:#x} against tree SPI {node_spi:#x} plus the 32 SPI offset")

# --- the compiler is the arbiter of what a driver would read
with tempfile.TemporaryDirectory() as work:
    directory = Path(work)
    compiled = directory / 'DSDT.aml'
    import shutil
    shutil.copy(source, directory / 'DSDT.asl')
    result = subprocess.run(['iasl', '-sa', 'DSDT.asl'], cwd=directory, capture_output=True, text=True)
    if not check(result.returncode == 0 and '0 Errors, 0 Warnings' in result.stdout,
                 'iasl reported: ' + ' '.join(result.stdout.splitlines()[-4:])):
        print('check-odin-dsdt: ' + failures[-1])
        raise SystemExit(1)
    print('check: iasl compiles with 0 errors and 0 warnings, '
          f'{compiled.stat().st_size} bytes')
    blob = compiled.read_bytes()
    for device in peripherals:
        for base, size in device['windows']:
            descriptor = bytes([0x86, 0x09, 0x00, 0x01]) + struct.pack('<II', base, size)
            check(descriptor in blob, f"{device['name']}: {base:#010x} is absent from the compiled table")
    if committed.is_file():
        check(committed.read_bytes() == blob,
              f'{committed} differs from a fresh compile; regenerate it with iasl -sa DSDT.asl')
    else:
        print(f'check: note - {committed} is not in the checkout yet (iasl -sa DSDT.asl)')
    # A dumped, recompiled table must reproduce these bytes: that is the round trip a reviewer can audit.
    subprocess.run(['iasl', '-d', 'DSDT.aml'], cwd=directory, capture_output=True, check=True)
    round_trip = subprocess.run(['iasl', '-sa', 'DSDT.dsl'], cwd=directory, capture_output=True, text=True)
    check(round_trip.returncode == 0, 'the decompiled table does not recompile: '
          + ' '.join(round_trip.stdout.splitlines()[-3:]))
    if round_trip.returncode == 0:
        check((directory / 'DSDT.aml').read_bytes() == blob, 'the decompile and recompile round trip changes bytes')
        print('check: decompiling and recompiling reproduces the same table byte for byte')

print('check-odin-dsdt: ' + (f'{len(devices)} devices ({len(cpus)} CPUs, {len(peripherals)} peripherals), '
                             f'{sum(len(device["windows"]) for device in peripherals)} register windows and '
                             f'{sum(len(device["irqs"]) for device in peripherals)} interrupts verified against '
                             'this unit\'s tree'
                             if not failures else 'FAILED'))
for failure in failures:
    print('  ' + failure)
raise SystemExit(1 if failures else 0)

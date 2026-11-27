#!/usr/bin/env python3
"""Build the boot image's device tree where board.toml [bootimg] dtb points.

This is not a device tree this port writes. The vendor ABL scans the blob appended to the boot image
for an SoC-level tree, checks its qcom,msm-id against the chip, and then applies this board's dtbo
overlays onto it, so the file has to be the vendor's own base SoC tree:

  - a tree without qcom,msm-id is refused before the handoff: No match found for Soc Dtb type,
    Error: Appended Soc Device Tree blob not found (measured on unit 11b5d7c3, 2026-11-06);
  - a tree without a /__symbols__ node passes that check and then fails the overlay step:
    ApplyOverlay: ufdt apply overlay failed, Error: Dtb overlay failed (same unit, same day);
  - the base tree sliced out of this unit's vendor_boot satisfies both, and the boot reached
    Start EBS - ABL exited its own boot services and jumped into the firmware volume.

So this script slices the matching FDT out of a vendor_boot image. The blob stays out of Git: it
comes from the pinned official package (porting-inputs) or from this unit's own read-only dump in
the gitignored facts/. dts/odin.dts is still the source of the payload's hardware tree, which
unixnu/devicetree.py compiles separately from [device_tree]; the two are different artifacts.
"""
import json
import os
import struct
import sys
import tomllib
from pathlib import Path

ROOT = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])
board = tomllib.loads((ROOT / 'board.toml').read_text())
target = board.get('bootimg', {}).get('dtb')
spec = board.get('bootimg', {})

FDT_MAGIC = b'\xd0\x0d\xfe\xed'


def fail(message):
    print(f'build-odin-dtb: {message}')
    raise SystemExit(2)


def cstr(buffer, offset):
    end = buffer.index(b'\x00', offset)
    return buffer[offset:end].decode('utf-8', errors='replace')


def walk(blob):
    """Root-level properties and node names of one FDT, or None if the blob is not one."""
    if len(blob) < 40 or blob[:4] != FDT_MAGIC:
        return None
    totalsize, off_struct, off_strings = struct.unpack_from('>3I', blob, 4)
    if not (0 < totalsize <= len(blob)) or off_strings >= totalsize:
        return None
    position = off_struct
    depth = 0
    properties = {}
    names = set()
    while position + 4 <= totalsize:
        token, = struct.unpack_from('>I', blob, position)
        position += 4
        if token == 1:                                   # FDT_BEGIN_NODE
            name = cstr(blob, position)
            if depth == 1:
                names.add(name)                          # a child of the root, e.g. __symbols__
            position += (len(name) + 1 + 3) & ~3
            depth += 1
        elif token == 2:                                 # FDT_END_NODE
            depth -= 1
        elif token == 3:                                 # FDT_PROP
            length, name_offset = struct.unpack_from('>II', blob, position)
            position += 8
            name = cstr(blob, off_strings + name_offset)
            data = blob[position:position + length]
            position += (length + 3) & ~3
            if depth == 1:
                properties[name] = data
        elif token == 4:                                 # FDT_NOP
            continue
        elif token == 9:                                 # FDT_END
            break
        else:
            return None
    return properties, names


def identity(path):
    """The qcom,msm-id list this unit's own applied device tree carries, as packed bytes."""
    text = path.read_text()
    for line in text.splitlines():
        line = line.strip()
        if line.startswith('qcom,msm-id'):
            values = line.partition('=')[2].strip(' <>;').split()
            return struct.pack(f'>{len(values)}I', *[int(value, 0) for value in values])
    fail(f'{path} carries no qcom,msm-id, so the base tree cannot be selected')


def sources():
    candidates = []
    for value in spec.get('dtb_sources', []):
        prefix, separator, relative = value.partition(':')
        if separator and prefix == 'device':
            candidates.append(ROOT / relative)
        elif separator and prefix == 'cache':
            candidates.append(ROOT / '.cache/firmware/odin/porting-inputs' / relative)
        elif separator and prefix == 'soc':
            fail(f'[bootimg] dtb_sources does not accept the soc: prefix: {value}')
        else:
            candidates.append(Path(value) if Path(value).is_absolute() else ROOT / value)
    return candidates


if not target:
    fail('board.toml has no [bootimg] dtb')
if not spec.get('dtb_sources'):
    fail('board.toml has no [bootimg] dtb_sources')

identity_path = ROOT / spec.get('dtb_identity', 'facts/odin-fdt.dts')
if not identity_path.is_file():
    fail(f'{identity_path} is missing (this unit\'s applied device tree, the source of the chip id)')
wanted = identity(identity_path)

found = None
for path in sources():
    if path.is_file():
        found = path
        break
if found is None:
    fail('no vendor_boot image to slice the base device tree from; run the extract preflight '
         f'(official package) or dump the partition into facts/. Looked for: '
         + ', '.join(str(path) for path in sources()))

data = found.read_bytes()
matches = []
position = 0
while True:
    position = data.find(FDT_MAGIC, position + 1)
    if position < 0:
        break
    blob = data[position:position + max(40, struct.unpack_from('>I', data, position + 4)[0])]
    parsed = walk(blob)
    if parsed is None:
        continue
    properties, names = parsed
    if properties.get('qcom,msm-id') == wanted:
        matches.append((position, blob, properties, names))

selected = [(offset, blob, properties) for offset, blob, properties, names in matches
            if '__symbols__' in names]
if len(selected) != 1:
    detail = '; '.join(
        f'{hex(offset)} {properties.get("model", b"?")!r} symbols={"__symbols__" in names}'
        for offset, blob, properties, names in matches) or 'no blob with this chip id'
    fail(f'{found} holds {len(selected)} usable base trees, expected exactly one: {detail}')

offset, blob, properties = selected[0]
output = Path.cwd() / target
output.parent.mkdir(parents=True, exist_ok=True)
output.write_bytes(blob)
summary = {
    'source': str(found), 'blob_offset': hex(offset), 'bytes': len(blob),
    'model': properties.get('model', b'').decode('utf-8', errors='replace'),
    'symbols': True, 'msm_id': ' '.join(str(value) for value in struct.unpack(f'>{len(wanted) // 4}I', wanted)),
    'identity_from': str(identity_path),
}
(Path.cwd() / 'build/odin/odin-dtb.json').write_text(json.dumps(summary, indent=2) + '\n')
print(f"build-odin-dtb: {output} ({len(blob)} bytes) {summary['model']} at {hex(offset)} "
      f"of {found.name}, chip id {summary['msm_id']}")

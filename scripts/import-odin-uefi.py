#!/usr/bin/env python3
"""Generate Binaries/odin from this board's stock UEFI volume.

The vendor DXE drivers and the RawFiles panel/config descriptions are read from the firmware
already flashed on the device (or from the stock firmware archive once board.toml pins it). They
are never committed: the tree is written into the firmware checkout at $UNIXNU_UEFI/Binaries/odin
and every module keeps the GUID the vendor firmware gives it, so the FDF matches the stock volume.

    scripts/import-odin-uefi.py [--image facts/xbl_a.img]

Inputs are hashed before use and the extraction is cached under build/odin-uefi, so a rerun with
the same image reuses the dump instead of parsing the partition again.
"""
import argparse
import hashlib
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import zipfile
from pathlib import Path

# The device repository, not the script's own directory: the build driver copies scripts/ into the
# build tree and runs them there, so the board's facts/, dts/ and proprietary-files.txt come from here.
ROOT = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])
UEFI_URL = 'https://github.com/LongSoft/UEFITool/releases/download/A76/UEFIExtract_NE_A76_universal_mac.zip'
UEFI_SHA256 = 'f3c5ca9402df3c14b28242dcd04b527791a12c1c0bf3c1cbbb3d1a0445168ec5'
TYPES = {'DXE driver': 'DXE_DRIVER', 'UEFI application': 'UEFI_APPLICATION', 'Application': 'UEFI_APPLICATION',
         'DXE core': 'DXE_CORE', 'SEC core': 'SEC', 'PEI core': 'PEI_CORE', 'PEI module': 'PEIM',
         'Combined SMM/DXE': 'DXE_SMM_DRIVER'}
FV_GUID = bytes.fromhex('78e58c8c3d8a1c4f9935896185c32dd3')


def sha256(path):
    digest = hashlib.sha256()
    with path.open('rb') as handle:
        for block in iter(lambda: handle.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def find_image(explicit):
    candidates = [explicit] if explicit else []
    candidates += [ROOT / '.cache/firmware/odin/porting-inputs/xbl_a.img',
                   ROOT / '.cache/firmware/odin/porting-inputs/xbl.img',
                   ROOT / 'facts/xbl_a.img']
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return Path(candidate)
    raise SystemExit('import: no XBL image found; pass --image or dump /dev/block/by-name/xbl_a to facts/xbl_a.img')


def slice_volume(image):
    """Return the path of the firmware volume that carries the UEFI modules."""
    blob = image.read_bytes()
    index = blob.find(b'_FVH')
    if index < 0x28:
        raise SystemExit('import: no firmware volume header in the image')
    base = index - 0x28
    header = blob[base:base + 0x38]
    if header[16:32] != FV_GUID:
        raise SystemExit(f'import: volume at {base:#x} is not an EDK II FFS2 volume')
    length = struct.unpack_from('<Q', header, 0x20)[0]
    if base + length > len(blob):
        raise SystemExit('import: firmware volume extends past the image')
    out = ROOT / 'build/odin-uefi/uefi.fv'
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(blob[base:base + length])
    return out, base, length, sha256(image)


def extract_tool():
    tool = ROOT / 'build/tools/uefiextract/UEFIExtract'
    if tool.is_file():
        return tool
    import urllib.request
    with urllib.request.urlopen(UEFI_URL, timeout=120) as response:
        blob = response.read()
    if hashlib.sha256(blob).hexdigest() != UEFI_SHA256:
        raise SystemExit('import: UEFIExtract download differs from the pinned A76 build')
    tool.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(io.BytesIO(blob)) as archive:
        with tool.open('wb') as target:
            shutil.copyfileobj(archive.open('UEFIExtract'), target)
    tool.chmod(0o755)
    return tool


def fields(path):
    result = {}
    for line in path.read_text(errors='replace').splitlines():
        if ': ' in line:
            key, value = line.split(': ', 1)
            result.setdefault(key, value)
    return result


def put(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists() and path.read_bytes() != data:
        raise ValueError(f'Conflicting extracted output: {path}')
    path.write_bytes(data)


def collect(dump, output):
    modules, raw_files = [], []
    for info in sorted(dump.rglob('info.txt')):
        entry = fields(info)
        if entry.get('Type') != 'File':
            continue
        guid = entry.get('File GUID')
        subtype = entry.get('Subtype')
        if subtype not in TYPES and subtype != 'Freeform':
            continue
        ui = entry.get('Text') or guid
        sections = {}
        for child in info.parent.rglob('info.txt'):
            section = fields(child)
            if section.get('Type') != 'Section':
                continue
            body = child.with_name('body.bin')
            if body.exists() and section.get('Subtype') in ('PE32 image', 'TE image', 'DXE dependency', 'Raw'):
                if section['Subtype'] in sections:
                    raise ValueError(f'Duplicate section {section["Subtype"]} in {ui}')
                sections[section['Subtype']] = body.read_bytes()
        code_type = next((kind for kind in ('PE32 image', 'TE image') if kind in sections), None)
        if code_type:
            if subtype not in TYPES:
                continue
            code = sections[code_type]
            if code_type == 'PE32 image':
                pe_offset = struct.unpack_from('<I', code, 0x3C)[0]
                if code[pe_offset:pe_offset + 4] != b'PE\0\0':
                    raise ValueError(f'Invalid PE image: {ui}')
                machine = struct.unpack_from('<H', code, pe_offset + 4)[0]
            else:
                machine = struct.unpack_from('<H', code, 2)[0]
            if machine != 0xAA64:
                raise ValueError(f'Non-AArch64 module: {ui}')
            paths = re.findall(rb'[a-zA-Z/\\0-9_\-.]*\.dll\b', code)
            normalized = [path.decode().replace('\\', '/').split('/AARCH64/')[-1]
                          for path in paths if b'/AARCH64/' in path.replace(b'\\', b'/')]
            if normalized:
                parts = normalized[0].split('/')
                module, relative = parts[-3], Path(*parts[:-3])
            else:
                module, relative = ui.replace(' ', '_'), Path(ui.replace(' ', '_'))
            if relative.is_absolute() or '..' in relative.parts or '/' in module or '\\' in module:
                raise ValueError('Unexpected module build path')
            destination = output / relative
            put(destination / f'{module}.efi', code)
            depex = sections.get('DXE dependency')
            text = ('# Generated from this unit\'s stock odin UEFI; vendor bytes stay outside Git.\n'
                    '[Defines]\n  INF_VERSION = 0x0001001B\n'
                    f'  BASE_NAME = {module}\n  FILE_GUID = {guid}\n'
                    f'  MODULE_TYPE = {TYPES[subtype]}\n  VERSION_STRING = 1.0\n\n'
                    f'[Binaries.AARCH64]\n  {"PE32" if code_type == "PE32 image" else "TE"}|{module}.efi|*\n')
            if depex is not None:
                put(destination / f'{module}.depex', depex)
                text += f'  DXE_DEPEX|{module}.depex|*\n'
            put(destination / f'{module}.inf', text.encode())
            modules.append({'ui': ui, 'guid': guid, 'module_type': TYPES[subtype],
                            'inf': str(relative / f'{module}.inf'),
                            'sha256': hashlib.sha256(code).hexdigest(),
                            'depex_sha256': hashlib.sha256(depex).hexdigest() if depex is not None else None})
        elif subtype == 'Freeform' and 'Raw' in sections:
            relative = Path(ui.replace('\\', '/').replace(' ', '_'))
            if relative.is_absolute() or '..' in relative.parts:
                raise ValueError('Unexpected raw filename')
            put(output / 'RawFiles' / relative, sections['Raw'])
            raw_files.append({'file': str(relative), 'guid': guid,
                              'sha256': hashlib.sha256(sections['Raw']).hexdigest()})
    return modules, raw_files


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, help='stock XBL image; defaults to the porting-input cache')
    parser.add_argument('--refresh', action='store_true', help='re-run UEFIExtract even when the dump is cached')
    args = parser.parse_args()

    image = find_image(args.image)
    digest = sha256(image)
    volume, base, length, _ = slice_volume(image)
    print(f'import: {image} sha256 {digest}')
    print(f'import: firmware volume at {base:#x}, {length} bytes -> {volume}')

    tool = extract_tool()
    dump = volume.with_name(volume.name + '.dump')
    if args.refresh and dump.exists():
        shutil.rmtree(dump)
    if not dump.exists():
        subprocess.run([str(tool), str(volume), 'all'], check=True)

    output = ROOT / 'build/odin-uefi/Binaries/odin'
    if output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True)
    modules, raw_files = collect(dump, output)
    manifest = {'source': str(image), 'source_sha256': digest, 'volume_offset': base,
                'volume_bytes': length, 'modules': modules, 'raw_files': raw_files,
                'hardware_boot_demonstrated': False}
    (output / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(f'import: {len(modules)} AArch64 modules; {len(raw_files)} raw files')

    uefi = Path(os.environ.get('UNIXNU_UEFI') or ROOT.parent / 'uefi-odin')
    link = uefi / 'Binaries/odin'
    if link.is_dir() and (link / 'manifest.json').is_file() and (link / 'manifest.json').read_bytes() == (output / 'manifest.json').read_bytes():
        print(f'Binaries/odin already matches {output}')
    else:
        if link.exists() or link.is_symlink():
            print(f'{link} holds older content; regenerating')
            shutil.rmtree(link, ignore_errors=True)
            link.unlink(missing_ok=True) if link.is_file() else None
        link.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(output, link)
        print(f'Binaries/odin <- {output}')


if __name__ == '__main__':
    sys.exit(main())

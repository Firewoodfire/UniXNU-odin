"""The porting inputs this unit's own dump already provides, shared by the firmware scripts."""
import hashlib
import os
import re
from pathlib import Path

# The device repository, not the script's own directory: the build driver copies scripts/ into the
# build tree and runs them there, so the board's facts/, dts/ and proprietary-files.txt come from here.
ROOT = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])


def sha256_of(path):
    digest = hashlib.sha256()
    with path.open('rb') as source:
        while blob := source.read(4 * 1024 * 1024):
            digest.update(blob)
    return digest.hexdigest()


def pinned_inputs(root=ROOT):
    """(path, sha256) for every required proprietary-files.txt entry pinned with a full digest."""
    required = []
    for line in (root / 'proprietary-files.txt').read_text().splitlines():
        line = line.strip()
        if not line or line.startswith('#') or line.startswith('-') or '|' not in line:
            continue
        name, digest = (part.strip() for part in line.split('|', 1))
        if re.fullmatch(r'[0-9a-f]{64}', digest):
            required.append((root / 'facts' / name, digest))
    return required


def local_dump_complete(root=ROOT):
    """True when facts/ holds every archive input the board pins, at the pinned digest."""
    required = pinned_inputs(root)
    return bool(required) and all(path.is_file() and sha256_of(path) == digest
                                  for path, digest in required)

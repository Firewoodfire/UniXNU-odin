#!/usr/bin/env python3
"""Release interlock, not a generic validator: no odin post-MMU probe is qualified.

Keep the old command failing explicitly for packaging tools which used its exit
status. The 04:22 milestone is pre-MMU; use check-odin-entry-control.py for it.
See docs/21h461-entry-review.md before replacing this interlock.
"""
import argparse
import hashlib
from pathlib import Path


REJECTED = '031e68771ee54917b8dc1710ebc0978855cd7a8131851f44b3426e0a8352e430'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('kernel', type=Path)
    args = parser.parse_args()
    h = hashlib.sha256()
    try:
        with args.kernel.open('rb') as f:
            for chunk in iter(lambda: f.read(1024 * 1024), b''):
                h.update(chunk)
    except OSError as error:
        parser.exit(1, f'post-MMU: {error}\n')
    digest = h.hexdigest()
    if digest == REJECTED:
        parser.exit(1, f'post-MMU: REJECT {digest}: occupied L1[3] bypasses the framebuffer map; the writer is not gated\n')
    parser.exit(1, f'post-MMU: NOT QUALIFIED {digest}: no post-MMU image has passed review\n')


if __name__ == '__main__':
    main()

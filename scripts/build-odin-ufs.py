#!/usr/bin/env python3
"""Build odin's UFS driver archive against this board's own kernel compile record.

docs/porting/drivers.md #3 makes a board driver a device-repository thing - hardware sources under
package/, the recipe under scripts/, the command in [kernel] archives - and this is that recipe. It
follows the reference builder (scripts/build-arm-driver.py in the assembled tree) rather than
reinventing it: the same compile record, the same flag set, the same object audit, and the same
archive-then-naming convention, with three differences that a board driver needs.

  * The source is this repository's package/ufs/NativeUfs.cpp - ShengUfs@99d8bcd3 with the SM8550
    constants replaced by odin's (package/ufs/GccUfs.h). That directory is also what feeds.toml pins
    the catalog component ShengUfs at, so the assembled tree's drivers/ShengUfs is a link to it: the
    reference recipe and this one compile the same file, and neither can be given sheng's constants
    without the other noticing.
  * The SoC values come from package/ufs/GccUfs.h. The reference recipe picks a catalog entry out of
    components.toml; here the include path carries the board's own header instead, so a driver that
    silently kept sheng's 0x60 stream or sheng's AXI offset cannot be produced by this recipe.
  * The record is looked up in the tree that holds it. ROOT in the shared builder is the repository
    the script was copied from, and only the assembled device tree has build/xnu/ios-obj - which is
    why running the shared copy is what produced this project's earlier "the records do not exist".

Compiling the archive is not selecting the driver. The kernel force-loads it only when
CONFIG_XNU_NATIVE_UFS is set, and it is not, because an archive that has only ever compiled is not a
storage driver: the milestones in docs/porting/ufs.md go register access, DMA, command completion,
known-block reads, root, persistence, in that order.

    scripts/build-odin-ufs.py [--tree DIR] [--device DIR] [--clean]
"""
import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument('--tree', help='assembled device tree; defaults to $UNIXNU_TREE or the working directory')
parser.add_argument('--device', help='odin repository; defaults to $UNIXNU_DEVICE')
parser.add_argument('--clean', action='store_true', help='rebuild the object even if the archive exists')
args = parser.parse_args()


def find_tree():
    """The build tree is the one with the compile records, not the one the script was copied from.

    build_archives() runs this recipe with cwd set to the assembled tree, which is the normal case.
    The other shape is a person running it from the device repository, where the tree is reachable
    as UniXNU/out/<device>/<os>/<device>/tree - found by globbing rather than by hardcoding the OS
    profile, so it keeps working when odin moves to another build.
    """
    device = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])
    candidates = [args.tree, os.environ.get('UNIXNU_TREE'), Path.cwd(),
                  *sorted((device.parent / 'UniXNU' / 'out').glob(f'*/*/{device.name}/tree')),
                  *sorted((device.parent / 'UniXNU' / 'out').glob('*/*/*/tree'))]
    for candidate in candidates:
        if candidate and (Path(candidate) / 'build/xnu/ios-obj').is_dir():
            return Path(candidate)
    sys.exit('build-odin-ufs: no build/xnu/ios-obj under '
             f'{args.tree or os.environ.get("UNIXNU_TREE") or Path.cwd()} - run the kernel step first '
             '(./unixnu kernel assembles the tree and builds XNU from source, which is what writes the '
             'compile records this recipe reads)')


tree = find_tree()
device = Path(args.device or os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])
source_dir = device / 'package' / 'ufs'
source = source_dir / 'NativeUfs.cpp'
if not source.is_file():
    sys.exit(f'build-odin-ufs: {source} missing')

record_path = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
record = json.loads(record_path.read_text().strip().rstrip(','))

# The reference driver's own dependency contract, from build-arm-driver.py's NativeUfs branch: the
# verified-root header and the virtio block header are compile inputs, and the storage ABI headers
# come from the tree's storage-abi step.
for required in (tree / 'kits' / 'VerifiedRoot' / 'include' / 'verified_root.h',
                 tree / 'drivers' / 'VirtioMmioBlock',
                 tree / 'build' / 'storage-abi' / 'include'):
    if not required.exists():
        sys.exit(f'build-odin-ufs: {required} missing - select the component that provides it, or run '
                 './unixnu kernel, which builds these inputs before the archives')

sys.path.insert(0, str(tree / 'scripts'))
from kernel_target import ARCH, TRIPLE, check_object  # noqa: E402

out = tree / 'build' / 'odin-ufs'
out.mkdir(parents=True, exist_ok=True)
archive = out / 'libOdinUfs.a'
destination = out / 'OdinUfs.o'
if args.clean:
    archive.unlink(missing_ok=True)
    destination.unlink(missing_ok=True)

command = []
index = 0
arguments = record['arguments']
while index < len(arguments):
    value = arguments[index]
    if value == record['file']:
        command.append(str(source))
    elif value == '-o':
        command.extend(['-o', str(destination)])
        index += 1
    elif value == '-Xclang' and arguments[index + 1].startswith('-W'):
        index += 1
    elif not value.startswith('-W'):
        command.append(value)
    index += 1

command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
            '-Wno-unnecessary-virtual-specifier', '-I', str(tree / '.cache/xnu-work/osfmk'),
            '-I', str(tree / 'build/storage-abi/include'),
            '-I', str(tree / 'kits/VerifiedRoot/include'), '-I', str(tree / 'drivers/VirtioMmioBlock'),
            '-I', str(source_dir),
            '-DNATIVE_VERIFIED_BLOCK=1', '-DNATIVE_VERIFIED_BLOCK_MULTI_POLICY=1',
            '-mgeneral-regs-only']

(out / 'compile-command.json').write_text(json.dumps(command, indent=2) + '\n')
result = subprocess.run(command, cwd=record['directory'], stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT, text=True)
(out / 'compile.log').write_text(result.stdout)
if result.returncode:
    print(result.stdout[-3500:])
    sys.exit(f'build-odin-ufs: compile failed, full log in {out / "compile.log"}')

check_object(destination.read_bytes(), 'OdinUfs')
subprocess.run(['xcrun', 'ar', 'rcs', str(archive), str(destination)], check=True)

# Read the board values back out of what actually compiled, rather than trusting the header the
# recipe was pointed at: the class initializer and the bring-up entry must be defined, and the
# preprocessor must have seen odin's stream id and odin's AXI offset. A driver that kept sheng's 0x60
# or sheng's 0x77018 would build and audit exactly as well, which is the failure this stops.
symbols = subprocess.run(['xcrun', 'nm', '--defined-only', str(archive)], capture_output=True,
                         text=True).stdout
required_symbols = ('__ZN9NativeUfs10gMetaClassE', '__ZN9NativeUfs12adoptAndReadEj')
missing = [name for name in required_symbols if name not in symbols]
if missing:
    sys.exit(f'build-odin-ufs: archive does not define {", ".join(missing)}')

macro_command = [command[0], '-dM', '-E']
index = 1
while index < len(command):
    if command[index] in ('-I', '-D', '-include', '-isystem'):
        macro_command += [command[index], command[index + 1]]
        index += 2
        continue
    index += 1
macro_command.append(str(source))
macros = subprocess.run(macro_command, cwd=record['directory'], capture_output=True, text=True)
if macros.returncode:
    sys.exit(f'build-odin-ufs: macro dump failed: {macros.stderr[-1500:]}')
seen = dict(line.split()[1:3] for line in macros.stdout.splitlines()
            if line.startswith('#define') and len(line.split()) >= 3)
for name, value in (('NATIVE_UFS_STREAM', '0xE0u'), ('GCC_UFS_PHY_AXI_ENABLE', '0x77010u'),
                    ('GCC_UFS_PHY_AHB_ENABLE', '0x77018u'), ('UFS_HC_BASE', '0x01d84000ULL'),
                    ('UFS_PHY_BASE', '0x01d87000ULL'), ('GCC_UFS_MEM_PHY_GDSCR', '0u'),
                    ('GCC_UFS_PHY_PHY_AUX_ENABLE', '0u')):
    if seen.get(name) != value:
        sys.exit(f'build-odin-ufs: {name} expanded to {seen.get(name)!r}, expected {value!r} - '
                 'the driver did not compile against this board\'s GccUfs.h')

# This recipe no longer installs into the link slot. It used to, because the board driver was only
# reachable through this script and docs/porting/drivers.md step 4 warns that "an archive nothing
# links is a driver that is never in the kernel". That is now the pipeline's job rather than a
# second writer of the same path: ShengUfs is a selected component whose source feeds.toml pins to
# package/ufs, so kernel.archive_plan() runs the catalog recipe
# (build-arm-driver.py ShengUfs -> build/sheng-ufs/libShengUfs.a, the file
# build-xnu-4k-baseline.sh force-loads when CONFIG_XNU_NATIVE_UFS is set) on this very source. What
# this script adds over that is the board-value read-back above, so it stays as the standalone check
# - and both routes compile the same file, since the tree's drivers/ShengUfs is a link into
# package/ufs.

print(f'OdinUfs: -Werror build and {TRIPLE} object audit passed, '
      f'{archive.stat().st_size} bytes from {tree}')
print(f'  source {source}')
print(f'  record {record_path}')

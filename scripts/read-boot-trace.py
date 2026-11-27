#!/usr/bin/env python3
"""Boot odin once, read the trace back, and say what the run proved.

odin has no host-reachable console during bring-up: the debug UART its own device tree names
(qcom,qup_uart@98c000) is on internal pins rather than USB, and the panel cannot be seen from here.
Two things are readable instead, and both are files on the FAT volume the vendor UEFI logs to itself
(logfs, /dev/block/by-name/logfs, sda13):

  - UefiLogN.txt  - ABL's own console, one 64 KiB file per boot, rotated. This is what says whether
    the boot image was accepted at all, and its messages are already catalogued in FACTS.md.
  - UNIXNU.TXT    - our firmware's bring-up trace (Platforms/Xiaomi/odinPkg/Drivers/OdinBringupLog),
    which says how far DXE got, and now also reports the FDT handoff and the live memory map.

Reading that volume needs root, so `capture` expects an adb that is already rooted - the state this
unit reaches when boot_a holds a recovery. It writes nothing to any partition: the run is a one-shot
`fastboot boot` of an image you name, and the firmware ends it by itself (the 40 s tick budget resets
the board, the payload's kernel probe resets after six seconds of stages), which is what makes an
unattended round safe.

    scripts/read-boot-trace.py capture --image /tmp/odin-payload-v8.img [--serial 11b5d7c3]
    scripts/read-boot-trace.py parse <dir with UefiLog*.txt and/or UNIXNU.TXT>
    scripts/read-boot-trace.py --self-test
"""
import argparse
import os
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])
SERIAL = '11b5d7c3'          # this port's unit; the other one attached here is never touched
PRODUCT = 'odin'
LOGPART = '/dev/block/by-name/logfs'
MOUNT = '/dev/logfs'

# ABL's own verdicts, in the order a run reaches them. Each entry is (pattern, what it means).
ABL = [
    ('No match found for Soc Dtb type',
     'ABL refused the appended device tree: it is not a SoC tree (needs qcom,msm-id)'),
    ('Error: Appended Soc Device Tree blob not found',
     'no device tree after gzip(BootShim + FD) at all'),
    ('ApplyOverlay: ufdt apply overlay failed',
     'the base tree carries no /__symbols__, so the dtbo overlays cannot be applied'),
    ('Apply Overlay total time',
     'overlays applied - the vendor tree and our blob agree'),
    ('Start EBS',
     'ABL exited boot services: the firmware volume has control'),
]

# Our trace's stages, longest pattern first so t0 entries do not match a tick line.
STAGES = ('BeforeExitBootServices', 'ReadyToBoot', 'EndOfDxe', 'tick', 'entry')


def run(command, **kwargs):
    printable = [str(c) for c in command]
    print('+ ' + ' '.join(printable))
    return subprocess.run(printable, capture_output=True, text=True, **kwargs)


def require_unit(serial):
    """Refuse to act on anything but this board, in either state it can be in."""
    listing = subprocess.run(['fastboot', '-s', serial, 'getvar', 'product'],
                             capture_output=True, text=True)
    if PRODUCT not in listing.stdout + listing.stderr:
        sys.exit(f'{serial} does not answer as product:{PRODUCT} - refusing to boot an image into it. '
                 f'({listing.stdout.strip() or listing.stderr.strip() or "no such device in fastboot"})')


def wait_for(state, serial, seconds):
    """Poll for the device to reappear in `state` (fastboot or adb) after the run ends."""
    deadline = time.time() + seconds
    while time.time() < deadline:
        try:
            out = subprocess.run([state, 'devices'], capture_output=True, text=True).stdout
        except OSError as error:
            sys.exit(f'{state} not runnable: {error}')
        if serial in out:
            return True
        time.sleep(2)
    return False


def capture(args):
    image = Path(args.image)
    if not image.is_file():
        sys.exit(f'not a file: {image}')

    # Where this run's files will land, timestamped so a comparison across rounds stays possible.
    out = Path(args.output) if args.output else ROOT / 'facts' / 'boot-trace' / time.strftime('%Y%m%d-%H%M%S')
    in_fastboot = subprocess.run(['fastboot', 'devices'], capture_output=True, text=True).stdout
    if args.serial not in in_fastboot:
        sys.exit(f'{args.serial} is not in fastboot devices; put it there first (adb reboot bootloader). '
                 'Nothing has been run.')
    require_unit(args.serial)

    print(f'== one-shot boot of {image} ({image.stat().st_size} bytes); nothing is written to any partition')
    booted = run(['fastboot', '-s', args.serial, 'boot', image])
    print(booted.stdout + booted.stderr)
    if 'OKAY' not in booted.stdout + booted.stderr:
        sys.exit('fastboot boot was refused; the run never started, so there is nothing to read back')

    # The firmware ends its own run - the trace driver at its 40 s budget, the payload kernel probe at
    # its reset delay - and what comes next is boot_a: a recovery gives rooted adb, a held board gives
    # nothing at all until someone presses the power key.
    print(f'== waiting up to {args.wait} s for the unit to come back on its own')
    if wait_for('adb', args.serial, args.wait):
        where = 'adb'
    elif wait_for('fastboot', args.serial, 30):
        where = 'fastboot'
    else:
        sys.exit('the unit did not come back on its own and is not in fastboot: this is the held state '
                 'FACTS.md warns about, and only a 10-15 s power-key recovery clears it. '
                 'Read nothing, write nothing, tell the owner.')
    if where != 'adb':
        sys.exit('back in fastboot, so the run ended without booting anything on boot_a; the trace '
                 'volume needs a rooted Android to mount. Boot the recovery that boot_a holds, then '
                 'run `parse` against the pulled files - the trace of the run you just did is still '
                 'in that volume')

    print(f'== reading the trace volume back')
    read_volume(out, args.serial)
    report(out, args.serial)


def read_volume(out, serial):
    """Pull the trace volume with nothing written: measured 2026-11-06, stock recovery is uid=0 and
    mounts logfs read-only, so no partition has to be reflashed to read the instruments."""
    if not rooted(serial):
        print(f'== {serial} is in Android without root, which is what this ROM is; rebooting it into '
              'the recovery that is already installed (stock recovery runs adbd as uid=0)')
        run(['adb', '-s', serial, 'reboot', 'recovery'])
        if not wait_for('adb', serial, 180):
            sys.exit('the unit did not answer after rebooting into recovery; read nothing, wrote '
                     'nothing but that reboot')
        if not rooted(serial):
            sys.exit(f'{LOGPART} needs root and this recovery does not have it; nothing was read')
    mounted = run(['adb', '-s', serial, 'shell', f'mkdir -p {MOUNT}; mount -o ro {LOGPART} {MOUNT}'])
    if mounted.returncode:
        sys.exit(f'cannot mount {LOGPART} read-only: {mounted.stdout}{mounted.stderr}'
                 'nothing was read and nothing was written')
    out.mkdir(parents=True, exist_ok=True)
    pulled = 0
    listing = run(['adb', '-s', serial, 'shell', f'ls {MOUNT}'])
    names = listing.stdout.split()
    for name in ['UNIXNU.TXT'] + [f'UefiLog{i}.txt' for i in range(5)]:
        if name not in names:
            continue
        got = run(['adb', '-s', serial, 'pull', f'{MOUNT}/{name}', str(out / name)])
        pulled += 0 if got.returncode else 1
    run(['adb', '-s', serial, 'shell', f'umount {MOUNT}'])
    print(f'== {pulled} files in {out} (volume held: {" ".join(names) or "nothing"})')
    return out


def rooted(serial):
    who = run(['adb', '-s', serial, 'shell', 'id -u'])
    return who.returncode == 0 and who.stdout.strip() == '0'


def pull(args):
    """The log read on its own, for the case where the unit is already back and the run happened
    earlier - measured on this board, that is the common case at the start of a session."""
    if args.serial not in subprocess.run(['adb', 'devices'], capture_output=True,
                                         text=True).stdout:
        sys.exit(f'{args.serial} is not on adb; recovery with rooted adb is what this reads from '
                 '(fastboot cannot mount a filesystem). Nothing was read.')
    out = Path(args.output) if args.output else ROOT / 'facts' / 'boot-trace' / time.strftime('%Y%m%d-%H%M%S')
    require_unit(args.serial)
    read_volume(out, args.serial)
    return report(out, args.serial)


def newest_firmware_log(directory):
    """The trace file, then the newest ABL file that mentions our image's handoff."""
    trace = directory / 'UNIXNU.TXT'
    logs = sorted(directory.glob('UefiLog*.txt'), key=lambda p: p.stat().st_mtime, reverse=True)
    return (trace if trace.is_file() else None), logs


def classify_abl(text):
    hits = []
    for pattern, meaning in ABL:
        for line in text.splitlines():
            if pattern in line:
                hits.append((pattern, meaning, line.strip()))
                break
    return hits


def classify_trace(text):
    lines = [l for l in text.splitlines() if l.strip()]
    stages = {}
    for line in lines:
        for stage in STAGES:
            if re.search(rf'\b{stage}\b', line):
                stages[stage] = line.strip()
                break
    handoff = next((l for l in lines if 'fdt handoff' in l), None)
    memory = next((l for l in lines if 'memory map' in l), None)
    counts = re.findall(r'blockio=(\d+) fs=(\d+) gop=(\d+)', text)
    return lines, stages, handoff, memory, counts


def verdict(trace_lines, stages, handoff, abl_hits, trace_exists):
    """One sentence per observation, in the order a reader needs them."""
    said = []
    if not trace_exists:
        said.append('no UNIXNU.TXT: either the FD never dispatched OdinBringupLog or the storage stack '
                    'never mounted a volume - if ABL reached Start EBS, the stop is inside DXE')
    if abl_hits:
        said.append(f'ABL last said: {abl_hits[-1][2]}')
    if handoff is None and trace_exists:
        said.append('no fdt handoff line - this FD predates the handoff instrument; rebuild')
    elif handoff:
        said.append(f'handoff: {handoff}')
        if 'no entry HOB' in handoff:
            said.append('=> the SEC entry-arg patch did not travel with this build (preflight entry 7)')
        if 'is not a device tree' in handoff:
            said.append('=> x0 reached SEC but is not the applied DT; BootShim or ABL changed it')
        if 'map=FREE-MEMORY' in handoff:
            said.append('=> the payload sits in memory the DXE allocator owns: this run proves nothing '
                        'about the ramdisk, and a later allocation may have overwritten it')
        if 'OVERLAPS' in handoff:
            said.append('=> the ramdisk lies inside the firmware volume - BootShim overwrites it')
    if 'tick' in stages:
        said.append(f'last heartbeat: {stages["tick"]}')
    if 'ReadyToBoot' in stages:
        said.append('BDS reached ReadyToBoot - whatever failed did it after a boot option started')
    else:
        said.append('no ReadyToBoot line: the run never reached a boot option, so the payload was not '
                    'tried (the kernel stage probe reports itself by resetting, not by this file)')
    said.append('the kernel side is only observable through the stage probe: it shows on the panel and '
                'resets by itself; nothing in these two files speaks for XNU')
    return said


def report(directory, serial):
    trace_path, logs = newest_firmware_log(directory)
    print(f'== {directory} (unit {serial})')
    abl_hits, abl_text = [], ''
    for path in logs[:2]:
        text = path.read_text(errors='replace')
        found = classify_abl(text)
        if found:
            abl_hits, abl_text = found, text
        print(f'  {path.name}: {len(text)} bytes, {len(text.splitlines())} lines, '
              f'{sum(1 for p, _ in ABL if p in text)} of the catalogued ABL messages')
        for pattern, meaning, line in classify_abl(text):
            print(f'    {pattern}  ->  {meaning}')
            print(f'      | {line}')

    handoff = memory = None
    stages, lines, counts = {}, [], []
    if trace_path:
        lines, stages, handoff, memory, counts = classify_trace(trace_path.read_text(errors='replace'))
        print(f'  {trace_path.name}: {len(lines)} lines, stages seen: {", ".join(stages) or "none"}')
        if memory:
            print(f'    {memory}')
        if counts:
            print(f'    blockio/fs/gop went {"/".join(counts[0])} -> {"/".join(counts[-1])} '
                  f'over {len(counts)} observations')
    else:
        print('  UNIXNU.TXT absent')

    for line in verdict(lines, stages, handoff, abl_hits, trace_path is not None):
        print('  ' + line)
    return 0


SAMPLE_ABL = """Boot: LUN: 1
Loading Boot Image ...
No match found for Soc Dtb type
Error: Appended Soc Device Tree blob not found
ApplyOverlay: ufdt apply overlay failed
Apply Overlay total time: 2494 ms
Start EBS [10449]
"""

SAMPLE_TRACE = """odin bringup trace
built Nov  6 2026 04:52:11
fd=0x9fd00000+0x200000
t0 entry blockio=0 fs=0 gop=1 acpi=no smbios=no var=0
fdt handoff: dtb=0x88000000 size=476052 chosen=yes initrd=0xb0000000-0xb5000000 map=reserved fd=clear
memory map: 61 descriptors, 74 MiB free
t1 tick blockio=3 fs=1 gop=1 acpi=yes smbios=yes var=0
t2 EndOfDxe blockio=4 fs=2 gop=1 acpi=yes smbios=yes var=0
"""

SAMPLE_TRACE_NOHOB = """odin bringup trace
t0 entry blockio=0 fs=0 gop=1 acpi=no smbios=no var=0
fdt handoff: no entry HOB
t1 tick blockio=4 fs=1 gop=1 acpi=yes smbios=yes var=0
"""


def self_test():
    """The classifier is the part that can be wrong silently, so it is asserted here."""
    import tempfile
    failures = []

    def check(what, condition):
        if not condition:
            failures.append(what)

    hits = classify_abl(SAMPLE_ABL)
    check('ABL messages found', len(hits) == len(ABL))
    check('ABL order follows the run', hits[-1][0] == 'Start EBS')

    with tempfile.TemporaryDirectory() as name:
        directory = Path(name)
        (directory / 'UefiLog1.txt').write_text(SAMPLE_ABL)
        (directory / 'UNIXNU.TXT').write_text(SAMPLE_TRACE)
        os.utime(directory / 'UefiLog1.txt', None)
        trace, logs = newest_firmware_log(directory)
        check('trace located', trace and trace.name == 'UNIXNU.TXT')
        check('abl log newest first', logs[0].name == 'UefiLog1.txt')
        lines, stages, handoff, memory, counts = classify_trace(SAMPLE_TRACE)
        check('entry and tick and EndOfDxe', {'entry', 'tick', 'EndOfDxe'} <= set(stages))
        check('no ReadyToBoot claimed', 'ReadyToBoot' not in stages)
        check('handoff read', 'map=reserved' in handoff)
        check('counts paired', counts[-1] == ('4', '2', '1'))
        said = ' '.join(verdict(lines, stages, handoff, hits, True))
        check('the safe verdict does not alarm', 'FREE-MEMORY' not in said)
        check('the missing milestone is named', 'ReadyToBoot' in said)

        _, st2, h2, _, _ = classify_trace(SAMPLE_TRACE_NOHOB)
        said2 = ' '.join(verdict([], st2, h2, [], True))
        check('a missing HOB is blamed on the patch', 'preflight entry 7' in said2)

    print(f'read-boot-trace self-test: {"FAILED " + str(failures) if failures else "all checks passed"}')
    return 1 if failures else 0


parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument('--self-test', action='store_true', help='assert the classifiers on built-in samples')
sub = parser.add_subparsers(dest='step')
p_parse = sub.add_parser('parse', help='read a directory of pulled logs')
p_parse.add_argument('directory', type=Path)
p_pull = sub.add_parser('pull', help='read the trace volume from a rooted recovery, booting nothing')
p_pull.add_argument('--serial', default=SERIAL)
p_pull.add_argument('--output', type=Path)
p_capture = sub.add_parser('capture', help='boot one image and pull the logs back')
p_capture.add_argument('--image', required=True)
p_capture.add_argument('--serial', default=SERIAL)
p_capture.add_argument('--output', type=Path)
p_capture.add_argument('--wait', type=int, default=180)
args = parser.parse_args()

if args.self_test:
    sys.exit(self_test())
if args.step == 'parse':
    sys.exit(report(args.directory, SERIAL))
if args.step == 'pull':
    sys.exit(pull(args))
if args.step == 'capture':
    capture(args)
parser.print_help()

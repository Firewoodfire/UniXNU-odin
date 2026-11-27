#!/bin/sh
# Collect the inputs that only this unit can supply, and print the board.toml lines they fill.
# Reads only: no partition is written and nothing is flashed. Raw output goes to facts/, which is
# ignored by git; the derived numbers go into board.toml by hand.
#
#   scripts/collect-device-inputs.sh            # adb must see the odin unit
#
# A production build denies most of these files to the shell user, so run this from a recovery
# whose adbd is root (a one-shot `fastboot boot twrp.img`, nothing written) when the Android run
# reports that a node exists but its geometry is unreadable. Both modes were used on 2026-11-05.
#
# Exit status: 0 complete, 2 partial (device visible but a block node was not readable), 1 refused.
set -eu
repo=$(cd "$(dirname "$0")/.." && pwd)
facts=$repo/facts
mkdir -p "$facts"

say() { printf '%s\n' "$*"; }
die() { printf 'collect: %s\n' "$*" >&2; exit 1; }

command -v adb >/dev/null 2>&1 || die "adb is not installed"
adb devices | awk 'NR > 1 && $2 != "" {found = 1} END {exit !found}' || die "adb sees no device; connect odin over USB"

# Several Android units can be attached at once (a tablet next to the phone is common). Pick the
# one that reports odin, and only that one; ANDROID_SERIAL overrides the search when two odin
# units are somehow attached.
if [ -n "${ANDROID_SERIAL:-}" ]; then
    serial=$ANDROID_SERIAL
else
    serial=
    found=0
    for s in $(adb devices | awk 'NR > 1 && $2 != "" {print $1}'); do
        candidate=$(adb -s "$s" shell getprop ro.product.device 2>/dev/null | tr -d '\r')
        if [ "$candidate" = "odin" ]; then
            serial=$s
            found=$((found + 1))
        fi
    done
    [ "$found" -ne 0 ] || die "none of the attached devices reports product 'odin'; nothing collected"
    [ "$found" -eq 1 ] || die "more than one odin is attached; set ANDROID_SERIAL to choose"
fi

adb() { command adb -s "$serial" "$@"; }

# The only device this repository describes. A different product means a different GPT, DRAM size
# and panel; collecting it would write plausible numbers into the wrong board.
product=$(adb shell getprop ro.product.device 2>/dev/null | tr -d '\r')
[ "$product" = "odin" ] || die "connected device reports product '${product:-unknown}', not odin; nothing collected"

model=$(adb shell getprop ro.product.model | tr -d '\r')
sku=$(adb shell getprop ro.boot.hardware.sku | tr -d '\r')
release=$(adb shell getprop ro.build.version.release | tr -d '\r')
say "collect: ${model:-?} (${product}), sku '${sku}', Android ${release}"

sh_out() { adb shell "$1" 2>/dev/null | tr -d '\r' || true; }
save() { sh_out "$1" > "$facts/$2"; }

save 'cat /proc/cmdline' cmdline.txt
save 'cat /proc/meminfo' meminfo.txt
save 'cat /proc/iomem' iomem.txt
save 'cat /proc/partitions' partitions.txt
save 'ls -l /dev/block/by-name' by-name.txt
save 'cat /sys/class/scsi_device/*/device/vendor /sys/class/scsi_device/*/device/model /sys/class/scsi_device/*/device/rev' ufs-identity.txt
save 'cat /sys/firmware/devicetree/base/model' dt-model.txt
save 'cat /sys/firmware/devicetree/base/compatible' dt-compatible.txt
# The node is plain `memory` on this unit; older trees declare it as memory@80000000.
save 'for n in /sys/firmware/devicetree/base/memory /sys/firmware/devicetree/base/memory@*/reg; do [ -e "$n" ] && od -An -tx4 "$n"; done' dt-memory.txt
save 'dmesg' dmesg.txt

# The applied device tree is the strongest board evidence (panel timings included) and is binary,
# so it must bypass the shell's line ending translation. A denied read still prints an error on
# the device, so redirect it there and require the FDT magic before keeping the file.
if adb exec-out 'cat /sys/firmware/fdt 2>/dev/null' > "$facts/live.dtb" 2>/dev/null \
        && [ "$(od -An -tx1 -N 4 "$facts/live.dtb" 2>/dev/null | tr -d ' \n')" = "d00dfeed" ]; then
    say "collect: applied device tree -> facts/live.dtb ($(wc -c < "$facts/live.dtb") bytes)"
    if command -v dtc >/dev/null 2>&1; then
        dtc -I dtb -O dts "$facts/live.dtb" -o "$facts/live-dtb.dts" 2>/dev/null || true
        say "collect: decompiled -> facts/live-dtb.dts"
    fi
else
    rm -f "$facts/live.dtb"
fi

# userdata geometry. The symlink resolves to the block node; start/size are in 512-byte units and
# must both divide by eight for the 4096-byte LBA the ADT and userdata.py use.
status=0
link=$(sh_out 'readlink -f /dev/block/by-name/userdata')
if [ -z "$link" ]; then
    adb root >/dev/null 2>&1 || true
    sleep 1
    link=$(sh_out 'readlink -f /dev/block/by-name/userdata')
fi
if [ -z "$link" ]; then
    say "collect: cannot resolve /dev/block/by-name/userdata; run on a rooted build (adb root or su)"
    status=2
else
    node=${link##*/}
    start=$(sh_out "cat /sys/class/block/$node/start")
    size=$(sh_out "cat /sys/class/block/$node/size")
    disk=$(printf '%s\n' "$node" | sed 's/[0-9][0-9]*$//')
    [ "$disk" = "$node" ] && disk=$(printf '%s\n' "$node" | sed 's/-[0-9][0-9]*$//')
    lbs=$(sh_out "cat /sys/class/block/$disk/queue/logical_block_size")
    if [ -z "$start" ] || [ -z "$size" ]; then
        say "collect: $node exists but start/size are unreadable; rerun from a recovery whose adb is root"
        say "collect: (one-shot 'fastboot boot twrp.img' writes nothing), or from a rooted build"
        status=2
    else
        adb exec-out "dd if=/dev/block/$disk bs=4096 skip=1 count=33 2>/dev/null" > "$facts/gpt-primary.bin" 2>/dev/null || true
        first=$((start / 8))
        last=$(((start + size) / 8 - 1))
        {
            printf 'node %s\n' "$node"
            printf 'start_512 %s\n' "$start"
            printf 'size_512 %s\n' "$size"
            printf 'logical_block_size %s\n' "${lbs:-unknown}"
            printf 'first_lba %s\n' "$first"
            printf 'last_lba %s\n' "$last"
            printf 'lba_bytes 4096\n'
        } > "$facts/userdata-geometry.txt"
        say ""
        say "userdata        $node  start=$start size=$size (512-byte units, logical block ${lbs:-?})"
        if [ $((start % 8)) -ne 0 ] || [ $((size % 8)) -ne 0 ]; then
            say "WARNING: not aligned to 4096 bytes; do not copy these into board.toml"
        fi
        say ""
        say "board.toml:"
        say "[userdata]"
        say "first_lba = $first"
        say "last_lba = $last"
        say "lba_bytes = 4096"
    fi
fi

# The UEFI volume lives in xbl, not abl, on this board, and scripts/import-odin-uefi.py builds
# Binaries/odin from it. Read-only dumps; a partition is never written.
for partition in xbl_a abl_a; do
    if adb shell "test -e /dev/block/by-name/$partition" 2>/dev/null; then
        adb exec-out "dd if=/dev/block/by-name/$partition bs=1048576 2>/dev/null" > "$facts/$partition.img" 2>/dev/null || true
        if [ -s "$facts/$partition.img" ]; then
            say "collect: $partition -> facts/$partition.img ($(wc -c < "$facts/$partition.img") bytes)"
        else
            rm -f "$facts/$partition.img"
            say "collect: $partition unreadable from this shell; rerun from a recovery whose adb is root"
        fi
    fi
done

dram=$(sh_out 'grep MemTotal /proc/meminfo' | tr -s ' ')
node=$(sh_out 'for n in /sys/firmware/devicetree/base/memory /sys/firmware/devicetree/base/memory@*/reg; do [ -e "$n" ] && od -An -tx4 "$n"; done' | tr '\n' ' ')
say ""
say "DRAM            ${dram:-unreadable (MemTotal in /proc/meminfo)}"
say "memory node     ${node:-unreadable (/sys/firmware/devicetree/base/memory)}"
say "                (base and size as XBL passes them; MemTotal is after kernel reservations)"
say "meminfo, iomem, partitions, by-name, UFS identity, the device tree and the primary GPT are in facts/"
exit $status

#!/bin/sh
# Build and run every host suite in this package. Requires a C11 compiler, python3 and a UniXNU
# checkout next to this repository for the GENI SPI component sources.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
geni="$root/UniXNU/drivers/QcomGeniSpi"
out=${TMPDIR:-/tmp}
status=0

run() { name=$1; shift; printf '%-22s ' "$name"; if "$@"; then :; else status=1; printf 'FAILED\n'; fi; }

cc -std=c11 -Wall -Wextra -Werror -o "$out/odin-board-tests" "$here/OdinBoardTests.c"
cc -std=c11 -Wall -Wextra -Werror -I "$here" -I "$geni" -o "$out/odin-touch-bus-tests" \
   "$here/OdinTouchBus.c" "$here/OdinTouchBusTests.c" "$geni/GeniSpi.c"
cc -std=c11 -Wall -Wextra -Werror -o "$out/fts-protocol-tests" \
   "$here/FtsProtocol.c" "$here/FtsProtocolTests.c"
cc -std=c11 -Wall -Wextra -Werror -I "$here" -o "$out/otp-tests" \
   "$here/OdinTouchPipeline.c" "$here/FtsProtocol.c" "$here/OdinTouchReport.c" "$here/OdinTouchPipelineTests.c"
cc -std=c11 -Wall -Wextra -Werror -o "$out/bl-tests" \
   "$here/OdinDisplayBacklight.c" "$here/OdinDisplayBacklightTests.c"
cc -std=c11 -Wall -Wextra -Werror -o "$out/gpu-power-tests" \
   "$here/OdinGpuPowerBoard.c" "$here/OdinGpuPowerBoardTests.c"
cc -std=c11 -Wall -Wextra -Werror -o "$out/power-tests" \
   "$here/OdinPowerBoard.c" "$here/OdinPowerBoardTests.c"
cc -std=c11 -Wall -Wextra -Werror -o "$out/gpu-pm4-tests" "$here/OdinGpuPm4.c" "$here/OdinGpuPm4Tests.c"
cc -std=c11 -Wall -Wextra -Werror -I "$here" -o "$out/gpu-binding-tests" \
   "$here/OdinGpuBinding.c" "$here/OdinGpuBindingTests.c"
cc -std=c11 -Wall -Wextra -Werror -o "$out/ufs-transport-tests" \
   "$here/OdinUfsTransport.c" "$here/OdinUfsTransportTests.c"
cc -std=c11 -Wall -Wextra -Werror -o "$out/ufs-smmu-tests" \
   "$here/OdinUfsSmmu.c" "$here/OdinUfsSmmuTests.c"
cc -std=c11 -Wall -Wextra -Werror -include stdio.h -include string.h -I "$here" \
   -o "$out/ufs-gcc-tests" "$here/OdinUfsGccTests.c"
cc -std=c11 -Wall -Wextra -Werror -o "$out/odin-clock-tests" \
   "$here/OdinClocks.c" "$here/OdinClocksTests.c"
cc -std=c11 -Wall -Wextra -Werror -o "$out/otr-tests" \
   "$here/OdinTouchReport.c" "$here/OdinTouchReportTests.c" "$here/FtsProtocol.c"
cc -std=c11 -Wall -Wextra -Werror -include stdio.h -include string.h -o "$out/odr-tests" \
   "$here/OdinReservations.c" "$here/OdinReservationsTests.c"

run board-facts    "$out/odin-board-tests"
run touch-bus      "$out/odin-touch-bus-tests"
run fts-protocol   "$out/fts-protocol-tests"
run clocks         "$out/odin-clock-tests"
run reservations   "$out/odr-tests"
run touch-report   "$out/otr-tests"
run touch-pipeline "$out/otp-tests"
run display-bl     "$out/bl-tests"
run gpu-pm4        "$out/gpu-pm4-tests"
run gpu-binding    "$out/gpu-binding-tests"
run power-board    "$out/power-tests"
run gpu-power      "$out/gpu-power-tests"
run ufs-transport  "$out/ufs-transport-tests"
run ufs-smmu       "$out/ufs-smmu-tests"
run ufs-gcc        "$out/ufs-gcc-tests"
run boot-trace     python3 "$here/../scripts/read-boot-trace.py" --self-test
run uefi-sync      python3 "$here/../scripts/sync-odin-uefi.py" --self-test
exit $status

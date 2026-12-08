#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Logic test only: builds afp-timer natively for Linux against shim/shim.h inside a container
# (gcc), once as it is and once with the value off writes to 0x1645 changed to 0x00 (which the
# write guard must stop), and runs cases.sh there. It says nothing about QNX, about the real
# PM8941 or about the real SPMI server.
#
#   bb10/afp-timer/hosttest/build-and-run.sh        (no arguments; the Passport profile)
#
# Overrides: BB2DROID_BB10_IMAGE (default bb2droid-bb10-build; any Linux image with gcc works),
#            BB2DROID_AFPTIMER_HOSTTEST_WORK (default ../out/work/hosttest; receives the binaries
#            and hosttest-output.txt).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/.." && pwd)
profile=$(cd "$src/../.." && pwd)/devices/${DEVICE:-passport}/bb10
work=${BB2DROID_AFPTIMER_HOSTTEST_WORK:-$src/out/work/hosttest}
image=${BB2DROID_BB10_IMAGE:-bb2droid-bb10-build}
command -v docker >/dev/null 2>&1 || PATH=$PATH:/Applications/Docker.app/Contents/Resources/bin
mkdir -p "$work"
work=$(cd "$work" && pwd)
docker run --rm --network none --entrypoint /bin/sh -v "$src:/src:ro" -v "$src/../common:/common:ro" -v "$profile:/profile:ro" -v "$work:/t" "$image" -euc '
    cc() { gcc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-function -I /src/hosttest/shim -I /profile \
        -include /src/hosttest/shim/shim.h "$1" -o "$2"; }
    cc /src/afp-timer.c /t/afp-timer-linuxtest
    sed "s/: (uint8_t)(value & ~AFP_TIMER_ENABLE)) != 0) {/: (uint8_t)0x00) != 0) {/" /src/afp-timer.c > /tmp/afp-timer-badwrite.c
    ! cmp -s /src/afp-timer.c /tmp/afp-timer-badwrite.c || { echo "the bad-write mutation did not apply"; exit 1; }
    # the mutated copy keeps its "../common/toolio.h" include working
    mkdir -p /tmp/common /tmp/src && cp /common/*.h /tmp/common/ && cp /tmp/afp-timer-badwrite.c /tmp/src/afp-timer.c
    cc /tmp/src/afp-timer.c /t/afp-timer-badwrite
    sh /src/hosttest/cases.sh' 2>&1 | tee "$work/hosttest-output.txt"

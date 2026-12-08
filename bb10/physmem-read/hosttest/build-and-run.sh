#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Logic test only: builds physmem-read natively for Linux against shim/shim.h inside a container (gcc)
# and runs cases.sh there. It says nothing about QNX, about the real hardware registers or about
# the real PMIC server.
#
#   bb10/physmem-read/hosttest/build-and-run.sh        (no arguments)
#   DEVICE=passport bb10/physmem-read/hosttest/build-and-run.sh    the MSM8974 build: alloc, peek,
#                                                                  spmi and the PM8941's pmicwd
#
# Overrides: BB2DROID_BB10_IMAGE (default bb2droid-bb10-build; any Linux image with gcc works),
#            BB2DROID_PHYSMEM_HOSTTEST_WORK (default ../out/work/hosttest; receives the binary and
#            hosttest-output.txt).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/.." && pwd)
profile=$(cd "$src/../.." && pwd)/devices/${DEVICE:-classic}/bb10
work=${BB2DROID_PHYSMEM_HOSTTEST_WORK:-$src/out/work/hosttest}
image=${BB2DROID_BB10_IMAGE:-bb2droid-bb10-build}
command -v docker >/dev/null 2>&1 || PATH=$PATH:/Applications/Docker.app/Contents/Resources/bin
mkdir -p "$work"
work=$(cd "$work" && pwd)
docker run --rm --network none --entrypoint /bin/sh -e DEVICE="${DEVICE:-classic}" -v "$src:/src:ro" -v "$src/../common:/common:ro" -v "$profile:/profile:ro" -v "$work:/t" "$image" -euc '
    gcc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-function -I /src/hosttest/shim -I /profile \
        -include /src/hosttest/shim/shim.h /src/physmem-read.c -o /t/physmem-read-linuxtest
    sh /src/hosttest/cases.sh' 2>&1 | tee "$work/hosttest-output.txt"

#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Build the Linux 3.4.113 kernel for the BlackBerry Passport in Docker: a pinned commit of
# BBAndroids/android_kernel_blackberry_msm8974 plus the patch series in patches/. The image,
# the volume layout and the container script are the Classic's (kernel/msm8960): this script
# runs kernel/msm8960/container-build.sh with this folder as its /tool, so patches/ and
# initramfs/ are taken from here.
#
#   kernel/msm8974/build.sh [defconfig] [make targets...]
#   e.g.  build.sh                                  # passport_handoff_defconfig, zImage-dtb
#
# Environment:
#   JOBS            make -j value (default 4)
#   KERNEL_REPO     default https://github.com/BBAndroids/android_kernel_blackberry_msm8974
#   KERNEL_COMMIT   pinned base commit (default: a commit of the lineage-18.1 branch)
#   CONFIG_FRAGMENT configuration fragment in this folder merged after the defconfig, e.g.
#                   checkpoints.config (patch 0002's timing checkpoints)
#   OUT_NAME        name of the result and build directory (default: the defconfig name;
#                   give one when a fragment is merged)
#   CLEAN=1         delete that build directory and build from scratch
#   BB2DROID_KERNEL_VOLUME  Docker volume holding the kernel tree and the build directories
#                   (default bb2droid-kernel8974-src; not the Classic's, which holds another tree)
#   BB2DROID_KERNEL_IMAGE   Docker image to build in (default bb2droid-kernel-build; made from
#                   kernel/msm8960/Dockerfile when absent)
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
COMMON=$(cd "$HERE/../msm8960" && pwd)
DEFCONFIG=${1:-passport_handoff_defconfig}
[ $# -gt 0 ] && shift
TARGETS=${*:-zImage-dtb}

IMAGE=${BB2DROID_KERNEL_IMAGE:-bb2droid-kernel-build}
VOLUME=${BB2DROID_KERNEL_VOLUME:-bb2droid-kernel8974-src}
KERNEL_REPO=${KERNEL_REPO:-https://github.com/BBAndroids/android_kernel_blackberry_msm8974}
KERNEL_COMMIT=${KERNEL_COMMIT:-211f5a6b9687784f452f783bed1b982a930d197a}
JOBS=${JOBS:-4}
OUT_NAME=${OUT_NAME:-$DEFCONFIG}
OUT=$HERE/out/$OUT_NAME
LOG=$OUT/build.log

mkdir -p "$OUT"
command -v docker >/dev/null 2>&1 || PATH=$PATH:/Applications/Docker.app/Contents/Resources/bin
command -v docker >/dev/null 2>&1 || { echo "docker not found" >&2; exit 127; }
docker image inspect "$IMAGE" >/dev/null 2>&1 || docker build -t "$IMAGE" "$COMMON"
docker volume create "$VOLUME" >/dev/null

{
    echo "# kernel/msm8974 build.sh"
    echo "# start: $(date '+%Y-%m-%d %H:%M:%S %Z')"
    echo "# defconfig=$DEFCONFIG fragment=${CONFIG_FRAGMENT:-} out=$OUT_NAME targets=$TARGETS jobs=$JOBS"
    echo "# repo=$KERNEL_REPO commit=$KERNEL_COMMIT"
    echo "# image=$IMAGE ($(docker image inspect -f '{{.Id}}' "$IMAGE")) volume=$VOLUME"
    rc=0
    docker run --rm \
        -v "$VOLUME":/src \
        -v "$HERE":/tool:ro \
        -v "$COMMON/container-build.sh":/common/container-build.sh:ro \
        -v "$OUT":/out \
        -e KERNEL_REPO="$KERNEL_REPO" \
        -e KERNEL_COMMIT="$KERNEL_COMMIT" \
        -e DEFCONFIG="$DEFCONFIG" \
        -e OUT_NAME="$OUT_NAME" \
        -e TARGETS="$TARGETS" \
        -e JOBS="$JOBS" \
        -e CLEAN="${CLEAN:-0}" \
        -e CONFIG_FRAGMENT="${CONFIG_FRAGMENT:-}" \
        -e PATCHES=1 \
        -e INIT_SRC=passport-init.c \
        "$IMAGE" sh /common/container-build.sh || rc=$?
    echo "# end: $(date '+%Y-%m-%d %H:%M:%S %Z') exit $rc"
    exit $rc
} 2>&1 | tee "$LOG"

[ -f "$OUT/zImage-dtb" ] && (cd "$OUT" && sha256sum zImage-dtb && ls -l zImage-dtb)

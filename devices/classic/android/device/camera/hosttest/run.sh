#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of the torch-only camera HAL camera.q20 (../):
#   1. test_camera.py: the static configuration (the camera's characteristics in camera.c, the versions and return
#      values of the module, the node path, the init script, the SELinux files, the VINTF fragment, the feature file,
#      the property and the build switches). Python only.
#   2. test_torch.c: the torch unit (../torch.c) against a fake kernel (switch-on confirmed late, refused, a failed
#      write, the kernel switching the torch off, no reads while off, reports from the report thread only), and the
#      node I/O (../torch_node.c) against files in a scratch folder. Built for the computer with the stand-in log
#      header of stub/.
# No phone, no Android source tree.
#
#   devices/classic/android/device/camera/hosttest/run.sh [case ...]   (cases of test_torch.c; all when none is named)
#
# Part 2 needs Linux and a C compiler (CC, default cc). Elsewhere it runs itself in a container of the image
# BB2DROID_CAMERA_TEST_IMAGE (default bb2droid-kernel-build, kernel/msm8960/Dockerfile; any Linux image with gcc does);
# BB2DROID_CAMERA_TEST_NAME names the container. Output: one line per case and "CAMERA-HOSTTEST pass=N fail=M" per
# binary; the exit status is 0 when every case passed.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
hal=$(dirname "$here")

if [ "${BB2DROID_CAMERA_TEST_INNER:-}" != 1 ]; then
    python3 -B -I "$here/test_camera.py"
fi

if [ "$(uname -s)" != Linux ]; then
    command -v docker >/dev/null 2>&1 || PATH=$PATH:/Applications/Docker.app/Contents/Resources/bin
    command -v docker >/dev/null 2>&1 || { echo "camera host test: part 2 needs Linux, or Docker to run in a Linux container" >&2; exit 2; }
    exec docker run --rm --name "${BB2DROID_CAMERA_TEST_NAME:-bb2droid-camera-hosttest-$$}" -e BB2DROID_CAMERA_TEST_INNER=1 \
        -v "$hal":/hal:ro "${BB2DROID_CAMERA_TEST_IMAGE:-bb2droid-kernel-build}" sh /hal/hosttest/run.sh "$@"
fi

work=$(mktemp -d /tmp/b2d-camera-XXXXXX)
trap 'rm -rf "$work"' EXIT INT TERM
flags="-std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-parameter -pthread -I$here/stub -I$hal -DQ20_TEST_ROOT=\"$work/root\""
# shellcheck disable=SC2086 # flags is a list of words
"${CC:-cc}" $flags -o "$work/test_torch" "$hal/torch.c" "$here/test_torch.c"
# shellcheck disable=SC2086
"${CC:-cc}" $flags -DQ20_TEST_NODE_IO -o "$work/test_torch_node" "$hal/torch_node.c" "$here/test_torch.c"
status=0
"$work/test_torch" "$@" || status=1
if [ $# = 0 ]; then
    "$work/test_torch_node" || status=1
fi
exit $status

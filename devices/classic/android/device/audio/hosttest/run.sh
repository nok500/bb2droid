#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Host test of the audio configuration of the CAF audio HAL (Q20_AUDIO_HAL=caf): mixer_paths.xml,
# audio_platform_info.xml and primary_audio_policy_configuration.xml against the controls of the sound
# card q20-classic-snd (q20-classic-snd-controls.txt), the gain caps, and the build switches and patch
# that go with them. test_audio.py says what each part checks. Needs python3 only: no container, no
# source tree, no phone.
#
#   devices/classic/android/device/audio/hosttest/run.sh [unittest arguments, e.g. -k MixerPaths]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
exec python3 -B -I "$here/test_audio.py" "$@"

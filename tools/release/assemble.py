#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Assembles a release folder for the installer (installer/bb2droid) from finished build outputs.

    tools/release/assemble.py --flavour dev|standard --version ID --out FOLDER \\
        --kernel DIR --ramdisk FILE --system FILE --vendor FILE [--build-record FILE] \\
        [--boot-config JSON] [--input ROLE=PATH ...] [--without-autostart-hook] \\
        [--platform-cert FILE] [--xz] [--work FOLDER] [--accept-stale-builtin-init]

It builds no program and no image. It takes what the builds left, checks it, makes the two things
that exist only per release (the ramdisk for the boot bundle, and the boot bundle), and writes a
folder with every file the installer places plus the release.json that installer/lib/release.py
reads. What each flavour is (boot configuration, ramdisk, signing, forbidden files and command-line
switches) comes from devices/classic/android/flavours.json, the same definition the Android build
uses (android/build/flavour.py). The finished folder is read back with that module before it gets its name; a folder that
the installer would refuse is never left behind. Runs on the computer; nothing here contacts a
phone. Python 3.8 or later, standard library only; the bundle is made by
bb10/loader/make-boot-bundle.sh (sh, python3, shasum, cksum).

Inputs
  --kernel DIR       output folder of kernel/msm8960/build.sh: zImage, build-info.txt, kernel.config
  --ramdisk FILE     ramdisk.img of the Android build (not yet passed through mk-q20-ramdisk.py)
  --system FILE      system.img of the Android build (raw ext4, not sparse)
  --vendor FILE      vendor.img of the Android build (raw ext4, not sparse)
  --build-record FILE  bb2droid-build.json that android/build/build.sh wrote next to the images
                     (android/build/export.sh copies both out of the build volume). Required for
                     standard; for dev it is checked when given
  --boot-config JSON boot configuration (default: boot_config of the flavour in flavours.json:
                     devices/classic/boot/development.json for dev, default.json for standard)
  --input ROLE=PATH  another file for one of the roles below (default in brackets, from the
                     repository this script is in)
        sha256-file       [bb10/boot-chooser/out/sha256-file]
        handoff-loader    [bb10/loader/out/handoff-loader]
        pmem-object       [bb10/preserved-memory/out/pmem-object]
        tzwdt-state       [bb10/tz-watchdog-state/out/tzwdt-state]
        physmem-read      [bb10/physmem-read/out/physmem-read]
        boot-chooser.bar  [bb10/boot-chooser-app/out/boot-chooser.bar]
        autostart-hook    [bb10/autostart-hook/out/libslog2.so.1]   (left out with --without-autostart-hook)
        boot-chooser.sh, start.sh, settings.example   [bb10/boot-chooser/<name>]
  --platform-cert FILE  the certificate (PEM or DER) the Android images are signed with. Without
                     it the certificate is read from the SELinux policy file in the system image
                     (the signer of seinfo "platform"); with it the two must agree.
  --xz               store system.img and vendor.img xz-compressed (slow; for publishing)
  --work FOLDER      intermediates (default tools/release/out/work/<version>-<flavour>)
  --accept-stale-builtin-init
                     dev only: take a kernel whose built-in test ramdisk was made from another
                     /init than kernel/msm8960/initramfs/test/init is now. That /init runs only
                     when a bundle carries no ramdisk; a release bundle always carries one, which
                     the kernel unpacks over it. The fact is recorded in release-info.txt.

Output: FOLDER (must not exist yet) with one file per role, release.json, release-info.txt (what
went in: hashes, kernel record, command line; no path of this computer) and, when the kernel has
the GPU microcode built in, LICENSE.qcom and NOTICE.qcom. One folder holds one flavour.

The same inputs give the same bytes. Nothing is taken from the clock. When SOURCE_DATE_EPOCH is
set, it is recorded in release-info.txt and becomes the modification time of every file. (With
--xz the bytes also depend on the liblzma of the Python that runs this.)

What is checked. Any failure refuses the whole release (exit status 3) and leaves no folder.

  both flavours
    - every input is there; each BB10 program, the app package and the payload template equal
      the .sha256 file their build wrote next to them; the BB10 programs are 32-bit ARM ELF files
    - the app package names org.bb2droid.bootchooser and a package id of the form the installer
      accepts
    - settings.example has armed=0 (a new installation starts in rehearsal mode) and names the
      two preserved-memory addresses the bundle is made for
    - the kernel: zImage equals zImage_sha256 of build-info.txt; build-info.txt names the pinned
      base commit and the hash of kernel/msm8960/patches as it is in this repository (so the
      image was built from this series); the configuration is one of the q20_android ones;
      where build-info.txt records the busybox and the /init of a built-in test ramdisk, they
      are the ones of this repository (see --accept-stale-builtin-init)
    - the ramdisk holds /init and /fstab.classic, and that file equals the one in the device tree
    - the finished bundle, read back: the kernel segment differs from the built zImage in at
      most the two breadcrumb address words, the command line carries the addresses of
      settings.example, the ramdisk segment is the ramdisk made here
    - the images: the platform certificate can be determined; the flavour property of the images
      (ro.vendor.q20.flavour in /vendor/build.prop), when present, names this flavour
    - images with the Bluetooth HAL (ro.vendor.q20.bluetooth=1 in /vendor/build.prop, or the HAL
      service in the build record's file lists) come with q20_bt=on as the last q20_bt= word of
      the command line in the bundle: without it the kernel registers no Bluetooth UART, and the
      stack restarts at every switch-on until the framework gives up
    - images with the CAF audio HAL (audio.primary.msm8960.so named in the vendor image's bytes, or listed in
      the build record) come with q20_audio=play (or play,<options>) as the last q20_audio= word and a
      q20_audio_amp=<tlmm|pm>:<pin>[,low] word: without the first the kernel registers no sound card, the
      HAL does not open and the audio policy has no primary output; without the second nothing switches the
      speaker amplifier on (make-atags.py already refuses those words for a kernel without
      CONFIG_Q20_AUDIO_PLAY)
    - with a build record: it is for this flavour; it names system.img, vendor.img and the input
      ramdisk with the SHA-256 they have; its platform certificate is the images'; the switches
      the flavour fixes have those values; files the flavour forbids are not in its file lists
    - the folder is accepted by installer/lib/release.py for its flavour
  standard only
    - no word of the command line in the bundle matches a forbidden_command_line pattern of the
      flavour (root shell on the USB port, logcat or touch positions in the kernel log, no
      watchdog deadline)
    - the ramdisk in the bundle is not a debug ramdisk (no /force_debuggable, /adb_debug.prop,
      /userdebug_plat_sepolicy.cil)
    - system.img and vendor.img are raw ext4 images, so that the searches of their bytes for the
      flavour property and the platform signer above see the files as they are
    - the images say they are the standard flavour, and ro.build.tags is not test-keys
    - the platform certificate is none of the public AOSP test certificates
    - a build record is given; it says the images were signed from a key folder that holds none of
      the AOSP test certificates; no app is signed with a key of the AOSP test folder; the device
      tree it was built from is the one of this repository
    - no BlackBerry Wi-Fi or Bluetooth file and no GPU microcode a225p5_pm4.fw: the build record says
      Q20_FIRMWARE_IN_IMAGE=false (a fixed switch) and its file lists name none of the five
      (forbidden_files); an installed phone gets them from its own BB10, copied by the installer
      into the card's firmware area
    - the kernel configuration meets the flavour's kernel_config rules (no /dev/mem, no built-in
      ramdisk, no input event log, no tmpfs user attributes, restricted dmesg, no codec probe, and
      as GPU microcode exactly a225_pm4.fw and a225_pfp.fw built in: not a225p5_pm4.fw, which no
      licence lets anyone pass on and which the phone has itself) and was built without a
      configuration fragment
  recorded, not refused: files that must not be published (BlackBerry Wi-Fi and Bluetooth
  firmware and the GPU microcode a225p5_pm4.fw in a dev build made with
  Q20_FIRMWARE_IN_IMAGE=true, Google apps; not_for_publication
  in flavours.json), apps signed with keys of their own source folder rather than the key folder,
  the build type, the licence of the GPU microcode inside the kernel (a dev kernel that holds
  a225p5_pm4.fw gets a NOTE: do not publish), whether the images have the Bluetooth HAL or the CAF audio HAL, whether
  they hold the hardware test app (its module name Q20HwTest in the image bytes; every image of
  either flavour carries it, and a release has no separate file of it).
"""
import argparse
import gzip
import hashlib
import importlib.util
import io
import json
import lzma
import os
import re
import shutil
import ssl
import struct
import subprocess
import sys
import zipfile

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, 'installer'))
sys.path.insert(0, os.path.join(ROOT, 'android', 'build'))
from lib import release as releaselib  # noqa: E402
from lib.transport import Refusal  # noqa: E402
import flavour as flavourlib  # noqa: E402

# Another definition than devices/classic/android/flavours.json of the repository (host test only).
DEFINITION_PATH = None
TOOLS = ('sha256-file', 'handoff-loader', 'pmem-object', 'tzwdt-state', 'physmem-read')
DEFAULTS = {
    'sha256-file': 'bb10/boot-chooser/out/sha256-file',
    'handoff-loader': 'bb10/loader/out/handoff-loader',
    'pmem-object': 'bb10/preserved-memory/out/pmem-object',
    'tzwdt-state': 'bb10/tz-watchdog-state/out/tzwdt-state',
    'physmem-read': 'bb10/physmem-read/out/physmem-read',
    'boot-chooser.sh': 'bb10/boot-chooser/boot-chooser.sh',
    'start.sh': 'bb10/boot-chooser/start.sh',
    'settings.example': 'bb10/boot-chooser/settings.example',
    'boot-chooser.bar': 'bb10/boot-chooser-app/out/boot-chooser.bar',
    'autostart-hook': 'bb10/autostart-hook/out/libslog2.so.1',
}
# The name each role gets in the release folder.
NAMES = {'autostart-hook': 'libslog2.so.1'}
VERSION = re.compile(r'[0-9]{1,4}(\.[0-9]{1,4}){1,2}(-[a-z][a-z0-9]{0,11})?\Z')
PACKAGE_ID = re.compile(r'testDev_[A-Za-z0-9_]{1,40}\Z')
KERNEL_AT, ATAGS_AT = 0x92000000, 0x90000100
DEBUG_RAMDISK_FILES = ('force_debuggable', 'adb_debug.prop', 'userdebug_plat_sepolicy.cil')
HWTEST_MODULE = b'Q20HwTest'
SIGNER = re.compile(rb'<signer signature="([0-9a-f]{200,8000})"\s*>\s*<seinfo value="platform"')
# Properties read from the image bytes (build.prop files are plain text in a raw ext4 image). The
# flavour properties of flavours.json are added at run time.
PROPERTY_VALUE = rb'=([A-Za-z0-9._-]{1,64})\n'
# The vendor image's mark that it has the Bluetooth HAL (bluetooth/bluetooth.prop of the device tree),
# and the HAL service as the build record lists it. Either means: the command line needs q20_bt=on.
BLUETOOTH_PROPERTY = 'ro.vendor.q20.bluetooth'
BLUETOOTH_HAL_FILES = ('/vendor/bin/hw/android.hardware.bluetooth@1.0-service',)
READ_PROPERTIES = ('ro.build.type', 'ro.build.tags', BLUETOOTH_PROPERTY)
# The CAF audio HAL (Q20_AUDIO_HAL=caf in the device tree, the dev flavour's default), as the build record lists it and
# as its name stands in the vendor image (directory entry, soname). Either means: the command line needs the kernel's
# sound card (q20_audio=play) and the speaker amplifier's pin (q20_audio_amp=).
AUDIO_HAL_FILE = '/vendor/lib/hw/audio.primary.msm8960.so'
AUDIO_HAL_NAME = b'audio.primary.msm8960.so'
AUDIO_AMP = re.compile(r'(tlmm|pm):[0-9]+(,low)?\Z')
BLOCK = 1 << 24
OVERLAP = 1 << 15


class Refused(Exception):
    pass


def say(text):
    print(text)
    sys.stdout.flush()


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def read(path, what):
    if not os.path.isfile(path):
        raise Refused('%s is missing: %s' % (what, path))
    with open(path, 'rb') as data:
        return data.read()


def load_module(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def key_values(text):
    values = {}
    for line in text.splitlines():
        line = line.strip()
        if '=' in line and not line.startswith('#'):
            key, value = line.split('=', 1)
            values[key.strip()] = value.strip().strip('"')
    return values


# ---------------------------------------------------------------- the small inputs

def recorded_sha256(path, data, what):
    """The file equals the <file>.sha256 its build wrote next to it."""
    record = read(path + '.sha256', 'the .sha256 record of %s' % what).split()
    if not record or record[0].decode('ascii', 'replace') != sha256_bytes(data):
        raise Refused('%s differs from the record next to it (%s.sha256): build it again' % (what, path))


def check_arm_elf(data, what):
    if len(data) < 52 or data[:4] != b'\x7fELF' or data[4] != 1 or data[5] != 1 \
            or struct.unpack_from('<H', data, 18)[0] != 40:
        raise Refused('%s is not a 32-bit little-endian ARM ELF file (a build for the computer?)' % what)


def check_settings(data):
    """armed=0, and the two addresses the bundle has to be made for."""
    values = key_values(data.decode('ascii', 'replace'))
    if values.get('armed') != '0':
        raise Refused('settings.example does not have armed=0: a new installation must start in rehearsal mode')
    addresses = []
    for key in ('pmem', 'park'):
        value = values.get(key, '')
        if not re.match(r'[0-9a-f]{8}\Z', value):
            raise Refused('settings.example has no %s=<8 hex digits>' % key)
        addresses.append(int(value, 16))
    return addresses


def check_bar(data):
    """(dname, package id) from the manifest of the app package."""
    try:
        with zipfile.ZipFile(io.BytesIO(data)) as package:
            manifest = package.read('META-INF/MANIFEST.MF').decode('utf-8', 'replace')
    except (zipfile.BadZipFile, KeyError):
        raise Refused('the app package is not a BAR (a zip with META-INF/MANIFEST.MF)')
    fields = {}
    for line in manifest.splitlines():
        if ': ' in line:
            key, value = line.split(': ', 1)
            fields.setdefault(key, value.strip())
    name, package_id = fields.get('Package-Name'), fields.get('Package-Id', '')
    if name != 'org.bb2droid.bootchooser' or not PACKAGE_ID.match(package_id):
        raise Refused('the app package is not org.bb2droid.bootchooser with a testDev_ package id')
    return name + '.' + package_id, package_id


# ---------------------------------------------------------------- kernel

def series_state(root):
    """The tree_state value kernel/msm8960/container-build.sh records for the series in this repository."""
    folder = os.path.join(root, 'kernel', 'msm8960', 'patches')
    names = sorted(name for name in (os.listdir(folder) if os.path.isdir(folder) else []) if name.endswith('.patch'))
    if not names:
        raise Refused('no patch series in %s' % folder)
    digest = hashlib.sha256()
    for name in names:
        with open(os.path.join(folder, name), 'rb') as patch:
            digest.update(patch.read())
    return 'patched-' + digest.hexdigest()[:16]


def pinned_base(root):
    text = read(os.path.join(root, 'kernel', 'msm8960', 'build.sh'), 'kernel/msm8960/build.sh').decode('utf-8', 'replace')
    found = re.search(r'KERNEL_COMMIT=\$\{KERNEL_COMMIT:-([0-9a-f]{40})\}', text)
    if not found:
        raise Refused('kernel/msm8960/build.sh does not name the pinned base commit in the expected form')
    return found.group(1)


def builtin_ramdisk_differences(info, root):
    """Which recorded parts of a built-in test ramdisk are not the ones of this repository."""
    folder = os.path.join(root, 'kernel', 'msm8960', 'initramfs', 'test')
    differences = []
    if 'test_initramfs_init_sha256' in info and \
            info['test_initramfs_init_sha256'] != sha256_bytes(read(os.path.join(folder, 'init'), 'initramfs/test/init')):
        differences.append('/init')
    if 'test_initramfs_busybox_sha256' in info:
        pins = key_values(read(os.path.join(folder, 'busybox.source'), 'initramfs/test/busybox.source').decode())
        if info['test_initramfs_busybox_sha256'] != pins.get('BUSYBOX_BIN_SHA256'):
            differences.append('busybox')
    return differences


def check_kernel(folder, rules, root, accept_stale_init=False):
    """The kernel build output, against the flavour's release_kernel and kernel_config rules."""
    release_kernel = rules['release_kernel']
    zimage = read(os.path.join(folder, 'zImage'), 'the kernel image')
    info = key_values(read(os.path.join(folder, 'build-info.txt'), 'the kernel build record').decode('utf-8', 'replace'))
    config = key_values(read(os.path.join(folder, 'kernel.config'), 'the kernel configuration').decode('utf-8', 'replace'))
    if info.get('zImage_sha256') != sha256_bytes(zimage):
        raise Refused('zImage in %s is not the one build-info.txt records' % folder)
    if info.get('base_commit') != pinned_base(root):
        raise Refused('the kernel was built from another base commit than kernel/msm8960/build.sh pins')
    state = series_state(root)
    if info.get('tree_state') != state:
        raise Refused('the kernel was built from another patch series (build-info.txt says %s, kernel/msm8960/patches '
                      'gives %s): build it again' % (info.get('tree_state'), state))
    defconfig = info.get('defconfig', '')
    if not defconfig.startswith('q20_android'):
        raise Refused('the kernel configuration %s is not one that starts Android' % (defconfig or '(none)'))
    facts = {
        'defconfig': defconfig,
        'fragment': info.get('fragment', ''),
        'devmem': config.get('CONFIG_DEVMEM') == 'y',
        'initramfs': config.get('CONFIG_INITRAMFS_SOURCE', ''),
        'firmware': config.get('CONFIG_EXTRA_FIRMWARE', ''),
        'info': info,
        'builtin_differs': builtin_ramdisk_differences(info, root),
        'sha256': sha256_bytes(zimage),
        'zimage': zimage,
    }
    if facts['builtin_differs'] and not (accept_stale_init and not release_kernel and facts['builtin_differs'] == ['/init']):
        raise Refused('the built-in test ramdisk of the kernel was made from another %s than this repository has: build '
                      'the kernel again (a dev release may take it with --accept-stale-builtin-init when only /init '
                      'differs)' % ' and '.join(facts['builtin_differs']))
    for rule in rules['kernel_config']:
        value = config.get(rule['option'], '')
        if (value not in ('', 'n') if rule['want'] == 'off' else value != rule['want']):
            raise Refused('%s: the kernel has %s=%s, wanted %s (%s)'
                          % (rules['name'], rule['option'], value or 'off', rule['want'], rule['why']))
    if release_kernel and facts['fragment']:
        raise Refused('%s: the kernel was built with a configuration fragment (%s)' % (rules['name'], facts['fragment']))
    return facts


# ---------------------------------------------------------------- ramdisk and bundle

def cpio_names(packed):
    """Names in a gzip-compressed newc cpio archive."""
    try:
        data = gzip.decompress(packed)
    except (OSError, EOFError):
        raise Refused('the ramdisk is not a gzip file')
    names, at = [], 0
    while at + 110 <= len(data):
        if data[at:at + 6] != b'070701':
            raise Refused('the ramdisk is not a newc cpio archive')
        fields = [int(data[at + 6 + 8 * index:at + 14 + 8 * index], 16) for index in range(13)]
        size, name_size = fields[6], fields[11]
        name = data[at + 110:at + 110 + name_size - 1].decode('utf-8', 'replace')
        if name == 'TRAILER!!!':
            return names
        names.append(name)
        at = (at + 110 + name_size + 3) & ~3
        at = (at + size + 3) & ~3
    raise Refused('the ramdisk archive has no end record')


def run(arguments, log, what, environment=None):
    done = subprocess.run(arguments, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=environment)
    text = done.stdout.decode('utf-8', 'replace')
    with open(log, 'w', encoding='utf-8') as record:
        record.write(text)
    if done.returncode != 0:
        raise Refused('%s failed (exit status %d). Its output is in %s; the last lines:\n  %s'
                      % (what, done.returncode, log, '\n  '.join(text.splitlines()[-6:])))
    return text


def make_ramdisk(source, mode, work, root):
    """The ramdisk for the bundle: plain (the build's, repacked) or debug (mk-q20-ramdisk.py --debug)."""
    target = os.path.join(work, 'ramdisk.img')
    arguments = [sys.executable, '-I', os.path.join(root, 'android', 'ramdisk', 'mk-q20-ramdisk.py'), source,
                 '-o', target, '--expect-fstab',
                 os.path.join(root, 'devices', 'classic', 'android', 'device', 'rootdir', 'etc', 'fstab.classic')]
    if mode == 'debug':
        arguments.append('--debug')
    run(arguments, os.path.join(work, 'mk-q20-ramdisk.txt'), 'mk-q20-ramdisk.py')
    return target


def run_id(version, flavour):
    """A fixed, non-zero run id per release, so that the bundle does not depend on the clock."""
    return int(sha256_bytes(('bb2droid release %s %s' % (version, flavour)).encode())[:8], 16) | 1


def make_bundle(kernel, boot_config, ramdisk, pmem, park, identity, work, root):
    environment = dict(os.environ, BB2DROID_BUNDLE_KERNEL=kernel, BB2DROID_BUNDLE_CONFIG=boot_config,
                       BB2DROID_BUNDLE_WORK=os.path.join(work, 'bundle'), BB2DROID_BUNDLE_RAMDISK=ramdisk,
                       BB2DROID_BUNDLE_PARK='0x%08x' % park)
    environment.pop('BB2DROID_BUNDLE_RAMDISK_ADDR', None)
    run(['sh', os.path.join(root, 'bb10', 'loader', 'make-boot-bundle.sh'), '0x%08x' % pmem, '0x%08x' % identity],
        os.path.join(work, 'make-boot-bundle.txt'), 'make-boot-bundle.sh', environment)
    return os.path.join(work, 'bundle', 'boot.bundle')


def check_command_line(words, rules, where):
    """The flavour's forbidden_command_line patterns against the words of a command line."""
    for rule in rules['forbidden_command_line']:
        hits = [word for word in words if re.fullmatch(rule['pattern'], word)]
        if hits:
            raise Refused('%s: %s has %s (%s)' % (rules['name'], where, hits[0], rule['why']))


def check_bluetooth(command_line, has_hal):
    """Images with the Bluetooth HAL need the kernel's Bluetooth UART: the last q20_bt= word is on or on,<options>
    (the kernel takes the last one). Returns that value, or 'off' when there is none."""
    values = [word.split('=', 1)[1] for word in command_line.split() if word.startswith('q20_bt=')]
    value = values[-1] if values else 'off'
    if has_hal and not (value == 'on' or value.startswith('on,')):
        raise Refused('the images have the Bluetooth HAL, but the command line in the bundle has %s instead of q20_bt=on: '
                      'the kernel would register no Bluetooth UART, and the stack would restart at every switch-on '
                      'until the framework gives up' % ('q20_bt=' + value if values else 'no q20_bt='))
    return value


def check_audio(command_line, has_hal):
    """Images with the CAF audio HAL need the kernel's sound card and the speaker amplifier: the last q20_audio= word
    is play or play,<options>, and the last q20_audio_amp= word names the amplifier's pin (tlmm:<n> or pm:<n>, then
    optionally ,low); the kernel takes the last word of each. Returns the two values ('off' and 'none' when there is
    no such word)."""
    words = command_line.split()
    audio = [word.split('=', 1)[1] for word in words if word.startswith('q20_audio=')]
    amp = [word.split('=', 1)[1] for word in words if word.startswith('q20_audio_amp=')]
    audio_value, amp_value = (audio[-1] if audio else 'off'), (amp[-1] if amp else 'none')
    if has_hal and audio_value.split(',')[0] != 'play':
        raise Refused('the vendor image has the CAF audio HAL (audio.primary.msm8960), but the command line in the bundle '
                      'has %s instead of q20_audio=play: the kernel would register no sound card, the HAL would not open '
                      'and the audio policy would have no primary output. Use a boot configuration with the speaker '
                      'words (development.json) and a test-configuration kernel, or images built with Q20_AUDIO_HAL=stub'
                      % ('q20_audio=' + audio_value if audio else 'no q20_audio='))
    if has_hal and not AUDIO_AMP.match(amp_value):
        raise Refused('the vendor image has the CAF audio HAL (audio.primary.msm8960), but the command line in the bundle '
                      'has %s instead of q20_audio_amp=<tlmm|pm>:<pin>: nothing would switch the speaker amplifier on '
                      'and the speaker would stay silent' % ('q20_audio_amp=' + amp_value if amp else 'no q20_audio_amp='))
    return audio_value, amp_value


def check_bundle(data, kernel, ramdisk, pmem, park, rules, root):
    """Read the finished bundle back, the way the loader will, and apply the rules to what is in it."""
    pack = load_module(os.path.join(root, 'bb10', 'loader', 'pack-bundle.py'), 'pack_bundle')
    try:
        blob, table = pack.header(data)
    except pack.Refused as problem:
        raise Refused('the bundle is damaged: %s' % problem)
    segments, at = {}, len(blob)
    for address, length, total in table:
        body = data[at:at + length]
        if len(body) != length or pack.seg_sum(body) != total:
            raise Refused('the bundle is damaged: the segment for 0x%08x' % address)
        segments[address] = body
        at += (length + 3) & ~3
    if at != len(data):
        raise Refused('the bundle has bytes after its last segment')
    zimage = segments.get(KERNEL_AT)
    if zimage is None or len(zimage) != len(kernel['zimage']) \
            or sum(1 for a, b in zip(zimage, kernel['zimage']) if a != b) > 8:
        raise Refused('the kernel in the bundle is not the built zImage (apart from the two breadcrumb address words)')
    error, command_line, initrd = pack.atags_walk(segments.get(ATAGS_AT, b''))
    if error or command_line is None:
        raise Refused('the boot parameters in the bundle cannot be read: %s' % (error or 'no command line'))
    words = command_line.split()
    for word in ('q20_park=0x%08x' % park, 'q20_ramcon=0x40000@0x%08X' % (pmem + 0x40000)):
        if word.lower() not in [other.lower() for other in words]:
            raise Refused('the command line in the bundle lacks %s (the addresses of settings.example)' % word)
    if initrd is None or segments.get(initrd[0]) != ramdisk or initrd[1] != len(ramdisk):
        raise Refused('the ramdisk in the bundle is not the one made for this release')
    names = cpio_names(ramdisk)
    debug = sorted(name for name in names if name in DEBUG_RAMDISK_FILES)
    usb = sorted(word for word in words if word.startswith('androidboot.q20.usb='))
    check_command_line(words, rules, 'the command line in the bundle')
    if rules['ramdisk'] == 'plain' and debug:
        raise Refused('%s: the ramdisk is a debug ramdisk (/%s)' % (rules['name'], debug[0]))
    return {'command_line': command_line, 'usb_shell': bool(usb), 'debug_ramdisk': bool(debug)}


# ---------------------------------------------------------------- images

def certificate_sha256(path):
    data = read(path, 'the platform certificate')
    if data.lstrip().startswith(b'-----BEGIN'):
        try:
            data = ssl.PEM_cert_to_DER_cert(data.decode('ascii').strip())
        except (ValueError, UnicodeDecodeError):
            raise Refused('%s is not a PEM certificate' % path)
    if data[:2] != b'\x30\x82':
        raise Refused('%s is neither a PEM nor a DER certificate' % path)
    return sha256_bytes(data)


def place_image(source, target, packed, properties=READ_PROPERTIES):
    """Put an image into the folder and look through its bytes once.

    Returns the asset fields and what was seen: ext4 or not, the hardware test app's module name, the CAF
    audio HAL's file name, the platform signer(s) of the SELinux policy file, the values of the properties named."""
    if not os.path.isfile(source):
        raise Refused('the image is missing: %s' % source)
    seen = {'ext4': False, 'hwtest': False, 'audio_hal': False, 'signers': set(),
            'properties': dict((key, set()) for key in properties)}
    patterns = [(key, re.compile(b'\n' + re.escape(key.encode()) + PROPERTY_VALUE)) for key in properties]
    digest, size, tail = hashlib.sha256(), 0, b''
    packer = lzma.LZMACompressor(format=lzma.FORMAT_XZ, check=lzma.CHECK_CRC64, preset=6) if packed else None
    packed_digest, packed_size = hashlib.sha256(), 0
    if not packed:
        clone(source, target)
    with open(source, 'rb') as image, open(target if packed else os.devnull, 'wb') as out:
        while True:
            block = image.read(BLOCK)
            if not block:
                break
            if size == 0:
                seen['ext4'] = block[0x438:0x43A] == b'\x53\xef'
            digest.update(block)
            size += len(block)
            window = tail + block
            seen['hwtest'] = seen['hwtest'] or HWTEST_MODULE in window
            seen['audio_hal'] = seen['audio_hal'] or AUDIO_HAL_NAME in window
            seen['signers'].update(sha256_bytes(bytes.fromhex(found.group(1).decode()))
                                   for found in SIGNER.finditer(window) if len(found.group(1)) % 2 == 0)
            for key, pattern in patterns:
                seen['properties'][key].update(found.group(1).decode() for found in pattern.finditer(window))
            tail = window[-OVERLAP:]
            if packer:
                piece = packer.compress(block)
                packed_digest.update(piece)
                packed_size += len(piece)
                out.write(piece)
        if packer:
            piece = packer.flush()
            packed_digest.update(piece)
            packed_size += len(piece)
            out.write(piece)
    if size == 0:
        raise Refused('the image is empty: %s' % source)
    if packed:
        fields = {'size': packed_size, 'sha256': packed_digest.hexdigest(), 'packed': 'xz', 'unpacked_size': size,
                  'unpacked_sha256': digest.hexdigest()}
    else:
        if releaselib.file_hash(target) != (digest.hexdigest(), size):
            raise Refused('the copy of %s differs from the source' % source)
        fields = {'size': size, 'sha256': digest.hexdigest()}
    return fields, seen, digest.hexdigest()


def clone(source, target):
    """Copy a large file; on macOS as a copy-on-write clone when the file system can (no extra space)."""
    if sys.platform == 'darwin' and subprocess.run(['cp', '-c', source, target], stdout=subprocess.DEVNULL,
                                                   stderr=subprocess.DEVNULL).returncode == 0:
        return
    shutil.copyfile(source, target)


# ---------------------------------------------------------------- the release

def record_files(record):
    """Every path of the build record's file lists (images whose list is missing add nothing)."""
    files = []
    for role in ('system.img', 'vendor.img', 'ramdisk.img'):
        files += record['images'].get(role, {}).get('files') or []
    return files


def listed(paths, rule_path):
    """Entries of a file list that a rule path names: the file itself, or everything below a path ending in /."""
    if rule_path.endswith('/'):
        return [path for path in paths if path.startswith(rule_path)]
    return [path for path in paths if path == rule_path]


def check_record(record, rules, definition, images, ramdisk_source, certificate, root):
    """The build record against the images given and the flavour's rules. Returns facts for release-info."""
    name = rules['name']
    own_keys, strict = rules['signing'] == 'own-keys', rules['build_record'] == 'required'
    if record['flavour'] != name:
        raise Refused('the build record is for the %s flavour, not %s' % (record['flavour'], name))
    built = record['images']
    for role in ('system.img', 'vendor.img'):
        if role not in built:
            raise Refused('the build record names no %s: that build did not make it' % role)
        if built[role]['sha256'] != images[role]['sha256']:
            raise Refused('%s is not the image the build record names (another build?)' % role)
    if 'ramdisk.img' not in built or built['ramdisk.img']['sha256'] != sha256_bytes(ramdisk_source):
        raise Refused('the ramdisk given is not the ramdisk.img the build record names')
    signing = record['signing']
    if signing.get('platform_cert_sha256') != certificate:
        raise Refused('the build record says the platform certificate is %s; the images name %s'
                      % (signing.get('platform_cert_sha256'), certificate))
    for key, value in sorted(rules['fixed_switches'].items()):
        if record.get('switches', {}).get(key, value) != value:
            raise Refused('%s: the build record says %s=%s' % (name, key, record['switches'][key]))
    for key, value in sorted(rules['image_properties'].items()):
        if record.get('properties', {}).get(key) != value:
            raise Refused('%s: the build record says %s=%s' % (name, key, record.get('properties', {}).get(key)))
    files = []
    for role in ('system.img', 'vendor.img', 'ramdisk.img'):
        if built.get(role, {}).get('files') is not None:
            files += built[role]['files']
        elif strict:
            raise Refused('%s: the build record has no file list for %s' % (name, role))
    for rule in rules['forbidden_files']:
        hits = listed(files, rule['path'])
        if hits:
            raise Refused('%s: the image holds %s (%s)' % (name, hits[0], rule['why']))
    unpublishable = sorted(set(rule['why'] for rule in definition['not_for_publication'] if listed(files, rule['path'])))
    installed = set(os.path.basename(path) for path in files if path.endswith('.apk'))
    apps = dict((app, cert) for app, cert in (record.get('apk_certificates') or {}).items() if app in installed)
    test_folder = definition['signing']['aosp_test_folder'].rstrip('/') + '/'
    own_folder = signing.get('folder', '').rstrip('/') + '/'
    on_test_keys = sorted(app for app, cert in apps.items() if cert.startswith(test_folder))
    elsewhere = sorted(app for app, cert in apps.items()
                       if cert and cert not in ('PRESIGNED', 'EXTERNAL') and not cert.startswith(own_folder)
                       and not cert.startswith(test_folder))
    repository_tree = flavourlib.tree_state(flavourlib.repository_tree_entries(root))
    tree_matches = record.get('device_tree_sha256') == repository_tree
    if own_keys:
        if signing.get('aosp_test') or signing.get('kind') != 'folder':
            raise Refused('%s: the build record says the images were signed with the AOSP test keys (%s)'
                          % (name, signing.get('kind')))
        if not apps:
            raise Refused('%s: the build record has no list of app certificates' % name)
        if on_test_keys:
            raise Refused('%s: %d app(s) are signed with a key of %s, e.g. %s'
                          % (name, len(on_test_keys), test_folder, on_test_keys[0]))
    if strict:
        if not tree_matches:
            raise Refused('%s: the images were built from another device tree than devices/classic/android of this '
                          'repository (build record %s, repository %s)'
                          % (name, record.get('device_tree_sha256'), repository_tree))
    return {'kind': signing.get('kind'), 'folder': signing.get('folder'), 'tree_matches': tree_matches,
            'unpublishable': unpublishable, 'apps': len(apps), 'apps_elsewhere': elsewhere,
            'apps_on_test_keys': on_test_keys, 'switches': record.get('switches', {})}


def assemble(options, root=ROOT):
    definition = flavourlib.load(DEFINITION_PATH or os.path.join(root, flavourlib.DEFINITION))
    flavour, version = options.flavour, options.version
    rules = dict(flavourlib.flavour(definition, flavour), name=flavour)
    own_keys, strict = rules['signing'] == 'own-keys', rules['build_record'] == 'required'
    aosp_certificates = set(definition['signing']['aosp_test_certificates'].values())
    if not VERSION.match(version):
        raise Refused('the version %r does not have the form release.json allows (digits and dots, optional '
                      '-word suffix of lower-case letters and digits, e.g. 0.1.0 or 0.0.0-dev1)' % version)
    out = os.path.abspath(options.out)
    if os.path.lexists(out):
        raise Refused('%s exists already; a release folder is made once, not updated' % out)
    inputs = dict((role, os.path.join(root, path) if path else None) for role, path in DEFAULTS.items())
    for item in options.input:
        role, _, path = item.partition('=')
        if role not in inputs or not path:
            raise Refused('--input takes ROLE=PATH with one of: %s' % ', '.join(sorted(inputs)))
        inputs[role] = os.path.abspath(path)
    if options.without_autostart_hook:
        inputs['autostart-hook'] = None
    if options.accept_stale_builtin_init and rules['release_kernel']:
        raise Refused('%s: --accept-stale-builtin-init is only for flavours without a release kernel' % flavour)
    boot_config = os.path.abspath(options.boot_config) if options.boot_config else \
        os.path.join(root, rules['boot_config'])
    try:
        command_line = json.loads(read(boot_config, 'the boot configuration').decode('utf-8'))['cmdline']
    except (ValueError, KeyError, TypeError, UnicodeDecodeError):
        raise Refused('%s is not a boot configuration (JSON with a cmdline)' % boot_config)
    check_command_line(str(command_line).split(), rules, os.path.basename(boot_config))
    for path in (options.ramdisk, options.system, options.vendor):
        if not os.path.isfile(path):
            raise Refused('an input is missing: %s' % path)
    record = None
    if options.build_record:
        try:
            record = flavourlib.read_record(os.path.abspath(options.build_record))
        except flavourlib.Refused as problem:
            raise Refused(str(problem))
    elif strict:
        raise Refused('%s: give the build record of the images (--build-record; android/build/export.sh copies it '
                      'out with them)' % flavour)

    # 1. the small inputs
    say('Checking the BB10 programs, the scripts and the app package ...')
    files, extra = {}, {}
    for role in releaselib.REQUIRED + releaselib.OPTIONAL:
        if role in ('boot.bundle', 'system.img', 'vendor.img') or not inputs.get(role):
            continue
        data = read(inputs[role], 'the input for %s' % role)
        if not data:
            raise Refused('the input for %s is empty: %s' % (role, inputs[role]))
        if role in TOOLS or role == 'autostart-hook':
            recorded_sha256(inputs[role], data, role)
            check_arm_elf(data, role)
        if role == 'boot-chooser.bar':
            recorded_sha256(inputs[role], data, role)
            dname, package_id = check_bar(data)
            extra[role] = {'dname': dname, 'package_id': package_id}
        files[role] = data
    pmem, park = check_settings(files['settings.example'])
    payload = os.path.join(root, 'bb10', 'payload', 'out', 'payload.bin')
    payload_data = read(payload, 'the payload template (bb10/payload/build.sh)')
    recorded_sha256(payload, payload_data, 'the payload template')

    # 2. kernel, ramdisk, bundle
    say('Checking the kernel build ...')
    kernel = check_kernel(os.path.abspath(options.kernel), rules, root, options.accept_stale_builtin_init)
    work = os.path.abspath(options.work) if options.work else \
        os.path.join(root, 'tools', 'release', 'out', 'work', '%s-%s' % (version, flavour))
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(work)
    say('Making the ramdisk (%s) ...' % rules['ramdisk'])
    ramdisk_source = read(options.ramdisk, 'the ramdisk')
    ramdisk = read(make_ramdisk(os.path.abspath(options.ramdisk), rules['ramdisk'], work, root), 'the ramdisk made')
    say('Making the boot bundle (%s) ...' % os.path.basename(boot_config))
    identity = run_id(version, flavour)
    files['boot.bundle'] = read(make_bundle(os.path.abspath(options.kernel), boot_config, os.path.join(work, 'ramdisk.img'),
                                            pmem, park, identity, work, root), 'the boot bundle')
    bundle = check_bundle(files['boot.bundle'], kernel, ramdisk, pmem, park, rules, root)

    # 3. the folder
    part = out + '.part'
    if os.path.lexists(part):
        shutil.rmtree(part)
    os.makedirs(part)
    try:
        assets = []
        for role in releaselib.REQUIRED + releaselib.OPTIONAL:
            if role not in files:
                continue
            name = NAMES.get(role, role)
            with open(os.path.join(part, name), 'wb') as target:
                target.write(files[role])
            entry = {'file': name, 'role': role, 'flavours': [flavour], 'size': len(files[role]),
                     'sha256': sha256_bytes(files[role])}
            entry.update(extra.get(role, {}))
            assets.append(entry)
        images = {}
        properties = tuple(READ_PROPERTIES) + tuple(sorted(rules['image_properties']))
        for role, source in (('system.img', options.system), ('vendor.img', options.vendor)):
            say('Placing %s%s ...' % (role, ' (xz)' if options.xz else ''))
            name = role + ('.xz' if options.xz else '')
            fields, seen, raw_sha256 = place_image(os.path.abspath(source), os.path.join(part, name), options.xz,
                                                   properties)
            entry = {'file': name, 'role': role, 'flavours': [flavour]}
            entry.update(fields)
            assets.append(entry)
            images[role] = dict(seen, sha256=raw_sha256)
        order = list(releaselib.REQUIRED + releaselib.OPTIONAL)
        assets.sort(key=lambda entry: order.index(entry['role']))
        if strict:
            for role in sorted(images):
                if not images[role]['ext4']:
                    raise Refused('%s: %s is not a raw ext4 image, so its bytes cannot be searched for the '
                                  'flavour property and the platform signer' % (flavour, role))

        signers = images['system.img']['signers']
        if len(signers) > 1:
            raise Refused('system.img names more than one platform signer; give the certificate with --platform-cert')
        certificate = certificate_sha256(options.platform_cert) if options.platform_cert else None
        if certificate and signers and certificate not in signers:
            raise Refused('--platform-cert is not the certificate the policy in system.img names for the platform')
        certificate = certificate or (sorted(signers)[0] if signers else None)
        if not certificate:
            raise Refused('the platform certificate could not be read from system.img; give it with --platform-cert')
        found = dict((key, set()) for key in properties)
        for role in images:
            for key, values in images[role]['properties'].items():
                found[key].update(values)
        for key, value in sorted(rules['image_properties'].items()):
            if found[key] and found[key] != {value}:
                raise Refused('the images say %s=%s, not %s: they were built as another flavour'
                              % (key, ','.join(sorted(found[key])), value))
            if not found[key] and strict:
                raise Refused('%s: the images do not say %s=%s (built before flavours existed, or not as %s)'
                              % (flavour, key, value, flavour))
        hwtest = sorted(role for role in images if images[role]['hwtest'])
        if own_keys:
            if certificate in aosp_certificates:
                raise Refused('%s: the images are signed with the public AOSP test certificate' % flavour)
            if 'test-keys' in found['ro.build.tags']:
                raise Refused('%s: the images say ro.build.tags=test-keys' % flavour)
        checked_record = check_record(record, rules, definition, images, ramdisk_source, certificate, root) \
            if record else None
        bluetooth_hal = '1' in found[BLUETOOTH_PROPERTY] or \
            any(listed(record_files(record), path) for path in BLUETOOTH_HAL_FILES if record)
        bluetooth_switch = check_bluetooth(bundle['command_line'], bluetooth_hal)
        audio_hal = images['vendor.img']['audio_hal'] or \
            bool(record and listed(record_files(record), AUDIO_HAL_FILE))
        audio_switch, audio_amp = check_audio(bundle['command_line'], audio_hal)

        description = {'schema': 1, 'release': version, 'device': 'classic',
                       'platform_cert_sha256': {flavour: certificate}, 'assets': assets}
        with open(os.path.join(part, 'release.json'), 'w', encoding='ascii') as target:
            json.dump(description, target, indent=1)
            target.write('\n')

        notices = []
        if kernel['firmware']:
            for name in ('LICENSE.qcom', 'NOTICE.qcom'):
                shutil.copyfile(os.path.join(root, 'LICENSES', name), os.path.join(part, name))
                notices.append(name)
        epoch = os.environ.get('SOURCE_DATE_EPOCH')
        if epoch is not None and not re.match(r'[0-9]{1,12}\Z', epoch):
            raise Refused('SOURCE_DATE_EPOCH is not a number of seconds')
        info = kernel['info']

        def value(key):
            return ','.join(sorted(found[key])) or 'not found'
        lines = [
            'release=%s' % version, 'flavour=%s' % flavour, 'device=classic',
            'source_date_epoch=%s' % (epoch if epoch is not None else 'not set'),
            'boot_config=%s sha256=%s' % (os.path.basename(boot_config), sha256_bytes(read(boot_config, 'boot configuration'))),
            'command_line=%s' % bundle['command_line'],
            'usb_root_shell=%d' % bundle['usb_shell'],
            'pmem=%08x park=%08x run_id=0x%08x' % (pmem, park, identity),
            'payload_sha256=%s' % sha256_bytes(payload_data),
            'kernel_defconfig=%s' % kernel['defconfig'],
            'kernel_fragment=%s' % (kernel['fragment'] or 'none'),
            'kernel_base_commit=%s' % info.get('base_commit'),
            'kernel_tree_state=%s' % info.get('tree_state'),
            'kernel_release=%s gcc=%s' % (info.get('kernelrelease'), info.get('gcc')),
            'kernel_zimage_sha256=%s' % kernel['sha256'],
            'kernel_devmem=%d' % kernel['devmem'],
            'kernel_builtin_ramdisk=%d' % bool(kernel['initramfs']),
            'kernel_builtin_ramdisk_differs_from_repository=%s' % (','.join(kernel['builtin_differs']) or 'no'),
            'kernel_builtin_firmware=%s' % (kernel['firmware'] or 'none'),
            'ramdisk_input_sha256=%s' % sha256_bytes(ramdisk_source),
            'ramdisk_sha256=%s size=%d' % (sha256_bytes(ramdisk), len(ramdisk)),
            'ramdisk_debug=%d' % bundle['debug_ramdisk'],
            'system_sha256=%s' % images['system.img']['sha256'],
            'vendor_sha256=%s' % images['vendor.img']['sha256'],
            'images_raw_ext4=%d' % all(images[role]['ext4'] for role in images),
            'android_build_type=%s' % value('ro.build.type'),
            'android_build_tags=%s' % value('ro.build.tags'),
        ]
        lines += ['image_%s=%s' % (key, value(key)) for key in sorted(rules['image_properties'])]
        lines += [
            'platform_cert_sha256=%s' % certificate,
            'platform_cert_is_aosp_test=%d' % (certificate in aosp_certificates),
            'hwtest_app_in_images=%d' % bool(hwtest),
            'bluetooth_hal=%d' % bluetooth_hal,
            'command_line_q20_bt=%s' % bluetooth_switch,
            'audio_hal_caf=%d' % audio_hal,
            'command_line_q20_audio=%s' % audio_switch,
            'command_line_q20_audio_amp=%s' % audio_amp,
        ]
        if checked_record:
            lines += [
                'build_record_sha256=%s' % releaselib.file_hash(os.path.abspath(options.build_record))[0],
                'build_record_signing=%s %s' % (checked_record['kind'], checked_record['folder']),
                'build_record_switches=%s' % ' '.join('%s=%s' % kv for kv in sorted(checked_record['switches'].items())),
                'device_tree_matches_repository=%d' % checked_record['tree_matches'],
                'apps=%d' % checked_record['apps'],
                'apps_signed_with_aosp_test_keys=%d' % len(checked_record['apps_on_test_keys']),
                'apps_signed_with_keys_of_their_own_source=%s' % (','.join(checked_record['apps_elsewhere']) or 'none'),
                'not_for_publication=%s' % ('; '.join(checked_record['unpublishable']) or 'none'),
            ]
        else:
            lines.append('build_record=none')
        with open(os.path.join(part, 'release-info.txt'), 'w', encoding='ascii') as target:
            target.write('\n'.join(lines) + '\n')

        # 4. the installer's own reading of the folder
        try:
            checked = releaselib.Release(part, flavour).verify(lambda text: None)
        except Refusal as problem:
            raise Refused('installer/lib/release.py does not accept the folder: %s' % problem)
        for name in sorted(os.listdir(part)):
            os.chmod(os.path.join(part, name), 0o644)
            if epoch is not None:
                os.utime(os.path.join(part, name), (int(epoch), int(epoch)))
        os.rename(part, out)
    except BaseException:
        shutil.rmtree(part, ignore_errors=True)
        raise

    say('')
    say('Release %s (%s): %d assets, accepted by installer/lib/release.py' % (version, flavour, checked))
    for entry in assets:
        say('  %-17s %11d  %s  %s' % (entry['role'], entry['size'], entry['sha256'], entry['file']))
    for name in ['release.json', 'release-info.txt'] + notices:
        say('  %-17s %11d  %s  %s' % ('-', os.path.getsize(os.path.join(out, name)),
                                    releaselib.file_hash(os.path.join(out, name))[0], name))
    if bundle['usb_shell'] or bundle['debug_ramdisk']:
        say('NOTE: development boot parameters%s: a phone started from this release is open to anyone with a USB '
            'cable.' % (' and a debug ramdisk' if bundle['debug_ramdisk'] else ''))
    if kernel['builtin_differs']:
        say('NOTE: the kernel was built with another built-in /init than kernel/msm8960/initramfs/test/init is now '
            '(accepted on the command line).')
    if certificate in aosp_certificates:
        say('NOTE: the images are signed with the public AOSP test certificate.')
    if not checked_record:
        say('NOTE: no build record: which flavour, switches and keys built the images was not checked.')
    else:
        if not checked_record['tree_matches']:
            say('NOTE: the images were built from another device tree than the one in this repository.')
        if checked_record['apps_elsewhere']:
            say('NOTE: %d app(s) are signed with keys kept in their own source folder rather than the key folder '
                '(release-info.txt lists them).' % len(checked_record['apps_elsewhere']))
        if checked_record['unpublishable']:
            say('NOTE: the images hold files that must not be published (%s). Do not publish this folder.'
                % '; '.join(checked_record['unpublishable']))
    if 'a225p5_pm4.fw' in kernel['firmware'].split():
        say('NOTE: the kernel holds a225p5_pm4.fw, for which no licence to redistribute is known; the kernels of '
            'this series do not build it in (kernel/msm8960/README.md, "GPU microcode"). Do not publish this folder.')
    say('Folder: %s' % out)
    return out


def main(arguments=None):
    try:
        names = sorted(flavourlib.load(DEFINITION_PATH)['flavours'])
    except flavourlib.Refused as problem:
        sys.stderr.write('REFUSED: %s\n' % problem)
        return 3
    parser = argparse.ArgumentParser(description='Assemble a release folder for installer/bb2droid from build outputs.',
                                     epilog='The checks and the roles of --input are listed at the top of this file.')
    parser.add_argument('--flavour', required=True, choices=names)
    parser.add_argument('--version', required=True, help='release id, e.g. 0.1.0 or 0.0.0-dev1')
    parser.add_argument('--out', required=True, help='the folder to make; must not exist')
    parser.add_argument('--kernel', required=True, help='kernel build output folder (zImage, build-info.txt, kernel.config)')
    parser.add_argument('--ramdisk', required=True, help='ramdisk.img of the Android build')
    parser.add_argument('--system', required=True, help='system.img of the Android build (raw ext4)')
    parser.add_argument('--vendor', required=True, help='vendor.img of the Android build (raw ext4)')
    parser.add_argument('--build-record', help='bb2droid-build.json of the Android build (required for standard)')
    parser.add_argument('--boot-config', help='boot configuration JSON (default by flavour)')
    parser.add_argument('--input', action='append', default=[], metavar='ROLE=PATH')
    parser.add_argument('--without-autostart-hook', action='store_true')
    parser.add_argument('--platform-cert', help='platform certificate, PEM or DER')
    parser.add_argument('--xz', action='store_true', help='store the images xz-compressed')
    parser.add_argument('--work', help='folder for intermediates')
    parser.add_argument('--accept-stale-builtin-init', action='store_true')
    options = parser.parse_args(arguments)
    try:
        assemble(options)
    except (Refused, flavourlib.Refused) as problem:
        sys.stderr.write('REFUSED: %s\n' % problem)
        return 3
    return 0


if __name__ == '__main__':
    sys.exit(main())

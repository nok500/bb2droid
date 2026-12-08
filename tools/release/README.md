<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Release assembly

`assemble.py` makes the folder that [`installer/bb2droid`](../../installer/README.md) installs from: one file per
role, and the `release.json` that [`installer/lib/release.py`](../../installer/lib/release.py) describes. It builds
no program and no image; it takes finished build outputs, checks them, makes the ramdisk and the boot bundle for the
release, and reads the finished folder back with the installer's own module. It runs on the computer and contacts no
phone. Python 3.8 or later, standard library only.

```sh
android/build/export.sh <images>          # system.img, vendor.img, ramdisk.img, bb2droid-build.json
tools/release/assemble.py --flavour standard --version 0.1.0 --out <new folder> \
    --kernel kernel/msm8960/out/q20_android_defconfig \
    --ramdisk <images>/ramdisk.img --system <images>/system.img --vendor <images>/vendor.img \
    --build-record <images>/bb2droid-build.json
```

The BB10 programs, the boot chooser scripts and the app package come from the `out/` folders of this repository
unless `--input ROLE=PATH` names another file. The head of `assemble.py` lists every option and every check.

## Flavours

One folder holds one flavour. What each flavour is comes from
[`devices/classic/android/flavours.json`](../../devices/classic/android/flavours.json), the definition the Android
build uses as well ([`android/README.md`](../../android/README.md), "Flavours").

| | `dev` | `standard` |
|---|---|---|
| Boot configuration (default) | `devices/classic/boot/development.json`: root shell on the USB port | `devices/classic/boot/default.json` |
| Ramdisk | debug ramdisk (`android/ramdisk/mk-q20-ramdisk.py --debug`) | plain: the build's, repacked |
| Build record (`--build-record`) | checked when given | required |
| Refused | nothing beyond the common checks | a command line with the USB root shell, logcat or touch positions in the kernel log, or no watchdog deadline (`forbidden_command_line`); a debug ramdisk; images that are not raw ext4 (their bytes are searched for the flavour property and the platform signer); images that do not say they are `standard` or say `ro.build.tags=test-keys`; images signed with a public AOSP test certificate; a build record that names the AOSP test keys, an app signed with a key of the AOSP test folder, or another device tree than this repository's; BlackBerry Wi-Fi or Bluetooth files or the GPU microcode `a225p5_pm4.fw` in the images (`Q20_FIRMWARE_IN_IMAGE` other than `false`, or one of the five paths in the record's file lists: the installer copies them from the phone to the card instead); a kernel that fails `kernel_config` (`/dev/mem`, built-in ramdisk, input event log, tmpfs user attributes, unrestricted `dmesg`, the audio codec probe, GPU microcode other than exactly `a225_pm4.fw a225_pfp.fw`: `a225p5_pm4.fw` has no licence that lets anyone pass it on, and the phone takes its own copy from the card) or was built with a configuration fragment |

Common checks: every input is there and equals the `.sha256` record of its build; the BB10 programs are ARM
programs; `settings.example` has `armed=0`; the kernel was built from the pinned base commit and from the patch
series as it is in this repository; the bundle, read back, holds that kernel, the release's ramdisk and the
preserved-memory addresses of `settings.example`; the images' flavour property, when present, names the flavour;
a build record given names the images with the hashes they have, the platform certificate they carry and the
flavour's fixed switches; images with the Bluetooth HAL (`ro.vendor.q20.bluetooth=1`, or the HAL service in the
record's file lists) come with `q20_bt=on` on the command line, since without it the kernel registers no
Bluetooth UART and the stack would restart at every switch-on; images with the CAF audio HAL
(`audio.primary.msm8960.so` in the vendor image's bytes or the record's file lists) come with `q20_audio=play` and a
`q20_audio_amp=` pin, since without the first the kernel registers no sound card and the audio policy has no primary
output, and without the second the speaker amplifier never switches on. A `standard` build record must say
`Q20_AUDIO_HAL=stub` when it names the switch (a fixed switch: the release kernel has no sound card).

Recorded in `release-info.txt` without refusing: files that must not be published (BlackBerry Wi-Fi and Bluetooth
firmware and the GPU microcode `a225p5_pm4.fw` in a `dev` build made with `Q20_FIRMWARE_IN_IMAGE=true`, Google apps), apps signed with a key kept in their
own source folder instead of the key folder, the build type and tags, whether the images have the Bluetooth HAL or
the CAF audio HAL and the audio words of the command line, whether
they hold the hardware test app (every image of either flavour should; a release carries no separate copy of it).

A release made with `development.json`, with a debug ramdisk, with images that hold BlackBerry firmware, the GPU
microcode `a225p5_pm4.fw` or Google apps, or with a kernel that holds `a225p5_pm4.fw` (only a kernel built with a
configuration fragment can) is for your own phone. Do not publish it; the run prints a NOTE.

## Output

The same inputs give the same bytes. Nothing comes from the clock; `SOURCE_DATE_EPOCH`, when set, is recorded and
becomes the modification time of the files. Next to the assets the folder holds `release-info.txt` (hashes of what
went in, the kernel's build record, the command line; no path of the computer) and, when the kernel has GPU
microcode built in, `LICENSE.qcom` and `NOTICE.qcom`. Intermediates are in `tools/release/out/work/`.

## Release zip

`package.py` packs a finished release folder, the installer and a launcher for macOS into one zip, the file to
publish. It builds nothing and contacts no phone. Python 3.8 or later, standard library only.

```sh
tools/release/package.py --release <release folder> --zip bb2droid-0.1.0-standard.zip
```

Everything is under one folder, `bb2droid-<release>-<flavour>/`:

| Path in the zip | What |
|---|---|
| `Install bb2droid.command` | The launcher, [`installer/macos/install-bb2droid.command`](../../installer/macos/install-bb2droid.command). Double-clicked in Finder it opens in Terminal, checks for `python3` and runs `installer/bb2droid guided --release release` ([docs/install.md](../../docs/install.md#from-a-release-zip-macos)) |
| `README.txt` | Made by `package.py`: what this is, how to install from the zip, what is in it, under which licences. For a release that is not for publication its first lines say so |
| `release/` | The release folder as it is: `release.json`, the files it names, `release-info.txt`, and `LICENSE.qcom` and `NOTICE.qcom` when the kernel has GPU microcode built in |
| `installer/bb2droid`, `installer/lib/*.py`, `installer/phone/*.sh`, `installer/sdcard/sdcard.py`, `bb10/boot-chooser/device-install.sh`, `bb10/boot-chooser/device-remove.sh`, `bb10/autostart-hook/device-hook.sh` | The installer and the phone-side scripts it sends, at their places in this repository: what it loads or sends at run time and nothing else (a host test compares the list with the modules) |
| `LICENSE`, `NOTICE`, `THIRD-PARTY-NOTICES.md`, the texts in `LICENSES/`, `bb10/boot-chooser-app/FONT-LICENSE.txt` | Licence and notice texts: the project's code, the kernel in the boot bundle (GPL-2.0-only), the images, the app's font |
| `SHA256SUMS` | The SHA-256 of every other file, for `shasum -a 256 -c SHA256SUMS` |

Next to the zip it writes `<zip>.sha256` (`<sha256>  <name of the zip>`), for `shasum -a 256 -c`.

Refused, with exit status 3 and nothing left behind: a folder whose `release.json` does not verify, that holds
anything but what `assemble.py` writes, or that holds a link; a `release-info.txt` that is missing or names another
release or flavour; a kernel with GPU microcode built in without both `.qcom` texts; an output that exists. A release
that is not for publication is refused unless `--allow-dev` is given: the `dev` flavour, a `release-info.txt` that
does not say `usb_root_shell=0`, `ramdisk_debug=0`, `platform_cert_is_aosp_test=0`, `kernel_devmem=0` and
`not_for_publication=none`, or a kernel with `a225p5_pm4.fw`. A zip made with `--allow-dev` is for your own phone;
its `README.txt` begins with NOT FOR PUBLICATION. Never publish it.

The same inputs give the same bytes: entries in the order of their names, one time for all of them (that of
`source_date_epoch` in `release-info.txt` when it is set, otherwise 1980-01-01 00:00), mode 755 for
`installer/bb2droid` and the launcher and 644 for the rest, no extra fields, no folder entries. Images packed with xz
and the app package are stored, everything else is deflated, so the bytes also depend on the zlib of the Python that
runs it. The finished zip is read back with the installer's own reader
([`installer/lib/package.py`](../../installer/lib/package.py)), every file compared with `SHA256SUMS`.

GitHub takes no release asset of 2 GiB or more. Deflated, the raw images of the current build stay well below that (a
`dev` release with a 3 GiB `system.img` gave a zip of 552 MB); `package.py` prints a NOTE when a zip reaches 2 GiB, and
then the release has to be assembled with `--xz`.

`installer/bb2droid install --release <zip>` and `guided --release <zip>` take the zip itself. What the installer
checks before it unpacks anything and before it contacts the phone, and where it unpacks the release folder, is
described at the top of `installer/lib/package.py`.

## Test

```sh
tools/release/hosttest/run.sh
tools/release/hosttest/package-test.sh
```

Tiny made-up inputs, no phone, no container, no network. `run.sh` tests `assemble.py`. It runs the real
`bb10/loader/make-boot-bundle.sh`, so the payload template must exist (`bb10/payload/build.sh`).

`package-test.sh` tests `package.py`, the installer's reading of a zip and the launcher, against the installer's fake
phone ([`installer/README.md`](../../installer/README.md), "Tests"); it needs a C compiler and a ksh. It checks: the
same zip from the same inputs; the layout and the list of installer files; the refusals when packing, `dev` without
`--allow-dev` among them; that a zip with a path that leaves its folder, a link, a folder entry, a file too many or
too few, a changed file, or a size or hash that differs from `release.json` is refused before the phone is
contacted; and the launcher run from an unzipped zip: without `python3`, a dry run with the installer's own profile
that changes nothing, a full installation, a phone that is locked at the app step and unlocked when asked, a changed
installer file.

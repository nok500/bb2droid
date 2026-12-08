#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Run by build.sh inside the bb2droid-kernel-build container.  Not meant to be run directly.
#   /src   : the Docker volume (kernel/ = source, build/<OUT_NAME>/ = the O= directory)
#   /tool  : this folder (read-only)
#   /out   : out/<OUT_NAME>/ on the host
#   /gpufw : the Adreno microcode folder on the host (read-only; only when it exists)
set -eu

K=/src/kernel
O=/src/build/$OUT_NAME

if [ ! -d "$K/.git" ]; then
    echo "== fetching source: $KERNEL_REPO @ $KERNEL_COMMIT (shallow)"
    mkdir -p "$K"
    git -C "$K" init -q
    git -C "$K" remote add origin "$KERNEL_REPO"
fi
if ! git -C "$K" cat-file -e "$KERNEL_COMMIT^{commit}" 2>/dev/null; then
    # A lock file left by an interrupted fetch makes the next fetch stop with exit 128.
    # The repository does not have the base commit yet, so nothing is lost by removing it.
    rm -f "$K"/.git/*.lock
    git -C "$K" fetch -q --depth 1 origin "$KERNEL_COMMIT"
fi

# Tree state: the base commit as it is, or the base commit + /tool/patches/*.patch (git am).
# The patches are applied only when the defconfig name starts with q20 (PATCHES=1/0 forces it).
# A tree already in the wanted state is not checked out again (that would change file
# times and rebuild everything).
PATCHDIR=/tool/patches
case "${PATCHES:-auto}" in
    1) use_patches=1 ;;
    0) use_patches=0 ;;
    *) case "$DEFCONFIG" in q20*) use_patches=1 ;; *) use_patches=0 ;; esac ;;
esac
want=base
if [ "$use_patches" = 1 ]; then
    if ! ls "$PATCHDIR"/*.patch >/dev/null 2>&1; then
        echo "!! no patches in $PATCHDIR." >&2
        exit 1
    fi
    want=patched-$(cat "$PATCHDIR"/*.patch | sha256sum | cut -c1-16)
fi
STATE_FILE=$K/.git/q20-tree-state
if [ "$(cat "$STATE_FILE" 2>/dev/null || true)" != "$KERNEL_COMMIT $want" ]; then
    echo "== preparing tree: $KERNEL_COMMIT ($want)"
    rm -f "$STATE_FILE"
    git -C "$K" am --abort >/dev/null 2>&1 || true
    git -C "$K" checkout -q -f --detach "$KERNEL_COMMIT"
    if [ "$use_patches" = 1 ]; then
        # git am needs a committer identity; it is not part of the kernel image.
        git -C "$K" -c user.name="bb2droid build" -c user.email=build@localhost \
            am -q "$PATCHDIR"/*.patch
    fi
    echo "$KERNEL_COMMIT $want" > "$STATE_FILE"
fi
HEAD=$(git -C "$K" rev-parse HEAD)

echo "== source: base $KERNEL_COMMIT, state $want, HEAD $HEAD"
echo "== kernel version: $(make -s -C "$K" kernelversion 2>/dev/null)"
echo "== source changes (git status --short):"
git -C "$K" status --short | sed 's/^/   /'
echo "== compiler: $(${CROSS_COMPILE}gcc --version | sed -n 1p)"
echo "== linker: $(${CROSS_COMPILE}ld --version | sed -n 1p)"
echo "== host: $(uname -m), $(gcc --version | sed -n 1p)"

if [ "${CLEAN:-0}" = 1 ]; then
    rm -rf "$O"
fi
mkdir -p "$O"

cd "$K"
# An O= build stops with "not clean" when the source tree has a .config or include/config.
# (Both are git-ignored, so git status does not show them.)
if [ -e "$K/.config" ] || [ -d "$K/include/config" ]; then
    echo "!! $K has leftovers of an in-tree build (.config or include/config)." >&2
    echo "!! Run 'make -C /src/kernel mrproper' in the volume, then build again." >&2
    exit 1
fi
# First-stage initramfs (named by CONFIG_INITRAMFS_SOURCE of q20_defconfig). Its source is
# /tool/initramfs/$INIT_SRC: q20-init.c here, passport-init.c for kernel/msm8974.
INIT_SRC=${INIT_SRC:-q20-init.c}
if [ -f "/tool/initramfs/$INIT_SRC" ]; then
    I=/src/q20-initramfs
    mkdir -p "$I"
    ${CROSS_COMPILE}gcc -march=armv7-a -marm -Os -ffreestanding -fno-stack-protector \
        -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -nostdlib -static \
        -Wl,--build-id=none -o "$I/init.new" "/tool/initramfs/$INIT_SRC"
    # gen_init_cpio records each file's mtime.  A time that changes with every build
    # would change the kernel image, so it is pinned to the time of the base commit.
    # make then cannot notice a content change by the time, so the generated cpio is
    # deleted whenever the content changed.
    if ! cmp -s "$I/init.new" "$I/init"; then
        mv "$I/init.new" "$I/init"
        rm -f "$O"/usr/initramfs_data.cpio* "$O"/usr/.initramfs_data.cpio* "$O"/usr/initramfs_data.o
    else
        rm -f "$I/init.new"
    fi
    touch -d "@$(git -C "$K" log -1 --format=%ct "$KERNEL_COMMIT")" "$I/init"
    sed "s#@INIT@#$I/init#" /tool/initramfs/initramfs.list.in > "$I/initramfs.list.new"
    # Same content: leave the time alone (so the kernel does not regenerate the initramfs).
    if ! cmp -s "$I/initramfs.list.new" "$I/initramfs.list"; then
        mv "$I/initramfs.list.new" "$I/initramfs.list"
    fi
    echo "== initramfs: $I/init $(stat -c %s "$I/init") bytes, sha256 $(sha256sum "$I/init" | cut -c1-16)…"
fi

# Test initramfs (named by CONFIG_INITRAMFS_SOURCE of q20_android_test_defconfig):
# a static busybox (distribution package; source and sha256 in initramfs/test/busybox.source)
# + initramfs/test/init.  Made only when that configuration is built.  The busybox
# package is downloaded once into /src/dl of the volume.
if grep -q '/src/q20-initramfs-test/' "$K/arch/arm/configs/$DEFCONFIG" 2>/dev/null; then
    T=/src/q20-initramfs-test
    DL=/src/dl
    mkdir -p "$T" "$DL"
    . /tool/initramfs/test/busybox.source
    DEB=$DL/$BUSYBOX_DEB_NAME
    if [ "$(sha256sum "$DEB" 2>/dev/null | cut -d' ' -f1)" != "$BUSYBOX_DEB_SHA256" ]; then
        echo "== fetching busybox: $BUSYBOX_DEB_URL"
        python - "$BUSYBOX_DEB_URL" "$DEB.part" <<'PY'
import sys, urllib2
data = urllib2.urlopen(sys.argv[1], timeout=120).read()
open(sys.argv[2], 'wb').write(data)
PY
        if [ "$(sha256sum "$DEB.part" | cut -d' ' -f1)" != "$BUSYBOX_DEB_SHA256" ]; then
            echo "!! sha256 of the downloaded busybox package differs from initramfs/test/busybox.source." >&2
            rm -f "$DEB.part"
            exit 1
        fi
        mv "$DEB.part" "$DEB"
    fi
    rm -rf "$T/deb"
    dpkg-deb -x "$DEB" "$T/deb"
    if [ "$(sha256sum "$T/deb/bin/busybox" | cut -d' ' -f1)" != "$BUSYBOX_BIN_SHA256" ]; then
        echo "!! sha256 of the busybox inside the package differs from initramfs/test/busybox.source." >&2
        exit 1
    fi
    changed=0
    cmp -s "$T/deb/bin/busybox" "$T/busybox" || { cp "$T/deb/bin/busybox" "$T/busybox"; changed=1; }
    cmp -s /tool/initramfs/test/init "$T/init" || { cp /tool/initramfs/test/init "$T/init"; changed=1; }
    rm -rf "$T/deb"
    sed "s#@INIT@#$T/init#; s#@BUSYBOX@#$T/busybox#" /tool/initramfs/test/initramfs.list.in > "$T/initramfs.list.new"
    if ! cmp -s "$T/initramfs.list.new" "$T/initramfs.list"; then
        mv "$T/initramfs.list.new" "$T/initramfs.list"
        changed=1
    else
        rm -f "$T/initramfs.list.new"
    fi
    # As for the first-stage initramfs: times pinned to the base commit, and the
    # generated cpio deleted when the content changed.
    if [ "$changed" = 1 ]; then
        rm -f "$O"/usr/initramfs_data.cpio* "$O"/usr/.initramfs_data.cpio* "$O"/usr/initramfs_data.o
    fi
    touch -d "@$(git -C "$K" log -1 --format=%ct "$KERNEL_COMMIT")" "$T/init" "$T/busybox"
    echo "== test initramfs: busybox $(stat -c %s "$T/busybox") bytes sha256 $(sha256sum "$T/busybox" | cut -c1-16)…, init $(stat -c %s "$T/init") bytes sha256 $(sha256sum "$T/init" | cut -c1-16)…"
    TEST_INITRAMFS=$T
fi

echo "== make $DEFCONFIG"
make O="$O" "$DEFCONFIG"

if [ -n "${CONFIG_FRAGMENT:-}" ]; then
    echo "== configuration fragment: $CONFIG_FRAGMENT"
    # merge_config.sh of 3.4 has no -O and there is no olddefconfig target (both since 3.7).
    # Delete the existing lines of the symbols the fragment names, append the fragment,
    # and let oldconfig settle the result.
    FRAG=/tool/$CONFIG_FRAGMENT
    SYMS=$(sed -n 's/^\(CONFIG_[A-Za-z0-9_]*\)=.*/\1/p; s/^# \(CONFIG_[A-Za-z0-9_]*\) is not set$/\1/p' "$FRAG")
    for sym in $SYMS; do
        sed -i "/^$sym=/d; /^# $sym is not set\$/d" "$O/.config"
    done
    grep -E '^(CONFIG_[A-Za-z0-9_]*=|# CONFIG_[A-Za-z0-9_]* is not set$)' "$FRAG" >> "$O/.config"
    yes '' | make O="$O" oldconfig >/dev/null
    for sym in $SYMS; do
        wanted=$(grep -E "^($sym=|# $sym is not set\$)" "$FRAG" | tail -1)
        got=$(grep -E "^($sym=|# $sym is not set\$)" "$O/.config" | tail -1 || true)
        if [ "$wanted" != "$got" ]; then
            echo "   fragment not applied: wanted '$wanted', got '${got:-nothing}'"
        else
            echo "   $got"
        fi
    done
fi

# Adreno 225 microcode (only when the final configuration, after a fragment, has
# CONFIG_EXTRA_FIRMWARE_DIR="/src/q20-gpu-fw").  The files are not in the repository: the
# user places them in local/gpu-firmware and build.sh mounts that folder as /gpufw.  A
# configuration that needs them never builds without them: every file must be there and
# match gpu-fw.sha256.  The fragment no-gpu-firmware.config empties CONFIG_EXTRA_FIRMWARE
# for a build check without the files (such a kernel cannot start the GPU).
if grep -q '^CONFIG_EXTRA_FIRMWARE_DIR="/src/q20-gpu-fw"$' "$O/.config"; then
    F=/src/q20-gpu-fw
    GPUFW_SHOWN=${GPUFW_HOST:-local/gpu-firmware}
    if [ ! -d /gpufw ]; then
        echo "!! $DEFCONFIG builds the Adreno 225 microcode into the kernel, but the" >&2
        echo "!! microcode folder does not exist: $GPUFW_SHOWN" >&2
        echo "!! Put the files listed in gpu-fw.sha256 there (see README.md, \"GPU microcode\")," >&2
        echo "!! or point GPU_FW_DIR at the folder that has them." >&2
        exit 1
    fi
    mkdir -p "$F"
    # A file left there by an earlier build that gpu-fw.sha256 no longer lists (a225p5_pm4.fw)
    # is removed: a configuration that names it then fails to build instead of taking an
    # unchecked copy.
    for f in "$F"/*; do
        [ -f "$f" ] || continue
        grep -q "^[0-9a-f]\{64\}  ${f##*/}\$" /tool/gpu-fw.sha256 || rm -f "$f"
    done
    while read -r sum name; do
        if [ ! -f "/gpufw/$name" ]; then
            echo "!! $DEFCONFIG needs $name, which is not in $GPUFW_SHOWN (see README.md, \"GPU microcode\")." >&2
            exit 1
        fi
        if [ "$(sha256sum "/gpufw/$name" | cut -d' ' -f1)" != "$sum" ]; then
            echo "!! sha256 of $name in $GPUFW_SHOWN differs from gpu-fw.sha256." >&2
            exit 1
        fi
        cmp -s "/gpufw/$name" "$F/$name" || cp "/gpufw/$name" "$F/$name"
        touch -d "@$(git -C "$K" log -1 --format=%ct "$KERNEL_COMMIT")" "$F/$name"
    done < /tool/gpu-fw.sha256
    echo "== GPU microcode: $(ls "$F" | tr '\n' ' ')"
fi

# Pin the build time, build number, user and host (all four are part of the kernel
# banner) so that the same source and configuration give the same zImage.  The time
# of the base commit is used: commits made by git am carry the time they were
# applied, which differs from machine to machine.
KBUILD_BUILD_TIMESTAMP=$(git -C "$K" log -1 --format=%cd --date=format:'%a %b %e %H:%M:%S UTC %Y' "$KERNEL_COMMIT" 2>/dev/null \
    || git -C "$K" log -1 --format=%cd "$KERNEL_COMMIT")
KBUILD_BUILD_VERSION=1
KBUILD_BUILD_USER=bb2droid
KBUILD_BUILD_HOST=build
export KBUILD_BUILD_TIMESTAMP KBUILD_BUILD_VERSION KBUILD_BUILD_USER KBUILD_BUILD_HOST
echo "== build pinned: $KBUILD_BUILD_USER@$KBUILD_BUILD_HOST #$KBUILD_BUILD_VERSION $KBUILD_BUILD_TIMESTAMP"

echo "== make -j$JOBS $TARGETS"
# shellcheck disable=SC2086
make O="$O" -j"$JOBS" $TARGETS

echo "== results"
cp "$O/arch/arm/boot/zImage" /out/zImage
# With an appended device tree (CONFIG_BUILD_ARM_APPENDED_DTB_IMAGE, kernel/msm8974) the image
# the payload starts is zImage-dtb.
rm -f /out/zImage-dtb
if [ -f "$O/arch/arm/boot/zImage-dtb" ]; then cp "$O/arch/arm/boot/zImage-dtb" /out/zImage-dtb; fi
cp "$O/vmlinux" /out/vmlinux
if [ -f /src/q20-initramfs/init ]; then cp /src/q20-initramfs/init /out/q20-init; fi
if [ -n "${TEST_INITRAMFS:-}" ]; then cp "$TEST_INITRAMFS/initramfs.list" /out/test-initramfs.list; fi
cp "$O/.config" /out/kernel.config
cp "$O/System.map" /out/System.map
if [ -f "$O/arch/arm/boot/Image" ]; then
    cp "$O/arch/arm/boot/Image" /out/Image
fi
{
    echo "base_commit=$KERNEL_COMMIT"
    echo "tree_state=$want"
    echo "phys_offset=$(sed -n 's/^CONFIG_PHYS_OFFSET=//p' "$O/.config")"
    echo "kernelrelease=$(cat "$O/include/config/kernel.release")"
    echo "defconfig=$DEFCONFIG"
    echo "fragment=${CONFIG_FRAGMENT:-}"
    if [ -n "${TEST_INITRAMFS:-}" ]; then
        echo "test_initramfs_busybox_sha256=$(sha256sum "$TEST_INITRAMFS/busybox" | cut -d' ' -f1)"
        echo "test_initramfs_init_sha256=$(sha256sum "$TEST_INITRAMFS/init" | cut -d' ' -f1)"
    fi
    echo "gcc=$(${CROSS_COMPILE}gcc -dumpversion)"
    echo "zImage_size=$(stat -c %s /out/zImage)"
    echo "zImage_sha256=$(sha256sum /out/zImage | cut -d' ' -f1)"
    if [ -f /out/zImage-dtb ]; then
        echo "zImage_dtb_size=$(stat -c %s /out/zImage-dtb)"
        echo "zImage_dtb_sha256=$(sha256sum /out/zImage-dtb | cut -d' ' -f1)"
    fi
    # text data bss dec hex (without the file name, which holds the build directory)
    echo "vmlinux_size=$(${CROSS_COMPILE}size "$O/vmlinux" | awk 'NR == 2 { print $1, $2, $3, $4, $5 }')"
    # Layout of the decompressor and of the kernel proper (used by the loader)
    ${CROSS_COMPILE}nm "$O/vmlinux" | awk '$3=="_text"||$3=="_stext"||$3=="_end"||$3=="__bss_start"||$3=="swapper_pg_dir"||$3=="stext"||$3=="q20_bc_phys_addr"{print "sym_"$3"=0x"$1}'
    # zreladdr is a linker symbol only when AUTO_ZRELADDR is off.
    ${CROSS_COMPILE}nm "$O/arch/arm/boot/compressed/vmlinux" | awk '$3=="_start"||$3=="_edata"||$3=="_end"||$3=="zreladdr"||$3=="_kernel_bss_size"||$3=="q20_bc_param"||$3=="q20_bc_mark"||$3=="restart"{print "zsym_"$3"=0x"$1}'
} > /out/build-info.txt
cat /out/build-info.txt
ls -l /out

#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Bundle for `handoff-loader handoff`: a payload blob with relocation segments plus the segments' bytes.

    pack-bundle.py build -o <bundle> <blob> <segment 0 file> [<segment 1 file> ...]
    pack-bundle.py show <bundle or blob>
    pack-bundle.py split <bundle or blob> <file for the blob part>     (after the checks of show)
    pack-bundle.py selftest

bb10/payload/make-payload.py `build --seg DST:FILE` writes only each segment's destination,
length and checksum into the blob's header (+0xC0, 16 bytes each, under the blob's checksum); the
bytes themselves are not in the blob. The loader needs them on the device, so the file it is given
is:

    [0, H_FILE_SIZE)            the blob, byte for byte
    then for segment 0, 1, ...  its bytes, padded with zeros to a multiple of four

`build` takes the segment files in header order and refuses unless every file has the length and
the checksum of its header entry (so the files must be the ones given to make-payload.py). `show`
checks a bundle the same way the loader does (loader-handoff.h: ow_check_header, ow_bundle_len,
ow_seg_sum, ow_zimage_crumb, ow_atags_ramcon, ow_atags_park and
ow_check_initrd: an ATAG_INITRD2 must name the start and length of a segment of its own) and prints
what it found, with the POSIX cksum that push-blob.sh and loader-stage.sh compare. A blob without
segments is its own bundle.
Runs on the host. Reads and writes only the files named.
"""
import struct
import sys

HDR, O_MAGIC0, O_MAGIC1, O_FILE, O_MEM, O_SUM = 0x200, 0x004, 0x008, 0x014, 0x018, 0x01C
O_ENTRY, O_R0, O_R1, O_R2, O_NSEG, O_SEG, O_RT = 0x074, 0x078, 0x07C, 0x080, 0x084, 0x0C0, 0x180
MAGIC0, MAGIC1, MAX_SEG, BUNDLE_MAX = 0x48443242, 0x424F4C42, 8, 0x00C00000
M32 = 0xFFFFFFFF


class Refused(Exception):
    pass


def u32(data, at):
    return struct.unpack_from("<I", data, at)[0]


def rol1(value):
    return ((value << 1) | (value >> 31)) & M32


def blob_sum(blob):
    h = 0
    for at in range(0, len(blob), 4):
        if O_RT <= at < HDR:
            continue
        h = (rol1(h) + (0 if at == O_SUM else u32(blob, at))) & M32
    return h


def seg_sum(data):
    data = bytes(data) + bytes(-len(data) % 4)
    h = 0
    for at in range(0, len(data), 4):
        h = (rol1(h) + u32(data, at)) & M32
    return h


def posix_cksum(data):
    table = []
    for i in range(256):
        c = i << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04C11DB7) & M32 if c & 0x80000000 else (c << 1) & M32
        table.append(c)
    crc, n = 0, len(data)
    for byte in data:
        crc = ((crc << 8) & M32) ^ table[(crc >> 24) ^ byte]
    while n:
        crc = ((crc << 8) & M32) ^ table[(crc >> 24) ^ (n & 0xFF)]
        n >>= 8
    return crc ^ M32


def header(data):
    """The blob part of `data` and its segment table [(dst, len, sum)]."""
    if len(data) < HDR + 4 or u32(data, O_MAGIC0) != MAGIC0 or u32(data, O_MAGIC1) != MAGIC1:
        raise Refused("not a payload blob (magic)")
    size = u32(data, O_FILE)
    if size < HDR + 4 or size & 3 or size > len(data):
        raise Refused("H_FILE_SIZE 0x%x does not fit the file (0x%x bytes)" % (size, len(data)))
    blob = data[:size]
    if blob_sum(blob) != u32(blob, O_SUM):
        raise Refused("blob checksum 0x%08x, header says 0x%08x" % (blob_sum(blob), u32(blob, O_SUM)))
    count = u32(blob, O_NSEG)
    if count > MAX_SEG:
        raise Refused("H_NSEG %d" % count)
    return blob, [struct.unpack_from("<III", blob, O_SEG + 16 * i) for i in range(count)]


def zimage_crumb(z):
    if len(z) < 0x40 or u32(z, 0x24) != 0x016F2818:
        return "not a zImage"
    if u32(z, 0x30) != 0x42303251:
        return "zImage without the Q20 breadcrumb address block"
    off = u32(z, 0x34)
    if off & 3 or off < 0x40 or off > len(z) - 16 or u32(z, off) != 0x50303251:
        return "breadcrumb block offset 0x%x is wrong" % off
    page = u32(z, off + 4)
    if u32(z, off + 8) != (~page & M32):
        return "breadcrumb block half patched"
    return "breadcrumb page 0x%08x (the loader wants --pmem-base + 0x1000; an MSM8974 loader refuses the block)" % page


def atags_walk(a):
    """(error text or None, command line or None, (start, size) of the last ATAG_INITRD2 or None)."""
    if len(a) < 16 or len(a) & 3 or u32(a, 4) != 0x54410001:
        return "not an ATAG list", None, None
    at, cmd, initrd = 0, None, None
    while True:
        if at + 8 > len(a):
            return "ATAG list without ATAG_NONE", None, None
        words, tag = u32(a, at), u32(a, at + 4)
        if tag == 0 and words == 0:
            break
        if words < 2 or at + 4 * words > len(a):
            return "ATAG list damaged at 0x%x" % at, None, None
        if tag == 0x54410009:
            cmd = bytes(a[at + 8:at + 4 * words]).split(b"\0")[0].decode("ascii", "replace")
        if tag == 0x54420005:
            if words < 4:
                return "ATAG_INITRD2 too short at 0x%x" % at, None, None
            initrd = (u32(a, at + 8), u32(a, at + 12))
        at += 4 * words
    return None, cmd, initrd


def atags_cmdline(a):
    error, cmd, _ = atags_walk(a)
    if error:
        return error
    if cmd is None:
        return "ATAG list without a command line"
    ramcon = [word for word in cmd.split(" ") if word.startswith("q20_ramcon=")]
    park = [word for word in cmd.split(" ") if word.startswith("q20_park=")]
    return 'cmdline "%s"; %s (the loader wants <size>@--pmem-base + 0x40000; an MSM8974 loader wants none); %s' % (
        cmd, ramcon[-1] if ramcon else "NO q20_ramcon=",
        park[-1] + " (the loader wants --park-base)" if park else "no q20_park= (the kernel is not told the park page)")


def describe(data):
    blob, segs = header(data)
    want = len(blob) + sum((length + 3) & ~3 for _, length, _ in segs)
    lines = ["blob part     0x%x bytes, mem_size 0x%x, checksum 0x%08x ok" % (len(blob), u32(blob, O_MEM), u32(blob, O_SUM)),
             "entry         0x%08x r0=0x%x r1=%d r2=0x%08x, %d segments" %
             (u32(blob, O_ENTRY), u32(blob, O_R0), u32(blob, O_R1), u32(blob, O_R2), len(segs))]
    if len(data) != want:
        raise Refused("file is 0x%x bytes, the header describes 0x%x (blob 0x%x + segments)" % (len(data), want, len(blob)))
    if len(data) > BUNDLE_MAX:
        raise Refused("bundle is 0x%x bytes, the loader takes at most 0x%x" % (len(data), BUNDLE_MAX))
    at = len(blob)
    for i, (dst, length, checksum) in enumerate(segs):
        body = data[at:at + length]
        got = seg_sum(body)
        if got != checksum:
            raise Refused("segment %d: checksum 0x%08x, header says 0x%08x" % (i, got, checksum))
        if any(data[at + length:at + ((length + 3) & ~3)]):
            raise Refused("segment %d: padding is not zero" % i)
        note = ""
        if dst == u32(blob, O_ENTRY):
            note = " entry: " + zimage_crumb(body)
        elif dst == u32(blob, O_R2):
            note = " r2: " + atags_cmdline(body)
        lines.append("segment %d     0x%08x..0x%08x len 0x%x checksum 0x%08x ok, at file offset 0x%x%s" %
                     (i, dst, dst + length - 1, length, checksum, at, note))
        at += (length + 3) & ~3
    # the kernel unpacks what ATAG_INITRD2 names, so that must be a segment of its own
    at, tag = len(blob), None
    for dst, length, _ in segs:
        if dst == u32(blob, O_R2):
            tag = atags_walk(data[at:at + length])[2]
        at += (length + 3) & ~3
    if tag:
        match = [i for i, (dst, length, _) in enumerate(segs) if (dst, length) == tag and length and
                 dst not in (u32(blob, O_ENTRY), u32(blob, O_R2))]
        if not match:
            raise Refused("ATAG_INITRD2 names 0x%08x+0x%x, and no segment of its own has that destination and "
                          "length (the loader refuses: ATAG-INITRD-SEGMENT)" % tag)
        lines.append("initrd        ATAG_INITRD2 0x%08x+0x%x = segment %d" % (tag[0], tag[1], match[0]))
    elif len(segs) > 2:
        lines.append("initrd        no ATAG_INITRD2: the kernel uses none of the %d segments as an initrd" % len(segs))
    lines.append("cksum         %d %d" % (posix_cksum(data), len(data)))
    return lines


def build(blob_path, seg_paths):
    data = open(blob_path, "rb").read()
    blob, segs = header(data)
    if len(data) != len(blob):
        raise Refused("%s is longer than its H_FILE_SIZE: give the blob, not a bundle" % blob_path)
    if len(seg_paths) != len(segs):
        raise Refused("the header lists %d segments, %d files given" % (len(segs), len(seg_paths)))
    out = bytearray(blob)
    for i, (path, (dst, length, checksum)) in enumerate(zip(seg_paths, segs)):
        body = open(path, "rb").read()
        if len(body) != length or seg_sum(body) != checksum:
            raise Refused("segment %d (0x%08x): %s has length 0x%x checksum 0x%08x, the header says 0x%x 0x%08x; "
                          "give the files in the order of --seg, the same files" %
                          (i, dst, path, len(body), seg_sum(body), length, checksum))
        out += body + bytes(-len(body) % 4)
    return bytes(out)


def selftest():
    def make(segs, entry=0, r2=0):
        blob = bytearray(HDR + 0x40)
        struct.pack_into("<II", blob, O_MAGIC0, MAGIC0, MAGIC1)
        struct.pack_into("<II", blob, O_FILE, len(blob), 0x1000)
        struct.pack_into("<IIIII", blob, O_ENTRY, entry, 0, 4960, r2, len(segs))
        for i, (dst, body) in enumerate(segs):
            struct.pack_into("<III", blob, O_SEG + 16 * i, dst, len(body), seg_sum(body))
        struct.pack_into("<I", blob, O_SUM, blob_sum(blob))
        return bytes(blob)

    import os
    import tempfile
    z = bytearray(0x101)
    struct.pack_into("<I", z, 0x24, 0x016F2818)
    struct.pack_into("<II", z, 0x30, 0x42303251, 0x40)
    struct.pack_into("<III", z, 0x40, 0x50303251, 0xBFEFC000, ~0xBFEFC000 & M32)
    cmd = b"nosmp q20_ramcon=0x40000@0xBFF3B000\0"
    cmd += bytes(-len(cmd) % 4)
    a = struct.pack("<IIIII", 5, 0x54410001, 0, 0, 0) + struct.pack("<II", 2 + len(cmd) // 4, 0x54410009) + cmd + bytes(8)
    blob = make([(0x92000000, z), (0x90000100, a)], 0x92000000, 0x90000100)
    checks = 0
    with tempfile.TemporaryDirectory() as tmp:
        paths = [os.path.join(tmp, name) for name in ("blob", "z", "a")]
        for path, body in zip(paths, (blob, z, a)):
            open(path, "wb").write(body)
        bundle = build(paths[0], paths[1:])
        assert len(bundle) == len(blob) + 0x104 + len(a) and bundle[len(blob) + 0x101:len(blob) + 0x104] == bytes(3)
        text = "\n".join(describe(bundle))
        assert "breadcrumb page 0xbfefc000" in text and "q20_ramcon=0x40000@0xBFF3B000" in text, text
        checks += 2
        for bad in (bundle[:-4], bundle + bytes(4), bundle[:len(blob) + 8] + b"\1" + bundle[len(blob) + 9:],
                    bundle[:0x20] + b"\xff" + bundle[0x21:]):
            try:
                describe(bad)
                raise AssertionError("accepted a damaged bundle")
            except Refused:
                checks += 1
        for order in ([paths[0], paths[2], paths[1]], [paths[0], paths[1]], [paths[0]] + paths[1:] + [paths[1]]):
            try:
                build(order[0], order[1:])
                raise AssertionError("accepted the wrong files")
            except Refused:
                checks += 1
        assert describe(make([]))[1].endswith("0 segments")
        checks += 1
        # a third segment, ATAG_INITRD2 and q20_park=
        cmd3 = b"nosmp q20_ramcon=0x40000@0xBFF3B000 q20_park=0xBFF7B000\0"
        cmd3 += bytes(-len(cmd3) % 4)
        ird = bytes(range(256)) * 5 + b"\1\2"

        def atags3(start, size):
            return (struct.pack("<IIIII", 5, 0x54410001, 0, 0, 0) + struct.pack("<II", 2 + len(cmd3) // 4, 0x54410009) +
                    cmd3 + struct.pack("<IIII", 4, 0x54420005, start, size) + bytes(8))

        def bundle3(a3, segs3):
            b3 = make(segs3, 0x92000000, 0x90000100)
            return b3 + b"".join(body + bytes(-len(body) % 4) for _, body in segs3)

        good3 = atags3(0x93000000, len(ird))
        text = "\n".join(describe(bundle3(good3, [(0x92000000, z), (0x90000100, good3), (0x93000000, ird)])))
        assert "ATAG_INITRD2 0x93000000+0x502 = segment 2" in text and "q20_park=0xBFF7B000 (the loader wants" in text, text
        checks += 2
        for a3, segs3 in ((atags3(0x93000000, len(ird) - 1), None), (atags3(0x93001000, len(ird)), None),
                          (atags3(0x92000000, len(z)), None), (good3, 2)):
            segs3 = [(0x92000000, z), (0x90000100, a3), (0x93000000, ird)][:segs3]
            try:
                describe(bundle3(a3, segs3))
                raise AssertionError("accepted an ATAG_INITRD2 that names no segment")
            except Refused:
                checks += 1
        plain = "\n".join(describe(bundle3(a, [(0x92000000, z), (0x90000100, a), (0x93000000, ird)])))
        assert "no ATAG_INITRD2: the kernel uses none of the 3 segments" in plain and "no q20_park=" in plain, plain
        checks += 1
    assert seg_sum(b"\1\2\3\4\5") == ((rol1(0x04030201) + 5) & M32) and posix_cksum(b"123456789") == 930766865
    checks += 2
    print("pack-bundle.py selftest: %d checks passed" % checks)


def main(argv):
    try:
        if len(argv) >= 5 and argv[1] == "build" and argv[2] == "-o":
            bundle = build(argv[4], argv[5:])
            print("\n".join(describe(bundle)))
            open(argv[3], "wb").write(bundle)
            print("wrote         %s" % argv[3])
            return 0
        if len(argv) == 3 and argv[1] == "show":
            print("\n".join(describe(open(argv[2], "rb").read())))
            return 0
        if len(argv) == 4 and argv[1] == "split":
            data = open(argv[2], "rb").read()
            describe(data)
            open(argv[3], "wb").write(header(data)[0])
            return 0
        if len(argv) == 2 and argv[1] == "selftest":
            selftest()
            return 0
    except Refused as error:
        print("pack-bundle.py: REFUSED %s" % error, file=sys.stderr)
        return 3
    print(__doc__, file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))

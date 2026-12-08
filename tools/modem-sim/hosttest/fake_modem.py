# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""A simulated modem for the host test of qmi-query. Never copied to a phone.

It writes a shared-memory image laid out as Linux 3.4's smd.c and smd_private.h expect (version
words, heap information, the item table, the SMD channel table, the two half-channel headers and
the FIFO item of each channel) into a regular file, and a 4 KiB file for the IPC register. A
thread then plays the modem's side of one channel: it reads the packets the program writes into
the application processor's half, answers the QMI requests of the allow-list from fixed data,
and can send indications to clients that are not the program's. Values shaped like identifiers
are built at run time and planted where the program must not print them.
"""

import mmap
import struct
import threading
import time

SMEM_SIZE = 0x200000
TOC = 0xD0
HEAP = 0x2100
HALF = 20
PKT_HEADER = 20


def planted(seed, count):
    """A digit string of the given length, made at run time (the source holds no such run)."""
    return ''.join(str((seed + 7 * i) % 10) for i in range(count))


IMEI_LIKE = planted(3, 15)
ICCID_LIKE = planted(8, 19)
PHONE_LIKE = planted(5, 11)
PLANTED = (IMEI_LIKE, ICCID_LIKE, PHONE_LIKE)
CELL_ID = 0x0ABCDEF1            # nine decimal digits

# (index = cid, name, xfer): xfer 1 stream, 2 packet.
CHANNELS = [(0, 'DS', 1), (1, 'DIAG', 2), (3, 'DATA1', 1), (7, 'DATA5_CNTL', 2), (8, 'DATA6_CNTL', 2),
            (9, 'DATA7_CNTL', 2), (10, 'DATA8_CNTL', 2), (11, 'DATA9_CNTL', 2), (12, 'DATA12_CNTL', 2),
            (13, 'DATA13_CNTL', 2), (14, 'DATA14_CNTL', 2), (15, 'DATA15_CNTL', 2), (16, 'DATA16_CNTL', 2),
            (17, 'IPCRTR', 2)]
FIFO = 8192                     # each half


def tlv(t, value):
    return struct.pack('<BH', t, len(value)) + value


def result_ok():
    return tlv(0x02, struct.pack('<HH', 0, 0))


def result_fail(error):
    return tlv(0x02, struct.pack('<HH', 1, error))


def qmux(svc, client, sdu):
    return struct.pack('<BHBBB', 0x01, 5 + len(sdu), 0x80, svc, client) + sdu


def ctl_frame(flags, txn, msg, tlvs):
    return qmux(0, 0, struct.pack('<BBHH', flags, txn, msg, len(tlvs)) + tlvs)


def svc_frame(svc, client, flags, txn, msg, tlvs):
    return qmux(svc, client, struct.pack('<BHHH', flags, txn, msg, len(tlvs)) + tlvs)


class Image:
    """The shared-memory image file and the offsets of every channel."""

    def __init__(self, path, ipc_path, closed=False):
        self.path, self.ipc_path = path, ipc_path
        data = bytearray(SMEM_SIZE)
        struct.pack_into('<I', data, 0x40 + 4 * 8, 0x000B0000)
        struct.pack_into('<I', data, 0x40 + 4 * 9, 0x000B0000)
        cursor = HEAP

        def alloc(item, size):
            nonlocal cursor
            struct.pack_into('<4I', data, TOC + 16 * item, 1, cursor, size, 0)
            off = cursor
            cursor += (size + 7) & ~7
            return off

        table = alloc(13, 64 * 32)
        self.ch = {}
        for n, name, xfer in CHANNELS:
            e = table + 32 * n
            data[e:e + len(name)] = name.encode()
            struct.pack_into('<3I', data, e + 20, n, 0 | xfer << 8, 1)
            info = alloc(14 + n, 2 * HALF)
            fifo = alloc(338 + n, 2 * FIFO)
            state = 0 if closed and name == 'DATA5_CNTL' else 2
            struct.pack_into('<I', data, info, 2)
            struct.pack_into('<I', data, info + HALF, state)
            self.ch[name] = {'send': info, 'recv': info + HALF, 'tx': fifo, 'rx': fifo + FIFO}
        struct.pack_into('<4I', data, 0xC0, 1, cursor, SMEM_SIZE - cursor, 0)
        with open(path, 'wb') as f:
            f.write(data)
        with open(ipc_path, 'wb') as f:
            f.write(bytes(4096))

    def snapshot(self):
        with open(self.path, 'rb') as f:
            return f.read()

    def allowed_offsets(self, name):
        """Byte offsets either side may write for one channel."""
        c = self.ch[name]
        allowed = set(range(c['tx'], c['tx'] + 2 * FIFO))
        for half in (c['send'], c['recv']):
            allowed.update((half + 8, half + 9))                # fHEAD, fTAIL
            allowed.update(range(half + 12, half + 20))         # tail, head
        return allowed


class Modem(threading.Thread):
    """Plays the modem's side of one channel until stop() is called."""

    def __init__(self, image, channel='DATA5_CNTL', mode='normal', start_at=0):
        super().__init__(daemon=True)
        self.image, self.mode = image, mode
        self.c = image.ch[channel]
        self.requests = []       # (svc, client, msg) in order
        self.notifies = 0
        self.clients = {}
        self.next_client = 5     # the clients BB10 had are 1-4
        self.halt = threading.Event()
        self.error = None
        self.f = open(image.path, 'r+b')
        self.m = mmap.mmap(self.f.fileno(), SMEM_SIZE)
        self.fi = open(image.ipc_path, 'r+b')
        self.mi = mmap.mmap(self.fi.fileno(), 4096)
        if start_at:
            for half in (self.c['send'], self.c['recv']):
                struct.pack_into('<II', self.m, half + 12, start_at, start_at)

    # --- FIFO helpers -------------------------------------------------------------------
    def word(self, off):
        return struct.unpack_from('<I', self.m, off)[0]

    def put(self, data):
        """Writes one packet into the modem's half and moves its head."""
        recv, rx, mask = self.c['recv'], self.c['rx'], FIFO - 1
        head, tail = self.word(recv + 16), self.word(recv + 12)
        packet = struct.pack('<5I', len(data), 0, 0, 0, 0) + data
        if mask - ((head - tail) & mask) < len(packet):
            return False
        for i, b in enumerate(packet):
            self.m[rx + ((head + i) & mask)] = b
        struct.pack_into('<I', self.m, recv + 16, (head + len(packet)) & mask)
        self.m[recv + 8] = 1
        return True

    def put_raw(self, data):
        recv, rx, mask = self.c['recv'], self.c['rx'], FIFO - 1
        head = self.word(recv + 16)
        for i, b in enumerate(data):
            self.m[rx + ((head + i) & mask)] = b
        struct.pack_into('<I', self.m, recv + 16, (head + len(data)) & mask)

    def take(self):
        """Reads one packet the program wrote, or None."""
        send, tx, mask = self.c['send'], self.c['tx'], FIFO - 1
        head, tail = self.word(send + 16), self.word(send + 12)
        if ((head - tail) & mask) < PKT_HEADER:
            return None
        hdr = bytes(self.m[tx + ((tail + i) & mask)] for i in range(PKT_HEADER))
        length = struct.unpack('<I', hdr[:4])[0]
        if hdr[4:] != bytes(16) or ((head - tail) & mask) < PKT_HEADER + length:
            raise AssertionError('the program wrote something that is not a packet')
        data = bytes(self.m[tx + ((tail + PKT_HEADER + i) & mask)] for i in range(length))
        struct.pack_into('<I', self.m, send + 12, (tail + PKT_HEADER + length) & mask)
        self.m[self.c['recv'] + 9] = 1
        return data

    # --- content --------------------------------------------------------------------------
    def indication(self):
        """An indication to a client BB10 had, carrying identifier-shaped values."""
        tlvs = tlv(0x10, PHONE_LIKE.encode()) + tlv(0x1E, struct.pack('<I', CELL_ID))
        return svc_frame(3, 1, 0x04, 0, 0x0051, tlvs)

    def stale(self):
        self.put(self.indication())
        self.put(svc_frame(11, 2, 0x04, 0, 0x0032, tlv(0x10, ICCID_LIKE.encode())))
        self.put(svc_frame(1, 3, 0x04, 0, 0x0001, bytes(5000)))       # longer than the program keeps

    def answer(self, data):
        if len(data) < 6 or data[0] != 0x01 or struct.unpack('<H', data[1:3])[0] != len(data) - 1:
            raise AssertionError('not a QMUX frame')
        svc, client = data[4], data[5]
        if svc == 0:
            flags, txn, msg, length = struct.unpack('<BBHH', data[6:12])
            body = data[12:12 + length]
        else:
            flags, txn, msg, length = struct.unpack('<BHHH', data[6:13])
            body = data[13:13 + length]
        if flags != 0 or len(body) != length:
            raise AssertionError('not a request')
        self.requests.append((svc, client, msg))
        if self.mode == 'silent':
            return
        self.put(self.indication())
        if svc == 0:
            self.put(ctl_frame(0x01, txn, msg, self.ctl(msg, body)))
            return
        if self.clients.get(svc) != client:
            self.put(svc_frame(svc, client, 0x02, txn, msg, result_fail(0x0022)))
            return
        self.put(svc_frame(svc, client, 0x02, txn, msg, self.service(svc, msg)))

    def ctl(self, msg, body):
        if msg == 0x0021:
            services = [(0, 1, 5), (1, 1, 12), (2, 1, 7), (3, 1, 25), (5, 1, 8), (9, 2, 6), (11, 1, 14),
                        (12, 1, 3), (224, 2, 9)]
            value = bytes([len(services)]) + b''.join(struct.pack('<BHH', *s) for s in services)
            return result_ok() + tlv(0x01, value) + tlv(0x10, ('build ' + IMEI_LIKE).encode())
        if msg == 0x0022:
            svc = body[3]
            self.clients[svc] = self.next_client
            self.next_client += 1
            return result_ok() + tlv(0x01, bytes([svc, self.clients[svc]]))
        if msg == 0x0023:
            svc, client = body[3], body[4]
            if self.clients.get(svc) == client:
                del self.clients[svc]
                return result_ok()
            return result_fail(0x0005)
        return result_fail(0x0001)

    def service(self, svc, msg):
        if (svc, msg) == (2, 0x002D):
            return result_ok() + tlv(0x01, b'\x00') + tlv(0x11, b'\x00')
        if (svc, msg) == (2, 0x0020):
            value = struct.pack('<IIBBB', 50000000, 100000000, 3, 2, 3) + bytes([4, 5, 8])
            return result_ok() + tlv(0x01, value)
        if (svc, msg) == (3, 0x0024):
            if self.mode == 'nas-fail':
                return result_fail(0x0010)
            plmn = struct.pack('<HHB', 450, 5, 14) + ('Op ' + PHONE_LIKE).encode()
            return (result_ok() + tlv(0x01, bytes([1, 1, 1, 2, 1, 8])) + tlv(0x10, b'\x01') +
                    tlv(0x11, bytes([1, 11])) + tlv(0x12, plmn) + tlv(0x1D, struct.pack('<H', 4660)) +
                    tlv(0x1E, struct.pack('<I', CELL_ID)))
        if (svc, msg) == (3, 0x0020):
            return (result_ok() + tlv(0x01, struct.pack('<bB', -85, 8)) + tlv(0x16, struct.pack('<bB', -10, 8)) +
                    tlv(0x17, struct.pack('<h', 120)) + tlv(0x18, struct.pack('<h', -95)))
        if (svc, msg) == (11, 0x002F):
            aid = bytes.fromhex(ICCID_LIKE[:16])
            app = bytes([2, 7, 0, 0, 0, 0, len(aid)]) + aid + bytes([0, 2, 3, 10, 1, 3, 10])
            value = struct.pack('<4H', 0, 0xFFFF, 0xFFFF, 0xFFFF) + bytes([1]) + bytes([1, 0, 3, 10, 0, 1]) + app
            return result_ok() + tlv(0x10, value)
        return result_fail(0x0047)

    # --- loop -------------------------------------------------------------------------------
    def run(self):
        try:
            self.loop()
        except Exception as error:  # reported by the test, which checks self.error
            self.error = repr(error)

    def loop(self):
        while not self.halt.is_set():
            if struct.unpack_from('<I', self.mi, 8)[0]:
                if struct.unpack_from('<I', self.mi, 8)[0] != 8:
                    raise AssertionError('IPC register written with another bit')
                self.notifies += 1
                struct.pack_into('<I', self.mi, 8, 0)
            data = self.take()
            if data is None:
                time.sleep(0.0005)
                continue
            self.answer(data)

    def stop(self):
        self.halt.set()
        if self.ident is not None:
            self.join(5)
        self.m.flush()
        self.m.close()
        self.mi.close()
        self.f.close()
        self.fi.close()

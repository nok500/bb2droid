// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
//
// qmi-query: asks the modem a short, fixed list of status questions over one of the QMUX control
// channels BB10 left open, from the root shell of the test kernel, after the handoff.
//
// The test kernel registers no SMD driver, so the program reaches the channel itself: it maps the
// shared memory (SMEM, 0x80000000, 2 MiB) through /dev/mem, finds the channel in the SMD channel
// table, and speaks the SMD packet protocol on it (arch/arm/mach-msm/smd.c of Linux 3.4: the two
// half-channel headers, the FIFO item split in two halves, a 20-byte packet header). It signals
// the modem the way smd.c does on the MSM8960: bit 3 of the APCS IPC register (0x02011008). On
// the channel it speaks QMUX and QMI.
//
// Commands (one item per output line, "QMIQ ...", last line "QMIQ RESULT rc=<n> <word>"):
//   channels                         read only: SMEM header and the state of the ten QMUX
//                                    control channels and of IPCRTR. Maps SMEM read-only and
//                                    never maps the IPC register
//   query [-c <channel>] [-t <ms>] [<item>...]
//                                    sends the questions of the items, in order (default: all):
//                                      version  CTL get version info (services and versions)
//                                      opmode   DMS get operating mode
//                                      caps     DMS get device capabilities
//                                      serving  NAS get serving system
//                                      signal   NAS get signal strength
//                                      card     UIM get card status
//                                    -c one of DATA5_CNTL..DATA9_CNTL, DATA12_CNTL..DATA16_CNTL
//                                    (default DATA5_CNTL); -t the wait for each answer, 200..10000
//                                    ms (default 3000)
//
// What query writes, and nothing else:
//   - in the channel's FIFO item (SMEM 338+cid), its own packets in the half the application
//     processor writes; in the channel item (SMEM 14+cid), the head index and fHEAD of the
//     application processor's half and, after reading, the tail index of the modem's half and
//     fTAIL of the application processor's half;
//   - the value 1<<3 to the APCS IPC register 0x02011008, which raises the modem's SMD interrupt.
// The messages it can send are the eight of the allow-list below and nothing else: CTL get
// version info, get client ID and release client ID, and the five questions. A client ID is
// asked for each service used and given back at the end. No message that changes the modem's
// state, its settings, the SIM or the network is in the list, and qmi_send() refuses any other.
//
// Output carries no identifier: nothing the modem sends is printed as text. Every printed
// value is a word from this file or a number of at most six digits; a longer number prints as
// '#'. Packets that are not the answer (for example indications to the clients BB10 had) are
// counted, not printed. The operator name, the cell, the SIM's application identifier and the
// numbers of the card are never decoded.
//
// With -DQMI_QUERY_HOST the same file builds for a computer: SMEM and the IPC register are then
// regular files named by --smem and --ipc (only in that build). hosttest/ uses that build with a
// simulated modem.

#ifdef QMI_QUERY_HOST
// glibc declares nanosleep, clock_gettime and CLOCK_MONOTONIC under -std=c11 only when the
// file asks for POSIX; macOS declares them regardless.
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#endif

typedef __UINT8_TYPE__ u8;
typedef __UINT16_TYPE__ u16;
typedef __UINT32_TYPE__ u32;
typedef __INT8_TYPE__ i8;
typedef __INT16_TYPE__ i16;
typedef __INT32_TYPE__ i32;
typedef __UINT64_TYPE__ u64;
typedef __SIZE_TYPE__ usize;

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

// ---------------------------------------------------------------------------------------------
// Addresses and layout (Linux 3.4: include/mach/msm_iomap-8960.h, smd_private.h, msm_smsm.h,
// smd.c, devices-8960.c)

#define SMEM_PHYS 0x80000000u
#define SMEM_SIZE 0x00200000u
#define IPC_PHYS 0x02011000u          // MSM8960_APCS_GCC_PHYS
#define IPC_PAGE 0x1000u
#define IPC_OFFSET 0x8u               // smd_int.out_offset of the modem edge
#define IPC_MODEM_SMD (1u << 3)       // smd_int.out_bit_pos of the modem edge

#define SMEM_VERSION_OFFSET 0x40u     // proc_comm[4] first, then version[32]
#define SMEM_HEAP_OFFSET 0xC0u        // initialized, free_offset, heap_remaining, reserved
#define SMEM_TOC_OFFSET 0xD0u         // heap_toc[]: allocated, offset, size, reserved
#define SMEM_VERSION 0x000Bu          // upper half of the apps (8) or modem (9) version word
#define ITEM_CHANNEL_ALLOC_TBL 13u
#define ITEM_SMD_BASE 14u
#define ITEM_SMD_FIFO_BASE 338u
#define ITEM_LAST 425u
#define CHANNELS 64u
#define ALLOC_ENTRY 32u               // name[20], cid, type, ref_count
#define HALF 20u                      // struct smd_half_channel
#define HALF_STATE 0u
#define HALF_FHEAD 8u
#define HALF_FTAIL 9u
#define HALF_FBLOCKREADINTR 11u
#define HALF_TAIL 12u
#define HALF_HEAD 16u
#define SS_OPENED 2u
#define EDGE_APPS_MODEM 0u
#define PKT_HEADER 20u                // SMD_HEADER_SIZE: length, then four zero words

// ---------------------------------------------------------------------------------------------
// QMI message identifiers (public QMI definitions as in libqmi's data files)

#define SVC_CTL 0x00
#define SVC_WDS 0x01
#define SVC_DMS 0x02
#define SVC_NAS 0x03
#define SVC_UIM 0x0B

#define CTL_GET_VERSION_INFO 0x0021
#define CTL_GET_CLIENT_ID 0x0022
#define CTL_RELEASE_CLIENT_ID 0x0023
#define DMS_GET_CAPABILITIES 0x0020
#define DMS_GET_OPERATING_MODE 0x002D
#define NAS_GET_SIGNAL_STRENGTH 0x0020
#define NAS_GET_SERVING_SYSTEM 0x0024
#define UIM_GET_CARD_STATUS 0x002F

// The allow-list: the only (service, message) pairs qmi_send() writes to the channel.
static const struct allowed {
    u8 svc;
    u16 msg;
} ALLOW[] = {
    { SVC_CTL, CTL_GET_VERSION_INFO },   { SVC_CTL, CTL_GET_CLIENT_ID },
    { SVC_CTL, CTL_RELEASE_CLIENT_ID },  { SVC_DMS, DMS_GET_OPERATING_MODE },
    { SVC_DMS, DMS_GET_CAPABILITIES },   { SVC_NAS, NAS_GET_SERVING_SYSTEM },
    { SVC_NAS, NAS_GET_SIGNAL_STRENGTH }, { SVC_UIM, UIM_GET_CARD_STATUS },
};

// The ten control channels BB10's QMUX server opens (libqmux_server_v1: rmnet0-9).
static const char *const QMUX_CHANNELS[] = {
    "DATA5_CNTL", "DATA6_CNTL", "DATA7_CNTL", "DATA8_CNTL", "DATA9_CNTL",
    "DATA12_CNTL", "DATA13_CNTL", "DATA14_CNTL", "DATA15_CNTL", "DATA16_CNTL",
};

#define WAIT_MS_DEFAULT 3000u
#define WAIT_MS_MIN 200u
#define WAIT_MS_MAX 10000u
#define POLL_MS 2u
#define MAX_PACKET 4096u        // longer packets are skipped, not stored
#define MAX_STALE 512u          // packets waiting before the first question, at most
#define RUN_MS_MAX 60000u       // the whole query run

enum {
    RC_OK = 0,
    RC_USAGE = 2,
    RC_OPEN = 3,        // /dev/mem or the files could not be opened or mapped
    RC_LAYOUT = 4,      // SMEM not recognised, channel missing or not as expected
    RC_STATE = 5,       // channel not open on both sides
    RC_DESYNC = 6,      // the modem's FIFO holds something that is not a packet
    RC_NO_ANSWER = 7,   // the modem did not answer in time
    RC_REFUSED = 8,     // message not on the allow-list (never sent)
    RC_NO_ROOM = 9,     // the FIFO toward the modem is full
    RC_QMI = 10,        // the answer was a QMI failure or could not be decoded
};

// ---------------------------------------------------------------------------------------------
// System interface

#ifdef QMI_QUERY_HOST
#define MEM_PATH "/dev/null" // never used in the host build: --smem and --ipc name the files
static long sys_open(const char *path, int writable)
{
    int fd = open(path, (writable ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    return fd < 0 ? -errno : fd;
}
static long sys_close(long fd) { return close((int)fd) < 0 ? -errno : 0; }
static long sys_write(long fd, const void *buf, u32 n)
{
    long r = (long)write((int)fd, buf, n);
    return r < 0 ? -errno : r;
}
// Host files are mapped from offset 0; the physical address only selects the file.
static volatile u8 *sys_map(long fd, u32 phys, u32 size, int writable)
{
    (void)phys;
    void *p = mmap(0, size, PROT_READ | (writable ? PROT_WRITE : 0), MAP_SHARED, (int)fd, 0);
    return p == MAP_FAILED ? 0 : (volatile u8 *)p;
}
static void sys_unmap(volatile u8 *p, u32 size) { munmap((void *)p, size); }
static void sleep_ms(u32 ms)
{
    struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    nanosleep(&ts, 0);
}
static u32 now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u32)ts.tv_sec * 1000u + (u32)ts.tv_nsec / 1000000u;
}
static void barrier(void) { __sync_synchronize(); }
#else // ARM Linux, EABI

#define MEM_PATH "/dev/mem"
#define NR_WRITE 4
#define NR_OPEN 5
#define NR_CLOSE 6
#define NR_MUNMAP 91
#define NR_NANOSLEEP 162
#define NR_MMAP2 192
#define NR_EXIT_GROUP 248
#define NR_CLOCK_GETTIME 263
#define O_RDONLY_SYNC_CLOEXEC 0x81000 // O_RDONLY | O_SYNC | O_CLOEXEC
#define O_RDWR_SYNC_CLOEXEC 0x81002   // O_RDWR | O_SYNC | O_CLOEXEC
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1

struct k_timespec {
    long tv_sec;
    long tv_nsec;
};

static long sc(long n, long a, long b, long c)
{
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2) : "memory", "cc");
    return r0;
}

static long sc6(long n, long a, long b, long c, long d, long e, long f)
{
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5)
                     : "memory", "cc");
    return r0;
}

static long sys_open(const char *path, int writable)
{
    return sc(NR_OPEN, (long)path, writable ? O_RDWR_SYNC_CLOEXEC : O_RDONLY_SYNC_CLOEXEC, 0);
}
static long sys_close(long fd) { return sc(NR_CLOSE, fd, 0, 0); }
static long sys_write(long fd, const void *buf, u32 n) { return sc(NR_WRITE, fd, (long)buf, (long)n); }
static volatile u8 *sys_map(long fd, u32 phys, u32 size, int writable)
{
    long r = sc6(NR_MMAP2, 0, (long)size, PROT_READ | (writable ? PROT_WRITE : 0), MAP_SHARED, fd,
                 (long)(phys >> 12));
    return (r < 0 && r > -4096) ? 0 : (volatile u8 *)r;
}
static void sys_unmap(volatile u8 *p, u32 size) { sc(NR_MUNMAP, (long)p, (long)size, 0); }
static void sleep_ms(u32 ms)
{
    struct k_timespec ts = { (long)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    sc(NR_NANOSLEEP, (long)&ts, 0, 0);
}
static u32 now_ms(void)
{
    struct k_timespec ts = { 0, 0 };
    sc(NR_CLOCK_GETTIME, 1, (long)&ts, 0); // CLOCK_MONOTONIC
    return (u32)ts.tv_sec * 1000u + (u32)ts.tv_nsec / 1000000u;
}
static void barrier(void) { __asm__ volatile("dmb" ::: "memory"); }

__attribute__((noreturn)) static void sys_exit(int code)
{
    for (;;)
        sc(NR_EXIT_GROUP, code, 0, 0);
}

void *memset(void *dst, int c, usize n);
void *memcpy(void *dst, const void *src, usize n);
u32 __aeabi_uidiv(u32 n, u32 d);
u64 __aeabi_uidivmod(u32 n, u32 d);

__attribute__((used)) void *memset(void *dst, int c, usize n)
{
    volatile u8 *p = dst;
    while (n--)
        *p++ = (u8)c;
    return dst;
}

__attribute__((used)) void *memcpy(void *dst, const void *src, usize n)
{
    volatile u8 *d = dst;
    const u8 *s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}

static u32 udivmod32(u32 n, u32 d, u32 *rem)
{
    u32 q = 0, r = 0;
    if (!d) {
        *rem = 0;
        return 0;
    }
    for (int i = 31; i >= 0; i--) {
        u32 carry = r >> 31;
        r = (r << 1) | ((n >> i) & 1u);
        if (carry || r >= d) {
            r -= d;
            q |= 1u << i;
        }
    }
    *rem = r;
    return q;
}

__attribute__((used)) u32 __aeabi_uidiv(u32 n, u32 d)
{
    u32 r;
    return udivmod32(n, d, &r);
}

__attribute__((used)) u64 __aeabi_uidivmod(u32 n, u32 d)
{
    u32 r, q = udivmod32(n, d, &r);
    return (u64)q | ((u64)r << 32);
}
#endif

// ---------------------------------------------------------------------------------------------
// Output: buffered, one item per line. Numbers above 999999 print as '#'.

static char obuf[4096];
static u32 olen;

static void out_flush(void)
{
    u32 done = 0;
    while (done < olen) {
        long r = sys_write(1, obuf + done, olen - done);
        if (r <= 0)
            break;
        done += (u32)r;
    }
    olen = 0;
}

static void o_c(char c)
{
    if (olen == sizeof(obuf))
        out_flush();
    obuf[olen++] = c;
}

static void o_s(const char *s)
{
    while (*s)
        o_c(*s++);
}

static void o_u(u32 v)
{
    char t[12];
    int n = 0;
    if (v > 999999u) {
        o_c('#');
        return;
    }
    do {
        t[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (n)
        o_c(t[--n]);
}

static void o_i(i32 v)
{
    if (v < 0) {
        o_c('-');
        o_u(0u - (u32)v);
    } else {
        o_u((u32)v);
    }
}

static void o_hex16(u32 v)
{
    static const char hex[] = "0123456789abcdef";
    o_s("0x");
    for (int s = 12; s >= 0; s -= 4)
        o_c(hex[(v >> s) & 15u]);
}

static void o_begin(const char *what)
{
    o_s("QMIQ ");
    o_s(what);
}

static void o_kv_u(const char *k, u32 v)
{
    o_c(' ');
    o_s(k);
    o_c('=');
    o_u(v);
}

static void o_kv_i(const char *k, i32 v)
{
    o_c(' ');
    o_s(k);
    o_c('=');
    o_i(v);
}

static void o_kv_s(const char *k, const char *v)
{
    o_c(' ');
    o_s(k);
    o_c('=');
    o_s(v);
}

static void o_end(void) { o_c('\n'); }

static const char *name_of(const char *const *names, u32 count, u32 v)
{
    return v < count ? names[v] : "other";
}

static int result(int rc, const char *word)
{
    o_begin("RESULT");
    o_kv_u("rc", (u32)rc);
    o_c(' ');
    o_s(word);
    o_end();
    out_flush();
    return rc;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int parse_u32(const char *s, u32 *v)
{
    u32 r = 0;
    if (!*s)
        return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || r > 100000000u)
            return 0;
        r = r * 10u + (u32)(*s - '0');
    }
    *v = r;
    return 1;
}

// ---------------------------------------------------------------------------------------------
// Shared memory access. All access is to mapped device memory: bytes, or aligned words.

static volatile u8 *smem;
static volatile u8 *ipc;

static u32 rd32(u32 off) { return *(volatile u32 *)(smem + off); }
static void wr32(u32 off, u32 v) { *(volatile u32 *)(smem + off) = v; }

// Returns the offset of an allocated item in the main SMEM area and its size, or 0.
static u32 item(u32 n, u32 *size)
{
    u32 e = SMEM_TOC_OFFSET + 16u * n;
    u32 allocated = rd32(e), off = rd32(e + 4u), sz = rd32(e + 8u), aux = rd32(e + 12u);
    if (n > ITEM_LAST || allocated != 1u || (aux & 0xFFFFFFFCu) || (off & 3u) || !sz ||
        off >= SMEM_SIZE || sz > SMEM_SIZE - off || off < SMEM_TOC_OFFSET + 16u * (ITEM_LAST + 1u))
        return 0;
    *size = sz;
    return off;
}

static int layout_ok(void)
{
    u32 init = rd32(SMEM_HEAP_OFFSET);
    u32 apps = rd32(SMEM_VERSION_OFFSET + 4u * 8u), modem = rd32(SMEM_VERSION_OFFSET + 4u * 9u);
    return init == 1u && ((apps >> 16) == SMEM_VERSION || (modem >> 16) == SMEM_VERSION);
}

struct channel {
    u32 cid, type;
    u32 send, recv;     // offsets of the two half-channel headers
    u32 tx, rx;         // offsets of the two FIFO halves
    u32 fifo;           // size of each half, a power of two
};

static int name_is(u32 entry, const char *name)
{
    u32 i;
    for (i = 0; i < 20u; i++) {
        char c = (char)smem[entry + i];
        if (c != name[i])
            return 0;
        if (!c)
            return 1;
    }
    return 0;
}

// 0 found, 1 not in the table, -1 layout not as expected.
static int find_channel(const char *name, struct channel *ch)
{
    u32 size, tbl = item(ITEM_CHANNEL_ALLOC_TBL, &size), n;
    if (!tbl)
        return -1;
    for (n = 0; n < CHANNELS && (n + 1u) * ALLOC_ENTRY <= size; n++) {
        u32 e = tbl + n * ALLOC_ENTRY;
        if (!name_is(e, name))
            continue;
        u32 cid = rd32(e + 20u), type = rd32(e + 24u), isz, fsz;
        if (cid != n || (type & 0xFFu) != EDGE_APPS_MODEM)
            return -1;
        u32 info = item(ITEM_SMD_BASE + cid, &isz), fifo = item(ITEM_SMD_FIFO_BASE + cid, &fsz);
        if (!info || isz != 2u * HALF || !fifo || fsz < 64u || (fsz & (fsz - 1u)))
            return -1;
        ch->cid = cid;
        ch->type = type;
        ch->send = info;                // ch0: the edge's local processor, the apps
        ch->recv = info + HALF;         // ch1: the modem
        ch->fifo = fsz / 2u;
        ch->tx = fifo;
        ch->rx = fifo + fsz / 2u;
        return 0;
    }
    return 1;
}

static int is_packet_channel(const struct channel *ch)
{
    u32 xfer = (ch->type >> 8) & 0xFu; // smd.c smd_is_packet()
    if (xfer == 1u)
        return 0;
    if (xfer == 2u)
        return 1;
    return ch->cid > 4u || ch->cid == 1u;
}

static const char *const STATES[] = { "closed", "opening", "opened", "flushing", "closing",
                                      "reset", "reset_opening" };

static void print_channel(const char *name, const struct channel *ch)
{
    u32 mask = ch->fifo - 1u;
    u32 sh = rd32(ch->send + HALF_HEAD), st = rd32(ch->send + HALF_TAIL);
    u32 rh = rd32(ch->recv + HALF_HEAD), rt = rd32(ch->recv + HALF_TAIL);
    o_begin("channel");
    o_kv_s("name", name);
    o_kv_u("cid", ch->cid);
    o_kv_s("xfer", is_packet_channel(ch) ? "packet" : "stream");
    o_kv_u("fifo", ch->fifo);
    o_kv_s("apps", name_of(STATES, COUNT(STATES), rd32(ch->send + HALF_STATE)));
    o_kv_s("modem", name_of(STATES, COUNT(STATES), rd32(ch->recv + HALF_STATE)));
    if (sh < ch->fifo && st < ch->fifo && rh < ch->fifo && rt < ch->fifo) {
        o_kv_u("to_modem_waiting", (sh - st) & mask);
        o_kv_u("from_modem_waiting", (rh - rt) & mask);
        o_kv_s("from_modem_full", ((rh - rt) & mask) >= mask - PKT_HEADER ? "yes" : "no");
    } else {
        o_kv_s("indexes", "out_of_range");
    }
    o_kv_u("apps_fhead", smem[ch->send + HALF_FHEAD]);
    o_kv_u("apps_ftail", smem[ch->send + HALF_FTAIL]);
    o_kv_u("modem_fhead", smem[ch->recv + HALF_FHEAD]);
    o_kv_u("modem_ftail", smem[ch->recv + HALF_FTAIL]);
    o_end();
}

// ---------------------------------------------------------------------------------------------
// SMD packets on the channel

static struct channel cur;
static u32 packets_skipped, bytes_skipped;

static void notify_modem(void)
{
    barrier();
    *(volatile u32 *)(ipc + IPC_OFFSET) = IPC_MODEM_SMD;
    barrier();
}

static int indexes_ok(void)
{
    return rd32(cur.send + HALF_HEAD) < cur.fifo && rd32(cur.send + HALF_TAIL) < cur.fifo &&
           rd32(cur.recv + HALF_HEAD) < cur.fifo && rd32(cur.recv + HALF_TAIL) < cur.fifo;
}

// The only function that writes packet bytes. Called only by qmi_send().
static int smd_write_packet(const u8 *data, u32 len)
{
    u32 mask = cur.fifo - 1u;
    u32 head = rd32(cur.send + HALF_HEAD), tail = rd32(cur.send + HALF_TAIL), i;
    if (head >= cur.fifo || tail >= cur.fifo)
        return RC_DESYNC;
    if (mask - ((head - tail) & mask) < PKT_HEADER + len)
        return RC_NO_ROOM;
    u8 hdr[PKT_HEADER];
    for (i = 0; i < PKT_HEADER; i++)
        hdr[i] = 0;
    hdr[0] = (u8)len;
    hdr[1] = (u8)(len >> 8);
    for (i = 0; i < PKT_HEADER; i++)
        smem[cur.tx + ((head + i) & mask)] = hdr[i];
    for (i = 0; i < len; i++)
        smem[cur.tx + ((head + PKT_HEADER + i) & mask)] = data[i];
    barrier();
    wr32(cur.send + HALF_HEAD, (head + PKT_HEADER + len) & mask);
    barrier();
    smem[cur.send + HALF_FHEAD] = 1;
    notify_modem();
    return RC_OK;
}

// Reads one packet from the modem's half into buf. 0 = a packet (*len set; longer than cap:
// skipped, *len = 0), 1 = nothing complete yet, -1 = not a packet.
static int smd_read_packet(u8 *buf, u32 cap, u32 *len)
{
    u32 mask = cur.fifo - 1u;
    u32 head = rd32(cur.recv + HALF_HEAD), tail = rd32(cur.recv + HALF_TAIL), i;
    if (head >= cur.fifo || tail >= cur.fifo)
        return -1;
    u32 avail = (head - tail) & mask;
    if (avail < PKT_HEADER)
        return 1;
    u32 w[5];
    for (i = 0; i < 5u; i++) {
        u32 b0 = smem[cur.rx + ((tail + 4u * i) & mask)];
        u32 b1 = smem[cur.rx + ((tail + 4u * i + 1u) & mask)];
        u32 b2 = smem[cur.rx + ((tail + 4u * i + 2u) & mask)];
        u32 b3 = smem[cur.rx + ((tail + 4u * i + 3u) & mask)];
        w[i] = b0 | b1 << 8 | b2 << 16 | b3 << 24;
    }
    if (!w[0] || w[0] > mask - PKT_HEADER || w[1] || w[2] || w[3] || w[4])
        return -1;
    if (avail < PKT_HEADER + w[0])
        return 1;
    if (w[0] <= cap) {
        for (i = 0; i < w[0]; i++)
            buf[i] = smem[cur.rx + ((tail + PKT_HEADER + i) & mask)];
        *len = w[0];
    } else {
        *len = 0;
        bytes_skipped += w[0];
    }
    barrier();
    wr32(cur.recv + HALF_TAIL, (tail + PKT_HEADER + w[0]) & mask);
    barrier();
    smem[cur.send + HALF_FTAIL] = 1;
    if (!smem[cur.recv + HALF_FBLOCKREADINTR])
        notify_modem();
    return 0;
}

// ---------------------------------------------------------------------------------------------
// QMUX and QMI

static u8 pkt[MAX_PACKET];
static u8 ctl_txn;
static u16 svc_txn;

static u16 le16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static u32 le32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

static int allowed(u8 svc, u16 msg)
{
    for (u32 i = 0; i < COUNT(ALLOW); i++)
        if (ALLOW[i].svc == svc && ALLOW[i].msg == msg)
            return 1;
    return 0;
}

// Builds and writes one request: QMUX header, then the CTL or service header and the TLVs.
static int qmi_send(u8 svc, u8 client, u16 msg, const u8 *tlvs, u32 tlv_len, u16 *txn_out)
{
    u8 m[64];
    u32 n = 0, i, hdr = svc == SVC_CTL ? 6u : 7u;
    if (!allowed(svc, msg)) {
        o_begin("refused");
        o_kv_u("svc", svc);
        o_c(' ');
        o_s("msg=");
        o_hex16(msg);
        o_end();
        return RC_REFUSED;
    }
    if (6u + hdr + tlv_len > sizeof(m))
        return RC_REFUSED;
    u32 qmux_len = 5u + hdr + tlv_len; // QMUX length counts everything after the I/F type byte
    m[n++] = 0x01;                     // I/F type: QMUX
    m[n++] = (u8)qmux_len;
    m[n++] = (u8)(qmux_len >> 8);
    m[n++] = 0x00;                     // control flags: from the control point
    m[n++] = svc;
    m[n++] = client;
    m[n++] = 0x00;                     // QMI control flags: request
    if (svc == SVC_CTL) {
        ctl_txn = (u8)(ctl_txn + 1u);
        if (!ctl_txn)
            ctl_txn = 1;
        m[n++] = ctl_txn;
        *txn_out = ctl_txn;
    } else {
        svc_txn = (u16)(svc_txn + 1u);
        if (!svc_txn)
            svc_txn = 1;
        m[n++] = (u8)svc_txn;
        m[n++] = (u8)(svc_txn >> 8);
        *txn_out = svc_txn;
    }
    m[n++] = (u8)msg;
    m[n++] = (u8)(msg >> 8);
    m[n++] = (u8)tlv_len;
    m[n++] = (u8)(tlv_len >> 8);
    for (i = 0; i < tlv_len; i++)
        m[n++] = tlvs[i];
    return smd_write_packet(m, n);
}

struct answer {
    const u8 *tlv; // first TLV
    u32 tlv_len;
};

static void print_skip(const u8 *p, u32 len)
{
    packets_skipped++;
    o_begin("skip");
    if (len >= 6u && p[0] == 0x01) {
        o_kv_u("svc", p[4]);
        o_kv_u("client", p[5]);
        if (len >= (p[4] == SVC_CTL ? 12u : 13u)) {
            const u8 *s = p + 6;
            u16 msg = p[4] == SVC_CTL ? le16(s + 2) : le16(s + 3);
            o_kv_u("type", s[0]);
            o_c(' ');
            o_s("msg=");
            o_hex16(msg);
        }
    } else {
        o_kv_s("frame", "not_qmux");
    }
    o_kv_u("len", len);
    o_end();
}

// Waits for the answer to (svc, client, msg, txn). Other packets are counted.
static int qmi_wait(u8 svc, u8 client, u16 msg, u16 txn, u32 wait_ms, struct answer *a)
{
    u32 start = now_ms();
    for (;;) {
        u32 len;
        int r = smd_read_packet(pkt, sizeof(pkt), &len);
        if (r < 0)
            return RC_DESYNC;
        if (r == 0) {
            u32 sdu = svc == SVC_CTL ? 6u : 7u;
            if (len >= 6u + sdu && pkt[0] == 0x01 && le16(pkt + 1) == len - 1u && (pkt[3] & 0x80u) &&
                pkt[4] == svc && pkt[5] == client) {
                const u8 *s = pkt + 6;
                u16 t = svc == SVC_CTL ? s[1] : le16(s + 1);
                u16 id = svc == SVC_CTL ? le16(s + 2) : le16(s + 3);
                u16 tl = svc == SVC_CTL ? le16(s + 4) : le16(s + 5);
                u8 kind = s[0];
                int is_resp = svc == SVC_CTL ? (kind & 0x03u) == 0x01u : (kind & 0x06u) == 0x02u;
                if (is_resp && t == txn && id == msg && 6u + sdu + tl <= len) {
                    a->tlv = s + sdu;
                    a->tlv_len = tl;
                    return RC_OK;
                }
            }
            if (len)
                print_skip(pkt, len);
            else
                packets_skipped++;
            continue;
        }
        if (now_ms() - start > wait_ms)
            return RC_NO_ANSWER;
        sleep_ms(POLL_MS);
    }
}

// Finds TLV type t; returns its value and length, or 0.
static const u8 *tlv_find(const struct answer *a, u8 t, u32 *len)
{
    u32 i = 0;
    while (i + 3u <= a->tlv_len) {
        u32 l = le16(a->tlv + i + 1u);
        if (i + 3u + l > a->tlv_len)
            return 0;
        if (a->tlv[i] == t) {
            *len = l;
            return a->tlv + i + 3u;
        }
        i += 3u + l;
    }
    return 0;
}

// Lists the TLV types and lengths of an answer (never the values).
static void print_tlv_list(const char *what, const struct answer *a)
{
    u32 i = 0;
    o_begin(what);
    o_s(" tlvs=");
    int first = 1;
    while (i + 3u <= a->tlv_len) {
        u32 l = le16(a->tlv + i + 1u);
        if (!first)
            o_c(',');
        first = 0;
        o_hex16(a->tlv[i]);
        o_c(':');
        o_u(l);
        if (i + 3u + l > a->tlv_len)
            break;
        i += 3u + l;
    }
    o_end();
}

// The result TLV (0x02): 0 success. Prints a line for a failure.
static int qmi_result(const char *what, const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x02, &l);
    if (!v || l < 4u) {
        o_begin(what);
        o_kv_s("result", "missing");
        o_end();
        return RC_QMI;
    }
    if (le16(v)) {
        o_begin(what);
        o_kv_s("result", "failure");
        o_kv_u("error", le16(v + 2));
        o_end();
        return RC_QMI;
    }
    return RC_OK;
}

static u32 wait_ms = WAIT_MS_DEFAULT;

static int ask(u8 svc, u8 client, u16 msg, const u8 *tlvs, u32 tlv_len, struct answer *a)
{
    u16 txn = 0;
    int rc = qmi_send(svc, client, msg, tlvs, tlv_len, &txn);
    if (rc)
        return rc;
    return qmi_wait(svc, client, msg, txn, wait_ms, a);
}

// ---------------------------------------------------------------------------------------------
// Decoders. Each prints only enumerations as words and small numbers.

static const char *const SERVICES[] = {
    "ctl", "wds", "dms", "nas", "qos", "wms", "pds", "auth", "at", "voice", "cat2", "uim",
    "pbm", "qchat", "rmtfs", "test", "loc", "sar", "imss", "adc", "csd", "mfs", "time", "ts",
    "tmd", "sap", "wda", "tsync", "rfsa", "csvt", "qcmap", "imsp", "imsvt", "imsa", "coex",
};
static const char *const RADIO_IF[] = { "none", "cdma1x", "evdo", "amps", "gsm", "umts", "other6",
                                         "other7", "lte", "tdscdma" };
static const char *const OPMODES[] = { "online", "low_power", "factory_test", "offline",
                                       "resetting", "shutting_down", "persistent_low_power",
                                       "mode_only_low_power" };
static const char *const REG_STATES[] = { "not_registered", "registered", "searching", "denied",
                                          "unknown" };
static const char *const ATTACH[] = { "unknown", "attached", "detached" };
static const char *const NETWORK[] = { "unknown", "3gpp2", "3gpp" };
static const char *const DATA_CAP[] = { "none", "cs", "ps", "cs_and_ps", "cs_or_ps" };
static const char *const CARD_STATES[] = { "absent", "present", "error" };
static const char *const APP_TYPES[] = { "unknown", "sim", "usim", "ruim", "csim", "isim" };
static const char *const APP_STATES[] = { "unknown", "detected", "pin1_or_upin_required",
                                          "puk1_or_upuk_required", "checking_personalization",
                                          "pin1_blocked", "illegal", "ready" };
static const char *const PIN_STATES[] = { "not_initialized", "enabled_not_verified",
                                          "enabled_verified", "disabled", "blocked",
                                          "permanently_blocked" };

static const char *svc_name(u32 svc) { return name_of(SERVICES, COUNT(SERVICES), svc); }

static void o_radio_list(const char *k, const u8 *v, u32 n)
{
    o_c(' ');
    o_s(k);
    o_c('=');
    if (!n)
        o_s("none");
    for (u32 i = 0; i < n; i++) {
        if (i)
            o_c(',');
        o_s(name_of(RADIO_IF, COUNT(RADIO_IF), v[i]));
    }
}

static int show_version(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    if (!v || l < 1u || l < 1u + 5u * v[0])
        return RC_QMI;
    for (u32 i = 0; i < v[0]; i++) {
        const u8 *e = v + 1 + 5u * i;
        o_begin("version");
        o_kv_s("service", svc_name(e[0]));
        o_kv_u("id", e[0]);
        o_kv_u("major", le16(e + 1));
        o_kv_u("minor", le16(e + 3));
        o_end();
    }
    return RC_OK;
}

static int show_opmode(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    if (!v || l < 1u)
        return RC_QMI;
    o_begin("opmode");
    o_kv_s("mode", name_of(OPMODES, COUNT(OPMODES), v[0]));
    if ((v = tlv_find(a, 0x10, &l)) != 0 && l >= 2u) {
        o_c(' ');
        o_s("offline_reason=");
        o_hex16(le16(v));
    }
    if ((v = tlv_find(a, 0x11, &l)) != 0 && l >= 1u)
        o_kv_s("hardware_restricted", v[0] ? "yes" : "no");
    o_end();
    return RC_OK;
}

static int show_caps(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    if (!v || l < 11u || l < 11u + v[10])
        return RC_QMI;
    o_begin("caps");
    o_kv_u("max_tx_kbps", le32(v) / 1000u);
    o_kv_u("max_rx_kbps", le32(v + 4) / 1000u);
    o_kv_s("data", name_of(DATA_CAP, COUNT(DATA_CAP), v[8]));
    o_kv_s("sim", v[9] == 2u ? "supported" : v[9] == 1u ? "not_supported" : "other");
    o_radio_list("radios", v + 11, v[10]);
    o_end();
    return RC_OK;
}

static int show_serving(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    if (!v || l < 5u || l < 5u + v[4])
        return RC_QMI;
    o_begin("serving");
    o_kv_s("registration", name_of(REG_STATES, COUNT(REG_STATES), v[0]));
    o_kv_s("cs", name_of(ATTACH, COUNT(ATTACH), v[1]));
    o_kv_s("ps", name_of(ATTACH, COUNT(ATTACH), v[2]));
    o_kv_s("network", name_of(NETWORK, COUNT(NETWORK), v[3]));
    o_radio_list("radios", v + 5, v[4]);
    if ((v = tlv_find(a, 0x10, &l)) != 0 && l >= 1u)
        o_kv_s("roaming", v[0] == 0u ? "on" : v[0] == 1u ? "off" : "other");
    if ((v = tlv_find(a, 0x11, &l)) != 0 && l >= 1u && l >= 1u + v[0]) {
        o_c(' ');
        o_s("data_caps=");
        for (u32 i = 0; i < v[0]; i++) {
            if (i)
                o_c(',');
            o_u(v[1 + i]);
        }
    }
    if ((v = tlv_find(a, 0x12, &l)) != 0 && l >= 4u) { // operator code only, not the name
        o_kv_u("mcc", le16(v));
        o_kv_u("mnc", le16(v + 2));
    }
    o_end();
    print_tlv_list("serving", a);
    return RC_OK;
}

static int show_signal(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    if (!v || l < 2u)
        return RC_QMI;
    o_begin("signal");
    o_kv_i("dbm", (i8)v[0]);
    o_kv_s("radio", name_of(RADIO_IF, COUNT(RADIO_IF), v[1]));
    if ((v = tlv_find(a, 0x16, &l)) != 0 && l >= 2u)
        o_kv_i("lte_rsrq_db", (i8)v[0]);
    if ((v = tlv_find(a, 0x17, &l)) != 0 && l >= 2u)
        o_kv_i("lte_snr_tenth_db", (i16)le16(v));
    if ((v = tlv_find(a, 0x18, &l)) != 0 && l >= 2u)
        o_kv_i("lte_rsrp_dbm", (i16)le16(v));
    o_end();
    print_tlv_list("signal", a);
    return RC_OK;
}

static int show_card(const struct answer *a)
{
    u32 l, i = 0, slot, app;
    const u8 *v = tlv_find(a, 0x10, &l);
    if (!v || l < 9u)
        return RC_QMI;
    u32 slots = v[8];
    o_begin("card");
    o_kv_u("slots", slots);
    o_end();
    i = 9;
    for (slot = 0; slot < slots && slot < 4u; slot++) {
        if (i + 6u > l)
            return RC_QMI;
        u32 apps = v[i + 5];
        o_begin("card");
        o_kv_u("slot", slot + 1u);
        o_kv_s("state", name_of(CARD_STATES, COUNT(CARD_STATES), v[i]));
        o_kv_s("upin", name_of(PIN_STATES, COUNT(PIN_STATES), v[i + 1]));
        o_kv_u("upin_retries", v[i + 2]);
        o_kv_u("upuk_retries", v[i + 3]);
        o_kv_u("error", v[i + 4]);
        o_kv_u("apps", apps);
        o_end();
        i += 6;
        for (app = 0; app < apps && app < 8u; app++) {
            if (i + 7u > l)
                return RC_QMI;
            u32 aid_len = v[i + 6];
            if (i + 7u + aid_len + 7u > l)
                return RC_QMI;
            const u8 *p = v + i + 7 + aid_len; // the application identifier is skipped
            o_begin("card");
            o_kv_u("slot", slot + 1u);
            o_kv_u("app", app + 1u);
            o_kv_s("type", name_of(APP_TYPES, COUNT(APP_TYPES), v[i]));
            o_kv_s("state", name_of(APP_STATES, COUNT(APP_STATES), v[i + 1]));
            o_kv_u("perso_state", v[i + 2]);
            o_kv_u("perso_feature", v[i + 3]);
            o_kv_s("universal_pin", p[0] ? "replaces_pin1" : "no");
            o_kv_s("pin1", name_of(PIN_STATES, COUNT(PIN_STATES), p[1]));
            o_kv_u("pin1_retries", p[2]);
            o_kv_u("puk1_retries", p[3]);
            o_kv_s("pin2", name_of(PIN_STATES, COUNT(PIN_STATES), p[4]));
            o_end();
            i += 7u + aid_len + 7u;
        }
    }
    return RC_OK;
}

// ---------------------------------------------------------------------------------------------
// Commands

static long mem_fd = -1;
static long ipc_fd = -1;
static const char *smem_path = MEM_PATH;
static const char *ipc_path = MEM_PATH;

static int map_all(int writable)
{
    mem_fd = sys_open(smem_path, writable);
    if (mem_fd < 0)
        return RC_OPEN;
    smem = sys_map(mem_fd, SMEM_PHYS, SMEM_SIZE, writable);
    if (!smem)
        return RC_OPEN;
    if (writable) {
        ipc_fd = sys_open(ipc_path, 1);
        if (ipc_fd < 0)
            return RC_OPEN;
        ipc = sys_map(ipc_fd, IPC_PHYS, IPC_PAGE, 1);
        if (!ipc)
            return RC_OPEN;
    }
    return RC_OK;
}

static void unmap_all(void)
{
    if (ipc)
        sys_unmap(ipc, IPC_PAGE);
    if (smem)
        sys_unmap(smem, SMEM_SIZE);
    if (ipc_fd >= 0)
        sys_close(ipc_fd);
    if (mem_fd >= 0)
        sys_close(mem_fd);
    ipc = smem = 0;
    ipc_fd = mem_fd = -1;
}

static int cmd_channels(void)
{
    int rc = map_all(0);
    if (rc) {
        unmap_all();
        return result(rc, "open_failed");
    }
    if (!layout_ok()) {
        unmap_all();
        return result(RC_LAYOUT, "smem_not_recognised");
    }
    o_begin("smem layout=recognised");
    o_end();
    static const char *const extra[] = { "IPCRTR", "DS", "DATA1", "DIAG" };
    for (u32 i = 0; i < COUNT(QMUX_CHANNELS) + COUNT(extra); i++) {
        const char *name = i < COUNT(QMUX_CHANNELS) ? QMUX_CHANNELS[i] : extra[i - COUNT(QMUX_CHANNELS)];
        struct channel ch;
        int f = find_channel(name, &ch);
        if (f == 0) {
            print_channel(name, &ch);
        } else {
            o_begin("channel");
            o_kv_s("name", name);
            o_kv_s("found", f > 0 ? "no" : "not_as_expected");
            o_end();
        }
    }
    unmap_all();
    return result(RC_OK, "ok");
}

struct item {
    const char *name;
    u8 svc;
    u16 msg;
    int (*show)(const struct answer *);
};

static const struct item ITEMS[] = {
    { "version", SVC_CTL, CTL_GET_VERSION_INFO, show_version },
    { "opmode", SVC_DMS, DMS_GET_OPERATING_MODE, show_opmode },
    { "caps", SVC_DMS, DMS_GET_CAPABILITIES, show_caps },
    { "serving", SVC_NAS, NAS_GET_SERVING_SYSTEM, show_serving },
    { "signal", SVC_NAS, NAS_GET_SIGNAL_STRENGTH, show_signal },
    { "card", SVC_UIM, UIM_GET_CARD_STATUS, show_card },
};

static u8 clients[256]; // client ID per service, 0 = none

static int get_client(u8 svc)
{
    struct answer a;
    u8 t[4] = { 0x01, 0x01, 0x00, svc };
    if (clients[svc])
        return RC_OK;
    int rc = ask(SVC_CTL, 0, CTL_GET_CLIENT_ID, t, sizeof(t), &a);
    if (rc)
        return rc;
    if (qmi_result("client", &a))
        return RC_QMI;
    u32 l;
    const u8 *v = tlv_find(&a, 0x01, &l);
    if (!v || l < 2u || v[0] != svc || !v[1])
        return RC_QMI;
    clients[svc] = v[1];
    o_begin("client");
    o_kv_s("service", svc_name(svc));
    o_kv_u("id", v[1]);
    o_end();
    return RC_OK;
}

static void release_clients(void)
{
    for (u32 svc = 1; svc < 256u; svc++) {
        if (!clients[svc])
            continue;
        struct answer a;
        u8 t[5] = { 0x01, 0x02, 0x00, (u8)svc, clients[svc] };
        int rc = ask(SVC_CTL, 0, CTL_RELEASE_CLIENT_ID, t, sizeof(t), &a);
        o_begin("release");
        o_kv_s("service", svc_name(svc));
        o_kv_u("id", clients[svc]);
        o_kv_s("result", rc ? "no_answer" : qmi_result("release", &a) ? "failure" : "ok");
        o_end();
        clients[svc] = 0;
    }
}

static int channel_allowed(const char *name)
{
    for (u32 i = 0; i < COUNT(QMUX_CHANNELS); i++)
        if (str_eq(name, QMUX_CHANNELS[i]))
            return 1;
    return 0;
}

static int cmd_query(const char *chname, const struct item **list, u32 n)
{
    static const char *const words[] = { "ok", "ok", "usage", "open_failed", "layout",
                                         "channel_not_open", "desync", "no_answer", "refused",
                                         "no_room", "qmi_failure" };
    int rc = map_all(1);
    if (rc) {
        unmap_all();
        return result(rc, "open_failed");
    }
    if (!layout_ok()) {
        unmap_all();
        return result(RC_LAYOUT, "smem_not_recognised");
    }
    int f = find_channel(chname, &cur);
    if (f) {
        unmap_all();
        return result(RC_LAYOUT, f > 0 ? "channel_not_found" : "channel_not_as_expected");
    }
    print_channel(chname, &cur);
    if (!is_packet_channel(&cur)) {
        unmap_all();
        return result(RC_LAYOUT, "channel_not_packet");
    }
    if (rd32(cur.send + HALF_STATE) != SS_OPENED || rd32(cur.recv + HALF_STATE) != SS_OPENED) {
        unmap_all();
        return result(RC_STATE, "channel_not_open");
    }
    if (!indexes_ok()) {
        unmap_all();
        return result(RC_DESYNC, "indexes_out_of_range");
    }

    // Packets left in the modem's half from before: read and counted, never printed.
    u32 stale = 0, start = now_ms();
    for (;;) {
        u32 len;
        int r = smd_read_packet(pkt, sizeof(pkt), &len);
        if (r < 0) {
            unmap_all();
            return result(RC_DESYNC, "desync_before_first_question");
        }
        if (r > 0 || ++stale >= MAX_STALE)
            break;
    }
    o_begin("stale");
    o_kv_u("packets", stale);
    o_kv_u("skipped_bytes", bytes_skipped);
    o_end();

    rc = RC_OK;
    for (u32 i = 0; i < n && rc != RC_DESYNC; i++) {
        const struct item *it = list[i];
        struct answer a;
        int r = RC_OK;
        if (now_ms() - start > RUN_MS_MAX) {
            rc = RC_NO_ANSWER;
            break;
        }
        if (it->svc != SVC_CTL)
            r = get_client(it->svc);
        if (!r)
            r = ask(it->svc, it->svc == SVC_CTL ? 0 : clients[it->svc], it->msg, 0, 0, &a);
        if (!r) {
            r = qmi_result(it->name, &a);
            if (!r && it->show(&a)) {
                print_tlv_list(it->name, &a);
                r = RC_QMI;
            }
        }
        if (r) {
            o_begin(it->name);
            o_kv_s("outcome", words[r < (int)COUNT(words) ? r : 1]);
            o_end();
            if (!rc || r == RC_DESYNC)
                rc = r;
        }
    }
    if (rc != RC_DESYNC)
        release_clients();
    o_begin("counts");
    o_kv_u("skipped_packets", packets_skipped);
    o_kv_u("skipped_bytes", bytes_skipped);
    o_end();
    print_channel(chname, &cur);
    unmap_all();
    return result(rc, words[rc < (int)COUNT(words) ? rc : 1]);
}

static int usage(void)
{
    o_begin("usage channels | query [-c DATAn_CNTL] [-t ms] [version|opmode|caps|serving|signal|card ...]");
    o_end();
    return result(RC_USAGE, "usage");
}

#ifdef QMI_QUERY_HOST
// Host test only: tries to send a message that is not on the allow-list.
static int cmd_test_refuse(void)
{
    int rc = map_all(1);
    if (!rc && find_channel("DATA5_CNTL", &cur))
        rc = RC_LAYOUT;
    if (rc) {
        unmap_all();
        return result(rc, "open_failed");
    }
    u16 txn;
    rc = qmi_send(SVC_DMS, 1, 0x0025, 0, 0, &txn); // DMS get IDs: not allowed
    unmap_all();
    return result(rc, rc == RC_REFUSED ? "refused" : "sent");
}
#endif

static int run(int argc, char **argv)
{
    int i = 1;
#ifdef QMI_QUERY_HOST
    while (i + 1 < argc && (str_eq(argv[i], "--smem") || str_eq(argv[i], "--ipc"))) {
        if (str_eq(argv[i], "--smem"))
            smem_path = argv[i + 1];
        else
            ipc_path = argv[i + 1];
        i += 2;
    }
    if (i < argc && str_eq(argv[i], "test-refuse"))
        return cmd_test_refuse();
#endif
    if (i >= argc)
        return usage();
    if (str_eq(argv[i], "channels") && i + 1 == argc)
        return cmd_channels();
    if (!str_eq(argv[i], "query"))
        return usage();
    const char *chname = "DATA5_CNTL";
    const struct item *list[COUNT(ITEMS)];
    u32 n = 0;
    for (i++; i < argc; i++) {
        if (str_eq(argv[i], "-c") && i + 1 < argc) {
            chname = argv[++i];
            if (!channel_allowed(chname))
                return usage();
        } else if (str_eq(argv[i], "-t") && i + 1 < argc) {
            if (!parse_u32(argv[++i], &wait_ms) || wait_ms < WAIT_MS_MIN || wait_ms > WAIT_MS_MAX)
                return usage();
        } else {
            u32 k;
            for (k = 0; k < COUNT(ITEMS); k++)
                if (str_eq(argv[i], ITEMS[k].name))
                    break;
            if (k == COUNT(ITEMS) || n == COUNT(ITEMS))
                return usage();
            list[n++] = &ITEMS[k];
        }
    }
    if (!n)
        for (; n < COUNT(ITEMS); n++)
            list[n] = &ITEMS[n];
    return cmd_query(chname, list, n);
}

#ifdef QMI_QUERY_HOST
int main(int argc, char **argv)
{
    int rc = run(argc, argv);
    out_flush();
    return rc;
}
#else
__attribute__((used, noreturn)) void qmi_query_entry(long *sp);

__attribute__((used, noreturn)) void qmi_query_entry(long *sp)
{
    int rc = run((int)sp[0], (char **)(sp + 1));
    out_flush();
    sys_exit(rc);
}

// The kernel starts here with sp pointing at argc, argv[], NULL, envp[].
__attribute__((naked, noreturn, used)) void _start(void)
{
    __asm__ volatile("mov r0, sp\n\t"
                     "bic r1, r0, #7\n\t"
                     "mov sp, r1\n\t"
                     "bl qmi_query_entry\n\t"
                     "1: b 1b\n\t");
}
#endif

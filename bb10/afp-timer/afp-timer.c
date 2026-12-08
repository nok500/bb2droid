/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/*
 * afp-timer — reads, stops and restarts the timer of the PM8941 watchdog the stock watchdog
 * program calls AFP (TFT, "thermal"), on stock BB10 (QNX), for the Passport's handoffs. A
 * developer tool of porting stage 3, not part of the boot chooser.
 *
 *   afp-timer [-l logfile] status    the timer register, read-only
 *   afp-timer [-l logfile] off       clears the timer's enable (0x1645 bit 7)
 *   afp-timer [-l logfile] on        sets it again
 *
 * The watchdog has two enables. `watchdog -d 6` clears only the power-on block's one (0x86B
 * bit 7, the AFP reset's), and the timer in the charger's MISC block (peripheral 0x16 of slave
 * 0: type 0x02, subtype 0x07) keeps running: 72 to 122 s after a handoff it switches the phone
 * off. Its register 0x1645 holds the bark code in bits 1:0, the bite code in bits 3:2 and the
 * enable in bit 7; it is written behind the unlock register 0x16D0. This program writes it the
 * way the stock program's configure step does: 0xA5 to 0x16D0, the value to 0x1645, 0x00 to
 * 0x16D0. Nothing else is ever written. Every write goes through spmi_write(), which allows
 * exactly those three writes, and the one to 0x1645 only with bits 6:0 as they were read, so
 * the timeouts stay as BB10 set them. BB10's start-up configure writes 0x87 again, so a reboot
 * also restores the timer.
 *
 * Refused before any write: the peripheral is not the charger's MISC block, or 0x1645 has a bit
 * in 6:4 set (the stock program never writes one), or the timer is already in the state asked
 * for (then nothing is written and the result says so).
 *
 * The devctls are the stock SPMI client's read (0xC01C0502) and write (0x801C0501), each one
 * byte at a time, as /proc/boot/watchdog sends them; never its read-modify-write. No mapping of
 * physical memory, no ThreadCtl, no I/O privilege.
 *
 * Output: "AFPTIMER ..." lines, last "AFPTIMER RESULT rc=<n> <verdict>".
 * Exit: 0 done (STATUS-OK, OFF, ON, ALREADY-OFF, ALREADY-ON), 1 usage, 2 a call failed, 3 the
 *       read-back is not what was written, 6 refused by a guard.
 */

#include <devctl.h>
#include <sys/neutrino.h>

#define TIO_PARTIAL_PROFILE
#include "../common/toolio.h"

#if !defined(DEV_SOC_MSM8974)
#error "afp-timer is for an MSM8974 profile (the PM8941 on SPMI)"
#endif

#define DCMD_SPMI_READ 0xC01C0502u
#define DCMD_SPMI_WRITE 0x801C0501u

#define AFP_SLAVE 0u
#define AFP_TYPE_REG 0x1604u
#define AFP_SUBTYPE_REG 0x1605u
#define AFP_TIMER_REG 0x1645u
#define AFP_UNLOCK_REG 0x16D0u
#define AFP_UNLOCK 0xA5u
#define AFP_TIMER_ENABLE 0x80u
#define AFP_TIMER_UNKNOWN_BITS 0x70u
#define SMBB_TYPE 0x02u
#define SMBB_MISC_SUBTYPE 0x07u

struct spmi_request {
    uint32_t slave;
    uint32_t zero;
    uint32_t address;
    uint32_t length;
    uint8_t unused[12];
};
_Static_assert(sizeof(struct spmi_request) == 0x1C, "SPMI request header");
_Static_assert(DCMD_SPMI_READ == (0xC0000000u | (sizeof(struct spmi_request) << 16) | (5u << 8) | 2u),
               "SPMI read devctl");
_Static_assert(DCMD_SPMI_WRITE == (0x80000000u | (sizeof(struct spmi_request) << 16) | (5u << 8) | 1u),
               "SPMI write devctl");

/* The timer register as read before any write; spmi_write() allows 0x1645 only with these bits
 * 6:0. Set once, by the read in main_body(). */
static int timer_read_ok;
static uint8_t timer_read;

static int usage(void)
{
    out("usage: afp-timer [-l logfile] status|off|on\n");
    return tio_end(1, "usage");
}

static int spmi_read(int fd, uint32_t address, uint8_t *value)
{
    struct spmi_request request;
    struct iovec send[1], reply[2];
    int status = -1, result;

    memset(&request, 0, sizeof(request));
    request.slave = AFP_SLAVE;
    request.address = address;
    request.length = 1;
    /* The stock call's shape: the header sent; the header and one data part back. */
    send[0].iov_base = &request;
    send[0].iov_len = sizeof(request);
    reply[0].iov_base = &request;
    reply[0].iov_len = sizeof(request);
    reply[1].iov_base = value;
    reply[1].iov_len = 1;
    out("AFPTIMER read s%u 0x%04lx", AFP_SLAVE, (unsigned long)address);
    result = devctlv(fd, (int)DCMD_SPMI_READ, 1, 2, send, reply, &status);
    if (result != 0) {
        out(" DEVCTL-FAILED ret=%d(%s)\n", result, strerror(result));
        return -1;
    }
    /* The status is the number of bytes read, as the stock client takes it. */
    out(" = 0x%02x status=%d%s\n", *value, status, status != 1 ? " (not 1 byte: error)" : "");
    return status == 1 ? 0 : -1;
}

/* The only writes this program can make, all to slave 0: the unlock and the relock of the
 * charger MISC block, and its timer register with bits 6:0 as read. Anything else is a bug and
 * ends the program before the devctl. */
static int write_allowed(uint32_t address, uint8_t value)
{
    if (address == AFP_UNLOCK_REG)
        return value == AFP_UNLOCK || value == 0x00;
    if (address == AFP_TIMER_REG)
        return timer_read_ok && (value & 0x7Fu) == (timer_read & 0x7Fu);
    return 0;
}

static int spmi_write(int fd, uint32_t address, uint8_t value)
{
    struct spmi_request request;
    struct iovec send[2];
    int status = -1, result;

    if (!write_allowed(address, value)) {
        out("AFPTIMER write s%u 0x%04lx = 0x%02x is not one this program makes: stopped\n", AFP_SLAVE,
            (unsigned long)address, value);
        if (address != AFP_UNLOCK_REG)
            spmi_write(fd, AFP_UNLOCK_REG, 0x00); /* relock: allowed, so no second refusal */
        _exit(6);
    }
    memset(&request, 0, sizeof(request));
    request.slave = AFP_SLAVE;
    request.address = address;
    request.length = 1;
    /* The stock call's shape (spmi_client.c, inside /proc/boot/watchdog): the header and the
     * data sent, nothing back. */
    send[0].iov_base = &request;
    send[0].iov_len = sizeof(request);
    send[1].iov_base = &value;
    send[1].iov_len = 1;
    out("AFPTIMER write s%u 0x%04lx = 0x%02x", AFP_SLAVE, (unsigned long)address, value);
    result = devctlv(fd, (int)DCMD_SPMI_WRITE, 2, 0, send, NULL, &status);
    if (result != 0) {
        out(" DEVCTL-FAILED ret=%d(%s)\n", result, strerror(result));
        return -1;
    }
    out(" status=%d%s\n", status, status != 1 ? " (not 1 byte: error)" : "");
    return status == 1 ? 0 : -1;
}

static void describe(uint8_t value)
{
    out("AFPTIMER 0x1645=0x%02x enable(b7)=%u bark-code(b1:0)=%u bite-code(b3:2)=%u (stock: 0x87, "
        "bark 120 s, bite +2 s)\n", value, value >> 7 & 1, value & 3, value >> 2 & 3);
}

static int main_body(int fd, const char *command)
{
    uint8_t type = 0, subtype = 0, value = 0, after = 0;
    int want_on;

    if (spmi_read(fd, AFP_TYPE_REG, &type) != 0 || spmi_read(fd, AFP_SUBTYPE_REG, &subtype) != 0)
        return tio_end(2, "READ-FAILED");
    if (type != SMBB_TYPE || subtype != SMBB_MISC_SUBTYPE) {
        out("AFPTIMER peripheral 0x16 type=0x%02x subtype=0x%02x: not the charger's MISC block (0x02/0x07)\n",
            type, subtype);
        return tio_end(6, "REFUSED-NOT-SMBB-MISC");
    }
    if (spmi_read(fd, AFP_TIMER_REG, &value) != 0)
        return tio_end(2, "READ-FAILED");
    timer_read = value;
    timer_read_ok = 1;
    describe(value);
    if (strcmp(command, "status") == 0)
        return tio_end(0, "STATUS-OK");
    if (value & AFP_TIMER_UNKNOWN_BITS) {
        out("AFPTIMER bits 6:4 of 0x1645 are set (0x%02x): not a value the stock program writes\n", value);
        return tio_end(6, "REFUSED-UNKNOWN-BITS");
    }
    want_on = strcmp(command, "on") == 0;
    if (!!(value & AFP_TIMER_ENABLE) == want_on)
        return tio_end(0, want_on ? "ALREADY-ON" : "ALREADY-OFF");
    if (spmi_write(fd, AFP_UNLOCK_REG, AFP_UNLOCK) != 0)
        return tio_end(2, "WRITE-FAILED");
    if (spmi_write(fd, AFP_TIMER_REG, want_on ? (uint8_t)(value | AFP_TIMER_ENABLE)
                                              : (uint8_t)(value & ~AFP_TIMER_ENABLE)) != 0) {
        spmi_write(fd, AFP_UNLOCK_REG, 0x00);
        return tio_end(2, "WRITE-FAILED");
    }
    if (spmi_write(fd, AFP_UNLOCK_REG, 0x00) != 0)
        return tio_end(2, "WRITE-FAILED");
    if (spmi_read(fd, AFP_TIMER_REG, &after) != 0)
        return tio_end(2, "READ-FAILED");
    describe(after);
    if (after != (want_on ? (value | AFP_TIMER_ENABLE) : (value & ~AFP_TIMER_ENABLE)))
        return tio_end(3, "NOT-CHANGED");
    return tio_end(0, want_on ? "ON" : "OFF");
}

int main(int argc, char **argv)
{
    int first = tio_begin("AFPTIMER", argc, argv);
    const char *command = argc - first == 1 ? argv[first] : "";
    int fd, rc;

    if (strcmp(command, "status") != 0 && strcmp(command, "off") != 0 && strcmp(command, "on") != 0)
        return usage();
    /* O_RDWR like the stock client (spmi_open: "Can't open device %s for RDWR"). */
    fd = open("/dev/spmi", O_RDWR);
    if (fd < 0) {
        out("AFPTIMER open /dev/spmi failed errno=%d(%s)\n", errno, strerror(errno));
        return tio_end(2, "SPMI-FAILED");
    }
    rc = main_body(fd, command);
    close(fd);
    return rc;
}

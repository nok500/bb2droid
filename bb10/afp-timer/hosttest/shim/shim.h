/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */
/* Logic-test shim (Linux, native in a container). Force-included before the tool source. Not used
 * for the device build. /dev/spmi is a fake PM8941 slave 0 whose registers live in a state file
 * (one "address value" line each, hexadecimal), so that one run sees what the last one left:
 *   0x1604 0x1605  the charger MISC block's type and subtype (0x02 0x07)
 *   0x1645         the AFP timer (bit 7 the enable)
 *   0x16D0         the unlock: a write of 0xA5 lets the next write to the block through, once
 * A write to 0x1645 without the unlock is ignored, as a locked register would. Every write is
 * appended to /tmp/spmi-writes.txt. Environment:
 *   BB2DROID_FAKE_NOSPMI      opening /dev/spmi fails
 *   BB2DROID_FAKE_WRITEFAIL   every write devctl fails
 *   BB2DROID_FAKE_IGNORE      writes are taken (status 1) but change nothing
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

/* What toolio.h's mapping helpers name; afp-timer never calls them. */
#define NOFD (-1)
#define MAP_PHYS 0x40000000
#define PROT_NOCACHE 0x40000000
#define MS_CACHE_ONLY 0

#define SHIM_STATE "/tmp/afp-state.txt"
#define SHIM_REGS 4
static const uint32_t shim_addr[SHIM_REGS] = { 0x1604, 0x1605, 0x1645, 0x16D0 };
static uint32_t shim_val[SHIM_REGS];
static int shim_unlocked;

static int shim_index(uint32_t address)
{
    int i;

    for (i = 0; i < SHIM_REGS; i++)
        if (shim_addr[i] == address)
            return i;
    return -1;
}

static void shim_load(void)
{
    FILE *f = fopen(SHIM_STATE, "r");
    unsigned a, v;

    if (!f)
        abort();
    while (fscanf(f, "%x %x", &a, &v) == 2)
        if (shim_index(a) >= 0)
            shim_val[shim_index(a)] = v;
    fclose(f);
}

static void shim_save(void)
{
    FILE *f = fopen(SHIM_STATE, "w");
    int i;

    if (!f)
        abort();
    for (i = 0; i < SHIM_REGS; i++)
        fprintf(f, "0x%04x 0x%02x\n", shim_addr[i], shim_val[i]);
    fclose(f);
}

static int shim_devctlv(int fd, int dcmd, int sparts, int rparts, const struct iovec *sv,
                        const struct iovec *rv, int *info)
{
    uint32_t header[7];

    (void)fd;
    if (sv[0].iov_len != 28)
        abort();
    memcpy(header, sv[0].iov_base, sizeof(header));
    if (header[0] != 0 || header[1] != 0 || header[3] != 1 || header[4] || header[5] || header[6])
        abort();
    shim_load();
    if ((unsigned)dcmd == 0xC01C0502u) { /* read: header sent; header and data back */
        int i = shim_index(header[2]);

        if (sparts != 1 || rparts != 2 || rv[0].iov_len != 28 || rv[1].iov_len != 1)
            abort();
        *(uint8_t *)rv[1].iov_base = i >= 0 ? (uint8_t)shim_val[i] : (uint8_t)header[2];
        *info = 1;
        return 0;
    }
    if ((unsigned)dcmd == 0x801C0501u) { /* write: header and data sent, nothing back */
        uint8_t value;
        FILE *trace;
        int i = shim_index(header[2]);

        if (sparts != 2 || rparts != 0 || rv != NULL || sv[1].iov_len != 1)
            abort();
        value = *(const uint8_t *)sv[1].iov_base;
        trace = fopen("/tmp/spmi-writes.txt", "a");
        if (!trace)
            abort();
        fprintf(trace, "0x%04x=0x%02x\n", header[2], value);
        fclose(trace);
        if (getenv("BB2DROID_FAKE_WRITEFAIL"))
            return EIO;
        if (!getenv("BB2DROID_FAKE_IGNORE") && i >= 0) {
            if (header[2] == 0x16D0) {
                shim_val[i] = value;
                shim_unlocked = value == 0xA5;
            } else {
                if (shim_unlocked)
                    shim_val[i] = value;
                shim_unlocked = 0;
            }
            shim_save();
        }
        *info = 1;
        return 0;
    }
    abort(); /* any other devctl, the read-modify-write included */
}

static int shim_open(const char *path, int flags, ...)
{
    if (strcmp(path, "/dev/spmi") == 0) {
        if (getenv("BB2DROID_FAKE_NOSPMI")) {
            errno = ENOENT;
            return -1;
        }
        return open("/dev/null", flags);
    }
    return open(path, flags, 0644);
}

#define devctlv shim_devctlv
#define open shim_open

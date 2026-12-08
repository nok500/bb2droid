/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright The bb2droid Authors
 *
 * check-msm8974.c — the checks of loader-handoff.h with an MSM8974 profile (the Passport) and a
 * blob make-payload.py built for it. tabletest.c is written against the Classic's addresses; this
 * covers what differs: the page the header may name (the AP watchdog's, not the KPSS block), its
 * register offsets, the RAM window and deny ranges of the profile, the writable-page policy, and
 * TrustZone pets refused while the profile has no SCM buffer windows.
 *
 *   cc -std=c11 -I devices/passport/bb10 -o check-msm8974 bb10/loader/hosttest/check-msm8974.c
 *   check-msm8974 <blob>   (make-payload.py build --preset hold --pmem-base 0xd15000 --ring-pa 0x9000,
 *                           with DEVICE=passport; run.sh makes it)
 */
#include <stdio.h>
#include <stdlib.h>

#include "../loader-handoff.h"

#if !defined(DEV_SOC_MSM8974)
#error "check-msm8974.c is for an MSM8974 profile"
#endif

/* The layout as read on a Passport (devices/passport/README.md), written here rather than taken
 * from the profile, so that a wrong value there fails. */
#define WDT 0xF9017000u
#define MPM 0xFC4A3000u
#define PMEM 0x00D15000u   /* the trace object, at the start of the free preserved-memory tail */
#define PMEM_LEN 0x80000u
#define PARK 0x00D95000u   /* the park page, right behind it */

static unsigned checks, failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        checks++;                                                                                  \
        if (!(cond)) {                                                                             \
            failures++;                                                                            \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);                                  \
        }                                                                                          \
    } while (0)

static unsigned char blob[OWH_MEM_MAX], copy[OWH_MEM_MAX];
static uint32_t blob_len;

static void put32(unsigned char *b, uint32_t offset, uint32_t value)
{
    b[offset] = (unsigned char)value;
    b[offset + 1] = (unsigned char)(value >> 8);
    b[offset + 2] = (unsigned char)(value >> 16);
    b[offset + 3] = (unsigned char)(value >> 24);
}

/* The blob with one word changed and the checksum made right again: what the header check must
 * still refuse on its own. */
static const unsigned char *edited(uint32_t offset, uint32_t value)
{
    memcpy(copy, blob, blob_len);
    put32(copy, offset, value);
    put32(copy, OWH_O_CHECKSUM, ow_sum(copy, blob_len));
    return copy;
}

int main(int argc, char **argv)
{
    FILE *f;

    if (argc != 2 || !(f = fopen(argv[1], "rb"))) {
        fprintf(stderr, "usage: check-msm8974 <blob built with DEVICE=passport>\n");
        return 2;
    }
    blob_len = (uint32_t)fread(blob, 1, sizeof(blob), f);
    fclose(f);

    /* the watchdog page and its registers */
    CHECK(OWH_KPSS_BASE == WDT);
    CHECK(OWH_KPSS_WDT_RST == 0x04u && OWH_KPSS_WDT_EN == 0x08u && OWH_KPSS_WDT_STS == 0x0Cu &&
          OWH_KPSS_WDT_BARK == 0x10u && OWH_KPSS_WDT_BITE == 0x14u);
    CHECK(DEV_MPM_BASE == MPM);

    /* the blob as make-payload.py wrote it */
    CHECK(ow_check_header(blob, blob_len) == OW_OK);
    CHECK(ow_le32(blob + OWH_O_KPSS_BASE) == WDT);
    CHECK(ow_check_channels(blob, PMEM, PMEM_LEN) == OW_OK);
    CHECK(ow_check_park(blob, PARK, 0x1000u, PMEM, PMEM_LEN) == OW_OK);
    CHECK(ow_check_place(blob, 0x20000000u) == OW_OK);          /* free low RAM */
    CHECK(ow_check_place(blob, 0x80000000u) == OW_OK);          /* the high bank */
    CHECK(ow_check_place(blob, 0x08000000u) != OW_OK);          /* the other processors' firmware */
    CHECK(ow_check_place(blob, 0x11850000u) != OW_OK);          /* below the blob floor */
    CHECK(ow_check_place(blob, 0x60000000u) != OW_OK);          /* the hole between the banks */
    CHECK(ow_check_channels(blob, 0xBFEFB000u, PMEM_LEN) != OW_OK); /* the Classic's object */

    /* the page the header names: the watchdog's, or none */
    CHECK(ow_check_header(edited(OWH_O_KPSS_BASE, 0), blob_len) == OW_OK);
    CHECK(ow_check_header(edited(OWH_O_KPSS_BASE, 0x0208A000u), blob_len) == OW_E_KPSS);
    CHECK(ow_check_header(edited(OWH_O_KPSS_BASE, MPM), blob_len) == OW_E_KPSS);
    CHECK(ow_check_header(edited(OWH_O_KPSS_BASE, WDT + 0x1000u), blob_len) == OW_E_KPSS);
    /* the RAM window and the fixed deny ranges are the Passport's */
    CHECK(ow_check_header(edited(OWH_O_RAM_LO, 0x80000000u), blob_len) == OW_E_RAM);
    CHECK(ow_check_header(edited(OWH_O_RAM_LAST, 0xFFFFFFFFu), blob_len) == OW_E_RAM);
    CHECK(ow_check_header(edited(OWH_O_DENY, 0x60001000u), blob_len) == OW_E_DENY);
    CHECK(ow_check_header(edited(OWH_O_DENY + 0x18, 0x0000E000u), blob_len) == OW_E_DENY);

    /* the pages handoff may map writable */
    CHECK(ow_rw_target_ok(WDT, 0x1000u, PMEM, PMEM_LEN, 0, 0));
    CHECK(!ow_rw_target_ok(MPM, 0x1000u, PMEM, PMEM_LEN, 0, 0));
    CHECK(!ow_rw_target_ok(0x0208A000u, 0x1000u, PMEM, PMEM_LEN, 0, 0));
    CHECK(!ow_rw_target_ok(0xFE805000u, 0x1000u, PMEM, PMEM_LEN, 0, 0)); /* shared IMEM */
    CHECK(ow_rw_target_ok(PMEM, 0x1000u, PMEM, PMEM_LEN, 0, 0));          /* the word page */
    CHECK(!ow_rw_target_ok(PMEM + 0x1000u, 0x1000u, PMEM, PMEM_LEN, 0, 0)); /* the kernel's page... */
    CHECK(ow_rw_target_ok(PMEM + 0x1000u, 0x1000u, PMEM, PMEM_LEN, 1, 0));  /* ...only for a kernel */
    CHECK(ow_rw_target_ok(PARK, 0x1000u, PMEM, PMEM_LEN, 0, PARK));
    CHECK(!ow_rw_target_ok(0x0000D000u, 0x1000u, PMEM, PMEM_LEN, 0, 0));   /* preservedmem TOC */
    CHECK(!ow_rw_target_ok(0x00004000u, 0x1000u, PMEM, PMEM_LEN, 0, 0));   /* reset_info */
    CHECK(!ow_rw_target_ok(PMEM, 0x1000u, 0xBFEFB000u, PMEM_LEN, 0, 0));    /* the Classic's object */

    /* no SCM buffer window: every TrustZone pet is refused */
    CHECK(!ow_sysram_window(0x20000000u, 0x20000FFFu));
    CHECK(!ow_sysram_window(0x00000000u, 0xFFFFFFFFu));
    CHECK(!ow_sysram_window(0x81CC5000u, 0x81CC5FFFu)); /* the Classic's first window */
    memcpy(copy, blob, blob_len);
    put32(copy, OWH_O_VERSION, OWH_VERSION_TZ);
    put32(copy, OWH_O_FLAGS, ow_le32(copy + OWH_O_FLAGS) | OWH_F_TZ_PET);
    put32(copy, OWH_O_TZ_WIN_LO, 0x20000000u);
    put32(copy, OWH_O_TZ_WIN_LAST, 0x20000FFFu);
    put32(copy, OWH_O_TZ_COUNT, 1u | 4096u << 8);
    CHECK(ow_check_tz_header(copy) == OW_E_TZ_WINDOW);

    printf("check-msm8974: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

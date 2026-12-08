/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright The bb2droid Authors */

/*
 * payload.h — the payload's header layout, flags, stage codes and trace layout.
 *
 * Shared by start.S, payload.c, make-payload.py and hosttest/emu.py (both Python tools parse the
 * `#define NAME value` lines, so keep every value a plain number).
 *
 * The blob is a position-independent flat binary. Offsets are from the blob base (= entry).
 * make-payload.py fills [0x020, 0x180); the loader may write only the runtime area
 * [H_RT, H_RT + H_RT_SIZE). The checksum covers [0, H_RT) with H_CHECKSUM taken as 0, and
 * [H_HDR_SIZE_VALUE, file_size).
 */
#ifndef PAYLOAD_H
#define PAYLOAD_H

#define PAYLOAD_MAGIC0 0x48443242 /* "B2DH" */
#define PAYLOAD_MAGIC1 0x424F4C42 /* "BLOB" */
#define PAYLOAD_VERSION 1
#define PAYLOAD_VERSION_TZ 2      /* template built with -DPAYLOAD_TZ (out/payload-tz.bin): the same header
                                  plus the TrustZone watchdog pet (F_TZ_PET) and the token table that
                                  the loader writes at base + H_FILE_SIZE. A version 1 loader refuses it */
#define PAYLOAD_HDR_SIZE 0x200    /* code starts here */

/* ---- fixed by the build (start.S) */
#define H_BRANCH 0x000        /* `b _start`: the entry point is the blob base */
#define H_MAGIC0 0x004
#define H_MAGIC1 0x008
#define H_VERSION 0x00C
#define H_HDR_SIZE 0x010
#define H_FILE_SIZE 0x014     /* bytes the loader copies */
#define H_MEM_SIZE 0x018      /* bytes of contiguous memory the blob uses (file + stack), 4 KiB multiple */
/* ---- filled by make-payload.py */
#define H_CHECKSUM 0x01C
#define H_FLAGS 0x020         /* F_* */
#define H_KPSS_BASE 0x024     /* 0 (no timer, no watchdog) or 0x0208A000 */
#define H_TICKS_PER_MS 0x028  /* DGT ticks per millisecond */
#define H_TIMER_PERIOD 0x02C  /* ticks added when the count steps back; 0 = MATCH when clear-on-match */
#define H_ITER_CAP_PER_MS 0x030 /* polls without a millisecond passing before one is forced */
#define H_STUCK_LIMIT 0x034   /* identical consecutive timer reads that mean "timer dead" */
#define H_WORDS_PA 0x038      /* word channel: physical address, 0 = off */
#define H_WORDS_LEN 0x03C     /* must be >= WORDS_BYTES; only the first WORDS_BYTES are used */
#define H_RING_PA 0x040       /* ring channel: address of the ring header (+0 magic), 0 = off */
#define H_RING_LEN 0x044      /* size of that ring half including its 0x20-byte header */
#define H_RING_MAGIC 0x048    /* magic the payload must find at +0, else the ring is not touched */
#define H_RING_BUDGET 0x04C   /* most bytes the payload may append */
#define H_RING_EVERY 0x050    /* a ring line for every Nth heartbeat (0 = none) */
#define H_HOLD_PERIOD_MS 0x054
#define H_HOLD_COUNT 0x058    /* heartbeat -> wait -> pet, this many times */
#define H_HOLD_RECORD_EVERY 0x05C /* a record for every Nth heartbeat (0 = none) */
#define H_FINAL_TICK_MS 0x060
#define H_FINAL_WAIT_MS 0x064 /* after this long without a reset: ST_NOBITE */
#define H_FINAL_RING_EVERY 0x068
#define H_WDT_BARK 0x06C      /* ticks (32768 Hz) for the reprogram sequences */
#define H_WDT_BITE 0x070
#define H_ENTRY_PA 0x074      /* 0 = do not jump, wait for the bite */
#define H_ENTRY_R0 0x078
#define H_ENTRY_R1 0x07C
#define H_ENTRY_R2 0x080
#define H_NSEG 0x084          /* relocation segments, 0..MAX_SEG */
#define H_NDENY 0x088         /* deny ranges, 0..MAX_DENY */
#define H_RAM_LO 0x08C        /* lowest address the payload may write */
#define H_RAM_LAST 0x090      /* highest address the payload may write */
#define H_SEG_OFF 0x094       /* = H_SEG */
#define H_DENY_OFF 0x098      /* = H_DENY */
#define H_RT_OFF 0x09C        /* = H_RT */
#define H_RT_SIZE_F 0x0A0     /* = H_RT_SIZE */
#define H_JUMP_WDT_BARK 0x0A4 /* ticks for F_WDT_JUMP_REPROGRAM */
#define H_JUMP_WDT_BITE 0x0A8
#define H_LOG_PA 0x0AC        /* text log: physical address of a plain ASCII area, 0 = off */
#define H_LOG_LEN 0x0B0       /* its size in bytes */
/* 0x0B4..0x0BF: TrustZone pet schedule, used with F_TZ_PET only (version 2); 0 otherwise */
#define H_TZ_FIRST_MS 0x0B4   /* first TrustZone pet this long after entry (checked after every hold period) */
#define H_TZ_PERIOD_MS 0x0B8  /* then one every this long */
#define H_TZ_COUNT 0x0BC      /* bits 0..7: pets to send, 1..TZ_MAX_TOKENS; bits 8..31: most `smc`
                                 instructions for one pet (TrustZone answering "interrupted" every time) */
#define H_SEG 0x0C0           /* MAX_SEG x { dst_pa, len, sum, reserved } */
#define SEG_DST 0
#define SEG_LEN 4
#define SEG_SUM 8
#define SEG_SIZE 16
#define MAX_SEG 8
#define H_DENY 0x140          /* MAX_DENY x { first, last } (inclusive) */
#define DENY_SIZE 8
#define MAX_DENY 8
#define H_TZ_WIN_LO 0x178     /* with F_TZ_PET the last deny slot is not a deny range (H_NDENY < MAX_DENY):
                                 it is the window the loader's SCM buffer page must lie in. That page is the
                                 one address inside a deny range that the payload writes */
#define H_TZ_WIN_LAST 0x17C
/* ---- runtime area: written by the loader on the device, not covered by the checksum */
#define H_RT 0x180
#define H_RT_SIZE 0x80
#define H_RT_MAGIC 0x180      /* PAYLOAD_RT_MAGIC when the loader filled this area, else 0 */
#define H_RT_SEG_SRC 0x184    /* MAX_SEG x source physical address */
#define H_RT_WORDS 0x1A4      /* 8 words the loader may set; copied to the trace as they are */
#define RT_WORDS 8
#define H_RT_RUN_ID 0x1C4     /* run id chosen by the loader (a new value for every run): goes to word[W_RUN_ID] */
#define PAYLOAD_RT_MAGIC 0x4C443242 /* "B2DL" */

/* ---- H_FLAGS */
#define F_WDT_PET 0x001            /* pet (RST <- 1) at entry and after every hold period */
#define F_WDT_FINAL_REPROGRAM 0x002 /* after the hold: reprogram for a quick bite (H_WDT_BARK/BITE) */
#define F_WDT_FALLBACK 0x004       /* after ST_NOBITE: issue the quick-bite sequence once */
#define F_WDT_JUMP_PET 0x008       /* pet right before the jump to H_ENTRY_PA */
#define F_WDT_JUMP_REPROGRAM 0x010 /* reprogram (H_JUMP_WDT_*) right before the jump */
#define F_VECTORS 0x020            /* SCTLR.V <- 0, VBAR <- the payload's vectors */
#define F_WORDS_CLEAR 0x040        /* zero the word page before the first trace, except the loader's
                                      words W_LOADER_FIRST..W_LOADER_LAST. Done with the caches off,
                                      so it does not depend on the loader's own clearing having
                                      reached RAM */
#define F_KNOWN_MASK 0x07F
#define F_TZ_PET 0x080             /* version 2 only: pet the TrustZone secure watchdog during the hold with
                                      the tokens of the loader's table (H_TZ_*, TZ_TAB_*) */
#define TZ_KNOWN_MASK 0x0FF        /* F_KNOWN_MASK of a version 2 template */

/* ---- KPSS timer block (CPU0 alias) of the MSM8960: timer and AP watchdog register offsets. */
#define KPSS_BASE 0x0208A000
#define KPSS_UNK00 0x00       /* BlackBerry writes 0x10 before EN <- 0; meaning unknown */
#define KPSS_DGT_MATCH 0x24
#define KPSS_DGT_COUNT 0x28
#define KPSS_DGT_EN 0x2C
#define KPSS_WDT_RST 0x38
#define KPSS_WDT_EN 0x40
#define KPSS_WDT_STS 0x44
#define KPSS_WDT_BARK 0x4C
#define KPSS_WDT_BITE 0x5C
#define KPSS_UNK88 0x88       /* BlackBerry tests bit 24 */

/* ---- MSM8974 (the Passport, PAYLOAD_SOC_MSM8974 builds): no KPSS block of that kind. The AP
 * watchdog is a page of its own, and the clock is the MPM sleep counter, a free-running 32-bit
 * up-counter at 32768 Hz in another page, which the payload only reads. H_KPSS_BASE carries
 * M74_WDT_BASE or 0, and 0 switches off the clock as well, as on the MSM8960. */
#define M74_WDT_BASE 0xF9017000
#define M74_WDT_RST 0x04
#define M74_WDT_EN 0x08
#define M74_WDT_STS 0x0C
#define M74_WDT_BARK 0x10
#define M74_WDT_BITE 0x14
#define M74_MPM_BASE 0xFC4A3000
#define M74_MPM_COUNT 0x00

/* ---- trace: word channel (one 4 KiB page, 1024 words). Not the Linux breadcrumb page: the
 * kernel has its own page and the payload never writes that one. */
#define WORDS_BYTES 0x1000
#define PAYLOAD_WORDS_MAGIC 0x57443242 /* "B2DW" */
#define W_MAGIC 0             /* PAYLOAD_WORDS_MAGIC */
#define W_RUN_ID 1            /* H_RT_RUN_ID (written only when the loader filled the runtime area) */
#define W_SEQ 2               /* traces written so far */
#define W_LAST 3              /* PAYLOAD_CODE | last stage; word[stage] holds the same value */
#define W_MS 4                /* milliseconds since entry at the last trace */
#define W_TRAW 5              /* raw DGT count at the last trace */
#define W_VALUE 6             /* value of the last trace */
#define W_NREC 7              /* records written (the ring of records wraps at NREC) */
#define PAYLOAD_CODE 0x51320000
#define W_LOADER_FIRST 0xC0   /* word[0xC0..0xDF]: the loader's, never written by the payload */
#define W_LOADER_LAST 0xDF
/* stage numbers 0x01..0x7e are the Linux kernel's (q20_breadcrumb.h, its own page); 0x80..0x9F
 * are the payload's; 0xC0..0xDF are free for the loader, which may write word[0xC0..0xDF] of this
 * page before the jump */
#define ST_ENTER 0x80         /* header valid, channels up            value = blob base */
#define ST_PET0 0x81          /* first pet done                       value = WDT_STS before it */
#define ST_VECTORS 0x82       /* own vectors installed                value = VBAR */
#define ST_HOLD 0x83          /* hold loop starts                     value = H_HOLD_COUNT */
#define ST_BEAT 0x84          /* heartbeat (repeated)                 value = index from 0 */
#define ST_HOLD_END 0x85      /* hold loop left                       value = pets so far */
#define ST_RELOC_CHECK 0x86   /* relocation list accepted             value = segments */
#define ST_RELOC_COPY 0x87    /* every segment copied                 value = bytes */
#define ST_RELOC_OK 0x88      /* every copy matches its checksum      value = segments */
#define ST_JUMP 0x89          /* last trace before the jump           value = entry */
#define ST_FINAL 0x8A         /* no more pets from here               value = FIN_* */
#define ST_REPROG 0x8B        /* quick-bite sequence written          value = bite ticks */
#define ST_TICK 0x8C          /* final wait tick (repeated)           value = index from 0 */
#define ST_NOBITE 0x8D        /* H_FINAL_WAIT_MS passed, still alive  value = ms since ST_FINAL */
#define ST_FALLBACK 0x8E      /* fallback quick-bite sequence written value = bite ticks */
#define ST_E_TIMER 0x90       /* timer unusable                       value = TMR_* */
#define ST_E_RING 0x91        /* ring refused, not touched (again)    value = RING_E_* */
#define ST_E_RELOC 0x92       /* relocation refused, nothing copied   value = REL_E_* << 8 | index */
#define ST_E_VERIFY 0x93      /* a copy does not match its checksum   value = index */
#define ST_E_EXC 0x94         /* exception caught                     value = vector offset */
#define ST_E_STATE 0x95       /* entry state is not the contract      value = SCTLR */
#define ST_TZ_TABLE 0x96      /* token table and buffer page accepted value = tokens in the table */
#define ST_TZ_PRE 0x97        /* last trace before `smc`              value = pet index from 0 */
#define ST_TZ_RET 0x98        /* first trace after `smc` returned     value = r0 */
#define ST_TZ_STATUS 0x99     /* status word TrustZone left (+0x18)   value = that word (0 = accepted) */
#define ST_TZ_HDR 0x9A        /* buffer header after the call         value = w0 | w1 << 8 | w2 << 16 (low bytes);
                                 0x18, 0x10, 0 went in; the stock software's pets come back as 0x0c, 0x0c, 1 */
#define ST_E_TZ 0x9B          /* TrustZone pet refused or failed      value = TZ_E_* | pet index << 8 */

#define FIN_NORMAL 1          /* hold done, no entry address */
#define FIN_TIMER 2
#define FIN_RELOC 3
#define FIN_VERIFY 4
#define FIN_EXC 5

#define TMR_OK 0
#define TMR_NONE 1            /* H_KPSS_BASE is 0 */
#define TMR_DISABLED 2        /* DGT_EN bit 0 is clear */
#define TMR_STUCK 3           /* the count did not change for H_STUCK_LIMIT reads */

#define RING_E_RANGE 1        /* address/length not allowed */
#define RING_E_MAGIC 2
#define RING_E_SIZE 3         /* buf_size is 0 or larger than the half allows */
#define RING_E_INDEX 4        /* buf_idx >= buf_size */
#define RING_E_BUDGET 5       /* H_RING_BUDGET used up (not an error) */
#define RING_E_CHANGED 6      /* magic or buf_size changed between two lines */

#define REL_E_COUNT 1         /* H_NSEG > MAX_SEG */
#define REL_E_RT 2            /* runtime area not filled by the loader */
#define REL_E_ALIGN 3
#define REL_E_DST 4           /* destination outside RAM, in a deny range, or over the blob/trace */
#define REL_E_SRC 5           /* source outside RAM or over the blob */
#define REL_E_DSTDST 6        /* two destinations overlap */
#define REL_E_ORDER 7         /* an earlier copy would overwrite a later source */
#define REL_E_ENTRY 8         /* entry not word aligned or outside every destination */

#define TZ_E_MAGIC 1          /* no table at base + H_FILE_SIZE (the loader did not fill it) */
#define TZ_E_COUNT 2          /* token count 0 or above TZ_MAX_TOKENS */
#define TZ_E_SUM 3            /* table checksum */
#define TZ_E_BUF 4            /* buffer page not aligned, outside the window, in a deny range, or over the
                                 blob, a trace channel or a relocation destination */
#define TZ_E_SCHEDULE 5       /* the header asks for no pet or for more pets than the table has tokens */
#define TZ_E_READBACK 6       /* the buffer does not hold what was just written: no smc, no further pets */
#define TZ_E_TRIES 7          /* r0 was still 1 (interrupted) after the allowed smc instructions: no further pets */
#define TZ_E_R0 8             /* smc returned r0 != 0 */
#define TZ_E_STATUS 9         /* r0 == 0 but the status word is not 0 */

/* ---- TrustZone pet (version 2). The SCM buffer is the stock manager's own (trustzone-msm8x60
 * keeps its physical address; `tzwdt-state` prints it as tzbuf pa). Offsets are from that address;
 * the payload writes exactly the words the manager writes before its smc: +0x00..+0x17 and
 * +0x20..+0x43. +0x18 and +0x1c are TrustZone's to write. */
#define TZ_PAGE 0x1000        /* the page the buffer starts in: the unit of the address check */
#define TZ_SCM_LEN 0x18       /* +0x00 */
#define TZ_SCM_BUF_OFF 0x10   /* +0x04 */
#define TZ_SCM_RESP_OFF 0     /* +0x08 */
#define TZ_SCM_ID 0x0003F840  /* +0x0c: service 254, command 0x40 */
#define TZ_SCM_ARG_LEN 0x2C   /* +0x14; +0x10 is the buffer address + TZ_BUF_STATUS */
#define TZ_BUF_STATUS 0x18
#define TZ_BUF_VALUE 0x1C
#define TZ_BUF_TOKEN 0x20     /* 32 bytes */
#define TZ_BUF_HLEN 0x40      /* <- TZ_TOKEN_BYTES */
#define TZ_BUF_BYTES 0x44
/* token table: TZ_TAB_BYTES at base + H_FILE_SIZE (inside the blob's own memory, above the file
 * image, so not under the header checksum). Written by the loader after it copied the file. */
#define PAYLOAD_TZ_MAGIC 0x5A303251 /* "Q20Z" */
#define TZ_TAB_BYTES 0x400
#define TZ_TAB_MAGIC 0x00
#define TZ_TAB_COUNT 0x04     /* tokens, 1..TZ_MAX_TOKENS */
#define TZ_TAB_BUF_PA 0x08    /* physical address of the stock SCM buffer (4 KiB aligned) */
#define TZ_TAB_COUNTER 0x0C   /* counter of token 0 = the stock daemon's counter + 1 (trace only) */
#define TZ_TAB_SUM 0x10       /* rol-add checksum of the words [0, TZ_TAB_TOKENS + 32 * count), this one as 0 */
#define TZ_TAB_LEFT_MS 0x14   /* loader: milliseconds to the next stock pet at its last look (trace only) */
#define TZ_TAB_INFO 0x18      /* two words for the loader (trace only) */
#define TZ_TAB_TOKENS 0x20    /* count x 32 bytes, token i = SHA-256(LE32(counter + i) || H) */
#define TZ_TOKEN_BYTES 32
#define TZ_MAX_TOKENS 24

/* aux words (word index) */
#define AUX_LOG_AT 0x180      /* bytes of text log written */
#define AUX_LOG_STATE 0x181   /* 0 off, 1 on, 2 full, 3 refused (range) */
#define AUX_RING_STATE 0x182  /* 0 off or not asked, 1 on, else 0x100 | RING_E_* */
#define AUX_BEATS 0x185
#define AUX_TICKS 0x186
#define AUX_PETS 0x187
#define AUX_MS_FINAL 0x188    /* milliseconds since entry when the pets stopped */
#define AUX_CPSR 0x189        /* CPSR at entry (before the switch to SVC) */
#define AUX_SCTLR 0x18A       /* SCTLR at entry */
#define AUX_MPIDR 0x18B
#define AUX_BASE 0x18C
#define AUX_FLAGS 0x18D
#define AUX_CPSR_NOW 0x18E    /* CPSR after `cpsid aif, #0x13` */
#define AUX_ERR 0x18F         /* last error value */
#define AUX_EXC_VEC 0x190
#define AUX_EXC_LR 0x191
#define AUX_EXC_SPSR 0x192
#define AUX_WDT_EN 0x194      /* read at entry, before the first pet */
#define AUX_WDT_STS 0x195
#define AUX_WDT_BARK 0x196
#define AUX_WDT_BITE 0x197
#define AUX_WDT_88 0x198
#define AUX_DGT_EN 0x199
#define AUX_DGT_MATCH 0x19A
#define AUX_PERIOD 0x19B      /* period the payload uses */
#define AUX_GLITCHES 0x19C    /* timer steps larger than 128 ms, ignored */
#define AUX_CAPPED 0x19D      /* milliseconds forced by H_ITER_CAP_PER_MS */
#define AUX_TMR_STATE 0x19E   /* TMR_* */
#define AUX_WDT_STS_NOW 0x19F /* WDT_STS at the last final tick */
#define AUX_RT_WORDS 0x1A0    /* 8 words copied from H_RT_WORDS */
#define AUX_RT_MAGIC 0x1A8
#define AUX_SEG_SUM 0x1B0     /* MAX_SEG words: checksum computed over each destination */
#define AUX_TZ_STATE 0x1C0    /* 0 not asked, 1 table accepted, 2 stopped after a failure, else 0x100 | TZ_E_* */
#define AUX_TZ_PA 0x1C1       /* buffer address from the table */
#define AUX_TZ_NTOK 0x1C2
#define AUX_TZ_COUNTER0 0x1C3 /* TZ_TAB_COUNTER */
#define AUX_TZ_LEFT_MS 0x1C4  /* TZ_TAB_LEFT_MS */
#define AUX_TZ_SENT 0x1C5     /* pets that reached the smc */
#define AUX_TZ_OK 0x1C6       /* of those: r0 == 0 and status == 0 */
#define AUX_TZ_LAST_MS 0x1C7  /* milliseconds since entry at the last ST_TZ_PRE */
#define AUX_TZ_R0 0x1C8       /* r0 of the last smc */
#define AUX_TZ_TRIES 0x1C9    /* smc instructions the last pet took (1 = not interrupted) */
#define AUX_TZ_COUNTER 0x1CA  /* counter of the last token sent */
#define AUX_TZ_INFO 0x1CC     /* 2 words: TZ_TAB_INFO */
#define AUX_TZ_PRE0 0x1D0     /* 8 words: buffer +0x00..+0x1f as found before the first pet wrote it */
#define AUX_TZ_POST 0x1D8     /* 8 words: buffer +0x00..+0x1f after the last smc */
#define REC_BASE 0x200        /* NREC records of 4 words: code, seq, ms, value */
#define NREC 128

/* one line, the same in the text log and in the ring:
 * "B2DH s=%02x n=%04x t=%08x v=%08x\n" (39 bytes; n is the low 16 bits of the sequence number,
 * t is milliseconds since entry). The text log starts with "B2DH id=%08x\n"; the first ring line
 * has '\n' in front. */
#define RING_LINE 40          /* bound of one line */
#define LOG_MIN 256           /* smallest text log accepted */
#define RING_HDR 0x20
#define RING_OFF_MAGIC 0
#define RING_OFF_SIZE 4
#define RING_OFF_IDX 8

/* trace modes */
#define CR_RECORD 1
#define CR_RING 2

#endif

/* SPDX-License-Identifier: Apache-2.0
 * Copyright The bb2droid Authors
 *
 * Host flow test: force-included before handoff-loader.c. Maps the QNX memory calls handoff-loader uses onto
 * shim.c, which serves a fake physical address space. See shim.c. */
#ifndef SHIM_H
#define SHIM_H
#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/types.h>

typedef long long off64_t;
#define PROT_NOCACHE 0x00800000
#define MAP_PHYS 0x04000000
#define NOFD (-1)
#define MS_INVALIDATE_ICACHE 0x1000000

void *shim_mmap64(void *address, size_t length, int prot, int flags, int fd, off64_t offset);
int shim_munmap(void *address, size_t length);
int shim_mem_offset64(const void *address, int fd, size_t length, off64_t *offset, size_t *contiguous);
int shim_msync(void *address, size_t length, int flags);
int shim_mlockall(int flags);
#define mmap64 shim_mmap64
#define munmap shim_munmap
#define mem_offset64 shim_mem_offset64
#define msync shim_msync
#define mlockall shim_mlockall

/* The timer registers are computed when read (handoff-loader.c: timer_reg). */
uint32_t shim_timer_reg(uint32_t offset);
/* MSM8974: the AP watchdog's own page (handoff-loader.c: wdt_reg). */
uint32_t shim_wdt_reg(uint32_t offset);
/* clock_gettime() as QNX serves it: it moves once per system tick (976562 ns here). */
#include <time.h>
int shim_clock_gettime(int clock, struct timespec *t);
#define clock_gettime shim_clock_gettime /* shim.c undoes this for its own use */
/* The counter of bide comes from /proc/<pid>/as (open read-only, lseek64, read 4 bytes).
 * Every other path goes to the host's calls. */
#include <fcntl.h>
#include <unistd.h>
int shim_open(const char *path, int flags, ...);
ssize_t shim_read(int fd, void *buffer, size_t length);
int shim_close(int fd);
off64_t shim_lseek64(int fd, off64_t offset, int whence);
#define open shim_open /* shim.c undoes these three for its own use */
#define read shim_read
#define close shim_close
#define lseek64 shim_lseek64
#endif

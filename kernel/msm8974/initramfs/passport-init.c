// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
/*
 * First /init of the first Passport kernel (passport_handoff_defconfig).
 *
 * No libc: the build container only has the kernel cross compiler. RAM does
 * not survive the reset that ends a run (BB10's reset-cause asks for a hard
 * reset after it), so this program leaves no log to read. It proves that
 * user space was reached the only way that outlives the run: it mounts /proc
 * and writes to /proc/passport_handoff, which makes the kernel's
 * passport-handoff-wdog stop petting the AP watchdog init_s seconds later
 * (default 60) rather than kernel_s seconds after it started (default 120).
 * The time of the reset tells which happened. Then it sleeps.
 *
 * Build (kernel/msm8960/container-build.sh): arm-linux-gnueabi-gcc
 *   -march=armv7-a -marm -Os -ffreestanding -fno-stack-protector -nostdlib
 *   -static -o init passport-init.c
 */

static long sys(long nr, long a, long b, long c)
{
	register long r7 __asm__("r7") = nr;
	register long r0 __asm__("r0") = a;
	register long r1 __asm__("r1") = b;
	register long r2 __asm__("r2") = c;

	__asm__ volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2) : "memory");
	return r0;
}

#define NR_write	4
#define NR_open		5
#define NR_close	6
#define NR_mknod	14
#define NR_mount	21
#define NR_mkdir	39
#define NR_nanosleep	162

#define O_WRONLY	1
#define S_IFCHR		0020000

static int kmsg = -1;

static void put(const char *s)
{
	unsigned n = 0;

	while (s[n])
		n++;
	if (kmsg >= 0)
		sys(NR_write, kmsg, (long)s, n);
}

void passport_main(void)
{
	long ts[2];
	int fd;

	sys(NR_mkdir, (long)"/dev", 0755, 0);
	sys(NR_mkdir, (long)"/proc", 0755, 0);
	sys(NR_mknod, (long)"/dev/kmsg", S_IFCHR | 0600, (1 << 8) | 11);
	kmsg = sys(NR_open, (long)"/dev/kmsg", O_WRONLY, 0);
	put("<1>PASSPORT-INIT: user space reached\n");

	if (sys(NR_mount, (long)"proc", (long)"/proc", (long)"proc") != 0) {
		put("<1>PASSPORT-INIT: mounting /proc failed\n");
	} else {
		fd = sys(NR_open, (long)"/proc/passport_handoff", O_WRONLY, 0);
		if (fd < 0) {
			put("<1>PASSPORT-INIT: no /proc/passport_handoff\n");
		} else {
			sys(NR_write, fd, (long)"init\n", 5);
			sys(NR_close, fd, 0, 0);
			put("<1>PASSPORT-INIT: told the watchdog driver\n");
		}
	}
	ts[0] = 3600;
	ts[1] = 0;
	for (;;)
		sys(NR_nanosleep, (long)ts, 0, 0);
}

__asm__(".text\n"
	".global _start\n"
	".type _start, %function\n"
	"_start:\n"
	"	mov	fp, #0\n"
	"	bl	passport_main\n"
	"1:	b	1b\n");

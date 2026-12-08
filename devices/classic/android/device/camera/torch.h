// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): the torch of camera.q20, kept apart from the libhardware glue (camera.c) so that
 * the host test (hosttest/) can run it without Android headers.
 *
 * The kernel (patches 0096-0099, q20_torch=on) offers the torch as the LED class device "torch":
 *   /sys/class/leds/torch/brightness   write 1 to switch on, 0 to switch off; reading gives the real state.
 * A write only queues the request: the kernel does the I2C transfers and its checks (battery, temperature,
 * the chip's status) in a work item, so the state read back follows a few milliseconds later, or never when
 * the kernel refuses. The kernel also switches the torch off by itself: after limit_s seconds (at most 300),
 * when a check fails while lit, at suspend, reboot and power-off. It enforces every safety limit itself;
 * nothing here can make the torch brighter or longer-lived than the kernel allows.
 *
 * What this unit adds:
 *   - q20_torch_set() writes the request and waits until the state read back matches (Q20_TORCH_CONFIRM_MS).
 *     A switch-on the kernel does not confirm is withdrawn (0 written) and reported as -EUSERS.
 *   - While the torch is on, a thread reads the state every Q20_TORCH_WATCH_MS and notices when the kernel
 *     switched it off. While it is off, the thread sleeps without a timeout (no wake-ups).
 *   - Every change is reported through the report callback, from that thread and never from inside
 *     q20_torch_set(). The camera service of 12L holds its service, flashlight and provider-manager locks while
 *     it calls set_torch_mode, and the report goes back into it; its report path takes none of those today,
 *     but a report from another thread does not depend on that staying so.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* The node, and the only path this HAL opens. */
#define Q20_TORCH_NODE "/sys/class/leds/torch/brightness"

/* How long q20_torch_set() waits for the kernel to confirm a change, and how often it reads meanwhile. */
#define Q20_TORCH_CONFIRM_MS 1000
#define Q20_TORCH_STEP_MS 10
/* How often the state is read while the torch is on. */
#define Q20_TORCH_WATCH_MS 1000

struct q20_torch;

/* on: 1 = the torch is on (TORCH_MODE_STATUS_AVAILABLE_ON), 0 = off (TORCH_MODE_STATUS_AVAILABLE_OFF). */
typedef void (*q20_torch_report_fn)(void *ctx, int on);

/*
 * Opens the torch at the node path. Returns 0 and the handle, or a negative errno:
 *   -ENOENT  no torch node (a kernel without q20_torch=on, or the release kernel): the module offers no camera
 *   other    the node exists but cannot be read, or no thread could be started
 * A torch found on is switched off first (the framework starts with every torch off). Its report thread
 * starts here.
 */
int q20_torch_open(struct q20_torch **out, const char *node, q20_torch_report_fn report, void *ctx);

/*
 * Switches the torch on (on != 0) or off. Returns 0 when the kernel confirmed the new state, else -EUSERS: the
 * node could not be written, or the kernel did not confirm the change in time (a switch-on it refused:
 * battery, temperature, the chip). The state then stays what the kernel reads. -EUSERS ("the resources the
 * torch needs are not available") is one of the few failures the framework turns into an exception the
 * flashlight tile catches; see camera.c.
 * The report of the change follows from the report thread.
 */
int q20_torch_set(struct q20_torch *torch, int on);

/* 1 when the torch is on as far as this unit knows, else 0. */
int q20_torch_is_on(struct q20_torch *torch);

/* Stops the report thread and frees the handle (the host test; the module keeps its handle for good). */
void q20_torch_close(struct q20_torch *torch);

/*
 * The node I/O (torch_node.c; the host test brings its own stand-in for the state tests):
 *   q20_torch_node_read   1 or 0 as the node reads, or a negative errno
 *   q20_torch_node_write  0, or a negative errno
 */
int q20_torch_node_read(const char *node);
int q20_torch_node_write(const char *node, int on);

#ifdef __cplusplus
}
#endif

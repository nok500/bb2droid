// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): reading and writing the torch node of the kernel's LED class device (torch.h).
 * The node is opened anew for every access (a sysfs attribute is read from offset 0 of a fresh open), never
 * created, never truncated, and only "0\n" or "1\n" is written to it.
 */
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include "torch.h"

int q20_torch_node_read(const char *node)
{
    char buf[8];
    ssize_t n, i;
    int digits = 0, value = 0;
    int fd = open(node, O_RDONLY | O_CLOEXEC);

    if (fd < 0)
        return -errno;
    do {
        n = read(fd, buf, sizeof(buf));
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        int err = -errno;
        close(fd);
        return err;
    }
    close(fd);
    /* The LED class prints the brightness as a decimal number and a newline. Any value but 0 is on
     * (max_brightness is 1). Anything else is refused. */
    for (i = 0; i < n && buf[i] >= '0' && buf[i] <= '9'; i++, digits++)
        value |= buf[i] != '0';
    if (digits == 0 || (i < n && buf[i] != '\n'))
        return -EINVAL;
    return value;
}

int q20_torch_node_write(const char *node, int on)
{
    const char *value = on ? "1\n" : "0\n";
    ssize_t n;
    int fd = open(node, O_WRONLY | O_CLOEXEC);

    if (fd < 0)
        return -errno;
    do {
        n = write(fd, value, 2);
    } while (n < 0 && errno == EINTR);
    if (n != 2) {
        int err = n < 0 ? -errno : -EIO;
        close(fd);
        return err;
    }
    if (close(fd) != 0 && errno != EINTR)
        return -errno;
    return 0;
}

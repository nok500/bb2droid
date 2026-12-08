#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Long-run watcher for the phone's Linux USB serial shell (ACM gadget).

Waits for the port, keeps it open, sends a status command every PERIOD seconds and appends
everything the shell prints to a log with Mac wall-clock stamps.  Extra commands: write them to
the file given with -c; the watcher sends the file's content once and removes it.

  tools/serial/usb-long-watch.py -o LOG [-c CMDFILE] [-t TOTAL_S] [-p PERIOD_S]
                                 [--port PATH | --glob PATTERN] [--stall S] [--keepalive S]

  --port PATH     the device node (default /dev/cu.usbmodemQ20TEST1)
  --glob PATTERN  open the first node that matches PATTERN instead, looked up again at every
                  open (tools/host-run/watch.sh passes '/dev/cu.usbmodem*')
  --stall S       seconds of silence after a send before the port is reopened (default 30;
                  0 switches the stall check off)
  --keepalive S   send ":" when nothing was sent for S seconds (default 0: never)

Stall check.  The phone's shell echoes every line it is sent, so when something was sent and
nothing at all has been read for S seconds, the phone-to-Mac direction has stopped.  On macOS
this happened with the port open and no error: writes were accepted, nothing came back, and a
fresh open of the port brought the echo and the output back at once.  The watcher then logs a
"STALL:" line, closes the port, waits until a node exists, opens it again and goes on.  It sends
nothing twice: in the stalls seen, what had been sent into the stopped port had reached the
phone and ran right after the reopen, so a second copy would have run twice.  A command still
waiting in CMDFILE is sent after the reopen.  While the silence goes on, each further reopen
waits twice as long as the one before (up to 10 minutes); any input resets that.

The port is also reopened when its node disappears or is replaced by another device of the same
name, and when it reports a hang-up.  Output goes out without blocking.  The first line after
every open starts with ^U, which makes the phone's shell drop a line that a closed port (or an
earlier watcher) left half sent; on an empty line it does nothing.  The port is opened for
exclusive use (TIOCEXCL), so a second watcher or terminal program gets "Resource busy" instead
of silently taking part of the input.

The status command reads only sysfs and dmesg.  It never touches /dev/mem.
"""
import argparse, errno, fcntl, glob, os, select, struct, sys, termios, time

STATUS = ("echo ==ST $(cut -d' ' -f1 /proc/uptime); "
          "cat /sys/devices/platform/q20-tz-wdt/stats 2>&1; "
          "dmesg | grep -E 'tz: pet|NOT ACCEPTED|tft|wdt' | tail -n 4\n")
MAX_GAP = 600.0       # longest wait between two reopens while the port stays silent
REOPEN_PAUSE = 1.0    # between closing a stalled or hung-up port and opening it again
GONE_LIMIT = 45.0     # stop when the node has been gone this long after the first open
KILL_LINE = b"\x15"   # ^U: the phone's shell drops the line typed so far


def stamp(t=None):
    return time.strftime("%H:%M:%S", time.localtime(t))


def open_port(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        if hasattr(termios, "TIOCEXCL"):
            fcntl.ioctl(fd, termios.TIOCEXCL)
        a = termios.tcgetattr(fd)
        a[0] = 0; a[1] = 0; a[3] = 0
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        a[6][termios.VMIN] = 0; a[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, a)
    except (OSError, termios.error) as e:
        os.close(fd)
        if isinstance(e, OSError):
            raise
        raise OSError(*e.args)
    return fd


def unsent(fd):
    """Bytes the system still holds for sending, or 0 when it cannot tell."""
    try:
        return struct.unpack("i", fcntl.ioctl(fd, termios.TIOCOUTQ, b"\0" * 4))[0]
    except (AttributeError, OSError):
        return 0


def close_port(fd):
    """Close at once: drop output that a stopped port would never send (a close could wait for
    it) and the exclusive-use flag, which some systems keep on the device after the close."""
    try:
        termios.tcflush(fd, termios.TCOFLUSH)
    except (OSError, termios.error):
        pass
    try:
        fcntl.ioctl(fd, termios.TIOCNXCL)
    except (AttributeError, OSError):
        pass
    try:
        os.close(fd)
    except OSError:
        pass


def node_id(path):
    st = os.stat(path)
    return (st.st_dev, st.st_ino, st.st_rdev)


class Watcher:
    def __init__(self, a, out):
        self.a = a
        self.out = out
        self.t0 = time.time()
        self.fd = None
        self.path = None
        self.node = None
        self.seen = None              # time of the first open
        self.gone = None              # since when no node exists
        self.resume_at = 0.0          # no open before this
        self.checked = 0.0            # last check of the node
        self.open_error = None
        self.open_error_at = 0.0
        self.nxt = 0.0                # next status command
        self.buf = b""                # input after the last newline
        self.pending = b""            # output the port has not taken yet
        self.started = False          # part of `pending` has gone out
        self.kill_line = False        # start the next line with ^U (first line after an open)
        self.last_send = 0.0
        self.unanswered = None        # first send since the last input
        self.empty_reads = 0
        self.reopens = 0              # reopens after a stall, in all
        self.quiet_reopens = 0        # reopens after a stall since the last input
        self.not_before = 0.0         # no reopen after a stall before this

    def log(self, msg):
        self.out("[%s] %s\n" % (stamp(), msg))

    def find(self):
        if self.a.glob:
            names = sorted(glob.glob(self.a.glob))
            return names[0] if names else None
        return self.a.port if os.path.exists(self.a.port) else None

    def try_open(self, now):
        """One attempt to open the port. Returns False when the watcher should stop."""
        path = self.find()
        if path is None:
            if self.seen is not None:
                if self.gone is None:
                    self.gone = now
                    self.log("PORT GONE %.0f s after first open" % (now - self.seen))
                elif now - self.gone > GONE_LIMIT:
                    self.log("port did not come back, stop")
                    return False
            time.sleep(0.5)
            return True
        try:
            fd = open_port(path)
            try:
                node = node_id(path)
            except OSError:
                close_port(fd)
                raise
        except OSError as e:
            if str(e) != self.open_error or now - self.open_error_at > 30:
                hint = " (another program has the port open)" if e.errno == errno.EBUSY else ""
                self.log("open failed: %s%s" % (e, hint))
                self.open_error, self.open_error_at = str(e), now
            time.sleep(1)
            return True
        self.fd, self.path, self.node = fd, path, node
        self.open_error = None
        if self.seen is None:
            self.seen = now
        self.gone = None
        self.checked = now
        self.nxt = now + 3
        self.last_send = now
        self.empty_reads = 0
        if self.pending:        # a line the closed port had taken nothing of goes out now
            self.pending, self.kill_line, self.unanswered = KILL_LINE + self.pending, False, now
        else:
            self.kill_line, self.unanswered = True, None
        self.log("PORT OPEN %s (+%.0f s after watch start)" % (path, now - self.t0))
        return True

    def close(self, msg, pause=0.0):
        """Close the port and log why. The rest of a line that had gone out in part is dropped
        (the next open starts with ^U). The partial input line is kept: the rest of it comes
        after the reopen."""
        if self.fd is None:
            self.log(msg)
            return
        queued = unsent(self.fd)
        close_port(self.fd)
        self.fd = None
        if self.started:
            msg += "; the last %d bytes of a command were not sent" % len(self.pending)
            self.pending, self.started = b"", False
        if queued:
            msg += "; %d bytes the port had not sent yet were dropped" % queued
        self.log(msg)
        self.unanswered = None
        self.empty_reads = 0
        self.resume_at = time.time() + pause

    def received(self, d):
        self.unanswered = None
        self.quiet_reopens = 0
        self.not_before = 0.0
        self.empty_reads = 0
        self.buf += d
        while b"\n" in self.buf:
            line, self.buf = self.buf.split(b"\n", 1)
            self.log(line.decode("utf-8", "replace").rstrip("\r"))

    def flush(self):
        try:
            n = os.write(self.fd, self.pending)
        except BlockingIOError:
            return
        self.pending = self.pending[n:]
        self.started = bool(self.pending) and (self.started or n > 0)

    def send(self, data, now):
        if self.kill_line:
            data, self.kill_line = KILL_LINE + data, False
        self.pending, self.started = data, False
        if self.unanswered is None:
            self.unanswered = now
        self.last_send = now
        self.flush()

    def take_command(self, now):
        """The content of the command file, or None. A file without a final newline that is
        younger than a second is taken as still being written."""
        try:
            st = os.stat(self.a.c)
            with open(self.a.c, "rb") as f:
                data = f.read()
        except OSError:
            return None
        if not data.endswith(b"\n") and now - st.st_mtime < 1.0:
            return None
        try:
            os.remove(self.a.c)
        except OSError:
            return None
        return data

    def step(self, now):
        if now - self.checked >= 1.0:
            self.checked = now
            try:
                node = node_id(self.path)
            except OSError:
                self.close("PORT GONE: %s was removed" % self.path)
                return
            if node != self.node:
                self.close("PORT REPLACED: %s is another device now, opening it again" % self.path)
                return
        r, w, _ = select.select([self.fd], [self.fd] if self.pending else [], [], 0.25)
        now = time.time()
        if r:
            try:
                d = os.read(self.fd, 65536)
            except BlockingIOError:
                d = None
            if d:
                self.received(d)
            elif d is not None:
                # Readable but nothing to read, again and again: the port has hung up.
                self.empty_reads += 1
                if self.empty_reads >= 3:
                    self.close("PORT HANGUP: %s reports end of file" % self.path, REOPEN_PAUSE)
                    return
        else:
            self.empty_reads = 0
        if w and self.pending:
            self.flush()
        if not self.pending:
            cmd = self.take_command(now) if self.a.c else None
            if cmd is not None:
                self.log(">>> %s" % cmd.decode("utf-8", "replace").strip())
                self.send(cmd if cmd.endswith(b"\n") else cmd + b"\n", now)
            elif now >= self.nxt:
                self.send(STATUS.encode(), now)
                self.nxt = now + self.a.p
            elif self.a.keepalive and now - self.last_send >= self.a.keepalive:
                self.log(">>> :")
                self.send(b":\n", now)
        if (self.a.stall and self.unanswered is not None
                and now - self.unanswered >= self.a.stall and now >= self.not_before):
            self.reopens += 1
            self.quiet_reopens += 1
            self.not_before = now + min(self.a.stall * 2 ** self.quiet_reopens, MAX_GAP)
            self.close("STALL: nothing read for %.0f s after a send at %s; closing the port to "
                       "open it again (reopen %d, the next one not before %s)"
                       % (now - self.unanswered, stamp(self.unanswered), self.reopens,
                          stamp(self.not_before)), REOPEN_PAUSE)


def main():
    ap = argparse.ArgumentParser(description="Long-run watcher for the phone's USB serial shell.")
    ap.add_argument("-o", required=True, help="log file (appended)")
    ap.add_argument("-c", default=None, help="command file, sent once and removed")
    ap.add_argument("-t", type=float, default=1600, help="lifetime, seconds")
    ap.add_argument("-p", type=float, default=30, help="status command period, seconds")
    ap.add_argument("--port", default="/dev/cu.usbmodemQ20TEST1")
    ap.add_argument("--glob", default=None, help="open the first node matching this instead")
    ap.add_argument("--stall", type=float, default=30, help="seconds; 0 = off")
    ap.add_argument("--keepalive", type=float, default=0, help="seconds; 0 = off")
    a = ap.parse_args()
    log = open(a.o, "a", buffering=1)

    def out(s):
        log.write(s); sys.stdout.write(s); sys.stdout.flush()
    w = Watcher(a, out)
    out("[%s] watch start, waiting for %s\n" % (stamp(), a.glob or a.port))
    while time.time() - w.t0 < a.t:
        now = time.time()
        if w.fd is None:
            if now < w.resume_at:
                time.sleep(min(0.25, w.resume_at - now))
            elif not w.try_open(now):
                break
            continue
        try:
            w.step(now)
        except OSError as e:
            w.close("port error: %s" % e)
            time.sleep(0.5)
    if w.fd is not None:
        close_port(w.fd)
    out("[%s] watch end; first open %s; %d reopen(s) after a stall\n"
        % (stamp(), "never" if w.seen is None else "%.0f s after start" % (w.seen - w.t0),
           w.reopens))


if __name__ == "__main__":
    main()

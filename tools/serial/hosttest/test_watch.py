#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host test of the serial watcher (tools/serial/usb-long-watch.py) and of
tools/host-run/serial-cmd.sh against a fake phone on a pseudo-terminal pair. It opens no serial
device and contacts no phone.

    python3 -I tools/serial/hosttest/test_watch.py [-v]

The fake phone holds the master side of a pty. The watcher opens the slave side through a
symbolic link that its --glob option finds (<work>/dev/cu.usbmodemFAKE1), as it finds
/dev/cu.usbmodem* on a Mac. The fake answers like the phone's shell: it echoes each line it gets
after a prompt and runs it with sh (/data/local/tmp is a folder of the work tree).

Its stall mode does what a phone did twice: input is still taken and kept, nothing comes back
while the watcher keeps its port open, and once the watcher has closed and opened the port again,
the kept lines are echoed and run in order. The tests check that the watcher finds the stall,
reopens the port, recovers and sends nothing twice; that serial-cmd.sh gets its answer through a
reopen and says why when none comes; that the watcher follows a replaced or vanished device node,
does not block on a port that takes no more input, keeps a queued command while there is no
port, and spaces out the reopens of a port that stays silent.

Everything it writes goes to tools/serial/out/work/hosttest/. Takes about 40 seconds.
"""

import errno
import os
import re
import select
import shutil
import subprocess
import sys
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SERIAL = os.path.dirname(HERE)
REPO = os.path.dirname(os.path.dirname(SERIAL))
WATCHER = os.path.join(SERIAL, 'usb-long-watch.py')
SERIAL_CMD = os.path.join(REPO, 'tools', 'host-run', 'serial-cmd.sh')
WORK = os.path.join(SERIAL, 'out', 'work', 'hosttest')
STALL = 1.5   # the watcher's stall time in these tests, seconds


class FakePhone(threading.Thread):
    """The phone's root shell on the master side of a pty.

    Modes: normal answers; stall keeps the input and answers it only after the far side has
    closed and opened the port again; dead takes the input and never answers; deaf does not read
    the master at all."""

    PROMPT = b'q20:/ # '

    def __init__(self, devdir, tmpdir):
        super().__init__(daemon=True)
        self.link = os.path.join(devdir, 'cu.usbmodemFAKE1')
        self.tmpdir = tmpdir
        self.lock = threading.Lock()
        self.mode = 'normal'
        self.ran = []           # lines run, in order
        self.opens = 0          # times the far side opened the port after it had been closed
        self.held = []
        self.old = []           # masters of replaced nodes: kept open, never read
        self.master = None
        self.halt = False
        self.plug()

    def plug(self):
        m, s = os.openpty()
        name = os.ttyname(s)
        os.close(s)             # only the watcher holds the slave side
        os.set_blocking(m, False)
        os.symlink(name, self.link + '.new')
        os.replace(self.link + '.new', self.link)
        with self.lock:
            self.inbuf, self.outbuf, self.closed = b'', b'', True
            self.master = m

    def unplug(self):
        with self.lock:
            m, self.master = self.master, None
        os.remove(self.link)
        os.close(m)

    def replace(self):
        with self.lock:
            self.old.append(self.master)
            self.master = None
        self.plug()

    def close(self):
        self.halt = True
        self.join(5)
        for m in self.old + ([self.master] if self.master is not None else []):
            os.close(m)
        self.old, self.master = [], None

    def flush(self, m):
        if self.outbuf and not self.closed:
            try:
                self.outbuf = self.outbuf[os.write(m, self.outbuf):]
            except OSError:
                pass

    def reopened(self, m):
        self.closed = False
        self.opens += 1
        if self.mode == 'stall':
            self.mode = 'normal'
            held, self.held = self.held, []
            for line in held:
                self.answer(m, line)

    def answer(self, m, line):
        text = line.decode('utf-8', 'replace')
        self.ran.append(text)
        self.outbuf += self.PROMPT + line + b'\r\n'
        self.flush(m)
        if text.startswith('echo ==ST '):
            res = b'==ST 1.00\n'
        else:
            # The phone's mksh knows echo -n; not every host sh does.
            cmd = text.replace('/data/local/tmp', self.tmpdir).replace(
                'base64 -d ', '"%s" -I -m base64 -d ' % sys.executable)
            if cmd.startswith('echo -n '):
                cmd = 'printf %s ' + cmd[len('echo -n '):]
            res = subprocess.run(['sh', '-c', cmd], cwd=self.tmpdir, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, timeout=60).stdout
        self.outbuf += res.replace(b'\n', b'\r\n')
        self.flush(m)

    def take(self, m, d):
        self.inbuf += d
        while b'\n' in self.inbuf:
            line, self.inbuf = self.inbuf.split(b'\n', 1)
            line = line.rsplit(b'\x15', 1)[-1]      # ^U drops the line typed so far
            if self.mode == 'stall':
                self.held.append(line)
            elif self.mode == 'normal':
                self.answer(m, line)

    def run(self):
        while not self.halt:
            with self.lock:
                m = self.master
            if m is None or self.mode == 'deaf':
                time.sleep(0.02)
                continue
            try:
                r, w, _ = select.select([m], [m] if self.outbuf else [], [], 0.02)
            except (OSError, ValueError):
                continue
            if r:
                try:
                    d = os.read(m, 4096)
                except BlockingIOError:
                    d = None
                except OSError:
                    d = b''             # Linux: EIO while nobody has the slave side open
                if d == b'':            # nobody has the slave side open
                    self.closed = True
                    time.sleep(0.02)
                    continue
                if d:
                    if self.closed:
                        self.reopened(m)
                    self.take(m, d)
            elif self.closed:
                self.reopened(m)        # no end of file any more: opened again
            if w:
                self.flush(m)


class WatchTest(unittest.TestCase):
    def setUp(self):
        self.dir = os.path.join(WORK, self.id().rsplit('.', 1)[-1])
        shutil.rmtree(self.dir, ignore_errors=True)
        self.dev = os.path.join(self.dir, 'dev')
        self.state = os.path.join(self.dir, 'state')
        self.tmp = os.path.join(self.dir, 'phone-tmp')
        for d in (self.dev, self.state, self.tmp):
            os.makedirs(d)
        self.out = os.path.join(self.state, 'watch.out')
        self.cmd = os.path.join(self.state, 'cmd.txt')
        self.phone = FakePhone(self.dev, self.tmp)
        self.phone.start()
        self.watcher = None

    def tearDown(self):
        if self.watcher is not None:
            self.watcher.terminate()
            self.watcher.wait(10)
            self.watcher_out.close()
        self.phone.close()

    def start_watcher(self, *extra):
        self.watcher_out = open(self.out, 'wb')
        self.watcher = subprocess.Popen(
            [sys.executable, '-I', WATCHER, '--glob', os.path.join(self.dev, 'cu.usbmodem*'),
             '-o', os.path.join(self.state, 'raw.log'), '-c', self.cmd, '-t', '300',
             '-p', '100000', '--stall', str(STALL)] + list(extra),
            stdout=self.watcher_out, stderr=subprocess.STDOUT)
        self.wait_for(r'PORT OPEN ')

    def log(self):
        with open(self.out, encoding='utf-8', errors='replace') as f:
            return f.read()

    def wait_for(self, pattern, timeout=20, count=1):
        end = time.time() + timeout
        while time.time() < end:
            if len(re.findall(pattern, self.log(), re.M)) >= count:
                return
            self.assertIsNone(self.watcher.poll(), 'the watcher ended:\n' + self.log())
            time.sleep(0.05)
        self.fail('%r (%d times) not in the watcher output within %s s:\n%s'
                  % (pattern, count, timeout, self.log()))

    def queue(self, line):
        """Put a line in the command file the way serial_send does (complete, in one step)."""
        tmp = self.cmd + '.test'
        with open(tmp, 'w') as f:
            f.write(line + '\n')
        os.link(tmp, self.cmd)
        os.remove(tmp)

    def serial_cmd(self, command, timeout, wait=True):
        env = dict(os.environ, BB2DROID_HOST_DIR=self.state)
        p = subprocess.Popen(['sh', SERIAL_CMD, '-c', command, str(timeout)], env=env,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        return self.finish(p) if wait else p

    def finish(self, p):
        stdout, stderr = p.communicate(timeout=120)
        return p.returncode, stdout, stderr

    def test_answers_and_waits_for_a_whole_command_line(self):
        self.start_watcher()
        rc, out, err = self.serial_cmd('echo ALIVE', 20)
        self.assertEqual((rc, body(out), err), (0, ['ALIVE'], ''))
        # A command file without its newline is taken as still being written.
        with open(self.cmd, 'w') as f:
            f.write('echo PART')
        time.sleep(0.4)
        self.assertTrue(os.path.exists(self.cmd))
        with open(self.cmd, 'a') as f:
            f.write('\n')
        self.wait_for(r'^\[[0-9:]{8}\] PART$')
        self.assertNotIn('STALL', self.log())

    def test_stall_is_found_and_the_reopen_recovers_without_sending_twice(self):
        self.start_watcher()
        self.wait_for(r'^\[[0-9:]{8}\] ==ST 1.00$')
        opens = self.phone.opens
        self.phone.mode = 'stall'
        rc, out, err = self.serial_cmd('echo run >> runs; echo AFTER', 30)  # in phone-tmp
        self.assertEqual((rc, body(out), err), (0, ['AFTER'], ''))
        log = self.log()
        self.assertEqual(len(re.findall(r'^\[[0-9:]{8}\] STALL: nothing read for', log, re.M)), 1, log)
        self.assertRegex(log, r'STALL: .*\n(.*\n)*\[[0-9:]{8}\] PORT OPEN ')
        self.assertEqual(self.phone.opens, opens + 1)     # the fake saw a close and an open
        with open(os.path.join(self.tmp, 'runs')) as f:
            self.assertEqual(f.read(), 'run\n')           # ran once: nothing was sent twice
        sent = [line for line in self.phone.ran if not line.startswith(('echo ==ST', ':'))]
        self.assertEqual(len(sent), len(set(sent)), sent)

    def test_port_that_takes_no_input_does_not_block_the_watcher(self):
        self.start_watcher()
        self.phone.mode = 'deaf'
        self.queue('echo ' + 'x' * 6000)
        self.wait_for(r'STALL: nothing read for')
        self.wait_for(r'PORT OPEN ', count=2)
        self.phone.mode = 'normal'
        rc, out, err = self.serial_cmd('echo BACK', 20)
        self.assertEqual((rc, body(out), err), (0, ['BACK'], ''))
        self.assertNotIn('port error', self.log())
        # The long line may have gone out in part; it must not have run joined to the next one.
        self.assertEqual([line for line in self.phone.ran if 'xxx' in line and 'rm -f' in line], [])

    def test_silent_port_reopens_are_spaced_and_serial_cmd_says_why(self):
        self.phone.mode = 'dead'
        self.start_watcher('--stall', '1', '--keepalive', '0.3')
        p = self.serial_cmd('echo NEVER', 3, wait=False)
        seen = []
        end = time.time() + 30
        while len(seen) < 3 and time.time() < end:
            n = len(re.findall(r'^\[[0-9:]{8}\] STALL: ', self.log(), re.M))
            if n > len(seen):
                seen.append(time.time())
            time.sleep(0.05)
        self.assertEqual(len(seen), 3, self.log())
        self.assertGreater(seen[1] - seen[0], 2 - 0.3)    # the wait doubles: 2 s, then 4 s
        self.assertGreater(seen[2] - seen[1], 4 - 0.3)
        rc, out, err = self.finish(p)
        self.assertEqual(rc, 1)
        self.assertRegex(err, r'no answer within 3 s; the watcher reconnected')

    def test_timeout_without_reconnect_is_reported_as_such(self):
        self.start_watcher('--stall', '0')
        rc, out, err = self.serial_cmd('sleep 4; echo LATE', 2)
        self.assertEqual(rc, 1)
        self.assertRegex(err, r'no answer within 2 s; the watcher did not reconnect, '
                              r'and the phone was answering')
        self.wait_for(r'^\[[0-9:]{8}\] LATE$')            # it shows up in the log later

    def test_replaced_device_node_is_followed(self):
        self.start_watcher()
        self.phone.replace()
        self.wait_for(r'PORT REPLACED: ')
        self.wait_for(r'PORT OPEN ', count=2)
        rc, out, err = self.serial_cmd('echo NEW', 20)
        self.assertEqual((rc, body(out), err), (0, ['NEW'], ''))
        self.assertNotIn('STALL', self.log())

    def test_queued_command_waits_for_the_port_to_come_back(self):
        self.start_watcher()
        self.phone.unplug()
        self.wait_for(r'PORT GONE')
        self.queue('echo QUEUED')
        time.sleep(1.5)
        self.assertTrue(os.path.exists(self.cmd), 'taken while there was no port')
        self.phone.plug()
        self.wait_for(r'^\[[0-9:]{8}\] QUEUED$')
        self.assertEqual(self.phone.ran.count('echo QUEUED'), 1)

    def test_second_opener_is_refused(self):
        if not exclusive_ptys():
            self.skipTest('this system ignores TIOCEXCL on a pseudo-terminal')
        self.start_watcher()
        with self.assertRaises(OSError) as e:
            os.close(os.open(self.phone.link, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK))
        self.assertEqual(e.exception.errno, errno.EBUSY)


def body(out):
    """serial-cmd.sh output without its start and end markers."""
    return [line for line in out.split() if not re.match(r'==Q[0-9]+(END)?$', line)]


def exclusive_ptys():
    import fcntl
    import termios
    m, s = os.openpty()
    try:
        fcntl.ioctl(s, termios.TIOCEXCL)
        try:
            os.close(os.open(os.ttyname(s), os.O_RDWR | os.O_NOCTTY))
            return False
        except OSError:
            return True
    finally:
        os.close(s)
        os.close(m)


if __name__ == '__main__':
    unittest.main()

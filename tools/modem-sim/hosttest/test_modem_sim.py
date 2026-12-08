#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host tests of tools/modem-sim: qmi-query (host build) against fake_modem.py, and
bb10-sim-status.sh against a made-up PPS tree under sh, ksh and dash (those found).

    python3 -I tools/modem-sim/hosttest/test_modem_sim.py WORKDIR

WORKDIR receives the host build and the scratch files. No phone, no Docker.
"""

import os
import re
import shutil
import stat
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import fake_modem  # noqa: E402

WORK = None
TOOL = None
SEVEN_DIGITS = re.compile(r'\d{7}')
ALL_ITEMS = ['version', 'opmode', 'caps', 'serving', 'signal', 'card']


def no_identifiers(test, text):
    test.assertIsNone(SEVEN_DIGITS.search(text), 'a run of seven digits in the output')
    for value in fake_modem.PLANTED:
        for part in (value, value[:7], value[-7:]):
            test.assertNotIn(part, text)


class QueryTest(unittest.TestCase):
    def setUp(self):
        self.dir = os.path.join(WORK, self.id().rsplit('.', 1)[-1])
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        self.smem = os.path.join(self.dir, 'smem.bin')
        self.ipc = os.path.join(self.dir, 'ipc.bin')

    def image(self, **kw):
        return fake_modem.Image(self.smem, self.ipc, **kw)

    def run_tool(self, *args, timeout=60):
        p = subprocess.run([TOOL, '--smem', self.smem, '--ipc', self.ipc] + list(args),
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
        out = p.stdout.decode('ascii')
        self.assertEqual(p.stderr, b'')
        for line in out.splitlines():
            self.assertTrue(line.startswith('QMIQ '), line)
        self.assertTrue(out.splitlines()[-1].startswith('QMIQ RESULT rc=%d ' % p.returncode), out)
        return p.returncode, out

    def with_modem(self, *args, channel='DATA5_CNTL', mode='normal', start_at=0, stale=False, image=None):
        image = image or self.image()
        modem = fake_modem.Modem(image, channel=channel, mode=mode, start_at=start_at)
        if stale:
            modem.stale()
        before = image.snapshot()
        modem.start()
        try:
            rc, out = self.run_tool(*args)
        finally:
            modem.stop()
        self.assertIsNone(modem.error)
        after = image.snapshot()
        allowed = image.allowed_offsets(channel)
        changed = [i for i in range(len(before)) if before[i] != after[i]]
        self.assertEqual([i for i in changed if i not in allowed], [], 'a write outside the channel')
        no_identifiers(self, out)
        return rc, out, modem

    def expected_requests(self, items=ALL_ITEMS):
        seq, clients = [], {}
        svc_of = {'version': (0, 0x21), 'opmode': (2, 0x2D), 'caps': (2, 0x20), 'serving': (3, 0x24),
                  'signal': (3, 0x20), 'card': (11, 0x2F)}
        nxt = 5
        for it in items:
            svc, msg = svc_of[it]
            if svc and svc not in clients:
                seq.append((0, 0, 0x22))
                clients[svc] = nxt
                nxt += 1
            seq.append((svc, clients.get(svc, 0), msg))
        seq += [(0, 0, 0x23)] * len(clients)
        return seq

    def test_all_items(self):
        rc, out, modem = self.with_modem('query')
        self.assertEqual(rc, 0, out)
        self.assertEqual(modem.requests, self.expected_requests())
        self.assertGreaterEqual(modem.notifies, 1)
        for line in ('QMIQ version service=nas id=3 major=1 minor=25',
                     'QMIQ version service=other id=224 major=2 minor=9',
                     'QMIQ opmode mode=online hardware_restricted=no',
                     'QMIQ caps max_tx_kbps=50000 max_rx_kbps=100000 data=cs_and_ps sim=supported radios=gsm,umts,lte',
                     'QMIQ serving registration=registered cs=attached ps=attached network=3gpp radios=lte roaming=off data_caps=11 mcc=450 mnc=5',
                     'QMIQ signal dbm=-85 radio=lte lte_rsrq_db=-10 lte_snr_tenth_db=120 lte_rsrp_dbm=-95',
                     'QMIQ card slots=1',
                     'QMIQ card slot=1 state=present upin=not_initialized upin_retries=3 upuk_retries=10 error=0 apps=1',
                     'QMIQ card slot=1 app=1 type=usim state=ready perso_state=0 perso_feature=0 universal_pin=no pin1=enabled_verified pin1_retries=3 puk1_retries=10 pin2=enabled_not_verified',
                     'QMIQ release service=dms id=5 result=ok', 'QMIQ release service=uim id=7 result=ok',
                     'QMIQ RESULT rc=0 ok'):
            self.assertIn(line + '\n', out)
        self.assertIn('QMIQ skip svc=3 client=1 type=4 msg=0x0051', out)

    def test_items_in_order_and_other_channel(self):
        rc, out, modem = self.with_modem('query', '-c', 'DATA12_CNTL', 'card', 'signal', channel='DATA12_CNTL')
        self.assertEqual(rc, 0, out)
        self.assertEqual(modem.requests, self.expected_requests(['card', 'signal']))

    def test_stale_packets_and_wrap(self):
        rc, out, modem = self.with_modem('query', 'serving', stale=True, start_at=fake_modem.FIFO - 30)
        self.assertEqual(rc, 0, out)
        self.assertIn('QMIQ stale packets=3 skipped_bytes=5013\n', out)
        self.assertIn('mcc=450 mnc=5', out)

    def test_qmi_failure(self):
        rc, out, modem = self.with_modem('query', mode='nas-fail')
        self.assertEqual(rc, 10, out)
        self.assertIn('QMIQ serving result=failure error=16\n', out)
        self.assertIn('QMIQ signal dbm=-85', out)
        self.assertIn('QMIQ release service=nas', out)

    def test_silent_modem(self):
        rc, out, modem = self.with_modem('query', '-t', '200', 'version', 'opmode', mode='silent')
        self.assertEqual(rc, 7, out)
        self.assertEqual(modem.requests, [(0, 0, 0x21), (0, 0, 0x22)])
        self.assertIn('QMIQ version outcome=no_answer', out)

    def test_channel_not_open_writes_nothing(self):
        image = self.image(closed=True)
        with open(self.ipc, 'rb') as f:
            before, ipc_before = image.snapshot(), f.read()
        rc, out = self.run_tool('query')
        self.assertEqual(rc, 5, out)
        self.assertIn('apps=opened modem=closed', out)
        self.assertEqual(image.snapshot(), before)
        with open(self.ipc, 'rb') as f:
            self.assertEqual(f.read(), ipc_before)

    def test_desync_writes_no_request(self):
        image = self.image()
        modem = fake_modem.Modem(image)
        modem.put_raw(b'\x30' * 64)
        modem.stop()
        before = image.snapshot()
        rc, out = self.run_tool('query')
        self.assertEqual(rc, 6, out)
        self.assertIn('desync_before_first_question', out)
        self.assertEqual(image.snapshot(), before)

    def test_channels_is_read_only(self):
        image = self.image()
        modem = fake_modem.Modem(image)
        modem.stale()
        modem.stop()
        before = image.snapshot()
        os.chmod(self.smem, stat.S_IRUSR)
        os.remove(self.ipc)
        rc, out = self.run_tool('channels')
        self.assertEqual(rc, 0, out)
        self.assertEqual(image.snapshot(), before)
        self.assertIn('QMIQ channel name=DATA5_CNTL cid=7 xfer=packet fifo=8192 apps=opened modem=opened '
                      'to_modem_waiting=0 from_modem_waiting=5142', out)
        self.assertIn('QMIQ channel name=DS cid=0 xfer=stream', out)
        self.assertEqual(out.count('QMIQ channel '), 14)
        no_identifiers(self, out)
        rc, out = self.run_tool('query')
        self.assertEqual(rc, 3, out)

    def test_refusal(self):
        image = self.image()
        before = image.snapshot()
        rc, out = self.run_tool('test-refuse')
        self.assertEqual(rc, 8, out)
        self.assertIn('QMIQ refused svc=2 msg=0x0025', out)
        self.assertEqual(image.snapshot(), before)

    def test_usage(self):
        image = self.image()
        before = image.snapshot()
        for args in (['query', 'imei'], ['query', '-c', 'DIAG'], ['query', '-c', 'IPCRTR'], ['query', '-t', '50'],
                     ['query', '-t', '20000'], ['query', '-c'], ['send'], [], ['channels', 'extra']):
            rc, out = self.run_tool(*args)
            self.assertEqual(rc, 2, (args, out))
        self.assertEqual(image.snapshot(), before)

    def test_source_rules(self):
        with open(os.path.join(TOP, 'qmi-query.c')) as f:
            src = f.read()
        body = re.sub(r'//[^\n]*', '', src)
        self.assertEqual(len(re.findall(r'\bsmd_write_packet\(', body)), 2)      # definition, qmi_send
        self.assertEqual(len(re.findall(r'\bqmi_send\(', body)), 3)              # definition, ask, test-refuse
        self.assertEqual(len(re.findall(r'\bwr32\(', body)), 3)                  # definition, two writers
        self.assertEqual(len(re.findall(r'IPC_MODEM_SMD', body)), 2)             # define, notify_modem
        allow = re.search(r'ALLOW\[\] = \{(.*?)\};', body, re.S).group(1)
        self.assertEqual(len(re.findall(r'\{ SVC_', allow)), 8)
        self.assertEqual(re.findall(r'#define (?:CTL|DMS|NAS|UIM)_\w+ (0x\w+)', body),
                         ['0x0021', '0x0022', '0x0023', '0x0020', '0x002D', '0x0020', '0x0024', '0x002F'])


PPS_OBJECTS = {
    'services/cellular/radioctrl/status_public': [
        '@status_public', 'power_status::radio_on_sim_on', 'network_technology::lte',
        'network_service::full', 'num_bars:n:4', 'rssi:n:-85', 'roaming:b:false',
        'serving_network:json:{"mcc":"450","mnc":"05","lte_cell_id":"CELL"}',
        'network_name::Example Operator'],
    'services/cellular/radioctrl/status_private': [
        '@status_private', 'imei::IMEI', 'esn::ESN', 'msisdn::PHONE', 'data_sid:n:12',
        'device_id::A1PHONE'],
    'services/cellular/uicc/card0/status_public': [
        '@status_public', 'uicc_state::ready', 'card_type::usim', 'pin1_state::enabled_verified',
        'pin1_retries:n:3', 'iccid::ICCID', 'imsi_hplmn::45005', 'gid1::0F'],
    'services/cellular/uicc/card0/status_private': [
        '@status_private', 'imsi::IMSI', 'details:json:{"spn":"Example","msin":"PHONE","x":[1,2]}'],
    'services/cds/cnice/status': [
        '@status', 'data_services_status::enabled', 'data_roaming_status::disabled',
        'connections:json:{"msm0":{"state":"connected","ip_address":"10.1.2.3","apn":"internet"}}'],
    'services/cellular/sms/status': ['@status', 'sms_service::ready', 'smsc::+PHONE'],
    'system/modem/controlStatus': ['@controlStatus', 'state::online', 'resets:n:0'],
    'services/cellular/radioctrl/control': ['@control', 'secret::do-not-read'],
}


class PpsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = os.path.join(WORK, 'pps')
        shutil.rmtree(cls.root, ignore_errors=True)
        subs = {'IMEI': fake_modem.IMEI_LIKE, 'ESN': fake_modem.PHONE_LIKE[:8], 'PHONE': fake_modem.PHONE_LIKE,
                'ICCID': fake_modem.ICCID_LIKE, 'IMSI': fake_modem.IMEI_LIKE, 'CELL': fake_modem.ICCID_LIKE[:9]}
        for path, lines in PPS_OBJECTS.items():
            full = os.path.join(cls.root, path)
            os.makedirs(os.path.dirname(full), exist_ok=True)
            text = '\n'.join(lines) + '\n'
            for k, v in subs.items():
                text = text.replace(k, v)
            with open(full, 'w') as f:
                f.write(text)
        unreadable = os.path.join(cls.root, 'services/cellular/engineering/status_common')
        os.makedirs(os.path.dirname(unreadable), exist_ok=True)
        with open(unreadable, 'w') as f:
            f.write('@status_common\nmode::x\n')
        os.chmod(unreadable, 0)
        cls.shells = [s for s in ('sh', 'ksh', 'dash') if shutil.which(s)]

    def tree(self):
        out = []
        for d, _, files in sorted(os.walk(self.root)):
            for f in sorted(files):
                p = os.path.join(d, f)
                st = os.stat(p)
                out.append((p, st.st_mtime_ns, st.st_mode))
        return out

    def run_script(self, shell, *args):
        env = dict(os.environ, BB2DROID_PPS_ROOT=self.root)
        with open(os.path.join(TOP, 'bb10-sim-status.sh'), 'rb') as script:
            p = subprocess.run([shell, '-s'] + list(args), stdin=script, stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, env=env, timeout=60)
        out = p.stdout.decode('utf-8', 'replace')
        self.assertEqual(p.stderr, b'', (shell, args))
        for line in out.splitlines():
            self.assertTrue(line.startswith('SIMSTAT '), line)
        no_identifiers(self, out)
        return p.returncode, out

    def test_read(self):
        before = self.tree()
        for shell in self.shells:
            rc, out = self.run_script(shell)
            self.assertEqual(rc, 0, out)
            for line in ('services/cellular/radioctrl/status_public power_status=radio_on_sim_on',
                         'services/cellular/radioctrl/status_public rssi=-85',
                         'services/cellular/radioctrl/status_public serving_network.mcc=450',
                         'services/cellular/radioctrl/status_public serving_network.lte_cell_id=#',
                         'services/cellular/radioctrl/status_public network_name=Example Operator',
                         'services/cellular/radioctrl/status_private imei=#',
                         'services/cellular/radioctrl/status_private msisdn=#',
                         'services/cellular/radioctrl/status_private data_sid=#',
                         'services/cellular/radioctrl/status_private device_id=#',
                         'services/cellular/uicc/card0/status_public uicc_state=ready',
                         'services/cellular/uicc/card0/status_public pin1_retries=3',
                         'services/cellular/uicc/card0/status_public iccid=#',
                         'services/cellular/uicc/card0/status_public gid1=#',
                         'services/cellular/uicc/card0/status_private imsi=#',
                         'services/cellular/uicc/card0/status_private details.spn=Example',
                         'services/cellular/uicc/card0/status_private details.msin=#',
                         'services/cds/cnice/status data_services_status=enabled',
                         'services/cds/cnice/status connections.state=connected',
                         'services/cds/cnice/status connections.ip_address=#',
                         'services/cds/cnice/status connections.apn=internet',
                         'services/cellular/sms/status smsc=#',
                         'system/modem/controlStatus state=online',
                         'services/cellular/uicc/card0/status_ons absent',
                         'END rc=0'):
                self.assertIn('SIMSTAT ' + line + '\n', out, shell)
            if os.geteuid() != 0:
                self.assertIn('SIMSTAT services/cellular/engineering/status_common unreadable\n', out)
            self.assertNotIn('do-not-read', out)
        self.assertEqual(self.tree(), before)

    def test_stages(self):
        for shell in self.shells:
            rc, out = self.run_script(shell, 'check')
            self.assertEqual(rc, 0)
            self.assertIn('SIMSTAT check awk self-test ok', out)
            self.assertIn('SIMSTAT check services/cellular/uicc/card0/status_public readable', out)
            rc, out = self.run_script(shell, 'list')
            self.assertEqual(rc, 0)
            self.assertIn('SIMSTAT list services/cellular/radioctrl/status_public', out)
            rc, out = self.run_script(shell, 'watch', '2', '1')
            self.assertEqual(rc, 0)
            self.assertEqual(out.count('uicc_state=ready'), 2)
            rc, out = self.run_script(shell, 'object', 'services/cellular/radioctrl/status_private')
            self.assertEqual(rc, 0)
            self.assertIn('imei=#', out)
            for bad in (['object', 'services/cellular/radioctrl/control'], ['object', 'services/../etc/passwd'],
                        ['object', 'services/networking/x'], ['watch', '0', '1'], ['watch', 'x'], ['write']):
                rc, out = self.run_script(shell, *bad)
                self.assertEqual(rc, 2, (shell, bad, out))

    def test_script_rules(self):
        with open(os.path.join(TOP, 'bb10-sim-status.sh')) as f:
            text = f.read()
        code = '\n'.join(line for line in text.splitlines() if not line.lstrip().startswith('#'))
        for word in ('head', 'printf', 'rmdir', 'rm', 'mv', 'cp', 'tee', 'mkdir', 'touch', 'pps_set'):
            self.assertIsNone(re.search(r'(^|[\s;|&(])%s(\s|$)' % word, code), word)
        shell = re.sub(r"'[^']*'", "''", code)                  # awk programs and quoted text
        shell = re.sub(r'"[^"\n]*"', '""', shell)
        shell = re.sub(r'\s#\s.*', '', shell)                     # trailing comments
        shell = shell.replace('2>/dev/null', '').replace('> /dev/null', '')
        self.assertEqual(re.findall(r'>\s*([^\s&|;]+)', shell), [])


def main():
    global WORK, TOOL
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    WORK = os.path.abspath(sys.argv.pop(1))
    os.makedirs(WORK, exist_ok=True)
    TOOL = os.path.join(WORK, 'qmi-query-host')
    cc = os.environ.get('CC', 'cc')
    subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-DQMI_QUERY_HOST', '-o', TOOL,
                    os.path.join(TOP, 'qmi-query.c')], check=True)
    unittest.main(verbosity=2)


if __name__ == '__main__':
    main()

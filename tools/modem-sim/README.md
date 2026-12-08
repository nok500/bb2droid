<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# modem-sim: SIM, network and modem status checks

Developer tools for issue #42 (modem), published as is and unsupported. Nothing in the handoff
or in Android depends on them. They answer, with a SIM in the phone: what does stock BB10 see
(SIM, registration, signal, operator, mobile data), and does the modem still answer status
questions after the handoff, on the control channel BB10 used?

| File | Purpose |
|---|---|
| `bb10-sim-status.sh` | Runs on BB10 as root. Reads the PPS status objects of BB10's radio stack and prints state words and small numbers only. Read-only |
| `qmi-query.c` | A static ARM Linux program (no C library) for the root shell of the test kernel. `channels` reads the state of the QMUX control channels in shared memory, read-only. `query` sends up to six fixed status questions to the modem and prints the answers, masked. **`query` writes to a modem channel: run it only with the maintainer's approval** |
| `build.sh` | Builds `out/qmi-query` (NDK r23c, twice, compared byte for byte) and `out/qmi-query.uue` |
| `serial-query.py` | Copies `qmi-query` to the test shell over the USB serial port, checks it, runs `channels`, and runs a `query` line only when given with `--approved` |
| `hosttest/` | Host test: a simulated modem, a made-up PPS tree, static checks |

## Identifiers

Both tools print no identifier of a phone, a SIM or a person: no IMEI, IMSI, ICCID, MSISDN,
MEID or ESN, no serial number, no cell, area or position, no address, no operator name from the
modem, no SMS. Every printed value is a word or a number of at most six digits.

- `bb10-sim-status.sh` prints `SIMSTAT <object> <attribute>=<value>`. A value is printed when
  it is a number of at most six digits (sign and three decimals allowed), `true`/`false`, or a
  word of at most 32 characters (a letter, then letters, digits, space and `_ . + / -`) with no
  run of seven digits and no run of eight hexadecimal characters; otherwise `#`. An attribute
  whose name says identifier, number, address, location or secret (the list is in the script's
  header) always prints `#`. JSON values are split into their `"key":value` pairs under the same
  rules. Raw objects are never printed.
- `qmi-query` never prints text that came from the modem. Enumerations print as words of the
  program, numbers above 999999 print as `#`, the operator name, cell and area codes, the SIM
  application identifier and the version addendum are not decoded at all, and packets that are
  not the expected answer (indications for the clients BB10 had) print only their service,
  client, message number and length.

Raw output is still to be read before it is shared.

## bb10-sim-status.sh

```sh
"$BB2DROID_SSH" 'sh -s check' < tools/modem-sim/bb10-sim-status.sh     # objects present, awk self-test
"$BB2DROID_SSH" 'sh -s' < tools/modem-sim/bb10-sim-status.sh           # read every object once
"$BB2DROID_SSH" 'sh -s watch 6 10' < tools/modem-sim/bb10-sim-status.sh  # six reads, 10 s apart
"$BB2DROID_SSH" 'sh -s list' < tools/modem-sim/bb10-sim-status.sh      # object names in the radio folders
"$BB2DROID_SSH" 'sh -s object services/cellular/sms/status' < tools/modem-sim/bb10-sim-status.sh
```

POSIX sh for BB10's ksh; it uses `echo`, `cat`, `ls`, `awk` and `sleep` only and writes nothing.
The objects and their publishers come from the radio file system's PPS configuration
(`/radio/etc/pps.conf`) and the strings of the radio daemons:

| Object under `/pps` | Publisher | Expected content (from strings, not yet seen on the phone) |
|---|---|---|
| `services/cellular/radioctrl/status_public`, `status_private`, `status_cell_public`, `status_cell_private` | `cellular-control` | power (`radio_off_sim_off`, `radio_off_sim_on`, `radio_on_sim_on`), network technology and service, serving network (MCC, MNC), signal bars and RSSI, roaming, network name, data connection, cell search |
| `services/cellular/uicc/card0/status_public`, `status_private`, `status_ons` | `cellular-services` | SIM card and application state, PIN state, operator name display |
| `services/cellular/sms/status` | `cellular-services` | SMS service state |
| `services/cds/cnice/status` | `cellular-control` | mobile data: service status, roaming, connections |
| `services/radioctrl/modem0/status_private`, `services/radioctrl/modem0/ssr/ssr_status`, `system/modem/controlStatus` | radio control, restart monitor | modem state and restarts |
| `services/ims/status_public` | `ims_rrm` | IMS state |
| `services/cellular-voice-service/status_private`, `services/cellular/audio/status` | voice service | call and call-audio state |
| `services/cellular/engineering/status_common`, `status_eutra`, `status_utra`, `status_geran` | `cellular-services` | engineering-screen values (cell identities are masked) |

Control objects are never read. `object` accepts only paths under the folders above.

## qmi-query

The test kernel registers no SMD driver, and the handoff leaves BB10's ten QMUX control
channels (`DATA5_CNTL` to `DATA9_CNTL`, `DATA12_CNTL` to `DATA16_CNTL`; BB10 calls them `rmnet0`
to `rmnet9`) open on both sides, BB10's side frozen. `qmi-query` reaches them from user space:
it maps shared memory (`0x80000000`, 2 MiB) through `/dev/mem`, which only the test kernel
(`q20_android_test_defconfig`) has, finds the channel in the SMD channel table (item 13), and
reads and writes its two half-channel headers (item 14 + n) and FIFO (item 338 + n) as Linux
3.4's `smd.c` does: SMD packets with a 20-byte header, `fHEAD`/`fTAIL` flags, and the modem's
SMD interrupt raised by writing `1 << 3` to the APCS IPC register `0x02011008`
(`devices-8960.c`). On the channel it speaks QMUX (the `0x01` interface byte, the five-byte
QMUX header) and QMI.

```
qmi-query channels
qmi-query query [-c DATAn_CNTL] [-t ms] [version] [opmode] [caps] [serving] [signal] [card]
```

| Item | QMI request | Printed |
|---|---|---|
| `version` | CTL get version info (0x0021) | each service the port offers, with its major and minor version |
| `opmode` | DMS get operating mode (0x002D) | online, low power, offline...; offline reason; hardware restriction |
| `caps` | DMS get device capabilities (0x0020) | maximum rates in kbit/s, CS/PS capability, SIM support, radio interfaces |
| `serving` | NAS get serving system (0x0024) | registration, CS and PS attach, 3GPP or 3GPP2, radio interfaces, roaming, data capabilities, MCC and MNC; the list of the other TLVs (type and length only) |
| `signal` | NAS get signal strength (0x0020) | dBm and radio interface; LTE RSRQ, SNR, RSRP |
| `card` | UIM get card status (0x002F) | slots, card state, UPIN state and retries, per application: type, state, personalisation state, PIN1/PIN2 state, PIN1/PUK1 retries |

Default: all six, channel `DATA5_CNTL`, 3000 ms per answer (`-t` 200 to 10000). Output lines
start with `QMIQ`; the last is `QMIQ RESULT rc=<n> <word>`:

| rc | Word | Meaning |
|---|---|---|
| 0 | `ok` | every answer decoded |
| 2 | `usage` | wrong arguments (nothing opened) |
| 3 | `open_failed` | `/dev/mem` missing or not mappable (not the test kernel) |
| 4 | `smem_not_recognised`, `channel_not_found`, `channel_not_as_expected`, `channel_not_packet` | shared memory or the channel table is not as expected; nothing written |
| 5 | `channel_not_open` | one half of the channel is not `opened`; nothing written |
| 6 | `desync`, `desync_before_first_question`, `indexes_out_of_range` | the modem's half holds something that is not a packet; no question sent |
| 7 | `no_answer` | the modem did not answer in time |
| 8 | `refused` | a message not on the allow-list (only reachable in the host build's test) |
| 9 | `no_room` | the FIFO toward the modem is full |
| 10 | `qmi_failure` | an answer carried a QMI error (printed as `result=failure error=<n>`) or could not be decoded |

### What `query` writes

Only these, and only after the checks of rc 3 to 6 passed:

- in the channel's FIFO item, its own packets, in the half the application processor writes;
- in the channel item, the head index and `fHEAD` of the application processor's half; after
  reading a packet, the tail index of the modem's half and `fTAIL` of the application
  processor's half (reading consumes what was read);
- the value `1 << 3` to `0x02011008` (the modem's SMD interrupt; bit 3 only).

Before the first question it reads and discards, without printing, the packets already waiting
in the modem's half (indications that were meant for BB10). Then it sends, in order, only
messages of the allow-list: CTL get version info, CTL get client ID (one per service used), the
item questions, and CTL release client ID for every client it got. No message that changes the
modem, its settings, the SIM or the network is in the list; `qmi_send()` refuses anything else.
It never touches another channel, SMSM, the SMEM heap or a lock, the modem's partitions or its
calibration. `channels` maps shared memory read-only and never maps the IPC register.

Risks, for the approval: a write to shared memory the modem shares. A malformed packet could
upset the modem's QMUX on that port; the program sends only fixed, well-formed frames, checked
against the simulated modem. If the modem were to crash, it stays down until the next BB10
start (no storage is written; BB10 restarts the modem at boot). The client IDs BB10 had stay
allocated in the modem; the program allocates and frees its own.

### Building and copying

```sh
bash tools/modem-sim/build.sh                      # out/qmi-query, out/qmi-query.sha256, out/qmi-query.uue
python3 -I tools/modem-sim/serial-query.py         # copy, check, run "channels" (read-only)
python3 -I tools/modem-sim/serial-query.py --approved 'query' --then-reboot    # only when approved
```

`serial-query.py` needs the test shell on the USB serial port (`/dev/cu.usbmodemQ20TEST1` by
default): the test kernel started without an Android ramdisk and with `q20init.halt` on its
command line, as in the device checklist of [`tools/modem-probe`](../modem-probe/README.md). It
copies `out/qmi-query.uue` into `/tmp`, decodes it with busybox `uudecode` (the test busybox has
no `base64`), compares `sha256sum`, runs `channels`, and runs the `--approved` line only if it is
a `query` of the grammar above. By hand, the same is: paste the `.uue` file into
`cat > /tmp/qmi-query.uue`, then `uudecode -o /tmp/qmi-query /tmp/qmi-query.uue && chmod 755
/tmp/qmi-query && sha256sum /tmp/qmi-query`.

## Test

```sh
sh tools/modem-sim/hosttest/run.sh              # no phone, no Docker; about ten seconds
sh tools/modem-sim/hosttest/run.sh --busybox    # also the phone's busybox and the ARM program, in Docker
```

The host build of `qmi-query.c` (`-DQMI_QUERY_HOST`, files in place of `/dev/mem`) runs against
`hosttest/fake_modem.py`, which lays out shared memory as `smd.c` expects and plays the modem's
side: answers, indications for other clients, values shaped like identifiers planted where the
program must not print them, stale packets, a FIFO that wraps, failures, silence, a closed
channel, garbage in the FIFO. The tests check the requests the modem received and their order,
that every client ID is given back, that no byte outside the channel's own fields changed, that
`channels` and every refusal changed nothing, and that no seven-digit run reaches the output.
`bb10-sim-status.sh` runs under sh, ksh and dash against a made-up PPS tree.

Limits: the simulated modem follows `smd.c` and the public QMI message layouts, not the phone.
On the phone, unknown until the first approved run: whether the modem answers a new client on a
port whose previous owner vanished, whether its QMUX frames on SMD carry the `0x01` interface
byte as on USB (expected; the program checks it and reports `skip ... frame=not_qmux` otherwise),
and which services the port offers.

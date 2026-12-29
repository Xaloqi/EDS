# dual_transport_ecu — CAN and DoIP on one ECU

One UDS server, two transports at once: ISO-TP over CAN (classic or CAN FD) and
DoIP over Ethernet. Both are producers of the diagnostic executor
(`core/uds_exec.h`, `platform/zephyr/zephyr_exec.c`), the one thread that owns
the server. Neither transport calls the server from its own thread.

The DID, DTC and routine set is `basic_ecu_doip`'s (5 DIDs, 2 DTCs, 3 routines).

## Threads

| Thread | Priority | What it does |
|---|---|---|
| `can_task` | 4 | Every 1 ms, `can_producer_step()` (`src/can_producer.c`): drains every queued CAN frame (EDS#558), ticks ISO-TP, posts a reassembled request without waiting for it, sends finished responses and frames the executor routes to it (a job's 7F xx 78 and final answer, 0x2A periodic messages as UUDT frames on 0x5E8). |
| `eds_exec` | 5 | The executor: 1 ms ticks (S3, SecurityAccess lockout, periodic), every dispatch, round-robin over the two producers, the pending job, the ECUReset. Feeds the watchdog after each pass, only while both other threads are alive. |
| `doip_thread` | 7 | `eds_doip_server_run()` with `eds_doip_set_executor()`: posts each request and waits for its answer. |

`can_task` runs above the executor, so CAN reception keeps going while a long
dispatch runs. While its own request is posted, the CAN producer does not touch
that request's buffers: a second physical request is answered `7F xx 21` by the
producer, and a functional one is dropped.

**Sessions.** A session belongs to the transport that opened it: while CAN holds
an extended session, DoIP's physical requests get `7F xx 21` (a request that is exactly `22 F1 86` is answered
`62 F1 86 <session>`), and the other way round. A DoIP disconnect ends DoIP's session only. 0x2A over DoIP answers NRC
0x22 (no periodic TX on DoIP yet).

## Build

From a west workspace (Zephyr v3.7), in the EDS directory, with absolute paths (the overlay options do not
resolve a relative one):

```sh
E=$PWD X=$PWD/examples/dual_transport_ecu

# native_sim: CAN on the host SocketCAN interface zcan0, DoIP on the TAP zeth (192.0.2.1)
west build -b native_sim $X -- -DDIAG_SKIP_CODEGEN=ON \
  -DEXTRA_CONF_FILE=$X/boards/native_sim/native_sim.conf \
  -DDTC_OVERLAY_FILE=$X/boards/native_sim/native_sim.overlay

# FRDM-MCXN947: FlexCAN0 + on-board Ethernet (10.10.10.1), MTU 1498 (EDS#648)
west build -b frdm_mcxn947/mcxn947/cpu0 $X -- -DDIAG_SKIP_CODEGEN=ON \
  "-DEXTRA_CONF_FILE=$E/boards/frdm_mcxn947/frdm_mcxn947.conf;$X/boards/frdm_mcxn947/frdm_mcxn947.conf" \
  -DDTC_OVERLAY_FILE=$E/boards/frdm_mcxn947/frdm_mcxn947.overlay

# NUCLEO-H753ZI: FDCAN1 + on-board Ethernet (10.10.10.1)
west build -b nucleo_h753zi $X -- -DDIAG_SKIP_CODEGEN=ON \
  -DEXTRA_CONF_FILE=$X/boards/nucleo_h753zi/nucleo_h753zi.conf \
  -DDTC_OVERLAY_FILE=$E/boards/nucleo_h753zi/nucleo_h753zi.overlay \
  -DEXTRA_DTC_OVERLAY_FILE=$X/boards/nucleo_h753zi/nucleo_h753zi.overlay
```

**First start after a full erase (NUCLEO-H753ZI):** it takes several seconds before
the ECU answers, while the append NVM store mounts for the first time: 6.8 and
7.1 s on two boots of one board with `auth.conf` (2026-12-05). v1.33.0 and
earlier erased the partition twice and took 13.0 to 13.5 s. CAN requests sent
meanwhile are not dropped: they are answered after the mount, too late for a
tester's P2 timeout. Of five `3E 00` sent during the mount, four got
`7F 3E 21` (busyRepeatRequest) and one `7E 00`. Later boots mount at once
([#709](https://github.com/Xaloqi/EDS/issues/709)).

**CAN FD:** add `$X/fd.conf` to `EXTRA_CONF_FILE` (`CONFIG_CAN_FD_MODE=y`). The
example then opens its ISO-TP channel as an FD channel (TX_DL 64, bit rate switch
on). On the FRDM-MCXN947 also add
`$E/examples/canfd_ecu/boards/frdm_mcxn947/frdm_mcxn947_canfd.overlay` to
`DTC_OVERLAY_FILE` for the data bit rate.

## Run on native_sim

`scripts/smoke_dual_transport_ecu.py` starts the ECU and drives it with a CAN
tester (the Linux kernel's ISO-TP on a vcan) and a DoIP tester (TCP) at once. No
sudo is needed: a user and network namespace holds the vcan and the TAP. The host
needs the `vcan` and `can-isotp` modules.

```sh
unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
  ip tuntap add zeth mode tap && ip link set zeth up && ip addr add 192.0.2.2/24 dev zeth &&
  python3 scripts/smoke_dual_transport_ecu.py build/zephyr/zephyr.exe'
```

For the FD build, give the vcan `mtu 72` and pass `--fd`.

The script checks, in order: session ownership both ways; both testers at once;
a request mix (3E 00, 22 F190, 22 F187, 10 03, 10 01) that competes for the
session, where every physical request is answered or refused `7F sid 21`, a
transport that holds a session is never refused, and the other one never gets
an extended-only answer; DoIP connecting and disconnecting while CAN holds a
session, which must leave CAN's session alone; the p99 round trip of both
testers under load against `P2server_max`; and, after an ECUReset, that the
`request_count` in the ECU's reset log equals the number of requests sent.

## Bench: the fault from a CAN frame

`-DDIAG_BENCH_CAN_FAULT=ON` (off by default, **not for production**) sets and heals DTC 0xC00100 from a
raw CAN frame, on any board: `6F0#FA01` fault on (status 0x09), `6F0#FA00` off (0x08), the statuses of
`-dtc_fault_file`. It replaces `src/dtc_fault_native_sim.c` and logs the executor's event counters the
same way (`ROE events: sent N dropped M`). `scripts/bench_roe_dtc.py` drives 0x86 on CAN and DoIP with it
(rows `n1`–`n4`, `soak`). A default build is unchanged by it.

## What has run, and where

| What | Where |
|---|---|
| Built | native\_sim (classic and FD), FRDM-MCXN947 (classic and FD), NUCLEO-H753ZI |
| `smoke_dual_transport_ecu.py`, classic and FD | native\_sim, in CI (`example-dual-transport-runtime`) |
| The CAN producer's contracts and C2 (CAN + DoIP producers, ThreadSanitizer) | host, `tests/concurrency/`, in CI (`concurrency-tsan`) |
| Hardware | FRDM-MCXN947 (700-90818 A1), 2026-11-28, EDS 2f24b77: `core_validation` 8/8 over CAN and over DoIP; the cross-transport ownership campaign 10/10; a 2 442-request mix on both buses, `request_count` equal, p99 4.25 ms, no reset; one CAN FD round trip (FD image) and DoIP 8/8 on it. **The 30 minute soak failed in 3 of 3 runs at about 15 minutes** (a DoIP request left unanswered, no reset): [EDS#669](https://github.com/Xaloqi/EDS/issues/669), a net TX buffer leak under CAN + DoIP load; with `CONFIG_NET_TC_TX_COUNT=1` ([EDS#677](https://github.com/Xaloqi/EDS/pull/677), merged) a clean build passed the 30 minute soak on 2026-11-29 (504 rounds, 1 014 146 requests), one run. MCX is NXP's industrial line, not automotive silicon. NUCLEO-H753ZI, 2026-12-04: a 30 minute soak on **classic** CAN + DoIP, EDS cf5b7d4 with a TX-pool print module (519 rounds, 1 044 257 requests, 0 FAIL, the rerun); the authentication campaign with `auth.conf` over CAN and over DoIP 4/4 jobs with the [#712](https://github.com/Xaloqi/EDS/pull/712) fix (it failed before it, [#708](https://github.com/Xaloqi/EDS/issues/708)). CAN FD not run on the NUCLEO |

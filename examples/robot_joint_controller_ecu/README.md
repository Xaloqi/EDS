# Robot Joint Controller Example — Xaloqi EDS

**UDS diagnostics for a robot joint — 17 DIDs · 6 DTCs · 4 routines · Zephyr, `native_sim`**

This example is a **robot joint controller ECU**: one servo axis exposing position,
velocity, torque, motor temperature and a status bitmask over ISO 14229 UDS on CAN, with
an over-temperature DTC and a writable calibration block. It runs on `native_sim` against a
**simulated joint** and you can query it from the host with any UDS tester.

**Why UDS for robotics?** If your robot uses CAN, you already have the hardware. UDS gives
you live joint telemetry readable by standard tools, a fault list, and calibration
write-back that needs an extended session and security access — all from one
`diagnostics_config.yaml`.

**What is verified, and what is not:** this has only run on `native_sim` (see
[Test boundary](#test-boundary)). The joint is a model in `src/joint_sim.c`; no physical
joint, motor or encoder has been validated.

---

## What this example contains

```
robot_joint_controller_ecu/
├── diagnostics_config.yaml      17 DIDs, 6 DTCs, 4 routines
├── src/main.c                   application entry point
├── src/joint_sim.c              simulated joint behind DIDs 0xA000-0xA004 and 0xF200
├── boards/native_sim/           loopback and host-reachable (SocketCAN) variants
├── CMakeLists.txt
└── generated/                   committed codegen output (nothing edited by hand)
```

**DIDs (17)**

| DID | Name | Encoding | Source |
|---|---|---|---|
| 0xF190 | RobotSerialNumber | 17 bytes ASCII | generated (fixed value) |
| 0xF18C | ControllerSerialNumber | 8 bytes ASCII | generated (fixed value) |
| 0xA000 | Axis0Position | int32 BE, 0.001 ° | **live**, `joint_sim.c` |
| 0xA001 | Axis0Velocity | int16 BE, 0.01 rpm | **live**, `joint_sim.c` |
| 0xA002 | Axis0Torque | int16 BE, 0.01 Nm | **live**, `joint_sim.c` |
| 0xA003 | Axis0MotorTemperature | uint8, raw = °C + 40 | **live**, `joint_sim.c` |
| 0xA004 | Axis0StatusBitmask | uint8 bitmask | **live**, `joint_sim.c` |
| 0xF200 | Axis0PeriodicPosition | int32 BE, 0.001 °, same value as 0xA000 | **live**, `joint_sim.c`; the periodic DID (`2A <mode> 00`, extended session) |
| 0xA020 | Axis0BrakeOutput | uint8, 0 engaged / 1 released | **I/O-controllable** (`io_control: true`), `joint_sim.c`; SID 0x2F in the extended session at security level 1; see below |
| 0xA010 | Axis0PositionOffset | int32 BE, mdeg, read/write | generated store, extended session + security level 1 to write |
| 0xA011 | Axis0SoftLimitPositive | int32 BE, mdeg, read/write | generated store, +170 000 mdeg at boot |
| 0xA012 | Axis0SoftLimitNegative | int32 BE, mdeg, read/write | generated store, −170 000 mdeg at boot |
| 0xFD00–0xFD04 | FatalErrorClass, PcLr, Thread, Count, ResetCause | 1, 8, 12, 2 and 4 bytes | the last fatal error (`source: fault_record`); see [Fault record](#fault-record-a-fatal-error-becomes-a-dtc) |

**DTCs (6):** 0xA00101 motor over-temperature, 0xA00201 drive over-current, 0xA00103
encoder signal loss, 0xA00301 positive soft limit, 0xA00302 negative soft limit, 0xD00100
controller restarted after a fatal software error.
Only 0xA00101 is driven by the simulation; 0xD00100 comes from a real fatal error. 0xA00101 stores a snapshot and an occurrence counter (EDS#756), its aging
counter (EDS#827) and a stored-data record (EDS#734):

| Record | Holds | `0x19` |
|---|---|---|
| snapshot 0x01 `joint` (latest) | 0xA003 motor temperature, then 0xA000 position, at the most recent failure | `19 04 A0 01 01 01` |
| extended data 0x01 | occurrence counter: testFailed 0→1 since the last clear | `19 06 A0 01 01 01` |
| extended data 0x02 | aging counter: operation cycles since the last failure, read live | `19 06 A0 01 01 02` |
| stored data 0x01 (first) | 0xA003 then 0xA000 at the first failure since the last clear (copied from the snapshot's read) | `19 05 01` |

**Routines (4):** `HomeAxis0` (0xFF00), `ApplyCalibration` (0xFF01),
`ClearFaultHistory` (0xFF02): generated stubs; extended session and security
level 1 are required. `StartOperationCycle` (0xFF10) is `source: app`, in `src/main.c`.

### Fault record: a fatal error becomes a DTC

`fault_record:` in the YAML (EDS-toolchain#335, `CONFIG_EDS_FAULT_RECORD`). When the firmware hits a Zephyr fatal
error, `k_sys_fatal_error_handler()` in `src/main.c` keeps the reason, PC, LR and thread in retained RAM and reboots.
The next boot sets DTC 0xD00100 with snapshot 0x20 (DIDs 0xFD00 to 0xFD04): `19 04 D0 01 00 20`. It ages after three
operation cycles without a new fault. This is diagnostic information, not a safety mechanism.

`CMakeLists.txt` adds the retained area for native_sim, nucleo_h753zi and frdm_mcxn947. For another board, pass your
own overlay (integration guide §4b.5). On native_sim the area is the file `fault_record.bin` in the working directory.
The PC is 0 there; see the guide.

To see it, build with `-DDIAG_BENCH_FAULT_INJECT=ON` (off by default, **not for production**): in the extended session,
`31 01 FD F0 <class>` raises a fatal error. The class is what DID 0xFD00 reports afterwards:

| Class | On a board (Cortex-M) | On native_sim |
|---|---|---|
| `02` stack check failure | recursion into the stack guard | the stack's sentinel word is overwritten; Zephyr's own check reports it |
| `03` / `04` | `k_oops()` / `k_panic()` | the same |
| `23` (35) illegal EPSR | call through a NULL function pointer; PC 0, the LR shows the caller | NRC 0x31: a NULL dereference there is a SIGSEGV of the host process, which Zephyr does not see |

`scripts/e2e_fault_record.py` does the three native_sim classes over raw CAN and reads the DTC back; CI runs it.
`testlab/fault_injection.yaml` is the same test as a TestLab campaign, one job per class, with the actions
`inject_fault` and `await_ecu` (xaloqi-tester 1.10.0 or later). `scripts/e2e_testlab_fault_inject.py` runs it on native_sim.
All four classes ran on a NUCLEO-H753ZI on 2026-12-31 (integration guide §4b.5). There, add
`-DDIAG_NVM_BACKEND_APPEND=ON`, as [below](#bench-the-fault-from-a-can-frame): without it nothing is stored, and each
campaign stops at `clear_dtc` with NRC 0x22. The FRDM-MCXN947 has not been tested.

### I/O control: the brake output (0xA020)

`0xA020 Axis0BrakeOutput` is the example's one I/O DID (`io_control: true`, `source: app`). Autonomously the brake is
engaged (`0x00`, the safe state). With SID 0x2F in the extended session at security level 1:

| Request | Effect |
|---|---|
| `2F A0 20 03 01` | shortTermAdjustment: hold the brake released; `22 A0 20` reads `01` |
| `2F A0 20 01` / `2F A0 20 02` | resetToDefault (held engaged) / freezeCurrentState |
| `2F A0 20 00` | returnControlToECU: the output is autonomous again |

EDS calls `did_io_control_axis0brakeoutput(0x00, ...)` itself when control must end: a return to the default session
(`10 01`, S3 timeout, a transport disconnect) or an ECUReset. A change from the extended to the programming session
also ends it, because this DID needs security level 1 and that change re-locks security. The callback returns the
output to engaged. EDS clears its record whatever the callback returns; the safe state of a real output stays the
application's job (see `docs/INTEGRATION_GUIDE.md`, SID 0x2F).

### The simulated joint

The six live DIDs (0xA000-0xA004 and the periodic 0xF200) are `source: app` in the YAML: codegen emits no body for them and
`src/joint_sim.c` defines `did_read_<name>()`. To use real hardware, replace that file.
Everything is a pure function of the time since boot (integer maths, no heap, no
recursion), so a run is reproducible.

| Signal | Model |
|---|---|
| Position | triangle wave between −90° and +90°, 20 s per cycle (18 °/s), inside the ±170° soft limits |
| Velocity | ±3.00 rpm, the slope of the position |
| Torque | ±0.40 Nm friction in the direction of travel plus 0.01 Nm per 0.5° of position |
| Motor temperature | 30 °C at boot, +1 °C per second (accelerated for the demo), saturating at 100 °C |
| Status 0xA004 | `0x09` (ENABLED, HOME_COMPLETE); `0x1D` once over temperature (adds FAULT_ACTIVE bit 2, OVERTEMP bit 4) |
| DTC 0xA00101 | set when the temperature exceeds 85 °C, i.e. at 86 °C, **56 s after boot**; status byte `0x2B` (testFailed, thisOperationCycle, confirmed, failedSinceLastClear) |

The DTC is set with `dtc_database_set_status()`, the call `sensor_ecu` uses. The
simulation does not cool down, so the DTC stays set; clearing it (0x14, or routine 0xFF02)
works until the next 100 ms re-assertion, since the temperature is still above 85 °C.

### Faults on demand (native_sim, EDS#755)

Waiting 56 s for the ramp, and never seeing a heal, is awkward in a test. On `native_sim` the
fault can be driven from the host, without a UDS service (the ECU's diagnostic surface is the same):

| Option | Effect |
|---|---|
| `-joint_fault=<auto\|on\|off>` | the mode at boot; `auto` (the default) is the ramp above |
| `-joint_fault_file=<path>` | a file holding `auto`, `on` or `off`, read every 100 ms; a missing file keeps the last mode |

`on` holds the motor at 100 °C, so 0xA00101 is set within 100 ms (status `0x2B`), its snapshot is
captured and the occurrence counter counts. `off` holds it at 30 °C: the monitor reports a passing
test, so **testFailed clears and confirmedDTC stays** (`19 02 08` answers status `0x2A`), a heal
rather than a `0x14` clear (`0x50`). `on` again counts a second occurrence.

```bash
echo on > /tmp/fault
./build/zephyr/zephyr.exe -joint_fault_file=/tmp/fault &
echo off > /tmp/fault       # heal, about 100 ms later
```

Other boards link `src/joint_fault_fixed.c`: the ramp only. Not for production firmware.

---

## Building

Two `native_sim` variants. Both pass `-DDIAG_SKIP_CODEGEN=ON` (the committed `generated/`
is used, so no licence or `pyyaml`/`jinja2` is needed).

**Host-reachable (SocketCAN) — use this to query it from the host:**

```bash
EX=<eds>/examples/robot_joint_controller_ecu
west build -b native_sim $EX \
  -- -DDIAG_SKIP_CODEGEN=ON \
     -DEXTRA_CONF_FILE=$EX/boards/native_sim/native_sim_socketcan.conf \
     -DDTC_OVERLAY_FILE=$EX/boards/native_sim/native_sim_socketcan.overlay
```

`can0` is then Zephyr's `zephyr,native-linux-can` node, bound to the host CAN interface
**`zcan0`**.

**Loopback — compile check only:** the same command with `native_sim.conf` and
`native_sim.overlay`. `can_loopback0` talks only to itself, so no tester can reach it.
CI builds this one in the Zephyr examples matrix.

## Run it and query it from the host

You need a CAN interface named `zcan0` (a virtual one is enough) and the kernel's
`vcan` and `can_raw` modules. Without root, a user + network namespace gives you one;
run the ECU and the tester **inside the same namespace**:

```bash
unshare -rn bash -c '
  ip link add zcan0 type vcan && ip link set zcan0 up
  ./build/zephyr/zephyr.exe &
  sleep 1
  stdbuf -oL isotprecv -l -s 7E0 -d 7E8 zcan0 &
  sleep 0.3
  echo "22 A0 00" | isotpsend -s 7E0 -d 7E8 zcan0    # position
  echo "22 A0 03" | isotpsend -s 7E0 -d 7E8 zcan0    # motor temperature
  sleep 1; kill %1 %2'
```

With root, create the interface once (`ip link add zcan0 type vcan`) or give an existing
one the alternate name: `ip link property add dev vcan0 altname zcan0`.

Addressing is 0x7E0 (physical request) → 0x7E8 (response); a functional request on 0x7DF
reaches the ECU too. Any
ISO-TP/UDS tool on SocketCAN works; the free `xaloqi-tester` package's SocketCAN transport
is a Pro plugin, so the examples here use `can-utils` and Python's kernel ISO-TP sockets.

Things to try, in order:

| Request | What you see |
|---|---|
| `22 A0 00` | `62 A0 00` + position, e.g. `FF FE FC 44` = −66.5 ° |
| `22 A0 03` | `62 A0 03` + `47` = 31 °C at the start, rising 1 °C/s |
| `19 02 01` | at boot `59 02 FF` (no DTC with testFailed set); after 56 s `59 02 FF A0 01 01 2B` |
| `19 04 A0 01 01 01` | after the DTC: `59 04 A0 01 01 2B 01 02 A0 03 <temp> A0 00 <position>` |
| `19 06 A0 01 01 01` | `59 06 A0 01 01 2B 01 01`: one occurrence |
| `19 05 01` | at boot `59 05 01` (nothing stored); after the DTC `59 05 01 A0 01 01 2B 02 A0 03 <temp> A0 00 <position>`, kept at later failures until `14 FF FF FF` |
| `2E A0 10 …` in the default session | negative response `7F 2E 7F` |
| `10 03`, then `2E A0 10 00 00 00 64` | `7F 2E 33`, security access denied |
| `27 01`, `27 02 <key>`, then the `2E` again | `6E A0 10`; `22 A0 10` reads back `00 00 00 64` |
| `2A 02 00` in the default session | `7F 2A 7F` |
| `10 03`, then `2A 02 00` | `6A` on 0x7E8, then `00 <position>` on **0x5E8** at once and every 100 ms (`2A 01 00` 1 s, `2A 03 00` 10 ms) |
| `2A 04 00`, or `2A 04` for all | `6A`; the frames stop. Back to the default session also stops them |

The key for `27 02` is the AES-128-CMAC of the seed under the **placeholder** key every
example ships with (`xaloqi.tester` derives it); the ECU logs
"Placeholder AES keys active". Production firmware must inject real keys.

`scripts/smoke_robot_joint_ecu.py` automates the first three rows, then runs the ECU again with
`-joint_fault_file` (set, read `19 04` / `19 06` / `19 05` against `eds_description.json`, heal, set again), and
`scripts/smoke_robot_periodic_2a.py` the periodic rows (rates, the 0x5E8 frame format, stop,
session gate, independence from ISO-TP); CI runs both (`example-robot-runtime`):

```bash
unshare -rn bash -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
  python3 scripts/smoke_robot_joint_ecu.py build/zephyr/zephyr.exe zcan0 &&
  python3 scripts/smoke_robot_periodic_2a.py build/zephyr/zephyr.exe zcan0'
```

**Periodic messages.** Each is a UUDT frame `[pDID, data]` on its own CAN ID, `0x5E8`
(`can.periodic_tx_can_id`; there is no default): `00 <position>` with DLC 5, no PCI byte and no
`6A` (ISO 14229-1 Table 221, ISO 14229-3 §8.5). They bypass ISO-TP, so they keep their rate while a
multi-frame response waits for Flow Control, and the first one follows the `6A` at the next tick.
A listener needs `0x5E8` on its CAN filter as well as `0x7E8`.

## Bench: a permanent DTC (EDS#580)

`-DDIAG_BENCH_PERMANENT_DTC=ON` (off by default, **not for production**) marks DTC 0xA00101
permanent as soon as it is confirmed, and `boards/native_sim/native_sim_bench_nvs.conf` keeps the
DTC mirror in NVS on native_sim's flash simulator (`./flash.bin` in the working directory) instead
of the RAM mock. It exists to show what EDS#534 / #537 fixed: a permanent DTC survives
`14 FF FF FF` and a reboot. The permanent flag itself is not persisted, by decision; the hook marks
the restored DTC permanent again at boot, as an application would.

```bash
EX=<eds>/examples/robot_joint_controller_ecu
west build -b native_sim $EX -- -DDIAG_SKIP_CODEGEN=ON -DDIAG_BENCH_PERMANENT_DTC=ON \
  "-DEXTRA_CONF_FILE=$EX/boards/native_sim/native_sim_socketcan.conf;$EX/boards/native_sim/native_sim_bench_nvs.conf" \
  -DDTC_OVERLAY_FILE=$EX/boards/native_sim/native_sim_socketcan.overlay
unshare -rn bash -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
  python3 scripts/smoke_permanent_dtc.py build/zephyr/zephyr.exe zcan0'
```

`scripts/smoke_permanent_dtc.py` waits for the DTC (about 56 s), then `0x19 0x15` lists it,
`14 FF FF FF` (extended session) answers `54` and leaves it, an ECUReset restarts the ECU on the same
`flash.bin`, the DTC is restored (the motor is cold again) and `14 FF FF FF` still leaves it.
`--control` sets `EDS_BENCH_NO_PERMANENT=1` and expects the opposite: not in `0x19 0x15`, and
`14 FF FF FF` clears it after the reboot. `--kill` kills the ECU two seconds after the DTC is confirmed, instead of
`11 01`, as a power cut would (EDS#632), and expects the DTC back after the restart. CI runs all three
(`example-robot-permanent-dtc`).

## Bench: the fault from a CAN frame

`-DDIAG_BENCH_CAN_FAULT=ON` (off by default, **not for production**) sets and heals the over-temperature
fault from a raw CAN frame, on any board: `6F0#FA01` on, `6F0#FA00` off, as `-joint_fault_file` does on
native_sim. In such a build the joint starts healed, not on the temperature ramp, so 0xA00101 fails only
when the bench says so, also after a power cycle. `scripts/bench_roe_dtc.py` rows `n5` (aging) and `n6`
(stored data) use it. On the NUCLEO-H753ZI add `-DDIAG_NVM_BACKEND_APPEND=ON` (NVS cannot mount its 128 KB
sectors, EDS#504) with `boards/nucleo_h753zi/nucleo_h753zi.{conf,overlay}` of the repository root.

## Regenerating

`generated/` is committed. If you change `diagnostics_config.yaml`, regenerate with the
Developer licence:

```bash
python3 tools/codegen.py --config examples/robot_joint_controller_ecu/diagnostics_config.yaml \
                         --out    examples/robot_joint_controller_ecu/generated/ \
                         --safety-wrappers --asil-level B --no-manifest
```

`src/joint_sim.c` is not touched by codegen (the six live DIDs are `source: app`).

---

## Test boundary

- **Verified:** builds on `native_sim` (loopback and SocketCAN variants); over `vcan`
  the live DIDs return the simulated values above, the over-temperature DTC appears in
  `0x19` after the ramp, and `0x2E` to 0xA010 is refused until an extended session and
  security access; 0x2A subscriptions for 0xF200 push frames at the slow, medium and fast
  rate and stop on request. With `-joint_fault_file` the DTC is set at once, its snapshot and
  occurrence counter read back as the description lays them out, and it heals without `0x14`.
  After an injected `k_panic()` or `k_oops()` and the reboot, 0xD00100 and its snapshot
  hold the injected class.
  CI compiles the loopback variant and runs the runtime smokes on the SocketCAN variant.
- **On a NUCLEO-H753ZI:** the fault record only (`testlab/fault_injection.yaml`, over CAN).
- **Not verified:** any joint hardware. No physical joint, motor, encoder or temperature sensor
  has been connected. Position, velocity, torque
  and temperature are a model, not measurements.
- Routines 0xFF00–0xFF02 and the soft-limit DTCs are generated stubs and are not exercised
  by the smoke.

---

## Availability

Free to build, run and study. The example is Apache-2.0; the EDS runtime it links is
GPL v2. Regenerating `generated/` from a changed `diagnostics_config.yaml` needs a
**Developer** licence ([xaloqi.com](https://xaloqi.com)); shipping the runtime in
proprietary firmware needs a commercial licence. See the repository README, "Open-core".

---

See also: [`examples/robot_arm_three_joints/`](../robot_arm_three_joints/) — this firmware three times, one YAML per joint from this one.  
See also: [`examples/sensor_ecu/`](../sensor_ecu/) — live sensor pattern with a monitor thread.  
See also: [`examples/basic_ecu/`](../basic_ecu/) — the smallest example.

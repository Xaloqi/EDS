# Changelog

All notable changes to the Xaloqi EDS are documented here.

Format follows [Keep a Changelog](https://keepachangelog.com/en/1.0.0/).
Versioning follows [Semantic Versioning](https://semver.org/).

---
## [Unreleased]

### Fixed

- **FreeRTOS: the executor no longer notifies a task whose wait has returned** (Fixes #890).
  `platform/freertos/freertos_exec.c` kept the waiting task's handle for each producer slot after
  `freertos_exec_wait()` or `freertos_exec_wait_event()` returned, so later completions set a notification bit
  on that task, or wrote to it after it was deleted. The handle is now cleared on every return path and read
  under the same critical section. No shipped example deletes a task, so the deletion case did not reach them.
  The task lifetime rule is now in `freertos_exec.h` and the Integration Guide. New test module
  `test_freertos_exec_waiter`.

## [1.39.0] — 2027-01-01

**What an integrator sees** (details below):

- `CONFIG_EDS_FAULT_RECORD` and the `fault_record:` block in the YAML: opt-in, off by default. **Not run on the FRDM-MCXN947**;
  run on native_sim and on a NUCLEO-H753ZI.
- `DIAG_BENCH_FAULT_INJECT`: a bench option that crashes the ECU on request. Off by default, never for production.
- native_sim: a reboot now starts the ECU again; before, the process ended. A script that waited for the exit must change.
- ODX export: a DID with `encoding.fields` that a DTC snapshot also holds is written once. Export again if you have one.

### Added

- **Fault record: a fatal error becomes a DTC at the next boot** (Fixes #870, IDEA-075). `CONFIG_EDS_FAULT_RECORD`
  (default n, Zephyr only). `eds_fault_record_handler()`, called from your `k_sys_fatal_error_handler()`, stores the
  first fatal error (reason, PC, LR, thread, uptime) in 64 bytes of retained RAM, then reboots or halts.
  `eds_fault_record_commit()` at the next boot sets one DTC with a snapshot and writes it to NVM. The handler writes no
  flash, takes no mutex, waits for nothing and does not feed the watchdog. Overlays for nucleo_h753zi, frdm_mcxn947
  and native_sim. New module test `test_fault_record`, and `tests/zephyr_fault_record` (real faults and reboots on
  native_sim) in CI. Run on a NUCLEO-H753ZI: four fault classes, over a software reset and over a watchdog reset. Not yet
  run on the FRDM-MCXN947. Integration guide §4b.5.

- **`fault_record:` in `diagnostics_config.yaml`** (EDS-toolchain#335, IDEA-075). Names the fault DTC, its snapshot
  record and the DIDs, each a read-only DID with the new `source: fault_record`; `on_fatal: reboot | halt`. codegen and
  `config_parser.py` refuse a block that names something undeclared or that core would answer wrongly. The generated
  `uds_generated_fault_record()` is what `eds_fault_record_commit()` takes. A DID with `source: fault_record` needs the
  templates of the same release. A YAML without the block generates the same output as before.
  `robot_joint_controller_ecu` and the three-joint arm use it: DTC 0xD00100, DIDs 0xFD00 to 0xFD04. New bench option
  `DIAG_BENCH_FAULT_INJECT` (off by default): routine 0xFDF0 raises a real `k_panic()` or `k_oops()`. New CI check
  `scripts/e2e_fault_record.py`: injected fault, reboot, `19 02`, `19 04`, on native_sim.

- **Fault injection campaigns for TestLab** (TestLab#188, IDEA-076).
  `examples/robot_joint_controller_ecu/testlab/fault_injection.yaml` (one job per class) and
  `examples/robot_arm_three_joints/testlab/fault_joint2.yaml` (a fault in joint 2 while joints 1 and 3 answer), run on
  native_sim by `scripts/e2e_testlab_fault_inject.py`. They need the actions `inject_fault` and `await_ecu`, which
  xaloqi-tester has from 1.10.0; CI runs both campaigns with it (Fixes #878). The bench
  routine 0xFDF0 gains two classes: a stack check failure (0x02) and, on Cortex-M only, a call through a NULL function
  pointer (0x23). `scripts/e2e_fault_record.py` checks the new native_sim class in CI now. `verify_no_test_hooks.py`
  also checks that every bench source needs its `DIAG_BENCH_*` option.

- **native_sim: a reboot starts the ECU again instead of ending the process** (Fixes #869, IDEA-086).
  `CONFIG_EDS_NATIVE_SIM_REBOOT_REEXEC` (default y on native_sim, not offered on boards) replaces Zephyr's
  `sys_arch_reboot()` stub, which called `posix_exit(1)`. The native simulator runner closes every descriptor from 3
  up and `execv()`s `/proc/self/exe` with the same command line. The PID, stdout/stderr, the working directory and
  `./flash.bin` are kept. RAM, threads and sockets start again. After an ECUReset (11 01) a tester now sees the ECU
  answer again, in the default session, with NVS intact. A fatal error still ends the process. The module gains a
  CMake entry (`zephyr/CMakeLists.txt`, `cmake/eds_native_sim_reboot.cmake`) that adds sources only when the switch
  is on. With `=n` the native_sim images are byte-identical to before (`basic_ecu` realcan, `bms_ecu` NVS,
  `robot_joint_controller_ecu` bench NVS, compared without the build-id). The board images are unchanged
  (`dual_transport_ecu` on nucleo_h753zi, `basic_ecu` on frdm_mcxn947). New CI checks: `scripts/e2e_native_sim_reboot.py`,
  on and off. `smoke_permanent_dtc.py` and `smoke_dual_transport_ecu.py` now wait for the same process to answer after
  11 01, instead of starting it again or expecting it to exit. The DoIP executor selftests set the switch to n,
  because the watchdog selftest ends at its first reset. Integration guide §4b.4.

### Fixed

- **`sensor_ecu`: the campaigns in its `diagnostics_config.yaml` run again** (Fixes #883). TestLab refused a key in three
  `read_dtc` steps, and two `assert` steps read a variable that is only set when the routine returns data. New CI check
  `scripts/check_example_campaigns.py`: TestLab accepts every campaign in `examples/`, and those inside a
  `diagnostics_config.yaml` pass on the simulator.
- **Python test floors are the current counts** (Fixes #885): developer 2,298 and professional 3,418 of 3,440, both measured
  again. Most floors were too low, so a suite could lose cases unnoticed. Both SafeBoot professional floors were too high (130, now
  128: the tests for DID 0xF186 left them), so a Professional checkout reported them BLOCKED.
- **Robustness phase F compiles the robot example's generated C again** (Fixes #876). The gcc syntax check passed only
  some `CONFIG_EDS_*` prefixes from `prj.conf`, so the fault record's `#error` stopped it. It now passes all of them,
  and runs without the commercial templates, so this repo's CI runs it too (303 passed there, was 292).

- **ODX export: a DID with `encoding.fields` that a DTC snapshot also holds is one STRUCTURE** (Fixes #875). It was
  written once per use, with the same ID and SHORT-NAME, which breaks checker rule B.56. Also in 1.38.0; no example
  had such a DID.

### Documentation

- **Professional package: Safety Manual EDS-SM-001 Rev 1.10, with no erratum** (`INSTALL.md`). New §5.5: fatal errors and
  the fault record, with the rules for the integrator's handler and what the record does not cover.

- **Integration guide §4b: fatal faults and resets** (Fixes #868). What a fatal error does today on the NUCLEO-H753ZI,
  the FRDM-MCXN947, native_sim and the FreeRTOS examples, quoted from Zephyr at the pin (f59f0907). What survives a
  reset and what survives a power loss. How to supply `k_sys_fatal_error_handler()`, and what it must not do. It
  also notes Zephyr 4.5's `CONFIG_RESET_ON_FATAL_ERROR`, and why a fault during boot (#860) cannot be reported. EDS
  installs no handler by itself; the fault record above gives you one to call.

## [1.38.0] — 2026-12-29

### Changed

- **The diagnostic executor no longer copies a pending job's frames, and can be built without its periodic
  message buffer** (Fixes #662). A job's 0x78 keepalive and final response are now routed to the producer from the
  server's own frame (`tx_buf`, unchanged until the producer reports it sent) instead of a copy of up to 4,095
  bytes. The executor's message buffer (about 4 KB) then holds only a periodic (0x2A) message, and a build where no
  producer sends one leaves it out: `CONFIG_EDS_EXEC_NO_PERIODIC_TX=y` on Zephyr, `-DEDS_EXEC_PERIODIC_TX=0`
  elsewhere. `uds_exec_init()` then refuses a producer with `periodic_tx`, and 0x2A answers NRC 0x22 on every
  producer. Both DoIP examples set it (DoIP has no periodic TX, decision ⬥E): `basic_ecu_doip` on the NUCLEO-H753ZI
  uses 4,096 bytes less RAM (93,068 to 88,972) and 472 bytes less flash; `basic_ecu_doip_freertos` (static,
  `qemu_cortex_m4`) 4,088 bytes less RAM. `dual_transport_ecu` keeps the buffer: its CAN producer sends periodic
  messages. New test module `test_uds_exec_no_periodic` (the executor suite built without the buffer); one
  executor test now zeroes its stack executor, which it read uninitialised.
- **`CONFIG_NET_TC_TX_COUNT` defaults to 1 on every TCP build with the `nxp_enet_qos` Ethernet driver**
  (FRDM-MCXN947, Refs #678). On Zephyr v3.7 that driver and the Ethernet L2 both release a TX header buffer, and the
  TX data buffer pool drains under DoIP load until the ECU stops answering (#669, #703). Zephyr fixed it in
  `21b71224ac2` (v4.1) and `5945a3fcd1e` (v4.3); neither is on `v3.7-branch` at the pin `west.yml` uses (f59f0907),
  and the backport request zephyrproject-rtos/zephyr#127534 has no answer yet. Until now only EDS's two examples set
  the workaround in their FRDM-MCXN947 board files, and an application of your own had to know to set it. Now EDS's
  Kconfig sets it as a default (`configdefault`): a project can still set 0, which it should do only on a Zephyr
  that has both commits. Other Ethernet drivers keep Zephyr's default (0); the NUCLEO-H753ZI's showed no loss in two
  30 minute soaks on 2026-12-04.

- **`docs/threading_guide.md` "What is verified" now gives the `dual_transport_ecu` bench runs** (Fixes #841):
  the FRDM-MCXN947 runs of 2026-11-28/29 and the NUCLEO-H753ZI 30 minute soak of 2026-12-04 (1,044,257 requests,
  0 FAIL). It still says that one passing soak is weak evidence, and that the TSan tests are the evidence for the
  race.

### Added

- **Bench option `DIAG_BENCH_CAN_FAULT`: a DTC fault from the tester side, on any board** (bench only, off by
  default). In `dual_transport_ecu` (DTC 0xC00100) and `robot_joint_controller_ecu` (the over-temperature fault), a
  raw CAN frame `6F0#FA01` sets the fault and `6F0#FA00` heals it, as `-dtc_fault_file` / `-joint_fault_file` do on
  native_sim (`examples/common/bench/bench_can_fault.h`). A board can then be driven through 0x86 events, DTC aging and
  stored data. `scripts/bench_roe_dtc.py` runs those checks against a running ECU, a board or native_sim. A default
  build is byte-identical with and without the change (both examples, NUCLEO-H753ZI and FRDM-MCXN947, compared).
  `scripts/verify_no_test_hooks.py` now also fails if a `DIAG_BENCH_*` option is not OFF by default or a release build
  file sets one.

- **SID 0x86 ResponseOnEvent, onDTCStatusChange, part 1: core** (Refs #828). Opt-in: `CONFIG_EDS_ROE=y` on Zephyr,
  `-DEDS_ROE_ENABLED=1` elsewhere; off by default, and then nothing of it is compiled in. A tester sets up a logic
  (`86 01 02 <mask> <STRT>`, STRT `19 0D`, `19 0E`, another 0x19 sub-function or `22 <DIDs>`, at most 6 bytes) and
  starts it (`86 05 02`); stop (00), clear (06) and report (04) as in ISO 14229-1:2026 §9.9. Each application
  status write (`dtc_database_set_status()`, `dtc_database_update_status()`, the operation-cycle monitor path) that
  changes a masked bit queues one change per client; 0x14, the restore at boot, aging and a cycle start do not. A
  scheduler sends at most one event per client every 10 ms, from a FIFO of 8 (overflow: `C6 01 FF 02 <mask> <STRT>`).
  `19 0D` / `19 0E` name the DTC that changed; any other STRT runs its own handler, and a response longer than 7
  bytes becomes `7F <sid> 14`. An event restarts no S3 timer and is not a request. A DiagnosticSessionControl into a
  non-default session stops every started logic; the return to default restarts those started there. One logic per
  client (source), `EDS_ROE_MAX_CLIENTS` 2, `EDS_ROE_CLIENT_MASK` all; a source outside the mask gets NRC 0x11. No
  storeEvent (NRC 0x31). Events go out through the diagnostic executor (new step 4b, before periodic messages): only
  when no request is in progress, dropped if no producer takes them within 50 ms (`EDS_EXEC_EVENT_TTL_MS`) or if
  sending fails (no retry), counted in `stats.event_sent` / `event_dropped`. The `dual_transport_ecu` CAN producer
  sends them; the single-loop examples, DoIP and the YAML block (`uds_settings.roe`) come in part 2. With
  `EDS_EXEC_NO_PERIODIC_TX` and ROE on, the executor keeps its 4 KB push buffer for events. Size, `basic_ecu`: with
  the service off the images are identical to before (NUCLEO-H753ZI `zephyr.bin` compared; native_sim loaded image
  compared, `robot_joint_controller_ecu` too); with it on, NUCLEO-H753ZI +1,528 bytes flash and +64 bytes RAM
  (115,564 to 117,092 and 65,668 to 65,732), native_sim +1,776 bytes text and +128 bytes bss. New test modules
  `test_uds_roe`, `test_service_0x86`, `test_uds_exec_roe` and `test_uds_exec_roe_no_periodic`, and the TSan test
  `tsan_can_producer_roe`.
- **SID 0x86 ResponseOnEvent, part 2: YAML, DoIP and the single loop** (Fixes #828).
  - **YAML.** A `uds_settings.roe` block turns the service on: `clients`, `scheduler_rate_ms`, `max_strt_response`,
    `fifo_depth`, `event_ttl_ms`, all optional. Codegen prints `CONFIG_EDS_ROE=y` and a `CONFIG_EDS_ROE_*` (or
    `CONFIG_EDS_EXEC_EVENT_TTL_MS`) line for each value that is not the default. The generated `uds_init.c` stops
    the build with `#error` when the build disagrees. Codegen refuses a client source of 2 or more
    (`EDS_ROE_MAX_CLIENTS`). `config_parser.py` applies the same rules. `--description` lists 0x86 with
    `kconfig: CONFIG_EDS_ROE` when the block is set (description 1.4.0, additive).
  - **DoIP.** `doip_server.c` takes an event from the executor when no job is pending. It copies the event and
    sends it as a 0x8001 to the tester's logical address, only with routing active; otherwise it drops and counts
    it (`events_sent` / `events_dropped`). While the source owns a started logic, the idle wait runs in 10 ms slices
    (`DOIP_EVENT_POLL_MS`) and the inactivity timers count elapsed ms. The general (300 s), initial and
    per-connection bounds therefore hold; the new module `test_doip_roe` checks them. `dual_transport_ecu` turns
    0x86 on.
  - **Single loop.** `uds_roe_pop_due_copy()` builds the event in the server's `tx_buf`, which is free while no
    request is pending, and copies it into an 11-byte caller buffer (`UDS_ROE_EVENT_MAX_LEN`). On the
    NUCLEO-H753ZI that uses 4,096 bytes less RAM than a 4 KB frame of the loop's own, for 112 bytes more flash.
    `robot_joint_controller_ecu` (and the three-joint arm built from it) turns 0x86 on and sends events after the
    periodic drain, with ISO-TP idle.
  - **Checks and docs.** `scripts/e2e_roe.py` runs CAN rows on the robot example and CAN + DoIP rows on
    `dual_transport_ecu`, in their CI runtime jobs, with raw sockets. INTEGRATION_GUIDE gains a "ResponseOnEvent"
    section: masks, the `86 04` heartbeat, sessions, fire-and-forget, and SID 0x29.
  - **Bus load.** `scripts/measure_roe_busload.py`: 60 s on vcan with one fault set and cleared, every frame
    counted. Bridge-style polling (`19 02 AF` + `22 F1 86` at 1 Hz) sends 240 frames (0.069 % of 500 kbit/s) and
    sees the change after about 1 s. ROE with an `86 04` heartbeat every 10 s sends 26 frames (0.0075 %) and sees
    it after 104 ms.
    On a board (NUCLEO-H753ZI, maximum observed, one sitting, `dual_transport_ecu` with the bench CAN trigger):
    polling 240 frames (0.0712 %), ROE 26 frames (0.0075 %), the change seen 54 ms after the trigger frame.
  - **Size, NUCLEO-H753ZI, before and after this change.** `robot_joint_controller_ecu` flash 128,720 to 131,928
    bytes (+3,208) and RAM 58,500 to 58,628 (+128). `dual_transport_ecu` flash 217,016 to 220,768 (+3,752) and RAM
    113,164 to 113,292 (+128).
  - **Harness.** The Professional harness builds 0x86 in when the generated `dtc_config.h` says so
    (`build_harness.sh`).
- **A release evidence manifest, `evidence.json`, and its schema** (Refs #835, part 1 of 2).
  `scripts/gen_evidence_manifest.py` lists a release's evidence files with the SHA-256 and size of each and the EDS
  commit: the release-gate summary, the MISRA report, the coverage report, the mutation floor
  (`tests/mutation/floor.tsv`), the conformance-vector results, `sbom.json`, the SPDX tarballs and
  `docs/PERFORMANCE.md`. Every kind is required, and the three tracked files must match the commit byte for byte, or
  nothing is written. `--verify evidence.json` hashes each file again and fails on a changed, truncated or missing
  file. The format is `schema/evidence.schema.json` (JSON Schema 2020-12, Apache-2.0). The release build writes the
  manifest and attaches `evidence.json` and every file it lists to this repository's GitHub Release (part 2, in
  EDS-toolchain, closed #835).
  README ("Release evidence") and INSTALL.md ("Optional: verify the release evidence") say how to download and
  check it; the first Release to carry it is v1.38.0. With a `jsonschema` older than 4.0 (Ubuntu 22.04's
  `python3-jsonschema` is 3.2.0), the script notes that it cannot check the Draft 2020-12 schema and still checks the
  hashes, instead of failing with a traceback (Fixes #853).
- **DTC operation cycles and aging, part 1: core and YAML** (Refs #827). Opt-in: `dtc_settings.operation_cycle: true`
  in the YAML, `CONFIG_EDS_DTC_OPERATION_CYCLE=y` in the build (codegen prints it). With it on, core derives status
  bits 1, 4, 5 and 6 from each report (bit 1 stays set until the next cycle start, Table D.3), and the application
  starts cycles with `dtc_database_operation_cycle_start()`: pendingDTC clears after a tested cycle without a
  failure, and a DTC with an `aging_threshold` (1..254, per DTC or a default) loses confirmedDTC after that many
  tested cycles without a failure; it keeps testFailedSinceLastClear and its first/most recent, snapshot and extended
  data records. Refused before `dtc_mirror_load()` and while ControlDTCSetting is off. New
  `dtc_database_update_status(code, set, clear)`, an atomic read-modify-write that replaces the get + set pattern.
  The counters persist under the new key `NVM_KEY_DTC_AGING` (0x000B, at most 125 DTCs), and 0x14 zeroes them. A rise
  of bit 1 is a mirror write trigger; losing it to a power cut in the flush window can age a DTC one cycle early
  (`config/dtc_mirror.h`, WHAT IS GUARANTEED). `--description` 1.3.0 adds `aging_threshold` per DTC. Aging is the
  manufacturer's choice; EDS offers one, and the bits follow ISO 14229-1:2026 Annex D. Size, `basic_ecu`: with the
  switch off the images are identical to before (NUCLEO-H753ZI and FRDM-MCXN947, `zephyr.bin` compared); with it on,
  +780 bytes flash and +256 bytes RAM on the NUCLEO-H753ZI (115,512 to 116,292 / 65,668 to 65,924), +648 bytes flash
  and +256 bytes RAM on the FRDM-MCXN947. Part 2 (below) adds the robot example, routine 0xFF10, the
  `aging_counter` extended-data record, the toolchain templates and simulator. New test module
  `test_dtc_operation_cycle` (80 modules).
- **DTC operation cycles and aging, part 2: the `aging_counter` record and the robot example** (Refs #827). An
  extended-data record with `content: aging_counter` (`DTC_EXTDATA_AGING_COUNTER`) reports a DTC's aging counter over
  0x19 0x06 and 0x16, read live from `dtc_database_get_aging()`: 1 byte, no pool bytes, never captured, not kept by
  the store (the counter persists with the mirror), always stored (0 before the first failure); codegen and
  `dtc_data_store_set_layout()` refuse it without the switch or with a `length`. `--description` 1.3.0 names it.
  `examples/robot_joint_controller_ecu` (and the three joints of `robot_arm_three_joints`, same YAML) ages 0xA00101
  after 3 cycles: `src/main.c` starts a cycle at boot and routine 0xFF10 StartOperationCycle (extended session,
  `source: app`) starts the next, NRC 0x22 while ControlDTCSetting is off; the monitor (`src/joint_sim.c`) now
  reports every 100 ms with `dtc_database_update_status()`, so 0xA00101 reads 0x00 rather than 0x50 once it has
  run. New `scripts/e2e_dtc_aging.py` (CI, next to `e2e_dtc_records.py`): native_sim with NVS, four routine calls
  (counter 0 to 3), the 0x19 reads, and two power cuts. It shows that after a power cut the interrupted cycle counts
  as tested only if a mirror write landed after the monitor's first report in it (a pass clears bit 6, which is not
  a write trigger): otherwise it is settled as untested and the DTC ages one cycle later
  (`docs/INTEGRATION_GUIDE.md`). The harness (Professional) now builds with the switch when `dtc_config.h` asks for it
  and sets the thresholds; its generated tests include `test_dtc_aging.py`. Size, robot example, against main:
  +1,816 bytes flash and +256 bytes RAM on the NUCLEO-H753ZI (124,740 to 126,556 / 58,244 to 58,500), +1,448 bytes
  flash and +256 bytes RAM on the FRDM-MCXN947 (118,000 to 119,448 / 62,976 to 63,232).

- **DTC stored data, part 1: SID 0x19 sub-function 0x05 reportDTCStoredDataByRecordNumber** (Refs #734). Opt-in,
  a third pool next to snapshots and extended data: `dtc_stored_data` (record numbers 0x01..0xFE, each a list of DIDs)
  and a per-DTC `stored_data: [...]` in the YAML, `dtc_data_persist.stored_data`, and
  `CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES` in the build (default 0; codegen prints the size the layout needs). A
  record is captured where snapshots are, at the testFailed 0 to 1 edge (one read per DID even when a snapshot of the
  same DTC names it), cleared with the DTC by 0x14, and persisted under the new key `NVM_KEY_DTC_STORED_DATA`
  (0x000C), which every backend's erase list now includes. 0x05 takes one record number: 0xFF reports all records of
  all DTCs in layout order, a number in the layout with nothing stored answers `59 05 <recNo>`, any other number NRC
  0x31; a build without stored-data records answers 0x12 as before. `dtc_data_store_set_layout()` and codegen refuse
  record 0x00 (legislated) and 0xFF, a record twice on a DTC, more than 16 records on a DTC (snapshots, extended data
  and stored data together), a persisted pool over 499 bytes, and a layout whose 0xFF response would exceed 4,095
  bytes (ISO 14229-1:2026 has no NRC for a too-long 0x05 response). The 0x19 table now serves 19 sub-functions.
  `--description` 1.3.0 adds `stored_data` per DTC; `--odx` leaves it out. The generated C is unchanged: part 2 adds
  the toolchain templates and an example, and codegen refuses a template that does not emit a declared layout. Size,
  `basic_ecu` (no layout): with the pool at 0 the images are identical to before (NUCLEO-H753ZI and FRDM-MCXN947,
  `zephyr.bin` compared); with a 64-byte snapshot pool already on, a 64-byte stored-data pool adds 652 bytes flash
  and 64 bytes RAM on the NUCLEO-H753ZI (117,904 to 118,556 / 65,796 to 65,860) and 500 bytes flash and 72 bytes RAM
  on the FRDM-MCXN947 (114,640 to 115,140 / 67,160 to 67,232). Each further pool byte costs 1 byte of RAM, 2 where
  the pool is the largest of the three (the save buffer grows with it): going from 64 to 128 bytes adds 128 bytes
  RAM and no flash on both boards. New test module `test_dtc_stored_data_off` (81 modules).

- **DTC stored data, part 2: the robot example and the end-to-end check** (Refs #734). `robot_joint_controller_ecu`
  gives 0xA00101 stored-data record 0x01 (`update: first`, 0xA003 motor temperature and 0xA000 position; its snapshot
  0x01 stays `latest`, and the record copies the snapshot's reads), `prj.conf` sets
  `CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES=6`; the three `robot_arm_three_joints` joints share the YAML and are
  regenerated. `19 05 01` answers `59 05 01` until the first failure, then the record; later failures leave it until
  0x14. New `scripts/e2e_dtc_stored_data.py` (CI, next to `e2e_dtc_aging.py`, native_sim with NVS): the answers before
  any failure (echo, 0x31 for 0x02 and 0x00, 0x13, the suppress bit), the capture equal to the snapshot's bytes, first
  against latest at a second failure, a power cut, 0x14 and a new capture after it. `smoke_robot_joint_ecu.py`
  checks 19 05 against `eds_description.json`. `build_harness.sh` sizes the stored-data pool from
  `GEN_DTC_STORED_DATA_POOL_BYTES` in `dtc_config.h` (the harness, Professional, answers 0x05 as the firmware does).
  The generated `uds_init.c` / `dtc_config.h` come from the EDS-toolchain templates of the same change. Size, robot
  example, against main: +2,100 bytes flash and +64 bytes RAM on the NUCLEO-H753ZI (126,564 to 128,664 / 58,500 to
  58,564), +1,568 bytes flash and +16 bytes RAM on the FRDM-MCXN947 (119,456 to 121,024 / 63,232 to 63,248).

- **Two more WCET probes on the DoIP path, and a code-placement option for measurement builds** (Refs #830).
  `doip_pre` (frame received up to posted to the executor, which includes the DoIP ACK) and `doip_post` (response
  handed to the TCP stack up to `doip_handle_frame()`'s return) split `doip_forward` around `exec_path`;
  `scripts/wcet_bench.py` expects them and prints the three parts' averages under its table.
  `-DDIAG_WCET_TEXT_PAD=<bytes>` (`cmake/eds_wcet.cmake`, measurement builds only) links that many bytes of unused
  code after the application's sources, so the code after them moves up by that much. Shipped builds are unchanged.
- **`docs/PERFORMANCE.md`: #830 is a code-layout effect** (Refs #830). The slower v1.37.0 own-table DoIP
  measurement image loses about 0.47 ms per request when the code linked after `doip_server.c` (EDS's Zephyr
  platform glue and Zephyr) sits at one 32-byte line offset. The same sources linked 136 bytes higher are fast. The
  shipped `basic_ecu_doip` images of v1.37.0 and `af780a6`, measured from the host, answer like the fast image. The
  published maxima stay the slower image's. New measurement-only option `-DDIAG_WCET_HEAD_PAD=<bytes>`
  (`cmake/eds_wcet.cmake`, called by `basic_ecu_doip`) links unused code before the application's first source, so
  all code moves. Shipped builds are unchanged (byte-identical hex).
- **`docs/PERFORMANCE.md`: a third DoIP sitting and what #830 is not** (Refs #830). The v1.37.0 DoIP images ran
  again on 2026-12-26, 17:14: 6 runs per DoIP row now. Three maxima rose: `doip_forward` 887,896 cycles with the
  own table (was 876,178) and 880,162 at the ceiling (was 878,948), `exec_path` 646,146 at the ceiling (was
  645,684); the margin to P2 stays ~13x. The own-table image is still slower than the ceiling's, and it is
  reproducible from source (byte-identical rebuild). It is not the data layout; the cause is code layout (entry
  above). §3 keeps the slower image's maxima.

### Fixed

- **A boot loop after a power cycle once DTC aging or stored data were in NVM** (Fixes #860). `dtc_mirror_load()` kept
  its 509 B record buffer on the stack, live under `records_load()`, `dtc_data_store_load()` and `aging_load()`. On the
  NUCLEO-H753ZI `robot_joint_controller_ecu` (aging and the data-store pools on, append backend) the first boot with
  a stored DTC needed 1,032 B of its 1,024 B main stack: an MPU stack-guard fault, then a watchdog reset, on every
  boot until the board was reflashed. The NVM itself was intact. The record is now read into the mirror's static
  buffer (boot only, before the first flush), and the same boot uses 560 B (NUCLEO-H753ZI, maximum observed, one
  sitting). RAM is unchanged. Builds without aging or pools (`dual_transport_ecu`) rebooted with a stored DTC
  before and after. Test: `test_dtc_operation_cycle`
  `test_mirror_load_with_every_record_fits_a_small_stack` (painted pthread stack, 811 B before, 299 B after,
  budget 512 B, host -O0). INTEGRATION_GUIDE §2.2 gives the main-thread figure.
- **A DoIP tester that never paused 10 ms got no ResponseOnEvent events** (Fixes #857). The DoIP server sent an
  event only after a `DOIP_EVENT_POLL_MS` (10 ms) wait slice with nothing received. A tester that sends its next
  request less than 10 ms after each answer never leaves a slice quiet, so the event waited until the executor
  dropped it at `event_ttl_ms` (50 ms). On native_sim with a tester polling `3E 00` back to back, 0 of 12 events
  arrived (12 dropped) at gaps of 0 and 5 ms. The server now also sends a waiting event before each wait for the
  next frame: the last frame is handled and no byte of the next one is read yet, so no request is being received
  (rule b holds). The event goes out between two exchanges: 24 of 24 at gaps 0 and 5 ms, 12 of 12 at 20 ms.
  CAN was not affected. Test: `test_doip_roe` `test_event_reaches_a_tester_that_never_idles`.

## [1.37.0] — 2026-12-26

### Security

- **Zephyr advisories triaged against EDS; the five that reach the examples with networking are fixed by the pin**
  (Refs #815). All 122 High and Critical Zephyr advisories published since v3.7.0 (2024-07-26) were checked against ten
  CI reference builds (their `.config`, compiled files and linked symbols). The CAN-only examples are reached by none.
  `basic_ecu_doip` and `dual_transport_ecu`, on every board, were reached by five, none of them fixed in a v3.7
  release. Each is fixed by its backport on `v3.7-branch`, and all five backports are in the commit `west.yml` now pins
  (below):
  - IPv6 hosts relay foreign packets, a broadcast storm (GHSA-w728-7p25-36rw, Fixes #817): backport zephyr#123086.
  - IPv6 route lookup reads past the neighbour table (GHSA-vv76-4m89-95q5, Fixes #818): backport zephyr#116427.
  - IPv6 Neighbor Discovery hop-limit and source checks bypassed (GHSA-cpjw-rvwx-ph9f, Fixes #819): zephyr#108195, in
    v3.7.3-rc1 (not released).
  - TCP header linearisation use-after-free (GHSA-5g8m-jj22-82f5, Fixes #820): backport zephyr#120849.
  - TCP out-of-order queue NULL dereference, a halt with `CONFIG_ASSERT=y`, which the examples set
    (GHSA-9765-qg6p-7r6w, Fixes #821): backport zephyr#121908.
- **CI checks every Zephyr SDK download against a sha256 pinned in the repository** (Fixes #823).
  `.github/actions/setup-zephyr-sdk/fetch-sdk.sh` downloads the minimal bundle and the toolchain a job needs, checks
  each against `sdk-<version>.sha256` next to it, and only then extracts them; `setup.sh` finds the toolchain present
  and downloads nothing unchecked. The cross-compile jobs, `release.yml` and the DoIP integration job use it, and a
  version with no pinned sums fails. The sums are those of the 0.16.8 release, matching a copy downloaded earlier. A
  checksum stops a changed or truncated download; it does not show what the release was built from. Zephyr advisory
  GHSA-hqx8-4cqp-7hxg (sdk-ng's CI exposed its source-cache keys to fork pull requests from 2022-03-31 to 2026-04-03)
  stays open for 0.16.8, and for every SDK release so far: none has been published since the fix. CI stays on
  0.16.8 until one is. `docs/GETTING_STARTED.md` shows the same check. Test: `tests/test_sdk_download_checked.py`.
- **`basic_ecu_doip` and `dual_transport_ecu` build without IPv6** (`CONFIG_NET_IPV6=n`, #817, #818, #819). EDS's DoIP
  code opens no IPv6 socket, and IPv6 was on only as a Zephyr default. NUCLEO-H753ZI `basic_ecu_doip` on v3.7.2: 30,992 bytes less
  flash, 2,992 bytes less RAM. The three IPv6 advisories are fixed at the pin as well; the setting stays, because code
  that is not built cannot be reached by the next one. A project that needs IPv6 turns it back on in its own
  configuration.

### Fixed

- **`SECURITY.md` claimed a wrong-length key runs "the same constant-time comparison as a real key check"; it did not** (Fixes #811). The branch compared a 4-byte zero buffer with itself and discarded the result: no side effects, removable by the compiler, and nothing like the key derivation and compare of a real check. What happens is: the same NRC 0x35, counted as a failed attempt, the seed consumed; the timing is not equalised, and the key length (4) is public, so nothing secret depends on it. `SECURITY.md` and the code comment say so; the dummy compare and `sec_constant_time_compare()` (its only caller) are removed, with their nine equivalent-mutant rows in `tests/mutation/equivalent.tsv`. Test: `test_wrong_length_key_is_invalid_key_counted_seed_consumed`. The comparison of a right-length key (`algo_ct_compare()`) is unchanged.
- **SID 0x35 RequestUpload checked the writable memory map, not the readable one** (Fixes #805). `platform/uds_flash_ops.h` says `readable` governs 0x23/0x35 and `writable` governs 0x34/0x3D; 0x35 used the writable check. A region that is readable and not writable was refused with NRC 0x31, and one that is writable and not readable was accepted. The wire behaviour changes only for a port that sets the two flags differently; every port in the tree sets both. Tests: `test_readable_not_writable_accepted`, `test_writable_not_readable_refused`.
- **The Zephyr CAN adapter reported an empty RX queue as `ERR_CAN_RX_FAILED`** (Fixes #804, reported by [NUVUS-GmbH](https://github.com/NUVUS-GmbH)). `k_msgq_get(K_NO_WAIT)` on an empty queue returns `-ENOMSG`, not `-EAGAIN`, so every idle poll returned an error; `-EAGAIN` stays idle too. The shipped example loops ignore the status when no frame is ready (`bms_ecu` logs it at debug level), so no request was lost; an application that treated it as a bus fault would have. Test: `tests/zephyr_can_state` `test_empty_rx_queue_is_idle`.
- **The coverage thresholds in `build_tests.sh --coverage` never ran, and `core/uds_safety.c` was below its own** (Fixes #795). No CI job passed `--coverage`, and without `lcov` the script printed a warning, skipped its threshold check and exited 0. The new CI job **Unit test coverage gate** installs `lcov`, runs `bash build_tests.sh --coverage` and checks each source file against `tests/coverage_thresholds.tsv` (`scripts/check_coverage.py`): hard minimums for `core/uds_safety.c` (95 %), the generated `did_safety_*` wrappers (95 %) and `config/dtc_mirror.c` (90 %), and a ratchet at the measured line coverage for every other file (rows first written from EDS `main` f0e15d8; the old flat 80 % default, which five files did not meet, is gone). A run without `lcov` or `genhtml` is now BLOCKED (exit 2) before anything is built. The per-file table goes to the job summary, the HTML report to the `unit-test-coverage` artifact. `core/uds_safety.c` goes from 84.8 % to 95.2 % with tests, not exclusions: a new `test_safety_guards` suite and a new module, `test_uds_safety_preinit` (the guards before `uds_safety_init()` need a fresh process). Five tests kill the mutants that survived the Evidence scoping sample: the cleared 0x29 failure counter is persisted (`tc035`), a seed whose only non-zero byte is the first is accepted, an even 0x27 sub-function gets no seed, `22 F1 86` from a non-owner is NRC 0x21 when 0x22 is not registered, and only `3E 80` passes while a job is pending. `docs/TESTING_STRATEGY.md` §12 now describes what CI runs instead of a target table no job checked. The measured figures are line coverage on the host suite at a given commit, not a statement about behaviour.
- **`sovd_cda.json` docs: the two reasons for "not a capability description" were wrong** (Fixes #800). In ISO 17978-3 a capability description is an OpenAPI description of a SOVD server's API, online per resource or offline for a whole vehicle (clause 6.3), not an ECU inventory; and the 1–4 severity scale is for high-performance computers only (for a classic ECU, severity resembles the ODX level). The conclusion stands; `codegen.py`, `INTEGRATION_GUIDE.md` §7 and `CODEGEN_ARCHITECTURE.md` say so now. The one SOVD sentence of the project is in `README.md`, `INTEGRATION_GUIDE.md` and `AI_CONTEXT.md`.
- **`basic_ecu` and `basic_ecu_cda_demo` handled a functional request (0x7DF) as a physical one** (Fixes #793). The ISO-TP receive callback called `uds_server_process_request()` without the addressing type, so a functional request for an unsupported service drew NRC 0x11. Both now pass the type `isotp_get_rx_addressing()` reports, as the other CAN examples do. Test: `scripts/e2e_functional_addressing.py` (CI, native_sim over SocketCAN).
- **`docs/PERFORMANCE.md` figures predated the diagnostic executor; re-measured on NUCLEO-H753ZI at v1.37.0, own tables and at the table ceiling** (Fixes #796). The 2026-10 figures (between v1.23.0 and v1.24.0) timed DoIP dispatch on the DoIP thread, before #197 moved it to the executor, and extrapolated the 64-DID cost from two points. The document is rewritten from the bench of 2026-12-26: v1.37.0 firmware sources, Zephyr `v3.7-branch` f59f0907, SDK 0.16.8, stack canaries on, two runs per build per sitting (CAN one sitting, DoIP two: 4 runs per row), a CAN table and a DoIP table, each for the example's own table and at 64 DIDs / 128 DTCs. Each figure is the maximum observed on NUCLEO-H753ZI at v1.37.0, not a bound. CAN: `uds_server` 8,260 cycles (17.2 µs) with the own table and 70,760 (147.4 µs) at the ceiling, set by `19 0A` over 128 DTCs; the 64th DID read is 10,092 cycles, not the ≈ 29,200 the extrapolation gave; `isotp_rx` 173,218 / 216,416 cycles. DoIP: `doip_forward` 876,178 / 878,948 cycles (about 1.83 ms against a P2 of 25 ms), with the executor's share in `exec_wait`, `exec_path` and `exec_pass`. The own-table DoIP build is slower than the ceiling build outside the executor path, also with the ceiling build run first, for a reason not yet known (#830). The document states how far the runs' maxima differ (`exec_pass` and `exec_wait` by up to 44 % within a sitting, 53 % over four runs, so not stable) and what the figures are not. `docs/Safety_Model.md` §12 now says "at least ~13x" inside P2 (was ~20x). `scripts/wcet_bench.py` no longer loses the first DoIP request when it does not raise the maximum: the firmware logs a sample only on a new maximum, so the script now reports it as at most the routing activation's figure (the ceiling's run 2: below 607,996 cycles, not printed). New `scripts/wcet_slcan.py` runs the CAN path from a CANable in slcan mode (a userspace ISO-TP over python-can, no `can0` and no sudo), as the CAN rows were measured; tester side only, the figures are ECU-side. Tests: `tests/test_wcet_bench.py`, `tests/test_wcet_slcan.py`.

### Added

- **WCET measurement: CI builds it, the executor path is timed, the counter no longer wraps, and the tables can be
  built at their ceiling** (Evidence theme E5, Refs #796). `-DDIAG_WCET_MEASURE=1` is now a CMake option
  (`cmake/eds_wcet.cmake`) that adds `platform/zephyr/wcet_measurement.conf` and `platform/zephyr/zephyr_wcet.c`; the
  per-board `wcet_measurement.conf` files are gone, and the older `-DEXTRA_CFLAGS=-DDIAG_WCET_MEASURE=1` form still
  links. `wcet_now()` extends `DWT_CYCCNT` to 64 bits (wraps counted with interrupts locked, plus a 1 s timer): Zephyr
  3.7's Cortex-M `timing_cycles_get()` subtracts two 32-bit counts, which is what corrupted a long run's maximum in
  `docs/PERFORMANCE.md` §3.3. New probes on the DoIP request path through the executor: `exec_wait` and `exec_path`
  (posted with `uds_exec_submit()` up to the answer seen, and up to the response handed to the stack) and `exec_pass`
  (the executor's pass that dispatched it), logged only after the outer `doip_forward` sample.
  `examples/max_table/` holds `safeboot_ecu` and `basic_ecu_doip` at `UDS_MAX_DID_COUNT` / `UDS_MAX_DTC_COUNT` (64
  DIDs, 128 DTCs), written by `tools/gen_max_table_config.py` and built through the example's own application with
  `-DDIAG_CONFIG_DIR` (`cmake/eds_config_override.cmake`). The zephyr-stm32 job compiles all four measurement builds
  for nucleo_h753zi and checks that the shipped `basic_ecu_doip` build links none of the instrumentation.
  `scripts/wcet_bench.py` is the bench campaign, one command per path. `docs/PERFORMANCE.md` says which EDS version
  its figures are from and what has changed since; the figures are re-measured on the bench. Tests:
  `tests/test_gen_max_table_config.py`, `tests/test_wcet_bench.py`.

- **`INSTALL.md` lists the ISO/SAE 21434 documents of the Professional package** (EDS-TARA-001, EDS-CSR-001, EDS-CSM-001,
  drafts). The Professional ZIP ships them from this release (Refs Xaloqi/EDS-Safety#103, Refs Xaloqi/EDS-toolchain#325).

- **`sbom.json` components are generated and gated; `west spdx` output goes on the Release; the RAM cost of SID 0x29 on the H753 is explained** (Evidence theme E3, Refs #683, Refs #794). `scripts/gen_sbom.py` derives `components[]` from the resolved west manifest and the modules that `basic_ecu` (nucleo_h743zi) and `basic_ecu_doip` (nucleo_h753zi) compile against; licences, descriptions and the two versions a manifest cannot state (mbedTLS, MCUboot, each tied to the revision it was read at) are in `scripts/sbom_components.json`, and a linked module without an entry there fails the run. The zephyr-stm32 job fails when `sbom.json` differs from the derivation, and when FreeRTOS-Kernel differs from `FREERTOS_KERNEL_VERSION`. `sbom.json` now lists the two modules that were missing (`cmsis`, `hal_stm32`) and the Zephyr forks mbedTLS and MCUboot are taken from (the old purls named upstream repositories with the fork's commit ids). `scripts/build_spdx.sh` builds both images with the SPDX query enabled; the zephyr-stm32 job runs it on every run (artifact `spdx-documents`) and `release.yml` attaches the two tarballs to the GitHub Release (`scripts/ci_publish_release.sh --attach`). `scripts/auth_crypto_size_delta.sh` now also lists the RAM symbols the option adds (`scripts/ram_symbol_diff.py`). Finding for #683: the 608 B that the H753 pays more than the FRDM-MCXN947 is newlib's `impure_data` (656 B). mbedTLS's platform code calls `exit()`, which links it on the H753; the MCXN947 image already has it without the option, because the NXP HAL's `fsl_reset.c` calls `assert()`. It is a cost of newlib on that board, not of the provider. Tests: `tests/test_gen_sbom.py`.

- **Tests for the 82 mutants that survived the first weekly Mull run** (#359). Fifty test cases in six groups: the
  request and negative-response counters, the security state after init, lockout, unlock, reset and tick, the 0x2F I/O
  control kept or ended after a session, level or role event, request and response bounds at `UDS_MAX_PAYLOAD_LEN`, the
  tick paths (the security tick on an S3 timeout, the DTC mirror flush through the server tick), and the pending-job timing
  edges. Of the 82 survivors, 79 are killed or listed: four equivalents added to
  `tests/mutation/equivalent.tsv` with reasons; three remain, two needing a second 0x29 role level and one that reads a row past
  the built-in access table, which a run kills or not depending on memory. Measured on the
  host suite at 228812d plus these tests, CI run 51359216876: 563 killed, 3 survived, 10 equivalent, score 99.5 % (was
  85.5 %); the floor in `tests/mutation/floor.tsv` is 99.4 %.
- **Weekly mutation testing on `core/uds_server.c`, `core/uds_session.c` and `core/uds_security.c`** (Fixes #359).
  The workflow `mutation weekly` builds the host suite with clang and the Mull plugin (0.39.2, release `.deb`
  pinned by sha256), runs `mull-runner` on every CTest executable, and `scripts/mutation_report.py` sorts each
  mutant into killed, survived, equivalent (listed by hand in `tests/mutation/equivalent.tsv`), not-covered and
  not-executed (ADR-005). Weekly and on demand, not per PR. First full run, measured on the host suite at 81b1513:
  483 killed, 84 survived, 15 equivalent, 10 not-covered, score 85.2 %; the floor (`tests/mutation/floor.tsv`) is
  85.1 % and 552 executed mutants. Below the score floor the job fails; with a tool missing or too few mutants it is
  BLOCKED. `docs/TESTING_STRATEGY.md` §12 describes it. The coverage ratchet rows were raised to the CI measurement
  of main 81b1513 (run 51299411884).
- **A DID's data category, in the description and the `--odx` export** (ISO 17978-3 reading, KB). A DID may set
  `category:` to `identData`, `currentData`, `storedData` or `sysInfo` (the data categories of ISO 17978-3); without
  it, 0xF100–0xF1FF (the ISO 14229-1 identification ranges) is `identData` and any other DID `currentData`. The description (now **1.2.0**) carries
  `category` on every DID, and `--odx` puts it on each DID's 0x22 / 0x2E services as the `FUNCT-CLASS` `IdentData`,
  `CurrentData`, `StoredData` or `SysInfo`. The OpenSOVD CDA used to file every EDS DID under its fallback
  category `x-sovd2uds-unmapped`; with the `category_mapping` block of `docs/INTEGRATION_GUIDE.md` §7c.4 it files
  them by category. No firmware change. Tests: `test_odx_export.py`
  (`test_did_services_carry_their_category_as_a_functional_class`, `test_did_category_defaults_and_validation`).
- **A DTC's severity, as its ODX `LEVEL`, in the `--odx` export.** `check_immediately` 1, `check_at_next_halt` 2,
  `maintenance_only` 3, `none` 4: lower is more severe, as ISO 17978-3 reads the ODX level of a classic ECU. The
  OpenSOVD CDA returns it as the fault's `severity`; before, EDS faults had none. Test: `test_odx_export.py`
  (`test_dtc_severity_is_the_odx_level`).
- **0x28 and 0x85 in the `--odx` export**: `EnableRxAndEnableTx_Control` … `DisableRxAndDisableTx_Control`
  (controlType 0x00–0x03, normal communication messages) and `DTC_Setting_Mode_On` / `_Off`, with the session
  preconditions of the access table and the classes `CommCtrl` / `DtcSetting`. The OpenSOVD CDA offers them as the
  `commctrl` and `dtcsetting` modes, which ISO 17978-3 clause 8 maps from 0x28 and 0x85. 0x29 stays out of the
  export. Tests: `test_odx_export.py` (`test_commctrl_and_dtcsetting_modes`, `test_no_mode_services_without_a_services_row`).
- **0x2F in the `--odx` export**: for each `io_control` DID, `<DID>_ReturnControlToECU`, `_ResetToDefault`,
  `_FreezeCurrentState` and `_ShortTermAdjustment` (with the DID's value), with the DID's session and level. A SOVD
  server's adapter offers them as I/O-control operations (ISO 17978-3 Table 178). Test: `test_odx_export.py`
  (`test_io_control_operations`).

### Changed

- **Zephyr pin: v3.7.0 → v3.7-branch commit `f59f0907367704a47b483b0109d1e232ec82fadf`** (v3.7.3-rc1 + 343
  commits, 2026-12-19; Fixes #815). The v3.7 LTS has no release with the TCP fixes for #820 and #821 (v3.7.3-rc1 is
  from 2026-08-06 and does not have them), so the pin is the newest `v3.7-branch` commit, which contains both
  backports, zephyr#120849 (merge `93a19b89`) and zephyr#121908 (merge `0f189d81`). Zephyr's CI passed on it (27
  checks). The pin moves to the v3.7.3 tag once it is released (`SECURITY.md`). The step went through v3.7.2
  first. The modules EDS builds against move with it: hal_stm32 `0657d9f9`, mbedTLS 3.6.0 → 3.6.7 (the SID 0x29
  provider's tests pass unchanged: CAVP vectors, the arena at most 68 bytes in one block per verify), MCUboot
  `fb2cf0ec` → `84615db3` (v2.1.0+155; it adds a TLV length bounds check and swap-mode fixes). `sbom.json` is
  regenerated; Zephyr's component version is `3.7.3-rc1-343-gf59f0907367`. Measured on the CI reference builds against
  v3.7.2: flash −28 to +1,796 bytes (DoIP builds +1,592 / +1,796, the TCP fixes) and RAM 0 to +128 bytes. MCUboot
  selects mbedTLS's generic configuration file in place of its own (a Kconfig warning in the MCUboot build since the
  v3.7.2 step, +416 B; RSA signature checking still selected); a signed download on the NUCLEO-H743ZI is checked on
  the bench before release. Statements that record a measurement on v3.7.0 are left as recorded.

- **`SECURITY.md` is a vulnerability-handling policy, and a report is acknowledged within 5 business days, not
  48 hours** (Evidence theme E4, Refs #815). New sections: how long a Zephyr version is covered (tied to the v3.7 LTS
  pin and the adoption steps for the next LTS), severity and CVE IDs (CVSS v3.1; a CVE through GitHub's CNA at Medium
  and above), the order in which an advisory is released, and how advisories of Zephyr, MCUboot and Mbed TLS are
  assessed. Decided 2026-12-23: the acknowledgement takes 5 business days (was 48 hours) and the initial severity
  assessment 10 (was 5); the fix plan (15 business days) and the patch and disclosure times are unchanged. An old Zephyr
  LTS stays covered for at least 12 months after the pin moves, never past Zephyr's own end of support for it.
  Decided 2026-12-24, so that it agrees with EDS-CSM-001: end-of-support notices are in the CHANGELOG and the
  release notes only, not sent to customers one by one, and no integrator gets advance notice of an unpublished
  vulnerability (the fix and the advisory come out together).

- **`--odx`: the 0x14 service is `ClearDiagnosticInformation`, with `GroupOfDTC` as a value** (was
  `ClearAllDiagnosticInformation`, with 0xFFFFFF as a constant). An ODX tool can now clear one DTC (its code) as
  well as all (0xFFFFFF), as the firmware already allows; a tool that called the old name by name must use the new
  one. The OpenSOVD CDA is not affected: it finds the service by functional class and builds the request itself.
  Test: `test_odx_export.py` (`test_clear_takes_a_group_or_one_dtc`).

## [1.36.0] — 2026-12-22

### Changed

- **Professional package: Safety Manual EDS-SM-001 Rev 1.8, with no erratum** (`INSTALL.md`). Rev 1.8 adds AoU-13 and §5.3
  (several testers on one CAN bus: one session per ECU, every request of that client restarts S3server), states the write order
  once (length before security) and rewords REQ-SESS-001 (the session owner's requests reset S3server, an unsupported service and a
  negative answer included). RTM: 59 rows, no row added or removed. v1.35.0 shipped Rev 1.7.
- **`basic_ecu` and `basic_ecu_freertos` declare `can.rx_can_id: 0x7E0` and `can.functional_rx_can_id: 0x7DF`** (Fixes #789). Both declared only 0x7DF, so the `--odx` export wrote it as `CP_CanPhysReqId`, which the OpenSOVD CDA refuses as the functional broadcast ID, and no functional ID. `basic_ecu`: the physical ID was already 0x7E0 in `main.c` (a literal the description could not see); it now comes from the YAML. No change on the wire. `basic_ecu_freertos`: **its physical request ID moves from 0x7DF to 0x7E0**; a tester that sends to 0x7DF there must use 0x7E0 (0x7DF is now the functional ID; the response ID is still 0x7E8). The four `scripts/e2e_*.py` checks for `basic_ecu` and `docs/GETTING_STARTED.md` use 0x7E0. Test: `test_odx_export.py` (`test_basic_ecu_physical_and_functional_request_ids`).

- **An unsupported service (NRC 0x11) now restarts S3 for the session's owner** (Fixes #790). The restart moved above the handler lookup, as ISO 14229-2 Table 6 has it (a response that ends a service, positive or negative, restarts S3 except NRC 0x78). A request from a source that does not own the session still returns before it and restarts nothing. Visible only as a longer session on a tester that probes unsupported services. Tests: `test_uds_server.c` (TC-SRV-OWN-013).

- **Cross-transport S3 is pinned by a test** (Refs #757). While DoIP owns the session, physical and functional requests from CAN (TesterPresent, a registered and an unsupported service, `22 F1 86`) do not restart the owner's S3. The cross-transport case did not restart S3 before this commit either, because the owner check returns ahead of the restart; the test keeps it that way. Test only: `test_uds_server.c` (TC-SRV-OWN-012).

- **Documented as a known limitation: testers that share one 11-bit CAN ID pair are one client to EDS** (Refs #757). ISO 14229-2 §9.5
  gives the session and S3 to the client that opened it; EDS knows a client by transport and address, so two testers on one ID pair
  cannot be told apart and either can keep the other's session open. EDS hosts one CAN tester channel (one request/response ID pair), so
  this cannot be removed inside EDS today: keep one active tester per ID pair, or use a monitor that pauses while another tester works
  (Safety Manual AoU-13). A separate ID pair per tester would let EDS tell testers apart; EDS does not support that yet. Wording only: `docs/INTEGRATION_GUIDE.md` §1.5 and the `uds_server.h` comment.

- **DoIP: an optional list of tester source addresses switches on the "known address" check** (`ecu.doip.tester_addresses`, addresses
  and inclusive ranges, at most 16; `eds_doip_set_tester_addresses()`). With a list, a routing activation request from an address
  outside it gets response code 0x00 and the socket is closed (ISO 13400-2:2025 Figure 23, Table 56, DoIP-059), before the
  activation-type check. **Without the key nothing changes**: every source address is still accepted. The standard defines no table
  of known addresses, so the list is the integrator's definition. Tests: `test_doip_server.c` (`..._773_...`),
  `test_codegen_doip_tester_addresses.py`. The generated accessor `uds_generated_doip_tester_addresses()` comes with EDS-toolchain.
  (#773)

- **An invalid addressAndLengthFormatIdentifier is answered NRC 0x31, not 0x13**, in 0x23, 0x34, 0x35 and 0x3D (a nibble of 0 or
  above 4). A tester or test tool that expects 0x13 for it sees a different code. The order now follows the NRC-handling figures of
  ISO 14229-1:2026 (Figures 22, 28, 32): minimum length 0x13, ALFID 0x31, exact length from the ALFID 0x13, address and size 0x31,
  then the flash-ops check 0x22 (it ran before the ALFID check and answered 0x22 for a bad ALFID when no flash ops were registered).
  A request with a valid ALFID answers as before. Tests: `test_service_0x23_0x3D.c`, `test_service_0x34.c`, `test_service_0x35.c`.
  (Refs Xaloqi/TestLab#102)

- **DoIP routing activation type 0x01 is accepted** (ISO 13400-2:2025 Table 54: 0x00 default and 0x01 "diagnostic communication required
  by regulation" are both mandatory to process, no further action). It was refused with 0x06 before. A repeated activation on an
  activated socket with another type is 0x02 and the socket is closed (Table 56, DoIP-106), like another source address; the same type
  again is 0x10. Any other type stays 0x06 (0x02..0xDF are reserved by the standard, 0xE0.. are optional and OEM-specific). Tests:
  `test_doip_server.c` (`..._772_...`), `scripts/doip_version_probe.py` (native_sim). (#772)

- **The DoIP protocol version is a build option** (`CONFIG_EDS_DOIP_PROTOCOL_VERSION`, or `-DEDS_DOIP_PROTOCOL_VERSION=n`): 2 (default, what
  EDS has always sent), 3 or 4 (ISO 13400-2 Table 16: 2012, 2019, 2019/Amd1 and 2025). The server supports exactly that one version
  (DoIP-195): every response and announcement carries it, and a header with another version is refused as an incorrect pattern (NACK
  0x00, socket closed on TCP), as before; only a vehicle identification request may carry 0xFF. The default build changes nothing on
  the wire. The server does not accept a second version on receive and does not answer in the tester's version, as the standard
  allows one version only. Tests: `test_doip_protocol_version.c` (built with version 4), `scripts/doip_version_probe.py` (native_sim,
  TCP and UDP, versions 2 and 4). (#777)

- **DoIP answers the way ISO 13400-2:2025 says in five places.** A tester or test tool keyed to the old numbers sees different codes.
  - **Diagnostic message NACK codes were one too high** (Table 26, DoIP-070 to DoIP-073): invalid source address is now 0x02 (was
    0x03), unknown target 0x03 (0x04), message too large 0x04 (0x05), out of memory 0x05 (0x06), target unreachable 0x06 (0x07).
    (#770)
  - **A diagnostic message from a source address not registered on the socket**, including one sent before routing activation,
    gets NACK 0x02 and the socket is closed (it got "target unreachable" before routing activation, and no close). (#770)
  - **An unsupported activation type is routing activation response 0x06 and the socket is closed** (0x00 is "unknown source
    address"). (#726)
  - **A repeated routing activation on an activated socket**: the same source address and type gets 0x10 (it got 0x11, which the
    standard defines as "confirmation required"); another source address gets 0x02 and the socket is closed, and the registered
    address is no longer overwritten. (#726)
  - **A newcomer that uses the source address of a live tester** (the alive check was answered) is refused with 0x03; another
    source address with every socket in use stays 0x01. (#694)
  `DOIP_RA_RESP_OK_CONFIRMED` stays defined and is no longer sent. New: `DOIP_RA_RESP_SA_DIFFERS`, `_SA_ACTIVE`, `_BAD_TYPE`.
  Tests: `test_doip_server.c`, `test_doip_lifecycle.c` (`..._694_...`), `scripts/doip_alive_check_probe.py` (native_sim, a
  same-address newcomer). Still open from #726: the unknown-source-address code 0x00 (EDS has no table of known addresses).
- **A tester that does not own the session can read which one is active.** A physically addressed request that is
  exactly `22 F1 86`, from a source that does not own the session (DoIP while CAN owns it, or CAN while DoIP owns it), is
  answered `62 F1 86 <session>` instead of `7F 22 21`. It changes no state, does not restart S3 (the owner's session still
  runs out when the owner goes silent) and counts as a request. Everything else from a non-owner stays `7F sid 21`, and a
  functionally addressed `22 F1 86` from a non-owner stays unanswered. Tests: `test_uds_server.c` TC-SRV-OWN-009 to 011;
  `scripts/smoke_dual_transport_ecu.py` (ownership phase, and a phase that polls `22 F1 86` once a second past S3).
  (Refs #757)
- **The generated `did_safe_write_<name>()` wrappers run the 0x2E handler's order** (ISO 14229-1:2026 Figure 27): NULL,
  DID and session, length, security, value, callback. They ran security before length, so a caller with a locked DID and
  a wrong length got `UDS_STATUS_ERR_SEC_NOT_UNLOCKED` and a `security_check_violations` count; it now gets
  `UDS_STATUS_ERR_INVALID_PARAM` and `bounds_check_violations`, as a tester gets 0x13. Nothing in the examples or in ZRE
  calls a write wrapper, so no example behaves differently; application code that calls one and tells the two errors
  apart is affected. Changed in `tools/codegen.py` (the built-in generator) and in the toolchain's template; all 19
  examples' `generated/did_safety_wrappers.c` regenerated (the write function's check order and a comment, nothing
  else). `docs/Safety_Model.md` §5 no longer has an exception. Tests: `test_did_safety_wrappers.c` tc023 to tc025. (#763)

### Added

- **CI cross-checks the ODX export with odx-rs** (`scripts/odx_rs_validate.py`, job "ODX export cross-check (odx-rs)", not a required check; on a PR only when it touches the ODX export or the examples, plus weekly against the latest odx-rs): `odx validate --strict` on the PDX of every example, 0 findings. odx-rs applies its own partial subset of the ISO 22901-1 checker rules and does not run the schema; it overlaps our 20 rules on 14 and checks others. Not a schema validation.

- **The ODX export is checked against the ISO 22901-1 Annex B checker rules it can break** (`tests/odx_checker_rules.py`,
  `tests/test_odx_checker_rules.py`): 20 rules about the elements the export emits (data object and DTC-DOP types, compu methods,
  limits, short-name uniqueness, state charts, SNREFs and others), each with a mutation case, run over the PDX of every example (no
  finding). This is not a schema validation, and not the whole rule list (the rules for elements we never emit, and the ID ranges missing
  from the extract we had, are not covered). The public claim stays "generated with odxtools".

- **`docs/INTEGRATION_GUIDE.md` §1.5, Several testers on one CAN bus**: one session per ECU on CAN, every recognised
  request restarts S3 (negatively answered and functional ones too, measured), and how a monitor stays out of a
  workshop tester's session. The same in the `uds_server.h` sources comment. Text only. (Refs #757)

### Fixed

- **`sbom.json` named the wrong third-party components** (Fixes #794). lwIP is listed once, for the FreeRTOS DoIP build only (version 2.2.1, the tag CI and the example use); the Zephyr DoIP binding does not use it. mbedTLS 3.6.0 (SID 0x29 provider) and MCUboot (v2.1.0 plus 34 commits, the safeboot examples' bootloader) are added with the revisions Zephyr v3.7.0's manifest pins. FreeRTOS-Kernel is listed as V11.3.3, and every FreeRTOS CI job now clones that tag (`FREERTOS_KERNEL_VERSION` in `ci.yml`) instead of the default branch. Hand correction; the SBOM is still not generated.

- **`basic_ecu_doip` README: the periodic-message line is checked.** It said the DoIP mapping of periodic messages "has not been checked".
  Periodic payload type 0x8004 is optional (ISO 13400-2:2025 Table 17), EDS does not send it, and a `0x2A` subscription over DoIP is
  answered NRC 0x22. Docs only. (#785)

- **`--odx`: the OpenSOVD CDA can clear DTCs and reads their status.** (1) The 0x14 and 0x19 services carry the functional class
  `FaultMem`: the CDA looks the clear-DTC service up by it, and `DELETE /faults` was a 404 without. Other functional classes are still
  not exported. (2) The sub-function echo in the positive responses (0x10, 0x11, 0x3E, 0x27, 0x31, 0x19) has the semantic
  `SUBFUNCTION`, not `DATA`: the CDA starts a response's raw bytes at the lowest `DATA` parameter, so a `DATA` echo shifted its
  status offset by one and `GET /faults` showed every status as 0 (the DTCs were decoded). The same shift put one extra byte in
  front of a `RequestSeed` seed. Tests: `test_odx_export.py`. (#788)

- **`--odx`: the 0x10 services carry no session preconditions** (the `STATE-TRANSITION-REF`s already say which sessions each change
  can be made from). The OpenSOVD CDA reads the transition sources of a service that also has preconditions as allowed security
  states, and refused every session change ("Security level mismatch"). 0x11 and 0x27 have preconditions but no transitions, so
  they are not affected. Tests: `test_odx_export.py`. (#787)

- **`basic_ecu_cda_demo` declares its physical and functional request IDs** (`rx_can_id: 0x7E0`, `functional_rx_can_id: 0x7DF`) and
  `main.c` uses the generated ID instead of a literal 0x7E0. The export wrote `CP_CanPhysReqId` = 0x7DF before, which the CDA refuses as
  the functional broadcast ID. 0x7DF is now a functional request in this example (no NRC 0x11/0x12/0x31/0x7E/0x7F for it).
  `basic_ecu` and `basic_ecu_freertos` have the same YAML pattern: #789. Test: `test_odx_export.py`. (#786)

- **`--odx`: an ECU with no DTCs exported an empty DTC list**, which the ODX 2.2.0 schema does not allow; odxtools, odx-rs and
  odx-converter all accepted it. With `dtcs: []` there is now no `DTC-DOP`, and the DTC in the 0x19 services is a plain 24-bit
  value, so 0x19 02 still describes the empty list the ECU answers. Only `canfd_ecu` changes; the other examples' PDX are
  byte-identical. Tests: `tests/test_odx_export.py` (`test_no_empty_dtc_list`, `test_an_ecu_without_dtcs_still_describes_0x19`).
  (#783)

- **The generated simulator (`conftest.py`) models the DTC snapshot / extended-data records of the layout** (Refs #769). `19 04` / `19 06`
  accept a record the DTC's layout gives it (answering the DTCAndStatusRecord alone, nothing is ever stored in the model), and
  `19 16` / `19 1A` answer as `service_0x19.c` does with the layout. They answered NRC 0x31 / 0x12 before, which was what a
  harness without the layout answered too. Generated copies regenerated from the toolchain's templates.
- **`build_dtc_config_context()` hands `dtc_data` to `dtc_config.h`**, the DTC snapshot / extended-data layout that `uds_init.c`
  already gets from the same builder. The Professional host harness can then register it, so `19 04` / `19 06` / `19 16` /
  `19 1A` on a harness build answer as the generated ECU does `build_harness.sh` sizes the two pools from the macros that `dtc_config.h` then carries, so the store is enabled in the
  harness build (it compiled to stubs there). (Refs #769; the harness change is in EDS-toolchain)
- **`codegen.py` refuses a CAN ID above 0x7FF** ("29-bit CAN IDs are not supported: INTEGRATION_GUIDE §1.2") for
  `can.rx_can_id`, `tx_can_id`, `functional_rx_can_id` and `periodic_tx_can_id`. It used to print a warning that read as
  if a controller setting would make it work, and the ECU then answered nothing (ISO-TP never sets the extended-ID flag
  on a frame it sends, and the Zephyr port installs standard-ID filters). The description keeps its
  `request_id_extended`/`response_id_extended` flags, always false until 29-bit is supported. (#766)
- **`10 04 00` on an ECU without the safety-system session answers 0x12, like `10 04`** (it answered 0x13, because the
  exact-length check of #722 ran before the session check). A supported `10 04 00` is still 0x13. (#767)

## [1.35.0] — 2026-12-13

### Added

- **Optional typed `encoding:` on DIDs, `parameters:`/`results:` on routines, `text:` on DTCs**: what the bytes mean
  (`uint8`..`int32`, `float32`, `ascii`, `bytes`, `enum`, `bitfield`, or `fields:`; byte order, scale, offset, unit). It
  is description only: `schema_version` stays 1, old configs stay valid, and the generated C is byte-identical with and
  without it (all 16 examples, every output flag: empty `diff -r`). `codegen.py` and `config_parser.py` refuse a width
  that differs from `data_length`, fields that do not add up, an unknown type, a scale of 0, an enum value or bit index
  that does not fit, and duplicate field names. `robot_joint_controller_ecu`, `motor_controller_ecu` and `bms_ecu`
  type the DIDs their descriptions already describe (more examples since #749/#751, see Fixed). Reference:
  `docs/INTEGRATION_GUIDE.md` Step 2.
- **CI job `testlab-t1-campaigns`**: TestLab's `records_power_cut.yaml` (DTC records over a SIGKILL, `bms_ecu`) and
  `io_control_s3.yaml` (I/O control handed back at S3, `robot_joint_controller_ecu`) run against native_sim with
  `xaloqi-tester` 1.5.15 from PyPI (`scripts/e2e_testlab_t1.py`). With one expected value changed in each campaign the
  script fails at those asserts.

- **`codegen --description` writes `eds_description.json`** and `schema/eds_description.schema.json` describes it (JSON Schema
  2020-12, `description_version` 1.0.0, Apache-2.0 like `examples/`): identity, transport (CAN IDs, DoIP logical address), timing,
  sessions, security levels, DIDs with their typed encoding, DTCs with their snapshot and extended-data records, routines with
  typed parameters. Built from the YAML alone, sorted where order carries no meaning and with no timestamp, so two runs are
  byte-identical. Every example's description validates against the schema; a decode round trip per encoding type uses a
  reference decoder that lives in the test, not in codegen; `scripts/e2e_description_layout.py` (CI, native_sim `bms_ecu`)
  checks the DTC record layout against what `0x19 0x03`, `0x04` and `0x06` answer. Reference: `docs/INTEGRATION_GUIDE.md` §7b.
- **Description 1.1.0: `services` and the stack's own DIDs.** Each service with its sessions and level from the default
  access table, `item_access` where the DID's or routine's own gate applies, `kconfig` for 0x29 (`CONFIG_EDS_AUTH`); and
  0xF186, 0xFF00 and (with a programming fingerprint) 0xF184 in `dids` with `served_by: "stack"`. Codegen reads them from
  the new `tools/uds_services.yaml`; `tests/test_uds_services_data.py` parses `core/uds_access_table.c`,
  `service_registration.c` and `uds_core_dids.h` and fails when the file differs. The C is unchanged and the generated C is
  byte-identical (16 examples, every output flag).
- **`codegen --odx` writes `<ecu>.pdx`, an ODX-D 2.2.0 export generated with odxtools**, from the description: one base
  variant; sessions and SecurityAccess levels as state charts; 0x10, 0x11, 0x3E, 0x27, 0x14, 0x19 02/04/06, 0x22/0x2E per
  DID and 0x31 per routine with session and level preconditions; LINEAR and TEXTTABLE DOPs from the typed encodings
  (bitfields raw); DTCs with text; snapshot and extended-data records as ENV-DATA; CAN and DoIP comparams. odxtools is
  optional (`tools/requirements-odx.txt`, pinned to 11.x, Python ≥ 3.10) and only `--odx` imports it. `tests/test_odx_export.py`
  has odxtools read every example back and decode a value of every typed DID and snapshot DID as the description's
  reference decoder does, and compares element kinds and comparam names with the OpenSOVD CDA's FLXC1000 fixture. The PDX
  is not checked against the ISO 22901-1 schema and has not been read by the CDA. Reference: `docs/INTEGRATION_GUIDE.md` §7c.

- **`examples/robot_arm_three_joints`: three joint controllers from one template.** `make_joints.py` writes each joint's
  YAML from `robot_joint_controller_ecu`'s and `joints.yaml` (name, CAN IDs 0x7E1-0x7E3 / 0x7E9-0x7EB, periodic
  0x5E9-0x5EB, controller serial); each joint is a build of `robot_joint_controller_ecu` with the new
  `-DROBOT_JOINT_CONFIG_DIR`. `tests/test_robot_arm_three_joints.py` fails when a joint YAML is not what the template
  gives or two IDs collide. CI job `example-robot-arm-three-joints`: the three on one vcan
  (`scripts/smoke_robot_arm_three_joints.py`: own IDs and serial, functional `3E 00` answered by all three, per-joint
  fault memory), and the example's TestLab campaign over VirtualBus against each joint's YAML (`xaloqi-tester` 1.5.15,
  `--virtual --sim-from-config`). With one expected NRC changed the campaign fails at that step.
- **`robot_joint_controller_ecu`: inject and heal the over-temperature fault on native_sim** (#755):
  `-joint_fault=<auto|on|off>` and `-joint_fault_file=<path>` (read every 100 ms), `src/joint_fault_native_sim.c`, no UDS
  service. When the temperature falls back the monitor reports a passing test: testFailed clears and confirmedDTC stays.
  With the default ramp the temperature never falls, so the default build answers as before (robot smoke, 0x2A and
  I/O-control checks unchanged). `scripts/smoke_robot_joint_ecu.py` sets, reads, heals and sets the fault again.
- **`robot_joint_controller_ecu`: DTC 0xA00101 stores a snapshot (0xA003, 0xA000) and an occurrence counter** (#756), so
  the ROS 2 bridge's snapshot path shows on the robot example. The smoke checks `19 04` against the layout in
  `eds_description.json` and the counter after a second occurrence. A copy of this example's `prj.conf` needs
  `CONFIG_EDS_DTC_SNAPSHOT_POOL_BYTES=6` and `CONFIG_EDS_DTC_EXTDATA_POOL_BYTES=2`; the generated `uds_init.c` stops the build
  with the sizes it needs if they are smaller.
- **`docs/INTEGRATION_GUIDE.md` §7d "Description and ODX export"**: the workflow from `encoding:` to a file another tool
  reads, several ECUs from one template, and which readers exist today.

### Changed

- **Professional package: Safety Manual EDS-SM-001 Rev 1.7, with no erratum** (`INSTALL.md`). Rev 1.7 takes Erratum E1's
  corrections into the text, adds REQ-SAFE-008 (`write_range`) and numbers the check chain as `docs/Safety_Model.md` §5 does.
  v1.34.0 shipped Rev 1.5 with Erratum E1.

### Deprecated

- **`--sovd` and `sovd_cda.json`**: use `--description`. The output is unchanged and stays until nothing reads it (TestLab's
  examples first).

### Fixed

- **README "Run the test suite" runs as pasted** (#760): the block ran `bash run_python_tests.sh` from
  `examples/basic_ecu/generated/tests`, where the script is not (exit 127). It now `cd -`s back to the repo root first.
  Found once Xaloqi/EDS-toolchain#316's shipped-doc check read README's shell fences instead of the prose between them.
- **`docs/Safety_Model.md` §5 said both callers run the chain in the same order** (#762, Refs Xaloqi/EDS-Safety#88). On a
  write they do not: `s_did_safe_write()` checks length before security (so a locked tester sending a wrong length gets
  0x13), the generated `did_safe_write_<name>()` wrappers check security before length. Doc only; whether the two orders
  should be the same is #763.
- **AES-CMAC known-answer tests cover RFC 4493 Examples 2 to 4** (16, 40 and 64 bytes) in
  `test_phase5_security_algo` (tc038 to tc040), not only the empty message: whole blocks (K1) and a padded partial block
  (K2). One flipped expected byte fails the module.
- **The printed `west build` commands in `docs/llms.txt`, `docs/PERFORMANCE.md` §8, `docs/CODEGEN_ARCHITECTURE.md` and the
  hint at the end of `docs/setup_zephyr_env.sh` build on a clean checkout** (#747). They used overlay and conf paths relative
  to the EDS root (CMake resolves them from the build directory), left out `-DDIAG_SKIP_CODEGEN=ON` or the native_sim
  overlay (no `watchdog0` alias, so `zephyr_wdt.c` failed its static assertion), or passed `-DEDS_DOIP_ONLY_BUILD` without a
  value (the example's `CMakeLists.txt` sets it). Each now uses `$PWD`-absolute paths to the real files. Run as printed from
  the EDS directory of a fresh Zephyr v3.7.0 workspace with an empty `HOME` and no licence: 6 commands, all exit 1 before,
  all exit 0 after.
- **Offset-encoded temperature DIDs are `uint8`, not `int8`** (#748): `robot_joint_controller_ecu` 0xA003, `bms_ecu` 0xDD00-0xDD03
  and `motor_controller_ecu` 0xE301-0xE305 said "int8 offset-encoded, raw = T + 40" and a range of -40 to +215 degC. `int8`
  cannot hold that range (raw 127 = 87 degC), and the simulators store `uint8_t`. The descriptions now say `uint8` and the DIDs
  carry `encoding: {type: uint8, offset: -40, unit: degC}`. The generated C is unchanged (all 16 examples, empty `diff -r`).
- **The sensor and ARDEP temperature DIDs say `uint8` too** (#751): `sensor_ecu` and `sensor_ecu_freertos` 0xD001, 0xD010,
  0xD011 and `ardep_ecu` 0x2302 said `int8`; they are typed `uint8` with offset -40 like the others, and the two sensor
  examples also type 0xD002 (uint16 mV) and 0xD003 (bitfield).
- **DIDs whose descriptions stated no type now state one, and are typed to match** (#749): the identity DIDs of
  `motor_controller_ecu`, `bms_ecu` and `robot_joint_controller_ecu` (`ascii` where the default is ASCII text, else `bytes`),
  `motor_controller_ecu` 0xF189 (four `uint8` fields), 0xE102/0xE103 (like 0xE101) and the results of routines 0xCC01/0xCC02,
  `bms_ecu` 0xDC02-0xDC04 (like 0xDC01), and the five DIDs of `basic_ecu` and its five variants (0x0C00 and 0x0500 with the
  OBD-II PID 0x0C / 0x05 scaling). Each description gets one line, so no section header stands in for a description. The
  generated C is unchanged (16 examples, empty `diff -r` apart from the timestamp line).
- **`core/uds_access_table.c` header comment** (#754): it said 0x14 was refused in the default session and counted 10
  services; it now summarises the 19 rows (20 with 0x29) by access tier. Comment only.
- **Two more printed build lines and the stale counts in the docs** (#747 follow-up): `docs/llms.txt` step 5 and the flow chart in
  `docs/CODEGEN_ARCHITECTURE.md` now print the `$PWD`-absolute `west build` that builds on a clean checkout. `llms.txt` and
  `docs/TESTING_STRATEGY.md` said 74 unit test modules and a 41-job pipeline; CI asserts 76 and `ci.yml` has 43 jobs.

## [1.34.0] — 2026-12-12

### Added

- **The stack serves DID 0xFF00 UDSVersionDataIdentifier** (#651): `03 00 00 00` in every session, naming the
  ISO 14229-1 edition (2026) EDS implements. It is not a conformance claim. If you registered `0xFF00` by hand
  (`did_database_register()`), the stack's value now answers instead of yours.
- **Programming fingerprint, DID 0xF184** (#651): YAML `programming.fingerprint` (`write_did`, `length`,
  `security_level`). `2E <write_did>` in the programming session latches the bytes in RAM; `0x37` accepting a download
  (per-block verify, image policy) commits them to NVM (`NVM_KEY_SW_FINGERPRINT` 0x000A, a new key: no schema bump);
  a failed `0x37`, an aborted transfer or the end of the session drops them, so a failed or interrupted download leaves
  the previous fingerprint. `0xF184` is served by `core/uds_core_dids.c` (no new source file), every session, the
  configured length of `0x00` before the first commit. New `CONFIG_EDS_FINGERPRINT_MAX_BYTES` (default 32). Codegen
  refuses a core DID or a YAML DID as `write_did`, lengths outside 1-255 and levels above 1. `safeboot_ecu` and
  `safeboot_freertos_ecu` declare `0xF15A`, 9 bytes.
- **The stack serves DID 0xF186 ActiveDiagnosticSession itself** (#651): one byte, the active session as `0x10`
  numbers it (`0x01` default, `0x02` programming, `0x03` extended, `0x04` safety system), in every session, no
  SecurityAccess, read only. New `core/uds_core_dids.c` / `.h`, consulted by `0x22` before the generated DID table;
  **add `core/uds_core_dids.c` to your build** if you list the stack's sources yourself (INTEGRATION_GUIDE has it,
  `cmake/eds_service_sources.cmake` does). Codegen now refuses a YAML entry for 0xF186, and refuses 0xF184 and 0xFF00
  (core serves both, see the bullets here) with the same message; the two safeboot examples drop their F186 entry and
  handler. Codegen also checks the date DIDs 0xF18B, 0xF199, 0xF19B, 0xF19D (year-month-day in unsigned numeric,
  ASCII or BCD: at least 3 bytes, and a `default_value` with month 1-12 and day 1-31; the year is not checked) and the
  RxSWIN record in 0xF18F (`<length><regulation id><space><software id>`, printable ASCII). The standard's
  year base and field widths are not checked.
- **I/O control ends with the session** (#654). EDS now tracks which DIDs are under tester I/O control
  (`core/uds_io_control.c`, new: **add it to your build** if you list the stack's sources yourself;
  `cmake/eds_service_sources.cmake` and INTEGRATION_GUIDE have it) and hands control back itself: on a return to the
  default session (`10 01`, the S3Server timeout, a transport disconnect) and on ECUReset it calls
  `io_control_cb(0x00, NULL, 0, ...)` once for every DID under control; on a change between two non-default sessions,
  which re-locks security, only for DIDs that need a security level (ISO 14229-1:2026 clause 9.2.1). EDS forgets the DID
  whatever the callback returns; a refusal is counted (`uds_io_control_end_refusals()`) and reported to an optional
  `uds_io_control_set_end_notify()` callback, because there is no request to answer. At most `EDS_IO_CONTROL_MAX_DIDS`
  (default 16) DIDs are tracked; a request that would exceed it is NRC 0x22 before your callback runs. Your callback must
  put the output back into a state the application keeps safe: bringing the actual output back is still yours.
- **DTC records in YAML** (#388): `dtc_snapshots` (name, record number, `update: latest|first`, DIDs),
  `dtc_extended_data` (record number, `content: occurrence_counter|app`, length), `dtc_data_persist` and per-DTC
  `snapshots:` / `extended_data:` lists. Codegen builds the layout, packs both pools and refuses at generation time what
  `dtc_data_store_set_layout()` would refuse at boot, plus unknown names, keys and DIDs (INTEGRATION_GUIDE §1.4). The
  generated `uds_init.c` registers it (Step 5.4) and stops the build with `#error` when the Kconfig pools or the
  capture buffer are smaller than the layout needs; codegen prints the values. A `content: app` record needs your
  `dtc_extdata_app_read()` (declared in `uds_init.h`). `examples/bms_ecu` declares a pack snapshot and an occurrence
  counter on every DTC, and a cell snapshot plus the tripping cell group on the two cell-voltage DTCs; its 100 ms
  monitor sets them, and the new simulation routine 0xBBF0 pushes cell group 1 over the OV threshold.
  `scripts/e2e_dtc_records.py` (CI: the bms_ecu job) reads the records, kills and restarts the ECU and reads them again.
- **native_sim with `CONFIG_NVS=y` keeps NVM in the flash simulator** (`cmake/eds_nvm_backend.cmake`,
  `platform/zephyr/eds_nvm_diag_nvs.c`: NVS on `storage_partition`, `./flash.bin`) instead of the RAM mock, for the
  examples that use `eds_select_nvm_backend()`; `examples/bms_ecu/boards/native_sim/native_sim_nvs.conf` turns it on.
- **DTC snapshot and extended-data records** (#388; ReadDTCInformation 0x03, 0x04 and 0x06 now carry data, #145).
  New `config/dtc_data_store.c` / `.h` (**add it to your build** if you list the stack's sources yourself;
  `cmake/eds_service_sources.cmake` and INTEGRATION_GUIDE have it). Off by default, with no RAM and no code: set
  `CONFIG_EDS_DTC_SNAPSHOT_POOL_BYTES` / `CONFIG_EDS_DTC_EXTDATA_POOL_BYTES` and register a layout with
  `dtc_data_store_set_layout()` (or declare it in YAML, below). On testFailed 0→1,
  `dtc_database_set_status()` reads the DTC's snapshot DIDs and the extended-data callback **in the calling (monitor)
  thread, before the DTC lock**, then stores them with the status in one critical section: a snapshot DID's
  `read_cb` must be safe to call from that thread (INTEGRATION_GUIDE §1.4). Snapshots update `latest` or `first`;
  extended data is an occurrence counter (1 byte, saturating) or application bytes. 0x14 clears a DTC's records; a
  permanent DTC keeps them. Both pools are persisted with the DTC mirror under two new NVM keys,
  `NVM_KEY_DTC_SNAPSHOTS` (0x0008) and `NVM_KEY_DTC_EXTDATA` (0x0009), at most 499 bytes each, CRC-checked, with the
  layout's CRC so a changed layout starts empty; no NVM schema bump. `nvm_store_erase_all()` clears both keys on every
  backend. 0x04/0x06: a supported record not yet captured answers the DTCAndStatusRecord alone, any other record
  number is NRC 0x31, 0x06 `0xFE` is NRC 0x31 (no OBD records); responses are bounded when the layout is registered,
  so there is no NRC 0x14. Without a layout, 0x19 answers exactly as before.
- **ReadDTCInformation 0x16 and 0x1A** (#145), with an extended-data layout (#388): 0x16
  reportDTCExtDataRecordByRecordNumber lists the DTCs that have an extended-data record stored (request range
  0x00-0xEF); 0x1A reportSupportedDTCExtDataRecord lists the DTCs whose layout has a record, stored or not (request
  range 0x01-0xFD). A number no DTC has is NRC 0x31; a supported number with nothing stored answers the record number
  alone (0x1A: the availability mask alone if no DTC has it). Without extended-data records in the layout both stay
  NRC 0x12, as before. EDS now serves 18 sub-functions: 0x01-0x04, 0x06-0x0E, 0x14-0x16, 0x1A, 0x55. Not served:
  0x05 (EDS keeps no stored-data records separate from its snapshot records, a separate number space in ISO
  14229-1:2026; record 0x00 is legislated), 0x17-0x19 (user-defined memory), 0x42 (WWH-OBD), 0x56 (readiness groups);
  0x0F-0x13 are not defined in the 2026 edition.
- **`io_control: true` on a YAML DID** (`source: app`, non-default session, write level 0 or 1, explicit `data_length`)
  generates `DID_ACCESS_IO_CONTROL` and the prototype `did_io_control_<name>()`. Until now a YAML DID could not be
  I/O-controllable, so every generated example answered 0x2F with NRC 0x31. `examples/robot_joint_controller_ecu` gets
  one: 0xA020 Axis0BrakeOutput.

### Fixed

- **I/O control ends with the `0x29` role that allowed it** (#739). A DID taken under `0x2F` through a role's equivalent
  level used to stay under control when the role ended by `deAuthenticate`, by its inactivity timeout, or by a DoIP
  disconnect without a session end. Now each of them hands control back (`io_control_cb(0x00)`, the refusal counted) for
  every DID that what remains no longer allows: the session, the `0x27` level, and the role of any other source still
  holding one. Under the default access table (`0x2F` needs level 1) every control ends with the last `0x29` role,
  unless a `0x27` unlock that still allows it remains. `eds_auth_end()`, `eds_auth_end_all()` and `eds_auth_tick_1ms()` now return `bool` (a role ended); callers
  that ignored the `void` need no change.
- **I/O control also ends when the new session or security level no longer allows `0x2F` on the DID** (#731). On a
  change between non-default sessions, control of a DID now ends if the access table's session mask for `0x2F` or the
  DID's minimum session refuses the new session, not only if the DID needs a security level. After a `0x27` unlock,
  control the new level does not allow ends too. `io_control_cb(0x00)` is called as for the other end events.
- **SID 0x10, 0x11 and 0x3E accepted a request with trailing bytes** (#722). Each request is exactly SID plus
  sub-function (ISO 14229-1:2026 Tables 23, 32, 118), so `10 03 00`, `11 01 00`, `3E 00 00` and `3E 80 00` now answer
  NRC 0x13 and do nothing: no session change, no reset, no S3 restart. The check comes after the sub-function check,
  so `10 3F 00` is still NRC 0x12, and after the access-table gates (session, security). No other fixed-length
  service had a minimum-only check.
- **The README's hardware build commands build without a licence** (#725). The NUCLEO-H743ZI2, FRDM-MCXN947 and
  MR-CANHUBK3 lines in `README.md` and `docs/GETTING_STARTED.md` now pass `-DDIAG_SKIP_CODEGEN=ON`, as the `native_sim`
  line did; without it they stopped at "Commercial License Required". `GETTING_STARTED` also named the board
  `nucleo_h743zi2`, which Zephyr v3.7 does not know (`nucleo_h743zi`).
- **The printed `west build` lines of `dual_transport_ecu` find their overlays** (#720). The overlay options do not
  resolve a relative path, so the three lines in the example's README, the `auth.conf` comments of `dual_transport_ecu`
  and `basic_ecu_doip`, and the FRDM-MCXN947 and MR-CANHUBK3 lines in `docs/INTEGRATION_GUIDE.md` now use absolute
  (`$PWD`-based) paths. The `auth.conf` comments also pass `-DDIAG_SKIP_CODEGEN=ON`.
- **`demo_can_sovd_cda_interop.sh` no longer says EDS lacks DoIP vehicle identification** (#723). It has answered UDP
  vehicle identification since #392; the script is CAN only and does not run the CDA over DoIP, as the README says.

### Changed

- **0x19 0x07-0x0E and the DTCSeverity encoding cite ISO 14229-1:2026** clause and table numbers instead of 2013
  (code comments and test messages; no behaviour change).
- **Behaviour change: SID 0x14 ClearDiagnosticInformation is accepted in the default session** (#724). The default
  access table refused it there with NRC 0x7F; ISO 14229-1:2026 Table 22 allows it in every session, and the service
  header already said so. A project that wants the stricter rule keeps it in its own access table
  (`docs/INTEGRATION_GUIDE.md`, "SID 0x14 — session rule").

- `returnControlToECU` (0x00) for a DID the tester does not control is answered positively even if `io_control_cb`
  refuses (ISO 14229-1:2026 clause 12.2.1); it was NRC 0x22. A refusal of a controlled DID is still NRC 0x22 and the
  control stays, so the end of the session still hands it back. `docs/INTEGRATION_GUIDE.md` and `docs/Safety_Model.md`
  describe the new division of work; the old advice to end control yourself with `uds_session_register_change_cb()` is
  no longer needed for DIDs the stack tracks.

## [1.33.1] — 2026-12-06

### Security

- **The SecurityAccess attempt-counter and lockout record could be lost or rolled back** (GHSA-2hrj-mpvq-96pc),
  in 1.16.0 to 1.33.0:
  - Zephyr NVS backend: every `nvm_store_erase_all()` lost it and left the store unusable until reboot. A schema
    migration left the store unusable for that boot.
  - Append backend (NUCLEO-H743ZI/H753ZI, FRDM-MCXN947): a power loss during `nvm_store_erase_all()` or during a
    compaction lost it, a compaction cut also wiping the DTC data. After a power loss in the middle of a record,
    later writes failed and the stored record stayed old.

### Changed

- **Commercial licence 1.1 (December 2026), §7: Developer-tier support is GitHub Issues and best-effort email**, still with no response
  time guarantee, as the pricing page says. `INSTALL.md` and `docs/COMMERCIAL_ONBOARDING.md` say the same.

### Behaviour changes

- **Zephyr NVS backend: `nvm_store_erase_all()` no longer clears keys your application added.** It deletes the EDS
  diagnostic keys only. Delete your own keys with `nvm_store_delete()`.
- **Append backend: records dropped by `nvm_store_erase_all()` stay physically in flash**, unreachable, until a later
  rewrite erases that bank. It is not a secure erase.

### Fixed

- `nvm_store_erase_all()` on the customer-ops and FreeRTOS backends now clears the first/most recent DTC records
  (`NVM_KEY_DTC_RECORDS`) too.
- **The append NVM store wiped a blank partition twice on its first mount** (#709). `nvm_store_init()` now erases each
  bank once. On one NUCLEO-H753ZI `dual_transport_ecu` mounted in 6.8 and 7.1 s after a full erase, against
  13.0–13.5 s for v1.33.0. The three example READMEs now say that requests sent during the first mount are answered
  late, not dropped.
- `docs/COMMERCIAL_ONBOARDING.md` said the grace period after expiry is 30 days; the tools enforce 14. Its tier table
  and ZIP contents also put the GUI and VS Code extension in the Professional tier only (both ship from Developer, as
  licence §3 and the pricing page say) and listed `testgen.py` as free in the community repo (it needs a licence).

## [1.33.0] — 2026-12-05

### Changed

- **A secure-boot build that lists EDS sources by hand needs one more file: `platform/uds_mcuboot_image_policy.c`**
  (#319). The image policy moved there from `platform/zephyr/zephyr_mcuboot_image_policy.c`; without it the link fails
  with `undefined reference to uds_mcuboot_image_policy_init`.
- **`safeboot_freertos_ecu` now needs a signed MCUboot image** (#319). A header-less, unsigned image, which the
  previous release accepted, is refused with NRC 0x72, and RequestDownload accepts at most 640 KB. See the entry
  under Added.
- **`safeboot_ecu` on `nucleo_h743zi`: new partition table** (EDS#690). An application previously flashed at 0x0 on
  that board has to be reflashed with MCUboot and a signed image.
- **DoIP: a second tester is now read and answered while one is connected** (#409). A live first tester stays and the
  second gets routing activation response 0x01; a dead one is replaced. A custom platform binding must honour
  `timeout_ms = 0` in `tcp_accept()`.
- **In a build with `CONFIG_EDS_AUTH`, a refused secured request answers NRC 0x34 instead of 0x33** (EDS#52) from a
  source that is neither unlocked nor authenticated. Builds without it are unchanged.

### Added

- **SID 0x29 runs end to end in CI** (EDS#52, A5). `scripts/e2e_authentication.py` runs the cases of TestLab's
  authentication campaign (unlock, role not granted, wrong root, wrong key, replay, stale challenge, no role, lockout),
  plus the per-source and inactivity-timeout rules, against native_sim builds with `auth.conf`: `dual_transport_ecu`
  over CAN (vcan) and DoIP (TAP), `basic_ecu_doip` over DoIP. It sends the requests itself (TestLab's DoIP transport
  is commercial) with the same test-only certificates, now in `examples/common/auth/pki/`. The same builds without
  `auth.conf` fail it. native_sim only; no board.

- **Security documentation for February's changes** (EDS#52). `SECURITY.md`: key sources, the MCUboot download
  examples, the DoIP alive check, 0x29's RNG requirement, scope rows. README: the security row and a per-board
  hardware-RNG row. `docs/INTEGRATION_GUIDE.md`: a SID 0x29 section; the FreeRTOS SafeBoot text now says the
  example boots under MCUboot. Documentation and comments only.

- **`authentication:` in `diagnostics_config.yaml` configures SID 0x29** (EDS#52, A4). `enabled`, `root_pem`
  (relative to the YAML; a PUBLIC KEY or CERTIFICATE PEM, P-256), `role_oid` (dotted, as a string) and `roles`
  (role → the odd 0x27 level it is equivalent to). `tools/codegen.py` validates the block, reads the PEM itself (same
  rules as `scripts/gen_auth_root_key.py`; a test checks both agree) and hands the templates the root key, the root's
  subject (certificate PEM only), the OID bytes and the roles; the generated `uds_init.c` calls
  `eds_auth_configure()` as Step 8.1, inside `#if EDS_AUTH_ENABLED`, so the same generated files build with and
  without `CONFIG_EDS_AUTH`. Regenerated: `dual_transport_ecu` and `basic_ecu_doip` only, the two examples that
  use it (only `uds_init.c` changes); `examples/common/auth/example_auth.c` keeps the RNG and the crypto provider, and
  `eds_auth_sources()` takes the PEM only for an application that configures 0x29 itself. **Generated-code ABI:** no
  break. No struct, signature or `uds_init.h` API changes; an example without the block generates byte-identical
  files, and a build without `CONFIG_EDS_AUTH` compiles none of the new code (`zephyr.bin` unchanged). The templates
  are in EDS-toolchain (merge this first, then the toolchain PR).

- **SID 0x29 Authentication, APCE unidirectional (ECDSA P-256), opt-in with `CONFIG_EDS_AUTH`** (EDS#52, A3).
  `core/uds_services/service_0x29.c`: deAuthenticate (0x00 → `69 00 10`), verifyCertificateUnidirectional
  (0x01 → `69 01 11`, a 32-byte challenge, no ephemeral key), proofOfOwnership (0x03 → `69 03 12`, no session key),
  authenticationConfiguration (0x08 → `69 08 02`, APCE); other sub-functions 0x12. Values and NRCs as checked against
  ISO 14229-1:2026 in the scoping note §5.1: length 0x13, then sequence 0x24, then conditions (0x22, lockout 0x37),
  then the certificate/proof codes 0x54 (outside the A2 profile), 0x52 (issuer is not the root's subject), 0x51
  (signature), 0x55 (no role, or a role not in the map), 0x58 (proof), 0x59 (no RNG), 0x5C (communicationConfiguration
  or ephemeral key); `CONFIG_EDS_AUTH_NRC_GENERAL_REJECT` answers 0x10 instead. The proof is a raw ECDSA-P256
  signature over SHA-256(challengeServer || challengeClient); each challenge is used once (a replayed proof is 0x24,
  a proof for an earlier challenge 0x58). **State per request source** (§5.1 ⚠d), independent of the session owner
  and of 0x27; it ends on deAuthenticate, `CONFIG_EDS_AUTH_TIMEOUT_MS` (5000) without a request from that source
  (every request restarts it), ECUReset and that source's DoIP disconnect (`uds_server_source_disconnected()`), **not
  on a session change** (§5.1 ⚠c). A role maps to an equivalent 0x27 level (⬥5): `uds_security_is_unlocked()` passes
  if 0x27 unlocked the level or the request's source holds a role mapped to it; the access table and DID levels do
  not change (the default table gains a 0x29 row, all sessions, nothing to unlock). In a build with 0x29 a refused
  secured request from a source that is neither unlocked nor authenticated answers **0x34** instead of 0x33 (§5.1
  ⚠e). Refused certificates and proofs count in the 0x27 failed-attempt counter and lockout, persisted as today
  (the failure that reaches the limit answers 0x36, as in 0x27). `eds_auth_configure()` takes the root key (and,
  from a certificate PEM, the root's subject), the role OID and the role → level map;
  `scripts/gen_auth_root_key.py` now also emits `k_eds_auth_root_subject` for a certificate PEM.
  `cmake/eds_auth.cmake` (`eds_auth_sources()`) adds everything for a Zephyr app. **Examples:**
  `dual_transport_ecu` (CAN + DoIP) and `basic_ecu_doip` build it with `-DEXTRA_CONF_FILE=...;auth.conf`, with the
  TEST-ONLY root in `examples/common/auth/` (TestLab's test PKI). **Builds without `CONFIG_EDS_AUTH` are
  byte-identical** to before (`zephyr.bin` compared for `dual_transport_ecu` on NUCLEO-H753ZI and `sensor_ecu` on
  FRDM-MCXN947): the service is not registered (`7F 29 11`) and locked access keeps 0x33. Cost with `auth.conf`
  (Zephyr v3.7.0, SDK 0.17.0, including A1's provider): NUCLEO-H753ZI +17,888 B flash / +1,152 B RAM
  (`dual_transport_ecu` and `basic_ecu_doip`), FRDM-MCXN947 +13,104 B / +1,152 B; the service, parser and state are
  4.7 KB of code. On the FRDM-MCXN947 (no RNG on v3.7, #670) every challenge answers 0x59. Tests:
  `test_service_0x29` (23 cases, with `EDS_AUTH_ENABLED=1`) and `test_service_0x29_absent` (the default build); TestLab's
  `core/examples/authentication/campaign.yaml` passes over DoIP and CAN against `dual_transport_ecu` on native_sim
  (CI job in A5).

- **DoIP: alive check on socket contention, so a dead tester no longer holds the slot for 5 minutes** (#409).
  While a tester is connected, the server now takes a second one from the listen backlog (at every idle poll and after
  every frame), reads its routing activation request, and sends the current tester an alive check request (0x0007).
  Any frame from the current tester within `DOIP_ALIVE_CHECK_TIMEOUT_MS` (500 ms, ISO A\_DoIP\_Alive\_Check)
  proves it alive and is served as usual; the newcomer gets routing activation response 0x01 and is closed. No frame:
  the current tester is closed through the usual disconnect path (`uds_exec_disconnect()` and the end of DoIP's session
  for `EDS_DOIP_UDS_SRC`; a session or job CAN owns is untouched, EDS#664) and the newcomer is activated with 0x10.
  The waiting socket never reaches UDS and needs no executor producer slot. A newcomer that sends no valid request
  within `DOIP_WAITING_RA_TIMEOUT_MS` (500 ms) is closed unanswered; refused and dropped newcomers count toward the
  EDS#218 reconnect backoff. The check's wait is part of the per-connection wait, so the #193/#218/#400/#405/#412
  bounds and the #399 check-in cadence are unchanged; it is not counted as idle time. **No new platform op:** the
  server calls the existing `tcp_accept()` with `timeout_ms = 0`, which the ops contract already defines as returning
  at once and both in-tree bindings implement as a poll; an integrator binding that ignored `timeout_ms` and blocked
  would stall the connected tester (noted on `tcp_accept` in `doip_server.h`). New counters in
  `doip_server_state_t`: `alive_checks_sent`, `testers_replaced`, `testers_refused`, `waiting_dropped`. Tests: seven
  lifecycle tests (`tests/unit_runnable/test_doip_lifecycle.c`, four red on main), and
  `scripts/doip_alive_check_probe.py` in the `doip-integration` job: two testers over the native\_sim TAP, one frozen
  with `SIGSTOP` (a pulled cable without FIN/RST). On a NUCLEO-H753ZI, `basic_ecu_doip`, 2026-12-04, one run: probe
  12/12, a live tester kept and the newcomer refused; a frozen tester replaced. A pulled cable was not run.

- **safeboot\_freertos\_ecu: booted by MCUboot, signature and version checked before boot** (#319). On
  `nucleo_h743zi` the FreeRTOS image is linked at slot0 + a 0x400 MCUboot header (`boards/nucleo_h743zi/mcuboot.overlay`
  is the partition table MCUboot is built with; 0x400, not Zephyr's 0x200, keeps the 166-entry vector table 1024-byte
  aligned) and signed with `imgtool --version`. MCUboot is built from the pinned workspace with RSA-2048 and
  `CONFIG_MCUBOOT_DOWNGRADE_PREVENTION=y`, as for `safeboot_ecu`. At 0x36/0x37 the FreeRTOS download path now runs the
  same image policy as Zephyr: the policy moved, unchanged, from `platform/zephyr/zephyr_mcuboot_image_policy.c` into
  the RTOS-independent `platform/uds_mcuboot_image_policy.c`, with a Zephyr and a FreeRTOS binding
  (`platform/freertos/freertos_mcuboot.c`). A header-less, unsigned image, which main accepted with `[0x77]`, is refused
  with NRC 0x72 (`tests/unit_runnable/test_freertos_mcuboot_policy.c`). After an accepted download slot1 is marked for
  a test swap and the running image confirms itself at boot, both through MCUboot's own `bootutil_public.c` compiled
  from the MCUboot checkout (`tests/freertos_mcuboot/` reads the trailer back with it). RequestDownload accepts at most
  the swap-using-move capacity, 640 KB. CI job `freertos-safeboot-mcuboot` builds MCUboot and the image, checks the
  partitions, linker script and flash constants agree, signs with a per-run `test-only` key and runs `imgtool verify`
  (and that an unsigned image does not verify). `README.md` "Security boundary" is one section for both platforms with
  the same two residual limits (a version number, not a tamper-proof counter; a JTAG/SWD probe bypasses it);
  `qemu_cortex_m4` has no bootloader and stays CRC-only. The `nucleo_h743zi` build also gains the CMSIS include path
  its HAL needs, accepts Zephyr's `hal_stm32` layout, and its `Reset_Handler` now enables the FPU (CPACR) before C code
  runs. Verified in CI. On a NUCLEO-H753ZI, 2026-12-04, images loaded by a debug probe: a newer signed image swapped in,
  confirmed itself and stayed after a reset; an unsigned one was refused; an older one was erased from slot1
  (downgrade prevention). **The UDS download path (0x34, 0x36, 0x37) was not run on hardware**, nor was a
  NUCLEO-H743ZI2.

- **safeboot\_ecu: SecurityAccess keys from the application or from OTP, and a per-board entropy line** (#56, #670).
  `CONFIG_EDS_KEYS_PLACEHOLDER` (default, today's behaviour and warning), `CONFIG_EDS_KEYS_APP` (your
  `eds_app_get_level_key()` fills the two keys) and `CONFIG_EDS_KEYS_OTP` (`otp_read()` at offsets you set, no default),
  in `platform/zephyr/zephyr_key_source.c`. OTP on Zephyr older than 4.4 is a build error that names the version. A key
  that cannot be read, or reads all 0x00 or all 0xFF, is refused and logged, and SecurityAccess stays locked on both
  levels (the placeholder keys do not take over); keys are wiped from the stack after each level. The issue's driver and
  version were wrong: the FRDM-MCXN947's OTP driver is `nxp,otpc` and arrives in Zephyr 4.5, not `nxp,ocotp` in 4.4, so
  the OTP backend is a v4.5 board exception, in CI as a native\_sim test against Zephyr's OTP emulator
  (`tests/zephyr_key_source`) and a frdm\_mcxn947 build against the real driver. **Tested against the emulator; not run
  against real fuses.** Also `boards/frdm_mcxn947/frdm_mcxn947_zephyr45.conf` and `.overlay` (#670): on Zephyr 4.4 and
  newer they enable the MCX N94x TRNG (`nxp,els-trng`), which the secure board target does not name as `zephyr,entropy`
  by itself; README and `docs/SECURITY_NOTICE.md` get a per-board entropy table (the FRDM-MCXN947 has none on the v3.7
  pin, so its seeds there come from the LFSR and repeat after a power cycle). The SEC-KEY-GATE-01 compile-time gate is
  not changed here; see the #673 entry.

- **`eds_platform_get_device_uid()`: the SoC's unique ID** (#57). `platform/platform_api.h` gets a portable read of the
  factory UID. Zephyr: `hwinfo_get_device_id()` under `CONFIG_EDS_HW_DEVICE_UID` (default n; no driver is pulled in
  without it). It needs neither Zephyr 4.4 nor the OTP API, as the issue assumed: NUCLEO-H743ZI/H753ZI work on the
  v3.7 pin as they are (12 bytes), and `boards/frdm_mcxn947/frdm_mcxn947.overlay` adds the `nxp,lpc-uid` node at
  `0x01100000` that v3.7's DTS lacks (16 bytes; v4.5's DTS has the same node). FreeRTOS returns the new
  `UDS_STATUS_ERR_NOT_SUPPORTED` unless the board supplies a reader; the `safeboot_freertos_ecu` nucleo\_h743zi board
  file reads the STM32 UID, in the same byte order as Zephyr's. A short buffer is an error, never a truncated UID.
  The UID identifies the silicon and is not a secret. No DID returns it yet. Verified on the host with a mocked
  `hwinfo` (`tests/unit_runnable/test_device_uid.c`) and by CI builds of `basic_ecu` for frdm\_mcxn947 and
  nucleo\_h743zi with the option on, checking the driver and both symbols are linked. Compared with a debug probe's
  read on a FRDM-MCXN947 and a NUCLEO-H753ZI on 2026-12-04, one run each: the same words (in reverse order on the
  NUCLEO). With the option on, `basic_ecu` logs the UID at boot for that comparison.

- **SID 0x29 crypto provider** (#52, A1; no 0x29 service yet). `core/eds_auth_crypto.c` dispatches ECDSA-P256
  verification, SHA-256 (EDS's own by default) and challenge randomness (the 0x27 RNG callback by default) to a
  provider the integrator registers (`eds_auth_crypto_ops_t`). Bindings over mbedTLS 3.6's PSA Crypto API with the
  p256-m driver: Zephyr (`CONFIG_EDS_AUTH_CRYPTO_PSA`, `platform/zephyr/zephyr_auth_crypto.c`) and a FreeRTOS
  reference (`platform/freertos/freertos_auth_crypto.c` with its mbedTLS configuration headers), sharing
  `platform/crypto/eds_auth_crypto_psa.c`. Checked against the 15 NIST CAVP SigVer vectors for P-256/SHA-256 plus
  malformed signatures and keys, on the host (`tests/auth_crypto_psa/`) and on native_sim
  (`tests/zephyr_auth_crypto/`). The challenge **fails closed in every build**: no RNG callback, or a failing one,
  is refused, also in a development build where 0x27 would use its LFSR; `CONFIG_EDS_AUTH_DEV_LFSR_CHALLENGE` allows
  the LFSR for bring-up and does not compile into a production build. mbedTLS 3.6.0 allocates each imported key,
  so the bindings give mbedTLS a fixed static arena (512 B); one verify takes one 68-byte block and returns it, and
  the tests assert that after every verify. Cost on `basic_ecu` (SDK 0.16.8, newlib): 11.2 KB flash / 1.4 KB RAM on
  nucleo_h753zi, 7.4 KB / 728 B on frdm_mcxn947 (CI prints the numbers per change). mbedTLS's default allocator
  is a refusing stub, so the C library's calloc/free are not linked. `basic_ecu` wires it behind the option, off by
  default. New status codes `UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT` (0x73, see EDS#711) and `_SIGNATURE_INVALID` (0x6A); new
  `uds_security_algo_fill_random()`. MISRA: six functions join DEV-ACCS-02 (Rule 8.7, documented API; 54 functions,
  still 43 records); `eds_auth_crypto_get_ops()`/`_reset()` are `EDS_TEST_HOOKS` only. Limits in `SECURITY.md`.

- **SID 0x29 certificate parser** (#52, A2; no 0x29 service yet). `core/eds_auth_cert.c`: a bounded X.509 DER parser
  for one profile (v3, strict DER, at most 1024 bytes, ecdsa-with-SHA256, P-256 uncompressed key, issuer/subject as
  opaque bytes, the role as one UTF8String in an extension whose OID the caller passes; keyUsage must allow
  digitalSignature, basicConstraints must not say cA, other critical extensions are refused). No allocation, no
  recursion, every length checked against what remains. Validity dates are parsed but **not checked** (no trusted
  clock). `eds_cert_verify()` is the one-level chain check against the root public key the image carries;
  `scripts/gen_auth_root_key.py` + `cmake/eds_auth_root_key.cmake` generate that key's header from a PEM at build
  time. Tests: a malformed corpus of 46 certificates generated by `tests/auth_cert/gen_cert_fixtures.py` (test-only
  PKI, openssl), each refused for its own reason; every truncation; the chain check with real ECDSA on the host and
  on native_sim. New CI job `fuzz-auth-cert`: libFuzzer + ASan + UBSan for 300 s, duration and executions in the
  job summary. New status `UDS_STATUS_ERR_AUTH_CERT_INVALID` (0x6B). MISRA: `eds_cert_parse`/`eds_cert_verify` join
  DEV-ACCS-02 (56 functions, still 43 records). Limits in `SECURITY.md`.

### Fixed

- **SID 0x29 no longer resets the board while it checks a signature** (EDS#708). An ECDSA-P256 verification took
  about 240 ms on a NUCLEO-H753ZI, inside one request, on the thread that feeds the 100 ms watchdog: one certificate
  request reset the ECU. The crypto provider can now verify outside the request (new optional
  `eds_auth_crypto_ops_t.verify_start`/`verify_poll`, both or neither); the Zephyr binding does, on a low-priority
  thread (`CONFIG_EDS_AUTH_VERIFY_THREAD`, default y, stack 4096, priority 12). 0x01 and 0x03 then answer `7F 29 78`
  and finish as a response-pending job (`uds_server_defer()`), so the integration must call `uds_server_poll()` (the
  diagnostic executor does). While it runs other requests get 0x21; a disconnect drops the job; a functionally
  addressed 0x01/0x03 is refused 0x22. A provider without the two functions behaves as before (FreeRTOS reference
  included). Builds without `CONFIG_EDS_AUTH` are not touched. Board, 2026-12-04, `dual_transport_ecu` + `auth.conf`,
  100 ms watchdog: TestLab's authentication campaign 4/4 over CAN and over DoIP, no reset; `0x78` 2 to 5 ms after the
  request, the result about 225 ms after it; the new thread used 1104 of its 4096 bytes. RAM +4.7 KB with 0x29.

- **A failed start-up says why before the watchdog resets the board** (EDS#707). With deferred logging, an example
  whose start-up failed after arming the watchdog rebooted about once a second without printing the reason. `main()`
  now calls `diag_wdt_flush_log_before_reset()` (new, `platform/zephyr/zephyr_wdt.h`): it feeds the watchdog while the
  log queue drains, then returns, and the watchdog expires as before. Eleven Zephyr examples; call it from your own
  `main()` too. Board: `safeboot_ecu`, a failing key function and a missing HSM callback, 100 ms watchdog: the reason
  is printed in each of 31 boots of each case.

- **`robot_joint_controller_ecu` compiles for a hardware board again** (EDS#705). Its flash-backed NVM block is built
  on every board other than `native_sim`, but the two headers it needs were included only with
  `DIAG_BENCH_PERMANENT_DTC`. CI now builds the example for FRDM-MCXN947. Compile-checked on FRDM-MCXN947 and
  NUCLEO-H753ZI (v3.7.0); not run on a board.

- **FRDM-MCXN947 DoIP: `basic_ecu_doip` no longer runs out of net TX buffers** (EDS#703). On Zephyr v3.7.0 the board
  loses TX buffers on DoIP traffic alone, not only with CAN and DoIP at once (EDS#669): the example stopped answering
  after about 12 minutes of load. Its board conf now sets `CONFIG_NET_TC_TX_COUNT=1`, as `dual_transport_ecu`'s does.
  Bench 2026-12-04, one run each, 30 minute DoIP-only soak: without it 521 773 answers, then none, pool 36 → 0; with
  it 1 356 791 answers, no error, 36 free at the end. **An application of your own that uses DoIP on this board with
  v3.7 should set it too.** CI checks the option in both FRDM DoIP builds.

- **FRDM-MCXN947: the base board overlay builds on Zephyr 4.4 and later again** (EDS#697). The device-UID node added
  for v3.7 (EDS#57) carried the label `uuid`, which 4.4 and 4.5 already define, so devicetree stopped on a duplicate
  label. The node has no label now; same address and size. Checked: `basic_ecu` with `CONFIG_EDS_HW_DEVICE_UID=y`
  builds on v3.7.0 and v4.5.0 with `eds_platform_get_device_uid()` linked.

- **Editing the key array is no longer offered as a way to supply production keys** (EDS#687). The notices in
  `core/uds_security_algo.c` (and `SECURITY.md`) suggested replacing `s_level_keys[]` in a controlled build; a
  production build made that way cannot start through the generated init. Use `uds_security_algo_set_level_key()`
  or a derivation callback. Comments and documents only.

- **A development build without an RNG callback says so at boot** (#674). `uds_generated_init()` logs one
  `[P1-SEC] ... LFSR seed fallback active` warning on Zephyr when no callback is registered, so six examples that
  were silent now say it (`basic_ecu`, `basic_ecu_doip`, `basic_ecu_cda_demo`, `dual_transport_ecu`,
  `motor_controller_ecu`, `vehicle_state_ecu`). The six that logged it from `main.c` no longer do, so each build has
  one line. A project that generates its own `uds_init.c` gets it by re-running codegen with the updated templates.

- **A production build that takes its keys at run time compiles** (#673). `SEC-KEY-GATE-01` fired on every
  production build, so setting `CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=n` never produced an image. With
  `CONFIG_EDS_KEYS_APP` or `CONFIG_EDS_KEYS_OTP` the `#error` no longer fires and the runtime guard (generated
  Step 7.1, unchanged) refuses to start while a key is still a placeholder or no RNG callback is registered. With
  `CONFIG_EDS_KEYS_PLACEHOLDER`, and on builds without the key-source choice, it still fires. Host probes for all
  three in `build_tests.sh`.

- **A production build that offloads key derivation to an HSM starts.** Fixes #686. Step 7.1 asked for
  `set_level_key()` even with a callback registered through `uds_security_algo_set_derive_cb()`, which replaces
  AES-CMAC for every level. `uds_security_algo_keys_are_placeholder()` now answers "would a placeholder key be
  used" and returns false while such a callback is registered. New key source `CONFIG_EDS_KEYS_HSM` (on FreeRTOS a
  compile definition of the same name): `SEC-KEY-GATE-01` accepts it like `_APP` and `_OTP`, no level keys are
  installed and `eds_app_get_level_key()` is not needed. Without a callback the production start-up still refuses.
  The lock that follows a refused key (#56) is now `uds_security_algo_lock()` and does not count as a callback, so
  that start-up still refuses too; it replaces the unreleased `eds_keys_deny_all_derive()`. Host tests, build-gate
  probes and a run of the generated init in both cases (`tests/probe_step71_hsm.c`). Not run with a real HSM.

- **Table-of-contents and cross-document links** (EDS#702). `docs/INTEGRATION_GUIDE.md` used `{#id}` heading
  anchors, which GitHub prints as text and does not turn into link targets. Links now use GitHub's own heading
  slugs ("Response pending" became a heading so it has one); two other broken anchors, in `README.md` and
  `docs/Safety_Model.md`, are fixed too. Bookmarks to the old ids did not work on GitHub. CI now checks every
  heading link between the repository's Markdown files (`scripts/verify_doc_anchors.py`).

- **`SECURITY.md` supported versions** (EDS#701). The table listed 1.11.x as supported for critical fixes and
  everything below 1.31 as unsupported. The policy is now stated once: only the current minor release receives
  security fixes; for anything older, upgrade.

- **MCUboot builds for `safeboot_ecu` on `nucleo_h743zi`** (EDS#690). Its overlay had no `boot_partition`, so README
  step 1 failed (`undefined node label 'boot_partition'`) and the application linked at 0x0, where MCUboot belongs.
  It now has the `nucleo_h753zi` table: MCUboot 256 KB, two 768 KB slots (512 KB largest install), NVM 256 KB. An
  application previously flashed at 0x0 on that board has to be reflashed with MCUboot and a signed image. CI now
  builds MCUboot with both board overlays. Built only; not run on a NUCLEO-H743ZI2.

- **safeboot READMEs and first-start notes** (EDS#710, EDS#709). A refused older image logs
  `Image 0 in slot 1 erased due to downgrade prevention`, not `insufficient version`, and MCUboot refuses a lower
  version (an equal one is not refused). `safeboot_freertos_ecu`'s README records the 2026-12-04 bench run on a
  NUCLEO-H753ZI (MCUboot steps 0 to 4) and what it did not cover (the UDS download path, a NUCLEO-H743ZI2). Three
  READMEs say that the first start after a full erase on the NUCLEO-H753ZI can take about 14 s. Documentation only.

- **Two status codes had the value 0x69** (EDS#711). `UDS_STATUS_ERR_AUTH_PROVIDER_ABSENT` is now 0x73;
  `UDS_STATUS_ERR_NOT_SUPPORTED` keeps 0x69. Neither was in a release. `tests/unit_runnable/test_status_codes.c` makes
  the compiler check that every `uds_status_t` value is distinct and that every enumerator is checked; it does not
  compile on the header as it was.

### EDS-toolchain (Developer and Professional ZIPs)

- **`authentication:` configures SID 0x29 in the generated code** (EDS#52). The templates carry the root key, role OID
  and role-to-level table into `uds_init.c`; without the block the output does not change. The MCP server explains
  0x34 and the 0x29 NRCs, and the VS Code extension (1.6.3) has schema and hover text for the block.
- **A development build without an RNG callback says so at boot** (EDS#674): the generated `uds_init.c` logs one
  `LFSR seed fallback active` warning on Zephyr.
- Step 7.1's generated comments name HSM offload (EDS#686). CI runs the whole test directory, and a skipped test
  fails it unless it is listed with a reason.

### Known

- **FRDM-MCXN947, Zephyr v3.7: net TX buffers leak under DoIP load** (#678, EDS#703), with CAN traffic or without it;
  that the DoIP-only loss has the same cause is likely and not verified. `basic_ecu_doip` and `dual_transport_ecu` set `CONFIG_NET_TC_TX_COUNT=1`; an application of your own
  that uses DoIP on this board should set it too.
- **SID 0x29 needs a hardware RNG.** On the FRDM-MCXN947 with Zephyr v3.7 every challenge is refused with NRC 0x59
  (#670). Certificate validity dates are parsed but not checked.
- **NUCLEO-H753ZI: the first start after a full erase takes about 14 s** (#709).
- **DoIP: a second tester using the connected tester's source address is refused with 0x01**; 0x03 may be the right
  code (#694, to be confirmed against ISO 13400-2).
- Not covered: ReadDTCInformation 0x42 and 0x56 (#145), and per-DTC functional groups.

## [1.32.0] — 2026-11-29

### Changed

- **Security wording rule, with a test** (February security theme). README, `SECURITY.md`, `INSTALL.md`, `docs/` and
  `examples/` no longer present EDS as "secure", "hardened", "tamper-proof", "certified", "21434-compliant" or
  "R155 compliant"; they say what the code does or what was checked. Three lines reworded ("MCUboot secure boot" in
  the README, "in a secure build" in `SECURITY.md`, "Secure OTA" in the safeboot\_ecu README). `SecurityAccess` and
  "security level" are unchanged. `tests/test_no_bare_security_wording.py` fails on the old wordings and on a planted one;
  it takes the ASIL rule's file list, and its `ALLOWED_LINES` give the reason for each kept line. Pairs with the same
  test in EDS-toolchain.

- **One session end, one session-change notification** (#197). A transport's `uds_server_end_session()` no longer
  re-enters DEFAULT when S3 has already ended the session: the application heard of the same end twice
  (`on_session_change` DEFAULT -> DEFAULT on every disconnect after an S3 timeout, and on every disconnect of a
  tester that never left DEFAULT). The resets still run. 10 01 in DEFAULT still notifies, as before.

- **`uds_exec_release()` works on every exit path** (#197). Released before it ran, a request is withdrawn; released
  while it runs, the slot is freed once the executor is done with its buffers, and an ECUReset the request owes is
  still performed. Before, both were ignored, so a producer that timed out or disconnected left an owed reset that
  stopped the executor serving anyone. Buffer rule, now documented in `uds_exec.h`: a posted slot's buffers are the
  executor's until it is done; a producer receives into a buffer of its own meanwhile. `zephyr_wdt.c` arms a
  watchdog that cannot pause under a debugger without that option (Zephyr's counter watchdog, used by the selftest).

- **A diagnostic session belongs to the transport that opened it** (#197). The transport whose request leaves the
  default session owns the session until it returns to DEFAULT (S3 timeout, 10 01, or that transport's disconnect).
  While it is open, requests from another transport get NRC 0x21 (busyRepeatRequest) when physically addressed and
  no response when functionally addressed; they change no state and do not restart S3. A DoIP disconnect ends the
  session only if DoIP opened it: before, a DoIP tester dropping its connection ended a CAN tester's extended or
  programming session too. New API: `uds_server_process_request_src()` names the source (`uds_server_process_request()`
  and `_ex()` are source 0, CAN; the DoIP server uses `EDS_DOIP_UDS_SRC`, default 1), and `uds_server_end_session()`
  is now the one return to DEFAULT that S3, 10 01 and the DoIP disconnect share. A session the application opened
  itself (`uds_session_transition()`) has no owner and serves every transport, as before. Single-transport builds
  behave as before and need no source change; code that allocates `uds_server_ctx_t` must be rebuilt (two fields
  appended after `pending`; `cfg` does not move, and a `_Static_assert` now holds it in place). No example needs
  regenerating. The executor that serializes the two transports follows in later #197 changes. MISRA:
  `uds_server_process_request` joins DEV-ACCS-02 (Rule 8.7, documented API; 39 functions, still 43 records).

### Added

- **A diagnostic executor: CAN and DoIP can run on one ECU (#197).** One thread owns the UDS server, and each
  transport submits its requests to it instead of calling `uds_server_process_request()` from its own thread. Zephyr
  and FreeRTOS bindings (`zephyr_exec.h`, `freertos_exec.h`), `eds_doip_set_executor()` for DoIP, and
  `examples/dual_transport_ecu`, the reference for CAN (classic or FD) and DoIP together. The per-change entries
  below (J1 to J7, #664) give the details. Verified on the host under ThreadSanitizer (`tests/concurrency/`) and on
  native\_sim in CI with both testers at once, and run on a FRDM-MCXN947 (NXP's industrial line, not automotive
  silicon; Zephyr v3.7.0): a CAN and a DoIP tester on one ECU, session ownership 10 of 10, CAN FD, and a 30 minute
  soak that passed once, after the TX buffer fix in Fixed (#669). Before that fix the soak failed three runs out of three.
  A passing soak is weak evidence for the race itself; the host tests are the evidence for that. Record:
  `campaigns/2026-11-29-j9-dual-transport-bench-results.md` in xaloqi-knowledge. Guidance:
  `docs/threading_guide.md` "Dual-Transport Concurrency", `docs/INTEGRATION_GUIDE.md` §5b.

- **`examples/dual_transport_ecu`: CAN and DoIP on one ECU** (#197). Both transports are producers of the
  diagnostic executor. The CAN producer (`src/can_producer.c`) runs every 1 ms above the executor and never waits:
  it drains RX (#558), ticks ISO-TP, posts each reassembled request, and answers a second request 7F sid 21 itself
  while its first is posted, without touching the posted buffers. Classic CAN, or CAN FD with `fd.conf`. Builds for
  native\_sim (SocketCAN and TAP), FRDM-MCXN947 (the #648 MTU) and NUCLEO-H753ZI. `transport: both` in the YAML;
  codegen emits no executor wiring (#357), so no other example changes. `scripts/smoke_dual_transport_ecu.py` runs
  a CAN and a DoIP tester at once on native\_sim in CI: session ownership, a request mix from both testers that
  competes for the session (every physical request answered or 7F sid 21, no transport's session ended by the other,
  DoIP connect/disconnect churn while CAN owns a session), the round trip's p99 under `P2server_max`, and the
  server's `request_count`, read from the ECU's reset log, equal to the requests sent. The native\_sim build sets
  `CONFIG_ETH_NATIVE_POSIX_RX_TIMEOUT=1` (the TAP driver's 50 ms poll would otherwise be in every DoIP round trip).
  `--attach` runs the same script against a board (SocketCAN and Ethernet, the console for the counters and the
  resets), with `--soak MINUTES` and a `--histogram` CSV for the bench. `uds_exec_push_frame()` now says whether a frame is a
  periodic message (UUDT on CAN) or a job's frame. Tests: C2 (`tests/concurrency/tsan_c2_dual_transport.c`, the
  example's two producers under ThreadSanitizer) replaces the XFAIL C2 of #657, and
  `tests/concurrency/tsan_can_producer.c` checks the CAN producer's buffer and release rules.

- **DoIP runs on the diagnostic executor: `eds_doip_set_executor()`** (#197). The DoIP thread becomes a producer: it
  posts each diagnostic request (`uds_exec_submit()`) and waits for its answer, and the pending job, the ECUReset,
  the disconnect's end of session and the discovery VIN read all run on the executor. No UDS server, session or
  security call is left on the DoIP thread; `scripts/verify_doip_exec_path.py` checks that in CI. While another
  producer's job step runs, a DoIP request gets 7F sid 21 at once. The DoIP thread waits at most
  `DOIP_EXEC_WAIT_MS` (10 s) for the executor, then releases the request and closes the connection. After a
  failed response send, an ECUReset the request owes is still performed (the request ran). `basic_ecu_doip` and
  `basic_ecu_doip_freertos` use it, and give the executor their reset; the executor's interim `zephyr_exec_lend()`
  and `freertos_exec_lend()` helpers are gone (never released). New in `core/uds_exec.h`: `uds_exec_disconnect()`
  (the executor drops a gone producer's job and any frame routed to it) and `uds_exec_job_pending()`; a job step
  with nothing to send now waits for the next 1 ms tick instead of spinning the executor. Bindings:
  `zephyr_exec_wait_event()`, `freertos_exec_wait_event()`. The executor's stack grows to 4096 bytes on both
  (1024 before), the size of the CAN diag task's, since every dispatch now runs on it: RAM +3 KB per board. Test: `tests/concurrency/tsan_doip_exec_states.c`, a
  DoIP disconnect with its request posted, running, done, owing a reset and mid-job, each followed by a CAN request
  that must be answered.

- **The FreeRTOS binding of the diagnostic executor, and `basic_ecu_doip_freertos` runs on it** (#197).
  `platform/freertos/freertos_exec.c`: a static task, woken by a task notification (`xTaskNotify`, `eSetBits`) or
  every tick (no software timer needed), completion back to the waiting producer as one notification bit per slot,
  `taskENTER_CRITICAL()` as the critical section. No queue, no mutex and no new generic primitive. The example drops
  its tick task and its session/security lock pair. Static RAM +5.2 KB (the executor's
  4 KB response mailbox, and its stack and TCB, now static); the 48 KB FreeRTOS heap no longer holds the tick task,
  about 1.1 KB more free there. Stack high-water mark on QEMU (Cortex-M4), after the selftest: executor 224 of
  1024 bytes used, the tick task 148. Test: `-DDIAG_DOIP_SELFTEST=SESSION_END` with the real lwIP, an
  in-firmware DoIP client on lwIP's loopback interface, run under QEMU in the `freertos-examples` CI job: one
  `on_session_change` for an S3 expiry and a disconnect forced to meet at the S3 reset (2 before the #197 fix).

- **The Zephyr binding of the diagnostic executor, and `basic_ecu_doip` runs on it** (#197).
  `platform/zephyr/zephyr_exec.c`: a dedicated thread, woken by one `k_sem` (producers and a 1 ms `k_timer`), one
  `k_sem` per producer slot for completion, a `k_spinlock` critical section, and an `after_pass` hook on the
  executor thread. `basic_ecu_doip` drops its UDS tick task and its session/security lock pair: the executor runs
  the 1 ms ticks, and its loop now feeds the watchdog (#399 supervision unchanged: still only while the DoIP server
  checks in). 0x2A over DoIP now
  answers NRC 0x22 (no periodic TX on DoIP yet, #546). RAM +4.3 KB on each board, the executor's response mailbox
  (one 4 KB message buffer); the thread stack stays 1024 bytes. `core/uds_exec.c` joins
  `cmake/eds_service_sources.cmake` and the integration harness. Tests: `basic_ecu_doip -DDIAG_DOIP_SELFTEST=...`
  on native_sim, an in-process DoIP client with a counter watchdog, in the `doip-integration` CI job: one
  `on_session_change` for an S3 expiry and a disconnect forced to meet at the S3 reset (2 before), and a hung call
  on the executor trips the watchdog. Those test builds turn the race-point hook on with `EDS_RACE_POINTS`, never
  `UNIT_TEST`, which stays host-only; `scripts/verify_no_test_hooks.py` now fails a production build with
  `EDS_RACE_POINTS` and any firmware build file that defines `UNIT_TEST`.

- **The diagnostic executor's core, `core/uds_exec.c`** (#197). One thread owns the UDS server; each transport (a
  producer) posts its request into its own slot (no copy, one request in flight) and takes the response when the
  slot is done. The executor runs elapsed 1 ms ticks, serves posted slots round-robin, drives a response-pending
  job and routes its frames to the source that started it, routes each periodic message to the source that
  subscribed it, and performs an ECUReset only after its source has sent the response. While another producer's job
  runs a step, a physical request is answered NRC 0x21 by its own producer at once and a functional one is dropped;
  the same holds for a producer whose previous request is still in flight. `uds_exec_call()` runs a function on the
  executor (a disconnect's end of session, say). RTOS-free: waking, completion and a short critical section are
  function pointers; the Zephyr and FreeRTOS bindings follow (#197), and no example uses the executor yet. Periodic
  subscriptions now record their request source (`uds_periodic_subscribe_src()`, `uds_periodic_pop_due_src()`), and
  0x2A from a source that cannot send periodic messages gets NRC 0x22 (`uds_periodic_set_tx_src_mask()`; default:
  every source can, so builds without the executor are unchanged). Tests: 12 unit tests, two of which run every
  order of two producers' requests, a clock tick and executor passes (60 and 30 orders); a new ThreadSanitizer
  scenario, C2's two producers through the executor: 0 races, `request_count` 40 000 of 40 000 (C2 itself stays an
  expected failure for the lock-based path). MISRA: the nine `uds_exec_*` functions join DEV-ACCS-02 (Rule 8.7,
  API called from the platform bindings; 48 functions, still 43 records).

- **A ThreadSanitizer CI job for two-thread races** (#197, first step). The new `concurrency-tsan` job builds the host
  tests in `tests/concurrency/` with `-fsanitize=thread` and real threads on every PR, which native_sim cannot do. Two
  new scenarios: a CAN and a DoIP producer on one lock (passes: no race, `request_count` = 40 000) and on separate
  locks (the #197 race, an expected failure: every run must still show races and lost `request_count` updates, or the
  job fails). The job also fails if any `tsan_*.c` test did not run. `core/eds_race_point.h` adds
  `EDS_RACE_POINT(id)`, a hook for forcing a thread switch in tests; it is empty unless `UNIT_TEST` is defined, and
  `scripts/verify_no_test_hooks.py` now checks that. No firmware behaviour change.

### Deprecated

- **`eds_doip_set_lock_callbacks()`**: use `eds_doip_set_executor()` (#197). A call now warns at build time (GCC,
  Clang). During this release a production build accepts either; the next minor release removes it.

### Fixed

- **`dual_transport_ecu` on the FRDM-MCXN947 no longer runs out of net TX buffers under CAN and DoIP load** (#669).
  With both transports busy at once, Zephyr v3.7.0 lost one TX data buffer per about 10 000 requests; after about
  250 soak rounds the pool of 36 was empty and a DoIP answer was queued but never sent (the tester timed out). The
  board's `frdm_mcxn947.conf` for the example now sets `CONFIG_NET_TC_TX_COUNT=1`, so the stack transmits from its
  own thread (about 1.4 KB RAM). Cause (#678): on Zephyr v3.7 the Ethernet L2 strips its header after the driver's send
  while the nxp_enet_qos driver's TX-complete handler also releases it; Zephyr 4.1/4.3 removed both (21b71224ac2,
  5945a3fcd1e), v3.7.2 still has the defect. Drop the setting when moving to a Zephyr that has both.

- **A DoIP disconnect no longer aborts a pending job another transport started** (#664, #197). In a session no
  request opened (DEFAULT, nobody owns it), a DoIP tester dropping its connection ran the end-of-session resets for
  that source, which include aborting the pending job: a deferred routine a CAN tester had started was cut off. The
  server now records which source deferred the job (`pending_src`, appended after `session_owner`) and
  `uds_server_end_session()` aborts the job only for that source. A job the disconnecting source started is still
  aborted, on the executor path (`uds_exec_disconnect()`) and on the deprecated lock path. S3 expiry still aborts any
  job. Tests: `test_foreign_disconnect_in_unowned_session_leaves_job` (red on main) and
  `test_own_disconnect_end_session_aborts_own_job`. `uds_server_ctx_t` grows by one byte: code that allocates it must
  be rebuilt.

- **FRDM-MCXN947 DoIP: TCP segments now fit the 1512 bytes the ENET QoS driver can receive** (#648). Zephyr v3.7.0's
  driver drops any received frame over 1512 bytes without a log line, and a tester's full-size TCP segment is 1514, so
  a TCP segment carrying more than 1460 bytes (e.g. a large `0x36` block) would be dropped and retransmitted until the
  connection gave up. The `basic_ecu_doip` FRDM conf sets
  the new `CONFIG_EDS_DOIP_EXAMPLE_NET_IF_MTU=1498` (default 0 = unchanged); `main()` passes it to `net_if_set_mtu()`
  before the server starts, Zephyr advertises MSS 1458, and 1458 + 40 + 14 = 1512. Other boards are unchanged. Known
  limit: ICMP and UDP datagrams over 1512 bytes on the wire (`ping -s 1471` and up) are still dropped on this board.
  Bench (FRDM-MCXN947 700-90818 A1, Zephyr v3.7.0, 2026-11-27): a 1601-byte DoIP request is not answered on the v1.31.0
  image (`mss:1460`, retransmitted) and is answered with this change (`mss:1458`); Pro campaign 8/8 before and after a
  reset and `ping -s 1400` 100/100. Not tested: a real `0x36` (this image has no flash-download path). Record:
  `campaigns/2026-11-22-frdm-mcxn947-bench-results.md` in xaloqi-knowledge.

- **`sensor_ecu` builds for the FRDM-MCXN947 on Zephyr v3.7.0** (#645). The board's devicetree enables the LPCMP
  comparator, and v3.7.0's `mcux_lpcmp` driver does not compile with `CONFIG_ASSERT=y` (`'val' undeclared`, upstream).
  `examples/sensor_ecu/boards/frdm_mcxn947/frdm_mcxn947_sensor.overlay` disables the node; the example does not read it.
  Fail-first: without the overlay the build stops in `mcux_lpcmp.c:276`; with it the build passes on v3.7.0 and v4.4.1,
  and `verify_hw_nvm_wiring.py` passes. CI now builds `sensor_ecu` for the board (job `Zephyr Build — frdm_mcxn947`).
  Compile-checked only: `sensor_ecu` is not in the bench checklist and was not run on the board.

### Documentation

- **0x2F and an application safe state** (#650). `docs/INTEGRATION_GUIDE.md` and the assumptions table in
  `docs/Safety_Model.md` §10 now say what the code does: `io_control_cb` runs for all four
  `inputOutputControlParameter` values, so it can refuse `returnControlToECU` and `resetToDefault` as well as
  `shortTermAdjustment` (NRC 0x22), and EDS does not call it when a session ends, so the application ends tester
  control itself (`uds_session_register_change_cb()`). No behaviour change. The callback-on-session-end gap is #654.

### Migration

- **DoIP-only builds:** replace the UDS tick task and the lock pair with the executor: `zephyr_exec_start()` or
  `freertos_exec_start()` with DoIP's `EDS_DOIP_UDS_SRC` as the one producer, then `eds_doip_set_executor()`
  (`examples/basic_ecu_doip` and `basic_ecu_doip_freertos` show it). Budget about 3 KB more RAM than the old tick
  task's stack for the executor's 4096-byte stack, plus its 4 KB response mailbox. `eds_doip_set_lock_callbacks()`
  still works this release (a production build accepts it or an executor) and warns at build time.
- **CAN + DoIP builds:** do not call the server from both threads. Follow `examples/dual_transport_ecu`: start the
  executor, make CAN a producer (`uds_exec_submit()`, never blocking), set `transport: both`. Codegen emits no
  executor wiring (#357), so `main.c` does it.
- **CAN-only builds:** no change.
- **Anything that allocates `uds_server_ctx_t`** must be rebuilt (three fields appended after `pending`).
- **Behaviour you may notice:** while one transport holds a diagnostic session, the other's physical requests get
  NRC 0x21; an ECUReset whose response failed to send is still performed on the executor path (the lock path
  skips it, #434).

### EDS-toolchain (Developer and Professional ZIPs)

- **A new example regenerates and is checked like the rest** (EDS-toolchain#294): the public `dual_transport_ecu`
  joins the freshness test and `tools/regen_examples.py --public`, so a template change that leaves its `generated/`
  stale fails CI.
- **The host harness's safeboot stubs report the ECU's real session in DID 0xF186** (EDS-toolchain#290, #293). They
  returned Default whatever session the harness ECU was in; a test now reads F186 in Default, after `10 03` and after
  `10 01`.
- **The simulator fidelity check treats a late answer as a timeout, not a difference** (EDS-toolchain#291, #293): a slow
  runner no longer prints a run of false "unexplained" differences. A run with any timeout fails with its own exit code
  (3); no retry. Compared counts and gate 6d's floors are unchanged.
- **Security wording rule, with a test** (EDS-toolchain#295): the same guard as EDS's, on the toolchain's templates,
  GUI, extension, README and examples.

### Known

- **FRDM-MCXN947, Zephyr v3.7: a leak of net TX buffers under CAN and DoIP load** (#678). The Ethernet L2 strips its
  header after the nxp\_enet\_qos driver's send, while the driver's TX-complete handler also releases it; the pool
  drains by about one buffer per 10 000 requests when both transports are busy. Zephyr fixed it upstream
  (21b71224ac2 and 5945a3fcd1e); they are not on the v3.7 branch, a backport is requested
  (zephyrproject-rtos/zephyr#127534), and v3.7.2 still leaks. `dual_transport_ecu` works around it with
  `CONFIG_NET_TC_TX_COUNT=1` (#677); an application of your own that runs CAN and DoIP on this board should set it too.
  Zephyr 4.5 did not leak in the bench. DoIP alone did not leak; CAN alone was not measured.
- **FRDM-MCXN947: ICMP and UDP datagrams over 1512 bytes on the wire are still dropped** (#648). `ping -s 1471` and up;
  DoIP's TCP segments now fit.
- Not covered: ReadDTCInformation 0x42 and 0x56 (#145), and per-DTC functional groups.

## [1.31.0] — 2026-11-27

### Changed

- **A production build no longer exports the 12 accessors that only tests call** (#599). `isotp_reset`,
  `uds_safety_reset_counters`, `uds_safety_check_service_in_session`, `uds_security_algo_get_sequence`,
  `uds_security_algo_derive_key`, `uds_server_get_counters`, `uds_server_pending_active`, `uds_session_is_default` and
  `uds_session_stats_init/_on_change/_record_security/_get` are declared and defined only under `EDS_TEST_HOOKS`.
  `build_tests.sh`, `build_harness.sh`, `tests/CMakeLists.txt` and the TSan script define it; no Kconfig symbol does,
  and it is separate from `UNIT_TEST`. Of these, `uds_security_algo_derive_key` returns the valid key for any seed at
  any level, so code that could call it minted keys without the 0x27 handshake, its attempt counter and its lockout.
  Rule 8.7 deviation record DEV-ACCS-03 is deleted (the MISRA gate stays at 0 open). **Integration change:** an
  application that calls one of these must define `EDS_TEST_HOOKS` itself; none is documented for it. Fail-first:
  `scripts/verify_no_test_hooks.py` finds all 12 exported and declared on `main` and none after, and still finds all 12
  with the macro (CI job `unit-tests`). Not decided here: `uds_safety_check_service_in_session` and the session
  statistics have no production caller (see #599).

- **`canfd_ecu`, `sensor_ecu`, `bms_ecu` and `motor_controller_ecu` get an NVM partition on hardware** (#643). On a board
  they called `nvm_store_init(NULL)`, which the NVS backend rejects, so the boot log said `NVM store init failed` and the
  DTC mirror and the SecurityAccess counters lived in RAM. They now call `eds_nvm_init_diag_nvs()`
  (`platform/zephyr/eds_nvm_diag_nvs.c`), which opens the board overlay's `diag_nvs` partition;
  `cmake/eds_nvm_backend.cmake` links the append backend on NUCLEO-H743ZI/H753ZI and FRDM-MCXN947 (where NVS cannot
  mount, #504, #640) and NVS elsewhere, as `basic_ecu` does. native_sim keeps the RAM mock; MR-CANHUBK3 on Zephyr 3.7.0
  keeps no partition (no flash driver there). Fail-first: `scripts/verify_hw_nvm_wiring.py` fails on all four built from
  `main` and passes after; `ci.yml` builds them for NUCLEO-H743ZI and FRDM-MCXN947 and runs it. Built for NUCLEO-H743ZI,
  NUCLEO-H753ZI and FRDM-MCXN947 on Zephyr 3.7.0 and for FRDM-MCXN947 and MR-CANHUBK3 on 4.4.1; `sensor_ecu` does not
  build for the FRDM board on 3.7.0 (#645, upstream). **Not run on hardware.**

- **`basic_ecu_doip` uses real flash on the NUCLEO-H753ZI and the FRDM-MCXN947** (#408). The DTC mirror and the
  SecurityAccess counters go to the board's `diag_nvs` partition (append backend) and survive a reset. The watchdog is
  now armed before the store opens, so the backend can feed it across a 128 KB bank erase. The NUCLEO-H753ZI build takes
  `boards/nucleo_h753zi/nucleo_h753zi.overlay` as `DTC_OVERLAY_FILE` for the partition table; the FRDM-MCXN947 has a new
  `frdm_mcxn947_doip.conf` for its on-board Ethernet. `-DDIAG_USE_MOCK_NVM=ON` keeps the RAM mock on any board, and
  native_sim still uses it. The weekly job's `basic_ecu_doip_nucleo_h753zi_nvs` row built NVS with a NULL config; it is
  now `..._flash`, the real configuration. Hardware (FRDM-MCXN947, 2026-11-23, KB#413/#414): the store mounts on an
  erased partition with no reset loop, the DoIP Pro campaign passes 8/8 before and after a reset, and the SecurityAccess
  attempt counter survives the reset pin. **Not run on hardware:** the NUCLEO-H753ZI build, and a DTC read back after a
  reset in this example (the DTC mirror over a reset was shown on `robot_joint_dtc`, #632). The FRDM-MCXN947 DoIP build
  uses Zephyr's test random generator for TCP sequence numbers (v3.7.0 has no devicetree node for the board's TRNG): fine
  on a bench link, not for production. SecurityAccess seeds do not come from it.

- **The weekly Zephyr job also builds against Zephyr v4.5.0** (the latest release; policy: "current stable"). The
  workflow runs one leg per ref (`main`, `v4.5.0`), each with its own concurrency group, log artifact and tracking
  issue ("EDS breaks against Zephyr <ref>"); every row of `builds.tsv` is built on both. A manual run with no
  `zephyr_rev` runs both legs. `ci.yml` stays the gate on Zephyr 3.7.

- **README board rows from the FRDM-MCXN947 bench** (taken over from #642). Where cells passed on 2026-11-22 (board
  700-90818 A1, v1.30.0, Zephyr v3.7.0): `basic_ecu` (UDS and ISO-TP conformance vectors, 4000-byte burst, P2 timing
  over CAN at 500 kbit/s), `basic_ecu_doip` (Pro campaign 8/8 over DoIP; on 11-22 a bench build with mock NVM, rerun on real
  flash on 11-23, see the #408 entry) and `canfd_ecu` (one CAN FD frame with BRS). The `basic_ecu` row says DTCs survive an ECU reset on the
  board: the DTC persistence cells passed there on 2026-11-23 (KB#412). NXP MCX is described as industrial.

### Added

- **CAN FD overlay for the FRDM-MCXN947** (#642). `examples/canfd_ecu/boards/frdm_mcxn947/frdm_mcxn947_canfd.overlay`
  sets FlexCAN0 to 500 kbit/s and 2 Mbit/s with BRS. Zephyr v3.7.0 declares the node as the classic `nxp,flexcan`; the
  overlay declares `nxp,flexcan-fd`, which Zephyr v4.4.0 and later declare themselves. It builds on both (CI builds it on
  v3.7.0). Hardware evidence: one 24-byte CAN FD frame with BRS received on 2026-11-22; the multi-frame FD cases have not
  run on a board. The `canfd_ecu` README says so, and uses the current property name `bitrate-data`.

### Fixed

- **The FRDM-MCXN947 DoIP build no longer panics on received frames longer than 128 bytes** (#647). Zephyr v3.7.0's
  ENET QoS driver puts each received frame into one network buffer of `CONFIG_NET_BUF_DATA_SIZE` bytes (default 128)
  while its DMA takes frames up to 1512 bytes, so a DHCP offer, a 1000-byte ping or an 81-byte UDS request over DoIP
  tripped `net_buf_simple_tailroom` in the `ENETQOS_RX` thread and reset the board (with asserts off it would write
  past the buffer). `frdm_mcxn947_doip.conf` sets 1536 (at least the 1518-byte largest normal frame, 32-byte aligned),
  about 99 KB more RAM (191 KB of 320 KB). Hardware: the panic reproduced on main and is gone with the change (pings of
  1000 and 1400 bytes 100 times, the long request, the DoIP Pro campaign before and after a reset). Frames over 1512
  bytes are still dropped by that driver (#648). The `basic_ecu_doip` README and conf no longer say the FRDM build is
  compile-checked only.

- **A confirmed DTC reaches NVM within a bounded delay** (#632). A DTC confirmed through `dtc_database_set_status()` used to reach
  NVM only at a controlled reset (0x11) or a 0x14, so a power cut, a watchdog reset or the reset pin lost it. A change
  of ConfirmedDTC or TestFailedSinceLastClear now marks the DTC mirror dirty, and `uds_server_tick_1ms()` writes it
  within `DTC_MIRROR_FLUSH_INTERVAL_MS` (default 1000 ms), at most once per interval. The write runs on the thread
  that ticks the server, never in the caller. No integration change and no NVM format change. `config/dtc_mirror.h`
  states what is guaranteed. `scripts/smoke_permanent_dtc.py --kill` kills the ECU instead of resetting it, and the
  robot bench CI job runs it. Hardware: on the FRDM-MCXN947 (2026-11-23) a confirmed DTC was lost over the reset pin
  without this change and kept with it; the 1 s bound itself was not measured there.

- **NVM works on the FRDM-MCXN947: the append backend replaces NVS there** (#640). The MCX N947 internal flash has a
  128-byte write block in Zephyr v3.7.0's devicetree (v4.4.1 declares 16 for it; the MCXN236 still 128) and Zephyr NVS
  accepts 32 at most, so `nvs_mount()` failed (`Unsupported write block size`):
  no NVM at all on the board, 0x14 answered NRC 0x22, and a confirmed DTC was lost even over `11 01`. `basic_ecu` and
  `basic_ecu_cda_demo` now link `nvm_store_append.c` on `frdm_mcxn947`, on the same `diag_nvs` partition (two 128 KB
  banks). The backend itself now handles a write block above 32 bytes (up to 128): the bank header slot and the first
  record are padded to the write block, and the record scratch buffers hold a padded record (a full 512-byte record is
  640 bytes with a 128-byte block, 520 before). `nvm_store_init()` refuses a larger block or a bank that is not whole
  blocks. The on-flash format is unchanged where the block is 32 bytes or less, so STM32H7 stores still mount.
  `robot_joint_controller_ecu` on hardware used `storage_partition`, which on this board is the external QSPI NOR, not
  `diag_nvs`; it now uses `diag_nvs`, and takes `-DDIAG_NVM_BACKEND_APPEND=ON` on native_sim. The FRDM overlay and conf
  and the `basic_ecu` CMake comment no longer say NVS works there. Fail-first: the permanent-DTC smoke on a flash
  simulator with a 128-byte write block (new `native_sim_bench_nvs_wb128.overlay`, new steps in the
  `example-robot-permanent-dtc` job) fails at 14 FF FF FF on NVS and passes on the append backend; host tests TC-009 to
  TC-011 (the mock now rejects writes that are not whole write blocks, as flash drivers do).
  Hardware (FRDM-MCXN947, 2026-11-23, KB#412): the rerun passed. `basic_ecu` mounts the append backend with no
  `fs_nvs` error, 0x14 answers OK (TestLab `core_validation` 8/8, first run 7/8), and a confirmed DTC is restored after `11 01`.

- **`e2e_isotp_burst.py` waits and retries when the transmit queue is full** (#641). On a CANable run by `slcand`, `can0`
  has a 10-frame queue and the 4000-byte request is about 570 back-to-back frames, so round 1 died on the tester with
  `No buffer space available`; the ECU was not involved. The script retries a refused frame (ENOBUFS) for up to 2 s, and
  its usage text names `sudo ip link set can0 txqueuelen 1000`, with which the FRDM-MCXN947 bench passed 5/5. New
  `tests/test_e2e_isotp_burst_enobufs.py`, which fails on the old script.

- **DoIP disconnect resets the UDS state under the lock** (#635). On a dropped connection, `doip_server.c` returned the
  session to DEFAULT, reset SecurityAccess and comm control, and aborted a pending job and a transfer without the
  EDS#353 lock callbacks, while the UDS tick task changes the same state under them. It now takes the lock like every
  other UDS call in the file. New host ThreadSanitizer test `tests/concurrency/` (`run_tsan.sh`, not in CI yet) drives
  the real server loop against the tick thread: 7–8 races per run before, none after.

- **`safeboot_ecu` and `safeboot_freertos_ecu` report the active session in DID 0xF186** (#636). F186 was a
  generated stub that always read `0x00`, while the READMEs said `0x01`. The YAML now declares it `source: app`, and
  each example's `main.c` reads `uds_session_get_active()`. `tests/test_f186_reports_session.py` fails if any example
  declares F186 as a stub again. The stack does not serve F186 itself yet.

- **0x19 0x14 reports the fault detection counter it filtered on** (#637). The handler read the counter twice through
  the pointer `dtc_database_find()` returns, after the DTC lock was released, so a monitor thread changing it in
  between could put a counter outside 1..126 in the response. It now takes one copy under the lock with the new
  `dtc_database_get_entry()`. Host ThreadSanitizer test `tests/concurrency/tsan_dtc_fdc_snapshot.c`: a race on every
  run before, none after.

- **MR-CANHUBK3 (S32K344) flash map follows Zephyr's MCUboot variant** (#627). `boards/mr_canhubk3/mr_canhubk3.overlay`
  now uses the offsets and node labels of Zephyr's `mr_canhubk3_s32k344_mcuboot.dts` (v4.4.0 and later): boot header,
  pad, MCUboot, two 1920 KiB slots, with `diag_nvs` (72 KiB) in the free tail. A plain build and an MCUboot build share
  one map. The overlay's note that the S32K3 boot header has to be prepended by hand is removed: Zephyr's
  `soc/nxp/s32/s32k3/soc.c` emits it, and CI now checks it in the image. On Zephyr 4.4 and later, `basic_ecu` uses the
  real NVS backend on this board (the internal-flash driver exists there; v3.7.0 has none). `safeboot_ecu` builds with
  sysbuild and MCUboot (swap-using-move) on `mr_canhubk3/s32k344/mcuboot`, and `basic_ecu_doip` builds for the board.
  New CI job `zephyr-nxp-s32k-mcuboot` (Zephyr v4.4.1). The DoIP build uses Zephyr's test random generator for TCP,
  because the S32K344 has no Zephyr entropy driver; its board conf says not for production. All compile-verified only;
  nothing has run on the board.

- **FRDM-MCXN947 overlay builds on Zephyr 4.4 and later** (#628): it keeps the `slot1_partition` label that the board's
  chosen node now references. The weekly Zephyr-main job gains rows for `frdm_mcxn947` and `mr_canhubk3` (including a
  sysbuild row), and fetches `hal_nxp`.

- **FRDM-MCXN947 and MR-CANHUBK3 run CAN at the documented 500 kbit/s** (#631). Their overlays set no `bitrate`, so
  the controller fell back to Zephyr's `CONFIG_CAN_DEFAULT_BITRATE` (125 kbit/s), the defect #309 fixed on the NUCLEO.

- **`ardep_ecu` builds for the `ardep` board** (#629). `boards/ardep/ardep.conf` no longer sets `CAN_STM32FD`, a symbol
  no Zephyr since v3.7.0 defines; the two guides that recommended it are corrected. New CI job `zephyr-ardep` builds the
  example in ARDEP's own workspace (pinned commit, Zephyr v4.4.0). Compile-verified only.

### EDS-toolchain (Developer and Professional ZIPs)

- **The GUI shows each DTC's severity as the ECU reports it** (EDS-toolchain#262, #288). The CAN bridge took severity
  and description from a hard-coded two-entry catalog, so `basic_ecu`'s DTCs showed the reverse of their configured
  severities and every other ECU's DTCs showed "Unknown DTC". Severity is now read per DTC from the ECU
  ("Severity unknown" when it does not answer); **descriptions need your config**: start the GUI with
  `start-can.sh --config <diagnostics_config.yaml>` or set `EDS_DIAG_CONFIG` (EDS-toolchain#289), otherwise they show
  as "Unknown DTC" and the script says so.
- **The host harness builds every example** (EDS-toolchain#273, #287, #289). `safeboot_ecu`, `safeboot_freertos_ecu`
  and `vehicle_state_ecu` link with their own stand-ins, and a test in CI links every example so the next one that
  loses its stand-in fails there.
- **The toolchain's `safeboot` examples follow the public repo** (EDS-toolchain#286): DID 0xF186 is `source: app`.

### Known

- **FRDM-MCXN947 DoIP drops received frames longer than 1512 bytes on Zephyr v3.7.0** (#648). The ENET QoS driver
  discards them; keep DoIP transfers below full-size TCP segments on that board.
- **`sensor_ecu` does not build for the FRDM-MCXN947 on Zephyr v3.7.0** (#645, upstream).
- Not covered: ReadDTCInformation 0x42 and 0x56 (#145), and per-DTC functional groups.

## [1.30.0] — 2026-11-21

### Changed

- **`write_range` is enforced by the stack** (Xaloqi/EDS-toolchain#257). A write whose value lies outside a DID's
  `write_range` is answered `7F 2E 31` before the write handler runs, for `source: stub` and `source: app` DIDs alike.
  The check is `uds_safety_check_write_range()` (REQ-SAFE-008), the last part of step 4 of the safety chain: it runs
  after the length and security checks, in `s_did_safe_write()` (the 0x2E path) and in every generated
  `did_safe_write_<name>()`. `did_entry_t` gains `write_range_set`, `write_min` and `write_max` (zero means no range;
  hand-built entries need no change), `did_database_register()` refuses a range on a DID longer than 4 bytes or with
  min above max, and codegen now validates `write_range` itself (`data_length` 1 to 4, min <= max, max fits) and
  accepts it on `source: stub` DIDs. Examples regenerated: every write wrapper gains the call, and `bms_ecu`'s
  0xD910/0xD911 carry their ranges in the DID table. `docs/Safety_Model.md` describes the step.

  **Migration:** if you declared `write_range` as metadata only, out-of-range writes your handler accepted are now
  refused with NRC 0x31 before it runs. Widen or remove the range if your handler meant to accept them.

- **One DTCFormatIdentifier per ECU** (#602). An ECU that declares `wwh_obd.functional_group` reports
  DTCFormatIdentifier 0x04 (SAE J2012-DA format 04) in 0x01 and 0x07 as well as 0x55, because 0x55 allows no other
  3-byte format and a server reports one format (ISO 14229-1:2026 Table 335). ECUs without the key still report 0x01.

### Added

- **ReadDTCInformation sub-function 0x55, reportWWHOBDDTCWithPermanentStatus** (#602). ISO 14229-1:2026 §11.3.1.15
  recommends 0x55 over 0x15 for new permanent-DTC implementations. Declare the ECU's FunctionalGroupIdentifier with
  `wwh_obd: { functional_group: "0x33" }` (`"0x00"` to `"0xFE"`); `uds_generated_init()` passes it to the new
  `dtc_database_set_functional_group()`. `19 55 <group>` then answers `59 55 <group> <availability mask> 04` followed
  by the DTCs 0x15 reports; any other group is NRC 0x31, a wrong length NRC 0x13. Without the key, 0x55 stays NRC 0x12
  as before. 0x15 is unchanged. One group per ECU; per-DTC groups, 0x42 and 0x56 are not in scope (#145). The
  Wireshark dissector names the 0x19 sub-functions, 0x55 included.

### Fixed

- **The ARDEP guide describes ARDEP's UDS stack correctly** (#624). `docs/ARDEP_UPGRADE_GUIDE.md` compared EDS with
  "two MIT libraries"; ARDEP ships its own Apache-2.0 `lib/uds` (event-driven handlers, ztest per service) on a Zephyr
  wrapper of driftregion/iso14229. The guide is retitled "Xaloqi EDS on ARDEP" and now lists ARDEP's stack and only the
  differences that hold (YAML codegen, generated tests, built-in AES-CMAC, safety documentation, DoIP/CAN FD, FreeRTOS),
  plus services ARDEP has and EDS lacks. Dropped: the MISRA, CI, "None"/"Not stated" and time-estimate claims, the
  `driftregion/iso14229` comparison table, "same security access"/"drop-in" DFU claims (ARDEP's flash tool erases with
  routine 0xFF00 and sends no SecurityAccess; the example uses 0xFF10 and Level 1), and the wrong "ARDEP pins Zephyr
  v3.7.0" (it pins v4.4.0). The same "upgrade from" wording is gone from the example's config and `main.c` comments.
  Evidence unchanged: compile-verified on `native_sim` only, not built for or run on the `ardep` board.
- **ARDEP is described correctly** (#621). `examples/ardep_ecu/README.md` expanded ARDEP as "Automotive Remote
  Digital/Analogue Processing" and called it a zone controller; ARDEP is the Automotive Rapid Development Platform,
  Mercedes-Benz's open-source (Apache-2.0) Zephyr hardware and software platform. The README, `docs/ARDEP_UPGRADE_GUIDE.md`,
  the example's config, `main.c` and overlay comments, `docs/AI_CONTEXT.md` and the README's evidence row now say so
  ("DEvelopment" casing and "ARDEP's primary feature" claims fixed; the example README's 32 DIDs / 8 DTCs corrected to
  the config's 35 / 19). Evidence unchanged: compile-verified on `native_sim` only, not built for or run on the `ardep`
  board.
- **Examples regenerated for the clearer no-harness skip** (Xaloqi/EDS-toolchain#260). Each example's
  `conftest_firmware.py` skips with "the firmware tests need the Professional harness, not in the public repository"
  instead of "Harness build failed". Output of Xaloqi/EDS-toolchain's template.

### EDS-toolchain (Developer and Professional ZIPs)

- **`write_range` is enforced in the generated tests too** (EDS-toolchain#257, #280). testgen adds a write one below
  the minimum and one above the maximum (where they fit `data_length`) expecting `7F 2E 31` to the pytest, firmware and
  CAPL suites; the simulator models the range, so release gate 6d has no known difference left. The VS Code schema,
  hover and validator accept `write_range` on any writable DID with `data_length` 1 to 4.
- **ReadDTCInformation 0x55 in the generated tests and the simulator** (EDS-toolchain#280, Xaloqi/EDS#602): `19 55`
  tests in every DTC suite, the ECU-wide DTCFormatIdentifier in the simulator, and `wwh_obd` in the VS Code schema,
  hover and validator.
- **The configurator keeps what it does not edit** (EDS-toolchain#258, #282, #283, #284). Loading a shipped example
  and exporting dropped DID keys (`source`, `default_value`, `write_range`: 20 `source: app` DIDs of `bms_ecu` became
  stubs), then `routines`, `can` (with `fd`), `ecu`, `safeboot`, `jobs`, imported timing, DTC names and every section it
  has no field for. Unknown keys and sections are now written back unchanged, a panel edit changes only what it edits,
  and `gui/tests/` round-trips all 15 shipped examples. Comments outside the unknown sections are not kept.
- **Templates read `write_range` defensively** (EDS-toolchain#281, #282): a codegen that does not pass the key no
  longer fails under StrictUndefined.
- **Generated firmware tests say why they skip without the Professional harness** (EDS-toolchain#260, #282).
- **CI checks the simulator against the stack on every template or harness change** (EDS-toolchain#263, #282); until
  now only the release gate did, after the tag.
- **Professional ZIP: RTM row REQ-SAFE-008** (EDS-Safety#63). A value outside a DID's `write_range` is refused with
  NRC 0x31 before the write callback runs; EDS-TQA-001 §3.3 and §3.4 describe the codegen rule.

### Not covered

- ReadDTCInformation sub-functions 0x42 and 0x56 (#145), and per-DTC functional groups: one group per ECU.

## [1.29.1] — 2026-11-15

### Added

- **`source: app` on a routine** (#613). As for DIDs: codegen declares `routine_start_<name>()` (and
  `routine_stop_`/`routine_results_` for the sub-functions in `support`) and registers them behind the routine's
  session and security gates, and the application defines them. A missing definition is a link error.

### Fixed

- **The INTEGRATION_GUIDE source list links** (#617). Step 3 omitted `core/uds_periodic.c` and the 0x23, 0x2A, 0x2F and
  0x3D service files, so following it ended in undefined references; it also named `platform/zephyr_flash_ops.c`
  (the file is `platform/zephyr/zephyr_flash_ops.c`). It now lists them, `platform/uds_image_policy.c`, the optional
  MCUboot image-verification sources and the STM32H7 NVM backend. `tests/test_integration_guide_sources.py` fails if
  the guide names a file that does not exist or leaves out a `core/` or `core/uds_services/` source.
- **The generated `requirements_testgen.txt` in every example no longer asks for a licence** (Xaloqi/EDS-toolchain#277).
  It now says `xaloqi-tester` is free (`pip install xaloqi-tester`) and that real CAN and DoIP transports come from
  `xaloqi-tester-pro` in the TestLab ZIP. Regenerated with the fixed template; no other file changes.
- **Regenerating `sensor_ecu`, `sensor_ecu_freertos` or `vehicle_state_ecu` no longer deletes their behaviour**
  (#613). Their live DID and routine handlers were hand edits in `generated/`, marked `[APP HOOK]`, and one codegen
  run replaced them with TODO stubs. They now live in each example's `src/diag_app.c`, and the YAML marks those DIDs
  and routines `source: app`. Behaviour is unchanged: every moved function compiles to the same instructions
  (native_sim and the FreeRTOS Cortex-M4 build), and the harness and generated test verdicts are identical. The
  configure-time `[APP HOOK]` checks in the three `CMakeLists.txt` are gone; `build_harness.sh` compiles an
  example's `src/diag_app.c`.
- **Codegen refuses to overwrite hand-written code** (#613). If a file it would write or prune contains
  `[APP HOOK]`, it exits 1 and names the file, unless `--force` is given. No shipped example trips it.
- **`activate.py` names a TestLab key** (#614). A TestLab key pasted into `tools/activate.py` was reported as
  "invalid signature ... tampered with"; it now says it is a TestLab key, to activate with `testlab-activate`, and
  that a bundle comes with two keys. `--check` says the same for a TestLab key in `XALOQI_LICENSE_KEY`.
- **Codegen printed `[4C]` for two steps** (#614). The GUI catalog step is now `[4F]`.
- **The DID validation chain is described once, from the code** (#612). The README listed a fourth step "Access type
  permitted → NRC 0x6F conditionsNotCorrect": 0x6F is not an ISO 14229-1 NRC, and conditionsNotCorrect is 0x22.
  `docs/Safety_Model.md` §5 listed different steps, named status codes that do not exist, and showed the service
  handlers calling the generated wrappers (they run the same checks through the DID database). Both now give the
  order the stack uses: pointer guards; DID supported for this access in the active session (0x31); security
  (0x33); length (0x13); callback. §6's NRC table is what the compiled stack answered on the `bms_ecu` harness.
  `tests/test_doc_nrc_pairs.py` checks every NRC number and name pair in the docs against `uds_nrc_t`.
- **INSTALL.md names the Safety Manual the Professional package ships** (#611): Rev 1.5,
  `safety_docs/EDS_Safety_Manual_EDS-SM-001_Rev1.5.pdf`. It said Rev 1.3, a file that left the package on
  2026-10-18.
- **`tools/activate.py` no longer tells a trial key to renew.** Activating a 30-day trial said "(29 days
  remaining — renewal recommended)"; it now says how many trial days remain and that the full key arrives by email
  if the subscription continues. An expired trial is pointed at the purchase page (EDS-toolchain#270, the
  matching `_license.py` wording ships in the toolchain).

### Security

- **Requirement floors raised past their advisories** (#614): `jinja2>=3.1.6`, `cryptography>=49.0.0`,
  `PyJWT>=2.15.0`, `pycryptodome>=3.19.1`, the first releases with no known advisory (OSV, 2026-11-15). `pytest`
  stays at `>=7.4`: its fix, 9.0.3, needs Python 3.10 and EDS supports 3.9. PyJWT's CVE-2025-45768 is disputed and
  has no fixed release.

### EDS-toolchain (Developer and Professional ZIPs)

- **No keyless unlock in the shipped licence code** (EDS-toolchain#266, #274). The unlock path is removed from the
  `_license.py` that ships; the release gate proves on the extracted install that codegen refuses with no key even
  when an unlock module is importable.
- **The VS Code extension loads** (EDS-toolchain#267, #274). The 1.29.0 `.vsix` failed on activation with
  `Cannot find module 'js-yaml'`. The extension (1.6.1) is one bundle with its dependency inside, and the release gate
  now loads the shipped `.vsix` under Node and runs `activate()`.
- **Trial keys are told about their trial** (EDS-toolchain#270, #274), not asked to renew a subscription; see
  `tools/activate.py` above.
- **Professional ZIP: Safety Manual Rev 1.5** (EDS-Safety#61). `CUSTOMER_NOTICE.md`, the manual, HARA and TQA no longer
  restate requirement or deviation counts (the RTM CSV and the MISRA log are the source), the manual points to
  `safety_docs/` for the RTM, and revisions agree across the package. The release build now fails if INSTALL.md or
  the notice names another manual revision or a count that differs from the shipped RTM or log (#274).
- **ARXML import says what it changes** (EDS-toolchain#268, #276): out-of-range `DATA-LENGTH` and duplicate IDs
  are reported, invalid IDs stop the import, a non-UTF-8 file imports. `eds_ai.py explain` works offline first (#269).
- **The example generators match the YAML** after the `source: app` move (EDS-toolchain#275); the generated
  `requirements_testgen.txt` header is regenerated (EDS-toolchain#277, #278).

### Known

- **`write_range` is not generated into handlers** (EDS-toolchain#257): generated tests write in-range values and your
  handler enforces the range; the test simulator does not model it (see 1.29.0 below). Planned with the next release.
- **UDS 0x19 sub-function 0x55** is not implemented yet (#602), planned for the next release.
- **`build_harness.sh --example vehicle_state_ecu` does not link** in the Professional harness (EDS-toolchain#273):
  the harness has no app stub for that example. The other examples are unaffected.
- **`pytest` stays at `>=7.4`** (above): its fixed release needs Python 3.10 and EDS supports 3.9.

## [1.29.0] — 2026-11-13

### Added

- **`scripts/e2e_dfu_download.py` and a bench measurement of the `safeboot_ecu` Flow Control change** (#562, PR #595).
  The BS 4 / STmin 1 override was removed in 1.27.0 (#567, above); this is the timed record of what that
  bought. NUCLEO-H753ZI over real CAN at 500 kbit/s, a 135,708-byte image driven from the Pi 5 DomD:
  **5.31 KiB/s with the override, 10.90 KiB/s without it, 2.05x**, with no `Msgq overflowed` line either way
  (Flow Control seen: BS 4 / STmin 1 before, BS 16 / STmin 0 after). The script runs the
  `0x10`/`0x27`/`0x34`/`0x36`/`0x37` sequence over the kernel ISO-TP socket and counts overflow lines in a
  console log.

### Changed

- **The MISRA gate holds on a current cppcheck, and CI now runs cppcheck 2.19.0** (#583). On 2.19 the gate reported
  133 open on main: Rule 17.3 x83 (`freertos_lwip.c` x45, `zephyr_lwip.c` x38) and Rule 8.7 x50. Rule 17.3
  is mandatory and takes no deviation, so `misra_analysis.py` now puts declaration-only stand-ins for the
  lwIP, FreeRTOS and Zephyr headers (`tools/misra_stubs/`, never compiled into a build) on cppcheck's
  include path; findings inside that directory are not reported. The calls that became visible: three
  ignored return values in `zephyr_lwip.c` (`k_msleep` x2, `k_sem_take`; Rule 17.7) now carry a
  `(void)` cast, with no behaviour change, and seven `struct sockaddr_in *` to `struct sockaddr *` socket
  arguments (Rule 11.3) are covered by the new deviation DEV-NET-01. The 50 Rule 8.7 hits are
  split by function, not justified together: 38 are documented API or called from generated, example,
  platform or core code (DEV-ACCS-02), 12 are accessors that only the unit tests call (DEV-ACCS-03; #599 tracks compiling them
  only under a test-hooks macro). Both records name their functions, so a new externally-linked function in those
  files is an OPEN violation until classified. Result on cppcheck 2.19.0: 1033 findings,
  all justified, 0 open; 44 deviation records in the analyser and in the MISRA Deviation Log
  (EDS-MISRA-DEV-001, Professional tier), the same 44 ids; each list had been missing records the other had (DEV-FD-01, DEV-GOTO-01 and DEV-MEM-01, Xaloqi/EDS-Safety#54). The `static-analysis` job
  builds cppcheck 2.19.0 from a source tarball (cached) whose SHA-256 was checked against
  SourceForge's copy and against `git archive` of the 2.19.0 tag, and fails unless `cppcheck --version` is exactly `Cppcheck 2.19.0`; "0 open violations" is a
  statement about that version (MISRA C:2012 addon). `tests/test_misra_version_pin.py` fails if the CI pin and the
  docs that name it disagree, and `scripts/verify_doc_counts.py` now fails if a doc states a deviation count that
  differs from the analyser's (and, when `EDS_SAFETY_ROOT` points at an EDS-Safety checkout, if the log's `DEV-` ids
  differ). `docs/ARDEP_UPGRADE_GUIDE.md` said 10 deviations (#598).
- **The six native_sim/SocketCAN runtime jobs no longer run on every PR and push to main.** They run weekly
  (Tuesdays 03:41 UTC), via `workflow_dispatch`, and on a PR only when it touches `core/`, `transport/`,
  `platform/`, `boards/`, `cmake/`, `Kconfig`, `west.yml`, the four examples they build (`robot_joint_controller_ecu`,
  `bms_ecu`, `canfd_ecu`, `basic_ecu`), their `scripts/smoke_*` / `scripts/e2e_*` files, or `ci.yml`. All other jobs
  skip the scheduled run. The "Load vcan" step now retries the `linux-modules-extra` install three times (180 s
  each, step limit 12 min) instead of one 240 s attempt that timed out on a slow runner.
- **`write_range` on a DID** (EDS-toolchain#253). Used by the generated tests; your write handler still enforces the range. A writable `source: app` DID whose handler rejects some
  values (bms_ecu 0xD910/0xD911: 3800-4350 mV and 2500-3200 mV) can now declare `write_range: { min, max }`
  (inclusive, the unsigned big-endian value over `data_length` bytes). Until now the range lived in a YAML comment,
  so generated write tests sent an arbitrary pattern and got `7F 2E 31` from the real handler. Validation: both
  bounds integers, min <= max, max fits `data_length`, only with `write` access and `source: app`. Codegen does
  not enforce it and the generated C is unchanged; EDS-toolchain's testgen reads it. `examples/bms_ecu` declares
  both ranges (its `generated/tests/` carry the toolchain's regenerated write tests: an in-range value
  instead of 0xAA..), and `tests/test_did_write_range.py` checks the ranges against the `BMS_*_MIN/MAX_MV`
  constants in `bms_sim.c`.

### Fixed

- **Robustness phase L `test_dtc_severity_check_at_next_halt` asserted the wrong byte** (#589). It expected
  `0x20U`; the generated `uds_init.c` registers a `check_at_next_halt` DTC with `0x41U` (severity 0x40 +
  class 0x01, ISO 14229-1 Annex D.3, `_DTC_SEVERITY_BYTES` since #145), which is correct. The test dated
  from before #145. It now checks the register call of 0xC00100 for `0x41U`, and the companion
  `test_no_maintenance_only_severity` checks for `0x21U` (its comment had 0x40 and 0x20 swapped). It went
  unseen because public CI skips the template-dependent phases; EDS-toolchain now runs them.

- **Four examples shipped stale `generated/`** (#588): `basic_ecu`, `basic_ecu_freertos`,
  `basic_ecu_cda_demo`, `vehicle_state_ecu` lacked the #546 periodic-TX lines (`#include "uds_periodic.h"`,
  `uds_periodic_set_tx_can_id()`, `isotp_cfg.periodic_tx_can_id` in `uds_init.c`, `GEN_CAN_PERIODIC_TX_ID`
  in `generated_config.h`). Regenerated with EDS-toolchain's templates; the diff is those lines only.
  EDS-toolchain's freshness test now covers all four, and fails for any example that commits `generated/`
  without being tracked.

### EDS-toolchain (Developer and Professional ZIPs)

- **Generated write tests stay inside a DID's `write_range`** (EDS-toolchain#256) and the **VS Code
  validator and hover know the key** (EDS-toolchain#259); see `write_range` above.
- **CI runs EDS's robustness campaign with the toolchain's templates** (EDS-toolchain#254), which is how the
  wrong DTC-severity assertion (#589) is now caught before a release.
- **The example freshness check covers the four examples it missed** (EDS-toolchain#255).

### Known

- **`write_range` is not enforced by generated code.** The generated tests write in-range values and your
  handler still enforces the range; generating the NRC 0x31 check and out-of-range test writes is
  EDS-toolchain#257. The configurator GUI drops the `write_range` and `source` keys on import and
  re-export (EDS-toolchain#258).
- **UDS 0x19 sub-function 0x55** (reportWWHOBDDTCWithPermanentStatus) is not implemented yet: #602, planned for
  the next release.
- **The test simulator does not model `write_range`.** For bms_ecu 0xD910/0xD911 it accepts an out-of-range write that
  the real handler rejects with NRC 0x31 (`7F 2E 31`). The generated tests only write in-range values, so none of them
  is affected. EDS-toolchain's release gate lists the two cases as a known difference; it goes away with
  EDS-toolchain#257, planned for the next release.

## [1.28.0] — 2026-11-09

### Added

- **Bench option `DIAG_BENCH_PERMANENT_DTC`** (#580, PR #586), `robot_joint_controller_ecu`, off by default.
  `platform/zephyr/bench_permanent_dtc.[ch]` marks DTC 0xA00101 permanent once it is confirmed
  (live, or restored from NVM at boot, since the permanent flag is not persisted), and
  `native_sim_bench_nvs.conf` + a main.c branch keep the DTC mirror in NVS on native_sim's flash
  simulator, so a native_sim session shows what #534 / #537 fixed: DTC set -> `14 FF FF FF` -> still
  reported -> reboot -> still reported. `scripts/smoke_permanent_dtc.py` runs that (and `--control`,
  the same with the marking off: the DTC is cleared) and CI runs both
  (`example-robot-permanent-dtc`). No change to the default build.
- **DoIP vehicle discovery in the transport core** (#392, part A of 3, PR #573). `doip_server.c`
  answers ISO 13400-2 vehicle identification (0x0001, by EID 0x0002, by VIN 0x0003 → 0x0004),
  entity status (0x4001 → 0x4002) and diagnostic power mode (0x4003 → 0x4004) on UDP 13400,
  NACKs malformed datagrams with the generic header NACK (0x0000), and announces itself 3 times,
  500 ms apart, after a random 0–500 ms wait (A_DoIP_Announce_* defaults). New optional
  platform ops (`udp_open`, `udp_recvfrom`, `udp_sendto`, `udp_close`, `wait_readable`,
  `get_eid`; all or none), `eds_doip_set_discovery()` and `eds_doip_announce_request()`. The VIN
  is read per response through an integrator callback inside the EDS#353 lock pair, meant to call
  the 0xF190 safety wrapper; a refused or missing VIN is sent as 17 × 0x00 with sync status 0x10.
  Replies are capped at `DOIP_UDP_MAX_REPLIES_PER_S` (16/s) and reads at `DOIP_UDP_MAX_PER_WAKE`
  (4) per wake. **No behaviour change yet:** neither in-tree binding implements the UDP ops, so
  the server makes the same calls as before. Part B turns discovery on in both bindings.

### Behaviour changes

- **DoIP builds now answer vehicle discovery on UDP 13400 and announce themselves, by
  default** (#392, part B, PR #574). Both bindings (Zephyr, FreeRTOS + lwIP) open a UDP socket on the
  DoIP port next to the TCP server. Observable on the network:
  - 3 vehicle announcements (0x0004) to 255.255.255.255:13400 after start, 500 ms apart after
    a 0–500 ms wait, and again when an IPv4 address is added (Zephyr) or the integrator calls
    `eds_doip_announce_request()`;
  - 0x0001/0x0002/0x0003 get 0x0004 (by EID/VIN only on a match), 0x4001 gets 0x4002, 0x4003
    gets 0x4004, malformed datagrams get a generic header NACK; at most 16 replies per second;
  - the announcement and response carry the VIN, read per response through the 0xF190 safety
    wrapper under the UDS lock (both DoIP examples), the logical address and the MAC as EID.
    Anyone on the segment can read them; see INTEGRATION_GUIDE §5b.7.

  TCP behaviour is unchanged. Zephyr builds need `CONFIG_NET_UDP=y` (Zephyr's default).
  **Migration:** none to keep discovery. To opt out at run time,
  `eds_doip_set_discovery()` with `.enabled = false` (or `.announce = false` for
  announcements only); at build time `CONFIG_EDS_DOIP_DISCOVERY=n` /
  `-DEDS_DOIP_DISCOVERY=0`, which restores exactly the previous socket calls. A custom
  binding gets discovery by implementing the new optional UDP ops (part A).

- **DoIP over TCP answers malformed messages with the ISO 13400-2 generic header NACK
  (0x0000)** (#571, PR #575). Before, a bad version or inverse byte closed the connection silently, an
  unknown payload type was ignored, and an oversized message got a *diagnostic* NACK (0x8003,
  code 0x05). Now:
  - bad pattern (version/inverse; 0xFF too, which is for UDP only) → NACK 0x00, then close;
  - unknown payload type (UDP-only types included) → NACK 0x01, message discarded, connection
    kept;
  - payload longer than `DOIP_MAX_PDU_SIZE - 8` → NACK 0x02, then close. ISO says discard; the
    connection is closed instead, so a peer cannot make the server read up to 4 GiB;
  - wrong length for the type (routing activation 7 or 11, alive check request 0, alive check
    response 2, diagnostic message ≥ 5) → NACK 0x04, then close. A short routing activation
    now gets this instead of a routing activation denial.

  Well-formed traffic is unchanged; a tester's alive check response (0x0008) is accepted
  silently. **Migration:** none for ISO-conformant testers. `DOIP_VERSION` (0x02) is now
  documented as the 2012 protocol version; the value is unchanged.

### Changed

- **ASIL wording: say what was checked, not what the standard says** (PR #590, EDS-toolchain#248; wording only, no behaviour
  change; regenerated headers differ in comments). Customer-visible text no longer attributes EDS
  rules or outcomes to ISO 26262. Level names are unchanged (`GEN_ASIL_LEVEL`'s `2 = ASIL-B`, the
  `#error ... must be 1 for ASIL-B.` guards, `ASIL Level: B`); identifiers, YAML keys and flags are
  unchanged. Codegen's status line `[2B]  ASIL-B safety validation passed.` is now
  `[2B]  EDS safety rules: passed (ASIL-B-oriented checks).`, its fatal and advisory messages say
  "EDS safety rule" instead of "ASIL-B maximum" / "ASIL-B policy (ISO 26262-6)", and the READMEs,
  `INSTALL.md`, `docs/` and examples follow. If you regenerate, the diff in `generated/` is
  comments and strings only. `tests/test_no_bare_asil_wording.py` fails on the old wordings.
  Pairs with the same change in EDS-toolchain, whose templates produce the regenerated headers.
- **The MISRA gate is pinned to cppcheck 2.7** (PR #587, refs #583). The `static-analysis` job now fails unless
  `cppcheck --version` is exactly `Cppcheck 2.7`, so a runner-image change cannot turn the gate red
  or green silently. "0 open violations" is a statement about cppcheck 2.7 (MISRA C:2012 addon): on
  the same code cppcheck 2.19 reports 95 open (Rule 17.3 x45 in `freertos_lwip.c`, Rule 8.7 x50).
  `docs/Safety_Model.md` and the `misra_analysis.py` header now say so. No code change.
- **The DoIP examples take their discovery config from the YAML** (#392, PR #576). `basic_ecu_doip` and
  `basic_ecu_doip_freertos` are regenerated with the EDS-toolchain templates that emit
  `uds_generated_doip_discovery()`, and their `main.c` passes it to `eds_doip_set_discovery()`
  instead of a hand-written VIN callback; behaviour is unchanged. The regeneration also brings
  in the EDS#546 periodic-ID lines these two had missed (EDS-toolchain#239).

### Fixed

- **`bms_ecu` answers its real values, and its README matches its YAML** (#577, #578, PRs #584 and EDS-toolchain#247). `src/main.c`
  defined a read handler per DID, but none was registered, so the generated zero-filled stores
  answered (pack voltage 0 mV instead of 357 120). The 20 live DIDs are now `source: app` and
  `src/bms_sim.c` defines `did_read_<name>()` / `did_write_<name>()` (the thresholds 0xD910/0xD911
  keep their write ranges); the identity DIDs get fixed `default_value`s (VIN, serial, version).
  `scripts/smoke_bms_ecu.py` reads them over vcan and CI runs it (`example-bms-runtime`). The README
  is rewritten from the YAML: the real DID and routine tables, P2 50 ms, no `security:` block, both
  build lines, and what the generated tests are (31 files, 334 tests).
- **The Wireshark README loads the dissector with the right option** (#579, PR #585). `-Xlua,script:<file>`
  does not load `eds.lua`, so the documented `tshark ... -Y eds_doip` line failed with "not a valid
  protocol"; the option is `-X lua_script:<file>`. Also documented: Wireshark ignores Lua plugins
  when run as root, and the command-line Decode As for CAN is `-d can.subdissector,eds_isotp`.
  Checked with TShark 4.4.19 on a DoIP and a CAN capture.
- **`misra_analysis.py` no longer reports PASS when cppcheck fails to run** (#572, PR #581). It ignored
  cppcheck's exit code and error output, so a broken install produced "0 findings" and
  `RESULT: PASS`. A non-zero exit, a missing or unrunnable binary (now a FAIL even without
  `--strict`; only an explicit `--gcc-only` skips cppcheck), an error line in its output, or a
  canary file with a known Rule 15.1 violation going unreported is now a FAIL. Closing that hole
  showed cppcheck had never analysed `transport/doip/zephyr_lwip.c` (its `#error` Kconfig guards
  fire without `CONFIG_*` defines); the analysis now defines them, and the two Rule 10.8
  findings that exposed are fixed in the code (no value change). On CI's cppcheck 2.7: 1032
  findings, all justified, 0 open.
- **`INSTALL.md` installs the `.vsix` that is actually in the ZIP** (Xaloqi/EDS-toolchain#242, PR #582). It named
  `eds-diagnostics-1.1.0.vsix`, the oldest of four builds the Developer ZIP used to carry; it now
  uses `eds-diagnostics-*.vsix` (the ZIP ships exactly one) and installs the Red Hat YAML extension
  the schema validation depends on. "ASIL-B compliance" / "ASIL-B violations" in the same file now
  read "ASIL-B-oriented rules" (Xaloqi/EDS-toolchain#243).
- **Six example READMEs no longer say a licence is needed to use them** (#569, PR #570). `ardep_ecu`,
  `bms_ecu`, `motor_controller_ecu`, `safeboot_ecu`, `sensor_ecu` and `sensor_ecu_freertos`
  said "Included with Developer and Professional licenses" (bms_ecu: "after purchase, extract
  your delivery ZIP"), though each is on main with its YAML, `src/` and `generated/`. Availability
  now reads as in `robot_joint_controller_ecu` (#528): free to build, run and study; only
  regenerating from a changed YAML needs a Developer licence. New
  `tests/test_example_readmes_free_to_build.py` fails if any `examples/*/README.md` claims otherwise.

### EDS-toolchain (Developer and Professional ZIPs)

- **The GUI bridge's real-CAN mode speaks ISO-TP, and no longer shows a false BUS-OFF** (#244,
  EDS-toolchain#245). Multi-frame responses (the VIN, 0xF187, 0x19) work, DTCs come from a real
  `0x19 02 FF`, and the bus is reported down only after 3 consecutive missed requests.
- **One `.vsix` per ZIP** (#242, EDS-toolchain#245). The Developer ZIP carried four extension builds
  and a README naming none of them; release gate 7b now fails unless each ZIP has exactly one,
  named in its README and matching `package.json`. The extension is 1.6.0.
- **DoIP vehicle discovery from the YAML** (#392 part C, EDS-toolchain#240): `ecu.doip.discovery`
  generates `uds_generated_doip_discovery()`; see the Behaviour changes above for what it turns on.
- **ASIL wording** in the extension, MCP prompts and generated headers (#243, #246; EDS-toolchain#245,
  #248): wording only, regenerated headers differ in comments.

### Known

- **The MISRA result is for cppcheck 2.7, the version CI pins.** "0 open violations, 38 deviations"
  is a statement about cppcheck 2.7 (MISRA C:2012 addon). On a current cppcheck (2.19) the same code
  reports 95 open findings: Rule 17.3 x45 in `freertos_lwip.c` (the lwIP headers are not on the
  analyser's include path) and Rule 8.7 x50. Fixing that for newer cppcheck versions is #583, planned
  for the next release.
- **DoIP periodic messages (SID 0x2A)** are unchanged and not covered (#546 stays open for them).

## [1.27.0] — 2026-11-02

### Fixed

- **`examples/vehicle_state_ecu` configures again** (#560). #538 regenerated its
  `generated/routine_handlers.c` and dropped the four `[APP HOOK]` delegations to
  `src/vehicle_state.c` (RID 0xC100 start/results, 0xC101 start/stop), so the example's own guard
  failed CMake configure on main, in v1.26.0 and v1.26.1. The hooks are restored, and the example
  is now built on native_sim by `zephyr-examples-native`; it was the only example no CI job built.

### Behaviour changes

- **A hand-written CAN FD channel (`isotp_cfg_t.use_fd = true`) now sends FD frames only**
  (#557, PR #564). Before, only Single Frames of 8..62 bytes (and an FF over 4095 bytes) were FD: short
  SFs, the FF, every CF and the Flow Control went out as classic frames, so responses over 62
  bytes had no FD throughput and a receiver bound to CAN FD (Linux can-isotp with an MTU-72
  socket) ignored them. Now every frame is FD and FF/CFs carry TX_DL bytes (`isotp_cfg_t.tx_dl`,
  0 = 64). An FD Single Frame sent without `ISOTP_TX_PADDING` had an invalid length (e.g. 10);
  it is now padded to the next valid FD length. **Migration:** none for testers that follow
  ISO 15765-2; set `tx_dl` if your bus needs a TX_DL below 64. `isotp_init()` refuses a
  `tx_dl` that is not a CAN FD data length. Classic channels are unchanged.

- **A generic response-pending path in the server (NRC 0x78)** (#282, PRs #555 and #559). A handler validates the
  request, then calls `uds_server_defer()`; the server answers `7F sid 78` at once and the
  integration drives the job with `uds_server_poll()` / `uds_server_frame_sent()` on the thread
  that owns the server. Observable on the wire while a job is pending:
  - any other physically addressed request, 0x10 and 0x11 included, gets **NRC 0x21**
    busyRepeatRequest; a functionally addressed one is dropped; `3E 80` is accepted silently.
    Before, a `22 F1 90` in the middle of a 0x34 erase was answered between two 0x78s, and a second
    0x34 over the server got NRC 0x22 (it now gets 0x21; a direct handler call still gets 0x22);
  - 0x78 repeats every P2*server_max / 2 (`UDS_SERVER_PENDING_KEEPALIVE_MS`, clamped to S3 / 2),
    and after any step whose declared worst case is longer. 0x34's chunked erase declares 4000 ms,
    so it still sends one 0x78 per erase step;
  - a job is capped at `UDS_SERVER_MAX_PENDING_MS` (default 120 s): the server aborts it and
    answers **NRC 0x10** generalReject;
  - after a 0x78 the final response is sent even when SPRMIB was set;
  - **a functionally addressed 0x34 on a chunked-erase platform now gets NRC 0x22** (no
    functional deferral in v1).

  **Migration:** replace `uds_service_0x34_pending_tick()` in a CAN loop with `uds_server_poll()`
  plus `uds_server_frame_sent()` after a successful transmit (see `examples/safeboot_ecu`), under
  the lock you hold for `uds_server_process_request()`. Over DoIP, drop
  `eds_doip_set_pending_callback()`: the server now polls the job itself, and the new optional
  `sleep_ms` platform op (set in both in-tree bindings) paces it. Both old APIs still work in this
  release and are deprecated; they go in the next minor release. Do not call both.

- **The ECU's Flow Control now advertises BlockSize 16, not 0; the CAN RX queue grows from 8 to
  32 frames; every example drains the queue each iteration** (#558, PR #561). With BS 0 / STmin 0 a tester
  may send a whole long request back to back, but the RX queue between the CAN driver and the
  loop held 8 frames and the loops took one per tick, so long requests (0x2E, 0x36 TransferData,
  0x3D) lost Consecutive Frames and got no answer, on classic CAN and CAN FD alike. Now:
  - the FC after a First Frame reads `30 10 00` instead of `30 00 00`, and the ECU sends a further
    FC after every 16 CFs (ISO 15765-2 FlowControl BS; STmin stays 0). Testers that honour FC need
    nothing; a tester that ignores BS can still overrun the ECU;
  - the queue depth is new and configurable: `CONFIG_EDS_CAN_RX_QUEUE_DEPTH` on Zephyr,
    `-DEDS_CAN_RX_QUEUE_DEPTH=N` elsewhere, **default 32** (was a fixed 8);
    `CAN_FREERTOS_RX_QUEUE_DEPTH` still overrides the FreeRTOS queue alone.
    `ISOTP_DEFAULT_BLOCK_SIZE` defaults to half the depth;
  - **the build fails** when `ISOTP_DEFAULT_BLOCK_SIZE` is 0 or larger than the queue depth
    (`zephyr_can.c`, `freertos_can.c`);
  - every example loop and the FreeRTOS poll task (`eds_freertos_start()`) take every queued
    frame each iteration, at most the queue depth;
  - **RAM:** +384 B for classic frames (32 x 16 B instead of 8 x 16 B), +1,728 B with
    `CONFIG_CAN_FD_MODE` (72 B frames, 2,304 B in all). Measured: ZRE on nucleo_h753zi +384 B,
    `basic_ecu_freertos` on Cortex-M4 +384 B.

  Measured on a NUCLEO-H753ZI (ZRE) over real CAN at 500 kbit/s, a 4000-byte request sent at the
  FC's pace: before, 0 of 3 answered, 393 `Msgq overflowed` lines; depth 8 / BS 4, 5 of 5 in
  288 ms; depth 32 / BS 16 (the default), 10 of 10 in 179 ms, about 20% over the ~150 ms the
  frames take on the wire, no overflow. native_sim (CI, classic and FD) shows the same before /
  after.

  **Migration:** a custom CAN loop must drain the queue every iteration (loop on
  `can_transport_receive()` until no frame, at most `EDS_CAN_RX_QUEUE_DEPTH` times; see
  `docs/INTEGRATION_GUIDE.md` §3 Step 5, "The receive rule for custom loops"). A build that set
  `-DISOTP_DEFAULT_BLOCK_SIZE=0` no longer compiles: drop it. A RAM-tight ECU can set the depth
  to 8 (BS 4) and pay roughly 1.6x the download time. A tester or test that expected `30 00 00`
  after the First Frame must expect `30 10 00`. A BS set at runtime in `isotp_cfg_t.block_size`
  is not build-checked; keep it within the queue depth. `safeboot_ecu` no longer carries its own
  `ISOTP_DEFAULT_BLOCK_SIZE=4` / `ISOTP_DEFAULT_STMIN_MS=1` override from #312 (see the next entry).

- **`safeboot_ecu` advertises the stack's default Flow Control, BS 16 / STmin 0, instead of BS 4 /
  STmin 1 ms: a download is twice as fast.** (PR #567) The override was the workaround for the 8-frame RX
  queue overflowing (#313); #558's depth 32 and the BS derived from it make it unnecessary.
  Measured on a NUCLEO-H753ZI over real CAN at 500 kbit/s, a 133,272-byte image
  (`0x34`, every `0x36`, `0x37`), timed from the first `0x36` to the `0x37` response, the client adding
  no pacing of its own: **3.80 KB/s before, 7.44 KB/s after** (5 of 5 each, identical to 0.01 KB/s;
  a 524,288-byte image: 7.51 KB/s, 2 of 2). Every download ended in `77`: the tester's CRC-32 and
  the SHA-256 policy both accepted the image. **Migration:** a tester that expected `30 04 01` after
  the First Frame must expect `30 10 00`. A RAM-tight build can set the depth to 8 and get BS 4 back.

### New

- **CAN FD end to end: `can.fd` in the YAML, every ISO-TP frame FD, BRS** (#557, PR #564). YAML
  `can.fd: true` (optional `can.fd_tx_dl`: 8, 12, 16, 20, 24, 32, 48 or 64, default 64;
  `can.fd_brs`, default false) makes codegen set `isotp_cfg_t.use_fd`, `.tx_dl` and `.brs` in
  `uds_init.c`, which then refuses to build without `ISOTP_ENABLE_CAN_FD=1`. On an FD channel
  the ECU now sends **every** frame as CAN FD: SF 1..7 bytes with the 4-bit PCI, 8..TX_DL-2
  bytes as an escape SF, longer messages as FF + CFs carrying TX_DL bytes, the last CF padded
  to the next valid FD length, and the Flow Control too. BRS is set on every frame when
  configured (Zephyr: `CAN_FRAME_BRS`; FreeRTOS: new `eds_can_frame_t.brs` for your send
  function); the data bit rate stays the board's. A periodic DID may hold `fd_tx_dl - 1`
  bytes (up to 63) with `can.fd`; 7 on classic CAN, as before. Configs without `can.fd`
  generate byte-identical code (all 14 examples checked).
- **`examples/canfd_ecu`**: FD single and multi-frame, a 20-byte periodic DID, native_sim
  loopback and SocketCAN variants. CI job `example-canfd-runtime` runs
  `scripts/smoke_canfd_ecu.py` against the Linux kernel's can-isotp on an MTU-72 vcan:
  multi-frame both directions, FD Flow Control both ways, BRS, the periodic FD frame.
- **CAN FD periodic messages (SID 0x2A)** (#546, PR #563): on a CAN FD channel (`ISOTP_ENABLE_CAN_FD=1` and
  `isotp_cfg_t.use_fd`), `isotp_transmit_uudt()` sends a 9..64-byte periodic message
  `[pDID, data]` as one unsegmented CAN FD frame (ISO 14229-3:2022 §8.5, A_UUAtype 3/4): DLC
  rounded up to the next valid FD length (12, 16, 20, 24, 32, 48, 64), the tail padded with
  `ISOTP_TX_PADDING_BYTE`. On an FD channel every periodic frame is an FD frame (#557); on
  classic CAN nothing changes and more than 8 bytes is still refused. Periodic messages over DoIP are unchanged.

- CI job `isotp-burst-e2e` (#558): `basic_ecu` on native_sim over SocketCAN receives a 4000-byte
  request at STmin 0, classic CAN and CAN FD (`scripts/e2e_isotp_burst.py`).

- **A routine can answer startRoutine with NRC 0x78** (#282): `routine_database_set_deferral(rid,
  &{step_cb, abort_cb, step_max_ms})` after registering it. `start_cb` still decides every other
  NRC; `step_cb` then runs in bounded steps from `uds_server_poll()`, and its routineStatusRecord
  ends up in `71 01 <RID> ...`. A separate call rather than a new `routine_entry_t` field, so
  registration code generated by an older toolchain stays valid.
- Bench only: `-DDIAG_BENCH_SLOW_ROUTINE=ON` in `basic_ecu` and `basic_ecu_doip` registers RID
  `0xF0F0` (`31 01 F0 F0 <N steps> <step ms / 10>`), which busy-waits in bounded steps, to measure
  the 0x78 cadence without flash wear. `basic_ecu` now polls the server for pending jobs.
- CI job `response-pending-e2e`: `basic_ecu` on native_sim over SocketCAN with the free tester
  (`scripts/e2e_response_pending.py`).

### Not covered

- **CAN FD is verified on native_sim against the Linux kernel's can-isotp, not on an FD board yet.**
  The Raspberry Pi 5 bench with an MCP2518FD is next; until it has run, treat FD timing and BRS
  behaviour on real hardware as unmeasured.
- **Periodic messages (SID 0x2A) over DoIP** are unchanged and not covered (#546 stays open for them).

## [1.26.1] — 2026-10-30

### Fixed

- **The `ardep_ecu` CANoe/CAPL suite names the physical request ID `0x7E0`** (#552). v1.26.0 moved
  `ardep_ecu` to `rx_can_id: "0x7E0"` (#538), but its committed `tests/capl/README_CANOE.md` and
  `ecu_diagnostics_test_suite.can` still said `0x7DF`, so the v1.26.0 tag did not match the delivery
  ZIPs' regenerated copy. **v1.26.0 has no delivery ZIP; use v1.26.1.** Nothing else changed: the v1.26.0
  entry below, including its Behaviour changes, applies unchanged.

## [1.26.0] — 2026-10-30

### Behaviour changes

Read before upgrading from 1.25.x. Each item is something a tester or integrator can observe;
the full entry is further down.

- **0x2A periodic messages follow ISO 14229-1:2026 §10.5 and ISO 14229-3:2022 §8.5 on classic CAN**
  (#548, #549, re-landed as #550; EDS-toolchain#221, #222, re-landed as #223). A message is
  `[pDID, data]` with no `0x6A`, unsegmented (UUDT) on its own CAN ID, and the first one goes out at
  the next tick. **Integrator action:** set `can.periodic_tx_can_id`; there is **no default**, and
  unset means a 0x2A subscription is answered NRC 0x22 (stopSending still works). Custom drains call
  `isotp_transmit_uudt()` instead of `isotp_transmit()`, and your CAN filter must pass the periodic
  ID. `2A 00` and `2A 05` are now NRC 0x13, not 0x31. Not covered: DoIP and CAN FD periodic
  messages (#546 stays open for them).
- **DTC severity bytes are the ISO DTCSeverity values** (#535): `0x41`, `0x21`, `0x81`, `0x01`
  (was `0x20` / `0x40`). An unknown `severity` value now fails codegen (exit 1). Regenerate.
- **Functional request ID next to the physical one** (#538; EDS-toolchain#215). `can.rx_can_id` is
  the physical ID (default now `0x7E0`, was `0x7DF`) and `can.functional_rx_can_id` defaults to
  `0x7DF`; the harness sends physically. **Migration:** a config that used `0x7DF` as its physical
  ID and has no `functional_rx_can_id` behaves as before; a config with its own physical ID now
  also listens on `0x7DF`, so add `functional_rx_can_id: "none"` to keep the old behaviour.
- **0x34 flash-erase failure answers NRC 0x70 on both paths** (#545): `7F 34 72` becomes
  `7F 34 70` where only `erase_cb` is registered.
- **A null `dtcs:` or `dids:` section is a validation error** (#533), not a traceback. Write
  `dtcs: []`.
- **0x37 no longer exceeds P2 on the NUCLEO safeboot path** (#544; EDS-Safety#45). Each block is
  read back during 0x36, so a chunk that reads back differently is refused at the 0x36 that wrote
  it (NRC 0x72) rather than at 0x37. Without `verify_step_cb` nothing changes.

### New

- `dids[].source: app`: the application implements the DID's handlers (#530; EDS-toolchain#203).
- ReadDTCInformation 0x19 sub-functions 0x07, 0x08, 0x09 and 0x0B-0x0E (#535).
- `robot_joint_controller_ecu` answers a tester over SocketCAN with live values (#531) and a
  periodic DID 0xF200 with a runtime check of 0x2A (#547).
- ISO-TP: a TX channel in ERROR no longer blocks the next message (#542).
- MCP server fixes (EDS-toolchain#206, #208, #219) and the Professional harness mode works again
  (EDS-toolchain#218).

### Added

- **A periodic DID in an example, and a runtime check of SID 0x2A against the stack** (R4).
  `robot_joint_controller_ecu` now defines 0xF200 (`Axis0PeriodicPosition`, `source: app`,
  read-only, extended session): the position, as periodic data. No example had a 0xF2xx DID, so
  the 0x2A positive path was only ever checked by unit tests with mock DIDs and the simulator model.
  `scripts/smoke_robot_periodic_2a.py` (CI job `example-robot-runtime`, on native_sim over vcan)
  checks the positive response, the slow/medium/fast rates (measured median 1000.5 / 100.0 /
  10.0 ms), the frame as sent (`06 6A 00 <int32>` on 0x7E8), stopSending for one pDID and for all,
  a re-subscribe, the default-session refusal and the cancel on leaving extended. It found that
  the periodic message format did not match ISO 14229-1 (UUDT, no SID, its own CAN ID); fixed in
  this release (see Behaviour changes, #546).
  Only the example's YAML and `src/joint_sim.c` changed; nothing in `core/`.

### Fixed

- **0x2A periodic messages follow ISO 14229-1:2026 §10.5 and ISO 14229-3:2022 §8.5** (#546;
  14229-1 Tables 218-223, 221, C.10, Figures 24-26; 14229-3 Table 3, Table 4, REQ 7.5-7.16).
  Tester-visible, four changes: (1) a periodic message is `[pDID, dataRecord]`; it no longer starts
  with the service ID `0x6A` (only the initial positive response does); (2) it is an **unsegmented
  UUDT frame on its own CAN ID, no longer an ISO-TP single frame on the diagnostic response ID**
  (a pDID 0x00 push with a 4-byte record was `06 6A 00 xx xx xx xx` on 0x7E8, now `00 xx xx xx xx`,
  DLC 5, on `can.periodic_tx_can_id`); it is written to the CAN driver without the ISO-TP channel
  (`isotp_transmit_uudt()`), so it no longer waits behind a multi-frame response and does not touch
  the server's S3 timer; (3) the first message is sent at the next tick after the positive response
  instead of one full period later; (4) a request shorter than 3 bytes with a transmissionMode other
  than stopSending (`2A 00`, `2A 05`) is NRC 0x13, not 0x31 (length before mode, Figure 24).
  **There is no default periodic CAN ID.** `can.periodic_tx_can_id` is a new optional key (must
  differ from the physical, response and functional IDs; "none" = unset). `codegen.py` refuses a
  config with a 0xF2xx DID and no ID, and a periodic DID longer than 7 bytes (one classic CAN frame
  with the pDID byte). With the ID unset at runtime (`uds_periodic_set_tx_can_id()` never called,
  generated `uds_init.c` does it from `GEN_CAN_PERIODIC_TX_ID`) SID 0x2A answers NRC 0x22 to a
  subscription instead of sending on the response ID; stopSending still works. **Integrators with
  their own main loop:** replace `isotp_transmit()` with `isotp_transmit_uudt()` in the
  `uds_periodic_pop_due()` drain (all bundled examples are changed) and let your CAN filter pass the
  periodic ID. Not changed: DoIP (ISO 14229-5 not available); CAN FD periodic messages (classic
  CAN, 8 bytes); the authentication branch (NRC 0x34) of Figure 24 does not exist (no 0x29).
  `robot_joint_controller_ecu` sets `periodic_tx_can_id: "0x5E8"`.
- **RequestTransferExit (0x37) answers inside P2 for the largest image** (#543). On
  `safeboot_ecu` (NUCLEO-H753ZI) 0x37 read the whole download region back to check its CRC-32 and
  answered after 74.5 ms for a 512 KiB image, past the advertised P2server_max of 50 ms, with no
  0x78 first. `uds_flash_ops_t` has a new optional `verify_step_cb`: each chunk is read back right
  after it is written during 0x36, and 0x37 compares the CRC-32 of the read-back region with that of
  the received data instead of reading the region again. A chunk that reads back differently is now
  refused at the 0x36 that wrote it (NRC 0x72, transfer aborted) rather than at 0x37. The guarantee
  is the same: no `77` unless the written region reads back with the received CRC-32. The Zephyr
  flash ops register it. Without `verify_step_cb` (the FreeRTOS flash ops, custom integrations)
  `verify_cb` still runs at 0x37, unchanged.
  Measured on the NUCLEO, same method and image as before (512 KiB, n=5): 0x37 **1.57 ms median,
  1.96 ms max** (was 74.5 ms); every one of the 10,240 0x36 requests under 50 ms, **worst 3.91 ms**
  (median 1.74 ms, against 1.67 ms before the change). New tests: `test_service_0x36_block_verify.c`
  and `tests/zephyr_flash_verify` (native_sim flash simulator), both with a fault-injected flash write.
- **0x34 flash-erase failure answers NRC 0x70 on both paths** (#529). With `erase_step_cb` the ECU
  answered 0x70 (uploadDownloadNotAccepted); with only `erase_cb` it returned
  `UDS_STATUS_ERR_PLATFORM`, which `srv_status_to_nrc()` turned into 0x72 (generalProgrammingFailure),
  contradicting its own comment. The synchronous path now returns
  `UDS_STATUS_ERR_UPLOAD_DOWNLOAD_NOT_ACCEPTED`, so a tester sees 0x70 either way. Tester-visible
  change on the synchronous path only: `7F 34 72` becomes `7F 34 70`. Tests now assert the NRC from
  `uds_server_process_request()`, and the chunked test no longer claims a match that did not hold.
  ISO 14229-1:2026 Table 444 lists 0x13, 0x22, 0x31, 0x33 and 0x70 for RequestDownload (Figure 32
  adds 0x34); 0x72 is not among them.
- **One lost Flow Control no longer mutes the ECU** (#541). After an N_Bs/N_As timeout, an aborting
  Flow Control or a refused frame, the ISO-TP TX channel sat in `ISOTP_STATE_ERROR` and
  `isotp_transmit()` answered `ERR_BUSY` until `isotp_reset_tx()`, which no example calls. A tester
  that stopped answering a multi-frame reply (on `safeboot_ecu`, the 10-byte SecurityAccess seed) left
  every later response dropped (`ISO-TP TX error 0x08`) until the board was reset. `isotp_transmit()`
  now starts the next message from a TX channel in ERROR; the error was already reported through
  the tick's or the frame handler's return value. A transmit still waiting for Flow Control or
  sending consecutive frames is unchanged (`ERR_BUSY`), and `isotp_reset_tx()` still works. The RX
  side already recovered by itself (a new SF or FF starts afresh). Found on a NUCLEO-H753ZI.

### Changed

- **A functional request ID next to the physical one: `can.functional_rx_can_id`**
  (EDS-toolchain#165, follows #463). `can.rx_can_id` is the *physical* request ID (default now
  `0x7E0`, was `0x7DF`); `can.functional_rx_can_id` (default `0x7DF`, `"none"` turns it off)
  becomes `GEN_CAN_FUNCTIONAL_RX_ID` and is set in `isotp_cfg_t.functional_rx_can_id` by the
  generated `uds_init.c`. Two ECUs on one bus now both answer a functional request while a
  physical one reaches only its own. `codegen.py` rejects a functional ID equal to `rx_can_id` or
  `tx_can_id`.

  **Existing configs.** `rx_can_id: "0x7DF"` without the new key behaves as before: that ID stays
  the physical one and functional addressing stays off. A config with its own physical ID
  (`0x7E0`, `0x7E1`, ...) now also gets `0x7DF` set in the ISO-TP config, which matters only if the
  application's CAN filter passes it; add `functional_rx_can_id: "none"` to keep the old behaviour
  exactly. A 29-bit `rx_can_id` keeps functional addressing off unless the key is set.

  **Examples.** `bms_ecu`, `motor_controller_ecu`, `ardep_ecu`, `sensor_ecu`, `safeboot_ecu`,
  `robot_joint_controller_ecu` (Zephyr) and `safeboot_freertos_ecu`, `sensor_ecu_freertos` moved to
  `rx_can_id: "0x7E0"` + `functional_rx_can_id: "0x7DF"`. Their ISO-TP rx callbacks pass
  `isotp_get_rx_addressing()` to `uds_server_process_request_ex()`, and the Zephyr ones set
  `zephyr_port_cfg_t.physical_rx_id` (the 0x7DF filter is always installed). A tester that sent
  these ECUs requests on `0x7DF` as if it were physical still gets answers to those it should,
  but sends the physical ones to `0x7E0`. `scripts/smoke_robot_joint_ecu.py`,
  `tools/sim_tester_sensor.py` and the READMEs follow. The `basic_ecu*` examples keep
  `rx_can_id: "0x7DF"` (functional addressing off) for now.

### Fixed

- **A permanent DTC keeps its status after ClearDiagnosticInformation and a power cycle**
  (EDS#534). `14 FF FF FF` leaves a permanent DTC's status byte in RAM, but
  `dtc_mirror_clear_all()` wrote every entry to NVM as 0x50, so the next boot restored 0x50 and
  the permanent DTC was gone. `dtc_mirror_clear_all()` now persists the live table (it is
  `dtc_mirror_flush_all()`), so it must follow the RAM clear
  (`dtc_database_clear_non_permanent()`), as service 0x14 already does. The first / most recent
  records (0x19 0x0B-0x0E) were not affected: they were already written from RAM, and a test now
  pins that. The `is_permanent` flag itself is still not persisted (unchanged, documented in
  `docs/INTEGRATION_GUIDE.md`). The application sets it again at boot, and with this fix the
  status byte it derives that from survives.

### Services

- **ReadDTCInformation (0x19) serves 0x07, 0x08, 0x09 and 0x0B-0x0E** (EDS#145).
  0x07/0x08 count and list DTCs by severity mask record, 0x09 reports one DTC's severity
  (unknown DTC: NRC 0x31). 0x0B-0x0E report the first and most recent testFailed and
  confirmedDTC DTC since the last clear. Wrong request length is NRC 0x13; the sub-functions
  that remain unsupported are NRC 0x12 (list in `docs/ARCHITECTURE.md`). Checked against
  ISO 14229-1:2013 §11.3.1.8-13; the 2026 text has not been checked for these.
- **First / most recent records are kept in `config/dtc_database.c`** and set only by
  `dtc_database_set_status()` (a 0->1 edge of bit 0 or bit 3), never by a boot restore. They do
  not age. ClearDiagnosticInformation of all groups empties all four, including a record that
  names a permanent DTC; clearing one DTC empties the records that name it. New API:
  `dtc_database_get_record()`, `dtc_database_restore_record()`.
- **They persist in NVM with the status bytes**: `dtc_mirror_flush_all()` and
  `dtc_mirror_clear_all()` also write the new key `NVM_KEY_DTC_RECORDS` (0x0007, 19 bytes,
  CRC-32), and `dtc_mirror_load()` restores it after a valid status mirror. A missing record
  (first boot after upgrading) loads as empty; a corrupt one applies nothing and returns
  `UDS_STATUS_ERR_NVM_DATA_CORRUPT`, which the generated init already treats as non-fatal.
  `NVM_SCHEMA_VERSION` is unchanged, so upgrading does not erase the store.

### Examples

- **`robot_joint_controller_ecu` is now queryable from the host and returns live values** (EDS#528).
  The five Axis 0 read DIDs (0xA000-0xA004) are `source: app` and are implemented by
  `src/joint_sim.c`, a deterministic simulated joint: position sweeps +/-90 degrees, velocity and
  torque follow it, motor temperature rises 1 degC/s from 30 degC and exceeds 85 degC 56 s after
  boot, which sets DTC 0xA00101 (status `0x2B`) and bit 4 of 0xA004. Before, every one of them
  returned zeros (0xA003 decoded to -40 degC). The two serial-number DIDs and the soft limits
  (+/-170 degrees) now have fixed values instead of zeros; `generated/` was regenerated and nothing
  in it is edited by hand. New `boards/native_sim/native_sim_socketcan.{conf,overlay}` bind `can0`
  to the host interface `zcan0`, which the loopback variant cannot do; the loopback variant is
  unchanged. The README now matches the YAML (it listed 8 DIDs, 4 DTCs and routines that were not
  in it), states the licence terms (free to build and run; regenerating needs a Developer licence)
  and the test boundary (`native_sim` only; no physical joint, motor or encoder validated). The
  YAML header no longer claims STM32H7 was tested.

### Codegen

- **A YAML with a null `dtcs:` or `dids:` section now gets a validation error instead of a traceback**
  (EDS#532). A section holding only comments is null; `main()` called `len()` on it before
  `validate_config()` ran. It now exits 1 with "'dtcs' must be a list (can be empty)". The schema types
  these as arrays, so null is not treated as empty: write `dtcs: []`. `routines:` already reached that message.
- **DTC `severity` is now the ISO DTCSeverity byte** (EDS#145, ISO 14229-1:2013 Annex D.3).
  `none` 0x01, `maintenance_only` 0x21, `check_at_next_halt` 0x41 (default),
  `check_immediately` 0x81; bit 0 is DTCClass_0 (unclassified). The templates used to write
  0x20 for `check_at_next_halt` and 0x40 for every other value, which mislabelled each one;
  nothing reported the byte until 0x19 0x08/0x09. Values that earlier docs, example YAMLs and
  the VS Code extension used are accepted as synonyms: `immediate_display`, `critical`
  (check_immediately); `check_at_next_halt_ecu_reset`, `high`; `medium` (maintenance_only);
  `low`, `no_sub_function` (none). Any other value is now a validation error (exit 1) instead of silently becoming
  0x40. `generated/` of every example is regenerated (`dtc_config.h`, `uds_init.c`,
  `tests/conftest.py`).

- **`source: app` on a DID: the application implements its handlers** (EDS-toolchain#201).
  `tools/codegen.py` and `tools/config_parser.py` accept `source: stub | app` (default `stub`)
  and pass `app_owned` to the templates, which then emit no backing store and no handler body
  for that DID; the application defines `did_read_<name>()` (and `did_write_<name>()` if
  writable). The registration row and the safety wrappers are unchanged, so session, security
  and length are checked before the application's function runs. Before this, a live read-only
  value could be set from app code only by making the DID writable over UDS or hand-editing
  `generated/`. An unknown `source` and `source: app` with `default_value` exit 1. Needs the
  matching EDS-toolchain templates. No change for existing configs: every example regenerates
  byte-identically (timestamps aside). `docs/AI_CONTEXT.md` Pattern 1 and `docs/llms.txt` used
  to describe a handler-name field codegen never read; both now show `source: app`.

#### Migration (EDS#145)

- **Regenerate** so the registered severity bytes are the ISO ones; nothing else in your
  generated code changes.
- **A DTC `severity` that is not one of the accepted values (four, plus synonyms) now fails codegen.**
- **FreeRTOS, customer NVM backend**: the stack now also writes key 0x0007. A backend that
  refuses it makes `dtc_mirror_flush_all()` return its error after the status mirror has been
  written.
- **Code that registers DTCs by hand** with `dtc_database_register()` and wants 0x07/0x08/0x09
  to report a severity must pass the DTCSeverity byte (e.g. 0x41), not 0x00.

### CI

- **New job `example-robot-runtime`: runtime smoke of `robot_joint_controller_ecu`** (EDS#528). Builds
  the SocketCAN variant on `native_sim`, runs it on a `vcan` interface and checks over raw CAN
  frames (`scripts/smoke_robot_joint_ecu.py`) that 0xA000 is non-zero and that, once the simulated
  motor temperature passes 85 degC (about 56 s), `0x19 0x02` lists DTC 0xA00101. The loopback
  build of this example was already in the Zephyr examples matrix. No existing job is renamed, so
  no required status check changes; the new job is not required.

- **Weekly, report-only build against Zephyr `main` with warnings as errors**
  (`.github/workflows/zephyr-main-weekly.yml`). `ci.yml` stays the gate on Zephyr 3.7; this job
  builds `basic_ecu` (`native_sim`, `nucleo_h753zi`), `basic_ecu_doip` (`nucleo_h753zi` with and
  without the real NVS backend, and `xenvm`), `safeboot_ecu`, and the `native_sim` examples with
  `CONFIG_COMPILER_WARNINGS_AS_ERRORS=y`, runs the CAN state-change test, and sweeps every EDS
  translation unit for deprecation notices that system-header scoping hides (#524). It passes only
  if every listed build reports success. On a failed scheduled run it opens one tracking issue,
  "EDS breaks against Zephyr main", and closes it on the next pass. No EDS source or behaviour
  changes.

## [1.25.0] — 2026-10-25

### Highlights

- **`safeboot_ecu` builds again on Zephyr SDK 1.0.x** (#518). On Zephyr 4.4 and
  later (GCC 14) it did not build at all; it now does.
- **Builds with warnings as errors work on Zephyr 3.7, 4.4 and 4.5**
  (#512–#523). Zephyr 4.5 devicetree, bus-off and partition changes are handled,
  and the examples no longer fail inside Zephyr and HAL headers.

### Migration from 1.24.x

- **Example builds now treat Zephyr and HAL headers as system headers** (#515).
  The include directories Zephyr hands to an example's `app` target are marked
  system includes (`cmake/eds_third_party_headers.cmake`), so `-Wundef` (and any
  other warning) no longer fires inside Zephyr, module or STM32 HAL headers. It
  still fires in EDS headers and sources. If you copied an example's
  `CMakeLists.txt` or rely on warnings from those third-party headers, expect
  them to disappear; the object code is unchanged.
- **If you copied a CAN overlay**, rename `bus-speed` to `bitrate` in your copy
  (#514). Zephyr 4.5 removed `bus-speed`; 3.7 and 4.4.1 accept `bitrate`.
- **CAN-only builds** now get `CONFIG_REBOOT=y` by default (#512); a build that
  sets it off explicitly is refused.

### Fixed

- **`safeboot_ecu` builds on Zephyr 4.4+ (SDK 1.0.x)** (#518). `examples/safeboot_ecu/src/main.c`
  called `uds_service_0x34_pending_tick()` without including `services.h`. GCC 14 (Zephyr SDK
  1.0.x, used by Zephyr 4.4 and 4.5) makes an implicit function declaration a **hard error even
  without warnings as errors**, so on 4.4.1 and 4.5 the example did not build at all; on 3.7
  (SDK 0.16.8, GCC 12) it was only a warning. The header is now included. No object-code change
  on 3.7.

- **Zephyr 4.4+: the real NVS backend no longer includes the deprecated `<zephyr/fs/nvs.h>`** (#520).
  `platform/zephyr/nvm_store.c` includes `<zephyr/kvss/nvs.h>` from Zephyr 4.4 and the old header
  before; the NVS API itself is unchanged. The legacy header raised a deprecation error under
  warnings as errors. Object code unchanged on 3.7.

- **`ardep_ecu` builds with GCC 15 and warnings as errors** (#519). Its fixed-width DID fields
  (the 17-byte VIN, the 8-byte serial, the 11-byte part number, the 5-byte supplier id) are
  initialised from strings with no room for a terminator, which GCC 15 reports with
  `-Wunterminated-string-initialization`. They are now marked `nonstring` (accepted by GCC 12,
  14 and 15). Same widths, same bytes.

- **Zephyr 4.5: the CAN overlays no longer use the removed `bus-speed` property** (#514).
  Zephyr 4.5 removed `bus-speed` from the CAN controller binding, so
  `boards/native_sim/native_sim.overlay` and the native_sim overlays of `bms_ecu`,
  `motor_controller_ecu`, `sensor_ecu` and `robot_joint_controller_ecu`, and the
  `ardep_ecu` ARDEP overlay, stopped configuring. They now set `bitrate`, which Zephyr
  3.7 and 4.4.1 also accept; the compiled CAN controller config is byte-identical
  (500000 bit/s) on both. `docs/INTEGRATION_GUIDE.md` shows `bitrate`. If you copied
  one of these overlays, rename the property in your copy.

- **Zephyr 4.4+: no more `FIXED_PARTITION_*` deprecation errors** (#516). Zephyr 4.4
  renamed `FIXED_PARTITION_DEVICE/OFFSET/SIZE/ID` to `PARTITION_*` and made the old names
  deprecated macros (an error with warnings as errors). New `platform/zephyr/eds_partition.h`
  provides `EDS_PARTITION_DEVICE/OFFSET/SIZE/ID`: `PARTITION_*` from Zephyr 4.4, the old
  names before. `basic_ecu`, `basic_ecu_cda_demo`, `safeboot_ecu`, `zephyr_flash_ops.c` and
  `zephyr_mcuboot_image_policy.c` use it. The object code is unchanged on Zephyr 3.7.

- **Builds with `CONFIG_COMPILER_WARNINGS_AS_ERRORS=y` no longer fail inside Zephyr and HAL headers** (#515).
  The examples set `-Wundef` (MISRA C:2012 Rule 20.9) on the Zephyr `app` target, so GCC also
  applied it to every Zephyr, module and STM32 HAL header EDS code includes, and those headers
  use undefined macros in `#if` on purpose (`CONFIG_FLASH_MAP_LABELS`,
  `USE_HAL_RAMECC_REGISTER_CALLBACKS`, ...). With warnings as errors the build failed on
  Zephyr 3.7, 4.4.1 and 4.5. `-Wundef` stays, scoped to EDS code: the include directories
  Zephyr hands to the app are now system includes for that target
  (`cmake/eds_third_party_headers.cmake`, used by every example that sets the flag). An
  undefined macro in an EDS header or source still fails the build. MISRA evidence
  (`misra_analysis.py`) is unchanged.

- **Zephyr 4.5: the CAN bus-off handler no longer uses a deprecated call** (#513).
  `platform/zephyr/zephyr_can.c` registered its bus-off handler with
  `can_set_state_change_callback()`, which Zephyr 4.5 deprecates. A build with
  warnings as errors (`CONFIG_COMPILER_WARNINGS_AS_ERRORS=y`, or twister) failed
  on it. On Zephyr >= 4.5 EDS now registers a caller-owned
  `struct can_state_change_callback` with `can_add_state_change_callback()`; a
  failed registration makes `zephyr_can_platform_init()` return
  `UDS_STATUS_ERR_PLATFORM`. The handler logic (bus-off flag, `irq_lock`
  protection) is unchanged. **Behaviour is unchanged on Zephyr 3.7 and 4.4.x:**
  the code path is the same call, and the object code of `zephyr_can.c` is
  identical before and after. New test `tests/zephyr_can_state` checks on every
  line that the handler is registered and sets and clears the flag when a state
  change is delivered; CI runs it on native_sim.

- **Zephyr CAN builds link on boards that do not set `CONFIG_REBOOT`** (#511).
  ECUReset on Zephyr calls `sys_reboot()` on the CAN path too
  (`platform/zephyr/zephyr_port.c`, `zephyr_platform_api.c`), but EDS's
  Kconfig turned `REBOOT` on only for socket builds (#434). A CAN-only build
  on a board with no reboot default (Zephyr's `xenvm`, or native_sim without
  its board conf line) failed with `undefined reference to 'sys_reboot'`.
  `REBOOT` now defaults to on for every EDS Zephyr build, and both files
  refuse to build with it explicitly off. CI builds `basic_ecu` on native_sim
  with the board conf's `CONFIG_REBOOT=y` removed. Board confs that set it
  (native_sim, frdm_mcxn947, mr_canhubk3) are unaffected.

## [1.24.0] — 2026-10-22

### Migration from 1.23.x

- **Flash and timing on STM32H7 and `basic_ecu_doip`.** Canaries are now on for
  nucleo_h743zi/h753zi (and `safeboot_ecu`'s copies) and for `basic_ecu_doip`.
  Expect roughly +25% flash and up to +54% on CAN-path timings (DoIP steady-state
  maximum about +47%); `docs/PERFORMANCE.md` has figures with and without. Check
  your flash and timing margins before upgrading.
- **Root `CMakeLists.txt` is gone** (#507). It no longer configured for any
  board. Build from an example's own `CMakeLists.txt`; integrations that wire
  EDS sources into their own application are unaffected.
- **NVM on nucleo_h743zi/h753zi `basic_ecu`** now uses the append-only backend
  (#504). Existing NVS contents were never readable there (mount failed on every
  boot), so there is nothing to migrate.

### Changed

- **Stack canaries are on for nucleo_h743zi and nucleo_h753zi.** The board
  confs, and `safeboot_ecu`'s copies, forced `CONFIG_STACK_CANARIES=n`
  because the board supposedly had no RNG. That was stale: the confs enable
  `ENTROPY_GENERATOR` and the overlays the STM32 RNG. The RNG driver
  initialises at `PRE_KERNEL_1` and implements `entropy_get_entropy_isr()`,
  so the kernel seeds the canary from it. The override and its
  `CONFIG_EDS_REQUIRE_STACK_CANARIES=n` opt-out are gone; the canary guard
  now applies to these boards. Checked on a NUCLEO-H753ZI: the canary
  differs on every boot, and a deliberate stack buffer overrun stops the
  system with a stack-check fatal error. On Zephyr 3.7 canaries mean
  `-fstack-protector-all`: `basic_ecu` grows by about 22 KB of flash (+25%),
  and the CAN-path timings in `docs/PERFORMANCE.md` rise by up to 54%. That
  page now gives figures measured with canaries on, plus the figures without.
- **`basic_ecu_doip` now builds with stack canaries.** Its `prj.conf` never
  requested them, although its NUCLEO-H753ZI conf says not to disable them
  and its native_sim confs turn them off. It now sets
  `CONFIG_STACK_CANARIES=y` and `CONFIG_EDS_REQUIRE_STACK_CANARIES=y`, like
  the other examples, and the NUCLEO conf sets `ENTROPY_GENERATOR=y`
  explicitly instead of relying on `NETWORKING` selecting it. Checked on a
  NUCLEO-H753ZI: the canary differs on every boot, including after a power
  cycle, and the DoIP smoke (routing activation, TesterPresent, session
  control, every DID, SecurityAccess) passes with no watchdog reset. The
  NUCLEO image grows by about 44 KB of flash (+27%). The DoIP timings in
  `docs/PERFORMANCE.md` §4 were re-measured with canaries on and off: the
  steady-state maximum rises by about 47%. The DoIP margins there now use
  the example's own 25 ms P2. The native_sim builds keep canaries off, and
  their loaded image is unchanged. A native_sim build that passes neither
  native_sim conf now gets canaries.

### Removed

- **The repository-root `CMakeLists.txt`** (#507). It described itself as a
  Zephyr application, but it no longer configured for any board: there is no
  root `prj.conf`, and the root `Kconfig` it would use as the application's
  never sources Zephyr's. EDS is a Zephyr module (`zephyr/module.yml`
  registers its `Kconfig` only), and every documented and CI build uses an
  example's own `CMakeLists.txt`. That does not change. Integrations that
  wire EDS sources into their own application, as `docs/INTEGRATION_GUIDE.md`
  describes, are unaffected.

### Fixed

- **`basic_ecu` on nucleo_h743zi/h753zi now keeps its NVM state across a
  reset** (#504). It used the NVS backend, whose 16-bit sector size cannot
  hold STM32H7's 128 KB sectors, so `nvs_mount()` failed on every boot. The
  SecurityAccess failed-attempt counter and the DTC mirror were therefore lost
  on each reset: two wrong keys, a reset and a third wrong key gave NRC 0x35
  instead of locking out. It now uses the append-only backend that
  `safeboot_ecu` uses on these boards (#304), with the same partition, and
  feeds the watchdog across its bank erase. The first boot on an erased
  partition takes a few seconds longer while the banks are formatted.

## [1.23.0] — 2026-10-21

### Migration from 1.22.x

Three new build guards can stop a build that passed on 1.22.x. Each fails with
a message naming the symbol; none changes a shipped binary.

- **Deprecated Kconfig symbol in a `.conf`** (#498). Replace it, for example
  `CONFIG_POSIX_MAX_FDS` with `CONFIG_ZVFS_OPEN_MAX`. On Zephyr 4.4 the old
  symbol is rejected anyway.
- **`CONFIG_NEWLIB_LIBC=y` without newlib in the toolchain** (#498), as with
  Zephyr SDK 1.0.x. Install a toolchain with newlib, or set
  `CONFIG_NEWLIB_LIBC=n` and `CONFIG_EDS_REQUIRE_NEWLIB=n` to accept picolibc.
- **`CONFIG_STACK_CANARIES=y` that does not take effect** (#500, #501): no
  entropy driver, enabled only through `TEST_RANDOM_GENERATOR`, or seeded by
  virtio-rng. Use a board with a real entropy source. To build without
  canaries, set `CONFIG_STACK_CANARIES=n` and
  `CONFIG_EDS_REQUIRE_STACK_CANARIES=n`. The virtio-rng case is refused even
  with that opt-out.

### Fixed

- **`basic_ecu_doip` configures on Zephyr 4.4** (#498). Its `prj.conf` set
  `CONFIG_POSIX_MAX_FDS`, which Zephyr deprecated in 3.7 and has since
  removed, so Kconfig rejected the build. It now sets `CONFIG_ZVFS_OPEN_MAX`,
  which exists in both versions. CI now fails if any EDS `.conf` sets a
  Kconfig symbol the pinned Zephyr marks deprecated
  (`scripts/verify_no_deprecated_kconfig.py`).
- **A conf that asks for newlib no longer gets picolibc silently** (#498).
  Kconfig drops `CONFIG_NEWLIB_LIBC=y` with only a warning when the toolchain
  has no newlib, as with Zephyr SDK 1.0.x. Confs that set it now also set the
  new `CONFIG_EDS_REQUIRE_NEWLIB`, and the build fails if newlib did not
  result. To accept picolibc on such a toolchain, set
  `CONFIG_NEWLIB_LIBC=n` and `CONFIG_EDS_REQUIRE_NEWLIB=n`. The libc of every
  build on Zephyr 3.7 is unchanged. native_sim is exempt, because its host
  toolchain never has newlib; it always linked picolibc despite the
  `NEWLIB_LIBC=y` in its confs. Those confs now say `CONFIG_PICOLIBC=y`.
- **A conf that asks for stack canaries no longer loses them silently.**
  `CONFIG_STACK_CANARIES=y` depends on an entropy driver, and Kconfig drops
  it with only a warning on boards without one. Confs that request canaries
  now also set the new `CONFIG_EDS_REQUIRE_STACK_CANARIES`. The build then
  fails if canaries were dropped, are enabled only through
  `TEST_RANDOM_GENERATOR`, or would be seeded by virtio-rng. virtio-rng
  initialises after Zephyr seeds the canary and has no ISR API, so the
  canary comes from a cycle-counter fallback. The board confs that already
  turn canaries off (nucleo_h743zi/h753zi, frdm_mcxn947, mr_canhubk3,
  safeboot_ecu's nucleo confs) now opt out explicitly. Every shipped binary
  is unchanged. native_sim is exempt.

- **Canaries seeded by virtio-rng are refused even with the opt-out** (#501).
  On Zephyr 4.x the canary levels are members of an optional choice, so a
  board's `CONFIG_STACK_CANARIES=n` after an earlier fragment's `=y` leaves
  canaries on. With `CONFIG_EDS_REQUIRE_STACK_CANARIES=n` that passed
  silently, and with a virtio-rng `zephyr,entropy` the canary is seeded from
  `k_cycle_get_32()`. That combination now fails the build whatever the
  opt-out says. The guard also recognises 4.x's other canary levels
  (`REQUIRES_STACK_CANARIES`), and the Kconfig help states the 4.x rule.

## [1.22.0] — 2026-10-19

### Changed

- **The robustness phases' last ECUReset and DTC tests now run against the
  C stack, and sensor_ecu's firmware tests run at all** (EDS-toolchain#182,
  #183, #185). With the harness from the matching EDS-toolchain release:
  - An ECUReset reboots the harness. Session and unlock start over, while
    the SecurityAccess attempt counter and DTC status survive in its NVM, as
    on a generated ECU.
  - DTC status can be set the way an application monitor sets it
    (`robustness_backend.set_dtc_status()`).
  - sensor_ecu has a host stand-in for its sensor monitor.
  - `build_harness.sh` compiles the harness's NVM store and application
    stand-ins when present, and adds the example's `src/` to the include path.
  - In firmware mode the six phases give 205 passed / 0 xfail / 15
    simulator-only (was 190 / 0 / 30). The 15 left check the simulator model
    itself.
  - Both sensor_ecu suites reach their floor of 165 (they were BLOCKED). The
    generated `conftest_firmware.py` reconnects after a modelled reboot.
  - Published counts are unchanged.

- **DiagnosticSessionControl 0x04 (safetySystemDiagnosticSession) is opt-in
  per ECU** (#494). ISO 14229-1:2026 makes 0x04 optional, but every EDS ECU
  accepted it. In it, everything gated on a non-default session is reachable,
  so it was a session nobody asked for that granted extended-level access.
  - It is now off after `uds_session_init()`, and `10 04` is answered NRC 0x12.
  - Enable it with `ecu: {sessions: {safety_system: true}}` in
    `diagnostics_config.yaml`; the generated init calls the new
    `uds_session_set_safety_system_enabled()`. A hand-written init can call
    that function directly.
  - Codegen now refuses a DID or routine with `min_session: safety_system`
    while the session is off.
  - **Integrators:** a `10 04` that used to work gets 0x12 until enabled. No
    shipped example used it. The generated tests' simulator follows the same
    setting (EDS-toolchain), which removes the last two known divergences in
    robustness phases B and G.

- **Robustness phases B/C/E/G/H/I can now be judged by the compiled C stack**
  (#474). With `--can-interface=firmware` (Professional, needs the harness),
  `_sim()` starts a fresh harness process and `_req()` sends the same PDUs to
  it. 190 of the 220 tests run against the stack: 172 pass, and 18 are
  stack/simulator divergences, each a strict xfail naming its issue (#484–#487,
  EDS-toolchain#178–#181). The other 30 are marked simulator-only, each with a
  reason (for example DTC status injection, EDS-toolchain#183, or post-reset
  state, EDS-toolchain#182). Tests no longer read or write simulator state:
  they reach and observe it through UDS. Simulator mode, public CI and the
  published test counts are unchanged.

### Fixed

- **SecurityAccess and RoutineControl now follow ISO 14229-1:2026** (#484,
  #486, #487, #492), checked against the standard's text:
  - **sendKey for a level with no pending seed** (seed requested for level 1,
    key sent for level 2) is NRC **0x24**, not 0x31 (Table 45 reserves 0x31
    for an invalid securityAccessDataRecord). It still uses up an attempt
    (P4-SEC-01). #487.
  - **The suppress bit works on SecurityAccess (0x27) and RoutineControl
    (0x31).** Both have a SubFunction (Tables 41, 425/426), and Table 10
    requires the suppress bit for every SubFunction value. They were
    registered without it, so `27 81` and `31 81` got NRC 0x12. Now the
    request is executed and the positive response suppressed. Responses echo
    bits 6–0. #486.
  - **RoutineControl checks the routineIdentifier before the SubFunction**
    (Figure 31): `31 04` on an unknown routine is 0x31, not 0x12. #492.
  - **requestRoutineResults before startRoutine, and stopRoutine on a routine
    that isn't running, are NRC 0x24** (Table 430). The first used to get a
    positive response. The routine database keeps a started/active flag per
    routine. Results stay available after a stop, and restarting a running
    routine stays allowed. New API: `routine_database_get_state()`,
    `routine_database_set_state()` and `routine_database_reset_state()`. An
    application whose routine ends on its own may clear `ROUTINE_STATE_ACTIVE`.
    New status `UDS_STATUS_ERR_REQUEST_SEQUENCE` maps to 0x24. #484.
  - **Integrators:** a tester that sent `31 03` without a start now gets
    `7F 31 24`, and one that relied on `27 81`/`31 81` being rejected now
    gets the service executed.
  - The generated tests and their simulator are aligned (EDS-toolchain), and
    a request-by-request comparison of the simulator against the compiled
    stack shows no other difference in the services they cover. In
    `--can-interface=firmware` mode, basic_ecu's robustness phases now give
    188 passed, 2 known divergences and 30 simulator-only tests (was 173 / 17
    / 30). Published test counts are unchanged.

- **SecurityAccess answers NRC 0x12 for an unsupported securityAccessType**
  (#485). Any odd sub-function was treated as a requestSeed. When the seed
  algorithm then refused the level, the request got 0x22 conditionsNotCorrect
  (since #446), e.g. `27 05` (level 3, not defined), `27 43`, `27 7F`. ISO
  14229-1 answers an unsupported securityAccessType with 0x12, which is also
  suppressed on functional requests. The built-in algorithm now reports an
  undefined level as `UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP`, and
  `uds_security_request_seed()` passes it through. Every other seed failure
  is still 0x22. **Integrators with their own `seed_generate_cb`:** return
  `UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP` for a level you don't support to get
  0x12. The generated tests' simulator is aligned (EDS-toolchain), so robustness
  phase I's former divergence now passes against the C stack (173 pass).

- **Phase F's gcc check passes for `sensor_ecu` and `sensor_ecu_freertos`**
  (#488). Since #350 their generated handlers include `src/sensor_ecu.h`, but
  `test_generated_c_syntax_clean` only put `generated/` on the include path.
  The check now adds the example's `src/` after it. Public CI never saw this,
  because Phase F skips without the toolchain templates. Building the harness
  for these examples is a separate issue (EDS-toolchain#185).

- **`docs/Safety_Model.md` is the single home of the safety model**
  (EDS-Safety#34). The Professional safety repository kept a second copy that
  had drifted; it is retired, and its one unique section, the RTM revision
  history, is now §12.1 here. The §12 RTM row no longer claims "Partial" with
  a stale requirement list: it points at the CSV, which holds the counts.
- **`safeboot_ecu` README: the TransferData block counter wraps 0xFF → 0x00**
  (#481), as the stack has done since #433. The README still said 0xFF → 0x01
  with 0x00 invalid, so a tester following it got `7F 36 73` on block 257 of
  any image over about 64 KB.
- **A firmware update too large for MCUboot's swap-using-move is refused at
  RequestDownload, instead of reported done and never installed** (#436).
  `zephyr_flash_ops.c` advertised the whole `image_1` partition as the
  download region. Swap-using-move needs one free sector for the move plus the
  trailer sectors, so on `safeboot_ecu`'s NUCLEO-H753ZI layout (768 KB slots of
  6 × 128 KB sectors) it can install at most 512 KB. A 600 KB signed image
  transferred, verified at 0x37 and armed the swap; MCUboot then logged `Not
  enough free space to run swap upgrade` and kept running the old image, while
  the tester had been told the update succeeded. With MCUboot in swap-using-move
  mode (`CONFIG_MCUBOOT_BOOTLOADER_MODE_SWAP_WITHOUT_SCRATCH`, the Zephyr
  default, or `..._SWAP_USING_MOVE`) the download region is now that capacity,
  so 0x34 answers NRC 0x31 for a larger `memorySize`. New
  `uds_mcuboot_swap_move_capacity()` / `uds_mcuboot_swap_move_trailer_size()`
  in `platform/uds_mcuboot_image.c` mirror MCUboot v2.1's `swap_run()` check.
  **Integrators:** if MCUboot is built with a non-default `BOOT_MAX_IMG_SECTORS`,
  define `EDS_MCUBOOT_MAX_IMG_SECTORS` to match. Other MCUboot modes are
  unchanged.

### Security

- **A SecurityAccess key longer than 255 bytes is a wrong-length key** (#478).
  `service_0x27.c` truncated the key length to `uint8_t`, so a 262-byte sendKey
  was checked as a 4-byte key: a 260-byte key whose first 4 bytes were correct
  unlocked the level. The correct key was still required, so this was not an
  authentication bypass, but a malformed request was accepted. The length now
  saturates, and such a request answers 0x35 like any other wrong-length key.
- **Documented: a wrong-length key answers 0x35, not ISO 14229-1's 0x13** (#475).
  Unchanged behaviour since v1.7.0, now recorded as a deliberate deviation in
  `SECURITY.md` with its rationale (a distinct NRC would reveal the key length)
  and pinned by a unit test.

## [1.21.0] — 2026-10-18

Fixes from the 2026-10-16 validation campaign (F4, F5, F7, F11, F14, F15, and
the EDS half of F1). Goes with EDS-toolchain's matching template fixes.

### Changed

- **codegen rejects a writable DID the stack can never write** (F7/F14 —
  exit 1, founder decision 2026-10-16). WriteDataByIdentifier is gated at
  service level before any DID check (`core/uds_access_table.c`): a
  non-default session and SecurityAccess level 1 as the active level. So
  `access: write` with `min_session: default`, or `write_security_level`
  above 1, could only ever be answered 0x7F or 0x33. **Check your configs:**
  set such DIDs to `min_session: extended` and `write_security_level: 1`.
  `examples/vehicle_state_ecu` shipped two (0x0C00, 0x0D00), now extended
  (one `min_session` covers reads too; its campaigns already enter extended
  first); `docs/AI_CONTEXT.md` recommended level-2 writes three times.

### Fixed

- **Generated test suites and the robustness campaign match the 1.20.0 stack**
  (F1/F15). `examples/*/generated/tests/` regenerated with EDS-toolchain's
  fixed templates; the generated firmware suite failed 48 tests across all 14
  examples against the 1.20.0 stack. In `basic_ecu`'s robustness phases and
  phase-1 edge cases, 28 tests asserted behaviour the stack no longer has, or
  never had, and passed only against the inline simulator, which modelled the
  same old answers. They now expect what the stack does, and every protocol test
  in `basic_ecu/generated/tests` passes against the compiled harness (603/0,
  `--can-interface=firmware`). No test was added or removed; the published
  counts are unchanged. `docs/TESTING_STRATEGY.md` now states that the
  protocol phases verify the simulator model, and how that model is now tied to
  the stack.
- **INSTALL.md Step 5 deleted the test suite Step 6 runs** (F4). The optional
  `--sovd` command reran codegen into the same `--out` without `--test-gen`,
  and codegen's reconcile step (EDS#292) removed the 36-file suite. `--sovd` is
  now added to the same command, with a note on why.
- **The RTM was described as "30 requirements … all COVERED"** in INSTALL.md
  (both ZIPs), `docs/Safety_Model.md` and README ("14 rows"), against a shipped
  matrix of 36 rows with REQ-TIMING-001 PARTIAL (F5). The docs now describe the
  RTM without restating its counts, and a test keeps it that way. Stale safety
  document revisions in `docs/Safety_Model.md` and README are corrected the
  same way.
- **INSTALL.md's `eds_ai.py status` example** printed v1.0.0; the tool prints
  the product version (F11).

## [1.20.0] — 2026-10-16

### Migration from 1.19.x

This release brings EDS's behaviour in line with the licensed ISO 14229-1:2026
and ISO 15765-2:2024 texts. Most changes are NRC values a tester sees. Check
these before upgrading:

**Build and API (act on these)**
- Custom DoIP bindings must implement `eds_doip_platform_ops_t.ecu_reset`, or
  `eds_doip_register_platform()` fails (`#434`). Zephyr DoIP builds default
  `CONFIG_REBOOT=y`.
- `CONFIG_ISOTP_TIMEOUT_*` and `CONFIG_ISOTP_TX_PADDING[_BYTE]` are now read
  (`#455`): a value set in `prj.conf` takes effect. ISO-TP timeouts default to
  1000 ms (were 25/25/75/150 ms, `#453`).
- `CONFIG_UDS_SESSION_S3_TIMEOUT_MS`, `CONFIG_UDS_SECURITY_MAX_ATTEMPTS`,
  `CONFIG_UDS_SECURITY_LOCKOUT_MS` are removed. They never had an effect; set
  these in `diagnostics_config.yaml`. Zephyr only warns for a leftover
  assignment, so check your build log.
- `dtc_database_set_status()` returns `UDS_STATUS_ERR_CONDITIONS_NOT_MET`
  while ControlDTCSetting is off (`#448`). Application code calling it should
  expect that.

**Behaviour a tester sees**
- DTC status is 0x50 after registration and after every clear, not 0x00
  (`#448`).
- Every DiagnosticSessionControl re-locks SecurityAccess, also between
  non-default sessions, and aborts any transfer. A tester that re-sends
  `10 02` as a keep-alive mid-download now ends the download; use
  TesterPresent. A return to the default session also resets
  CommunicationControl and ControlDTCSetting.
- Download: `maxNumberOfBlockLength` is SID + counter + data (one byte more
  than before). A second RequestDownload during a download is 0x22. A
  repeated TransferData block is accepted.
- NRC changes, per the standard's NRC tables and figures:

  | Service | Case | Was | Now |
  |---|---|---|---|
  | 0x19 | mask 0x00 | all DTCs | none |
  | 0x19 | 0x04/0x06 with a record number other than 0xFF | fabricated record | 0x31 |
  | 0x19 | trailing byte | accepted | 0x13 |
  | 0x22 | one unsupported DID among supported ones | 0x31 | DID skipped |
  | 0x22 | DID condition failure / response too long | 0x31 / 0x13 | 0x22 / 0x14 |
  | 0x27 | requestSeed / sendKey during the delay | 0x36 | 0x37 / 0x24 |
  | 0x27 | seed generation failure | 0x24 | 0x22 |
  | 0x28 | reserved communicationType bits | accepted | 0x31 |
  | 0x2A | unsupported transmissionMode | 0x12 | 0x31 |
  | 0x2A | unsupported pDID / scheduler full | 0x31, partly scheduled | skipped / 0x31, none scheduled |
  | 0x2E | read-only or session-restricted DID | 0x22 | 0x31 |
  | 0x2F | unsupported controlParameter / DID not in session | 0x12 / 0x22 | 0x31 |
  | 0x31 | routine not available in the session | 0x7F | 0x31 |
  | 0x37 | incomplete transfer | 0x31 | 0x24 |
- ISO-TP now ignores frames the standard says to ignore: a First Frame
  shorter than 8 bytes or announcing fewer than 8 bytes, a short Consecutive
  Frame mid-message, and a Single Frame that is neither padded nor optimised
  (`#452`). A tester that sends such frames will see no answer.

**New, opt-in**
- Functional addressing (`#444`, `#445`): set
  `isotp_cfg_t.functional_rx_can_id` and dispatch with
  `uds_server_process_request_ex()`. Off by default; nothing changes until set.

### Added

- **Functional addressing, opt-in** (`#444`, `#445`; ISO 14229-1:2026 §7.7).
  New `isotp_cfg_t.functional_rx_can_id` (0 = none, the default: behaviour
  unchanged), `isotp_get_rx_addressing()` and
  `uds_server_process_request_ex()`. With a functional ID configured:
  functional requests get no NRC 0x11/0x12/0x31/0x7E/0x7F (§7.7.1,
  Table 4); a functional Single Frame (the `3E 80` keep-alive) is delivered
  from its own buffer, so a physical multi-frame reception in progress
  survives it (§7.7.6); a functional FF/CF/FC is ignored. The FreeRTOS poll
  task passes the addressing through. Generated `uds_init.c` does not set
  the functional ID yet.
- **`CONFIG_ISOTP_RX_PADDING_MODE`** (`#452`): which Classic CAN Single
  Frames are accepted: padded or optimised (0, default), padded only (1),
  optimised only (2).

### Changed

- **ISO-TP timeouts default to ISO 15765-2:2024's 1000 ms** (`#453`). N_As,
  N_Ar, N_Bs and N_Cr were 25/25/75/150 ms. Table 22 sets 1000 ms as a lower
  limit (a timeout fires between 1000 and 1500 ms), so EDS aborted transfers
  with slower but conformant peers. Kconfig ranges now reach 1500 ms; values
  below 1000 remain possible for networks that mandate shorter timing.
- **`CONFIG_ISOTP_TIMEOUT_*` and `CONFIG_ISOTP_TX_PADDING[_BYTE]` now take
  effect** (`#455`). They were never read: `isotp.h` used unprefixed names.
  The examples' pinned `CONFIG_ISOTP_TIMEOUT_*=150/75/25` were therefore
  no-ops, and they're removed so the examples use the ISO defaults.
  **Integrators who set these symbols get those values from now on.** Added
  `CONFIG_ISOTP_TIMEOUT_AR_MS`. The three UDS Kconfig symbols that were also
  never read are removed (see Removed).
- **`eds_doip_platform_ops_t` has a required `ecu_reset` member** (`#434`).
  A custom DoIP binding without it now fails
  `eds_doip_register_platform()`, the same rule `uptime_ms` follows since
  #412. Migration: implement it as nvm flush, a short grace delay, then
  `eds_platform_ecu_reset()`, as `transport/doip/zephyr_lwip.c` does.
- **Zephyr DoIP builds now default `CONFIG_REBOOT=y`** (`#434`), the same
  way `NET_CONTEXT_SNDTIMEO` is defaulted: the binding's reset ends in
  `sys_reboot()`. `zephyr_lwip.c` refuses to build with it explicitly off.

### Fixed

- **`zephyr_flash_ops.c` no longer warns on every secure-boot build** (`#432`):
  the unused `sp_registered_ops` declaration is removed.
- **DID-based services check "supported in the active session" first, per
  the ISO 14229-1:2026 NRC figures** (`#465`, `#466`, `#467`, `#468`,
  `SEC-PDID-ACCESS-01`).
  - ReadDataByIdentifier (Figure 21): a DID that isn't supported in the active
    session is skipped instead of failing the whole request. NRC 0x31 only if
    none is supported. A DID condition failure is 0x22 (was 0x31), and a
    response over the transport limit is 0x14 (was 0x13).
  - ReadDataByPeriodicIdentifier (Figure 24):
    - an unsupported transmissionMode is 0x31 (was 0x12);
    - `2A 04` with no pDID stops all;
    - an unsupported pDID is skipped;
    - if the scheduler can't take every supported pDID, the answer is 0x31
      and none is scheduled (§10.5.1);
    - each pDID gets the same session and security check as
      ReadDataByIdentifier, and a subscription stops once its DID is no longer
      readable (e.g. security re-locked by a session change);
    - pDID 0x00 (DID 0xF200) now works.
    - New `uds_periodic_free_slots()`, `uds_periodic_is_subscribed()` and
      `uds_periodic_set_access_ctx()`.
  - InputOutputControlByIdentifier (Figure 30): an unsupported
    inputOutputControlParameter is 0x31 (was 0x12; the service has no
    SubFunction). A DID that isn't IO-controllable or isn't available in the
    session is 0x31 (was 0x22). These checks come before the length and
    security checks.
  - RoutineControl (Figure 31): a routine not available in the active session
    is 0x31 (was 0x7F).
- **CommunicationControl conformance** (`#447`, ISO 14229-1:2026 §9.5).
  communicationType is validated against Annex B Table B.1: bits 1-0 = 0 or
  any bit 3-2 set is NRC 0x31 (EDS passed every value to the platform). A
  platform callback can now answer `UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE` for a
  subnet the node doesn't have, also 0x31 (any other callback error stays
  0x22). The minimum length is checked before the SubFunction and the total
  length after it (Figure 6), so a 5-byte controlType 0x04/0x05 request gets
  0x12, not 0x13.
- **ISO-TP receive validation per ISO 15765-2:2024 §9.6** (`#452`). Ignored,
  without sending an FC: an FF with CAN_DL < 8, an FF with FF_DL below
  FF_DLmin, an escape FF with FF_DL <= 4095. A CF shorter than RX_DL is
  ignored unless it is the last one and carries every remaining byte (EDS
  used to take a short middle CF as fewer bytes). A Classic CAN SF that is
  neither padded nor optimised is ignored. The escape FF is now accepted on
  Classic CAN (§9.6.3.1), so a message over the buffer gets FC.Overflow
  instead of silence.
- **DTC status follows ISO 14229-1:2026 Annex D** (`#448`). Registration and
  every clear set status 0x50 (testNotCompletedSinceLastClear and
  testNotCompletedThisOperationCycle), not 0x00, and zero the
  fault-detection counter. `dtc_database_set_status()` returns
  `UDS_STATUS_ERR_CONDITIONS_NOT_MET` while ControlDTCSetting is off, so
  application status updates are refused, as D.2.1 requires; clears and the
  boot-time mirror load (new `dtc_database_restore_status()`) are not gated.
- **ReadDTCInformation conformance** (`#451`, §11.3).
  - Status-mask matching ANDs with the availability mask, so mask 0x00 matches
    nothing (it used to return every DTC). The availability mask is
    configurable: `CONFIG_UDS_DTC_STATUS_AVAILABILITY_MASK` (default 0xFF).
  - 0x04/0x06: EDS stores no snapshot or extended data, so a specific record
    number (including 0xFE) is NRC 0x31, and 0xFF returns the
    DTCAndStatusRecord alone (6 bytes, no fabricated record).
  - 0x14 reports only DTCs whose signed counter is 1..126, whether
    testFailed is set or not.
  - Each sub-function checks its exact request length (NRC 0x13).
- **SecurityAccess NRCs per Table 45** (`#446`). requestSeed during the delay
  is NRC 0x37 (was 0x36); sendKey during the delay is 0x24 (was 0x36; no
  seed can have been issued); a seed-generation failure is 0x22 (was 0x24).
- **WriteDataByIdentifier check order per Figure 27** (`#449`). A read-only
  DID, or one not writable in the active session, is NRC 0x31 (was 0x22); the
  length check (0x13) now comes before security (0x33).
- **ClearDiagnosticInformation clears only what was asked** (`#450`). Every
  non-zero groupOfDTC used to clear all DTCs, so clearing one repaired DTC
  erased every other fault record. Now (ISO 14229-1:2026 §11.2, Annex D.1):
  0xFFFFFF clears all non-permanent DTCs, positive even when none is stored;
  a registered DTC number clears that DTC; anything else (the reserved
  0x000000–0x0000FF range, functional groups EDS keeps no membership for,
  unknown codes) gets NRC 0x31 and clears nothing.
- **Download conformance** (`#442`, ISO 14229-1:2026 §14.2–§14.5).
  - RequestTransferExit on an incomplete transfer is NRC 0x24 (was 0x31,
    Table 459).
  - `maxNumberOfBlockLength` is the complete TransferData message length,
    SID + counter + data (Table 443). It was capacity + 1, so EDS advertised
    one byte less than its definition. A longer TransferData request is now
    NRC 0x13. Upload responses fit the advertised length exactly.
  - A RequestDownload while a download or its erase is active is NRC 0x22
    (Table 444); it used to pre-empt it.
  - Every session transition (DiagnosticSessionControl, S3 timeout, DoIP
    disconnect) now aborts any transfer, so an abandoned download can't block
    the next one. New `uds_service_0x34_abort_transfer()`.
- **TransferData accepts a repeated block** (`#441`). ISO 14229-1:2026
  §14.4.4 Table 454: a request repeating the previous blockSequenceCounter
  "shall be accepted by the server". That's the client's retry after a lost
  positive response. EDS answered NRC 0x73, failing the whole transfer. A
  repeat now gets a positive response without re-writing (download) or
  resends the previous data (upload). Excess data now gets ISO's NRCs: a
  block after all memorySize data → 0x24, a block longer than what remains
  → 0x71 transferDataSuspended (was 0x31). The checks run in Figure 34's
  order.
- **Session transitions now follow ISO 14229-1:2026 §9.2.1** (`SEC-DSC-RELOCK-01`,
  `SEC-SESS-COMMRESTORE-01`). Every accepted DiagnosticSessionControl
  transition re-locks SecurityAccess: to the default session, and between
  non-default sessions, including a refresh of the active one. Previously
  only a return to default did. A refused transition keeps the active session
  and its security state (Table 24), and lockout counters are preserved.
  Every return to the default session (`10 01`, S3 timeout, DoIP disconnect)
  now also resets CommunicationControl and ControlDTCSetting, which three
  comments said happened but nothing did. Both are kept across non-default
  transitions.
- **The transfer CRC's documented algorithm was wrong.** The headers called
  the 0x37 CRC-32 "ISO 3309 / MPEG-2", and the safety traceability matrix
  "MPEG-2 polynomial 0x04C11DB7". The code implements **CRC-32/ISO-HDLC**
  (zlib's `crc32`: reflected, init and final XOR `0xFFFFFFFF`, check value
  `0xCBF43926`). CRC-32/MPEG-2 is unreflected with no final XOR and gives
  different values, so a tester built from the documentation would fail every
  0x37 CRC. Code unchanged; the comments now name the algorithm, and
  TC-0x37-017 pins its check value. It's the only test that catches a wrong
  algorithm: the others compute their expected CRC with the function under test.
- **TransferData block counter rollover** (`#433`): the expected
  blockSequenceCounter wrapped 0xFF → 0x01 and 0x00 was always refused.
  ISO 14229-1 rolls it over to 0x00. So every conformant tester, Xaloqi's
  own included, failed any download over 255 blocks (about 64 KB at
  256-byte blocks) with NRC 0x73. It now rolls over to 0x00, in upload as
  well as download. 0x00 is still refused as the first block after
  0x34/0x35, where 0x01 is expected. Found on NUCLEO-H753ZI during #425.
- **ECUReset over DoIP now resets** (`#434`): `service_0x11` only records
  the reset, and no DoIP path ever performed it, so `11 xx` answered
  `51 xx` and the ECU kept running. In a firmware update that meant the
  new image never reached the bootloader. The DoIP server now takes the
  pending reset (new `uds_server_take_pending_reset()`) once the response
  has been sent, or right away when it was suppressed, and calls the
  binding's new `ecu_reset` op. Both in-tree bindings flush NVM, wait
  `DOIP_RESET_TX_GRACE_MS` (50 ms) and reset through
  `eds_platform_ecu_reset()`.
- **S3 no longer runs out during a chunked erase** (`#435`): S3 was
  restarted only when a request arrived, so it kept counting through
  RequestDownload's response-pending phase. A tester pausing 1.5 s after a
  4 s erase lost the session, and at STM32H7's 4 s/sector worst case a
  multi-sector erase lost it before the `74`. `uds_service_0x34_pending_tick()`
  now restarts S3 on every frame it produces (each 0x78 and the final
  response), on CAN and DoIP alike.

### Removed

- **`CONFIG_UDS_SESSION_S3_TIMEOUT_MS`, `CONFIG_UDS_SECURITY_MAX_ATTEMPTS`,
  `CONFIG_UDS_SECURITY_LOCKOUT_MS`** (`#455`). They were never read; S3 and
  the lockout come from `diagnostics_config.yaml`. A `prj.conf` that still
  sets them now gets a Kconfig warning naming the symbol ("attempt to assign
  … to the undefined symbol") instead of being silently accepted. Zephyr warns
  but doesn't fail the build: check your build log for that line. The
  Kconfig header's claim that "the Kconfig value wins" is corrected, and
  `build_tests.sh` now fails if any Kconfig symbol has no consumer.

## [1.19.0] — 2026-10-15

### Added

- **`eds_doip_set_pending_callback()`** (`#423`): lets the DoIP server
  finish requests that answer NRC 0x78 (response pending) and complete
  later, one bounded step at a time. RequestDownload's chunked erase does
  this whenever the flash ops provide `erase_step_cb`
  (`zephyr_flash_ops.c`). Over DoIP nothing drove those steps, so the
  tester got 0x78 and never a final response, and no firmware download
  over DoIP could start. The server calls the callback inside the lock
  pair, checks in before each call, sends each frame, and stops at the
  final response or after `DOIP_MAX_PENDING_MS` (120 s). Not registering
  one changes nothing.
- **NUCLEO-H753ZI firmware-download bench** (`#423`):
  `-DDIAG_DOIP_FLASH_BENCH=ON` on `examples/basic_ecu_doip` makes
  RequestDownload / TransferData / RequestTransferExit write a 1 MiB
  partition in flash bank 2 over DoIP. Measured: 1 MiB erased in 6.6 s,
  transferred in 7.7 s on one connection, verified at 0x37, read back
  over SWD byte-identical, watchdog clean. Bench only; booting the image
  is `#425`.
- **`eds_elapsed_consume()` in `core/eds_elapsed.h`** (`#411`): the
  shared elapsed-time helper for poll loops that tick 1 ms timers. It hands
  out the ms elapsed since the last call, at most `cap_ms` per call. The
  rest is carried to later calls, not dropped, so a stall never makes S3
  run long. The carry saturates at `EDS_ELAPSED_MAX_CARRY_MS` (5 s), so a
  debugger halt is not replayed as a burst of ticks. Adopters (the DoIP
  examples, the FreeRTOS poll task) follow separately.
- **`platform/zephyr/nvm_store.c` now honours `eds_nvm_ops_t`** (`#304`,
  Stage 1): `eds_platform_cfg_t.nvm`, previously documented "Ignored on
  Zephyr", is forwarded by `eds_platform_init()` to the Zephyr NVM backend
  exactly as it already was for FreeRTOS, via the new
  `zephyr_nvm_store_register_ops()`. A Zephyr application that needs flash
  behaviour the built-in NVS backend cannot provide can now supply its own
  `read`/`write`/`is_ready`/`remove` callbacks without writing a whole
  replacement `nvm_store.c`. No ops registered (every existing Zephyr
  target, since none call `eds_platform_init()` as of this change) keeps
  the original built-in NVS behaviour exactly unchanged.
- **`eds_doip_set_checkin_callback()`** (`#399`): an optional callback the
  DoIP server loop calls on every wake — each accept poll, each
  `tcp_recv()` return, each frame dispatch — so an integrator can
  supervise `eds_doip_server_run()` itself, which a watchdog fed from
  another thread cannot. An idle server with no client still checks in on
  every `DOIP_ACCEPT_POLL_TIMEOUT_MS` wake, so it never looks hung.
  `DOIP_CHECKIN_MAX_WAIT_MS` gives the longest EDS-bounded wait between
  check-ins. Not registering one changes nothing.
- **`examples/basic_ecu_doip` is watchdog-supervised on NUCLEO-H753ZI**
  (`#399`). It arms the IWDG in `main()` and feeds it from the UDS tick
  task, only while the DoIP server loop keeps checking in through
  `eds_doip_set_checkin_callback()`. A wedged or exited DoIP thread now
  resets the board; an idle server does not. The board build now needs
  the new `boards/nucleo_h753zi/nucleo_h753zi_doip.overlay`, which enables
  the IWDG and the `watchdog0` alias. native_sim is unchanged (no watchdog,
  degraded mode logged).

### Changed

- **Breaking for out-of-tree DoIP bindings: `eds_doip_platform_ops_t` has a
  new required `uptime_ms` op** (`#412`). It returns uptime in ms and is
  used to measure connection lifetime. Both in-tree bindings set it to
  `eds_platform_uptime_ms`. A binding without it is refused by
  `eds_doip_register_platform()` (`UDS_STATUS_ERR_NULL_PTR`) at startup.
  This is intentional: a missing clock would otherwise give a lifetime
  bound that never fires.
- **A DoIP connection now lasts at most `DOIP_MAX_CONNECTION_LIFETIME_MS`
  (30 min) of wall time, busy or idle** (`#412`). This replaces the
  500-frame cap as the `#218` bound against one client holding the single
  connection slot. The idle limits cannot do that job: a client sending a
  frame every 0.9 s is never idle. Long sessions are cut at 30 min instead
  of ~17 min (TesterPresent every 2 s). Any fixed cap still cuts some
  legitimate workshop sessions; `#409` (evict only when another tester
  arrives) is the intended replacement.

### Fixed

- **`examples/motor_controller_ecu` answers diagnostic requests** (`#426`).
  Its diagnostics loop never read CAN RX, so no request was ever answered.
  It also never ticked ISO-TP, and it passed NULL to `uds_server_tick_1ms()`,
  so S3 and the SecurityAccess lockout never ran. This dates to the initial
  public release; CI only validated the example's generated files. The loop
  now drains CAN RX into ISO-TP and ticks by elapsed time
  (`eds_elapsed_consume()`). Measured on native_sim over SocketCAN: before,
  no response to anything; after, TesterPresent and a multi-frame VIN read
  are answered and S3 expires between 4.8 and 5.2 s.
- **Firmware downloads above ~750 KiB no longer reset the board at
  RequestTransferExit** (`#428`). `zephyr_flash_ops.c` reads back and CRCs
  the whole image at 0x37 with nothing feeding the watchdog. That takes
  34 ms per 256 KiB on STM32H753, past the 100 ms window for larger
  images (IWDG reset measured at 1 MiB). The read-back is now bridged by
  the same feed timer as an erase step (`#312`). This affects CAN secure
  boot as well as DoIP.
- **UDS timers on FreeRTOS run at the right speed at any tick rate**
  (`#411`, `#413`). The platform poll task that `eds_freertos_start()`
  creates for every FreeRTOS CAN integration, and the FreeRTOS examples' own
  tick loops, called the 1 ms tick functions once per `vTaskDelay(1)`, i.e.
  once per kernel tick. Below 1 kHz every timer (S3, SecurityAccess lockout,
  ISO-TP N_Cr/N_Bs/N_As, periodic scheduling) ran slow by
  `1000 / configTICK_RATE_HZ`, and above 1 kHz they ran fast. All now tick
  once per millisecond actually elapsed via `eds_elapsed_consume()`.
  Measured in QEMU (`basic_ecu_doip_freertos`, S3 = 5 s): before, S3
  expired between 45 and 52 s at 100 Hz, 16 and 17.5 s at 300 Hz, and
  before 2.6 s at 2000 Hz; after, between 4.8 and 5.2 s at 100, 300, 1000
  and 2000 Hz.
  `examples/basic_ecu_doip` (Zephyr) uses the same helper in place of its
  inline `#407` copy, and now carries time past its per-iteration cap
  instead of dropping it.
- **`CONFIG_WATCHDOG=n` builds no longer fail to link on boards whose
  devicetree enables a watchdog** (`#420`). `zephyr_wdt.c` now takes its
  documented degraded mode whenever watchdog support is not built.
  `examples/basic_ecu_doip` builds for FRDM-K64F as the README documents.
- **FreeRTOS `eds_platform_uptime_ms()` is exact at any
  `configTICK_RATE_HZ`** (`#418`). It multiplied ticks by
  `portTICK_PERIOD_MS`, the integer `1000 / configTICK_RATE_HZ`. At 300 Hz
  the clock ran ~10% slow, so S3 and every other timer ran long. Above
  1 kHz the period is 0 and the clock never advanced, so no UDS timer ever
  expired. It now computes `ticks * 1000 / rate` in 64-bit, like the lwIP
  port's `sys_now()`. Unchanged at the shipped 1 kHz.
- **DoIP firmware downloads above ~0.5 MB no longer fail** (`#412`). The
  server closed every connection after 500 frames, and each TransferData
  block is a frame. The close also reset session and SecurityAccess, so a
  download was cut off at about 500 blocks, and on hardware it looked like
  a tester hang. Measured on NUCLEO-H753ZI with 1 KiB blocks:
  before, the ECU closed the connection after 495 blocks; after, 2000 blocks
  (2 MB) completed on one connection with security still unlocked.

- **DoIP responses no longer wait ~40 ms for the tester's delayed ACK**
  (`#406`). Every DiagnosticMessage is answered with two writes, the
  0x8002 ack and then the response. With Nagle on, the response was held
  until the tester ACKed the first write, and a Linux tester delays that
  ACK by about 40 ms, so every back-to-back request took ~42 ms. Both
  bindings now set `TCP_NODELAY` on each accepted connection. Measured
  on hardware, back-to-back TesterPresent: 42.0 ms before, 1.1 ms
  after.
- **A DoIP tester that stops reading its socket can no longer stall the
  DoIP server indefinitely** (`SEC-DOIP-SEND-01`). Both bindings now set
  a send timeout (`DOIP_TCP_SEND_TIMEOUT_MS`, 2 s) on every accepted
  connection, and `doip_send_all()` no longer retries a failed
  `tcp_send()`, so the connection is closed and the server goes on
  serving. On Zephyr, EDS's Kconfig now defaults
  `CONFIG_NET_CONTEXT_SNDTIMEO=y` for socket builds, and
  `zephyr_lwip.c` refuses to build with it off. A connection whose send
  timeout cannot be set is refused.
- **`examples/basic_ecu_doip` UDS timers now run at real time** (`#401`).
  The tick task counted each `k_msleep(1)` loop as 1 ms, but at a 1 kHz
  kernel tick each loop takes about 2 ms, so S3, SecurityAccess lockout
  and periodic scheduling all ran at about half speed. On hardware, S3
  expired between 9.0 and 10.5 s instead of 5 s. The loop now runs one
  tick per millisecond actually elapsed (`k_uptime_get()`), which also
  catches up after waiting on the UDS locks. Measured after the fix: S3
  expires at 5.0 s.
- **DoIP connections no longer drop after ~150 ms of silence between
  requests** (`#400`). `DOIP_TCP_RECV_TIMEOUT_MS` was applied to the wait
  for each new frame, so any pause longer than that — including a normal
  ~2 s TesterPresent keep-alive — closed the connection, and with it the
  session and any SecurityAccess unlock. It now bounds only a stall
  inside a frame. Between frames the server waits in `DOIP_IDLE_POLL_MS`
  polls bounded by ISO 13400-2's inactivity timers: 2 s before routing
  activation, 5 min after (`DOIP_INITIAL_INACTIVITY_POLLS`,
  `DOIP_GENERAL_INACTIVITY_POLLS`), plus a 30 min total-idleness cap per
  connection (`DOIP_MAX_CONNECTION_IDLE_POLLS`). **Behaviour change:**
  because the server is serial, a quiet tester can now hold the single
  connection for up to the inactivity bound while other testers wait;
  see `doip_server.h`. **Ops contract:** `tcp_recv()` now returns
  `DOIP_TCP_RECV_TIMEOUT` on a timeout. Both shipped bindings are updated.
  A custom binding that does not return it keeps closing on the first
  quiet poll.

### Removed

- **`DOIP_MAX_CONNECTION_FRAMES`** (`#412`), replaced by
  `DOIP_MAX_CONNECTION_LIFETIME_MS`. A build that still defines it fails
  with an `#error` naming the replacement, so an override is never
  silently ignored.
- **`DOIP_ALIVE_CHECK_PERIOD_MS`**, which documented a periodic alive
  check that was never implemented and was referenced nowhere (`#400`).

## [1.18.1] — 2026-10-12

### Added

- **`examples/basic_ecu_cda_demo`**, a disclosed fork of `examples/basic_ecu`
  (own README.md explains why a fork, not an in-place edit), and
  `scripts/demo_can_sovd_cda_interop.sh` extended into a one-command,
  Docker-only reference target for the OpenSOVD/CDA ecosystem. Beyond the
  multi-frame ISO-TP read it already proved, it now exercises session
  control, SecurityAccess with real AES-128-CMAC cryptography (computed
  independently from the real seed EDS sends over the wire), and
  RoutineControl — all through the real Eclipse OpenSOVD CDA's SOVD API,
  against real, unmodified `core/`/`transport/`/`platform/` code. The
  native_sim build is now fully containerized (no pre-existing west
  workspace or Zephyr SDK required on the host — only Docker).
- **`tools/codegen.py`'s DID schema gains an optional `default_value` field**
  (hex byte string, e.g. `"0xFF0000"`) — a real, general capability: a fixed
  compile-time backing-store value instead of the usual all-zero stub.
  Byte count must match `data_length` or generation fails. Added for
  `basic_ecu_cda_demo`'s DID 0xF100 (see that example's README for why).

- **`examples/basic_ecu` now installs an ISO 15765-4 physical CAN RX
  filter (`0x7E0`), not just the functional one (`0x7DF`)** (EDS#389).
  `platform/zephyr/zephyr_can.c` already supported a `physical_rx_id`
  parameter; no example had ever turned it on. Found by interop-testing
  against a real external SOVD/UDS tester (the Eclipse OpenSOVD CDA, over
  a real CAN transport) rather than by reading the code: a tester that
  discovers ECUs by physical address cannot reach a functional-only one
  at all. Verified end-to-end against the real CDA: discovery, identity
  read, and a real `ReadDataByIdentifier` SOVD read all now succeed —
  see `scripts/demo_can_sovd_cda_interop.sh` (EDS#390), a standing,
  re-runnable version of that same proof.

### Fixed

- **`scripts/demo_can_sovd_cda_interop.sh`'s native_sim build omitted
  `-DDIAG_SKIP_CODEGEN=ON`** (EDS#393), so it invoked `tools/codegen.py`
  against `tools/templates/*.j2` — gitignored, commercial-tier only, absent
  in a clean checkout of this public repo. Masked during development by a
  machine that already had the commercial templates installed locally.
  Every `west build` in `.github/workflows/ci.yml` already passes this
  flag for the same reason; the demo script just hadn't followed suit.
- **`core/uds_services/service_0x19.c`'s dispatch switch implements
  sub-functions `0x01, 0x02, 0x03, 0x04, 0x06, 0x0A, 0x14, 0x15` — three
  separate places stated something else.** `docs/AI_CONTEXT.md` listed
  only four (`0x01, 0x02, 0x06, 0x0A`); `README.md`'s capability table had
  the right count (eight) but two wrong values (`0x0B, 0x19` instead of
  `0x14, 0x15`); `config/dtc_database.h`'s own struct and doc comments
  carried the same two wrong values in three more places. All stem from
  #148 (which fixed the source but not the surrounding docs/comments).
  Corrected throughout (EDS#386, PR #387).
- **`platform/zephyr/zephyr_can.c`'s own doc comment claimed
  `physical_rx_id` is read from a `diagnostics_config.yaml
  can.physical_rx_id` field.** No such field exists — not in
  `tools/config_parser.py`, not in `tools/codegen.py`, not in any
  example's YAML. It's set directly in the example's own `main.c` (see
  `examples/basic_ecu/src/main.c`, EDS#389). Comment corrected to say so;
  found while adding that example's first real caller of the parameter.

## [1.18.0] — 2026-10-11

### Security

- **DoIP-only builds now refuse to run, in production, without registered
  lock callbacks** (EDS#358, follow-up to EDS#353). `eds_doip_server_run()`
  calls `uds_server_process_request()` concurrently with any build's own
  UDS tick task (`uds_server_tick_1ms()`/`uds_periodic_tick_1ms()`, added
  by EDS#191 so S3/lockout timers progress on DoIP-only builds) — a real,
  unguarded race on session/security state unless
  `eds_doip_set_lock_callbacks()` was registered. That registration was
  opt-in and documented nowhere outside two example `main.c` files. A
  production build (`EDS_BUILD_IS_PRODUCTION`) now refuses to run
  (`UDS_STATUS_ERR_NOT_INITIALIZED`) instead of silently booting
  unprotected — the same silent-skip-to-loud-failure correction already
  applied to the CRIT-4 key gate (#84) and the TRNG entropy fallback
  (#85). Development/CI builds are unaffected. The contract is now also
  documented in `docs/INTEGRATION_GUIDE.md` §5b, `docs/threading_guide.md`'s
  "Dual-Transport Concurrency" section, and the README's DoIP feature row.

### Added

- **Independent ISO 15765-2 (ISO-TP) conformance vectors**
  (`tests/unit_runnable/test_isotp_conformance_vectors.c`, EDS#361 PR 2).
  Byte-level SF/FF/CF/FC frame sequences — reassembly, Flow Control
  content, STmin sub-millisecond decode, periodic block-boundary FC,
  bad-sequence-number rejection, and the largest Classic-CAN transfer
  EDS's default configuration can hold — ported from
  `pylessard/python-can-isotp` (MIT, tag v2.0.7), independently authored
  and not derived from Xaloqi's own tester. Answers the "no independent
  interoperability testing" item scoped out of EDS#155 into EDS#361. Full
  provenance, honest scope limits (EDS implements Normal addressing
  only), and the ADR-005 declared floor are documented in the test
  file's own header; see also
  `xaloqi-knowledge/strategy/proposals/2026-10-06-eds361-conformance-vectors-source-survey.md`.
  Does not close EDS#361 — DoIP and UDS SID framing vectors are separate,
  cheaper-last follow-up PRs per that survey's recommendation.

- **Independent ISO 13400-2 (DoIP) conformance vectors**
  (`tests/unit_runnable/test_doip_conformance_vectors.c`, EDS#361 PR 3).
  Byte-level Routing Activation (success/denied), Diagnostic Message
  positive-ack address swap (two independent addresses), and Alive Check
  frame pairing — ported from `jacobschaer/python-doipclient` (MIT, tag
  v1.2.2), independently authored and not derived from Xaloqi's own
  tester. **Porting this is what found EDS#369 and EDS#371** (both fixed
  in separate PRs this vectors PR depends on) — a vector Xaloqi did not
  write caught two real defects in Xaloqi's own DoIP server before any
  external party did. Full provenance, honest scope limits (EDS's
  implemented DoIP subset only — no Gateway activation type, no VM-
  specific data, no Generic Header NACK, no UDP discovery messages; Alive
  Check ported as frame-level only pending EDS#368), and the ADR-005
  declared floor are documented in the test file's own header. Does not
  close EDS#361 — the source survey's third and final recommended
  follow-up, UDS SID framing vectors, is not part of this PR.

- **Independent ISO 14229-1 UDS SID framing conformance vectors**
  (`tests/unit_runnable/test_uds_sid_conformance_vectors.c`, EDS#374, the
  third and last of EDS#361's three conformance-vector legs). Byte-level
  request/response framing — SID echo, the generic 3-byte negative-response
  form, standard NRCs (serviceNotSupported, subFunctionNotSupported,
  incorrectMessageLengthOrInvalidFormat, serviceNotSupportedInActiveSession),
  and sub-function/DID/routine-ID echo — across 10 of EDS's 19 registered
  services (0x10, 0x11, 0x14, 0x22, 0x27, 0x28, 0x2E, 0x31, 0x3E, 0x85) —
  ported from `pylessard/python-udsoncan` (MIT, tag v1.26.1), independently
  authored and not derived from Xaloqi's own tester. Unlike the ISO-TP and
  DoIP legs, this one found no new defect: EDS's per-service framing was
  already covered by extensive self-authored suites, so this file's value
  is independent SOURCING across the UDS SID surface, not new
  defect-finding — documented honestly as such in the file's own header,
  which also documents why 7 of the 19 services (0x19, 0x2F, 0x34-0x37,
  0x3D) are deliberately not ported (DTC/DID content coupling or
  multi-step sequencing that a framing-only vector cannot honestly
  represent). Full provenance and the ADR-005 declared floor are in the
  test file's own header. Closes out EDS#361's three-leg conformance-vector
  set (#366, #372, this PR).

### Changed

- **`--sovd` output no longer claims "OpenSOVD 1.0" or ASAM SOVD / ISO
  17978-3 conformance — because it checked out false.** The published
  ISO 17978-3 ed.1 OpenAPI specification (`openapi-specification-1.1.0-rc1`,
  fetched and compared 2026-10-11 — never previously checked against
  `sovd_cda.json`) defines SOVD's "capability description" as a
  dynamically-served, per-resource OpenAPI document (`GET
  /{entity-path}/docs`); `sovd_cda.json` is, and always was, a static flat
  JSON summary — a different kind of artifact, not just a different
  version. Where concepts do overlap (SOVD's `Fault` schema vs. this
  file's `dtcs`), the field vocabulary diverges too (SOVD:
  `fault_name` + integer 1-4 severity; here: `description` + EDS's own
  UDS-derived severity enum). **Breaking:** the top-level JSON key
  `sovdVersion` is renamed to `edsCdaSchemaVersion` (same value,
  `"1.0.0"`) so the field name itself stops implying a standard it was
  never validated against. All "OpenSOVD 1.0" references corrected across
  `README.md`, `INSTALL.md`, `docs/AI_CONTEXT.md`,
  `docs/INTEGRATION_GUIDE.md`, `docs/CODEGEN_ARCHITECTURE.md`,
  `docs/COMMERCIAL_ONBOARDING.md`, `docs/TESTING_STRATEGY.md`, and
  `docs/ARCHITECTURE.md`'s roadmap entry (which now distinguishes this
  flat CDA from a possible future conformant SOVD REST bridge). No change
  to `sovd_cda.json`'s actual content (DIDs/DTCs/routines/transport) or to
  any other field name.

- **CI's FreeRTOS/bare-metal ARM toolchain is now pinned to an exact version**
  (EDS#360 step 1). `freertos-qemu`, `freertos-safeboot`, and
  `freertos-examples` previously installed `gcc-arm-none-eabi` via
  `apt-get`, with no version pin — whichever build Ubuntu's archive
  resolved to on `ubuntu-22.04` that day, silently, with no record of
  which one. Now downloads the official ARM GNU Toolchain release
  (`13.3.rel1`) directly via a new composite action,
  `.github/actions/setup-arm-none-eabi-gcc` (mirrors the existing
  `setup-zephyr-sdk` action's pattern). A compiler-qualification argument
  cannot be written against an unpinned toolchain; this is the
  prerequisite that argument needs. `libnewlib-arm-none-eabi` is no
  longer installed separately — the official tarball bundles newlib.

### Fixed

- **DoIP Alive Check Response sent an empty payload** (EDS#368). ISO
  13400-2:2019 Table 28 requires a 2-byte source-address field — the
  logical address of the client DoIP entity currently active on the
  TCP_DATA socket — and `doip_send_alive_check_response()` sent zero
  bytes instead. Now sends `s->tester_address`, big-endian; before
  routing activation (where Alive Check is still required to work,
  per `eds_doip_server_run()`'s dispatch) `s->tester_address` is still
  its zero-initialised value, so that case sends `0x0000` — the
  standard's own field description presumes an already-active tester
  and does not define a value for the pre-activation case, and `0x0000`
  matches what some real DoIP stacks send there; this is flagged as a
  design decision, not asserted as the one correct answer. Found while
  upgrading EDS#361 PR 3's independent VEC-ALIVE-001 conformance vector
  from frame-level-only to byte-exact against
  `jacobschaer/python-doipclient`'s `alive_check_response` fixture — the
  same methodology that found EDS#369/#371. Fixed, with regression
  assertions in `tests/unit_runnable/test_doip_server.c` and the
  upgraded vector in `tests/unit_runnable/test_doip_conformance_vectors.c`
  both verified against a reverted mutation (lessons/run-014) rather
  than merely added. The prior documentation-only correction (below)
  that flagged this as non-conformant is now superseded by the actual
  fix; `docs/ARCHITECTURE.md`'s feature matrix updated accordingly.

- **`docs/ARCHITECTURE.md`'s DoIP Feature Matrix asserted the Alive Check
  Response's empty payload was "per ISO 13400-2 §9.2.7"** — it is not;
  ISO 13400-2:2019 Table 28 requires a 2-byte source-address field EDS
  does not send (EDS#368, filed, not yet fixed at the time — this was a
  documentation correction only, behavior was unchanged; see the fix
  above). The source comment making the
  same false citation (`doip_send_alive_check_response()`) corrected too,
  and `test_doip_server.c`'s matching assertion re-annotated as "current,
  known non-conformant behaviour," not a standards claim. Found alongside
  EDS#369/#371 while sourcing EDS#361 PR 3's independent conformance
  vectors.

- **DoIP diagnostic positive/negative acknowledgements were sent with their
  source/target address fields swapped** (EDS#369). ISO 13400-2:2019 §7.8:
  every frame in the DiagnosticMessage family carries SA/TA as
  sender/receiver of *that* frame, and an ack sent by the ECU must swap the
  triggering request's SA/TA — "the Source Address shall be set to the
  according Target Address of the received message, and the Target Address
  shall be set to the according Source Address of the received message."
  `doip_send_diagnostic_positive_ack()` and `doip_send_diagnostic_negative_ack()`
  instead echoed the request's fields verbatim, so every ack/nack EDS ever
  sent claimed `SA = the tester's own address` — looking like it came from
  the tester, not the ECU that answered. The UDS response frame that
  follows was already correct (`s->logical_address` then
  `s->tester_address`); only these two ack/nack helpers had the bug. Found
  while sourcing independent DoIP conformance vectors for EDS#361 PR 3,
  cross-checked against `jacobschaer/python-doipclient`'s test fixtures and
  the standard's own wording. Fixed, with regression assertions in
  `tests/unit_runnable/test_doip_server.c` verified against a reverted
  mutation (lessons/run-014) rather than merely added.

- **A denied Routing Activation response echoed tester address `0x0000`
  instead of the actual requester's** (EDS#371). `doip_handle_frame()`'s
  `DOIP_PT_ROUTING_ACT_REQ` case only set `s->tester_address` on the two
  acceptance paths; the wrong-activation-type denial path called the
  response builder — which reads that same field — without ever setting
  it, so a fresh connection's first (denied) request got a response
  claiming tester address `0x0000`. Cross-checked against
  `jacobschaer/python-doipclient`'s `unsuccessful_activation_response`
  fixture, whose tester-address field is populated even on denial. Found
  the same way as EDS#369, same PR. Fixed with a regression assertion in
  `test_doip_routing_activation_wrong_type_denied`, verified against a
  reverted mutation.

- **`codegen.py`'s `ecu.transport`/`ecu.doip` YAML block was inert for firmware
  generation** (#352). `build_uds_init_context()` computed `transport`, `is_doip`,
  `doip_logical_address`, `doip_source_address`, `doip_port` and passed them to
  `uds_init.c.j2`/`uds_init.h.j2`, but no template read them — transport selection
  has always been a `CMakeLists.txt` decision (`EDS_DOIP_ONLY_BUILD` + source list,
  see `examples/basic_ecu_doip`), independent of the YAML. Removed the dead fields
  from `build_uds_init_context()` and corrected the docs (`ARCHITECTURE.md`,
  `CODEGEN_ARCHITECTURE.md`, `INTEGRATION_GUIDE.md`) that stated or implied YAML
  drove this. The block still feeds `build_sovd_cda()`'s `transportInfo`/
  `ecuIdentification` output — unaffected.

## [1.17.0] — 2026-10-05

### Added

- **`examples/vehicle_state_ecu`** — a vehicle-state ECU example (speed and
  engine-speed DIDs, two SAE J2012 DTCs, a RoutineControl actuation path
  over an indicator output stage, and a TestLab campaign). Primary target
  `native_sim`; `generated/` is pre-committed with one documented,
  intentional departure from the usual stub pattern — see the banner at
  the top of `generated/routine_handlers.c`.

### Fixed

- **`basic_ecu_doip`/`basic_ecu_doip_freertos` ran two threads against
  `uds_server_ctx_t` with zero synchronization** (#353). Each example's
  UDS tick task (added by #191 specifically so S3/lockout timers progress
  on a DoIP-only build) calls `uds_server_tick_1ms()` — which can force a
  session reset and clear SecurityAccess state — while the DoIP server
  thread concurrently calls `uds_server_process_request()` for every
  incoming request, with no second transport required to trigger it.
  `transport/doip/doip_server.c` gained an optional lock-callback pair
  (`eds_doip_set_lock_callbacks()`, mirroring `uds_security_algo_set_rng_cb()`'s
  existing injection pattern) wrapping its `uds_server_process_request()`
  call; both examples now register it with the *same*
  `s_session_lock`/`s_security_lock` pair their tick task wraps
  `uds_server_tick_1ms()`/`uds_periodic_tick_1ms()` with — extending the
  CAN examples' own existing discipline to DoIP, per
  `docs/threading_guide.md`'s stated (but until now unapplied) intent.
  Verified: both examples link and boot clean on `native_sim`/QEMU
  Cortex-M4 under 2000+ tick iterations with no deadlock; zero new GCC
  warnings including the full MISRA-relevant strict set
  (`build_harness.sh`'s flags) on `doip_server.c`.

- **`dtc_database_set_status()`/`set_fault_counter()`/`set_permanent()` had
  no internal locking** (#354), documented as "application-managed" but
  with no synchronization contract stated anywhere — and two examples'
  own sensor-monitor threads (`sensor_ecu`, `sensor_ecu_freertos`) call
  these functions independently of the UDS dispatch thread, which reads
  and clears the same records via SID 0x19/0x14. `config/dtc_database.c`
  gained an optional lock-callback pair
  (`dtc_database_set_lock_callbacks()`) — kept platform-agnostic (no RTOS
  header dependency; the lock object and primitive are entirely up to the
  caller) since this module, unlike `uds_server_ctx_t`, is a singleton
  with no caller-visible context to hang external locking off of. Both
  affected examples now register a dedicated lock around their monitor
  thread's calls. `vehicle_state_ecu`'s own `dtc_database_set_status()`
  calls were checked and found already safe — `vehicle_state_monitor_tick()`
  runs on `diag_task` itself, the same single thread as everything else,
  no second caller exists. Verified: `build_tests.sh` (1009/1009, default
  no-op behaviour unchanged for every example that doesn't register
  callbacks) and both affected examples' native_sim/QEMU builds boot
  clean.

- **`sensor_ecu_freertos`'s live-sensor and calibration DIDs/routines were
  disconnected static mocks, same defect shape as #339** (#349). A correct
  real implementation already existed — `src/did_handlers_impl.c` — but it
  was wired to a CI step ("Install sensor DID implementations") that never
  existed anywhere in `.github/workflows/ci.yml`, so every build including
  CI compiled and ran only the generated stub. Ported `did_handlers_impl.c`'s
  logic directly into `generated/did_handlers.c`'s and
  `generated/routine_handlers.c`'s `[APP HOOK]` bodies instead (the only
  mechanism that actually works for this codebase's callback-registration
  shape — see #339/#341) and deleted the now-dead `did_handlers_impl.c`.
  Added a CMake `[APP HOOK]` guard (this example's codegen step is manual,
  not a CMake `add_custom_command` like `sensor_ecu`/`vehicle_state_ecu`, so
  there was no existing mechanism to catch a forgotten reapply). Also
  corrected several stale doc claims inherited from `sensor_ecu`'s
  pre-#339 README/YAML (this is a FreeRTOS example with a pure
  software cyclic fault simulator, not a Zephyr sensor API device — see
  `sensor_monitor_freertos.c`) and a false "`generated/` is not committed,
  CI regenerates it" README claim (it is committed; CI only verifies the
  files are present, same as every other example). Verified: builds clean
  for QEMU Cortex-M4 (`cmake -DEDS_PLATFORM=freertos -DBOARD=qemu_cortex_m4`,
  the documented command) and links (`text=26320` bytes); the `[APP HOOK]`
  guard confirmed to actually fail configure when the markers are stripped.
  `build_tests.sh` unaffected: 1009/1009, 52/52.

- **`sensor_ecu` didn't link on `native_sim` at all, and its live-sensor
  and calibration DIDs/routines were disconnected static mocks** (#339).
  Two independent fixes: (1) a minimal native_sim-only sensor driver
  (`drivers/sensor_stub/ambient_temp_stub.c`, `voltage_stub.c`, bound via
  new devicetree bindings under `dts/bindings/sensor/` and a `DTS_ROOT`
  addition in `CMakeLists.txt`) now backs the `temp_stub`/`voltage_stub`
  devicetree nodes — previously `compatible = "zephyr,temperature-stub"`/
  `"zephyr,voltage-stub"` had no backing driver anywhere in the vendored
  Zephyr tree, a link-time failure (`undefined reference to
  __device_dts_ord_N`), not a runtime one. Renamed to an `"xaloqi,"`
  vendor prefix matching the binding this example actually ships, rather
  than a `"zephyr,"` string implying in-tree provenance it never had.
  Returns a fixed nominal reading (25 degC / 12.0 V) — native_sim has no
  physical sensor to simulate, and DTC firing/clearing is demonstrated via
  extreme thresholds on 0xD010/0xD011, not by varying the reading. Also
  added the missing `CONFIG_REBOOT=y` (a second, independent link-time gap
  on the same board found alongside it — `sys_reboot` undefined). (2) DID
  0xD001/0xD002/0xD003 read callbacks, 0xD010/0xD011 read+write callbacks,
  and routines 0xFF00/0xFF01 in `generated/did_handlers.c` /
  `generated/routine_handlers.c` now carry hand-written `[APP HOOK]`
  bodies (same pattern as `examples/vehicle_state_ecu`, #341) that
  delegate to `sensor_monitor.c`'s real `sensor_state_get()` and threshold
  setters instead of a static mock array — `CMakeLists.txt` defaults
  `DIAG_SKIP_CODEGEN=ON` and fails configure if the hooks go missing.
  Verified: `west build -b native_sim examples/sensor_ecu` (documented
  command, no workaround flags) links and boots cleanly, with both sensor
  devices resolving `device_is_ready()` for the first time
  (`sensor_monitor: Temperature sensor: temp-stub` /
  `Voltage sensor: voltage-stub` in the boot log, where there was
  previously nothing to log at all).

- **The `zephyr-examples-native` CI job silently built a different,
  generic board configuration than the one each example documents** (#348,
  found while fixing #339 above). It passed `-DEXTRA_CONF_FILE`/
  `-DDTC_OVERLAY_FILE` pointing at the repo-root generic `native_sim.conf`/
  `.overlay` for every matrix example (`sensor_ecu`, `bms_ecu`,
  `motor_controller_ecu`, `robot_joint_controller_ecu`, `ardep_ecu`),
  overriding Zephyr's normal per-application board file discovery — so
  `sensor_ecu`'s own devicetree stub nodes (the #339 defect) were never
  actually built by this job despite it reporting green. Now resolves
  each example's own `boards/native_sim/{native_sim.conf,.overlay}` when
  present, falling back to the generic root-level files only for examples
  that don't ship their own (`ardep_ecu`). Verified all 5 matrix examples
  still build clean under the corrected flags.

- **`bms_ecu`'s and `robot_joint_controller_ecu`'s own documented
  `native_sim` build commands didn't work as written** (O-132, same class
  as #343): `bms_ecu`'s native_sim config was never actually applied by
  the documented command at all (a nested `boards/native_sim/native_sim.conf`
  isn't auto-discovered by Zephyr, unlike a flat `boards/<board>.conf`) and
  was itself missing `CONFIG_WATCHDOG=n`/`CONFIG_REBOOT=y`;
  `robot_joint_controller_ecu` had no build instructions in its README at
  all and was missing `CONFIG_REBOOT=y`. Both verified: documented command
  only, no workaround flags, clean build.

- **`DIAG_TIMER_OPAQUE_SIZE` (128 bytes, sized for 32-bit targets) overflowed
  by 8 bytes on arm64** — `struct k_timer` + `struct k_sem` together need
  136 bytes there, caught by the existing `_Static_assert` in
  `zephyr_timer.c` rather than silently. Bumped to 192 bytes for headroom
  on both pointer widths. Found reality-checking a `west build -b xenvm`
  (AGL SoDeV's Zephyr guest board) — see #338.

- **`basic_ecu`, `basic_ecu_doip`, `basic_ecu_doip_freertos`, and
  `motor_controller_ecu` each declared CamelCase DID/routine handlers in
  `main.c` that were never registered with anything** — the real
  registered handlers are codegen's snake_case ones in
  `generated/did_handlers.c` / `generated/routine_handlers.c`. ~900 lines
  of dead code, confirmed unreachable, removed — see #340.

- **`motor_controller_ecu`'s own `native_sim.conf` was missing
  `CONFIG_WATCHDOG=n`** (copy-pasted from `bms_ecu`, never adapted),
  making this example's own documented build invocation
  (`west build -b native_sim examples/motor_controller_ecu`) fail
  outright — see #343.

- **`vehicle_state_ecu`'s README and campaign overstated what had been
  verified** — "passes identically against the virtual ECU and the real
  firmware" when only the virtual-ECU run had actually happened. Corrected
  to say what was true at the time (see #342), then updated again once the
  real-firmware run was actually completed and confirmed passing, 22/22,
  against real SocketCAN — both DTC monitors firing and healing for real.

- **`sovd_cda.json` and `catalog.ts` shipped double-escaped names.**
  `_c_safe_text()` is a *C source* escaper (`\`→`\\`, `"`→`\"`, `*/`→`* /`).
  It was applied to three SOVD fields (DID name, DTC description, routine
  name) and — via the shared C template context builders — to the GUI
  catalogue's names, all of which are then serialised with `json.dumps`,
  which escapes them a second time. A DID named `Sensor "A"` reached an OEM
  SOVD client as `Sensor \"A\"`: valid JSON, exit 0, no warning, wrong data.
  `ecuIdentification` in the same document was always correct and is the
  pattern the rest now follows — JSON/TS consumers get the raw value and let
  `json.dumps` own the escaping. `_c_safe_text()` is unchanged and still
  required for C, CAPL and Python output. No shipped example was affected
  (0 mismatches across 180 names in all 12); the reachable trigger is an
  ARXML import, where names and descriptions come from uncontrolled
  SHORT-NAME/LONG-NAME text. Guarded by
  `tests/test_codegen_structured_output_fidelity.py`.

- **Codegen accepted DID and routine names that collide as C identifiers.**
  `_c_identifier()` lowercases and collapses non-alphanumeric runs, so
  `Foo-Bar`, `Foo_Bar` and `Foo Bar` all become `foo_bar`. Codegen exited 0
  and emitted C with duplicate `did_read_*`/`s_mock_*` (and
  `routine_start_*`/`routine_results_*`) definitions that do not compile.
  Now a validation error naming both entries, consistent with the existing
  duplicate-DID check. A name with no alphanumeric characters (empty
  identifier) is rejected too. Known deferred item from the 2026-08-31
  campaign; fixed alongside the escaping work as the same defect class.

### Changed

- **Customer-facing support terms reconciled to `LICENSE_COMMERCIAL.txt`,
  which governs.** The Professional SLA was stated four different ways:
  `INSTALL.md` promised Developer 2 business days / Professional 5 — making
  the EUR 1,990 tier look slower than the cheaper one, and inventing a
  Developer guarantee the contract explicitly denies — while
  `docs/COMMERCIAL_ONBOARDING.md` promised 1 business day against a contract
  that says 5, and routed customers to `support@xaloqi.com`, an address used
  nowhere else in the product or on the website. All now state the
  contract's terms and point at it. Guarded by
  `tests/test_support_terms_consistency.py`.

- **`LICENSE_COMMERCIAL.txt` misidentified every Professional deliverable it
  enumerates.** It named Safety Manual `Rev1.0` (ships as `Rev1.3`) and
  placed the MISRA log and RTM under `docs/` (they ship in `safety_docs/`).
  A safety assessor cites evidence by document ID, revision and location, so
  the binding document disagreeing with the box is exactly what gets picked
  up. The manual is now referenced without a revision number — the revision
  ships in the package, so the contract no longer carries a fact that drifts
  at every Safety Manual revision.

### Fixed

- **`ardep_ecu` and `sensor_ecu` have never compiled; both now do
  ([#333](https://github.com/Xaloqi/EDS/issues/333)).** Found the moment the new
  CI jobs below gave these examples a compiler for the first time. Neither
  failure was a CI-configuration problem — both were latent breakage in
  committed code.

  - `examples/ardep_ecu/src/main.c` used `UDS_STATUS_ERR_CONDITIONS_NOT_CORRECT`
    at four sites. That alias was deliberately deleted for MISRA C:2012 Rule
    4.2, and `core/uds_types.h` names its replacement in the comment left in its
    place. Every other caller in the tree was updated; these four were not, so
    the MISRA cleanup left the repository's largest example (35 DIDs, 19 DTCs)
    unbuildable. Now `UDS_STATUS_ERR_CONDITIONS_NOT_MET` — same value (0x55),
    same meaning.
  - `examples/sensor_ecu/CMakeLists.txt` listed `src/did_handlers_impl.c`, which
    exists only under `sensor_ecu_freertos/`. It should not be listed either:
    the generated `did_handlers.c` already in the source list defines the same
    `did_handlers_register_all()` and `s_did_table`, so had the file been present
    this would have been a duplicate-symbol link failure instead of a
    missing-file error. The FreeRTOS variant documents that exact hazard. Line
    removed, with a comment recording why it must stay removed.
  - `examples/sensor_ecu/src/sensor_monitor.c` then failed on a second,
    independent defect: `#if DT_HAS_ALIAS(temp_sensor_0)` (and the voltage
    equivalent). **`DT_HAS_ALIAS` is not a Zephyr macro.** Undefined in `#if`
    it evaluates as `0`, leaving `0 (temp_sensor_0)` and
    `error: missing binary operator before token "("`. `sensor_ecu` was the only
    place in the tree using that name; the repo's own working idiom, in
    `platform/zephyr/zephyr_wdt.c`, is `DT_NODE_EXISTS(DT_ALIAS(...))`, which is
    what both guards now use. Two independent defects in one never-compiled
    example is the point of the CI jobs below.

- **A relative `FREERTOS_DIR` no longer fails with a misleading error
  ([#331](https://github.com/Xaloqi/EDS/issues/331)).** `if(EXISTS)` is only
  well-defined for absolute paths, so a relative `FREERTOS_DIR` silently
  satisfied the FreeRTOS-port check and then died at `add_executable()` with
  `Cannot find source file: <rel>/tasks.c` followed by a confusing
  `No SOURCES given to target`. All four FreeRTOS examples now reject a
  non-absolute `FREERTOS_DIR` or `FREERTOS_CONFIG_DIR` up front, naming the
  actual cause, and check that the directory (and `FreeRTOSConfig.h`) exists.

  The guard rejects rather than guesses: resolving a relative path against an
  assumed base could silently pick the wrong tree, which is worse than an
  error. Verified both ways — a relative path now fails with the new message,
  and all four examples still build with absolute paths.

### Changed

- **Seven examples are now actually compiled by CI
  ([#329](https://github.com/Xaloqi/EDS/issues/329)).** Two new matrixed jobs
  close the gap that [#98](https://github.com/Xaloqi/EDS/issues/98) described
  but did not fix: the `example-*` jobs added when #98 closed validate YAML and
  committed `generated/` files and never invoke a compiler, so six of twelve
  examples had never been built for any target, and `basic_ecu_doip_freertos`
  had no CI coverage at all.

  - `freertos-examples` — compiles `sensor_ecu_freertos` and
    `basic_ecu_doip_freertos` for QEMU Cortex-M4. Both were verified to build
    locally before the job was written.
  - `zephyr-examples-native` — compiles `sensor_ecu`, `bms_ecu`,
    `motor_controller_ecu`, `robot_joint_controller_ecu` and `ardep_ecu` on
    `native_sim`, with `fail-fast: false` so one run reports each independently.

  These are compile-only. They prove the committed generated code builds and
  links against the stack; they are not a claim that any example runs on its
  intended board. `README.md`'s Evidence column states what each label means.

  **All twelve examples are now at least compile-verified**, and the README's
  Evidence column was updated from the actual CI results rather than from the
  expectation of them — the `codegen-validated only` and `no CI coverage` states
  it defined on 2026-10-02 are now both empty. The README records that this
  became true on 2026-10-02 rather than presenting it as always-so, including
  what the first real compile found.

### Documentation

- **Every example now states whether it has ever been flashed
  ([#329](https://github.com/Xaloqi/EDS/issues/329)).** The README's example
  table listed board targets with no indication of what had been built or run,
  so a reader could not distinguish an example measured on real silicon from one
  that has never been compiled. Neither `hardware-validated` nor
  `compile-verified` appeared anywhere in the repository.

  The table gains an **Evidence** column with three ordered states, each defined
  in a new legend naming the CI job or document that proves it:

  - **hardware-validated** — `safeboot_ecu` (CAN) and `basic_ecu_doip` (real
    Ethernet), both measured on a NUCLEO-H753ZI per `docs/PERFORMANCE.md`.
  - **compile-verified** — cross-compiled in CI for the named target, never
    flashed: `basic_ecu` (3 board targets + native_sim), `basic_ecu_freertos`,
    `safeboot_freertos_ecu`.
  - **codegen-validated only** — CI validates the YAML and committed
    `generated/` files but **never compiles the example**, for any board. Six of
    the twelve are in this state: `ardep_ecu`, `bms_ecu`,
    `motor_controller_ecu`, `sensor_ecu`, `sensor_ecu_freertos`,
    `robot_joint_controller_ecu`. Their `example-*` CI jobs are named
    "generated file validation" and do exactly that.

  Also flagged: **`basic_ecu_doip_freertos` is referenced by no CI job at all.**

  Two table errors fixed in the same pass — `sensor_ecu_freertos` was missing
  entirely (the table listed 11 of 12 examples), and the boards column did not
  mention the NUCLEO-H753ZI that the hardware measurements actually used.

- **SecurityAccess replay protection is now described accurately
  ([#328](https://github.com/Xaloqi/EDS/issues/328)).** Five places claimed, in
  one wording or another, that a "16-bit monotonic sequence counter" is what
  prevents replay of a captured seed/key exchange — `docs/Safety_Model.md`
  (against REQ-SAFE), `docs/PHASE1_SECURITY_CHANGES.md`, `core/uds_aes_cmac.h`,
  and two comment blocks in `core/uds_security_algo.{c,h}`. Both halves of that
  claim were wrong:

  - The counter is **not monotonic across a reset.** It is a RAM-resident
    `static uint16_t` that `uds_security_algo_reset()` zeroes, so after a power
    cycle it counts up from 1 again.
  - The counter is **not what prevents replay.** Replay resistance comes from
    the seed/key state machine in `core/uds_security.c`: a fresh 48-bit TRNG
    nonce per seed request, validation against the server's own `ctx->seed`
    (ISO 14229 SendKey carries only the key — an attacker cannot present a
    captured seed at all), and `ctx->seed_pending` allowing one key submission
    per issued seed. The counter is a secondary consistency check.

  Also corrected in the same pass: the validator comment said only the lower 8
  bits of the counter were compared, when the code has compared all 16 since
  v1.7.0; and `uds_security_algo.h`'s `UDS_ALGO_SEED_LEN` block still described
  the pre-[#94](https://github.com/Xaloqi/EDS/issues/94) seed layout (byte 6 =
  `security_level`) that #94 corrected in the file's top comment but left behind
  here.

  **No code behaviour changed.** Two tests were added to pin the behaviour that
  the prose now describes: `TC-RPL-016` proves a pair captured before a power
  cycle is rejected after it when a real entropy source is present, and asserts
  that the sequence counter demonstrably is *not* what rejects it (boot 2 reuses
  boot 1's sequence number).

### Security

- **Documented: development builds are replayable across a power cycle
  ([#328](https://github.com/Xaloqi/EDS/issues/328)).** Found while writing the
  tests above. Where the LFSR fallback is permitted
  (`ALGO_ENTROPY_FAIL_CLOSED = 0` — development and CI builds only),
  `uds_security_algo_reset()` restores `s_lfsr` to the fixed constant `0xACE1`
  **and** zeroes `s_sequence`, so the entire seed stream is regenerated
  byte-identically from power-up and a SecurityAccess key captured in an earlier
  power cycle unlocks the level again. Measured, not theorised — pinned as the
  characterisation test `TC-RPL-017`.

  This **cannot occur in production firmware**: `ALGO_ENTROPY_FAIL_CLOSED` is an
  alias for `EDS_BUILD_IS_PRODUCTION` (SEC-BUILD-MODE-01), so a production build
  refuses the seed request outright rather than satisfying it from the LFSR. The
  predictability of LFSR seeds was already documented; this specific consequence
  of it was not stated anywhere and no test exercised it. `docs/Safety_Model.md`
  now carries it as an explicit warning, with the instruction not to run a
  development-mode build on a vehicle network.
## [1.16.1] — 2026-09-27

### Fixed

- **Generated test suites could never drive real CAN hardware.** The generated
  `conftest.py` resolved `--can-interface socketcan|pcan|kvaser` by importing
  `xaloqi.tester.transport.socketcan` / `.transport.hardware` — module paths that
  have not existed since Xaloqi TestLab's open-core split moved those classes
  into the `xaloqi-tester-pro` package. The resulting `ModuleNotFoundError` was
  caught and turned into a `pytest.skip`, so **every hardware run reported as a
  skip rather than running any test**, whether or not you held a TestLab licence.

  Now resolved through the supported plugin registry
  (`xaloqi.tester._plugins.get_transport`), and the returned bus is opened
  explicitly — the registry hands back an unopened bus, and `UdsTester` opens one
  itself only when given a string interface, not a bus object. Missing TestLab
  and unlicensed TestLab now produce distinct, loud failures instead of a silent
  skip with a cryptic import message.

  `--can-interface simulator` (the default) and `virtual` were never affected:
  both use the free Apache-2.0 core directly. Verified unchanged —
  `bms_ecu` 69 passed / 2 skipped, `basic_ecu_doip` 155 passed / 3 skipped.


- **`INSTALL.md`'s CI integration example could not work as published.** Its
  `Run diagnostic jobs` step invoked `tools/jobrunner.py` with no licence
  available at all, so a customer copying the recipe hit a licence failure on
  the first step. The key is now set once at workflow level for every step.
  Guarded by `tests/test_install_md_ci_recipe.py`.

- **Corrected licensing claims in `.github/workflows/ci.yml`,
  `docs/ARCHITECTURE.md`, `docs/AI_CONTEXT.md` and `docs/TESTING_STRATEGY.md`.**
  Each described the CI licence allowance as unconditional, which no longer
  matches `codegen.py`, and `AI_CONTEXT.md` pointed at it as the way to run the
  MCP server rather than at a licence key.

- **`metadata.ecu_name` was emitted unescaped into generated C, CAPL, and
  TypeScript output** — the same vulnerability class `_c_safe_text()` fixed
  for DID/DTC/routine names, but never applied to the ECU name itself. A
  quote or `*/` in `ecu_name` (uncontrolled input: `arxml_parser.py` copies
  AUTOSAR SHORT-NAME straight through) produced C that does not compile,
  reachable through the exact `GEN_ECU_NAME` usage already shipping in
  `examples/safeboot_ecu/src/main.c` and `examples/ardep_ecu/src/main.c`
  (`LOG_INF("... : " GEN_ECU_NAME)`). Only a non-fatal warning guarded it;
  codegen exited 0 either way. Fixed by routing `ecu_name` through
  `_c_safe_text()` at every context builder and the routine-handler /
  GUI-catalog inline generators — identity for every real example's
  committed `generated/` output (6 examples verified, timestamp-line-only
  diff). Found by the 2026-09-27 validation campaign.

- **`metadata.version` had the identical unescaped-C-output defect as
  `metadata.ecu_name` above, in the same file** — found during that fix's
  own verification. Emitted raw into `GEN_ECU_VERSION` and every generated
  header comment; only validated as a non-empty string (no character
  restriction at all, unlike `ecu_name`'s advisory warning). Reachable the
  same way, and `GEN_ECU_VERSION` is consumed by the identical
  string-concatenation pattern in `examples/sensor_ecu/src/main.c`,
  `examples/ardep_ecu/src/main.c`,
  `examples/robot_joint_controller_ecu/src/main.c`, and
  `examples/safeboot_ecu/src/main.c`. Fixed the same way — `version` now
  routed through `_c_safe_text()` at every site `ecu_name` was — identity
  verified across the same 6 examples.

### Changed

- **Generated example test suites no longer waive the Xaloqi TestLab licence.**
  Every `examples/*/generated/tests/conftest.py` set a licence-skip environment
  variable at fixture setup, process-wide. Real-transport modes
  (`--can-interface socketcan|pcan|kvaser`) now require a TestLab licence, and a
  refusal **fails the test with a clear message** naming the free alternative and
  the Developer + TestLab / Professional + TestLab bundles — rather than skipping,
  which would report as a pass on a run you asked to drive real hardware with.

  **The default `--can-interface simulator` is unchanged and needs no licence at
  all.** It runs the same tests against the built-in ECU simulator over a virtual
  bus, on the Apache-2.0 `xaloqi-tester` core — the mode the documentation
  advertises as "runnable without hardware". Verified: 69 passed / 2 skipped on
  `bms_ecu`'s regenerated suite.

  All 12 examples regenerated. The change was verified by regenerating every
  example from the *previous* template first and confirming it reproduced the
  committed output byte-for-byte apart from the timestamp, so the diff is
  provably only this change.

### Security

- **Hardened the CI licence allowance in `tools/codegen.py`.** The
  `XALOQI_LICENSE_SKIP` environment variable is now honoured only in a checkout
  that has neither `_license.py` nor the commercial Jinja2 templates — that is,
  a plain public clone, where codegen cannot generate anything in any case (it
  exits 2 at the render step). In a licensed install, where both are present,
  the licence check is **mandatory** and no environment variable waives it.
  Removing one of the two to re-enable the allowance does not work; removing
  both loses the generator.

  Behavioural note for licensed users: if your CI relied on that variable to
  run the commercial tools without a key, it will now refuse. Supply your
  licence key instead — `XALOQI_LICENSE_KEY` from a CI secret, which the tools
  verify offline with no network call. `INSTALL.md`'s CI integration example has
  been corrected to show this, at workflow level so every step sees it, and now
  notes that `--mode harness` needs a Professional-tier key.

  This is a deliberate narrowing, not a new restriction on what your licence
  permits.

## [1.16.0] — 2026-09-26

### Added

- **`safeboot_ecu` now actually arms the MCUboot swap** (#277) — the
  documented DFU sequence (`0x34` → `0x36` × N → `0x37`) previously answered
  `[0x77]` and reset, but nothing ever told MCUboot a new image was staged:
  `boot_request_upgrade()` / `boot_set_pending()` / `BOOT_SWAP` appeared zero
  times anywhere in the repo. A customer following the README got a positive
  response and a reset, and the new firmware never ran.

  Adds `platform/zephyr/zephyr_mcuboot_image_policy.c` — a
  `uds_image_policy_t` (the #232 Phase 1 gate, previously unimplemented for
  any target) that streams a SHA-256 digest over the image header+body
  during `0x36` (`platform/uds_sha256.c`, merged unwired in #284), compares
  it at `0x37` against the image's own SHA256 TLV
  (`platform/uds_mcuboot_image.c`, same PR), and on a match calls
  `boot_request_upgrade(BOOT_UPGRADE_TEST)` from `commit_cb` — `TEST` rather
  than `PERMANENT` because `main.c` already implements the other half of
  MCUboot's revert safety net (`boot_write_img_confirmed()` on the new
  image's own first successful boot).

  Deliberately does NOT re-verify the image's RSA-2048-PSS signature at the
  application layer: this board's MCUboot (`CONFIG_BOOT_SIGNATURE_TYPE_RSA=y`)
  already verifies that signature under its own embedded key before it will
  boot a swapped image, which is the correct, already-proven trust anchor for
  this single-tenant configuration — duplicating it here would add a new
  RSA-PSS primitive to a security-relevant path for no additional guarantee.

  Verified end-to-end on NUCLEO-H753ZI hardware: a full `0x10`→`0x27`→`0x34`→
  `0x36`×425→`0x37`→`0x11` sequence over CAN, correct digest match, swap
  armed, MCUboot performed the swap (`magic=good`), the new image booted
  (`Xaloqi EDS v1.1.0-dfu-test`), self-confirmed (`image_ok=1`), and
  persisted across a subsequent reset.

- **NUCLEO-H753ZI board support** (#277) — `boards/nucleo_h753zi/` and
  `examples/safeboot_ecu/boards/nucleo_h753zi/`. Customer-requested substitution
  for the NUCLEO-H743ZI2, which is heading toward discontinuation. Same
  STM32H7 die family from this stack's point of view: 2 MB dual-bank flash,
  identical FDCAN1 pinout (PD0/PD1), same Nucleo-144 form factor and on-board
  ST-LINK. Zephyr v3.7.0 supports `nucleo_h753zi` as a first-class board.

  Zephyr resolves board overlays by exact board-name path, so the H743ZI2
  overlay does not apply to an H753ZI build — hence the separate directory
  rather than a shared file.

  **This is the first EDS board target validated by actually running the
  firmware on hardware** rather than only cross-compiling it. Doing so
  immediately surfaced #302, #306 and #304, none of which any existing CI job
  could have caught.

- **`run_python_tests.sh` now runs in CI** — new `Canonical Python Suite
  (ADR-005 floors)` job (#296). It owns the per-profile floor tables, decides
  PASS/FAIL/BLOCKED and writes `test-outcomes.json`, and every published
  execution figure derives from it — yet it ran in **no workflow at all**,
  only when a human remembered.

  The consequence was larger than the bookkeeping gap that surfaced it. CI
  executed the generated suite for **`basic_ecu` only**; the other example
  suites appeared in CI exclusively in *"Verify generated test files
  present"* steps — file-existence checks. **1,532 of 2,105 developer-profile
  cases, 72%, across 10 of 11 suites, ran nowhere.**

  Deliberately **not** a required status check (founder decision): it has
  never run in CI, so its flake profile is unknown, and adding a required
  check means a branch-protection ruleset edit — which has already orphaned a
  check once (`run-018`). It runs on every PR, in parallel with a critical
  path already at ~338 s, so it costs roughly no wall-clock. Promotion to
  required is a one-line ruleset edit once it has a track record.

  Runs in the **developer** profile — a public checkout has no `harness/`
  (Professional-tier, #68) — so it gates the developer floor table; the
  professional floors stay covered by the release gate. The exit code alone
  is not the assertion (`ADR-005` rule 5 permits `BLOCKED` on a public run),
  so a second step reads `test-outcomes.json` and fails on any `FAIL`.


- **Fail-closed DFU image verification policy gate — `platform/uds_image_policy.h/.c`**
  (#232 Phase 1, #279). Closes the authenticity/anti-rollback gap an external
  Tier-1 evaluator raised against the 0x34/0x36/0x37 (RequestDownload/
  TransferData/RequestTransferExit) flash-programming flow: a production
  build with SafeBoot enabled and no policy registered now **refuses
  RequestDownload** outright rather than returning a positive
  TransferExit, closing the "documented-but-unenforced" boundary the
  finding actually pointed at.

  `uds_image_policy_t` — `begin`/`update`/`finalise`/`commit`/`abort`
  hooks plus a `policy_flags` bitmask
  (`REQUIRE_SIGNATURE`/`REQUIRE_ANTIROLLBACK`/`REQUIRE_PARAM_RECORD`) —
  registers exactly like `uds_flash_ops_t`. The gate itself stays
  platform-agnostic and MISRA-clean in `core/`; concrete crypto
  (signature/digest verification) is left to the platform-layer policy
  implementation an integrator registers, keeping the "not a bootloader"
  boundary the repo has always documented, now actually enforced instead
  of just documented.

  Also fixes #279 (a dead `crc_check_requested` field in the 0x37 request
  parser that was parsed but never consulted) as part of the same
  0x37 rework — the CRC-mandatory check is now recomputed live per
  request rather than read from a stale cached value.

  Found and fixed during review, before merge: an upload
  (0x35-initiated) transfer could reach 0x34's erase-failure path and the
  image-policy checks in 0x37 without the direction guards the download
  path relies on — 0x37 is the *same* handler for both directions. All
  three call sites in `service_0x37.c` (param-record requirement, the
  CRC-mandatory check, and the finalise/commit block) are now explicitly
  gated on `tctx->direction == UDS_TRANSFER_DIR_DOWNLOAD`; uploads never
  touch image-policy state.

- **#232 Phase 2, hardware-independent half — streaming SHA-256 and an
  MCUboot image header/TLV parser.** `platform/uds_sha256.h/.c` is a
  self-contained FIPS 180-4 SHA-256 with an init/update/final streaming
  API, sized for digesting a firmware image incrementally across 0x36
  TransferData blocks rather than buffering a whole image (there is no
  NRC 0x78 mechanism to buy time at 0x37 — see #282). Verified against
  the published NIST test vectors plus explicit boundary cases at message
  lengths 55/56/57/63/64/65/119 bytes, which is where a subtle
  off-by-one in the padding length field would otherwise hide.

  `platform/uds_mcuboot_image.h/.c` decodes the 32-byte MCUboot image
  header and iterates its TLV trailer (where the image's own SHA-256
  digest and ECDSA-P256 signature live), byte-assembled from the wire
  format rather than pointer-cast onto a `struct image_header *` — flash
  buffers carry no alignment guarantee and a cast would be a MISRA
  Rule 11.3 violation. Every length is bounds-checked by subtraction
  against an already-proven upper bound, so a corrupt `it_len` cannot
  produce an out-of-bounds offset; clean end-of-area and a malformed
  trailer are distinct, explicit outcomes; a caller cannot mistake a
  truncated signature TLV for "nothing more to read." Field layout and
  every magic/type constant were taken directly from this repository's
  own vendored `bootutil/image.h`, not reconstructed from memory.

  Both modules are platform-layer (not `core/`, preserving the MISRA-zero
  boundary), host-testable with no Zephyr dependency, and **unwired** —
  nothing calls them yet. They are the hardware-independent half of the
  Phase 2 Zephyr/MCUboot reference policy; the hardware-dependent half
  (ECDSA-P256 verification against a real signing key, binding into
  `service_0x36.c`/`service_0x37.c`, and calling `boot_request_upgrade()`)
  is tracked on #277/#278 and waits on a NUCLEO-H743ZI2 on the bench.

- **Optional native delete callback for `eds_nvm_ops_t`** (#287).
  `eds_nvm_ops_t` (`platform/platform_api.h`) gains a new, optional
  `remove` field — `NULL` means "no native delete" exactly as before;
  a FreeRTOS flash driver (or the built-in RAM stub, which now
  implements it) that provides one gets a true, unambiguous delete
  instead of #285's sentinel-write fallback, closing that fix's
  documented residual limitation (a coincidental single-byte
  corruption indistinguishable from a deliberate delete) for any
  backend that implements it. Additive and non-breaking: appended at
  the end of the struct, not inserted between existing fields, so
  existing customer code — including this codebase's own documented
  `.nvm = { my_read, my_write, my_is_ready }` positional example —
  keeps compiling unchanged, with `remove` defaulting to `NULL`.

### Changed

- **The Robustness Campaign CI job no longer states a case count in its
  name** (#295, ADR-005 §7). It was `Robustness Campaign (439 tests, 12
  phases)` and executed **292** of those 439 in CI — the codegen phases skip
  without the commercial `tools/templates/`. ADR-005 §7 is explicit that
  counts live in `test-outcomes.json`, never in a job name; the v1.14.0
  execution-truth work stripped them from the names it audited and missed
  this one.

  It is a **required status check**, so the rename went with a
  branch-protection ruleset edit in the same sitting — renaming one without
  the other silently orphans the protection entry with no error
  (`lessons/run-018`, which has already bitten this repo once).

  `README.md`'s CI-pipeline row carried the same 439 and is now countless
  too. The seven `example-*` jobs keep their DID counts: those are config
  facts, verified by `verify_did_counts.py` inside those very jobs, not
  qualification claims — and all seven were checked as accurate.


- **The Zephyr SDK + west setup is now one composite action** instead of four
  copies (#290). `.github/actions/setup-zephyr-sdk/` replaces ~330 duplicated
  lines across `zephyr-stm32`, `zephyr-stm32-safeboot`, `zephyr-nxp` and
  `zephyr-nxp-s32k`. A change to the SDK-install or toolchain-verification
  logic had to be replicated in each by hand, and missing one would silently
  leave that job on stale logic.

  **The copies were not byte-identical, despite the issue describing them
  that way.** The STM32 pair carried a 23-line step-by-step comment and two
  extra `ls` diagnostics in the toolchain-verification failure path; the NXP
  pair did not. The action takes the richer variant, so the NXP jobs *gain*
  those diagnostics — the success path is unchanged for all four.

  `zephyr-native` is deliberately **not** a caller: its dependency list
  genuinely differs (host `gcc`/`g++`/multilib for `native_sim`, no
  `xz-utils` since it downloads no SDK tarball). Parameterising the apt list
  to absorb one caller would add an input for no duplication saved, on the
  longest-running job in the workflow.

  `sdk-version` is an explicit input rather than a read of the workflow's
  `env:` block — workflow-level environment variables are not dependably
  visible inside a composite action's steps, and a silently empty version
  would build a malformed download URL. The action fails fast if it is empty.
  `ZEPHYR_SDK_VERSION` remains the single source of truth; callers pass it in.

  The action failed its own first CI run, in a way worth recording: the
  `${{ env.… }}` example written **inside the input's description** took the
  whole manifest down with `Unrecognized named-value: 'env'`, failing all four
  jobs in ~5 s with a template error. The runner parses expressions anywhere
  in a manifest, prose included — so the comment explaining the design is what
  broke it. New `tests/test_composite_action_expressions.py` asserts that
  every expression in every composite-action manifest names a context that
  exists there, and reproduces that failure locally in 0.01 s instead of a CI
  round-trip.


- **`examples/safeboot_freertos_ecu/generated/tests/` is now committed**, and
  the codegen manifest is no longer tracked anywhere (#293, closing O-3's
  "never decided"). Two inconsistencies, settled in opposite directions:

  - `generated/tests/` was committed for **11 of 12** examples.
    `run_python_tests.sh` globs `examples/*/generated/tests`, so
    `safeboot_freertos_ecu` was absent from the canonical run purely because
    its tests were missing — no deliberate exclusion existed anywhere in the
    repo. Committing it adds a **12th suite** to both profiles, with floors
    measured rather than guessed: **developer 80, professional 130**. On its
    first run it correctly reported `BLOCKED` for having no declared floor,
    which is ADR-005 rule 3 behaving exactly as designed.
  - `generated_files_*.json` was committed for **3 of 12** — against the
    repo's own intent, since it is per-run provenance regenerated with a
    fresh timestamp and read by nothing in CI, the build or the ZIP. The
    three are untracked and `.gitignore` now carries a rule, which it did
    not: without one, any `git add -A` would have restored them.

  Consequent figure update, from real runs in both profiles:
  **2,038 of 3,102** developer and **3,059 of 3,102** professional.

  **The denominator now counts only the suites that can contribute to a
  claim** — the twelve example suites. It is identical in both profiles: the
  same cases are collected either way, and the profile decides how many
  *execute*. The repo-level `tests/` suite is excluded because it has no
  declared floor, so ADR-005 rule 3 reports it BLOCKED and it never counts
  toward a claim — and a suite that cannot count toward a claim does not
  belong in a claim's denominator. It is also the only suite whose collected
  count moves with the *environment* (Python version, optional packages)
  rather than the product, which is what made this figure drift release after
  release.

  This correction was found by the new CI job **on its first run**, which is
  a better argument for the job than anything written above it. The job
  reported `BLOCKED examples/basic_ecu: 426 executed ... below declared floor
  of 573`: `basic_ecu` executes **426** as cloned and **573** in a licensed
  install, because the robustness suite's codegen phases skip without the
  commercial `tools/templates/`. The floor had been derived on a machine
  where those templates were installed and then published against a README
  sentence that says *"this repo, as cloned"*. The developer floor is now
  **426** — the minimum the declared environment guarantees. `lessons/run-037`
  is the class, and this is it recurring one session after it was written.

### Fixed

- **`safeboot_ecu` on STM32H7 silently wiped its own NVM on every single
  boot, destroying the SecurityAccess lockout counter each time** (#304).
  Zephyr's NVS filesystem (`platform/zephyr/nvm_store.c`) is architecturally
  unsound on this SoC: `max-erase-time = 4000` ms per 128 KB sector (the
  STM32H7 devicetree binding's own figure) means a single
  reclamation-triggered erase can legitimately block for up to 4 seconds —
  40x the 100 ms ASIL-B watchdog window — and NVS may trigger that
  reclamation from *any* write, including `core/uds_security.c`'s
  by-design write of `NVM_KEY_SEC_STATE` on every failed SecurityAccess
  attempt (the EDS#211 lockout-bypass-by-reset fix). An attacker sending
  enough bad keys could eventually force a reclamation cycle during a
  security-relevant write — the same watchdog-starvation shape as #312,
  on a path #312's own fix didn't touch.

  Adds `platform/zephyr/nvm_store_append.c/h` — a two-bank (128 KB each),
  log-structured, append-only NVM backend purpose-built for this
  constraint: writes only ever append a framed record
  (`key`/`len`/payload/`crc32`), never erase; erasing happens only during
  compaction, exactly once per compaction, of exactly one whole bank (this
  hardware's own erase-block-size), and is bridged across the watchdog
  with the same bounded `k_timer` technique #312 established in
  `zephyr_flash_ops.c` — scoped to that one call, not a standing bypass.
  Active bank on boot is chosen by a generation counter in each bank's
  32-byte header; a corrupt or missing header on both banks means first
  boot, and both are formatted fresh. Every record's CRC-32 is checked on
  read; a corrupt record is never trusted. Wired into `safeboot_ecu`'s
  build for `nucleo_h743zi`/`nucleo_h753zi` only (`examples/safeboot_ecu/CMakeLists.txt`);
  `native_sim` and other targets are unaffected.

  Found and fixed a second, more severe defect while hardware-verifying
  this new backend: `nvm_store_init()`'s schema-version check called the
  *public* `nvm_store_read()`, which refuses to run before
  `s_initialized` is set — but that flag is only set *after* the schema
  check completes. The check therefore always observed
  "not initialized", always concluded the schema was missing, and called
  `full_wipe()` on every boot, not just the first — silently destroying
  `NVM_KEY_SEC_STATE` on every single reset. Fixed by extracting an
  internal `read_internal()` (no `s_initialized` gate) and using it for
  the schema check, with the public `nvm_store_read()` now a thin gated
  wrapper around it.

  New regression coverage: `tests/unit_runnable/test_nvm_store_append.c`
  (8 cases covering init, round-trip, delete, compaction, CRC-corruption
  rejection, and `erase_all()`'s #280 sec-state exclusion). One case,
  `test_persists_across_reinit`, is written specifically against the
  schema-check defect above; confirmed it fails with a message naming
  that exact defect before confirming it passes against the fix. This
  module defines the same public symbols as `nvm_store_mock.c`, which
  `build_tests.sh`'s and `tests/CMakeLists.txt`'s shared-stack mechanisms
  both already link into every other test — linking both would be a
  duplicate-symbol error, so this one module bypasses that shared archive
  in both build paths (`build_tests.sh`'s new `direct_link_srcs_for_test()`
  case; a standalone `add_executable()` in `tests/CMakeLists.txt`), still
  built and run — under ASan+UBSan included — like every other module.

  Verified end-to-end on NUCLEO-H753ZI hardware: NVM now mounts
  successfully on every boot (`NVM store ready`), and a real security
  property that never held on this hardware before now does — two failed
  SecurityAccess attempts, a genuine UDS `ECUReset`, then a third attempt
  correctly returns NRC `0x36` (`exceededNumberOfAttempts`) instead of
  `0x35`, proving the lockout counter survives a real reboot.

- **`RequestDownload`'s flash erase starved the 100 ms watchdog and
  self-reset the board mid-erase** (#312). Found while proving #277's swap
  end-to-end on hardware: `0x34` never answered — the ECU's serial console
  showed an unprompted, complete MCUboot→Zephyr reboot in the window where a
  response should have arrived, and the freshly-unlocked UDS session was
  gone afterward.

  `platform/zephyr/zephyr_flash_ops.c`'s `z_flash_erase()` issued one
  synchronous `flash_area_erase()` call spanning the entire 768 KB secondary
  slot (6 × 128 KB sectors, #278's layout). STM32H7's own devicetree binding
  declares `erase-block-size = 128 KB` and `max-erase-time = 4000` (ms) —
  manufacturer-documented, not a guess — and the diagnostics poll loop feeds
  the watchdog once per 1 ms tick, between iterations, which it cannot do
  while blocked inside a service handler it called synchronously. A single
  call erasing 6 sectors was essentially guaranteed to exceed the 100 ms
  `CONFIG_DIAG_WDT_WINDOW_MS` before it returned.

  Fixed with a new optional `erase_step_cb` on `uds_flash_ops_t`
  (`platform/uds_flash_ops.h`): erases one bounded increment (≤ one sector)
  per call. `service_0x34.c` now answers `0x34` immediately with NRC `0x78`
  (`requestCorrectlyReceived-ResponsePending`) when the platform supplies
  this callback, then drives the erase across multiple poll-loop iterations
  via the new `uds_service_0x34_pending_tick()` — called once per tick from
  `main.c`, exactly like the existing `uds_periodic_pop_due()` drain —
  repeating `0x78` between chunks (each chunk's own worst case, ≤4000 ms, is
  comfortably under the reference configuration's 5000 ms `P2*max`) and
  sending the real `[0x74]` once the whole region is erased.

  `platform/zephyr/zephyr_flash_ops.c`'s `z_flash_erase_step()` still blocks
  for up to one sector's own worst-case erase time inside a single call —
  bridged by a `k_timer` (`zephyr_flash_ops_set_wdt()`, wired from `main.c`
  right after `diag_wdt_init()`) that feeds the watchdog only for the
  duration of that one bounded HAL call, started immediately before it and
  stopped immediately after. This is a scoped exception for one
  datasheet-bounded operation, not a standing bypass: outside that one call
  — including a genuine diag_task hang elsewhere — the watchdog behaves
  exactly as before.

  New regression coverage: `tests/unit_runnable/test_service_0x34_chunked_erase.c`
  (6 cases: immediate `0x78`, multi-chunk completion and correct
  `transfer_ctx` setup, mid-erase failure, a defensive bound check against an
  `erase_step_cb` that over-reports bytes erased, and pre-emption by a second
  `0x34`). Verified to catch a real defect: a first draft read
  `s_erase_pending`'s fields *after* the call that clears them — caught by
  self-review, then confirmed the new test actually fails against that
  exact bug before confirming it passes against the fix.

  Whole-region `erase_cb` is unchanged and still required — platforms
  without `erase_step_cb` (RAM-backed mocks, FreeRTOS targets not yet
  audited for this) are unaffected.

- **`TransferData`'s first multi-frame block overflowed the CAN RX queue**
  (#313). Found immediately after #312's fix, proving the DFU sequence
  further: `RequestDownload` now completed cleanly, but the very next
  request — a 257-byte `TransferData` block, needing 36 Consecutive Frames —
  never got a response. The board's log showed `can_common: Msgq ...
  overflowed` followed by a run of ISO-TP `UNEXPECTED_PDU` errors as
  Consecutive Frames arrived with no live reassembly context.

  `examples/safeboot_ecu/generated/uds_init.c` configured ISO-TP with
  `block_size = 0` / `stmin_ms = 0` — "tester decides pace, no limit" — which
  is echoed back to the tester in the Flow Control frame as an explicit
  promise the ECU can absorb Consecutive Frames back-to-back with zero
  required spacing. `platform/zephyr/zephyr_can.c`'s 8-frame `k_msgq`
  between the FDCAN ISR and the diagnostics poll loop, drained once per
  ~1 ms tick, could not actually sustain a real 36-frame burst arriving
  faster than that — the ECU was advertising an absorption rate its own
  software queue could not keep.

  This is the first point in the whole #277 hardware bring-up where a real
  multi-frame CF burst was exercised — every earlier CAN test (#311's smoke
  test, #312's own `RequestDownload`) was single-frame or short enough to
  fit in a handful of frames, so this rate mismatch was never exercised
  before.

  Fixed in `examples/safeboot_ecu/CMakeLists.txt` (not the generated file):
  `ISOTP_DEFAULT_BLOCK_SIZE=4` / `ISOTP_DEFAULT_STMIN_MS=1`, both already
  `#ifndef`-guarded in `transport/isotp.h` for exactly this kind of
  per-target override. Caps any burst at 4 frames before the tester must
  wait for the next FC and paces individual frames to roughly the poll
  loop's own drain rate — half the 8-deep queue's capacity, leaving headroom
  for ordinary tick jitter. Verified on hardware: all 425 blocks of a
  108132-byte image transferred cleanly (28.4 s, 3.7 KB/s) with zero queue
  overflows.

- **The STM32H7 Nucleo targets ran the diagnostic CAN bus at 125 kbit/s, not
  the documented 500 kbit/s** (#309). Found on the bench during the #277
  bring-up: a `DiagnosticSessionControl` request drew no response at all.

  The FDCAN node carried `sample-point` but **no bitrate property**, so Zephyr
  fell back to `CONFIG_CAN_DEFAULT_BITRATE`, whose default is 125000. Read off
  the running target before the fix, `FDCAN1_NBTP = 0x12038A13` — NBRP=3
  (prescaler 4) x 160 tq at an 80 MHz kernel clock = exactly 125 kbit/s, with
  the sample point correct at 87.5%. `FDCAN1_ECR` was `0x0` (TEC=0, REC=0) and
  `FDCAN1_PSR` LEC="no change" across 494 frames transmitted at 500 kbit/s by
  the host adapter: at a 4x bitrate mismatch the controller never even saw a
  frame boundary to count as an error.

  The property was lost to a misread deprecation. A previous change removed
  `bus-speed` with the comment *"deprecated in Zephyr 3.7 ... bus speed is
  configured via board DTS clock tree, not this property"* — both halves wrong.
  Zephyr's `dts/bindings/can/can-controller.yaml` says `bus-speed` was
  *"renamed to bitrate"*, and that an absent `bitrate` falls back to the
  Kconfig default. Deleting the property silenced the warning and changed the
  bus speed.

  Fixed by adding `bitrate = <500000>;` to the four affected overlays
  (`nucleo_h743zi` and `nucleo_h753zi`, repo-level and `safeboot_ecu` copies)
  and correcting the comment. Verified on target: `FDCAN1_NBTP` is now
  `0x12008A13` — prescaler 1 x 160 tq = 500 kbit/s, sample point still 87.5%.

  Unaffected: `native_sim`, `ardep_ecu` and the other per-example overlays,
  which still carry the deprecated-but-functional `bus-speed = <500000>` and
  therefore do run at 500 kbit/s. Renaming those to `bitrate` would clear their
  deprecation warnings and is worth doing separately.

- **`safeboot_ecu`'s flash layout left no room for MCUboot, and its partitions
  straddled erase-sector boundaries** (#278). The overlay's `partitions` node
  defined no `boot_partition` at all: `image-0` began at flash base
  `0x08000000`, which is also where MCUboot's own build links, since
  `zephyr,code-partition` falls back to `slot0_partition` when no
  `boot_partition` node exists. Confirmed by inspecting a real MCUboot build:
  `CONFIG_FLASH_LOAD_OFFSET=0x0`, identical to the application's. Flashing both
  would have placed the bootloader on top of the application image.

  Restoring the README's old 64 / 896 / 896 / 192 KB split would have
  reintroduced a second defect: none of those sizes is a multiple of the
  STM32H7's 128 KB hardware erase sector, so an erase of one partition could
  corrupt the tail of its neighbour. The layout is now sector-aligned
  throughout, with `image-0` and `image-1` kept equal as MCUboot's swap
  requires:

  | Partition | Base | Size | Sectors |
  |---|---|---|---|
  | `boot_partition` | 0x08000000 | 256 KB | 2 |
  | `image-0` | 0x08040000 | 768 KB | 6 |
  | `image-1` | 0x08100000 | 768 KB | 6 |
  | `diag_nvs` | 0x081C0000 | 256 KB | 2 |

  Verified on hardware: MCUboot links at `0x0`/`0x40000`, `west sign` targets
  `image-0` at offset `0x40000` size `0xC0000`, and the board boots through
  MCUboot into the signed application.

- **`examples/safeboot_ecu/README.md` documented a procedure that does not
  work, and wiring that is backwards** (#278). Corrected against what was
  actually executed on hardware:
  - the flash-layout table matches the overlay (the overlay is the source of
    truth);
  - the FDCAN1 wiring table had `TXD`/`RXD` crossed. On a CAN transceiver
    `TXD` is an *input* driven by the controller's transmit pin, so PD1
    (`FDCAN1_TX`) connects to `TXD` and PD0 (`FDCAN1_RX`) to `RXD` — straight
    across, not crossed. The connector was also wrong: the CAN pins are on
    **CN9** (Zio pins 27 and 25), not CN8, per ST UM1974 Table 20;
  - both `west build` invocations now pass the board overlay and `.conf`
    explicitly, without which the build fails (`DIAG_CAN_DEV undeclared`);
  - the MCUboot build additionally needs its own `app.overlay` named
    explicitly, and must **not** be given the application's `.conf` — doing so
    arms a 100 ms watchdog inside the bootloader that nothing feeds, producing
    a reboot loop in which MCUboot logs `Swap type: none` and the application
    never starts;
  - `west flash` selects the *unsigned* `zephyr.hex`, which MCUboot rejects;
    the signed image must be named explicitly.

- **The ASIL-B hardware watchdog was never active on any supported board, and
  STM32 targets reset every ~100 ms and could not boot** (#306). Found on real
  hardware during the H753ZI bring-up.

  `platform/zephyr/zephyr_wdt.c` resolved the watchdog with
  `DEVICE_DT_GET_OR_NULL(DT_NODELABEL(wdt0))`. **No board this project targets
  defines a node label `wdt0`** — `nucleo_h743zi`/`nucleo_h753zi` use
  `watchdog0 = &iwdg`, `frdm_mcxn947` uses `&wwdt0`, `mr_canhubk3` uses
  `&fs26_wdt`. `DEVICE_DT_GET_OR_NULL()` resolves a nonexistent node to `NULL`
  silently at compile time, so this built cleanly everywhere and took the
  "no watchdog, degrade gracefully" path — intended for `native_sim` — on
  **every real target**. `diag_wdt_feed()` has therefore been a permanent
  no-op, and the ISO 26262-6 ASIL-B supervision claim in that file's own
  header was unmet on hardware, with only a `<wrn>` to show for it.

  On STM32 the consequence was worse than lost supervision: Zephyr's IWDG
  driver arms the watchdog at boot (`CONFIG_IWDG_STM32_INITIAL_TIMEOUT`,
  default 100 ms) unless `CONFIG_WDT_DISABLE_AT_BOOT=y`. Armed and never fed,
  it reset the board every ~100 ms, forever — the ECU could not complete
  boot. This masqueraded as an NVS crash (#304); it is not, and no CPU fault
  is involved (GDB breakpoints on `z_arm_fault`/`z_fatal_error` are never
  reached — it is a clean hardware reset).

  A second, independent defect in the same function surfaced once the device
  resolved: `wdt_install_timeout()` returned `-ENOTSUP` on every STM32 target,
  because the IWDG has no pre-reset interrupt and
  `drivers/watchdog/wdt_iwdg_stm32.c` rejects any non-NULL `callback` — which
  EDS always set. The pre-reset callback only emits a log line (its own SAFETY
  NOTE forbids doing anything else there), so it is now retried without the
  callback when a driver refuses it: the diagnostic nicety degrades, the reset
  stays armed.

  Fixes: resolve via `DT_ALIAS(watchdog0)` with a `DT_NODELABEL(wdt0)`
  fallback for boards using that convention; retry timeout installation
  without the optional callback on `-ENOTSUP`; and a `BUILD_ASSERT` that
  **refuses to compile** `CONFIG_WATCHDOG=y` against a devicetree exposing no
  watchdog, so this cannot silently regress (mirrors the fail-closed precedent
  in `platform/freertos/freertos_flash_ops.c`, EDS#215).

  Verified on real NUCLEO-H753ZI hardware: the board now boots to
  `UDS stack ready.` and runs stably, logging
  `WDT: Armed with 100 ms window (channel 0).` — the watchdog is armed and
  fed by the poll loop for the first time.

  Neither CI nor host tests could have caught this: every Zephyr job is a
  cross-compile that never executes the image.

- **The Robustness Campaign failed 21 tests in any licensed install, while CI
  reported it green** (#295). `examples/basic_ecu/generated/tests/
  test_robustness_*.py` gate their codegen tests on `tools/templates/` being
  present — the commercial deliverable, gitignored and absent from a public
  checkout, present in **every** Developer/Professional install after
  INSTALL.md Step 2. CI checks out the public repo, so they skip:

  ```
  CI (public checkout):          292 passed, 147 skipped   -> green
  Licensed install (templates):  21 FAILED
  ```

  All 21 shared one cause: the fixtures declared no `can:` section, and
  codegen has rejected that since the **#226 ASIL CAN-ID gate** shipped in
  v1.13.4. Three releases of a suite a paying customer is invited to run,
  red on their machine and green on ours.
  `TestCustomerStartFromScratch::test_fresh_yaml_codegen_exits_0` is among
  them — a test that models a new customer's first config.

  **The quieter half was worse.** Sixteen `assert rc != 0` negative tests in
  `test_robustness_F_codegen_limits.py` were **false passes**: the CAN gate
  rejected the config before the condition under test — `data_length: 4096`,
  a duplicate DID id — was ever evaluated. Proven by handing the old fixture
  a perfectly valid `data_length: 17` and watching codegen still exit 1.
  Those assertions proved nothing about the limits they name (run-014).

  Every fixture now declares explicit CAN ids, uniformly — including phases
  K and L, which do not invoke ASIL codegen today but would hit the same
  trap the moment someone added a test that did. New
  `tests/test_robustness_fixtures_are_valid.py` enforces it, and runs in a
  plain public checkout because it reads the fixture text rather than
  executing codegen — so CI can see the guard even though CI cannot see the
  tests it protects.

  A licensed install now runs **439 passed, 0 failed** across all 12 phases.

- **Published execution figures were stale, and the guard could not tell**
  (O-100). Every doc stated *1,958 / 2,782 of **2,981***; a real run collects
  **3,019**. `scripts/verify_doc_counts.py` passed green throughout, because
  it derived the executed halves from the floor tables but checked the
  collected total only for *consistency between documents* — and they were
  consistently wrong. It now cross-checks against `test-outcomes.json`
  (ADR-005 rule 6) whenever a real run is on the machine, and says so
  explicitly when it is not.

  Fixing #295 raised the counts, since 21 previously-failing tests now
  execute: **2,105 of 3,019** developer, **2,929 of 3,019** professional.
  `basic_ecu`'s floors move 426 → 573 and 482 → 629.

  Filed while fixing this: **#296** — `run_python_tests.sh`, the canonical
  ADR-005 runner every published figure derives from, is executed by no CI
  workflow at all. That is why the denominator could drift unnoticed.

- **`verify_doc_counts.py` failed in every licensed install** (#294). It
  walked `tools/templates/` — the commercial overlay, whose prose this repo
  does not own — so the script passed in CI and reported 5 problems for any
  customer who ran it. The overlay (plus `harness/` and `safety_docs/`) is
  now excluded; those docs are checked in `Xaloqi/EDS-toolchain`.


- **Generated code that a routine-free or QM configuration could not build,
  and stale generated code that survived regeneration.** Two halves of one
  defect: codegen decided per-run which files to emit, but nothing else in
  the system was conditional. `uds_init.c` includes `routine_handlers.h`
  and `uds_init.h` includes `safety_config.h` unconditionally, and
  `CMakeLists.txt` compiles `routine_handlers.c` and
  `did_safety_wrappers.c` unconditionally — yet codegen skipped emitting
  them for a config with no `routines:` block, or when `--safety-wrappers`
  was not passed. **All 12 shipped examples reproduce it**; none exercised
  it, because every example declares routines and every documented command
  passes the flag.

  The second half is the one that mattered. Because emission was
  conditional, the *output directory* was never reconciled: regenerating
  with a config that no longer declared routines left the previous
  configuration's `routine_handlers.c` in place, still registering
  RoutineControl identifiers the engineer had just removed from the YAML —
  and CMake still compiled it in. On a BMS those are actuation routines
  (`BMS_ForcePassiveBalance`, `BMS_ContactorFunctionalTest`). The same
  mechanism left an unrelated ECU's `did_safety_wrappers.c` and
  `safety_config.h` behind when `--safety-wrappers` was dropped, so the
  ASIL-B chain in the image wrapped a DID set that no longer existed.
  Codegen exited 0 printing "Generation complete" in every case.

  **`--safety-wrappers` now gates ASIL validation enforcement, not
  emission.** `safety_config.h`, `did_safety_wrappers.{h,c}` and
  `routine_handlers.{h,c}` are emitted on every run; the templates render a
  correct empty routine table. What stays conditional (`tests/` via
  `--test-gen`, `sovd_cda.json` via `--sovd`, the GUI catalog) is now
  reconciled against the output directory's own previous manifest in a new
  Step 4E, which removes only files codegen itself recorded writing there
  and never touches anything outside `--out`.

  Verified as an identity transform on the shipped examples: all 12
  regenerated, **363 files, zero substantive diffs** (timestamp lines only)
  — which is also precisely why CI never saw the defect.

  Also fixed in the same pass, because it is what made the manifest
  unusable as a reconciliation key: `write_manifest()` recorded paths via a
  hard-coded `output_dir.parent.parent.parent`, meaningful only for this
  repo's `examples/*/generated/` layout and producing unresolvable
  fragments anywhere else. Paths are now relative to the output directory,
  a Phase 2A and a Phase 3 manifest can no longer coexist describing the
  same directory, and the three committed example manifests no longer carry
  a developer-machine absolute path into the public repo.

- **`nvm_store_erase_all()` no longer clears the SecurityAccess lockout
  record** (#280). The primitive has no authorization concept of its
  own — a future diagnostic-reachable reset routine calling it could have
  silently cleared `NVM_KEY_SEC_STATE` (the attempt-counter/lockout
  record, EDS#211) as an unreviewed side effect. Not a live bug (no such
  call site exists today), but closed before one is added. The one
  privileged path that still wipes it — Zephyr schema migration — is
  unaffected; it calls `nvs_clear()` directly, not this function.
- **`platform/` SPDX headers reconciled with `COMMERCIAL_NOTICE.md`**
  (#281). Two files carried `Apache-2.0` against a directory documented
  as wholesale `GPL-2.0-only`. `freertos_flash_ops.c` — shipped runtime
  code, not example code — is now `GPL-2.0-only` like its Zephyr peer.
  `freertos_rng_example.c` — genuinely copy-and-adapt reference code,
  never compiled into the runtime — stays `Apache-2.0`, now as a named,
  explained exception in `COMMERCIAL_NOTICE.md` rather than an
  unreconciled mismatch.
- **FreeRTOS's NVM delete sentinel is now recognized as absent, not
  corrupt** (#285). `platform/freertos/freertos_nvm.c` has no native
  delete primitive, so `nvm_store_delete()` overwrites a record with a
  single `0x00` byte instead. For `NVM_KEY_SEC_STATE`, that collided
  with `uds_security_nvm_load()`'s own corrupt-record detection (a
  record shorter than the full 12-byte format is reported as corrupt,
  EDS#211) — so a delete didn't read back as "no persisted state,
  start from zero" on this backend, it read back as a data-corruption
  error, and with `nvm_load_fail_closed` configured true that locks
  SecurityAccess out for the rest of the power cycle. Surfaced while
  fixing #280's FreeRTOS schema-migration path; predates it and is
  fixed independently. `platform/freertos/freertos_nvm.c`'s own
  `nvm_store_read()` — the one backend that actually produces this
  pattern — now recognizes it and reports
  `UDS_STATUS_ERR_DID_NOT_FOUND`, scoped to `NVM_KEY_SEC_STATE`
  specifically (documented as a named convention,
  `NVM_STORE_DELETE_SENTINEL_LEN`/`_BYTE` in `platform/nvm_store.h`).
  `core/uds_security_nvm.c` is unchanged and keeps failing closed on
  every other backend, where this exact byte pattern could only mean
  genuine corruption. A sentinel can only ever be a heuristic, not a
  true delete — the residual gap (a genuine single-byte corruption
  coincidence on `NVM_KEY_SEC_STATE` is now also read as absent) is
  documented explicitly rather than left implicit, and a true delete
  primitive for `eds_nvm_ops_t` that would close it entirely is
  tracked separately as #287.

- **CI now compile-verifies `safeboot_ecu` against `nucleo_h743zi`, and
  four real build bugs it immediately found are fixed** (#200).
  `examples/safeboot_ecu` — including `nvm_store_init()`'s wiring, added
  by an earlier fix for this same issue — had never actually been built
  by CI; the only existing job for this example validates generated
  files, not a real `west build`. New `zephyr-stm32-safeboot` job closes
  that gap, mirroring the existing `basic_ecu`/`nucleo_h743zi` build job.
  The first real compile immediately surfaced four genuine,
  previously-invisible defects in already-merged code, fixed here:
  - `platform/zephyr/zephyr_flash_ops.c` referenced `FLASH_AREA_ID`,
    which does not exist in Zephyr v3.7.0 (this project's pinned
    revision, `west.yml`) — renamed to `FIXED_PARTITION_ID` some
    releases back. Renamed at both the `#ifndef` guard and the macro
    definition; corrected the same stale name in `platform/uds_flash_ops.h`,
    `platform/zephyr/zephyr_flash_ops.h`, and `docs/INTEGRATION_GUIDE.md`.
  - The OTA-slot DTS partition (`boards/nucleo_h743zi/nucleo_h743zi.overlay`
    and its `examples/safeboot_ecu`-local copy) was missing the
    `image_1` node label `FIXED_PARTITION_ID(image_1)` resolves by —
    its own comment already claimed to target it, but nothing had
    actually given the node that label.
  - `CONFIG_STREAM_FLASH` was never set — without it, Zephyr's entire
    `IMG_MANAGER` Kconfig menu (which selects `MCUBOOT_BOOTUTIL_LIB`,
    the library providing `boot_is_img_confirmed()`/
    `boot_write_img_confirmed()`, called from `main.c` right after
    `uds_generated_init()`) stays invisible, so no assignment inside it
    could ever take effect.
  - The same OTA-slot partition also needed a third DTS label,
    `slot1_partition` — the canonical name MCUboot's own bootutil
    library (not this repo's code) hardcodes internally to find the
    secondary slot, a direct parallel to `slot0_partition` already
    being correctly dual-labelled on the primary slot two lines above.

  Each was reachable only once the previous one let the build get
  further than any CI job ever had for this file. Issue #200 itself
  stays open pending real-hardware validation — unaffected by this fix,
  which closes the compile-verification gap the issue's own tracking
  comment named as the remaining blocker, not the hardware-validation
  bar it's actually waiting on.

### Security

- **`safeboot_ecu` now enforces anti-rollback / downgrade protection**
  (#232 Phase 3): MCUboot's `CONFIG_MCUBOOT_DOWNGRADE_PREVENTION` (SW-based,
  compatible with this board's default `BOOT_SWAP_USING_MOVE` swap mode —
  no `scratch_partition` is defined) refuses to swap in an image whose
  version is not strictly greater than the currently-running one. Closes
  the threat #232's own review flagged: a tester with valid SecurityAccess
  credentials — the same credentials the `0x34`-`0x37` DFU sequence already
  requires — flashing an older, previously-superseded signed image
  (including one with a known, since-fixed vulnerability).

  No new imgtool flag needed: the check uses the `--version` value the
  signing step (`examples/safeboot_ecu/README.md` step 3) already sets on
  every image. Residual limits, both inherent to any *software* rollback
  check: it compares a declared version number, not a tamper-proof counter;
  and a physical-access attacker with a JTAG/SWD probe can write flash
  directly, bypassing the check entirely. A hardware monotonic counter
  (`CONFIG_MCUBOOT_HW_DOWNGRADE_PREVENTION`) is available in MCUboot for
  products that need to close that gap too, but needs a counter backend
  this SoC doesn't have wired up today.

  Verified end-to-end on NUCLEO-H753ZI hardware: a genuine upgrade
  (v2.0.0 → v3.0.0) swapped correctly and booted; an attempted downgrade
  (v2.0.0 → v1.0.0), pushed through the full UDS DFU sequence exactly as a
  real tester would, was refused by MCUboot — confirmed by reading the
  primary slot's image header directly from flash post-reset (version
  field unchanged at 2.0.0) — and the board continued running normally
  afterward (no bricking, no reboot loop).

### Documentation

- **DFU firmware authenticity boundary explicitly documented** (#232), per
  an external Tier-1 PoC review flagging the *original* gap as P1: EDS's
  own `0x34`/`0x36`/`0x37` integrity checks (CRC-32 on both platforms;
  SHA-256 digest match on Zephyr, #277) prove a transferred image is
  internally self-consistent, not that it is authentic or came from a
  trusted source. Real authenticity on `safeboot_ecu` is delegated entirely
  to MCUboot's own RSA-2048-PSS signature check, which is active only if
  the integrator's separate MCUboot build actually enables it
  (`-DCONFIG_BOOT_SIGNATURE_TYPE_RSA=y` with a real key) — nothing fails
  closed if that step is skipped or a test key is left in place.
  Anti-rollback is now implemented (see the Security entry above);
  `safeboot_freertos_ecu` has neither guarantee — no bootloader ships with
  it, and `platform/freertos/freertos_flash_ops.c` is CRC-32 transport
  integrity only.

  This is a deliberate integration-boundary decision, not a gap EDS
  intends to close by becoming a bootloader itself, but the boundary was
  previously only informal (an internal roadmap note) and undocumented in
  the public repo. Documented in `examples/safeboot_ecu/README.md` (a new
  "Security boundary" section, plus inline call-outs at the MCUboot-build
  and image-signing steps) and `docs/Safety_Model.md` §10 (a new
  Safety-Boundaries table entry for the ASIL-B safety-case audience). No
  code change — the underlying behaviour (and the #277 digest check's
  actual guarantee) is unchanged; only the documented boundary is new.

## [1.15.0] — 2026-09-11

### Added

- **`examples/basic_ecu_doip_freertos` can now serve real DoIP traffic on
  QEMU** — unblocks `xaloqi-compatibility-tests#7`. Setting
  `-DLWIP_DIR=/path/to/lwip` builds the example against real lwIP plus a new
  guest-side Ethernet driver, instead of the compile-only socket stub whose
  every call returned `-1`.

  New, all under `examples/basic_ecu_doip_freertos/`:

  - `boards/qemu_cortex_m4/lwip_port/ethernetif_lan9118.c` — polled lwIP
    netif driver for the SMSC LAN9118 MAC that QEMU's `mps2-an386` machine
    emulates at `0x40200000`. Register semantics were taken from QEMU's own
    `hw/net/lan9118.c` rather than the datasheet, since QEMU implements a
    documented subset. Polled rather than interrupt-driven: at DoIP's
    one-client request/response traffic level polling costs nothing
    measurable and removes the ISR/`FromISR`/NVIC-priority class of bug
    entirely.
  - `boards/qemu_cortex_m4/lwip_port/sys_arch.c` + `lwipopts.h` + `arch/` —
    lwIP `NO_SYS=0` OS abstraction on FreeRTOS primitives. Written here
    rather than pulled from `lwip-contrib` (a second repository) for ~250
    lines.
  - `src/eds_net.c` — netif bring-up and RX poll task. Static addressing
    (10.0.2.15/24, gw 10.0.2.2) because QEMU's slirp network is fixed and
    DHCP would only negotiate back the hard-coded value.
  - `boards/qemu_cortex_m4/startup.c` — ARMv7-M vector table and C runtime
    startup (see below).

  lwIP is **not** vendored into the repository. It is fetched and pointed at
  via `LWIP_DIR`, exactly as `FREERTOS_DIR` already works and as `west.yml`
  does for Zephyr — the existing convention for third-party dependencies
  here. Pinned upstream: lwIP `STABLE-2_2_1_RELEASE`.

  **The default build is unchanged**: with no `LWIP_DIR`, the example still
  compiles against `boards/qemu_cortex_m4/lwip_stub` exactly as before.

  Verified against real traffic, not just a successful compile: the
  `xaloqi-compatibility-tests` `core_validation` campaign passes 8/8 over
  real DoIP/TCP to the QEMU guest (tester present, extended session,
  AES-128-CMAC SecurityAccess level 1, `0xF190` read, DTC read/clear/read,
  return to default), 52 ms total. Against the stub build the identical
  campaign fails at `DoIP: Routing Activation Response timed out`.

  Note for anyone reproducing this: a bare TCP connect to the forwarded host
  port succeeds **even against the stub build**, because QEMU's slirp
  `hostfwd` accepts on the host side before it can know whether a guest
  listener exists. Connect success is not evidence of anything; only a
  completed DoIP exchange is.

### Fixed

- **`tools/requirements.txt` is now the single source of truth for the Python
  toolchain's dependencies, and the delivery ZIP ships this exact file.** A
  second, divergent copy lived in the EDS-toolchain repo and the ZIP staged
  that one, so INSTALL.md Step 2's `unzip -o` replaced this file with a list
  that omitted `pytest`, `pycryptodome` and `pyelftools` — while INSTALL.md
  Step 6 still instructed customers to run `pytest`. A customer who followed
  "install everything at once" literally had no pytest by the time they
  reached Step 6. The commercial copy is deleted in `EDS-toolchain#<PR>`; this
  file gains `anthropic` (for `eds_ai.py`) and the toolchain copy's tighter
  `cryptography`/`PyJWT` pins so nothing is lost in the merge.
- **INSTALL.md corrections found by executing it literally from a fresh
  clone** (2026-09-11 validation campaign):
  - the Developer tier list said **17** Jinja2 templates; there are **18**
    (`ls tools/templates/*.j2`). Every other doc already said 18.
  - Step 5's expected output showed "(5 standard files + 3 safety wrapper
    files)" and `[5/5] Manifest skipped (--no-manifest).`; a real run of the
    documented command writes **6** standard files (`dtc_config.h`, since
    #176/#249), 3 safety files, 2 routine-handler files, and *writes* the
    manifest.
  - the Developer tier was described as including "7 specialist ECU
    examples". Those examples are in the public repo; what the tier adds is
    the codegen engine that regenerates their output.
  - Step 3 claimed `tools/requirements.txt` installs "everything at once".
    It does not include `python-can`, which is only needed for a real CAN
    interface — now stated explicitly.


- **`basic_ecu_freertos` and `sensor_ecu_freertos` advertised `-DBOARD=stm32h7`
  and `-DBOARD=stm32f4` options that could never produce a working image**
  (#272, found while fixing #268 — separate defect, deliberately not fixed
  there). `stm32h7` pointed at a linker script that does not exist
  (`boards/stm32h7/linker.ld`); the `if(EXISTS ...)` guard around the link
  step then silently fell through to linking with no memory layout and no
  vector table at all. `stm32f4` was worse: it shared `qemu_cortex_m4`'s
  linker script, whose `FLASH` region starts at `0x00000000` — the real
  STM32F4's internal flash starts at `0x08000000`, so an image linked this
  way cannot run on the part. Neither was ever caught because, until #268,
  no FreeRTOS example produced a non-empty binary at all, and only
  `qemu_cortex_m4` is exercised in CI.

  Rather than build out real board support for two parts nobody has asked
  for, both now fail loudly at configure time with `FATAL_ERROR` — an
  advertised board option that silently links an unbootable image is worse
  than no option, which is #268's whole lesson applied one level up. The
  generic `else()` fallback (unknown `BOARD` → `message(WARNING ...)` +
  Cortex-M4 flags) is gone for the same reason. `-DBOARD=qemu_cortex_m4` is
  unaffected and was rebuilt to confirm: `basic_ecu_freertos` still links to
  the same `.text` 23236 B / `.data` 68 B / `.bss` 70244 B as #271 produced.

  `safeboot_freertos_ecu` was not affected — both of its board options
  already resolve to real directories.

- **The three remaining FreeRTOS examples produced non-functional binaries**
  — `basic_ecu_freertos`, `sensor_ecu_freertos` and `safeboot_freertos_ecu`
  (both of its boards). Same defect as `basic_ecu_doip_freertos` below, still
  present in every example that PR did not touch: each declared
  `ENTRY(Reset_Handler)` in its linker script while defining neither a vector
  table nor a `Reset_Handler`, so the linker warned `cannot find entry symbol
  Reset_Handler; defaulting to 00000000` and `--gc-sections`, with no root to
  trace from, discarded the whole program. `basic_ecu_freertos` linked to 144
  bytes of `.text` — newlib syscall stubs, with `main` absent from the symbol
  table entirely. These images could never have booted.

  **This is a behaviour change**: the binaries these examples produce did
  nothing at all before and now run.

  - New `examples/common/boards/qemu_cortex_m4/` — shared board support for
    every FreeRTOS example targeting `-DBOARD=qemu_cortex_m4`: `startup.c`
    (ARMv7-M vector table with the FreeRTOS `vPortSVCHandler` /
    `xPortPendSVHandler` / `xPortSysTickHandler` slots wired, `.data` copy,
    `.bss` zeroing, call to `main()`), `freertos_hooks.c`
    (`vApplicationGetIdleTaskMemory()`, required by
    `configSUPPORT_STATIC_ALLOCATION = 1` and defined nowhere in the
    repository until now), and `board_log.c` (polled CMSDK UART0 boot log).
    Shared rather than copied three times because all three
    `qemu_cortex_m4` board directories specify identical FreeRTOS settings
    and the same QEMU machine — the precedent set by
    `cmake/eds_service_sources.cmake`.

    `basic_ecu_doip_freertos` is deliberately left on its own local copy and
    is **not** modified by this change: it is the one FreeRTOS target with a
    proven end-to-end DoIP campaign behind it, and that campaign cannot be
    re-run here. Consolidating it is tracked separately.

  - New `examples/safeboot_freertos_ecu/boards/nucleo_h743zi/startup.c` —
    a *separate* implementation for the real MCU, not a copy of the QEMU
    one. The STM32H743 boots from `0x08000000`, not `0x00000000`, and has
    150 external interrupts against the `mps2-an386`'s 32, so its table is
    166 entries where the QEMU one is 48. The IRQ count is from ST's own
    CMSIS device header (`stm32h743xx.h`, `WAKEUP_PIN_IRQn = 149`); the
    memory map matches this repository's Zephyr board files for the same
    part. `Reset_Handler` also sets `VTOR` explicitly, because the H7 boot
    address is programmable and this example documents running after a
    customer bootloader's bank swap.

  - New `examples/safeboot_freertos_ecu/boards/nucleo_h743zi/freertos_hooks.c`
    — that board's `FreeRTOSConfig.h` is stricter than the QEMU ones and
    needs three hooks, not one: `configCHECK_FOR_STACK_OVERFLOW = 2` and
    `configUSE_MALLOC_FAILED_HOOK = 1` additionally require
    `vApplicationStackOverflowHook()` and `vApplicationMallocFailedHook()`.

  Two further link failures surfaced only once a vector table gave
  `--gc-sections` something to keep — both previously masked, both real:

  - **`safeboot_freertos_ecu` on `qemu_cortex_m4` could not fit its own
    `.bss`.** The QEMU build backs the OTA staging slot with a RAM stub
    (`s_stub_flash`) that is 896 KB — the size of the `image-1` partition it
    stands in for — while the board's `linker.ld` declared 256 KB of SRAM:
    `region `SRAM' overflowed by 725696 bytes`. The declaration is now the
    full 4 MB the `mps2-an386` actually provides at `0x20000000`.

  - **`safeboot_freertos_ecu` on `nucleo_h743zi` could not link at all in
    its documented hardware configuration.** With
    `-DSTM32_HAL_DIR=...` the build compiles `stm32h7xx_hal_flash.c`, whose
    `FLASH_WaitForLastOperation()` calls `HAL_GetTick()` — defined in
    `stm32h7xx_hal.c`, which this example does not compile: `undefined
    reference to 'HAL_GetTick'`. New `boards/nucleo_h743zi/hal_timebase.c`
    supplies it from the FreeRTOS tick rather than pulling in
    `stm32h7xx_hal.c`, whose `HAL_InitTick()` would take ownership of
    SysTick — which FreeRTOS already owns via vector slot 15.

  Building `-DBOARD=nucleo_h743zi` *without* `-DSTM32_HAL_DIR` now fails at
  configure time with an explanation, instead of overflowing DTCM by 910 KB
  at link time: the RAM stub is a QEMU-only construct and cannot fit that
  MCU.

- **`examples/basic_ecu_doip_freertos` produced a completely empty
  binary.** The example had no vector table and no `Reset_Handler` anywhere
  in the repository, so the linker warned `cannot find entry symbol
  Reset_Handler; defaulting to 00000000` and — with no root to trace from —
  `--gc-sections` discarded the entire program. The resulting ELF had
  `.text` size **0**, `.data` 0 and `.bss` 0. It linked, which is why the
  compile-only CI leg reported success for as long as it has existed.
  `boards/qemu_cortex_m4/startup.c` now supplies the vector table (with the
  FreeRTOS `vPortSVCHandler` / `xPortPendSVHandler` / `xPortSysTickHandler`
  slots wired), `.data` copy, `.bss` zeroing and the call to `main()`.

- **`examples/basic_ecu_doip_freertos` never defined
  `EDS_PLATFORM_FREERTOS`**, unlike every other FreeRTOS example
  (`basic_ecu_freertos`, `sensor_ecu_freertos`, `safeboot_freertos_ecu`).
  `platform/freertos/freertos_nvm.c` guards its entire body on that macro,
  so the file compiled to an empty translation unit and
  `nvm_store_read` / `nvm_store_write` / `nvm_store_is_ready` were
  undefined at link time. Masked by the `--gc-sections` bug above.

- **`eds_platform_init()` rejected the DoIP-only configuration it is
  documented to support.** It returned `UDS_STATUS_ERR_INVALID_PARAM`
  whenever `cfg->can_send == NULL`, but `basic_ecu_doip_freertos` passes
  `NULL` deliberately — there is no CAN in a DoIP-only build. The example
  could never have got past step 1 of its own integration sequence. The
  check, and the `freertos_can_init()` call below it, are now guarded on
  `EDS_DOIP_ONLY_BUILD` (that call was also an undefined reference, since
  the DoIP-only build does not compile `freertos_can.c`).

- **`examples/basic_ecu_doip_freertos/src/main.c` called `vTaskDelay()` from
  its pre-scheduler fatal-error paths**, before `vTaskStartScheduler()`.
  Replaced with plain halt loops, and each now reports the failing step over
  the board UART instead of hanging silently.

- Link flags changed from `-nostdlib` to `-nostartfiles` (plus
  `--specs=nano.specs`). The compiler emits `memcpy`/`memset` calls from
  ordinary struct and array initialisation, and lwIP additionally needs
  `memcmp`/`strlen`; under `-nostdlib` those were simply unresolved. The
  link only appeared to succeed because `--gc-sections` had already
  discarded every caller.

- **Corrected a factual error about `native_sim_doip_realzeth.conf` that
  v1.14.0 shipped** (#257). Two `ci.yml` comments and the
  `native_sim_doip.conf` header described the real-DoIP zeth-bridge
  configuration as living on a *"diagnosed-but-not-yet-merged"* branch. It
  is neither diagnosed-only nor unmerged: it landed on `main` in **#242 on
  2026-09-03**, and `xaloqi-compatibility-tests`' `compat.yml` has been
  running the real DoIP/TCP leg against it ever since — which is why
  `xaloqi-compatibility-tests#4` is closed. The comments now point at the
  file as the supported host-reachable configuration, and say why this
  example stays loopback-only on purpose: it needs no host network setup,
  so it works in any clone or CI runner without `sudo`.

  The v1.14.0 entry below repeats the same wrong claim. It is **left as
  written**: those notes were extracted verbatim into the published GitHub
  Release, and silently editing the record would desync the two. This entry
  is the correction.

  The error propagated by being copied rather than checked — written once
  in a CI comment, then repeated into an issue, a config header and a
  campaign record, none of which verified whether the file was actually on
  `main`. One `git show origin/main:<path>` would have caught it at any
  point.

- **Two pre-existing MISRA C:2012 Rule 20.9 findings in `platform/`** (#269),
  found incidentally while running `misra_analysis.py` over #267's changed
  code — not introduced by that PR. `platform/platform_api.h` used
  `#if ISOTP_ENABLE_CAN_FD` without the macro being defined anywhere in the
  include path for builds that don't set it, so the preprocessor silently
  evaluated it to `0`. Rule 20.9 exists exactly to catch that: a typo in the
  macro name would have looked identical. Now defaulted locally
  (`#ifndef`/`#define ISOTP_ENABLE_CAN_FD 0`) next to its documentation,
  matching the existing default in `transport/isotp.h`; any build already
  passing `-DISOTP_ENABLE_CAN_FD=...` is unaffected. Also fixed a nested
  `/*` inside a banner comment in `platform/freertos/freertos_rng_example.c`
  (an `examples/*_freertos/...` glob whose `/*` read as a comment-start to
  the compiler).

- **`codegen.py` now escapes config-supplied names and descriptions before
  embedding them in generated source.** Both were emitted raw, so valid input
  could produce C that does not compile while codegen exited 0 and printed
  "Generation complete.":
  - `*/` inside a name terminated the generated block comment early
    (`error: unknown type name 'Comment'`)
  - `"` inside a name closed the generated string literal early
    (`error: expected '}' before 'Hello'`)

  Both are reachable from a valid AUTOSAR import: `arxml_parser.py` escapes
  correctly for YAML (EDS-toolchain#34), so uncontrolled SHORT-NAME/LONG-NAME
  text round-trips cleanly into codegen and breaks at the C layer instead.

  Escaping is applied centrally in the template context (`_c_safe_text()`)
  rather than per template site, and is safe in comment and string-literal
  contexts simultaneously. It is the **identity function** for every name a
  real config carries — umlauts, hyphens, leading digits, `#` and spaces are
  all passed through unchanged — so shipped example output is byte-identical
  (verified across 8 examples, 293 generated files, 0 substantive diffs).

## [1.14.0] — 2026-09-07

### A note on the numbers in this release

Starting with this release, test counts mean **executed** cases — a test
that actually ran and either passed or failed. Earlier releases' figures
could include cases that were skipped, never collected, or blocked by a
missing dependency, and still counted toward the published total.

As a result, some numbers below are **lower than v1.13.4's** for the same
suite. That is a measurement correction, not a regression: nothing was
removed, no coverage was dropped, and no test was deleted — we simply
stopped counting cases that never ran.

Going forward, expect counts to be stated together with the tier they
apply to. The same Python test suite honestly executes **1,958 of 2,981**
cases on a Developer-tier checkout and **2,782 of 2,981** with the
Professional harness present — which figure you see depends on what's
installed, not on how many tests exist. The full machine-readable
breakdown for any run is written to `test-outcomes.json` at the repo root.

### Added

- **`examples/*/generated/dtc_config.h` is now committed for all 12
  examples** (#249). `codegen.py` has rendered this file since #176, but no
  example committed it, so the repo's committed `generated/` did not match
  what the generator produces. The Professional harness consumes it via
  `#if __has_include("dtc_config.h")` and falls back to registering
  `basic_ecu`'s two DTCs when absent — correct for the basic_ecu family,
  silently wrong for any other example (`bms_ecu` declares 10, `ardep_ecu`
  19). Delivery ZIPs were never affected: `build_release.sh` regenerates
  `generated/` at staging, verified against the shipped v1.13.4 artifacts.
  Committing the file makes a repo checkout behave like the ZIP.
- `build_harness.sh` now **fails** if the selected example has no
  `generated/dtc_config.h`, instead of building something quietly
  incorrect. Since codegen emits the file unconditionally — including for a
  config with an empty `dtcs:` list, verified — its absence always means
  `generated/` predates #176 rather than "this ECU has no DTCs".

  Scope note: this is correctness hygiene, not a fix for a failing test.
  The 68 harness assertions are hardcoded to `basic_ecu`'s DID/routine
  fixture, so no DTC assertion existed that the missing file could have
  broken — see #252.

### Changed

- **CI can no longer report a passing job that executed zero tests**
  (#234, #230 — Phases 1–2 of a 4-phase execution-truth fix; #234 stays
  open for the Python-runner and claim/floor-rederivation phases still to
  come). Two CI jobs reported green while proving nothing, both now fixed
  at the CI layer only — neither `build_harness.sh` nor the test suites
  themselves changed:
  - **Harness Integration Tests.** `harness/` is a Professional-tier
    deliverable (#68) and is absent from every public checkout by design,
    so the CI wrapper around `build_harness.sh` printed "skipped" and
    exited 0 — indistinguishable from 68/68 passing. It now prints
    **BLOCKED** explicitly, states the declared floor (68 executed
    cases), and still exits 0 in normal/public CI (BLOCKED is permitted
    there and is never counted toward a claim) — but exits non-zero when
    `EDS_QUALIFICATION_RUN=1` is set, so a release-qualification run can
    no longer pass without actually executing the harness. The floor is
    load-bearing, not decorative: the pass assertion's `grep` pattern is
    now built from the same `HARNESS_FLOOR` variable it is declared with
    (`ALL ${HARNESS_FLOOR} HARNESS TESTS PASSED`), so raising the floor
    without a matching increase in what actually ran fails the job
    instead of silently printing a stale "PASS" claim. Renamed
    `Harness Integration Tests (68 C tests, MISRA-clean build)` →
    `Harness Integration Tests (MISRA-clean build)` (job names carry no
    counts, ADR-005 rule 7).
  - **DoIP job.** `doip-integration` swallowed pytest's exit code 5
    ("no tests collected") as "OK" whenever `xaloqi-tester` (TestLab)
    wasn't installed — which is always, in this public repo's CI, since
    TestLab is a private commercial dependency never present at
    `../TestLab` here. The job had never executed a real DoIP connection
    test. The swallow is deleted along with the pytest invocation itself;
    the job is rescoped to what it can actually prove without a secret —
    that `basic_ecu_doip` builds for `native_sim` and its DoIP server
    reaches listen state on boot — and now asserts that positively by
    watching the ECU's own log for the line `transport/doip/zephyr_lwip.c`
    emits right after its `zsock_listen()` call succeeds, rather than by
    opening a live host TCP connection. **Found in the process:**
    `examples/basic_ecu_doip`'s `native_sim_doip.conf` sets
    `CONFIG_NET_LOOPBACK=y`, which silently drops the Ethernet driver
    subtree and binds the DoIP server to Zephyr's internal virtual
    loopback only — never reachable from the host OS by any client,
    which is why the log-based assertion was used instead of a live
    connect. A real host-reachable bridge needs a "zeth" TAP interface;
    that fix already exists as an unmerged, diagnosed branch
    (`fix/eds230-native-sim-doip-realzeth`) and is not part of this
    change. No `GH_PAT` was added here: it would not help
    fork-originated PRs (GitHub withholds secrets from forks) and would
    break the OD-14 reproducible-by-anyone boundary. Real DoIP
    protocol/connection verification is `xaloqi-compatibility-tests`'
    `basic_ecu_doip` leg, which runs the real campaign over real
    DoIP/TCP and passes on `main` — the job now says so explicitly.
    Renamed `DoIP Integration (native_sim + DoipBus)` →
    `DoIP ECU Build + Boot (native_sim)` to match what it verifies.

  Both job renames land with this change; the repository ruleset that
  pins required status checks by exact job name is being updated
  separately by the maintainer.

- **`run_python_tests.sh` (the canonical local Python runner, #234's
  remaining half) can no longer exit 0 having executed almost nothing.**
  Phase 3 of the execution-truth fix; #234 stays open for Phase 4
  (re-deriving every published count at full commercial-campaign scope).
  The real baseline this script has been hiding: a full run collects
  **2,981 cases and executes 1,958 of them (1,023 never run)** — every one
  of the 1,023 is a legitimate skip (a template-dependent codegen case, a
  firmware/harness-backed test, or a commercial dependency this checkout
  doesn't have), not a bug, but the script printed a bare `PASS` for every
  one of those 12 suites regardless. Four gaps fixed, all in this one
  script:
  - **Case-level accounting.** The script already parsed `N passed`/`N
    failed` from pytest's tail line; it now also parses `skipped` and
    `deselected` and reports `executed`/`not_executed` per suite and as a
    total, so "1,958 of 2,981 executed" is printed explicitly instead of
    implied by a suite count.
  - **`[ENV]` renamed to `BLOCKED`**, the one spelling ADR-005 settles on
    repo-wide (also `tests/test_doip_integration.py`,
    `tests/test_license_expiry.py`) — chosen over keeping `[ENV]` because
    BLOCKED also covers tier-gated artifacts and absent credentials, not
    only environment gaps, and reads clearly to an external evaluator.
    `CHANGELOG.md`'s existing `[ENV]` mentions are historical records and
    are untouched.
  - **Every suite now declares a floor** — the minimum executed count it
    must reach to be entitled to `PASS` (ADR-005 rule 3); a suite with no
    declared floor reports `BLOCKED` no matter how many cases happen to
    run. All 12 suites in this checkout (`tests/` and each
    `examples/*/generated/tests`) declare their floor **`unknown`**: each
    depends on a commercial or build prerequisite this checkout cannot
    verify is complete — `tests/` needs `xaloqi-tester`'s built ECU
    binary (DoIP integration) and `tools/_license.py`; every
    `examples/*` suite needs the commercial `harness/` build for its
    firmware-backed cases, and some additionally need `tools/templates`
    for codegen-variant cases. Setting a floor to whatever happened to
    execute here would rebuild the exact false-pass defect this phase
    removes, so none of the 12 currently reports `PASS` — every suite
    reports `BLOCKED` with its real executed/not-executed counts printed
    alongside. Re-deriving real numeric floors at full commercial-campaign
    scope is Phase 4, not this script.
  - **`BLOCKED` now reaches the exit status**, mirroring the harness job's
    contract exactly: permitted, printed explicitly, and exits 0 in a
    normal/local run (never counted toward a claim); a hard failure
    (non-zero exit) when `EDS_QUALIFICATION_RUN=1` is set. `FAIL` always
    exits non-zero either way; precedence is `FAIL` > `BLOCKED` > `PASS`.
  - **`test-outcomes.json`** (ADR-005 rule 6) is now written on every run
    at the repo root — gitignored, a regenerated build artifact, never
    committed — with each suite's
    `{outcome, executed, passed, failed, not_executed, floor}` plus a
    top-level aggregate, for the release gate and
    `scripts/check_release_docs.py` to consume directly in a later phase
    instead of re-parsing this script's prose.

  **Found and fixed in the process:** a real test failure in any suite
  aborted the whole script immediately, before the FAIL banner, the
  summary, or `test-outcomes.json` were ever written, whenever `-e`
  (errexit) was active in the invoking shell — GitHub Actions' default for
  `run:` steps. A plain `out="$(cmd)"` assignment (not `local out=$(cmd)`)
  propagates the substituted command's exit status to the assignment
  itself, and this script's own `set -uo pipefail` deliberately omits `-e`
  but does not un-inherit it from a caller that already had it on. Fixed
  by disabling errexit only around that one substitution and restoring
  the caller's exact original setting afterward. This script is not
  currently invoked from `ci.yml`, so the bug was latent rather than live,
  but it directly threatened the new `BLOCKED`/`FAIL` exit-status and
  `test-outcomes.json` guarantees this phase adds, so it is fixed here
  rather than filed separately.

- **Every suite in `run_python_tests.sh` now declares a real, profile-aware
  floor** (Phase 4a of the execution-truth fix, completing #234). Phase 3
  shipped the floor mechanism with every suite set to `unknown` —
  permanently `BLOCKED` by design, pending real numbers. ADR-005 rule 3
  defines a floor as what a suite executes *when its prerequisites are
  present*, and prerequisites differ by tier, so the script now selects one
  of two named profiles automatically, by whether `harness/harness_main.c`
  exists (the same test `ci.yml`'s `harness-tests` job uses):
  - **`developer`** — `harness/` absent. What CI and a community clone see.
  - **`professional`** — `harness/` present.

  Both floor tables were derived by running this exact script,
  `XALOQI_LICENSE_SKIP=1`, under `bash --noprofile --norc -eo pipefail`,
  once per profile, and reading off the real executed counts — declared
  constants, not re-derived from whatever happens to execute locally (that
  would rebuild the exact false-pass defect this phase removes). Of 2,981
  total collected cases: **developer executes 1,958** (all 11
  `examples/*` suites reach `PASS` at their declared floor) and
  **professional executes 2,782**. The active profile and the reason it was
  selected are now printed in the human summary and written to
  `test-outcomes.json`.

  `tests/` keeps **no floor in either profile** and stays permanently
  `BLOCKED`: it executes 0 cases in both (needs `xaloqi-tester`'s built ECU
  binary for the DoIP integration tests and `tools/_license.py` for the
  license tests, neither present in this checkout in either profile), and
  it additionally has a real bug tracked at #260 (not fixed here). A floor
  of 0 would let it report `PASS` having executed nothing — exactly what
  ADR-005 rule 1 forbids.

  Verified each floor can actually fail (per lessons/run-014, a floor that
  cannot fail is not a floor): temporarily raised `examples/safeboot_ecu`'s
  developer floor from 80 to 81 (one above its real executed count) and
  confirmed it reported `BLOCKED` — `"executed 80 of its declared floor of
  81"` — rather than `PASS`, before restoring the real number.

### Fixed

- **A free-tier install no longer turns the documented test command into a
  collection error** (#260). `tests/test_doip_integration.py` guarded on
  `pytest.importorskip("xaloqi")` and then imported `DoipBus` — a **Pro-only**
  symbol under the OD-15 open-core split. With only the free, Apache-2.0
  `xaloqi-tester` wheel installed (exactly what the free tier instructs), the
  guard passed, the Pro import raised at module scope, and pytest reported a
  *collection error* that aborted the entire `tests/` suite rather than
  skipping one module. The two prerequisites are now checked separately and
  both report **BLOCKED** (ADR-005), never FAIL — they are tier-gated
  artifacts that are legitimately absent. Verified against the real published
  wheel (`xaloqi-tester` 1.5.2 from PyPI, import path confirmed per
  lessons/run-008): before, `1 skipped, 1 error` + `Interrupted: 1 error
  during collection`; after, `2 skipped`. CI never caught this because CI
  never installs the package at all — the bug was only reachable in the
  free-tier user's environment, the one configuration nothing tested.

- **`native_sim_doip.conf` no longer claims an Ethernet driver it does not
  have** (#257). The file set `CONFIG_ETH_NATIVE_POSIX=y` under a comment
  reading *"Networking: enable native posix Ethernet"*. That symbol is a
  **no-op** here: `CONFIG_NET_LOOPBACK=y` blocks `NET_L2_ETHERNET`'s default
  (`y if !NET_LOOPBACK && !NET_TEST`), leaving `ETH_DRIVER` and its whole
  subtree invisible, silently dropped with no build error. A reader
  reasonably concluded the DoIP example was host-reachable; it never has
  been, from any client, by any method. The comment now states this plainly.
  **No functional change** — the line is documented rather than deleted,
  since removing an assumed-inert Kconfig symbol carries build risk that
  cannot be verified without a full Zephyr toolchain, and keeping it makes
  the eventual fix a one-place change. Real host-reachable DoIP remains
  tracked by #257.

- **The two published execution figures are now derived and guarded, not
  hand-written prose** (#262). v1.14.0 states *1,958 of 2,981* (developer)
  and *2,782 of 2,981* (professional) across `README.md`,
  `docs/TESTING_STRATEGY.md` and this changelog, and nothing verified them —
  they could drift the moment a suite changed, which is this release's own
  failure mode reintroduced one layer up (the shape of lessons/run-010 and
  run-020). `scripts/verify_doc_counts.py` now derives each executed figure
  by summing `run_python_tests.sh`'s declared floor tables and fails when a
  document disagrees, and separately fails when documents disagree with each
  other on the collected total (which is a measured constant and cannot be
  derived cheaply). It needs no test run, so it stays in the existing
  per-PR `Unit Tests` job. Verified per lessons/run-014 that the guard can
  actually fail: a drifted doc figure, a changed floor constant, and two
  documents disagreeing on the total each produce exit 1; the clean tree
  produces exit 0.

### Documentation

- **Phase B of the robustness suite covers 10 of the 19 UDS services, not
  all of them.** The phase table read "All 14 UDS services"; correcting it
  to 19 on the assumption it was a stale total turned an understatement
  into an **overclaim** in a customer-facing guide. Resolved by parsing the
  generated `test_robustness_B_protocol.py`: it sends `0x10 0x11 0x14 0x19
  0x22 0x28 0x2E 0x31 0x3E 0x85`. SecurityAccess, firmware download and
  memory access are covered in other phases by design. `INTEGRATION_GUIDE.md`
  and `AI_CONTEXT.md` now state the real coverage, `TESTING_STRATEGY.md`
  explains where the other nine live, and the docs sweep now derives the
  number from the test itself so it cannot drift again.
- Corrected stale counts across `docs/`, all found by extending
  `check_release_docs.py` rather than by hand: three claims of **14 UDS
  services** (`INTEGRATION_GUIDE.md` ×2, `CODEGEN_ARCHITECTURE.md`) against a
  real **19**, and four of **11 ECU examples** (`INTEGRATION_GUIDE.md`,
  `AI_CONTEXT.md`) against a real **12**. The service claims are totality
  statements — *"a static list of all 14 UDS services EDS implements"*, *"the
  same 14 UDS services work identically"* — so they were stale totals, not
  deliberate subsets.


- `docs/TESTING_STRATEGY.md`'s status line claimed **21/21 CI jobs**; `ci.yml`
  has **23**. Stale since two jobs were added. `check_release_docs.py` did not
  catch it — its count patterns do not cover this phrasing, so the drift was
  invisible to the release sweep (the `docs/`-goes-unswept shape of
  lessons/run-010, one layer down).
- `docs/ARCHITECTURE.md:182` described the generator as having **8
  templates**; it has **18**. Found by widening the release sweep's count
  patterns after the CI-job miss below, then re-running it across both
  repos rather than only re-checking the one case that prompted it
  (lessons/run-020).
- Documented that the 68 harness assertions target `basic_ecu`'s DID/routine
  fixture, so `build_harness.sh --example <specialist>` builds and runs but
  does **not** go green — it reports fixture mismatches, not defects (#252).
  Added to `TESTING_STRATEGY.md` and to `build_harness.sh`'s own help text,
  which advertised the flag with no such caveat. Figures verified by running
  it: `bms_ecu` 58 pass / 10 fail, `basic_ecu` 68/68.


- **Corrected every unconditional "68/68 harness tests passing" claim**
  (Phase 4a of the execution-truth fix, completing #234):
  `docs/TESTING_STRATEGY.md:4`, `README.md:277`, `CONTRIBUTING.md:132,178`,
  `docs/Safety_Model.md:370`, `docs/AI_CONTEXT.md:75,652`. 68/68 only holds
  on the **Professional** tier, where `harness/` is present; a
  **Developer**-tier checkout — every public clone and every CI run —
  reports the harness suite `BLOCKED`, not a pass, per ADR-005.
  `docs/ARCHITECTURE.md:229` and `README.md:277` were already correctly
  tier-qualified and needed no change. `docs/TESTING_STRATEGY.md`'s status
  line and its "Current test counts" table both carried the unconditional
  version and are now both qualified, so the two no longer contradict each
  other four lines apart. Re-verified the other three numbers in the same
  status line rather than carrying them forward unchecked: **45/45** unit
  test modules (`bash build_tests.sh`) and **23/23** CI jobs
  (`.github/workflows/ci.yml`'s `jobs:` block) are both still accurate as
  unconditional claims and needed no correction.
- **Stated the new Python execution figures honestly, in both directions.**
  `docs/TESTING_STRATEGY.md` gained a "Canonical whole-suite floors"
  section (also summarized in `README.md`) giving the full per-suite
  developer/professional breakdown behind the headline numbers: the
  canonical Python suite (`run_python_tests.sh`) executes **1,958 of
  2,981** collected cases in a Developer-tier checkout and **2,782 of
  2,981** with the Professional harness present. Neither is presented as
  "all tests passing" — the gap in both profiles is disclosed as
  commercial-prerequisite-gated cases (TestLab, the firmware harness,
  `tools/templates`), not failures, and `tests/`'s permanent `BLOCKED`
  status (see Changed, above) is called out by name rather than folded
  into the total.

## [1.13.4] — 2026-09-04

### Security

- **`core/uds_services/service_0x23.c`, `service_0x34.c`, `service_0x35.c`,
  `service_0x3D.c` accepted overlong requests instead of rejecting them**
  (#233). Each used `if (req->length < expected)` for its length check —
  correct for rejecting *short* requests, but silently accepting extra
  trailing bytes as valid rather than returning NRC 0x13 (incorrect
  message length). Fixed to exact-length `!=` checks across all four
  services; added a `test_trailing_byte_rejected` ZTEST case per service
  (919 → 923 unit cases). Found in an external Tier-1 PoC technical
  review, independently re-verified against `main` before fixing.

### Added

- `boards/native_sim/native_sim_realcan.conf` +
  `native_sim_realcan.overlay` — redirects native_sim's `can0` alias from
  Zephyr's in-process `can_loopback0` device to the real
  `zephyr,native-linux-can` node, so `basic_ecu` can be built and tested
  against a real host `vcan0` bridge instead of only ever talking to
  itself (#231). Verified end-to-end against real CI before merge: real
  device (`can`, not `can_loopback0`), 8/8 UDS ops, real 2–44ms timing.
- `examples/basic_ecu_doip/boards/native_sim/native_sim_doip_realzeth.conf`
  — same idea for DoIP: makes `basic_ecu_doip` reachable over a real host
  `zeth` TAP bridge instead of `native_sim_doip.conf`'s Zephyr-internal
  loopback. Root cause of why the existing conf never worked for this:
  its `CONFIG_NET_LOOPBACK=y` both silently drops the entire Ethernet
  driver Kconfig subtree (a chained `default` condition) and creates a
  competing net interface that steals the static-IP assignment — see the
  new file's own header comment for the full trace (#230). Verified via
  9 throwaway-branch CI iterations before merge: real ARP resolution,
  8/8 UDS ops over real DoIP/TCP, real 102–204ms timing.

### Changed

- **ASIL builds now *fail* rather than warn when CAN diagnostic addressing
  is not declared explicitly** (#226). `validate_safety_config()`'s check 5
  was the only one of its five ASIL checks that merely warned — checks 3
  (write-security) and 4 (P2 timing) were already fatal. Silently falling
  back to `rx=0x7DF` / `tx=0x7E8` is not a benign default: `0x7DF` is the
  ISO 15765-4 *functional* (broadcast) request ID, so a defaulted ECU
  services requests addressed to every ECU on the bus, and any second
  defaulted ECU answers on the same `0x7E8`. Neither is visible in the
  generated code — it surfaces as bus misbehaviour during integration.
  Gated on the new `ASIL_B_REQUIRE_EXPLICIT_CAN_IDS` constant, mirroring
  `ASIL_B_REQUIRE_WRITE_SECURITY`'s documented ISO 26262-8 §7 deviation
  override. The check also now catches a `can:` section that declares only
  one of the two IDs, which previously passed while still inheriting the
  other default. **Only affects ASIL builds** — `validate_safety_config()`
  runs solely under `--safety-wrappers`; non-safety generation is
  unchanged.
- The 10 example configs that relied on the implicit defaults now declare
  `can.rx_can_id` / `can.tx_can_id` explicitly, matching the block already
  present in `robot_joint_controller_ecu` and `sensor_ecu_freertos`. The
  declared values are the previous effective defaults, so **generated
  output is byte-identical** — verified by regenerating against
  `origin/main`'s `codegen.py` and diffing (timestamps excluded).

### Fixed

- `build_tests.sh`'s ZTEST wiring gate used `<(...)` process substitution
  with a blanket `|| true`, masking real `/dev/fd` I/O errors identically
  to the legitimate "no match" case — a genuinely un-wired test could
  silently pass the gate (#235). Rewritten with real `mktemp -d` temp
  files and `PIPESTATUS`-based error discrimination; verified both
  directions (normal PASS; a deliberately un-wired test now fails with a
  real exit code).
- `misra_analysis.py`'s final `RESULT:` line read as an unconditional
  MISRA-compliance claim ("PASS — zero open MISRA violations") even when
  running in the GCC-only fallback mode (no cppcheck `--addon=misra`
  available) — now conditional on `report["checker_available"]`,
  producing "PASS (GCC-only subset — NOT full MISRA compliance evidence)"
  in fallback mode (#236).
- `platform/freertos/lwip_stub`'s `sockets.h` shim had a struct/typedef
  tag mismatch that broke the DoIP FreeRTOS compile-only CI build (#229).
- `tools/codegen.py`'s `_now_utc()` (the single choke point for every
  "Generated :"/`generated`/`generatedAt` timestamp written into `.c`,
  `.h`, generated pytest files, `sovd_cda.json`, and the manifest) always
  used wall-clock time — generating the same config twice, a second
  apart, produced byte-different output even though the only real
  difference was the timestamp. Now honours `SOURCE_DATE_EPOCH`
  ([reproducible-builds.org convention](https://reproducible-builds.org/specs/source-date-epoch/))
  when set, falling back to wall-clock time with a warning on an invalid
  value (#224). Verified locally: same epoch → byte-identical timestamp
  across repeated calls; invalid epoch → warns and falls back correctly.
- `tests/test_license_expiry.py` was a standalone `unittest`-style
  script (`if __name__ == "__main__":` runner block only, no
  pytest-discoverable `test_*` functions or `TestCase`) — `pytest
  tests/test_license_expiry.py` silently collected zero tests whenever
  `tools/_license.py` was actually importable (a real commercial
  checkout), giving silent zero-coverage on license-expiry regression
  via the canonical `pytest tests/` sweep. Converted to real
  `test_*` functions with real assertions; direct invocation
  (`python3 tests/test_license_expiry.py`) still works. Verified with a
  temporary mock `_license` module (this public checkout has no real
  one to test against): pytest now collects and passes all 3 scenarios,
  and a deliberately broken grace-period case correctly fails with a
  clear assertion message before being reverted (#227).
- **`tools/activate.py` had diverged into two incompatible
  implementations, and every paying customer ran the one the docs were
  not written against** (EDS-toolchain#99). EDS-toolchain kept a
  separately-written `tools/activate.py` (`--key`/`--status`/`--quiet`)
  that `build_release.sh` staged into the license ZIPs; INSTALL.md Step 2
  tells customers to `unzip -o` the ZIP over their clone of this repo, so
  that copy silently overwrote this repo's (`--key`/`--check`/
  `--deactivate`) for every real Developer/Professional install. INSTALL.md
  then documented `python3 tools/activate.py --check`, which the
  overwritten file rejected — a customer following the documented step
  order hit `error: unrecognized arguments: --check` on their first
  activation command. This file is now the single canonical
  implementation (EDS-toolchain stages it straight from here and no
  longer keeps its own), with the ZIP-only features folded in so nothing
  regresses: `--status` is accepted as an alias for `--check`, and
  `--quiet` suppresses output on successful activation for CI/automation.
  Also dropped a dead `_license.check.__wrapped__` probe whose result was
  assigned and never read. Reported by an external evaluator mid-review
  of v1.13.3.
- `INSTALL.md`'s "Expected output" block for activation showed the
  *other* implementation's format (`License: ACTIVE` / `Product:`), so it
  was wrong for both files even before the flag mismatch. Replaced with
  the real output, captured from a run against the shipped `_license.py`.

### Documentation

- `INSTALL.md` Step 6 told every customer "All tests should pass"
  running the generated suite with no tier caveat — a Developer-only
  install (no `xaloqi-tester`/TestLab) correctly generates the tests but
  has nothing installed to execute them against a CAN interface, so
  pytest collects and skips rather than fails. Added an explicit note:
  what Step 6 verifies standalone at the Developer tier (codegen
  succeeded, generated C compiles, suite is collectible) vs. what needs
  TestLab installed (#225).
- `docs/CODEGEN_ARCHITECTURE.md` claimed generated output is "fully
  deterministic... byte-identical" unconditionally — true for content,
  false for bytes by default (the embedded wall-clock timestamp, #224).
  Corrected to describe the real, `SOURCE_DATE_EPOCH`-gated behavior
  instead of the blanket claim.
- `docs/TESTING_STRATEGY.md`'s DoIP unit-test coverage table (§5)
  described what looked like a substantially earlier version of
  `test_doip_server.c`: only 6 of its 24 documented test names matched a
  real `ZTEST`, the other 18 didn't exist, and 24 of the real 30 tests
  had no row at all (missing the #105 short-write retry tests and the
  #108 oversized-response NRC 0x14 boundary tests entirely). Rewritten
  from the real `ZTEST(...)` names and assertions — all 30 rows
  verified to correspond exactly, mechanically diffed against the
  source file (#239).

- `docs/TESTING_STRATEGY.md`: unit module count corrected 42/44 → 45 (3
  places), DoIP ZTEST case count corrected 24 → 30 (7 places, uniformly
  stale, not "alternating" as reported). `docs/INTEGRATION_GUIDE.md`'s
  SID scope table: added the missing 0x23 and 0x37 rows, fixed 0x3D from
  an explicit wrong "Out of scope" to "Implemented", removed a duplicate
  0x36 row (#237).
- `README.md`: added `-DIAG_SKIP_CODEGEN=ON` to every no-license `west
  build` command (confirmed via real CI that mtime-staleness codegen-skip
  doesn't hold, #198); corrected a false claim that TestLab Core's
  DoipBus runs against EDS's C DoIP server in CI on every push (it
  doesn't — EDS's own DoIP Integration job silently skips that test when
  TestLab isn't installed, #230); added a cross-link to
  `xaloqi-compatibility-tests`; GTM repo-packaging pass (hero copy,
  "See it run" section, examples quick-nav, cross-repo "Build → Test"
  section); pointed Developer/Professional customers to `INSTALL.md`
  from `GETTING_STARTED.md` (#223).

## [1.13.3] — 2026-09-02

### Security

- **SecurityAccess lockout NVM persistence was two independent,
  non-atomic writes — a power loss between them could drop an engaged
  lockout on reboot** (#211). `core/uds_security_nvm.c` wrote the
  failed-attempt counter and lockout timer residual as two separate
  `nvm_store_write()` calls; a power loss after the first (attempts=0,
  just-written) and before the second (the lockout duration) left an
  internally inconsistent state that `uds_security_init()` read back as
  "not locked out." Fixed by collapsing both fields into one versioned,
  CRC-32-checked record (`NVM_KEY_SEC_STATE`) written with a single
  `nvm_store_write()` call, following `config/dtc_mirror.c`'s existing
  single-atomic-record pattern. A record that fails integrity validation
  now reports `UDS_STATUS_ERR_NVM_DATA_CORRUPT`, handled by the existing
  `nvm_load_fail_closed` posture (#196). `NVM_SCHEMA_VERSION_CURRENT`
  bumped 0x0003 → 0x0004 so upgrading devices go through the existing
  erase-all schema migration rather than needing new per-field migration
  logic.

- **DoIP transport had no connection-lifetime cap or request/connection
  rate limiting** (#218). A slow-but-valid client staying under
  `DOIP_TCP_RECV_TIMEOUT_MS` on every read (so it never tripped the
  existing #193 read-attempt bound) could hold the server's single serial
  connection slot indefinitely, starving every other tester on the bus.
  `transport/doip/doip_server.c` cannot call an RTOS clock directly (all
  platform interaction is ops-only), so the fix reuses #193's
  bounded-count-as-clock-proxy approach rather than a wall-clock deadline:
  `DOIP_MAX_CONNECTION_FRAMES` forces a disconnect after that many frames
  on one connection, and `DOIP_RAPID_RECONNECT_THRESHOLD` /
  `DOIP_RECONNECT_BACKOFF_REJECTS` reject new connections outright after a
  run of connections that never dispatched a single frame (connect/
  disconnect cycling). New `connections_lifetime_capped` /
  `connections_rate_rejected` counters on `doip_server_state_t` for
  resource-accounting telemetry.

- **No compile-time production guard for the FreeRTOS RAM flash/NVM
  stubs** (#215). `platform/freertos/freertos_flash_ops.c`'s RAM-backed
  stub flash backend (used whenever `STM32H7xx`/`STM32H743xx` is not
  defined) and `freertos_platform_api.c`'s RAM NVM stub (used whenever the
  customer doesn't supply real NVM ops) could both be silently linked into
  a production build with no compile or link error — a flash/NVM driver
  that discards every write on reset. Both now fail closed under
  `EDS_BUILD_IS_PRODUCTION` (`core/uds_security_algo.h`,
  `SEC-BUILD-MODE-01`): the flash stub is a hard `#error` (mirrors the
  existing `SEC-KEY-GATE-01` pattern), and `eds_platform_init()` returns
  `UDS_STATUS_ERR_INVALID_PARAM` instead of silently activating the NVM
  stub. New negative-compile test in `build_tests.sh` proves the flash
  gate is reachable and doesn't false-positive on the real STM32H7xx HAL
  backend.

### Documentation

- New §14.5 FreeRTOS vs Zephyr platform support matrix in
  `docs/ARCHITECTURE.md` — transport/flash/NVM/security backend and CI
  validation depth side by side (#215).
- Documented the single-security-context-per-process constraint of
  `core/uds_security_algo.c` (module-static key/derivation state, not
  re-entrant or instantiable) in the file's header comment and
  `docs/ARCHITECTURE.md`'s Security Manager section (#214).
- Documented the `TODO [APPLICATION]` example-stub convention in
  `README.md`'s ECU examples section (#216).
- Fixed stale v1.12.0 current-version claims in `docs/INTEGRATION_GUIDE.md`
  (#212).

### Fixed

- `run_python_tests.sh`'s `run_suite()` now treats pytest exit code 5 ("no
  tests collected") as `[ENV]` rather than `FAIL`. A module-level
  `pytest.importorskip()` for an absent optional dependency (e.g.
  `xaloqi-tester`) makes pytest exit 5 even though every test validly
  skipped (#213).
- `build_harness.sh`, `build_tests.sh`, and `docs/setup_zephyr_env.sh` were
  tracked in git without the executable bit, so a source ZIP/git-archive
  download failed with `Permission denied` on first use (#217).

## [1.13.2] — 2026-09-02

### Fixed

- **`ardep_ecu`'s committed CANoe/CAPL test suite tested two
  `ReadDTCInformation` (0x19) sub-functions the real server no longer
  implements** (EDS-toolchain#60). `TC_DTC_RDTCI_FaultDetectionCounter`
  and `TC_DTC_RDTCI_PermanentStatus` in `tests/capl/test_dtcs.can`
  requested sub-functions `0x0B`/`0x19` — the pre-O-59/EDS#148 values.
  That fix corrected the server (`core/uds_services/service_0x19.c`) and
  the pytest-generating template to `0x14`/`0x15`, but missed the CAPL
  template in EDS-toolchain, so this suite kept asserting a positive
  response for sub-functions that now fall through to
  `UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP` (NRC 0x12) — a CANoe run against
  real firmware would have failed both test cases. Regenerated from the
  corrected EDS-toolchain template; only `tests/capl/test_dtcs.can`
  differs (the other 37 committed CAPL files are unaffected).

- **"Static Analysis + MISRA C:2012" CI job failing: a `-Wcomment` GCC
  warning inside `platform/nvm_store.h`, misattributed to whichever `.c`
  file happened to `#include` it** (#206). Root cause was two separate
  things, both fixed:
  1. `sector_size`'s doc comment (added for #200) referenced
     `boards/nucleo_h743zi/*.overlay` and `boards/frdm_mcxn947/*.overlay`
     — the `/*` immediately after each path's `/` reads to GCC as a
     nested-comment start inside the enclosing `/** ... */` doc comment.
     Reworded to avoid the glob syntax.
  2. `misra_analysis.py`'s GCC-based pass hardcoded every finding's
     reported file to the top-level `.c` file being compiled
     (`rel_file = str(src)`), discarding GCC's own correctly-reported
     `file:line` when a warning actually originates inside an
     `#include`d header. This made the one real, fully deterministic
     header issue above look like 6 separate findings scattered across
     3 unrelated `.c` files that merely happen to include
     `nvm_store.h` (`config/dtc_mirror.c`, `core/uds_security_nvm.c`,
     `core/uds_session_stats.c`) — misdiagnosed in #206's original
     filing as cppcheck non-determinism. Fixed to use GCC's own
     reported file; the existing `(file, line, rule)` dedup key now also
     correctly collapses a shared header finding into one entry instead
     of one per including translation unit, rather than inflating the
     open-violation count.

  Verified locally via `python3 misra_analysis.py --gcc-only`
  (cppcheck unavailable in this environment): 0 open violations, down
  from 7 GCC findings (6 open) before the fix; `bash build_tests.sh`
  unaffected (comment-only + tooling change, 45 passed, 915 cases).

- **`nvm_store_init()` never called anywhere in the real Zephyr platform
  init — NVM persistence (DTC mirror, and security counter/lockout
  persistence once wired) silently non-functional** (#200; found while
  implementing #190). `nvm_store_is_ready()` returned `false` forever on
  every Zephyr build, degrading gracefully rather than crashing (which is
  exactly why this went unnoticed) but never actually activating.
  FreeRTOS was unaffected — `eds_platform_init()` already called
  `nvm_store_init()`.

  Wired the missing call into `main()` for every Zephyr example, before
  `uds_generated_init()` (which calls `dtc_mirror_init()` at Step 3.5):
  - `basic_ecu` — cross-compiled by CI against 4 different board targets
    (native_sim + 3 real boards, each with its own `diag_nvs` DTS
    partition and physical erase-page size). Resolves
    `FIXED_PARTITION_DEVICE`/`OFFSET`/`SIZE(eds_nvs_slot)` — the DTS
    *node label*, not the partition's string `"diag_nvs"` `label`
    property; the string form compiles but fails to link — and queries
    the real page size at runtime via `flash_get_page_info_by_offs()`
    rather than hardcoding a sector size — one hardcoded value cannot be
    correct across boards with 128 KB and 8 KB physical sectors.
    Uncovered a real latent bug in the process: `nvm_store_cfg_t.sector_size`
    was `uint16_t`, silently truncating 128 KB (`0x20000`) to 0 on two of
    the three real boards — widened to `uint32_t` (`platform/nvm_store.h`).
  - `safeboot_ecu` — its board's `diag_nvs` partition and sector geometry
    are already fully documented in
    `boards/nucleo_h743zi/nucleo_h743zi.overlay`; wired directly from
    that.
  - `basic_ecu_doip`, `bms_ecu`, `motor_controller_ecu`,
    `robot_joint_controller_ecu`, `sensor_ecu` — native_sim-only targets,
    where `platform/zephyr/nvm_store_mock.c` (RAM-backed) is always
    linked regardless; `nvm_store_init(NULL)` is correct there (mock
    ignores `cfg` — see `nvm_store.h`: "may be NULL on host").

  Two real boards are deliberate, documented exceptions, left unfixed
  rather than guessed at:
  - `ardep_ecu` — its board overlay enables `CONFIG_NVS=y` but defines no
    `diag_nvs` partition at all, and the ARDEP board DTS itself lives in
    an external, non-vendored module — guessing at a flash layout for
    hardware this repo has no visibility into is exactly the risk this
    issue originally flagged. Not compiled by CI either way
    (`example-ardep` only validates generated files, no `west build`).
  - `mr_canhubk3` (NXP S32K344, one of `basic_ecu`'s 4 CI board targets)
    — its `diag_nvs` partition resolves correctly with the node-label fix
    above, but the build still fails to *link*:
    `'__device_dts_ord_199' undeclared` inside `FIXED_PARTITION_DEVICE`'s
    expansion, meaning `&flash0` has a devicetree node on this SoC but no
    instantiated Zephyr `struct device` behind it in Zephyr v3.7.0 —
    unlike the other two real boards, where the identical pattern links
    cleanly. `nvm_store_init(NULL)` on this board only (compiles, and
    correctly, honestly reports `UDS_STATUS_ERR_NULL_PTR` every boot
    rather than silently succeeding) until someone with real S32K3
    hardware or HAL knowledge can root-cause the flash driver gap.

- **Periodic DID frame silently dropped when ISO-TP transmit is busy**
  (#194; Tier-1 round-3 due diligence). `uds_periodic_pop_due()` cleared
  a subscription's due flag before the caller attempted transmit — a
  `BUSY` return from `isotp_transmit()` (e.g. mid multi-frame send) lost
  that period with no re-queue, no error surfaced, and no signal to the
  application. Added `uds_periodic_requeue_last()`: re-arms the
  most-recently-popped subscription for the next tick. Updated all 9
  example `main.c` drain loops that call `uds_periodic_pop_due()` to
  check `isotp_transmit()`'s return and requeue + stop draining on
  failure, instead of discarding it. 4 new unit tests
  (`test_uds_periodic.c`, TC-PERIODIC-015..018), including a positive
  control: `tc016` genuinely fails if `uds_periodic_requeue_last()`'s
  core re-arm line is disabled, confirmed by temporarily disabling it
  before restoring.

- **NULL-pointer crash in `service_0x2E.c` if a DID has `DID_ACCESS_WRITE`
  set but `write_cb == NULL`** (#202, found while implementing #195).
  `s_did_safe_write()`'s 5-step ASIL-B chain invoked the write callback
  unconditionally — every other DID-callback dispatch in this codebase
  (`service_0x2F.c`'s `io_control_cb`, `uds_periodic_pop_due()`'s
  `read_cb`) checks for NULL first; this one didn't. Unreachable from a
  correctly code-generated product, but a real crash from a malformed or
  hand-edited DID table. Fixed to mirror `service_0x2F.c`'s exact
  precedent: `ERR_REQUEST_OUT_OF_RANGE` (NRC 0x31) instead of a
  dereference.

### Added

- **Opt-in fail-closed posture for SecurityAccess on a genuine NVM read
  fault** (#196; Tier-1 round-3 due diligence). Previously,
  `uds_security_init()` treated *any* non-OK `nvm_load_cb` result the same
  as first-boot: proceed with a zero attempt counter, no lockout — masking
  a real read error (corrupt record, platform fault) behind the same
  behavior as "no data yet". Added `uds_security_cfg_t.nvm_load_fail_closed`
  (default `false`, so every existing generated product is unaffected — a
  zero-initialized struct leaves the new field `false`). When set `true`,
  a genuine fault (anything other than success or the expected
  `UDS_STATUS_ERR_DID_NOT_FOUND`) now locks SecurityAccess out for the
  rest of the power cycle instead of silently resetting the counter. See
  `docs/SECURITY_NOTICE.md`'s "Failed Attempt Lockout Policy" section for
  the trade-off and how to opt in. 3 new unit tests in
  `test_uds_security.c` (default fail-open, opt-in fail-closed, first-boot
  unaffected by the flag either way); the fail-closed test was confirmed
  to genuinely fail when the new branch is disabled, then restored.

- **`tests/unit_runnable/test_service_0x2E.c`** (#195; Tier-1 round-3 due
  diligence). No dedicated C unit test existed for WriteDataByIdentifier
  despite 0x22/0x23/0x27/0x28/0x2A/0x2F all having one — the primary
  write path, and the one `ASIL_B_REQUIRE_WRITE_SECURITY` exists to
  protect, had none. 14 test cases covering the full 5-step chain (NULL,
  DID-not-found, wrong session, wrong security, wrong data length short
  and long, NULL callback, callback failure, valid writes at both
  security levels, a 1-byte boundary case, response format, and
  sequential-write isolation). Writing it immediately found the
  NULL-`write_cb` crash above — added to `build_tests.sh`'s `TESTS`
  array and `tests/CMakeLists.txt`.

### Fixed

- **Security NVM persistence never wired into any generated product**
  (#190; Tier-1 round-3 due diligence). `core/uds_security_nvm.c`
  implements the failed-attempt-counter/lockout persistence
  `uds_security_cfg_t.nvm_load_cb`/`.nvm_save_cb` expect — its own header
  even documents wiring them into `k_sec_cfg` — but no shipped example
  ever did, silently defeating the brute-force protection
  `docs/SECURITY_NOTICE.md` describes. Fixed at the source
  (`tools/templates/uds_init.c.j2`, EDS-toolchain) and regenerated all 12
  committed `examples/*/generated/uds_init.c` copies here for real —
  each diff is exactly the 4 intended lines (the include + 2 struct
  fields), confirmed via `test_example_freshness.py` in EDS-toolchain
  (8/8 passing, comparing a fresh regen against these exact files).

  On FreeRTOS this activates immediately. On Zephyr it currently
  degrades gracefully to the pre-fix behaviour (zero counter every
  boot) — `nvm_store_init()` is never called anywhere in the real
  Zephyr platform init, a separate, deeper, pre-existing gap found
  while implementing this fix and filed as #200 (also affects DTC
  mirror persistence, already documented as surviving power cycles and
  currently doesn't on Zephyr either).

- **DoIP transport hardening — 3 bundled fixes** (#191, #192, #193; Tier-1
  round-3 due diligence). All three live in `transport/doip/` + the two
  DoIP example `main.c` files, bundled into one PR per that campaign's
  CI-cost-consolidation guidance rather than three separate ones.

  - **DoIP-only examples never ticked UDS timers** (#191a): neither
    `examples/basic_ecu_doip/src/main.c` (Zephyr) nor
    `examples/basic_ecu_doip_freertos/src/main.c` (FreeRTOS) called
    `uds_server_tick_1ms()`/`uds_periodic_tick_1ms()` anywhere — with no
    CAN `diag_task` in a DoIP-only build, the S3 session timeout and
    SecurityAccess lockout countdown never progressed at all. Added a
    dedicated 1ms tick task/thread to both examples (not a reuse of
    FreeRTOS's `eds_freertos_start()` poll task, which is CAN/ISO-TP-
    specific and would call `can_transport_receive()`/`isotp_tick_1ms()`
    against the NULL transport a DoIP-only build has no context for).

  - **DoIP disconnect didn't reset UDS session/security state** (#191b):
    `doip_server.c`'s `connection_closed` path only reset DoIP-layer
    `routing_active`/`tester_address`, never the UDS session or security
    context — a new connection inherited whatever session/security state
    the previous one left behind. Same lesson as `[SEC-S3-RESET-01]`
    (`core/uds_server.c`) recurring in a different code path: a forced
    return to a fresh state must reset SecurityAccess too. Added
    `uds_session_transition(..., UDS_SESSION_DEFAULT)` +
    `uds_security_reset(...)` to `connection_closed`, mirroring
    SEC-S3-RESET-01's own pairing exactly. New regression test
    `test_doip_disconnect_resets_security_and_session`
    (`tests/test_doip_integration.py`) — unlocks on connection 1, proves
    it with a write, reconnects without re-unlocking, confirms the same
    write now correctly fails NRC 0x33.

  - **DoIP Zephyr thread startup used a fixed 500ms delay** (#192):
    `K_THREAD_DEFINE(doip_thread, ..., delay_ms = 500)` assumed
    application init always completes within 500ms — a timing budget, not
    a guarantee. Replaced with a semaphore (`s_doip_ready_sem`) that
    `zephyr_doip_platform_init()` gives once `s_uds_ctx` is set and
    platform ops are registered; `doip_thread` blocks on it instead of
    sleeping a fixed duration. (FreeRTOS's analogous
    `vTaskDelay(pdMS_TO_TICKS(500U))` in `freertos_lwip.c` is justified
    differently — network-interface bring-up time, not a `s_uds_ctx` race,
    since FreeRTOS's task is created dynamically *after* `s_uds_ctx` is
    already set — left alone, out of scope here.)

  - **DoIP had no absolute frame-assembly deadline** (#193): each
    `tcp_recv()` call in the header/payload read loops had its own
    150ms-silence timeout, but a client sending 1 byte per window never
    triggered it, holding the single connection slot indefinitely.
    `doip_server.c` cannot call an RTOS clock directly (platform
    interaction is ops-only), so added a read-*attempt* bound instead of
    a true wall-clock deadline — `DOIP_MAX_FRAME_READ_ATTEMPTS` (256,
    tuneable) — generous enough for any legitimate fragmentation pattern
    while still bounding the worst case.

  Verified: `bash build_tests.sh` — 44 passed, 894 cases, 0 failed
  (including `test_doip_server`, 30/30). The new Python integration test
  targets a real compiled `basic_ecu_doip` binary (Zephyr SDK + native_sim
  + `xaloqi-tester`), not available in this environment — logic verified
  by tracing `service_0x10.c`'s security-reset condition (only fires on
  transition *to* `UDS_SESSION_DEFAULT`, confirming the test's premise
  that an Extended-session reconnect without the fix would NOT have reset
  security on its own) rather than a local run; CI's DoIP Integration job
  will execute it for real.

## [1.13.1] — 2026-09-01

### Added

- **`platform/freertos/freertos_rng_example.c`** — a reference implementation
  of the `uds_algo_rng_cb_t` contract (`uds_security_algo_set_rng_cb()`)
  against a real STM32H7 HAL RNG peripheral (#182). `docs/SECURITY_NOTICE.md`
  already documented the entropy requirement clearly, but every shipped
  example — FreeRTOS **and** Zephyr — passes `NULL` for the RNG callback
  ("no TRNG — CI/dev build") with no compilable reference to start from.
  Deliberately not wired into any `CMakeLists.txt` — copy it into your own
  application and adapt the peripheral calls to your MCU. Verified with a
  mocked HAL: correct 2-draw/4-byte-each fill for the 8-byte seed, correct
  `UDS_STATUS_ERR_NULL_PTR` on a NULL buffer.

### Fixed

- **`sbom.json` was hand-maintained and stale since inception — six
  releases behind** (#179): `version`/`bom-ref` said `1.7.4`, `timestamp`
  said 2026-06-21, while the repo has been at v1.13.0 since 2026-09-01. No
  tooling in either repo touched this file. One-time corrective fix here;
  `scripts/bump_release_version.py` (xaloqi-knowledge) is now extended to
  update `metadata.component.version`/`bom-ref`/`timestamp` on every future
  release, so this can't silently drift again. Deliberately does not touch
  `components[]` (zephyr@3.7.0 and dependency entries) — those are real
  third-party versions, not EDS's own, and must not shift with an EDS
  release.

### Documentation

- **Documented the SecurityAccess failed-attempt lockout policy** (#183).
  The mechanism was already implemented in `core/uds_security.c`
  (`max_attempts` default 3, `lockout_ms` default 10s, NVM-persistable
  counter) but `docs/SECURITY_NOTICE.md` never described the semantics
  an integrator needs: the lockout duration is flat, not progressive
  (no built-in exponential backoff); the counter resets only on a
  successful unlock, not on lockout expiry; and NVM persistence across
  power cycles is optional — off by default — not automatic. Docs-only,
  pulled directly from the actual config struct and reset logic, not
  invented defaults.

- **Documented the dual-transport concurrency contract and the DID-callback
  execution context** (#181). `uds_server_ctx_t` is a single shared struct
  and `core/uds_server.c` does not lock around `uds_server_process_request()`
  internally — `docs/threading_guide.md` already had an `s_session_lock` /
  `s_security_lock` pair for `diag_task`, but never mentioned that DoIP runs
  in its own thread (`doip_thread`) with its own unguarded call path into
  the same shared context, or what an integrator combining both transports
  (as `basic_ecu_doip`'s own `main.c` comment invites) is responsible for
  locking. Added a "Dual-Transport Concurrency" and a "Callback Execution
  Context" section to `docs/threading_guide.md`, cross-referenced from
  `docs/ARCHITECTURE.md` and `docs/INTEGRATION_GUIDE.md`. Docs-only — no
  code defect found; the shipped single-transport examples are correctly
  unaffected either way.

- **8 more stale v1.12.0 references, none of them the `**Version:**` header
  pattern #178 already fixed.** (#180) Found by the Tier-1 architect's
  round-2 re-review plus a broader manual sweep once the pattern was
  known: `README.md`'s and `docs/GETTING_STARTED.md`'s `west init --mr
  v1.12.0` quickstart commands (would clone the wrong tag), `README.md`'s
  and `docs/INTEGRATION_GUIDE.md`'s example `revision: v1.12.0` west
  manifest snippets, `docs/TESTING_STRATEGY.md`'s test-count header and
  inline count claim, `docs/AI_CONTEXT.md`'s pricing footer, `docs/
  INTEGRATION_GUIDE.md`'s title header, and `docs/COMMERCIAL_ONBOARDING.md`'s
  two example ZIP filenames. Left untouched, deliberately: `docs/
  ARCHITECTURE.md`'s DoIP feature matrix ("current as of v1.12.0" / "out
  of scope as of v1.12.0") — a dated snapshot marker whose claim remains
  literally true, not a current-version claim; and `docs/
  INTEGRATION_GUIDE.md`'s SOVD CDA JSON worked example, whose
  `generatedBy` version is paired with a fixed illustrative `generatedAt`
  timestamp — bumping one without the other would make the example more
  wrong, not less. `check_release_docs.py` (xaloqi-knowledge) extended
  the same day to recognize the new phrasings so this class can't recur
  silently.

- **`docs/ARCHITECTURE.md`, `docs/AI_CONTEXT.md`, and `docs/TESTING_STRATEGY.md`'s own `**Version:**` headers still said v1.12.0 after v1.13.0 was tagged.** Found by `check_release_docs.py` immediately after tagging — the new `bump_release_version.py` (xaloqi-knowledge) only touched `README.md`/`INSTALL.md` at the repo root, not `docs/*.md`, the exact drift class this repo's own release runbook already names ("docs/ went unswept for three releases"). Fixed here; the bump script itself was extended (same day, xaloqi-knowledge) to sweep `docs/*.md` for this header pattern automatically going forward, rather than shipped as a hardcoded per-file list.

## [1.13.0] — 2026-09-01

### Added

- **`tools/templates/dtc_config.h.j2` (Professional-tier, in EDS-toolchain)
  is now wired into `codegen.py`'s `RENDER_PLAN`.** (#175, companion to
  #158) The template — a per-example DTC X-macro list `harness_ecu.c`
  consumes so it can register each example's own DTCs instead of two
  hardcoded `basic_ecu` literals — existed since #158/[EDS-toolchain#76](https://github.com/Xaloqi/EDS-toolchain/pull/76),
  but `RENDER_PLAN` lives in this (public) repo, so a real `codegen.py`
  run couldn't produce `dtc_config.h` yet; EDS-toolchain kept 8 examples'
  copies in sync by hand as a stopgap. Added `build_dtc_config_context()`
  (reuses the same `_build_dtc_list()` enrichment `uds_init.c.j2`'s Step 5
  registration loop already relies on, so the two stay in lockstep by
  construction) and added the template to `RENDER_PLAN` unconditionally —
  `render_and_write()` already skips a missing template with a warning
  rather than failing, so this is a no-op on a public checkout without the
  commercial `tools/templates/`. Verified against the real EDS-toolchain
  templates (`--template-dir`): regenerating `ardep_ecu` and `sensor_ecu`
  matches their committed `dtc_config.h` on the timestamp line only.
- **`build_safety_config_context()` now threads `tools/codegen.py`'s own
  `__version__` into the safety_config.h.j2 template context as
  `stack_version`.** (#163, follow-up to #149/#156 and
  Xaloqi/EDS-toolchain#70) `render_safety_wrappers()`'s Jinja2 environment
  uses `StrictUndefined`, so any template variable not present in the
  context dict is a hard `SystemExit(3)` on every codegen run — meaning
  EDS-toolchain's `safety_config.h.j2` had no way to reference a
  stack-version variable, and `UDS_STACK_VERSION` in generated
  `safety_config.h` could only be fixed by hand-editing already-generated
  output, or by hand-bumping the template's own literal on every release.
  The new `stack_version` key is distinct from the existing `version` key
  (the ECU config's own `metadata.version`) and does not collide with it.
  Unblocks the EDS-toolchain-side follow-up to switch
  `#define UDS_STACK_VERSION "1.12.0"` to
  `#define UDS_STACK_VERSION "{{ stack_version }}"`, closing the loop
  `__version__` was picked as #149's single source of truth for.
- **Mandatory ASan + UBSan CI job on the host unit tests.** (#151) There was
  no sanitizer build anywhere in this repo's CI — `grep -rn "fsanitize"`
  over `.github/workflows/` and `build_tests.sh` returned nothing — even
  though `core/`, `transport/`, `config/` and `platform/` are hand-managed C
  under a no-malloc/no-recursion policy. New `sanitizers` job runs
  `bash build_tests.sh --sanitize`, which builds and runs all 44 modules
  with `-fsanitize=address,undefined -fno-sanitize-recover=all`
  (`-fno-sanitize-recover` matters: UBSan's default is to print one line and
  let the process exit 0). `--sanitize` is also available locally.
  The gate is `scripts/verify_sanitizer_gate.sh`, written to the run-013
  lesson — it asserts positive success rather than absence of failure:
  - both a planted ASan violation and a planted UBSan violation are still
    caught on this runner, using the flags recovered from `build_tests.sh`
    itself, so the gate proves it can fail before it is allowed to pass;
  - every test binary that ran carries `__asan*`/`__ubsan*` symbols, checked
    in the ELF rather than taken on trust;
  - the module count matches `tests/unit_runnable/`, and the suite executed
    at least 800 assertions with zero failures.
  Verified by deliberately injecting a stack-buffer-overflow and a signed
  integer overflow into a test module (caught, with real reports), by
  running the gate against an uninstrumented build, an empty log, a
  short-count log and a short-module log (all rejected), and against clean
  code (44 modules / 894 cases / 0 failures / 0 diagnostics).
- **`cmake-ctest-build` now asserts CTest registered and ran every module.**
  (#151) `ctest` exits 0 on "all registered tests passed", which says
  nothing about how many were registered — a `tests/CMakeLists.txt` that
  drifted from `build_tests.sh` again (the O-26/#92 failure) would report
  100% on a subset. The count is derived from `tests/unit_runnable/` so it
  cannot go stale, with a floor so a wiped directory cannot make it vacuous.

### Changed

- **The C unit test build compiles the EDS stack once instead of 44 times.**
  (#151) `build_tests.sh` and `tests/CMakeLists.txt` both compiled all 47
  shared sources independently for each of the 44 test modules — ~1,900
  translation units for what is ~47 objects plus 44 small drivers. The stack
  is now compiled once per compile-time configuration:
  `build_tests.sh` produces `libeds_testable.a` and links it with
  `--whole-archive`; `tests/CMakeLists.txt` uses an OBJECT library
  (the portable equivalent on its CMake 3.16 baseline). Wall-clock:
  `build_tests.sh` **58.1s → 12.5s**, CMake configure+build+ctest
  **19.8s → 3.1s**. The source list and compile definitions stay mirrored
  1:1 between the two paths, as O-26/#92 requires.
  - `--whole-archive` / OBJECT library is not cosmetic: a plain static-archive
    link extracts only the members needed to resolve an already-undefined
    symbol. Measured on this codebase that silently drops 279 symbols,
    including `g_uds_service_table` and the entire DID handler set — and the
    affected module still reports PASS.
  - Two modules need the *shared* sources built in a different configuration
    (`test_trng_fail_closed` with `CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=0`,
    `test_uds_acl_permissive_opt_in` with
    `UDS_ACL_ALLOW_UNLISTED_SERVICES=1`; both macros change code in
    `core/uds_security_algo.c`, `core/uds_access_table.c` and
    `core/uds_server.c`). They get their own library variant. Confirmed
    load-bearing rather than decorative: linked against the default library
    instead, each drops from 4/4 to 1/4 passing. The variant id is derived
    from the flags themselves, so a third per-module `-D` automatically
    gets a third library rather than silently reusing the default one.
  - Verified content-identical, not merely "still green": every test
    binary's full Unity output was captured before and after and diffed —
    byte-for-byte identical, 44 modules / 894 cases / 0 failures, via
    `build_tests.sh`, via the `--whole-archive`-less fallback path, and via
    a real `cmake`/`ctest` run (100%, 44/44).
- **`build_tests.sh` now reports and asserts the number of test *cases* that
  ran**, not just how many modules exited 0. (#151, run-013) A module whose
  `run_all_tests()` executes nothing still exits 0 and was reported as PASS;
  the summary now carries a `Unit Test Cases: N run, M failed` line and the
  script fails if any module executed zero cases.
- **CI guard: `uds_msg_buf_t` can no longer be silently stack-allocated
  without a build failure.** (#152) `core/uds_types.h`'s
  `EDS_MSG_BUF_MAX_STACK_BYTES` `_Static_assert` documents its own
  limitation — it checks `sizeof(uds_msg_buf_t)` against a configured
  threshold, which is necessary but not sufficient: an integrator who
  raises the threshold for a host build (e.g.
  `-DEDS_MSG_BUF_MAX_STACK_BYTES=8192`) got zero protection from it. New
  `scripts/verify_no_stack_uds_msg_buf.sh`, wired into the
  `integration-tests` CI job, greps `core/`, `transport/`, `platform/`, and
  `config/` for non-static, non-comment `uds_msg_buf_t <name>;`
  declarations — the shape of a stack (automatic-storage) local — and fails
  the build if it finds one. Verified against a real positive case: a fake
  stack-declared `uds_msg_buf_t` was temporarily added to
  `platform/zephyr/zephyr_can.c`, confirmed to make the script fail with
  the exact line flagged, then removed and confirmed clean again.

### Documentation

- **Consolidated documentation-accuracy pass across `docs/ARCHITECTURE.md`,
  `docs/TESTING_STRATEGY.md`, and `docs/GETTING_STARTED.md`, plus a widened
  `scripts/verify_doc_counts.py` guard.** (#170, #164) `docs/ARCHITECTURE.md`'s
  repo-tree diagram claimed 36 unit-test modules (actual 44 — the line right
  below it in the same block already said 44), showed `build_tests.sh` /
  `build_harness.sh` nested under a `scripts/` directory that has never
  existed (both live at the repo root), and its `tests/` node named
  `integration/` and `harness/` subdirectories that don't exist while
  omitting the real `tests/runner/`; also fixed the `examples/` node (listed
  4 of 12 examples under two names — `motor_controller/`, `ardep/` — that
  don't match the real `motor_controller_ecu/`, `ardep_ecu/` directories).
  `docs/TESTING_STRATEGY.md` had two sections (§7 Integration Tests, §10
  System Tests) describing a `tests/integration/` suite and a `pytest
  --system` flag that were never built — replaced with the real generated
  per-example suite layout and an explicit note on §10 that it describes
  target coverage, not an implemented one; its §11 CI pipeline tree named 10
  of the 22 real `ci.yml` jobs with no indication the list was partial —
  added the 3 more substantive test layers it was missing
  (`robustness-tests`, `harness-tests`, `sovd-codegen`) and an explicit
  callout naming what's deliberately omitted (7 repetitive per-example
  smoke-build jobs, one extra board variant) rather than trying to keep it
  exhaustively hand-synced a third time. `docs/GETTING_STARTED.md`'s Step 8
  walkthrough pointed at a `tests/integration/test_uds_read_did.py` that
  never existed, with test names (`test_read_vin`, `test_read_odometer`)
  that don't exist anywhere in the repo — replaced with a real, verified-passing
  example (`test_did_f190.py`, the generated VIN-read suite) and corrected
  the surrounding narrative, which had implied the request would be sent to
  Step 7's `native_sim` process even though `--can-interface=simulator` is a
  separate, self-contained virtual bus that doesn't talk to it.
  `scripts/verify_doc_counts.py`'s two existing checks (#119) were both blind
  to ASCII tree diagrams — the dead `scripts/build_tests.sh` path was split
  across a `scripts/` tree node and a `build_tests.sh` leaf line, never on
  one line so the substring check never fired, and `(36 modules)` matched
  none of the prose count patterns. Widened both, and fixed a real bug found
  while doing so: the doc sweep wasn't excluding the gitignored
  `.claude/worktrees/` scratch directory, so a stray agent worktree with
  stale doc copies could fail the guard for a reason having nothing to do
  with the tracked repo. Verified per lessons/run-014: reverted just
  `docs/ARCHITECTURE.md` to confirm the widened guard still catches the
  original 3 problems it was built for, then restored the fix and confirmed
  clean.
- **`can_transport_transmit()`'s CONFIRMED-vs-queued contract was
  undocumented, even though ISO-TP's N_As/N_Ar timers depend entirely on
  it.** (#152) `transport/can_transport.h` said only that a successful
  return meant the frame "was accepted for transmission" — never whether
  that meant queued into the driver or physically confirmed on the bus.
  `transport/isotp.h`/`isotp.c` already treat `can_transport_transmit()`'s
  return as the N_As/N_Ar transmission-confirmation event, so the actual
  timing semantics depended on an unstated contract. Audited both platform
  HALs: `platform/zephyr/zephyr_can.c` satisfies a CONFIRMED contract today
  (`can_send()` with `callback=NULL` blocks until the controller confirms
  the frame or a `K_MSEC(25)` timeout elapses); `platform/freertos/freertos_can.c`
  is a thin, timing-agnostic pass-through to a customer-supplied
  `eds_can_send_fn_t`, so its actual behavior depends on that customer
  implementation — and `docs/INTEGRATION_GUIDE.md`'s own reference example
  used a bare `HAL_CAN_AddTxMessage()` call, which returns as soon as the
  frame is queued into a TX mailbox, silently defeating N_As/N_Ar for
  anyone who copied it as-is. No shipped runtime-stack behavior needed to
  change (the FreeRTOS shim itself is agnostic, not wrong), but the
  documented contract and the guide's example did. Now: `can_transport.h`'s
  `can_transmit_fn`/`can_transport_ops_t.transmit`/`can_transport_transmit()`
  doc comments state the CONFIRMED contract explicitly, `isotp.h`'s N_As/N_Ar
  notes cross-reference it, `platform_api.h`'s `eds_can_send_fn_t` doc states
  the same requirement for customer FreeRTOS implementations, and
  `INTEGRATION_GUIDE.md`'s example now polls for mailbox completion instead
  of returning on enqueue, with a prominent contract callout above it.

### Security

- **SecurityAccess stayed unlocked across an S3 inactivity timeout.** (#140)
  `uds_security_reset()` was only ever called from one site —
  `service_0x10.c`, when an explicit 0x10 DiagnosticSessionControl(default)
  request transitions the session to DEFAULT. The S3 timeout drives that
  exact same transition (`uds_session_tick_1ms()` forces the session back to
  DEFAULT on expiry), but through a path that never touched security. A
  level unlocked before S3 expiry stayed unlocked after the forced return to
  DEFAULT — any tester, not necessarily the one that performed the seed/key
  exchange, could re-enter a non-default session with a bare
  DiagnosticSessionControl request and inherit the previous unlock, no
  seed/key exchange of its own. `uds_server_tick_1ms()` now calls
  `uds_security_reset()` whenever `uds_session_tick_1ms()` reports the S3
  timeout, mirroring the explicit path exactly. Found by the 2026-08-31
  validation campaign; new unit test
  `test_s3_timeout_resets_security_unlock` in `test_uds_server.c`.

### Fixed

- **`test_step5_data_length_nrc_13_firmware`'s "too-short WriteDID" firmware
  test hardcoded the short byte count instead of deriving it from the DID's
  own `data_length`.** (#160, found while verifying #144) Every generated
  `test_firmware_services.py` computed `short_data` as
  `bytes([0xAA] * max(1, 1 - 1))` — a byte count that never referenced the
  actual DID at all. For `sensor_ecu` / `sensor_ecu_freertos`,
  `DID_CATALOGUE[5]` is DID 0xD010 with `data_length: 1`: the hardcoded
  expression always produces 1 byte, which is the DID's *full* length, not a
  short one, so the firmware accepted the write and returned a positive
  response (0x6E) where the test asserted a negative one — confirmed via
  `--firmware` against a locally built harness (`assert 110 == 127`). The
  other 10 examples' `DID_CATALOGUE` index used by this test happens to have
  `data_length >= 2` (e.g. `basic_ecu`'s DID 0xF187 is 11 bytes), so the same
  wrong expression coincidentally still produced a genuinely-short write —
  masking the bug everywhere except the two 1-byte-DID examples.
  Fixed to `bytes([0xAA] * max(0, DID_CATALOGUE[N]["data_length"] - 1))`,
  reading the DID's real length instead of a baked-in literal. Note the floor
  had to change from 1 to 0, not just the literal: the issue's own suggested
  `max(1, data_length - 1)` still evaluates to 1 for a `data_length=1` DID
  (`max(1, 1 - 1) == max(1, 0) == 1`), which is exactly the bug being fixed —
  writing "one byte short" of a 1-byte DID is a 0-byte write, and `max(0, …)`
  is needed to let it through as 0 while still flooring longer DIDs at a
  minimum of 0 bytes removed (never negative). Worked examples:
  `data_length=1` → `max(0, 1 - 1) = 0` bytes (was 1, wrongly matching the
  full length); `data_length=11` → `max(0, 11 - 1) = 10` bytes (was already
  10 via the old hardcoded literal for that example, so no behavior change
  there). Verified for both `sensor_ecu` and `sensor_ecu_freertos` against a
  freshly built local harness (Professional-tier `harness/` extracted for
  verification only, never committed — `harness/` stays gitignored per #67):
  `test_step5_data_length_nrc_13_firmware` reproducibly fails on the
  pre-fix code (`assert 110 == 127`) and passes after the fix; `basic_ecu`
  (`data_length=11`) still passes unchanged. All 10 affected
  `examples/*/generated/tests/test_firmware_services.py` files fixed here;
  `safeboot_ecu`'s copy of this test already `pytest.skip()`s (no
  write-capable DID in that configuration) and needed no change. Companion
  fix in the EDS-toolchain codegen template that produces this file tracked
  separately so future `--test-gen` runs emit the corrected expression.
- **`basic_ecu` robustness tests failed instead of skipping cleanly when
  `tools/templates/` is absent.** (#165) `codegen.py` runs its license check
  (import `_license`, commercial-only) before it ever loads or validates the
  config YAML, so on a clean public checkout — no `tools/templates/`, no
  `_license.py` — every subprocess invocation exits 1 with a "Commercial
  License Required" banner regardless of input. 40 tests across
  `test_robustness_A_codegen.py`, `test_robustness_F_codegen_limits.py`, and
  `test_robustness_K_error_quality.py` asserted on specific exit codes and
  stdout/stderr text for invalid-input cases (bad YAML, duplicate IDs, ASIL
  violations, etc.) and failed on the banner instead of the validation
  message they were exercising —
  `test_robustness_L_codegen_output_fidelity.py` already skipped cleanly in
  this situation via a `_TEMPLATES_OK` / `pytest.mark.skipif` guard, but A/F/K
  either didn't apply it consistently or (K) didn't have it at all. Applied
  the same guard to exactly the affected tests: A and F already had the
  `_TEMPLATES_OK` check defined but not used on every codegen-invoking test
  in `TestCodegenInvalidInputs` / `TestDuplicateAndReservedIDs`; K gained the
  guard from scratch. Left alone the tests in the same classes/files that
  only assert a bare non-zero exit code (or otherwise incidentally read
  correctly against the license banner) and were already passing, per-test
  rather than a blanket per-file skip, so genuinely template-independent
  coverage keeps running. Verified: reproduced the 40 FAILED on the pre-fix
  tree, confirmed all 40 now report SKIPPED with
  "Jinja2 templates not present (commercial-only, not in public repo)", and
  diffed the full list of passing tests before/after (`basic_ecu`'s
  `generated/tests/` suite: 17 passed → 17 passed, identical set) to confirm
  no previously-passing test was accidentally swept into the guard.
  CI's "Robustness Campaign" job runs all 12 phases (A–L) together rather
  than the single file checked above, and its own `passed >= 332` floor
  (`.github/workflows/ci.yml`) is a *different* measurement — confirmed the
  full campaign genuinely shifts from 332 passed / 107 skipped to 292
  passed / 147 skipped (439 total, 0 failed, unchanged both ways) once this
  fix is in the tree, run directly (not just inferred from the single-file
  diff). Updated the floor to 292 with an explanatory comment rather than
  leaving 40 tests' worth of headroom silently baked in.
- **Stack-buffer-overflow in `test_uds_security.c`.** (#168, found by #151's
  new ASan job on its first run) `test_uds_security_send_key__test_null_key`
  declared `uint8_t seed[4]` but passed it to `do_seed_request()`, which
  declares the buffer to the stack as `UDS_SECURITY_SEED_LEN` (8) bytes — so
  `core/uds_security.c:219`'s `memcpy` wrote 4 bytes past the end of a test
  stack frame on every run, silently, with the module still reporting PASS.
  The production stack is not at fault and is unchanged: it already rejects
  an honestly-declared short buffer with `UDS_STATUS_ERR_BUFFER_OVERFLOW`.
  The test buffer now uses the macro, as every other seed buffer in the
  suite already did.
- **The Python test suite had no canonical entrypoint — root-level `pytest`
  collection failed outright.** (#150) Every `examples/*/generated/tests/`
  directory's `conftest.py` declares `pytest_plugins = ["conftest_firmware"]`
  (added by #143), which pytest only allows in a conftest.py sitting at its
  own session rootdir; a bare `pytest` from the repo root tried to walk all
  12 example trees in one session and hard-errored on every one of them
  ("Defining 'pytest_plugins' in a non-top-level conftest is no longer
  supported"), collecting only 11 stray tests. A new root-level `pytest.ini`
  (`testpaths = tests`) scopes a bare root `pytest` run to this repo's own
  hand-written `tests/` suite — each example's `generated/tests/` already
  ships its own committed `pytest.ini`/`conftest.py` and is self-contained
  exactly as README.md and CI already document
  (`cd examples/<name>/generated/tests && pytest ...`); regenerating those
  12 generated trees to share a root conftest was not an option here — they
  are produced by `tools/testgen.py`, a commercial gitignored deliverable
  not present in a bare public checkout, and must never be hand-edited. New
  `run_python_tests.sh` (mirrors `build_tests.sh`'s role for the C suite) is
  the canonical "run everything" command: `tests/` plus every example, each
  scoped to its own directory, with a pass/`[ENV]`/fail summary per suite.
  Also fixed: `tests/test_license_expiry.py` hard-errored at collection
  (`ModuleNotFoundError: No module named '_license'`) in any checkout
  without the commercial `tools/_license.py` module — it now degrades to a
  `[ENV]`-tagged skip under pytest (and to a plain printed message, exit 0,
  when run standalone). Skip reasons for known environment gaps (missing
  `xaloqi-tester`, missing DoIP ECU binary, missing `_license` module) now
  carry a `[ENV]` prefix so they're greppable and visibly distinct from a
  real test failure, per the issue's second ask.

- **CI's "Integration Tests (generated, simulator mode)" job has executed
  zero tests since the initial public release.** (#141, #142) `conftest.py`'s
  `from xaloqi.tester import ...` failed at import time because the job
  never installed `xaloqi-tester`, so every generated test hit the
  `_XALOQI_AVAILABLE` skip guard — confirmed on the actual v1.12.0 release
  run's log: `136 skipped in 0.28s`. The pass/fail gate,
  `grep -q "failed" && exit 1 || true`, passed trivially on that all-skipped
  output. #142 installs `xaloqi-tester` from real PyPI and replaces the gate
  with an explicit passed/failed count (zero failed, at least 134 passed).
  Installing it for the first time surfaced two real, independent bugs,
  fixed in #141:
  - `test_request_results()`'s own docstring claimed "requestRoutineResults
    after start", but the generated test never called Start — the real UDS
    stack correctly rejects an un-started RequestResults with NRC 0x22
    (`conditionsNotCorrect`) via `service_0x31.c`'s `routine_started` gate.
    28 generated `test_routine_*.py` files across all 12 examples asserted a
    positive response instead. Template fix in
    [EDS-toolchain#66](https://github.com/Xaloqi/EDS-toolchain/pull/66);
    regenerated here.
  - `examples/basic_ecu/generated/tests/test_phase1_protocol_edge_cases.py`
    (hand-written, not template-generated) called ClearDiagnosticInformation
    (SID 0x14) directly in the default session, in three of its four tests.
    `core/uds_access_table.c` deliberately restricts 0x14 to non-default
    sessions, so two tests asserted `pdu[0] == 0x54` and got NRC 0x7F
    instead; a third discarded ClearDTC's response entirely and only
    happened to pass because there were never any DTCs to clear in the
    first place. All three now enter EXTENDED session first, and the third
    asserts ClearDTC actually succeeded before checking the post-clear DTC
    list.

- **`test_firmware_services.py`'s `firmware_bus` fixture was unreachable,
  and once reachable, pointed at the wrong repo root — INSTALL.md Step 6's
  "All tests should pass" was false for every firmware-backed test.** (#143)
  pytest only auto-loads `conftest.py`, never a sibling
  `conftest_firmware.py`, so `firmware_bus` errored with `fixture
  'firmware_bus' not found` in every example (104 setup errors per example).
  Fixing that (`pytest_plugins = ["conftest_firmware"]`, template fix in
  [EDS-toolchain#67](https://github.com/Xaloqi/EDS-toolchain/pull/67))
  surfaced a second, previously-unreachable bug: `_REPO_ROOT` was computed
  with too few parent hops from
  `examples/<ecu>/generated/tests/conftest_firmware.py`, landing on
  `examples/<ecu>` instead of the actual repo root — `build_harness()` never
  found `build_harness.sh`, so every firmware test cleanly skipped instead
  of erroring, and zero firmware tests could ever actually run, in any
  example, ever, until now. `pytest test_firmware_services.py --firmware`
  now builds the real C harness and runs 56 passed, 1 skipped for
  `basic_ecu` — the first genuine pass/fail signal this file has ever
  produced. (A separate, larger gap — `build_harness.sh` only ever builds
  one generic harness hardcoded to `basic_ecu`'s DIDs/routines/DTCs, so the
  other 11 examples' firmware tests still fail on protocol mismatch rather
  than a "fixture not found" — is tracked as
  [#144](https://github.com/Xaloqi/EDS/issues/144), not fixed here.)

- **`build_harness.sh` only ever built one generic harness, hardcoded to
  `basic_ecu`'s generated sources — every other example's firmware-backed
  tests failed on protocol mismatch, not a real defect.** (#144) Once #143
  made `firmware_bus` reachable, running `test_firmware_services.py
  --firmware` for any example besides the `basic_ecu` family compiled and
  launched a harness binary built from `examples/basic_ecu/generated/{did_
  handlers,did_safety_wrappers,routine_handlers}.c` regardless of which
  example's tests were actually running — e.g. `sensor_ecu` failed 20 of 60
  tests with wrong DID content, wrong routine IDs, and a wrong DTC set,
  because it was really talking to basic_ecu's firmware. `build_harness.sh`
  now takes a `--example <name>` flag (or `EXAMPLE` env var, default
  `basic_ecu`) and builds against that example's own `generated/` sources
  and include path; the default output binary is now
  `/tmp/harness_ecu_test_<example>` so builds for different examples never
  collide or clobber each other's cached binary. `conftest_firmware.py`'s
  `harness_binary()` / `build_harness()` derive their own example name from
  `Path(__file__)` (they already live inside
  `examples/<name>/generated/tests/`) rather than requiring a caller to
  specify it, and stay session-scoped — one build per example's own test
  session is still correct. Verified by building and running
  `--firmware` for `basic_ecu` (56 passed, 1 skipped, unchanged) and all 10
  other examples with a `tests/` dir: every DID/routine protocol-mismatch
  failure is gone. `sensor_ecu`, `motor_controller_ecu`, `ardep_ecu`,
  `bms_ecu`, `robot_joint_controller_ecu`, and `safeboot_ecu` each now
  fail only on DTC-registration assertions, traced to a separate,
  narrower pre-existing bug — `harness/harness_ecu.c` hardcodes DTC
  registration to `basic_ecu`'s two DTCs regardless of example — tracked as
  [#158](https://github.com/Xaloqi/EDS/issues/158); `sensor_ecu` and
  `sensor_ecu_freertos` additionally hit a hardcoded byte-count in a
  generated WriteDID test, tracked as
  [#160](https://github.com/Xaloqi/EDS/issues/160). Neither is fixed here.

All five found and fixed during the 2026-08-31 validation campaign; see
`xaloqi-knowledge/campaigns/2026-08-31-validation-campaign.md`.

- **SID 0x19 (ReadDTCInformation): sub-functions 0x0B and 0x19 implemented
  the wrong ISO 14229-1 sub-function.** (#148) `core/uds_services/service_0x19.c`
  defined `SVC_0x19_SUBFN_REPORT_FAULT_DETECTION_CTR` as `0x0BU` and
  `SVC_0x19_SUBFN_REPORT_DTC_PERMANENT_STATUS` as `0x19U`. Per ISO 14229-1
  Table 239, 0x0B is actually `reportFirstTestFailedDTC` (§11.3.11) and 0x19
  is `reportUserDefMemoryDTCExtDataRecordByDTCNumber` — neither implemented
  by this ECU; `reportDTCFaultDetectionCounter` is really sub-function 0x14
  (§11.3.20) and `reportDTCWithPermanentStatus` is really 0x15 (§11.3.25). A
  real UDS tester sending the standard 0x14/0x15 got "sub-function not
  supported," while 0x0B/0x19 — which the standard defines as entirely
  different services — got this ECU's reinterpretation of them. Fixed by
  renumbering the two existing (behaviorally correct) handlers to their
  ISO-correct codes 0x14 and 0x15; 0x0B and 0x19 now fall through to the
  same "sub-function not supported" response as every other unimplemented
  sub-function in the dispatch switch (reportFirstTestFailedDTC and
  reportUserDefMemoryDTCExtDataRecordByDTCNumber remain unimplemented — out
  of scope for this fix). Updated the hand-written
  `tests/unit_runnable/test_service_0x19.c` regression suite and the
  generated `test_report_fault_detection_counter_sub0b` /
  `test_report_dtc_permanent_status_sub19` tests (renamed to `..._sub14` /
  `..._sub15`) across all 11 `examples/*/generated/tests/test_services.py`
  files that carry them. Found while triaging #145. The private
  EDS-toolchain template that generates `test_services.py` needs the
  equivalent fix so future codegen doesn't regenerate the wrong values;
  filed as a follow-up note in the fix PR, not fixed here (different repo).
- **`test_robustness_D_customer_journey.py`'s per-example nested pytest
  subprocess had no `timeout=`, so how long it could hang was whatever the
  outer test runner happened to impose rather than anything deterministic.**
  (#153) `TestAllECUExamplesPytest.test_ecu_pytest_simulator_all_pass`
  spawns a nested `pytest ... --can-interface=simulator` per example via the
  `_run()` helper (a thin `subprocess.run(..., capture_output=True,
  text=True)` wrapper) with no bound at all — an external qualification
  evaluator's environment hung on this for the FreeRTOS sensor example even
  though that example's suite completed cleanly (`109 skipped`) when run
  directly. Measured real per-example runtime (`basic_ecu`'s suite driving
  all 11 examples sequentially: 98.71s / 11 ≈ 9s/example, individual runs
  5–9s) and added an explicit `timeout=90` (~10x the slowest observed
  example) to that call, catching `subprocess.TimeoutExpired` and failing
  with `"nested pytest timed out after 90s for {ecu}"` — a message that
  reads as a timeout, not a generic subprocess or assertion error.
- **Version identity was broken: several files still claimed old
  versions instead of the current 1.12.0.** (#149) `core/uds_types.h`'s
  `UDS_SUITE_VERSION_MAJOR/MINOR/PATCH` and `UDS_SUITE_VERSION_STRING`
  still read 1.10.0; `CMakeLists.txt`'s `project(... VERSION 1.10.0)`
  (and its header comment) likewise; `SECURITY.md`'s supported-versions
  table still listed "1.7.x (current)"; and all 12
  `examples/*/generated/safety_config.h` files still defined
  `UDS_STACK_VERSION "1.7.0"`. None of these matched README.md's version
  badge, CHANGELOG.md's top entry, or `tools/codegen.py`'s `__version__`
  (all 1.12.0), so a build, a security report, or a generated ECU could
  each report a different EDS version depending on which file was
  consulted. All now read 1.12.0.

### Documentation

- **The Requirements Traceability Matrix and MISRA Deviation Log counts in
  INSTALL.md were both wrong.** (#146) "X ASIL-B requirements, all COVERED"
  — of the RTM's 30 total rows, 16 are ASIL-B and 14 are QM. "38
  deviations" / "38 documented deviations" — the log actually contains 39
  records (10 in Rev 1.0, 28 in Rev 1.1, 1 — `DEV-MEM-01` — in Rev 1.2,
  whose revision-history entry was never reflected in the summary count).
  Fixed in both places INSTALL.md states each. Companion fix at the source:
  [EDS-Safety#4](https://github.com/Xaloqi/EDS-Safety/pull/4), which also
  fixes an unquoted comma in the RTM CSV's `REQ-FLASH-003` row that shifted
  every following column for any standard CSV parser. Found by the
  2026-08-31 validation campaign.

## [1.12.0] — 2026-08-30

### Changed

- **The `unit-tests` CI job no longer carries the module count in its display
  name, and the stale root-level `ci.yml` duplicate is gone.** (#119) The job
  was named `Unit Tests (43 modules)` and that exact string was a required
  status check in the repo ruleset. Bumping the count to 44 for #113 renamed
  the job, so nothing ever reported the required context again and the PR sat
  at "Expected — Waiting for status to be reported" with all 21 jobs green.
  The count lived in three places that had to move together — the job name,
  the `Verify test count` assertion, and repo settings — and only two of them
  are in version control. The job is now plain `Unit Tests`; the count is
  asserted inside the `Verify test count` step, where it belongs and where
  drift already fails CI loudly. Also deleted the repo-root `ci.yml`, an inert
  copy last touched in #50 that GitHub never read: it claimed "6 jobs", parsed
  to 7, and named its unit-test job `Unit Tests (39 modules)`, while
  CONTRIBUTING.md's new-service checklist said to update "`ci.yml`" without
  saying which of the two files it meant.

- **README and COMMERCIAL_NOTICE spell out the proprietary-firmware linking
  right explicitly.** (#106) The open-core section and COMMERCIAL_NOTICE
  already stated that a commercial license covers shipping closed-source
  firmware, but not the specific question a reviewer evaluating the license
  actually asks: can the GPL runtime (`core/`, `transport/`, `config/`,
  `platform/`) be statically or dynamically linked into that firmware and
  the binary distributed, with no GPL disclosure obligation for the
  licensee's own code? Both files now answer that plainly, sourced from
  `LICENSE_COMMERCIAL.txt` §5 — no change to the actual license terms.

### Fixed

- **ISO-TP: the N_Ar timer in `isotp_tick_1ms()` could drive `rx_state` to
  `ISOTP_STATE_ERROR` from any state, including `IDLE`.** (#135) The N_Ar
  branch added by #122 decremented `rx_ar_timer_ms` and fired unconditionally,
  unlike its TX-side mirror, N_As, which #111 deliberately guarded on
  `tx_state`. Latent under the single-diagnostics-task model — `isotp_send_fc()`
  arms and disarms `rx_ar_timer_ms` around one `can_transport_transmit()` call,
  so it is never still armed when a tick lands — but `can_transport_transmit()`
  is permitted to block, and in an integration that drives `isotp_tick_1ms()`
  from an independent timer context, a tick landing inside that window could
  expire N_Ar and set `rx_state = ISOTP_STATE_ERROR` concurrently with a
  caller's `isotp_reset()` / `isotp_reset_rx()` (#132), silently undoing the
  recovery. Guarded the branch on `rx_state == ISOTP_STATE_RX_WAIT_CF` — the
  only state in which an FC confirmation can be outstanding — and added the
  symmetric disarm-on-`IDLE` branch, mirroring #111's N_As treatment exactly.

- **ISO-TP: `isotp_get_state()` hid an RX error behind any concurrent transmit,
  and `isotp_reset()` could not recover one direction alone.** (#132)
  `isotp_ctx_t` runs two independent state machines, `rx_state` and `tx_state`,
  but the only public read path collapsed them: `isotp_get_state()` reported
  `tx_state` whenever it was not `ISOTP_STATE_IDLE` and `rx_state` only
  otherwise. An RX channel sitting in `ISOTP_STATE_ERROR` was therefore
  invisible to a polling caller for the entire duration of a transmit — and on
  a UDS server the transmit direction is busy for exactly as long as a
  segmented response is going out, which is precisely when an inbound request
  is being reassembled. Compounding it, `isotp_reset()` — the documented
  recovery from `ISOTP_STATE_ERROR` — cleared both directions unconditionally,
  so a caller that did observe an RX error and reset destroyed any in-flight
  TX with it. Per-direction error handling was not expressible at all. #122
  made this materially more reachable by adding a new way for `rx_state` to
  become `ERROR` (a rejected Flow Control transmit) while a TX is active.
  Added `isotp_get_rx_state()` / `isotp_get_tx_state()`, which report each
  direction faithfully, and `isotp_reset_rx()` / `isotp_reset_tx()`, which
  recover one direction while leaving the other's state, buffers and timers
  untouched — verified safe by a field-ownership audit showing the two
  directions share nothing mutable, only the read-only configuration and the
  bound `can_transport_t`. `isotp_get_state()` and `isotp_reset()` keep their
  exact previous behaviour for source compatibility; `isotp_get_state()`'s
  aliasing is now documented as a warning on its declaration, and
  `isotp_reset()` is composed from the two directional clears so a full reset
  can never drift out of step with the narrow ones. Also fixed the FreeRTOS
  ECU-reset snippet in `docs/INTEGRATION_GUIDE.md` §4.3, which called
  `isotp_get_state(tp, &rx_st, &tx_st)` — a three-argument form that has never
  existed in any released header, so the documented sequence could not compile;
  it now calls `isotp_get_tx_state()`, which is what it always meant.

- **11 examples' `generated/tests/test_services.py` was missing ReadDTCInformation
  sub `0x0B`/`0x19` coverage that the template gained months ago.** (#127)
  `EDS-toolchain` commit `2efba87` added `test_report_fault_detection_counter_sub0b`
  (ISO 14229-1 §11.3.11) and `test_report_dtc_permanent_status_sub19` (§11.3.25) to
  `tools/templates/test_services.py.j2`, but the committed `generated/` output for
  every example that carries a `tests/` directory (`ardep_ecu`, `basic_ecu`,
  `basic_ecu_doip`, `basic_ecu_doip_freertos`, `basic_ecu_freertos`, `bms_ecu`,
  `motor_controller_ecu`, `robot_joint_controller_ecu`, `safeboot_ecu`, `sensor_ecu`,
  `sensor_ecu_freertos` — `safeboot_freertos_ecu` is generated without `--test-gen`
  and was never affected) predated that commit. Not a functional defect — missing
  test coverage only — first found and deliberately excluded from #124's regeneration
  scope (logged as O-37) to keep that PR's diff to its actual subject. Regenerated all
  11 examples' full `generated/` output via `tools/codegen.py --test-gen` (plus each
  example's own `--safety-wrappers --asil-level B` / manifest flags, matched to what
  was already committed) and diffed every touched file against the previously
  committed version before staging: outside `test_services.py`, nothing changed but
  the expected per-generation timestamp fields (`Generated:` headers,
  `GEN_GENERATED_TIMESTAMP`, and — for the 3 examples that carry one — the manifest's
  `generated_at`/`config_source`/`output_dir`/`generator`); inside `test_services.py`,
  the only change in all 11 was the same timestamp line plus the two new test methods,
  verbatim.

- **ISO-TP: every Flow Control transmit failure was discarded, and there was no
  N_Ar timer at all.** (#122) Both `isotp_send_fc()` call sites in
  `transport/isotp.c` threw the return value away with `(void)` — the comment at
  the CTS site said so outright ("best-effort; ignore transmit errors"). If the
  CAN controller rejected the FC (bus-off, full TX mailbox, arbitration loss
  past the driver's own timeout), the receiver still transitioned to
  `ISOTP_STATE_RX_WAIT_CF` and returned `UDS_STATUS_OK` as though flow control
  had been granted. The sender never saw the FC and failed on its own N_Bs,
  while the ECU silently burned its full N_Cr (150 ms) waiting for consecutive
  frames that could not come — and the actual fault, a failed local transmit the
  platform layer *did* report, was visible nowhere. Separately, ISO 15765-2
  Table 5's **N_Ar** — the receiver-side mirror of N_As, the confirmation window
  for the FC the receiver transmits, budgeted at 25 ms — did not exist in any
  form: no `ISOTP_TIMEOUT_AR_MS`, no timer field. Both call sites now propagate
  the status: a rejected FC drives the RX channel to `ISOTP_STATE_ERROR` and
  returns `UDS_STATUS_ERR_TP_TX_FAILED`, matching how this file already handles
  an RX fault that has mutated context (the CF handler's SN, DLC and overflow
  paths) and how the TX path handles a failed `can_transport_transmit()` in
  `isotp_tx_pump()`. At the OVERFLOW site the transmit failure now takes
  precedence over `ERR_TP_OVERFLOW`, which would have reported the peer's
  protocol condition while hiding our own hardware fault. New
  `ISOTP_TIMEOUT_AR_MS` (25 ms) and `isotp_ctx_t.rx_ar_timer_ms` scope N_Ar to
  the single FC transmit exactly as #111 scoped N_As: armed immediately before
  `can_transport_transmit()`, stopped on its return, with a tick-handler branch
  (new `UDS_STATUS_ERR_TP_TIMEOUT_AR`, 0x38) as the enforcement point for ports
  whose transmit blocks — the Zephyr port blocks in `can_send()` for up to
  `K_MSEC(25)`. The window after the FC is N_Cr, never N_Ar. Found in the same
  pass as #111; the opposite defect class — #111 invented a spurious error on a
  valid exchange, this one suppressed a genuine one. **Rebase note:** #121
  (merged first) added a *third* `isotp_send_fc()` call site — the periodic
  block-boundary FC the CF branch sends once BlockSize handling is in place —
  which still discarded its status with `(void)` and an explicitly stale
  comment claiming to mirror the FF handler's (by-then-fixed) CTS. Brought to
  the same standard as the other two sites while reconciling the two branches,
  with its own regression test
  (`test_periodic_block_boundary_fc_tx_failure_is_reported`) proven to fail
  against the unreconciled code and pass after.

- **ISO-TP RX: the receiver advertised a BlockSize it never honoured — any
  `isotp_cfg_t.block_size > 0` stalled every inbound multi-frame transfer.**
  (#121) `isotp_init()` stored `cfg->block_size` into `ctx->local_block_size`
  and the First Frame handler sent exactly one FC CTS carrying it, but the
  Consecutive Frame branch never called `isotp_send_fc()` at all — both call
  sites were inside the FF handler (the initial CTS and the OVERFLOW
  rejection). ISO 15765-2 §9.6.5 requires the receiver to send a *further* FC
  after every BS consecutive frames before the sender may continue, so a
  tester that honoured the advertised BS sent BS frames, stopped, and waited
  for an FC the ECU would never transmit: the transfer stalled until the
  tester's own N_Bs expired while the ECU sat in `ISOTP_STATE_RX_WAIT_CF`
  until N_Cr (150 ms) fired. Latent only because `ISOTP_DEFAULT_BLOCK_SIZE` is
  0 (unlimited) and every bundled example leaves it there — it became a hard
  interop failure the moment an integrator set a non-zero block size, which is
  the normal configuration for flow-controlled bulk transfers (e.g. 0x36
  TransferData over a constrained RX path), precisely the case BlockSize
  exists to serve. The CF branch now tracks CFs per block in a new
  `rx_blocks_received` context field and emits a fresh FC CTS through the
  existing `isotp_send_fc()` once the count reaches `local_block_size`,
  mirroring the TX side's `tx_block_size`/`tx_blocks_sent` handling in
  `isotp_tx_pump()`. No FC follows the final CF — the PDU is already complete
  and the sender has nothing left to send. `block_size == 0` (unlimited)
  remains a no-op path, so the default configuration's emitted frame sequence
  is byte-for-byte unchanged; a dedicated non-regression test asserts exactly
  one FC frame for a five-CF transfer at BS=0, alongside a BS=2 test that
  byte-checks each follow-up FC (FS=CTS, BS and STmin echoed) and the
  reassembled payload.

- **A corrupted DTC mirror no longer aborts `uds_stack_init()` — boot now
  soft-degrades instead.** (#124) `dtc_mirror_load()`'s
  `UDS_STATUS_ERR_NVM_DATA_CORRUPT` return (added in #114/#118 for a
  persisted record that fails its integrity check) was not on the generated
  Step 5.5 non-fatal allowlist, so on all 12 bundled examples a corrupted DTC
  mirror propagated as a fatal `uds_stack_init()` failure, taking down the
  entire diagnostic stack's boot. `UDS_STATUS_ERR_NVM_DATA_CORRUPT` is now
  treated the same as an absent/unreadable mirror (`UDS_STATUS_ERR_NOT_INITIALIZED`
  / `UDS_STATUS_ERR_PLATFORM`): the corrupt record is discarded and boot
  continues with all DTC status bytes at 0x00 — the same blast radius as the
  original DTC-history-loss bug #114 fixed, not a new, larger one. Fixed in
  the private EDS-toolchain template
  ([EDS-toolchain#57](https://github.com/Xaloqi/EDS-toolchain/pull/57)); all
  12 `examples/*/generated/uds_init.c` regenerated here.

- **Stale counts and dead script paths across the prose docs, now guarded in
  CI.** (#119) Six places in `docs/` told the reader to run
  `scripts/build_tests.sh` or `scripts/build_harness.sh`; neither has ever
  existed — both scripts live at the repo root, and one of those instructions
  sits in the getting-started path, i.e. the first command a new user runs.
  Unit-test counts were stated as 42, 39 and 35 against an actual 44.
  `docs/ARCHITECTURE.md`'s CI section claimed 16 jobs and tabulated 18, ten of
  which (`firmware-integration-tests`, `gui-build`, `ardep-example`,
  `bms-example`, `bms-zephyr-native`, `mc-example`, `mc-zephyr-native`,
  `sensor-example`, `robotics-example`, `safeboot-example`) no longer exist,
  while omitting eight that do; that table is now generated from the live
  workflow and states no job count, following the precedent set in
  `.github/workflows/ci.yml` itself after #91. `docs/AI_CONTEXT.md` attributed
  the MCP server tests to a `mcp-server-tests` job in this repo's CI — they
  actually run as `validate-mcp` in the private EDS-toolchain repo, since the
  MCP server is commercial tooling not present here. New
  `scripts/verify_doc_counts.py`, wired into the `unit-tests` job, now fails CI
  if any doc states a unit-test count that disagrees with
  `tests/unit_runnable/test_*.c` or references a `scripts/build_*.sh` path.
  `CHANGELOG.md` and `docs/PHASE1_SECURITY_CHANGES.md` are exempt — both are
  historical records of what was true at the time.

- **DoIP: a UDS response of 4085–4095 bytes was silently dropped — no frame,
  not even a negative response.** (#108) `uds_msg_buf_t.data` is sized
  `UDS_MAX_PAYLOAD_LEN` (4095), eleven bytes above the DoIP frame budget
  (`DOIP_MAX_PDU_SIZE - DOIP_HEADER_LEN` = 4088, of which 4 are the response
  addressing header, leaving 4084 usable). A service handler that legitimately
  filled its response buffer into that range fell through
  `doip_handle_frame()`'s `DOIP_PT_DIAGNOSTIC_MSG` send guard entirely. Because
  the positive ack for the *request* had already gone out (ISO 13400-2 §9.5),
  the tester was left to time out on its own P2 timer with no protocol-level
  rejection — while the request-side equivalent, `DOIP_NACK_MSG_TOO_LARGE`,
  has always existed for oversized *requests*. An oversized response is now
  downgraded in place via `uds_server_build_negative_response()` to a UDS 0x7F
  carrying NRC 0x14 (`responseTooLong`, ISO 14229-1), which always fits, and
  sent through the existing encode/send path; the original request's SID is
  captured before the buffers are reused so the NRC echoes it correctly.
  Deliberately does not increment `ctx->negative_response_count` — that counter
  tracks *dispatch* outcomes, and here dispatch succeeded and the transport
  could not carry the result, a different failure class. Three regression tests
  cover the dead zone (4090 B), the unchanged boundary (4084 B, byte-exact
  positive response) and the new edge (4085 B), and were verified non-vacuous
  by mutating the fix's boundary condition. Fixed in #109; this entry was
  missed at merge time.

- **DTC NVM mirror: no integrity check — a truncated/corrupted record
  degraded to silent partial success.** (#114) `config/dtc_mirror.c`'s
  on-disk format was just a 2-byte entry count followed by fixed-size
  entries — no magic number, version, or CRC. On load, a truncated entry
  mid-loop simply `break`d out of the parse loop and the function still
  returned `UDS_STATUS_OK`, so a corrupted record was indistinguishable
  from a legitimately short one and whatever entries had been parsed so
  far were silently applied. The on-disk format is now
  `[magic:2][version:1][count:2][entries...][crc32:4]`, reusing the
  existing transfer-service CRC-32 engine
  (`uds_transfer_crc32_update`/`_finalise` in `core/uds_transfer_ctx.c`,
  already a global include for `config/` per the declared build-layer
  order). `dtc_mirror_load()` now validates magic, version, declared
  length, and CRC-32 *before* applying any entry, so a corrupt record can
  never partially apply — it is now reported distinctly via the new
  `UDS_STATUS_ERR_NVM_DATA_CORRUPT` status instead. A record that is too
  short or does not carry the new magic (including a legacy pre-fix
  record with the old headerless format) is deliberately treated as "no
  mirror yet" and discarded — a documented, one-time migration trade-off
  on first boot after upgrading to this fix. `dtc_mirror_flush_all()` and
  `dtc_mirror_clear_all()` now share one writer for the new format. New
  regression tests in `tests/unit_runnable/test_dtc_mirror.c` cover a
  valid round-trip, a CRC-mismatched entry, a truncated record, a legacy
  (no-magic) record, and an unsupported version — all reported as the
  correct one of the three distinct cases (no-mirror / valid / corrupt).

- **ISO-TP: the N_As timer was armed once at First Frame and never rearmed or
  stopped, aborting any multi-frame TX that took longer than 25 ms.** (#111)
  `tx_as_timer_ms` was set to `ISOTP_TIMEOUT_AS_MS` (25 ms) when the FF went
  out and was then never rearmed on FC CTS reception and never rearmed per
  consecutive frame in `isotp_tx_pump()`, so it counted down across the entire
  transfer — `TX_WAIT_FC` *and* `TX_SEND_CF` — instead of across one frame.
  `isotp_tick_1ms()` checks it before the STmin pump and returns immediately on
  expiry, so any multi-frame transmission whose total wall-clock time from FF
  to completion exceeded 25 ms went to `ISOTP_STATE_ERROR` mid-transfer on a
  fully valid protocol exchange. That is trivially true for any peer
  requesting a non-trivial STmin (a 20 ms STmin errors out after the second
  CF) or for any transfer of more than a handful of CFs; an FC WAIT sequence,
  which restarted N_Bs but not N_As, tripped it too. Root cause: N_As
  (ISO 15765-2 §6.7.2, Table 5 — the confirmation window of a *single*
  transmitted frame) had been collapsed into what was effectively a
  whole-transfer watchdog spanning windows that belong to N_Bs and STmin/N_Cs.
  N_As is now armed immediately before each `can_transport_transmit()` call on
  the segmented TX path (both FF paths and every CF) and stopped on that
  call's return, which is the transmission-confirmation point at this layer —
  it therefore measures exactly the one-frame window it is defined to measure
  and never accumulates. The FC wait is bounded by N_Bs (75 ms) as
  ISO 15765-2 intends, so a peer that never sends an FC is still caught, now
  with `UDS_STATUS_ERR_TP_TIMEOUT_BS` at 75 ms rather than
  `UDS_STATUS_ERR_TP_TIMEOUT_AS` at 25 ms. Existing tests missed this because
  they inject TX state directly instead of driving the public FC path, and
  never tick `isotp_tick_1ms()` across a realistic elapsed interval — one of
  them had to explicitly zero `tx_as_timer_ms` to stop N_As from pre-empting
  the N_Bs timeout it was actually testing. Three new regression tests drive a
  true 1 ms tick cadence through a full multi-CF transfer at STmin = 20 ms
  (80 ms total, well past N_As) via a real FC CTS frame and assert the
  transfer completes with the payload byte-identical on the wire, that N_As is
  not left armed across the FC wait, and that an FC WAIT followed by a late
  CTS still completes.

- **DoIP: `tcp_send()` short writes were treated as a complete send, silently
  truncating frames on real Ethernet.** (#105) Both call sites in
  `transport/doip/doip_server.c` accepted any positive return from
  `tcp_send()` as "fully sent" — but POSIX `send()` (and the LwIP/FreeRTOS
  backends behind `eds_doip_platform_ops_t`) may legally transmit fewer
  bytes than requested. The remainder was then silently dropped, producing
  a truncated DoIP frame on the wire. This never reproduced on
  loopback/`native_sim`, where a single `tcp_send()` call virtually always
  accepts the whole buffer — it surfaces on real Ethernet under congestion,
  with large diagnostic responses (up to ~4 KB), or against a stricter TCP
  stack. Added `doip_send_all()`, a bounded retry loop used at both call
  sites that keeps calling `tcp_send()` until the full buffer is on the
  wire. The bound counts only *consecutive no-progress* calls (128 in a
  row returning `<= 0`) against a give-up threshold, not total call count —
  a merely slow connection that keeps delivering some bytes every call,
  however few, is never killed by this bound and always completes; only a
  genuinely wedged peer (zero bytes accepted, repeatedly) does. (An earlier
  iteration of this fix counted every call — progress or not — against one
  flat 128-attempt cap, which could itself have dropped a perfectly good
  response under real Ethernet congestion — exactly the scenario this issue
  was filed for; caught in review before merge.) When `doip_send_all()`
  does give up, `doip_handle_frame()` now reports the failure so
  `eds_doip_server_run()` closes the connection via its existing cleanup
  path, instead of leaving a peer waiting on a partial/desynced frame that
  will never fully arrive. New unit tests give `mock_tcp_send()` a
  configurable per-call byte cap (and a dedicated "always stalls" mode) to
  simulate short writes, and assert: a large response reassembles
  byte-identical under a comfortable 64B/call cap; a *slow but always
  progressing* 24B/call send still succeeds even though it needs more than
  128 calls; and a truly stalled peer is bounded and reported as a failure
  the caller must close the connection over.

- **TransferData (0x36): an oversized block was silently clamped to
  `bytes_remaining` instead of being rejected.** (#112) When a tester sent
  more payload than the remaining declared transfer size (e.g. a
  `RequestDownload` size=100, 98 bytes already received via one block, then
  a 20-byte block with only 2 bytes remaining), `service_0x36.c` truncated
  `payload_len` down to `bytes_remaining`, fed the truncated data into the
  running CRC-32, wrote it to flash, and advanced the block sequence
  counter as if the block were well-formed — silently discarding the
  excess bytes rather than treating the malformed block as an error. Now
  the handler rejects the block with NRC 0x31 (`requestOutOfRange`) and
  aborts the transfer context via `uds_transfer_ctx_reset()`, mirroring how
  `service_0x37.c` already handles the symmetric REQ-DL-002 case (too few
  bytes at `RequestTransferExit`). A subsequent 0x36 after the abort now
  correctly sees no active transfer (NRC 0x24) instead of resuming a
  half-torn-down context. Added regression tests reproducing the exact
  issue scenario and asserting the post-abort context is a clean reset,
  not a partially-updated one; the pre-existing test that encoded the old
  clamp-and-continue behavior as correct has been rewritten to assert the
  reject-and-abort behavior instead.

- **DTC NVM mirror could exceed the shared NVM record cap before
  `UDS_MAX_DTC_COUNT` was reached — silent persistence loss at worst-case
  fault load.** (#123) `config/dtc_mirror.h`'s `DTC_MIRROR_MAX_BYTES` was
  sized from `UDS_MAX_DTC_COUNT` (128): `5 + 128*4 + 4 = 521` bytes, 9 bytes
  over `platform/nvm_store.h`'s `NVM_MAX_RECORD_BYTES` (512) — a cap shared
  with unrelated NVM consumers (security counters, session stats), so
  widening it was out of scope (flagged but deliberately deferred when
  #114 added the 9-byte integrity header/CRC that narrowed the safe
  ceiling from 127 to 125). Once the live DTC table grew past 125 entries,
  `nvm_store_write()`'s own length guard silently rejected the mirror
  write with a non-OK status; both call sites already treat that as
  best-effort/non-fatal, so nothing crashed — but ConfirmedDTC persistence
  silently stopped updating exactly when a device was closest to its
  worst-case fault load, the scenario #114's integrity metadata exists to
  make trustworthy. Fixed by capping what the mirror promises to persist,
  not by raising the shared NVM cap: new `DTC_MIRROR_MAX_PERSISTED_DTCS`
  (125, the largest count that fits `NVM_MAX_RECORD_BYTES` alongside the
  header and CRC trailer) now bounds both the serializer's iteration and
  `DTC_MIRROR_MAX_BYTES`'s own derivation, enforced by a build-time
  `_Static_assert` in `dtc_mirror.c` so any future change to the sizing
  constants fails the build instead of failing silently at runtime.
  `dtc_database` still holds up to `UDS_MAX_DTC_COUNT` (128) DTCs; entries
  beyond the persisted cap are a documented limitation — simply not
  written, never truncated or corrupted. New regression tests: filling to
  exactly the new cap round-trips every entry through a flush/power-cycle/
  load; filling to the full `UDS_MAX_DTC_COUNT` (128) still flushes OK,
  with entries beyond the cap correctly absent (not corrupted) after
  reload — this is the one that fails against unmodified pre-fix source
  (`dtc_mirror_flush_all()` returns a non-OK status instead of OK); and a
  standalone arithmetic test recomputes the old pre-#123 formula directly
  from the raw wire-format constants to prove the defect was real,
  independent of today's cap.

### Security

- **BREAKING: UDS access-control table now fails CLOSED for any service_id
  with no explicit ACL row — audit your deployment before merging.** (#113)
  `core/uds_access_table.c`'s `uds_access_table_lookup()` /
  `uds_access_table_enforce()`, and `core/uds_server.c`'s
  `srv_check_access_rights()`, treated a service_id absent from the active
  access table (the built-in default table, or an OEM-supplied custom one
  via `uds_server_cfg_t.access_table`) as "no restriction" — fully
  reachable, in every session, with no security check, purely by omission.
  A new SID added to `service_registration.c` without a matching ACL row
  became silently unauthenticated. The default is now fail-closed: an
  unlisted service_id is DENIED (NRC 0x7F, serviceNotSupportedInActiveSession)
  unless the new compile-time opt-in `UDS_ACL_ALLOW_UNLISTED_SERVICES`
  (Kconfig: `CONFIG_UDS_ACL_ALLOW_UNLISTED_SERVICES`, default `n`/`0`) is
  explicitly set. **Every service_id the built-in default table ships today
  keeps its exact prior behaviour** — including SID 0x31 RoutineControl,
  the one registered service that previously had no ACL row at all and now
  has an explicit, deliberately permissive one (see the row's comment in
  `core/uds_access_table.c`). The behaviour change applies to: (1) any
  future SID added without a matching ACL row, and (2) any OEM-supplied
  custom `access_table` that does not cover every service_id it registers —
  audit your custom table's coverage, or set the opt-in, before upgrading a
  production deployment past this change. See the PR for the full SID
  audit and regression tests (fake SID 0x99 denied by default across
  sessions; opt-in verified to restore the old behaviour end-to-end).

## [1.11.0] — 2026-08-29

### Security

- **BREAKING: unified build-mode detection closes a silent bypass of both the
  CRIT-4 placeholder-key gate and the TRNG fail-closed gate — on Zephyr
  production builds and on EVERY FreeRTOS build.** (#84)
  `[SEC-BUILD-MODE-01]` Two independently-authored copies of "is this a
  production build?" existed in this codebase — the CRIT-4 placeholder-key
  `#error` in `core/uds_security_algo.c`, and the Step 7.1 runtime guard
  generated into every `examples/*/generated/uds_init.c` — and both used the
  same broken idiom: `defined(CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY) &&
  !CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY`. Zephyr's generated `autoconf.h` emits
  `#define CONFIG_X 1` for a Kconfig bool set to `y`, and OMITS the symbol
  entirely for `n` — it never emits `#define CONFIG_X 0`. So on a real Zephyr
  **production** build (the bool set to `n`, exactly what the docs told
  integrators to do), `defined(CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY)` was FALSE,
  and both gates silently did nothing — the CRIT-4 `#error` never fired and
  the Step 7.1 runtime refusal never triggered, in precisely the
  configuration they exist to protect.
  Both gates now derive from one shared primitive, `EDS_BUILD_IS_PRODUCTION`
  (`core/uds_security_algo.h`), so they cannot drift apart again. The CRIT-4
  gate is `EDS_BUILD_IS_PRODUCTION && !defined(UNIT_TEST)` (the
  `!defined(UNIT_TEST)` carve-out is unchanged from before this fix — it lets
  a host unit test force `EDS_BUILD_IS_PRODUCTION=1` to exercise a different
  gate's production behaviour, e.g. `test_trng_fail_closed.c`, without also
  tripping the placeholder-key `#error` against a test binary that was never
  going to have real keys). `ALGO_ENTROPY_FAIL_CLOSED`
  (`[SEC-TRNG-FAILCLOSED-01]`, added in #85) is now a plain alias for
  `EDS_BUILD_IS_PRODUCTION`.
  **FreeRTOS landmine, fixed the same change:** FreeRTOS has no Kconfig of
  its own, and no FreeRTOS example ever defined
  `CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY` anywhere in its build — so under the
  OLD idiom, FreeRTOS was *always* unprotected by both gates (a second
  instance of the same bug), and under a naive fail-closed-by-default fix it
  would have flipped to refusing to build or initialise on *every* FreeRTOS
  build, including CI, with no way to declare itself a development build.
  All 4 FreeRTOS example `CMakeLists.txt` files
  (`examples/basic_ecu_freertos`, `basic_ecu_doip_freertos`,
  `sensor_ecu_freertos`, `safeboot_freertos_ecu`) now expose
  `-DEDS_PLACEHOLDER_KEYS_ONLY=<ON|OFF>` (default `ON`, i.e. development —
  mirroring Zephyr Kconfig's own `default y`), which feeds
  `CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY` the same defined-and-1-or-0 signal
  Zephyr's Kconfig always gave.
  **This also retroactively closes a latent gap in the already-merged
  `ALGO_ENTROPY_FAIL_CLOSED` fix (PR #85, #90) for FreeRTOS specifically:**
  because that gate already had the corrected fail-closed-by-default
  polarity, and FreeRTOS never defined the Kconfig symbol, a real FreeRTOS
  build has always silently resolved to the production TRNG behaviour (hard
  refusal on TRNG loss) with **no supported way to opt into the development
  LFSR fallback** — a gap invisible to CI because the `freertos-qemu` job is
  build-only and never exercises a live SecurityAccess request. It is fixed
  by the same `-DEDS_PLACEHOLDER_KEYS_ONLY` CMake option.
  **Breaking change:** any FreeRTOS build, and any Zephyr production build
  that was silently bypassing the CRIT-4 key gate and/or the TRNG
  fail-closed gate before this fix, will now correctly refuse to *compile*
  (CRIT-4, if placeholder keys are still present) or *initialise* (Step 7.1
  runtime guard) unless it explicitly declares itself a development build
  (`CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=y` on Zephyr,
  `-DEDS_PLACEHOLDER_KEYS_ONLY=ON` on FreeRTOS — both are the default). This
  is the intended remediation, but it is a real behaviour change for anyone
  who was unknowingly relying on the previously-broken, silently-inert
  gates. See `SECURITY.md` for the corrected dev-vs-production tables.
  All 12 committed `examples/*/generated/uds_init.c` files carry the fixed
  Step 7.1 guard (`#if EDS_BUILD_IS_PRODUCTION` in place of the broken
  idiom) — applied as a targeted patch of that one block rather than a full
  codegen regeneration, since `tools/templates/uds_init.c.j2` (private
  EDS-toolchain repo) currently carries unrelated drift from what's
  committed here (an ISO 26262 citation update, and a CommunicationControl
  init step present in the template but missing from 4 of the 12 examples)
  — tracked separately, not bundled into this security fix
  ([EDS-toolchain#50](https://github.com/Xaloqi/EDS-toolchain/issues/50)).
  **`/code-review` caught and this fix corrects one real regression before
  merge:** `ALGO_ENTROPY_FAIL_CLOSED`'s alias definition
  (`#define ALGO_ENTROPY_FAIL_CLOSED EDS_BUILD_IS_PRODUCTION`) had no
  `#if !defined(ALGO_ENTROPY_FAIL_CLOSED)` guard, so the documented
  `-DALGO_ENTROPY_FAIL_CLOSED=1` command-line override (the CRIT-4
  deviation escape hatch) was silently discarded — verified by compiling
  with the override and `gcc -dM -E`, which showed the macro still
  resolving to `EDS_BUILD_IS_PRODUCTION`'s value, with only a
  "redefined" warning as the only trace. The guard is restored; also
  fixed a naming typo in the CRIT-4 comment (`k_level_keys[]` →
  `s_level_keys[]`, the actual identifier, in both new and pre-existing
  prose), deduplicated `build_tests.sh`'s CRIT-4 negative-compile test
  onto the existing shared `INCLUDES` array instead of a second
  hand-maintained copy, removed a fully redundant regression-guard
  compile (already proven by the ~42 other test modules built earlier in
  the same script run), and centralized the 4 FreeRTOS examples'
  `EDS_PLACEHOLDER_KEYS_ONLY` option into `cmake/eds_build_mode.cmake`
  rather than duplicating it per example — mirroring this codebase's own
  established convention (`cmake/eds_service_sources.cmake`) for exactly
  this class of drift risk. Re-verified against a real ARM cross-compile
  toolchain (`arm-none-eabi-gcc` + a fresh `FreeRTOS-Kernel` clone): every
  object file compiles clean through link, including the patched
  `uds_init.c`; the only remaining failure is the pre-existing, unrelated
  callback-signature bug tracked as
  [#96](https://github.com/Xaloqi/EDS/issues/96).

- **SecurityAccess entropy fallback now fails closed in production builds.**
  `[SEC-TRNG-FAILCLOSED-01]` When no TRNG callback was registered (or the
  registered callback failed at runtime), `algo_get_random()` in
  `core/uds_security_algo.c` silently fell back to a deterministic 16-bit
  Galois LFSR and SecurityAccess seeds kept being issued. This is now a
  **production-only** behaviour change: development/CI builds keep the
  unchanged LFSR fallback, but production builds (Zephyr build with
  `CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=n`) refuse the seed request instead
  (`UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE`, NRC 0x24) and never run the LFSR.
  A refused request no longer advances the anti-replay sequence counter.
  The two failure modes are distinguished in the `uds_safety` platform
  violation record via `last_violation_code`
  (`UDS_STATUS_ERR_PLATFORM` for the dev-mode soft fallback vs.
  `UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE` for the production hard refusal).
  See `SECURITY.md` for the full dev-vs-production behaviour table.

### Fixed

- **`freertos_platform_api.c`'s ISO-TP RX-complete callback had the wrong
  signature.** (#96) `eds_on_isotp_rx_complete()`'s `length` parameter was
  `uint16_t`, but `transport/isotp.h`'s `isotp_rx_complete_cb` typedef
  declares it `uint32_t` — a function-pointer type mismatch at the
  `isotp_process_rx_frame()` call site. CI's pinned `gcc-arm-none-eabi`
  (~10.3.1) only warned; a real `arm-none-eabi-gcc` 14.2.1 cross-compile
  rejects it outright with `-Wincompatible-pointer-types`, which is how this
  was found — verifying #84's FreeRTOS fix stopped a full link one object
  short. Widened the parameter to `uint32_t` to match the typedef exactly;
  `s_poll_req_buf.length` (`uint16_t`) is unaffected — the existing
  `UDS_MAX_PAYLOAD_LEN` (4095) bounds check already rejects anything that
  wouldn't fit before the narrowing assignment, now made explicit. Verified
  with a full real cross-compile + link of both FreeRTOS examples that use
  this file (`basic_ecu_freertos`, `safeboot_freertos_ecu`) — both now reach
  a complete `.elf`, and the fixed function compiles with zero warnings
  even under `-Wconversion -Wsign-conversion`, stricter than this build
  actually enforces.

- **All 12 example ECUs regenerated from the current codegen template,
  closing long-standing drift.** (EDS-toolchain#50) Two of the four
  examples added at "Initial public release" — `ardep_ecu`, `bms_ecu`,
  `motor_controller_ecu`, `sensor_ecu_freertos` — carried committed
  `generated/` output that predated two real template fixes made months
  earlier and never propagated: an ISO 26262 citation correction
  (`§9.4.3` → `:2018 §7.4.12`, present in the other 8 examples already)
  and `uds_comm_control_init()` Step 5.8, without which every SID 0x28
  (CommunicationControl) and 0x85 (ControlDTCSetting) request on those 4
  ECUs returned NRC 0x22 (`conditionsNotCorrect`) — a real functional
  bug, not just stale documentation. Also picked up `UDS_STACK_VERSION`
  catching up from a stale `1.0.0`/`1.6.0` to the current `1.7.0` on the
  same 4 examples (the ECU's own version, e.g. `ARDEP_IOController
  v1.0.0`, is unaffected — that's a separate field). The other 8
  examples only picked up the ISO citation fix (they already had
  CommunicationControl). Regenerated with the license-check bypass
  (`XALOQI_LICENSE_SKIP=1`) and diffed every file in every example
  against what was committed before touching anything — confirmed the
  only differences anywhere are the two fixes above, the expected
  per-generation timestamp, and the version bump; no DID/routine/safety
  wrapper logic changed for any example. None of the 4 affected examples
  are built by any CI job today (only `basic_ecu`, `basic_ecu_doip`,
  `basic_ecu_freertos`, and `safeboot_freertos_ecu` are) — verified
  correctness with a full host-side link of each against the real stack
  instead (zero undefined references besides the expected missing
  `main()`, which these init-sequence files don't define).

- **`uds_safety_reset_counters()` now clears `platform_violations`.** (#86)
  `platform_violations` was added to `uds_safety_ctx_t` by the `[HIGH-2]` fix
  after `uds_safety_reset_counters()` was already written, and was never
  wired into it — every other counter (`null_check_violations`,
  `session_check_violations`, `security_check_violations`,
  `bounds_check_violations`, `total_checks_performed`,
  `last_violation_code`) was reset, but `platform_violations` survived the
  call. `uds_safety_init()` already zeroed it correctly; only the
  test-harness-only reset path was affected — this function must not be
  called in production firmware. `tests/unit_runnable/test_uds_safety.c`
  gained a regression test, and `tests/unit_runnable/test_trng_fail_closed.c`
  no longer needs to work around the bug with delta-based counter
  assertions.

- **30 dormant unit test cases are now actually executed.** (#87)
  `ZTEST(suite, name)` cases in `tests/unit_runnable/test_phase5_security_algo.c`
  (28 cases) and `tests/unit_runnable/test_uds_security.c` (2 cases) compiled
  successfully but were never registered with a matching `RUN_TEST(...)` call
  in their module's `run_all_tests()`, so they silently never ran — the module
  still reported PASS. All 30 are now wired in.
  While fixing this, `tc031_seed_embeds_security_level` was found to assert a
  contract the implementation had deliberately abandoned: that
  `uds_security_algo_generate_seed()` embeds `security_level` at
  `UDS_ALGO_SEED_LEVEL_OFFSET`. It does not — domain separation is via a
  distinct AES key per level (see the `[P1-SEC]` comment in
  `core/uds_security_algo.c`). The case is rewritten as
  `tc031_seed_does_not_encode_security_level`, asserting the current contract:
  the byte at `UDS_ALGO_SEED_LEVEL_OFFSET` is identical across security levels
  at the same sequence-counter value and is fully explained by the sequence
  counter, not by `security_level`.

### Fixed — CI / build system

- **`tests/CMakeLists.txt` (the CTest build path) now actually configures,
  builds, and passes — and is CI-enforced.** (#88) Previously broken at three
  independent levels, none of which CI caught because CI only ran
  `bash build_tests.sh` and never invoked CMake:
  - Configure failed outright: `add_executable()` pointed generated sources
    at `<repo-root>/generated/`, which does not exist. Generated sources live
    under `examples/basic_ecu/generated/`, same as `build_tests.sh`.
  - Every target then failed `core/uds_types.h`'s `_Static_assert` on
    `uds_msg_buf_t` size: the compile definitions `build_tests.sh` passes
    (`UNIT_TEST`, `NVM_STORE_HOST_MOCK`, `ISOTP_ENABLE_CAN_FD`,
    `ISOTP_TX_PADDING`, `EDS_MSG_BUF_MAX_STACK_BYTES=8192`) were missing from
    the CMake path entirely.
  - Each `add_diag_test()` call carried its own hand-maintained, drifted
    `SOURCES` list instead of linking the full stack, so targets that did
    link failed with undefined-reference errors the moment one dependency
    was added.

  Fixed by introducing a single `DIAG_STACK_SRCS` list that mirrors
  `build_tests.sh`'s `STACK_SRCS` array file-for-file and is linked into
  every test executable, pointing generated-source references at
  `examples/basic_ecu/generated/`, and adding the missing compile
  definitions directory-wide. Also added the three targets that existed in
  `build_tests.sh`'s `TESTS` array but had no CMake equivalent
  (`test_service_0x2F`, `test_service_0x35`, `test_service_0x23_0x3D`),
  bringing the CMake path to parity: 43 modules, matching `build_tests.sh`.

  A new CI job, `"CMake/CTest Build (parity with build_tests.sh)"`, runs
  `cmake -S tests -B build && cmake --build build -j4 && ctest --test-dir
  build --output-on-failure` on every PR so this path cannot silently
  diverge from `build_tests.sh` again without CI going red.

### Added

- **CI coverage for the 7 example ECUs that had none.** (#98) Only
  `basic_ecu`, `basic_ecu_doip`, `basic_ecu_freertos`, and
  `safeboot_freertos_ecu` were ever built or checked by any CI job —
  `ardep_ecu`, `bms_ecu`, `motor_controller_ecu`,
  `robot_joint_controller_ecu`, `safeboot_ecu`, `sensor_ecu`, and
  `sensor_ecu_freertos` had zero CI signal. This is exactly how the O-27
  drift (a missing `uds_comm_control_init()` on 4 of these 7, causing
  every SID 0x28/0x85 request to return NRC 0x22) went unnoticed for
  months. Added 7 new jobs — `example-ardep`, `example-bms`,
  `example-motor`, `example-sensor`, `example-sensor-frtos`,
  `example-robot`, `example-safeboot` — ported from the equivalent,
  already-working jobs in the private EDS-toolchain repo's own CI and
  adapted for this repo's checkout layout. Deliberately does not add a
  `west build`/Zephyr SDK cross-compile per example — that would
  duplicate what `zephyr-native`/`zephyr-stm32`/`freertos-qemu` already
  prove for `basic_ecu`, at real toolchain-install cost, for a class of
  bug (missing an init call, config/header drift) that YAML validation
  plus generated-file assertions catch just as well. Also adds one
  assertion the source EDS-toolchain jobs don't have: a direct check for
  `uds_comm_control_init()` in each example's generated `uds_init.c` —
  the exact marker whose absence was O-27, verified to actually catch it
  (confirmed all 7 pass today, after O-27's fix).

- **Anti-drift guard for dormant unit tests.** (#87) `build_tests.sh` now
  fails the build if any `ZTEST(suite, name)` case in `tests/unit_runnable/*.c`
  has no matching `RUN_TEST(...)` call in that file's `run_all_tests()`,
  naming the exact case(s) and file(s). Prevents the class of bug fixed above
  from recurring silently.

### Documentation

- **Stale CI job-count comments corrected.** (#91) `.github/workflows/ci.yml`'s
  header comment said "8 jobs" and listed 8 by name — the actual count had
  grown to 14 and the list was missing 6 jobs entirely. `CONTRIBUTING.md` said
  "13 jobs" in one place and "10 CI jobs" in another, neither matching. All
  three unit-test-count mentions in `CONTRIBUTING.md` still said "42" (now
  43). Rather than replace one stale number with another that will drift the
  next time a job is added or split, the job-count references now point at
  `.github/workflows/ci.yml`'s `jobs:` block as the single authoritative
  list instead of hardcoding a count.

- **`uds_security_algo.h`'s ALGORITHM OVERVIEW comment corrected.** (#94) It
  described seed byte 6 as holding `security_level`, a layout the
  implementation no longer uses — domain separation is via a distinct AES
  key per level, not a seed byte, freeing the full 16-bit sequence counter
  across bytes 6-7. `UDS_ALGO_SEED_LEVEL_OFFSET` is noted as a
  byte-compatible alias for `UDS_ALGO_SEED_SEQ_HI_OFFSET`, not a distinct
  field — matching what `tests/unit_runnable/test_phase5_security_algo.c`'s
  `tc031` already tests (fixed in #93's PR, #92).

- `SECURITY.md` / `README.md`: state the SecurityAccess key *response*
  truncation (4 bytes; the seed stays 8 bytes) explicitly, and distinguish
  online-guess hardness (bounded by the 4-byte truncation, defended by the
  3-attempt NVM-persisted lockout) from key-derivation hardness (128-bit,
  via AES-128-CMAC). Closes the gap an external security review's 4/10
  rating was largely driven by — the public docs previously said only
  "AES-128-CMAC" with no mention of the truncation.

---

## [1.10.1] — 2026-08-27

### Fixed

- **`build_harness.sh` now explains itself on a community clone.** (#68, #70)
  The harness sources are a Professional-tier deliverable; running the script
  without them used to die with raw `cc1: fatal error: harness_main.c: No such
  file or directory`. It now exits early with a clear message pointing at the
  Professional ZIP, INSTALL.md Step 2, and `build_tests.sh` (which needs no
  commercial files).
- **codegen banner and SOVD `generatedBy` stamp said v1.7.0.** (#71)
  `__version__` bumped to 1.10.0, the SOVD stamp now derives from it, and a
  CI step asserts `__version__` matches the top entry of this file so the
  next release bump cannot miss it.

### Changed

- **Safety Manual reference updated to Rev 1.3.** (#75) INSTALL.md's tier
  description and document table pointed at the superseded Rev 1.1; the
  Professional ZIP has shipped Rev 1.3 since the 2026-07-07 rebuild.
- **codegen's "no templates" error now explains the license boundary.** (#77)
  Running `codegen.py` without the Developer/Professional templates used to
  fail with a bare "template directory not found." The error now states
  plainly that the runtime stack and example outputs are GPL and free to use,
  while the code generator requires a license — with a pointer to
  `COMMERCIAL_NOTICE.md`.
- **README and COMMERCIAL_NOTICE spell out the open-core boundary up front.**
  (#78) A new "what's free, what's licensed" section in the README, and a
  corrected COMMERCIAL_NOTICE (it previously referenced non-existent
  `docs/EDS_Safety_Manual_*` paths and undercounted the license tiers),
  so the free/paid line is explicit before a user hits it as an error.

---

## [1.10.0] — 2026-07-02 *(tag updated 2026-07-07 — see Fixed below)*

### Security

- **[P4-SEC-01] SecurityAccess: wrong-level key now counts as a failed
  attempt.** (#64, #65) `uds_security_send_key()` previously returned
  `REQUEST_OUT_OF_RANGE` immediately when the submitted key's security level
  did not match the pending seed level, without incrementing
  `failed_attempts` or clearing `seed_pending`. This allowed unbounded
  probing of level/sub-function pairings without ever tripping the lockout
  counter — an ASIL-B audit finding.

  Fix: on level mismatch the seed is consumed (`seed_pending = false`),
  `failed_attempts` is incremented, NVM persistence is called, and lockout
  is engaged if `max_attempts` is reached. The return code remains
  `REQUEST_OUT_OF_RANGE` so callers can distinguish a level mismatch from
  a wrong-key submission. Two regression tests added (TC-SEC-KEY-007,
  TC-SEC-KEY-008).

### Fixed

- **Committed symlinks broke the commercial ZIP install.** (#67, #69)
  `tools/templates`, `tools/testgen.py`, `tools/_license.py`, and `harness`
  were committed as symlinks into a sibling `EDS-toolchain` checkout. In every
  clone they dangled, and `unzip -o` per INSTALL.md Step 2 could not replace a
  dangling directory symlink — Developer customers never received the codegen
  templates, Professional customers never received the 68-test harness. The
  paths are now untracked and gitignored; INSTALL.md gained a migration note
  for clones made before 2026-07-06.
- **`build_harness.sh` missed 5 service files and `uds_periodic` in
  `STACK_SRCS`.** (#66) The harness now links the full v1.10.0 service set
  (0x23/0x3D, 0x2A, 0x2F, 0x35).

> **Tag note:** the `v1.10.0` tag was re-pointed on 2026-07-07 to include the
> three fixes above. If you fetched the tag before that date, run
> `git fetch --tags --force` and check out again.

### Added

- **Board support: NXP MR-CANHUBK3 (S32K344, Cortex-M7).**
  Adds `boards/mr_canhubk3/` with a Device Tree overlay and Kconfig fragment
  enabling EDS on the NXP S32K344 automotive SoC (and S32K312/S32K396 variants
  with minor clock adjustments). FlexCAN0 is configured at 500 kbit/s / 87.5%
  sample point using the on-board TJA1443 transceiver (PTA6/PTA7). Flash layout:
  IVT header (256 B, offset 0x0) + image-0 1792 KB (0x2000) + image-1 1792 KB
  (0x1C2000) + diag_nvs 472 KB / 59 × 8 KiB sectors (0x382000) = 4048 KB total.
  Application code starts at 0x402000 (after the S32K3 IVT region at 0x400000).
  A new `zephyr-nxp-s32k` CI job verifies compilation on every pull request.
  See `docs/INTEGRATION_GUIDE.md` §6.5 for the wiring reference and build
  command. (Closes #58)

- **SID 0x23 — ReadMemoryByAddress** (ISO 14229-1:2020 §14.9).
  Allows a tester to read directly from an ECU memory address without a DID
  or a full 0x35/0x36/0x37 upload transfer sequence.  Primary use cases:
  calibration constant inspection, configuration register readback, RAM variable
  monitoring during bench testing.

  - **`core/uds_services/service_0x23.c`** — handler: validates ALFID, parses
    `memoryAddress` + `memorySize` fields (big-endian, 1–4 bytes each), rejects
    requests that would overflow the response buffer, validates the address range
    against the new `readable` memory map flag (REQ-FLASH-003), calls `read_cb`,
    returns `[0x63, dataRecord...]`.  Session gate: Programming + Level 1 unlock
    (ACL table entry [13]).

  - **New `readable` flag in `uds_flash_region_t`** (`platform/uds_flash_ops.h`).
    Calibration ROM and read-only configuration areas can now be exposed for 0x23
    without being declared writable in the DFU map.  Existing designated-initialiser
    tables that omit `readable` default to `false` (no change in DFU behaviour).

  - **`uds_transfer_validate_readable_range()`** added to
    `core/uds_services/service_transfer_common.h` (mirrors
    `uds_transfer_validate_memory_range()` but checks `.readable`).

- **SID 0x3D — WriteMemoryByAddress** (ISO 14229-1:2020 §14.10).
  Allows a tester to write directly to an ECU memory address — calibration
  constant patching, post-production ECU configuration — without a full DFU cycle.

  - **`core/uds_services/service_0x3D.c`** — handler: same ALFID/address/size
    parsing as 0x23, validates the full data payload is present in the request,
    rejects if address+size is not in the writable memory map (REQ-FLASH-002),
    calls `write_cb`, echoes `[0x7D, ALFID, memoryAddress, memorySize]`.
    Session gate: Programming + Level 1 unlock (ACL table entry [14]).

  - **ASIL-B safety note**: `uds_transfer_validate_memory_range()` is the sole
    gate between the tester and arbitrary flash writes.  The check is mandatory
    and not conditional on configuration.

- **`uds_transfer_parse_alfid()`** extracted to `service_transfer_common.h`
  (static inline).  `service_0x34.c` and `service_0x35.c` refactored to use it,
  eliminating ~12 lines of duplicated mask/shift/validation logic.

- **39 new unit tests** (`tests/unit_runnable/test_service_0x23_0x3D.c`):
  20 for 0x23 (null ctx, all ALFID error paths, range validation, readable vs.
  writable region discrimination, read_cb failure, response format) and 19 for 0x3D
  (same coverage plus data-payload length validation, write_cb data verification,
  writable vs. readable region discrimination, response echo correctness).

- Platform `readable = true` added to `platform/zephyr/harness_flash_mock.c`
  and `platform/freertos/freertos_flash_ops.c` existing flash region tables.

- MISRA deviation log updated (DEV-MEM-01; DEV-MULT-01 and DEV-CONV-01 file
  lists extended) — `EDS-Safety/MISRA_DEVIATION_LOG.md` revision 1.2.

- Closes [#53](https://github.com/Xaloqi/EDS/issues/53).

### Fixed

- `CMakeLists.txt`: `core/uds_services/service_0x35.c` was missing from the
  `DIAG_CORE_SOURCES` list (SID 0x35 was registered and working via the harness
  build but not included in the primary CMake target).  Added alongside 0x23 and
  0x3D.

- **SID 0x36 / 0x37 — wrong NRC on sequence error (BUG-01).**
  `service_0x36.c` and `service_0x37.c` both returned
  `UDS_STATUS_ERR_SERVICE_NOT_SUPPORTED_IN_SESSION` when no transfer was active,
  which `srv_status_to_nrc()` maps to NRC 0x7F
  (serviceNotSupportedInActiveSession). ISO 14229-1 §14.4.2 requires NRC 0x24
  (requestSequenceError) in this case. Fixed by returning
  `UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE`, which maps to NRC 0x24 per the existing
  table in `uds_server.c`. Unit tests TC-0x36-003 and TC-0x37-003 updated to
  assert the correct status code.

### Changed

- **Version constants synced to v1.9.0** — four files were left at v1.7.0 after
  the v1.9.0 release: `core/uds_types.h` (version macros + string),
  `CMakeLists.txt` (`project(VERSION ...)`), `INSTALL.md` (header, git tag, and
  zip filenames), `core/uds_safety.h` (header comment). All updated to v1.9.0.

---
## [1.9.0] — 2026-06-26

### Added

- **SID 0x2A — ReadDataByPeriodicIdentifier** (ISO 14229-1 §11.5).
  The ECU now pushes DID data autonomously at tester-configured rates without
  waiting for repeated requests. One-time subscription from the tester; the ECU
  streams `[0x6A, periodicId, dataRecord...]` frames until session returns to
  Default or the tester sends `transmissionMode = stopSending (0x04)`.

  - **New module `core/uds_periodic.h/.c`** — stateless tick-driven scheduler.
    Static subscription table `s_subs[UDS_PERIODIC_MAX_SUBSCRIPTIONS]` (default 8).
    Three push rates: `SLOW` (1000 ms), `MEDIUM` (100 ms), `FAST` (10 ms).
    `uds_periodic_tick_1ms()` advances all counters; `uds_periodic_pop_due()` returns
    at most one ready frame per call. No malloc/free anywhere.

  - **New `core/uds_services/service_0x2A.c`** — subscription handler.
    Validates `transmissionMode` (NRC 0x12 for 0x00/0x05+), looks up each
    `0xF2xx` DID via the 5-step safety chain, checks `DID_ACCESS_READ`, and
    registers or removes subscriptions. Positive response: `[0x6A]` (1 byte).
    `stopSending` is a no-op if the ID was not subscribed.

  - **Integration** — all 12 examples and `platform/freertos/freertos_platform_api.c`
    updated with `uds_periodic_tick_1ms()` + drain loop and session-change callback
    that calls `uds_periodic_cancel_all()` on return to Default session.
    DoIP-only examples (no ISO-TP transport) get `init` + session callback only.

  - **26 new unit tests** (`tests/unit_runnable/test_uds_periodic.c`,
    `tests/unit_runnable/test_service_0x2A.c`): scheduler lifecycle
    (TC-PERIODIC-001–014) and handler branches (TC-0x2A-001–012).

  - Closes [#48](https://github.com/Xaloqi/EDS/issues/48).

- **SID 0x35 RequestUpload** — ECU-to-tester data readback over the existing 0x36/0x37 transfer state machine. Symmetric counterpart to 0x34 RequestDownload. Supports calibration data readback, NVM log extraction, and flash image verification readout. Requires Programming session + Level 1 security unlock. `read_cb = NULL` is backward-compatible and returns NRC 0x22. Closes #46.

- `extras/wireshark/eds.lua`: Wireshark Lua dissector — UDS service decode (all 14 SIDs), full NRC table, ISO-TP PCI frame types, DoIP payload types (0x0005–0x0008, 0x8001–0x8003) — closes #44

- SID 0x2F InputOutputControlByIdentifier: actuator and I/O control for EOL and bench testing. `returnControlToECU` / `resetToDefault` / `freezeCurrentState` / `shortTermAdjustment` (CR-010) — closes #47

### Changed

- **`cmake/eds_service_sources.cmake`** (new file) — canonical list of all 17 UDS service handler source files. All 20 example `CMakeLists.txt` files (EDS + EDS-toolchain) now `include()` this list instead of enumerating service files individually. Adding a new SID requires one line here; no other `CMakeLists.txt` edits. See `CONTRIBUTING.md` — *Adding a new UDS service handler*.

---
## [1.8.3] — 2026-06-24

### Added

- **NXP FRDM-MCXN947 board support** (`boards/frdm_mcxn947/`).
  Adds `frdm_mcxn947.overlay` and `frdm_mcxn947.conf` so `examples/basic_ecu`
  builds and runs on the NXP MCX N947 (Cortex-M33, 150 MHz, FlexCAN0).
  Zephyr board target: `frdm_mcxn947/mcxn947/cpu0`.
  - FlexCAN0 (PIO1_10/PIO1_11) with `sample-point = <875>` (87.5%, CiA 601)
  - `can0` alias wired to `&flexcan0`; pinctrl from base board DTSI
  - NVS partition: last 256 KB of 2 MB internal flash (`diag_nvs`, 32 × 8 KB sectors)
  - Flash partition table rewritten (896 KB image-0 + 896 KB image-1 + 256 KB NVS)
  - Watchdog: WWDT0 (`nxp,lpc-wwdt`) already enabled in board DTS
  - Console: J-Link onboard via LPUART4 (flexcomm4_lpuart4, 115200 baud)
  - Stack protection: Cortex-M33 SPLIM via `BUILTIN_STACK_GUARD` (hardware, superior
    to software canaries; board defconfig `HW_STACK_PROTECTION=y` auto-selects it)
  - CI: new `zephyr-nxp` job compiles `basic_ecu` for this target on every PR



- **SID 0x19/0x0B — `reportDTCFaultDetectionCounter`** (ISO 14229-1 §11.3.11).
  Returns a 4-byte record `[dtcHB, dtcMB, dtcLB, faultDetectionCounter]` for each
  DTC where `testFailed == 0` and `fault_detection_counter < 0xFF`. No
  `DTCStatusAvailabilityMask` byte in the response (per-spec format differs from
  0x01/0x02/0x0A). Empty list response (2-byte header) is valid and returned when no
  DTCs qualify.

- **SID 0x19/0x19 — `reportDTCWithPermanentStatus`** (ISO 14229-1 §11.3.25).
  Returns `[0x59, 0x19, availabilityMask, {dtcHB, dtcMB, dtcLB, statusByte}…]` for
  each DTC marked permanent. Permanent DTCs are not cleared by SID 0x14 — only by
  the application via `dtc_database_set_permanent(dtc_code, false)` after a
  successful drive-cycle healing sequence.

- **`dtc_entry_t` — two new fields** (`config/dtc_database.h`):
  - `uint8_t fault_detection_counter` — debounce counter managed by the application
    via `dtc_database_set_fault_counter(dtc_code, counter)`. Range 0x00–0xFE;
    0xFF is reserved (confirmed, excluded from 0x0B response). Initialised to 0x00.
  - `bool is_permanent` — managed via `dtc_database_set_permanent(dtc_code, bool)`.
    When true, SID 0x14 preserves this DTC's status byte. Initialised to false.

- **Three new `dtc_database` API functions** (`config/dtc_database.h`):
  - `dtc_database_set_fault_counter(dtc_code, counter)` — set debounce counter.
  - `dtc_database_set_permanent(dtc_code, permanent)` — mark/unmark permanent.
  - `dtc_database_clear_non_permanent()` — clear status bytes for all non-permanent
    DTCs (the production path for SID 0x14).

- **11 new unit tests** (TC-0x19-026 through TC-036) covering both sub-functions,
  the no-availability-mask format of 0x0B, the 0xFF counter exclusion rule, and the
  0x14 ↔ permanent DTC interaction.

### Changed

- **SID 0x14 now calls `dtc_database_clear_non_permanent()`** instead of
  `dtc_database_clear_all()`. Behaviour is identical when no DTCs are permanent.
  `dtc_database_clear_all()` is retained unchanged (used by test resets).

- **`dtc_database_register()`** initialises `fault_detection_counter = 0x00` and
  `is_permanent = false` for every new entry — no YAML or codegen change required.

### Fixed

- **`uds_comm_control_init()` never called in generated init sequence** — all
  `0x28` (CommunicationControl) and `0x85` (ControlDTCSetting) requests returned
  NRC 0x22 (conditionsNotCorrect) in every generated build since launch. Root cause:
  `uds_comm_control.c` gates on `s_initialized`; `uds_comm_control_init()` was only
  called in unit tests (`test_service_0x28.c`, `test_service_0x85.c`), masking the
  gap. Fix: added Step 5.8 to `uds_init.c.j2` — `uds_comm_control_init()` with NULL
  platform callbacks (state tracking works immediately; OEM integration comment
  explains how to wire real CAN-filter and DTC-gate callbacks). All 8 examples
  regenerated. Closes [#28](https://github.com/Xaloqi/EDS/issues/28).

- **`safeboot.platform: freertos` had no effect — wrong flash ops header generated**
  — `uds_init.c.j2` hardcoded `#include "zephyr_flash_ops.h"` and
  `zephyr_flash_ops_init()` in the safeboot block, ignoring the `safeboot_platform`
  context variable that `codegen.py` already passed correctly. Announced as working
  in v1.8.0 (CHANGELOG §`safeboot.platform` key) but any FreeRTOS safeboot build
  produced a compile error (`zephyr_flash_ops.h: No such file or directory`). Fix:
  template now uses `{{ safeboot_platform }}_flash_ops.h` and
  `{{ safeboot_platform }}_flash_ops_init()`. `safeboot_ecu` (Zephyr) and
  `safeboot_freertos_ecu` (FreeRTOS) both regenerated correctly.

---
## [1.8.2] — Bug fix (closes #37)

### Fixed
- All 8 example `on_isotp_rx_complete()` callbacks now handle `pending_reset_type`
  after dispatch: flush NVM, wait 50 ms for ISO-TP TX to reach the wire, then call
  `zephyr_port_ecu_reset()` / `eds_platform_ecu_reset()`. Previously the ECU sent the
  `0x11` positive response but never reset (closes #37).

---
## [1.8.1] — Bug fixes (closes #34, #35)

### Fixed

- **`platform/nvm_store.h` — header relocated to platform-neutral directory**
  (`platform/zephyr/nvm_store.h` → `platform/nvm_store.h`, closes [#34](https://github.com/Xaloqi/EDS/issues/34)).
  `nvm_store.h` is a shared interface used by both the Zephyr and FreeRTOS
  backends. Placing it inside `platform/zephyr/` caused build failures when
  integrating `freertos_nvm.c` into a custom build system without the provided
  `CMakeLists.txt`. The file already documented its intended location
  (`FILE: platform/nvm_store.h`) — it is now there. Removes the `platform/zephyr`
  workaround include from all three FreeRTOS example `CMakeLists.txt` files.

- **`campaigns/safeboot_freertos_dfu.yaml` — OTA campaign expanded to full
  ISO 14229 production sequence** (8 steps → 15 steps, closes [#35](https://github.com/Xaloqi/EDS/issues/35)).
  Previous campaign omitted `CommunicationControl` (0x28) and `ControlDTCSetting`
  (0x85) — both required by OEM production toolchains (BMW, VAG). Added:
  - Step 4: `0x28 0x03` disableRxAndTx before download
  - Step 5: `0x85 0x02` DTCSettingOff before download
  - Steps 13–15 (post-reset): extended session → `0x85 0x01` DTCSettingOn → `0x28 0x00` enableRxAndTx
  Both services have always been fully implemented in the EDS UDS stack.

---
## [1.8.0] — FreeRTOS OTA DFU example (closes #28)

### Added

- **`examples/safeboot_freertos_ecu/`** — FreeRTOS UDS OTA DFU example on
  STM32H743ZI. FreeRTOS companion to `examples/safeboot_ecu/` (Zephyr + MCUboot).
  Demonstrates the complete 0x34 / 0x36×N / 0x37 / 0x11 firmware download pipeline
  without MCUboot dependency:

  | Layer | File |
  |---|---|
  | Flash HAL | `platform/freertos/freertos_flash_ops.c` |
  | Flash interface | `platform/freertos/freertos_flash_ops.h` |
  | FreeRTOS main | `examples/safeboot_freertos_ecu/src/main.c` |
  | TestLab campaign | `examples/safeboot_freertos_ecu/campaigns/safeboot_freertos_dfu.yaml` |

  Flash layout on STM32H743ZI (2 MB dual-bank):

  | Region | Address | Size | Purpose |
  |---|---|---|---|
  | Bank 1 | 0x08000000 | 1 MB | Running application |
  | Bank 2 — OTA | 0x08100000 | 896 KB | OTA staging area |
  | Bank 2 — NVM | 0x081E0000 | 128 KB | UDS NVM (reserved) |

- **`platform/freertos/freertos_flash_ops.h/.c`** — STM32H743ZI dual-bank flash
  ops implementing `uds_flash_ops_t` (erase / write / verify).
  - Real hardware: STM32H743 HAL (`HAL_FLASHEx_Erase` / `HAL_FLASH_Program`)
    activated when `STM32H7xx` is defined.
  - CI / QEMU: RAM stub activated automatically when `STM32H7xx` is not defined.
    Compile succeeds, CRC verification works, writes are not persistent.
  - Flash driver design based on dual-bank driver contributed by chenyurong22
    (Siemens) in [#28](https://github.com/Xaloqi/EDS/issues/28). Thank you.

- **New `diagnostics_config.yaml` key**: `safeboot.platform: freertos` causes
  codegen to generate `freertos_flash_ops_init()` at Step 5.7 of `uds_init.c`
  instead of `zephyr_flash_ops_init()`.

- **New routine RID 0xFF01 — `VerifyOTASlotIntegrity`** (replaces Zephyr-specific
  `VerifyBootloaderIntegrity` in the FreeRTOS example): reads the first 8 bytes of
  Bank 2, validates that a valid ARM Cortex-M7 vector table is present (stack pointer
  in SRAM range, Reset_Handler with Thumb bit set).

- **CI job `freertos-safeboot`** — compile-only build of `safeboot_freertos_ecu/`
  against QEMU Cortex-M4 with RAM stub flash. No STM32 HAL required in CI.

### Note on bank swap

This example writes a new image to Bank 2 and verifies CRC via 0x37.
The boot-time bank switch (Bank 2 → Bank 1) is the customer's bootloader
responsibility. The EDS **Developer tier** adds the A/B swap state machine
with metadata sector, boot flag, and N-boot rollback counter.

Reported by chenyurong22 (Siemens) in [#28](https://github.com/Xaloqi/EDS/issues/28).

---
## [1.7.4] — ISO-TP TX frame padding (closes #29)

### Added

- **`ISOTP_TX_PADDING` — configurable TX frame padding** (ISO 15765-2 Annex B).
  Opt-in compile-time flag (default off — zero behaviour change for existing
  integrations). When enabled, unused bytes in all transmitted frames are
  filled with `ISOTP_TX_PADDING_BYTE` (default `0xCC`) and DLC is extended:

  | Frame | Padding off | Padding on |
  |---|---|---|
  | Classic CAN SF | DLC = length+1 | DLC = 8, tail = 0xCC |
  | CAN FD SF | DLC = length+2 | DLC = next valid FD DLC |
  | Classic CAN FF | DLC = 8 (unchanged) | DLC = 8 (already full) |
  | CAN FD FF escape | DLC = 6+data | DLC = next valid FD DLC |
  | Classic CAN CF | DLC = bytes+1 | DLC = 8, tail = 0xCC |
  | FC | DLC = 3 | DLC = 8, bytes [3..7] = 0xCC |

  Enable in Zephyr: `CONFIG_ISOTP_TX_PADDING=y`.
  Enable in FreeRTOS / bare-metal: `-DISOTP_TX_PADDING=1`.
  See [docs/ISOTP_PADDING.md](docs/ISOTP_PADDING.md) for full reference.

- **6 new unit tests** in `test_isotp_padding` suite, all passing with
  `ISOTP_TX_PADDING=1` and `ISOTP_ENABLE_CAN_FD=1`.

- `ISOTP_TX_PADDING` and `ISOTP_TX_PADDING_BYTE` added to root `Kconfig`.

- **`sbom.json`** — CycloneDX 1.4 Software Bill of Materials at repo root.
  Lists all runtime and test dependencies (Zephyr 3.7.0, FreeRTOS Kernel,
  LwIP 2.2.0, Unity test framework) with SPDX license identifiers and PURLs.

- **DoIP feature matrix** — `docs/ARCHITECTURE.md` §6.2 now contains a
  precise 18-row ISO 13400-2:2019 feature matrix with payload type codes,
  implemented/not-implemented status, and standard clause references.

- **AI-assisted development policy** — `CONTRIBUTING.md` now documents how
  Claude Code tooling is used, human review gates, CI requirements, and the
  8 safety-critical files requiring explicit sign-off. Maintainer
  responsibility statement added. DCO sign-off added to PR checklist.

Reported by chenyurong22 in [#29](https://github.com/Xaloqi/EDS/issues/29).

---
## [1.7.3] — OTA bootloader example for nucleo_h743zi

### Added — safeboot_ecu: complete UDS DFU + MCUboot pipeline on Zephyr

Closes [#24](https://github.com/Xaloqi/EDS/issues/24). The `safeboot_ecu`
example now ships as a complete, runnable OTA update reference for the
STM32H743ZI (Nucleo-H743ZI2).

The protocol side (service handlers 0x34/0x36/0x37, `zephyr_flash_ops.c`,
transfer context, generated `uds_init.c` with `zephyr_flash_ops_init()`) was
already complete since v1.7.0. This release completes the application layer
so the example compiles and runs end-to-end.

| File | Change |
|---|---|
| `src/main.c` | MCUboot image confirmation via `boot_is_img_confirmed()` / `boot_write_img_confirmed()` on first post-swap boot; non-fatal if it fails (MCUboot rollback is the correct safety net) |
| `boards/nucleo_h743zi/nucleo_h743zi.conf` | `CONFIG_BOOTLOADER_MCUBOOT=y` + `CONFIG_MCUBOOT_IMG_MANAGER=y` (required for MCUboot image manager API) |
| `generated/did_handlers.c` | All 5 DID backing stores filled: VIN `XALQ1EDS00SFBT001`, ECU serial `SFB00001`, app SW ident `v1.0.0`, active session `0x01`, supplier `XALOQI    ` |
| `generated/routine_handlers.c` | `0xFF00 CheckProgrammingPreconditions` (PASS + result cache); `0xFF01 VerifyBootloaderIntegrity` (reads `image_0`, checks MCUboot magic `0x96f3b83d`, returns 2-byte status + sub-code) |
| `README.md` | Full guide: hardware wiring (FDCAN1 PD0/PD1 + TJA1051), flash layout, build/sign/flash, TestLab campaign YAML, manual UDS byte sequence, post-DFU DID check, ASIL-B properties |

Reported in: https://github.com/Xaloqi/EDS/issues/24

---
## [1.7.2] — CAN FD platform HAL + strict session gate

### Added — CAN FD HAL for Zephyr and FreeRTOS

Completes the CAN FD story started in v1.7.1. The ISO-TP transport layer
already handled FD frames correctly; this release wires the platform HALs
so FD frames flow through on real hardware.

All changes are guarded by `ISOTP_ENABLE_CAN_FD` — Classic CAN builds
(the default) are byte-for-byte identical: `eds_can_frame_t` stays 8 bytes,
no FD code is compiled in.

| File | Change |
|------|--------|
| `platform/platform_api.h` | `EDS_CAN_FRAME_MAX_DLEN` (8 Classic / 64 FD); `eds_can_frame_t.data[]` uses it; `is_fd` field added under `#if ISOTP_ENABLE_CAN_FD` |
| `platform/zephyr/zephyr_can.c` | TX: sets `CAN_FRAME_FDF` + `can_bytes_to_dlc()`; RX: propagates `CAN_FRAME_FDF → is_fd` + `can_dlc_to_bytes()`; init: `CAN_MODE_FD` when FD enabled |
| `platform/freertos/freertos_can.c` | TX: raises DLC limit to 64; passes `is_fd` to customer send callback; RX: propagates `is_fd` instead of hardcoding `false` |

**Zephyr integration:** add `CONFIG_CAN_FD_MODE=y` to Kconfig and compile with `-DISOTP_ENABLE_CAN_FD=1`.

Reported in: https://github.com/Xaloqi/EDS/issues/16

### Added — Strict programming session gate

OEM diagnostic toolchains (BMW, VAG) require the tester to enter **Extended
Diagnostic Session before requesting Programming Session** — a direct
Default → Programming jump is rejected. This policy is now configurable
at runtime without touching codegen or YAML.

ISO 14229-1 §7.4.2.3 does not normatively prohibit Default→Programming,
so the **default remains permissive** — zero behaviour change for existing
integrations.

New API in `core/uds_session.h`:

```c
uds_status_t uds_session_set_strict_programming(
    uds_session_ctx_t *ctx,
    bool               strict);
```

Call after `uds_session_init()` / `uds_generated_init()`:

```c
uds_session_set_strict_programming(&session_ctx, true);
/* Now: Default → Programming → UDS_STATUS_ERR_SESSION_TRANSITION  */
/* But: Default → Extended → Programming → UDS_STATUS_OK           */
```

New field `bool strict_programming` in `uds_session_ctx_t` (zero-initialised
by `uds_session_init()` → default permissive, no struct-size regression for
callers that zero-init).

4 new unit tests in `ZTEST_SUITE(test_uds_session_strict)`.

Reported in: https://github.com/Xaloqi/EDS/issues/22, https://github.com/Xaloqi/EDS/issues/23

### Fixed — cosmetic: confusing `} else\n#endif\n{` pattern in `isotp_transmit`

Replaced with an early `return UDS_STATUS_OK` in the FD branch. No logic
change; 37/37 unit tests unchanged. Reporter mistook the construct for a
missing brace.

Reported in: https://github.com/Xaloqi/EDS/issues/18

---
## [1.7.1] — CAN FD ISO-TP support (ISO 15765-2 §9.8)

### Added — CAN FD extensions to ISO-TP layer

Four missing CAN FD paths from ISO 15765-2 §9.8, implemented in the GPL runtime.
All paths are gated behind `isotp_cfg_t.use_fd = true` — existing Classic CAN
configurations are unaffected (zero-initialised struct keeps `use_fd = false`).

**API change**: `isotp_rx_complete_cb` length parameter and `isotp_transmit` length
parameter widened from `uint16_t` to `uint32_t` for consistency with FD escape
sequence ff_dl (32-bit). Internal state fields `rx_expected_len`, `rx_received_len`,
`tx_total_len`, `tx_sent_len` also widened to `uint32_t`.

| Gap | Frame type | Spec reference | Status |
|-----|------------|----------------|--------|
| SF RX escape  | `frame->is_fd && data[0]==0x00` → read `data[1]` as SF_DL (1–62 bytes) | §9.8.2 | Fixed |
| FF RX escape  | `ff_dl==0` on FD frame → parse bytes 2–5 as 32-bit big-endian FF_DL | §9.8.3 | Fixed |
| SF TX escape  | `use_fd && length ≤ 62` → emit `data[0]=0x00, data[1]=length, is_fd=true` | §9.8.2 | Fixed |
| FF TX escape  | `use_fd && length > 4095` → emit `data[0..1]=0x10 0x00`, bytes 2–5 = 32-bit FF_DL | §9.8.3 | Fixed |

New constants in `transport/isotp.h`:
- `ISOTP_ENABLE_CAN_FD (0)` — compile-time opt-in; set to 1 to enable FD paths. Default 0: Classic CAN only, no FD code in the binary.
- `ISOTP_FD_SF_MAX_PAYLOAD_LEN (62U)` — max SF payload on CAN FD (only defined when `ISOTP_ENABLE_CAN_FD=1`)
- `ISOTP_RX_BUF_LEN` — overridable compile-time RX buffer size (default: `UDS_MAX_PAYLOAD_LEN`)

Added `bool use_fd` to both `isotp_cfg_t` and `isotp_ctx_t`. The Zephyr and FreeRTOS
platform HAL bindings still target Classic CAN only; users enabling `use_fd=true`
must supply a CAN FD-capable platform binding (tracked as a follow-up).

### Added — 8 CAN FD unit tests

New `ZTEST_SUITE(test_isotp_canfd)` in `tests/unit_runnable/test_isotp.c`:

| Test | What it covers |
|------|---------------|
| `test_fd_sf_rx_10_bytes` | FD SF 10-byte payload RX |
| `test_fd_sf_rx_62_bytes` | FD SF max 62-byte payload RX |
| `test_fd_sf_rx_zero_dl` | SF_DL=0 → `UDS_STATUS_ERR_TP_FRAME_INVALID` |
| `test_fd_sf_tx_10_bytes` | FD SF TX: byte 0=0x00, byte 1=10, `is_fd=true` |
| `test_fd_ff_escape_rx_fits` | FF escape RX (ff_dl=100): RX_WAIT_CF + FC CTS sent |
| `test_fd_ff_escape_rx_overflow` | FF escape RX (ff_dl=5000 > buffer) → FC OVFLW |
| `test_fd_ff_escape_classic_can_rejected` | FF_DL=0 on Classic CAN → FRAME_INVALID |
| `test_fd_ff_escape_tx` | FF escape TX (ff_dl=5000): bytes 0–5 encoding verified |

### Changed — example callbacks

All 7 example `on_isotp_rx_complete` callbacks updated:
`uint16_t length` → `uint32_t length`; overflow guard updated from `(uint16_t)` to
`(uint32_t)UDS_MAX_PAYLOAD_LEN`. Affects `basic_ecu`, `bms_ecu`, `sensor_ecu`,
`sensor_ecu_freertos`, `ardep_ecu`, `robot_joint_controller_ecu`, `safeboot_ecu`.

Reported in: https://github.com/Xaloqi/EDS/issues/14

---
## [1.7.0] — Robustness Campaign + SOVD Bridge

### Fixed — Protocol compliance: suppress-response bit (ISO 14229-1 §7.5.3)

Four UDS services in the generated inline simulator were returning positive
responses instead of `None` when the suppress-response bit (sub-function byte
bit 7 = `0x80`) was set by the tester.

| SID  | Service            | Bug description                                              |
|------|--------------------|--------------------------------------------------------------|
| 0x11 | ECUReset           | Returned `b'\x51\xNN'` instead of `None`                    |
| 0x28 | CommunicationControl | Returned `b'\x68\xNN'` instead of `None`                  |
| 0x31 | RoutineControl     | Also masked sub_fn incorrectly (`pdu[1]` not `pdu[1] & 0x7F`), causing NRC 0x12 on valid suppress-response requests |
| 0x85 | ControlDTCSetting  | Returned `b'\xC5\xNN'` instead of `None`                    |

Fix applied to all 11 ECU `generated/tests/conftest.py` files and to the
Jinja2 template (`tools/templates/conftest.py.j2`) that generates them:

- `examples/basic_ecu/generated/tests/conftest.py`
- `examples/basic_ecu_doip/generated/tests/conftest.py`
- `examples/basic_ecu_doip_freertos/generated/tests/conftest.py`
- `examples/basic_ecu_freertos/generated/tests/conftest.py`
- `examples/bms_ecu/generated/tests/conftest.py`
- `examples/motor_controller_ecu/generated/tests/conftest.py`
- `examples/ardep_ecu/generated/tests/conftest.py`
- `examples/robot_joint_controller_ecu/generated/tests/conftest.py`
- `examples/safeboot_ecu/generated/tests/conftest.py`
- `examples/sensor_ecu/generated/tests/conftest.py`
- `examples/sensor_ecu_freertos/generated/tests/conftest.py`

### Added — 439-test robustness campaign (Phases A–L)

Complete protocol conformance and simulator fidelity campaign across 12 phases.
All phases run in `--can-interface=simulator` mode — no hardware required.
Total: **439 tests** in `examples/basic_ecu/generated/tests/`.

| Phase | File                              | Tests | What it validates |
|-------|-----------------------------------|-------|-------------------|
| A     | `test_robustness_A_codegen.py`    | 22    | Generated file presence, C marker correctness, test file presence, GCC syntax |
| B     | `test_robustness_B_protocol.py`   | 42    | Session transitions, TesterPresent, ECUReset, all 14 service NRCs |
| C     | `test_robustness_C_security.py`   | 21    | CMAC SecurityAccess unlock/lockout, replay, all session levels |
| D     | `test_robustness_D_customer_journey.py` | 30 | Full customer workflow (fresh YAML → codegen → pytest), all 11 ECU examples |
| E     | `test_robustness_E_data_integrity.py` | 35 | DID read/write data integrity, DTC lifecycle, session isolation |
| F     | `test_robustness_F_codegen_limits.py` | 54 | Max DID/DTC/routine counts, GCC syntax gate for all 11 ECU C files |
| G     | `test_robustness_G_resilience.py` | 47    | Malformed PDU handling, CMAC end-to-end, suppress-response bit (all 6 services), YAML ↔ simulator metadata consistency |
| H     | `test_robustness_H_protocol_precision.py` | 41 | DSC timing byte precision (P2=25ms=0x0019, P2\*=5000ms=0x1388), multi-DID RDBI batching, DTC record format (3-byte code + 1-byte status), routine lifecycle |
| I     | `test_robustness_I_nrc_wdbi_sa.py` | 34   | NRC format/SID echo for every service, WDBI check ordering (session→security→length), SecurityAccess level isolation (lockout, mismatch, independent state) |
| J     | `test_robustness_J_sovd_cda.py`    | 43   | SOVD CDA semantic fidelity: top-level structure, DID/DTC/routine counts and field values, hex normalisation, semantic session names, DoIP fields present/absent, idempotency |
| K     | `test_robustness_K_error_quality.py` | 35 | Codegen error message quality: every bad YAML exits non-zero with an actionable keyword (field name, hex value, or standard reference) in stderr |
| L     | `test_robustness_L_codegen_output_fidelity.py` | 35 | Codegen output fidelity: generated C files contain correct DID decimal IDs, data lengths, access flags, timing constants, DTC severity bytes, and routine support flags |

**Phase G** (`test_robustness_G_resilience.py`, 47 tests):
- `TestMalformedPDUResilience` (13): empty PDU → NRC 0x13, unknown SID → NRC 0x11,
  truncated PDU per service, 256-SID fuzz
- `TestEndToEndCMACFlow` (11): requestSeed → CMAC → sendKey round-trip, wrong key →
  NRC 0x35, 3-failure lockout → NRC 0x36, seed randomness, L1+L2 independent
- `TestSuppressResponseBit` (11): all 6 services with sub-function, verifies `None`
  response when bit 7 set (exposed the 4 compliance bugs above)
- `TestYAMLSimulatorConsistency` (12): parse `diagnostics_config.yaml` and verify
  `_dids_meta` and `_routines_meta` in the inline simulator match exactly

**Phase H** (`test_robustness_H_protocol_precision.py`, 41 tests):
- `TestDSCTimingPrecision` (8): P2/P2\* big-endian byte values exact across all
  3 session types; re-entry timing unchanged
- `TestMultiDIDReadByIdentifier` (11): 2/3/4/5 DID batch read, echo order, NRC on
  unknown DID in batch, WDBI→RDBI round-trip, session-gated DID
- `TestReadDTCPrecision` (11): sub 0x01 layout (6 bytes, count field), sub 0x02
  4-byte record format, DTC code byte order (`0xC00100` → `[0xC0, 0x01, 0x00]`)
- `TestRoutineControlLifecycle` (11): stop-before-start → NRC 0x22,
  results-before-start → NRC 0x22, security-gated, programming session, re-start

**Phase I** (`test_robustness_I_nrc_wdbi_sa.py`, 34 tests):
- `TestNRCFormatAndSIDEcho` (13): for every service, NRC response is exactly 3 bytes
  `[0x7F, requestSID, NRC_code]` — verifies SID echo and length (ISO 14229-1 §7.5.2)
- `TestWDBICompleteness` (12): correct WDBI succeeds, 1-byte short/long/zero → NRC 0x13,
  read-only DID → NRC 0x31, unknown DID → NRC 0x31; check ordering: session gate fires
  before security gate, security gate fires before length gate
- `TestSecurityAccessProtocolEdges` (9): level mismatch (seed L1, key L2) → NRC 0x24,
  pending seed cleared after successful unlock, 1 wrong key then correct unlocks,
  L1 lockout does not block L2, L1 unlock does not grant L2

**Phase J** (`test_robustness_J_sovd_cda.py`, 43 tests):
- `TestCDAStructure` (8): required top-level keys, sovdVersion=1.0.0, generatedBy mentions
  Xaloqi, generatedAt non-empty, ecuIdentification name/version match YAML, JSON round-trip
- `TestCDADIDFidelity` (10): count, hex-normalised IDs, names, dataLengthBytes, access
  lists, semantic minSession strings, None writeSecurityLevel for read-only DIDs,
  int writeSecurityLevel for read-write DIDs, readSecurityLevel match
- `TestCDADTCFidelity` (6): count, hex codes, descriptions, valid severity set, severity match
- `TestCDARoutineFidelity` (7): count, hex IDs, names, semantic sessions, securityLevel,
  supportedSubFunctions match YAML support list
- `TestCDATransportAndDoIP` (12): CAN → ISO-TP, no logicalAddress/port for CAN; DoIP →
  DoIP protocol, port=13400, logicalAddress=0xE400, sourceAddress present; transport=both →
  DoIP; 14 diagnosticServices each with sid+name; two-call idempotency

**Phase K** (`test_robustness_K_error_quality.py`, 35 tests):
- `TestSanity` (2): valid YAML exits 0 and prints dry-run-complete message
- `TestMetadataErrors` (5): missing metadata section, missing ecu_name, missing version,
  schema_version mismatch (99 → rejected with "schema_version" keyword),
  schema_version wrong type ("one" → rejected with "schema_version" keyword)
- `TestDIDErrors` (13): id wrong hex length, invalid hex chars, no 0x prefix, duplicate DID
  (asserts "already declared"), reserved id 0x0000, missing name, missing access,
  invalid access value ("execute"), unknown min_session ("factory"),
  read_security_level out of range (300 → asserts "255"), data_length zero,
  data_length over max (9999 → asserts "4095"), write DID missing data_length
  (asserts "REQ-SAFE-006")
- `TestDTCErrors` (5): code wrong hex length, missing 0x prefix, invalid chars,
  missing code field, duplicate DTC codes (asserts "already declared")
- `TestTimingErrors` (3): p2 > p2_star, p2 zero, timing wrong type ("fast")
- `TestRoutineErrors` (3): routine id wrong hex length, invalid chars, duplicate routine ids
- `TestParseErrors` (3): unclosed bracket YAML, empty file, non-mapping root (list)

Also added to `codegen.py` `validate_config()`:
- `schema_version` validation: must be an integer equal to `SUPPORTED_SCHEMA_VERSION` (1).
  Non-integer or unsupported version exits with actionable error naming the field.
- Write-DID safety gate (REQ-SAFE-006): writable DIDs without an explicit `data_length`
  are now rejected with a message referencing REQ-SAFE-006 and the 0x2E handler.

**Phase L** (`test_robustness_L_codegen_output_fidelity.py`, 35 tests):
- `TestSanity` (2): codegen exits 0, all expected files generated
- `TestGeneratedConfigH` (8): p2/p2*/s3 timing values, DID/DTC counts, ECU name,
  version, and include guard all match the controlled test YAML
- `TestDIDHandlersH` (5): handler count macro (2U), read declarations for both DIDs,
  write declaration for read-write DID, no spurious write declaration for read-only DID
- `TestDIDHandlersC` (10): 0xF190→61840U, 0xF187→61831U, data_length 17U/11U,
  DID_ACCESS_READ|WRITE flag for F187, exactly one WRITE flag in file, session constants,
  write_cb function name set for F187, write_cb = NULL exactly once (F190)
- `TestDTCUDSInit` (5): 0xC00100→12583168UL, severity 0x20U, description text,
  exactly one `dtc_database_register` call site, no 0x40U (maintenance_only absent)
- `TestRoutineHandlersC` (5): 0xFF00/0xFF01 present, ROUTINE_SUPPORT_START|RESULTS
  for FF00, UDS_SESSION_PROGRAMMING for FF01, no results stub for start-only routine

### Changed — CI

`.github/workflows/ci.yml` `robustness-tests` job updated:
- Phase count: 6 phases / 245 tests → 12 phases / 439 tests
- Added individual `pytest` steps for Phases G, H, I, J, K, L with short descriptions
- Final assertion: `439 passed`
- Phase comments updated with per-phase test counts A(22) B(42) C(21) D(30) E(35)
  F(54) G(47) H(41) I(34) J(43) K(35) L(35)

`.github/workflows/ci.yml` `integration-tests` job: added `--ignore` flags for
`test_robustness_G_resilience.py`, `test_robustness_H_protocol_precision.py`,
`test_robustness_I_nrc_wdbi_sa.py`, `test_robustness_J_sovd_cda.py`,
`test_robustness_K_error_quality.py`, `test_robustness_L_codegen_output_fidelity.py`
(they run in the dedicated `robustness-tests` job).

`test_robustness_D_customer_journey.py` `TestAllECUExamplesPytest`: added `--ignore`
for Phases G, H, I, J, K, L to prevent recursive collection when running all 11 ECU examples.

### Added — SOVD CDA codegen output

`tools/codegen.py --sovd`: new optional flag that generates a valid OpenSOVD 1.0
Capability Description and Advertisement (CDA) JSON file (`sovd_cda.json`) alongside
the standard C output. Pure-Python implementation — no Jinja2 template required.
`build_sovd_cda(cfg)` builds the CDA dict directly; `render_sovd_cda()` writes it
with `json.dumps(indent=2)`.

The CDA captures the full ECU diagnostic profile from `diagnostics_config.yaml`:

- All configured DIDs with `id`, `name`, `dataLengthBytes`, `access`, `minSession`,
  `readSecurityLevel`, `writeSecurityLevel`
- All configured DTCs with `code`, `description`, `severity`
- All configured routines with `id`, `name`, `minSession`, `securityLevel`,
  `supportedSubFunctions`
- Static list of all 14 EDS UDS services (`diagnosticServices`)
- `transportInfo.protocol`: `"DoIP"` or `"ISO-TP"` derived from `ecu.transport`
- `ecuIdentification.logicalAddress`, `ecuIdentification.sourceAddress`,
  `transportInfo.port`: present only when `transport` is `doip` or `both`

Session names use semantic strings (`"default"`, `"extended"`, `"programming"`) —
not internal C constants — so the JSON is directly readable by SOVD clients and
Eclipse SDV tooling.

### Changed — CI

`.github/workflows/ci.yml`: added `sovd-codegen` job (job 14 of 14). Imports
`build_sovd_cda` and `load_config` directly from `tools/codegen.py` — no template
checkout required. Validates CDA structure, transport protocol, DID/DTC/routine
counts, and presence/absence of `logicalAddress` for CAN vs DoIP ECUs.

### Fixed — Pre-launch audit (v1.7.0 patch)

- `tools/codegen.py`: added `__version__ = "1.7.0"` module-level constant.
  Banner previously printed "Phase 4" (internal development label); now prints
  `"Xaloqi EDS — Code Generator v1.7.0"` using the constant.
- `tools/codegen.py` `build_sovd_cda()`: `generatedBy` field corrected from
  `"Xaloqi EDS codegen v1.6.0"` to `"Xaloqi EDS codegen v1.7.0"`.
- `INSTALL.md`: template count corrected 14 → 17; expected codegen output block
  replaced with the actual `[1/5]…[5/5]` step format.
- `tools/testlab.py` (`__version__`): synced from `"1.2.0"` to `"1.4.0"` to match
  the current TestLab product version.

---

## [1.6.0] — DoIP (ISO 13400-2) transport

### Added — DoIP server for Zephyr and FreeRTOS

transport/doip/doip_server.h + doip_server.c: ISO 13400-2 ECU server.
Platform-agnostic core via eds_doip_platform_ops_t. No malloc, no recursion,
static buffers. Covers: Routing Activation (Default type), DiagnosticMessage
dispatch → uds_server_process_request(), Positive/Negative Ack, Alive Check.
Symmetric with xaloqi-tester DoipBus (TestLab v1.1.0) — byte-for-byte frame
format compatibility.

transport/doip/zephyr_lwip.h + zephyr_lwip.c: Zephyr BSD-socket binding.
Implements eds_doip_platform_ops_t via zsock_*. K_THREAD_DEFINE creates the
DoIP server thread automatically at startup.

transport/doip/freertos_lwip.h + freertos_lwip.c: FreeRTOS + LwIP binding.
Implements eds_doip_platform_ops_t via lwip_socket API. xTaskCreate() creates
the DoIP server task; configurable stack size and priority.

platform/zephyr/platform_doip.h + platform_doip.c: Zephyr DoIP registration
shim. Exposes eds_doip_platform_start() for application main.c.

platform/freertos/platform_doip.h + platform_doip.c: FreeRTOS DoIP registration
shim. Exposes eds_doip_platform_start_freertos() for application main.c.

examples/basic_ecu_doip/: New Zephyr example ECU — same 5 DIDs / 2 DTCs /
3 routines as basic_ecu, served over DoIP on native_sim (loopback networking).
EDS_DOIP_ONLY_BUILD=1 disables ISO-TP init; uds_generated_init(NULL, 0, 0).

examples/basic_ecu_doip_freertos/: New FreeRTOS + LwIP example ECU — same
schema, FreeRTOS platform, LwIP TCP. LwIP stub headers for CI compile testing.

tests/unit_runnable/test_doip_server.c: 24 host-side Unity tests covering
header encode/decode, routing activation, alive check, diagnostic message
dispatch, NACK generation, boundary conditions, and NULL-pointer guards.

tests/test_doip_integration.py: 10 pytest end-to-end integration tests
(skipped automatically when xaloqi-tester not installed).

### Changed — CI

.github/workflows/ci.yml: Added doip-integration job (native_sim build +
unit tests smoke check + pytest integration tests with graceful skip on
missing xaloqi-tester). Exit code 5 (all tests skipped) treated as success.

misra_analysis.py: DEV-GOTO-01 (Rule 15.1 — goto in connection teardown),
DEV-FD-01 (Rule 11.6 — void*/int fd cast, same pattern Zephyr and FreeRTOS
bindings), plus extensions to DEV-MULT-01, DEV-PREC-01, DEV-CAST-02,
DEV-MCRO-01, DEV-ACCS-01, DEV-LOOP-01, DEV-GEN-01, DEV-TYPE-03 for all
new transport/doip and platform/freertos/platform_doip files.

### Schema change — diagnostics_config.yaml (additive, backward-compatible)

Optional ecu.transport field: "can" (default), "doip", or "both".
Optional ecu.doip block: logical_address, source_address, port.
Existing configs without these fields continue to build unchanged.

---

##  [1.5.0] — TestLab integration + testgen refactor
### Added — testlab_config.yaml standalone mode (TestLab)

xaloqi/tester/_config.py: full input validation with precise error messages
for every bad input — CAN ID out of range, unknown session names, negative
data_length, invalid DTC severity, missing required DID/DTC fields.
Error messages include field name and array index (dids[1]: 'min_session' must be one of ...).
testlab_config.yaml: documented template file at the TestLab repo root.
Copy-paste starting point for customers not using Xaloqi EDS.
campaigns/standalone_validation.yaml: four ready-to-run campaign jobs
(basic_validation, eol_production_check, security_audit,
regression_check) for non-EDS users.
load_testlab_config() and load_eds_config() now cross-reject each other
with a clear error when the wrong format is passed.
runner.py --config help text updated to mention both EDS YAML and
standalone testlab_config.yaml formats.

### Changed — testgen.py conftest refactor (EDS-toolchain + EDS)

tools/templates/conftest.py.j2 reduced from 870 lines to 456 lines.
Inline ISO-TP framing (300 lines), AES-128 S-box + CMAC (200 lines), and
ECU simulator (300+ lines) replaced by xaloqi-tester imports:
UdsTester.raw_request(), aes_cmac(), derive_key().
Public API of the generated conftest.py is unchanged — all test files
(test_did_*.py, test_services.py, test_routine_*.py) work without
modification after the template update.
All generated conftest.py files in all 7 specialist examples regenerated.
requirements_testgen.txt now lists xaloqi-tester>=1.0.0.
Bug fixes in ISO-TP or AES-CMAC applied to xaloqi-tester now propagate
automatically to all generated test suites — no more diverging inline copies.

### Added — PCAN/Kvaser hardware backends (TestLab)

xaloqi/tester/transport/hardware.py: HardwareBus, PcanBus, KvaserBus.
Wraps any python-can >= 4.0 adapter by bustype string. PCAN and Kvaser are
named convenience subclasses with driver-specific error messages and
troubleshooting hints.
Supports all python-can hardware: PCAN USB/PCIe, Kvaser USB, IXXAT,
Vector CANalyzer/CANoe, SLCAN, and bustype="auto" for auto-detection.
PcanBus("PCAN_USBBUS1") and KvaserBus(0) pass directly as the
interface argument to UdsTester.
tests/test_hardware.py: 25 unit tests (fully mocked, plus
@pytest.mark.hardware markers for tests requiring physical adapters).
tests/conftest.py: --hardware CLI flag registers
@pytest.mark.hardware skip logic. Hardware tests are excluded from CI
automatically and re-enabled with pytest --hardware.

### Added — production audit fixes (TestLab)

License enforcement in UdsTester.__aenter__() now actually executes —
previously a pass stub. Raises LicenseError with purchase URL when no
key is found.
Bare assert in seven service methods replaced with TransportError —
AssertionError is suppressed by Python's -O flag and gives no diagnostic.
SocketCanBus.__aenter__() / __aexit__() added — sim.py used
async with SocketCanBus(...) which would crash without these.
Dead isotp_recv() / isotp_send() functions removed from docker/ecu_sim/sim.py.
SPDX headers added to all 16 source files in xaloqi/, tools/, docker/.
xaloqi/__version__ = "1.0.0" added.
LICENSE_COMMERCIAL.txt created.
[project.urls] added to pyproject.toml.

## [1.4.0] — Job Engine + CI expansion

### Added — Job Engine (IDEA-032)

- `tools/jobrunner.py` — executes YAML-defined multi-step UDS workflow jobs
  against a real ECU (SocketCAN) or simulated ECU (harness binary). The same
  job definition runs identically in CLI, pytest, CI pipeline, and AI agent.
- `jobs:` top-level block in `diagnostics_config.yaml` — optional, backward
  compatible. Existing configs without `jobs:` continue to work unchanged.
- 15 action types: `session`, `security_access`, `read_did`, `write_did`,
  `read_dtc`, `clear_dtc`, `routine`, `foreach_did`, `assert`, `ecu_reset`,
  `tester_present`, `delay`, `request_download`, `transfer_data`,
  `request_transfer_exit`.
- Variable interpolation: `save_as` stores response bytes; `${name}` references
  them in subsequent steps. Used for firmware size in flash workflows.
- JSON output (`--json`): structured result file with `schema_version: 1`.
  Stable interface contract for CI reporting and TestLab AI (roadmap).
- `tools/job_library/` — 5 pre-built job templates: `flash_and_verify`,
  `eol_production_check`, `field_diagnostic_read`, `calibration_sequence`,
  `security_lockout_reset`.
- `tools/config_parser.py`: `jobs:` block is now validated structurally
  (unknown actions, missing `steps`, invalid `on_failure` values).

### Added — sensor_ecu example

- `examples/sensor_ecu/generated/` — all C/H generated files now committed
  (`uds_init.c`, `did_handlers.c`, `did_safety_wrappers.c`, `safety_config.h`,
  `generated_config.h` + full test suite).
- `examples/sensor_ecu/diagnostics_config.yaml` — 5 working Job Engine jobs:
  `field_diagnostic_read`, `sensor_health_check`, `calibration_reset`,
  `calibration_write`, `dtc_clear_and_verify`.

### Added — CI

- EDS-toolchain CI expanded from 7 to 16 jobs.
- 7 new example validation jobs (one per specialist example): YAML schema,
  generated file presence, safety markers (`uds_safety_self_test`,
  `keys_are_placeholder`), DID count verification, test file presence.
- `gui-build` job: TypeScript typecheck + Vite production build.
- `validate-harness` job: Python tester import validation + `derive_key` smoke test.
- `validate-jobrunner` job: dry-run all example configs + job library schema
  validation + 43 unit tests (mock UdsTester, no hardware required).

### Added — scripts

- `scripts/verify_did_counts.py` added to EDS-toolchain Developer ZIP.
  Previously only in the public EDS repo.

### Fixed — GUI

- `gui/package-lock.json` regenerated with full sha512 integrity hashes.
  Previous lockfile was missing hashes for 48/49 packages, causing `npm ci`
  to install incomplete packages and fail at runtime.
- `gui/package.json`: added `react-refresh@0.14.0` as explicit devDependency
  (peer dep of `@vitejs/plugin-react@4.2.1`).

### Documentation

- `INSTALL.md` — Job Engine section with full CLI reference and job template table.
- `docs/INTEGRATION_GUIDE.md` — Section 6: Job Engine full reference (actions
  table, variable interpolation, CLI examples, JSON schema).
- `docs/AI_CONTEXT.md` — `jobs:` YAML schema with all 15 actions documented;
  `jobrunner.py` and `job_library/` in repo structure.
- All docs bumped to v1.4.0.

---

## [1.3.0] — Platform housekeeping + FreeRTOS API

### Fixed — Platform structure

- Removed 15 duplicate files from `platform/` root — all were byte-for-byte
  identical to their `platform/zephyr/` counterparts. CMakeLists already
  compiled from `platform/zephyr/`; root copies were dead code.
- Moved `transport/zephyr_can.c/.h` to `platform/zephyr/` — Zephyr-specific
  CAN driver belongs in the platform layer, not the RTOS-agnostic transport layer.
- Removed stale `transport/zephyr_port.c/.h` — canonical copy already in
  `platform/zephyr/` with updated include guard and missing declaration added.
- Updated `CMakeLists.txt` to compile `zephyr_can.c` from `platform/zephyr/`.
- Removed `scripts/sync_shadow_copies.sh` — stub with no function.

### Fixed — Stack safety

- `core/uds_types.h`: added `_Static_assert` that fires at compile time if
  `sizeof(uds_msg_buf_t)` exceeds `EDS_MSG_BUF_MAX_STACK_BYTES` (default 256).
  Catches accidental stack allocation of the 4097-byte message buffer on embedded
  targets. Suppress with `-DEDS_MSG_BUF_MAX_STACK_BYTES=8192` for host/sim builds.
- `core/uds_safety.c`: replaced two stack-allocated `uds_msg_buf_t` instances in
  `uds_safety_self_test()` with module-level statics (`s_self_test_req_a/b`).
  Previous code allocated ~8194 bytes on the stack — more than typical task stacks.

### Fixed — Security

- `core/uds_security.c`: `[SEC-ENTROPY-01]` — `uds_security_request_seed()` now
  rejects all-zero seeds with `UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE`. Prevents
  silent security failure from uninitialised TRNG peripherals.
- `platform/freertos/freertos_platform_api.c`: removed `vTaskDelay(2)` before
  NVIC reset. Replaced with TX CONFIRMATION CONTRACT comment specifying the
  correct caller sequence: `isotp_transmit()` → poll until TX IDLE →
  `eds_platform_nvm_flush()` → `eds_platform_ecu_reset()`.

### Added — FreeRTOS integration API

- `platform/freertos/freertos_platform_api.c` + `platform/platform_api.h`:
  new `eds_freertos_start()` API encapsulates the UDS poll task creation, ISO-TP
  RX callback, and static task storage. FreeRTOS integrators now call four
  functions instead of copying 80 lines of boilerplate.
- `examples/basic_ecu_freertos/src/main.c`: simplified using `eds_freertos_start()`.
  This example is now the canonical FreeRTOS integration reference.

### Added — Tests

- `tests/unit_runnable/test_isotp_concurrent.c`: 6 new test cases covering
  ISO-TP concurrent request scenarios — SF interrupting multi-frame, new FF
  restarting reassembly, CF-without-FF, wrong SN recovery, N_Cr timeout recovery.

### Added — Tooling and validation

- `tools/config_parser.py`: `schema_version` field validation — missing field
  emits a deprecation warning; version mismatch is a hard error.
- `data_length` now required for all write-capable DIDs (REQ-SAFE-006 enforcement).

### Added — Documentation

- `docs/SECURITY_NOTICE.md`: FreeRTOS seed entropy requirements with STM32/NXP
  TRNG code examples and ISO 26262 / UNECE WP.29 references.
- `docs/INTEGRATION_GUIDE.md`: section 4 rewritten with full Five-Step FreeRTOS
  integration using `eds_freertos_start()`; ECU reset TX confirmation contract.
- `platform/platform_api.h`: mutex interface split documented with rationale.

---

## [1.3.0] — SafeBoot + Sensor + Robotics Examples

**Status: All 16 CI jobs green. Three new examples. SafeBoot codegen automation complete.**

### Added — SafeBoot (MCUboot DFU over UDS)

- `safeboot:` YAML block in `diagnostics_config.yaml`. Set `enabled: true` to
  generate `zephyr_flash_ops_init()` automatically into `uds_init.c`. No manual
  flash ops registration required in application code.

- `tools/codegen.py` — `build_uds_init_context()` reads `safeboot.enabled`,
  `safeboot.platform`, `safeboot.max_block_length` and passes them to the template.

- `tools/templates/uds_init.c.j2` — Step 5.7 now generates conditionally:
  - `safeboot.enabled: true` → `#include "zephyr_flash_ops.h"` + `zephyr_flash_ops_init()`
    call with full REQ-FLASH-001/002/003 safety comments.
  - `safeboot.enabled: false` (default) → documentation comment explaining how to
    enable, no code generated. Existing behaviour fully preserved.

- `tools/config_parser.py` — `safeboot:` block added to `CONFIG_SCHEMA`.

- `examples/safeboot_ecu/` — complete MCUboot DFU example targeting
  STM32 Nucleo-H743ZI2. Includes 7-step DFU sequence documentation and
  `dfu_flash.py` Python script using `udsoncan`.

- `.github/workflows/ci.yml` — `safeboot-example` job (job 15 of 16):
  verifies `zephyr_flash_ops_init()` is generated when enabled, and that
  `basic_ecu` (disabled) does not regress.

### Added — SensorECU example (IDEA-036/037)

- `examples/sensor_ecu/` — zone controller demonstrating the complete
  sensor → DID → DTC pattern using the Zephyr sensor API.
  Temperature (DID 0xD001) and supply voltage (DID 0xD002) read via
  `sensor_sample_fetch()` / `sensor_channel_get()` every 100 ms.
  DTCs 0xD00101/102 (over/under temperature) and 0xD00201/202
  (over/under voltage) set and cleared automatically by `sensor_monitor.c`.
  Writable calibration thresholds via DID 0xD010/0xD011.

- `examples/sensor_ecu/src/sensor_monitor.c` — dedicated 100 ms monitoring
  thread. Calls `dtc_database_set_status()` on threshold violations.
  DID handlers read from a mutex-protected `sensor_state_t` cache —
  never block the 1 ms UDS poll loop.

- `.github/workflows/ci.yml` — `sensor-example` job (job 13 of 16).

### Added — Robot Joint Controller example (IDEA-021)

- `examples/robot_joint_controller_ecu/` — joint controller ECU for a
  single-axis servo robot. 10 DIDs (position, velocity, torque, temperature,
  status, calibration limits), 5 DTCs (over-temperature, over-current,
  encoder loss, soft limit exceedances), 3 routines (home axis, apply
  calibration, clear fault history).

- README written for robotics engineers: explains why UDS is used in robotics
  (standard toolchain, ISO-TP handles multi-byte payloads, DTC persistence),
  includes Python `udsoncan` snippet for reading live joint state.

- `.github/workflows/ci.yml` — `robotics-example` job (job 14 of 16).

### Changed — CI

- CI now has 16 jobs (was 13 at v1.2.0). New jobs: `sensor-example`,
  `robotics-example`, `safeboot-example`.

- CI header updated with full 16-job index.

---

## [1.2.0] — FreeRTOS Platform Support

**Status: All 13 CI jobs green. FreeRTOS HAL complete. Zephyr builds unaffected.**

### Added — FreeRTOS platform HAL

- `platform/platform_api.h` — platform-neutral interface implemented by both HALs.
  Declares `eds_platform_ecu_reset()`, `eds_platform_nvm_flush()`,
  `eds_platform_uptime_ms()`, `eds_platform_init()`, `eds_platform_can_input()`,
  and the `eds_can_frame_t` / `eds_nvm_ops_t` / `eds_platform_cfg_t` types.

- `platform/freertos/freertos_platform_api.c` — implements `platform_api.h` for
  FreeRTOS. Customer provides a `can_send` callback and optional NVM ops via
  `eds_platform_init()`. Built-in RAM NVM stub used when no flash driver is provided
  (development / CI). ECU reset via direct SCB AIRCR write (all Cortex-M variants).
  Optional customer reset hook via `eds_platform_set_reset_cb()`.

- `platform/freertos/freertos_can.c/.h` — implements `can_transport_ops_t` over a
  static `xQueueCreateStatic` RX queue (8 frames, no heap). `freertos_can_input()`
  is ISR-safe via `xQueueSendFromISR`. `freertos_can_set_bus_off()` called from
  customer CAN error interrupt. Full `eds_can_frame_t` ↔ `uds_can_frame_t` conversion.

- `platform/freertos/freertos_nvm.c` — implements `nvm_store_*` API routing through
  customer-provided `eds_nvm_ops_t` callbacks. Schema version check and migration on
  init. Guarded by `EDS_PLATFORM_FREERTOS` so it never compiles into Zephyr builds.

- `examples/basic_ecu_freertos/` — FreeRTOS example using stub CAN loopback for CI.
  Same `diagnostics_config.yaml` as `examples/basic_ecu/` — proves same YAML generates
  working firmware on both platforms. Includes `boards/qemu_cortex_m4/FreeRTOSConfig.h`
  and linker script targeting QEMU `mps2-an386`.

- `cmake/toolchain/arm-none-eabi.cmake` — CMake toolchain file for bare-metal
  ARM cross-compilation. Sets `CMAKE_SYSTEM_NAME=Generic`,
  `CMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY` (skips linker probe that fails without
  `crt0.o`), and `CMAKE_SYSROOT=/usr/lib/arm-none-eabi` (resolves newlib headers from
  Ubuntu `libnewlib-arm-none-eabi` package). Auto-detects `arm-none-eabi-gcc` or
  `arm-zephyr-eabi-gcc`.

- `.github/workflows/ci.yml` — `freertos-qemu` job (job 13 of 13). Clones
  `FreeRTOS-Kernel`, runs codegen, cross-compiles with `arm-none-eabi-gcc` for QEMU
  Cortex-M4, verifies ELF exists and text segment is non-zero, uploads artifact.

### Changed — platform directory restructured

- All Zephyr-specific platform files moved from `platform/` root into `platform/zephyr/`.
  The `platform/` root now contains only `platform_api.h` (shared interface) and
  `uds_flash_ops.c/.h` (platform-independent flash ops registration).

- `platform/zephyr/zephyr_platform_api.c` added — implements `eds_platform_*` for
  Zephyr using `k_uptime_get_32()`, `sys_reboot()`, and the existing NVM flush logic
  from `zephyr_port.c`.

- Root `CMakeLists.txt` and all example `CMakeLists.txt` files updated: `EDS_PLATFORM`
  CMake variable selects `zephyr` (default, unchanged behaviour) or `freertos`.

- `tests/mocks/zephyr_port_mock.c` — updated includes and added `eds_platform_*` stubs.

- `build_tests.sh` — `platform/zephyr/` added to include path; `nvm_store_mock.c`
  path updated from `platform/nvm_store_mock.c` to `platform/zephyr/nvm_store_mock.c`.

### Changed — CI

- `tests/CMakeLists.txt` — `DIAG_PLATFORM_ZEPHYR` variable added; `platform/zephyr/`
  added to include dirs; all source paths updated to `platform/zephyr/` prefix.

- `core/uds_services/service_0x11.c` — removed `#include "zephyr_port.h"` (service
  only sets `ctx->pending_reset_type`; never called platform functions directly).

---

## [1.1.0] — Commercial Readiness

**Status: Pre-release hardening. All CI jobs green. Codebase is feature-complete for v1.1.x
evaluation builds. Remaining open items are licensing, hardware validation, and community
publishing — none block technical evaluation.**

### Added — CI safety assertions (HIGH-1 / CRIT-2)
- `.github/workflows/ci.yml` — new step **"Assert ASIL_B_REQUIRE_WRITE_SECURITY is True
  (HIGH-1)"** in the `unit-tests` job. A flip of the flag to `False` in `tools/codegen.py`
  now fails CI immediately rather than silently downgrading write-security enforcement from
  a fatal codegen error to an advisory warning.
  Traceability: HIGH-1 / ISO 26262-6 / ASIL-B write-access policy.
- `.github/workflows/ci.yml` — new steps **"Assert safety invariants in ARDEP / BMS / MC
  generated output (CRIT-2 / HIGH-1)"** in the `ardep-example`, `bms-example`, and
  `mc-example` jobs. Each independently verifies: `uds_safety_self_test()` present,
  abort-on-failure guard (`return self_test_rc`) present, and `ASIL_B_REQUIRE_WRITE_SECURITY`
  intact — applied to that job's freshly-regenerated `uds_init.c`.
  Previously the self-test assertion only covered `basic_ecu` in the `unit-tests` job.
  Traceability: REQ-SAFE-SELFTEST-01 / ISO 26262-6 §9.4.3.

### Added — Repo & documentation
- `SECURITY.md` (repo root) — canonical security policy; GitHub surfaces the
  "Report a vulnerability" button when this file is present at root.
- `CONTRIBUTING.md` (repo root) — canonical contribution guide; explains dual-license
  CLA requirement, coding conventions, PR checklist, and what is / is not accepted.
- `docs/SECURITY.md` and `docs/CONTRIBUTING.md` replaced with thin redirect stubs
  pointing to the canonical root files.
- `README.md` rewritten as a product page: problem-first structure, 60-second walkthrough
  with realistic YAML, CI-verified safety properties called out explicitly, placeholder
  key warning surfaced, links to `docs/` instead of duplicating content.

### Removed
- `tests/legacy_unit/` deleted. The 15 modules it contained are a strict subset of the
  canonical 35-module set in `tests/unit_runnable/`. Both `build_tests.sh` and
  `tests/CMakeLists.txt` have always referenced `unit_runnable/` — the archived copy
  was purely confusing. (M2)
- Binary artifacts (M1) and shadow source copies in `project/src/` (M3) were already
  removed in a prior phase; confirmed absent.

### Changed
- `tests/CMakeLists.txt` — M2 annotation updated to reflect `legacy_unit/` removed
  (not merely archived).
- `docs/PHASE1_SECURITY_CHANGES.md` — M2 row updated to final resolution status.
- `.github/workflows/ci.yml` — `[HIGH-1-CI]` and `[CRIT-2-CI]` entries added to the
  FIXES header block.

### Notes
- All licensing decisions (D1–D10) resolved. GPL v2 runtime, commercial toolchain.

## [1.1.0] — Layer 4 + Layer 5 Complete

**Status: All v1.0.0 tests still passing. New CAPL generation and VS Code extension added.**

### Added — CANoe CAPL Test Generation (`--capl` flag in `testgen.py`)

- `tools/testgen.py` v1.1.0: new `--capl` and `--capl-only` CLI flags
- `tools/templates/ecu_diagnostics_test_suite.can.j2` — master CANoe test module template:
  - Full ISO-TP transport layer in CAPL (SF / FF / CF / FC, Flow Control, 0x78
    response-pending loop)
  - `on message kTxCanId` handler for frame reassembly (SF/FF/CF/FC)
  - Shared UDS helpers: `Uds_EnterSession`, `Uds_UnlockLevel`, `Uds_ReadDid`,
    `Uds_WriteDid`, `Uds_ClearDtcs`, `Uds_EcuReset`
  - Assert helpers: `AssertPositiveResponse`, `AssertNegativeResponse`,
    `AssertResponseLength`
  - Security key arrays (`kSecKeyLevelN[16]`) with AES-CMAC and XOR-stub derivation
  - Core service testcases: `TC_Services_DefaultSession`, `TC_Services_ExtendedSession`,
    `TC_Services_ProgrammingSession`, `TC_Services_TesterPresent`,
    `TC_Services_TesterPresentSuppressed`, `TC_Services_EcuReset_Hard`,
    `TC_Services_EcuReset_Soft`, `TC_Services_SessionTimeout`, SecurityAccess testcases
  - DID smoke testcases (`TC_DID_Read_Smoke_XXXX`) per configured DID
  - `testgroup TG_CoreServices`, `testgroup TG_DID_SmokeTests`,
    `maintest <ECU>_DiagnosticsSuite`
- `tools/templates/test_did_XXXX.can.j2` — per-DID exhaustive test module:
  - DID constants, `SetupRead_XXXX()` / `SetupWrite_XXXX()` helpers
  - Conditionally generated testcases per YAML access policy
  - `testgroup TG_DID_XXXX` runner
- `tools/templates/test_dtcs.can.j2` — DTC service test template:
  - DTC code constants, helpers, RDTCI sub-function testcases, `testgroup TG_DTCTests`
- `testgen.py`: `_build_security_levels()` adds `default_key_bytes` for CAPL key arrays
- `testgen.py`: `code_hi`, `code_mid`, `code_lo` pre-computed in DTC context
- `testgen.py`: `_capl_readme()` generates `README_CANOE.md` with import instructions
- Scale: `basic_ecu` (5 DIDs, 2 DTCs) → 8 `.can` files, 47 `testcase` functions

### Added — VS Code Extension (`ide/vscode-extension/`)

- `src/extension.ts` — activation on `onLanguage:yaml`, command registrations,
  status bar item, auto-save hook
- `src/validator.ts` — inline YAML diagnostics: DID/DTC format, duplicates,
  `data_length > 64`, enum values, write-security ASIL-B warning
- `src/hoverDocs.ts` — documentation for every YAML key with ISO 14229 context
- `src/hoverProvider.ts` — key-path resolver + `HoverProvider` implementation
- `src/codegenRunner.ts` — terminal-based codegen execution with QuickPick flag picker
- `schemas/diagnostics_config.schema.json` — full JSON Schema for
  `diagnostics_config.yaml`
- Commands: `EDS: Run Codegen`, `EDS: Run Codegen (with options)`,
  `EDS: Validate diagnostics_config.yaml`, `EDS: Open Documentation`

### Changed

- `tools/testgen.py` version bumped to 1.1.0; `--capl`/`--capl-only` flags added;
  fully backward-compatible (no `--capl` = identical v1.0.0 behaviour)
- `CLAUDE.md`: absolute rule #8 added (never use `>>` inside Jinja2 `{{ }}`);
  `ide/` directory added to repo tree; CAPL build commands added

---

## [1.0.0] — Phase 9 Complete

**Status: All tests passing. 35/35 unit tests. 68/68 harness tests.**

### Added
- 14 UDS service handlers: 0x10, 0x11, 0x14, 0x19, 0x22, 0x27, 0x28, 0x2E, 0x31,
  0x34, 0x36, 0x37, 0x3D, 0x3E
- ISO-TP transport: SF, FF, CF, FC with full N_As/N_Bs/N_Cs/N_Cr timing parameters
- ASIL-B 5-step safety wrapper chain enforced by code generator on every DID access
- AES-128-CMAC SecurityAccess (0x27) — production security algorithm
- YAML-driven code generator (`tools/codegen.py`) with 8 Jinja2 templates
- Auto-generated pytest test suites (`tools/testgen.py`)
- 4 reference ECU examples: basic_ecu, bms_ecu, motor_controller, ardep
- React/TypeScript live dashboard GUI + bridge.py WebSocket bridge
- 12-job GitHub Actions CI pipeline
- STM32 Nucleo-H743ZI2 board overlay and build configuration
- DTC NVM mirror with `dtc_mirror_init()` / `dtc_mirror_load()` in init sequence
- 35 Unity unit test modules (all passing)
- 68 harness integration tests (all passing)
- `uds_safety_self_test()` callable at boot for runtime safety self-check
- Violation counters and `last_violation_code` for field diagnostics
- Requirement traceability tags REQ-SAFE-001 through REQ-SAFE-007

### Fixed (Phase 9 repairs)
- P9-H1: `basic_ecu/CMakeLists.txt` — added 6 missing DFU sources
- P9-M1: Root `CMakeLists.txt` — `CONFIG_BOARD_NATIVE_SIM` conditional for
  `nvm_store` + `zephyr_flash_ops`
- P9-M2: `ci.yml` — `npm install` → `npm ci`; `cache-dependency-path` updated
- P9-L1: `build_harness.sh` — test count updated 55 → 68
- P9-L2: `build_tests.sh` — test count updated 29 → 35
- `generate_lockfile.sh` added to `gui/`

### Architecture
- No dynamic memory allocation anywhere in the stack
- No recursion; all state machines use explicit state variables
- Static buffer management with compile-time size bounds
- Explicit `uds_status_t` return on all public APIs
- Initialization guards on all context structures

---

## [0.9.0] — Phase 8

### Added
- ARDEP fourth ECU example with DFU support
- Extended DTC database with NVM mirror architecture
- Motor controller ECU example with speed/torque DIDs
- ISO-TP consecutive frame and flow control improvements
- Python integration test framework

### Fixed
- Session timeout handling in extended diagnostic session
- Security access delay timer reset on ECU reset

---

## [0.8.0] — Phase 7

### Added
- BMS ECU example with cell voltage and temperature DIDs
- YAML validation in code generator (duplicate DID detection, format checks)
- DTC severity classification
- React GUI configurator initial release

### Fixed
- ISO-TP first frame segmentation for payloads > 4095 bytes
- UDS session persistence across TesterPresent timeouts

---

## [0.5.0] — Phase 5

### Added
- Initial code generator (`tools/codegen.py`) with 3 templates
- DID database with read/write handler registration
- DTC database with status tracking
- Basic ECU reference example
- Unity unit test framework integration
- GitHub Actions CI (4-job initial pipeline)

---

## [0.1.0] — Phase 1

### Added
- Repository structure and architecture documents
- Core UDS server skeleton (0x10, 0x22, 0x3E)
- ISO-TP single frame support
- Zephyr CAN driver binding
- Initial CMakeLists.txt and west.yml

# Performance & WCET Analysis

## Xaloqi EDS — Cortex-M7 Hardware Measurements (Issues #31, #796)

Execution-time figures for the CAN and DoIP request paths, measured on real Cortex-M7 hardware.
They are **not** the x86-64 `native_sim` timing data referenced elsewhere in this repo, which
describes host-simulator behaviour only.

> **Every figure in this document is the maximum observed on NUCLEO-H753ZI at EDS v1.37.0.** It is
> not a proven bound (§7).
>
> | | |
> |---|---|
> | EDS | v1.37.0 firmware sources. Measured at commit `605800f` (2026-12-24), which differs from the v1.37.0 release only in the version string |
> | Board | NUCLEO-H753ZI: STM32H753ZI, Cortex-M7 at 480 MHz, 2 MiB dual-bank flash, `-Os` |
> | Zephyr | `v3.7-branch` `f59f0907` (the pin in `west.yml`), Zephyr SDK 0.16.8 (CI's) |
> | Build | `-DDIAG_WCET_MEASURE=1`, stack canaries on (`CONFIG_STACK_CANARIES=y`) |
> | Date | 2026-12-26, three bench sittings: 12:48 (all four builds), 13:20 (the two DoIP builds again, ceiling first) and 17:14 (the same two DoIP images once more, for EDS#830). Two runs per build per sitting |

## 1. What was measured, and how

### 1.1 Builds

Four measurement builds, the same four that CI's `zephyr-stm32` "WCET measurement builds" step
compiles (§8):

| Build | Application | Table | Transport |
|---|---|---|---|
| CAN, own table | `examples/safeboot_ecu` (signed, booted by MCUboot) | 4 DIDs, 3 DTCs | CAN, ISO-TP, 500 kbit/s |
| CAN, ceiling | the same, `-DDIAG_CONFIG_DIR=examples/max_table/safeboot_ecu` | 64 DIDs, 128 DTCs | CAN |
| DoIP, own table | `examples/basic_ecu_doip` (no bootloader) | 5 DIDs, 2 DTCs | DoIP over the board's MAC + PHY, 100 Mbit/s |
| DoIP, ceiling | the same, `-DDIAG_CONFIG_DIR=examples/max_table/basic_ecu_doip` | 64 DIDs, 128 DTCs | DoIP |

The ceiling is `UDS_MAX_DID_COUNT` (64) and `UDS_MAX_DTC_COUNT` (128) in `core/uds_types.h`, the
largest tables the stack compiles (`examples/max_table/README.md`).

`-DDIAG_WCET_MEASURE=1` (`cmake/eds_wcet.cmake`) adds `platform/zephyr/wcet_measurement.conf`
(`CONFIG_TIMING_FUNCTIONS=y`, `CONFIG_INIT_STACKS=y`) and `platform/zephyr/zephyr_wcet.c`. Every
instrumented call site compiles to nothing without it: `examples/safeboot_ecu/src/main.c`,
`transport/doip/doip_server.c` and `platform/zephyr/zephyr_exec.c`. Shipped builds are unaffected.
CI checks that the shipped `basic_ecu_doip` build links none of it.

### 1.2 The counter: 64-bit DWT

Each probe reads `wcet_now()`, which extends the Cortex-M `DWT_CYCCNT` to 64 bits. It counts wraps
of the 32-bit counter with interrupts locked, and a 1 s timer reads it too, so no wrap is missed
while nothing is being measured. Zephyr 3.7's own `timing_cycles_get()` subtracts two 32-bit
counts, so a sample that spans a wrap (every ~8.9 s at 480 MHz) reads as a number near 2^64. That
is what corrupted one long run of the 2026-10 campaign.

A probe's figure is elapsed cycles. Time spent in interrupts, or in a higher-priority thread that
preempts the measured one, is part of the sample.

### 1.3 The probes

| Probe | Build | Thread | From | To |
|---|---|---|---|---|
| `uds_server` | CAN | diag_task | `uds_server_process_request_ex()` called | it returns (locks not included) |
| `isotp_rx` | CAN | diag_task | a CAN frame handed to `isotp_process_rx_frame()` | it returns. The frame that completes a request includes its dispatch and the start of the answer |
| `doip_forward` | DoIP | DoIP (prio 7) | a whole DoIP frame read | `doip_handle_frame()` returns: ACK, request and response sent |
| `exec_wait` | DoIP | DoIP | the request posted to the executor (`uds_exec_submit()`) | its answer seen by the DoIP thread |
| `exec_path` | DoIP | DoIP | the request posted | the response handed to the TCP stack |
| `exec_pass` | DoIP | executor (prio 5) | an executor pass starts | it ends; counted only when it dispatched a request |
| `doip_pre` | DoIP | DoIP | `doip_forward`'s start | the request posted: the DoIP ACK sent before it (EDS#830) |
| `doip_post` | DoIP | DoIP | `exec_path`'s end | `doip_forward`'s end: the slot released, the check-in (EDS#830) |

On the DoIP path, `doip_forward` contains `exec_path`, which contains `exec_wait`, which contains
`exec_pass`; `doip_forward` is `doip_pre` + `exec_path` + `doip_post` for each request, and
`wcet_bench.py` prints the three averages under its table. The 2026-12-26 images had neither
`doip_pre` nor `doip_post`. `safeboot_ecu` dispatches on its own thread, so the CAN path has no executor. The
`exec_*` lines are logged only after `doip_forward`'s sample, so no log call sits inside a timed
region. A request answered with 0x78 (a pending job) is not an `exec_path` sample.

Every probe logs a `[WCET]` console line when a sample raises its maximum, and also every N samples.
The results are read from the ST-LINK VCP console, not over UDS or SWD.

### 1.4 Stimulus and runs

`scripts/wcet_bench.py`, one command per path (§8). Each run:

1. resets the board through OpenOCD;
2. requires the `[WCET] ready: dwt64 ... canaries=on` line;
3. waits until the ECU answers;
4. drives the stimulus;
5. fails on a restart, a dropped line or a missing probe.

Every run of both sittings passed, with no request unanswered.

- **CAN:** phase A is 420 single-frame requests. They cycle through `10 01`, `3E 00`, `22` for every
  readable DID, `22 3FFF` (absent from every table, so a full scan) and `19 0A` (the whole DTC table:
  515 bytes at the ceiling). Phase B is 95 requests of 4,094 bytes, SID 0xFF (585 Consecutive Frames
  each; `UDS_MAX_PAYLOAD_LEN` is 4,095). The answer to SID 0xFF is a fast NRC, so phase B times the
  reassembly, not a service.
- **DoIP:** one TCP connection from a fresh boot. A routing activation, then 300 requests cycling
  through the same list, 30 ms apart. `doip_forward`'s sample 1 is the routing activation and
  sample 2 the first request.
- **Tester side:** the CAN rows were driven from a CANable2 in slcan mode through
  `scripts/wcet_slcan.py`. It runs `wcet_bench.py` unchanged, with the kernel ISO-TP socket replaced
  by a userspace ISO-TP over python-can that behaves the same on the wire: no padding, and the ECU's
  Flow Control obeyed. This is the tester side only. The figures are the ECU's own DWT counts. The
  DoIP rows used `wcet_bench.py`'s own TCP client over the host's Ethernet port.
- **Runs:** two per build per sitting, each from a reset (the first after a full flash erase). The
  CAN builds ran in the 12:48 sitting only, so 2 runs per CAN row. The DoIP builds ran in all three,
  so 6 runs per DoIP row. The 13:20 sitting ran the ceiling build before the own-table build, the
  reverse of 12:48, to test the bench order (EDS#830). The 17:14 sitting flashed the same two hex
  files again. Each figure is the extreme of all runs of
  its row. The "runs differ" column is how far the runs' maxima are apart, as a share of the
  largest.

## 2. CAN path (`safeboot_ecu`)

| Probe | Table | Samples (run 1 + 2) | Min cycles | **Max cycles** | **Max µs** | Runs differ |
|---|---|---:|---:|---:|---:|---:|
| `uds_server` | own (4 DIDs, 3 DTCs) | 500 + 500 | 2,122 | **8,260** | **17.2** | 0.0 % |
| `uds_server` | ceiling (64 DIDs, 128 DTCs) | 500 + 500 | 2,118 | **70,760** | **147.4** | 0.0 % |
| `isotp_rx` | own | 56,200 + 56,200 | 778 | **173,218** | **360.9** | 2.91 % |
| `isotp_rx` | ceiling | 56,000 + 56,000 | 762 | **216,416** | **450.9** | 0.05 % |

The samples are the count on the last line each run logged. P2 (`GEN_P2_SERVER_MAX_MS`) is 50 ms in
both builds.

**Where the maxima are:**

- `uds_server`, ceiling: `19 0A`, which reports all 128 DTCs in a 515-byte answer. It is sample 69 in
  both runs. The read of the 64th DID is sample 67, at 10,092 cycles (21.0 µs). The full scan of the
  absent DID (sample 68) did not raise the maximum.
- `uds_server`, own table: the maximum is reached at sample 4 and holds for the rest of both runs.
  The average is 6,068 cycles (own) and 8,352 (ceiling).
- `isotp_rx`, ceiling: sample 73 of both runs, in phase A at the `19 0A` request. The frame that
  completes that request includes its dispatch (above) and the start of the 515-byte answer.
- `isotp_rx`, own table: phase B, the final Consecutive Frame of a 4,094-byte message, which includes
  the nested dispatch. Both runs stepped up at sample 17,648 (to 167,868 and 173,218). After that,
  only run 1 rose again, by 0.2 %.
- In the periodically logged samples, a mid-message Consecutive Frame costs 762–1,110 cycles
  (1.6–2.3 µs): that is the reassembly itself. A First Frame costs about 88,000 cycles.

**The DID scan is linear and small.** `config/did_database.c` and `config/dtc_database.c` look up in
an O(N) loop over the configured table, with no recursion and no dynamic allocation. At 64 DIDs the
scan is part of the 10,092 cycles of the 64th read. The two-point extrapolation of the 2026-10 text
(≈ 29,200 cycles at 64 DIDs) overestimated the DID read and missed the larger cost, `19 0A` over a
full DTC table. A table at the ceiling is now measured rather than extrapolated (§4).

## 3. DoIP path (`basic_ecu_doip`, through the diagnostic executor)

| Probe | Table | Samples (6 runs) | Min cycles | **Max cycles** | **Max µs** | Runs differ |
|---|---|---:|---:|---:|---:|---:|
| `doip_forward` | own (5 DIDs, 2 DTCs) | 6 × 300 | 615,622 | **887,896** | **1,849.8** | 2.06 % |
| `doip_forward` | ceiling (64 DIDs, 128 DTCs) | 6 × 300 | 424,708 | **880,162** | **1,833.7** | 1.65 % |
| `exec_path` | own | 6 × 300 | 204,798 | **424,038** | **883.4** | 4.76 % |
| `exec_path` | ceiling | 6 × 300 | 200,514 | **646,146** | **1,346.1** | 3.97 % |
| `exec_wait` | own | 6 × 300 | 39,542 | **127,606** | **265.8** | 30.86 % |
| `exec_wait` | ceiling | 6 × 300 | 38,976 | **138,358** | **288.2** | 18.96 % |
| `exec_pass` | own | 6 × 300 | 17,872 | **89,506** | **186.5** | 53.37 % |
| `exec_pass` | ceiling | 6 × 300 | 17,638 | **100,722** | **209.8** | 10.26 % |

Six runs per row: two at 12:48, two at 13:20, two at 17:14. `doip_forward`'s samples include the
routing activation. The 17:14 sitting raised three maxima: `doip_forward` own (876,178 before) and
ceiling (878,948), and `exec_path` ceiling (645,684). "Runs differ" is over all six runs.

**`exec_pass` and `exec_wait` maxima are not stable.** Between the two runs of one sitting they
differ by up to 44 % (`exec_pass`, own table, 13:20: 89,506 against 50,218 cycles), and across the
six runs by up to 53 % (41,740 to 89,506). Their averages stay within 3 % (`exec_pass`
23,063–23,646, `exec_wait` 45,888–47,510 cycles), so the maximum is one rare sample, not a shift.
Three sittings do not make these two maxima stable, and a further run could set a higher one.
`doip_forward` and `exec_path` maxima agree within 5 % over all six runs. P2 (`GEN_P2_SERVER_MAX_MS`) is 25 ms in
both builds.

**First message and first request on the connection** (`doip_forward`, per run):

| Table | Routing activation (sample 1) | First request (sample 2) |
|---|---|---|
| own, 12:48 | 655,016 / 622,322 cycles (1,364.6 / 1,296.5 µs) | 869,116 / 851,392 cycles (1,810.7 / 1,773.7 µs) |
| own, 13:20 | 615,622 / 622,824 cycles (1,282.5 / 1,297.6 µs) | 816,058 / 856,432 cycles (1,700.1 / 1,784.2 µs) |
| ceiling, 12:48 | 600,568 / 607,996 cycles (1,251.2 / 1,266.7 µs) | 622,124 cycles (1,296.1 µs) / below 607,996, not printed |
| ceiling, 13:20 | 600,864 / 600,656 cycles (1,251.8 / 1,251.4 µs) | below 600,864, not printed / 602,418 cycles (1,255.0 µs) |
| own, 17:14 | 649,196 / 656,316 cycles (1,352.5 / 1,367.3 µs) | 850,524 / 856,400 cycles (1,771.9 / 1,784.2 µs) |
| ceiling, 17:14 | 600,778 / 609,056 cycles (1,251.6 / 1,268.9 µs) | below both, not printed |

A probe logs a sample only when it raises the maximum, or on every 50th. In two ceiling runs the
first request did not rise above that run's routing activation, so it is at most that figure.
`wcet_bench.py` reports it that way.

**The executor split**, from the maxima:

| Part | Own table | Ceiling |
|---|---:|---:|
| The executor's pass, `exec_pass` (dispatch on the executor thread) | 89,506 | 100,722 |
| `exec_wait`: the hand-off to the executor and back, plus the pass | 127,606 | 138,358 |
| `exec_path`: also handing the response to the TCP stack | 424,038 | 645,684 |
| `doip_forward`: also the frame read, the positive ACK and the return | 876,178 | 878,948 |

The maxima of one column need not come from the same request. At the ceiling, every `exec_*` maximum is set by `19 0A` (samples 68 and 136, one stimulus period
apart), and so is `doip_forward`'s (sample 69, one later because of the routing activation). Most
of the frame is outside the UDS dispatch. The executor's pass is about 4 % of `doip_forward` on
average and 11 % at the maximum. The rest is the hand-off, handing the response to the TCP stack,
and the frame read and ACK.

**EDS#830: the own-table build is slower.** It is slower than the ceiling build at every level:
`doip_forward` min 615,622 against 424,708 cycles, average about 760,000 against 510,000–550,000,
though its table is smaller. It reproduces with the ceiling build run first (13:20: min 615,622
against 426,406), so it is not the bench order. `exec_path` is the same in both builds (min ~200,000, average ~250,000), so the
difference is outside the executor path: in the frame read and ACK before it, or the return after
it. The two configurations are the same apart from their tables. The network buffers and the
thread stacks are at the same addresses in both images. The cause is not known yet. The figures
above are what was measured.

**What the evening bench found.** The difference belongs to these images' code, not to the bench,
and not to where code or data sit. Five facts:

- **It reproduces.** Rebuilt from the `605800f` sources, the own-table image is byte-identical to
  the 12:48 hex, and so is one built from v1.37.0's `main`. Flashed again at 17:14, it was as slow as
  before: `doip_forward` min 649,196, average 808,601 / 815,401 cycles, against 448,508 and
  586,712 / 573,574 for the ceiling image of the same sitting.
- **It goes away with the probes of EDS#830.** The measurement build with `doip_pre` and `doip_post`
  (EDS `e8086b1`, no other change) has no gap: `doip_forward` average 560,833 / 559,025 cycles with
  the own table. With the rest of EDS#832 as well (EDS `fe8a32f`), own and ceiling agree (table
  below).
- **Not the data layout.** The probes add three variables, and most of RAM moves by 64 to 80 bytes.
  An 80-byte unused array in the v1.37.0 sources moves RAM the same way and leaves the code at the
  same addresses. That image is still slow: min 590,200, max 874,488 cycles.
- **Not the placement of the code after `doip_server.c`.** The probes also move 834 functions after
  it by 68 bytes. `-DDIAG_WCET_TEXT_PAD=68` on the v1.37.0 sources does the same without the
  probes. That image is still slow: min 617,526, max 861,840 cycles.
- **Not the placement of Zephyr's code.** In the `fe8a32f` build, Zephyr's code moved up by 5,896
  bytes (the ceiling's addresses), 8,192 bytes (the same I-cache sets) and 8 bytes (the ceiling's line
  offset) changes nothing: `doip_forward` average 554,590 to 574,144 cycles in all three.

What remains is the code of the DoIP thread's own loop in `doip_server.c`: the probes add a few
instructions there, and with them the own-table build runs as fast as the ceiling build. That loop
is the same in shipped builds and the measurement builds apart from the probes. The mechanism, a
timing interaction between the DoIP thread, the executor and the network stack, is not identified.
Since shipped builds have no probes, nothing here says which of the two behaviours a shipped image
has. The maxima above are therefore kept as measured: the slower image's figures stand.

**EDS `fe8a32f` (EDS#832: the probes and #662), 17:05 sitting**, two runs each, the probes'
maxima over both runs:

| Probe | Own table | Ceiling | Own, pad 5,896 | Own, pad 8,192 | Own, pad 8 |
|---|---:|---:|---:|---:|---:|
| `doip_forward` min | 169,404 | 423,650 | 421,804 | 422,314 | 419,484 |
| `doip_forward` max | 630,598 | 838,030 | 628,946 | 640,514 | 628,434 |
| `doip_forward` average per run | 575,096 / 579,418 | 582,560 / 575,625 | 567,103 / 570,854 | 574,144 / 571,259 | 566,978 / 554,590 |
| `doip_pre` max | 228,014 | 227,236 | 227,522 | 227,902 | 227,344 |
| `exec_path` max | 378,160 | 608,584 | 376,588 | 379,302 | 379,154 |
| `doip_post` max | 187,218 | 187,416 | 188,276 | 189,552 | 187,542 |

The own image's min of 169,404 is run 1's routing activation; its other minima are about 420,000
cycles, as in the rest. `doip_pre` (frame read and the DoIP ACK) is about 200,000 cycles on
average, `doip_post` about 95,000. The ceiling's maximum is still `19 0A`, in `exec_path`.

## 4. Compared with the 2026-10 figures

The 2026-10 campaign (2026-10-21/22) ran on `main` between v1.23.0 and v1.24.0. It had stack
canaries on, used Zephyr SDK 0.17.0, its own tester, and the board's v3.7.x pin of that time. It
measured the own tables only. It found that stack canaries add about 54 % to `uds_server`'s
maximum, 6 % to `isotp_rx`'s and 47 % to `doip_forward`'s. That is used here as the yardstick for
"a large move".

| Figure | 2026-10 | 2026-12-26, own | 2026-12-26, ceiling | Move (own) |
|---|---:|---:|---:|---|
| `uds_server` max | 6,418 | 8,260 | 70,760 | +29 %, inside the canary yardstick |
| `uds_server` at 64 DIDs | ≈ 29,200 (extrapolated) | — | 10,092 (64th DID read); 70,760 (`19 0A`) | measured instead (§2) |
| `isotp_rx` max | 164,620 | 173,218 | 216,416 | +5 % |
| `doip_forward` min | 363,322 | 615,622 | 424,708 | **+69 %** (ceiling +17 %) |
| `doip_forward` max (2026-10: trials 2–300) | 531,956 | 876,178 | 878,948 | **+65 %** |
| routing activation | 581,732 | 655,016 | 607,996 | +13 % |
| `diag_task` stack, peak | 736 B | 680 B | 680 B | −8 % |

What changed in between:
- The DoIP path now goes through the diagnostic executor (#197). The DoIP thread posts each
  request with `uds_exec_submit()`, and the executor thread dispatches it.
- SID 0x29 is in the dispatcher.
- The Zephyr pin moved to `v3.7-branch` `f59f0907`, which carries TCP backports, and IPv6 is off
  in the DoIP example.
- The SDK is 0.16.8. The CAN images are byte-identical with 0.17.0, and the DoIP images differ in
  about 665 bytes of code.
- The stimulus adds `3E 00` and `19 0A`.

The CAN figures moved less than the canary yardstick. The DoIP figures moved more. Part of the
DoIP move is the executor: the hand-off costs about 20,000 cycles at the minimum (`exec_wait` minus
`exec_pass`). The rest is not explained, and EDS#830 tracks it: the ceiling build's minimum rose
17 %, the own build's 69 %.

## 5. Stack depth

`CONFIG_THREAD_STACK_INFO=y` is the default in both examples' `prj.conf`.

### 5.1 Static (`-fstack-usage`)

The `on_isotp_rx_complete()` → `uds_server_process_request()` → service handler → safety-wrapper
chain, from the `.su` files of the 2026-10 instrumented build:

| Frame | Bytes | Class |
|---|---:|---|
| `on_isotp_rx_complete` (main.c) | 144 | dynamic, bounded |
| `uds_server_process_request` (core/uds_server.c) | 16 | static |
| `uds_service_0x2F_handler` (deepest single handler) | 136 | static |
| `uds_safety_validate_did_access` (deepest safety-wrapper call this handler makes) | 32 | static |
| **Traced subtotal** | **328** | |

CI's `zephyr-stm32` job recomputes this chain on every run from the cross-compiler's `.su` output.
It fails above 1,024 bytes. `examples/safeboot_ecu/src/main.c`'s header gives a more deeply traced
static estimate of ~1,600 bytes for the same chain. It was not re-derived here, and it stays the
conservative design figure. The gap is frames not traced (the generated DID/DTC callbacks, the
CMAC helpers of other SIDs), not a contradiction.

### 5.2 Runtime high-water mark (`k_thread_stack_space_get()`)

`diag_task` stack: a peak of **680 bytes used** (stack size 4,096 bytes), observed with both the
own table and the ceiling, canaries on. The line is logged every 2,000 poll ticks. The last reading of each run came
after the stimulus had finished (`wcet_bench.py` waits 3 s), so the peak covers the whole workload.
The stimulus does not exercise SecurityAccess (AES-128-CMAC) or the download services. Against the
static ~1,600-byte figure, the 4,096-byte `CONFIG_DIAG_TASK_STACK_SIZE` leaves a 2.5x margin.

## 6. Summary

| Path | Max cycles | Max µs | Budget | Margin |
|---|---:|---:|---|---|
| `uds_server`, own table (4 DIDs, 3 DTCs) | 8,260 | 17.2 | P2 = 50 ms | ~2,900x |
| `uds_server`, ceiling (64 DIDs, 128 DTCs; `19 0A`) | 70,760 | 147.4 | P2 = 50 ms | ~339x |
| `isotp_rx`, own table (final CF of a 4,094 B message) | 173,218 | 360.9 | P2 = 50 ms | ~138x |
| `isotp_rx`, ceiling (the `19 0A` request) | 216,416 | 450.9 | P2 = 50 ms | ~110x |
| DoIP `doip_forward`, own table | 887,896 | 1,849.8 | P2 = 25 ms | ~13x |
| DoIP `doip_forward`, ceiling (`19 0A`) | 880,162 | 1,833.7 | P2 = 25 ms | ~13x |
| DoIP first request on a connection (worst of the twelve DoIP runs) | 869,116 | 1,810.7 | P2 = 25 ms | ~13x |
| DoIP routing activation (worst of the twelve DoIP runs) | 656,316 | 1,367.3 | — | — |
| `diag_task` stack, runtime peak | — | — | 4,096 B | ~6.0x |
| `diag_task` stack, static design figure | — | — | 4,096 B | 2.5x |

Each "max" is the maximum observed on NUCLEO-H753ZI at EDS v1.37.0, over both sittings of
2026-12-26 (2 runs per CAN row, 6 per DoIP row). On this board and these tables, every measured
path stays inside the example's P2 by at least ~13x: the largest figure, `doip_forward` with the
own table, is 1,850 µs against a P2 of 25 ms.

## 7. What this is not

- **Not a bound.** Each figure is the maximum observed on NUCLEO-H753ZI at EDS v1.37.0, over the
  runs of §1.4: three sittings on 2026-12-26, 2 runs per CAN row and 6 per DoIP row. It is not a WCET in the static-analysis sense. A longer run, another
  request mix or another load on the network could show a higher figure. The structural facts in §2
  (no recursion, no dynamic allocation, O(N) table loops, compile-time table limits) bound the shape
  of the cost, not its value.
- **The runs do not agree exactly.** `exec_pass` and `exec_wait` maxima vary by up to 44 % between
  the two runs of one sitting, and by up to 53 % across six runs (§3). Three sittings do not make
  them stable. Every other row is within 5 %. Six runs, or two for CAN, are a small sample, and
  the next run's maximum can be higher.
- **Not another board, compiler, configuration or table.** The figures belong to these four builds.
  An integrator measures their own build with §8. The ceiling builds bound the table size, not
  the DID callbacks: theirs are generated stubs.
- **Not every service.** The stimulus has no SecurityAccess, authentication (0x29), write or
  download request. On the same board on the same day, during each 0x34 RequestDownload, a 128 KiB
  flash-sector erase blocked the diagnostics loop for about 0.8 s, and the ECU answered 0x78
  (response pending) meanwhile. That is the designed path, and it is not timed here.
- **Not canaries off.** Every figure is with stack canaries on, as the NUCLEO board configurations
  build them. The only canary-off data is the 2026-10 campaign's (§4).
- **Not explained in full.** The DoIP own-table figures are higher than the ceiling's. The
  difference follows the code of the DoIP thread's loop, not code or data placement, and its
  mechanism is not known (EDS#830, §3).
- **Not the static stack estimate re-derived** (§5.1).

## 8. Reproducing this campaign

Run from the EDS directory of your west workspace. The paths are `$PWD`-absolute because CMake
resolves them from the build directory, not from where you typed the command. Each build is CI's
`zephyr-stm32` "WCET measurement builds" step. For the table ceiling (64 DIDs, 128 DTCs,
`examples/max_table/README.md`), add `-DDIAG_CONFIG_DIR=$PWD/examples/max_table/<example>`.

```sh
# CAN path (uds_server, isotp_rx, diag_task stack): an MCUboot application.
B=$PWD/examples/safeboot_ecu/boards/nucleo_h753zi
west build -b nucleo_h753zi -d build-wcet-can examples/safeboot_ecu -- \
    -DDIAG_SKIP_CODEGEN=ON -DDIAG_WCET_MEASURE=1 \
    "-DEXTRA_CONF_FILE=$B/nucleo_h753zi.conf" -DDTC_OVERLAY_FILE=$B/nucleo_h753zi.overlay
# sign it and flash it with MCUboot as examples/safeboot_ecu/README.md documents.

# DoIP path (doip_forward, doip_pre, exec_wait, exec_path, exec_pass, doip_post): flashed directly.
# EDS#830's placement controls add -DDIAG_WCET_TEXT_PAD=<bytes, a multiple of 4> (§3).
D=$PWD/examples/basic_ecu_doip/boards/nucleo_h753zi
west build -b nucleo_h753zi -d build-wcet-doip examples/basic_ecu_doip -- \
    -DDIAG_SKIP_CODEGEN=ON -DDIAG_WCET_MEASURE=1 \
    "-DEXTRA_CONF_FILE=$D/nucleo_h753zi_doip.conf" \
    "-DDTC_OVERLAY_FILE=$PWD/boards/nucleo_h753zi/nucleo_h753zi.overlay" \
    "-DEXTRA_DTC_OVERLAY_FILE=$D/nucleo_h753zi_doip.overlay"
```

The stimulus and the readout are one command per path, `scripts/wcet_bench.py` (needs pyserial and
PyYAML). Erase the whole flash before each build is flashed, so no image is left in the secondary
slot. The console is the ST-LINK VCP's `/dev/serial/by-id/` entry, never a guessed `/dev/ttyACM*`.

```sh
SUP=<zephyr>/boards/st/nucleo_h753zi/support
CON=/dev/serial/by-id/<the ST-LINK VCP entry>
# CAN, with a SocketCAN interface (the kernel's ISO-TP socket):
python3 scripts/wcet_bench.py can  --config examples/safeboot_ecu/diagnostics_config.yaml \
    --console $CON --channel can0 --openocd-support $SUP --log-dir wcet-logs --tag can-own
# CAN, with a CANable in slcan mode (python-can, no can0 and no sudo; used on 2026-12-26):
python3 scripts/wcet_slcan.py /dev/serial/by-id/<the CANable entry> can \
    --config examples/safeboot_ecu/diagnostics_config.yaml \
    --console $CON --openocd-support $SUP --log-dir wcet-logs --tag can-own
# DoIP (the host at 10.10.10.2/24 on the board's Ethernet port):
python3 scripts/wcet_bench.py doip --config examples/basic_ecu_doip/diagnostics_config.yaml \
    --console $CON --ecu 10.10.10.1 --openocd-support $SUP --log-dir wcet-logs --tag doip-own
```

For a ceiling build, pass `--config examples/max_table/<example>/diagnostics_config.yaml`. Each
command prints the table of §2 or §3 and writes `<tag>-summary.json` and the console logs to
`--log-dir`. `python3 scripts/wcet_bench.py summary --tag <tag> <run logs...>` prints the table
again from logs already written.

## 9. Traceability

- Issues: #31 (first campaign), #796 (this re-measurement: the executor path, the 64-bit counter, the
  table ceiling), #830 (the open DoIP own-table difference)
- Related: #197 (the diagnostic executor), #277 (board substitution, NUCLEO-H743ZI2 → H753ZI), #278
  (flash layout), #312/#313 (the CAN-path hardware bring-up)
- Safety model: `docs/Safety_Model.md` §12, "WCET analysis on cross-compiled Cortex-M7 binary at -Os"

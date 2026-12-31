#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Runs the fault injection campaigns against EDS on native_sim over SocketCAN,
with TestLab's free tester (xaloqi-tester, actions inject_fault and await_ecu;
TestLab#188):

  one ECU       examples/robot_joint_controller_ecu/testlab/fault_injection.yaml,
                jobs kernel_panic, kernel_oops and stack_check_fail. Then
                null_call, which native_sim cannot do: the job must FAIL, at
                inject_fault, with NRC 0x31 (a campaign whose fault was not
                injected does not pass).
  three joints  examples/robot_arm_three_joints/testlab/fault_joint2.yaml. The
                script also listens on the bus: joints 1 and 3 must have answered
                after joint 2's fault and before joint 2's first frame.

The shipped SocketCAN transport is a TestLab Pro one, so this uses the
python-can adapter and the executor as e2e_testlab_t1.py does.

Builds: robot_joint_controller_ecu, native_sim, SocketCAN + bench NVS,
-DDIAG_BENCH_PERMANENT_DTC=ON -DDIAG_BENCH_FAULT_INJECT=ON (the first gives the
NVS). Joint 2 the same, plus -DCONFIG_BOOT_DELAY=1000: a native_sim process is
back in about 0.1 s, too soon for the others to be asked while it is down.

Usage: e2e_testlab_fault_inject.py single <robot.exe> [interface]
       e2e_testlab_fault_inject.py joints <joint1.exe> <joint2.exe> <joint3.exe> [interface]
"""
import asyncio
import contextlib
import importlib.metadata
import os
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path
from typing import Dict, Iterator, List, Tuple

import can
from xaloqi import runner
from xaloqi.tester import UdsTester

from e2e_testlab_t1 import SocketCanBus

EXAMPLES = Path(__file__).resolve().parent.parent / "examples"
ROBOT = EXAMPLES / "robot_joint_controller_ecu"
ARM = EXAMPLES / "robot_arm_three_joints"
REQUEST = bytes.fromhex("05 31 01 FD F0 04")     # single frame: k_panic()


@contextlib.contextmanager
def ecus(*exes: str) -> Iterator[List[subprocess.Popen]]:
    """One process per executable, each in its own directory (flash.bin, fault_record.bin)."""
    env = dict(os.environ, EDS_BENCH_NO_PERMANENT="1")
    procs = []
    with tempfile.TemporaryDirectory(prefix="tl188-") as tmp:
        try:
            for n, exe in enumerate(exes, 1):
                cwd = Path(tmp) / str(n)
                cwd.mkdir()
                procs.append(subprocess.Popen([os.path.abspath(exe)], cwd=cwd, env=env,
                                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
            yield procs
        finally:
            for p in procs:
                p.kill()
                p.wait()


def run_job(campaign: Path, job: str, configs: Dict[str, Path], interface: str) -> runner.JobResult:
    """One job, the way testlab-run runs it. `configs`: ECU name -> its YAML; the first is the default."""
    loaded = {name: runner.load_yaml(str(p)) for name, p in configs.items()}
    first = next(iter(configs))
    config = runner.merge_configs(loaded[first], runner.load_yaml(str(campaign)))
    errors = runner.validate_job_schema(job, config["jobs"][job], known_ecus=set(configs))
    if errors:
        sys.exit("\n".join(errors))

    async def go() -> runner.JobResult:
        async with contextlib.AsyncExitStack() as stack:
            testers = {}
            for name, c in loaded.items():
                bus = SocketCanBus(interface)
                stack.push_async_callback(bus.close)
                testers[name] = await stack.enter_async_context(UdsTester(
                    bus, rx_id=int(str(c["can"]["tx_can_id"]), 0),      # the ECU's TX is our RX
                    tx_id=int(str(c["can"]["rx_can_id"]), 0), timeout=0.5, keepalive=False))
            executor = runner.CampaignExecutor(config, str(configs[first]), testers[first], False,
                                               testers=testers if len(testers) > 1 else None)
            return await executor.execute_job(job)

    return asyncio.run(go())


def check(cond: bool, what: str) -> bool:
    print(("PASS  " if cond else "FAIL  ") + what)
    return cond


def recovery(result: runner.JobResult) -> str:
    """An upper bound: inject_fault itself waits the tester's 500 ms for silence."""
    ms = [s.params["recovery_ms"] for s in result.steps if s.params.get("measured_from") == "inject_fault"]
    return f"the ECU answered UDS again within {ms[0]:.0f} ms" if ms else "the ECU did not come back"


def single(exe: str, interface: str) -> bool:
    campaign = ROBOT / "testlab" / "fault_injection.yaml"
    configs = {"robot": ROBOT / "diagnostics_config.yaml"}
    ok = True
    with ecus(exe) as (ecu,):
        for job in ("kernel_panic", "kernel_oops", "stack_check_fail"):
            result = run_job(campaign, job, configs, interface)
            ok &= check(result.success, f"{job}: {result.summary}, {recovery(result)}")
        result = run_job(campaign, "null_call", configs, interface)
        last = result.steps[-1]
        ok &= check(not result.success and last.action == "inject_fault" and last.nrc == 0x31,
                    f"null_call: the job fails at {last.action} ({last.error}), "
                    "as native_sim cannot raise it")
        ok &= check(ecu.poll() is None, "the same process is still running")
    return ok


class Recorder(threading.Thread):
    """Every frame on the bus, with the time it was read."""

    def __init__(self, interface: str) -> None:
        super().__init__(daemon=True)
        self._bus = can.Bus(interface="socketcan", channel=interface)
        self._done = threading.Event()
        self.frames: List[Tuple[float, int, bytes]] = []

    def run(self) -> None:
        while not self._done.is_set():
            msg = self._bus.recv(0.1)
            if msg is not None:
                self.frames.append((msg.timestamp, msg.arbitration_id, bytes(msg.data)))

    def stop(self) -> None:
        time.sleep(0.2)
        self._done.set()
        self.join()
        self._bus.shutdown()


def joints(exes: List[str], interface: str) -> bool:
    configs = {f"joint{n}": ARM / f"joint{n}" / "diagnostics_config.yaml" for n in (1, 2, 3)}
    rsp = {name: int(str(runner.load_yaml(str(p))["can"]["tx_can_id"]), 0) for name, p in configs.items()}
    recorder = Recorder(interface)
    recorder.start()
    with ecus(*exes) as procs:
        result = run_job(ARM / "testlab" / "fault_joint2.yaml", "fault_joint2", configs, interface)
        alive = all(p.poll() is None for p in procs)
    recorder.stop()

    ok = check(result.success, f"fault_joint2: {result.summary}, {recovery(result)}")
    ok &= check(alive, "the three processes are still running")
    sent = [t for t, _, d in recorder.frames if d[:len(REQUEST)] == REQUEST]
    if not check(len(sent) == 1, "the fault request was on the bus once"):
        return False
    back = [t for t, i, _ in recorder.frames if i == rsp["joint2"] and t > sent[0]]
    if not check(bool(back), "joint 2 answered again"):
        return False
    for name in ("joint1", "joint3"):
        n = sum(1 for t, i, d in recorder.frames
                if i == rsp[name] and sent[0] < t < back[0] and d[0] >> 4 in (0, 1))
        ok &= check(n >= 2, f"{name}: {n} answers in the {(back[0] - sent[0]) * 1000:.0f} ms joint 2 was silent")
    return ok


def main() -> int:
    a = sys.argv[1:]
    if not (a and ((a[0] == "single" and len(a) in (2, 3)) or (a[0] == "joints" and len(a) in (4, 5)))):
        print(__doc__)
        return 2
    print(f"xaloqi-tester {importlib.metadata.version('xaloqi-tester')}")
    missing = {"inject_fault", "await_ecu"} - runner.VALID_ACTIONS
    if missing:
        print(f"FAIL: this xaloqi-tester has no {' or '.join(sorted(missing))} action")
        return 1
    if a[0] == "single":
        ok = single(a[1], a[2] if len(a) == 3 else "zcan0")
    else:
        ok = joints(a[1:4], a[4] if len(a) == 5 else "zcan0")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Runs TestLab's two T1 campaigns against EDS on native_sim over SocketCAN, with
the released free tester (xaloqi-tester from PyPI) and the campaign files of
the matching tag of the public xaloqi-testlab-core repository:

  records_power_cut.yaml  against examples/bms_ecu built with native_sim_nvs.conf:
                          job capture, SIGKILL the ECU, start it again in the
                          same directory (./flash.bin keeps NVM), job
                          after_power_cut                           (EDS#388)
  io_control_s3.yaml      against examples/robot_joint_controller_ecu, with no
                          TesterPresent so S3 runs out: I/O control is handed
                          back                                      (EDS#654)

The wheel does not ship the campaign files, and the shipped SocketCAN transport
is a TestLab Pro one, so this script gives the free UdsTester a python-can
adapter (as e2e_response_pending.py does) and drives the runner's
CampaignExecutor itself. It uses xaloqi.runner internals, so the tester version
is pinned in CI.

Usage: e2e_testlab_t1.py <bms_ecu zephyr.exe> <robot zephyr.exe> <campaign dir> [interface]
  <campaign dir> is examples/dtcs of xaloqi-testlab-core at the tag of the
  installed xaloqi-tester. The interface (default zcan0) must exist and be up.
"""
import asyncio
import os
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Optional, Tuple

import can
from xaloqi import runner
from xaloqi.tester import UdsTester
from xaloqi.tester.transport.base import CanBus

REPO = Path(__file__).resolve().parent.parent
BMS_CONFIG = REPO / "examples" / "bms_ecu" / "diagnostics_config.yaml"
ROBOT_CONFIG = REPO / "examples" / "robot_joint_controller_ecu" / "diagnostics_config.yaml"
BOOT_S = 2.0


class SocketCanBus(CanBus):
    """Minimal python-can adapter for the free tester's CanBus interface."""

    def __init__(self, channel: str) -> None:
        self._bus = can.Bus(interface="socketcan", channel=channel, receive_own_messages=False)

    async def send(self, arbitration_id: int, data: bytes) -> None:
        msg = can.Message(arbitration_id=arbitration_id, data=data, is_extended_id=False)
        await asyncio.get_running_loop().run_in_executor(None, self._bus.send, msg)

    async def recv(self, timeout: float) -> Optional[Tuple[int, bytes]]:
        msg = await asyncio.get_running_loop().run_in_executor(None, self._bus.recv, timeout)
        if msg is None:
            return None
        return msg.arbitration_id, bytes(msg.data)

    async def close(self) -> None:
        self._bus.shutdown()


def run_job(config_path: Path, campaign_path: Path, job: str, interface: str,
            keepalive: bool) -> bool:
    """One job of one campaign, the way `testlab-run --job` runs it."""
    diagnostics = runner.load_yaml(str(config_path))
    config = runner.merge_configs(diagnostics, runner.load_yaml(str(campaign_path)))
    can_section = diagnostics.get("can", {})
    rx_id = int(str(can_section["rx_can_id"]), 0)   # ECU's receive ID: the tester sends here
    tx_id = int(str(can_section["tx_can_id"]), 0)

    async def go():
        async with UdsTester(SocketCanBus(interface), rx_id=tx_id, tx_id=rx_id,
                             timeout=1.0, keepalive=keepalive) as tester:
            executor = runner.CampaignExecutor(config, str(config_path), tester, False)
            return await executor.execute_job(job)

    result = asyncio.run(go())
    for step in result.steps:
        print(f"    {'ok  ' if step.success else 'FAIL'} {step.action}"
              + ("" if step.success else f": {step.error}"))
    print(f"  {campaign_path.name} / {job}: {'PASS' if result.success else 'FAIL'}")
    return result.success


def start(exe: Path, cwd: str) -> subprocess.Popen:
    proc = subprocess.Popen([str(exe)], cwd=cwd, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL, start_new_session=True)
    time.sleep(BOOT_S)
    if proc.poll() is not None:
        sys.exit(f"{exe} exited at start with code {proc.returncode}")
    return proc


def stop(proc: subprocess.Popen) -> None:
    if proc.poll() is None:
        os.killpg(proc.pid, signal.SIGKILL)
    proc.wait()


def records_power_cut(exe: Path, campaigns: Path, interface: str) -> bool:
    print("records_power_cut.yaml, examples/bms_ecu:")
    campaign = campaigns / "records_power_cut.yaml"
    with tempfile.TemporaryDirectory() as work:
        ecu = start(exe, work)
        try:
            ok = run_job(BMS_CONFIG, campaign, "capture", interface, True)
        finally:
            stop(ecu)                      # SIGKILL: nothing runs a controlled flush
        if not ok:
            return False
        print("  power cut: ECU killed, restarting in the same directory")
        ecu = start(exe, work)
        try:
            return run_job(BMS_CONFIG, campaign, "after_power_cut", interface, True)
        finally:
            stop(ecu)


def io_control_s3(exe: Path, campaigns: Path, interface: str) -> bool:
    print("io_control_s3.yaml, examples/robot_joint_controller_ecu:")
    with tempfile.TemporaryDirectory() as work:
        ecu = start(exe, work)
        try:
            # No TesterPresent: S3 (5 s) has to run out during the campaign's delay.
            return run_job(ROBOT_CONFIG, campaigns / "io_control_s3.yaml", "io_control_s3",
                           interface, False)
        finally:
            stop(ecu)


def main() -> int:
    if len(sys.argv) not in (4, 5):
        print(__doc__)
        return 2
    bms, robot, campaigns = (Path(a).resolve() for a in sys.argv[1:4])
    interface = sys.argv[4] if len(sys.argv) == 5 else "zcan0"
    import importlib.metadata
    print(f"xaloqi-tester {importlib.metadata.version('xaloqi-tester')}")
    results = [records_power_cut(bms, campaigns, interface),
               io_control_s3(robot, campaigns, interface)]
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())

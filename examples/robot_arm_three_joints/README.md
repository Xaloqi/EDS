# Three-Joint Arm Example — Xaloqi EDS

**Three joint controllers from one template · one CAN bus · Zephyr, `native_sim`**

A robot arm has one controller per joint. This example builds three of them from
[`robot_joint_controller_ecu`](../robot_joint_controller_ecu/): the same firmware and the same
diagnostics, with a YAML per joint that differs only in its name, its CAN IDs and its controller
serial. The three YAMLs are generated from the single-joint example's YAML, so a change to the
template reaches every joint.

**What is verified, and what is not:** this has only run on `native_sim`, three processes on one
virtual CAN interface. No physical joint, motor, encoder or MCU board has been used. The joints are
the simulation in `robot_joint_controller_ecu/src/joint_sim.c`.

---

## What this example contains

```
robot_arm_three_joints/
├── joints.yaml                  what differs per joint (name, CAN IDs, controller serial)
├── make_joints.py               template + joints.yaml -> joint<N>/diagnostics_config.yaml
├── joint1/ joint2/ joint3/      each: diagnostics_config.yaml (generated, do not edit) + generated/
└── testlab/campaign.yaml        one TestLab campaign, run once per joint
```

There is no `src/` or `CMakeLists.txt` here: each joint is a build of
`robot_joint_controller_ecu` with `-DROBOT_JOINT_CONFIG_DIR` pointing at the joint's directory.

| Joint | ECU name | Request | Response | Periodic (0x2A) | 0xF18C |
|---|---|---|---|---|---|
| 1 | RobotArmJoint1 | 0x7E1 | 0x7E9 | 0x5E9 | `JC-ARM01` |
| 2 | RobotArmJoint2 | 0x7E2 | 0x7EA | 0x5EA | `JC-ARM02` |
| 3 | RobotArmJoint3 | 0x7E3 | 0x7EB | 0x5EB | `JC-ARM03` |

All three also answer the functional request 0x7DF. The single-joint example keeps 0x7E0/0x7E8, so
all four can share one bus. Each joint has its own fault memory: DTC 0xA00101 on joint 2 says
nothing about joints 1 and 3.

## Building

Three builds of the same app, one per joint (the committed `generated/` is used, so no licence or
`pyyaml`/`jinja2` is needed):

```bash
EX=<eds>/examples/robot_joint_controller_ecu
for n in 1 2 3; do
  west build -p always -b native_sim -d build-joint$n $EX -- -DDIAG_SKIP_CODEGEN=ON \
    -DROBOT_JOINT_CONFIG_DIR=<eds>/examples/robot_arm_three_joints/joint$n \
    -DEXTRA_CONF_FILE=$EX/boards/native_sim/native_sim_socketcan.conf \
    -DDTC_OVERLAY_FILE=$EX/boards/native_sim/native_sim_socketcan.overlay
done
```

## Run them and query them from the host

Without root, a user + network namespace gives you a `zcan0`; run the three ECUs and the tester in
the same namespace:

```bash
unshare -rn bash -c '
  ip link add zcan0 type vcan && ip link set zcan0 up
  for n in 1 2 3; do (mkdir -p j$n && cd j$n && exec ../build-joint$n/zephyr/zephyr.exe) & done
  sleep 1
  stdbuf -oL isotprecv -l -s 7E2 -d 7EA zcan0 &
  sleep 0.3
  echo "22 F1 8C" | isotpsend -s 7E2 -d 7EA zcan0    # joint 2: JC-ARM02
  sleep 1; kill %4 %1 %2 %3'
```

`scripts/smoke_robot_arm_three_joints.py` does this end to end: each joint answers on its own IDs
with its own serial and no other joint answers, a functional `3E 00` gets exactly three answers,
and a fault set on joint 2 only shows in joint 2's `0x19 0x02` and heals. CI runs it
(`example-robot-arm-three-joints`):

```bash
unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
  python3 scripts/smoke_robot_arm_three_joints.py build-joint1/zephyr/zephyr.exe \
    build-joint2/zephyr/zephyr.exe build-joint3/zephyr/zephyr.exe zcan0'
```

**Faults on demand.** On `native_sim` each joint takes `-joint_fault=<auto|on|off>` and
`-joint_fault_file=<path>` (a file holding `auto`, `on` or `off`, read every 100 ms). `on` holds the
motor at 100 °C, so DTC 0xA00101 is set at once instead of 56 s after boot; `off` holds it at 30 °C,
so the DTC heals (testFailed clears, confirmedDTC stays). See the single-joint README.

## The TestLab campaign (VirtualBus)

`testlab/campaign.yaml` is written once and run against each joint's YAML with the free
`xaloqi-tester`. `--virtual --sim-from-config` runs TestLab's simulated ECU, built from that YAML,
on its in-process bus: no CAN interface and no firmware.

```bash
pip install xaloqi-tester
for n in 1 2 3; do
  testlab-run --config examples/robot_arm_three_joints/joint$n/diagnostics_config.yaml \
              --campaign examples/robot_arm_three_joints/testlab/campaign.yaml \
              --job joint --virtual --sim-from-config
done
```

It reads the identity and live DIDs, checks the calibration write gate (refused in the default
session, then refused without security access, then accepted at level 1 and read back) and starts
routine 0xFF00. It shows that the three YAMLs carry the template's diagnostics and that one
campaign covers every joint. It does not exercise the firmware: the simulated ECU answers from the
YAML. CI runs it in the same job.

### A fault in one joint

`testlab/fault_joint2.yaml` raises a `k_panic()` in joint 2 (bench option `DIAG_BENCH_FAULT_INJECT`, **not for
production**). Joints 1 and 3 must answer while joint 2 is down; then joint 2 must answer again and report DTC
0xD00100, and the other two must not. It needs xaloqi-tester 1.10.0 or later. `scripts/e2e_testlab_fault_inject.py joints`
runs it on native_sim and checks the order of the frames on the bus. Joint 2 is built with a 1 s boot delay for this,
because a native_sim process is back in about 0.1 s.

## From the YAML to ROS 2

Each joint's `codegen --description` output is what the ROS 2 bridge
([Xaloqi/eds-ros2-diagnostics](https://github.com/Xaloqi/eds-ros2-diagnostics)) reads to publish
that joint's fault memory and DIDs on `/diagnostics`. The bridge repository has a launch file for
these three joints and the walk-through, "From YAML to /diagnostics".

## Changing a joint, or the template

1. Edit `joints.yaml` (per-joint values) or `../robot_joint_controller_ecu/diagnostics_config.yaml`
   (everything else). Do not edit `joint<N>/diagnostics_config.yaml`: it is generated.
2. `python3 examples/robot_arm_three_joints/make_joints.py`
3. Regenerate each joint's `generated/` with the Developer licence:

```bash
for n in 1 2 3; do
  python3 tools/codegen.py --config examples/robot_arm_three_joints/joint$n/diagnostics_config.yaml \
                           --out    examples/robot_arm_three_joints/joint$n/generated/ \
                           --safety-wrappers --asil-level B --no-manifest
done
```

`tests/test_robot_arm_three_joints.py` fails when a joint's YAML is not what the template gives, when
two CAN IDs collide, or when a joint's `generated_config.h` carries other IDs than its YAML.

---

## Test boundary

- **Verified:** on `native_sim`, three processes on one `vcan`: each joint's own IDs and serial, a
  functional request answered by all three, per-joint fault memory, a fault set and healed on one
  joint. The TestLab campaign over VirtualBus against each joint's YAML. The YAMLs match the
  template.
- **Not verified:** any hardware, any physical CAN bus, more than three joints, bus load with all
  three streaming periodic DIDs at once.

---

## Availability

Free to build, run and study. The example is Apache-2.0; the EDS runtime it links is GPL v2.
Regenerating `generated/` from a changed YAML needs a **Developer** licence
([xaloqi.com](https://xaloqi.com)); shipping the runtime in proprietary firmware needs a commercial
licence. See the repository README, "Open-core".

---

See also: [`examples/robot_joint_controller_ecu/`](../robot_joint_controller_ecu/) — the template and the joint simulation.

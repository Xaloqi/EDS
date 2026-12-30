---
name: eds-native-sim-check
description: Check an Xaloqi EDS diagnostic configuration (diagnostics_config.yaml) with the free tools. Validate the YAML, run a campaign against the free tester's simulator, build an EDS example for native_sim, test it over virtual CAN, and read a release's evidence manifest. Use it when asked to check, test or run an EDS ECU configuration or example without hardware.
---

# EDS native_sim check

Use this skill to check an EDS ECU configuration without hardware. Everything it
runs is free: the EDS runtime (GPL-2.0), its examples with their committed
generated C (Apache-2.0), and the tester `xaloqi-tester` (Apache-2.0, PyPI).

To run steps 2 and 3 in a repository's CI, and steps 4 and 5 when it has generated C, use the [EDS conformance Action](https://github.com/Xaloqi/xaloqi-compatibility-tests#eds-conformance-in-your-ci-github-action).

## What it cannot do

- **Generate C from a YAML.** `tools/codegen.py` needs an EDS Developer licence.
  If the user's YAML is new or changed, the committed C of an example no longer
  matches it. Run steps 1 to 3 on their YAML, then stop and tell them that
  generating and building their own ECU needs the licence (see
  `COMMERCIAL_NOTICE.md`). Do not edit generated C by hand, do not copy
  templates from elsewhere, and do not bypass the licence check.
- **Run a campaign over real CAN or DoIP.** The tester's SocketCAN and DoIP
  campaign transports are TestLab Pro. Here, campaigns run against the
  simulator (step 3), and the native_sim build gets the free conformance
  vectors over virtual CAN (step 5).
- **Run codegen's own validation and safety rules.** These are part of the
  licensed toolchain. Step 2 checks only the structure.

## Before you start

You need Linux with `git`, `python3` (3.11 or later) with `venv`, `gcc` and
`g++` with multilib, `cmake`, `ninja`, `device-tree-compiler`, `iproute2` and
`curl`. For step 5 you also need the `vcan` kernel module, and either root with
CAP_NET_ADMIN or unprivileged user namespaces. On Ubuntu 24.04 as root:

```bash
apt-get update -qq && apt-get install -y --no-install-recommends git python3 python3-venv \
  gcc g++ gcc-multilib g++-multilib cmake ninja-build device-tree-compiler iproute2 curl \
  ca-certificates file make xz-utils
```

Run every step from the same shell. `EDS` is the EDS checkout. The west
workspace is its parent directory. `EXAMPLE` is a folder under `examples/`.
`CONFIG` is the YAML to check, by default the example's own.

```bash
EDS="${EDS:-$PWD/EDS}"
[ -d "$EDS/.git" ] || git clone --depth 1 https://github.com/Xaloqi/EDS.git "$EDS"
EXAMPLE="${EXAMPLE:-basic_ecu}"
CONFIG="${CONFIG:-$EDS/examples/$EXAMPLE/diagnostics_config.yaml}"
SKILL="$EDS/extras/agent-skill/scripts"
WS="$(dirname "$EDS")"
```

## Steps

1. **Set up.** This makes a west workspace (Zephyr and modules, a few minutes)
   and a venv `$WS/.venv` with west and `xaloqi-tester`:

   ```bash
   bash "$SKILL/setup.sh" "$EDS"
   ```

2. **Validate the YAML.** It checks the structure: the `can:` and `dids:`
   sections, the CAN IDs, and that DID IDs are unique and well formed. Then the
   tester builds its simulator from the YAML and reads every readable DID in
   its session. Exit 0 means OK. Otherwise it prints each problem with its
   path:

   ```bash
   bash "$SKILL/validate.sh" "$EDS" "$CONFIG"
   ```

3. **Run a campaign.** It writes `$WS/reports/run.json`, plus `junit.xml` when
   the tester has `--junit`. Pass your own campaign YAML as the third argument;
   without one, a campaign is made from the YAML:

   ```bash
   bash "$SKILL/run_campaign.sh" "$EDS" "$CONFIG"
   ```

   If `$CONFIG` is not an example's own YAML, stop here (see "What it cannot do").

4. **Build the example for native_sim.** The build uses the committed generated
   C. It exits 3 with `STOP` if the example has none:

   ```bash
   bash "$SKILL/build_native_sim.sh" "$EDS" "$EXAMPLE"
   ```

5. **Test the build over virtual CAN.** This starts `zephyr.exe` on `zcan0` and
   runs the tester's ISO-TP and UDS conformance vectors against it:

   ```bash
   bash "$SKILL/test_native_sim.sh" "$EDS" "$WS/build/$EXAMPLE/zephyr/zephyr.exe" "$EDS/examples/$EXAMPLE/diagnostics_config.yaml"
   ```

6. **Read the release evidence.** This prints `evidence.json` of an EDS
   release (default: latest): its version, commit, and each evidence file with
   its sha256. `--verify` also downloads each file and checks it:

   ```bash
   . "$WS/.venv/bin/activate" && python3 "$SKILL/read_evidence.py" latest
   ```

## Reading the results

- A step that exits non-zero has failed. Report its output as it is. Do not
  retry with changed checks to make it pass.
- `skipped` vectors in step 5 need a fixture that the example does not have,
  for example a DID or routine that only a test build registers. They are not
  failures.
- Report what ran and what passed. Do not call the ECU safe, secure or
  certified. The evidence in step 6 is what the release itself published.

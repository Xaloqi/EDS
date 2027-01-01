# Xaloqi EDS — Installation Guide

> **This file is for commercial license customers.** It is included in the Developer and
> Professional ZIP archives and describes how to install the toolchain files into your EDS
> repo. Community users cloning the public repo can ignore this file.

**Product:** Xaloqi EDS (Xaloqi Embedded Diagnostic Suite)  
**Version:** v1.39.0  
**Support:** contact@xaloqi.com

---

## What you have

This ZIP delivers the commercial toolchain for Xaloqi EDS.  
It installs by extracting into the public EDS repo you already cloned.

**Developer tier includes:**
- 18 Jinja2 code generation templates (the generation engine)
- SOVD Bridge: `--sovd` flag generates `sovd_cda.json` from any `diagnostics_config.yaml` (SOVD-inspired naming, not a conformant ASAM SOVD / ISO 17978-3 capability description)
- `testgen.py` — pytest + CANoe CAPL test suite generator
- `arxml_parser.py` — AUTOSAR 4.x ECU Extract ARXML → `diagnostics_config.yaml` importer (stdlib only, no deps)
- `mcp_server.py` — AI assistant integration (Claude, Cursor, Copilot)
- `eds_ai.py` — AI CLI: generate configs from plain English, explain NRC failures, check configs against the EDS safety rules
- `_license.py` — offline license verification module
- React/TypeScript GUI dashboard + WebSocket bridge
- VS Code extension (YAML validation, hover docs, Run Codegen)
- Full codegen support for the 7 specialist ECU examples (BMS, Motor
  Controller, ARDEP, Sensor, SafeBoot, Robotics, Sensor FreeRTOS). The
  examples themselves are in the public repo; what the ZIP adds is the
  engine that regenerates their `generated/` output from YAML.

**Professional tier adds:**
- Integration test harness (`harness/`) — 68 C tests against the full UDS stack
- Safety documentation package (`safety_docs/`):
  - Safety Manual EDS-SM-001 Rev 1.10 (PDF)
  - Hazard Analysis and Risk Assessment (EDS-HARA-001)
  - Tool Qualification Argument (EDS-TQA-001)
  - Requirements Traceability Matrix — every requirement with its ASIL, implementation, tests and coverage status
  - MISRA C:2012 Deviation Log — 43 deviations, 0 open violations
  - Security Integration Guide
  - ISO/SAE 21434 work products for EDS as a component developed out of context (drafts): TARA input
    (EDS-TARA-001), cybersecurity requirements (EDS-CSR-001), cybersecurity manual (EDS-CSM-001)
  - Customer Notice (integration responsibilities, ASIL-B candidate status)

---

## Step 1 — Clone the public repo (skip if already done)

```bash
git clone https://github.com/Xaloqi/EDS
cd EDS
```

Verify you are on the correct version:

```bash
git checkout v1.39.0
```

---

## Step 2 — Extract this ZIP into the repo root

```bash
# From the EDS repo root:
unzip -o /path/to/xaloqi-eds-developer-v1.39.0.zip

# Or for Professional:
unzip -o /path/to/xaloqi-eds-professional-v1.39.0.zip
```

The `-o` flag overwrites existing files without prompting — required when updating an existing installation.

> **Upgrading a clone made before 2026-07-06?** Earlier repo revisions contained
> `tools/templates`, `tools/testgen.py`, `tools/_license.py`, and `harness` as
> symbolic links, which caused `unzip -o` to fail with
> `checkdir error: cannot create tools/templates: File exists`. If you see that
> error, remove the stale links once and re-extract:
>
> ```bash
> rm -f tools/templates tools/testgen.py tools/_license.py harness
> unzip -o /path/to/xaloqi-eds-developer-v1.39.0.zip
> ```

This extracts the toolchain files directly into the repo tree. No separate directory. After extraction you will have:

```
EDS/
├── tools/
│   ├── templates/      ← new
│   ├── testgen.py      ← new
│   ├── mcp_server.py   ← new
│   └── _license.py     ← new
├── gui/
│   ├── src/            ← new
│   └── server/bridge.py ← new
├── ide/
│   └── vscode-extension/ ← new
├── examples/
│   ├── bms_ecu/        ← new
│   ├── motor_controller_ecu/ ← new
│   ├── ardep_ecu/      ← new
│   ├── sensor_ecu/     ← new
│   ├── safeboot_ecu/   ← new
│   ├── robot_joint_controller_ecu/ ← new
│   └── sensor_ecu_freertos/ ← new
├── harness/            ← new (Professional only)
└── safety_docs/        ← new (Professional only)
```

---

## Step 3 — Install Python dependencies

```bash
pip install pyyaml jinja2 cryptography PyJWT
```

For the test suite and MCP server:

```bash
pip install pytest python-can
```

For `eds_ai.py` (AI configuration assistant):

```bash
pip install anthropic
```

`tools/requirements.txt` lists everything the Python toolchain needs —
codegen, testgen, license verification and `eds_ai.py`:

```bash
pip install -r tools/requirements.txt
```

> `python-can` is **not** in that file — it is only needed to drive a real
> CAN interface (`--can-interface=can0`), not to generate code or to run
> the generated suite against the simulator. Install it separately if you
> need it: `pip install python-can`.

> **Note for Ubuntu 23.04+ / Debian 12+ users:** if `pip install` fails with
> `externally-managed-environment`, either use a virtual environment
> (`python3 -m venv .venv && source .venv/bin/activate`) or add
> `--break-system-packages` to the pip command.

---

## Step 4 — Activate your license key

Your license key was delivered in the purchase email. Install it:

```bash
python3 tools/activate.py --key YOUR-LICENSE-KEY-HERE
```

The key is stored at `~/.xaloqi/license.key`.  
Alternatively, set the environment variable: `export XALOQI_LICENSE_KEY=YOUR-KEY`.

Verify activation:

```bash
python3 tools/activate.py --check
```

`--status` is accepted as an alias for `--check`, and
`--key ... --quiet` installs a key without printing anything (for CI and
automation).

Expected output:

```
License source: /home/you/.xaloqi/license.key

============================================================
  Xaloqi EDS — License Status
============================================================
  Status   : OK
  Email    : engineer@yourcompany.com
  Tier     : Developer          (or: Professional)
  Expires  : 2027-04-21
  Days left: 365
============================================================
```

---

## Step 5 — Verify: run codegen on the BMS example

```bash
python3 tools/codegen.py \
  --config examples/bms_ecu/diagnostics_config.yaml \
  --out    examples/bms_ecu/generated/ \
  --safety-wrappers --asil-level B --test-gen
```

Optional: add `--sovd` to the **same** command to also generate the SOVD CDA
(`sovd_cda.json`) for Eclipse SDV / OEM SOVD clients:

```bash
python3 tools/codegen.py \
  --config examples/bms_ecu/diagnostics_config.yaml \
  --out    examples/bms_ecu/generated/ \
  --safety-wrappers --asil-level B --test-gen --sovd
```

> **Each run describes `--out` completely.** codegen removes files a
> previous run wrote into the same directory that this run does not
> produce (EDS#292), so a second run without `--test-gen` deletes the test
> suite Step 6 runs. Pass every output flag you want in one command.

Expected output:

```
========================================================================
  Xaloqi EDS — Code Generator v1.39.0
========================================================================
  Config   : examples/bms_ecu/diagnostics_config.yaml
  ...
[1/5] Config loaded  — <N> DID(s), <N> DTC(s).
[2/5] Base validation passed.
[2B]  EDS safety rules: passed (ASIL-B-oriented checks).
[3/5] Rendering standard templates...
  [OK]     generated/generated_config.h
  [OK]     generated/did_handlers.h
  [OK]     generated/did_handlers.c
  [OK]     generated/uds_init.h
  [OK]     generated/uds_init.c
  [OK]     generated/dtc_config.h
  ... (6 standard files, then 3 safety wrapper files and 2 routine
       handler files)
[5/5] Writing manifest...

========================================================================
  Generation complete.
========================================================================
```

---

## Step 6 — Run the generated test suite

```bash
cd examples/bms_ecu/generated/tests
pytest . -v --can-interface=simulator
```

**Developer-tier customers: expect most of these tests to *skip*, not
fail.** The generated suite's `conftest.py` drives the CAN interface via
the separate `xaloqi-tester` package, which ships with **TestLab**, not
the Developer/Professional EDS overlay — a Developer-only install
correctly generates the pytest files (codegen succeeded, the license key
is valid) but has nothing installed to actually execute them against a
CAN interface, so pytest collects the suite and reports skips rather
than failures. That's expected, not broken. What Step 6 *does* verify
standalone at the Developer tier: codegen completed, the generated C
compiles, and the test suite itself is well-formed and collectible. To
see the tests actually run and pass end-to-end, install TestLab
(`pip install xaloqi-tester`; it is free and Apache-2.0, and it is not part
of any EDS ZIP — Professional-tier customers do not get it automatically
either) — it's what "All tests should pass" below assumes.

With `xaloqi-tester` installed: all tests should pass. This validates
the generated code, the license key, and the testgen pipeline in one
command.

---

## Optional: VS Code extension

Install the pre-built extension:

```bash
code --install-extension redhat.vscode-yaml   # dependency: schema validation is served by the Red Hat YAML extension
code --install-extension ide/vscode-extension/eds-diagnostics-*.vsix
```

Or open `ide/vscode-extension/` in VS Code and press F5 to run in development mode.

Features:
- YAML schema validation as you type
- Hover documentation for every YAML field
- Command palette: `EDS: Run Codegen` — one-click generation
- Inline error messages for violations of the ASIL-B-oriented rules in your config

---

## Optional: GUI dashboard

Start the dashboard in demo mode (no hardware required):

```bash
cd gui
npm install       # first time only
bash start-demo.sh
```

Open `http://localhost:3000`. The demo bridge simulates a live ECU with sensor data.

For real hardware, connect your ECU via CAN and run:

```bash
cd gui
bash start-can.sh
```

---

## Optional: TestLab AI — job result analysis and reporting

`testlab.py` analyses the JSON files produced by `jobrunner.py --json` and generates terminal summaries, trend tables, HTML reports, and regression diffs. No ECU connection required — it works entirely from saved results files.

### Analyse a single run

```bash
python3 tools/testlab.py analyze \
    --results results/sensor_ecu_20260501_090000.json
```

Add `--explain-failures` to call `eds_ai.py` for each failed step that has an NRC (requires `ANTHROPIC_API_KEY`):

```bash
python3 tools/testlab.py analyze \
    --results results/sensor_ecu_20260501_090000.json \
    --config  examples/sensor_ecu/diagnostics_config.yaml \
    --explain-failures
```

### Generate an HTML report

Produces a single self-contained HTML file — no external dependencies, works offline:

```bash
python3 tools/testlab.py report \
    --results results/sensor_ecu_*.json \
    --config  examples/sensor_ecu/diagnostics_config.yaml \
    --out     reports/sensor_ecu_week_$(date +%V).html
```

When more than one results file is given, the report includes an inline SVG trend chart showing pass rate per step across all runs.

**Exit code reflects the underlying data, not just report generation:**
the HTML file is written either way, but `report` exits 1 if any run in
the results contains a failure (0 only if every run passed) — so it can
double as a simple CI gate on its own. If you chain a dedicated `compare`
step after it (see the CI integration example below), give the report step
`continue-on-error: true` so a failing run's report still gets uploaded
instead of the job stopping before `compare` ever runs.

### Compare two runs (regression diff)

Identifies which steps regressed (was passing, now failing), recovered, are new, or were removed:

```bash
python3 tools/testlab.py compare \
    --before results/run_before.json \
    --after  results/run_after.json \
    --out    reports/compare.html
```

Returns exit code 1 if any regressions are found — suitable for use as a CI gate.

### Show pass-rate trend across multiple runs

```bash
python3 tools/testlab.py trend \
    --results results/sensor_ecu_*.json
```

### CI integration example

Accumulate results in CI and generate a weekly report as a build artifact:

```yaml
# .github/workflows/weekly-diagnostics.yml
#
# The commercial tools (jobrunner.py, testlab.py, testgen.py, codegen.py,
# arxml_parser.py, mcp_server.py, eds_ai.py) each verify your licence before
# running. Store your key as a repository secret and expose it once, at
# workflow level, so every step below can see it:
#
#   env:
#     XALOQI_LICENSE_KEY: ${{ secrets.XALOQI_LICENSE_KEY }}
#
# Verification is entirely offline — no network call, nothing phones home.
# `--mode harness` additionally requires a Professional-tier key.
env:
  XALOQI_LICENSE_KEY: ${{ secrets.XALOQI_LICENSE_KEY }}

steps:
- name: Build the harness binary
  # build_harness.sh writes /tmp/harness_ecu_test_<example>
  # (override the path with OUTPUT=/path/to/binary).
  run: EXAMPLE=sensor_ecu bash build_harness.sh

- name: Run diagnostic jobs
  run: |
    python3 tools/jobrunner.py \
      --config examples/sensor_ecu/diagnostics_config.yaml \
      --all --mode harness \
      --binary /tmp/harness_ecu_test_sensor_ecu \
      --json results/sensor_ecu_$(date +%Y%m%d_%H%M%S).json

- name: Generate TestLab AI report
  # report's own exit code mirrors whether the underlying run(s) passed —
  # continue-on-error so a red run's report still gets uploaded and the
  # dedicated regression gate below still runs, instead of the job
  # stopping right here on exactly the build you most want the report for.
  continue-on-error: true
  run: |
    python3 tools/testlab.py report \
      --results results/sensor_ecu_*.json \
      --config  examples/sensor_ecu/diagnostics_config.yaml \
      --out     reports/weekly_$(date +%V).html

- name: Upload report
  if: always()
  uses: actions/upload-artifact@v4
  with:
    name: testlab-report-week-${{ env.WEEK }}
    path: reports/

- name: Fail on regressions (compare with last baseline)
  if: always()
  run: |
    python3 tools/testlab.py compare \
      --before results/baseline.json \
      --after  results/sensor_ecu_latest.json
```

---

## Optional: MCP server (AI assistant integration)

Connect Claude, Cursor, or Copilot to your EDS installation:

```bash
python3 tools/mcp_server.py
```

Exposed tools:
- `generate_did_config` — generate a DID YAML block from a description
- `run_codegen` — run codegen and return generated file paths
- `validate_asil_b` — check a YAML config against the ASIL-B-oriented rules
- `explain_uds_error` — decode any UDS NRC code with context

See `tools/templates/CLAUDE.md` for the full AI workflow context document.

---

## Optional: AI configuration assistant (eds_ai.py)

`eds_ai.py` wraps the Anthropic Claude API to provide three domain-specific commands. It requires a valid Xaloqi license key and your own Anthropic API key (billed directly to your Anthropic account — Xaloqi does not proxy or meter API calls).

### One-time setup

Store your Anthropic API key:

```bash
python3 tools/eds_ai.py setup --api-key sk-ant-YOUR-KEY-HERE
```

The key is stored at `~/.xaloqi/anthropic_api_key` with permissions `600`. Alternatively: `export ANTHROPIC_API_KEY=sk-ant-...`

Verify everything is configured:

```bash
python3 tools/eds_ai.py status
```

Expected output:

```
Xaloqi EDS AI Assistant v1.39.0

  License:      ✓ Valid (Developer tier, expires 2027-04-21)
  API key:      ✓ Set (ANTHROPIC_API_KEY)
  Connectivity: ✓ Anthropic API reachable
  Codegen:      ✓ tools/codegen.py found

Ready. Try: python3 tools/eds_ai.py generate "your ECU description"
```

### generate — create a config from plain English

```bash
python3 tools/eds_ai.py generate \
  "Battery management ECU with 8 cell voltages (0–5V), state of charge,
   pack temperature, and a cell balancing calibration routine.
   ASIL-B. Extended session requires security level 1 for writes."
```

Output is written to a derived path (e.g. `bms_ecu/diagnostics_config.yaml`). Override with `--out`:

```bash
python3 tools/eds_ai.py generate "Motor controller: speed, torque, fault status" \
  --out my_project/diagnostics_config.yaml
```

Generate and immediately run codegen in one step:

```bash
python3 tools/eds_ai.py generate "Simple ECU with VIN and serial number" \
  --run-codegen --codegen-out my_ecu/generated/
```

**Always review AI-generated YAML before committing it to production.** The tool validates the output through `codegen --dry-run` automatically and retries once on failure, but engineer sign-off is required before production use.

### explain — diagnose a UDS NRC failure

```bash
# Minimal: NRC + service
python3 tools/eds_ai.py explain --nrc 0x33 --service 0x27

# With DID and session context
python3 tools/eds_ai.py explain \
  --nrc 0x31 --service 0x2E --did 0xF190 --session extended

# With your actual config file for DID-specific analysis
python3 tools/eds_ai.py explain \
  --nrc 0x33 --service 0x27 \
  --config examples/bms_ecu/diagnostics_config.yaml
```

The NRC table (all standard ISO 14229 codes) is embedded in the tool. The command prints the NRC text first, with no network call and no API key, and then asks for the AI explanation. Without an API key (or without a connection) you keep the NRC text and a one-line note says the AI part was skipped; the exit code stays 0. The licence check still runs first.

### validate — review of a config file against the EDS safety rules

Two-pass review: structural (codegen dry-run) then AI semantic analysis.

```bash
python3 tools/eds_ai.py validate \
  --config examples/bms_ecu/diagnostics_config.yaml
```

Example output:

```
✓ Structural validation passed (codegen dry-run: 0 errors)

⚠  EDS safety rules advisory (1 item):

  1. DID 0xFD01 (cell_balance_target) — writable in extended session without
     security gating — add security_level_write: 1

Review these before running codegen for production use.
```

---

## Developer only: arxml_parser.py — AUTOSAR ARXML import

`tools/arxml_parser.py` converts an AUTOSAR 4.x ECU Extract ARXML file into a
`diagnostics_config.yaml` ready for `codegen.py`. No external dependencies.

**Typical use case:** your OEM supplied an ARXML file. Instead of re-entering all DIDs, DTCs,
and sessions by hand, import the ARXML and get a populated YAML in seconds — then review and run
codegen.

```bash
python3 tools/arxml_parser.py --input ecu_extract.arxml --output diagnostics_config.yaml
```

Every element the importer skips, clamps or defaults is named in a warning on stderr (a
`DATA-LENGTH` outside 1–64 is clamped, a duplicate DID ID is dropped), and an invalid DID or DTC ID
makes the import fail with exit code 1 instead of writing a YAML that codegen would reject. Read the
warnings and review the YAML before running codegen, particularly:

- `access` on DIDs defaults to `["read"]` — add `"write"` where needed
- `algorithm` on security levels defaults to `aes128_cmac` — confirm this matches your ECU
- Check that `data_length` values match your ECU's actual DID payloads

**Supported:** AUTOSAR 4.x ECU Extract ARXML. Not supported: AUTOSAR 3.x, full system ARXML.

---

## Professional only: safety documentation

The `safety_docs/` directory contains the complete ISO 26262-aligned documentation package:

| Document | File | Purpose |
|---|---|---|
| Safety Manual Rev 1.10 | `safety_docs/EDS_Safety_Manual_EDS-SM-001_Rev1.10.pdf` | Component safety manual — integration responsibilities, safety boundaries |
| HARA | `EDS-HARA-001.md` | 6 hazard events, ASIL decomposition argument |
| TQA | `EDS-TQA-001.md` | Tool qualification argument (TCL1 per ISO 26262-8 §11) |
| RTM | `EDS_Requirements_Traceability_Matrix.csv` | Every requirement with its ASIL, implementation files, tests and coverage status (COVERED / PARTIAL) — the CSV is the source of truth for its counts |
| MISRA log | `MISRA_DEVIATION_LOG.md` | 43 documented deviations, 0 open violations |
| Security guide | `SECURITY_INTEGRATION.md` | OEM key provisioning for AES-128-CMAC |
| Customer notice | `CUSTOMER_NOTICE.md` | ASIL-B candidate status, integrator responsibilities |

**Important:** These documents are ASIL-B *candidate* work products. They have not been independently assessed by a TÜV or other accredited body. An independent assessment is required before claiming certified ASIL-B status in a vehicle-level safety argument. See `CUSTOMER_NOTICE.md` for full detail.

---

## Professional only: integration test harness

The `harness/` directory contains a C-level integration test harness that exercises the full UDS stack end-to-end:

```bash
# Build and run all 68 integration tests:
bash build_harness.sh --run

# Build only (MISRA-clean flags):
bash build_harness.sh
```

The harness compiles `harness_main.c` + the full EDS stack under the full MISRA-relevant GCC warning set (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion`) and verifies zero warnings.

---

## Optional: verify the release evidence

From EDS 1.38 on, the public GitHub Release of each version carries `evidence.json` and the files it lists (gate
summary, MISRA report, coverage tracefile, conformance-vector logs, `sbom.json`, SPDX tarballs, mutation floor,
`PERFORMANCE.md`). To check that the files you download are the ones the release produced:

```bash
# From the EDS repo root; the tag is the release you installed:
mkdir -p ../eds-evidence
gh release download v1.39.0 --repo Xaloqi/EDS --dir ../eds-evidence
python3 scripts/gen_evidence_manifest.py --verify ../eds-evidence/evidence.json
```

`PASS: ... N files match` (exit 0) means every listed file has the size and SHA-256 the manifest records. A changed,
truncated or missing file prints `FAIL` and exits 1. Without `gh`, download the assets from the Release page into
one directory. With the `jsonschema` package installed, the manifest is also checked against
`schema/evidence.schema.json`.

Three of the files are the repository's own at the tag; to compare one, for example:
`git show v1.39.0:sbom.json | sha256sum` against the `sha256` of the `sbom` entry in `evidence.json`. The manifest is
not signed, and it does not judge a result: read the gate summary and the reports for that.

---

## Renewal

Your license renews annually. You will receive a renewal email before expiry.  
After renewal, re-activate with your new key:

```bash
python3 tools/activate.py --key YOUR-NEW-KEY
```

A 14-day grace period applies after expiry before codegen stops working.

---

## Support

**Email:** contact@xaloqi.com  
**Response time:** Developer — GitHub Issues and best-effort email, no
response-time guarantee. Professional — initial response within 5 business
days for issues affecting production use.  
These are the terms in `LICENSE_COMMERCIAL.txt` §Support, which governs.  
**License issues:** contact@xaloqi.com  

For MISRA or safety documentation questions (Professional), include your ECU project context and the specific requirement in question.

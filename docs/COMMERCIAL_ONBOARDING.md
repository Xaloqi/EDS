# Xaloqi EDS — Commercial License Onboarding

This guide is for customers who purchased a **Developer** or **Professional** license on Polar.
It covers what you received, how to activate your license, and how to verify everything works.

For general setup (Zephyr workspace, codegen basics, building examples) see
[GETTING_STARTED.md](GETTING_STARTED.md) first.

---

## What You Received

After purchase you will have received a download link containing a ZIP file.

### Developer license ZIP contents

```
xaloqi-eds-developer-vX.Y.Z.zip
├── tools/
│   ├── _license.py          ← License validation module (required for codegen)
│   ├── templates/           ← Jinja2 templates for all generated C/H files
│   └── ...                  ← testgen, ARXML importer, MCP server, AI CLI
├── gui/                     ← React/TypeScript live ECU dashboard + YAML configurator
├── ide/
│   └── vscode-extension/    ← VS Code extension (YAML validation, hover docs, Run Codegen)
├── examples/                ← Example ECUs
├── INSTALL.md               ← Installation steps and the full file list
└── YOUR_LICENSE_KEY.txt     ← Your personal JWT license key
```

### Professional license ZIP contents

Everything in Developer, plus:

```
xaloqi-eds-professional-vX.Y.Z.zip
├── harness/                 ← Integration test harness
└── safety_docs/             ← Safety documentation package
```

### TestLab (xaloqi-tester)

TestLab is a separate Python package — `pip install xaloqi-tester` — that provides
`CanBus` and `DoipBus` pytest fixtures for running the generated test suite against
**real compiled firmware** over a physical CAN interface or DoIP socket.
See [TESTLAB_GUIDE.md](TESTLAB_GUIDE.md) for installation and usage.

---

## Step 1 — Install the License Files

Copy `_license.py` and the `templates/` directory from the ZIP into your local EDS
`tools/` directory:

```bash
# From the extracted ZIP
cp _license.py    /path/to/eds-workspace/EDS/tools/
cp -r templates/  /path/to/eds-workspace/EDS/tools/

# Verify
ls EDS/tools/_license.py          # must exist
ls EDS/tools/templates/*.j2       # should list 10+ .j2 template files
```

> **Never commit `_license.py` or `YOUR_LICENSE_KEY.txt` to a public repository.**
> Add them to `.gitignore` if they are inside the repo directory.

---

## Step 2 — Activate Your License Key

Your key is in `YOUR_LICENSE_KEY.txt`. It is a JWT string starting with `eyJ`.

```bash
cd EDS
python3 tools/activate.py --key <paste-your-key-here>
```

On success you will see:

```
============================================================
  Xaloqi EDS — License Activated
============================================================
  Email    : your@email.com
  Tier     : Developer
  Expires  : 2027-05-20  (365 days remaining)
  Saved to : /home/you/.xaloqi/license.key
============================================================

  Run codegen to confirm activation:
    python3 tools/codegen.py --config diagnostics_config.yaml --out generated/
```

The key is stored at `~/.xaloqi/license.key`. It persists across shell sessions —
you only need to activate once per machine.

### Checking your license status

```bash
python3 tools/activate.py --check
```

### Removing a license (e.g. before transferring to a new machine)

```bash
python3 tools/activate.py --deactivate
```

---

## Step 3 — Verify Codegen Works

Run codegen on the `basic_ecu` example with `--safety-wrappers`:

```bash
python3 tools/codegen.py \
    --config  examples/basic_ecu/diagnostics_config.yaml \
    --out     examples/basic_ecu/generated/ \
    --safety-wrappers \
    --asil-level B
```

Expected output:

```
[codegen] License OK — Developer (365 days remaining)
[codegen] Loaded 5 DIDs, 3 DTCs, 3 routines
[codegen] Generated: examples/basic_ecu/generated/did_handlers.c
[codegen] Generated: examples/basic_ecu/generated/did_handlers.h
[codegen] Generated: examples/basic_ecu/generated/did_safety_wrappers.c
[codegen] Generated: examples/basic_ecu/generated/did_safety_wrappers.h
[codegen] Generated: examples/basic_ecu/generated/generated_config.h
[codegen] Generated: examples/basic_ecu/generated/safety_config.h
[codegen] Generated: examples/basic_ecu/generated/routine_handlers.c
[codegen] Generated: examples/basic_ecu/generated/routine_handlers.h
[codegen] Generated: examples/basic_ecu/generated/uds_init.c
[codegen] Generated: examples/basic_ecu/generated/uds_init.h
[codegen] Done.
```

If you see `[codegen] WARNING: No license found — running in community mode`, the key
was not found. Check the [Troubleshooting](#troubleshooting) section below.

> **Production key notice:** EDS ships with placeholder AES-128-CMAC keys in
> `core/uds_security_algo.c`. A compile-time gate (`CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY`)
> prevents accidental deployment — set it to `n` in your production `prj.conf` and inject
> real keys via `uds_security_algo_set_level_key()` before calling `uds_generated_init()`.
> Developer tier: see the inline comments in `core/uds_security_algo.c`.
> Professional tier: full OEM key injection and HSM offload procedure is in
> `safety_docs/SECURITY_INTEGRATION.md`.

---

## Developer Tier — SOVD CDA Output

The `--sovd` flag generates a `sovd_cda.json` alongside the standard C files — a flat
diagnostic-inventory document using SOVD-inspired field names. It is not a conformant
ASAM SOVD / ISO 17978-3 capability description (checked 2026-10-11 against the published
spec — see `tools/codegen.py`'s `build_sovd_cda()` docstring for the comparison), but
it's a useful, self-contained JSON summary for any tool that wants one:

```bash
python3 tools/codegen.py \
  --config examples/bms_ecu/diagnostics_config.yaml \
  --out    examples/bms_ecu/generated/ \
  --safety-wrappers --asil-level B --sovd
# → examples/bms_ecu/generated/sovd_cda.json
```

No additional dependencies required. The SOVD output is pure Python, no Jinja2 templates.

---

## Using Your License in CI / Docker

Set the `XALOQI_LICENSE_KEY` environment variable instead of the file:

```bash
export XALOQI_LICENSE_KEY=<your-key>
python3 tools/codegen.py --config config.yaml --out generated/ --safety-wrappers --asil-level B
```

In GitHub Actions:

```yaml
- name: Run codegen (commercial)
  env:
    XALOQI_LICENSE_KEY: ${{ secrets.XALOQI_LICENSE_KEY }}
  run: |
    python3 tools/codegen.py \
      --config examples/basic_ecu/diagnostics_config.yaml \
      --out    examples/basic_ecu/generated/ \
      --safety-wrappers --asil-level B
```

Store the key as a repository secret (`Settings → Secrets → Actions → New repository secret`,
name: `XALOQI_LICENSE_KEY`, value: the full JWT string).

---

## Tier Comparison

| Feature | Community (GPL) | Developer | Professional |
|---|:---:|:---:|:---:|
| UDS/ISO-TP C runtime stack | ✓ | ✓ | ✓ |
| `codegen.py` (community mode — no templates) | ✓ | ✓ | ✓ |
| `testgen.py` (pytest + CANoe CAPL generation) | — | ✓ | ✓ |
| Jinja2 templates (`--safety-wrappers`, ASIL-B-oriented output) | — | ✓ | ✓ |
| License key + offline activation | — | ✓ | ✓ |
| All 12 ECU examples with pre-committed generated output | ✓ | ✓ | ✓ |
| GUI YAML configurator + live ECU dashboard | — | ✓ | ✓ |
| VS Code extension (inline validation, Run Codegen) | — | ✓ | ✓ |
| Priority email support | — | — | ✓ |
| xaloqi-tester (TestLab, real hardware testing) | — | add-on | add-on |

> Community tier is the public GPL repo. It ships with pre-committed generated output for
> all 12 ECU examples so you can build and run firmware without a license — but you cannot
> regenerate the ASIL-B-oriented safety wrappers from your own YAML without a Developer or
> Professional key.

---

## What the Templates Unlock

Without a license codegen cannot run at all — the templates are the commercial
deliverable. With a Developer or Professional license:

| Generated file | Community | Licensed |
|---|:---:|:---:|
| `did_handlers.c/h` — DID lookup table | ✓ | ✓ |
| `generated_config.h` — timing + dimension macros | ✓ | ✓ |
| `did_safety_wrappers.c/h` — ASIL-B-oriented access validation | — | ✓ |
| `safety_config.h` — `GEN_ASIL_LEVEL`, session check flags | — | ✓ |
| `routine_handlers.c/h` — 0x31 RoutineControl dispatch | — | ✓ |
| `uds_init.c/h` — full init sequence with self-test (ISO 26262-6 §9.4.3) | — | ✓ |

The ASIL-B-oriented wrappers enforce session gates, security levels, and buffer-length checks on
every DID read/write — without them your application code calls the C handlers directly
with no diagnostic-layer protection.

---

## GUI Setup (Developer and Professional)

```bash
cd gui
npm ci
npm run dev          # starts http://localhost:5173

# In a second terminal: WebSocket bridge (connects GUI to running ECU)
python3 gui/server/bridge.py --mode demo    # demo mode — no ECU needed
```

Open `http://localhost:5173`. Click **⊕ CONFIG** in the left nav to open the YAML
configurator. The **⚙ GENERATE CODE** button calls `tools/codegen.py` via the bridge
and streams the output live.

For connecting to a real ECU binary, see the bridge `--help` output.

---

## VS Code Extension (Developer and Professional)

```bash
cd ide/vscode-extension
npm install
npx vsce package          # produces eds-diagnostics-x.y.z.vsix
code --install-extension eds-diagnostics-*.vsix
```

Open any `diagnostics_config.yaml` file in VS Code. You should see:
- Inline red squiggles for EDS safety rule violations, duplicate IDs, unknown enum values
- Hover documentation for every YAML key (ISO 14229-1 reference included)
- `Ctrl+Shift+P` → **EDS: Run Codegen** to regenerate without leaving the editor

---

## Troubleshooting

### `[codegen] WARNING: No license found — running in community mode`

codegen did not find a key. Check in order:
1. `~/.xaloqi/license.key` exists: `cat ~/.xaloqi/license.key`
2. `XALOQI_LICENSE_KEY` environment variable is set (if using env var mode)
3. `tools/_license.py` is present: `ls tools/_license.py`
4. Re-run activation: `python3 tools/activate.py --key <your-key>`

### `ERROR: tools/_license.py not found`

`_license.py` is not in `tools/`. Copy it from the ZIP:
```bash
cp /path/to/zip-contents/_license.py tools/
```

### `ERROR: License key JWT signature invalid`

The key may have been truncated during copy-paste. Copy the full string from
`YOUR_LICENSE_KEY.txt` — it begins with `eyJ` and is typically 300–500 characters long.
Do not add line breaks.

### `ModuleNotFoundError: No module named 'jwt'` or `'cryptography'`

```bash
pip install pyyaml jinja2 cryptography PyJWT
# or
pip install -r tools/requirements.txt
```

### License expired

Run `python3 tools/activate.py --check` to see days remaining and the grace period.
Renew at [https://xaloqi.com](https://xaloqi.com) to receive a new key, then activate
with the new key.

### Templates not found after copying

codegen looks for templates at `tools/templates/*.j2`. Verify:
```bash
ls tools/templates/*.j2 | head -5
```
If the directory is missing or empty, re-extract the ZIP and copy the `templates/`
folder to `tools/`.

---

## License Terms Summary

- **Per-seat:** one license key per developer workstation. CI usage (GitHub Actions,
  GitLab CI, Jenkins) counts as one seat per CI organization, not per runner.
- **No source distribution:** you may not redistribute `_license.py`, the Jinja2
  templates, or the GUI/VS Code extension source to third parties.
- **Generated output:** C files produced by codegen (everything in `generated/`) are
  yours — no restrictions on use, redistribution, or embedding in commercial firmware.
- **Annual renewal:** keys expire after 12 months. A 14-day grace period allows
  continued use while you renew.

For the full license text, see the `LICENSE_COMMERCIAL.txt` file included in your ZIP.

---

## Support

- **Email:** contact@xaloqi.com
- **Developer tier:** GitHub Issues and best-effort email, no response-time
  guarantee (`LICENSE_COMMERCIAL.txt` §Support)
- **GitHub Issues (community/bugs):** [github.com/Xaloqi/EDS/issues](https://github.com/Xaloqi/EDS/issues)
- **Professional tier:** priority email support — initial response within 5
  business days for issues affecting production use
  (`LICENSE_COMMERCIAL.txt` §Support)

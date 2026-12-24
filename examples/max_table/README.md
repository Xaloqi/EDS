# max_table: two examples at the table ceiling

Two configurations, each an existing example's own `diagnostics_config.yaml` with its tables
filled to the compiled ceiling: `UDS_MAX_DID_COUNT` (64) DIDs and `UDS_MAX_DTC_COUNT` (128) DTCs
(`core/uds_types.h`; `tools/codegen.py` refuses more). They exist for the WCET campaign of
[docs/PERFORMANCE.md](../../docs/PERFORMANCE.md) (EDS#796), so the dispatch cost at the largest
table can be measured instead of extrapolated. They are not product configurations.

| Directory | Application | Transport |
|---|---|---|
| `safeboot_ecu/` | [`examples/safeboot_ecu`](../safeboot_ecu/) | CAN (ISO-TP) |
| `basic_ecu_doip/` | [`examples/basic_ecu_doip`](../basic_ecu_doip/) | DoIP, through the diagnostic executor |

Each directory holds only a `diagnostics_config.yaml` and its `generated/` sources. The
application, the board files and the build options are the example's own. The example's DIDs and
DTCs come first, then filler DIDs (`0x4000` upwards: read-only, default session, 4 bytes) and
filler DTCs (`0xC10000` upwards). A read of an absent DID therefore passes all 64 entries, and
`0x19 0A` (supported DTCs) reports all 128.

## Build

Pass the directory with `-DDIAG_CONFIG_DIR` (`cmake/eds_config_override.cmake`), from the EDS
directory of a west workspace. These are the commands CI's `zephyr-stm32` job builds:

```sh
S=$PWD/examples/safeboot_ecu/boards/nucleo_h753zi
west build -b nucleo_h753zi -d build-max-can examples/safeboot_ecu -- \
    -DDIAG_SKIP_CODEGEN=ON -DDIAG_WCET_MEASURE=1 \
    -DDIAG_CONFIG_DIR=$PWD/examples/max_table/safeboot_ecu \
    "-DEXTRA_CONF_FILE=$S/nucleo_h753zi.conf" -DDTC_OVERLAY_FILE=$S/nucleo_h753zi.overlay

D=$PWD/examples/basic_ecu_doip/boards/nucleo_h753zi
west build -b nucleo_h753zi -d build-max-doip examples/basic_ecu_doip -- \
    -DDIAG_SKIP_CODEGEN=ON -DDIAG_WCET_MEASURE=1 \
    -DDIAG_CONFIG_DIR=$PWD/examples/max_table/basic_ecu_doip \
    "-DEXTRA_CONF_FILE=$D/nucleo_h753zi_doip.conf" \
    "-DDTC_OVERLAY_FILE=$PWD/boards/nucleo_h753zi/nucleo_h753zi.overlay" \
    "-DEXTRA_DTC_OVERLAY_FILE=$D/nucleo_h753zi_doip.overlay"
```

Leave out `-DDIAG_WCET_MEASURE=1` for an ordinary build. `basic_ecu_doip` at the ceiling also runs
on `native_sim` (`boards/native_sim/native_sim_doip.conf`); `safeboot_ecu` needs a board with
flash partitions.

## Regenerate

The yaml files are written by `tools/gen_max_table_config.py` from the examples' own yaml, and
`tests/test_gen_max_table_config.py` fails when they differ from what it writes today. When an
example's yaml changes, regenerate both the yaml and the `generated/` next to it. The second step
needs the codegen templates of a Developer or Professional licence, as for any example's
`generated/`:

```sh
for ex in safeboot_ecu basic_ecu_doip; do
  python3 tools/gen_max_table_config.py --base examples/$ex/diagnostics_config.yaml \
      --out examples/max_table/$ex/diagnostics_config.yaml
  python3 tools/codegen.py --config examples/max_table/$ex/diagnostics_config.yaml \
      --out examples/max_table/$ex/generated --safety-wrappers --asil-level B --no-manifest
done
```

These are the examples' own codegen flags, without `--test-gen`: the directories carry no
generated test suite.

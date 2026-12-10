# safeboot_freertos_ecu — FreeRTOS OTA DFU Example (Nucleo-H743ZI2)

UDS OTA firmware download over CAN on STM32H743ZI + FreeRTOS, booted by
MCUboot (RSA-2048 signature, anti-rollback by version; [#319](https://github.com/Xaloqi/EDS/issues/319)).

FreeRTOS companion to [`examples/safeboot_ecu/`](../safeboot_ecu/) (Zephyr + MCUboot).
Both use the same MCUboot configuration, built from the pinned Zephyr
workspace, and the same EDS image policy. MCUboot does not care which RTOS
the image runs.

> **Flash driver** based on work contributed by chenyurong22 (Siemens) in
> [GitHub issue #28](https://github.com/Xaloqi/EDS/issues/28). Thank you.

---

## What this example demonstrates

The complete UDS firmware download pipeline on a bare FreeRTOS target:

```
UDS tester (TestLab / CANoe / scan tool)
    │
    │  0x10 0x02     DiagnosticSessionControl → programmingSession
    │  0x27 0x01     SecurityAccess → RequestSeed
    │  0x27 0x02     SecurityAccess → SendKey (AES-128-CMAC)
    │  0x31 0xFF00   RoutineControl → CheckProgrammingPreconditions
    │  0x34          RequestDownload (erase Bank 2, returns maxBlockLen=256)
    │  0x36 ×N       TransferData (256-byte blocks, CRC-32 accumulated)
    │  0x37          RequestTransferExit (CRC-32, MCUboot header, SHA-256 TLV;
    │                then a test swap is armed in slot1's trailer)
    │  0x31 0xFF01   RoutineControl → VerifyOTASlotIntegrity (optional)
    │  0x11 0x01     ECUReset → hardReset
    │
    ▼
MCUboot checks the RSA-2048 signature and that the version is not lower
→ swaps slot1 into slot0 → boots the new image once
→ main() confirms it (freertos_mcuboot_confirm()), or the next reset reverts it
```

On `qemu_cortex_m4` there is no bootloader: the download stops at the CRC-32
check (see "Security boundary").

**What this example does NOT include:**
- A CAN driver for the NUCLEO: `src/main.c` uses a loopback stub (see
  "Adapting to real hardware"), so a download over a real bus needs your
  FDCAN driver
- A UART log on the NUCLEO: `board_log_*` is a no-op there; MCUboot's own log
  on the ST-LINK VCP is what the bench reads

---

## Flash layout (STM32H743ZI — 2 MB dual-bank)

`boards/nucleo_h743zi/mcuboot.overlay` is the source; MCUboot is built with
it, and `boards/nucleo_h743zi/linker.ld` and
`platform/freertos/freertos_flash_ops.h` repeat it. CI checks the three agree.

| Region | Address | Size | Purpose |
|---|---|---|---|
| MCUboot | 0x08000000 | 128 KB | Bootloader (sector 0) |
| slot0 (`image-0`) | 0x08020000 | 896 KB | Running image: 0x400-byte MCUboot header, then the application at 0x08020400 |
| slot1 (`image-1`) | 0x08100000 | 896 KB | OTA staging area, written by 0x34/0x36 |
| NVM | 0x081E0000 | 128 KB | Last sector, reserved for UDS NVM |

The UDS download services write only to slot1. RequestDownload (0x34)
accepts at most **640 KB**, header and TLVs included: MCUboot's
swap-using-move needs one free sector to move through and one for its
trailer, so 5 of slot1's 7 sectors can hold an image (the same rule as
`safeboot_ecu`, #436). The one write to slot0 is MCUboot's trailer, when the
running image confirms itself.

**Why the header is 0x400 bytes, not Zephyr's 0x200:** MCUboot jumps to the
vector table right after the header. This table has 166 entries (664 bytes),
and ARMv7-M wants VTOR aligned to the table size rounded up to a power of
two, 1024 bytes. `linker.ld` asserts it.

---

## Hardware setup

### Required

| Part | Purpose |
|---|---|
| STM32 Nucleo-H743ZI2 | Target board |
| TJA1051T/3 CAN transceiver (3.3 V) | CAN physical layer |
| USB-CAN adapter (PEAK PCAN-USB, Kvaser Leaf, etc.) | Host-side CAN |
| 2× 120 Ω resistors | CAN bus termination |

### Wiring (FDCAN1)

| Nucleo CN8 | Signal | TJA1051 |
|---|---|---|
| PD0 | FDCAN1_RX | TXD |
| PD1 | FDCAN1_TX | RXD |
| 3V3 | VCC | VCC |
| GND | GND | GND |

Bus: 500 kbit/s, sample point 87.5%.

---

## Prerequisites

- `arm-none-eabi-gcc` ≥ 12
- [FreeRTOS Kernel](https://github.com/FreeRTOS/FreeRTOS-Kernel) cloned locally
- A west workspace initialised from this repository's manifest (`west update`):
  it supplies MCUboot (`bootloader/mcuboot`), the STM32H7 HAL and CMSIS
  (`modules/hal/stm32`, `modules/hal/cmsis`) and the Zephyr SDK build of MCUboot.
  An STM32CubeH7 tree works for the HAL too.
- `imgtool`: `pip install -r bootloader/mcuboot/scripts/requirements.txt`

---

## Build

### 1. Run codegen

```sh
python3 ../../tools/codegen.py \
    --config diagnostics_config.yaml \
    --out    generated/ \
    --safety-wrappers --asil-level B --no-manifest
```

*(The pre-generated files in `generated/` are committed and ready to use.)*

### 2. Build MCUboot, the image and sign it (NUCLEO-H743ZI2 or NUCLEO-H753ZI)

```sh
WS=/path/to/west/workspace            # contains zephyr/, bootloader/, modules/, EDS/
EDS=$WS/EDS
BOARD=nucleo_h753zi                   # or nucleo_h743zi; MCUboot is built per board
KEY=$WS/root-rsa-2048.pem             # imgtool keygen --key $KEY --type rsa-2048 (development only)
H=$WS/modules/hal/stm32/stm32cube/stm32h7xx

# MCUboot: RSA-2048 signature check, downgrade prevention, this example's partitions.
west build --pristine -b $BOARD -d build-mcuboot -s $WS/bootloader/mcuboot/boot/zephyr -- \
    -DCONFIG_BOOT_SIGNATURE_TYPE_RSA=y "-DCONFIG_BOOT_SIGNATURE_KEY_FILE=\"$KEY\"" \
    -DCONFIG_MCUBOOT_DOWNGRADE_PREVENTION=y \
    "-DDTC_OVERLAY_FILE=$EDS/examples/safeboot_freertos_ecu/boards/nucleo_h743zi/mcuboot.overlay;$WS/bootloader/mcuboot/boot/zephyr/app.overlay"
grep -E 'CONFIG_FLASH_LOAD_(OFFSET|SIZE)' build-mcuboot/zephyr/.config
# CONFIG_FLASH_LOAD_OFFSET=0x0
# CONFIG_FLASH_LOAD_SIZE=0x20000

# The FreeRTOS image (the same binary runs on both boards).
cmake -B build -GNinja \
    -DCMAKE_TOOLCHAIN_FILE=$EDS/cmake/toolchain/arm-none-eabi.cmake \
    -DEDS_PLATFORM=freertos -DFREERTOS_DIR=/path/to/FreeRTOS-Kernel -DBOARD=nucleo_h743zi \
    -DSTM32_HAL_DIR=$H/drivers \
    "-DSTM32_CMSIS_INCLUDE_DIRS=$H/soc;$WS/modules/hal/cmsis/CMSIS/Core/Include" \
    -DEDS_MCUBOOT_DIR=$WS/bootloader/mcuboot \
    $EDS/examples/safeboot_freertos_ecu
ninja -C build                         # build/eds_safeboot_freertos.elf and .bin

# Sign. --version is what MCUboot's downgrade check compares: raise it on every release.
imgtool sign --key $KEY --header-size 0x400 --pad-header --align 32 --slot-size 0xE0000 \
    --version 1.0.0+0 build/eds_safeboot_freertos.bin build/signed-1.0.0.bin
imgtool verify --key $KEY build/signed-1.0.0.bin
```

`-DEDS_MCUBOOT_DIR` is required for `nucleo_h743zi`: the image compiles
MCUboot's own `boot/bootutil/src/bootutil_public.c`, which writes the image
trailer (test swap after a download, confirmation at boot), so the trailer
layout is MCUboot's and not a copy of it.

**Do not pass the application's settings to MCUboot**, and do not build
MCUboot without `-DCONFIG_BOOT_SIGNATURE_TYPE_RSA=y` and your own key: that
flag and key are the whole authenticity check (see "Security boundary").

### 3. Flash

```sh
openocd -f interface/stlink.cfg -f target/stm32h7x.cfg \
    -c "program build-mcuboot/zephyr/zephyr.hex verify" \
    -c "program build/signed-1.0.0.bin 0x08020000 verify reset exit"
```

The application has no UART output on the NUCLEO. MCUboot logs on the
ST-LINK VCP (115200 baud). First boot, from the bench log below (lines
omitted):

```
*** Booting MCUboot v2.1.0-34-gfb2cf0ec3da3 ***
I: Image index: 0, Swap type: none
I: Bootloader chainload address offset: 0x20000
I: Jumping to the first image slot
```

### CI build (QEMU Cortex-M4, RAM stub)

```sh
cmake -B build_ci \
    -DEDS_PLATFORM=freertos \
    -DFREERTOS_DIR=/path/to/FreeRTOS-Kernel \
    -DBOARD=qemu_cortex_m4 \
    -GNinja .
ninja -C build_ci
```

No STM32 HAL and no MCUboot. Flash operations run in a RAM stub — useful
for compile testing and basic UDS flow validation in CI. This build is
CRC-only: nothing checks a signature or a version.

Run it:

```sh
qemu-system-arm -machine mps2-an386 -cpu cortex-m4 \
    -kernel build_ci/eds_safeboot_freertos.elf \
    -nographic -monitor none -serial file:boot.log
```

`boot.log` should contain:

```
EDS safeboot_freertos_ecu: boot
EDS safeboot_freertos_ecu: starting scheduler
```

Note the RAM stub is a 896 KB static buffer standing in for the `image-1`
staging slot, so this build's `.bss` is close to 1 MB. That is why the QEMU
board's `linker.ld` declares the full 4 MB of SRAM the `mps2-an386` provides
rather than 256 KB. The stub is a QEMU-only construct: it cannot fit the real
MCU's 128 KB DTCM, so `-DBOARD=nucleo_h743zi` without `-DSTM32_HAL_DIR` is
rejected at configure time.

Board support for this target — reset vector, C runtime startup, FreeRTOS
hooks, boot log — comes from the shared
`examples/common/boards/qemu_cortex_m4/`. The `nucleo_h743zi` board has its
own under `boards/nucleo_h743zi/`, because the STM32H743 boots from
`0x08000000` and has 150 external interrupts rather than the emulated
machine's 32. `board_log_*` is a deliberate no-op on that board — see
`boards/nucleo_h743zi/board_log.c` for why an unverified UART driver was not
shipped in its place.

---

## Adapting to real hardware

Replace the stub CAN loopback in `src/main.c`:

```c
/* Replace loopback_can_send() body with: */
FDCAN_TxHeaderTypeDef tx_hdr = {
    .Identifier          = frame->id,
    .IdType              = FDCAN_STANDARD_ID,
    .TxFrameType         = FDCAN_DATA_FRAME,
    .DataLength          = FDCAN_DLC_BYTES_8,
    /* ... */
};
HAL_FDCAN_AddMessageToTxFifoQ(&hfdcan1, &tx_hdr, frame->data);
```

Wire the FDCAN RX ISR:

```c
void HAL_FDCAN_RxFifo0Callback(FDCAN_HandleTypeDef *hfdcan, uint32_t RxFifo0ITs)
{
    FDCAN_RxHeaderTypeDef hdr;
    eds_can_frame_t frame;
    HAL_FDCAN_GetRxMessage(hfdcan, FDCAN_RX_FIFO0, &hdr, frame.data);
    frame.id  = hdr.Identifier;
    frame.dlc = (uint8_t)(hdr.DataLength >> 16U);
    eds_platform_can_input(&frame);
}
```

---

## Performing a DFU update

### With Xaloqi TestLab

```sh
testlab run campaigns/safeboot_freertos_dfu.yaml \
    --firmware path/to/new_app.bin
```

### Manual UDS bytes (500 kbit/s, 0x7E0 → 0x7E8)

```
# 1. Programming session
10 02  →  50 02 00 19 01 F4

# 2. RequestSeed
27 01  →  67 01 <4-byte seed>

# 3. SendKey (AES-128-CMAC of seed using level-1 key)
27 02 <4-byte key>  →  67 02

# 4. CheckProgrammingPreconditions
31 01 FF 00  →  71 01 FF 00 01 00

# 5. RequestDownload (ALFID 0x44 = 4-byte addr + 4-byte len). The image is
#    the SIGNED file (imgtool output); at most 640 KB on nucleo_h743zi.
34 00 44  08 10 00 00  <len3> <len2> <len1> <len0>
→  74 20 01 00                          (maxBlockLen = 256)

# 6. TransferData — repeat for each 256-byte block
36 <blk_seq> <256 bytes>  →  76 <blk_seq>

# 7. RequestTransferExit — CRC-32 verified; on nucleo_h743zi also the
#    MCUboot header and SHA-256 TLV (an unsigned build has neither and is
#    refused at the first 0x36 with 7F 36 72)
37  →  77

# 8. VerifyOTASlotIntegrity (optional)
31 01 FF 01  →  71 01 FF 01 01 00      (PASS)

# 9. Hard reset
11 01  →  51 01  (then the device resets; MCUboot checks signature and
                  version, swaps, and boots the new image)
```

---

## Security boundary ([#319](https://github.com/Xaloqi/EDS/issues/319))

The full section, shared with the Zephyr example, is
[`safeboot_ecu/README.md` "Security boundary"](../safeboot_ecu/README.md#security-boundary-what-this-actually-guarantees-232-319).
In short, for `nucleo_h743zi`:

- **EDS checks integrity, MCUboot checks authenticity.** At `0x36`/`0x37` EDS
  refuses an image without a valid MCUboot header and SHA-256 TLV (the same
  image policy as the Zephyr path, `platform/uds_mcuboot_image_policy.c`).
  The RSA-2048 signature is checked by MCUboot, before it boots the image,
  under the key compiled into MCUboot. A test key, or an MCUboot built
  without the signature option, boots any well-formed image.
- **Anti-rollback is MCUboot's `CONFIG_MCUBOOT_DOWNGRADE_PREVENTION`**, a
  software check, with the same two residual limits as on Zephyr:
  1. it compares the image's declared version number,
     not a tamper-proof counter;
  2. a JTAG/SWD probe writes flash directly and bypasses MCUboot.
- **`qemu_cortex_m4` is CRC-only.** No bootloader, no signature, no version
  check.

---

## Bench check ([#319](https://github.com/Xaloqi/EDS/issues/319))

**Run once on a NUCLEO-H753ZI, 2026-12-04** (EDS `cf5b7d4`, MCUboot v2.1.0 of
the pinned v3.7.0 workspace, FreeRTOS-Kernel `c47de1b`, a test-only signing
key). Steps 0 to 4 below, with the images loaded by the debug probe and the
resets made through it:

| Step | Seen |
|---|---|
| 0 | `Swap type: none`; version byte `01` (`image_ok` reads `FF`: the probe loaded this image, there was no swap to confirm) |
| 1 | newer 2.0.0: `Swap type: test`, swap using move; then `image_ok` `01` (the FreeRTOS image confirmed itself) and version `02` |
| 2 | reset: `Swap type: none`, still `02` |
| 3 | unsigned 3.0.0: `Image in the secondary slot is not valid!`, still `02` |
| 4 | older 0.9.0: `Image 0 in slot 1 erased due to downgrade prevention`, still `02` |

**Not run:** the UDS download path (`0x34`/`0x36`/`0x37`) on hardware (this
example has no CAN driver for the NUCLEO), and a NUCLEO-H743ZI2. So the bench
shows MCUboot's decisions on the FreeRTOS image and the image confirming
itself, nothing about a download. The download path is covered by the host
tests (`tests/unit_runnable/test_freertos_mcuboot_policy.c`,
`tests/freertos_mcuboot/`).

To repeat it: three images on one board, a signed newer image, an unsigned one
and an older one, put into slot1 with the probe, already marked for a test
swap (`imgtool sign --pad`).

Board: NUCLEO-H753ZI (or NUCLEO-H743ZI2), ST-LINK VCP open at 115200 baud.
Build as in "Build" step 2 with a development key and `BOARD` set to the
board on the bench, then:

```sh
SIGN="imgtool sign --header-size 0x400 --pad-header --align 32 --slot-size 0xE0000"
BIN=build/eds_safeboot_freertos.bin
$SIGN --key $KEY --version 1.0.0+0       $BIN slot0-v1.0.0.bin
$SIGN --key $KEY --version 2.0.0+0 --pad $BIN slot1-v2.0.0-signed.bin
$SIGN --key $KEY --version 0.9.0+0 --pad $BIN slot1-v0.9.0-older.bin
$SIGN            --version 3.0.0+0 --pad $BIN slot1-v3.0.0-unsigned.bin   # no key
OCD="openocd -f interface/stlink.cfg -c 'set DUAL_BANK 1' -f target/stm32h7x.cfg"
```

`set DUAL_BANK 1` is needed before `stm32h7x.cfg` to write slot1 in bank 2
(0x08100000); without it OpenOCD reports "No flash at address 0x08100000".

| Step | Do | Expect on the VCP | Expect in flash (OpenOCD `mdb`/`mdh` after `init; halt`) |
|---|---|---|---|
| 0 | `$OCD -c init -c "reset halt" -c "flash erase_address 0x08000000 0x200000" -c "program build-mcuboot/zephyr/zephyr.hex verify" -c "program slot0-v1.0.0.bin 0x08020000 verify reset exit"` | `Swap type: none`, `Jumping to the first image slot` | — |
| 1 | `$OCD -c init -c "reset halt" -c "program slot1-v2.0.0-signed.bin 0x08100000 verify reset exit"` | `Swap type: test`, `Starting swap using move algorithm.`, `Jumping to the first image slot` | after 2 s: `mdb 0x080FFFC0 1` = `01` (the image confirmed itself); `mdb 0x08020014 1` = `02` (slot0 now holds version 2) |
| 2 | Reset (button) | `Swap type: none`: no revert, step 1's image is confirmed | `mdb 0x08020014 1` = `02` |
| 3 | As step 1 with `slot1-v3.0.0-unsigned.bin` | `Image in the secondary slot is not valid!`, then `Jumping to the first image slot` | `mdb 0x08020014 1` = `02` |
| 4 | As step 1 with `slot1-v0.9.0-older.bin` | `Image 0 in slot 1 erased due to downgrade prevention`, then `Jumping to the first image slot` | `mdb 0x08020014 1` = `02` |

`0x08020014` is the `iv_major` byte of slot0's MCUboot header; `0x080FFFC0`
is slot0's `image_ok` flag in MCUboot's trailer (32-byte write alignment).
If step 1 reads `FF` there, the FreeRTOS image did not reach
`freertos_mcuboot_confirm()`: halt and read `reg pc` to see where it stopped,
and expect MCUboot to revert to version 1 on the next reset. Record the VCP
log of every step.

---

## Post-DFU verification

Read DID 0xF181 after reboot to confirm the active image version:

```sh
testlab read-did --did 0xF181
```

---

## DIDs

| DID | Name | Size | Example value |
|---|---|---|---|
| 0xF190 | VehicleIdentificationNumber | 17 B | `XALQ1EDS00SFBT001` |
| 0xF18C | ECUSerialNumber | 8 B | `SFB00001` |
| 0xF181 | ApplicationSoftwareIdentification | 8 B | `v1.0.0\0\0` |
| 0xF186 | ActiveDiagnosticSession | 1 B | served by the stack (`core/uds_core_dids.c`), not in the YAML: the active session, `0x01` default, `0x02` programming, `0x03` extended |
| 0xF18A | SystemSupplierIdentifier | 10 B | `XALOQI    ` |

---

## Routines

| RID | Name | Session | Security | Description |
|---|---|---|---|---|
| 0xFF00 | CheckProgrammingPreconditions | Extended | 0 | Checks supply voltage, safe state |
| 0xFF01 | VerifyOTASlotIntegrity | Programming | 1 | Validates ARM vector table in Bank 2 |

### VerifyOTASlotIntegrity result format

| Byte | Meaning |
|---|---|
| 0 | `0x01` PASS · `0x02` FAIL |
| 1 | `0x00` OK · `0x01` slot erased · `0x02` invalid SP · `0x03` invalid Reset_Handler |

---

## DTCs

| DTC | Trigger |
|---|---|
| 0xF00001 | CRC-32 mismatch on RequestTransferExit |
| 0xF00002 | Flash erase failure during RequestDownload |
| 0xF00003 | Flash write failure during TransferData |

---

## File structure

```
safeboot_freertos_ecu/
├── diagnostics_config.yaml         5 DIDs, 3 DTCs, safeboot.platform: freertos
├── src/main.c                      FreeRTOS main — UDS poll task + CAN stub
├── CMakeLists.txt                  ARM Cortex-M7 + STM32H7 HAL optional
├── campaigns/
│   └── safeboot_freertos_dfu.yaml  TestLab OTA DFU campaign
├── boards/
│   ├── nucleo_h743zi/              Production target (H743ZI2)
│   │   ├── FreeRTOSConfig.h        400 MHz, 1 ms tick
│   │   ├── mcuboot.overlay         Partitions MCUboot is built with
│   │   └── linker.ld               Image at slot0 + 0x400 header
│   └── qemu_cortex_m4/            CI target (QEMU, RAM stub flash)
│       ├── FreeRTOSConfig.h
│       └── linker.ld
└── generated/
    ├── uds_init.c                  Step 5.7 calls freertos_flash_ops_init()
    ├── did_handlers.c              5 DID read handlers
    └── routine_handlers.c          0xFF00 preconditions + 0xFF01 slot verify
```

The flash ops driver lives in the platform layer:
```
platform/freertos/
├── freertos_flash_ops.h
├── freertos_flash_ops.c   STM32H743 HAL backend + RAM stub for CI
├── freertos_mcuboot.c     MCUboot image policy binding + trailer (EDS#319)
└── mcuboot/               configuration for MCUboot's bootutil_public.c
```

---

## Developer tier: A/B swap state machine

On `nucleo_h743zi` MCUboot performs the swap and reverts an image that does
not confirm itself. For a product without MCUboot, the
**EDS Developer tier** A/B swap state machine adds:

- Metadata sector (boot flag, rollback counter, swap state)
- N-consecutive-boot rollback guard
- Post-swap self-test hook

See [xaloqi.com](https://xaloqi.com) for Developer licensing.

---

## See also

- [`examples/safeboot_ecu/`](../safeboot_ecu/) — Zephyr + MCUboot equivalent
- `platform/freertos/freertos_flash_ops.c` — STM32H743 HAL flash driver
- `generated/uds_init.c` — full 9-step init sequence including flash ops wiring
- [GitHub issue #28](https://github.com/Xaloqi/EDS/issues/28) — original request + flash driver contribution

/*
 * linker.ld — STM32H743ZI (Nucleo-H743ZI2), booted by MCUboot
 *
 * Xaloqi EDS safeboot_freertos_ecu — OTA DFU example
 *
 * Flash layout (2 MB dual-bank). The source of truth is mcuboot.overlay in
 * this directory, which MCUboot is built with; this file and
 * platform/freertos/freertos_flash_ops.h repeat it (EDS#319):
 *   MCUboot : 0x08000000 – 0x0801FFFF  128 KB (sector 0)
 *   slot0   : 0x08020000 – 0x080FFFFF  896 KB (sectors 1–7)  — running image
 *   slot1   : 0x08100000 – 0x081DFFFF  896 KB (sectors 8–14) — OTA staging
 *   NVM     : 0x081E0000 – 0x081FFFFF  128 KB (sector 15)    — reserved
 *
 * The image is linked at slot0 + 0x400. imgtool signs it with
 * --header-size 0x400 --pad-header, so the MCUboot header fills the first
 * 0x400 bytes of slot0 and MCUboot jumps to the vector table right after it.
 * Why 0x400 and not Zephyr's 0x200: this table has 166 entries (664 bytes),
 * and ARMv7-M requires VTOR to be aligned to the table size rounded up to a
 * power of two, 1024 bytes. The ASSERT below keeps it so.
 *
 * FLASH LENGTH: MCUboot's swap-using-move installs at most 5 of the slot's 7
 * sectors (one to move through, one for the trailer): 640 KB, counting the
 * 0x400 header and the TLV trailer (300 bytes for SHA-256 + RSA-2048;
 * 0x400 reserved).
 *
 * RAM layout:
 *   DTCM  : 0x20000000 – 0x2001FFFF  128 KB — fastest, used for stack + FreeRTOS
 *   AXI   : 0x24000000 – 0x2407FFFF  512 KB — heap, static buffers
 */

MEMORY
{
    FLASH  (rx)  : ORIGIN = 0x08020400, LENGTH = 640K - 0x400 - 0x400  /* slot0 after the header */
    OTA    (r)   : ORIGIN = 0x08100000, LENGTH = 896K   /* slot1 — OTA staging (not linked, just documented) */
    NVM    (rw)  : ORIGIN = 0x081E0000, LENGTH = 128K   /* Last sector of Bank 2 */
    DTCM   (rwx) : ORIGIN = 0x20000000, LENGTH = 128K   /* D1 DTCM — stack + TCBs */
    SRAM   (rw)  : ORIGIN = 0x24000000, LENGTH = 512K   /* D1 AXI SRAM — heap + buffers */
}

/* MCUboot jumps to slot0 + ih_hdr_size; VTOR needs 1024-byte alignment. */
ASSERT(ORIGIN(FLASH) == 0x08020000 + 0x400, "FLASH must start at slot0 + the 0x400 MCUboot header")
ASSERT((ORIGIN(FLASH) % 1024) == 0, "the vector table must be 1024-byte aligned")

ENTRY(Reset_Handler)

SECTIONS
{
    /* Interrupt vector table — must be at start of FLASH (slot0 + 0x400) */
    .isr_vector :
    {
        KEEP(*(.isr_vector))
        . = ALIGN(4);
    } > FLASH

    /* Code and read-only data */
    .text :
    {
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
        _etext = .;
    } > FLASH

    /* Init/fini arrays */
    .preinit_array :
    {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array*))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    } > FLASH

    .init_array :
    {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array*))
        PROVIDE_HIDDEN(__init_array_end = .);
    } > FLASH

    .fini_array :
    {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT(.fini_array.*)))
        KEEP(*(.fini_array*))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } > FLASH

    /* Initialised data — load from FLASH, copy to DTCM at startup */
    _sidata = LOADADDR(.data);

    .data :
    {
        . = ALIGN(4);
        _sdata = .;
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } > DTCM AT > FLASH

    /* Zero-initialised data */
    .bss (NOLOAD) :
    {
        . = ALIGN(4);
        _sbss = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > DTCM

    /* FreeRTOS heap — in AXI SRAM for size */
    .heap (NOLOAD) :
    {
        . = ALIGN(8);
        _heap_start = .;
        . = . + (64K);
        . = ALIGN(8);
        _heap_end = .;
    } > SRAM

    /* Main stack in DTCM — 8 KB */
    .stack (NOLOAD) :
    {
        . = ALIGN(8);
        _stack_start = .;
        . = . + 0x2000;
        . = ALIGN(8);
        _stack_end = .;
    } > DTCM

    _end = .;
}

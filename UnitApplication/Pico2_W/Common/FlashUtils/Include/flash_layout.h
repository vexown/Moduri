#ifndef FLASH_LAYOUT_H
#define FLASH_LAYOUT_H

/*
 * Flash Layout for RP2350 4MB Flash (XIP addressing) in OTA use case:
 * 
 * TODO - design the layout
 */

/* TODO - values below are not fully correct, just a placeholder to give the idea for OTA, correct it before removing this TODO */
/* Flash Configuration */
#define FLASH_BASE                  0x10000000   // XIP mapped base address
#define FLASH_TOTAL_SIZE            0x400000     // 4MB

/* Region Definitions (XIP addresses) */
#define BOOTLOADER_START            (FLASH_BASE)    
#define BOOTLOADER_SIZE             0x3F000      // 252KB

#define BOOT_CONFIG_START           (BOOTLOADER_START + BOOTLOADER_SIZE)
#define BOOT_CONFIG_SIZE            0x1000       // 4KB

#define APP_BANK_A_START            (FLASH_BASE + BOOTLOADER_SIZE + BOOT_CONFIG_SIZE)   // 0x10040000
#define APP_BANK_A_OFFSET           (APP_BANK_A_START - FLASH_BASE)                     // 0x00040000
#define APP_BANK_SIZE               0x1E0000                                            // 1920KB (so 2 banks take up 3840KB)
#define APP_BANK_B_START            (APP_BANK_A_START + APP_BANK_SIZE)                  // 0x10220000
#define APP_BANK_B_OFFSET           (APP_BANK_B_START - FLASH_BASE)                     // 0x00220000

/*
 * Address translation (ATRANS)
 *
 * The QMI (QSPI Memory Interface) is the hardware between the CPU and the flash chip. The RP2350 reserves 16MB of
 * addresses for the chip (0x10000000 - 0x10FFFFFF), even though ours is only 4MB. These ADDRESSES (not the chip) are
 * split into four 4MB windows. Each window has an ATRANSx register that says which part of the chip is visible
 * through it, so the same flash can be visible at two addresses at once. We use the first two windows:
 *
 *   Window 0 (0x10000000) - identity mapped, never changed. The bootloader runs here and the metadata and both
 *                           banks can be read here at their physical position (the *_START addresses above).
 *   Window 1 (0x10400000) - mapped by the bootloader onto the active bank. The application is linked here, so
 *                           the same image runs from either bank.
 *
 * Flash erase/program functions are not affected by this, they always take physical offsets (*_OFFSET above).
 *
 * References: RP2350 datasheet, RP-008373-DS-4, release 9 (19/11/2026), page numbers as printed in the footer
 *   - 16MB of addresses per flash chip:                                 12.14.1, p. 1136
 *   - a bootloader choosing between images linked for the same address:  12.14.1, p. 1136-1137
 *   - 4MB windows, BASE and SIZE, bus error past SIZE:                  12.14.4, p. 1143-1144
 *   - ATRANS1 register fields:                                          12.14.6, table 1417, p. 1161
 *   - ATRANS goes back to identity mapping on reset:                    12.14.6, p. 1147
 *   - erase/program take offsets from the start of flash:               5.4.8.10-11, p. 355-356
 * Note: 12.14.4 calls the 4MB parts "panes" and uses "window" for a whole 16MB chip select. The register
 * descriptions call the 4MB parts "windows", and so do we.
 */
#define APP_XIP_WINDOW              1u                          // index of ATRANS1
#define APP_XIP_START               (FLASH_BASE + 0x400000)     // 0x10400000 = start of window 1 (1 * 4MB), must match application.ld
#define ATRANS_UNIT_SHIFT           12u                         // BASE and SIZE are in units of 4KB = 2^12 (table 1417)

#endif // FLASH_LAYOUT_H
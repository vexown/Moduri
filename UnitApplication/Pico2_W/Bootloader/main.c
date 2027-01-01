
/*******************************************************************************/
/*                                 INCLUDES                                    */
/*******************************************************************************/
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/platform_defs.h"
#include "hardware/structs/qmi.h"
#include "hardware/xip_cache.h"
#include "flash_layout.h"
#include "flash_operations.h"
#include "image_header.h"
#include "metadata.h"

/*******************************************************************************/
/*                                 DEFINES                                     */
/*******************************************************************************/
/* Enable printf only in Debug builds */
#ifdef DEBUG_BUILD
    #define LOG printf
#else /* RELEASE_BUILD or build type not defined (or defined with invalid type) */
    #define LOG(...)
#endif

/*******************************************************************************/
/*                             STATIC ASSERTIONS                               */
/*******************************************************************************/
static_assert((APP_BANK_A_START & 0xFFFF) == 0, "Bank A must be 64KB aligned");
static_assert((APP_BANK_B_START & 0xFFFF) == 0, "Bank B must be 64KB aligned");
static_assert(APP_BANK_SIZE <= 0x400000, "A bank must fit in one 4MB XIP window"); // window size: see flash_layout.h


/*******************************************************************************/
/*                             PRIVATE VARIABLES                               */
/*******************************************************************************/
/* RAM copy of metadata */
static boot_metadata_t ram_current_metadata;

/*******************************************************************************/
/*                        PRIVATE FUNCTION DECLARATIONS                        */
/*******************************************************************************/

/* XIP address of a bank */
static uint32_t bank_address(uint8_t bank)
{
    return (bank == BANK_A) ? APP_BANK_A_START : APP_BANK_B_START;
}

static uint8_t other_bank(uint8_t bank)
{
    return (bank == BANK_A) ? BANK_B : BANK_A;
}

/* Full check of a bank, including the SHA-256 */
static bool is_bank_valid(uint8_t bank)
{
    uint64_t start_us = time_us_64();
    image_status_t status = check_image(bank_address(bank));
    uint32_t duration_us = (uint32_t)(time_us_64() - start_us);
    (void)duration_us; // only used by LOG, which is empty in release builds

    LOG("Bank %c: %s (checked in %lu us)\n", (bank == BANK_A) ? 'A' : 'B', image_status_text(status), (unsigned long)duration_us);

    return (status == IMAGE_OK);
}

/*
 * Chooses a bank when the metadata is damaged, so we don't know which one was active. If both are valid, take the higher
 * version: it is either the one that was running or a new one that was just downloaded.
 * Assumption: updates normally go to a higher version. After going back to an older one this picks the wrong bank, but
 * still one with a valid image.
 */
static uint8_t choose_bank_without_metadata(void)
{
    bool is_a_valid = is_bank_valid(BANK_A);
    bool is_b_valid = is_bank_valid(BANK_B);

    if (is_a_valid && is_b_valid)
    {
        uint32_t version_a = ((const image_header_t *)APP_BANK_A_START)->version;
        uint32_t version_b = ((const image_header_t *)APP_BANK_B_START)->version;
        return (version_b > version_a) ? BANK_B : BANK_A;
    }

    if (is_a_valid) return BANK_A;
    if (is_b_valid) return BANK_B;
    return INVALID_BANK;
}

/*
 * Chooses the bank to boot, checks it and corrects the metadata if needed.
 * Returns BANK_A or BANK_B, or INVALID_BANK if there is no valid image in any bank.
 */
static uint8_t select_bank(void)
{
    uint8_t bank;
    bool is_metadata_valid = read_metadata_from_flash(&ram_current_metadata);

    if (is_metadata_valid)
    {
        /* After an update the new image is in the bank that wasn't active */
        bank = ram_current_metadata.active_bank;
        if (ram_current_metadata.update_pending) bank = other_bank(bank);
        LOG("Metadata: active bank %c, update pending: %d\n", (ram_current_metadata.active_bank == BANK_A) ? 'A' : 'B', ram_current_metadata.update_pending);

        /* If this bank is bad, the other one is our only chance */
        if (!is_bank_valid(bank))
        {
            bank = other_bank(bank);
            if (!is_bank_valid(bank)) bank = INVALID_BANK;
        }
    }
    else
    {
        LOG("Metadata is damaged, checking both banks\n");
        bank = choose_bank_without_metadata();
    }

    if (bank == INVALID_BANK) return INVALID_BANK;

    /* Only write when something changed, a normal boot doesn't touch the flash */
    if (!is_metadata_valid || ram_current_metadata.update_pending || ram_current_metadata.active_bank != bank)
    {
        ram_current_metadata.magic = BOOT_METADATA_MAGIC;
        ram_current_metadata.active_bank = bank;
        ram_current_metadata.update_pending = false;
        ram_current_metadata.boot_attempts = 0;
        (void)write_metadata_to_flash(&ram_current_metadata); // the chosen bank is valid, so boot it even if this fails
    }

    return bank;
}

/**
 * @brief   Set Main Stack Pointer
 * @details Assigns the given value to the Main Stack Pointer (MSP).
 *          Function from cmsis_gcc.h from official ARM CMSIS_5 repository
 *          (https://github.com/ARM-software/CMSIS_5/tree/develop)
 * @param   topOfMainStack Main Stack Pointer value to set
 */
static inline void __set_MSP(uint32_t topOfMainStack)
{
    /* 
     * Inline Assembly Explanation:
     *
     * "MSR msp, %0" is an ARM assembly instruction that performs the following:
     *
     * 1. MSR (Move to Special Register): 
     *    - This instruction writes a value from a general-purpose register to a special register.
     * 2. msp:
     *    - Specifies the destination special register, in this case, the Main Stack Pointer.
     * 3. %0:
     *    - Acts as a placeholder for the first (and only) input operand provided by the C variable.
     * 4. Inline Assembly Syntax Details:
     *    - __asm volatile: Tells the compiler that this is an assembly block that must not be optimized away.
     *    - The colons (:) separate different parts of the assembly template:
     *        a. The first section (before the first colon) contains the assembly code string.
     *        b. The second section (between the first and second colon) is for output operands.
     *           Here, there are no outputs.
     *        c. The third section (between the second and third colon) is for input operands.
     *           "r" (topOfMainStack) tells the compiler to use any general-purpose register to hold the value of topOfMainStack,
     *           which will then be substituted into the %0 placeholder.
     *        d. The fourth section (after the third colon) is for clobbered registers, which is empty here.
     * 5. Operation Outcome:
     *    - The assembly code moves the value of topOfMainStack into the MSP register.
     *    - This operation is essential during system initialization or context switching,
     *      ensuring that the CPU uses the correct stack pointer for main thread execution.
     */
    __asm volatile ("MSR msp, %0" : : "r" (topOfMainStack) : );
}

/*
 * Makes the given bank visible at APP_XIP_START, where the application is linked.
 *
 * SIZE limits the window to one bank: an access past its end gives a bus error instead of silently
 * reading the other bank. The XIP cache is virtually addressed (it doesn't know about ATRANS), so it has
 * to be invalidated, otherwise it could return data cached from the previously mapped bank.
 *
 * Runs from RAM, so that we don't fetch code from flash while changing how flash is mapped. We only change
 * window 1 and the bootloader runs from window 0, so it would probably be fine from flash too, but the datasheet
 * doesn't say so. It says (4.4, p. 315) that reconfiguration other than the clock divisor needs the interface to be
 * disabled for a moment, without saying if that includes ATRANS. We don't disable it, because the RP2350 boot ROM
 * doesn't either: it runs from ROM and just writes the registers (pico-bootrom-rp2350, A4, commit c6cdb17,
 * src/main/arm/varm_launch_image.c, s_varm_crit_ram_trash_verify_and_launch_flash_image()).
 *
 * "no_inline" matters: with plain __not_in_flash_func the compiler may inline this into jump_to_application(), which
 * is in flash (pico-sdk 2.1.1, pico/platform/sections.h). Checked with arm-none-eabi-gcc 13.2.1 (13.2.rel1): it does
 * so at -O2, not at -Og.
 *
 * References: RP2350 datasheet, RP-008373-DS-4, release 9 (19/11/2026)
 *   - bus error past SIZE:                  12.14.4, p. 1143
 *   - cache flush needed after a change:    12.14.4.2, p. 1144
 *   - erratum E11 (XIP cache) is about the "clean" operation, we only invalidate:    D.10.1, p. 1365-1366
 */
static void __no_inline_not_in_flash_func(map_bank_to_app_window)(uint32_t app_bank_address)
{
    uint32_t bank_offset = app_bank_address - FLASH_BASE;

    qmi_hw->atrans[APP_XIP_WINDOW] = ((APP_BANK_SIZE >> ATRANS_UNIT_SHIFT) << QMI_ATRANS1_SIZE_LSB) |
                                     ((bank_offset >> ATRANS_UNIT_SHIFT) << QMI_ATRANS1_BASE_LSB);
    __dsb(); // barrier: wait until the ATRANS write is done

    xip_cache_invalidate_all();
    __isb(); // barrier: drop instructions fetched before the change
}

static void jump_to_application(uint32_t app_bank_address)
{
    /* Validate bank address */
    if (app_bank_address != APP_BANK_A_START && 
        app_bank_address != APP_BANK_B_START) 
    {
        /* Invalid bank address - TODO: add error handling here */
        return;
    }

    /* Disable interrupts before VTOR change */
    (void)save_and_disable_interrupts(); // We don't save the state since we're not coming back

    /* Clear any pending memory transactions */
    __dsb();
    __isb();
    
    /* From now on the selected bank is visible at APP_XIP_START */
    map_bank_to_app_window(app_bank_address);

    /* The vector table of the application comes right after the image header */
    scb_hw->vtor = APP_XIP_START + IMAGE_HEADER_SIZE_BYTES;
    
    /* Get application stack pointer and reset handler from vector table */
    uint32_t *app_vector_table = (uint32_t *)(APP_XIP_START + IMAGE_HEADER_SIZE_BYTES);
    uint32_t app_stack_pointer = app_vector_table[0];
    uint32_t app_reset_handler = app_vector_table[1];
    
    /* Set main stack pointer */
    __set_MSP(app_stack_pointer);
    
    /* Memory barriers before jump */
    __dsb();
    __isb();
    
    /* Jump to application */
    typedef void (*reset_handler_t)(void);
    reset_handler_t reset_handler = (reset_handler_t)app_reset_handler;
    reset_handler();
}

/*******************************************************************************/
/*                             GLOBAL FUNCTION DEFINITIONS                     */
/*******************************************************************************/
int main() 
{
    stdio_init_all();

    LOG("Bootloader started - looking for a valid application...\n");
    uint8_t bank = select_bank();
    if (bank == INVALID_BANK)
    {
        LOG("No valid application found - entering recovery mode\n");
        //enter_recovery_mode(); TODO - implement recovery mode
        while(1) tight_loop_contents(); // For now, just loop forever
    }

    LOG("Jumping to the application in Bank %c\n", (bank == BANK_A) ? 'A' : 'B');
    jump_to_application(bank_address(bank));

    /* Should never reach here */
    while (1) 
    {
        tight_loop_contents();
    }
}
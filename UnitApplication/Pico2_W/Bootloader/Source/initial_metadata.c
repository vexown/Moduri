#include "metadata.h"

__attribute__((section(".boot_config")))
const boot_metadata_t initial_metadata =
{
    .magic = BOOT_METADATA_MAGIC,
    .active_bank = BANK_A,  // Default to bank A
    .update_pending = false,
    .boot_attempts = 0
};
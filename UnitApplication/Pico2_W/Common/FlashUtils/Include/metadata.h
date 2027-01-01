#ifndef METADATA_H
#define METADATA_H

#include <stdint.h>
#include <stdbool.h>

/* Magic number for metadata validation */
#define BOOT_METADATA_MAGIC 0xB007B007

/* Bank definitions */
#define BANK_A 0
#define BANK_B 1
#define INVALID_BANK 0xFF

/* Metadata structure. The version and size of an image are in its own header, see image_header.h */
typedef struct 
{
    uint32_t magic;           // Magic number for validation
    uint8_t active_bank;      // 0 = Bank A, 1 = Bank B
    bool update_pending;      // Update requested flag
    uint8_t boot_attempts;    // Number of boot attempts
} boot_metadata_t;

#endif // METADATA_H
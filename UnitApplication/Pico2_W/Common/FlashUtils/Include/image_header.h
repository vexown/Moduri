#ifndef IMAGE_HEADER_H
#define IMAGE_HEADER_H

/*
 * Image header: the first 512 bytes of moduri.bin, and so the first 512 bytes of each bank. It lets the application
 * and the bootloader check that a bank holds a complete, undamaged image made for this product.
 *
 * Who fills it in:
 *   - magic, version, product:  the compiler (Application/image_header.c, values from fw_version.h)
 *   - image_size_bytes, sha256: Tools/fill_image_header.py, after linking
 *
 * The hash covers everything after itself: the rest of the header and the whole application.
 */

#include <assert.h>
#include <stdint.h>
#include <stdbool.h>

/* The fields only need 60 bytes. The rest is padding for the vector table, which comes right after the header and can't
 * start just anywhere. Its address must be a multiple of a power of 2 that is at least 128 bytes and at least
 * "Number of Exceptions supported x4" (Armv8-M Architecture Reference Manual, DDI0553B.z, B3.30, rule RLFDL, p. 141).
 * Exceptions here means the entries of the vector table: system exceptions and interrupts, 4 bytes each.
 * Our table has 16 + 52 entries (52 = NUM_IRQS in platform_defs.h, pico-sdk 2.1.1) of 4 bytes = 272 bytes, and the next
 * power of 2 is 512. With a smaller alignment, the CPU may use the wrong entry for the higher interrupts (rule RVDPD, p. 142).
 * The SDK doesn't take care of this. Its .vectors section only asks for 4 bytes (".align 2" in crt0.S, pico-sdk 2.1.1),
 * probably because normally it is the first thing in flash, where the address is always right. */
#define IMAGE_HEADER_SIZE_BYTES     512u        // must match application.ld

#define IMAGE_HEADER_MAGIC          0x48444F4Du // arbitrary choice, reads "MODH" (Moduri header) in a hex dump, because we are little-endian
#define IMAGE_PRODUCT_SIZE_BYTES    16u         // arbitrary choice: 15 characters + terminating zero

/* flash_range_program() only writes multiples of 256 bytes (RP2350 datasheet, 5.4.8.11, p. 356), so the image is padded */
#define IMAGE_ALIGNMENT_BYTES       256u        // must match Tools/fill_image_header.py

typedef struct
{
    uint8_t  sha256[32];                        // 32 bytes = 256 bits. SHA-256 of all bytes after this field, up to image_size_bytes
    uint32_t magic;                             // IMAGE_HEADER_MAGIC
    uint32_t version;                           // FW_VERSION of the image
    uint32_t image_size_bytes;                  // size of the whole image, with this header and the padding
    char     product[IMAGE_PRODUCT_SIZE_BYTES]; // FW_PRODUCT_NAME, filled up with zeros
    uint8_t  reserved[452];                     // zeros, fills the header up to 512 bytes
} image_header_t;

static_assert(sizeof(image_header_t) == IMAGE_HEADER_SIZE_BYTES, "image_header_t must be exactly IMAGE_HEADER_SIZE_BYTES long");

/* Result of an image check */
typedef enum
{
    IMAGE_OK = 0,
    IMAGE_NO_HEADER,        // wrong magic: erased bank, or an image without a header
    IMAGE_WRONG_PRODUCT,
    IMAGE_BAD_SIZE,
    IMAGE_BAD_VECTORS,      // stack pointer or reset handler outside the expected memory
    IMAGE_BAD_HASH          // incomplete or damaged
} image_status_t;

/*
 * Function: check_image_header
 * 
 * Description: Checks only the header: magic, product and whether the size makes sense. The header can be in RAM, so
 * this can be used before anything is written to flash.
 * 
 * Parameters:
 *   - header: the header to check (4-byte aligned)
 * 
 * Returns: image_status_t (IMAGE_OK, IMAGE_NO_HEADER, IMAGE_WRONG_PRODUCT or IMAGE_BAD_SIZE)
 */
image_status_t check_image_header(const image_header_t *header);

/*
 * Function: check_image
 * 
 * Description: Full check of the image in a bank: header, vector table and SHA-256. Uses the SHA-256 hardware, which
 * can only do one calculation at a time, so don't call it from two tasks at once.
 * 
 * Parameters:
 *   - bank_start: APP_BANK_A_START or APP_BANK_B_START
 * 
 * Returns: image_status_t
 */
image_status_t check_image(uint32_t bank_start);

/* Short description of a status, for logging */
const char *image_status_text(image_status_t status);

#endif // IMAGE_HEADER_H

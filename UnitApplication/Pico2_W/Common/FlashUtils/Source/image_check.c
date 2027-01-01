#include <string.h>
#include "pico/stdlib.h"
#include "hardware/structs/sha256.h"
#include "flash_layout.h"
#include "fw_version.h"
#include "image_header.h"

#define SHA256_SIZE_BYTES       32u // size of the result, 256 bits
#define SHA256_BLOCK_WORDS      16u // the hardware works on blocks of 512 bits = 16 words (datasheet, see below)

static_assert(sizeof(FW_PRODUCT_NAME) <= IMAGE_PRODUCT_SIZE_BYTES, "FW_PRODUCT_NAME is too long for the image header");

static void sha256_write_word(uint32_t word)
{
    /* Goes low for a moment after every 16 words, while the hardware processes the block */
    while (!(sha256_hw->csr & SHA256_CSR_WDATA_RDY_BITS)) tight_loop_contents();

    sha256_hw->wdata = word;
}

/*
 * SHA-256 with the hardware accelerator.
 *
 * The algorithm only takes whole blocks, so the message is extended with a single 1 bit, then zeros, and finally the
 * message length in bits as a 64-bit big-endian number. The hardware leaves this to us.
 *
 * SHA-256 is defined for big-endian words and we are little-endian. The hardware swaps the bytes of everything we write
 * (BSWAP). So for the length we swap once more ourselves, and the same for the result.
 *
 * References: RP2350 datasheet, RP-008373-DS-4, release 9 (19/11/2026)
 *   - steps and padding:         12.13 and 12.13.1, p. 1131
 *   - block size, byte order:    12.13.2 and 12.13.3, p. 1132
 *   - CSR register:              table 1390, p. 1133
 *
 * Written by ourselves because this is a learning project. The pico_sha256 library from pico-sdk 2.1.1 would work too. It
 * also has a lock, which we don't need as long as only check_image() uses the hardware.
 *
 * size_bytes must be a multiple of 4.
 */
static void calculate_sha256(const uint32_t *data, uint32_t size_bytes, uint8_t result[SHA256_SIZE_BYTES])
{
    uint32_t size_words = size_bytes / 4u;
    uint64_t size_bits = (uint64_t)size_bytes * 8u;

    sha256_hw->csr = SHA256_CSR_BSWAP_BITS | SHA256_CSR_START_BITS;

    for (uint32_t i = 0; i < size_words; i++) sha256_write_word(data[i]);

    /* The 1 bit is the highest bit of the next byte: 0x80 */
    sha256_write_word(0x00000080u);

    /* Zeros, until there is room for exactly the 2 words of the length in the block */
    for (uint32_t i = size_words + 1u; (i % SHA256_BLOCK_WORDS) != (SHA256_BLOCK_WORDS - 2u); i++) sha256_write_word(0);

    sha256_write_word(__builtin_bswap32((uint32_t)(size_bits >> 32)));
    sha256_write_word(__builtin_bswap32((uint32_t)size_bits));

    while (!(sha256_hw->csr & SHA256_CSR_SUM_VLD_BITS)) tight_loop_contents();

    for (uint32_t i = 0; i < SHA256_SIZE_BYTES / 4u; i++)
    {
        uint32_t word = __builtin_bswap32(sha256_hw->sum[i]);
        memcpy(&result[i * 4u], &word, sizeof(word));
    }
}

image_status_t check_image_header(const image_header_t *header)
{
    /* C fills the rest of the array with zeros, like in the header. It does that without static too (C17, N2176, 6.7.9,
     * paragraph 21, p. 102). static only avoids building the array on the stack at every call. */
    static const char product[IMAGE_PRODUCT_SIZE_BYTES] = FW_PRODUCT_NAME;

    if (header->magic != IMAGE_HEADER_MAGIC) return IMAGE_NO_HEADER;
    if (memcmp(header->product, product, sizeof(product)) != 0) return IMAGE_WRONG_PRODUCT;

    if (header->image_size_bytes <= IMAGE_HEADER_SIZE_BYTES ||
        header->image_size_bytes > APP_BANK_SIZE ||
        (header->image_size_bytes % IMAGE_ALIGNMENT_BYTES) != 0) return IMAGE_BAD_SIZE;

    return IMAGE_OK;
}

image_status_t check_image(uint32_t bank_start)
{
    const image_header_t *header = (const image_header_t *)bank_start;

    /* This comes first, the size has to be right before we can use it for the hash */
    image_status_t status = check_image_header(header);
    if (status != IMAGE_OK) return status;

    const uint32_t *vector_table = (const uint32_t *)(bank_start + IMAGE_HEADER_SIZE_BYTES);

    /* Initial stack pointer should be in RAM: 0x20000000 - 0x20082000 (512KB + 2 * 4KB, same as in application.ld) */
    if (vector_table[0] < 0x20000000 || vector_table[0] > 0x20082000) return IMAGE_BAD_VECTORS;

    /* Reset handler should be inside the image, at the address the application is linked for */
    if (vector_table[1] < APP_XIP_START + IMAGE_HEADER_SIZE_BYTES ||
        vector_table[1] >= APP_XIP_START + header->image_size_bytes) return IMAGE_BAD_VECTORS;

    uint8_t calculated_hash[SHA256_SIZE_BYTES];
    calculate_sha256((const uint32_t *)(bank_start + SHA256_SIZE_BYTES), header->image_size_bytes - SHA256_SIZE_BYTES, calculated_hash);

    if (memcmp(calculated_hash, header->sha256, SHA256_SIZE_BYTES) != 0) return IMAGE_BAD_HASH;

    return IMAGE_OK;
}

const char *image_status_text(image_status_t status)
{
    switch (status)
    {
        case IMAGE_OK:              return "OK";
        case IMAGE_NO_HEADER:       return "no image header";
        case IMAGE_WRONG_PRODUCT:   return "made for another product";
        case IMAGE_BAD_SIZE:        return "wrong size";
        case IMAGE_BAD_VECTORS:     return "wrong vector table";
        case IMAGE_BAD_HASH:        return "wrong SHA-256, incomplete or damaged";
        default:                    return "unknown status";
    }
}

#include "fw_version.h"
#include "image_header.h"

/*
 * Header of this image, see image_header.h. application.ld puts it at the very beginning, before the vector table.
 * Tools/fill_image_header.py fills in sha256 and image_size_bytes in moduri.bin after linking. They stay 0 in moduri.elf, which
 * is only used for debugging.
 */
__attribute__((section(".image_header"), used))
const image_header_t image_header =
{
    .magic = IMAGE_HEADER_MAGIC,
    .version = FW_VERSION,
    .product = FW_PRODUCT_NAME,
};

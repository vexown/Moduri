#!/usr/bin/env python3
"""Completes the image header in moduri.bin. Runs automatically after linking (Application/CMakeLists.txt).

Pads the file to a multiple of 256 bytes, then fills in the image size and the SHA-256. The padding is for the flash, not
for the hash: flash_range_program() only writes multiples of 256 bytes (RP2350 datasheet, RP-008373-DS-4, release 9,
5.4.8.11, p. 356). It is 0xFF because that is what erased flash contains.

The header format is described in Common/FlashUtils/Include/image_header.h and the values below must match it.

Usage: fill_image_header.py <moduri.bin>      (the file is changed in place)
"""
import hashlib
import struct
import sys

HEADER_MAGIC = 0x48444F4D   # reads "MODH" in a hex dump
HEADER_SIZE_BYTES = 512
ALIGNMENT_BYTES = 256       # the file is padded to a multiple of this

# Header fields, offsets from the start of the file
HASH_OFFSET_BYTES = 0       # the first field, the hash covers everything after it
HASH_SIZE_BYTES = 32        # 256 bits
MAGIC_OFFSET_BYTES = 32
VERSION_OFFSET_BYTES = 36
IMAGE_SIZE_OFFSET_BYTES = 40
PRODUCT_OFFSET_BYTES = 44
PRODUCT_SIZE_BYTES = 16     # filled up with zeros


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = sys.argv[1]

    with open(path, "rb") as file:
        image = bytearray(file.read())

    if len(image) <= HEADER_SIZE_BYTES or struct.unpack_from("<I", image, MAGIC_OFFSET_BYTES)[0] != HEADER_MAGIC:
        sys.exit(f"Error: {path} doesn't start with an image header")

    # The last "%" turns 256 into 0 when the length is already right
    padding_size_bytes = (ALIGNMENT_BYTES - (len(image) % ALIGNMENT_BYTES)) % ALIGNMENT_BYTES
    image += b"\xff" * padding_size_bytes
    struct.pack_into("<I", image, IMAGE_SIZE_OFFSET_BYTES, len(image))

    # The hash covers everything after itself, so this has to be the last change to the image
    hash_end_bytes = HASH_OFFSET_BYTES + HASH_SIZE_BYTES
    image[HASH_OFFSET_BYTES:hash_end_bytes] = hashlib.sha256(image[hash_end_bytes:]).digest()

    with open(path, "wb") as file:
        file.write(image)

    version = struct.unpack_from("<I", image, VERSION_OFFSET_BYTES)[0]
    product = image[PRODUCT_OFFSET_BYTES:PRODUCT_OFFSET_BYTES + PRODUCT_SIZE_BYTES].rstrip(b"\0").decode()
    print(f"Image header: {product} {version >> 16 & 0xFF}.{version >> 8 & 0xFF}.{version & 0xFF}, "
          f"{len(image)} bytes, SHA-256 {image[HASH_OFFSET_BYTES:hash_end_bytes].hex()}")


if __name__ == "__main__":
    main()

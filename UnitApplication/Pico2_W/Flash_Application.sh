#!/bin/bash

# Both banks get the same image. It has to be the .bin with an explicit bank address: the ELF is linked at
# 0x10400000, which is just past the end of the 4MB flash. The boot ROM wraps such UF2 writes back to the start
# of flash, where the bootloader is (RP2350 datasheet, RP-008373-DS-4, release 9, 5.5.2, p. 366). We assume the
# same can happen with OpenOCD (not tested, to protect the bootloader).
# The addresses below are APP_BANK_A_START and APP_BANK_B_START from Common/FlashUtils/Include/flash_layout.h.

echo "Flashing both banks using Picoprobe and OpenOCD..."

# Set the path to the OpenOCD installation directory
OPENOCD_PATH="../Dependencies/openocd"

# Flash Bank A
echo "Flashing Bank A..."
$OPENOCD_PATH/src/openocd \
    -s "$OPENOCD_PATH/tcl" \
    -f "$OPENOCD_PATH/tcl/interface/cmsis-dap.cfg" \
    -f "$OPENOCD_PATH/tcl/target/rp2350.cfg" \
    -c "adapter speed 5000" \
    -c "program output/moduri.bin 0x10040000 verify reset exit"

if [ $? -ne 0 ]; then
    echo "Error: Failed to flash Bank A"
    exit 1
fi
echo "Bank A flashed successfully"

# Flash Bank B
echo "Flashing Bank B..."
$OPENOCD_PATH/src/openocd \
    -s "$OPENOCD_PATH/tcl" \
    -f "$OPENOCD_PATH/tcl/interface/cmsis-dap.cfg" \
    -f "$OPENOCD_PATH/tcl/target/rp2350.cfg" \
    -c "adapter speed 5000" \
    -c "program output/moduri.bin 0x10220000 verify reset exit"

if [ $? -ne 0 ]; then
    echo "Error: Failed to flash Bank B"
    exit 1
fi
echo "Bank B flashed successfully"

echo "Both banks flashed successfully!"
echo "Press any key to exit the script."
read -n 1 -s
echo "Exiting the script."
    

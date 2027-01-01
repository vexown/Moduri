# How OTA Works in Moduri (Pico 2 W / RP2350)

> Working document. Written from commit `c931ede`, then updated for the single-image layout (one application image that runs from either bank, ch. 6).
> Each chapter goes deeper than the one before it. Chapters 1–3 give the whole picture, chapters 4–14 walk through the code, and chapters 15–16 cover failure behaviour and the gaps I found while reading.
>
> All paths are relative to `UnitApplication/Pico2_W/` unless stated otherwise.

---

## Table of contents

1. [The concept in one page](#1-the-concept-in-one-page)
2. [Architecture: the actors and who does what](#2-architecture-the-actors-and-who-does-what)
3. [The end-to-end story of one update](#3-the-end-to-end-story-of-one-update)
4. [Flash memory layout](#4-flash-memory-layout)
5. [The boot metadata record](#5-the-boot-metadata-record)
6. [Build system: one image that runs from either bank](#6-build-system-one-image-that-runs-from-either-bank)
7. [Provisioning a board for the first time](#7-provisioning-a-board-for-the-first-time)
8. [The server side: Apache2, certificate, upload](#8-the-server-side-apache2-certificate-upload)
9. [The bootloader in detail](#9-the-bootloader-in-detail)
10. [Triggering an update: the WiFi state machine](#10-triggering-an-update-the-wifi-state-machine)
11. [The download module in detail (`WiFi_OTA_download.c`)](#11-the-download-module-in-detail-wifi_ota_downloadc)
12. [The transport underneath TLS: lwIP → buffer → mbedTLS](#12-the-transport-underneath-tls-lwip--buffer--mbedtls)
13. [Writing to flash while running from flash](#13-writing-to-flash-while-running-from-flash)
14. [Watchdog interplay and the first boot after an update](#14-watchdog-interplay-and-the-first-boot-after-an-update)
15. [Failure modes: what happens if…](#15-failure-modes-what-happens-if)
16. [Known gaps, TODOs and suspicious spots](#16-known-gaps-todos-and-suspicious-spots)
17. [File index](#17-file-index)

---

## 1. The concept in one page

**OTA (Over-The-Air) update** means the board replaces its own application firmware with a new build. The new build is fetched over WiFi, so no debug probe or USB cable is involved.

The scheme here is the classic **dual-bank (A/B) update with a small custom bootloader**:

- Flash holds **two application slots** ("banks"), **A** and **B**, each big enough for a full application.
- At any moment **one bank is active**: it is the one that runs. The other is **inactive**, a spare slot.
- To update, the running application downloads the new image **into the inactive bank** while it keeps executing from the active one. The running code never overwrites itself.
- When the download completes, the application sets a flag (`update_pending`) in a small **metadata record** in flash and reboots.
- A **bootloader** sits at the very start of flash and runs on every boot. It reads the metadata. If an update is pending, it does a sanity check on the inactive bank, **flips which bank is active**, and jumps into it.

```
          before update                         after update + reboot
   ┌──────────────┬──────────────┐       ┌──────────────┬──────────────┐
   │   Bank A     │   Bank B     │       │   Bank A     │   Bank B     │
   │  v1.0 (RUN)  │   (spare)    │  ──►  │ v1.0 (spare) │  v1.1 (RUN)  │
   └──────────────┴──────────────┘       └──────────────┴──────────────┘
          ▲ active_bank = A                               ▲ active_bank = B
```

The main benefit of A/B: **the old firmware is untouched until the switch**. If the download fails halfway, nothing is lost. The board reboots into the same old bank.

What the scheme here does **not** do yet: verify image integrity (CRC/hash), verify authenticity (signature), roll back automatically when a new image fails to boot, or prevent downgrades. The metadata has fields reserved for some of these (`app_crc`, `app_size`, `boot_attempts`), but nothing uses them yet. Chapter 16 covers this.

---

## 2. Architecture: the actors and who does what

```
 ┌───────────────────────────── Developer PC ─────────────────────────────┐
 │                                                                         │
 │  Build.sh ──► output/moduri.bin, bootloader.elf, metadata.bin           │
 │                                                                         │
 │  UploadImageToServer.sh ──► /var/www/html/firmware.bin                  │
 │                                                                         │
 │  Apache2 (HTTPS :443, self-signed cert, 75 KB/s rate limit)             │
 │                                                                         │
 │  CentralApplication/client_TCP.py or server_TCP.py  (sends "cmd:5")     │
 └──────────────▲──────────────────────────────────────▲──────────────────┘
                │ HTTPS GET /firmware.bin               │ plain TCP :8080
                │ (TLS 1.2 via mbedTLS)                 │ command channel
 ┌──────────────┴──────────────────────────────────────┴──────────────────┐
 │                         Pico 2 W (RP2350)                               │
 │                                                                         │
 │  ┌─ Application (running from active bank) ──────────────────────────┐  │
 │  │ networkTask → WiFi_MainFunction() state machine                    │  │
 │  │   LISTENING/ACTIVE ──cmd:5──► UPDATE ──► WiFi_UpdateState()        │  │
 │  │                                   │                                │  │
 │  │                                   ▼                                │  │
 │  │   WiFi_OTA_download.c: TLS + HTTP GET + stream into inactive bank  │  │
 │  │       ▲ mbedTLS BIO callbacks                                      │  │
 │  │   WiFi_TCP.c: lwIP raw TCP client, 64 KB rx buffer, flow control   │  │
 │  │                                   │                                │  │
 │  │   FlashUtils: write_to_flash(), read/write_metadata_to_flash()     │  │
 │  │                                   │                                │  │
 │  │   set update_pending=true ──► reset_system() (watchdog reboot)     │  │
 │  └────────────────────────────────────────────────────────────────────┘  │
 │                                                                         │
 │  ┌─ Bootloader (0x10000000, every boot) ─────────────────────────────┐  │
 │  │ read metadata → if update_pending: validate inactive bank, flip   │  │
 │  │ active_bank, write metadata → map active bank to 0x10400000       │  │
 │  │ (ATRANS) → set VTOR/MSP → jump to 0x10400000                      │  │
 │  └────────────────────────────────────────────────────────────────────┘  │
 └─────────────────────────────────────────────────────────────────────────┘
```

| Actor | Lives in | Responsibility |
|---|---|---|
| **Bootloader** | `Bootloader/main.c` | Picks the bank to run, applies the bank switch, maps that bank to the application window, jumps to the app |
| **Metadata** | 4 KB sector at `0x1003F000`, struct in `Common/FlashUtils/Include/metadata.h` | Shared state between bootloader and app (`active_bank`, `update_pending`, `version`) |
| **FlashUtils** | `Common/FlashUtils/` | Library linked into **both** the bootloader and the app: flash layout constants, metadata read/write, raw flash write |
| **WiFi state machine** | `Application/WiFi/Source/WiFi_main.c` | Receives `cmd:5`, runs the update flow, sets `update_pending`, reboots |
| **OTA downloader** | `Application/WiFi/Source/WiFi_OTA_download.c` | TLS session, HTTP GET, header parsing, streaming the body into the inactive bank, resume on disconnect |
| **TCP client** | `Application/WiFi/Source/WiFi_TCP.c` | lwIP raw-API client, receive buffer, flow control, the send/recv callbacks mbedTLS uses |
| **OTA config** | `Application/WiFi/Include/WiFi_OTA_Config.h` | Server IP, port, path, and the CA certificate compiled into the firmware |
| **Watchdog supervisor** | `Application/OS/Source/WatchdogSupervisor.c` | Performs the reboot when `reset_system()` asks for it |
| **Server** | Apache2 on your PC, `Docs/OTA_Apache2_Setup.md` | Serves `/firmware.bin` over HTTPS, rate-limited |

---

## 3. The end-to-end story of one update

This is the full timeline, assuming the board currently runs from **Bank A**.

**On the PC**
1. `./Build.sh` builds the bootloader, `metadata.bin`, and the application image, which runs from either bank (see ch. 6).
2. `./UploadImageToServer.sh` copies `output/moduri.bin` to `/var/www/html/firmware.bin` and restarts Apache.
3. You send `cmd:5` over the normal TCP command channel (port 8080) to the Pico.

**On the Pico (application, Bank A)**

4. `WiFi_ProcessCommand()` sees `PICO_TRANSITION_TO_UPDATE_MODE` (5) and sets `WiFiState = UPDATE`.
5. On the next `WiFi_MainFunction()` tick, `WiFi_UpdateState()` runs. It disconnects from the command server, opens a new TCP connection to `OTA_HTTPS_SERVER_IP_ADDRESS:443`, and calls `download_firmware()`.
6. `download_firmware()`:
   - tells the watchdog supervisor that an update is running (ch. 14.1),
   - asks `check_active_bank()` → running from A, so the **target is B** (flash offset `0x220000`),
   - sets up mbedTLS and runs the TLS handshake,
   - sends `GET /firmware.bin`,
   - parses the HTTP response headers (`200 OK`, `Content-Length`),
   - accumulates the body in a 64 KB RAM buffer and flushes each full buffer to Bank B one 4 KB sector at a time,
   - writes the final partial buffer,
   - closes TLS/TCP and tells the supervisor that the update is over.
7. Back in `WiFi_UpdateState()`: if the result is `0` (complete), it reads the metadata, sets `update_pending = true`, writes it back, and calls `reset_system()`.
8. `reset_system()` asks the watchdog supervisor to stop petting the watchdog. About 2 s later the hardware watchdog resets the chip.

**On the Pico (bootloader)**

9. The bootrom runs the bootloader at `0x10000000`. It reads the metadata: valid magic, `active_bank = A`, `update_pending = true`.
10. `handle_pending_update()` checks Bank B's vector table (initial SP in RAM, reset vector inside the application window). The check passes, so it sets `active_bank = B`, `update_pending = false`, `boot_attempts = 0`, and writes the metadata.
11. `jump_to_application(0x10220000)`: it maps Bank B to `0x10400000`, sets VTOR there, loads MSP from the vector table, and jumps to the reset handler.

**On the Pico (application, Bank B, new firmware)**

12. Normal startup runs. In `OS_manager.c` the app logs "Running from Bank B". It sees that the metadata `version` differs from the compiled-in `FW_VERSION` and writes the new version into the metadata.
13. Done. The next update will target **Bank A**.

---

## 4. Flash memory layout

The Pico 2 W has a 4 MB Winbond W25Q32 QSPI NOR flash. The RP2350 maps it with **XIP (execute-in-place)** at `0x10000000`. The CPU fetches instructions straight from it through a 16 KB cache.

Defined in `Common/FlashUtils/Include/flash_layout.h`:

```
 XIP address      Flash offset   Size        Region
 ───────────────────────────────────────────────────────────────────
 0x10000000       0x000000       252 KB      Bootloader            (BOOTLOADER_START/SIZE)
 0x1003F000       0x03F000         4 KB      Boot config/metadata  (BOOT_CONFIG_START/SIZE)
 0x10040000       0x040000     1 920 KB      Application Bank A    (APP_BANK_A_START/OFFSET)
 0x10220000       0x220000     1 920 KB      Application Bank B    (APP_BANK_B_START/OFFSET)
 0x10400000       0x400000                   end of flash
```

Above the physical flash there is one more address range, the **application window** at `0x10400000` (`APP_XIP_START`). It isn't extra memory: the bootloader makes the active bank visible there (ch. 6.2). The application is linked for this address.

252 + 4 + 1920 + 1920 = 4096 KB, so the whole chip is allocated with nothing left over.

Things to note:

- **Two address spaces.** Code *runs at* XIP addresses (`0x10xxxxxx`). The SDK erase/program functions (`flash_range_erase`, `flash_range_program`) take **offsets from the start of flash** (`0x00xxxxxx`). That is why the header has both `APP_BANK_B_START` (XIP) and `APP_BANK_B_OFFSET` (physical). `flash_operations.h` has a warning box about this, because mixing them up is a classic bug.
- **Erase granularity is 4 KB (one sector); program granularity is 256 bytes (one page).** NOR flash can only flip bits 1→0 when programming, so a region must be erased (all `0xFF`) before it is rewritten. This drives every write strategy below.
- **The metadata gets a whole 4 KB sector.** The record is only 24 bytes, but it must be erasable on its own without touching the bootloader or Bank A.
- The bootloader asserts at compile time that both banks are **64 KB aligned** (`Bootloader/main.c:25-26`).
- The header still carries a `TODO - values below are not fully correct, just a placeholder`. The numbers do match the linker scripts and the flashing scripts, though, so they are consistent across the project.

The same layout is duplicated in these places, which must all agree:

| Where | What it hard-codes |
|---|---|
| `Bootloader/bootloader.ld` | `BOOTLOADER_FLASH ORIGIN = 0x10000000, LENGTH = 252K` |
| `Application/application.ld` | `APP_FLASH ORIGIN = 0x10400000, LENGTH = 1920K` |
| `Flash_Bootloader.sh` | `program output/metadata.bin 0x1003F000` |
| `Flash_Application.sh` | writes `moduri.bin` to `0x10040000` and `0x10220000` |

---

## 5. The boot metadata record

### 5.1 The struct

`Common/FlashUtils/Include/metadata.h`:

```c
#define BOOT_METADATA_MAGIC 0xB007B007

typedef struct {
    uint32_t magic;           // validity marker
    uint8_t  active_bank;     // 0 = A, 1 = B
    uint32_t version;         // packed 0x00MMmmpp
    uint32_t app_size;        // unused (always 0)
    uint32_t app_crc;         // unused (always 0)
    bool     update_pending;  // set by app after a good download, cleared by bootloader
    uint8_t  boot_attempts;   // reset to 0 everywhere, never incremented
} boot_metadata_t;
```

With natural ARM alignment this is **24 bytes**. Here is the `metadata.bin` from the last build, decoded:

```
offset  bytes          field
00      07 b0 07 b0    magic          = 0xB007B007 (little endian)
04      00             active_bank    = 0 (A)
05      00 00 00       padding
08      00 01 01 00    version        = 0x00010100 → 1.1.0
0C      00 00 00 00    app_size       = 0
10      00 00 00 00    app_crc        = 0
14      00             update_pending = false
15      00             boot_attempts  = 0
16      00 00          padding
```

The version encoding comes from `Common/FlashUtils/Include/fw_version.h`. `FW_VERSION_MAJOR/MINOR/PATCH` are bumped by hand and packed as `(maj<<16)|(min<<8)|pat`.

### 5.2 Reading it

`read_metadata_from_flash()` (`flash_operations.c:7`) is simple. It points a `const boot_metadata_t*` at `0x1003F000` (an XIP read, so a plain memory read). If `magic` doesn't match it returns `false`. Otherwise it `memcpy`s the struct into RAM. No CRC is involved: the magic number is the only validity check.

`check_current_fw_version()` is built on top of it: it returns `version`, or `0xFFFFFFFF` if the metadata is invalid.

`check_active_bank()` does **not** use the metadata. It reads the address translation register (ch. 6.2), so it reports the bank the code is really running from: `BANK_A`, `BANK_B` or `INVALID_BANK (0xFF)`.

### 5.3 Writing it

`write_metadata_to_flash()` (`flash_operations.c:25`):

1. Computes the flash offset `0x3F000` and checks 4 KB alignment.
2. Disables interrupts.
3. **Erases the whole 4 KB sector.** From this moment until step 5 the metadata is gone. The sector is all `0xFF`, so the magic is invalid.
4. Builds a 256-byte page buffer filled with `0xFF` and copies the 24-byte struct into its start.
5. Programs that one page.
6. Restores interrupts.

The erase-then-program window is the **one non-atomic moment** of the whole scheme. Chapter 15 explains what happens if power is lost inside it.

### 5.4 Who writes the metadata, and when

| When | Who | What changes |
|---|---|---|
| Factory/first flash | `Flash_Bootloader.sh` writes `metadata.bin` | Initial record: A, `FW_VERSION` of the bootloader build, no update pending |
| Boot, metadata invalid | Bootloader `find_valid_application()` | Recreates the record: A if A looks valid, else B; `version = 0` |
| Boot, update pending | Bootloader `handle_pending_update()` | Flips `active_bank` (or doesn't, if the new bank fails validation); clears `update_pending` |
| App startup, version mismatch | `OS_manager.c:233` | `version = FW_VERSION` |
| Download succeeded | `WiFi_main.c:330-357` | `update_pending = true` |

---

## 6. Build system: one image that runs from either bank

### 6.1 The core problem

An ARM Cortex-M image is **linked for a specific address**. The vector table holds absolute addresses of handlers. Function pointers, literal pools, `.rodata` references and the `.data` load address are all absolute. An image linked for `0x10040000` will not run correctly from `0x10220000`. The code is not position-independent.

The project used to solve this by building the same source twice, once per bank. That broke in practice, because the server only ever offered the Bank B build (ch. 16.1). Now there is **one image**, and the hardware makes it appear at the same address whichever bank it is stored in.

### 6.2 Address translation (ATRANS)

The QMI (QSPI Memory Interface) is the hardware between the CPU and the flash chip. The RP2350 reserves 16 MB of addresses for the chip (`0x10000000`–`0x10FFFFFF`), even though ours is only 4 MB. These *addresses* (not the chip) are split into four 4 MB windows. Each window has an `ATRANSx` register that says which part of the chip is visible through it, so the same flash can be visible at two addresses at once. The project uses two windows:

| Window | Address | Mapping | Used for |
|---|---|---|---|
| 0 | `0x10000000` | identity, never changed | bootloader, metadata, both banks at their physical positions |
| 1 | `0x10400000` | **the active bank**, set by the bootloader | the running application |

```
                     physical flash                  application window
 0x10040000   ┌──────────────────────┐
              │        Bank A        │ ──┐ active = A
 0x10220000   ├──────────────────────┤   ├──►  0x10400000 .. 0x105DFFFF
              │        Bank B        │ ──┘ active = B
 0x10400000   └──────────────────────┘
```

`ATRANS1` (`0x400D0038`) has a `SIZE` field (bits 26:16) and a `BASE` field (bits 11:0), both in units of 4 KB:

```
Bank A active: 0x01E00040   size 0x1E0 (1920 KB), base 0x040 → flash offset 0x040000
Bank B active: 0x01E00220   size 0x1E0 (1920 KB), base 0x220 → flash offset 0x220000
```

Things to remember:
- **The erase/program functions are not affected.** They always take physical flash offsets, so the download code still writes to `APP_BANK_x_OFFSET`.
- **The XIP cache works on virtual addresses.** It doesn't know about ATRANS, so it must be invalidated after the mapping changes.
- **The setting is lost on reset.** The bootloader sets it again on every boot.
- **Never flash `moduri.elf` directly, and don't use GDB `load`.** Its addresses start at `0x10400000`, which is past the end of the 4 MB chip. The boot ROM wraps UF2 writes like that back to the start of flash, onto the bootloader. We assume OpenOCD could do the same (not tested). Use `Flash_Application.sh`, which writes the raw `.bin` to the physical bank addresses. The ELF is only for debug symbols.

References (RP2350 datasheet, RP-008373-DS-4, release 9, 19/11/2026, page numbers as printed in the footer):

| Claim | Where |
|---|---|
| 16 MB of addresses per flash chip | 12.14.1, p. 1136 |
| A bootloader can choose between images linked for the same address | 12.14.1, p. 1136–1137 |
| 4 MB windows, `BASE` and `SIZE`, bus error past `SIZE` | 12.14.4, p. 1143–1144 |
| `ATRANS1` fields and 4 KB units | 12.14.6, table 1417, p. 1161 |
| Cache must be flushed after a change | 12.14.4.2, p. 1144 |
| Identity mapping after reset | 12.14.6, p. 1147 |
| Erase/program take offsets from the start of flash | 5.4.8.10–11, p. 355–356 |
| UF2 writes past the end of flash wrap to the start | 5.5.2, p. 366 |
| `ATRANS1` can be changed without disabling the flash interface | Not in the datasheet. The RP2350 boot ROM does the same, see the comment at `map_bank_to_app_window()` in `Bootloader/main.c`. |

### 6.3 CMake structure

- Top-level `CMakeLists.txt`: enables mbedTLS in the SDK (`PICO_ENABLE_SSL`), points it at `Application/OS/Include/mbedtls_config.h`, and adds the subdirectories in order: `Common/FlashUtils` → `Bootloader` → `Application`.
- `Common/FlashUtils/CMakeLists.txt`: a static library `flash_utils`, linked into both the bootloader and the app. This is how both sides share the same layout constants and metadata code.
- `Application/CMakeLists.txt`: `create_moduri_target(moduri "application.ld")`. It links `pico_mbedtls`, `pico_cyw43_arch_lwip_sys_freertos`, FreeRTOS, etc. The UF2 is made from the `.bin` at Bank A's physical address, not from the ELF, for the reason given above.
- `Bootloader/CMakeLists.txt` builds two things:
  - **`bootloader`**: a normal SDK executable with the custom `bootloader.ld` (252 KB region at `0x10000000`). It links only `pico_stdlib`, `hardware_flash`, `hardware_xip_cache` and `flash_utils`: no RTOS, no WiFi.
  - **`metadata.bin`**: `initial_metadata.c` defines one `const boot_metadata_t` in section `.boot_config`. CMake compiles it as an **object library** and runs `objcopy -O binary` on the `.o`, which yields the raw 24 bytes. (`Bootloader/metadata.ld` exists but nothing references it; the object file is never linked. The address `0x1003F000` is supplied by `Flash_Bootloader.sh` instead.)

### 6.4 Outputs

`Build.sh` copies everything to `output/`:

```
bootloader.{elf,bin,uf2,elf.map}
metadata.bin
moduri.{elf,bin,uf2,elf.map}
```

`moduri.bin` is what OTA ships: raw bytes starting at the bank's first address, with no header. The current app image is ~462 KB.

---

## 7. Provisioning a board for the first time

OTA can only update the **application**. The bootloader and metadata must already be on the board, put there with a debug probe (CMSIS-DAP + OpenOCD):

1. **`./Flash_Bootloader.sh`**: one OpenOCD session that
   - programs `bootloader.elf` (lands at `0x10000000` thanks to its ELF addresses),
   - programs `metadata.bin` at **`0x1003F000`** (a raw `.bin` has no address, so the script supplies it).
2. **`./Flash_Application.sh`**: writes `moduri.bin` to **both** banks, so both start out valid.

After this, `active_bank = A` (from `initial_metadata.c`) and the board boots into Bank A.

> Note on the boot chain (comment block in `Application/main.c`):
> `Boot ROM → (XIP setup) → OTA bootloader → app reset handler → crt0.S → main()`.
> The RP2350 bootrom finds the bootloader's `IMAGE_DEF` block in the first 4 KB of flash and enters it as a normal SDK image. The bootrom has its own native A/B partition-table support, but this project **doesn't use it**. The A/B logic lives entirely in the custom bootloader.

---

## 8. The server side: Apache2, certificate, upload

Full guide: `Docs/OTA_Apache2_Setup.md`. Summary:

### 8.1 Apache2
- Modules `ssl`, `ratelimit`, `headers` are enabled.
- `default-ssl.conf` points at the self-signed cert and key.
- `<Location /firmware.bin>` applies **`RATE_LIMIT` at 75 KB/s** plus no-cache headers. The rate limit is *required*: the Pico can't consume, decrypt and flash data as fast as a LAN can deliver it (ch. 12–13). At 75 KB/s a ~462 KB image takes ~6 s.

### 8.2 Certificate trust model
`Tools/GenerateOTACert.sh <server_ip>`:
- creates an RSA-2048 **self-signed** certificate with `CN=<ip>` and `subjectAltName=IP:<ip>` (365 days by default),
- writes it to `/etc/ssl/certs/apache-selfsigned.crt` and the key to `/etc/ssl/private/…`,
- restarts Apache,
- **prints the cert as a C string literal**, which you paste into `WiFi_OTA_Config.h` as `CA_cert_OTA_server_raw`.

Because the cert is self-signed, it acts as its own CA. Compiling it into the firmware amounts to **certificate pinning**: the Pico is meant to trust exactly this one server. The cert is only compiled into `WiFi_OTA_download.c`, which defines `OTA_INCLUDE_CERTIFICATE` before including the header. That avoids multiple copies of the string.

⚠️ Trust is *meant* to work this way, but see ch. 11.2 and 16: the verification mode is `OPTIONAL` and the result is never checked.

### 8.3 Configuration that must match
- `WiFi_OTA_Config.h`: `OTA_HTTPS_SERVER_IP_ADDRESS`, `OTA_HTTPS_SERVER_PORT` (443), `FIRMWARE_PATH` (`/firmware.bin`), the cert.
- `WiFi_Common.h`: static IP, gateway, netmask, and the command server IP.
- `ModuriConfig.h`: `OTA_ENABLED ON` forces `PICO_W_AS_TCP_SERVER == OFF` (the Pico must be a TCP client) and `USE_STATIC_IP == ON` (compile-time `#error`s otherwise).

### 8.4 Upload
`UploadImageToServer.sh` copies `output/moduri.bin` to `/var/www/html/firmware.bin` and restarts Apache. The same file is right for both banks.

---

## 9. The bootloader in detail

File: `Bootloader/main.c` (~250 lines). It's a bare-metal SDK program: no RTOS, `printf` only in `DEBUG_BUILD`.

### 9.1 Flow

```
main()
 ├─ stdio_init_all()
 ├─ find_valid_application()
 │    ├─ read_metadata_from_flash() ok? ──► return true
 │    ├─ else validate_bank(A)? ──► write fresh metadata {A, version 0} ──► true
 │    ├─ else validate_bank(B)? ──► write fresh metadata {B, version 0} ──► true
 │    └─ else return false ──► "recovery mode" = while(1) (TODO)
 ├─ if update_pending: handle_pending_update()
 │    ├─ inactive = opposite of active_bank
 │    ├─ validate_bank(inactive) fails ──► update_pending=false, keep bank, write metadata
 │    └─ ok ──► flip active_bank, update_pending=false, boot_attempts=0, write metadata
 └─ jump_to_application(active_bank == A ? 0x10040000 : 0x10220000)
```

### 9.2 `validate_bank()`: what "valid" means today

```c
if (vector_table[0] < 0x20000000 || vector_table[0] > 0x20082000) return false; // initial SP in SRAM
if (vector_table[1] < APP_XIP_START ||
    vector_table[1] >= (APP_XIP_START + APP_BANK_SIZE)) return false;           // reset vector in the application window
```

That's the whole check: the first two words *look like* a Cortex-M vector table. In practice:
- An **erased** bank (`0xFFFFFFFF`) fails. Good.
- A **half-written** bank whose first sector was written passes. The OTA writes the start of the image first, so after the first 64 KB chunk lands, the bank "validates".
- An old image linked directly for Bank A or Bank B fails, because its reset vector is outside the application window. Good.
- Another product's image built with the same single-image layout passes. Nothing identifies the product yet (ch. 16.5).
- A corrupted body with an intact vector table passes.

### 9.3 `jump_to_application()`: handing over the CPU

```c
(void)save_and_disable_interrupts();   // no IRQs while we swap vector tables
__dsb(); __isb();
map_bank_to_app_window(app_bank_address); // ATRANS1 → this bank, then invalidate the XIP cache
scb_hw->vtor = APP_XIP_START;          // exceptions now vector through the app's table
app_sp    = ((uint32_t*)APP_XIP_START)[0];
app_reset = ((uint32_t*)APP_XIP_START)[1];
__set_MSP(app_sp);                     // MSR msp, r — the app gets a fresh stack
__dsb(); __isb();
((void(*)(void))app_reset)();          // never returns
```

This is the standard Cortex-M "chain-load" sequence. It does what the hardware does on reset, but for an image at a non-zero offset. The bank is mapped to the application window first (ch. 6.2). The function that does this runs from RAM, so no code is fetched from flash while the mapping changes. Then:
1. **VTOR** (Vector Table Offset Register) tells the core where the exception table is. Once it points at the window, all interrupts go to the app's handlers.
2. **MSP** is loaded from word 0 of the app's table, as the core does at reset.
3. The jump goes to word 1, the app's reset handler (SDK `crt0.S`). That copies `.data`, zeroes `.bss`, runs `runtime_init`, then `main()`.

Interrupts are left disabled. The app's runtime init and FreeRTOS enable what they need.

The bootloader runs its flash writes (metadata) from XIP. That is fine here: it's single-threaded, interrupts are off inside `write_metadata_to_flash()`, and the SDK's `flash_range_*` functions themselves run from RAM.

### 9.4 What the bootloader does *not* do (all marked TODO in the code)
- CRC/hash check of the image (`app_crc`/`app_size` exist but are always 0).
- Signature check.
- Version/anti-rollback check.
- Boot-attempt counting and automatic rollback (`boot_attempts` is never incremented).
- A recovery mode (currently `while(1)`).

---

## 10. Triggering an update: the WiFi state machine

File: `Application/WiFi/Source/WiFi_main.c`.

`WiFi_MainFunction()` runs periodically from the FreeRTOS `networkTask` and switches on `WiFiState`:

```
 INIT ──start_TCP_client(REMOTE_TCP_SERVER_IP_ADDRESS, 8080)──► LISTENING
 LISTENING / ACTIVE_SEND_AND_RECEIVE ──"cmd:5"──► UPDATE
 UPDATE ──► WiFi_UpdateState()   (never returns to the old state: always reboots)
```

Commands arrive as ASCII `"cmd:N"` from `CentralApplication/*.py`. The relevant ones are `cmd:5` (`PICO_TRANSITION_TO_UPDATE_MODE`) and `cmd:6` (`PICO_SHOW_FW_VERSION`, which replies with `FW_VERSION_STR` and the active bank).

`WiFi_UpdateState()` (`WiFi_main.c:301`):

1. `tcp_client_disconnect()` drops the command connection. There is only one global TCP client (`clientGlobal`), so it gets repurposed.
2. `start_TCP_client(OTA_HTTPS_SERVER_IP_ADDRESS, 443)`. On failure it goes to `WiFiState = INIT` and returns, so the board reconnects to the command server.
3. `download_firmware()`, then branches on the result:
   - **`0` (complete):** read metadata → `update_pending = true` → write → read back and log. If the metadata was unreadable, it writes a fresh record with the bank it is really running from (`check_active_bank()`) and `update_pending = true`. Then `reset_system()`.
   - **`> 0` (partial byte count):** log, `reset_system()`.
   - **`< 0` (error):** log, `reset_system()`.

Every outcome reboots. The comments explain why: retrying in the same boot caused lwIP problems. A failed download leaves `update_pending` false, so the reboot lands back in the same old bank.

Logging: with `OTA_ENABLED == ON`, `LOG` is plain `printf` (UART/USB) even in debug builds (`Common.h:28`). Logs are deliberately *not* sent over TCP, because the one TCP connection is the OTA stream.

---

## 11. The download module in detail (`WiFi_OTA_download.c`)

The biggest piece. It runs entirely inside `networkTask`'s context.

### 11.1 Module state

File-scope statics, all reset at the top of `download_firmware()`:

| Variable | Meaning |
|---|---|
| `expected_size` | From `Content-Length` of the initial `200 OK` |
| `total_received` | Bytes **already committed to flash**, not bytes received |
| `flash_buf_pos` | Fill level of the 64 KB staging buffer |
| `http_headers_processed` | Whether the header/body boundary has been passed |
| `header_buf_pos` | Fill level of the 2 KB header accumulator |
| `inactive_bank` | Target bank for this download |
| `reconnect_attempts` | Resume counter |
| `timeout_value` | Absolute tick deadline, reused for handshake and read |

Constants:

```c
#define CHUNK_SIZE            65536   // staging buffer (comment says "32KB" — stale)
#define MAX_FIRMWARE_SIZE     1048576 // 1 MB cap on Content-Length (bank is 1920 KB)
#define HTTP_HEADER_MAX_SIZE  2048
#define HANDSHAKE_TIMEOUT_MS  15000
#define READ_TIMEOUT_MS       30000   // reset after every successful read
#define RECONNECT_MAX_ATTEMPTS 3
```

The 64 KB `flash_buffer` and the 512-byte `http_request` are `static` so they live in `.bss`, not on the 8 KB task stack. The 1 KB `decrypted_data_buffer` is on the stack.

### 11.2 Step 1: setup (`initialize_mbedtls_context`)

```
mbedtls_*_init()                  all five structs to a known state
mbedtls_ctr_drbg_seed(…, "pico_w_ota")   CSPRNG seeded from entropy
                                  (mbedtls_config.h: MBEDTLS_ENTROPY_HARDWARE_ALT —
                                   the SDK supplies the RP2350 TRNG as the source)
mbedtls_x509_crt_parse(CA_cert_OTA_server_raw)   pinned self-signed cert
mbedtls_ssl_config_defaults(CLIENT, STREAM, PRESET_DEFAULT)
mbedtls_ssl_conf_authmode(MBEDTLS_SSL_VERIFY_OPTIONAL)   ⚠
mbedtls_ssl_conf_ca_chain(cert)
mbedtls_ssl_conf_rng(ctr_drbg)
mbedtls_ssl_setup()
mbedtls_ssl_set_hostname(OTA_HTTPS_SERVER_IP_ADDRESS)    SNI + name check
mbedtls_ssl_set_bio(clientGlobal, tcp_send_mbedtls_callback,
                                   tcp_receive_mbedtls_callback, NULL)
```

`mbedtls_config.h` enables TLS 1.2 only, with `MBEDTLS_SSL_MAX_CONTENT_LEN 16384` (full-size records, so mbedTLS's input buffer alone is ~16 KB of heap).

⚠ **`VERIFY_OPTIONAL`** means mbedTLS checks the server cert but **completes the handshake even if the check fails**. The outcome is only available through `mbedtls_ssl_get_verify_result()`, and this code never calls it. As written, the pinned cert gives encryption but **no real server authentication**. With `VERIFY_REQUIRED` (or a `get_verify_result` check after the handshake) the pinning would actually be enforced.

### 11.3 Step 2: handshake

The loop calls `mbedtls_ssl_handshake()` until it returns 0. `WANT_READ`/`WANT_WRITE` mean "call me again", so the loop `vTaskDelay(10ms)` and retries. Any other code fails. A 15 s deadline applies.

### 11.4 Step 3: request

```
GET /firmware.bin HTTP/1.1
Host: 192.168.50.194
Connection: keep-alive
Cache-Control: no-cache
User-Agent: Pico-W-OTA/1.0
```

This is sent with one `mbedtls_ssl_write()`. `WANT_WRITE` is not handled here; the code assumes the small request fits.

### 11.5 Step 4: the read loop

```c
while (now < timeout_value) {
    uint8_t decrypted[1024];
    n = mbedtls_ssl_read(&ssl, decrypted, 1024);
    switch (process_decrypted_data(decrypted, n, flash_buffer)) {
        case  0: goto done;          // complete
        case  1: continue;           // need more
        case -2: attempt_reconnect() or fail;
        default: fail;
    }
}
```

`mbedtls_ssl_read` hands out decrypted application data from the current TLS record, up to 1 KB at a time. When its buffer is empty it pulls more ciphertext through `tcp_receive_mbedtls_callback` (ch. 12), decrypts it, and verifies the record MAC.

### 11.6 `process_decrypted_data()`: the core

**Positive `n` (got plaintext):**
1. It resets the 30 s read deadline.
2. **If headers aren't done**, it feeds bytes one at a time into `process_http_response_headers()`, which copies them into a 2 KB static buffer until it sees `\r\n\r\n`. Then it:
   - requires the status line to start with exactly `HTTP/1.1 200` or `HTTP/1.1 206`,
   - finds `Content-Length:`, parses it with `strtoul`,
   - for `200`: rejects `0` or `> 1 MB`, else stores `expected_size`,
   - for `206`: requires a `Content-Range:` header to exist (it's logged but not parsed),
   - returns 1 ("need more") if the boundary hasn't arrived yet, so headers may span several reads.

   The parser advances `decrypted_data_pos` past the headers. Any body bytes in the same 1 KB read are processed right away.
3. **Body bytes** are `memcpy`'d into `flash_buffer[flash_buf_pos]`. Whenever the buffer reaches 64 KB, it is flushed:

   ```c
   base   = (inactive_bank == A) ? APP_BANK_A_OFFSET : APP_BANK_B_OFFSET;
   offset = base + total_received;
   for each 4 KB sector s in the 64 KB buffer:
       write_to_flash(offset + s, buf + s, 4096);   // erase+program, IRQs off
       vTaskDelay(2 ms);                             // let lwIP/CYW43 breathe
   total_received += 65536;
   flash_buf_pos = 0;
   ```

   So **the image is written strictly sequentially from the start of the bank**, byte offset N of the HTTP body going to `bank_offset + N`. The `.bin` is a raw memory image, so no parsing or relocation is needed.
4. **Completion check:** `total_received + flash_buf_pos >= expected_size` → return 0.

**`n == 0` or `MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY` (server closed):** complete if everything was received, otherwise return −2 (reconnect).
**`WANT_READ`/`WANT_WRITE`:** sleep 10 ms, return 1.
**`MBEDTLS_ERR_SSL_TIMEOUT`** (from the BIO's 5 s wait): return 1. The outer 30 s deadline decides.
**`MBEDTLS_ERR_NET_CONN_RESET`:** return −2.
**Anything else:** return −1.

### 11.7 Step 5: final write

When the loop exits with "complete", `write_last_chunk_to_flash()` flushes the remaining `flash_buf_pos` bytes, sector by sector. The last write is usually shorter than 4 KB. `write_to_flash()` still erases the whole sector (rounded up) and programs only `length` bytes, so the tail of the last sector stays `0xFF`.

Then `total_received == expected_size` → return 0. If it's short, the byte count is returned as "partial".

### 11.8 Resume after a dropped connection (`attempt_reconnect`)

1. `++reconnect_attempts`; give up when it reaches 3. That allows **2** actual reconnects, since the check happens after the increment.
2. `mbedtls_ssl_session_reset()` keeps the config/cert/BIO but drops the session.
3. TCP disconnect, wait 1 s, `tcp_client_connect()` to the OTA server again.
4. A full new TLS handshake (15 s deadline).
5. Send a **Range request**:
   ```
   GET /firmware.bin HTTP/1.1
   Range: bytes=<total_received>-<expected_size-1>
   Connection: close
   ```
6. `http_headers_processed = false`, so the `206 Partial Content` headers get parsed. `expected_size` keeps the value from the original `200`.

Resuming from `total_received` (the last 64 KB boundary that reached flash) is the right idea, but it has a bug: see ch. 16.3.

### 11.9 Step 6: `clean_up()`

On every exit path (success or failure):
- `mbedtls_ssl_close_notify()` + `tcp_client_disconnect()` if still connected,
- free all five mbedTLS structs,
- **`WatchdogSupervisor_UpdateFinished()`**, which makes the supervisor check the heartbeat again (ch. 14).

---

## 12. The transport underneath TLS: lwIP → buffer → mbedTLS

File: `Application/WiFi/Source/WiFi_TCP.c`.

mbedTLS does no networking of its own. You give it two callbacks (the "BIO"), and it calls them whenever it needs to send or receive ciphertext. Here those callbacks sit on top of an lwIP **raw-API** TCP client.

```
 Apache ──TCP segments──► CYW43 WiFi chip ──SPI/PIO──► lwIP (tcpip thread)
                                                           │ tcp_client_recv_callback()
                                                           ▼
                             clientGlobal->receive_buffer[65535]   (guarded by bufferMutex)
                                                           │ xSemaphoreGive(tcp_data_available_semaphore)
                                                           ▼
 networkTask: mbedtls_ssl_read() ─► tcp_receive_mbedtls_callback() ─► tcp_receive_data()
                                                           │ memcpy + memmove (drain)
                                                           ▼
                                        decrypted 1 KB → 64 KB flash_buffer → flash
```

### 12.1 Producer side: `tcp_client_recv_callback()` (`WiFi_TCP.c:1523`)
This runs in lwIP's context whenever a segment arrives. Under `bufferMutex` it:
- appends the pbuf to `receive_buffer` if it fits, and signals `tcp_data_available_semaphore`,
- applies **flow control by withholding ACK credit**:
  - below 50% full (`flow_control_threshold = 32 KB`): it calls `tcp_recved()` and the window stays open,
  - at or above 50%: it sets `flow_throttled` and **doesn't** call `tcp_recved()`, so the advertised TCP window shrinks to zero and Apache must stop sending,
  - while throttled it keeps holding back. The comment explains this was a real OTA bug: clearing the flag here allowed the server to keep sending during a flash write's interrupts-off window, which overflowed the CYW43's RX buffer.
- on overflow, logs `[CRITICAL]` and drops the segment's data.

### 12.2 Consumer side: `tcp_receive_mbedtls_callback()` (`WiFi_TCP.c:335`)
This is called by mbedTLS when it needs ciphertext:
- not connected and buffer empty → `MBEDTLS_ERR_NET_CONN_RESET`,
- buffer empty → loop on `receive_length == 0`, taking the semaphore with 100 ms timeouts, for up to **5 s** → `MBEDTLS_ERR_SSL_TIMEOUT`. (It loops on the real condition, not on the semaphore, because the binary semaphore and the buffer could drift apart. That was another fixed bug.)
- otherwise copies up to `len` bytes out through `tcp_client_process_recv_message()`. That function `memmove`s the remainder to the front of the buffer and, if throttled and now **below 25%** (half the threshold, i.e. hysteresis), calls `tcp_recved(pcb, 65535 - receive_length)` to reopen the window in one step.

`tcp_send_mbedtls_callback()` just calls `tcp_send()` and reports a full send on `ERR_OK`.

### 12.3 Why all this matters for OTA
Flash writes disable interrupts for ~20–50 ms per sector (ch. 13). In that window neither lwIP nor the CYW43 driver runs. If the server is still pushing data, the WiFi chip's internal buffer overflows and packets are lost. The connection then stalls or TLS sees a corrupt record. Three mechanisms keep this bounded:
1. Apache's **75 KB/s rate limit** (coarse),
2. **zero-window flow control** at 50% buffer fill (fine-grained back-pressure),
3. **sector-by-sector flushing with a 2 ms yield** between sectors (ch. 13.3).

---

## 13. Writing to flash while running from flash

This is the most hardware-specific part.

### 13.1 The fundamental problem
The CPU fetches instructions from the same QSPI flash chip that is being erased. During an erase or program operation the flash chip is busy and can't serve reads, and the SDK takes the QSPI interface out of XIP mode to send raw commands. **Any instruction fetch from flash during that window hangs or faults.** That includes an interrupt handler, the other core, or the caller's own next instruction if it lives in flash.

### 13.2 How `write_to_flash()` handles it (`flash_operations.c:74`)
```c
bool __not_in_flash_func(write_to_flash)(uint32_t off, const uint8_t *data, size_t len)
{
    ints = save_and_disable_interrupts();         // no ISR can fetch from flash
    erase [off rounded down to 4K, off+len rounded up to 4K)
    flash_range_program(off, data, len);
    restore_interrupts(ints);
    return true;                                  // no readback verify (TODO)
}
```
- **`__not_in_flash_func`** places the function in SRAM (`.time_critical`), so every instruction on the critical path is RAM-resident. The SDK's `flash_range_erase/program` are already in RAM. There used to be a deterministic hang here at Bank B sector `0x24c000` on the 3rd consecutive OTA. The cause was ch. 16.1: the board was still running from Bank B while erasing it.
- **Interrupts off** stops the RTOS tick, lwIP and CYW43 from running mid-operation.
- **Single-core RTOS** (`configNUMBER_OF_CORES 1`): core 1 isn't running application code, so no cross-core lockout is needed. If you ever go SMP, `flash_safe_execute()` or a multicore lockout becomes mandatory.
- `data` must be in RAM. It is (`flash_buffer` is in `.bss`).

### 13.3 Why sector-by-sector
Erasing and programming 64 KB in one call keeps interrupts off for hundreds of ms. That is long enough to break the TLS stream (ch. 12.3). Writing one 4 KB sector per call caps the interrupt-off window at about one sector's erase+program time. The `vTaskDelay(2)` between sectors lets the tcpip thread send ACKs and drain the CYW43.

### 13.4 Why erase-on-write is safe here
`write_to_flash` always erases before programming. Since the downloader writes each sector exactly once, in order, this doesn't destroy anything. The only exception is the last partial sector, where the leftover bytes become `0xFF`, which is fine.

---

## 14. Watchdog interplay and the first boot after an update

### 14.1 During the download
The hardware watchdog stays on, with its normal 2 s timeout. `download_firmware()` tells the supervisor about the update:
- **`WatchdogSupervisor_UpdateStarted()`** at the start. The TLS handshake keeps the CPU busy for so long that the low-priority `aliveTask` misses its 1.5 s deadline. So during an update the supervisor ignores that heartbeat and keeps petting. It can, because it runs at a much higher priority (30) than the Network task (3).
- **`WatchdogSupervisor_UpdateFinished()`** in `clean_up()`, which goes back to checking the heartbeat.

Two things still protect the board while the heartbeat is ignored:

| Problem | What ends it |
|---|---|
| Interrupts off for too long, or the whole system is stuck | The supervisor can't run either, so the hardware watchdog resets the board |
| The update hangs, but the supervisor still runs | The supervisor stops petting after 60 s (`UPDATE_TIME_LIMIT_MS`) and prints a dump. The next boot reports the task that ran the update (`Netw`) |

The 60 s are a pragmatic choice. The calculation is next to the define in `WatchdogSupervisor.c`.

**Why flash writes don't trigger the watchdog:** interrupts are off while one 4 KB sector is erased and programmed.
- Worst case: 240 ms erase + 16 pages × 2 ms = 272 ms (tSE and tPP max., W25Q32RV datasheet, revision F, 8.6, p. 73).
- Measured: 49.8 ms at most, over the 113 sector writes of one update (one Pico 2 W, timed around `write_to_flash()`).

Tested on a Pico 2 W: a normal update, a freeze with interrupts off in the middle of the download, and an endless loop in the Network task. After both hangs the board reset by itself and stayed on its current firmware.

### 14.2 The reboot
`reset_system()` (`OS_manager.c:278`) → `WatchdogSupervisor_RequestReset()`:
- notifies the supervisor task, which writes `PLANNED_RESET_MARKER` to `scratch[0]` (normally the boot-loop counter) and **stops petting**, so the chip resets about 2 s later,
- if the HW watchdog isn't actually enabled, writes the same marker and calls `watchdog_reboot(0,0,10)` directly.

On the next boot the app's `WatchdogSupervisor_HandleBootResetCause()` finds the marker, logs "Planned restart" and sets the counter to 0. Any other watchdog reset increments the counter. At `MAX_WATCHDOG_RESETS` (3) the board halts in `CriticalErrorHandler`. 60 s of healthy uptime clear it.

The marker is `0xFFFFFFFF` so that it also works with firmware that doesn't know it: that firmware adds 1, which wraps to 0. Any other large value would look like too many resets and halt the board.

### 14.3 First boot of the new image
In `OS_manager.c` (around lines 211–247), before starting the scheduler:
1. `check_active_bank()` (reads ATRANS1, not the metadata) → logs "Running from Bank A/B".
2. Logs the compiled-in `FW_VERSION_STR`.
3. If `metadata.version != FW_VERSION`, it rewrites the metadata with the new version. This happens only on mismatch, to avoid flash wear. The comment notes the field is kept "meaningful for the bootloader (future anti-rollback)".

So the version in metadata always describes the *running* image, and it's updated by the image itself. The OTA process doesn't touch it, and the bootloader doesn't read it.

---

## 15. Failure modes: what happens if…

| Event | Outcome |
|---|---|
| OTA server unreachable | `WiFiState = INIT`, reconnect to command server, still on old bank |
| TLS handshake fails / times out | `download_firmware` → −1 → reboot, old bank |
| Server returns 404 / anything not 200/206 | header parser −1 → reboot, old bank |
| `Content-Length` > 1 MB or 0 | −1 → reboot, old bank |
| Connection drops mid-download | up to 2 Range-resumes (see ch. 16.3 for the bug); then reboot, old bank |
| Power loss mid-download | inactive bank half-written, `update_pending` false → boots old bank. Fine. |
| Power loss **between metadata erase and program** | magic invalid → bootloader recovery picks **A if A validates**, otherwise B; `version = 0`, `update_pending` lost. If you were running from B with a half-written A, it can boot a broken A (ch. 16.4). |
| New image downloads fine but crashes at boot | Watchdog resets → bootloader boots it again (`update_pending` already cleared) → after 3 watchdog resets the app's `CriticalErrorHandler` halts. **No automatic rollback** to the old bank. |
| New image's vector table looks wrong | Bootloader clears `update_pending`, stays on old bank. |
| No valid bank at all | Bootloader spins in `while(1)` |
| Update hangs | Watchdog reset, after about 2 s if the whole system is stuck, or at the 60 s limit if only the update is (ch. 14.1). Old bank. |

---

## 16. Known gaps, TODOs and suspicious spots

Found while reading the code for this document. 16.1 is fixed and tested on hardware. The others are still open.

### 16.1 FIXED: the Bank B build was written into Bank A
There used to be one image per bank, but the server always offered the Bank B build. The first update (A → B) was fine. The second one wrote the B-linked image into Bank A. The bootloader accepted it and jumped to its reset vector, which was **in Bank B**: the metadata said A, but the CPU ran the *old* code from B. The third update then erased Bank B while running from it, and hung at `0x24c000`.

The single-image layout (ch. 6) removes the cause. The bootloader also rejects images that aren't linked for the application window.

Tested on a Pico 2 W with images whose contents differ almost completely: A → B → A → B, each time running the new version from the expected bank and writing `0x24c000` without a hang. Both banks matched the original files afterwards. An old B-linked image was rejected, and the board stayed on its current firmware.

### 16.2 TLS server authentication isn't enforced
`MBEDTLS_SSL_VERIFY_OPTIONAL` plus never calling `mbedtls_ssl_get_verify_result()` (ch. 11.2) means any server at that IP with *any* certificate is accepted. Together with no image signature, anyone on the LAN who can answer at that IP can flash arbitrary code. Switching to `MBEDTLS_SSL_VERIFY_REQUIRED` alone would break every update: mbedTLS 2.28 only compares the hostname with DNS names in the certificate, and ours only has an IP address. The certificate needs a DNS name (e.g. `moduri-ota`), and the same name must be passed to `mbedtls_ssl_set_hostname()`. The long-term fix is to sign images and verify the signature in the bootloader.

### 16.3 Range-resume duplicates the bytes that were still in the RAM buffer
`total_received` counts only bytes **flushed to flash**, while `flash_buf_pos` can hold up to 64 KB more. `attempt_reconnect()` requests `Range: bytes=total_received-…` but **doesn't reset `flash_buf_pos`**. The resumed bytes get appended after the stale buffered ones, so those bytes appear twice and everything after them is shifted. The completion check (`total_received + flash_buf_pos >= expected_size`) then fires early. Usually this ends as "partial" (abort, safe), but if a read happens to end exactly on `expected_size` a corrupted image would be accepted. In practice this can't happen today, because `attempt_reconnect()` never succeeds. A full download only takes about 6 s, so the plan is to remove the resume code and start again from zero.

### 16.4 Weak validation + metadata recovery can boot a half-written bank
`validate_bank()` only checks the first 8 bytes, and the OTA writes the bank front-to-back, so a partially downloaded bank "validates". Normally that's harmless: such a bank is never selected without `update_pending`. But if the metadata is lost (power cut in the erase→program window, or a corrupted magic), `find_valid_application()` prefers **A whenever A validates**, even if the board had been running from B and A is a half-written download. (The app-side recovery branch in `WiFi_UpdateState()` had a similar problem. It now uses the bank it is really running from.) The bootloader also doesn't validate the active bank on a normal boot, or try the other one if it is bad. A CRC/hash over `app_size` bytes, stored by the app after download and checked by the bootloader, would close this. That's exactly what the unused `app_size`/`app_crc` fields are for.

### 16.5 Other observations
- **No product ID.** The board downloads whatever the server offers, including another product's firmware.
- **`cmd:5` always updates**, even to the same or an older version.
- The last flash write isn't padded to a full 256-byte page.
- **No rollback.** `boot_attempts` exists but nobody increments it. A typical design: the bootloader increments it on each boot of a "trial" image, the app clears it once healthy, and the bootloader reverts to the other bank after N failed attempts.
- **No anti-rollback / version check.** `version` is written but never compared.
- `write_to_flash()` always returns `true` and has no readback verification (TODO in code).
- `CHUNK_SIZE` comment says 32 KB; the value is 64 KB.
- `MAX_FIRMWARE_SIZE` (1 MB) is well below the bank size (1920 KB). That's fine for now (image ≈ 462 KB), but it's a silent ceiling.
- The `206` response's `Content-Range` isn't checked against `total_received`.
- `RECONNECT_MAX_ATTEMPTS 3` allows only 2 reconnects (`++` before `>=`).
- `flash_layout.h` still says "TODO - design the layout / values are placeholders".
- `Bootloader/metadata.ld` is unused.

---

## 17. File index

| File | Role in OTA |
|---|---|
| `Common/FlashUtils/Include/flash_layout.h` | Addresses/offsets of bootloader, metadata, banks |
| `Common/FlashUtils/Include/metadata.h` | `boot_metadata_t`, magic, bank IDs |
| `Common/FlashUtils/Include/fw_version.h` | Version numbers + encode/decode macros |
| `Common/FlashUtils/Include/flash_operations.h` | API + XIP-vs-physical address warning |
| `Common/FlashUtils/Source/flash_operations.c` | metadata read/write, `write_to_flash` (RAM-resident), `check_active_bank`, `check_current_fw_version` |
| `Bootloader/main.c` | Bank selection, update application, ATRANS mapping, jump |
| `Bootloader/Source/initial_metadata.c` | Factory metadata → `metadata.bin` |
| `Bootloader/bootloader.ld` | Bootloader in first 252 KB |
| `Bootloader/CMakeLists.txt` | Builds `bootloader` + `metadata.bin` (objcopy of an object) |
| `Application/application.ld` | Links the app for the application window (`0x10400000`) |
| `Application/CMakeLists.txt` | `create_moduri_target`, UF2 at Bank A's physical address |
| `Application/WiFi/Source/WiFi_main.c` | `cmd:5` → `UPDATE` → `WiFi_UpdateState()` |
| `Application/WiFi/Source/WiFi_OTA_download.c` | TLS/HTTP download, flash streaming, resume |
| `Application/WiFi/Include/WiFi_OTA_Config.h` | Server IP/port/path + pinned cert |
| `Application/WiFi/Source/WiFi_TCP.c` | lwIP client, rx buffer, flow control, mbedTLS BIO callbacks |
| `Application/OS/Include/mbedtls_config.h` | TLS 1.2, 16 KB records, HW entropy |
| `Application/OS/Source/OS_manager.c` | Active-bank log, version sync, `reset_system()` |
| `Application/OS/Source/WatchdogSupervisor.c` | Performs the reboot; boot-loop counter |
| `Application/Misc/Include/ModuriConfig.h` | `OTA_ENABLED` and its config constraints |
| `Application/Misc/Include/Common.h` | `LOG` → `printf` when OTA enabled |
| `Build.sh` | Builds all, copies to `output/` |
| `Flash_Bootloader.sh` | Bootloader + `metadata.bin @ 0x1003F000` |
| `Flash_Application.sh` | Writes `moduri.bin` to both banks via OpenOCD |
| `UploadImageToServer.sh` | `moduri.bin` → `/var/www/html/firmware.bin` |
| `Tools/GenerateOTACert.sh` | Self-signed cert + C string |
| `Docs/OTA_Apache2_Setup.md` | Apache2 HTTPS + rate-limit setup |
| `CentralApplication/*.py` (repo root) | Sends `cmd:5` / `cmd:6` |

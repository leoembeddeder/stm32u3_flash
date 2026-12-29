# FlashEEPROM - Virtual EEPROM for STM32

## 📖 Description 
**FlashEEPROM** is a powerful library for emulating EEPROM memory based on the flash memory of the STM32 microcontroller. The library is built on HAL API functions and allows you to create multiple independent virtual EEPROM memory areas to conveniently minimize settings, telemetry, and other data in your program.

The library also implements mechanisms for saving flash memory resources and data protection.

## ✨ Features and Benefits

>### 🔋 **Saving Flash Memory**
>- **Cyclic Sector Usage** - does not erase flash memory until the entire sector is written. This significantly extends the lifespan of flash memory. >- **Smart Write** — **write_to_FlashEEPROM_if_new_data()** - an API function that saves data only when it changes, convenient for use in a program loop.

> ### 🛡️ **Data Integrity Monitoring and Protection**
>- **Optional CRC** — detects corruption during a power failure
>- **Auto Recovery** — loads the previous working version
>- **Read Status** — 0=OK, 1=recovered, 2=no valid record, 3=invalid handle or read failure
>- **Safe-Overwrite Algorithm** — when using 2+ sectors, all data is saved to another sector before erasing the sector.

### STM32U385 memory layout
Reserve Bank 1 pages 123..127 (`0x0807B000`..`0x0807FFFF`). The Keil target
limits the image to 492 KiB, leaving Bank 2 unused. Check the map after
regenerating the project. Programmer mass erase still destroys stored data.
Other targets require a compatible flash port and uniform page geometry,
not just a new sector table.

## 🛠️ API Functions

| Function | Purpose | When to use |
|---------|------------|-------------------|
| **FlashEEPROM_init()** | EEPROM initialization | At program startup |
| **write_to_FlashEEPROM_if_new_data()** | Smart write | Saving settings, telemetry |
| **write_to_FlashEEPROM()** | Forced write | Emergency save, testing |
| **read_data_from_FlashEEPROM()** | Read with verification | Load configuration at startup |

## 📝 Quick Start
```c
// 1. Data structure definition
union
{
uint32_t data[3];
struct
{
uint16_t val_1;
uint16_t val_2;
uint32_t val_3;
float val_4;
};
}EEPROM;

// 2. Initialization
FLASH_EEPROM_h eeprom; // Defining the FLASH_EEPROM structure (There can be multiple structures, each for its own independent EEPROM)
if (FlashEEPROM_init(&eeprom, EEPROM_FIRST_PAGE, EEPROM_PAGE_COUNT,
                     EEPROM.data, sizeof(EEPROM.data), CRC_CONTROL_ACTIVE) != SYN_OK)
    Error_Handler();

// 3. Reading data from memory
uint32_t status = read_data_from_FlashEEPROM(&eeprom);
if (status == 3) Error_Handler(); // Never save defaults after an I/O error.
if (status == 2) memset(&EEPROM, 0, sizeof(EEPROM)); // Include <string.h>.

// 4. Calling in a loop
if (write_to_FlashEEPROM_if_new_data(&eeprom) != SYN_OK) Error_Handler();
```

`FlashEEPROM_init` now returns `SYN_Status`. Rebuild callers with the new header.
With CRC enabled, both legacy records (`0xA55A5AA5`, payload CRC) and new
records (`0xA55A5AA6`, CRC over little-endian sequence then unpadded payload)
are accepted. The slot size is unchanged. **Older firmware cannot read new
records** and may overwrite them. Back up data before downgrading. Keep payload
layout and size stable. Status 2 can also mean all records are damaged.

The writer reads each new record back before publishing it. After three
valid records on a page it may erase the previous page. A cleanup failure
does not undo a commit: check `eeprom.last_cleanup_status` separately.
An occupied destination page is erased on reuse. A single page cannot
preserve the last record during rollover. A failed write may have reached
flash before verification failed; read the store again before retrying.

### Wear budget and tests

The board demo updates once per boot. For the demo's 12-byte payload,
8-byte alignment plus a 16-byte trailer uses 32 bytes. At 10,000 erase
cycles per page, `floor(4096 / 32) * 5 * 10000 = 6,400,000` changed saves
under normal rotation (about 74 days at 1 Hz or 12.2 years at one per
minute). This is a cycle budget, not a retention guarantee. Repeated failures
on rollover can cost extra erases. Batch settings changes; avoid logging
telemetry here. Consider a separately reserved Bank 2 region if Bank 1
execution stalls matter; this requires matching linker and port changes.

[Run the host tests](tests/README.md) without connecting a board. They
exercise logical recovery, not physical wear, ECC or brownout behavior.

## ⚡ Recommendations
- **Use 2+ sectors** to activate the safe page rewrite algorithm
- **Enable CRC** for critical data
- **Check read status** at system startup
- **Example of full code**: see **example_main.c**

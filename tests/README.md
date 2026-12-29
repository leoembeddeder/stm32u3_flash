# Run without a board

From the repository root, use CMake 3.16+ and a native C compiler (GCC,
Clang or MSVC). Do not select the STM32 cross toolchain.

```sh
cmake -S tests -B build
cmake --build build --config Release
ctest --test-dir build -C Release -V
```

For CMake before 3.20, run `ctest -C Release -V` inside `build` instead.
With no CMake, GCC or Clang can compile the same three files:

```sh
cc -std=c99 -DSTM32U385xx -DFLASH_EEPROM_HOST_TEST -IFlashEPROM tests/test_eeprom.c tests/flash_mock.c FlashEPROM/FlashEPROM.c -o test_eeprom
./test_eeprom
```

The executable links the production EEPROM algorithm, not HAL. Five pages
live in RAM. The mock aborts on out-of-range or misaligned operations and
double programming. It skips erased-value doublewords like the STM32 port.
`boot()` discards the handle and RAM payload, but not flash or erase counts.

The wear check performs 6,400 updates and 100 unchanged saves. Expected
erase counts: `10 10 10 10 9`. The final page still holds the latest data.
These are counts of software operations, **not a flash lifetime measurement**.

Other cases include invalid geometry, legacy records, sequence wrap,
bit flips, failed reads and erases, silent write corruption, skipped slots
and retries. `interruption(n, word)` stops **before** a doubleword of the
next record after `n` good writes, then boots and checks all payload words.
Before the first word no trace exists; later failures should report recovery.

The mock does not model partially programmed cells, interrupted physical erase,
ECC exceptions, power supply, caches, HAL timing or data retention. Passing
these tests is not a guarantee of power-fail safety on a particular device.

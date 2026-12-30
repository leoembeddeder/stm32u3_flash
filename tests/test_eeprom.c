#include "flash_mock.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static FLASH_EEPROM_h h;
static uint32_t data[3];
static unsigned failures;
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #expr); \
    failures++; return; } } while (0)

static unsigned boot(void)
{
    memset(&h, 0, sizeof(h));
    memset(data, 0, sizeof(data));
    FlashEEPROM_init(&h, 123, PAGES, data, sizeof(data), CRC_CONTROL_ACTIVE);
    return read_data_from_FlashEEPROM(&h);
}

static SYN_Status save(uint32_t n)
{
    data[0] = n;
    data[1] = ~n;
    data[2] = n * 3;
    return write_to_FlashEEPROM_if_new_data(&h);
}

static void wear(void)
{
    reset_flash();
    CHECK(boot() == 2 && data[0] == UINT32_MAX && h._record_size == 32);
    for (unsigned i = 1; i <= 6400; i++) CHECK(save(i) == SYN_OK);
    unsigned before = writes;
    for (unsigned i = 0; i < 100; i++) CHECK(save(6400) == SYN_OK);
    CHECK(writes == before && before == 6400 * 4);
    CHECK(boot() == 0 && data[0] == 6400);
    printf("Erases: %u %u %u %u %u\n", erases[0], erases[1], erases[2], erases[3], erases[4]);
    for (unsigned i = 0; i < PAGES; i++) CHECK(erases[i] == (i == 4 ? 9 : 10));
}

static void interruption(unsigned n, unsigned word)
{
    reset_flash();
    CHECK(boot() == 2);
    for (unsigned i = 1; i <= n; i++) CHECK(save(i) == SYN_OK);
    fail_word = word;
    CHECK(save(n+1) != SYN_OK);
    unsigned status = boot();
    CHECK(data[0] == n && data[1] == ~n && data[2] == n * 3);
    CHECK(status == (word == 1 ? 0U : 1U));
    CHECK(save(n+2) == SYN_OK && boot() == 0 && data[0] == n+2);
}

static void verify(void)
{
    reset_flash();
    CHECK(boot() == 2 && save(1) == SYN_OK);
    corrupt_word = 1;
    CHECK(save(2) != SYN_OK);
    CHECK(boot() == 1 && data[0] == 1);
}

static void three_valid(void)
{
    reset_flash();
    CHECK(boot() == 2);
    for (unsigned i = 1; i <= 129; i++) CHECK(save(i) == SYN_OK);
    fail_word = 4;
    CHECK(save(130) != SYN_OK && boot() == 1);
    CHECK(save(131) == SYN_OK && erases[0] == 0);
    CHECK(save(132) == SYN_OK && erases[0] == 1);
}

static void invalid_config(void)
{
    reset_flash();
    CHECK(boot() == 2);
    CHECK(FlashEEPROM_init(&h, 128, 1, data, 12, 1) == SYN_INVALID_PARAM);
    CHECK(write_to_FlashEEPROM(&h) == SYN_INVALID_PARAM);
    CHECK(FlashEEPROM_init(&h, 127, 2, data, 12, 1) == SYN_INVALID_PARAM);
    CHECK(FlashEEPROM_init_ex(&h, BASE, UINT32_MAX, data, 12, 8, 1) == SYN_INVALID_PARAM);
    CHECK(FlashEEPROM_init_ex(&h, BASE, 5, data, UINT32_MAX, 8, 1) == SYN_INVALID_PARAM);
    CHECK(FlashEEPROM_init_ex(&h, BASE, 5, data, 12, 4, 1) == SYN_INVALID_PARAM);
    CHECK(FlashEEPROM_init_ex(&h, BASE+8, 1, data, 12, 8, 1) == SYN_INVALID_PARAM);
    CHECK(!writes);
}

static void legacy_and_wrap(void)
{
    reset_flash();
    /* Legacy payload-only CRC32 for three little-endian words. */
    uint32_t slot[] = {1, ~1U, 3, UINT32_MAX, UINT32_MAX-1,
                       0xA4B205E6U, ~0xA4B205E6U, 0xA55A5AA5U};
    CHECK(syn_port_flash_write(BASE + PAGE - sizeof(slot), slot, sizeof(slot)) == SYN_OK);
    CHECK(boot() == 0 && data[0] == 1);
    CHECK(save(2) == SYN_OK && h._last_seq == 1);
    CHECK(boot() == 0 && data[0] == 2);
    memory[PAGE+16] ^= 4; /* sequence corruption without changing payload */
    CHECK(boot() == 1 && data[0] == 1);
}

static void io_errors(void)
{
    reset_flash();
    CHECK(boot() == 2 && save(1) == SYN_OK);
    fail_read = true;
    CHECK(save(2) == SYN_ERROR && boot() == 3 && writes == 4);
    fail_read = false;
    CHECK(boot() == 0 && data[0] == 1);
    for (unsigned i = 2; i <= 130; i++) CHECK(save(i) == SYN_OK);
    fail_erase = true;
    CHECK(save(131) == SYN_OK && h.last_cleanup_status == SYN_ERROR);
    CHECK(boot() == 0 && data[0] == 131);
    for (unsigned i = 132; i <= 640; i++) CHECK(save(i) == SYN_OK);
    CHECK(save(641) == SYN_ERROR && boot() == 0 && data[0] == 640);
    fail_erase = false;
    CHECK(save(641) == SYN_OK && boot() == 0 && data[0] == 641);
}

static void damaged_record(void)
{
    for (unsigned offset = 0; offset < 32; offset += 4) {
        if (offset == 12) continue; /* unused alignment bytes */
        reset_flash();
        CHECK(boot() == 2 && save(1) == SYN_OK && save(2) == SYN_OK);
        memory[32+offset] ^= 1;
        CHECK(boot() == 1 && data[0] == 1);
        CHECK(save(3) == SYN_OK && boot() == 0 && data[0] == 3);
    }
}

static void repeated_restarts(void)
{
    reset_flash();
    CHECK(boot() == 2);
    CHECK(write_to_FlashEEPROM(&h) == SYN_OK && boot() == 0);
    CHECK(data[0] == UINT32_MAX && writes == 2);
    for (unsigned i = 2; i <= 643; i++) {
        CHECK(save(i) == SYN_OK);
        if (i % 128 <= 3 || i % 128 == 127)
            CHECK(boot() == 0 && data[0] == i);
    }
    CHECK(erases[4] == 1);
    fail_word = 3;
    CHECK(save(644) != SYN_OK);
    CHECK(save(645) == SYN_OK && boot() == 0 && data[0] == 645);
}

static void ecc_recovery(void)
{
    /* 1. Torn payload doubleword in newest slot -> recover previous valid record and advance */
    reset_flash();
    CHECK(boot() == 2 && save(10) == SYN_OK && save(11) == SYN_OK);
    inject_ecc_error(BASE + 32);
    CHECK(boot() == 1 && data[0] == 10 && data[1] == ~10U && data[2] == 30);
    CHECK(save(12) == SYN_OK && h._last_valid_addr == BASE + 64);
    CHECK(boot() == 0 && data[0] == 12);

    /* 2. Torn trailer doubleword in newest slot -> recover previous valid record */
    reset_flash();
    CHECK(boot() == 2 && save(20) == SYN_OK && save(21) == SYN_OK);
    inject_ecc_error(BASE + 32 + 24);
    CHECK(boot() == 1 && data[0] == 20 && data[1] == ~20U && data[2] == 60);
    CHECK(save(22) == SYN_OK && boot() == 0 && data[0] == 22);

    /* 3. Torn first slot on next page after rollover -> recover old page, erase damaged page on next save */
    reset_flash();
    CHECK(boot() == 2);
    for (unsigned i = 1; i <= 128; i++) CHECK(save(i) == SYN_OK);
    inject_ecc_error(BASE + PAGE);
    CHECK(boot() == 1 && data[0] == 128 && data[1] == ~128U && data[2] == 128 * 3);
    CHECK(save(129) == SYN_OK && erases[1] == 1);
    CHECK(boot() == 0 && data[0] == 129);
}

int main(void)
{
    wear();
    for (unsigned i = 1; i <= 4; i++) {
        interruption(127, i);
        interruption(128, i);
        interruption(640, i);
    }
    verify();
    three_valid();
    invalid_config();
    legacy_and_wrap();
    io_errors();
    damaged_record();
    repeated_restarts();
    ecc_recovery();
    printf("%u failures\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}

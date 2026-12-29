#include "flash_mock.h"
#include <string.h>
#include <stdlib.h>

uint8_t memory[PAGE * PAGES];
static bool programmed[sizeof(memory) / 8];
unsigned erases[PAGES], writes;
unsigned fail_word, corrupt_word;
bool fail_erase, fail_read;

void reset_flash(void)
{
    memset(memory, 0xFF, sizeof(memory));
    memset(programmed, 0, sizeof(programmed));
    memset(erases, 0, sizeof(erases));
    writes = fail_word = corrupt_word = 0;
    fail_erase = fail_read = false;
}

static size_t offset(uint32_t addr, size_t len)
{
    if (addr < BASE || len > sizeof(memory) || addr - BASE > sizeof(memory) - len)
        abort();
    return addr - BASE;
}

uint32_t syn_port_flash_sector_size(uint32_t addr)
{
    return addr >= BASE && addr < BASE + sizeof(memory) ? PAGE : 0;
}

SYN_Status syn_port_flash_read(uint32_t addr, void *buf, size_t len)
{
    if (fail_read) return SYN_ERROR;
    memcpy(buf, memory + offset(addr, len), len);
    return SYN_OK;
}

SYN_Status syn_port_flash_erase(uint32_t addr)
{
    size_t pos = offset(addr, PAGE);
    if (pos % PAGE) abort();
    if (fail_erase) return SYN_ERROR;
    memset(memory + pos, 0xFF, PAGE);
    memset(programmed + pos / 8, 0, PAGE / 8 * sizeof(bool));
    erases[pos / PAGE]++;
    return SYN_OK;
}

SYN_Status syn_port_flash_write(uint32_t addr, const void *buf, size_t len)
{
    size_t pos = offset(addr, len);
    if (pos % 8 || len % 8) abort();
    for (size_t i = 0; i < len; i += 8) {
        uint64_t value;
        memcpy(&value, (const uint8_t *)buf + i, sizeof(value));
        if (value == UINT64_MAX) continue;
        if (fail_word && --fail_word == 0) return SYN_ERROR;
        if (programmed[(pos + i) / 8]) abort();
        programmed[(pos + i) / 8] = true;
        memcpy(memory + pos + i, (const uint8_t *)buf + i, 8);
        if (corrupt_word && --corrupt_word == 0) memory[pos + i] ^= 1;
        writes++;
    }
    return SYN_OK;
}

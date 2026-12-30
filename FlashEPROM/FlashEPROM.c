/*
 * Portable Multi-Sector Flash-Emulated EEPROM with Wear Leveling
 *
 * Supports 8-bit (1B), 16-bit (2B), 32-bit (4B), and 64-bit (8B) flash write widths
 * across any MCU platform via the 4 portable hardware abstraction functions:
 *   - syn_port_flash_erase()
 *   - syn_port_flash_read()
 *   - syn_port_flash_write()
 *   - syn_port_flash_sector_size()
 */

#include "FlashEPROM.h"
#include "FlashSectors.h"

#include <string.h>

#define FLASH_EEPROM_LEGACY_MAGIC  0xA55A5AA5UL
#define FLASH_EEPROM_TRAILER_MAGIC 0xA55A5AA6UL
#define FLASH_EEPROM_TRAILER_SIZE  16U
#define FLASH_EEPROM_CHUNK_SIZE    64U

typedef struct {
    uint32_t seq;     /* Monotonic write sequence number (>= 1) */
    uint32_t crc32;   /* v2: IEEE CRC-32 over seq and unpadded payload */
    uint32_t inv_crc; /* ~crc32 (for dual-word trailer integrity) */
    uint32_t magic;   /* Format and commit marker, written last */
} FlashEepromTrailer;

/* ============================================================================
 * Platform Flash Port Implementation (STM32U385 64-bit Doubleword / 4 KB Page)
 * Define FLASH_EEPROM_EXTERNAL_PORT or FLASH_EEPROM_HOST_TEST to supply your own
 * syn_port_flash_* implementation for NXP, Infineon, STM32F4/F1/H7, or host tests.
 * ============================================================================ */
#if defined(STM32U385xx)
#define STM32U3_FLASH_BASE      0x08000000UL
#define STM32U3_BANK1_SIZE      0x00080000UL /* 512 KB (128 x 4 KB pages) */
#define STM32U3_BANK2_SIZE      0x00080000UL /* 512 KB (128 x 4 KB pages) */
#define STM32U3_PAGE_SIZE       4096UL       /* 4 KB per page on STM32U385 */
#define EEPROM_BASE (STM32U3_FLASH_BASE + EEPROM_FIRST_PAGE * STM32U3_PAGE_SIZE)
#define EEPROM_LIMIT (EEPROM_BASE + EEPROM_PAGE_COUNT * STM32U3_PAGE_SIZE)

static bool eeprom_in_region(uint32_t addr, size_t size)
{
    return addr >= EEPROM_BASE && addr < EEPROM_LIMIT && size <= EEPROM_LIMIT - addr;
}
#endif

#if !defined(FLASH_EEPROM_HOST_TEST) && !defined(FLASH_EEPROM_EXTERNAL_PORT)
#if FLASH_EEPROM_WRITE_WIDTH != 8U
#error "STM32U385 requires doubleword writes"
#endif

uint32_t syn_port_flash_sector_size(uint32_t addr)
{
    (void)addr;
    return STM32U3_PAGE_SIZE;
}

SYN_Status syn_port_flash_erase(uint32_t addr)
{
    if (!eeprom_in_region(addr, STM32U3_PAGE_SIZE) ||
        ((addr % STM32U3_PAGE_SIZE) != 0U)) {
        return SYN_INVALID_PARAM;
    }

    uint32_t offset = addr - STM32U3_FLASH_BASE;
    uint32_t bank   = FLASH_BANK_1;
    uint32_t page   = offset / STM32U3_PAGE_SIZE;

    if (offset >= STM32U3_BANK1_SIZE) {
        bank = FLASH_BANK_2;
        page = (offset - STM32U3_BANK1_SIZE) / STM32U3_PAGE_SIZE;
    }

    if (HAL_FLASH_Unlock() != HAL_OK) return SYN_ERROR;
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);

    FLASH_EraseInitTypeDef erase_init;
    memset(&erase_init, 0, sizeof(erase_init));
    erase_init.TypeErase = FLASH_TYPEERASE_PAGES;
    erase_init.Banks     = bank;
    erase_init.Page      = page;
    erase_init.NbPages   = 1U;

    uint32_t page_error      = 0U;
    HAL_StatusTypeDef status = HAL_FLASHEx_Erase(&erase_init, &page_error);

    HAL_FLASH_Lock();

#if defined(HAL_ICACHE_MODULE_ENABLED)
    (void)HAL_ICACHE_Invalidate();
#endif

    return (status == HAL_OK) ? SYN_OK : SYN_ERROR;
}

SYN_Status syn_port_flash_write(uint32_t addr, const void *buf, size_t len)
{
    if (buf == NULL) {
        return SYN_INVALID_PARAM;
    }
    if (len == 0U) {
        return SYN_OK;
    }

    const uint8_t *data = (const uint8_t *)buf;
    size_t i            = 0U;

#if (FLASH_EEPROM_WRITE_WIDTH == 8U)
    if ((addr % 8U) != 0U || !eeprom_in_region(addr, len)) {
        return SYN_INVALID_PARAM;
    }
    if (HAL_FLASH_Unlock() != HAL_OK) return SYN_ERROR;
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);

    while ((i + 8U) <= len) {
        uint64_t dword_val;
        memcpy(&dword_val, &data[i], 8U);
        /* STM32U3 HAL expects a RAM pointer (uint32_t)&dword_val */
        if (dword_val != UINT64_MAX &&
            HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD, addr + (uint32_t)i,
                              (uint32_t)(uintptr_t)&dword_val) != HAL_OK) {
            HAL_FLASH_Lock();
            return SYN_ERROR;
        }
        i += 8U;
    }
    if (i < len) {
        uint64_t dword_val = 0xFFFFFFFFFFFFFFFFULL;
        memcpy(&dword_val, &data[i], len - i);
        if (dword_val != UINT64_MAX &&
            HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD, addr + (uint32_t)i,
                              (uint32_t)(uintptr_t)&dword_val) != HAL_OK) {
            HAL_FLASH_Lock();
            return SYN_ERROR;
        }
    }
    HAL_FLASH_Lock();
#endif

#if defined(HAL_ICACHE_MODULE_ENABLED)
    (void)HAL_ICACHE_Invalidate();
#endif

    return SYN_OK;
}

static volatile bool g_eccd_fault = false;

bool FlashEEPROM_HandleEccNmi(void)
{
    if ((FLASH->ECCDR & FLASH_ECCDR_ECCD) != 0U) {
        FLASH->ECCDR = FLASH_ECCDR_ECCD;
        __DSB();
        g_eccd_fault = true;
        return true;
    }
    return false;
}

SYN_Status syn_port_flash_read(uint32_t addr, void *buf, size_t len)
{
    if (buf == NULL) {
        return SYN_INVALID_PARAM;
    }
    if (len == 0U) {
        return SYN_OK;
    }
    if (!eeprom_in_region(addr, len)) return SYN_INVALID_PARAM;

    g_eccd_fault = false;
    if ((FLASH->ECCDR & FLASH_ECCDR_ECCD) != 0U) {
        FLASH->ECCDR = FLASH_ECCDR_ECCD;
        __DSB();
    }

    memcpy(buf, (const void *)(uintptr_t)addr, len);
    __DSB();

    if (g_eccd_fault || ((FLASH->ECCDR & FLASH_ECCDR_ECCD) != 0U)) {
        FLASH->ECCDR = FLASH_ECCDR_ECCD;
        __DSB();
        g_eccd_fault = false;
        return SYN_ECC_ERROR;
    }

    return SYN_OK;
}

#else

bool FlashEEPROM_HandleEccNmi(void)
{
    return false;
}

#endif /* !FLASH_EEPROM_HOST_TEST && !FLASH_EEPROM_EXTERNAL_PORT */

/* ============================================================================
 * Sector Table Helpers
 * ============================================================================ */

uint32_t _flash_sector_start_addr(uint32_t sector_num)
{
#if defined(STM32U385xx)
    if (sector_num < FLASH_SECTOR_COUNT) {
        return sector_info[sector_num].start_addr;
    }
    return 0U;
#else
    (void)sector_num;
    return 0U;
#endif
}

uint32_t _flash_sector_end_addr(uint32_t sector_num)
{
#if defined(STM32U385xx)
    if (sector_num < FLASH_SECTOR_COUNT) {
        return sector_info[sector_num].end_addr;
    }
    return 0U;
#else
    (void)sector_num;
    return 0U;
#endif
}

/* ============================================================================
 * Portable CRC-32 & Record Verification Helpers (MCU-Independent)
 * ============================================================================ */

static uint32_t eeprom_align_up(uint32_t val, uint32_t align)
{
    return ((val + align - 1U) / align) * align;
}

static bool eeprom_is_valid_width(uint32_t w)
{
    return (w == 1U) || (w == 2U) || (w == 4U) || (w == 8U);
}

static uint32_t crc_update(uint32_t crc, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320U : 0U);
        }
    }
    return crc;
}

/* A failed read must never be mistaken for an occupied page needing erase. */
static SYN_Status check_blank(uint32_t addr, uint32_t len, bool *blank)
{
    uint8_t buf[FLASH_EEPROM_CHUNK_SIZE];
    *blank = false;
    while (len) {
        uint32_t n = len < sizeof(buf) ? len : sizeof(buf);
        SYN_Status st = syn_port_flash_read(addr, buf, n);
        if (st == SYN_ECC_ERROR) {
            /* An ECC double-error proves this range is not erased/blank. */
            *blank = false;
            return SYN_OK;
        }
        if (st != SYN_OK) return st;
        for (uint32_t i = 0; i < n; i++) {
            if (buf[i] != 0xFFU) return SYN_OK;
        }
        addr += n;
        len -= n;
    }
    *blank = true;
    return SYN_OK;
}

/* seq == 0 means invalid, not a port error. Always verify CRC on read-back. */
static SYN_Status read_slot(const FLASH_EEPROM_h *h, uint32_t addr, bool verify, uint32_t *seq)
{
    FlashEepromTrailer tr;
    *seq = 0;
    SYN_Status st = syn_port_flash_read(addr + h->_payload_aligned_size, &tr, sizeof(tr));
    if (st == SYN_ECC_ERROR) return SYN_OK; /* Treat torn trailer as invalid slot. */
    if (st != SYN_OK) return st;
    if ((tr.magic != FLASH_EEPROM_TRAILER_MAGIC && tr.magic != FLASH_EEPROM_LEGACY_MAGIC) ||
        !tr.seq || tr.seq == UINT32_MAX || tr.inv_crc != ~tr.crc32) return SYN_OK;

    if (verify || h->CRC_control_flag) {
        uint32_t crc = UINT32_MAX;
        if (tr.magic == FLASH_EEPROM_TRAILER_MAGIC)
            crc = crc_update(crc, (const uint8_t *)&tr.seq, sizeof(tr.seq));
        uint8_t buf[FLASH_EEPROM_CHUNK_SIZE];
        uint32_t left = h->data_regs_size;
        while (left) {
            uint32_t n = left < sizeof(buf) ? left : sizeof(buf);
            st = syn_port_flash_read(addr, buf, n);
            if (st == SYN_ECC_ERROR) return SYN_OK; /* Treat torn payload as invalid slot. */
            if (st != SYN_OK) return st;
            crc = crc_update(crc, buf, n);
            addr += n;
            left -= n;
        }
        if (~crc != tr.crc32) return SYN_OK;
    }
    *seq = tr.seq;
    return SYN_OK;
}

static uint32_t eeprom_sector_base(const FLASH_EEPROM_h *h, uint32_t sec_idx)
{
    return h->_start_addr + (sec_idx * h->_sector_size);
}

static uint32_t eeprom_slots_per_sector(const FLASH_EEPROM_h *h)
{
    if ((h->_record_size == 0U) || (h->_sector_size < h->_record_size)) {
        return 0U;
    }
    return h->_sector_size / h->_record_size;
}

static SYN_Status eeprom_scan_flash(FLASH_EEPROM_h *h, bool *recovered)
{
    const uint32_t slots = eeprom_slots_per_sector(h);
    uint32_t best_seq = 0, best_addr = 0, best_sec = 0, next = 0, valid = 0;
    bool dirty = false;
    h->_scanned = false;
    for (uint32_t sec = 0; sec < h->SECTORS_AMOUNT; sec++) {
        uint32_t base = eeprom_sector_base(h, sec);
        uint32_t occupied = 0, count = 0;
        for (uint32_t k = slots; k-- > 0;) {
            uint32_t addr = base + k * h->_record_size;
            if (!occupied) {
                bool blank;
                SYN_Status st = check_blank(addr, h->_record_size, &blank);
                if (st != SYN_OK) return st;
                if (blank) continue;
                occupied = k + 1;
            }
            uint32_t seq;
            SYN_Status st = read_slot(h, addr, false, &seq);
            if (st != SYN_OK) return st;
            if (!seq) continue;
            /* A page is append-only. Compare its latest record modulo 2^32. */
            if (!count && (!best_seq || (seq != best_seq && seq - best_seq < 0x80000000U))) {
                best_seq = seq;
                best_addr = addr;
                best_sec = sec;
                next = occupied;
                dirty = occupied > k + 1;
            }
            if (++count == 3) break; /* Enough verified records for pre-erase. */
        }
        if (best_sec == sec) valid = count;
    }
    h->_last_seq = best_seq;
    h->_last_valid_addr = best_addr;
    h->_has_valid_record = best_seq != 0;
    if (next == slots) {
        uint32_t target = (best_sec + 1U) % h->SECTORS_AMOUNT;
        if (target != best_sec) {
            /* A torn first write in the next page has no committed trailer. */
            uint32_t addr = eeprom_sector_base(h, target), seq;
            bool blank;
            SYN_Status st = check_blank(addr, h->_record_size, &blank);
            if (st != SYN_OK) return st;
            if (!blank) {
                st = read_slot(h, addr, false, &seq);
                if (st != SYN_OK) return st;
                if (!seq) dirty = true;
            }
        }
        best_sec = target;
        next = valid = 0;
    }
    h->_valid_in_page = valid;
    h->_res_addr = eeprom_sector_base(h, best_sec) + next * h->_record_size;
    h->_scanned = true;
    if (recovered) *recovered = dirty;
    return SYN_OK;
}

/* ============================================================================
 * Public Wear-Leveling API
 * ============================================================================ */

SYN_Status FlashEEPROM_init_ex(FLASH_EEPROM_h *h, uint32_t start_addr, uint32_t sectors_amount,
                               void *flash_data, uint32_t data_size_byte,
                               uint32_t write_width, uint8_t crc_control_flag)
{
    if (!h) return SYN_INVALID_PARAM;
    memset(h, 0, sizeof(*h));
    if (!flash_data || !sectors_amount || !data_size_byte || !eeprom_is_valid_width(write_width))
        return SYN_INVALID_PARAM;
    uint32_t sec_sz = syn_port_flash_sector_size(start_addr);
    if (sec_sz <= FLASH_EEPROM_TRAILER_SIZE || start_addr % sec_sz ||
        data_size_byte > sec_sz - FLASH_EEPROM_TRAILER_SIZE ||
        sectors_amount > (UINT32_MAX - start_addr) / sec_sz) return SYN_INVALID_PARAM;
#if defined(STM32U385xx) && !defined(FLASH_EEPROM_EXTERNAL_PORT)
    if (write_width != 8U || sec_sz != STM32U3_PAGE_SIZE ||
        !eeprom_in_region(start_addr, sectors_amount * sec_sz)) return SYN_INVALID_PARAM;
#endif
    uint32_t aligned_payload = eeprom_align_up(data_size_byte, write_width);
    if (aligned_payload > sec_sz - FLASH_EEPROM_TRAILER_SIZE) return SYN_INVALID_PARAM;
    uint32_t rec_size = aligned_payload + FLASH_EEPROM_TRAILER_SIZE;
    h->START_SECTOR          = 0U;
    h->SECTORS_AMOUNT        = sectors_amount;
    h->data                  = (uint32_t *)flash_data;
    h->data_regs_size        = data_size_byte;
    h->CRC_control_flag      = (crc_control_flag != 0U) ? CRC_CONTROL_ACTIVE : CRC_CONTROL_DEACTIVE;
    h->_start_addr           = start_addr;
    h->_start_addr_2nd_page  = (sectors_amount > 1U) ? (start_addr + sec_sz) : 0U;
    h->_end_addr             = start_addr + (sectors_amount * sec_sz) - 1U;
    h->_res_addr             = 0U;
    h->_write_width          = write_width;
    h->_payload_aligned_size = aligned_payload;
    h->_record_size          = rec_size;
    h->_sector_size          = sec_sz;
    h->_last_seq             = 0U;
    h->_last_valid_addr      = 0U;
    h->_has_valid_record     = false;
    h->_scanned              = false;
    return SYN_OK;
}

SYN_Status FlashEEPROM_init(FLASH_EEPROM_h *h, uint32_t start_flash_sector, uint32_t sectors_amount,
                      uint32_t *flash_data, uint32_t data_size_byte, uint32_t CRC_control_flag)
{
    uint32_t start_addr = _flash_sector_start_addr(start_flash_sector);
    if (!start_addr) {
        if (h) memset(h, 0, sizeof(*h));
        return SYN_INVALID_PARAM;
    }
    SYN_Status st = FlashEEPROM_init_ex(h, start_addr, sectors_amount, flash_data,
                                      data_size_byte, FLASH_EEPROM_WRITE_WIDTH, (uint8_t)CRC_control_flag);
    if (st == SYN_OK) h->START_SECTOR = start_flash_sector;
    return st;
}

uint32_t read_data_from_FlashEEPROM(FLASH_EEPROM_h *h)
{
    if ((h == NULL) || (h->data == NULL) || (h->data_regs_size == 0U) ||
        (h->_sector_size == 0U)) {
        return 3U;
    }

    bool saw_corrupt = false;
    if (eeprom_scan_flash(h, &saw_corrupt) != SYN_OK) return 3U;

    if (!h->_has_valid_record) {
        memset(h->data, 0xFF, h->data_regs_size);
        return 2U; /* No valid record found */
    }

    if (syn_port_flash_read(h->_last_valid_addr, h->data, h->data_regs_size) != SYN_OK) {
        h->_scanned = false;
        return 3U;
    }

    return saw_corrupt ? 1U : 0U;
}

SYN_Status write_to_FlashEEPROM(FLASH_EEPROM_h *h)
{
    if ((h == NULL) || (h->data == NULL) || (h->data_regs_size == 0U) ||
        (h->_sector_size == 0U)) {
        return SYN_INVALID_PARAM;
    }

    if (!h->_scanned) {
        SYN_Status scan = eeprom_scan_flash(h, NULL);
        if (scan != SYN_OK) return scan;
    }

    uint32_t slots_per_sec = eeprom_slots_per_sector(h);
    if (slots_per_sec == 0U) {
        return SYN_INVALID_PARAM;
    }

    uint32_t write_addr = h->_res_addr;
    if (write_addr < h->_start_addr || write_addr > h->_end_addr)
        return SYN_INVALID_PARAM;

    uint32_t cur_sec  = (write_addr - h->_start_addr) / h->_sector_size;
    uint32_t sec_base = eeprom_sector_base(h, cur_sec);
    uint32_t slot_idx = (write_addr - sec_base) / h->_record_size;

    if (slot_idx >= slots_per_sec || (write_addr - sec_base) % h->_record_size)
        return SYN_INVALID_PARAM;

    /* Rescan on any interrupted operation, never retry a partially used slot. */
    h->_scanned = false;
    bool blank;
    SYN_Status check = check_blank(write_addr, slot_idx ? h->_record_size : h->_sector_size, &blank);
    if (check != SYN_OK) return check;
    if (!blank) {
        if (slot_idx) return SYN_ERROR;
        SYN_Status er = syn_port_flash_erase(sec_base);
        if (er != SYN_OK) return er;
    }

    /* Program user payload in write_width-aligned units (last partial unit padded with 0xFF) */
    const uint8_t *src = (const uint8_t *)h->data;
    uint32_t w         = h->_write_width;
    uint32_t full_len  = (h->data_regs_size / w) * w;
    uint32_t rem_len   = h->data_regs_size - full_len;

    if (full_len > 0U) {
        SYN_Status st = syn_port_flash_write(write_addr, src, full_len);
        if (st != SYN_OK) {
            return st;
        }
    }
    if (rem_len > 0U) {
        uint8_t pad_unit[8];
        memset(pad_unit, 0xFF, sizeof(pad_unit));
        memcpy(pad_unit, &src[full_len], rem_len);
        SYN_Status st = syn_port_flash_write(write_addr + full_len, pad_unit, w);
        if (st != SYN_OK) {
            return st;
        }
    }

    /* Program 16-byte trailer LAST so magic commits the record atomically */
    uint32_t next_seq = h->_last_seq + 1U;
    if (next_seq == 0U || next_seq == UINT32_MAX) {
        next_seq = 1U;
    }

    FlashEepromTrailer tr;
    tr.seq     = next_seq;
    uint32_t crc = crc_update(UINT32_MAX, (const uint8_t *)&tr.seq, sizeof(tr.seq));
    tr.crc32   = ~crc_update(crc, src, h->data_regs_size);
    tr.inv_crc = ~tr.crc32;
    tr.magic   = FLASH_EEPROM_TRAILER_MAGIC;

    SYN_Status tr_st = syn_port_flash_write(write_addr + h->_payload_aligned_size, &tr, sizeof(tr));
    if (tr_st != SYN_OK) {
        return tr_st;
    }

    uint32_t verified;
    SYN_Status st = read_slot(h, write_addr, true, &verified);
    if (st != SYN_OK) return st;
    if (verified != next_seq) return SYN_ERROR;
    h->_scanned = true;
    h->_last_seq         = next_seq;
    h->_last_valid_addr  = write_addr;
    h->_has_valid_record = true;

    if ((slot_idx + 1U) < slots_per_sec) {
        h->_res_addr = sec_base + ((slot_idx + 1U) * h->_record_size);
    } else {
        uint32_t next_sec = (cur_sec + 1U) % h->SECTORS_AMOUNT;
        h->_res_addr      = eeprom_sector_base(h, next_sec);
    }

    /* A failed cleanup does not invalidate the committed record. Retry on reuse. */
    if (++h->_valid_in_page == 3U && h->SECTORS_AMOUNT > 1U) {
        uint32_t prev_sec = (cur_sec + h->SECTORS_AMOUNT - 1U) % h->SECTORS_AMOUNT;
        uint32_t prev_base = eeprom_sector_base(h, prev_sec);
        h->last_cleanup_status = check_blank(prev_base, h->_sector_size, &blank);
        if (h->last_cleanup_status == SYN_OK && !blank)
            h->last_cleanup_status = syn_port_flash_erase(prev_base);
    }
    if (slot_idx + 1U == slots_per_sec) h->_valid_in_page = 0;

    return SYN_OK;
}

SYN_Status write_to_FlashEEPROM_if_new_data(FLASH_EEPROM_h *h)
{
    if ((h == NULL) || (h->data == NULL) || (h->data_regs_size == 0U) ||
        (h->_sector_size == 0U)) {
        return SYN_INVALID_PARAM;
    }

    if (!h->_scanned) {
        SYN_Status scan = eeprom_scan_flash(h, NULL);
        if (scan != SYN_OK) return scan;
    }

    if (!h->_has_valid_record) {
        return write_to_FlashEEPROM(h);
    }

    const uint8_t *ram_bytes = (const uint8_t *)h->data;
    uint8_t flash_buf[FLASH_EEPROM_CHUNK_SIZE];
    uint32_t rem = h->data_regs_size;
    uint32_t off = 0U;
    bool differs = false;

    while (rem > 0U) {
        uint32_t chunk = (rem > sizeof(flash_buf)) ? (uint32_t)sizeof(flash_buf) : rem;
        SYN_Status st = syn_port_flash_read(h->_last_valid_addr + off, flash_buf, chunk);
        if (st != SYN_OK) return st;
        if (memcmp(&ram_bytes[off], flash_buf, chunk) != 0) {
            differs = true;
            break;
        }
        off += chunk;
        rem -= chunk;
    }

    if (differs) {
        return write_to_FlashEEPROM(h);
    }
    return SYN_OK;
}

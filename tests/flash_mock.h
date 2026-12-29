#pragma once
#include "FlashEPROM.h"

#define BASE 0x0807B000U
#define PAGE 4096U
#define PAGES 5U

extern uint8_t memory[PAGE * PAGES];
extern unsigned erases[PAGES], writes;
extern unsigned fail_word, corrupt_word;
extern bool fail_erase, fail_read;
void reset_flash(void);

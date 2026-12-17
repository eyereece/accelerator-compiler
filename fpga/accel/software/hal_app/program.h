#ifndef PROGRAM_H
#define PROGRAM_H

#include <stdint.h>

// Manually encoded scalar memory validation program.
static const uint32_t accel_program_words[] = {
    0x10000000u, // LOAD_IMM R0
    0x1234ABCDu,
    0x60000000u, // STORE R0, slot 0

    0x10000000u, // LOAD_IMM R0
    0xFEDC9876u,
    0x600001FFu, // STORE R0, slot 511

    0x54000000u, // LOAD R2, slot 0
    0x560001FFu, // LOAD R3, slot 511

    0x28980000u, // ADD R4, R2, R3

    0x00000000u  // HALT
};

static const uint32_t accel_program_word_count = 10u;
static const uint32_t accel_program_output_reg = 4u;
static const uint32_t accel_program_expected_result = 0x11114443u;

#endif
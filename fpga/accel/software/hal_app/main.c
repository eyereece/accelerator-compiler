// Run generated instructions.
// All MMIO offsets are in bytes.

#include <stdint.h>
#include <stdio.h>
#include "system.h"
#include "io.h"
#include "program.h"

#define REG_START          0x000u
#define REG_STATUS         0x004u
#define REG_PROGRAM_WORDS  0x008u
#define REG_SPILL_BASE     0x00Cu
#define REG_R0             0x020u
#define PROGRAM_RAM        0x800u

#define SPILL_SLOTS        512u

#define STATUS_BUSY        0x1u
#define STATUS_DONE        0x2u
#define STATUS_ERROR       0x4u

#define MAX_POLLS          1000000u

#if CONTROLLER_0_SPAN != 4096
#error "Controller address span must match the 4096-byte RTL interface."
#endif

static volatile uint32_t spill_buffer[SPILL_SLOTS];

int main(void)
{
    const uint32_t words = accel_program_word_count;
    const uint32_t output_reg = accel_program_output_reg;
    uint32_t output_offset;
    uint32_t status, result, i;
    uint32_t spill_base;

    printf("Compiler-generated test\n");

    // Validate program metadata.
    if (words == 0u || words > 512u) {
        printf("FAIL: invalid program word count.\n");
        return 1;
    }

    if (words !=
        (uint32_t)(sizeof(accel_program_words) /
                   sizeof(accel_program_words[0]))) {
        printf("FAIL: word count does not match generated array.\n");
        return 1;
    }

    if (output_reg >= 8u) {
        printf("FAIL: invalid output-register index.\n");
        return 1;
    }

    output_offset = REG_R0 + 4u * output_reg;

    // Ensure the custom unit is idle.
    status = IORD_32DIRECT(CONTROLLER_0_BASE, REG_STATUS);

    if (status & STATUS_BUSY) {
        printf("FAIL: controller already busy; reset before retrying.\n");
        return 1;
    }

    // Configure spill memory.
    spill_base = (uint32_t)(uintptr_t)&spill_buffer[0];

    // Validate alignment and SDRAM bounds.
    if ((spill_base & 3u) != 0u ||
        spill_base < SDRAM_CONTROLLER_0_BASE ||
        spill_base >
            SDRAM_CONTROLLER_0_BASE +
            SDRAM_CONTROLLER_0_SPAN -
            sizeof(spill_buffer)) {

        printf("FAIL: invalid spill buffer address.\n");
        return 1;
    }

    IOWR_32DIRECT(CONTROLLER_0_BASE,
                  REG_SPILL_BASE, spill_base);

    if (IORD_32DIRECT(CONTROLLER_0_BASE,
                      REG_SPILL_BASE) != spill_base) {
        printf("FAIL: spill base readback mismatch.\n");
        return 1;
    }

    printf("Spill base: 0x%08lx\n",
           (unsigned long)spill_base);

    printf("Spill capacity: %lu bytes\n",
           (unsigned long)sizeof(spill_buffer));

    // Load instructions into instruction RAM.
    for (i = 0; i < words; ++i) {
        IOWR_32DIRECT(
            CONTROLLER_0_BASE,
            PROGRAM_RAM + 4u * i,
            accel_program_words[i]
        );
    }

    IOWR_32DIRECT(CONTROLLER_0_BASE,
                  REG_PROGRAM_WORDS, words);

    if (IORD_32DIRECT(CONTROLLER_0_BASE,
                      REG_PROGRAM_WORDS) != words) {
        printf("FAIL: program-length readback mismatch.\n");
        return 1;
    }

    printf("Loaded %lu program words.\n",
           (unsigned long)words);

    printf("Output register: R%lu\n",
           (unsigned long)output_reg);

    // Order CPU memory and MMIO accesses before START.
    __asm__ volatile ("fence iorw, iorw" ::: "memory");

    // START clears previous flags and registers.
    IOWR_32DIRECT(CONTROLLER_0_BASE, REG_START, 1u);

    // Poll for completion.
    for (i = 0; i < MAX_POLLS; ++i) {
        status = IORD_32DIRECT(CONTROLLER_0_BASE,
                               REG_STATUS);

        if (status & STATUS_ERROR) {
            printf(
                "FAIL: controller ERROR, status=0x%08lx\n",
                (unsigned long)status
            );
            return 1;
        }

        if (!(status & STATUS_BUSY) &&
            (status & STATUS_DONE)) {
            break;
        }
    }

    if (i == MAX_POLLS) {
        printf(
            "FAIL: polling limit reached, status=0x%08lx\n",
            (unsigned long)status
        );
        return 1;
    }

    // Order CPU accesses after completion polling.
    __asm__ volatile ("fence iorw, iorw" ::: "memory");

    // Read the output register selected by the compiler.
    result = IORD_32DIRECT(CONTROLLER_0_BASE,
                           output_offset);

    printf("STATUS=0x%08lx\n", (unsigned long)status);

    printf(
        "R%lu=%lu\n",
        (unsigned long)output_reg,
        (unsigned long)result
    );

    // Compare against the compiler's reference result.
    if (result != accel_program_expected_result) {
        printf(
            "FAIL: expected %lu, got %lu.\n",
            (unsigned long)accel_program_expected_result,
            (unsigned long)result
        );
        return 1;
    }

    printf("PASS: FPGA result matches reference result.\n");

    return 0;
}

#include "exec.h"

#include <cstddef>
#include <stdexcept>
#include <string>

namespace accel {

std::array<std::uint32_t, 8> execute(
    const std::vector<std::uint32_t>& words) {

    if (words.empty() || words.size() > 512) {
        throw std::runtime_error("Program must contain 1 - 512 words");
    }

    std::array<std::uint32_t, 8> registers{};

    // Simulated SDRAM spill buffer.
    std::array<std::uint32_t, 512> spill_memory{};

    // each slot must be written before it can be read during the current execution.
    std::array<bool, 512> spill_initialized{};

    std::size_t pc = 0;

    while (pc < words.size()) {
        const std::uint32_t instruction = words[pc];

        const std::uint32_t opcode = instruction >> 28;
        const std::uint32_t rd = (instruction >> 25) & 7u;
        const std::uint32_t ra = (instruction >> 22) & 7u;
        const std::uint32_t rb = (instruction >> 19) & 7u;

        switch (opcode) {
            case 0: // HALT
                return registers;

            case 1: // LOAD_IMM
                if (pc + 1 >= words.size()) {
                    throw std::runtime_error("Missing LOAD_IMM data at word " + std::to_string(pc));
                }

                registers[rd] = words[pc + 1];
                pc += 2;
                break;

            case 2: // ADD
                registers[rd] = static_cast<std::uint32_t>(
                    static_cast<std::uint64_t>(registers[ra])
                    + registers[rb]);

                ++pc;
                break;

            case 3: // SUB
                registers[rd] = static_cast<std::uint32_t>(
                    static_cast<std::uint64_t>(registers[ra])
                    - registers[rb]);

                ++pc;
                break;

            case 4: // MUL
                registers[rd] = static_cast<std::uint32_t>(
                    static_cast<std::uint64_t>(registers[ra])
                    * registers[rb]);

                ++pc;
                break;

            case 5: { // LOAD
                const std::uint32_t slot =
                    instruction & 0x01FFFFFFu;

                if (slot >= spill_memory.size()) {
                    throw std::runtime_error("Invalid LOAD spill slot at word " + std::to_string(pc));
                }

                if (!spill_initialized[slot]) {
                    throw std::runtime_error(
                        "LOAD from uninitialized spill slot " +
                        std::to_string(slot) +
                        " at word " + std::to_string(pc));
                }

                registers[rd] = spill_memory[slot];

                ++pc;
                break;
            }

            case 6: { // STORE
                const std::uint32_t slot =
                    instruction & 0x01FFFFFFu;

                if (slot >= spill_memory.size()) {
                    throw std::runtime_error("Invalid STORE spill slot at word " + std::to_string(pc));
                }

                // The rd field represents the source
                // register for a STORE instruction.
                spill_memory[slot] = registers[rd];
                spill_initialized[slot] = true;

                ++pc;
                break;
            }

            default:
                throw std::runtime_error("Invalid opcode at word " + std::to_string(pc));
        }
    }

    throw std::runtime_error("Program reached the end without HALT");
}

} // namespace accel

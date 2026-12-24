#include "enc.h"
#include "validate.h"

#include <stdexcept>
#include <string>

namespace accel {
namespace {

void check_reg(std::uint32_t reg) {
    if (reg >= 8) {
        throw std::runtime_error(
            "Invalid physical register: " + std::to_string(reg));
    }
}

std::uint32_t encode_memory(std::uint32_t opcode,
                            std::uint32_t reg,
                            std::uint32_t slot) {
    check_reg(reg);
    if (slot >= 512) {
        throw std::runtime_error(
            "Invalid spill slot: " + std::to_string(slot));
    }
    return (opcode << 28) | (reg << 25) | slot;
}

// Every append reserves one word for HALT, including spill code and data.
void append(std::vector<std::uint32_t>& words, std::uint32_t word) {
    if (words.size() >= 511) {
        throw std::runtime_error("Encoded program exceeds 512 words");
    }
    words.push_back(word);
}

void emit_memory(std::vector<std::uint32_t>& words,
                 const std::vector<MemoryAccess>& accesses) {
    for (const MemoryAccess& access : accesses) {
        switch (access.kind) {
            case MemoryKind::Load:
                append(words, encode_load(access.reg, access.slot));
                break;
            case MemoryKind::Store:
                append(words, encode_store(access.reg, access.slot));
                break;
            default:
                throw std::runtime_error("Invalid memory access kind");
        }
    }
}

} // namespace

std::uint32_t encode_load(std::uint32_t rd, std::uint32_t slot) {
    return encode_memory(5u, rd, slot);
}

std::uint32_t encode_store(std::uint32_t rs, std::uint32_t slot) {
    return encode_memory(6u, rs, slot);
}

std::vector<std::uint32_t> encode(const Program& program,
                                const RegAlloc& allocation) {
    validate(program);

    if (allocation.operations.size() != program.operations.size()) {
        throw std::runtime_error("Allocation does not match IR operation count");
    }
    check_reg(allocation.output_reg);

    std::vector<std::uint32_t> words;

    for (std::size_t i = 0; i < program.operations.size(); ++i) {
        const Operation& op = program.operations[i];
        const AllocatedOp& assigned = allocation.operations[i];

        emit_memory(words, assigned.before);
        check_reg(assigned.rd);

        if (op.kind == OpKind::Constant) {
            append(words, (1u << 28) | (assigned.rd << 25));
            append(words, op.immediate);
            continue;
        }

        std::uint32_t opcode = 0;
        switch (op.kind) {
            case OpKind::Add: opcode = 2; break;
            case OpKind::Sub: opcode = 3; break;
            case OpKind::Mul: opcode = 4; break;
            default:
                throw std::runtime_error("Unsupported operation during encoding");
        }

        check_reg(assigned.ra);
        check_reg(assigned.rb);
        append(words, (opcode << 28) | (assigned.rd << 25) |
                      (assigned.ra << 22) | (assigned.rb << 19));
    }

    emit_memory(words, allocation.before_halt);
    words.push_back(0u);
    return words;
}

} // namespace accel

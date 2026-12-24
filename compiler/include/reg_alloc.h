#ifndef ACCEL_COMPILER_REGISTER_ALLOC_H
#define ACCEL_COMPILER_REGISTER_ALLOC_H

#include "ir.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace accel {

enum class MemoryKind { Load, Store };

struct MemoryAccess {
    MemoryKind kind;
    std::uint32_t reg;
    std::uint32_t slot;
};

struct AllocatedOp {
    std::uint32_t rd = 0;
    std::uint32_t ra = 0;
    std::uint32_t rb = 0;
    std::vector<MemoryAccess> before;   // memory operations that must execute before this operation
};

struct RegAlloc {
    std::vector<AllocatedOp> operations;
    std::vector<MemoryAccess> before_halt;  // final memory operations before HALT
    std::uint32_t output_reg = 0;

    std::size_t peak_pressure = 0;
    std::size_t store_count = 0;
    std::size_t load_count = 0;
    std::size_t spill_slots = 0;
};

RegAlloc allocate_reg(const Program& program);

} // namespace accel

#endif

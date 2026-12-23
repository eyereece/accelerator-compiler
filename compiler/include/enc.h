#ifndef ACCEL_COMPILER_ENC_H
#define ACCEL_COMPILER_ENC_H

#include "ir.h"
#include "reg_alloc.h"

#include <cstdint>
#include <vector>

namespace accel {

// Encode individual memory instructions.
std::uint32_t encode_load(std::uint32_t rd, std::uint32_t slot);

std::uint32_t encode_store(std::uint32_t rs, std::uint32_t slot);

// Convert IR to FPGA instruction words.
std::vector<std::uint32_t> encode(const Program& program, const RegAlloc& allocation);

} // namespace accel

#endif
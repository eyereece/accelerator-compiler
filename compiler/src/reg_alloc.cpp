
#include "reg_alloc.h"
#include "validate.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace accel {
namespace {

// Logical value's lifetime in the IR.
struct LiveInterval {
    ValueId value;
    std::size_t start;
    std::size_t end;
};

// Currently active interval and its physical register.
struct ActiveInterval {
    std::size_t end;
    std::uint32_t reg;
};

} // namespace

RegAlloc allocate_reg(const Program& program) {
    validate(program);

    const std::size_t n = program.operations.size();

    std::vector<LiveInterval> intervals;
    std::unordered_map<ValueId, std::size_t> index_by_value;

    intervals.reserve(n);
    index_by_value.reserve(n);

    // Step 1: Construct live intervals.
    //
    // Each instruction has two positions:
    //   2*i     = operand reads
    //   2*i + 1 = result definition
    //
    // This allows a destination to reuse a source
    // register when the source dies at this instruction.
    for (std::size_t i = 0; i < n; ++i) {
        const ValueId result = program.operations[i].result;
        const std::size_t def_pos = 2 * i + 1;

        index_by_value.emplace(result, intervals.size());

        intervals.push_back({
            result,
            def_pos,
            def_pos
        });
    }

    // Step 2: Extend intervals through their last uses.
    for (std::size_t i = 0; i < n; ++i) {
        const Operation& op = program.operations[i];

        if (op.kind == OpKind::Constant) {
            continue;
        }

        const std::size_t use_pos = 2 * i;

        for (ValueId operand : {op.lhs, op.rhs}) {
            LiveInterval& interval =
                intervals.at(index_by_value.at(operand));

            interval.end = std::max(interval.end, use_pos);
        }
    }

    // Keep the output alive until Nios reads it after HALT.
    LiveInterval& output =
        intervals.at(index_by_value.at(program.output));

    output.end = 2 * n;

    // Step 3: Sort intervals by start position.
    std::sort(
        intervals.begin(),
        intervals.end(),
        [](const LiveInterval& a, const LiveInterval& b) {
            return a.start < b.start;
        }
    );

    // Step 4: Linear-scan allocation.
    RegAlloc allocation;

    // Active intervals are sorted by end position.
    std::vector<ActiveInterval> active;

    // Available physical registers.
    std::set<std::uint32_t> free_regs;

    std::uint32_t next_reg = 0;

    for (const LiveInterval& interval : intervals) {

        // Expire intervals that ended before this
        // value's definition position.
        while (!active.empty() &&
               active.front().end < interval.start) {

            free_regs.insert(active.front().reg);
            active.erase(active.begin());
        }

        std::uint32_t reg;

        // Reuse an expired physical register.
        if (!free_regs.empty()) {
            reg = *free_regs.begin();
            free_regs.erase(free_regs.begin());

        // Otherwise allocate a new physical register.
        } else if (next_reg < 8u) {
            reg = next_reg++;

        // No available registers; spilling not yet supported.
        } else {
            throw std::runtime_error(
                "Register exhaustion at v" +
                std::to_string(interval.value) +
                ": 8 live registers; spilling not implemented"
            );
        }

        // Record the logical-to-physical mapping.
        allocation.registers.emplace(interval.value, reg);

        // Insert the new interval into the active list.
        active.push_back({interval.end, reg});

        // Keep active intervals sorted by expiration.
        std::sort(
            active.begin(),
            active.end(),
            [](const ActiveInterval& a,
               const ActiveInterval& b) {
                return a.end != b.end
                    ? a.end < b.end
                    : a.reg < b.reg;
            }
        );
    }

    // Locate the physical register containing the output.
    allocation.output_reg =
        allocation.registers.at(program.output);

    return allocation;
}

} // namespace accel

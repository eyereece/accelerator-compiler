#include "reg_alloc.h"
#include "validate.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace accel {
namespace {

constexpr std::uint32_t register_count = 8;
constexpr std::uint32_t slot_count = 512;

using Position = std::size_t;
constexpr Position never = std::numeric_limits<Position>::max();

struct ValueInfo {  // ie 1, 6, {4, 6}, nullopt
    Position start;
    Position end;
    std::vector<Position> uses; // Sorted operand-read positions.
    // A slot exists iff a STORE has already established a valid copy.
    std::optional<std::uint32_t> slot;
};

using ValueTable = std::unordered_map<ValueId, ValueInfo>;

// The output has a synthetic use at 2*n (immediately before HALT).
// liveness analysis and use positions
ValueTable analyze(const Program& program) {
    ValueTable values;
    values.reserve(program.operations.size());

    for (Position i = 0; i < program.operations.size(); ++i) {
        const Operation& op = program.operations[i];
        const Position read_pos = 2 * i;
        const Position def_pos = read_pos + 1;

        if (op.kind != OpKind::Constant) {
            auto add_use = [&](ValueId id) {
                ValueInfo& info = values.at(id);
                info.uses.push_back(read_pos);
                info.end = read_pos;
            };
            add_use(op.lhs);
            // A value used twice by one instruction needs only one register.
            if (op.rhs != op.lhs) {
                add_use(op.rhs);
            }
        }

        values.emplace(op.result, ValueInfo{def_pos, def_pos, {}, {}});
    }

    ValueInfo& output = values.at(program.output);
    output.end = 2 * program.operations.size();
    output.uses.push_back(output.end);
    return values;
}

// Count overlapping closed intervals, including transient unused results.
// sweep line
std::size_t peak_pressure(const ValueTable& values, Position last_pos) {
    std::vector<std::size_t> starts(last_pos + 1, 0);
    std::vector<std::size_t> ends(last_pos + 1, 0);

    for (const auto& entry : values) {
        ++starts[entry.second.start];
        ++ends[entry.second.end];
    }

    std::size_t live = 0;
    std::size_t peak = 0;
    for (Position t = 0; t <= last_pos; ++t) {
        live += starts[t];
        peak = std::max(peak, live);
        live -= ends[t];
    }
    return peak;
}

// determine when a particular value will be needed again after position t
Position next_use(const ValueInfo& value, Position t) {
    const auto it = std::lower_bound(value.uses.begin(), value.uses.end(), t);
    return it == value.uses.end() ? never : *it;
}

class Allocator {
public:
    explicit Allocator(const Program& program)
        : program_(program), values_(analyze(program)) {
        result_.peak_pressure =
            peak_pressure(values_, 2 * program_.operations.size());
        result_.operations.reserve(program_.operations.size());
    }

    RegAlloc run() {
        for (Position i = 0; i < program_.operations.size(); ++i) {
            const Operation& op = program_.operations[i];
            AllocatedOp assigned;
            const Position read_pos = 2 * i;
            const Position def_pos = read_pos + 1;

            if (op.kind != OpKind::Constant) {
                assigned.ra = ensure_resident(
                    op.lhs, read_pos, {op.lhs, op.rhs}, assigned.before);
                assigned.rb = ensure_resident(
                    op.rhs, read_pos, {op.lhs, op.rhs}, assigned.before);
            }

            assigned.rd = acquire(def_pos, {}, assigned.before);
            owners_[assigned.rd] = op.result;
            result_.operations.push_back(std::move(assigned));
        }

        // The output may have been spilled, even if defined much earlier.
        result_.output_reg = ensure_resident(
            program_.output, 2 * program_.operations.size(),
            {program_.output}, result_.before_halt);

        return std::move(result_);
    }

private:
    const Program& program_;
    ValueTable values_;
    std::array<std::optional<ValueId>, register_count> owners_{};
    RegAlloc result_;

    void release_dead(Position t) {
        for (auto& owner : owners_) {
            if (owner && values_.at(*owner).end < t) {
                owner.reset();
            }
        }
    }

    // Choose the furthest next use; prefer an existing spill copy on ties
    // if still tied, the lowest physical register wins
    std::uint32_t choose_victim(
        Position t, std::initializer_list<ValueId> protected_values) const {
        std::optional<std::uint32_t> best;
        Position best_next = 0;
        bool best_has_copy = false;

        for (std::uint32_t reg = 0; reg < register_count; ++reg) {
            const ValueId id = owners_[reg].value();
            if (std::find(protected_values.begin(), protected_values.end(), id)
                != protected_values.end()) {
                continue;
            }

            const ValueInfo& info = values_.at(id);
            const Position next = next_use(info, t);
            const bool has_copy = info.slot.has_value();

            if (!best || next > best_next ||
                (next == best_next && has_copy && !best_has_copy)) {
                best = reg;
                best_next = next;
                best_has_copy = has_copy;
            }
        }

        if (!best) {
            throw std::runtime_error("No eligible physical register to evict");
        }
        return *best;
    }

    void evict(std::uint32_t reg, std::vector<MemoryAccess>& before) {
        ValueInfo& info = values_.at(owners_[reg].value());
        if (!info.slot) {
            if (result_.spill_slots >= slot_count) {
                throw std::runtime_error("Spill memory exceeds 512 slots");
            }
            const auto slot = static_cast<std::uint32_t>(result_.spill_slots);
            before.push_back({MemoryKind::Store, reg, slot});
            info.slot = slot;
            ++result_.spill_slots;
            ++result_.store_count;
        }
        // SSA values never change. The existing slot stays valid after
        // any number of reloads, so subsequent evictions need no STORE.
        owners_[reg].reset();
    }

    // obtain an available physical reg
    std::uint32_t acquire(
        Position t, std::initializer_list<ValueId> protected_values,
        std::vector<MemoryAccess>& before) {
        release_dead(t);

        for (std::uint32_t reg = 0; reg < register_count; ++reg) {
            if (!owners_[reg]) {
                return reg;
            }
        }

        const std::uint32_t reg = choose_victim(t, protected_values);
        evict(reg, before);
        return reg;
    }

    // ensure that a particular virtual val is available in a physical reg, used when need to read an operand
    // check whether a val is already resident, if yes, return reg
    // else, find its spill copy,
    // else no reg nor spilled -> ERROR
    // obtain a reg and reload
    std::uint32_t ensure_resident(
        ValueId id, Position t, std::initializer_list<ValueId> protected_values,
        std::vector<MemoryAccess>& before) {
        for (std::uint32_t reg = 0; reg < register_count; ++reg) {
            if (owners_[reg] && *owners_[reg] == id) {
                return reg;
            }
        }

        const auto slot = values_.at(id).slot;
        if (!slot) {
            throw std::runtime_error("Live value has neither register nor spill copy");
        }

        const std::uint32_t reg = acquire(t, protected_values, before);
        before.push_back({MemoryKind::Load, reg, *slot});
        ++result_.load_count;
        owners_[reg] = id;
        return reg;
    }
};

} // namespace

RegAlloc allocate_reg(const Program& program) {
    validate(program);
    return Allocator(program).run();
}

} // namespace accel

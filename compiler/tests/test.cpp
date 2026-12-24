#include "enc.h"
#include "exec.h"
#include "ir.h"
#include "reg_alloc.h"
#include "validate.h"

#include <array>
#include <cstdint>
#include <random>
#include <unordered_map>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void check(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

// Pass only if the expected error is raised.
template <typename Function>
void expect_error(Function action, const std::string& expected) {
    try {
        action();
    } catch (const std::runtime_error& error) {
        check(
            std::string(error.what()).find(expected) != std::string::npos,
            "Unexpected error: " + std::string(error.what())
        );
        return;
    }

    throw std::runtime_error(
        "Expected an error containing: " + expected
    );
}

// Run the complete pipeline.
std::uint32_t run(const accel::Program& program) {
    const auto allocation = accel::allocate_reg(program);
    const auto words = accel::encode(program, allocation);
    const auto registers = accel::execute(words);

    return registers.at(allocation.output_reg);
}

accel::Program binary(
    accel::OpKind kind,
    std::uint32_t a,
    std::uint32_t b
) {
    return {
        {
            {accel::OpKind::Constant, 10, 0, 0, a},
            {accel::OpKind::Constant, 20, 0, 0, b},
            {kind, 30, 10, 20}
        },
        30
    };
}

accel::Program constants(std::uint32_t count) {
    accel::Program program{{}, count - 1};

    for (std::uint32_t i = 0; i < count; ++i) {
        program.operations.push_back(
            {accel::OpKind::Constant, i, 0, 0, i + 100}
        );
    }

    return program;
}


std::uint32_t evaluate_ir(const accel::Program& program) {
    std::unordered_map<accel::ValueId, std::uint32_t> values;
    for (const auto& op : program.operations) {
        std::uint32_t result = op.immediate;
        if (op.kind != accel::OpKind::Constant) {
            const std::uint32_t a = values.at(op.lhs);
            const std::uint32_t b = values.at(op.rhs);
            switch (op.kind) {
                case accel::OpKind::Add: result = a + b; break;
                case accel::OpKind::Sub: result = a - b; break;
                case accel::OpKind::Mul: result = a * b; break;
                default: throw std::runtime_error("Bad test IR");
            }
        }
        values.emplace(op.result, result);
    }
    return values.at(program.output);
}

struct CheckedProgram {
    accel::RegAlloc allocation;
    std::vector<std::uint32_t> words;
    std::array<unsigned, 512> loads{};
    std::array<unsigned, 512> stores{};
};

CheckedProgram verify_program(const accel::Program& program) {
    CheckedProgram result{
        accel::allocate_reg(program), {}, {}, {}
    };
    result.words = accel::encode(program, result.allocation);
    check(accel::execute(result.words).at(result.allocation.output_reg)
          == evaluate_ir(program), "ISA result differs from independent IR evaluator");

    std::size_t store_count = 0, load_count = 0;
    for (std::size_t pc = 0; pc < result.words.size(); ++pc) {
        const auto word = result.words[pc];
        switch (word >> 28) {
            case 1: ++pc; break;
            case 5: ++result.loads.at(word & 0x01FFFFFFu); ++load_count; break;
            case 6: ++result.stores.at(word & 0x01FFFFFFu); ++store_count; break;
            default: break;
        }
    }
    check(store_count == result.allocation.store_count, "STORE stats mismatch");
    check(load_count == result.allocation.load_count, "LOAD stats mismatch");
    check(store_count == result.allocation.spill_slots, "Slot stats mismatch");
    for (const auto count : result.stores) {
        check(count <= 1, "Redundant STORE to immutable spill slot");
    }
    if (result.allocation.peak_pressure <= 8) {
        check(store_count == 0 && load_count == 0, "Unnecessary spill");
    }
    return result;
}

accel::Program pressure_sum(std::uint32_t count) {
    accel::Program program{{}, 0};
    for (std::uint32_t i = 0; i < count; ++i) {
        program.operations.push_back({accel::OpKind::Constant, i, 0, 0, i + 1});
    }
    accel::ValueId accumulator = 0;
    for (std::uint32_t i = 1; i < count; ++i) {
        const accel::ValueId result = count + i - 1;
        program.operations.push_back({accel::OpKind::Add, result, accumulator, i});
        accumulator = result;
    }
    program.output = accumulator;
    return program;
}

void append_self_adds(accel::Program& program, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        const auto id = static_cast<accel::ValueId>(program.operations.size());
        program.operations.push_back({accel::OpKind::Add, id,
                                      program.output, program.output});
        program.output = id;
    }
}

accel::Program pair_sweeps(
    unsigned rounds,
    std::array<accel::ValueId, 10> order = {0, 1, 2, 3, 4, 5, 8, 9, 6, 7}) {
    // By default the most distant pair v6,v7 is deliberately used last.
    auto program = constants(10);
    for (unsigned round = 0; round < rounds; ++round) {
        for (std::size_t i = 0; i < order.size(); i += 2) {
            const auto id = static_cast<accel::ValueId>(program.operations.size());
            program.operations.push_back({accel::OpKind::Sub, id, order[i], order[i+1]});
            program.output = id;
        }
    }
    return program;
}

struct Runner {
    unsigned passed = 0;
    unsigned failed = 0;

    template <typename Function>
    void test(const char* name, Function action) {
        try {
            action();
            ++passed;
            std::cout << "PASS: " << name << '\n';
        } catch (const std::exception& error) {
            ++failed;
            std::cerr << "FAIL: " << name
                      << ": " << error.what() << '\n';
        } catch (...) {
            ++failed;
            std::cerr << "FAIL: " << name
                      << ": unexpected exception\n";
        }
    }
};

} // namespace

int main() {
    Runner tests;

    tests.test("ADD", [] {
        check(
            run(binary(accel::OpKind::Add, 7, 3)) == 10,
            "Expected 10"
        );
    });

    tests.test("SUB operand order", [] {
        check(
            run(binary(accel::OpKind::Sub, 7, 3)) == 4,
            "Expected 4"
        );
    });

    tests.test("MUL", [] {
        check(
            run(binary(accel::OpKind::Mul, 7, 3)) == 21,
            "Expected 21"
        );
    });

    tests.test("ADD overflow", [] {
        check(
            run(binary(accel::OpKind::Add, 0xffffffffu, 1)) == 0,
            "Expected 0"
        );
    });

    tests.test("SUB underflow", [] {
        check(
            run(binary(accel::OpKind::Sub, 0, 1)) == 0xffffffffu,
            "Expected 0xffffffff"
        );
    });

    tests.test("MUL overflow", [] {
        check(
            run(binary(accel::OpKind::Mul, 0xffffffffu, 2))
                == 0xfffffffeu,
            "Expected low 32 bits"
        );
    });

    tests.test("MUL wraps to zero", [] {
        check(
            run(binary(accel::OpKind::Mul, 0x10000u, 0x10000u)) == 0,
            "Expected 0"
        );
    });

    tests.test("Opcode-like constants are data", [] {
        const std::vector<std::uint32_t> values{
            0u,
            0x10000000u,
            0x24080000u,
            0x30000000u,
            0x48980000u,
            0xf0000000u
        };

        for (const std::uint32_t value : values) {
            const accel::Program program{
                {{accel::OpKind::Constant, 42, 0, 0, value}},
                42
            };

            check(run(program) == value, "Immediate was not preserved");
        }
    });

    tests.test("Example exact encoding and result", [] {
        const accel::Program program{
            {
                {accel::OpKind::Constant, 0, 0, 0, 7},
                {accel::OpKind::Constant, 1, 0, 0, 3},
                {accel::OpKind::Add, 2, 0, 1},
                {accel::OpKind::Constant, 3, 0, 0, 2},
                {accel::OpKind::Mul, 4, 2, 3}
            },
            4
        };

        const auto allocation = accel::allocate_reg(program);

        const std::vector<std::uint32_t> expected{
            0x10000000u,
            7,
            0x12000000u,
            3,
            0x20080000u,
            0x12000000u,
            2,
            0x40080000u,
            0
        };

        check(
            accel::encode(program, allocation) == expected,
            "Encoding mismatch"
        );
        check(allocation.output_reg == 0, "Expected output R0");
        check(run(program) == 20, "Expected 20");
    });

    tests.test("Output can be an earlier value", [] {
        auto program = binary(accel::OpKind::Add, 7, 3);
        program.output = 20;

        check(run(program) == 3, "Expected the selected output value");
    });

    tests.test("Duplicate definition", [] {
        expect_error([] {
            accel::validate({
                {
                    {accel::OpKind::Constant, 0},
                    {accel::OpKind::Constant, 0}
                },
                0
            });
        }, "Duplicate definition");
    });

    tests.test("Undefined left operand", [] {
        expect_error([] {
            accel::validate({
                {
                    {accel::OpKind::Constant, 0},
                    {accel::OpKind::Add, 1, 9, 0}
                },
                1
            });
        }, "undefined left operand");
    });

    tests.test("Undefined right operand", [] {
        expect_error([] {
            accel::validate({
                {
                    {accel::OpKind::Constant, 0},
                    {accel::OpKind::Add, 1, 0, 9}
                },
                1
            });
        }, "undefined right operand");
    });

    tests.test("Self-reference", [] {
        expect_error([] {
            accel::validate({
                {
                    {accel::OpKind::Constant, 0},
                    {accel::OpKind::Add, 1, 1, 0}
                },
                1
            });
        }, "undefined left operand");
    });

    tests.test("Forward reference", [] {
        expect_error([] {
            accel::validate({
                {
                    {accel::OpKind::Constant, 0},
                    {accel::OpKind::Add, 1, 0, 2},
                    {accel::OpKind::Constant, 2}
                },
                1
            });
        }, "undefined right operand");
    });

    tests.test("Undefined output", [] {
        expect_error([] {
            accel::validate({
                {{accel::OpKind::Constant, 0}},
                9
            });
        }, "is not defined");
    });

    tests.test("Unsupported IR kind", [] {
        expect_error([] {
            accel::validate({
                {{static_cast<accel::OpKind>(99), 0}},
                0
            });
        }, "Unknown operation kind");
    });

    tests.test("Eight independent results fit", [] {
        check(run(constants(8)) == 107, "Expected 107");
    });

    tests.test("Nine non-overlapping results fit", [] {
        const auto result = verify_program(constants(9));
        check(result.allocation.peak_pressure == 1, "Expected pressure 1");
        check(run(constants(9)) == 108, "Expected 108");
    });

    tests.test("Invalid opcode", [] {
        expect_error([] {
            accel::execute({0xf0000000u, 0});
        }, "Invalid opcode");
    });

    tests.test("Missing immediate", [] {
        expect_error([] {
            accel::execute({0x10000000u});
        }, "Missing LOAD_IMM data");
    });

    tests.test("Missing HALT after immediate", [] {
        expect_error([] {
            accel::execute({0x10000000u, 7});
        }, "without HALT");
    });

    tests.test("Missing HALT after arithmetic", [] {
        expect_error([] {
            accel::execute({0x20000000u});
        }, "without HALT");
    });

    tests.test("Empty stream", [] {
        expect_error([] {
            accel::execute({});
        }, "1 - 512 words");
    });

    tests.test("Oversized stream", [] {
        expect_error([] {
            accel::execute(std::vector<std::uint32_t>(513, 0));
        }, "1 - 512 words");
    });

    tests.test("HALT ignores trailing words and unused bits", [] {
        const auto registers = accel::execute({
            0x0fffffffu,
            0xf0000000u
        });

        for (const auto value : registers) {
            check(value == 0, "Expected cleared registers");
        }
    });

    tests.test("Registers reset between executions", [] {
        check(
            accel::execute({0x10000000u, 9, 0})[0] == 9,
            "Expected writable R0"
        );
        check(
            accel::execute({0})[0] == 0,
            "Expected fresh R0"
        );
    });

    tests.test("Destination may equal source", [] {
        check(
            accel::execute({0x10000000u, 7, 0x20000000u, 0})[0] == 14,
            "Expected R0 + R0 to write R0"
        );
    });

    tests.test("HALT at final RAM word", [] {
        std::vector<std::uint32_t> words(512, 0x20000000u);
        words.back() = 0;

        check(
            accel::execute(words)[0] == 0,
            "Expected successful HALT"
        );

        words.back() = 0x20000000u;

        expect_error([&words] {
            accel::execute(words);
        }, "without HALT");
    });

    tests.test("LOAD exact encoding", [] {
        check(accel::encode_load(2, 0) == 0x54000000u, "LOAD R2, 0");
        check(accel::encode_load(3, 511) == 0x560001FFu, "LOAD R3, 511");
        check(accel::encode_load(7, 511) == 0x5E0001FFu, "LOAD R7, 511");
    });

    tests.test("STORE exact encoding", [] {
        check(accel::encode_store(0, 0) == 0x60000000u, "STORE R0, 0");
        check(accel::encode_store(0, 511) == 0x600001FFu, "STORE R0, 511");
        check(accel::encode_store(7, 511) == 0x6E0001FFu, "STORE R7, 511");
    });

    tests.test("Memory encoding invalid register", [] {
        expect_error([] { accel::encode_load(8, 0); }, "Invalid physical register");
        expect_error([] { accel::encode_store(8, 0); }, "Invalid physical register");
    });

    tests.test("Memory encoding invalid slot", [] {
        expect_error([] { accel::encode_load(0, 512); }, "Invalid spill slot");
        expect_error([] { accel::encode_store(0, 512); }, "Invalid spill slot");
    });

    tests.test("STORE and LOAD round trip", [] {
        const auto regs = accel::execute({
            0x10000000u, 0x12345678u, accel::encode_store(0, 10),
            0x10000000u, 0u, accel::encode_load(1, 10), 0u
        });
        check(regs[0] == 0 && regs[1] == 0x12345678u, "Round trip failed");
    });

    tests.test("STORE preserves source register", [] {
        const auto regs = accel::execute({
            0x10000000u, 42u, accel::encode_store(0, 0), 0u
        });
        check(regs[0] == 42u, "STORE modified R0");
    });

    tests.test("STORE overwrites spill slot", [] {
        const auto regs = accel::execute({
            0x10000000u, 100u, accel::encode_store(0, 5),
            0x10000000u, 200u, accel::encode_store(0, 5),
            accel::encode_load(1, 5), 0u
        });
        check(regs[1] == 200u, "Expected latest value");
    });

    tests.test("Repeated LOAD from same slot", [] {
        const auto regs = accel::execute({
            0x10000000u, 99u, accel::encode_store(0, 12),
            accel::encode_load(1, 12), accel::encode_load(2, 12),
            accel::encode_load(7, 12), 0u
        });
        check(regs[1] == 99u && regs[2] == 99u && regs[7] == 99u,
              "Repeated reload failed");
    });

    tests.test("LOAD from uninitialized slot", [] {
        expect_error([] {
            accel::execute({accel::encode_load(0, 0), 0u});
        }, "uninitialized spill slot");
    });

    tests.test("Spill initialization resets between runs", [] {
        accel::execute({0x10000000u, 123u, accel::encode_store(0, 0), 0u});
        expect_error([] {
            accel::execute({accel::encode_load(0, 0), 0u});
        }, "uninitialized spill slot");
    });

    tests.test("Malformed LOAD spill slot", [] {
        expect_error([] { accel::execute({0x50000200u, 0u}); },
                     "Invalid LOAD spill slot");
    });

    tests.test("Malformed STORE spill slot", [] {
        expect_error([] { accel::execute({0x60000200u, 0u}); },
                     "Invalid STORE spill slot");
    });

    tests.test("Memory instruction without HALT", [] {
        expect_error([] { accel::execute({accel::encode_store(0, 0)}); },
                     "without HALT");
    });

    tests.test("Physical FPGA memory validation program", [] {
        const auto regs = accel::execute({
            0x10000000u, 0x1234ABCDu, accel::encode_store(0, 0),
            0x10000000u, 0xFEDC9876u, accel::encode_store(0, 511),
            accel::encode_load(2, 0), accel::encode_load(3, 511),
            0x28980000u, 0u
        });
        check(regs[2] == 0x1234ABCDu, "Slot 0 mismatch");
        check(regs[3] == 0xFEDC9876u, "Slot 511 mismatch");
        check(regs[4] == 286344259u, "FPGA result mismatch");
    });

    tests.test("Memory instructions at RAM capacity", [] {
        std::vector<std::uint32_t> words(512, accel::encode_store(0, 0));
        words[510] = accel::encode_load(7, 0);
        words[511] = 0u;
        check(accel::execute(words)[7] == 0u, "Expected successful HALT");
        words.push_back(0u);
        expect_error([&] { accel::execute(words); }, "1 - 512 words");
    });

    tests.test("Exactly eight simultaneously live values", [] {
        const auto result = verify_program(pressure_sum(8));
        check(result.allocation.peak_pressure == 8, "Expected pressure 8");
        check(result.allocation.store_count == 0, "Unexpected STORE");
        check(result.allocation.load_count == 0, "Unexpected LOAD");
        check(accel::execute(result.words).at(result.allocation.output_reg) == 36,
              "Expected sum 36");
    });

    tests.test("Nine simultaneously live values", [] {
        const auto result = verify_program(pressure_sum(9));
        check(result.allocation.peak_pressure == 9, "Expected pressure 9");
        check(result.allocation.store_count == 1 && result.allocation.load_count == 1,
              "Expected exactly one STORE and one LOAD");
        check(result.words.size() == 29, "Expected 29 words");
        check(accel::execute(result.words).at(result.allocation.output_reg) == 45,
              "Expected sum 45");
    });

    tests.test("Multiple simultaneous spills and reloads", [] {
        const auto result = verify_program(pressure_sum(24));
        check(result.allocation.peak_pressure == 24, "Expected pressure 24");
        check(result.allocation.store_count == 16, "Expected 16 STOREs");
        check(result.allocation.load_count == 16, "Expected 16 LOADs");
    });

    tests.test("Both arithmetic operands need reloads", [] {
        const auto result = verify_program(pair_sweeps(1));
        bool two_loads = false;
        for (const auto& operation : result.allocation.operations) {
            unsigned loads = 0;
            for (const auto& access : operation.before) {
                if (access.kind == accel::MemoryKind::Load) ++loads;
            }
            if (loads == 2) {
                two_loads = true;
                check(operation.ra != operation.rb, "Distinct operands alias unexpectedly");
            }
        }
        check(two_loads, "Fixture did not exercise two operand reloads");
    });

    tests.test("Repeated reloads do not repeat STORE", [] {
        const auto result = verify_program(pair_sweeps(4));
        bool repeated = false;
        for (std::size_t i = 0; i < result.loads.size(); ++i) {
            if (result.loads[i] > 1) {
                repeated = true;
                check(result.stores[i] == 1, "Repeated reload caused second STORE");
            }
        }
        check(repeated, "Fixture did not exercise repeated reload");
    });

    tests.test("Next-use tie prefers a valid memory copy", [] {
        // At IR operation 14, v5 in R1 and v9 in R0 have the same
        // next use (operation 19). v5 has a valid slot; v9 does not.
        // R1 must win despite R0 having a lower register number.
        const auto result = verify_program(
            pair_sweeps(3, {1, 2, 7, 8, 3, 4, 0, 6, 5, 9}));
        const auto& op = result.allocation.operations[14];
        check(op.ra == 1 && op.rb == 0, "Unexpected fixture operands");
        check(op.rd == 1, "Expected already-spilled source to win tie");
        check(op.before.size() == 1 &&
              op.before.front().kind == accel::MemoryKind::Load,
              "Expected reload but no redundant STORE");
    });

    tests.test("Early selected output spilled and restored before HALT", [] {
        auto program = pressure_sum(9);
        // v0 is only used as the output. Replace its arithmetic use.
        program.operations[9].lhs = 1;
        program.output = 0;
        const auto result = verify_program(program);
        check(result.allocation.before_halt.size() == 1, "Expected final reload");
        const auto& reload = result.allocation.before_halt.front();
        check(reload.kind == accel::MemoryKind::Load, "Expected LOAD before HALT");
        check(reload.reg == result.allocation.output_reg, "Wrong final output register");
        check(accel::execute(result.words).at(result.allocation.output_reg) == 1,
              "Expected v0");
    });

    tests.test("Live operand may be destination after STORE", [] {
        auto program = constants(8);
        program.operations.push_back({accel::OpKind::Add, 8, 0, 1});
        program.operations.push_back({accel::OpKind::Add, 9, 1, 2});
        program.operations.push_back({accel::OpKind::Add, 10, 3, 4});
        program.operations.push_back({accel::OpKind::Add, 11, 5, 6});
        program.operations.push_back({accel::OpKind::Add, 12, 7, 8});
        program.operations.push_back({accel::OpKind::Sub, 13, 0, 12});
        program.output = 13;
        const auto result = verify_program(program);
        const auto& assigned = result.allocation.operations[8];
        check(assigned.rd == assigned.ra, "Expected live first source as destination");
        check(assigned.before.size() == 1 &&
              assigned.before[0].kind == accel::MemoryKind::Store &&
              assigned.before[0].reg == assigned.ra,
              "Expected source to be preserved before overwrite");
    });

    tests.test("Same spilled value used as both operands", [] {
        auto program = constants(9);
        // v7 has latest next use at v16; v8 and all others used first.
        for (std::uint32_t i = 0; i < 7; ++i) {
            program.operations.push_back({accel::OpKind::Add, 9+i, i, 8});
        }
        program.operations.push_back({accel::OpKind::Mul, 16, 7, 7});
        program.output = 16;
        const auto result = verify_program(program);
        const auto& assigned = result.allocation.operations.back();
        check(assigned.ra == assigned.rb, "Expected identical operand register");
        unsigned loads = 0;
        for (const auto& access : assigned.before) {
            if (access.kind == accel::MemoryKind::Load) ++loads;
        }
        check(loads == 1, "Expected exactly one reload for duplicate operand");
    });

    tests.test("All uint32 value IDs supported", [] {
        const accel::Program p{
            {{accel::OpKind::Constant, 0xffffffffu, 0, 0, 10},
             {accel::OpKind::Constant, 0, 0, 0, 3},
             {accel::OpKind::Sub, 55, 0xffffffffu, 0}}, 55
        };
        verify_program(p);
    });

    tests.test("Spill-inclusive program fits exactly 512 words", [] {
        auto program = pressure_sum(9);
        append_self_adds(program, 483);
        const auto result = verify_program(program);
        check(result.words.size() == 512, "Expected exactly 512 words");
        check(result.allocation.store_count == 1 && result.allocation.load_count == 1,
              "Expected spill code to occupy two words");
        append_self_adds(program, 1);
        expect_error([&] {
            accel::encode(program, accel::allocate_reg(program));
        }, "exceeds 512 words");
    });

    tests.test("Spill overhead alone can exceed instruction RAM", [] {
        auto program = pressure_sum(9);
        append_self_adds(program, 485); // Base encoding is 512; spilling adds 2.
        expect_error([&] {
            accel::encode(program, accel::allocate_reg(program));
        }, "exceeds 512 words");
    });

    tests.test("No-spill program RAM capacity", [] {
        auto program = constants(1);
        append_self_adds(program, 509);
        const auto result = verify_program(program);
        check(result.words.size() == 512, "Expected 512 words");
        append_self_adds(program, 1);
        expect_error([&] {
            accel::encode(program, accel::allocate_reg(program));
        }, "exceeds 512 words");
    });

    tests.test("Spill-slot capacity independently enforced", [] {
        // 521 simultaneously live values require 513 slots in the policy.
        // This also exceeds instruction RAM; exercise allocator's guard directly.
        expect_error([] { accel::allocate_reg(pressure_sum(521)); },
                     "exceeds 512 slots");
    });

    tests.test("Encoder rejects malformed allocation fields", [] {
        const auto program = constants(1);
        auto allocation = accel::allocate_reg(program);
        allocation.operations[0].rd = 8;
        expect_error([&] { accel::encode(program, allocation); },
                     "Invalid physical register");
        allocation = accel::allocate_reg(program);
        allocation.operations[0].before.push_back({accel::MemoryKind::Store, 0, 512});
        expect_error([&] { accel::encode(program, allocation); },
                     "Invalid spill slot");
        allocation = accel::allocate_reg(program);
        allocation.operations.clear();
        expect_error([&] { accel::encode(program, allocation); },
                     "does not match IR operation count");
    });

    tests.test("Deterministic randomized differential tests (5000 programs)", [] {
        std::mt19937 rng(0xACC311u);
        for (unsigned trial = 0; trial < 5000; ++trial) {
            const unsigned n_const = 1u + static_cast<unsigned>(rng() % 24);
            const unsigned n_arith = 1u + static_cast<unsigned>(rng() % 56);
            accel::Program program{{}, 0};
            // Non-dense IDs, including zero and extreme immediate values.
            for (unsigned i = 0; i < n_const; ++i) {
                program.operations.push_back({accel::OpKind::Constant, i*17u,
                                              0, 0, static_cast<std::uint32_t>(rng())});
            }
            for (unsigned i = n_const; i < n_const + n_arith; ++i) {
                const auto lhs = static_cast<accel::ValueId>(rng() % i * 17);
                const auto rhs = static_cast<accel::ValueId>(rng() % i * 17);
                const auto kind = static_cast<accel::OpKind>(1 + rng() % 3);
                program.operations.push_back({kind, i*17u, lhs, rhs});
            }
            // Include early outputs and outputs not used by arithmetic.
            program.output = program.operations[rng() % program.operations.size()].result;
            try {
                verify_program(program);
            } catch (const std::exception& error) {
                throw std::runtime_error("Trial " + std::to_string(trial) + ": " + error.what());
            }
        }
    });

    std::cout << '\n'
              << tests.passed << " passed, "
              << tests.failed << " failed\n";

    return tests.failed == 0 ? 0 : 1;
}

#include "enc.h"
#include "exec.h"
#include "ir.h"
#include "reg_alloc.h"
#include "validate.h"

#include <cstdint>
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

// Run the complete software pipeline.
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
    // Value IDs deliberately differ from register numbers.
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

    tests.test("Eight results fit", [] {
        check(run(constants(8)) == 107, "Expected R7 = 107");
    });

    tests.test("Nine non-overlapping results fit", [] {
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

        // ==========================================
    // Memory instruction encoding tests
    // ==========================================

    tests.test("LOAD exact encoding", [] {
        check(
            accel::encode_load(2, 0) == 0x54000000u,
            "LOAD R2, 0 encoding mismatch"
        );

        check(
            accel::encode_load(3, 511) == 0x560001FFu,
            "LOAD R3, 511 encoding mismatch"
        );

        check(
            accel::encode_load(7, 511) == 0x5E0001FFu,
            "LOAD R7, 511 encoding mismatch"
        );
    });

    tests.test("STORE exact encoding", [] {
        check(
            accel::encode_store(0, 0) == 0x60000000u,
            "STORE R0, 0 encoding mismatch"
        );

        check(
            accel::encode_store(0, 511) == 0x600001FFu,
            "STORE R0, 511 encoding mismatch"
        );

        check(
            accel::encode_store(7, 511) == 0x6E0001FFu,
            "STORE R7, 511 encoding mismatch"
        );
    });

    tests.test("Memory encoding invalid register", [] {
        expect_error([] {
            accel::encode_load(8, 0);
        }, "Invalid physical register");

        expect_error([] {
            accel::encode_store(8, 0);
        }, "Invalid physical register");
    });

    tests.test("Memory encoding invalid slot", [] {
        expect_error([] {
            accel::encode_load(0, 512);
        }, "Invalid spill slot");

        expect_error([] {
            accel::encode_store(0, 512);
        }, "Invalid spill slot");
    });

    // ==========================================
    // Memory instruction execution tests
    // ==========================================

    tests.test("STORE and LOAD round trip", [] {
        const auto registers = accel::execute({
            0x10000000u,
            0x12345678u,
            accel::encode_store(0, 10),
            0x10000000u,
            0u,
            accel::encode_load(1, 10),
            0u
        });

        check(registers[0] == 0, "Expected cleared R0");
        check(
            registers[1] == 0x12345678u,
            "Reloaded value mismatch"
        );
    });

    tests.test("STORE preserves source register", [] {
        const auto registers = accel::execute({
            0x10000000u,
            42u,
            accel::encode_store(0, 0),
            0u
        });

        check(registers[0] == 42, "STORE modified R0");
    });

    tests.test("STORE overwrites spill slot", [] {
        const auto registers = accel::execute({
            0x10000000u,
            100u,
            accel::encode_store(0, 5),
            0x10000000u,
            200u,
            accel::encode_store(0, 5),
            accel::encode_load(1, 5),
            0u
        });

        check(registers[1] == 200, "Expected latest value");
    });

    tests.test("Repeated LOAD from same slot", [] {
        const auto registers = accel::execute({
            0x10000000u,
            99u,
            accel::encode_store(0, 12),
            accel::encode_load(1, 12),
            accel::encode_load(2, 12),
            accel::encode_load(7, 12),
            0u
        });

        check(registers[1] == 99, "R1 reload failed");
        check(registers[2] == 99, "R2 reload failed");
        check(registers[7] == 99, "R7 reload failed");
    });

    tests.test("LOAD from uninitialized slot", [] {
        expect_error([] {
            accel::execute({
                accel::encode_load(0, 0),
                0u
            });
        }, "uninitialized spill slot");
    });

    tests.test("Spill initialization resets between runs", [] {
        accel::execute({
            0x10000000u,
            123u,
            accel::encode_store(0, 0),
            0u
        });

        expect_error([] {
            accel::execute({
                accel::encode_load(0, 0),
                0u
            });
        }, "uninitialized spill slot");
    });

    tests.test("Malformed LOAD spill slot", [] {
        expect_error([] {
            accel::execute({
                0x50000200u,
                0u
            });
        }, "Invalid LOAD spill slot");
    });

    tests.test("Malformed STORE spill slot", [] {
        expect_error([] {
            accel::execute({
                0x60000200u,
                0u
            });
        }, "Invalid STORE spill slot");
    });

    tests.test("Memory instruction without HALT", [] {
        expect_error([] {
            accel::execute({
                accel::encode_store(0, 0)
            });
        }, "without HALT");
    });

    tests.test("Physical FPGA memory validation program", [] {
        const std::vector<std::uint32_t> words{
            0x10000000u,
            0x1234ABCDu,
            accel::encode_store(0, 0),

            0x10000000u,
            0xFEDC9876u,
            accel::encode_store(0, 511),

            accel::encode_load(2, 0),
            accel::encode_load(3, 511),

            0x28980000u,
            0u
        };

        const auto registers = accel::execute(words);

        check(
            registers[2] == 0x1234ABCDu,
            "Slot 0 reload mismatch"
        );

        check(
            registers[3] == 0xFEDC9876u,
            "Slot 511 reload mismatch"
        );

        check(
            registers[4] == 286344259u,
            "FPGA reference result mismatch"
        );
    });

    tests.test("Memory instructions at RAM capacity", [] {
        std::vector<std::uint32_t> words(
            512, accel::encode_store(0, 0)
        );

        words[510] = accel::encode_load(7, 0);
        words[511] = 0u;

        check(
            accel::execute(words)[7] == 0,
            "Expected successful execution"
        );

        words.push_back(0u);

        expect_error([&words] {
            accel::execute(words);
        }, "1 - 512 words");
    });

    std::cout << '\n'
              << tests.passed << " passed, "
              << tests.failed << " failed\n";

    return tests.failed == 0 ? 0 : 1;
}
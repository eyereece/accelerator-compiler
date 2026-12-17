`timescale 1ns/1ps

// Self-checking, standalone testbench for memory_access_unit.
// Compile with SystemVerilog enabled (vlog -sv) for $fatal.
module memory_access_unit_tb;
    localparam [31:0] BASE = 32'h04010000;
    localparam integer MEM_WORDS = 16;

    reg clk = 1'b0;
    always #10 clk = ~clk; // 50 MHz

    reg reset, start, is_write;
    reg [31:0] addr_in, data_in;
    wire busy, done;
    wire [31:0] data_out;
    wire [31:0] avm_address, avm_writedata;
    wire avm_read, avm_write;
    wire [3:0] avm_byteenable;
    reg [31:0] avm_readdata;
    reg avm_readdatavalid, avm_waitrequest;

    memory_access_unit dut (
        .clk(clk), .reset(reset), .start(start),
        .is_write(is_write), .addr_in(addr_in), .data_in(data_in),
        .busy(busy), .done(done), .data_out(data_out),
        .avm_address(avm_address), .avm_read(avm_read),
        .avm_write(avm_write), .avm_writedata(avm_writedata),
        .avm_byteenable(avm_byteenable), .avm_readdata(avm_readdata),
        .avm_readdatavalid(avm_readdatavalid),
        .avm_waitrequest(avm_waitrequest)
    );

    // Mock 32-bit memory agent. Writes update memory on acceptance;
    // reads capture a value on acceptance, then the stimulus returns it
    // after a programmable delay. This is not an SDRAM timing model.
    reg [31:0] memory [0:MEM_WORDS-1];
    reg [31:0] response_data;
    integer index;
    integer requests = 0, commands = 0, reads = 0, writes = 0;
    integer responses = 0, completions = 0, checks = 0;
    integer normal_tests = 0, i;
    reg stalled, previous_done, read_pending;
    reg saved_read, saved_write;
    reg [31:0] saved_address, saved_writedata;
    reg [3:0] saved_byteenable;

    task check;
        input condition;
        input [8*160-1:0] message;
        begin
            checks = checks + 1;
            // Treat X/Z as failure as well as false.
            if (condition !== 1'b1)
                $fatal(1, "FAIL at %0t: %0s", $time, message);
        end
    endtask

    // Monitor pre-edge signals: this is when Avalon transfers occur.
    // Counters are reset per reset epoch; checks accumulate across epochs.
    always @(posedge clk) begin
        if (reset) begin
            requests = 0; commands = 0; reads = 0; writes = 0;
            responses = 0; completions = 0;
            stalled = 0; previous_done = 0; read_pending = 0;
            response_data = 0;
            check(!avm_read && !avm_write, "bus command asserted during reset");
        end else begin
            check(!(avm_read && avm_write), "read and write both asserted");
            check(!(previous_done && done), "done lasted more than one cycle");
            if (done) check(busy, "busy must remain high during done");

            if (stalled) begin
                check(avm_read === saved_read && avm_write === saved_write,
                      "command changed while stalled");
                check(avm_address === saved_address, "address changed while stalled");
                check(avm_writedata === saved_writedata, "write data changed while stalled");
                check(avm_byteenable === saved_byteenable, "byteenable changed while stalled");
            end

            if (start && !busy) requests = requests + 1;

            if (avm_readdatavalid) begin
                check(read_pending, "response without an outstanding read");
                read_pending = 0;
                responses = responses + 1;
            end

            if ((avm_read || avm_write) && !avm_waitrequest) begin
                check(busy && !done, "command outside active transaction");
                check(!read_pending, "new command while a read is outstanding");
                check(commands < requests, "duplicate or unsolicited Avalon command");
                check(avm_byteenable === 4'b1111, "expected full-word byte enables");
                check(avm_address[1:0] === 2'b00, "unaligned mock memory address");
                check(avm_address >= BASE && avm_address < BASE + 4*MEM_WORDS,
                      "address outside mock memory");
                index = (avm_address - BASE) >> 2;
                commands = commands + 1;
                if (avm_write) begin
                    memory[index] = avm_writedata;
                    writes = writes + 1;
                end else begin
                    response_data = memory[index];
                    read_pending = 1;
                    reads = reads + 1;
                end
            end

            if (done) begin
                check(!read_pending, "completion before read response");
                check(completions < commands, "completion without accepted command");
                check(completions < writes + responses, "premature completion");
                completions = completions + 1;
            end

            previous_done = done;
            stalled = (avm_read || avm_write) && avm_waitrequest;
            saved_read = avm_read;
            saved_write = avm_write;
            saved_address = avm_address;
            saved_writedata = avm_writedata;
            saved_byteenable = avm_byteenable;
        end
    end

    // Drive at the falling edge; check after the DUT's nonblocking updates.
    task tick;
        begin
            @(posedge clk);
            #1;
        end
    endtask

    task expect_command;
        input wr;
        input [31:0] addr, value;
        begin
            check(busy && !done, "expected busy, not done, in ISSUE");
            check(avm_write === wr && avm_read === !wr, "wrong Avalon command");
            check(avm_address === addr, "wrong Avalon address");
            check(avm_writedata === value, "wrong latched write data");
            check(avm_byteenable === 4'b1111, "wrong byteenable");
        end
    endtask

    // response_delay = number of extra clock edges before a read response.
    // 0 tests the earliest legal response: the edge AFTER read acceptance.
    // disturb injects new inputs and start pulses while the engine is busy.
    task transact;
        input wr;
        input [31:0] addr, value, expected;
        input integer stall_cycles, response_delay;
        input response_while_waiting, disturb;
        integer j, r0, c0, l0, w0, v0, d0;
        begin
            @(negedge clk);
            check(!busy && !done && !avm_read && !avm_write, "not idle before request");
            r0 = requests; c0 = commands; l0 = reads; w0 = writes;
            v0 = responses; d0 = completions;
            start = 1; is_write = wr; addr_in = addr; data_in = value;
            avm_waitrequest = (stall_cycles != 0);
            avm_readdatavalid = 0;
            tick;
            expect_command(wr, addr, value);

            for (j = 0; j < stall_cycles; j = j + 1) begin
                @(negedge clk);
                start = disturb && ((j % 2) == 0);
                is_write = !wr; addr_in = BASE + 4*15;
                data_in = 32'hDEADBEEF ^ j;
                avm_waitrequest = 1;
                tick;
                expect_command(wr, addr, value);
                check(commands == c0, "command accepted during backpressure");
            end

            @(negedge clk);
            start = 0; is_write = !wr;
            addr_in = BASE + 4*15; data_in = 32'hBAD0BAD0;
            avm_waitrequest = 0;
            tick;
            check(commands == c0 + 1, "expected exactly one accepted command");
            check(!avm_read && !avm_write, "command held after acceptance");

            if (wr) begin
                check(done && busy, "write did not complete on acceptance");
                check(memory[(addr-BASE)>>2] === value, "mock memory write mismatch");
            end else begin
                check(busy && !done, "read completed before response");
                check(response_data === expected, "mock memory read mismatch");
                for (j = 0; j < response_delay; j = j + 1) begin
                    @(negedge clk);
                    start = disturb && ((j % 2) == 0);
                    avm_waitrequest = response_while_waiting;
                    avm_readdata = ~expected; // invalid data must not complete a read
                    tick;
                    check(busy && !done, "read completed with invalid data");
                    check(!avm_read && !avm_write, "command repeated while awaiting data");
                end
                @(negedge clk);
                start = 0;
                avm_waitrequest = response_while_waiting;
                avm_readdata = response_data;
                avm_readdatavalid = 1;
                tick;
                check(done && busy, "valid read response did not complete transaction");
                check(data_out === expected, "incorrect returned read data");
            end

            // Try a new request during COMPLETE as well; it must be ignored.
            @(negedge clk);
            start = disturb;
            avm_readdatavalid = 0;
            avm_waitrequest = 0;
            tick;
            check(!busy && !done && !avm_read && !avm_write, "did not return to idle");
            check(requests == r0 + 1 && commands == c0 + 1 && completions == d0 + 1,
                  "internal request/command/completion counts do not match");
            check(reads == l0 + (wr ? 0 : 1) && writes == w0 + (wr ? 1 : 0),
                  "wrong read/write transaction count");
            check(responses == v0 + (wr ? 0 : 1), "wrong read response count");
            @(negedge clk);
            start = 0;
            tick;
            check(!busy && !done && !avm_read && !avm_write, "unexpected extra request");
            if (!wr) check(data_out === expected, "read result not retained");
            normal_tests = normal_tests + 1;
            $display("PASS: %0s addr=%08h stalls=%0d response_delay=%0d",
                     wr ? "WRITE" : "READ", addr, stall_cycles, response_delay);
        end
    endtask

    task reset_system;
        begin
            @(negedge clk);
            reset = 1; start = 0;
            avm_waitrequest = 0; avm_readdatavalid = 0;
            tick;
            check(!busy && !done && !avm_read && !avm_write, "reset did not return to idle");
            check(data_out === 32'b0, "reset did not clear data_out");
            @(negedge clk);
            reset = 0;
            tick;
            check(!busy && !done, "unexpected activity after reset");
        end
    endtask

    initial begin
        reset = 1; start = 0; is_write = 0; addr_in = 0; data_in = 0;
        avm_readdata = 0; avm_readdatavalid = 0; avm_waitrequest = 0;
        for (i = 0; i < MEM_WORDS; i = i + 1) memory[i] = 0;
        reset_system;

        transact(1, BASE,    32'h1234ABCD, 0, 0, 0, 0, 0);
        transact(0, BASE,    0, 32'h1234ABCD, 0, 0, 0, 0);
        transact(1, BASE+4,  32'hFEDC9876, 0, 5, 0, 0, 1);
        transact(0, BASE+4,  0, 32'hFEDC9876, 0, 6, 0, 1);
        transact(0, BASE,    0, 32'h1234ABCD, 4, 3, 1, 1);
        transact(1, BASE+4,  32'h00000000, 0, 2, 0, 0, 1);
        transact(0, BASE+4,  0, 32'h00000000, 1, 0, 1, 0);
        transact(1, BASE+60, 32'hFFFFFFFF, 0, 0, 0, 0, 0);
        transact(0, BASE+60, 0, 32'hFFFFFFFF, 2, 10, 1, 1);
        check(requests == 9 && commands == 9 && completions == 9,
              "normal transaction totals mismatch");
        check(reads == 5 && writes == 4 && responses == 5,
              "normal read/write totals mismatch");

        // Reset cancels a stalled, not-yet-accepted write.
        @(negedge clk);
        start = 1; is_write = 1; addr_in = BASE; data_in = 32'hBADBAD00;
        avm_waitrequest = 1;
        tick;
        expect_command(1, BASE, 32'hBADBAD00);
        @(negedge clk); start = 0;
        tick;
        check(commands == 9 && requests == 10, "stalled write unexpectedly accepted");
        reset_system;
        check(memory[0] === 32'h1234ABCD, "aborted write changed memory");
        $display("PASS: coordinated reset during stalled write");

        // Reset cancels an accepted read. The mock agent also drops its
        // outstanding response, as required by the coordinated reset contract.
        @(negedge clk);
        start = 1; is_write = 0; addr_in = BASE; data_in = 0;
        avm_waitrequest = 0;
        tick;
        @(negedge clk); start = 0;
        tick;
        check(read_pending && reads == 1 && busy && !done,
              "expected outstanding read before reset");
        reset_system;
        check(!read_pending, "mock agent retained stale response after reset");
        $display("PASS: coordinated reset during outstanding read");

        // Ensure a fresh transaction works after reset. Memory contents are
        // not assumed to survive real SDRAM reset; this is only a mock agent.
        transact(1, BASE, 32'h89ABCDEF, 0, 1, 0, 0, 0);
        transact(0, BASE, 0, 32'h89ABCDEF, 0, 1, 0, 0);
        check(requests == 2 && commands == 2 && completions == 2 && responses == 1,
              "post-reset transaction totals mismatch");
        $display("PASS: all %0d completed transactions and 2 reset scenarios; %0d checks",
                 normal_tests, checks);
        $finish;
    end

    // Avoid hanging simulation if the driver or DUT stops progressing.
    initial begin
        #100000;
        $fatal(1, "FAIL: testbench watchdog timeout");
    end
endmodule

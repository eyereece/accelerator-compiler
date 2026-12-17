`timescale 1ns/1ps
module controller_unit_tb;
    reg clk = 0;
    always #10 clk = ~clk;
    reg reset = 1;
    reg [9:0] address = 0;
    reg read = 0, write = 0;
    reg [31:0] writedata = 0;
    wire [31:0] readdata;
    integer checks = 0, errors = 0;
    integer i;
    reg [31:0] status_value;

    // 32-bit mock Avalon agent, at the accelerator's host interface.
    wire [31:0] avm_address, avm_writedata;
    wire avm_read, avm_write;
    wire [3:0] avm_byteenable;
    reg [31:0] avm_readdata = 0;
    reg avm_readdatavalid = 0;
    reg force_stall = 0;
    reg periodic_stalls = 1;
    integer cycle = 0;
    wire avm_waitrequest = force_stall || (periodic_stalls && ((cycle % 4) < 2));

    localparam [31:0] BASE = 32'h04010000,
                      BASE_LOW = 32'h04000000,
                      BASE_HIGH = 32'h07FFF800;
    // Three disjoint 2 KiB windows, not a full SDRAM model.
    reg [31:0] memory [0:1535];
    reg pending_read = 0;
    reg [31:0] pending_data = 0;
    integer remaining = 0;
    integer response_delay = 5;
    integer reads = 0, writes = 0, command_cycles = 0;
    integer stall_cycles = 0;
    reg stalled_last = 0;
    reg [31:0] held_address, held_writedata;
    reg [3:0] held_byteenable;
    reg held_read, held_write;
    integer read_before, write_before, commands_before, stalls_before;
    integer index;

    controller_unit dut (.clk(clk), .reset(reset), .address(address),
        .read(read), .write(write), .writedata(writedata), .readdata(readdata),
        .avm_address(avm_address), .avm_read(avm_read), .avm_write(avm_write),
        .avm_writedata(avm_writedata), .avm_byteenable(avm_byteenable),
        .avm_readdata(avm_readdata), .avm_readdatavalid(avm_readdatavalid),
        .avm_waitrequest(avm_waitrequest));

    initial begin
        #2000000;
        $fatal(1, "FAIL: global simulation timeout");
    end

    task check;
        input [31:0] actual, expected;
        begin
            checks = checks + 1;
            if (actual !== expected) begin
                errors = errors + 1;
                $display("FAIL check %0d at %0t: got %h expected %h",
                         checks, $time, actual, expected);
            end
        end
    endtask

    function integer memory_index;
        input [31:0] addr;
        begin
            memory_index = -1;
            if (addr[1:0] == 0) begin
                if (addr >= BASE && addr <= BASE + 32'd2044)
                    memory_index = (addr - BASE) >> 2;
                else if (addr >= BASE_LOW && addr <= BASE_LOW + 32'd2044)
                    memory_index = 512 + ((addr - BASE_LOW) >> 2);
                else if (addr >= BASE_HIGH && addr <= BASE_HIGH + 32'd2044)
                    memory_index = 1024 + ((addr - BASE_HIGH) >> 2);
            end
        end
    endfunction

    // Mock memory and protocol monitor. Writes commit at acceptance in
    // this model. Reads return at least one edge after acceptance.
    // Coordinated reset cancels pending responses, but preserves memory.
    always @(posedge clk) begin
        if (reset) begin
            cycle <= 0;
            pending_read <= 0;
            pending_data <= 0;
            remaining <= 0;
            avm_readdata <= 0;
            avm_readdatavalid <= 0;
            stalled_last <= 0;
        end else begin
            cycle <= cycle + 1;
            avm_readdatavalid <= 0;
            if (avm_read && avm_write)
                $fatal(1, "FAIL: simultaneous Avalon read/write");
            if (stalled_last &&
                ({avm_read,avm_write,avm_address,avm_writedata,avm_byteenable} !==
                 {held_read,held_write,held_address,held_writedata,held_byteenable}))
                $fatal(1, "FAIL: request changed while stalled");
            stalled_last <= (avm_read || avm_write) && avm_waitrequest;
            if ((avm_read || avm_write) && avm_waitrequest) begin
                stall_cycles <= stall_cycles + 1;
                held_read <= avm_read; held_write <= avm_write;
                held_address <= avm_address; held_writedata <= avm_writedata;
                held_byteenable <= avm_byteenable;
            end
            if (pending_read) begin
                if (remaining == 0) begin
                    avm_readdata <= pending_data;
                    avm_readdatavalid <= 1;
                    pending_read <= 0;
                end else remaining <= remaining - 1;
            end
            if (avm_read || avm_write) begin
                command_cycles <= command_cycles + 1;
                if (pending_read || avm_readdatavalid)
                    $fatal(1, "FAIL: new command before previous read completed");
                if (avm_byteenable !== 4'b1111)
                    $fatal(1, "FAIL: incorrect byte enable");
                index = memory_index(avm_address);
                if (index < 0)
                    $fatal(1, "FAIL: unexpected Avalon address %h", avm_address);
                if (!avm_waitrequest) begin
                    if (avm_write) begin
                        memory[index] <= avm_writedata;
                        writes <= writes + 1;
                    end else begin
                        pending_data <= memory[index];
                        remaining <= response_delay;
                        pending_read <= 1;
                        reads <= reads + 1;
                    end
                end
            end
        end
    end

    // Address arguments are WORD offsets on the Avalon slave interface.
    task bus_write;
        input [9:0] addr;
        input [31:0] value;
        begin
            @(negedge clk);
            address = addr; writedata = value; write = 1; read = 0;
            @(negedge clk); write = 0;
        end
    endtask
    task bus_read;
        input [9:0] addr;
        output [31:0] value;
        begin
            @(negedge clk); address = addr; read = 1; write = 0;
            #1; value = readdata;
            @(negedge clk); read = 0;
        end
    endtask
    task expect_read;
        input [9:0] addr;
        input [31:0] expected;
        reg [31:0] value;
        begin bus_read(addr, value); check(value, expected); end
    endtask
    task put_word;
        input [8:0] word_index;
        input [31:0] value;
        begin bus_write({1'b1, word_index}, value); end
    endtask
    task launch;
        input [31:0] words;
        begin bus_write(10'd2, words); bus_write(10'd0, 32'd1); end
    endtask
    task wait_stop;
        input [31:0] expected_status;
        integer polls;
        reg [31:0] value;
        begin
            polls = 0; value = 1;
            while ((value[0] === 1'b1) && (polls < 5000)) begin
                bus_read(10'd1, value);
                polls = polls + 1;
            end
            check(value, expected_status);
        end
    endtask
    task apply_reset;
        begin
            @(negedge clk); reset = 1; read = 0; write = 0;
            repeat (2) @(negedge clk);
            reset = 0;
        end
    endtask
    task arithmetic_test;
        input [3:0] opcode;
        input [31:0] a, b, expected;
        begin
            put_word(0, 32'h10000000); put_word(1, a);
            put_word(2, 32'h12000000); put_word(3, b);
            put_word(4, {opcode, 3'd0, 3'd0, 3'd1, 19'd0});
            put_word(5, 0);
            launch(6); wait_stop(2); expect_read(8, expected);
        end
    endtask

    // Check both the returned register and that an invalid instruction
    // never even asserts an Avalon command (accepted or stalled).
    task invalid_memory_test;
        input [31:0] base, instruction;
        begin
            bus_write(3, base); expect_read(3, base);
            put_word(0, instruction); put_word(1, 0);
            commands_before = command_cycles;
            read_before = reads; write_before = writes;
            launch(2); wait_stop(4);
            check(command_cycles, commands_before);
            check(reads, read_before); check(writes, write_before);
            expect_read(8, 0);
        end
    endtask

    // Store/read round trip at either boundary of the mapped SDRAM.
    task boundary_test;
        input [31:0] base;
        input [24:0] slot;
        input [31:0] value;
        begin
            bus_write(3, base);
            put_word(0, 32'h10000000); put_word(1, value);
            put_word(2, {4'h6,3'd0,slot});
            put_word(3, {4'h5,3'd7,slot});
            put_word(4, 0);
            read_before = reads; write_before = writes;
            launch(5); wait_stop(2); expect_read(15, value);
            expect_read(8, value);
            check(memory[memory_index(base + ({7'b0,slot} << 2))], value);
            check(reads-read_before, 1); check(writes-write_before, 1);
        end
    endtask

    initial begin
        // Poison initial memory so unwritten locations are distinguishable.
        for (i = 0; i < 1536; i = i + 1) memory[i] = 32'hBAD0BAD0;
        apply_reset;
        expect_read(1, 0); expect_read(2, 0); expect_read(3, 0);
        for (i = 0; i < 8; i = i + 1) expect_read(8 + i, 0);

        // ORIGINAL SCALAR REGRESSION TESTS
        // Manually encoded (7 + 3) * 2. R4 must hold 20.
        put_word(0, 32'h10000000); put_word(1, 32'd7);
        put_word(2, 32'h12000000); put_word(3, 32'd3);
        put_word(4, 32'h24080000); put_word(5, 32'h16000000);
        put_word(6, 32'd2); put_word(7, 32'h48980000); put_word(8, 0);
        launch(9);
        expect_read(1, 1);
        put_word(5, 32'hF0000000); // rejected during execution
        bus_write(2, 1); bus_write(0, 1);
        wait_stop(2);
        expect_read(12, 20); expect_read(2, 9);
        repeat (3) @(negedge clk);
        expect_read(1, 2);
        bus_write(0, 0); expect_read(1, 2);
        bus_write(0, 1); wait_stop(2); expect_read(12, 20);

        arithmetic_test(2, 32'hFFFFFFFF, 1, 0);
        arithmetic_test(3, 0, 1, 32'hFFFFFFFF);
        arithmetic_test(4, 32'hFFFFFFFF, 2, 32'hFFFFFFFE);
        arithmetic_test(4, 32'h80000000, 2, 0);
        arithmetic_test(2, 32'h20000000, 0, 32'h20000000);
        arithmetic_test(3, 17, 5, 12);

        put_word(0, 32'h1E000000); put_word(1, 32'hDEADBEEF);
        put_word(2, 0); launch(3); wait_stop(2); expect_read(15, 32'hDEADBEEF);
        put_word(0, 0); launch(1); wait_stop(2);
        for (i = 0; i < 8; i = i + 1) expect_read(8 + i, 0);

        put_word(0, 32'hF0000000); launch(1); wait_stop(4);
        expect_read(1, 4);
        put_word(0, 32'h10000000); launch(1); wait_stop(4);
        put_word(0, 32'h20000000); launch(1); wait_stop(4);
        launch(0); wait_stop(4); launch(513); wait_stop(4);
        launch(32'hFFFFFFFF); wait_stop(4);
        put_word(0, 0); launch(1); wait_stop(2);

        for (i = 0; i < 511; i = i + 1) put_word(i, 32'h20000000);
        put_word(511, 0); launch(512); wait_stop(2);
        put_word(511, 32'h20000000); launch(512); wait_stop(4);
        put_word(511, 32'h10000000); launch(512); wait_stop(4);

        launch(512);
        wait (dut.scalar.state == 2'd1);
        apply_reset;
        expect_read(1, 0); expect_read(2, 0); expect_read(3, 0);
        for (i = 0; i < 8; i = i + 1) expect_read(8 + i, 0);
        arithmetic_test(2, 7, 3, 10);
        expect_read(0, 0); expect_read(3, 0); expect_read(512, 0);
        @(negedge clk); read = 0;
        #1; check(readdata, 0);
        check(command_cycles, 0); check(reads, 0); check(writes, 0);
        $display("Completed original scalar regression checks (%0d errors so far)", errors);

        // NEW MEMORY INSTRUCTION TESTS
        // Basic STORE/LOAD, forced backpressure, busy configuration writes.
        bus_write(3, BASE); expect_read(3, BASE);
        put_word(0, 32'h10000000); put_word(1, 32'h1234ABCD);
        put_word(2, 32'h60000003); // STORE R0, slot 3
        put_word(3, 32'h52000003); // LOAD R1, slot 3
        put_word(4, 0);
        force_stall = 1;
        read_before = reads; write_before = writes; stalls_before = stall_cycles;
        launch(5);
        wait (avm_write === 1'b1);
        expect_read(1, 1);
        bus_write(3, BASE_HIGH); expect_read(3, BASE);
        bus_write(2, 1); expect_read(2, 5);
        bus_write(0, 1);
        check(writes, write_before); check(reads, read_before);
        expect_read(9, 0); // LOAD has not executed
        @(negedge clk); force_stall = 0;
        wait_stop(2);
        expect_read(8, 32'h1234ABCD); expect_read(9, 32'h1234ABCD);
        check(memory[3], 32'h1234ABCD);
        check(reads-read_before, 1); check(writes-write_before, 1);
        check(stall_cycles > stalls_before, 1);
        $display("Completed basic LOAD/STORE and busy-write checks");

        // Multiple live slots, reload over a clobbered register, arithmetic.
        // 7 + 3 = 10; 10 * 7 = 70. A second store overwrites slot 1.
        put_word(0, 32'h10000000); put_word(1, 7);
        put_word(2, 32'h12000000); put_word(3, 3);
        put_word(4, 32'h60000000); // STORE R0, slot 0
        put_word(5, 32'h62000001); // STORE R1, slot 1
        put_word(6, 32'h10000000); put_word(7, 32'hFFFFFFFF);
        put_word(8, 32'h54000000); // LOAD R2, slot 0
        put_word(9, 32'h56000001); // LOAD R3, slot 1
        put_word(10, {4'h2,3'd4,3'd2,3'd3,19'd0});
        put_word(11, {4'h4,3'd5,3'd4,3'd2,19'd0});
        put_word(12, 32'h6A000001); // STORE R5, slot 1
        put_word(13, 32'h50000001); // LOAD R0, slot 1
        put_word(14, 0);
        read_before = reads; write_before = writes;
        launch(15); wait_stop(2);
        expect_read(8, 70); expect_read(9, 3); expect_read(10, 7);
        expect_read(11, 3); expect_read(12, 10); expect_read(13, 70);
        check(memory[0], 7); check(memory[1], 70);
        check(reads-read_before, 3); check(writes-write_before, 3);
        $display("Completed multiple slots, clobber, arithmetic and overwrite checks");

        // Both valid base endpoints and both valid slot endpoints.
        boundary_test(BASE_LOW, 25'd0, 32'hFEDC9876);
        boundary_test(BASE_HIGH, 25'd511, 32'h89ABCDEF);
        check(memory[512], 32'hFEDC9876);
        check(memory[1535], 32'h89ABCDEF); // address 0x07FFFFFC
        $display("Completed valid SDRAM and slot boundary checks");

        // Reject both LOAD and STORE without any host request.
        invalid_memory_test(0, 32'h50000000);
        invalid_memory_test(0, 32'h60000000);
        invalid_memory_test(BASE+2, 32'h50000000);
        invalid_memory_test(BASE+2, 32'h60000000);
        invalid_memory_test(32'h03FFFFFC, 32'h50000000);
        invalid_memory_test(32'h07FFF804, 32'h60000000);
        invalid_memory_test(32'h08000000, 32'h50000000);
        invalid_memory_test(32'hFFFFFFFC, 32'h60000000);
        invalid_memory_test(BASE, 32'h50000200); // slot 512
        invalid_memory_test(BASE, 32'h60000200);
        invalid_memory_test(BASE, 32'h51000000); // slot bit 24 set
        invalid_memory_test(BASE, 32'h61FFFFFF); // all 25 slot bits set
        $display("Completed invalid base and slot checks");

        // Missing HALT after a valid memory instruction: executes the
        // instruction, then must report ERROR at the program limit.
        bus_write(3, BASE);
        put_word(0, 32'h52000000); read_before = reads;
        launch(1); wait_stop(4); check(reads-read_before, 1);
        expect_read(9, 7);

        // A memory instruction in word 511 must not wrap the PC to zero.
        for (i = 0; i < 511; i = i + 1) put_word(i, 32'h20000000);
        put_word(511, 32'h52000000); read_before = reads;
        launch(512); wait_stop(4); check(reads-read_before, 1);
        expect_read(9, 7);

        // Reset during a stalled STORE: no command accepted, no memory change.
        bus_write(3, BASE);
        put_word(0, 32'h10000000); put_word(1, 32'hCAFEBABE);
        put_word(2, 32'h60000003); put_word(3, 0);
        force_stall = 1; write_before = writes;
        launch(4); wait (avm_write === 1'b1);
        repeat (3) @(negedge clk);
        apply_reset; force_stall = 0;
        check(writes, write_before); check(memory[3], 32'h1234ABCD);
        expect_read(1, 0); expect_read(2, 0); expect_read(3, 0);
        check(avm_read, 0); check(avm_write, 0);

        // Reset during an accepted LOAD awaiting a delayed response.
        bus_write(3, BASE); response_delay = 30;
        put_word(0, 32'h5E000003); put_word(1, 0);
        read_before = reads;
        launch(2); wait (pending_read === 1'b1);
        apply_reset;
        check(reads-read_before, 1);
        expect_read(1, 0); expect_read(2, 0); expect_read(3, 0);
        expect_read(15, 0);
        repeat (35) @(negedge clk);
        check(avm_readdatavalid, 0); expect_read(15, 0);
        // Fresh requests work after coordinated reset; memory was preserved.
        response_delay = 0;
        bus_write(3, BASE); put_word(0, 32'h5E000003); put_word(1, 0);
        launch(2); wait_stop(2); expect_read(15, 32'h1234ABCD);
        arithmetic_test(2, 7, 3, 10);
        $display("Completed PC boundary and coordinated reset checks");

        if (errors == 0) begin
            $display("PASS: controller_unit_tb, %0d checks", checks);
            $display("Avalon accepted totals: %0d reads, %0d writes (includes reset-aborted read)", reads, writes);
            $finish;
        end else $fatal(1, "FAIL: %0d errors in %0d checks", errors, checks);
    end
endmodule

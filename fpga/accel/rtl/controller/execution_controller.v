// ISA: 0 HALT, 1 LOAD_IMM (next word), 2 ADD, 3 SUB, 4 MUL, 5 LOAD rd, slot; 6 STORE rs, slot.
// Arithmetic fields: opcode[31:28], rd[27:25], ra[24:22], rb[21:19].
// Memory fields: opcode[31:28], register[27:25], slot[24:0].

module execution_controller (
    input wire clk,
    input wire reset,                  // synchronous, active high
    input wire start,                  // accepted only when idle
    input wire [31:0] program_words,
    input wire [31:0] spill_base,
    output reg busy,
    output reg done,
    output reg error,
    output wire fetch_enable,
    output wire [8:0] fetch_addr,
    input wire [31:0] fetch_data,
    input wire [2:0] reg_read_addr,
    output wire [31:0] reg_read_data,

    // Request/result interface to the separate scalar engine.
    output wire scalar_start,
    output reg [31:0] scalar_a,
    output reg [31:0] scalar_b,
    output reg [1:0] scalar_op,
    input wire scalar_busy,
    input wire [31:0] scalar_result,
    input wire scalar_result_valid,

    // Request/result interface to the blocking memory access unit.
    output wire mem_start,
    output reg mem_is_write,
    output reg [31:0] mem_address,
    output reg [31:0] mem_writedata,
    input wire mem_busy,
    input wire mem_done,
    input wire [31:0] mem_readdata
);
    localparam IDLE = 4'd0, FETCH_REQUEST = 4'd1, FETCH_CAPTURE = 4'd2,
               DECODE = 4'd3, IMM_REQUEST = 4'd4, IMM_CAPTURE = 4'd5,
               ARITH_ISSUE = 4'd6, ARITH_WAIT = 4'd7, WRITEBACK = 4'd8,
               MEM_ISSUE = 4'd9, MEM_WAIT = 4'd10;

    // Entire 512-word (2048-byte) spill buffer must fit in SDRAM.
    localparam [31:0] SDRAM_BASE = 32'h04000000;
    localparam [31:0] SPILL_BASE_MAX = 32'h07FFF800;

    reg [3:0] state;
    reg [9:0] pc;
    reg [9:0] limit_words;
    reg [31:0] instruction;
    reg [31:0] registers [0:7];
    reg [2:0] destination;
    reg [31:0] pending_result;
    integer i;

    wire spill_base_valid = (spill_base[1:0] == 2'b00) &&
                            (spill_base >= SDRAM_BASE) &&
                            (spill_base <= SPILL_BASE_MAX);
    wire spill_slot_valid = (instruction[24:9] == 16'b0);

    assign fetch_addr = pc[8:0];
    assign fetch_enable = !reset && (pc < limit_words) &&
                         ((state == FETCH_REQUEST) || (state == IMM_REQUEST));
    assign reg_read_data = registers[reg_read_addr];

    assign scalar_start = !reset && (state == ARITH_ISSUE) && !scalar_busy;
    assign mem_start = !reset && (state == MEM_ISSUE) && !mem_busy;

    always @(posedge clk) begin
        if (reset) begin
            state <= IDLE;
            pc <= 0; limit_words <= 0; instruction <= 0;
            destination <= 0; scalar_a <= 0; scalar_b <= 0;
            scalar_op <= 0; pending_result <= 0;
            mem_is_write <= 0; mem_address <= 0; mem_writedata <= 0;
            busy <= 0; done <= 0; error <= 0;
            for (i = 0; i < 8; i = i + 1) registers[i] <= 0;
        end else begin
            case (state)
                IDLE: begin
                    if (start) begin
                        pc <= 0; done <= 0; error <= 0;
                        for (i = 0; i < 8; i = i + 1) registers[i] <= 0;
                        if ((program_words == 0) || (program_words > 512)) begin
                            busy <= 0; error <= 1;
                        end else begin
                            limit_words <= program_words[9:0];
                            busy <= 1; state <= FETCH_REQUEST;
                        end
                    end
                end
                FETCH_REQUEST: begin
                    if (pc >= limit_words) begin
                        busy <= 0; error <= 1; state <= IDLE;
                    end else begin
                        state <= FETCH_CAPTURE;
                    end
                end
                FETCH_CAPTURE: begin
                    instruction <= fetch_data;
                    state <= DECODE;
                end
                DECODE: begin
                    case (instruction[31:28])
                        4'h0: begin
                            busy <= 0; done <= 1; state <= IDLE;
                        end
                        4'h1: begin
                            destination <= instruction[27:25];
                            pc <= pc + 10'd1;
                            state <= IMM_REQUEST;
                        end
                        4'h2, 4'h3, 4'h4: begin
                            destination <= instruction[27:25];
                            scalar_a <= registers[instruction[24:22]];
                            scalar_b <= registers[instruction[21:19]];
                            case (instruction[31:28])
                                4'h2: scalar_op <= 2'b00;
                                4'h3: scalar_op <= 2'b01;
                                4'h4: scalar_op <= 2'b10;
                            endcase
                            state <= ARITH_ISSUE;
                        end
                        4'h5, 4'h6: begin
                            if (!spill_base_valid || !spill_slot_valid) begin
                                busy <= 0; error <= 1; state <= IDLE;
                            end else begin
                                mem_is_write <= (instruction[31:28] == 4'h6);
                                destination <= instruction[27:25];
                                mem_address <= spill_base +
                                               {21'b0, instruction[8:0], 2'b00};
                                mem_writedata <= registers[instruction[27:25]];
                                state <= MEM_ISSUE;
                            end
                        end
                        default: begin
                            busy <= 0; error <= 1; state <= IDLE;
                        end
                    endcase
                end
                IMM_REQUEST: begin
                    if (pc >= limit_words) begin
                        busy <= 0; error <= 1; state <= IDLE;
                    end else state <= IMM_CAPTURE;
                end
                IMM_CAPTURE: begin
                    pending_result <= fetch_data;
                    state <= WRITEBACK;
                end
                ARITH_ISSUE: begin
                    if (!scalar_busy) state <= ARITH_WAIT;
                end
                ARITH_WAIT: begin
                    if (scalar_result_valid) begin
                        pending_result <= scalar_result;
                        state <= WRITEBACK;
                    end
                end
                MEM_ISSUE: begin
                    if (!mem_busy) state <= MEM_WAIT;
                end
                MEM_WAIT: begin
                    if (mem_done) begin
                        if (mem_is_write) begin
                            // STORE has no register writeback.
                            pc <= pc + 10'd1;
                            state <= FETCH_REQUEST;
                        end else begin
                            pending_result <= mem_readdata;
                            state <= WRITEBACK;
                        end
                    end
                end
                WRITEBACK: begin
                    registers[destination] <= pending_result;
                    pc <= pc + 10'd1;
                    state <= FETCH_REQUEST;
                end
                default: begin
                    busy <= 0; done <= 0; error <= 1; state <= IDLE;
                end
            endcase
        end
    end
endmodule

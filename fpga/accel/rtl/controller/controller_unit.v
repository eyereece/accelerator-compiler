// top level module for the custom unit

module controller_unit (
    input wire clk,
    input wire reset,
    input wire [9:0] address,
    input wire read,
    input wire write,
    input wire [31:0] writedata,
    output reg [31:0] readdata,

    // MM host (external SDRAM access)
    output wire [31:0] avm_address,
    output wire avm_read,
    output wire avm_write,
    output wire [31:0] avm_writedata,
    output wire [3:0] avm_byteenable,
    input wire [31:0] avm_readdata,
    input wire avm_readdatavalid,
    input wire avm_waitrequest
);
    reg [31:0] program_words;
    reg [31:0] spill_base;
    wire busy, done, error;
    wire scalar_start, scalar_busy, scalar_result_valid;
    wire [31:0] scalar_a, scalar_b, scalar_result;
    wire [1:0] scalar_op;
    wire fetch_enable;
    wire [8:0] fetch_addr;
    wire [31:0] fetch_data, reg_read_data;
    wire mem_start, mem_is_write, mem_busy, mem_done;
    wire [31:0] mem_address, mem_writedata, mem_readdata;
    wire start = !reset && write && !busy &&
                 (address == 10'd0) && writedata[0];

    always @(posedge clk) begin
        if (reset) begin
            program_words <= 0;
            spill_base <= 0;
        end else if (write && !busy) begin
            case (address)
                10'd2: program_words <= writedata;
                10'd3: spill_base <= writedata;
                default: begin end
            endcase
        end
    end

    instruction_ram program_memory (
        .clk(clk), .reset_n(!reset), .busy(busy),
        .load_write(write && address[9]),
        .load_addr(address[8:0]), .load_data(writedata),
        .fetch_enable(fetch_enable), .fetch_addr(fetch_addr),
        .fetch_data(fetch_data)
    );

    execution_controller controller (
        .clk(clk), .reset(reset), .start(start), .program_words(program_words),
        .spill_base(spill_base),
        .busy(busy), .done(done), .error(error),
        .fetch_enable(fetch_enable), .fetch_addr(fetch_addr),
        .fetch_data(fetch_data), .reg_read_addr(address[2:0]),
        .reg_read_data(reg_read_data),
        .scalar_start(scalar_start), .scalar_a(scalar_a), .scalar_b(scalar_b),
        .scalar_op(scalar_op), .scalar_busy(scalar_busy),
        .scalar_result(scalar_result), .scalar_result_valid(scalar_result_valid),
        .mem_start(mem_start), .mem_is_write(mem_is_write),
        .mem_address(mem_address), .mem_writedata(mem_writedata),
        .mem_busy(mem_busy), .mem_done(mem_done), .mem_readdata(mem_readdata)
    );

    scalar_unit scalar (
        .clk(clk), .reset(reset), .start(scalar_start),
        .a_in(scalar_a), .b_in(scalar_b), .op(scalar_op),
        .busy(scalar_busy), .result(scalar_result),
        .result_valid(scalar_result_valid)
    );

    memory_access_unit memory_access (
        .clk(clk), .reset(reset), .start(mem_start),
        .is_write(mem_is_write), .addr_in(mem_address),
        .data_in(mem_writedata), .busy(mem_busy), .done(mem_done),
        .data_out(mem_readdata),
        .avm_address(avm_address), .avm_read(avm_read),
        .avm_write(avm_write), .avm_writedata(avm_writedata),
        .avm_byteenable(avm_byteenable), .avm_readdata(avm_readdata),
        .avm_readdatavalid(avm_readdatavalid),
        .avm_waitrequest(avm_waitrequest)
    );

    always @(*) begin
        readdata = 32'b0;
        if (read) begin
            case (address)
                10'd1: readdata = {29'b0, error, done, busy};
                10'd2: readdata = program_words;
                10'd3: readdata = spill_base;
                10'd8, 10'd9, 10'd10, 10'd11,
                10'd12, 10'd13, 10'd14, 10'd15: readdata = reg_read_data;
                default: readdata = 32'b0;
            endcase
        end
    end
endmodule

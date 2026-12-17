// connect the controller unit to external sdram through mm interconnect

module memory_access_unit (
    input wire clk,
    input wire reset,

    // Internal request/result interface
    input wire start,
    input wire is_write,
    input wire [31:0] addr_in,
    input wire [31:0] data_in,

    output wire busy,
    output wire done,
    output reg [31:0] data_out,

    // host interface
    output wire [31:0] avm_address,
    output wire avm_read,
    output wire avm_write,
    output wire [31:0] avm_writedata,
    output wire [3:0] avm_byteenable,

    input wire [31:0] avm_readdata,
    input wire avm_readdatavalid,
    input wire avm_waitrequest
);

    // state definitions
    localparam IDLE      = 2'd0,
               ISSUE     = 2'd1,
               READ_WAIT = 2'd2,
               COMPLETE  = 2'd3;

    reg [1:0] state;

    // Latched transaction information
    reg [31:0] pending_address;
    reg [31:0] pending_writedata;
    reg pending_is_write;

    // Internal handshake outputs
    assign busy = (state != IDLE);
    assign done = !reset && (state == COMPLETE);

    // avm outputs
    assign avm_address = pending_address;
    assign avm_writedata = pending_writedata;
    assign avm_byteenable = 4'b1111;

    assign avm_read = !reset &&
                      (state == ISSUE) &&
                      !pending_is_write;

    assign avm_write = !reset &&
                       (state == ISSUE) &&
                       pending_is_write;

    // FSM
    always @(posedge clk) begin
        if (reset) begin
            state <= IDLE;
            pending_address <= 32'b0;
            pending_writedata <= 32'b0;
            pending_is_write <= 1'b0;
            data_out <= 32'b0;
        end else begin
            case (state)

                IDLE: begin
                    if (start) begin
                        pending_address <= addr_in;
                        pending_writedata <= data_in;
                        pending_is_write <= is_write;

                        state <= ISSUE;
                    end
                end

                ISSUE: begin
                    if (!avm_waitrequest) begin
                        if (pending_is_write) begin
                            state <= COMPLETE;
                        end else begin
                            state <= READ_WAIT;
                        end
                    end
                end

                READ_WAIT: begin
                    if (avm_readdatavalid) begin
                        data_out <= avm_readdata;
                        state <= COMPLETE;
                    end
                end

                COMPLETE: begin
                    state <= IDLE;
                end

                default: begin
                    state <= IDLE;
                end

            endcase
        end
    end

endmodule
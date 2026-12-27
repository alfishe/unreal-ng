// T80pa (the core's Z80, VHDL) replaced by a bus driver: the testbench puts the address, the data and the strobes
// of each I/O cycle into the tb_* registers, the core sees them as the CPU's pins. Port list as in rtl/T80/T80pa.vhd
/* verilator lint_off UNUSEDSIGNAL */
module T80pa #(parameter Mode = 0)
(
	input         RESET_n,
	input         CLK,
	input         CEN_p,
	input         CEN_n,
	input         WAIT_n,
	input         INT_n,
	input         NMI_n,
	input         BUSRQ_n,
	output        M1_n,
	output        MREQ_n,
	output        IORQ_n,
	output        RD_n,
	output        WR_n,
	output        RFSH_n,
	output        HALT_n,
	output        BUSAK_n,
	input         OUT0,
	output [15:0] A,
	input   [7:0] DI,
	output  [7:0] DO,
	input         R800_mode,
	output [211:0] REG,
	input         DIRSet,
	input [211:0] DIR
);
	// The testbench writes the tb_* registers; the pins follow them at the next clock edge (an assign from a
	// variable written from C++ is not evaluated again)
	reg [15:0] tb_a     /*verilator public_flat_rw*/ = 16'hFFFF;
	reg  [7:0] tb_do    /*verilator public_flat_rw*/ = 8'hFF;
	reg        tb_iorq_n/*verilator public_flat_rw*/ = 1;
	reg        tb_wr_n  /*verilator public_flat_rw*/ = 1;
	reg        tb_rd_n  /*verilator public_flat_rw*/ = 1;

	reg [15:0] a_q = 16'hFFFF;
	reg  [7:0] do_q = 8'hFF;
	reg        iorq_n_q = 1, wr_n_q = 1, rd_n_q = 1;
	always @(posedge CLK) begin
		a_q      <= tb_a;
		do_q     <= tb_do;
		iorq_n_q <= tb_iorq_n;
		wr_n_q   <= tb_wr_n;
		rd_n_q   <= tb_rd_n;
	end

	assign A       = a_q;
	assign DO      = do_q;
	assign IORQ_n  = iorq_n_q;
	assign WR_n    = wr_n_q;
	assign RD_n    = rd_n_q;
	assign M1_n    = 1;
	assign MREQ_n  = 1;
	assign RFSH_n  = 1;
	assign HALT_n  = 1;
	assign BUSAK_n = 1;
	assign REG     = '0;
endmodule

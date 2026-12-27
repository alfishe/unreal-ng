// The PLL (a Quartus IP) and the TZX player (VHDL) for the port sweep. The PLL passes the 50 MHz input through as
// clk_sys: the sweep counts clock edges, not nanoseconds. The tape player never runs (no tape is loaded)
/* verilator lint_off UNUSEDSIGNAL */
/* verilator lint_off UNDRIVEN */
module pll
(
	input  refclk,
	input  rst,
	output outclk_0,
	output outclk_1,
	output locked
);
	assign outclk_0 = refclk;
	assign outclk_1 = refclk;
	assign locked   = 1;
endmodule

module tzxplayer #(parameter TZX_MS = 64000, NORMAL_PILOT_LEN = 2168, NORMAL_SYNC1_LEN = 667,
                   NORMAL_SYNC2_LEN = 735, NORMAL_ZERO_LEN = 855, NORMAL_ONE_LEN = 1710,
                   NORMAL_PILOT_PULSES = 4031)
(
	input         clk,
	input         clk_en,
	input         ce,
	input         restart_tape,
	input         restart_block,
	input         skip_block,
	output        new_block,
	input   [7:0] host_tap_in,
	output        tzx_req,
	input         tzx_ack,
	output        loop_start,
	output        loop_next,
	output        stop,
	output        stop48k,
	output        cass_read,
	input         cass_motor,
	output        info_blk,
	output        info_len_we,
	output [23:0] info_len,
	output        info_dat_we,
	output        info_txt_clr,
	output        info_txt_we,
	output  [7:0] info_byte
);
endmodule

// Altera primitives: the dual-port RAM of rtl/dpram.v (the core's ROM / VRAM blocks: no port write reads them) and
// the SDRAM clock output of rtl/sdram.sv
module altsyncram #(parameter wrcontrol_wraddress_reg_b = "", address_reg_b = "", indata_reg_b = "",
                    numwords_a = 1, numwords_b = 1, widthad_a = 1, widthad_b = 1, width_a = 8, width_b = 8,
                    width_byteena_a = 1, width_byteena_b = 1, init_file = "", clock_enable_input_a = "",
                    clock_enable_input_b = "", clock_enable_output_a = "", clock_enable_output_b = "",
                    intended_device_family = "", lpm_type = "", operation_mode = "", outdata_aclr_a = "",
                    outdata_aclr_b = "", outdata_reg_a = "", outdata_reg_b = "", power_up_uninitialized = "",
                    read_during_write_mode_mixed_ports = "", read_during_write_mode_port_a = "",
                    read_during_write_mode_port_b = "", byte_size = 8, ram_block_type = "")
(
	input  [widthad_a-1:0] address_a,
	input  [widthad_b-1:0] address_b,
	input                  clock0,
	input                  clock1,
	input    [width_a-1:0] data_a,
	input    [width_b-1:0] data_b,
	input                  wren_a,
	input                  wren_b,
	output   [width_a-1:0] q_a,
	output   [width_b-1:0] q_b,
	input                  aclr0,
	input                  aclr1,
	input                  addressstall_a,
	input                  addressstall_b,
	input  [width_byteena_a-1:0] byteena_a,
	input  [width_byteena_b-1:0] byteena_b,
	input                  clocken0,
	input                  clocken1,
	input                  clocken2,
	input                  clocken3,
	output           [2:0] eccstatus,
	input                  rden_a,
	input                  rden_b
);
endmodule

module altddio_out #(parameter extend_oe_disable = "", intended_device_family = "", invert_output = "",
                     lpm_hint = "", lpm_type = "", oe_reg = "", power_up_high = "", width = 1)
(
	input  [width-1:0] datain_h,
	input  [width-1:0] datain_l,
	input              outclock,
	output [width-1:0] dataout,
	input              aclr,
	input              aset,
	input              oe,
	input              outclocken,
	input              sclr,
	input              sset
);
endmodule

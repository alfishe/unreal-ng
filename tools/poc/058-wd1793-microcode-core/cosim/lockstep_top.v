// The FD1793 / 1818VG93 RTL at its pins, with its registers brought out for the comparison (POC 058, lockstep.cpp).
// The RTL itself is not in this repository: https://github.com/demyanenko-d/FD1793_1818VG93
module lockstep_top (
    input  wire sysclk, clk, mr_n, cs_n, re_n, we_n,
    input  wire [1:0] a,
    input  wire [7:0] dal_in,
    input  wire rclk, rawread_n, ready, tr00_n, ip_n, wprt_n, wf_n, hlt, test_n, dden_n,
    // pins
    output wire drq, intrq, step, dirc, early, late, hld, tg43, wg, wd, rg, vfoe,
    // what the host would read now
    output wire [7:0] status_seen, track_seen, sector_seen, data_seen,
    // registers
    output wire word_ends, second_half, read_mode, rclk_word, write_window,
    output wire [7:0] pc, cmd, track, sector, data, shift, cnt1, bus_in, step_count,
    output wire [3:0] cnt2, capture, enable,
    output wire [2:0] bit_count,
    output wire [1:0] id_bits,
    output wire [15:0] crc,
    output wire [16:0] window,
    output wire [4:0] flags,
    output wire [5:0] precompensation,
    output wire [1:0] latches,            // a flux transition in the last (1) and in this (0) half period of RCLK
    output wire [31:0] bits
);
    wire [7:0] dal;
    assign dal = (!cs_n && !re_n) ? 8'bz : dal_in;
    wire pin33;
    assign pin33 = wf_n ? 1'bz : 1'b0;
    pullup (pin33);
    wire drq_pin, intrq_pin;
    pullup (drq_pin);
    pullup (intrq_pin);

    vg93_top u (.SYSCLK(sysclk), .CLK(clk), .MR_n(mr_n), .CS_n(cs_n), .RE_n(re_n), .WE_n(we_n), .A(a), .DAL(dal),
        .DRQ(drq_pin), .INTRQ(intrq_pin), .STEP(step), .DIRC(dirc), .EARLY(early), .LATE(late), .HLD(hld), .TG43(tg43),
        .WG(wg), .WD(wd), .RG(rg), .RCLK(rclk), .RAWREAD_n(rawread_n), .READY(ready), .TR00_n(tr00_n), .IP_n(ip_n),
        .WPRT_n(wprt_n), .WF_n_VFOE_n(pin33), .HLT(hlt), .TEST_n(test_n), .DDEN_n(dden_n));

    assign drq = u.drq;
    assign intrq = u.intrq;
    assign vfoe = u.vfoe_seen;
    assign status_seen = u.status_byte;
    assign track_seen = u.track_seen;
    assign sector_seen = u.sector_seen;
    assign data_seen = u.data_seen;
    assign word_ends = u.word_ends;
    assign second_half = u.second_half;
    assign read_mode = u.timing.read_words && u.read_request;
    assign rclk_word = u.timing.word_ends_rclk;
    assign write_window = u.timing.write_window;
    assign pc = u.pc;
    assign cmd = u.cmd_reg;
    assign track = u.task_regs.track;
    assign sector = u.task_regs.sector;
    assign data = u.data_channel.data;
    assign shift = u.data_channel.data_shift;
    assign cnt1 = u.counters.cnt1;
    assign cnt2 = u.counters.cnt2;
    assign bus_in = u.dal_in;
    assign step_count = u.drive.step_count;
    assign capture = {u.host_bus.data_capture, u.host_bus.sec_capture, u.host_bus.trk_capture, u.host_bus.cmd_capture};
    assign enable = {u.wr_data_en, u.wr_sec_en, u.wr_trk_en, u.wr_cmd_en};
    assign bit_count = u.counters.bit_count;
    assign id_bits = {u.counters.id_bit1, u.counters.id_bit0};
    assign crc = u.crc.crc;
    assign window = u.read_path.am_window;
    assign flags = u.status.flags;
    assign precompensation = {u.write_path.mfm_early, u.write_path.mfm_late, u.write_path.fm_early, u.write_path.fm_late};
    assign latches = u.rclk_q ? {u.read_path.raw_lat0, u.read_path.raw_lat1} : {u.read_path.raw_lat1, u.read_path.raw_lat0};
    assign bits = {
        u.sequencer.wf_s,             // 31
        u.drive.tg43_off,             // 30
        u.read_path.rg,               // 29
        u.read_path.vfoe,             // 28
        u.counters.inc_run,           // 27
        u.write_path.cell_half2,      // 26
        u.write_path.pre_wg,          // 25
        u.write_path.no_write_d,      // 24
        u.write_path.mfm_clock_drop,  // 23
        u.read_path.clock_cell,       // 22
        u.read_path.preamble,         // 21
        u.read_path.mark_flop_n,      // 20
        u.read_path.rd_data,          // 19
        u.drive.step_tick_skip,       // 18
        u.drive.hld,                  // 17
        u.drive.hlt,                  // 16
        u.drive.ip_sample_d,          // 15
        u.drive.ip_sample,            // 14
        u.drive.ip,                   // 13
        u.drive.tr00,                 // 12
        u.drive.ready,                // 11
        u.status.type1_d,             // 10
        u.task_regs.inc_carry,        // 9
        u.task_regs.cmp_differ,       // 8
        u.task_regs.cmp_greater,      // 7
        u.task_regs.cmp_en_d,         // 6
        u.data_channel.lost,          // 5
        u.data_channel.write_ready,   // 4
        u.data_channel.read_pend,     // 3
        u.dirc,                       // 2
        u.mfm,                        // 1
        u.mr_s};                      // 0
endmodule

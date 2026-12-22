`timescale 1ps/1ps
// F2-A bench: the private part of FAST (mcpscope/fpga/fast/fst_part.v) + the output of the common part unchanged (mcpscope/fpga/mcb_out.v:
// FIFO, lines, frame flag, PE0 clock through IODELAY) — the frame on the bus is captured on the falling edge of PE0, as the processor takes it
// (S1 A8.1). Clocks: FCLK = MSPS/2 MHz; PCLK = FCLK/4, SCLK = FCLK/8 with a common edge (like CLKDIV after DHCEN in mcb_base);
// output clock m3s = FCLK/3 (own phase). Words and word count — as in mcb_word: w128 and wcnt change on one SCLK edge.
// Input: words.hex (one word per line, byte 0 — the low one), cmd.txt (commands below); +MSPS=950, +WBASE=<decimal: wcnt of word 0>.
// Commands: W aaaa dd — register write (wr pulse in one SCLK cycle); R aaaa — read (ra and rd_stb in one cycle, the byte —
// after 4 cycles); T n — wait n SCLK cycles; S — wait for "series ready" (0x0610 bit 1, internal state); U — wait for the start and
// the end of the upload (node free, output FIFO empty, 64 more cycles); M n — wait for n bytes of the current frame on the bus; P v — PE1 = v; E — end.
// Output: out.txt — W <wcnt> aaaa dd | R <wcnt> aaaa vv | P <wcnt> v | U <wcnt> | F <wcnt> | VF <SCLK cycle> | VB <SCLK cycle>; bus.txt — frame bytes
// on the bus (with PE2 = 1, on the falling edge of PE0), "E" — falling edge of the frame flag PE3 with PE1 = 1, "P0" — falling edge of PE1.
module tb;
    integer MSPS = 950; reg [47:0] WBASE = 48'd0;
    integer HALF;
    reg fclk = 0; reg [2:0] c = 0; reg m3s = 0;
    initial begin
        if (!$value$plusargs("MSPS=%d", MSPS)) MSPS = 950;
        if (!$value$plusargs("WBASE=%d", WBASE)) WBASE = 48'd0;
        HALF = 1000000 / MSPS;              // FCLK half-period, ps: FCLK = MSPS/2 MHz
    end
    always #(HALF) fclk = ~fclk;
    always #(3 * HALF) m3s = ~m3s;
    always @(posedge fclk) c <= c + 1'b1;
    wire pclk = ~c[1], sclk = ~c[2];
    // ---- words
    reg [127:0] words [0:1048575]; integer nw = 0, wi = 0;
    reg [127:0] w128 = 0; reg [47:0] wcnt = 0; reg wrun = 0; reg w8 = 0;
    integer sclk_n = 0;
    always @(posedge sclk) begin
        sclk_n <= sclk_n + 1;
        if (wrun) begin
            if (wi >= nw) begin $display("ERROR: out of words"); $finish; end
            w128 <= words[wi]; wcnt <= WBASE + wi; wi <= wi + 1;
        end
        if (wrun && wi > 1 && f.wc !== wcnt) begin $display("ERROR: wc of the private part %0d != wcnt %0d", f.wc, wcnt); $finish; end
    end
    // own count of the private part (fst_part.wc) — from the same cycle as the bench wcnt (in the design both start at load): after the edge of the first word
    always @(posedge sclk) if (wrun && wi == 0) #1 f.wc = WBASE;
    // ---- register bus, PE1
    reg wr = 0; reg [15:0] wa = 0, ra = 0; reg [7:0] wd = 0; reg rd_stb = 0; reg pe1 = 0;
    wire [7:0] rq_p, rq_o; wire frm_we, frm_end; wire [7:0] frm_din;
    fst_part #(.DEPTH(3072), .AW(12)) f(.sclk(sclk), .pclk(pclk), .w128(w128), .w8(w8), .wr(wr), .wa(wa), .wd(wd),
        .ra(ra), .rd_stb(rd_stb), .rq(rq_p), .pe1(pe1), .frm_we(frm_we), .frm_din(frm_din), .frm_end(frm_end));
    wire [7:0] pe_q; wire hs_q, vs_q, pe0_o, out_en;
    mcb_out #(.FRM(1), .PCK_DLY(60)) o(.pclk(pclk), .sclk(sclk), .m3s(m3s), .r0(64'd0), .wcnt(wcnt), .frm_we(frm_we),
        .frm_din(frm_din), .frm_end(frm_end), .pe1(pe1), .wr(wr), .wa(wa), .wd(wd), .ra(ra), .rd_cap(1'b0), .rq(rq_o),
        .bus_rd(8'h00), .osc_rq(8'h00), .sel_a(1'b1), .ph_g(4'd0), .pk_dyn(1'b0), .pk_dir(1'b0), .pk_val(1'b0),
        .pe_q(pe_q), .hs_q(hs_q), .vs_q(vs_q), .pe0_o(pe0_o), .out_en(out_en));
    // ---- bus capture
    // VB — the first byte of a frame (after "E" or a falling edge of PE1): the frame flag PE3 rises already with the rise of PE1 (mcb_fifo), so
    // the bench measures the pause between frames (A8.2) from the falling edge of the frame flag (VF) to the first byte of the next frame (VB)
    integer fo, fb, nbytes = 0; reg nb1 = 1'b1;
    always @(negedge pe0_o) if (pe1 === 1'b1 && hs_q === 1'b1) begin
        $fdisplay(fb, "%02x", pe_q); nbytes = nbytes + 1;
        if (nb1) $fdisplay(fo, "VB %0d", sclk_n); nb1 = 1'b0;
    end
    always @(negedge vs_q) if (pe1 === 1'b1) begin $fdisplay(fb, "E"); $fdisplay(fo, "VF %0d", sclk_n); nb1 = 1'b1; end
    always @(negedge pe1) nb1 = 1'b1;
    // F — a segment upload has finished (up_done pulse of the private part; the reference takes the 0x0601 re-arm from it)
    always @(posedge sclk) if (f.frm.up_done) $fdisplay(fo, "F %0d", wcnt);
    // ---- commands
    integer fc, r, n, k; reg [47:0] kt; reg [8*4-1:0] op; reg [15:0] a; reg [7:0] v;
    initial begin
        $readmemh("words.hex", words);
        while (words[nw] !== 128'bx && nw < 1048575) nw = nw + 1;
        fo = $fopen("out.txt", "w"); fb = $fopen("bus.txt", "w");
        fc = $fopen("cmd.txt", "r");
        repeat (4) @(posedge sclk);
        wrun = 1;
        repeat (40) @(posedge sclk);
        while (!$feof(fc)) begin
            r = $fscanf(fc, "%s", op);
            if (r != 1) begin end
            else if (op == "W") begin
                r = $fscanf(fc, "%h %h", a, v);
                @(posedge sclk); wa <= a; wd <= v; wr <= 1'b1;
                @(posedge sclk); wr <= 1'b0; $fdisplay(fo, "W %0d %04x %02x", wcnt, a, v);
            end else if (op == "R") begin
                r = $fscanf(fc, "%h", a);
                @(posedge sclk); ra <= a; rd_stb <= 1'b1;
                @(posedge sclk); rd_stb <= 1'b0; kt = wcnt;
                repeat (4) @(posedge sclk);
                $fdisplay(fo, "R %0d %04x %02x", kt, a, rq_p | rq_o);
            end else if (op == "T") begin
                r = $fscanf(fc, "%d", n); repeat (n) @(posedge sclk);
            end else if (op == "S") begin
                repeat (4) @(posedge sclk);          // arming clears "series ready" 2 cycles after the write
                n = 0; while (!f.ring.done && n < 2000000) begin @(posedge sclk); n = n + 1; end
                if (n >= 2000000) begin $display("ERROR: series not ready"); $fdisplay(fo, "TIMEOUT S"); end
            end else if (op == "U") begin
                // the frame may not have started yet (pause between frames A8.2): first wait for the upload start, then for its end
                n = 0; while (!f.frm.busy && n < 1000000) begin @(posedge sclk); n = n + 1; end
                if (n >= 1000000) begin $display("ERROR: upload did not start"); $fdisplay(fo, "TIMEOUT U0"); end
                n = 0;
                while ((f.frm.busy || !f.frm.o_end || o.ff.ne || o.ff.c[0]) && n < 4000000) begin @(posedge sclk); n = n + 1; end
                repeat (64) @(posedge sclk);
                if (n >= 4000000) begin $display("ERROR: upload did not finish"); $fdisplay(fo, "TIMEOUT U"); end
                $fdisplay(fo, "U %0d", wcnt);
            end else if (op == "M") begin
                r = $fscanf(fc, "%d", n); k = nbytes;
                while (nbytes - k < n) @(posedge sclk);
            end else if (op == "P") begin
                r = $fscanf(fc, "%d", n);
                @(posedge sclk); pe1 <= n[0];
                if (!n[0]) $fdisplay(fb, "P0");
                $fdisplay(fo, "P %0d %0d", wcnt, n);
            end else if (op == "E") begin
                $fdisplay(fo, "END %0d", wcnt); $fclose(fo); $fclose(fb); $finish;
            end
        end
        $display("ERROR: no E command"); $finish;
    end
endmodule

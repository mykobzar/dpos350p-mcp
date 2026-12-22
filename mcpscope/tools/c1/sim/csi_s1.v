`timescale 1ps/1ps
// Model of the CPU's CSI controller (C1-A, item 2): a byte is taken on the falling edge of PE0 (data clock from the FPGA),
// line flag — PE2 = 1, frame flag — PE3 = 1 (active level 1); reception only while PE1 = 1.
// Checks: line length = LINE (6 144 bytes); gap between lines ≥ GAP streaming clocks (32); lines per
// frame — counted and handed to the bench; bytes are written to a file (one per line, hex) if fd ≠ 0.
module csi_s1 #(parameter integer LINE = 6144, parameter integer GAP = 32)(
    input        en,           // PE1
    input        pclk,         // PE0
    input        hs,           // PE2
    input        vs,           // PE3
    input  [7:0] d
);
    integer fd = 0;
    integer nb = 0, lines = 0, frames = 0, gap = 0, errs = 0, last_frame_lines = 0, total = 0;
    reg phs = 0, pvs = 0, in_line = 0;
    always @(negedge pclk) if (en === 1'b1) begin
        if (hs === 1'b1) begin
            if (!in_line && lines > 0 && gap < GAP) begin
                errs = errs + 1; $display("CSI: gap between lines %0d clocks < %0d", gap, GAP);
            end
            in_line = 1; nb = nb + 1; total = total + 1;
            if (fd != 0) $fdisplay(fd, "%h", d);
        end else begin
            if (in_line) begin
                in_line = 0; lines = lines + 1; gap = 0;
                if (nb != LINE) begin errs = errs + 1; $display("CSI: line of %0d bytes, expected %0d", nb, LINE); end
                nb = 0;
            end
            gap = gap + 1;
        end
        if (pvs === 1'b1 && vs === 1'b0) begin frames = frames + 1; last_frame_lines = lines; lines = 0; end
        if (hs !== 1'b0 && hs !== 1'b1 || vs !== 1'b0 && vs !== 1'b1) begin
            errs = errs + 1; $display("CSI: undefined level of the line or frame flag");
        end
        pvs = vs;
    end
    task reset; begin nb = 0; lines = 0; frames = 0; gap = 0; errs = 0; last_frame_lines = 0; total = 0; in_line = 0; pvs = 0; end endtask
endmodule

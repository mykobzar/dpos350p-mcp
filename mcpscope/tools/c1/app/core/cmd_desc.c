/* P-10 Z1: command descriptions for GET_CAPS — see cmd_desc.h. Layouts are taken from the code (series.c arm/stat_out/sread/table,
 * series_stream.c series_stream_open, c1_cmds.c TB_SET, fpga_cmds.c c1_tb_set/c1_tb_get), meaning — Ch-036, Ch-037. */
#include "hw.h"
#include "cmd_desc.h"
#include "series.h"
#include "trig_fast.h"

#define C_TB_SET 0x0110
#define C_TB_GET 0x0111
#define F(n, t) "{\"name\":\"" n "\",\"type\":\"" t "\"}"
#define FD(n, t, d) "{\"name\":\"" n "\",\"type\":\"" t "\",\"doc\":\"" d "\"}"
#define K(n, t) "{\"name\":\"" n "\",\"type\":\"" t "\",\"const\":0}"

#define TB_VERDICT "{\"name\":\"verdict\",\"type\":\"u8\",\"enum\":[\"ok\",\"no_count\",\"no_start\",\"lost\",\"safe_95mhz\",\"unknown\",\"unsteady\"]}"
static const char D_TB_SET[] =
	",\"doc\":\"ADC clock (MS5351M CLK0 = rate/10); waits until the clock runs (S1 A10); then receive delays (section 8) and "
	"per-place trigger thresholds (section 2); not while a series runs\",\"params\":["
	"{\"name\":\"rate_ksps\",\"type\":\"u32\",\"min\":800000,\"max\":1000000},"
	"{\"name\":\"chmode\",\"type\":\"u8\",\"const\":255},"
	K("decim_mode", "u8") ","
	"{\"name\":\"bits\",\"type\":\"u8\",\"values\":[0,8],\"default\":0},"
	K("reserved", "u8") ","
	"{\"name\":\"decim_n\",\"type\":\"u32\",\"min\":0,\"max\":1,\"default\":0,\"doc\":\"0 or 1: no decimation\"}],"
	"\"reply\":[" F("rate_ksps", "u32") "," FD("clk0_hz", "u32", "actual CLK0") "," TB_VERDICT ","
	FD("st0_0040", "u8", "0x0040 before") "," FD("st0_0041", "u8", "0x0041 before") "," FD("st_0040", "u8", "0x0040 after") ","
	FD("st_0041", "u8", "0x0041 after") "," F("back", "u8") "," FD("waited_ms", "u16", "0xFFFF = not steady") ","
	F("nacks", "u32") "," F("prev_ksps", "u32") "," F("first_ms", "u16") "," F("launches", "u8") "," F("drops", "u8") ","
	F("tries", "u8") "," F("rd_err", "u8") "," FD("last_id", "u64", "8 bytes of the last 0x0001 read") "]";
static const char D_TB_GET[] =
	",\"doc\":\"ADC clock as set by the last TB_SET and its wait\",\"params\":[],"
	"\"reply\":[" F("rate_ksps", "u32") "," F("clk0_hz", "u32") "," TB_VERDICT "," F("r0040", "u8") "," F("r0041", "u8") ","
	F("clk0_failed", "u8") "," F("nacks", "u32") "," FD("waited_ms", "u16", "0xFFFF = not steady") "," F("first_ms", "u16") ","
	F("st0_0040", "u8") "," F("st0_0041", "u8") "," F("st_0040", "u8") "," F("st_0041", "u8") "," F("launches", "u8") ","
	F("drops", "u8") "," F("tries", "u8") "," F("rd_err", "u8") "," F("back", "u8") ","
	"{\"name\":\"settled\",\"type\":\"u8\",\"enum\":[\"no_back\",\"not_steady\",\"steady\"]}," F("last_id", "u64") "]";

static const char D_ARM[] =
	",\"doc\":\"FAST series into CPU memory (Ch-036 2, Ch-037 4): the event register 0x0400 is set by event_mode, the trigger "
	"condition comes from TRIG_SET; lengths in channel samples, rounded up to input words; answers before the capture\",\"params\":["
	"{\"name\":\"n\",\"type\":\"u32\",\"min\":1,\"doc\":\"frames; ring: kept last frames; reply fit = the maximum\"},"
	"{\"name\":\"pre\",\"type\":\"u32\",\"default\":0,\"doc\":\"samples before the trigger\"},"
	"{\"name\":\"post\",\"type\":\"u32\",\"doc\":\"samples after the trigger\"},"
	"{\"name\":\"event_mode\",\"type\":\"u8\",\"values\":[1,2,4,5,9,10],\"default\":1,"
	"\"doc\":\"1 normal, 2 auto, 4 no trigger, 5 PC start (0x0438), 9 timer, 10 own generator\"},"
	"{\"name\":\"flags\",\"type\":\"u8\",\"min\":0,\"max\":3,\"default\":0,\"doc\":\"bit0 ring, bit1 per-frame measurements\"},"
	"{\"name\":\"frame_bits\",\"type\":\"u8\",\"values\":[0,8],\"default\":0,\"doc\":\"0 = as the design; 6, 4: E_UNSUPPORTED\"},"
	K("_r15", "u8") ","
	"{\"name\":\"auto_wait_us\",\"type\":\"u32\",\"default\":0,\"doc\":\"mode 2: 1..60000000; else 0\"},"
	"{\"name\":\"limit_ms\",\"type\":\"u32\",\"min\":0,\"max\":86400000,\"default\":0,\"doc\":\"0 = none\"},"
	"{\"name\":\"hold_words\",\"type\":\"u32\",\"default\":0,\"doc\":\"0x0430 hold-off, input words; 0 = off\"},"
	"{\"name\":\"period_words\",\"type\":\"u32\",\"default\":0,\"doc\":\"mode 9: timer period, input words; else 0\"},"
	"{\"name\":\"frame_pause_sclk\",\"type\":\"u32\",\"min\":32,\"max\":65535,\"optional\":true,"
	"\"doc\":\"0x0A30 pause between output frames, SCLK ticks; left out = 32 (S1-O4, Ch-037 9)\"}],"
	"\"reply\":[" F("id", "u32") "," F("pre", "u32") "," F("post", "u32") "," F("frame_samples", "u32") ","
	FD("fit", "u32", "frames that fit at these lengths") "," F("n", "u32") "," F("pre_words", "u16") "," F("post_words", "u16") ","
	F("lines", "u16") "," F("channels", "u8") "," F("frame_bits", "u8") "," F("frame_bytes", "u32") "," F("auto_wait_us", "u32") "," F("frame_pause_sclk", "u32") "]";

#define STAT_REPLY "\"reply\":[" F("id", "u32") "," \
	"{\"name\":\"state\",\"type\":\"u8\",\"enum\":[\"none\",\"armed\",\"running\",\"ready\",\"time_limit\",\"stopped\",\"error\"]}," \
	"{\"name\":\"stop_reason\",\"type\":\"u8\",\"enum\":[\"none\",\"count\",\"stop\",\"time_limit\",\"battery\",\"bus\",\"internal\"]}," \
	FD("flags", "u16", "bit0 ring, 1 measurements, 2 ring wrapped, 3 count unreliable, 4 time base broken (0x0041), 5 holds memory, 6 CSI ring by IRQ") "," \
	F("ready", "u32") "," F("accepted", "u32") "," F("missed_triggers", "u32") "," \
	FD("doubtful", "u32", "bit 4, 6, bad header, FIFO, number gaps (bit 3 separately)") "," F("bit3", "u32") "," F("bit4", "u32") "," \
	F("bit6", "u32") "," F("bad_header", "u32") "," F("gaps", "u32") "," F("csi_lost", "u32") "," F("elapsed_us", "u32") "," \
	FD("ts_first", "u64", "frame time stamp, input words, extended to 64 bits") "," F("ts_last", "u64") "," F("fifo_overflow", "u32") "," \
	F("vs_bufa_max_us", "u32") "," F("vs_gap_max_us", "u32") "," FD("fd_min_ticks", "u32", "VSYNC to frame done, CSI counter 12 MHz") "," \
	F("fd_max_ticks", "u32") "," F("rate_ksps", "u32") "," FD("irq_flags", "u32", "CSI_IRQ_* (fpga_csi.h)") "," \
	FD("lat_max_ticks", "u32", "12 MHz") "," F("cnt_used", "u32") "," F("itnl_zero", "u32") "," F("fd_n", "u32") "," \
	F("fd_zero", "u32") "," F("cnt_raw", "u32") "," F("fd_raw", "u32") "," F("misc_before", "u32") "," F("misc_after", "u32") "," \
	F("csi_en", "u32") "," F("frm_clk_cnt", "u32") "," FD("meas_missing", "u32", "frames without measurements") "," \
	F("meas_done", "u32") "," FD("fp_min_ticks", "u32", "frame done minus ITNL, 12 MHz") "," F("fp_max_ticks", "u32") "," \
	F("fp_n", "u32") "," \
	"{\"name\":\"ch1_vdiv_mV\",\"type\":\"u8\",\"index_of\":[20000,10000,5000,2000,1000,500,200,100,50,20,10,5],\"doc\":\"CH1 at SERIES_ARM (Ch-037 8)\"}," \
	F("ch1_probe", "u8") "," "{\"name\":\"ch1_coupling\",\"type\":\"u8\",\"enum\":[\"dc\",\"ac\"]}," \
	"{\"name\":\"ch1_bw_MHz\",\"type\":\"u8\",\"index_of\":[350,150,20]}," F("_ch1_mv16", "u16") "," F("ch1_duty", "u16") "," \
	F("ch1_settings_seq", "u32") "," FD("input_valid", "u8", "1 = snapshot taken (a series was armed)") "," F("_p173", "u8") "," \
	F("_p174", "u16") "]"
static const char D_STAT[] = ",\"doc\":\"series state and counters (Ch-036 3; bytes 96..159 - Ch-037 6a, 160..175 - Ch-037 8)\",\"params\":[]," STAT_REPLY;
static const char D_STOP[] =
	",\"doc\":\"stop the series (output off, design stopped); reply = SERIES_STAT\",\"params\":["
	"{\"name\":\"free\",\"type\":\"u8\",\"min\":0,\"max\":1,\"optional\":true,\"doc\":\"1 = free the memory (frames dropped); "
	"E_BUSY while a stream reads them\"}]," STAT_REPLY;
static const char D_READ[] =
	",\"doc\":\"stream frames of the series (Ch-036 4, 7; Wi-Fi: kind 5 + kind 0 blocks, Ch-037 5); memory stays until "
	"SERIES_STOP 1 or a new SERIES_ARM\",\"params\":["
	"{\"name\":\"stream\",\"type\":\"u8\",\"default\":1},"
	"{\"name\":\"transport\",\"type\":\"u8\",\"values\":[0,1,2],\"default\":2,\"doc\":\"1 Wi-Fi (0 = 1), 2 USB\"},"
	K("_r2", "u16") ","
	"{\"name\":\"first\",\"type\":\"u32\",\"default\":0,\"doc\":\"index in the series (ring: oldest kept = 0)\"},"
	"{\"name\":\"count\",\"type\":\"u32\",\"default\":0,\"doc\":\"0 = all ready from first\"}],"
	"\"reply\":[" F("stream", "u8") "," F("codec", "u8") "," F("bits", "u8") "," F("_p3", "u8") ","
	FD("block_payload_max", "u32", "Wi-Fi 1428; USB frame length") "," F("plan_blocks", "u32") ","
	FD("block_max", "u32", "Wi-Fi 1460; USB frame block, multiple of 512") "," F("_r16", "u32") "]";
static const char D_TABLE[] =
	",\"doc\":\"frame headers as the design wrote them (Ch-036 6); record E = 16 (+4 app marks) (+16 measurements)\",\"params\":["
	"{\"name\":\"first\",\"type\":\"u32\",\"default\":0},"
	"{\"name\":\"count\",\"type\":\"u32\",\"default\":0,\"doc\":\"0 = as many as fit\"},"
	"{\"name\":\"flags\",\"type\":\"u8\",\"min\":0,\"max\":3,\"optional\":true,\"doc\":\"bit0 app marks, bit1 measurements\"}],"
	"\"reply\":[" F("id", "u32") "," F("first", "u32") "," F("n", "u32") "," FD("ready_lo16", "u16", "low 16 bits; full - SERIES_STAT") ","
	F("record_len", "u8") "," F("_p15", "u8") "],\"reply_tail\":\"hex\"";

__attribute__((optimize("no-jump-tables"))) const char *c1_cmd_desc(u16 cmd)   /* no jump table (pincheck) */
{
	switch (cmd) {
	case C_TB_SET: return D_TB_SET;
	case C_TB_GET: return D_TB_GET;
	case C_SERIES_ARM: return D_ARM;
	case C_SERIES_STAT: return D_STAT;
	case C_SERIES_STOP: return D_STOP;
	case C_SERIES_READ: return D_READ;
	case C_SERIES_TABLE: return D_TABLE;
	}
	return trig_fast_cmd_desc(cmd);
}

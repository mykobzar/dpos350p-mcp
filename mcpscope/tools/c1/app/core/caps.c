/* GET_CAPS assembler (caps.h). Strings below describe formats implemented elsewhere — keep them in step:
 * stream.c:25-29 (sources, codecs, transports), cmds_v2.c (CH_SET/CH_GET/TB_SET/TB_GET/AUTOZERO*: formats in its comments
 * and docs/53 §3), analog.c:510 (V/div table, index on the wire), esp_link.c C_GET_STATUS (battery bytes 16/17). */
#include "hw.h"
#include "proto.h"
#include "analog.h"
#include "caps.h"
#include "capmeas.h"

int fpga_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);   /* fpga_cmds.h */
int fpga_is_armed(void);
#include "fpga_cmds.h"                  /* fpga_design_info (T-064) */
#include "fpga_designs.h"               /* the known designs (one line each) */
#include "bootinfo.h"                   /* what the launcher loaded */

/* Optional modules: linked in or not (weak). */
u32 cal_get(const u8 *in, u32 in_len, u8 *out, u32 out_cap) __attribute__((weak));   /* cal.c: GET_CAL header */
int p2rec_caps(char *buf, u32 size) __attribute__((weak));
int trig_caps(char *buf, u32 size) __attribute__((weak));     /* trig.c: part "trigger" */
int p4_caps(char *buf, u32 size) __attribute__((weak));       /* p4acc.c: mode P4 */
int xform_caps(char *buf, u32 size) __attribute__((weak));    /* xform.c registers its own part "xform" */
int p1_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r) __attribute__((weak));   /* p1frame.c */
int p2_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r) __attribute__((weak));   /* p2rec.c */
int p4_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r) __attribute__((weak));   /* p4acc.c */

static struct { const char *key; caps_fn fn; } parts[CAPS_PARTS_MAX], modes[CAPS_PARTS_MAX];
static struct { const char *name; u16 cmd; const char *m; } cmds[CAPS_CMDS_MAX];
static u32 n_parts, n_modes, n_cmds;

static int streq(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

static int add_fn(void *tab, u32 *n, const char *key, caps_fn fn)
{
	struct { const char *key; caps_fn fn; } *t = tab;
	u32 i;

	for (i = 0; i < *n; i++)
		if (streq(t[i].key, key)) {
			t[i].fn = fn;
			return 0;
		}
	if (*n >= CAPS_PARTS_MAX)
		return -1;
	t[*n].key = key;
	t[*n].fn = fn;
	(*n)++;
	return 0;
}

int caps_part(const char *key, caps_fn fn) { return add_fn(parts, &n_parts, key, fn); }
int caps_mode(const char *mode, caps_fn fn) { return add_fn(modes, &n_modes, mode, fn); }

int caps_command(const char *name, u16 cmd, const char *members)
{
	u32 i;

	for (i = 0; i < n_cmds; i++)
		if (streq(cmds[i].name, name)) {
			cmds[i].cmd = cmd;
			cmds[i].m = members;
			return 0;
		}
	if (n_cmds >= CAPS_CMDS_MAX)
		return -1;
	cmds[n_cmds].name = name;
	cmds[n_cmds].cmd = cmd;
	cmds[n_cmds].m = members;
	n_cmds++;
	return 0;
}

/* ---- built-in command descriptors (cmds_v2.c) ---- */
#define VDIV_IDX "\"index_of\":[20000,10000,5000,2000,1000,500,200,100,50,20,10,5,2]"
#define BW_IDX   "\"index_of\":[350,150,20]"
#define CH_REPLY "\"reply\":[{\"name\":\"ch\",\"type\":\"u8\",\"add\":-1},{\"name\":\"enabled\",\"type\":\"u8\"}," \
	"{\"name\":\"vdiv_mV\",\"type\":\"u8\"," VDIV_IDX "},{\"name\":\"probe\",\"type\":\"u8\"}," \
	"{\"name\":\"coupling\",\"type\":\"u8\",\"enum\":[\"dc\",\"ac\"]},{\"name\":\"bw_MHz\",\"type\":\"u8\"," BW_IDX "}," \
	"{\"name\":\"bw_effective_MHz\",\"type\":\"u8\"," BW_IDX "},{\"name\":\"flags\",\"type\":\"u8\"," \
	"\"doc\":\"bit0 waits for the relay gate, bit1 duty set directly, bit2 autozero valid, bit3 2 mV digital x2.5, " \
	"bit4 nominal scale, bit5 offset given in uV\"}," \
	"{\"name\":\"duty\",\"type\":\"u32\"},{\"name\":\"offset_codes\",\"type\":\"i32\"}," \
	"{\"name\":\"settings_seq\",\"type\":\"u32\"},{\"name\":\"ready_in_ms\",\"type\":\"u32\"}," \
	"{\"name\":\"offset_uv\",\"type\":\"i32\"}]"
#define TB_REPLY "\"reply\":[{\"name\":\"rate_ksps\",\"type\":\"u32\"},{\"name\":\"clk0_hz\",\"type\":\"u32\",\"doc\":\"actual CLK0, Hz (0 = not set by the core)\"}," \
	"{\"name\":\"chmode\",\"type\":\"u8\",\"enum\":[\"both\",\"ch1\",\"ch2\"]},{\"name\":\"_pad\",\"type\":\"u8\"}," \
	"{\"name\":\"_pad2\",\"type\":\"u16\"},{\"name\":\"settings_seq\",\"type\":\"u32\"}]"
#define EXPECT_SEQ "{\"name\":\"expect_seq\",\"type\":\"u32\",\"optional\":true," \
	"\"doc\":\"settings_seq the PC last saw: another controller changed something -> E_CONFLICT (14)\"}"

static const char D_CH_SET[] =
	"\"doc\":\"input of one channel; relays at most 5 changes/s, 60 ms settle; probe is what the user says (not detected)\","
	"\"params\":[{\"name\":\"ch\",\"type\":\"u8\",\"min\":1,\"max\":2,\"add\":-1},"
	"{\"name\":\"mask\",\"type\":\"u8\",\"mask_of\":[\"enabled\",\"vdiv_mV\",\"probe\",\"coupling\",\"bw_MHz\",\"offset_codes\",\"duty\",\"offset_uv\"]},"
	"{\"name\":\"enabled\",\"type\":\"u8\",\"min\":0,\"max\":1},{\"name\":\"vdiv_mV\",\"type\":\"u8\"," VDIV_IDX ",\"unit\":\"mV/div at 1X\"},"
	"{\"name\":\"probe\",\"type\":\"u8\",\"values\":[1,10,100]},{\"name\":\"coupling\",\"type\":\"u8\",\"enum\":[\"dc\",\"ac\"]},"
	"{\"name\":\"bw_MHz\",\"type\":\"u8\"," BW_IDX "},{\"name\":\"_pad\",\"type\":\"u8\",\"const\":0},"
	"{\"name\":\"offset_codes\",\"type\":\"i32\",\"min\":-1024,\"max\":1024,\"doc\":\"trace position in ADC codes from mid\"},"
	"{\"name\":\"duty\",\"type\":\"u32\",\"min\":0,\"max\":4095,\"doc\":\"offset PWM directly (instead of offset_codes)\"},"
	"{\"name\":\"offset_uv\",\"type\":\"i32\",\"unit\":\"uV at the input\",\"doc\":\"trace position in volts (instead of offset_codes)\"},"
	EXPECT_SEQ "]," CH_REPLY;
static const char D_CH_GET[] = "\"params\":[{\"name\":\"ch\",\"type\":\"u8\",\"min\":1,\"max\":2,\"add\":-1}]," CH_REPLY;
static const char D_TB_SET[] =
	"\"doc\":\"sample clock (MS5351M CLK0 = rate/10, 80..100 MHz; reply clk0_hz = actual) and channel mode; the top is 1000000 kS/s "
	"(above it the data are not trustworthy, docs/36 34; the old flag above_1g is removed, byte 7 must be 0); decimation/bits come with stage 1.6\","
	"\"params\":[{\"name\":\"rate_ksps\",\"type\":\"u32\",\"min\":800000,\"max\":1000000,\"keep\":0,\"doc\":\"left out = keep; step 1\"},"
	"{\"name\":\"chmode\",\"type\":\"u8\",\"enum\":[\"both\",\"ch1\",\"ch2\"],\"doc\":\"left out = keep\",\"default\":255,\"keep\":255},"
	"{\"name\":\"decim_mode\",\"type\":\"u8\",\"const\":0},{\"name\":\"bits\",\"type\":\"u8\",\"const\":0},"
	"{\"name\":\"reserved\",\"type\":\"u8\",\"const\":0,\"doc\":\"byte 7, must be 0 (was above_1g, removed 2026-11-20)\"},"
	"{\"name\":\"decim_n\",\"type\":\"u32\",\"const\":0}," EXPECT_SEQ "]," TB_REPLY;
static const char D_TB_GET[] = "\"params\":[]," TB_REPLY;
static const char D_AUTOZERO[] =
	"\"doc\":\"start autozero of the offset PWM for the channel's current V/div (input must be at 0 V); poll AUTOZERO_STAT\","
	"\"params\":[{\"name\":\"ch\",\"type\":\"u8\",\"min\":1,\"max\":2,\"add\":-1},{\"name\":\"lane_mask\",\"type\":\"u8\",\"default\":0},"
	"{\"name\":\"steps\",\"type\":\"u8\",\"default\":0,\"doc\":\"0 = 10\"},{\"name\":\"_pad\",\"type\":\"u8\",\"const\":0},"
	"{\"name\":\"tol_q8\",\"type\":\"u16\",\"default\":0,\"doc\":\"1/256 code, 0 = 128\"},"
	"{\"name\":\"settle_ms\",\"type\":\"u16\",\"default\":0,\"doc\":\"0 = 150\"}],\"reply\":[]";
static const char D_AUTOZERO_STAT[] =
	"\"params\":[],\"reply\":[{\"name\":\"state\",\"type\":\"u8\",\"enum\":[\"idle\",\"running\",\"done\",\"failed\"]},"
	"{\"name\":\"ch\",\"type\":\"u8\",\"add\":-1},{\"name\":\"vdiv_mV\",\"type\":\"u8\"," VDIV_IDX "},{\"name\":\"iter\",\"type\":\"u8\"},"
	"{\"name\":\"duty\",\"type\":\"u32\"},{\"name\":\"slope_q16\",\"type\":\"i32\"},{\"name\":\"code_q8\",\"type\":\"u32\"}],"
	"\"reply_tail\":\"text\"";

/* Generated from the wire formats of docs/53 §6, 56 §2, 58, 59 and cal.h (scratch generator gen_desc.py; keep in step). */
static const char D_GET_CAL[] =
	"\"doc\":\"calibration file C3 (docs/54) by pages\",\"params\":[{\"name\":\"offset\",\"type\":\"u32\",\"default"
	"\":0},{\"name\":\"max_len\",\"type\":\"u32\",\"default\":4294967295}],\"reply\":[{\"name\":\"state\",\"type\":"
	"\"u8\",\"enum\":[\"none\",\"ok\",\"bad_format\",\"bad_crc\",\"sid_mismatch\",\"usercode_mismatch\"]},{\"name\""
	":\"version\",\"type\":\"u8\"},{\"name\":\"hdr_size\",\"type\":\"u16\"},{\"name\":\"id\",\"type\":\"u32\"},{\"n"
	"ame\":\"total_len\",\"type\":\"u32\"},{\"name\":\"offset\",\"type\":\"u32\"},{\"name\":\"n\",\"type\":\"u32\"}"
	"],\"reply_tail\":\"hex\"";
static const char D_TRIG_SET[] =
	"\"doc\":\"trigger (docs/45 \\u00a70.3a, wire docs/53 \\u00a76); scope8: rising edge in codes, auto/normal/sing"
	"le only\",\"params\":[{\"name\":\"mode\",\"type\":\"u8\",\"enum\":[\"auto\",\"normal\",\"single\"],\"default\""
	":\"auto\"},{\"name\":\"coupling\",\"type\":\"u8\",\"enum\":[\"dc\",\"lf_reject\",\"hf_reject\"],\"default\":\""
	"dc\"},{\"name\":\"seq\",\"type\":\"u8\",\"enum\":[\"A\",\"A->B\"],\"default\":\"A\",\"doc\":\"A->B: give the b"
	"_* fields\"},{\"name\":\"unit\",\"type\":\"u8\",\"enum\":[\"codes_q8\",\"uV\"],\"default\":\"codes_q8\"},{\"na"
	"me\":\"pre_permille\",\"type\":\"u16\",\"min\":0,\"max\":1000,\"default\":500},{\"name\":\"_pad\",\"type\":\"u"
	"16\",\"const\":0},{\"name\":\"holdoff_ns\",\"type\":\"u32\",\"default\":0},{\"name\":\"holdoff_events\",\"type"
	"\":\"u32\",\"default\":0},{\"name\":\"delay_ns\",\"type\":\"u64\",\"default\":0},{\"name\":\"b_delay_ns\",\"ty"
	"pe\":\"u32\",\"default\":0},{\"name\":\"b_count\",\"type\":\"u32\",\"default\":0},{\"name\":\"a_type\",\"type\""
	":\"u8\",\"enum\":[\"edge\",\"window\",\"pulse\",\"runt\",\"timeout\",\"slope\",\"logic\"],\"default\":\"edge\""
	"},{\"name\":\"a_source\",\"type\":\"u8\",\"enum\":[\"CH1\",\"CH2\"],\"default\":\"CH1\"},{\"name\":\"a_slope\""
	",\"type\":\"u8\",\"enum\":[\"rise\",\"fall\",\"any\",\"none\"],\"default\":\"rise\"},{\"name\":\"a_sub\",\"typ"
	"e\":\"u8\",\"default\":0,\"max\":3,\"doc\":\"pulse/slope/runt: 0 >, 1 <, 2 between; window: 0 enter, 1 exit, 2"
	" outside > t1, 3 inside > t1\"},{\"name\":\"a_op\",\"type\":\"u8\",\"enum\":[\"and\",\"or\"],\"default\":\"and"
	"\"},{\"name\":\"a_state_src\",\"type\":\"u8\",\"enum\":[\"any\",\"above\",\"below\"],\"default\":\"any\"},{\"n"
	"ame\":\"a_state_other\",\"type\":\"u8\",\"enum\":[\"any\",\"above\",\"below\"],\"default\":\"any\"},{\"name\":"
	"\"_a_pad\",\"type\":\"u8\",\"const\":0},{\"name\":\"a_level\",\"type\":\"i32\",\"default\":0,\"doc\":\"unit: c"
	"odes x256 or uV (see unit)\"},{\"name\":\"a_level_b\",\"type\":\"i32\",\"default\":0},{\"name\":\"a_hyst\",\"t"
	"ype\":\"u32\",\"default\":0},{\"name\":\"a_t1_ns\",\"type\":\"u32\",\"default\":0},{\"name\":\"a_t2_ns\",\"typ"
	"e\":\"u32\",\"default\":0},{\"name\":\"a_other_level\",\"type\":\"i32\",\"default\":0},{\"name\":\"b_type\",\""
	"type\":\"u8\",\"enum\":[\"edge\",\"window\",\"pulse\",\"runt\",\"timeout\",\"slope\",\"logic\"],\"default\":\""
	"edge\",\"optional\":true,\"group\":\"B\"},{\"name\":\"b_source\",\"type\":\"u8\",\"enum\":[\"CH1\",\"CH2\"],\""
	"default\":\"CH1\",\"optional\":true,\"group\":\"B\"},{\"name\":\"b_slope\",\"type\":\"u8\",\"enum\":[\"rise\","
	"\"fall\",\"any\",\"none\"],\"default\":\"rise\",\"optional\":true,\"group\":\"B\"},{\"name\":\"b_sub\",\"type\""
	":\"u8\",\"default\":0,\"max\":3,\"doc\":\"pulse/slope/runt: 0 >, 1 <, 2 between; window: 0 enter, 1 exit, 2 ou"
	"tside > t1, 3 inside > t1\",\"optional\":true,\"group\":\"B\"},{\"name\":\"b_op\",\"type\":\"u8\",\"enum\":[\""
	"and\",\"or\"],\"default\":\"and\",\"optional\":true,\"group\":\"B\"},{\"name\":\"b_state_src\",\"type\":\"u8\""
	",\"enum\":[\"any\",\"above\",\"below\"],\"default\":\"any\",\"optional\":true,\"group\":\"B\"},{\"name\":\"b_s"
	"tate_other\",\"type\":\"u8\",\"enum\":[\"any\",\"above\",\"below\"],\"default\":\"any\",\"optional\":true,\"gr"
	"oup\":\"B\"},{\"name\":\"_b_pad\",\"type\":\"u8\",\"const\":0,\"group\":\"B\",\"optional\":true},{\"name\":\"b"
	"_level\",\"type\":\"i32\",\"default\":0,\"doc\":\"unit: codes x256 or uV (see unit)\",\"optional\":true,\"grou"
	"p\":\"B\"},{\"name\":\"b_level_b\",\"type\":\"i32\",\"default\":0,\"optional\":true,\"group\":\"B\"},{\"name\""
	":\"b_hyst\",\"type\":\"u32\",\"default\":0,\"optional\":true,\"group\":\"B\"},{\"name\":\"b_t1_ns\",\"type\":\""
	"u32\",\"default\":0,\"optional\":true,\"group\":\"B\"},{\"name\":\"b_t2_ns\",\"type\":\"u32\",\"default\":0,\""
	"optional\":true,\"group\":\"B\"},{\"name\":\"b_other_level\",\"type\":\"i32\",\"default\":0,\"optional\":true,"
	"\"group\":\"B\"},{\"name\":\"expect_seq\",\"type\":\"u32\",\"optional\":true,\"doc\":\"settings_seq the PC las"
	"t saw -> E_CONFLICT (14)\"}],\"reply\":[],\"reply_tail\":\"hex\"";
static const char D_TRIG_GET[] =
	"\"doc\":\"trigger as set: 32 header + A 32 + B 32 + 4 x s32 levels in codes x256 + u32 settings_seq + u8 appli"
	"ed\",\"params\":[],\"reply\":[],\"reply_tail\":\"hex\"";
static const char D_FRAME_ARM[] =
	"\"doc\":\"P1: arm the FPGA ring for N segments (docs/56)\",\"params\":[{\"name\":\"len\",\"type\":\"u32\",\"de"
	"fault\":0,\"doc\":\"0 = 49120 (scope8 fixed)\"},{\"name\":\"segments\",\"type\":\"u16\",\"default\":1,\"min\":"
	"1,\"max\":640},{\"name\":\"flags\",\"type\":\"u16\",\"default\":0,\"doc\":\"bit0 no CPU measurements\"},{\"nam"
	"e\":\"timeout_ms\",\"type\":\"u32\",\"default\":0,\"max\":600000},{\"name\":\"offset\",\"type\":\"u32\",\"defa"
	"ult\":0,\"doc\":\"in the capture buffer, multiple of 64\"}],\"reply\":[{\"name\":\"id\",\"type\":\"u32\"},{\"n"
	"ame\":\"samples\",\"type\":\"u32\"},{\"name\":\"segments\",\"type\":\"u16\"},{\"name\":\"backend\",\"type\":\""
	"u8\"},{\"name\":\"trig_mode\",\"type\":\"u8\"},{\"name\":\"seg_bytes\",\"type\":\"u32\"},{\"name\":\"addr\",\""
	"type\":\"u32\"},{\"name\":\"pre_nominal\",\"type\":\"u32\"}]";
static const char D_FRAME_STAT[] =
	"\"doc\":\"P1 state + 32 B per segment (docs/56 \\u00a72)\",\"params\":[{\"name\":\"first\",\"type\":\"u16\",\""
	"default\":0,\"optional\":true},{\"name\":\"count\",\"type\":\"u16\",\"default\":0,\"optional\":true}],\"reply\""
	":[{\"name\":\"id\",\"type\":\"u32\"},{\"name\":\"state\",\"type\":\"u8\",\"enum\":[\"none\",\"armed\",\"readin"
	"g\",\"ready\",\"timeout\",\"error\",\"stopped\"]},{\"name\":\"backend\",\"type\":\"u8\"},{\"name\":\"done\",\""
	"type\":\"u16\"},{\"name\":\"segments\",\"type\":\"u16\"},{\"name\":\"trig_mode\",\"type\":\"u8\"},{\"name\":\""
	"error\",\"type\":\"u8\"},{\"name\":\"samples\",\"type\":\"u32\"},{\"name\":\"seg_bytes\",\"type\":\"u32\"},{\""
	"name\":\"addr\",\"type\":\"u32\"},{\"name\":\"us_since_arm\",\"type\":\"u32\"},{\"name\":\"us_last_read\",\"ty"
	"pe\":\"u32\"},{\"name\":\"rearms_laneerr\",\"type\":\"u32\"},{\"name\":\"first\",\"type\":\"u16\"},{\"name\":\""
	"count\",\"type\":\"u16\"}],\"reply_tail\":\"hex\"";
static const char D_FRAME_READ[] =
	"\"doc\":\"P1 segments to the PC as a v2 stream (answer = STREAM_OPEN)\",\"params\":[{\"name\":\"stream_id\",\""
	"type\":\"u8\",\"default\":1},{\"name\":\"transport\",\"type\":\"u8\",\"enum\":[\"default\",\"wifi\",\"usb\"],\""
	"default\":\"usb\"},{\"name\":\"first\",\"type\":\"u16\",\"default\":0},{\"name\":\"count\",\"type\":\"u16\",\""
	"default\":0},{\"name\":\"_pad\",\"type\":\"u16\",\"const\":0}],\"reply\":[],\"reply_tail\":\"hex\"";
static const char D_FRAME_STOP[] =
	"\"doc\":\"P1: stop (kept segments stay); answer as FRAME_STAT\",\"params\":[],\"reply\":[],\"reply_tail\":\"he"
	"x\"";
static const char D_DEEP_START[] =
	"\"doc\":\"P2: record CSI frames into the CPU RAM (docs/58)\",\"params\":[{\"name\":\"bytes\",\"type\":\"u32\","
	"\"default\":0,\"doc\":\"0 = all memory\"},{\"name\":\"pre_pct\",\"type\":\"u8\",\"default\":0,\"max\":100},{\""
	"name\":\"codec\",\"type\":\"u8\",\"default\":0,\"doc\":\"codec | order<<2 | B<<4: 0 raw, 3 FPGA Rice\"},{\"nam"
	"e\":\"lines\",\"type\":\"u16\",\"default\":0},{\"name\":\"csi_mode\",\"type\":\"u32\",\"doc\":\"FPGA stream mo"
	"de (reg 0x7E)\"},{\"name\":\"rice_mid\",\"type\":\"u32\",\"default\":128}],\"reply\":[],\"reply_tail\":\"hex\"";
static const char D_DEEP_STOP[] =
	"\"params\":[{\"name\":\"how\",\"type\":\"u8\",\"enum\":[\"trigger_now\",\"stop\",\"forget\"],\"default\":\"tri"
	"gger_now\"}],\"reply\":[],\"reply_tail\":\"hex\"";
static const char D_DEEP_STAT[] =
	"\"params\":[],\"reply\":[{\"name\":\"state\",\"type\":\"u32\",\"enum\":[\"none\",\"pre\",\"post\",\"ready\"]},"
	"{\"name\":\"frames_total\",\"type\":\"u32\"},{\"name\":\"slots\",\"type\":\"u32\"},{\"name\":\"frame_bytes\",\""
	"type\":\"u32\"},{\"name\":\"lines\",\"type\":\"u32\"},{\"name\":\"frames\",\"type\":\"u32\"},{\"name\":\"bytes"
	"\",\"type\":\"u32\"},{\"name\":\"trigger_frame\",\"type\":\"u32\"},{\"name\":\"csi_lost\",\"type\":\"u32\"},{\""
	"name\":\"csi_fifo_err\",\"type\":\"u32\"},{\"name\":\"late_polls\",\"type\":\"u32\"},{\"name\":\"mem_bytes\",\""
	"type\":\"u32\"},{\"name\":\"pieces\",\"type\":\"u32\"},{\"name\":\"us\",\"type\":\"u32\"},{\"name\":\"pre_pct\""
	",\"type\":\"u32\"},{\"name\":\"error\",\"type\":\"u32\"},{\"name\":\"rate_ksps\",\"type\":\"u32\",\"doc\":\"at DEEP_START\"},"
	"{\"name\":\"settings_seq\",\"type\":\"u32\",\"doc\":\"at DEEP_START\"},"
	"{\"name\":\"missed_vs\",\"type\":\"u32\",\"doc\":\"VSYNCs merged by a late poll (in csi_lost)\"},"
	"{\"name\":\"poll_gap_max_us\",\"type\":\"u32\"},{\"name\":\"first_vs_us\",\"type\":\"u32\","
	"\"doc\":\"0 = none yet\"},{\"name\":\"frame_period_us\",\"type\":\"u32\",\"doc\":\"0 = clock not known\"},"
	"{\"name\":\"vs_resets\",\"type\":\"u32\",\"doc\":\">0: csi_lost unreliable\"},"
	"{\"name\":\"csi_irq\",\"type\":\"u32\",\"doc\":\"interrupts of GIC 116 (T-065)\"},{\"name\":\"vs_irq\",\"type\":\"u32\"},"
	"{\"name\":\"vs_bufa_max_us\",\"type\":\"u32\"},{\"name\":\"vs_gap_max_us\",\"type\":\"u32\"},"
	"{\"name\":\"csi_irq_flags\",\"type\":\"u32\",\"doc\":\"1 irq, 2 storm, 4 line dead, 8 no counter, 16 count off\"},"
	"{\"name\":\"suspect_frames\",\"type\":\"u32\",\"doc\":\"record frames flagged: data suspect\"},"
	"{\"name\":\"first_suspect\",\"type\":\"u32\",\"doc\":\"index in the record, 0xFFFFFFFF none\"}]";
static const char D_DEEP_READ[] =
	"\"doc\":\"P2 record to the PC as a v2 stream (answer = STREAM_OPEN)\",\"params\":[{\"name\":\"stream_id\",\"ty"
	"pe\":\"u8\",\"default\":1},{\"name\":\"transport\",\"type\":\"u8\",\"enum\":[\"default\",\"wifi\",\"usb\"],\"d"
	"efault\":\"usb\"},{\"name\":\"rate_kBps\",\"type\":\"u32\",\"default\":0}],\"reply\":[],\"reply_tail\":\"hex\"";
static const char D_ACCUM_START[] =
	"\"doc\":\"P4: sum of N P1 frames aligned on the trigger (docs/59)\",\"params\":[{\"name\":\"frames\",\"type\":"
	"\"u32\",\"min\":1},{\"name\":\"pre\",\"type\":\"u32\",\"default\":0},{\"name\":\"len\",\"type\":\"u32\",\"defa"
	"ult\":0},{\"name\":\"bits\",\"type\":\"u8\",\"values\":[0,16,32],\"default\":0},{\"name\":\"flags\",\"type\":\""
	"u8\",\"default\":0,\"doc\":\"bit0 equivalent time (not yet)\"},{\"name\":\"batch\",\"type\":\"u16\",\"default\""
	":0,\"max\":64},{\"name\":\"timeout_ms\",\"type\":\"u32\",\"default\":0}],\"reply\":[{\"name\":\"id\",\"type\":"
	"\"u32\"},{\"name\":\"len\",\"type\":\"u32\"},{\"name\":\"pre\",\"type\":\"u32\"},{\"name\":\"bits\",\"type\":\""
	"u8\"},{\"name\":\"backend\",\"type\":\"u8\"},{\"name\":\"batch\",\"type\":\"u16\"},{\"name\":\"addr\",\"type\""
	":\"u32\"}]";
static const char D_ACCUM_STAT[] =
	"\"params\":[],\"reply\":[{\"name\":\"id\",\"type\":\"u32\"},{\"name\":\"state\",\"type\":\"u8\",\"enum\":[\"no"
	"ne\",\"waiting\",\"adding\",\"ready\",\"timeout\",\"error\",\"stopped\"]},{\"name\":\"bits\",\"type\":\"u8\"},"
	"{\"name\":\"backend\",\"type\":\"u8\"},{\"name\":\"error\",\"type\":\"u8\"},{\"name\":\"frames\",\"type\":\"u3"
	"2\"},{\"name\":\"added\",\"type\":\"u32\"},{\"name\":\"dropped\",\"type\":\"u32\"},{\"name\":\"seen\",\"type\""
	":\"u32\"},{\"name\":\"len\",\"type\":\"u32\"},{\"name\":\"pre\",\"type\":\"u32\"},{\"name\":\"ms\",\"type\":\""
	"u32\"},{\"name\":\"addr_sums\",\"type\":\"u32\"},{\"name\":\"rej_fall\",\"type\":\"u16\"},{\"name\":\"rej_noedge\",\"type\":\"u16\"}],\"reply_tail\":\"t"
	"ext\"";
static const char D_ACCUM_READ[] =
	"\"doc\":\"P4 result as a v2 stream (answer = STREAM_OPEN)\",\"params\":[{\"name\":\"stream_id\",\"type\":\"u8\""
	",\"default\":1},{\"name\":\"transport\",\"type\":\"u8\",\"enum\":[\"default\",\"wifi\",\"usb\"],\"default\":\""
	"usb\"},{\"name\":\"what\",\"type\":\"u8\",\"enum\":[\"sums\",\"mean_q8\"],\"default\":\"mean_q8\"},{\"name\":\""
	"_pad\",\"type\":\"u8\",\"const\":0},{\"name\":\"_pad2\",\"type\":\"u32\",\"const\":0}],\"reply\":[],\"reply_ta"
	"il\":\"hex\"";
static const char D_ACCUM_STOP[] =
	"\"params\":[],\"reply\":[],\"reply_tail\":\"text\"";

static const char D_GEN_CLK1[] =
	"\"doc\":\"generator DAC clock = MS5351M CLK1 (form frequency = clk1 / N); the output goes off first and stays off "
	"(write the form again); CLK0 (ADC) is never touched; refused while a stream, P1/P2/P4, autozero or CSI runs\","
	"\"params\":[{\"name\":\"hz\",\"type\":\"u32\",\"min\":0,\"max\":125000000,\"doc\":\"0 = read only; else "
	"2500..125000000\"}],\"reply\":[{\"name\":\"clk1_hz\",\"type\":\"u32\",\"doc\":\"actual, 0 = not known (launcher's)\"},"
	"{\"name\":\"clk1_mhz\",\"type\":\"u64\",\"unit\":\"mHz\"},{\"name\":\"was_on\",\"type\":\"u32\"},"
	"{\"name\":\"r_log2\",\"type\":\"u32\"},{\"name\":\"ms_div\",\"type\":\"u32\"},"
	"{\"name\":\"fpga\",\"type\":\"u32\",\"doc\":\"bit0 FPGA ID answered right after the write, bit1 at 10 ms, "
	"bits 15:8 failed ID reads of 51, bit16 CLK1 write failed (generator refused until GEN_CLK1 succeeds)\"}]";

static void builtin_commands(void)
{
	caps_command("CH_SET", 0x0100, D_CH_SET);
	caps_command("CH_GET", 0x0101, D_CH_GET);
	caps_command("AUTOZERO", 0x0102, D_AUTOZERO);
	caps_command("AUTOZERO_STAT", 0x0103, D_AUTOZERO_STAT);
	caps_command("TB_SET", 0x0110, D_TB_SET);
	caps_command("TB_GET", 0x0111, D_TB_GET);
	caps_command("SETTINGS_GET", 0x0105, "\"doc\":\"current analog/clock settings (analog_describe), for the record description\","
	             "\"params\":[],\"reply\":[],\"reply_tail\":\"json\"");
	caps_command("TRIG_FORCE", 0x0121, "\"doc\":\"trigger now\",\"params\":[],\"reply\":[],\"reply_tail\":\"text\"");
	caps_command("TRIG_STAT", 0x0122, "\"params\":[],\"reply\":[{\"name\":\"state\",\"type\":\"u8\"},{\"name\":\"backend\",\"type\":\"u8\"},"
	             "{\"name\":\"applied\",\"type\":\"u8\"},{\"name\":\"_pad\",\"type\":\"u8\"},{\"name\":\"count\",\"type\":\"u32\"},"
	             "{\"name\":\"t_samples\",\"type\":\"u64\"},{\"name\":\"frac256\",\"type\":\"u32\"},"
	             "{\"name\":\"settings_seq\",\"type\":\"u32\"}],\"reply_tail\":\"text\"");   /* trig.c C_TRIG_STAT */
	caps_command("GET_CAL", 0x0011, D_GET_CAL);
	caps_command("TRIG_SET", 0x0120, D_TRIG_SET);
	caps_command("TRIG_GET", 0x0123, D_TRIG_GET);
	if (p1_cmd) {
		caps_command("FRAME_ARM", 0x0200, D_FRAME_ARM);
		caps_command("FRAME_STAT", 0x0201, D_FRAME_STAT);
		caps_command("FRAME_READ", 0x0202, D_FRAME_READ);
		caps_command("FRAME_STOP", 0x0203, D_FRAME_STOP);
	}
	if (p2_cmd) {
		caps_command("DEEP_START", 0x0210, D_DEEP_START);
		caps_command("DEEP_STOP", 0x0211, D_DEEP_STOP);
		caps_command("DEEP_STAT", 0x0212, D_DEEP_STAT);
		caps_command("DEEP_READ", 0x0213, D_DEEP_READ);
	}
	if (p4_cmd) {
		caps_command("ACCUM_START", 0x0230, D_ACCUM_START);
		caps_command("ACCUM_STAT", 0x0231, D_ACCUM_STAT);
		caps_command("ACCUM_READ", 0x0232, D_ACCUM_READ);
		caps_command("ACCUM_STOP", 0x0233, D_ACCUM_STOP);
	}
	caps_command("ZERO_GET", 0x0104, "\"doc\":\"autozero table of a channel: 13 x {u8 valid, u8 vdiv_idx, u16 0, u32 duty, "
	             "s32 slope_q16, u32 code_q8}\",\"params\":[{\"name\":\"ch\",\"type\":\"u8\",\"min\":1,\"max\":2,\"add\":-1}],"
	             "\"reply\":[],\"reply_tail\":\"hex\"");
	/* generator of scope8 (fpga_cmds.c, docs/53a): GEN_OFF T-044, GEN_CLK1 T-045 */
	caps_command("GEN_OFF", 0x0F5B, "\"doc\":\"generator output off: flat form 0x2000, smallest amplitude (0x74 3990), "
	             "offset 0 V (0x73 2626), 0x6F 1; scope8, FPGA_ARM first\",\"params\":[],"
	             "\"reply\":[{\"name\":\"was_on\",\"type\":\"u32\"},{\"name\":\"_pad\",\"type\":\"u32\"}]");
	caps_command("GEN_CLK1", 0x0F5C, D_GEN_CLK1);
	caps_command("CAPTURE", 0x0030, capmeas_d_capture);     /* capmeas.c, docs/53 §7 */
	caps_command("MEAS_READ", 0x0300, capmeas_d_meas);
}

/* ---- assembly ---- */
struct w { char *b; u32 size, n; int over; };

static void put_s(struct w *w, const char *s)
{
	while (*s) {
		if (w->n + 1 >= w->size) {
			w->over = 1;
			return;
		}
		w->b[w->n++] = *s++;
	}
	w->b[w->n] = 0;
}

static void put_fn(struct w *w, caps_fn fn, int strip)
{
	int k;

	if (w->n + 2 >= w->size) {
		w->over = 1;
		return;
	}
	k = fn(w->b + w->n, w->size - w->n - 1);
	if (k <= 0 || (u32)k >= w->size - w->n - 1) {
		w->over = 1;
		return;
	}
	if (strip && k >= 2 && w->b[w->n] == '{' && w->b[w->n + k - 1] == '}') {   /* splice an object's members */
		u32 i;
		for (i = 0; i + 2 < (u32)k + 1; i++)
			w->b[w->n + i] = w->b[w->n + 1 + i];
		k -= 2;
		if (!k && w->n && w->b[w->n - 1] == ',') {   /* empty object: drop the comma put before it */
			w->n--;
			w->b[w->n] = 0;
			return;
		}
	}
	w->n += (u32)k;
	w->b[w->n] = 0;
}

static void put_u(struct w *w, const char *fmt, u32 a, u32 b)
{
	char t[96];
	ksnprintf(t, sizeof t, fmt, a, b);
	put_s(w, t);
}

/* FPGA_STATUS (fpga_cmds.c): u32 armed, u32 usercode, u32 arm_fails, u32 caps, …, id[8] at 28 (ID register / signature). */
static u32 fpga_status(u8 *o, u32 cap)
{
	struct cmd_result r = { o, 0, 0, 0 };

	if (cap < 128 || !fpga_is_armed() || fpga_cmd(0x0F56, 0, 0, &r) != OK || r.out_len < 36)
		return 0;
	return o[4] | (u32)o[5] << 8 | (u32)o[6] << 16 | (u32)o[7] << 24;
}

static u32 uc16(u32 uc)                 /* as fpga_cmds.c:214: the 16-bit design code from either USERCODE byte order */
{
	return (uc & 0xffffu) ? (uc & 0xffffu) : ((uc >> 24) | ((uc >> 8) & 0xff00u));
}

static void put_sig(struct w *w, const char *key, const u8 *g)
{
	put_s(w, key);
	put_u(w, "\"%02X%02X", g[0], g[1]);
	put_u(w, "%02X%02X", g[2], g[3]);
	put_u(w, "%02X%02X", g[4], g[5]);
	put_u(w, "%02X%02X\"", g[6], g[7]);
}

static void put_phase(struct w *w, const char *key, u32 v)
{
	put_s(w, key);
	if (v > 0xffu)
		put_s(w, "null");
	else {
		put_u(w, "{\"reg57\":\"0x%02X\",\"started\":", v, 0);
		put_s(w, v & 0x80u ? "true" : "false");
		put_u(w, ",\"starts\":%u}", v & 15u, 0);
	}
}

/* T-064: fpga.known (fpga_designs.h), fpga.running (signature and reg 0x57 read now, fpga_design_info), fpga.boot (what the
 * launcher loaded for this app, bootinfo), fpga.armed_phase57. The PC takes the design to arm from here (no JTAG, no key). */
static void put_design(struct w *w)
{
	static const char *const rs[] = { "no_id", "stock", "no_signature", "known", "unknown", "bad_signature_version", "busy" };
	struct fpga_design_info di;
	const struct bootinfo *bi = bootinfo();

#define FD_NAME(u, f, v, fl) ",\"" #u "\""                /* ,"0xC2D6","0xC2D7",… (the first comma dropped) */
	put_s(w, ",\"known\":[");
	put_s(w, FPGA_DESIGNS(FD_NAME) + 1);
	put_s(w, "]");
#undef FD_NAME
	fpga_design_info(&di);
	put_s(w, ",\"running\":{\"state\":\"");
	put_s(w, di.running_state < 7 ? rs[di.running_state] : "?");
	put_s(w, "\"");
	if (di.running_uc) {
		put_u(w, ",\"usercode\":\"0x%04X\"", di.running_uc, 0);
		put_sig(w, ",\"signature\":", di.running_sig);
		put_u(w, ",\"sig_ver\":%u", di.running_sig[2], 0);
	}
	if (di.running_state == FDI_KNOWN)
		put_u(w, ",\"family\":%u,\"flags\":%u", di.known_flags >> 8 & 0xffu, di.known_flags & 0xffu);
	put_phase(w, ",\"phase\":", di.running_phase);
	put_s(w, "}");
	if (di.armed_uc) {
		put_sig(w, ",\"armed_signature\":", di.armed_sig);
		put_phase(w, ",\"armed_phase\":", di.armed_phase);
	}
	if (bi) {
		put_u(w, ",\"boot\":{\"usercode\":\"0x%04X\",\"loaded_now\":%u", bi->fpga_usercode & 0xffffu,
		      bi->flags & BI_F_FPGA_LOADED ? 1u : 0u);
		put_u(w, ",\"signature_checked\":%u}", bi->flags & BI_F_FPGA_SIG ? 1u : 0u, 0);
	}
}

/* Mode P1 (p1frame.c, docs/56): what scope8 gives. */
static int p1_part(char *b, u32 size)
{
	return ksnprintf(b, size, "{\"backend\":\"scope8\",\"samples\":49120,\"lanes\":8,\"seg_bytes\":49152,"
	                 "\"segments_max\":640,\"pre_nominal\":24528,\"codecs\":[\"raw\"],\"measurements\":\"cpu\","
	                 "\"timestamp\":\"cpu 24 MHz, 48 bit\",\"len_fixed\":true}");
}

static int p2_part(char *b, u32 size)
{
	return ksnprintf(b, size, "{\"backend\":\"csi frames into CPU RAM\",\"codecs\":[\"raw\",\"rice-fpga\"],"
	                 "\"pre_trigger\":true,\"read\":\"stream with resend\"}");
}

u32 caps_build(char *buf, u32 size)
{
	struct w w = { buf, size, 0, 0 };
	u8 fs[160];
	u32 i, uc = fpga_status(fs, sizeof fs);
	u8 ch[20];
	int cs = cal_get && cal_get(0, 0, ch, sizeof ch) == sizeof ch ? ch[0] : -1;   /* header only: state, …, crc = id */
	static int inited;

	if (!inited) {
		inited = 1;
		builtin_commands();
	}
	if (!size)
		return 0;
	buf[0] = 0;
	put_s(&w, "{\"v\":1,\"core\":\"" CORE_VERSION "\"");
	put_u(&w, ",\"proto\":\"%u.%u\"", PROTO_MAJOR, PROTO_MINOR);
	put_s(&w, uc ? ",\"fpga\":{\"armed\":true" : ",\"fpga\":{\"armed\":false");
	put_u(&w, ",\"usercode\":\"0x%04X\",\"usercode_raw\":\"0x%08X\"", uc16(uc), uc);
	if (uc) {                                           /* signature: what the ID register read gave at FPGA_ARM */
		put_u(&w, ",\"sig\":\"%02X%02X", fs[28], fs[29]);
		put_u(&w, "%02X%02X", fs[30], fs[31]);
		put_u(&w, "%02X%02X", fs[32], fs[33]);
		put_u(&w, "%02X%02X\"", fs[34], fs[35]);
		put_u(&w, ",\"design_caps\":\"0x%08X\"", fs[12] | (u32)fs[13] << 8 | (u32)fs[14] << 16 | (u32)fs[15] << 24, 0);
	}
	put_design(&w);
	put_s(&w, "}");
	if (cs < 0)
		put_s(&w, ",\"cal\":{\"present\":false,\"state\":\"no calibration module\"}");
	else {
		static const char *const st[] = { "none", "ok", "bad_format", "bad_crc", "sid_mismatch", "usercode_mismatch" };
		put_s(&w, cs == 1 ? ",\"cal\":{\"present\":true" : ",\"cal\":{\"present\":false");
		put_u(&w, ",\"state_code\":%u", (u32)cs, 0);
		put_s(&w, ",\"state\":\"");
		put_s(&w, (u32)cs < 6 ? st[cs] : "unknown");
		put_s(&w, "\"");
		if (cs == 1)
			put_u(&w, ",\"id\":\"%08x\"", ch[4] | (u32)ch[5] << 8 | (u32)ch[6] << 16 | (u32)ch[7] << 24, 0);
		{                                           /* T-064: the design of the file (header USERCODE at 32) and the
		                                               design the launcher looked for (/cal/<SID>_0000XXXX.cal) */
			static const u8 at32[8] = { 32, 0, 0, 0, 4, 0, 0, 0 };
			u8 cu[24];
			const struct bootinfo *bi = bootinfo();

			if (cs == 1 && cal_get(at32, 8, cu, sizeof cu) == sizeof cu)
				put_u(&w, ",\"usercode\":\"0x%04X\"", (cu[20] | (u32)cu[21] << 8) & 0xffffu, 0);
			if (bi)
				put_u(&w, ",\"for_design\":\"0x%04X\"", bi->fpga_usercode & 0xffffu, 0);
			if (cs == 0 && bi && bi->fpga_usercode)
				put_s(&w, ",\"note\":\"no calibration for this FPGA design\"");
		}
		put_s(&w, "}");
	}
	put_s(&w, ",\"battery\":{\"status_level_byte\":16,\"status_guard_byte\":17,\"of\":10,"
	          "\"guard\":[\"ok\",\"low\",\"streams_stopped\"]}");
	put_s(&w, ",\"transports\":{\"usb\":{\"control\":\"EP2\",\"data\":\"EP1 IN\",\"MBps\":47},"
	          "\"wifi\":{\"control\":\"TCP 5350\",\"data\":\"UDP\",\"MBps\":8.3}}");
	put_s(&w, ",\"sample_rates\":{\"min\":800000000,\"max\":1000000000,\"step\":1000,\"default\":950000000},"
	          "\"sample_rate_note\":\"one channel; half per channel with two; any rate in the range (clock.rate_ksps)\"");   /* 45 §0.2 */
	put_s(&w, ",\"measurements\":{\"fpga\":[],\"cpu_p1\":[\"min\",\"max\",\"mean\",\"rms\",\"rising_edges\",\"period\"],"
	          "\"where\":\"MEAS_READ 0x0300 (capmeas.c) or FRAME_STAT per segment\"}");
	put_s(&w, xform_caps ? ",\"xforms\":{\"fpga\":[],\"cpu\":\"part xform (XFORM_SET 0x0310)\"}"
	                     : ",\"xforms\":{\"fpga\":[],\"cpu\":[]}");                 /* 45 §0.2 */
	put_s(&w, ",\"events\":{\"frame_flag\":2,\"codes\":{\"frame\":3585,\"deep_done\":3586,\"trigger\":3587,\"gap\":3588,"
	          "\"settings\":3589,\"battery\":3590,\"error\":3591,\"accum\":3592}}");   /* events.h */
	put_s(&w, ",");                                     /* inputs and clock: analog.c, its object's members at top level */
	put_fn(&w, analog_caps, 1);
	if (trig_caps) {
		put_s(&w, ",\"trigger\":");
		put_fn(&w, trig_caps, 0);
	}
	for (i = 0; i < n_parts; i++) {
		put_s(&w, ",\"");
		put_s(&w, parts[i].key);
		put_s(&w, "\":");
		put_fn(&w, parts[i].fn, 0);
	}
	put_s(&w, ",\"modes\":{\"P3\":{\"sources\":[\"pattern\",\"buffer\",\"synth\"");
	if (uc)
		put_s(&w, ",\"csi\"");
	put_s(&w, "],\"codecs\":[\"raw\",\"rice\"");
	if (uc)
		put_s(&w, ",\"rice-fpga\"");
	put_s(&w, "],\"transports\":[\"usb\",\"wifi\"],\"source_ids\":{\"pattern\":0,\"buffer\":1,\"synth\":2,\"csi\":3},"
	          "\"codec_ids\":{\"raw\":0,\"rice\":1,\"rice-fpga\":3}}");
	if (p1_cmd) {
		put_s(&w, ",\"P1\":");
		put_fn(&w, p1_part, 0);
	}
	if (p2_cmd) {                                       /* p2rec_caps() when p2rec.c gives one, else what is known here */
		put_s(&w, ",\"P2\":");
		put_fn(&w, p2rec_caps ? p2rec_caps : p2_part, 0);
	}
	if (p4_cmd && p4_caps) {
		put_s(&w, ",\"P4\":");
		put_fn(&w, p4_caps, 0);
	}
	for (i = 0; i < n_modes; i++) {
		if ((p1_cmd && streq(modes[i].key, "P1")) || (p2_cmd && streq(modes[i].key, "P2")) ||
		    (p4_cmd && p4_caps && streq(modes[i].key, "P4")))
			continue;
		put_s(&w, ",\"");
		put_s(&w, modes[i].key);
		put_s(&w, "\":");
		put_fn(&w, modes[i].fn, 0);
	}
	put_s(&w, "},\"commands\":{");
	for (i = 0; i < n_cmds; i++) {
		put_s(&w, i ? ",\"" : "\"");
		put_s(&w, cmds[i].name);
		put_u(&w, "\":{\"cmd\":%u", cmds[i].cmd, 0);
		if (cmds[i].m && cmds[i].m[0]) {
			put_s(&w, ",");
			put_s(&w, cmds[i].m);
		}
		put_s(&w, "}");
	}
	put_s(&w, "}}");
	return w.over ? 0 : w.n;
}

/* Protocol-v2 data stream: DPS2 blocks (dpos350p/docs/45 §3; fw/core/stream.md).
 * Every block fits one UDP datagram (32-byte header + ≤ 1428 bytes payload); up to 5 blocks go in one SPI frame of type 6;
 * the ESP (0.11.0+) sends each block unchanged as one datagram. block_seq and first_sample only grow. Every block is kept in
 * a RAM ring (slot per block_seq) so STREAM_RESEND can send it again until the ring wraps; then a kind-3 block says so.
 * Frames go only on credit from the ESP (spi_esp_flow_*), so nothing is dropped on the way; losses on the air are resent. */
#include "hw.h"
#include "proto.h"
#include "spi_esp.h"
#include "stream.h"
#include "usb_musb.h"
#include "rice.h"
#include "fpga_csi.h"
#include "fpga_bus.h"
#include "fpga_cmds.h"
#include "fpga_map.h"                           /* registers of scope8 / scope9 */
#include "analog.h"                             /* sample rate and channel mode for block G */
#include "decim.h"                             /* CPU decimation, vectorised (R3) */
#include "flowctl.h"                           /* R3 automatic decimation: the decisions (T-035) */
#include "xform.h"                              /* CPU conversions (docs/61), off by default */
#include "events.h"                             /* EV_GAP with every kind-3 block (45 §0.5) */
#include "p1frame.h"
#include "p2rec.h"                              /* source 4 = R2 record (SRC_REC) */
#include "cal_apply.h"                         /* PCLK per output mode (docs/54 §4b) */
#include "owner.h"                              /* FPGA / CSI / capture memory arbiter (docs/58 §8) */
#include "ms5351.h"                             /* actual CLK0 → CSI ring frame period (W-3) */

#define DPS2_MAGIC      0x32535044u     /* "DPS2" */
#define STAT_TUNE_MAGIC 0x454E5554u     /* "TUNE": STREAM_STAT with the USB A/B switches (T-022) */
#define DPS2_HDR        32u
#define DPS2_PAYLOAD    1428u           /* 1460-byte block = one datagram (1500 − 20 IP − 8 UDP − 12 spare) */
#define DPS2_SLOT       1472u           /* ring slot: block ≤ 1460, rounded to 32 */
#define FRAME_BLOCKS    5u              /* 5 × 1460 = 7300 ≤ SPI_ESP_MAXDATA (8172) */
#define FRAME_TYPE      6u
#define GAP_US          20u
#define RQ_MAX          32u

enum { K_DATA = 0, K_DESC = 1, K_END = 2, K_GAP = 3, K_MARK = 4, K_SEG = 5 };
enum { SRC_PATTERN = 0, SRC_BUFFER = 1, SRC_SYNTH = 2, SRC_CSI = 3 };
enum { CODEC_RAW = 0, CODEC_RICE = 1, CODEC_RICE_FPGA = 3 };   /* 3: Rice packets from the FPGA, they cross block boundaries */
enum { ST_CLOSED = 0, ST_DATA = 1, ST_END = 2, ST_DONE = 3 };
#define TRANSPORT_ESP_UDP 1u
#define TRANSPORT_USB     2u              /* EP1 IN through the inner DMA (docs/50): bigger blocks, each padded to 512 */
#define USB_SLOT          32768u
#define USB_PAYLOAD       (USB_SLOT - DPS2_HDR)
#define USB_GAPS          32u

static u8 *ring;
static u32 ring_slots, ring_bytes;

static struct {
	u32 state, id, source, bits, rate_kBps;
	u32 transport, pay_max, slot_sz;        /* per transport: ESP 1428 / 1472, USB 32736 / 32768 */
	u32 gap_i, zlp_sent;
	u32 csi_mode, csi_lines, csi_on, csi_addr, csi_len, csi_off, csi_no, csi_expect, csi_lost_frames;
	u64 total_samples, next_sample;         /* pattern: sample = u32 word; buffer: sample = byte */
	u32 buf_addr, buf_len;
	u32 next_seq;                           /* next block_seq to make */
	u32 frame_seq, flow_checked;
	struct spi_esp_flow fl;
	u64 bytes;                              /* block bytes sent (incl. resends) */
	u32 frames, errors, resent, unavailable, t0_us, t1_us;
	struct { u32 first, count; } rq[RQ_MAX];
	u32 rq_n;
	struct spi_esp_seg seg[FRAME_BLOCKS];  /* the frame waiting for credit */
	u32 nseg, seg_bytes;
	u32 tmp[FRAME_BLOCKS][12];              /* kind-3 blocks (header + 16 bytes) */
	u32 rtmp[FRAME_BLOCKS][DPS2_SLOT / 4];  /* R2: blocks rebuilt from the record for a resend (ESP) */
	u32 codec;                              /* 0 raw, 1 Rice (rice.h; sources buffer and synth) */
	struct rice_cfg rc;
	u32 syn_amp, syn_noise, syn_period, syn_step;
	u64 pay_bytes;                          /* payload bytes of data blocks */
	u32 enc_us;                             /* time in rice_packet() */
	u32 pkt[(DPS2_PAYLOAD + RICE_FIT_SLACK + 3) / 4];   /* packet being encoded (room for a block taken back) */
	u8 sbuf[RICE_PKT_SAMPLES];
	/* zero copy to USB (docs/51 1.1): blocks go by the inner DMA straight from the CSI ring / the buffer */
	u32 zc, zc_max;                         /* on; largest block payload */
	u32 zc_tk[CSI_RING_MAX], zc_h, zc_t;    /* taken CSI frames: USB job ticket of each frame's last job */
	u64 copy_bytes, direct_bytes;           /* payload bytes copied by the CPU / sent straight from the source memory */
	u32 crc_us, zc_blocks;
	/* R3 flow control (docs/51 1.6, 45 §0.6–0.7): STREAM_OPEN arg3 */
	u32 policy;                             /* 0 honest gaps (kind 3 reason 2), 1 automatic decimation (kind 3 reason 3 + kind 1) */
	u32 dec_log2, dec_max_log2, dec_pick;   /* decimation N = 1 << dec_log2; pick = every N-th byte, else the mean of N */
	u32 changes;                            /* rate changes made (STREAM_STAT [24]) */
	struct fc fc;                           /* policy 1: flowctl.c state (start N, steps, channel capacity, CPU share) */
	u32 frames_out;                         /* frames given back to the ring (sent) */
	u32 src_rate;                           /* csi / rec: bytes (= samples) per second of the one-lane FPGA stream at N = 1 */
	u32 pend;                               /* blocks still to send for a rate change: 2 = kind 3 then kind 1, 1 = kind 1 */
	u32 pend_old, csi_full;                 /* old N (for the kind-3 block); frame bytes as captured */
	u64 out_next, csi_out0;                 /* output sample index: next frame / this frame's first sample */
	u64 desc_index;                         /* sample index the last kind-1 block applies from */
	u32 marks;                              /* kind-4 marks (events) made */
	stream_desc_fn desc_fn;                 /* R1 (stream_open_mem): extra JSON in the kind-1 block */
	u32 seg_n, seg_i;                       /* R1 segments: a kind-5 block before each */
	u32 xf;                                 /* docs/61 §4: CPU conversions on this stream (copy path, xform_run per block) */
	u32 nocrc;                              /* arg3 bit 12, USB only: data blocks carry the CRC of the header only */
	/* scope9-S (docs/63): decimation in the FPGA (block G) feeding Rice v2; arg4 = N, arg5 = mode | two << 4 | sh << 8 |
	 * ow << 16 | B << 24 */
	u32 g_n, g_mode, g_two, g_sh, g_ow, rk2, mid16;
	u32 g_src;                              /* samples/s into G per channel: analog_rate_ksps (half with two channels) */
	/* R3 automatic decimation with G: N = g_n << dec_log2 changes by restarting the FPGA stream (G takes its settings at
	 * stream on): stop the capture, send the frames already captured, wait for the USB, set G, start again */
	u32 g_rs;                               /* 1: restart pending (capture stopped, draining) */
	u64 g_t_stop;                           /* 24 MHz ticks at the stop */
	u32 g_pause_us;                         /* last restart: no samples were captured for this long */
	u32 g_fail;                             /* the restart failed at the new N: a kind-3 block (reason 5), then the end */
	/* R3 step-up check (r2b: 3 overflows after 60 s on scope8 — every step up overran and stepped back): the next rate must
	 * fit the channel measured while it was the bottleneck, and the CPU must have room for the doubled output (flowctl.c) */
	u32 dec_us;                             /* CPU µs in decimation */
	u32 copy_us;                            /* CPU µs copying frames into the ring (copy path: Wi-Fi) */
	u64 xf_out;                             /* next output sample index (u8/Q4/µV/Rice: samples, not bytes) */
	u32 xf_stopped;                         /* the conversions stopped (xform_error): gap block sent, the stream ends */
} st;
static u8 xin[XF_CHUNK];                        /* synth input for the conversions */

static struct stream_seg segs[STREAM_SEG_MAX];
static struct { stream_desc_fn fn; const struct stream_seg *seg; u32 n; } pend_mem;   /* taken by the next STREAM_OPEN */

#define DEC_MAX_LOG2_DEF 6u                     /* up to 1/64 of the rate */

/* CRC-32 (zlib) slice-by-8: the same value as spi_esp_crc32_cont, ~4x faster (8 KB of tables, built on first use).
 * Every byte of every block passes here (the PC checks it), so its speed bounds the zero-copy stream: see usb_musb.md. */
static u32 crc8t[8][256];

static void crc_init(void)
{
	u32 i, j, c;

	if (crc8t[0][1])
		return;
	for (i = 0; i < 256; i++) {
		for (c = i, j = 0; j < 8; j++)
			c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
		crc8t[0][i] = c;
	}
	for (i = 0; i < 256; i++)
		for (c = crc8t[0][i], j = 1; j < 8; j++)
			crc8t[j][i] = c = crc8t[0][c & 0xff] ^ (c >> 8);
}

static u32 crc_cont(u32 crc, const void *p, u32 n);

/* CRC of a big payload on USB: in 8 KB pieces (~35 µs) with the DMA queue serviced between them, so the next job starts at
 * once instead of after the whole CRC (r1: 768-line CSI 38.5 MB/s, DMA idle behind the CRC; r3 T-005: 16 → 8 KB).
 * T-022: USB_TUNE_CRC16K puts back the 16 KB of r2f (A/B, ANALYSIS-r3 §2.4); the CRC itself is the same either way. */
#define CRC_PIECE 8192u
static u32 crc_svc(u32 crc, const u8 *p, u32 n)
{
	u32 piece = (usb_tune_get() & USB_TUNE_CRC16K) ? 2u * CRC_PIECE : CRC_PIECE;

	while (n > piece) {
		crc = crc_cont(crc, p, piece);
		p += piece;
		n -= piece;
		if (st.transport == TRANSPORT_USB)
			usb_data_service();
	}
	return crc_cont(crc, p, n);
}

static u32 crc_cont(u32 crc, const void *p, u32 n)
{
	const u8 *b = p;
	u32 c = ~crc;

	crc_init();
	while (n && ((u32)b & 3)) {
		c = crc8t[0][(c ^ *b++) & 0xff] ^ (c >> 8);
		n--;
	}
	while (n >= 8) {
		u32 lo = *(const u32 *)b ^ c, hi = *(const u32 *)(b + 4);

		c = crc8t[7][lo & 0xff] ^ crc8t[6][(lo >> 8) & 0xff] ^ crc8t[5][(lo >> 16) & 0xff] ^ crc8t[4][lo >> 24] ^
		    crc8t[3][hi & 0xff] ^ crc8t[2][(hi >> 8) & 0xff] ^ crc8t[1][(hi >> 16) & 0xff] ^ crc8t[0][hi >> 24];
		b += 8;
		n -= 8;
	}
	while (n--)
		c = crc8t[0][(c ^ *b++) & 0xff] ^ (c >> 8);
	return ~c;
}

/* Synthetic 8-bit source (v2): x[i] = clamp(sine[i mod period] + noise(i)), sine[j] = 128 + round(amp·sin(2π j/period))
 * (integer parabolic sine with the usual correction, error < 0.1 % of amp), noise(i) = triangular ±noise from a hash of i.
 * A pure function of i (resends match), exactly periodic; host/dpos2 proto2.synth_samples is the same. The sine part is a
 * table of one period when period <= SYN_TAB, otherwise computed per sample. */
#define SYN_TAB 4096u
static short syn_tab[SYN_TAB];

static s32 syn_sine(u32 j)
{
	s32 p = (s32)(j * st.syn_step) >> 16, a = p < 0 ? -p : p, y;

	y = (4 * p * (32768 - a)) >> 15;
	a = y < 0 ? -y : y;
	y += ((((y * a) >> 15) - y) * 7373) >> 15;
	return 128 + (((s32)st.syn_amp * y + 16384) >> 15);
}

static void syn_init(void)
{
	u32 j;

	if (st.syn_period <= SYN_TAB)
		for (j = 0; j < st.syn_period; j++)
			syn_tab[j] = (short)syn_sine(j);
}

static void synth_fill(u8 *dst, u32 i, u32 n)
{
	const u32 per = st.syn_period, nz = st.syn_noise, tab = per <= SYN_TAB;
	u32 j = i % per, k;

	for (k = 0; k < n; k++, i++) {
		s32 v = tab ? syn_tab[j] : syn_sine(j);

		if (nz) {
			u32 h = i * 0x9E3779B1u;

			h ^= h >> 15; h *= 0x85EBCA77u; h ^= h >> 13;
			v += (s32)((((h & 0xFFFFu) + (h >> 16)) * nz) >> 16) - (s32)nz;
		}
		dst[k] = (u8)(v < 0 ? 0 : v > 255 ? 255 : v);
		if (++j == per)
			j = 0;
	}
}

/* Up to max byte samples from first on; 0 = source exhausted. */
static u32 src_bytes(u8 *dst, u64 first, u32 max)
{
	u32 n = max;

	if (st.total_samples && st.total_samples - first < n)
		n = (u32)(st.total_samples - first);
	if (st.source == SRC_BUFFER) {
		memcpy(dst, (const void *)(st.buf_addr + (u32)first), n);
		st.copy_bytes += n;
	}
	else
		synth_fill(dst, (u32)first, n);
	return n;
}

/* Rice payload: whole packets, each as many 64-sample blocks (≤ 16) as still fit, so the block is nearly full;
 * every packet starts with history 0 and its own header (seq = first sample / 64). Returns bytes, *nsamp samples. */
static u32 rice_fill(u8 *d, u64 first, u32 *nsamp)
{
	u32 plen = 0, ns = 0;

	while (st.pay_max - plen >= 8) {                    /* header + one block + END need ≥ 8 bytes */
		u32 cap = st.pay_max - plen;
		if (cap > DPS2_PAYLOAD)
			cap = DPS2_PAYLOAD;                         /* st.pkt holds one UDP-sized packet */
		const u8 *x = st.sbuf;
		u32 n, used, k, t;

		if (st.source == SRC_BUFFER) {          /* straight from DRAM, no copy */
			n = RICE_PKT_SAMPLES;
			if (st.total_samples - (first + ns) < n)
				n = (u32)(st.total_samples - (first + ns));
			x = (const u8 *)(st.buf_addr + (u32)(first + ns));
		} else {
			n = src_bytes(st.sbuf, first + ns, RICE_PKT_SAMPLES);
		}
		if (!n)
			break;
		t = time_us();
		k = rice_packet_fit(&st.rc, x, n, (u32)((first + ns) >> 6), (u8 *)st.pkt, cap, &used);
		st.enc_us += time_us() - t;
		if (!used)
			break;
		memcpy(d + plen, st.pkt, k);
		plen += k;
		ns += used;
	}
	*nsamp = ns;
	return plen;
}

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

/* Event EV_GAP (events.h) for a kind-3 block: u8 stream id, u8 cause (1 overwritten, 2 overflow, 3 rate change), u16 0,
 * u64 first sample, u32 samples. */
static void ev_gap(u32 cause, u64 first, u32 n)
{
	u8 e[16];

	e[0] = (u8)st.id; e[1] = (u8)cause; e[2] = e[3] = 0;
	put32(e + 4, (u32)first); put32(e + 8, (u32)(first >> 32));
	put32(e + 12, n);
	ev_post(EV_GAP, e, sizeof e);
}

static u32 gapbuf[USB_GAPS][512 / 4] __attribute__((aligned(64)));   /* kind-3 blocks and zero-copy bounce heads */
/* Each entry is reused only after the USB job that sends it is done (review № 12): its ticket; usb_step takes at most one
 * entry per pass and stops when the next one is still in flight. */
static u32 gap_tk[USB_GAPS], gap_cur;
static u8 gap_used[USB_GAPS];

static int gap_free(void)
{
	u32 i = st.gap_i % USB_GAPS;
	return !gap_used[i] || (s32)(usb_data_done() - gap_tk[i]) >= 0;
}

static u8 *gap_take(void)
{
	gap_cur = st.gap_i++ % USB_GAPS;
	return (u8 *)gapbuf[gap_cur];
}

static void gap_sent(void)                      /* right after the usb_data_send of the entry */
{
	gap_tk[gap_cur] = usb_data_queued();
	gap_used[gap_cur] = 1;
}

/* Frame sources: the CSI ring (live) or the R2 record (p2rec.c, kept in memory). */
#define FRAMES_SRC(s) ((s) == SRC_CSI || (s) == SRC_REC)
static int fr_get(u32 *a, u32 *l, u32 *no) { return st.source == SRC_REC ? p2_frame_get(a, l, no) : csi_ring_get(a, l, no); }
static void fr_release(void)
{
	st.frames_out++;                            /* flowctl.c: the frames taken before a step down are gone */
	if (st.source == SRC_REC)
		p2_frame_release();
	else
		csi_ring_release();
}

static u32 oldest(void)
{
	return st.next_seq > ring_slots ? st.next_seq - ring_slots : 0;
}

static u8 *slot(u32 seq)
{
	return ring + (seq % ring_slots) * st.slot_sz;
}

static void hdr(u8 *b, u32 kind, u32 bits, u32 seq, u64 first, u32 nsamp, u32 plen)
{
	put32(b, DPS2_MAGIC);
	b[4] = (u8)st.id; b[5] = (u8)kind; b[6] = (u8)st.codec; b[7] = (u8)bits;
	put32(b + 8, seq);
	put32(b + 12, (u32)first); put32(b + 16, (u32)(first >> 32));
	put32(b + 20, nsamp);
	put32(b + 24, plen);
	/* arg3 bit 12 (USB): data blocks carry the CRC of the header only — on every path, not only the zero-copy one (review of
	 * d910eef: copy path blocks with a full CRC all failed the PC's header-only check) */
	put32(b + 28, kind == K_DATA && st.nocrc ? crc_cont(0, b, 28) : crc_cont(crc_cont(0, b, 28), b + DPS2_HDR, plen));
}

/* Data block header for block seq: payload = a[0..na) then c[0..nc) (not behind the header in memory). */
static void hdr2(u8 *b, u32 seq, u64 first, u32 nsamp, const u8 *a, u32 na, const u8 *c, u32 nc)
{
	u32 t = time_us(), crc;

	put32(b, DPS2_MAGIC);
	b[4] = (u8)st.id; b[5] = K_DATA; b[6] = (u8)st.codec; b[7] = (u8)st.bits;
	put32(b + 8, seq);
	put32(b + 12, (u32)first); put32(b + 16, (u32)(first >> 32));
	put32(b + 20, nsamp);
	put32(b + 24, na + nc);
	crc = crc_cont(0, b, 28);
	if (!st.nocrc)                              /* nocrc: the header only (USB has its own CRC16 per packet) */
		crc = crc_svc(crc_svc(crc, a, na), c, nc);
	put32(b + 28, crc);
	st.crc_us += time_us() - t;
}

/* Header of a zero-copy block: payload = a[0..na) then c[0..nc) (not behind the header in memory). */
static void zc_hdr(u8 *b, u64 first, u32 nsamp, const u8 *a, u32 na, const u8 *c, u32 nc)
{
	hdr2(b, st.next_seq, first, nsamp, a, na, c, nc);
	put32(slot(st.next_seq), 0);                /* not in the resend ring: a resend gets a kind-3 block (reason 1) … */
	if (st.source == SRC_REC)
		p2_note_block(st.next_seq, first, na + nc);   /* … except from the R2 record, which is kept */
	st.next_seq++;
	st.zc_blocks++;
}

/* T-005b: the block made by zc_hdr was refused by the USB queue: take its number back (nothing went out, the PC sees no
 * hole); the caller sends the same data another way under the same number (review SEC-T-005 № 3). */
static void zc_unhdr(void)
{
	st.next_seq--;
	st.zc_blocks--;
}

/* R2 resend on USB: the block again from the record (512-byte head + the rest straight from it); same header and payload. */
static int rec_resend_usb(u32 s)
{
	const u8 *d;
	u32 plen, n0, m;
	u64 first;
	u8 *g;

	if (!p2_block_locate(s, &d, &plen, &first))
		return 0;
	g = gap_take();
	n0 = plen < 512 - DPS2_HDR ? plen : 512 - DPS2_HDR;
	m = plen - n0;
	memcpy(g + DPS2_HDR, d, n0);
	if (n0 < 512 - DPS2_HDR)
		memset(g + DPS2_HDR + n0, 0, 512 - DPS2_HDR - n0);
	hdr2(g, s, first, st.codec == CODEC_RICE_FPGA ? 0 : plen, d, n0, d + n0, m);
	usb_data_send(g, 512);
	gap_sent();
	if (m)                                      /* past m (≤ 511 bytes): the frame's tail prefix — zeros, then the next
						 * frame's header area; only padding, the PC skips it (review № 11) */
		usb_data_send_nc(d + n0, (m + 511) & ~511u);
	st.resent++;
	st.bytes += 512 + ((m + 511) & ~511u);
	return 1;
}

/* R2 resend on ESP (ring slot already overwritten): rebuild the block from the record. */
static int rec_resend_copy(u32 s, u8 *g)
{
	const u8 *d;
	u32 plen, i;
	u64 first;

	if (!p2_block_locate(s, &d, &plen, &first) || plen > DPS2_PAYLOAD)
		return 0;
	memcpy(g + DPS2_HDR, d, plen);
	for (i = plen; i & 3; i++)
		g[DPS2_HDR + i] = 0;
	hdr(g, K_DATA, st.bits, s, first, st.codec == CODEC_RICE_FPGA ? 0 : plen, plen);
	return 1;
}

static u32 blk_words(const u8 *b)
{
	return (DPS2_HDR + ((get32(b + 24) + 3) & ~3u)) / 4;
}

/* A new block in the ring; payload already at b + 32 (plen bytes), padding zeroed here. */
static u8 *seal(u8 *b, u32 kind, u32 bits, u64 first, u32 nsamp, u32 plen)
{
	u32 i;

	for (i = plen; i & 3; i++)
		b[DPS2_HDR + i] = 0;
	if (st.transport == TRANSPORT_USB)          /* the PC skips to the next 512 boundary after each block */
		for (i = (plen + 3) & ~3u; (DPS2_HDR + i) & 511; i += 4)
			*(u32 *)(b + DPS2_HDR + i) = 0;
	hdr(b, kind, bits, st.next_seq, first, nsamp, plen);
	st.next_seq++;
	return b;
}

static char *u64dec(char *b, u64 v)           /* b: ≥ 21 bytes */
{
	char t[21];
	int n = 0;

	do {
		t[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	for (int i = 0; i < n; i++)
		b[i] = t[n - 1 - i];
	b[n] = 0;
	return b;
}

static u8 *json_block(u32 kind)
{
	u8 *b = slot(st.next_seq);
	char *t = (char *)b + DPS2_HDR;
	int n;

	if (kind == K_DESC) {
		static const char *const srcn[] = { "pattern", "buffer", "synth", "csi", "rec" };
		int m;

		n = ksnprintf(t, DPS2_PAYLOAD, "{\"v\":1,\"stream\":%u,\"source\":\"%s\",\"bits\":%u,\"codec\":\"%s\",\"sample_rate\":%u,"
			      "\"sample\":\"%s\",\"block_payload\":%u,\"ring_blocks\":%u,\"core\":\"%s\",\"transport\":\"%s\"", st.id, srcn[st.source],
			      st.bits, st.codec == CODEC_RICE ? "rice" : st.codec == CODEC_RICE_FPGA ? "rice-fpga" : "raw",
			      st.g_n ? st.g_src / (st.g_n << st.dec_log2) :   /* G segments per second */
			      FRAMES_SRC(st.source) ? st.src_rate >> st.dec_log2 : 0u,
			      st.source == SRC_PATTERN ? "u32 counter +1 per sample from 0" :
			      st.codec == CODEC_RICE ? "B-bit code q (8-bit scale q<<(8-B))" : "byte", st.zc_max, ring_slots,
			      CORE_VERSION, st.transport == TRANSPORT_USB ? "usb" : "esp-udp");
		if (n > 0 && (st.codec == CODEC_RICE || st.codec == CODEC_RICE_FPGA) && (m = ksnprintf(t + n, DPS2_PAYLOAD - (u32)n,
				",\"rice\":{\"B\":%u,\"order\":%u,\"mid\":%u,\"block\":64,\"packet_blocks\":%u,"
				"\"format\":\"%s\"}", st.rc.bits, st.rc.order, st.g_n ? st.mid16 : st.rc.mid,
				st.codec == CODEC_RICE_FPGA ? (st.rk2 ? 16u : 256u) : 16u,
				st.codec == CODEC_RICE_FPGA && st.rk2 ? "v2" : "fpga/scope9/rice_enc.md")) > 0)
			n += m;
		if (n > 0 && st.g_n && (m = ksnprintf(t + n, DPS2_PAYLOAD - (u32)n,
				",\"dec\":{\"block\":\"G\",\"mode\":\"%s\",\"n\":%u,\"sh\":%u,\"ow\":%u,\"two_channels\":%s,"
				"\"channel\":\"A\",\"source_rate\":%u,\"elements_per_segment\":%u,\"element\":\"u16 mod 2^B\"}",
				st.g_mode == 0 ? "pick" : st.g_mode == 1 ? "minmax" : st.g_mode == 2 ? "mean" : "sums", st.g_n << st.dec_log2, st.g_sh,
				st.g_ow, st.g_two ? "true" : "false", st.g_src,
				st.g_mode == 1 ? 2u : st.g_mode == 3 ? 5u : 1u)) > 0)
			n += m;
		if (n > 0 && st.source == SRC_CSI && (m = ksnprintf(t + n, DPS2_PAYLOAD - (u32)n,
				",\"csi\":{\"mode\":%u,\"lane\":%u,\"counter\":%u,\"frame_lines\":%u,\"line_bytes\":%u,"
				"\"offsets\":\"bytes of the FPGA stream\"}", st.csi_mode, (st.csi_mode >> 4) & 7, (st.csi_mode >> 1) & 1,
				st.csi_lines, CSI_LINE)) > 0)
			n += m;
		if (n > 0 && st.source == SRC_CSI) {
			char si[21];
			if (st.g_n)                         /* G: N in the FPGA; indices are bytes of the compressed stream */
				m = ksnprintf(t + n, DPS2_PAYLOAD - (u32)n, ",\"flow\":{\"policy\":\"%s\",\"decimation\":%u,"
					      "\"decimation_mode\":\"G\",\"decimation_max\":%u,\"source_rate\":%u,\"byte_index\":%s,"
					      "\"change\":%u,\"pause_us\":%u,\"pause_note\":\"no samples were captured during the pause before "
					      "byte_index (FPGA stream restart)\"}", st.policy ? "auto" : "gaps", st.g_n << st.dec_log2,
					      st.g_n << st.dec_max_log2, st.g_src, u64dec(si, st.desc_index),
					      st.changes, st.changes ? st.g_pause_us : 0u);
			else
			m = ksnprintf(t + n, DPS2_PAYLOAD - (u32)n, ",\"flow\":{\"policy\":\"%s\",\"decimation\":%u,\"decimation_mode\":\"%s\","
				      "\"decimation_max\":%u,\"source_rate\":%u,\"sample_index\":%s,\"change\":%u}",
				      st.policy ? "auto" : "gaps", 1u << st.dec_log2, st.dec_pick ? "pick" : "mean",
				      1u << st.dec_max_log2, st.src_rate, u64dec(si, st.desc_index), st.changes);
			if (m > 0)
				n += m;
		}
		if (n > 0 && (u32)n < DPS2_PAYLOAD && st.source == SRC_REC)
			n += p2_desc_json(t + n, DPS2_PAYLOAD - (u32)n);   /* 0 if it does not fit (SEC-W-3 № 5) */
		if (n > 0 && st.source == SRC_SYNTH && (m = ksnprintf(t + n, DPS2_PAYLOAD - (u32)n,
				",\"synth\":{\"amp\":%u,\"noise\":%u,\"period\":%u,\"step\":%u}", st.syn_amp, st.syn_noise,
				st.syn_period, st.syn_step)) > 0)
			n += m;
		if (n > 0 && st.nocrc && (m = ksnprintf(t + n, DPS2_PAYLOAD - (u32)n, ",\"data_crc\":\"header\"")) > 0)
			n += m;                             /* data blocks: CRC of the 28 header bytes only (arg3 bit 12, USB) */
		if (n > 0 && st.xf && (u32)n < DPS2_PAYLOAD - 12) {
			memcpy(t + n, ",\"xform\":", 9);
			m = xform_describe(t + n + 9, DPS2_PAYLOAD - 2 - (u32)n - 9);
			if (m > 0)
				n += 9 + m;
		}
		if (n > 0 && st.desc_fn && (u32)n < DPS2_PAYLOAD - 2) {
			t[n] = ',';
			m = st.desc_fn(t + n + 1, DPS2_PAYLOAD - 2 - (u32)n);
			if (m > 0 && (u32)(n + 1 + m) < DPS2_PAYLOAD - 1)
				n += 1 + m;
		}
		if (n > 0 && (u32)n < DPS2_PAYLOAD - 1)
			t[n++] = '}';
	} else
	{
		char ns[21], pb[21], ie[21];             /* u64: at 118.75 MS/s a u32 wraps in 36 s (review of 60d4d9e) */
		n = ksnprintf(t, DPS2_PAYLOAD, "{\"v\":1,\"stream\":%u,\"end\":true,\"blocks\":%u,\"samples\":%s,\"resent\":%u,"
			      "\"payload_bytes\":%s,\"encode_us\":%u,\"lost_frames\":%u,\"rate_changes\":%u,\"decimation\":%u,"
			      "\"marks\":%u,\"sample_index_end\":%s}", st.id, st.next_seq + 1, u64dec(ns, st.next_sample), st.resent,
			      u64dec(pb, st.pay_bytes), st.enc_us, st.csi_lost_frames, st.changes, 1u << st.dec_log2, st.marks,
			      u64dec(ie, FRAMES_SRC(st.source) ? st.out_next : st.next_sample));
	}
	if (n < 0)
		n = 0;
	if ((u32)n > DPS2_PAYLOAD - 1)
		n = DPS2_PAYLOAD - 1;
	return seal(b, kind, st.bits, 0, 0, (u32)n);
}

/* ---- R3 flow control (docs/51 1.6): honest gaps or automatic decimation, decided at frame boundaries ----
 * The decisions are flowctl.c (T-035: start at the N whose worst output fits the channel, one step down as soon as the
 * backlog leaves one frame of margin, steps up only after a calm hold and when the doubled output fits 85 % of the measured
 * capacity). Each change: a kind-3 block (reason 3: u32 3, u32 old N, u32 new N, u32 next frame; first_sample = output
 * index where the new rate starts) and a new kind-1 description (flow.decimation, sample_rate, sample_index). Output sample
 * indices count samples at the rate in force. Raw: the CPU decimates a whole frame when it takes it, so a change applies
 * from the next frame taken and no sample is lost (n_samples 0). G: the FPGA stream restarts (g_restart, a pause). */

/* STREAM_OPEN, source csi, once g_n / g_src are known (any policy: STREAM_STAT [35] = the start capacity). Policy 1 starts
 * at the N whose worst output fits the channel (never below the asked start N); the first kind-1 description carries it,
 * no kind-3 block (T-035). */
static void flow_init(u32 transport)
{
	struct fc_cfg c;

	c.src = st.g_n ? st.g_src : st.src_rate;    /* raw: one lane of 8 at the sample rate in force (TB_SET, T-033), bytes/s */
	c.g_n = st.g_n;
	c.max_log2 = st.dec_max_log2;
	c.cap0 = transport == TRANSPORT_USB ? 45000000u : 8000000u;   /* r1/r2: USB 45–47, Wi-Fi 8.3 MB/s */
	fc_init(&st.fc, &c, st.dec_log2, time_ms());
	if (st.policy == 1)
		st.dec_log2 = st.fc.log2;
}

static void flow_step(void)
{
	struct csi_ring_stat rs;
	struct fc_in in;
	u32 n0 = st.dec_log2;

	if (st.policy != 1 || st.pend || st.g_rs)
		return;
	csi_ring_stat(&rs);
	in.now = time_ms();
	in.nslots = rs.nslots;
	in.ready = rs.ready;
	in.taken = rs.taken;
	in.lost = rs.lost;
	in.sent = st.frames_out;
	in.bytes = (u32)st.bytes;
	in.cpu_us = st.dec_us + st.crc_us + st.copy_us;
	if (!fc_step(&st.fc, &in))
		return;
	st.dec_log2 = st.fc.log2;
	st.pend_old = n0;
	st.changes++;
	if (st.g_n) {                               /* G: the FPGA stream must restart; blocks follow the restart (g_restart) */
		u64 vs = csi_ring_vs_ticks();           /* the frame being written at the stop is lost: the pause starts at its VSYNC */
		csi_ring_stop();                        /* no new frames; the ones captured stay readable (csi_ring_get) */
		fm_stream(0);                           /* and the FPGA stream off at once (the bus is ours again after the stop) */
		st.g_t_stop = vs ? vs : time_ticks();
		st.g_rs = 1;
	} else
		st.pend = 2;
}

/* G restart (csi_next, between frames): once every captured frame is sent and the USB queue is empty, set G to the new N
 * and start the stream and the ring again. The compressed byte stream gets a 4-byte hole in its offsets (the PC decoder
 * starts a new run there and finds the first packet header), then kind 3 reason 3 (u32 3, old N, new N, pause µs:
 * nothing was captured during the pause) and a kind 1 with the new rate follow. 1 = restarted, 0 = still draining. */
static void csi_off(void);

static int g_restart(void)
{
	u32 e, ns = csi_ring_slots_fit(st.csi_lines);

	if (st.csi_len || st.zc_t != st.zc_h)
		return 0;
	if (!usb_data_idle())                       /* T-021b: wait; a PC that stopped reading closes the stream (usb_orphan, 8 s) */
		return 0;
	fm_dec_set(st.g_mode, st.g_n << st.dec_log2, st.g_sh, st.g_ow, (int)st.g_two);
	fm_stream((u8)st.csi_mode);
	csi_ring_set_rate(csi_stream_rate(ms5351_clk0_mhz()));   /* W-3: frame period from the actual clock (fpga_csi.h) */
	e = fm_dec_err() == 1 ? 1u : (u32)csi_ring_start(st.csi_lines, ns);   /* G's error shows at stream on (dstart) */
	st.g_pause_us = (u32)((time_ticks() - st.g_t_stop) / 24u);
	st.g_rs = 0;
	if (e) {                                    /* cannot run at the new N: everything off, a kind-3 block says so, the end */
		csi_off();
		st.g_fail = 1;
		return 1;
	}
	st.csi_expect = 0;                          /* the ring counts frames from 0 again */
	st.zc_h = st.zc_t = 0;
	fc_ring_restart(&st.fc, st.frames_out);     /* T-035: a new backlog at the new N */
	st.out_next += 4;                           /* run break for the PC decoder */
	st.pend = 2;
	return 1;
}

/* The pending rate-change blocks, one per call (0 = none). Made in the ring (resendable). */
static u8 *flow_block(void)
{
	u8 *b, *g;

	if (st.g_fail) {                            /* kind 3 reason 5: u32 5, old N, refused N, pause µs; then the end block */
		st.g_fail = 0;
		b = slot(st.next_seq);
		g = b + DPS2_HDR;
		put32(g, 5);
		put32(g + 4, st.g_n << st.pend_old);
		put32(g + 8, st.g_n << st.dec_log2);
		put32(g + 12, st.g_pause_us);
		st.state = ST_END;
		ev_gap(5, st.out_next, 0);
		return seal(b, K_GAP, st.bits, st.out_next, 0, 16);
	}

	if (st.pend == 2) {
		b = slot(st.next_seq);
		g = b + DPS2_HDR;
		put32(g, 3);
		put32(g + 4, st.g_n ? st.g_n << st.pend_old : 1u << st.pend_old);
		put32(g + 8, st.g_n ? st.g_n << st.dec_log2 : 1u << st.dec_log2);
		put32(g + 12, st.g_n ? st.g_pause_us : st.csi_expect);   /* G: µs without capture during the restart */
		st.pend = 1;
		ev_gap(3, st.out_next, 0);
		return seal(b, K_GAP, st.bits, st.out_next, 0, 16);
	}
	if (st.pend == 1) {
		st.pend = 0;
		st.desc_index = st.out_next;
		return json_block(K_DESC);
	}
	return 0;
}

/* In place: N bytes → 1 (mean rounded, or the first); then clean, so no dirty line stays over the capture buffer. */
static u32 decimate(u8 *d, u32 len)
{
	u32 sh = st.dec_log2, n, t;

	if (!sh || st.g_n)                          /* G: dec_log2 scales N in the FPGA, the CPU keeps the bytes */
		return len;
	t = time_us();
	n = decim_inplace(d, len, sh, (int)st.dec_pick);   /* decim.c: 16 outputs per step (NEON), was a byte loop (r2b) */
	dcache_clean(d, n);
	st.dec_us += time_us() - t;
	st.copy_bytes += n;                          /* CPU-written payload */
	return n;
}

/* Next CSI frame: 0 = none, 1 = frame in st.csi_* (decimated), else a block to send first (kind 3: lost frames, or the
 * rate-change blocks). A gap leaves the frame taken; the next call returns it. */
static void csi_bad_mark(void);

static u8 *csi_next(int *have)
{
	u8 *b;

	*have = 0;
	if (st.csi_len) {
		*have = 1;
		return 0;
	}
	if ((b = flow_block()) != 0)
		return b;
	flow_step();
	if ((b = flow_block()) != 0)
		return b;
	if (st.g_rs) {                              /* G restart: drain what was captured, then restart */
		struct csi_ring_stat rs;
		csi_ring_stat(&rs);
		if (!rs.ready) {
			if (!g_restart())
				return 0;
			return flow_block();                /* kind 3 reason 3 (or nothing when the stream ends) */
		}
	}
	if (!fr_get(&st.csi_addr, &st.csi_full, &st.csi_no))
		return 0;
	st.csi_off = 0;
	st.csi_len = decimate((u8 *)st.csi_addr, st.csi_full);
	if (st.csi_no != st.csi_expect) {
		u32 lost = st.csi_no - st.csi_expect;
		u64 ns = (u64)lost * st.csi_len;
		b = slot(st.next_seq);
		put32(b + DPS2_HDR, 2);
		put32(b + DPS2_HDR + 4, st.csi_expect);
		put32(b + DPS2_HDR + 8, st.csi_no);
		put32(b + DPS2_HDR + 12, st.csi_len);
		st.csi_lost_frames += lost;
		ev_gap(2, st.xf ? st.xf_out : st.out_next, st.xf ? 0 : ns > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)ns);
		b = st.xf ? seal(b, K_GAP, st.bits, st.xf_out, 0, 16) :   /* converted output: no index room for the hole */
		    seal(b, K_GAP, st.bits, st.out_next, ns > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)ns, 16);
		st.out_next += ns;
		st.csi_expect = st.csi_no;
		st.csi_out0 = st.out_next;
		csi_bad_mark();
		return b;
	}
	st.csi_out0 = st.out_next;
	csi_bad_mark();
	*have = 1;
	return 0;
}

static void csi_frame_done(void)
{
	st.out_next = st.csi_out0 + st.csi_len;
	st.csi_len = 0;
	st.csi_expect = st.csi_no + 1;
}

/* CSI source (copy path, ESP): the next piece of the frame; 0 = nothing ready yet (not the end). Offsets/samples count
 * output samples (raw: 1 byte = 1 sample at the rate in force; FPGA Rice: bytes of the compressed stream, N = 1). */
/* Conversions (docs/61 §4): input avail bytes from in (stream input index first_in) → d, at most room bytes, in runs of
 * ≤ XF_CHUNK sized so the worst case fits. → output bytes; *used input bytes taken, *ns output samples. */
static u32 xf_fill(u8 *d, u32 room, const u8 *in, u32 avail, u64 first_in, u32 *used, u32 *ns)
{
	u32 plen = 0, u = 0, o = 0;

	while (u < avail) {
		u32 n = avail - u < XF_CHUNK ? avail - u : XF_CHUNK, k, os = 0;
		while (n && xform_out_max(n) > room - plen)
			n >>= 1;
		if (!n)
			break;
		k = xform_run(in + u, n, first_in + u, d + plen, &os);
		if (!k && !os && xform_error())
			break;                              /* stopped: this input is not taken (the gap block says from where) */
		plen += k;
		o += os;
		u += n;
	}
	*used = u;
	*ns = o;
	return plen;
}

/* One converted block: first = index of its first OUTPUT sample (u8/Q4/µV, and Rice too: the block is codec 1 — whole
 * packets, the PC puts the decoded samples at first_sample, dps2usb.c d2u_to_npy). T-029b (r5): Rice used the byte of the
 * compressed stream as codec 3 does — the blocks overlapped on the PC (r4 p4 xform: 429 008 of 1 048 576). */
static u8 *xf_seal(u8 *b, u32 plen, u32 ns)
{
	u64 first = st.xf_out;

	st.xf_out += ns;
	st.pay_bytes += plen;
	return seal(b, K_DATA, st.bits, first, ns, plen);
}

/* The conversions stopped (settings changed and the calibration has nothing for them, xform_error): one gap block, kind 3
 * cause 4 "xform stopped" (u32 4, u64 input index of the source where it stopped, u32 0), EV_GAP, then the stream ends
 * (state END: the end block follows). 0 when the conversions run. */
static u8 *xf_stop_block(void)
{
	u8 *b, *g;

	if (!st.xf || !xform_error())
		return 0;
	if (st.xf_stopped) {
		st.state = ST_END;
		return 0;
	}
	st.xf_stopped = 1;
	b = slot(st.next_seq);
	g = b + DPS2_HDR;
	put32(g, 4);
	put32(g + 4, (u32)st.next_sample);
	put32(g + 8, (u32)(st.next_sample >> 32));
	put32(g + 12, 0);
	ev_gap(4, st.xf_out, 0);
	return seal(b, K_GAP, st.bits, st.xf_out, 0, 16);
}

int stream_uses_xform(void) { return stream_running() && st.xf; }

static u8 *csi_block(void)
{
	u8 *b, *d;
	u32 plen;
	int have;

	for (;;) {                                  /* xform: a piece may give no output yet (decimation carry) — next piece */
	if ((b = xf_stop_block()) != 0 || st.xf_stopped)
		return b;

	if ((b = csi_next(&have)) != 0 || !have)
		return b;
	b = slot(st.next_seq);
	d = b + DPS2_HDR;
	if (!st.xf)
		break;
	{                                           /* conversions: input from the frame, output into the ring slot */
		u32 used, ns;
		plen = xf_fill(d, st.pay_max, (const u8 *)(st.csi_addr + st.csi_off), st.csi_len - st.csi_off,
			       (u64)st.csi_no * st.csi_full + st.csi_off, &used, &ns);   /* INPUT index of the source (frame no ×
			                                                         bytes; independent of output index, gaps, decimation) */
		st.next_sample += used;
		st.csi_off += used;
		if (st.csi_off >= st.csi_len) {
			fr_release();
			csi_frame_done();
		}
		if (plen)
			return xf_seal(b, plen, ns);
	}
	}
	plen = st.csi_len - st.csi_off;
	if (plen > st.pay_max)
		plen = st.pay_max;
	{
		u32 t = time_us();
		memcpy(d, (const void *)(st.csi_addr + st.csi_off), plen);
		st.copy_us += time_us() - t;            /* in the CPU share of the step-up check (Wi-Fi copies every frame) */
	}
	st.copy_bytes += plen;
	if (st.source == SRC_REC)
		p2_note_block(st.next_seq, st.csi_out0 + st.csi_off, plen);
	b = seal(b, K_DATA, st.bits, st.csi_out0 + st.csi_off, st.codec == CODEC_RICE_FPGA ? 0 : plen, plen);
	st.pay_bytes += plen;
	st.next_sample += plen;
	st.csi_off += plen;
	if (st.csi_off >= st.csi_len) {
		fr_release();
		csi_frame_done();
	}
	return b;
}

/* Kind-4 mark (45 §0.6): u32 type, u32 frac (1/256 sample), u32 arg, u32 0; first_sample = sample index. Events from the
 * core (type 0x100+) at the current output position; trigger marks need an FPGA source in the stream (scope9; scope8 has
 * none — STREAM_OPEN with marks asked answers E_UNSUPPORTED). Queued in the ring; sent with the next blocks. */
#define MARKQ 8u
static struct { u32 type, frac, arg; u64 at; } markq[MARKQ];
static u32 mark_h, mark_t;

/* Output index of byte off of source frame f (CSI ring or R2 record): frames not taken yet follow at the rate in force;
 * lost frames keep their indices (gap blocks), so frame numbers map straight to indices. */
static u64 frame_index(u32 f, u32 off)
{
	u32 flen = (st.csi_lines * CSI_LINE) >> st.dec_log2;

	off >>= st.dec_log2;
	if (st.csi_len && f == st.csi_no)
		return st.csi_out0 + off;
	if ((s32)(f - st.csi_expect) >= 0)
		return st.out_next + (u64)(f - st.csi_expect) * flen + off;
	return st.out_next;                         /* already sent: the earliest place still to come */
}

static int mark_at(u32 type, u32 arg, u64 at)
{
	if (!ring || st.state != ST_DATA || mark_h - mark_t >= MARKQ)
		return 0;
	markq[mark_h % MARKQ].type = type;
	markq[mark_h % MARKQ].frac = 0;
	markq[mark_h % MARKQ].arg = arg;
	markq[mark_h % MARKQ].at = at;
	mark_h++;
	return 1;
}

int stream_mark(u32 type, u32 arg)
{
	u32 f, off;

	if (st.source == SRC_CSI && csi_ring_now(&f, &off))   /* the sample being captured now (± one poll gap) */
		return mark_at(type, arg, frame_index(f, off));
	if (st.source == SRC_REC)                   /* uploading a record: the place being sent */
		return mark_at(type, arg, st.csi_len ? st.csi_out0 + st.csi_off : st.out_next);
	return mark_at(type, arg, st.next_sample);
}

int stream_mark_frame(u32 type, u32 arg, u32 frame_no, u32 byte_off)
{
	if (!FRAMES_SRC(st.source))
		return 0;
	return mark_at(type, arg, frame_index(frame_no, byte_off));
}

/* The frame just taken had a CSI FIFO overflow while written (review № 9): a kind-4 mark 0x103 at its first sample,
 * arg = frame number — the data there is suspect. */
static void csi_bad_mark(void)
{
	if (st.source != SRC_CSI || !(csi_ring_last_flags() & 1) || mark_h - mark_t >= MARKQ)
		return;
	markq[mark_h % MARKQ].type = 0x103;
	markq[mark_h % MARKQ].frac = 0;
	markq[mark_h % MARKQ].arg = st.csi_no;
	markq[mark_h % MARKQ].at = st.csi_out0;
	mark_h++;
}

static u8 *mark_block(void)
{
	u8 *b;

	if (mark_t == mark_h)
		return 0;
	b = slot(st.next_seq);
	put32(b + DPS2_HDR, markq[mark_t % MARKQ].type);
	put32(b + DPS2_HDR + 4, markq[mark_t % MARKQ].frac);
	put32(b + DPS2_HDR + 8, markq[mark_t % MARKQ].arg);
	put32(b + DPS2_HDR + 12, 0);
	b = seal(b, K_MARK, st.bits, markq[mark_t % MARKQ].at, 0, 16);
	mark_t++;
	st.marks++;
	return b;
}

static u32 usb_len(const u8 *b)
{
	return (DPS2_HDR + get32(b + 24) + 511) & ~511u;
}

/* ---- zero copy to USB (docs/51 1.1, fw/core/usb_musb.md "No copy") ----
 * The first block of a CSI frame: its header goes into the 32 bytes in front of the frame (CSI_PREFIX), one DMA job covers
 * header + frame + padding (the zeros after the frame). A frame longer than one job (> 42 lines): the next blocks start with a
 * 512-byte bounce head (header + the first 480 payload bytes, copied), then one job straight from the frame; the last job may
 * read up to 511 bytes past the frame end (the next slot's prefix: padding the PC skips). The buffer source: every block has
 * a bounce head; the tail of the buffer (< 512 bytes after the head) goes through bounce heads only (never past its end).
 * The CRC is the only CPU pass over the data (it reads, never writes). Frames go back to the CSI ring when the USB job that
 * carries their end is done (tickets). Data is not kept for STREAM_RESEND: a resend of such a block gets a kind-3 block. */
static void zc_release(void)
{
	while (st.zc_t != st.zc_h && (s32)(usb_data_done() - st.zc_tk[st.zc_t % CSI_RING_MAX]) >= 0) {
		fr_release();
		st.zc_t++;
	}
}

/* One block with a bounce head: header + n0 ≤ 480 bytes from d copied, then m bytes straight from d + n0 (sent as
 * job of ((m + 511) & ~511) bytes, so the memory up to there must be readable and m is whole packets unless overrun is ok). */
static void zc_bounce(const u8 *d, u32 n0, u32 m, u64 first, u32 nsamp, int nc)
{
	u8 *g = gap_take();

	memcpy(g + DPS2_HDR, d, n0);
	if (n0 < 512 - DPS2_HDR)
		memset(g + DPS2_HDR + n0, 0, 512 - DPS2_HDR - n0);
	st.copy_bytes += n0;
	zc_hdr(g, first, nsamp, d, n0, d + n0, m);
	usb_data_send(g, 512);
	gap_sent();
	st.bytes += 512;
	if (m) {
		u32 len = (m + 511) & ~511u;
		if (nc)
			usb_data_send_nc(d + n0, len);
		else
			usb_data_send(d + n0, len);
		st.bytes += len;
		st.direct_bytes += m;
	}
}

/* T-005 (r3, usb_musb.md §13): payload of the blocks of a CSI frame of f bytes sent with the header in place. Every block but
 * the last is P bytes with P + 32 ≡ 0 (mod 512) — the next header lands on the last 32 bytes of the block before, the jobs
 * have no padding — and the frame is split evenly (4 718 592 B: 18 × 248 800 + 240 192), so no short job at its end. */
#define ZC_P_MAX (USB_DATA_MAX - DPS2_HDR)      /* 261 600 */
static u32 zc_piece(u32 f)
{
	u32 n = (f + ZC_P_MAX - 1) / ZC_P_MAX;

	if (n <= 1)
		return f;
	return (((f + n - 1) / n + DPS2_HDR + 511) & ~511u) - DPS2_HDR;
}

/* T-005: csi_ring_get() invalidates the whole frame in the cache without servicing the USB queue: ~1 ns/B by the fit to r2e/r2f
 * (cycle/reports/T-005.md, usb_musb.md §13; not measured directly) = ~4.7 ms for a 768-line frame (4.7 MB), ~0.26 ms for 42
 * lines. Take a new frame only while the running job has enough left to cover that, or when the queue is nearly empty anyway.
 * Asked for: 1/16 of the frame in USB bytes (≈ 1.33 ns/B at 47 MB/s), but a job is at most 261 632 B, so capped at 3/4 of
 * USB_DATA_MAX = 196 224 B ≈ 4.17 ms: 42 lines are covered with room (16 128 B ≈ 0.34 ms), 768 lines are not — about 0.5 ms
 * of DMA idle per frame (~0.5 % at 768 lines) stays, seen in STREAM_STAT [37] (review SEC-T-005 № 2). */
static int zc_take_ok(void)
{
	u32 need;

	if (st.source != SRC_CSI || usb_data_space() + 2 >= USB_DATA_JOBS)
		return 1;
	need = st.csi_full / 16u;
	if (!need)
		need = (st.csi_lines ? st.csi_lines : 768u) * CSI_LINE / 16u;
	if (need > USB_DATA_MAX * 3u / 4u)
		need = USB_DATA_MAX * 3u / 4u;
	return usb_data_left() >= need;
}

/* CSI source on USB: 1 = a block went to the queue, 0 = nothing ready. Needs 2 free jobs. */
static int zc_csi(void)
{
	const u8 *d;
	u8 *b;
	u32 rest, plen;
	u64 first;
	int have;

	zc_release();
	if (!st.csi_len && st.zc_h - st.zc_t >= CSI_RING_MAX)
		return 0;
	if (!st.csi_len && !zc_take_ok())
		return 0;
	if ((b = csi_next(&have)) != 0) {           /* lost frames or a rate change: a block from the ring */
		usb_data_send(b, usb_len(b));
		st.bytes += usb_len(b);
		return 1;
	}
	if (!have)
		return 0;
	d = (const u8 *)(st.csi_addr + st.csi_off);
	rest = st.csi_len - st.csi_off;
	first = st.csi_out0 + st.csi_off;
	if (st.source == SRC_CSI) {                 /* T-005: header in place, one job per block, no copy */
		u32 hb[DPS2_HDR / 4], pc = zc_piece(st.csi_len), len;
		plen = rest < pc ? rest : pc;
		len = (DPS2_HDR + plen + 511) & ~511u;  /* the last job may read ≤ 480 B past the frame: next slot's prefix */
		int ok;
		if (!st.csi_off) {                      /* the header goes in front of the frame (CSI_PREFIX) */
			u8 *h = (u8 *)st.csi_addr - DPS2_HDR;
			zc_hdr(h, first, st.codec == CODEC_RICE_FPGA ? 0 : plen, d, plen, d, 0);
			dcache_clean(h, DPS2_HDR);
			ok = usb_data_send_nc(h, len);      /* decimate() cleaned what the CPU wrote */
		} else {                                /* on the last 32 B of the block before: written by the driver at the start */
			zc_hdr((u8 *)hb, first, st.codec == CODEC_RICE_FPGA ? 0 : plen, d, plen, d, 0);
			ok = usb_data_send_hp((u8 *)d - DPS2_HDR, len, hb);
		}
		if (ok) {
			st.bytes += len;
			st.direct_bytes += plen;
		} else {                                /* T-005b: refused (never with the queue checks of usb_step: a broken
			                                 * invariant, e.g. an address the driver does not allow) — the number back,
			                                 * the same data under it through a bounce head (the copy path, no alignment) */
			u32 n0 = plen < 512 - DPS2_HDR ? plen : 512 - DPS2_HDR;
			zc_unhdr();
			zc_bounce(d, n0, plen - n0, first, st.codec == CODEC_RICE_FPGA ? 0 : plen, 1);
		}
	} else if (!st.csi_off) {                   /* R2 record (kept for resends: never written): header in front of the frame */
		u8 *h = (u8 *)st.csi_addr - DPS2_HDR;
		u32 len;
		plen = rest < USB_DATA_MAX - DPS2_HDR ? rest : USB_DATA_MAX - DPS2_HDR;
		zc_hdr(h, first, st.codec == CODEC_RICE_FPGA ? 0 : plen, d, plen, d, 0);
		dcache_clean(h, DPS2_HDR);
		len = (DPS2_HDR + plen + 511) & ~511u;
		usb_data_send_nc(h, len);               /* decimate() cleaned what the CPU wrote */
		st.bytes += len;
		st.direct_bytes += plen;
	} else {
		u32 n0 = rest < 512 - DPS2_HDR ? rest : 512 - DPS2_HDR, m = rest - n0;
		if (m > USB_DATA_MAX)
			m = USB_DATA_MAX;
		plen = n0 + m;
		zc_bounce(d, n0, m, first, st.codec == CODEC_RICE_FPGA ? 0 : plen, 1);
	}
	st.frames++;
	st.pay_bytes += plen;
	st.next_sample += plen;
	st.csi_off += plen;
	if (st.csi_off >= st.csi_len) {             /* the frame goes back when its last job is done */
		st.zc_tk[st.zc_h++ % CSI_RING_MAX] = usb_data_queued();
		csi_frame_done();
	}
	return 1;
}

/* R1 segments (stream_open_mem): a kind-5 block where a segment starts (45 §0.6): u32 number, u32 time lo, u32 time hi
 * (48-bit stamp), u32 trigger fraction (1/256 sample); first_sample = its byte offset in the range, n_samples = its length.
 * Data blocks never cross a segment start. */
static u8 *seg_block(u64 first)
{
	u8 *b;
	const struct stream_seg *g;

	if (st.seg_i >= st.seg_n || first < segs[st.seg_i].off)
		return 0;
	g = &segs[st.seg_i++];
	b = slot(st.next_seq);
	put32(b + DPS2_HDR, g->no);
	put32(b + DPS2_HDR + 4, (u32)g->t48);
	put32(b + DPS2_HDR + 8, (u32)(g->t48 >> 32) & 0xFFFF);
	put32(b + DPS2_HDR + 12, g->frac256);
	return seal(b, K_SEG, st.bits, g->off, g->len, 16);
}

static u32 seg_room(u64 first, u32 max)
{
	if (st.seg_i < st.seg_n && segs[st.seg_i].off - first < max)
		max = (u32)(segs[st.seg_i].off - first);
	return max;
}

/* Raw buffer source on USB: 1 = a block queued, 0 = the buffer is done. */
static int zc_buf(void)
{
	u64 first = st.next_sample;
	u32 rest = (u32)(st.total_samples - first), n0, m;
	const u8 *d = (const u8 *)(st.buf_addr + (u32)first);
	u8 *b;

	if ((b = seg_block(first)) != 0) {
		usb_data_send(b, usb_len(b));
		st.bytes += usb_len(b);
		return 1;
	}
	if (!rest)
		return 0;
	rest = seg_room(first, rest);
	n0 = rest < 512 - DPS2_HDR ? rest : 512 - DPS2_HDR;
	m = rest - n0;
	if (m > USB_DATA_MAX)
		m = USB_DATA_MAX;
	if ((m & 511) && first + n0 + ((m + 511) & ~511u) > st.total_samples)
		m &= ~511u;                             /* never read past the buffer end (inside it the padding may overrun) */
	zc_bounce(d, n0, m, first, n0 + m, 0);
	st.frames++;
	st.pay_bytes += n0 + m;
	st.next_sample += n0 + m;
	return 1;
}

static void csi_off(void)
{
	if (!st.csi_on)
		return;
	csi_ring_stop();
	fm_stream(0);                               /* stream off */
	fm_rice(0, 0, 0);                           /* Rice off (raw stream again) */
	if (st.g_n || st.rk2)
		fm_stream_src_dec(0, 0);                /* scope9-S: the bus as the source again */
	fm_stream_lines(0);                         /* back to one frame per stream start (single captures after a ring) */
	cal_apply_pclk_mode(0);                     /* back to the FIFO PCLK of the calibration */
	st.csi_on = 0;
}

/* Next data block, or 0 when the source is exhausted. */
static u8 *data_block(void)
{
	u8 *b = slot(st.next_seq), *d = b + DPS2_HDR;
	u64 first = st.next_sample;
	u32 nsamp, plen, i;

	if ((b = mark_block()) != 0)
		return b;
	if ((b = xf_stop_block()) != 0 || st.xf_stopped)
		return b;
	b = slot(st.next_seq);
	d = b + DPS2_HDR;
	if (FRAMES_SRC(st.source))
		return csi_block();

	while (st.xf) {                             /* buffer / synth through the conversions (loop: decimation carry) */
		first = st.next_sample;
		u32 avail = (u32)(st.total_samples ? (st.total_samples - first < XF_CHUNK * 8u ? st.total_samples - first
		                                                                               : XF_CHUNK * 8u) : XF_CHUNK * 8u);
		u32 used = 0, ns = 0;
		const u8 *in;
		if (st.source == SRC_BUFFER) {
			u8 *sb = seg_block(first);          /* not into b: b is the slot the converted block goes to */
			if (sb)
				return sb;
			in = (const u8 *)(st.buf_addr + (u32)first);
		} else {
			if (avail > XF_CHUNK)
				avail = XF_CHUNK;
			synth_fill(xin, (u32)first, avail);
			in = xin;
		}
		if (!avail)
			return 0;
		plen = xf_fill(d, st.pay_max, in, avail, first, &used, &ns);
		st.next_sample += used;
		if (!used)
			return xform_error() ? xf_stop_block() : 0;   /* stopped: the gap block now */
		if (plen)
			return xf_seal(b, plen, ns);
	}
	if (st.codec == CODEC_RICE) {
		plen = rice_fill(d, first, &nsamp);
	} else if (st.source == SRC_PATTERN) {
		u32 *w = (u32 *)d;

		nsamp = st.pay_max / 4;
		if (st.total_samples && st.total_samples - first < nsamp)
			nsamp = (u32)(st.total_samples - first);
		for (i = 0; i < nsamp; i++)
			w[i] = (u32)first + i;
		plen = nsamp * 4;
	} else {
		if (st.source == SRC_BUFFER) {          /* r2b data abort: b must stay the ring slot when there is no segment */
			u8 *sb = seg_block(first);
			if (sb)
				return sb;
		}
		nsamp = plen = src_bytes(d, first, st.source == SRC_BUFFER ? seg_room(first, st.pay_max) : st.pay_max);
	}
	if (!nsamp)
		return 0;
	st.next_sample += nsamp;
	st.pay_bytes += plen;
	return seal(b, K_DATA, st.bits, first, nsamp, plen);
}

static void add_seg(const u8 *b)
{
	st.seg[st.nseg].p = (const u32 *)b;
	st.seg[st.nseg].words = blk_words(b);
	st.seg_bytes += st.seg[st.nseg].words * 4;
	st.nseg++;
}

/* Fill the frame: resends first, then new blocks. */
static void build_frame(void)
{
	u8 *b;

	while (st.nseg < FRAME_BLOCKS && st.rq_n) {
		u32 s = st.rq[0].first, k;

		if (!--st.rq[0].count) {
			for (k = 1; k < st.rq_n; k++)
				st.rq[k - 1] = st.rq[k];
			st.rq_n--;
		} else {
			st.rq[0].first++;
		}
		if (s >= st.next_seq)
			continue;                       /* never made */
		if (st.source == SRC_REC && s < oldest() && rec_resend_copy(s, (u8 *)st.rtmp[st.nseg])) {
			add_seg((u8 *)st.rtmp[st.nseg]);
			st.resent++;
			continue;
		}
		if (s < oldest()) {                 /* the ring has wrapped over it */
			u8 *g = (u8 *)st.tmp[st.nseg];

			put32(g + DPS2_HDR, 1);         /* reason 1: overwritten */
			put32(g + DPS2_HDR + 4, oldest());
			put32(g + DPS2_HDR + 8, st.next_seq);
			put32(g + DPS2_HDR + 12, 0);
			hdr(g, K_GAP, st.bits, s, 0, 0, 16);
			ev_gap(1, 0, 0);
			add_seg(g);
			st.unavailable++;
			continue;
		}
		add_seg(slot(s));
		st.resent++;
	}
	while (st.nseg < FRAME_BLOCKS && (st.state == ST_DATA || st.state == ST_END)) {
		if (st.state == ST_DATA) {
			b = data_block();
			if (!b) {
				if (st.source == SRC_CSI)
					break;
				st.state = ST_END;
				continue;
			}
		} else {
			csi_off();
			b = json_block(K_END);
			st.state = ST_DONE;
		}
		add_seg(b);
	}
}

int stream_running(void)
{
	return ring && (st.state == ST_DATA || st.state == ST_END || st.rq_n || st.nseg ||
	                (st.transport == TRANSPORT_USB && st.state == ST_DONE && !st.zlp_sent));
}

int stream_esp_flow_on(void) { return stream_running() && !stream_on_usb() && st.fl.on; }   /* esp_link.c temp_poll */

int stream_on_usb(void)
{
	return st.transport == TRANSPORT_USB;
}

void stream_stop(void)
{
	csi_off();
	if (st.state == ST_DATA || st.state == ST_END) {
		st.state = ST_DONE;
		st.t1_us = time_us();
	}
	st.rq_n = 0;
	st.nseg = 0;
}

/* USB went off under a stream on EP1: stop it and forget the end ZLP and the zero-copy frames (the DMA queue is gone with the
 * controller), so stream_running() becomes 0 and the FPGA bus is free (review of 7eaacd3, № 2). */
void stream_usb_gone(void)
{
	if (!ring || st.transport != TRANSPORT_USB)
		return;
	stream_stop();
	st.zlp_sent = 1;
	st.zc_t = st.zc_h;
}


/* T-005 (r3): the inner DMA runs one job at a time and the next one starts only when the CPU services the queue. With the
 * queue full the CPU goes round the app loop; a job that ends meanwhile waits for the next pass. So when the running job is
 * about to end (less left than ~2 loop periods of USB bytes), wait for it here and start the next at once. The loop period
 * is measured between calls (moving average); the wait is ≤ USB_TAIL_MAX_US. */
#define USB_TAIL_MAX_US 500u
static u32 loop_avg_us, loop_last_us;

static void usb_tail_wait(void)
{
	u32 t0 = time_us(), win = 2u * loop_avg_us + 30u, left;

	if (win > USB_TAIL_MAX_US)
		win = USB_TAIL_MAX_US;
	while ((left = usb_data_left()) != 0 && left <= win * 47u && time_us() - t0 < USB_TAIL_MAX_US)
		if (st.source == SRC_CSI)
			csi_ring_poll();
	usb_data_service();
}

/* T-022: the tail wait polls the inner DMA registers through most of each job when the queue is always full (pattern) — the
 * suspect of the r3 regression. USB_TUNE_NO_TAIL: none (r2f); USB_TUNE_TAIL_CSI: CSI only. */
static int usb_tail_on(void)
{
	u32 t = usb_tune_get();

	return !(t & USB_TUNE_NO_TAIL) && (!(t & USB_TUNE_TAIL_CSI) || st.source == SRC_CSI);
}

/* USB: resends first, then new blocks, as long as the driver queue takes them; ZLP after the end block. */
static void usb_step(u32 budget_us)
{
	u32 t0 = time_us();
	u8 *b;

	if (loop_last_us) {                         /* app loop period (time between calls), average of ~8 */
		u32 dt = t0 - loop_last_us;
		if (dt > 5000u)
			dt = 5000u;
		loop_avg_us += ((s32)dt - (s32)loop_avg_us) / 8;
	}
	loop_last_us = t0;
	if (st.source == SRC_CSI)
		csi_ring_poll();                        /* VSYNC → next buffer address, even when the USB queue is full */
	if (st.zc && FRAMES_SRC(st.source))
		zc_release();
	while (time_us() - t0 < budget_us) {
		usb_data_service();                     /* the DMA must not wait while blocks are being made */
		if (usb_data_space() <= 1 || !gap_free()) {
			if (usb_tail_on()) {
				usb_tail_wait();
				loop_last_us = time_us();       /* the wait is not part of the loop period */
			}
			break;
		}
		if (st.rq_n) {
			u32 s = st.rq[0].first, k;
			if (!--st.rq[0].count) {
				for (k = 1; k < st.rq_n; k++)
					st.rq[k - 1] = st.rq[k];
				st.rq_n--;
			} else {
				st.rq[0].first++;
			}
			if (s >= st.next_seq)
				continue;
			if (st.source == SRC_REC && (s < oldest() || get32(slot(s)) != DPS2_MAGIC) && rec_resend_usb(s))
				continue;                       /* a block of the record: again from the record itself */
			if (s < oldest()) {
				u8 *g = gap_take();
				memset(g, 0, 512);
				put32(g + DPS2_HDR, 1);
				put32(g + DPS2_HDR + 4, oldest());
				put32(g + DPS2_HDR + 8, st.next_seq);
				hdr(g, K_GAP, st.bits, s, 0, 0, 16);
				ev_gap(1, 0, 0);
				usb_data_send(g, 512);
				gap_sent();
				st.unavailable++;
				continue;
			}
			b = slot(s);
			if (get32(b) != DPS2_MAGIC) {       /* a zero-copy block: its data is not kept */
				u8 *g = gap_take();
				memset(g, 0, 512);
				put32(g + DPS2_HDR, 1);
				put32(g + DPS2_HDR + 4, oldest());
				put32(g + DPS2_HDR + 8, st.next_seq);
				hdr(g, K_GAP, st.bits, s, 0, 0, 16);
				ev_gap(1, 0, 0);
				usb_data_send(g, 512);
				gap_sent();
				st.unavailable++;
				continue;
			}
			if (usb_data_send(b, usb_len(b))) {
				st.resent++;
				st.bytes += usb_len(b);
			}
			continue;
		}
		if (st.state == ST_DATA) {
			if (st.rate_kBps && (u64)(time_us() - st.t0_us) * st.rate_kBps < st.bytes * 1000u)
				break;
			if (st.zc) {
				u8 *mb = mark_block();
				if (mb) {
					usb_data_send(mb, usb_len(mb));
					st.bytes += usb_len(mb);
					continue;
				}
				if (FRAMES_SRC(st.source) ? zc_csi() : zc_buf())
					continue;
				if (st.source == SRC_CSI)
					break;                      /* no complete frame yet */
				st.state = ST_END;
				continue;
			}
			b = data_block();
			if (!b) {
				if (st.source == SRC_CSI)
					break;                      /* no complete frame yet */
				st.state = ST_END;
				continue;
			}
		} else if (st.state == ST_END) {
			csi_off();
			b = json_block(K_END);
			st.state = ST_DONE;
		} else {
			if (!st.zlp_sent && usb_data_send(0, 0))
				st.zlp_sent = 1;
			break;
		}
		if (usb_data_send(b, usb_len(b))) {
			st.frames++;
			st.bytes += usb_len(b);
		} else {
			st.errors++;                        /* cannot happen (space checked); the PC asks again */
		}
	}
}

/* T-021 (r5): a USB stream nobody reads (the PC program died, the cable stays): the queue of the inner DMA is full, nothing
 * moves, usb_step() can add nothing — the stream held the FPGA (CSI ring on, frames thrown away), the capture memory and its
 * owner entry until the next STREAM_OPEN / FRAME_ARM / DEEP_START happened to call usb_data_unstick() (r3: DEEP_STOP → E_BUSY,
 * battery 8 → 5 in 30 min). Now the stream itself ends when its jobs made no progress for
 * STREAM_ORPHAN_MS: capture and FPGA stream off (stream_stop), the jobs dropped (their memory is free: [30] + 1), the frames
 * they carried given back, no end block and no ZLP (nobody takes them) — state DONE, stream_alive() 0, the owner entry goes;
 * event EV_ERROR code 0x00ss2101 (ss = stream id). The PC that comes back sees STREAM_STAT state 3 and [30] + 1.
 * usb_data_service() before the verdict: a job that ended while the main loop was busy elsewhere (in some long command) is
 * progress.
 * T-021b: STREAM_ORPHAN_MS (8 s), not the 2 s of usb_data_unstick(): closing loses the whole rest of the record, so a PC
 * that is alive but stalls (the receiver thread blocked in fwrite on a slow/full disk or a dirty-page flush, a debugger
 * break, a laptop busy for a few s) must not lose its stream — in 2..8 s it only loses the CSI frames of the pause (kind 3)
 * and the queue goes on. 8 s: ≥ 4 × the 2 s queue stall rule, below the 10 s the PC receiver waits in silence (usbrec.py
 * idle_end) — the device has closed before the PC gives up; a new PC program after a crash waits ≤ 8 s for a CSI stream
 * (E_STATE "no other stream running" until then); the FPGA stream on for 6 s more costs nothing that matters.
 * 1 = closed. */
#define STREAM_ORPHAN_MS 8000u

static void orphan_event(u8 why)
{                                               /* EV_ERROR (events.h): u32 code, text — for whoever listens on a control link */
	static const char t1[] = "\x01\x21\0\0stream closed by the core: EP1 not read for 8 s";
	static const char t2[] = "\x02\x21\0\0end of stream dropped: EP1 not read for 8 s";
	static const char t3[] = "\x02\x21\0\0end of stream dropped: EP1 not read for 2 s, memory asked for";
	const char *t = why == 1 ? t1 : why == 2 ? t2 : t3;
	u32 n = why == 1 ? sizeof t1 - 1 : why == 2 ? sizeof t2 - 1 : sizeof t3 - 1;
	u8 e[sizeof t3];

	memcpy(e, t, n);
	e[2] = (u8)st.id;                           /* code 0x00ss210w: ss = stream id, w = 1 closed / 2 tail dropped */
	ev_post(EV_ERROR, e, n);
}

static int usb_orphan(void)
{
	if (usb_data_stall_ms() < STREAM_ORPHAN_MS)
		return 0;
	usb_data_service();
	if (usb_data_stall_ms() < STREAM_ORPHAN_MS)
		return 0;
	stream_stop();
	usb_data_unstick();
	if (st.zc && FRAMES_SRC(st.source))
		zc_release();                           /* every ticket counts as done now */
	st.zlp_sent = 1;
	orphan_event(1);
	return 1;
}

/* T-021b (SEC-T-021 № 2): the PC died after the stream had queued its end (state DONE, ZLP queued): stream_running() is 0, so
 * usb_orphan() is not called, but the last ≤ 32 jobs (blocks, end block, ZLP) wait for ever and keep stream_alive() 1 — the
 * owner entry stayed, and every owner_check/owner_take of a user that does not drop stuck USB data first (DEEP_START,
 * DEEP_STOP 2, R1/R4, autozero) got E_BUSY. The same rule as for a running stream: no progress for STREAM_ORPHAN_MS →
 * the jobs dropped ([30] + 1), EV_ERROR 0x00ss2102. Asked from owner.c (stream_alive), so only while the entry is on.
 * 1 = dropped (nothing of the stream left). */
static int usb_tail_orphan(void)
{
	if (usb_data_stall_ms() < STREAM_ORPHAN_MS)
		return 0;
	usb_data_service();
	if (usb_data_stall_ms() < STREAM_ORPHAN_MS || !usb_data_unstick())
		return 0;
	if (st.zc && FRAMES_SRC(st.source))
		zc_release();
	orphan_event(2);
	return 1;
}

/* SEC-T-029b № 1, 4: the same drop asked by a user of the memory (STREAM_OPEN, CAPTURE, FRAME_ARM, DEEP_START, DEEP_STOP 2):
 * the 2 s rule of usb_data_unstick(), only when no stream runs (a running stream's queue: usb_orphan, 8 s); a finished
 * USB stream's tail also gives its frame tickets back and says so (EV_ERROR 0x00ss2102). 1 = dropped. */
int stream_unstick_tail(void)
{
	if (stream_running() || !usb_data_unstick())
		return 0;
	if (st.transport == TRANSPORT_USB && st.state == ST_DONE) {
		if (st.zc && FRAMES_SRC(st.source))
			zc_release();
		orphan_event(3);
	}
	return 1;
}

void stream_step(u32 budget_us)
{
	u32 t0 = time_us(), used;

	if (!stream_running())
		return;
	if (st.source == SRC_CSI)
		csi_ring_poll();
	if (st.transport == TRANSPORT_USB) {
		if (usb_orphan())
			return;
		usb_step(budget_us);
		if (st.state != ST_DONE)
			st.t1_us = time_us();
		return;
	}
	if (!st.flow_checked) {
		st.flow_checked = 1;
		spi_esp_flow_init(&st.fl, GAP_US);
	}
	while ((used = time_us() - t0) < budget_us) {
		if (st.rate_kBps && (u64)(time_us() - st.t0_us) * st.rate_kBps < st.bytes * 1000u)
			break;                              /* ahead of the rate cap */
		if (!st.nseg)
			build_frame();
		if (!st.nseg)
			break;
		if (st.fl.on && !spi_esp_flow_wait(&st.fl, st.frame_seq, GAP_US, budget_us - used))
			break;
		if (spi_esp_frame_segs(FRAME_TYPE, st.frame_seq, st.seg, st.nseg)) {
			st.errors++;                        /* blocks are in the ring: the PC asks for them again */
			spi_esp_cs_pulse(GAP_US);
			if (st.errors > 64) {
				stream_stop();
				break;
			}
		} else {
			spi_esp_cs_pulse(GAP_US);
			st.frames++;
			st.bytes += st.seg_bytes;
		}
		st.frame_seq++;
		st.nseg = 0;
		st.seg_bytes = 0;
	}
	if (st.state != ST_DONE)
		st.t1_us = time_us();
}

/* owner.h entry of the open stream: until it ends and its zero-copy USB jobs are done */
static int stream_alive(void) { return stream_running() || (!usb_data_idle() && !usb_tail_orphan()); }

static int ring_alloc(void)
{
	static const u32 mb[] = { 16, 8, 4, 1 };
	u32 i;

	if (ring)
		return 0;
	for (i = 0; i < sizeof mb / sizeof mb[0]; i++)
		if ((ring = mem_alloc(mb[i] << 20, 64)) != 0) {
			ring_bytes = mb[i] << 20;
			ring_slots = ring_bytes / DPS2_SLOT;
			return 0;
		}
	return -1;
}

static u32 stat(u8 *o)
{
	u32 v[39], i, el = (st.state == ST_DATA || st.state == ST_END) ? time_us() - st.t0_us : st.t1_us - st.t0_us;

	v[0] = st.state; v[1] = st.id; v[2] = st.next_seq; v[3] = oldest(); v[4] = ring_slots;
	v[5] = st.frames; v[6] = st.errors; v[7] = st.resent; v[8] = st.unavailable;
	v[9] = (u32)st.bytes; v[10] = (u32)(st.bytes >> 32); v[11] = (u32)st.next_sample; v[12] = (u32)(st.next_sample >> 32);
	v[13] = el; v[14] = st.fl.on; v[15] = st.fl.cap; v[16] = st.fl.wait_us; v[17] = st.fl.poll_fail;
	v[18] = st.rq_n;
	v[19] = (u32)st.copy_bytes;                 /* zero copy (docs/51 1.1): payload bytes the CPU copied */
	v[20] = (u32)st.direct_bytes;               /* payload bytes the DMA took straight from the source */
	v[21] = st.crc_us;                          /* CPU time in the CRC of zero-copy blocks */
	v[22] = st.zc | st.zc_blocks << 1;          /* bit 0: zero copy on; blocks made that way */
	v[23] = 1u << st.dec_log2;                  /* R3: decimation in force */
	v[24] = st.changes;                         /* rate changes */
	v[25] = st.csi_lost_frames;                 /* frames lost (honest gaps) */
	v[26] = st.marks;                           /* kind-4 marks sent */
	{
		struct csi_ring_stat rs;
		csi_ring_stat(&rs);
		v[27] = rs.missed_vs;                   /* VSYNCs merged by a late poll (counted as lost frames) */
		v[28] = rs.poll_gap_max_us;             /* longest time between ring polls (main loop period) */
		v[29] = rs.bad_frames;                  /* frames taken with a CSI FIFO overflow (marked 0x103) */
	}
	v[30] = usb_data_drops();                   /* USB queues dropped as stuck (PC stopped reading EP1) */
	{                                           /* docs/61: CPU cycles per input sample of all stages ×16; on | format << 1 */
		struct xform_stat xs;
		u64 c = 0;
		xform_stat(&xs);
		for (i = 0; i < 4; i++)
			c += xs.cycles[i];
		v[31] = xs.samples[0] ? (u32)(c * 16u / xs.samples[0]) : 0;
		v[32] = st.xf | xform_out_format() << 1;
	}
	v[33] = usb_data_idle_us();                 /* µs the USB DMA waited with a job queued */
	v[34] = st.dec_us;                          /* R3: CPU µs in decimation */
	v[35] = st.fc.cap;                          /* channel capacity used by the step-up check, bytes/s */
	v[36] = st.fc.cpu_pm;                       /* CPU share of decimation + CRC in the last second, per mille */
	v[37] = usb_data_late_us();                 /* T-005: estimated µs a job's end went unnoticed while another waited */
	v[38] = usb_tune_get();                     /* T-022: the A/B switches in effect (USB_TUNE_*, 0 = r3) */
	for (i = 0; i < 39; i++)
		put32(o + 4 * i, v[i]);
	return 156;
}

int stream_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	u8 *o = r->out;
	u32 i, k, queued = 0, unav = 0;

	switch (cmd) {
	case C_STREAM2_OPEN: {
		if (batt_guard_state() == 2) {
			r->text = "battery 1/10: streams stopped until it is charged (level >= 3)";
			return E_STATE;
		}
		u32 source = n >= 2 ? p[1] : SRC_PATTERN, transport = n >= 3 && p[2] ? p[2] : TRANSPORT_ESP_UDP;
		u32 rate = n >= 8 ? get32(p + 4) : 0, a0 = n >= 12 ? get32(p + 8) : 0, a1 = n >= 16 ? get32(p + 12) : 0;
		u32 cb = n >= 4 ? p[3] : 0, a2 = n >= 20 ? get32(p + 16) : 128;   /* byte 3: codec | order << 2 | B << 4 */
		u32 codec = cb & 3, order = (cb >> 2) & 3, bits = (cb >> 4) ? cb >> 4 : 8;
		/* arg3 (R3, docs/45 §0.7): bits 1:0 policy 0 honest gaps / 1 automatic decimation (csi raw), bit 2 trigger marks,
		 * bit 3 decimation by picking (else mean), bits 7:4 start log2 N, bits 11:8 max log2 N (0 → 6) */
		u32 fl = n >= 24 ? get32(p + 20) : 0, pol = fl & 3, d0 = (fl >> 4) & 15, dmax = (fl >> 8) & 15;
		/* arg4/arg5 (scope9-S, docs/63): G N (0 = off) and mode | two << 4 | sh << 8 | ow << 16 | B << 24 */
		u32 gn = n >= 28 ? get32(p + 24) : 0, g5 = n >= 32 ? get32(p + 28) : 0;
		u32 gm = g5 & 3, gtwo = (g5 >> 4) & 1, gsh = (g5 >> 8) & 31, gow = (g5 >> 16) & 31, gb = (g5 >> 24) & 31;
		int rk2 = 0;                            /* read from the design only after the bus is known free (below) */

		if (n < 1 || source > SRC_REC)
			return E_BAD_ARG;
		if (!dmax)
			dmax = DEC_MAX_LOG2_DEF;
		if (pol > 1 || dmax > 10 || d0 > dmax) {
			r->text = "arg3: policy 0 gaps / 1 auto, start log2 N <= max log2 N <= 10";
			return E_BAD_ARG;
		}
		if ((pol == 1 || d0) && !gn && (source != SRC_CSI || codec != CODEC_RAW)) {   /* with G: automatic N in the FPGA */
			r->text = "decimation (auto or fixed): source csi, codec raw (the FPGA Rice stream cannot be thinned; scope9 block G)";
			return E_UNSUPPORTED;
		}
		if (fl & 4) {
			r->text = "trigger marks in the stream: no source in scope8 (needs the scope9 trigger block); events only";
			return E_UNSUPPORTED;
		}
		if ((fl & 0x1000) && transport != TRANSPORT_USB) {
			r->text = "arg3 bit 12 (no data CRC): USB only (Wi-Fi/UDP needs the CRC)";
			return E_BAD_ARG;
		}
		if (codec == 2 || (codec == CODEC_RICE_FPGA) != (FRAMES_SRC(source) && codec != CODEC_RAW)) {
			r->text = "codec: 0 raw, 1 rice (CPU; buffer/synth), 3 rice in the FPGA (source csi)";
			return E_UNSUPPORTED;
		}
		if (source == SRC_CSI && (!fpga_is_armed() || stream_running())) {
			r->text = "csi: FPGA_ARM (scope8 >= 0xC2DA) first, no other stream running";
			return E_STATE;
		}
		if (source == SRC_CSI && p1_busy()) {   /* R1 holds the FPGA bus while a frame is armed or read */
			r->text = "csi: a Р1 frame is armed or being read (FRAME_STOP first)";
			return E_STATE;
		}
		if (source == SRC_CSI && (p2_recording() || p2_has_record())) {   /* the CSI ring lives in the record's memory */
			r->text = "csi: a Р2 record is held (DEEP_STOP 2 drops it) or recording";
			return E_STATE;
		}
		if (source == SRC_REC && (!p2_has_record() || stream_running() || p2_recording())) {
			r->text = "rec: no Р2 record (DEEP_START, DEEP_STAT state 3) or a stream is running";
			return E_STATE;
		}
		if (transport == TRANSPORT_ESP_UDP && p2_recording()) {   /* T-057: esp_poll runs it in 60 ms slices (p2rec.h) */
			r->text = P2_NO_ESP_STREAM;
			return E_BUSY;
		}
		rk2 = codec == CODEC_RICE_FPGA && source == SRC_CSI && fm_has_rk2() == 1;   /* no CSI user here: checked above */
		if (gn) {                                /* block G (scope9-S) */
			u32 e = gm == 1 ? 2u : gm == 3 ? 5u : 1u;   /* elements per segment; ≤ 1 element per PCLK into the coder */
			if (source != SRC_CSI || codec != CODEC_RICE_FPGA || fm_has_dec() != 1) {
				r->text = "block G: source csi, codec 3 (Rice v2), a design with G and Rice v2 (scope9-S, caps bits 13, 14)";
				return E_UNSUPPORTED;
			}
			if (d0) {
				r->text = "block G: arg4 is the start N (arg3 start log2 N must be 0); arg3 max log2 N bounds the automatic N";
				return E_BAD_ARG;
			}
			while (dmax && ((u64)gn << dmax) > 0xFFFFFFu)   /* u64: a u32 shift wraps for N >= 2^22 (SEC-T-014 F1) */
				dmax--;                         /* N stays within 24 bits */
			if (gtwo != (analog_chmode() == 0)) {   /* two channels on ⇔ G splits the lanes 0..3 / 4..7 */
				r->text = "block G: arg5 two-channel bit must match the channel mode (CH_SET: both channels = two)";
				return E_BAD_ARG;
			}
			if (gn & 7u) {                      /* scope9-S is built with S_N8 (docs/52 §7, 2026-11-09): N = 8k only. The auto N
			                                       (g_n << dec_log2) stays 8k, so the check is made once here */
				r->text = "block G: N must be a multiple of 8 (scope9-S 0xC320, rates 118.75/k Msps); not 3..7 and not any other N";
				return E_BAD_ARG;
			}
			if (gn > 0xFFFFFFu || gn < (gtwo ? 4u : 8u) * e || (gm == 2 && (gow < 1 || gow > 16 || gb < gow)) ||
			    (gm != 2 && gb < (gm == 3 ? 16u : 8u)) || gb > 16 || order > 2) {
				r->text = "block G: N <= 2^24-1 and >= 8 x elements (4 x with two channels); B 8..16 (sums 16, mean >= OW 1..16)";
				return E_BAD_ARG;
			}
			bits = gb;
		} else if (gb && codec == CODEC_RICE_FPGA) {
			bits = gb;                          /* B from arg5 (v2 4..16; the codec byte holds 4 bits only); v1 > 8 refused below */
		}
		if ((codec == CODEC_RICE || codec == CODEC_RICE_FPGA) &&
		    (source == SRC_PATTERN || bits < 4 || bits > (rk2 ? 16u : 8u) || order > 2)) {
			r->text = "rice: source buffer/synth, B 4..8 (FPGA Rice v2: 4..16), order 0..2";
			return E_BAD_ARG;
		}
		if (transport != TRANSPORT_ESP_UDP && transport != TRANSPORT_USB) {
			r->text = "transport: 1 ESP UDP, 2 USB";
			return E_UNSUPPORTED;
		}
		if (source == SRC_CSI && ms5351_clk0_failed()) {   /* W-3 ESK (SECURITY-RULES 10): CLK0 may be outside 80..100 MHz */
			r->text = "CLK0 not known (MS5351M did not ACK, not even 95 MHz): TB_SET again; power off/on brings 95 MHz back";
			return E_STATE;
		}
		if (transport == TRANSPORT_USB && !usb_ready()) {
			r->text = "USB is off or not configured (USB_MODE 1, PC connected)";
			return E_STATE;
		}
		if (!usb_data_idle() && !stream_unstick_tail()) {   /* zero-copy jobs may still read the old capture memory; T-021b:
			                                                 a running stream's queue is not dropped here (usb_orphan, 8 s) */
			r->text = "USB data of the previous stream still going (the PC reads EP1; dropped after 2 s without progress)";
			return E_BUSY;
		}
		if (source == SRC_BUFFER && (a0 < DRAM_LO || a0 >= DRAM_HI || !a1 || a1 > DRAM_HI - a0)) {
			r->text = "buffer: DRAM 0x40000000..0x44000000";
			return E_RANGE;
		}
		if (ring_alloc()) {
			r->text = "no memory for the ring";
			return E_INTERNAL;
		}
		{                                       /* arbiter: csi = the acquisition + the capture buffer; buffer/rec = readers */
			int oe = source == SRC_CSI ? owner_take_cmd(OW_STREAM_CSI, OWN_ACQ | OWN_MEM_W, CAP_BUF_LO, CAP_BUF_HI,
			                                            stream_alive, r) :
			         source == SRC_BUFFER ? owner_take_cmd(OW_STREAM_BUF, OWN_MEM_R, a0, a0 + a1, stream_alive, r) :
			         source == SRC_REC ? owner_take_cmd(OW_STREAM_REC, OWN_MEM_R | OWN_REC, 0, 0, stream_alive, r) : OK;
			if (oe)
				return oe;
		}
		memset(&st, 0, sizeof st);
		mark_h = mark_t = 0;
		usb_data_est_reset();                   /* T-016: [33]/[37] of this stream only (the queue is idle here, checked above) */
		loop_avg_us = loop_last_us = 0;         /* the tail window: the loop period of this stream, not of the last one */
		if (pend_mem.fn || pend_mem.n) {        /* stream_open_mem: R1 description and segments */
			st.desc_fn = pend_mem.fn;
			st.seg_n = pend_mem.n > STREAM_SEG_MAX ? STREAM_SEG_MAX : pend_mem.n;
			memcpy(segs, pend_mem.seg, st.seg_n * sizeof segs[0]);
		}
		st.transport = transport;
		st.pay_max = transport == TRANSPORT_USB ? USB_PAYLOAD : DPS2_PAYLOAD;
		st.slot_sz = transport == TRANSPORT_USB ? USB_SLOT : DPS2_SLOT;
		ring_slots = ring_bytes / st.slot_sz;
		st.id = p[0];
		st.source = source;
		st.nocrc = (fl >> 12) & 1;
		/* zero copy on USB: CSI (raw or FPGA Rice) and the raw buffer; the copy path stays for ESP and the CPU Rice */
		/* DMA addresses of the direct parts are ≡ 32·k (mod 512): always 32-aligned for CSI; the buffer must start 32-aligned
		 * (no alignment rule found for the inner DMA in the BSP — usb_musb.md §11 — so only what CSI also uses) */
		st.zc = transport == TRANSPORT_USB && (FRAMES_SRC(source) ||
		                                       (source == SRC_BUFFER && codec == CODEC_RAW && !(a0 & 31)));
		st.zc_max = st.zc ? 512 - DPS2_HDR + USB_DATA_MAX : st.pay_max;
		st.rate_kBps = rate;
		st.codec = codec;
		if (source == SRC_PATTERN) {
			st.bits = 32;
			st.total_samples = a0 / 4;
		} else if (source == SRC_BUFFER) {
			st.bits = 8;
			st.buf_addr = a0;
			st.buf_len = a1;
			st.total_samples = a1;
		} else if (source == SRC_CSI) {         /* arg0 = stream mode (reg 0x7E; bit 0 and FIFO bit 7 forced), arg1 = lines per frame */
			st.bits = 8;
			st.csi_mode = (a0 & 0x7E) | 0x81;
			st.csi_lines = a1 ? a1 : 768;
			st.src_rate = analog_rate_ksps() * 125u;   /* one lane of 8: kS/s × 1000 / 8 (950000 → 118.75 MB/s); TB_SET waits */
			st.policy = pol;
			st.dec_log2 = d0;
			st.dec_max_log2 = dmax;
			st.dec_pick = (fl >> 3) & 1;
			rice_simd_init();                   /* the FPU/NEON for decim.c (as for the CPU Rice) */
		} else if (source == SRC_REC) {         /* the R2 record: frames from p2rec.c, codec as recorded (DEEP_READ fills it) */
			p2_blocks_reset();                  /* review № 5: block → place table of this upload only (no stale resends) */
			st.bits = 8;
			st.csi_lines = p2_frame_bytes() / CSI_LINE;
			st.src_rate = (p2_rate_ksps() ? p2_rate_ksps() : analog_rate_ksps()) * 125u;   /* the rate it was recorded at */
			if (codec == CODEC_RICE_FPGA) {
				st.bits = bits;
				st.rc.bits = bits;
				st.rc.order = order;
				st.rc.mid = a2 & 0xFF;
			}
		} else {                                /* synth: arg0 samples (0 = until CLOSE), arg1 = amp | noise << 8 | period << 16 */
			st.bits = 8;
			st.total_samples = a0;
			st.syn_amp = a1 & 0xFF;
			st.syn_noise = (a1 >> 8) & 0xFF;
			st.syn_period = (a1 >> 16) ? a1 >> 16 : 100;
			if (st.syn_period < 2)
				st.syn_period = 2;
			st.syn_step = (u32)(0x100000000ull / st.syn_period);
			syn_init();
		}
		if (codec == CODEC_RICE) {
			rice_simd_init();
			st.bits = bits;
			st.rc.bits = bits;
			st.rc.order = order;
			st.rc.mid = a2 & 0xFF;
		}
		if (source == SRC_CSI) {
			u8 mids[8];
			u32 ns = csi_ring_slots_fit(st.csi_lines);
			int e;
			cal_apply_pclk_mode(codec == CODEC_RICE_FPGA);   /* PCLK of the calibration for this output (docs/54 §4b) */
			fm_stream_lines(st.csi_lines);      /* VSYNC every frame (scope9: the only way the CSI gets PCLK) */
			fm_rice(0, 0, 0);
			if (codec == CODEC_RICE_FPGA) {
				st.bits = bits;
				st.rc.bits = bits;
				st.rc.order = order;
				st.rc.mid = a2 & 0xFF;
				st.rk2 = (u32)rk2;
				memset(mids, (int)(a2 & 0xFF), sizeof mids);
				fm_rice_mids(mids);             /* one register per lane on scope8 (0x58 + n) */
				if (gn) {                       /* G → Rice v2: elements of channel A, middle 16 bit (arg2) */
					st.g_n = gn; st.g_mode = gm; st.g_two = gtwo; st.g_sh = gsh; st.g_ow = gow;
					st.g_src = analog_rate_ksps() * 1000u / (gtwo ? 2u : 1u);
					st.mid16 = a2 & 0xFFFF;
					flow_init(transport);       /* auto: the start N (g_n << log2) before G takes it */
					fm_dec_set(gm, gn << st.dec_log2, gsh, gow, (int)gtwo);
					fm_stream_src_dec(1, st.mid16);
				} else if (rk2)
					fm_stream_src_dec(0, 0);   /* the bus 0x0A01 as the coder input */
				fm_rice(1, order, bits);
			}
			fm_stream((u8)st.csi_mode);         /* scope8 0x7E byte; scope9 maps on/counter/lane (always from the FIFO) */
			if (st.g_n && fm_dec_err() == 1) {   /* G takes the settings at stream on (dstart): its error shows after it */
				st.csi_on = 1;
				csi_off();                      /* as stream_stop: stream, Rice, source, lines 0, PCLK mode back */
				st.g_n = 0;
				r->text = "block G: configuration error (cfg_err: N not a multiple of 8, sums with N < lanes, or a mode not built in)";
				return E_BAD_ARG;
			}
			if (!st.g_n)
				flow_init(transport);           /* auto: the start N (raw: CPU decimation) */
			csi_ring_set_var(codec == CODEC_RICE_FPGA);   /* T-021: Rice frames take as long as the data compresses */
			csi_ring_set_rate(csi_stream_rate(ms5351_clk0_mhz()));   /* W-3 (T-D 1): period from the actual CLK0, not 950 */
			e = csi_ring_start(st.csi_lines, ns);
			if (e) {
				st.csi_on = 1;
				csi_off();
				r->text = "csi ring start failed (lines / clock)";
				return E_INTERNAL;
			}
			st.csi_on = 1;
		}
		if (xform_active() && codec == CODEC_RAW && st.bits == 8 &&
		    (source == SRC_CSI || source == SRC_BUFFER || source == SRC_SYNTH)) {   /* docs/61 §4 */
			struct xform_cfg xc;
			struct xform_layout xl;
			u32 lane = source == SRC_CSI ? (st.csi_mode >> 4) & 7 : 0, fmt;

			if (pol || d0) {
				csi_off();
				r->text = "XFORM is on: its DECIM replaces the stream decimation (arg3 policy 0, start N 1)";
				return E_UNSUPPORTED;
			}
			st.xf = 1;
			st.zc = 0;                          /* the conversions read the frame and write the ring slot */
			st.zc_max = st.pay_max;
			xform_reset();
			memset(&xl, 0, sizeof xl);
			xl.period = 2;
			xl.bus[0] = xl.bus[1] = (u8)lane;
			xl.par[1] = 1;
			xform_layout_set(&xl);
			fmt = xform_out_format();
			if (fmt == XO_Q4 || fmt == XO_UV)
				st.bits = 16;
			else if (fmt == XO_RICE) {
				xform_get(&xc);
				st.codec = CODEC_RICE;
				st.bits = xc.rice_bits;
				st.rc.bits = xc.rice_bits;
				st.rc.order = xc.rice_order;
				st.rc.mid = xc.rice_mid;
			}
		} else if (xform_active() && codec == CODEC_RICE) {
			csi_off();
			r->text = "XFORM is on: open the stream raw (XFORM RICE is the CPU Rice)";
			return E_UNSUPPORTED;
		}
		st.t0_us = time_us();
		st.state = ST_DATA;
		json_block(K_DESC);                     /* block 0 */
		if (transport == TRANSPORT_USB) {
			usb_data_send(slot(0), usb_len(slot(0)));
			st.frames++;
		} else
			add_seg(slot(0));
		o[0] = (u8)st.id; o[1] = (u8)st.codec; o[2] = (u8)st.bits; o[3] = 0;
		put32(o + 4, st.zc_max);
		put32(o + 8, ring_slots);
		put32(o + 12, transport == TRANSPORT_USB ? st.slot_sz : DPS2_HDR + DPS2_PAYLOAD);
		put32(o + 16, spi_esp_hz());
		r->out_len = 20;
		return OK;
	}
	case C_STREAM2_CLOSE:
		if (st.state == ST_DATA)
			st.state = ST_END;                  /* the end block (kind 2) follows the data already made */
		r->out_len = stat(o);
		return OK;
	case C_STREAM2_RESEND:
		if (n < 4 || n < 4 + 8u * p[1])
			return E_BAD_LEN;
		if (!ring || st.state == ST_CLOSED)
			return E_STATE;
		if (st.transport == TRANSPORT_ESP_UDP && p2_recording()) {   /* T-057: a finished ESP stream sent again = a stream */
			r->text = P2_NO_ESP_STREAM;
			return E_BUSY;
		}
		for (i = 0; i < p[1]; i++) {
			u32 first = get32(p + 4 + 8 * i), count = get32(p + 8 + 8 * i);

			if (!count)
				continue;
			if (count > 65536)
				count = 65536;
			if (st.rq_n >= RQ_MAX) {
				r->text = "resend queue full";
				return E_BUSY;
			}
			k = oldest();
			if (first < k)
				unav += k - first < count ? k - first : count;
			if (st.transport == TRANSPORT_USB)
				st.zlp_sent = 0;                /* after the resent blocks: a ZLP again (the PC's bulk read ends on it) */
			st.rq[st.rq_n].first = first;
			st.rq[st.rq_n].count = count;
			st.rq_n++;
			queued += count;
		}
		put32(o, queued);
		put32(o + 4, unav);
		r->out_len = 8;
		return OK;
	case C_STREAM2_STAT:
		/* T-022: u8 id, 3 × 0, 'TUNE', u32 mask, u32 value — set the USB A/B switches (any time, mid-stream too), then the
		 * usual reply; [38] shows them. Bits outside USB_TUNE_MASK: E_BAD_ARG, nothing changed. Without 'TUNE': as before. */
		if (n >= 16 && get32(p + 4) == STAT_TUNE_MAGIC) {
			u32 m = get32(p + 8), val = get32(p + 12);
			if ((m | val) & ~USB_TUNE_MASK) {
				r->text = "TUNE: mask/value bits 0..4 only (no tail 1, tail csi only 2, no BC look 4, CRC 16 KB 8, no short wait 16)";
				return E_BAD_ARG;
			}
			usb_tune_set(m, val);
		}
		r->out_len = stat(o);
		return OK;
	}
	return E_UNKNOWN_CMD;
}

/* R1 (docs/56 §3): a memory range with its own description and segments; the rest as STREAM_OPEN source buffer, raw. */
int stream_open_mem(u8 id, u8 transport, u32 addr, u32 len, stream_desc_fn desc, const struct stream_seg *seg, u32 nseg,
		    struct cmd_result *r)
{
	u8 q[16];
	int e;

	if (nseg > STREAM_SEG_MAX) {
		r->text = "too many segments";
		return E_BAD_ARG;
	}
	q[0] = id;
	q[1] = SRC_BUFFER;
	q[2] = transport ? transport : TRANSPORT_ESP_UDP;
	q[3] = 0;
	put32(q + 4, 0);
	put32(q + 8, addr);
	put32(q + 12, len);
	pend_mem.fn = desc;
	pend_mem.seg = seg;
	pend_mem.n = nseg;
	e = stream_cmd(C_STREAM2_OPEN, q, 16, r);
	pend_mem.fn = 0;
	pend_mem.seg = 0;
	pend_mem.n = 0;
	return e;
}

/* 1 = the open stream (or USB jobs still in flight from it) reads memory overlapping [addr, addr + len). A CSI stream
 * holds the whole capture buffer. */
int stream_mem_busy(u32 addr, u32 len)
{
	u32 a, b;

	if (!ring || (!stream_running() && usb_data_idle()))
		return 0;
	if (st.source == SRC_REC)
		return 1;                               /* the R2 record spans the free memory (docs/58): no capture during its upload */
	if (st.source == SRC_CSI) {
		a = CAP_BUF_LO;
		b = CAP_BUF_HI;
	} else if (st.source == SRC_BUFFER) {
		a = st.buf_addr;
		b = st.buf_addr + st.buf_len;
	} else {
		return 0;
	}
	return addr < b && a < addr + len;
}
